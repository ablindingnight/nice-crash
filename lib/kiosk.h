// A console-like run under Wine (Batocera): the only case where the game and the launcher work around Wine's focus
// reports (count as focused when Wine shows no foreground window or its own desktop window, and bring their window
// back to the front). On a normal Linux desktop (Steam Deck desktop mode, Lutris, plain Wine) those workarounds would
// keep the game from pausing or muting in the background and could take the focus from other programs, so there the
// Windows behaviour stays.
// NICECRASH_KIOSK=1|0 is the only override. NICECRASH_PORTABLE (where saves live, lib/portconfig on feat/batocera-m1)
// is deliberately not read: a Batocera player keeping saves in the Wine profile (PORTABLE=0) still needs these
// workarounds, and a desktop player keeping saves beside the game (PORTABLE=1) must not get them.
#pragma once
#include <windows.h>
#include <cstdlib>
#include <cstring>
#include <string>

namespace kiosk {

inline bool UnderWine() {
    HMODULE nt = GetModuleHandleA("ntdll.dll");
    return nt && GetProcAddress(nt, "wine_get_version");
}

struct Answer {
    bool on;
    const char* why;  // for the log
    // Batocera's own signs (or the override): a start from its menu, often with a pad only, where nobody may be able
    // to answer a box. A portable install under Wine is not one by itself: a Steam Deck's desktop, Lutris and plain
    // Wine have a keyboard and a pointer.
    bool console;
};

inline Answer Decide() {
    const char* force = getenv("NICECRASH_KIOSK");
    if (force && !strcmp(force, "1")) return {true, "NICECRASH_KIOSK=1", true};
    if (force && !strcmp(force, "0")) return {false, "NICECRASH_KIOSK=0", false};
    if (!UnderWine()) return {false, "not under Wine", false};
    // Batocera's autorun starts the launcher with --play, which sets this for itself and its games (feat/batocera-m1).
    const char* play = getenv("NICECRASH_STARTED_BY_PLAY");
    if (play && play[0] && strcmp(play, "0")) return {true, "started with --play", true};
    // The install folder: the exe's, or its parent for <install>\build\*.exe.
    char exe[MAX_PATH * 2];
    DWORD n = GetModuleFileNameA(nullptr, exe, sizeof exe);
    if (n && n < sizeof exe) {
        std::string d = exe;
        size_t cut = d.find_last_of("\\/");
        if (cut != std::string::npos) {
            d.resize(cut);
            cut = d.find_last_of("\\/");
            if (cut != std::string::npos && !_stricmp(d.c_str() + cut + 1, "build")) d.resize(cut);
            // Batocera's Windows games are folders named <name>.pc.
            if (d.size() > 3 && !_stricmp(d.c_str() + d.size() - 3, ".pc")) return {true, "a Batocera .pc folder", true};
            if (GetFileAttributesA((d + "\\portable.txt").c_str()) != INVALID_FILE_ATTRIBUTES)
                return {true, "a portable install (portable.txt)", false};
        }
    }
    return {false, "a Wine desktop run (no --play, no .pc folder, no portable.txt)", false};
}

// Decided once per process (thread-safe).
inline const Answer& Get() {
    static const Answer a = Decide();
    return a;
}
inline bool Active(const char** why = nullptr) {
    const Answer& a = Get();
    if (why) *why = a.why;
    return a.on;
}
// May nobody be there to answer a box? (Not the same question as Active: see Answer::console.)
inline bool Console() { return Get().console; }

}  // namespace kiosk
