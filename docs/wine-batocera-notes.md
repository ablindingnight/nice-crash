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
  - under Wine only (ntdll exports `wine_get_version`): also focused when no window is foreground, when Wine's own
    desktop window (class `#32769`) is the foreground window, or while Wine has never once reported our window as
    foreground ("focus never arrived");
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

- **Confirmed on real Batocera (2026-12-13):** Batocera 44, Wine 11.17, openbox, Mesa on Intel UHD 620 (tester build
  with this branch at 8b4db7f). The game got the focus at start, then a minute in Wine reported its desktop window as
  foreground (`[vi] focus off (foreground window 00020020, class "#32769", another process)`) with nothing else on
  screen; the log ends at `[vi] paused: … (game.pause_unfocused)` and `[ax] muted`: the game froze. The fallback now
  counts Wine's desktop window as "nothing in front" (game and launcher pad). Reproduced locally under Wine 9.0 with
  a helper that puts the desktop window in front at 25 s: the build before this change paused at frame ~1200 and never
  resumed; with it the race runs on (frame 3601) and the log says `[vi] focus on (… "#32769", another process): Wine
  fallback`. Focus lines now also note a change between "our window in front" and "focused by the fallback".
- **Black screen after the Windows key (Batocera, same box):** the Windows key showed Wine's desktop (`focus off …
  "#32769"`, paused, muted); after Alt+Tab the log says `focus on (… none): Wine fallback`, `resumed after 11.3 s`,
  sound back, but the picture stayed black: the game counted as focused again, yet its window was never brought back
  in front (Wine still reported no foreground window). Fix: when the game turns focused through the Wine fallback
  after its window had been in front, it restores the window if minimised, shows it, puts it on top and asks for the
  focus, once per change (20 a run at most; never for test windows), logging `[vi] raised the window (Wine fallback):
  it was minimised|shown|hidden; focus request granted|refused, foreground now ours|not ours`. Reproduced under Wine
  9.0 with a helper that hides the game window and puts the desktop window in front: before, the game ran on with its
  window hidden for good (sound, no picture); now `raised the window …: it was hidden; … foreground now ours` and the
  window is back. A window that is really minimised (iconic) still pauses until it is restored (Alt+Tab under a
  window manager restores it; then the raise runs as the pause ends). Not done here: the launcher's own hand-off
  after "Quit to launcher" (batocera-m1 lane).
- **Black picture after plugging in an HDMI TV (Batocera, same box, borderless on the laptop's eDP-1):** sound went
  on, picture black. The game did nothing on a display change. Now, under Wine only, `WM_DISPLAYCHANGE` logs
  `[vi] display changed: WxH, N bits`, puts a borderless/fullscreen window back over its monitor (monitor looked up
  again, `[vi] borderless window now WxH`) and raises it (`raised the window (display changed)`). Checked under Wine 9.0
  by moving the borderless window to 800x450 and sending the message: before, it stayed there; now back at 0,0
  1920x1080 and still drawing. A real xrandr hot-plug can't be done under Xvfb, so whether this is all the TV case
  needs is for the tester to say (their log will show these lines). On Windows nothing changes (Windows moves windows
  itself on a display change).
  Later finding: on that laptop (Intel UHD 620 + GTX 1050) Batocera switched to the NVIDIA 580 driver as the PRIME
  primary GPU after the HDMI plug and a reboot, and from then even Batocera's own menu was black with no game
  running. So the TV black screen was at least partly Batocera's hybrid-GPU switch (Theo set `nvidia-driver=false`).
  The display-change handling stays (right for a real hot-plug), but it is unproven until a single-GPU test.
- **Batocera runs only (review, 2026-12-13):** the fallback (no foreground / Wine's desktop window / focus never
  arrived = focused) and the window raise first applied to every Wine run, so on a normal Linux desktop (Steam Deck
  desktop mode, Lutris, plain Wine) the game would never pause or mute in the background and could take the focus back
  up to 20 times. They now apply only to a Batocera run, decided once by `lib/kiosk.h` (shared with feat/batocera-m1):
  under Wine and started with `--play` (`NICECRASH_STARTED_BY_PLAY`), or from a `<name>.pc` folder, or with
  `portable.txt` beside the game; `NICECRASH_KIOSK=1|0` overrides. The log says which:
  `[vi] running under Wine … : focus fallback on (started with --play | a Batocera .pc folder | …)` or `off (a Wine
  desktop run …)`. The launcher's pad check follows the same test. Under any Wine the display-change handler still
  puts a borderless window back over its monitor, but raises it only in a Batocera run. The focus state read from the
  input/audio threads (`g_wine`, `g_kiosk`, `g_everForeground`, the `game.ignore_focus` cache) is atomic now.
  Checked under Wine 9.0 with the hide-the-window helper: without the flag the game logs `focus off (… none)` and
  pauses, no raise; with `NICECRASH_STARTED_BY_PLAY=1` the fallback and the raise work as before; from a scratch
  `nc.pc\build\` folder: `focus fallback on (a Batocera .pc folder)`. Windows: race to frame 4200, checkers 0.
  **At merge with feat/batocera-m1** (agreed with that session): `lib/kiosk.h` stays the one test; delete
  `portcfg::Kiosk()` (31c386d, no callers) and have portconfig use `kiosk::UnderWine()`. To decide then:
  portconfig's `FindPortableRoot` also honours `NICECRASH_PORTABLE=0|1`, which `kiosk::Active` ignores
  (`NICECRASH_KIOSK=0|1` overrides it instead); either make kiosk.h honour NICECRASH_PORTABLE too or leave the two
  switches separate (one for where saves live, one for the focus workarounds).

### 1b. Every host-side delete leaked under Wine (HIGH; found by running under Wine 9.0)
- **Evidence:** `runtime/crash.cpp` `port_host_free` (called by the game's `operator delete` for every pointer outside
  the game heaps, `patches/host-allocator.patch.txt`) freed a block only if `HeapValidate(GetProcessHeap(), …)`
  accepted it. Windows' C runtime allocates from the process heap; Wine's msvcrt/ucrtbase allocates from a private
  heap of its own, so under Wine every check failed and the block was skipped.
- **What the player would see:** memory growing all session (every `std::string`, vector and map freed by host code
  in sdk/ and runtime/), in a 32-bit process: an out-of-memory crash after a long session, plus
  `[delete] … is not a heap block (not from malloc); not freed` lines in the log from the first second.
- **Fix:** validate against `_get_heap_handle()`, the heap malloc really uses (the process heap on Windows: no change
  there; Wine's private heap under Wine).

  Also: the `[delete]` logger was meant to log once per caller, 32 callers at most, but past 32 it logged (and
  loaded symbols) on every call: v0.4.1 under Wine wrote 7399 `[delete]` lines in 67 s. Now silent past 32.

### 1c. The launcher crashes at start under plain Wine (HIGH; found by running under Wine 9.0)
- **Evidence:** `host/src/launcher/ui.cpp` Init/TryFamily. The launcher looks its fonts up by name:
  `FontFamily(name, &privateCollection)` for the bundled Barlow / JetBrains Mono, then Windows fonts (Bahnschrift,
  Segoe UI, Arial). Wine 9.0's GDI+ lists all 7 bundled families (`GetFamilies`) but finds most of them by name only
  sometimes (Barlow Medium and SemiBold yes; Barlow, Barlow Condensed, JetBrains Mono no), and a Wine prefix has none
  of the Windows fonts, so those font slots stayed null and `TopPad` read through a null pointer.
- **What the player would see:** v0.4.1's own `NiceCrash.exe` (C:\Games\NiceCrash, untouched) shows its window and
  then dies: `wine: Unhandled page fault on read access to 0000000000000000 at address 00000001400338E1`. Proton
  ships Arial look-alikes, so under Proton the fallback to Arial may have saved it; plain Wine (or a Batocera Wine
  without those fonts) crashes.
- **Fix:** when the name lookup fails, take the family from the collection's own list (same name). Further
  fallbacks: GDI+'s generic sans serif, then any installed family, and with no font at all `Init` fails with a
  message instead of crashing later. Any fallback is logged (`[ui] font N: <name> (…)`). `NICECRASH_FONTLOG=1`
  now writes to stderr. Checked: under Wine every font resolves to its first choice and `--ui-shot home` renders
  correctly; on Windows the same fonts (Barlow Condensed Black / Barlow Medium / JetBrains Mono), no fallback lines.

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
0. Did v0.4.1's launcher open at all, or did they start NiceCrashGame.exe directly? (Under plain Wine 9.0 it crashes
   after its window appears, finding 1c; Proton may have been saved by its Arial look-alikes.) Which Wine/Proton
   build does Batocera use?
1. Start the game from the launcher with a pad: do the launcher menus react to the pad? Does the race start, does pad
   1 drive, is there sound (with the audio fix)?
2. Send the game log (Last run > Save report, or `AppData/Local/NiceCrash` in the Wine prefix) and look for:
   `[vi] running under Wine …`, `[vi] asked Wine for the focus: …`, `[vi] focus …` lines, `[vi] paused …`,
   `[vi] OpenGL …` (should say Mesa / Intel, not llvmpipe), `XInput available`, `DirectInput pad …` lines.
3. If the game still freezes, is silent, or ignores the pad: add `game.ignore_focus=1` under `[game]` in
   settings.ini (or set `NICECRASH_GAME_IGNORE_FOCUS=1`) and try again.
4. Graphics: try the Low preset; report the fps (Esc > System > Measure performance).
5. Two pads (if they have them): does player 2 appear only once in Controls > Controllers?

## Testing under Wine locally (done 2026-12-13, with Theo's OK)
Setup: WSL2 Ubuntu 24.04, Ubuntu's Wine 9.0 (`wine wine64 wine32:i386`, plus `libgl1:i386 libglx-mesa0:i386
libgl1-mesa-dri:i386` for the 32-bit game), Xvfb `:99` with **no window manager** (the Batocera case; nothing shows
on the Windows desktop), a fresh prefix `~/nc-wine` with drive `K:` -> `/mnt/c`. Mesa there is **llvmpipe**
(software), not Intel iris, so speed says nothing about the N100. Scripts (scratch, not in the repo): the game is
run with `EXCITE_TRUCK_DISC`, `NICECRASH_DOL`, `NICECRASH_SETTINGS_FILE`, `NICECRASH_NAND` (scratch copies),
`NICECRASH_MUTE=1`, `NICECRASH_LAUNCHED=1` (focus pause and mute active), `NICECRASH_INPUT`/`AUTOPILOT` (Mexico race),
`NICECRASH_SHOT`.

Results:
- **This branch's game:** races to frame 5400-6600 in about 100 s on llvmpipe; `[vi] running under Wine 9.0`,
  `asked Wine for the focus: granted`, `focus on (… "NiceCrashGame", this process)`, `OpenGL 4.5 (Compatibility
  Profile) Mesa … llvmpipe`, vertex streaming on, XInput and DirectInput available, 0 `[delete]` lines. Pictures right.
- **v0.4.1's game (before these fixes):** also races. With bare Xvfb, Wine made our window foreground by itself, so
  **the focus freeze did not reproduce here**; the focus fallback stays as a safeguard for setups where Wine follows
  a window manager or compositor that never activates us (Batocera's own session may differ; the reporter's log
  will tell). It wrote 7399 `[delete]` lines in 67 s (finding 1b).
- **v0.4.1's launcher:** crashes after its window appears (finding 1c). This branch's launcher: runs, renders right.
- **No 32-bit GL installed:** the game logs `[vi] no OpenGL 3.0 driver (OpenGL none, none)` and shows its message box
  (exit 93 once dismissed): graceful.
- **Audio** (fix/audio-device-2's build, for the audio session, master volume 0): WSLg's PulseAudio works through
  Wine (`PulseAudio Output`, `RDP Sink`); details in that session's notes, not on this branch.
- One Windows check run of the `wine3` build ended early (exit 0xFFFFFFFF at the menu movie, about frame 900, no crash
  line): another session's test script force-stopped every NiceCrashGame.exe by name at that moment (it told us so).
  Not a bug; the rerun passed the whole race with all checkers at 0.

Not covered locally: Intel iris speed, Proton (vs plain Wine), real pads through winebus/SDL, HDMI audio, a TV's
refresh rate, Batocera's own window/compositor setup.
