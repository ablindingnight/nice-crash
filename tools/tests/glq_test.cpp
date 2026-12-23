// Built by glq_test.py. The real queue runs on Windows, with no GL context.
#include <windows.h>
#include <GL/gl.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); ExitProcess(1); } } while (0)

bool sdk_draw_thread_setting() { return false; }
void sdk_prof_thread(const char*) {}
void sdk_thread_meter(const char*) {}
void sdk_game_thread_priority() {}
extern "C" void port_stack_here(const char*) {}

static bool fault(const char* name) {
    const char* requested = std::getenv("TEST_GLQ_FAIL");
    return requested && !std::strcmp(requested, name);
}
static HANDLE WINAPI createWorker(LPSECURITY_ATTRIBUTES a, SIZE_T n, LPTHREAD_START_ROUTINE fn,
                                  void* arg, DWORD flags, DWORD* id) {
    if (!fault("thread")) return CreateThread(a, n, fn, arg, flags, id);
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return nullptr;
}
static volatile LONG ready;
static DWORD owner;
static int finishes;
static void WINAPI finishGpu() {
    CHECK(owner == GetCurrentThreadId());
    ++finishes;
    InterlockedExchange(&ready, 1);
}

// Substitute at the driver boundary. GLQ_CORE generates glq_finishGpu in this translation unit.
#define CreateThread createWorker
#define glFinish finishGpu
#include "glq.cpp"
#undef glFinish
#undef CreateThread
#define glFinish glq_finishGpu
#include "gxsync.h"
#undef glFinish

#define s_fence x_glFenceSync
#define s_wait x_glClientWaitSync
#define s_del x_glDeleteSync
#include "ring.inc"

enum Scenario { Missing, TimedOut, Retry, Failed, Already, Satisfied };
static Scenario scenario;
static int waits, deletes;
static unsigned token;
static void* WINAPI makeFence(GLenum, GLbitfield) {
    owner = GetCurrentThreadId();
    return scenario == Missing ? nullptr : &token;
}
static GLenum WINAPI waitFence(void* handle, GLbitfield flags, GLuint64_ timeout) {
    CHECK(handle == &token && flags == 1 && timeout && GetCurrentThreadId() == owner);
    ++waits;
    if (scenario == TimedOut || (scenario == Retry && waits == 1)) return 0x911b;
    if (scenario == Failed) return 0x911d;
    InterlockedExchange(&ready, 1);
    return scenario == Already ? 0x911a : 0x911c;
}
static void WINAPI deleteFence(void* handle) {
    CHECK(handle == &token && ready && owner == GetCurrentThreadId());
    ++deletes;
}
static void checkCompletion(Scenario test, bool readback) {
    scenario = test;
    waits = deletes = finishes = 0;
    InterlockedExchange(&ready, 0);
    if (readback) {
        struct { void* fence; } pc{s_fence(0x9117, 0)};
        auto p_wait2 = s_wait;
        auto p_delSync2 = s_del;
#include "readback.inc"
    } else {
        Ring ring{};
        ring.Leave(0);
        ring.Enter(0);
        CHECK(!ring.fence[0]);
    }
    // Check before draining queued deletes. The caller can use the mapping right now.
    CHECK(InterlockedCompareExchange(&ready, 0, 0) == 1);
    if (On()) Finish();
    CHECK((owner != GetCurrentThreadId()) == On());
    CHECK(waits == (test == Missing ? 0 : test == TimedOut || test == Retry ? 2 : 1));
    CHECK(deletes == (test == Missing ? 0 : 1));
    CHECK(finishes == (test == Missing || test == TimedOut || test == Failed));
}

// First occupy every slot and one real handle. Reissue immediately after each slot delete.
// The driver must still see exactly one wait and one delete per unique handle, in order.
static int created, checked, freed;
static int live[513];
static void* WINAPI makeUnique(GLenum, GLbitfield) {
    CHECK(created < 513);
    return &live[created++];
}
static GLenum WINAPI waitUnique(void* handle, GLbitfield, GLuint64_) {
    CHECK(checked < created && handle == &live[checked] && !live[checked]);
    live[checked++] = 1;
    return 0x911c;
}
static void WINAPI deleteUnique(void* handle) {
    CHECK(freed < checked && handle == &live[freed] && live[freed] == 1);
    live[freed++] = 2;
}
static void checkSlots() {
    r_glFenceSync = makeUnique;
    r_glClientWaitSync = waitUnique;
    r_glDeleteSync = deleteUnique;
    void *handles[257], *reuse[256];
    for (auto& h : handles) h = s_fence(0x9117, 0);
    if (On()) CHECK(!g_nFenceFree && !IsSlot(handles[256]));
    for (int i = 0; i < 257; ++i) {
        s_wait(handles[i], 1, 1000000000ull);
        s_del(handles[i]);
        if (i < 256) {
            reuse[i] = s_fence(0x9117, 0);
            if (On()) CHECK(reuse[i] == handles[i]);
        }
    }
    for (auto h : reuse) {
        s_wait(h, 1, 1000000000ull);
        s_del(h);
    }
    if (On()) Finish();
    CHECK(created == 513 && checked == created && freed == created);
    if (On()) CHECK(g_nFenceFree == 256);
}

int main() {
    r_glFenceSync = makeFence;
    r_glClientWaitSync = waitFence;
    r_glDeleteSync = deleteFence;
    for (auto test : {Missing, TimedOut, Retry, Failed, Already, Satisfied}) {
        checkCompletion(test, false);
        checkCompletion(test, true);
    }
    checkSlots();
    std::puts("PASS: 12 completion cases and 513 fence lifetimes");
}
