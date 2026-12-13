# Compatibility vs performance: findings parked for the performance lane

Compatibility branches (Wine/Proton, audio devices, logging) fix only compatibility. A finding that is really about
performance (thread timing, buffer sizes, CPU load, GPU speed, pacing, 60 fps) goes here instead, unfixed, for the
performance lane (not started; the maintainer decides when). Each branch adds its own entries; they are merged later.

| Finding | Found by | Evidence | Owner lane | Status |
|---|---|---|---|---|
| Intel N100 iGPU (Mesa, through Wine) speed is unknown; the renderer was never run on Intel. Low preset (480 lines, no MSAA, game filters, no video sharpen) is the suggestion, no defaults changed. | wine-compat (fix/wine-compat) | docs/wine-batocera-notes.md "Checked, no change needed"; lib/presets.h | performance | parked: ask the reporter for Esc > System > Measure performance |
| Under Wine, V-sync follows the refresh rate Wine reports (xrandr); a TV mode below 59 Hz turns V-sync off (existing behaviour, sdk/vi.cpp SwapInterval). Pacing on a 50 Hz or 59.94 Hz TV through Wine is unmeasured. | wine-compat (fix/wine-compat) | sdk/vi.cpp SwapInterval | performance | parked: the reporter's log line `[vi] display WxH at N Hz` will say what Wine reports |
| 48/44.1 kHz output is resampled from the 32 kHz mix on the sound thread (linear, about 3 multiplies per sample). It only runs when 32 kHz fails or `audio.output_rate` asks for it. Buffer *duration* is unchanged (4 × 32 ms). | audio (fix/audio-device-2) | sdk/ax.cpp Fill | compat | done; CPU cost too small to measure here |
| Under Wine + WSLg PulseAudio the sink takes sound slower than real time / in bursts: 20-38 "queued: skipped" and 1-2 "output lost" per 65 s at a steady 60 fps. Possible fixes (more or larger waveOut buffers under Wine, following the device clock) change latency and CPU wakeups. | audio + wine-compat | docs/audio-device-issue-2.md | performance (buffering); compat only adds the `[ax] device clock` log line | parked: on a real Batocera HDMI sink the sound ran steadily (no device clock warnings); latency was the issue there |
| After a device is reopened, the 2 s ring is skipped down to 100 ms ("2000 ms of sound queued: skipped"). Existing behaviour, not a stall, but it shows in logs. | audio (fix/audio-device-2) | sdk/ax.cpp Fill | — | note only |
| N100-class low-power PC as a performance baseline. Profile slow scenes before choosing optimizations or a low-power preset. Check gamepad-only navigation and UI readability for couch/handheld play. (Issue 2's reporter: Intel N100, probably a mini PC on a TV over HDMI, not confirmed; Batocera also runs on handhelds.) | maintainer (2026-12-13) | issue 2 | performance | not started; reporter asked (optional) for the Measure performance report, device model, resolution and typical FPS |

- A tester's laptop on Batocera 44 (2026-12-13): on a hybrid Intel + NVIDIA laptop Batocera exports PRIME variables, so
  Mesa rendered on nouveau (very choppy, crackly sound): compat, fixed by `ENV=DRI_PRIME=0` in autorun.cmd
  (batocera-m1). The fog in the attract intro looks odd on Intel UHD 620 / Mesa 26.2: performance/graphics lane,
  parked. Idea for later: the launcher's intro-video upscaling on Batocera.
