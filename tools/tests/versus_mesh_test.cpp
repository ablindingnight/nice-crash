// Synthetic unit test: link only the port-prepared mem.cpp object with test arena and log stubs.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#define NICECRASH_GAMEADDR_CHECK
#include "port_fileslot.h"
#define ENSURE(x)                                                                                                  \
    do {                                                                                                           \
        if (!(x)) {                                                                                                \
            fprintf(stderr, "FAIL %d %s\n", __LINE__, #x);                                                         \
            ExitProcess(2);                                                                                        \
        }                                                                                                          \
    } while (0)
extern unsigned char gMemEnabled, gNextAllocFromMem2;
extern int gNextAllocAlign;
int InitializeMemorySystem(unsigned);
void ShutdownMemorySystems();
struct ModuleTag;
void RegisterModuleTag(ModuleTag*) {}
void UseMem2ForNextAlloc();
void SetMemAlignment(int);
int GetHeapUsedBytes(int);
void* MemAlloc(const char*, unsigned);
void MemFreeType1(void*);
void* operator new(size_t, const char*);
void ProfOnMemOp() {}
void DebugPrint(const char*, ...) {}
void BusyWaitMilliseconds(int) {}
void GamePanic(const char* fmt, ...) {
    fprintf(stderr, "PANIC: %s\n", fmt);
    ExitProcess(43);
}
extern "C" void port_host_free(void* p, void*) {
    free(p);
}
extern "C" void port_gameaddr_bad(const void*) {
    ExitProcess(3);
}
void GetMemoryArena(int id, void** start, unsigned* size) {
    *size = 2u << 20;
    void* want = (void*)(uintptr_t)(id ? 0x90000000u : 0x80000000u);
    *start = VirtualAlloc(want, *size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    ENSURE(*start == want);
}
static_assert(sizeof(GameRef<unsigned char>) == 4);
unsigned char* request(int bytes, const char* name) {
    UseMem2ForNextAlloc();
    auto ptr = (unsigned char*)operator new(bytes, name);
    ENSURE(!gNextAllocFromMem2 && !gNextAllocAlign);
    ENSURE((uintptr_t)ptr >= 0x90000000u && (uintptr_t)ptr < 0x90200000u && !((uintptr_t)ptr & 63));
    for (int k = 0; k < bytes; k++)
        ENSURE(ptr[k] == 0xe3);
    return ptr;
}
struct Mesh {
    GameRef<unsigned char> pins, links;
    int a, b;
    unsigned char color;
    void make(int p, int l, int n) {
        a = p;
        b = l;
        color = (n % 200) + 1;
        pins = request(p, "carmesh pins");
        links = request(l, "carmesh links");
        memset(pins.Get(), color, p);
        memset(links.Get(), color, l);
    }
    void check() {
        for (int i = 0; i < a; i++)
            ENSURE(pins.Get()[i] == color);
        for (int i = 0; i < b; i++)
            ENSURE(links.Get()[i] == color);
    }
    void release() {
        check();
        operator delete(pins.Get());
        operator delete(links.Get());
        pins = (unsigned char*)nullptr;
        links = (unsigned char*)nullptr;
    }
};

void play(bool fixed, int loops) {
    Mesh m[2]{};
    m[0].make(48, 32, 0);
    m[1].make(48, 32, 1);
    const int initial = GetHeapUsedBytes(1);
    ENSURE(initial == 512);
    // Two 48/32 pairs at entry. From retrace 3600, P1 and P2 alternate every 150 retraces.
    // One cycle has three 48/32 replacements and one 96/64 replacement (P2's right turn).
    int peak = initial, expected = initial;
    for (int n = 0; n < loops; ++n) {
        Mesh& truck = m[n % 2];
        bool large = n % 4 == 1;
        truck.release();
        truck.make(large ? 96 : 48, large ? 64 : 32, n + 2);
        m[0].check();
        m[1].check();
        expected += large ? 320 : 256;
        int now = GetHeapUsedBytes(1);
        if (now > peak)
            peak = now;
        if (fixed)
            ENSURE(now <= initial + 64);
        else
            ENSURE(now == expected);
    }
    int final = GetHeapUsedBytes(1);
    ENSURE(final == (fixed ? initial : expected));
    m[0].release();
    m[1].release();
    ENSURE(GetHeapUsedBytes(1) == 0);
    printf("PASS %s swaps=%d initial=%d peak=%d final=%d growth=%d released=%d\n", fixed ? "reuse" : "base", loops,
           initial, peak, final, final - initial, GetHeapUsedBytes(1));
}

void controls(bool corrupt) {
    auto low = request(48, "carmesh pins");
    auto high = request(32, "other");
    operator delete(low);
    if (corrupt) {
        low[48] ^= 1;
        request(48, "carmesh pins");
        ExitProcess(4);
    }
    auto other = request(48, "other");
    auto different = request(48, "carmesh links");
    auto sameRounded = request(32, "carmesh pins");
    UseMem2ForNextAlloc();
    auto typed = MemAlloc("carmesh pins", 48);
    SetMemAlignment(256);
    auto aligned = request(48, "carmesh pins");
    ENSURE(!((uintptr_t)aligned & 255) && aligned != low);
    auto match = request(48, "carmesh pins");
    ENSURE(match == low && other != low && different != low && sameRounded != low && typed != low);
    auto again = request(48, "carmesh pins");
    ENSURE(again != low);
    operator delete(match);
    operator delete(other);
    operator delete(different);
    operator delete(sameRounded);
    MemFreeType1(typed);
    operator delete(again);
    operator delete(aligned);
    operator delete(high);
    ENSURE(GetHeapUsedBytes(1) == 0);
    // The footer of a multiple-of-64 request shares the following block's first cookie.
    low = request(64, "carmesh links");
    high = request(64, "other");
    operator delete(low);
    auto link = request(64, "carmesh links");
    ENSURE(link == low);
    memset(link, 0xa7, 64);
    operator delete(link);
    operator delete(high);
    ENSURE(GetHeapUsedBytes(1) == 0);
    void* first = operator new(48, "carmesh pins");
    void* keep = operator new(48, "other");
    operator delete(first);
    void* next = operator new(48, "carmesh pins");
    ENSURE(first != next && GetHeapUsedBytes(0) == 384);
    operator delete(keep);
    operator delete(next);
    ENSURE(GetHeapUsedBytes(0) == 0);
    puts("PASS tag, request, type, live block, alignment, shared 64-byte footer, MEM1 and full collapse");
}
int main(int argc, char** argv) {
    ENSURE(InitializeMemorySystem(0));
    gMemEnabled = 1;
    bool fixed = argc > 1;
    if (argc == 3)
        controls(true);
    play(fixed, 100);
    if (fixed)
        controls(false);
    ShutdownMemorySystems();
    return 0;
}
