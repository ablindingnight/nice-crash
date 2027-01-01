# Nice Crash

**An unofficial native source port of Excite Truck (Wii), built from a full
[matching decompilation](https://github.com/ablindingnight/excite-truck): the game's own code, rebuilt for PC.**
Bring your own disc: **no game files are included**. Everything is read from your own copy at run time.

![Nice Crash launcher: ready to race](docs/images/launcher-home.png)

> **Playable from start to finish**: every cup at all three levels, all challenges, all 40 trucks and the whole career with its unlocks (Super Excite included). Not affiliated with or endorsed by Nintendo or Monster Games.

## How to play

**You need**
- your own **Excite Truck disc** (USA REXE01, Europe REXP01 or Japan REXJ01), dumped from your Wii to a disc image (`.iso`, `.rvz`, `.wbfs`,
  `.wia`, `.gcz`, `.ciso`) or extracted with Dolphin (right-click the game > Properties > Filesystem > Extract Entire Disc).
  A plain `.nkit.iso` works too; if the launcher says an NKit image can't be read, convert it with Dolphin
  (right-click the game > Convert File > ISO or RVZ) and pick that file. The game's text comes from your disc: a USA disc has
  English; European and Japanese discs also have French, German, Italian, Spanish and Japanese (Language page);
- Windows 10 or 11 (64-bit) with any graphics card or laptop graphics from the last ten years (OpenGL 3.0),
  or Linux through Wine or Proton, including Batocera ([Nice Crash on Batocera](docs/BATOCERA.md)) and the Steam Deck
  ([Nice Crash on the Steam Deck](docs/STEAM_DECK.md), not tested on a real Deck yet);
- about **1 GB of free disk space**: the download is under 50 MB, and unpacking your disc takes about 0.7 GB.
  Your disc image is on top of that, wherever you keep it. *Enhance my game* needs more for its new pictures (4× more than 2×);
- a game controller (Xbox-style, PlayStation 4, Switch 2 Pro over USB, most other pads, or a steering wheel) or the keyboard.

**First run** (about a minute, once)
1. Download the latest zip from **[Releases](https://github.com/ablindingnight/nice-crash/releases)** and unzip it
   into a folder of its own with a short path, e.g. `C:\Games\NiceCrash`. Not inside `C:\Program Files`: Nice Crash
   updates itself in its own folder, and Windows doesn't let it write there.
2. Double-click **NiceCrash.exe** at the top of the folder. If Windows SmartScreen warns about an unrecognised app, click
   *More info* > *Run anyway*.
3. Drag your disc image (or extracted folder) onto the launcher, or pick it.
4. The launcher checks it's a retail disc, unpacks it and indexes its files. The game comes ready-made: nothing
   is compiled on your PC.

![First run: getting Nice Crash ready](docs/images/launcher-first-run.png)

5. When it says **Ready to race**, press **PLAY**.

### Controls

The keyboard plays like a Wii Remote held sideways. These are the defaults; every one can be changed (see below).

| | Keyboard | Controller (Xbox names) |
| --- | --- | --- |
| Accelerate, OK | `2` (or Numpad `2`, or `/`) | A |
| Brake, back | `1` (or Numpad `1`, or `.`) | B or left trigger |
| Steer | Left / Right arrows, or `A` / `D` | left stick |
| Turbo | Up arrow or `W` | X, RB or right trigger |
| Lean in the air | `Shift` + Up / Down | left stick forward / back (or the right stick) |
| Air spin | hold `E` in the air + Left / Right | hold Y in the air + push the stick to a side |
| Reset (when stuck) | `Space` | click the right stick (RS; R3 on a PlayStation pad) |
| Pause | `=` (or Numpad `+`) | Start (a short press) |
| **Nice Crash menu** | `Esc` (or `Tab`) | **hold Start** for half a second |
| **Wii HOME menu** | `Enter` or `Home` | Back |
| Screenshot | `F12` | |

**Reset** is the Wii Remote's A: it puts your truck back on the course when it's stuck. In menus the right stick's click
does what `Space` does (Records, on the track picker). If you had already given the right stick's click a job, it keeps
that job; Settings > Controls > Buttons > **Reset (Wii Remote A)** sets another button.

### The two menus

Nice Crash has two menus you can open during a race. They are not the same:

- The **Nice Crash menu** is this port's own: display, graphics, sound, controls, and *Measure performance*
  and *Quit to launcher* under **System**. Open it with `Esc` (or `Tab`) or by **holding Start**.
- The **Wii HOME menu** is the original game's own menu, as on the Wii. Open it with `Enter` or the pad's **Back**.
  Its *Wii Menu* and *Reset* buttons close the game.

If you'd rather have **Back** open the Nice Crash menu, turn on **Back = Nice Crash menu** on the launcher's Controls page
(or in the Nice Crash menu > Controls).

### Changing buttons

In the launcher, press **Change buttons** on the home screen (or open Settings > **Controls**). Under **Buttons**, pick a box
and press the new key or button. The little **x** in a box sets it to *None*, so that button does nothing.
**Right trigger = gas**, at the bottom of that page, puts accelerating on the right trigger and the turbo on X and RB in one click.
**See what each button does**, at the top of that page, shows a picture of a controller with what each of your buttons does.
Changes work at once, even while the game is running.

The game's button prompts ("Press 2 to Start", OK, Back) show your own key or controller button, for whichever you used last
(PlayStation symbols on a PS4 pad). Settings > Display > **Button prompts** brings back the Wii Remote's buttons.

**Tilt steering**: with a PlayStation 4 pad (USB or Bluetooth) or a Switch 2 Pro Controller (USB), set Controls > **Steer with**
to **Tilt the pad** and steer by tilting it like a steering wheel, as with the Wii Remote. Tilting its front up or down leans
the truck in the air. Press both sticks in at once (L3 + R3) to make the way you hold it count as level. Other pads have no
tilt sensor and steer with the stick. A PS4 pad also rumbles with the game.

### Two players (Versus)

The game's main menu offers **Versus** once a second player is there:
- **Two controllers**: plug in a second one and press a button on it. The first controller works the menus.
- **One controller and the keyboard**: in the launcher's Controls page, set **Keyboard in Versus** to **Player 1** or
  **Player 2**. In Versus the keyboard is that player and the controller is the other. Outside Versus both still drive
  the same truck.

### Screenshots

Press `F12` during the game. The picture is saved as a PNG in your **Pictures\Nice Crash** folder, and a
"Screenshot saved" note shows in the corner for a moment. To use `F11` or `Print Screen` instead, or to turn it off,
change **Screenshot key** in the launcher's Language page (under *Game*) or in the Nice Crash menu > Game.

### Your own music

The Wii game could play MP3s from an SD card. In Nice Crash the SD card is a folder:
1. Make a folder named `Nice Crash` in your Music folder: `C:\Users\<you>\Music\Nice Crash`.
2. Put `.mp3` files in it, in subfolders too if you like (up to 100 songs, 8 folders deep). A folder named
   `EXCITE TRUCK` inside it is used first, as on the Wii. MP3s at 16 to 48 kHz play; other kinds of files (FLAC, WAV,
   pictures) are skipped.
3. Start the game and pick songs under Options > Sound Options > SD Card, or from the music choice before a race.

The launcher's **Audio** page shows how many songs are ready (for example "3 of 5 songs ready"), names the files that
won't play, and has **Open music folder**, which makes the folder for you if it isn't there yet.

To use another folder, set `music_folder` under `[audio]` in `settings.ini` and start the game again. The launcher's
**About** page has **Open settings folder**, which opens the folder that holds `settings.ini`.
If a song is listed but stays silent, see [Common problems](docs/COMMON_PROBLEMS.md#sound).

### The launcher's buttons, and its light or dark look

At the top right of the launcher are, from the left: **Settings** (the cog), the theme button (a sun or a moon),
minimize and close. Point at one to see its name. The cog isn't drawn on the Settings pages themselves.

The launcher has a dark look (the usual one) and a light one. The theme button shows the look in use, a sun in Dark
and a moon in Light, and switches to the other. So does the last of Home's links along the bottom, which says the
look it switches to (**Light** or **Dark**). Settings > **Display** > **Launcher theme**, also on the **Builds** page,
offers **Dark**, **Light** and **Auto**: Auto follows Windows' light or dark setting. The theme button and the Home
link always choose Light or Dark; to go back to Auto, use that row. A change applies straight away and stays for the
next start. Only the launcher changes: the game looks the same.

Settings > **Builds** > **Launcher text**: **Large** makes the launcher's small text easier to read. **Auto** follows
Windows' text size (Windows Settings > Accessibility > Text size), and is large when the window is small.

### Graphics

Settings > **Graphics** > **Preset** sets the main picture settings together. **Auto**, the default, picks one for your
PC: **Balanced** (the 3D drawn at 720p) on Intel's built-in graphics, and **Medium** (the 3D drawn at your window's size)
on other graphics. The row says what it picked, for example "Picked for this PC: Balanced". To choose for yourself, pick
**Low**, **Balanced**, **Medium** or **High** there or in the Nice Crash menu > Graphics, or change any of the rows
below it (the preset then shows as **Custom**). What you choose stays until you pick **Auto** again.

Settings > **Display** > **V-sync lock** (also in the Nice Crash menu > Display) times each picture to your screen's
refresh while V-sync is on. It helps some PCs and makes others less smooth, so **Auto**, the default, leaves it off
for now. Choose **On** to try it, and keep it if the picture is smoother. It takes effect the next time the game
starts.

| Graphics | Controls |
| --- | --- |
| ![Graphics settings](docs/images/launcher-graphics.png) | ![Controls settings](docs/images/launcher-controls.png) |

### 32-bit or 64-bit game

The download holds a 32-bit and a 64-bit game. Settings > **Builds** > **Game version** picks which one PLAY starts.
**32-bit** is the default and the tested one; **64-bit** is new. Both are the same game and use the same save.
Before the 64-bit game starts for the first time, the launcher backs up your save (you'll find it under
**Save backups** in Settings > **Files**). If the 64-bit game doesn't start, the home screen says so and offers
**Use 32-bit**. You can switch back any time.

### If something goes wrong

See **[Common problems](docs/COMMON_PROBLEMS.md)**. The launcher's **Logs** page lists every run and has two buttons
for a bug report: **Copy report** copies it so you can paste it, and **Save report** makes a folder with the log and your
settings to attach. Both leave out your Windows user name. In the game, Nice Crash menu > System >
**Measure performance** saves a report of how fast it runs on your PC.

Nothing is ever sent anywhere. The launcher only asks GitHub whether a newer version is out (Settings > Builds turns that off).

## What's in the download
The launcher, the game (`NiceCrashGame.exe`, compiled from the decompilation and the port source here), a disc-image
reader ([dtk](https://github.com/encounter/decomp-toolkit)) and an optional AI upscaler for *Enhance my game*. **No
Nintendo data**: the game's own data tables are read from your disc's `main.dol` when the game starts, never compiled
in, and every release is scanned for anything from the disc or `main.dol` (`tools/package/scan_package.py`) before
it's uploaded. `build/build_info.txt` names the exact port and decomp commits the game was made from.

## Licence
CC0 1.0 (public domain), the same as the decompilation. The launcher's art (star, tilt ring, truck) is our own.
Fonts: Barlow, Barlow Condensed and JetBrains Mono under the SIL Open Font License 1.1 (`assets/fonts`).

---

## For developers

### Build
`sh build.sh` (needs zig 0.17+; links only Windows system libraries).

### Use
`build/NiceCrash.exe` is the launcher: it finds your disc dump (or lets you pick it), checks it, indexes it with
the importer, builds the game when needed, holds the settings, and PLAY starts `build/NiceCrashGame.exe`. The
`NiceCrash.exe` at the top of a release starts it with the same options and passes on only its exit code, not what it
prints: to read the lines of `--prepare`, `--update` and the other modes below, run them as `build/NiceCrash.exe`.

- Settings: `%LOCALAPPDATA%\NiceCrash\settings.ini` (only values you changed; `lib/settings.cpp`).
  `NICECRASH_<SECTION>_<KEY>` environment variables override it (also `NICECRASH_ASPECT`, `NICECRASH_ERROR_LOG`).
- Logs: `%LOCALAPPDATA%\NiceCrash\logs\` (`nicecrash_log.txt` + 4 older runs when "Save error logs" is on, and
  `runs.tsv`, the last 10 runs).
- Game launchers (Quiver Launcher, RecompLauncher): `recomplauncher.json` at the top of the release says what to
  start (`build/NiceCrash.exe --play`) and the setup step, `build/NiceCrash.exe --prepare --game <disc image>`
  (no window, `progress <0..1> <step>` lines, exit 0 when ready to play). With `RECOMPLAUNCHER_DATA` set, settings,
  saves, logs and the unpacked disc go in that folder; with `RECOMPLAUNCHER=1` the launcher leaves updates to the
  game launcher.
- Updates: the launcher asks GitHub for the newest release and, when the player presses Update, installs it
  (`host/src/launcher/update.h`). It needs the release's zip to be named `NiceCrash-<tag>-windows-x64.zip`, with everything in
  one `NiceCrash` folder, as `tools/package/make_package.py` makes it. `NiceCrash --update` does the same without the window.
- Debugging: `NiceCrash --ui-shot <home|disc|firstrun|settings:<page>> out.bmp [w h]` renders a screen;
  `NiceCrash --launch-game [s]` starts the game as PLAY does; `NICECRASH_GAME_EXE` and `NICECRASH_SETTINGS_FILE`
  point at another game exe or settings file.

By hand: `build/import.exe "<your extracted disc folder>"` verifies the dump (main.dol SHA-1) and indexes its
resource sets into `%LOCALAPPDATA%\NiceCrash\dump.ini`. `build/NiceCrash.exe --viewer` is the phase-0 viewer (the
boot logo from your disc); options `--tex set.res/name.tex`, `--screenshot out.bmp`, `--scan`, `--disc`, `--dol`.

### Layout
- `lib/` shared code ported from the decomp: resource loader (res.cpp), textures (texture.cpp, drtex.cpp),
  CRC (crc.cpp), dump verification, config. Renaming the project: `lib/project.h`.
- `tools/import/` dump importer. `host/src/launcher/` the launcher (GDI+); `host/src/viewer.cpp` phase-0 viewer.
- `docs/` BOOT_PATH.md, ROUTE.md, PROGRESS.md.

## Fun facts about the developers

Rebuilding the game's code line by line means reading it the way its makers wrote it. A few favourites:

- **They thought in miles per hour.** Speeds, weights and lengths are written with small helpers for miles per hour,
  pounds, feet and inches.
- **Every turn is turn 1.** The game carries a list of race-radio spotter calls that nobody ever hears. The calls for
  turns 1 to 4 all have the same subtitle: "in turn 1".
- **"So 1997".** One error message tells a colleague off for drawing text an old way, which it calls "so 1997".
  Another, deep in the file loader, is just a short, rude word of frustration.
- **The champion called SNEAKER.** A hidden main-menu choice, with no button in the game, marks every tutorial done
  and adds one name to every career race's high-score table, on all three difficulties: SNEAKER, with 500 stars and a
  race time of 1.1 seconds.
- **Trucks that do donuts.** In the cutscenes, a truck can be told to park, follow a line, follow another truck, or do
  a donut: full throttle, with the script steering.
- **Magic concrete.** Next to the normal ground types there is "magic_concrete". Two objects made of it pass straight
  through each other, which by our reading keeps moving obstacles from jamming.

The full list, checked against the code, is in the
[decompilation project's README](https://github.com/ablindingnight/excite-truck#fun-facts-about-the-developers).
