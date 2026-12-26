NICE CRASH
==========

Nice Crash is a PC version of Excite Truck (Wii), made from a community decompilation and played with YOUR OWN copy
of the game. This download contains no game data at all: no disc files, no music, no textures, no tables from the
game. The game reads everything it needs from your own disc when it starts.

WHAT YOU NEED
  - Your own Excite Truck disc (USA REXE01, Europe REXP01 or Japan REXJ01), dumped from your Wii to a disc
    image (.iso, .rvz, .wbfs, .wia, .gcz, .ciso or a plain .nkit.iso) or extracted with Dolphin (Right-click >
    Properties > Filesystem > Extract Entire Disc). Dump it with your Wii and CleanRip or similar. The game's text
    comes from your disc: English on a USA disc; European and Japanese discs also have French, German,
    Italian, Spanish and Japanese (Language page in the launcher).
  - Windows 10 or 11, 64-bit, with any graphics card or laptop graphics from the last ten years (OpenGL 3.0),
    with its driver installed.
  - About 1 GB of free disk space for the unpacked game files (more for "Enhance my game").
  - A game controller (Xbox-style, PlayStation 4, or Switch 2 Pro over USB) or the keyboard. PS4 and Switch 2 Pro
    pads can steer by tilting, like the Wii Remote (Esc > Controls > Steer with).
    Keyboard, Wii Remote held sideways: 2 = accelerate, 1 = brake, Left/Right (or A/D) steer, Up (or W) = turbo,
    Shift+Up/Down lean, hold E in the air + Left/Right = air spin, Space = Reset (Wii Remote A),
    Esc = Nice Crash menu, Enter = HOME menu.

FIRST RUN (about a minute)
  1. Unzip this folder somewhere with a short path, for example C:\Games\NiceCrash. Don't run it from inside the zip.
  2. Double-click "NiceCrash.exe" (or build\NiceCrash.exe).
     Windows SmartScreen may warn that the app is unrecognised: click "More info", then "Run anyway".
  3. The launcher asks for your game: drag your disc image (or the extracted folder) onto the window, or pick it.
  4. It checks that it is a retail disc, unpacks it and indexes the files. Nothing is compiled.
  5. When it says "Ready to play", press PLAY. The launcher can put a shortcut on your desktop.

32-BIT OR 64-BIT
  PLAY starts the 32-bit game: the default, and the most tested. Since 0.6.0 Nice Crash also comes with a 64-bit
  game, as an extra choice under Settings > Builds > Game version. Both use the same save and settings. Your save
  is backed up before the 64-bit game first starts, and you can switch back there at any time.

BATOCERA (tested on Batocera 44: tell us how it goes on yours)
  1. Rename this folder to NiceCrash.pc and copy it to /userdata/roms/windows.
  2. Update the game list. Nice Crash is listed under Windows.
  3. The first time, the launcher opens. An extracted disc folder in /userdata/roms/wii, or a disc image there with
     "Excite Truck" in its name, is offered by itself: press A, then PLAY. Otherwise press Browse and pick it with
     the pad. After that the game starts straight away, and quitting it takes you back to Batocera.
  To leave: hold Select, then hold Start as well, for a second and a half.
  Laptop with two graphics chips: autorun.cmd picks the main one (ENV=DRI_PRIME=0).
  No sound on a TV: set Batocera's Audio output to HDMI, and the game's Output device to System default.
  Settings and saves stay in NiceCrash.pc/userdata, so they survive a change of Wine version. Back that folder up,
  and keep it when you update Nice Crash. More: docs/BATOCERA.md on GitHub.

STEAM DECK (not tested on a real Deck yet: please tell us how it goes)
  1. In Desktop Mode, put an empty file named portable.txt next to NiceCrash.exe (saves then stay in this folder).
  2. In Steam: Games > Add a Non-Steam Game > Browse, and pick NiceCrash.exe at the top of this folder.
  3. Its Properties: Compatibility > force Proton Experimental; Launch options: --play
  4. Start it once in Desktop Mode, pick your disc with Browse, press PLAY. Then play from Game Mode.
  Tilt steering with the Deck's gyro, and what to try if something is wrong: docs/STEAM_DECK.md on GitHub.

IF SOMETHING GOES WRONG
  - The launcher's Logs page lists every run. "Save report" makes a folder with the log, your settings and build
    info (your user name is removed). Nothing is sent anywhere; send that folder to whoever gave you this build.
  - An NKit image the launcher can't read: convert it with Dolphin (right-click the game > Convert File > ISO or RVZ)
    and pick that file.
  - Logs and settings live in %LOCALAPPDATA%\NiceCrash. Your unpacked disc lives in
    %USERPROFILE%\Games\Nice Crash (changeable in Settings). Delete both folders to start from scratch.

WHAT'S IN THIS FOLDER
  build\NiceCrash.exe       the launcher         build\NiceCrashGame.exe   the game (no game data inside)
  build\NiceCrashGame64.exe the 64-bit game, an extra choice (Settings > Builds > Game version)
  build\build_info.txt      which source it was made from (github.com/ablindingnight/nice-crash)
  build\tools\              dtk (disc reader), the optional AI upscaler
  LICENSES                  licences of everything included
