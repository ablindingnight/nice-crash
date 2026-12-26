// The GL thread: see sdk/glq.h.
//
// One thread writes calls (the render thread, or the game thread with NICECRASH_RENDERTHREAD=0), the GL thread makes
// them. A call is a small record in a ring of bytes: the function that unpacks it, then its arguments. Queued calls
// are handed over in groups (at each draw, at each call that waits, when a few hundred bytes are waiting, and at
// glq::Kick), because every hand-over moves a cache line between the two cores.
#define GLQ_IMPL
#include "glq.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tuple>
#include <type_traits>
#include <utility>

#include <emmintrin.h>

bool sdk_draw_thread_setting();            // sdk/hostcfg.cpp: graphics.draw_thread
void sdk_prof_thread(const char* name);   // sdk/prof.cpp: NICECRASH_PROFILE
void sdk_thread_meter(const char* name);  // sdk/prof.cpp: NICECRASH_THREADLOG
void sdk_game_thread_priority();          // sdk/thread.cpp
extern "C" void port_stack_here(const char* why);  // runtime/crash.cpp

namespace glq {
namespace {

// The processor threads this game may run on: the PC's, or fewer when the game was started on some of them only
// (start /affinity, Task Manager's "Set affinity", a launcher or container that pins it).
int UsableProcessors() {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    int n = (int)si.dwNumberOfProcessors;
    DWORD_PTR mine = 0, all = 0;
    if (GetProcessAffinityMask(GetCurrentProcess(), &mine, &all) && mine) {  // 0: more than 64 and not pinned
        int k = 0;
        for (; mine; mine &= mine - 1) k++;
        if (k < n) n = k;
    }
    return n;
}

// The setting graphics.draw_thread (on by default). It needs a processor thread to spare: with fewer than 4 the
// game draws on its own render thread as before. NICECRASH_GLTHREAD=1/0 goes before both.
bool On() {
    static const bool on = [] {
        const char* e = getenv("NICECRASH_GLTHREAD");
        if (e) return e[0] == '1';
        return sdk_draw_thread_setting() && UsableProcessors() >= 4;
    }();
    return on;
}

typedef unsigned char u8;
typedef unsigned u32;
const u32 kSize = 8u << 20, kMask = kSize - 1;  // bytes; a call is tens of bytes, a frame some hundreds of kilobytes
const u32 kMaxCmd = 1u << 16;
u8* g_buf;
// Positions count bytes since the start and wrap with the u32; the ring index is the position masked.
alignas(64) volatile LONG g_wr;        // handed over up to here (writer)
alignas(64) volatile LONG g_rd;        // done up to here (GL thread)
alignas(64) volatile LONG g_sleeping;  // the GL thread is about to sleep or asleep
volatile LONG g_waiter;                // the writer sleeps until g_rd moves
alignas(64) u32 g_at;                  // written up to here (writer only)
u32 g_pending;                         // calls written since the last hand-over
u32 g_rdSeen;                          // g_rd when the writer last looked (looking moves its cache line here)
unsigned long long g_nQueued, g_nWaited, g_waitTsc;
unsigned long long g_waitAllN, g_waitAllTsc;  // never reset (study: sdk/gxrender.cpp [texcost])
// NICECRASH_FRAMETIME: the waits by call: how long until the GL thread reached the call (what was queued before
// it), and how long the call itself took there.
struct WaitStat {
    const char* name;
    unsigned long long n, before, during;
};
WaitStat g_waits[48];
int g_nWaits;
const char* g_why = "?";                // the call being waited for
volatile unsigned long long g_reached;  // TSC when the GL thread reached it

// NICECRASH_GLQCHECK=1 (testing): the queue has one writer at a time and nothing in it says so. This reports, with the
// call stack, every time the thread that writes calls changes (20 times at most). With the render thread on that must
// never happen: a second writer would damage records, and a call it waited for could wait for ever. With
// NICECRASH_RENDERTHREAD=0 the game's threads write in turn, and each change is reported.
bool g_check;
DWORD g_writerTid;
void NoteWriter(DWORD me) {
    static int left = 20;
    if (g_writerTid && left > 0) {
        left--;
        fprintf(stderr, "[glq] GL calls now written by thread %04lx (before: thread %04lx)\n", me, g_writerTid);
        fflush(stderr);
        port_stack_here("glq writer");
    }
    g_writerTid = me;
}

typedef BOOL(WINAPI* WaitOnAddress_t)(volatile void*, void*, SIZE_T, DWORD);
typedef void(WINAPI* WakeByAddress_t)(void*);
WaitOnAddress_t p_wait;
WakeByAddress_t p_wakeAll;

// A record: the function that makes the call (it returns the record's size), then the arguments.
typedef u32 (*RunFn)(void* payload);
struct Head {
    RunFn run;
    u32 size;  // of the whole record, a multiple of 8
};
u32 RunSkip(void*) { return 0; }

DWORD WINAPI Thread(void*) {
    // The game's thread and the render thread run above normal priority and both wait for this thread (every swap,
    // every call with a result). Left at normal priority it shares its processor with every other program's threads
    // while they wait, whenever the PC has none to spare.
    sdk_game_thread_priority();
    sdk_prof_thread("gl");
    sdk_thread_meter("gl");
    static const int spin = getenv("NICECRASH_GLSPIN") ? atoi(getenv("NICECRASH_GLSPIN")) : 4000;
    u32 rd = 0;
    for (;;) {
        u32 wr = (u32)g_wr;
        if (rd == wr) {
            bool got = false;
            for (int k = 0; k < spin && !got; k++) {
                _mm_pause();
                got = (u32)g_wr != rd;
            }
            if (!got) {
                InterlockedExchange(&g_sleeping, 1);
                LONG seen = (LONG)rd;
                if ((u32)g_wr == rd) p_wait(&g_wr, &seen, sizeof seen, 2);
                InterlockedExchange(&g_sleeping, 0);
            }
            continue;
        }
        while (rd != wr) {
            Head* h = (Head*)(g_buf + (rd & kMask));
            h->run(h + 1);
            rd += h->size;
            g_rd = (LONG)rd;
        }
        // A full barrier between the last store of g_rd and the read of g_waiter, as Publish has between g_wr and
        // g_sleeping. Without it both sides could read the other's old value (each store still in its core's store
        // buffer): the writer went to sleep on a result that was there and nobody woke it, until its 1 ms timeout.
        InterlockedExchange(&g_rd, (LONG)rd);
        if (g_waiter) p_wakeAll((void*)&g_rd);
    }
}

void Start() {
    static bool started;
    if (started) return;
    started = true;
    g_buf = (u8*)VirtualAlloc(nullptr, kSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!g_buf) {
        fprintf(stderr, "[glq] VirtualAlloc failed for GL queue (error %lu)\n", GetLastError());
        fflush(stderr);
        ExitProcess(96);
    }
    HMODULE k = GetModuleHandleA("kernelbase.dll");
    if (!k) k = GetModuleHandleA("kernel32.dll");
    p_wait = k ? (WaitOnAddress_t)(void*)GetProcAddress(k, "WaitOnAddress") : nullptr;
    p_wakeAll = k ? (WakeByAddress_t)(void*)GetProcAddress(k, "WakeByAddressAll") : nullptr;
    if (!p_wait || !p_wakeAll) {
        fprintf(stderr, "[glq] GL worker requires WaitOnAddress and WakeByAddressAll\n");
        fflush(stderr);
        ExitProcess(96);
    }
#ifdef GLQ_TEST_HOOKS  // tools/tests/glq_stress.cpp --mode-edges
    if (::edges::enabled) ::edges::Install();
#endif
    HANDLE h = CreateThread(nullptr, 4 << 20, Thread, nullptr, 0, nullptr);
    if (!h) {
        fprintf(stderr, "[glq] CreateThread failed for GL worker (error %lu)\n", GetLastError());
        fflush(stderr);
        ExitProcess(96);
    }
    CloseHandle(h);
    g_check = getenv("NICECRASH_GLQCHECK") != nullptr;
    fprintf(stderr, "[glq] GL thread on%s\n", g_check ? ", writer check on" : "");
}

inline void Publish() {
    if ((u32)g_wr == g_at) return;
    InterlockedExchange(&g_wr, (LONG)g_at);  // a full barrier: the sleeping flag is read after the store is seen
    g_pending = 0;
    if (g_sleeping) p_wakeAll((void*)&g_wr);
}

// Room for a record of n bytes (a multiple of 8), in one piece.
inline void* Reserve(u32 n) {
    if (!g_buf) Start();
    if (g_check && GetCurrentThreadId() != g_writerTid) NoteWriter(GetCurrentThreadId());
    u32 at = g_at, left = kSize - (at & kMask);
    u32 need = n + (left < n + sizeof(Head) ? left : 0);
    if (at + need - g_rdSeen > kSize - kMaxCmd) {  // full, or it was when last looked at: let the GL thread catch up
        Publish();
        while (at + need - (g_rdSeen = (u32)g_rd) > kSize - kMaxCmd) _mm_pause();
    }
    if (left < n + sizeof(Head)) {  // no room before the end (or none for a skip record after it): skip to the start
        Head* s = (Head*)(g_buf + (at & kMask));
        s->run = RunSkip;
        s->size = left;
        at += left;
    }
    g_at = at + n;
    return g_buf + (at & kMask);
}

inline void Queued() {
    g_nQueued++;
    if (++g_pending >= 48) Publish();
}

// Everything queued is done.
void Finish() {
    Publish();
    const u32 want = g_at;
    if ((u32)g_rd == want) return;
    g_nWaited++;
    const unsigned long long t0 = __builtin_ia32_rdtsc();
    for (int k = 0; k < 4000 && (u32)g_rd != want; k++) _mm_pause();
    // A wait of 5 s or more is said in the log, with the call waited for: when the picture or the game stands
    // still, the log then tells a GL thread held up in the driver from everything else.
    DWORD since = 0;
    bool told = false;
    while ((u32)g_rd != want) {
        InterlockedExchange(&g_waiter, 1);
        LONG seen = g_rd;
        if ((u32)seen != want) p_wait(&g_rd, &seen, sizeof seen, 1);
        InterlockedExchange(&g_waiter, 0);
        if (told) continue;
        const DWORD now = GetTickCount();
        if (!since) since = now ? now : 1;
        else if (now - since >= 5000) {
            told = true;
            fprintf(stderr, "[glq] thread %04lx has waited 5 s for the GL thread (%s), and still waits\n",
                    GetCurrentThreadId(), g_why);
            fflush(stderr);
        }
    }
    if (told) {
        fprintf(stderr, "[glq] the GL thread came back after %.1f s (%s)\n", (GetTickCount() - since) / 1000.0, g_why);
        fflush(stderr);
    }
    const unsigned long long t1 = __builtin_ia32_rdtsc(), at = g_reached;
    g_waitTsc += t1 - t0;
    g_waitAllN++, g_waitAllTsc += t1 - t0;
    int i = 0;
    while (i < g_nWaits && g_waits[i].name != g_why) i++;
    if (i < 48) {
        if (i == g_nWaits) g_waits[g_nWaits++] = {g_why, 0, 0, 0};
        g_waits[i].n++;
        if (at > t0 && at <= t1) g_waits[i].before += at - t0, g_waits[i].during += t1 - at;
        else g_waits[i].during += t1 - t0;
    }
    g_why = "?";
}

template <class T> struct Same { typedef T type; };

// A queued call: the function and its arguments by value.
template <class... A> struct Call {
    Head h;
    void(APIENTRY* f)(A...);
    std::tuple<A...> a;
    static u32 Run(void* p) {
        Call* c = (Call*)((Head*)p - 1);
        std::apply(c->f, c->a);
        return 0;
    }
};
template <class... A> inline void Async(void(APIENTRY* f)(A...), typename Same<A>::type... a) {
    typedef Call<A...> C;
    const u32 n = (sizeof(C) + 7) & ~7u;
    C* c = (C*)Reserve(n);
    c->h.run = C::Run;
    c->h.size = n;
    c->f = f;
    new (&c->a) std::tuple<A...>(a...);
    Queued();
}
// A call the writer waits for.
template <class R, class... A> inline R SyncR(R(APIENTRY* f)(A...), typename Same<A>::type... a) {
    struct C {
        Head h;
        R(APIENTRY* f)(A...);
        std::tuple<A...> a;
        R* out;
        static u32 Run(void* p) {
            C* c = (C*)((Head*)p - 1);
            g_reached = __builtin_ia32_rdtsc();
            *c->out = std::apply(c->f, c->a);
            return 0;
        }
    };
    R out{};
    const u32 n = (sizeof(C) + 7) & ~7u;
    C* c = (C*)Reserve(n);
    c->h.run = C::Run;
    c->h.size = n;
    c->f = f;
    new (&c->a) std::tuple<A...>(a...);
    c->out = &out;
    Finish();
    return out;
}
template <class... A> inline void SyncV(void(APIENTRY* f)(A...), typename Same<A>::type... a) {
    struct C {
        Head h;
        void(APIENTRY* f)(A...);
        std::tuple<A...> a;
        static u32 Run(void* p) {
            C* c = (C*)((Head*)p - 1);
            g_reached = __builtin_ia32_rdtsc();
            std::apply(c->f, c->a);
            return 0;
        }
    };
    const u32 n = (sizeof(C) + 7) & ~7u;
    C* c = (C*)Reserve(n);
    c->h.run = C::Run;
    c->h.size = n;
    c->f = f;
    new (&c->a) std::tuple<A...>(a...);
    Finish();
}
template <class... A, class... X> inline void QA(void(APIENTRY* f)(A...), X... x) { Async<A...>(f, x...); }
template <class R, class... A, class... X> inline R QS(R(APIENTRY* f)(A...), X... x) {
    if constexpr (std::is_void_v<R>) SyncV<A...>(f, x...);
    else return SyncR<R, A...>(f, x...);
}
// A queued call with a copy of the array its last argument points at.
template <class T, class... A> inline void AsyncCopy(void(APIENTRY* f)(A..., const T*), size_t count, const T* data,
                                                     typename Same<A>::type... a) {
    struct C {
        Head h;
        void(APIENTRY* f)(A..., const T*);
        std::tuple<A...> a;
        static u32 Run(void* p) {
            C* c = (C*)((Head*)p - 1);
            std::apply([c](A... x) { c->f(x..., (const T*)(c + 1)); }, c->a);
            return 0;
        }
    };
    const u32 n = (u32)((sizeof(C) + count * sizeof(T) + 7) & ~(size_t)7);
    if (n > kMaxCmd / 2) {  // too large to queue: wait for it instead
        g_why = "a large array";
        SyncV<A..., const T*>(f, a..., data);
        return;
    }
    C* c = (C*)Reserve(n);
    c->h.run = C::Run;
    c->h.size = n;
    c->f = f;
    new (&c->a) std::tuple<A...>(a...);
    memcpy(c + 1, data, count * sizeof(T));
    Queued();
}

// What the writer has bound and pointed at, to tell a draw from buffers (its pointers are offsets: it can be queued)
// from a draw from the caller's own memory (the driver reads that memory at the draw: the writer waits for it).
GLuint g_arrayBuf, g_elemBuf, g_packBuf, g_unpackBuf;
int g_clientUnit;      // glClientActiveTexture, 0-7
u32 g_clientPtrs;      // arrays pointed at memory, not into a buffer: bit 0 vertex, 1 colour, 2-9 texture units, 10+ attributes
bool g_otherVao;       // a vertex array object other than the default was bound: the bindings above are not known
inline void NotePointer(int bit, const void* p) {
    if (!g_arrayBuf && p) g_clientPtrs |= 1u << bit;
    else g_clientPtrs &= ~(1u << bit);
}
inline bool BufferDraw(bool indexed) { return !g_clientPtrs && !g_otherVao && g_arrayBuf && (!indexed || g_elemBuf); }

}  // namespace

bool Threaded() { return On(); }

void Kick() {
    if (On() && g_buf) Publish();
}

// The queued swap (display.queued_swap; sdk/vi.cpp turns it on and off with SetQueuedSwap). With V-sync on,
// SwapBuffers waits in the driver for the display's next refresh, 0 to 16 ms of every frame (5 ms of an 18 ms race
// frame on Intel's UHD 620), and a writer that waits for it draws nothing meanwhile. Queued, the swap is a call like
// the others: the GL thread makes it in its turn, and the writer goes on with the next picture. The order of the
// calls does not change, and neither does what the driver is given: the GL thread still makes the next picture's
// calls only after the swap. Only the writer stops waiting for it.
// At most one is out: the next swap first waits for everything written before it, the swap before included. So the
// GL thread is never more than one picture behind, and each swap is waited for one picture later instead of at once.
static bool g_queueSwaps;                       // writer only
static volatile LONG g_swapsOut;                // queued swaps the GL thread has not made yet (or is making)
static volatile DWORD g_swapOutAt;              // when the swap out was queued (SwapOutFor)
static volatile LONG g_swapHold;                // > 0 while the window thread changes the window (HoldSwaps)
static volatile LONG64 g_swapTsc, g_swapsMade;  // NICECRASH_FRAMETIME: the GL thread's time in them
static volatile LONG g_swapSeq;                 // SwapsMade: twice the swaps made, odd while the time is written
static volatile LONG64 g_swapDoneAt;            // SwapsMade: when the last one returned (QPC)
// NICECRASH_SLOWSWAP=<ms>[,<every>] (testing): every <every>th queued swap (default each) first sleeps <ms> on the GL
// thread, as a driver that holds a swap that long: a window change then meets a swap still being made (sdk/winmode.inc).
static void SlowSwap() {
    static unsigned ms, every, n;
    static bool read;
    if (!read) {
        read = true;
        if (const char* e = getenv("NICECRASH_SLOWSWAP")) {
            ms = (unsigned)atoi(e);
            const char* c = strchr(e, ',');
            every = c ? (unsigned)atoi(c + 1) : 1;
            if (!every) every = 1;
        }
    }
    if (ms && ++n % every == 0) Sleep(ms);
}
static void APIENTRY SwapJob(HDC dc) {
    SlowSwap();
    const unsigned long long t0 = __builtin_ia32_rdtsc();
    ::SwapBuffers(dc);
    LARGE_INTEGER q;
    QueryPerformanceCounter(&q);
    InterlockedIncrement(&g_swapSeq);
    InterlockedExchange64(&g_swapDoneAt, q.QuadPart);
    InterlockedIncrement(&g_swapSeq);
    InterlockedExchangeAdd64(&g_swapTsc, (LONG64)(__builtin_ia32_rdtsc() - t0));
    InterlockedIncrement64(&g_swapsMade);
    InterlockedDecrement(&g_swapsOut);
    if (p_wakeAll) p_wakeAll((void*)&g_swapsOut);  // SwapSettled, at once rather than at its 1 ms timeout
}

BOOL Swap(HDC dc) {
    if (!On()) return ::SwapBuffers(dc);
    if (g_queueSwaps) {
        if (g_swapsOut) {
            g_why = "SwapBuffers (queued: the picture before it)";
            Finish();
        }
        // While the window changes (HoldSwaps), the swap waits for that to be done. The count goes up before the hold
        // is read here, and the window thread sets the hold before it reads the count (SwapSettled): one of the two
        // always sees the other, so no swap starts during the change.
        for (;;) {
            g_swapOutAt = GetTickCount();  // before the count: whoever sees the count up reads this one
            InterlockedIncrement(&g_swapsOut);
#ifdef GLQ_TEST_HOOKS
            if (::edges::enabled) ::edges::AfterReservation();
#endif
            if (!g_swapHold) break;
            // Backed out: a SwapSettled may be waiting on this count already, and no SwapJob will wake it.
            if (!InterlockedDecrement(&g_swapsOut) && p_wakeAll) p_wakeAll((void*)&g_swapsOut);
            LONG seen;
            while ((seen = g_swapHold) != 0) {
                if (p_wait) p_wait(&g_swapHold, &seen, sizeof seen, 1);
                else Sleep(1);
            }
        }
        QA(&SwapJob, dc);
        Publish();  // the GL thread may start on it now
        return TRUE;
    }
    g_why = "SwapBuffers";  // a swap queued before is made first, as every call before this one
    return SyncR<BOOL, HDC>(&::SwapBuffers, dc);
}
void SetQueuedSwap(bool on) { g_queueSwaps = on && On(); }
bool SwapQueued() { return g_queueSwaps; }
void WaitSwap() {
    if (!g_swapsOut) return;
    g_why = "SwapBuffers (queued, waited for)";
    Finish();
}
LONG SwapsMade(LONGLONG* lastAt) {
    for (;;) {
        const LONG n = g_swapSeq;
        if (n & 1) continue;  // the GL thread is writing the time
        const LONGLONG at = g_swapDoneAt;
        if (g_swapSeq == n) {
            *lastAt = at;
            return n / 2;
        }
    }
}
void HoldSwaps(bool on) {
    if (on) InterlockedIncrement(&g_swapHold);
    else if (!InterlockedDecrement(&g_swapHold) && p_wakeAll) p_wakeAll((void*)&g_swapHold);  // a held Swap goes on
}
DWORD SwapOutFor() { return g_swapsOut ? GetTickCount() - g_swapOutAt : 0; }
bool SwapSettled(DWORD ms) {
    const DWORD t0 = GetTickCount();
    for (;;) {
        LONG seen = g_swapsOut;
        if (!seen) return true;
        if (GetTickCount() - t0 >= ms) return false;
        if (p_wait) p_wait(&g_swapsOut, &seen, sizeof seen, 1);
        else Sleep(1);
    }
}
BOOL MakeCurrent(HDC dc, HGLRC rc) {
    if (!On()) return ::wglMakeCurrent(dc, rc);
    g_why = "wglMakeCurrent";
    return SyncR<BOOL, HDC, HGLRC>(&::wglMakeCurrent, dc, rc);
}

void WaitTotals(unsigned long long* n, unsigned long long* tsc) { *n = g_waitAllN, *tsc = g_waitAllTsc; }

void FrameLog(double frames) {
    if (!On() || frames <= 0) return;
    static LARGE_INTEGER f;
    static unsigned long long t0, q0;
    LARGE_INTEGER q;
    QueryPerformanceCounter(&q);
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    const unsigned long long t = __builtin_ia32_rdtsc();
    const double msPerTick = t0 && t > t0 ? (double)(q.QuadPart - (LONGLONG)q0) * 1000.0 / f.QuadPart / (double)(t - t0) : 0;
    fprintf(stderr, "[ft] GL thread: %.0f calls queued a frame, %.1f waited for, %.2f ms a frame waiting\n",
            g_nQueued / frames, g_nWaited / frames, g_waitTsc * msPerTick / frames);
    const LONG64 swaps = InterlockedExchange64(&g_swapsMade, 0), swapTsc = InterlockedExchange64(&g_swapTsc, 0);
    if (swaps)  // the driver's wait for the display, which the writer no longer sees
        fprintf(stderr, "[ft]   queued swaps: %.2f a frame, %.2f ms a frame in them on the GL thread\n", swaps / frames,
                swapTsc * msPerTick / frames);
    for (int i = 0; i < g_nWaits; i++) {
        WaitStat& w = g_waits[i];
        if (w.n)
            fprintf(stderr, "[ft]   waited for %s: %.1f a frame, %.2f ms a frame for what was queued before it, %.2f ms in it\n",
                    w.name, w.n / frames, w.before * msPerTick / frames, w.during * msPerTick / frames);
        w.n = w.before = w.during = 0;
    }
    g_nQueued = g_nWaited = g_waitTsc = 0;
    t0 = t;
    q0 = (unsigned long long)q.QuadPart;
}

}  // namespace glq

using namespace glq;

// ---- the opengl32 calls ----
#define GLQ_H(ret, name, params, args)  // by hand, below
#define GLQ_ARGS(...) , ##__VA_ARGS__  // (a, b) -> , a, b and () -> nothing
#define GLQ_A(ret, name, params, args)         \
    ret APIENTRY glq_##name params {           \
        if (!On()) return ::name args;         \
        QA(&::name GLQ_ARGS args);             \
    }
#define GLQ_S(ret, name, params, args)         \
    ret APIENTRY glq_##name params {           \
        if (!On()) return ::name args;         \
        g_why = #name;                         \
        return QS(&::name GLQ_ARGS args);      \
    }
#define GLQ_DEF(kind, ret, name, params, args) GLQ_##kind(ret, name, params, args)
GLQ_CORE(GLQ_DEF)

void APIENTRY glq_glTexImage2D(GLenum target, GLint level, GLint internal, GLsizei w, GLsizei h, GLint border, GLenum format,
                               GLenum type, const GLvoid* pixels) {
    if (!On()) return ::glTexImage2D(target, level, internal, w, h, border, format, type, pixels);
    if (!pixels && !g_unpackBuf) {  // storage only: nothing of the caller's is read
        QA(&::glTexImage2D, target, level, internal, w, h, border, format, type, pixels);
        return;
    }
    g_why = "glTexImage2D";
    QS(&::glTexImage2D, target, level, internal, w, h, border, format, type, pixels);
}
namespace {
volatile LONG g_texPendingKb;  // pixels queued and not yet uploaded
// Pixel buffers the GL thread is done with, kept for the render thread's next decodes: a course brings 170 textures in
// one picture, and a fresh buffer for each is fresh pages for each. NICECRASH_TEXQUEUE=2 (testing): no such keeping.
SRWLOCK g_bufLock = SRWLOCK_INIT;
std::vector<unsigned char> g_bufPool[24];
size_t g_bufPooled;
DWORD g_bufLastTake;
const bool g_bufPoolOn = !(getenv("NICECRASH_TEXQUEUE") && atoi(getenv("NICECRASH_TEXQUEUE")) == 2);
void APIENTRY TexJob(GLint level, GLsizei w, GLsizei h, void* vec, GLint kb) {
    std::vector<unsigned char>* v = (std::vector<unsigned char>*)vec;
    ::glTexImage2D(GL_TEXTURE_2D, level, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, v->data());
    if (g_bufPoolOn) {
        AcquireSRWLockExclusive(&g_bufLock);
        if (g_bufPooled + v->capacity() <= ((size_t)32 << 20))
            for (auto& s : g_bufPool)
                if (!s.capacity()) {
                    g_bufPooled += v->capacity();
                    s.swap(*v);
                    break;
                }
        ReleaseSRWLockExclusive(&g_bufLock);
    }
    delete v;
    InterlockedExchangeAdd(&g_texPendingKb, -kb);
}
}  // namespace
// Gives `out` a kept buffer with room for `need` bytes when there is one. Kept buffers are let go when no texture
// was decoded for two seconds (the next lone texture frees them).
void glq::TexBufTake(std::vector<unsigned char>& out, size_t need) {
    if (!g_bufPoolOn || !On()) return;
    AcquireSRWLockExclusive(&g_bufLock);
    const DWORD now = GetTickCount();
    if (now - g_bufLastTake > 2000) {
        for (auto& s : g_bufPool) std::vector<unsigned char>().swap(s);
        g_bufPooled = 0;
    }
    g_bufLastTake = now;
    int best = -1;
    for (int i = 0; i < 24; i++) {
        const size_t c = g_bufPool[i].capacity();
        if (c >= need && c && (best < 0 || c < g_bufPool[best].capacity())) best = i;
    }
    if (best >= 0) {
        g_bufPooled -= g_bufPool[best].capacity();
        std::vector<unsigned char> none;
        out.swap(g_bufPool[best]);
        g_bufPool[best].swap(none);
    }
    ReleaseSRWLockExclusive(&g_bufLock);
}
// Takes the pixels away from the caller (the vector is left empty) and uploads them on the GL thread, not waited for.
void glq::TexImageOwned(unsigned level, int w, int h, std::vector<unsigned char>& pixels) {
    if (!On() || g_unpackBuf) {
        glq_glTexImage2D(GL_TEXTURE_2D, (GLint)level, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        return;
    }
    const GLint kb = (GLint)(pixels.size() >> 10) + 1;
    std::vector<unsigned char>* v = new std::vector<unsigned char>(std::move(pixels));
    InterlockedExchangeAdd(&g_texPendingKb, kb);
    QA(&TexJob, (GLint)level, w, h, (void*)v, kb);
    Publish();
    if (g_texPendingKb > (64 << 10)) {  // the GL thread is far behind: no more than 64 MB of pixels wait
        g_why = "queued texture uploads";
        Finish();
    }
}
void APIENTRY glq_glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, GLvoid* pixels) {
    if (!On()) return ::glReadPixels(x, y, w, h, format, type, pixels);
    if (g_packBuf) QA(&::glReadPixels, x, y, w, h, format, type, pixels);  // into the bound buffer: an offset
    else g_why = "glReadPixels", QS(&::glReadPixels, x, y, w, h, format, type, pixels);
}
void APIENTRY glq_glDeleteTextures(GLsizei n, const GLuint* ids) {
    if (!On()) return ::glDeleteTextures(n, ids);
    AsyncCopy<GLuint, GLsizei>(&::glDeleteTextures, (size_t)(n > 0 ? n : 0), ids, n);
}
void APIENTRY glq_glVertexPointer(GLint size, GLenum type, GLsizei stride, const GLvoid* p) {
    if (!On()) return ::glVertexPointer(size, type, stride, p);
    NotePointer(0, p);
    QA(&::glVertexPointer, size, type, stride, p);
}
void APIENTRY glq_glColorPointer(GLint size, GLenum type, GLsizei stride, const GLvoid* p) {
    if (!On()) return ::glColorPointer(size, type, stride, p);
    NotePointer(1, p);
    QA(&::glColorPointer, size, type, stride, p);
}
void APIENTRY glq_glTexCoordPointer(GLint size, GLenum type, GLsizei stride, const GLvoid* p) {
    if (!On()) return ::glTexCoordPointer(size, type, stride, p);
    NotePointer(2 + (g_clientUnit & 7), p);
    QA(&::glTexCoordPointer, size, type, stride, p);
}
void APIENTRY glq_glDrawArrays(GLenum mode, GLint first, GLsizei count) {
    if (!On()) return ::glDrawArrays(mode, first, count);
    if (BufferDraw(false)) {
        QA(&::glDrawArrays, mode, first, count);
        Publish();
    } else {
        g_why = "glDrawArrays";
        QS(&::glDrawArrays, mode, first, count);
    }
}
void APIENTRY glq_glDrawElements(GLenum mode, GLsizei count, GLenum type, const GLvoid* indices) {
    if (!On()) return ::glDrawElements(mode, count, type, indices);
    if (BufferDraw(true)) {
        QA(&::glDrawElements, mode, count, type, indices);
        Publish();
    } else {
        g_why = "glDrawElements";
        QS(&::glDrawElements, mode, count, type, indices);
    }
}

// ---- the calls found with wglGetProcAddress ----
namespace {
typedef char GLchar_;
typedef ptrdiff_t GLsizeiptr_;
typedef unsigned long long GLuint64_;
typedef void* GLsync_;
// kind, return type, name, (parameters), (arguments), as GLQ_CORE.
#define GLQ_EXT(X)                                                                                                     \
    X(A, void, glActiveTexture, (GLenum a), (a))                                                                       \
    X(A, void, glAttachShader, (GLuint a, GLuint b), (a, b))                                                           \
    X(S, void, glBindAttribLocation, (GLuint a, GLuint b, const GLchar_* c), (a, b, c))                                \
    X(H, void, glBindBuffer, (GLenum a, GLuint b), (a, b))                                                             \
    X(A, void, glBindBufferRange, (GLenum a, GLuint b, GLuint c, GLsizeiptr_ d, GLsizeiptr_ e), (a, b, c, d, e))       \
    X(A, void, glBindFramebuffer, (GLenum a, GLuint b), (a, b))                                                        \
    X(A, void, glBindRenderbuffer, (GLenum a, GLuint b), (a, b))                                                       \
    X(H, void, glBindVertexArray, (GLuint a), (a))                                                                     \
    X(A, void, glBlendColor, (GLfloat a, GLfloat b, GLfloat c, GLfloat d), (a, b, c, d))                               \
    X(A, void, glBlendEquationSeparate, (GLenum a, GLenum b), (a, b))                                                  \
    X(A, void, glBlendFuncSeparate, (GLenum a, GLenum b, GLenum c, GLenum d), (a, b, c, d))                            \
    X(A, void, glBlitFramebuffer,                                                                                      \
      (GLint a, GLint b, GLint c, GLint d, GLint e, GLint f, GLint g, GLint h, GLbitfield i, GLenum j),                \
      (a, b, c, d, e, f, g, h, i, j))                                                                                  \
    X(H, void, glBufferData, (GLenum a, GLsizeiptr_ b, const void* c, GLenum d), (a, b, c, d))                         \
    X(H, void, glBufferStorage, (GLenum a, GLsizeiptr_ b, const void* c, GLbitfield d), (a, b, c, d))                  \
    X(S, GLenum, glCheckFramebufferStatus, (GLenum a), (a))                                                            \
    X(H, void, glClientActiveTexture, (GLenum a), (a))                                                                 \
    X(H, GLenum, glClientWaitSync, (GLsync_ a, GLbitfield b, GLuint64_ c), (a, b, c))                                  \
    X(A, void, glCompileShader, (GLuint a), (a))                                                                       \
    X(S, GLuint, glCreateProgram, (void), ())                                                                          \
    X(S, GLuint, glCreateShader, (GLenum a), (a))                                                                      \
    X(S, void, glDebugMessageCallback, (void* a, const void* b), (a, b))                                               \
    X(A, void, glDeleteProgram, (GLuint a), (a))                                                                       \
    X(H, void, glDeleteSync, (GLsync_ a), (a))                                                                         \
    X(A, void, glDisableVertexAttribArray, (GLuint a), (a))                                                            \
    X(H, void, glDrawRangeElements, (GLenum a, GLuint b, GLuint c, GLsizei d, GLenum e, const void* f),                \
      (a, b, c, d, e, f))                                                                                              \
    X(H, void, glDrawRangeElementsBaseVertex,                                                                          \
      (GLenum a, GLuint b, GLuint c, GLsizei d, GLenum e, const void* f, GLint g), (a, b, c, d, e, f, g))              \
    X(A, void, glEnableVertexAttribArray, (GLuint a), (a))                                                             \
    X(H, GLsync_, glFenceSync, (GLenum a, GLbitfield b), (a, b))                                                       \
    X(A, void, glFramebufferRenderbuffer, (GLenum a, GLenum b, GLenum c, GLuint d), (a, b, c, d))                      \
    X(A, void, glFramebufferTexture2D, (GLenum a, GLenum b, GLenum c, GLuint d, GLint e), (a, b, c, d, e))             \
    X(S, void, glGenBuffers, (GLsizei a, GLuint* b), (a, b))                                                           \
    X(S, void, glGenFramebuffers, (GLsizei a, GLuint* b), (a, b))                                                      \
    X(S, void, glGenQueries, (GLsizei a, GLuint* b), (a, b))                                                           \
    X(S, void, glGenRenderbuffers, (GLsizei a, GLuint* b), (a, b))                                                     \
    X(A, void, glGenerateMipmap, (GLenum a), (a))                                                                      \
    X(S, void, glGetProgramBinary, (GLuint a, GLsizei b, GLsizei* c, GLenum* d, void* e), (a, b, c, d, e))             \
    X(S, void, glGetProgramInfoLog, (GLuint a, GLsizei b, GLsizei* c, GLchar_* d), (a, b, c, d))                       \
    X(S, void, glProgramBinary, (GLuint a, GLenum b, const void* c, GLsizei d), (a, b, c, d))                          \
    X(A, void, glProgramParameteri, (GLuint a, GLenum b, GLint c), (a, b, c))                                          \
    X(S, void, glGetProgramiv, (GLuint a, GLenum b, GLint* c), (a, b, c))                                              \
    X(S, void, glGetQueryObjectiv, (GLuint a, GLenum b, GLint* c), (a, b, c))                                          \
    X(S, void, glGetQueryObjectui64v, (GLuint a, GLenum b, GLuint64_* c), (a, b, c))                                   \
    X(S, void, glGetShaderInfoLog, (GLuint a, GLsizei b, GLsizei* c, GLchar_* d), (a, b, c, d))                        \
    X(S, void, glGetShaderiv, (GLuint a, GLenum b, GLint* c), (a, b, c))                                               \
    X(S, GLuint, glGetUniformBlockIndex, (GLuint a, const GLchar_* b), (a, b))                                         \
    X(S, GLint, glGetUniformLocation, (GLuint a, const GLchar_* b), (a, b))                                            \
    X(A, void, glLinkProgram, (GLuint a), (a))                                                                         \
    X(S, void*, glMapBuffer, (GLenum a, GLenum b), (a, b))                                                             \
    X(S, void*, glMapBufferRange, (GLenum a, GLsizeiptr_ b, GLsizeiptr_ c, GLbitfield d), (a, b, c, d))                \
    X(A, void, glMultiTexCoord2f, (GLenum a, GLfloat b, GLfloat c), (a, b, c))                                         \
    X(A, void, glQueryCounter, (GLuint a, GLenum b), (a, b))                                                           \
    X(A, void, glRenderbufferStorage, (GLenum a, GLenum b, GLsizei c, GLsizei d), (a, b, c, d))                        \
    X(A, void, glRenderbufferStorageMultisample, (GLenum a, GLsizei b, GLenum c, GLsizei d, GLsizei e),                \
      (a, b, c, d, e))                                                                                                 \
    X(S, void, glShaderSource, (GLuint a, GLsizei b, const GLchar_* const* c, const GLint* d), (a, b, c, d))           \
    X(H, void, glUniform1fv, (GLint a, GLsizei b, const GLfloat* c), (a, b, c))                                        \
    X(H, void, glUniform2fv, (GLint a, GLsizei b, const GLfloat* c), (a, b, c))                                        \
    X(H, void, glUniform3fv, (GLint a, GLsizei b, const GLfloat* c), (a, b, c))                                        \
    X(H, void, glUniform4fv, (GLint a, GLsizei b, const GLfloat* c), (a, b, c))                                        \
    X(A, void, glUniform1i, (GLint a, GLint b), (a, b))                                                                \
    X(H, void, glUniform1iv, (GLint a, GLsizei b, const GLint* c), (a, b, c))                                          \
    X(A, void, glUniform2f, (GLint a, GLfloat b, GLfloat c), (a, b, c))                                                \
    X(A, void, glUniformBlockBinding, (GLuint a, GLuint b, GLuint c), (a, b, c))                                       \
    X(S, GLboolean, glUnmapBuffer, (GLenum a), (a))                                                                    \
    X(A, void, glUseProgram, (GLuint a), (a))                                                                          \
    X(A, void, glVertexAttrib4f, (GLuint a, GLfloat b, GLfloat c, GLfloat d, GLfloat e), (a, b, c, d, e))              \
    X(H, void, glVertexAttribPointer, (GLuint a, GLint b, GLenum c, GLboolean d, GLsizei e, const void* f),            \
      (a, b, c, d, e, f))                                                                                              \
    X(S, BOOL, wglSwapIntervalEXT, (int a), (a))

// The real functions, and a wrapper each.
#define GLQ_PTR(kind, ret, name, params, args) ret(APIENTRY* r_##name) params;
GLQ_EXT(GLQ_PTR)
#undef GLQ_PTR
#define GLQ_XA(ret, name, params, args)        \
    ret APIENTRY x_##name params {             \
        if (!On()) return r_##name args;       \
        QA(r_##name GLQ_ARGS args);            \
    }
#define GLQ_XS(ret, name, params, args)        \
    ret APIENTRY x_##name params {             \
        if (!On()) return r_##name args;       \
        g_why = #name;                         \
        return QS(r_##name GLQ_ARGS args);     \
    }
#define GLQ_XH(ret, name, params, args) ret APIENTRY x_##name params;
#define GLQ_XDEF(kind, ret, name, params, args) GLQ_X##kind(ret, name, params, args)
GLQ_EXT(GLQ_XDEF)

void APIENTRY x_glBindBuffer(GLenum target, GLuint id) {
    if (!On()) return r_glBindBuffer(target, id);
    if (target == 0x8892) g_arrayBuf = id;         // GL_ARRAY_BUFFER
    else if (target == 0x8893) g_elemBuf = id;     // GL_ELEMENT_ARRAY_BUFFER
    else if (target == 0x88EB) g_packBuf = id;     // GL_PIXEL_PACK_BUFFER
    else if (target == 0x88EC) g_unpackBuf = id;   // GL_PIXEL_UNPACK_BUFFER
    QA(r_glBindBuffer, target, id);
}
void APIENTRY x_glBindVertexArray(GLuint id) {
    if (!On()) return r_glBindVertexArray(id);
    if (id) g_otherVao = true;
    QA(r_glBindVertexArray, id);
}
void APIENTRY x_glClientActiveTexture(GLenum unit) {
    if (!On()) return r_glClientActiveTexture(unit);
    g_clientUnit = (int)(unit - 0x84C0);
    QA(r_glClientActiveTexture, unit);
}
void APIENTRY x_glVertexAttribPointer(GLuint index, GLint size, GLenum type, GLboolean norm, GLsizei stride, const void* p) {
    if (!On()) return r_glVertexAttribPointer(index, size, type, norm, stride, p);
    if (index < 22) NotePointer(10 + (int)index, p);
    else if (!g_arrayBuf && p) g_otherVao = true;  // not tracked: every draw waits from here on
    QA(r_glVertexAttribPointer, index, size, type, norm, stride, p);
}
void APIENTRY x_glBufferData(GLenum target, GLsizeiptr_ size, const void* data, GLenum usage) {
    if (!On()) return r_glBufferData(target, size, data, usage);
    if (data) g_why = "glBufferData", QS(r_glBufferData, target, size, data, usage);
    else QA(r_glBufferData, target, size, data, usage);
}
void APIENTRY x_glBufferStorage(GLenum target, GLsizeiptr_ size, const void* data, GLbitfield flags) {
    if (!On()) return r_glBufferStorage(target, size, data, flags);
    if (data) g_why = "glBufferStorage", QS(r_glBufferStorage, target, size, data, flags);
    else QA(r_glBufferStorage, target, size, data, flags);
}
void APIENTRY x_glDrawRangeElements(GLenum mode, GLuint lo, GLuint hi, GLsizei count, GLenum type, const void* indices) {
    if (!On()) return r_glDrawRangeElements(mode, lo, hi, count, type, indices);
    if (BufferDraw(true)) {
        QA(r_glDrawRangeElements, mode, lo, hi, count, type, indices);
        Publish();
    } else {
        g_why = "glDrawRangeElements";
        QS(r_glDrawRangeElements, mode, lo, hi, count, type, indices);
    }
}
void APIENTRY x_glDrawRangeElementsBaseVertex(GLenum mode, GLuint lo, GLuint hi, GLsizei count, GLenum type,
                                              const void* indices, GLint base) {
    if (!On()) return r_glDrawRangeElementsBaseVertex(mode, lo, hi, count, type, indices, base);
    if (BufferDraw(true)) {
        QA(r_glDrawRangeElementsBaseVertex, mode, lo, hi, count, type, indices, base);
        Publish();
    } else {
        g_why = "glDrawRangeElementsBaseVertex";
        QS(r_glDrawRangeElementsBaseVertex, mode, lo, hi, count, type, indices, base);
    }
}
// Fences: the caller gets a slot at once and the GL thread puts the real fence in it when it gets there, so making
// one does not wait for everything queued before it. Waiting on a fence still waits (that is its purpose).
GLsync_ g_fenceSlots[256];
int g_fenceFree[256], g_nFenceFree = -1;
void APIENTRY FenceInto(GLsync_* slot, GLenum cond, GLbitfield flags) { *slot = r_glFenceSync(cond, flags); }
GLenum APIENTRY WaitSlot(GLsync_* slot, GLbitfield flags, GLuint64_ timeout) {
    // The writer received its slot before the driver tried to create the fence.
    return *slot ? r_glClientWaitSync(*slot, flags, timeout) : 0x911d /* GL_WAIT_FAILED */;
}
void APIENTRY DeleteSlot(GLsync_* slot) {
    if (*slot) r_glDeleteSync(*slot);
    *slot = nullptr;
}
GLsync_ APIENTRY x_glFenceSync(GLenum cond, GLbitfield flags) {
    if (!On()) return r_glFenceSync(cond, flags);
    if (g_nFenceFree < 0) {
        g_nFenceFree = 0;
        for (int i = 255; i >= 0; i--) g_fenceFree[g_nFenceFree++] = i;
    }
    if (!g_nFenceFree) {  // none left (never seen): the plain way, the handle told apart by its address
        g_why = "glFenceSync";
        return QS(r_glFenceSync, cond, flags);
    }
    GLsync_* slot = &g_fenceSlots[g_fenceFree[--g_nFenceFree]];
    QA(&FenceInto, slot, cond, flags);
    return (GLsync_)slot;
}
inline bool IsSlot(GLsync_ s) { return (GLsync_*)s >= g_fenceSlots && (GLsync_*)s < g_fenceSlots + 256; }
GLenum APIENTRY x_glClientWaitSync(GLsync_ s, GLbitfield flags, GLuint64_ timeout) {
    if (!On()) return r_glClientWaitSync(s, flags, timeout);
    g_why = "glClientWaitSync";
    if (IsSlot(s)) return QS(&WaitSlot, (GLsync_*)s, flags, timeout);
    return QS(r_glClientWaitSync, s, flags, timeout);
}
void APIENTRY x_glDeleteSync(GLsync_ s) {
    if (!On()) return r_glDeleteSync(s);
    if (IsSlot(s)) {
        QA(&DeleteSlot, (GLsync_*)s);
        g_fenceFree[g_nFenceFree++] = (int)((GLsync_*)s - g_fenceSlots);  // free for a later fence: queued after this
    } else {
        QA(r_glDeleteSync, s);
    }
}
#define GLQ_UNIFORM(name, T, per)                                                    \
    void APIENTRY x_##name(GLint loc, GLsizei count, const T* v) {                   \
        if (!On()) return r_##name(loc, count, v);                                   \
        AsyncCopy<T, GLint, GLsizei>(r_##name, (size_t)(count > 0 ? count : 0) * per, v, loc, count); \
    }
GLQ_UNIFORM(glUniform1fv, GLfloat, 1)
GLQ_UNIFORM(glUniform2fv, GLfloat, 2)
GLQ_UNIFORM(glUniform3fv, GLfloat, 3)
GLQ_UNIFORM(glUniform4fv, GLfloat, 4)
GLQ_UNIFORM(glUniform1iv, GLint, 1)

struct Entry {
    const char* name;
    void** real;
    void* wrapper;
};
#define GLQ_ENTRY(kind, ret, name, params, args) {#name, (void**)&r_##name, (void*)&x_##name},
const Entry kEntries[] = {GLQ_EXT(GLQ_ENTRY)};
}  // namespace

void* glq::Proc(const char* name) {
    if (On()) g_why = "wglGetProcAddress";
    void* real = On() ? (void*)SyncR<PROC, LPCSTR>(&::wglGetProcAddress, name) : (void*)::wglGetProcAddress(name);
    if (!real) return nullptr;
    for (const Entry& e : kEntries)
        if (!strcmp(e.name, name)) {
            *e.real = real;
            return e.wrapper;
        }
    if (!On()) return real;
    fprintf(stderr, "[glq] %s has no wrapper: reported as missing\n", name);
    return nullptr;
}
