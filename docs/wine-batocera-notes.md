# Nice Crash under Wine/Proton (Batocera, Intel N100): audit notes

2026-12-13, branch `fix/wine-compat`. Prompted by GitHub issue 2: a player runs Nice Crash on Batocera (a Linux
retro-gaming distro) through Proton/Wine on an Intel N100 (integrated graphics, Mesa), HDMI audio to a TV, a pad,
and probably no normal desktop or window manager. Their own bug (no audio; the device name cut to 31 characters) is
fixed separately on `fix/audio-device-2` (sdk/ax.cpp, lib/audiodev.h, the launcher's Audio page). These notes cover
everything else that setup is likely to hit.

Nothing here was run under Wine: there is no Wine on the dev PC (see "Testing under Wine locally" at the end).
"Fixed" means changed and checked on Windows (no regression); whether it helps under Wine needs the reporter.

## Fixed on this branch

### 1. Focus never arriving under Wine: game deaf, mute and frozen (HIGH)
- **Evidence:** `sdk/vi.cpp` `sdk_vi_has_focus()` was `GetForegroundWindow() == g_hwnd`. It gates the keyboard
  (`sdk/input.cpp` Key(), CurrentHold), player 1's pad (`sdk/input.cpp` PadHold / PadState: `sdk_vi_has_focus() ||
  chan != 0`), the mouse pointer, `audio.mute_unfocused` (`sdk/ax.cpp:207`) and, with its own copy of the test,
  `game.pause_unfocused` (`sdk/vi.cpp`, the retrace). Both settings default to 1 for launched runs
  (`lib/settings.cpp`, `sdk/hostcfg.cpp:30-31`).
- **Why Wine:** Wine's foreground window follows what the X11/Wayland window manager says. With no window manager
  (Batocera's console-like session), or one that Wine doesn't follow, our window may never become foreground. The
  launcher had the same gate for its pad (`host/src/launcher/launcher.cpp` PollPad).
- **What the player would see:** the game window appears and freezes on its first picture (the focus pause never
  ends), or, if it does run, no sound and pad 1 / keyboard do nothing. Nothing in the log said why.
- **Fix:** `FocusedNow()` in `sdk/vi.cpp`, used by everything above:
  - our window foreground: focused (as before; Windows behaviour is unchanged);
  - under Wine only (ntdll exports `wine_get_version`): also focused when no window is foreground, or while Wine has
    never once reported our window as foreground ("focus never arrived");
  - new setting `game.ignore_focus=1` (settings.ini, or `NICECRASH_GAME_IGNORE_FOCUS=1`): always focused, on any
    system: the escape hatch if the automatic fallback is not enough (for example if Wine reports some other window,
    after ours was foreground once).
  - Under Wine the game also calls `SetForegroundWindow`/`SetFocus` on its window once it is shown (not for hidden or
    off-screen test windows), and logs whether Wine granted it.
  - The launcher's pad gate (`PadFocus()`) has the same Wine fallback, only while the launcher is shown and no game
    runs, and honours `game.ignore_focus`.
- **Log lines added:** `[vi] running under Wine <version> (<host OS>)`, `[vi] asked Wine for the focus: granted|refused`,
  `[vi] focus on|off (foreground window …, class "…", this process|another process|none)` with ": Wine fallback" or
  ": game.ignore_focus" when the fallback decided (first 40 changes), `[vi] paused: the window is in the background
  (game.pause_unfocused)` and `[vi] resumed after N s`.
- Note for the audio bug: with `audio.mute_unfocused=1` (default) an unfocused window under Wine is silent too, so
  "no audio" reports from Linux could be this as well as the device-name bug.

### 2. The graphics driver was not in the log (LOW, diagnostics)
- **Evidence:** `GL_RENDERER` was only read for the performance report (`sdk/perf.cpp:168`) and for the "no OpenGL 3"
  error (`sdk/vi.cpp`).
- **Fix:** every run logs `[vi] OpenGL <version>, <renderer>, <vendor>` once the context is made, so a Batocera log
  shows Mesa/iris (or llvmpipe, which would mean no GPU acceleration in that Wine prefix).

### 3. Enhanced movies failing silently (LOW)
- **Evidence:** `sdk/movie.cpp` Open(): every Media Foundation failure (`MFStartup`, `MFCreateSourceReaderFromURL`,
  `SetCurrentMediaType`, `GetCurrentMediaType`) returned false with no log line. Only used when
  `graphics.enhanced_assets=1` and `cache\enhanced\<movie>.mp4` exists; otherwise the original Bink movie plays.
- **Why Wine:** Wine's Media Foundation decodes H.264 through GStreamer; a prefix without the GStreamer plugins
  (common outside Proton) can't open the files.
- **What the player sees:** the original movie instead of the enhanced one (already graceful). Now the log says
  `[movie] enhanced <file> not used: <step> failed (0x…); the original movie plays`.

### Checked on Windows (2026-12-13)
- Game: `NICECRASH_JOBS=2 NICECRASH_LINK_OUT=build/t3/wine1/NiceCrashGame.exe sh tools/gametrial/link.sh`:
  units 360, clean 360, with errors 0, link OK. Launcher: `NICECRASH_OUT="$PWD/build/t3/upd" sh build.sh`: built.
- Hidden Mexico race to frame 4200 (sw.sh, offscreen, muted) with `NICECRASH_STATECHECK=1 NICECRASH_VTXCHECK=1
  NICECRASH_RACECHECK=1`: 0 different / 0 changed on all three; the race plays normally. The log shows the new
  `[vi] OpenGL …` line and one `[vi] focus off (… another process)` (test windows are never focused; not a Wine run,
  so no fallback).
- A short run with `NICECRASH_GAME_IGNORE_FOCUS=1`: `[vi] focus on (… another process): game.ignore_focus`.

## Checked, no change needed
- **Music (custom soundtrack / Track Music):** MP3s go through the game's own SDK decoder (`sdk/vfmusic.cpp`), not
  Media Foundation. Nothing Wine-specific.
- **OpenGL needs:** a legacy `wglCreateContext` context (compatibility profile), GLSL `#version 120`, fixed-function
  client arrays, `glBufferStorage`/fences for vertex streaming (`sdk/gxtev.cpp` Stream(), falls back to client arrays
  with a log line), FBOs, `glRenderbufferStorageMultisample` (MSAA clamped to the driver's maximum, `sdk/xfb.cpp`).
  Mesa's iris driver (N100) offers compatibility profile 4.6 through Wine's opengl32, so all of this is present.
  Missing entry points are already logged (`[tev] … missing: TEV shaders off`, `[gl] vertex streaming failed`).
- **Graphics presets:** Low = internal scale 1 (480 lines), MSAA off, game texture/UI filters, no video sharpening
  (`lib/presets.h`). That is the right suggestion for an N100 on a 1080p TV.
- **Window modes:** borderless/fullscreen is a `WS_POPUP` window over the monitor rectangle, no display-mode change
  (`sdk/vi.cpp` ApplyWindowMode), which is the mode Wine handles best. Monitor enumeration and
  `EnumDisplaySettings` refresh-rate reading go through Wine's xrandr data; a reported rate below 59 Hz turns V-sync
  off (a 50 Hz TV mode keeps full speed), 0/1 Hz counts as unknown.
- **Update check:** WinHTTP on a background thread with 6 s timeouts (`host/src/launcher/update.cpp`); offline it just
  shows nothing. Fine under Wine.
- **File dialogs / disc import:** `IFileOpenDialog` works in Wine; Linux files appear under `Z:\` (e.g.
  `Z:\userdata\roms\...`), which the importer treats as any Windows path.

## Only suspected (needs the reporter's log)
- **Doubled pad (MEDIUM if real):** DirectInput pads are skipped when their device path has `IG_` (XInput pads,
  `sdk/input.cpp` IsXInputDevice). Wine's winebus adds `&IG_00` for pads it also offers through XInput, so this should
  hold, but if a Wine version does not, one pad shows as both an XInput pad and a DirectInput pad: player 2 would
  mirror player 1, and the Controllers list would show it twice. `controls.hide_doubles=1` is the workaround.
  Log evidence: `XInput available`, `DirectInput pad N: <name>` lines.
- **Launcher pad is XInput only** (`launcher.cpp` g_xget). A pad Wine exposes only through DirectInput/HID can drive
  the game but not the launcher; the player would need a mouse (or Batocera's pad-to-mouse) for the launcher.
- **No window manager, windowed mode:** `display.window_mode=windowed` gives an undecorated 1280x720 window in the
  middle of the TV with no way to move it. Suggest borderless/fullscreen (the default is borderless).
- **Launcher minimise on PLAY** (`launcher.close_on_play=0`): with no window manager `SW_MINIMIZE` may do nothing; the
  game window is mapped later, so it should still be on top.
- **PS4 / Switch 2 Pro HID paths** (`sdk/motionhid.cpp`, `sdk/motionsw2.cpp`): depend on Wine passing hidraw through
  (Proton can, for some pads; plain Wine depends on its winebus settings). If not, those pads still work as plain
  XInput pads via SDL, without tilt steering, light bar or rumble.
- **Enhance my game** (`tools/enhance`): needs a Media Foundation H.264 *encoder* (Wine has none in most builds) and
  Vulkan for Real-ESRGAN (winevulkan on Mesa ANV should work). Expect the movie part to fail with
  `enhance: cannot create …` or exit code 8 (`MFStartup`); textures may still work.
- **UTF-8 code page:** the exe manifests ask for UTF-8 (`activeCodePage`). If the Wine build ignores it, the game logs
  `[vi] warning: code page …, not UTF-8` and folders with non-English letters may not be found. Batocera paths are
  usually plain ASCII.
- **Where things live in the prefix:** settings, logs and saves in
  `<prefix>/drive_c/users/<user>/AppData/Local/NiceCrash`, game data in `%USERPROFILE%\Games\Nice Crash` (inside the
  prefix too). Fine, but the reporter needs that path to send a log.

## What to ask the reporter to test (v0.4.2 test build)
1. Start the game from the launcher with a pad: do the launcher menus react to the pad? Does the race start, does pad
   1 drive, is there sound (with the audio fix)?
2. Send the game log (Last run > Save report, or `AppData/Local/NiceCrash` in the Wine prefix) and look for:
   `[vi] running under Wine …`, `[vi] asked Wine for the focus: …`, `[vi] focus …` lines, `[vi] paused …`,
   `[vi] OpenGL …` (should say Mesa / Intel, not llvmpipe), `XInput available`, `DirectInput pad …` lines.
3. If the game still freezes, is silent, or ignores the pad: add `game.ignore_focus=1` under `[game]` in
   settings.ini (or set `NICECRASH_GAME_IGNORE_FOCUS=1`) and try again.
4. Graphics: try the Low preset; report the fps (Esc > System > Measure performance).
5. Two pads (if they have them): does player 2 appear only once in Controls > Controllers?

## Testing under Wine locally (not done: needs Theo's OK)
The dev PC has WSL2 with Ubuntu 24.04 and WSLg (Weston compositor, PulseAudio). Wine is not installed. Running the
game there would need `sudo apt install wine64` (or WineHQ's packages), i.e. a download. Caveats: WSLg's Mesa uses
the d3d12 driver (the PC's GPU through Direct3D), not Intel iris; WSLg has a compositor that manages windows, so the
"no window manager" case would need a bare Xvfb/Xephyr session without a WM (more downloads). It would still show
Wine-specific failures (focus, Media Foundation, pads through winebus, the UTF-8 manifest).
