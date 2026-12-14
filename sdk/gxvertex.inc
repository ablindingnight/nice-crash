// The draw's vertices, fast: included by sdk/gxrender.cpp. A race frame is 25-50 thousand draws of a few vertices, so
// everything that depends only on the registers (attribute layout, matrices, texture generators) is prepared once and
// kept until a CP or XF register changes (g_cpVer, g_xfVer). The arithmetic is gxr_draw's reference path's (Transform,
// TexCoord, LightChannel), in the same order, so the results are the same; NICECRASH_VTXCHECK=1 compares the two.
#include <emmintrin.h>

namespace fastv {

inline __m128 Splat(float f) { return _mm_set1_ps(f); }

// XF matrix memory as columns (row index 0-63, 3x4), converted on first use after an XF change. Position and texture
// matrices share this memory.
struct Cols {
    __m128 c[4];
    u32 ver;
};
alignas(16) Cols g_cols[64];
inline void LoadCols(__m128 c[4], const u32* xf) {
    c[0] = _mm_loadu_ps((const float*)xf);
    c[1] = _mm_loadu_ps((const float*)(xf + 4));
    c[2] = _mm_loadu_ps((const float*)(xf + 8));
    c[3] = _mm_setzero_ps();
    _MM_TRANSPOSE4_PS(c[0], c[1], c[2], c[3]);
}
inline const Cols& Matrix(int row) {
    Cols& m = g_cols[row];
    if (m.ver != g_xfVer) {
        m.ver = g_xfVer;
        LoadCols(m.c, &g_gx.xf[row * 4]);
    }
    return m;
}

enum { A_POS, A_NRM, A_COL0, A_COL1, A_TEX0 };  // A_TEX0 + i
struct Attr {
    const u8* base;  // array (indexed) or null (direct)
    u32 stride;
    u16 off;         // in the FIFO vertex
    u8 what, type, fmt, cnt, csz;
    bool le;
    float scale;
};
struct Layout {  // per vertex format (VAT), from the CP registers
    u32 ver = 0;
    int frame = -1;
    int size, n;
    int texMtxOff[8];  // offset of a per-vertex texture matrix index, -1 = none
    int defTex[8], defPn;
    bool pnDirect;
    Attr a[12];
};
Layout g_layout[8];

struct Gen {
    int gen, row;  // texture generator; input row
    bool stq, norm;
};
struct Setup {  // from the XF registers at 0x500 and up (g_xfSetVer)
    alignas(16) __m128 postM[8][4], pA, pB, pC, vOff, vScale;  // post-transform matrices, projection, viewport
    u32 ver = 0;
    int key = -1;  // what else it depends on: texture coordinates of the batch
    u32 need;      // attributes used (bit = A_*)
    int nGens;
    Gen g[8];
    bool post;
    int chans;
    bool lit;
    u32 reg[2];    // material colours, as RGBA bytes in memory order
    u32 vtxMask[2];  // bytes taken from the vertex colour
    LightSetup lights;
};
Setup g_setup;

inline u32 Bytes(u32 rgba) { return __builtin_bswap32(rgba); }  // register 0xRRGGBBAA -> bytes R G B A

void BuildLayout(Layout& L, int vat, int count, const u8* data) {
    u32 lo = g_gx.cp[0x50], hi = g_gx.cp[0x60], mia = g_gx.cp[0x30], mib = g_gx.cp[0x40];
    VtxFmt f = Fmt(vat);
    bool settled = false;
    bool arraysLE = ArraysHostOrder(lo, f, count, data, vat, &settled);
    static const bool ringLE = !NC_ENV("NICECRASH_NORINGLE") && !NC_ENV("NICECRASH_ARRAYBE") && !NC_ENV("NICECRASH_ARRAYLE");
    int off = 0;
    L.pnDirect = lo & 1;
    if (lo & 1) off++;
    for (int i = 0; i < 8; i++) L.texMtxOff[i] = (lo >> (1 + i)) & 1 ? off++ : -1;
    L.defPn = mia & 63;
    for (int i = 0; i < 4; i++) {
        L.defTex[i] = (mia >> (6 + 6 * i)) & 63;
        L.defTex[4 + i] = (mib >> (6 * i)) & 63;
    }
    L.n = 0;
    auto add = [&](int what, int arr, int type, int fmt, int cnt, int csz, int directSize, float scale, int extra) {
        if (!type) return;
        Attr& a = L.a[L.n++];
        bool ring = InDynRing(Phys(g_gx.cp[0xA0 + arr]));
        a.base = type >= 2 ? Phys(g_gx.cp[0xA0 + arr]) : nullptr;
        a.stride = g_gx.cp[0xB0 + arr] & 0xFF;
        a.off = (u16)off;
        a.what = (u8)what; a.type = (u8)type; a.fmt = (u8)fmt; a.cnt = (u8)cnt; a.csz = (u8)csz;
        a.le = type >= 2 && (ringLE ? (ring || (arr == 0 && arraysLE)) : arraysLE);
        a.scale = scale;
        off += type == 1 ? directSize : (type == 2 ? 1 : 2) * (1 + extra);
    };
    int cs = kCompSize[f.posFmt];
    add(A_POS, 0, (lo >> 9) & 3, f.posFmt, f.posCnt, cs, f.posCnt * cs, f.posFmt == 4 ? 1.0f : 1.0f / (float)(1 << f.posFrac), 0);
    cs = kCompSize[f.nrmFmt];
    add(A_NRM, 1, (lo >> 11) & 3, f.nrmFmt, 3, cs, f.nrmCnt * cs,
        f.nrmFmt == 1 ? 1.0f / 64 : f.nrmFmt == 3 ? 1.0f / 16384 : 1.0f, f.nrmIdx3 && f.nrmCnt == 9 ? 2 : 0);
    for (int c = 0; c < 2; c++) add(A_COL0 + c, 2 + c, (lo >> (13 + c * 2)) & 3, f.colFmt[c], 0, 0, kColSize[f.colFmt[c]], 0, 0);
    for (int i = 0; i < 8; i++) {
        cs = kCompSize[f.texFmt[i]];
        int cnt = f.texCnt[i] ? 2 : 1;
        add(A_TEX0 + i, 4 + i, (hi >> (i * 2)) & 3, f.texFmt[i], cnt, cs, cnt * cs,
            f.texFmt[i] == 4 ? 1.0f : 1.0f / (float)(1 << f.texFrac[i]), 0);
    }
    L.size = off;
    L.ver = settled ? g_cpVer : 0;  // an undecided byte order is judged again at the next draw
    L.frame = g_frameNo;
}

void BuildSetup(Setup& S, bool tev, bool texOn, int texCoord, int nTex, int key) {
    S.ver = g_xfSetVer;
    S.key = key;
    S.need = 1u << A_POS;
    S.post = g_gx.xf[0x1012] & 1;
    S.nGens = tev ? nTex : texOn ? 1 : 0;
    for (int i = 0; i < S.nGens; i++) {
        Gen& g = S.g[i];
        g.gen = tev ? i : texCoord;
        u32 info = g_gx.xf[0x1040 + g.gen], pi = g_gx.xf[0x1050 + g.gen];
        g.row = (info >> 7) & 31;
        g.stq = (info >> 1) & 1;
        g.norm = (pi >> 8) & 1;
        if (g.row >= 5 && g.row <= 12) S.need |= 1u << (A_TEX0 + g.row - 5);
        if (g.row == 1) S.need |= 1u << A_NRM;
        if (S.post) LoadCols(S.postM[i], &g_gx.xf[0x500 + (pi & 63) * 4]);
    }
    S.chans = g_gx.xf[0x1009] & 3;
    LoadLights(S.lights, S.chans);
    S.lit = S.lights.any;
    for (int c = 0; c < 2; c++) {
        S.reg[c] = Bytes(g_gx.xf[0x100C + c]);
        u32 m = (g_gx.xf[0x100E + c] & 1 ? 0x00FFFFFFu : 0) | (g_gx.xf[0x1010 + c] & 1 ? 0xFF000000u : 0);
        S.vtxMask[c] = m;
        if (S.chans > c && (S.lit || m)) S.need |= 1u << (A_COL0 + c);
        if (S.chans <= c) S.reg[c] = 0xFFFFFFFFu, S.vtxMask[c] = 0;
        S.reg[c] &= ~S.vtxMask[c];
    }
    if (S.lit) S.need |= 1u << A_NRM;
    float pr[6];
    for (int i = 0; i < 6; i++) pr[i] = xff(0x1020 + i);
    S.pA = _mm_setr_ps(pr[0], pr[2], pr[4], 0);
    if (g_gx.xf[0x1026] == 0) {  // perspective
        S.pB = _mm_setr_ps(pr[1], pr[3], 0, -1);
        S.pC = _mm_setr_ps(0, 0, pr[5], 0);
    } else {
        S.pB = _mm_setzero_ps();
        S.pC = _mm_setr_ps(pr[1], pr[3], pr[5], 1);
    }
    S.vOff = _mm_setr_ps(xff(0x101D) - 342.0f, xff(0x101E) - 342.0f, xff(0x101F), 1);
    S.vScale = _mm_setr_ps(xff(0x101A), xff(0x101B), xff(0x101C), 0);
}

inline float Raw32(const u8* p, bool le) {
    u32 v;
    memcpy(&v, p, 4);
    return f32of(le ? v : __builtin_bswap32(v));
}
inline void ReadN(float* d, const u8* p, const Attr& a) {
    if (a.fmt == 4) {
        for (int i = 0; i < a.cnt; i++) d[i] = Raw32(p + i * 4, a.le);
    } else if (a.fmt == 3) {
        for (int i = 0; i < a.cnt; i++) {
            u16 v;
            memcpy(&v, p + i * 2, 2);
            d[i] = (s16)(a.le ? v : __builtin_bswap16(v)) * a.scale;
        }
    } else {
        for (int i = 0; i < a.cnt; i++) d[i] = ReadComp(p + i * a.csz, a.fmt, a.scale, a.le);
    }
}

// Vertex reuse: neighbouring strips of a mesh repeat each other's vertices (the same indices in the FIFO), which under
// the same registers give the same result: the triangles then point at the vertex already in the batch. g_reuse (the
// epoch of a table entry) moves on whenever a result could differ: register changes, a new batch, or the game's code
// having run (it may rewrite arrays).
struct Seen {
    u32 key[4];
    u32 epoch, index;
};
Seen g_seen[512];

// What one vertex's arithmetic needs. The main thread's form reads matrices live (per-vertex matrix indices) and
// caches the eye-space matrices in g_setup.lights; a worker's form has them copied (Rec).
struct Ctx {
    const Setup* S;
    const Cols* pos;
    const Cols* tmc[8];
    int tm[8];             // per-vertex texture matrix index offsets (live only)
    bool perVtxTm, pnDirect;  // live only
    const Attr* act;
    int nAct;
    LightSetup* liveLights;   // live: EyeSpace's cache
    const float *pm, *nm;     // copied: the eye-space matrices
};

// Decode, transform, light and texture-map one vertex into dst (BV's first bytes). v carries over between a draw's
// vertices (attributes the format lacks keep their defaults).
inline void OneVertex(Ctx& c, Vtx& v, const u8* data, u8* dst) {
    const Setup& S = *c.S;
    if (c.pnDirect) {
        v.pnmtx = data[0] & 63;
        c.pos = &Matrix(v.pnmtx);
    }
    for (int k = 0; k < c.nAct; k++) {
        const Attr& a = c.act[k];
        const u8* s = data + a.off;
        if (a.type >= 2) {
            u32 idx = a.type == 2 ? s[0] : be16(s);
            if (idx == (a.type == 2 ? 0xFFu : 0xFFFFu)) s = nullptr;  // skipped: the attribute's default
            else s = a.base + idx * a.stride;
        }
        switch (a.what) {
        case A_POS:
            if (s) ReadN(v.pos, s, a);
            else v.pos[0] = v.pos[1] = v.pos[2] = 0.0f;
            break;
        case A_NRM:
            if (s) ReadN(v.nrm, s, a);
            else v.nrm[0] = v.nrm[1] = 0.0f, v.nrm[2] = 1.0f;
            break;
        case A_COL0: case A_COL1: {
            u8* col = v.col[a.what - A_COL0];
            if (s) ReadColor(s, a.fmt, col, a.le);
            else memset(col, 255, 4);
            break;
        }
        default: {
            float* t = v.tex[a.what - A_TEX0];
            if (s) ReadN(t, s, a);
            else t[0] = t[1] = 0.0f;
            break;
        }
        }
    }
    BV& o = *(BV*)dst;
    const Cols* pos = c.pos;
    __m128 px = Splat(v.pos[0]), py = Splat(v.pos[1]), pz = Splat(v.pos[2]);
    __m128 eye = _mm_add_ps(_mm_add_ps(_mm_add_ps(_mm_mul_ps(pos->c[0], px), _mm_mul_ps(pos->c[1], py)),
                                       _mm_mul_ps(pos->c[2], pz)), pos->c[3]);
    __m128 ez = _mm_shuffle_ps(eye, eye, _MM_SHUFFLE(2, 2, 2, 2));
    __m128 cl = _mm_add_ps(_mm_mul_ps(S.pA, eye), _mm_add_ps(_mm_mul_ps(S.pB, ez), S.pC));
    __m128 w = _mm_shuffle_ps(cl, cl, _MM_SHUFFLE(3, 3, 3, 3));
    _mm_storeu_ps(o.pos, _mm_add_ps(_mm_mul_ps(S.vOff, w), _mm_mul_ps(cl, S.vScale)));
    if (S.lit) {
        float ep[3], en[3];
        if (c.pm) EyeSpaceM(c.pm, c.nm, v, ep, en);
        else EyeSpace(*c.liveLights, v, ep, en);
        if (S.chans >= 1) LightChannel(S.lights, 0, v.col[0], ep, en, o.c0);
        else memset(o.c0, 255, 4);
        if (S.chans >= 2) LightChannel(S.lights, 1, v.col[1], ep, en, o.c1);
        else memset(o.c1, 255, 4);
    } else {
        u32 col[2];
        memcpy(col, v.col, 8);
        col[0] = (col[0] & S.vtxMask[0]) | S.reg[0];
        col[1] = (col[1] & S.vtxMask[1]) | S.reg[1];
        memcpy(o.c0, &col[0], 4);
        memcpy(o.c1, &col[1], 4);
    }
    if (c.perVtxTm)
        for (int i = 0; i < S.nGens; i++)
            if (c.tm[i] >= 0) c.tmc[i] = &Matrix(data[c.tm[i]] & 63);
    for (int i = 0; i < S.nGens; i++) {
        const Gen& g = S.g[i];
        const __m128* m = c.tmc[i]->c;
        __m128 r;
        if (g.row >= 2) {  // a coordinate pair (or the constant 0, 0): z = w = 1
            float a = 0, b = 0;
            if (g.row >= 5 && g.row <= 12) a = v.tex[g.row - 5][0], b = v.tex[g.row - 5][1];
            r = _mm_add_ps(_mm_add_ps(_mm_add_ps(_mm_mul_ps(m[0], Splat(a)), _mm_mul_ps(m[1], Splat(b))), m[2]), m[3]);
        } else {
            const float* in = g.row == 0 ? v.pos : v.nrm;
            r = _mm_add_ps(_mm_add_ps(_mm_add_ps(_mm_mul_ps(m[0], Splat(in[0])), _mm_mul_ps(m[1], Splat(in[1]))),
                                      _mm_mul_ps(m[2], Splat(in[2]))), m[3]);
        }
        if (!g.stq && !S.post) {
            _mm_storel_pi((__m64*)o.tc[i], r);
            continue;
        }
        float q[4];
        _mm_storeu_ps(q, r);
        if (!g.stq) q[2] = 1.0f;
        if (S.post) {
            if (g.norm) Norm3(q);
            const __m128* p = S.postM[i];
            _mm_storeu_ps(q, _mm_add_ps(_mm_add_ps(_mm_add_ps(_mm_mul_ps(p[0], Splat(q[0])), _mm_mul_ps(p[1], Splat(q[1]))),
                                                   _mm_mul_ps(p[2], Splat(q[2]))), p[3]));
        }
        if (g.stq && q[2] != 0) q[0] /= q[2], q[1] /= q[2];
        o.tc[i][0] = q[0];
        o.tc[i][1] = q[1];
    }
}

inline void VtxDefaults(Vtx& v, int pn) {
    v.pnmtx = pn;
    v.pos[0] = v.pos[1] = v.pos[2] = 0.0f;
    v.nrm[0] = v.nrm[1] = 0.0f;
    v.nrm[2] = 1.0f;
    memset(v.col, 255, sizeof v.col);
    memset(v.tex, 0, sizeof v.tex);
}

// ---- Vertex worker threads (NICECRASH_VTXTHREADS=<n>, 0 = off; default: see On()) ----
// A draw whose vertices all use the format's default matrices (no per-vertex matrix indices) becomes a record: the
// matrices, the XF setup and the FIFO bytes it needs are copied, the batch slots of its new vertices are decided here
// (vertex reuse stays on this thread, in order), and a worker does the arithmetic into those slots while this thread
// goes on with the next draws. gxr_flush_batch waits for them (vpool_drain) before the batch is drawn. The results are
// the same bytes: OneVertex is the single-thread code.
struct Rec {
    Cols pos;
    Cols tm[8];
    const Setup* S;
    const u8* data;    // the draw's FIFO vertices (copied)
    const u32* jobs;   // pairs: vertex number, batch slot
    int nJobs, size, nAct, defPn, stride;
    u8* out;
    float pm[12], nm[9];
    bool lit;
    u8* expect;        // NICECRASH_VTXTHREADCHECK: the main thread's own result, slot by slot
    Attr act[12];
};
const bool g_threadCheck = NC_ENV("NICECRASH_VTXTHREADCHECK") != nullptr;
unsigned g_nDeferred, g_nInline;  // vertices computed by the workers / on the render thread (NICECRASH_FRAMETIME)
int g_spin = NC_ENV("NICECRASH_VTXSPIN") ? atoi(NC_ENV("NICECRASH_VTXSPIN")) : 20000;

namespace vpool {
typedef BOOL(WINAPI* WaitOnAddress_t)(volatile void*, void*, SIZE_T, DWORD);
typedef void(WINAPI* WakeByAddressAll_t)(void*);
WaitOnAddress_t p_wait;
WakeByAddressAll_t p_wake;
const LONG kRing = 1 << 16;
Rec* g_ring[kRing];
alignas(64) volatile LONG g_pushed;  // written by the render thread
alignas(64) volatile LONG g_next, g_done;  // written by the workers (apart: no cache line shared with g_pushed)
alignas(64) volatile LONG g_sleepers;
int g_workers = -1;
// Records and their copies live in an arena emptied when everything pushed is done.
u8* g_arena;
size_t g_arenaUsed, g_arenaSize = 32u << 20;
const Setup* g_snap;      // the current setup's copy in the arena (null after a reset)
u32 g_snapVer;
int g_snapKey = -1;

void Run(const Rec& R) {
    Ctx c{};
    c.S = R.S;
    c.pos = &R.pos;
    for (int i = 0; i < R.S->nGens; i++) c.tmc[i] = &R.tm[i];
    c.act = R.act;
    c.nAct = R.nAct;
    c.pm = R.pm;
    c.nm = R.nm;
    Vtx v;
    VtxDefaults(v, R.defPn);
    for (int j = 0; j < R.nJobs; j++) {
        u32 n = R.jobs[j * 2], slot = R.jobs[j * 2 + 1];
        OneVertex(c, v, R.data + (size_t)n * R.size, R.out + (size_t)slot * R.stride);
    }
}
bool TakeOne() {
    LONG i = g_next;
    if (i >= g_pushed) return false;
    if (InterlockedCompareExchange(&g_next, i + 1, i) == i) {
        Run(*g_ring[i & (kRing - 1)]);
        InterlockedIncrement(&g_done);
    }
    return true;
}
DWORD WINAPI Worker(void*) {
    for (;;) {
        if (TakeOne()) continue;
        bool got = false;
        for (int k = 0; k < g_spin && !got; k++) {  // a short spin: draws come every few microseconds in a frame
            _mm_pause();
            got = g_next < g_pushed;
        }
        if (got) continue;
        InterlockedIncrement(&g_sleepers);
        LONG seen = g_pushed;
        if (g_next >= seen) p_wait(&g_pushed, &seen, sizeof seen, 2);
        InterlockedDecrement(&g_sleepers);
    }
}
bool On() {
    if (g_workers >= 0) return g_workers > 0;
    g_workers = 0;
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    // Cores left after the game and render threads, keeping one for the rest (Wine, sound, the driver): on a
    // four-core N100-class PC one worker (two made the pacing uneven there), at most three.
    int cores = (int)si.dwNumberOfProcessors, n = cores <= 2 ? 0 : cores <= 4 ? 1 : cores - 3;
    n = n > 3 ? 3 : n;
    if (const char* e = NC_ENV("NICECRASH_VTXTHREADS")) n = atoi(e);
    if (NC_ENV("NICECRASH_VTXCHECK")) n = 0;  // the check compares each draw at once
    HMODULE k = GetModuleHandleA("kernelbase.dll");
    if (!k) k = GetModuleHandleA("kernel32.dll");
    p_wait = k ? (WaitOnAddress_t)(void*)GetProcAddress(k, "WaitOnAddress") : nullptr;
    p_wake = k ? (WakeByAddressAll_t)(void*)GetProcAddress(k, "WakeByAddressAll") : nullptr;
    if (n <= 0 || !p_wait || !p_wake) {
        fprintf(stderr, "[vtx] vertex worker threads off\n");
        return false;
    }
    g_arena = (u8*)_aligned_malloc(g_arenaSize, 64);
    if (!g_arena) return false;
    size_t keep = g_batch.n;  // the batch never moves while workers write into it: room for the most it holds
    g_batch.Add((size_t)(60000 + 65536 + 16) * sizeof(BV));
    g_batch.n = keep;
    for (int i = 0; i < n; i++)
        if (HANDLE h = CreateThread(nullptr, 1 << 20, Worker, nullptr, 0, nullptr)) {
            SetThreadPriority(h, THREAD_PRIORITY_ABOVE_NORMAL);
            CloseHandle(h);
            g_workers++;
        }
    fprintf(stderr, "[vtx] %d vertex worker threads\n", g_workers);
    return g_workers > 0;
}
// This thread helps until everything pushed is done; then the arena is empty.
void Drain() {
    if (g_workers <= 0) return;
    while (TakeOne()) {
    }
    while (g_done != g_pushed) _mm_pause();
    // NICECRASH_VTXTHREADCHECK=1: what each worker wrote, compared with the main thread's result made at the draw
    // (live registers, the single-thread code): catches stale copies as well as races.
    static LONG checked;
    if (g_threadCheck) {
        static unsigned long long nOk, nBad, nRec;
        for (; checked < g_pushed; checked++) {
            const Rec& R = *g_ring[checked & (kRing - 1)];
            nRec++;
            for (int j = 0; j < R.nJobs; j++) {
                if (!memcmp(R.expect + (size_t)j * R.stride, R.out + (size_t)R.jobs[j * 2 + 1] * R.stride, R.stride)) nOk++;
                else if (nBad++ < 10) fprintf(stderr, "[vtxthread] record %ld vertex %d differs\n", (long)checked, j);
            }
        }
        static unsigned at;
        if (g_frameNo / 600 != at) {
            at = g_frameNo / 600;
            fprintf(stderr, "[vtxthread] frame %d: %llu records, %llu vertices equal, %llu different\n", g_frameNo, nRec, nOk, nBad);
        }
    }
    checked = g_pushed;
    g_arenaUsed = 0;
    g_snap = nullptr;
}
// Room for a whole draw's allocations at once (a drain empties the arena, so it must not come between them).
bool Reserve(size_t n) {
    if (n + 64 * 8 > g_arenaSize) return false;
    if (g_arenaUsed + n + 64 * 8 > g_arenaSize) Drain();
    return true;
}
void* Alloc(size_t n) {
    n = (n + 63) & ~(size_t)63;
    void* p = g_arena + g_arenaUsed;
    g_arenaUsed += n;
    return p;
}
void Push(Rec* r) {
    while (g_pushed - g_done >= kRing - 1)  // the ring is full: help (the arena stays: r lives in it)
        if (!TakeOne()) _mm_pause();
    g_ring[g_pushed & (kRing - 1)] = r;
    MemoryBarrier();
    InterlockedIncrement(&g_pushed);
    if (g_sleepers) p_wake((void*)&g_pushed);
}
}  // namespace vpool

void vpool_drain() { vpool::Drain(); }

// Decode, transform, light and texture-map `count` vertices into the batch (BV's first `stride` bytes each). With
// `remap`, vertices are reused: remap[n] = vertex n's place in the batch, starting at `first` for new ones. Returns how
// many were written. With worker threads, the arithmetic of a draw into the batch may finish later (vpool_drain).
int Vertices(int vat, int count, const u8* data, u8* out, int stride, bool tev, bool texOn, int texCoord, int nTex,
             unsigned* remap, unsigned first) {
    int written = 0;
    Layout& L = g_layout[vat];
    if (L.ver != g_cpVer || L.frame != g_frameNo) BuildLayout(L, vat, count, data);
    Setup& S = g_setup;
    int key = tev | texOn << 1 | texCoord << 2 | nTex << 8;
    if (S.ver != g_xfSetVer || S.key != key) BuildSetup(S, tev, texOn, texCoord, nTex, key);
    static u32 eyeVer;
    if (eyeVer != g_xfVer) {  // the matrices changed: EyeSpace's cached copy is stale
        eyeVer = g_xfVer;
        S.lights.cachedMtx = -1;
    }
    Attr act[12];
    int nAct = 0;
    for (int i = 0; i < L.n; i++)
        if ((S.need >> L.a[i].what) & 1) act[nAct++] = L.a[i];
    Ctx c{};
    c.S = &S;
    c.act = act;
    c.nAct = nAct;
    c.liveLights = &S.lights;
    c.pos = &Matrix(L.defPn);
    c.pnDirect = L.pnDirect;
    for (int i = 0; i < S.nGens; i++) {
        int g = S.g[i].gen;
        c.tm[i] = L.texMtxOff[g];
        if (c.tm[i] >= 0) c.perVtxTm = true;
        else c.tmc[i] = &Matrix(L.defTex[g]);
    }
    static u32 lastCp, lastXf;
    static int lastVat, lastKey;
    if (lastCp != g_cpVer || lastXf != g_xfVer || lastVat != vat || lastKey != key) {
        lastCp = g_cpVer, lastXf = g_xfVer, lastVat = vat, lastKey = key;
        g_reuse++;
    }
    const bool reuse = remap && L.size <= 16;
    // A worker takes the draw when it is a batch draw with the default matrices only.
    const bool deferred = remap && !c.pnDirect && !c.perVtxTm && vpool::On();
    u32* jobs = nullptr;
    bool roomy = deferred && vpool::Reserve((size_t)count * 8 + sizeof(Rec) + (size_t)count * L.size + 16 + sizeof(Setup) +
                                            (g_threadCheck ? (size_t)count * stride + sizeof(BV) : 0));
    const bool defer = deferred && roomy;
    if (defer) jobs = (u32*)vpool::Alloc((size_t)count * 8);
    u32 keyMask[4];
    for (int i = 0; i < 4; i++) {
        int left = L.size - i * 4;
        keyMask[i] = left <= 0 ? 0 : left >= 4 ? ~0u : (1u << (left * 8)) - 1;
    }
    Vtx v;
    VtxDefaults(v, L.defPn);
    const u8* data0 = data;
    for (int n = 0; n < count; n++, data += L.size) {
        if (reuse) {
            // Whole words, masked to the vertex's size (gxi_flush pads its buffer, so the last one may read past the
            // end). Copying the odd bytes instead stalled every vertex on its own partial store.
            u32 k[4];
            for (int i = 0; i < 4; i++) {
                u32 w = 0;
                if (keyMask[i]) memcpy(&w, data + i * 4, 4);
                k[i] = w & keyMask[i];
            }
            u32 h = ((k[0] * 0x9E3779B1u) ^ (k[1] * 0x85EBCA77u) ^ (k[2] * 0xC2B2AE3Du) ^ (k[3] * 0x27D4EB2Fu));
            Seen& e = g_seen[(h ^ h >> 15) >> 6 & 511];
            if (e.epoch == g_reuse && e.key[0] == k[0] && e.key[1] == k[1] && e.key[2] == k[2] && e.key[3] == k[3]) {
                remap[n] = e.index;
                continue;
            }
            memcpy(e.key, k, 16);
            e.epoch = g_reuse;
            e.index = first + written;
        }
        if (remap) remap[n] = first + written;
        if (defer) {
            jobs[written * 2] = (u32)n;
            jobs[written * 2 + 1] = (u32)written;
        } else {
            OneVertex(c, v, data, out + (size_t)written * stride);
        }
        written++;
    }
    if (defer && written) {
        Rec* R = (Rec*)vpool::Alloc(sizeof(Rec));
        u8* bytes = (u8*)vpool::Alloc((size_t)count * L.size + 16);
        if (!vpool::g_snap || vpool::g_snapVer != S.ver || vpool::g_snapKey != S.key) {
            Setup* cp = (Setup*)vpool::Alloc(sizeof(Setup));
            *cp = S;
            vpool::g_snap = cp;
            vpool::g_snapVer = S.ver;
            vpool::g_snapKey = S.key;
        }
        {
            memcpy(bytes, data0, (size_t)count * L.size);
            R->pos = *c.pos;
            for (int i = 0; i < S.nGens; i++) R->tm[i] = *c.tmc[i];
            R->S = vpool::g_snap;
            R->data = bytes;
            R->jobs = jobs;
            R->nJobs = written;
            R->size = L.size;
            R->nAct = nAct;
            memcpy(R->act, act, sizeof(Attr) * nAct);
            R->defPn = L.defPn;
            R->stride = stride;
            R->out = out;
            R->lit = S.lit;
            if (S.lit) EyeMatrices(L.defPn, R->pm, R->nm);
            R->expect = nullptr;
            if (g_threadCheck) {
                R->expect = (u8*)vpool::Alloc((size_t)written * stride + sizeof(BV));
                Vtx w;
                VtxDefaults(w, L.defPn);
                for (int j = 0; j < written; j++)
                    OneVertex(c, w, data0 + (size_t)jobs[j * 2] * L.size, R->expect + (size_t)j * stride);
            }
            vpool::Push(R);
        }
    }
    (defer ? g_nDeferred : g_nInline) += written;
    return written;
}

}  // namespace fastv
