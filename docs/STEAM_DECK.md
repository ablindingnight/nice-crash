# Nice Crash on the Steam Deck

Nice Crash is a Windows program. The Steam Deck runs it through Proton, Steam's Windows compatibility layer, the same
way Batocera runs it through Wine ([Nice Crash on Batocera](BATOCERA.md)).

**Status: not tested on a real Steam Deck yet.** What has been checked: the launcher and the game at the Deck's screen
size (1280x800), and Nice Crash under Wine/Proton on two Linux PCs with Batocera. The steps below follow what works there and what
Deck owners report for similar games. If you try it, please
[open an issue](https://github.com/ablindingnight/nice-crash/issues) and tell us how it went, good or bad, with your
SteamOS and Proton versions.

## What you need

- Your own Excite Truck disc: an image (.iso, .rvz, .wbfs and others), or the folder Dolphin extracts it to (with `sys` and
  `files` inside). The [main page](../README.md) says how to make one.
- About 1 GB free. The Deck's internal storage or a microSD card formatted by the Deck both work. Avoid cards formatted
  as exFAT for Windows games.

## Install (in Desktop Mode)

The first steps are easier with a mouse and keyboard, so do them in Desktop Mode (Steam button > Power > Switch to
Desktop).

1. Download the release zip and unzip it, for example into `~/Games/NiceCrash`. Keep its folders as they are.
2. In that folder, create an empty file named `portable.txt`, next to `NiceCrash.exe`. Nice Crash then keeps its
   settings, saves and unpacked disc in its own `userdata` folder, instead of in Proton's hidden files, which are easy
   to lose and hard to find.
3. Put your disc image or extracted disc folder somewhere easy to find, for example `~/Games/Wii`.
4. In Steam: **Games > Add a Non-Steam Game to My Library > Browse**, and choose `NiceCrash.exe` from the top of the
   unzipped folder (not the one in `build`).
5. In Steam, open the new entry's **Properties**:
   - **Compatibility:** tick *Force the use of a specific Steam Play compatibility tool* and choose **Proton
     Experimental**. Newer Steam versions may do this by themselves.
   - **Launch options:** `--play`. Nice Crash then goes straight into the game once it is set up, and uses the same
     focus and controller fixes as on Batocera.
   - Optionally rename the entry to *Nice Crash*.
6. Start it. The first time, the launcher opens and asks for your game. Press **Browse** and pick your disc from the
   launcher's own list (your home folder is under drive `Z:`, for example `Z:\home\deck\Games\Wii`). Checking an image
   takes a minute or so.
7. Press **PLAY**. If the game runs, switch back to Game Mode (the *Return to Gaming Mode* icon on the desktop) and
   start it from your library from now on.

## Playing in Game Mode

- **Controls:** Steam presents the Deck's controls to the game as an Xbox pad, which Nice Crash reads directly: the
  stick steers, **A** accelerates, **B** or the left trigger brakes, and **X**, the right bumper or the right trigger
  is the turbo (**Right trigger = gas** on the launcher's Controls page puts accelerating on the right trigger).
  Steam's default layout for non-Steam games ("Gamepad") works.
- **In-game menu:** hold **Menu** (the right menu button, ☰) for the Nice Crash menu.
- **Quitting:** **Quit game** in the game's menu, or hold **View** (the left menu button, ⧉) and then hold **Menu** as well
  for a second and a half. Steam's own *Exit game* works too.
- **Screen:** the game fills the Deck's 16:10 screen with a 16:9 picture and thin black bars at the top and bottom,
  like the original on a widescreen TV. Leave Nice Crash's display mode on *Borderless* (the default).
- **Battery:** in the Quick Access menu (the **...** button) > Performance, set the frame rate limit to **60**. The game runs
  at 60 frames a second, like the Wii, so nothing is lost.

## Tilt steering with the Deck's gyro (optional)

The original was steered by tilting the Wii Remote. Steam does not pass the Deck's gyro to Windows games, but it can
turn tilting the Deck into stick movement, which feels much the same:

1. In Game Mode, open the game's controller settings (Steam button > Controller settings, while the game runs).
2. Go to **Gyro Behavior** and choose the mode that turns the gyro into joystick movement (Valve calls it *Gyro to
   Joystick (Deflection)*, the mode it recommends for steering).
3. Set it to act on the **left stick**, horizontal only, and use the **Roll** axis (turning the Deck like a steering
   wheel).
4. Set the gyro to be on **always** (or only while you hold a back grip button, if you prefer).
5. Adjust the gyro's sensitivity until steering feels right. Nice Crash's own *Dead zone*
   and *Steering curve* settings (launcher: Settings > Controls) also apply.

Leave Nice Crash's *Steer with* setting on **Stick**: to the game, the gyro now looks like the stick.

## If something is wrong

- **Black screen, or nothing happens on start:** make sure the Steam entry points to `NiceCrash.exe` at the top of the
  folder, then try another Proton version in Properties > Compatibility (Proton 9.0 is a good second choice).
- **Nice Crash closes as soon as it starts, before the launcher opens:** it couldn't set up its `userdata` folder or
  copy your settings and saves into it, because the card or drive is full or can't be written to, or another program
  had a file open. Started with `--play`, it can't ask you about it, so it closes, and nothing is lost.
  `userdata/nicecrash_start_log.txt` says which step failed, in one line with the time. Free some space, then start it
  again. If there is no such file, the drive is most likely full or can't be written to. (Started from the desktop
  without `--play`, it asks **Retry** or **Cancel** instead.)
- **The game runs slowly or stutters:** try **Proton 9.0** instead of Proton Experimental. Newer Proton versions can be
  slow with how this 32-bit game hands its pictures to the graphics card. Please tell us which version worked.
- **The pad does nothing in the launcher or the game:** check the launch options say `--play`. If it still doesn't
  work, add `ignore_focus=1` under `[game]` in `userdata/NiceCrash/settings.ini`.
- **No sound after the Deck slept:** quit and start the game again, and please tell us. Nice Crash reopens a lost sound
  output by itself, but this hasn't been tried on a Deck.
- **Sending a log:** in the launcher, Logs > **Save report**. The folder is under `userdata/NiceCrash/reports/`. To get
  to the launcher once the game is set up, use **Quit to launcher** in the in-game menu.
- **Tilt the pad, rumble and the light bar** for PlayStation and Switch pads use direct USB access on Windows and may
  not work through Proton. The pad still works as a normal pad.

## Updating

Close the game, then copy the new release's files over the old ones in Desktop Mode. Keep `userdata` and
`portable.txt`. (The launcher's own Update button is made for Windows.)
