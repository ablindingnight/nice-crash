// Host SDK: OS (init, arenas, reports, panics, time, caches). Replaces the Revolution SDK's OS library.
// Memory comes from runtime/wiimem.cpp, which maps MEM1/MEM2 at their real Wii addresses.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "../runtime/wiimem.h"
#include "hostcfg.h"
#include "sdk.h"

// Arena bounds as the game sees them. MEM1's first 16 KB hold the OS globals (as on the Wii); the DOL and its
// BSS do not live in MEM1 on the host, so nearly all of MEM1 is free. MEM2's top 0x00C20000 bytes belong to
// IOS on retail (arena hi 0x933E0000); we keep that limit so the game sees retail-sized arenas.
static void* s_mem1Lo = (void*)(uintptr_t)0x80570000u;  // above the DOL image (bss ends 0x80565240), as on retail
static void* s_mem1Hi = (void*)(uintptr_t)(WII_MEM1_BASE + WII_MEM1_SIZE);
static void* s_mem2Lo = (void*)(uintptr_t)(WII_MEM2_BASE + 0x800);
static void* s_mem2Hi = (void*)(uintptr_t)(WII_MEM2_BASE + 0x033E0000);

// patches/texcache-size: the model textures' full-size levels (game/texture.cpp TexCache). The game streams them into
// 1.5 MB inside its MEM2 arena, sized for the Wii's 480 lines: at 1080 or 4K the truck and the course objects stay at
// half size where the picture has the pixels for the full one. With graphics.texture_cache = auto the cache gets the
// 12 MB above the arena instead: on a Wii IOS keeps them, and nothing of the port uses them. The game still takes its
// own 1.5 MB block, so its arena is laid out as before. Tests: NICECRASH_MIP0HEAP=<KB> (1 to 12288) sizes the heap,
// NICECRASH_MIP0SCALE=<k> fixes the measure.
static int g_mip0Mode = -1;  // 0 the game's, 1 the bigger heap: decided once, when the game makes its cache
extern "C" void* port_mip0_heap(int32_t* bytes) {
    const uint32_t lo = WII_MEM2_BASE + 0x033E0000u, room = 0x00C00000u;  // the arena's top on a retail Wii; 12 MB
    static_assert(0x033E0000u + 0x00C00000u <= WII_MEM2_SIZE, "the heap must fit in MEM2");
    g_mip0Mode = host_cfg().texCache != 0;
    if (!g_mip0Mode) {
        fprintf(stderr, "[texcache] full-size model textures: the game's 1500 KB\n");
        return nullptr;
    }
    uint32_t size = room;
    if (const char* v = getenv("NICECRASH_MIP0HEAP"))
        if (*v) {
            const long kb = atol(v);
            if (kb > 0 && kb < (long)(room / 1024)) size = (uint32_t)kb * 1024 & ~0x7Fu;  // (no kb * 1024: long is 32 bits)
        }
    *bytes = (int32_t)size;
    fprintf(stderr, "[texcache] full-size model textures: %u KB at %08x\n", size / 1024, lo);
    return (void*)(uintptr_t)lo;
}
extern "C" int sdk_vi_lines3d();  // sdk/vi.cpp: the 3D's height in pixels as last drawn
// The measure: the game weighs a texture's size on screen against its own view of 448 lines (game/texture.cpp
// SetTextureSizeScale). Drawn at k times those lines a texel covers 1/k as many pixels, so the full level is wanted
// as soon as the picture would show it. 1 with the game's own heap: its measure and its 1.5 MB belong together.
extern "C" float port_mip0_scale(void) {
    static float fixed = -1.0f;
    if (fixed < 0.0f) {
        const char* v = getenv("NICECRASH_MIP0SCALE");
        fixed = v && *v ? (float)atof(v) : 0.0f;
        if (!(fixed > 0.0f)) fixed = 0.0f;
    }
    if (fixed > 0.0f) return fixed;
    if (g_mip0Mode != 1) return 1.0f;
    const float k = sdk_vi_lines3d() / 448.0f;
    return k < 1.0f ? 1.0f : k > 8.0f ? 8.0f : k;
}

void sdk_prof_thread(const char* name);  // sdk/prof.cpp: NICECRASH_PROFILE
void sdk_thread_meter(const char* name);  // sdk/prof.cpp: NICECRASH_THREADLOG

extern "C" {

void OSReport(const char* fmt, ...);
void PPCHalt(void);

void OSInit(void) {
    sdk_log("OSInit");
    sdk_prof_thread("game");
    sdk_thread_meter("game");
    if (getenv("NICECRASH_HALTTEST")) {  // test: a report, then the halt path (see PPCHalt)
        OSReport("halt test: line %d\n", 1);
        OSReport("halt test: %s\n", "the reason would be here");
        PPCHalt();
    }
}

void* OSGetMEM1ArenaLo(void) { return s_mem1Lo; }
void* OSGetMEM1ArenaHi(void) { return s_mem1Hi; }
void* OSGetMEM2ArenaLo(void) { return s_mem2Lo; }
void* OSGetMEM2ArenaHi(void) { return s_mem2Hi; }
void OSSetMEM1ArenaLo(void* p) { s_mem1Lo = p; }
void OSSetMEM1ArenaHi(void* p) { s_mem1Hi = p; }
void OSSetMEM2ArenaLo(void* p) { s_mem2Lo = p; }
void OSSetMEM2ArenaHi(void* p) { s_mem2Hi = p; }
void* OSGetArenaLo(void) { return s_mem1Lo; }
void* OSGetArenaHi(void) { return s_mem1Hi; }
void OSSetArenaLo(void* p) { s_mem1Lo = p; }
void OSSetArenaHi(void* p) { s_mem1Hi = p; }

// The last few KB of OSReport text, kept so a halt can say why: the game's reports go to stdout, which the launcher's
// log doesn't keep (issue 2: a HOME-menu library check stopped the game and its message was lost).
static char s_tail[4096];
static size_t s_tailPos;  // total bytes written; the ring holds the last sizeof s_tail
static SRWLOCK s_tailLock = SRWLOCK_INIT;

static void TailAdd(const char* fmt, va_list ap) {
    char b[1024];
    int n = vsnprintf(b, sizeof b, fmt, ap);
    if (n <= 0) return;
    if (n >= (int)sizeof b) n = sizeof b - 1;
    AcquireSRWLockExclusive(&s_tailLock);
    for (int i = 0; i < n; i++) s_tail[s_tailPos++ % sizeof s_tail] = b[i];
    ReleaseSRWLockExclusive(&s_tailLock);
}

void OSVReport(const char* fmt, va_list ap);

// The game's checksum (crc.cpp ComputeCrc32, patches/results-hitch.patch.txt) from its own table, eight bytes a step.
// The game's loop is crc = (crc << 8 | byte) ^ table[crc >> 24]; with F(c) = (c << 8) ^ table[c >> 24] and a table
// that is linear (T[a ^ b] = T[a] ^ T[b], true of every CRC table and checked below), eight of those steps are
//   crc = F^8(crc) ^ F^4(word1) ^ word2
// and F^4, F^8 of a word are four lookups each in tables made from the game's one. A table that is not linear, or
// NICECRASH_CRC=slow (testing), gives the game's own loop; NICECRASH_CRC=check runs both and stops on a difference.
extern "C" u32 port_crc_feed(u32 crc, const u8* p, s32 len, const u32* table) {
    static u32 U[8][256];
    static const u32* built;
    static int mode = -1;  // 0 slow, 1 fast, 2 both
    if (mode < 0) {
        const char* e = getenv("NICECRASH_CRC");
        mode = e && !strcmp(e, "slow") ? 0 : e && !strcmp(e, "check") ? 2 : 1;
    }
    if (built != table && mode) {
        bool linear = table[0] == 0;
        for (int i = 1; i < 256 && linear; i++) {
            const int low = i & -i;  // one bit of i
            if (i != low && table[i] != (table[low] ^ table[i ^ low])) linear = false;
        }
        if (!linear) mode = 0;
        else {
            for (int i = 0; i < 256; i++) U[0][i] = table[i];
            for (int k = 1; k < 8; k++)
                for (int i = 0; i < 256; i++) U[k][i] = (U[k - 1][i] << 8) ^ table[U[k - 1][i] >> 24];
            built = table;
        }
    }
    u32 slow = crc;
    if (mode != 1)
        for (s32 i = 0; i < len; i++) slow = (slow << 8 | p[i]) ^ table[slow >> 24];
    if (mode == 0) return slow;
    const u8* q = p;
    s32 n = len;
    for (; n >= 8; q += 8, n -= 8) {
        const u32 w1 = (u32)q[0] << 24 | (u32)q[1] << 16 | (u32)q[2] << 8 | q[3];
        const u32 w2 = (u32)q[4] << 24 | (u32)q[5] << 16 | (u32)q[6] << 8 | q[7];
        crc = w2 ^ U[3][w1 >> 24] ^ U[2][(w1 >> 16) & 255] ^ U[1][(w1 >> 8) & 255] ^ U[0][w1 & 255] ^ U[7][crc >> 24] ^
              U[6][(crc >> 16) & 255] ^ U[5][(crc >> 8) & 255] ^ U[4][crc & 255];
    }
    for (; n > 0; n--) crc = (crc << 8 | *q++) ^ table[crc >> 24];
    if (mode == 2 && crc != slow) {
        fprintf(stderr, "[crc] the fast checksum differs: %08x, the game's loop %08x, %d bytes\n", crc, slow, len);
        abort();
    }
    return crc;
}

// NICECRASH_LOGTIME=1 (testing): milliseconds since the first call, for the front of a log line.
extern "C" const char* sdk_log_stamp(void) {
    static const bool on = getenv("NICECRASH_LOGTIME") != nullptr;
    if (!on) return "";
    static LARGE_INTEGER f, t0;
    if (!f.QuadPart) QueryPerformanceFrequency(&f), QueryPerformanceCounter(&t0);
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    static thread_local char b[40];
    snprintf(b, sizeof b, "[%.1f t%lu] ", (double)(t.QuadPart - t0.QuadPart) * 1000.0 / (double)f.QuadPart, GetCurrentThreadId() % 100000);
    return b;
}

void OSReport(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    OSVReport(fmt, ap);
    va_end(ap);
}

void OSVReport(const char* fmt, va_list ap) {
    va_list ap2;
    va_copy(ap2, ap);
    vfprintf(stdout, fmt, ap);
    fflush(stdout);
    TailAdd(fmt, ap2);
    va_end(ap2);
}

// The Wii's "stop the CPU": reached through a library's own fatal check (nw4hbm's Panic in the HOME menu, the
// debugger hooks). Says so in the log with the last reports, then ends like OSFatal (the launcher: "the game reported
// a fatal error").
void PPCHalt(void) {
    static volatile LONG once;
    if (InterlockedExchange(&once, 1)) {
        for (;;) Sleep(1000);  // a second thread halting: the first one is ending the process
    }
    char copy[sizeof s_tail + 1];
    size_t n;
    AcquireSRWLockExclusive(&s_tailLock);
    n = s_tailPos < sizeof s_tail ? s_tailPos : sizeof s_tail;
    for (size_t i = 0; i < n; i++) copy[i] = s_tail[(s_tailPos - n + i) % sizeof s_tail];
    ReleaseSRWLockExclusive(&s_tailLock);
    copy[n] = 0;
    fprintf(stderr, "[halt] the game stopped itself (PPCHalt). Its last reports:\n");
    // The last 12 lines, each prefixed.
    const char* start = copy;
    int lines = 0;
    for (const char* q = copy + n; q > copy; q--)
        if (q[-1] == '\n' && q != copy + n && ++lines == 12) {
            start = q;
            break;
        }
    for (const char* q = start; *q;) {
        const char* e = strchr(q, '\n');
        size_t len = e ? (size_t)(e - q) : strlen(q);
        if (len) fprintf(stderr, "[halt]   %.*s\n", (int)len, q);
        q += len + (e ? 1 : 0);
    }
    fflush(stderr);
    exit(96);
}

void OSPanic(const char* file, int line, const char* fmt, ...) {
    fprintf(stderr, "[OSPanic] %s:%d: ", file, line);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, "\n");
    fflush(stderr);
    exit(97);
}

void OSFatal(u32 fg, u32 bg, const char* msg) {
    fprintf(stderr, "[OSFatal] %s\n", msg);
    fflush(stderr);
    exit(96);
}

// Time base: the Wii's runs at bus clock / 4 = 60.75 MHz. Derived from the host's performance counter.
void sdk_vi_poll();  // sdk/vi.cpp: the retrace "interrupt"
bool sdk_vi_due(long long now);

// Time spent paused (the Nice Crash menu, game.pause_unfocused) in performance-counter ticks: the Wii clock stands
// still while the game is held, or the game's own watchdogs see the pause as a hang (PhysicsGetStatePacked panics
// after 10 s of waiting for the physics thread).
static volatile LONG64 g_pausedQpc;
void sdk_time_add_pause(long long qpc) {
    static const bool off = getenv("NICECRASH_NOPAUSECLOCK") != nullptr;  // testing: the old behaviour
    if (qpc > 0 && !off) InterlockedAdd64(&g_pausedQpc, qpc);
}

// NICECRASH_FIXED_CLOCK=1 (tests: exact replays): the Wii clock follows the game's own work instead of real time
// (sdk/vi.cpp sdk_vi_fixed_time), so a race recorded with NICECRASH_INPUT_RECORD and its replay see the same time on
// every frame: the physics ticks per frame (phystask.cpp GetPhysicsTicksToRun), the race timers and the seeds of the
// race's random numbers (patches/fixed-clock.patch.txt).
extern "C" int port_fixed_clock(void) {
    static const int on = [] {
        const char* v = getenv("NICECRASH_FIXED_CLOCK");
        return v && *v && strcmp(v, "0") ? 1 : 0;
    }();
    return on;
}
s64 sdk_vi_fixed_time();

s64 OSGetTime(void) {
    static LARGE_INTEGER f, t0;
    if (!f.QuadPart) {
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&t0);
        if (port_fixed_clock()) fprintf(stderr, "[clock] fixed: the Wii clock follows the game, not real time (NICECRASH_FIXED_CLOCK)\n");
    }
    if (port_fixed_clock()) return sdk_vi_fixed_time();
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    if (sdk_vi_due(t.QuadPart)) {
        sdk_vi_poll();
        QueryPerformanceCounter(&t);
    }
    long double ticks = (long double)(t.QuadPart - t0.QuadPart - InterlockedAdd64(&g_pausedQpc, 0)) * 60750000.0L / (long double)f.QuadPart;
    return (s64)ticks;
}
u32 OSGetTick(void) { return (u32)OSGetTime(); }

// Caches: coherent on the host.
void DCFlushRange(void*, u32) {}
void DCFlushRangeNoSync(void*, u32) {}
void DCStoreRange(void*, u32) {}
void DCStoreRangeNoSync(void*, u32) {}
void DCInvalidateRange(void*, u32) {}
void ICInvalidateRange(void*, u32) {}
void ICFlashInvalidate(void) {}
void LCEnable(void) {}
void LCDisable(void) {}
// Locked-cache DMA (runtime/wiimem.cpp maps the 16 KB locked cache at 0xE0000000): done at once, so LCQueueWait has
// nothing to wait for. These were unimplemented stubs that copied nothing: drsurf's batched deform flush
// (FlushYMorph, the wobbling grass and tree meshes) then left its output vertices unwritten, and those meshes drew
// whatever stale data the frame ring held, the green bars at trees (2026-11-17).
u32 LCLoadData(void* dst, const void* src, u32 len) {
    memcpy(dst, src, len);
    return (len + 4095) / 4096;  // DMA transactions queued (4 KB each)
}
u32 LCStoreData(void* dst, const void* src, u32 len) {
    memcpy(dst, src, len);
    return (len + 4095) / 4096;
}
void LCQueueWait(u32) {}
u32 LCQueueLength(void) { return 0; }

// Interrupts: single-threaded host for now.
int OSDisableInterrupts(void) { return 1; }
int OSEnableInterrupts(void) { return 1; }
int OSRestoreInterrupts(int level) { return level; }

}  // extern "C"

// NICECRASH_NANSCAN=1 (debugging, patches/nanscan): the first non-finite or huge (|x| > 1e7) float in `bytes` of a
// car's solver tables; logged for the first few hits (car, before/after the solver, byte offset, value).
extern "C" int port_nanscan(int car, const char* when, const void* p, int bytes) {
    static const bool on = getenv("NICECRASH_NANSCAN") != nullptr;
    static int left = 40;
    if (!on || left <= 0) return 0;
    const float* f = (const float*)p;
    for (int i = 0; i < bytes / 4; i++) {
        float v = f[i];
        if (!(v == v) || v > 1e7f || v < -1e7f) {
            u32 bits;
            memcpy(&bits, &v, 4);
            fprintf(stderr, "[nanscan] car %d %s solver: offset 0x%x = %g (%08x)\n", car, when, i * 4, v, bits);
            left--;
            return 1;
        }
    }
    return 0;
}
extern "C" void port_setup_log(const char* path, const float* bump, const float* spring, const float* rebound, float mass) {
    if (!getenv("NICECRASH_NANSCAN")) return;
    fprintf(stderr, "[setup] %s: mass %g wheel0 spring %g bump %g rebound %g\n", path, mass, *spring, *bump, *rebound);
}
extern "C" void port_value_log(const char* key, const char* text, float parsed) {
    if (!getenv("NICECRASH_NANSCAN")) return;
    fprintf(stderr, "[value] %s = \"%s\" -> %g\n", key, text ? text : "(null)", parsed);
}
// Debugging: how many x87 registers are in use (should be 0 between calls; a float-returning function called as void
// leaks one each time, and after 8 the next load gives NaN).
extern "C" int port_x87_depth(void) {
    unsigned short env[14];
    __asm__ volatile("fnstenv %0\n\tfldenv %0" : "=m"(env));
    unsigned tag = env[4];
    int used = 0;
    for (int i = 0; i < 8; i++)
        if (((tag >> (2 * i)) & 3) != 3) used++;
    return used;
}
// PORT_CFLAGS=-finstrument-functions (debugging): the i386 ABI wants the x87 stack empty at every call, so the first
// function entered with x87 registers in use names the call that leaked (a float result left unpopped, or a float
// function that fell off its end). Each hit is logged, then the stack is cleared to catch the next one.
extern "C" __attribute__((no_instrument_function)) void __cyg_profile_func_enter(void* fn, void* site) {
    static int left = 200;
    if (left <= 0) return;
    unsigned short env[14];
    __asm__ volatile("fnstenv %0" : "=m"(env));
    unsigned tag = env[4];
    int used = 0;
    for (int i = 0; i < 8; i++)
        if (((tag >> (2 * i)) & 3) != 3) used++;
    if (used) {
        static void* seen[256];
        static int nseen;
        bool dup = false;
        for (int i = 0; i < nseen; i++) dup |= seen[i] == site;
        if (!dup && nseen < 256) {  // each call site once
            seen[nseen++] = site;
            left--;
            u32 sdk_vi_retrace_count();
            fprintf(stderr, "[x87] %d in use entering %p (called from %p) retrace %u\n", used, fn, site, sdk_vi_retrace_count());
        }
        env[4] = 0xFFFF;  // all empty
        __asm__ volatile("fldenv %0" : : "m"(env));
    } else {
        __asm__ volatile("fldenv %0" : : "m"(env));
    }
}
extern "C" __attribute__((no_instrument_function)) void __cyg_profile_func_exit(void*, void*) {}
