// A drawn controller (see padpic.h). The shapes and places are the launcher's button guide's (DrawPadShape), with a
// PlayStation layout besides: the D-pad and the face buttons high, both sticks low side by side.
#include "padpic.h"
#include "bindings.h"

using namespace canvas;

namespace padpic {

namespace {

struct Spot {
    float x, y;
};
// Xbox layout: left stick high left, D-pad low left, right stick low right, face buttons high right.
const Spot kLsX{-130, -36}, kDpX{-62, 38}, kRsX{62, 38}, kFace{130, -36};
// PlayStation layout.
const Spot kDpP{-130, -36}, kLsP{-62, 38}, kRsP{62, 38};

struct Shoulder {
    unsigned part;
    float x, y, w, h, r;
    float labelY;  // the middle of what shows above the part in front
};
// The triggers stand behind the shoulder buttons, those behind the body's top edge.
const Shoulder kShoulders[] = {{bind::PAD_LT, -172, -172, 84, 70, 18, -153}, {bind::PAD_RT, 88, -172, 84, 70, 18, -153},
                               {0x100, -192, -134, 124, 60, 20, -118},       {0x200, 68, -134, 124, 60, 20, -118}};

// The face buttons around kFace: A bottom, B right, X left, Y top; the Nintendo layout swaps them as the game does.
Spot FaceOffset(unsigned part, const Style& st) {
    const bool n = st.nin && !st.ps;
    switch (part) {
    case 0x1000: return n ? Spot{32, 0} : Spot{0, 32};
    case 0x2000: return n ? Spot{0, 32} : Spot{32, 0};
    case 0x4000: return n ? Spot{0, -32} : Spot{-32, 0};
    case 0x8000: return n ? Spot{-32, 0} : Spot{0, -32};
    }
    return {0, 0};
}

// The outline: the right half from the middle of the top edge round the grip to the middle of the bottom edge, then
// the left half, mirrored.
const float kBody[] = {0,    -100, 40,   -100, 70,   -104, 110,  -104, 150,  -104, 184,  -96,  196,  -62,  208,  -24,
                       226,  54,   226,  108,  226,  152,  206,  178,  180,  178,  152,  178,  140,  146,  122,  118,
                       108,  97,   92,   88,   66,   88,   44,   88,   22,   88,   0,    88,   -22,  88,   -44,  88,
                       -66,  88,   -92,  88,   -108, 97,   -122, 118,  -140, 146,  -152, 178,  -180, 178,  -206, 178,
                       -226, 152,  -226, 108,  -226, 54,   -208, -24,  -196, -62,  -184, -96,  -150, -104, -110, -104,
                       -70,  -104, -40,  -100, 0,    -100};

bool Has(const std::vector<unsigned>& v, unsigned p) {
    for (unsigned x : v)
        if (x == p) return true;
    return false;
}

// A dark pad, so that the buttons and what is lit stand out; on the menu's dark background a little lighter, with a
// light edge.
struct Colors {
    Col top, bottom, edge, rim, part, well, text;
};
Colors ColorsOf(const Style& st) {
    if (st.dark)
        return {{0.42f, 0.43f, 0.47f}, {0.25f, 0.26f, 0.29f}, {0.82f, 0.82f, 0.85f}, {0.55f, 0.56f, 0.60f},
                {0.50f, 0.51f, 0.55f}, {0.16f, 0.17f, 0.19f}, {0.96f, 0.96f, 0.97f}};
    return {{0.36f, 0.37f, 0.41f}, {0.19f, 0.20f, 0.23f}, {0.09f, 0.09f, 0.11f}, {0.52f, 0.53f, 0.58f},
            {0.47f, 0.48f, 0.52f}, {0.12f, 0.13f, 0.15f}, {0.97f, 0.97f, 0.98f}};
}
Col Mix(Col a, Col b, float t) { return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t}; }

// A shape given by its signed distance (canvas pixels), lit from above: `top` to `bottom` down the box, a lighter rim
// inside its upper edge, and the outline.
template <class D>
void Shape(Canvas& c, float x0, float y0, float x1, float y1, D d, Col top, Col bottom, Col edge, float stroke, float rim = 0, Col rimCol = {1, 1, 1}) {
    const float pad = stroke + 1;
    const int X0 = (int)fmaxf(0, floorf(x0 - pad)), Y0 = (int)fmaxf(0, floorf(y0 - pad));
    const int X1 = (int)fminf((float)c.w, ceilf(x1 + pad)), Y1 = (int)fminf((float)c.h, ceilf(y1 + pad));
    for (int y = Y0; y < Y1; y++) {
        const float t = fmaxf(0, fminf(1, (y + 0.5f - y0) / (y1 - y0)));
        const Col f = Mix(top, bottom, t);
        for (int x = X0; x < X1; x++) {
            const float s = d(x + 0.5f, y + 0.5f);
            if (s > stroke + 1) continue;
            c.Put(x, y, f, 0.5f - s);
            if (rim > 0 && s < 0) c.Put(x, y, rimCol, (1 - fminf(1, fabsf(s + stroke / 2 + rim / 2) / (rim / 2 + 0.5f))) * 0.75f * (1 - t));
            c.Put(x, y, edge, 0.5f - (fabsf(s) - stroke / 2));
        }
    }
}

}  // namespace

std::wstring ShortName(unsigned part, const Style& st) {
    switch (part) {
    case 0x1000: return st.ps ? L"Cross" : L"A";
    case 0x2000: return st.ps ? L"Circle" : L"B";
    case 0x4000: return st.ps ? L"Square" : L"X";
    case 0x8000: return st.ps ? L"Triangle" : L"Y";
    case 0x100: return st.ps ? L"L1" : L"LB";
    case 0x200: return st.ps ? L"R1" : L"RB";
    case 0x40: return st.ps ? L"L3" : L"LS";
    case 0x80: return st.ps ? L"R3" : L"RS";
    case 0x20: return st.ps ? L"Share" : L"Back";
    case DPAD: return L"D-pad";
    }
    if (part == bind::PAD_LT) return st.ps ? L"L2" : L"LT";
    if (part == bind::PAD_RT) return st.ps ? L"R2" : L"RT";
    if (part == bind::PAD_START) return st.ps ? L"Options" : L"Start";
    return L"";
}

bool Where(unsigned part, const Style& st, float& x, float& y) {
    const Spot ls = st.psLayout ? kLsP : kLsX, rs = st.psLayout ? kRsP : kRsX, dp = st.psLayout ? kDpP : kDpX;
    for (const Shoulder& s : kShoulders)
        if (s.part == part) {  // the part that shows above the body
            x = s.x + s.w / 2;
            y = s.labelY;
            return true;
        }
    switch (part) {
    case LSTICK: x = ls.x, y = ls.y; return true;
    case RSTICK: x = rs.x, y = rs.y; return true;
    case DPAD: x = dp.x, y = dp.y; return true;
    case 0x20: x = -28, y = -58; return true;
    case 0x1000: case 0x2000: case 0x4000: case 0x8000: {
        const Spot o = FaceOffset(part, st);
        x = kFace.x + o.x, y = kFace.y + o.y;
        return true;
    }
    }
    if (part == bind::PAD_START) {
        x = 28, y = -58;
        return true;
    }
    return false;
}

void Draw(Canvas& c, float ox, float oy, float k, const Style& st, const std::vector<unsigned>& lit) {
    const Colors cl = ColorsOf(st);
    const float stroke = fmaxf(1.2f, 2.4f * k), rim = fmaxf(1.0f, 2.2f * k);
    const Col litTop = Mix(kLit, {1, 1, 1}, 0.25f), litBottom = Mix(kLit, {0.1f, 0.45f, 0.15f}, 0.25f), ink{0.10f, 0.12f, 0.10f};
    auto X = [&](float x) { return ox + x * k; };
    auto Y = [&](float y) { return oy + y * k; };
    // Triggers behind the shoulder buttons, then the body over both.
    for (const Shoulder& s : kShoulders) {
        const float cx = X(s.x + s.w / 2), cy = Y(s.y + s.h / 2), hw = s.w * k / 2, hh = s.h * k / 2, r = s.r * k;
        const bool on = Has(lit, s.part);
        Shape(c, cx - hw, cy - hh, cx + hw, cy + hh, [&](float x, float y) { return RoundBox(x, y, cx, cy, hw, hh, r); },
              on ? litTop : cl.part, on ? litBottom : cl.bottom, cl.edge, stroke, rim, cl.rim);
    }
    for (const Shoulder& s : kShoulders) {  // their names, in the part that shows
        float lx, ly;
        Where(s.part, st, lx, ly);
        Text(c, ShortName(s.part, st), X(lx), Y(ly), s.w * k * 0.6f, 19 * k, (int)(21 * k + 3), Has(lit, s.part) ? ink : cl.text);
    }
    {
        const std::vector<float> poly = Beziers(kBody, (int)(sizeof kBody / sizeof kBody[0] / 2), k, k, ox, oy);
        Shape(c, X(-226), Y(-104), X(226), Y(178), [&](float x, float y) { return Polygon(x, y, poly); }, cl.top, cl.bottom, cl.edge, stroke, rim, cl.rim);
    }
    const Spot ls = st.psLayout ? kLsP : kLsX, rs = st.psLayout ? kRsP : kRsX, dp = st.psLayout ? kDpP : kDpX;
    auto disc = [&](float cx, float cy, float r, Col top, Col bottom, Col edge, float w, float in = 0) {
        Shape(c, cx - r, cy - r, cx + r, cy + r, [&](float x, float y) { return Circle(x, y, cx, cy, r); }, top, bottom, edge, w, in, cl.rim);
    };
    auto stick = [&](Spot s, unsigned part) {
        const float cx = X(s.x), cy = Y(s.y);
        const bool on = Has(lit, part);
        disc(cx, cy, 37 * k, cl.well, Mix(cl.well, cl.part, 0.35f), cl.edge, stroke * 0.8f);              // the well
        disc(cx, cy, 27 * k, on ? litTop : cl.part, on ? litBottom : cl.bottom, cl.edge, stroke * 0.8f, rim);  // the stick's cap ...
        disc(cx, cy, 17 * k, on ? litBottom : cl.bottom, on ? litTop : cl.part, on ? litBottom : cl.bottom, stroke * 0.5f);  // ... and its dip
    };
    stick(ls, LSTICK);
    stick(rs, RSTICK);
    {  // the D-pad, in its dish
        const float cx = X(dp.x), cy = Y(dp.y), a = 11 * k, l = 31 * k, r = 4 * k;
        const bool on = Has(lit, DPAD);
        disc(cx, cy, 40 * k, Mix(cl.bottom, cl.well, 0.5f), cl.bottom, Mix(cl.bottom, cl.edge, 0.5f), stroke * 0.6f);
        auto d = [&](float x, float y) { return fminf(RoundBox(x, y, cx, cy, a, l, r), RoundBox(x, y, cx, cy, l, a, r)); };
        Shape(c, cx - l, cy - l, cx + l, cy + l, d, on ? litTop : Mix(cl.part, cl.rim, 0.5f), on ? litBottom : cl.part, cl.edge, stroke * 0.7f);
    }
    for (unsigned p : {0x20u, (unsigned)bind::PAD_START}) {  // Back / Start (Share / Options)
        float px, py;
        Where(p, st, px, py);
        const float cx = X(px), cy = Y(py), hw = 15 * k, hh = 7 * k;
        const bool on = Has(lit, p);
        Shape(c, cx - hw, cy - hh, cx + hw, cy + hh, [&](float x, float y) { return RoundBox(x, y, cx, cy, hw, hh, hh); },
              on ? litTop : Mix(cl.part, cl.rim, 0.5f), on ? litBottom : cl.part, cl.edge, stroke * 0.6f);
    }
    for (unsigned p : {0x1000u, 0x2000u, 0x4000u, 0x8000u}) {  // the face buttons: the prompts' own pictures
        float px, py;
        Where(p, st, px, py);
        const bool on = Has(lit, p);
        const float s = (on ? 42 : 36) * k;
        DrawButton(c, (st.ps ? PS : XBOX) | p, X(px) - s / 2, Y(py) - s / 2, s, s, on);
    }
}

void StickArrows(Canvas& c, float ox, float oy, float k, const Style& st, unsigned part, bool lr, bool up, bool down) {
    float sx, sy;
    if (!Where(part, st, sx, sy)) return;
    const float cx = ox + sx * k, cy = oy + sy * k, d = 56 * k, s = 17 * k;
    const Col g{0.18f, 0.62f, 0.22f};
    auto tri = [&](float x, float y, int dir) {  // 0 left 1 right 2 up 3 down
        float p[6];
        if (dir == 0) { float q[6] = {x - s, y, x + s * 0.6f, y - s, x + s * 0.6f, y + s}; memcpy(p, q, sizeof p); }
        if (dir == 1) { float q[6] = {x + s, y, x - s * 0.6f, y + s, x - s * 0.6f, y - s}; memcpy(p, q, sizeof p); }
        if (dir == 2) { float q[6] = {x, y - s, x + s, y + s * 0.6f, x - s, y + s * 0.6f}; memcpy(p, q, sizeof p); }
        if (dir == 3) { float q[6] = {x, y + s, x - s, y - s * 0.6f, x + s, y - s * 0.6f}; memcpy(p, q, sizeof p); }
        c.FillIn(x - s - 2, y - s - 2, x + s + 2, y + s + 2, [&](float px, float py) { return Triangle(px, py, p) - 1.5f * k; },
                 Col{1, 1, 1});
        c.FillIn(x - s - 2, y - s - 2, x + s + 2, y + s + 2, [&](float px, float py) { return Triangle(px, py, p); }, g);
    };
    if (lr) tri(cx - d, cy, 0), tri(cx + d, cy, 1);
    if (up) tri(cx, cy - d, 2);
    if (down) tri(cx, cy + d, 3);
}

}  // namespace padpic
