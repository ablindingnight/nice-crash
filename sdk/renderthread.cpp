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

extern "C" void sdk_vi_poll();// sdk/vi.cpp: the retrace, when due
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
volatile LONG64 g_busyTicks, g_waitTicks;  // NICECRASH_FRAMETIME: render thread working; the game waiting for it

DWORD WINAPI Main(void*) {
    sdk_prof_thread("render");
    static const bool late = getenv("NICECRASH_RACECHECK") != nullptr;
    std::vector<u8> carry;  // a command cut off at the end of a run waits here for the rest
    for (;;) {
        AcquireSRWLockExclusive(&g_lock);
        while (!g_presentDue && (g_jobs.empty() || (late && !g_waiters)))
            SleepConditionVariableSRW(&g_work, &g_lock, INFINITE, 0);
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
        if (g_presentDue) rt_present_now();
        if (!have) {
            QueryPerformanceCounter(&t1);
            InterlockedAdd64(&g_busyTicks, t1.QuadPart - t0.QuadPart);
            continue;
        }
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
void WaitIdle(bool poll) {
    LARGE_INTEGER w0, w1;
    QueryPerformanceCounter(&w0);
    AcquireSRWLockExclusive(&g_lock);
    g_waiters++;
    ReleaseSRWLockExclusive(&g_lock);
    WakeConditionVariable(&g_work);
    for (int spin = 0; !Idle(); spin++) {
        if (poll) sdk_vi_poll();
        if (spin < 50) {
            YieldProcessor();
            continue;
        }
        if (MsgWaitForMultipleObjectsEx(1, &g_idle, 1, QS_SENDMESSAGE, 0) != WAIT_OBJECT_0) {
            MSG m;
            PeekMessageA(&m, nullptr, 0, 0, PM_NOREMOVE | (QS_SENDMESSAGE << 16));
        }
    }
    AcquireSRWLockExclusive(&g_lock);
    g_waiters--;
    ReleaseSRWLockExclusive(&g_lock);
    QueryPerformanceCounter(&w1);
    InterlockedAdd64(&g_waitTicks, w1.QuadPart - w0.QuadPart);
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
    HANDLE h = CreateThread(nullptr, 4 << 20, Main, nullptr, 0, &g_tid);
    if (h) CloseHandle(h);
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
    WaitIdle(false);
}
void rt_submit(const u8* p, size_t n) {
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
void rt_take_times(double* busy, double* wait) {
    if (!g_qpf.QuadPart) QueryPerformanceFrequency(&g_qpf);
    LONG64 b = InterlockedExchange64(&g_busyTicks, 0), w = InterlockedExchange64(&g_waitTicks, 0);
    *busy = b * 1000.0 / g_qpf.QuadPart;
    *wait = w * 1000.0 / g_qpf.QuadPart;
}
