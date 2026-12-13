// Bringing one of our own windows back to the front, for the game and the launcher alike. On Batocera (Wine under
// openbox) a window can be left hidden or behind Wine's desktop, which the player sees as a black screen.
#pragma once
#include <windows.h>

// Restores, shows, raises and focuses w, and asks for a repaint. True when it is now the foreground window: under Wine
// that can take a moment, so a caller may try again.
inline bool RaiseWindowToFront(HWND w) {
    ShowWindow(w, IsIconic(w) ? SW_RESTORE : SW_SHOW);
    SetWindowPos(w, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetForegroundWindow(w);
    SetFocus(w);
    InvalidateRect(w, nullptr, FALSE);
    return GetForegroundWindow() == w;
}

// The game tells the launcher that is waiting for it that the player quit. Sent with RegisterWindowMessageW of this
// name, wParam one of the values below.
#define NICECRASH_END_MSG L"NiceCrashGameEnding"
enum NiceCrashEnd {
    NC_QUIT_GAME = 0,     // "Quit game": the launcher does what it does after any run
    NC_TO_LAUNCHER = 1,   // "Quit to launcher": come back
    NC_EXIT_ALL = 2,      // Select + Start held: close the launcher too (back to Batocera)
};

// Set by the launcher for itself and its games when it was started with --play (Batocera's autorun.cmd): holding
// Select + Start for NICECRASH_EXIT_HOLD_MS then closes everything.
#define NICECRASH_PLAY_ENV "NICECRASH_STARTED_BY_PLAY"
#define NICECRASH_EXIT_HOLD_MS 1500
