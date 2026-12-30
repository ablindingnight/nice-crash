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

}  // namespace modes
