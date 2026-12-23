// A stress test of the GL thread's queue (sdk/glq.cpp) without OpenGL: the queue is given plain functions to call.
//
//   zig c++ -target x86-windows-gnu -std=c++17 -O2 -w -I sdk tools/tests/glq_stress.cpp -lopengl32 -lgdi32 -o glq_stress.exe
//   (and -target x86_64-windows-gnu: a record's head is 16 bytes there, 8 on the 32-bit game)
//   glq_stress.exe [megabytes of records, default 1500] [waited-for calls in the wake-up test, default 2000000]
//
// It checks: every call arrives once, in order, with its arguments and its copied array intact, across some hundreds
// of trips round the 8 MB ring; a full ring (a slow GL thread) holds the writer back and loses nothing; a call that
// waits returns its result only after everything queued before it; and how often a wait slept past a result that
// had long been there (a lost wake-up, which costs up to the wait's 1 ms timeout).
// Exit code 0 = all of it held.
#include <stdint.h>
#include "glq.cpp"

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
}  // namespace

int main(int argc, char** argv) {
    _putenv("NICECRASH_GLTHREAD=1");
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
    return g_bad || g_sum != g_sumWant ? 1 : 0;
}
