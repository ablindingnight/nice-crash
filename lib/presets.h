// Graphics presets (the launcher's Graphics page and the in-game menu): one choice that sets these settings together.
// Nothing is stored for the preset itself; it is whichever one the settings match, else custom. Medium = the defaults.
#pragma once
#include <string>
#include "settings.h"

namespace preset {

enum { LOW, BALANCED, MEDIUM, HIGH, COUNT, CUSTOM = COUNT };
enum { KEYS = 5 };
struct Key {
    const char* key;
    const char* low;
    const char* balanced;  // Medium's look drawn at 720 lines: for built-in graphics and small PCs
    const char* high;
};
inline const Key& Of(int i) {
    static const Key k[KEYS] = {
        {"graphics.internal_scale", "1", "1.5", "window"},
        {"graphics.msaa", "0", "0", "4"},
        {"graphics.texture_filter", "game", "auto", "auto"},
        {"graphics.ui_filter", "game", "sharp", "sharp"},
        {"graphics.video_sharpen", "0", "1", "1"},
    };
    return k[i];
}
inline std::string Value(int p, int i) {
    return p == LOW ? Of(i).low : p == BALANCED ? Of(i).balanced : p == HIGH ? Of(i).high : Settings_Default(Of(i).key);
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

}  // namespace preset
