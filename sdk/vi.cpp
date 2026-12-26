// Host SDK: VI (video interface). Owns the game window and the 60 Hz retrace: VIWaitForRetrace interprets the
// frame's GX commands, presents, paces to 59.94 Hz, pumps window messages and runs the retrace callbacks, giving
// the Wii "CPU" to other game threads while it waits (as a thread blocked on retrace does on the Wii).
#define WIN32_LEAN_AND_MEAN
extern "C" const char* sdk_log_stamp(void);
#include <windows.h>
#include <GL/gl.h>
#include "glq.h"  // after gl.h: the calls go through the GL thread's wrappers
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <climits>
#include <cstring>
#include "gxinterp.h"
#include "renderthread.h"
#include "xfb.h"
#include "project.h"
#include "sdk.h"
void sdk_tl(const char* what, int v);  // sdk/renderthread.cpp (NICECRASH_TIMELINE)
void sdk_tl_stall(double lateMs);      // sdk/renderthread.cpp (NICECRASH_STALLLOG)
#include "hostcfg.h"
#include <shlobj.h>
#include <mmsystem.h>
#include <dwmapi.h>
#include <string>
#include <atomic>
#include "kiosk.h"
#include <vector>
#include "settings.h"
#include "texpack.h"
void gxr_job_done();  // sdk/gxrender.cpp
extern "C" void port_trace(const char* what, unsigned a, unsigned b);  // runtime/trace.cpp (NICECRASH_TRACE)

void sdk_cpu_release();
void sdk_cpu_acquire();
void sdk_cpu_let_in();
void sdk_no_power_saving();       // sdk/thread.cpp
void sdk_game_thread_priority();
void sdk_ax_tick();
void sdk_ax_skipped(int n);
void sdk_ax_count_pause();
void gxt_active_texture(int unit);  // sdk/gxtev.cpp
void gxr_drawlog_dump(const char* path);  // sdk/gxrender.cpp (NICECRASH_FLASHDRAWS)
void gxr_gpu_mark(const char* label);  // sdk/gxrender.cpp (NICECRASH_GPUTIME)

typedef void (*VIRetraceCallback)(u32 retraceCount);

static HWND g_hwnd;
static HDC g_dc;
static HGLRC g_rc;
static int g_w = 640, g_h = 480;
static VIRetraceCallback g_pre, g_post;
static u32 g_retrace;
static u32 g_copyCallsSinceRetrace;  // GXCopyDisp calls since the last retrace (frame pacing)
static volatile u32 g_shown;  // pictures shown (NICECRASH_SPEEDLOG)
static u32 g_copiesSinceRetrace;  // display copies since the last retrace (frame pacing, GXFlush)
extern "C" void sdk_vi_note_copy() { g_copiesSinceRetrace++; }  // sdk/gxrender.cpp, at each display copy
static u32 sdk_vi_copies_since_retrace() { return g_copiesSinceRetrace; }
static bool g_black = true;
static void* g_nextFb;
static LARGE_INTEGER g_freq, g_last;
// The retraces' rate this run: display.frame_rate, or the display's own while the V-sync lock is on (VLockStart). Set
// when the window is made, before the first retrace; the sound (sdk/ax.cpp) makes its samples by it.
static bool g_frame60;
bool sdk_vi_frame60() { return g_frame60; }
static DWORD g_windowThread;  // the thread that made the window: only it can pump its messages
void sdk_input_motors_hold(bool hold);  // sdk/input.cpp: rumble off while the game is held

static void ApplyWindowMode(bool windowed);
static bool g_windowed;
// A window change that waits for a swap still being made (ApplyWindowMode): the mode asked for, since when, tries.
static bool g_modePending, g_modePendingTo;
static DWORD g_modePendingSince;
static int g_modeTries;
static bool WindowedAsked() { return g_modePending ? g_modePendingTo : g_windowed; }
// Borderless: rows of the window above the monitor's top edge. A window that covers the monitor exactly is taken for an
// exclusive full-screen one by graphics drivers (NVIDIA), and the screen then blinks at every Alt+Tab; one row more and
// it stays an ordinary window. Above the top, because OpenGL counts rows from the bottom: the picture needs no shift.
// "Full screen" still covers it exactly. Not under Wine, where the window manager has its own ideas.
static int g_overTop;

// ---- focus ----
// Keyboard, player 1's pad, audio.mute_unfocused and game.pause_unfocused all follow "the game window has the focus".
// Under Wine/Proton (Linux, Steam Deck, Batocera) the foreground window is what the X11/Wayland window manager tells
// Wine; with no window manager (a console-like setup) or one Wine doesn't follow, our window may never be reported as
// foreground, and the game would be deaf, mute and paused for good. So in a Batocera run under Wine (lib/kiosk.h: started
// with --play, a .pc folder or a portable install) the game also counts as focused when no window at all is foreground,
// when Wine's own desktop window is, or while Wine has never once reported ours (focus never arrived), and brings its
// window back to the front then. On a normal Linux desktop (Steam Deck desktop mode, Lutris) none of that: pause and
// mute in the background work as on Windows, and the game never takes the focus back.
// game.ignore_focus=1 (settings.ini, or NICECRASH_GAME_IGNORE_FOCUS=1): always focused, on any system.
static const char* WineVersion() {  // ntdll's wine_get_version: present only under Wine
    typedef const char*(__cdecl * Fn)();
    static Fn fn = (Fn)(void*)GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_version");
    return fn ? fn() : nullptr;
}
// Read from the input, audio and game threads too: atomics.
static std::atomic<bool> g_wine;           // running under Wine/Proton (set when the window is made)
static std::atomic<bool> g_kiosk;          // and a Batocera run: the focus fallback and the window raise are on
static std::atomic<bool> g_everForeground; // Wine has reported our window as foreground at least once
static bool IgnoreFocus() {
    static std::atomic<int> v{-1};
    int x = v.load(std::memory_order_relaxed);
    if (x < 0) {
        x = Settings_GetInt("game.ignore_focus") != 0;
        v.store(x, std::memory_order_relaxed);
    }
    return x != 0;
}
static bool FocusedNow() {
    if (!g_hwnd) return false;
    HWND fg = GetForegroundWindow();
    if (fg == g_hwnd) {
        g_everForeground = true;
        return true;
    }
    if (IgnoreFocus()) return true;
    // Wine's own desktop window (class "#32769") as foreground means no Windows program is in front: seen on Batocera
    // 44 (Wine 11.17, openbox) a minute into a run, with nothing else on screen, and the focus pause never ended.
    if (g_kiosk && (!fg || fg == GetDesktopWindow() || !g_everForeground)) return true;
    return false;
}
// Has the player left? Windows reports no window at all in front, or an overlay's, for a moment whenever something changes
// there. Muting and pausing at once made the music stop and start (GitHub issue 6 asks; not confirmed there), so only
// kAwayMs of it in a row count. The keyboard still follows the focus at once. NICECRASH_AWAYMS=<ms> (testing; 0 = at once).
static bool PlayerAway() {
    static const DWORD kAwayMs = getenv("NICECRASH_AWAYMS") ? (DWORD)atoi(getenv("NICECRASH_AWAYMS")) : 400;
    static std::atomic<DWORD> here{0};
    const DWORD now = GetTickCount();
    if (FocusedNow()) {
        here = now ? now : 1;
        return false;
    }
    const DWORD last = here;
    // Signed: the feeder and the window's thread both ask, and the other one may have stored a later time meanwhile.
    return !last || (int)(now - last) >= (int)kAwayMs;  // never in front yet: away
}
// Changes of focus in the log (window thread, each retrace): without them a game that hears nothing, plays no sound
// or stands still in a pause looks like a hang.
// Under Wine, bring our window back: restored if minimised, shown, on top, asked for the focus. Batocera 44 (Wine
// 11.17, openbox): the Windows key showed Wine's desktop; after Alt+Tab the game counted as focused again (no
// foreground window: the fallback) and played, but its window stayed hidden behind: a black screen with sound.
// Once per change into the fallback (not repeatedly: on a Linux desktop that would keep taking the focus back from
// other programs), 20 times a run at most, never for hidden or off-screen test windows.
static void RaiseWindow(const char* why) {
    static int n;
    if (!g_hwnd || getenv("NICECRASH_HIDEWINDOW") || n >= 20) return;
    n++;
    const bool iconic = IsIconic(g_hwnd), visible = IsWindowVisible(g_hwnd);
    if (iconic) ShowWindow(g_hwnd, SW_RESTORE);
    else if (!visible) ShowWindow(g_hwnd, SW_SHOW);
    SetWindowPos(g_hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    const BOOL ok = SetForegroundWindow(g_hwnd);
    SetFocus(g_hwnd);
    InvalidateRect(g_hwnd, nullptr, FALSE);
    fprintf(stderr, "[vi] raised the window (%s): it was %s; focus request %s, foreground now %s\n", why,
            iconic ? "minimised" : visible ? "shown" : "hidden", ok ? "granted" : "refused",
            GetForegroundWindow() == g_hwnd ? "ours" : "not ours");
    fflush(stderr);
}
static void LogFocus(bool focused) {
    // 0 off, 1 our window in front, 2 focused by the fallback (Wine) or game.ignore_focus: a change between 1 and 2
    // is logged too, so a log shows when Wine moved the foreground away (e.g. to its desktop window).
    static int last = -1, lines;
    const int state = !focused ? 0 : GetForegroundWindow() == g_hwnd ? 1 : 2;
    if (state == last) return;
    const int was = last;
    last = state;
    HWND fg = GetForegroundWindow();  // what Wine/Windows has in front now (read before any raise below)
    DWORD pid = 0;
    char cls[64] = "";
    if (fg) {
        GetWindowThreadProcessId(fg, &pid);
        GetClassNameA(fg, cls, sizeof cls);
    }
    if (lines < 40) {
        if (++lines == 40) fprintf(stderr, "[vi] (no more focus lines)\n");
        fprintf(stderr, "[vi] focus %s (foreground window %p, class \"%s\", %s)%s\n", focused ? "on" : "off", (void*)fg,
                cls, !fg ? "none" : pid == GetCurrentProcessId() ? "this process" : "another process",
                focused && fg != g_hwnd ? (IgnoreFocus() ? ": game.ignore_focus" : ": Wine fallback (Batocera run)") : "");
    }
    // Into the fallback after our window had been in front: Wine moved the foreground away (desktop window, or none
    // after Alt+Tab); make sure our window is the one on screen.
    if (state == 2 && was != -1 && g_kiosk && g_everForeground && !IgnoreFocus()) RaiseWindow("Wine fallback");
}

void sdk_input_key_down(unsigned vk);  // sdk/input.cpp: a tap between two game frames still counts
bool sdk_input_take_menu_request();    // sdk/input.cpp: Esc, Tab or a Start hold asked for the Nice Crash menu
bool sdk_menu_test_wants_open();
bool sdk_menu_open();       // sdk/menu.cpp (NICECRASH_MENUTEST)
extern "C" void sdk_time_add_pause(long long qpc);  // sdk/os.cpp: the Wii clock stands still while paused
void sdk_menu_begin();
void sdk_menu_end();
bool sdk_menu_frame(int w, int h);
void sdk_fps_frame(int w, int h);
void sdk_shot_note(bool ok);  // sdk/menu.cpp
bool sdk_perf_active();  // sdk/perf.cpp  // sdk/menu.cpp: graphics.show_fps
void sdk_fps_restart();
u32 gxi_last_copy_dst();

// game.screenshot_key (F12, F11, PrintScreen or none; read at each press, so a change applies at once): the next
// presented frame is saved as Pictures\Nice Crash\NiceCrash_<date>_<time>.png, the picture as shown in the window.
static volatile bool g_shotWanted;
static unsigned ShotKey() {
    const char* k = Settings_Get("game.screenshot_key");
    if (!k || !_stricmp(k, "F12")) return VK_F12;
    if (!_stricmp(k, "F11")) return VK_F11;
    if (!_stricmp(k, "PrintScreen")) return VK_SNAPSHOT;
    return 0;  // "none"
}
static void SaveScreenshot(int w, int h) {
    g_shotWanted = false;
    if (w <= 0 || h <= 0) return;
    wchar_t pics[MAX_PATH];
    std::wstring dir;
    if (const wchar_t* o = _wgetenv(L"NICECRASH_SHOTDIR")) {  // tests: somewhere other than the player's Pictures
        dir = o;
    } else {
        if (FAILED(SHGetFolderPathW(nullptr, CSIDL_MYPICTURES, nullptr, 0, pics))) {
            sdk_shot_note(false);
            return;
        }
        dir = std::wstring(pics) + L"\\Nice Crash";
    }
    CreateDirectoryW(dir.c_str(), nullptr);
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t name[64];
    std::wstring path;
    for (int n = 0; n < 100; n++) {  // a second shot within the same second gets _2, _3, ...
        swprintf(name, 64, n ? L"\\NiceCrash_%04d-%02d-%02d_%02d-%02d-%02d_%d.png" : L"\\NiceCrash_%04d-%02d-%02d_%02d-%02d-%02d.png",
                 t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, n + 1);
        path = dir + name;
        if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) break;
    }
    std::vector<unsigned char> px((size_t)w * h * 4), rows((size_t)w * h * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadBuffer(GL_BACK);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    for (int y = 0; y < h; y++) {  // GL rows start at the bottom
        unsigned char* d = &rows[(size_t)y * w * 4];
        memcpy(d, &px[(size_t)(h - 1 - y) * w * 4], (size_t)w * 4);
        for (int x = 0; x < w; x++) d[x * 4 + 3] = 255;  // opaque
    }
    char utf8[MAX_PATH * 3];
    WideCharToMultiByte(CP_UTF8, 0, path.c_str(), -1, utf8, sizeof utf8, nullptr, nullptr);
    bool ok = host_save_png(utf8, rows.data(), w, h);
    sdk_shot_note(ok);
    fprintf(stderr, ok ? "[vi] screenshot saved to %s\n" : "[vi] screenshot failed: %s\n", utf8);
}

static LARGE_INTEGER g_modalSince;  // in Windows' move/size or menu loop since (0 = not)
static volatile bool g_holding;     // the menu or the focus pause already holds the game (and counts the time)
void sdk_input_shutdown();          // sdk/input.cpp: every motor off before the process ends
void sdk_input_alt_enter(bool on);  // sdk/input.cpp: Alt+Enter is the window's, not the game's HOME button
bool sdk_input_alt_enter_active();

// The mouse cursor over the game's picture hides after 3 s without a mouse move or click, and comes back at once on
// the next one (the mouse is also the Wii Remote pointer in the menus, and works the pause menu). Only while the
// game is focused and the cursor is over its client area: over the title bar, over another window, or
// with the game in the background the cursor is left alone. NICECRASH_KEEPCURSOR=1: never hidden.
static DWORD g_mouseAt;         // GetTickCount of the last mouse move or click in the window
static bool g_mouseCounting;    // g_mouseAt is set
static LPARAM g_mousePos = -1;  // where the last WM_MOUSEMOVE was: Windows also sends one when nothing moved
static bool g_cursorHidden;
static void CursorSeen() {
    g_mouseAt = GetTickCount();
    g_mouseCounting = true;
    if (g_cursorHidden) {
        g_cursorHidden = false;
        SetCursor(LoadCursor(nullptr, IDC_ARROW));
    }
}
static void CursorIdle() {  // the window's thread, after its messages
    static const bool keep = getenv("NICECRASH_KEEPCURSOR") != nullptr;
    if (keep || g_cursorHidden || !g_hwnd) return;
    const DWORD now = GetTickCount();
    if (!g_mouseCounting) g_mouseAt = now, g_mouseCounting = true;
    // Focused as for the keyboard, pad and sound (FocusedNow), not "our window in front": in a Batocera run Wine makes
    // its own desktop window the foreground one whenever the X focus leaves for a window that isn't Wine's, and the
    // game, which then counts as focused through the Wine fallback, would keep its cursor for good. Elsewhere (Windows,
    // a Linux desktop) FocusedNow is the foreground test, unless game.ignore_focus=1.
    if (now - g_mouseAt < 3000 || !FocusedNow()) return;
    POINT p;
    RECT r;
    if (!GetCursorPos(&p) || WindowFromPoint(p) != g_hwnd || !ScreenToClient(g_hwnd, &p) || !GetClientRect(g_hwnd, &r) ||
        !PtInRect(&r, p))
        return;
    g_cursorHidden = true;
    SetCursor(nullptr);
    static bool said;  // once, for the log
    if (!said) {
        said = true;
        fprintf(stderr, "[vi] mouse cursor hidden after 3 s without a mouse move (it comes back on the next one)\n");
    }
}
static LRESULT CALLBACK WndProc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    sdk_tl("p.proc", (int)msg);
    switch (msg) {
    case WM_KEYUP:  // Print Screen arrives only as a key-up
        if (wp == VK_SNAPSHOT && ShotKey() == VK_SNAPSHOT) g_shotWanted = true;
        if (wp == VK_RETURN) sdk_input_alt_enter(false);  // let go of Enter (Alt already up): the toggle is over
        break;
    case WM_SYSKEYUP:  // Enter let go with Alt still down (the default handling, for Alt alone, stays)
        if (wp == VK_RETURN) sdk_input_alt_enter(false);
        break;
    case WM_KEYDOWN:
        if (wp == VK_RETURN) {
            // Enter (HOME) is read by polling the key: its auto-repeat never starts a press, so it is not passed on. One
            // queued behind the release (Wine: the key is up in the key state before the repeat is read; seen after an
            // Alt+Enter with Alt let go first) would look like a new tap. After an Alt+Enter, a new press is the game's.
            if (lp & (1 << 30)) break;
            sdk_input_alt_enter(false);
        }
        if (wp != VK_SNAPSHOT && wp == ShotKey() && !(lp & (1 << 30))) {
            g_shotWanted = true;
            break;
        }
        // A held Esc/Tab auto-repeats: only its first press may open (or, after closing, reopen) the menu.
        if ((wp == VK_ESCAPE || wp == VK_TAB) && (lp & (1 << 30)) && !sdk_menu_open()) break;
        sdk_input_key_down((unsigned)wp);
        break;
    case WM_MOUSEMOVE:
        if (lp != g_mousePos) {
            g_mousePos = lp;
            CursorSeen();
        }
        break;
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_MBUTTONDOWN:
    case WM_XBUTTONDOWN:
    case WM_MOUSEWHEEL:
    case WM_KILLFOCUS:  // another window comes to the front: its cursor is not ours to hide
        CursorSeen();
        break;
    case WM_SETCURSOR:  // sent with every mouse message: keep the hidden cursor hidden over the picture only
        if (LOWORD(lp) != HTCLIENT) {  // on the frame or title bar: Windows shows its own cursor, and the count starts again
            g_cursorHidden = false;
            g_mousePos = -1;
        } else if (g_cursorHidden) {
            SetCursor(nullptr);
            return TRUE;
        }
        break;
    case WM_SYSKEYDOWN:  // Alt+Enter (either Enter key): windowed <-> borderless full screen
        if (wp == VK_RETURN && (HIWORD(lp) & KF_ALTDOWN)) {
            // The game reads Enter as HOME by polling the key, not from this message: tell the input that this Enter, and
            // its auto-repeat and key-up, are the toggle's and never HOME (sdk/input.cpp).
            sdk_input_alt_enter(true);
            // Held down, the key repeats this message: one toggle per press (a held Alt+Enter went back and forth 24
            // times in 1.5 s under Wine, ending in either mode).
            if (!(lp & (1 << 30))) {
                const bool to = !WindowedAsked();  // from a change still waiting, if there is one
                ApplyWindowMode(to);
                fprintf(stderr, "[vi] Alt+Enter: %s%s\n", to ? "windowed" : "borderless full screen",
                        g_modePending ? " (waits for a swap still being made)" : "");
            }
            return 0;
        }
        break;
    case WM_SYSCHAR:  // no beep for Alt+Enter
        if (wp == VK_RETURN) return 0;
        break;
    case WM_SIZE:
        g_w = LOWORD(lp) ? LOWORD(lp) : 1;
        g_h = HIWORD(lp) > g_overTop ? HIWORD(lp) - g_overTop : 1;
        return 0;
    case WM_ENTERSIZEMOVE:  // dragging or resizing the window, or its system menu: Windows holds this thread
    case WM_ENTERMENULOOP:  // in its own loop, so the game stands still and its clock must too (as for the menu)
        if (g_holding) break;   // already paused and counted by the menu or the focus pause
        QueryPerformanceCounter(&g_modalSince);
        sdk_input_motors_hold(true);
        break;
    case WM_EXITSIZEMOVE:
    case WM_EXITMENULOOP:
        if (g_modalSince.QuadPart) {
            LARGE_INTEGER now;
            QueryPerformanceCounter(&now);
            sdk_time_add_pause(now.QuadPart - g_modalSince.QuadPart);
            g_last = now;  // no catch-up burst afterwards
            g_modalSince.QuadPart = 0;
            sdk_input_motors_hold(false);
        }
        break;
    case WM_DISPLAYCHANGE:
        // A display added or removed, or its mode changed (Batocera 44, Wine 11.17: plugging an HDMI TV into the laptop
        // left the borderless picture black, sound going on). Under Wine the borderless window is not moved or resized
        // with the new desktop: cover the monitor again and bring the window back. (On Windows only the line: a display
        // change, a monitor waking for example, can hold the driver and this thread for most of a second, PORT_ISSUES 29.)
        fprintf(stderr, "[vi] display changed: %ux%u, %u bits (retrace %u)\n", (unsigned)LOWORD(lp), (unsigned)HIWORD(lp),
                (unsigned)wp, g_retrace);
        if (!g_wine) fflush(stderr);
        if (g_wine) {
            if (!WindowedAsked() && !getenv("NICECRASH_HIDEWINDOW")) {
                ApplyWindowMode(false);
                RECT r{};
                GetClientRect(hw, &r);
                if (g_modePending) fprintf(stderr, "[vi] borderless window: waits for a swap still being made\n");
                else fprintf(stderr, "[vi] borderless window now %ldx%ld\n", r.right - r.left, r.bottom - r.top);
            }
            if (g_kiosk) RaiseWindow("display changed");  // a Batocera run only: never take the focus on a desktop
            InvalidateRect(hw, nullptr, FALSE);
            fflush(stderr);
        }
        break;
    case WM_POWERBROADCAST:
        // Sleep and wake, and the monitors going off or on (GUID_CONSOLE_DISPLAY_STATE, asked for in CreateGameWindow):
        // one line each, to tell a long frame from one of these.
        if (wp == 0x8013 && lp) {  // PBT_POWERSETTINGCHANGE: POWERBROADCAST_SETTING { GUID; DWORD length; data }
            const BYTE* b = (const BYTE*)lp;
            const DWORD len = *(const DWORD*)(b + 16), state = len >= 4 ? *(const DWORD*)(b + 20) : 99;
            fprintf(stderr, "[vi] monitors %s (retrace %u)\n",
                    state == 0 ? "off" : state == 1 ? "on" : state == 2 ? "dimmed" : "in an unknown state", g_retrace);
        } else if (wp == 4) {  // PBT_APMSUSPEND
            fprintf(stderr, "[vi] the PC is going to sleep (retrace %u)\n", g_retrace);
        } else if (wp == 7 || wp == 0x12) {  // PBT_APMRESUMESUSPEND, PBT_APMRESUMEAUTOMATIC
            fprintf(stderr, "[vi] the PC woke up%s (retrace %u)\n", wp == 7 ? " (by the player)" : "", g_retrace);
        }
        fflush(stderr);
        break;
    case WM_CLOSE:
        sdk_input_shutdown();
        ExitProcess(0);
    }
    return DefWindowProcA(hw, msg, wp, lp);
}

// NICECRASH_GLDEBUG: one driver message (stdcall, as GL calls it on 32-bit Windows).
static void APIENTRY GlDebugMessage(GLenum, GLenum type, GLuint id, GLenum sev, GLsizei, const char* msg, const void*) {
    static int n;
    u32 sdk_vi_retrace_count();
    if (n++ < 2000) fprintf(stderr, "[gl] retrace %u type %04x id %u sev %04x: %s\n", sdk_vi_retrace_count(), type, id, sev, msg);
    port_trace("gl-debug", type, id);
}

// The swap interval: 1 = V-sync (display.vsync), 0 = off (also NICECRASH_NOVSYNC=1). A display slower than the game
// (a TV or 4K mode at 50 or 30 Hz, a power-saving laptop panel at 48) gets V-sync off: it would hold every picture for
// the display, and the game, which waits for its pictures, would run slow.
// The display the window is on: its mode and refresh rate (0 = unknown). Also in the log and the performance report,
// since how smooth 60 pictures a second look depends on it (120 Hz: each shown twice; 144 Hz: 2 and 3 in turn).
bool sdk_vi_display_mode(int* w, int* h, int* hz) {
    MONITORINFOEXA mi{};
    mi.cbSize = sizeof mi;
    DEVMODEA dm{};
    dm.dmSize = sizeof dm;
    if (!g_hwnd || !GetMonitorInfoA(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST), &mi) ||
        !EnumDisplaySettingsA(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm))
        return false;
    *w = (int)dm.dmPelsWidth, *h = (int)dm.dmPelsHeight, *hz = dm.dmDisplayFrequency > 1 ? (int)dm.dmDisplayFrequency : 0;
    return true;
}

static int SwapInterval() {
    int w = 0, h = 0, hz = 0;
    bool known = sdk_vi_display_mode(&w, &h, &hz);
    static int saidHz = -1;
    if (known && hz != saidHz) {
        saidHz = hz;
        fprintf(stderr, "[vi] display %dx%d at %d Hz\n", w, h, hz);
    }
    if (getenv("NICECRASH_NOVSYNC") || !host_cfg().vsync) return 0;
    if (known && hz > 1 && hz < 59) {
        fprintf(stderr, "[vi] the display runs at %d Hz, below the game's 60: V-sync off\n", hz);
        return 0;
    }
    return 1;
}

// The performance report runs on the same rendering thread. Remember the interval accepted by WGL,
// including the slow-display and test overrides. The driver may still impose its own pacing.
static int s_reportInterval = -1;
int sdk_vi_swap_interval() { return s_reportInterval; }
// display.queued_swap = auto (the default) | on | off: with the drawing thread on, the render thread hands the swap to
// the GL thread and goes on with the next picture, instead of waiting for the display's next refresh itself
// (sdk/glq.cpp, glq::Swap). auto: while V-sync is on (with it off the swap does not wait for the display), and not
// under Wine (not measured there; its window calls wait for a lock that its swap holds). on: whenever the drawing
// thread is on. With the drawing thread off there is no other thread to hand it to, and the swap is as before.
// The GL thread makes the swap where it did (it always made it, the render thread only waited), so the driver gets
// the same calls in the same order and the picture reaches the display no later; the game's frames follow its
// retrace clock, not the swap. Measured on Intel's UHD 620 (V-sync on): +1.0 fps alone; with the V-sync lock the
// same fps (+0.15 over 8 pairs, within the noise) but steadier frames (fewer over 20 ms); nothing to gain where the
// driver does not wait in the swap (NVIDIA: 0.5 ms a frame).
// Writer thread only (the render thread, or the game's with NICECRASH_RENDERTHREAD=0), as the swaps.
static void ApplyQueuedSwap() {
    const int s = host_cfg().queuedSwap;
    const bool on = glq::Threaded() && (s == 1 || (s == 2 && s_reportInterval == 1 && !g_wine));
    glq::SetQueuedSwap(on);
    static int said = -1;
    if (said == (int)on) return;
    said = on;
    fprintf(stderr, "[vi] queued swap: %s\n",
            on ? "on (the render thread does not wait for the display)"
            : !s ? "off"
            : !glq::Threaded() ? "off (the drawing thread is off)"
            : s_reportInterval != 1 ? "off (V-sync is off)"
            : "off (auto: not under Wine)");
}
bool sdk_vi_swap_queued() { return glq::SwapQueued(); }  // sdk/perf.cpp, on the render thread

static void ApplySwapInterval() {
    typedef BOOL(WINAPI * SwapIntervalFn)(int);
    auto si = (SwapIntervalFn)(void*)wglGetProcAddress("wglSwapIntervalEXT");
    const int interval = si ? SwapInterval() : -1;
    s_reportInterval = si && si(interval) ? interval : -1;
    ApplyQueuedSwap();
}

// display.vsync_lock = auto (the default) | on | off: while V-sync is on, each retrace falls a set time before one of
// the display's refreshes. The game asks for a picture at its retrace and SwapBuffers then waits for the display's
// next refresh, drawing nothing meanwhile. With the Wii's 59.94 Hz against a 60 Hz display that wait sweeps from
// nothing to a whole refresh and back every 16.7 s (5 ms of each 18 ms frame on average, on the laptop's Intel chip),
// and at 60 Hz it still drifts, more slowly, as no display runs at exactly 60. Locked, it is about kLeadMs every time:
// Solo 57-58 fps there instead of 52-54 (handoff/PORT_PERF_NEXT_061.md). The refresh times come from DWM, which
// composes every window. The retraces then run at the monitor's rate, 60 or 59.94 Hz (display.frame_rate = 60 allows
// the first already), or a half or quarter of it (120 or 240 Hz: each picture shown for two or four refreshes, never
// one or three). The lock follows DWM's refresh only while it is within kNearHz of that rate, so the sound's small
// clock-keeping (sdk/ax.cpp, a frame in 128 dropped or repeated) absorbs the rest. Each retrace moves at most kStepMs,
// so no picture or sound comes noticeably early or late. It stands down (and says so) while V-sync is off, while DWM
// gives no timing or a refresh other than the monitor's mode, and while the window is on a monitor at another rate.
// auto is off for now: the lock helped on an Intel UHD 620 laptop, but on an Iris Xe laptop that already showed every
// refresh it made the pacing less even (more frames over 20 ms, the same 60 fps; handoff/PORT_VSYNC_LOCK_061.md).
// on: the lock, under Wine too. Testing: NICECRASH_VLOCK_LEAD=<ms>.
static const double kLeadMs = 3.0;  // before the refresh (1.5 did a little worse on Intel)
static const double kStepMs = 0.1;  // the most one retrace moves
static const double kNearHz = 0.05;
static decltype(&DwmGetCompositionTimingInfo) g_dwmTiming;  // looked up at run time (dwmapi.lib is not linked)
static bool g_lockChosen;    // the lock was chosen at the start: the retraces follow the display's rate
static bool g_lockIdle;      // standing down now (V-sync turned off in the menu, or no timing)
static double g_lockLead;    // kLeadMs in performance-counter ticks
static double g_lockSum, g_lockMost;  // phase error over the current minute (ticks)
static int g_lockN, g_lockFails, g_lockReport = 3600;  // the accuracy line: after a minute, then every ten (NICECRASH_VLOCK_LOG=1: every minute)
static int g_lockMonHz;      // the monitor's mode at the start
static bool g_lockOtherMon;  // the window is now on a monitor at another rate (checked once a second)
static HMONITOR g_lockMon;   // the window's monitor when last checked

// The display's refresh period and its last refresh, in performance-counter ticks (DWM).
static bool DisplayTiming(double* period, double* vblank) {
    if (!g_dwmTiming) return false;
    DWM_TIMING_INFO ti{};
    ti.cbSize = sizeof ti;
    if (FAILED(g_dwmTiming(nullptr, &ti)) || !ti.qpcRefreshPeriod || !ti.qpcVBlank) return false;
    *period = (double)ti.qpcRefreshPeriod;
    *vblank = (double)ti.qpcVBlank;
    return true;
}

const char* sdk_vi_lock_note() {
    static char b[64];
    if (!g_lockChosen) return ", not locked to the display";
    snprintf(b, sizeof b, g_lockIdle ? ", lock standing down" : ", locked to the display's refreshes (%.1f ms before)",
             g_lockLead * 1000.0 / (double)g_freq.QuadPart);
    return b;
}

// When the window is made, after the swap interval: whether to lock, and so the run's rate. Says why in the log. The
// monitor's mode decides (60, 120 or 240 Hz: 60 Hz retraces; 59, 119 or 239, as Windows names 59.94 and its
// multiples: 59.94), not DWM's refresh at this moment: a laptop panel idling at a lower rate (Windows' dynamic refresh
// rate) gave 48 Hz here once, and the lock was off for the whole run.
static int g_lockEach;  // refreshes a picture: 1, 2 or 4
static void VLockStart() {
    g_frame60 = host_cfg().frame60;
    const int want = host_cfg().vsyncLock;
    const char* why = nullptr;
    int w = 0, h = 0, monHz = 0;
    if (!want) why = "display.vsync_lock is off";
    else if (want == 2) why = "display.vsync_lock is auto: off for now, on turns it on";
    else if (s_reportInterval != 1) why = "V-sync is off";
    else if (!sdk_vi_display_mode(&w, &h, &monHz) || !monHz) why = "the monitor's refresh rate is unknown";
    else if ((monHz % 60 && (monHz + 1) % 60) || (monHz + 1) / 60 == 3 || (monHz + 1) / 60 > 4)
        why = "the monitor is not at 60 or 59.94 Hz, or twice or four times that";
    else {
        HMODULE m = LoadLibraryA("dwmapi.dll");
        g_dwmTiming = m ? (decltype(&DwmGetCompositionTimingInfo))(void*)GetProcAddress(m, "DwmGetCompositionTimingInfo") : nullptr;
        if (!g_dwmTiming) why = "no DWM timing (dwmapi.dll)";
    }
    if (why) {
        fprintf(stderr, "[vi] V-sync lock: off (%s); %s Hz retraces\n", why, g_frame60 ? "60" : "59.94");
        return;
    }
    const char* lead = getenv("NICECRASH_VLOCK_LEAD");
    g_lockLead = (lead ? atof(lead) : kLeadMs) * (double)g_freq.QuadPart / 1000.0;
    g_lockEach = (monHz + 1) / 60;
    g_lockMonHz = monHz;
    g_lockMon = MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST);
    g_frame60 = monHz % 60 == 0;
    g_lockChosen = true;
    fprintf(stderr, "[vi] V-sync lock: on (display.vsync_lock = %s): the monitor is at %d Hz%s, so %s Hz retraces%s, each %.1f ms"
            " before a refresh\n", want == 1 ? "on" : "auto", monHz, g_lockEach > 1 ? " (each picture for whole refreshes)" : "",
            g_frame60 ? "60" : "59.94", g_frame60 != host_cfg().frame60 ? " (display.frame_rate is set to the other)" : "",
            g_lockLead * 1000.0 / (double)g_freq.QuadPart);
    double period, vblank;
    const double q = (double)g_freq.QuadPart / 1000.0;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (DisplayTiming(&period, &vblank))
        fprintf(stderr, "[vi] V-sync lock: DWM's refresh is %.4f ms now, the last one %.2f ms ago\n", period / q,
                ((double)now.QuadPart - vblank) / q);
    else fprintf(stderr, "[vi] V-sync lock: DWM gives no refresh timing yet\n");
}

// At each retrace on schedule (sdk_vi_poll), after the schedule moved on: move it toward its place before a refresh.
static void VLockAdjust(double frame) {
    if (!g_lockChosen) return;
    double period = 0, vblank = 0;
    static int sinceCheck;
    if (++sinceCheck >= 60) {  // once a second: the window moved to another monitor (windowed)? Its mode is read only
        sinceCheck = 0;        // then, as reading it can take milliseconds; a new rate on the same monitor shows in DWM's
        const HMONITOR mon = MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST);
        if (mon != g_lockMon) {
            g_lockMon = mon;
            int w = 0, h = 0, monHz = 0;
            g_lockOtherMon = sdk_vi_display_mode(&w, &h, &monHz) && monHz && monHz != g_lockMonHz;
        }
    }
    const bool vsync = s_reportInterval == 1;
    bool timed = vsync && !g_lockOtherMon && DisplayTiming(&period, &vblank);
    // DWM's refresh must be the monitor's mode: not while a panel idles at a lower rate, or DWM follows another monitor.
    const double hz = timed ? (double)g_freq.QuadPart / period / g_lockEach : 0;
    if (timed && fabs(hz - (g_frame60 ? 60.0 : 60000.0 / 1001.0)) > kNearHz) timed = false;
    if (timed) g_lockFails = 0;
    const bool idle = !vsync || (!timed && ++g_lockFails >= 60);  // a second without a usable refresh time: stand down
    if (idle != g_lockIdle) {
        g_lockIdle = idle;
        if (!idle) fprintf(stderr, "[vi] V-sync lock: on again\n");
        else if (!vsync) fprintf(stderr, "[vi] V-sync lock: standing down (V-sync is off)\n");
        else if (g_lockOtherMon) fprintf(stderr, "[vi] V-sync lock: standing down (the window's monitor is not at %d Hz now)\n", g_lockMonHz);
        else if (period) fprintf(stderr, "[vi] V-sync lock: standing down (DWM's refresh is %.3f Hz)\n", (double)g_freq.QuadPart / period);
        else fprintf(stderr, "[vi] V-sync lock: standing down (DWM gives no refresh timing)\n");
    }
    if (idle || !timed) return;
    const double q = (double)g_freq.QuadPart / 1000.0;  // ticks per ms
    // The next retrace against its place, before whichever refresh is nearest (one refresh, or one of each two or four).
    double e = fmod((double)g_last.QuadPart + frame - (vblank - g_lockLead), period);
    if (e < 0) e += period;
    if (e > period / 2) e -= period;  // > 0: late
    const double most = kStepMs * q;
    g_last.QuadPart -= (LONGLONG)(e > most ? most : e < -most ? -most : e);
    g_lockSum += fabs(e), g_lockMost = fabs(e) > g_lockMost ? fabs(e) : g_lockMost;
    if (++g_lockN == g_lockReport) {
        fprintf(stderr, "[vi] V-sync lock, the last %d min: off its place by %.2f ms on average, %.2f ms at most;"
                " refresh %.3f ms\n", g_lockN / 3600, g_lockSum / g_lockN / q, g_lockMost / q, period / q);
        static const bool everyMinute = getenv("NICECRASH_VLOCK_LOG") != nullptr;
        g_lockReport = everyMinute ? 3600 : 36000;
        g_lockN = 0, g_lockSum = g_lockMost = 0;
    }
}

void sdk_claim_save();  // sdk/nand.cpp: a second copy of the game on the same save leaves here

static void CreateGameWindow() {
    sdk_claim_save();
    // Every wait in the game is a Sleep(1..4): without this, Windows 10 2004+ and 11 round each one up to the default
    // 15.6 ms timer tick for this process (another program's request no longer counts), and the retrace is noticed
    // late. One request for the whole run; Windows drops it when the process ends.
    timeBeginPeriod(1);
    sdk_no_power_saving();
    sdk_game_thread_priority();
    g_windowThread = GetCurrentThreadId();
    if (const char* wv = WineVersion()) {
        g_wine = true;
        typedef void(__cdecl * HostFn)(const char**, const char**);
        const char *sys = nullptr, *rel = nullptr;
        if (auto hv = (HostFn)(void*)GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_host_version")) hv(&sys, &rel);
        const char* why = "";
        g_kiosk = kiosk::Active(&why);
        fprintf(stderr, "[vi] running under Wine %s (%s %s): focus fallback %s (%s)\n", wv, sys ? sys : "?",
                rel ? rel : "?", g_kiosk ? "on" : "off", why);
    }
    // Paths with accents or non-Latin letters rely on the UTF-8 code page from the exe's manifest (Windows 10 1903+).
    if (GetACP() != 65001)
        fprintf(stderr, "[vi] warning: code page %u, not UTF-8: folders with non-English letters may not be found\n",
                GetACP());
    // Real pixels at any Windows display scale (125%, 150%...): without this Windows renders the game at a lower size
    // and stretches it (blurry), and window sizes in settings.ini would not be pixels.
    typedef BOOL(WINAPI * DpiFn)(HANDLE);
    if (DpiFn fn = (DpiFn)(void*)GetProcAddress(GetModuleHandleA("user32.dll"), "SetProcessDpiAwarenessContext"))
        fn((HANDLE)-4);  // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
    WNDCLASSA wc{};
    wc.style = CS_OWNDC;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconA(GetModuleHandleA(nullptr), MAKEINTRESOURCEA(1));  // assets/icon (title bar, taskbar)
    wc.lpszClassName = "NiceCrashGame";
    RegisterClassA(&wc);
    // The window as the player set it (settings.ini display.*): windowed at its size, or borderless over the
    // whole monitor ("fullscreen" is borderless too: no mode switch). The EFB is rendered at the window's size.
    g_hwnd = CreateWindowA(wc.lpszClassName, PROJECT_NAME, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 640,
                           480, nullptr, nullptr, wc.hInstance, nullptr);
    ApplyWindowMode(host_cfg().windowMode == 0);
    {  // The monitors going off or on reach WndProc as WM_POWERBROADCAST (Windows 8 and later; a stub under Wine).
        typedef HANDLE(WINAPI * RegPower)(HANDLE, const GUID*, DWORD);
        RegPower reg = (RegPower)(void*)GetProcAddress(GetModuleHandleA("user32.dll"), "RegisterPowerSettingNotification");
        static const GUID kDisplayState = {0x6fe69556, 0x704a, 0x47a0, {0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47}};
        if (reg) reg(g_hwnd, &kDisplayState, 0 /* DEVICE_NOTIFY_WINDOW_HANDLE */);
    }
    // Under Wine, ask for the focus outright: without a window manager nothing else may give it to us (Windows itself
    // activates a newly shown window, so this stays Wine-only). Never for hidden or off-screen test windows.
    if (g_wine && !getenv("NICECRASH_HIDEWINDOW")) {
        BOOL ok = SetForegroundWindow(g_hwnd);
        SetFocus(g_hwnd);
        fprintf(stderr, "[vi] asked Wine for the focus: %s\n", ok ? "granted" : "refused");
    }
    g_dc = GetDC(g_hwnd);
    PIXELFORMATDESCRIPTOR pfd{};
    pfd.nSize = sizeof pfd;
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    pfd.cAlphaBits = 8;
    pfd.cDepthBits = 24;
    int pf = ChoosePixelFormat(g_dc, &pfd);
    bool pfOk = pf && SetPixelFormat(g_dc, pf, &pfd);
    rt_run([pfOk] {
    g_rc = pfOk ? wglCreateContext(g_dc) : nullptr;
    if (g_rc) wglMakeCurrent(g_dc, g_rc);
    // No real graphics driver (Microsoft Basic Display Adapter, some virtual machines): Windows' own OpenGL 1.1 can't
    // draw the game. Say so instead of showing a broken picture; the launcher explains exit code 93.
    {
        const char* ver = g_rc ? (const char*)glGetString(GL_VERSION) : nullptr;
        const char* ren = g_rc ? (const char*)glGetString(GL_RENDERER) : nullptr;
        if (!ver || atoi(ver) < 3 || (ren && strstr(ren, "GDI Generic"))) {
            fprintf(stderr, "[vi] no OpenGL 3.0 driver (OpenGL %s, %s)\n", ver ? ver : "none", ren ? ren : "none");
            fflush(stderr);
            ShowWindow(g_hwnd, SW_HIDE);  // not behind a full-screen game window
            MessageBoxA(nullptr,
                        "Nice Crash needs OpenGL 3.0 graphics, and this PC's graphics driver doesn't offer it.\n\n"
                        "Install the newest driver from your graphics card or laptop maker (NVIDIA, AMD or Intel), "
                        "not the one Windows Update chose, then try again.",
                        PROJECT_NAME, MB_OK | MB_ICONERROR | MB_TOPMOST | MB_SETFOREGROUND);
            ExitProcess(93);
        }
        // Which driver drew the run (Intel/Mesa under Wine, AMD, NVIDIA...): in every log, not only the report.
        const char* ven = (const char*)glGetString(GL_VENDOR);
        fprintf(stderr, "[vi] OpenGL %s, %s, %s\n", ver, ren ? ren : "?", ven ? ven : "?");
    }
    host_note_gpu();  // the name the auto settings' rule reads, for the menu and the launcher's Auto preset line
    // NICECRASH_GLDEBUG=1 (debugging): the driver's messages (errors, warnings) on stderr and in the trace ring, as
    // they happen (synchronous), to find what a driver abort follows.
    if (getenv("NICECRASH_GLDEBUG")) {
        typedef void(APIENTRY * DebugProc)(GLenum, GLenum, GLuint, GLenum, GLsizei, const char*, const void*);
        typedef void(APIENTRY * DebugCb)(DebugProc, const void*);
        if (auto cb = (DebugCb)(void*)wglGetProcAddress("glDebugMessageCallback")) {
            glEnable(0x92E0);  // GL_DEBUG_OUTPUT
            glEnable(0x8242);  // GL_DEBUG_OUTPUT_SYNCHRONOUS
            cb(GlDebugMessage, nullptr);
            // NICECRASH_GLDEBUG=2: also the low-severity notes (performance hints such as a shader recompiled at a draw).
            typedef void(APIENTRY * DebugCtl)(GLenum, GLenum, GLenum, GLsizei, const GLuint*, GLboolean);
            auto ctl = (DebugCtl)(void*)wglGetProcAddress("glDebugMessageControl");
            if (ctl && !strcmp(getenv("NICECRASH_GLDEBUG"), "2")) ctl(0x1100, 0x1100, 0x1100, 0, nullptr, 1);  // DONT_CARE
        } else {
            fprintf(stderr, "[gl] no glDebugMessageCallback\n");
        }
    }
    ApplySwapInterval();
    });
    QueryPerformanceFrequency(&g_freq);
    QueryPerformanceCounter(&g_last);
    VLockStart();
}

// The monitor display.monitor names (0 = primary, then the others in Windows' order, which does not always start with
// the primary: as the launcher's list), or the primary one.
struct MonitorPick {
    int want, at;
    RECT r;
    bool found;
};
static BOOL CALLBACK PickMonitor(HMONITOR m, HDC, LPRECT, LPARAM p) {
    MonitorPick* k = (MonitorPick*)p;
    MONITORINFO mi{sizeof mi};
    if (!GetMonitorInfoA(m, &mi) || (mi.dwFlags & MONITORINFOF_PRIMARY)) return TRUE;
    if (++k->at != k->want) return TRUE;
    k->r = mi.rcMonitor;
    k->found = true;
    return FALSE;
}
static RECT MonitorRect() {
    MonitorPick k{host_cfg().monitor, 0, {}, false};
    if (k.want > 0) EnumDisplayMonitors(nullptr, nullptr, PickMonitor, (LPARAM)&k);
    if (!k.found) {
        MONITORINFO mi{sizeof mi};
        GetMonitorInfoA(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &mi);
        k.r = mi.rcMonitor;
    }
    return k.r;
}

// With the queued swap, no swap is made while the window's style and size change: queued swaps are held back until
// the change is done, and one the GL thread is making is let finish first (at most a refresh; 100 ms in case).
// (With the swap waited for, a swap on the GL thread can still meet the change, as in 0.6.0.) Nothing the window
// calls below deliver to this thread waits for the render thread, so the hold cannot deadlock.
// A swap still being made after 100 ms (a driver holding it): the change waits. The hold is let go, so the game goes on,
// and the window thread tries again at each of its retraces (Pump), with the same hold and wait. After 2 s of that it
// goes ahead with the swap still being made, as every change did in 0.6.2. False: not changed (yet).
static void ApplyWindowModeNow(bool windowed);
static bool TryWindowMode(bool windowed) {
    struct Hold {
        Hold() { glq::HoldSwaps(true); }
        ~Hold() { glq::HoldSwaps(false); }
    } hold;
    if (!glq::SwapSettled(100)) {
        if (GetTickCount() - g_modePendingSince < 2000) return false;
        fprintf(stderr, "[vi] window mode changed with a swap still being made (%d tries in %lu ms)\n", g_modeTries,
                GetTickCount() - g_modePendingSince);
    }
    ApplyWindowModeNow(windowed);
    return true;
}
static void ApplyWindowMode(bool windowed) {
    const bool waited = g_modePending;
    g_modePending = false;
    if (!waited) g_modePendingSince = GetTickCount(), g_modeTries = 0;  // a new change; a later one keeps the clock
    g_modeTries++;
    if (TryWindowMode(windowed)) return;
    g_modePending = true;
    g_modePendingTo = windowed;
    if (!waited) fprintf(stderr, "[vi] window change waits for a swap still being made\n");
}
// Pump: a change that waits is tried again.
static void RetryWindowMode() {
    if (!g_modePending) return;
    const bool to = g_modePendingTo;
    ApplyWindowMode(to);
    if (!g_modePending)
        fprintf(stderr, "[vi] window change made after %lu ms, %d tries\n", GetTickCount() - g_modePendingSince, g_modeTries);
}
static void ApplyWindowModeNow(bool windowed) {
    g_windowed = windowed;
    // NICECRASH_HIDEWINDOW=1: never shown (the launcher's movie frame dump renders off screen).
    // NICECRASH_HIDEWINDOW=offscreen: shown (so it renders and screenshots work) but far off the desktop, never
    // focused: test runs that don't get in the player's way.
    static const char* hideMode = getenv("NICECRASH_HIDEWINDOW");
    if (hideMode && !strcmp(hideMode, "offscreen")) {
        RECT r{0, 0, host_cfg().windowW, host_cfg().windowH};
        AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
        SetWindowLongA(g_hwnd, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
        SetWindowPos(g_hwnd, HWND_BOTTOM, -20000, -20000, r.right - r.left, r.bottom - r.top,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
        return;
    }
    if (hideMode) {
        SetWindowPos(g_hwnd, nullptr, 0, 0, host_cfg().windowW, host_cfg().windowH, SWP_NOZORDER | SWP_NOACTIVATE | SWP_HIDEWINDOW);
        return;
    }
    RECT mon = MonitorRect();
    static const bool exact = getenv("NICECRASH_EXACTWINDOW") != nullptr;  // testing: borderless as before
    g_overTop = !windowed && host_cfg().windowMode != 2 && !g_wine && !exact ? 1 : 0;
    if (windowed) {
        const HostCfg& c = host_cfg();
        RECT r{0, 0, c.windowW, c.windowH};
        AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
        int w = r.right - r.left, h = r.bottom - r.top;
        int x = c.windowX != INT_MIN ? c.windowX : mon.left + (mon.right - mon.left - w) / 2;
        int y = c.windowY != INT_MIN ? c.windowY : mon.top + (mon.bottom - mon.top - h) / 2;
        SetWindowLongA(g_hwnd, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
        SetWindowPos(g_hwnd, HWND_NOTOPMOST, x, y, w, h, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    } else {
        SetWindowLongA(g_hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(g_hwnd, HWND_TOP, mon.left, mon.top - g_overTop, mon.right - mon.left, mon.bottom - mon.top + g_overTop,
                     SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    }
}

// Under Wine, window calls wait for a lock the render thread holds while it shows a picture: at the first frame of a
// race that takes 0.1-0.2 s, and a retrace that pumped messages then stood still with it: no sound mixed, a gap
// (AMD mini PC under Batocera, 2026-12-14). So while the game waits on the render thread (WaitIdle sets g_quietWait) the retrace leaves the
// window alone, unless its last turn was kQuietMs ago.
bool g_quietWait;
static DWORD g_pumpAt;
const DWORD kQuietMs = 250;
bool sdk_vi_wine() {
    static const bool wine = WineVersion() != nullptr;
    return wine;
}
// On Windows too (NVIDIA, 2026-12-15): while the driver was busy with a picture for 130 ms, a 1 ms wait that also
// looked at the window's messages took as long. NICECRASH_LOUDWAIT=1 (testing): as it was, Wine only.
extern "C" bool sdk_vi_quiet() {
    static const bool quiet = sdk_vi_wine() || !getenv("NICECRASH_LOUDWAIT");
    return quiet;
}
static void Pump() {
    RetryWindowMode();
    g_pumpAt = GetTickCount();
    MSG m;
    sdk_tl("p.peek", 0);
    while (PeekMessageA(&m, nullptr, 0, 0, PM_REMOVE)) {
        sdk_tl("p.msg", (int)m.message);
        TranslateMessage(&m);
        DispatchMessageA(&m);
        sdk_tl("p.peek", 1);
    }
    CursorIdle();
}

void RequestMp3Track(s32 i);  // game/sdmp3.cpp: request track i
void EnableMp3(void);         // game/sdmp3.cpp: enable playback

extern "C" {

void VIInit(void) {
    sdk_log("VIInit");
    if (!g_hwnd) CreateGameWindow();
}

void VIConfigure(const void*) {}
void VIFlush(void) {}
void VISetNextFrameBuffer(void* fb) { g_nextFb = fb; }
void VISetBlack(int black) { g_black = black != 0; }
u32 VIGetTvFormat(void) { return 0; }   // VI_NTSC
u32 VIGetDTVStatus(void) { return 0; }  // no component cable
u32 VIGetNextField(void) { return g_retrace & 1; }
u32 VIGetRetraceCount(void) { return g_retrace; }
VIRetraceCallback VISetPreRetraceCallback(VIRetraceCallback cb) {
    VIRetraceCallback o = g_pre;
    g_pre = cb;
    return o;
}
VIRetraceCallback VISetPostRetraceCallback(VIRetraceCallback cb) {
    VIRetraceCallback o = g_post;
    g_post = cb;
    return o;
}

// A display copy (EFB -> XFB, sdk/gxrender.cpp) finishes a frame: show the back buffer.
// NICECRASH_SHOT=<frame>:<file.bmp>: save the back buffer at the first display copy on or after that retrace
// frame (the same clock as NICECRASH_INPUT; a menu can present many copies per retrace).
// NICECRASH_LUMLOG=<retrace>:<count>: from that retrace on, log the mean brightness of each presented frame (and
// the retrace it belongs to), to find flicker: a flash is a frame far brighter or darker than its neighbours.
static void LumLog() {
    static int start = -2, count;
    if (start == -2) {
        const char* s = getenv("NICECRASH_LUMLOG");
        start = s ? atoi(s) : -1;
        const char* c = s ? strchr(s, ':') : nullptr;
        count = c ? atoi(c + 1) : 120;
    }
    if (start < 0 || (int)g_retrace < start || count <= 0) return;
    count--;
    // One read of the whole frame (per-pixel reads stalled the GPU ~1500 times a frame and slowed the game).
    static unsigned char* px;
    static int cap;
    if (cap < g_w * g_h * 4) {
        free(px);
        cap = g_w * g_h * 4;
        px = (unsigned char*)malloc(cap);
    }
    glReadPixels(0, 0, g_w, g_h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    long sum = 0, n = 0;
    for (int i = 0; i < g_w * g_h; i += 97, n += 3) sum += px[i * 4] + px[i * 4 + 1] + px[i * 4 + 2];
    // Flat green: green well above red and blue, the same colour as the pixel 4 to the right (tree billboards
    // drawn as solid blocks). A frame that jumps above the last one is saved as build/t3/flash_<retrace>.bmp.
    long flat = 0, cnt = 0;
    for (int y = 0; y < g_h; y += 2)
        for (int x = 0; x + 4 < g_w; x += 2, cnt++) {
            const unsigned char* p = px + (y * g_w + x) * 4;
            if (p[1] > p[0] + 30 && p[1] > p[2] + 30 &&
                abs(p[16] - p[0]) + abs(p[17] - p[1]) + abs(p[18] - p[2]) <= 3)
                flat++;
        }
    double green = cnt ? (double)flat / cnt : 0;
    // The 2026-11-17 green flashes had one exact colour, RGB (0, 225, 24): count pixels near it ("paint"). Unlike the
    // flat-green rule this ignores menus, ring gates and foliage. A frame with more than 0.1% of them is flagged.
    long paint = 0;
    for (int y = 0; y < g_h; y += 2)
        for (int x = 0; x < g_w; x += 2) {
            const unsigned char* p = px + (y * g_w + x) * 4;
            if (p[0] <= 14 && abs(p[1] - 225) <= 16 && abs(p[2] - 24) <= 16) paint++;
        }
    double paintShare = cnt ? (double)paint / cnt : 0;
    bool paintFlash = paintShare > 0.001;
    static double lastGreen = -1;
    static int saved;
    static const int saveCap = getenv("NICECRASH_LUMSAVE") ? atoi(getenv("NICECRASH_LUMSAVE")) : 8;
    bool jump = lastGreen >= 0 && green > lastGreen * 1.5 + 0.005;
    fprintf(stderr, "[lum] retrace %u mean %ld green %.4f paint %.4f%s%s\n", g_retrace, n ? sum / n : 0, green, paintShare,
            jump ? " JUMP" : "", paintFlash ? " PAINT" : "");
    // NICECRASH_LUMSAVE=<n>: save up to n frames, only those with the flash colour (else the first 8 jumps or flashes).
    if ((getenv("NICECRASH_LUMSAVE") ? paintFlash : (jump || paintFlash)) && saved < saveCap) {
        saved++;
        char path[64];
        snprintf(path, sizeof path, "build/t3/flash_%u.txt", g_retrace);
        gxr_drawlog_dump(path);  // the draws of the frames before (sdk/gxrender.cpp)
        snprintf(path, sizeof path, "build/t3/flash_%u.bmp", g_retrace);
        BITMAPFILEHEADER fh{};
        BITMAPINFOHEADER ih{};
        ih.biSize = sizeof ih; ih.biWidth = g_w; ih.biHeight = g_h; ih.biPlanes = 1; ih.biBitCount = 32;
        fh.bfType = 0x4D42; fh.bfOffBits = sizeof fh + sizeof ih; fh.bfSize = fh.bfOffBits + g_w * g_h * 4;
        if (FILE* f = fopen(path, "wb")) {
            fwrite(&fh, sizeof fh, 1, f);
            fwrite(&ih, sizeof ih, 1, f);
            for (int i = 0; i < g_w * g_h; i++) {
                unsigned char q[4] = {px[i * 4 + 2], px[i * 4 + 1], px[i * 4], 255};
                fwrite(q, 4, 1, f);
            }
            fclose(f);
        }
    }
    lastGreen = green;
}

static void MaybeShot() {
    // NICECRASH_SHOT may list several shots: "<frame>:<file>[,<frame>:<file>...]", in increasing frame order.
    static int frame = g_retrace;
    static int want = -1;
    static char path[260];
    static const char* next;
    if (want == -1) next = getenv("NICECRASH_SHOT"), want = -2;
    if (want == -2 && next && *next) {
        want = atoi(next);
        const char* c = strchr(next, ':');
        const char* e = strchr(next, ',');
        if (c && (!e || c < e)) {
            int len = (int)(e ? e - c - 1 : strlen(c + 1));
            snprintf(path, sizeof path, "%.*s", len, c + 1);
        } else {
            path[0] = 0;
        }
        next = e ? e + 1 : nullptr;
    }
    frame = (int)g_retrace;
    if (want < 0 || frame < want || !path[0]) return;
    want = -2;  // this one is done; the next listed shot (if any) is parsed on the following call
    int w = g_w, h = g_h, stride = (w * 3 + 3) & ~3;
    unsigned char* px = (unsigned char*)malloc((size_t)stride * h);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadBuffer(GL_BACK);
    glReadPixels(0, 0, w, h, 0x80E0 /* GL_BGR */, GL_UNSIGNED_BYTE, px);
    BITMAPFILEHEADER fh{};
    BITMAPINFOHEADER ih{};
    ih.biSize = sizeof ih;
    ih.biWidth = w;
    ih.biHeight = h;
    ih.biPlanes = 1;
    ih.biBitCount = 24;
    ih.biSizeImage = stride * h;
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof fh + sizeof ih;
    fh.bfSize = fh.bfOffBits + ih.biSizeImage;
    if (FILE* f = fopen(path, "wb")) {
        fwrite(&fh, sizeof fh, 1, f);
        fwrite(&ih, sizeof ih, 1, f);
        fwrite(px, 1, (size_t)stride * h, f);
        fclose(f);
        fprintf(stderr, "[vi] saved frame %d to %s\n", frame, path);
    }
    free(px);
}

// NICECRASH_RACEHASH=<n>[:<dir>] (tests: exact replays): during a race recorded or replayed with NICECRASH_INPUT_RECORD /
// NICECRASH_INPUT_REPLAY (sdk/input.cpp), log a hash of each presented frame under its race frame (the recorder's own
// count, so a record and its replay line up however long the load took), and save every n-th as <dir>/r_<frame>.bmp.
int sdk_input_race_frame();
static void RaceFrameLog() {
    static const char* s = getenv("NICECRASH_RACEHASH");
    if (!s) return;
    static int every = -1, last = -1;
    static char dir[260];
    if (every < 0) {
        every = atoi(s);
        const char* c = strchr(s, ':');
        snprintf(dir, sizeof dir, "%s", c ? c + 1 : "");
    }
    const int rf = sdk_input_race_frame();
    if (rf < 0 || rf == last) return;
    last = rf;
    const int w = g_w, h = g_h, stride = (w * 3 + 3) & ~3;
    static std::vector<unsigned char> px;
    px.resize((size_t)stride * h);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadBuffer(GL_BACK);
    glReadPixels(0, 0, w, h, 0x80E0 /* GL_BGR */, GL_UNSIGNED_BYTE, px.data());
    u32 hash = 2166136261u;  // FNV-1a
    for (unsigned char b : px) hash = (hash ^ b) * 16777619u;
    fprintf(stderr, "[racehash] frame %d retrace %u hash %08x\n", rf, g_retrace, hash);
    if (every <= 0 || !dir[0] || rf % every) return;
    char path[300];
    snprintf(path, sizeof path, "%s/r_%05d.bmp", dir, rf);
    BITMAPFILEHEADER fh{};
    BITMAPINFOHEADER ih{};
    ih.biSize = sizeof ih;
    ih.biWidth = w;
    ih.biHeight = h;
    ih.biPlanes = 1;
    ih.biBitCount = 24;
    ih.biSizeImage = stride * h;
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof fh + sizeof ih;
    fh.bfSize = fh.bfOffBits + ih.biSizeImage;
    if (FILE* f = fopen(path, "wb")) {
        fwrite(&fh, sizeof fh, 1, f);
        fwrite(&ih, sizeof ih, 1, f);
        fwrite(px.data(), 1, px.size(), f);
        fclose(f);
    }
}

// NICECRASH_HEAPCHECK=1 (debugging): validate every Windows heap once per presented frame and report the first frame
// where one is damaged, to find host-side buffer overruns (exit 0xC0000374 only shows up later, at a free).
static void HeapCheck() {
    static const bool on = getenv("NICECRASH_HEAPCHECK") != nullptr;
    static bool reported;
    if (!on || reported) return;
    HANDLE heaps[64];
    DWORD n = GetProcessHeaps(64, heaps);
    for (DWORD i = 0; i < n && i < 64; i++)
        if (!HeapValidate(heaps[i], 0, nullptr)) {
            fprintf(stderr, "[heapcheck] heap %lu (%p) damaged at retrace %u\n", (unsigned long)i, heaps[i], (unsigned)g_retrace);
            reported = true;
        }
}

void sdk_vi_present_now() {
    if (!g_dc) return;
    LumLog();
    MaybeShot();
    RaceFrameLog();
    SwapBuffers(g_dc);
}
static std::atomic<int> g_lines3d{0};  // the last answer's height, for any thread (sdk_vi_lines3d)
int sdk_vi_lines3d() { return g_lines3d.load(std::memory_order_relaxed); }
// The EFB's size in pixels: the window's (graphics.internal_scale = window), or n lines at the window's shape.
// auto (the default): the window's, but 720 lines on Intel's built-in graphics, where a race at 1080p is held back by
// the GPU (UHD 620 race: 49 fps at 1080, 54 at 720; with a 2048px texture pack 45 against 52) and 720 still looks sharp.
void sdk_vi_window_size(int* w, int* h) {
    int lines = host_cfg().internalLines;
    if (lines < 0) lines = host_weak_gpu() && g_h > 720 ? 720 : 0;
    // Asked for every draw: the answer for the same lines and window is kept.
    static int kLines = -2, kW, kH, outW, outH;
    if (lines == kLines && g_w == kW && g_h == kH) {
        *w = outW;
        *h = outH;
        return;
    }
    kLines = lines, kW = g_w, kH = g_h;
    struct Keep {
        int *w, *h;
        ~Keep() { outW = *w, outH = *h, g_lines3d.store(*h, std::memory_order_relaxed); }
    } keep{w, h};
    if (!lines) {
        *w = g_w;
        *h = g_h;
    } else {
        *h = lines;
        *w = (int)((double)lines * g_w / (g_h ? g_h : 1) + 0.5);
    }
    static int lastW, lastH;  // the log says when the 3D size changes (a player's report shows what they had)
    if (*w != lastW || *h != lastH) {
        lastW = *w;
        lastH = *h;
        fprintf(stderr, "[vi] 3D drawn at %dx%d (window %dx%d)\n", *w, *h, g_w, g_h);
    }
}

// Shows the latest picture (on the render thread when there is one).
// A retrace that found no new picture (the frame was drawn just too late) shows the next one as soon as it is copied:
// otherwise the copy after it could replace it before the next retrace, and the picture would never be seen.
static bool g_presentOwed;  // render thread only

// NICECRASH_PACELOG=1: where late pictures come from. Per retrace: how late the clock check noticed it was due (poll),
// how long the present waited for the render thread (queue), how long it took, and whether a new picture was ready.
// Every 600 retraces one line of histograms (ms buckets <0.5 / <1 / <2 / <4 / >=4) on stderr.
static const bool g_paceLog = getenv("NICECRASH_PACELOG") != nullptr;
static volatile LONGLONG g_paceDue, g_pacePoll;  // the retrace's scheduled time and when it was noticed (QPC)
struct PaceHist {
    unsigned b[5];
    void add(double ms) { b[ms < 0.5 ? 0 : ms < 1 ? 1 : ms < 2 ? 2 : ms < 4 ? 3 : 4]++; }
    void print(const char* name) {
        fprintf(stderr, " %s %u/%u/%u/%u/%u", name, b[0], b[1], b[2], b[3], b[4]);
        memset(b, 0, sizeof b);
    }
};
// gap: |interval between swaps - one retrace|. With the queued swap (display.queued_swap), SwapBuffers returns at once,
// so "present" no longer has the display's wait in it (NICECRASH_FRAMETIME's "queued swaps" line has it), and the gap
// is taken between the GL thread's swaps instead, when pictures reach the display (a picture behind).
static PaceHist g_hPoll, g_hQueue, g_hPresent, g_hGap;
static unsigned g_paceNoNew, g_paceOwedShown;
static double PaceMs(LONGLONG a, LONGLONG b) { return (double)(b - a) * 1000.0 / (double)g_freq.QuadPart; }
extern "C" bool sdk_vi_present_owed() { return rt_on() && g_presentOwed; }
static void PresentPicture() {
    u32 before = g_shown;
    LARGE_INTEGER pace0;
    if (g_paceLog) {
        QueryPerformanceCounter(&pace0);
        if (g_presentOwed) g_paceOwedShown++;
        else g_hQueue.add(PaceMs(g_pacePoll, pace0.QuadPart));
    }
    // The TV shows the XFB the game selected (VISetNextFrameBuffer), once per retrace, as the VI does.
    if (xfb_active() && g_dc) {
        // The retrace can land in the middle of the game's frame: draw what is batched and release the game's GL
        // state (TEV program, logic op) so the presentation quad is drawn plainly; the next draw re-applies it all.
        // (Before this, every third race frame came out black: presented while a TEV program and logic op were live.)
        // gxr_job_done: a held pass (sdk/gxrender.cpp, reuse) stays held, as the quad is not drawn into the EFB.
        gxr_job_done();
        glDisable(GL_COLOR_LOGIC_OP);
        // Also face culling (the shadow volumes' passes turn it on, front faces clockwise: the quad below is
        // counter-clockwise, so a retrace right after a shadow pass culled it, a single black frame) and the texture
        // unit (the quad's texture goes on unit 0).
        glDisable(GL_CULL_FACE);
        glDisable(GL_STENCIL_TEST);
        gxt_active_texture(0);
        u32 addr = g_nextFb ? (u32)(uintptr_t)g_nextFb : gxi_last_copy_dst();
        port_trace("present", addr, g_retrace);
        HeapCheck();
        gxr_gpu_mark("present begins");
        if (xfb_present(addr, g_black && getenv("NICECRASH_HONOR_BLACK"), g_w, g_h)) {
            LumLog();
            if (g_shotWanted) SaveScreenshot(g_w, g_h);  // the player's: without the counter
            sdk_perf_active();  // also starts NICECRASH_PERF's report when its time comes
            sdk_fps_frame(g_w, g_h);  // the counter if on, and the corner notes (controllers, tilt, screenshots, report)
            MaybeShot();
            RaceFrameLog();
            SwapBuffers(g_dc);
            gxr_gpu_mark("presented");
            g_shown++;
            if (g_paceLog) {
                static LONGLONG prevSwap;
                static LONG prevMade = -1;
                static bool prevQueued;
                LARGE_INTEGER t;
                QueryPerformanceCounter(&t);
                g_hPresent.add(PaceMs(pace0.QuadPart, t.QuadPart));
                double retraceMs = (g_frame60 ? 1000.0 : 1001.0) / 60.0;
                const bool queued = glq::SwapQueued();
                if (queued != prevQueued) prevSwap = 0, prevQueued = queued;
                if (queued) {  // between the GL thread's swaps; skipped when two were made since the last picture
                    LONGLONG at;
                    const LONG made = glq::SwapsMade(&at);
                    if (prevSwap && made == prevMade + 1) g_hGap.add(fabs(PaceMs(prevSwap, at) - retraceMs));
                    if (made != prevMade) prevMade = made, prevSwap = at;
                } else {
                    if (prevSwap) g_hGap.add(fabs(PaceMs(prevSwap, t.QuadPart) - retraceMs));
                    prevSwap = t.QuadPart;
                }
            }
        }
        else if (g_paceLog) g_paceNoNew++;
        xfb_rebind_efb();
        g_presentOwed = g_shown == before;
    }
    static int frames;
    if (getenv("NICECRASH_GXSTATS") && ++frames % 60 == 0) {
        GXFrameStats s = gxi_take_stats();
        fprintf(stderr, "[gx] 60 frames: %u bytes, %u draws, %u verts, %u DLs, %u copies, bp %u cp %u xf %u, unk %u\n",
                s.bytes, s.draws, s.vertices, s.displayLists, s.copies, s.bpLoads, s.cpLoads, s.xfLoads, s.unknown);
    }
}

void sdk_vi_present_job() { PresentPicture(); }
static void Present() {
    gxi_flush();  // drain the FIFO: draws land in the EFB, display copies in their XFBs (sdk/xfb.cpp)
    if (rt_on()) rt_present();
    else PresentPicture();
}

// After a pause: more retraces of sound than the queue holds, so it is filled to its slack at once (with the device's
// buffers that waited for sound meanwhile, sdk/ax.cpp: up to 3 x 32 ms more than the ring's slack).
const int kRefill = 12;

static void RunMenu() {
    sdk_menu_begin();
    LARGE_INTEGER t;
    for (;;) {
        QueryPerformanceCounter(&t);
        Pump();
        bool shown = false;
        rt_run([&] {
        if (xfb_active() && g_dc) {
            gxr_end_batch();
            glDisable(GL_COLOR_LOGIC_OP);
            xfb_force_next();
            u32 addr = g_nextFb ? (u32)(uintptr_t)g_nextFb : gxi_last_copy_dst();
            xfb_present(addr, false, g_w, g_h);
            shown = sdk_menu_frame(g_w, g_h);
            if (shown && g_shotWanted) SaveScreenshot(g_w, g_h);
            if (shown) {
                SwapBuffers(g_dc);
                glq::WaitSwap();  // the queued swap too: this loop's own pacing (below) counts on the swap's wait
            }
            xfb_rebind_efb();
        }
        });
        if (!shown) break;
        // ~60 menu frames a second when v-sync doesn't pace the swaps.
        LARGE_INTEGER e;
        QueryPerformanceCounter(&e);
        double ms = (double)(e.QuadPart - t.QuadPart) * 1000.0 / (double)g_freq.QuadPart;
        if (ms < 15.0) Sleep((DWORD)(15.0 - ms));
    }
    sdk_menu_end();
}

// The in-game menu changed display.*: apply the window mode, size and v-sync now.
void sdk_vi_apply_display() {
    if (!g_hwnd) return;
    ApplyWindowMode(host_cfg().windowMode == 0);
    rt_run([] { ApplySwapInterval(); });
}

extern "C" s32 gPhysicsFrame;           // game physics.cpp: the race's tick count
extern "C" volatile s32 gPhysicsSpeedMode;  // its speed mode (2 = slow motion)
extern "C++" double sdk_ax_seconds();  // sdk/ax.cpp
static u32 g_speedCopies;

// NICECRASH_FIXED_CLOCK=1 (sdk/os.cpp, tests: exact replays): a clock made of the game's own work. Each read of the
// clock on the game's thread moves it on 1 us (kStep), and a retrace falls due when that clock reaches it (one each
// 1/59.94 s of it), not when real time does; a wait for the retrace moves the clock up to it. VIWaitForRetrace still
// sleeps to the real retrace, so the game runs at its usual speed, but how much time a frame sees no longer depends on
// how long it really took: a slow frame, a busy PC or a longer load change nothing. Other threads read the clock
// without moving it. (A clock that counted real retraces still drifted: a frame that ran long saw two.)
extern "C" int port_fixed_clock(void);
// Wii ticks. Moved on the game's thread only, read on any: atomic, so that a read on another thread (the music's, the
// sound's) never sees half of a move, which on the 32-bit game is two 4-byte writes (70 s off for that one read).
static std::atomic<s64> g_fixedNow{0};
static_assert(std::atomic<s64>::is_always_lock_free, "the fixed clock is read without a lock");
static const s64 kStep = 61;           // 1 us of Wii time (60.75 ticks) per read on the game's thread
static const s64 kFixedFrom = 60LL * 60750000;  // the clock reads from 60 s on (as a real clock would, after boot)
static s64 FixedRetraceAt(u32 r) { return (s64)r * 60750000 * 1001 / 60000; }
static bool FixedDue() { return g_fixedNow.load(std::memory_order_relaxed) >= FixedRetraceAt(g_retrace + 1); }
static bool GameThread() { return !g_windowThread || GetCurrentThreadId() == g_windowThread; }
void sdk_vi_poll();
s64 sdk_vi_fixed_time() {
    if (GameThread()) {
        g_fixedNow.store(g_fixedNow.load(std::memory_order_relaxed) + kStep, std::memory_order_relaxed);
        if (g_hwnd && FixedDue()) sdk_vi_poll();
    }
    return kFixedFrom + g_fixedNow.load(std::memory_order_relaxed);
}

// Is a retrace due at `now`? (OSGetTime asks with the time it has already read, instead of reading the clock twice.)
bool sdk_vi_due(long long now) {
    return g_hwnd && (double)(now - g_last.QuadPart) >= (double)g_freq.QuadPart * (g_frame60 ? 1000.0 : 1001.0) / 60000.0;
}

// The VI retrace interrupt: every 1/59.94 s. Called from OSGetTime (polled by every wait in the game) and
// VIWaitForRetrace, on the thread that holds the Wii CPU, like an interrupt arriving between instructions.
// Retraces that are due but not delivered yet (the game is busy or waiting): sdk_ax_pump mixes their sound early.
// None while the menu or the focus pause holds the game: that time is given back afterwards. (The menu's waits on the
// render thread mixed sound for it too, and then nothing was mixed until the game had caught up: silence after the
// menu, for as long as it had been open. 2026-12-15)
int sdk_vi_overdue() {
    if (!g_hwnd || g_holding) return 0;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    double frame = (double)g_freq.QuadPart * (g_frame60 ? 1000.0 : 1001.0) / 60000.0;
    double since = (double)(now.QuadPart - g_last.QuadPart);
    return since < frame ? 0 : (int)(since / frame);
}
void sdk_vi_poll() {
    static bool inside;
    if (!g_hwnd || inside) return;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    double frame = (double)g_freq.QuadPart * (g_frame60 ? 1000.0 : 1001.0) / 60000.0;  // display.frame_rate
    double since = (double)(now.QuadPart - g_last.QuadPart);
    if (port_fixed_clock()) {  // due by the fixed clock, only on the game's thread; no retraces are dropped
        if (!GameThread() || !FixedDue()) return;
        since = frame;
    }
    if (since < frame) return;
    inside = true;
    sdk_tl_stall((since - frame) * 1000.0 / (double)g_freq.QuadPart);
    sdk_tl("v.retrace", (int)g_retrace);
    if (g_paceLog && since <= 4 * frame) {
        g_paceDue = g_last.QuadPart + (LONGLONG)frame;
        g_pacePoll = now.QuadPart;
        g_hPoll.add(PaceMs(g_paceDue, now.QuadPart));
    }
    if (since > 4 * frame) sdk_ax_skipped((int)(since / frame) - 1);  // dropped retraces: no sound owed for them
    // Dropped retraces leave the schedule where it was: starting it again from now lost the part of a retrace that had
    // passed, up to 16 ms of sound that nothing made up (small skips after every load, 2026-12-15).
    // NICECRASH_OLDSTALL=1 (testing): as it was.
    static const bool oldStall = getenv("NICECRASH_OLDSTALL") != nullptr;
    if (since <= 4 * frame) g_last.QuadPart += (LONGLONG)frame, VLockAdjust(frame);
    else if (oldStall) g_last.QuadPart = now.QuadPart;
    else g_last.QuadPart += (LONGLONG)((int)(since / frame) * frame);
    // The retrace can land on any game thread (whichever holds the Wii CPU), but only the window's thread receives its
    // messages: pumping, the focus pause and the menu wait for that thread's next retrace. (A pause entered on another
    // thread could never end: the window thread, blocked on the CPU, would stop answering and Windows would ghost it.)
    const bool quiet = g_quietWait && GetTickCount() - g_pumpAt < kQuietMs;
    const bool windowThread = GetCurrentThreadId() == g_windowThread && !quiet;
    static bool told;
    if (!windowThread && !quiet && !told) {
        told = true;
        fprintf(stderr, "[vi] a retrace on another game thread (%lu): window work waits for the window thread\n",
                GetCurrentThreadId());
    }
    if (windowThread) Pump();
    sdk_tl("v.pumped", windowThread);
    // game.pause_unfocused (launched runs): the game stops while another window has the focus.
    if (windowThread) LogFocus(FocusedNow());
    if (windowThread && host_cfg().pauseUnfocused && (PlayerAway() || IsIconic(g_hwnd))) {
        LARGE_INTEGER p0;
        QueryPerformanceCounter(&p0);
        sdk_input_motors_hold(true);
        g_holding = true;
        sdk_ax_count_pause();
        fprintf(stderr, "[vi] paused: the window is in the background%s (game.pause_unfocused)\n",
                IsIconic(g_hwnd) ? " (minimised)" : "");
        fflush(stderr);
        while (!FocusedNow() || IsIconic(g_hwnd)) {
            Pump();
            Sleep(30);
        }
        LogFocus(true);
        fprintf(stderr, "[vi] resumed after %.1f s\n", [&] {
            LARGE_INTEGER n;
            QueryPerformanceCounter(&n);
            return (double)(n.QuadPart - p0.QuadPart) / (double)g_freq.QuadPart;
        }());
        g_holding = false;
        sdk_input_motors_hold(false);
        QueryPerformanceCounter(&g_last);  // no catch-up burst afterwards
        sdk_ax_skipped(kRefill);
        sdk_fps_restart();
        sdk_time_add_pause(g_last.QuadPart - p0.QuadPart);
    }
    // Test hook, NICECRASH_PAUSETEST=<first retrace>:<every n retraces>:<ms>: the same pause as a background window,
    // on a schedule (the 2026-11-17 watchdog crash: a pause while the game waited for the physics thread).
    static const char* pt = getenv("NICECRASH_PAUSETEST");
    if (pt) {
        static unsigned first = 0, every = 0, ms = 0;
        if (!every) sscanf(pt, "%u:%u:%u", &first, &every, &ms);
        if (every && g_retrace >= first && (g_retrace - first) % every == 0) {
            LARGE_INTEGER p0;
            QueryPerformanceCounter(&p0);
            fprintf(stderr, "[pausetest] retrace %u: pausing %u ms\n", g_retrace, ms);
            Sleep(ms);
            QueryPerformanceCounter(&g_last);
            sdk_time_add_pause(g_last.QuadPart - p0.QuadPart);
        }
    }
    // Test hook, NICECRASH_MP3TEST=<retrace>[:<track>]: from that retrace, ask the game's SD-card player
    // (game/sdmp3.cpp) to play a custom-soundtrack track, as the Options' Track Music choice would.
    static const char* mt = getenv("NICECRASH_MP3TEST");
    if (mt) {
        static unsigned at = 0, track = 0;
        static bool done;
        if (!at) sscanf(mt, "%u:%u", &at, &track);
        if (!done && g_retrace >= at) {
            done = true;
            RequestMp3Track((s32)track);
            EnableMp3();
            fprintf(stderr, "[mp3test] retrace %u: requested track %u\n", g_retrace, track);
        }
    }
    // The Nice Crash menu (sdk/menu.cpp): the game thread waits here, at its retrace, while the menu runs over the
    // last picture; audio underruns to silence (AX isn't ticked). The clock restarts afterwards (no catch-up).
    if (windowThread && (sdk_input_take_menu_request() | sdk_menu_test_wants_open())) {
        LARGE_INTEGER p0;
        QueryPerformanceCounter(&p0);
        sdk_input_motors_hold(true);
        g_holding = true;
        RunMenu();
        g_holding = false;
        sdk_input_motors_hold(false);
        QueryPerformanceCounter(&now);
        g_last = now;
        sdk_ax_skipped(kRefill);
        sdk_time_add_pause(now.QuadPart - p0.QuadPart);
    }
    g_retrace++;
    // NICECRASH_SPEEDLOG=1: every 600 retraces, real time against retraces, the game's physics ticks (16.683 ms each),
    // display copies and the audio mixed, to measure game speed.
    static const bool speedLog = getenv("NICECRASH_SPEEDLOG") != nullptr;
    static u32 slowMotion;  // retraces spent in the game's slow motion
    if (speedLog && gPhysicsSpeedMode == 2) slowMotion++;
    if (speedLog && g_retrace % 600 == 0) {
        LARGE_INTEGER t;
        QueryPerformanceCounter(&t);
        fprintf(stderr, "[speed] real %.4f retrace %u tick %d copies %u shown %u audio %.4f\n",
                (double)t.QuadPart / (double)g_freq.QuadPart, g_retrace, gPhysicsFrame, g_speedCopies, g_shown, sdk_ax_seconds(), slowMotion);
    }
    // NICECRASH_QUIT_AT=<retrace>: exit cleanly there (the launcher's scripted texture dump, "Enhance my game").
    static const int quitAt = getenv("NICECRASH_QUIT_AT") ? atoi(getenv("NICECRASH_QUIT_AT")) : 0;
    if (quitAt > 0 && (int)g_retrace >= quitAt) {
        fprintf(stderr, "[vi] quit at retrace %d\n", quitAt);
        fflush(stderr);
        ExitProcess(0);
    }
    if (g_paceLog && g_retrace % 600 == 0) {
        fprintf(stderr, "[pace] retrace %u:", g_retrace);
        g_hPoll.print("poll");
        g_hQueue.print("queue");
        g_hPresent.print("present");
        g_hGap.print("gap");
        fprintf(stderr, " nonew %u owedshown %u\n", g_paceNoNew, g_paceOwedShown);
        g_paceNoNew = g_paceOwedShown = 0;
    }
    g_copiesSinceRetrace = 0;
    g_copyCallsSinceRetrace = 0;
    sdk_tl("v.pre", 0);
    if (g_pre) g_pre(g_retrace);
    sdk_tl("v.present", 0);
    Present();
    sdk_tl("v.ax", 0);
    sdk_ax_tick();
    sdk_tl("v.post", 0);
    if (g_post) g_post(g_retrace);
    sdk_tl("v.done", 0);
    inside = false;
    // Test hook, NICECRASH_STALLTEST=<first retrace>:<every n retraces>:<ms>[/<ms>...]: after that retrace the game's
    // thread stops for that long, holding the Wii CPU as a long load step does (the lengths are taken in turn). For
    // what a stall does to the sound (sdk/ax.cpp, waiting for the sound).
    static const char* stallTest = getenv("NICECRASH_STALLTEST");
    if (stallTest) {
        static unsigned first, every, n, next;
        static int ms[16];
        static bool parsed;
        if (!parsed) {
            parsed = true;
            const char* p = strchr(stallTest, ':');
            if (sscanf(stallTest, "%u:%u", &first, &every) == 2 && every && p && (p = strchr(p + 1, ':')))
                while (n < 16) {
                    ms[n++] = atoi(++p);
                    if (!(p = strchr(p, '/'))) break;
                }
            if (!n) every = 0;
        }
        if (every && n && g_retrace >= first && (g_retrace - first) % every == 0) {
            const int m = ms[next++ % n];
            void sdk_ax_test_counts(double* missedMs, int* covered);
            double missed;
            int covered;
            sdk_ax_test_counts(&missed, &covered);
            fprintf(stderr, "[stalltest] retrace %u: the game stops for %d ms (sound missing so far %.0f ms, stalls covered %d)\n",
                    g_retrace, m, missed, covered);
            LARGE_INTEGER s0, s1;
            QueryPerformanceCounter(&s0);
            do {
                Sleep(1);
                QueryPerformanceCounter(&s1);
            } while ((s1.QuadPart - s0.QuadPart) * 1000 < (LONGLONG)m * g_freq.QuadPart);
        }
    }
}

// Waits until the next retrace is due on a high-resolution timer (Windows 10 1803+): Sleep(1) woke up to 2 ms late,
// so the retrace was noticed late and the game's next frame started late (NICECRASH_PACELOG, 2026-12-09: 40% of
// retraces 1-2 ms late). The schedule is unchanged; only the wake-up is on time. NICECRASH_SLEEPWAIT=1: the old way.
static HANDLE RetraceTimer() {
    static HANDLE t = [] {
        if (getenv("NICECRASH_SLEEPWAIT")) return (HANDLE) nullptr;
        HANDLE h = CreateWaitableTimerExW(nullptr, nullptr, 0x2 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */,
                                          TIMER_ALL_ACCESS);
        return h;  // null on older Windows: Sleep(1) as before
    }();
    return t;
}

// Under Wine a waitable timer is kept by the wineserver, another process: when that is busy (the first pictures of a
// race, AMD mini PC under Batocera, 2026-12-15) the timer came late or not at all, and the game slept out the wait's
// 100 ms limit: no retrace, a gap in the sound. NtDelayExecution sleeps inside this process there, to well under 1 ms.
// NICECRASH_WINETIMER=1: the timer, as on Windows (testing).
typedef LONG(NTAPI* DelayFn)(BOOLEAN, LARGE_INTEGER*);
static DelayFn WineDelay() {
    static DelayFn f = [] {
        if (!WineVersion() || getenv("NICECRASH_WINETIMER")) return (DelayFn) nullptr;
        return (DelayFn)(void*)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtDelayExecution");
    }();
    return f;
}

void VIWaitForRetrace(void) {
    if (!g_hwnd) CreateGameWindow();
    u32 start = g_retrace;
    sdk_tl("g.vwait", (int)start);
    HANDLE timer = RetraceTimer();
    while (g_retrace == start) {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        double frame = (double)g_freq.QuadPart * (g_frame60 ? 1000.0 : 1001.0) / 60000.0;
        double left = (double)(g_last.QuadPart - now.QuadPart) + frame;  // QPC ticks until the retrace is due
        // Give the Wii CPU to other game threads while this one is blocked on the retrace.
        sdk_cpu_release();
        if (left > 0 && WineDelay()) {
            LARGE_INTEGER due;
            due.QuadPart = -(LONGLONG)((left < frame ? left : frame) * 1e7 / (double)g_freq.QuadPart) - 1;
            WineDelay()(FALSE, &due);
            sdk_tl("w.slept", 0);
        } else if (timer && left > 0) {
            LARGE_INTEGER due;
            double hns = (left < frame ? left : frame) * 1e7 / (double)g_freq.QuadPart;  // in 100 ns, relative
            due.QuadPart = -(LONGLONG)(hns > 1 ? hns : 1);
            sdk_tl("w.settimer", (int)(-due.QuadPart / 10));
            BOOL set = SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
            sdk_tl("w.wait", set);
            DWORD r = 0;
            if (set) r = WaitForSingleObject(timer, 100);
            else Sleep(1);
            sdk_tl("w.waited", (int)r);
        }
        else if (timer) SwitchToThread();  // due now: only let a waiting thread in, then poll
        else Sleep(1);
        sdk_cpu_acquire();
        sdk_tl("w.cpu", 0);
        if (port_fixed_clock() && GameThread()) {  // the real retrace has come: the fixed clock moves up to it
            QueryPerformanceCounter(&now);
            if ((double)(now.QuadPart - g_last.QuadPart) >= frame && !FixedDue())
                g_fixedNow.store(FixedRetraceAt(start + 1), std::memory_order_relaxed);
        }
        sdk_vi_poll();
    }
    sdk_tl("g.vwaited", (int)g_retrace);
}

// GX synchronisation the SDK implements with GPU interrupts: on the host the interpreter runs synchronously, so
// "draw done" is true as soon as the FIFO has been interpreted.
void GXDrawDone(void) {
    gxi_flush();
    rt_run([] { gxr_resolve_copies(); });
    rt_wait();
}
void GXWaitDrawDone(void) {
    gxi_flush();
    rt_run([] { gxr_resolve_copies(); });
    rt_wait();
}
// HandleFrameSync (patches/render-thread): the last frame's drawing is done once this returns.
void port_gx_frame_wait(void) { rt_wait(); }
// Frame pacing: the GPU finishes a frame's display copy no sooner than the next retrace (the game keeps it a frame
// behind with breakpoints, and the VI shows one XFB per retrace). The host interprets the FIFO at once, which let
// menus render ~10 frames per retrace, some of them empty (black flashes). So the first flush after a display copy
// waits for the next retrace, as the game's own waits on the GPU would on the Wii. (Deferring the FIFO to the
// retrace instead deadlocks: the game busy-waits on a draw-sync flag without polling the clock.)
// NICECRASH_NOPACE turns it off.
// Like the SDK's GXFlush, pending ("dirty") GX state is written to the pipe first: inside a display list this is
// how the vertex descriptor gets into the list (GXEndDisplayList -> GXGetCPUFifo -> GXFlush on the Wii).
void __sdk_unused_GXFlush(void);
bool sdk_fifo_capturing();
void GXFlush(void) {
    __sdk_unused_GXFlush();
    if (sdk_fifo_capturing()) return;
    // NICECRASH_FLUSHPACE=1: the old pacing (the first flush after a display copy waited for the retrace; it could
    // land in the middle of the next frame and hold the race at 30 fps).
    static const bool flushPace = getenv("NICECRASH_FLUSHPACE") != nullptr && getenv("NICECRASH_NOPACE") == nullptr;
    if (flushPace && sdk_vi_copies_since_retrace() > 0) VIWaitForRetrace();
    gxi_flush();
}

// Frame pacing: the GPU shows at most one new picture per retrace. A second display copy requested in the same
// retrace interval (the title and menus would otherwise run ~100 frames a retrace) waits for the next retrace;
// a frame that already waited (the race syncs to the retrace itself) is not held back. NICECRASH_NOPACE=1: off.
void __sdk_unused_GXCopyDisp(void* dest, u8 clear);  // GXBool
void GXCopyDisp(void* dest, u8 clear) {
    static const bool pace = getenv("NICECRASH_NOPACE") == nullptr && getenv("NICECRASH_FLUSHPACE") == nullptr;
    if (pace && g_copyCallsSinceRetrace > 0) VIWaitForRetrace();
    else sdk_cpu_let_in();
    g_copyCallsSinceRetrace++;
    g_speedCopies++;
    static const int slowMs = getenv("NICECRASH_SLOWMS") ? atoi(getenv("NICECRASH_SLOWMS")) : 0;  // testing: a slow PC
    if (slowMs > 0) Sleep(slowMs);
    // NICECRASH_HITCHLOG=1 (testing): every game frame that took over 50 ms (the game held up), on stderr.
    static const bool hitchLog = getenv("NICECRASH_HITCHLOG") != nullptr;
    if (hitchLog) {
        static LARGE_INTEGER f, last;
        LARGE_INTEGER now;
        if (!f.QuadPart) QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&now);
        const double ms = last.QuadPart ? (now.QuadPart - last.QuadPart) * 1000.0 / f.QuadPart : 0;
        if (ms > 50) fprintf(stderr, "[hitch] %.0f ms before the picture of retrace %u\n", ms, g_retrace);
        if (ms > 50 && *sdk_log_stamp()) fprintf(stderr, "%s[hitch] ends here\n", sdk_log_stamp());
        last = now;
    }
    __sdk_unused_GXCopyDisp(dest, clear);
}

}  // extern "C"

u32 sdk_vi_retrace_count() { return g_retrace; }

// NICECRASH_NO_REAL_INPUT=1 (testing): a hidden game that takes itself for focused doesn't hear this PC's keyboard and
// mouse (a click elsewhere was the remote's A).
bool sdk_vi_no_real_input() {
    static const bool on = getenv("NICECRASH_NO_REAL_INPUT") != nullptr;
    return on;
}

// The mouse as the Wii Remote pointer: its position over the picture as -1..1 (x right, y down), as KPAD reports
// the pointer. False when the window is not focused or the cursor is outside the picture.
bool sdk_vi_pointer(float* x, float* y) {
    if (!FocusedNow() || sdk_vi_no_real_input()) return false;
    POINT p;
    if (!GetCursorPos(&p) || !ScreenToClient(g_hwnd, &p)) return false;
    p.y -= g_overTop;
    // The picture as xfb_present draws it: 16:9 (or 4:3) centred with black bars outside, and in it the XFB's 448
    // of 480 lines, centred.
    float want = sdk_widescreen() ? 16.0f / 9.0f : 4.0f / 3.0f, have = (float)g_w / (float)(g_h ? g_h : 1);
    int vw = g_w, vh = g_h;
    if (have > want * 1.01f) vw = (int)(g_h * want + 0.5f);
    else if (have < want / 1.01f) vh = (int)(g_w / want + 0.5f);
    float left = (g_w - vw) / 2.0f, vtop = (g_h - vh) / 2.0f;
    float top = vtop + vh * (480.0f - 448.0f) / 2.0f / 480.0f, height = vh * 448.0f / 480.0f;
    *x = 2.0f * (p.x - left) / vw - 1.0f;
    *y = 2.0f * (p.y - top) / height - 1.0f;
    return *x >= -1.0f && *x <= 1.0f && *y >= -1.0f && *y <= 1.0f;
}
bool sdk_vi_mouse_button() { return FocusedNow() && !sdk_vi_no_real_input() && (GetAsyncKeyState(VK_LBUTTON) & 0x8000); }
bool sdk_vi_has_focus() { return FocusedNow(); }
bool sdk_vi_player_away() { return PlayerAway(); }  // sdk/ax.cpp: the mute
bool sdk_vi_holding() { return g_holding; }
void* sdk_vi_hwnd() { return g_hwnd; }

// Direct EFB pixel access. The Wii maps the EFB at 0x08000000 (uncached) for these; the host EFB is an OpenGL
// framebuffer. Depth peeks (the sun's visibility test): sdk/gxrender.cpp. Colour peeks answer black; pokes are dropped.
u32 gxr_peek_z(u16 x, u16 y);
extern "C" {
void GXPeekZ(u16 x, u16 y, u32* z) {
    u32 v = gxr_peek_z(x, y);
    if (z) *z = v;
}
void GXPokeZ(u16, u16, u32) {}
void GXPeekARGB(u16 x, u16 y, u32* color) {
    (void)x, (void)y;
    if (color) *color = 0;
}
void GXPokeARGB(u16, u16, u32) {}
}
