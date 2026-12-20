// The in-game menu's "What each button does" picture (sdk/menu.cpp): the drawn pad with each button's job, or the
// keyboard's keys with theirs, from the player's bindings.
#pragma once
#include <string>
#include <vector>
#include "sdk.h"

struct PadGuideLook {
    bool keys = false;      // the keyboard (else the pad)
    bool ps = false;        // PlayStation names and symbols
    bool psLayout = false;  // the PlayStation layout
    bool nin = false;       // controls.nintendo_layout
    bool backMenu = false;  // controls.back_menu
};
// What the picture depends on (the look and the bindings), to know when to draw it again.
std::string padguide_state(const PadGuideLook& l);
// The picture's width / height (the pad is wider than the key list).
float padguide_aspect(const PadGuideLook& l);
// The picture, w x h pixels (straight-alpha RGBA, top row first), for a dark panel.
void padguide_image(const PadGuideLook& l, int w, int h, std::vector<u8>& rgba);
