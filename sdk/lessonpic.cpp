// The Tutorial's lesson pictures for the keyboard or pad in use (display.button_prompts = auto, with the PC words:
// sdk/words.cpp).
//
// A lesson page may show a picture of the Wii Remote: a photo of hands holding it (tilting it, steering) in a white
// box, or a drawing of the remote with a line to its D-pad ("Turbo") or its 1 and 2 buttons ("Brake", "Gas")
// (overlays.res tutcmd.val / tutovr.val). With the PC words on, the port draws its own picture in the same place
// instead: the pad (padpic.h, Xbox-style or PlayStation, in its layout) with the lesson's buttons lit and labelled,
// or the lesson's keys from the player's bindings. The Wii setting keeps the game's pictures.
//
// patches/pc-words: the Tutorial tells us which page an overlay is (port_lesson_page); the overlay asks for each of
// its pictures and labels whether we draw it (port_lesson_art) and draws ours on a texture of its own, whose image the
// GX layer then binds as ours (lessonpic_key, as the button prompts do).
#include "lessonpic.h"
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include "bindings.h"
#include "canvas.h"
#include "padpic.h"
#include "words.h"

using namespace canvas;

namespace {

// The pictures. A page's picture replaces the photo box (box_art: 266 x 200) or the remote's drawing (controller_art:
// 256 x 128, its labels below).
const u32 kAlphaMap = 0x100;  // in a key: the picture's alpha map
enum Pic { NONE, HOLD, GASBRAKE, STEER, TURBO, LEANBACK, LEANFWD, TURBOJUMP, TURBOLEAN, SPIN, PICS };
bool InBox(int pic) { return pic != GASBRAKE && pic != TURBO && pic != TURBOJUMP; }

struct Page {
    const char* name;
    int pic;
};
// tutcmd.val's overlays with a picture of the Wii Remote (the others show the temperature gauge, the rings, the
// landing and the like: they stay).
const Page kPages[] = {
    {"tu1_1-1", HOLD},      {"tu1_1-2", GASBRAKE}, {"tu1_1-3", STEER},     {"tu1_2-1", TURBO},
    {"tu1_3-1", LEANBACK},  {"tu1_4-1", LEANFWD},  {"tu1_5-2", STEER},     {"tu2_2-1", TURBOJUMP},
    {"tu2_2-3", LEANBACK},  {"tu3_1-3", TURBOLEAN}, {"tu3_3-2", STEER},    {"tu3_4-1", SPIN},
};

std::mutex g_lock;
std::map<void*, int> g_cmdPic;          // a lesson overlay -> its picture
std::atomic<u32> g_tex[PICS], g_alpha[PICS];  // the physical address of each picture's texture, and of its alpha map
std::atomic<const LessonState*> g_state{nullptr};
std::atomic<u32> g_hash{0};
std::map<u32, LessonState> g_byHash;    // every state seen, by its hash (the GX side draws the one its key names)

u32 HashOf(const LessonState& s) {
    u32 h = 2166136261u;
    const unsigned char* p = (const unsigned char*)&s;
    for (size_t i = 0; i < sizeof s; i++) h = (h ^ p[i]) * 16777619u;
    return h ? h : 1;
}

bool Active() {
    const LessonState* s = g_state.load();
    return s && s->device && words_active();
}

// ---- drawing ----
const Col kTag{0.11f, 0.12f, 0.13f}, kWhite{1, 1, 1}, kInk{0.12f, 0.12f, 0.13f};

struct Callout {
    std::vector<unsigned> parts;  // pad parts (padpic.h)
    std::wstring label;
};
struct KeyGroup {
    std::vector<u32> keys;  // virtual keys
    std::wstring label;
    bool plus = false;  // a "+" before it: held together with the group before
};
struct Scene {
    std::vector<Callout> pad;
    bool lr = false, up = false, down = false;  // arrows at the left stick
    std::vector<KeyGroup> keys;
};

Scene SceneOf(int pic, const LessonState& s) {
    Scene sc;
    const unsigned* j = s.job;
    const bool keys = s.device == 1;
    auto padCall = [&](unsigned part, const wchar_t* label) {
        if (part) sc.pad.push_back({{part}, label});
    };
    auto keyGroup = [&](std::vector<u32> k, const wchar_t* label, bool plus = false) {
        std::vector<u32> v;
        for (u32 x : k)
            if (x) v.push_back(x);
        if (!v.empty()) sc.keys.push_back({v, label, plus});
    };
    switch (pic) {
    case HOLD:
        if (keys) keyGroup({j[bind::LEFT], j[bind::RIGHT]}, L"Steer"), keyGroup({j[bind::BRAKE]}, L"Brake"), keyGroup({j[bind::GAS]}, L"Gas");
        else padCall(padpic::LSTICK, L"Steer"), padCall(j[bind::BRAKE], L"Brake"), padCall(j[bind::GAS], L"Gas"), sc.lr = true;
        break;
    case GASBRAKE:
        if (keys) keyGroup({j[bind::BRAKE]}, L"Brake"), keyGroup({j[bind::GAS]}, L"Gas");
        else padCall(j[bind::BRAKE], L"Brake"), padCall(j[bind::GAS], L"Gas");
        break;
    case STEER:
        if (keys) keyGroup({j[bind::LEFT], j[bind::RIGHT]}, L"Steer");
        else padCall(padpic::LSTICK, L"Steer"), sc.lr = true;
        break;
    case TURBO:
    case TURBOJUMP:
        if (keys) keyGroup({j[bind::UP]}, L"Turbo");
        else padCall(j[bind::UP], L"Turbo");
        break;
    case LEANBACK:
    case LEANFWD:
    case TURBOLEAN: {
        const bool back = pic != LEANFWD;
        const wchar_t* what = back ? L"Lean back" : L"Lean forward";
        if (keys) {
            if (pic == TURBOLEAN) keyGroup({j[bind::UP]}, L"Turbo");
            keyGroup({j[bind::LEAN]}, L"Hold");
            keyGroup({back ? j[bind::DOWN] : j[bind::UP]}, what, true);
        } else {
            if (pic == TURBOLEAN) padCall(j[bind::UP], L"Turbo");
            padCall(padpic::LSTICK, what);
            (back ? sc.down : sc.up) = true;
        }
        break;
    }
    case SPIN:
        if (keys) keyGroup({j[bind::SPIN]}, L"Hold"), keyGroup({j[bind::LEFT], j[bind::RIGHT]}, L"Left or right", true);
        else padCall(j[bind::SPIN], L"Hold"), padCall(padpic::LSTICK, L"Left or right"), sc.lr = true;
        break;
    }
    return sc;
}

// A label in a dark rounded tag, centred on (cx, cy), `th` high.
void Tag(Canvas& c, const std::wstring& s, float cx, float cy, float th) {
    const int px = (int)(th * 0.62f);
    const float w = TextWidth(s, px) + th * 0.8f, hw = w / 2, hh = th / 2;
    c.FillIn(cx - hw, cy - hh, cx + hw, cy + hh, [&](float x, float y) { return RoundBox(x, y, cx, cy, hw, hh, hh * 0.45f); }, kTag, 0.92f);
    Text(c, s, cx, cy, w, th * 0.7f, px, kWhite);
}
float TagWidth(const std::wstring& s, float th) { return TextWidth(s, (int)(th * 0.62f)) + th * 0.8f; }

// A leader line with a light edge (it crosses the pad and the scenery) through `n` points, a dot at its start.
void Leader(Canvas& c, const float (*p)[2], int n, float wd) {
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (int i = 0; i < n; i++) x0 = fminf(x0, p[i][0]), x1 = fmaxf(x1, p[i][0]), y0 = fminf(y0, p[i][1]), y1 = fmaxf(y1, p[i][1]);
    auto d = [&](float x, float y) {
        float m = 1e9f;
        for (int i = 0; i + 1 < n; i++) {
            if (Len(p[i + 1][0] - p[i][0], p[i + 1][1] - p[i][1]) < 0.01f) continue;
            m = fminf(m, Segment(x, y, p[i][0], p[i][1], p[i + 1][0], p[i + 1][1]));
        }
        return m;
    };
    auto dot = [&](float x, float y) { return Circle(x, y, p[0][0], p[0][1], wd * 1.5f); };
    c.FillIn(x0 - 8, y0 - 8, x1 + 8, y1 + 8, [&](float x, float y) { return fminf(d(x, y) - wd * 1.3f, dot(x, y) - wd * 0.8f); }, kWhite);
    c.FillIn(x0 - 8, y0 - 8, x1 + 8, y1 + 8, [&](float x, float y) { return fminf(d(x, y) - wd * 0.5f, dot(x, y)); }, kInk);
}

// Where a button's leader leaves it (pad units), and how far to the side it goes before it turns down: from the button's
// edge, so that its name stays readable, and clear of the other buttons.
struct Exit {
    float x, y, turn;
};
Exit ExitOf(unsigned part, float px, float py, bool arrowBelow) {
    switch (part) {
    case padpic::LSTICK:
    case padpic::RSTICK: return {px, py + (arrowBelow ? 80.0f : 38.0f), px};
    case bind::PAD_LT:
    case 0x100: return {part == 0x100 ? -202.0f : -190.0f, py, -272};
    case bind::PAD_RT:
    case 0x200: return {part == 0x200 ? 202.0f : 190.0f, py, 272};
    case 0x20:
    case bind::PAD_START: return {px, py + 8, px};
    }
    // A face button. The top one of the four goes round the right one.
    if (py < -48) return {px + 21, py, px + 64};
    return {px, py + 21, px};
}

void DrawPadScene(Canvas& c, const Scene& sc, const LessonState& s) {
    const float W = (float)c.w, H = (float)c.h;
    padpic::Style st;
    st.ps = s.device == 3;
    st.psLayout = s.psLayout;
    st.nin = s.nin;
    const float th = H * 0.13f, tagY = H - th * 0.5f - H * 0.02f;
    const float top = H * 0.02f, bottom = tagY - th * 0.5f - H * 0.07f;
    const float pw = padpic::kRight - padpic::kLeft, ph = padpic::kBottom - padpic::kTop;
    const float k = fminf(W * 0.94f / pw, (bottom - top) / ph);
    const float ox = W / 2, oy = top + (bottom - top - ph * k) / 2 - padpic::kTop * k;
    std::vector<unsigned> lit;
    for (const Callout& co : sc.pad) lit.insert(lit.end(), co.parts.begin(), co.parts.end());
    padpic::Draw(c, ox, oy, k, st, lit);
    // Tags along the bottom, in the order of their buttons, each under its button as far as room allows.
    struct T {
        float ax, ay, sx, sy, x, w;  // where its leader turns down, where it starts; the tag's centre and width
        const Callout* co;
    };
    std::vector<T> tags;
    for (const Callout& co : sc.pad) {
        float px = 0, py = 0;
        if (!padpic::Where(co.parts[0], st, px, py)) continue;
        const Exit e = ExitOf(co.parts[0], px, py, sc.down);
        const float tx = fmaxf(W * 0.03f, fminf(W * 0.97f, ox + e.turn * k));
        tags.push_back({tx, oy + e.y * k, ox + e.x * k, oy + e.y * k, tx, TagWidth(co.label, th), &co});
    }
    std::sort(tags.begin(), tags.end(), [](const T& a, const T& b) { return a.ax < b.ax; });
    const float gap = th * 0.3f, margin = W * 0.02f;
    for (size_t i = 0; i < tags.size(); i++) {
        float lo = i ? tags[i - 1].x + tags[i - 1].w / 2 + gap + tags[i].w / 2 : margin + tags[i].w / 2;
        tags[i].x = fmaxf(tags[i].x, lo);
    }
    for (size_t i = tags.size(); i-- > 0;) {
        float hi = i + 1 < tags.size() ? tags[i + 1].x - tags[i + 1].w / 2 - gap - tags[i].w / 2 : W - margin - tags[i].w / 2;
        tags[i].x = fminf(tags[i].x, hi);
    }
    const float wd = fmaxf(1.5f, H * 0.008f);
    for (const T& t : tags) {  // straight down onto the tag where it reaches that far, else slanting to it
        const float in = fmaxf(0, t.w / 2 - th * 0.3f), ex = fmaxf(t.x - in, fminf(t.x + in, t.ax));
        const float p[4][2] = {{t.sx, t.sy}, {t.ax, t.ay}, {t.ax, tagY - th * 0.5f - fabsf(ex - t.ax) * 0.5f}, {ex, tagY - th / 2}};
        Leader(c, p, 4, wd);
    }
    padpic::StickArrows(c, ox, oy, k, st, padpic::LSTICK, sc.lr, sc.up, sc.down);  // over the lines
    for (const T& t : tags) Tag(c, t.co->label, t.x, tagY, th);
}

void DrawKeyScene(Canvas& c, const Scene& sc) {
    const float W = (float)c.w, H = (float)c.h;
    float th = H * 0.13f;
    const float wd = fmaxf(1.5f, H * 0.008f);
    // Widths in key heights: keys, the gaps between them, between groups, the "+" signs; a group is at least as wide
    // as its label. The keys shrink until the row fits.
    const float kGap = 0.15f, gGap = 0.5f, plusW = 0.6f;
    auto keysW = [&](const KeyGroup& kg, float kh) {
        float u = 0;
        for (size_t i = 0; i < kg.keys.size(); i++) u += ButtonAspect(KEY | kg.keys[i]) + (i ? kGap : 0);
        return u * kh;
    };
    auto rowW = [&](float kh) {
        float w = 0;
        for (size_t g = 0; g < sc.keys.size(); g++) {
            if (g) w += (sc.keys[g].plus ? plusW : gGap) * kh;
            w += fmaxf(keysW(sc.keys[g], kh), TagWidth(sc.keys[g].label, th));
        }
        return w;
    };
    float kh = H * 0.40f;
    while (th > H * 0.08f && rowW(H * 0.24f) > W * 0.95f) th *= 0.93f;  // labels too wide even for small keys: smaller
    while (kh > H * 0.12f && rowW(kh) > W * 0.95f) kh *= 0.95f;
    const float rowY = H * 0.38f;
    const float tagY = fminf(H - th * 0.6f, rowY + kh / 2 + H * 0.12f + th / 2);
    float x = (W - rowW(kh)) / 2;
    for (size_t g = 0; g < sc.keys.size(); g++) {
        const KeyGroup& kg = sc.keys[g];
        if (g) {
            if (kg.plus) {
                const float cx = x + plusW * kh / 2, s = kh * 0.16f, t = kh * 0.035f;
                auto plus = [&](float px, float py) { return fminf(RoundBox(px, py, cx, rowY, s, t, t), RoundBox(px, py, cx, rowY, t, s, t)); };
                c.FillIn(cx - s - 4, rowY - s - 4, cx + s + 4, rowY + s + 4, [&](float px, float py) { return plus(px, py) - 2; }, kWhite, 0.9f);
                c.FillIn(cx - s - 4, rowY - s - 4, cx + s + 4, rowY + s + 4, plus, kInk);
                x += plusW * kh;
            } else {
                x += gGap * kh;
            }
        }
        const float gw = fmaxf(keysW(kg, kh), TagWidth(kg.label, th)), gc = x + gw / 2;
        float kx = gc - keysW(kg, kh) / 2;
        for (size_t i = 0; i < kg.keys.size(); i++) {
            if (i) kx += kGap * kh;
            const float w = ButtonAspect(KEY | kg.keys[i]) * kh;
            DrawButton(c, KEY | kg.keys[i], kx, rowY - kh / 2, w, kh, true);
            kx += w;
        }
        const float p[2][2] = {{gc, rowY + kh * 0.46f}, {gc, tagY - th / 2}};
        Leader(c, p, 2, wd);
        Tag(c, kg.label, gc, tagY, th);
        x += gw;
    }
}

void Picture(int pic, const LessonState& s, Canvas& c) {
    const Scene sc = SceneOf(pic, s);
    if (s.device == 1) DrawKeyScene(c, sc);
    else DrawPadScene(c, sc, s);
}

}  // namespace

bool lessonpic_update(const LessonState& s) {
    const u32 h = HashOf(s);
    if (h == g_hash.load()) return false;
    {
        std::lock_guard<std::mutex> l(g_lock);
        g_byHash[h] = s;
        g_state = &g_byHash[h];  // map nodes stay put; states are never removed
    }
    g_hash = h;
    return true;
}

extern "C" void port_lesson_page(void* cmd, const char* name) {
    if (!cmd || !name) return;
    int pic = NONE;
    for (const Page& p : kPages)
        if (!strcmp(p.name, name)) pic = p.pic;
    std::lock_guard<std::mutex> l(g_lock);
    g_cmdPic[cmd] = pic;
}

extern "C" int port_lesson_art(void* cmd, const char* elem, const char* art, const char** where) {
    if (!elem || !Active()) return 0;
    int pic;
    {
        std::lock_guard<std::mutex> l(g_lock);
        auto it = g_cmdPic.find(cmd);
        pic = it == g_cmdPic.end() ? NONE : it->second;
    }
    if (pic == NONE) return 0;
    if (art) {  // a picture
        if (!strcmp(elem, "right_art") && !strncmp(art, "hands_", 6)) {
            *where = "box_art";
            return pic;
        }
        if (!strcmp(elem, "controller_art")) return pic;
        if (!strcmp(elem, "brake_gas_art") || !strcmp(elem, "turbo_art")) return -1;  // the remote's lit buttons
        return 0;
    }
    // A label of the remote's drawing: ours carry their own.
    return !strcmp(elem, "brake_text") || !strcmp(elem, "gas_text") || !strcmp(elem, "turbo_text") ? -1 : 0;
}

extern "C" void port_lesson_tex(int pic, const void* data) {
    // 16 + n: picture n's alpha map. Null: the texture is gone.
    const u32 a = data ? (u32)(uintptr_t)data & 0x1FFFFFFF : 0;
    if (pic > 0 && pic < PICS) g_tex[pic] = a;
    if (pic > 16 && pic < 16 + PICS) g_alpha[pic - 16] = a;
    static const bool log = getenv("NICECRASH_PROMPTS_LOG") != nullptr;
    if (log) fprintf(stderr, "[lessonpic] texture %d on %08x\n", pic, a);
}

unsigned long long lessonpic_key(u32 addr) {
    for (int p = 1; p < PICS; p++) {
        if (addr && g_tex[p].load() == addr) return Active() ? (unsigned long long)(kLessonKind | p) | (unsigned long long)g_hash.load() << 32 : 0;
        if (addr && g_alpha[p].load() == addr) return Active() ? (unsigned long long)(kLessonKind | kAlphaMap | p) | (unsigned long long)g_hash.load() << 32 : 0;
    }
    return 0;
}

void lessonpic_image(unsigned long long key, std::vector<u8>& rgba, int& w, int& h) {
    const int pic = (int)(key & 0xFF);
    const bool alphaMap = (key & kAlphaMap) != 0;  // the alpha as an intensity
    LessonState s;
    {
        std::lock_guard<std::mutex> l(g_lock);
        auto it = g_byHash.find((u32)(key >> 32));
        if (it != g_byHash.end()) s = it->second;
    }
    // Twice the overlay's size (640 x 480 units), the box's shape.
    if (InBox(pic)) w = 532, h = 400;
    else w = 512, h = 256;
    Canvas c(w, h);
    if (s.device) Picture(pic, s, c);
    rgba.resize((size_t)w * h * 4);
    for (size_t i = 0; i < (size_t)w * h; i++) {
        const float* p = &c.px[i * 4];
        const float a = p[3];
        const Col o = a > 0.001f ? Col{p[0] / a, p[1] / a, p[2] / a} : kInk;
        rgba[i * 4 + 0] = (u8)lroundf(fminf(1, alphaMap ? a : o.r) * 255);
        rgba[i * 4 + 1] = (u8)lroundf(fminf(1, alphaMap ? a : o.g) * 255);
        rgba[i * 4 + 2] = (u8)lroundf(fminf(1, alphaMap ? a : o.b) * 255);
        rgba[i * 4 + 3] = (u8)lroundf(fminf(1, a) * 255);
    }
}
