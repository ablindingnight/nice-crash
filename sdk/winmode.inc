// When a window change (style, size, full screen) is made while swaps are queued (sdk/glq.cpp). Included by
// sdk/vi.cpp, and by tools/tests/glq_stress.cpp, which runs it against a test clock and a recorder (--mode-edges).
// Needs before it: sdk/glq.h, g_windowed (the mode now) and ApplyWindowModeNow(windowed) (the change itself).
//
// No swap is made while the window's style and size change: queued swaps are held back (HoldSwaps) and one the GL
// thread is making is let finish first (SwapSettled; at most a refresh). A swap still being made after 100 ms (a
// driver holding it): the change waits. The hold is let go, so the game goes on, and the window thread tries again at
// each of its retraces (Pump), from the second try waiting 250 ms (a swap admitted between two tries). A change
// asked for 2 s ago waits up to 2 s more with the hold kept: no newer swap can be queued then, so a swap still out
// after that has been out over 2 s (queued behind other GL work, or in the driver), and the change goes ahead with
// it, as every change did in 0.6.2. That is logged with the swap's time out, so a real case shows in a player's log.
// A request for the other mode starts its own clock. (With the swap waited for, there is no swap here to wait for.)
#ifndef WINMODE_TICKS
#define WINMODE_TICKS() GetTickCount()
#endif
// A window change that waits for a swap still being made: the mode asked for, since when, tries.
static bool g_modePending, g_modePendingTo;
static DWORD g_modePendingSince;
static int g_modeTries;
static bool WindowedAsked() { return g_modePending ? g_modePendingTo : g_windowed; }
// False: not changed (yet).
static bool TryWindowMode(bool windowed) {
    struct Hold {
        Hold() { glq::HoldSwaps(true); }
        ~Hold() { glq::HoldSwaps(false); }
    } hold;
    const DWORD age = WINMODE_TICKS() - g_modePendingSince;
    if (!glq::SwapSettled(age >= 2000 ? 2000 : g_modeTries > 1 ? 250 : 100)) {
        if (age < 2000) return false;
        fprintf(stderr, "[vi] window change made anyway: a queued swap still out after a 2 s wait (out %lu ms; "
                "change asked for %lu ms ago, %d tries)\n", (unsigned long)glq::SwapOutFor(),
                (unsigned long)(WINMODE_TICKS() - g_modePendingSince), g_modeTries);
        fflush(stderr);
    }
    ApplyWindowModeNow(windowed);
    return true;
}
static void ApplyWindowMode(bool windowed) {
    const bool again = g_modePending && windowed == g_modePendingTo;  // the change that waits, tried again
    g_modePending = false;
    if (!again) g_modePendingSince = WINMODE_TICKS(), g_modeTries = 0;  // a new change: its own clock
    g_modeTries++;
    if (TryWindowMode(windowed)) return;
    g_modePending = true;
    g_modePendingTo = windowed;
    if (!again) fprintf(stderr, "[vi] window change waits for a swap still being made\n");
}
// Pump: a change that waits is tried again.
static void RetryWindowMode() {
    if (!g_modePending) return;
    ApplyWindowMode(g_modePendingTo);
    if (!g_modePending)
        fprintf(stderr, "[vi] window change made after %lu ms, %d tries\n",
                (unsigned long)(WINMODE_TICKS() - g_modePendingSince), g_modeTries);
}
