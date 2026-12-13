# Compatibility vs performance: findings parked for the performance lane

Compatibility branches (Wine/Proton, audio devices, logging) fix only compatibility. A finding that is really about
performance (thread timing, buffer sizes, CPU load, GPU speed, pacing, 60 fps) goes here instead, unfixed, for the
performance lane (not started; needs Theo's go). Each branch adds its own entries; they are merged later.

| Finding | Found by | Evidence | Owner lane | Status |
|---|---|---|---|---|
| Intel N100 iGPU (Mesa, through Wine) speed is unknown; the renderer was never run on Intel. Low preset (480 lines, no MSAA, game filters, no video sharpen) is the suggestion, no defaults changed. | wine-compat (fix/wine-compat) | docs/wine-batocera-notes.md "Checked, no change needed"; lib/presets.h | performance | parked: ask the reporter for Esc > System > Measure performance |
| Under Wine, V-sync follows the refresh rate Wine reports (xrandr); a TV mode below 59 Hz turns V-sync off (existing behaviour, sdk/vi.cpp SwapInterval). Pacing on a 50 Hz or 59.94 Hz TV through Wine is unmeasured. | wine-compat (fix/wine-compat) | sdk/vi.cpp SwapInterval | performance | parked: the reporter's log line `[vi] display WxH at N Hz` will say what Wine reports |
