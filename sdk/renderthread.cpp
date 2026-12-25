// The render thread (sdk/renderthread.h).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <vector>
#include "renderthread.h"
void sdk_prof_thread(const char* name);  // sdk/prof.cpp: NICECRASH_PROFILE
void sdk_thread_meter(const char* name);  // sdk/prof.cpp: NICECRASH_THREADLOG
namespace glq {
void Kick();  // sdk/glq.cpp
}

extern "C" void sdk_vi_poll();// sdk/vi.cpp: the retrace, when due
bool sdk_cpu_held();            // sdk/thread.cpp: this thread holds the Wii CPU
void sdk_game_thread_priority();  // sdk/thread.cpp
extern bool g_quietWait;       // sdk/vi.cpp: a retrace now leaves the window alone
extern "C" bool sdk_vi_quiet();
bool sdk_vi_wine();
extern "C" int sdk_vi_overdue();// sdk/vi.cpp: retraces due but not delivered yet
void sdk_ax_pump(int due);      // sdk/ax.cpp: mix sound for those retraces ahead of them
extern "C" void sdk_vi_present_job();// sdk/vi.cpp: show the latest picture (OpenGL)
void gxi_job_done();         // sdk/gxinterp.cpp: after a run of commands

namespace {

struct Job {
    std::vector<u8> bytes;         // GX commands, or
    void (*fn)(void*) = nullptr;   // a call
    void* arg = nullptr;
};
SRWLOCK g_lock = SRWLOCK_INIT;
CONDITION_VARIABLE g_work = CONDITION_VARIABLE_INIT;
std::deque<Job> g_jobs;
bool g_busy;                  // a job is running
int g_waiters;                // the game waits (RACECHECK: only then is anything drawn)
HANDLE g_idle;                // auto-reset: set whenever the last job ends
DWORD g_tid;
volatile LONG g_presentDue;
std::vector<int> g_callbacks;
LARGE_INTEGER g_qpf;
volatile LONG64 g_busyTicks, g_waitTicks, g_presentTicks, g_busyCycles;  // NICECRASH_FRAMETIME: render thread working; the game waiting for it

// NICECRASH_TIMELINE=<retrace>: from that retrace on, 6000 events of the game and render threads with their times
// (sdk_tl), printed to the log when full: where each thread waits for the other.
struct TlEv {
    LONG64 t;
    const char* what;
    int v;
    DWORD tid;
};
// NICECRASH_TIMELINE_N=<events>: more than 6000 (some 100 a frame in a race).
const LONG g_tlMax = getenv("NICECRASH_TIMELINE_N") ? atoi(getenv("NICECRASH_TIMELINE_N")) : 6000;
TlEv* g_tl = (TlEv*)calloc((size_t)g_tlMax, sizeof(TlEv));
volatile LONG g_tlN = -1;
// NICECRASH_STALLLOG=<ms>: the last events are always kept, and when a retrace is delivered that late, the log says
// what each thread did meanwhile: every step of 2 ms or more (sdk_tl_stall, from sdk_vi_poll).
int StallMs() {
    static const int ms = getenv("NICECRASH_STALLLOG") ? atoi(getenv("NICECRASH_STALLLOG")) : 0;
    return ms;
}
TlEv g_ev[16384];
volatile LONG g_evN;
}  // namespace
u32 sdk_vi_retrace_count();
void sdk_tl_stall(double lateMs) {
    if (!StallMs() || lateMs < StallMs()) return;
    static int left = 40;
    if (left <= 0) return;
    left--;
    LARGE_INTEGER now, f;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&f);
    const LONG end = g_evN, n = end < 16384 ? end : 16384;
    fprintf(stderr, "[stall] retrace %u: %.0f ms late, at %.3f s; steps of 2 ms or more in the last %.0f ms:\n",
            sdk_vi_retrace_count(), lateMs, (double)now.QuadPart / f.QuadPart, lateMs + 50);
    struct Last { DWORD tid; TlEv e; } last[32];
    int nl = 0;
    const LONG64 from = now.QuadPart - (LONG64)((lateMs + 50) / 1000 * f.QuadPart);
    auto step = [&](const TlEv& a, LONG64 t, const char* to) {
        double ms = (t - a.t) * 1000.0 / f.QuadPart;
        if ((ms >= 2 || a.what[0] == 'f' || (a.what[0] == 'a' && a.what[2] == 'm')) && t >= from)
            fprintf(stderr, "[stall]   thread %04x  -%6.1f ms  %6.1f ms  %s(%d) -> %s\n", (unsigned)a.tid,
                    (now.QuadPart - a.t) * 1000.0 / f.QuadPart, ms, a.what, a.v, to);
    };
    for (LONG k = end - n; k < end; k++) {
        const TlEv e = g_ev[k & 16383];
        if (!e.what) continue;
        int i = 0;
        while (i < nl && last[i].tid != e.tid) i++;
        if (i < nl) step(last[i].e, e.t, e.what);
        else if (nl < 32) nl++;
        else continue;
        last[i] = {e.tid, e};
    }
    for (int i = 0; i < nl; i++) step(last[i].e, now.QuadPart, "(still)");
}
void sdk_tl(const char* what, int v) {
    if (StallMs()) {
        LARGE_INTEGER t;
        QueryPerformanceCounter(&t);
        g_ev[(InterlockedIncrement(&g_evN) - 1) & 16383] = {t.QuadPart, what, v, GetCurrentThreadId()};
    }
    static const int from = getenv("NICECRASH_TIMELINE") ? atoi(getenv("NICECRASH_TIMELINE")) : -1;
    if (from < 0 || g_tlN >= g_tlMax) return;
    if (g_tlN < 0) {
        if ((int)sdk_vi_retrace_count() < from) return;
        InterlockedCompareExchange(&g_tlN, 0, -1);
    }
    LONG i = InterlockedIncrement(&g_tlN) - 1;
    if (i >= g_tlMax) return;
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    g_tl[i] = {t.QuadPart, what, v, GetCurrentThreadId()};
    if (i == g_tlMax - 1) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        for (int k = 0; k < g_tlMax; k++)
            fprintf(stderr, "[tl] %.3f %u %s %d\n", (g_tl[k].t - g_tl[0].t) * 1000.0 / f.QuadPart, (unsigned)g_tl[k].tid,
                    g_tl[k].what, g_tl[k].v);
    }
}
namespace {
DWORD WINAPI Main(void*) {
    sdk_game_thread_priority();
    sdk_prof_thread("render");
    sdk_thread_meter("render");
    static const bool late = getenv("NICECRASH_RACECHECK") != nullptr;
    std::vector<u8> carry;  // a command cut off at the end of a run waits here for the rest
    for (;;) {
        AcquireSRWLockExclusive(&g_lock);
        if (!g_presentDue && (g_jobs.empty() || (late && !g_waiters))) {
            sdk_tl("r.sleep", 0);
            while (!g_presentDue && (g_jobs.empty() || (late && !g_waiters)))
                SleepConditionVariableSRW(&g_work, &g_lock, INFINITE, 0);
            sdk_tl("r.wake", 0);
        }
        Job j;
        bool have = !g_jobs.empty() && !(late && !g_waiters);
        if (have) {
            j = std::move(g_jobs.front());
            g_jobs.pop_front();
            g_busy = true;
        }
        ReleaseSRWLockExclusive(&g_lock);
        LARGE_INTEGER t0, t1;
        QueryPerformanceCounter(&t0);
        if (g_presentDue) {
            sdk_tl("r.present", 0);
            rt_present_now();
            sdk_tl("r.presented", 0);
            LARGE_INTEGER tp;
            QueryPerformanceCounter(&tp);
            InterlockedAdd64(&g_presentTicks, tp.QuadPart - t0.QuadPart);
        }
        if (!have) {
            QueryPerformanceCounter(&t1);
            InterlockedAdd64(&g_busyTicks, t1.QuadPart - t0.QuadPart);
            continue;
        }
        sdk_tl(j.fn ? "r.fn" : "r.bytes", (int)j.bytes.size());
        if (j.fn) {
            j.fn(j.arg);
        } else {
            size_t n = carry.size();
            carry.insert(carry.end(), j.bytes.begin(), j.bytes.end());
            n = carry.size();
            carry.resize(n + 16);  // the vertex code may read a little past the end
            size_t used = gxi_interpret(carry.data(), n);
            carry.resize(n);
            carry.erase(carry.begin(), carry.begin() + used);
            gxi_job_done();
        }
        glq::Kick();  // what the job queued for the GL thread, before this thread may sleep
        sdk_tl("r.done", 0);
        QueryPerformanceCounter(&t1);
        InterlockedAdd64(&g_busyTicks, t1.QuadPart - t0.QuadPart);
        AcquireSRWLockExclusive(&g_lock);
        g_busy = false;
        if (g_jobs.empty()) SetEvent(g_idle);
        ReleaseSRWLockExclusive(&g_lock);
    }
}

void Push(Job&& j) {
    AcquireSRWLockExclusive(&g_lock);
    if (!j.fn && !g_jobs.empty() && !g_jobs.back().fn)
        g_jobs.back().bytes.insert(g_jobs.back().bytes.end(), j.bytes.begin(), j.bytes.end());
    else
        g_jobs.push_back(std::move(j));
    ReleaseSRWLockExclusive(&g_lock);
    WakeConditionVariable(&g_work);
}

bool Idle() {
    AcquireSRWLockExclusive(&g_lock);
    bool r = g_jobs.empty() && !g_busy;
    ReleaseSRWLockExclusive(&g_lock);
    return r;
}

// The game's thread made the window: it must answer messages the render thread's calls send it (a window resized from
// the in-game menu), or both would wait for ever. Posted messages (keys) stay in the queue.
// poll: the whole retrace may come during the wait (rt_wait, at the end of a frame). audio: only the sound mix keeps
// up with the retraces that fall due (rt_call).
void WaitIdle(bool poll, bool audio = false) {
    sdk_tl("g.waitidle", poll);
    LARGE_INTEGER w0, w1;
    QueryPerformanceCounter(&w0);
    AcquireSRWLockExclusive(&g_lock);
    g_waiters++;
    ReleaseSRWLockExclusive(&g_lock);
    WakeConditionVariable(&g_work);
    // The window is left alone for the first 250 ms of the wait (sdk/vi.cpp, g_quietWait).
    const bool quiet = sdk_vi_quiet();
    const DWORD waitAt = quiet ? GetTickCount() : 0;
    struct Quiet {
        bool was = g_quietWait;
        ~Quiet() { g_quietWait = was; }
    } quietScope;
    // On Windows the retraces still read the window's messages (a key must not wait 250 ms); only the 1 ms waits below
    // don't.
    if (sdk_vi_wine() && poll) g_quietWait = true;
    for (int spin = 0; !Idle(); spin++) {
        if (poll) sdk_vi_poll();
        else if (audio) sdk_ax_pump(sdk_vi_overdue());
        if (spin >= 50) sdk_tl("g.waiting", audio ? 2 : poll);
        if (spin < 50) {
            YieldProcessor();
            continue;
        }
        if (quiet && GetTickCount() - waitAt < 250) {
            WaitForSingleObject(g_idle, 1);
            continue;
        }
        if (MsgWaitForMultipleObjectsEx(1, &g_idle, 1, QS_SENDMESSAGE, 0) != WAIT_OBJECT_0) {
            MSG m;
            sdk_tl("g.peek", 0);
            PeekMessageA(&m, nullptr, 0, 0, PM_NOREMOVE | (QS_SENDMESSAGE << 16));
        }
        sdk_tl("g.waited", 0);
    }
    AcquireSRWLockExclusive(&g_lock);
    g_waiters--;
    ReleaseSRWLockExclusive(&g_lock);
    QueryPerformanceCounter(&w1);
    InterlockedAdd64(&g_waitTicks, w1.QuadPart - w0.QuadPart);
    sdk_tl("g.idle", 0);
}

}  // namespace

bool rt_on() {
    static const bool on = [] {
        const char* e = getenv("NICECRASH_RENDERTHREAD");
        return !(e && e[0] == '0');
    }();
    return on;
}
static void Start() {
    static bool started;
    if (started) return;
    started = true;
    g_idle = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    if (!g_idle) {
        fprintf(stderr, "[rt] CreateEvent failed for render idle (error %lu)\n", GetLastError());
        fflush(stderr);
        ExitProcess(96);
    }
    HANDLE h = CreateThread(nullptr, 4 << 20, Main, nullptr, 0, &g_tid);
    if (!h) {
        fprintf(stderr, "[rt] CreateThread failed for render worker (error %lu)\n", GetLastError());
        fflush(stderr);
        ExitProcess(96);
    }
    CloseHandle(h);
    fprintf(stderr, "[rt] render thread on\n");
}
bool rt_here() { return !rt_on() || GetCurrentThreadId() == g_tid; }

void rt_call(void (*fn)(void*), void* arg) {
    if (rt_here()) return fn(arg);
    Start();
    Job j;
    j.fn = fn;
    j.arg = arg;
    Push(std::move(j));
    // While the render thread works through the queue (at a race load: new textures and shaders, 0.1-0.5 s), the
    // sound keeps going: on the Wii the audio interrupt is separate from the video one. Only the sound runs here
    // (sdk_ax_pump), not the whole retrace: a retrace in the middle of GXDrawDone showed pictures the render thread
    // had not finished copying (single black frames, v0.4.5). Only on the thread that holds the Wii CPU (the AX
    // callback is game code).
    WaitIdle(false, sdk_cpu_held());
}
void rt_post(void (*fn)(void*), void* arg) {
    if (rt_here()) return fn(arg);
    Start();
    Job j;
    j.fn = fn;
    j.arg = arg;
    Push(std::move(j));
}
// A course starts loading (patches/home-ahead, WorldBeginCommon): the render thread makes HOME's programs meanwhile
// (sdk/gxtev.cpp, gxt_home_ahead), while the game's own thread loads the course.
void gxt_home_ahead();
extern "C" void port_course_loading(void) {
    rt_post([](void*) { gxt_home_ahead(); }, nullptr);
}
void rt_submit(const u8* p, size_t n) {
    sdk_tl("g.submit", (int)n);
    Start();
    Job j;
    j.bytes.assign(p, p + n);
    Push(std::move(j));
}
void rt_present() {
    if (!g_tid) return;
    InterlockedExchange(&g_presentDue, 1);
    AcquireSRWLockExclusive(&g_lock);  // not between the thread's check and its sleep
    ReleaseSRWLockExclusive(&g_lock);
    WakeConditionVariable(&g_work);
}
void rt_present_again() { InterlockedExchange(&g_presentDue, 1); }
bool rt_present_due() { return g_presentDue != 0; }
void rt_present_now() {
    InterlockedExchange(&g_presentDue, 0);
    sdk_vi_present_job();
}
void rt_post_callback(int token) {
    AcquireSRWLockExclusive(&g_lock);
    g_callbacks.push_back(token);
    ReleaseSRWLockExclusive(&g_lock);
}
void rt_wait() {
    if (!rt_on()) return;
    if (g_tid) WaitIdle(true);
    std::vector<int> cb;
    AcquireSRWLockExclusive(&g_lock);
    cb.swap(g_callbacks);
    ReleaseSRWLockExclusive(&g_lock);
    for (int t : cb) gxi_callback(t);
}

// Milliseconds since the last call: the render thread working, and the game thread waiting for it.
void rt_take_times(double* busy, double* wait, double* present, double* mcycles) {
    if (!g_qpf.QuadPart) QueryPerformanceFrequency(&g_qpf);
    LONG64 b = InterlockedExchange64(&g_busyTicks, 0), w = InterlockedExchange64(&g_waitTicks, 0),
           p = InterlockedExchange64(&g_presentTicks, 0), c = InterlockedExchange64(&g_busyCycles, 0);
    *busy = b * 1000.0 / g_qpf.QuadPart;
    *wait = w * 1000.0 / g_qpf.QuadPart;
    *present = p * 1000.0 / g_qpf.QuadPart;
    *mcycles = c / 1e6;
}
