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

// The game tells the launcher that is waiting for it that the player quit from its menu (wParam 1: "Quit to launcher",
// so come back; 0: "Quit game"). Sent with RegisterWindowMessageW of this name.
#define NICECRASH_END_MSG L"NiceCrashGameEnding"
