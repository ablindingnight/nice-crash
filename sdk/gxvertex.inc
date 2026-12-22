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
    u8 op;  // Decode's case: (fmt * 4 + cnt) * 2 + le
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

u32 g_layoutBuilds;  // a draw record's shared part is made for one build of a layout
void BuildLayout(Layout& L, int vat, int count, const u8* data) {
    g_layoutBuilds++;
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
        a.op = (u8)(((fmt & 7) * 4 + (cnt & 3)) * 2 + (a.le ? 1 : 0));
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

// A short indexed vertex fits in the first word of the normal reuse key.
// Keep the same hash, collisions and batch indices, and copy only the FIFO bytes
// the worker will read. The last vertex needs no padding on the input side.
template <int Bytes>
static int ShortRun(int count, const u8* data, u8* dst, unsigned* remap, unsigned first) {
    int written = 0;
    for (int n = 0; n < count; ++n, data += Bytes) {
        u32 key = 0;
        memcpy(&key, data, Bytes);
        u32 h = key * 0x9E3779B1u;
        Seen& e = g_seen[(h ^ h >> 15) >> 6 & 511];
        if (e.epoch == g_reuse && e.key[0] == key && !(e.key[1] | e.key[2] | e.key[3])) {
            remap[n] = e.index;
            continue;
        }
        e = {{key, 0, 0, 0}, g_reuse, first + written};
        remap[n] = first + written;
        memcpy(dst, &key, Bytes);
        dst += Bytes;
        ++written;
    }
    return written;
}

// What one vertex's arithmetic needs. The main thread's form reads matrices live (per-vertex matrix indices) and
// caches the eye-space matrices in g_setup.lights; a worker's form has them copied (Rec).
// A matrix row as a worker needs it: the columns, and for lighting the eye-space matrices of that row.
struct RowSnap {
    Cols c;
    float pm[12], nm[9];
};
struct Ctx {
    const RowSnap* const* rows;  // copied rows by index (draws with per-vertex matrix indices), or null
    const Setup* S;
    const Cols* pos;
    const Cols* tmc[8];
    int tm[8];             // per-vertex texture matrix index offsets
    bool perVtxTm, pnDirect;  // per-vertex matrices: live (Matrix) or copied (rows)
    const Attr* act;
    int nAct;
    LightSetup* liveLights;   // live: EyeSpace's cache
    const float *pm, *nm;     // copied: the eye-space matrices
};

// Decode, transform, light and texture-map one vertex into dst (BV's first bytes). v carries over between a draw's
// vertices (attributes the format lacks keep their defaults).
// Decode's readers, one per format, count and byte order (what Dolphin's vertex loader compiles per format): the same
// arithmetic as ReadN / ReadComp.
template <int F, bool LE> __attribute__((always_inline)) inline float C1(const u8* p, float sc) {
    if (F == 0) return p[0] * sc;
    if (F == 1) return (s8)p[0] * sc;
    if (F == 2) return (LE ? le16(p) : be16(p)) * sc;
    if (F == 3) return (s16)(LE ? le16(p) : be16(p)) * sc;
    return f32of(LE ? le32(p) : be32(p));
}
template <int F, int N, bool LE> __attribute__((always_inline)) inline void RdN(float* d, const u8* p, float sc) {
    constexpr int sz = F <= 1 ? 1 : F <= 3 ? 2 : 4;
    for (int i = 0; i < N; i++) d[i] = C1<F, LE>(p + i * sz, sc);
}
__attribute__((always_inline)) inline void ReadFast(float* d, const u8* p, const Attr& a) {
    switch (a.op) {
#define RD(F, N)                                             \
    case ((F) * 4 + (N)) * 2: RdN<F, N, false>(d, p, a.scale); return; \
    case ((F) * 4 + (N)) * 2 + 1: RdN<F, N, true>(d, p, a.scale); return;
#define RDF(F) RD(F, 1) RD(F, 2) RD(F, 3)
    RDF(0) RDF(1) RDF(2) RDF(3) RDF(4)
#undef RDF
#undef RD
    default: ReadN(d, p, a); return;
    }
}
inline void Decode(const Ctx& c, Vtx& v, const u8* data) {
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
            if (s) ReadFast(v.pos, s, a);
            else v.pos[0] = v.pos[1] = v.pos[2] = 0.0f;
            break;
        case A_NRM:
            if (s) ReadFast(v.nrm, s, a);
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
            if (s) ReadFast(t, s, a);
            else t[0] = t[1] = 0.0f;
            break;
        }
        }
    }
}
inline void OneVertex(Ctx& c, Vtx& v, const u8* data, u8* dst) {
    const Setup& S = *c.S;
    if (c.pnDirect) {
        v.pnmtx = data[0] & 63;
        c.pos = c.rows ? &c.rows[v.pnmtx]->c : &Matrix(v.pnmtx);
    }
    Decode(c, v, data);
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
        if (c.rows && c.pnDirect) EyeSpaceM(c.rows[v.pnmtx]->pm, c.rows[v.pnmtx]->nm, v, ep, en);
        else if (c.pm) EyeSpaceM(c.pm, c.nm, v, ep, en);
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
            if (c.tm[i] >= 0) c.tmc[i] = c.rows ? &c.rows[data[c.tm[i]] & 63]->c : &Matrix(data[c.tm[i]] & 63);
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
// The record is in two parts. The head is what the draw's registers gave (matrices, setup, attributes): a model is
// drawn as a run of short strips with the same registers (some 25 thousand draws a race frame, 7 vertices each), so
// one head serves the whole run. It was a part of every record before: a kilobyte written per draw, and the eye-space
// matrices converted again each time. NICECRASH_VTXOLDREC=1: a head per draw, as before.
struct Head {
    Cols pos;
    Cols tm[8];
    const Setup* S;
    int size, nAct, defPn, stride;
    float pm[12], nm[9];
    bool lit, pnDirect, perVtxTm;
    int tmOff[8];
    bool gpu;          // GPU transform and lighting: jobs are (vertex, slot, palette block); decode only (RunGpu)
    Attr act[12];
};
struct Rec {
    const Head* H;
    const u8* data;    // the draw's FIFO vertices (copied)
    const u32* jobs;   // pairs: vertex number, batch slot; null: vertex j of data goes to slot j (a run record)
    int nJobs;
    u8* out;
    const RowSnap* const* rows;  // per-vertex matrices: the rows the draw's new vertices use
    u8* expect;        // NICECRASH_VTXTHREADCHECK: the main thread's own result, slot by slot
    int cap;           // a run record: the vertices data has room for
};
const bool g_threadCheck = NC_ENV("NICECRASH_VTXTHREADCHECK") != nullptr;
unsigned g_nDeferred, g_nInline;  // vertices computed by the workers / on the render thread (NICECRASH_FRAMETIME)
int g_spin = NC_ENV("NICECRASH_VTXSPIN") ? atoi(NC_ENV("NICECRASH_VTXSPIN")) : 20000;

}  // namespace fastv
void sdk_prof_thread(const char* name);   // sdk/prof.cpp: NICECRASH_PROFILE
void sdk_thread_meter(const char* name);  // sdk/prof.cpp: NICECRASH_THREADLOG
namespace fastv {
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
// From here on this thread's own (apart from the workers' counters above, as g_pushed is).
alignas(64) int g_workers = -1;
// Records and their copies live in an arena emptied when everything pushed is done.
u8* g_arena;
size_t g_arenaUsed, g_arenaSize = 32u << 20;
const Setup* g_snap;      // the current setup's copy in the arena (null after a reset)
const Head* g_head;       // the last head made, when later draws may share it (null after a reset)
RowSnap** g_rowTab;       // the matrix rows copied for g_rowTabXf (null after a reset); g_rowTabLit: with eye matrices
u32 g_rowTabXf;
unsigned long long g_rowTabLit;
u32 g_headKey[5];
u32 g_snapVer;
int g_snapKey = -1;

void RunGpu(const Rec& R);  // after the gpu namespace
void Run(const Rec& R) {
    const Head& H = *R.H;
    if (H.gpu) {
        RunGpu(R);
        return;
    }
    Ctx c{};
    c.S = H.S;
    c.pos = &H.pos;
    for (int i = 0; i < H.S->nGens; i++) {
        c.tm[i] = H.tmOff[i];
        if (H.tmOff[i] < 0) c.tmc[i] = &H.tm[i];
    }
    c.rows = R.rows;
    c.pnDirect = H.pnDirect;
    c.perVtxTm = H.perVtxTm;
    c.act = H.act;
    c.nAct = H.nAct;
    c.pm = H.pm;
    c.nm = H.nm;
    Vtx v;
    VtxDefaults(v, H.defPn);
    const int size = H.size, stride = H.stride;
    if (!R.jobs) {
        const u8* in = R.data;
        u8* o = R.out;
        for (int j = 0; j < R.nJobs; j++, in += size, o += stride) OneVertex(c, v, in, o);
        return;
    }
    for (int j = 0; j < R.nJobs; j++) {
        u32 n = R.jobs[j * 2], slot = R.jobs[j * 2 + 1];
        OneVertex(c, v, R.data + (size_t)n * size, R.out + (size_t)slot * stride);
    }
}
// NICECRASH_FRAMETIME: TSC ticks the workers spent on records, the render thread spent on records itself (Drain's
// help), and the render thread spent waiting for the workers to finish theirs.
const bool g_meterOn = NC_ENV("NICECRASH_FRAMETIME") != nullptr;
volatile LONG64 g_workTsc, g_helpTsc, g_drainWaitTsc;
thread_local bool t_worker;
bool TakeOne() {
    LONG i = g_next;
    if (i >= g_pushed) return false;
    if (InterlockedCompareExchange(&g_next, i + 1, i) == i) {
        if (g_meterOn) {
            const unsigned long long t0 = __builtin_ia32_rdtsc();
            Run(*g_ring[i & (kRing - 1)]);
            InterlockedExchangeAdd64(t_worker ? &g_workTsc : &g_helpTsc, (LONG64)(__builtin_ia32_rdtsc() - t0));
        } else {
            Run(*g_ring[i & (kRing - 1)]);
        }
        InterlockedIncrement(&g_done);
    }
    return true;
}
DWORD WINAPI Worker(void*) {
    t_worker = true;
    sdk_thread_meter("vertex-worker");
    sdk_prof_thread("vertex-worker");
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
    // One worker from four hardware threads up, none below. Measured on the CPU lighting path (Intel UHD 620 laptop,
    // i7-8550U under Batocera, real Mexico race at 720 lines, the game's threads kept on four cores without SMT, an
    // N100's layout; 2026-12-19, four alternating pairs): one worker 56.4-56.7 fps against 54.5-54.8, pacing 78-82%
    // against 68-72%, slowest 1% 28.9-32.7 against 28.0-30.2 fps. On 12-14 none beat one there (35.7-35.8 against
    // 33.7-34.6 fps at 1080 lines); since then each record's hand-over to the worker got cheaper (Head, Publish). On
    // two cores the average gained too (55.6 against 53.8) but the worst frames did not (47 against 40 ms): none.
    // More workers than one did not pay with 8 threads (12-14: slowest 1% 34.8-34.9 with one, 32.0-33.2 with three).
    int cores = (int)si.dwNumberOfProcessors, n = cores < 4 ? 0 : 1;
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
    g_batch.Add((size_t)(60000 + 65536 + 16) * 104);  // the larger of BV and GV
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
// Records are handed over a few at a time. Each hand-over moves two cache lines between this thread's core and a
// worker's (g_pushed here, the workers' counters there), which cost more than a short draw's arithmetic when it was
// done for every record: a third of this thread's time in Vertices in a race (some 15 thousand records a frame, 4 new
// vertices each). NICECRASH_VTXPUB=<vertices>: hand over once this many wait (1 = every record, as before).
LONG g_held;  // records in the ring the workers have not been told of (this thread only)
int g_heldV;
const int g_pubV = NC_ENV("NICECRASH_VTXPUB") ? atoi(NC_ENV("NICECRASH_VTXPUB")) : 24;
inline void Publish() {
    if (!g_held) return;
    InterlockedExchangeAdd(&g_pushed, g_held);
    g_held = 0;
    g_heldV = 0;
    if (g_sleepers) p_wake((void*)&g_pushed);
}
Rec* g_run;  // the run record still taking draws (null: none): see Vertices. Handed over when it has enough, or by CloseRun
void CloseRun();
void Drain() {
    if (g_workers <= 0) return;
    CloseRun();
    Publish();
    while (TakeOne()) {
    }
    if (g_meterOn && g_done != g_pushed) {
        const unsigned long long t0 = __builtin_ia32_rdtsc();
        while (g_done != g_pushed) _mm_pause();
        g_drainWaitTsc += (LONG64)(__builtin_ia32_rdtsc() - t0);
    }
    while (g_done != g_pushed) _mm_pause();
    // NICECRASH_VTXTHREADCHECK=1: what each worker wrote, compared with the main thread's result made at the draw
    // (live registers, the single-thread code): catches stale copies as well as races.
    static LONG checked;
    if (g_threadCheck) {
        static unsigned long long nOk, nBad, nRec;
        for (; checked < g_pushed; checked++) {
            const Rec& R = *g_ring[checked & (kRing - 1)];
            if (!R.expect) continue;
            nRec++;
            for (int j = 0; j < R.nJobs; j++) {
                u32 slot = !R.jobs ? (u32)j : R.H->gpu ? R.jobs[j * 3 + 1] : R.jobs[j * 2 + 1];
                if (!memcmp(R.expect + (size_t)j * R.H->stride, R.out + (size_t)slot * R.H->stride, R.H->stride)) nOk++;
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
    g_head = nullptr;
    g_rowTab = nullptr;
    g_run = nullptr;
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
void Push(Rec* r);
void CloseRun() {
    Rec* r = g_run;
    g_run = nullptr;
    if (r && r->nJobs) Push(r);
}
void Push(Rec* r) {
    static LONG doneSeen;  // the workers' count when last looked at (looking moves their cache line here)
    if (g_pushed + g_held - doneSeen >= kRing - 1) {
        Publish();
        while (g_pushed - (doneSeen = g_done) >= kRing - 1)  // the ring is full: help (the arena stays: r lives in it)
            if (!TakeOne()) _mm_pause();
    }
    g_ring[(g_pushed + g_held) & (kRing - 1)] = r;
    g_held++;
    g_heldV += r->nJobs;
    if (g_heldV >= g_pubV) Publish();
}
}  // namespace vpool

void vpool_drain() { vpool::Drain(); }

// Decode, transform, light and texture-map `count` vertices into the batch (BV's first `stride` bytes each). With
// `remap`, vertices are reused: remap[n] = vertex n's place in the batch, starting at `first` for new ones. Returns how
// many were written. With worker threads, the arithmetic of a draw into the batch may finish later (vpool_drain).

// ---- GPU transform and lighting (NICECRASH_GPUTL=1) ----
// The way Dolphin draws: this thread only decodes each vertex (GV: position, normal, colours, the generators' input
// coordinates and where its matrices are), and the vertex program (sdk/gxtev.cpp UberVS) transforms, lights and
// texture-maps it with the same arithmetic as OneVertex. The matrices of a batch's draws are copied into a palette
// (uniform buffer 0), a block per distinct set: rows 0-2 position, 3-5 normal, 6 + 3i texture generator i. The XF
// setup (projection, viewport, channels, lights, generators, post matrices) is uniform buffer 1; a batch has one,
// so a change of it ends the batch. NICECRASH_GPUTLCHECK=1 runs EmuGpu (the vertex program's arithmetic in C++) on
// every vertex and compares it with OneVertex.
struct GV {
    float pos[3], nrm[3];
    u8 c0[4], c1[4];
    float mb;         // the palette block's first vec4
    float tin[8][2];  // generator i's input coordinates (rows 5-12)
};
inline int GvStride(int nGens) { return 36 + 8 * (nGens > 0 ? nGens : 0); }
namespace gpu {
enum { kSu = 98 };  // setup vec4s (layout: BuildSetupBlock)
alignas(16) float g_su[kSu * 4];  // the current batch's setup
float* g_pal;      // the current batch's palette
int g_palN, g_palMax;
u32 g_palEpoch = 1;  // moves on when the palette is emptied (a flush)
const bool g_check = NC_ENV("NICECRASH_GPUTLCHECK") != nullptr;
struct BlockKey {
    u32 xfVer, epoch;
    int pn, n;
    u8 rows[8];
    int base;
};
BlockKey g_keys[16];  // GX has 10 position matrices: a skinned draw cycling through them all must not evict
int g_keyNext;

inline void Unpack4(u32 c, float* o) {
    o[0] = (c >> 24) / 255.0f, o[1] = ((c >> 16) & 0xFF) / 255.0f, o[2] = ((c >> 8) & 0xFF) / 255.0f, o[3] = (c & 0xFF) / 255.0f;
}
// Setup layout (vec4s): 0-2 projection (pA, pB, pC), 3-4 viewport (vOff, vScale), 5-8 per channel part
// (0 = c0 colour, 1 = c0 alpha, 2 = c1 colour, 3 = c1 alpha): material from the vertex, lighting on, ambient from the
// vertex, diffuse function; 9-12: attenuation (0 off, 1 spot, 2 specular), part present; 13-20 light masks (two per
// part); 21-22 material, 23-24 ambient registers; 25-32 light colours, 33-40 angle, 41-48 distance coefficients,
// 49-56 positions, 57-64 directions; 65-72 generators: input (0 position, 1 normal, 2 coordinates), stq, normalise,
// post; 73-96 post-transform matrices (3 rows each); 97: number of generators, any lighting.
void BuildSetupBlock(const Setup& S, float* su) {
    memset(su, 0, kSu * 16);
    auto v4 = [&](int i) { return su + i * 4; };
    _mm_storeu_ps(v4(0), S.pA);
    _mm_storeu_ps(v4(1), S.pB);
    _mm_storeu_ps(v4(2), S.pC);
    _mm_storeu_ps(v4(3), S.vOff);
    _mm_storeu_ps(v4(4), S.vScale);
    for (int p = 0; p < 4; p++) {
        int c = p >> 1;
        u32 ctl = g_gx.xf[(p & 1 ? 0x1010 : 0x100E) + c];
        float* a = v4(5 + p);
        a[0] = (float)(ctl & 1);
        a[1] = (float)((ctl >> 1) & 1);
        a[2] = (float)((ctl >> 6) & 1);
        a[3] = (float)((ctl >> 7) & 3);
        float* b = v4(9 + p);
        bool attnOn = (ctl >> 9) & 1, spot = (ctl >> 10) & 1;
        b[0] = attnOn ? (spot ? 1.0f : 2.0f) : 0.0f;
        b[1] = c < S.chans ? 1.0f : 0.0f;
        u32 mask = ((ctl >> 2) & 15) | (((ctl >> 11) & 15) << 4);
        for (int i = 0; i < 8; i++) v4(13 + p * 2)[i] = (float)((mask >> i) & 1);
    }
    for (int c = 0; c < 2; c++) {
        Unpack4(g_gx.xf[0x100C + c], v4(21 + c));
        Unpack4(g_gx.xf[0x100A + c], v4(23 + c));
    }
    for (int i = 0; i < 8; i++) {
        int b = 0x600 + i * 16;
        Unpack4(g_gx.xf[b + 3], v4(25 + i));
        for (int k = 0; k < 3; k++) {
            v4(33 + i)[k] = xff(b + 4 + k);
            v4(41 + i)[k] = xff(b + 7 + k);
            v4(49 + i)[k] = xff(b + 10 + k);
            v4(57 + i)[k] = xff(b + 13 + k);
        }
    }
    for (int i = 0; i < S.nGens; i++) {
        const Gen& g = S.g[i];
        float* a = v4(65 + i);
        a[0] = g.row == 0 ? 0.0f : g.row == 1 ? 1.0f : 2.0f;
        a[1] = g.stq;
        a[2] = g.norm;
        a[3] = S.post;
        if (S.post) {
            u32 pi = g_gx.xf[0x1050 + g.gen];
            memcpy(v4(73 + i * 3), &g_gx.xf[0x500 + (pi & 63) * 4], 48);
        }
    }
    v4(97)[0] = (float)S.nGens;
    v4(97)[1] = S.lit;
}
inline int BlockSize(int nGens) { return 6 + 3 * nGens; }
// The palette block for position/normal matrix pn and texture matrix rows `rows` under the current XF.
inline int Block(int pn, const u8* rows, int n) {
    for (int k = 0; k < 16; k++) {
        const BlockKey& e = g_keys[k];
        if (e.epoch == g_palEpoch && e.xfVer == g_xfVer && e.pn == pn && e.n == n && !memcmp(e.rows, rows, n)) return e.base;
    }
    // GpuPrepare made room for 64 blocks of the draw: one with more distinct matrices would write past the palette
    // (and the uniform buffer). Those vertices take block 0 instead (wrong matrices, no memory overwritten).
    if (g_palN + BlockSize(n) > g_palMax) {
        static int told;
        if (told++ < 5) fprintf(stderr, "[gputl] matrix palette full (%d + %d > %d vec4s)\n", g_palN, BlockSize(n), g_palMax);
        return 0;
    }
    int base = g_palN;
    g_palN += BlockSize(n);
    float* d = g_pal + base * 4;
    memcpy(d, &g_gx.xf[pn * 4], 48);
    const u32* nm = &g_gx.xf[0x400 + (pn & 31) * 3];
    for (int r = 0; r < 3; r++) {
        memcpy(d + 12 + r * 4, nm + r * 3, 12);
        d[12 + r * 4 + 3] = 0.0f;
    }
    for (int i = 0; i < n; i++) memcpy(d + 24 + i * 12, &g_gx.xf[rows[i] * 4], 48);
    BlockKey& e = g_keys[g_keyNext++ & 15];
    e.xfVer = g_xfVer, e.epoch = g_palEpoch, e.pn = pn, e.n = n, e.base = base;
    memcpy(e.rows, rows, n);
    return base;
}
// After the batch is drawn.
void Emptied() {
    g_palN = 0;
    g_palEpoch++;
}
inline void Write(const Ctx& c, const Vtx& v, int base, u8* dst) {
    const Setup& S = *c.S;
    GV& o = *(GV*)dst;
    memcpy(o.pos, v.pos, 24);  // pos, nrm
    memcpy(o.c0, v.col, 8);
    o.mb = (float)base;
    for (int i = 0; i < S.nGens; i++) {
        int row = S.g[i].row;
        if (row >= 5 && row <= 12) o.tin[i][0] = v.tex[row - 5][0], o.tin[i][1] = v.tex[row - 5][1];
        else o.tin[i][0] = o.tin[i][1] = 0.0f;
    }
}
// The vertex program's arithmetic (sdk/gxtev.cpp UberVS), for NICECRASH_GPUTLCHECK.
inline float D4(const float* r, const float* v) { return r[0] * v[0] + r[1] * v[1] + r[2] * v[2] + r[3] * v[3]; }
void EmuGpu(const GV& g, int nGens, const float* pal, const float* su, BV& o) {
    auto U = [&](int i) { return su + i * 4; };
    int b = (int)(g.mb + 0.5f);
    const float* P = pal + b * 4;
    float p4[4] = {g.pos[0], g.pos[1], g.pos[2], 1.0f};
    float eye[3] = {D4(P, p4), D4(P + 4, p4), D4(P + 8, p4)};
    float cl[4], op[4];
    for (int k = 0; k < 4; k++) cl[k] = U(0)[k] * (k < 3 ? eye[k] : 0.0f) + U(1)[k] * eye[2] + U(2)[k];
    for (int k = 0; k < 4; k++) op[k] = U(3)[k] * cl[3] + cl[k] * U(4)[k];
    memcpy(o.pos, op, 16);
    float en[3] = {0, 0, 1};
    if (U(97)[1] > 0.5f) {
        for (int r = 0; r < 3; r++) en[r] = P[12 + r * 4] * g.nrm[0] + P[13 + r * 4] * g.nrm[1] + P[14 + r * 4] * g.nrm[2];
        float l = sqrtf(en[0] * en[0] + en[1] * en[1] + en[2] * en[2]);
        if (l > 0) en[0] /= l, en[1] /= l, en[2] /= l;
    }
    for (int c = 0; c < 2; c++) {
        const u8* vb = c ? g.c1 : g.c0;
        float vc[4] = {vb[0] / 255.0f, vb[1] / 255.0f, vb[2] / 255.0f, vb[3] / 255.0f}, res[4];
        for (int part = 0; part < 2; part++) {
            int p = c * 2 + part;
            const float *cfg = U(5 + p), *cfg2 = U(9 + p);
            float mat[4], r[4];
            for (int k = 0; k < 4; k++) mat[k] = cfg[0] > 0.5f ? vc[k] : U(21 + c)[k];
            memcpy(r, mat, 16);
            if (cfg[1] > 0.5f) {
                float lacc[4];
                for (int k = 0; k < 4; k++) lacc[k] = cfg[2] > 0.5f ? vc[k] : U(23 + c)[k];
                for (int i = 0; i < 8; i++) {
                    if (U(13 + p * 2 + (i >> 2))[i & 3] < 0.5f) continue;
                    float ld[3] = {U(49 + i)[0] - eye[0], U(49 + i)[1] - eye[1], U(49 + i)[2] - eye[2]};
                    float dist2 = ld[0] * ld[0] + ld[1] * ld[1] + ld[2] * ld[2], dist = sqrtf(dist2);
                    if (dist > 0) ld[0] /= dist, ld[1] /= dist, ld[2] /= dist;
                    float attn = 1.0f;
                    if (cfg2[0] > 0.5f) {
                        const float *cosA = U(33 + i), *dk = U(41 + i), *dir = U(57 + i);
                        float a, den;
                        if (cfg2[0] < 1.5f) {
                            a = ld[0] * dir[0] + ld[1] * dir[1] + ld[2] * dir[2];
                            a = a > 0 ? a : 0;
                            den = dk[0] + dk[1] * dist + dk[2] * dist2;
                        } else {
                            a = (en[0] * ld[0] + en[1] * ld[1] + en[2] * ld[2]) >= 0 ? en[0] * dir[0] + en[1] * dir[1] + en[2] * dir[2] : 0;
                            a = a > 0 ? a : 0;
                            den = dk[0] + dk[1] * a + dk[2] * a * a;
                        }
                        float num = cosA[0] + cosA[1] * a + cosA[2] * a * a;
                        attn = (num > 0 ? num : 0) / (den != 0 ? den : 1e-6f);
                    }
                    float dif = 1.0f;
                    if (cfg[3] > 0.5f) {
                        dif = ld[0] * en[0] + ld[1] * en[1] + ld[2] * en[2];
                        if (cfg[3] > 1.5f && cfg[3] < 2.5f && dif < 0) dif = 0;
                    }
                    for (int k = 0; k < 4; k++) lacc[k] += attn * dif * U(25 + i)[k];
                }
                for (int k = 0; k < 4; k++) r[k] = mat[k] * (lacc[k] < 0 ? 0 : lacc[k] > 1 ? 1 : lacc[k]);
            }
            if (part == 0) res[0] = r[0], res[1] = r[1], res[2] = r[2];
            else res[3] = r[3];
        }
        if (U(9 + c * 2)[1] < 0.5f) res[0] = res[1] = res[2] = res[3] = 1.0f;
        u8* out = c ? o.c1 : o.c0;
        for (int k = 0; k < 4; k++) out[k] = (u8)(res[k] * 255.0f + 0.5f);
    }
    for (int i = 0; i < nGens; i++) {
        const float* gc = U(65 + i);
        float in[4];
        if (gc[0] < 0.5f) in[0] = g.pos[0], in[1] = g.pos[1], in[2] = g.pos[2], in[3] = 1;
        else if (gc[0] < 1.5f) in[0] = g.nrm[0], in[1] = g.nrm[1], in[2] = g.nrm[2], in[3] = 1;
        else in[0] = g.tin[i][0], in[1] = g.tin[i][1], in[2] = 1, in[3] = 1;
        const float* T = P + 24 + i * 12;
        float q[3] = {D4(T, in), D4(T + 4, in), D4(T + 8, in)};
        if (gc[1] < 0.5f) q[2] = 1.0f;
        if (gc[3] > 0.5f) {
            if (gc[2] > 0.5f) {
                float l = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]);
                if (l > 0) q[0] /= l, q[1] /= l, q[2] /= l;
            }
            float q4[4] = {q[0], q[1], q[2], 1.0f};
            const float* M = U(73 + i * 3);
            q[0] = D4(M, q4), q[1] = D4(M + 4, q4), q[2] = D4(M + 8, q4);
        }
        if (gc[1] > 0.5f && q[2] != 0) q[0] /= q[2], q[1] /= q[2];
        o.tc[i][0] = q[0];
        o.tc[i][1] = q[1];
    }
}
void CheckVertex(const Ctx& c, const Vtx& v0, const u8* data, const GV& g) {
    static unsigned long long ok, bad;
    Ctx cc = c;
    Vtx v = v0;
    alignas(16) u8 ref[sizeof(BV)], got[sizeof(BV)];
    OneVertex(cc, v, data, ref);
    EmuGpu(g, c.S->nGens, g_pal, g_su, *(BV*)got);
    const BV &a = *(BV*)ref, &b = *(BV*)got;
    auto close = [](float x, float y) { return (x != x && y != y) || fabsf(x - y) <= 1e-3f * fmaxf(1.0f, fmaxf(fabsf(x), fabsf(y))); };
    bool same = true;
    for (int k = 0; k < 4; k++) same = same && close(a.pos[k], b.pos[k]);
    for (int k = 0; k < 4; k++) same = same && abs(a.c0[k] - b.c0[k]) <= 2 && abs(a.c1[k] - b.c1[k]) <= 2;
    for (int i = 0; i < c.S->nGens; i++) same = same && close(a.tc[i][0], b.tc[i][0]) && close(a.tc[i][1], b.tc[i][1]);
    if (same) ok++;
    else if (bad++ < 30) {
        fprintf(stderr, "[gputl] pos %g %g %g %g | %g %g %g %g c0 %02x%02x%02x%02x|%02x%02x%02x%02x c1 %02x%02x%02x%02x|%02x%02x%02x%02x",
                a.pos[0], a.pos[1], a.pos[2], a.pos[3], b.pos[0], b.pos[1], b.pos[2], b.pos[3], a.c0[0], a.c0[1], a.c0[2], a.c0[3],
                b.c0[0], b.c0[1], b.c0[2], b.c0[3], a.c1[0], a.c1[1], a.c1[2], a.c1[3], b.c1[0], b.c1[1], b.c1[2], b.c1[3]);
        for (int i = 0; i < c.S->nGens; i++) fprintf(stderr, " tc%d %g %g|%g %g", i, a.tc[i][0], a.tc[i][1], b.tc[i][0], b.tc[i][1]);
        fprintf(stderr, " lit %d gens %d\n", c.S->lit, c.S->nGens);
    }
    static int at;
    if (g_frameNo / 300 != at) {
        at = g_frameNo / 300;
        fprintf(stderr, "[gputl] frame %d: %llu vertices the same, %llu different\n", g_frameNo, ok, bad);
    }
}
}  // namespace gpu

namespace vpool {
void RunGpu(const Rec& R) {
    const Head& H = *R.H;
    Ctx c{};
    c.S = H.S;
    c.act = H.act;
    c.nAct = H.nAct;
    Vtx v;
    VtxDefaults(v, H.defPn);
    for (int j = 0; j < R.nJobs; j++) {
        const u32* jb = R.jobs + j * 3;
        Decode(c, v, R.data + (size_t)jb[0] * H.size);
        gpu::Write(c, v, (int)jb[2], R.out + (size_t)jb[1] * H.stride);
    }
}
}  // namespace vpool

// Before a GPU batch draw takes its room: a different setup or a palette without room for the draw's blocks ends
// the batch (gxr_flush_batch).
void GpuPrepare(int vat, int count, const u8* data, bool tev, bool texOn, int texCoord, int nTex) {
    Layout& L = g_layout[vat];
    if (L.ver != g_cpVer || L.frame != g_frameNo) BuildLayout(L, vat, count, data);
    Setup& S = g_setup;
    int key = tev | texOn << 1 | texCoord << 2 | nTex << 8;
    if (S.ver != g_xfSetVer || S.key != key) {
        BuildSetup(S, tev, texOn, texCoord, nTex, key);
        alignas(16) float su[gpu::kSu * 4];
        gpu::BuildSetupBlock(S, su);
        if (memcmp(su, gpu::g_su, sizeof su)) {
            if (g_batchN) gxr_flush_batch();
            memcpy(gpu::g_su, su, sizeof su);
        }
    }
    bool perVtx = L.pnDirect;
    for (int i = 0; i < S.nGens; i++) perVtx = perVtx || L.texMtxOff[S.g[i].gen] >= 0;
    int need = gpu::BlockSize(S.nGens) * (perVtx ? (count < 64 ? count : 64) : 1);
    if (gpu::g_palN + need > gpu::g_palMax) gxr_flush_batch();
}

// A record's head (and the setup's copy it points to): the last one again when nothing it was made from has changed
// (the matrices: g_xfVer; the setup: its copy; the attributes: this build of this layout, and the setup).
const int kRunCap = 64;  // a run record's room, in vertices (it is handed over at vpool::g_pubV)
static const Head* MakeHead(const Layout& L, const Setup& S, const Ctx& c, int vat, int stride, int nAct, const Attr* act,
                            bool gpuTL, bool share) {
    if (!vpool::g_snap || vpool::g_snapVer != S.ver || vpool::g_snapKey != S.key) {
        Setup* cp = (Setup*)vpool::Alloc(sizeof(Setup));
        *cp = S;
        vpool::g_snap = cp;
        vpool::g_snapVer = S.ver;
        vpool::g_snapKey = S.key;
    }
    const u32 hk[5] = {g_xfVer, g_layoutBuilds, (u32)vat, (u32)stride, (u32)gpuTL};
    const Head* H = vpool::g_head;
    if (!share || !H || H->S != vpool::g_snap || memcmp(hk, vpool::g_headKey, sizeof hk)) {
        Head* N = (Head*)vpool::Alloc(sizeof(Head));
        N->gpu = gpuTL;
        N->S = vpool::g_snap;
        N->size = L.size;
        N->nAct = nAct;
        memcpy(N->act, act, sizeof(Attr) * nAct);
        N->defPn = L.defPn;
        N->stride = stride;
        if (!gpuTL) {
            N->pos = *c.pos;
            for (int i = 0; i < S.nGens; i++) {
                N->tmOff[i] = c.tm[i];
                if (c.tm[i] < 0) N->tm[i] = *c.tmc[i];
            }
            N->pnDirect = c.pnDirect;
            N->perVtxTm = c.perVtxTm;
            N->lit = S.lit;
            if (S.lit) EyeMatrices(L.defPn, N->pm, N->nm);
        }
        H = N;
        vpool::g_head = share ? N : nullptr;
        memcpy(vpool::g_headKey, hk, sizeof hk);
    }
    return H;
}

// The matrix rows a record's vertices pick by index (skinned draws), copied for the workers. The copies are shared by
// the draws that follow with the same matrices (g_xfVer): a copy is made once, and a worker reads only the rows its own
// record uses, which were there before it was handed over. Before, each draw copied all of its rows again.
// NICECRASH_VTXOLDROWS=1: a table per draw.
static RowSnap** RowTable(unsigned long long rowMask, bool lit) {
    static const bool oldRows = NC_ENV("NICECRASH_VTXOLDROWS") != nullptr;
    if (oldRows || !vpool::g_rowTab || vpool::g_rowTabXf != g_xfVer) {
        vpool::g_rowTab = (RowSnap**)vpool::Alloc(64 * sizeof(void*));
        memset(vpool::g_rowTab, 0, 64 * sizeof(void*));
        vpool::g_rowTabXf = g_xfVer;
        vpool::g_rowTabLit = 0;
    }
    RowSnap** rows = vpool::g_rowTab;
    for (unsigned long long m = rowMask; m; m &= m - 1) {  // the rows this draw uses: a few of the 64
        const int r = __builtin_ctzll(m);
        if (!rows[r]) {
            RowSnap* q = (RowSnap*)vpool::Alloc(sizeof(RowSnap));
            q->c = Matrix(r);
            rows[r] = q;
        }
        if (lit && !((vpool::g_rowTabLit >> r) & 1)) {
            EyeMatrices(r, rows[r]->pm, rows[r]->nm);
            vpool::g_rowTabLit |= 1ull << r;
        }
    }
    return rows;
}

int Vertices(int vat, int count, const u8* data, u8* out, int stride, bool tev, bool texOn, int texCoord, int nTex,
             unsigned* remap, unsigned first, bool gpuTL) {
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
    const bool cpuMtx = !gpuTL || gpu::g_check;  // the GPU path takes the matrices from XF memory (gpu::Block)
    c.pos = cpuMtx ? &Matrix(L.defPn) : nullptr;
    c.pnDirect = L.pnDirect;
    for (int i = 0; i < S.nGens; i++) {
        int g = S.g[i].gen;
        c.tm[i] = L.texMtxOff[g];
        if (c.tm[i] >= 0) c.perVtxTm = true;
        else if (cpuMtx) c.tmc[i] = &Matrix(L.defTex[g]);
    }
    static u32 lastCp, lastXf;
    static int lastVat, lastKey;
    if (lastCp != g_cpVer || lastXf != g_xfVer || lastVat != vat || lastKey != key) {
        lastCp = g_cpVer, lastXf = g_xfVer, lastVat = vat, lastKey = key;
        g_reuse++;
    }
    static const bool noReuse = NC_ENV("NICECRASH_VTXNOREUSE") != nullptr;  // experiment: workers do repeats too
    const bool reuse = remap && L.size <= 16 && !(noReuse && vpool::g_workers > 0);
    // A worker takes the draw when it is a batch draw with the default matrices only.
    // Draws with per-vertex matrices (skinned meshes) go to the workers too (NICECRASH_VTXROWS=0: they stay on this
    // thread, as they did with one worker). With a record and a copy of its rows per draw that cost this thread more
    // than one worker saved; in run records with the shared row table it gains a little (laptop, 2026-12-19, three
    // pairs with one worker: 57.0-57.5 fps and pacing 84-85% with, 56.1-57.2 and 76-83% without).
    static const char* rowsEnv = NC_ENV("NICECRASH_VTXROWS");
    const bool rowsWanted = c.pnDirect || c.perVtxTm;
    // With GPU transform and lighting the workers only decode, which cost the render thread more in records than it
    // saved on a four-core PC (render thread 21.5 -> 24.2 ms a race frame): only with NICECRASH_GPUTLWORKERS=1.
    static const bool gpuWorkers = NC_ENV("NICECRASH_GPUTLWORKERS") != nullptr;
    const bool deferred = remap && (gpuTL ? gpuWorkers && !gpu::g_check : true) && vpool::On() &&
                          (gpuTL ? true
                                 : (!rowsWanted || (rowsEnv ? *rowsEnv == '1' : true)));
    u32* jobs = nullptr;
    bool roomy = deferred && vpool::Reserve((size_t)count * 12 + sizeof(Rec) + sizeof(Head) + (size_t)(count > kRunCap ? count : kRunCap) * (L.size + (g_threadCheck ? stride : 0)) + 16 + sizeof(Setup) +
                                            (rowsWanted ? 64 * (sizeof(RowSnap) + 64) + 64 * sizeof(void*) : 0) +
                                            (g_threadCheck ? (size_t)count * stride + sizeof(BV) : 0));
    const bool defer = deferred && roomy;
    // A run record: the new vertices of the draws that follow each other in a batch with the same head, their bytes
    // one after the other, for the batch's next places in order. Before, each draw made a record of its own (a copy
    // of all its bytes, a list of which are new and where they go, some five cache lines for four new vertices), and
    // the records' own cost was a good part of both threads' vertex time. NICECRASH_VTXOLDRUN=1: a record per draw.
    static const bool oldRun = NC_ENV("NICECRASH_VTXOLDRUN") != nullptr;
    static const bool oldRec = NC_ENV("NICECRASH_VTXOLDREC") != nullptr;
    static const bool oldRows = NC_ENV("NICECRASH_VTXOLDROWS") != nullptr;
    const bool run = defer && !gpuTL && !(rowsWanted && oldRows) && !oldRun && !oldRec;
    Rec* runRec = nullptr;
    u8* runAt = nullptr;
    int runN0 = 0;
    if (run) {
        const Head* H = MakeHead(L, S, c, vat, stride, nAct, act, false, true);
        const RowSnap* const* rows = rowsWanted ? RowTable(0, false) : nullptr;  // filled in below, before the hand-over
        Rec* R = vpool::g_run;
        if (R && (R->H != H || R->rows != rows || R->out + (size_t)R->nJobs * stride != out || R->nJobs + count > R->cap)) {
            vpool::CloseRun();
            R = nullptr;
        }
        if (!R) {
            R = (Rec*)vpool::Alloc(sizeof(Rec));
            R->cap = count > kRunCap ? count : kRunCap;
            R->H = H;
            R->data = (u8*)vpool::Alloc((size_t)R->cap * L.size + 16);
            R->jobs = nullptr;
            R->nJobs = 0;
            R->out = out;
            R->rows = rows;
            R->expect = g_threadCheck ? (u8*)vpool::Alloc((size_t)R->cap * stride + sizeof(BV)) : nullptr;
            vpool::g_run = R;
        }
        runRec = R;
        runN0 = R->nJobs;
        runAt = (u8*)R->data + (size_t)R->nJobs * L.size;
    } else if (defer) {
        vpool::CloseRun();  // records keep the order of the draws
        jobs = (u32*)vpool::Alloc((size_t)count * (gpuTL ? 12 : 8));
    }
    u32 keyMask[4];
    for (int i = 0; i < 4; i++) {
        int left = L.size - i * 4;
        keyMask[i] = left <= 0 ? 0 : left >= 4 ? ~0u : (1u << (left * 8)) - 1;
    }
    Vtx v;
    VtxDefaults(v, L.defPn);
    const u8* data0 = data;
    unsigned long long rowMask = 0;
    int gpuBase = -1;
    u8 gpuRows[8];
    if (gpuTL) {
        for (int i = 0; i < S.nGens; i++) gpuRows[i] = (u8)L.defTex[S.g[i].gen];
        if (!rowsWanted) gpuBase = gpu::Block(L.defPn, gpuRows, S.nGens);
    }
    static const char* shortRun = NC_ENV("NICECRASH_VTXSHORT");  // =0: the general loop for these too
    if (!(shortRun && *shortRun == '0') && run && reuse && !rowsWanted && L.size >= 1 && L.size <= 4) {
        switch (L.size) {
        case 1: written = ShortRun<1>(count, data, runAt, remap, first); break;
        case 2: written = ShortRun<2>(count, data, runAt, remap, first); break;
        case 3: written = ShortRun<3>(count, data, runAt, remap, first); break;
        case 4: written = ShortRun<4>(count, data, runAt, remap, first); break;
        }
    } else for (int n = 0; n < count; n++, data += L.size) {
        u32 k[4];
        if (reuse) {
            // Whole words, masked to the vertex's size (gxi_flush pads its buffer, so the last one may read past the
            // end). Copying the odd bytes instead stalled every vertex on its own partial store.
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
        if (defer && gpuTL) {
            int base = gpuBase;
            if (rowsWanted) {
                int pn = c.pnDirect ? data[0] & 63 : L.defPn;
                for (int i = 0; i < S.nGens; i++)
                    if (c.tm[i] >= 0) gpuRows[i] = data[c.tm[i]] & 63;
                base = gpu::Block(pn, gpuRows, S.nGens);
            }
            jobs[written * 3] = (u32)n;
            jobs[written * 3 + 1] = (u32)written;
            jobs[written * 3 + 2] = (u32)base;
        } else if (run) {
            if (reuse) memcpy(runAt, k, 16);  // the masked words read above; the record has the room
            else memcpy(runAt, data, (size_t)L.size);
            runAt += L.size;
            if (rowsWanted) {
                if (c.pnDirect) rowMask |= 1ull << (data[0] & 63);
                if (c.perVtxTm)
                    for (int i = 0; i < S.nGens; i++)
                        if (c.tm[i] >= 0) rowMask |= 1ull << (data[c.tm[i]] & 63);
            }
        } else if (defer) {
            if (rowsWanted) {
                if (c.pnDirect) rowMask |= 1ull << (data[0] & 63);
                if (c.perVtxTm)
                    for (int i = 0; i < S.nGens; i++)
                        if (c.tm[i] >= 0) rowMask |= 1ull << (data[c.tm[i]] & 63);
            }
            jobs[written * 2] = (u32)n;
            jobs[written * 2 + 1] = (u32)written;
        } else if (gpuTL) {
            int base = gpuBase;
            if (rowsWanted) {
                int pn = c.pnDirect ? data[0] & 63 : L.defPn;
                for (int i = 0; i < S.nGens; i++)
                    if (c.tm[i] >= 0) gpuRows[i] = data[c.tm[i]] & 63;
                base = gpu::Block(pn, gpuRows, S.nGens);
            }
            Vtx before;
            if (gpu::g_check) before = v;
            Decode(c, v, data);
            u8* dst = out + (size_t)written * stride;
            gpu::Write(c, v, base, dst);
            if (gpu::g_check) gpu::CheckVertex(c, before, data, *(GV*)dst);
        } else {
            OneVertex(c, v, data, out + (size_t)written * stride);
        }
        written++;
    }
    static const int ceil = NC_ENV("NICECRASH_VTXCEIL") ? atoi(NC_ENV("NICECRASH_VTXCEIL")) : 0;  // experiment: no record
    if (ceil && defer && written) {
        memset(out, 0, (size_t)written * stride);
        g_nDeferred += written;
        return written;
    }
    if (run) {
        Rec* R = runRec;
        if (rowMask) RowTable(rowMask, S.lit);
        if (g_threadCheck && written) {
            Vtx w;
            VtxDefaults(w, L.defPn);
            for (int j = 0; j < written; j++)
                OneVertex(c, w, R->data + (size_t)(runN0 + j) * L.size, R->expect + (size_t)(runN0 + j) * stride);
        }
        R->nJobs = runN0 + written;
        if (R->nJobs >= vpool::g_pubV) vpool::CloseRun();
    } else if (defer && written) {
        Rec* R = (Rec*)vpool::Alloc(sizeof(Rec));
        u8* bytes = (u8*)vpool::Alloc((size_t)count * L.size + 16);
        memcpy(bytes, data0, (size_t)count * L.size);
        const Head* H = MakeHead(L, S, c, vat, stride, nAct, act, gpuTL, !rowsWanted && !oldRec);
        R->H = H;
        R->data = bytes;
        R->jobs = jobs;
        R->nJobs = written;
        R->out = out;
        R->rows = nullptr;
        R->expect = nullptr;
        if (gpuTL) {
            if (g_threadCheck) {
                R->expect = (u8*)vpool::Alloc((size_t)written * stride + sizeof(GV));
                Vtx w;
                VtxDefaults(w, L.defPn);
                for (int j = 0; j < written; j++) {
                    Decode(c, w, data0 + (size_t)jobs[j * 3] * L.size);
                    gpu::Write(c, w, (int)jobs[j * 3 + 2], R->expect + (size_t)j * stride);
                }
            }
        } else {
            if (rowsWanted) {
                R->rows = RowTable(rowMask, S.lit);
            }
            if (g_threadCheck) {
                R->expect = (u8*)vpool::Alloc((size_t)written * stride + sizeof(BV));
                Vtx w;
                VtxDefaults(w, L.defPn);
                for (int j = 0; j < written; j++)
                    OneVertex(c, w, data0 + (size_t)jobs[j * 2] * L.size, R->expect + (size_t)j * stride);
            }
        }
        vpool::Push(R);
    }
    (defer ? g_nDeferred : g_nInline) += written;
    return written;
}

}  // namespace fastv
