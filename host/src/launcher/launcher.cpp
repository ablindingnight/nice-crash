// Nice Crash launcher (handoff step 7, design NICE_CRASH_UI_DESIGN.md section 3, mockups/launcher_home.html).
// Screens: Home, the disc picker, the first-run checklist and Settings (Game files, Display, Graphics, Audio,
// Controls, Language, Builds, Logs, About). Starts build/NiceCrashGame.exe with the chosen settings.
// Pad first, mouse welcome: arrows/D-pad move, Enter/A acts, Esc/B goes back, Q E / LB RB switch pages (in
// Settings also Left/Right on a row without a value), Start plays, Y opens Settings.
#include "launcher.h"
#include "browse.h"
#include <shellapi.h>
#include <shobjidl.h>
#include <mmsystem.h>
#include <xinput.h>
#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <atomic>
#include <mutex>
#include <thread>
#include "portconfig.h"
#include "winraise.h"
#include "uisound.h"
#include "project.h"
#include "dumpcheck.h"
#include "settings.h"
#include "tasks.h"
#include "truckrun.h"
#include "update.h"
#include "bindings.h"
#include "dijoy.h"
#include "wheel.h"
#include "wiistatus.h"
#include "wiipairui.h"
#include "wiiproto.h"
#include "presets.h"
#include "kiosk.h"
#include "language.h"
#include "savebackup.h"
#include "ui.h"
#include "audiodev.h"

#ifndef LAUNCHER_BUILD_TAG
#define LAUNCHER_BUILD_TAG ""  // build.sh: "+<commit>" for builds made after the version's release tag
#endif

using namespace ui;
using tasks::State;

namespace {

enum Screen { HOME, DISC, FIRSTRUN, SETTINGS, BROWSE, PADGUIDE, FUNFACTS };
enum Page { P_FILES, P_DISPLAY, P_GRAPHICS, P_AUDIO, P_CONTROLS, P_WIIMOTE, P_LANGUAGE, P_BUILDS, P_LOGS, P_ABOUT, P_COUNT };

struct App {
    HWND hwnd = nullptr;
    Screen screen = HOME;
    int page = P_DISPLAY;
    State st;
    bool resetFocus = true;     // put focus on the screen's default widget this frame
    bool pendingFocus = false;  // a screen change: settle focus at the start of the next frame
    int wantFocus = -1;
    // Settings is one long list: past a page's last row comes the next page. Focus indexes of the page drawn last:
    // "Back to home", the first and last stop for Up/Down, and the last row (where Up from the next page lands).
    int flowBack = -1, flowFirst = -1, flowLast = -1, flowRow = -1;
    bool flowEnd = false;       // the page opens from below: focus its last row
    // disc picker
    std::vector<tasks::Candidate> cands, extra;   // extra: folders the player picked or dropped
    int candSel = 0;
    bool scanStarted = false;
    bool scanPending = false, discMoved = false;  // the search is still running; the player has moved the highlight
    bool showDumpHelp = false;
    // first run
    bool showDetails = false;
    bool demoChecklist = false;
    bool checkRefreshed = false;
    bool offerShortcuts = false, scDesktop = true, scStart = true;
    // settings
    float scroll = 0, scrollWant = -1;
    // fun facts (under About)
    int aboutFactIdx = -1;
    int homeFactIdx = -1;        // Home's "Did you know?" line: a new one each time Home opens
    bool factsFromHome = false;  // Fun facts was opened from Home: Back goes there
    bool homeCardFocus = false;  // Home opens with the focus on its card (back from Fun facts)
    float factsScroll = 0;
    // messages
    std::wstring toast;
    double toastUntil = 0, toastSince = 0;
    std::wstring playError;
    bool unsavedWarned = false;
    bool focusBinds = false;     // "Change buttons": Controls opens on its first button row  // closing with settings the disk refused: told once
    std::wstring start64Error;  // the 64-bit game didn't start: Home says so and offers the 32-bit one
    bool ran32For64 = false;    // PLAY started the 32-bit game because the chosen 64-bit one is missing
    bool gameRunning = false;
    Screen browseFrom = DISC;                                // our own file chooser: where it returns to
    Screen guideFrom = HOME;                                 // the button guide: where Done goes back to
    int guidePs = -1;                                        // its button names: 0 Xbox-style, 1 PlayStation, -1 not looked yet
    std::function<void(const std::string&)> browsePicked;    // and what gets the choice
    bool startedByPlay = false, exitAsked = false;  // --play; Select + Start held: close everything
    bool showAsked = false;    // the game's "Quit to launcher": come back when it has ended
    ULONGLONG endBy = 0;       // the game said it is quitting: still running then, it is ended
    int raiseTries = 0;        // under Wine, asks for the front again while this counts up to its limit
    ULONGLONG raiseNext = 0;
    bool directPlay = false;   // --play: the window stays hidden unless something needs the player
    bool runsLoaded = false, lastFailed = false;  // cached run history for Home (reloaded on Go(HOME) and game exit)
    tasks::Run lastRun;
    // titlebar buttons in window pixels, for hit-testing
    RECT tbTheme{}, tbGear{}, tbMin{}, tbClose{};
    float tbBottom = 52;
    ULONGLONG t0 = 0;
} A;

// Windows' file window runs its own message loop, whose WM_PAINT would draw a frame inside the one that opened it
// (the inner frame's end leaves ui::g without its Graphics: a crash once the outer one goes on). It opens after
// Render() instead.
std::function<void()> g_afterRender;

const UINT WM_GAME_EXIT = WM_APP + 1;
const UINT WM_UPDATED = WM_APP + 9;  // the new version runs: leave

double Now() { return (GetTickCount64() - A.t0) / 1000.0; }

bool g_padLast = false;  // the last button came from the pad: hints show pad glyphs
bool g_uiShot = false;   // --ui-shot: a picture, not a window (no sound; transitions drawn finished unless asked)
void UiCue(uisound::Cue c);

// Background animation (design 3.2 and display.background_animation): the Home truck run and the emblem's turning
// star ring. "auto" follows Windows' "Show animations in Windows" (SPI_GETCLIENTAREAANIMATION).
bool AnimationOn() {
    std::string v = Settings_Get("display.background_animation");
    if (v == "on") return true;
    if (v == "off") return false;
    BOOL on = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0);
    return on != FALSE;
}

// Short transitions (the Settings tab, the row highlight, Home's tile ring): about a tenth of a second, eased, only
// while animations are on; off, everything moves at once as before. --ui-shot draws them finished, or, with
// NICECRASH_UISHOT_ANIM=<seconds>, every transition that far in (for pictures of one in motion).
float g_shotAnim = -1;
double g_slideUntil = 0;  // a transition runs until then: frames keep coming (ContinuousFull)
unsigned g_frameNo = 0;   // Frame() calls: "drawn in the frame before this one" tells a move from a new screen
bool SlidesOn() { return g_uiShot ? g_shotAnim >= 0 : AnimationOn(); }
float Slide(double start, float dur);
// The key hints (ENTER / START, Q / LB, E / RB) cross-fade for 0.15 s when the hands move between keyboard and pad.
bool g_padShown = false;
double g_padSince = -1;
void TrackPadGlyphs() {  // once per frame
    if (g_frameNo <= 1) g_padShown = g_padLast;
    if (g_padShown != g_padLast) g_padShown = g_padLast, g_padSince = Now();
}
float PadBlend() {  // 1: the glyphs of the input in use; below, still fading from the other's
    if (g_uiShot) return g_shotAnim >= 0 ? Slide(0, 0.15f) : 1;  // a picture with ANIM: as if the input just changed
    return g_padSince < 0 ? 1 : Slide(g_padSince, 0.15f);
}
void PadKey(const wchar_t* kb, const wchar_t* pad, float x, float y, float* wOut) {
    ui::KeyMorph(g_padLast ? pad : kb, g_padLast ? kb : pad, PadBlend(), x, y, wOut);
}
float Slide(double start, float dur) {  // 0..1, ease-out cubic
    if (!SlidesOn()) return 1;
    float t = g_uiShot ? g_shotAnim / dur : (float)((Now() - start) / dur);
    t = std::max(0.f, std::min(1.f, t));
    if (t < 1 && !g_uiShot) g_slideUntil = std::max(g_slideUntil, start + dur + 0.02);
    const float u = 1 - t;
    return 1 - u * u * u;
}

float g_runL = 0, g_runSx = 1;  // the hills mapping the truck was last drawn with
float g_animClock = 0;      // seconds of animation shown (stands still while the animation is off or paused)
double g_animLast = -1;
float g_animAcc = 0;

// Once per frame: steps the truck run at a fixed 30 fps while Home is showing, the animation is on and the game
// isn't running (the main loop stops rendering altogether while the window is hidden or minimised).
void AdvanceAnimation() {
    double now = Now();
    float dt = g_animLast < 0 ? 0 : (float)std::min(0.1, now - g_animLast);
    g_animLast = now;
    if (!AnimationOn()) {
        truckrun::Park();
        g_animAcc = 0;
        return;
    }
    if (A.screen != HOME || tasks::GameRunning()) return;
    g_animClock += dt;
    g_animAcc += dt;
    const float frame = 1.f / 30;
    while (g_animAcc >= frame) {
        truckrun::Step(frame);
        g_animAcc -= frame;
    }
}

bool OwnPicker();
void Toast(const std::wstring& s, double seconds = 3.5) {
    if (A.toast.empty() || Now() > A.toastUntil) A.toastSince = Now();  // a new toast rises; a replaced one stays put
    A.toast = s;
    A.toastUntil = Now() + seconds;
}

// settings.ini was found unreadable (zero bytes after a power cut, ...) and moved aside by lib/settings.cpp, possibly by the game:
// say so once, on the launcher's first screen. A notice that doesn't block.
void TellDamagedSettings() {
    static bool checked;
    if (checked) return;
    checked = true;
    std::string name;
    if (!Settings_TakeDamagedNotice(name)) return;
    // The process which set the file aside already logged it, with the new name.
    Toast(L"Your settings file was damaged, so your settings are back to their defaults. The old file is kept as " + ui::W(name) + L".", 10);
}

// The Updates row's line while no new version is out. Under Wine there's no Update button (selfupdate.cpp), only Get
// it, which shows the page's address where the launcher's own picker is on (Batocera has no browser) and opens the
// page where it's off.
const wchar_t* UpdatesIdleHelp(bool wine, bool ownPicker) {
    if (!wine) return L"Nothing is downloaded until a new version is out and you press Update.";
    return ownPicker ? L"Nothing is downloaded by itself. When a new version is out, Get it shows its download page's address."
                     : L"Nothing is downloaded by itself. When a new version is out, Get it opens its download page.";
}
void OpenReleasePage(const update::Result& r) {
    if (OwnPicker()) Toast(r.url);  // no browser there
    else ShellExecuteW(nullptr, L"open", r.url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}
// The download came with the game ready-made, and its exe is gone: antivirus programs remove files they don't know. It can't
// be built here, only fetched again.
bool GameFileGone() { return !A.st.built && tasks::RepoRoot().empty(); }
void GetAgain() {
    const std::wstring page = L"https://github.com/ablindingnight/nice-crash/releases/latest";
    if (update::Managed()) Toast(L"Your game launcher installed Nice Crash: repair or reinstall it there.");
    else if (OwnPicker()) Toast(page);
    else ShellExecuteW(nullptr, L"open", page.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}
std::string g_restoreAsked;  // Game files > Save backups: Restore pressed once on this one (until g_restoreAskedUntil)
double g_restoreAskedUntil;

// The game file is missing (GameFileGone): the ways to fix it, as links in one place (Home's build row, Builds).
// Windows Security's protection history shows an antivirus removal and can put the file back; it isn't there under
// Wine. The log line is written once per run, so View log has the missing path in it.
void Reveal(const std::string& path);
float MissingGameLinks(float x, float y, Align a, std::vector<std::pair<int, std::pair<float, float>>>* rects = nullptr) {
    static bool logged = false;
    if (!logged) {
        logged = true;
        tasks::LogLine("[launcher] the game file is missing: %s", tasks::GameExe().c_str());
    }
    float h = 0, w;
    if (!portcfg::UnderWine()) {
        if (rects) rects->push_back({g.focusCount, {y + A.scroll, 26}});
        if (Link(L"Windows Security", x, y, 15, col::tilt, true, &w, a))
            ShellExecuteW(nullptr, L"open", L"windowsdefender://threat/", nullptr, nullptr, SW_SHOWNORMAL);
        h += 26;
    }
    if (GetFileAttributesA(tasks::LogPath().c_str()) != INVALID_FILE_ATTRIBUTES) {
        if (rects) rects->push_back({g.focusCount, {y + h + A.scroll, 26}});
        if (Link(L"View log", x, y + h, 15, col::tilt, true, &w, a)) Reveal(tasks::LogPath());
        h += 26;
    }
    return h;
}

std::wstring NoV(const std::wstring& tag) { return !tag.empty() && tag[0] == L'v' ? tag.substr(1) : tag; }

void Go(Screen s) {
    A.screen = s;
    A.pendingFocus = true;
    A.scroll = 0;
    if (s == HOME) {
        A.st = tasks::Refresh();
        A.runsLoaded = false;
        if (!g_uiShot && A.homeFactIdx >= 0) A.homeFactIdx = (A.homeFactIdx + 1) % 3;
    }
}

extern int g_bindCol;
extern bool g_padLast;
void OpenGuide();  // the button guide (below)
void OpenFunFacts();  // fun decompilation facts (below)
float FactCard(int line, float x, float y, float w, float fSize, bool mouseOk, int* idxOut);  // "Did you know?" (below)
void GoPage(int p) {
    A.screen = SETTINGS;
    int next = (p + P_COUNT) % P_COUNT;
    if (next == P_ABOUT && !g_uiShot) A.aboutFactIdx = (A.aboutFactIdx < 0) ? 0 : (A.aboutFactIdx + 1) % 3;
    A.page = next;
    A.pendingFocus = true;
    A.flowEnd = false;
    A.scroll = 0;
    g_bindCol = g_padLast ? 1 : 0;  // Controls: with a pad in hand, its own column first
}

// "Change buttons" (Home): Controls with the focus on the first button row, scrolled to it.
void GoButtons() {
    GoPage(P_CONTROLS);
    A.focusBinds = true;
}
int g_firstBindIdx = -1, g_steerIdx = -1;  // Controls: focus slots of the first button row and of "Steer with"

// Default focus: the first widget that calls this on a frame after a screen change.
void DefaultFocus(int idx) {
    if (A.resetFocus) {
        g.focus = idx;
        A.resetFocus = false;
    }
}

std::wstring Up(std::wstring s) {
    for (auto& c : s) c = towupper(c);
    return s;
}

// ---------------------------------------------------------------- shared pieces

bool g_winLight = false, g_winLightInit = false;
int g_winTextScale = 100;
void RefreshWinTheme() {
    DWORD val = 0, sz = sizeof val;
    LONG rc = RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                           L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &val, &sz);
    g_winLight = (rc == ERROR_SUCCESS && val == 1);
    // Test only: NICECRASH_UISHOT_WINLIGHT=1|0 stands in for Windows' light or dark mode in a --ui-shot picture, so
    // Auto can be pictured both ways without touching the PC's setting. A normal start does not read it.
    if (const char* e = g_uiShot ? getenv("NICECRASH_UISHOT_WINLIGHT") : nullptr) g_winLight = atoi(e) != 0;
    DWORD ts = 100;
    sz = sizeof ts;
    rc = RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Accessibility",
                      L"TextScaleFactor", RRF_RT_REG_DWORD, nullptr, &ts, &sz);
    g_winTextScale = (rc == ERROR_SUCCESS && ts >= 100 && ts <= 225) ? (int)ts : 100;
    g_winLightInit = true;
}
bool IsLightTheme() {
    // Test only: NICECRASH_THEME=light|dark picks the theme for a --ui-shot picture, whatever settings.ini says. A
    // normal start does not read it.
    if (const char* env = g_uiShot ? getenv("NICECRASH_THEME") : nullptr) {
        if (!strcmp(env, "light")) return true;
        if (!strcmp(env, "dark")) return false;
    }
    const char* s = Settings_Get("launcher.theme");
    if (!strcmp(s, "light")) return true;
    if (!strcmp(s, "auto")) {
        if (!g_winLightInit) RefreshWinTheme();
        return g_winLight;
    }
    return false;
}
extern bool g_dirty;
void ToggleTheme() {
    const bool toLight = !IsLightTheme();
    Settings_Set("launcher.theme", toLight ? "light" : "dark");
    ui::SetTheme(toLight ? 1 : 0);
    g_dirty = true;
}

const wchar_t* g_titleTip = nullptr;  // the title-bar button under the mouse: its name, and where the label goes
float g_titleTipX = 0, g_titleTipY = 0;
void DrawTitleTip() {
    if (!g_titleTip) return;
    const float w = TextWidth(g_titleTip, F_BODY_SEMI, 13) + 20;
    const float x = std::max(g.viewL + 8, std::min(g_titleTipX - w / 2, g.viewR - 8 - w)), y = g_titleTipY;
    FillRound(x, y, w, 26, 5, Alpha(col::panelHi, 0.97f));
    StrokeRound(x, y, w, 26, 5, Alpha(col::dim, 0.45f), 1);
    Text(g_titleTip, F_BODY_SEMI, 13, x + w / 2, y + 5, col::fg, CENTER);
}

// Along the window's top edge (g.viewT): a 3:2 window shows more than the 720 rows, and its buttons stay in the corner.
void TitleBar() {
    float L = g.viewL, R = g.viewR, T = g.viewT;
    Star(L + 28 + 8, T + 26, 8, ui::Theme() ? col::goldTxt : col::gold);
    float w = Text(L"NICE CRASH", F_DISPLAY, 15, L + 52, T + 18, col::fg, LEFT, 0.14f);
    Text(L"launcher " LAUNCHER_VERSION LAUNCHER_BUILD_TAG, F_MONO, 12, L + 52 + w + 14, T + 19, col::dim);
    const bool light = IsLightTheme();
    // Left to right: Settings, theme, minimize, close. The theme button shows the theme in use (a sun in Dark, a moon in
    // Light). Settings has no job on the Settings pages themselves, so it is not drawn there. Each shows its name under
    // it while the mouse is over it (DrawTitleTip, after the screen, so the label is on top).
    const char* icons[4] = {"gear", light ? "moon" : "sun", "min", "close"};
    const wchar_t* tips[4] = {L"Settings", light ? L"Theme: Light. Click for Dark" : L"Theme: Dark. Click for Light",
                              L"Minimize", L"Close"};
    RECT* rects[4] = {&A.tbGear, &A.tbTheme, &A.tbMin, &A.tbClose};
    g_titleTip = nullptr;
    for (int i = 0; i < 4; i++) {
        if (i == 0 && A.screen == SETTINGS) {
            *rects[i] = RECT{};  // the title bar there drags the window, like the rest of it
            continue;
        }
        float bx = R - 22 - 34 * (4 - i), by = T + 11;
        bool hov = Hover(bx, by, 34, 30);
        if (hov) FillRound(bx, by, 34, 30, 4, i == 3 ? Alpha(col::bad, light ? 0.85f : 0.8f) : Alpha(col::panelHi, 0.9f));
        Icon(icons[i], bx + 10, by + 8, 14, hov ? (i == 3 ? Color(0xFF, 0xFF, 0xF9, 0xF2) : col::fg) : col::dim, i == 0 ? 1.3f : 1.6f);
        if (hov) g_titleTip = tips[i], g_titleTipX = bx + 17, g_titleTipY = by + 36;
        rects[i]->left = (LONG)(g.ox + bx * g.scale);
        rects[i]->top = (LONG)(g.oy + by * g.scale);
        rects[i]->right = (LONG)(g.ox + (bx + 34) * g.scale);
        rects[i]->bottom = (LONG)(g.oy + (by + 30) * g.scale);
        if (Clicked(bx, by, 34, 30)) {
            if (i == 0) GoPage(A.page);
            else if (i == 1) ToggleTheme();
            else if (i == 2) ShowWindow(A.hwnd, SW_MINIMIZE);
            else PostMessageA(A.hwnd, WM_CLOSE, 0, 0);
        }
    }
    A.tbBottom = g.oy + (T + 52) * g.scale;
}

void DrawToast() {
    if (A.toast.empty() || Now() > A.toastUntil) return;
    float a = (float)std::min(1.0, (A.toastUntil - Now()) / 0.4);
    // 15-unit text grows with the launcher's text size (ui.cpp Big); fs is the drawn size, to centre it in the pill.
    const float fs = 15 * std::max(1.f, g.textBoost);
    float w = TextWidth(A.toast, F_BODY_SEMI, 15) + 40;
    // Never over a button. Home has its links (Button guide, Logs, About) along the bottom: there the toast sits above
    // them, under the tiles. The disc and first-run screens: just above their action bar (its top is their footer's fy),
    // whose CONTINUE, key hints and HOME reach towards the middle. Elsewhere a list scrolls down to the footer: there the
    // toast sits in the footer, between its note on the left and its button on the right.
    const float at = A.screen == HOME ? 590 : A.screen == DISC ? 618 - 48 : A.screen == FIRSTRUN ? 636 - 48 : 662;
    float x = 640 - w / 2, y = at + g.viewB - 720;  // with the footers (a taller window)
    if (SlidesOn()) {  // rises 16 px into place as it fades in; at the end it fades out over 0.3 s, settling 6 px
        const float in = Slide(A.toastSince, 0.16f);
        const float out = g_uiShot ? 1 : (float)std::max(0.0, std::min(1.0, (A.toastUntil - Now()) / 0.3));
        a = in * out;
        y += 16 * (1 - in) + 6 * (1 - out);
    }
    FillRound(x, y, w, 40, 6, Alpha(col::panelHi, 0.96f * a));
    StrokeRound(x, y, w, 40, 6, Alpha(col::gold, 0.5f * a), 1);
    Text(A.toast, F_BODY_SEMI, 15, x + w / 2, y + (40 - fs * 1.2f) * 0.5f, Alpha(col::fg, a), CENTER);
}

// ---------------------------------------------------------------- actions

void StartChecklist(bool rebuild) {
    std::string path = A.st.dump.path;
    if (path.empty()) { Go(DISC); return; }
    A.demoChecklist = false;
    A.checkRefreshed = false;
    tasks::StartChecklist(path, rebuild);
    Go(FIRSTRUN);
}

void Play() {
    std::string err;
    A.playError.clear();
    A.start64Error.clear();
    const bool b64 = tasks::Use64(), missing64 = tasks::Missing64();
    UiCue(uisound::LAUNCH);
    uisound::Close(150);  // the cue finishes and the output is let go before the game opens its own
    if (!tasks::StartGame(err)) {
        A.playError = ui::W(err);
        if (b64) A.start64Error = A.playError;  // Home shows it, with "Use 32-bit"
        else Toast(A.playError);
        return;
    }
    A.gameRunning = true;
    A.ran32For64 = missing64;  // Home says so when the launcher is back
    tasks::LogLine("[launcher] %s game started%s", b64 ? "64-bit" : "32-bit",
                   missing64 ? " (64-bit is chosen, but NiceCrashGame64.exe is missing)" : "");
    // "Enhance my game" still running in the background (it pauses while the game runs): the launcher only minimises,
    // and stays after the game, or the upscale would die with it.
    if (Settings_GetInt("launcher.close_on_play") && !tasks::Snapshot().running) {
        // "Close": the window goes away now; the launcher stays out of sight only to note how the run ended
        // (for the crash row next time), then exits.
        ShowWindow(A.hwnd, SW_HIDE);
    } else if (!A.directPlay) {
        ShowWindow(A.hwnd, SW_MINIMIZE);
    }
}

// What PLAY does right now, and its label.
enum PlayAction { ACT_SELECT_DISC, ACT_CHECKLIST, ACT_BUILD, ACT_PLAY };
PlayAction CurrentAction() {
    const State& s = A.st;
    if (!s.haveDump || !s.dump.found || !s.dump.verified) return ACT_SELECT_DISC;
    if (!s.built) return ACT_BUILD;
    if (!s.imported) return ACT_CHECKLIST;
    return ACT_PLAY;
}

void DoPlayAction() {
    switch (CurrentAction()) {
    case ACT_SELECT_DISC: Go(DISC); break;
    case ACT_BUILD:
        if (GameFileGone()) GetAgain();
        else StartChecklist(false);
        break;
    case ACT_CHECKLIST: StartChecklist(false); break;
    case ACT_PLAY: Play(); break;
    }
}

std::string PickFolder(const wchar_t* title = L"Choose your extracted Wii disc folder") {
    std::string out;
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_IFileOpenDialog, (void**)&dlg)))
        return out;
    DWORD opt = 0;
    dlg->GetOptions(&opt);
    dlg->SetOptions(opt | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    dlg->SetTitle(title);
    if (SUCCEEDED(dlg->Show(A.hwnd))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item))) {
            PWSTR p = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
                int n = WideCharToMultiByte(CP_UTF8, 0, p, -1, nullptr, 0, nullptr, nullptr);
                out.resize(n ? n - 1 : 0);
                WideCharToMultiByte(CP_UTF8, 0, p, -1, &out[0], n, nullptr, nullptr);
                CoTaskMemFree(p);
            }
            item->Release();
        }
    }
    dlg->Release();
    return out;
}

// A disc image (.iso .rvz .wia .wbfs .ciso .gcz .nfs): read once into the disc cache (tasks::InspectDump).
std::string PickImage() {
    std::string out;
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_IFileOpenDialog, (void**)&dlg)))
        return out;
    COMDLG_FILTERSPEC types[] = {{L"Wii disc images", L"*.iso;*.rvz;*.wia;*.wbfs;*.ciso;*.gcz;*.nfs"},
                                 {L"All files", L"*.*"}};
    dlg->SetFileTypes(2, types);
    DWORD opt = 0;
    dlg->GetOptions(&opt);
    dlg->SetOptions(opt | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST);
    dlg->SetTitle(L"Choose your Excite Truck disc image");
    if (SUCCEEDED(dlg->Show(A.hwnd))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item))) {
            PWSTR p = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
                int n = WideCharToMultiByte(CP_UTF8, 0, p, -1, nullptr, 0, nullptr, nullptr);
                out.resize(n ? n - 1 : 0);
                WideCharToMultiByte(CP_UTF8, 0, p, -1, &out[0], n, nullptr, nullptr);
                CoTaskMemFree(p);
            }
            item->Release();
        }
    }
    dlg->Release();
    return out;
}

// Under Wine (Batocera) the player may have only a controller, and Windows' file window takes none; on Batocera it came
// up as a black screen. There the launcher browses itself. NICECRASH_BUILTIN_PICKER=1 or 0 overrides, for tests.
bool OwnPicker() {
    const char* e = getenv("NICECRASH_BUILTIN_PICKER");
    return e && *e ? *e != '0' : portcfg::UnderWine();
}

void Browse(bool folderOnly, const wchar_t* title, const std::string& start,
            std::function<void(const std::string&)> picked) {
    browse::Open(folderOnly, title, ui::W(start));
    A.browseFrom = A.screen;
    A.browsePicked = picked;
    A.screen = BROWSE;
    A.pendingFocus = true;
}

// Where browsing for the disc starts: Batocera's Wii games, else its roms, else the player's own folder.
std::string DiscStartDir() {
    std::string d = tasks::WiiDir();
    if (!d.empty()) return d;
    if (GetFileAttributesA("Z:\\userdata\\roms") != INVALID_FILE_ATTRIBUTES) return "Z:\\userdata\\roms";
    const char* home = getenv("USERPROFILE");
    return home ? home : "";
}

// Explorer windows and web pages take no controller either: under Wine, say where the thing is instead.
void Reveal(const std::string& path) {
    if (OwnPicker()) Toast(ui::W(path));
    else tasks::OpenPath(path);
}

extern bool g_dirty;

// A picked disc image is checked and unpacked (~half a minute to a few minutes) on a worker thread, with a panel
// over the window meanwhile: on the UI thread the launcher showed "Not responding". 0 idle, 1 running, 2 done.
// Moving the game data folder (Settings > Game files) runs the same way: copying a ~1 GB folder to another drive.
struct DiscJob {
    std::atomic<int> state{0};
    std::string path;
    tasks::Candidate result;
    double since = 0;
    bool move = false;  // a data-folder move (path = the new folder) instead of a disc image
    bool moved = false;
    std::string err;
} g_disc;

bool DiscJobRunning() { return g_disc.state.load() == 1; }
// Closing mid-move would leave the game data split between the old folder and the new one (the move's worker thread
// dies with the launcher): it waits.
bool CloseWaitsForDiscJob() {
    if (!DiscJobRunning()) return false;
    Toast(g_disc.move ? L"Your game data is being moved. Close when it is done."
                      : L"Your disc image is being read. Close when it is done.");
    return true;
}

void ApplyPicked(const tasks::Candidate& c, const std::string& path);

// Returns false when the choice was turned away (it says why).
bool AddPickedFolder(const std::string& picked) {
    if (picked.empty()) return false;
    // Setup reads the unpacked disc while it runs, and reading another image empties that folder first.
    if (tasks::Snapshot().running) {
        Toast(L"Setup is still running. Choose or drop your disc again when it's done.");
        tasks::LogLine("[launcher] disc: %s ignored: setup is running", picked.c_str());
        return false;
    }
    if (g_disc.state.load() != 0) {  // was dropped without a word (2026-12-24)
        Toast(L"Still checking the last one, try again in a moment.");
        tasks::LogLine("[launcher] disc: %s ignored: still checking %s", picked.c_str(), g_disc.path.c_str());
        return false;
    }
    // A folder holding a disc image but no extracted disc: the image (Windows' folder window shows no files).
    const std::string inFolder = tasks::ImageInFolder(picked);
    const std::string& path = inFolder.empty() ? picked : inFolder;
    const update::Hold hold;
    if (!hold) {
        Toast(L"The new version is being put in place. One moment.");
        return false;
    }
    if (tasks::IsDiscImage(path)) {
        g_disc.move = false;
        g_disc.path = path;
        g_disc.since = Now();
        g_disc.state = 1;
        HANDLE t = CreateThread(nullptr, 0, [](LPVOID) -> DWORD {
            g_disc.result = tasks::JudgeDump(g_disc.path);
            g_disc.state = 2;
            PostMessageW(A.hwnd, WM_NULL, 0, 0);  // wake the message loop
            return 0;
        }, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
        else {  // no thread: do it here as before
            g_disc.result = tasks::JudgeDump(path);
            g_disc.state = 2;
        }
        return true;
    }
    ApplyPicked(tasks::JudgeDump(path), path);
    return true;
}

// Files dropped on the window (or by --ui-shot's NICECRASH_UISHOT_DROP). Several at once: the first disc image among
// them, else the first folder (an "Excite Truck System Files" folder dropped with the .iso must not win), else the
// first, so the Game files screen can say why it can't be used.
void DropPaths(const std::vector<std::string>& paths) {
    std::string pick, folder;
    for (const std::string& s : paths) {
        if (tasks::IsDiscImage(s)) {
            pick = s;
            break;
        }
        const DWORD at = GetFileAttributesW(ui::W(s).c_str());
        if (folder.empty() && at != INVALID_FILE_ATTRIBUTES && (at & FILE_ATTRIBUTE_DIRECTORY)) folder = s;
    }
    if (pick.empty()) pick = folder;
    if (pick.empty() && !paths.empty()) pick = paths[0];
    if (paths.size() > 1) tasks::LogLine("[launcher] disc: %u files dropped, checking %s", (unsigned)paths.size(), pick.c_str());
    // Only once it is taken: a drop turned away (setup running) leaves the screen as it is.
    if (AddPickedFolder(pick) && A.screen != DISC) Go(DISC);
}

// The UI thread, once a picked disc image is done.
void FinishDiscJob() {
    if (g_disc.state.load() != 2) return;
    g_dirty = true;
    if (g_disc.move) {
        g_disc.state = 0;
        A.st = tasks::Refresh();
        Toast(g_disc.moved ? L"Moved. Nice Crash keeps its game data there now." : ui::W(g_disc.err));
        return;
    }
    tasks::Candidate c = g_disc.result;
    g_disc.state = 0;
    ApplyPicked(c, g_disc.path);
}

// Settings > Game files > Change: the move on a worker thread, behind the same panel.
void StartDataMove(const std::string& to) {
    if (to.empty() || g_disc.state.load() != 0) return;
    const update::Hold hold;
    if (!hold) {
        Toast(L"The new version is being put in place. One moment.");
        return;
    }
    g_disc.move = true;
    g_disc.path = to;
    g_disc.err.clear();
    g_disc.since = Now();
    g_disc.state = 1;
    auto work = [](LPVOID) -> DWORD {
        std::string err;
        g_disc.moved = tasks::ChangeDataDir(g_disc.path, err);
        g_disc.err = err;
        g_disc.state = 2;
        PostMessageW(A.hwnd, WM_NULL, 0, 0);
        return 0;
    };
    HANDLE t = CreateThread(nullptr, 0, work, nullptr, 0, nullptr);
    if (t) CloseHandle(t);
    else work(nullptr);
}

void DrawDiscJob() {
    if (!DiscJobRunning()) return;
    FillRound(0, 0, 1280, 720, 0, Alpha(col::skyMid, 0.85f));
    float w = 560, h = 150, x = 640 - w / 2, y = 360 - h / 2;
    FillRound(x, y, w, h, 8, Alpha(col::panelHi, 0.98f));
    StrokeRound(x, y, w, h, 8, Alpha(col::gold, 0.6f), 1);
    Text(g_disc.move ? L"Moving your game data…" : L"Reading your disc image…", F_BODY_SEMI, 20, 640, y + 34, col::fg, CENTER);
    int secs = (int)(Now() - g_disc.since);
    wchar_t b[160];
    if (g_disc.move) swprintf(b, 160, L"To another drive this copies about 1 GB: usually a minute or two.  %d s", secs);
    else swprintf(b, 160, L"The first time, the game's files are unpacked: usually under a minute.  %d s", secs);
    Text(b, F_BODY_SEMI, 14, 640, y + 78, col::dim, CENTER);
    float dot = fmodf((float)Now() * 1.5f, 1.f);
    for (int i = 0; i < 5; i++) {
        float on = fabsf(dot * 5 - i) < 1 ? 1.f : 0.35f;
        FillRound(640 - 50 + i * 22, y + 112, 12, 12, 6, Alpha(col::gold, on));
    }
}

void ApplyPicked(const tasks::Candidate& c, const std::string& path) {
    for (size_t i = 0; i < A.extra.size(); i++)
        if (!_stricmp(A.extra[i].info.path.c_str(), c.info.path.c_str())) A.extra.erase(A.extra.begin() + i);
    A.extra.insert(A.extra.begin(), c);
    A.candSel = c.kind == 0 ? 0 : -1;  // listed first so its reason shows, but not selected (DiscScreen)
    if (c.kind != 0) A.discMoved = false;
    if (c.kind != 0)
        Toast(c.kind == 1 ? L"That disc isn't supported. See why under its name."
                          : tasks::IsDiscImage(path) ? L"That disc image couldn't be used. See why under its name."
                                                     : L"That folder isn't a complete disc dump.");
}

// ---------------------------------------------------------------- Home

// Stage header for Disc / First run: 01 DISC, 02 SETUP, 03 RACE.
void ArcadeStages(int stage, float x, float y) {
    const wchar_t* names[3] = {L"01 DISC", L"02 SETUP", L"03 RACE"};
    float cx = x;
    for (int i = 0; i < 3; i++) {
        bool done = i < stage, cur = i == stage;
        float w = TextWidth(names[i], F_DISPLAY_CAPS, 12, 0.18f) + 26;
        PushSkew(cx + w / 2, y + 12, -16);
        FillRound(cx, y, w, 24, 3, cur ? col::boost : done ? Alpha(col::ok, 0.18f) : Alpha(col::panelHi, 0.85f));
        StrokeRound(cx, y, w, 24, 3, cur ? col::gold : done ? Alpha(col::ok, 0.6f) : col::faint, 1.2f);
        Pop();
        Text(names[i], F_DISPLAY_CAPS, 12, cx + w / 2, y + 5, cur ? col::playFg : done ? col::ok : col::dim, CENTER, 0.18f);
        cx += w + 12;
    }
}

// Home's 2x2 grid: one tile (icon, title, a line of status). Returns true when chosen.
bool ArcadeTile(float x, float y, float w, float h, const char* icon, const std::wstring& title,
                const std::wstring& sub, const Color& accent) {
    int f = TakeFocus(x, y, w, h);
    bool hov = Hover(x, y, w, h);
    bool foc = Focused(f) && g.focusVisible;
    PushSkew(x + w / 2, y + h / 2, -6);
    FillRound(x, y, w, h, 6, hov ? col::panelHi : Alpha(col::panel, 0.92f));
    StrokeRound(x, y, w, h, 6, hov ? col::gold : Alpha(col::fg, 0.14f), hov ? 2.f : 1.f);
    FillRect(x, y + 10, 5, h - 20, accent);
    if (foc && !SlidesOn()) StrokeRound(x - 4, y - 4, w + 8, h + 8, 9, col::tilt, 2.5f);  // else HomeScreen slides it
    Pop();
    Icon(icon, x + 22, y + 18, 22, accent, strcmp(icon, "gear") ? 2.f : 1.5f);  // the cog's teeth close up under a thick line
    Text(Up(title), F_DISPLAY, 20, x + 54, y + 14, col::fg, LEFT, 0.08f);
    Text(sub, F_BODY_SEMI, FitSize(sub, F_BODY_SEMI, 13, w - 38), x + 22, y + 48, col::dim);  // smaller rather than cut
    bool act = !g.consumed && (Clicked(x, y, w, h) || (Focused(f) && g.in.accept));
    if (act) g.consumed = true;
    return act;
}

// Home's alert banner: a tinted card with a title, a wrapped line under it and links down its right edge (drawn by
// links, at the right edge x and the first link's y, one link every step). As tall as its text, so larger launcher
// text never runs out of it. Returns the height it took, with the gap under it.
float HomeBanner(float x, float y, float w, const Color& c, const std::wstring& title, const std::wstring& body, float linksW,
                 int nLinks, const std::function<void(float, float, float)>& links) {
    const float step = g.textBoost > 1 ? 28.f : 23.f, tw = w - 32 - linksW;
    const float th = TextWrap(title, F_BODY_SEMI, 14.5f, 0, 0, tw, col::fg, 1.3f, false);
    const float bh = body.empty() ? 0 : TextWrap(body, F_BODY, 13, 0, 0, tw, col::dim, 1.35f, false);
    const float h = std::max(12 + th + (bh > 0 ? 4 + bh : 0) + 12, 10 + nLinks * step + 6);
    FillRound(x, y, w, h, 6, Alpha(c, 0.15f));
    StrokeRound(x, y, w, h, 6, c, 1.4f);
    TextWrap(title, F_BODY_SEMI, 14.5f, x + 16, y + 12, tw, col::fg, 1.3f);
    if (bh > 0) TextWrap(body, F_BODY, 13, x + 16, y + 12 + th + 4, tw, col::dim, 1.35f);
    if (links) links(x + w - 16, y + 10, step);
    return h + 12;
}

// The graphics the Auto preset is picked for, by the game's own rule (lib/gpuclass.h): the OpenGL renderer the game
// drew with at its last start (graphics.detected_gpu, which the game writes), else, before its first start, this PC's
// primary display adapter. The game always settles Auto itself, with its own renderer: this is only what we say.
// NICECRASH_FAKE_GPU, as for the game: as if the graphics had this name (testing, pictures).
std::string AutoGpu() {
    if (const char* f = getenv("NICECRASH_FAKE_GPU")) return f;
    std::string seen = Settings_Get("graphics.detected_gpu");
    if (!seen.empty()) return seen;
    static std::string primary = [] {
        DISPLAY_DEVICEW dd{};
        dd.cb = sizeof dd;
        for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &dd, 0); i++, dd.cb = sizeof dd) {
            if (!(dd.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE)) continue;
            int n = WideCharToMultiByte(CP_UTF8, 0, dd.DeviceString, -1, nullptr, 0, nullptr, nullptr);
            std::string out(n > 1 ? n - 1 : 0, '\0');
            if (n > 1) WideCharToMultiByte(CP_UTF8, 0, dd.DeviceString, -1, &out[0], n, nullptr, nullptr);
            return out;
        }
        return std::string();
    }();
    return primary;
}
const wchar_t* PresetName(int p) {
    static const wchar_t* const k[] = {L"Auto", L"Low", L"Balanced", L"Medium", L"High", L"Custom"};
    return p >= 0 && p <= preset::CUSTOM ? k[p] : L"Custom";
}
// "Picked for this PC: Balanced (Intel UHD Graphics 620)", what Auto comes to here.
std::wstring AutoPickLine(const wchar_t* lead = L"Picked for this PC: ") {
    const std::string gpuName = AutoGpu();
    const std::wstring shortName = ui::W(gpu::ShortName(gpuName.c_str()));
    return std::wstring(lead) + PresetName(preset::AutoIs(gpuName.c_str())) +
           (shortName.empty() ? L"" : L" (" + shortName + L")");
}

void HomeScreen() {
    const State& s = A.st;
    PlayAction act = CurrentAction();
    if (!A.runsLoaded) {  // the run history only changes when a run ends: read it once, not every frame
        A.lastFailed = tasks::LastRunFailed(&A.lastRun);
        A.runsLoaded = true;
    }
    bool crashed = A.lastFailed;
    const tasks::Run lastRun = A.lastRun;
    // The 64-bit game didn't start, or stopped at start-up for want of its fixed addresses: say so plainly, with the
    // way back to the 32-bit game (it doesn't need those addresses in the same way and is the tested one).
    const bool noRoom64 = crashed && tasks::NoRoomFor64(lastRun) && tasks::Use64();  // back on 32-bit: the usual row
    const bool fail64 = !A.start64Error.empty() || noRoom64;
    if (fail64) crashed = false;  // this banner takes the "Last run" one's place
    const bool longPath = tasks::ExeDir().size() > 190;  // the deepest files then pass Windows' 260 characters
    const bool gameGone = GameFileGone();  // the ready-made game's exe is gone (an antivirus may have taken it)
    const bool badDisc = s.haveDump && act == ACT_SELECT_DISC;
    const bool missing64 = tasks::Missing64();  // chosen, but its exe is gone: PLAY starts the 32-bit game
    tasks::Checklist ec = tasks::Snapshot();
    const bool enhancing = ec.kind == 1 && ec.running && ec.steps.size() > 2;
    update::Start();
    const update::Result up = update::Get();
    const update::Progress ip = update::InstallProgress();
    const bool avail = up.state == update::AVAILABLE;
    const bool updating = ip.Busy() || ip.phase == update::HANDED_OVER;
    const bool stopped = ip.phase == update::STOPPED && !ip.text.empty() && avail;

    // Right showcase: emblem, wordmark, tagline.
    float spin = fmodf(g_animClock * 11.f, 360.f);
    const float heroCx = 1280 - 60 - 225, emblemTop = 64, emblemSize = 376, wmW = 372;  // MovingAreas() repaints this
    Emblem(heroCx - emblemSize / 2, emblemTop, emblemSize, spin);
    float wmY = emblemTop + emblemSize - 24;
    Wordmark(heroCx - wmW / 2, wmY, wmW);
    {
        float ty = wmY + 120 * wmW / 440 + 14;
        Text(L"YOUR DISC  \u00B7  OUR ENGINE  \u00B7  V" NICECRASH_VERSION, F_DISPLAY_CAPS, 12, heroCx, ty, col::dim, CENTER, 0.24f);
    }

    // Left column: status badge and headline.
    float x = 76, y = 80;
    // A save stop (the game closed to keep the save safe, its log says why) isn't a crash: its badge says so.
    const bool saveStop = crashed && lastRun.saveStop != tasks::SaveStop::none;
    std::wstring badge = longPath ? L"MOVE THIS FOLDER"
                       : gameGone ? L"FILE MISSING"
                       : saveStop ? L"SAVE KEPT SAFE"
                       : fail64 || crashed ? L"LAST RUN STOPPED"
                       : act == ACT_PLAY ? L"ALL SYSTEMS GO"
                       : !s.haveDump ? L"PIT STOP \u00B7 FIRST RUN"
                       : act == ACT_SELECT_DISC ? L"CHECK YOUR DISC"
                                                : L"ALMOST READY";
    Color badgeCol = longPath ? col::warn : gameGone || fail64 || crashed ? col::bad : act == ACT_PLAY ? col::ok : col::boost;
    Color badgeTxt = longPath ? col::warn : gameGone || fail64 || crashed ? col::bad : act == ACT_PLAY ? col::ok : col::goldTxt;
    float bw = TextWidth(badge, F_DISPLAY_CAPS, 11.5f, 0.18f) + 24;
    PushSkew(x + 90, y + 12, -16);
    FillRound(x, y, bw, 24, 3, Alpha(badgeCol, act == ACT_PLAY ? 0.18f : 0.22f));
    StrokeRound(x, y, bw, 24, 3, badgeCol, 1.2f);
    Pop();
    Text(badge, F_DISPLAY_CAPS, 11.5f, x + 12, y + 5, badgeTxt, LEFT, 0.18f);

    std::wstring h1 = L"GET READY TO ";
    std::wstring h2 = L"RACE";
    float hs = FitSize(h1 + h2, F_DISPLAY, 62, 650);
    float w1 = Text(h1, F_DISPLAY, hs, x, y + 32, col::fg);
    Text(h2, F_DISPLAY, hs, x + w1, y + 32, col::boost);
    float py = y + 106;

    // One banner, the most pressing, only while something needs saying.
    const float bannerW = 648;
    auto safeSettings = [] {
        Settings_Set("graphics.msaa", "0");
        Settings_Set("graphics.internal_scale", "1");
        Settings_Set("graphics.enhanced_assets", "0");
        Settings_Set("graphics.draw_thread", "0");
        Toast(L"Safe settings on: anti-aliasing off, render resolution 1x, enhanced files and drawing thread off. Change them in Graphics.");
    };
    if (longPath) {
        py += HomeBanner(x, py, bannerW, col::warn, L"Move this folder somewhere shorter.",
                         L"Nice Crash is in a folder with a very long path, and Windows can't open all of its files there. Close "
                         L"it and move the whole folder somewhere short, such as C:\\Games\\NiceCrash.",
                         0, 0, nullptr);
    } else if (gameGone) {
        py += HomeBanner(x, py, bannerW, col::bad, L"NiceCrashGame.exe is missing.",
                         update::Managed() ? L"It isn't in the build folder. Repair Nice Crash in your game launcher."
                                           : L"It isn't in the build folder. An antivirus program may have taken it: put it back "
                                             L"there, or get Nice Crash again. Your saves and settings stay.",
                         TextWidth(L"Windows Security", F_BODY_SEMI, 15) + 24, 2,
                         [](float rx, float ly, float) { MissingGameLinks(rx, ly, RIGHT); });
    } else if (fail64 && A.start64Error == ui::W(tasks::SAVE_BUSY_START64)) {
        // Another program holds the save: the 32-bit game would meet the same program, so no "Use 32-bit".
        py += HomeBanner(x, py, bannerW, col::bad, L"The 64-bit game didn't start.", A.start64Error, 0, 0, nullptr);
    } else if (fail64) {
        py += HomeBanner(x, py, bannerW, col::bad,
                         noRoom64 ? L"The 64-bit game couldn't start on this PC." : L"The 64-bit game didn't start.",
                         noRoom64 ? L"Windows didn't give it the memory it needs. The 32-bit game should work here." : A.start64Error,
                         TextWidth(L"Use 32-bit", F_BODY_SEMI, 13.5f) + 24, noRoom64 && lastRun.logged ? 2 : 1,
                         [&](float rx, float ly, float step) {
            if (Link(L"Use 32-bit", rx, ly, 13.5f, col::goldTxt, true, nullptr, RIGHT)) {
                Settings_Set("launcher.game_bits", "32");
                A.start64Error.clear();
                A.lastFailed = false;
                A.runsLoaded = true;
                Toast(L"PLAY starts the 32-bit game again. You can change it in Builds.");
            }
            if (noRoom64 && lastRun.logged && Link(L"View log", rx, ly + step, 13.5f, col::tilt, true, nullptr, RIGHT))
                Reveal(tasks::LogPath());
        });
    } else if (crashed) {
        // Safe settings after a crash: the heaviest graphics options off (anti-aliasing, high render resolution,
        // enhanced files, and the experimental drawing thread). Offered only while one of them is on.
        // A save stop (saveStop, above) is neither the graphics nor the 64-bit game: it gets its reason and the log,
        // without those two offers.
        const bool risky = !saveStop &&
                           (Settings_GetInt("graphics.msaa") > 1 || std::string(Settings_Get("graphics.internal_scale")) != "1" ||
                            Settings_GetInt("graphics.enhanced_assets") != 0 || Settings_GetInt("graphics.draw_thread") != 0);
        const bool was64 = !saveStop && lastRun.bits == 64 && tasks::Use64();
        const std::wstring reason = lastRun.saveStop == tasks::SaveStop::busy           ? ui::W(tasks::SAVE_BUSY_EXIT1)
                                    : lastRun.saveStop == tasks::SaveStop::bannerRepair ? ui::W(tasks::BANNER_REPAIR_EXIT1)
                                                                                        : tasks::DescribeExit(lastRun.code);
        std::wstring d = lastRun.logged ? reason + L" \u00B7 " + ui::W(lastRun.when)
                                        : L"Turn on error logs to keep details next time.";
        const int n = (lastRun.logged ? 2 : 1) + (risky ? 1 : 0) + (was64 ? 1 : 0);
        const std::wstring title = saveStop ? ui::W(tasks::SAVE_STOP_TITLE) : L"Last run stopped unexpectedly.";
        py += HomeBanner(x, py, bannerW, col::bad, title, d,
                         TextWidth(L"Use safe settings", F_BODY_SEMI, 13.5f) + 24, n, [&](float rx, float ly, float step) {
            if (lastRun.logged) {
                if (Link(L"View log", rx, ly, 13.5f, col::tilt, true, nullptr, RIGHT)) Reveal(tasks::LogPath());
                ly += step;
                if (Link(L"Copy report", rx, ly, 13.5f, col::tilt, true, nullptr, RIGHT) &&
                    tasks::CopyToClipboard(A.hwnd, tasks::BugReport()))
                    Toast(L"Report copied. Paste it wherever you send it.");
                ly += step;
            } else {
                if (Link(L"Turn on", rx, ly, 13.5f, col::tilt, true, nullptr, RIGHT)) {
                    Settings_Set("launcher.error_log", "1");
                    Toast(L"Error logs are on. The next run keeps its details.");
                }
                ly += step;
            }
            if (risky) {
                if (Link(L"Use safe settings", rx, ly, 13.5f, col::gold, true, nullptr, RIGHT)) safeSettings();
                ly += step;
            }
            if (was64 && Link(L"Use 32-bit", rx, ly, 13.5f, col::gold, true, nullptr, RIGHT)) {
                Settings_Set("launcher.game_bits", "32");
                Toast(L"PLAY starts the 32-bit game again. You can change it in Builds.");
            }
        });
    } else if (badDisc) {
        py += HomeBanner(x, py, bannerW, col::bad, s.dump.found ? L"This disc can't be used." : L"Your disc dump isn't there.",
                         s.dump.found ? L"It doesn't match a retail Excite Truck disc (USA, Europe or Japan), so Nice Crash can't "
                                        L"run it. Dump or extract it again."
                                      : L"Nice Crash can't find it where it was. Choose your disc image or dump folder again.",
                         0, 0, nullptr);
    } else if (missing64) {
        py += HomeBanner(x, py, bannerW, col::warn,
                         A.ran32For64 ? L"The 64-bit game is missing, so the 32-bit game started."
                                      : L"The 64-bit game is missing, so PLAY starts the 32-bit game.",
                         L"Reinstall or update to get it back.", TextWidth(L"Use 32-bit", F_BODY_SEMI, 13.5f) + 24, 1,
                         [&](float rx, float ly, float) {
            if (Link(L"Use 32-bit", rx, ly, 13.5f, col::goldTxt, true, nullptr, RIGHT)) {
                Settings_Set("launcher.game_bits", "32");
                A.ran32For64 = false;
                Toast(L"PLAY starts the 32-bit game. You can change it in Builds.");
            }
        });
    } else if (enhancing) {
        const tasks::Step& sc = ec.steps[2];
        std::wstring d = sc.state == tasks::ACTIVE && !sc.detail.empty() ? sc.detail : L"Getting ready\u2026";
        const std::wstring t = ec.title.find(L"menus") != std::wstring::npos ? L"Menus and HUD: enhancing in the background"
                                                                              : L"Intro video: enhancing in the background";
        const float by = py;
        py += HomeBanner(x, py, bannerW, col::gold, t, Ellipsize(d, F_BODY, 13, bannerW - 140),
                         TextWidth(L"Details", F_BODY_SEMI, 14) + 24, 1, [](float rx, float ly, float) {
            if (Link(L"Details", rx, ly, 14, col::goldTxt, true, nullptr, RIGHT)) Go(FIRSTRUN);
        });
        if (ec.paused)
            Badge(L"Paused while you play", x + 16 + TextWidth(t, F_BODY_SEMI, 14.5f) + 10, by + 12, col::warn, false);
    } else if (updating) {
        py += HomeBanner(x, py, bannerW, col::gold, L"Updating to " + ip.tag, ip.text, 190, 2,
                         [&](float rx, float ly, float step) {
            if (ip.Busy() && !ip.Final() &&
                Link(L"Cancel", rx, ly, 14, ip.CancelReady() ? col::tilt : col::dim, true, nullptr, RIGHT) && ip.CancelReady())
                update::CancelInstall();
            if (ip.part >= 0) Meter(rx - 170, ly + step + 6, 170, 6, ip.part);
        });
    } else if (avail) {
        const bool can = update::CanInstall(up);
        py += HomeBanner(x, py, bannerW, stopped ? col::warn : col::gold,
                         stopped ? L"Not updated to Nice Crash " + up.tag : L"Update ready: Nice Crash " + up.tag,
                         stopped ? ip.text : L"A newer version is out. You have " + update::OurVersion() + L".",
                         TextWidth(L"Update now", F_BODY_SEMI, 14) + 24, can && !stopped ? 2 : 1,
                         [&](float rx, float ly, float step) {
            if (!can) {
                if (Link(L"Get it", rx, ly, 14, col::goldTxt, true, nullptr, RIGHT)) OpenReleasePage(up);
            } else if (stopped) {
                if (Link(L"Try again", rx, ly, 14, col::goldTxt, true, nullptr, RIGHT)) update::Install(up);
            } else {
                if (Link(L"Update now", rx, ly, 14, col::goldTxt, true, nullptr, RIGHT)) update::Install(up);
                if (Link(L"What's new", rx, ly + step, 14, col::tilt, true, nullptr, RIGHT)) OpenReleasePage(up);
            }
        });
    }

    // Say so once per launcher start.
    static bool toldNew;
    if (avail && !toldNew) {
        toldNew = true;
        Toast(L"Nice Crash " + up.tag + (update::CanInstall(up) ? L" is out. \"Update now\" downloads and installs it."
                                                                 : OwnPicker() ? L" is out. \"Get it\" shows its address."
                                                                               : L" is out. \"Get it\" opens its page on GitHub."));
    }
    // Finished in the background: say so once.
    static bool wasRunning;
    if (ec.kind == 1 && wasRunning && !ec.running && ec.finished)
        Toast(L"Your enhanced intro video is ready. It plays from the next game start.");
    wasRunning = ec.kind == 1 && ec.running;

    // The big button.
    const wchar_t* label = act == ACT_PLAY ? L"PLAY" : act == ACT_SELECT_DISC ? L"SELECT YOUR DISC"
                         : act == ACT_BUILD ? (gameGone ? L"GET IT AGAIN" : L"BUILD NICE CRASH") : L"GET READY";
    bool running = tasks::GameRunning();
    int playIdx = g.focusCount;
    if (PlayButton(running ? L"RUNNING" : label, x + 8, py + 6, 380, 66, act == ACT_PLAY, false) && !running) DoPlayAction();
    const bool toCard = A.homeCardFocus;
    if (!toCard) DefaultFocus(playIdx);
    {
        float kw;
        PadKey(L"ENTER", L"START", x + 416, py + 28, &kw);
        Text(act == ACT_PLAY ? L"to play" : L"to continue", F_BODY_SEMI, 13, x + 416 + kw + 8, py + 30, col::dim);
    }

    // 2x2 grid: where to go, each with its state.
    float ty = py + 96, tw = 312, th = 84, gap = 22;
    const std::string rid = s.dump.gameId.empty() ? std::string("REXE01") : s.dump.gameId;
    std::wstring discSub = !s.haveDump        ? L"No disc chosen yet"
                         : !s.dump.found      ? L"Not found  \u00B7  Choose it again"
                         : !s.dump.verified   ? L"Not a retail disc  \u00B7  Choose another"
                         : !s.imported        ? ui::W(RegionName(rid)) + L"  \u00B7  Not checked yet"
                                              : L"Verified  \u00B7  " + ui::W(RegionName(rid)) + L" (" + ui::W(rid) + L")";
    auto asp = ui::W(Settings_Get("display.aspect"));
    int pIdx = preset::Current();
    std::wstring pName = PresetName(pIdx);
    if (pIdx == preset::AUTO) pName += std::wstring(L" (") + PresetName(preset::AutoIs(AutoGpu().c_str())) + L")";
    std::wstring dispSub = asp + L"  \u00B7  " + pName + L"  \u00B7  Volume " + std::to_wstring(Settings_GetInt("audio.master")) + L"%";
    std::wstring upWord = up.state == update::AVAILABLE    ? L"Update out"
                        : up.state == update::UP_TO_DATE   ? L"Up to date"
                        : up.state == update::CHECKING     ? L"Checking\u2026"
                        : up.state == update::FAILED       ? L"Couldn't check"
                        : update::Managed()                ? L"Updates by your game launcher"
                                                           : L"Update check off";
    std::wstring buildSub = gameGone   ? L"Game file missing  \u00B7  See above"
                          : s.built    ? std::wstring(L"Nice Crash " NICECRASH_VERSION L"  \u00B7  ") + upWord
                          : s.prebuilt ? L"Missing  \u00B7  Check again"
                                       : L"Not built yet  \u00B7  About two minutes";

    int tile0 = g.focusCount;
    if (ArcadeTile(x, ty, tw, th, "gear", L"Settings", dispSub, col::goldTxt)) GoPage(P_DISPLAY);
    if (ArcadeTile(x + tw + gap, ty, tw, th, "pad", L"Change buttons", L"Keyboard, pad and wheel", col::tilt)) GoButtons();
    if (ArcadeTile(x, ty + th + 16, tw, th, "disc", L"Game files", discSub, s.dump.verified ? col::ok : col::warn)) {
        if (!s.haveDump || !s.dump.found || !s.dump.verified) Go(DISC);
        else GoPage(P_FILES);
    }
    if (ArcadeTile(x + tw + gap, ty + th + 16, tw, th, "builds", L"Builds", buildSub, s.built ? col::ok : col::boost))
        GoPage(P_BUILDS);

    // "Did you know?" under the tiles, as on About, while no banner needs the room (a banner pushes the tiles down),
    // and only if it fits above the links.
    const float ns = ui::Compact() ? 19.f : 15.f;  // a small screen: larger, as small text is there
    float by = (ui::Compact() ? 642 : 648) + g.viewB - 720, lx = x, lw;  // a taller window: at its bottom edge
    int cardIdx = -1;
    if (A.homeFactIdx < 0) A.homeFactIdx = g_uiShot ? 0 : (int)(GetTickCount64() / 1000 % 3);
    const float cardY = ty + 2 * th + 16 + 22, cardW = 2 * tw + gap, cardSize = ui::Compact() ? 16.f : 14.f;
    if (py == y + 106 && cardY + FactCard(A.homeFactIdx, x, cardY, cardW, cardSize, false, nullptr) <= by - 16)
        FactCard(A.homeFactIdx, x, cardY, cardW, cardSize, true, &cardIdx);
    if (toCard) {
        DefaultFocus(cardIdx >= 0 ? cardIdx : playIdx);
        if (!A.resetFocus && !A.pendingFocus) A.homeCardFocus = false;
    }
    // The focus ring slides from tile to tile (it appears in place when the focus comes from elsewhere).
    if (SlidesOn()) {
        static float rx = 0, ry = 0, fx = 0, fy = 0;
        static double start = 0;
        static int tile = -1;
        static unsigned frame = 0;
        const int t = g.focus - tile0;
        if (t >= 0 && t < 4 && g.focusVisible) {
            const float tx = x + (t & 1) * (tw + gap), tyy = ty + (t >> 1) * (th + 16);
            if (tile < 0 || frame + 1 != g_frameNo) fx = rx = tx, fy = ry = tyy;
            else if (tile != t) fx = rx, fy = ry, start = Now();
            const float k = Slide(start, 0.10f);
            rx = fx + (tx - fx) * k, ry = fy + (tyy - fy) * k;
            tile = t;
            PushSkew(rx + tw / 2, ry + th / 2, -6);
            StrokeRound(rx - 4, ry - 4, tw + 8, th + 8, 9, col::tilt, 2.5f);
            Pop();
        } else {
            tile = -1;
        }
        frame = g_frameNo;
    }

    // Bottom links.
    int nav0 = g.focusCount;
    if (NavLink(L"Button guide", "pad", lx, by, &lw, ns)) OpenGuide();
    lx += lw + 28;
    if (NavLink(L"Logs", "logs", lx, by, &lw, ns)) GoPage(P_LOGS);
    lx += lw + 28;
    if (NavLink(L"About", "about", lx, by, &lw, ns)) GoPage(P_ABOUT);
    lx += lw + 28;
    const bool lightNow = IsLightTheme();
    if (NavLink(lightNow ? L"Dark" : L"Light", lightNow ? "moon" : "sun", lx, by, &lw, ns)) ToggleTheme();
    if (Hover(lx, by - 4, lw, 28)) {  // the same label as the title bar's theme button, to the link's right
        const bool autoNow = !strcmp(Settings_Get("launcher.theme"), "auto");
        g_titleTip = autoNow    ? (lightNow ? L"Auto: follows Windows. Click for Dark" : L"Auto: follows Windows. Click for Light")
                     : lightNow ? L"Theme: Light. Click for Dark"
                                : L"Theme: Dark. Click for Light";
        g_titleTipX = lx + lw + 14 + (TextWidth(g_titleTip, F_BODY_SEMI, 13) + 20) / 2, g_titleTipY = by - 3;
    }

    // Up / Down in the grid go along its columns: PLAY, a top tile, the tile below it, the "Did you know?" card when
    // it shows, then the links. (ui.cpp has already stepped the focus by one in reading order: from where it was, it
    // goes on here.) Up from the card or the links goes back to the tile they were reached from. Elsewhere Up / Down
    // go in order.
    static int lastBottom = 2;  // the bottom tile Down left from (2 Game files, 3 Builds)
    if ((g.in.up || g.in.dn) && g.in.up != g.in.dn && !g.consumed && g.prevFocusCount == g.focusCount && g.focusCount > 0) {
        const int n = g.focusCount, was = (g.focus + (g.in.dn ? n - 1 : 1)) % n, t = was - tile0;
        if (t >= 0 && t < 4) {
            if (g.in.dn && t >= 2) lastBottom = t;
            g.focus = g.in.dn ? (t < 2 ? tile0 + t + 2 : cardIdx >= 0 ? cardIdx : nav0) : (t >= 2 ? tile0 + t - 2 : playIdx);
        } else if (cardIdx >= 0 && was == cardIdx) {
            g.focus = g.in.dn ? nav0 : tile0 + lastBottom;
        } else if (was >= nav0 && was < nav0 + 4) {
            // Down from the links wraps to the top, as from the last one
            g.focus = g.in.up ? (cardIdx >= 0 ? cardIdx : tile0 + lastBottom) : 0;
        }
    }
    // Left / Right: across the grid's columns and along the bottom links.
    if ((g.in.left || g.in.right) && !g.consumed) {
        if (g.focus >= tile0 && g.focus < tile0 + 4) {
            g.focus = tile0 + ((g.focus - tile0) ^ 1);
            g.consumed = true;
        } else if (g.focus >= nav0 && g.focus < nav0 + 4) {
            g.focus = nav0 + (g.focus - nav0 + (g.in.right ? 1 : 3)) % 4;
            g.consumed = true;
        }
    }
    if (g.in.start && !g.consumed && !running) { g.consumed = true; DoPlayAction(); }
    if (g.in.settings && !g.consumed) { g.consumed = true; GoPage(P_DISPLAY); }
}

// ---------------------------------------------------------------- disc picker

void DiscScreen() {
    if (!A.scanStarted) {
        tasks::StartDiscScan();
        A.scanStarted = true;
    }
    std::vector<tasks::Candidate> cands = A.extra;
    for (auto& c : tasks::DiscScanResults()) {
        bool dup = false;
        for (auto& e : cands) dup |= !_stricmp(e.info.path.c_str(), c.info.path.c_str());
        if (!dup) cands.push_back(c);
    }
    A.cands = cands;
    // Never preselect one that can't be used (2026-12-24: a dropped image that couldn't be read came up selected, with
    // CONTINUE lit, and read as "your disc is wrong"): the first ready one, or an image still to check, else none.
    // The player can still move onto any of them to read why.
    auto usable = [&](int i) { return i >= 0 && i < (int)cands.size() && (cands[i].kind == 0 || cands[i].kind == 3); };
    int firstUsable = -1;
    for (int i = 0; i < (int)cands.size() && i < 3 && firstUsable < 0; i++)
        if (usable(i)) firstUsable = i;
    const int shownCards = (int)std::min<size_t>(cands.size(), 3);
    if (A.candSel < 0 || A.candSel >= (int)cands.size() || (!A.discMoved && !usable(A.candSel))) {
        A.candSel = firstUsable;
        if (!A.discMoved && g.focus >= 0 && g.focus < shownCards && !usable(g.focus))  // the cards take focus first
            g.focus = firstUsable >= 0 ? firstUsable : shownCards;
    }

    // Left and Right step through the buttons too: two sit side by side here, and a D-pad player tries them.
    if ((g.in.left || g.in.right) && g.prevFocusCount > 0)
        g.focus = (g.focus + (g.in.right ? 1 : g.prevFocusCount - 1)) % g.prevFocusCount;
    // The search finishes after the screen opens: put the highlight on what it found, unless the player has moved it.
    if (g.in.up || g.in.dn || g.in.left || g.in.right) A.discMoved = true;
    if (tasks::DiscScanRunning()) {
        A.scanPending = true;
    } else if (A.scanPending) {
        A.scanPending = false;
        if (!A.discMoved && !cands.empty()) {
            A.candSel = firstUsable;
            g.focus = firstUsable >= 0 ? firstUsable : shownCards;  // else the first button
        }
    }

    float x = 96, y = 78, colW = 1088 - 330 - 48;
    ArcadeStages(0, x, y - 6);
    float hs = 50;
    float w1 = Text(L"Let's find your ", F_DISPLAY, hs, x, y + 30, col::fg);
    Text(L"disc.", F_DISPLAY, hs, x + w1, y + 30, col::boost);
    float sy = y + 30 + 52 + 8;
    sy += TextWrap(!cands.empty() ? L"Nice Crash plays from your own Wii disc dump. We looked in the usual places and found these."
                   : OwnPicker()  ? L"Nice Crash plays from your own Wii disc dump. Choose its disc image or folder below."
                                  : L"Nice Crash plays from your own Wii disc dump. Drop its disc image or folder below, or choose it.",
                   F_BODY, 17, x, sy, colW, col::dim, 1.45f) + 18;
    Text(L"FOUND ON THIS PC", F_DISPLAY_CAPS, 13, x, sy, col::dim, LEFT, 0.22f);
    std::wstring sum = tasks::DiscScanSummary();
    Text(sum, F_MONO, 12, x + colW, sy + 1, col::dim, RIGHT);
    if (tasks::DiscScanRunning()) Arc(x + colW - TextWidth(sum, F_MONO, 12) - 16, sy + 8, 6, (float)Now() * 400, 270, col::gold, 2);
    float cy = sy + 28;
    int shown = 0;
    int firstIdx = -1;
    for (size_t i = 0; i < cands.size() && shown < 3; i++, shown++) {
        const tasks::Candidate& c = cands[i];
        bool sel = (int)i == A.candSel;
        float ch = c.why.empty() ? 62 : 82;
        int fi = TakeFocus(x, cy, colW, ch);
        if (firstIdx < 0) firstIdx = fi;
        if (Focused(fi) && g.focusVisible) A.candSel = (int)i, sel = true;
        if (Clicked(x, cy, colW, ch) && !g.consumed) { A.candSel = (int)i; A.discMoved = true; g.consumed = true; }
        if (Focused(fi) && g.in.accept && !g.consumed && c.kind == 0) {
            g.consumed = true;
            A.candSel = (int)i;
            Settings_Set("launcher.dump_path", c.info.path.c_str());
            A.st = tasks::Refresh();
            StartChecklist(false);
            return;
        }
        if (Focused(fi) && g.in.accept && !g.consumed && c.kind == 3) {  // a found image: read it, as choosing it does
            g.consumed = true;
            AddPickedFolder(c.info.path);
            return;
        }
        FillRound(x, cy, colW, ch, 6, sel ? col::panelHi : Alpha(col::panel, 0.85f));
        StrokeRound(x, cy, colW, ch, 6, sel ? Alpha(col::gold, 0.7f) : col::faint, 1);
        if (sel) {
            PushSkew(x - 12, cy + ch / 2, -14);
            FillRect(x - 14, cy + 12, 5, ch - 24, col::boost);
            Pop();
        }
        Ring(x + 28, cy + 31, 9, sel ? col::gold : col::faint, 2);
        if (sel) Circle(x + 28, cy + 31, 5, col::gold);
        Color tc = c.kind == 0 ? col::fg : col::dim;
        Text(c.title, F_BODY_SEMI, 17, x + 50, cy + 10, tc);
        std::wstring path = Ellipsize(ui::W(c.info.path), F_MONO, 12.5f, colW - 480);
        if (c.info.bytes > 0) path += L"  \u00B7  " + tasks::FormatBytes(c.info.bytes);
        if (!c.info.sha1.empty() && c.kind == 0) path += L"  \u00B7  main.dol " + ui::W(tasks::ShortHash(c.info.sha1));
        float ps = FitSize(path, F_MONO, 12.5f, colW - 200);
        Text(path, F_MONO, ps, x + 50, cy + 36, col::dim);
        const wchar_t* bl = c.kind == 0   ? L"READY"
                            : c.kind == 1 ? L"NOT SUPPORTED"
                            : c.kind == 3 ? L"NOT CHECKED"
                            : c.file ? L"CAN'T READ"  // a file, not a half-copied folder
                                     : L"INCOMPLETE";
        Color bc = c.kind == 0 ? col::ok : c.kind == 1 ? col::bad : c.kind == 3 ? col::tilt : col::warn;
        Badge(bl, x + colW - 16 - BadgeWidth(bl, c.kind == 0), cy + 20, bc, c.kind == 0);
        if (!c.why.empty()) {
            float s2 = FitSize(c.why, F_BODY, 13, colW - 70);
            Text(c.why, F_BODY, s2, x + 50, cy + 58, col::dim);
        }
        if (Focused(fi) && g.focusVisible) StrokeRound(x - 3, cy - 3, colW + 6, ch + 6, 8, col::tilt, 2);
        cy += ch + 8;
    }
    if (cands.empty() && !tasks::DiscScanRunning()) {
        FillRound(x, cy, colW, 62, 6, Alpha(col::panel, 0.6f));
        StrokeRound(x, cy, colW, 62, 6, col::faint, 1);
        Text(L"No disc dumps found in Downloads, Desktop or Documents.", F_BODY_SEMI, 16, x + 20, cy + 12, col::dim);
        Text(OwnPicker() ? L"Choose a disc image or folder with Browse\u2026"
                         : L"Choose a disc image or folder below, or drop it on this window.", F_BODY, 14, x + 20, cy + 36, col::dim);
        cy += 70;
    }
    // Drop zone.
    int pickIdx = 0;
    {
        float dy = cy + 6, dh = 66;
        FillRound(x, dy, colW, dh, 6, col::chip);
        StrokeRoundDash(x, dy, colW, dh, 6, Alpha(col::tilt, 0.7f), 2, 6, 4);
        Icon("folder", x + 18, dy + 20, 26, col::tilt, 1.8f);
        bool own = OwnPicker();
        pickIdx = g.focusCount;
        {  // the two lines end before the buttons (larger text on a small screen would run under them)
            const float bwAll = own ? TextWidth(L"BROWSE\u2026", F_DISPLAY, 17, 0.12f) + 52
                                    : TextWidth(L"FOLDER\u2026", F_DISPLAY, 17, 0.12f) + TextWidth(L"DISC IMAGE\u2026", F_DISPLAY, 17, 0.12f) + 116;
            const float room = colW - 60 - 16 - bwAll - 14;
            const std::wstring l1 = own ? L"Choose your disc image or dump folder" : L"Drop your disc image or dump folder here",
                               l2 = L".iso, .rvz, .wbfs and more, or a folder from Dolphin's Extract.";
            Text(l1, F_BODY_SEMI, FitSize(l1, F_BODY_SEMI, 15, room), x + 60, dy + 14, col::fg);
            Text(l2, F_BODY, FitSize(l2, F_BODY, 13, room), x + 60, dy + 36, col::dim);
        }
        if (own) {
            float ow = TextWidth(L"BROWSE\u2026", F_DISPLAY, 17, 0.12f) + 52;
            if (Button2(L"Browse\u2026", x + colW - ow - 16, dy + 11))
                Browse(false, L"Find your Excite Truck disc", DiscStartDir(), [](const std::string& p) { AddPickedFolder(p); });
        } else {
        float bw = TextWidth(L"FOLDER\u2026", F_DISPLAY, 17, 0.12f) + 52;
        float iw = TextWidth(L"DISC IMAGE\u2026", F_DISPLAY, 17, 0.12f) + 52;
        if (Button2(L"Folder\u2026", x + colW - bw - 16, dy + 11)) g_afterRender = [] { AddPickedFolder(PickFolder()); };
        if (Button2(L"Disc image\u2026", x + colW - bw - 16 - 12 - iw, dy + 11))
            g_afterRender = [] { AddPickedFolder(PickImage()); };
        }
    }
    // Aside.
    {
        float ax = 96 + colW + 48, ay = 84 + 82, aw = 330;
        FillRound(ax, ay, aw, 330, 8, Alpha(col::panel, 0.92f));
        StrokeRound(ax, ay, aw, 330, 8, col::faint, 1);
        if (!A.showDumpHelp) {
            Text(L"WHAT WE LOOK FOR", F_DISPLAY_CAPS, 12, ax + 24, ay + 22, col::dim, LEFT, 0.24f);
            const wchar_t* items[] = {L"Your Wii disc as a disc image (.iso, .rvz, .wbfs and more), or extracted: a folder with sys and files.",
                                      L"A retail disc: USA, Europe or Japan. We check main.dol against their fingerprints.",
                                      L"Your dump is only read, never changed. A disc image is unpacked once."};
            float iy = ay + 50;
            for (auto it : items) {
                Star(ax + 31, iy + 9, 7, col::goldTxt);
                iy += TextWrap(it, F_BODY, 14, ax + 48, iy, aw - 72, col::fg, 1.45f) + 10;
            }
            float ty = iy + 4;
            FillRound(ax + 24, ty, aw - 48, 124, 6, col::hill);
            StrokeRound(ax + 24, ty, aw - 48, 124, 6, col::faint, 1);
            const wchar_t* tree[] = {L"dump\\", L"\u251C\u2500 sys\\", L"\u2502  \u2514\u2500 main.dol", L"\u2514\u2500 files\\",
                                     L"   \u251C\u2500 tocres.res", L"   \u2514\u2500 \u2026"};
            for (int i = 0; i < 6; i++)
                Text(tree[i], F_MONO, 12, ax + 36, ty + 10 + i * 18, i == 0 || i == 1 || i == 3 ? col::fg : col::dim);
        } else {
            Text(L"HOW TO DUMP YOUR DISC", F_DISPLAY_CAPS, 12, ax + 24, ay + 22, col::dim, LEFT, 0.24f);
            TextWrap(L"1. Dump the disc with your own Wii (for example with CleanRip on a homebrew Wii).\n"
                     L"2. Choose that disc image here with Disc image\u2026 (an .iso, .rvz, .wbfs and more), or drop it on this window.\n"
                     L"3. Or extract it with Dolphin (right-click the game, Properties, Filesystem, right-click the disc, "
                     L"Extract Entire Disc) and pick that folder.",
                     F_BODY, 14, ax + 24, ay + 50, aw - 48, col::fg, 1.45f);
        }
    }
    // Footer (at the window's bottom edge: g.viewB).
    float fy = g.viewB - 40 - 62;
    const bool picked = A.candSel >= 0 && A.candSel < (int)cands.size();  // none when nothing listed can be used
    const bool unread = picked && cands[A.candSel].kind == 3;  // a found disc image: Continue reads it
    bool ok = picked && cands[A.candSel].kind == 0;
    float pbx = 96 + 1088 - 260;
    {
        float kx = pbx - 42 - 220, kw;
        Key(L"\u2191", kx, fy + 20, &kw);
        Key(L"\u2193", kx + kw + 4, fy + 20, &kw);
        Text(L"choose", F_BODY_SEMI, 12.5f, kx + 56, fy + 23, col::dim);
        PadKey(L"ENTER", L"START", kx + 108, fy + 20, &kw);
        Text(L"continue", F_BODY_SEMI, 12.5f, kx + 108 + kw + 6, fy + 23, col::dim);
    }
    bool go = PlayButton(L"CONTINUE", pbx, fy, 260, 62, true, true);
    if (!go && g.in.start && !g.consumed) go = g.consumed = true;  // Start continues from anywhere on this screen
    if (go) {
        if (ok) {
            Settings_Set("launcher.dump_path", cands[A.candSel].info.path.c_str());
            A.st = tasks::Refresh();
            StartChecklist(false);
            return;
        }
        if (unread) {
            AddPickedFolder(cands[A.candSel].info.path);
            return;
        }
        Toast(cands.empty() ? L"Choose your disc image or folder first, or drop it here."
              : picked      ? L"That one can't be used: see why under its name. Pick one marked Ready, or choose your disc."
                            : L"None of these can be used. Choose your disc image (.iso, .rvz) or Dolphin's extracted folder.");
    }
    if (!ok && !unread) FillRound(pbx - 14, fy - 2, 290, 66, 8, Alpha(col::skyMid, 0.45f));  // dim when there's nothing to continue with
    float lw;
    if (Link(A.showDumpHelp ? L"What we look for" : L"How do I dump my disc?", x, fy + 18, 15, col::tilt, true, &lw))
        A.showDumpHelp = !A.showDumpHelp;
    if (A.st.haveDump && A.st.dump.verified) {
        if (Link(L"Back", x + lw + 32, fy + 18, 15, col::dim, false)) Go(HOME);
    }
    DefaultFocus(firstIdx >= 0 ? firstIdx : pickIdx);
    if (g.in.back && !g.consumed && A.st.haveDump && A.st.dump.verified) { g.consumed = true; Go(HOME); }
}

// ---------------------------------------------------------------- first run checklist

void MakeShortcuts() {
    if (!A.offerShortcuts) return;
    A.offerShortcuts = false;
    bool ok = true;
    if (A.scDesktop && !tasks::ShortcutExists(0)) ok &= tasks::CreateShortcut(0);
    if (A.scStart && !tasks::ShortcutExists(1)) ok &= tasks::CreateShortcut(1);
    if (!ok) Toast(L"Couldn't make a shortcut. You can still start Nice Crash from its folder.");
}

bool g_demoDone = false;  // --ui-shot firstrun:done: the demo checklist, finished
tasks::Checklist DemoChecklist() {
    tasks::Checklist c;
    c.title = L"Getting Nice Crash ready";
    // The ready-made download's first run (make_package.py --prebuilt), for the README screenshot.
    c.sub = L"We check your disc dump and read its files. This takes a few seconds.";
    c.running = true;
    double n = GetTickCount64() / 1000.0;
    const wchar_t* t[] = {L"Find your disc dump", L"Check it's a retail disc", L"Unpack the build tools",
                          L"Get the Nice Crash source", L"Index the game files", L"Build Nice Crash",
                          L"Prepare the shaders", L"Ready to play"};
    const wchar_t* d[] = {L"D:\\Games\\Wii\\Excite Truck (USA).rvz (disc image, 557 MB)",
                          L"main.dol SHA-1 matches REXE01 e516\u2026672b",
                          L"Not needed: this download comes with the game ready-made",
                          L"Not needed: this download comes with the game ready-made",
                          L"Reading every resource set and checking its CRCs", L"", L"", L""};
    for (int i = 0; i < 8; i++) {
        tasks::Step s;
        s.title = t[i];
        s.detail = d[i];
        s.state = i < 2 ? tasks::DONE : i < 4 ? tasks::SKIPPED : i == 4 ? tasks::ACTIVE : tasks::PENDING;
        if (g_demoDone) s.state = i == 2 || i == 3 ? tasks::SKIPPED : tasks::DONE;
        if (g_demoDone && i == 7) s.detail = L"Press PLAY to start.";  // as tasks.cpp FinishChecklist says it
        s.t0 = n - 18 + i * 2;
        s.t1 = n - 16 + i * 2;
        if (i == 4 && !g_demoDone) s.progress = 0.62f;
        c.steps.push_back(s);
    }
    if (g_demoDone) {  // as the real one ends (tasks.cpp FinishChecklist); the screen then says "Ready to race."
        c.running = false;
        c.finished = true;
    }
    c.log = {"[import] disc files: D:\\Games\\Wii\\dump\\DATA\\files", "[import] sha1: e51685814152f377e5c76a50067d8132e25f672b",
             "[import] verified: yes (Wii (USA), REXE01)"};
    return c;
}

// A first run whose every step passed (review-07's F2): the checklist folds into one summary line (Show details opens
// it again) and PLAY takes the stage, in focus, with the shortcut ticks and the button guide under it.
void ReadyStage(const tasks::Checklist& c, float x, float py, float w) {
    // Left and Right step through the widgets too: PLAY, the two ticks and the guide link sit side by side.
    if ((g.in.left || g.in.right) && g.prevFocusCount > 0)
        g.focus = (g.focus + (g.in.right ? 1 : g.prevFocusCount - 1)) % g.prevFocusCount;
    // The summary: which disc, how long its files took to index, and the graphics the game will use.
    const std::string rid = A.st.dump.gameId.empty() ? std::string("REXE01") : A.st.dump.gameId;
    const std::wstring region = ui::W(RegionName(rid));
    std::wstring sum = L"Retail " + (region.empty() ? std::wstring() : region + L" ") + L"disc (" + ui::W(rid) + L")";
    if (c.steps.size() == 8 && c.steps[4].state == tasks::DONE) {  // tasks.cpp's order: find, verify, tools, source, index
        const int secs = std::max(0, (int)(c.steps[4].t1 - c.steps[4].t0));
        wchar_t b[32];
        swprintf(b, 32, L"Indexed in %d:%02d", secs / 60, secs % 60);
        sum += std::wstring(L"  \u00B7  ") + b;
    }
    const int pIdx = preset::Current();
    std::wstring pName = PresetName(pIdx);
    if (pIdx == preset::AUTO) pName += std::wstring(L" (") + PresetName(preset::AutoIs(AutoGpu().c_str())) + L")";
    sum += L"  \u00B7  Graphics: " + pName;
    const float sh = 56;
    FillRound(x, py, w, sh, 6, Alpha(col::panel, 0.92f));
    StrokeRound(x, py, w, sh, 6, Alpha(col::ok, 0.75f), 1.4f);
    Circle(x + 32, py + sh / 2, 14, col::ok);
    Icon("tick", x + 32 - 7.7f, py + sh / 2 - 7.7f, 15.4f, col::onGold, 3);
    const float linkW = TextWidth(L"Show details", F_BODY_SEMI, 15) + 6 + 15 * 0.6f;
    Text(sum, F_BODY_SEMI, FitSize(sum, F_BODY_SEMI, 17, w - 60 - linkW - 56), x + 60, py + 17, col::fg);
    // Show details swaps in the checklist; the highlight goes to its Hide details, after the one guide link above it.
    if (Link(L"Show details", x + w - 28, py + 17, 15, col::tilt, true, nullptr, RIGHT)) A.showDetails = true, A.wantFocus = 1;

    // PLAY's card.
    const float cy = py + sh + 18, ch = 176;
    FillRound(x, cy, w, ch, 6, Alpha(col::panel, 0.92f));
    StrokeRound(x, cy, w, ch, 6, col::faint, 1);
    PushClip(x, cy, 5, ch);  // the green stripe down its left edge, with the card's own rounded corners
    FillRound(x, cy, 12, ch, 6, col::ok);
    Pop();
    const int pi = g.focusCount;
    bool play = PlayButton(L"PLAY", x + 40, cy + 26, 380, 66, true, false);
    DefaultFocus(pi);
    {
        float kw;
        PadKey(L"ENTER", L"START", x + 40 + 380 + 32, cy + 26 + 22, &kw);
        Text(L"to play", F_BODY_SEMI, 13, x + 40 + 380 + 32 + kw + 8, cy + 26 + 24, col::dim);
    }
    Line(x + 40, cy + 116, x + w - 40, cy + 116, col::faint, 1);
    const float ry = cy + 134;
    if (A.offerShortcuts) {  // made on PLAY or Home, as on the checklist (design 9)
        int i1 = g.focusCount;
        TakeFocus(x + 40, ry - 3, 190, 30);
        Checkbox(&A.scDesktop, L"Desktop shortcut", x + 40, ry, i1);
        int i2 = g.focusCount;
        TakeFocus(x + 40 + 240, ry - 3, 210, 30);
        Checkbox(&A.scStart, L"Start menu entry", x + 40 + 240, ry, i2);
    }
    {
        const wchar_t* guide = L"See what each controller button does";
        const float lx = x + w - 40;
        Icon("pad", lx - TextWidth(guide, F_BODY_SEMI, 15) - 6 - 15 * 0.6f - 26, ry + 3, 18, col::gold, 1.8f);
        if (Link(guide, lx, ry + 1, 15, col::tilt, true, nullptr, RIGHT)) OpenGuide();
    }

    // Footer: what happens to the dump (as the disc screen says it), then Home.
    const float fy = g.viewB - 40 - 44;
    Icon("shield", x, fy + 13, 16, col::ok, 1.8f);
    Text(L"Your dump is only read, never changed. A disc image is unpacked once.", F_BODY, 14, x + 24, fy + 12, col::dim);
    const float bw = TextWidth(L"HOME", F_DISPLAY, 17, 0.12f) + 52, bx = x + w - bw;
    bool home = Button2(L"Home", bx, fy);
    {
        const float hw = TextWidth(L"Home", F_BODY_SEMI, 13);
        const float kw = std::max(24.f, std::max(TextWidth(L"ESC", F_DISPLAY_CAPS, 12, 0.06f), TextWidth(L"B", F_DISPLAY_CAPS, 12, 0.06f)) + 12);
        PadKey(L"ESC", L"B", bx - 24 - hw - 8 - kw, fy + 11, nullptr);
        Text(L"Home", F_BODY_SEMI, 13, bx - 24 - hw, fy + 13, col::dim);
    }
    if (play || (g.in.start && !g.consumed)) {
        g.consumed = true;
        MakeShortcuts();
        A.st = tasks::Refresh();
        Go(HOME);
        Play();
    } else if (home || (g.in.back && !g.consumed)) {
        g.consumed = true;
        MakeShortcuts();
        Go(HOME);
    }
}

void FirstRunScreen() {
    tasks::Checklist c = A.demoChecklist ? DemoChecklist() : tasks::Snapshot();
    if (c.finished && !A.checkRefreshed) {
        A.st = tasks::Refresh();
        A.checkRefreshed = true;
        // Offer shortcuts once, after a first run (not a rebuild), for the ones that don't exist yet. Not under Wine
        // (Batocera): there is no desktop or Start menu to put them on, and the ticks would do nothing.
        A.scDesktop = !tasks::ShortcutExists(0);
        A.scStart = !tasks::ShortcutExists(1);
        A.offerShortcuts = c.kind == 0 && !c.failed && !c.rebuild && !portcfg::UnderWine() && (A.scDesktop || A.scStart);
        A.pendingFocus = true;  // the footer changed (Cancel -> PLAY / Try again): focus its default
        if (!c.failed && c.kind == 0) A.showDetails = false;  // all passed: the checklist folds (ReadyStage)

    }
    float x = 96, y = 78, w = 1088;
    // The steps shown. The ready-made download never unpacks tools, gets the source or builds, and shaders are
    // always made as the game runs: those rows (and any other skipped one) go under Show details. A step that
    // failed is always shown. tasks.cpp's order: find, verify, tools, source, index, build, shaders, ready.
    std::vector<size_t> vis;
    const bool packaged = A.st.prebuilt || A.demoChecklist;
    for (size_t i = 0; i < c.steps.size(); i++) {
        const tasks::StepState st = c.steps[i].state;
        const bool notHere = c.kind == 0 && c.steps.size() == 8 && (i == 6 || (packaged && (i == 2 || i == 3 || i == 5)));
        if (A.showDetails || st == tasks::FAILED || st == tasks::ACTIVE || (st != tasks::SKIPPED && !notHere)) vis.push_back(i);
    }
    int done = 0;
    for (size_t k = 0; k < vis.size(); k++) {
        const tasks::StepState st = c.steps[vis[k]].state;
        if (st == tasks::DONE || st == tasks::SKIPPED) done++;
    }
    // 01 DISC, 02 SETUP, 03 RACE, and beside them where this run is (or that it was cancelled or went wrong). The
    // count is of those three, not of the rows under them: this screen is SETUP until all is set.
    ArcadeStages(c.finished && !c.failed ? 2 : 1, x, y - 6);
    {
        wchar_t eb[64];
        if (c.finished && !c.failed) swprintf(eb, 64, L"All set");
        else swprintf(eb, 64, L"Step 2 of 3");
        const wchar_t* names[3] = {L"01 DISC", L"02 SETUP", L"03 RACE"};
        float ex = x;
        for (const wchar_t* n : names) ex += TextWidth(n, F_DISPLAY_CAPS, 12, 0.18f) + 26 + 12;
        Eyebrow(c.failed ? (c.cancelled ? L"Cancelled" : L"Something went wrong") : eb, ex + 10, y - 2,
                c.failed ? col::bad : c.finished ? col::ok : col::goldTxt);
    }
    const bool ready = c.finished && !c.failed && c.kind == 0;  // a first run (or rebuild) that passed every step
    if (ready) {
        const float all = TextWidth(L"Ready to race.", F_DISPLAY, 46), last = TextWidth(L"race.", F_DISPLAY, 46);
        Text(L"Ready to", F_DISPLAY, 46, x, y + 30, col::fg);
        Text(L"race.", F_DISPLAY, 46, x + all - last, y + 30, col::boost);
        Text(L"Everything checks out: your disc is verified and ready.", F_BODY, 17, x, y + 30 + 52, col::dim);
    } else {
        Text(c.title, F_DISPLAY, 46, x, y + 30, col::fg);
        Text(c.sub, F_BODY, 17, x, y + 30 + 52, col::dim);
    }
    // Progress in boost cells.
    float by = y + 30 + 52 + 34;
    float frac = vis.empty() ? 0 : (float)done / vis.size();
    for (size_t i : vis)
        if (c.steps[i].state == tasks::ACTIVE) frac += (c.steps[i].progress >= 0 ? c.steps[i].progress : 0.5f) / vis.size();
    int cells = 28;
    float cw = (w - (cells - 1) * 6.f) / cells;
    int lit = (int)floorf(frac * cells + 0.5f);
    for (int i = 0; i < cells; i++) {
        float cx = x + i * (cw + 6.f);
        float t = (float)i / std::max(1, cells - 1);
        PushSkew(cx + cw / 2, by + 7, -20);
        FillRound(cx, by, cw, 14, 2, i < lit ? (c.failed ? col::bad : Mix(col::boost, col::gold, t)) : col::faint);
        Pop();
    }
    float py = by + 28;
    if (ready && !A.showDetails) {
        ReadyStage(c, x, py, w);
        return;
    }
    // Checklist panel.
    bool compact = A.showDetails;
    float stepH = compact ? 34 : g.textBoost > 1 ? 54 : 50;  // larger text: room for the bigger detail line
    float ph = vis.size() * stepH + 16;
    FillRound(x, py, w, ph, 6, Alpha(col::panel, 0.92f));
    StrokeRound(x, py, w, ph, 6, Alpha(col::boost, 0.35f), 1.4f);
    double now = GetTickCount64() / 1000.0;
    for (size_t k = 0; k < vis.size(); k++) {
        const size_t i = vis[k];
        const tasks::Step& s = c.steps[i];
        float sy = py + 8 + k * stepH, dx = x + 28 + 16, dy = sy + 18;
        bool isDone = s.state == tasks::DONE, isSkip = s.state == tasks::SKIPPED;
        if (k + 1 < vis.size()) Line(dx, dy + 17, dx, dy + stepH - 17, isDone ? col::ok : col::faint, 2);
        float r = compact ? 12 : 14;
        if (isDone) {
            Circle(dx, dy, r, col::ok);
            Icon("tick", dx - r * 0.55f, dy - r * 0.55f, r * 1.1f, col::onGold, 3);
        } else if (isSkip) {
            Circle(dx, dy, r, col::faint);
            Line(dx - 5, dy, dx + 5, dy, col::dim, 2.2f);
        } else if (s.state == tasks::FAILED) {
            Circle(dx, dy, r, col::bad);
            Icon("cross", dx - r * 0.5f, dy - r * 0.5f, r, Color(0xFF, 0xFF, 0xF9, 0xF2), 2.6f);  // white on the red disc in both themes
        } else if (s.state == tasks::ACTIVE) {
            Ring(dx, dy, r - 1, col::faint, 2);
            Arc(dx, dy, r - 1, fmodf((float)Now() * 300, 360), 90, col::boost, 2.8f);
        } else {
            Ring(dx, dy, r - 1, col::faint, 2);
        }
        bool pend = s.state == tasks::PENDING;
        float tx = x + 28 + 50;
        const bool big = !compact && g.textBoost >= 1.25f;  // the detail line is 18.2 then: the title stays the larger
        Text(s.title, pend || isSkip ? F_BODY : F_BODY_SEMI, compact ? 16 : big ? 20 : 18, tx, sy + (compact ? 6 : big ? 2 : 4),
             pend || isSkip ? col::dim : s.state == tasks::FAILED ? col::bad : col::fg);
        // The first run's last row ("Press PLAY to start.") also says what the Auto preset comes to here, while it is Auto.
        std::wstring detail = s.detail;
        if (c.finished && !c.failed && c.kind == 0 && i + 1 == c.steps.size() && preset::Current() == preset::AUTO)
            detail += (detail.empty() ? L"" : L"  ") + AutoPickLine(L"Graphics picked for this PC: ") + L".";
        if (!compact && !detail.empty()) {
            float ds = FitSize(detail, F_BODY, 14, w - 340);
            Text(detail, F_BODY, ds, tx, sy + 27, s.state == tasks::FAILED ? col::fg : col::dim);
            if (s.state == tasks::ACTIVE && s.progress >= 0) Meter(x + w - 96 - 180, sy + 20, 180, 7, s.progress);
            else if (s.state == tasks::ACTIVE && s.progress == -1 && !A.demoChecklist) {
                // indeterminate: a gold block sliding along the bar
                const float mx = x + w - 96 - 180;
                FillRound(mx, sy + 20, 180, 7, 3, col::faint);
                float p = fmodf((float)Now() * 0.8f, 1.f);
                PushClip(mx, sy + 18, 180, 11);
                FillRound(mx - 40 + p * 220, sy + 20, 40, 7, 3, col::gold);
                Pop();
            }
        }
        std::wstring tm = isSkip ? L"skip" : L"\u2013";
        if (!pend && !isSkip) {
            double secs = (s.state == tasks::ACTIVE ? now : s.t1) - s.t0;
            if (secs < 0) secs = 0;
            wchar_t b[16];
            swprintf(b, 16, L"%d:%02d", (int)secs / 60, (int)secs % 60);
            tm = b;
        }
        Text(tm, F_MONO, 13, x + w - 28, sy + (compact ? 8 : 9), s.state == tasks::ACTIVE ? col::goldTxt : col::dim, RIGHT);
        if (c.finished && !c.failed && i + 1 == c.steps.size() && c.kind != 1) {
            const float lx = x + w - 96;
            Icon("pad", lx - TextWidth(L"See what each controller button does", F_BODY_SEMI, 15) - 9 - 30, sy + (compact ? 7 : 8), 18,
                 col::goldTxt, 1.8f);
            if (Link(L"See what each controller button does", lx, sy + (compact ? 4 : 6), 15, col::tilt, true, nullptr, RIGHT))
                OpenGuide();
        }
    }
    // Details (the live log), down to the footer at the window's bottom edge (g.viewB).
    float fy = g.viewB - 40 - 44;
    if (A.showDetails) {
        float dy = py + ph + 12, dh = fy - 12 - dy;
        FillRound(x, dy, w, dh, 6, col::hill);
        StrokeRound(x, dy, w, dh, 6, col::faint, 1);
        int lines = (int)((dh - 16) / 19);
        int start = std::max(0, (int)c.log.size() - lines);
        PushClip(x + 8, dy + 4, w - 16, dh - 8);
        for (int i = start; i < (int)c.log.size(); i++)
            Text(ui::W(c.log[i]), F_MONO, 12, x + 14, dy + 8 + (i - start) * 19, col::dim);
        Pop();
    }
    // Footer.
    float lw;
    if (Link(A.showDetails ? L"Hide details" : L"Show details", x, fy + 10, 15, col::tilt, true, &lw)) {
        A.showDetails = !A.showDetails;
        if (ready) A.wantFocus = 0;  // back to ReadyStage: its Show details, the first there
    }
    float sx = x + lw + 28;
    if (A.offerShortcuts && c.finished && !c.failed) {
        // Last step of a first run (design 9): shortcuts to the launcher, both ticked; made on PLAY or Home.
        int i1 = g.focusCount;
        TakeFocus(sx, fy + 6, 190, 30);
        Checkbox(&A.scDesktop, L"Desktop shortcut", sx, fy + 9, i1);
        int i2 = g.focusCount;
        TakeFocus(sx + 220, fy + 6, 210, 30);
        Checkbox(&A.scStart, L"Start menu entry", sx + 220, fy + 9, i2);
    } else {
        Icon("shield", sx, fy + 13, 16, col::ok, 1.8f);
        Text(L"Your dump is only read, never changed. Nothing leaves this PC.", F_BODY, 14, sx + 24, fy + 12, col::dim);
    }
    float bx = x + w;
    if (c.running) {
        float bw = TextWidth(L"CANCEL", F_DISPLAY, 17, 0.12f) + 52;
        int ci = g.focusCount;
        if (Button2(L"Cancel", bx - bw, fy)) { tasks::CancelChecklist(); A.demoChecklist = false; }
        DefaultFocus(ci);
        // "Enhance my game" upscaling takes a while: it can carry on behind Home (paused while the game runs, which
        // meanwhile plays the videos sharpened live).
        if (c.kind == 1 && c.steps.size() > 2 && c.steps[2].state == tasks::ACTIVE) {
            float bw2 = TextWidth(L"CONTINUE IN BACKGROUND", F_DISPLAY, 17, 0.12f) + 52;
            if (Button2(L"Continue in background", bx - bw - 20 - bw2, fy)) {
                A.st = tasks::Refresh();
                Go(HOME);
                Toast(L"Enhancing in the background. You can play now: it pauses while the game runs.");
            }
        }
        if (g.in.back && !g.consumed) { g.consumed = true; tasks::CancelChecklist(); }
    } else if (c.failed) {
        float bw = TextWidth(L"TRY AGAIN", F_DISPLAY, 17, 0.12f) + 52, bw2;
        int ti = g.focusCount;
        if (Button2(L"Try again", bx - bw, fy)) {
            if (c.kind == 1) tasks::RetryEnhance();
            else if (c.steps[0].state == tasks::FAILED || c.steps[1].state == tasks::FAILED) Go(DISC);
            else { A.checkRefreshed = false; tasks::StartChecklist(A.st.dump.path, c.rebuild); }
        }
        DefaultFocus(ti);
        bw2 = TextWidth(L"BACK", F_DISPLAY, 17, 0.12f) + 52;
        if (Button2(L"Back", bx - bw - 20 - bw2, fy) || (g.in.back && !g.consumed)) { g.consumed = true; Go(HOME); }
    } else {
        // Ready to play. START plays from anywhere, as on the folded screen (ReadyStage).
        float pw = 260;
        int pi = g.focusCount;
        if (PlayButton(L"PLAY", bx - pw, fy - 18, pw, 62, true, false) || (g.in.start && !g.consumed)) {
            g.consumed = true;
            MakeShortcuts();
            A.st = tasks::Refresh();
            Go(HOME);
            Play();
        }
        DefaultFocus(pi);
        float bw2 = TextWidth(L"HOME", F_DISPLAY, 17, 0.12f) + 52;
        if (Button2(L"Home", bx - pw - 30 - bw2, fy) || (g.in.back && !g.consumed)) {
            g.consumed = true;
            MakeShortcuts();
            Go(HOME);
        }
    }
}

// ---------------------------------------------------------------- settings

struct Opt {
    const char* value;
    const wchar_t* label;
};

// The pages are tabs along the top (no side bar), so the rows get the width. Small screens (ui::Compact) leave the
// side column out and give the rows all of it.
float kMainX = 64, kMainW = 796, kCtlX = 64 + 220, kAsideX = 64 + 796 + 44, kAsideW = 316;
// The rows' band, under the tabs and over the footer. A taller window (3:2, 16:10) has its tabs at the top edge and
// its footer at the bottom one (g.viewT, g.viewB), and the rows get the height between.
float kTop = 148, kBottom = 720 - 26 - 44 - 16;
bool g_compact = false;
void UpdateSettingsLayout() {
    kTop = 148 + g.viewT;
    kBottom = g.viewB - 26 - 44 - 16;
    g_compact = ui::Compact();
    if (g_compact) {
        kMainX = 48;
        kMainW = 1150;  // room on the right for the buttons' slant and the scroll bar
        kCtlX = 48 + 260;
        kAsideX = 1500;
        kAsideW = 0;
    } else {
        kMainX = 64;
        kMainW = 796;
        kCtlX = 64 + 220;
        kAsideX = 64 + 796 + 44;
        kAsideW = 316;
    }
}
float g_rowY;
bool g_rowsClipped = false;
// The row highlight, sliding from row to row (content coordinates; SettingsScreen moves it at the end of a frame).
struct Band {
    bool on = false;
    int page = -1;
    unsigned frame = 0;
    float y = 0, h = 0, fy = 0, fh = 0, ty = 0, th = 0;
    double start = 0;
} g_band;
void RowHighlight(float y, float h) {
    FillRect(kMainX - 16, y, kMainW + 16, h, Alpha(col::panelHi, 0.50f));
    PushSkew(kMainX - 12, y + h / 2, -14);
    FillRect(kMainX - 14, y + 10, 5, h - 20, col::boost);
    Pop();
}
void EndRows() {
    if (g_rowsClipped) { Pop(); g_rowsClipped = false; }
}
std::vector<std::pair<int, std::pair<float, float>>> g_rowRects;  // focus idx -> (y, h) in content space

// A settings row: label (with a "Next start" tag and an env-override note) and help text; the caller draws the
// control at (kCtlX, returned y). Returns the row's focus index.
// focusable = false (the Wii Remote page's Status, Try it and Buttons rows, as in 0.7): a row to read, not to select.
int Row(const std::wstring& label, const std::wstring& help, const char* key, float ctlH, float* ctlY, bool dimmed = false,
        bool focusable = true) {
    float ctlW = kMainW - (kCtlX - kMainX);
    // The help line grows with the launcher's larger text (g.textBoost: 13 becomes 16.9), so the row's name grows too:
    // a name must not be smaller than its own help.
    float lf = g_compact || g.textBoost >= 1.25f ? 18.f : g.textBoost > 1 ? 17.f : 15.5f, hf = 13.f;
    float helpH = help.empty() ? 0 : TextWrap(help, F_BODY, hf, kCtlX, 0, ctlW, col::dim, 1.38f, false) + 6;
    const char* ov = key ? Settings_OverriddenBy(key) : nullptr;
    float labelExtra = (key && Settings_NeedsRestart(key) ? 24 : 0) + (ov ? 18 : 0);
    const float kPad = g_compact ? 13.f : 11.f;
    float h = kPad + std::max(ctlH, (lf + 7) + labelExtra) + helpH + kPad;
    float y = g_rowY;
    int idx = focusable ? TakeFocus(kMainX - 16, y, kMainW + 16, h) : -1;
    if (focusable) g_rowRects.push_back({idx, {y + A.scroll, h}});
    if (!focusable) {
    } else if (SlidesOn() && g_band.page == A.page && g_band.frame + 1 == g_frameNo) {
        if (g_band.on) {  // the part of the sliding highlight over this row, under its text
            PushClip(kMainX - 16, y, kMainW + 16, h);
            RowHighlight(g_band.y - A.scroll, g_band.h);
            Pop();
        }
    } else if (Focused(idx)) {
        RowHighlight(y, h);
    }
    Text(label, F_BODY_SEMI, lf, kMainX, y + kPad + std::max(0.f, (ctlH - lf - 6) / 2) - (labelExtra > 0 ? 4 : 0),
         dimmed ? Alpha(col::fg, ui::Theme() ? 0.65f : 0.62f) : col::fg);
    float ty = y + kPad + std::max(0.f, (ctlH - lf - 6) / 2) + lf + 5;
    if (key && Settings_NeedsRestart(key)) {
        Badge(L"Next start", kMainX, ty, col::warn, false);
        ty += 24;
    }
    if (ov) {
        float s = FitSize(L"set by " + ui::W(ov), F_MONO, 11, kCtlX - kMainX - 16);
        Text(L"set by " + ui::W(ov), F_MONO, s, kMainX, ty, col::tilt);
    }
    if (!help.empty()) TextWrap(help, F_BODY, hf, kCtlX, y + kPad + ctlH + 6, ctlW, dimmed ? Alpha(col::dim, ui::Theme() ? 0.85f : 0.72f) : col::dim, 1.38f);
    Line(kMainX, y + h, kMainX + kMainW, y + h, Alpha(col::boost, 0.20f), 1);
    *ctlY = y + kPad;
    g_rowY += h;
    return idx;
}

void SubHead(const std::wstring& s) {
    g_rowY += 10;
    Text(Up(s), F_DISPLAY_CAPS, 12, kMainX, g_rowY + 8, col::dim, LEFT, 0.24f);
    g_rowY += 30;
    Line(kMainX, g_rowY, kMainX + kMainW, g_rowY, col::rule, 1);
}

int IndexOf(const std::vector<Opt>& opts, const std::string& v) {
    for (size_t i = 0; i < opts.size(); i++)
        if (v == opts[i].value) return (int)i;
    return -1;
}

void SegRow(const wchar_t* label, const char* key, const std::vector<Opt>& opts, const std::wstring& help = L"") {
    float cy;
    int idx = Row(label, help, key, 34, &cy);
    std::vector<std::wstring> labels;
    for (auto& o : opts) labels.push_back(o.label);
    int sel = IndexOf(opts, Settings_Get(key));
    if (sel < 0) sel = std::max(0, IndexOf(opts, Settings_Default(key)));
    if (Seg(labels, &sel, kCtlX, cy, idx, 34, kMainX + kMainW - 4 - kCtlX)) Settings_Set(key, opts[sel].value);
}

void ToggleRow(const wchar_t* label, const char* key, const std::wstring& help = L"") {
    float cy;
    int idx = Row(label, help, key, 24, &cy);
    bool on = Settings_GetInt(key) != 0;
    if (Toggle(&on, kCtlX, cy, idx)) Settings_Set(key, on ? "1" : "0");
}

void SliderRow(const wchar_t* label, const char* key, int lo, int hi, int step, const wchar_t* unit,
               const std::wstring& help = L"", bool dimmed = false) {
    float cy;
    int idx = Row(label, help, key, 34, &cy, dimmed);
    int v = Settings_GetInt(key);
    if (Slider(&v, lo, hi, step, kCtlX + 10, cy, g_compact ? 420.f : 320.f, idx, unit)) Settings_SetInt(key, v);
}

void PickerRow(const wchar_t* label, const char* key, const std::vector<std::string>& values,
               const std::vector<std::wstring>& labels, const std::wstring& help = L"") {
    float cy;
    int idx = Row(label, help, key, 36, &cy);
    int sel = 0;
    std::string v = Settings_Get(key);
    for (size_t i = 0; i < values.size(); i++)
        if (values[i] == v) sel = (int)i;
    if (Picker(labels, &sel, kCtlX, cy, 300, idx) && sel < (int)values.size()) Settings_Set(key, values[sel].c_str());
}

// Display modes and monitors, read once.
struct Modes {
    std::vector<std::string> values;
    std::vector<std::wstring> labels;
    std::vector<std::wstring> monitors;
    std::vector<std::string> audioValues;
    std::vector<std::wstring> audioLabels;
    std::vector<AudioDev> audioDevs;  // audioValues[i + 1] is audioDevs[i]
    int audioPref = -1;               // the device "system default" plays on (index into audioDevs), -1 unknown
    int audioScreen = -1;             // the output named after the connected screen (Wine), -1 none
    int audioLinux = -1;              // Wine without a sound-server entry: the Linux default output's raw entry, -1 none
    bool audioWine = false, audioNoServer = false;
    int deskW = 1920, deskH = 1080;
    bool loaded = false;
} M;

BOOL CALLBACK MonEnum(HMONITOR m, HDC, LPRECT, LPARAM) {
    MONITORINFOEXW mi;
    mi.cbSize = sizeof mi;
    GetMonitorInfoW(m, &mi);
    DISPLAY_DEVICEW dd{};
    dd.cb = sizeof dd;
    std::wstring name = mi.szDevice;
    if (EnumDisplayDevicesW(mi.szDevice, 0, &dd, 0) && dd.DeviceString[0]) name = dd.DeviceString;
    wchar_t b[200];
    swprintf(b, 200, L"%ls (%ld\u00D7%ld)", name.c_str(), mi.rcMonitor.right - mi.rcMonitor.left,
             mi.rcMonitor.bottom - mi.rcMonitor.top);
    // display.monitor 0 is the primary monitor (the game's sdk/vi.cpp MonitorRect), the others in Windows' order:
    // Windows does not always list the primary first.
    if (mi.dwFlags & MONITORINFOF_PRIMARY) M.monitors.insert(M.monitors.begin(), b);
    else M.monitors.push_back(b);
    return TRUE;
}

void LoadModes() {
    if (M.loaded) return;
    M.loaded = true;
    DEVMODEW dm{};
    dm.dmSize = sizeof dm;
    EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm);
    M.deskW = dm.dmPelsWidth;
    M.deskH = dm.dmPelsHeight;
    wchar_t b[64];
    swprintf(b, 64, L"%d \u00D7 %d (desktop)", M.deskW, M.deskH);
    M.values.push_back("desktop");
    M.labels.push_back(b);
    std::vector<std::pair<int, int>> seen;
    for (DWORD i = 0; EnumDisplaySettingsW(nullptr, i, &dm); i++) {
        std::pair<int, int> wh((int)dm.dmPelsWidth, (int)dm.dmPelsHeight);
        if (wh.first < 640 || wh.second < 480) continue;
        if (std::find(seen.begin(), seen.end(), wh) != seen.end()) continue;
        seen.push_back(wh);
    }
    std::sort(seen.begin(), seen.end(), [](auto a, auto b) { return a.first * a.second > b.first * b.second; });
    for (auto& wh : seen) {
        char v[32];
        snprintf(v, 32, "%dx%d", wh.first, wh.second);
        swprintf(b, 64, L"%d \u00D7 %d", wh.first, wh.second);
        M.values.push_back(v);
        M.labels.push_back(b);
    }
    EnumDisplayMonitors(nullptr, nullptr, MonEnum, 0);
    for (size_t i = 0; i < M.monitors.size(); i++) M.monitors[i] = std::to_wstring(i + 1) + L" \u00B7 " + M.monitors[i];
    M.audioValues.push_back("default");
    M.audioLabels.push_back(L"System default");
    // Full names (waveOut's own are cut to 31 characters: GitHub issue 2), lib/audiodev.h.
    M.audioDevs = AudioDev_List();
    M.audioWine = AudioDev_UnderWine();
    M.audioNoServer = AudioDev_ServerMissing(M.audioDevs, M.audioWine);
    M.audioScreen = AudioDev_WineAlsaNames(M.audioDevs) ? AudioDev_ScreenOutput(M.audioDevs) : -1;
    M.audioLinux = M.audioNoServer ? AudioDev_LinuxDefault(M.audioDevs) : -1;
    int pref = AudioDev_PreferredId();
    for (size_t i = 0; i < M.audioDevs.size(); i++)
        if ((int)M.audioDevs[i].id == pref) M.audioPref = (int)i;
    for (size_t i = 0; i < M.audioDevs.size(); i++) {
        M.audioValues.push_back(M.audioDevs[i].name);
        M.audioLabels.push_back(W(M.audioDevs[i].name) + ((int)i == M.audioLinux    ? L" (system's default)"
                                                          : (int)i == M.audioScreen ? L" (your screen)"
                                                                                    : L""));
    }
}

// Buttons or links side by side (focus indexes first..last): Left and Right move between them and stop at the ends,
// instead of falling through to the next settings page.
static void SideNav(int first, int last) {
    if (!(g.in.left || g.in.right) || g.consumed || g.focus < first || g.focus > last) return;
    g.focus = std::max(first, std::min(last, g.focus + (g.in.right ? 1 : -1)));
    g.focusVisible = true;
    g.consumed = true;
}
void AsideTitle(const wchar_t* s, float y) {
    if (g_compact) return;
    Text(Up(s), F_DISPLAY_CAPS, 12, kAsideX, y, ui::Theme() ? col::goldTxt : col::boost, LEFT, 0.24f);
}

void Note(const std::wstring& s, float y, bool tip = false) {
    if (g_compact) return;
    float h = TextWrap(s, F_BODY, 13, kAsideX + 14, 0, kAsideW - 26, col::fg, 1.45f, false) + 20;
    if (tip && y + h > kBottom) return;  // larger text on a small screen: a tip that doesn't fit is left out
    FillRound(kAsideX, y, kAsideW, h, 4, col::chip);
    FillRect(kAsideX, y, 4, h, col::tilt);
    TextWrap(s, F_BODY, 13, kAsideX + 14, y + 10, kAsideW - 26, col::fg, 1.45f);
}

int Gcd(int a, int b) { return b ? Gcd(b, a % b) : a; }

void AspectPreviewAt(float bx, float by, float bw, float bh) {
    FillRound(bx, by, bw, bh, 6, col::hill);
    std::string a = Settings_Get("display.aspect");
    float ar = a == "4:3" ? 4.f / 3 : a == "native" ? (float)M.deskW / M.deskH : 16.f / 9;
    float pw = std::min(bw - 4, (bh - 4) * ar), ph = std::min(bh - 4, pw / ar);
    float px = bx + (bw - pw) / 2, py = by + (bh - ph) / 2;
    Gdiplus::LinearGradientBrush lg(Gdiplus::PointF(0, py), Gdiplus::PointF(0, py + ph * 1.3f), col::skyMid, col::glow);
    g.g->FillRectangle(&lg, px, py, pw, ph);
    float tw = pw * 0.44f;
    Truck(px + (pw - tw) / 2, py + (ph - tw * 140 / 230) / 2, tw, tw * 140 / 230);
    StrokeRound(bx, by, bw, bh, 6, Alpha(col::boost, 0.55f), 2);
    wchar_t tag[64];
    if (a == "4:3") swprintf(tag, 64, L"4:3 \u00B7 640\u00D7480 look");
    else if (a == "native") swprintf(tag, 64, L"window \u00B7 %d:%d here", M.deskW / std::max(1, Gcd(M.deskW, M.deskH)), M.deskH / std::max(1, Gcd(M.deskW, M.deskH)));
    else swprintf(tag, 64, L"16:9 \u00B7 Wii widescreen");
    Text(tag, F_MONO, 12, bx + bw - 10, by + bh - 20, col::fg, RIGHT);
}

void AspectPreview(float y) {
    if (g_compact) return;
    AsideTitle(L"Preview", y);
    AspectPreviewAt(kAsideX, y + 26, kAsideW, 178);
}

void PageFiles() {
    const State& s = A.st;
    float cy;
    {
        int idx = Row(L"Disc folder", L"", nullptr, 36, &cy);
        std::wstring p = s.haveDump ? Ellipsize(ui::W(s.dump.path), F_MONO, 12.5f, 240) : L"(none chosen yet)";
        Text(p, F_MONO, 12.5f, kCtlX, cy + 10, s.haveDump ? col::fg : col::dim);
        float bw = TextWidth(L"CHANGE\u2026", F_DISPLAY, 17, 0.12f) + 52;
        g.focusCount--;  // the button shares the row's focus slot
        if (Button2(L"Change\u2026", kMainX + kMainW - bw, cy - 4) || (Focused(idx) && g.in.accept && !g.consumed)) {
            g.consumed = true;
            Go(DISC);
        }
    }
    {
        int idx = Row(L"Game data folder", L"The unpacked disc, enhanced files and texture packs.", nullptr, 36, &cy);
        std::wstring p = Ellipsize(ui::W(Settings_DataDir()), F_MONO, 12.5f, 240);
        Text(p, F_MONO, 12.5f, kCtlX, cy + 10, col::fg);
        float bw = TextWidth(L"CHANGE…", F_DISPLAY, 17, 0.12f) + 52;
        g.focusCount--;  // the button shares the row's focus slot
        if (Button2(L"Change…", kMainX + kMainW - bw, cy - 4) || (Focused(idx) && g.in.accept && !g.consumed)) {
            g.consumed = true;
            if (OwnPicker()) {
                Browse(true, L"Choose where Nice Crash keeps its game data", Settings_DataDir(),
                       [](const std::string& p) { StartDataMove(p); });
            } else {
                g_afterRender = [] {
                    std::string to = PickFolder(L"Choose where Nice Crash keeps its game data");
                    if (!to.empty()) StartDataMove(to);
                };
            }
        }
    }
    {
        Row(L"Status", L"", nullptr, 50, &cy);
        if (!s.haveDump) Badge(L"No disc", kCtlX, cy, col::warn, false);
        else if (!s.dump.found) Badge(L"Not found", kCtlX, cy, col::bad, false);
        else if (!s.dump.verified) Badge(L"Unknown build", kCtlX, cy, col::bad, false);
        else Badge(L"Verified \u00B7 Wii (" + ui::W(RegionName(s.dump.gameId.empty() ? std::string("REXE01") : s.dump.gameId)) +
                       L"), " + ui::W(s.dump.gameId.empty() ? std::string("REXE01") : s.dump.gameId), kCtlX, cy, col::ok, true);
        std::wstring h = s.dump.sha1.empty() ? ui::W(s.dump.why) : L"main.dol SHA-1 " + ui::W(s.dump.sha1);
        float sz = FitSize(h, F_MONO, 12, kMainW - 192);
        Text(h, F_MONO, sz, kCtlX, cy + 28, col::dim);
    }
    {
        portcfg::Values v;
        portcfg::Read(portcfg::DumpIniPath(), v);
        Row(L"Index", L"", nullptr, 22, &cy);
        std::wstring t = s.imported ? ui::W(v["sets"] + " resource sets, " + v["resources"] + " resources \u00B7 " + v["imported"])
                                    : L"Not indexed yet";
        Text(t, F_BODY, 14, kCtlX, cy + 2, s.imported ? col::fg : col::warn);
    }
    g_rowY += 14;
    float bx = kMainX, bw;
    const int filesBtnFirst = g.focusCount;
    g_rowRects.push_back({g.focusCount, {g_rowY + A.scroll, 44}});
    if (Button2(L"Check again", bx, g_rowY, &bw)) {
        A.st = tasks::Refresh();
        Toast(A.st.dump.verified ? L"Your disc checks out." : L"Your disc didn't check out. See Status.");
    }
    bx += bw + 24;
    if (s.dump.found) g_rowRects.push_back({g.focusCount, {g_rowY + A.scroll, 44}});
    if (Button2(L"Open folder", bx, g_rowY, &bw, s.dump.found)) Reveal(s.dump.path);
    bx += bw + 24;
    if (s.dump.verified) g_rowRects.push_back({g.focusCount, {g_rowY + A.scroll, 44}});
    if (Button2(L"Index again", bx, g_rowY, &bw, s.dump.verified)) StartChecklist(false);
    SideNav(filesBtnFirst, g.focusCount - 1);
    g_rowY += 48;

    SubHead(L"Save backups");
    {
        std::string& asked = g_restoreAsked;  // the backup whose Restore was pressed once
        double& askedUntil = g_restoreAskedUntil;
        double now = GetTickCount64() / 1000.0;
        if (now > askedUntil) asked.clear();
        // The save now and each backup, compared (read again every 2 s: the game may be saving meanwhile).
        struct Seen {
            std::vector<std::string> list;
            std::string current;            // the save's own last-write time, as a backup would be named; "" = none
            std::map<std::string, int> how;  // 1 same as the save now, 2 damaged
            double at = -10;
        };
        static Seen seen;
        if (now - seen.at > 2) {
            seen = Seen();
            seen.at = now;
            seen.list = savebackup::List();
            savebackup::Files cur, b;
            std::string when;
            static bool reported = false;
            if (savebackup::LoadCurrent(cur, when, reported) && savebackup::HasSave(cur)) seen.current = when;
            for (const std::string& n : seen.list)
                if (savebackup::Load(savebackup::Dir() + "\\" + n, b))
                    seen.how[n] = savebackup::Damaged(b) ? 2 : !seen.current.empty() && b == cur ? 1 : 0;
        }
        const std::vector<std::string>& list = seen.list;
        // "2026-12-08_17-45-12" -> "2026-12-08  17:45:12"
        auto shown = [](const std::string& n) {
            return n.size() < 19 ? n : n.substr(0, 10) + "  " + n.substr(11, 2) + ":" + n.substr(14, 2) + ":" + n.substr(17, 2);
        };
        g_rowY += 10;
        Text(seen.current.empty() ? L"You have no save yet." : L"Your save now: saved " + ui::W(shown(seen.current)), F_BODY_SEMI, 14,
             kMainX, g_rowY, col::fg);
        g_rowY += 30;
        if (list.empty()) {
            Text(L"None yet. The game makes one when it starts, if your save has changed.", F_BODY, 14, kMainX, g_rowY, col::dim);
            g_rowY += 24;
        }
        for (const std::string& n : list) {
            Text(L"Saved " + ui::W(shown(n)), F_MONO, 12.5f, kMainX, g_rowY + 2, col::fg);
            const int how = seen.how.count(n) ? seen.how[n] : 0;
            const std::string base = n.substr(0, 19);
            Text(how == 2 ? L"damaged: can't be restored"
                 : how == 1 ? L"the same as your save now"
                 : seen.current.empty() ? L""
                 : base > seen.current ? L"newer than your save" : L"older than your save",
                 F_BODY, 13, kMainX + 250, g_rowY + 2, how == 2 ? col::bad : col::dim);
            bool sure = asked == n;
            if (how != 2 && how != 1) g_rowRects.push_back({g.focusCount, {g_rowY + A.scroll, 28}});
            if (how != 2 && how != 1 &&
                Link(sure ? L"Replace my save with this one?" : L"Restore", kMainX + kMainW, g_rowY - 1, 14,
                     sure ? col::warn : col::tilt, false, nullptr, RIGHT)) {
                std::string err;
                const update::Hold hold;
                if (!hold) {
                    Toast(L"The new version is being put in place. One moment.");
                } else if (tasks::GameRunning()) {
                    Toast(L"Close the game first.");
                } else if (!sure) {
                    asked = n;
                    askedUntil = now + 6;
                } else {
                    asked.clear();
                    Toast(savebackup::Restore(n, err) ? L"Restored. The save you had is in the list too." : ui::W(err));
                    seen.at = -10;
                }
            }
            g_rowY += 28;
            if (sure) {  // before the second press: what happens to the save there is now
                Text(seen.current.empty() ? L"You have no save now: this one becomes your save."
                                          : L"Your save from " + ui::W(shown(seen.current)) + L" is kept as a backup first.",
                     F_BODY, 13, kMainX + 20, g_rowY - 4, col::warn);
                g_rowY += 24;
            }
        }
        g_rowY += 8;
        if (!list.empty()) g_rowRects.push_back({g.focusCount, {g_rowY + A.scroll, 44}});
        if (Button2(L"Open backups", kMainX, g_rowY, nullptr, !list.empty())) Reveal(savebackup::Dir());
        g_rowY += 48;
    }

    EndRows();
    if (!g_compact) {
        float ay = kTop;
        AsideTitle(L"Your disc", ay);
        TextWrap(L"Nice Crash plays from your own Wii disc dump. It's only read, never changed. A disc image is unpacked "
                 L"once into the game data folder; extracted files stay where you put them.",
                 F_BODY, 13, kAsideX, ay + 26, kAsideW, col::dim, 1.5f);
    }
}

// The launcher's own theme: the same row on Display and on Builds, one setting (launcher.theme), so each shows what
// the other chose.
void ThemeRow() {
    SegRow(L"Launcher theme", "launcher.theme", {{"dark", L"Dark"}, {"light", L"Light"}, {"auto", L"Auto"}},
           L"Applies straight away. Auto follows Windows' light or dark setting.");
}

void PageDisplay() {
    LoadModes();
    if (g_compact) {  // no side column: the preview goes above the rows
        AspectPreviewAt(kMainX, g_rowY + 8, 256, 144);
        TextWrap(L"Black bars fill whatever the picture doesn't cover. You can change these during a race too: press Tab "
                 L"or Esc, or hold Start on a controller or + on a Wii Remote.",
                 F_BODY, 13, kMainX + 280, g_rowY + 30, kMainW - 280, col::dim, 1.45f);
        g_rowY += 164;
        Line(kMainX, g_rowY, kMainX + kMainW, g_rowY, Alpha(col::boost, 0.2f), 1);
    }
    std::string mode = Settings_Get("display.window_mode");
    SegRow(L"Window mode", "display.window_mode",
           {{"windowed", L"Windowed"}, {"borderless", L"Borderless"}, {"fullscreen", L"Fullscreen"}},
           mode == "borderless"   ? L"Borderless uses the desktop's size, and switching to another window is smooth."
           : mode == "fullscreen" ? L"Fullscreen uses the desktop's size too. A little less delay and G-Sync, but the screen "
                                    L"can blink when you switch windows."
                                  : L"");
    // The game reads only the window's size (display.window_width / _height; sdk/hostcfg.cpp): Borderless and
    // Fullscreen always use the desktop's size, so the size row is for Windowed only. Sizes as the in-game menu's.
    if (mode == "windowed") {
        static const int sizes[][2] = {{1280, 720}, {1600, 900}, {1920, 1080}, {2560, 1440}, {3840, 2160}};
        const int cw = Settings_GetInt("display.window_width"), ch = Settings_GetInt("display.window_height");
        std::vector<std::wstring> labels;
        int sel = -1;
        for (int i = 0; i < 5; i++) {
            labels.push_back(std::to_wstring(sizes[i][0]) + L" \u00D7 " + std::to_wstring(sizes[i][1]));
            if (sizes[i][0] == cw && sizes[i][1] == ch) sel = i;
        }
        if (sel < 0) {  // resized by hand in the game: shown as it is
            labels.push_back(std::to_wstring(cw) + L" \u00D7 " + std::to_wstring(ch));
            sel = 5;
        }
        float cy;
        int idx = Row(L"Window size", L"The size the game's window opens at. Takes effect the next time the game starts.", nullptr, 36, &cy);
        const int was = sel;
        if (Picker(labels, &sel, kCtlX, cy, 300, idx) && sel != was && sel < 5) {
            Settings_SetInt("display.window_width", sizes[sel][0]);
            Settings_SetInt("display.window_height", sizes[sel][1]);
        }
    }
    std::string a = Settings_Get("display.aspect");
    if (a == "native") Settings_Set("display.aspect", (a = "16:9").c_str());  // the same picture in the game
    // "Match window" (native) is drawn as 16:9 by the game (sdk/hostcfg.cpp): not offered until it does more.
    SegRow(L"Aspect ratio", "display.aspect", {{"4:3", L"4:3 Retail"}, {"16:9", L"16:9 Widescreen"}},
           a == "4:3" ? L"4:3 is how the game looks on a standard TV. Takes effect the next time the game starts."
                      : L"16:9 uses the game's own widescreen mode. Takes effect the next time the game starts.");
    ToggleRow(L"V-sync", "display.vsync");
    // display.vsync_lock (sdk/vi.cpp VLockStart), the in-game menu's choices (sdk/menu.cpp, Display tab). When the lock
    // takes hold at the start, the monitor's mode sets the retraces' rate (60, 120 or 240 Hz: 60; 59.94 and its
    // multiples: 59.94) and display.frame_rate is not used; when it doesn't (off, auto, which is off on every PC for
    // now, V-sync off, a 144 Hz monitor), Frame rate decides. Frame rate's hint says so while the lock may take hold.
    const std::string lock = Settings_Get("display.vsync_lock");
    const bool lockOff = lock == "off" || lock == "0", lockOn = lock == "on" || lock == "1";
    SegRow(L"V-sync lock", "display.vsync_lock", {{"auto", L"Auto"}, {"on", L"On"}, {"off", L"Off"}},
           lockOff ? L"As before 0.6.2: the Frame rate setting below decides."
           : lockOn ? L"With V-sync on, frames follow the monitor: it helps some PCs and makes others less smooth."
                    : L"For now the same as Off: on some PCs we tested it made the picture less even.");
    const bool locking = Settings_GetInt("display.vsync") != 0 && lockOn;
    SegRow(L"Frame rate", "display.frame_rate", {{"59.94", L"59.94 Hz (Wii)"}, {"60", L"60 Hz"}},
           locking ? L"The V-sync lock uses the monitor's rate instead, when it can (60 or 59.94 Hz)."
                   : L"The game runs one step per TV frame, so it can't go faster without speeding up the race.");
    if (M.monitors.size() > 1) {
        std::vector<std::string> mv;
        for (size_t i = 0; i < M.monitors.size(); i++) mv.push_back(std::to_string(i));
        PickerRow(L"Monitor", "display.monitor", mv, M.monitors);
    }
    SegRow(L"Home animation", "display.background_animation", {{"auto", L"Auto"}, {"on", L"On"}, {"off", L"Off"}},
           L"The truck run and the turning stars on Home. Auto follows Windows' animation setting.");
    ThemeRow();
    SegRow(L"Button prompts", "display.button_prompts", {{"auto", L"Your buttons"}, {"wii", L"Wii buttons"}},
           Settings_Get("display.button_prompts") == std::string("wii")
               ? L"The game's prompts show the Wii Remote's buttons, as in the original (\"Press 2 to Start\")."
               : L"The game's prompts (\"Press 2 to Start\", OK, Back) show the key or controller button you use for it, "
                 L"for the keyboard or the controller you used last.");
    EndRows();
    if (!g_compact) {
        AspectPreview(kTop);
        float ny = kTop + 26 + 178 + 12;
        ny += TextWrap(L"Black bars fill whatever the picture doesn't cover. Menus and the HUD follow the same shape.", F_BODY, 13,
                       kAsideX, ny, kAsideW, col::dim, 1.5f) + 14;
        Note(L"You can change these during a race too: press Tab or Esc, or hold Start on a controller or + on a Wii Remote.", ny, true);
    }
}

void PageGraphics() {
    {
        float cy;
        int cur = preset::Current(), sel = cur;
        // Auto (the default) says what it comes to on this PC; it is the game that settles it, by the same rule.
        int idx = Row(L"Preset",
                      cur == preset::AUTO ? AutoPickLine() + L". Sets the five rows below together."
                                          : std::wstring(L"Sets the five rows below together. Auto, the default, picks one for this PC."),
                      nullptr, 34, &cy);
        std::vector<std::wstring> labels;
        for (int p = 0; p < preset::COUNT; p++) labels.push_back(PresetName(p));
        if (cur == preset::CUSTOM) labels.push_back(L"Custom");
        if (Seg(labels, &sel, kCtlX, cy, idx)) preset::Apply(sel);
    }
    SegRow(L"Internal resolution", "graphics.internal_scale",
           {{"1", L"1\u00D7"}, {"1.5", L"1.5\u00D7"}, {"2", L"2\u00D7"}, {"3", L"3\u00D7"}, {"4", L"4\u00D7"}, {"window", L"Window"}, {"auto", L"Auto"}},
           L"How sharp the 3D is drawn. 1× is the Wii's own 640×480. Auto: Window, or 1.5× on Intel's built-in graphics.");
    SegRow(L"Anti-aliasing", "graphics.msaa", {{"0", L"Off"}, {"2", L"2\u00D7"}, {"4", L"4\u00D7"}, {"8", L"8\u00D7"}},
           L"Smooths jagged edges. Higher costs more GPU time.");
    SegRow(L"Texture filtering", "graphics.texture_filter",
           {{"auto", L"Auto"}, {"game", L"Game"}, {"bilinear", L"Bilinear"}, {"trilinear", L"Trilinear"}, {"aniso4", L"4\u00D7"}, {"aniso16", L"16\u00D7"}},
           L"4\u00D7 and 16\u00D7 (anisotropic) keep the ground ahead sharp. Auto: 4\u00D7 on Intel's built-in graphics, else 16\u00D7.");
    SegRow(L"Menu and HUD art", "graphics.ui_filter", {{"game", L"Game"}, {"smooth", L"Smooth"}, {"sharp", L"Sharp"}},
           L"Menus, HUD and text upscaled live for big windows. Sharp keeps text and outlines crisp.");
    ToggleRow(L"Sharpen videos", "graphics.video_sharpen",
              L"The intro and other videos sharpened and scaled up smoothly, live (no waiting).");
    ToggleRow(L"Show FPS", "graphics.show_fps", L"New pictures per second, in the top left corner of the game.");
    ToggleRow(L"Drawing thread", "graphics.draw_thread",
              L"Draws on one more processor thread: smoother on busy courses, most of all on built-in graphics. Needs 4 or more threads. Turn it off if anything looks wrong.");
    // "Enhance my game" (ENHANCE_MY_GAME_2026-11-15.md): the player's own intro video is upscaled on this PC into
    // the cache (tasks::StartEnhance; menus, HUD and truck textures come later), never touching the originals.
    SubHead(L"Enhance my game");
    {
        bool have = tasks::HaveEnhancedVideo();
        float cy;
        std::wstring help = have ? L"Enhanced on this PC (" + tasks::FormatBytes(tasks::EnhancedBytes()) +
                                       L")."
                                 : L"Sharpens your own intro on this PC with AI (see AI model below for the time). Your files are never changed.";
        const int enhIdx = Row(L"Intro video", help, nullptr, 48, &cy);
        const auto enhRect = g_rowRects.empty() ? std::pair<float, float>{} : g_rowRects.back().second;
        g.focusCount--;  // the button shares the row's focus slot
        float bw = TextWidth(have ? L"ENHANCE AGAIN" : L"ENHANCE…", F_DISPLAY, 17, 0.12f) + 52;
        if (Button2(have ? L"Enhance again" : L"Enhance…", kMainX + kMainW - bw, cy)) {
            tasks::StartEnhance();
            Go(FIRSTRUN);
        }
        if (have) {
            const int rmIdx = g.focusCount;
            g_rowRects.push_back({rmIdx, enhRect});
            float rw = TextWidth(L"REMOVE", F_DISPLAY, 17, 0.12f) + 52;
            if (Button2(L"Remove", kMainX + kMainW - bw - 16 - rw, cy)) tasks::RemoveEnhanced();
            SideNav(enhIdx, rmIdx);
        }
    }
    {
        // Menus, HUD and fonts: a texture pack of the player's own menu art, AI-upscaled (tasks::StartEnhanceUi).
        bool have = tasks::HaveEnhancedUi();
        float cy;
        std::wstring help = have ? L"Enhanced on this PC (" + tasks::FormatBytes(tasks::EnhancedUiBytes()) +
                                       L"). Used when enhanced files are on."
                                 : L"Upscales the menu, HUD and font art with AI on this PC (a few minutes).";
        const int enhIdx = Row(L"Menus and HUD", help, nullptr, 48, &cy);
        const auto enhRect = g_rowRects.empty() ? std::pair<float, float>{} : g_rowRects.back().second;
        g.focusCount--;  // the button shares the row's focus slot
        float bw = TextWidth(have ? L"ENHANCE AGAIN" : L"ENHANCE…", F_DISPLAY, 17, 0.12f) + 52;
        if (Button2(have ? L"Enhance again" : L"Enhance…", kMainX + kMainW - bw, cy)) {
            tasks::StartEnhanceUi();
            Go(FIRSTRUN);
        }
        if (have) {
            const int rmIdx = g.focusCount;
            g_rowRects.push_back({rmIdx, enhRect});
            float rw = TextWidth(L"REMOVE", F_DISPLAY, 17, 0.12f) + 52;
            if (Button2(L"Remove", kMainX + kMainW - bw - 16 - rw, cy)) tasks::RemoveEnhancedUi();
            SideNav(enhIdx, rmIdx);
        }
    }
    SegRow(L"AI model", "graphics.upscale_model", {{"realesrgan", L"Best quality"}, {"fast", L"Fast"}},
           L"Real-ESRGAN, on your graphics card. Best quality takes about an hour for the intro on a fast card; Fast "
           L"about 20 minutes and looks a little softer.");
    SegRow(L"Upscale", "graphics.upscale_scale", {{"2", L"2×"}, {"4", L"4×"}},
           L"Applies the next time you enhance. 4× takes longer and uses more disk space.");
    ToggleRow(L"Use enhanced files", "graphics.enhanced_assets",
              L"Use the enhanced intro video and your texture packs when present. Takes effect the next time the "
              L"game starts.");
    EndRows();
    if (!g_compact) {
        AsideTitle(L"Graphics", kTop);
        TextWrap(L"These change how the picture is drawn, never how the game plays. Rows marked Next start apply when "
                 L"the game starts again.",
                 F_BODY, 13, kAsideX, kTop + 26, kAsideW, col::dim, 1.5f);
    }
}

// Output device: the saved value is matched the way the game matches it (AudioDev_Find), so a name cut short by an
// older version still shows its device, and one that isn't connected shows as itself, not as "System default".
void AudioDeviceRow() {
    std::vector<std::string> values = M.audioValues;
    std::vector<std::wstring> labels = M.audioLabels;
    std::string v = Settings_Get("audio.device");
    int f = AudioDev_Find(M.audioDevs, v);
    int sel = f >= 0 ? f + 1 : 0;
    std::wstring help;
    if (f < 0 && !v.empty() && v != "default") {
        bool amb = AudioDev_Ambiguous(M.audioDevs, v);
        values.push_back(v);
        labels.push_back(W(v) + (amb ? L" (old setting, several devices: choose one)" : L" (not found: plays on System default)"));
        sel = (int)values.size() - 1;
        help = amb ? L"An older version saved this name cut short, and several devices share it. Choose your device again; "
                     L"until then the game uses the system default."
                   : L"This device isn't connected, so the game plays through the system default.";
    }
    // Which output the game will use: shown under the row, and what Test sound plays on.
    int play = AudioDev_GameChoice(M.audioDevs, v, M.audioWine);
    std::wstring on = play >= 0 ? W(M.audioDevs[play].name)
                                : (M.audioPref >= 0 ? W(M.audioDevs[M.audioPref].name) : std::wstring(L"the system's choice"));
    if (help.empty()) {
        if (play < 0 && M.audioNoServer)
            help = L"Plays on " + on + L". Wine can't reach the system's sound settings here, so this may not be your TV: "
                   L"press Test sound, and if it's silent choose your TV's entry.";
        else if (play >= 0 && f < 0)
            help = L"Plays on " + on + L", your screen's own sound (Wine can't reach the system's sound settings here).";
        else
            help = L"Plays on " + on + L".";
    }
    float cy;
    int idx = Row(L"Output device", help, "audio.device", 36, &cy);
    int was = sel;
    if (Picker(labels, &sel, kCtlX, cy, 300, idx) && sel != was && sel < (int)values.size())
        Settings_Set("audio.device", values[sel].c_str());
    g_rowY += 12;
    float bw;
    g_rowRects.push_back({g.focusCount, {g_rowY + A.scroll, 44}});
    if (Button2(L"Test sound", kCtlX, g_rowY, &bw)) {
        float vol = std::max(0, std::min(100, atoi(Settings_Get("audio.master")))) / 100.0f;
        if (vol <= 0) vol = 0.8f;
        bool ok = AudioDev_PlayTone(play >= 0 ? M.audioDevs[play].id : WAVE_MAPPER, vol);
        Toast(ok ? L"Playing a chime on " + on + L". Silent? Choose another output and test again."
                 : L"That output wouldn't open. Choose another one.");
    }
    g_rowY += 60;
}

// Custom music (tasks::ScanMusic): looked at again every few seconds while the page is open, on a worker thread, so
// songs dropped into the folder show up here as they land.
struct MusicState {
    std::mutex mu;
    tasks::MusicInfo info;
    bool have = false;
    std::atomic<bool> busy{false};
    ULONGLONG next = 0;
} g_music;

void RefreshMusic(bool now) {
    if (g_music.busy || (!now && GetTickCount64() < g_music.next)) return;
    g_music.busy = true;
    g_music.next = GetTickCount64() + 3000;
    std::thread([] {
        tasks::MusicInfo m = tasks::ScanMusic();
        {
            std::lock_guard<std::mutex> l(g_music.mu);
            g_music.info = m;
            g_music.have = true;
        }
        g_music.busy = false;
    }).detach();
}

std::wstring MusicFolderShown(const std::string& f) {
    std::wstring p = ui::W(f);
    if (const char* home = getenv("USERPROFILE")) {
        std::wstring h = ui::W(home) + L"\\";
        if (p.size() > h.size() && !_wcsnicmp(p.c_str(), h.c_str(), h.size())) p = p.substr(h.size());
    }
    return p;
}

// The Audio page's side column (or, on a small screen, a part of the page under the rows): the custom music
// folder, how many songs the game will find, and what won't play. Returns the y under it.
float MusicAside(float x, float y, float w) {
    RefreshMusic(false);
    tasks::MusicInfo m;
    bool have;
    {
        std::lock_guard<std::mutex> l(g_music.mu);
        m = g_music.info;
        have = g_music.have;
    }
    const std::wstring where = MusicFolderShown(m.folder.empty() ? tasks::MusicFolder() : m.folder);
    std::wstring help;
    if (!have) help = L"Looking at " + where + L"\u2026";
    else if (!m.exists && m.isDefault)
        help = L"Put MP3s in " + where + L", then pick them in the game under Options > Sound Options > SD Card. The "
               L"folder is made when you open it.";
    else if (!m.exists) help = L"Your music folder isn't there: " + where + L".";
    else if (m.songs == 0)
        help = L"No songs yet in " + where + L". Put MP3s there, then pick them in the game under Options > Sound Options > SD Card.";
    else {
        // The game lists MP3s it can't play too (under 16 kHz, or not really MP3s): those aren't "ready", and the
        // "Won't play" line under the button names them.
        const int ready = std::max(0, m.songs - m.lowRate - m.notReally);
        help = (ready == m.songs ? std::to_wstring(m.songs) + (m.songs == 1 ? L" song" : L" songs")
                                 : std::to_wstring(ready) + L" of " + std::to_wstring(m.songs) + L" songs") +
               L" ready in " + where +
               (m.exciteTruck ? L"\\EXCITE TRUCK" : L"") + L".";
        if (m.tooMany) help += L" The game takes the first 100.";
        else help += L" Pick them under Options > Sound Options > SD Card.";
    }
    const int bad = m.notMp3 + m.lowRate + m.notReally;
    std::wstring warn;
    if (have && bad) {
        std::wstring why;
        auto add = [&](int n, const wchar_t* one, const wchar_t* many) {
            if (n) why += (why.empty() ? L"" : L", ") + std::to_wstring(n) + (n == 1 ? one : many);
        };
        add(m.notMp3, L" isn't an MP3", L" aren't MP3s");
        add(m.lowRate, L" is an MP3 under 16 kHz", L" are MP3s under 16 kHz");
        add(m.notReally, L" is named .mp3 but isn't one", L" are named .mp3 but aren't");
        std::wstring names;
        for (auto& e : m.examples) names += (names.empty() ? L"" : L", ") + ui::W(e);
        if (bad > (int)m.examples.size()) names += L"\u2026";
        warn = L"Won't play: " + why + L" (" + names + L").";
    }
    if (!g_compact) {
        AsideTitle(L"Custom music", y);
        y += 26;
    }
    y += TextWrap(help, F_BODY, 13, x, y, w, col::dim, 1.5f) + 14;
    if (g_compact) g_rowRects.push_back({g.focusCount, {y + A.scroll, 44}});
    if (Button2(L"Open music folder", x, y)) {
        std::string err;
        if (!tasks::OpenMusicFolder(err)) Toast(ui::W(err));
        RefreshMusic(true);
    }
    y += 44 + 16;
    if (!warn.empty()) y += TextWrap(warn, F_BODY, 13, x, y, w, col::warn, 1.5f) + 14;
    return y;
}

// Sound cues (launcher.ui_sounds): only when asked for; never while the game runs, in a picture or out of sight; muted
// when the game would be (audio.mute_unfocused); at the game's master volume, on the output the game uses.
void UiCue(uisound::Cue c) {
    if (g_uiShot || !Settings_GetInt("launcher.ui_sounds") || A.gameRunning || tasks::GameRunning()) return;
    if (!A.hwnd || !IsWindowVisible(A.hwnd) || IsIconic(A.hwnd)) return;
    if (Settings_GetInt("audio.mute_unfocused") && GetForegroundWindow() != A.hwnd) return;
    const int master = Settings_GetInt("audio.master");
    if (master <= 0) return;
    LoadModes();
    const int play = AudioDev_GameChoice(M.audioDevs, Settings_Get("audio.device"), M.audioWine);
    uisound::Play(c, play >= 0 ? M.audioDevs[play].id : WAVE_MAPPER, master / 100.f);
}

void PageAudio() {
    LoadModes();
    SliderRow(L"Master volume", "audio.master", 0, 100, 5, L"%", L"The final level of everything the game plays.");
    // Wii Remote speaker (audio.remote_speaker) isn't offered: the game doesn't play the remote's sounds at all yet
    // (sdk/ax.cpp: AXRmtGetSamples has none), so neither choice changed anything.
    ToggleRow(L"Mute in background", "audio.mute_unfocused", L"Silence the game while another window has focus.");
    ToggleRow(L"Launcher sound cues", "launcher.ui_sounds",
              L"Soft ticks as you move through this launcher, at the master volume. Silent while the game runs.");
    AudioDeviceRow();
    if (g_compact) {  // no side column: the music folder goes under the rows
        SubHead(L"Custom music");
        g_rowY = MusicAside(kMainX, g_rowY + 10, kMainW);
    }
    EndRows();
    if (!g_compact) {
        AsideTitle(L"Audio", kTop);
        TextWrap(L"Music and effects have their own volumes in the game, under Options.", F_BODY, 13, kAsideX, kTop + 26, kAsideW,
                 col::dim, 1.5f);
        MusicAside(kAsideX, kTop + 100, kAsideW);
    }
}

// Remapping: while g_cap.on, the next key (WM_KEYDOWN) or pad button (PollPad) goes to the button row that asked.
struct Capture {
    bool on = false, pad = false;
    int action = 0;
    double until = 0;
} g_cap;
int g_bindCol = 0;  // the column the keyboard / pad focus is in: 0 keyboard, 1 pad

void BindButton(unsigned code) {
    // Its checks read both columns: from a good read, so a view still holding the defaults after a failed first read
    // (the pad's A on Accelerate) can't let Accelerate lose its last button, or write defaults over the player's.
    Settings_PrepareEdit();
    const bool pad = g_cap.pad;
    const int a = g_cap.action;
    if (!bind::Fits(pad, a, code)) {
        Toast(pad ? L"Start can't do that: holding it opens the menu. Press another button."
                  : L"That key is taken by Windows or Nice Crash. Press another one.");
        return;  // keep waiting
    }
    g_cap.on = false;
    std::vector<std::vector<unsigned>> all = bind::Load(pad, Settings_Get);
    std::vector<std::vector<unsigned>> was = all;
    bind::Assign(pad, all, a, code);
    // Its button taken by an action that had none to give back: Accelerate / OK would have none (as ClearBinding).
    if (all[bind::GAS].empty() && bind::Load(!pad, Settings_Get)[bind::GAS].empty()) {
        Toast(L"Accelerate, OK needs a button, on the keyboard or the pad. Pick another first.");
        return;
    }
    std::wstring others;
    for (int i = 0; i < bind::COUNT; i++) {
        if (all[i] == was[i]) continue;
        Settings_Set(bind::SettingKey(pad, i).c_str(), bind::Join(pad, all[i]).c_str());
        if (i != a) others += (others.empty() ? L"" : L"; ") + std::wstring(bind::Of(i).label) + L" is now " + bind::Label(pad, all[i]);
    }
    if (!others.empty()) Toast(others + L".");
}

// "None": the box lets go of everything it had. Accelerate / OK must stay on at least one of the two, or the menus
// can't be used (the Nice Crash menu on Esc and holding Start would still open, but nothing else would OK).
bool ClearBinding(bool pad, int a) {
    Settings_PrepareEdit();  // as BindButton: check the other column against a good read
    if (a == bind::GAS) {
        const bool otherHas = !bind::Load(!pad, Settings_Get)[a].empty();
        if (!otherHas) {
            Toast(L"Accelerate, OK needs a button, on the keyboard or the pad. Pick another first.");
            return false;
        }
    }
    if (bind::Load(pad, Settings_Get)[a].empty()) return true;
    Settings_Set(bind::SettingKey(pad, a).c_str(), "none");
    return true;
}

void BindRow(int a) {
    float cy;
    const bool fixed = bind::Of(a).fixedPad != nullptr;
    int idx = Row(bind::Of(a).label, L"", nullptr, 36, &cy);
    const float w = 184, gap = 16, h = 36;
    if (Focused(idx) && !g.consumed && !g_cap.on) {
        if (g.in.left) g_bindCol = 0;
        if (g.in.right) g_bindCol = 1;
        if (g.in.left || g.in.right) g.consumed = true;
    }
    for (int c = 0; c < 2; c++) {
        const bool pad = c == 1, lock = pad && fixed;
        float x = kCtlX + c * (w + gap);
        // The rows scroll under the title and the footer: only their visible part takes clicks.
        bool inside = g.my >= kTop && g.my < kBottom;
        bool hov = inside && Hover(x, cy, w, h);
        bool sel = Focused(idx) && g.focusVisible && g_bindCol == c;
        bool waiting = g_cap.on && g_cap.action == a && g_cap.pad == pad;
        std::wstring s = waiting ? (pad ? L"Press a button\u2026" : (g_padLast ? L"Press a key\u2026 (B cancels)" : L"Press a key\u2026"))
                         : lock  ? std::wstring(bind::Of(a).fixedPad)
                                 : bind::Label(pad, bind::Load(pad, Settings_Get)[a]);
        const bool empty = !waiting && !lock && bind::Load(pad, Settings_Get)[a].empty();
        if (!lock) {
            FillRound(x, cy, w, h, 4, Alpha(col::hill, 0.6f));
            StrokeRound(x, cy, w, h, 4, waiting ? col::boost : hov ? Alpha(col::gold, 0.6f) : col::faint, waiting ? 2.f : 1.f);
        }
        float size = FitSize(s, F_BODY_SEMI, 14, w - 56);
        Text(s, F_BODY_SEMI, size, x + w / 2, cy + h / 2 - size * 0.6f, waiting ? col::goldTxt : lock || empty ? col::dim : col::fg, CENTER);
        // The little x at the right end of a box that has buttons sets it to None; so does a right click, or X on a pad.
        const float xx = x + w - 28;
        bool onX = false;
        if (!lock && !waiting && !empty && !g_cap.on) {
            onX = inside && Hover(xx, cy, 28, h);
            const Color xc = onX ? col::fg : col::dim;
            Line(xx + 9, cy + h / 2 - 5, xx + 19, cy + h / 2 + 5, xc, 1.6f);
            Line(xx + 19, cy + h / 2 - 5, xx + 9, cy + h / 2 + 5, xc, 1.6f);
            if (!g.consumed && inside && Clicked(xx, cy, 28, h)) {
                g.consumed = true;
                ClearBinding(pad, a);
                continue;
            }
        }
        if (!lock && !g.consumed && !g_cap.on && ((inside && g.in.rclick && Hover(x, cy, w, h)) || (g.in.reset && Focused(idx) && g_bindCol == c))) {
            g.consumed = true;
            ClearBinding(pad, a);
            continue;
        }
        if (sel) StrokeRound(x - 3, cy - 3, w + 6, h + 6, 6, col::tilt, 2);
        bool go = !g.consumed && !g_cap.on && !onX &&
                  ((inside && Clicked(x, cy, w, h)) || (Focused(idx) && g.in.accept && g_bindCol == c));
        if (go) {
            g.consumed = true;
            g_bindCol = c;
            if (!lock) {
                g_cap.on = true;
                g_cap.pad = pad;
                g_cap.action = a;
                g_cap.until = Now() + 8;
            }
        }
    }
}

// Settings > Controls' Wii Remote part: what Windows has (wiistatus.cpp looks every 3 s while this page is up), the
// tilt and level choices the game reads (sdk/input.cpp), and how the buttons fall for the sideways hold.
// "Pair a Wii Remote" (wiipairui.h), behind NICECRASH_WIIPAIR for now:
// the button, then where the pairing is, then how it ended. All words are drafts.
void WiiPairRow() {
    const WiiPairView v = wiipair_view();
    std::wstring line, help;
    if (v.running) {
        switch (v.stage) {
            case 1:  // cleaning
            case 2:  // searching
                line = L"Searching\u2026 (" + std::to_wstring(v.round > 0 ? v.round : 1) + L" of 3)";
                help = L"Open the battery cover and press the small red Sync button. The four lights blink while it looks for the PC.";
                break;
            case 3:
                line = L"Found a Wii Remote. Pairing\u2026";
                break;
            default:
                line = L"Paired. Setting it up\u2026";
                break;
        }
    } else if (v.finished) {
        static const wchar_t* says[][2] = {
            {L"Paired for good", L"Any button wakes it from now on. You may need to sync it to your Wii again to use it there."},
            {L"No Bluetooth", L"This PC has no Bluetooth, or it is switched off. Switch it on in Windows' Bluetooth settings."},
            {L"No Wii Remote answered", L"Press the red Sync button (not 1 and 2) and keep it close to the PC, then try again."},
            {L"It didn't accept the pairing", L"Take a battery out for a few seconds, put it back and try again."},
            {L"That isn't a Wii Remote", L"That's a Wii U Pro Controller or a Balance Board: Nice Crash uses Wii Remotes."},
            {L"Not set up yet", L"Windows paired it but didn't finish setting it up. Press a button on the remote; if it stays dark, pair it again."},
            {L"Bluetooth didn't answer", L"Try again; if it keeps happening, restart the PC."},
            {L"Stopped", L""},
        };
        const int r = v.result >= 0 && v.result < 8 ? v.result : 6;
        line = says[r][0];
        help = says[r][1];
    } else {
        help = L"Pairs it for good, so any button wakes it later. Close Steam, Dolphin and other Wii Remote tools first.";
    }
    float cy;
    int idx = Row(L"Pair", help, nullptr, line.empty() ? 36 : 68, &cy);
    const std::wstring lbl = v.running ? L"Cancel" : L"Pair a Wii Remote";
    float bw = TextWidth(Up(lbl), F_DISPLAY, 17, 0.12f) + 52;
    g.focusCount--;  // the button shares the row's focus slot
    if (Button2(lbl, kCtlX, cy - 4, &bw) || (Focused(idx) && g.in.accept && !g.consumed)) {
        g.consumed = true;
        if (v.running) wiipair_cancel();
        else wiipair_start();
    }
    if (!line.empty()) Text(line, F_BODY, 15, kCtlX, cy + 46, col::fg);
}

// Battery words from the status reply's level byte in the Wii's own steps (wiiproto::BatteryLevel): 4 good, 3 or 2
// half, 1 or 0 or the remote's low flag low. No look while a game is running: the game has the remotes.
void WiiRemoteRows() {
    const bool gameOn = A.gameRunning || tasks::GameRunning();
    if (!gameOn) wiistatus_wanted();
    const std::vector<WiiRemoteSeen> seen = wiistatus_get();
    std::vector<std::wstring> lines;
    std::wstring help;
    if (gameOn) {
        lines.push_back(L"Not checked while the game is running");
    } else if (!wiistatus_looked() && seen.empty()) {
        lines.push_back(L"Looking\u2026");
    } else if (seen.empty() && wiistatus_bar_mode3()) {
        lines.push_back(L"None found");
        help = L"A DolphinBar is in mode 3 (a gamepad). To steer by tilt, press the bar's MODE button until it shows mode 4 "
               L"(or hold HOME on a remote synced to it and press Right). DolphinBar support should work, but is untested.";
    } else if (seen.empty()) {
        lines.push_back(L"None found");
        help = L"Windows' Bluetooth settings ask for a PIN the remote doesn't have. If it was paired before, remove it there "
               L"first. Then open the older window (Settings > "
               L"Bluetooth & devices > Devices > More devices and printer settings > Add a device), press the red Sync "
               L"button under the battery cover, and click Next with the PIN box empty. Close Steam, Dolphin and other "
               L"Wii Remote tools first: they take the remote for themselves.";
    } else {
        bool silent = false;
        // Numbered in the order Windows lists them, which is the order the game takes them in when it starts (its
        // lights then show the number); remotes 2-4 show "none" when there aren't that many.
        for (size_t i = 0; i < seen.size() && i < 4; i++) {
            const WiiRemoteSeen& r = seen[i];
            std::wstring l = L"Remote " + std::to_wstring(i + 1) + L": " + r.name + L", ";
            if (!r.answers) {
                l += L"paired, but not answering";
                silent = true;
            } else {
                const int step = r.battery >= 0 ? wiiproto::BatteryLevel((uint8_t)r.battery) : 4;
                l += L"connected, battery ";
                l += r.low || step <= 1 ? L"low" : step <= 3 ? L"half" : L"good";
            }
            lines.push_back(l);
        }
        for (size_t i = seen.size(); i < 4; i++) lines.push_back(L"Remote " + std::to_wstring(i + 1) + L": none");
        help = silent ? (wiipair_enabled()
                             ? L"Press a button on it to wake it. Still nothing? Check the batteries, or pair it again below."
                             : L"Switched off or out of batteries. Paired in Windows' own window, it won't come back by "
                               L"itself: remove it in Windows (Settings > Bluetooth & devices > Devices), then pair it again "
                               L"as before, with the red Sync button and the PIN box empty. It takes under a minute.")
                      : L"When you finish, hold its Power button: Windows doesn't switch it off.";
    }
    float cy;
    const float lh = 22;
    Row(L"Status", help, nullptr, lh * lines.size(), &cy, false, false);
    for (size_t i = 0; i < lines.size(); i++)
        Text(lines[i], F_BODY, 15, kCtlX, cy + 2 + lh * i, lines[i].size() > 6 && lines[i].compare(lines[i].size() - 6, 6, L": none") == 0 ? col::dim : col::fg);
    if (wiipair_enabled()) WiiPairRow();
}

// ---- The Wii Remote page ----
// The remotes and pairing, a "Try it" area showing what the game makes of the remote's tilt, and its adjustments.
// The tilt is the remote's own, live (wiistatus.h WiiLive), while the page is up and no game runs.
// NICECRASH_WIIMOTE_POSE="<turn degrees, right +>,<lean degrees, back +>,<buttons, e.g. 2+A>" sets a still pose instead
// (pictures of the page).
namespace wiipage {
struct Pose {
    bool have = false;
    float turn = 0, lean = 0;  // degrees: turned right, tipped back (the far edge up)
    std::string buttons;       // "+2+A+", names as on the remote
    int perSec = -1;           // data reports a second (live only)
    bool stale = false;        // the last pose kept through a stall (not a new reading)
};
Pose Get() {
    Pose p;
    const char* e = getenv("NICECRASH_WIIMOTE_POSE");
    if (!e) {
        const WiiLive l = wiistatus_live();
        // Through a stall (the remote quiet for a moment, then on again) the gauge keeps its last pose for up to 5 s
        // rather than giving way to the waiting line: the row changing height moved the rows under it (day one).
        static Pose last;
        static ULONGLONG lastAt = 0;
        const ULONGLONG now = GetTickCount64();
        if (!l.have) {
            if (l.running && last.have && now - lastAt < 5000) {
                Pose held = last;
                held.perSec = l.reportsPerSec;
                held.stale = true;
                return held;
            }
            last = Pose();
            return p;
        }
        p.have = true;
        // The game's own angles: steering from acc.z (2 sin(turn) = -2 acc.z), lean atan2(acc.x, -acc.y).
        p.turn = asinf(std::max(-1.f, std::min(1.f, -l.acc[2]))) * 57.2957795f;
        p.lean = atan2f(l.acc[0], -l.acc[1]) * 57.2957795f;
        // The remote's bits: the first byte's D-pad (0x000F) and +, the second byte's 2 1 B A - HOME.
        static const struct { unsigned bit; const char* name; } bits[] = {{0x0100, "2"}, {0x0200, "1"}, {0x0400, "B"}, {0x0800, "A"},
                                                                          {0x1000, "-"}, {0x8000, "HOME"}, {0x0010, "+"}, {0x000F, "D"}};
        p.buttons = "+";
        for (auto& b : bits)
            if (l.buttons & b.bit) p.buttons += std::string(b.name) + "+";
        p.perSec = l.reportsPerSec;
        last = p;
        lastAt = now;
        return p;
    }
    char b[64] = {};
    p.have = sscanf(e, "%f,%f,%63s", &p.turn, &p.lean, b) >= 2;
    p.buttons = std::string("+") + b + "+";
    return p;
}
float Clamp1f(float x) { return x < -1 ? -1 : x > 1 ? 1 : x; }
// The game's own steering from the remote (build/gamesrc/game/rjoy.cpp, UpdateJoystickInput and
// CalculateSteerResponse): KPAD's acc.z through a dead zone of 0.1 averaged over two samples 0.05 apart; full at
// 2 sin(turn) = 1, a turn of 30 degrees; then physdriver.cpp's dead zone and overshoot (lib/wiiproto.h TruckSteer):
// the truck steers from about 3.7 degrees and fully at about 27.4.
float DeadClamp(float x, float dead) {
    const float k = 1 / (1 - dead);
    return x >= 0 ? std::min(1.5f, std::max(0.f, k * (x - dead))) : std::max(-1.5f, std::min(0.f, k * (x + dead)));
}
// With the page's settings first (lib/wiiproto.h SteerZ), then the sensitivity and invert all controllers share, as
// sdk/input.cpp hands it to the game.
float Steer(float turnDeg) {
    const float lock = (float)Settings_GetInt("controls.wiimote_lock"), dead = Settings_GetInt("controls.wiimote_deadzone") / 10.f;
    float z = wiiproto::SteerZ(-sinf(turnDeg * 3.14159265f / 180), lock < 15 ? 15 : lock > 60 ? 60 : lock, dead,
                               Settings_GetInt("controls.wiimote_invert") != 0);
    z *= std::max(0, std::min(200, Settings_GetInt("controls.tilt_sensitivity"))) / 100.f;
    if (Settings_GetInt("controls.invert_steer")) z = -z;
    const float x = Clamp1f(-2 * z);
    return wiiproto::DeadOver(0.5f * (DeadClamp(x - 0.05f, 0.1f) + DeadClamp(x + 0.05f, 0.1f)), 0.05f, 0.1f);
}
// Lean: angle = -atan2(acc.x, -acc.y), y = Clamp1(-4 angle / 3 pi); + is the nose up (controls.cpp: "Joy Down" is
// pitch_up). A full lean needs 135 degrees; 45 gives a third.
float Lean(float leanDeg) {
    const float a = leanDeg * 3.14159265f / 180;
    return Clamp1f(4 * a / (3 * 3.14159265f));
}
// controls.wiimote_level = held, as the game does it each race (sdk/input.cpp): the angle the remote is held still at
// for half a second once Try it shows it counts as level (at most 45 degrees), then it follows the hold over 8 s
// while 2 is held (at most 60). Picked up again, it starts afresh. 0 with "As on the Wii".
float HeldLevel(const Pose& p) {
    static bool set = false;
    static float level = 0, sum = 0, prev = 0;
    static int still = 0;
    static ULONGLONG at = 0, stillFrom = 0;
    const ULONGLONG now = GetTickCount64();
    const ULONGLONG dt = at ? now - at : 0;
    at = now;
    if (strcmp(Settings_Get("controls.wiimote_level"), "held") != 0) return 0;
    if (!p.have) {
        set = false, level = 0, still = 0;
        return 0;
    }
    if (p.stale) return set ? level : 0;  // a pose kept through a stall teaches nothing (a reviewer's find)
    if (!set) {
        if (still == 0 || fabsf(p.lean - prev) > 5) still = 1, sum = p.lean, stillFrom = now;
        else still++, sum += p.lean;
        prev = p.lean;
        if (now - stillFrom >= 500) {
            level = std::max(-45.f, std::min(45.f, sum / still));
            set = true;
        }
        return 0;
    }
    if (p.buttons.find("+2+") != std::string::npos && dt > 0 && dt < 200)
        level += (std::max(-60.f, std::min(60.f, p.lean)) - level) * (dt / 8000.f);
    return level;
}

// A Wii Remote seen from the player, held sideways (D-pad on the left), turned `deg` clockwise.
void DrawFront(float cx, float cy, float deg, const Pose& p) {
    Circle(cx, cy, 62, Alpha(col::panel, 0.7f));
    Line(cx - 58, cy, cx + 58, cy, Alpha(col::dim, 0.35f), 1);
    PushRotate(cx, cy, deg);
    FillRound(cx - 56, cy - 14, 112, 28, 9, Mix(col::fg, col::panel, 0.08f));
    const bool up = p.buttons.find("+1+") != std::string::npos, two = p.buttons.find("+2+") != std::string::npos;
    const bool a = p.buttons.find("+A+") != std::string::npos, d = p.buttons.find("+D+") != std::string::npos;
    // D-pad at the left (pointer) end, A beside it, 1 and 2 at the right.
    const Color ink = Mix(col::ink, col::panel, 0.2f);
    FillRect(cx - 47, cy - 2.5f, 15, 5, d ? col::boost : ink);
    FillRect(cx - 42, cy - 7.5f, 5, 15, d ? col::boost : ink);
    Circle(cx - 22, cy, 5, a ? col::boost : ink);
    Circle(cx + 24, cy, 4.5f, up ? col::boost : ink);
    Circle(cx + 40, cy, 4.5f, two ? col::boost : ink);
    Pop();
}
// Seen from its right side: tipped back (far edge up) turns it anticlockwise.
void DrawSide(float cx, float cy, float deg) {
    Circle(cx, cy, 62, Alpha(col::panel, 0.7f));
    Line(cx - 58, cy, cx + 58, cy, Alpha(col::dim, 0.35f), 1);
    PushRotate(cx, cy, -deg);
    FillRound(cx - 50, cy - 7, 100, 14, 6, Mix(col::fg, col::panel, 0.08f));
    FillRect(cx + 34, cy - 9, 10, 2, col::boost);  // the far edge
    Pop();
    Text(L"you", F_BODY, 12, cx - 54, cy + 26, col::dim);
    Text(L"far edge", F_BODY, 12, cx + 54, cy - 44, col::dim, RIGHT);
}
// A bar from -1 to 1 with the value filled from the middle.
void Bar(float x, float y, float w, float v, const wchar_t* left, const wchar_t* right) {
    FillRound(x, y, w, 10, 5, Alpha(col::panel, 0.9f));
    const float mid = x + w / 2, end = mid + v * w / 2;
    FillRound(std::min(mid, end), y, fabsf(end - mid), 10, 5, col::boost);
    Line(mid, y - 4, mid, y + 14, Alpha(col::fg, 0.6f), 1.5f);
    Text(left, F_BODY, 12, x, y + 14, col::dim);
    Text(right, F_BODY, 12, x + w, y + 14, col::dim, RIGHT);
}
}  // namespace wiipage

void WiiTryRow() {
    using namespace wiipage;
    if (!(A.gameRunning || tasks::GameRunning())) wiistatus_live_wanted();
    const Pose p = Get();
    const float level = HeldLevel(p);  // also with no remote: one picked up next starts afresh (second reader C: it kept the old level)
    float cy;
    const float h = p.have ? 200 : 24;
    Row(L"Try it", p.have ? L"" : L"Pick up a connected remote and hold it sideways: this shows what the truck gets from it.", nullptr, h, &cy,
        false, false);
    if (!p.have) {
        Text(L"Shown once a remote is connected and you press a button on it", F_BODY, 15, kCtlX, cy + 2, col::dim);
        return;
    }
    const float x = kCtlX;
    DrawFront(x + 66, cy + 66, p.turn, p);
    DrawSide(x + 210, cy + 66, p.lean);
    Text(L"Turn", F_BODY_SEMI, 13, x + 66, cy + 136, col::fg, CENTER);
    Text(L"Lean", F_BODY_SEMI, 13, x + 210, cy + 136, col::fg, CENTER);
    // The results, as the game takes them.
    const float bx = x + 300, bw = 210;
    // Tilt to steer off: the truck takes none of the tilt, so neither do the bars (a reviewer's find; the game's tab does the same).
    const bool tilt = Settings_GetInt("controls.wiimote_tilt") != 0;
    const float s = tilt ? Steer(p.turn) : 0, l = tilt ? Lean(p.lean - level) : 0;
    wchar_t t[96];
    if (tilt) swprintf(t, 96, L"Steering: %d%% %ls", (int)lroundf(fabsf(s) * 100), s > 0.005f ? L"right" : s < -0.005f ? L"left" : L"");
    else swprintf(t, 96, L"Steering: none (Tilt to steer is off)");
    Text(t, F_BODY, 15, bx, cy + 4, col::fg);
    Bar(bx, cy + 30, bw, s, L"left", L"right");
    // Where the truck starts to steer and steers fully, with this page's settings (the Wii's: about 3.7 and 27.4).
    // Worked out again only when a setting changes (it took up to 900 Steer calls a frame: second reader D), each edge
    // by halving to a hundredth of a degree (the tenth-of-a-degree walk could be 0.1 off: G).
    {
        static std::string key;
        static float from = -1, full = -1;
        const std::string now = std::string(Settings_Get("controls.wiimote_lock")) + "|" + Settings_Get("controls.wiimote_deadzone") + "|" +
                                Settings_Get("controls.wiimote_invert") + "|" + Settings_Get("controls.tilt_sensitivity") + "|" +
                                Settings_Get("controls.invert_steer");
        if (now != key) {
            key = now;
            auto edge = [](float want) {  // the smallest turn whose steering reaches `want`, or -1
                float lo = 0, hi = 90;
                if (fabsf(Steer(hi)) < want) return -1.f;
                for (int k = 0; k < 24; k++) {
                    const float mid = (lo + hi) / 2;
                    (fabsf(Steer(mid)) >= want ? hi : lo) = mid;
                }
                return hi;
            };
            from = edge(0.0005f);
            full = edge(0.999f);
        }
        if (full > 0 && tilt) swprintf(t, 96, L"Turned %.0f\u00B0: nothing under %.1f\u00B0, full at %.0f\u00B0", fabsf(p.turn), from, full);
        else swprintf(t, 96, L"Turned %.0f\u00B0", fabsf(p.turn));
    }
    Text(t, F_BODY, 12, bx, cy + 62, col::dim);
    if (tilt) swprintf(t, 96, L"Lean: %d%% %ls", (int)lroundf(fabsf(l) * 100), l > 0.005f ? L"nose up" : l < -0.005f ? L"nose down" : L"");
    else swprintf(t, 96, L"Lean: none");
    Text(t, F_BODY, 15, bx, cy + 90, col::fg);
    if (level != 0 && tilt) {  // "As I hold it": the lean is counted from that angle, said after the lean
        const float lx = bx + TextWidth(t, F_BODY, 15, 0) + 10;
        swprintf(t, 96, L"(level as held: %.0f\u00B0 %ls)", fabsf(level), level > 0 ? L"back" : L"forward");
        // With the launcher's larger text it can run past the column: then the short form, or nothing.
        if (lx + TextWidth(t, F_BODY, 12, 0) > kMainX + kMainW)
            swprintf(t, 96, L"(level: %.0f\u00B0 %ls)", fabsf(level), level > 0 ? L"back" : L"forward");
        if (lx + TextWidth(t, F_BODY, 12, 0) <= kMainX + kMainW) Text(t, F_BODY, 12, lx, cy + 93, col::dim);
    }
    Bar(bx, cy + 116, bw, l, L"nose down", L"nose up");
    // The buttons that are down.
    static const char* names[] = {"1", "2", "A", "B", "D", "-", "HOME", "+"};
    static const wchar_t* shown[] = {L"1", L"2", L"A", L"B", L"D-pad", L"\u2212", L"HOME", L"+"};
    float px = x;
    for (int i = 0; i < 8; i++) {
        const bool on = p.buttons.find(std::string("+") + names[i] + "+") != std::string::npos;
        const float w = TextWidth(shown[i], F_BODY_SEMI, 13, 0) + 18;
        FillRound(px, cy + 162, w, 24, 12, on ? col::boost : Alpha(col::panel, 0.9f));
        Text(shown[i], F_BODY_SEMI, 13, px + w / 2, cy + 166, on ? col::playFg : col::dim, CENTER);
        px += w + 6;
    }
    float bw2 = 0;
    // A short buzz on the remote (only a live one: a still pose for pictures has nothing to buzz).
    const bool live = !getenv("NICECRASH_WIIMOTE_POSE");
    // Pictures: press it once the remote is live; a pretend remote only (a reviewer found: a real one would buzz unasked).
    static bool shotBuzz = getenv("NICECRASH_UISHOT_RUMBLE") && getenv("NICECRASH_WIIMOTE_FAKE");
    if (shotBuzz && p.perSec > 0) shotBuzz = false, wiistatus_rumble();
    if (Button2(wiistatus_live().motor ? L"Buzzing" : L"Rumble", px + 18, cy + 158, &bw2, live) && live) wiistatus_rumble();
    if (p.perSec >= 0) {
        swprintf(t, 96, L"%d a second", p.perSec);  // readings from the remote
        Text(t, F_BODY, 12, px + 18 + bw2 + 14, cy + 167, col::dim);  // beside Rumble
    }
}

void PageWiimote() {
    SubHead(L"Remotes");
    WiiRemoteRows();
    WiiTryRow();
    SubHead(L"Adjustments");
    ToggleRow(L"Tilt to steer", "controls.wiimote_tilt",
              L"On: tilt the remote like a wheel to steer; tip it back or forward to lean in the air. Off: its buttons only. "
              L"Steer with the keyboard or a controller.");
    SliderRow(L"Full steering at", "controls.wiimote_lock", 15, 60, 1, L"\u00B0",
              L"How far you turn the remote for full steering. 27\u00B0 is the Wii's.");
    // Level is out in the open: the first player with a real remote held it tipped back, which the Wii's own level
    // reads as half nose-up; "As I hold it" (the default since) felt right at once.
    SegRow(L"Level", "controls.wiimote_level", {{"held", L"As I hold it"}, {"wii", L"As on the Wii"}},
           Settings_Get("controls.wiimote_level") == std::string("wii")
               ? L"Level is face up and flat, as on the Wii. Held tipped toward you, the truck's nose points up in the air."
               : L"However you hold it as each race starts counts as level, so tipping forward from there points the nose "
                 L"down. Hold it still for a moment as the race begins.");
    static bool more = false;
    if (getenv("NICECRASH_UISHOT_WIIMORE")) more = true;
    {
        float cy;
        int idx = Row(L"More settings", L"", nullptr, 24, &cy);
        Toggle(&more, kCtlX, cy, idx);
    }
    if (more) {
        SliderRow(L"Extra dead zone", "controls.wiimote_deadzone", 0, 50, 5, L"",
                  L"Tenths of a degree that do nothing, on top of the Wii's own (about 4\u00B0), for a shaky hand.");
        ToggleRow(L"Invert steering", "controls.wiimote_invert", L"The remote steers the other way. Other controllers aren't changed.");
    }
    {
        float cy;
        int idx = Row(L"", L"", nullptr, 36, &cy);
        const std::wstring lbl = L"Reset to Wii defaults";
        float bw = TextWidth(Up(lbl), F_DISPLAY, 17, 0.12f) + 52;
        g.focusCount--;
        if (Button2(lbl, kCtlX, cy - 4, &bw) || (Focused(idx) && g.in.accept && !g.consumed)) {
            g.consumed = true;
            Settings_Set("controls.wiimote_tilt", "1");
            Settings_Set("controls.wiimote_lock", "27");
            Settings_Set("controls.wiimote_level", "wii");
            Settings_Set("controls.wiimote_deadzone", "0");
            Settings_Set("controls.wiimote_invert", "0");
        }
    }
    SubHead(L"Buttons");
    float cy;
    Row(L"Held sideways", L"The D-pad on your left. 2: accelerate, OK. 1: brake, back. D-pad: turbo (any way) and menus. A: back "
                          L"onto the track. +: Pause (held: the Nice Crash menu). HOME: the game's own HOME menu, from the Wii. In the air, hold 1 and the "
                          L"D-pad and swing it: air spin.",
        nullptr, 0, &cy, false, false);
    EndRows();
    if (!g_compact) {
        AsideTitle(L"Wii Remote", kTop);
        float y = kTop + 26;
        // Day one: a remote paired in Windows' own window (empty PIN) doesn't come back after it is switched off; a
        // button only flashes its lights. Pairing here (wiipair, behind its switch until tested) keeps it.
        y += TextWrap(wiipair_enabled()
                          ? L"Pair it here once with the red Sync button under its battery cover; after that any button wakes it. "
                            L"Up to four remotes, P1 to P4, by their lights."
                          : L"Pair it in Windows once (Status says how). Switched off, it stays paired in Windows' list but "
                            L"won't come back by itself: remove it there and pair it again. Up to four remotes, P1 to P4, by their lights.",
                      F_BODY, 13, kAsideX, y, kAsideW, col::dim, 1.5f) + 14;
        y += TextWrap(L"Not answering? Check the batteries, and close Steam, Dolphin and other Wii Remote tools: they take "
                      L"the remote for themselves.",
                      F_BODY, 13, kAsideX, y, kAsideW, col::dim, 1.5f) + 14;
        // A DolphinBar (Mayflash's notes): the bar's SYNC, then the remote's red Sync, pairs it to the bar for good; 1 + 2
        // only until it is switched off. Untested here until a bar has been tried.
        y += TextWrap(L"A Mayflash DolphinBar in mode 4 should work too, but is untested: press SYNC on the bar, then the red "
                      L"Sync button under the remote's battery cover, and the remote stays paired to the bar.",
                      F_BODY, 13, kAsideX, y, kAsideW, col::dim, 1.5f) + 18;
        Note(L"These settings are shared with the game's own Wii Remote page.", y, true);
    }
}

void PageControls() {
    {
        float cy;
        int idx = Row(L"Button guide", L"A picture of a controller with what each of your buttons does.", nullptr, 36, &cy);
        const std::wstring lbl = L"See what each button does";
        float bw = TextWidth(Up(lbl), F_DISPLAY, 17, 0.12f) + 52;
        g.focusCount--;  // the button shares the row's focus slot
        if (Button2(lbl, kCtlX, cy - 4, &bw) || (Focused(idx) && g.in.accept && !g.consumed)) {
            g.consumed = true;
            OpenGuide();
        }
    }
    ToggleRow(L"Back = Nice Crash menu", "controls.back_menu",
              L"On: Back opens the Nice Crash menu, like holding Start. Off: Back opens the Wii HOME menu (the original game\u2019s own menu); you can give that to another button under Buttons.");
    g_steerIdx = g.focusCount;
    SegRow(L"Steer with", "controls.steer_source", {{"stick", L"Stick"}, {"motion", L"Tilt the pad"}},
           Settings_Get("controls.steer_source") == std::string("motion")
               ? L"Press L3 + R3 (both sticks in) to set how you hold the pad as level. PS4 pad or Switch 2 Pro (USB): tilt it like a steering wheel; its front down or up leans the truck. Other pads have no tilt sensor and keep steering with the stick."
               : L"Tilt the pad needs a PS4 pad, or a Switch 2 Pro on USB.");
    // controls.tilt_sensitivity (the old name, kept in settings.ini) scales every steering source (sdk/input.cpp).
    SliderRow(L"Steering sensitivity", "controls.tilt_sensitivity", 0, 200, 10, L"%",
              L"How far the truck turns for the same stick, key, tilt or wheel. 100% is the original. At 0% the truck doesn't steer.");
    SliderRow(L"Dead zone", "controls.deadzone", 0, 40, 2, L"%");
    SegRow(L"Steering curve", "controls.steer_curve", {{"linear", L"Linear"}, {"smooth", L"Smooth"}, {"sharp", L"Sharp"}});
    ToggleRow(L"Invert steering", "controls.invert_steer");
    ToggleRow(L"Rumble", "controls.rumble");
    ToggleRow(L"Nintendo button layout", "controls.nintendo_layout",
              L"Switch 2 Pro: the button printed A acts as A. Off: by position, like an Xbox pad.");
    ToggleRow(L"Hide doubled pads", "controls.hide_doubles",
              L"One pad drives two players? (DS4Windows, Steam.) On: other pads are ignored while an Xbox-type pad is connected.");
    SegRow(L"Keyboard in Versus", "controls.keyboard_versus", {{"0", L"Off"}, {"1", L"Player 1"}, {"2", L"Player 2"}},
           L"Two players with one controller: which one the keyboard is. The controller is the other. Outside Versus both drive the same truck, as always.");
    {
        SubHead(L"Wii Remote");
        float cy;
        int idx = Row(L"Wii Remote", L"How to pair one, a tilt test and its own settings.", nullptr, 36, &cy);
        const std::wstring lbl = L"Wii Remote page";
        float bw = TextWidth(Up(lbl), F_DISPLAY, 17, 0.12f) + 52;
        g.focusCount--;
        if (Button2(lbl, kCtlX, cy - 4, &bw) || (Focused(idx) && g.in.accept && !g.consumed)) {
            g.consumed = true;
            GoPage(P_WIIMOTE);
        }
    }
    SubHead(L"Steering wheel");
    SliderRow(L"Full steering at", "controls.wheel_lock", 10, 100, 5, L"%",
              L"How much of the wheel's turn steers fully. Lower: smaller movements turn more.");
    SegRow(L"Pedals", "controls.wheel_pedals", {{"auto", L"Auto"}, {"swap", L"Swapped"}, {"one", L"One axis"}},
           L"Swapped: if the brake accelerates. One axis: older wheels whose two pedals share an axis.");
    SubHead(L"Buttons");
    // Back up to the steering rows, for whoever came here by "Change buttons".
    g_rowRects.push_back({g.focusCount, {g_rowY - 27 + A.scroll, 24}});
    if (Link(L"Steering settings", kMainX + 84, g_rowY - 27, 13, col::tilt, false) && g_steerIdx >= 0) {
        g.focus = g_steerIdx;
        A.scroll = 0;
    }
    g_firstBindIdx = g.focusCount;
    Text(L"KEYBOARD", F_DISPLAY_CAPS, 12, kCtlX + 92, g_rowY - 22, col::dim, CENTER, 0.24f);
    Text(L"PAD OR WHEEL", F_DISPLAY_CAPS, 12, kCtlX + 292, g_rowY - 22, col::dim, CENTER, 0.24f);
    for (int a = 0; a < bind::COUNT; a++) BindRow(a);
    EndRows();
    if (!g_compact) {
        AsideTitle(L"Changing buttons", kTop);
        float y = kTop + 26;
        y += TextWrap(L"Pick a box under Buttons, then press the key or button you want. Esc cancels. Anything else "
                      L"that used it lets go of it, or takes your old one if it has no other. The \u00D7 in a box (or a right "
                      L"click, or X on a pad) sets it to None: that button then does nothing.",
                      F_BODY, 13, kAsideX, y, kAsideW, col::dim, 1.5f) + 14;
        y += TextWrap(L"These can't be changed: the D-pad and sticks, and Esc or holding Start, which both open the Nice Crash menu. "
                      L"A wheel\u2019s main buttons go by a pad\u2019s names; the rest are Wheel 11, Wheel 12 and so on.",
                      F_BODY, 13, kAsideX, y, kAsideW, col::dim, 1.5f) + 18;
        Note(L"New buttons work at once, even in a running game (about half a second). Reset this page brings the originals back.", y, true);
    }
}

void PageLanguage() {
    // Offer what the disc in use has (lib/language.h); the USA disc has only English.
    auto onDisc = [](const char* res) {
        return !A.st.dump.files.empty() &&
               GetFileAttributesA((A.st.dump.files + "\\" + res).c_str()) != INVALID_FILE_ATTRIBUTES;
    };
    const lang::Language& autoPick = lang::Pick("auto", onDisc);
    std::vector<std::string> values = {"auto"};
    std::vector<std::wstring> labels = {std::wstring(L"Automatic (") + autoPick.label + L")"};
    std::string cur = Settings_Get("game.language");
    for (const lang::Language& l : lang::kAll) {
        bool has = onDisc(l.res);
        if (!has && &l != lang::kAll && cur != l.code) continue;
        values.push_back(l.code);
        labels.push_back(has || &l == lang::kAll ? l.label : std::wstring(l.label) + L" (not on this disc)");
    }
    bool more = onDisc("french.res");
    PickerRow(L"Language", "game.language", values, labels,
              more ? L"Automatic follows Windows' language, or English when your disc doesn't have it."
                   : L"Your disc has English only. European and Japanese discs carry French, German, Italian, Spanish "
                     L"and Japanese too.");
    SubHead(L"Game");
    ToggleRow(L"Pause in background", "game.pause_unfocused", L"Pauses the game while another window is in front.");
    ToggleRow(L"Open menu with Tab", "game.menu_on_tab", L"Esc always opens it.");
    SegRow(L"Screenshot key", "game.screenshot_key",
           {{"F12", L"F12"}, {"F11", L"F11"}, {"PrintScreen", L"Print Screen"}, {"none", L"None"}},
           L"Saves a PNG in Pictures\\Nice Crash.");
    EndRows();
    if (!g_compact) {
        AsideTitle(L"Language", kTop);
        TextWrap(L"The game's text comes from your disc. The Nice Crash menu and this launcher are in English. Changes "
                 L"here apply the next time the game starts.",
                 F_BODY, 13, kAsideX, kTop + 26, kAsideW, col::dim, 1.5f);
    }
}

void PageBuilds() {
    const State& s = A.st;
    float cy;
    {
        int idx = Row(L"Your build", L"", nullptr, 44, &cy);
        Text(s.built ? L"Nice Crash " NICECRASH_VERSION : GameFileGone() ? L"The game file is missing" : L"Not built yet", F_BODY_SEMI, 15, kCtlX, cy, s.built ? col::fg : col::warn);
        std::wstring d = s.built ? (s.decompRef.empty() ? L"" : L"decomp " + ui::W(s.decompRef) + L" \u00B7 ") + L"built " + ui::W(s.builtWhen)
                                 : GameFileGone() ? L"NiceCrashGame.exe" : L"It takes about two minutes.";
        const wchar_t* act = s.prebuilt ? L"Check again" : s.built ? L"Rebuild" : GameFileGone() ? L"Get it again" : L"Build";
        float bw = TextWidth(s.prebuilt ? L"CHECK AGAIN" : s.built ? L"REBUILD" : GameFileGone() ? L"GET IT AGAIN" : L"BUILD", F_DISPLAY, 17, 0.12f) + 52;
        Text(d, F_BODY, FitSize(d, F_BODY, 13, kMainW - (kCtlX - kMainX) - bw - 16), kCtlX, cy + 22, col::dim);
        g.focusCount--;
        const bool can = s.dump.verified || GameFileGone();
        if (Button2(act, kMainX + kMainW - bw, cy, nullptr, can) || (Focused(idx) && g.in.accept && !g.consumed && can)) {
            g.consumed = true;
            if (GameFileGone()) GetAgain();
            else StartChecklist(s.built);
        }
    }
    if (GameFileGone()) {  // the same fixes as on Home, under the row
        const float h = MissingGameLinks(kCtlX, g_rowY + 10, LEFT, &g_rowRects);
        g_rowY += h + 14;
        Line(kMainX, g_rowY, kMainX + kMainW, g_rowY, col::rule, 1);
    }
    {
        Row(L"Disk use", s.prebuilt || GameFileGone() ? L"Nice Crash's own folder: the launcher, the game and its tools."
                                    : L"The game, its build files and the compiler's cache. Rebuilds reuse the cache, so they're faster.",
            nullptr, 22, &cy);
        long long n = tasks::BuildDiskUse();
        Text(n < 0 ? L"Measuring…" : tasks::FormatBytes(n), F_BODY_SEMI, 15, kCtlX, cy + 2, n < 0 ? col::dim : col::fg);
    }
    {
        update::Start();
        const update::Result up = update::Get();
        const update::Progress ip = update::InstallProgress();
        const bool can = update::CanInstall(up), avail = up.state == update::AVAILABLE;
        const bool stopped = ip.phase == update::STOPPED && !ip.text.empty() && avail;
        const std::wstring help =
            update::Managed() ? L"Nice Crash was started by a game launcher that looks after updates."
            : ip.Busy()       ? L"Nice Crash closes and opens again when it's done. Your settings and saves stay as they are."
            : stopped         ? ip.text
            : can             ? L"Downloads it from GitHub, backs up your save, then restarts Nice Crash. Settings and saves stay."
            : avail           ? L"Download it from its page on GitHub and unzip it over this folder. Settings and saves stay."
            : up.state == update::FAILED ? update::Describe(up.why)
                                         : UpdatesIdleHelp(portcfg::UnderWine(), OwnPicker());
        const int idx = Row(L"Updates", help, nullptr, 44, &cy);
        std::wstring t = update::Managed()                  ? L"From your game launcher"
                         : ip.Busy() || ip.phase == update::HANDED_OVER ? ip.text
                         : stopped                          ? L"Not updated to " + up.tag
                         : avail                            ? up.tag + L" is out"
                         : up.state == update::UP_TO_DATE   ? L"Up to date (" + NoV(up.tag) + L")"
                         : up.state == update::CHECKING     ? L"Checking…"
                         : up.state == update::FAILED       ? L"Couldn't check"
                                                            : L"The check is off";
        const wchar_t* act = ip.Busy()                    ? (ip.Final() ? nullptr : L"Cancel")
                             : ip.phase == update::HANDED_OVER || up.state == update::OFF || up.state == update::CHECKING ? nullptr
                             : avail                      ? (can ? (stopped ? L"Try again" : L"Update") : L"Get it")
                                                          : L"Check now";
        Text(t, F_BODY_SEMI, 15, kCtlX, cy + 11, avail ? col::goldTxt : col::fg);
        if (ip.Busy() && ip.part >= 0) Meter(kCtlX, cy + 36, 200, 6, ip.part);
        if (act) {
            const float bw = TextWidth(Up(act), F_DISPLAY, 17, 0.12f) + 52;
            g.focusCount--;
            if (Button2(act, kMainX + kMainW - bw, cy, nullptr, !ip.Busy() || ip.CancelReady()) || (Focused(idx) && g.in.accept && !g.consumed)) {
                g.consumed = true;
                if (ip.Busy()) { if (ip.CancelReady()) update::CancelInstall(); }
                else if (can) update::Install(up);
                else if (avail) OpenReleasePage(up);
                else update::CheckNow();
            }
        }
    }
    if (update::Managed()) {  // nothing here can turn the check on
        Row(L"Check for updates", L"Off: updates come from your game launcher.", nullptr, 24, &cy);
        Text(L"Off", F_BODY_SEMI, 15, kCtlX, cy + 2, col::dim);
    } else {
        ToggleRow(L"Check for updates", "launcher.check_updates",
                  L"Asks GitHub for the newest release when the launcher opens. Nothing about you or your PC is sent.");
        SegRow(L"Channel", "launcher.channel", {{"stable", L"Stable"}, {"nightly", L"Nightly"}},
               Settings_Get("launcher.channel") == std::string("nightly")
                   ? L"Offers previews too. Those are less tested: back up your saves first." : L"");
    }
    SegRow(L"When the game starts", "launcher.close_on_play", {{"1", L"Close the launcher"}, {"0", L"Minimise it"}},
           L"Minimise brings the launcher back when the game exits.");
    SegRow(L"Launcher text", "launcher.text_size", {{"auto", L"Auto"}, {"normal", L"Normal"}, {"large", L"Large"}},
           L"Large makes the small text in this launcher easier to read. Auto: follows Windows' text size, and is large "
           L"when the window is small.");
    ThemeRow();
    SubHead(L"Advanced");
    // Shown while the 64-bit game is there or chosen. Chosen but gone (an antivirus, a part-copied folder): the row
    // stays and says so, with 64-bit marked missing, and it stays for this session after 32-bit is picked.
    static bool row64 = false;
    const bool have64 = tasks::Have64();
    if (have64 || tasks::Want64()) row64 = true;
    if (have64) {
        SegRow(L"Game version", "launcher.game_bits", {{"32", L"32-bit (default)"}, {"64", L"64-bit"}},
               tasks::Want64() ? L"New and less tested. The same game and the same save; switch back here any time."
                               : L"The tested game. 64-bit is new: your save is backed up before it first starts.");
    } else if (row64) {
        float cy;
        const int idx = Row(L"Game version",
                            tasks::Want64() ? L"The 64-bit game is missing, so PLAY starts the 32-bit game. Reinstall or update "
                                              L"to get it back."
                                            : L"The 64-bit game is missing. Reinstall or update to get it back.",
                            "launcher.game_bits", 34, &cy);
        int sel = tasks::Want64() ? 1 : 0;
        if (Seg({L"32-bit (default)", L"64-bit (missing)"}, &sel, kCtlX, cy, idx, 34, kMainX + kMainW - 4 - kCtlX)) {
            if (sel == 0) Settings_Set("launcher.game_bits", "32");
            else Toast(L"The 64-bit game is missing. Reinstall or update to get it back.");
        }
    }
    PickerRow(L"Renderer", "graphics.renderer", {"gl"}, {L"OpenGL"}, L"Only one backend for now.");
    EndRows();
    if (!g_compact) {
        AsideTitle(L"Builds", kTop);
        const float th = TextWrap(s.prebuilt || GameFileGone() ? L"This download comes with the game ready-made from the decomp's source. It holds no game data: "
                              L"everything is read from your own disc when the game starts."
                            : L"Nice Crash is built on this PC from the decomp's source and your own disc. No game exe is downloaded.",
                 F_BODY, 13, kAsideX, kTop + 26, kAsideW, col::dim, 1.5f);
        std::string root = tasks::RepoRoot();
        if (!root.empty()) Note(L"Source: this PC's checkout, " + ui::W(root), kTop + 26 + th + 14);
    }
}

void PageLogs() {
    float y = g_rowY;
    int idx = g.focusCount;
    bool on = Settings_GetInt("launcher.error_log") != 0;
    const std::wstring logHelp = L"Writes errors and warnings from the launcher and the game to a log file, to help track down "
                                 L"problems. Applies from the next time the game starts.";
    const float lh = TextWrap(logHelp, F_BODY, 13, kMainX + 36, y + 36, kMainW - 36, col::dim, 1.4f, false);
    g_rowRects.push_back({idx, {y + A.scroll, 36 + lh + 6}});
    TakeFocus(kMainX - 20, y, kMainW + 20, 36 + lh + 6);
    if (Checkbox(&on, L"Save error logs", kMainX, y + 6, idx)) Settings_Set("launcher.error_log", on ? "1" : "0");
    TextWrap(logHelp, F_BODY, 13, kMainX + 36, y + 36, kMainW - 36, col::dim, 1.4f);
    float ny = y + 36 + lh + 6;
    if (const char* ov = Settings_OverriddenBy("launcher.error_log")) {
        Text(L"Set by " + ui::W(ov) + L" for this session.", F_MONO, 11, kMainX + 36, ny - 6, col::tilt);
        ny += 14;
    }
    g_rowY = ny;
    Line(kMainX, g_rowY, kMainX + kMainW, g_rowY, col::rule, 1);
    g_rowY += 14;
    Text(L"LAST RUNS", F_DISPLAY_CAPS, 12, kMainX, g_rowY, col::dim, LEFT, 0.24f);
    g_rowY += 26;
    std::vector<tasks::Run> runs = tasks::Runs();
    if (runs.empty()) {
        Text(L"No runs yet. They show up here after you play.", F_BODY, 14, kMainX, g_rowY, col::dim);
        g_rowY += 30;
    }
    for (size_t i = 0; i < runs.size(); i++) {
        const tasks::Run& r = runs[i];
        Text(ui::W(r.when), F_MONO, 12.5f, kMainX, g_rowY + 2, col::fg);
        wchar_t len[32];
        swprintf(len, 32, L"%d:%02d", r.seconds / 60, r.seconds % 60);
        Text(len, F_MONO, 12.5f, kMainX + 170, g_rowY + 2, col::dim);
        Color c = r.status == "OK" ? col::ok : r.status == "Crashed" ? col::bad : col::warn;
        const std::wstring desc = (r.bits == 64 ? L"64-bit \u00B7 " : L"") + tasks::DescribeExit(r.code);
        float dsz = FitSize(desc, F_BODY_SEMI, 14, kMainW - 240 - 70);
        Text(desc, F_BODY_SEMI, dsz, kMainX + 240, g_rowY, c);
        std::string log = tasks::RunLogPath((int)i);
        if (!log.empty()) {
            g_rowRects.push_back({g.focusCount, {g_rowY + A.scroll, 26}});
            if (Link(L"Open", kMainX + kMainW, g_rowY - 1, 14, col::tilt, false, nullptr, RIGHT)) Reveal(log);
        } else {
            Text(r.logged ? L"rotated out" : L"no log", F_BODY, 13, kMainX + kMainW, g_rowY + 1, col::dim, RIGHT);
        }
        g_rowY += 26;
    }
    g_rowY += 12;
    float bx = kMainX, bw;
    const int logBtnFirst = g.focusCount;
    g_rowRects.push_back({g.focusCount, {g_rowY + A.scroll, 44}});
    if (Button2(L"Open folder", bx, g_rowY, &bw)) Reveal(tasks::LogDir());
    bx += bw + 24;
    g_rowRects.push_back({g.focusCount, {g_rowY + A.scroll, 44}});
    if (Button2(L"Copy report", bx, g_rowY, &bw)) {
        if (tasks::CopyToClipboard(A.hwnd, tasks::BugReport())) Toast(L"Report copied. Paste it wherever you send it.");
    }
    bx += bw + 24;
    g_rowRects.push_back({g.focusCount, {g_rowY + A.scroll, 44}});
    if (Button2(L"Save report", bx, g_rowY, &bw)) {
        std::string dir = tasks::SaveReport();
        if (dir.empty()) Toast(L"Couldn't write the report folder.");
        else {
            Reveal(dir);
            Toast(L"Report saved. Nothing was sent; attach the folder wherever you report the problem.");
        }
    }
    SideNav(logBtnFirst, g.focusCount - 1);
    g_rowY += 60;
    EndRows();
    if (!g_compact) {
        AsideTitle(L"Logs", kTop);
        const float th = TextWrap(L"The log keeps the last five runs: nicecrash_log.txt and .1 to .4. A report holds the log, your settings "
                 L"and build info, with your home folder and name removed. Nothing is uploaded; you choose where to send it.",
                 F_BODY, 13, kAsideX, kTop + 26, kAsideW, col::dim, 1.5f);
        std::wstring p = ui::W(tasks::LogDir());
        if (const char* la = getenv("LOCALAPPDATA")) {
            std::wstring l = ui::W(la);
            if (p.compare(0, l.size(), l) == 0) p = L"%LOCALAPPDATA%" + p.substr(l.size());
        }
        Note(Ellipsize(p, F_BODY, 13, kAsideW - 30), std::max(kTop + 160, kTop + 26 + th + 14));
    }
}

// Curated player-facing text from FUN_FACTS_TEXT.md (used verbatim).
struct FunFact {
    const wchar_t* title;
    const wchar_t* body;
    const wchar_t* foundIn;
    int glyph;  // 0 = audio/radio, 1 = star, 2 = boost ring, 3 = pad/gameplay, 4 = code/logs
};

const wchar_t* const kFunFactsIntro =
    L"Rebuilding Excite Truck from its code turned up some leftovers, jokes and secret switches. Here are our favourites.";

const wchar_t* const kDidYouKnow[3] = {
    L"The game has a whole list of race-radio calls, like \"Pacecar's out\", but no sounds for them, and they never play.",
    L"When you choose your truck, press R on the keyboard for a random one. The Wii game had this key too, but never read the keyboard.",
    L"The game has code for a ball parked far below the road, but no race ever makes one.",
};

const FunFact kFunFacts[15] = {
    {L"A radio spotter nobody hears",
     L"The game carries a whole list of spotter radio calls, with sound names: \"You're low on fuel!\", \"Pacecar's out\", "
     L"\"Ten to go!\". The code that would play them is empty. We think it came from a stock-car game.",
     L"Found in: the race-radio code", 0},
    {L"Every turn is turn 1",
     L"In that spotter list, the calls for turns 1, 2, 3 and 4 all have the same subtitle: \"in turn 1\". Probably a "
     L"copy-and-paste slip, and no one ever heard it.",
     L"Found in: the race-radio code", 0},
    {L"The champion called SNEAKER",
     L"A hidden main-menu choice, with no button in the game, marks every tutorial done and adds one name to every career "
     L"race's high-score table, on all three difficulties: SNEAKER, with 500 stars and a race time of 1.1 seconds.",
     L"Found in: the menu code", 1},
    {L"One truck is \"magical\"",
     L"One unlockable truck, the Crazy Monster Truck, is marked \"magical\" in the game's data. Its star power never runs "
     L"out, it gets a shiny finish in the garage, and the computer drivers never pick it. If every player picks it, the star "
     L"power-ups don't appear at all.",
     L"Found in: the truck, sound and garage code", 1},
    {L"Magic concrete",
     L"Next to \"concrete\", \"wood\" and \"hay\", the list of ground types has \"magic_concrete\". Obstacles that move "
     L"along a set path are made of it, and two pieces of it pass straight through each other, perhaps so they never jam. "
     L"Your truck still hits them.",
     L"Found in: the ground and collision code", 2},
    {L"A ball under the road",
     L"The game has code for a ball that can be armed, launched and made to explode, pushing things around it. Each truck "
     L"would get one, parked far below the track, but no race in the original game ever makes it. Perhaps a weapon that was "
     L"cut.",
     L"Found in: the physics code", 2},
    {L"Turtle mode",
     L"If the clock runs so low that you couldn't finish even at 200 mph, the rivals' rubber band, which keeps them near "
     L"you, switches off. The code calls this \"TURTLE ENABLED\", but on the Wii the message never shows: the part that "
     L"would print it is empty.",
     L"Found in: the rival catch-up code", 3},
    {L"Cutscene trucks can do donuts",
     L"The cutscene director can order a truck to park, follow a line, follow another truck, or do a donut: full throttle, "
     L"with the steering set by the script.",
     L"Found in: the cutscene code", 2},
    {L"A cutscene editor in the game",
     L"The game still holds its own cutscene editor, with menus, keyboard commands, a list of events, and a key that saves "
     L"them to a text file. On a Wii that save could never work: it tries to write the file onto the game disc.",
     L"Found in: the cutscene code", 4},
    {L"R for random",
     L"When you choose your truck, the R key picks a random one. The original game has this key, but the Wii version never "
     L"reads a keyboard, so it was likely for the developers. Nice Crash wires it up: press R, unless you've given R another "
     L"job.",
     L"Found in: the garage code", 3},
    {L"A secret code for the demo",
     L"The show-floor demo screen checks for a button code: up, down, left, right. It mutes the menu music and then calls a "
     L"part of the code that is empty, so whatever came next is gone from the finished game. Two more codes for the course "
     L"screens, left right left right and left left right right, are in the code, but nothing checks for them.",
     L"Found in: the demo-mode and course-screen code", 3},
    {L"The horse obstacle",
     L"One obstacle type is called \"horse\": a box with a round part at each end. We think it's a sawhorse barrier, not an "
     L"actual horse.",
     L"Found in: the obstacle code", 2},
    {L"So 1997",
     L"A leftover error message tells a programmer off for using an old way of drawing text, which it calls \"so 1997\".",
     L"Found in: the text-drawing code", 4},
    {L"A clean-up that cleans once",
     L"The code that frees the game's backgrounds stops after the first one: its loop switches itself off, and any others "
     L"are simply forgotten. Probably a slip. We kept it, because the rebuilt code has to match the original exactly.",
     L"Found in: the background code", 4},
    {L"Our own favourite mix-up",
     L"While rebuilding the game, we gave one function the name \"set throttle\". It turned out to store the steering for "
     L"replays. Fixed now.",
     L"Found in: our own port", 4},
};

void OpenFunFacts() {
    A.factsFromHome = A.screen == HOME;
    A.screen = FUNFACTS;
    A.factsScroll = 0;
    A.pendingFocus = true;
}

void DrawFactGlyph(int glyph, float cx, float cy, const Color& c) {
    switch (glyph) {
    case 0: Icon("audio", cx - 9, cy - 9, 18, c, 1.8f); break;
    case 1: Star(cx, cy, 9.5f, c); break;
    case 2:
        Ring(cx, cy, 8.5f, c, 2.2f);
        Circle(cx, cy, 3.2f, c);
        break;
    case 3: Icon("pad", cx - 9, cy - 9, 18, c, 1.8f); break;
    default: Icon("logs", cx - 9, cy - 9, 18, c, 1.8f); break;
    }
}

// The "Did you know?" card (About and Home): one of the short lines, and "More fun facts" opening that page. Returns
// its height. With idxOut null it is only measured; mouseOk: the pointer may be over it (About's rows scroll under
// the tab bar and the footer).
float FactCard(int line, float x, float cy, float w, float fSize, bool mouseOk, int* idxOut) {
    const std::wstring fact = kDidYouKnow[line % 3];
    // The heading is the Fun facts titles' bold: its row grows with it under the larger text setting, which draws
    // text under 15 bigger, and the star stays at its middle.
    const float headSz = 14.5f, headDrawn = headSz * g.textBoost;
    const float padX = 18.f, padY = 9.f, headH = std::max(19.f, headDrawn * 1.25f);
    const float factH = TextWrap(fact, F_BODY, fSize, x + padX, 0, w - padX * 2, col::fg, 1.32f, false);
    const float cardH = padY + headH + 2 + factH + padY;
    if (!idxOut) return cardH;
    const int cardIdx = *idxOut = TakeFocus(x, cy, w, cardH);
    const bool hov = mouseOk && Hover(x, cy, w, cardH);
    const bool foc = Focused(cardIdx) && g.focusVisible;
    FillRound(x, cy, w, cardH, 6, hov ? col::panelHi : Alpha(col::panel, 0.94f));
    StrokeRound(x, cy, w, cardH, 6, hov ? col::gold : Alpha(col::gold, 0.42f), hov ? 1.8f : 1.2f);
    FillRect(x, cy + 8, 4, cardH - 16, col::boost);
    if (foc) StrokeRound(x - 3, cy - 3, w + 6, cardH + 6, 8, col::tilt, 2.5f);
    Star(x + padX + 7, cy + padY + 1 + headDrawn * 0.5f, 7, col::goldTxt);
    Text(L"DID YOU KNOW?", F_BODY_BOLD, headSz, x + padX + 20, cy + padY + 1, col::goldTxt, LEFT, 0.08f);
    const Color mc = hov ? Mix(col::tilt, col::fg, 0.35f) : col::tilt;
    Text(L"More fun facts", F_BODY_SEMI, 13.5f, x + w - padX - 12, cy + padY, mc, RIGHT);
    Icon("chev", x + w - padX - 8, cy + padY + 4, 9, mc, 2.4f);
    TextWrap(fact, F_BODY, fSize, x + padX, cy + padY + headH + 2, w - padX * 2, col::fg, 1.32f);
    if (!g.consumed && ((mouseOk && Clicked(x, cy, w, cardH)) || (Focused(cardIdx) && g.in.accept))) {
        g.consumed = true;
        OpenFunFacts();
    }
    return cardH;
}

void PageAbout() {
    // The gaps around the section labels are 0.6.0's; compact has no room for them under the "Did you know?" card.
    const float gap = g_compact ? 6 : 10, headGap = g_compact ? 15 : 18;
    float y = g_rowY;
    Star(kMainX + 14, y + 22, 14, col::goldTxt);
    Text(L"Nice Crash", F_DISPLAY, 40, kMainX + 40, y, col::fg);
    Text(L"version " NICECRASH_VERSION L" \u00B7 launcher " LAUNCHER_VERSION, F_MONO, 12.5f, kMainX + 40, y + 43, col::dim);
    y += 62;
    y += TextWrap(L"Nice Crash uses your own copy of the game. No game data is included.", F_BODY_SEMI, 16, kMainX, y,
                  kMainW, col::fg, 1.32f) + gap;
    struct Para { const wchar_t* head; std::wstring text; };
    std::wstring fonts = std::wstring(L"Interface fonts: ") + FontName(F_DISPLAY) + L", " + FontName(F_BODY) + L", " +
                         FontName(F_MONO) + L". Barlow, Barlow Condensed and JetBrains Mono come under the SIL OFL 1.1.";
    Para paras[] = {
        {L"Credits", L"Built from the community decompilation of the game on your disc, and its contributors' matching "
                     L"source. The launcher's art (star, tilt ring, truck) is our own."},
        // The download keeps the licence in LICENSES\nicecrash-CC0.txt; a checkout has it as LICENSE.
        {L"Licence", std::wstring(L"Nice Crash's own code is CC0 1.0 (public domain; see ") +
                         (tasks::RepoRoot().empty() ? L"LICENSES\\nicecrash-CC0.txt" : L"LICENSE") +
                         L"). The game itself, its pictures, sounds and music come from your own disc and stay Nintendo's."},
        {L"Fonts", fonts},
        {L"What Nice Crash connects to", L"Only GitHub, once each time the launcher opens, to read the newest release's "
                                         L"version number, and to download a new version when you press Update. Nothing "
                                         L"about you, your PC or your game is sent. GitHub sees the visit like any web "
                                         L"page. Turn the check off in Settings > Builds."},
    };
    for (auto& p : paras) {
        Text(Up(p.head), F_DISPLAY_CAPS, 12, kMainX, y, col::dim, LEFT, 0.24f);
        y += headGap;
        y += TextWrap(p.text, F_BODY, 14, kMainX, y, kMainW, col::fg, 1.30f) + gap;
    }
    g_rowY = y + 2;
    float bw;
    int btnIdx = g.focusCount;
    g_rowRects.push_back({btnIdx, {g_rowY + A.scroll, 44}});
    if (Button2(L"Open settings folder", kMainX, g_rowY, &bw)) Reveal(portcfg::Dir());
    g_rowY += 52;

    // "Did you know?" card opening the Fun Decompilation Facts page.
    if (A.aboutFactIdx < 0) A.aboutFactIdx = 0;
    int cardIdx;
    const float cardH = FactCard(A.aboutFactIdx, kMainX, g_rowY, kMainW, g_compact ? 16.f : 14.f,
                                 g.my >= kTop && g.my < kBottom, &cardIdx);
    g_rowRects.push_back({cardIdx, {g_rowY + A.scroll, cardH}});
    g_rowY += cardH + 4;

    EndRows();
    if (!g_compact) {
        AsideTitle(L"Your settings", kTop);
        std::wstring p = ui::W(Settings_Path());
        if (const char* la = getenv("LOCALAPPDATA")) {
            std::wstring l = ui::W(la);
            if (p.compare(0, l.size(), l) == 0) p = L"%LOCALAPPDATA%" + p.substr(l.size());
        }
        const float th = TextWrap(L"The launcher and the in-game menu edit the same file. Only values you changed are written.", F_BODY, 13,
                                  kAsideX, kTop + 26, kAsideW, col::dim, 1.5f);
        Note(Ellipsize(p, F_BODY, 13, kAsideW - 30), std::max(kTop + 90, kTop + 26 + th + 14));
        // The emblem, small.
        Emblem(kAsideX + 50, kTop + 170, 200, fmodf(g_animClock * 9.f, 360.f));
    }
}

void FunFactsScreen() {
    UpdateSettingsLayout();
    const float x = g_compact ? 48.f : 84.f;
    const float w = g_compact ? 1168.f : 1096.f;
    const int nFacts = (int)(sizeof(kFunFacts) / sizeof(kFunFacts[0]));

    // Header, at the window's top edge (g.viewT); the list takes the height down to the footer at its bottom one.
    const float T = g.viewT;
    Eyebrow(L"ABOUT \u00B7 UNDER THE HOOD", x, T + 66);
    const float headSz = g_compact ? 38.f : 42.f;
    const float hw1 = Text(L"FUN DECOMPILATION ", F_DISPLAY, headSz, x, T + 86, col::fg);
    Text(L"FACTS", F_DISPLAY, headSz, x + hw1, T + 86, col::boost);
    const float introSz = g_compact ? 16.5f : 14.5f;
    const float introH = TextWrap(kFunFactsIntro, F_BODY, introSz, x, T + 138, w - 130, col::dim, 1.38f);
    const float listTop = T + std::max(166.f, 138.f + introH + 12.f);
    const float fy = g.viewB - 26 - 44;
    const float listBottom = fy - 14.f;
    const float viewH = listBottom - listTop;

    // Right-hand telemetry counter pill (shows focused fact number).
    wchar_t ctr[32];
    if (g.focus >= 0 && g.focus < nFacts) swprintf(ctr, 32, L"%02d / %02d", g.focus + 1, nFacts);
    else swprintf(ctr, 32, L"%d FACTS", nFacts);
    const float cwPill = TextWidth(ctr, F_DISPLAY_CAPS, 13, 0.16f) + 28;
    const float pxPill = x + w - cwPill, pyPill = T + 94;
    PushSkew(pxPill + cwPill / 2, pyPill + 14, -14);
    FillRound(pxPill, pyPill, cwPill, 28, 4, Alpha(col::panelHi, 0.92f));
    StrokeRound(pxPill, pyPill, cwPill, 28, 4, Alpha(col::goldTxt, 0.55f), 1.2f);
    Pop();
    Text(ctr, F_DISPLAY_CAPS, 13, pxPill + cwPill / 2, pyPill + 6, col::goldTxt, CENTER, 0.16f);

    // Pre-handle fast paging (LB/RB, Q/E, Left/Right jump 3 cards).
    if ((g.in.prevTab || g.in.left) && !g.consumed && g.focus < nFacts) {
        g.consumed = true;
        g.focus = std::max(0, g.focus - 3);
        g.focusVisible = true;
    }
    if ((g.in.nextTab || g.in.right) && !g.consumed && g.focus < nFacts) {
        g.consumed = true;
        g.focus = std::min(nFacts - 1, g.focus + 3);
        g.focusVisible = true;
    }

    // Measure cards first so auto-scroll and scrollbar are exact on the first frame.
    const float bodySz = g_compact ? 16.5f : 14.5f;
    // The titles are the body font in bold, 4.5 larger than the text under them as drawn (the larger text setting
    // enlarges text up to 16): plain letters read more easily than the display font's condensed bold italic.
    const float titleSz = (bodySz <= 16.f ? bodySz * g.textBoost : bodySz) + 4.5f;
    const float tagSz = g_compact ? 13.f : 12.f;
    const float iconBox = 38.f, padL = 20.f, padR = 20.f, padV = 14.f, gap = 12.f;
    const float textX = x + padL + iconBox + 16.f;
    const float textW = w - (textX - x) - padR - 46.f;

    float cardY[15], cardH[15], totalH = 0;
    for (int i = 0; i < nFacts; i++) {
        const float bh = TextWrap(kFunFacts[i].body, F_BODY, bodySz, textX, 0, textW, col::fg, 1.44f, false);
        const float th = titleSz * 1.18f + 5.f;
        const float tagH = tagSz * 1.2f + 10.f;
        cardY[i] = totalH;
        cardH[i] = padV + th + bh + 10.f + tagH + padV;
        totalH += cardH[i] + gap;
    }
    if (totalH > gap) totalH -= gap;
    const float maxScroll = std::max(0.f, totalH - viewH);

    if (g.focusVisible && !g.in.wheel && g.focus >= 0 && g.focus < nFacts) {
        const float ry = cardY[g.focus], rh = cardH[g.focus];
        if (ry < A.factsScroll + 6.f) A.factsScroll = std::max(0.f, ry - 6.f);
        if (ry + rh > A.factsScroll + viewH - 6.f) A.factsScroll = ry + rh - viewH + 6.f;
    }
    if (g.in.wheel != 0) A.factsScroll -= g.in.wheel * 64.f;
    A.factsScroll += TouchScroll(x, listTop, w, viewH);  // a finger dragged up or down the list
    A.factsScroll = std::max(0.f, std::min(maxScroll, A.factsScroll));

    // Scrolling clipped card list.
    Line(x, listTop - 2, x + w, listTop - 2, Alpha(col::boost, 0.35f), 1.5f);
    PushClip(x - 16, listTop - 2, w + 28, viewH + 4);
    const bool inList = g.my >= listTop && g.my < listBottom;
    int firstIdx = g.focusCount;
    const Color accents[3] = {col::boost, col::goldTxt, col::tilt};
    for (int i = 0; i < nFacts; i++) {
        const float cy = listTop + cardY[i] - A.factsScroll;
        const float ch = cardH[i];
        const int idx = TakeFocus(x, cy, w, ch);
        if (cy + ch < listTop - 8 || cy > listBottom + 8) continue;
        const bool hov = inList && Hover(x, cy, w, ch);
        const bool foc = Focused(idx) && g.focusVisible;
        const Color ac = accents[i % 3];

        FillRound(x, cy, w, ch, 6, hov ? col::panelHi : Alpha(col::panel, 0.92f));
        StrokeRound(x, cy, w, ch, 6, hov ? col::gold : Alpha(col::fg, 0.14f), hov ? 1.6f : 1.f);
        FillRect(x, cy + 8, 4, ch - 16, ac);
        if (foc) StrokeRound(x - 3, cy - 3, w + 6, ch + 6, 8, col::tilt, 2.5f);

        // Left procedural glyph badge.
        const float ix = x + padL, iy = cy + padV + 2.f;
        FillRound(ix, iy, iconBox, iconBox, 6, col::hill);
        StrokeRound(ix, iy, iconBox, iconBox, 6, Alpha(ac, 0.45f), 1.2f);
        DrawFactGlyph(kFunFacts[i].glyph, ix + iconBox / 2, iy + iconBox / 2, ac);

        // Subtle #NN index at top right.
        wchar_t num[8];
        swprintf(num, 8, L"#%02d", i + 1);
        Text(num, F_MONO, 12.f, x + w - padR, cy + padV + 2.f, col::dim, RIGHT);

        // Title, body, and "Found in" chip.
        float ty = cy + padV;
        Text(kFunFacts[i].title, F_BODY_BOLD, titleSz, textX, ty, col::fg, LEFT, 0.01f);
        ty += titleSz * 1.18f + 5.f;
        ty += TextWrap(kFunFacts[i].body, F_BODY, bodySz, textX, ty, textW, col::fg, 1.44f) + 10.f;
        const float tagW = TextWidth(kFunFacts[i].foundIn, F_MONO, tagSz) + 20.f;
        const float tagH = tagSz * 1.2f + 10.f;
        FillRound(textX, ty, tagW, tagH, 4, col::chip);
        StrokeRound(textX, ty, tagW, tagH, 4, Alpha(col::tilt, 0.42f), 1.f);
        Text(kFunFacts[i].foundIn, F_MONO, tagSz, textX + 10.f, ty + 4.f, col::tilt);
    }
    Pop();
    Line(x, listBottom + 2, x + w, listBottom + 2, Alpha(col::fg, 0.14f), 1.f);

    // Right-edge orange scrollbar thumb.
    if (maxScroll > 0) {
        const float sbX = x + w + 12.f;
        FillRound(sbX, listTop + 2.f, 5.f, viewH - 4.f, 2.5f, Alpha(col::fg, 0.10f));
        const float th = std::max(30.f, (viewH - 4.f) * viewH / totalH);
        const float sy = listTop + 2.f + (viewH - 4.f - th) * (A.factsScroll / maxScroll);
        FillRound(sbX, sy, 5.f, th, 2.5f, col::boost);
    }
    DefaultFocus(firstIdx);

    // Footer.
    float kw;
    PadKey(L"ESC", L"B", x, fy + 11, &kw);
    float hx = x + kw + 8 + Text(A.factsFromHome ? L"back to Home" : L"back to About", F_BODY_SEMI, 13, x + kw + 8, fy + 13, col::dim) + 22;
    Key(L"\u2191", hx, fy + 11, &kw);
    hx += kw + 4;
    Key(L"\u2193", hx, fy + 11, &kw);
    hx += kw + 8 + Text(L"browse facts", F_BODY_SEMI, 13, hx + kw + 8, fy + 13, col::dim) + 22;
    PadKey(L"Q", L"LB", hx, fy + 11, &kw);
    hx += kw + 4;
    PadKey(L"E", L"RB", hx, fy + 11, &kw);
    Text(L"jump 3", F_BODY_SEMI, 13, hx + kw + 8, fy + 13, col::dim);

    const wchar_t* backL = A.factsFromHome ? L"Back to Home" : L"Back to About";
    const float backW = TextWidth(Up(backL), F_DISPLAY, 17, 0.12f) + 52;
    // Back where it was opened, with the focus on the "Did you know?" card again (About: its last row).
    auto back = [] {
        if (A.factsFromHome) {
            Go(HOME);
            A.homeCardFocus = true;
        } else {
            GoPage(P_ABOUT);
            A.flowEnd = true;
        }
    };
    if (Button2(backL, 1280 - 56 - backW, fy)) back();

    if ((g.in.back || g.in.rclick) && !g.consumed) {
        g.consumed = true;
        back();
    }
}

const char* kPageSection[P_COUNT] = {nullptr, "display", "graphics", "audio", "controls", "controls", "game", nullptr, nullptr, nullptr};

bool g_dirty = true;  // something changed (input, size, a message): the next frame repaints everything

void SettingsScreen() {
    // Recover before the controls read their starting values, never on idle repaints.
    if (g.in.left || g.in.right || g.in.accept || g.in.reset || g.in.pressed || g.in.released)
        Settings_PrepareEdit();
    UpdateSettingsLayout();
    // The tabs, between the page keys (Q / E, LB / RB). The footer's "Next:" uses the same names.
    const wchar_t* shortLabels[P_COUNT] = {L"Files", L"Display", L"Graphics", L"Audio", L"Controls", L"Wii Remote", L"Language",
                                           L"Builds", L"Logs", L"About"};
    const float barY = 64 + g.viewT, barH = 44;  // under the title bar, at the window's top edge
    FillRect(g.viewL, barY - 8, g.viewR - g.viewL, barH + 18, Alpha(col::hill, 0.80f));
    Line(g.viewL, barY + barH + 10, g.viewR, barY + barH + 10, Alpha(col::boost, 0.55f), 2);
    float bx = 48;
    float kw;
    PadKey(L"Q", L"LB", bx, barY + 11, &kw);
    bx += kw + 14;
    float tabAreaW = 1280 - 48 - 48 - kw * 2 - 28;
    float tabW = tabAreaW / P_COUNT;
    // The orange plate under the page's tab slides to a new page's tab (from wherever it is now).
    static float plateX = 0, plateFrom = 0;
    static double plateStart = 0;
    static int platePage = -1;
    static unsigned plateFrame = 0;
    {
        const float target = bx + A.page * tabW;
        if (plateFrame + 1 != g_frameNo || platePage < 0 || !SlidesOn()) plateFrom = plateX = target, platePage = A.page;
        else if (platePage != A.page) plateFrom = plateX, plateStart = Now(), platePage = A.page;
        plateX = plateFrom + (target - plateFrom) * Slide(plateStart, 0.11f);
        plateFrame = g_frameNo;
    }
    for (int i = 0; i < P_COUNT; i++) {
        float tx = bx + i * tabW;
        bool hov = Hover(tx, barY, tabW - 4, barH);
        PushSkew(tx + tabW / 2, barY + barH / 2, -12);
        FillRound(tx + 2, barY, tabW - 8, barH, 4, hov && A.page != i ? Alpha(col::panelHi, 0.9f) : Alpha(col::panel, 0.55f));
        Pop();
    }
    PushSkew(plateX + tabW / 2, barY + barH / 2, -12);
    FillRound(plateX + 2, barY, tabW - 8, barH, 4, col::boost);
    FillRect(plateX + 2, barY + barH - 4, tabW - 8, 4, col::gold);
    Pop();
    for (int i = 0; i < P_COUNT; i++) {
        float tx = bx + i * tabW;
        bool hov = Hover(tx, barY, tabW - 4, barH);
        const bool onPlate = fabsf(tx - plateX) < tabW / 2;  // dark ink on the orange
        // One size for every tab: 13 px, smaller while any label would touch its tab's slanted edges (11 tabs).
        static float fs = 0;
        static float fsFor = -1;
        if (fsFor != tabW) {
            fs = 13.f, fsFor = tabW;
            for (int k = 0; k < P_COUNT; k++)
                while (fs > 10.5f && TextWidth(Up(shortLabels[k]), F_DISPLAY_CAPS, fs, 0.12f) > tabW - 30) fs -= 0.5f;
        }
        Text(Up(shortLabels[i]), F_DISPLAY_CAPS, fs, tx + (tabW - 4) / 2, barY + 13 + (13.f - fs) / 2,
             onPlate ? col::playFg : hov ? col::fg : col::dim, CENTER, 0.12f);
        if (hov) g.hotCursor = 1;
        if (Clicked(tx, barY, tabW - 4, barH) && !g.consumed) { g.consumed = true; GoPage(i); }
    }
    PadKey(L"E", L"RB", bx + tabAreaW + 14, barY + 11, &kw);

    // Rows (scrolling).
    g_rowRects.clear();
    static float s_pageH[P_COUNT] = {};
    static int s_pageW = 0, s_pageWinH = 0;
    static float s_pageBoost = 0;
    if (s_pageW != g.winW || s_pageWinH != g.winH || s_pageBoost != g.textBoost) {
        for (float& h : s_pageH) h = 0;
        s_pageW = g.winW;
        s_pageWinH = g.winH;
        s_pageBoost = g.textBoost;
    }
    if (ui::Theme()) {
        // 30 to the left of the rows: the focused row's slanted bar (RowHighlight, from kMainX - 16) then clears the
        // panel's rounded top-left corner. Short tabs hug their content so more of the horizon shows underneath.
        const float maxH = kBottom - kTop + 4;
        const float panelH = s_pageH[A.page] > 0 ? std::min(maxH, std::max(80.f, s_pageH[A.page] + 18.f)) : maxH;
        FillRound(kMainX - 30, kTop - 2, kMainW + 38, panelH, 8, Alpha(col::panel, 0.78f));
        StrokeRound(kMainX - 30, kTop - 2, kMainW + 38, panelH, 8, Alpha(col::fg, 0.08f), 1.f);
    }
    PushClip(kMainX - 32, kTop - 2, kMainW + 40, kBottom - kTop + 4);
    g_rowsClipped = true;
    g_rowY = kTop - A.scroll;
    if (A.page != P_LOGS && A.page != P_ABOUT) Line(kMainX, g_rowY, kMainX + kMainW, g_rowY, Alpha(col::boost, 0.35f), 1.5f);
    int firstIdx = g.focusCount;
    switch (A.page) {
    case P_FILES: PageFiles(); break;
    case P_DISPLAY: PageDisplay(); break;
    case P_GRAPHICS: PageGraphics(); break;
    case P_AUDIO: PageAudio(); break;
    case P_CONTROLS: PageControls(); break;
    case P_WIIMOTE: PageWiimote(); break;
    case P_LANGUAGE: PageLanguage(); break;
    case P_BUILDS: PageBuilds(); break;
    case P_LOGS: PageLogs(); break;
    case P_ABOUT: PageAbout(); break;
    }
    EndRows();
    const int rowLast = g.focusCount - 1;
    const bool hasRows = rowLast >= firstIdx;
    // "Change buttons": the first button row, scrolled up under its heading.
    if (A.resetFocus && A.focusBinds && A.page == P_CONTROLS && g_firstBindIdx >= 0) {
        DefaultFocus(g_firstBindIdx);
        for (auto& r : g_rowRects)
            if (r.first == g_firstBindIdx) A.scroll = r.second.first - kTop - 64;
    }
    A.focusBinds = false;
    if (hasRows && !A.flowEnd) DefaultFocus(firstIdx);
    float contentH = g_rowY + A.scroll - kTop;
    if (contentH > 0 && fabsf(s_pageH[A.page] - contentH) > 1.f) {
        s_pageH[A.page] = contentH;
        g_dirty = true;
    }
    float maxScroll = std::max(0.f, contentH - (kBottom - kTop));
    // Keep the focused row visible; the wheel scrolls (it never changes a value).
    if (g.focusVisible)
        for (auto& r : g_rowRects)
            if (r.first == g.focus) {
                float ry = r.second.first - kTop, rh = r.second.second;
                if (ry < A.scroll) A.scroll = ry;
                if (ry + rh > A.scroll + (kBottom - kTop)) A.scroll = ry + rh - (kBottom - kTop);
            }
    // About's buttons sit in g_rowRects now; only fall back if nothing matched.
    if (g.focusVisible && A.page == P_ABOUT && hasRows && g.focus == rowLast && !g.in.wheel && g_rowRects.empty()) A.scroll = maxScroll;
    if (g.in.wheel != 0) A.scroll -= g.in.wheel * 60;
    A.scroll += TouchScroll(g.viewL, kTop, g.viewR - g.viewL, kBottom - kTop);  // a finger dragged up or down the page
    A.scroll = std::max(0.f, std::min(maxScroll, A.scroll));
    if (maxScroll > 0) {
        float sbX = kMainX + kMainW + 12, sbH = kBottom - kTop;
        FillRound(sbX, kTop, 5, sbH, 2.5f, Alpha(col::fg, 0.10f));
        float th = std::max(28.f, sbH * sbH / contentH);
        float ty = kTop + (sbH - th) * (A.scroll / maxScroll);
        FillRound(sbX, ty, 5, th, 2.5f, col::boost);
    }
    // The row highlight for the next frame: on the focused row, sliding there from where it was.
    {
        Band& b = g_band;
        const bool was = b.on && b.page == A.page && b.frame + 1 == g_frameNo;
        b.on = false;
        for (auto& r : g_rowRects)
            if (r.first == g.focus) {
                const float ty = r.second.first, th = r.second.second;
                if (!was) b.fy = b.ty = b.y = ty, b.fh = b.th = b.h = th;
                else if (ty != b.ty || th != b.th) b.fy = b.y, b.fh = b.h, b.ty = ty, b.th = th, b.start = Now();
                const float k = Slide(b.start, 0.095f);
                b.y = b.fy + (b.ty - b.fy) * k, b.h = b.fh + (b.th - b.fh) * k;
                b.on = true;
            }
        b.page = A.page;
        b.frame = g_frameNo;
    }

    // Footer, at the window's bottom edge.
    float fy = g.viewB - 26 - 44, bw;
    float doneW = TextWidth(L"DONE", F_DISPLAY, 17, 0.12f) + 52;
    float doneX = 1280 - 56 - doneW;
    int resetIdx = -1, presetIdx = -1;
    if (kPageSection[A.page]) {
        const float linkFs = 15;
        const wchar_t* resetLbl = L"Reset this page";
        if (A.page == P_CONTROLS) {
            // Left-to-right visual order matches keyboard/pad focus order.
            presetIdx = g.focusCount;
            const float rw = TextWidth(resetLbl, F_BODY_SEMI, linkFs);
            if (Link(L"Right trigger = gas", doneX - 24 - rw - 28, fy + 10, linkFs, col::tilt, false, nullptr, RIGHT)) {
                auto pads = bind::Load(true, Settings_Get);
                bind::PresetRightTriggerGas(pads);
                for (int i = 0; i < bind::COUNT; i++)
                    if (!bind::Of(i).fixedPad) Settings_Set(bind::SettingKey(true, i).c_str(), bind::Join(true, pads[i]).c_str());
                Toast(L"Pad: A or the right trigger accelerates; X or RB is the turbo.");
            }
        }
        resetIdx = g.focusCount;
        if (Link(resetLbl, doneX - 24, fy + 10, linkFs, col::tilt, false, nullptr, RIGHT)) {
            static const char* const kWiiKeys[] = {"controls.wiimote_tilt", "controls.wiimote_lock", "controls.wiimote_level",
                                                   "controls.wiimote_deadzone", "controls.wiimote_invert", "controls.wiimote_seen"};
            if (A.page == P_WIIMOTE) {
                // Its own keys only: the page shares the controls section with the Controls page (whose bindings a
                // section reset would wipe). controls.wiimote_seen too: the game's Wii Remote tab hides again until
                // a remote is used.
                for (const char* k : kWiiKeys) Settings_Reset(k);
            } else {
                // The Controls page leaves the Wii Remote page's keys as they are (the same section): the ones the
                // file holds are put back as they were; the rest stay defaults, not written (second reader E: a
                // default or an environment override was saved into the file).
                std::vector<std::pair<const char*, std::string>> wiiKept;
                if (A.page == P_CONTROLS)
                    for (const char* k : kWiiKeys) {
                        std::string v;
                        if (Settings_GetInFile(k, &v)) wiiKept.push_back({k, v});
                    }
                Settings_ResetSection(kPageSection[A.page]);
                for (auto& kv : wiiKept) Settings_Set(kv.first, kv.second.c_str());
                if (A.page == P_LANGUAGE) Settings_Reset("game.language");
                if (A.page == P_DISPLAY) Settings_Reset("launcher.theme");  // the Launcher theme row is on this page too
            }
            Toast(L"Back to the defaults for this page.");
        }
        if (presetIdx >= 0 && resetIdx >= 0) SideNav(presetIdx, resetIdx);
    }
    const int doneIdx = g.focusCount;
    if (Button2(L"Done", doneX, fy, &bw)) Go(HOME);
    if (Settings_Unsaved())  // the disk refused the last write: the writer keeps trying (lib/settings.cpp)
        Text(L"Not saved yet: settings.ini can't be written. Trying again\u2026", F_BODY_SEMI, 13, kMainX, fy + 3, col::warn);
    else
        Text(L"Changes save to settings.ini as you make them.", F_BODY, 13, kMainX, fy + 3, col::dim);
    // The arrow is drawn: the bundled fonts have none, and Wine's substitute drew the whole line in another font.
    Line(kMainX + 5, fy + 25, kMainX + 5, fy + 37, col::fg, 1.8f);
    Line(kMainX + 0.5f, fy + 32.5f, kMainX + 5, fy + 37, col::fg, 1.8f);
    Line(kMainX + 9.5f, fy + 32.5f, kMainX + 5, fy + 37, col::fg, 1.8f);
    Text(std::wstring(L"Next: ") + (A.page + 1 < P_COUNT ? shortLabels[A.page + 1] : L"Back to home"), F_BODY_SEMI, 14,
         kMainX + 18, fy + 22, col::fg);

    // Up/Down stops on this page (SettingsFlow). Done is the stop between the last page (About) and the first (Game
    // files) when it isn't already the first or last stop.
    A.flowFirst = hasRows ? firstIdx : resetIdx >= 0 ? resetIdx : doneIdx;
    A.flowLast = resetIdx >= 0 ? resetIdx : presetIdx >= 0 ? presetIdx : hasRows ? rowLast : doneIdx;
    A.flowRow = hasRows ? rowLast : A.flowLast;
    A.flowBack = (doneIdx != A.flowFirst && doneIdx != A.flowLast) ? doneIdx : -1;
    if (A.resetFocus) {
        DefaultFocus(A.flowEnd ? A.flowRow : A.flowFirst);
        A.flowEnd = false;
        g_dirty = true;  // its highlight, and the scroll to it, come with the next frame
    }

    if (g.in.prevTab && !g.consumed) { g.consumed = true; GoPage(A.page - 1); }
    if (g.in.nextTab && !g.consumed) { g.consumed = true; GoPage(A.page + 1); }
    // D-pad or arrow keys: Left/Right switch pages too, on rows that don't use them (buttons, links, empty pages).
    // Rows with a value (choices, sliders, toggles, the key columns) take them first.
    if (g.in.left && !g.consumed) { g.consumed = true; GoPage(A.page - 1); }
    if (g.in.right && !g.consumed) { g.consumed = true; GoPage(A.page + 1); }
    if ((g.in.back || g.in.rclick) && !g.consumed) { g.consumed = true; Go(HOME); }
}

// ---------------------------------------------------------------- button guide

// A drawn pad (simple shapes, no maker's art) with what each button does, read from the player's own buttons
// (lib/bindings.h), so it follows every change on the Controls page. Names: Xbox-style letters by position, or
// PlayStation's symbols when a Sony pad is plugged in (the player can switch).

// A Sony game controller among the HID devices (DualShock 4 as sdk/input.cpp reads it, or a DualSense through Steam).
bool SonyPadThere() {
    UINT n = 0;
    if (GetRawInputDeviceList(nullptr, &n, sizeof(RAWINPUTDEVICELIST)) != 0 || n == 0) return false;
    std::vector<RAWINPUTDEVICELIST> list(n);
    n = GetRawInputDeviceList(list.data(), &n, sizeof(RAWINPUTDEVICELIST));
    if (n == (UINT)-1) return false;
    for (UINT i = 0; i < n; i++) {
        if (list[i].dwType != RIM_TYPEHID) continue;
        RID_DEVICE_INFO info{};
        info.cbSize = sizeof info;
        UINT sz = sizeof info;
        if (GetRawInputDeviceInfoW(list[i].hDevice, RIDI_DEVICEINFO, &info, &sz) == (UINT)-1) continue;
        const RID_DEVICE_INFO_HID& h = info.hid;
        if (h.dwVendorId == 0x054C && h.usUsagePage == 1 && (h.usUsage == 4 || h.usUsage == 5)) return true;
    }
    return false;
}

// A Logitech pad (vendor 046D: F310 / F710 in D mode, Dual Action, RumblePad): shaped like a PlayStation pad, the
// D-pad high and both sticks low. (In X mode a Logitech pad shows as an Xbox pad: Windows says nothing else.)
bool LogitechPadThere() {
    UINT n = 0;
    if (GetRawInputDeviceList(nullptr, &n, sizeof(RAWINPUTDEVICELIST)) != 0 || n == 0) return false;
    std::vector<RAWINPUTDEVICELIST> list(n);
    n = GetRawInputDeviceList(list.data(), &n, sizeof(RAWINPUTDEVICELIST));
    if (n == (UINT)-1) return false;
    for (UINT i = 0; i < n; i++) {
        if (list[i].dwType != RIM_TYPEHID) continue;
        RID_DEVICE_INFO info{};
        info.cbSize = sizeof info;
        UINT sz = sizeof info;
        if (GetRawInputDeviceInfoW(list[i].hDevice, RIDI_DEVICEINFO, &info, &sz) == (UINT)-1) continue;
        const RID_DEVICE_INFO_HID& h = info.hid;
        if (h.dwVendorId == 0x046D && h.usUsagePage == 1 && (h.usUsage == 4 || h.usUsage == 5)) return true;
    }
    return false;
}

// The pad's layout in the picture: PlayStation (D-pad high left, both sticks low side by side) when the button names
// are PlayStation's, or a PlayStation or Logitech pad is plugged in; else Xbox (left stick high, D-pad low).
static bool g_guidePsShape;

void OpenGuide() {
    if (A.screen != PADGUIDE) A.guideFrom = A.screen;
    const bool sony = SonyPadThere();
    if (A.guidePs < 0) A.guidePs = sony ? 1 : 0;
    g_guidePsShape = sony || LogitechPadThere();
    Go(PADGUIDE);
}

enum : unsigned { G_A = 0x1000, G_B = 0x2000, G_X = 0x4000, G_Y = 0x8000, G_LB = 0x100, G_RB = 0x200, G_LS = 0x40,
                  G_RS = 0x80, G_BACK = 0x20 };

// A button's name as printed on the player's kind of pad.
std::wstring PadName(unsigned code, bool ps) {
    struct N { unsigned c; const wchar_t *x, *p; };
    static const N k[] = {{G_A, L"A", L"Cross"},  {G_B, L"B", L"Circle"},  {G_X, L"X", L"Square"}, {G_Y, L"Y", L"Triangle"},
                          {G_LB, L"LB", L"L1"},   {G_RB, L"RB", L"R1"},    {bind::PAD_LT, L"LT", L"L2"},
                          {bind::PAD_RT, L"RT", L"R2"}, {G_LS, L"Left stick click", L"L3"}, {G_RS, L"Right stick click", L"R3"},
                          {bind::PAD_START, L"Start", L"Options"}, {G_BACK, L"Back", L"Share"}};
    for (const N& n : k)
        if (n.c == code) return ps ? n.p : n.x;
    return L"";
}

// What an action is called in a race.
const wchar_t* RaceWord(int a) {
    switch (a) {
    case bind::GAS: return L"Accelerate";
    case bind::BRAKE: return L"Brake";
    case bind::UP: return L"Turbo";
    case bind::SPIN: return L"Air spin";
    case bind::RA: return L"Reset";
    case bind::RB: return L"Wii Remote B";
    case bind::PLUS: return L"Pause";
    case bind::MINUS: return L"Wii Remote \u2212";
    case bind::HOME: return L"Wii HOME menu";
    }
    return L"";
}

struct GuideEntry {
    std::wstring title, detail;
    bool unused = false;
};

// What `code` does with these buttons. Start and Back have jobs of their own besides.
GuideEntry GuideFor(unsigned code, const std::vector<std::vector<unsigned>>& pad, bool ps) {
    GuideEntry e;
    std::vector<int> acts;
    for (int a = 0; a < bind::COUNT; a++)
        if (!bind::Of(a).fixedPad)
            for (unsigned c : pad[a])
                if (c == code) acts.push_back(a);
    std::wstring words;
    for (int a : acts) words += (words.empty() ? L"" : L", ") + std::wstring(RaceWord(a));
    const bool backMenu = Settings_Get("controls.back_menu") == std::string("1");
    if (code == bind::PAD_START) {
        e.title = L"Hold: Nice Crash menu";
        e.detail = words.empty() ? L"Tap: nothing" : L"Tap: " + words;
        return e;
    }
    if (code == G_BACK && backMenu) {
        e.title = L"Nice Crash menu";
        e.detail = L"Because \u201CBack = Nice Crash menu\u201D is on";
        return e;
    }
    if (acts.empty()) {
        e.title = L"Not used";
        e.unused = true;
        return e;
    }
    e.title = words;
    for (int a : acts) {
        std::wstring d = a == bind::GAS ? L"In menus: OK"
                       : a == bind::BRAKE ? L"In menus: back"
                       : a == bind::SPIN ? L"In a jump: hold it, push the stick left or right"
                       : a == bind::HOME ? L"The original game\u2019s own menu"
                       : a == bind::RA ? L"Stuck off the course: back on it. In menus: Records"
                       : a == bind::PLUS ? L"Shows the game\u2019s pause screen" : L"";
        if (!d.empty() && e.detail.empty()) e.detail = d;
    }
    return e;
}

void FaceMark(unsigned code, float x, float y, float r, bool ps, const Color& c);

// The pad, centred on (cx, cy). `lit`: the button the mouse is over in the list (drawn bright). `psShape`: the
// PlayStation layout (D-pad and face buttons high, both sticks low side by side); else the Xbox one.
// Its parts' places (the in-game drawing, sdk/padpic.cpp, uses the same).
struct PadSpots { float lsx, lsy, rsx, rsy, dpx, dpy; };
PadSpots SpotsOf(bool psShape) { return psShape ? PadSpots{-62, 38, 62, 38, -130, -36} : PadSpots{-130, -36, 62, 38, -62, 38}; }

void DrawPadShape(float cx, float cy, bool ps, bool nin, unsigned lit, bool psShape) {
    const PadSpots sp = SpotsOf(psShape);
    auto P = [&](float x, float y) { return Gdiplus::PointF(cx + x, cy + y); };
    const Color body = Mix(col::panelHi, col::fg, 0.08f), edge = Alpha(col::fg, 0.55f);
    auto shoulder = [&](float x, float y, float w, float h, float r, float labelY, unsigned code) {
        FillRound(cx + x, cy + y, w, h, r, lit == code ? Alpha(col::gold, 0.35f) : Mix(col::panel, col::fg, 0.06f));
        StrokeRound(cx + x, cy + y, w, h, r, lit == code ? col::gold : edge, 1.6f);
        Text(PadName(code, ps), F_BODY_SEMI, 13, cx + x + w / 2, cy + labelY - 10, lit == code ? col::fg : col::dim, CENTER);
    };
    // Triggers behind the shoulder buttons, then the body over both.
    shoulder(-172, -172, 84, 70, 18, -153, bind::PAD_LT);
    shoulder(88, -172, 84, 70, 18, -153, bind::PAD_RT);
    shoulder(-192, -134, 124, 60, 20, -118, G_LB);
    shoulder(68, -134, 124, 60, 20, -118, G_RB);
    {
        Gdiplus::GraphicsPath path;
        Gdiplus::PointF pts[] = {  // the in-game drawing's outline (sdk/padpic.cpp kBody)
            P(0, -100), P(40, -100), P(70, -104), P(110, -104), P(150, -104), P(184, -96),
            P(196, -62), P(208, -24), P(226, 54), P(226, 108), P(226, 152), P(206, 178),
            P(180, 178), P(152, 178), P(140, 146), P(122, 118), P(108, 97), P(92, 88),
            P(66, 88), P(44, 88), P(22, 88), P(0, 88), P(-22, 88), P(-44, 88),
            P(-66, 88), P(-92, 88), P(-108, 97), P(-122, 118), P(-140, 146), P(-152, 178),
            P(-180, 178), P(-206, 178), P(-226, 152), P(-226, 108), P(-226, 54), P(-208, -24),
            P(-196, -62), P(-184, -96), P(-150, -104), P(-110, -104), P(-70, -104), P(-40, -100),
            P(0, -100)};
        path.AddBeziers(pts, (int)(sizeof pts / sizeof pts[0]));
        path.CloseFigure();
        Gdiplus::SolidBrush b(body);
        g.g->FillPath(&b, &path);
        Gdiplus::Pen pen(edge, 2.f);
        g.g->DrawPath(&pen, &path);
    }
    auto stick = [&](float x, float y, unsigned code) {
        const bool on = lit == code;
        Circle(cx + x, cy + y, 34, Mix(col::hill, col::panel, 0.5f));
        Ring(cx + x, cy + y, 34, on ? col::gold : edge, 1.6f);
        Circle(cx + x, cy + y, 22, on ? Alpha(col::gold, 0.35f) : Mix(col::panel, col::fg, 0.10f));
        Ring(cx + x, cy + y, 22, on ? col::gold : Alpha(col::fg, 0.35f), 1.2f);
    };
    stick(sp.lsx, sp.lsy, G_LS);
    stick(sp.rsx, sp.rsy, G_RS);
    {  // the D-pad
        const bool on = lit == 1;
        const float x = cx + sp.dpx, y = cy + sp.dpy, a = 11, l = 32;
        const Color f = on ? Alpha(col::gold, 0.35f) : Mix(col::panel, col::fg, 0.10f), s = on ? col::gold : edge;
        FillRound(x - a, y - l, 2 * a, 2 * l, 4, f);
        FillRound(x - l, y - a, 2 * l, 2 * a, 4, f);
        StrokeRound(x - a, y - l, 2 * a, 2 * l, 4, s, 1.4f);
        StrokeRound(x - l, y - a, 2 * l, 2 * a, 4, s, 1.4f);
        FillRect(x - a + 1, y - a + 1, 2 * a - 2, 2 * a - 2, f);
    }
    auto pill = [&](float x, unsigned code) {
        const bool on = lit == code;
        FillRound(cx + x - 15, cy - 65, 30, 14, 7, on ? Alpha(col::gold, 0.5f) : Mix(col::panel, col::fg, 0.12f));
        StrokeRound(cx + x - 15, cy - 65, 30, 14, 7, on ? col::gold : edge, 1.2f);
    };
    pill(-28, G_BACK);
    pill(28, bind::PAD_START);
    // Face buttons: Xbox-style places (A bottom, B right, X left, Y top); "Nintendo button layout" swaps them as the
    // game does (A right, B bottom, X top, Y left).
    struct F { unsigned c; float x, y; };
    const F face[] = {{G_A, 0, 30}, {G_B, 30, 0}, {G_X, -30, 0}, {G_Y, 0, -30}};
    const F faceN[] = {{G_A, 30, 0}, {G_B, 0, 30}, {G_X, 0, -30}, {G_Y, -30, 0}};
    for (int i = 0; i < 4; i++) {
        const F& f = nin && !ps ? faceN[i] : face[i];
        const float x = cx + 130 + f.x, y = cy - 36 + f.y;
        const bool on = lit == f.c;
        Circle(x, y, 15, on ? Alpha(col::gold, 0.45f) : Mix(col::panel, col::fg, 0.12f));
        Ring(x, y, 15, on ? col::gold : edge, 1.4f);
        FaceMark(f.c, x, y, 15, ps, on ? col::fg : Alpha(col::fg, 0.85f));
    }
}

// A face button's letter, or PlayStation's drawn symbol (the fonts have none).
void FaceMark(unsigned code, float x, float y, float r, bool ps, const Color& c) {
    if (!ps) {
        const float s = r * 1.05f;
        Text(PadName(code, false), F_BODY_SEMI, s, x, y - s * 0.62f, c, CENTER);
        return;
    }
    const float k = r * 0.45f;
    if (code == G_A) {
        Line(x - k, y - k, x + k, y + k, c, 1.8f);
        Line(x + k, y - k, x - k, y + k, c, 1.8f);
    } else if (code == G_B) {
        Ring(x, y, k * 1.05f, c, 1.8f);
    } else if (code == G_X) {
        StrokeRound(x - k, y - k, 2 * k, 2 * k, 1, c, 1.8f);
    } else {
        const float t = k * 1.15f;
        Line(x, y - t, x + t, y + t * 0.7f, c, 1.8f);
        Line(x + t, y + t * 0.7f, x - t, y + t * 0.7f, c, 1.8f);
        Line(x - t, y + t * 0.7f, x, y - t, c, 1.8f);
    }
}

// The small picture of a button beside its line in the list.
void GuideGlyph(unsigned code, float x, float y, bool ps) {  // (x, y): the glyph's centre
    const Color edge = Alpha(col::fg, 0.7f), fill = Mix(col::panel, col::fg, 0.12f);
    if (code == G_A || code == G_B || code == G_X || code == G_Y) {
        Circle(x, y, 13, fill);
        Ring(x, y, 13, edge, 1.4f);
        FaceMark(code, x, y, 13, ps, col::fg);
    } else if (code == 1) {  // the D-pad
        FillRound(x - 5, y - 13, 10, 26, 2, fill);
        FillRound(x - 13, y - 5, 26, 10, 2, fill);
        StrokeRound(x - 5, y - 13, 10, 26, 2, edge, 1.2f);
        StrokeRound(x - 13, y - 5, 26, 10, 2, edge, 1.2f);
        FillRect(x - 4, y - 4, 8, 8, fill);
    } else if (code == G_LS || code == G_RS) {
        Circle(x, y, 13, fill);
        Ring(x, y, 13, edge, 1.4f);
        Text(code == G_LS ? L"L" : L"R", F_BODY_SEMI, 12, x, y - 8, col::fg, CENTER);
    } else {
        const std::wstring n = code == bind::PAD_START ? (ps ? L"OPT" : L"START") : code == G_BACK ? (ps ? L"SHARE" : L"BACK")
                                                                                                 : PadName(code, ps);
        const float size = n.size() > 2 ? 9.5f : 12, w = std::max(28.f, TextWidth(n, F_BODY_SEMI, size) + 12);
        FillRound(x - w / 2, y - 11, w, 22, 6, fill);
        StrokeRound(x - w / 2, y - 11, w, 22, 6, edge, 1.2f);
        Text(n, F_BODY_SEMI, size, x, y - size * 0.62f, col::fg, CENTER);
    }
}

// Which set of buttons the pad has, for the line under the title.
std::wstring GuidePresetName(const std::vector<std::vector<unsigned>>& pad) {
    auto dflt = bind::Load(true, Settings_Default);
    if (pad == dflt) return L"the standard buttons";
    auto rt = dflt;
    bind::PresetRightTriggerGas(rt);
    if (pad == rt) return L"the \u201CRight trigger = gas\u201D buttons";
    return L"your own buttons";
}

void GuideScreen() {
    const bool ps = A.guidePs == 1;
    const bool psShape = ps || g_guidePsShape;
    const PadSpots sp = SpotsOf(psShape);
    const bool nin = Settings_Get("controls.nintendo_layout") == std::string("1");
    const bool tilt = Settings_Get("controls.steer_source") == std::string("motion");
    const auto pad = bind::Load(true, Settings_Get);
    const float cx = 640, cy = 398;

    Eyebrow(L"Controller", 84, 78);
    Text(L"What each button does", F_DISPLAY, 40, 84, 96, col::fg);
    Text(L"In a race, with " + GuidePresetName(pad) + L". Change them on the Controls page; this picture follows.",
         F_BODY, 14, 84, 146, col::dim);

    // Button names: Xbox-style or PlayStation.
    int styleIdx = g.focusCount;
    {
        std::vector<std::wstring> labels = {L"Xbox-style", L"PlayStation"};
        float sw = 0;
        for (auto& l : labels) sw += TextWidth(l, F_BODY_SEMI, 14) + 32;
        const float sx = 1280 - 84 - sw, sy = 96;
        TakeFocus(sx, sy, sw, 34);
        Text(L"Button names", F_BODY_SEMI, 14, sx - 12, sy + 8, col::dim, RIGHT);
        int sel = ps ? 1 : 0;
        if (Seg(labels, &sel, sx, sy, styleIdx)) A.guidePs = sel;
        if (nin && !ps)  // the game then takes the letters as printed on a Switch 2 Pro: the picture places them so
            Text(L"Nintendo button layout is on: letters as printed on a Switch 2 Pro", F_BODY, 12, 1280 - 84, sy + 44, col::dim, RIGHT);
    }

    // Light: the lowest labels and the two menu lines sit where the backdrop's ridge and trees are, so the whole
    // picture gets a soft sheet behind it (drawn first). Dark's ridge is dark already.
    if (ui::Theme()) {
        FillRound(48, cy - 186, 1280 - 96, 436, 10, Alpha(col::panel, 0.72f));
        StrokeRound(48, cy - 186, 1280 - 96, 436, 10, Alpha(col::fg, 0.08f), 1.f);
    }

    // The list: a glyph, what it does, and a thin line to the button.
    struct Item { unsigned code; GuideEntry e; float ax, ay; };  // (ax, ay): where its line meets the pad
    std::vector<Item> left, right, bottom;
    {
        GuideEntry ls;
        ls.title = tilt ? L"Steer (or tilt the pad)" : L"Steer";
        ls.detail = tilt ? L"L3 + R3 together: this is level" : L"Up / down: lean the truck in the air";
        GuideEntry dp;
        dp.title = L"Menus: move";
        dp.detail = L"Up is the turbo too";
        GuideEntry rs;
        rs.title = L"Lean the truck in the air";
        rs.detail = L"Up / down, like the left stick";
        // Lines meet the stick and the D-pad at their left edges; the higher of the two is listed first.
        const Item lsItem{G_LS, ls, sp.lsx - 20, sp.lsy}, dpItem{1, dp, sp.dpx - 24, sp.dpy};
        left = {{bind::PAD_LT, GuideFor(bind::PAD_LT, pad, ps), -164, -153},
                {G_LB, GuideFor(G_LB, pad, ps), -184, -118},
                psShape ? dpItem : lsItem,
                psShape ? lsItem : dpItem};
        right = {{bind::PAD_RT, GuideFor(bind::PAD_RT, pad, ps), 164, -153},
                 {G_RB, GuideFor(G_RB, pad, ps), 184, -118},
                 {G_Y, GuideFor(G_Y, pad, ps), 144, -70},
                 {G_B, GuideFor(G_B, pad, ps), 174, -36},
                 {G_A, GuideFor(G_A, pad, ps), 144, -2},
                 {G_X, GuideFor(G_X, pad, ps), (nin && !ps) ? 112.f : 100.f, (nin && !ps) ? -26.f : -21.f},
                 {G_RS, rs, 82, 50}};
        bottom = {{G_BACK, GuideFor(G_BACK, pad, ps), -28, -58}, {bind::PAD_START, GuideFor(bind::PAD_START, pad, ps), 28, -58}};
        // A stick click with a job of its own says so.
        for (Item* it : {psShape ? &left[3] : &left[2], &right[6]}) {
            GuideEntry c = GuideFor(it->code, pad, ps);
            if (!c.unused) it->e.detail = L"Click: " + c.title;
        }
    }
    unsigned lit = 0;
    auto entry = [&](const Item& it, float x, float y, bool toLeft) {
        // toLeft: the text is right-aligned at x (the left column), the glyph past its end.
        const float tw = 236;
        const float gx = toLeft ? x - 14 : x + 14, tx = toLeft ? x - 36 : x + 36;
        const Color tc = it.e.unused ? col::dim : col::fg;
        float ts = FitSize(it.e.title, F_BODY_SEMI, 16, tw);
        // Larger launcher text draws the title bigger (ui.cpp Big: sizes up to 16 grow): it stays centred on its
        // glyph, and the detail line moves down by as much as the title grew, so the two never overlap.
        const float grew = std::max(0.f, (ts <= 16 ? ts * std::max(1.f, g.textBoost) : ts) - 16);
        Text(it.e.title, F_BODY_SEMI, ts, tx, y - grew * 0.5f, tc, toLeft ? RIGHT : LEFT);
        if (!it.e.detail.empty()) {
            float ds = FitSize(it.e.detail, F_BODY, 13, tw);
            Text(it.e.detail, F_BODY, ds, tx, y + 21 + grew * 0.6f, col::dim, toLeft ? RIGHT : LEFT);
        }
        GuideGlyph(it.code, gx, y + 10, ps);
        if (Hover(toLeft ? x - 36 - tw : x, y - 6, tw + 36, 46)) lit = it.code;
    };
    // The pad, then the lines from the list to its buttons, then the list.
    static unsigned litWas;  // the row the mouse was over (the pad is drawn before the list)
    DrawPadShape(cx, cy, ps, nin, litWas, psShape);
    const float lx = cx - 300, rx = cx + 300;
    const float ly[] = {cy - 186, cy - 124, cy - 52, cy + 20};
    const float ry[] = {cy - 186, cy - 128, cy - 70, cy - 12, cy + 46, cy + 104, cy + 162};
    const Color lc = Alpha(col::fg, 0.32f), dot = Alpha(col::fg, 0.7f);
    for (size_t i = 0; i < left.size(); i++) {
        Line(lx + 2, ly[i] + 10, cx + left[i].ax, cy + left[i].ay, lc, 1.2f);
        Circle(cx + left[i].ax, cy + left[i].ay, 2.5f, dot);
    }
    for (size_t i = 0; i < right.size(); i++)
        if (right[i].ax != 0) {
            if (right[i].code == G_X && !(nin && !ps)) {
                // Route X cleanly between RS and A below the A circle instead of grazing it.
                Line(cx + right[i].ax, cy + right[i].ay, cx + 108, cy + 34, lc, 1.2f);
                Line(cx + 108, cy + 34, rx - 2, ry[i] + 10, lc, 1.2f);
            } else {
                Line(rx - 2, ry[i] + 10, cx + right[i].ax, cy + right[i].ay, lc, 1.2f);
            }
            Circle(cx + right[i].ax, cy + right[i].ay, 2.5f, dot);
        }
    const float by = cy + 188;
    for (int i = 0; i < 2; i++) {
        Line(cx + bottom[i].ax, cy + bottom[i].ay, cx + bottom[i].ax, by - 2, lc, 1.2f);
        Circle(cx + bottom[i].ax, cy + bottom[i].ay, 2.5f, dot);
    }
    for (size_t i = 0; i < left.size(); i++) entry(left[i], lx, ly[i], true);
    for (size_t i = 0; i < right.size(); i++) entry(right[i], rx, ry[i], false);
    entry(bottom[0], cx - 32, by, true);
    entry(bottom[1], cx + 32, by, false);
    if (lit != litWas) g_dirty = true;
    litWas = lit;

    // The two menus, said once in plain words.
    {
        const float nx = 84, ny = cy + 96, nw = 250;
        float y = ny;
        y += TextWrap(L"Nice Crash menu: display, sound and controls, any time. Hold " + PadName(bind::PAD_START, ps) +
                          L", or press Esc on the keyboard.",
                      F_BODY, 13, nx, y, nw, col::dim, 1.45f) + 8;
        std::wstring home;
        for (unsigned c : pad[bind::HOME])
            if (!(c == G_BACK && Settings_Get("controls.back_menu") == std::string("1")))
                home += (home.empty() ? L"" : L" or ") + (bind::WheelCode(c) ? L"Wheel " + std::to_wstring(c - bind::WHEEL_FIRST + 1) : PadName(c, ps));
        TextWrap(L"Wii HOME menu: the original game\u2019s own menu. " +
                     (home.empty() ? std::wstring(L"No pad button opens it now.") : L"On the pad: " + home + L"."),
                 F_BODY, 13, nx, y, nw, col::dim, 1.45f);
    }

    // Footer, at the window's bottom edge.
    const float fy = g.viewB - 26 - 44;
    float bw;
    const float doneW = TextWidth(L"DONE", F_DISPLAY, 17, 0.12f) + 52, doneX = 1280 - 56 - doneW;
    float lw;
    if (Link(L"Change buttons", 84, fy + 10, 15, col::tilt, true, &lw)) GoButtons();
    Text(L"Keyboard keys are on the Controls page too.", F_BODY, 13, 84 + lw + 24, fy + 13, col::dim);
    int doneIdx = g.focusCount;
    if (Button2(L"Done", doneX, fy, &bw)) {
        if (A.guideFrom == SETTINGS) GoPage(P_CONTROLS);
        else Go(A.guideFrom);
    }
    DefaultFocus(doneIdx);
    (void)styleIdx;
    if ((g.in.back || g.in.rclick) && !g.consumed) {
        g.consumed = true;
        if (A.guideFrom == SETTINGS) GoPage(P_CONTROLS);
        else Go(A.guideFrom);
    }
}

// ---------------------------------------------------------------- choosing a file or folder

void BrowseScreen() {
    browse::Result r = browse::Draw();
    DefaultFocus(browse::DefaultIndex());
    if (r.what == browse::Result::CHANGED) A.pendingFocus = true;
    if (r.what == browse::Result::PICKED || r.what == browse::Result::CANCELLED) {
        if (A.browseFrom == SETTINGS) GoPage(A.page);
        else Go(A.browseFrom);
        if (r.what == browse::Result::PICKED && A.browsePicked) A.browsePicked(r.path);
    }
}

// ---------------------------------------------------------------- frame and window

long long g_tStart, g_tBack, g_tScreen;
void Frame(Gdiplus::Graphics* gr, int w, int h, const Input& in) {
    LARGE_INTEGER qs; QueryPerformanceCounter(&qs); g_tStart = qs.QuadPart;
    g_frameNo++;
    ui::SetTheme(IsLightTheme() ? 1 : 0);
    TrackPadGlyphs();
    Input none;  // while a disc image is unpacked, the screen underneath takes no input
    BeginFrame(gr, w, h, (float)Now(), DiscJobRunning() ? none : in);
    // Text size (launcher.text_size): Auto makes small text larger once the window shrinks the canvas below 80%
    // (a 1024x576 window; an 800x480 screen is 62%), where 13-unit help lines fall under 10 pixels.
    {
        const std::string ts = Settings_Get("launcher.text_size");
        if (!g_winLightInit) RefreshWinTheme();
        const int winTs = (g_uiShot && getenv("NICECRASH_UISHOT_TEXTSCALE")) ? atoi(getenv("NICECRASH_UISHOT_TEXTSCALE"))
                                                                             : g_winTextScale;
        // Auto also follows Windows Settings > Accessibility > Text size (TextScaleFactor): the middle size, 1.15,
        // from 115%, and large from 135%.
        g.textBoost = ts == "large" || (ts != "normal" && (g.scale < 0.8f || winTs >= 135)) ? 1.3f
                    : ts != "normal" && winTs >= 115                                        ? 1.15f
                                                                                            : 1.f;
    }
    gr->ResetTransform();
    {
        Gdiplus::SolidBrush b(col::skyMid);
        gr->FillRectangle(&b, 0, 0, w, h);
    }
    gr->TranslateTransform(g.ox, g.oy);
    gr->ScaleTransform(g.scale, g.scale);
    if (A.screen == HOME) Backdrop([](float L, float sx) {
        g_runL = L;
        g_runSx = sx;
        truckrun::Draw(L, sx);
    });
    else Backdrop();
    LARGE_INTEGER qa; QueryPerformanceCounter(&qa); g_tBack = qa.QuadPart;
    TitleBar();
    switch (A.screen) {
    case HOME: HomeScreen(); break;
    case DISC: DiscScreen(); break;
    case FIRSTRUN: FirstRunScreen(); break;
    case SETTINGS: SettingsScreen(); break;
    case BROWSE: BrowseScreen(); break;
    case PADGUIDE: GuideScreen(); break;
    case FUNFACTS: FunFactsScreen(); break;
    }
    LARGE_INTEGER qb; QueryPerformanceCounter(&qb); g_tScreen = qb.QuadPart;
    DrawDiscJob();
    TellDamagedSettings();
    DrawToast();
    DrawTitleTip();
    if (A.wantFocus >= 0) { g.focus = A.wantFocus; A.wantFocus = -1; }
    EndFrame();
}

// Back buffer: a 32-bit DIB that GDI+ draws into.
struct BackBuffer {
    HDC dc = nullptr;
    HBITMAP bmp = nullptr, old = nullptr;
    void* bits = nullptr;
    int w = 0, h = 0;
    void Ensure(HDC ref, int nw, int nh) {
        if (nw == w && nh == h && dc) return;
        Free();
        w = nw;
        h = nh;
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof bi.bmiHeader;
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        dc = CreateCompatibleDC(ref);
        bmp = CreateDIBSection(ref, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        old = (HBITMAP)SelectObject(dc, bmp);
    }
    void Free() {
        if (dc) { SelectObject(dc, old); DeleteObject(bmp); DeleteDC(dc); }
        dc = nullptr;
        bmp = nullptr;
    }
} BB;

Input g_in;           // mouse state, accumulated between frames
bool g_mouseTracked = false;

// Keyboard and pad presses are queued and handed to the UI one per frame, so presses that arrive during a slow
// frame stay separate and in order.
enum Nav { N_UP, N_DN, N_LEFT, N_RIGHT, N_ACCEPT, N_BACK, N_START, N_SETTINGS, N_RESET, N_PREV, N_NEXT };
const int N_HELD = 0x100;  // a repeat of a key, D-pad or stick still held, not a new press
std::vector<int> g_nav;
// After a pad or key press, the mouse must really move (kMouseWake pixels from where it was) before hovering takes the
// highlight back: an unused mouse or air-mouse remote that drifts by a pixel (seen on a Batocera box, whose pointer is
// hidden) otherwise keeps pulling the highlight to wherever the hidden pointer sits.
bool g_navLock;
int g_lockX, g_lockY, g_mouseX, g_mouseY;
const int kMouseWake = 40;
// NICECRASH_NAVLOG=<file>: every change of the pad, every press handed to a screen and every slow frame, with times.
void NavLog(const char* fmt, ...) {
    static FILE* f = getenv("NICECRASH_NAVLOG") ? fopen(getenv("NICECRASH_NAVLOG"), "w") : nullptr;
    if (!f) return;
    fprintf(f, "%.3f ", Now());
    va_list a;
    va_start(a, fmt);
    vfprintf(f, fmt, a);
    va_end(a);
    fputc('\n', f);
    fflush(f);
}
void PushNav(int n) {
    NavLog("push %d%s (queued %d)", n & ~N_HELD, n & N_HELD ? " held" : "", (int)g_nav.size());
    if ((n & N_HELD) && !g_nav.empty()) return;  // slower to draw than to repeat: nothing left over after the release
    if (g_nav.size() < 16) g_nav.push_back(n);
    g_navLock = true;
    g_lockX = g_mouseX;
    g_lockY = g_mouseY;
}
void ApplyNav(Input& in, int n) {
    switch (n) {
    case N_UP: in.up = true; break;
    case N_DN: in.dn = true; break;
    case N_LEFT: in.left = true; break;
    case N_RIGHT: in.right = true; break;
    case N_ACCEPT: in.accept = true; break;
    case N_BACK: in.back = true; break;
    case N_START: in.start = true; break;
    case N_SETTINGS: in.settings = true; break;
    case N_RESET: in.reset = true; break;
    case N_PREV: in.prevTab = true; break;
    case N_NEXT: in.nextTab = true; break;
    }
}

// Settings, Up/Down past the ends of a page: on to the next or previous page. A held key stops at the end, and a new
// press goes on. "Back to home" sits between the last page and the first. True: the page turned.
bool SettingsFlow(Input& in, bool held) {
    if (A.screen != SETTINGS || A.flowFirst < 0 || in.up == in.dn) return false;
    const int f = g.focus, last = P_COUNT - 1;
    auto turn = [&](int p, bool end) {
        in.up = in.dn = false;
        g.focusVisible = true;
        GoPage(p);
        A.flowEnd = end;
        A.pendingFocus = false;
        A.resetFocus = true;  // this frame already draws the new page
        return true;
    };
    auto stay = [&](int focus) {
        in.up = in.dn = false;
        g.focusVisible = true;
        g.focus = focus;
        return false;
    };
    if (in.dn) {
        if (A.flowBack >= 0 && f == A.flowBack) return A.page == last ? turn(0, false) : stay(A.flowFirst);
        if (f >= A.flowLast) return held ? stay(f) : A.page < last ? turn(A.page + 1, false) : A.flowBack >= 0 ? stay(A.flowBack) : turn(0, false);
        return false;
    }
    if (A.flowBack >= 0 && f == A.flowBack) return A.page == last ? stay(A.flowRow) : turn(A.page > 0 ? A.page - 1 : last, true);
    if (f == A.flowFirst) return held ? stay(f) : A.page > 0 ? turn(A.page - 1, true) : A.flowBack >= 0 ? stay(A.flowBack) : turn(last, true);
    return false;
}

// Before each frame: a screen that just opened gets one frame without key input to put its default focus in place;
// otherwise the next queued press goes in. True: this frame settles the focus.
bool SettleOrNav(Input& in) {
    bool settling = A.resetFocus || A.pendingFocus;
    A.resetFocus = settling;
    A.pendingFocus = false;
    if (!settling && !g_nav.empty()) {
        int n = g_nav.front();
        g_nav.erase(g_nav.begin());
        ApplyNav(in, n & ~N_HELD);
        NavLog("nav %d: page %d focus %d of %d%s", n & ~N_HELD, A.page, g.focus, g.focusCount, in.moved ? " MOUSE" : "");
        settling = SettingsFlow(in, (n & N_HELD) != 0);
    }
    return settling;
}

double g_nextFull = 0;

// Screens that change on their own every frame (spinners, timers, a fading toast) repaint fully while they do.
bool ContinuousFull() {
    if (A.screen == FIRSTRUN || DiscJobRunning()) return true;
    if (A.screen == HOME) {  // "Enhance my game" progress in the background (and its "ready" toast)
        tasks::Checklist c = tasks::Snapshot();
        if (c.kind == 1 && c.running) return true;
    }
    if (update::InstallProgress().Busy() || update::Get().state == update::CHECKING) return true;
    if (A.screen == DISC && tasks::DiscScanRunning()) return true;
    if (!A.toast.empty() && Now() < A.toastUntil + 0.1) return true;
    if (Now() < g_slideUntil) return true;
    if (A.screen == SETTINGS && A.page == P_BUILDS && tasks::BuildDiskUse() < 0) return true;
    if (A.screen == SETTINGS && A.page == P_WIIMOTE && wiistatus_live().running) return true;  // the live tilt gauge
    return false;
}

// Clears the one-frame events once a frame has had them. A finger that lifted leaves no pointer behind: nothing stays
// highlighted under where it was.
void ClearFrameEvents() {
    Input keep;
    keep.mx = g_in.mx;
    keep.my = g_in.my;
    keep.down = g_in.down;
    keep.touch = g_in.touch && g_in.down;
    if (g_in.touch && !g_in.down) keep.mx = keep.my = -10000;
    g_in = keep;
}

// Window-pixel rectangle from canvas units, padded by 2 px.
RECT CanvasToWindow(float x0, float y0, float x1, float y1) {
    RECT r;
    r.left = (LONG)floorf(g.ox + x0 * g.scale) - 2;
    r.top = (LONG)floorf(g.oy + y0 * g.scale) - 2;
    r.right = (LONG)ceilf(g.ox + x1 * g.scale) + 2;
    r.bottom = (LONG)ceilf(g.oy + y1 * g.scale) + 2;
    return r;
}

// What moves on Home right now: the truck and its dust, and the emblem's turning star ring.
std::vector<RECT> MovingAreas() {
    std::vector<RECT> r;
    float x0, y0, x1, y1;
    if (truckrun::Bounds(g_runL, g_runSx, &x0, &y0, &x1, &y1)) r.push_back(CanvasToWindow(x0, y0, x1, y1));
    // The star ring turns 11 degrees a second: repainting it 10 times a second looks the same as 30 and costs a third.
    static int tick = 0;
    if (tick++ % 3 == 0) {
        const float heroCx = 1280 - 60 - 225;
        r.push_back(CanvasToWindow(heroCx - 190, 62, heroCx + 190, 64 + 378));
    }
    return r;
}

// full = repaint the whole window; otherwise only the moving areas (Home animation), before and after this step.
void Render(HWND hw, bool full = true) {
    static bool inRender;
    RECT rc;
    GetClientRect(hw, &rc);
    int w = std::max(1, (int)rc.right), h = std::max(1, (int)rc.bottom);
    HDC wdc = GetDC(hw);
    if (inRender) {  // a WM_PAINT from a message loop run inside the frame: the last picture, no new frame
        if (BB.dc) BitBlt(wdc, 0, 0, std::min(w, BB.w), std::min(h, BB.h), BB.dc, 0, 0, SRCCOPY);
        ReleaseDC(hw, wdc);
        return;
    }
    inRender = true;
    const Screen screen0 = A.screen;
    const int page0 = A.page, focus0 = g.focus;
    bool keyNav = false, keyLR = false, tabbed = false, accepted = false, backed = false, clicked = false, consumed = false;
    if (BB.w != w || BB.h != h || A.resetFocus || A.pendingFocus || !g_nav.empty()) full = true;
    BB.Ensure(wdc, w, h);
    bool acted = false;  // this frame had a press or a click: what it changed may only show in the next one
    std::vector<RECT> dirty;
    if (!full) dirty = MovingAreas();  // where things were
    AdvanceAnimation();
    if (!full) {
        std::vector<RECT> now = MovingAreas();  // where they are now
        dirty.insert(dirty.end(), now.begin(), now.end());
    }
    // A page that just opened is drawn once unseen, to find its rows and put the highlight on the right one, and then
    // for real. (It used to be shown as it was, with the highlight where the old page had it, until the next repaint
    // up to 2 s later: Down then seemed to go up, or to skip the first row.)
    for (int pass = 0; pass < 4; pass++) {
        Input in = g_in;
        if (pass) {  // the mouse's events were handed over in the first pass
            in = Input();
            in.mx = g_in.mx, in.my = g_in.my, in.down = g_in.down, in.touch = g_in.touch;
        }
        // Applied at frame start, so the rest of the old screen's frame can't take the new screen's focus.
        bool settling = SettleOrNav(in);
        acted |= in.up || in.dn || in.left || in.right || in.accept || in.back || in.start || in.settings || in.prevTab ||
                 in.nextTab || in.reset || in.pressed || in.released || in.rclick || in.wheel != 0;
        keyNav |= in.up || in.dn || in.left || in.right;
        keyLR |= in.left || in.right;
        tabbed |= in.prevTab || in.nextTab;  // on Settings they turn the page; on Fun facts they jump 3 cards
        accepted |= in.accept || in.start;
        backed |= in.back || in.rclick;
        clicked |= in.released;
        Gdiplus::Graphics gr(BB.dc);
        if (settling && pass < 3) {
            Gdiplus::Region none;
            none.MakeEmpty();
            gr.SetClip(&none);
            Frame(&gr, w, h, in);
            A.resetFocus = false;  // even if the screen had nothing to focus
            continue;
        }
        if (!full) {
            Gdiplus::Region clip;
            clip.MakeEmpty();
            for (auto& r : dirty) clip.Union(Gdiplus::Rect(r.left, r.top, r.right - r.left, r.bottom - r.top));
            gr.SetClip(&clip);
        }
        LARGE_INTEGER q0, q1, fq;
        QueryPerformanceCounter(&q0);
        Frame(&gr, w, h, in);
        consumed |= g.consumed;
        QueryPerformanceCounter(&q1);
        QueryPerformanceFrequency(&fq);
        static double tSum = 0;
        static int tN = 0;
        static double tB = 0, tS = 0;
        if (!full && getenv("NICECRASH_FRAMETIME")) {  // debugging: average partial-frame time
            tSum += (double)(q1.QuadPart - q0.QuadPart) * 1000 / fq.QuadPart;
            tB += (double)(g_tBack - g_tStart) * 1000 / fq.QuadPart;
            tS += (double)(g_tScreen - g_tBack) * 1000 / fq.QuadPart;
            if (++tN % 100 == 0) {
                if (FILE* df = fopen(getenv("NICECRASH_FRAMETIME"), "a")) {
                    fprintf(df, "partial frame %.2f ms (backdrop %.2f, screen %.2f; %d frames)\n", tSum / tN, tB / tN,
                            tS / tN, tN);
                    fclose(df);
                }
            }
        }
        if (settling) A.resetFocus = false;
        break;
    }
    if (full) {
        BitBlt(wdc, 0, 0, w, h, BB.dc, 0, 0, SRCCOPY);
    } else {
        for (auto& r : dirty) {
            RECT c;
            RECT all{0, 0, w, h};
            if (IntersectRect(&c, &r, &all))
                BitBlt(wdc, c.left, c.top, c.right - c.left, c.bottom - c.top, BB.dc, c.left, c.top, SRCCOPY);
        }
    }
    ReleaseDC(hw, wdc);
    // A sound cue for what this frame did (launcher.ui_sounds; UiCue decides whether it sounds at all). The mouse
    // moving over things is no cue; its clicks are.
    if (acted) {
        int cue = -1;
        if (A.screen != screen0) cue = A.screen == HOME || screen0 == FUNFACTS ? uisound::BACK : uisound::CONFIRM;
        else if (A.screen == SETTINGS && A.page != page0) cue = uisound::TAB;
        else if (consumed && backed) cue = uisound::BACK;
        else if (g.focus != focus0 && (keyNav || tabbed) && g.focusVisible) cue = uisound::MOVE;
        else if (consumed && (accepted || clicked || keyLR)) cue = uisound::CONFIRM;
        if (cue >= 0) UiCue((uisound::Cue)cue);
    }
    g_dirty = acted || A.pendingFocus || A.resetFocus;
    ClearFrameEvents();
    inRender = false;
    if (g_afterRender) {
        std::function<void()> fn = std::move(g_afterRender);
        g_afterRender = nullptr;
        fn();
        g_dirty = true;
    }
}

// XInput, loaded at run time (xinput1_4.dll ships with Windows 10+).
typedef DWORD(WINAPI* XInputGetStateFn)(DWORD, XINPUT_STATE*);
XInputGetStateFn g_xget = nullptr;
void LoadXInput() {
    if (HMODULE x = LoadLibraryA("xinput1_4.dll")) g_xget = (XInputGetStateFn)GetProcAddress(x, "XInputGetState");
}
WORD g_padPrev = 0;
float g_stickRepeat = 0;
int g_stickDir = 0;
struct PadSnap : XINPUT_STATE {
    unsigned wheel = 0;  // a steering wheel's own buttons, by number (bind::WHEEL_FIRST)
    PadSnap() : XINPUT_STATE{} {}
};
int PadDir(const XINPUT_STATE& s);

// Steering wheels and pads that only DirectInput shows, read as the game reads them (sdk/input.cpp): their buttons,
// D-pad and a pad's left stick work here like an XInput pad's, and any wheel button can be picked on the Controls page.
// DirectInput shows a PlayStation pad that no tool turns into an Xbox one, and, under Wine, a pad plugged in after Wine
// started: Wine gives XInput only the pads that were there at its start. Finding them is slow, so they have a thread
// of their own. A wheel's turn and its pedals do nothing here.
std::atomic<bool> g_padWatch{false}, g_wheelThere{false};
std::atomic<unsigned> g_wheelBits{0}, g_wheelOwn{0}, g_diStick{0};  // stick: x in the low 16 bits, y in the high
std::atomic<bool> g_uiTest{false};  // --ui-shot: no window, no focus
struct DiDev {
    IDirectInputDevice8A* dev;
    GUID inst;
    DWORD product;  // product id << 16 | vendor id
    bool isWheel;
    wheel::State state;
    bool clicks;  // its buttons 11 and 12 are the stick clicks (dipad::HasClicks)
};
BOOL CALLBACK SeenDi(LPCDIDEVICEINSTANCEA inst, LPVOID arg) {
    ((std::vector<DIDEVICEINSTANCEA>*)arg)->push_back(*inst);
    return DIENUM_CONTINUE;
}
// Adds the game controllers DirectInput lists that aren't read yet, as the game picks them (sdk/input.cpp, EnumPad).
void FindDi(IDirectInput8A* di, std::vector<DiDev>& devs) {
    std::vector<DIDEVICEINSTANCEA> seen;
    di->EnumDevices(DI8DEVCLASS_GAMECTRL, SeenDi, &seen, DIEDFL_ATTACHEDONLY);
    for (const DIDEVICEINSTANCEA& inst : seen) {
        if (devs.size() >= 4) break;
        const DWORD type = GET_DIDEVICE_TYPE(inst.dwDevType), product = inst.guidProduct.Data1;
        bool skip = product == 0x2069057E;  // a Switch 2 Pro Controller: the game reads it another way (sdk/motionhid.cpp)
        if (type == DI8DEVTYPE_SUPPLEMENTAL)  // a pad's media keys or settings channel, under the pad's product id
            for (const DIDEVICEINSTANCEA& o : seen) skip |= o.guidProduct.Data1 == product && GET_DIDEVICE_TYPE(o.dwDevType) != DI8DEVTYPE_SUPPLEMENTAL;
        for (const DiDev& d : devs) skip |= IsEqualGUID(d.inst, inst.guidInstance) != 0;
        IDirectInputDevice8A* d = nullptr;
        if (skip || FAILED(di->CreateDevice(inst.guidInstance, &d, nullptr))) continue;
        if (IsXInputDevice(d) || FAILED(d->SetDataFormat(&g_joyFormat))) {  // an Xbox-type one is read through XInput
            d->Release();
            continue;
        }
        d->SetCooperativeLevel(A.hwnd, DISCL_BACKGROUND | DISCL_NONEXCLUSIVE);
        DiDev n{d, inst.guidInstance, product, type == DI8DEVTYPE_DRIVING, {}, dipad::HasClicks(type, product)};
        DIDEVCAPS caps{};
        caps.dwSize = sizeof caps;
        d->GetCapabilities(&caps);
        if (n.isWheel) {
            n.state.Init(product, (int)caps.dwAxes);
        } else {
            DIPROPRANGE r{};  // every axis -32768..32767, as XInput's sticks
            r.diph.dwSize = sizeof r;
            r.diph.dwHeaderSize = sizeof(DIPROPHEADER);
            r.diph.dwHow = DIPH_DEVICE;
            r.lMin = -32768;
            r.lMax = 32767;
            d->SetProperty(DIPROP_RANGE, &r.diph);
        }
        d->Acquire();
        tasks::LogLine("[launcher] %s %04X:%04X \"%s\", %u buttons", n.isWheel ? "steering wheel" : "DirectInput pad",
                       (unsigned)(product & 0xFFFF), (unsigned)(product >> 16), inst.tszProductName, (unsigned)caps.dwButtons);
        devs.push_back(n);
    }
}
DWORD WINAPI WheelReader(void*) {
    IDirectInput8A* di = nullptr;
    std::vector<DiDev> devs;
    wheel::Fake fake;  // NICECRASH_FAKEWHEEL (testing)
    const bool faking = getenv("NICECRASH_FAKEWHEEL") != nullptr;
    const ULONGLONG t0 = GetTickCount64();
    if (!faking) {
        HMODULE m = LoadLibraryA("dinput8.dll");
        typedef HRESULT(WINAPI * Create_t)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
        Create_t create = m ? (Create_t)(void*)GetProcAddress(m, "DirectInput8Create") : nullptr;
        if (!create || FAILED(create(GetModuleHandleA(nullptr), DIRECTINPUT_VERSION, kIID_IDirectInput8A, (void**)&di, nullptr)))
            return 0;
        BuildJoyFormat();
        dipad::LoadMap();
    }
    UINT devices = ~0u;
    int looks = 0;  // a new device can be listed a moment after the count changes: look a few times
    ULONGLONG lookAt = 0;
    for (;;) {
        bool there = false;
        unsigned bits = 0, own = 0;
        SHORT lx = 0, ly = 0;
        if (faking) {
            DIJOYSTATE js{};
            there = fake.Read((unsigned)((GetTickCount64() - t0) * 60 / 1000), &js);
            if (there) bits = fake.state.Buttons(js, &own);
        } else {
            if (g_padWatch) {  // look only when something was plugged in or out
                UINT n = 0;
                GetRawInputDeviceList(nullptr, &n, sizeof(RAWINPUTDEVICELIST));
                const ULONGLONG now = GetTickCount64();
                if (n != devices) devices = n, looks = 3, lookAt = now;
                if (looks && now >= lookAt) {
                    looks--;
                    lookAt = now + 1000;
                    FindDi(di, devs);
                }
            }
            for (size_t i = 0; i < devs.size();) {
                DiDev& d = devs[i];
                DIJOYSTATE js{};
                d.dev->Poll();
                HRESULT hr = d.dev->GetDeviceState(sizeof js, &js);
                if (hr == DIERR_INPUTLOST || hr == DIERR_NOTACQUIRED) {
                    d.dev->Acquire();
                    hr = d.dev->GetDeviceState(sizeof js, &js);
                }
                if (FAILED(hr)) {  // unplugged
                    d.dev->Release();
                    devs.erase(devs.begin() + i);
                    devices = ~0u;
                    continue;
                }
                there = true;
                if (d.isWheel) {
                    unsigned o;
                    bits |= d.state.Buttons(js, &o);
                    own |= o;
                } else {
                    dipad::Read r;
                    dipad::FromState(js, d.product, d.clicks, &r);
                    bits |= r.buttons | (r.lt ? bind::PAD_LT : 0) | (r.rt ? bind::PAD_RT : 0);
                    if (abs(r.lx) > abs(lx)) lx = r.lx;
                    if (abs(r.ly) > abs(ly)) ly = r.ly;
                }
                i++;
            }
        }
        g_wheelBits = bits;
        g_wheelOwn = own;
        g_diStick = (unsigned)(WORD)lx | (unsigned)(WORD)ly << 16;
        g_wheelThere = there;
        // The game has the devices while the launcher is hidden. With none, a quarter second keeps a new one quick.
        Sleep(there ? (g_padWatch ? 5 : 50) : (g_padWatch ? 250 : 1000));
    }
}
// Every connected pad as one, with the DirectInput ones' buttons added: whichever is picked up works the launcher.
bool ReadPads(PadSnap* s) {
    *s = PadSnap();
    static DWORD askAt[4], capsAt[4];
    static bool xWheel[4];
    static auto caps = (DWORD(WINAPI*)(DWORD, DWORD, XINPUT_CAPABILITIES*))(void*)GetProcAddress(GetModuleHandleA("xinput1_4.dll"), "XInputGetCapabilities");
    bool there = false;
    for (DWORD i = 0; g_xget && i < 4; i++) {
        const DWORD now = GetTickCount() | 1;
        if (askAt[i] && now - askAt[i] < 1000) continue;  // asking for a pad that isn't there is slow
        PadSnap p = PadSnap();
        if (g_xget(i, &p) != ERROR_SUCCESS) {
            askAt[i] = now;
            capsAt[i] = 0;
            continue;
        }
        askAt[i] = 0;
        there = true;
        if (caps && (!capsAt[i] || now - capsAt[i] > 3000)) {
            XINPUT_CAPABILITIES c{};
            capsAt[i] = now;
            xWheel[i] = caps(i, 0, &c) == ERROR_SUCCESS && c.SubType == XINPUT_DEVSUBTYPE_WHEEL;
        }
        XINPUT_GAMEPAD &a = s->Gamepad, &b = p.Gamepad;
        a.wButtons |= b.wButtons;
        if (xWheel[i]) continue;  // its steering and pedals are the stick and triggers, and the game keeps them
        a.bLeftTrigger = std::max(a.bLeftTrigger, b.bLeftTrigger);
        a.bRightTrigger = std::max(a.bRightTrigger, b.bRightTrigger);
        if (abs(b.sThumbLX) > abs(a.sThumbLX)) a.sThumbLX = b.sThumbLX;
        if (abs(b.sThumbLY) > abs(a.sThumbLY)) a.sThumbLY = b.sThumbLY;
    }
    if (g_wheelThere) {
        there = true;
        const unsigned b = g_wheelBits;
        s->Gamepad.wButtons |= (WORD)(b & ~(bind::PAD_LT | bind::PAD_RT));
        if (b & bind::PAD_LT) s->Gamepad.bLeftTrigger = 255;
        if (b & bind::PAD_RT) s->Gamepad.bRightTrigger = 255;
        s->wheel = g_wheelOwn;
        const unsigned st = g_diStick;  // a DirectInput pad's left stick
        const SHORT lx = (SHORT)(st & 0xFFFF), ly = (SHORT)(st >> 16);
        if (abs(lx) > abs(s->Gamepad.sThumbLX)) s->Gamepad.sThumbLX = lx;
        if (abs(ly) > abs(s->Gamepad.sThumbLY)) s->Gamepad.sThumbLY = ly;
    }
    return there;
}

// The pad drives the launcher only while it has the focus. In a Batocera run under Wine (lib/kiosk.h) Wine may never
// report our window as foreground: there it also counts when no window or Wine's desktop window is foreground, or until
// Wine first reports ours, as long as the launcher is shown and no game is running (as the game does, sdk/vi.cpp).
// game.ignore_focus=1 forces it on any system.
bool PadFocus() {
    HWND fg = GetForegroundWindow();
    static bool everFg;
    if (fg == A.hwnd || g_uiTest) return everFg = true;
    if (A.gameRunning || !IsWindowVisible(A.hwnd) || IsIconic(A.hwnd)) return false;
    if (Settings_GetInt("game.ignore_focus")) return true;
    // A Batocera run only (lib/kiosk.h): on a Linux desktop the launcher follows the focus as on Windows.
    static const bool kioskRun = kiosk::Active();
    return kioskRun && (!fg || fg == GetDesktopWindow() || !everFg);  // Wine's desktop window = nothing in front
}

// The window comes back after the game: shown, on top, focused and repainted. Under Wine that may not take at once
// (openbox on Batocera), so it asks again for a few seconds, and the log says how it went.
void ShowLauncher() {
    bool front = RaiseWindowToFront(A.hwnd);
    g_dirty = true;
    // Buttons still held from the game's menu are not presses here (A would start the game again).
    PadSnap s;
    if (ReadPads(&s)) g_padPrev = s.Gamepad.wButtons, g_stickDir = PadDir(s);
    A.raiseTries++;
    A.raiseNext = GetTickCount64() + 300;
    tasks::LogLine("[launcher] window shown/raised (try %d): %s", A.raiseTries, front ? "in front" : "not in front");
    if (front || !portcfg::UnderWine() || A.raiseTries >= 8) A.raiseTries = 0;
}

// A thread reads the pad every few ms and queues each change, so a quick tap during a slow frame (65 ms on a mini PC
// under Wine) is not missed. It rests while the launcher is hidden (the game reads the pad then).
CRITICAL_SECTION g_padLock;
std::vector<PadSnap> g_padQueue;
std::atomic<bool> g_padThere{false};
HANDLE g_padEvent;
int PadDir(const XINPUT_STATE& s) {  // D-pad or stick: 1 up, 2 down, 3 left, 4 right
    WORD b = s.Gamepad.wButtons;
    short lx = s.Gamepad.sThumbLX, ly = s.Gamepad.sThumbLY;
    if ((b & XINPUT_GAMEPAD_DPAD_UP) || ly > 16000) return 1;
    if ((b & XINPUT_GAMEPAD_DPAD_DOWN) || ly < -16000) return 2;
    if ((b & XINPUT_GAMEPAD_DPAD_LEFT) || lx < -16000) return 3;
    if ((b & XINPUT_GAMEPAD_DPAD_RIGHT) || lx > 16000) return 4;
    return 0;
}
DWORD WINAPI PadReader(void*) {
    PadSnap last;
    for (;;) {
        if (!g_padWatch) {
            Sleep(50);
            continue;
        }
        PadSnap s;
        const bool there = ReadPads(&s);
        auto trig = [](const XINPUT_STATE& x) {
            return (x.Gamepad.bLeftTrigger > 64 ? 1 : 0) | (x.Gamepad.bRightTrigger > 64 ? 2 : 0);
        };
        if (there != g_padThere || s.Gamepad.wButtons != last.Gamepad.wButtons || PadDir(s) != PadDir(last) ||
            trig(s) != trig(last) || s.wheel != last.wheel) {
            EnterCriticalSection(&g_padLock);
            if (g_padQueue.size() < 64) g_padQueue.push_back(s);
            LeaveCriticalSection(&g_padLock);
            g_padThere = there;
            last = s;
            SetEvent(g_padEvent);
        }
        Sleep(there ? 5 : 500);
    }
}
void PadInput(const PadSnap& s, float dt);
void PollPad(float dt) {
    if (g_cap.on && (Now() > g_cap.until || A.screen != SETTINGS || A.page != P_CONTROLS)) {
        g_cap.on = false;
        g_dirty = true;
    }
    if (!g_padEvent) {
        InitializeCriticalSection(&g_padLock);
        g_padEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        CloseHandle(CreateThread(nullptr, 0, PadReader, nullptr, 0, nullptr));
        CloseHandle(CreateThread(nullptr, 0, WheelReader, nullptr, 0, nullptr));
    }
    g_padWatch = true;
    std::vector<PadSnap> q;
    EnterCriticalSection(&g_padLock);
    q.swap(g_padQueue);
    LeaveCriticalSection(&g_padLock);
    static PadSnap now;
    for (auto& s : q) PadInput(now = s, 0);
    if (g_padThere) PadInput(now, q.empty() ? dt : 0);  // what is held: repeats, Select + Start
}

void PadInput(const PadSnap& s, float dt) {
    // The stick and the D-pad, with repeat. While another window or a waiting button row has the pad, what is held
    // counts as seen: it is not a new press afterwards.
    const int dir = PadDir(s);
    const short lx = s.Gamepad.sThumbLX, ly = s.Gamepad.sThumbLY;
    const WORD b = s.Gamepad.wButtons;
    static unsigned logB;
    static int logD;
    if (b != logB || dir != logD) NavLog("pad %04x stick %d %d dir %d dt %.3f", b, lx, ly, dir, dt);
    logB = b;
    logD = dir;
    static bool padSeen;
    if (!padSeen && g_padThere) padSeen = g_padLast = g_dirty = true;  // a pad is there: show its buttons until a key is pressed
    if (!PadFocus()) { g_padPrev = b; g_stickDir = dir; g_stickRepeat = 0.4f; return; }
    WORD edge = b & ~g_padPrev;
    g_padPrev = b;
    // Started with --play: Select + Start held here closes the launcher too (the game's: sdk/input.cpp).
    static ULONGLONG exitSince;
    const bool exitHeld = A.startedByPlay && (b & XINPUT_GAMEPAD_BACK) && (b & XINPUT_GAMEPAD_START);
    if (!exitHeld) {
        exitSince = 0;
    } else if (!exitSince) {
        exitSince = GetTickCount64();
    } else if (GetTickCount64() - exitSince >= NICECRASH_EXIT_HOLD_MS) {
        if (CloseWaitsForDiscJob()) {
            exitSince = 0;
        } else {
            tasks::LogLine("[launcher] Select + Start held: closing");
            if (update::MayClose()) PostQuitMessage(0);
        }
    }
    if (exitHeld) edge &= ~XINPUT_GAMEPAD_START;  // not a press of PLAY
    // The triggers, for remapping only.
    static unsigned trigPrev;
    unsigned trig = (s.Gamepad.bLeftTrigger > 64 ? bind::PAD_LT : 0) | (s.Gamepad.bRightTrigger > 64 ? bind::PAD_RT : 0);
    unsigned trigEdge = trig & ~trigPrev;
    trigPrev = trig;
    static unsigned ownPrev;
    const unsigned ownEdge = s.wheel & ~ownPrev;
    ownPrev = s.wheel;
    if (g_cap.on) {
        g_stickDir = dir;
        g_stickRepeat = 0.4f;
        if (g_cap.pad) {
            for (auto& n : bind::PadNames())
                if ((edge | trigEdge) & n.code) {
                    BindButton(n.code);
                    g_dirty = true;
                    return;
                }
            for (unsigned w = 0; w < bind::WHEEL_COUNT; w++)
                if (ownEdge & (1u << w)) {
                    BindButton(bind::WHEEL_FIRST + w);
                    g_dirty = true;
                    return;
                }
        } else if (edge & XINPUT_GAMEPAD_B) {  // waiting for a key: B cancels
            g_cap.on = false;
            g_dirty = true;
        }
        return;
    }
    if (edge) g_padLast = true;
    if (edge & XINPUT_GAMEPAD_A) PushNav(N_ACCEPT);
    if (edge & XINPUT_GAMEPAD_B) PushNav(N_BACK);
    if (edge & XINPUT_GAMEPAD_START) PushNav(N_START);
    if (edge & XINPUT_GAMEPAD_Y) PushNav(N_SETTINGS);
    if (edge & XINPUT_GAMEPAD_X) PushNav(N_RESET);
    if (edge & XINPUT_GAMEPAD_LEFT_SHOULDER) PushNav(N_PREV);
    if (edge & XINPUT_GAMEPAD_RIGHT_SHOULDER) PushNav(N_NEXT);
    int held = 0;
    if (dir != g_stickDir) {
        g_stickDir = dir;
        g_stickRepeat = 0.4f;
    } else {
        if (!dir || (g_stickRepeat -= dt) > 0) return;
        g_stickRepeat = 0.12f;
        held = N_HELD;
    }
    if (!dir) return;
    g_padLast = true;
    const int navs[] = {N_UP, N_DN, N_LEFT, N_RIGHT};
    PushNav(navs[dir - 1] | held);
}

// Per-monitor DPI (Windows 10 1703+), looked up at run time so older systems just get bitmap scaling.
int WindowDpi(HWND hw) {
    typedef UINT(WINAPI * Fn)(HWND);
    static Fn fn = (Fn)GetProcAddress(GetModuleHandleA("user32.dll"), "GetDpiForWindow");
    return fn && hw ? (int)fn(hw) : 96;
}

void MakeDpiAware() {
    typedef BOOL(WINAPI * Fn)(HANDLE);
    if (Fn fn = (Fn)GetProcAddress(GetModuleHandleA("user32.dll"), "SetProcessDpiAwarenessContext"))
        fn((HANDLE)-4);  // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
}

// The main monitor's scaling now (GetDpiForMonitor, Windows 8.1+). The screen's LOGPIXELSY is the scaling at sign-in:
// after a change in Settings > Display it keeps the old one until the next sign-in, and the window opened at that size.
int MainMonitorDpi() {
    HDC sdc = GetDC(nullptr);
    int dpi = GetDeviceCaps(sdc, LOGPIXELSY);
    ReleaseDC(nullptr, sdc);
    typedef HRESULT(WINAPI * Fn)(HMONITOR, int, UINT*, UINT*);
    static HMODULE shcore = LoadLibraryA("shcore.dll");
    static Fn fn = shcore ? (Fn)GetProcAddress(shcore, "GetDpiForMonitor") : nullptr;
    UINT dx = 0, dy = 0;
    if (fn && fn(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), 0 /* MDT_EFFECTIVE_DPI */, &dx, &dy) == S_OK &&
        dy >= 48 && dy <= 960)
        dpi = (int)dy;
    return dpi;
}

// Touch. Windows 8 and later send a finger as WM_POINTER messages; left to Windows, a tap became a click, but a drag
// became scroll-bar messages this window has no use for (nothing scrolled, no slider followed) and a long press a right
// click (on a button box: None). Taken here, a finger is a mouse button held while it touches, and ui::BeginFrame
// tells a tap, a slider drag and a scroll apart. One finger at a time. A pen and the rest still go to Windows; Wine
// never sends these.
#ifndef WM_POINTERDOWN
#define WM_POINTERUPDATE 0x0245
#define WM_POINTERDOWN 0x0246
#define WM_POINTERUP 0x0247
#endif
#ifndef WM_POINTERCAPTURECHANGED
#define WM_POINTERCAPTURECHANGED 0x024c
#endif
enum TouchWhat { TOUCH_DOWN, TOUCH_MOVE, TOUCH_UP, TOUCH_LOST };
UINT32 g_touchId = 0;  // the finger down now (0: none)
void TouchEvent(TouchWhat what, float x, float y) {  // window pixels
    g_dirty = true;
    if (what == TOUCH_DOWN) {
        g_cap.on = false;  // as a mouse press: a button box waiting for a key stops waiting
        g_navLock = false;
        g_in.pressed = g_in.down = g_in.touch = true;
    } else if (what == TOUCH_UP || what == TOUCH_LOST) {
        g_in.released = true;
        g_in.down = false;
        g_in.touchCancel |= what == TOUCH_LOST;
    }
    g_in.moved = true;
    g_in.mx = x;
    g_in.my = y;
}
bool IsTouch(WPARAM wp) {
    typedef BOOL(WINAPI * Fn)(UINT32, DWORD*);  // GetPointerType (Windows 8+), looked up so older systems still start
    static Fn fn = (Fn)GetProcAddress(GetModuleHandleA("user32.dll"), "GetPointerType");
    DWORD type = 0;
    return fn && fn(LOWORD(wp), &type) && type == 2;  // PT_TOUCH
}

LRESULT CALLBACK WndProc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    static const UINT showMsg = RegisterWindowMessageW(NICECRASH_END_MSG);
    if (msg == showMsg) {
        A.showAsked = wp == NC_TO_LAUNCHER;
        A.exitAsked = wp == NC_EXIT_ALL;
        A.endBy = GetTickCount64() + 4000;
        return 0;
    }
    switch (msg) {  // anything that can change what's on screen asks for a full repaint
    case WM_MOUSEMOVE: case WM_MOUSELEAVE: case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK:
    case WM_RBUTTONUP: case WM_MOUSEWHEEL: case WM_KEYDOWN: case WM_SIZE: case WM_DPICHANGED: case WM_DROPFILES:
    case WM_ACTIVATE: case WM_SHOWWINDOW: case WM_APP + 1:
        g_dirty = true;
        break;
    case WM_SETTINGCHANGE:
        RefreshWinTheme();
        g_dirty = true;
        break;
    }
    switch (msg) {
    case WM_NCCALCSIZE:
        if (wp) {
            if (IsZoomed(hw)) {  // a maximised frameless window overhangs the screen by its frame
                auto* p = (NCCALCSIZE_PARAMS*)lp;
                int f = GetSystemMetrics(SM_CXFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
                p->rgrc[0].left += f;
                p->rgrc[0].top += f;
                p->rgrc[0].right -= f;
                p->rgrc[0].bottom -= f;
            }
            return 0;
        }
        break;
    case WM_NCHITTEST: {
        POINT p{(short)LOWORD(lp), (short)HIWORD(lp)};
        ScreenToClient(hw, &p);
        RECT rc;
        GetClientRect(hw, &rc);
        int b = MulDiv(6, WindowDpi(hw), 96);
        if (!IsZoomed(hw)) {
            bool l = p.x < b, r = p.x >= rc.right - b, t = p.y < b, bo = p.y >= rc.bottom - b;
            if (t && l) return HTTOPLEFT;
            if (t && r) return HTTOPRIGHT;
            if (bo && l) return HTBOTTOMLEFT;
            if (bo && r) return HTBOTTOMRIGHT;
            if (l) return HTLEFT;
            if (r) return HTRIGHT;
            if (t) return HTTOP;
            if (bo) return HTBOTTOM;
        }
        for (RECT* r : {&A.tbTheme, &A.tbGear, &A.tbMin, &A.tbClose})
            if (PtInRect(r, p)) return HTCLIENT;
        if (p.y < A.tbBottom) return HTCAPTION;
        return HTCLIENT;
    }
    case WM_GETMINMAXINFO: {
        auto* mm = (MINMAXINFO*)lp;
        int dpi = WindowDpi(hw);
        mm->ptMinTrackSize.x = MulDiv(1024, dpi, 96);
        mm->ptMinTrackSize.y = MulDiv(576, dpi, 96);
        return 0;
    }
    case WM_DPICHANGED: {
        RECT* r = (RECT*)lp;
        SetWindowPos(hw, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_SIZE:
        InvalidateRect(hw, nullptr, FALSE);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hw, &ps);
        EndPaint(hw, &ps);
        Render(hw);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_MOUSEMOVE: {
        static int lastX, lastY;
        static bool seen;
        int mx = (short)LOWORD(lp), my = (short)HIWORD(lp);
        // Under Wine the pointer's first report is not a movement, and would hide the pad highlight shown at start.
        g_mouseX = mx;
        g_mouseY = my;
        if (g_navLock && (abs(mx - g_lockX) > kMouseWake || abs(my - g_lockY) > kMouseWake)) g_navLock = false;
        if (!g_navLock && (!OwnPicker() || (seen && (mx != lastX || my != lastY)))) g_in.moved = true;
        seen = true;
        lastX = mx;
        lastY = my;
        g_in.mx = (float)mx;
        g_in.my = (float)my;
        if (!g_mouseTracked) {
            TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, hw, 0};
            TrackMouseEvent(&t);
            g_mouseTracked = true;
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        g_mouseTracked = false;
        if (!g_in.down) g_in.mx = g_in.my = -10000;
        return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
        g_cap.on = false;
        g_in.pressed = g_in.down = true;
        g_in.mx = (short)LOWORD(lp);
        g_in.my = (short)HIWORD(lp);
        SetCapture(hw);
        return 0;
    case WM_LBUTTONUP:
        g_in.released = true;
        g_in.down = false;
        g_in.mx = (short)LOWORD(lp);
        g_in.my = (short)HIWORD(lp);
        ReleaseCapture();
        return 0;
    case WM_POINTERCAPTURECHANGED:  // the finger being followed was taken away: lifted where it was, clicking nothing
        if (g_touchId && LOWORD(wp) == g_touchId) {
            g_touchId = 0;
            TouchEvent(TOUCH_LOST, g_in.mx, g_in.my);  // lParam is a window, not a place
            return 0;
        }
        break;
    case WM_POINTERDOWN:
    case WM_POINTERUPDATE:
    case WM_POINTERUP: {
        const UINT32 id = LOWORD(wp);
        // The finger being followed is ours to the end, even if Windows stops naming its type as it lifts.
        if (!(g_touchId && id == g_touchId) && !IsTouch(wp)) break;  // a pen: Windows' own handling, as before
        if (msg == WM_POINTERDOWN && !g_touchId) g_touchId = id;
        if (id != g_touchId) return 0;  // another finger: nothing (every finger is taken here, none half to Windows)
        POINT p{(short)LOWORD(lp), (short)HIWORD(lp)};  // screen coordinates
        ScreenToClient(hw, &p);
        if (msg == WM_POINTERUP) g_touchId = 0;
        TouchEvent(msg == WM_POINTERDOWN ? TOUCH_DOWN : msg == WM_POINTERUP ? TOUCH_UP : TOUCH_MOVE, (float)p.x, (float)p.y);
        return 0;
    }
    case WM_RBUTTONUP:
        g_in.rclick = true;
        return 0;
    case WM_MOUSEWHEEL:
        g_in.wheel += GET_WHEEL_DELTA_WPARAM(wp) / (float)WHEEL_DELTA;
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            SetCursor(LoadCursor(nullptr, g.hotCursor ? IDC_HAND : IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_KEYDOWN:
        g_padLast = false;
        if (g_cap.on) {  // a button row is waiting (a key still held from opening it repeats: ignored)
            if (wp == VK_ESCAPE) g_cap.on = false;
            else if (!g_cap.pad && !(lp & (1 << 30))) BindButton((unsigned)wp);
            return 0;
        }
        switch (wp) {
        case VK_UP: PushNav(N_UP | (lp & (1 << 30) ? N_HELD : 0)); break;
        case VK_DOWN: PushNav(N_DN | (lp & (1 << 30) ? N_HELD : 0)); break;
        case VK_TAB: PushNav((GetKeyState(VK_SHIFT) < 0 ? N_UP : N_DN) | (lp & (1 << 30) ? N_HELD : 0)); break;
        case VK_LEFT: PushNav(N_LEFT); break;
        case VK_RIGHT: PushNav(N_RIGHT); break;
        case VK_RETURN: case VK_SPACE: PushNav(N_ACCEPT); break;
        case VK_ESCAPE: case VK_BACK: PushNav(N_BACK); break;
        case 'Q': case VK_PRIOR: PushNav(N_PREV); break;
        case 'E': case VK_NEXT: PushNav(N_NEXT); break;
        case 'R': PushNav(N_RESET); break;
        }
        return 0;
    case WM_DROPFILES: {
        HDROP d = (HDROP)wp;
        std::vector<std::string> paths;
        const UINT count = DragQueryFileW(d, 0xFFFFFFFF, nullptr, 0);
        for (UINT i = 0; i < count; i++) {
            wchar_t p[MAX_PATH * 2];
            if (!DragQueryFileW(d, i, p, MAX_PATH * 2)) continue;
            int n = WideCharToMultiByte(CP_UTF8, 0, p, -1, nullptr, 0, nullptr, nullptr);
            std::string s(n ? n - 1 : 0, 0);
            WideCharToMultiByte(CP_UTF8, 0, p, -1, &s[0], n, nullptr, nullptr);
            paths.push_back(s);
        }
        DropPaths(paths);
        DragFinish(d);
        SetForegroundWindow(hw);
        return 0;
    }
    case WM_GAME_EXIT: {
        A.gameRunning = false;
        A.runsLoaded = false;
        A.endBy = 0;
        // Started with --play and the game failed: show the launcher, so the player sees why.
        bool showFailure = A.directPlay && wp != 0;
        A.directPlay = false;
        if (A.exitAsked) {  // the run is recorded: close the launcher too
            tasks::LogLine("[launcher] Select + Start held in the game: closing");
            if (update::MayClose()) PostQuitMessage(0);
            return 0;
        }
        const bool asked = A.showAsked;
        A.showAsked = false;
        if (!showFailure && !asked && !tasks::Snapshot().running &&
            (!IsWindowVisible(hw) || Settings_GetInt("launcher.close_on_play"))) {
            // "Close the launcher": the run is recorded, so leave now.
            if (update::MayClose()) PostQuitMessage(0);
            return 0;
        }
        Settings_Reload();  // the in-game menu may have changed settings
        Go(HOME);
        A.raiseTries = 0;
        ShowLauncher();
        if (const char* t = tasks::ExitToast((unsigned)wp)) Toast(ui::W(t));
        return 0;
    }
    case WM_UPDATED:
        DestroyWindow(hw);
        return 0;
    case WM_SYSCOMMAND:
        // Alt pressed and let go on its own, or F10 (no key with it: lp 0), puts the window in menu mode until the next
        // key or click, and the loop in LauncherMain with it: nothing was drawn and the pad went unread. There is no
        // menu bar to go to. Alt+Space (lp ' ') still opens the window menu, as a right-click on the title bar does.
        if ((wp & 0xFFF0) == SC_KEYMENU && lp == 0) return 0;
        break;
    case WM_CLOSE:
        if (CloseWaitsForDiscJob()) return 0;
        // Changes the disk refused so far: one more try now. Still refused: say so once; the next close leaves without
        // them (a bad disk never keeps the launcher open).
        if (Settings_Unsaved()) {
            Settings_FlushWithRetry();
            if (Settings_Unsaved() && !A.unsavedWarned) {
                A.unsavedWarned = true;
                Toast(L"Your last changes aren't saved: settings.ini can't be written. Close again to leave without them.");
                return 0;
            }
        }
        if (!update::MayClose()) return 0;  // files are being swapped: a few seconds
        DestroyWindow(hw);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hw, msg, wp, lp);
}

// Writes the 32-bit back buffer to a .bmp (for --ui-shot).
bool SaveBmp(const std::string& path) {
    BITMAPFILEHEADER fh{};
    BITMAPINFOHEADER ih{};
    ih.biSize = sizeof ih;
    ih.biWidth = BB.w;
    ih.biHeight = -BB.h;
    ih.biPlanes = 1;
    ih.biBitCount = 32;
    ih.biSizeImage = BB.w * BB.h * 4;
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof fh + sizeof ih;
    fh.bfSize = fh.bfOffBits + ih.biSizeImage;
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return false;
    fwrite(&fh, sizeof fh, 1, f);
    fwrite(&ih, sizeof ih, 1, f);
    fwrite(BB.bits, ih.biSizeImage, 1, f);
    fclose(f);
    return true;
}

std::wstring FontDir() {
    std::string root = tasks::RepoRoot();
    std::string d = root.empty() ? tasks::ExeDir() + "fonts" : root + "\\assets\\fonts";
    return ui::W(d);
}

}  // namespace

// Renders one screen offscreen and saves it, for checking the layout without clicking:
//   NiceCrash --ui-shot <home|disc|firstrun|firstrun:done|padguide[:ps|:xbox]|settings:<page>> <out.bmp> [width height]
//   (padguide: NICECRASH_GUIDE_PSSHAPE=0|1 sets the pad's layout)
int LauncherShot(const std::string& which, const std::string& out, int w, int h) {
    g_uiShot = true;
    // NICECRASH_UISHOT_ANIM=<seconds>: transitions (tab, row highlight, tile ring, toast, key glyphs) drawn that far
    // in, as if animations were on; with NICECRASH_UISHOT_KEY, a picture of one in motion.
    if (const char* e = getenv("NICECRASH_UISHOT_ANIM")) g_shotAnim = (float)atof(e);
    MakeDpiAware();
    A.t0 = GetTickCount64();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ui::Init(FontDir());
    A.st = tasks::Refresh();
    // The update notice: NICECRASH_UPDATE_FAKE=<tag> pretends GitHub answered; NICECRASH_UISHOT_UPDATE=1 really asks.
    if (getenv("NICECRASH_UISHOT_UPDATE")) update::Allow();
    update::Start();
    for (int i = 0; i < 80 && update::Get().state == update::CHECKING; i++) Sleep(100);
    // NICECRASH_UISHOT_INSTALL=<ms>, with NICECRASH_UPDATE_TEST only: that long after "Update" was pressed.
    if (const char* t = getenv("NICECRASH_UPDATE_TEST") ? getenv("NICECRASH_UISHOT_INSTALL") : nullptr) {
        update::Install(update::Get());
        Sleep((DWORD)atoi(t));
    }
    // NICECRASH_TRUCKRUN_T=<seconds>: run the Home truck run that far first (e.g. 9.4 is mid-flip over the pines).
    if (const char* t = getenv("NICECRASH_TRUCKRUN_T")) {
        float secs = (float)atof(t);
        for (float x = 0; x < secs; x += 1.f / 30) truckrun::Step(1.f / 30);
        g_animClock = secs;
        printf("truck run after %.1f s: %s, %.0f px/s\n", secs, truckrun::Mode(), truckrun::Speed());
    }
    const char* pages[] = {"files", "display", "graphics", "audio", "controls", "wiimote", "language", "builds", "logs", "about"};
    if (which == "home") A.screen = HOME;
    else if (which == "disc") {
        A.screen = DISC;
        A.showDumpHelp = getenv("NICECRASH_UISHOT_DUMPHELP") != nullptr;  // the "How do I dump my disc?" side
        // NICECRASH_UISHOT_PICK=<path>[|<path>...]: as after each was chosen with Disc image... or Folder... (judged
        // here, not on a thread), for pictures of what a player is told.
        if (const char* e = getenv("NICECRASH_UISHOT_PICK")) {
            std::string s = e;
            for (size_t a = 0; a <= s.size();) {
                size_t b = s.find('|', a);
                if (b == std::string::npos) b = s.size();
                std::string p = s.substr(a, b - a);
                if (!tasks::ImageInFolder(p).empty()) p = tasks::ImageInFolder(p);  // as AddPickedFolder does
                if (!p.empty()) ApplyPicked(tasks::JudgeDump(p), p);
                a = b + 1;
            }
        }
    }
    else if (which == "browse") {
        browse::Open(false, L"Find your Excite Truck disc", ui::W(DiscStartDir()));
        A.screen = BROWSE;
    }
    else if (which == "firstrun") { A.screen = FIRSTRUN; A.demoChecklist = true; }
    else if (which == "firstrun:done") { A.screen = FIRSTRUN; A.demoChecklist = true; g_demoDone = true; }
    else if (which == "padguide" || which == "padguide:ps" || which == "padguide:xbox") {
        OpenGuide();
        if (which != "padguide") A.guidePs = which == "padguide:ps";
        // NICECRASH_GUIDE_PSSHAPE=0|1: the pad's layout as if no / a PlayStation-shaped pad were plugged in.
        if (const char* e = getenv("NICECRASH_GUIDE_PSSHAPE")) g_guidePsShape = atoi(e) != 0;
    }
    else if (which == "buttons") GoButtons();  // Home's "Change buttons"
    else if (which == "funfacts" || which == "settings:funfacts" || which == "funfacts:home") {
        if (which != "funfacts:home") A.screen = SETTINGS, A.page = P_ABOUT;  // opened from About
        OpenFunFacts();
    }
    else if (which.rfind("settings:", 0) == 0) {
        A.screen = SETTINGS;
        for (int i = 0; i < P_COUNT; i++)
            if (which.substr(9) == pages[i]) A.page = i;
    } else {
        fprintf(stderr, "unknown screen %s\n", which.c_str());
        return 2;
    }
    HDC sdc = GetDC(nullptr);
    BB.Ensure(sdc, w, h);
    ReleaseDC(nullptr, sdc);
    Input in;
    // Testing the Controls page: NICECRASH_UISHOT_SCROLL=<y>, NICECRASH_UISHOT_WAIT=<row> (its key box waits for a
    // key) and NICECRASH_UISHOT_KEY=<hex virtual key> (pressed after that). Use NICECRASH_SETTINGS_FILE with it.
    if (const char* e = getenv("NICECRASH_UISHOT_SCROLL")) A.scroll = A.factsScroll = (float)atof(e);
    if (const char* e = getenv("NICECRASH_UISHOT_FACT")) A.aboutFactIdx = A.homeFactIdx = atoi(e);
    // NICECRASH_UISHOT_SET=<key>=<value>: changed before the picture, then 1.5 s for the write (or its failure).
    if (const char* e = getenv("NICECRASH_UISHOT_SET")) {
        std::string kv = e;
        size_t eq = kv.find('=');
        if (eq != std::string::npos) Settings_Set(kv.substr(0, eq).c_str(), kv.substr(eq + 1).c_str());
        Sleep(1500);
    }
    // NICECRASH_UISHOT_RESTORE=<backup name>: Game files as after Restore was pressed once on that backup.
    if (const char* e = getenv("NICECRASH_UISHOT_RESTORE")) {
        g_restoreAsked = e;
        g_restoreAskedUntil = GetTickCount64() / 1000.0 + 600;
    }
    // NICECRASH_UISHOT_START64=<message>: Home as after PLAY failed to start the 64-bit game with that message.
    if (const char* e = getenv("NICECRASH_UISHOT_START64")) A.start64Error = ui::W(e);
    // NICECRASH_UISHOT_RAN32: Home as after PLAY started the 32-bit game because the chosen 64-bit one is missing.
    if (getenv("NICECRASH_UISHOT_RAN32")) A.ran32For64 = true;
    if (const char* e = getenv("NICECRASH_UISHOT_WAIT")) {
        int a = atoi(e);
        if (a >= 0 && a < bind::COUNT) {
            g_cap.on = true;
            g_cap.action = a;
            g_cap.pad = getenv("NICECRASH_UISHOT_PAD") != nullptr;
            g_cap.until = Now() + 60;
        }
    }
    // Several keys: a comma list, one per frame; an "h" after one means it is still held (a repeat).
    const char* keys = getenv("NICECRASH_UISHOT_KEY");
    const bool asPad = getenv("NICECRASH_UISHOT_PAD") != nullptr;  // show the pad's buttons
    g_padLast = asPad;
    // NICECRASH_FAKEWHEEL here too: four seconds of it, through the pad and wheel threads. NICECRASH_UISHOT_POLL=1: the real ones.
    const ULONGLONG wheelUntil = getenv("NICECRASH_FAKEWHEEL") || getenv("NICECRASH_UISHOT_POLL") ? GetTickCount64() + 4000 : 0;
    g_uiTest = wheelUntil != 0;
    if (getenv("NICECRASH_UISHOT_POLL")) LoadXInput();
    // NICECRASH_UISHOT_TOUCH: a finger, one event a frame through TouchEvent (what the WM_POINTER messages call), in
    // canvas units: "d640,400 m640,380 u640,300" (down, move, up; "c" for a touch Windows took away, "-" a frame
    // with none). Taps, slider drags and scrolling, without a touch screen.
    const char* touch = getenv("NICECRASH_UISHOT_TOUCH");
    // NICECRASH_UISHOT_SETUP=<disc>: the first-run screen with setup really running on that disc (for drops on it).
    if (const char* e = getenv("NICECRASH_UISHOT_SETUP")) {
        A.demoChecklist = false;
        tasks::StartChecklist(e, false);
        A.screen = FIRSTRUN;
        Sleep(300);
    }
    // NICECRASH_UISHOT_DROP=<frame>:<path>[|<path>...][;<frame>:...]: files dropped on the window at that frame, through
    // the window's own drop code. NICECRASH_UISHOT_FRAMES=<n>: exactly n frames, 30 ms apart (a picture mid-job);
    // otherwise the picture waits for a disc job, as for the search.
    std::vector<std::pair<int, std::vector<std::string>>> drops;
    if (const char* e = getenv("NICECRASH_UISHOT_DROP")) {
        std::string s = e;
        for (size_t a = 0; a < s.size();) {
            size_t b = s.find(';', a);
            if (b == std::string::npos) b = s.size();
            const std::string one = s.substr(a, b - a);
            const size_t colon = one.find(':');
            if (colon != std::string::npos) {
                std::vector<std::string> paths;
                const std::string list = one.substr(colon + 1);
                for (size_t c = 0; c <= list.size();) {
                    size_t d = list.find('|', c);
                    if (d == std::string::npos) d = list.size();
                    if (d > c) paths.push_back(list.substr(c, d - c));
                    c = d + 1;
                }
                drops.push_back({atoi(one.substr(0, colon).c_str()), paths});
            }
            a = b + 1;
        }
    }
    const int fixedFrames = getenv("NICECRASH_UISHOT_FRAMES") ? atoi(getenv("NICECRASH_UISHOT_FRAMES")) : 0;
    for (int i = 0; i < 4000; i++) {  // a few frames, so async work (the disc search) can land
        bool dropsLeft = false;
        for (auto& dr : drops) {
            if (dr.first == i) DropPaths(dr.second);
            dropsLeft |= dr.first > i;
        }
        FinishDiscJob();
        const bool polling = GetTickCount64() < wheelUntil;
        if (polling) PollPad(0.01f), Sleep(5);
        if (touch && *touch && i) {
            while (*touch == ' ') touch++;
            const char kind = *touch ? *touch++ : '-';
            float cx = 0, cy = 0;
            int used = 0;
            if (kind != '-' && sscanf(touch, "%f,%f%n", &cx, &cy, &used) == 2) touch += used;
            const float sc = std::min(w / 1280.f, h / 720.f);  // as ui::BeginFrame maps the canvas
            const float px = (w - 1280 * sc) / 2 + cx * sc, py = (h - 720 * sc) / 2 + cy * sc;
            if (kind == 'd') TouchEvent(TOUCH_DOWN, px, py);
            else if (kind == 'm') TouchEvent(TOUCH_MOVE, px, py);
            else if (kind == 'u') TouchEvent(TOUCH_UP, px, py);
            else if (kind == 'c') TouchEvent(TOUCH_LOST, g_in.mx, g_in.my);
        }
        Gdiplus::Graphics gr(BB.dc);
        if (keys && *keys && g_nav.empty() && !A.resetFocus && !A.pendingFocus && i) {
            char* end;
            WPARAM k = strtoul(keys, &end, 16);
            WndProc(nullptr, WM_KEYDOWN, k, *end == 'h' ? 1 | 1 << 30 : 1);
            if (*end == 'h') end++;
            keys = *end == ',' ? end + 1 : "";
            g_padLast = asPad;
        }
        // The key reaches the screen as the window's loop hands it over: after the screen's settling frame.
        Input fin = touch ? g_in : in;
        // NICECRASH_UISHOT_HOVER=x,y (window pixels): the mouse rests there without a click.
        if (const char* hv = getenv("NICECRASH_UISHOT_HOVER"); hv && !touch) {
            float hx = 0, hy = 0;
            if (sscanf(hv, "%f,%f", &hx, &hy) == 2) fin.mx = in.mx = hx, fin.my = in.my = hy;
        }
        SettleOrNav(fin);
        Frame(&gr, w, h, fin);
        if (touch) ClearFrameEvents();
        if (fixedFrames) {
            if (i + 1 >= fixedFrames) break;
            Sleep(30);
            continue;
        }
        if (dropsLeft) continue;
        if ((A.screen == DISC && tasks::DiscScanRunning()) || DiscJobRunning()) Sleep(100);
        else if (i > 2 && !polling && !(keys && *keys) && !(touch && *touch) && g_nav.empty() && !A.resetFocus &&
                 !A.pendingFocus && !g_dirty) break;
        if (A.screen != DISC) g_dirty = false;
        if (i >= 400 && !wheelUntil && !DiscJobRunning()) break;
    }
    printf("page %d, focus %d of %d\n", A.page, g.focus, g.focusCount);
    if (touch) printf("screen %d, scroll %.0f, facts scroll %.0f\n", (int)A.screen, A.scroll, A.factsScroll);
    {
        HDC sdc = GetDC(nullptr);
        printf("dpi: main monitor %d, at sign-in %d\n", MainMonitorDpi(), GetDeviceCaps(sdc, LOGPIXELSY));
        ReleaseDC(nullptr, sdc);
    }
    bool ok = SaveBmp(out);
    Settings_FlushWithRetry();
    printf("%s %s (fonts: %ls / %ls / %ls)\n", ok ? "saved" : "could not write", out.c_str(), FontName(F_DISPLAY),
           FontName(F_BODY), FontName(F_MONO));
    printf("dump: configured %d found %d verified %d imported %d (%s) built %d; settings %s\n", A.st.haveDump,
           A.st.dump.found, A.st.dump.verified, A.st.imported, A.st.dump.why.c_str(), A.st.built, Settings_Path());
    ui::Shutdown();
    return ok ? 0 : 1;
}

// Starts the game exactly as PLAY does, waits up to `seconds` (then ends it), and prints how the run was
// recorded. For checking the launch path without clicking: NiceCrash --launch-game [seconds]
int LauncherLaunchTest(int seconds) {
    std::string err;
    if (!tasks::StartGame(err)) {
        printf("could not start: %s\n", err.c_str());
        return 1;
    }
    printf("started %s\n", tasks::GameExe().c_str());
    ULONGLONG until = GetTickCount64() + seconds * 1000ULL;
    while (tasks::GameRunning() && GetTickCount64() < until) Sleep(100);
    if (tasks::GameRunning()) {
        printf("still running after %d s; ending it\n", seconds);
        tasks::StopGame();
        while (tasks::GameRunning()) Sleep(50);
    }
    Sleep(200);  // the wait thread records the run just before it clears the running flag
    std::vector<tasks::Run> runs = tasks::Runs();
    if (!runs.empty())
        printf("recorded: %s, %d s, %ls, log %s\n", runs[0].when.c_str(), runs[0].seconds,
               tasks::DescribeExit(runs[0].code).c_str(), runs[0].logged ? "kept" : "off");
    return 0;
}

// --start-test [seconds]: what PLAY does, without the window: starts the chosen game (32- or 64-bit), waits for it to
// end (stopping it after <seconds>) and prints the run as the Logs page records it.
int LauncherStartTest(int seconds) {
    std::string err;
    printf("starting the %s game\n", tasks::Use64() ? "64-bit" : "32-bit");
    if (!tasks::StartGame(err)) {
        printf("didn't start: %s\n", err.c_str());
        return 1;
    }
    for (int i = 0; i < seconds * 10 && tasks::GameRunning(); i++) Sleep(100);
    if (tasks::GameRunning()) {
        printf("still running after %d s: stopping it\n", seconds);
        tasks::StopGame(1);
    }
    for (int i = 0; i < 100 && tasks::GameRunning(); i++) Sleep(100);
    std::vector<tasks::Run> runs = tasks::Runs();
    if (runs.empty()) return 1;
    const tasks::Run& r = runs[0];
    printf("run: %s, %d s, %d-bit, code %u: %ls%s\n", r.when.c_str(), r.seconds, r.bits, r.code, tasks::DescribeExit(r.code).c_str(),
           tasks::NoRoomFor64(r) ? " (Home offers the 32-bit game)" : "");
    return 0;
}

int LauncherJudgeTest(const char* path) {
    ULONGLONG t0 = GetTickCount64();
    tasks::Candidate c = tasks::JudgeDump(path);
    printf("kind %d (%s) in %llu ms\n%ls\n%ls\nfiles %s\ndol %s\nsha1 %s id %s bytes %lld\n", c.kind,
           c.kind == 0 ? "ready" : c.kind == 1 ? "not supported" : "incomplete", GetTickCount64() - t0, c.title.c_str(),
           c.why.c_str(), c.info.files.c_str(), c.info.dol.c_str(), c.info.sha1.c_str(), c.info.gameId.c_str(),
           c.info.bytes);
    return c.kind;
}

// --enhance [menus]: runs "Enhance my game" (the intro video, or the menus and HUD) without the window and prints each
// step as it changes (testing).
static int FollowChecklist(bool progressLines);
int LauncherEnhanceTest(bool menus) {
    if (menus) tasks::StartEnhanceUi();
    else tasks::StartEnhance();
    // NICECRASH_ENHANCE_PLAYTEST=<seconds>: once upscaling runs, start the game for that long, then stop it, printing
    // the upscale progress and the paused flag every second (checks the pause-while-playing path).
    if (const char* pt = getenv("NICECRASH_ENHANCE_PLAYTEST")) {
        int secs = atoi(pt);
        for (;;) {  // wait for the upscale step
            tasks::Checklist c = tasks::Snapshot();
            if (!c.running) break;
            if (c.steps.size() > 2 && c.steps[2].state == tasks::ACTIVE && c.steps[2].progress > 0.02f) break;
            Sleep(500);
        }
        std::string err;
        if (!tasks::StartGame(err)) printf("playtest: game didn't start: %s\n", err.c_str());
        auto show = [](const char* tag) {
            tasks::Checklist c = tasks::Snapshot();
            float p = c.steps.size() > 2 ? c.steps[2].progress : -1;
            printf("playtest %s: game %d paused %d upscale %.3f\n", tag, (int)tasks::GameRunning(), (int)c.paused, p);
            fflush(stdout);
        };
        for (int i = 0; i < secs; i++) {
            show("playing");
            Sleep(1000);
        }
        tasks::StopGame();
        for (int i = 0; i < 10; i++) {
            show("after");
            Sleep(1000);
        }
    }
    return FollowChecklist(false);
}

// --setup <disc image or folder> [--rebuild]: the first-run checklist (find, verify, tools, source, index, build)
// without the window, each step printed as it changes; on a failure the checklist's log follows. For testing a
// clean install (docs/TESTER_PACKAGE.md) and for a tester to rerun a failed setup from a console.
int LauncherSetupTest(const char* path, bool rebuild) {
    tasks::StartChecklist(path, rebuild);
    int r = FollowChecklist(false);
    Settings_FlushWithRetry();
    if (r) {
        tasks::Checklist c = tasks::Snapshot();
        printf("---- log (last %d lines)\n", (int)c.log.size());
        for (auto& l : c.log) printf("%s\n", l.c_str());
    }
    return r;
}

// The setup step a game launcher runs before the first Play (recomplauncher.json "prepare": Quiver Launcher,
// RecompLauncher): the same checklist with no window, printing "progress <0..1> <what>" lines, exit 0 when ready. The
// same disc set up already: done at once.
static int FollowChecklist(bool progressLines);
int LauncherPrepare(const char* path) {
    tasks::State st = tasks::Refresh();
    if (st.imported && st.built && st.dump.found) {
        tasks::DumpInfo given = tasks::InspectDump(path, false);
        char want[MAX_PATH * 2], have[MAX_PATH * 2];
        if (given.found && GetFullPathNameA(given.files.c_str(), sizeof want, want, nullptr) &&
            GetFullPathNameA(st.dump.files.c_str(), sizeof have, have, nullptr) && !_stricmp(want, have)) {
            printf("progress 1 Already set up\n");
            return 0;
        }
    }
    printf("progress 0 Checking your disc\n");
    fflush(stdout);
    tasks::StartChecklist(path, false);
    int r = FollowChecklist(true);
    Settings_FlushWithRetry();  // the disc's path: written later in the background, after this process is gone
    if (r) {
        tasks::Checklist c = tasks::Snapshot();
        for (auto& l : c.log) printf("%s\n", l.c_str());
        // The failed step's reason, last and not as a "progress" line: a game launcher shows only the last lines that
        // aren't progress (Quiver Launcher: "stopped with code 1" and its last 10), which held the reason nowhere.
        auto u8 = [](const std::wstring& w) {
            int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
            std::string s(n, 0);
            WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
            return s;
        };
        for (const tasks::Step& s : c.steps)
            if (s.state == tasks::FAILED) printf("%s failed: %s\n", u8(s.title).c_str(), u8(s.detail).c_str());
        fflush(stdout);
    }
    return r;
}

static int FollowChecklist(bool progressLines) {
    Sleep(50);  // the worker thread marks the checklist running
    std::vector<int> lastState, lastTenth;
    for (;;) {
        tasks::Checklist c = tasks::Snapshot();
        lastState.resize(c.steps.size(), -1);
        lastTenth.resize(c.steps.size(), -1);
        for (size_t i = 0; i < c.steps.size(); i++) {
            static const char* st[] = {"pending", "active", "done", "FAILED", "skipped"};
            const tasks::Step& s = c.steps[i];
            int tenth = s.progress >= 0 ? (int)(s.progress * 10) : -1;
            if (s.state == lastState[i] && tenth == lastTenth[i]) continue;  // print state changes and each 10%
            lastState[i] = s.state;
            lastTenth[i] = tenth;
            // UTF-8 (%ls stops at the first non-ASCII character in the C locale: the hash's ellipsis, "·").
            auto u8 = [](const std::wstring& w) {
                int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
                std::string r(n, 0);
                WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &r[0], n, nullptr, nullptr);
                return r;
            };
            if (progressLines) {  // the whole checklist as one number: finished steps, and the active one's share
                double done = 0;
                for (const tasks::Step& t : c.steps)
                    done += t.state == tasks::DONE || t.state == tasks::SKIPPED ? 1
                          : t.state == tasks::ACTIVE && t.progress >= 0 ? t.progress : 0;
                if (s.state == tasks::ACTIVE || s.state == tasks::FAILED)
                    printf("progress %.2f %s%s%s\n", done / c.steps.size(), u8(s.title).c_str(), s.detail.empty() ? "" : ": ",
                           u8(s.detail).c_str());
            } else {
                printf("%s: %s %s\n", u8(s.title).c_str(), st[s.state], u8(s.detail).c_str());
            }
            fflush(stdout);
        }
        if (!c.running) {
            if (progressLines) {
                if (!c.failed) printf("progress 1 Ready to play\n");
                return c.failed || c.cancelled ? 1 : 0;
            }
            printf("finished %d failed %d cancelled %d\n", c.finished, c.failed, c.cancelled);
            return c.failed ? 1 : 0;
        }
        Sleep(250);
    }
}

// The first launcher may run as administrator: its mutex can't even be opened then.
static bool AlreadyOpen(HANDLE one) {
    const DWORD e = GetLastError();
    return one ? e == ERROR_ALREADY_EXISTS : e == ERROR_ACCESS_DENIED;
}

// Checks for a newer version and installs it as the window's "Update" does: prints what it is doing. 0: installed (the new
// launcher is open) or nothing newer. NICECRASH_UPDATE_CANCEL=<0..1>: cancelled when that much is downloaded (testing).
int LauncherUpdate() {
    HANDLE one = CreateMutexA(nullptr, FALSE, "NiceCrashLauncherOpen");
    if (AlreadyOpen(one)) {
        printf("the launcher is open: update there\n");
        return 1;
    }
    if (update::TidyUp(false)) return 0;
    update::Allow();
    update::CheckNow();
    while (update::Get().state == update::CHECKING) Sleep(50);
    const update::Result r = update::Get();
    printf("this is %ls; state %d, newest %ls, %ls\n", update::OurVersion().c_str(), r.state, r.tag.c_str(),
           update::Describe(r.why).c_str());
    if (r.state != update::AVAILABLE) return r.state == update::UP_TO_DATE ? 0 : 1;
    if (!update::CanInstall(r)) {
        printf("can't be installed from here: %ls\n", r.url.c_str());
        return 1;
    }
    ui::Init(FontDir());  // has the font files open, as the window does
    const char* e = getenv("NICECRASH_UPDATE_CANCEL");
    update::Install(r);
    int last = -1;
    for (;; Sleep(20)) {
        const update::Progress p = update::InstallProgress();
        if (e && p.phase == update::DOWNLOADING && p.part >= atof(e)) update::CancelInstall();
        if (p.phase != last) printf("phase %d: %ls\n", last = p.phase, p.text.c_str());
        if (p.phase == update::HANDED_OVER) return 0;
        if (p.phase == update::STOPPED) return 1;
    }
}

int LauncherMain(bool play, unsigned long afterUpdate) {
    tasks::g_beforeGame = [] { wiistatus_stop(800); };  // the Wii Remote page's remote, motor off, before the game has it
    // Testing updates: NICECRASH_UPDATE_TEST_CHILD=fail|hang|exit, what a new launcher does without opening its window.
    const char* child = afterUpdate ? getenv("NICECRASH_UPDATE_TEST_CHILD") : nullptr;
    if (child && !strcmp(child, "fail")) return 1;
    if (child && !strcmp(child, "hang")) Sleep(120000);
    bool updated = false;
    if (afterUpdate) {
        if (!ui::Init(FontDir())) return 1;
        ui::Shutdown();
        tasks::Refresh();  // reads the settings and the disc, as the first page does
        updated = update::ReportRunning(afterUpdate);
    }
    // One launcher at a time: a second one (the shortcut clicked again while the first is hidden behind the game)
    // would unpack the disc and write the settings at the same time. Bring the game or the first launcher forward.
    HANDLE one = CreateMutexA(nullptr, FALSE, "NiceCrashLauncherOpen");
    if (AlreadyOpen(one)) {
        HWND w = FindWindowW(L"NiceCrashGame", nullptr);
        if (!w) w = FindWindowW(L"NiceCrashLauncher", nullptr);
        if (w) {
            ShowWindow(w, IsIconic(w) ? SW_RESTORE : SW_SHOW);
            SetForegroundWindow(w);
        }
        return 0;
    }
    if (update::TidyUp(afterUpdate != 0)) return 0;
    if (child) {
        Sleep(3000);
        return 0;
    }
    MakeDpiAware();
    A.startedByPlay = play;
    if (play) SetEnvironmentVariableA(NICECRASH_PLAY_ENV, "1");  // the game gets it too
    A.t0 = GetTickCount64();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (!ui::Init(FontDir())) {
        MessageBoxA(nullptr, "GDI+ failed to start, or no font could be loaded (the fonts folder next to NiceCrash.exe).",
                    PROJECT_NAME, MB_ICONERROR);
        return 1;
    }
    g.focusVisible = OwnPicker();  // pad players see where they are before the first press
    tasks::MigrateLegacyData();  // older builds kept the game data next to the settings
    A.st = tasks::Refresh();
    if (!A.st.haveDump) A.screen = DISC;
    LoadXInput();

    WNDCLASSW wc{};
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));  // assets/icon
    wc.lpszClassName = L"NiceCrashLauncher";
    RegisterClassW(&wc);
    // 1280x720 at 100% scaling, grown with the main monitor's DPI and kept inside its work area.
    RECT wa;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    const int dpi = MainMonitorDpi();
    int w = MulDiv(1280, dpi, 96), h = MulDiv(720, dpi, 96);
    int maxW = wa.right - wa.left - 40, maxH = wa.bottom - wa.top - 40;
    if (w > maxW || h > maxH) {
        float k = std::min((float)maxW / w, (float)maxH / h);
        w = (int)(w * k);
        h = (int)(h * k);
    }
    int x = wa.left + (wa.right - wa.left - w) / 2, y = wa.top + (wa.bottom - wa.top - h) / 2;
    A.hwnd = CreateWindowExW(WS_EX_APPWINDOW | WS_EX_ACCEPTFILES, wc.lpszClassName, L"Nice Crash",
                             WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU, x, y, w, h,
                             nullptr, nullptr, wc.hInstance, nullptr);
    tasks::SetGameExitWindow(A.hwnd, WM_GAME_EXIT);
    update::SetDoneWindow(A.hwnd, WM_UPDATED);
    update::SetBusyCheck([] { return g_disc.state.load() != 0 || tasks::Snapshot().running; });
    if (updated) Toast(L"Updated. This is Nice Crash " + update::OurVersion() + L".");
    update::Allow();
    if (play && CurrentAction() == ACT_PLAY) {
        A.directPlay = true;
        Play();
        if (!A.gameRunning) A.directPlay = false;  // it did not start: the window shows the reason
    }
    if (!A.directPlay) {
        ShowWindow(A.hwnd, SW_SHOW);
        UpdateWindow(A.hwnd);
    }

    ULONGLONG last = GetTickCount64();
    bool quit = false;
    while (!quit) {
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            if (m.message == WM_QUIT) quit = true;
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        if (quit) break;
        ULONGLONG now = GetTickCount64();
        float dt = (now - last) / 1000.f;
        last = now;
        if (A.endBy && GetTickCount64() >= A.endBy) {
            A.endBy = 0;
            if (tasks::GameRunning()) {
                tasks::LogLine("[launcher] the game did not close by itself: ended");
                tasks::StopGame(0);
            }
        }
        if (A.raiseTries && !A.gameRunning && GetTickCount64() >= A.raiseNext) ShowLauncher();
        FinishDiscJob();
        if (DiscJobRunning()) g_nav.clear();
        if (IsWindowVisible(A.hwnd) && !IsIconic(A.hwnd)) {
            PollPad(dt);
            // Repaint everything only when something changed or a screen shows live progress; while Home animates,
            // repaint just what moves; otherwise draw nothing (an idle launcher costs next to no CPU). A full
            // repaint every 2 s catches any change that arrived without a message.
            double t = Now();
            bool full = g_dirty || !g_nav.empty() || ContinuousFull() || t >= g_nextFull;
            bool moving = A.screen == HOME && AnimationOn() && !tasks::GameRunning();
            if (full) {
                int f0 = g.focus, p0 = A.page;
                bool mouse = g_in.moved;
                Render(A.hwnd, true);
                NavLog("frame %.0f ms: page %d focus %d -> page %d focus %d%s", (Now() - t) * 1000, p0, f0, A.page, g.focus,
                       mouse ? " mouse moved" : "");
                g_nextFull = t + 2;
            } else if (moving) {
                Render(A.hwnd, false);
            }
            if (!g_dirty && g_nav.empty()) {  // a transition running: frames closer together, so it moves smoothly
                DWORD wait = Now() < g_slideUntil ? 8 : 30;
                // A held D-pad or stick: wake when its next repeat is due, so repeats come every 0.12 s, not on the
                // next 30 ms tick after it (0.11 to 0.15 s apart).
                if (g_stickDir && g_padThere) wait = std::min(wait, (DWORD)std::max(1.f, g_stickRepeat * 1000));
                MsgWaitForMultipleObjects(g_padEvent ? 1 : 0, &g_padEvent, FALSE, wait, QS_ALLINPUT);
            }
        } else {
            g_padWatch = false;
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 200, QS_ALLINPUT);
        }
    }
    wiistatus_stop(800);  // Try it's motor off, if it was buzzing
    Settings_FlushWithRetry();
    BB.Free();
    ui::Shutdown();
    CoUninitialize();
    return 0;
}
