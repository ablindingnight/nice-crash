// Button prompts in the player's own buttons (see prompts.h).
//
// The game writes its button pictures into text as escapes ("Press \2 to Start", "\1 Back", "\plus Sound Options";
// game/gtext.cpp, the table common.res/esc_seq.val): each is a 64x64 picture of a Wii Remote button (but_2.tex ...).
// patches/pc-prompts tells us where each was loaded; the GX layer (sdk/gxrender.cpp) then binds our picture in its
// place whenever the game draws it, so every screen that uses them follows (title, menus, Records, track intro, ...).
// The HOME menu's picture of the HOME button is found by its file in its archive (sdk/arc.cpp). Its + and - stay: they
// stand on the volume buttons, where they mean louder and quieter, not a button of the remote.
//
// What the picture shows: the button the player has for that Wii button's job (lib/bindings.h: 2 = gas / OK,
// 1 = brake / back, + = pause, - , the D-pad = turbo, A, B, HOME) on the device used last (keyboard or pad;
// prompts_note_input). Pad buttons are drawn with Xbox-style letters, or PlayStation shapes and names when player 1's
// pad is a PS4 pad (the names the launcher's button guide uses). A job with no button on the pad shows its key; with
// none at all, the original picture stays. Everything is drawn here from circles, rounded boxes, lines and text, in
// the look of the game's own pictures (a light disc with a dark rim and a dark sign): no maker's art.
//
// Tests: NICECRASH_PROMPTS=keys | xbox | ps holds the device (and the pad's style).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "prompts.h"
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include "bindings.h"
#include "settings.h"
#include "words.h"
#include "lessonpic.h"
#include "canvas.h"

std::string sdk_pad_name(int chan);  // sdk/input.cpp
bool sdk_pad_ps_layout(int chan);     // sdk/input.cpp
const char* sdk_wiimote_name(int chan);  // sdk/wiimote.cpp

using namespace canvas;

namespace {

// The Wii buttons drawn, and the job (lib/bindings.h) each stands for.
enum Wii { W1, W2, WPLUS, WMINUS, WDPAD, WA, WB, WHOME, WCOUNT };
const int kJob[WCOUNT] = {bind::BRAKE, bind::GAS, bind::PLUS, bind::MINUS, bind::UP, bind::RA, bind::RB, bind::HOME};
const char* const kEscName[WCOUNT] = {"1", "2", "plus", "minus", "dpad", "A", "B", nullptr};

// What a picture shows: 0 = the original; else the device in the top bits and the button's code (a virtual key,
// or XInput's bit for a pad button as lib/bindings.h names them).
std::atomic<u32> g_code[WCOUNT];
std::atomic<float> g_aspect[WCOUNT];  // how wide each is drawn (width / height; 0 = as the original)
std::atomic<unsigned> g_gen{1};

// Where the game's pictures are (physical addresses): the escapes' images (start), the HOME menu's files (range).
struct Spot {
    std::atomic<u32> start{0}, end{0};
};
Spot g_spot[WCOUNT];      // the game's escape pictures (their images start there)
Spot g_hbmSpot[WCOUNT];   // the HOME menu's files

u32 PhysOf(const void* p) { return (u32)(uintptr_t)p & 0x1FFFFFFF; }

int WiiOfEsc(const char* name) {
    for (int i = 0; i < WCOUNT; i++)
        if (kEscName[i] && name && !_stricmp(name, kEscName[i])) return i;
    return -1;
}

// ---- which button ----
bool g_keysLast;      // the keyboard was used last (else a pad)
bool g_haveInput;     // something was used at all
bool g_wiiLast;       // a real Wii Remote was used last (sdk/wiimote.cpp): the original pictures
const char* Forced() {
    static const char* f = getenv("NICECRASH_PROMPTS");
    return f && *f ? f : nullptr;
}

// A pad job's button to show: face buttons first, then shoulders, triggers, stick clicks, Back, Start, a wheel's.
u32 FirstPad(const std::vector<unsigned>& v, bool backMenu) {
    static const unsigned order[] = {0x1000, 0x2000, 0x4000, 0x8000, 0x100, 0x200, bind::PAD_LT, bind::PAD_RT,
                                     0x40, 0x80, 0x20, bind::PAD_START};
    for (unsigned o : order)
        for (unsigned c : v)
            if (c == o && !(backMenu && c == 0x20)) return c;
    for (unsigned c : v)
        if (bind::WheelCode(c)) return c;
    return 0;
}

float AspectOf(u32 code);

// A key or pad button as words in a sentence ("the Left arrow", "Shift", "E"; "Y", "Triangle", "LB").
std::string KeyWord(u32 vk) {
    switch (vk) {
    case 0x25: return "the Left arrow";
    case 0x27: return "the Right arrow";
    case 0x26: return "the Up arrow";
    case 0x28: return "the Down arrow";
    }
    const std::string n = bind::NameOf(false, vk);
    const bind::Name* nm = bind::FindName(false, n);
    if (nm && nm->label) {
        std::string l;
        for (const wchar_t* c = nm->label; *c; c++) l += *c < 128 ? (char)*c : '-';  // the labels' minus sign
        return l;
    }
    return n;
}
std::string PadWord(u32 c, bool ps) {
    struct N { u32 c; const char *x, *p; };
    static const N k[] = {{0x1000, "A", "Cross"}, {0x2000, "B", "Circle"}, {0x4000, "X", "Square"}, {0x8000, "Y", "Triangle"},
                          {0x100, "LB", "L1"}, {0x200, "RB", "R1"}, {bind::PAD_LT, "LT", "L2"}, {bind::PAD_RT, "RT", "R2"},
                          {0x40, "the left stick button", "L3"}, {0x80, "the right stick button", "R3"},
                          {bind::PAD_START, "Start", "Options"}, {0x20, "Back", "Share"}};
    for (const N& n : k)
        if (n.c == c) return ps ? n.p : n.x;
    return bind::WheelCode(c) ? "wheel button " + std::to_string(c - bind::WHEEL_FIRST + 1) : bind::NameOf(true, c);
}

// The player's device as last seen (for the menu's button guide, prompts_device).
std::atomic<bool> g_devKeys{true}, g_devPs{false}, g_devPsLayout{false};

void Refresh() {
    const char* mode = Settings_Get("display.button_prompts");
    // A real Wii Remote used last (or the only device on remote 1 so far) shows the original pictures, as on the Wii.
    const bool wiiRemote = !Forced() && (g_wiiLast || (!g_haveInput && sdk_wiimote_name(0) && sdk_pad_name(0).empty()));
    const bool wii = (mode && !_stricmp(mode, "wii")) || wiiRemote;
    const auto keys = bind::Load(false, Settings_Get), pads = bind::Load(true, Settings_Get);
    const bool backMenu = Settings_GetInt("controls.back_menu") != 0;
    bool keysNow = g_keysLast, ps = false;
    if (!g_haveInput) keysNow = sdk_pad_name(0).empty();  // nothing pressed yet: a pad if one is there
    if (!keysNow) {
        const std::string n = sdk_pad_name(0);
        ps = n.find("PS4") != std::string::npos || n.find("PS5") != std::string::npos || n.find("DualSense") != std::string::npos;
    }
    if (const char* f = Forced()) {
        keysNow = !_stricmp(f, "keys");
        ps = !_stricmp(f, "ps");
    }
    g_devKeys = keysNow;
    g_devPs = ps;
    g_devPsLayout = !keysNow && (ps || sdk_pad_ps_layout(0));
    if (const char* f = Forced()) g_devPsLayout = !_stricmp(f, "ps") || !_stricmp(f, "pslayout");
    bool changed = false;
    for (int w = 0; w < WCOUNT; w++) {
        u32 c = 0;
        if (!wii) {
            if (!keysNow)
                if (u32 p = FirstPad(pads[kJob[w]], backMenu)) c = (ps ? PS : XBOX) | p;
            if (!c && !keys[kJob[w]].empty()) c = KEY | keys[kJob[w]][0];
        }
        if (g_code[w].load() != c) {
            g_aspect[w] = c ? AspectOf(c) : 0.0f;
            g_code[w] = c;
            changed = true;
        }
    }
    if (changed) g_gen++;
    // The game's words about the Wii Remote, for the same device (sdk/words.cpp).
    WordsState ws;
    if (!wii) {
        ws.device = keysNow ? 1 : ps ? 3 : 2;
        auto name = [&](int job) -> std::string {
            if (keysNow) return keys[job].empty() ? std::string() : KeyWord(keys[job][0]);
            const u32 p = FirstPad(pads[job], backMenu);
            return p ? PadWord(p, ps) : std::string();
        };
        ws.left = name(bind::LEFT), ws.right = name(bind::RIGHT), ws.up = name(bind::UP), ws.down = name(bind::DOWN);
        ws.lean = name(bind::LEAN), ws.spin = name(bind::SPIN);
    }
    words_update(ws);
    // The Tutorial's pictures, for the same device (sdk/lessonpic.cpp).
    LessonState ls;
    if (!wii) {
        ls.device = ws.device;
        ls.psLayout = g_devPsLayout;
        ls.nin = Settings_GetInt("controls.nintendo_layout") != 0;
        for (int a = 0; a < bind::COUNT && a < 16; a++)
            ls.job[a] = keysNow ? (keys[a].empty() ? 0 : keys[a][0]) : FirstPad(pads[a], backMenu);
    }
    if (lessonpic_update(ls)) g_gen++;
}

// ---- the pictures ----
enum Shape { DISC, BUMPER, TRIGGER, PILL, KEYCAP };
struct Look {
    Shape shape = KEYCAP;
    std::wstring label;  // text, unless sign says otherwise
    int sign = 0;        // 1-4: PlayStation cross circle square triangle; 5-8: arrow up down left right
    Col col = kDark;     // the sign's colour
    float aspect = 1;    // width / height
};

Look LookOf(u32 code) {
    Look l;
    const u32 kind = code & KIND, c = code & ~KIND;
    if (kind == KEY) {
        l.shape = KEYCAP;
        switch (c) {
        case 0x26: l.sign = 5; break;
        case 0x28: l.sign = 6; break;
        case 0x25: l.sign = 7; break;
        case 0x27: l.sign = 8; break;
        case 0x20: l.label = L"Space"; break;
        case 0x0D: l.label = L"Enter"; break;
        case 0x1B: l.label = L"Esc"; break;
        case 0x09: l.label = L"Tab"; break;
        case 0x08: l.label = L"Bksp"; break;
        case 0x21: l.label = L"PgUp"; break;
        case 0x22: l.label = L"PgDn"; break;
        case 0x2D: l.label = L"Ins"; break;
        case 0x2E: l.label = L"Del"; break;
        case 0x6B: l.label = L"Num+"; break;
        case 0x6D: l.label = L"Num-"; break;
        case 0x6A: l.label = L"Num*"; break;
        case 0x6F: l.label = L"Num/"; break;
        case 0x6E: l.label = L"Num."; break;
        case 0xBD: l.label = L"-"; break;
        default: {
            const std::string n = bind::NameOf(false, c);
            const bind::Name* nm = bind::FindName(false, n);
            if (c >= 0x60 && c <= 0x69) l.label = L"Num" + std::wstring(1, (wchar_t)(L'0' + c - 0x60));
            else if (nm && nm->label) l.label = nm->label;
            else l.label = std::wstring(n.begin(), n.end());
        }
        }
        if (!l.sign) l.aspect = fmaxf(1.0f, (TextWidth(l.label, 56) + 40) / (float)S);
        return l;
    }
    const bool ps = kind == PS;
    switch (c) {
    case 0x1000: l.shape = DISC; if (ps) l.sign = 1, l.col = Hex(0x4F78D0); else l.label = L"A", l.col = Hex(0x2E8B3A); break;
    case 0x2000: l.shape = DISC; if (ps) l.sign = 2, l.col = Hex(0xD03E45); else l.label = L"B", l.col = Hex(0xC4302B); break;
    case 0x4000: l.shape = DISC; if (ps) l.sign = 3, l.col = Hex(0xC25FA8); else l.label = L"X", l.col = Hex(0x2A64C0); break;
    case 0x8000: l.shape = DISC; if (ps) l.sign = 4, l.col = Hex(0x23A083); else l.label = L"Y", l.col = Hex(0xB58300); break;
    case 0x100: l.shape = BUMPER; l.label = ps ? L"L1" : L"LB"; break;
    case 0x200: l.shape = BUMPER; l.label = ps ? L"R1" : L"RB"; break;
    case bind::PAD_LT: l.shape = TRIGGER; l.label = ps ? L"L2" : L"LT"; break;
    case bind::PAD_RT: l.shape = TRIGGER; l.label = ps ? L"R2" : L"RT"; break;
    case 0x40: l.shape = DISC; l.label = ps ? L"L3" : L"LS"; break;
    case 0x80: l.shape = DISC; l.label = ps ? L"R3" : L"RS"; break;
    case 0x20: l.shape = PILL; l.label = ps ? L"Share" : L"Back"; break;
    case bind::PAD_START: l.shape = PILL; l.label = ps ? L"Options" : L"Start"; break;
    default:
        l.shape = KEYCAP;
        l.label = bind::WheelCode(c) ? L"W" + std::to_wstring(c - bind::WHEEL_FIRST + 1) : L"?";
    }
    if (l.shape == BUMPER) l.aspect = 1.5f;
    if (l.shape == TRIGGER) l.aspect = 1.2f;
    if (l.shape == PILL) l.aspect = fmaxf(1.7f, (TextWidth(l.label, 50) + 52) / (float)S);
    if (l.shape == KEYCAP) l.aspect = fmaxf(1.0f, (TextWidth(l.label, 56) + 40) / (float)S);
    return l;
}

float AspectOf(u32 code) { return LookOf(code).aspect; }

// The picture of `l` in a box W x H (S high), its own shape as wide as l.aspect allows, centred.
void Draw(Canvas& c, const Look& l, float x0, float y0, float W, float H, bool lit = false) {
    const Col face = lit ? kLit : kLight;
    const float cx = x0 + W / 2, cy = y0 + H / 2, rim = H * 0.075f;
    const float bw = fminf(W, H * l.aspect);  // the shape's own width
    float tx = 0, th = 0;                      // room for the label
    switch (l.shape) {
    case DISC: {
        const float r = H * 0.46f;
        c.FillIn(x0, y0, x0 + W, y0 + H, [&](float x, float y) { return Circle(x, y, cx, cy, r); }, kDark);
        c.FillIn(x0, y0, x0 + W, y0 + H, [&](float x, float y) { return Circle(x, y, cx, cy, r - rim); }, face);
        tx = r * 1.25f, th = r * 1.05f;
        break;
    }
    case BUMPER: case PILL: {
        const float hh = H * (l.shape == PILL ? 0.33f : 0.31f), hw = bw / 2 - H * 0.04f, r = l.shape == PILL ? hh : hh * 0.75f;
        c.FillIn(x0, y0, x0 + W, y0 + H, [&](float x, float y) { return RoundBox(x, y, cx, cy, hw, hh, r); }, kDark);
        c.FillIn(x0, y0, x0 + W, y0 + H, [&](float x, float y) { return RoundBox(x, y, cx, cy, hw - rim, hh - rim, r - rim); }, face);
        tx = (hw - rim) * 2 - H * 0.12f, th = (hh - rim) * 2 * 0.8f;
        break;
    }
    case TRIGGER: {  // a taller box, rounder at the top
        const float hh = H * 0.42f, hw = bw / 2 - H * 0.06f;
        auto d = [&](float x, float y, float in) {
            float top = RoundBox(x, y, cx, cy - hh * 0.25f, hw - in, hh * 0.75f - in, hw * 0.55f - in);
            float bot = RoundBox(x, y, cx, cy + hh * 0.25f, hw - in, hh * 0.75f - in, H * 0.08f);
            return fminf(top, bot);
        };
        c.FillIn(x0, y0, x0 + W, y0 + H, [&](float x, float y) { return d(x, y, 0); }, kDark);
        c.FillIn(x0, y0, x0 + W, y0 + H, [&](float x, float y) { return d(x, y, rim); }, face);
        tx = (hw - rim) * 2 * 0.9f, th = (hh - rim) * 2 * 0.55f;
        break;
    }
    case KEYCAP: {  // a key: a lighter top on a darker base, a little deeper at the bottom
        const float hw = bw / 2 - H * 0.05f, hh = H * 0.42f, r = H * 0.14f;
        c.FillIn(x0, y0, x0 + W, y0 + H, [&](float x, float y) { return RoundBox(x, y, cx, cy, hw, hh, r); }, kDark);
        c.FillIn(x0, y0, x0 + W, y0 + H, [&](float x, float y) { return RoundBox(x, y, cx, cy - H * 0.035f, hw - rim, hh - rim - H * 0.035f, r - rim * 0.5f); }, face);
        tx = (hw - rim) * 2 - H * 0.1f, th = (hh - rim) * 2 * 0.62f;
        break;
    }
    }
    const float sy = l.shape == KEYCAP ? cy - H * 0.035f : cy;
    const float sw = H * 0.085f;  // stroke of a sign
    switch (l.sign) {
    case 1: {  // cross
        const float a = H * 0.17f;
        c.FillIn(x0, y0, x0 + W, y0 + H, [&](float x, float y) { return fminf(Segment(x, y, cx - a, sy - a, cx + a, sy + a), Segment(x, y, cx - a, sy + a, cx + a, sy - a)) - sw / 2; }, l.col);
        break;
    }
    case 2: c.FillIn(x0, y0, x0 + W, y0 + H, [&](float x, float y) { return fabsf(Circle(x, y, cx, sy, H * 0.19f)) - sw / 2; }, l.col); break;
    case 3: c.FillIn(x0, y0, x0 + W, y0 + H, [&](float x, float y) { return fabsf(RoundBox(x, y, cx, sy, H * 0.17f, H * 0.17f, H * 0.01f)) - sw / 2; }, l.col); break;
    case 4: {
        const float r = H * 0.22f, k = 0.866f;
        const float p[6] = {cx, sy - r * 0.95f, cx + r * k, sy + r * 0.55f, cx - r * k, sy + r * 0.55f};
        c.FillIn(x0, y0, x0 + W, y0 + H, [&](float x, float y) { return fabsf(Triangle(x, y, p)) - sw / 2; }, l.col);
        break;
    }
    case 5: case 6: case 7: case 8: {  // an arrow key's sign: a solid triangle
        const float r = H * 0.2f;
        float p[6];
        if (l.sign == 5) { float q[6] = {cx, sy - r, cx + r, sy + r * 0.6f, cx - r, sy + r * 0.6f}; memcpy(p, q, sizeof p); }
        if (l.sign == 6) { float q[6] = {cx, sy + r, cx - r, sy - r * 0.6f, cx + r, sy - r * 0.6f}; memcpy(p, q, sizeof p); }
        if (l.sign == 7) { float q[6] = {cx - r, sy, cx + r * 0.6f, sy - r, cx + r * 0.6f, sy + r}; memcpy(p, q, sizeof p); }
        if (l.sign == 8) { float q[6] = {cx + r, sy, cx - r * 0.6f, sy + r, cx - r * 0.6f, sy - r}; memcpy(p, q, sizeof p); }
        c.FillIn(x0, y0, x0 + W, y0 + H, [&](float x, float y) { return Triangle(x, y, p); }, l.col);
        break;
    }
    default:
        if (!l.label.empty()) Text(c, l.label, cx, sy, tx, th, (int)(H * 0.62f), l.col);
    }
}

}  // namespace

// ---- input side ----
void prompts_note_input(bool keys, bool pad, bool wiimote) {
    if (keys != pad) {
        g_haveInput = true;
        g_keysLast = keys;
        g_wiiLast = false;
    } else if (wiimote && !keys) {
        g_haveInput = true;
        g_wiiLast = true;
    }
    static int n;
    static bool was = g_keysLast, wasWii = g_wiiLast;
    if (n++ % 30 == 0 || was != g_keysLast || wasWii != g_wiiLast) Refresh();  // settings and pads twice a second; a device switch at once
    was = g_keysLast;
    wasWii = g_wiiLast;
}

void prompts_arc_file(const char* name, const void* start, u32 length) {
    if (_stricmp(name, "th_homeBtnImg_a.tpl")) return;
    const int w = WHOME;
    g_hbmSpot[w].end = 0;
    g_hbmSpot[w].start = PhysOf(start);
    g_hbmSpot[w].end = PhysOf(start) + length;
}

extern "C" void port_prompt_glyph(const char* name, const void* data) {
    const int w = WiiOfEsc(name);
    if (w < 0 || !data) return;
    g_spot[w].start = PhysOf(data);
    g_spot[w].end = PhysOf(data) + 1;
    g_gen++;
}

extern "C" float port_prompt_aspect(const char* name) {
    const int w = WiiOfEsc(name);
    const float a = w < 0 ? 0.0f : g_aspect[w].load();
    return a > 0 ? a : 1.0f;
}

// ---- GX side ----
unsigned prompts_generation() { return g_gen.load(); }

unsigned long long prompts_glyph_key(u32 addr, int w, int h) {
    if (const unsigned long long k = lessonpic_key(addr)) return k;  // a Tutorial picture of ours (sdk/lessonpic.cpp)
    static const bool log = getenv("NICECRASH_PROMPTS_LOG") != nullptr;
    if (log && w == 64 && h == 64) {  // debugging: every 64x64 picture drawn, once
        static u32 seen[256];
        static int n;
        bool found = false;
        for (int i = 0; i < n; i++) found |= seen[i] == addr;
        if (!found && n < 256) {
            seen[n++] = addr;
            char b[256];
            int k = snprintf(b, sizeof b, "[prompts] 64x64 at %08x; escapes:", addr);
            for (int i = 0; i < WCOUNT; i++) k += snprintf(b + k, sizeof b - k, " %08x", g_spot[i].start.load());
            fprintf(stderr, "%s\n", b);
        }
    }
    for (int i = 0; i < WCOUNT; i++) {
        // Each of these files holds two 64x64 IA4 pictures: the button, and 0x800 bytes on the dark backing the game
        // draws behind it. Both become ours (our picture has its own dark rim), so nothing of the round Wii button
        // shows around a key.
        const u32 s = g_spot[i].start.load();
        if (s && (addr == s || addr == s + 0x800)) {
            const u32 c = g_code[i].load();
            return c ? (unsigned long long)c : 0;
        }
    }
    for (int i = 0; i < WCOUNT; i++) {
        const u32 s = g_hbmSpot[i].start.load(), e = g_hbmSpot[i].end.load();
        if (s && addr >= s && addr < e) {
            const u32 c = g_code[i].load();
            return c ? (unsigned long long)c | (unsigned long long)(w & 0xFFFF) << 32 | (unsigned long long)(h & 0xFFFF) << 48 : 0;
        }
    }
    return 0;
}

void prompts_glyph_image(unsigned long long key, std::vector<u8>& rgba, int& w, int& h) {
    if (((u32)key & KIND) == kLessonKind) return lessonpic_image(key, rgba, w, h);
    const u32 code = (u32)key;
    const int gw = (int)(key >> 32 & 0xFFFF), gh = (int)(key >> 48);
    const Look l = LookOf(code);
    // The game's escape pictures are drawn as wide as port_prompt_aspect says; a HOME menu picture keeps its own
    // shape, ours drawn in it as large as fits.
    if (gw && gh) {
        h = S;
        w = (int)lroundf(S * (float)gw / gh);
        if (w < 8) w = 8;
    } else {
        h = S;
        w = (int)lroundf(S * l.aspect);
    }
    Canvas c(w, h);
    float bh = (float)h, bw = (float)w;
    if (bw < bh * l.aspect) bh = bw / l.aspect;  // a narrow box: smaller
    Draw(c, l, (w - fminf(bw, bh * l.aspect)) / 2, (h - bh) / 2, fminf(bw, bh * l.aspect), bh);
    rgba.resize((size_t)w * h * 4);
    for (size_t i = 0; i < (size_t)w * h; i++) {
        const float* p = &c.px[i * 4];
        const float a = p[3];
        // Straight alpha; where it is clear, the rim's colour (no light fringe when the picture is shrunk).
        const Col o = a > 0.001f ? Col{p[0] / a, p[1] / a, p[2] / a} : kDark;
        rgba[i * 4 + 0] = (u8)lroundf(fminf(1, o.r) * 255);
        rgba[i * 4 + 1] = (u8)lroundf(fminf(1, o.g) * 255);
        rgba[i * 4 + 2] = (u8)lroundf(fminf(1, o.b) * 255);
        rgba[i * 4 + 3] = (u8)lroundf(fminf(1, a) * 255);
    }
}

// ---- for other pictures (canvas.h) ----
void canvas::DrawButton(Canvas& c, u32 code, float x0, float y0, float W, float H, bool lit) {
    const Look l = LookOf(code);
    float bh = H, bw = W;
    if (bw < bh * l.aspect) bh = bw / l.aspect;
    const float dw = fminf(bw, bh * l.aspect);
    Draw(c, l, x0 + (W - dw) / 2, y0 + (H - bh) / 2, dw, bh, lit);
}
float canvas::ButtonAspect(u32 code) { return LookOf(code).aspect; }

// The device the prompts show: the keyboard, or a pad (PlayStation names; PlayStation layout).
void prompts_device(bool* keys, bool* ps, bool* psLayout) {
    *keys = g_devKeys;
    *ps = g_devPs;
    *psLayout = g_devPsLayout;
}
