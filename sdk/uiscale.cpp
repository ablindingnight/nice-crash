// Live smoothing for the game's 2D art (graphics.ui_filter): menus, HUD, fonts, the sky and backdrop cards.
//
// The Wii's menu art was made for 640x480. Drawn into a 1080p or 4K window, GL magnifies each texel with a plain
// bilinear ramp: text and button edges go soft and stair-stepped. Here such textures are upscaled once, when they are
// uploaded, and drawn from the bigger image with mip levels (the game and the TEV programs keep using the Wii size).
//
//   smooth  bicubic (Catmull-Rom), each value kept inside its 2x2 source cell (no halos or ringing)
//   sharp   smooth, and where the source has a hard edge (text, outlines, button borders: a big step between
//           neighbouring texels) the ramp is tightened to about 2 output pixels around the cell's own midpoint, so
//           edges stay crisp at any window size. Soft gradients, glows and shading are left as smooth.
//
// When: on worker threads, after the plain texture is on screen. Done while the game waited, the first picture of a
// race took 955 ms on a fast PC (132 new textures; 179 ms without this) and menus stopped for 0.1 s (2026-12-15).
// NICECRASH_UISCALE_SYNC=1 (testing): as it was.
//
// Which textures: those the game samples without mip levels (Dolphin's "_m" is absent). In Excite Truck that is the
// 2D art (menus, HUD, fonts, icons) plus the sky and the distant hill cards; the 3D world's textures all use mips.
// Textures the game keeps rewriting (more than 3 uploads) and texture-pack replacements are left alone.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include "glq.h"  // after gl.h: the calls go through the GL thread's wrappers
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <unordered_map>
#include <vector>
#include "env.h"
#include "hostcfg.h"
#include "uiscale.h"

namespace {

struct Job {
    const u8* src;
    int w, h, k, wrapS, wrapT, mode;
    u8* dst;
    int y0, y1;  // output rows
};

inline int Wrap(int i, int n, int mode) {
    if (mode == 1) return ((i % n) + n) % n;  // repeat
    if (mode == 2) {                           // mirrored repeat
        int p = ((i % (2 * n)) + 2 * n) % (2 * n);
        return p < n ? p : 2 * n - 1 - p;
    }
    return i < 0 ? 0 : i >= n ? n - 1 : i;  // clamp
}

void CatmullRom(float f, float w[4]) {
    w[0] = f * (-0.5f + f * (1.0f - 0.5f * f));
    w[1] = 1.0f + f * f * (-2.5f + 1.5f * f);
    w[2] = f * (0.5f + f * (2.0f - 1.5f * f));
    w[3] = f * f * (-0.5f + 0.5f * f);
}

inline float SmoothStep(float a, float b, float x) {
    float t = (x - a) / (b - a);
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    return t * t * (3 - 2 * t);
}

DWORD WINAPI Run(void* p) {
    const Job& j = *(const Job*)p;
    const int k = j.k, w = j.w;
    static const float g = NC_ENV("NICECRASH_UISCALE_GAIN") ? (float)atof(NC_ENV("NICECRASH_UISCALE_GAIN")) : 0.75f;
    const float gain = g * k;  // edge ramp: one source texel becomes ~1.3 output pixels
    for (int oy = j.y0; oy < j.y1; oy++) {
        float sy = (oy + 0.5f) / k - 0.5f;
        int iy = (int)floorf(sy);
        float wy[4];
        CatmullRom(sy - iy, wy);
        int ry[4];
        for (int t = 0; t < 4; t++) ry[t] = Wrap(iy - 1 + t, j.h, j.wrapT);
        u8* out = j.dst + (size_t)oy * w * k * 4;
        for (int ox = 0; ox < w * k; ox++) {
            float sx = (ox + 0.5f) / k - 0.5f;
            int ix = (int)floorf(sx);
            float wx[4];
            CatmullRom(sx - ix, wx);
            int rx[4];
            for (int t = 0; t < 4; t++) rx[t] = Wrap(ix - 1 + t, w, j.wrapS);
            {  // four equal texels around the point: the result is kept between them, so it is that colour
                const u32* r1 = (const u32*)(j.src + (size_t)ry[1] * w * 4);
                const u32* r2 = (const u32*)(j.src + (size_t)ry[2] * w * 4);
                const u32 v = r1[rx[1]];
                if (v == r1[rx[2]] && v == r2[rx[1]] && v == r2[rx[2]]) {
                    memcpy(out + ox * 4, &v, 4);
                    continue;
                }
            }
            float acc[4] = {0, 0, 0, 0}, lo[4] = {255, 255, 255, 255}, hi[4] = {0, 0, 0, 0};
            for (int ty = 0; ty < 4; ty++) {
                const u8* row = j.src + (size_t)ry[ty] * w * 4;
                for (int tx = 0; tx < 4; tx++) {
                    const u8* px = row + rx[tx] * 4;
                    float wt = wx[tx] * wy[ty];
                    bool cell = (tx == 1 || tx == 2) && (ty == 1 || ty == 2);
                    for (int c = 0; c < 4; c++) {
                        float v = px[c];
                        acc[c] += v * wt;
                        if (cell) lo[c] = v < lo[c] ? v : lo[c], hi[c] = v > hi[c] ? v : hi[c];
                    }
                }
            }
            float s = 0;
            if (j.mode == 2) {  // hard edge in this cell: the biggest step of any channel decides, so colours stay together
                float range = 0;
                for (int c = 0; c < 4; c++) range = hi[c] - lo[c] > range ? hi[c] - lo[c] : range;
                s = SmoothStep(255 * 0.22f, 255 * 0.55f, range);
            }
            for (int c = 0; c < 4; c++) {
                float v = acc[c];
                if (s > 0) {
                    float mid = 0.5f * (lo[c] + hi[c]);
                    v += s * ((mid + (v - mid) * gain) - v);
                }
                v = v < lo[c] ? lo[c] : v > hi[c] ? hi[c] : v;
                out[ox * 4 + c] = (u8)(v + 0.5f);
            }
        }
    }
    return 0;
}

// ---- the worker threads ----
struct Item {
    unsigned long long key;
    u32 sum;
    int w, h, k, wrapS, wrapT, mode;
    std::vector<u8> rgba, dst;
    bool done = false, dead = false;  // dead: replaced by newer content, or dropped
};
typedef std::shared_ptr<Item> ItemP;
SRWLOCK g_lock = SRWLOCK_INIT;  // everything below
CONDITION_VARIABLE g_work = CONDITION_VARIABLE_INIT;
std::deque<ItemP> g_queue, g_done;  // to do; finished, oldest first (some already taken or dead)
std::unordered_map<unsigned long long, ItemP> g_items;
size_t g_doneBytes;
const size_t kDoneMax = 64u << 20;  // finished images nobody draws any more must not fill a 32-bit process

void Drop(const ItemP& it) {  // g_lock held
    if (it->done && !it->dead) g_doneBytes -= it->dst.size();
    it->dead = true;
    if (it->done) std::vector<u8>().swap(it->dst);
    auto f = g_items.find(it->key);
    if (f != g_items.end() && f->second == it) g_items.erase(f);
}

DWORD WINAPI Worker(void*) {
    for (;;) {
        AcquireSRWLockExclusive(&g_lock);
        while (g_queue.empty()) SleepConditionVariableSRW(&g_work, &g_lock, INFINITE, 0);
        ItemP it = g_queue.front();
        g_queue.pop_front();
        const bool dead = it->dead;
        ReleaseSRWLockExclusive(&g_lock);
        if (dead) continue;
        std::vector<u8> dst((size_t)it->w * it->k * it->h * it->k * 4);
        Job j = {it->rgba.data(), it->w, it->h, it->k, it->wrapS, it->wrapT, it->mode, dst.data(), 0, it->h * it->k};
        Run(&j);
        AcquireSRWLockExclusive(&g_lock);
        std::vector<u8>().swap(it->rgba);
        if (!it->dead) {
            it->dst.swap(dst);
            it->done = true;
            g_doneBytes += it->dst.size();
            g_done.push_back(it);
            while (g_doneBytes > kDoneMax && g_done.size() > 1) {
                Drop(g_done.front());
                g_done.pop_front();
            }
        }
        ReleaseSRWLockExclusive(&g_lock);
    }
}

void Queue(ItemP it) {
    static bool started;
    if (!started) {
        started = true;
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        int n = (int)si.dwNumberOfProcessors / 2;
        n = n < 1 ? 1 : n > 6 ? 6 : n;
        for (int i = 0; i < n; i++)
            if (HANDLE h = CreateThread(nullptr, 256 << 10, Worker, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr)) {
                SetThreadPriority(h, THREAD_PRIORITY_BELOW_NORMAL);  // the game and its sound come first
                CloseHandle(h);
            }
    }
    AcquireSRWLockExclusive(&g_lock);
    auto f = g_items.find(it->key);
    if (f != g_items.end()) Drop(ItemP(f->second));
    g_items[it->key] = it;
    g_queue.push_back(it);
    ReleaseSRWLockExclusive(&g_lock);
    WakeConditionVariable(&g_work);
}

// The image, with mip levels, into the bound texture.
void Upload(const u8* px, int W, int H) {
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    typedef void(APIENTRY * GenMip_t)(GLenum);
    static GenMip_t genMip = (GenMip_t)(void*)wglGetProcAddress("glGenerateMipmap");
    if (genMip) genMip(GL_TEXTURE_2D);
    static const float bias = NC_ENV("NICECRASH_UISCALE_BIAS") ? (float)atof(NC_ENV("NICECRASH_UISCALE_BIAS")) : -0.5f;
    // The bigger image is drawn smaller than itself at 1080p (a 4x upscale shown at 2.25x): favour its sharpest level.
    if (bias) glTexParameterf(GL_TEXTURE_2D, 0x8501 /* GL_TEXTURE_LOD_BIAS */, bias);
}

}  // namespace

bool uiscale_upload(const std::vector<u8>& rgba, int w, int h, u32 mode0, int fmt, unsigned long long key, u32 sum,
                    bool* pending) {
    *pending = false;
    int mode = host_cfg().uiFilter;
    if (mode == 0) return false;
    if ((mode0 >> 5) & 3) return false;     // the game uses mip levels: 3D world texture
    if (!((mode0 >> 4) & 1)) return false;  // magnified with nearest on purpose
    int big = w > h ? w : h;
    // Small art is usually drawn bigger than it is (upscaled); big atlases (the 1024-pixel menu fonts) are drawn
    // smaller (~0.45x at 1080p): those only get mip levels and the LOD bias, which is what they need.
    int k = big <= 256 ? 4 : big <= 512 ? 2 : 1;
    if (big > 2048 || w < 4 || h < 4 || rgba.size() < (size_t)w * h * 4) return false;
    static const bool log = NC_ENV("NICECRASH_UISCALE_LOG") != nullptr;
    if (log) fprintf(stderr, "[uiscale] %dx%d fmt %d -> %dx%d\n", w, h, fmt, w * k, h * k);
    if (k == 1) {
        Upload(rgba.data(), w, h);
        return true;
    }
    static const GLint wrapM[4] = {0, 1, 2, 1};
    ItemP it = std::make_shared<Item>();
    it->key = key, it->sum = sum, it->w = w, it->h = h, it->k = k, it->mode = mode;
    it->wrapS = wrapM[mode0 & 3], it->wrapT = wrapM[(mode0 >> 2) & 3];
    static const bool sync = NC_ENV("NICECRASH_UISCALE_SYNC") != nullptr;
    if (sync) {
        it->dst.resize((size_t)w * k * h * k * 4);
        Job j = {rgba.data(), w, h, k, it->wrapS, it->wrapT, mode, it->dst.data(), 0, h * k};
        Run(&j);
        Upload(it->dst.data(), w * k, h * k);
        return true;
    }
    it->rgba = rgba;
    Queue(it);
    *pending = true;
    return false;
}

void uiscale_forget(unsigned long long key) {
    AcquireSRWLockExclusive(&g_lock);
    auto f = g_items.find(key);
    if (f != g_items.end()) Drop(ItemP(f->second));  // workers can still hold their own reference
    ReleaseSRWLockExclusive(&g_lock);
}

int uiscale_take(unsigned long long key, u32 sum, int frame) {
    // At most 8 MB a picture (an upload of 4 MB takes 1-2 ms), so many finished at once don't hold one picture up.
    static int at = -1;
    static size_t bytes;
    if (at != frame) at = frame, bytes = 0;
    if (bytes >= (8u << 20)) return 0;
    std::vector<u8> px;
    int W, H;
    AcquireSRWLockExclusive(&g_lock);
    auto f = g_items.find(key);
    if (f == g_items.end() || f->second->sum != sum) {
        ReleaseSRWLockExclusive(&g_lock);
        return -1;
    }
    ItemP it = f->second;
    if (!it->done) {
        ReleaseSRWLockExclusive(&g_lock);
        return 0;
    }
    W = it->w * it->k, H = it->h * it->k;
    g_doneBytes -= it->dst.size();
    px.swap(it->dst);
    it->dead = true;
    g_items.erase(f);
    while (!g_done.empty() && g_done.front()->dead) g_done.pop_front();
    ReleaseSRWLockExclusive(&g_lock);
    bytes += px.size();
    Upload(px.data(), W, H);
    return 1;
}
