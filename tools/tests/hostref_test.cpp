// Run via hostref_test.py. The HostRef side table (runtime/wiimem.cpp) with slots in mapped game memory, no game; and
// GameOrExeRef (shim/include/port_fileslot.h) in a check build (NICECRASH_GAMEADDR_CHECK), as keyboard.cpp's labels.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include "wiimem.h"
#include "port_fileslot.h"

extern "C" uint32_t port_hostref_put(const void* slot, const void* p);
extern "C" void* port_hostref_get(const void* slot, uint32_t v);

namespace {
const uint32_t kMax = 4096;  // runtime/wiimem.cpp kHostRefMax
int targets[8];
uint32_t* Slot(uint32_t n) { return (uint32_t*)(uintptr_t)(WII_MEM1_BASE + 0x100000 + 16 * n); }
bool Store(uint32_t n, const void* p) {
    uint32_t v = port_hostref_put(Slot(n), p);
    *Slot(n) = v;  // as HostRef's operator=
    return port_hostref_get(Slot(n), v) == p;
}
}

int main(int argc, char** argv) {
    if (!g_wiimemOk || argc != 2) return 2;
    const std::string test = argv[1];
    if (test == "exe_label" || test == "heap_label" || test == "game_ref_exe") {
        // A key label in game memory: the DOL's string at first (in game memory), then a string of the exe's.
        static const char kExe[] = "DONE";  // as GetLocalizedString's s_lang.buf or "???"
        char* game = (char*)(uintptr_t)(WII_MEM1_BASE + 0x200000);
        strcpy(game, "CAPS");
        if (test == "game_ref_exe") {  // the 0.6.0 slot type: stops at the exe's string
            GameRef<const char>* label = (GameRef<const char>*)(uintptr_t)(WII_MEM1_BASE + 0x200100);
            *label = game;
            *label = kExe;
            return 0;
        }
        GameOrExeRef<const char>* label = (GameOrExeRef<const char>*)(uintptr_t)(WII_MEM1_BASE + 0x200100);
        *label = game;
        const bool fromGame = label->Get() == game && !strcmp(*label, "CAPS");
        if (test == "heap_label") {  // neither game memory nor the exe: stops
            *label = (const char*)malloc(8);
            return 0;
        }
        *label = kExe;
        const bool fromExe = label->Get() == kExe && !strcmp(*label, "DONE");
        *label = nullptr;
        const bool null = label->v == 0 && *label == nullptr;
        std::printf("game_string=%d exe_string=%d null=%d exe_at=%p\n", fromGame, fromExe, null, (const void*)kExe);
        std::puts(fromGame && fromExe && null ? "PASS" : "FAIL");
        return fromGame && fromExe && null ? 0 : 1;
    }
    // The table filled, one slot each.
    bool ok = true;
    for (uint32_t n = 0; n < kMax; n++) ok = ok && Store(n, &targets[n % 8]);
    if (!ok) return 2;
    if (test == "full") {  // every slot still holds its mark: a new slot stops the game, as before
        Store(kMax, &targets[0]);
        return 0;
    }
    if (test == "stale") {  // an old slot's value copied back after its entry went to another slot is not read
        const uint32_t old = *Slot(5);
        *Slot(5) = 0;
        if (!Store(kMax, &targets[1])) return 2;
        *Slot(5) = old;
        port_hostref_get(Slot(5), old);
        return 0;
    }
    if (test != "reuse") return 2;
    // A group's memory freed and used again (its slots overwritten): new slots take those entries.
    for (uint32_t n = 0; n < 100; n++) *Slot(n * 7) = 0;
    uint32_t taken = 0;
    for (uint32_t n = 0; n < 100; n++) taken += Store(kMax + n, &targets[n % 8]);
    // The same slot again reuses its own entry, and every slot still marked reads its own pointer.
    const bool again = Store(kMax, &targets[3]) && Store(kMax + 99, &targets[2]);
    uint32_t live = 0, liveOk = 0;
    for (uint32_t n = 0; n < kMax; n++) {
        if (n % 7 == 0 && n < 700) continue;
        live++;
        liveOk += port_hostref_get(Slot(n), *Slot(n)) == &targets[n % 8];
    }
    std::printf("new_slots_taken=%u/100 same_slot_again=%d live_read=%u/%u\n", taken, again, liveOk, live);
    std::puts(taken == 100 && again && liveOk == live ? "PASS" : "FAIL");
    return taken == 100 && again && liveOk == live ? 0 : 1;
}
