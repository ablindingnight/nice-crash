// Which starts of NiceCrash.exe have no window of their own (host/src/main.cpp lists them all). Another program may be
// waiting for their lines, or nobody is watching at all: nothing may ask a question there. The launcher's window
// (a plain start, --play, --after-update) and the viewer's are not among them.
#pragma once
#include <cstring>

namespace modes {

inline bool Windowless(const char* first) {
    static const char* const names[] = {"--ui-shot", "--enhance",  "--report",  "--music",   "--ui-cues",     "--start-test",
                                        "--judge",   "--move-data", "--setup",   "--prepare", "--launch-game", "--update"};
    if (!first) return false;
    for (const char* n : names)
        if (!strcmp(first, n)) return true;
    return false;
}

// May nobody be there to answer a box at this start? The modes without a window; and --play under Wine or Proton,
// which is Batocera's menu or a Steam Deck's Gaming Mode, often with a pad only. The games --play starts know it from
// the variable they are given (lib/kiosk.h, Console); the launcher itself is asked here, before anything else runs.
inline bool NobodyToAsk(const char* first, bool underWine) {
    return Windowless(first) || (underWine && first && !strcmp(first, "--play"));
}

}  // namespace modes
