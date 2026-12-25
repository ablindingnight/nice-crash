// Nice Crash launcher: drawing and immediate-mode widgets on GDI+ (a Windows system library).
// Everything is laid out on the design canvas, 1280x720 (handoff mockups/launcher_home.html), scaled to the window.
// Theme: "Apex Arcade": carbon, orange, hazard yellow and teal. Our own art only.
#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objidl.h>
#include <propidl.h>
#include <algorithm>
namespace Gdiplus {
using std::max;
using std::min;
}  // namespace Gdiplus
#include <gdiplus.h>
#include <functional>
#include <string>
#include <vector>

namespace ui {

using Gdiplus::Color;
typedef Gdiplus::RectF Rect;

// Theme tokens.
namespace col {
const Color skyTop(0xFF, 0x0D, 0x0D, 0x0F), skyMid(0xFF, 0x17, 0x16, 0x1B), panel(0xFF, 0x1D, 0x1C, 0x22),
    panelHi(0xFF, 0x2A, 0x28, 0x32), hill(0xFF, 0x09, 0x09, 0x0B), glow(0xFF, 0xFF, 0x7D, 0x1A),
    fg(0xFF, 0xFF, 0xF9, 0xF2), dim(0xFF, 0xB8, 0xAF, 0xA6), faint(0xFF, 0x3A, 0x36, 0x42),
    rule(72, 0xFF, 0x5E, 0x00), boost(0xFF, 0xFF, 0x5E, 0x00), gold(0xFF, 0xFF, 0xD0, 0x26),
    tilt(0xFF, 0x00, 0xD4, 0xB8), ok(0xFF, 0x2E, 0xE5, 0x8D), warn(0xFF, 0xFF, 0xB8, 0x1C), bad(0xFF, 0xFF, 0x3B, 0x4E),
    playFg(0xFF, 0x12, 0x07, 0x00), chip(33, 0x00, 0xD4, 0xB8), onGold(0xFF, 0x12, 0x07, 0x00);
}
bool Compact();  // true on small handheld screens (<= 960x540)
Color Alpha(const Color& c, float a);  // c with its alpha times a
Color Mix(const Color& a, const Color& b, float t);

enum Font {
    F_DISPLAY,       // Barlow Condensed 800-900 italic (headings, PLAY)
    F_DISPLAY_CAPS,  // Barlow Condensed 700 (eyebrows, small caps labels)
    F_BODY,          // Barlow 400-500
    F_BODY_SEMI,     // Barlow 600
    F_BODY_BOLD,     // Barlow 700
    F_MONO,          // JetBrains Mono
    F_COUNT
};

enum Align { LEFT, CENTER, RIGHT };

// Input gathered by the window procedure for one frame, in window pixels.
struct Input {
    float mx = -1, my = -1;   // mouse
    bool moved = false;       // the mouse moved this frame
    bool pressed = false;     // left button went down this frame
    bool released = false;    // left button went up this frame
    bool down = false;
    bool rclick = false;
    float wheel = 0;          // notches, positive = up
    bool touch = false;       // the press is a finger (until it lifts): a drag may scroll instead (TouchScroll)
    bool touchCancel = false; // the finger was taken away (Windows took the touch): no click when it lifts
    // Navigation, from keyboard and pad.
    bool up = false, dn = false, left = false, right = false, accept = false, back = false;
    bool start = false, settings = false, prevTab = false, nextTab = false, reset = false;
};

struct Ctx {
    Gdiplus::Graphics* g = nullptr;
    int winW = 1280, winH = 720;
    float scale = 1, ox = 0, oy = 0;    // canvas -> window
    float textBoost = 1;                // > 1: text under 15 units drawn that much larger (launcher.text_size)
    float viewL = 0, viewR = 1280;      // the canvas x range the window shows (wider windows show more sky)
    // The canvas y range the window shows: taller windows (3:2, 16:10) show more above and below the 720 rows. The
    // title bar, footers and the bottom stripe keep to these edges; the rest stays in the middle.
    float viewT = 0, viewB = 720;
    float time = 0;                     // seconds since start, for animation
    Input in;
    float mx = -1, my = -1;             // mouse in canvas units
    // Focus: every focusable widget takes the next index; the focused one gets keyboard/pad input.
    int focus = 0, focusCount = 0, prevFocusCount = 0;
    bool focusVisible = false;          // show the focus ring (after keyboard/pad use)
    int hotCursor = 0;                  // 1 = hand cursor wanted this frame
    bool consumed = false;              // an action ran this frame
};
extern Ctx g;

bool Init(const std::wstring& fontDir);  // GDI+ start, fonts (Barlow from fontDir if present, else system fonts)
void Shutdown();
const wchar_t* FontName(Font f);

void BeginFrame(Gdiplus::Graphics* gr, int w, int h, float t, const Input& in);
void EndFrame();

std::wstring W(const std::string& utf8);

// Drawing, canvas units.
void FillRect(float x, float y, float w, float h, const Color& c);
void FillRound(float x, float y, float w, float h, float r, const Color& c);
void StrokeRound(float x, float y, float w, float h, float r, const Color& c, float width);
void FillRoundGrad(float x, float y, float w, float h, float r, const Color& a, const Color& b, float angleDeg);
void Line(float x0, float y0, float x1, float y1, const Color& c, float width);
void Circle(float cx, float cy, float r, const Color& fill);
void Ring(float cx, float cy, float r, const Color& c, float width);
void Arc(float cx, float cy, float r, float startDeg, float sweepDeg, const Color& c, float width);
void Star(float cx, float cy, float r, const Color& c);
void StrokeRoundDash(float x, float y, float w, float h, float r, const Color& c, float width, float dash = 4, float gap = 3);
void PushSkew(float cx, float cy, float deg);  // CSS skewX(deg) around (cx, cy)
void PushClip(float x, float y, float w, float h);
void Pop();
// A small SVG-path subset (M L H V C S Z, absolute and relative) for icons and art.
Gdiplus::GraphicsPath* SvgPath(const char* d);
// Stroke an icon path drawn on a 16-unit grid at (x, y), size px.
void Icon(const char* name, float x, float y, float size, const Color& c, float stroke = 1.7f);

float TextWidth(const std::wstring& s, Font f, float size, float tracking = 0);
// y is the top of the line; returns the width drawn.
float Text(const std::wstring& s, Font f, float size, float x, float y, const Color& c, Align a = LEFT,
           float tracking = 0);
// Wrapped in width w; returns the height used.
float TextWrap(const std::wstring& s, Font f, float size, float x, float y, float w, const Color& c,
               float lineHeight = 1.4f, bool draw = true);
// Cuts the front off with "…" so it fits in maxW (paths keep their most telling end).
std::wstring Ellipsize(const std::wstring& s, Font f, float size, float maxW);
// Shrinks to fit in maxW (one line); returns the size used.
float FitSize(const std::wstring& s, Font f, float size, float maxW, float tracking = 0);
void TextGradient(const std::wstring& s, Font f, float size, float cx, float y, const Color& top, const Color& bottom,
                  float tracking);

// Widgets. Each focusable one takes a focus index; it returns true when activated (click or Accept).
bool Hover(float x, float y, float w, float h);
int TakeFocus(float x, float y, float w, float h);  // returns the index; mouse movement over it focuses it
bool Focused(int idx);
bool Clicked(float x, float y, float w, float h);   // mouse released inside, pressed inside
// A finger dragged up or down that started in this rectangle: how far the list under it moves this frame, in canvas
// units (positive: the content moves up, as scrolling down). 0 for the mouse and for taps.
float TouchScroll(float x, float y, float w, float h);
void FocusRing(float x, float y, float w, float h, float r = 4);

bool PlayButton(const std::wstring& label, float x, float y, float w, float h, bool icon = true, bool arrowAfter = false);
bool Button2(const std::wstring& label, float x, float y, float* wOut = nullptr, bool enabled = true);  // ghost
bool Link(const std::wstring& label, float x, float y, float size = 15, const Color& c = col::tilt, bool chev = true,
          float* wOut = nullptr, Align a = LEFT);
bool NavLink(const std::wstring& label, const char* icon, float x, float y, float* wOut = nullptr, float size = 15);
void Badge(const std::wstring& label, float x, float y, const Color& c, bool tick);
float BadgeWidth(const std::wstring& label, bool tick);
void Key(const std::wstring& label, float x, float y, float* wOut = nullptr);
// A key chip as wide as the wider of two labels, showing `now`, cross-faded from `was` while blend < 1
// (the keyboard and pad hints: switching never moves what sits beside the chip).
void KeyMorph(const std::wstring& now, const std::wstring& was, float blend, float x, float y, float* wOut = nullptr);
void Eyebrow(const std::wstring& label, float x, float y, const Color& c = col::gold);
void Meter(float x, float y, float w, float h, float frac);

// Settings controls (value widgets). They draw at (x, y) with the given width/height and return true on change.
// focusIdx: the row's focus index (Left/Right change the value while the row is focused).
bool Seg(const std::vector<std::wstring>& labels, int* sel, float x, float y, int focusIdx, float h = 34,
         float maxW = 0);  // wider than maxW (0 = any width): less space around each label
bool Toggle(bool* on, float x, float y, int focusIdx);
bool Slider(int* v, int lo, int hi, int step, float x, float y, float w, int focusIdx, const wchar_t* unit);
bool Picker(const std::vector<std::wstring>& labels, int* sel, float x, float y, float w, int focusIdx);
bool Checkbox(bool* on, const std::wstring& label, float x, float y, int focusIdx);

// The window background: sky, glow, hills and the tread strip. `mid` (optional) draws between the far range and the
// front hill, with the canvas transform; the hills' x maps to canvas L + x * sx and their y to 460 + y.
void Backdrop(const std::function<void(float L, float sx)>& mid = nullptr);
// The emblem: tilt ring, star, truck (our own art, theme_sheet.html shapes). Box size s at (x, y).
void Emblem(float x, float y, float s, float spinDeg);
void Truck(float x, float y, float w, float h);  // the truck symbol fitted in a box
// The NICE CRASH wordmark, "C · Speed stack" (design section 2): its 440x120 box drawn w wide at (x, y).
void Wordmark(float x, float y, float w);

}  // namespace ui
