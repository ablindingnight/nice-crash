// Nice Crash launcher drawing (see ui.h). GDI+ only; shapes follow mockups/launcher_home.html and nc_theme.css.
#include "ui.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>

using namespace Gdiplus;

namespace ui {

Ctx g;

// Theme palette (0 = Dark Apex Arcade default, 1 = Light).
namespace col {
Color skyTop(0xFF, 0x0D, 0x0D, 0x0F), skyMid(0xFF, 0x17, 0x16, 0x1B), skyLow(0xFF, 0x3B, 0x1A, 0x0C),
    skyHorizon(0xFF, 0x99, 0x35, 0x00), mesa(0xB8, 0x09, 0x09, 0x0B), panel(0xFF, 0x1D, 0x1C, 0x22),
    panelHi(0xFF, 0x2A, 0x28, 0x32), hill(0xFF, 0x09, 0x09, 0x0B), glow(0xFF, 0xFF, 0x7D, 0x1A),
    fg(0xFF, 0xFF, 0xF9, 0xF2), dim(0xFF, 0xB8, 0xAF, 0xA6), faint(0xFF, 0x3A, 0x36, 0x42),
    rule(72, 0xFF, 0x5E, 0x00), boost(0xFF, 0xFF, 0x5E, 0x00), gold(0xFF, 0xFF, 0xD0, 0x26),
    goldTxt(0xFF, 0xFF, 0xD0, 0x26), tilt(0xFF, 0x00, 0xD4, 0xB8), ok(0xFF, 0x2E, 0xE5, 0x8D),
    warn(0xFF, 0xFF, 0xB8, 0x1C), bad(0xFF, 0xFF, 0x3B, 0x4E), playFg(0xFF, 0x12, 0x07, 0x00),
    chip(33, 0x00, 0xD4, 0xB8), onGold(0xFF, 0x12, 0x07, 0x00), ink(0xFF, 0x09, 0x09, 0x0B);
}
static int s_theme = 0;
int Theme() { return s_theme; }
void SetTheme(int id) {
    id = id ? 1 : 0;
    if (id == s_theme) return;
    s_theme = id;
    if (id == 0) {  // Dark ("Apex Arcade", exact shipped palette)
        col::skyTop = Color(0xFF, 0x0D, 0x0D, 0x0F);
        col::skyMid = Color(0xFF, 0x17, 0x16, 0x1B);
        col::skyLow = Color(0xFF, 0x3B, 0x1A, 0x0C);
        col::skyHorizon = Color(0xFF, 0x99, 0x35, 0x00);
        col::mesa = Color(0xB8, 0x09, 0x09, 0x0B);
        col::panel = Color(0xFF, 0x1D, 0x1C, 0x22);
        col::panelHi = Color(0xFF, 0x2A, 0x28, 0x32);
        col::hill = Color(0xFF, 0x09, 0x09, 0x0B);
        col::glow = Color(0xFF, 0xFF, 0x7D, 0x1A);
        col::fg = Color(0xFF, 0xFF, 0xF9, 0xF2);
        col::dim = Color(0xFF, 0xB8, 0xAF, 0xA6);
        col::faint = Color(0xFF, 0x3A, 0x36, 0x42);
        col::rule = Color(72, 0xFF, 0x5E, 0x00);
        col::boost = Color(0xFF, 0xFF, 0x5E, 0x00);
        col::gold = Color(0xFF, 0xFF, 0xD0, 0x26);
        col::goldTxt = Color(0xFF, 0xFF, 0xD0, 0x26);
        col::tilt = Color(0xFF, 0x00, 0xD4, 0xB8);
        col::ok = Color(0xFF, 0x2E, 0xE5, 0x8D);
        col::warn = Color(0xFF, 0xFF, 0xB8, 0x1C);
        col::bad = Color(0xFF, 0xFF, 0x6B, 0x7A);
        col::playFg = Color(0xFF, 0x12, 0x07, 0x00);
        col::chip = Color(33, 0x00, 0xD4, 0xB8);
        col::onGold = Color(0xFF, 0x12, 0x07, 0x00);
        col::ink = Color(0xFF, 0x09, 0x09, 0x0B);
    } else {  // Light 1 ("Daylight Rally")
        col::skyTop = Color(0xFF, 0xF7, 0xF6, 0xF3);
        col::skyMid = Color(0xFF, 0xF3, 0xEF, 0xE9);
        col::skyLow = Color(0xFF, 0xFB, 0xE8, 0xD6);
        col::skyHorizon = Color(0xFF, 0xFF, 0xD9, 0xB3);
        col::mesa = Color(150, 0xC9, 0xA8, 0x8F);
        col::panel = Color(0xFF, 0xFF, 0xFF, 0xFF);
        col::panelHi = Color(0xFF, 0xF1, 0xED, 0xE7);
        col::hill = Color(0xFF, 0xE7, 0xE1, 0xD8);
        col::glow = Color(0xFF, 0xFF, 0x98, 0x33);
        col::fg = Color(0xFF, 0x16, 0x15, 0x1B);
        col::dim = Color(0xFF, 0x5A, 0x55, 0x50);
        col::faint = Color(0xFF, 0xD4, 0xCE, 0xC6);
        col::rule = Color(70, 0xE8, 0x52, 0x00);
        col::boost = Color(0xFF, 0xF2, 0x54, 0x00);
        col::gold = Color(0xFF, 0xFF, 0xB8, 0x00);
        col::goldTxt = Color(0xFF, 0x8F, 0x4B, 0x00);
        col::tilt = Color(0xFF, 0x00, 0x6B, 0x5E);
        col::ok = Color(0xFF, 0x0D, 0x6B, 0x3D);
        col::warn = Color(0xFF, 0x8F, 0x4B, 0x00);
        col::bad = Color(0xFF, 0xB8, 0x1D, 0x2D);
        col::playFg = Color(0xFF, 0x12, 0x07, 0x00);
        col::chip = Color(28, 0x00, 0x7E, 0x70);
        col::onGold = Color(0xFF, 0x12, 0x07, 0x00);
        col::ink = Color(0xFF, 0x16, 0x15, 0x1B);
    }
}

static ULONG_PTR s_token = 0;
static PrivateFontCollection* s_private = nullptr;
struct FontPick {
    FontFamily* fam = nullptr;
    int style = FontStyleRegular;
    std::wstring name;
};
static FontPick s_fonts[F_COUNT];
static std::map<long long, std::unique_ptr<Gdiplus::Font>> s_cache;
static std::vector<GraphicsState> s_states;
// Each Push's clip, if it was a PushClip (canvas coordinates: no clip is pushed under a transform while widgets
// test the mouse): what is clipped away can't be hovered or clicked (Settings rows scrolled under the footer).
static std::vector<std::pair<bool, RectF>> s_clips;
static float s_pressX = -1, s_pressY = -1;
static int s_drag = -1;  // focus index of the slider being dragged
// A finger (Input::touch) is a tap until it moves more than kTouchSlop canvas units. Then it is decided once: mostly
// sideways from a slider, that slider follows it; mostly up or down, it scrolls the list it started on and clicks
// nothing when it lifts; else it is a plain drag, as with the mouse.
enum TouchState { T_NONE, T_TAP, T_SLIDER, T_SCROLL, T_DRAG };
static const float kTouchSlop = 12;
static TouchState s_touch = T_NONE;
static int s_touchSlider = -1;  // the slider the finger came down on
static float s_touchX0, s_touchY0, s_touchLastY, s_touchDy;

bool Compact() { return g.winW <= 960 || g.winH <= 540; }

static const float kPi = 3.14159265f;

Color Alpha(const Color& c, float a) {
    int al = (int)(c.GetA() * a + 0.5f);
    return Color((BYTE)std::max(0, std::min(255, al)), c.GetR(), c.GetG(), c.GetB());
}
Color Mix(const Color& a, const Color& b, float t) {
    auto l = [t](int x, int y) { return (BYTE)(x + (y - x) * t + 0.5f); };
    return Color(l(a.GetA(), b.GetA()), l(a.GetR(), b.GetR()), l(a.GetG(), b.GetG()), l(a.GetB(), b.GetB()));
}

std::wstring W(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}

// ---------------------------------------------------------------- fonts

static bool TryFamily(FontCollection* coll, const wchar_t* name, int style, FontPick& out) {
    FontFamily* f = new FontFamily(name, coll);
    if (f->GetLastStatus() != Ok) {
        delete f;
        f = nullptr;
        // Wine's GDI+ lists a private collection's families (GetFamilies) but finds most of them by name only
        // sometimes (seen with Wine 9.0: Barlow Medium found, Barlow Condensed and JetBrains Mono not), which left
        // the launcher with no font and a crash at the first text. Take the listed family itself.
        if (coll) {
            int n = coll->GetFamilyCount(), found = 0;
            std::vector<FontFamily> fams(n > 0 ? n : 0);
            if (n > 0) coll->GetFamilies(n, fams.data(), &found);
            for (int i = 0; i < found && !f; i++) {
                wchar_t got[LF_FACESIZE] = L"";
                if (fams[i].GetFamilyName(got) == Ok && !_wcsicmp(got, name)) {
                    f = fams[i].Clone();
                    if (f && f->GetLastStatus() != Ok) { delete f; f = nullptr; }
                }
            }
        }
        if (!f) return false;
    }
    out.fam = f;
    out.style = style;
    out.name = name;
    return true;
}

bool Init(const std::wstring& fontDir) {
    GdiplusStartupInput in;
    if (GdiplusStartup(&s_token, &in, nullptr) != Ok) return false;
    // Barlow / Barlow Condensed / JetBrains Mono (SIL OFL) when they're bundled in assets/fonts.
    s_private = new PrivateFontCollection();
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((fontDir + L"\\*.ttf").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do s_private->AddFontFile((fontDir + L"\\" + fd.cFileName).c_str());
        while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (getenv("NICECRASH_FONTLOG")) {  // debugging: what the bundled fonts register as
        int n = s_private->GetFamilyCount(), found = 0;
        std::vector<FontFamily> fams(n);
        s_private->GetFamilies(n, fams.data(), &found);
        for (int i = 0; i < found; i++) {
            wchar_t name[LF_FACESIZE];
            fams[i].GetFamilyName(name);
            fprintf(stderr, "font family '%ls': regular %d bold %d italic %d bolditalic %d\n", name,
                   fams[i].IsStyleAvailable(FontStyleRegular), fams[i].IsStyleAvailable(FontStyleBold),
                   fams[i].IsStyleAvailable(FontStyleItalic), fams[i].IsStyleAvailable(FontStyleBoldItalic));
        }
        fflush(stderr);
    }
    struct Cand { const wchar_t* name; int style; bool priv; };
    const int BI = FontStyleBoldItalic, B = FontStyleBold, R = FontStyleRegular, I = FontStyleItalic;
    std::vector<Cand> cands[F_COUNT] = {
        {{L"Barlow Condensed Black", I, true}, {L"Barlow Condensed ExtraBold", I, true}, {L"Barlow Condensed", BI, true},
         {L"Bahnschrift Condensed", BI, false}, {L"Bahnschrift SemiBold SemiConden", I, false},
         {L"Bahnschrift", BI, false}, {L"Arial Narrow", BI, false}, {L"Segoe UI Black", I, false}},
        {{L"Barlow Condensed", B, true}, {L"Bahnschrift SemiBold SemiConden", R, false}, {L"Bahnschrift", B, false},
         {L"Arial Narrow", B, false}, {L"Segoe UI", B, false}},
        {{L"Barlow Medium", R, true}, {L"Barlow", R, true}, {L"Segoe UI", R, false}},
        {{L"Barlow SemiBold", R, true}, {L"Barlow", B, true}, {L"Segoe UI Semibold", R, false}, {L"Segoe UI", B, false}},
        {{L"Barlow", B, true}, {L"Segoe UI", B, false}},
        {{L"JetBrains Mono", R, true}, {L"Cascadia Mono", R, false}, {L"Consolas", R, false}, {L"Courier New", R, false}},
    };
    // Under Wine none of the Windows fonts above exist (no Bahnschrift, Segoe UI or Arial in a Wine prefix): without
    // the bundled ones a family stayed null and the first text drawn crashed. Fall back to GDI+'s generic sans serif,
    // then to any family at all, and log it; with no font whatsoever, fail here (the caller says so) instead.
    const int nPriv = s_private->GetFamilyCount();
    for (int i = 0; i < F_COUNT; i++) {
        for (auto& c : cands[i])
            if (TryFamily(c.priv ? (FontCollection*)s_private : nullptr, c.name, c.style, s_fonts[i])) break;
        if (!s_fonts[i].fam) TryFamily(nullptr, L"Arial", FontStyleRegular, s_fonts[i]);
        if (!s_fonts[i].fam) {
            const FontFamily* g = FontFamily::GenericSansSerif();
            if (g && g->GetLastStatus() == Ok) {
                s_fonts[i].fam = g->Clone();
                s_fonts[i].style = FontStyleRegular;
                s_fonts[i].name = L"(generic sans serif)";
            }
        }
        if (!s_fonts[i].fam) {
            InstalledFontCollection installed;
            FontCollection* colls[2] = {s_private, &installed};
            for (FontCollection* coll : colls) {
                int n = coll->GetFamilyCount(), found = 0;
                if (n <= 0) continue;
                std::vector<FontFamily> fams(n);
                coll->GetFamilies(n, fams.data(), &found);
                if (found > 0) {
                    wchar_t name[LF_FACESIZE] = L"";
                    fams[0].GetFamilyName(name);
                    if (TryFamily(coll == s_private ? coll : nullptr, name, FontStyleRegular, s_fonts[i])) break;
                }
            }
        }
        if (!s_fonts[i].fam) {
            fprintf(stderr, "[ui] no usable font at all (%d bundled families from %ls)\n", nPriv, fontDir.c_str());
            fflush(stderr);
            return false;
        }
        if (cands[i].empty() || s_fonts[i].name != cands[i][0].name) {
            fprintf(stderr, "[ui] font %d: %ls (%d bundled families from %ls)\n", i, s_fonts[i].name.c_str(), nPriv,
                    fontDir.c_str());
            fflush(stderr);
        }
    }
    return true;
}

const wchar_t* FontName(Font f) { return s_fonts[f].name.c_str(); }

void Shutdown() {
    s_cache.clear();
    for (auto& f : s_fonts) { delete f.fam; f.fam = nullptr; }
    delete s_private;
    s_private = nullptr;
    GdiplusShutdown(s_token);
}

static Gdiplus::Font* GetFont(Font f, float size) {
    long long key = (long long)f << 32 | (long long)(size * 8 + 0.5f);
    auto it = s_cache.find(key);
    if (it != s_cache.end()) return it->second.get();
    auto* p = new Gdiplus::Font(s_fonts[f].fam, size, s_fonts[f].style, UnitPixel);
    s_cache[key].reset(p);
    return p;
}

static const StringFormat* Fmt() {
    static StringFormat* fmt = nullptr;
    if (!fmt) {
        fmt = StringFormat::GenericTypographic()->Clone();
        fmt->SetFormatFlags(fmt->GetFormatFlags() | StringFormatFlagsMeasureTrailingSpaces | StringFormatFlagsNoClip);
    }
    return fmt;
}

// Distance from the line top to the top of the glyph cell, so text sits like CSS line boxes.
static float TopPad(Font f, float size) {
    FontFamily* fam = s_fonts[f].fam;
    int st = s_fonts[f].style;
    float em = (float)fam->GetEmHeight(st);
    float asc = fam->GetCellAscent(st) / em, desc = fam->GetCellDescent(st) / em;
    // CSS centres the font's content area in a line of 1.2 em; GDI+ draws the cell from its top.
    return (1.2f - (asc + desc)) * 0.5f * size;
}

// Text measurement is the costliest part of a frame, and the same strings come back every frame: cache the widths
// (canvas units, independent of the window scale since text isn't grid-fitted).
static float Measure(const std::wstring& s, Font f, float size) {
    static std::map<std::pair<long long, std::wstring>, float> cache;
    std::pair<long long, std::wstring> key((long long)f << 32 | (long long)(size * 8 + 0.5f), s);
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    if (cache.size() > 20000) cache.clear();
    RectF r;
    g.g->MeasureString(s.c_str(), (int)s.size(), GetFont(f, size), PointF(0, 0), Fmt(), &r);
    cache[key] = r.Width;
    return r.Width;
}

// Larger text (g.textBoost, launcher.text_size): every size up to 16 canvas units grows by the factor, so hints,
// help lines, labels and values stay readable in a small window, and 15-unit text is never smaller than 13-unit help. Applied once, where a size comes in from the screens.
static float Big(float size) { return g.textBoost > 1 && size <= 16 ? size * g.textBoost : size; }
static float Small(float big) { return g.textBoost > 1 && big <= 16 * g.textBoost ? big / g.textBoost : big; }  // Big's inverse

static float Width(const std::wstring& s, Font f, float size, float tracking) {
    if (s.empty()) return 0;
    if (tracking == 0) return Measure(s, f, size);
    float w = 0;
    for (wchar_t ch : s) w += Measure(std::wstring(1, ch), f, size) + tracking * size;
    return w - tracking * size;
}

float TextWidth(const std::wstring& s, Font f, float size, float tracking) { return Width(s, f, Big(size), tracking); }

static float Draw(const std::wstring& s, Font f, float size, float x, float y, const Color& c, Align a, float tracking) {
    float w = Width(s, f, size, tracking);
    if (a == CENTER) x -= w / 2;
    else if (a == RIGHT) x -= w;
    // Outside the area being repainted (a partial frame): nothing to draw.
    if (!g.g->IsVisible(RectF(x - 4, y - 4, w + 8, size * 1.6f + 8))) return w;
    Gdiplus::Font* font = GetFont(f, size);
    SolidBrush br(c);
    y += TopPad(f, size);
    // Light letters in the heavy display fonts (headings, tile names, the eyebrow labels) blend
    // plainly. Gamma-correct blending, right for the shapes, lifts the soft edge of light text on a dark card: a pale
    // halo that fills the small holes of the bold italic and reads as a glow, most of all at 150% and up. Plain
    // blending leaves the edge where the letter's coverage puts it. Dark letters (PLAY, the gold chips) keep the
    // gamma-correct blending, which keeps their edges thin; body text keeps it too.
    const bool plain = (f == F_DISPLAY || f == F_DISPLAY_CAPS) &&
                       0.2126f * c.GetR() + 0.7152f * c.GetG() + 0.0722f * c.GetB() >= 64.f;
    const CompositingQuality oldQ = g.g->GetCompositingQuality();
    if (plain) g.g->SetCompositingQuality(CompositingQualityHighSpeed);
    if (tracking == 0) {
        g.g->DrawString(s.c_str(), (int)s.size(), font, PointF(x, y), Fmt(), &br);
    } else {
        for (wchar_t ch : s) {
            g.g->DrawString(&ch, 1, font, PointF(x, y), Fmt(), &br);
            x += Measure(std::wstring(1, ch), f, size) + tracking * size;
        }
    }
    if (plain) g.g->SetCompositingQuality(oldQ);
    return w;
}

float Text(const std::wstring& s, Font f, float size, float x, float y, const Color& c, Align a, float tracking) {
    return Draw(s, f, Big(size), x, y, c, a, tracking);
}

float TextWrap(const std::wstring& s, Font f, float size, float x, float y, float w, const Color& c, float lh,
               bool draw) {
    size = Big(size);
    // Greedy word wrap, so the line height is ours (CSS-like) rather than the font's.
    std::vector<std::wstring> lines;
    std::wstring cur;
    size_t i = 0;
    while (i <= s.size()) {
        size_t j = s.find_first_of(L" \n", i);
        if (j == std::wstring::npos) j = s.size();
        std::wstring word = s.substr(i, j - i);
        std::wstring trial = cur.empty() ? word : cur + L" " + word;
        if (!cur.empty() && Width(trial, f, size, 0) > w) {
            lines.push_back(cur);
            cur = word;
        } else {
            cur = trial;
        }
        if (j < s.size() && s[j] == L'\n') { lines.push_back(cur); cur.clear(); }
        i = j + 1;
    }
    if (!cur.empty()) lines.push_back(cur);
    float step = size * lh;
    if (draw)
        for (size_t k = 0; k < lines.size(); k++)
            Draw(lines[k], f, size, x, y + k * step + (step - size * 1.2f) / 2, c, LEFT, 0);
    return lines.size() * step;
}

std::wstring Ellipsize(const std::wstring& s, Font f, float size, float maxW) {
    if (TextWidth(s, f, size) <= maxW) return s;
    size_t lo = 0, hi = s.size();  // drop the fewest leading characters that make it fit
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (TextWidth(L"…" + s.substr(mid), f, size) <= maxW) hi = mid;
        else lo = mid + 1;
    }
    return L"…" + s.substr(lo);
}

float FitSize(const std::wstring& s, Font f, float size, float maxW, float tracking) {
    const float big = Big(size), w = Width(s, f, big, tracking);
    return w > maxW ? Small(big * maxW / w) : size;
}

void TextGradient(const std::wstring& s, Font f, float size, float cx, float y, const Color& top, const Color& bottom,
                  float tracking) {
    GraphicsPath path;
    float w = Width(s, f, size, tracking);
    float x = cx - w / 2;
    y += TopPad(f, size);
    Gdiplus::Font* font = GetFont(f, size);
    for (wchar_t ch : s) {
        path.AddString(&ch, 1, s_fonts[f].fam, s_fonts[f].style, size, PointF(x, y), Fmt());
        RectF r;
        g.g->MeasureString(&ch, 1, font, PointF(0, 0), Fmt(), &r);
        x += r.Width + tracking * size;
    }
    // CSS: linear-gradient(180deg, #fff 0%, gold 120%) over the line box.
    LinearGradientBrush br(PointF(0, y - 2), PointF(0, y + size * 1.2f * 1.2f), top, bottom);
    g.g->FillPath(&br, &path);
}

// ---------------------------------------------------------------- frame

void BeginFrame(Graphics* gr, int w, int h, float t, const Input& in) {
    g.g = gr;
    g.winW = w;
    g.winH = h;
    g.scale = std::min(w / 1280.f, h / 720.f);
    g.ox = (w - 1280 * g.scale) / 2;
    g.oy = (h - 720 * g.scale) / 2;
    g.viewL = -g.ox / g.scale;
    g.viewR = (w - g.ox) / g.scale;
    g.viewT = -g.oy / g.scale;
    g.viewB = (h - g.oy) / g.scale;
    g.time = t;
    g.in = in;
    g.mx = (in.mx - g.ox) / g.scale;
    g.my = (in.my - g.oy) / g.scale;
    g.prevFocusCount = g.focusCount;
    g.focusCount = 0;
    g.hotCursor = 0;
    g.consumed = false;
    if (in.pressed) { s_pressX = g.mx; s_pressY = g.my; }
    if (!in.down && !in.released) s_drag = -1;
    s_touchDy = 0;
    if (in.touch && in.pressed) {
        s_touch = T_TAP;
        s_touchSlider = -1;
        s_touchX0 = g.mx;
        s_touchY0 = s_touchLastY = g.my;
    } else if (in.touch && s_touch == T_TAP && (in.down || in.released)) {
        const float dx = g.mx - s_touchX0, dy = g.my - s_touchY0;
        if (fabsf(dx) > kTouchSlop || fabsf(dy) > kTouchSlop) {
            if (s_touchSlider >= 0 && fabsf(dx) >= fabsf(dy)) {
                s_touch = T_SLIDER;
                s_drag = s_touchSlider;
            } else if (fabsf(dy) > fabsf(dx)) {
                s_touch = T_SCROLL;
                s_pressX = s_pressY = -1;  // lifting it clicks nothing
            } else {
                s_touch = T_DRAG;
            }
        }
    }
    if (s_touch == T_SCROLL) {  // from where the finger came down, so the list follows it exactly
        s_touchDy = s_touchLastY - g.my;
        s_touchLastY = g.my;
    }
    if (in.touchCancel) s_pressX = s_pressY = -1;
    if (!in.down && !in.released) s_touch = T_NONE;
    if (in.up || in.dn || in.left || in.right || in.accept) g.focusVisible = true;
    // The wheel too: a page keeps the shown focus in view, which would scroll it straight back.
    if (in.moved || in.pressed || in.wheel != 0) g.focusVisible = false;
    int n = g.prevFocusCount;
    if (n > 0) {
        if (in.up) g.focus = (g.focus - 1 + n) % n;
        if (in.dn) g.focus = (g.focus + 1) % n;
        if (g.focus >= n) g.focus = n - 1;
    }
    gr->SetSmoothingMode(SmoothingModeAntiAlias);
    gr->SetTextRenderingHint(TextRenderingHintAntiAlias);
    gr->SetPixelOffsetMode(PixelOffsetModeHalf);
    gr->SetCompositingQuality(CompositingQualityHighQuality);
    gr->ResetTransform();
    gr->TranslateTransform(g.ox, g.oy);
    gr->ScaleTransform(g.scale, g.scale);
    s_states.clear();
    s_clips.clear();
}

void EndFrame() {
    if (g.in.released) { s_pressX = s_pressY = -1; }
    g.g = nullptr;
}

// ---------------------------------------------------------------- shapes

static void RoundPath(GraphicsPath& p, float x, float y, float w, float h, float r) {
    r = std::min(r, std::min(w, h) / 2);
    if (r <= 0.01f) { p.AddRectangle(RectF(x, y, w, h)); return; }
    float d = r * 2;
    p.AddArc(x, y, d, d, 180, 90);
    p.AddArc(x + w - d, y, d, d, 270, 90);
    p.AddArc(x + w - d, y + h - d, d, d, 0, 90);
    p.AddArc(x, y + h - d, d, d, 90, 90);
    p.CloseFigure();
}

// Large, mostly opaque fills (panels, cards, bars) blend linearly: GDI+'s gamma-correct blending
// (CompositingQualityHighQuality) costs several milliseconds for each screen-sized panel, and such a fill looks the same
// either way. Faint layers (glows), outlines and text keep the gamma-correct blending (but light display text: Draw).
struct FastFill {
    bool on;
    CompositingQuality old;
    FastFill(float w, float h, BYTE alpha) : on(w * h > 6000 && alpha >= 128) {
        if (!on) return;
        old = g.g->GetCompositingQuality();
        g.g->SetCompositingQuality(CompositingQualityHighSpeed);
    }
    ~FastFill() {
        if (on) g.g->SetCompositingQuality(old);
    }
};

void FillRect(float x, float y, float w, float h, const Color& c) {
    FastFill fast(w, h, c.GetA());
    SolidBrush b(c);
    g.g->FillRectangle(&b, x, y, w, h);
}
void FillRound(float x, float y, float w, float h, float r, const Color& c) {
    if (!g.g->IsVisible(RectF(x - 2, y - 2, w + 4, h + 4))) return;
    GraphicsPath p;
    RoundPath(p, x, y, w, h, r);
    FastFill fast(w, h, c.GetA());
    SolidBrush b(c);
    g.g->FillPath(&b, &p);
}
void StrokeRound(float x, float y, float w, float h, float r, const Color& c, float width) {
    if (!g.g->IsVisible(RectF(x - 2, y - 2, w + 4, h + 4))) return;
    GraphicsPath p;
    RoundPath(p, x + width / 2, y + width / 2, w - width, h - width, r);
    Pen pen(c, width);
    g.g->DrawPath(&pen, &p);
}
void FillRoundGrad(float x, float y, float w, float h, float r, const Color& a, const Color& b, float angle) {
    if (!g.g->IsVisible(RectF(x - 2, y - 2, w + 4, h + 4))) return;
    GraphicsPath p;
    RoundPath(p, x, y, w, h, r);
    LinearGradientBrush br(RectF(x - 1, y - 1, w + 2, h + 2), a, b, angle);
    FastFill fast(w, h, std::min(a.GetA(), b.GetA()));
    g.g->FillPath(&br, &p);
}
void Line(float x0, float y0, float x1, float y1, const Color& c, float width) {
    Pen pen(c, width);
    g.g->DrawLine(&pen, x0, y0, x1, y1);
}
void Circle(float cx, float cy, float r, const Color& c) {
    if (!g.g->IsVisible(RectF(cx - r - 1, cy - r - 1, r * 2 + 2, r * 2 + 2))) return;
    SolidBrush b(c);
    g.g->FillEllipse(&b, cx - r, cy - r, r * 2, r * 2);
}
void Ring(float cx, float cy, float r, const Color& c, float width) {
    Pen pen(c, width);
    g.g->DrawEllipse(&pen, cx - r, cy - r, r * 2, r * 2);
}
void Arc(float cx, float cy, float r, float start, float sweep, const Color& c, float width) {
    Pen pen(c, width);
    pen.SetStartCap(LineCapRound);
    pen.SetEndCap(LineCapRound);
    g.g->DrawArc(&pen, cx - r, cy - r, r * 2, r * 2, start, sweep);
}

static void StarPath(GraphicsPath& p, float cx, float cy, float r) {
    // theme_sheet.html: five points, inner radius 0.42.
    static const float pts[] = {0, -1, 0.247f, -0.34f, 0.951f, -0.309f, 0.399f, 0.13f, 0.588f, 0.809f,
                                0, 0.42f, -0.588f, 0.809f, -0.399f, 0.13f, -0.951f, -0.309f, -0.247f, -0.34f};
    PointF v[10];
    for (int i = 0; i < 10; i++) v[i] = PointF(cx + pts[i * 2] * r, cy + pts[i * 2 + 1] * r);
    p.AddPolygon(v, 10);
}
void Star(float cx, float cy, float r, const Color& c) {
    GraphicsPath p;
    StarPath(p, cx, cy, r);
    SolidBrush b(c);
    g.g->FillPath(&b, &p);
}

void StrokeRoundDash(float x, float y, float w, float h, float r, const Color& c, float width, float dash, float gap) {
    if (!g.g->IsVisible(RectF(x - 2, y - 2, w + 4, h + 4))) return;
    GraphicsPath p;
    RoundPath(p, x + width / 2, y + width / 2, w - width, h - width, r);
    Pen pen(c, width);
    REAL pat[2] = {dash, gap};
    pen.SetDashPattern(pat, 2);
    g.g->DrawPath(&pen, &p);
}
void PushSkew(float cx, float cy, float deg) {
    s_states.push_back(g.g->Save());
    s_clips.push_back({false, RectF()});
    float k = tanf(deg * kPi / 180);
    Matrix m(1, 0, k, 1, -k * cy, 0);  // x' = x + k*(y - cy)
    g.g->MultiplyTransform(&m);
    (void)cx;
}
void PushRotate(float cx, float cy, float deg) {
    s_states.push_back(g.g->Save());
    s_clips.push_back({false, RectF()});
    Matrix m;
    m.RotateAt(deg, PointF(cx, cy));
    g.g->MultiplyTransform(&m);
}
void PushClip(float x, float y, float w, float h) {
    s_states.push_back(g.g->Save());
    s_clips.push_back({true, RectF(x, y, w, h)});
    g.g->IntersectClip(RectF(x, y, w, h));
}
void Pop() {
    if (s_states.empty()) return;
    g.g->Restore(s_states.back());
    s_states.pop_back();
    if (!s_clips.empty()) s_clips.pop_back();
}

GraphicsPath* SvgPath(const char* d) {
    auto* p = new GraphicsPath();
    float cx = 0, cy = 0, sx = 0, sy = 0, lcx = 0, lcy = 0;  // current, subpath start, last control
    char cmd = 0, prev = 0;
    const char* s = d;
    auto num = [&](float& out) -> bool {
        while (*s == ' ' || *s == ',' || *s == '\n' || *s == '\t') s++;
        if (!*s || (isalpha((unsigned char)*s) && *s != 'e')) return false;
        char* e;
        out = strtof(s, &e);
        if (e == s) return false;
        s = e;
        return true;
    };
    for (;;) {
        while (*s == ' ' || *s == ',' || *s == '\n') s++;
        if (!*s) break;
        if (isalpha((unsigned char)*s)) cmd = *s++;
        bool rel = islower((unsigned char)cmd);
        float a, b, c, e, f, h;
        switch (toupper((unsigned char)cmd)) {
        case 'M':
            if (!num(a) || !num(b)) return p;
            if (rel) { a += cx; b += cy; }
            p->StartFigure();
            cx = sx = a; cy = sy = b;
            cmd = rel ? 'l' : 'L';  // further pairs are line-tos
            break;
        case 'L':
            if (!num(a) || !num(b)) return p;
            if (rel) { a += cx; b += cy; }
            p->AddLine(cx, cy, a, b);
            cx = a; cy = b;
            break;
        case 'H':
            if (!num(a)) return p;
            if (rel) a += cx;
            p->AddLine(cx, cy, a, cy);
            cx = a;
            break;
        case 'V':
            if (!num(a)) return p;
            if (rel) a += cy;
            p->AddLine(cx, cy, cx, a);
            cy = a;
            break;
        case 'C':
            if (!num(a) || !num(b) || !num(c) || !num(e) || !num(f) || !num(h)) return p;
            if (rel) { a += cx; b += cy; c += cx; e += cy; f += cx; h += cy; }
            p->AddBezier(cx, cy, a, b, c, e, f, h);
            lcx = c; lcy = e; cx = f; cy = h;
            break;
        case 'S': {
            if (!num(c) || !num(e) || !num(f) || !num(h)) return p;
            if (rel) { c += cx; e += cy; f += cx; h += cy; }
            char pu = (char)toupper((unsigned char)prev);
            a = (pu == 'C' || pu == 'S') ? 2 * cx - lcx : cx;
            b = (pu == 'C' || pu == 'S') ? 2 * cy - lcy : cy;
            p->AddBezier(cx, cy, a, b, c, e, f, h);
            lcx = c; lcy = e; cx = f; cy = h;
            break;
        }
        case 'Z':
            p->CloseFigure();
            cx = sx; cy = sy;
            break;
        default:
            return p;
        }
        prev = cmd;
    }
    return p;
}

// The launcher's 16-unit stroke icons (mockups/launcher_home.html).
struct IconDef { const char* name; const char* path; float circle[3]; float circle2[3]; float rect[5]; };
static const IconDef kIcons[] = {
    // A cog: eight flat teeth round a ring, with the hub as a circle (the old one, a dot with eight rays, read as a sun).
    {"gear", "M7.00 3.51 L6.81 0.90 L9.19 0.90 L9.00 3.51 L10.47 4.12 L12.18 2.14 L13.86 3.82 L11.88 5.53 L12.49 7.00 L15.10 6.81 L15.10 9.19 L12.49 9.00 L11.88 10.47 L13.86 12.18 L12.18 13.86 L10.47 11.88 L9.00 12.49 L9.19 15.10 L6.81 15.10 L7.00 12.49 L5.53 11.88 L3.82 13.86 L2.14 12.18 L4.12 10.47 L3.51 9.00 L0.90 9.19 L0.90 6.81 L3.51 7.00 L4.12 5.53 L2.14 3.82 L3.82 2.14 L5.53 4.12 Z",
     {8, 8, 1.9f}, {}, {}},
    {"pad", "M4.5 8h2M5.5 7v2", {}, {}, {1.5f, 5, 13, 6, 3}},
    {"logs", "M3 2.5h10v11H3zM5.5 5.5h5M5.5 8h5M5.5 10.5h3", {}, {}, {}},
    {"about", "M8 7v4M8 4.8v.1", {8, 8, 6.2f}, {}, {}},
    {"disc", "", {8, 8, 6}, {8, 8, 1.6f}, {}},
    {"display", "M5.5 14h5M8 11.5V14", {}, {}, {1.5f, 2.5f, 13, 9, 1}},
    {"graphics", "M2 13 L6 7 L9 10 L11 8 L14 13 Z", {11, 4.5f, 1.5f}, {}, {}},
    {"audio", "M2.5 6h3l4-3v10l-4-3h-3zM11.5 5.5c1 1.4 1 3.6 0 5", {}, {}, {}},
    {"language", "M2 8h12M8 2c2 2 2 10 0 12M8 2c-2 2-2 10 0 12", {8, 8, 6}, {}, {}},
    {"builds", "M8 2 L14 5 L8 8 L2 5 Z M2 8 L8 11 L14 8 M2 11 L8 14 L14 11", {}, {}, {}},
    {"min", "M3 8h10", {}, {}, {}},
    {"close", "M3.5 3.5l9 9M12.5 3.5l-9 9", {}, {}, {}},
    {"shield", "M8 1.5 L13.5 4 V8 C13.5 11 11 13.5 8 14.5 C5 13.5 2.5 11 2.5 8 V4 Z M5.5 8 L7.3 9.8 L10.5 6.3", {}, {}, {}},
    {"chev", "M4.8 1.6 L11.2 8 L4.8 14.4", {}, {}, {}},
    {"tick", "M2.7 8.7 L6.7 12.7 L13.3 4", {}, {}, {}},
    {"cross", "M4 4l8 8M12 4l-8 8", {}, {}, {}},
    {"folder", "M2 4.7h4l1.3 1.3h6.7v6.7H2z M8 11.3v-4M6 9l2-2 2 2", {}, {}, {}},
    {"back", "M11.2 1.6 L4.8 8 L11.2 14.4", {}, {}, {}},
    {"sun", "M8 1.2v1.3M8 13.5v1.3M1.2 8h1.3M13.5 8h1.3M3.2 3.2l.9.9M11.9 11.9l.9.9M12.8 3.2l-.9.9M4.1 11.9l-.9.9",
     {8, 8, 3.4f}, {}, {}},
    {"moon", "M12.8 10.2C11.9 11.9 10.1 13.1 8 13.1C5 13.1 2.7 10.7 2.7 7.8C2.7 5.3 4.4 3.2 6.8 2.6C5.9 4.1 6.1 6.2 7.4 7.6C8.8 9 10.9 9.5 12.8 10.2Z",
     {}, {}, {}},
};

void Icon(const char* name, float x, float y, float size, const Color& c, float stroke) {
    if (!g.g->IsVisible(RectF(x - 2, y - 2, size + 4, size + 4))) return;
    const IconDef* d = nullptr;
    for (auto& i : kIcons)
        if (!strcmp(i.name, name)) d = &i;
    if (!d) return;
    GraphicsState st = g.g->Save();
    g.g->TranslateTransform(x, y);
    g.g->ScaleTransform(size / 16, size / 16);
    Pen pen(c, stroke);
    pen.SetLineJoin(LineJoinRound);
    pen.SetStartCap(LineCapRound);
    pen.SetEndCap(LineCapRound);
    if (d->path[0]) {
        GraphicsPath* p = SvgPath(d->path);
        g.g->DrawPath(&pen, p);
        delete p;
    }
    for (const float* c3 : {d->circle, d->circle2})
        if (c3[2] > 0) g.g->DrawEllipse(&pen, c3[0] - c3[2], c3[1] - c3[2], c3[2] * 2, c3[2] * 2);
    if (d->rect[2] > 0) {
        GraphicsPath p;
        RoundPath(p, d->rect[0], d->rect[1], d->rect[2], d->rect[3], d->rect[4]);
        g.g->DrawPath(&pen, &p);
    }
    g.g->Restore(st);
}

// ---------------------------------------------------------------- widgets

// Inside every pushed clip (the point is shown, not clipped away).
static bool InClip(float mx, float my) {
    for (const auto& c : s_clips)
        if (c.first && (mx < c.second.X || mx >= c.second.X + c.second.Width || my < c.second.Y ||
                        my >= c.second.Y + c.second.Height))
            return false;
    return true;
}

bool Hover(float x, float y, float w, float h) {
    if (s_touch == T_SCROLL) return false;  // a finger scrolling a list is over nothing
    return InClip(g.mx, g.my) && g.mx >= x && g.mx < x + w && g.my >= y && g.my < y + h;
}

float TouchScroll(float x, float y, float w, float h) {
    if (s_touch != T_SCROLL) return 0;
    return s_touchX0 >= x && s_touchX0 < x + w && s_touchY0 >= y && s_touchY0 < y + h ? s_touchDy : 0;
}

int TakeFocus(float x, float y, float w, float h) {
    int idx = g.focusCount++;
    if (g.in.moved && Hover(x, y, w, h) && s_drag < 0) g.focus = idx;
    if (Hover(x, y, w, h)) g.hotCursor = 1;
    return idx;
}

bool Focused(int idx) { return idx == g.focus; }

bool Clicked(float x, float y, float w, float h) {
    return g.in.released && Hover(x, y, w, h) && InClip(s_pressX, s_pressY) && s_pressX >= x && s_pressX < x + w &&
           s_pressY >= y && s_pressY < y + h;
}

static bool Activated(int idx, float x, float y, float w, float h) {
    if (g.consumed) return false;
    bool a = Clicked(x, y, w, h) || (Focused(idx) && g.in.accept);
    if (a) g.consumed = true;
    return a;
}

void FocusRing(float x, float y, float w, float h, float r) {
    if (!g.focusVisible) return;
    StrokeRound(x - 4, y - 4, w + 8, h + 8, r + 3, col::tilt, 2);
}

bool PlayButton(const std::wstring& label, float x, float y, float w, float h, bool icon, bool arrowAfter) {
    int f = TakeFocus(x, y, w, h);
    bool hov = Hover(x, y, w, h);
    float cx = x + w / 2, cy = y + h / 2;
    if (!g.g->IsVisible(RectF(x - 40, y - 24, w + 80, h + 52))) return Activated(f, x, y, w, h);
    PushSkew(cx, cy, -16);
    // Bold racing drop-shadow plate (offset carbon + blazing orange glow).
    FillRound(x + 6, y + 7, w, h, 4, Alpha(col::ink, s_theme ? 0.25f : 0.85f));
    for (int i = 4; i >= 1; i--) {
        float grow = i * 2.4f;
        FillRound(x - grow, y + 4 - grow * 0.5f, w + grow * 2, h + grow * 2, 5 + grow * 0.5f, Alpha(col::boost, 0.055f));
    }
    GraphicsPath p;
    RoundPath(p, x, y, w, h, 4);
    LinearGradientBrush br(RectF(x, y, w, h), col::boost, col::gold, 6.f);
    Color cols[3] = {col::boost, Color(255, 0xFF, 0x8A, 0x00), col::gold};
    REAL pos[3] = {0, 0.52f, 1};
    br.SetInterpolationColors(cols, pos, 3);
    g.g->FillPath(&br, &p);
    if (hov) {
        SolidBrush hb(Color(34, 255, 255, 255));
        g.g->FillPath(&hb, &p);
    }
    // Crisp dark left speed-cap + top bevel highlight (never touches center text).
    PushClip(x, y, w, h);
    FillRect(x, y, 10, h, col::gold);
    FillRect(x, y, w, 3, Color(140, 255, 255, 255));
    FillRect(x, y + h - 4, w, 4, Color(90, 0, 0, 0));
    Pop();
    StrokeRound(x, y, w, h, 4, Alpha(col::gold, 0.55f), 1.5f);
    if (Focused(f) && g.focusVisible) StrokeRound(x - 5, y - 5, w + 10, h + 10, 7, col::fg, 3);
    Pop();
    float size = h * 34 / 74;
    float tw = TextWidth(label, F_DISPLAY, size, 0.14f);
    float iw = icon ? size * 18 / 34 : 0, gap = icon ? 12 : 0;
    float lx = cx - (tw + iw + gap) / 2 + 3;
    float ty = cy - size * 0.6f;
    auto tri = [&](float tx) {
        PointF v[3] = {PointF(tx + iw * 0.1f, cy - iw * 0.42f), PointF(tx + iw * 0.9f, cy), PointF(tx + iw * 0.1f, cy + iw * 0.42f)};
        SolidBrush b(col::playFg);
        g.g->FillPolygon(&b, v, 3);
    };
    if (icon && !arrowAfter) { tri(lx); lx += iw + gap; }
    Text(label, F_DISPLAY, size, lx, ty, col::playFg, LEFT, 0.14f);
    if (icon && arrowAfter) tri(lx + tw + gap);
    return Activated(f, x, y, w, h);
}

bool Button2(const std::wstring& label, float x, float y, float* wOut, bool enabled) {
    std::wstring up = label;
    for (auto& c : up) c = towupper(c);
    float tw = TextWidth(up, F_DISPLAY, 17, 0.12f);
    float w = tw + 52, h = 44;
    if (wOut) *wOut = w;
    int f = TakeFocus(x, y, w, h);
    bool hov = Hover(x, y, w, h) && enabled;
    PushSkew(x + w / 2, y + h / 2, -14);
    FillRound(x, y, w, h, 4, Alpha(col::panel, 0.7f));
    StrokeRound(x, y, w, h, 4, hov ? col::gold : Alpha(col::fg, enabled ? 0.35f : 0.15f), 2);
    if (Focused(f) && g.focusVisible) StrokeRound(x - 4, y - 4, w + 8, h + 8, 7, col::tilt, 2);
    Pop();
    Text(up, F_DISPLAY, 17, x + 26, y + h / 2 - 17 * 0.6f, enabled ? col::fg : col::dim, LEFT, 0.12f);
    return enabled && Activated(f, x, y, w, h);
}

bool Link(const std::wstring& label, float x, float y, float size, const Color& c, bool chev, float* wOut, Align a) {
    float tw = TextWidth(label, F_BODY_SEMI, size);
    float w = tw + (chev ? 6 + size * 0.6f : 0);
    if (a == RIGHT) x -= w;
    if (wOut) *wOut = w;
    float h = size * 1.4f;
    int f = TakeFocus(x - 2, y - 2, w + 4, h + 4);
    bool hov = Hover(x - 2, y - 2, w + 4, h + 4);
    Color cc = hov ? Mix(c, col::fg, 0.35f) : c;
    Text(label, F_BODY_SEMI, size, x, y + (h - size * 1.2f) / 2, cc);
    if (chev) Icon("chev", x + tw + 6, y + h / 2 - size * 0.3f, size * 0.6f, cc, 2.4f);
    if (Focused(f) && g.focusVisible) {  // the same outline as a button, around the text as drawn (larger text is taller)
        const float top = y + (h - size * 1.2f) / 2, th = Big(size) * 1.25f;
        StrokeRound(x - 6, top - 3, w + 12, th + 6, 5, col::tilt, 2);
    }
    return Activated(f, x - 2, y - 2, w + 4, h + 4);
}

bool NavLink(const std::wstring& label, const char* icon, float x, float y, float* wOut, float size) {
    const float k = size / 15;  // icon and box grow with the text
    float tw = TextWidth(label, F_BODY_SEMI, size);
    float w = (16 + 8) * k + tw, h = 22 * k;
    if (wOut) *wOut = w;
    int f = TakeFocus(x - 4, y - 4, w + 8, h + 8);
    bool hov = Hover(x - 4, y - 4, w + 8, h + 8);
    Icon(icon, x, y + 3 * k, 16 * k, col::goldTxt, 1.8f);
    Text(label, F_BODY_SEMI, size, x + 24 * k, y + 2 * k, hov ? col::fg : Alpha(col::fg, 0.85f));
    if (Focused(f) && g.focusVisible) Line(x, y + h + 3, x + w, y + h + 3, col::goldTxt, 2);
    return Activated(f, x - 4, y - 4, w + 8, h + 8);
}

float BadgeWidth(const std::wstring& label, bool tick) {
    return TextWidth(label, F_DISPLAY_CAPS, 11, 0.12f) + (tick ? 15 : 0) + 14;
}

void Badge(const std::wstring& label, float x, float y, const Color& c, bool tick) {
    float w = BadgeWidth(label, tick), h = 20;
    FillRound(x, y, w, h, 3, Alpha(c, 0.14f));
    StrokeRound(x, y, w, h, 3, Alpha(c, 0.45f), 1);
    float tx = x + 7;
    if (tick) { Icon("tick", tx - 1, y + 5, 10, c, 3); tx += 15; }
    Text(label, F_DISPLAY_CAPS, 11, tx, y + 3, c, LEFT, 0.12f);
}

void Key(const std::wstring& label, float x, float y, float* wOut) {
    float tw = TextWidth(label, F_DISPLAY_CAPS, 12, 0.06f);
    float w = std::max(24.f, tw + 12);
    FillRound(x, y, w, 22, 4, col::chip);
    StrokeRound(x, y, w, 22, 4, col::rule, 1);
    if (label == L"\u2191" || label == L"\u2193") {  // drawn: the bundled fonts have no arrows
        float cx = x + w / 2, tip = label[0] == 0x2191 ? y + 6 : y + 16, tail = label[0] == 0x2191 ? y + 16 : y + 6;
        float back = tip + (tail - tip) * 0.4f;
        Line(cx, tail, cx, tip, col::fg, 1.6f);
        Line(cx - 4, back, cx, tip, col::fg, 1.6f);
        Line(cx + 4, back, cx, tip, col::fg, 1.6f);
    } else {
        Text(label, F_DISPLAY_CAPS, 12, x + w / 2, y + 4, col::fg, CENTER, 0.06f);
    }
    if (wOut) *wOut = w;
}

void KeyMorph(const std::wstring& now, const std::wstring& was, float blend, float x, float y, float* wOut) {
    const float tn = TextWidth(now, F_DISPLAY_CAPS, 12, 0.06f), tw = TextWidth(was, F_DISPLAY_CAPS, 12, 0.06f);
    const float w = std::max(24.f, std::max(tn, tw) + 12);
    FillRound(x, y, w, 22, 4, col::chip);
    StrokeRound(x, y, w, 22, 4, col::rule, 1);
    blend = std::max(0.f, std::min(1.f, blend));
    if (blend < 1) Text(was, F_DISPLAY_CAPS, 12, x + w / 2, y + 4 - 3 * blend, Alpha(col::fg, 1 - blend), CENTER, 0.06f);
    Text(now, F_DISPLAY_CAPS, 12, x + w / 2, y + 4 + 3 * (1 - blend), Alpha(col::fg, blend), CENTER, 0.06f);
    if (wOut) *wOut = w;
}

void Eyebrow(const std::wstring& label, float x, float y, const Color& c) {
    PushSkew(x + 17, y + 6, -30);
    FillRect(x, y + 5, 34, 3, col::boost);
    Pop();
    std::wstring up = label;
    for (auto& ch : up) ch = towupper(ch);
    Text(up, F_DISPLAY_CAPS, 13, x + 46, y - 1, c, LEFT, 0.24f);
}

void Meter(float x, float y, float w, float h, float frac) {
    FillRound(x, y, w, h, h / 2, col::faint);
    if (frac > 0) FillRoundGrad(x, y, std::max(h, w * std::min(1.f, frac)), h, h / 2, col::boost, col::gold, 0);
}

static bool StepValue(int idx, int* sel, int n, bool wrap) {
    if (!Focused(idx) || g.consumed) return false;
    int d = (g.in.right ? 1 : 0) - (g.in.left ? 1 : 0);
    if (!d) return false;
    // Taken even at the first or last choice: Left/Right on a row without a value switch settings pages.
    g.consumed = true;
    int v = *sel + d;
    if (wrap) v = (v + n) % n;
    v = std::max(0, std::min(n - 1, v));
    if (v == *sel) return false;
    *sel = v;
    return true;
}

bool Seg(const std::vector<std::wstring>& labels, int* sel, float x, float y, int idx, float h, float maxW) {
    std::vector<float> ws;
    float total = 0;
    for (auto& l : labels) { ws.push_back(TextWidth(l, F_BODY_SEMI, 14) + 32); total += ws.back(); }
    if (maxW > 0 && total > maxW) {
        for (auto& w : ws) w -= (total - maxW) / ws.size();
        total = maxW;
    }
    FillRound(x, y, total, h, 4, Alpha(col::hill, 0.5f));
    bool changed = StepValue(idx, sel, (int)labels.size(), false);
    float bx = x;
    for (size_t i = 0; i < labels.size(); i++) {
        bool on = (int)i == *sel;
        if (on) {
            PushClip(bx, y, ws[i], h);
            FillRound(x, y, total, h, 4, col::gold);
            Pop();
        } else if (Hover(bx, y, ws[i], h)) {
            FillRect(bx, y, ws[i], h, Alpha(col::panelHi, 0.8f));
        }
        if (i) Line(bx, y, bx, y + h, col::faint, 1);
        Text(labels[i], F_BODY_SEMI, 14, bx + ws[i] / 2, y + h / 2 - 14 * 0.6f, on ? col::onGold : col::dim, CENTER);
        if (Clicked(bx, y, ws[i], h) && !g.consumed) {
            if (*sel != (int)i) changed = true;
            *sel = (int)i;
            g.consumed = true;
        }
        bx += ws[i];
    }
    StrokeRound(x, y, total, h, 4, col::faint, 1);
    if (Focused(idx) && g.focusVisible) StrokeRound(x - 3, y - 3, total + 6, h + 6, 6, col::tilt, 2);
    return changed;
}

bool Toggle(bool* on, float x, float y, int idx) {
    bool changed = false;
    if ((Clicked(x, y, 90, 24) || (Focused(idx) && (g.in.accept || g.in.left || g.in.right))) && !g.consumed) {
        bool nv = g.in.left ? false : g.in.right ? true : !*on;
        if (nv != *on) { *on = nv; changed = true; }
        g.consumed = true;
    }
    FillRound(x, y, 46, 24, 12, *on ? col::boost : col::faint);
    Circle(*on ? x + 34 : x + 12, y + 12, 9, *on ? Color(255, 255, 255, 255) : col::dim);
    Text(*on ? L"On" : L"Off", F_BODY_SEMI, 14, x + 56, y + 3, *on ? col::fg : col::dim);
    if (Focused(idx) && g.focusVisible) StrokeRound(x - 3, y - 3, 52, 30, 15, col::tilt, 2);
    return changed;
}

bool Slider(int* v, int lo, int hi, int step, float x, float y, float w, int idx, const wchar_t* unit) {
    float tw = w - 56, ty = y + 13;
    int old = *v;
    // A finger takes it only when it moves sideways (BeginFrame) or lifts without moving (a tap sets that value):
    // coming down on a slider while scrolling the page must not move it.
    if (g.in.pressed && Hover(x - 10, y, tw + 20, 34)) {
        if (g.in.touch) s_touchSlider = idx;
        else s_drag = idx;
    }
    if (g.in.touch && g.in.released && s_touch == T_TAP && s_touchSlider == idx) s_drag = idx;
    // While held, and on the release too: a quick click or a tap can press and let go within one frame.
    if (s_drag == idx && (g.in.down || g.in.released)) {
        float t = std::max(0.f, std::min(1.f, (g.mx - x) / tw));
        int nv = lo + (int)floorf(t * (hi - lo) / step + 0.5f) * step;
        *v = std::max(lo, std::min(hi, nv));
    }
    if (Focused(idx) && !g.consumed && (g.in.left || g.in.right)) {
        *v = std::max(lo, std::min(hi, *v + (g.in.right ? step : -step)));
        g.consumed = true;
    }
    float t = std::max(0.f, std::min(1.f, (float)(*v - lo) / (hi - lo)));  // settings.ini may hold any number
    FillRound(x, ty, tw, 8, 4, col::faint);
    if (t > 0) FillRoundGrad(x, ty, std::max(8.f, tw * t), 8, 4, col::boost, col::gold, 0);
    float kx = x + tw * t, ky = ty + 4;
    GraphicsState st = g.g->Save();
    g.g->TranslateTransform(kx, ky);
    g.g->RotateTransform(45);
    FillRound(-12, -12, 24, 24, 5, Alpha(col::gold, 0.5f));
    FillRound(-9, -9, 18, 18, 3, Color(255, 255, 255, 255));
    if (s_theme) StrokeRound(-9, -9, 18, 18, 3, col::boost, 1.5f);
    g.g->Restore(st);
    wchar_t buf[32];
    swprintf(buf, 32, L"%d%ls", *v, unit ? unit : L"");
    Text(buf, F_BODY_SEMI, 15, x + w, y + 8, col::fg, RIGHT);
    if (Focused(idx) && g.focusVisible) StrokeRound(x - 14, y - 2, w + 20, 38, 6, col::tilt, 2);
    return *v != old;
}

bool Picker(const std::vector<std::wstring>& labels, int* sel, float x, float y, float w, int idx) {
    float h = 36;
    bool changed = false;
    int n = (int)labels.size();
    if (Clicked(x, y, w, h) && !g.consumed && n > 0) {
        int d = g.mx < x + w / 2 ? -1 : 1;
        int nv = (*sel + d + n) % n;
        changed = nv != *sel;
        *sel = nv;
        g.consumed = true;
    }
    if (n > 0) changed |= StepValue(idx, sel, n, true);
    if (Focused(idx) && g.in.accept && !g.consumed && n > 0) {
        *sel = (*sel + 1) % n;
        changed = n > 1;
        g.consumed = true;
    }
    FillRound(x, y, w, h, 4, Alpha(col::hill, 0.6f));
    StrokeRound(x, y, w, h, 4, Hover(x, y, w, h) ? Alpha(col::gold, 0.6f) : col::faint, 1);
    SolidBrush gb(n > 1 ? col::goldTxt : col::faint);
    PointF l[3] = {PointF(x + 17, y + 13), PointF(x + 11, y + 18), PointF(x + 17, y + 23)};
    PointF r[3] = {PointF(x + w - 17, y + 13), PointF(x + w - 11, y + 18), PointF(x + w - 17, y + 23)};
    g.g->FillPolygon(&gb, l, 3);
    g.g->FillPolygon(&gb, r, 3);
    std::wstring s = n ? labels[std::max(0, std::min(n - 1, *sel))] : L"(none)";
    float size = FitSize(s, F_BODY_SEMI, 15, w - 56);
    Text(s, F_BODY_SEMI, size, x + w / 2, y + h / 2 - size * 0.6f, col::fg, CENTER);
    if (Focused(idx) && g.focusVisible) StrokeRound(x - 3, y - 3, w + 6, h + 6, 6, col::tilt, 2);
    return changed;
}

bool Checkbox(bool* on, const std::wstring& label, float x, float y, int idx) {
    float tw = TextWidth(label, F_BODY_SEMI, 16);
    bool changed = false;
    if ((Clicked(x, y - 2, 34 + tw, 28) || (Focused(idx) && g.in.accept)) && !g.consumed) {
        *on = !*on;
        changed = true;
        g.consumed = true;
    }
    if (*on) {
        FillRound(x, y, 24, 24, 5, col::gold);
        Icon("tick", x + 3, y + 3, 18, col::onGold, 2.6f);
    } else {
        FillRound(x, y, 24, 24, 5, Alpha(col::hill, 0.6f));
        StrokeRound(x, y, 24, 24, 5, Hover(x, y - 2, 34 + tw, 28) ? col::gold : col::dim, 2);
    }
    Text(label, F_BODY_SEMI, 16, x + 36, y + 2, col::fg);
    if (Focused(idx) && g.focusVisible) StrokeRound(x - 4, y - 4, 32, 32, 7, col::tilt, 2);
    return changed;
}

// ---------------------------------------------------------------- art

// Design v11 pines (mockups/launcher_home.html #pines), in hills coordinates.
static const char* kPines =
    "M1132.0 84.0 L1139.6 97.6 L1136.7 97.6 L1144.6 110.8 L1140.4 110.8 L1148.8 120.8 L1133.7 120.8 L1133.7 128.0 L1130.3 128.0 L1130.3 120.8 L1115.2 120.8 L1123.6 110.8 L1119.4 110.8 L1127.3 97.6 L1124.4 97.6 Z "
    "M1158.0 96.0 L1163.7 106.2 L1161.5 106.2 L1167.5 116.1 L1164.3 116.1 L1170.6 123.6 L1159.3 123.6 L1159.3 130.0 L1156.7 130.0 L1156.7 123.6 L1145.4 123.6 L1151.7 116.1 L1148.5 116.1 L1154.5 106.2 L1152.3 106.2 Z "
    "M1214.0 82.0 L1222.7 97.6 L1219.4 97.6 L1228.5 112.8 L1223.7 112.8 L1233.3 124.3 L1215.9 124.3 L1215.9 132.0 L1212.1 132.0 L1212.1 124.3 L1194.7 124.3 L1204.3 112.8 L1199.5 112.8 L1208.6 97.6 L1205.3 97.6 Z "
    "M1246.0 93.0 L1252.4 104.6 L1250.0 104.6 L1256.7 115.8 L1253.1 115.8 L1260.3 124.3 L1247.4 124.3 L1247.4 131.0 L1244.6 131.0 L1244.6 124.3 L1231.7 124.3 L1238.9 115.8 L1235.3 115.8 L1242.0 104.6 L1239.6 104.6 Z "
    "M392.0 92.0 L398.4 103.6 L396.0 103.6 L402.7 114.8 L399.1 114.8 L406.3 123.3 L393.4 123.3 L393.4 130.0 L390.6 130.0 L390.6 123.3 L377.7 123.3 L384.9 114.8 L381.3 114.8 L388.0 103.6 L385.6 103.6 Z "
    "M414.0 99.0 L418.9 107.8 L417.1 107.8 L422.2 116.4 L419.5 116.4 L424.9 122.9 L415.1 122.9 L415.1 129.0 L412.9 129.0 L412.9 122.9 L403.1 122.9 L408.5 116.4 L405.8 116.4 L410.9 107.8 L409.1 107.8 Z ";

static void StillLayer(float L, float R, float Wd, float top, float bottom);
static void Tread(float L, float R, float Wd);

void Backdrop(const std::function<void(float, float)>& mid) {
    float L = g.viewL - 2, R = g.viewR + 2, Wd = R - L;
    float top = -g.oy / g.scale - 2, bottom = (g.winH - g.oy) / g.scale + 2;
    // The still layer (sky, glow, far range with the foothill and pines) is drawn once per window size into a
    // cached bitmap (design 3.2 cost rule); each frame blits it, then draws the truck, the front hill and the rest.
    static Bitmap* stillBmp = nullptr;
    static CachedBitmap* still = nullptr;
    static int stillW = 0, stillH = 0, stillTheme = -1;
    if (!still || stillW != g.winW || stillH != g.winH || stillTheme != s_theme) {
        delete still;
        delete stillBmp;
        stillW = g.winW;
        stillH = g.winH;
        stillTheme = s_theme;
        stillBmp = new Bitmap(stillW, stillH, PixelFormat32bppPARGB);
        Graphics bg(stillBmp);
        bg.SetSmoothingMode(SmoothingModeAntiAlias);
        bg.SetPixelOffsetMode(PixelOffsetModeHalf);
        bg.SetCompositingQuality(CompositingQualityHighQuality);
        bg.TranslateTransform(g.ox, g.oy);
        bg.ScaleTransform(g.scale, g.scale);
        Graphics* keep = g.g;
        g.g = &bg;
        StillLayer(L, R, Wd, top, bottom);
        g.g = keep;
        still = new CachedBitmap(stillBmp, g.g);
    }
    {
        // Copy only the part being repainted (a partial frame clips to the moving areas), straight, with no blending.
        GraphicsState s = g.g->Save();
        g.g->ResetTransform();
        g.g->SetCompositingMode(CompositingModeSourceCopy);
        g.g->SetInterpolationMode(InterpolationModeNearestNeighbor);
        g.g->SetPixelOffsetMode(PixelOffsetModeNone);
        Region clip;
        g.g->GetClip(&clip);
        Matrix id;
        int n = clip.GetRegionScansCount(&id);
        std::vector<Rect> rects(std::max(1, n));
        INT got = n;
        if (n > 0 && n <= 64 && clip.GetRegionScans(&id, rects.data(), &got) == Ok) {
            for (int i = 0; i < got; i++) {
                Rect r = rects[i];
                r.Intersect(Rect(0, 0, stillW, stillH));
                if (r.Width > 0 && r.Height > 0) g.g->DrawImage(stillBmp, r, r.X, r.Y, r.Width, r.Height, UnitPixel);
            }
        } else {
            g.g->DrawImage(stillBmp, Rect(0, 0, stillW, stillH), 0, 0, stillW, stillH, UnitPixel);
        }
        g.g->Restore(s);
    }
    {
        static GraphicsPath* nearHills = SvgPath("M0 214 C 180 180, 320 236, 520 204 S 880 168, 1060 206 S 1220 196, "
                                                 "1280 188 L1280 270 L0 270 Z");
        if (mid) mid(L, Wd / 1280);  // canvas transform; hills x maps to L + x * sx, y to 460 + y
        GraphicsState st = g.g->Save();
        g.g->TranslateTransform(L, 460);
        g.g->ScaleTransform(Wd / 1280, 1);
        SolidBrush f2(col::hill);
        g.g->FillPath(&f2, nearHills);
        g.g->Restore(st);
        if (bottom > 720) FillRect(L, 719, Wd, bottom - 719, col::hill);
    }
    Tread(L, R, Wd);
}

static void StillLayer(float L, float R, float Wd, float top, float bottom) {
    // Sky: carbon at the top, warming to orange at the horizon (four stops, no ellipse, so no banding).
    FillRect(L, top, Wd, bottom - top, col::skyMid);
    LinearGradientBrush sky(PointF(0, std::min(0.f, top)), PointF(0, 620), col::skyTop, col::skyHorizon);
    Color skyCols[4] = {
        col::skyTop,
        col::skyMid,
        col::skyLow,
        col::skyHorizon,
    };
    REAL skyPos[4] = {0.f, 0.50f, 0.80f, 1.f};
    sky.SetInterpolationColors(skyCols, skyPos, 4);
    {
        FastFill fast(Wd, 622 - top, 255);  // opaque and the whole window wide: half of this layer's time otherwise
        g.g->FillRectangle(&sky, L, top, Wd, 622 - top);
    }
    // Bold diagonal motorsport livery bands behind the right hero showcase.
    {
        PushSkew(980, 360, -24);
        FillRect(840, -80, 56, 760, Alpha(col::boost, s_theme ? 0.11f : 0.06f));
        FillRect(916, -80, 18, 760, Alpha(col::gold, s_theme ? 0.16f : 0.055f));
        FillRect(952, -80, 108, 760, Alpha(s_theme ? col::ink : col::fg, s_theme ? 0.06f : 0.025f));
        Pop();
    }
    // Carbon subtle horizon ticks.
    {
        Pen stripe(Alpha(col::boost, s_theme ? 0.16f : 0.06f), 1.5f);
        g.g->DrawLine(&stripe, L, 456.f, R, 456.f);
    }
    // Ridgeline mesas + pines.
    {
        static Region* range = nullptr;
        if (!range) {
            GraphicsPath* farHills = SvgPath("M0 170 L120 120 L210 150 L330 88 L430 140 L520 110 L640 160 L760 96 L860 132 "
                                             "L980 70 L1090 128 L1180 100 L1280 140 L1280 270 L0 270 Z");
            GraphicsPath* foothill = SvgPath("M0 128 C 120 116, 220 136, 340 122 S 560 106, 700 120 C 800 128, 880 128, 960 118 "
                                             "C 1000 116, 1050 108, 1080 92 C 1086 89, 1094 90, 1100 96 C 1118 114, 1200 130, "
                                             "1280 126 L1280 270 L0 270 Z");
            GraphicsPath* pines = SvgPath(kPines);
            range = new Region(farHills);
            range->Union(foothill);
            range->Union(pines);
            delete farHills;
            delete foothill;
            delete pines;
        }
        GraphicsState st = g.g->Save();
        g.g->TranslateTransform(L, 460);
        g.g->ScaleTransform(Wd / 1280, 1);
        SolidBrush f1(col::mesa);
        g.g->FillRegion(&f1, range);
        g.g->Restore(st);
    }
    (void)bottom;
}

// Bold orange & hazard-yellow rally rumble strip along the bottom edge (of the window: g.viewB).
static void Tread(float L, float R, float Wd) {
    const float b = g.viewB, t = b - 12;
    PushClip(L, t, Wd, 12);
    FillRect(L, t, Wd, 12, col::ink);
    SolidBrush bo(col::boost), bg(col::gold);
    int idx = 0;
    for (float x = L - 24; x < R + 24; x += 22.f, idx++) {
        if (idx % 2 == 0) continue;
        PointF v[4] = {PointF(x + 7.f, t), PointF(x + 20.f, t), PointF(x + 13.f, b), PointF(x, b)};
        g.g->FillPolygon(idx % 4 == 1 ? &bo : &bg, v, 4);
    }
    Pop();
}

// The emblem truck ("Baja Trophy"): a desert stadium pickup with open bed, roll bar, spare tire,
// roof rally lights, front skid plate, knobby lugged tires & turbo exhaust flames.
static void KnobbyTirePath(GraphicsPath& p, float cx, float cy, float rOuter, float rInner, int lugs) {
    int total = lugs * 4;
    std::vector<PointF> v;
    v.reserve(total);
    for (int i = 0; i < lugs; i++) {
        float a0 = (i * 2 * kPi) / lugs;
        float step = (2 * kPi) / lugs;
        float r0 = rOuter, r1 = rInner;
        v.push_back(PointF(cx + cosf(a0 + step * 0.08f) * r0, cy + sinf(a0 + step * 0.08f) * r0));
        v.push_back(PointF(cx + cosf(a0 + step * 0.50f) * r0, cy + sinf(a0 + step * 0.50f) * r0));
        v.push_back(PointF(cx + cosf(a0 + step * 0.60f) * r1, cy + sinf(a0 + step * 0.60f) * r1));
        v.push_back(PointF(cx + cosf(a0 + step * 0.96f) * r1, cy + sinf(a0 + step * 0.96f) * r1));
    }
    p.AddPolygon(v.data(), (int)v.size());
}

void Truck(float x, float y, float w, float h) {
    // symbol #truck, viewBox "90 160 230 140", rotate(-10 205 250).
    GraphicsState st = g.g->Save();
    g.g->TranslateTransform(x, y);
    g.g->ScaleTransform(w / 230, h / 140);
    g.g->TranslateTransform(-90, -160);
    g.g->TranslateTransform(205, 250);
    g.g->RotateTransform(-10);
    g.g->TranslateTransform(-205, -250);

    const Color tDark(0xFF, 0x09, 0x09, 0x0B), tWhite(0xFF, 0xFF, 0xF9, 0xF2);
    SolidBrush hill(tDark), fgBr(tWhite), tiltBr(col::tilt), boostBr(col::boost), goldBr(col::gold);
    Pen fgPen(tWhite, 4.5f);
    fgPen.SetLineJoin(LineJoinRound);
    fgPen.SetStartCap(LineCapRound);
    fgPen.SetEndCap(LineCapRound);

    // 1. Twin Turbo Boost exhaust flame blasting out behind the tailgate!
    {
        GraphicsPath* flameOut = SvgPath("M102 238 L66 232 L78 240 L54 244 L76 250 L68 256 L102 252 Z");
        g.g->FillPath(&boostBr, flameOut);
        delete flameOut;
        GraphicsPath* flameMid = SvgPath("M101 241 L78 238 L86 244 L70 246 L86 249 L81 252 L101 249 Z");
        g.g->FillPath(&goldBr, flameMid);
        delete flameMid;
        GraphicsPath* flameCore = SvgPath("M100 243 L86 244 L100 247 Z");
        g.g->FillPath(&fgBr, flameCore);
        delete flameCore;
    }

    // 2. Spare tire angled inside the open pickup bed (behind body cutout).
    {
        GraphicsState sp = g.g->Save();
        g.g->TranslateTransform(132, 206);
        g.g->RotateTransform(-26);
        FillRound(-19, -8, 38, 16, 4, tDark);
        StrokeRound(-19, -8, 38, 16, 4, tWhite, 2.8f);
        Line(-10, -7, -10, 7, col::gold, 2.5f);
        Line(0, -7, 0, 7, col::gold, 2.5f);
        Line(10, -7, 10, 7, col::gold, 2.5f);
        g.g->Restore(sp);
    }

    // 3. Tubular bed roll bar rising from bed to cab roof.
    {
        Pen cageDark(tDark, 8.2f), cageFg(tWhite, 3.2f);
        cageDark.SetLineJoin(LineJoinRound); cageDark.SetStartCap(LineCapRound); cageDark.SetEndCap(LineCapRound);
        cageFg.SetLineJoin(LineJoinRound); cageFg.SetStartCap(LineCapRound); cageFg.SetEndCap(LineCapRound);
        PointF barPts[3] = {PointF(108, 210), PointF(158, 178), PointF(182, 178)};
        g.g->DrawLines(&cageDark, barPts, 3);
        g.g->DrawLines(&cageFg, barPts, 3);
        g.g->DrawLine(&cageDark, 156.f, 179.f, 164.f, 212.f);
        g.g->DrawLine(&cageFg, 156.f, 179.f, 164.f, 212.f);
    }

    // 4. Lifted coil-over suspension struts connecting chassis to hubs.
    {
        Pen strut(col::boost, 5.f);
        strut.SetStartCap(LineCapRound); strut.SetEndCap(LineCapRound);
        g.g->DrawLine(&strut, 140.f, 232.f, 140.f, 258.f);
        g.g->DrawLine(&strut, 274.f, 232.f, 274.f, 258.f);
        Pen coil(col::gold, 2.2f);
        for (float cx : {140.f, 274.f})
            for (float yy = 236.f; yy <= 246.f; yy += 4.f)
                g.g->DrawLine(&coil, cx - 5.f, yy, cx + 5.f, yy + 1.5f);
    }

    // 5. Desert Trophy Pickup body (open rear bed, tall cab, muscular raised hood, flared arches).
    GraphicsPath* body = SvgPath(
        "M98 242 L100 212 L166 208 L184 176 L236 175 L260 203 L302 206 L315 220 L312 246 "
        "L296 246 L290 229 L258 229 L250 246 L166 246 L158 229 L126 229 L118 246 Z");
    g.g->FillPath(&hill, body);
    g.g->DrawPath(&fgPen, body);
    delete body;

    // 6. Angled front bash/skid plate & rear mudflap.
    {
        GraphicsPath* skid = SvgPath("M298 244 L318 232 L320 239 L302 251 Z");
        g.g->FillPath(&fgBr, skid);
        delete skid;
        Pen bumper(col::boost, 4.f);
        bumper.SetStartCap(LineCapRound);
        g.g->DrawLine(&bumper, 309.f, 239.f, 320.f, 224.f);
    }

    // 7. Roof rally light pod (two bright gold lamps).
    {
        FillRound(218, 166, 18, 9, 3, tDark);
        StrokeRound(218, 166, 18, 9, 3, tWhite, 2.2f);
        Circle(235, 170.5f, 4.2f, col::gold);
        Circle(236, 170.f, 2.f, tWhite);
    }

    // 8. Blazing headlight wedge + hood scoop.
    {
        GraphicsPath* hl = SvgPath("M302 212 L314 218 L312 225 L300 221 Z");
        g.g->FillPath(&goldBr, hl);
        delete hl;
        GraphicsPath* scoop = SvgPath("M264 202 L274 196 L289 203 Z");
        g.g->FillPath(&hill, scoop);
        Pen scPen(tWhite, 2.4f);
        scPen.SetLineJoin(LineJoinRound);
        g.g->DrawPath(&scPen, scoop);
        delete scoop;
    }

    // 9. Trophy livery: blazing orange stripe kicking up into a rear speed chevron + gold pin.
    {
        GraphicsPath* stripe = SvgPath("M104 226 L160 222 L170 212 L182 212 L172 224 L250 224 L252 232 L104 235 Z");
        g.g->FillPath(&boostBr, stripe);
        delete stripe;
        Pen pin(col::gold, 2.8f);
        g.g->DrawLine(&pin, 108.f, 222.f, 158.f, 218.f);
        g.g->DrawLine(&pin, 182.f, 220.f, 294.f, 220.f);
    }

    // 10. Split side window + raked windshield + crisp glass glare.
    {
        GraphicsPath* winSide = SvgPath("M188 184 L219 183 L221 206 L176 207 Z");
        g.g->FillPath(&tiltBr, winSide);
        delete winSide;
        GraphicsPath* winFront = SvgPath("M226 183 L234 183 L251 204 L228 205 Z");
        g.g->FillPath(&tiltBr, winFront);
        delete winFront;
        Pen glare(Alpha(tWhite, 0.65f), 2.8f);
        glare.SetStartCap(LineCapRound);
        g.g->DrawLine(&glare, 195.f, 189.f, 186.f, 202.f);
        g.g->DrawLine(&glare, 232.f, 188.f, 242.f, 200.f);
    }

    // 11. Chunky knobby trophy tires + 5-spoke Hazard Yellow deep-dish alloy rims.
    for (float cx : {140.f, 274.f}) {
        const float cy = 261.f;
        GraphicsPath tire;
        KnobbyTirePath(tire, cx, cy, 34.f, 29.5f, 12);
        g.g->FillPath(&hill, &tire);
        Pen tirePen(tWhite, 3.2f);
        tirePen.SetLineJoin(LineJoinRound);
        g.g->DrawPath(&tirePen, &tire);

        Circle(cx, cy, 20.5f, Color(255, 0x16, 0x15, 0x1B));
        Ring(cx, cy, 19.f, col::gold, 3.8f);
        Pen spoke(col::gold, 4.6f);
        spoke.SetStartCap(LineCapRound);
        for (int k = 0; k < 5; k++) {
            float a = k * 2 * kPi / 5.f - kPi / 2.f;
            g.g->DrawLine(&spoke, cx + cosf(a) * 5.f, cy + sinf(a) * 5.f, cx + cosf(a) * 18.f, cy + sinf(a) * 18.f);
        }
        Circle(cx, cy, 6.f, col::fg);
        Circle(cx, cy, 2.8f, col::boost);
    }
    g.g->Restore(st);
}

// Adds s to path with its baseline at y and `spacing` px between letters; returns the advance width.
static float AddTextPath(GraphicsPath& path, const std::wstring& s, Font f, float size, float x, float baseline,
                         float spacing) {
    FontFamily* fam = s_fonts[f].fam;
    int st = s_fonts[f].style;
    float top = baseline - size * fam->GetCellAscent(st) / fam->GetEmHeight(st);
    Gdiplus::Font* font = GetFont(f, size);
    float x0 = x;
    path.SetFillMode(FillModeWinding);  // overlapping glyph contours (synthesised bold) must not punch holes
    for (wchar_t ch : s) {
        path.AddString(&ch, 1, fam, st, size, PointF(x, top), Fmt());
        RectF r;
        g.g->MeasureString(&ch, 1, font, PointF(0, 0), Fmt(), &r);
        x += r.Width + spacing;
    }
    return x - x0 - spacing;
}

void Wordmark(float x, float y, float w) {
    if (!g.g->IsVisible(RectF(x - 10, y - 10, w + 20, w * 120 / 440 + 20))) return;  // letter outlines are costly
    // Design "C · Speed stack" (user's pick, 2026-11-15), drawn in a 440x120 box scaled to width w.
    GraphicsState st = g.g->Save();
    g.g->TranslateTransform(x, y);
    g.g->ScaleTransform(w / 440, w / 440);
    // 1. Speed bars.
    const float bars[3][5] = {{64, 58, 60, 6, .9f}, {54, 72, 52, 6, .6f}, {68, 86, 44, 6, .35f}};
    for (auto& b : bars) {
        PushSkew(b[0] + b[2] / 2, b[1] + b[3] / 2, -14);
        FillRect(b[0], b[1], b[2], b[3], Alpha(col::tilt, b[4]));
        Pop();
    }
    // 2. NICE.
    {
        GraphicsPath p;
        AddTextPath(p, L"NICE", F_DISPLAY, 26, 80, 36, 13);
        if (s_theme) {
            Pen out(col::ink, 2.2f);
            out.SetLineJoin(LineJoinRound);
            g.g->DrawPath(&out, &p);
        }
        SolidBrush b(col::gold);
        g.g->FillPath(&b, &p);
    }
    // 3. CRASH: shadow, blue extrusion, outline, gradient face, shine.
    {
        GraphicsPath measure;
        float cw = AddTextPath(measure, L"CRASH", F_DISPLAY, 84, 0, 96, 5);
        GraphicsPath p;
        AddTextPath(p, L"CRASH", F_DISPLAY, 84, 232 - cw / 2, 96, 5);
        auto fillAt = [&](float dx, float dy, const Color& c) {
            GraphicsState s2 = g.g->Save();
            g.g->TranslateTransform(dx, dy);
            SolidBrush b(c);
            g.g->FillPath(&b, &p);
            g.g->Restore(s2);
        };
        fillAt(6, 7, Alpha(col::ink, s_theme ? 0.25f : 0.85f));
        fillAt(4, 4, Color(255, 0x33, 0x16, 0x05));
        fillAt(3, 3, Color(255, 0x00, 0x6E, 0x61));
        fillAt(2, 2, Color(255, 0x00, 0xA8, 0x93));
        fillAt(1, 1, col::tilt);
        Pen outline(col::ink, 5);
        outline.SetLineJoin(LineJoinRound);
        g.g->DrawPath(&outline, &p);
        LinearGradientBrush face(PointF(0, 36), PointF(0, 100), col::gold, col::boost);
        Color cols[3] = {Color(255, 0xFF, 0xF1, 0xB8), col::gold, col::boost};
        REAL pos[3] = {0, 0.50f, 1};
        face.SetInterpolationColors(cols, pos, 3);
        face.SetWrapMode(WrapModeTileFlipXY);
        g.g->FillPath(&face, &p);
        PushClip(0, 0, 440, 64);
        SolidBrush shine(Color(77, 255, 255, 255));
        g.g->FillPath(&shine, &p);
        Pop();
    }
    // 4. Underbar and star.
    {
        PointF v[4] = {PointF(112, 108), PointF(352, 108), PointF(348, 116), PointF(108, 116)};
        SolidBrush b(col::gold);
        g.g->FillPolygon(&b, v, 4);
        Star(352 + 11, 101 + 11, 11, col::gold);
    }
    g.g->Restore(st);
}

// The emblem in its 400-unit box, in three layers: under the turning ring (the halo), the ring itself, and over it.
static void EmblemUnder() {
    {
        GraphicsPath p;
        p.AddEllipse(10.f, 15.f, 380.f, 380.f);
        PathGradientBrush pg(&p);
        pg.SetCenterPoint(PointF(200, 205));
        pg.SetCenterColor(Alpha(col::glow, 0.3f));
        Color sc = Alpha(col::glow, 0);
        int one = 1;
        pg.SetSurroundColors(&sc, &one);
        g.g->FillPath(&pg, &p);
    }
}

static void EmblemRing(float spin) {
    // Spinning dotted ring with three stars.
    {
        GraphicsState s2 = g.g->Save();
        g.g->TranslateTransform(200, 205);
        g.g->RotateTransform(spin);
        g.g->TranslateTransform(-200, -205);
        Pen dots(Alpha(col::goldTxt, s_theme ? 0.55f : 0.35f), 2);
        REAL dash[2] = {1, 4.5f};
        dots.SetDashPattern(dash, 2);
        g.g->DrawEllipse(&dots, 32.f, 37.f, 336.f, 336.f);
        Star(200, 37, 8, s_theme ? col::goldTxt : col::gold);
        Star(362, 204, 6, s_theme ? Alpha(col::goldTxt, 0.75f) : Alpha(col::gold, 0.7f));
        Star(40, 206, 6, s_theme ? Alpha(col::goldTxt, 0.75f) : Alpha(col::gold, 0.7f));
        g.g->Restore(s2);
    }
}

static void EmblemOver() {
    // Tilt ring, a horizon tipped 12 degrees.
    {
        GraphicsState s2 = g.g->Save();
        g.g->TranslateTransform(200, 205);
        g.g->RotateTransform(-12);
        g.g->TranslateTransform(-200, -205);
        Ring(200, 205, 140, Alpha(col::tilt, 0.9f), 10);
        Line(60, 205, 340, 205, Alpha(col::tilt, 0.5f), 3);
        g.g->Restore(s2);
    }
    // The big star, gold to boost.
    {
        GraphicsPath p;
        StarPath(p, 200, 140, 72);
        LinearGradientBrush br(PointF(128, 68), PointF(272, 212), col::gold, col::boost);
        g.g->FillPath(&br, &p);
    }
    // Speed lines.
    {
        Color sl = s_theme ? Color(0xFF, 0xC8, 0xA2, 0x82) : col::fg;
        Pen p5(Alpha(sl, 0.55f), 5), p4(Alpha(sl, 0.55f), 4), p3(Alpha(sl, 0.55f), 3);
        for (Pen* p : {&p5, &p4, &p3}) { p->SetStartCap(LineCapRound); p->SetEndCap(LineCapRound); }
        g.g->DrawLine(&p5, 28.f, 236.f, 92.f, 236.f);
        g.g->DrawLine(&p4, 48.f, 258.f, 108.f, 258.f);
        g.g->DrawLine(&p3, 20.f, 280.f, 86.f, 280.f);
    }
    Truck(95, 160, 230, 140);
    // Dust.
    Color d = Alpha(s_theme ? col::goldTxt : col::gold, s_theme ? 0.65f : 0.8f);
    Circle(96, 318, 5, d);
    Circle(80, 306, 3.5f, d);
    Circle(112, 332, 3, d);
    Circle(70, 326, 2.5f, d);
}

// The still layers are drawn once into window-sized-pixel bitmaps (the halo's soft gradient alone takes tens of ms
// at 1080p) and blitted each frame; only the turning ring is drawn live.
void Emblem(float x, float y, float s, float spin) {
    if (!g.g->IsVisible(RectF(x, y, s, s))) return;
    struct Layers {
        Bitmap* under = nullptr;
        Bitmap* over = nullptr;
        int bx = 0, by = 0;
    };
    static std::map<std::vector<int>, Layers> cache;
    Matrix m;
    g.g->GetTransform(&m);
    REAL e[6];
    m.GetElements(e);
    PointF corners[2] = {PointF(x, y), PointF(x + s, y + s)};
    m.TransformPoints(corners, 2);
    int bx = (int)floorf(corners[0].X) - 2, by = (int)floorf(corners[0].Y) - 2;
    int bw = (int)ceilf(corners[1].X) - bx + 4, bh = (int)ceilf(corners[1].Y) - by + 4;
    std::vector<int> key = {bx, by, bw, bh, (int)(e[0] * 1000), (int)(e[3] * 1000), s_theme};
    Layers& L = cache[key];
    if (!L.under) {
        if (cache.size() > 8) {  // window resized a few times: drop the old ones
            for (auto& kv : cache)
                if (&kv.second != &L) { delete kv.second.under; delete kv.second.over; }
            Layers keep = L;
            cache.clear();
            cache[key] = keep;
        }
        Layers& C = cache[key];
        C.bx = bx;
        C.by = by;
        for (int i = 0; i < 2; i++) {
            Bitmap* b = new Bitmap(bw, bh, PixelFormat32bppPARGB);
            Graphics bg(b);
            bg.SetSmoothingMode(SmoothingModeAntiAlias);
            bg.SetPixelOffsetMode(PixelOffsetModeHalf);
            bg.SetCompositingQuality(CompositingQualityHighQuality);
            bg.SetTransform(&m);
            bg.TranslateTransform((REAL)-bx, (REAL)-by, MatrixOrderAppend);
            bg.TranslateTransform(x, y);
            bg.ScaleTransform(s / 400, s / 400);
            Graphics* keepG = g.g;
            g.g = &bg;
            if (i == 0) EmblemUnder();
            else EmblemOver();
            g.g = keepG;
            (i == 0 ? C.under : C.over) = b;
        }
    }
    Layers& C = cache[key];
    auto blit = [&](Bitmap* b) {
        GraphicsState s0 = g.g->Save();
        g.g->ResetTransform();
        g.g->SetInterpolationMode(InterpolationModeNearestNeighbor);
        g.g->SetPixelOffsetMode(PixelOffsetModeNone);
        g.g->SetCompositingQuality(CompositingQualityHighSpeed);  // a 1:1 copy: plain blending is enough
        g.g->DrawImage(b, Rect(C.bx, C.by, (INT)b->GetWidth(), (INT)b->GetHeight()), 0, 0, (INT)b->GetWidth(),
                       (INT)b->GetHeight(), UnitPixel);
        g.g->Restore(s0);
    };
    blit(C.under);
    GraphicsState st = g.g->Save();
    g.g->TranslateTransform(x, y);
    g.g->ScaleTransform(s / 400, s / 400);
    EmblemRing(spin);
    g.g->Restore(st);
    blit(C.over);
}

}  // namespace ui
