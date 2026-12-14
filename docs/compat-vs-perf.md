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

## Performance measurements on a Batocera 44 mini PC (2026-12-13)

Tools: `NICECRASH_FRAMETIME=1` (game-thread work per frame), `NICECRASH_PERF=<s>` (the performance report),
`NICECRASH_AUTOPILOT=1` with the race-check input (the same race each run), and `NICECRASH_PROFILE=<file>` (new:
sdk/prof.cpp samples the game and render threads every millisecond; match the RVAs with the link map). Settings as
the N100 report: Low preset (480 lines, no MSAA, game filters).

- AMD Ryzen 5 6600H / Radeon 660M at full speed: 59.8 fps average, 98.6% even pacing; race work 11-13 ms per frame.
- N100 stand-in (4 cores, no SMT, 2.0 GHz, boost off, amd-pstate passive): race work 20-35 ms per frame, slowest 1%
  20-24 fps, 80-82% pacing: close to the N100 report (41 fps average, slowest 1% 25.8 fps).
- `mesa_glthread=true`: no gain (pacing worse). The OpenGL driver is not the limit.
- Profile on the stand-in: the game thread waits about 88% of the time (win32u/ntdll); the render thread is the limit:
  54% in our code (fastv::Vertices 19%, memcpy 6%, ReadN 5%, CPU lighting LightChannel + EyeSpace 6%, EncodeCopy
  4.5%, texture decode 2%), 29% in ntdll (Wine's 32-to-64-bit crossings into the Linux driver; about 1000-1400 GL
  batches and 24-30k draws a frame), 17% in OPENGL32.
- `NICECRASH_NOCOPYRAM=1` (no RAM image of EFB copies): race work 17-25 ms, pacing 88%. Not usable as is: drtex blends
  the sky textures on the CPU from its copies. The shadow alpha buffer (gx.cpp, full screen every frame) and the glare
  blur (glare.cpp) are only sampled by the GPU, so their RAM images could be skipped.

| Finding | Found by | Evidence | Owner lane | Status |
|---|---|---|---|---|
| Skip the RAM image of EFB copies the CPU never reads (shadow alpha buffer, glare blur); keep it for drtex's sky blends. | perf | NOCOPYRAM run above | performance | done (perf/copy-ram): copies made without clearing the EFB (glare, shadow) skip it; on the stand-in race work 28.3 -> 25.4 ms average (none at all: 24.0), pacing 82% -> 87%, 53.6 fps average; `NICECRASH_COPYRAM=all` restores the old behaviour |
| Vertex conversion (fastv::Vertices + ReadN, ~24% of the render thread) and CPU lighting (~6%): SIMD, caching static display lists, or lighting in shaders. | perf | profile above | performance | not started |
| GL call count under Wine (WoW64 crossings, ~29%): fewer, larger batches. | perf | profile above | performance | not started |
| Batocera reads only the first `ENV=` line of autorun.cmd; the package wrote two, so `PULSE_LATENCY_MSEC=60` never applied. | perf | /usr/bin/batocera-wine getWine_var | compat | fixed in make_package (one line) |
