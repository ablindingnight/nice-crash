// Wii memory at its real addresses. A 32-bit large-address-aware process on 64-bit Windows owns the whole
// 4 GB, so MEM1 (24 MB) and MEM2 (64 MB) are mapped where the game was built to find them:
//   MEM1 cached 0x80000000 and uncached 0xC0000000 (two views of one section: real aliases, as on the Wii)
//   MEM2 cached 0x90000000 and uncached 0xD0000000
// plus the hardware register pages as plain memory (0xCC000000 CP/PE/VI/PI/MI/DSP, 0xCD000000 Hollywood), so
// SDK code that programs registers runs; the host layer interprets what matters (sdk/), the rest is ignored.
// Fixed-address reads in game code (OS globals such as the bus clock at 0x800000F8) work unchanged, and the OS
// arena functions hand out these ranges to the game's heaps.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "wiimem.h"

static void Put32(u32 addr, u32 v) { *(volatile u32*)(uintptr_t)addr = v; }

bool g_wiimemOk;

static void Fail(const char* what, u32 addr, u32 size) {
    DWORD err = GetLastError();
#ifdef _WIN64
    fprintf(stderr, "[wiimem] 64-bit Nice Crash could not map %s at 0x%08X (Windows error %lu). "
                    "The game needs this address range to start.\n", what, addr, err);
#else
    fprintf(stderr, "[wiimem] could not map %s at 0x%08X (error %lu). The exe must be 32-bit, /LARGEADDRESSAWARE, "
                    "/DYNAMICBASE:NO, on 64-bit Windows.\n", what, addr, err);
#endif
    // Report the first occupied part of the range. A private reservation has no file name.
    for (u32 a = addr; a - addr < size;) {
        MEMORY_BASIC_INFORMATION mi;
        if (!VirtualQuery((void*)(uintptr_t)a, &mi, sizeof mi)) break;
        if (mi.State != MEM_FREE) {
            char name[MAX_PATH] = "";
            if (!GetModuleFileNameA((HMODULE)mi.AllocationBase, name, sizeof name))
                K32GetMappedFileNameA(GetCurrentProcess(), mi.BaseAddress, name, sizeof name);
#ifdef _WIN64
            fprintf(stderr, "[wiimem] 0x%08X is already in use%s%s\n", a, name[0] ? " by " : "", name);
#else
            fprintf(stderr, "[wiimem] 0x%08X is already used by %s\n", a,
                    name[0] ? name : (mi.Type == MEM_IMAGE ? "a program file" : "memory another program put there"));
#endif
            break;
        }
        u32 next = (u32)((uintptr_t)mi.BaseAddress + mi.RegionSize);
        if (next <= a) break;
        a = next;
    }
    fflush(stderr);
    exit(98);
}

static void MapTwice(const char* what, u32 cached, u32 uncached, u32 size) {
    HANDLE sec = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, size, nullptr);
    if (!sec) Fail(what, cached, size);
    if (MapViewOfFileEx(sec, FILE_MAP_ALL_ACCESS, 0, 0, size, (void*)(uintptr_t)cached) != (void*)(uintptr_t)cached)
        Fail(what, cached, size);
    if (MapViewOfFileEx(sec, FILE_MAP_ALL_ACCESS, 0, 0, size, (void*)(uintptr_t)uncached) != (void*)(uintptr_t)uncached)
        Fail(what, uncached, size);
}

static void MapPlain(const char* what, u32 addr, u32 size) {
    if (VirtualAlloc((void*)(uintptr_t)addr, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) != (void*)(uintptr_t)addr)
        Fail(what, addr, size);
}

#ifdef _WIN64
// Test only. Keep newly allocated host addresses out of the range of a Wii
// pointer. Existing mappings (including the CRT heap) must stay where they are.
static DWORD WINAPI CheckWorkerStack(void*) {
    int local;
    fprintf(stderr, "[highaddr] worker stack %p\n", (void*)&local);
    return (uintptr_t)&local >> 32 ? 0 : 1;
}

static void TestHighAddresses() {
    const char* enable = getenv("NICECRASH_HIGHADDR");
    if (!enable || strcmp(enable, "1")) return;
    SYSTEM_INFO sys;
    GetSystemInfo(&sys);
    const uintptr_t limit = 1ULL << 32;
    const uintptr_t mask = sys.dwAllocationGranularity - 1;
    size_t reserved = 0;
    for (uintptr_t a = (uintptr_t)sys.lpMinimumApplicationAddress; a < limit;) {
        MEMORY_BASIC_INFORMATION m;
        if (!VirtualQuery((void*)a, &m, sizeof m) || !m.RegionSize) {
            fprintf(stderr, "[highaddr] query failed at %p\n", (void*)a);
            exit(97);
        }
        uintptr_t end = (uintptr_t)m.BaseAddress + m.RegionSize;
        if (end > limit) end = limit;
        uintptr_t start = (a + mask) & ~mask;
        if (m.State == MEM_FREE && start < end) {
            // Reserve address space only. Windows releases it at process exit.
            if (!VirtualAlloc((void*)start, end - start, MEM_RESERVE, PAGE_NOACCESS)) {
                fprintf(stderr, "[highaddr] reserve failed at %p, error %lu\n", (void*)start, GetLastError());
                exit(97);
            }
            reserved += end - start;
        }
        a = end;
    }

    HANDLE heap = HeapCreate(0, 0, 0);
    void* block = heap ? HeapAlloc(heap, 0, 64) : nullptr;
    void* small = malloc(64);
    void* big = malloc(8 << 20);
    void* pages = VirtualAlloc(nullptr, 32 << 20, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    fprintf(stderr, "[highaddr] reserved %zu MiB, main stack %p, exe %p, existing malloc %p, "
                    "new heap block %p, large malloc %p, VirtualAlloc %p\n",
            reserved >> 20, (void*)&sys, (void*)&g_wiimemOk, small, block, big, pages);
    HANDLE thread = CreateThread(nullptr, 0, CheckWorkerStack, nullptr, 0, nullptr);
    DWORD result = 1;
    if (thread) {
        if (WaitForSingleObject(thread, 10000) == WAIT_OBJECT_0) GetExitCodeThread(thread, &result);
        CloseHandle(thread);
    }
    bool ok = !result && (uintptr_t)block >= limit && (uintptr_t)big >= limit && (uintptr_t)pages >= limit;
    if (heap) HeapDestroy(heap);
    free(small);
    free(big);
    if (pages) VirtualFree(pages, 0, MEM_RELEASE);
    fprintf(stderr, "[highaddr] probe %s\n", ok ? "passed" : "failed");
    fflush(stderr);
    if (!ok) exit(97);
}
#endif

__attribute__((constructor(102))) static void MapWiiMemory() {
    MapTwice("MEM1", WII_MEM1_BASE, WII_MEM1_UNCACHED, WII_MEM1_SIZE);
    MapTwice("MEM2", WII_MEM2_BASE, WII_MEM2_UNCACHED, WII_MEM2_SIZE);
    MapPlain("hardware registers", 0xCC000000u, 0x10000);
    MapPlain("Hollywood registers", 0xCD000000u, 0x10000);
    MapPlain("locked cache", 0xE0000000u, 0x4000);  // the L1 data cache locked as 16 KB scratch (LCEnable)
    // One readable page after each view of MEM1 and MEM2: the fast vertex reader takes whole words (sdk/gxvertex.inc),
    // so a display list whose last vertex ends at the very top of memory is read up to 3 bytes further. If the page
    // cannot be had, nothing is lost.
    const u32 ends[] = {WII_MEM1_BASE + WII_MEM1_SIZE, WII_MEM1_UNCACHED + WII_MEM1_SIZE, WII_MEM2_BASE + WII_MEM2_SIZE, WII_MEM2_UNCACHED + WII_MEM2_SIZE};
    for (u32 end : ends)
        VirtualAlloc((void*)(uintptr_t)end, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READONLY);
#ifdef _WIN64
    TestHighAddresses();
#endif
    // OS globals the game reads directly (values as on retail Wii hardware).
    Put32(0x80000028, WII_MEM1_SIZE);  // physical MEM1 size
    Put32(0x800000F0, WII_MEM1_SIZE);  // simulated memory size
    Put32(0x800000F8, 243000000);      // bus clock (OS_BUS_CLOCK)
    Put32(0x800000FC, 729000000);      // core clock
    Put32(0x80003118, WII_MEM2_SIZE);  // MEM2 physical size
    g_wiimemOk = true;
}

// shim/include/port_gameaddr.h, test builds (NICECRASH_GAMEADDR_CHECK): a pointer about to be stored as a 4-byte game
// address is outside game memory, so it would come back as a different pointer. Name it and stop.
extern "C" void port_gameaddr_bad(const void* p) {
    fprintf(stderr, "[wiimem] %p is not in game memory and cannot be kept as a 4-byte game address\n", p);
    fflush(stderr);
    abort();
}

// shim/include/port_gameaddr.h ToGameOrExeAddr: is p inside the exe's own image (its strings, its statics)?
extern "C" IMAGE_DOS_HEADER __ImageBase;
extern "C" int port_in_exe(const void* p) {
    const uintptr_t base = (uintptr_t)&__ImageBase;
    const IMAGE_NT_HEADERS* nt = (const IMAGE_NT_HEADERS*)(base + __ImageBase.e_lfanew);
    return (uintptr_t)p >= base && (uintptr_t)p - base < nt->OptionalHeader.SizeOfImage;
}

// shim/include/port_fileslot.h: a file slot holds something it cannot (test builds), or a HostRef table problem.
extern "C" void port_fileslot_bad(const char* what, const void* slot, uint32_t value, const void* base, uint32_t size) {
    fprintf(stderr, "[fileslot] %s: slot %p value 0x%08X file %p size 0x%X\n", what, slot, value, base, size);
    fflush(stderr);
    abort();
}

// HostRef side table: entry i (1-based in the slot, with the top bit as the "ours" mark) remembers the slot that owns it
// and the pointer. One entry per slot address: storing into the same slot again reuses it, so a file that is loaded
// again at the same place does not grow the table. A few hundred slots at most (fonts, collision groups).
// A file loaded somewhere else each time (a SOBL group in a heap block) would add an entry each load: when the table is
// full, an entry whose slot no longer holds its mark goes to the new slot. That slot was overwritten or its memory was
// freed and used again, so nothing can read through it any more (port_hostref_get checks the slot), and a copy of the
// old value elsewhere was never readable (another slot). Only slots in game memory are looked at, always mapped; put
// writes the mark itself, under the lock, so a new entry is never taken before its slot holds it.
namespace {
struct HostRefEntry { const void* slot; const void* p; };
const uint32_t kHostRefMax = 4096;
HostRefEntry g_hostRefs[kHostRefMax];
uint32_t g_hostRefCount;
SRWLOCK g_hostRefLock = SRWLOCK_INIT;

bool InGameMemory(uintptr_t a) {
    const uintptr_t at[] = {WII_MEM1_BASE, WII_MEM1_UNCACHED, WII_MEM2_BASE, WII_MEM2_UNCACHED};
    const uintptr_t size[] = {WII_MEM1_SIZE, WII_MEM1_SIZE, WII_MEM2_SIZE, WII_MEM2_SIZE};
    for (int k = 0; k < 4; k++)
        if (a >= at[k] && a <= at[k] + size[k] - 4) return true;
    return false;
}

// Entry i's slot no longer holds its mark (see above). Called with the lock held.
bool HostRefGone(uint32_t i) {
    const uintptr_t a = (uintptr_t)g_hostRefs[i].slot;
    return InGameMemory(a) && *(volatile const uint32_t*)a != (0x80000000u | (i + 1));
}
}

extern "C" uint32_t port_hostref_put(const void* slot, const void* p) {
    AcquireSRWLockExclusive(&g_hostRefLock);
    uint32_t i = 0;
    while (i < g_hostRefCount && g_hostRefs[i].slot != slot) i++;
    if (i == g_hostRefCount) {
        if (!p) { ReleaseSRWLockExclusive(&g_hostRefLock); return 0; }
        if (g_hostRefCount == kHostRefMax) {
            i = 0;
            while (i < kHostRefMax && !HostRefGone(i)) i++;
            if (i == kHostRefMax) port_fileslot_bad("host pointer table full", slot, 0, p, 0);
        } else {
            g_hostRefCount++;
        }
    }
    g_hostRefs[i].slot = slot;
    g_hostRefs[i].p = p;
    const uint32_t v = p ? (0x80000000u | (i + 1)) : 0;
    *(volatile uint32_t*)slot = v;  // HostRef's operator= stores the same again
    ReleaseSRWLockExclusive(&g_hostRefLock);
    return v;
}

extern "C" void* port_hostref_get(const void* slot, uint32_t v) {
    // No mark: the slot still holds what the file had (never stored by the game): null, as a fresh slot.
    if (!(v & 0x80000000u)) return 0;
    uint32_t i = (v & 0x7FFFFFFFu) - 1;
    AcquireSRWLockShared(&g_hostRefLock);
    bool ok = i < g_hostRefCount && g_hostRefs[i].slot == slot;
    const void* p = ok ? g_hostRefs[i].p : 0;
    ReleaseSRWLockShared(&g_hostRefLock);
    if (!ok) port_fileslot_bad("host slot names a table entry that is not its own (copied or overwritten)", slot, v, 0, 0);
    return (void*)p;
}
