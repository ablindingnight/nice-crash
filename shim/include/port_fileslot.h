// File slots: 4-byte pointer slots inside structs that are loaded from the disc (plan B2, handoff/PORT_64BIT_PLAN.md).
//
// Many game files keep offsets inside them that the loader turns into pointers in place ("family B" in
// handoff/PORT_64BIT_PROBE_2026-12-17.md: SOBL, GTEX, MODL, GRAF, ...), and some loaders store a run-time pointer into a
// file struct (a font's outline font, a group's release function). On the Wii and on the 32-bit PC build those slots
// are plain pointers, 4 bytes. On a 64-bit PC a pointer is 8 bytes: the struct would no longer match the file. So the
// port patches give such slots one of the types below, which are always 4 bytes, and keep the original code next to
// them (`#ifndef PORT_FILE_SLOTS ... #else ... #endif`). Port code only: the decomp keeps its pointers.
//
// Three kinds, one per kind of value the slot holds:
//   FileRel<T>  an offset inside the same file, made usable in place by Fix(base, size). The fixed slot holds the
//               distance from the slot itself to the target (self-relative, as Dusklight's offset_ptr.h) with the top
//               bit set as the "already fixed" mark, so a second Fix does nothing. 0 stays null.
//               The slot must not be copied elsewhere after Fix (the distance is from where it sits).
//   GameRef<T>  a run-time pointer into game memory (another resource, a game heap block): a GameAddr
//               (port_gameaddr.h), the decision-log default for pointees in game memory. GameOrExeRef<T>: one that
//               may also point into the exe (a string of the exe's).
//   HostRef<T>  any other run-time pointer (functions in the exe, host heap): a small index into a side table, keyed by
//               the slot's own address so storing again into the same slot reuses its entry.
//
// The switch: PORT_FILE_SLOTS is on for every 64-bit PC build. A 32-bit build can turn it on with
// PORT_CFLAGS=-DPORT_FILE_SLOTS=1 to run the slot code in a real game (the layout is the same: every slot is 4 bytes
// there either way). Off (the 32-bit release), the patched files compile their original code: nothing changes.
//
// Checks (NICECRASH_FILESLOT_CHECK or NICECRASH_GAMEADDR_CHECK, test builds; plan B2a): Fix stops when an offset is
// outside its file (base, size), a slot read before its Fix stops, and every HostRef read checks its table entry
// belongs to that slot. A wrong base or kind gives a pointer that looks valid, which no trap would catch otherwise.
#ifndef PORT_FILESLOT_H
#define PORT_FILESLOT_H

#include <stdint.h>
#include "port_gameaddr.h"

#if !defined(PORT_FILE_SLOTS) && (defined(_WIN64) || defined(__LP64__))
#define PORT_FILE_SLOTS 1
#endif

#if defined(NICECRASH_FILESLOT_CHECK) || defined(NICECRASH_GAMEADDR_CHECK)
#define PORT_FILESLOT_CHECKS 1
#endif

#ifdef __cplusplus
extern "C" {
#endif
// runtime/wiimem.cpp
void port_fileslot_bad(const char* what, const void* slot, uint32_t value, const void* base, uint32_t size);
uint32_t port_hostref_put(const void* slot, const void* p);  // 0 for null
void* port_hostref_get(const void* slot, uint32_t v);
#ifdef __cplusplus
}

extern "C++" {  // a game unit may include this inside an extern "C" block (spu.cpp does)

#define PORT_FILESLOT_FIXED 0x80000000u

template <class T>
struct FileRel {
    uint32_t v;

    // v holds an offset from `base` (0 = null): point the slot at base + v. `size` is the file's size for the range
    // check (0: unknown, no check).
    void Fix(const void* base, uint32_t size) {
        if (v & PORT_FILESLOT_FIXED) return;  // already fixed
        if (v == 0) return;                   // null stays null
#ifdef PORT_FILESLOT_CHECKS
        if (size && v >= size) port_fileslot_bad("offset outside its file", this, v, base, size);
#else
        (void)size;
#endif
        intptr_t d = (intptr_t)((const uint8_t*)base + v) - (intptr_t)this;
#ifdef PORT_FILESLOT_CHECKS
        if (d < -0x40000000 || d >= 0x40000000) port_fileslot_bad("target too far from its slot", this, v, base, size);
#endif
        v = PORT_FILESLOT_FIXED | ((uint32_t)d & 0x7FFFFFFFu);
    }
    T* Get() const {
        if (!(v & PORT_FILESLOT_FIXED)) {
#ifdef PORT_FILESLOT_CHECKS
            if (v) port_fileslot_bad("slot read before its fix-up", this, v, 0, 0);
#endif
            return 0;
        }
        int32_t d = (int32_t)(v << 1) >> 1;  // 31-bit signed distance
        return (T*)((uint8_t*)this + d);
    }
    // Point a slot at another place in the same file, or in game memory within 1 GB of the slot (or null).
    void Set(T* p) {
        if (!p) { v = 0; return; }
        intptr_t d = (intptr_t)p - (intptr_t)this;
#ifdef PORT_FILESLOT_CHECKS
        if (d < -0x40000000 || d >= 0x40000000) port_fileslot_bad("target too far from its slot", this, 0, p, 0);
#endif
        v = PORT_FILESLOT_FIXED | ((uint32_t)d & 0x7FFFFFFFu);
    }
    operator T*() const { return Get(); }
    // The game casts some of these pointers to an integer (an alignment check): (UPtrInt)slot gives the address.
    explicit operator uintptr_t() const { return (uintptr_t)Get(); }
    T* operator->() const { return Get(); }
    T& operator[](int i) const { return Get()[i]; }
    FileRel& operator=(T* p) { Set(p); return *this; }
};

template <class T>
struct GameRef {
    GameAddr v;
    T* Get() const { return (T*)FromGameAddr(v); }
    operator T*() const { return Get(); }
    T* operator->() const { return Get(); }
    // The game casts some slots to the type it reads there ((SkinVtx*)s->verts): a C-style cast to another pointer.
    template <class U> explicit operator U*() const { return (U*)Get(); }
    // The HOME menu library's asserts test a slot's address as a u32 (unsigned long).
    explicit operator unsigned long() const { return v; }
    GameRef& operator=(T* p) { v = ToGameAddr(p); return *this; }
};

// A GameRef that may also be given a pointer into the exe (ToGameOrExeAddr, port_gameaddr.h): keyboard.cpp's key labels,
// the DOL's strings at first and later the game's localized ones, which are the exe's (locale.cpp). Only right while
// game memory sits at its Wii addresses.
template <class T>
struct GameOrExeRef : GameRef<T> {
    static_assert(PORT_GAMEMEM_BASE == 0, "a pointer into the exe is its own game address only with game memory at base 0");
    GameOrExeRef& operator=(T* p) {
        this->v = ToGameOrExeAddr(p);
        return *this;
    }
};

// P is the pointer type itself (a function pointer, say): HostRef<void (*)(int)>.
template <class P>
struct HostRef {
    uint32_t v;
    P Get() const { return (P)port_hostref_get(this, v); }
    operator P() const { return Get(); }
    HostRef& operator=(P p) { v = port_hostref_put(this, (const void*)p); return *this; }
};

static_assert(sizeof(FileRel<char>) == 4 && sizeof(GameRef<char>) == 4 && sizeof(GameOrExeRef<char>) == 4 &&
                  sizeof(HostRef<void*>) == 4,
              "file slots are 4 bytes");
}  // extern "C++"
#endif  // __cplusplus

#endif
