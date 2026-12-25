// GameAddr: a 4-byte "game address", for pointer slots that must stay 4 bytes wide on a 64-bit PC build.
//
// Some structs are read from the disc or written to the save file with their Wii layout (the resource table of
// contents ResEntry, the 8-byte ResData header in front of every resource, the stats name slots). They hold pointers
// that the game fills in at run time, and those pointers always point into game memory (MEM1/MEM2, runtime/wiimem.cpp).
// On a 64-bit build a real pointer there would be 8 bytes and shift everything after it, so the port patches give those
// slots the type GameAddr instead and go through the helpers below (plan: handoff/PORT_64BIT_PLAN.md, decision
// "Family A ... Option 1"). Port code only: the decomp itself keeps its pointers.
//
// A GameAddr is the pointer's offset from PORT_GAMEMEM_BASE. While game memory sits at the Wii's own addresses (today,
// and "Option L" on 64-bit), the base is 0: the stored value is the Wii address itself, exactly what the 32-bit build
// and the Wii store, and the helpers compile to plain casts. Null stays 0 both ways.
//
// NICECRASH_GAMEADDR_CHECK (test builds): ToGameAddr stops with a message when a pointer is outside game memory, which
// a cut-down or wrong pointer would be (ToGameOrExeAddr: outside game memory and the exe).
#ifndef PORT_GAMEADDR_H
#define PORT_GAMEADDR_H

#include <stdint.h>

typedef uint32_t GameAddr;

#ifndef PORT_GAMEMEM_BASE
#define PORT_GAMEMEM_BASE ((uintptr_t)0)
#endif

#ifdef NICECRASH_GAMEADDR_CHECK
#ifdef __cplusplus
extern "C" {
#endif
void port_gameaddr_bad(const void* p);  // runtime/wiimem.cpp: logs the pointer and stops
int port_in_exe(const void* p);         // runtime/wiimem.cpp: inside the exe's own image
#ifdef __cplusplus
}
#endif
// MEM1 and MEM2, cached and uncached views (runtime/wiimem.h).
static inline int PortIsGameMemory(uintptr_t a) {
    return (a >= PORT_GAMEMEM_BASE + 0x80000000u && a < PORT_GAMEMEM_BASE + 0x81800000u) ||
           (a >= PORT_GAMEMEM_BASE + 0xC0000000u && a < PORT_GAMEMEM_BASE + 0xC1800000u) ||
           (a >= PORT_GAMEMEM_BASE + 0x90000000u && a < PORT_GAMEMEM_BASE + 0x94000000u) ||
           (a >= PORT_GAMEMEM_BASE + 0xD0000000u && a < PORT_GAMEMEM_BASE + 0xD4000000u);
}
#endif

static inline GameAddr ToGameAddr(const void* p) {
    if (!p) return 0;
#ifdef NICECRASH_GAMEADDR_CHECK
    if (!PortIsGameMemory((uintptr_t)p)) port_gameaddr_bad(p);
#endif
    return (GameAddr)((uintptr_t)p - PORT_GAMEMEM_BASE);
}

// For a slot that may also hold a pointer into the exe (a string of the exe's that the game stores where the Wii kept
// one of the DOL's): the exe is linked at a fixed base below 4 GiB (tools/gametrial/link64.py), so with game memory at
// its Wii addresses (PORT_GAMEMEM_BASE 0) such a pointer is its own 4-byte game address, as on the 32-bit build. Test
// builds stop for a pointer that is in neither, or for an exe above 4 GiB.
static inline GameAddr ToGameOrExeAddr(const void* p) {
#ifdef NICECRASH_GAMEADDR_CHECK
    if (p && !PortIsGameMemory((uintptr_t)p)) {
        if (PORT_GAMEMEM_BASE != 0 || (uint64_t)(uintptr_t)p >> 32 || !port_in_exe(p)) port_gameaddr_bad(p);
        return (GameAddr)(uintptr_t)p;
    }
#endif
    return ToGameAddr(p);
}

static inline void* FromGameAddr(GameAddr a) {
    return a ? (void*)(PORT_GAMEMEM_BASE + (uintptr_t)a) : (void*)0;
}

#endif
