# Common problems

Quick fixes for things players run into. If yours isn't here, open the launcher's **Logs** page, press **Copy report**
and paste it into a [bug report](https://github.com/ablindingnight/nice-crash/issues/new?template=bug_report.md)
(or press **Save report** and attach the folder it makes). The report leaves out your Windows user name, and nothing is
ever sent anywhere by Nice Crash itself.

Notes about problems that only older versions had are at the end, under [Older versions](#older-versions).

## Getting started

**Windows says "Windows protected your PC".**
Nice Crash isn't signed by a company, so SmartScreen doesn't know it yet. Click *More info* > *Run anyway*.

**My antivirus warns about Nice Crash, or removed a file.**
See [Why your antivirus might warn](ANTIVIRUS.md): what each program is, how to check your download, and how to put a
file back and report the false alarm.

**The launcher says my disc isn't the right one.**
It has to be a retail Excite Truck disc: USA (game ID **REXE01**), Europe (**REXP01**) or Japan (**REXJ01**). Check the ID
in Dolphin's game list.

**My disc image isn't in the list.**
The launcher looks for disc images and extracted folders named like the game ("Excite Truck", or its ID: REXE01,
REXP01, REXJ01) in Downloads, Desktop and Documents, and beside the disc you used last. If yours has another name or is
somewhere else, press **Disc image…** (or **Folder…** for an extracted disc) under the list, or drop it on the
launcher's window. A folder that holds your disc image works too.

**What the words beside each disc mean.**
- **READY**: a retail Excite Truck disc, checked. Choose it and press **CONTINUE**.
- **NOT CHECKED**: a disc image found by its name but not read yet. Choose it to check it; the first time, its files are
  unpacked, usually in under a minute.
- **CAN'T READ**: a file that couldn't be read as a Wii disc image. The reason is under its name; if it names the disc
  reader, see the two notes about it below.
- **INCOMPLETE**: a folder that is missing some of the disc's files, for example one that was only partly copied.
  Extract the disc again, or choose the disc image instead.
- **NOT SUPPORTED**: another game's disc, or a disc whose `main.dol` doesn't match the retail one. The line under it
  says which.

A disc that can't be used stays in the list with its reason, but is never chosen for you.

**"Still checking the last one, try again in a moment" or "Setup is still running".**
The launcher reads one disc at a time. Wait until it has finished the one it is reading, or the setup, then choose or
drop your disc again.

**"The disc reader (tools\dtk\dtk.exe) needs Microsoft's Visual C++ Redistributable".**
Nice Crash 0.6.7 and older only: its program that reads .iso, .rvz and other disc images needs Microsoft's Visual C++
runtime, which most PCs already have (from 0.6.8 the disc reader needs no runtime). Install the x64 version from
[Microsoft's download page](https://learn.microsoft.com/cpp/windows/latest-supported-vc-redist), then choose your disc
again. Or extract the disc with Dolphin (right-click the game > *Properties* > *Filesystem*, right-click the disc >
*Extract Entire Disc*) and choose that folder: an extracted disc doesn't need the disc reader.

**"Windows wouldn't start the disc reader" or "The disc reader is missing".**
An antivirus program may have blocked or quarantined `tools\dtk\dtk.exe` (inside the `build` folder). Allow it or
restore it, or unzip the whole download again. Choosing an extracted disc folder works without it.

**The launcher's log says why a disc was turned down.** Settings > **Logs** > *Copy report* includes a line
`[launcher] disc: <file> refused: <reason>` for each one: paste it into a bug report.

**"This NKit image can't be read".**
Convert it in Dolphin: right-click the game > *Convert File* > ISO or RVZ, then pick the new file.

**"Not enough free space".**
Unpacking your disc needs about 0.7 GB on the drive that holds the game data folder. Free some space, or move the game
data folder to another drive (Settings > **Files** > *Game data folder*).

**Linux, Steam Deck or Batocera through Quiver Launcher or RecompLauncher.**
The release carries `recomplauncher.json`, the setup file these launchers read: they ask for your disc image, set it up
and start Nice Crash by themselves, and keep your saves in their own folder.

## Updating

**How do I update?** The launcher does it: when a newer version is out, press **Update** on its first page
(or in Settings > *Builds*, where **Check now** looks again). It downloads the new version from this project's GitHub page,
checks that it arrived undamaged, backs up your save, and opens again as the new version. Settings, saves and your unpacked
disc stay as they are. Nothing is downloaded before you press it. Close the game first.

**"The new version didn't start", "Another program is using…", "The download broke off".** The version you had is back in
place, so you can go on playing. Try again later; if an antivirus program blocks it every time, update by hand.

**"Couldn't write in Nice Crash's folder".** Windows doesn't let the launcher change files there, most often because the
folder is inside `C:\Program Files`. Move the whole Nice Crash folder somewhere of your own, like `C:\Games\NiceCrash`
(your saves and settings are kept elsewhere and stay), or update by hand.

**By hand** (or when the launcher says *Get it*): close the game and the launcher, download the zip from the
[releases page](https://github.com/ablindingnight/nice-crash/releases/latest), and unzip it over the old folder. Keep
`userdata` and `portable.txt` if you have them (see [Portable mode](#saves)).

**There is no Update button.** On Linux and Batocera copy the new files over the old ones
([how](BATOCERA.md#settings-saves-and-updates)). If Quiver Launcher or RecompLauncher started Nice Crash, update it there.

## Picture and speed

**Black screen, the game closes at once, or "Nice Crash needs OpenGL 3.0 graphics".**
Update your graphics driver from NVIDIA, AMD or Intel's own site (not Windows Update). Nice Crash needs OpenGL 3.0,
which every graphics card and laptop chip from the last ten years has. The game says so when the driver is
missing (a fresh Windows install, "Microsoft Basic Display Adapter", some virtual machines).

**Laptop: the game is slow.**
Laptops with two graphics chips should pick the faster one by themselves. If yours doesn't, set Nice Crash's exes
(`NiceCrash.exe`, `NiceCrashGame.exe`, and `NiceCrashGame64.exe` if you use 64-bit) to *High performance* in Windows
Settings > System > Display > Graphics. If it still runs well under 60 fps, try turning **V-sync** off in
Settings > Display.

**Races don't hold 60 fps.**
Try the **Balanced** (720p) or **Low** graphics preset and turn MSAA off (the **Auto** preset already picks Balanced on
Intel's built-in graphics). Check that Settings > Graphics > **Drawing thread** is on: it smooths busy courses, most of
all on built-in graphics (it only works on PCs with 4 or more processor threads). To help fix it, open the Nice Crash
menu during a race (`Esc`, or hold Start), choose System > **Measure performance**, and attach the report it saves in
the logs folder.

Intel graphics on Windows: if a course runs well under 60 fps, try turning **V-sync** off in Settings > Display.

**Which graphics settings did Auto pick, and how do I choose others?**
Settings > **Graphics** > **Preset** says what **Auto**, the default, picked for this PC: **Balanced** on Intel's built-in
graphics, **Medium** on other graphics. Pick another preset there or in the Nice Crash menu > Graphics, or change any
of the rows under it (the preset then shows as **Custom**). What you choose stays until you pick Auto again. If you had
kept the defaults in v0.6.0, where they showed as Medium, they now show as Auto and draw the same as before.

**Trucks look sharper since 0.6.3. Can I have the Wii's look back?**
From 0.6.3 the game keeps more room for the full-size textures of the trucks and other models (12 MB, where the Wii
kept 1.5 MB), so decals and lettering no longer turn softer now and then. To go back to the Wii's 1.5 MB, write
`texture_cache = game` under `[graphics]` in settings.ini (the launcher's **About** page > **Open settings folder**)
with the game closed. `texture_cache = auto` is the default.

**The first race after updating from 0.6.1 or older stutters (Intel graphics).**
On Intel's built-in graphics, 0.6.2 writes the game's graphics programs a little differently (it fixes some trucks
drawn black, see [Older versions](#older-versions)), so the game makes them again during your first race after the
update. That race can stutter more than usual; later races are smooth again.

**The Wii HOME menu pauses the first time it opens.**
The first time you open it on a PC, the game makes the graphics programs it needs, which can take a moment. After that,
HOME no longer stops to make them: the game prepares them while a course loads, so HOME opens and closes more smoothly.
After a graphics driver update, one course load takes two or three seconds longer while they are made again.

**The game runs slowly on a TV or a 50 Hz screen.**
The game turns V-sync off by itself on a display slower than 60 Hz, which would otherwise hold it back. If it still runs
slowly, turn V-sync off in Settings > Display.

**120 Hz and 144 Hz screens.** The game shows 60 pictures a second, like the Wii. A 120 Hz screen shows each one
twice, which is smooth. At 144 Hz they can look slightly uneven; G-Sync or FreeSync, if your screen has it, fixes that
(choose **Fullscreen** as the window mode for it, unless your driver also allows it for windows).

**The picture stutters after turning the V-sync lock on.**
The V-sync lock times each picture to your screen's refresh. It helps on some PCs and makes the picture less even
on others. If the picture stutters with it on, set **V-sync lock** back to **Auto** in the Nice Crash menu (`Esc`,
or hold Start) or the launcher's Settings > Display, and start the game again. You can also write
`vsync_lock = auto` under `[display]` in settings.ini.

**The picture is less even since 0.6.3, with V-sync on.**
From 0.6.3, with V-sync on, the game no longer waits for each picture to reach the screen before it starts on the
next. It helps on some laptops. If the picture is less even since then, write `queued_swap = off` under `[display]`
in settings.ini (the launcher's **About** page > **Open settings folder**) with the game closed.
`queued_swap = auto` is the default.

**The screen blinks when I switch to another window.**
The graphics driver had taken over the whole screen. The **Borderless** window mode (the usual one) avoids that;
**Fullscreen** still lets the driver do it, for a little less delay.

**The frame counter shows about 30 over Remote Desktop.**
That's Remote Desktop's own limit. Turn V-sync off to see the real number, or play on the PC's own screen.

**The picture has black bars.**
The game is drawn at its real 16:9 (or 4:3) shape, so a 21:9 or 16:10 screen shows bars at the sides or top. Nothing
is cut off or stretched.

**"Couldn't set up the Wii memory map".**
Another program put itself into the game's memory first (some antivirus, overlays or screen recorders do). The log
names it: close that program, or exclude `NiceCrashGame.exe` from it, and try again.

**Two screens: the game opens on the wrong one.**
Pick the screen in Settings > **Display** > **Monitor**. The first entry is always your main screen. (From 0.6.0 the list
starts with the main screen, so if you had picked one before, check it again.)

**Something looks wrong, flickers or crashes since updating to 0.6.0.**
Turn off Settings > Graphics > **Drawing thread** (new in 0.6.0, and on by default on PCs with 4 or more processor
threads), then start the game again. If the game stopped unexpectedly, the launcher's home screen also offers
**Use safe settings**, which turns the drawing thread off along with the heaviest graphics options. Either way, please
tell us in a bug report with the report from the **Logs** page.

**The picture looks wrong after a graphics driver update** (parts missing, black or oddly coloured, or something
else the game didn't do before).
Nice Crash keeps your graphics card's finished shaders in a `shadercache` folder, so screens and courses open faster
the next time. A new driver or another graphics card gets a fresh set by itself. If the picture still looks wrong,
close the game and delete the `shadercache` folder in `%LOCALAPPDATA%\NiceCrash` (in a portable install:
`userdata\NiceCrash\shadercache`, next to `NiceCrash.exe`). It is made again the next time you play, so the truck
picker and the first course may take a moment longer to open, once. Your saves and settings are not in it. If the
picture is still wrong afterwards, it isn't the cache: please send a bug report with the report from the **Logs** page.

**The game window opened off-screen.**
In the launcher, open Settings > **Display** and press *Reset this page*.

**"The 64-bit game didn't start" or "couldn't start on this PC".** Press **Use 32-bit** on the home screen, or set Settings > **Builds** > **Game version** back to **32-bit**.
Your save is the same for both. If you'd like it fixed, open an issue with the report from the **Logs** page.

**Where are my screenshots?**
Press `F12` in the game (the **Screenshot key** on the launcher's Language page can change it). Each one is saved as a PNG
in your **Pictures\Nice Crash** folder, and "Screenshot saved" shows in the corner for a moment.

## Controllers

**Which menu is which?**
`Esc` (or `Tab`), or **holding Start**, opens the **Nice Crash menu**: this port's own settings, with *Measure performance*
and *Quit to launcher* under System. `Enter`, or the pad's **Back**, opens the **Wii HOME menu**, the original game's own
menu. To have Back open the Nice Crash menu instead, turn on **Back = Nice Crash menu** on the Controls page.

**My truck is stuck.**
Press Reset (the Wii Remote's A): `Space` on the keyboard, or click the right stick (RS; R3 on a PlayStation pad).
"Press A to Reset" shows your own button. A pad or wheel with no stick clicks, or one whose right stick click already
had a job, has no Reset button until you give it one: Controls > Buttons > **Reset (Wii Remote A)**.

**My controller does nothing.**
- Xbox pads, and most pads that work in other Windows games, are picked up by themselves. Plug the pad in before
  starting the game, or wait a second after plugging it in.
- If Steam is open, its controller settings can hide or change a pad. Try with Steam closed.
- Every button can be changed in the launcher: **Change buttons** on the home screen opens the Controls page. Under
  **Buttons**, pick a box and press the new key or button. The little **x** in a box sets it to *None*, so that button does
  nothing (right click or X on a pad does the same). New buttons work at once, even in a running game.
- **I don't want Back to open the Wii HOME menu.** Turn on **Back = Nice Crash menu** on the Controls page, or clear it:
  Controls > Buttons > **Wii HOME menu** > pad column: click the x. The keyboard column (Enter, Home) works the same way.
- **I want the right trigger to accelerate and the turbo on a button.** On the Controls page, **Right trigger = gas** does
  it in one click (gas: A or RT, turbo: X or RB). *Reset this page* brings the originals back.
- **Accelerate, OK** can't be cleared on both the keyboard and the pad at once (the menus would stop working). The Nice Crash
  menu always opens with `Esc`, or by holding Start.

**Versus is grey, or we have only one controller.** Versus needs two players. With two controllers, plug in the second
one and press a button on it. With one controller, set **Keyboard in Versus** on the Controls page to **Player 1** or
**Player 2**: the keyboard is that player, and the controller is the other.

**One pad moves two trucks, or a pad shows up twice.**
DS4Windows and Steam show a PlayStation pad as an Xbox pad while Windows still sees the real one. Turn on **Hide
doubled pads** on the Controls page: other pads are then ignored while an Xbox-type pad is connected.

**A pad dropped out for a moment.** It gets its own player back when it reconnects within 5 seconds; after
that, the pads behind it move up.

**PlayStation 4 pad.** Works over USB or Bluetooth, with rumble, an orange light bar, and tilt steering.

**Switch 2 Pro Controller.** Use the USB cable: Windows can't use it over Bluetooth. It doesn't rumble yet. Its buttons
work by position like an Xbox pad; turn on **Nintendo button layout** on the Controls page to have the button printed A act as A.

**Tilt steering.** Controls > **Steer with: Tilt the pad** (a PS4 pad, or a Switch 2 Pro over USB). Hold the
pad like a steering wheel. Press both sticks in at once (L3 + R3) to make the way you're holding it count as level, for example after
you sit back; the top-left corner says "Tilt level set". Forward and back lean reach full at about 35 degrees. If left and
right are swapped, turn on **Invert steering**.

**How do I do an air spin?** The Wii way: in the air, hold brake and turbo (or the D-pad) and swing the stick from one
side to the other. There is also one button for it: hold **Y** (the top button; `E` on the keyboard) in the air and
push the stick, or Left/Right, to the side you want to spin. Let the stick go back and push again for another spin. Change
the button in Controls > Buttons > **Air spin (+ left / right)**. If you had already given Y another job, it keeps that job.

**Steering wheels.** A wheel steers, its pedals accelerate and brake, and in the air the D-pad's up and down lean
the truck. If the brake accelerates, set Controls > Steering wheel > **Pedals** to *Swapped*; if an old wheel's two pedals
do nothing or fight, try *One axis*. **Full steering at** sets how far you turn it. No force feedback yet. Buttons differ
between makes: if some are in odd places, go to Controls > **Buttons**, pick a box in the pad column and press the button you
want (the extra ones are called *Wheel 11*, *Wheel 12* and so on). If one isn't picked up, open an issue with
the wheel's name and the report from the **Logs** page (the log names the wheel and numbers each button you press).

## Sound

**No sound.**
Check the launcher's **Audio** page (the output device and the volume) and that the game isn't muted in Windows'
volume mixer. With *Mute in background* on, the game is silent while another window is in front.

**The music keeps stopping and starting.**
Open an issue with the report from the **Logs** page. Every 30 seconds in which sound was lost, the log says how much and
why. Switching off *Mute in background* and *Pause in background* is worth a try meanwhile.

**Short gaps in the sound when the PC is busy.**
When the game stops for a moment (another program is busy, a disk is slow), the sound waits for it. On Windows it rides
through stalls of up to about a tenth of a second; a longer one can still leave a short gap. If gaps come often, see the
entry above.

**Linux, Batocera or Steam Deck: no sound on "System default", but one HDMI entry works.**
When Wine can't reach the system's sound server from the game, it lists only the raw outputs. The game
asks Linux which output is the default and plays there; if the launcher's output list (Settings > Audio) shows
*(system's default)* beside an entry, that's the one it found. Choosing your TV's HDMI entry there still works too.

**Sound stopped when I switched off my headset.**
The game picks the sound back up within a few seconds, on the headset when it is back or on Windows'
default output meanwhile.

**My own songs don't show up.**
- The launcher's **Audio** page shows which folder the game reads, how many songs are ready there ("3 of 5 songs
  ready" means two of them won't play), and names the files that won't play. **Open music folder** opens it, and makes it if it isn't there.
- The folder has to be `C:\Users\<you>\Music\Nice Crash`, even if Windows keeps your Music somewhere else (OneDrive, another
  drive). Make it there if it isn't, or point `music_folder` in `settings.ini` at the folder you use (the launcher's
  **About** page > **Open settings folder**), then start the game again.
- Only `.mp3` files are listed, up to 100 songs, 8 folders deep. If there is a folder named `EXCITE TRUCK` inside,
  only that one is used, as on the Wii.

**A song is listed but stays silent.**
The game's own MP3 player (the Wii's) plays MP3s at 16 to 48 kHz, mono or stereo, any bitrate. Very low-rate
files at 11 kHz or 8 kHz (MPEG 2.5, mostly old voice recordings) never play: the decoder has no support for them. Convert them, for
example with ffmpeg: `ffmpeg -i old.mp3 -ar 44100 -b:a 192k new.mp3`.

**My music shows with odd letters.**
Custom soundtrack names are shown in the game's own font, which has plain letters only. Accents are left off
("Motörhead" shows as "Motorhead") and other scripts show as "?". The music itself plays either way.

## Saves

**Where are my saves? Can I get an old one back?**
Saves live in `%LOCALAPPDATA%\NiceCrash\nand`, outside the download folder, so a new version keeps them. In portable
mode they are inside the game's folder, in `userdata\NiceCrash\nand` (see *Moving to a new version* below). The game
keeps your last 10 saves: *Save backups* in the launcher's Settings > **Files** can restore one. A save is written in
full before it replaces the old one, so a crash or power cut while saving can't damage it.

**"Another program is using your save file (often an antivirus, or a cloud sync like OneDrive), so the game can't read it yet."**
Something else had your save file open when the game went to read it: an antivirus scanning it, or OneDrive or
another cloud sync copying it. Close that program, or leave the save folder (`%LOCALAPPDATA%\NiceCrash\nand`, or
`userdata\NiceCrash\nand` in portable mode) out of its syncing, then press **Retry**. If a cloud sync program puts
back or replaces your save while the game is running, the game can't tell, so keep the save folder out of syncing
while you play. **Cancel** closes the game. Your save isn't changed either way. Answer the box with the keyboard or
the mouse: **Enter** is Retry and **Esc** is Cancel; a controller can't press its buttons. On Batocera, and on a Steam
Deck set up as in [its guide](STEAM_DECK.md), no box appears: the game closes and your save is kept. Start it again
once the other program has let go of the file. (A second copy of the game says something else: "Nice Crash is already
running.")

**"Your progress wasn't saved, to keep your previous save safe: the game couldn't make a backup of it first."**
Before the game writes over a save it couldn't read in full this time (it started a new one instead, say), it keeps a
copy of the old save with your save backups. When that copy can't be made, usually because the drive is full, it
leaves the old save as it is, so the progress since then isn't saved. Free some space on the drive that holds
`%LOCALAPPDATA%\NiceCrash` (or the game's folder in portable mode); the next save tries again.

**"Your save file was damaged, so your last good save was put back."**
As it starts, the game checks your save. When it is damaged, the newest good save from your save backups takes its
place, and the message gives that save's date. The damaged file is kept with your save backups. "…and there is no
good backup of it. The game will start a new one." means none of the backups is good either. "…and a backup couldn't
be put back" means the swap itself failed: close the game and use **Restore** under *Save backups* in the launcher's
Settings > **Files**. On Batocera the save is put back the same way, without a message.

**"Your settings file was damaged, so your settings are back to their defaults."**
settings.ini couldn't be read (a power cut while it was being written can do that), so Nice Crash set it aside and
started again from the defaults; the launcher says so once. The old file stays beside the new one as
`settings.ini.damaged` (or `.damaged2` and so on); nothing is deleted. Choose your settings again, or copy the lines
you want from the old file into settings.ini (the launcher's **About** page > **Open settings folder**) with the game
closed. Your saves are not in that file.

**Moving to a new version.**
Press **Update** in the launcher, or unzip the new version over the old folder (see [Updating](#updating)). Saves,
settings and your unpacked disc carry over. Without portable mode they are kept outside the game's folder, so you can
also unzip it into a new folder and delete the old one. In portable mode (a `portable.txt` next to `NiceCrash.exe`, or
on Batocera a folder whose name ends in `.pc`) they are inside the game's folder, in `userdata`: update in that
folder, keep `userdata` and `portable.txt`, and don't delete the folder, or your settings and saves go with it. If
Quiver Launcher or RecompLauncher installed Nice Crash, update it there, not by hand: it keeps your settings and saves
in a folder of its own.

**Portable mode: everything in the game's folder** (for a USB stick, or to keep several copies apart).
Make an empty file named `portable.txt` next to `NiceCrash.exe`. Nice Crash then keeps its settings and saves in a
`userdata` folder there, and unpacks your disc into it too, instead of using `%LOCALAPPDATA%\NiceCrash` and your
user folder. The first time, it copies your settings and saves over from this PC, and unpacks your disc again (about
0.7 GB). On Batocera, a game folder whose name ends in `.pc` is portable by itself.

**"Nice Crash couldn't copy your settings and saves into its own folder."**
In portable mode, the first start copies your settings and saves from this PC into the `userdata` folder, and a
`userdata` folder that an older version left half-filled gets its missing part. That copy couldn't be made this time:
another program had one of the files open, or the drive is full or can't be written to. Close that program or free
some space, then press **Retry**. **Cancel** closes Nice Crash. Nothing is lost either way: the copy is made whole or
not at all, and your settings and saves on this PC stay where they are. Answer the box with **Enter** (Retry) or
**Esc** (Cancel). On Batocera, and on a Steam Deck set up as in [its guide](STEAM_DECK.md), no box appears: Nice Crash
closes, and `userdata\nicecrash_start_log.txt` says which step failed. If there is no such file, the drive is most
likely full or can't be written to.

## Older versions

Problems that only older versions had. If one of these is yours, the fix is to update.

**v0.6.1 and earlier: some trucks are black or lose their shell on Intel Iris Xe graphics (Windows).**
The Firefly, Summit, Dominator, Razor, Mongoose, Blaster, Wolverine and the Monster Truck's later paints. Fixed in
v0.6.2.

**v0.6.1 and earlier: the sound buzzes when the PC is busy.**
To keep the sound in time, these versions stretched and squeezed it by repeating or dropping tiny pieces of it, which
could sound like a buzz. From v0.6.2 the sound rides through short stalls and stretches smoothly.

**v0.6.1 and earlier: a pad has no Reset button.**
Give it one under Controls > Buttons > **Reset (Wii Remote A)**, or update: from v0.6.2 the right stick's click is Reset.

**v0.6.0: an .iso or .rvz that plays in Dolphin gives "This file couldn't be read as a Wii disc image. Failed: ...
not found".**
The disc image is on a different drive than the Nice Crash folder (for example `D:\Excite Truck (USA).rvz` with Nice
Crash on `C:`), or on a network share. v0.6.0 and earlier could only read a disc image from the drive Nice Crash is on.
Move the image to that drive, or unzip Nice Crash on the drive that holds the image, then choose it again. An NKit
image or an extracted disc folder works from anywhere. Fixed in v0.6.1.

**v0.6.0: "This file couldn't be read as a Wii disc image." with nothing after it.**
The disc reader couldn't start: see the two notes about the disc reader under [Getting started](#getting-started).
From v0.6.1 the launcher says which it is.

**v0.3: setup stops at "Couldn't start import.exe" or "dtk.exe is missing", or the game says "couldn't read
main.dol".**
Your Windows user name or the folder you unzipped into has an accent or non-Latin letters (José, Zoë, 名前). Fixed in
v0.4. With v0.3, unzip into a plain folder like `C:\Games\NiceCrash`. That's enough when only the folder name was the
problem. If your Windows user name has such letters, v0.3 can't work around it (its settings folder is always under your
user name): please use v0.4 or later.

**Before v0.4.5: Quiver Launcher on Linux, Steam Deck or Batocera stops at "Start Nice Crash.cmd" with a missing DLL.**
Set the program Quiver starts to `build/NiceCrash.exe` (the launcher). The `.cmd` file is only a shortcut for Windows.
From v0.4.5 there is no `.cmd`: the top of the release holds `NiceCrash.exe`.

**v0.4.8 and older: no Update button.** These versions can't update themselves: update by hand (see [Updating](#updating)).

**Before v0.4: the game runs slowly on a TV or a 50 Hz screen.** Turn V-sync off in Settings > Display.

**Before v0.5.0: the screen blinks when switching windows.** Choose *Windowed* as the window mode.

**v0.4.4 and earlier: Enhance my game, "Menus and HUD" fails at *Upscale* with "enhance.exe failed (exit code 5)".**
A folder for the new textures is missing. Open your game data folder (Settings > **Files** > *Game data folder*
shows where it is), make a folder named `textures` there if there is none, a folder named `REXE01` inside it, then
press *Try again*. Fixed in v0.4.5.

**Before v0.4.5: Enhance my game fails and your Windows user name or game data folder has non-English letters (Пример, Łukasz, 名前).**
The AI upscaler can't write into such a folder. Move the game data folder to a plain one, like `C:\Games\NiceCrash data`
(Settings > **Files** > *Game data folder*), then try again. Fixed in v0.4.5.

**Before v0.4.5, Batocera: Enhance my game fails with "found no graphics driver it can use (Vulkan)" or exit code 4 or 5.**
Open `autorun.cmd` in the game's folder and add `VK_ICD_FILENAMES=/usr/share/vulkan/icd.d` to the end of the `ENV=`
line (one space before it), then start it from Batocera again. The package has this from v0.4.5.

**v0.4.9 and earlier: a short loud buzz as a race loads.**
The end of a menu sound was played from memory that already held the track. Fixed in v0.5.0.

**Before v0.4.7: a short crackle while a race loads.**
The game makes its sound on the same thread that loads the race, so a long load left a short gap. From v0.4.5 the gap
fades in and out instead of clicking, from v0.4.5.1 the sound keeps going while a race loads, and from v0.4.7 also on
Linux and Batocera.

**Before v0.5.0: the music keeps stopping and starting.** v0.5.0 fixes or forgives several causes (another program's
window flashing up for a moment, slow disks, a busy PC).

**Before v0.4: sound stays off after switching off a headset.** Restart the game.
