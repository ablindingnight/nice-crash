// Texture packs: replacement textures by content, in Dolphin's custom-texture naming, so packs and tools made for
// Dolphin work unchanged (and "Enhance my game" can make its own).
//
//   name = tex1_<w>x<h>[_m]_<XXH64 of the level-0 data>[_<XXH64 of the palette entries used>]_<GX format>
//   (Dolphin VideoCommon/TextureInfo.cpp CalculateTextureName: the data hashed is the texture's size rounded up
//   to whole blocks; "_m" when the sampler uses mip levels; for C4/C8/C14X2 the palette range min..max index).
//
// * Loading (graphics.enhanced_assets on): every .png under %LOCALAPPDATA%\NiceCrash\textures\REXE01\ (any
//   subfolders, as Dolphin's Load\Textures\REXE01) is indexed by file name. A texture whose name matches is
//   uploaded from that image at the image's own size (4K is fine) with mip levels; the game and the shaders keep
//   using the Wii size (the TEV programs read sizes from the BP registers). Palette wildcards ("_$_") match too.
// * Dumping (NICECRASH_TEXPACK_DUMP=1): each texture the game uses is written once as
//   %LOCALAPPDATA%\NiceCrash\dump\textures\REXE01\<name>.png, the starting point for a pack.
// EFB copies (reflections, shadows, the sky map) are never replaced or dumped: they are drawn every frame.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include "glq.h"  // after gl.h: the calls go through the GL thread's wrappers
#include <wincodec.h>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <utility>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "env.h"
#include "portconfig.h"
#include "sdk.h"
#include "settings.h"
#include "texpack.h"

namespace {

// ---- XXH64 (the public xxHash algorithm, seed 0 as Dolphin uses it) ----
const u64 P1 = 0x9E3779B185EBCA87ull, P2 = 0xC2B2AE3D27D4EB4Full, P3 = 0x165667B19E3779F9ull,
          P4 = 0x85EBCA77C2B2AE63ull, P5 = 0x27D4EB2F165667C5ull;
inline u64 Rotl(u64 x, int r) { return (x << r) | (x >> (64 - r)); }
inline u64 Read64(const u8* p) { u64 v; memcpy(&v, p, 8); return v; }  // little-endian host
inline u32 Read32(const u8* p) { u32 v; memcpy(&v, p, 4); return v; }
inline u64 Round(u64 acc, u64 in) { return Rotl(acc + in * P2, 31) * P1; }
inline u64 Merge(u64 acc, u64 v) { return (acc ^ Round(0, v)) * P1 + P4; }

u64 XXH64(const u8* p, size_t len, u64 seed) {
    const u8* end = p + len;
    u64 h;
    if (len >= 32) {
        u64 v1 = seed + P1 + P2, v2 = seed + P2, v3 = seed, v4 = seed - P1;
        const u8* limit = end - 32;
        do {
            v1 = Round(v1, Read64(p));
            v2 = Round(v2, Read64(p + 8));
            v3 = Round(v3, Read64(p + 16));
            v4 = Round(v4, Read64(p + 24));
            p += 32;
        } while (p <= limit);
        h = Rotl(v1, 1) + Rotl(v2, 7) + Rotl(v3, 12) + Rotl(v4, 18);
        h = Merge(h, v1);
        h = Merge(h, v2);
        h = Merge(h, v3);
        h = Merge(h, v4);
    } else {
        h = seed + P5;
    }
    h += (u64)len;
    while (p + 8 <= end) {
        h ^= Round(0, Read64(p));
        h = Rotl(h, 27) * P1 + P4;
        p += 8;
    }
    if (p + 4 <= end) {
        h ^= (u64)Read32(p) * P1;
        h = Rotl(h, 23) * P2 + P3;
        p += 4;
    }
    while (p < end) {
        h ^= (u64)*p++ * P5;
        h = Rotl(h, 11) * P1;
    }
    h ^= h >> 33;
    h *= P2;
    h ^= h >> 29;
    h *= P3;
    h ^= h >> 32;
    return h;
}

bool SelfTest() {  // known XXH64 values (seed 0)
    return XXH64((const u8*)"", 0, 0) == 0xEF46DB3751D8E999ull && XXH64((const u8*)"abc", 3, 0) == 0x44BC2CF5AD770999ull;
}

std::string Lower(std::string s) {
    for (char& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

// ---- the pack index ----
std::unordered_map<std::string, std::string> g_index;  // lower-case name without .png -> path
bool g_indexed, g_loading;

void Scan(const std::string& dir) {
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((dir + "\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        std::string n = fd.cFileName;
        if (n == "." || n == "..") continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            Scan(dir + "\\" + n);
        } else if (n.size() > 4 && Lower(n.substr(n.size() - 4)) == ".png") {
            g_index[Lower(n.substr(0, n.size() - 4))] = dir + "\\" + n;
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

void Index() {
    if (g_indexed) return;
    g_indexed = true;
    g_loading = Settings_GetInt("graphics.enhanced_assets") != 0;
    if (!g_loading) return;
    std::string dir = Settings_FindData("\\textures\\REXE01");
    Scan(dir);
    if (!SelfTest()) {
        fprintf(stderr, "[texpack] XXH64 self-test failed: texture packs off\n");
        g_index.clear();
    }
    if (!g_index.empty()) fprintf(stderr, "[texpack] %zu replacement textures in %s\n", g_index.size(), dir.c_str());
}

IWICImagingFactory* Wic() {
    static IWICImagingFactory* f;
    static bool tried;
    if (!tried) {
        tried = true;
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory,
                                    (void**)&f)))
            f = nullptr;
    }
    return f;
}

// Scan and the dump folder use Win32 A paths. Screenshots arrive explicitly encoded as UTF-8.
std::wstring Wide(const std::string& s, UINT page) {
    std::wstring w(s.size() + 1, L'\0');
    int n = MultiByteToWideChar(page, 0, s.c_str(), -1, &w[0], (int)w.size());
    w.resize(n > 0 ? n - 1 : 0);
    return w;
}

// The game is a 32-bit program and the Wii's memory takes a fixed part of its 4 GB, so texture packs must not grow
// without bound (review finding 14): images larger than kMaxSide on a side are halved until they fit (the game never
// shows a texture that large anyway), and an image is only decoded if the memory for it can be had; otherwise the
// game's own texture stays.
const u32 kMaxSide = 4096;

bool HaveRoom(size_t bytes) {
    void* p = VirtualAlloc(nullptr, bytes, MEM_RESERVE, PAGE_NOACCESS);
    if (!p) return false;
    VirtualFree(p, 0, MEM_RELEASE);
    return true;
}

bool LoadPng(const std::string& path, std::vector<u8>& rgba, u32* w, u32* h) {
    IWICImagingFactory* f = Wic();
    if (!f) return false;
    IWICBitmapDecoder* dec = nullptr;
    if (FAILED(f->CreateDecoderFromFilename(Wide(path, CP_ACP).c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand,
                                            &dec)))
        return false;
    IWICBitmapFrameDecode* fr = nullptr;
    IWICBitmapScaler* sc = nullptr;
    IWICFormatConverter* cv = nullptr;
    bool ok = SUCCEEDED(dec->GetFrame(0, &fr)) && SUCCEEDED(fr->GetSize(w, h));
    IWICBitmapSource* src = fr;
    if (ok && (*w > kMaxSide || *h > kMaxSide)) {
        u32 sw = *w, sh = *h;
        while (sw > kMaxSide || sh > kMaxSide) sw = sw > 1 ? sw / 2 : 1, sh = sh > 1 ? sh / 2 : 1;
        ok = SUCCEEDED(f->CreateBitmapScaler(&sc)) && SUCCEEDED(sc->Initialize(fr, sw, sh, WICBitmapInterpolationModeFant));
        static int told;
        if (ok && told++ < 5) fprintf(stderr, "[texpack] %s is %ux%u: used at %ux%u\n", path.c_str(), *w, *h, sw, sh);
        *w = sw, *h = sh;
        src = sc;
    }
    ok = ok && SUCCEEDED(f->CreateFormatConverter(&cv)) &&
         SUCCEEDED(cv->Initialize(src, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0,
                                  WICBitmapPaletteTypeCustom));
    size_t bytes = (size_t)*w * *h * 4;
    if (ok && !HaveRoom(bytes * 3)) {  // the pixels, the driver's copy and room to spare
        static int told;
        if (told++ < 5) fprintf(stderr, "[texpack] out of memory for %s (%ux%u): the game's own texture stays\n",
                                path.c_str(), *w, *h);
        ok = false;
    }
    if (ok) {
        rgba.resize(bytes);
        ok = SUCCEEDED(cv->CopyPixels(nullptr, *w * 4, (UINT)rgba.size(), rgba.data()));
    }
    if (cv) cv->Release();
    if (sc) sc->Release();
    if (fr) fr->Release();
    dec->Release();
    return ok;
}

bool SavePng(const std::wstring& path, const std::vector<u8>& rgba, u32 w, u32 h) {
    IWICImagingFactory* f = Wic();
    if (!f) return false;
    IWICStream* st = nullptr;
    IWICBitmapEncoder* enc = nullptr;
    IWICBitmapFrameEncode* fr = nullptr;
    bool ok = SUCCEEDED(f->CreateStream(&st)) &&
              SUCCEEDED(st->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
              SUCCEEDED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
              SUCCEEDED(enc->Initialize(st, WICBitmapEncoderNoCache)) &&
              SUCCEEDED(enc->CreateNewFrame(&fr, nullptr)) && SUCCEEDED(fr->Initialize(nullptr)) &&
              SUCCEEDED(fr->SetSize(w, h));
    std::vector<u8> bgra(rgba);  // the PNG encoder takes BGRA
    for (size_t i = 0; i + 3 < bgra.size(); i += 4) std::swap(bgra[i], bgra[i + 2]);
    if (ok) {
        WICPixelFormatGUID pf = GUID_WICPixelFormat32bppBGRA;
        ok = SUCCEEDED(fr->SetPixelFormat(&pf)) && IsEqualGUID(pf, GUID_WICPixelFormat32bppBGRA) &&
             SUCCEEDED(fr->WritePixels(h, w * 4, (UINT)bgra.size(), bgra.data())) &&
             SUCCEEDED(fr->Commit()) && SUCCEEDED(enc->Commit());
    }
    if (fr) fr->Release();
    if (enc) enc->Release();
    if (st) st->Release();
    return ok;
}

}  // namespace

bool host_save_png(const char* path, const u8* rgba, int w, int h) {
    std::vector<u8> v(rgba, rgba + (size_t)w * h * 4);
    return SavePng(Wide(path, CP_UTF8), v, (u32)w, (u32)h);
}

std::string texpack_name(int fmt, int w, int h, bool mips, const u8* data, size_t bytes, const u8* tlut) {
    // The palette range the texture's indices use (Dolphin hashes only that much of the TLUT).
    size_t pal = fmt == 8 ? 16 * 2 : fmt == 9 ? 256 * 2 : fmt == 10 ? 16384 * 2 : 0;
    u32 lo = 0xFFFF, hi = 0;
    if (pal == 32)
        for (size_t i = 0; i < bytes; i++) {
            u32 a = data[i] & 15, b = data[i] >> 4;
            lo = a < lo ? a : lo, lo = b < lo ? b : lo, hi = a > hi ? a : hi, hi = b > hi ? b : hi;
        }
    else if (pal == 512)
        for (size_t i = 0; i < bytes; i++) lo = data[i] < lo ? data[i] : lo, hi = data[i] > hi ? data[i] : hi;
    else if (pal)  // C14X2: Dolphin byte-swaps each byte as a 16-bit value (swap16 of one byte), kept as written
        for (size_t i = 0; i < bytes; i += 2) {
            u32 v = (u32)((u16)data[i] << 8) & 0x3FFF;
            lo = v < lo ? v : lo, hi = v > hi ? v : hi;
        }
    char b[96];
    int n = snprintf(b, sizeof b, "tex1_%dx%d%s_%016llx", w, h, mips ? "_m" : "",
                     (unsigned long long)XXH64(data, bytes, 0));
    if (pal && tlut && hi >= lo)
        n += snprintf(b + n, sizeof b - n, "_%016llx", (unsigned long long)XXH64(tlut + 2 * lo, 2 * (hi + 1 - lo), 0));
    snprintf(b + n, sizeof b - n, "_%d", fmt);
    return b;
}

bool texpack_active() {
    Index();
    static const bool dump = NC_ENV("NICECRASH_TEXPACK_DUMP") != nullptr;
    return !g_index.empty() || dump;
}

// The images are read and unpacked on worker threads and uploaded a few rows at a time: a 2048 x 2048 one takes 50-150 ms
// to unpack, and a race start brings dozens at once (the picture stood still for 3.7 s on the Intel laptop, and for
// 0.2-0.4 s in mid-race; 2026-12-15). Until its image is complete a texture shows the game's own picture.
// NICECRASH_TEXPACK_SYNC=1 (testing): all at once, as it was.
namespace {

struct Pack {
    unsigned long long key;
    u32 sum;
    std::string name, path;
    int seen;  // display frame it was last asked for
    bool dead = false, done = false, failed = false;
    std::vector<u8> px;
    u32 w = 0, h = 0, row = 0;  // rows uploaded so far
    GLuint id = 0;
};
typedef std::shared_ptr<Pack> PackP;
SRWLOCK g_lock = SRWLOCK_INIT;
CONDITION_VARIABLE g_work = CONDITION_VARIABLE_INIT;
std::deque<PackP> g_queue;
std::unordered_map<unsigned long long, PackP> g_packs;  // every one queued, being made or not uploaded yet
size_t g_held;  // bytes of finished images waiting for their upload
int g_now;      // display frame of the last call
const size_t kHeld = 96u << 20;        // the workers wait above this (the game is a 32-bit program)
// Bytes uploaded a picture. With 4 workers and 6 MB the laptop's first seconds of a race had 45 pictures over 30 ms; with
// 2 and 2 MB they have 13, and the images are complete no later.
const size_t kPerPicture = 2u << 20;
const int kStale = 180;                // pictures without a draw of it: not worth its memory

void Forget(const PackP& p) {  // under g_lock; its GL texture is the render thread's to delete
    p->dead = true;
    if (p->done) g_held -= p->px.size();
    std::vector<u8>().swap(p->px);
}

DWORD WINAPI PackWorker(void*) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    for (;;) {
        AcquireSRWLockExclusive(&g_lock);
        while (g_queue.empty() || g_held > kHeld) {
            if (g_held > kHeld)
                for (auto& kv : g_packs)
                    if (kv.second->done && !kv.second->dead && g_now - kv.second->seen > kStale) Forget(kv.second);
            SleepConditionVariableSRW(&g_work, &g_lock, g_held > kHeld ? 20 : INFINITE, 0);
        }
        PackP p = g_queue.front();
        g_queue.pop_front();
        if (!p->dead && g_now - p->seen > kStale) Forget(p);
        const bool dead = p->dead;
        ReleaseSRWLockExclusive(&g_lock);
        if (dead) continue;
        std::vector<u8> px;
        u32 w = 0, h = 0;
        const bool ok = LoadPng(p->path, px, &w, &h);
        AcquireSRWLockExclusive(&g_lock);
        if (!p->dead) {
            p->failed = !ok;
            p->px.swap(px);
            p->w = w, p->h = h;
            p->done = true;
            g_held += p->px.size();
        }
        ReleaseSRWLockExclusive(&g_lock);
    }
}

void StartWorkers() {
    static bool started;
    if (started) return;
    started = true;
    Wic();  // made once, here
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    int n = (int)si.dwNumberOfProcessors / 2;
    n = n < 1 ? 1 : n > 2 ? 2 : n;
    for (int i = 0; i < n; i++)
        if (HANDLE h = CreateThread(nullptr, 512 << 10, PackWorker, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr)) {
            SetThreadPriority(h, THREAD_PRIORITY_BELOW_NORMAL);  // the game and its sound come first
            CloseHandle(h);
        }
}

const std::string* Find(const std::string& name, int fmt, std::string* key) {
    Index();
    if (g_index.empty()) return nullptr;
    *key = Lower(name);
    auto it = g_index.find(*key);
    if (it == g_index.end() && fmt >= 8 && fmt <= 10) {  // palette wildcard: tex1_WxH_hash_$_fmt
        size_t last = key->rfind('_'), prev = key->rfind('_', last - 1);
        if (prev != std::string::npos && last - prev == 17)
            it = g_index.find(key->substr(0, prev) + "_$" + key->substr(last));
    }
    if (it == g_index.end()) return nullptr;
    *key = it->first;
    return &it->second;
}

// Storage for a w x h image in the bound texture; false when the driver is out of room (no more replacements then).
bool Reserve(u32 w, u32 h, const u8* px) {
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    while (glGetError() != GL_NO_ERROR) {
    }
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    if (glGetError() != GL_OUT_OF_MEMORY) return true;
    fprintf(stderr, "[texpack] the graphics driver is out of memory: texture pack off for this run\n");
    g_index.clear();
    return false;
}

void Finish(const std::string& key, u32 w, u32 h) {
    typedef void(APIENTRY * GenMip_t)(GLenum);
    static GenMip_t genMip = (GenMip_t)(void*)wglGetProcAddress("glGenerateMipmap");
    if (genMip) genMip(GL_TEXTURE_2D);
    // 2D art (no "_m": menus, HUD, fonts) is often drawn smaller than an enhanced image: favour the sharpest mip.
    if (key.find("_m_") == std::string::npos) glTexParameterf(GL_TEXTURE_2D, 0x8501 /* GL_TEXTURE_LOD_BIAS */, -0.5f);
    static int told;
    if (told++ < 20) fprintf(stderr, "[texpack] %s -> %ux%u\n", key.c_str(), w, h);
}

}  // namespace

int texpack_replace(const std::string& name, int fmt, unsigned long long id, u32 sum, int frame) {
    std::string key;
    const std::string* path = Find(name, fmt, &key);
    if (!path) return 0;
    static const bool sync = NC_ENV("NICECRASH_TEXPACK_SYNC") != nullptr;
    if (!sync) {
        StartWorkers();
        PackP p = std::make_shared<Pack>();
        p->key = id, p->sum = sum, p->name = key, p->path = *path, p->seen = frame;
        AcquireSRWLockExclusive(&g_lock);
        g_now = frame;
        PackP& at = g_packs[id];
        const GLuint old = at ? at->id : 0;
        if (at && !at->dead) Forget(at);
        at = p;
        g_queue.push_back(p);
        ReleaseSRWLockExclusive(&g_lock);
        if (old) glDeleteTextures(1, &old);
        WakeConditionVariable(&g_work);
        return -1;
    }
    std::vector<u8> rgba;
    u32 w = 0, h = 0;
    if (!LoadPng(*path, rgba, &w, &h)) {
        fprintf(stderr, "[texpack] cannot read %s\n", path->c_str());
        g_index.erase(key);
        return 0;
    }
    if (!Reserve(w, h, rgba.data())) return 0;
    Finish(key, w, h);
    return 1;
}

void texpack_forget(unsigned long long id) {
    GLuint partial = 0;
    AcquireSRWLockExclusive(&g_lock);
    auto f = g_packs.find(id);
    if (f != g_packs.end()) {
        PackP p = f->second;
        if (!p->dead) Forget(p);
        partial = p->id;
        p->id = 0;
        g_packs.erase(f);
        WakeConditionVariable(&g_work);
    }
    ReleaseSRWLockExclusive(&g_lock);
    if (partial) glDeleteTextures(1, &partial);
}

int texpack_take(unsigned long long id, u32 sum, int frame, unsigned* tex) {
    static int at = -1;
    static size_t bytes;
    if (at != frame) at = frame, bytes = 0;
    AcquireSRWLockExclusive(&g_lock);
    g_now = frame;
    auto f = g_packs.find(id);
    PackP p = f == g_packs.end() ? nullptr : f->second;
    if (p) p->seen = frame;
    const bool gone = !p || p->dead || p->sum != sum, ready = !gone && p->done;
    ReleaseSRWLockExclusive(&g_lock);
    if (!gone && !ready) return 0;
    bool bad = gone;
    if (ready && p->failed) {
        fprintf(stderr, "[texpack] cannot read %s\n", p->path.c_str());
        g_index.erase(p->name);
        bad = true;
    }
    // Finished: its pixels are this thread's now, but for a worker dropping it as stale (`seen` was just set).
    if (!bad && bytes < kPerPicture) {
        if (!p->id) {
            glGenTextures(1, &p->id);
            glBindTexture(GL_TEXTURE_2D, p->id);
            bad = !Reserve(p->w, p->h, nullptr);
        } else {
            glBindTexture(GL_TEXTURE_2D, p->id);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        }
        const size_t line = (size_t)p->w * 4;
        u32 rows = (u32)((kPerPicture - bytes + line - 1) / line);
        if (rows > p->h - p->row) rows = p->h - p->row;
        if (!bad) {
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, p->row, p->w, rows, GL_RGBA, GL_UNSIGNED_BYTE, p->px.data() + line * p->row);
            p->row += rows;
            bytes += line * rows;
        }
    }
    if (!bad && p->row < p->h) return 0;
    GLuint left = 0;
    AcquireSRWLockExclusive(&g_lock);
    if (p && !p->dead) Forget(p);
    if (p) {
        left = p->id;
        p->id = 0;
        g_packs.erase(id);
    }
    ReleaseSRWLockExclusive(&g_lock);
    WakeConditionVariable(&g_work);
    if (bad) {
        if (left) glDeleteTextures(1, &left);
        return -1;
    }
    Finish(p->name, p->w, p->h);
    *tex = left;
    return 1;
}

void texpack_dump(const std::string& name, const std::vector<u8>& rgba, int w, int h) {
    static const bool dump = NC_ENV("NICECRASH_TEXPACK_DUMP") != nullptr;
    if (!dump) return;
    static std::unordered_set<std::string> done;
    if (!done.insert(name).second) return;
    static std::string dir;
    if (dir.empty()) {
        std::string base = Settings_DataDir();
        for (const char* sub : {"\\dump", "\\textures", "\\REXE01"}) {  // each level appended in turn
            base += sub;
            CreateDirectoryA(base.c_str(), nullptr);
        }
        dir = base;
    }
    std::string path = dir + "\\" + name + ".png";
    if (GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES) return;
    if (!SavePng(Wide(path, CP_ACP), rgba, (u32)w, (u32)h))
        fprintf(stderr, "[texpack] cannot write %s\n", path.c_str());
    else if (done.size() % 100 == 0) fprintf(stderr, "[texpack] dumped %zu textures\n", done.size());
}
