// GX FIFO interpreter, step 1: parse the whole command stream with correct sizes (so display lists and draws are
// walked exactly), keep the CP/XF/BP register state, and count work per frame. Rendering builds on this.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "gxinterp.h"
#include "renderthread.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <vector>

const u8* sdk_fifo_data(size_t* len);
void sdk_fifo_consumed(size_t n);

u32 sdk_vi_retrace_count();  // sdk/vi.cpp
extern "C" bool sdk_vi_present_owed();  // sdk/vi.cpp
void gxr_peek_sync();        // sdk/gxrender.cpp
GXRegs g_gx;
u32 g_cpVer = 1, g_xfVer = 1, g_reuse = 1, g_xfSetVer = 1;

namespace {

inline void SetXF(u32 addr, u32 v) {
    if (g_gx.xf[addr] == v) return;
    g_gx.xf[addr] = v;
    if (!++g_xfVer) g_xfVer = 1;
    if (addr >= 0x500 && !++g_xfSetVer) g_xfSetVer = 1;
}

struct State {
    u32 lastCopyDst;
} S;


GXFrameStats g_stats;

typedef void (*TokenCallback)(u16 token);
typedef void (*DoneCallback)(void);
TokenCallback g_tokenCb;
DoneCallback g_doneCb;

static inline u32 be32(const u8* p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static inline u16 be16(const u8* p) { return (u16)(p[0] << 8 | p[1]); }

static int VertexSize(int vat) {
    static u32 ver[8];
    static int size[8];
    if (ver[vat] != g_cpVer) {
        ver[vat] = g_cpVer;
        size[vat] = gxr_vertex_size(vat);
    }
    return size[vat];
}

static size_t Run(const u8* p, size_t len, int depth);

// ---- NICECRASH_RACECHECK=1 ----
// A reading of the commands when they are handed to the render thread, which only hashes the memory they draw from
// (vertex arrays, display lists, indexed matrices); the render thread, held back to the last moment the game allows,
// hashes again as it draws. A difference = the game changed data still to be drawn.
const bool g_raceCheck = getenv("NICECRASH_RACECHECK") != nullptr;
struct Src {
    u32 hash, addr;
    int kind;  // vertex array number; 100 = indexed matrix; 101 = display list draw
};
static std::deque<Src> g_srcLog;
static SRWLOCK g_srcLock = SRWLOCK_INIT;
static u32 Hash(u32 h, const u8* p, size_t n) {
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}
static const u8* RacePhys(u32 a) { return (const u8*)(uintptr_t)((a & 0x3FFFFFFF) | 0x80000000u); }
// The arrays of one draw: calls out(kind, address of the lowest element, hash).
template <class F> static void HashDraw(const GXRegs& g, int vat, int count, const u8* data, int vsize, F out) {
    static const int comp[8] = {1, 1, 2, 2, 4, 0, 0, 0}, col[8] = {2, 3, 4, 2, 3, 4, 0, 0};
    u32 lo = g.cp[0x50], hi = g.cp[0x60], a = g.cp[0x70 + vat], b = g.cp[0x80 + vat], c = g.cp[0x90 + vat];
    u32 t[8] = {a >> 21, b, b >> 9, b >> 18, (b >> 27) & 15, c >> 5, c >> 14, c >> 23};
    int off = 0;
    for (int i = 0; i < 9; i++) off += (lo >> i) & 1;
    for (int k = 0; k < 12; k++) {
        int type = k < 4 ? (lo >> (9 + 2 * k)) & 3 : (hi >> ((k - 4) * 2)) & 3, size, extra = 0;
        if (k == 0) size = ((a & 1) ? 3 : 2) * comp[(a >> 1) & 7];
        else if (k == 1) size = ((a >> 9) & 1 ? 9 : 3) * comp[(a >> 10) & 7], extra = ((a >> 31) & 1) && ((a >> 9) & 1) ? 2 : 0;
        else if (k < 4) size = col[(a >> (k == 2 ? 14 : 18)) & 7];
        else size = ((t[k - 4] & 1) ? 2 : 1) * comp[(t[k - 4] >> 1) & 7];
        if (!type) continue;
        if (type == 1) {
            off += size;
            continue;
        }
        u32 base = g.cp[0xA0 + k], stride = g.cp[0xB0 + k] & 0xFF, h = 2166136261u;
        for (int n = 0; n < count; n++) {
            const u8* s = data + n * vsize + off;
            u32 idx = type == 2 ? s[0] : be16(s);
            if (idx != (type == 2 ? 0xFFu : 0xFFFFu)) h = Hash(h, RacePhys(base + idx * stride), size);
        }
        out(k, base, h);
        off += (type == 2 ? 1 : 2) * (1 + extra);
    }
}
static GXRegs g_dry;
static int DryVertexSize(int vat) {
    static const int comp[8] = {1, 1, 2, 2, 4, 0, 0, 0}, col[8] = {2, 3, 4, 2, 3, 4, 0, 0};
    u32 lo = g_dry.cp[0x50], hi = g_dry.cp[0x60], a = g_dry.cp[0x70 + vat], b = g_dry.cp[0x80 + vat], c = g_dry.cp[0x90 + vat];
    u32 t[8] = {a >> 21, b, b >> 9, b >> 18, (b >> 27) & 15, c >> 5, c >> 14, c >> 23};
    auto attr = [](int type, int d) { return type == 0 ? 0 : type == 1 ? d : type - 1; };
    int s = 0;
    for (int i = 0; i < 9; i++) s += (lo >> i) & 1;
    s += attr((lo >> 9) & 3, ((a & 1) ? 3 : 2) * comp[(a >> 1) & 7]);
    int nt = (lo >> 11) & 3;
    if (nt >= 2 && ((a >> 31) & 1) && ((a >> 9) & 1)) s += (nt - 1) * 3;
    else s += attr(nt, ((a >> 9) & 1 ? 9 : 3) * comp[(a >> 10) & 7]);
    s += attr((lo >> 13) & 3, col[(a >> 14) & 7]) + attr((lo >> 15) & 3, col[(a >> 18) & 7]);
    for (int i = 0; i < 8; i++) s += attr((hi >> (i * 2)) & 3, ((t[i] & 1) ? 2 : 1) * comp[(t[i] >> 1) & 7]);
    return s;
}
static void LogSrc(u32 hash, u32 addr, int kind) {
    AcquireSRWLockExclusive(&g_srcLock);
    g_srcLog.push_back({hash, addr, kind});
    ReleaseSRWLockExclusive(&g_srcLock);
}
static size_t DryRun(const u8* p, size_t len, int depth) {
    const u8 *end = p + len, *start = p;
    while (p < end) {
        const u8* at = p;
        u8 op = *p++;
        size_t left = end - p;
        if (op == 0x08) {
            if (left < 5) return at - start;
            g_dry.cp[p[0]] = be32(p + 1);
            p += 5;
        } else if (op == 0x10) {
            if (left < 4) return at - start;
            size_t n = ((be32(p) >> 16) + 1) * 4 + 4;
            if (left < n) return at - start;
            p += n;
        } else if (op == 0x20 || op == 0x28 || op == 0x30 || op == 0x38) {
            if (left < 4) return at - start;
            u32 v = be32(p);
            int arr = 12 + ((op >> 3) & 3);
            u32 src = g_dry.cp[0xA0 + arr] + (v >> 16) * (g_dry.cp[0xB0 + arr] & 0xFF);
            LogSrc(Hash(2166136261u, RacePhys(src), (((v >> 12) & 15) + 1) * 4), src, 100);
            p += 4;
        } else if (op == 0x40) {
            if (left < 8) return at - start;
            u32 a = be32(p), n = be32(p + 4);
            p += 8;
            if (depth < 4 && ((a >= 0x80000000u && a < 0x81800000u) || (a >= 0x90000000u && a < 0x94000000u)))
                DryRun((const u8*)(uintptr_t)a, n, depth + 1);
        } else if (op == 0x61) {
            if (left < 4) return at - start;
            p += 4;
        } else if (op == 0xC8) {
            if (left < 20) return at - start;
            p += 20;
        } else if (op >= 0x80 && op < 0xC0) {
            if (left < 2) return at - start;
            int vat = op & 7, n = be16(p), vs = DryVertexSize(vat);
            if (left - 2 < (size_t)vs * n) return at - start;
            p += 2;
            if (n) {
                if (depth) LogSrc(Hash(2166136261u, p, vs * n), (u32)(uintptr_t)p, 101);
                HashDraw(g_dry, vat, n, p, vs, [](int k, u32 a, u32 h) { LogSrc(h, a, k); });
            }
            p += vs * n;
        }
    }
    return len;
}
static void RaceSubmit(const u8* p, size_t n) {
    static std::vector<u8> carry;
    carry.insert(carry.end(), p, p + n);
    size_t used = DryRun(carry.data(), carry.size(), 0);
    carry.erase(carry.begin(), carry.begin() + used);
}
static void RaceSee(u32 hash, u32 addr, int kind) {
    static unsigned long long same, diff;
    AcquireSRWLockExclusive(&g_srcLock);
    Src s = g_srcLog.empty() ? Src{0, 0, -1} : g_srcLog.front();
    if (!g_srcLog.empty()) g_srcLog.pop_front();
    ReleaseSRWLockExclusive(&g_srcLock);
    if (s.kind == kind && s.addr == addr && s.hash == hash) {
        same++;
    } else {
        static std::map<u32, int> told;  // per source
        int& t = told[(addr & ~0xFFFu) + kind % 64];
        if (t++ < 2) fprintf(stderr, "[race] frame-thread data changed: kind %d addr %08x (was kind %d addr %08x)\n", kind, addr, s.kind, s.addr);
        diff++;
    }
    static u32 at;
    if (sdk_vi_retrace_count() / 300 != at) {
        at = sdk_vi_retrace_count() / 300;
        fprintf(stderr, "[race] retrace %u: %llu the same, %llu changed\n", sdk_vi_retrace_count(), same, diff);
    }
}

static void LoadBP(u32 v) {
    g_stats.bpLoads++;
    u32 reg = v >> 24;
    // BP masked writes: register 0xFE sets the mask for the next write.
    static u32 mask = 0xFFFFFF;
    if (reg == 0xFE) {
        mask = v & 0xFFFFFF;
        return;
    }
    u32 nv = (g_gx.bp[reg] & ~mask) | (v & mask);
    if (nv != g_gx.bp[reg]) gxr_regs_dirty();
    g_gx.bp[reg] = nv;
    mask = 0xFFFFFF;
    if (reg >= 0xE0 && reg <= 0xE7) ((v >> 23) & 1 ? g_gx.tevKonst : g_gx.tevReg)[reg - 0xE0] = v & 0xFFFFFF;
    if (reg == 0x47 || reg == 0x48) {  // PE token (0x48 also raises the token interrupt)
        u16 token = (u16)(v & 0xFFFF);
        *(volatile u16*)(uintptr_t)(0xCC001000u + 7 * 2) = token;  // PE token register, read by GXReadDrawSync
        if (reg == 0x48) {
            if (token == 2) gxr_peek_sync();
            if (rt_on()) rt_post_callback(token);
            else if (g_tokenCb) g_tokenCb(token);
            g_reuse++;
        }
    }
    // PE "draw done" (finish interrupt): every copy's RAM image is in place by then, as on the Wii (the game may
    // read a copy with the CPU once it sees draw done).
    if (reg == 0x45 && (v & 2)) {
        gxr_resolve_copies();
        if (rt_on()) rt_post_callback(-1);
        else if (g_doneCb) g_doneCb();
        g_reuse++;
    }
    if (reg == 0x65) gxr_tlut_load(g_gx.bp[0x64], g_gx.bp[0x65]);  // load TLUT from memory into TMEM
    if (reg == 0x52) {  // PE copy execute: bit 14 = copy to XFB (display copy) vs texture copy
        g_stats.copies++;
        gxr_copy(g_gx.bp[0x52]);
        if (g_gx.bp[0x52] & (1 << 14) && sdk_vi_present_owed()) rt_present_again();
        if (g_gx.bp[0x52] & (1 << 14)) S.lastCopyDst = g_gx.bp[0x4B] << 5;  // XFB address (BP 0x4B, 32-byte units)
    }
}

// Returns the bytes consumed: a command cut off at the end (the FIFO was flushed in the middle of it) is left for
// the next flush.
static size_t Run(const u8* p, size_t len, int depth) {
    const u8* end = p + len;
    const u8* start = p;
    const u8* hist[8] = {};  // recent command starts (desync diagnostics)
    int nh = 0;
    while (p < end) {
        if (rt_present_due()) rt_present_now();  // the retrace came in the middle of a frame
        hist[nh++ & 7] = p;
        u8 op = *p++;
        if (op == 0x00 || op == 0x48 || op == 0x44) continue;  // NOP, invalidate vertex cache, metrics
        if (op == 0xC8) {  // port command (sdk/movie.cpp): draw host texture u32 over EFB rect x0 y0 x1 y1 (floats)
            if (end - p < 20) return (size_t)(hist[(nh - 1) & 7] - start);
            float r[4];
            for (int i = 0; i < 4; i++) {
                u32 b = be32(p + i * 4);
                memcpy(&r[i], &b, 4);
            }
            gxr_host_quad(be32(p + 16), r[0], r[1], r[2], r[3]);
            p += 20;
            continue;
        }
        if (op == 0x08) {  // CP register load
            if (end - p < 5) return (size_t)(hist[(nh - 1) & 7] - start);
            u32 v = be32(p + 1);
            if (g_gx.cp[p[0]] != v) {
                g_gx.cp[p[0]] = v;
                if (!++g_cpVer) g_cpVer = 1;
            }
            g_stats.cpLoads++;
            p += 5;
        } else if (op == 0x10) {  // XF register/memory load
            if (end - p < 4) return (size_t)(hist[(nh - 1) & 7] - start);
            u32 h = be32(p);
            p += 4;
            u32 n = (h >> 16) + 1, addr = h & 0xFFFF;
            if ((size_t)(end - p) < n * 4) return (size_t)(hist[(nh - 1) & 7] - start);
            for (u32 i = 0; i < n; i++)
                if (addr + i < sizeof(g_gx.xf) / 4) SetXF(addr + i, be32(p + i * 4));
            p += n * 4;
            g_stats.xfLoads++;
        } else if (op == 0x20 || op == 0x28 || op == 0x30 || op == 0x38) {  // indexed XF loads (A-D)
            if (end - p < 4) return (size_t)(hist[(nh - 1) & 7] - start);
            // u32: index (31-16), word count - 1 (15-12), XF address (11-0); the words come from CP array 12-15
            // (position, normal, texture, light matrices) at base + index * stride.
            u32 v = be32(p);
            p += 4;
            g_stats.idxLoads++;
            int arr = 12 + ((op >> 3) & 3);
            u32 index = v >> 16, n = ((v >> 12) & 15) + 1, addr = v & 0xFFF;
            u32 base = g_gx.cp[0xA0 + arr] & 0x3FFFFFFF, stride = g_gx.cp[0xB0 + arr] & 0xFF;
            u32 at = base + index * stride;
            if (g_raceCheck) RaceSee(Hash(2166136261u, RacePhys(at), n * 4), g_gx.cp[0xA0 + arr] + index * stride, 100);
            // The whole load inside MEM1 or MEM2 (only its start was checked before: a load at the end of MEM1 read past it).
            if ((at < 0x01800000u && at + n * 4 <= 0x01800000u) || (at >= 0x10000000u && at + n * 4 <= 0x14000000u)) {
                const u8* src = (const u8*)(uintptr_t)(at | 0x80000000u);
                // Matrices the CPU writes are in host byte order (the port skips the Wii's swaps); a matrix from a
                // big-endian file would read as implausible floats, so pick the order whose floats look real.
                auto plausible = [](u32 b) {
                    u32 e = (b >> 23) & 0xFF;
                    return e == 0 ? (b & 0x7FFFFFFF) == 0 : e != 0xFF && e >= 107 && e <= 147;
                };
                int sLE = 0, sBE = 0;
                for (u32 i = 0; i < n; i++) {
                    u32 le = (u32)src[i * 4] | (u32)src[i * 4 + 1] << 8 | (u32)src[i * 4 + 2] << 16 | (u32)src[i * 4 + 3] << 24;
                    sLE += plausible(le);
                    sBE += plausible(be32(src + i * 4));
                }
                bool hostOrder = sLE >= sBE;
                static int logn = getenv("NICECRASH_IDXLOG") ? atoi(getenv("NICECRASH_IDXLOG")) : 0;
                if (logn > 0 && logn--) {
                    fprintf(stderr, "[idx] op %02x index %u n %u xf %03x base %08x stride %u le %d:", op, index, n, addr, base,
                            stride, (int)hostOrder);
                    for (u32 i = 0; i < n && i < 12; i++) {
                        u32 le = (u32)src[i * 4] | (u32)src[i * 4 + 1] << 8 | (u32)src[i * 4 + 2] << 16 | (u32)src[i * 4 + 3] << 24;
                        float a, b;
                        u32 bb = be32(src + i * 4);
                        memcpy(&a, &le, 4);
                        memcpy(&b, &bb, 4);
                        fprintf(stderr, " %g/%g", a, b);
                    }
                    fprintf(stderr, "\n");
                }
                for (u32 i = 0; i < n; i++) {
                    if (addr + i >= sizeof(g_gx.xf) / 4) break;
                    SetXF(addr + i, hostOrder ? (u32)src[i * 4] | (u32)src[i * 4 + 1] << 8 | (u32)src[i * 4 + 2] << 16 |
                                                        (u32)src[i * 4 + 3] << 24
                                                  : be32(src + i * 4));
                }
            }
        } else if (op == 0x40) {  // call display list
            if (end - p < 8) return (size_t)(hist[(nh - 1) & 7] - start);
            u32 addr = be32(p), size = be32(p + 4);
            p += 8;
            g_stats.displayLists++;
            {  // NICECRASH_DLLOG=<n>: log the first n display-list calls
                static int left = getenv("NICECRASH_DLLOG") ? atoi(getenv("NICECRASH_DLLOG")) : 0;
                if (left > 0 && left--) fprintf(stderr, "[dl] call %08x size %x depth %d\n", addr, size, depth);
            }
            // Only lists inside mapped Wii memory (MEM1 0x80000000+24 MB, MEM2 0x90000000+64 MB); a bad address is
            // reported once (the Wii's GPU would read garbage there too, but not fault the program).
            bool mem1 = addr >= 0x80000000u && addr < 0x81800000u && size <= 0x81800000u - addr;
            bool mem2 = addr >= 0x90000000u && addr < 0x94000000u && size <= 0x94000000u - addr;
            if (depth < 4 && (mem1 || mem2)) {
                Run((const u8*)(uintptr_t)addr, size, depth + 1);
            } else if (depth < 4) {
                static int bad;
                if (bad++ < 5) {
                    fprintf(stderr, "gxinterp: display list call to unmapped %08x (+%x) skipped (depth %d, at +%x of %x)\n",
                            addr, size, depth, (unsigned)(p - 9 - start), (unsigned)len);
                    for (int k = 1; k <= 8 && k <= nh; k++) {
                        const u8* h = hist[(nh - k) & 7];
                        fprintf(stderr, "    cmd -%d at +%x:", k, (unsigned)(h - start));
                        for (int b = 0; b < 12; b++) fprintf(stderr, " %02x", h[b]);
                        fprintf(stderr, "  vtxsize %d vcd %08x/%08x\n", gxr_vertex_size(h[0] & 7), g_gx.cp[0x50], g_gx.cp[0x60]);
                    }
                }
            }
        } else if (op == 0x61) {  // BP register load
            if (end - p < 4) return (size_t)(hist[(nh - 1) & 7] - start);
            LoadBP(be32(p));
            p += 4;
        } else if (op >= 0x80 && op < 0xC0) {  // draw primitive
            if (end - p < 2) return (size_t)(hist[(nh - 1) & 7] - start);
            int vat = op & 7;
            u16 n = be16(p);
            p += 2;
            size_t vs = VertexSize(vat);
            if ((size_t)(end - p) < vs * n) return (size_t)(hist[(nh - 1) & 7] - start);
            if (g_raceCheck && n) {
                if (depth) RaceSee(Hash(2166136261u, p, vs * n), (u32)(uintptr_t)p, 101);
                HashDraw(g_gx, vat, n, p, (int)vs, [](int k, u32 a, u32 h) { RaceSee(h, a, k); });
            }
            gxr_draw(op & 0xF8, vat, n, p);
            p += vs * n;
            g_stats.draws++;
            g_stats.vertices += n;
        } else {
            g_stats.unknown++;
            static int shown;
            if (shown++ < 3) {
                fprintf(stderr, "[gx] unknown FIFO opcode 0x%02x (depth %d, at +%x of %x) before:", op, depth,
                        (unsigned)(p - 1 - start), (unsigned)len);
                for (int b = -24; b < 0; b++) fprintf(stderr, " %02x", start[b]);
                fprintf(stderr, "\n");
                for (int k = 2; k <= 8 && k <= nh; k++) {
                    const u8* h = hist[(nh - k) & 7];
                    fprintf(stderr, "    cmd -%d at +%x:", k - 1, (unsigned)(h - start));
                    for (int b = 0; b < 16; b++) fprintf(stderr, " %02x", h[b]);
                    fprintf(stderr, "  vtxsize(vat %d) %d vcd %08x/%08x\n", h[0] & 7, gxr_vertex_size(h[0] & 7),
                            g_gx.cp[0x50], g_gx.cp[0x60]);
                }
            }
        }
    }
    return len;
}

}  // namespace

// The interpreter can call back into the game (draw-done and token callbacks), and the game may then write more
// commands or flush again. So: no nested flushes (the outer one picks up what was added once it is done), and the
// stream is parsed from a copy, because new writes may move the FIFO buffer.
unsigned long long g_gxCycles;  // CPU cycles of this thread inside gxi_flush (NICECRASH_FRAMETIME)
void gxi_callback(int token) {
    if (token < 0) {
        if (g_doneCb) g_doneCb();
    } else if (g_tokenCb) {
        g_tokenCb((u16)token);
    }
}
size_t gxi_interpret(const u8* p, size_t n) {
    static const bool meter = getenv("NICECRASH_FRAMETIME") != nullptr;
    ULONG64 c0 = 0, c1 = 0;
    if (meter) QueryThreadCycleTime(GetCurrentThread(), &c0);
    g_stats.bytes += (u32)n;
    size_t used = Run(p, n, 0);
    if (meter && QueryThreadCycleTime(GetCurrentThread(), &c1)) g_gxCycles += c1 - c0;
    return used;
}
void gxr_job_done();  // sdk/gxrender.cpp
void gxi_job_done() { gxr_job_done(); }

void gxi_flush() {
    if (rt_on()) {
        size_t len;
        const u8* src = sdk_fifo_data(&len);
        if (!len) return;
        if (g_raceCheck) RaceSubmit(src, len);
        rt_submit(src, len);
        sdk_fifo_consumed(len);
        return;
    }
    static bool busy;
    static std::vector<u8> chunk;
    if (busy) return;
    busy = true;
    static const bool meter = getenv("NICECRASH_FRAMETIME") != nullptr;
    ULONG64 c0 = 0, c1 = 0;
    if (meter) QueryThreadCycleTime(GetCurrentThread(), &c0);
    // OpenGL is used outside the draw batch only by copies and the presentation, which release the batch state
    // themselves (gxr_end_batch); a flush alone no longer forces the state to be set up again (it did ~2400 times
    // a race frame). NICECRASH_FLUSHDIRTY=1: the old behaviour.
    static const bool flushDirty = getenv("NICECRASH_FLUSHDIRTY") != nullptr;
    if (flushDirty) gxr_state_dirty();
    for (int pass = 0; pass < 8; pass++) {
        size_t len;
        const u8* src = sdk_fifo_data(&len);
        if (!len) break;
        if (chunk.size() < len + 16) chunk.resize((len + 16) * 2);
        memcpy(chunk.data(), src, len);
        const u8* d = chunk.data();
        size_t used = len;
        if (true) {
        g_stats.bytes += (u32)len;
        // NICECRASH_FIFODUMP=<file>: append each flush as [u32 length][bytes] for offline analysis (first 4 MB).
        static FILE* dump = getenv("NICECRASH_FIFODUMP") ? fopen(getenv("NICECRASH_FIFODUMP"), "wb") : nullptr;
        static size_t dumped;
        if (dump && dumped < (4u << 20)) {
            u32 n = (u32)len;
            fwrite(&n, 4, 1, dump);
            fwrite(d, 1, len, dump);
            fflush(dump);
            dumped += len;
        }
            used = Run(d, len, 0);
        }
        sdk_fifo_consumed(used);
        if (used < len) break;  // a command cut off at the end waits for its remaining bytes
    }
    gxr_end_batch();
    if (meter && QueryThreadCycleTime(GetCurrentThread(), &c1)) g_gxCycles += c1 - c0;
    busy = false;
}

GXFrameStats gxi_take_stats() {
    GXFrameStats s = g_stats;
    memset(&g_stats, 0, sizeof(g_stats));
    return s;
}

u32 gxi_last_copy_dst() { return S.lastCopyDst; }

// GPU interrupt callbacks: on the host they fire while the interpreter reaches the token / draw-done commands.
extern "C" TokenCallback GXSetDrawSyncCallback(TokenCallback cb) {
    TokenCallback o = g_tokenCb;
    g_tokenCb = cb;
    return o;
}
extern "C" DoneCallback GXSetDrawDoneCallback(DoneCallback cb) {
    DoneCallback o = g_doneCb;
    g_doneCb = cb;
    return o;
}
