# Issue 2: no audio on Batocera/Proton, device name cut short

Report (ablindingnight/nice-crash#2): Batocera + Proton, Intel N100, HDMI output "Built-in Audio Digital Stereo
(HDMI)". No sound with any Audio Output Device setting. settings.ini saved the device as
`Speakers (Built-in Audio Digita`. A full name typed into settings.ini made the launcher show "System default".
Nothing in the log.

## What was wrong
1. **Names cut to 31 characters.** The launcher and the game named devices with `WAVEOUTCAPS.szPname`, a 32-character
   field (`MAXPNAMELEN`). Windows and Wine both cut longer names. This PC shows the same thing:
   `VG28UQL1A (NVIDIA High Definition Audio)` comes back from waveOut as `VG28UQL1A (NVIDIA High Definiti`.
   The cut name still matched itself, so it was not what made the game silent. But a full name typed by hand matched
   nothing: the game quietly used the default, and the launcher showed "System default".
2. **No log.** The only device line used `sdk_log`, which prints only with `NICECRASH_SDKLOG` set. A failed open or
   a device that took no sound left nothing in the launcher's error log, so we can't tell from the report which part
   failed.
3. **One format only.** The output was opened only at 32 kHz stereo 16-bit (the Wii's rate), on the chosen device and
   then on WAVE_MAPPER. A sink that refuses 32 kHz, or accepts it and then plays nothing, had no other option. The
   "stuck" check (no buffer back for 1.5 s) reopened the *same* output forever.
4. Still possible, can't be checked here: with "Mute in background" on, the game is silent whenever
   `GetForegroundWindow()` isn't the game window (`sdk/vi.cpp`). Under Wine with no window manager that might never be
   true. That would also block keyboard and player-1 pad input, so it's less likely if the reporter could play. Now
   logged (see below). The wider focus question is for the Wine compatibility audit (branch `fix/wine-compat`).

## The fix (branch fix/audio-device-2)
- `lib/audiodev.h` (shared by the launcher and the game): lists devices with their **full** name, taken from the
  device's Core Audio endpoint (`DRV_QUERYFUNCTIONINSTANCEID` → `PKEY_Device_FriendlyName`). Falls back to the
  waveOut name when there isn't one. `AudioDev_Find` matches a saved value by: full name, endpoint id, the waveOut
  (cut) name, then a unique prefix of 16+ bytes in either direction. Old cut entries and hand-typed full names both
  find their device.
- Launcher Audio page: saves full names, shows the matched device for an old cut entry, and shows a missing device
  as `<name> (not found)` with a note, not as "System default".
- `sdk/ax.cpp` output, in this order: the chosen device at 32000, 48000, 44100 Hz, then the system default at the
  same rates. 48/44.1 kHz are resampled from the 32 kHz mix (linear, 16.16 step; at 32 kHz the output is
  sample-exact as before). `audio.output_rate` = `48000` | `44100` | `32000` (settings.ini, or
  `NICECRASH_AUDIO_OUTPUT_RATE`) tries that rate first. An output that opens but takes no sound for 1.5 s moves to the
  next entry. One that worked and then stopped (a device unplugged) starts again from the top, as before.
- Always logged to stderr, which goes to the launcher's error log: Wine version if running under Wine, the settings,
  the device list (full and waveOut names), how the saved device was matched, each failed open with the winmm error
  text, the output chosen (device, rate, buffers), failed `waveOutPrepareHeader`/`waveOutWrite`, focus-mute
  changes, and 5 s after each open one health line:
  `[ax] output ok: "<device>" <rate> Hz, <n> buffers in 5.0 s, mix peak <a>, out peak <b>, volume <v>%`.
  How to read it: buffers ≈ 156 in 5 s means the device is taking sound. mix peak 0 means the game made no sound.
  mix peak > 0 with out peak 0 means the volume or the focus mute.
- Every 30 s, a device clock check, logged only when the device took sound more than 2% off its rate or sound had
  to be skipped: `[ax] device clock: <measured> Hz over 30 s (opened at <rate> Hz), <n> skips`.

## Test hooks
`NICECRASH_AXFAIL=dev,map,32000,48000,44100,all` makes those opens fail as if the driver refused them.
`NICECRASH_AXSTALL=<n>`: the first n outputs take no sound. `NICECRASH_AXLOSE=<s>`: the device goes away once, after
s seconds (existing). `NICECRASH_AXOUTWAV=<file>`: what goes to the device, before the volume, at the output rate.
`NICECRASH_AUDIO_DEVICE=<name>` / `NICECRASH_AUDIO_OUTPUT_RATE=<rate>` override settings.ini.

## Verified here (Windows 11, 3 outputs, two of them NVIDIA HDMI with names over 31 characters)
Device open, volume 0 (`NICECRASH_AUDIO_MASTER=0`), hidden window:
default → system default 32 kHz; old cut name → its device; full name → its device; missing name → logged, default;
AXFAIL=dev → 3 logged failures, then default; AXFAIL=32000 → default at 48 kHz, resampled; AXSTALL=1 → "took no
sound", then 48 kHz, playing again; AXFAIL=all → logged, retried every 2 s, no crash; AXLOSE → reopened, playing
again. The 32 kHz device output is identical to the mix capture (0 error). At 48 kHz it matches the interpolated mix
within rounding. Launcher `--ui-shot settings:audio` checked with an old cut name and a missing device. Muted race
to frame 4000 with STATECHECK: 0 differences. 70 s race with the device open: fine.

**Not verified:** anything under Wine/Proton or on Batocera. We can't run it here, so whether the reporter's silence
is fixed depends on which of the cases above it is. The new log lines will say.

## Under Wine (WSL2 + Wine 9.0 + WSLg PulseAudio)
Device list, 32 kHz open, forced 48 kHz and the "32 kHz refused" fallback all worked (error 32 logged, then 48 kHz).
But in each 65 s run there were 20-38 "queued: skipped" lines and 1-2 "output lost: reopening" (each recovered).
They happen while the game holds 60 fps and its audio clock is exact, so the sink takes data too slowly or in bursts.
WSLg's PulseAudio goes over RDP, so this may not happen on a real Batocera HDMI sink: the device clock line above
will show it on a real Batocera test. If it does happen there, the fix (more or larger buffers under Wine, or
following the device's clock instead of skipping) changes latency and CPU wakeups: see docs/compat-vs-perf.md.

## Real Batocera (2026-12-13, a tester's laptop: Intel UHD 620 + GTX 1050, Batocera 44, Wine 11.17)
A test build played sound on the system default (32 kHz, out peak 13707, no device clock
warnings). The device list showed **why issue 2 happened**: Batocera's Wine names its outputs
"Speakers (Out: HDA Intel PCH - ALC256 Analog)" and "... - HDMI 0/1/2". Cut to 31 characters, all four are
"Speakers (Out: HDA Intel PCH - ". v0.4.1 saved that cut name for an HDMI choice, and matching it picked the
first device, the analog speakers: no sound on the TV whatever was chosen. A cut name several devices share is now
treated as "choose again" (system default meanwhile, logged, the launcher says "(several devices)") instead of
picking the first.

### HDMI on a TV (same laptop, a TV on HDMI)
- With the TV attached, Wine lists the HDMI output by the TV's name: "Speakers (Out: HDA Intel PCH - <TV brand>)". A
  saved "HDMI 0" was then "not found" and the game used the system default, as designed.
- PipeWire only had "Built-in Audio Analog Stereo" (card profile analog-only), so sound sent to the HDMI device
  went nowhere, and Batocera's Audio output menu offered only "auto" and analog. After
  `pactl set-card-profile alsa_card.pci-0000_00_1f.3 output:hdmi-stereo+input:analog-stereo` the sink was
  "Built-in Audio Digital Stereo (HDMI)", the reporter's device, and the game on "System default" played on the TV.
- Latency: about 1 s from button to sound at first; later runs felt "passable". `PULSE_LATENCY_MSEC=60` was on a second
  autorun.cmd `ENV=` line, which Batocera ignores (only the first `ENV=` line is read), so it was not the cause; the
  delay is not measured yet. Our own buffering is 4 x 32 ms.
- Follow-up on a Batocera 44 mini PC (AMD Ryzen 5 6600H, HDMI monitor), reproducing the v0.4.3 reports:
  - wine-tkg 11.17 and wine-proton 11.0 both list "Speakers (Out: default)" (PipeWire's ALSA plugin, the output
    Batocera's settings chose) and "system default" plays there.
  - With PipeWire stopped, that entry is gone, Wine lists only the raw outputs, "system default" falls to device 0
    (an unused HDMI port) and the game logs "output ok" in silence: the reporter's log, reproduced. Choosing the
    monitor's own entry (named after the screen) plays.
  - Fixes: the game then plays on the one output named after a connected screen, or warns in the log; the launcher
    and the pause menu show where sound will go and have a Test sound chime; the pause menu switches outputs live.

## 2026-12-14: the 32-bit game without the sound server (Quiver Launcher install)

- Report: through Quiver Launcher, the launcher (64-bit) listed "PulseAudio Output" and its Test sound worked on
  System default, but in the game (32-bit) System default was silent: the game's list had only raw outputs (USB Audio,
  HDMI, HDMI 1-3), so System default was device 0, a USB device. One raw HDMI entry played.
- Fix: under Wine with no sound-server entry, the game asks the Linux sound server for its default output
  (`pactl get-default-sink` and `pactl list sinks` through `Z:\bin\sh`, output to a temp file read back through Z:)
  and plays on the raw entry named "<alsa.card_name> - <alsa.name>" (lib/audiodev.h AudioDev_LinuxDefault). Tested
  on a Batocera 44 laptop with the HDMI profile active and the sound-server entries hidden (NICECRASH_AXNODEFAULT=1):
  the game chose "HDA Intel PCH - HDMI 0" and /proc showed pcm3 running for it.
- The same report's "static when loading the pre-race screen": the game makes no sound while it loads (~85 ms in
  pieces at the menu-to-race load, logged now as "[ax] underrun"), and the gaps cut the wave mid-way. Gaps now fade
  out and back in (sdk/ax.cpp Fill); recorded device output (NICECRASH_WAVOUT): hard edges into silence 9 -> 1.
