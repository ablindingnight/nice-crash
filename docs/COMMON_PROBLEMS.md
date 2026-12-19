# Common problems

Quick fixes for things players run into. If yours isn't here, open the launcher's **Logs** page, press **Copy report**
and paste it into a [bug report](https://github.com/ablindingnight/nice-crash/issues/new?template=bug_report.md). The
report leaves out your Windows user name, and nothing is ever sent anywhere by Nice Crash itself.

## Getting started

**Windows says "Windows protected your PC".**
Nice Crash isn't signed by a company, so SmartScreen doesn't know it yet. Click *More info* > *Run anyway*.

**The launcher says my disc isn't the right one.**
It has to be a retail Excite Truck disc: USA (game ID **REXE01**), Europe (**REXP01**) or Japan (**REXJ01**). Check the ID
in Dolphin's game list.

**"This NKit image can't be read".**
Convert it in Dolphin: right-click the game > *Convert File* > ISO or RVZ, then pick the new file.

**v0.3: setup stops at "Couldn't start import.exe" or "dtk.exe is missing", or the game says "couldn't read
main.dol".**
Your Windows user name or the folder you unzipped into has an accent or non-Latin letters (José, Zoë, 名前). Fixed in
v0.4. With v0.3, unzip into a plain folder like `C:\Games\NiceCrash`. That's enough when only the folder name was the
problem. If your Windows user name has such letters, v0.3 can't work around it (its settings folder is always under your
user name): please use v0.4.

**Linux, Steam Deck or Batocera through Quiver Launcher: "Start Nice Crash.cmd" stops with a missing DLL.**
Set the program Quiver starts to `build/NiceCrash.exe` (the launcher). The `.cmd` file is only a shortcut for Windows.
From v0.4.5 there is no `.cmd`: the top of the release holds `NiceCrash.exe`, a real program that starts the launcher,
and `NiceCrashGame.exe` started on its own before setup opens the launcher instead of stopping. The release also carries
`recomplauncher.json`, the setup file Quiver Launcher and RecompLauncher read: they
ask for your disc image, set it up and start the launcher by themselves, and keep your saves in the app's folder.

## Updating

**How do I update?** From v0.4.9 on, the launcher does it: when a newer version is out, press **Update** on its first page
(or in Settings > *Builds*, where **Check now** looks again). It downloads the new version from this project's GitHub page,
checks that it arrived undamaged, backs up your save, and opens again as the new version. Settings, saves and your unpacked
disc stay as they are. Nothing is downloaded before you press it. Close the game first.

**"The new version didn't start", "Another program is using…", "The download broke off".** The version you had is back in
place, so you can go on playing. Try again later; if an antivirus program blocks it every time, update by hand.

**By hand** (v0.4.8 and older, or when the launcher says *Get it*): close the game and the launcher, download the zip from the
[releases page](https://github.com/ablindingnight/nice-crash/releases/latest), and unzip it over the old folder. Keep
`userdata` and `portable.txt` if you have them.

**There is no Update button.** On Linux and Batocera copy the new files over the old ones
([how](BATOCERA.md#settings-saves-and-updates)). If Quiver Launcher or RecompLauncher started Nice Crash, update it there.

## Picture and speed

**Black screen, the game closes at once, or "Nice Crash needs OpenGL 3.0 graphics".**
Update your graphics driver from NVIDIA, AMD or Intel's own site (not Windows Update). Nice Crash needs OpenGL 3.0,
which every graphics card and laptop chip from the last ten years has. From v0.4 the game says so when the driver is
missing (a fresh Windows install, "Microsoft Basic Display Adapter", some virtual machines).

**Laptop: the game is slow.**
Laptops with two graphics chips should pick the faster one by themselves. If yours doesn't, set Nice Crash's two exes
(`NiceCrash.exe`, `NiceCrashGame.exe`) to *High performance* in Windows Settings > System > Display > Graphics.

**Races don't hold 60 fps.**
Try the **Balanced** (720p) or **Low** graphics preset and turn MSAA off. To help fix it, run **Measure performance** (Esc in
the game > System) during a race and attach the report it saves in the logs folder.

**The game runs slowly on a TV or a 50 Hz screen.**
From v0.4 the game turns V-sync off by itself on a display slower than 60 Hz, which would otherwise hold it back. On
older versions, turn V-sync off in Settings > Display.

**120 Hz and 144 Hz screens.** The game shows 60 pictures a second, like the Wii. A 120 Hz screen shows each one
twice, which is smooth. At 144 Hz they can look slightly uneven; G-Sync or FreeSync, if your screen has it, fixes that (from v0.5.0, choose
**Fullscreen** as the window mode for it, unless your driver also allows it for windows).

**The screen blinks when I switch to another window.**
The graphics driver had taken over the whole screen. From v0.5.0 the **Borderless** window mode (the usual one) avoids that;
**Fullscreen** still lets the driver do it, for a little less delay. Older versions: choose *Windowed*.

**The frame counter shows about 30 over Remote Desktop.**
That's Remote Desktop's own limit. Turn V-sync off to see the real number, or play on the PC's own screen.

**Enhance my game: "Menus and HUD" fails at *Upscale* with "enhance.exe failed (exit code 5)" (v0.4.4 and earlier).**
A folder for the new textures is missing. Open your game data folder (Settings > **Game files** > *Game data folder*
shows where it is), make a folder named `textures` there if there is none, a folder named `REXE01` inside it, then
press *Try again*. Fixed in v0.4.5.

**Enhance my game fails and your Windows user name or game data folder has non-English letters (Пример, Łukasz, 名前).**
The AI upscaler can't write into such a folder. Fixed in v0.4.5. With an older version, move the game data folder to a
plain one, like `C:\Games\NiceCrash data` (Settings > **Game files** > *Game data folder*), then try again.

**Batocera: Enhance my game fails with "found no graphics driver it can use (Vulkan)" or exit code 4 or 5.**
Open `autorun.cmd` in the game's folder and add `VK_ICD_FILENAMES=/usr/share/vulkan/icd.d` to the end of the `ENV=`
line (one space before it), then start it from Batocera again. The package has this from v0.4.5.

**The picture has black bars.**
The game is drawn at its real 16:9 (or 4:3) shape, so a 21:9 or 16:10 screen shows bars at the sides or top. Nothing
is cut off or stretched.

**"Couldn't set up the Wii memory map".**
Another program put itself into the game's memory first (some antivirus, overlays or screen recorders do). From v0.4
the log names it: close that program, or exclude `NiceCrashGame.exe` from it, and try again.

**The game window opened off-screen.**
In the launcher, open Settings > **Display** and press *Reset this page*.

## Controllers

**My controller does nothing.**
- Xbox pads, and most pads that work in other Windows games, are picked up by themselves. Plug the pad in before
  starting the game, or wait a second after plugging it in.
- If Steam is open, its controller settings can hide or change a pad. Try with Steam closed.
- Every button can be changed in the launcher: **Change buttons** on the home screen opens the Controls page. Pick a box and
  press the new key or button. The little **x** in a box sets it to *None*, so that button does nothing (right click or X on
  a pad does the same). New buttons work at once, even in a running game.
- **The Back button opens the Wii HOME menu.** Controls > the first switch, **Back opens the Nice Crash menu**: Back then opens the Nice Crash menu (like holding Start). Or just clear it: Controls > Buttons > HOME menu > pad column: click the x. The keyboard column
  (Enter, Home) works the same way.
- **I want the right trigger to accelerate and the turbo on a button.** On the Controls page, **Right trigger = gas** does
  it in one click (gas: A or RT, turbo: X or RB). Reset this page brings the originals back.
- Accelerate, OK can't be cleared on both the keyboard and the pad at once (the menus would stop working). The Nice Crash
  menu always opens with Esc, or by holding Start.

**Versus is grey, or we have only one controller.** Versus needs two players. From v0.5.2 one can use the keyboard: set
**Keyboard in Versus** in Controls to Player 1 or Player 2, and the controller is the other player.

**One pad moves two trucks, or a pad shows up twice.**
DS4Windows and Steam show a PlayStation pad as an Xbox pad while Windows still sees the real one. Turn on **Hide
doubled pads** in Controls (v0.4): other pads are then ignored while an Xbox-type pad is connected.

**A pad dropped out for a moment.** From v0.4 it gets its own player back when it reconnects within 5 seconds; after
that, the pads behind it move up.

**PlayStation 4 pad.** Works over USB or Bluetooth (v0.4: also rumble, an orange light bar, and tilt steering).

**Switch 2 Pro Controller (v0.4).** Use the USB cable: Windows can't use it over Bluetooth. Its buttons work by
position like an Xbox pad; turn on **Nintendo button layout** in Controls to have the button printed A act as A.

**Tilt steering (v0.4).** Controls > **Steer with: Tilt the pad** (a PS4 pad, or a Switch 2 Pro over USB). Hold the
pad like a steering wheel. Press both sticks in at once (L3 + R3) to make the way you're holding it count as level, for example after
you sit back; the top-left corner says "Tilt level set". Forward and back lean reach full at about 35 degrees. If left and
right are swapped, turn on **Invert steering**.

**How do I do an air spin?** The Wii way: in the air, hold brake and turbo (or the D-pad) and swing the stick from one
side to the other. From v0.4.8 there is one button for it: hold **Y** (the top button; `E` on the keyboard) in the air and
push the stick, or Left/Right, to the side you want to spin. Let the stick go back and push again for another spin. Change
the button in Controls > *Air spin*. If you had already given Y another job, it keeps that job.

**Steering wheels (v0.4.8).** A wheel steers, its pedals accelerate and brake, and in the air the D-pad's up and down lean
the truck. If the brake accelerates, set Controls > Steering wheel > **Pedals** to *Swapped*; if an old wheel's two pedals
do nothing or fight, try *One axis*. **Full steering at** sets how far you turn it. No force feedback yet. Buttons differ
between makes: if some are in odd places, go to Controls > *Buttons*, pick a box in the pad column and press the button you
want (from v0.4.9; the extra ones are called *Wheel 11*, *Wheel 12* and so on). If one isn't picked up, open an issue with
the wheel's name and the report from the **Logs** page (the log names the wheel and numbers each button you press).

## Sound

**No sound.**
Check the launcher's **Audio** page (the output device and the volume) and that the game isn't muted in Windows'
volume mixer. With *Mute in the background* on, the game is silent while another window is in front.

**The music keeps stopping and starting.**
Update to v0.5.0 first: it fixes or forgives several causes (another program's window flashing up for a moment, slow disks,
a busy PC). If it goes on, open an issue with the report from the **Logs** page. Every 30 seconds in which sound was lost, the
log says how much and why. Switching off *Mute in the background* and *Pause in the background* is worth a try meanwhile.

**A short loud buzz as a race loads (v0.4.9 and earlier).**
The end of a menu sound was played from memory that already held the track. Fixed in v0.5.0.

**Linux, Batocera or Steam Deck: no sound on "System default", but one HDMI entry works.**
When Wine can't reach the system's sound server from the game, it lists only the raw outputs. From v0.4.5 the game
asks Linux which output is the default and plays there; if your output list shows *(system's default)* beside an
entry, that's the one it found. Choosing your TV's HDMI entry in Settings > Audio still works too.

**A short crackle while a race loads.**
The game makes its sound on the same thread that loads the race, so a long load leaves a gap of about a tenth of a
second. From v0.4.5 the gap fades in and out instead of clicking, and from v0.4.5.1 the sound keeps going while a race
loads. On Linux and Batocera a short gap was left just before a race, until v0.4.7.

**Sound stopped when I switched off my headset.**
From v0.4 the game picks the sound back up within a few seconds, on the headset when it is back or on Windows'
default output meanwhile. Older versions need a restart.

**A song is listed but stays silent.**
The game's own MP3 player (the Wii's) plays MP3s at 16 to 48 kHz, mono or stereo, any bitrate. Very low-rate
files at 11 kHz or 8 kHz (MPEG 2.5, mostly old voice recordings) never play: the decoder has no support for them. Convert them, for
example with ffmpeg: `ffmpeg -i old.mp3 -ar 44100 -b:a 192k new.mp3`.

**My music shows with odd letters.**
Custom soundtrack names are shown in the game's own font, which has plain letters only. From v0.4 accents are left off
("Motörhead" shows as "Motorhead") and other scripts show as "?". The music itself plays either way.

## Saves

**Where are my saves? Can I get an old one back?**
Saves live in `%LOCALAPPDATA%\NiceCrash\nand`, outside the download folder, so a new version keeps them. The game
keeps your last 10 saves: the launcher's **Game files** page can restore one. From v0.4 a save is written in full
before it replaces the old one, so a crash or power cut while saving can't damage it.

**Moving to a new version.**
Unzip the new version into a new folder and start it. Saves, settings and your unpacked disc carry over; the old
folder can be deleted.
