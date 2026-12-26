// GX renderer, step 1: fixed-function OpenGL on the thread that owns the window (the game's main thread).
// Vertices are decoded with the CP vertex formats, transformed on the CPU exactly as the GX transform unit does
// (XF position matrix, projection, viewport), and drawn into the window's back buffer, which plays the EFB
// (640x480, scaled to the window). Textures come from the BP texture registers and memory (lib/texture.cpp
// decoders; C4/C8 with TLUTs loaded into a host TMEM). TEV is approximated (vertex colour x texture); blending,
// depth, alpha test and scissor follow the BP registers. A display copy (EFB -> XFB) presents the frame.
// Register layouts follow public GX documentation (YAGCD, Dolphin's VideoCommon); this code is the port's own.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include "glq.h"  // after gl.h: the calls go through the GL thread's wrappers
#include "gxsync.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>
#include "env.h"
#include "gxinterp.h"
#include "texture.h"
#include "gxtev.h"
#include "xfb.h"
#include "texpack.h"
#include "prompts.h"
#include "uiscale.h"
extern "C" void port_trace(const char* what, unsigned a, unsigned b);  // runtime/trace.cpp (NICECRASH_TRACE)
#include "hostcfg.h"
#include "gpuclass.h"
#include "settings.h"

#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif
#ifndef GL_MIRRORED_REPEAT
#define GL_MIRRORED_REPEAT 0x8370
#endif

extern "C" void sdk_vi_present_now();  // sdk/vi.cpp: swap buffers
u32 sdk_vi_retrace_count();  // sdk/vi.cpp (C++ linkage; extern "C" here left it to a link stub returning 0)
extern "C" void sdk_vi_note_copy();
extern "C" void sdk_vi_window_size(int* w, int* h);

namespace {

int g_frameNo;  // display copies so far
// NICECRASH_DRAWLOG=<retrace frame>: log the draws of the first frame presented on or after it.
int g_logFrame = -1;  // display copy being logged
bool LogThisFrame() {
    static int want = NC_ENV("NICECRASH_DRAWLOG") ? atoi(NC_ENV("NICECRASH_DRAWLOG")) : -1;
    if (want >= 0 && g_logFrame < 0 && (int)sdk_vi_retrace_count() >= want) g_logFrame = g_frameNo;
    return g_frameNo == g_logFrame;
}

const int EFB_W = 640, EFB_H = 528;  // EFB is 640 wide, up to 528 lines; the game uses 640x480

inline u32 be32(const u8* p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
inline u16 be16(const u8* p) { return (u16)(p[0] << 8 | p[1]); }
inline float f32of(u32 v) {
    float f;
    memcpy(&f, &v, 4);
    return f;
}
inline float xff(int addr) { return f32of(g_gx.xf[addr]); }

// Physical GX address (as written to CP array bases and BP image addresses) -> host pointer in mapped MEM1/MEM2.
inline const u8* Phys(u32 a) {
    a &= 0x3FFFFFFF;
    return (const u8*)(uintptr_t)(a | 0x80000000u);
}

// Is [p, p+n) inside mapped Wii memory (MEM1 24 MB at 0x80000000, MEM2 64 MB at 0x90000000)? A stray address in
// the GPU's registers only drew garbage on the Wii; here reading the unmapped gap would crash the game, so such a
// texture, palette, vertex or copy is skipped instead (said in the log, the first few times).
inline bool HostOk(const void* p, size_t n) {
    unsigned long long a = (uintptr_t)p, e = a + n;
    return (a >= 0x80000000ull && e <= 0x81800000ull) || (a >= 0x90000000ull && e <= 0x94000000ull);
}
inline bool PhysOk(const char* what, u32 a, size_t n) {
    if (HostOk(Phys(a), n)) return true;
    static int told;
    if (told++ < 10) fprintf(stderr, "[gx] %s at %08x (+%u bytes) is outside Wii memory: skipped\n", what, a, (unsigned)n);
    return false;
}

struct VtxFmt {
    int posCnt, posFmt, posFrac;
    int nrmCnt, nrmFmt, nrmIdx3;
    int colFmt[2];
    int texCnt[8], texFmt[8], texFrac[8];
};

VtxFmt Fmt(int vat) {
    u32 a = g_gx.cp[0x70 + vat], b = g_gx.cp[0x80 + vat], c = g_gx.cp[0x90 + vat];
    VtxFmt f;
    f.posCnt = (a & 1) ? 3 : 2;
    f.posFmt = (a >> 1) & 7;
    f.posFrac = (a >> 4) & 31;
    f.nrmCnt = (a >> 9) & 1 ? 9 : 3;
    f.nrmFmt = (a >> 10) & 7;
    f.nrmIdx3 = (a >> 31) & 1;
    f.colFmt[0] = (a >> 14) & 7;
    f.colFmt[1] = (a >> 18) & 7;
    f.texCnt[0] = (a >> 21) & 1; f.texFmt[0] = (a >> 22) & 7; f.texFrac[0] = (a >> 25) & 31;
    f.texCnt[1] = b & 1;         f.texFmt[1] = (b >> 1) & 7;  f.texFrac[1] = (b >> 4) & 31;
    f.texCnt[2] = (b >> 9) & 1;  f.texFmt[2] = (b >> 10) & 7; f.texFrac[2] = (b >> 13) & 31;
    f.texCnt[3] = (b >> 18) & 1; f.texFmt[3] = (b >> 19) & 7; f.texFrac[3] = (b >> 22) & 31;
    f.texCnt[4] = (b >> 27) & 1; f.texFmt[4] = (b >> 28) & 7; f.texFrac[4] = c & 31;
    f.texCnt[5] = (c >> 5) & 1;  f.texFmt[5] = (c >> 6) & 7;  f.texFrac[5] = (c >> 9) & 31;
    f.texCnt[6] = (c >> 14) & 1; f.texFmt[6] = (c >> 15) & 7; f.texFrac[6] = (c >> 18) & 31;
    f.texCnt[7] = (c >> 23) & 1; f.texFmt[7] = (c >> 24) & 7; f.texFrac[7] = (c >> 27) & 31;
    return f;
}

const int kCompSize[8] = {1, 1, 2, 2, 4, 0, 0, 0};
const int kColSize[8] = {2, 3, 4, 2, 3, 4, 0, 0};

inline u16 le16(const u8* p) { return (u16)(p[1] << 8 | p[0]); }
inline u32 le32(const u8* p) { return (u32)p[3] << 24 | (u32)p[2] << 16 | (u32)p[1] << 8 | p[0]; }

// Vertex arrays (indexed attributes) are in HOST byte order: the game's disc data is little-endian and the port
// skips the Wii loader's byte swaps, and arrays the CPU builds are native too. Direct attributes come through the
// FIFO, which the SDK writes big-endian. NICECRASH_ARRAYBE=1 reads arrays big-endian (as the Wii GPU does).
inline float ReadComp(const u8* p, int fmt, float scale, bool le) {
    switch (fmt) {
    case 0: return p[0] * scale;
    case 1: return (s8)p[0] * scale;
    case 2: return (le ? le16(p) : be16(p)) * scale;
    case 3: return (s16)(le ? le16(p) : be16(p)) * scale;
    default: return f32of(le ? le32(p) : be32(p));
    }
}

__attribute__((always_inline)) inline void ReadColor(const u8* p, int fmt, u8 out[4], bool le) {
    switch (fmt) {
    case 0: {  // RGB565
        u16 v = le ? le16(p) : be16(p);
        out[0] = (u8)(((v >> 11) & 31) * 255 / 31); out[1] = (u8)(((v >> 5) & 63) * 255 / 63);
        out[2] = (u8)((v & 31) * 255 / 31); out[3] = 255;
        break;
    }
    case 1: out[0] = p[0]; out[1] = p[1]; out[2] = p[2]; out[3] = 255; break;  // RGB8
    case 2:  // RGBX8: a host-order array holds the colour as a native u32 word (bytes reversed)
        if (le) { out[0] = p[3]; out[1] = p[2]; out[2] = p[1]; }
        else { out[0] = p[0]; out[1] = p[1]; out[2] = p[2]; }
        out[3] = 255;
        break;
    case 3: {  // RGBA4
        u16 v = le ? le16(p) : be16(p);
        out[0] = (u8)((v >> 12) * 17); out[1] = (u8)(((v >> 8) & 15) * 17);
        out[2] = (u8)(((v >> 4) & 15) * 17); out[3] = (u8)((v & 15) * 17);
        break;
    }
    case 4: {  // RGBA6
        u32 v = (u32)p[0] << 16 | (u32)p[1] << 8 | p[2];
        out[0] = (u8)(((v >> 18) & 63) * 255 / 63); out[1] = (u8)(((v >> 12) & 63) * 255 / 63);
        out[2] = (u8)(((v >> 6) & 63) * 255 / 63); out[3] = (u8)((v & 63) * 255 / 63);
        break;
    }
    default:  // RGBA8 (word-reversed in a host-order array, as RGBX8)
        if (le) { out[0] = p[3]; out[1] = p[2]; out[2] = p[1]; out[3] = p[0]; }
        else { out[0] = p[0]; out[1] = p[1]; out[2] = p[2]; out[3] = p[3]; }
        break;
    }
}

struct Vtx {
    float pos[3];
    float nrm[3];  // object-space normal (lighting, normal texgen), (0, 0, 1) when the format has none
    u8 col[2][4];
    float tex[8][2];
    int pnmtx;
    int texmtx[8];
};

// ---- textures ----
u8 g_tmem[1 << 20];  // host TMEM for TLUTs (byte-addressed)

struct GLTex {
    GLuint id;
    u32 sum;
    int w, h;
    int frame = -1;  // display frame of the last checksum (memory is checked once per frame)
    bool replaced = false;  // uploaded from a texture pack (bigger than w x h, with mip levels)
    u32 params = ~0u;       // wrap and filter settings last given to GL
    bool mips = false;      // with the game's own mip levels (UploadGameMips)
    int changes = 0;        // content changes at this address: > 3 = a moving picture (movie planes), not packed
    bool scaling = false;   // a bigger image of it is being made (uiscale_take)
    bool packing = false;   // its texture pack image is being loaded (texpack_take)
};
std::unordered_map<unsigned long long, GLTex> g_texCache;

u32 Checksum(const u8* p, size_t n) {
    u32 h = 2166136261u;
    size_t step = n > 4096 ? n / 1024 : 1;
    for (size_t i = 0; i < n; i += step) h = (h ^ p[i]) * 16777619u;
    return h ^ (u32)n;
}

void DecodeCI(int fmt, const u8* src, int w, int h, const u8* tlut, int tlutFmt, std::vector<u8>& out) {
    out.assign((size_t)w * h * 4, 0);
    auto pal = [&](int idx, u8* o) {
        u16 v = be16(tlut + idx * 2);
        if (tlutFmt == 0) {  // IA8
            o[0] = o[1] = o[2] = (u8)(v & 0xFF); o[3] = (u8)(v >> 8);
        } else if (tlutFmt == 1) {  // RGB565
            o[0] = (u8)(((v >> 11) & 31) * 255 / 31); o[1] = (u8)(((v >> 5) & 63) * 255 / 63);
            o[2] = (u8)((v & 31) * 255 / 31); o[3] = 255;
        } else {  // RGB5A3
            if (v & 0x8000) {
                o[0] = (u8)(((v >> 10) & 31) * 255 / 31); o[1] = (u8)(((v >> 5) & 31) * 255 / 31);
                o[2] = (u8)((v & 31) * 255 / 31); o[3] = 255;
            } else {
                o[0] = (u8)(((v >> 8) & 15) * 17); o[1] = (u8)(((v >> 4) & 15) * 17); o[2] = (u8)((v & 15) * 17);
                o[3] = (u8)(((v >> 12) & 7) * 255 / 7);
            }
        }
    };
    auto put = [&](int x, int y, int idx) {
        if (x < w && y < h) pal(idx, &out[((size_t)y * w + x) * 4]);
    };
    if (fmt == 8) {  // C4: 8x8 tiles, high nibble first
        for (int by = 0; by < h; by += 8)
            for (int bx = 0; bx < w; bx += 8)
                for (int y = 0; y < 8; y++)
                    for (int x = 0; x < 8; x += 2, src++) {
                        put(bx + x, by + y, *src >> 4);
                        put(bx + x + 1, by + y, *src & 15);
                    }
    } else if (fmt == 9) {  // C8: 8x4 tiles
        for (int by = 0; by < h; by += 4)
            for (int bx = 0; bx < w; bx += 8)
                for (int y = 0; y < 4; y++)
                    for (int x = 0; x < 8; x++, src++) put(bx + x, by + y, *src);
    } else {  // C14X2: 4x4 tiles of u16
        for (int by = 0; by < h; by += 4)
            for (int bx = 0; bx < w; bx += 4)
                for (int y = 0; y < 4; y++)
                    for (int x = 0; x < 4; x++, src += 2) put(bx + x, by + y, be16(src) & 0x3FFF);
    }
}

// ---- EFB -> texture copies ----
// A texture copy (BP 0x52 without the XFB bit) renders into the EFB and copies a rectangle into RAM as a texture.
// The port keeps the copy as a host texture at window resolution, keyed by its RAM address (Dolphin's "EFB copies
// to texture only"). The RAM is not written: a texture bound at that address uses the host copy while the RAM there
// still holds what it held at copy time (a checksum), so a disc texture loaded over it later wins.
struct EfbCopy {
    GLuint id;
    u32 ramSum;
    size_t bytes;
    int pending = 0;  // GPU copies whose RAM image is still being read back (see ResolveCopies)
    int tw = 0, th = 0;  // host texture size
    int frame = -1;  // display frame the RAM was last found unchanged
    int written = -1;  // last copy into this texture, independent of the last bind
    u32 serial = 0;  // copies made into it
    bool noRam = false;  // the last copy made no RAM image (CopyRamWanted)
    GLenum ifmt = 0;     // the host texture's internal format (CopyTexFormat)
};
u32 g_bindTok[4];  // what the last texture bind bound: kind, GL texture, content (checksum or copy serial), sampling
std::unordered_map<u32, EfbCopy> g_efbCopies;

// Bits per texel of each copy format (BP 0x52 "real format"; colour and Z names share the numbers).
const int kCopyBpp[16] = {4, 8, 8, 16, 16, 16, 32, 8, 8, 8, 8, 16, 16, 16, 16, 16};

// Encode a copy (rgba = what the target format samples as, w x h at EFB resolution) into RAM as GX tiles.
void EncodeCopyP(u8* dst, int real, const u8* rgbaP, int w, int h, u32 strideLines);
void EncodeCopy(u8* dst, int real, const std::vector<u8>& rgba, int w, int h, u32 strideLines) {
    EncodeCopyP(dst, real, rgba.data(), w, h, strideLines);
}
static bool g_encSlow = NC_ENV("NICECRASH_COPYENCSLOW") != nullptr;
void EncodeCopyP(u8* dst, int real, const u8* rgbaP, int w, int h, u32 strideLines) {
    int bpp = kCopyBpp[real];
    static const bool encCheck = NC_ENV("NICECRASH_COPYENCCHECK") != nullptr;  // the SSE2 path against the plain one
    static bool inCheck;
    if (encCheck && !inCheck && real == 6 && !g_encSlow && w % 4 == 0 && h % 4 == 0) {
        inCheck = true;
        size_t rowBytes = strideLines ? (size_t)strideLines * 32 : (size_t)(w / 4) * 64, n = rowBytes * (h / 4);
        std::vector<u8> a(n), b(n);
        memcpy(a.data(), dst, n);
        memcpy(b.data(), dst, n);
        EncodeCopyP(a.data(), real, rgbaP, w, h, strideLines);
        g_encSlow = true;
        EncodeCopyP(b.data(), real, rgbaP, w, h, strideLines);
        g_encSlow = false;
        static unsigned same, diff;
        (a == b ? same : diff)++;
        if ((same + diff) % 200 == 1) fprintf(stderr, "[copyenc] %u the same, %u different\n", same, diff);
        inCheck = false;
    }
    // RGBA8 in whole blocks, four texels at a time (SSE2): a row of a block is 16 bytes R G B A ..., which becomes
    // 8 bytes of A R pairs and 8 of G B pairs (drtex's 512x512 render target every race frame).
    if (real == 6 && w % 4 == 0 && h % 4 == 0 && !g_encSlow) {
        int bx = w / 4, by = h / 4;
        size_t rowBytes = strideLines ? (size_t)strideLines * 32 : (size_t)bx * 64;
        const __m128i lo8 = _mm_set1_epi32(0xFF), lo16 = _mm_set1_epi32(0xFFFF);
        for (int j = 0; j < by; j++)
            for (int i = 0; i < bx; i++) {
                u8* b = dst + j * rowBytes + (size_t)i * 64;
                for (int y = 0; y < 4; y += 2) {
                    __m128i v0 = _mm_loadu_si128((const __m128i*)(rgbaP + ((size_t)(j * 4 + y) * w + i * 4) * 4));
                    __m128i v1 = _mm_loadu_si128((const __m128i*)(rgbaP + ((size_t)(j * 4 + y + 1) * w + i * 4) * 4));
                    // per texel (little endian) v = A << 24 | B << 16 | G << 8 | R; AR pair bytes [A, R] = R << 8 | A,
                    // GB pair bytes [G, B] = B << 8 | G.
                    auto ar = [&](__m128i v) {
                        __m128i x = _mm_or_si128(_mm_srli_epi32(v, 24), _mm_slli_epi32(_mm_and_si128(v, lo8), 8));
                        return _mm_srai_epi32(_mm_slli_epi32(x, 16), 16);  // sign-extended: packs keeps the bits
                    };
                    auto gb = [&](__m128i v) {
                        __m128i x = _mm_and_si128(_mm_srli_epi32(v, 8), lo16);
                        return _mm_srai_epi32(_mm_slli_epi32(x, 16), 16);
                    };
                    _mm_storeu_si128((__m128i*)(b + y * 8), _mm_packs_epi32(ar(v0), ar(v1)));
                    _mm_storeu_si128((__m128i*)(b + 32 + y * 8), _mm_packs_epi32(gb(v0), gb(v1)));
                }
            }
        return;
    }
    // Fast paths for whole-block RGBA8 and RGB565 copies (the race's reflection and shadow copies).
    if ((real == 6 || real == 4) && w % 4 == 0 && h % 4 == 0) {
        int bx = w / 4, by = h / 4, blockBytes = real == 6 ? 64 : 32;
        size_t rowBytes = strideLines ? (size_t)strideLines * 32 : (size_t)bx * blockBytes;
        const u8* src = rgbaP;
        for (int j = 0; j < by; j++)
            for (int i = 0; i < bx; i++) {
                u8* b = dst + j * rowBytes + (size_t)i * blockBytes;
                for (int y = 0; y < 4; y++) {
                    const u8* o = src + ((size_t)(j * 4 + y) * w + i * 4) * 4;
                    for (int x = 0; x < 4; x++, o += 4) {
                        int k = y * 4 + x;
                        if (real == 6) {
                            b[k * 2] = o[3]; b[k * 2 + 1] = o[0];
                            b[32 + k * 2] = o[1]; b[32 + k * 2 + 1] = o[2];
                        } else {
                            u16 v = (u16)((o[0] >> 3) << 11 | (o[1] >> 2) << 5 | (o[2] >> 3));
                            b[k * 2] = (u8)(v >> 8);
                            b[k * 2 + 1] = (u8)v;
                        }
                    }
                }
            }
        return;
    }
    int bw = bpp == 4 ? 8 : bpp == 8 ? 8 : 4, bh = bpp == 4 ? 8 : 4;  // block size in texels
    int blockBytes = bpp == 32 ? 64 : 32;
    int bx = (w + bw - 1) / bw, by = (h + bh - 1) / bh;
    size_t rowBytes = strideLines ? (size_t)strideLines * 32 : (size_t)bx * blockBytes;
    auto px = [&](int x, int y) -> const u8* {
        static const u8 zero[4] = {0, 0, 0, 0};
        return x < w && y < h ? &rgbaP[((size_t)y * w + x) * 4] : zero;
    };
    for (int j = 0; j < by; j++) {
        for (int i = 0; i < bx; i++) {
            u8* b = dst + j * rowBytes + (size_t)i * blockBytes;
            for (int y = 0; y < bh; y++) {
                for (int x = 0; x < bw; x++) {
                    const u8* o = px(i * bw + x, j * bh + y);
                    int k = y * bw + x;
                    switch (bpp) {
                    case 4:
                        if (x & 1) b[k / 2] = (u8)((b[k / 2] & 0xF0) | (o[0] >> 4));
                        else b[k / 2] = (u8)((b[k / 2] & 0x0F) | (o[0] & 0xF0));
                        break;
                    case 8: b[k] = real == 2 ? (u8)((o[3] & 0xF0) | (o[0] >> 4)) : o[0]; break;
                    case 16: {
                        u16 v;
                        if (real == 4) v = (u16)((o[0] >> 3) << 11 | (o[1] >> 2) << 5 | (o[2] >> 3));
                        else if (real == 5)
                            v = o[3] >= 0xE0 ? (u16)(0x8000 | (o[0] >> 3) << 10 | (o[1] >> 3) << 5 | (o[2] >> 3))
                                             : (u16)((o[3] >> 5) << 12 | (o[0] >> 4) << 8 | (o[1] >> 4) << 4 | (o[2] >> 4));
                        else v = (u16)(o[3] << 8 | o[0]);  // IA8 family: alpha byte first
                        b[k * 2] = (u8)(v >> 8);
                        b[k * 2 + 1] = (u8)v;
                        break;
                    }
                    default:  // RGBA8: AR pairs, then GB pairs
                        b[k * 2] = o[3]; b[k * 2 + 1] = o[0];
                        b[32 + k * 2] = o[1]; b[32 + k * 2 + 1] = o[2];
                        break;
                    }
                }
            }
        }
    }
}

bool BindEfbCopy(u32 addr, const u8* src) {
    auto it = g_efbCopies.find(addr);
    if (it == g_efbCopies.end()) return false;
    if (!it->second.pending && it->second.frame != g_frameNo &&
        Checksum(src, it->second.bytes) != it->second.ramSum) {  // RAM rewritten
        if (NC_ENV("NICECRASH_COPYLOG")) fprintf(stderr, "[copy] %08x dropped: its RAM changed (frame %d)\n", addr, g_frameNo);
        glDeleteTextures(1, &it->second.id);
        g_efbCopies.erase(it);
        return false;
    }
    it->second.frame = g_frameNo;
    glBindTexture(GL_TEXTURE_2D, it->second.id);
    g_bindTok[0] = 2, g_bindTok[1] = it->second.id, g_bindTok[2] = it->second.serial, g_bindTok[3] = g_gx.bp[0];
    return true;
}

// NICECRASH_COMPARE=<retrace>,<retrace>,...: at each, four pictures from frames in a row, saved as
// build/cmp_<retrace>_<mode>.bmp: 0 no mip levels or MSAA, 1 as set, 2 as 0 with the texture pack, 3 as 1
// with it. A second and a half before, each mode loads its textures.
int g_cmpMode = -1;

// A texture about to be uploaded again: no limits left from its last image.
void PlainLevels() {
    glTexParameteri(GL_TEXTURE_2D, 0x813D /* GL_TEXTURE_MAX_LEVEL */, 1000);
    glTexParameterf(GL_TEXTURE_2D, 0x8501 /* GL_TEXTURE_LOD_BIAS */, 0.0f);
}

// Study (NICECRASH_FRAMETIME=2, the [texcost] line of a slow picture): the texture path's time by step, TSC.
// 0 checksum, 1 decode of level 0, 2 new id and bind, 3 upload of level 0, 4 decode of the game's mip levels,
// 5 their upload, 6 mip levels made by the driver, 7 texture-pack and bigger-image look-ups; g_tcLevels = levels sent.
unsigned long long g_tc[8];
unsigned g_tcLevels;
struct TcScope {
    int i;
    unsigned long long t0;
    explicit TcScope(int k) : i(k), t0(__builtin_ia32_rdtsc()) {}
    ~TcScope() { g_tc[i] += __builtin_ia32_rdtsc() - t0; }
};

// A new texture's pixels are handed to the GL thread and not waited for, and texture ids come 1024 at a time, so the
// render thread decodes the next texture while the driver takes the last one. A course brings about 170 new textures
// (600 levels) in its first picture; waiting for each level cost the laptop's Intel chip 100 ms of that picture.
// The calls reach the driver in the same order as before. NICECRASH_TEXQUEUE=0 (testing): each upload waited for.
static const bool g_texQueue = [] {
    const char* e = getenv("NICECRASH_TEXQUEUE");
    return !(e && e[0] == '0');
}();
// The pixels go with the upload (`rgba` is left empty) unless `keep`, where a copy goes.
static void TexLevel(int level, int w, int h, std::vector<u8>& rgba, bool keep = false) {
    if (!g_texQueue) {
        glTexImage2D(GL_TEXTURE_2D, level, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
        return;
    }
    if (keep) {
        std::vector<u8> copy(rgba);
        glq::TexImageOwned((unsigned)level, w, h, copy);
    } else {
        glq::TexImageOwned((unsigned)level, w, h, rgba);
    }
}
static GLuint NewTexId() {
    GLuint id = 0;
    if (!g_texQueue) {
        glGenTextures(1, &id);
        return id;
    }
    // 1024 at a time: asking for ids waits for every upload queued before it, so a course's 170 new textures must
    // not ask in the middle (measured with 64 at a time: three waits, 31 ms of a 71 ms load picture).
    static GLuint pool[1024];
    static int left;
    if (!left) glGenTextures(1024, pool), left = 1024;
    return pool[--left];
}

// The game's own smaller versions of a texture (after level 0 in RAM). Returns the levels uploaded.
int UploadGameMips(int fmt, const u8* src, size_t bytes, int w, int h, u32 mode1) {
    int want = (int)(((mode1 >> 8) & 0xFF) + 15) / 16, n = 0;
    const u8* p = src + bytes;
    for (int l = 1; l <= want && (w >> l || h >> l); l++) {
        int lw = w >> l ? w >> l : 1, lh = h >> l ? h >> l : 1;
        size_t sz = tex::GXImageSize(fmt, lw, lh);
        std::vector<u8> rgba;
        {
            TcScope tc(4);
            if (g_texQueue) glq::TexBufTake(rgba, (size_t)lw * lh * 4);
            if (!sz || !HostOk(p, sz) || !tex::DecodeRawGX(fmt, p, lw, lh, rgba)) break;
        }
        TcScope tc(5);
        g_tcLevels++;
        TexLevel(l, lw, lh, rgba);
        p += sz;
        n = l;
    }
    if (n) glTexParameteri(GL_TEXTURE_2D, 0x813D /* GL_TEXTURE_MAX_LEVEL */, n);
    return n;
}

static unsigned g_nTexUp, g_nTexSum, g_nTexBind;  // textures decoded and uploaded, checksummed, bound (the same)
static size_t g_texUpBytes, g_texSumBytes;  // per display frame (NICECRASH_FRAMETIME)
std::vector<GLuint> g_swapped;  // replaced or expired textures, deleted at the next draw set-up

// Track and truck loads give the same pictures new addresses. Retire unused entries a few
// at a time. Keep enough history for two 90-second races at 60 Hz so the returning
// track, its menus and their scaled artwork can reuse textures instead of re-uploading.
void RetireTextures() {
    constexpr int keepFrames = 12000;
    if (g_frameNo <= keepFrames || g_frameNo % 8) return;
    int budget = 8;
    for (auto it = g_texCache.begin(); it != g_texCache.end();) {
        const GLTex& t = it->second;
        if (g_frameNo - t.frame <= keepFrames) {
            ++it;
            continue;
        }
        // The content may have changed since the worker was queued. Cancel by key even
        // if the current image no longer has the pending flag.
        uiscale_forget(it->first);
        texpack_forget(it->first);
        if (t.id) g_swapped.push_back(t.id);
        it = g_texCache.erase(it);
        memset(g_bindTok, 0, sizeof g_bindTok);
        if (!--budget) break;
    }
}

}  // namespace
namespace copyram { void Overlap(u32 addr, size_t bytes, int fmt, int w, int h); }  // below CopyRamWanted
namespace {
// Bind texture map `m` (0-7) from the BP registers. Returns false when there is nothing usable.
bool BindTexMap(int m) {
    u32 img0 = g_gx.bp[(m < 4 ? 0x88 : 0xA8) + (m & 3)];
    u32 img3 = g_gx.bp[(m < 4 ? 0x94 : 0xB4) + (m & 3)];
    u32 mode0 = g_gx.bp[(m < 4 ? 0x80 : 0xA0) + (m & 3)];
    u32 tlut = g_gx.bp[(m < 4 ? 0x98 : 0xB8) + (m & 3)];
    int w = (img0 & 0x3FF) + 1, h = ((img0 >> 10) & 0x3FF) + 1, fmt = (img0 >> 20) & 15;
    u32 addr = (img3 & 0xFFFFFF) << 5;
    if (!addr) return false;
    // display.button_prompts (sdk/prompts.cpp): a Wii button picture is drawn as the player's own button instead.
    if (const unsigned long long pk = prompts_glyph_key(addr, w, h)) {
        static std::unordered_map<unsigned long long, GLuint> made;
        GLuint& id = made[pk];
        if (!id) {
            std::vector<u8> px;
            int pw = 0, ph = 0;
            prompts_glyph_image(pk, px, pw, ph);
            glGenTextures(1, &id);
            glBindTexture(GL_TEXTURE_2D, id);
            PlainLevels();
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, pw, ph, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
            typedef void(APIENTRY * GenMip_t)(GLenum);
            static GenMip_t genMip = (GenMip_t)(void*)wglGetProcAddress("glGenerateMipmap");
            if (genMip) genMip(GL_TEXTURE_2D);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, genMip ? 0x2703 /* LINEAR_MIPMAP_LINEAR */ : GL_LINEAR);
        }
        glBindTexture(GL_TEXTURE_2D, id);
        g_bindTok[0] = 3, g_bindTok[1] = id, g_bindTok[2] = (u32)pk, g_bindTok[3] = (u32)(pk >> 32);
        return true;
    }
    const u8* src = Phys(addr);
    static const GLint wrapM[4] = {GL_CLAMP_TO_EDGE, GL_REPEAT, GL_MIRRORED_REPEAT, GL_REPEAT};
    static const bool noCopyTex = NC_ENV("NICECRASH_NOCOPYTEX") != nullptr;
    if (!noCopyTex && BindEfbCopy(addr, src)) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrapM[mode0 & 3]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrapM[(mode0 >> 2) & 3]);
        GLint f = (mode0 >> 4) & 1 ? GL_LINEAR : GL_NEAREST;
        g_bindTok[3] = mode0 & 0x1F;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, f);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, f);
        return true;
    }
    bool ci = fmt >= 8 && fmt <= 10;
    size_t bytes = ci ? (fmt == 8 ? (size_t)((w + 7) & ~7) * ((h + 7) & ~7) / 2
                                  : fmt == 9 ? (size_t)((w + 7) & ~7) * ((h + 3) & ~3)
                                             : (size_t)((w + 3) & ~3) * ((h + 3) & ~3) * 2)
                      : tex::GXImageSize(fmt, w, h);
    if (!bytes) {
        if (NC_ENV("NICECRASH_TEXFAILLOG")) fprintf(stderr, "[tex] unsized %08x fmt %d %dx%d\n", addr, fmt, w, h);
        return false;
    }
    if (!PhysOk("texture", addr, bytes)) return false;
    copyram::Overlap(addr, bytes, fmt, w, h);
    u32 tlutOff = (tlut & 0x3FF) << 9, tlutFmt = (tlut >> 10) & 3;
    unsigned long long key = (unsigned long long)addr << 32 ^ (u32)(fmt << 28 | w << 14 | h) ^
                             (ci ? (unsigned long long)tlutOff << 4 : 0);
    const bool wantMips = ((mode0 >> 5) & 3) && (g_cmpMode < 0 || (g_cmpMode & 1));
    key ^= (unsigned long long)(g_cmpMode + 1) << 61;
    GLTex& t = g_texCache[key];
    g_nTexBind++;
    u32 sum = t.sum;
    if (!t.id || t.frame != g_frameNo) {
        TcScope tc(0);
        sum = Checksum(src, bytes) ^ (ci ? Checksum(g_tmem + tlutOff, fmt == 8 ? 32 : 512) : 0);
        t.frame = g_frameNo;
        g_nTexSum++;
        g_texSumBytes += bytes;
    }
    // Texture packs (sdk/texpack.cpp): a replacement found by the texture's content is uploaded instead.
    std::string packName;
    if (t.id && t.sum != sum) t.changes++, t.packing = false;
    if (t.packing && t.id && t.sum == sum) {  // the pack's image replaces the game's picture when it is complete
        GLuint big = 0;
        const int got = texpack_take(key, sum, g_frameNo, &big);
        if (got) t.packing = false;
        if (got > 0) {
            g_swapped.push_back(t.id);  // another texture unit may still have it bound: deleted at the next set-up
            t.id = big;
            t.replaced = true;
            t.mips = false;
            t.params = ~0u;
        } else if (got < 0) {
            t.sum = ~sum;  // asked for again below, unless its file is bad
        }
    }
    if ((!t.id || t.sum != sum) && t.changes <= 3 && (g_cmpMode < 0 || (g_cmpMode & 2)) && texpack_active()) {
        TcScope tc(7);
        packName = texpack_name(fmt, w, h, ((mode0 >> 5) & 3) != 0, src, bytes, ci ? g_tmem + tlutOff : nullptr);
        if (!t.id) glGenTextures(1, &t.id);
        glBindTexture(GL_TEXTURE_2D, t.id);
        t.params = ~0u;
        PlainLevels();
        const int got = texpack_replace(packName, fmt, key, sum, g_frameNo);
        t.packing = got < 0;
        if (got > 0) {
            t.sum = sum;
            t.w = w;
            t.h = h;
            t.replaced = true;
            t.mips = false;
        }
    }
    if (t.scaling && t.id && t.sum == sum) {  // the bigger image replaces the plain one when it is ready
        glBindTexture(GL_TEXTURE_2D, t.id);
        const int got = uiscale_take(key, sum, g_frameNo);
        if (got) t.scaling = false;
        if (got > 0) {
            t.replaced = true;
            t.params = ~0u;
        } else if (got < 0) {
            t.sum = ~sum;  // made, but dropped before it was drawn: again
        }
    }
    if (!t.id || t.sum != sum) {
        std::vector<u8> rgba;
        const unsigned long long tcDec = __builtin_ia32_rdtsc();
        if (g_texQueue) glq::TexBufTake(rgba, (size_t)w * h * 4);
        if (ci) DecodeCI(fmt, src, w, h, g_tmem + tlutOff, (int)tlutFmt, rgba);
        else if (!tex::DecodeRawGX(fmt, src, w, h, rgba)) {
            if (NC_ENV("NICECRASH_TEXFAILLOG")) {  // each texture that cannot be decoded, once
                static std::unordered_map<u32, bool> told;
                if (!told[addr]) fprintf(stderr, "[tex] cannot decode %08x fmt %d %dx%d\n", addr, fmt, w, h);
                told[addr] = true;
            }
            return false;
        }
        if (NC_ENV("NICECRASH_TEXDUMP")) {  // each new/changed texture as build/tex/<addr>_<fmt>_<w>x<h>.bmp
            char path[128];
            CreateDirectoryA("build/tex", nullptr);
            snprintf(path, sizeof path, "build/tex/%08x_f%d_%dx%d_t%05x.bmp", addr, fmt, w, h, ci ? tlutOff : 0);
            if (FILE* fp = fopen(path, "wb")) {
                BITMAPFILEHEADER fh{};
                BITMAPINFOHEADER ih{};
                ih.biSize = sizeof ih; ih.biWidth = w; ih.biHeight = -h; ih.biPlanes = 1; ih.biBitCount = 32;
                fh.bfType = 0x4D42; fh.bfOffBits = sizeof fh + sizeof ih; fh.bfSize = fh.bfOffBits + w * h * 4;
                fwrite(&fh, sizeof fh, 1, fp); fwrite(&ih, sizeof ih, 1, fp);
                for (size_t i = 0; i < rgba.size(); i += 4) {
                    u8 px[4] = {rgba[i + 2], rgba[i + 1], rgba[i], rgba[i + 3]};
                    fwrite(px, 4, 1, fp);
                }
                fclose(fp);
            }
        }
        g_tc[1] += __builtin_ia32_rdtsc() - tcDec;
        const unsigned long long tcGen = __builtin_ia32_rdtsc();
        if (!t.id) t.id = NewTexId();
        t.params = ~0u;
        port_trace("tex-upload", addr, (unsigned)(fmt << 24 | w << 12 | h));
        g_nTexUp++;
        g_texUpBytes += bytes;
        if (NC_ENV("NICECRASH_TEXUPLOG") && g_frameNo > 600)
            fprintf(stderr, "[texup] frame %u %08x fmt %d %dx%d changes %u\n", g_frameNo, addr, fmt, w, h, t.changes);
        glBindTexture(GL_TEXTURE_2D, t.id);
        PlainLevels();
        g_tc[2] += __builtin_ia32_rdtsc() - tcGen;
        // graphics.ui_filter (sdk/uiscale.cpp): 2D art uploaded bigger and smoothed, with mip levels.
        t.scaling = false;
        const unsigned long long tcUi = __builtin_ia32_rdtsc();
        bool upscaled = !t.packing && t.changes <= 3 && uiscale_upload(rgba, w, h, mode0, fmt, key, sum, &t.scaling);
        g_tc[7] += __builtin_ia32_rdtsc() - tcUi;
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        if (!upscaled) {
            TcScope tc(3);
            g_tcLevels++;
            TexLevel(0, w, h, rgba, !packName.empty() && !t.packing);  // kept for the pack dump below
        }
        // Mip levels where the game uses them (the 3D world): without them the distant ground and plants sparkle.
        t.mips = false;
        if (!upscaled && wantMips && !ci)
            t.mips = UploadGameMips(fmt, src, bytes, w, h, g_gx.bp[(m < 4 ? 0x84 : 0xA4) + (m & 3)]) > 0;
        if (t.mips) {
            glTexParameterf(GL_TEXTURE_2D, 0x8501 /* GL_TEXTURE_LOD_BIAS */, (float)(signed char)(mode0 >> 9) / 32.0f);
        } else if (!upscaled && wantMips && ci) {  // palette images: made on the GPU
            typedef void(APIENTRY * GenMip_t)(GLenum);
            static GenMip_t genMip = (GenMip_t)(void*)wglGetProcAddress("glGenerateMipmap");
            TcScope tc(6);
            if (genMip) genMip(GL_TEXTURE_2D);
            t.mips = genMip != nullptr;
        }
        t.sum = sum;
        t.w = w;
        t.h = h;
        t.replaced = upscaled;  // a bigger image: drawn with its mip levels, as a pack replacement
        if (!packName.empty() && !t.packing) texpack_dump(packName, rgba, w, h);
    }
    glBindTexture(GL_TEXTURE_2D, t.id);
    u32 params = (mode0 & 0x1F) | (u32)host_tex_filter() << 8 | (u32)t.replaced << 16 | (u32)t.mips << 17 |
                 (u32)wantMips << 18;
    g_bindTok[0] = 1, g_bindTok[1] = t.id, g_bindTok[2] = t.sum, g_bindTok[3] = params;
    if (params == t.params) return true;
    t.params = params;
    static const GLint wrap[4] = {GL_CLAMP_TO_EDGE, GL_REPEAT, GL_MIRRORED_REPEAT, GL_REPEAT};
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap[mode0 & 3]);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap[(mode0 >> 2) & 3]);
    GLint mag = (mode0 >> 4) & 1 && !NC_ENV("NICECRASH_NEAREST") ? GL_LINEAR : GL_NEAREST;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, mag);
    // graphics.texture_filter: game = the game's filter, with its mip levels; bilinear takes the nearest mip level,
    // trilinear blends two, aniso16 adds 16x anisotropy (the ground at an angle), aniso4 only 4x (auto: host_tex_filter):
    // at 1080p on an Intel UHD 620 16x is the race's largest single GPU cost. Magnification stays the game's (pixel
    // art in menus keeps its crisp edges).
    // A pack replacement always uses its mip levels (a 4K image minified without them would shimmer).
    int tf = host_tex_filter();
    if (t.replaced && tf < 2) tf = 2;
    const bool levels = t.replaced || (t.mips && wantMips);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                    !levels ? (tf == 0 ? mag : GL_LINEAR) : tf == 1 ? 0x2701 /* LINEAR_MIPMAP_NEAREST */ : 0x2703 /* LINEAR_MIPMAP_LINEAR */);
    glTexParameterf(GL_TEXTURE_2D, 0x84FE /* MAX_ANISOTROPY */, !levels ? 1.0f : tf == 3 ? 16.0f : tf == 4 ? 4.0f : 1.0f);
    return true;
}

// ---- render state ----
const GLenum kCompare[8] = {GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS};
void ApplyScissor(int ww, int wh) {
    // Scissor (BP 0x20/0x21, +342 offset).
    u32 tl = g_gx.bp[0x20], br = g_gx.bp[0x21];
    int x0 = (int)((tl >> 12) & 0x7FF) - 342, y0 = (int)(tl & 0x7FF) - 342;
    int x1 = (int)((br >> 12) & 0x7FF) - 342 + 1, y1 = (int)(br & 0x7FF) - 342 + 1;
    if (x1 > x0 && y1 > y0) {
        glEnable(GL_SCISSOR_TEST);
        glScissor(x0 * ww / 640, (480 - y1) * wh / 480, (x1 - x0) * ww / 640, (y1 - y0) * wh / 480);
    } else {
        glDisable(GL_SCISSOR_TEST);
    }
}
void ApplyDepth() {
    // Depth (BP 0x40 PE_ZMODE).
    u32 zm = g_gx.bp[0x40];
    if (zm & 1) {
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(kCompare[(zm >> 1) & 7]);
    } else {
        glDisable(GL_DEPTH_TEST);
    }
    glDepthMask((zm >> 4) & 1);
}
void ApplyAlpha() {
    // Alpha compare (BP 0xF3), first comparison only.
    u32 ac = g_gx.bp[0xF3];
    int comp0 = (ac >> 16) & 7;
    if (comp0 != 7) {
        glEnable(GL_ALPHA_TEST);
        glAlphaFunc(kCompare[comp0], (ac & 0xFF) / 255.0f);
    } else {
        glDisable(GL_ALPHA_TEST);
    }
}
// What ApplyState last set, for ApplyChanged.
u32 g_applied[6];
int g_appliedW, g_appliedH;
void NoteApplied(int ww, int wh) {
    static const u8 reg[6] = {0x20, 0x21, 0x40, 0x41, 0x42, 0x43};
    for (int i = 0; i < 6; i++) g_applied[i] = g_gx.bp[reg[i]];
    g_appliedW = ww;
    g_appliedH = wh;
}
// Face culling (BP 0x00 bits 14-15: 1 back, 2 front, 3 all; GX front faces are clockwise), only for draws with colour
// writes off: the shadow volumes, whose two passes draw the two sets of faces (+1 and -1 in alpha). Drawn unculled both
// covered the same pixels and cancelled out: no shadows.
void ApplyCull() {
    const u32 cull = (g_gx.bp[0x00] >> 14) & 3;
    if (!cull || ((g_gx.bp[0x41] >> 3) & 1)) {
        glDisable(GL_CULL_FACE);
        return;
    }
    glEnable(GL_CULL_FACE);
    glFrontFace(GL_CW);
    glCullFace(cull == 1 ? GL_BACK : cull == 2 ? GL_FRONT : GL_FRONT_AND_BACK);
}
void ApplyState() {
    int ww, wh;
    sdk_vi_window_size(&ww, &wh);
    xfb_bind_efb(ww, wh);  // draw into the off-screen EFB (sdk/xfb.cpp)
    glViewport(0, 0, ww, wh);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, 640, 480, 0, 0, -16777215.0);  // EFB pixels; depth = GX z / 2^24
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    ApplyScissor(ww, wh);
    gxt_blend(g_gx.bp[0x41], g_gx.bp[0x42], g_gx.bp[0x43]);
    ApplyDepth();
    ApplyAlpha();
    ApplyCull();
    NoteApplied(ww, wh);
}
// The same when only GX registers changed since (the target, viewport and matrices do not depend on them).
// Returns true when the window size changed and it set everything up (ApplyState): the caller must then treat the
// set-up as full (ApplyState turns the fixed-function alpha test on, which a TEV draw has to turn off again).
bool ApplyChanged() {
    int ww, wh;
    sdk_vi_window_size(&ww, &wh);
    if (ww != g_appliedW || wh != g_appliedH) {
        ApplyState();
        return true;
    }
    const u32* a = g_applied;
    const u32* bp = g_gx.bp;
    if (a[0] != bp[0x20] || a[1] != bp[0x21]) ApplyScissor(ww, wh);
    if (a[3] != bp[0x41] || a[4] != bp[0x42] || a[5] != bp[0x43]) gxt_blend(bp[0x41], bp[0x42], bp[0x43]);
    ApplyCull();
    if (a[2] != bp[0x40]) ApplyDepth();
    NoteApplied(ww, wh);
    return false;
}

// Transform one position by the XF matrix at row `pn`, the projection and the viewport -> EFB x, y, z, w.
void Transform(const float* p, int pn, float out[4], float* clip = nullptr) {
    int m = pn * 4;
    float x = xff(m + 0) * p[0] + xff(m + 1) * p[1] + xff(m + 2) * p[2] + xff(m + 3);
    float y = xff(m + 4) * p[0] + xff(m + 5) * p[1] + xff(m + 6) * p[2] + xff(m + 7);
    float z = xff(m + 8) * p[0] + xff(m + 9) * p[1] + xff(m + 10) * p[2] + xff(m + 11);
    float pr[6];
    for (int i = 0; i < 6; i++) pr[i] = xff(0x1020 + i);
    float cx, cy, cz, cw;
    if (g_gx.xf[0x1026] == 0) {  // perspective
        cx = pr[0] * x + pr[1] * z;
        cy = pr[2] * y + pr[3] * z;
        cz = pr[4] * z + pr[5];
        cw = -z;
    } else {  // orthographic
        cx = pr[0] * x + pr[1];
        cy = pr[2] * y + pr[3];
        cz = pr[4] * z + pr[5];
        cw = 1.0f;
    }
    float sx = xff(0x101A), sy = xff(0x101B), sz = xff(0x101C);
    float ox = xff(0x101D), oy = xff(0x101E), oz = xff(0x101F);
    if (clip) {  // homogeneous EFB coordinates (x, y, z times w, and the signed w): GL clips behind the eye
        clip[0] = (ox - 342.0f) * cw + cx * sx;
        clip[1] = (oy - 342.0f) * cw + cy * sy;
        clip[2] = oz * cw + cz * sz;
        clip[3] = cw;
    }
    if (cw == 0) cw = 1e-6f;
    float nx = cx / cw, ny = cy / cw, nz = cz / cw;
    out[0] = ox + nx * sx - 342.0f;
    out[1] = oy + ny * sy - 342.0f;
    out[2] = oz + nz * sz;
    out[3] = cw;
}

// ---- GX lighting (XF 0x100A-0x1011 channel registers, lights at 0x600 + 16n) ----
// Per vertex, as the transform unit does it (Dolphin's LightingShaderGen is the reference for the attenuation forms):
// colour = material * clamp(ambient + sum over the enabled lights of attenuation * diffuse * light colour).
struct GXLight {
    float col[4];             // RGBA 0..1
    float cosA[3], distK[3];  // angle and distance attenuation coefficients
    float pos[3], dir[3];     // eye space (the game loads them transformed)
};
struct LightSetup {
    GXLight light[8];
    bool any;  // some channel has lighting enabled
    u32 ctl[2][2];               // per channel: colour and alpha control (XF 0x100E/0x1010 + ch)
    float matReg[2][4], ambReg[2][4];
    int cachedMtx = -1;          // EyeSpace: the matrices of the last pnmtx, as floats
    float pm[12], nm[9];
};
inline void Unpack(u32 c, float o[4]) {
    o[0] = (c >> 24) / 255.0f;
    o[1] = ((c >> 16) & 0xFF) / 255.0f;
    o[2] = ((c >> 8) & 0xFF) / 255.0f;
    o[3] = (c & 0xFF) / 255.0f;
}
void LoadLights(LightSetup& L, int numChans) {
    L.any = false;
    for (int c = 0; c < numChans && c < 2; c++)
        if (((g_gx.xf[0x100E + c] >> 1) & 1) || ((g_gx.xf[0x1010 + c] >> 1) & 1)) L.any = true;
    if (!L.any) return;
    L.cachedMtx = -1;  // XF may have changed since the last draw
    for (int c = 0; c < 2; c++) {
        L.ctl[c][0] = g_gx.xf[0x100E + c];
        L.ctl[c][1] = g_gx.xf[0x1010 + c];
        Unpack(g_gx.xf[0x100C + c], L.matReg[c]);
        Unpack(g_gx.xf[0x100A + c], L.ambReg[c]);
    }
    for (int i = 0; i < 8; i++) {
        int b = 0x600 + i * 16;
        GXLight& l = L.light[i];
        Unpack(g_gx.xf[b + 3], l.col);
        for (int k = 0; k < 3; k++) {
            l.cosA[k] = xff(b + 4 + k);
            l.distK[k] = xff(b + 7 + k);
            l.pos[k] = xff(b + 10 + k);
            l.dir[k] = xff(b + 13 + k);
        }
    }
}
inline float Dot3(const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
inline void Norm3(float a[3]) {
    float l = sqrtf(Dot3(a, a));
    if (l > 0) a[0] /= l, a[1] /= l, a[2] /= l;
}
// Eye-space position and normal of a vertex (position matrix row pnmtx; normal matrix at 0x400 + (pnmtx & 31) * 3).
// The same with the matrices given (pm: 3x4 position rows, nm: 3x3 normal rows): the vertex worker threads' form.
inline void EyeSpaceM(const float* m, const float* n, const Vtx& v, float ep[3], float en[3]) {
    for (int r = 0; r < 3; r++) ep[r] = m[r * 4] * v.pos[0] + m[r * 4 + 1] * v.pos[1] + m[r * 4 + 2] * v.pos[2] + m[r * 4 + 3];
    for (int r = 0; r < 3; r++) en[r] = n[r * 3] * v.nrm[0] + n[r * 3 + 1] * v.nrm[1] + n[r * 3 + 2] * v.nrm[2];
    Norm3(en);
}
inline void EyeMatrices(int pnmtx, float pm[12], float nm[9]) {
    for (int k = 0; k < 12; k++) pm[k] = xff(pnmtx * 4 + k);
    for (int k = 0; k < 9; k++) nm[k] = xff(0x400 + (pnmtx & 31) * 3 + k);
}
void EyeSpace(LightSetup& L, const Vtx& v, float ep[3], float en[3]) {
    if (L.cachedMtx != v.pnmtx) {
        L.cachedMtx = v.pnmtx;
        EyeMatrices(v.pnmtx, L.pm, L.nm);
    }
    EyeSpaceM(L.pm, L.nm, v, ep, en);
}
// One channel (0/1) for one vertex: colour control `cc`, alpha control `ac`; vtx = the vertex colour.
void LightChannel(const LightSetup& L, int ch, const u8 vtx[4], const float ep[3], const float en[3], u8 out[4]) {
    const u32* ctl = L.ctl[ch];  // colour, alpha
    const float *matReg = L.matReg[ch], *ambReg = L.ambReg[ch];
    float vc[4] = {vtx[0] / 255.0f, vtx[1] / 255.0f, vtx[2] / 255.0f, vtx[3] / 255.0f};
    for (int part = 0; part < 2; part++) {  // 0: RGB, 1: A
        u32 c = ctl[part];
        int k0 = part ? 3 : 0, k1 = part ? 4 : 3;
        float mat[4], res[4];
        for (int k = k0; k < k1; k++) mat[k] = (c & 1) ? vc[k] : matReg[k];
        if (!((c >> 1) & 1)) {
            for (int k = k0; k < k1; k++) res[k] = mat[k];
        } else {
            float lacc[4];
            for (int k = k0; k < k1; k++) lacc[k] = ((c >> 6) & 1) ? vc[k] : ambReg[k];
            u32 mask = ((c >> 2) & 15) | (((c >> 11) & 15) << 4);
            int difFn = (c >> 7) & 3;
            bool attnOn = (c >> 9) & 1, spot = (c >> 10) & 1;
            for (int i = 0; i < 8; i++) {
                if (!((mask >> i) & 1)) continue;
                const GXLight& l = L.light[i];
                float ld[3] = {l.pos[0] - ep[0], l.pos[1] - ep[1], l.pos[2] - ep[2]};
                float dist2 = Dot3(ld, ld), dist = sqrtf(dist2);
                if (dist > 0) ld[0] /= dist, ld[1] /= dist, ld[2] /= dist;
                float attn = 1.0f;
                if (attnOn) {
                    if (spot) {
                        float a = Dot3(ld, l.dir);
                        a = a > 0 ? a : 0;
                        float num = l.cosA[0] + l.cosA[1] * a + l.cosA[2] * a * a;
                        float den = l.distK[0] + l.distK[1] * dist + l.distK[2] * dist2;
                        attn = (num > 0 ? num : 0) / (den != 0 ? den : 1e-6f);
                    } else {  // specular: the light's direction holds the half-angle vector
                        float a = Dot3(en, ld) >= 0 ? Dot3(en, l.dir) : 0;
                        a = a > 0 ? a : 0;
                        float num = l.cosA[0] + l.cosA[1] * a + l.cosA[2] * a * a;
                        float den = l.distK[0] + l.distK[1] * a + l.distK[2] * a * a;
                        attn = (num > 0 ? num : 0) / (den != 0 ? den : 1e-6f);
                    }
                }
                float dif = 1.0f;
                if (difFn) {
                    dif = Dot3(ld, en);
                    if (difFn == 2 && dif < 0) dif = 0;
                }
                for (int k = k0; k < k1; k++) lacc[k] += attn * dif * l.col[k];
            }
            for (int k = k0; k < k1; k++) res[k] = mat[k] * (lacc[k] < 0 ? 0 : lacc[k] > 1 ? 1 : lacc[k]);
        }
        for (int k = k0; k < k1; k++) out[k] = (u8)(res[k] * 255.0f + 0.5f);
    }
}

void TexCoord(const Vtx& v, int gen, float out[2]) {
    u32 info = g_gx.xf[0x1040 + gen];
    int row = (info >> 7) & 31;
    bool stq = (info >> 1) & 1;
    float in[4] = {0, 0, 1, 1};
    if (row >= 5 && row <= 12) {
        in[0] = v.tex[row - 5][0];
        in[1] = v.tex[row - 5][1];
    } else if (row == 0) {
        in[0] = v.pos[0]; in[1] = v.pos[1]; in[2] = v.pos[2];
    } else if (row == 1) {  // the normal (environment / reflection maps)
        in[0] = v.nrm[0]; in[1] = v.nrm[1]; in[2] = v.nrm[2];
    }
    int m = v.texmtx[gen] * 4;
    float s = xff(m + 0) * in[0] + xff(m + 1) * in[1] + xff(m + 2) * in[2] + xff(m + 3) * in[3];
    float t = xff(m + 4) * in[0] + xff(m + 5) * in[1] + xff(m + 6) * in[2] + xff(m + 7) * in[3];
    float q = stq ? xff(m + 8) * in[0] + xff(m + 9) * in[1] + xff(m + 10) * in[2] + xff(m + 11) * in[3] : 1.0f;
    // Dual texture transform (XF 0x1012 bit 0): the first result, optionally normalised (0x1050+n bit 8), goes
    // through a post-transform matrix (0x500 + index * 4, index = 0x1050+n bits 0-5): reflection and chrome maps.
    if (g_gx.xf[0x1012] & 1) {
        u32 pi = g_gx.xf[0x1050 + gen];
        float c[3] = {s, t, q};
        if ((pi >> 8) & 1) Norm3(c);
        int pm = 0x500 + (int)(pi & 63) * 4;
        float r[3];
        for (int k = 0; k < 3; k++)
            r[k] = xff(pm + k * 4) * c[0] + xff(pm + k * 4 + 1) * c[1] + xff(pm + k * 4 + 2) * c[2] + xff(pm + k * 4 + 3);
        s = r[0];
        t = r[1];
        q = r[2];
    }
    if (stq && q != 0) {
        s /= q;
        t /= q;
    }
    out[0] = s;
    out[1] = t;
}

}  // namespace

int gxr_vertex_size(int vat) {
    u32 lo = g_gx.cp[0x50], hi = g_gx.cp[0x60];
    VtxFmt f = Fmt(vat);
    auto attr = [](int type, int direct) { return type == 0 ? 0 : type == 1 ? direct : type == 2 ? 1 : 2; };
    int size = (lo & 1);
    for (int i = 0; i < 8; i++) size += (lo >> (1 + i)) & 1;
    size += attr((lo >> 9) & 3, f.posCnt * kCompSize[f.posFmt]);
    int nrmType = (lo >> 11) & 3;
    if (nrmType >= 2 && f.nrmIdx3 && f.nrmCnt == 9) size += (nrmType == 2 ? 1 : 2) * 3;
    else size += attr(nrmType, f.nrmCnt * kCompSize[f.nrmFmt]);
    size += attr((lo >> 13) & 3, kColSize[f.colFmt[0]]);
    size += attr((lo >> 15) & 3, kColSize[f.colFmt[1]]);
    for (int i = 0; i < 8; i++) size += attr((hi >> (i * 2)) & 3, (f.texCnt[i] ? 2 : 1) * kCompSize[f.texFmt[i]]);
    return size;
}

namespace reuse { extern bool g_cap; void Replay(); }
void gxr_flush_batch();
namespace sky {  // the sky drawn after the ground (below SetUpState)
extern bool g_holdCur, g_check, g_inJob, g_passStart;
bool Active();
void EndOther();
void Hold(const u8* v, int stride, size_t nV, int nTex, const unsigned* idx, size_t nI);
void HoldRing(intptr_t vAt, intptr_t iAt, int stride, size_t nV, int nTex, size_t nI);
void Shadow(const u8* v, int stride, size_t nV, int nTex, const unsigned* idx, size_t nI);
void ShadowRing(intptr_t vAt, intptr_t iAt, int stride, int nV, int nTex, int nI);
}  // namespace sky
void gxr_tlut_load(u32 bp64, u32 bp65) {
    if (reuse::g_cap) reuse::Replay();  // the held draws take the palettes as they are now
    if (sky::Active()) {  // the same for the held sky
        gxr_flush_batch();
        sky::EndOther();
    }
    const u8* src = Phys((bp64 & 0xFFFFFF) << 5);
    u32 dst = (bp65 & 0x3FF) << 9, n = (bp65 & 0x7FFC00) >> 5;
    if (dst + n <= sizeof(g_tmem) && PhysOk("palette", (bp64 & 0xFFFFFF) << 5, n)) memcpy(g_tmem + dst, src, n);
}

// Byte order of a draw's vertex arrays. Model files (.mod) carry GX-ready big-endian arrays; arrays the game builds
// with the CPU (terrain heightfield, water, glare) are in host order, as the port skips the Wii's byte swaps. Float
// positions tell them apart: real coordinates are plausible in one byte order and not in the other. The answer is
// kept per array base (non-float positions use it, or big-endian). NICECRASH_ARRAYBE / NICECRASH_ARRAYLE force one.
// The positions' answer is not enough when one draw mixes the two kinds: the tree instance batch (gndtex.cpp
// FlushBatch) and fogged surfaces (drsurf.cpp fn_802D5B8C) take positions from the model but colours and texture
// coordinates the CPU just built. Those come from the "gc:dyndata" frame ring (gx.cpp fn_802CFF64), which only ever
// holds CPU-built arrays, so an array in the ring is host order whatever the positions say (InDynRing).
extern "C" u8* gDynData;  // game/gx.cpp: the dyndata ring (0x177000 bytes)
static inline bool InDynRing(const u8* p) { return gDynData && p >= gDynData && p < gDynData + 0x177000; }
static bool PlausibleF32(u32 bits) {
    u32 e = (bits >> 23) & 0xFF;
    if (e == 0) return (bits & 0x7FFFFFFF) == 0;  // zero ok, denormals not
    if (e == 0xFF) return false;
    return e >= 127 - 20 && e <= 127 + 20;  // |v| in ~[1e-6, 1e6]
}

static bool ArraysHostOrder(u32 lo, const VtxFmt& f, int count, const u8* data, int vat,
                            bool* settled = nullptr) {
    bool dummy;
    if (!settled) settled = &dummy;
    *settled = true;  // the answer holds for the rest of the frame
    static const int force = NC_ENV("NICECRASH_ARRAYBE") ? 1 : NC_ENV("NICECRASH_ARRAYLE") ? 2 : 0;
    if (force) return force == 2;
    // array base -> host order, and the display frame it was last judged in: judged again once per frame (the
    // memory can be reused for the other kind of array), not at every draw (12 positions scored per draw was ~20%
    // of gxr_draw in the race).
    struct Known { bool host; int frame; };
    static std::unordered_map<u32, Known> known;
    int pt = (lo >> 9) & 3;
    if (pt < 2) return false;  // positions come through the FIFO: no array to judge
    u32 base = g_gx.cp[0xA0], stride = g_gx.cp[0xB0] & 0xFF;
    auto it = known.find(base);
    if (it != known.end() && it->second.frame == g_frameNo) return it->second.host;
    *settled = false;
    if (f.posFmt != 4) return it != known.end() && it->second.host;
    int off = (lo & 1);
    for (int i = 0; i < 8; i++) off += (lo >> (1 + i)) & 1;
    int vs = gxr_vertex_size(vat);
    int scoreBE = 0, scoreLE = 0;
    for (int n = 0; n < count && n < 12; n++) {
        const u8* v = data + (size_t)n * vs + off;
        u32 idx = pt == 2 ? v[0] : be16(v);
        if ((pt == 2 && idx == 0xFF) || (pt == 3 && idx == 0xFFFF)) continue;
        const u8* a = Phys(base) + idx * stride;
        if (!HostOk(a, (size_t)f.posCnt * 4)) continue;
        for (int c = 0; c < f.posCnt; c++) {
            scoreBE += PlausibleF32(be32(a + c * 4));
            scoreLE += PlausibleF32(le32(a + c * 4));
        }
    }
    if (scoreBE == scoreLE) return it != known.end() && it->second.host;
    bool hostOrder = scoreLE > scoreBE;
    known[base] = {hostOrder, g_frameNo};
    *settled = true;
    return hostOrder;
}

// The draw batch: vertices of consecutive draws with the same GL state, drawn with one call.
struct BV {
    float pos[4];
    u8 c0[4], c1[4];
    float tc[8][2];
};
// Each draw's vertices once, packed with only the batch's texture coordinates (stride = BvStride(g_bNTex)): BV's
// first 24 + 8 * nTex bytes. A full BV is 88 bytes; most batches use one or two coordinate sets.
template <class T> struct Buf {  // grows without clearing (a vector's resize wrote zeros over every new vertex first)
    T* p = nullptr;
    size_t n = 0, cap = 0;
    T* Add(size_t k) {
        if (n + k > cap) {
            cap = (n + k) * 2;
            p = (T*)realloc(p, cap * sizeof(T));
        }
        n += k;
        return p + n - k;
    }
};
static Buf<u8> g_batch;
static size_t g_batchN;  // vertices in g_batch
static Buf<unsigned> g_batchIdx;  // triangles as indices into g_batch
static unsigned g_nFlush, g_nApply, g_nDraw, g_nVtx, g_nVtxNew;  // per display frame (NICECRASH_FRAMETIME)
static bool g_stateDirty = true, g_batchValid, g_bTev, g_bTexOn;
// NICECRASH_FRAMETIME: render thread time by part, TSC cycles (draw calls, texture binds, vertices, state, copies).
// The TSC, not QueryPerformanceCounter: under Wine that costs ~280 ns a call, which per draw doubled the frame.
unsigned long long g_sec[6];
static const bool g_secOn = getenv("NICECRASH_FRAMETIME") != nullptr;
struct SecTimer {
    int k;
    unsigned long long t0;
    explicit SecTimer(int k) : k(k), t0(g_secOn ? __builtin_ia32_rdtsc() : 0) {}
    ~SecTimer() {
        if (g_secOn) g_sec[k] += __builtin_ia32_rdtsc() - t0;
    }
};
static bool g_bGpu;  // the batch is GV vertices for the GPU vertex program (sdk/gxvertex.inc gpu)
static int g_bNTex, g_bStride = 24;
static bool g_glUnknown = true;  // GL state not (only) what ApplyState left
static inline int BvStride(int nTex) { return 24 + 8 * (nTex > 0 ? nTex : 0); }
static bool g_heldMark;  // gputime::BatchMark: the batch is one the sky hold drew late (sky::DrawList)

void gxr_state_dirty() { g_stateDirty = g_glUnknown = true; }
static bool g_bpWritten;  // since the pass recorder (reuse) last looked
void gxr_regs_dirty() { g_stateDirty = g_bpWritten = true; }

// What a batch's GL state depends on: the BP registers the draw code reads and the TEV colours, as they were when it was
// set up. Registers often change and change back between draws, and others (copy setup, tokens, texture scales) do not
// matter to drawing: the batch then goes on. NICECRASH_FULLSTATE=1: all the state at every register change, as before.
// NICECRASH_STATECHECK=1: each time only part of the GL state is set, or none, it is compared with setting all of it.
static const bool g_stateCheck = getenv("NICECRASH_STATECHECK") != nullptr;
static bool g_checkNow;
struct GLState {
    GLint v[64];
};
static GLState g_stateBefore;
static int g_stateBeforeW, g_stateBeforeH;  // the window size the snapshot was taken at
static GLState ReadGLState() {
    GLState s{};
    int n = 0;
    auto num = [&](GLenum e, int k = 1) {
        glGetIntegerv(e, s.v + n);
        n += k;
    };
    num(GL_VIEWPORT, 4);
    num(0x8CA6);  // framebuffer
    num(0x8B8D);  // program
    num(0x84E0);  // active texture
    const bool sc = glIsEnabled(GL_SCISSOR_TEST), bl = glIsEnabled(GL_BLEND), z = glIsEnabled(GL_DEPTH_TEST),
               at = glIsEnabled(GL_ALPHA_TEST), lo = glIsEnabled(GL_COLOR_LOGIC_OP);
    s.v[n++] = sc | bl << 1 | z << 2 | at << 3 | lo << 4 | glIsEnabled(GL_CULL_FACE) << 5 | glIsEnabled(GL_TEXTURE_2D) << 6;
    // Settings of something that is off do not count.
    if (sc) num(GL_SCISSOR_BOX, 4); else n += 4;
    if (bl) { num(0x80C9); num(0x80C8); num(0x80CB); num(0x80CA); num(0x8009); num(0x883D); num(0x8005, 4); } else n += 10;
    if (z) num(GL_DEPTH_FUNC); else n++;
    if (at) { num(GL_ALPHA_TEST_FUNC); num(GL_ALPHA_TEST_REF); } else n += 2;
    if (lo) num(GL_LOGIC_OP_MODE); else n++;
    num(GL_DEPTH_WRITEMASK);
    num(GL_COLOR_WRITEMASK, 4);
    GLint act = s.v[6];
    for (int st = 0, done = 0; st < (int)((g_gx.bp[0x00] >> 10) & 15) + 1; st++) {
        u32 o = g_gx.bp[0x28 + st / 2] >> ((st & 1) * 12);
        int m = o & 7;
        if (!((o >> 6) & 1) || (done >> m) & 1) continue;
        done |= 1 << m;
        gxt_active_texture(m);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &s.v[40 + m]);
    }
    for (int i = 0, nInd = (g_gx.bp[0x00] >> 16) & 7; i < nInd && i < 4; i++) {
        int m = (g_gx.bp[0x27] >> (6 * i)) & 7;
        gxt_active_texture(m);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &s.v[40 + m]);
    }
    gxt_active_texture(act - 0x84C0);
    return s;
}
static void CheckGLState() {
    GLState now = ReadGLState();
    static unsigned ok, bad;
    if (!memcmp(&now, &g_stateBefore, sizeof now)) ok++;
    else if (bad++ < 20) {
        fprintf(stderr, "[statecheck] frame %d:", g_frameNo);
        for (int i = 0; i < 64; i++)
            if (now.v[i] != g_stateBefore.v[i]) fprintf(stderr, " [%d] %x|%x", i, g_stateBefore.v[i], now.v[i]);
        fprintf(stderr, "\n");
    }
    static int at;
    if (g_frameNo / 300 != at) {
        at = g_frameNo / 300;
        fprintf(stderr, "[statecheck] frame %d: %u the same, %u different\n", g_frameNo, ok, bad);
    }
}
struct DrawRegs {
    u32 bp[128], tev[16];
};
static DrawRegs g_drawRegs;
static void ReadDrawRegs(DrawRegs& d) {
    static u8 list[128];
    static int n;
    if (!n) {
        auto add = [](int a, int b) { for (int r = a; r <= b; r++) list[n++] = (u8)r; };
        add(0x00, 0x00); add(0x06, 0x0E); add(0x10, 0x1F); add(0x20, 0x21); add(0x25, 0x2F); add(0x40, 0x43);
        add(0x80, 0x83); add(0x88, 0x8B); add(0x94, 0x9B); add(0xA0, 0xA3); add(0xA8, 0xAB); add(0xB4, 0xBB);
        add(0xC0, 0xDF); add(0xEE, 0xF3); add(0xF6, 0xFD);
    }
    for (int i = 0; i < n; i++) d.bp[i] = g_gx.bp[list[i]];
    for (int i = n; i < 128; i++) d.bp[i] = 0;
    memcpy(d.tev, g_gx.tevReg, 32);
    memcpy(d.tev + 8, g_gx.tevKonst, 32);
}
// NICECRASH_BREAKLOG=1: which registers end draw batches (per changed register, every 600 display frames).
static const bool g_breakLog = getenv("NICECRASH_BREAKLOG") != nullptr;
static unsigned g_breakHist[160], g_breakOther[4];  // [0..127] BP list slots, 128.. TEV reg/konst; other: unknown, window
static void BreakLogDump() {
    static u8 list[128];
    static int n;
    if (!n) {
        auto add = [](int a, int b) { for (int r = a; r <= b; r++) list[n++] = (u8)r; };
        add(0x00, 0x00); add(0x06, 0x0E); add(0x10, 0x1F); add(0x20, 0x21); add(0x25, 0x2F); add(0x40, 0x43);
        add(0x80, 0x83); add(0x88, 0x8B); add(0x94, 0x9B); add(0xA0, 0xA3); add(0xA8, 0xAB); add(0xB4, 0xBB);
        add(0xC0, 0xDF); add(0xEE, 0xF3); add(0xF6, 0xFD);
    }
    fprintf(stderr, "[break] frame %d: gl state unknown %u, no batch %u, window %u; changed registers:", g_frameNo,
            g_breakOther[0], g_breakOther[1], g_breakOther[2]);
    for (int k = 0; k < 24; k++) {
        int best = -1;
        for (int i = 0; i < 160; i++)
            if (g_breakHist[i] && (best < 0 || g_breakHist[i] > g_breakHist[best])) best = i;
        if (best < 0) break;
        if (best < 128) fprintf(stderr, " bp%02x:%u", best < n ? list[best] : 0xFF, g_breakHist[best]);
        else fprintf(stderr, " %s%d:%u", best < 136 ? "tevreg" : "konst", (best - 128) & 7, g_breakHist[best]);
        g_breakHist[best] = 0;
    }
    fprintf(stderr, "\n");
    memset(g_breakHist, 0, sizeof g_breakHist);
    memset(g_breakOther, 0, sizeof g_breakOther);
}
static bool SameDrawRegs() {
    DrawRegs now;
    ReadDrawRegs(now);
    if (!memcmp(&now, &g_drawRegs, sizeof now)) return true;
    if (g_breakLog) {
        for (int i = 0; i < 128; i++) g_breakHist[i] += now.bp[i] != g_drawRegs.bp[i];
        for (int i = 0; i < 16; i++) g_breakHist[128 + i] += now.tev[i] != g_drawRegs.tev[i];
    }
    g_drawRegs = now;
    return false;
}

// NICECRASH_GPUTIME=1: GPU timestamps at the EFB copies and the presentation; every 300 display copies, the GPU time
// between consecutive marks (the time from one to the next on the GPU's clock, so idle gaps count when the GPU waits
// for commands), per display copy.
bool rw_flag(const char* name);  // sdk/gxtev.cpp (NICECRASH_RW)
namespace gputime {
const bool g_on = getenv("NICECRASH_GPUTIME") != nullptr;
typedef void(APIENTRY* GenQ_t)(GLsizei, GLuint*);
typedef void(APIENTRY* QCounter_t)(GLuint, GLenum);
typedef void(APIENTRY* GetQi_t)(GLuint, GLenum, GLint*);
typedef void(APIENTRY* GetQu64_t)(GLuint, GLenum, unsigned long long*);
GenQ_t genQ;
QCounter_t counter;
GetQi_t getQi;
GetQu64_t getQu64;
struct Mark { GLuint q; std::string label; };
std::vector<Mark> g_pending;  // in issue order
std::vector<GLuint> g_free;
std::string g_lastLabel;
char g_after[24] = "disp";  // the last copy (per-batch labels)
unsigned long long g_lastT;
std::unordered_map<std::string, std::pair<double, unsigned>> g_sum;  // "from -> to": ms, count
unsigned g_frames;
void Collect() {
    size_t done = 0;
    for (; done < g_pending.size(); done++) {
        GLint avail = 0;
        getQi(g_pending[done].q, 0x8867 /* GL_QUERY_RESULT_AVAILABLE */, &avail);
        if (!avail) break;
        unsigned long long t = 0;
        getQu64(g_pending[done].q, 0x8866 /* GL_QUERY_RESULT */, &t);
        if (g_lastT) {
            static const bool perBatch = getenv("NICECRASH_GPUTIME")[0] >= '2';
            auto& e = g_sum[perBatch ? g_pending[done].label : g_lastLabel + " -> " + g_pending[done].label];
            e.first += (t - g_lastT) / 1e6;
            e.second++;
        }
        g_lastT = t;
        g_lastLabel = g_pending[done].label;
        g_free.push_back(g_pending[done].q);
    }
    g_pending.erase(g_pending.begin(), g_pending.begin() + (ptrdiff_t)done);
}
void MarkAt(const std::string& label) {
    if (!g_on) return;
    if (!genQ) {
        genQ = (GenQ_t)(void*)wglGetProcAddress("glGenQueries");
        counter = (QCounter_t)(void*)wglGetProcAddress("glQueryCounter");
        getQi = (GetQi_t)(void*)wglGetProcAddress("glGetQueryObjectiv");
        getQu64 = (GetQu64_t)(void*)wglGetProcAddress("glGetQueryObjectui64v");
        if (!genQ || !counter || !getQi || !getQu64) {
            fprintf(stderr, "[gputime] no timer queries\n");
            genQ = nullptr;
            return;
        }
    }
    if (!counter) return;
    if (g_pending.size() > 32) Collect();
    GLuint q;
    if (g_free.empty()) genQ(1, &q);
    else q = g_free.back(), g_free.pop_back();
    counter(q, 0x8E28 /* GL_TIMESTAMP */);
    g_pending.push_back({q, label});
}
void FrameDone() {
    if (!g_on || ++g_frames < 300) return;
    std::vector<std::pair<double, std::string>> rows;
    double total = 0;
    for (auto& kv : g_sum) {
        rows.push_back({kv.second.first / g_frames, kv.first + " (x" + std::to_string(kv.second.second / g_frames) + ")"});
        total += kv.second.first / g_frames;
    }
    std::sort(rows.rbegin(), rows.rend());
    fprintf(stderr, "[gputime] per display copy: %.2f ms in all\n", total);
    static const int nRows = getenv("NICECRASH_GPUTIME")[0] >= '2' ? 90 : 14;
    for (size_t i = 0; i < rows.size() && (int)i < nRows; i++) fprintf(stderr, "[gputime]   %6.2f ms  %s\n", rows[i].first, rows[i].second.c_str());
    g_sum.clear();
    g_frames = 0;
}
// One mark per run of batches with the same label (a mark per batch slowed the frame from 22 to 30 ms on the UHD 620).
// It is issued when the label changes, so it closes the run before it. The two alpha passes of a model count as one
// label ("2pass"): pass 0 is alpha compare LEQUAL with depth writes off, pass 1 the batch after it.
std::string g_runLabel;
bool g_prevPass0;
void RunEnd() {
    if (!g_runLabel.empty()) MarkAt(g_runLabel);
    g_runLabel.clear();
}
// The label of the batch being collected, taken when its state is set up (at the flush the registers are already the
// next batch's): NoteLabel. BatchMark, at the flush, returns true when the batch is to be skipped:
// NICECRASH_RWSKIP=<text>[;<text>...] drops every batch whose label contains one of the texts (what a part of the frame
// is, by what disappears, and what it costs).
char g_label[112];
u32 g_logBp[8], g_logReg[8], g_logKon[8], g_logImg[2][3];
bool LabelsOn() {
    static const bool on = (g_on && getenv("NICECRASH_GPUTIME")[0] >= '2') || getenv("NICECRASH_RWSKIP") || getenv("NICECRASH_RWLOG") ||
                           getenv("NICECRASH_RWVTX") || getenv("NICECRASH_RWSEQ");
    return on;
}
// NICECRASH_RWSEQ=<retrace>[,<frames>]: every batch of the display frames after that retrace, in order: its label,
// vertices, indices and where its vertices land (EFB pixels; "w<=0" when one is behind the eye).
int g_seqLeft = -1;  // frames still to print; -1 = not started
void SeqFrame() {
    static const char* e = getenv("NICECRASH_RWSEQ");
    if (!e) return;
    if (g_seqLeft > 0) {
        if (!--g_seqLeft) g_seqLeft = 0;
        if (g_seqLeft) fprintf(stderr, "[rwseq] ---- frame %d\n", g_frameNo);
        return;
    }
    if (g_seqLeft < 0 && sdk_vi_retrace_count() >= (unsigned)atoi(e)) {
        const char* c = strchr(e, ',');
        g_seqLeft = c ? atoi(c + 1) + 1 : 2;
        fprintf(stderr, "[rwseq] ---- frame %d (retrace %u)\n", g_frameNo, sdk_vi_retrace_count());
    }
}
void SeqNote(const char* what) {
    if (g_seqLeft > 0) fprintf(stderr, "[rwseq] %s\n", what);
}
void NoteLabel() {
    if (!LabelsOn()) return;
    char* b = g_label;
    const size_t bn = sizeof g_label;
    u32 o = g_gx.bp[0x28];
    int m = o & 7;
    u32 ac = g_gx.bp[0xF3];
    static const bool byImg = g_on && getenv("NICECRASH_GPUTIME")[0] == '3';
    const int sy0 = (int)(g_gx.bp[0x20] & 0x7FF) - 342, sy1 = (int)(g_gx.bp[0x21] & 0x7FF) - 342 + 1;
    const bool pass0 = ((ac >> 16) & 7) == 3 && !((g_gx.bp[0x40] >> 4) & 1);
    if (pass0 || g_prevPass0)
        snprintf(b, bn, "after %s %s batch 2pass blend %06x st %d", g_after, sy1 - sy0 >= 400 ? "full" : "part",
                 g_gx.bp[0x41] & 0xFFFFFF, (int)((g_gx.bp[0x00] >> 10) & 15) + 1);
    else
        snprintf(b, bn, "after %s %s batch img %06x blend %06x z %02x ac %d%d st %d", g_after, sy1 - sy0 >= 400 ? "full" : "part",
                 byImg && ((o >> 6) & 1) ? g_gx.bp[(m < 4 ? 0x94 : 0xB4) + (m & 3)] & 0xFFFFFF : 0, g_gx.bp[0x41] & 0xFFFFFF,
                 g_gx.bp[0x40] & 0x1F, (int)((ac >> 16) & 7), (int)((ac >> 19) & 7), (int)((g_gx.bp[0x00] >> 10) & 15) + 1);
    g_prevPass0 = pass0;
    if (getenv("NICECRASH_RWLOG")) {  // the registers NICECRASH_RWLOG prints, as this batch has them
        static const u8 regs[8] = {0xC0, 0xC1, 0xC2, 0xC3, 0x28, 0xF6, 0xF7, 0xF3};
        for (int i = 0; i < 8; i++) g_logBp[i] = g_gx.bp[regs[i]] & 0xFFFFFF;
        memcpy(g_logReg, g_gx.tevReg, sizeof g_logReg);
        memcpy(g_logKon, g_gx.tevKonst, sizeof g_logKon);
        for (int t = 0; t < 2; t++) {
            int tm = (g_gx.bp[0x28] >> (t * 12)) & 7;
            g_logImg[t][0] = g_gx.bp[(tm < 4 ? 0x88 : 0xA8) + (tm & 3)];
            g_logImg[t][1] = g_gx.bp[(tm < 4 ? 0x94 : 0xB4) + (tm & 3)];
            g_logImg[t][2] = (u32)tm;
        }
    }
}
bool BatchMark() {
    if (!LabelsOn()) return false;
    static const bool perBatch = g_on && getenv("NICECRASH_GPUTIME")[0] >= '2';
    static const char* skip = getenv("NICECRASH_RWSKIP");
    const char* b = g_label;
    // NICECRASH_RWVTX=1: the batches, vertices and indices of each label, per frame, every 600 frames from retrace 3000 on.
    static const bool vtx = getenv("NICECRASH_RWVTX") != nullptr;
    if (vtx && sdk_vi_retrace_count() >= 3000) {
        struct N { unsigned long long b, v, i; };
        static std::unordered_map<std::string, N> sum;
        static int f0 = g_frameNo;
        N& e = sum[b];
        e.b++, e.v += g_batchN, e.i += g_batchIdx.n;
        if (g_frameNo - f0 >= 600) {
            std::vector<std::pair<unsigned long long, std::string>> rows;
            for (auto& kv : sum) rows.push_back({kv.second.v, kv.first});
            std::sort(rows.rbegin(), rows.rend());
            const double n = g_frameNo - f0;
            for (size_t k = 0; k < rows.size() && k < 40; k++) {
                const N& r = sum[rows[k].second];
                fprintf(stderr, "[rwvtx] %7.0f vertices %7.0f indices %6.1f batches  %s\n", r.v / n, r.i / n, r.b / n, rows[k].second.c_str());
            }
            sum.clear();
            f0 = g_frameNo;
        }
    }
    if (g_seqLeft > 0) {
        if (g_batchN && !g_bGpu) {
            const int stride = BvStride(g_bNTex);
            float x0 = 1e30f, x1 = -1e30f, y0 = 1e30f, y1 = -1e30f;
            bool behind = false;
            for (size_t k = 0; k < g_batchN; k++) {
                const BV* v = (const BV*)(g_batch.p + k * stride);
                if (!(v->pos[3] > 0)) { behind = true; continue; }
                x0 = fminf(x0, v->pos[0] / v->pos[3]); x1 = fmaxf(x1, v->pos[0] / v->pos[3]);
                y0 = fminf(y0, v->pos[1] / v->pos[3]); y1 = fmaxf(y1, v->pos[1] / v->pos[3]);
            }
            fprintf(stderr, "[rwseq] %5zu v %6zu i x %.0f..%.0f y %.0f..%.0f%s | %s\n", g_batchN, g_batchIdx.n, x0, x1, y0, y1,
                    behind ? " w<=0" : "", b);
        } else {
            fprintf(stderr, "[rwseq] %s batch | %s\n", g_bGpu ? "gpu" : g_heldMark ? "held" : "repeat", b);
        }
    }
    if (perBatch && g_runLabel != b) {
        RunEnd();
        g_runLabel = b;
    }
    // NICECRASH_RWLOG=<text>: what the batches with this label are (the first 16 from retrace 3000 on, then 1 in 4000).
    static const char* logPat = getenv("NICECRASH_RWLOG");
    if (logPat && strstr(b, logPat) && !g_bGpu && sdk_vi_retrace_count() >= 3000) {
        static unsigned n;
        if (n++ < 16 || n % 4000 == 0) {
            const int stride = BvStride(g_bNTex);
            float x0 = 1e30f, x1 = -1e30f, y0 = 1e30f, y1 = -1e30f;
            int a0 = 255, a1 = 0;
            for (size_t k = 0; k < g_batchN; k++) {
                const BV* v = (const BV*)(g_batch.p + k * stride);
                float w = v->pos[3] != 0 ? v->pos[3] : 1;
                x0 = fminf(x0, v->pos[0] / w); x1 = fmaxf(x1, v->pos[0] / w);
                y0 = fminf(y0, v->pos[1] / w); y1 = fmaxf(y1, v->pos[1] / w);
                a0 = std::min(a0, (int)v->c0[3]); a1 = std::max(a1, (int)v->c0[3]);
            }
            fprintf(stderr, "[rwlog] retrace %u frame %d: %s: %zu vertices, %zu indices, x %.0f..%.0f y %.0f..%.0f, vertex alpha %d..%d\n",
                    sdk_vi_retrace_count(), g_frameNo, b, g_batchN, g_batchIdx.n, x0, x1, y0, y1, a0, a1);
            fprintf(stderr, "[rwlog]   tev c0 %06x a0 %06x c1 %06x a1 %06x order %06x ksel %06x %06x acmp %06x reg %08x %08x %08x %08x %08x %08x %08x %08x kon %08x %08x %08x %08x\n",
                    g_logBp[0], g_logBp[1], g_logBp[2], g_logBp[3], g_logBp[4], g_logBp[5], g_logBp[6], g_logBp[7], g_logReg[0], g_logReg[1], g_logReg[2],
                    g_logReg[3], g_logReg[4], g_logReg[5], g_logReg[6], g_logReg[7], g_logKon[0], g_logKon[1], g_logKon[2], g_logKon[3]);
            for (int t = 0; t < 2; t++)
                fprintf(stderr, "[rwlog]   stage %d texmap %u: %ux%u fmt %u at %08x\n", t, g_logImg[t][2], (g_logImg[t][0] & 0x3FF) + 1,
                        ((g_logImg[t][0] >> 10) & 0x3FF) + 1, (g_logImg[t][0] >> 20) & 15, (g_logImg[t][1] & 0xFFFFFF) << 5);
        }
    }
    if (skip) {
        static std::vector<std::string> pats;
        if (pats.empty())
            for (const char* q = skip; *q;) {
                const char* e = strchr(q, ';');
                pats.emplace_back(q, e ? (size_t)(e - q) : strlen(q));
                for (char& ch : pats.back())
                    if (ch == '_') ch = ' ';  // an autorun.cmd ENV line cannot carry spaces
                q = e ? e + 1 : q + strlen(q);
            }
        for (auto& pt : pats)
            if (strstr(b, pt.c_str())) return true;
    }
    return false;
}
}  // namespace gputime
void gxr_gpu_mark(const char* label) {
    gputime::RunEnd();
    gputime::MarkAt(label);
}

// ---- A pass drawn again unchanged ----
// Each race frame starts with a top-down picture of the ground's light map: two 512x512 quads drawn into the corner of
// the EFB and copied to a texture (game/swlmap.cpp RenderSwlMap). Its inputs change only when the ground does, so it is
// the same picture frame after frame, but at the window's resolution it costs an integrated GPU some 2 ms a frame.
// So the draws between a display copy and a texture copy that follows within a few draws are recorded instead of
// drawn, together with everything their pixels depend on: the batches' computed vertices and indices, the BP, TEV and
// XF registers at each state set-up, what each texture map holds (GL texture and content checksum), the EFB's cleared
// contents they start on and the copy's registers. When all of that is byte for byte what the last copy to the same
// address was made from, the copy texture and its RAM image already hold the result: the draws and the copy are left
// out and only the copy's clear is done. Otherwise the recorded draws are drawn now, as if they had never been held.
// The draws must stay inside the copied rectangle (their scissor), which the clear then wipes whole.
// CPU vertex path only. NICECRASH_NOPASSREUSE=1: off. NICECRASH_PASSREUSELOG=1: counts every 600 frames.
// NICECRASH_PASSREUSECHECK=1: a pass that would be reused is drawn and copied anyway, and the new copy texture is
// compared with the old one, pixel by pixel.
static bool GpuTL();
namespace reuse {
struct Rect {
    int x0, y0, x1, y1;  // GL window pixels
    bool operator==(const Rect& o) const { return x0 == o.x0 && y0 == o.y0 && x1 == o.x1 && y1 == o.y1; }
};
inline bool Inside(const Rect& a, const Rect& b) { return a.x0 >= b.x0 && a.y0 >= b.y0 && a.x1 <= b.x1 && a.y1 <= b.y1; }
const bool g_off = getenv("NICECRASH_NOPASSREUSE") != nullptr;
const bool g_log = getenv("NICECRASH_PASSREUSELOG") != nullptr;
const bool g_check = getenv("NICECRASH_PASSREUSECHECK") != nullptr;
std::vector<u8> g_checkOld;
u32 g_checkDst;
unsigned long long g_checkSame, g_checkDiff;
std::vector<u8> TexPixels(const EfbCopy& c) {
    std::vector<u8> px((size_t)c.tw * c.th * 4);
    glBindTexture(GL_TEXTURE_2D, c.id);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    return px;
}
// After a copy: was the texture a reuse would have kept the same as the one just made?
void Check(u32 dst) {
    if (g_checkOld.empty() || dst != g_checkDst) return;
    auto c = g_efbCopies.find(dst);
    if (c != g_efbCopies.end()) {
        const std::vector<u8> now = TexPixels(c->second);
        size_t bad = 0;
        if (now.size() != g_checkOld.size()) bad = now.size() / 4;
        else
            for (size_t i = 0; i < now.size(); i += 4) bad += memcmp(&now[i], &g_checkOld[i], 4) != 0;
        (bad ? g_checkDiff : g_checkSame)++;
        if (bad && g_checkDiff <= 10) fprintf(stderr, "[passreuse] frame %d: copy %08x drawn again differs in %zu pixels\n", g_frameNo, dst, bad);
        if ((g_checkSame + g_checkDiff) % 300 == 0)
            fprintf(stderr, "[passreuse] frame %d: %llu reusable copies drawn again came out the same, %llu different\n", g_frameNo, g_checkSame, g_checkDiff);
    }
    g_checkOld.clear();
    gxr_state_dirty();
}
const size_t kMaxRec = 256;
struct Rec {
    int prim, vat, count;
    size_t snap;  // its registers: g_snaps[snap]
    std::vector<u8> data;
};
std::vector<Rec> g_recs;
size_t g_nRec;
std::vector<GXRegs> g_snaps;  // the registers, kept once per run of draws that share them
size_t g_nSnap;
u32 g_snapVer[3];
unsigned long long g_snapsMade;
bool g_cap;     // recording: draws are not drawn
bool g_replay;  // drawing the recorded draws
bool g_bad;     // this recording cannot stand for its pixels
bool g_inCopy, g_first, g_likely;
bool g_indexed;  // a recorded draw reads vertex arrays from the game's memory
unsigned g_nDraws;  // since the display copy
std::vector<u8> g_sig;  // everything the recorded draws' pixels depend on
Rect g_drawn;           // their scissors, joined
Rect g_cleared;         // what the last display copy cleared
u32 g_stray = 1;        // bumped when something is drawn or cleared outside g_cleared
struct {
    bool known;
    u32 stray, v[3];
    Rect r;
} g_lastClear;  // the last texture copy's clear that reached outside g_cleared
std::unordered_map<u32, std::vector<u8>> g_made;  // by copy address: what its texture was made from
unsigned g_nHit, g_nMiss, g_why[6];

inline void Sig(const void* p, size_t n) { g_sig.insert(g_sig.end(), (const u8*)p, (const u8*)p + n); }
Rect ScissorRect(int ww, int wh) {  // as ApplyScissor sets it, clipped to the window
    u32 tl = g_gx.bp[0x20], br = g_gx.bp[0x21];
    int x0 = (int)((tl >> 12) & 0x7FF) - 342, y0 = (int)(tl & 0x7FF) - 342;
    int x1 = (int)((br >> 12) & 0x7FF) - 342 + 1, y1 = (int)(br & 0x7FF) - 342 + 1;
    if (!(x1 > x0 && y1 > y0)) return {0, 0, ww, wh};
    Rect r{x0 * ww / 640, (480 - y1) * wh / 480, 0, 0};
    r.x1 = r.x0 + (x1 - x0) * ww / 640;
    r.y1 = r.y0 + (y1 - y0) * wh / 480;
    if (r.x0 < 0) r.x0 = 0;
    if (r.y0 < 0) r.y0 = 0;
    if (r.x1 > ww) r.x1 = ww;
    if (r.y1 > wh) r.y1 = wh;
    return r;
}
// A batch's state has been set up.
void State(int ww, int wh) {
    const Rect r = ScissorRect(ww, wh);
    if (!g_cap) {
        if (!Inside(r, g_cleared)) g_stray++;
        return;
    }
    if (r.x0 < g_drawn.x0) g_drawn.x0 = r.x0;
    if (r.y0 < g_drawn.y0) g_drawn.y0 = r.y0;
    if (r.x1 > g_drawn.x1) g_drawn.x1 = r.x1;
    if (r.y1 > g_drawn.y1) g_drawn.y1 = r.y1;
    Sig(g_gx.bp, sizeof g_gx.bp);
    Sig(g_gx.tevReg, sizeof g_gx.tevReg);
    Sig(g_gx.tevKonst, sizeof g_gx.tevKonst);
    Sig(g_gx.xf + 0x1000, 0x100 * 4);
}
void Replay();
void Record(int prim, int vat, int count, const u8* data) {
    const size_t bytes = (size_t)count * gxr_vertex_size(vat);
    if (g_nRec >= kMaxRec || bytes > 65536) {
        Replay();
        return;
    }
    if (g_recs.size() <= g_nRec) g_recs.resize(g_nRec + 1);
    Rec& r = g_recs[g_nRec++];
    r.prim = prim, r.vat = vat, r.count = count;
    r.data.resize(bytes + 16);  // 16-byte tail slack for fastv::Vertices 4-byte reads (matches renderthread.cpp:163)
    if (bytes) memcpy(r.data.data(), data, bytes);
    memset(r.data.data() + bytes, 0, 16);
    if (!g_nSnap || g_bpWritten || g_snapVer[0] != g_cpVer || g_snapVer[1] != g_xfVer || g_snapVer[2] != g_xfSetVer) {
        if (g_snaps.size() <= g_nSnap) g_snaps.resize(g_nSnap + 1);
        g_snaps[g_nSnap++] = g_gx;
        g_bpWritten = false;
        g_snapVer[0] = g_cpVer, g_snapVer[1] = g_xfVer, g_snapVer[2] = g_xfSetVer;
        g_snapsMade++;
    }
    r.snap = g_nSnap - 1;
    const u32 lo = g_gx.cp[0x50], hi = g_gx.cp[0x60];
    if ((lo & 0x15400) || (hi & 0xAAAA)) g_indexed = true;  // an attribute by index (types 2 and 3)
}
// A clear has been done.
void Cleared(bool toXfb, const Rect& r, u32 ar, u32 gb, u32 z, int ww, int wh) {
    if (!toXfb) {
        if (Inside(r, g_cleared)) return;  // the next display copy clears it again
        g_stray++;
        g_lastClear.known = true;
        g_lastClear.stray = g_stray;
        g_lastClear.v[0] = ar, g_lastClear.v[1] = gb, g_lastClear.v[2] = z;
        g_lastClear.r = r;
        return;
    }
    if (!(r == g_cleared)) g_stray++;
    g_cleared = r;
    g_first = true;
    g_nDraws = 0;
    if (g_off || !g_likely || GpuTL()) return;
    g_cap = true;
    g_bad = g_indexed = false;
    g_nRec = g_nSnap = 0;
    g_sig.clear();
    g_drawn = {ww, wh, 0, 0};
    const u32 head[9] = {(u32)ww, (u32)wh, (u32)r.x0, (u32)r.y0, (u32)r.x1, (u32)r.y1, ar, gb, z};
    Sig(head, sizeof head);
}
// A copy is about to be made of rectangle r. True: its texture already holds this picture.
bool AtCopy(bool toXfb, bool clear, const Rect& r, int pw, int ph) {
    const bool first = g_first;
    g_first = false;
    const u32 dst = (g_gx.bp[0x4B] & 0xFFFFFF) << 5;
    if (!g_cap) {
        if (first) g_likely = !toXfb && clear && g_nDraws && g_nDraws <= kMaxRec;
        if (g_log && first && g_frameNo % 600 == 0)
            fprintf(stderr, "[passreuse] frame %d: not held (display copy %d, clear %d, %u draws before the copy)\n", g_frameNo, (int)toXfb, (int)clear, g_nDraws);
        if (!toXfb) g_made.erase(dst);
        return false;
    }
    if (first) g_likely = !toXfb && clear;  // else the next frame is not held
    int why = 0;
    if (toXfb || !clear || (g_gx.bp[0x43] & 7) == 3 || g_bad || !g_nRec) why = 1;
    else if (!Inside(g_drawn, r)) why = 2;
    else if (!Inside(r, g_cleared)) {  // part of it starts on what the last texture copy's clear left
        if (g_lastClear.known && g_lastClear.stray == g_stray && g_lastClear.r == r) Sig(g_lastClear.v, sizeof g_lastClear.v);
        else why = 3;
    }
    Sig(g_gx.bp + 0x40, 0x20 * 4);
    if (!why) {
        auto m = g_made.find(dst);
        auto c = g_efbCopies.find(dst);
        if (m == g_made.end() || m->second != g_sig) why = 4;
        else if (c == g_efbCopies.end() || !c->second.id || c->second.tw != pw || c->second.th != ph) why = 5;
        else if (!c->second.pending &&
                 !(HostOk(Phys(dst), c->second.bytes) && Checksum(Phys(dst), c->second.bytes) == c->second.ramSum))
            why = 5;  // the game wrote over the copy's RAM image
        else if (g_check) {  // draw it anyway and compare (Check)
            g_checkOld = TexPixels(c->second);
            g_checkDst = dst;
            why = 4;
        } else c->second.frame = g_frameNo;
    }
    g_why[why]++;
    if (g_log && g_frameNo % 600 == 0) {
        fprintf(stderr, "[passreuse] frame %d: %u passes reused, %u drawn (not a held copy %u, outside the copy %u, start unknown %u, changed %u, texture %u)\n",
                g_frameNo, g_why[0], g_nMiss, g_why[1], g_why[2], g_why[3], g_why[4], g_why[5]);
        fprintf(stderr, "[passreuse]   this pass: %zu draws, %zu register sets, %zu bytes compared\n", g_nRec, g_nSnap, g_sig.size());
    }
    if (!why) {
        g_cap = false;
        g_nRec = 0;
        g_nHit++;
        return true;
    }
    g_nMiss++;
    Replay();
    if (!toXfb) {
        if (why >= 4) g_made[dst].swap(g_sig);
        else g_made.erase(dst);
    }
    return false;
}

// A copy can be the only full resolution picture. Even after a long absence, keep it
// unless BindEfbCopy would reject it because the game wrote over its RAM image.
void RetireOverwrittenCopies() {
    if (g_frameNo % 64) return;
    int budget = 4;
    for (auto it = g_efbCopies.begin(); it != g_efbCopies.end();) {
        const EfbCopy& c = it->second;
        const u8* ram = Phys(it->first);
        if (!c.id || c.pending || g_frameNo - c.frame <= 600 || g_frameNo - c.written <= 600 ||
            !c.bytes || !HostOk(ram, c.bytes) || Checksum(ram, c.bytes) == c.ramSum) {
            ++it;
            continue;
        }
        g_made.erase(it->first);
        g_swapped.push_back(c.id);
        it = g_efbCopies.erase(it);
        memset(g_bindTok, 0, sizeof g_bindTok);
        if (!--budget) break;
    }
}
}  // namespace reuse

// ---- Repeated batches (CPU vertex path) ----
// The game draws many models twice in a row with only the alpha compare and the depth write changed in between
// (SetAlphaPassState: the two passes of alpha-tested ground pieces and trees, ~900 a race frame). Those BP registers
// end the batch, but the second batch's vertices come out exactly as the first's: the same vertex bytes, formats and
// arrays (no CP write), the same matrices and lights (no XF write), the same vertex-program inputs. So each batch's
// draws are recorded, and a batch whose draws match the previous batch's one for one skips the vertex work and draws
// the previous batch's vertices and indices again from the streaming ring. When a draw stops matching, the matched
// part is still in g_batch (nothing has written there since) and is taken up again. NICECRASH_NOREPEAT=1: off;
// NICECRASH_REPEATCHECK=1: computes every repeated batch anyway and compares it with the ring's copy.
namespace rep {
struct Draw {
    u32 key;  // prim, vat, vertex-program inputs, stride
    int count;
    size_t off, bytes;  // the draw's vertex bytes in Batch::data
    size_t vEnd, iEnd;  // the batch's vertices and indices after this draw
};
struct Batch {
    std::vector<Draw> d;
    std::vector<u8> data;
    u32 cp, xf, xfs;
    bool ok = true;  // every draw a CPU-path triangle draw, with the same CP and XF state
    intptr_t vAt = -1, iAt = -1;  // in the streaming ring, once drawn
    int stride, nTex;
    size_t nV, nI;
    void Clear() {
        d.clear();
        data.clear();
        ok = true;
        vAt = iAt = -1;
    }
};
Batch g_cur, g_prev;
int g_matched = -1;  // draws of g_prev the current batch has matched so far (it has none of its own yet); -1 = not
const bool g_off = getenv("NICECRASH_NOREPEAT") != nullptr;
const bool g_check = getenv("NICECRASH_REPEATCHECK") != nullptr;
unsigned g_nRepeat, g_nRepeatV;  // per display frame (NICECRASH_FRAMETIME)
int VertexBytes(int vat) {
    static u32 ver[8];
    static int size[8];
    if (ver[vat] != g_cpVer) {
        ver[vat] = g_cpVer;
        size[vat] = gxr_vertex_size(vat);
    }
    return size[vat];
}
// The current batch takes up the first k draws of g_prev, whose vertices and indices are still in g_batch.
void TakePrefix(int k) {
    g_cur.Clear();
    g_cur.cp = g_prev.cp, g_cur.xf = g_prev.xf, g_cur.xfs = g_prev.xfs;
    if (k > 0) {
        const Draw& last = g_prev.d[k - 1];
        g_cur.d.assign(g_prev.d.begin(), g_prev.d.begin() + k);
        g_cur.data.assign(g_prev.data.begin(), g_prev.data.begin() + (ptrdiff_t)(last.off + last.bytes));
        g_batchN = last.vEnd;
        g_batch.n = g_batchN * g_prev.stride;
        g_batchIdx.n = last.iEnd;
    }
    g_matched = -1;
}
}  // namespace rep

namespace fastv { void vpool_drain(); }  // gxvertex.inc: the vertex workers' pending draws, finished
static void DrawGpuBatch();  // after gxvertex.inc
void gxr_flush_batch() {
    fastv::vpool_drain();
    g_reuse++;
    if (rep::g_matched > 0 && !rep::g_check) {
        if (rep::g_matched == (int)rep::g_prev.d.size()) {  // all of it: the previous batch's triangles again
            rep::g_matched = -1;
            rep::g_cur.Clear();
            port_trace("draw", (unsigned)rep::g_prev.nV, (unsigned)rep::g_prev.nI);
            g_nFlush++;
            rep::g_nRepeat++;
            rep::g_nRepeatV += (unsigned)rep::g_prev.nV;
            if (reuse::g_cap) {  // recorded, not drawn
                const u32 h[3] = {(u32)rep::g_prev.nV, (u32)rep::g_prev.nI, (u32)(rep::g_prev.stride << 8 | rep::g_prev.nTex)};
                reuse::Sig(h, sizeof h);
                reuse::Sig(gxt_ring_vertices() + rep::g_prev.vAt, rep::g_prev.nV * rep::g_prev.stride);
                reuse::Sig(gxt_ring_indices() + rep::g_prev.iAt, rep::g_prev.nI * 4);
                return;
            }
            if (sky::g_holdCur) {  // held, not drawn
                sky::HoldRing(rep::g_prev.vAt, rep::g_prev.iAt, rep::g_prev.stride, rep::g_prev.nV, rep::g_prev.nTex, rep::g_prev.nI);
                return;
            }
            if (gputime::BatchMark()) return;
            SecTimer st(0);
            gxt_redraw_stream(GL_TRIANGLES, rep::g_prev.vAt, rep::g_prev.iAt, rep::g_prev.stride, (int)rep::g_prev.nV,
                              rep::g_prev.nTex, (int)rep::g_prev.nI);
            sky::ShadowRing(rep::g_prev.vAt, rep::g_prev.iAt, rep::g_prev.stride, (int)rep::g_prev.nV, rep::g_prev.nTex,
                            (int)rep::g_prev.nI);
            return;
        }
        rep::TakePrefix(rep::g_matched);  // the batch ended part way: draw the matched part as a batch of its own
    }
    if (rep::g_check && rep::g_matched == (int)rep::g_prev.d.size() && rep::g_matched > 0 && g_batchN == rep::g_prev.nV &&
        g_batchIdx.n == rep::g_prev.nI) {
        static unsigned long long same, diff;
        const size_t vb = g_batchN * rep::g_prev.stride;
        bool eq = !memcmp(g_batch.p, gxt_ring_vertices() + rep::g_prev.vAt, vb) &&
                  !memcmp(g_batchIdx.p, gxt_ring_indices() + rep::g_prev.iAt, g_batchIdx.n * 4);
        (eq ? same : diff)++;
        if (!eq && diff <= 10) fprintf(stderr, "[repeat] frame %d: a repeated batch came out different (%zu vertices)\n", g_frameNo, g_batchN);
        static int at;
        if (g_frameNo / 600 != at) {
            at = g_frameNo / 600;
            fprintf(stderr, "[repeat] frame %d: %llu repeated batches the same, %llu different\n", g_frameNo, same, diff);
        }
    }
    rep::g_matched = -1;
    if (!g_batchN) {
        if (g_bGpu) DrawGpuBatch();  // empties the palette
        rep::g_cur.Clear();
        return;
    }
    port_trace("draw", (unsigned)g_batchN, (unsigned)g_batchIdx.n);
    g_nFlush++;
    bool streamed = false;
    // NICECRASH_GPUTIME=2: a mark where the batches' label changes (blend, depth mode, alpha compare, TEV stages, part
    // of the frame); the segment that ends at a mark is that run's GPU time when the GPU is the limit.
    if (sky::g_holdCur) {  // held, not drawn (the sky: drawn after the ground)
        sky::Hold(g_batch.p, BvStride(g_bNTex), g_batchN, g_bNTex, g_batchIdx.p, g_batchIdx.n);
        g_batchIdx.n = 0;
    } else if (gputime::BatchMark()) {
        g_batchIdx.n = 0;
    }
    if (reuse::g_cap) {  // recorded, not drawn
        if (g_bGpu) reuse::g_bad = true;
        const u32 h[3] = {(u32)g_batchN, (u32)g_batchIdx.n, (u32)(BvStride(g_bNTex) << 8 | g_bNTex)};
        reuse::Sig(h, sizeof h);
        reuse::Sig(g_batch.p, g_batchN * BvStride(g_bNTex));
        reuse::Sig(g_batchIdx.p, g_batchIdx.n * 4);
        g_batchIdx.n = 0;
    }
    if (g_bGpu) DrawGpuBatch();
    else if (g_batchIdx.n) {
        SecTimer st(0);
        gxt_draw_arrays(GL_TRIANGLES, g_batch.p, BvStride(g_bNTex), (int)g_batchN, g_bNTex, g_batchIdx.p, (int)g_batchIdx.n);
        streamed = gxt_last_stream(&rep::g_cur.vAt, &rep::g_cur.iAt);
        if (sky::g_check) sky::Shadow(g_batch.p, BvStride(g_bNTex), g_batchN, g_bNTex, g_batchIdx.p, g_batchIdx.n);
    }
    // This batch is the one the next may repeat.
    std::swap(rep::g_prev, rep::g_cur);
    rep::g_prev.ok = rep::g_prev.ok && streamed && !rep::g_prev.d.empty();
    rep::g_prev.stride = BvStride(g_bNTex);
    rep::g_prev.nTex = g_bNTex;
    rep::g_prev.nV = g_batchN;
    rep::g_prev.nI = g_batchIdx.n;
    rep::g_cur.Clear();
    g_batch.n = 0;
    g_batchN = 0;
    g_batchIdx.n = 0;
}

// The end of a FIFO job: as gxr_end_batch, but recorded draws stay held when they can be drawn later just the same
// (every attribute in the FIFO bytes that were recorded: arrays in the game's memory may be rewritten by then).
// The sky stays held too (its vertices are copies); the stencil test is left off for whatever runs between jobs.
void gxr_job_done() {
    reuse::g_inCopy = reuse::g_cap && !reuse::g_indexed;
    sky::g_inJob = true;
    gxr_end_batch();
    sky::g_inJob = false;
    reuse::g_inCopy = false;
    if (sky::Active()) glDisable(GL_STENCIL_TEST);
}
// Draws what is batched and releases the GL state (other code draws next: copies, presentation, the HOME menu).
void gxr_end_batch() {
    if (reuse::g_cap && !reuse::g_inCopy) reuse::Replay();  // other code draws next: the held draws first
    gxr_flush_batch();
    if (!sky::g_inJob) sky::EndOther();
    if (g_batchValid && g_bTev) gxt_end();
    gxt_arrays_reset();
    g_batchValid = false;
    gxr_state_dirty();
}

static u32 g_drawsSinceCopy;  // draws since the last display copy (an empty copy is not shown, see gxr_copy)

// The recording ends and its draws are drawn after all, each with the registers it came with.
void reuse::Replay() {
    if (!g_cap) return;
    gxr_flush_batch();  // the last recorded batch: its vertices are dropped
    g_cap = false;
    if (!g_nRec) return;
    g_replay = true;
    static GXRegs keep;
    keep = g_gx;
    const u32 draws = g_drawsSinceCopy;
    auto changed = [] {
        if (!++g_cpVer) g_cpVer = 1;
        if (!++g_xfVer) g_xfVer = 1;
        if (!++g_xfSetVer) g_xfSetVer = 1;
        g_reuse++;
        gxr_state_dirty();
    };
    for (size_t i = 0; i < g_nRec; i++) {
        if (!i || g_recs[i].snap != g_recs[i - 1].snap) {
            g_gx = g_snaps[g_recs[i].snap];
            changed();
        }
        gxr_draw(g_recs[i].prim, g_recs[i].vat, g_recs[i].count, g_recs[i].data.data());
    }
    gxr_end_batch();
    g_gx = keep;
    changed();
    g_drawsSinceCopy = draws;
    g_nRec = 0;
    g_replay = false;
}

// Flash hunt (NICECRASH_FLASHDRAWS with NICECRASH_LUMLOG): [0] = the frame being drawn, [1] and [2] = the last two finished ones.
static std::vector<std::string> g_drawLog[3];
bool gxr_drawlog_on() {
    static const bool on = NC_ENV("NICECRASH_FLASHDRAWS") != nullptr;
    return on;
}
static int texMap0() { return g_gx.bp[0x28] & 3; }
static void DrawLogFrameDone() {
    g_drawLog[2].swap(g_drawLog[1]);
    g_drawLog[1].swap(g_drawLog[0]);
    g_drawLog[0].clear();
}
void gxr_drawlog_dump(const char* path) {
    if (FILE* f = fopen(path, "w")) {
        for (int k = 2; k >= 1; k--) {
            fprintf(f, "== frame -%d (%zu draws)\n", k, g_drawLog[k].size());
            for (auto& l : g_drawLog[k]) fprintf(f, "%s\n", l.c_str());
        }
        fclose(f);
    }
}

#include "gxvertex.inc"

static void DrawGpuBatch() {
    SecTimer st(0);
    if (g_batchN && g_batchIdx.n)
        gxt_draw_gpu(g_batch.p, g_bStride, (int)g_batchN, g_bNTex, g_batchIdx.p, (int)g_batchIdx.n, fastv::gpu::g_su,
                     fastv::gpu::g_pal, fastv::gpu::g_palN);
    fastv::gpu::Emptied();
}
// NICECRASH_GPUTL=1: transform and lighting in the vertex program when the driver can (gxt_gpu_probe).
static bool GpuTL() {
    static int on = -1;
    if (on >= 0) return on;
    on = 0;
    // On by default; NICECRASH_GPUTL=0 keeps transform and lighting on the CPU. Without uniform buffers, persistent
    // mapping or a vertex shader that compiles (gxt_gpu_probe), the CPU path is used.
    const char* e = NC_ENV("NICECRASH_GPUTL");
    if (!e || *e != '0') {
        int n = gxt_gpu_probe();
        if (n) {
            fastv::gpu::g_palMax = n;
            fastv::gpu::g_pal = (float*)calloc((size_t)n + 64, 16);
            on = 1;
        }
    }
    return on;
}
// Render thread: whether draws use the GPU vertex path (decided at the first ask; sdk/gxtev.cpp's HOME list asks
// before the first triangle).
bool gxr_gpu_tl() { return GpuTL(); }

static bool g_fullState;  // NICECRASH_FULLSTATE: every set-up in full
struct BoundMap { u32 r[4], tok[4]; bool known, ok; };  // a texture unit as SetUpState last bound it
static BoundMap g_boundMaps[8];
static void SetUpState(int curW, int curH, bool sameWindow, bool triKind, bool refPath);

// ---- The sky drawn after the ground has covered most of it ----
// A race frame's picture starts on the sky: some 30 batches with the depth test off (the dome in pieces, then the
// clouds over the whole screen: game/graf.cpp DrawSkyAndLightning). Then comes the ground, whose first batch draws all
// of the ground in view and keeps nothing of what was under it (blend SRC_ALPHA/ZERO reads no destination). So most of
// the sky's pixels are filled and then filled again (Mexico at 1080p on an Intel UHD 620: the sky is 0.77 ms a frame,
// handoff/PORT_RENDER_WASTE_2026-12-19.md finding 2). The sky's batches are held back (their registers and their
// computed vertices) and drawn later, only where nothing has covered them since. The stencil buffer keeps count:
// - A batch that reads nothing under it (no destination colour or alpha in its blend, no logic op that reads it) and
//   writes every channel the held batches wrote sets each pixel it writes to 1.
// - A batch that writes neither colour nor alpha changes nothing. Its depth writes come out as before, because the
//   held batches have the depth test off and write no depth.
// - Blended batches with the depth test on, before the first of those full writes (the far hills of the tutorial,
//   between the sky and the ground): the run is held too. When it ends, its footprint (the same triangles, with no
//   tests and no colour) gives the pixels still at 0 a value of their own, the held sky is drawn there, then the run
//   itself, so it blends over the sky as before. Every pixel the run writes lies in its footprint.
// - Anything else (any other batch, a copy, a palette load, the end of a frame's drawing, a line): the held sky is
//   drawn where the stencil is still 0, in its own order, and drawing goes on as normal.
// That is exact: a pixel at 1 gets its colour and alpha from the last full write alone, whatever was under it; the
// depth tests in between came out as they would have; and a pixel still at 0 was not written since the sky's turn.
// CPU vertex path only. NICECRASH_NOSKYLAST=1: off. NICECRASH_SKYHILLS=0: no footprints (blended batches before the
// ground end the hold). NICECRASH_SKYLOG=1: counts every 600 frames. NICECRASH_SKYCHECK=1: a second EFB gets every
// batch of a held span in the game's own order, and the two are compared pixel by pixel when the span ends.
namespace sky {
enum Phase { IDLE, HOLD, HILLS, MARK };
enum Kind { S, N, I, G };  // depth test off; writes nothing; a full write; any other
struct Held {
    u32 bp[256], tevReg[8], tevKonst[8];
    size_t v, nV, i, nI;  // its vertices (bytes into g_v) and indices (into g_i)
    int stride, nTex;
    u32 tok[8][4];  // its texture units as they were bound (BoundMap::tok), for the counts
    u8 known;
};
std::vector<Held> g_sky, g_hills;
std::vector<u8> g_v;
std::vector<unsigned> g_i;
struct { u32 bp[256], tevReg[8], tevKonst[8]; } g_cur;  // the registers of the batch being built, when it is held
Phase g_phase;
bool g_holdCur;   // the batch being built is held: into the hills run (g_toHills) or the sky
bool g_toHills;
bool g_drawing;   // DrawList: the held batches are being drawn
bool g_inJob;     // gxr_job_done: the hold goes on into the next job
bool g_stencil;   // the stencil has been cleared in this span
bool g_check;     // NICECRASH_SKYCHECK: this span is drawn into the second EFB too
bool g_passStart; // the next batch is the first after a copy with a clear: only there can a hold start (the sky)
int g_rounds;     // footprints in this span (values 2, 3, ...)
int g_skyMask;    // what the held sky writes: colour 1, alpha 2
const size_t kMaxBytes = 8u << 20, kMaxRun = 256;
struct {
    unsigned long long spans, held, drawnLate, runs, endMark, endHold, endOther, texChanged, layout, ring;
} g_n;
unsigned long long g_same, g_diff;

// Also off without framebuffer objects: the window's own framebuffer may have no stencil, and then every stencil test
// passes (the sky would be drawn over the ground).
bool Off() {
    static const bool off = NC_ENV("NICECRASH_NOSKYLAST") || NC_ENV("NICECRASH_BLENDAB");
    return off || !xfb_active();
}
bool Hills() {
    static const bool on = !NC_ENV("NICECRASH_SKYHILLS") || *NC_ENV("NICECRASH_SKYHILLS") != '0';
    return on;
}
bool CheckOn() {
    static const bool on = NC_ENV("NICECRASH_SKYCHECK") != nullptr;
    return on;
}
// The channels a batch with these registers writes, as gxt_blend masks them (alpha only in an RGBA6 EFB).
int WriteMask(const u32* bp) {
    const u32 cm = bp[0x41];
    return (int)((cm >> 3) & 1) | ((((cm >> 4) & 1) && (bp[0x43] & 7) == 1) ? 2 : 0);
}
// Its pixels do not depend on what is under them (gxt_blend: subtract reads it; without alpha in the EFB, destination
// alpha reads as 1; logic ops other than clear, copy, inverted copy and set read it).
bool ReadsNothingUnder(const u32* bp) {
    const u32 cm = bp[0x41];
    const bool hasAlpha = (bp[0x43] & 7) == 1;
    if (cm & 0x800) return false;
    if (cm & 1) {
        int s = (cm >> 8) & 7, d = (cm >> 5) & 7;
        if (!hasAlpha) {
            s = s == 6 ? 1 : s == 7 ? 0 : s;
            d = d == 6 ? 1 : d == 7 ? 0 : d;
        }
        return d == 0 && s != 2 && s != 3 && s != 6 && s != 7;  // no destination factor; source: not DST_*
    }
    if (cm & 2) {
        const int op = (cm >> 12) & 15;
        return op == 0 || op == 3 || op == 12 || op == 15;
    }
    return true;
}
Kind Classify(const u32* bp) {
    const int m = WriteMask(bp);
    if (!m) return N;
    if (!(bp[0x40] & 1)) return S;
    return ReadsNothingUnder(bp) && (m & g_skyMask) == g_skyMask ? I : G;
}

void Stencil(GLenum func, int ref, GLenum pass) {
    glEnable(GL_STENCIL_TEST);
    glStencilMask(0xFF);
    glStencilFunc(func, ref, 0xFF);
    glStencilOp(GL_KEEP, GL_KEEP, pass);
}
void ClearStencil() {
    if (g_stencil) return;
    g_stencil = true;
    xfb_rebind_efb();
    glDisable(GL_SCISSOR_TEST);
    glStencilMask(0xFF);
    glClearStencil(0);
    glClear(GL_STENCIL_BUFFER_BIT);
    g_stateDirty = g_glUnknown = true;  // the scissor
}

// NICECRASH_SKYCHECK: the batch just drawn (or held) also goes into the second EFB, with the stencil test off.
void Shadow(const u8* v, int stride, size_t nV, int nTex, const unsigned* idx, size_t nI) {
    if (!g_check || !nI) return;
    GLboolean st = glIsEnabled(GL_STENCIL_TEST);
    glDisable(GL_STENCIL_TEST);
    xfb_shadow_bind(true);
    gxt_draw_arrays(GL_TRIANGLES, v, stride, (int)nV, nTex, idx, (int)nI);
    xfb_shadow_bind(false);
    if (st) glEnable(GL_STENCIL_TEST);
}
void ShadowRing(intptr_t vAt, intptr_t iAt, int stride, int nV, int nTex, int nI) {
    if (!g_check || !nI) return;
    GLboolean st = glIsEnabled(GL_STENCIL_TEST);
    glDisable(GL_STENCIL_TEST);
    xfb_shadow_bind(true);
    gxt_redraw_stream(GL_TRIANGLES, vAt, iAt, stride, nV, nTex, nI);
    xfb_shadow_bind(false);
    if (st) glEnable(GL_STENCIL_TEST);
}

// gxr_flush_batch: the batch held instead of drawn.
void Hold(const u8* v, int stride, size_t nV, int nTex, const unsigned* idx, size_t nI) {
    if (!nI) return;
    std::vector<Held>& list = g_toHills ? g_hills : g_sky;
    list.emplace_back();
    Held& h = list.back();
    memcpy(h.bp, g_cur.bp, sizeof h.bp);
    memcpy(h.tevReg, g_cur.tevReg, sizeof h.tevReg);
    memcpy(h.tevKonst, g_cur.tevKonst, sizeof h.tevKonst);
    h.v = g_v.size(), h.nV = nV, h.i = g_i.size(), h.nI = nI, h.stride = stride, h.nTex = nTex;
    g_v.insert(g_v.end(), v, v + nV * stride);
    g_i.insert(g_i.end(), idx, idx + nI);
    h.known = 0;
    for (int m = 0; m < 8; m++)
        if (g_boundMaps[m].known) {
            h.known |= (u8)(1 << m);
            memcpy(h.tok[m], g_boundMaps[m].tok, sizeof h.tok[m]);
        }
    g_n.held++;
    Shadow(v, stride, nV, nTex, idx, nI);
}
// The same for a batch that repeats the last one (rep): its vertices and indices are in the streaming ring.
void HoldRing(intptr_t vAt, intptr_t iAt, int stride, size_t nV, int nTex, size_t nI) {
    g_n.ring++;
    std::vector<u8> v(gxt_ring_vertices() + vAt, gxt_ring_vertices() + vAt + nV * stride);
    std::vector<unsigned> idx((const unsigned*)(gxt_ring_indices() + iAt), (const unsigned*)(gxt_ring_indices() + iAt) + nI);
    Hold(v.data(), stride, nV, nTex, idx.data(), nI);
}

// The held batches, each with its own registers and GL state, under the stencil test as it is set (or off).
void DrawList(std::vector<Held>& list) {
    if (list.empty()) return;
    g_drawing = true;
    static u32 bp[256], tevReg[8], tevKonst[8];
    memcpy(bp, g_gx.bp, sizeof bp);
    memcpy(tevReg, g_gx.tevReg, sizeof tevReg);
    memcpy(tevKonst, g_gx.tevKonst, sizeof tevKonst);
    int ww, wh;
    sdk_vi_window_size(&ww, &wh);
    g_glUnknown = true;  // every texture unit looked up again
    for (const Held& h : list) {
        memcpy(g_gx.bp, h.bp, sizeof bp);
        memcpy(g_gx.tevReg, h.tevReg, sizeof tevReg);
        memcpy(g_gx.tevKonst, h.tevKonst, sizeof tevKonst);
        g_stateDirty = true;
        SetUpState(ww, wh, true, true, false);
        if (g_bNTex != h.nTex || BvStride(g_bNTex) != h.stride) g_n.layout++;  // never expected
        for (int m = 0; m < 8; m++)
            if (((h.known >> m) & 1) && g_boundMaps[m].known && memcmp(h.tok[m], g_boundMaps[m].tok, sizeof h.tok[m])) {
                g_n.texChanged++;  // the texture was decoded again since it was held: the game wrote it meanwhile
                break;
            }
        g_heldMark = true;
        const bool skip = gputime::BatchMark();
        g_heldMark = false;
        if (!skip) gxt_draw_arrays(GL_TRIANGLES, g_v.data() + h.v, h.stride, (int)h.nV, h.nTex, g_i.data() + h.i, (int)h.nI);
        g_n.drawnLate++;
    }
    memcpy(g_gx.bp, bp, sizeof bp);
    memcpy(g_gx.tevReg, tevReg, sizeof tevReg);
    memcpy(g_gx.tevKonst, tevKonst, sizeof tevKonst);
    g_stateDirty = g_glUnknown = true;
    rep::g_prev.ok = false;  // the streaming ring has moved on
    g_drawing = false;
}

// The held sky where the stencil is still 0 (or everywhere, when no stencil was used): the hold is over.
void FinishSky() {
    if (g_stencil) Stencil(GL_EQUAL, 0, GL_KEEP);
    else glDisable(GL_STENCIL_TEST);
    DrawList(g_sky);
    glDisable(GL_STENCIL_TEST);
    g_sky.clear();
}
// The end of a run of held blended batches (the far hills). ending: the hold ends here too (no footprint: the sky
// is drawn whole first).
void FlushHills(bool ending) {
    if (ending) {
        FinishSky();
    } else {
        ClearStencil();
        const int value = 2 + g_rounds++;
        // The footprint: plain fixed-function state, no colour, no depth, every triangle (no culling, no scissor);
        // pixels at 0 become `value` (INVERT through the write mask), others keep theirs.
        xfb_rebind_efb();
        if (g_bTev) gxt_end();
        g_bTev = false;
        glDisable(GL_TEXTURE_2D);
        glDisable(GL_BLEND);
        glDisable(GL_COLOR_LOGIC_OP);
        glDisable(GL_ALPHA_TEST);
        glDisable(GL_DEPTH_TEST);
        glDepthMask(0);
        glColorMask(0, 0, 0, 0);
        glDisable(GL_CULL_FACE);
        glDisable(GL_SCISSOR_TEST);
        glEnable(GL_STENCIL_TEST);
        glStencilMask((GLuint)value);
        glStencilFunc(GL_EQUAL, 0, 0xFF);
        glStencilOp(GL_KEEP, GL_KEEP, GL_INVERT);
        for (const Held& h : g_hills) gxt_draw_arrays(GL_TRIANGLES, g_v.data() + h.v, h.stride, (int)h.nV, 0, g_i.data() + h.i, (int)h.nI);
        glStencilMask(0xFF);
        g_stateDirty = g_glUnknown = true;
        Stencil(GL_EQUAL, value, GL_KEEP);
        DrawList(g_sky);  // the sky under the run
        glDisable(GL_STENCIL_TEST);
    }
    DrawList(g_hills);
    g_hills.clear();
    g_n.runs++;
}

void Summary() {
    static int at;
    if (g_frameNo / 600 == at) return;
    at = g_frameNo / 600;
    if (NC_ENV("NICECRASH_SKYLOG"))
        fprintf(stderr, "[skylast] frame %d: %llu spans (ended by a batch after the ground %llu, before it %llu, other %llu), "
                        "%llu batches held, %llu drawn late, %llu hill runs, %llu held from the ring; texture redone %llu, "
                        "layout %llu\n",
                g_frameNo, g_n.spans, g_n.endMark, g_n.endHold, g_n.endOther, g_n.held, g_n.drawnLate, g_n.runs, g_n.ring,
                g_n.texChanged, g_n.layout);
    if (CheckOn())
        fprintf(stderr, "[skycheck] frame %d: %llu held spans came out the same as drawn in order, %llu different\n", g_frameNo,
                g_same, g_diff);
}

// The hold ends: what is held is drawn (the caller has flushed the batch being built).
enum Why { kMark, kHold, kOther };
void End(Why why) {
    if (g_phase == IDLE) return;
    g_holdCur = false;
    const size_t held = g_sky.size() + g_hills.size();
    if (!g_hills.empty()) FlushHills(true);
    else FinishSky();
    (why == kMark ? g_n.endMark : why == kHold ? g_n.endHold : g_n.endOther)++;
    if (g_check) {
        int x = 0, y = 0;
        // NICECRASH_SKYCHECK=2: the first 3 differing spans' two pictures too (skycheck_<frame>_late/_inorder.bmp).
        static const bool dump = NC_ENV("NICECRASH_SKYCHECK")[0] == '2';
        char stem[64];
        snprintf(stem, sizeof stem, "skycheck_%d", g_frameNo);
        ShadowDiff d{};
        const long bad = xfb_shadow_compare(&x, &y, &d, dump && g_diff < 3 ? stem : nullptr);
        (bad ? g_diff : g_same)++;
        if (bad && g_diff <= 30)
            fprintf(stderr, "[skycheck] frame %d: a held span differs from the batches drawn in order in %ld pixels (first at %d,%d; "
                            "box %d,%d-%d,%d; largest channel difference %d; there late %02x%02x%02x%02x, in order %02x%02x%02x%02x, "
                            "stencil %d; %zu held, %d footprints)\n",
                    g_frameNo, bad, x, y, d.x0, d.y0, d.x1, d.y1, d.maxDiff, d.late[0], d.late[1], d.late[2], d.late[3],
                    d.inOrder[0], d.inOrder[1], d.inOrder[2], d.inOrder[3], d.stencil, held, g_rounds);
        g_check = false;
    }
    Summary();
    g_v.clear();
    g_i.clear();
    g_phase = IDLE;
    g_rounds = g_skyMask = 0;
    g_stencil = false;
    gxr_state_dirty();
}

void HoldThis(bool hills) {
    g_holdCur = true;
    g_toHills = hills;
    memcpy(g_cur.bp, g_gx.bp, sizeof g_cur.bp);
    memcpy(g_cur.tevReg, g_gx.tevReg, sizeof g_cur.tevReg);
    memcpy(g_cur.tevKonst, g_gx.tevKonst, sizeof g_cur.tevKonst);
    if (!hills) g_skyMask |= WriteMask(g_gx.bp);
    glDisable(GL_STENCIL_TEST);
}

// SetUpState, after the last batch was flushed: the batch about to start, by its registers.
void Begin(bool sameWindow, bool triKind) {
    g_holdCur = false;
    if (Off() || !triKind || !sameWindow || GpuTL() || reuse::g_cap || reuse::g_replay || g_v.size() > kMaxBytes) {
        End(kOther);
        g_passStart = false;
        return;
    }
    const Kind k = Classify(g_gx.bp);
    for (;;) {
        switch (g_phase) {
        case IDLE:
            if (k != S || !g_passStart) {
                g_passStart = false;
                return;
            }
            g_passStart = false;
            g_phase = HOLD;
            g_n.spans++;
            g_check = CheckOn() && xfb_shadow_start();
            HoldThis(false);
            return;
        case HOLD:
            if (k == S && !g_rounds) {
                HoldThis(false);
            } else if (k == N) {
                glDisable(GL_STENCIL_TEST);
            } else if (k == I) {
                ClearStencil();
                g_phase = MARK;
                Stencil(GL_ALWAYS, 1, GL_REPLACE);
            } else if (k == G && Hills() && g_rounds < 2) {
                g_phase = HILLS;
                HoldThis(true);
            } else {
                End(kHold);  // a blended batch, or the sky again after the hills
                continue;
            }
            return;
        case HILLS:
            if (k == G && g_hills.size() < kMaxRun) {
                HoldThis(true);
                return;
            }
            FlushHills(false);
            g_phase = HOLD;
            continue;
        case MARK:
            if (k == I) Stencil(GL_ALWAYS, 1, GL_REPLACE);
            else if (k == N) Stencil(GL_ALWAYS, 1, GL_KEEP);
            else {
                End(kMark);
                continue;
            }
            return;
        }
    }
}
bool Active() { return g_phase != IDLE; }
void EndOther() { End(kOther); }
}  // namespace sky

// The GL state of a new batch, from the GX registers: texture maps bound, blend, depth, alpha test, TEV program
// (gxr_draw, when a register it depends on changed; sky::DrawList, for a batch held back).
static void SetUpState(int curW, int curH, bool sameWindow, bool triKind, bool refPath) {
    if (!sameWindow) g_stateDirty = true;
    if (!(g_stateDirty || !g_batchValid)) return;
    gxr_flush_batch();  // the last batch: drawn, or held (sky)
    if (!sky::g_drawing) sky::Begin(sameWindow, triKind);
    for (;;) {
        if (!sameWindow) g_stateDirty = true;
        if (!(g_stateDirty || !g_batchValid)) return;
        {
            const bool fullState = g_fullState;
            BoundMap* bound = g_boundMaps;
            const u32 order = g_gx.bp[0x28];
            const int texMap = order & 7;
            const int nStages = ((g_gx.bp[0x00] >> 10) & 15) + 1, nTexGens = g_gx.bp[0x00] & 15;
            g_nApply++;
            gxr_flush_batch();
            SecTimer stState(3);
            bool texOk[8] = {};
            bool tried[8] = {};
            // Texture maps whose registers are as they were when they were bound stay bound (unit m = map m).
            static unsigned promptsGen;  // a button prompt changed (sdk/prompts.cpp): its picture is looked up again
            const bool promptsNew = prompts_generation() != promptsGen;
            promptsGen = prompts_generation();
            if (g_glUnknown || fullState || !g_swapped.empty() || promptsNew) memset(bound, 0, sizeof g_boundMaps);
            if (!g_swapped.empty()) {
                glDeleteTextures((GLsizei)g_swapped.size(), g_swapped.data());
                g_swapped.clear();
            }
            auto bind = [&](int m) {
                int k = (m < 4 ? 0x80 : 0xA0) + (m & 3);
                u32 r[4] = {g_gx.bp[k], g_gx.bp[k + 8], g_gx.bp[k + 0x14], g_gx.bp[k + 0x18]};
                BoundMap& b = bound[m];
                if (!b.known || memcmp(b.r, r, sizeof r)) {
                    SecTimer stBind(1);
                    gxt_active_texture(m);
                    memcpy(b.r, r, sizeof r);
                    b.ok = BindTexMap(m);
                    memcpy(b.tok, g_bindTok, sizeof b.tok);
                    b.known = b.ok;
                }
                texOk[m] = b.ok;
            };
            for (int st = 0; st < nStages; st++) {
                u32 o = g_gx.bp[0x28 + st / 2] >> ((st & 1) * 12);
                int m = o & 7;
                if (!((o >> 6) & 1) || tried[m]) continue;
                tried[m] = true;
                bind(m);
            }
            for (int i = 0, nInd = (g_gx.bp[0x00] >> 16) & 7; i < nInd && i < 4; i++) {  // indirect stages' maps
                int m = (g_gx.bp[0x27] >> (6 * i)) & 7;
                if (tried[m]) continue;
                tried[m] = true;
                bind(m);
            }
            gxt_active_texture(0);
            bool full = g_glUnknown || fullState;
            const bool wasTev = g_bTev;
            if (full) ApplyState();
            else full = ApplyChanged();  // a window resize (minimise, full screen) sets everything up
            gxt_want_gpu(!refPath && triKind && GpuTL());
            g_bTev = gxt_begin(texOk);
            g_bGpu = g_bTev && gxt_bound_gpu();
            // The fixed-function texture and alpha test: off with a TEV program, and still off if the last batch had one.
            if (!g_bTev && !full) ApplyAlpha();
            const bool fixedOff = g_bTev && wasTev && !full;
            if (!g_bTev) gxt_end();
            if (g_bTev && !fixedOff) glDisable(GL_ALPHA_TEST);
            g_bTexOn = !g_bTev && ((order >> 6) & 1) && BindTexMap(texMap);
            if (!g_bTev) memset(bound, 0, sizeof g_boundMaps);  // unit 0 now holds texMap
            if (fixedOff) {
            } else if (g_bTev) {
                glDisable(GL_TEXTURE_2D);
            } else if (g_bTexOn) {
                glEnable(GL_TEXTURE_2D);
                glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
            } else {
                glDisable(GL_TEXTURE_2D);
            }
            g_bNTex = g_bTev ? (nTexGens < 8 ? nTexGens : 8) : g_bTexOn ? 1 : 0;
            g_stateDirty = g_glUnknown = false;
            g_batchValid = true;
            gputime::NoteLabel();
            reuse::State(curW, curH);
            if (reuse::g_cap) {
                if (!g_bTev || !triKind) reuse::g_bad = true;
                for (int m = 0; m < 8; m++)
                    if (tried[m]) {
                        if (!texOk[m]) reuse::g_bad = true;
                        reuse::Sig(bound[m].tok, sizeof bound[m].tok);
                    }
            }
            ReadDrawRegs(g_drawRegs);
            if (g_stateCheck) {
                if (g_checkNow) {
                    g_checkNow = false;
                    int cw, ch;
                    sdk_vi_window_size(&cw, &ch);
                    if (cw == g_stateBeforeW && ch == g_stateBeforeH) CheckGLState();  // else resized between the passes
                } else if (!full) {
                    g_stateBefore = ReadGLState();
                    g_stateBeforeW = curW, g_stateBeforeH = curH;  // the size this draw started with
                    g_stateDirty = g_glUnknown = g_checkNow = true;
                    continue;
                }
            }
            return;
        }
    }
}

void gxr_draw(int prim, int vat, int count, const u8* data) {
    if (!count) return;
    if (!reuse::g_replay) reuse::g_nDraws++;
    if (reuse::g_cap) reuse::Record(prim, vat, count, data);
    // NICECRASH_SKIPINVIS (debugging the green flashes): 1 = skip draws with colour writes off (PE_CMODE0 bit 3:
    // shadow volumes, depth-only geometry), 2 = skip additive/subtractive blends, 3 = both.
    static const int skipInvis = NC_ENV("NICECRASH_SKIPINVIS") ? atoi(NC_ENV("NICECRASH_SKIPINVIS")) : 0;
    if (skipInvis) {
        u32 cm = g_gx.bp[0x41];
        bool invis = !((cm >> 3) & 1);
        bool addsub = (cm & 0x800) || ((cm & 1) && ((cm >> 8) & 7) == 1 && ((cm >> 5) & 7) == 1);
        if (((skipInvis & 1) && invis) || ((skipInvis & 2) && addsub)) return;
    }
    // NICECRASH_SKIPTEX=<hex image address>[,...]: skip draws whose stage-0 texture is one of these (debugging).
    static std::vector<u32> skipTex = [] {
        std::vector<u32> v;
        if (const char* s = NC_ENV("NICECRASH_SKIPTEX"))
            for (char* e; *s; s = *e ? e + 1 : e) v.push_back((u32)strtoul(s, &e, 16));
        return v;
    }();
    // NICECRASH_DRAWMAX=<n>: draw only the first n draws of each frame (bisecting a bad draw).
    static const int drawMax = NC_ENV("NICECRASH_DRAWMAX") ? atoi(NC_ENV("NICECRASH_DRAWMAX")) : -1;
    if (drawMax >= 0 && (int)g_drawsSinceCopy >= drawMax) {
        g_drawsSinceCopy++;
        return;
    }
    if (!skipTex.empty()) {
        u32 a = (g_gx.bp[0x94 + (g_gx.bp[0x28] & 3)] & 0xFFFFFF) << 5;
        for (u32 s : skipTex)
            if (a == s) return;
    }
    g_drawsSinceCopy++;
    u32 lo = g_gx.cp[0x50], hi = g_gx.cp[0x60];
    const bool triKind = ((prim >> 3) & 7) <= 4;
    // The reference path (the plain per-vertex code below) runs for the debugging logs, which print its vertices, and to
    // check the fast one (sdk/gxvertex.inc) against it: NICECRASH_VTXCHECK=1.
    static const bool check = NC_ENV("NICECRASH_VTXCHECK") != nullptr;
    static const bool refPath = check || NC_ENV("NICECRASH_DRAWLOG") || NC_ENV("NICECRASH_FLASHDRAWS") ||
                                NC_ENV("NICECRASH_BIGLOG") || NC_ENV("NICECRASH_NOLIGHT") || NC_ENV("NICECRASH_REFVTX");
    VtxFmt f{};
    static std::vector<Vtx> vs;
    bool arraysLE = false;
    if (refPath) {
    f = Fmt(vat);
    float posScale = f.posFmt == 4 ? 1.0f : 1.0f / (float)(1 << f.posFrac);
    float nrmScale = f.nrmFmt == 1 ? 1.0f / 64 : f.nrmFmt == 3 ? 1.0f / 16384 : 1.0f;
    float texScale[8];
    for (int i = 0; i < 8; i++) texScale[i] = f.texFmt[i] == 4 ? 1.0f : 1.0f / (float)(1 << f.texFrac[i]);
    u32 mia = g_gx.cp[0x30], mib = g_gx.cp[0x40];
    int defTex[8] = {(int)((mia >> 6) & 63), (int)((mia >> 12) & 63), (int)((mia >> 18) & 63), (int)((mia >> 24) & 63),
                     (int)(mib & 63), (int)((mib >> 6) & 63), (int)((mib >> 12) & 63), (int)((mib >> 18) & 63)};

    // Decode all vertices.
    if ((int)vs.size() < count) vs.resize(count);
    const u8* p = data;
    arraysLE = ArraysHostOrder(lo, f, count, data, vat);
    bool le = false;  // set by attrPtr: the attribute came from a host-order array
    // NICECRASH_NORINGLE=1: judge ring arrays by the positions too (the old behaviour: green flashes at trees).
    static const bool ringLE = !NC_ENV("NICECRASH_NORINGLE") && !NC_ENV("NICECRASH_ARRAYBE") && !NC_ENV("NICECRASH_ARRAYLE");
    // Per array (TC's GXSetArray census, handoff/dossier/port_arrays/GXSETARRAY_CENSUS.md: 71 game calls): every
    // CPU-built array is in the ring except two position arrays (gmat's ocean corners, rest poses converted at load),
    // so: ring = host order; positions outside it = the plausibility guess; any other array = the model's big-endian
    // data. (Applying the positions' answer to all arrays read a skinned mesh's model colours/uvs as host order.)
    bool arrLE[12];
    for (int i = 0; i < 12; i++) {
        bool ring = InDynRing(Phys(g_gx.cp[0xA0 + i]));
        arrLE[i] = ringLE ? (ring || (i == 0 && arraysLE)) : arraysLE;
    }
    auto attrPtr = [&](int type, int arr, int directSize) -> const u8* {
        le = type >= 2 && arrLE[arr];
        if (type == 1) {
            const u8* r = p;
            p += directSize;
            return r;
        }
        u32 idx = type == 2 ? *p : be16(p);
        p += type == 2 ? 1 : 2;
        if ((type == 2 && idx == 0xFF) || (type == 3 && idx == 0xFFFF)) return nullptr;
        const u8* a = Phys(g_gx.cp[0xA0 + arr]) + idx * (g_gx.cp[0xB0 + arr] & 0xFF);
        if (!HostOk(a, directSize > 0 ? (size_t)directSize : 4)) {
            static int told;
            if (told++ < 10) fprintf(stderr, "[gx] vertex array %d index %u at %p is outside Wii memory: skipped\n", arr, idx, a);
            return nullptr;
        }
        return a;
    };
    for (int n = 0; n < count; n++) {
        Vtx& v = vs[n];
        v.pos[0] = v.pos[1] = v.pos[2] = 0.0f;
        memset(v.tex, 0, sizeof v.tex);
        v.pnmtx = mia & 63;
        for (int i = 0; i < 8; i++) v.texmtx[i] = defTex[i];
        if (lo & 1) v.pnmtx = *p++ & 63;
        for (int i = 0; i < 8; i++)
            if ((lo >> (1 + i)) & 1) v.texmtx[i] = *p++ & 63;
        int t = (lo >> 9) & 3;
        if (t) {
            const u8* a = attrPtr(t, 0, f.posCnt * kCompSize[f.posFmt]);
            if (a)
                for (int c = 0; c < f.posCnt; c++) v.pos[c] = ReadComp(a + c * kCompSize[f.posFmt], f.posFmt, posScale, le);
        }
        t = (lo >> 11) & 3;
        v.nrm[0] = v.nrm[1] = 0.0f;
        v.nrm[2] = 1.0f;
        if (t) {
            int csz = kCompSize[f.nrmFmt];
            const u8* a;
            if (t >= 2 && f.nrmIdx3 && f.nrmCnt == 9) {
                a = attrPtr(t, 1, 3 * csz);
                p += (t == 2 ? 1 : 2) * 2;  // the binormal's and tangent's indices
            } else {
                a = attrPtr(t, 1, f.nrmCnt * csz);
            }
            if (a)
                for (int c = 0; c < 3; c++) v.nrm[c] = ReadComp(a + c * csz, f.nrmFmt, nrmScale, le);
        }
        for (int c = 0; c < 2; c++) {
            t = (lo >> (13 + c * 2)) & 3;
            v.col[c][0] = v.col[c][1] = v.col[c][2] = v.col[c][3] = 255;
            if (t) {
                const u8* a = attrPtr(t, 2 + c, kColSize[f.colFmt[c]]);
                if (a) ReadColor(a, f.colFmt[c], v.col[c], le);
            }
        }
        for (int i = 0; i < 8; i++) {
            t = (hi >> (i * 2)) & 3;
            if (!t) continue;
            int cnt = f.texCnt[i] ? 2 : 1;
            const u8* a = attrPtr(t, 4 + i, cnt * kCompSize[f.texFmt[i]]);
            if (a)
                for (int c = 0; c < cnt; c++) v.tex[i][c] = ReadComp(a + c * kCompSize[f.texFmt[i]], f.texFmt[i], texScale[i], le);
        }
    }
    }

    // NICECRASH_FLASHDRAWS (with NICECRASH_LUMLOG): one line per draw of the last two finished frames (sdk/vi.cpp dumps them when a
    // frame jumps in flat green): primitive, count, matrix slot, texture, the transformed vertices' EFB extent.
    if (gxr_drawlog_on()) {
        float x0 = 1e30f, x1 = -1e30f, y0 = 1e30f, y1 = -1e30f, wmin = 1e30f;
        for (int k = 0; k < count; k++) {
            float o[4];
            Transform(vs[k].pos, vs[k].pnmtx, o);
            x0 = fminf(x0, o[0]); x1 = fmaxf(x1, o[0]); y0 = fminf(y0, o[1]); y1 = fmaxf(y1, o[1]); wmin = fminf(wmin, o[3]);
        }
        if ((x1 - x0 > 2000 || y1 - y0 > 1500) && wmin > 0.05f) {  // in front of the eye yet far off screen
            char line[512];
            int m = vs[0].pnmtx * 4;
            int len = snprintf(line, sizeof line, "d%u prim %02x vat %d n %d mtx %d [t %.1f %.1f %.1f] img3 %06x vcd %08x/%08x arr0 %08x st %u efb x %.0f..%.0f y %.0f..%.0f wmin %.3f:",
                               g_drawsSinceCopy, prim, vat, count, vs[0].pnmtx, xff(m + 3), xff(m + 7), xff(m + 11),
                               g_gx.bp[0x94 + texMap0()] & 0xFFFFFF, lo, hi, g_gx.cp[0xA0], g_gx.cp[0xB0] & 0xFF, x0, x1, y0, y1, wmin);
            for (int k = 0; k < count && k < 4 && len < (int)sizeof line - 60; k++)
                len += snprintf(line + len, sizeof line - len, " v%d m%d (%.2f %.2f %.2f)", k, vs[k].pnmtx, vs[k].pos[0], vs[k].pos[1], vs[k].pos[2]);
            g_drawLog[0].push_back(line);
        }
    }

    // Lighting channel 0 colour: vertex or material register (XF 0x100E/0x1010 bit 0 = source).
    u32 c0 = g_gx.xf[0x100E], a0 = g_gx.xf[0x1010], mat = g_gx.xf[0x100C];
    bool colVtx = c0 & 1, alpVtx = a0 & 1;
    int numChans = g_gx.xf[0x1009] & 3;

    // TEV: generated shader (sdk/gxtev.cpp) with every texture map the stages use bound on its own unit;
    // fallback = stage 0 approximation (texture x rasterised colour). The GL state is set up again only when a
    // BP register changed since the last draw (gxr_state_dirty); until then draws are batched.
    u32 order = g_gx.bp[0x28];
    int texMap = order & 7, texCoord = (order >> 3) & 7;
    int nStages = ((g_gx.bp[0x00] >> 10) & 15) + 1, nTexGens = g_gx.bp[0x00] & 15;
    g_nDraw++;
    static const bool fullState = NC_ENV("NICECRASH_FULLSTATE") != nullptr;
    int curW, curH;
    sdk_vi_window_size(&curW, &curH);
    const bool sameWindow = curW == g_appliedW && curH == g_appliedH;  // a resize needs the viewport and EFB set up
    if (g_stateDirty && g_batchValid && !g_glUnknown && !fullState && sameWindow && SameDrawRegs()) {
        g_stateDirty = false;
        if (g_stateCheck) {  // checked: set up in full, which must change nothing
            gxr_flush_batch();
            g_stateBefore = ReadGLState();
            g_stateBeforeW = curW, g_stateBeforeH = curH;  // the size this draw started with
            g_stateDirty = g_glUnknown = true;
            g_checkNow = true;
        }
    }
    if (g_breakLog && g_stateDirty) g_breakOther[g_glUnknown ? 0 : !g_batchValid ? 1 : !sameWindow ? 2 : 3]++;
    // Lines and points take the CPU path (their own arrays): a GPU batch's program is set up again for them.
    if (g_bGpu && !triKind) g_stateDirty = g_glUnknown = true;
    g_fullState = fullState;
    SetUpState(curW, curH, sameWindow, triKind, refPath);
    bool tev = g_bTev, texOn = g_bTexOn;

    if (LogThisFrame()) {
        float o[4];
        Transform(vs[0].pos, vs[0].pnmtx, o);
        fprintf(stderr, "[draw] prim %02x vat %d n %d pnmtx %d pos (%.2f %.2f %.2f) -> efb (%.1f %.1f z %.0f w %.3f) "
                        "col %02x%02x%02x%02x chans %d matsrc %d tex %d map %d (img0 %06x img3 %06x) blend %06x z %06x proj %u\n",
                prim, vat, count, vs[0].pnmtx, vs[0].pos[0], vs[0].pos[1], vs[0].pos[2], o[0], o[1], o[2], o[3],
                vs[0].col[0][0], vs[0].col[0][1], vs[0].col[0][2], vs[0].col[0][3], numChans, colVtx, texOn, texMap,
                g_gx.bp[0x88 + texMap] & 0xFFFFFF, g_gx.bp[0x94 + texMap] & 0xFFFFFF, g_gx.bp[0x41] & 0xFFFFFF,
                g_gx.bp[0x40] & 0xFFFFFF, g_gx.xf[0x1026]);
        fprintf(stderr, "    proj %.4f %.4f %.4f %.4f %.4f %.4f viewport %.1f %.1f %.1f %.1f mtx row0 %.4f %.4f %.4f %.2f row1 %.4f %.4f %.4f %.2f row2 %.4f %.4f %.4f %.2f\n",
                xff(0x1020), xff(0x1021), xff(0x1022), xff(0x1023), xff(0x1024), xff(0x1025), xff(0x101A),
                xff(0x101B), xff(0x101D), xff(0x101E), xff(vs[0].pnmtx * 4), xff(vs[0].pnmtx * 4 + 1),
                xff(vs[0].pnmtx * 4 + 2), xff(vs[0].pnmtx * 4 + 3), xff(vs[0].pnmtx * 4 + 4), xff(vs[0].pnmtx * 4 + 5),
                xff(vs[0].pnmtx * 4 + 6), xff(vs[0].pnmtx * 4 + 7), xff(vs[0].pnmtx * 4 + 8), xff(vs[0].pnmtx * 4 + 9),
                xff(vs[0].pnmtx * 4 + 10), xff(vs[0].pnmtx * 4 + 11));
        {
            int pt = (lo >> 9) & 3;
            fprintf(stderr, "    vcd %08x/%08x vat %08x/%08x/%08x posfmt %d cnt %d frac %d postype %d base %08x stride %u data",
                    lo, hi, g_gx.cp[0x70 + vat], g_gx.cp[0x80 + vat], g_gx.cp[0x90 + vat], f.posFmt, f.posCnt, f.posFrac,
                    pt, g_gx.cp[0xA0], g_gx.cp[0xB0] & 0xFF);
            for (int k = 0; k < 16; k++) fprintf(stderr, " %02x", data[k]);
            if (pt >= 2) {
                u32 idx = pt == 2 ? data[(lo & 1) + 0] : be16(data);
                const u8* a = Phys(g_gx.cp[0xA0]) + idx * (g_gx.cp[0xB0] & 0xFF);
                fprintf(stderr, " | arr[%u]", idx);
                for (int k = 0; k < 16; k++) fprintf(stderr, " %02x", a[k]);
            }
            fprintf(stderr, "\n");
        }
        fprintf(stderr, "    tev stages %d:", nStages);
        for (int st = 0; st < nStages; st++) fprintf(stderr, " [c %06x a %06x]", g_gx.bp[0xC0 + st * 2] & 0xFFFFFF, g_gx.bp[0xC1 + st * 2] & 0xFFFFFF);
        fprintf(stderr, " swap");
        for (int i = 0; i < 8; i++) fprintf(stderr, " %06x", g_gx.bp[0xF6 + i] & 0xFFFFFF);
        fprintf(stderr, " reg");
        for (int i = 0; i < 8; i++) fprintf(stderr, " %06x", g_gx.tevReg[i]);
        fprintf(stderr, " konst");
        for (int i = 0; i < 8; i++) fprintf(stderr, " %06x", g_gx.tevKonst[i]);
        fprintf(stderr, " order %06x pe_ctrl %06x\n", g_gx.bp[0x28] & 0xFFFFFF, g_gx.bp[0x43] & 0xFFFFFF);
        for (int g = 0; g < nTexGens && g < 8; g++) {
            int m = vs[0].texmtx[g] * 4;
            float st[2];
            TexCoord(vs[0], g, st);
            fprintf(stderr, "    texgen %d info %08x post %08x mtx %d [%.4f %.4f %.4f %.4f / %.4f %.4f %.4f %.4f / %.4f %.4f %.4f %.4f] -> (%.4f %.4f)\n",
                    g, g_gx.xf[0x1040 + g], g_gx.xf[0x1050 + g], vs[0].texmtx[g], xff(m), xff(m + 1), xff(m + 2), xff(m + 3),
                    xff(m + 4), xff(m + 5), xff(m + 6), xff(m + 7), xff(m + 8), xff(m + 9), xff(m + 10), xff(m + 11), st[0], st[1]);
        }
        for (int k = 0; k < count && k < 6; k++)
            fprintf(stderr, "    v%d pos (%.2f %.2f %.2f) tex (%.4f %.4f) col %02x%02x%02x%02x\n", k, vs[k].pos[0], vs[k].pos[1],
                    vs[k].pos[2], vs[k].tex[0][0], vs[k].tex[0][1], vs[k].col[0][0], vs[k].col[0][1], vs[k].col[0][2], vs[k].col[0][3]);
        if (texOn) {
            float st[2];
            TexCoord(vs[0], texCoord, st);
            int m = vs[0].texmtx[texCoord] * 4;
            fprintf(stderr, "    tex raw (%.4f %.4f) gen %d info %08x mtx %d [%.4f %.4f %.4f %.4f / %.4f %.4f %.4f %.4f] -> st (%.4f %.4f) vcd %08x/%08x vat %08x\n",
                    vs[0].tex[0][0], vs[0].tex[0][1], texCoord, g_gx.xf[0x1040 + texCoord], vs[0].texmtx[texCoord],
                    xff(m), xff(m + 1), xff(m + 2), xff(m + 3), xff(m + 4), xff(m + 5), xff(m + 6), xff(m + 7), st[0], st[1],
                    g_gx.cp[0x50], g_gx.cp[0x60], g_gx.cp[0x70 + vat]);
        }
    }
    // Vertices for the batch: transformed, coloured and texture-mapped on the CPU (as the GX transform unit does).
    // Triangle kinds write straight into the batch (each vertex once; the triangles are indices); lines and points
    // use their own array and are drawn at once.
    int kind = (prim >> 3) & 7;
    bool tri = kind <= 4;
    static std::vector<u8> lineV;
    SecTimer stVtx(2);
    // Repeated batches (rep, above): this draw against the previous batch's draw at the same place.
    const bool repOk = !rep::g_off && tri && !g_bGpu && !refPath;
    const u32 repKey = (u32)(prim & 0xF8) | (u32)vat | (u32)tev << 8 | (u32)texOn << 9 | (u32)texCoord << 10 |
                       (u32)g_bNTex << 13 | (u32)BvStride(g_bNTex) << 17;
    const size_t repBytes = repOk ? (size_t)count * rep::VertexBytes(vat) : 0;
    if (repOk && rep::g_matched < 0 && g_batchN == 0 && rep::g_cur.d.empty() && rep::g_prev.ok &&
        rep::g_prev.cp == g_cpVer && rep::g_prev.xf == g_xfVer && rep::g_prev.xfs == g_xfSetVer)
        rep::g_matched = 0;  // a new batch, with the previous one still drawable again
    if (rep::g_matched >= 0) {
        const int k = rep::g_matched;
        const rep::Draw* d = k < (int)rep::g_prev.d.size() ? &rep::g_prev.d[k] : nullptr;
        if (repOk && d && d->key == repKey && d->count == count && d->bytes == repBytes && g_cpVer == rep::g_prev.cp &&
            g_xfVer == rep::g_prev.xf && g_xfSetVer == rep::g_prev.xfs &&
            !memcmp(rep::g_prev.data.data() + d->off, data, repBytes)) {
            rep::g_matched++;
            g_nVtx += count;
            if (!rep::g_check) return;  // the previous batch's vertices stand for this draw's
        } else if (rep::g_check) {
            if (k > 0) {  // what TakePrefix would keep, against what was computed for those draws now
                const rep::Draw& last = rep::g_prev.d[k - 1];
                static unsigned long long same, diff;
                bool eq = g_batchN == last.vEnd && g_batchIdx.n == last.iEnd &&
                          !memcmp(g_batch.p, gxt_ring_vertices() + rep::g_prev.vAt, last.vEnd * rep::g_prev.stride) &&
                          !memcmp(g_batchIdx.p, gxt_ring_indices() + rep::g_prev.iAt, last.iEnd * 4);
                (eq ? same : diff)++;
                if (!eq && diff <= 10) fprintf(stderr, "[repeat] frame %d: a partly repeated batch came out different\n", g_frameNo);
                static int at;
                if (g_frameNo / 600 != at) {
                    at = g_frameNo / 600;
                    fprintf(stderr, "[repeat] frame %d: %llu partly repeated batches the same, %llu different\n", g_frameNo, same, diff);
                }
            }
            rep::g_matched = -1;  // the batch was computed all along
        } else {
            rep::TakePrefix(k);  // no longer the same: carry on from the matched part
        }
    }
    if (g_bGpu) fastv::GpuPrepare(vat, count, data, tev, texOn, texCoord, g_bNTex);  // may end the batch
    g_bStride = g_bGpu ? fastv::GvStride(g_bNTex) : BvStride(g_bNTex);
    const int stride = g_bStride;
    size_t base = g_batchN;
    u8* bvBytes;
    if (tri) {
        fastv::vpool::On();  // before the batch's pointer is taken: starting reserves the batch's room
        bvBytes = g_batch.Add((size_t)count * stride);
    } else {
        if (lineV.size() < (size_t)count * stride) lineV.resize((size_t)count * stride);
        bvBytes = lineV.data();
    }
    static std::vector<unsigned> remapBuf;  // each vertex's place in the batch
    if ((int)remapBuf.size() < count) remapBuf.resize(count);
    unsigned* remap = remapBuf.data();
    int written = count;
    if (!refPath || check) {
        written = fastv::Vertices(vat, count, data, bvBytes, stride, tev, texOn, texCoord, g_bNTex, tri ? remap : nullptr,
                                  (unsigned)base, g_bGpu && tri);
    } else {
        for (int n = 0; n < count; n++) remap[n] = (unsigned)base + n;
    }
    g_nVtx += count;
    g_nVtxNew += written;
    if (tri) {
        g_batchN += written;
        g_batch.n = g_batchN * stride;
    }
    if (refPath) {
    u8* fastOut = bvBytes;
    static std::vector<u8> refOut;
    if (check) {
        refOut.resize((size_t)count * stride + sizeof(BV));
        bvBytes = refOut.data();
    }
    auto bvAt = [&](int n) -> BV& { return *(BV*)(bvBytes + (size_t)n * stride); };  // only the first `stride` bytes
    bool cv1 = g_gx.xf[0x100F] & 1, av1 = g_gx.xf[0x1011] & 1;
    u32 m1 = g_gx.xf[0x100D];
    static LightSetup lights;
    static const bool noLight = NC_ENV("NICECRASH_NOLIGHT") != nullptr;  // debugging: the old unlit colours
    LoadLights(lights, noLight ? 0 : numChans);
    for (int n = 0; n < count; n++) {
        Vtx& v = vs[n];
        BV& o = bvAt(n);
        if (lights.any) {  // GX lighting (LightChannel); unlit channels give the same as below
            float ep[3], en[3];
            EyeSpace(lights, v, ep, en);
            if (numChans >= 1) LightChannel(lights, 0, v.col[0], ep, en, o.c0);
            else o.c0[0] = o.c0[1] = o.c0[2] = o.c0[3] = 255;
            if (numChans >= 2) LightChannel(lights, 1, v.col[1], ep, en, o.c1);
            else o.c1[0] = o.c1[1] = o.c1[2] = o.c1[3] = 255;
        } else if (numChans == 0) {
            o.c0[0] = o.c0[1] = o.c0[2] = o.c0[3] = 255;
        } else {
            o.c0[0] = colVtx ? v.col[0][0] : (u8)(mat >> 24);
            o.c0[1] = colVtx ? v.col[0][1] : (u8)(mat >> 16);
            o.c0[2] = colVtx ? v.col[0][2] : (u8)(mat >> 8);
            o.c0[3] = alpVtx ? v.col[0][3] : (u8)mat;
        }
        if (lights.any) {
        } else if (numChans < 2) {
            o.c1[0] = o.c1[1] = o.c1[2] = o.c1[3] = 255;
        } else {
            o.c1[0] = cv1 ? v.col[1][0] : (u8)(m1 >> 24);
            o.c1[1] = cv1 ? v.col[1][1] : (u8)(m1 >> 16);
            o.c1[2] = cv1 ? v.col[1][2] : (u8)(m1 >> 8);
            o.c1[3] = av1 ? v.col[1][3] : (u8)m1;
        }
        if (tev) {
            for (int g = 0; g < g_bNTex; g++) TexCoord(v, g, o.tc[g]);
        } else if (texOn) {
            TexCoord(v, texCoord, o.tc[0]);
        }
        float x[4];
        Transform(v.pos, v.pnmtx, x, o.pos);
    }
    {  // NICECRASH_BIGLOG=<n>: log the first n draws with a vertex far outside the screen (bad positions/matrices)
        static int left = NC_ENV("NICECRASH_BIGLOG") ? atoi(NC_ENV("NICECRASH_BIGLOG")) : 0;
        if (left > 0) {
            for (int n = 0; n < count; n++) {
                float ex = bvAt(n).pos[0] / bvAt(n).pos[3], ey = bvAt(n).pos[1] / bvAt(n).pos[3];
                if (ex > -3000 && ex < 3000 && ey > -3000 && ey < 3000) continue;
                left--;
                Vtx& v = vs[n];
                fprintf(stderr, "[big] tex %08x v%d/%d efb (%.0f %.0f) pos (%g %g %g) pnmtx %d vcd %08x/%08x vat %d %08x/%08x/%08x base %08x stride %u le %d mtx [%g %g %g %g / %g %g %g %g / %g %g %g %g]\n",
                        (g_gx.bp[0x94 + (g_gx.bp[0x28] & 3)] & 0xFFFFFF) << 5, n, count, ex, ey, v.pos[0], v.pos[1], v.pos[2], v.pnmtx, lo, hi, vat, g_gx.cp[0x70 + vat],
                        g_gx.cp[0x80 + vat], g_gx.cp[0x90 + vat], g_gx.cp[0xA0], g_gx.cp[0xB0] & 0xFF, (int)arraysLE,
                        xff(v.pnmtx * 4), xff(v.pnmtx * 4 + 1), xff(v.pnmtx * 4 + 2), xff(v.pnmtx * 4 + 3), xff(v.pnmtx * 4 + 4),
                        xff(v.pnmtx * 4 + 5), xff(v.pnmtx * 4 + 6), xff(v.pnmtx * 4 + 7), xff(v.pnmtx * 4 + 8),
                        xff(v.pnmtx * 4 + 9), xff(v.pnmtx * 4 + 10), xff(v.pnmtx * 4 + 11));
                break;
            }
        }
    }
    if (check) {  // colours: equal bytes; positions and coordinates: equal floats
        static unsigned long long nOk, nBad;
        for (int n = 0; n < count; n++) {
            const u8 *a = tri ? g_batch.p + (size_t)remap[n] * stride : fastOut + (size_t)n * stride, *b = bvBytes + (size_t)n * stride;
            bool same = memcmp(a + 16, b + 16, 8) == 0;
            for (int k = 0; k < stride; k += 4) {
                if (k == 16 || k == 20) continue;
                float x = f32of(le32(a + k)), y = f32of(le32(b + k));
                if (!(x == y || (x != x && y != y))) same = false;
            }
            if (same) { nOk++; continue; }
            if (nBad++ < 20) {
                fprintf(stderr, "[vtxcheck] prim %02x vat %d v%d/%d vcd %08x/%08x lit %d:", prim, vat, n, count, lo, hi, (int)lights.any);
                for (int k = 0; k < stride; k += 4)
                    if (k == 16 || k == 20) fprintf(stderr, " %08x|%08x", le32(a + k), le32(b + k));
                    else fprintf(stderr, " %.9g|%.9g", f32of(le32(a + k)), f32of(le32(b + k)));
                fprintf(stderr, "\n");
            }
        }
        static int at;
        if (g_frameNo / 600 != at) {
            at = g_frameNo / 600;
            fprintf(stderr, "[vtxcheck] frame %d: %llu vertices equal, %llu different\n", g_frameNo, nOk, nBad);
        }
        bvBytes = fastOut;
    }
    }
    // Triangles join the batch; lines and points are drawn on their own.
    const unsigned* r = remap;
    switch (kind) {
    case 0: case 1: {  // quads
        unsigned* q = g_batchIdx.Add(count / 4 * 6);
        for (int i = 0; i + 3 < count; i += 4) {
            *q++ = r[i]; *q++ = r[i + 1]; *q++ = r[i + 2]; *q++ = r[i]; *q++ = r[i + 2]; *q++ = r[i + 3];
        }
        break;
    }
    case 2: {  // triangles
        unsigned* q = g_batchIdx.Add(count / 3 * 3);
        for (int i = 0; i < count / 3 * 3; i++) *q++ = r[i];
        break;
    }
    case 3: {  // strip (alternate winding)
        if (count < 3) break;
        unsigned* q = g_batchIdx.Add((count - 2) * 3);
        for (int i = 0; i + 2 < count; i++) {
            int odd = i & 1;
            *q++ = r[i + odd]; *q++ = r[i + 1 - odd]; *q++ = r[i + 2];
        }
        break;
    }
    case 4: {  // fan
        if (count < 3) break;
        unsigned* q = g_batchIdx.Add((count - 2) * 3);
        for (int i = 1; i + 1 < count; i++) { *q++ = r[0]; *q++ = r[i]; *q++ = r[i + 1]; }
        break;
    }
    default: {
        gxr_flush_batch();
        if (sky::Active()) {  // the held sky first, then the line in its own state again
            sky::EndOther();
            SetUpState(curW, curH, sameWindow, triKind, refPath);
        }
        static const GLenum kLine[3] = {GL_LINES, GL_LINE_STRIP, GL_POINTS};
        gxt_draw_arrays(kLine[kind - 5], bvBytes, stride, count, g_bNTex);
        break;
    }
    }
    if (tri) {  // the draw as the next batch may repeat it
        rep::Batch& b = rep::g_cur;
        if (b.d.empty()) b.cp = g_cpVer, b.xf = g_xfVer, b.xfs = g_xfSetVer;
        if (!repOk || b.cp != g_cpVer || b.xf != g_xfVer || b.xfs != g_xfSetVer) b.ok = false;
        if (b.ok) {
            rep::Draw d{repKey, count, b.data.size(), repBytes, g_batchN, g_batchIdx.n};
            b.data.insert(b.data.end(), data, data + repBytes);
            b.d.push_back(d);
        }
    }
    if (g_batchN > 60000) gxr_flush_batch();
}

// ---- EFB -> texture copies on the GPU ----
// A colour copy is converted by a shader straight from the EFB texture into the copy's host texture (window
// resolution), and at EFB resolution into a small texture that is read back through a pixel buffer object; the
// RAM image (GX tiles, for the game's CPU readers such as drtex's sky blends) is written one display frame later,
// when the read has finished, instead of stalling the GPU mid-frame (glReadPixels was ~25% of the race's frame).
// NICECRASH_CPUCOPY=1: the old synchronous path for every copy. Depth copies always take it.
#define GL_PIXEL_PACK_BUFFER_ 0x88EB
#define GL_STREAM_READ_ 0x88E1
#define GL_READ_ONLY_ 0x88B8
typedef void(APIENTRY* GenBuffers_t)(GLsizei, GLuint*);
typedef void(APIENTRY* BindBuffer_t)(GLenum, GLuint);
typedef void(APIENTRY* BufferData_t)(GLenum, ptrdiff_t, const void*, GLenum);
typedef void*(APIENTRY* MapBuffer_t)(GLenum, GLenum);
typedef GLboolean(APIENTRY* UnmapBuffer_t)(GLenum);
GenBuffers_t p_genBuffers;
BindBuffer_t p_bindBuffer;
BufferData_t p_bufferData;
MapBuffer_t p_mapBuffer;
UnmapBuffer_t p_unmapBuffer;

bool LoadPbo() {
    static int ok = -1;
    if (ok < 0) {
        p_genBuffers = (GenBuffers_t)(void*)wglGetProcAddress("glGenBuffers");
        p_bindBuffer = (BindBuffer_t)(void*)wglGetProcAddress("glBindBuffer");
        p_bufferData = (BufferData_t)(void*)wglGetProcAddress("glBufferData");
        p_mapBuffer = (MapBuffer_t)(void*)wglGetProcAddress("glMapBuffer");
        p_unmapBuffer = (UnmapBuffer_t)(void*)wglGetProcAddress("glUnmapBuffer");
        ok = p_genBuffers && p_bindBuffer && p_bufferData && p_mapBuffer && p_unmapBuffer;
    }
    return ok;
}

struct PendingCopy {
    GLuint pbo;
    u32 dst, stride;
    int real, tw, th, frame;
    const u8* mapped;  // a persistently mapped read buffer (PboFor), or null
    void* fence;
};
// Read-back buffers kept mapped (ARB_buffer_storage, CPU-cached: MAP_READ + CLIENT_STORAGE), one set per size:
// mapping a buffer each time cost ~1 ms a race frame for drtex's 512x512 copy. NICECRASH_COPYMAPEACH=1: the old way.
struct MappedPbo {
    GLuint id;
    const u8* p;
};
std::unordered_map<int, std::vector<MappedPbo>> g_mappedFree;
typedef void(APIENTRY* BufStorage2_t)(GLenum, ptrdiff_t, const void*, GLbitfield);
typedef void*(APIENTRY* MapRange2_t)(GLenum, ptrdiff_t, ptrdiff_t, GLbitfield);
typedef void*(APIENTRY* Fence2_t)(GLenum, GLbitfield);
typedef GLenum(APIENTRY* Wait2_t)(void*, GLbitfield, unsigned long long);
typedef void(APIENTRY* DelSync2_t)(void*);
Fence2_t p_fence2;
Wait2_t p_wait2;
DelSync2_t p_delSync2;
bool PboFor(int bytes, MappedPbo& out) {
    static int ok = -1;
    static BufStorage2_t storage;
    static MapRange2_t mapRange;
    if (ok < 0) {
        storage = (BufStorage2_t)(void*)wglGetProcAddress("glBufferStorage");
        mapRange = (MapRange2_t)(void*)wglGetProcAddress("glMapBufferRange");
        p_fence2 = (Fence2_t)(void*)wglGetProcAddress("glFenceSync");
        p_wait2 = (Wait2_t)(void*)wglGetProcAddress("glClientWaitSync");
        p_delSync2 = (DelSync2_t)(void*)wglGetProcAddress("glDeleteSync");
        ok = storage && mapRange && p_fence2 && p_wait2 && p_delSync2 && !NC_ENV("NICECRASH_COPYMAPEACH");
    }
    if (!ok) return false;
    auto& v = g_mappedFree[bytes];
    if (!v.empty()) {
        out = v.back();
        v.pop_back();
        return true;
    }
    const GLbitfield flags = 0x0001 /* MAP_READ */ | 0x0040 /* PERSISTENT */ | 0x0080 /* COHERENT */ | 0x0200 /* CLIENT_STORAGE */;
    p_genBuffers(1, &out.id);
    p_bindBuffer(GL_PIXEL_PACK_BUFFER_, out.id);
    storage(GL_PIXEL_PACK_BUFFER_, bytes, nullptr, flags);
    out.p = (const u8*)mapRange(GL_PIXEL_PACK_BUFFER_, 0, bytes, flags & ~0x0200u);
    p_bindBuffer(GL_PIXEL_PACK_BUFFER_, 0);
    if (!out.p) {
        ok = 0;
        fprintf(stderr, "[copy] persistent read buffers failed: mapped each time\n");
        return false;
    }
    return true;
}
std::vector<PendingCopy> g_pendingCopies;
std::vector<GLuint> g_freePbos;

// Write the RAM images of finished GPU copies: those issued before display frame `before` (all with -1).
void sdk_tl(const char* what, int v);
static void ResolveImpl(int before);
void ResolveCopies(int before) {
    SecTimer st(5);
    sdk_tl("r.resolve", before);
    ResolveImpl(before);
    sdk_tl("r.resolved", 0);
}
static void ResolveImpl(int before) {
    size_t keep = 0;
    for (size_t i = 0; i < g_pendingCopies.size(); i++) {
        PendingCopy& pc = g_pendingCopies[i];
        if (before >= 0 && pc.frame >= before) {
            g_pendingCopies[keep++] = pc;
            continue;
        }
        if (pc.mapped) {
            auto it = g_efbCopies.find(pc.dst);
            sdk_tl("r.map", pc.tw << 16 | pc.th);
            gx_wait_fence(pc.fence, p_wait2, p_delSync2, 2000000000ull, "readback");
            sdk_tl("r.mapped", pc.frame);
            if (it != g_efbCopies.end()) {
                bool okDst = PhysOk("copy", pc.dst, it->second.bytes);
                if (okDst) EncodeCopyP((u8*)Phys(pc.dst), pc.real, pc.mapped, pc.tw, pc.th, pc.stride);
                sdk_tl("r.encoded", 0);
                if (--it->second.pending <= 0) {
                    it->second.pending = 0;
                    if (okDst) it->second.ramSum = Checksum(Phys(pc.dst), it->second.bytes);
                }
            }
            g_mappedFree[pc.tw * pc.th * 4].push_back({pc.pbo, pc.mapped});
            continue;
        }
        p_bindBuffer(GL_PIXEL_PACK_BUFFER_, pc.pbo);
        port_trace("pbo-map", pc.dst, (unsigned)(pc.tw << 16 | pc.th));
        auto it = g_efbCopies.find(pc.dst);
        sdk_tl("r.map", pc.tw << 16 | pc.th);
        if (const u8* m = it != g_efbCopies.end() ? (const u8*)p_mapBuffer(GL_PIXEL_PACK_BUFFER_, GL_READ_ONLY_) : nullptr) {
            sdk_tl("r.mapped", pc.frame);
            std::vector<u8> small(m, m + (size_t)pc.tw * pc.th * 4);
            p_unmapBuffer(GL_PIXEL_PACK_BUFFER_);
            sdk_tl("r.copiedout", 0);
            bool okDst = PhysOk("copy", pc.dst, it->second.bytes);
            if (okDst) EncodeCopy((u8*)Phys(pc.dst), pc.real, small, pc.tw, pc.th, pc.stride);
            sdk_tl("r.encoded", 0);
            if (--it->second.pending <= 0) {
                it->second.pending = 0;
                if (okDst) it->second.ramSum = Checksum(Phys(pc.dst), it->second.bytes);
            }
        } else if (it != g_efbCopies.end() && --it->second.pending < 0) {
            it->second.pending = 0;
        }
        p_bindBuffer(GL_PIXEL_PACK_BUFFER_, 0);
        g_freePbos.push_back(pc.pbo);
    }
    g_pendingCopies.resize(keep);
}

// A host texture drawn over an EFB rectangle (640x480 EFB pixels), opaque: the enhanced movie (sdk/movie.cpp).
void gxr_host_quad(unsigned tex, float x0, float y0, float x1, float y1) {
    gxr_end_batch();
    int ww, wh;
    sdk_vi_window_size(&ww, &wh);
    xfb_bind_efb(ww, wh);
    glViewport(0, 0, ww, wh);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, 640, 480, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_COLOR_LOGIC_OP);
    glDisable(GL_CULL_FACE);
    glColorMask(1, 1, 1, 1);
    gxt_active_texture(0);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glColor4f(1, 1, 1, 1);
    // graphics.video_sharpen: bicubic when the frame is drawn bigger than it is (the movies, sdk/movie.cpp).
    bool cubic = false;
    if (host_cfg().videoSharpen) {
        GLint tw = 0, th = 0;
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &tw);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &th);
        float sx = (x1 - x0) * ww / 640.0f, sy = (y1 - y0) * wh / 480.0f;  // the rectangle in window pixels
        if (tw > 0 && th > 0 && (sx > tw * 1.05f || sy > th * 1.05f)) cubic = gxt_bicubic_begin((float)tw, (float)th);
    }
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0); glVertex2f(x0, y0);
    glTexCoord2f(1, 0); glVertex2f(x1, y0);
    glTexCoord2f(1, 1); glVertex2f(x1, y1);
    glTexCoord2f(0, 1); glVertex2f(x0, y1);
    glEnd();
    if (cubic) gxt_copy_end();
    glDisable(GL_TEXTURE_2D);
    g_drawsSinceCopy++;
    gxr_state_dirty();
}

void gxr_resolve_copies() {
    if (!g_pendingCopies.empty()) ResolveCopies(-1);
}

void QuadFromEfb(float u0, float u1, float vTop, float vBot) {
    glBegin(GL_QUADS);
    glTexCoord2f(u0, vTop); glVertex2f(0, 0);
    glTexCoord2f(u1, vTop); glVertex2f(1, 0);
    glTexCoord2f(u1, vBot); glVertex2f(1, 1);
    glTexCoord2f(u0, vBot); glVertex2f(0, 1);
    glEnd();
}

// At each display copy, with the picture in the bound framebuffer (NICECRASH_COMPARE).
void CompareStep(int w, int h) {
    static const char* next = NC_ENV("NICECRASH_COMPARE");
    static int at = -1, warm, shot = -1;
    if (shot >= 0) {
        char path[64];
        snprintf(path, sizeof path, "build/cmp_%d_%d.bmp", at, shot);
        int stride = (w * 3 + 3) & ~3;
        std::vector<u8> px((size_t)stride * h);
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        glReadPixels(0, 0, w, h, GL_BGR_EXT, GL_UNSIGNED_BYTE, px.data());
        if (FILE* f = fopen(path, "wb")) {
            BITMAPFILEHEADER fh{};
            BITMAPINFOHEADER ih{};
            ih.biSize = sizeof ih; ih.biWidth = w; ih.biHeight = h; ih.biPlanes = 1; ih.biBitCount = 24;
            fh.bfType = 0x4D42; fh.bfOffBits = sizeof fh + sizeof ih; fh.bfSize = fh.bfOffBits + (DWORD)px.size();
            fwrite(&fh, sizeof fh, 1, f);
            fwrite(&ih, sizeof ih, 1, f);
            fwrite(px.data(), 1, px.size(), f);
            fclose(f);
        }
        fprintf(stderr, "[compare] saved %s\n", path);
        if (++shot == 4) shot = -1, at = -1;
    }
    if (at < 0 && next && *next) {
        at = atoi(next);
        const char* c = strchr(next, ',');
        next = c ? c + 1 : nullptr;
        warm = 0;
    }
    if (at >= 0 && shot < 0) {
        int now = (int)sdk_vi_retrace_count();
        if (now >= at - 90 && warm < 5) warm++;
        else if (now >= at) shot = 0;
    }
    g_cmpMode = shot >= 0 ? shot : warm >= 1 && warm <= 4 ? warm - 1 : 0;
    if (warm == 4 && shot < 0) warm = 5;
    xfb_compare((g_cmpMode & 1) != 0);
    gxr_state_dirty();
}

// The host texture of a one-channel copy (I4, I8, A8, R8, G8, B8: the copy program writes (v, v, v, v)) is an R8
// texture that a swizzle reads as (v, v, v, v): the same byte per texel as the RGBA8 texture held four times, so the
// same values wherever it is sampled, in a quarter of the memory. The race's shadow alpha copy is one (gx.cpp
// DrawShadowAlphaBuffer: A8, 640x448 at window scale, every frame), and the full-screen quad that reads it right after.
// Texture swizzles need OpenGL 3.3. NICECRASH_COPYRGBA=1: every copy RGBA8 (0.6.0). NICECRASH_COPYR8CHECK=1: each R8
// copy is also made RGBA8 and both are sampled with bilinear filtering at shifted, stretched coordinates (as the
// shadow quad samples), and the results are compared.
#define GL_R8_ 0x8229
#define GL_TEXTURE_SWIZZLE_R_ 0x8E42
GLenum CopyTexFormat(int real) {
    static int ok = -1;
    if (ok < 0) {
        int major = 0, minor = 0;
        if (const char* v = (const char*)glGetString(GL_VERSION)) sscanf(v, "%d.%d", &major, &minor);
        ok = !NC_ENV("NICECRASH_COPYRGBA") && (major > 3 || (major == 3 && minor >= 3));
        fprintf(stderr, "[copy] one-channel copies as %s textures\n", ok ? "R8" : "RGBA8");
    }
    return ok && (real <= 1 || (real >= 7 && real <= 10)) ? GL_R8_ : GL_RGBA8;
}
void SetSwizzle(GLenum ifmt) {  // the bound texture
    const GLint r = ifmt == GL_R8_ ? GL_RED : -1;
    const GLint sw[4] = {GL_RED, r < 0 ? GL_GREEN : r, r < 0 ? GL_BLUE : r, r < 0 ? GL_ALPHA : r};
    for (int i = 0; i < 4; i++) glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R_ + i, sw[i]);
}
// NICECRASH_COPYR8CHECK (the copy program is still bound with this copy's settings).
void QuadFromEfb(float u0, float u1, float vTop, float vBot);
void R8Check(const EfbCopy& c, int real, float u0, float u1, float vTop, float vBot, int pw, int ph) {
    static GLuint ref, a, b;
    static int rw, rh;
    if (!ref) glGenTextures(1, &ref), glGenTextures(1, &a), glGenTextures(1, &b);
    if (rw != pw || rh != ph) {
        for (GLuint t : {ref, a, b}) {
            glBindTexture(GL_TEXTURE_2D, t);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, pw, ph, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        }
        rw = pw, rh = ph;
    }
    if (!xfb_target_tex(ref, pw, ph)) return;  // the copy as an RGBA8 texture, as before
    glBindTexture(GL_TEXTURE_2D, xfb_efb_color());
    QuadFromEfb(u0, u1, vTop, vBot);
    gxt_copy_begin(6, false, true);  // now a plain sampler: out = texture
    std::vector<u8> px[2];
    for (int k = 0; k < 2; k++) {
        const GLuint src = k ? c.id : ref;
        glBindTexture(GL_TEXTURE_2D, src);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        if (!xfb_target_tex(k ? b : a, pw, ph)) return;
        glBindTexture(GL_TEXTURE_2D, src);
        // between texels, and stretched as the shadow quad stretches 448 lines over 480
        QuadFromEfb(0.37f / pw, 1.0f + 0.37f / pw, 1.0f, 1.0f - 448.0f / 480.0f);
        px[k].resize((size_t)pw * ph * 4);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, pw, ph, GL_RGBA, GL_UNSIGNED_BYTE, px[k].data());
    }
    static unsigned long long same, diff;
    size_t bad = 0;
    for (size_t i = 0; i < px[0].size(); i += 4) bad += memcmp(&px[0][i], &px[1][i], 4) != 0;
    (bad ? diff : same)++;
    if (bad && diff <= 10)
        fprintf(stderr, "[copyr8] frame %d: format %d copy %dx%d sampled from R8 differs in %zu of %d pixels\n", g_frameNo, real, pw, ph,
                bad, pw * ph);
    static int at;
    if (g_frameNo / 600 != at) {
        at = g_frameNo / 600;
        fprintf(stderr, "[copyr8] frame %d: %llu R8 copies sampled the same as RGBA8, %llu different\n", g_frameNo, same, diff);
    }
}

// Returns false (nothing changed) when the GPU path is not available; the caller then copies on the CPU.
bool GpuCopy(EfbCopy& c, u32 dst, int real, bool inten, int px0, int py0, int pw, int ph, int ww, int wh, int tw,
             int th, bool ram) {
    static const bool cpu = NC_ENV("NICECRASH_CPUCOPY") != nullptr;
    if (cpu || !LoadPbo()) return false;
    bool fresh = !c.id;
    if (fresh) glGenTextures(1, &c.id);
    const GLenum ifmt = CopyTexFormat(real);
    if (fresh || c.tw != pw || c.th != ph || c.ifmt != ifmt) {
        glBindTexture(GL_TEXTURE_2D, c.id);
        glTexImage2D(GL_TEXTURE_2D, 0, ifmt, pw, ph, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        if (c.ifmt != ifmt && (c.ifmt || ifmt != GL_RGBA8)) SetSwizzle(ifmt);
        c.tw = pw;
        c.th = ph;
        c.ifmt = ifmt;
    }
    if (!xfb_target_tex(c.id, pw, ph)) return false;
    if (!gxt_copy_begin(real, inten, (g_gx.bp[0x43] & 7) == 1)) {
        xfb_bind_efb(ww, wh);
        return false;
    }
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_COLOR_LOGIC_OP);
    glDisable(GL_CULL_FACE);
    glColorMask(1, 1, 1, 1);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, 1, 0, 1, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    gxt_active_texture(0);
    glBindTexture(GL_TEXTURE_2D, xfb_efb_color());
    // Output row 0 (texture t = 0) is the copy's top line, as the CPU path uploads it.
    float u0 = (float)px0 / ww, u1 = (float)(px0 + pw) / ww, vTop = 1.0f - (float)py0 / wh,
          vBot = 1.0f - (float)(py0 + ph) / wh;
    QuadFromEfb(u0, u1, vTop, vBot);
    if (ram) {
        // The readback target at the copy's RAM size: one texture per size, created once. A single shared texture
        // re-specified whenever the size changed (twice a frame in the HOME menu: 640x448 shadow alpha and the
        // 512x512 ground layer) while asynchronous PBO reads from it were still in flight gave ~9% fully black
        // frames there (2026-11-24, content_sweep_2026-11-23.md).
        static std::unordered_map<u32, GLuint> smalls;
        GLuint& small = smalls[(u32)tw << 16 | (u32)th];
        if (!small) {
            glGenTextures(1, &small);
            glBindTexture(GL_TEXTURE_2D, small);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, tw, th, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        }
        if (xfb_target_tex(small, tw, th)) {
            glBindTexture(GL_TEXTURE_2D, xfb_efb_color());
            QuadFromEfb(u0, u1, vTop, vBot);
            MappedPbo mp{};
            if (PboFor(tw * th * 4, mp)) {
                p_bindBuffer(GL_PIXEL_PACK_BUFFER_, mp.id);
                glPixelStorei(GL_PACK_ALIGNMENT, 1);
                glReadPixels(0, 0, tw, th, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
                p_bindBuffer(GL_PIXEL_PACK_BUFFER_, 0);
                void* fence = p_fence2(0x9117 /* SYNC_GPU_COMMANDS_COMPLETE */, 0);
                glFlush();  // to the GPU now, so it is long done by draw done (see below)
                g_pendingCopies.push_back({mp.id, dst, g_gx.bp[0x4D] & 0x3FF, real, tw, th, g_frameNo, mp.p, fence});
                c.pending++;
            } else {
            GLuint pbo;
            if (!g_freePbos.empty()) {
                pbo = g_freePbos.back();
                g_freePbos.pop_back();
            } else {
                p_genBuffers(1, &pbo);
            }
            p_bindBuffer(GL_PIXEL_PACK_BUFFER_, pbo);
            static std::unordered_map<GLuint, int> sizes;  // storage is (re)specified only when the size changes
            int& sz = sizes[pbo];
            if (sz != tw * th * 4) {
                sz = tw * th * 4;
                port_trace("pbo-data", pbo, (unsigned)sz);
                p_bufferData(GL_PIXEL_PACK_BUFFER_, (ptrdiff_t)sz, nullptr, GL_STREAM_READ_);
            }
            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            glReadPixels(0, 0, tw, th, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            p_bindBuffer(GL_PIXEL_PACK_BUFFER_, 0);
            // Sent to the GPU now: otherwise the driver keeps it queued with the rest of the frame, and mapping it at
            // draw done waited for the GPU to finish the whole frame (2-2.5 ms a race frame on an N100-class PC).
            // NICECRASH_COPYNOFLUSH=1: the old way.
            static const bool noFlush = NC_ENV("NICECRASH_COPYNOFLUSH") != nullptr;
            if (!noFlush) glFlush();
            g_pendingCopies.push_back({pbo, dst, g_gx.bp[0x4D] & 0x3FF, real, tw, th, g_frameNo, nullptr, nullptr});
            c.pending++;
            }
        }
    }
    static const bool r8check = NC_ENV("NICECRASH_COPYR8CHECK") != nullptr;
    if (r8check && ifmt == GL_R8_) R8Check(c, real, u0, u1, vTop, vBot, pw, ph);
    gxt_copy_end();
    xfb_bind_efb(ww, wh);
    c.serial++;
    c.written = g_frameNo;
    c.bytes = (size_t)((tw + 7) & ~7) * ((th + 7) & ~7) * kCopyBpp[real] / 8;
    if (!c.pending && PhysOk("copy", dst, c.bytes)) c.ramSum = Checksum(Phys(dst), c.bytes);
    gxr_state_dirty();
    return true;
}

// GXPeekZ for the sun's visibility test (the game's only caller, one point per frame, in the draw-sync 2 callback):
// the answer is the depth at the point asked for a frame or two before, read without stalling.
static volatile LONG g_peekAt;                // bit 31 = asked, y << 16 | x
static volatile LONG g_peekZ = 0x00FFFFFF;
u32 gxr_peek_z(u16 x, u16 y) {
    InterlockedExchange(&g_peekAt, (LONG)(0x80000000u | (u32)(y & 0x7FFF) << 16 | x));
    return (u32)g_peekZ;
}
void gxr_peek_sync() {  // draw sync 2: the frame's 3D is drawn and not yet cleared
    static GLuint pbo;
    static bool pending;
    u32 at = (u32)InterlockedExchange(&g_peekAt, 0);
    if ((!at && !pending) || !xfb_active() || !LoadPbo()) return;
    gxr_end_batch();
    if (!pbo) {
        p_genBuffers(1, &pbo);
        p_bindBuffer(GL_PIXEL_PACK_BUFFER_, pbo);
        p_bufferData(GL_PIXEL_PACK_BUFFER_, 4, nullptr, GL_STREAM_READ_);
    } else {
        p_bindBuffer(GL_PIXEL_PACK_BUFFER_, pbo);
    }
    if (pending) {
        if (const u32* m = (const u32*)p_mapBuffer(GL_PIXEL_PACK_BUFFER_, GL_READ_ONLY_)) {
            InterlockedExchange(&g_peekZ, (LONG)(*m >> 8));
            p_unmapBuffer(GL_PIXEL_PACK_BUFFER_);
        }
        pending = false;
    }
    if (at) {
        int ww, wh, x = at & 0xFFFF, y = (at >> 16) & 0x7FFF;
        sdk_vi_window_size(&ww, &wh);
        xfb_bind_efb(ww, wh);
        xfb_resolve(true);
        glReadPixels(x * ww / 640, wh - 1 - y * wh / 480, 1, 1, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, nullptr);
        pending = true;
        xfb_bind_efb(ww, wh);
        static const bool log = NC_ENV("NICECRASH_PEEKLOG") != nullptr;
        if (log) fprintf(stderr, "[peek] %d,%d last z %06lx\n", x, y, g_peekZ);
    }
    p_bindBuffer(GL_PIXEL_PACK_BUFFER_, 0);
}

// Does the game's CPU read this copy's RAM image? Only three places copy the EFB to a texture (excite-truck
// src/game): drtex.cpp CopyEfbToRenderTarget (clear on), into the render targets; glare.cpp's blur and gx.cpp's shadow
// alpha buffer (clear off) are only ever sampled by the GPU. Skipping their RAM image saves a readback and a CPU encode
// per copy every frame (the shadow buffer is 640x448): on an N100-class CPU the race's frame work fell from 21-35 ms to
// 17-25 ms with no RAM images at all (docs/compat-vs-perf.md).
//
// Of the copies with a clear (drtex's render targets), the game's CPU reads one kind: the 512x512 RGBA8 light map
// (game/swlmap.cpp), which ReadGroundTexel (game/gndtex.cpp) samples under each tree and ground model to light it
// (SetCpuLightTexture panics for a texture of any other width or format). The other CPU readers of texture memory
// read the disc's textures: BlendTextures (game/drtex.cpp, called from cenvmap.cpp) mixes the imapN.tex sky bands,
// ReadTexturePixel (lweight.cpp) the ground weight textures. So the 256x256 mirror map copies (every other race
// frame) make no RAM image: no readback, no encode. The port itself reads a copy's RAM only when a texture that is
// not the copy overlaps it (BindTexMap); such a copy makes its RAM image again from then on (copyram::Overlap).
// Off by default in 0.6.3: every copy with a clear makes its RAM image, as in 0.6.2. Without the mirror maps' images the
// frame's draw done no longer waits on their fences, so the threads run further ahead and the pacing comes out less
// even on Intel laptops (Fiji S4, 32-bit: UHD 620 60 against 79% even, Iris Xe 93 against 99, at the same or higher
// fps). The fix keeps the saving with one deliberate wait a frame (0.6.4).
// NICECRASH_COPYRAM=lightmap: only the light map (and copies read through an overlap) makes one, the saving above;
// =clear or unset: every copy with a clear (0.6.0 to 0.6.2); =all: every copy; NICECRASH_NOCOPYRAM=1: none.
// NICECRASH_COPYRAMCHECK=1: the RAM of each copy made without a RAM image is guarded, and every read or write of it
// by another thread than the one that draws is counted and logged (the game's CPU; copyram::Guard).
extern "C" void port_stack_here(const char* why);  // runtime/crash.cpp
namespace copyram {
std::unordered_map<u32, bool> g_wanted;  // copy addresses whose RAM was read through an overlapping texture
unsigned g_noRam;                        // copies in g_efbCopies made without a RAM image
DWORD g_drawThread;
// A texture at [addr, addr + bytes) is about to be decoded from RAM: does it read a copy that has no RAM image?
void Overlap(u32 addr, size_t bytes, int fmt, int w, int h);
void Guard(u32 dst, size_t bytes, bool on);
}  // namespace copyram
static bool CopyRamWanted(bool clear, int real, int tw, u32 dst) {
    static const char* mode = NC_ENV("NICECRASH_COPYRAM");
    if (NC_ENV("NICECRASH_NOCOPYRAM")) return false;
    if (mode && !strcmp(mode, "all")) return true;
    if (!clear) return false;
    if (!mode || strcmp(mode, "lightmap")) return true;  // the default: as 0.6.2 (see above)
    return (real == 6 && tw == 512) || copyram::g_wanted.count(dst);
}
void copyram::Overlap(u32 addr, size_t bytes, int fmt, int w, int h) {
    if (!g_noRam) return;
    for (auto& kv : g_efbCopies) {
        const EfbCopy& c = kv.second;
        if (!c.noRam || kv.first == addr || !c.bytes || addr >= kv.first + c.bytes || addr + bytes <= kv.first) continue;
        g_wanted[kv.first] = true;
        static int told;
        if (told++ < 20)
            fprintf(stderr, "[copyram] texture %08x (%dx%d format %d) reads the RAM of the copy at %08x, which had no RAM image "
                            "(frame %d): it makes one from now on\n", addr, w, h, fmt, kv.first, g_frameNo);
    }
}
namespace copyram {
// NICECRASH_COPYRAMCHECK: PAGE_GUARD on both views (cached 0x8..., uncached 0xC...) of a copy's RAM pages. A guard
// page fault is taken once and the page is guarded again after the one instruction (trap flag), so every access counts.
const bool g_check = NC_ENV("NICECRASH_COPYRAMCHECK") != nullptr;
struct Range { uintptr_t lo, hi; u32 dst; };
std::vector<Range> g_ranges;
CRITICAL_SECTION g_cs;
volatile bool g_ready;  // g_cs and the handler are set up (the first Guard)
volatile LONG g_hitsRead, g_hitsWrite, g_hitsDraw;
thread_local uintptr_t t_rearm;  // the page to guard again after the one instruction
thread_local bool t_step;               // this thread's trap flag is ours
void Protect(uintptr_t lo, uintptr_t hi, bool guard) {
    DWORD old;
    for (uintptr_t base : {lo, lo + 0x40000000u}) {
        uintptr_t p0 = base & ~(uintptr_t)0xFFF, p1 = (base + (hi - lo) + 0xFFF) & ~(uintptr_t)0xFFF;
        VirtualProtect((void*)p0, p1 - p0, guard ? PAGE_READWRITE | PAGE_GUARD : PAGE_READWRITE, &old);
    }
}
bool Inside(uintptr_t a, u32* dst) {
    for (const Range& r : g_ranges)
        for (uintptr_t base : {r.lo, r.lo + 0x40000000u})
            if (a >= base && a < base + (r.hi - r.lo)) return *dst = r.dst, true;
    return false;
}
bool OnPage(uintptr_t a) {  // a guarded page, whether or not a is in a copy (pages are shared with other data)
    for (const Range& r : g_ranges)
        for (uintptr_t base : {r.lo, r.lo + 0x40000000u})
            if (a >= (base & ~(uintptr_t)0xFFF) && a < ((base + (r.hi - r.lo) + 0xFFF) & ~(uintptr_t)0xFFF)) return true;
    return false;
}
// (g_cs held) the guard of one copy taken away; pages it shares with other copies stay guarded.
void Drop(u32 dst) {
    for (size_t i = 0; i < g_ranges.size(); i++)
        if (g_ranges[i].dst == dst) {
            Protect(g_ranges[i].lo, g_ranges[i].hi, false);
            g_ranges.erase(g_ranges.begin() + (ptrdiff_t)i);
            for (const Range& r : g_ranges) Protect(r.lo, r.hi, true);
            return;
        }
}
LONG WINAPI OnGuard(EXCEPTION_POINTERS* ep) {
    const DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (code == STATUS_GUARD_PAGE_VIOLATION) {
        const uintptr_t a = (uintptr_t)ep->ExceptionRecord->ExceptionInformation[1];
        const bool write = ep->ExceptionRecord->ExceptionInformation[0] == 1;
        EnterCriticalSection(&g_cs);
        u32 dst = 0;
        const bool in = Inside(a, &dst), page = OnPage(a);
        LeaveCriticalSection(&g_cs);
        if (!page) return EXCEPTION_CONTINUE_SEARCH;  // not ours
        if (in) {
            if (GetCurrentThreadId() == g_drawThread) InterlockedIncrement(&g_hitsDraw);
            else {
                const LONG n = InterlockedIncrement(write ? &g_hitsWrite : &g_hitsRead);
                if (n <= 10) {
                    fprintf(stderr, "[copyramcheck] the game %s the RAM of copy %08x at %p (frame %d, thread %lu)%s\n",
                            write ? "wrote" : "read", dst, (void*)a, g_frameNo, GetCurrentThreadId(),
                            write ? ": its memory is used for something else now, no longer guarded" : "");
                    if (n == 1 && !write) port_stack_here("copyramcheck");
                }
                if (write) {  // the copy is gone (BindEfbCopy drops it at its next bind): a guard would only get in the way
                    EnterCriticalSection(&g_cs);
                    Drop(dst);
                    LeaveCriticalSection(&g_cs);
                }
            }
        }
        t_rearm = a & ~(uintptr_t)0xFFF;
        t_step = true;
        ep->ContextRecord->EFlags |= 0x100;  // one instruction, then OnGuard again (single step) to guard the page again
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (code == EXCEPTION_SINGLE_STEP && t_step) {
        // The trap flag goes off again here (a rep instruction would trap after every round, with nothing to re-arm).
        ep->ContextRecord->EFlags &= ~0x100u;
        t_step = false;
        const uintptr_t p = t_rearm;
        t_rearm = 0;
        if (p) {
            EnterCriticalSection(&g_cs);
            if (OnPage(p)) {
                DWORD old;
                VirtualProtect((void*)p, 0x1000, PAGE_READWRITE | PAGE_GUARD, &old);
            }
            LeaveCriticalSection(&g_cs);
        }
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
void Guard(u32 dst, size_t bytes, bool on) {
    if (!g_check) return;
    if (!g_ready) {
        InitializeCriticalSection(&g_cs);
        AddVectoredExceptionHandler(1, OnGuard);
        g_ready = true;
    }
    const uintptr_t lo = (uintptr_t)Phys(dst);
    EnterCriticalSection(&g_cs);
    Drop(dst);
    if (on) {
        g_ranges.push_back({lo, lo + bytes, dst});
        Protect(lo, lo + bytes, true);
    }
    LeaveCriticalSection(&g_cs);
    static int at;
    if (g_frameNo / 1200 != at) {
        at = g_frameNo / 1200;
        fprintf(stderr, "[copyramcheck] frame %d: copies without a RAM image read by the game %ld times, written %ld times "
                        "(the drawing thread's own checks %ld)\n", g_frameNo, g_hitsRead, g_hitsWrite, g_hitsDraw);
    }
}
}  // namespace copyram
// NICECRASH_COPYRAMCHECK: a disc read is about to fill [p, p + n) (sdk/dvd.cpp). The kernel's own write would fail on
// a guarded page (the read fails, the game panics), so the copies there lose their guard first: their memory is reused.
void gxr_disc_read_into(const void* p, size_t n) {
    using namespace copyram;
    if (!g_check || !n || !g_ready) return;
    EnterCriticalSection(&g_cs);
    const uintptr_t a = (uintptr_t)p;
    for (size_t i = g_ranges.size(); i-- > 0;) {
        const Range r = g_ranges[i];
        bool hit = false;
        for (uintptr_t base : {r.lo, r.lo + 0x40000000u})
            if (a < base + (r.hi - r.lo) && a + n > base) hit = true;
        if (hit) {
            fprintf(stderr, "[copyramcheck] a disc read fills the RAM of copy %08x: its memory is used for something else now, "
                            "no longer guarded\n", r.dst);
            Drop(r.dst);
        }
    }
    LeaveCriticalSection(&g_cs);
}

void sdk_tl(const char* what, int v);
static void CopyImpl(u32 bp52);
void gxr_copy(u32 bp52) {
    sdk_tl("r.copy", (int)(bp52 & 0xFFFFFF));
    SecTimer st(4);
    std::string what;
    if (gputime::g_on) {
        u32 sz = g_gx.bp[0x4A];
        char b[64];
        snprintf(b, sizeof b, "%s %dx%d%s", (bp52 >> 14) & 1 ? "display copy" : "copy", (int)(sz & 0x3FF) + 1,
                 (int)((sz >> 10) & 0x3FF) + 1, (bp52 >> 11) & 1 ? " clear" : "");
        what = b;
        reuse::g_inCopy = true;  // held draws stay held: the copy decides (CopyImpl)
        gxr_end_batch();
        reuse::g_inCopy = false;
        gputime::RunEnd();
        gputime::MarkAt("draws before " + what);
    }
    if (gputime::g_seqLeft > 0) {
        reuse::g_inCopy = true;
        gxr_end_batch();
        reuse::g_inCopy = false;
        u32 sz = g_gx.bp[0x4A], tl = g_gx.bp[0x49];
        char b[96];
        snprintf(b, sizeof b, "%s %dx%d at %d,%d%s to %08x", (bp52 >> 14) & 1 ? "DISPLAY COPY" : "COPY", (int)(sz & 0x3FF) + 1,
                 (int)((sz >> 10) & 0x3FF) + 1, (int)(tl & 0x3FF), (int)((tl >> 10) & 0x3FF), (bp52 >> 11) & 1 ? " clear" : "",
                 (g_gx.bp[0x4B] & 0xFFFFFF) << 5);
        gputime::SeqNote(b);
    }
    CopyImpl(bp52);
    if ((bp52 >> 14) & 1) gputime::SeqFrame();
    if (gputime::g_on) {
        gputime::MarkAt(what);
        if ((bp52 >> 14) & 1) gputime::FrameDone();
    }
    {
        u32 sz2 = g_gx.bp[0x4A];
        if ((bp52 >> 14) & 1) strcpy(gputime::g_after, "disp");
        else snprintf(gputime::g_after, sizeof gputime::g_after, "c%dx%d", (int)(sz2 & 0x3FF) + 1, (int)((sz2 >> 10) & 0x3FF) + 1);
    }
    sdk_tl("r.copied", 0);
}
static void CopyImpl(u32 bp52) {
    port_trace("copy", bp52, g_gx.bp[0x4B]);
    sdk_tl("r.endbatch", 0);
    reuse::g_inCopy = true;
    gxr_end_batch();
    reuse::g_inCopy = false;
    sdk_tl("r.endbatched", 0);
    bool toXfb = (bp52 >> 14) & 1, clear = (bp52 >> 11) & 1;
    sky::g_passStart = clear;  // a pass begins on the cleared EFB: the sky, if it comes first
    if (toXfb && NC_ENV("NICECRASH_COPYLOG")) {
        static int n;
        if (n++ < 3)
            fprintf(stderr, "[copy] src %06x size %06x yscale %06x dst stride %06x bp52 %06x\n", g_gx.bp[0x49] & 0xFFFFFF,
                    g_gx.bp[0x4A] & 0xFFFFFF, g_gx.bp[0x4E] & 0xFFFFFF, g_gx.bp[0x4D] & 0xFFFFFF, bp52 & 0xFFFFFF);
    }
    int ww, wh;
    sdk_vi_window_size(&ww, &wh);
    // Source rectangle (BP 0x49 top-left, 0x4A size - 1) in window pixels; GL rows count from the bottom.
    u32 tl = g_gx.bp[0x49], sz = g_gx.bp[0x4A];
    int ex = tl & 0x3FF, ey = (tl >> 10) & 0x3FF, ew = (int)(sz & 0x3FF) + 1, eh = (int)((sz >> 10) & 0x3FF) + 1;
    int px0 = ex * ww / 640, px1 = (ex + ew) * ww / 640, py0 = ey * wh / 480, py1 = (ey + eh) * wh / 480;
    if (px1 > ww) px1 = ww;
    if (py1 > wh) py1 = wh;
    int pw = px1 - px0, ph = py1 - py0;
    const reuse::Rect copyRect = pw > 0 && ph > 0 ? reuse::Rect{px0, wh - py1, px1, wh - py0} : reuse::Rect{0, 0, ww, wh};
    const bool reused = reuse::AtCopy(toXfb, clear, copyRect, pw, ph);  // or the held draws are drawn here
    static const bool noEfbCopy = NC_ENV("NICECRASH_NOEFBCOPY") != nullptr;
    // NICECRASH_RWNOCOPY=<width>[,<width>]: texture copies of these EFB widths are not made (the clear still is): bounds.
    static const char* rwNoCopy = NC_ENV("NICECRASH_RWNOCOPY");
    bool rwSkip = false;
    if (rwNoCopy && !toXfb)
        for (const char* q = rwNoCopy; q && *q; q = strchr(q, ',') ? strchr(q, ',') + 1 : nullptr) rwSkip = rwSkip || atoi(q) == ew;
    if (!toXfb && !noEfbCopy && !rwSkip && !reused && xfb_active() && pw > 0 && ph > 0) {
        xfb_bind_efb(ww, wh);
        xfb_resolve((g_gx.bp[0x43] & 7) == 3);  // multisampled EFB (graphics.msaa) -> what the copy reads
        int tpf = (bp52 >> 3) & 15, real = (tpf >> 1) | ((tpf & 1) << 3);
        bool inten = (bp52 >> 15) & 1, half = (bp52 >> 9) & 1;
        bool depth = (g_gx.bp[0x43] & 7) == 3;  // PE_CONTROL pixel format Z24: a depth copy
        u32 dst = (g_gx.bp[0x4B] & 0xFFFFFF) << 5;
        int gtw = half ? ew / 2 : ew, gth = half ? eh / 2 : eh;
        // NICECRASH_RWNORAM=<width>[,<width>]: no RAM image for texture copies of these EFB widths (study switch).
        static const char* rwNoRam = NC_ENV("NICECRASH_RWNORAM");
        bool ramOff = false;
        for (const char* q = rwNoRam; q && *q; q = strchr(q, ',') ? strchr(q, ',') + 1 : nullptr) ramOff = ramOff || atoi(q) == ew;
        const bool ram = gtw > 0 && gth > 0 && dst && CopyRamWanted(clear, real, gtw, dst) && !ramOff;
        if (NC_ENV("NICECRASH_COPYLOG")) {
            static int n2;
            if (n2++ < 60) fprintf(stderr, "[copy] dst %08x real %d src %dx%d clear %d ram %d frame %d\n", dst, real, ew, eh, (int)clear, (int)ram, g_frameNo);
        }
        copyram::g_drawThread = GetCurrentThreadId();
        bool gpu = !depth && !NC_ENV("NICECRASH_COPYDUMP") &&
                   GpuCopy(g_efbCopies[dst], dst, real, inten, px0, py0, pw, ph, ww, wh, gtw, gth, ram);
        if (gpu) {
            if (NC_ENV("NICECRASH_COPYLOG") || g_frameNo == g_logFrame) {
                static int n;
                if (n++ < 40 || g_frameNo == g_logFrame)
                    fprintf(stderr, "[copy] tex %08x real %d%s%s gpu src (%d,%d %dx%d) -> %dx%d\n", dst, real,
                            inten ? " I" : "", half ? " half" : "", ex, ey, ew, eh, gtw, gth);
            }
        } else {
        std::vector<u8> rgba((size_t)pw * ph * 4);
        std::vector<float> z;
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        if (depth) {
            z.resize((size_t)pw * ph);
            glReadPixels(px0, wh - py1, pw, ph, GL_DEPTH_COMPONENT, GL_FLOAT, z.data());
        } else {
            glReadPixels(px0, wh - py1, pw, ph, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
        }
        // Convert in place to what a texture of the target format samples as; flip rows (GX row 0 = top).
        std::vector<u8> out((size_t)pw * ph * 4);
        for (int y = 0; y < ph; y++) {
            for (int x = 0; x < pw; x++) {
                size_t si = (size_t)(ph - 1 - y) * pw + x;
                u8* o = &out[((size_t)y * pw + x) * 4];
                u8 r, g, b, a;
                if (depth) {
                    u32 zv = (u32)(z[si] * 16777215.0f + 0.5f);
                    r = (u8)(zv >> 16); g = (u8)(zv >> 8); b = (u8)zv; a = 255;
                } else {
                    const u8* s = &rgba[si * 4];
                    r = s[0]; g = s[1]; b = s[2]; a = (g_gx.bp[0x43] & 7) == 1 ? s[3] : 255;  // alpha only in RGBA6
                }
                u8 i = r;
                if (inten && !depth) i = (u8)(0.257f * r + 0.504f * g + 0.098f * b + 16.0f);
                switch (real) {
                case 0: case 1: case 8: o[0] = o[1] = o[2] = o[3] = i; break;           // I4/I8/R8 (Z4/Z8/Z8M)
                case 2: case 3: o[0] = o[1] = o[2] = i; o[3] = depth ? g : a; break;    // IA4/IA8 (Z16)
                case 7: o[0] = o[1] = o[2] = o[3] = a; break;                           // A8
                case 9: o[0] = o[1] = o[2] = o[3] = g; break;                           // G8 (Z8M)
                case 10: o[0] = o[1] = o[2] = o[3] = b; break;                          // B8 (Z8L)
                case 11: o[0] = o[1] = o[2] = g; o[3] = r; break;                       // RG8 (IA8: A = R)
                case 12: o[0] = o[1] = o[2] = b; o[3] = g; break;                       // GB8
                case 4: o[0] = r; o[1] = g; o[2] = b; o[3] = 255; break;                // RGB565
                default: o[0] = r; o[1] = g; o[2] = b; o[3] = a; break;                 // RGB5A3, RGBA8
                }
            }
        }
        int tw = half ? ew / 2 : ew, th = half ? eh / 2 : eh;
        if (NC_ENV("NICECRASH_COPYDUMP")) {  // each copy target once, as build/tex/copy_<addr>_r<fmt>.bmp
            static std::unordered_map<u32, int> seen;
            if (seen[dst]++ == 30) {
                char path[128];
                CreateDirectoryA("build/tex", nullptr);
                snprintf(path, sizeof path, "build/tex/copy_%08x_r%d%s.bmp", dst, real, depth ? "z" : "");
                if (FILE* fp = fopen(path, "wb")) {
                    BITMAPFILEHEADER fh{};
                    BITMAPINFOHEADER ih{};
                    ih.biSize = sizeof ih; ih.biWidth = pw; ih.biHeight = -ph; ih.biPlanes = 1; ih.biBitCount = 32;
                    fh.bfType = 0x4D42; fh.bfOffBits = sizeof fh + sizeof ih; fh.bfSize = fh.bfOffBits + pw * ph * 4;
                    fwrite(&fh, sizeof fh, 1, fp); fwrite(&ih, sizeof ih, 1, fp);
                    for (size_t i = 0; i < out.size(); i += 4) {
                        u8 px[4] = {out[i + 2], out[i + 1], out[i], 255};
                        fwrite(px, 4, 1, fp);
                    }
                    fclose(fp);
                }
            }
        }
        EfbCopy& c = g_efbCopies[dst];
        c.serial++;
        c.written = g_frameNo;
        if (!c.id) glGenTextures(1, &c.id);
        glBindTexture(GL_TEXTURE_2D, c.id);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, pw, ph, 0, GL_RGBA, GL_UNSIGNED_BYTE, out.data());
        if (c.ifmt && c.ifmt != GL_RGBA8) SetSwizzle(GL_RGBA8);
        c.ifmt = GL_RGBA8;
        // RAM copy at EFB resolution, for the copies the game's CPU reads (CopyRamWanted: the light map).
        if (ram) {
            std::vector<u8> small((size_t)tw * th * 4);
            for (int y = 0; y < th; y++)
                for (int x = 0; x < tw; x++) {
                    int sx = (int)((x + 0.5f) * pw / tw), sy = (int)((y + 0.5f) * ph / th);
                    memcpy(&small[((size_t)y * tw + x) * 4], &out[((size_t)sy * pw + sx) * 4], 4);
                }
            if (PhysOk("copy", dst, (size_t)((tw + 7) & ~7) * ((th + 7) & ~7) * kCopyBpp[real] / 8))
                EncodeCopy((u8*)Phys(dst), real, small, tw, th, g_gx.bp[0x4D] & 0x3FF);
        }
        c.bytes = (size_t)((tw + 7) & ~7) * ((th + 7) & ~7) * kCopyBpp[real] / 8;
        if (PhysOk("copy", dst, c.bytes)) c.ramSum = Checksum(Phys(dst), c.bytes);
        if (NC_ENV("NICECRASH_COPYLOG") || g_frameNo == g_logFrame) {
            static int n;
            if (n++ < 40 || g_frameNo == g_logFrame)
                fprintf(stderr, "[copy] tex %08x real %d%s%s%s src (%d,%d %dx%d) -> %dx%d\n", dst, real, inten ? " I" : "",
                        half ? " half" : "", depth ? " Z" : "", ex, ey, ew, eh, tw, th);
        }
        }  // CPU path
        if (dst) {
            EfbCopy& c = g_efbCopies[dst];
            c.noRam = !ram;
            if (!ram) copyram::g_noRam = 1;
            copyram::Guard(dst, c.bytes, !ram);
        }
    }
    if (!toXfb && reuse::g_check) reuse::Check((g_gx.bp[0x4B] & 0xFFFFFF) << 5);
    if (toXfb) {
        // NICECRASH_FRAMETIME=1: every 120 display frames, the game's CPU-held time per frame (work, not waiting) as
        // a histogram against the 60 fps (16.7 ms) and 30 fps (33.3 ms) budgets.
        static const bool ft = NC_ENV("NICECRASH_FRAMETIME") != nullptr;
        if (ft) {
            double sdk_cpu_busy_ms();
            static double last = sdk_cpu_busy_ms(), sum;
            static int n, under16, under33, over;
            static unsigned fl, ap, dr;
            extern unsigned long long g_gxCycles;
            static unsigned long long gxc;
            static unsigned vx, vn;
            vx += g_nVtx; vn += g_nVtxNew;
            g_nVtx = g_nVtxNew = 0;
            fl += g_nFlush; ap += g_nApply; dr += g_nDraw;
            g_nFlush = g_nApply = g_nDraw = 0;
            double now = sdk_cpu_busy_ms(), d = now - last;
            last = now;
            sum += d;
            (d < 16.7 ? under16 : d < 33.3 ? under33 : over)++;
            static const bool each = NC_ENV("NICECRASH_FRAMETIME")[0] == '2';  // =2: one line per frame
            if (each) fprintf(stderr, "[ft1] retrace %u work %.1f\n", sdk_vi_retrace_count(), d);
            if (each) {  // a picture over 30 ms: its render time by part, and what was new in it
                static LARGE_INTEGER q0, f;
                static unsigned long long c0, sec0[6];
                static unsigned tex0;
                static size_t kb0;
                static unsigned long long tcWn0, tcWt0;
                LARGE_INTEGER q1;
                QueryPerformanceCounter(&q1);
                unsigned long long c1 = __builtin_ia32_rdtsc();
                if (!f.QuadPart) QueryPerformanceFrequency(&f);
                const double ms = q0.QuadPart ? (q1.QuadPart - q0.QuadPart) * 1000.0 / f.QuadPart : 0;
                if (ms > 30) {
                    const double k1 = ms / (double)(c1 - c0);
                    auto part = [&](int i) { return (g_sec[i] - (g_sec[i] >= sec0[i] ? sec0[i] : 0)) * k1; };
                    fprintf(stderr, "[ftslow] retrace %u: %.0f ms; draw calls %.0f, texture binds %.0f (%u new, %zu KB), vertices %.0f, state %.0f, copies %.0f, resolves %.0f\n",
                            sdk_vi_retrace_count(), ms, part(0), part(1), g_nTexUp - (g_nTexUp >= tex0 ? tex0 : 0),
                            (g_texUpBytes - (g_texUpBytes >= kb0 ? kb0 : 0)) / 1024, part(2), part(3), part(4), part(5));
                    if (g_nTexUp - (g_nTexUp >= tex0 ? tex0 : 0)) {
                        unsigned long long wn, wt;
                        glq::WaitTotals(&wn, &wt);
                        fprintf(stderr, "[texcost] retrace %u: %u new textures, %u levels sent; checksums %.1f ms, decode %.1f, new id and bind %.1f, "
                                "upload %.1f, mip decode %.1f, mip upload %.1f, driver mips %.1f, pack and bigger-image look-ups %.1f; "
                                "waits for the GL thread in the picture %llu, %.1f ms\n",
                                sdk_vi_retrace_count(), g_nTexUp - (g_nTexUp >= tex0 ? tex0 : 0), g_tcLevels, g_tc[0] * k1, g_tc[1] * k1,
                                g_tc[2] * k1, g_tc[3] * k1, g_tc[4] * k1, g_tc[5] * k1, g_tc[6] * k1, g_tc[7] * k1, wn - tcWn0,
                                (wt - tcWt0) * k1);
                    }
                    void sdk_prof_slow(double ms, unsigned retrace);  // sdk/prof.cpp (NICECRASH_PROFILE)
                    sdk_prof_slow(ms, sdk_vi_retrace_count());
                    QueryPerformanceCounter(&q1);  // not the time that took
                }
                q0 = q1, c0 = c1, tex0 = g_nTexUp, kb0 = g_texUpBytes;
                memset(g_tc, 0, sizeof g_tc);
                g_tcLevels = 0;
                glq::WaitTotals(&tcWn0, &tcWt0);
                memcpy(sec0, g_sec, sizeof sec0);
            }
            if (++n == 120) {
                fprintf(stderr, "[ft] per frame: %u draws, %u state applies, %u GL batches (%u of them repeats, %u vertices)\n",
                        dr / n, ap / n, fl / n, rep::g_nRepeat / n, rep::g_nRepeatV / n);
                rep::g_nRepeat = rep::g_nRepeatV = 0;
                fprintf(stderr, "[ft] rendering %.2f million CPU cycles per frame, %u vertices, %u computed\n", (g_gxCycles - gxc) / 1e6 / n, vx / n, vn / n);
                fprintf(stderr, "[ft] textures per frame: %u bound, %u checksummed (%zu KB), %u decoded+uploaded (%zu KB)\n",
                        g_nTexBind / n, g_nTexSum / n, g_texSumBytes / n / 1024, g_nTexUp / n, g_texUpBytes / n / 1024);
                g_nTexBind = g_nTexSum = g_nTexUp = 0;
                fprintf(stderr, "[ft] vertices on worker threads %u, on the render thread %u per frame\n",
                        fastv::g_nDeferred / n, fastv::g_nInline / n);
                fastv::g_nDeferred = fastv::g_nInline = 0;
                g_texSumBytes = g_texUpBytes = 0;
                vx = vn = 0;
                gxc = g_gxCycles;
                fl = ap = dr = 0;
                {
                    void rt_take_times(double*, double*, double*, double*);
                    double rb, gw, pr, mc;
                    rt_take_times(&rb, &gw, &pr, &mc);
                    fprintf(stderr, "[ft] render thread busy %.1f ms/frame; game waiting for it %.1f ms/frame; presenting %.1f ms\n",
                            rb / n, gw / n, pr / n);
                    // TSC ticks per ms, from the QPC over the same span
                    static LARGE_INTEGER q0;
                    static unsigned long long c0;
                    LARGE_INTEGER q1, f;
                    QueryPerformanceCounter(&q1);
                    QueryPerformanceFrequency(&f);
                    unsigned long long c1 = __builtin_ia32_rdtsc();
                    double perMs = q0.QuadPart ? (double)(c1 - c0) / ((q1.QuadPart - q0.QuadPart) * 1000.0 / f.QuadPart) : 2e6;
                    q0 = q1, c0 = c1;
                    double k = 1.0 / perMs / n;
                    fprintf(stderr, "[ft] render parts ms/frame: draw calls %.1f, texture binds %.1f, vertices (draw code after state) %.1f, state %.1f, copies %.1f, resolves %.1f\n",
                            g_sec[0] * k, g_sec[1] * k, g_sec[2] * k, g_sec[3] * k, g_sec[4] * k, g_sec[5] * k);
                    memset(g_sec, 0, sizeof g_sec);
                    if (fastv::vpool::g_workers > 0)
                        fprintf(stderr, "[ft] vertex workers: on records %.1f ms/frame; the render thread on records itself %.1f, waiting for the workers %.1f\n",
                                InterlockedExchange64(&fastv::vpool::g_workTsc, 0) * k, InterlockedExchange64(&fastv::vpool::g_helpTsc, 0) * k,
                                InterlockedExchange64(&fastv::vpool::g_drainWaitTsc, 0) * k);
                    void sdk_thread_meter_log();
                    sdk_thread_meter_log();
                    glq::FrameLog(n);
                    // NICECRASH_GLCALLCOST=1: what one GL call costs here whatever it does (under Wine each one
                    // crosses into the host's driver), from a query that changes nothing.
                    static int costLeft = NC_ENV("NICECRASH_GLCALLCOST") ? 3 : 0;
                    if (costLeft > 0 && g_frameNo > 3000) {
                        costLeft--;
                        LARGE_INTEGER q0, q1, q2, qf;
                        QueryPerformanceFrequency(&qf);
                        QueryPerformanceCounter(&q0);
                        unsigned on = 0;
                        for (int i = 0; i < 100000; i++) on += glIsEnabled(GL_BLEND);
                        QueryPerformanceCounter(&q1);
                        for (int i = 0; i < 100000; i++) glDepthMask(GL_TRUE), glDepthMask(GL_FALSE);
                        QueryPerformanceCounter(&q2);
                        gxr_state_dirty();
                        g_glUnknown = true;
                        fprintf(stderr, "[glcall] glIsEnabled %.0f ns a call, glDepthMask %.0f ns a call (%u)\n",
                                (double)(q1.QuadPart - q0.QuadPart) * 1e4 / qf.QuadPart, (double)(q2.QuadPart - q1.QuadPart) * 5e3 / qf.QuadPart, on);
                    }
                }
                fprintf(stderr, "[ft] retrace %u: work %.1f ms/frame; <16.7 ms %d, <33.3 ms %d, more %d\n",
                        sdk_vi_retrace_count(), sum / n, under16, under33, over);
                n = under16 = under33 = over = 0;
                sum = 0;
            }
        }
        // RAM images of GPU copies issued before the previous display copy have finished reading back by now.
        if (!g_pendingCopies.empty()) ResolveCopies(g_frameNo);
        if (xfb_active()) {  // the EFB goes to its XFB; the VI shows the one the game selects at the retrace
            xfb_bind_efb(ww, wh);
            sdk_vi_note_copy();
            // A copy of an EFB nothing was drawn into since the last copy (the host's timing gives the game the odd
            // empty frame; on the Wii they do not reach the screen) keeps the XFB's previous picture.
            if (g_drawsSinceCopy || NC_ENV("NICECRASH_EMPTYCOPIES")) {
                if (NC_ENV("NICECRASH_XFBLOG")) fprintf(stderr, "[xfb] draws in frame %u\n", g_drawsSinceCopy);
                xfb_copy(g_gx.bp[0x4B] << 5, (int)((g_gx.bp[0x4A] >> 10) & 0x3FF) + 1);
            } else if (NC_ENV("NICECRASH_XFBLOG")) {
                fprintf(stderr, "[xfb] empty copy skipped\n");
            }
            if (gxr_drawlog_on()) DrawLogFrameDone();
            if (g_drawsSinceCopy && NC_ENV("NICECRASH_COMPARE")) CompareStep(ww, wh);
            g_drawsSinceCopy = 0;
        } else {
            sdk_vi_present_now();
        }
        g_frameNo++;
        // Display boundary on the render thread. AtCopy has replayed held draws and
        // end_batch drained the vertex workers. The next set-up clears all bound units
        // before deleting the retired names, so GL cannot reuse one with a saved token.
        if (!reuse::g_cap && !g_batchValid) {
            RetireTextures();
            reuse::RetireOverwrittenCopies();
        }
        if (g_breakLog && g_frameNo % 600 == 0) BreakLogDump();
    }
    if (clear) {
        xfb_bind_efb(ww, wh);
        u32 ar = g_gx.bp[0x4F], gb = g_gx.bp[0x50], z = g_gx.bp[0x51] & 0xFFFFFF;
        // The clear covers the copied rectangle only (a texture copy in the corner keeps the rest of the EFB).
        if (pw > 0 && ph > 0) {
            glEnable(GL_SCISSOR_TEST);
            glScissor(px0, wh - py1, pw, ph);
        } else {
            glDisable(GL_SCISSOR_TEST);
        }
        glColorMask(1, 1, 1, 1);
        glDepthMask(1);
        glClearColor(((ar) & 0xFF) / 255.0f, ((gb >> 8) & 0xFF) / 255.0f, (gb & 0xFF) / 255.0f,
                     ((ar >> 8) & 0xFF) / 255.0f);
        glClearDepth(z / 16777215.0);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glDisable(GL_SCISSOR_TEST);
        gxr_state_dirty();  // masks and scissor changed under the batch state
        reuse::Cleared(toXfb, copyRect, ar, gb, z, ww, wh);
    }
}

// graphics.texture_filter = auto, the default: 16x anisotropic filtering, but 4x on Intel's built-in graphics, where 16x
// is the largest single GPU cost of a race (UHD 620 at 1080p: 46 against 51 fps) and 4x looks nearly the same. Arc has
// the power for 16x. NICECRASH_FAKE_GPU=<name>: choose as if the graphics card had this name (testing). The rule itself
// is lib/gpuclass.h's, which the launcher's Auto preset line reads too.
bool host_weak_gpu() {
    static int weak = -1;  // settled once the GL context answers
    if (weak < 0) {
        const char* ren = getenv("NICECRASH_FAKE_GPU");
        if (!ren) ren = (const char*)glGetString(GL_RENDERER);
        if (!ren) return false;
        weak = gpu::Lighter(ren);
        fprintf(stderr, "[gx] graphics card: %s (%s)\n", ren, weak ? "built-in Intel: the auto settings go lighter" : "the auto settings in full");
    }
    return weak != 0;
}
// Once the GL context is made (sdk/vi.cpp, on its thread): the name the rule above reads, kept for the in-game menu
// and written to settings.ini (graphics.detected_gpu) when it changed, so the launcher names the same graphics.
static char g_gpuName[160];
void host_note_gpu() {
    const char* ren = getenv("NICECRASH_FAKE_GPU");
    if (!ren) ren = (const char*)glGetString(GL_RENDERER);
    if (!ren) return;
    snprintf(g_gpuName, sizeof g_gpuName, "%s", ren);
    if (settings::Get("graphics.detected_gpu") != g_gpuName) Settings_Set("graphics.detected_gpu", g_gpuName);
}
const char* host_gpu_name() { return g_gpuName; }
int host_tex_filter() {
    const int tf = host_cfg().texFilter;
    if (tf != 5) return tf;
    return host_weak_gpu() ? 4 : 3;
}
