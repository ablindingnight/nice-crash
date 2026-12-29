// Host SDK: OS threads and mutexes with the Wii's single-core semantics.
//
// Every OSThread is a Windows thread, but only the thread holding the "CPU" lock runs game code, like the
// Wii's single Broadway core. A thread gives the CPU up only where a Wii thread would block: OSSleepTicks,
// waiting on a held OSMutex, and (later) message queues / VI retrace. So game code never sees two of its threads
// running at once, and OSDisableInterrupts sections stay safe.
// Simplification for now: resuming a higher-priority thread does not preempt the caller immediately; the new
// thread runs at the caller's next blocking point.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include "sdk.h"

static SRWLOCK g_cpu = SRWLOCK_INIT;
static CONDITION_VARIABLE g_changed = CONDITION_VARIABLE_INIT;  // a mutex was released / state changed

struct HostThread {
    void* wii;  // the game's OSThread object
    void* (*fn)(void*);
    void* arg;
    s32 prio;
    HANDLE handle;
    DWORD tid;
    bool started, done;
    void* result;
    int joiners;  // threads in OSJoinThread on it (the entry can't be reused meanwhile)
};

struct HostMutex {
    void* wii;
    DWORD owner;  // Windows thread id, 0 = free
    int count;
    int waiters;  // threads blocked in OSLockMutex on it (it can't be given to another address meanwhile)
};

static HostThread g_threads[16];
static int g_nthreads;
static HostMutex g_mutexes[64];
static int g_nmutexes;

// Time the Wii CPU is held (the game working, as opposed to waiting): NICECRASH_FRAMETIME in sdk/gxrender.cpp.
static LARGE_INTEGER g_cpuSince;
static long long g_cpuBusy;
static thread_local bool t_holdsCpu;
// A thread already waiting goes first: the lock itself isn't fair, and the main thread had the CPU back before the MP3
// thread had woken. At most 3 ms, in case the waiting thread can't run.
static volatile LONG g_waiting, g_served;
void sdk_cpu_acquire() {
    if (g_waiting > 0) {
        LARGE_INTEGER f, t0, now;
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&t0);
        const LONG served = g_served;
        do {
            SwitchToThread();
            QueryPerformanceCounter(&now);
        } while (g_waiting > 0 && g_served == served && (now.QuadPart - t0.QuadPart) * 1000 < 3 * f.QuadPart);
    }
    InterlockedIncrement(&g_waiting);
    AcquireSRWLockExclusive(&g_cpu);
    InterlockedDecrement(&g_waiting);
    InterlockedIncrement(&g_served);
    t_holdsCpu = true;
    QueryPerformanceCounter(&g_cpuSince);
}
// True on the thread that holds the Wii CPU: where the retrace "interrupt" may run (sdk_vi_poll).
bool sdk_cpu_held() { return t_holdsCpu; }
void sdk_cpu_release() {
    t_holdsCpu = false;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    g_cpuBusy += now.QuadPart - g_cpuSince.QuadPart;
    ReleaseSRWLockExclusive(&g_cpu);
}
// Once per picture (GXCopyDisp): a game behind its 60 pictures a second has no retrace to wait for, so it never let go,
// and on a slow PC custom songs stayed silent or weren't even found (issue 8). On the Wii the MP3 thread, of higher
// priority, simply interrupts the game.
void sdk_cpu_let_in() {
    if (g_waiting <= 0) return;
    sdk_cpu_release();
    sdk_cpu_acquire();
}
// Milliseconds the CPU has been held so far (called by the holder).
double sdk_cpu_busy_ms() {
    static LARGE_INTEGER f;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (double)(g_cpuBusy + (now.QuadPart - g_cpuSince.QuadPart)) * 1000.0 / (double)f.QuadPart;
}

// Give the CPU away for `ms` milliseconds (0 = just let others run).
void sdk_cpu_yield(DWORD ms) {
    sdk_cpu_release();
    Sleep(ms);
    sdk_cpu_acquire();
}

static HostThread* FindThread(void* wii) {
    for (int i = 0; i < g_nthreads; i++)
        if (g_threads[i].wii == wii) return &g_threads[i];
    return nullptr;
}

static HostMutex* FindMutex(void* wii, bool create) {
    for (int i = 0; i < g_nmutexes; i++)
        if (g_mutexes[i].wii == wii) return &g_mutexes[i];
    if (!create) return nullptr;
    HostMutex* m = nullptr;
    if (g_nmutexes < 64) {
        m = &g_mutexes[g_nmutexes++];
    } else {
        // Full: an unlocked mutex holds no state, so its entry can serve another address (it comes back unlocked).
        for (int i = 0; i < 64 && !m; i++)
            if (!g_mutexes[i].owner && !g_mutexes[i].waiters) m = &g_mutexes[i];
        static bool told;
        if (!told) {
            told = true;
            fprintf(stderr, "[thread] mutex table full: reusing unlocked entries\n");
        }
        if (!m) {
            fprintf(stderr, "[thread] 64 mutexes locked at once\n");
            fflush(stderr);
            ExitProcess(96);
        }
    }
    m->wii = wii;
    m->owner = 0;
    m->count = 0;
    return m;
}

// On a busy PC (other programs on every core) threads of the usual priority wait for their turn, and the sound runs out
// meanwhile: the game's threads go a step above, the one that feeds the sound card far above (sdk/ax.cpp).
// NICECRASH_PRIO=<sum> (testing) picks them: 1 the sound feeder, 2 the game's threads, 4 no power saving; 0 = as before.
int sdk_prio_mask() {
    static const int m = getenv("NICECRASH_PRIO") ? atoi(getenv("NICECRASH_PRIO")) : 7;
    return m;
}
void sdk_game_thread_priority() {  // the calling thread
    if (sdk_prio_mask() & 2) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
}
// Windows 11 may slow a program down, and ignore its 1 ms timer (the game's waits then last up to 15.6 ms), while its
// window is covered or hidden: not this one, the sound goes on.
void sdk_no_power_saving() {
    if (!(sdk_prio_mask() & 4)) return;
    struct { ULONG version, control, state; } off = {1, 1 | 4, 0};  // PROCESS_POWER_THROTTLING: speed, timer resolution
    typedef BOOL(WINAPI * SetInfo)(HANDLE, int, void*, DWORD);
    SetInfo set = (SetInfo)(void*)GetProcAddress(GetModuleHandleA("kernel32.dll"), "SetProcessInformation");
    if (!set || set(GetCurrentProcess(), 4, &off, sizeof off)) return;  // 4: ProcessPowerThrottling
    off.control = 1;  // Windows 10 doesn't know the timer flag
    set(GetCurrentProcess(), 4, &off, sizeof off);
}

void sdk_thread_meter(const char* name);  // sdk/prof.cpp: NICECRASH_THREADLOG
static DWORD WINAPI ThreadMain(void* p) {
    HostThread* t = (HostThread*)p;
    {
        char name[32];
        snprintf(name, sizeof name, "game-thread(prio %d)", t->prio);
        sdk_thread_meter(name);
    }
    sdk_game_thread_priority();
    sdk_cpu_acquire();
    sdk_log("thread %p (prio %d) starts", t->wii, t->prio);
    t->result = t->fn(t->arg);
    t->done = true;
    sdk_log("thread %p returned", t->wii);
    WakeAllConditionVariable(&g_changed);
    sdk_cpu_release();
    return 0;
}

extern "C" {

int OSCreateThread(void* thread, void* (*fn)(void*), void* arg, void* stack, u32 stackSize, s32 prio, u16 attr) {
    HostThread* t = FindThread(thread);
    if (t && t->started && !t->done) {  // still running: its host thread uses the entry
        sdk_log("OSCreateThread %p: still running", thread);
        return 0;
    }
    if (!t && g_nthreads < 16) t = &g_threads[g_nthreads++];
    for (int i = 0; i < g_nthreads && !t; i++)  // full: reuse a thread that has finished
        if (g_threads[i].done && !g_threads[i].joiners) t = &g_threads[i];
    if (!t) {
        fprintf(stderr, "[thread] OSCreateThread %p: 16 threads alive\n", thread);
        return 0;
    }
    if (t->handle) CloseHandle(t->handle);
    *t = HostThread{};
    t->wii = thread;
    t->fn = fn;
    t->arg = arg;
    t->prio = prio;
    sdk_log("OSCreateThread %p prio %d", thread, prio);
    return 1;
}

s32 OSResumeThread(void* thread) {
    HostThread* t = FindThread(thread);
    if (!t) return 0;
    if (!t->started) {
        t->handle = CreateThread(nullptr, 1 << 20, ThreadMain, t, 0, &t->tid);
        if (!t->handle) {
            // No worker to join. A retry can still use this entry until another thread needs it.
            t->done = true;
            fprintf(stderr, "[thread] OSResumeThread %p: CreateThread failed (%lu)\n", thread, GetLastError());
            return 0;
        }
        // The caller holds the Wii CPU, so ThreadMain can't finish before we publish this start.
        t->done = false;
        t->started = true;
        return 1;  // previous suspend count
    }
    return 0;
}

void OSSleepTicks(s64 ticks) {
    // Ticks run at bus clock / 4 = 60.75 MHz (runtime/wiimem.cpp sets the bus clock).
    s64 ms = ticks / 60750;
    sdk_cpu_yield(ms > 0 ? (DWORD)ms : 0);
}

void OSYieldThread(void) { sdk_cpu_yield(0); }

// The MP3 thread with nothing to play looked for work every 50 ms, and the game waits for it at the end of a race
// ("mp3: blocking until track aborted"): up to 50 ms on the game's thread. Now the game's requests wake it
// (patches/results-hitch.patch.txt: RequestMp3Track and the two abort requests call sdk_music_poke); it still looks
// every 50 ms without one. NICECRASH_MP3POLL=1 (testing): plain 50 ms as before.
static HANDLE MusicPoke() {
    static HANDLE h = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    return h;
}
void sdk_music_poke(void) {
    if (HANDLE h = MusicPoke()) SetEvent(h);
}
void sdk_music_idle(void) {
    static const bool old = getenv("NICECRASH_MP3POLL") != nullptr;
    HANDLE h = MusicPoke();
    sdk_cpu_release();
    if (old || !h) Sleep(50);
    else WaitForSingleObject(h, 50);
    sdk_cpu_acquire();
}

void OSInitMutex(void* mutex) {
    HostMutex* m = FindMutex(mutex, true);
    if (m) {
        m->owner = 0;
        m->count = 0;
    }
}

void OSLockMutex(void* mutex) {
    HostMutex* m = FindMutex(mutex, true);
    DWORD me = GetCurrentThreadId();
    m->waiters++;
    while (m->owner && m->owner != me) SleepConditionVariableSRW(&g_changed, &g_cpu, INFINITE, 0);
    m->waiters--;
    m->owner = me;
    m->count++;
}

int OSTryLockMutex(void* mutex) {
    HostMutex* m = FindMutex(mutex, true);
    DWORD me = GetCurrentThreadId();
    if (m->owner && m->owner != me) return 0;
    m->owner = me;
    m->count++;
    return 1;
}

void OSUnlockMutex(void* mutex) {
    HostMutex* m = FindMutex(mutex, false);
    if (!m || m->owner != GetCurrentThreadId()) return;
    if (--m->count == 0) {
        m->owner = 0;
        WakeAllConditionVariable(&g_changed);
    }
}

// ---- Message queues (used by the HOME menu's sound thread) ----
// The game's OSMessageQueue: two thread queues (unused on the host), then the ring of messages. A thread that
// blocks on a full or empty queue gives the CPU away until another thread changes it (as on the Wii).
struct OSMessageQueue {
    void* sendQueue[2];
    void* receiveQueue[2];
    void** msgArray;  // 0x10
    s32 msgCount;     // 0x14
    s32 firstIndex;   // 0x18
    s32 usedCount;    // 0x1C
};
enum { OS_MESSAGE_BLOCK = 1 };

void OSInitMessageQueue(OSMessageQueue* q, void** msgArray, s32 msgCount) {
    q->sendQueue[0] = q->sendQueue[1] = q->receiveQueue[0] = q->receiveQueue[1] = nullptr;
    q->msgArray = msgArray;
    q->msgCount = msgCount;
    q->firstIndex = 0;
    q->usedCount = 0;
}

int OSSendMessage(OSMessageQueue* q, void* msg, s32 flags) {
    while (q->usedCount >= q->msgCount) {
        if (!(flags & OS_MESSAGE_BLOCK)) return 0;
        SleepConditionVariableSRW(&g_changed, &g_cpu, INFINITE, 0);
    }
    q->msgArray[(q->firstIndex + q->usedCount) % q->msgCount] = msg;
    q->usedCount++;
    WakeAllConditionVariable(&g_changed);
    return 1;
}

int OSJamMessage(OSMessageQueue* q, void* msg, s32 flags) {
    while (q->usedCount >= q->msgCount) {
        if (!(flags & OS_MESSAGE_BLOCK)) return 0;
        SleepConditionVariableSRW(&g_changed, &g_cpu, INFINITE, 0);
    }
    q->firstIndex = (q->firstIndex + q->msgCount - 1) % q->msgCount;
    q->msgArray[q->firstIndex] = msg;
    q->usedCount++;
    WakeAllConditionVariable(&g_changed);
    return 1;
}

int OSReceiveMessage(OSMessageQueue* q, void** msg, s32 flags) {
    while (q->usedCount == 0) {
        if (!(flags & OS_MESSAGE_BLOCK)) return 0;
        SleepConditionVariableSRW(&g_changed, &g_cpu, INFINITE, 0);
    }
    if (msg) *msg = q->msgArray[q->firstIndex];
    q->firstIndex = (q->firstIndex + 1) % q->msgCount;
    q->usedCount--;
    WakeAllConditionVariable(&g_changed);
    return 1;
}

// Waits (giving the CPU away) until `thread` has returned; its return value goes to *val. HOME's sound thread is
// joined when the menu closes (SoundThread::Shutdown; was an unimplemented stub that ended the game).
int OSJoinThread(void* thread, void** val) {
    HostThread* t = FindThread(thread);
    if (!t || !t->started) return 0;
    t->joiners++;
    while (!t->done) SleepConditionVariableSRW(&g_changed, &g_cpu, INFINITE, 0);
    t->joiners--;
    if (val) *val = t->result;
    return 1;
}

}  // extern "C"
