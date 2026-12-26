// A stress test of the GL thread's queue (sdk/glq.cpp) without OpenGL: the queue is given plain functions to call.
//
//   zig c++ -target x86-windows-gnu -std=c++17 -O2 -w -I sdk tools/tests/glq_stress.cpp -lopengl32 -lgdi32 -o glq_stress.exe
//   (and -target x86_64-windows-gnu: a record's head is 16 bytes there, 8 on the 32-bit game)
//   glq_stress.exe [megabytes of records, default 1500] [waited-for calls in the wake-up test, default 2000000]
//                  [pictures in the queued-swap test, default 20000] [slow swaps: NICECRASH_SLOWSWAP, default 130,400]
//
// It checks: every call arrives once, in order, with its arguments and its copied array intact, across some hundreds
// of trips round the 8 MB ring; a full ring (a slow GL thread) holds the writer back and loses nothing; a call that
// waits returns its result only after everything queued before it; and how often a wait slept past a result that
// had long been there (a lost wake-up, which costs up to the wait's 1 ms timeout). Then the queued swap
// (display.queued_swap): no swap is made while the window changes (HoldSwaps, then SwapSettled), whether another
// thread changes it or the writer itself (NICECRASH_RENDERTHREAD=0); nothing waits for ever; every swap is made, in
// order with the calls around it; and SwapsMade's count and time are never read torn. Some swaps take 130 ms (the
// driver holding one, NICECRASH_SLOWSWAP): a change that meets one waits and is tried again later, as sdk/winmode.inc does,
// and is never made with a swap running nor left for the 2 s fallback. (-DGLQ_STRESS_WAIT_ONLY: the change only waits
// for the swap out, without the hold, and that part must fail.)
//
//   glq_stress.exe --mode-edges: the window change's own rules (sdk/winmode.inc, as the game has them) on the real
//   queue, with a gate as the driver and a test clock: a swap that backs out under the hold wakes the window, a
//   second Alt+Enter gets its own clock, a newer swap at the 2 s deadline is waited for, and only a swap still out
//   after the 2 s wait is met (and logged with its time out).
// Exit code 0 = all of it held.
#include <stdint.h>
#include <windows.h>
static BOOL WINAPI TestSwap(HDC);  // glq.cpp's ::SwapBuffers, here (part 3)
#define SwapBuffers TestSwap
#define GLQ_TEST_HOOKS  // sdk/glq.cpp: --mode-edges's gates
namespace edges {
static bool enabled;
static void Install();
static void AfterReservation();
}
#include "glq.cpp"
#undef SwapBuffers

bool sdk_draw_thread_setting() { return true; }
void sdk_prof_thread(const char*) {}
void sdk_thread_meter(const char*) {}
void sdk_game_thread_priority() {}
extern "C" void port_stack_here(const char*) {}

namespace {
unsigned g_next;                 // GL thread: the call expected next
volatile LONG g_bad;             // calls out of order or damaged
volatile LONG g_slow;            // GL thread: sleep in the next calls (fills the ring)
unsigned long long g_sum, g_sumWant;

inline void Arrived(unsigned seq) {
    if (seq != g_next) {
        if (InterlockedIncrement(&g_bad) <= 5) fprintf(stderr, "out of order: call %u arrived, %u expected\n", seq, g_next);
        g_next = seq;
    }
    g_next++;
    if (g_slow > 0 && (seq & 1023) == 0) {
        InterlockedDecrement(&g_slow);
        Sleep(1);
    }
}
void APIENTRY Two(unsigned seq, unsigned x) {
    Arrived(seq);
    if (x != seq * 2654435761u) InterlockedIncrement(&g_bad);
}
void APIENTRY Five(unsigned seq, float a, double b, unsigned char c, unsigned x) {
    Arrived(seq);
    if (a != (float)seq || b != seq * 0.5 || c != (unsigned char)seq || x != ~seq) InterlockedIncrement(&g_bad);
}
void APIENTRY Array(unsigned seq, unsigned count, const unsigned* v) {
    Arrived(seq);
    for (unsigned i = 0; i < count; i++) g_sum += v[i] ^ (seq + i);
}
unsigned APIENTRY Answer(unsigned seq) {
    Arrived(seq);
    return seq ^ 0x5a5a5a5a;
}
// As long as the writer spins before it sleeps, more or less: the result arrives about when the writer goes to sleep.
volatile unsigned long long g_doneTsc;  // when the GL thread finished the last one
void APIENTRY Busy(unsigned pauses) {
    for (; pauses; pauses--) _mm_pause();
    g_doneTsc = __builtin_ia32_rdtsc();
}

unsigned g_rng = 12345;
inline unsigned Rnd() {
    g_rng ^= g_rng << 13, g_rng ^= g_rng >> 17, g_rng ^= g_rng << 5;
    return g_rng;
}

// The wake-up test's WaitOnAddress. A wait that timed out although the call had been finished for half a
// millisecond or more (half the timeout) slept past its wake-up. One that timed out just as the call finished did
// not: the GL thread was simply late (another program had its processor).
WaitOnAddress_t g_realWait;
volatile LONG g_timeouts, g_lost;
unsigned long long g_halfMs;  // in TSC ticks
BOOL WINAPI CountingWait(volatile void* addr, void* cmp, SIZE_T n, DWORD ms) {
    BOOL ok = g_realWait(addr, cmp, n, ms);
    if (!ok && addr == (volatile void*)&g_rd) {
        const unsigned long long now = __builtin_ia32_rdtsc(), done = g_doneTsc;
        InterlockedIncrement(&g_timeouts);
        if (*(volatile LONG*)addr != *(LONG*)cmp && now > done && now - done >= g_halfMs) InterlockedIncrement(&g_lost);
    }
    return ok;
}

// Part 3. The window change: g_changing > 0 from a settled hold (HoldSwaps(true), SwapSettled) until HoldSwaps(false).
// A swap that runs then is one the hold let through. The swap itself is the driver's wait for the display: a spin of
// up to 0.4 ms, now and then 2 to 5 ms.
volatile LONG g_changing, g_swapsInChange, g_swapsCalled, g_stop;
LONGLONG g_qpcPerUs = 1;
void SpinUs(unsigned us) {
    LARGE_INTEGER a, b;
    QueryPerformanceCounter(&a);
    do {
        _mm_pause();
        QueryPerformanceCounter(&b);
    } while (b.QuadPart - a.QuadPart < (LONGLONG)us * g_qpcPerUs);
}
inline unsigned Next(unsigned& r) {
    r ^= r << 13, r ^= r >> 17, r ^= r << 5;
    return r;
}
// One try at a window change, a plainer TryWindowMode than sdk/winmode.inc's (which --mode-edges runs itself): hold,
// wait up to 100 ms for the swap out. False: still being made, the hold let go, the change not made (the caller tries
// again at its next retrace). After 2 s of tries it goes ahead as 0.6.2 did (late; must not happen here).
// Built with -DGLQ_STRESS_WAIT_ONLY it only waits for the swap out, without the hold: part 3 must then fail.
volatile LONG g_late;
bool TryChange(unsigned us, DWORD since) {
#ifndef GLQ_STRESS_WAIT_ONLY
    glq::HoldSwaps(true);
#endif
    const bool settled = glq::SwapSettled(100);
    const bool late = !settled && GetTickCount() - since >= 2000;
    if (late) InterlockedIncrement(&g_late);
    if (settled) InterlockedIncrement(&g_changing);
    if (settled || late) SpinUs(us);  // SetWindowLong, SetWindowPos
    if (settled) InterlockedDecrement(&g_changing);
#ifndef GLQ_STRESS_WAIT_ONLY
    glq::HoldSwaps(false);
#endif
    return settled || late;
}
LONG g_holds, g_unsettled, g_tornReads, g_maxTries;
// A whole change from the window thread: tried again at each retrace (a spin of 1-16 ms) until made.
void ChangeWindow(unsigned us, unsigned& r) {
    const DWORD since = GetTickCount();
    LONG tries = 1;
    for (; !TryChange(us, since); tries++) SpinUs(1000 + Next(r) % 15000);
    if (tries > 1) g_unsettled++;
    if (tries > g_maxTries) g_maxTries = tries;
}
DWORD WINAPI WindowThread(void*) {  // the game thread, with the render thread writing
    unsigned r = 99;
    LONG lastN = 0;
    LONGLONG lastAt = 0;
    while (!g_stop) {
        ChangeWindow(Next(r) % 300, r);
        g_holds++;
        LONGLONG at;
        const LONG n = glq::SwapsMade(&at);
        if (n < lastN || (n == lastN && at != lastAt) || (n > lastN && at < lastAt)) g_tornReads++;
        lastN = n, lastAt = at;
        SpinUs(Next(r) % 3000);  // the next change (in the game, one an Alt+Enter)
    }
    return 0;
}
DWORD WINAPI Watchdog(void*) {
    Sleep(300000);
    fprintf(stderr, "queued swaps: still not done after 5 minutes (a wait that never ends)\n");
    fflush(stderr);
    ExitProcess(2);
}
}  // namespace

// --mode-edges: the window change's rules (sdk/winmode.inc, as sdk/vi.cpp has them) against the real queue, with a gate
// inside TestSwap as the driver, a test clock for the rules and a recorder for the change. No window, no messages.
namespace edges {
static HANDLE entered, leave, notified, reserved, observed, backedOut, released;
static volatile LONG active, outWakes, holdWakes, early, collide, rollbackWakes;
static WaitOnAddress_t realWait;
static WakeByAddress_t realWake;

static void Check(bool ok, const char* why) {
    if (!ok) {
        fprintf(stderr, "mode edges FAIL: %s\n", why);
        fflush(stderr);
        ExitProcess(3);
    }
}
static void Await(HANDLE h) { Check(WaitForSingleObject(h, 5000) == WAIT_OBJECT_0, "gate timeout"); }
static void Signal(HANDLE h) { Check(SetEvent(h) != 0, "SetEvent"); }
static BOOL Driver() {
    InterlockedExchange(&active, 1);
    Signal(entered);
    Await(leave);
    InterlockedExchange(&active, 0);
    return TRUE;
}
static void WINAPI Wake(void* addr) {
    if (addr == (void*)&g_swapsOut) InterlockedIncrement(&outWakes);
    if (addr == (void*)&g_swapHold) InterlockedIncrement(&holdWakes);
    realWake(addr);
    if (addr == (void*)&g_swapsOut) Signal(notified);
}
static BOOL WINAPI Wait(volatile void* a, void* cmp, SIZE_T n, DWORD ms) {
    if (a == &g_swapsOut && InterlockedExchange(&early, 0)) {
        Signal(leave);
        Await(notified);  // complete the wake BEFORE the actual address comparison
        Check(!g_swapsOut && *(LONG*)cmp == 1, "out comparison");
        Check(realWait(a, cmp, n, ms) != FALSE, "early out wake");
        return TRUE;
    }
    if (collide && a == &g_swapsOut) Signal(observed);
    if (collide && a == &g_swapHold) {
        Signal(backedOut);
        Await(released);  // both holds gone before the writer enters WaitOnAddress
        Check(!g_swapHold && *(LONG*)cmp == 2, "hold comparison");
        Check(realWait(a, cmp, n, ms) != FALSE, "early hold wake");
        return TRUE;
    }
    return realWait(a, cmp, n, ms);
}
static void Install() {  // before CreateThread
    realWait = p_wait;
    realWake = p_wakeAll;
    p_wait = Wait;
    p_wakeAll = Wake;
}
static void AfterReservation() {
    if (!collide) return;
    Signal(reserved);
    Await(observed);  // the window saw out == 1 and reached its wait
}
static DWORD WINAPI Window(void*) {
    Await(reserved);
    glq::HoldSwaps(true);
    glq::HoldSwaps(true);
    Check(glq::SwapSettled(3000), "writer did not retract");
    Await(backedOut);
    Check(!active && !g_swapsOut && g_swapHold == 2, "driver entered under hold");
    InterlockedExchange(&rollbackWakes, outWakes);
    glq::HoldSwaps(false);
    Check(g_swapHold == 1 && !holdWakes, "inner release woke writer");
    glq::HoldSwaps(false);
    Check(!g_swapHold && holdWakes == 1, "last release did not wake once");
    InterlockedExchange(&collide, 0);
    Signal(released);
    return 0;
}

// The rules as the game has them. Only they see the test clock; the queue's waits stay real.
static DWORD tick;
#define WINMODE_TICKS() tick
static bool g_windowed;
static void ApplyWindowModeNow(bool windowed);
#include "winmode.inc"

static int changes, overlaps;
static DWORD outFor;  // SwapOutFor at the change that met a swap
static void ApplyWindowModeNow(bool windowed) {
    Check(g_swapHold == 1, "unguarded apply");
    ++changes;
    if (active) ++overlaps, outFor = glq::SwapOutFor();
    g_windowed = windowed;
}
static void Begin() {
    Check(glq::Swap(nullptr) != FALSE, "swap");
    Await(entered);
    Check(active && g_swapsOut == 1, "gate outside swap");
}
static void Drain() {
    Signal(leave);
    glq::Finish();  // joins the record, including the wake after the decrement
    Check(!active && !g_swapsOut && !g_swapHold, "leaked state");
}
static DWORD WINAPI LeaveLater(void*) {  // the swap in the driver is made 300 ms from now
    Sleep(300);
    Signal(leave);
    return 0;
}
static int Run() {
    enabled = true;
    _putenv("NICECRASH_SLOWSWAP=0");
    HANDLE* events[] = {&entered, &leave, &notified, &reserved, &observed, &backedOut, &released};
    for (HANDLE* h : events) {
        *h = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        Check(*h != nullptr, "CreateEvent");
    }
    Check(CreateThread(nullptr, 0, Watchdog, nullptr, 0, nullptr) != nullptr, "watchdog");
    glq::SetQueuedSwap(true);
    Check(glq::SwapQueued(), "queued swaps disabled");
    glq::Start();
    InterlockedExchange(&collide, 1);
    HANDLE w = CreateThread(nullptr, 0, Window, nullptr, 0, nullptr);
    Check(w != nullptr, "window thread");
    Begin();
    Await(w);
    CloseHandle(w);
    Drain();
    Check(outWakes == rollbackWakes + 1, "missing job wake");
    printf("a swap backed out under the hold: %ld wake for the window\n", (long)rollbackWakes);

    Check(ResetEvent(notified) != 0, "reset old wake");
    Begin();
    InterlockedExchange(&early, 1);
    ApplyWindowMode(true);
    glq::Finish();
    Check(!early && !g_modePending && g_windowed && changes == 1 && !overlaps && !g_swapHold, "early wake");

    // The other mode asked for while a change waits (Alt+Enter twice): its own clock. Across the DWORD wrap; the retry
    // with no further frames makes it, once.
    tick = 0xfffffff0u;
    Begin();
    ApplyWindowMode(!WindowedAsked());
    Check(g_modePending && !WindowedAsked() && changes == 1 && !g_swapHold && g_modeTries == 1, "first timeout");
    tick += 150;
    ApplyWindowMode(!WindowedAsked());
    Check(g_modePending && WindowedAsked() && changes == 1 && !g_swapHold && g_modePendingSince == tick &&
          g_modeTries == 1, "second press: its own clock");
    Drain();
    RetryWindowMode();
    RetryWindowMode();
    Check(!g_modePending && g_windowed && changes == 2 && g_modeTries == 2 && !overlaps && !g_swapHold,
          "idle retry or duplicate apply");

    // A newer swap at the deadline (A made, B admitted between two tries): with the hold kept the change waits for B
    // to be made, and never meets it.
    tick = 5000;
    Begin();
    ApplyWindowMode(false);
    Check(g_modePending && !WindowedAsked() && !g_swapHold && changes == 2 && g_modePendingSince == 5000, "fresh clock");
    tick = 5500;
    ApplyWindowMode(false);  // the same change asked again (a display change under Wine): the same clock
    Check(g_modePending && g_modePendingSince == 5000 && g_modeTries == 2 && changes == 2 && !g_swapHold,
          "same change, same clock");
    Drain();
    Begin();
    tick = 6999;
    RetryWindowMode();
    Check(g_modePending && changes == 2 && !g_swapHold && g_modeTries == 3, "early fallback");
    tick = 7000;
    HANDLE later = CreateThread(nullptr, 0, LeaveLater, nullptr, 0, nullptr);
    Check(later != nullptr, "thread");
    RetryWindowMode();
    Check(!g_modePending && !g_windowed && !active && !overlaps && changes == 3 && !g_swapHold, "met a newer swap");
    Await(later);
    CloseHandle(later);
    glq::Finish();
    Check(!active && !g_swapsOut && !g_swapHold, "leaked state");

    // A swap stuck in the driver: 2 s after the change was asked for, and 2 s more with the hold kept, it goes ahead.
    tick = 9000;
    Begin();
    ApplyWindowMode(true);
    Check(g_modePending && changes == 3 && !g_swapHold, "stuck: waits");
    tick = 11000;
    RetryWindowMode();
    Check(!g_modePending && g_windowed && active && overlaps == 1 && changes == 4 && !g_swapHold, "stuck: goes ahead");
    Check(outFor >= 2000, "stuck: the swap's time out");
    Drain();
    RetryWindowMode();
    Check(changes == 4 && g_swapsMade == 6 && outWakes == rollbackWakes + 6, "final counts");
    Check(rollbackWakes == 1, "no wake for a swap backed out under the hold");
    puts("mode edges PASS (a change met a swap only when one was still out after the 2 s wait)");
    return 0;
}
}  // namespace edges

static BOOL WINAPI TestSwap(HDC) {  // on the GL thread
    if (edges::enabled) return edges::Driver();
    if (g_changing > 0) InterlockedIncrement(&g_swapsInChange);
    InterlockedIncrement(&g_swapsCalled);
    static unsigned r = 777;
    const unsigned x = Next(r);
    SpinUs(x % 32 ? x % 400 : 2000 + x % 3000);
    if (g_changing > 0) InterlockedIncrement(&g_swapsInChange);
    return TRUE;
}

int main(int argc, char** argv) {
    _putenv("NICECRASH_GLTHREAD=1");
    if (argc == 2 && !strcmp(argv[1], "--mode-edges")) return edges::Run();
    const unsigned megabytes = argc > 1 ? (unsigned)atoi(argv[1]) : 1500;
    const unsigned waits = argc > 2 ? (unsigned)atoi(argv[2]) : 2000000;
    static unsigned data[20000];
    for (unsigned i = 0; i < 20000; i++) data[i] = Rnd();

    // Part 1: order and contents, across the ring's end, with the ring full now and then.
    unsigned seq = 0, syncs = 0, big = 0;
    unsigned long long bytes = 0;
    const unsigned long long want = (unsigned long long)megabytes << 20;
    while (bytes < want) {
        unsigned r = Rnd() % 1000;
        if (r < 600) {
            QA(&Two, seq, seq * 2654435761u);
            bytes += 24;
        } else if (r < 900) {
            QA(&Five, seq, (float)seq, seq * 0.5, (unsigned char)seq, ~seq);
            bytes += 48;
        } else if (r < 995) {
            // Up to 18000 values: 16384 bytes is the most that is copied into the ring, more is waited for.
            unsigned count = r < 990 ? Rnd() % 600 : Rnd() % 18000;
            if (count * 4 + 32 > kMaxCmd / 2) big++;
            for (unsigned i = 0; i < count; i++) g_sumWant += data[i] ^ (seq + i);
            AsyncCopy<unsigned, unsigned, unsigned>(&Array, count, data, seq, count);
            bytes += count * 4 + 32;
        } else {
            unsigned got = QS(&Answer, seq);
            syncs++;
            if (got != (seq ^ 0x5a5a5a5a) || g_next != seq + 1) {
                if (InterlockedIncrement(&g_bad) <= 5)
                    fprintf(stderr, "waited call %u: answer %08x, the GL thread at %u\n", seq, got, g_next);
            }
        }
        seq++;
        if ((seq & 0x3ffff) == 0) InterlockedExchange(&g_slow, 1500);  // 1.5 s of a slow GL thread: the ring fills
    }
    QS(&Answer, seq++);
    printf("order: %u calls (%u waited for, %u arrays too large to copy), %llu MB, %llu trips round the ring: %ld bad, arrays %s\n",
           seq, syncs, big, bytes >> 20, bytes / kSize, (long)g_bad, g_sum == g_sumWant ? "intact" : "DAMAGED");

    // Part 2: waited-for calls back to back, each taking about as long as the writer spins before it sleeps.
    LARGE_INTEGER f, t0, t1;
    QueryPerformanceFrequency(&f);
    {
        QueryPerformanceCounter(&t0);
        const unsigned long long c0 = __builtin_ia32_rdtsc();
        Sleep(200);
        QueryPerformanceCounter(&t1);
        g_halfMs = (unsigned long long)((__builtin_ia32_rdtsc() - c0) / ((t1.QuadPart - t0.QuadPart) * 2000.0 / f.QuadPart));
    }
    g_realWait = p_wait;
    p_wait = CountingWait;
    unsigned over[3] = {0, 0, 0};  // waits of 0.5 ms, 2 ms, 10 ms or more
    double worst = 0;
    for (unsigned i = 0; i < waits; i++) {
        QueryPerformanceCounter(&t0);
        SyncV<unsigned>(&Busy, 3000 + Rnd() % 3000);
        QueryPerformanceCounter(&t1);
        double ms = (t1.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart;
        if (ms >= 0.5) over[0]++;
        if (ms >= 2) over[1]++;
        if (ms >= 10) over[2]++;
        if (ms > worst) worst = ms;
    }
    printf("wake-ups: %u waited-for calls: %ld waits timed out, %ld of them with the result there for 0.5 ms or more (lost wake-ups); "
           "%u took 0.5 ms or more, %u 2 ms or more, %u 10 ms or more, the longest %.2f ms\n",
           waits, (long)g_timeouts, (long)g_lost, over[0], over[1], over[2], worst);

    // Part 3: queued swaps against window changes, on another thread and on the writer's own.
    const unsigned frames = argc > 3 ? (unsigned)atoi(argv[3]) : 20000;
    {
        static char slow[64];
        snprintf(slow, sizeof slow, "NICECRASH_SLOWSWAP=%s", argc > 4 ? argv[4] : "130,400");
        _putenv(slow);  // read at the first queued swap (glq.cpp SlowSwap)
    }
    g_qpcPerUs = f.QuadPart / 1000000 > 0 ? f.QuadPart / 1000000 : 1;
    // The 1 ms timer, as the game has it (sdk/vi.cpp): without it a held swap's 1 ms waits last a whole tick (15.6 ms)
    // and the writer, held again and again, hardly moves.
    typedef UINT(WINAPI * TimePeriod_t)(UINT);
    if (auto tb = (TimePeriod_t)(void*)GetProcAddress(LoadLibraryA("winmm.dll"), "timeBeginPeriod")) tb(1);
    glq::SetQueuedSwap(true);
    if (!glq::SwapQueued()) {
        printf("queued swaps: did not turn on\n");
        return 1;
    }
    CreateThread(nullptr, 0, Watchdog, nullptr, 0, nullptr);
    HANDLE window = CreateThread(nullptr, 0, WindowThread, nullptr, 0, nullptr);
    LONG ownHolds = 0, ownUnsettled = 0;
    DWORD ownSince = 0;
    bool ownWaits = false;
    const LONG bad0 = g_bad;
    QueryPerformanceCounter(&t0);
    for (unsigned i = 0; i < frames; i++) {
        for (unsigned k = Rnd() % 40; k; k--, seq++) QA(&Two, seq, seq * 2654435761u);  // a picture's calls
        glq::Swap(nullptr);
        if (i % 97 == 0) glq::WaitSwap();  // as the HOME menu does
        if (i % 61 == 0 || ownWaits) {  // NICECRASH_RENDERTHREAD=0: the writer changes the window itself
            if (!ownWaits) ownSince = GetTickCount(), ownHolds++;  // a new one; else its try at the next retrace
            const bool made = TryChange(Rnd() % 300, ownSince);
            if (!made && !ownWaits) ownUnsettled++;
            ownWaits = !made;
        }
    }
    while (ownWaits) ownWaits = !TryChange(Rnd() % 300, ownSince);  // the writer's last one, at its next retrace
    g_stop = 1;
    WaitForSingleObject(window, INFINITE);
    const unsigned got = QS(&Answer, seq);  // everything before it made, the last swap included
    if (got != (seq ^ 0x5a5a5a5a) || g_next != seq + 1) InterlockedIncrement(&g_bad);
    seq++;
    QueryPerformanceCounter(&t1);
    LONGLONG at;
    const LONG made = glq::SwapsMade(&at);
    const bool swapsOk = !g_swapsInChange && !g_tornReads && made == (LONG)frames && g_swapsCalled == (LONG)frames &&
                         !g_swapsOut && !g_swapHold && g_bad == bad0 && !g_late && !ownWaits;
    printf("queued swaps: %u pictures in %.1f s, %ld made (%ld by SwapsMade); window changes %ld on another thread "
           "(%ld waited for a swap, at most %ld tries), %ld on the writer's (%ld waited); %ld made late (2 s), "
           "%ld swaps made during a change, %ld torn reads, %ld calls out of order: %s\n",
           frames, (t1.QuadPart - t0.QuadPart) / (double)f.QuadPart, (long)g_swapsCalled, (long)made, (long)g_holds,
           (long)g_unsettled, (long)g_maxTries, (long)ownHolds, (long)ownUnsettled, (long)g_late,
           (long)g_swapsInChange, (long)g_tornReads, (long)(g_bad - bad0), swapsOk ? "PASS" : "FAIL");
    return g_bad || g_sum != g_sumWant || !swapsOk ? 1 : 0;
}
