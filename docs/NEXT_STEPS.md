# Next steps (written 2026-11-17, end of night)

**Resume here: handoff/PORT_RESUME_2026-12-08.md (matching workspace).**

## Update 2026-12-08
- Pinned to decomp 68bfa90c5a (100% matched, all names in); five tracks raced and their scenery checked 2026-12-08, Canada not yet. Regression sweep clean; custom MP3 and audio by ear not retested.
- Race speed follows the clock. Speed steps 1 (cheaper GL batches, be6ceae) and 2 (render thread, sdk/renderthread.*) are in;
  NICECRASH_RENDERTHREAD=0 is the old path. Measure with NICECRASH_SPEEDLOG=1 (copies drawn, pictures shown).
- Skipped pictures fixed: one that misses its retrace is shown as soon as it is copied (shown = copies in every run).
- GX fog drawn (NICECRASH_NOFOG=1 off; not its range adjustment). GXPeekZ reads the real depth a frame or two late, one
  point per frame, for the sun's visibility test (NICECRASH_PEEKLOG=1). Neither compared with Dolphin yet.
- Button remapping: launcher Settings > Controls (lib/bindings.h; controls.key_* / pad_*, read at game start). Checked with
  scripted KEY_/PAD_ input and --ui-shot; a real pad in the launcher, and clicking through it, are not tested yet. The
  launcher's capture sees XInput pad 1 only. Its "Device" and "Steer with" rows did nothing in the game and are gone.
- Graphics presets Auto (the defaults: Balanced on Intel built-in graphics, Medium elsewhere, said as "Picked for this PC") / Low / Balanced (720p) / Medium (the window's size) / High / Custom: launcher Graphics page and in-game menu (lib/presets.h, the rule in lib/gpuclass.h).
  High raced in Mexico with 4x MSAA; the sun's depth test reads real depths with MSAA on.
- On-screen fps counter: DONE (graphics.show_fps; sdk/menu.cpp sdk_fps_frame). New pictures per second, top left, in the black strip above the picture; not in F12 screenshots. Full screen untested. Over Remote Desktop, read it with V-sync off: with V-sync on RDP caps it at ~30 (a flat 32 on the Ryzen, 2026-12-09).
- Save backups: DONE (lib/savebackup.h). The game copies a changed save to nand_backups at start (newest 10); the launcher's
  Game files page restores one, backing up the current save first. Rules tested on scratch saves; Restore not clicked by hand.
- Smoother scenery: DONE (user 12-08, no AI scenery). World textures use the game's own mip levels in every filter mode; the default
  texture filter is now aniso16. NICECRASH_COMPARE takes matching pictures of graphics modes.
- Truck shadows: DONE (12-08). They never worked: the CPU read format 0x11 models big-endian (patches/shadow-verts.patch.txt) and
  the two shadow passes drew unculled, cancelling out (ApplyCull, colour-off draws only). The dark MSAA ground lines were scraps
  of these; alpha copies also round to 6 bits with MSAA. Truck paint: smooth reflection lookups (gxtev.cpp fine[]). Tested on
  Mexico only. Shadow and paint speed not measured on a quiet PC. All other draws are still unculled.
- Re-pinned on b161d3cbca (12-08, all 584 function names), then 83f0e394c3 (243 variable names, moduletag.h; unlockall hunk), then 5f2f332bd0 (matrix merge, 61 names), then 5c640b1160 (pushed fork runtime-decomp; ClampByte, collvol; no port change): 12 patch lines, vi.cpp and weak_inlines.cpp renamed; 360 units
  clean; race, menus, STATECHECK/VTXCHECK (0 differences) and a 5-minute soak passed. Next re-pin: the TC's next batch
  (see each dossier LANDING.md). build/t3/patchcheck.py, patchfix.py and oldnames.py find stale names.
  drsurf.cpp in the decomp could take the 0x11 case.
- A race-load crash reading 58273380 = build/dumptables/game.tsv written by another decomp version; link.py now uses
  build/gamesrc/dumptables.tsv (prep.py).

## Where things stand
- Port master is at `3c8b68f` (nothing pushed); decomp pin `cf6990eea`.
- Live tester zip: `NiceCrash-2026-11-17-9e9d7ae.zip` on mossywilliams.com behind the hidden "byte" link
  (beneath.html). The brother has downloaded it; his gameplay report is pending.
- Commits AFTER the tester zip, not yet in `build/NiceCrashGame.exe` or any zip:
  - `1371724`: truck paint reflections (indirect texture lookups use the map's own filter and wrap).
  - `aba7d75`: smoother menus and HUD. A live "Sharp" upscale (the default) plus a "Menus and HUD" AI step under
    Enhance my game.
  - `874b61a`: the Tutorial autopilot now passes Basics 1 and 2 up to Terrain Morph.

## To do, in order
1. **DONE 2026-11-17 late** (build/NiceCrashGame.exe + launcher rebuilt at 91d7e87): Sharp menus are crisper than
   "game" at 1920x1080, the truck paint is smooth (no blocks), and 33 lesson starts + 3 HOME opens in one 400 s run ran
   with no crash or PANIC. Still worth a look: ground ripples/overlays (indirect lookups) and an Excite Race with AI.
   Original step: **Rebuild and check the three commits above together.** Full `sh tools/gametrial/link.sh` and `sh build.sh`,
   then:
   - the truck from behind in the Tree Run: smooth reflections like the user's reference
     (`build/t3/reflhunt/reference_truck_reflections.webp`);
   - the ground ripples and overlay effects that use indirect lookups (see
     `docs/investigations/truck_reflections_2026-11-17.md`);
   - the menus and HUD at 1920x1080 with Sharp on and off (`docs/investigations/ui_textures.md`);
   - 3+ race loads in one run plus HOME open/close, with no PANIC.
2. **DONE 2026-11-23** (3980be1): pinned cdc03e26b6; patches follow the decomp's renames; nanscan debug patch removed;
   6 min play-test clean. Original step: **Re-pin the decomp** (ask TC for the latest good commit). Pending, all PC-safe:
   - `2c00b4efd`: fn_801DCEC0 prototype;
   - `17b044b8c`: StackAlloc string;
   - `08dc91f44` + `8570465f0`: the MP3 tables are now generated at build time (the port doesn't build sdk_mp3);
   - `64d28092c`: davmap `% 0` guard.
   After pinning: build, play-test, and check that every port patch still applies once.
3. **New tester zip** from that commit (`tools/package/make_package.py --zip`, then the scan). Get the user's OK
   before it goes online (TC uploads through the Hostinger connector). Test boots run windowed and off-screen.
4. **Autopilot:** steer to the Power Item, then the remaining lessons
   (`docs/investigations/tutorial_autopilot_2026-11-17.md`). Testing tool only.
5. **DONE 2026-11-23**: launcher Graphics page has the "Sharpen videos" row. Original: add the "Sharpen videos" row (`graphics.video_sharpen`) to the launcher's Graphics page (it's only
   in the in-game menu today).
6. **Gameplay smoothing beyond menus:** the HUD and gameplay textures via the same pack system (ui_textures.md
   covers the next steps).
7. **DONE 2026-11-23 (653277e)**: playback verified by recording; choosing it from the Options "Track Music" menu is
   not yet checked by hand. Folder: audio.music_folder, default %USERPROFILE%\Music\Nice Crash (an EXCITE TRUCK
   subfolder first, like the SD card). FOR THE NEXT TESTER ZIP: include the decomp's src/sdk_mp3 sources and
   tools/mp3/gentables.py (the package excluded sdk_mp3 while it carried DOL tables; they're generated locally now),
   then rescan. Original: **MP3 custom soundtrack** (the user wants it). The game's SD-card MP3 player becomes a music folder on PC:
   implement the TMCCMP3*/VF* stubs, build the decomp's sdk_mp3 with its generated tables (prep must run the
   decomp's `tools/mp3/gentables.py` like datagen), and turn the SD flag on when the folder has songs. Background:
   G7's notes, `handoff/dossier/port_support/G7_STUBS_TUTORIAL.md` in the matching repo.
8. **Remaining stubs** (49) that G7 ranked medium/low: alarms that never fire (OSSetAlarm), the WPAD simple-sync
   (Connect screen), and HOME's dry reverb. See the same G7 doc.

9. **VERY LAST (user 2026-11-23): a Triforce-style setup exe.** One small NiceCrashSetup.exe (like
   git.triforceproject.com/triforce's TriforceSetup.exe): installs to the user folder without admin, makes shortcuts,
   downloads the build tools (zig, Python, dtk, optional Real-ESRGAN) from their official sources on first run (confirm
   the sources with the user), then the launcher does disc + build as today; "Welcome back -> Update" from GitHub
   releases (github.com/ablindingnight/nice-crash), keeping saves and settings. Game files stay on the player's PC.

## Reminders
- Never edit the matching repo `excite-truck`. Never commit Nintendo data. Ask before downloading. Don't push
  unless asked.
- Bash sees a stale sandboxed copy of `%LOCALAPPDATA%\NiceCrash`. Read the user's real logs with PowerShell.
- Bash heredocs mangle backslashes (`\n` in C strings): use the Edit tool for those lines.
- Test games run hidden: `build/t3/runcode.ps1` (offscreen), scratch saves via NC_NAND/NC_SETTINGS. Copy
  `build/t3/nand_tut` for a profile with the Tutorial. Never rebuild `build/NiceCrashGame.exe` while the user is
  playing.
- Reaching a port stub exits with code 99 (`runtime/unimpl.cpp`); NICECRASH_UNIMPL=continue lists them.
- Debug switches: NICECRASH_LUMLOG (green-flash detector), NICECRASH_SKIPINVIS, NICECRASH_NORINGLE,
  NICECRASH_PAUSETEST / NICECRASH_NOPAUSECLOCK, NICECRASH_ENHANCE_PLAYTEST (launcher --enhance),
  NICECRASH_VIDEODUMP_MOVIE, NICECRASH_AUTOPILOT=1|2.
- NICECRASH_UNLOCKALL=1|2 (testing only, patches/unlockall): sets the game's debug unlock-all flag (=2 also opens
  every contest). Off unless the variable is set, so normal play is retail. Use with scratch saves (NC_NAND) only:
  a race run with it can write the save. The launcher never sets it.

## Drop the build-on-the-tester's-PC step (no zig/Python in the package), started 2026-11-23
Why: the package ships source + zig + Python because NiceCrashGame.exe compiled in tables made from the player's
main.dol. Goal: one prebuilt NiceCrashGame.exe with no Nintendo data, package ~156 MB -> a few MB, first run in seconds.

What read main.dol at build time, and what it does now:
- DUMP_DATA tables (decomp tools/datagen.py; 46 in the game, 5 in the HOME menu library) and the MP3 decoder's 407
  tables (decomp tools/mp3/gentables.py): **DONE 2026-11-23.** tools/gametrial/dumptables.py rewrites each definition
  into a view at its Wii address (`#define lbl_X (*(T (*)[N])0x8xxxxxxx)`, with a sizeof check); runtime/dolload.cpp
  already loads main.dol's data sections there, and the multi-byte fields' swap runs (from the marker types) go into
  port_dolfix_table via build/dumptables/*.tsv. Checked: every 16-byte window of those tables, in both byte orders,
  searched in the exe: the old exe held 7239, the new one 0 (4 hits are a plain 00 01 02 .. ramp); 110 s Tutorial
  autopilot run clean (profile keyboard, lesson, HUD); a custom-soundtrack MP3 recorded sample-identical to the old
  exe (and louder than a control run without it).
- link.py's retail-vtable and pointer-word recognition: still reads main.dol, but only at OUR build, and it writes
  host addresses, not DOL bytes (today: 0 vtables, 5 data-pointer words). Fine for a prebuilt exe.
  (gentables.py still needs a main.dol on the build machine too; only its names and shapes are kept.)

Next, in order:
1. **DONE 2026-11-23**: scan_package.py check 3 also looks for data-section runs in host byte order; in our exes a
   run fails inside a generated table (build/dumptables ranges) and is listed for review elsewhere (tables the decomp
   writes as source: nw4hbm's debug font, envelope tables; compiler_rt/mingw constants). The old exe fails (CRC
   table 0x802F8F08), the new one is clean. Needs build/dumptables from a game build. Standard CRC-32 tables
   (formula output, lib/crc.cpp's) are allowed by name.
2. **DONE 2026-11-23** (d9eefda): `make_package.py --prebuilt --dol <main.dol> [--disc DATA] --zip` links a fresh
   NiceCrashGame.exe into the package with build_info.txt (port commit, decomp pin), launcher fonts in build\fonts,
   runtime-library licences, README_PREBUILT.txt; no source, zig or Python. Zip 41 MB, of which ~40 MB is the optional
   AI upscaler (`--no-upscaler`: ~16 MB unzipped).
3. **DONE 2026-11-23**: launcher tasks::Prebuilt() (game exe next to it, no source): first run = find + verify +
   index (3.7 s from the .nkit.iso); "Rebuild" becomes "Check again".
4. **DONE 2026-11-23**: package scan clean; clean-profile test (LOCALAPPDATA pointed at a scratch folder): setup from
   the NKit image, then the packaged game off-screen: save-file prompt, Create Profile, keyboard.
5. **NEXT: the user's OK, then upload.** The zip is build/package/NiceCrash-<date>-<commit>.zip in the checkout that
   made it. When it is the release: update README.md "How to play" / "Why the game is built on your PC" (first run
   is about a minute now, no build) and attach the zip to a GitHub release. Not yet checked: PLAY from the launcher
   window itself (only `--launch-game`, which ran 45 s clean) and the in-game Track Music choice.
