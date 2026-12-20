// A drawn controller (the launcher's button guide's pad, host/src/launcher/launcher.cpp DrawPadShape, drawn here
// on the port's own canvas): for the Tutorial's lesson pictures (sdk/lessonpic.cpp) and the in-game menu's button
// guide (sdk/menu.cpp). Our own shapes: no maker's art.
#pragma once
#include <vector>
#include "canvas.h"

namespace padpic {

// Parts besides the bindings' pad bits (lib/bindings.h: A 0x1000, B 0x2000, X 0x4000, Y 0x8000, LB 0x100, RB 0x200,
// LT / RT, LS click 0x40, RS click 0x80, Back 0x20, Start).
enum : unsigned { DPAD = 1, LSTICK = 0x40, RSTICK = 0x80 };

struct Style {
    bool ps = false;        // PlayStation names and symbols (Cross, L1, Options ...)
    bool psLayout = false;  // PlayStation layout: D-pad top left, both sticks low side by side
    bool nin = false;       // controls.nintendo_layout: the face letters swapped as the game takes them
    bool dark = false;      // drawn for a dark background (the menu): a darker body
};

// The pad spans x -230 .. 230, y -176 .. 182 in its own units around its centre.
constexpr float kLeft = -230, kTop = -176, kRight = 230, kBottom = 182;

// Where a part is, in pad units (false: no such part).
bool Where(unsigned part, const Style& st, float& x, float& y);

// The pad at (ox, oy) (its centre), `k` canvas pixels per pad unit; `lit` parts in the highlight colour.
void Draw(canvas::Canvas& c, float ox, float oy, float k, const Style& st, const std::vector<unsigned>& lit);

// Arrows beside a stick (pad units: `part` LSTICK or RSTICK): left/right, up, down as asked.
void StickArrows(canvas::Canvas& c, float ox, float oy, float k, const Style& st, unsigned part, bool lr, bool up, bool down);

// The short name printed on a part ("LB", "L1", "Start", "Options" ...).
std::wstring ShortName(unsigned part, const Style& st);

}  // namespace padpic
