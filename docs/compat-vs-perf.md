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
  4.5%, texture decode 2%), 29% in "ntdll" and 17% in OPENGL32: Batocera's wine-tkg runs the 32-bit game as a real 32-bit
  Linux process with 32-bit Mesa (i386-unix, /lib32/libgallium), so there is no 32-to-64-bit crossing; the sampler
  cannot name Linux libraries, so this is mostly the Mesa driver's own work for about 1000-1400 GL batches and
  24-30k draws a frame. A 64-bit exe would not remove it (and the game keeps Wii-style 32-bit addresses in its data).
- `NICECRASH_NOCOPYRAM=1` (no RAM image of EFB copies): race work 17-25 ms, pacing 88%. Not usable as is: drtex blends
  the sky textures on the CPU from its copies. The shadow alpha buffer (gx.cpp, full screen every frame) and the glare
  blur (glare.cpp) are only sampled by the GPU, so their RAM images could be skipped.

| Finding | Found by | Evidence | Owner lane | Status |
|---|---|---|---|---|
| Skip the RAM image of EFB copies the CPU never reads (shadow alpha buffer, glare blur); keep it for drtex's sky blends. | perf | NOCOPYRAM run above | performance | done (perf/copy-ram): copies made without clearing the EFB (glare, shadow) skip it; on the stand-in race work 28.3 -> 25.4 ms average (none at all: 24.0), pacing 82% -> 87%, 53.6 fps average; `NICECRASH_COPYRAM=all` restores the old behaviour |
| Vertex conversion (fastv::Vertices + ReadN, ~24% of the render thread) and CPU lighting (~6%): SIMD, caching static display lists, or lighting in shaders. | perf | profile above | performance | not started |
| GL call count (Mesa driver time, ~45% of the render thread): fewer, larger batches, as Dolphin merges draws. | perf | profile above | performance | not started |
| Batocera reads only the first `ENV=` line of autorun.cmd; the package wrote two, so `PULSE_LATENCY_MSEC=60` never applied. | perf | /usr/bin/batocera-wine getWine_var | compat | fixed in make_package (one line) |

### Dolphin on the same stand-in (Batocera's dolphin-emu, OpenGL, 1x, MangoHud frame log, tutorial races played by hand)

- Single core (Batocera's default): 55-60 fps in light parts, 24-40 fps for 20-50 s stretches in busy parts, where
  the game itself slows down (crackling sound).
- Dual core: 59-60 fps nearly throughout, short dips to 24-47 fps; sound clean. The N100 report's 55 fps matches.
- Our port on the stand-in: 53.6 fps average, slowest 1% 24 fps, always at game speed. So dual-core Dolphin's GPU
  thread handles the same GX command stream faster than our render thread. What it does differently: lighting in
  the vertex shader (we light ~110-135k vertices a frame on the CPU), JIT vertex loaders streaming into one big
  buffer, and merging consecutive draws with unchanged state into one GL call.
- Dolphin's game settings for Excite Truck (Sys/GameSettings/REX.ini) set `EFBToTextureEnable = False`. The glare and
  shadow copies are loaded straight back as textures by the GPU (glare.cpp DrawGlare, gx.cpp DrawShadowAlphaBuffer)
  and the sky blend reads disc textures (cenvmap.cpp imapN.tex), so this is likely Dolphin's texture cache needing
  the RAM image for a reinterpreted copy; our renderer finds copies by address.

### Where the render thread's time goes (profiler with callers, stand-in, race, 2026-12-13)

- About 31% of the render thread is waiting for work (the frame's commands not yet sent), so in busy scenes the two
  threads take turns more than they overlap: the game waits for each frame's drawing before the next (FinishGxFrame
  waits for draw done, as on the Wii).
- Busy time: vertex work ~36% (fastv::Vertices 21%, ReadN 5%, CPU lighting 6.5%, memcpy into the stream 3.5%), GL
  driver ~14% (from present 4.5%, BindTexMap's binds and parameters 4%, draws ~2%), FIFO interpretation ~2%, texture
  checksums ~2% (about 210 textures and 5 MB checked a frame; almost nothing is re-uploaded except the sky blend).
- Batching already merges draws: 22-37k GX draws become 570-1900 GL draws, through a persistent mapped vertex ring.
  Draw merging, Dolphin's first trick, is in place.
- Dolphin's remaining trick, transform and lighting on the GPU, would remove the CPU lighting and part of the vertex
  work, but GX changes matrices between most of those 22-37k draws: done naively it would split the batches (Dolphin
  itself flushes on matrix writes). It needs matrices streamed per vertex. The other route is spreading the vertex
  work over the idle cores (the N100 has four; two are mostly idle).

### Vertex worker threads (perf/gpu-vertex, NICECRASH_VTXTHREADS)

- The game waits for the render thread almost all of its busy time each frame (render thread busy 22-39 ms a race
  frame on the stand-in, the game waiting 20-36 ms of it): the render thread is the limit.
- Vertex arithmetic for draws with default matrices (85% of computed vertices) moved to a worker; vertex reuse and
  batch slots stay on the render thread, in order. NICECRASH_VTXTHREADCHECK=1 compares every worker result with the
  single-thread result: 99.5 million vertices equal, 0 different over a race.
- Stand-in (4 cores, 2 GHz): render thread busy 26.1 -> 23.2 ms a race frame, Vertices on the render thread 51 -> 28
  million TSC cycles a frame, average 53.2 -> 54.3 fps, slowest 1% 23.4 -> 25-27 fps.
- Open: the even-pacing figure varies a lot between runs with the worker (30-88%; without it 82-89%). Four cores are
  full with the game, render, Mesa driver and worker threads; two workers were clearly worse. Needs play-testing.
- What is left on the render thread per draw: the record (copies of matrices and FIFO bytes, ~420 cycles), vertex
  reuse hashing, and the inline draws with per-vertex matrices (skinned meshes, ~17k vertices a frame).
