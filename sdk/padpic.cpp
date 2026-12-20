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
const Spot kLsX{-140, -40}, kDpX{-72, 28}, kRsX{72, 28}, kFace{140, -40};
// PlayStation layout.
const Spot kDpP{-140, -40}, kLsP{-72, 28}, kRsP{72, 28};

struct Shoulder {
    unsigned part;
    float x, y, w, h, r;
};
const Shoulder kShoulders[] = {{bind::PAD_LT, -190, -170, 92, 40, 12}, {bind::PAD_RT, 98, -170, 92, 40, 12},
                               {0x100, -202, -128, 124, 26, 11},       {0x200, 78, -128, 124, 26, 11}};

// The face buttons around kFace: A bottom, B right, X left, Y top; the Nintendo layout swaps them as the game does.
Spot FaceOffset(unsigned part, const Style& st) {
    const bool n = st.nin && !st.ps;
    switch (part) {
    case 0x1000: return n ? Spot{30, 0} : Spot{0, 30};
    case 0x2000: return n ? Spot{0, 30} : Spot{30, 0};
    case 0x4000: return n ? Spot{0, -30} : Spot{-30, 0};
    case 0x8000: return n ? Spot{-30, 0} : Spot{0, -30};
    }
    return {0, 0};
}

const float kBody[] = {-120, -104, -40, -112, 40, -112, 120, -104, 180, -98, 212, -70, 222, -20, 240, 50,
                       258, 120, 222, 146,  192, 166, 160, 148, 140, 118, 120, 90,  100, 72,  60, 72,
                       20, 72,   -20, 72,   -60, 72,  -100, 72, -120, 90, -140, 118, -160, 148, -192, 166,
                       -222, 146, -258, 120, -240, 50, -222, -20, -212, -70, -180, -98, -120, -104};

bool Has(const std::vector<unsigned>& v, unsigned p) {
    for (unsigned x : v)
        if (x == p) return true;
    return false;
}

struct Colors {
    Col body, edge, part, stickWell, text;
};
Colors ColorsOf(const Style& st) {
    if (st.dark) return {{0.30f, 0.31f, 0.33f}, {0.80f, 0.80f, 0.82f}, {0.40f, 0.41f, 0.43f}, {0.22f, 0.23f, 0.25f}, {0.92f, 0.92f, 0.92f}};
    return {{0.90f, 0.91f, 0.92f}, {0.20f, 0.21f, 0.23f}, {0.76f, 0.77f, 0.79f}, {0.62f, 0.63f, 0.65f}, {0.15f, 0.15f, 0.16f}};
}

// Fill and outline a shape given by its signed distance (canvas pixels).
template <class D>
void Shape(Canvas& c, float x0, float y0, float x1, float y1, D d, Col fill, Col edge, float stroke) {
    c.FillIn(x0, y0, x1, y1, d, fill);
    c.FillIn(x0, y0, x1, y1, [&](float x, float y) { return fabsf(d(x, y)) - stroke / 2; }, edge);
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
            y = s.y + (s.h > 30 ? 14 : 9);
            return true;
        }
    switch (part) {
    case LSTICK: x = ls.x, y = ls.y; return true;
    case RSTICK: x = rs.x, y = rs.y; return true;
    case DPAD: x = dp.x, y = dp.y; return true;
    case 0x20: x = -30, y = -62; return true;
    case 0x1000: case 0x2000: case 0x4000: case 0x8000: {
        const Spot o = FaceOffset(part, st);
        x = kFace.x + o.x, y = kFace.y + o.y;
        return true;
    }
    }
    if (part == bind::PAD_START) {
        x = 30, y = -62;
        return true;
    }
    return false;
}

void Draw(Canvas& c, float ox, float oy, float k, const Style& st, const std::vector<unsigned>& lit) {
    const Colors cl = ColorsOf(st);
    const float stroke = fmaxf(1.2f, 2.0f * k);
    auto X = [&](float x) { return ox + x * k; };
    auto Y = [&](float y) { return oy + y * k; };
    // Triggers behind the shoulder buttons, then the body over both.
    for (const Shoulder& s : kShoulders) {
        const float cx = X(s.x + s.w / 2), cy = Y(s.y + s.h / 2), hw = s.w * k / 2, hh = s.h * k / 2, r = s.r * k;
        const bool on = Has(lit, s.part);
        Shape(c, cx - hw, cy - hh, cx + hw, cy + hh, [&](float x, float y) { return RoundBox(x, y, cx, cy, hw, hh, r); },
              on ? kLit : cl.part, cl.edge, stroke);
    }
    for (const Shoulder& s : kShoulders) {  // their names, in the part that shows
        float lx, ly;
        Where(s.part, st, lx, ly);
        Text(c, ShortName(s.part, st), X(lx), Y(ly), s.w * k * 0.6f, (s.h > 30 ? 18 : 12) * k, (int)(18 * k + 3), cl.text);
    }
    {
        const std::vector<float> poly = Beziers(kBody, (int)(sizeof kBody / sizeof kBody[0] / 2), k, k, ox, oy);
        Shape(c, X(-262), Y(-116), X(262), Y(170), [&](float x, float y) { return Polygon(x, y, poly); }, cl.body, cl.edge, stroke);
    }
    const Spot ls = st.psLayout ? kLsP : kLsX, rs = st.psLayout ? kRsP : kRsX, dp = st.psLayout ? kDpP : kDpX;
    auto stick = [&](Spot s, unsigned part) {
        const float cx = X(s.x), cy = Y(s.y), R = 34 * k, r = 22 * k;
        const bool on = Has(lit, part);
        Shape(c, cx - R, cy - R, cx + R, cy + R, [&](float x, float y) { return Circle(x, y, cx, cy, R); }, cl.stickWell, cl.edge, stroke * 0.8f);
        Shape(c, cx - r, cy - r, cx + r, cy + r, [&](float x, float y) { return Circle(x, y, cx, cy, r); }, on ? kLit : cl.part, cl.edge, stroke * 0.7f);
    };
    stick(ls, LSTICK);
    stick(rs, RSTICK);
    {  // the D-pad
        const float cx = X(dp.x), cy = Y(dp.y), a = 11 * k, l = 32 * k, r = 4 * k;
        const bool on = Has(lit, DPAD);
        auto d = [&](float x, float y) { return fminf(RoundBox(x, y, cx, cy, a, l, r), RoundBox(x, y, cx, cy, l, a, r)); };
        Shape(c, cx - l, cy - l, cx + l, cy + l, d, on ? kLit : cl.part, cl.edge, stroke * 0.7f);
    }
    for (unsigned p : {0x20u, (unsigned)bind::PAD_START}) {  // Back / Start (Share / Options)
        float px, py;
        Where(p, st, px, py);
        const float cx = X(px), cy = Y(py), hw = 15 * k, hh = 7 * k;
        Shape(c, cx - hw, cy - hh, cx + hw, cy + hh, [&](float x, float y) { return RoundBox(x, y, cx, cy, hw, hh, hh); },
              Has(lit, p) ? kLit : cl.part, cl.edge, stroke * 0.6f);
    }
    for (unsigned p : {0x1000u, 0x2000u, 0x4000u, 0x8000u}) {  // the face buttons: the prompts' own pictures
        float px, py;
        Where(p, st, px, py);
        const float s = 34 * k;
        DrawButton(c, (st.ps ? PS : XBOX) | p, X(px) - s / 2, Y(py) - s / 2, s, s, Has(lit, p));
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
