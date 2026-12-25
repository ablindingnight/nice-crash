// Graphics presets (the launcher's Graphics page and the in-game menu): one choice that sets these settings together.
// Nothing is stored for the preset itself; it is whichever one the settings match, else custom. Auto = the defaults:
// its render resolution and texture filtering are Auto too, so the game picks them for the graphics it draws with
// (lib/gpuclass.h), and it comes to Balanced on Intel's built-in graphics and Medium elsewhere (AutoIs).
#pragma once
#include <string>
#include "gpuclass.h"
#include "settings.h"

namespace preset {

enum { AUTO, LOW, BALANCED, MEDIUM, HIGH, COUNT, CUSTOM = COUNT };
enum { KEYS = 5 };
struct Key {
    const char* key;
    const char* low;
    const char* balanced;  // Medium's look drawn at 720 lines: for built-in graphics and small PCs
    const char* medium;    // drawn at the window's size, whatever the graphics
    const char* high;
};
inline const Key& Of(int i) {
    static const Key k[KEYS] = {
        {"graphics.internal_scale", "1", "1.5", "window", "window"},
        {"graphics.msaa", "0", "0", "0", "4"},
        {"graphics.texture_filter", "game", "auto", "auto", "auto"},
        {"graphics.ui_filter", "game", "sharp", "sharp", "sharp"},
        {"graphics.video_sharpen", "0", "1", "1", "1"},
    };
    return k[i];
}
inline std::string Value(int p, int i) {
    return p == LOW ? Of(i).low : p == BALANCED ? Of(i).balanced : p == MEDIUM ? Of(i).medium : p == HIGH ? Of(i).high
                                                                                              : Settings_Default(Of(i).key);
}
inline int Current() {
    for (int p = 0; p < COUNT; p++) {
        bool same = true;
        for (int i = 0; i < KEYS; i++) same = same && settings::Get(Of(i).key) == Value(p, i);
        if (same) return p;
    }
    return CUSTOM;
}
inline void Apply(int p) {
    if (p < 0 || p >= COUNT) return;
    for (int i = 0; i < KEYS; i++) Settings_Set(Of(i).key, Value(p, i).c_str());
}
// What Auto comes to on graphics of this name. Balanced: the 3D at 720 lines (in a window under 720 pixels tall, at the
// window's own size) and 4x filtering. Medium: the window's size and 16x filtering, the same settings Medium sets.
inline int AutoIs(const char* gpuName) { return gpu::Lighter(gpuName) ? BALANCED : MEDIUM; }

}  // namespace preset
