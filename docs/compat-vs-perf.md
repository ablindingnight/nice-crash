# Compatibility vs performance: who owns what

Compatibility branches (fix/audio-device-2, fix/wine-compat) fix "doesn't work on this setup". They never change
pacing, frame timing, GPU work, loading stalls or the 60 fps target: that is the **performance lane** (see the port
handoff, sections 4 and 5), which isn't started and needs Theo's go. If a compatibility finding touches performance,
it goes here, not into the compat branch. Each branch adds its own entries; merge both.

| Finding | Found by | Lane | Status |
|---|---|---|---|
| 48/44.1 kHz output is resampled from the 32 kHz mix on the sound thread (linear, about 3 multiplies per sample). It only runs when 32 kHz fails or `audio.output_rate` asks for it. Buffer *duration* is unchanged (4 × 32 ms). | audio session (issue 2) | compat (in fix/audio-device-2) | done; CPU cost too small to measure here |
| Under Wine + WSLg PulseAudio the sink takes sound slower than real time / in bursts: 20-38 "queued: skipped" and 1-2 "output lost" per 65 s at a steady 60 fps (Wine audit session's runs). Possible fixes, more or larger waveOut buffers under Wine or following the device clock, change latency and CPU wakeups. | audio + Wine audit sessions | **performance** (buffering); the compat branch only adds the `[ax] device clock` log line | not fixed; waiting for the ASUS/Batocera run, which shows whether a real HDMI sink does it too |
| After a device is reopened, the 2 s ring is skipped down to 100 ms ("2000 ms of sound queued: skipped"). That's existing behaviour, not a stall, but it shows in logs. | audio session | — | note only |
| N100-class low-power PC as a performance baseline. Profile slow scenes before choosing optimizations or a low-power preset. Check gamepad-only navigation and UI readability for couch/handheld play. (Issue 2's reporter: Intel N100, probably a mini PC on a TV over HDMI, not confirmed; Batocera also runs on handhelds.) | TC (2026-12-13) | **performance** | not started; reporter asked (optional) for the Measure performance report, device model, resolution and typical FPS |

- ASUS X705UDR on Batocera 44 (2026-12-13): on a hybrid Intel + NVIDIA laptop Batocera exports PRIME variables, so
  Mesa rendered on nouveau (very choppy, crackly sound): compat, fixed by `ENV=DRI_PRIME=0` in autorun.cmd
  (batocera-m1). The fog in the attract intro looks odd on Intel UHD 620 / Mesa 26.2: performance/graphics lane,
  parked. Idea from Theo for later: the launcher's intro-video upscaling on Batocera.
