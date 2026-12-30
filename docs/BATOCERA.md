# Nice Crash on Batocera

Nice Crash is a Windows program. Batocera runs it through its Windows (Wine/Proton) system.

**Status: tested on a real Batocera 44** (December 2026, a laptop with Intel UHD 620 + GTX 1050, on its own screen
and on an HDMI TV): the disc found by itself, play, sound on the TV, menus and exit with a Logitech F310. Other
hardware is untested. If something differs on your box, please
[open an issue](https://github.com/ablindingnight/nice-crash/issues).

## What you need

- Batocera on a 64-bit PC (x86_64). ARM boards can't run it.
- Your own Excite Truck disc: an image, or the folder Dolphin extracts it to (with `sys` and `files` inside). A btrfs or ext4 data partition is what Batocera recommends for Windows games.

## Install

1. Unzip the release, rename the `NiceCrash` folder to `NiceCrash.pc`, and copy it to `/userdata/roms/windows/`.
2. Update the game list. Nice Crash appears under **Windows**.
3. Start it. The first time, the launcher opens and asks for your game:
   - An extracted disc folder in `/userdata/roms/wii`, or a disc image there with "Excite Truck" in its file name, is
     offered by itself. Press **A**. Checking an image takes a minute or so.
   - Otherwise press **Browse** and pick it from the launcher's own list, with the pad: **A** opens, **B** goes up a
     folder, **Start** cancels. Your Batocera folders are under drive `Z:`.
4. Press **PLAY**.

From then on, starting it from Batocera goes straight into the game (`autorun.cmd` runs `NiceCrash.exe --play`), and
**Quit game** takes you back to Batocera. From anywhere, including the
launcher, you can also **hold Select (minus), then hold Start (plus) as well, for a second and a half**. Batocera's
own exit hotkey does not reach the game. (Select on its own is the Wii HOME button, so that menu may flash up first.) If the game stops with an error, the launcher opens and says so.

## Graphics and sound

- **Laptops with two graphics chips** (Intel plus NVIDIA or AMD): the package's `autorun.cmd` has `ENV=DRI_PRIME=0`,
  which keeps the game on the main chip. Without it, one test laptop (Intel UHD 620 + GTX 1050) rendered on the
  open-source NVIDIA driver: very choppy, with crackling sound. To use the other chip, remove that line.
- **Sound arriving late**: the package's `autorun.cmd` also sets `PULSE_LATENCY_MSEC=60`. Versions up to 0.4.3 wrote it
  on a second `ENV=` line, which Batocera ignores (it reads only the first `ENV=` line), so it never took effect there;
  whether it changes the delay is not measured yet. Batocera's Wine plays through ALSA into PipeWire, where this
  PulseAudio variable may not apply.
- **Enhance my game** needs Vulkan. On a laptop with an NVIDIA chip running the open-source driver, Batocera still
  points Vulkan at NVIDIA's own driver files, which are not there; the package's `autorun.cmd` undoes that with
  `VK_ICD_FILENAMES=/usr/share/vulkan/icd.d`.
- **Your own variables**: put them on the same single `ENV=` line, separated by spaces, e.g.
  `ENV=DRI_PRIME=0 PULSE_LATENCY_MSEC=60 mesa_glthread=true`. A second `ENV=` line is ignored.
- **No sound on a TV**: set Batocera's **Audio output** to HDMI. The HDMI device may be listed under the TV's name.
- **HDMI is not in the Audio output list** (only "auto" and "Built-in Audio Analog Stereo"): the sound card is in its
  analog-only profile. Over SSH, `pactl list cards short` names the card, and this switched the test laptop to HDMI
  (use your card's name):

  ```
  pactl set-card-profile alsa_card.pci-0000_00_1f.3 output:hdmi-stereo+input:analog-stereo
  ```

## Settings, saves and updates

- The launcher opens no Windows file windows or web pages here; buttons that would ("Open folder", "View log") show
  the path instead, so you can find it over the network share.
- In the game, press **Esc** or hold **Start** for the Nice Crash menu.
- Settings, saves, logs and the unpacked disc are in `NiceCrash.pc/userdata/`, so changing the Wine or Proton runner
  keeps them. Back that folder up.
- To update, copy the new release's files over the old ones. Keep `userdata`. (The launcher's own Update button is for Windows.)
- Coming from an earlier version that ran from another folder: the first start copies your settings and saves from the
  Wine profile it finds, if it is the same one. The disc is imported again.
- The same "everything beside the game" behaviour can be turned on anywhere with an empty `portable.txt` next to
  `autorun.cmd`.

## If something is wrong

- **Nice Crash closes as soon as it starts, and Batocera's menu comes back:** it couldn't set up
  `NiceCrash.pc/userdata/` or copy your settings and saves into it, because the drive is full or can't be written to,
  or another program had a file open. Nobody could answer a question there, so it closes instead of asking, and
  nothing is lost. `NiceCrash.pc/userdata/nicecrash_start_log.txt` says which step failed, in one line with the time.
  Free some space, then start it again. If there is no such file, the drive is most likely full or can't be written to.
- **No sound, or the pad does nothing:** note your Batocera version and Wine runner, then add `ignore_focus=1` under
  `[game]` in `userdata/NiceCrash/settings.ini` and try again.
- **Sending a log:** in the launcher, Logs > **Save report**; the folder is under `userdata/NiceCrash/reports/`. To get
  to the launcher once the game is set up, use **Quit to launcher** in the in-game menu.
- **Tilt steering, rumble, the light bar** use direct USB access on Windows and may not work under Wine. The pad still
  works as a normal pad.
- **Enhance my game** and the enhanced intro video use Windows' video system, which Wine often lacks. The normal game
  videos don't.

## Not covered yet

Speed on small PCs (Intel N100 and similar) hasn't been measured.

Technical notes from the Wine audit: [wine-batocera-notes.md](wine-batocera-notes.md).
