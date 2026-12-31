// The player's settings as the game uses them (lib/settings: %LOCALAPPDATA%\NiceCrash\settings.ini, shared with the
// launcher; NICECRASH_<SECTION>_<KEY> environment variables override). Loaded at start and on menu changes.
#pragma once

struct HostCfg {
    int windowMode;       // 0 windowed, 1 borderless (the whole monitor), 2 fullscreen (borderless too)
    int windowW, windowH; // windowed client size
    int windowX, windowY; // windowed position, or INT_MIN: centred
    int monitor;          // display.monitor
    bool vsync;
    bool frame60;         // display.frame_rate: 60 Hz retraces instead of the Wii's 59.94
    int vsyncLock;        // display.vsync_lock: 0 off, 1 on, 2 auto (sdk/vi.cpp)
    int queuedSwap;       // display.queued_swap: 0 off, 1 on, 2 auto (sdk/vi.cpp)
    bool widescreen;      // display.aspect: 16:9 / native = true, 4:3 = false
    bool showFps;         // graphics.show_fps: the frame rate on the picture
    int master;           // audio.master 0-100
    bool muteUnfocused;   // launched runs only (scripted test runs are often unfocused)
    bool pauseUnfocused;  // launched runs only
    bool rumble;
    int deadzone;         // controls.deadzone: percent of the stick's travel
    bool invertSteer;
    int steerCurve;       // controls.steer_curve: 0 smooth (the original), 1 linear (keys turn at once), 2 sharp
    float tiltSens;       // controls.tilt_sensitivity: 0..2 (percent / 100), scales steering
    float wheelLock;      // controls.wheel_lock: 0.1..1, the part of a steering wheel's turn that steers fully
    int wheelPedals;      // controls.wheel_pedals: 0 auto, 1 swapped, 2 both on one axis
    int keyboardVersus;   // controls.keyboard_versus: in Versus the keyboard is player 1 or 2 against the controller; 0 off
    bool wiimoteTilt;     // controls.wiimote_tilt: a real Wii Remote's tilt steers and leans (else its buttons only)
    float wiimoteLock;      // controls.wiimote_lock: degrees of turn for full steering (30, the Wii's)
    float wiimoteDead;      // controls.wiimote_deadzone / 10: degrees of turn that do nothing, on top of the game's own
    bool wiimoteInvert;     // controls.wiimote_invert: the remote steers the other way
    bool wiimoteLevelHeld;  // controls.wiimote_level = held: its forward/back level is how it is held when a drive starts
    bool launched;        // started by the launcher (NICECRASH_LAUNCHED=1)
    int msaa;             // graphics.msaa: 0/1 off, 2, 4, 8 samples
    int internalLines;    // graphics.internal_scale: 0 = the window's size, -1 = auto, else lines (1-4 = 480 x n, 1.5 = 720)
    int texFilter;        // graphics.texture_filter: 0 game, 1 bilinear, 2 trilinear, 3 anisotropic 16x, 4 anisotropic 4x, 5 auto
    int uiFilter;         // graphics.ui_filter: 0 game, 1 smooth, 2 sharp (2D art upscaled live, sdk/uiscale.cpp)
    int texCache;         // graphics.texture_cache: 0 game (the Wii's 1.5 MB), 1 auto (sdk/os.cpp port_mip0_heap)
    bool videoSharpen;    // graphics.video_sharpen: movies sharpened and upscaled bicubic, live
    bool menuOnTab;       // game.menu_on_tab: Tab opens the Nice Crash menu too (Esc always does)
};
HostCfg host_cfg();  // a private snapshot, valid across reloads
bool host_weak_gpu();    // Intel's built-in graphics (not Arc): the auto settings go lighter (GL thread only)
void host_note_gpu();    // the GL context is made: keep the renderer's name, in settings.ini too (GL thread only)
const char* host_gpu_name();  // the renderer's name the rule reads ("" before the GL context; any thread)
int host_tex_filter();  // texFilter with auto settled by the graphics card (sdk/gxrender.cpp; GL thread only)
void host_cfg_reload();  // re-read after the in-game menu changed a setting
