# Content crash sweep (2026-11-23)

Goal: play as much of the game as scripts + `NICECRASH_AUTOPILOT` can reach before the tester does, and catch crashes
(`[crash]`), panics (PANIC/ABEND), `[unimpl]` stub exits (code 99), hangs, and visual breakage.

## Setup
- Test exe: `build/NiceCrashTest.exe` (`NICECRASH_LINK_OUT`, port master 3d202f1, decomp pin cdc03e26b6). The
  launcher's exe is never rebuilt.
- Runner: `build/t3/sweep/sw.sh <tag> <inputs> <secs> [VAR=value ...]`. It runs the game hidden and windowed (runcode.ps1)
  from a copy of the scratch save `build/t3/nand_tut`, with scratch settings and screenshots every 150 frames. It
  prints the exit status and any crash, panic or unimpl lines. Contact sheets: `build/t3/sweep/sheet.ps1 <tag> <from> <to> <step>`.
- A new profile with `NICECRASH_TUTLEVEL=6` has the mandatory Basics 1 done, so it opens on the main menu: Excite
  Race, Challenge, Versus (greyed with one remote), Tutorial, Options, Records.
- Menu inputs: `790:2,950:2,1150:DOWN,1250:DOWN,1350:2`, then 2 every 200 frames until ~3800 (profile name), then
  the route below.
- Custom music: `build/t3/sweep/music/track1.mp3` (one MP3 copied from the user's Music folder), `NICECRASH_MUSIC_DIR`.

## Coverage and findings
No crash, panic, unimpl exit or hang in any run so far. Every run ended by the time limit with the game still
running.

| Run | Content | Result |
|---|---|---|
| er1, er2 | Excite Race, Bronze cup: Mexico "Greenhorn Gulch" (1st, grade B), Fiji "Atoll Hop", later cup races (forest track, 3 laps) | ok: race, results, grade, New Achievement Points, colour unlock ("Victory Red"), Next/Retry menu |
| se1 | Excite Race, Super Excite / Silver cup | locked for a new profile (expected); cup screen ok |
| ch1, ring2, crush2 | Challenge, Normal: Gate Canada, Gate China | ok: gates, MISSED, OUT OF TIME, time bonus, grade, high scores, Next/Retry/View Replay |
| vs1 | Versus with a scripted remote 2 (`NICECRASH_INPUT2`, new) | ok: player 2 truck/colour select, 2-player split-screen race |
| sv1, reload | save during play, then boot from that save | ok after the fix below: "Wrote 344064b to foo.bar"; the reload skips profile creation and races |
| Tutorial | all lessons (see tutorial_autopilot_2026-11-17.md) | ok, except Power Item (autopilot route, not a bug) |
| er3 | Excite Race on the scratch profile: Scotland "Sylvan Glen" (3 laps) | ok |
| rp1 | Excite Race Fiji "Atoll Hop" (grade C), then View Replay | ok: replay with camera/pause/restart/exit overlay, back to Next/Retry/View Replay |
| opt3, mus2 | Options: Music Volume, SFX Volume, Race Music (All Default / All Random), Erase Data (not pressed) | ok; the values change; backing out returns to the main menu / profile select |
| rec2 | Records: Achievements, Best Stunts, Best Times | ok (Best Stunts opened) |
| snd1 | truck select: Boulder, Firefly, Wolf; Summit and Serpent locked | ok |
| ring4, crush4 | Select Challenge below Gate China | Ring/Crush rows don't take the cursor on this profile (locked until Gate progress, it seems) |
| mus1/2, snd1 | custom soundtrack with `NICECRASH_MUSIC_DIR` = one MP3 | the folder is found and scanned ("VF: music folder ... found", `mp3: 1 tracks`, `0: "track1.mp3"`, `mp3: starting`). NOT verified: choosing it in a track's "+ Sound Options" (the PLUS press came before the track info screen) |

### Found and fixed
- **Saves "never written" was a test-script bug, not a game bug.** The scripts passed `cygpath -w $PWD/...`
  unquoted. The path has a space, so NICECRASH_NAND held two lines and every NAND call failed. The game's
  stdout said `rmemcard: NANDCreateAsync failed (-1)` and nothing reached stderr. sdk/nand.cpp now logs the folder
  and failed creates/opens (aa91e8b). Runs with the right path write and reload the save.
- Scripted remote 2 for Versus (aa91e8b).

### "Resource not found" messages: checked, retail behaviour (no port bug)
The port's debug-log patch shows the game's own debug prints, which retail builds don't print. Each name below was
looked up in the unpacked archives (`extracted/`) and searched for as raw bytes in every file on the disc
(`Excite Truck Entire Disc/DATA`):

| Message (per race) | What the disc has | Verdict |
|---|---|---|
| `gArtGet(blinkerup/dn/lt/rt.img)` | only `blinkerlt2/rt2.art` in common.res; the `.img` names appear only in main.dol | code asks for art that never shipped |
| `gArtGet(bar2.art)`, `gArtGet(extruck.art)` | only `ach_bar2.art` (uiaction.res); `extruck.art` only in main.dol | same |
| `texture: missing texture LTube5/6.tex, Xray.tex, hlparrow.tex, fencepol.tex` | the names are in race.res *model material lists* (e.g. `hlparrow.mod` names `hlparrow.tex`); no such texture files anywhere | models reference textures that weren't shipped |
| `betarace: can't open opt1_kenya.val` | nowhere on the disc (Kenya_Opt1.trk has `opt1a.val`/`opt1b.val`) | the code's name pattern has no data |
| `res: kenya.trk: never referenced ...` | files present but unused | informational |
| `artanim: unmapped integer player_bar` + `unmapped string 1..5` (race start) | artanim.cpp:403: the in-race HUD animation's `#1`..`#5` text slots (the multi-player position bar) get no strings in a one-player race | caller/data behaviour, byte-matched code |

Nothing is visibly missing in any screenshot. The Wii game would hit the same lookups.

## Follow-up (same night, part 2)

### Custom soundtrack in the menus
- Route: main menu 2 -> difficulty 2 -> cup 2 -> truck 2 -> colour 2 -> track info screen -> PLUS opens Sound Options
  (Music volume, SFX volume, SD Card). SD Card appears because the music folder has a song.
- SD Card -> "Select Music for This Track": Default / Random tabs and the list ("1. track1.mp3"). Highlighting a song
  is a live preview; only 1 (Back) saves the choice (decomp unk_8020F3B4.c fn_802111E4: no case for button 2).
- The player and the port's music folder work: `NICECRASH_MP3TEST=1500:0` -> `+OpenSd(/T0001.MP3)`,
  `VF: playing ...track1.mp3`, decoding starts.
- Not yet proven: the menu choice reaching the race. The race lookup runs at load
  (`DIAG lookup event 'career_mexico_excite_easy' count 0 entry mode 0 -> idx -1`), but the runs that should have
  saved the choice stalled or never logged the preview/save (see "Freezes" below). The Options "Race Music" row only
  offers All Default / All Random (it resets every per-track entry); there is no SD choice there.

### Truck select: FIXED 2026-11-24 (port 43ae081)
Cause: an x86 calling-convention mismatch from a decomp declaration copy. The menu's ModelWidget calls
MenuCustomView slot 0x14 as `Update(int x, int y, int w, int h, float dt)` (include/game/menucustomview.h).
caruimod.cpp's local copy declares `Update(f32 dt, int x, int y, int w, int h)`, and achview.cpp's
`Update(f32 dt)`. On PPC the float travels in f1 and the ints in r4-r7, so any order works; on x86 they share the
stack. CarUIScreen got x=-80 and h=<bits of dt>, its camera landed at (-2e8, -4.9e8, 2.5e8), and
TestPointVisibility culled the truck and the backdrop. Traced with temporary prints: the .car loads,
model->loaded = 1, CarUIModel::Draw runs, the visibility test rejects it. The port patch
`patches/menucustomview-update-order.patch.txt` uses the header's order in both files. Verified: trucks on the
turntable with the sky backdrop (`build/t3/evidence/truck_select_fixed.png`). The decomp fix (same codegen on the Wii)
was sent to TC; delete the patch once it lands.

### HOME menu black frames: FIXED 2026-11-24
While HOME is open (and as it closes), ~9% of presented frames were fully black: 17 of 189 and 18 of 198 sampled
frames, Mexico race, HOME at retrace 5000. A/B tests, each with HOME held open for ~2,000 frames:
- `NICECRASH_CPUCOPY=1` or `NICECRASH_NOCOPYRAM=1` (GPU copies without their RAM image): 0 black;
- skipping the RAM image of either big copy alone (640x448 shadow alpha `009dba00`, 512x512 ground layer
  `1289fc00`): 0 black;
- GpuCopy rendered every RAM readback through one shared static texture, re-specified with glTexImage2D whenever
  the size changed. In the HOME loop that happens twice a frame (640x448, then 512x512) while asynchronous PBO
  reads from it are still in flight. One readback texture per size: 0 of 197; the same build with the shared
  texture: 18 of 198.
Fix: `sdk/gxrender.cpp` keeps one readback texture per copy size, created once. Final check: 0 of 263 frames
over a race and ~2,000 frames of HOME (`build/t3/evidence/home_menu_fixed.png`). It was likely a driver-level
hazard (NVIDIA); a race against in-flight reads could also hit other screens with mixed copy sizes.

### Truck select / colour select show no truck (history; fixed above)
The truck and colour select screens are black with no truck model. Retail's CarUIScreen clears the screen on
purpose ("this screen has no background right now"), but it should draw the selected truck (caruimod.cpp). The
`.car` file loads when the screen opens (`DVDOpen Boulder.car`), yet a draw log of that screen
(`NICECRASH_DRAWLOG=2700`) holds only 11 draws, all 2D UI. The env-map (256x256) and shadow-alpha (640x448) copies
still run every frame. So the model's own draws never reach the renderer. Listed in ui_textures.md as "not
investigated"; still open.

### Long session 1 (40 min, one process)
- No crash. 54,600 frames, but only 6 races (the 2-only script kept replaying Mexico).
- Memory: private bytes 82 MB at 30 s, 137 MB at 10 min, then flat at 138-142 MB until 40 min (working set
  ~195 MB). No leak trend.
- The old flat-green detector flagged ~120 jumps; every saved one was a menu, a green ring gate or foliage. A
  colour-exact detector was added (below).

### Flash detector: colour-exact (sdk/vi.cpp)
`[lum]` lines now also give `paint` = the share of pixels near RGB (0, 225, 24), the exact colour of the
2026-11-17 flashes; > 0.1% flags `PAINT`. `NICECRASH_LUMSAVE=<n>` saves up to n frames, only the PAINT ones.
Validated on the old repro with the fix switched off (`NICECRASH_NORINGLE=1`, Tutorial Tree Run): 8 frames
flagged, all 8 the real green bars, no false positives.

### Results of part 2 (final)

**Green flashes: none.** Colour-exact detector on every presented frame, fix on (current build):

| Run | Content | Frames checked | Race/challenge starts | PAINT flags |
|---|---|---|---|---|
| trk_mexico | Excite Race Mexico "Greenhorn Gulch" (Retry loop) | 13,105 | 3 | 0 |
| trk_fiji | Fiji "Atoll Hop" | 12,339 | 3 | 0 |
| trk_canada2 | Canada | 13,507 | 3 | 0 |
| trk_canada (picked Scotland) | Scotland "Sylvan Glen" (3 laps) | 11,645 | 3 | 0 |
| trk_scotland (wrapped) | Mexico / Fiji again | 12,140 | 3 | 0 |
| long3 (45 min, one process) | Challenge Gate Canada, Retry loop | 68,637 | 47 | 8, all false alarms (below) |
| total | | 131,373 | 62 | 0 real |

- The 8 long3 flags are one spot of the Canada Gate challenge (11/130 stars, 8.5 s, by the watchtower), hit on 6
  attempts. The green there is the gate's two light beams, which sit near (0, 225, 24); trees and track draw
  normally. Sheet: `build/t3/evidence/gate_beam_false_alarms_long3.png`.
- Detector check with the fix off (`NICECRASH_NORINGLE=1`, Tutorial Tree Run): 8 flags, all real green bars:
  `build/t3/evidence/detector_validation_fix_off.png`.
- Earlier, the 40-minute Excite Race run (long, Mexico x6) used only the old detector; its saved frames were menus,
  ring gates and foliage.

**Leaks: none seen.** long (40 min) and long3 (45 min, 47 challenge starts) each in one process. Private bytes
rise during the first ~10 min (first loads), then stay flat at 138-142 MB; the working set stays ~193-197 MB
(`evidence/long_mem.csv`, `long3_mem.csv`).

**Custom soundtrack: works end to end.** Track info -> PLUS -> SD Card -> highlight "track1.mp3" -> 1 (Back)
saves; then OK starts the race. Log (diagnostic build, run alone): `DIAG preview idx 0`, `DIAG save idx 0`,
`deity: green flag!`, `+OpenSd(/T0001.MP3)`, `VF: playing ...track1.mp3`, `mp3: starting at W64` (playback). It
also works when 2 is pressed on the song before Back. The preview only starts once the race runs: the music
updater runs on race ticks.
`sdk/vfmusic.cpp` now logs `VF: playing <file>` per song. `sdk/ax.cpp` has `NICECRASH_WAV_SECS` for longer WAV
recordings. A WAV A/B correlation against the MP3 was inconclusive in a race (engine and effect sounds dominate),
so the proof is the log.

**HOME and pause: work.** In a Mexico race, the HOME menu opened (Wii Menu / Reset / Close) and closed back into the
race. Pause showed Resume / Restart / Sound / Quit; Restart restarted the race (countdown); Quit asks "Are you
sure?" (default No). Minor: the frames right after HOME opens and closes are fully black (a brief black flash),
`evidence/home_pause_restart.png` frames 5200/5400. Not compared with Dolphin yet.

**Freezes seen only with two test games at once (open, low confidence).** Three runs stopped presenting frames
while a second test game ran (the 40-minute run, which reads back every frame): hp1 just after pause, hp3 at race
start, musD on the track screen. The identical scripts run alone (hp4, musE) did not freeze. One more run, val2
(alone), vanished at retrace 4244 without a `[crash]` report; its rerun (val3) was fine. Testers run one game, so
this is likely GPU/driver contention between two GL processes, but not proven. Logs:
`evidence/freeze_hp1*.txt`.

### Locked content via NICECRASH_UNLOCKALL (2026-11-24)
New test-only switch (patches/unlockall.patch.txt, sdk/input.cpp port_unlockall): `=1` keeps the game's own debug
unlock-all flag set (lbl_8055D588: the demo menu's choice 13 sets it, the main menu loop clears it), `=2` also makes
every contest and bracket read as unlocked (fn_8027CEC4 / fn_8027D0E0). Scratch saves only.
- With it: Excite Race offers Excite / Super Excite / **Mirror**; Challenge offers Normal / **Super**; the Ring and
  Crush rows take the cursor. The cup screen still prints "Complete the Bronze Cup with a B to unlock" under
  Silver and up (text only; not yet checked whether they open).
- Runs (autopilot, hidden), all clean (no crash, panic or unimpl; LumLog paint 0):
  - **Ring, Super, Finland:** the whole challenge, through to its grade (D).
  - **Crush, Super, Mexico:** about 1.5 minutes of driving.
  - **Mirror, Bronze, Mexico "Greenhorn Gulch":** lap 1 with AI trucks, POW and air records.
  Sheets: build/t3/sweep/{ring,crush,mirror}.
- Speed: races ran at about 20-25 fps in these runs, menus at about 43 fps. This was measured while the user's
  local AI model was loading the PC. It is not a port finding; measure again on an idle PC (fps.sh, no LumLog).
- Stopped on the user's pause, unchecked: Super Excite / Silver-Platinum cups, the locked trucks (Summit, Serpent)
  in truck select, Gate on Super, other race locations.

### Not covered yet (next steps)
- Super Excite and the Silver/Gold/Platinum cups, the locked trucks, and the other race locations. Use
  NICECRASH_UNLOCKALL=2 (above). The input routes are in build/t3/sweep/*.res and the shell history: for
  difficulty, the default cursor is the last row (Mirror).
- Erase Data (scratch save only), pause > Exit.
- The val2 silent exit at retrace 4244 (no `[crash]` report): why the crash handler did not fire. TC asked for
  this on 11-24; not started before the pause.
- Covered since this list was written: choosing the custom MP3 (track info > PLUS > SD Card), HOME and pause >
  Restart during a race, long sessions (40/45-minute runs, no leak). See the sections above.

### Script notes
- With working saves, `build/t3/nand_tut` boots to Choose a Profile with one profile. The main menu is at ~frame
  1100 with `790:2,950:2`. Main menu order: Excite Race, Challenge, (Versus: skipped with one remote),
  Tutorial, Options, Records.
- Challenge: difficulty (Normal/Super), truck colour, Select Challenge list (Gate Canada/China, Ring Finland/Fiji,
  Crush Mexico/Scotland).
- Run at most 3 test games at once: 4 drop each to ~35 fps.

## Regression pass on the final build (2026-11-24, port 2e32ad8, decomp pin 1e13413fb4)
Test exe built from 2e32ad8. Every run had the colour-exact flash detector on, and every run ended by the time
limit with the game still running: no crash, panic or unimpl exit.

| Check | Result |
|---|---|
| Excite Race Mexico | full race, 1st, grade B, achievement screen, next race's colour select. 5,919 frames, 0 flash flags |
| Fiji | full race to the finish bonus, next race started. 7,630 frames, 0 flags (`evidence/regression_fiji.png`) |
| Canada | raced to lap 2/2 within the time limit. 5,266 frames, 0 flags (plus 4,974 in a second Canada run) |
| Scotland | raced to lap 3/3. 5,225 frames, 0 flags |
| Save and reload | the Mexico run's save, booted again: profile loads, Bronze shows 1/4 (`evidence/regression_reload.png`) |
| Custom soundtrack | track info > PLUS > SD Card > song > Back: after the green flag `+OpenSd(/T0001.MP3)`, `VF: playing ...track1.mp3` |
| HOME / pause | HOME opened and closed in a race with 0 black frames in 45 samples; pause > Restart restarted the race (its one dark frame is the normal fade) (`evidence/regression_home_pause.png`) |
| Truck select | trucks and backdrop shown without the old patch (decomp 1e13413fb4) |
