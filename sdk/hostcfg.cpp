#include "hostcfg.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <climits>
#include <cstdlib>
#include <cstring>
#include "settings.h"

// sdk/glq.cpp asks before the first GL call: GL calls on a thread of their own.
bool sdk_draw_thread_setting() { return Settings_GetInt("graphics.draw_thread") != 0; }

static HostCfg Load() {
    HostCfg c{};
    const char* m = Settings_Get("display.window_mode");
    c.windowMode = !strcmp(m, "windowed") ? 0 : !strcmp(m, "fullscreen") ? 2 : 1;
    c.windowW = Settings_GetInt("display.window_width");
    c.windowH = Settings_GetInt("display.window_height");
    if (c.windowW < 320 || c.windowW > 32767) c.windowW = 1280;
    if (c.windowH < 240 || c.windowH > 32767) c.windowH = 720;
    const char* x = Settings_Get("display.window_x");
    const char* y = Settings_Get("display.window_y");
    c.windowX = x[0] ? atoi(x) : INT_MIN;
    c.windowY = y[0] ? atoi(y) : INT_MIN;
    c.monitor = Settings_GetInt("display.monitor");
    c.vsync = Settings_GetInt("display.vsync") != 0;
    // display.frame_rate: "60" = 60 Hz retraces; anything else = the Wii's 59.94 (60000/1001).
    c.frame60 = strcmp(Settings_Get("display.frame_rate"), "60") == 0;
    const char* lock = Settings_Get("display.vsync_lock");
    c.vsyncLock = !strcmp(lock, "off") || !strcmp(lock, "0") ? 0 : !strcmp(lock, "on") || !strcmp(lock, "1") ? 1 : 2;
    const char* q = Settings_Get("display.queued_swap");
    c.queuedSwap = !strcmp(q, "on") || !strcmp(q, "1") ? 1 : !strcmp(q, "auto") ? 2 : 0;
    c.widescreen = strcmp(Settings_Get("display.aspect"), "4:3") != 0;
    c.showFps = Settings_GetInt("graphics.show_fps") != 0;
    c.master = Settings_GetInt("audio.master");
    if (c.master < 0) c.master = 0;
    if (c.master > 100) c.master = 100;
    const char* l = getenv("NICECRASH_LAUNCHED");
    c.launched = l && l[0] == '1';
    c.muteUnfocused = c.launched && Settings_GetInt("audio.mute_unfocused") != 0;
    c.pauseUnfocused = c.launched && Settings_GetInt("game.pause_unfocused") != 0;
    c.rumble = Settings_GetInt("controls.rumble") != 0;
    c.deadzone = Settings_GetInt("controls.deadzone");
    if (c.deadzone < 0) c.deadzone = 0;
    if (c.deadzone > 50) c.deadzone = 50;
    c.invertSteer = Settings_GetInt("controls.invert_steer") != 0;
    const char* sc = Settings_Get("controls.steer_curve");
    c.steerCurve = !strcmp(sc, "linear") ? 1 : !strcmp(sc, "sharp") ? 2 : 0;
    c.tiltSens = Settings_GetInt("controls.tilt_sensitivity") / 100.0f;
    if (c.tiltSens < 0) c.tiltSens = 0;
    if (c.tiltSens > 2) c.tiltSens = 2;
    c.wheelLock = Settings_GetInt("controls.wheel_lock") / 100.0f;
    if (!(c.wheelLock >= 0.1f)) c.wheelLock = 0.1f;
    if (c.wheelLock > 1) c.wheelLock = 1;
    c.keyboardVersus = Settings_GetInt("controls.keyboard_versus");
    if (c.keyboardVersus != 1 && c.keyboardVersus != 2) c.keyboardVersus = 0;
    c.wiimoteTilt = Settings_GetInt("controls.wiimote_tilt") != 0;
    c.wiimoteLevelHeld = !strcmp(Settings_Get("controls.wiimote_level"), "held");
    c.wiimoteLock = (float)Settings_GetInt("controls.wiimote_lock");
    if (c.wiimoteLock < 15) c.wiimoteLock = 15;
    if (c.wiimoteLock > 60) c.wiimoteLock = 60;
    c.wiimoteDead = Settings_GetInt("controls.wiimote_deadzone") / 10.0f;
    if (c.wiimoteDead < 0) c.wiimoteDead = 0;
    if (c.wiimoteDead > 5) c.wiimoteDead = 5;
    c.wiimoteInvert = Settings_GetInt("controls.wiimote_invert") != 0;
    const char* wp = Settings_Get("controls.wheel_pedals");
    c.wheelPedals = !strcmp(wp, "swap") ? 1 : !strcmp(wp, "one") ? 2 : 0;
    c.msaa = Settings_GetInt("graphics.msaa");
    if (c.msaa != 2 && c.msaa != 4 && c.msaa != 8) c.msaa = 0;
    const char* is = Settings_Get("graphics.internal_scale");
    c.internalLines = !strcmp(is, "auto") ? -1 : !strcmp(is, "1.5") ? 720 :
                      is[0] >= '1' && is[0] <= '4' && !is[1] ? 480 * (is[0] - '0') : 0;
    const char* tf = Settings_Get("graphics.texture_filter");
    c.texFilter = !strcmp(tf, "bilinear") ? 1 : !strcmp(tf, "trilinear") ? 2 : !strcmp(tf, "aniso16") ? 3 : !strcmp(tf, "aniso4") ? 4 : !strcmp(tf, "auto") ? 5 : 0;
    c.menuOnTab = Settings_GetInt("game.menu_on_tab") != 0;
    c.videoSharpen = Settings_GetInt("graphics.video_sharpen") != 0;
    const char* uf = Settings_Get("graphics.ui_filter");
    c.uiFilter = !strcmp(uf, "smooth") ? 1 : !strcmp(uf, "sharp") ? 2 : 0;
    c.texCache = !strcmp(Settings_Get("graphics.texture_cache"), "game") ? 0 : 1;
    return c;
}

static HostCfg& Cfg() {
    static HostCfg c = Load();
    return c;
}
static SRWLOCK g_cfgLock = SRWLOCK_INIT;

HostCfg host_cfg() {
    HostCfg& current = Cfg();  // finish lazy initialization outside the publication lock
    AcquireSRWLockShared(&g_cfgLock);
    HostCfg copy = current;
    ReleaseSRWLockShared(&g_cfgLock);
    return copy;
}

// Keep settings reads and file access outside the lock taken by the audio and pad workers.
void host_cfg_reload() {
    HostCfg& current = Cfg();
    const HostCfg next = Load();
    AcquireSRWLockExclusive(&g_cfgLock);
    current = next;
    ReleaseSRWLockExclusive(&g_cfgLock);
}
