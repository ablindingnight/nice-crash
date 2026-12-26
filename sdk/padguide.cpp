// The in-game menu's button guide (see padguide.h): the launcher's guide (host/src/launcher/launcher.cpp GuideScreen)
// made small for the menu's panel. The pad (sdk/padpic.h) in the middle; each button's job in a column at its side,
// a thin line to the button; Back and Start below. With the keyboard: its keys, each with its job, in two columns.
#include "padguide.h"
#include <algorithm>
#include "bindings.h"
#include "canvas.h"
#include "padpic.h"
#include "settings.h"

using namespace canvas;

namespace {

const Col kText{0.93f, 0.92f, 0.95f}, kDimText{0.70f, 0.68f, 0.76f}, kLine{0.80f, 0.79f, 0.84f};

// What a job is called (short: the panel is narrow).
const wchar_t* JobWord(int a) {
    switch (a) {
    case bind::GAS: return L"Accelerate";
    case bind::BRAKE: return L"Brake";
    case bind::UP: return L"Turbo";
    case bind::SPIN: return L"Air spin";
    case bind::PLUS: return L"Pause";
    case bind::HOME: return L"Wii HOME";
    case bind::RA: return L"Reset";
    case bind::RB: return L"Wii B";
    case bind::MINUS: return L"Wii −";
    case bind::LEFT: return L"Steer left";
    case bind::RIGHT: return L"Steer right";
    case bind::DOWN: return L"Down";
    case bind::LEAN: return L"Lean (+ up / down)";
    }
    return L"";
}

std::vector<std::vector<unsigned>> Binds(bool pad) {
    return bind::Load(pad, [](const char* k) { return Settings_Get(k); });
}

// The jobs on a pad button, joined.
std::wstring JobsOn(unsigned code, const std::vector<std::vector<unsigned>>& pad) {
    std::wstring w;
    for (int a = 0; a < bind::COUNT; a++)
        if (!bind::Of(a).fixedPad)
            for (unsigned c : pad[a])
                if (c == code) w += (w.empty() ? L"" : L", ") + std::wstring(JobWord(a));
    return w;
}

// A stick's own job, and under it what its click does when the click has a job (Reset on the right stick by
// default), as the launcher's guide shows it.
std::wstring StickText(const wchar_t* moves, const std::wstring& click) {
    return click.empty() ? std::wstring(moves) : std::wstring(moves) + L"\nClick: " + click;
}

// A label's first line, and its second (after a newline) or "".
void SplitLines(const std::wstring& s, std::wstring& a, std::wstring& b) {
    const size_t nl = s.find(L'\n');
    a = s.substr(0, nl);
    b = nl == std::wstring::npos ? L"" : s.substr(nl + 1);
}

void Straight(Canvas& c, std::vector<u8>& rgba) {
    rgba.resize((size_t)c.w * c.h * 4);
    for (size_t i = 0; i < (size_t)c.w * c.h; i++) {
        const float* p = &c.px[i * 4];
        const float a = p[3];
        const Col o = a > 0.001f ? Col{p[0] / a, p[1] / a, p[2] / a} : Col{0, 0, 0};
        rgba[i * 4 + 0] = (u8)lroundf(fminf(1, o.r) * 255);
        rgba[i * 4 + 1] = (u8)lroundf(fminf(1, o.g) * 255);
        rgba[i * 4 + 2] = (u8)lroundf(fminf(1, o.b) * 255);
        rgba[i * 4 + 3] = (u8)lroundf(fminf(1, a) * 255);
    }
}

// Text that fits `maxW`, its left (align 0), centre (1) or right (2) at x, centred on y.
void Label(Canvas& c, const std::wstring& s, float x, float y, float maxW, float size, int align, Col col) {
    int px = (int)size;
    int w = TextWidth(s, px);
    while (w > maxW && px > 7) w = TextWidth(s, --px);
    const float cx = align == 0 ? x + w / 2.0f : align == 2 ? x - w / 2.0f : x;
    Text(c, s, cx, y, maxW, size * 1.4f, px, col);
}

void PadPicture(const PadGuideLook& l, Canvas& c) {
    const float W = (float)c.w, H = (float)c.h;
    padpic::Style st;
    st.ps = l.ps, st.psLayout = l.psLayout, st.nin = l.nin, st.dark = true;
    const auto pad = Binds(true);
    // The pad in the middle 52% of the width, the columns beside it.
    const float pw = padpic::kRight - padpic::kLeft, ph = padpic::kBottom - padpic::kTop;
    const float k = fminf(W * 0.38f / pw, H * 0.80f / ph);
    const float ox = W / 2, oy = H * 0.04f - padpic::kTop * k;
    padpic::Draw(c, ox, oy, k, st, {});
    struct Item {
        unsigned part;
        std::wstring text;
        float ax, ay;  // where the line meets the button (canvas pixels)
    };
    std::vector<Item> left, right, bottom;
    auto add = [&](unsigned part, std::wstring text) {
        float x, y;
        if (!padpic::Where(part, st, x, y)) return;
        if (text.empty()) text = L"—";
        Item it{part, text, ox + x * k, oy + y * k};
        if (part == 0x20 || part == bind::PAD_START) bottom.push_back(it);
        else (x < 0 ? left : right).push_back(it);
    };
    for (unsigned p : {(unsigned)bind::PAD_LT, 0x100u}) add(p, JobsOn(p, pad));
    add(padpic::LSTICK, StickText(L"Steer, lean", JobsOn(0x40, pad)));
    add(padpic::DPAD, L"Menus, turbo");
    for (unsigned p : {(unsigned)bind::PAD_RT, 0x200u, 0x8000u, 0x2000u, 0x1000u, 0x4000u}) add(p, JobsOn(p, pad));
    add(padpic::RSTICK, StickText(L"Lean in the air", JobsOn(0x80, pad)));
    {
        std::wstring s = JobsOn(bind::PAD_START, pad);
        add(bind::PAD_START, L"Hold: this menu" + (s.empty() ? L"" : L"\nTap: " + s));
        add(0x20, l.backMenu ? std::wstring(L"This menu") : JobsOn(0x20, pad));
    }
    const float colW = (W - pw * k) / 2 - W * 0.01f, lineGap = H * 0.09f;
    // One text size for every label: as large as the longest fits its column. A second line (a stick's click) is
    // smaller and dimmer, under the first.
    const float kSecond = 0.85f, kTwoLines = 1.8f;
    float size = W * 0.047f;
    for (const auto* v : {&left, &right})
        for (const Item& it : *v) {
            std::wstring a, b;
            SplitLines(it.text, a, b);
            while (size > 7 && (TextWidth(a, (int)size) > colW - 10 ||
                                (!b.empty() && TextWidth(b, (int)(size * kSecond)) > colW - 10)))
                size -= 0.5f;
        }
    // Sort both columns and share the bottom tail so a click line on one side keeps both columns balanced.
    auto byY = [](const Item& a, const Item& b) { return a.ay < b.ay; };
    std::sort(left.begin(), left.end(), byY);
    std::sort(right.begin(), right.end(), byY);
    float sharedTail = 0;
    for (const auto* v : {&left, &right})
        if (!v->empty() && v->back().text.find(L'\n') != std::wstring::npos) sharedTail = size * 1.5f;
    auto column = [&](std::vector<Item>& v, bool isLeft) {
        const float top = oy + padpic::kTop * k, bot = oy + padpic::kBottom * k + size;
        // In steps between labels: a two-line label's gap below it is kTwoLines steps, and the last one's second
        // line stays above the column's bottom (Start's text is under it). One-line labels only: as before.
        float units = 0;
        for (size_t i = 0; i + 1 < v.size(); i++)
            units += v[i].text.find(L'\n') != std::wstring::npos ? kTwoLines : 1.0f;
        const float span = bot - top - sharedTail;
        const float step = units > 0 ? fminf(lineGap * 1.25f, span / units) : 0;
        float y = units > 0 ? top + (span - step * units) / 2 : (top + bot - sharedTail) / 2;
        for (const Item& it : v) {
            const float tx = isLeft ? colW : W - colW;
            const float ex = isLeft ? tx + 4 : tx - 4;
            const float x0 = fminf(ex, it.ax) - 4, x1 = fmaxf(ex, it.ax) + 4, y0 = fminf(y, it.ay) - 4, y1 = fmaxf(y, it.ay) + 4;
            c.FillIn(x0, y0, x1, y1, [&](float px, float py) { return Segment(px, py, ex, y, it.ax, it.ay) - 0.6f; }, kLine, 0.55f);
            c.FillIn(it.ax - 4, it.ay - 4, it.ax + 4, it.ay + 4, [&](float px, float py) { return Circle(px, py, it.ax, it.ay, 2.2f); }, kLine);
            std::wstring a, b;
            SplitLines(it.text, a, b);
            Label(c, a, isLeft ? tx - 6 : tx + 6, y, colW - 10, size, isLeft ? 2 : 0, a == L"—" ? kDimText : kText);
            if (!b.empty())
                Label(c, b, isLeft ? tx - 6 : tx + 6, y + size * 1.1f, colW - 10, size * kSecond, isLeft ? 2 : 0, kDimText);
            y += step * (b.empty() ? 1.0f : kTwoLines);
        }
    };
    column(left, true);
    column(right, false);
    // Back and Start: their lines go down to two lines of text under the pad.
    std::sort(bottom.begin(), bottom.end(), [](const Item& a, const Item& b) { return a.ax < b.ax; });
    const float by = oy + padpic::kBottom * k + size * 1.2f;
    for (size_t i = 0; i < bottom.size(); i++) {
        const Item& it = bottom[i];
        const bool isLeft = i == 0;
        const float tx = isLeft ? it.ax - 6 : it.ax + 6;
        c.FillIn(it.ax - 3, it.ay - 3, it.ax + 3, by + 3, [&](float px, float py) { return Segment(px, py, it.ax, it.ay, it.ax, by) - 0.6f; }, kLine, 0.55f);
        c.FillIn(it.ax - 4, it.ay - 4, it.ax + 4, it.ay + 4, [&](float px, float py) { return Circle(px, py, it.ax, it.ay, 2.2f); }, kLine);
        const size_t nl = it.text.find(L'\n');
        const std::wstring a = it.text.substr(0, nl), b = nl == std::wstring::npos ? L"" : it.text.substr(nl + 1);
        Label(c, a, tx, by + size * 0.6f, W * 0.45f, size, isLeft ? 2 : 0, kText);
        if (!b.empty()) Label(c, b, tx, by + size * 2.0f, W * 0.45f, size * 0.9f, isLeft ? 2 : 0, kDimText);
    }
}

void KeyPicture(Canvas& c) {
    const float W = (float)c.w, H = (float)c.h;
    const auto keys = Binds(false);
    struct Row {
        unsigned vk;
        std::wstring job;
    };
    std::vector<Row> rows;
    static const int order[] = {bind::GAS, bind::BRAKE, bind::LEFT, bind::RIGHT, bind::UP, bind::DOWN, bind::LEAN, bind::SPIN,
                                bind::PLUS, bind::HOME, bind::RA, bind::RB, bind::MINUS};
    for (int a : order)
        if (!keys[a].empty()) {
            std::wstring job = JobWord(a);
            if (a == bind::UP) job = L"Turbo; menus: up";
            if (a == bind::DOWN) job = L"Menus: down";
            rows.push_back({keys[a][0], job});
        }
    rows.push_back({0x1B, L"This menu"});  // Esc
    const int n = (int)rows.size(), half = (n + 1) / 2;
    const float rh = fminf(H / half, W * 0.1f), kh = rh * 0.78f, colW = W / 2;
    const float y0 = (H - rh * half) / 2;
    for (int i = 0; i < n; i++) {
        const float x = (i < half ? 0 : colW) + W * 0.02f, y = y0 + (i % half) * rh;
        const float aw = fminf(ButtonAspect(KEY | rows[i].vk), 2.2f) * kh;
        DrawButton(c, KEY | rows[i].vk, x, y + (rh - kh) / 2, aw, kh);
        Label(c, rows[i].job, x + aw + kh * 0.25f, y + rh / 2, colW - aw - kh * 0.5f - W * 0.02f, kh * 0.56f, 0, kText);
    }
}

}  // namespace

std::string padguide_state(const PadGuideLook& l) {
    std::string s = l.keys ? "k" : l.ps ? "p" : "x";
    s += l.psLayout ? "L" : "l";
    s += l.nin ? "N" : "n";
    s += l.backMenu ? "B" : "b";
    for (const auto& v : Binds(!l.keys)) {
        s += '|';
        for (unsigned c : v) s += std::to_string(c) + ",";
    }
    return s;
}

float padguide_aspect(const PadGuideLook& l) { return l.keys ? 368.0f / 320.0f : 368.0f / 200.0f; }

void padguide_image(const PadGuideLook& l, int w, int h, std::vector<u8>& rgba) {
    Canvas c(w, h);
    if (l.keys) KeyPicture(c);
    else PadPicture(l, c);
    Straight(c, rgba);
}
