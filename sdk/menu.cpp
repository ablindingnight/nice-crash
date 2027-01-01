// The Nice Crash menu: port settings over the paused game (handoff/port_refs/NICE_CRASH_UI_DESIGN.md, section 4).
// Esc (Tab with game.menu_on_tab, the pad's Start or a Wii Remote's + held 0.5 s) opens it; sdk/vi.cpp then holds the game thread in
// its retrace and calls sdk_menu_frame once per screen refresh until it closes, drawing the last game picture under
// it. Every change goes straight to settings.ini (lib/settings) and applies live where the port can; rows the game
// reads only at start wear "Next start".
//
// Test hook: NICECRASH_MENUTEST=<retrace>:<cmd>,<cmd>,...  opens the menu at that retrace and runs one command every
// 8 menu frames: UP DOWN LEFT RIGHT Q E A B R ESC, SHOT=<file.bmp> (save the screen), WAIT.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <GL/gl.h>
#include "glq.h"  // after gl.h: the calls go through the GL thread's wrappers
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "renderthread.h"
#include "hostcfg.h"
#include "project.h"
#include "presets.h"
#include "sdk.h"
#include "settings.h"
#include "winraise.h"
#include "audiodev.h"
#include "bindings.h"
#include "padguide.h"
#include "wiimote.h"
#include "wiiproto.h"

void sdk_perf_start(double seconds);  // sdk/perf.cpp: the performance report
void sdk_ax_set_device(const char* name);  // sdk/ax.cpp: switch the sound output now
void sdk_ax_chime();                       // sdk/ax.cpp: a test chime on the output
void sdk_input_shutdown();            // sdk/input.cpp: every motor off before the process ends

extern "C" void sdk_vi_apply_display();  // sdk/vi.cpp: window mode, size and vsync from host_cfg()
unsigned sdk_input_menu_pad();     // sdk/input.cpp
extern bool g_menuWiiLast;         // sdk/input.cpp: a Wii Remote drove the menu last (its hints)
void sdk_input_swallow_held();     // sdk/input.cpp
void sdk_input_exit_combo(int slot, unsigned buttons);  // sdk/input.cpp
void* sdk_vi_hwnd();
void gxr_state_dirty();
u32 sdk_vi_retrace_count();

// The Controllers row (sdk/input.cpp, sdk/motionhid.cpp).
std::string sdk_input_note();   // sdk/input.cpp
std::string sdk_pad_name(int chan);  // sdk/input.cpp
int sdk_keys_player();               // the player the keyboard belongs to, from 0
void prompts_device(bool* keys, bool* ps, bool* psLayout);  // sdk/prompts.cpp: the device the prompts show
const char* sdk_hid_pad_name(int i);  // sdk/motionhid.cpp
const char* sdk_wiimote_name(int chan);  // sdk/wiimote.cpp
float sdk_wiimote_level(int chan);       // sdk/input.cpp: the angle remote `chan` counts as level (held)

namespace {

// ---- palette (design section 1) ----
struct Col {
    float r, g, b;
};
constexpr Col Hex(unsigned v) { return {((v >> 16) & 255) / 255.0f, ((v >> 8) & 255) / 255.0f, (v & 255) / 255.0f}; }
const Col kSkyTop = Hex(0x0E0820), kPanel = Hex(0x1A0F2E), kPanelHi = Hex(0x261845), kTrack = Hex(0x3B2B5B),
          kBoost = Hex(0xFF5A1F), kGold = Hex(0xFFC22E), kTilt = Hex(0x4CC4FF), kFg = Hex(0xF4EFFB),
          kDim = Hex(0xA99BC6), kAmber = Hex(0xFFB02E), kRed = Hex(0xFF4D5E), kHill = Hex(0x07030E);

// ---- GL entry points the fixed-function overlay needs ----
typedef void(APIENTRY* PFUseProgram)(GLuint);
typedef void(APIENTRY* PFBindFramebuffer)(GLenum, GLuint);
typedef void(APIENTRY* PFActiveTexture)(GLenum);
typedef void(APIENTRY* PFBindVertexArray)(GLuint);
PFUseProgram p_glUseProgram;
PFBindFramebuffer p_glBindFramebuffer;
PFActiveTexture p_glActiveTexture;
PFBindVertexArray p_glBindVertexArray;
void LoadGL() {
    static bool done;
    if (done) return;
    done = true;
    p_glUseProgram = (PFUseProgram)(void*)wglGetProcAddress("glUseProgram");
    p_glBindFramebuffer = (PFBindFramebuffer)(void*)wglGetProcAddress("glBindFramebuffer");
    p_glActiveTexture = (PFActiveTexture)(void*)wglGetProcAddress("glActiveTexture");
    p_glBindVertexArray = (PFBindVertexArray)(void*)wglGetProcAddress("glBindVertexArray");
}

// ---- text: a GDI-rendered glyph atlas per font ----
const unsigned kExtra[] = {0x2605, 0x00B7, 0x2190, 0x2191, 0x2192, 0x2193, 0x2039, 0x203A, 0x2026, 0x00D7, 0x25C0, 0x25B6};
// The arrows and the star are drawn here, not taken from a font: Wine's fonts don't have them all and show empty boxes.
// Corners in ems around the middle of a capital letter, y down.
struct P2 {
    float x, y;
};
struct Symbol {
    float advance;
    std::vector<P2> pts;
};
bool SymbolFor(unsigned cp, Symbol& s) {
    const std::vector<P2> tri{{-0.30f, -0.36f}, {0.32f, 0}, {-0.30f, 0.36f}};
    const std::vector<P2> arrow{{-0.40f, -0.045f}, {0.10f, -0.045f}, {0.10f, -0.22f}, {0.40f, 0},
                                {0.10f, 0.22f},    {0.10f, 0.045f},  {-0.40f, 0.045f}};
    s.pts.clear();
    switch (cp) {
    case 0x25B6:
    case 0x25C0:
        s.advance = 0.78f;
        for (P2 p : tri) s.pts.push_back({cp == 0x25C0 ? -p.x : p.x, p.y});
        return true;
    case 0x2190:
    case 0x2192:
        s.advance = 1.0f;
        for (P2 p : arrow) s.pts.push_back({cp == 0x2190 ? -p.x : p.x, p.y});
        return true;
    case 0x2191:
    case 0x2193:
        s.advance = 0.6f;
        for (P2 p : arrow) s.pts.push_back({p.y, cp == 0x2191 ? -p.x : p.x});
        return true;
    case 0x2605:
        s.advance = 0.95f;
        for (int i = 0; i < 10; i++) {
            float r = i & 1 ? 0.18f : 0.46f, t = i * 3.14159265f / 5;
            s.pts.push_back({r * sinf(t), -r * cosf(t)});
        }
        return true;
    }
    return false;
}
bool Inside(const std::vector<P2>& v, float x, float y) {
    bool in = false;
    for (size_t i = 0, j = v.size() - 1; i < v.size(); j = i++)
        if ((v[i].y > y) != (v[j].y > y) && x < (v[j].x - v[i].x) * (y - v[i].y) / (v[j].y - v[i].y) + v[i].x) in = !in;
    return in;
}

struct Glyph {
    float u0, v0, u1, v1;
    int w;  // advance in pixels
};
struct Font {
    const wchar_t* face;
    float size;  // design pixels (at 1280x720)
    int weight;
    bool italic;
    float builtScale = -1;
    GLuint tex = 0;
    int h = 0, atlasW = 1024, atlasH = 0;
    Glyph g[128 + sizeof kExtra / sizeof kExtra[0]];
    int Index(unsigned cp) const {
        if (cp >= 32 && cp < 127) return (int)cp;
        for (unsigned i = 0; i < sizeof kExtra / sizeof kExtra[0]; i++)
            if (kExtra[i] == cp) return 128 + (int)i;
        return '?';
    }
    void Build(float scale) {
        if (scale == builtScale && tex) return;
        builtScale = scale;
        int px = (int)(size * scale + 0.5f);
        if (px < 6) px = 6;
        HDC dc = CreateCompatibleDC(nullptr);
        HFONT f = CreateFontW(-px, 0, 0, 0, weight, italic, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                              ANTIALIASED_QUALITY, DEFAULT_PITCH, face);
        HGDIOBJ oldf = SelectObject(dc, f);
        TEXTMETRICW tm;
        GetTextMetricsW(dc, &tm);
        h = tm.tmHeight;
        // Lay the glyphs out in rows.
        std::vector<unsigned> cps;
        for (unsigned c = 32; c < 127; c++) cps.push_back(c);
        for (unsigned c : kExtra) cps.push_back(c);
        int x = 0, y = 0, pad = 2 + px / 6;  // italic overhang
        std::vector<int> gx(cps.size()), gy(cps.size()), gw(cps.size());
        for (size_t i = 0; i < cps.size(); i++) {
            wchar_t ch = (wchar_t)cps[i];
            SIZE sz{};
            Symbol sym;
            if (SymbolFor(cps[i], sym)) sz.cx = (int)(sym.advance * px + 0.5f);
            else GetTextExtentPoint32W(dc, &ch, 1, &sz);
            int cell = sz.cx + 2 * pad;
            if (x + cell > atlasW) {
                x = 0;
                y += h + 2;
            }
            gx[i] = x;
            gy[i] = y;
            gw[i] = sz.cx;
            x += cell;
        }
        atlasH = y + h + 2;
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof bi.bmiHeader;
        bi.bmiHeader.biWidth = atlasW;
        bi.bmiHeader.biHeight = -atlasH;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        void* bits = nullptr;
        HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        HGDIOBJ oldb = SelectObject(dc, bmp);
        memset(bits, 0, (size_t)atlasW * atlasH * 4);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        for (size_t i = 0; i < cps.size(); i++) {
            wchar_t ch = (wchar_t)cps[i];
            Symbol sym;
            if (SymbolFor(cps[i], sym)) continue;
            TextOutW(dc, gx[i] + pad, gy[i], &ch, 1);
        }
        GdiFlush();
        std::vector<unsigned> rgba((size_t)atlasW * atlasH);
        const unsigned* src = (const unsigned*)bits;
        for (size_t i = 0; i < rgba.size(); i++) {
            unsigned c = src[i];
            unsigned a = ((c >> 16 & 255) + (c >> 8 & 255) + (c & 255)) / 3;
            rgba[i] = (a << 24) | 0xFFFFFF;
        }
        for (size_t i = 0; i < cps.size(); i++) {
            Symbol sym;
            if (!SymbolFor(cps[i], sym)) continue;
            float cx = pad + gw[i] * 0.5f, cy = tm.tmAscent - 0.35f * px;
            for (int yy = 0; yy < h; yy++)
                for (int xx = 0; xx < gw[i] + 2 * pad; xx++) {
                    int hit = 0;  // 8 x 8 samples a pixel
                    for (int k = 0; k < 64; k++)
                        hit += Inside(sym.pts, (xx + (k % 8 + 0.5f) / 8 - cx) / px, (yy + (k / 8 + 0.5f) / 8 - cy) / px);
                    rgba[(size_t)(gy[i] + yy) * atlasW + gx[i] + xx] = ((unsigned)(hit * 255 / 64) << 24) | 0xFFFFFF;
                }
        }
        for (size_t i = 0; i < cps.size(); i++) {
            int k = cps[i] < 127 ? (int)cps[i] : 128 + (int)(i - 95);
            g[k] = {(float)gx[i] / atlasW, (float)gy[i] / atlasH, (float)(gx[i] + gw[i] + 2 * pad) / atlasW,
                    (float)(gy[i] + h) / atlasH, gw[i]};
        }
        SelectObject(dc, oldb);
        SelectObject(dc, oldf);
        DeleteObject(bmp);
        DeleteObject(f);
        DeleteDC(dc);
        if (!tex) glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, 0x812F);  // GL_CLAMP_TO_EDGE
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812F);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, atlasW, atlasH, 0, GL_BGRA_EXT, GL_UNSIGNED_BYTE, rgba.data());
        padPx = pad;
    }
    int padPx = 0;
};

Font fTitle{L"Segoe UI", 30, FW_BLACK, true};
Font fTab{L"Segoe UI", 21, FW_BOLD, false};
Font fRow{L"Segoe UI", 21, FW_SEMIBOLD, false};
Font fSmall{L"Segoe UI", 16, FW_NORMAL, false};
Font fHelp{L"Segoe UI", 18, FW_NORMAL, false};
Font fFps{L"Segoe UI", 16, FW_BOLD, false};

std::vector<unsigned> Utf8(const char* s) {
    std::vector<unsigned> out;
    const unsigned char* p = (const unsigned char*)s;
    while (*p) {
        unsigned c = *p++;
        if (c >= 0xF0) {
            c = (c & 7) << 18 | (p[0] & 63) << 12 | (p[1] & 63) << 6 | (p[2] & 63);
            p += 3;
        } else if (c >= 0xE0) {
            c = (c & 15) << 12 | (p[0] & 63) << 6 | (p[1] & 63);
            p += 2;
        } else if (c >= 0xC0) {
            c = (c & 31) << 6 | (p[0] & 63);
            p += 1;
        }
        out.push_back(c);
    }
    return out;
}

// ---- drawing in design units (1280x720, scaled and centred in the window) ----
float g_s = 1, g_ox = 0, g_oy = 0;
int g_winW, g_winH;
float X(float x) { return g_ox + x * g_s; }
float Y(float y) { return g_oy + y * g_s; }

void Rect(float x, float y, float w, float h, Col c, float a = 1, float skew = 0) {
    glDisable(GL_TEXTURE_2D);
    glColor4f(c.r, c.g, c.b, a);
    glBegin(GL_QUADS);
    glVertex2f(X(x + skew), Y(y));
    glVertex2f(X(x + w + skew), Y(y));
    glVertex2f(X(x + w), Y(y + h));
    glVertex2f(X(x), Y(y + h));
    glEnd();
}

float TextW(Font& f, const char* s) {
    f.Build(g_s);
    float w = 0;
    for (unsigned c : Utf8(s)) w += f.g[f.Index(c)].w;
    return w / g_s;
}

// Draws at design (x, y) = top-left of the line; returns the width in design units.
float Text(Font& f, const char* s, float x, float y, Col c, float a = 1) {
    f.Build(g_s);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, f.tex);
    glColor4f(c.r, c.g, c.b, a);
    float px = floorf(X(x)), py = floorf(Y(y)), start = px;
    glBegin(GL_QUADS);
    for (unsigned cp : Utf8(s)) {
        const Glyph& g = f.g[f.Index(cp)];
        float gw = (g.u1 - g.u0) * f.atlasW, gh = (float)f.h;
        float x0 = px - f.padPx;
        glTexCoord2f(g.u0, g.v0); glVertex2f(x0, py);
        glTexCoord2f(g.u1, g.v0); glVertex2f(x0 + gw, py);
        glTexCoord2f(g.u1, g.v1); glVertex2f(x0 + gw, py + gh);
        glTexCoord2f(g.u0, g.v1); glVertex2f(x0, py + gh);
        px += g.w;
    }
    glEnd();
    glDisable(GL_TEXTURE_2D);
    return (px - start) / g_s;
}

// Word-wrapped text; returns the height used.
float TextWrap(Font& f, const std::string& s, float x, float y, float w, Col c) {
    float lineH = f.size * 1.35f, yy = y;
    std::string line, word;
    auto flush = [&]() {
        Text(f, line.c_str(), x, yy, c);
        yy += lineH;
        line.clear();
    };
    for (size_t i = 0; i <= s.size(); i++) {
        char ch = i < s.size() ? s[i] : ' ';
        if (ch == ' ' || ch == '\n') {
            std::string trial = line.empty() ? word : line + " " + word;
            if (!line.empty() && TextW(f, trial.c_str()) > w) {
                flush();
                line = word;
            } else {
                line = trial;
            }
            word.clear();
            if (ch == '\n') flush();
        } else {
            word += ch;
        }
    }
    if (!line.empty()) flush();
    return yy - y;
}

// ---- rows ----
enum Kind { kChoice, kSlider, kToggle, kAction, kWinSize, kInfo, kButtons, kWiiInfo };  // kWiiInfo: the Wii Remote tab's
// status and live tilt (read-only)  // kInfo, kButtons: read-only (the Controllers
// list; what each pad button does)
enum Action { aNone, aResume, aResetAll, aOpenFolder, aQuitLauncher, aQuitGame, aMeasure, aTestSound };
struct Choice {
    const char* value;
    const char* label;
    const char* effect;  // what this value does (the description panel)
};
// Not a setting: the row for lib/presets.h.
const char* const kPresetKey = "graphics.preset";
struct Row {
    const char* label;
    const char* key;
    Kind kind;
    const char* help;
    std::vector<Choice> choices;
    int lo = 0, hi = 100, step = 5;
    Action action = aNone;
    bool confirm = false;
};
struct Tab {
    const char* name;
    std::vector<Row> rows;
};

std::vector<Tab> g_tabs;
int g_tab, g_sel[8], g_scroll[8];
bool g_open, g_armed;  // g_armed: a confirm row was pressed once
int g_frames;
bool g_restartChanged;
bool g_padLast;  // the last input came from a pad (hint glyphs)
int g_monitors;

BOOL CALLBACK CountMon(HMONITOR, HDC, LPRECT, LPARAM p) {
    ++*(int*)p;
    return TRUE;
}

// The Wii Remote tab shows once a Wii Remote has been used in the game, and stays
// from then on (controls.wiimote_seen, set by sdk/input.cpp; the launcher's Wii Remote page resets it), or while one
// is connected now (a pretend one in tests too, which never sets the setting).
bool WiiTabWanted() {
    if (Settings_Get("controls.wiimote_seen")[0] == '1' || sdk_wiimote_bar_mode3()) return true;  // mode 3: the tab says how to switch
    for (int c = 0; c < 4; c++)
        if (sdk_wiimote_name(c)) return true;
    return false;
}
bool g_tabsHaveWii;

void BuildRows() {
    g_tabs.clear();
    g_monitors = 0;
    EnumDisplayMonitors(nullptr, nullptr, CountMon, (LPARAM)&g_monitors);
    Tab display{"Display", {}};
    display.rows.push_back({"Window mode", "display.window_mode", kChoice, "How the game fills your screen. Alt+Enter switches too.",
                            {{"windowed", "Windowed", "A normal window you can move and resize."},
                             {"borderless", "Borderless full screen", "Covers the whole monitor. Switching to another window is smooth."},
                             {"fullscreen", "Full screen", "Covers it exactly, so the graphics driver may take the screen over: a "
                                                           "little less delay, but it can blink when you switch windows."}}});
    display.rows.push_back({"Window size", "", kWinSize, "The window's size in Windowed mode.", {}});
    display.rows.push_back({"Aspect ratio", "display.aspect", kChoice, "The shape of the game's picture.",
                            {{"16:9", "16:9 widescreen", "The game's own widescreen mode."},
                             {"4:3", "4:3", "The picture of a standard TV, with bars at the sides."}}});
    display.rows.push_back({"V-sync", "display.vsync", kToggle, "Wait for the monitor's refresh: no tearing.", {}});
    display.rows.push_back({"V-sync lock", "display.vsync_lock", kChoice,
                            "With V-sync on, each frame is timed to the monitor's refresh. It helps some PCs and not others.",
                            {{"auto", "Auto", "For now the same as Off: on some PCs we tested it made the picture less even."},
                             {"on", "On", "On with V-sync on, under Wine too. Keep it if the picture is smoother."},
                             {"off", "Off", "As before 0.6.2: the launcher's Frame rate setting decides (the Wii's 59.94 by default)."}}});
    display.rows.push_back({"Button prompts", "display.button_prompts", kChoice, "The buttons the game's prompts show (Press 2 to Start, OK, Back).",
                            {{"auto", "Your buttons", "The key or controller button you use for it, on the keyboard or the controller you used last."},
                             {"wii", "Wii buttons", "The Wii Remote's buttons, as in the original."}}});
    if (g_monitors > 1) {
        Row m{"Monitor", "display.monitor", kChoice, "The monitor the game opens on.", {}};
        static char names[8][16], vals[8][4];
        for (int i = 0; i < g_monitors && i < 8; i++) {
            snprintf(names[i], sizeof names[i], i ? "Monitor %d" : "Main monitor", i + 1);
            snprintf(vals[i], sizeof vals[i], "%d", i);
            m.choices.push_back({vals[i], names[i], ""});
        }
        display.rows.push_back(m);
    }
    Tab graphics{"Graphics", {}};
    // Auto: what it comes to here, for the graphics the game draws with (lib/presets.h AutoIs, lib/gpuclass.h).
    static std::string autoEffect;
    {
        const std::string gpuName = gpu::ShortName(host_gpu_name());
        autoEffect = preset::AutoIs(host_gpu_name()) == preset::BALANCED ? "Balanced" : "Medium";
        autoEffect += gpuName.empty() ? ", picked for this PC." : ", picked for this PC (" + gpuName + ").";
    }
    graphics.rows.push_back({"Preset", kPresetKey, kChoice, "Sets several of the rows below together.",
                             {{"auto", "Auto", autoEffect.c_str()},
                              {"low", "Low", "The Wii's own resolution and art: for slower PCs."},
                              {"balanced", "Balanced", "Medium's look, the 3D drawn at 720p: smooth on built-in graphics."},
                              {"medium", "Medium", "Drawn at your window's size."},
                              {"high", "High", "Medium with 4x anti-aliasing and the sharpest ground."},
                              {"custom", "Custom", "Your own mix of the rows below."}}});
    graphics.rows.push_back({"Render resolution", "graphics.internal_scale", kChoice, "How sharp the 3D picture is drawn.",
                             {{"auto", "Auto", "Your window's size; 720p on Intel's built-in graphics, for a smooth race."},
                              {"window", "Match the window", "Drawn at your window's full size: the sharpest."},
                              {"1", "1x (480p)", "The Wii's own resolution."},
                              {"1.5", "1.5x (720p)", "One and a half times the Wii's resolution: sharp and light."},
                              {"2", "2x (960p)", "Twice the Wii's resolution."},
                              {"3", "3x (1440p)", "Three times the Wii's resolution."},
                              {"4", "4x (1920p)", "Four times the Wii's resolution: needs a strong GPU."}}});
    graphics.rows.push_back({"Anti-aliasing", "graphics.msaa", kChoice, "Smooths the jagged edges of trucks, trees and hills.",
                             {{"0", "Off", "The Wii's own edges."},
                              {"2", "2x MSAA", "Lightly smoothed edges."},
                              {"4", "4x MSAA", "Smooth edges; a good balance."},
                              {"8", "8x MSAA", "The smoothest edges: needs a strong GPU."}}});
    graphics.rows.push_back({"Texture filtering", "graphics.texture_filter", kChoice, "How textures look at a distance and at an angle.",
                             {{"auto", "Auto", "Anisotropic 4x on Intel's built-in graphics, 16x on everything else."},
                              {"game", "As the game sets it", "The Wii's own filtering."},
                              {"bilinear", "Bilinear", "Smooth, but the detail changes in visible steps far away."},
                              {"trilinear", "Trilinear", "Smooth, with no steps far away."},
                              {"aniso4", "Anisotropic 4x", "Nearly as sharp as 16x, and faster on graphics built into the processor."},
                              {"aniso16", "Anisotropic 16x", "The sharpest roads and ground at an angle."}}});
    graphics.rows.push_back({"Menu and HUD art", "graphics.ui_filter", kChoice, "How menus, the HUD and text look in a big window.",
                             {{"game", "As the game draws it", "The Wii's own 480p art, scaled as it is."},
                              {"smooth", "Smooth", "Upscaled smoothly when the game starts."},
                              {"sharp", "Sharp", "Upscaled with crisp text and outlines (the default)."}}});
    graphics.rows.push_back({"Show frame rate", "graphics.show_fps", kToggle, "New pictures per second, in the top left corner of the screen.", {}});
    graphics.rows.push_back({"Enhanced files", "graphics.enhanced_assets", kToggle,
                             "Use the AI-enhanced intro video and your texture packs when they are there.", {}});
    graphics.rows.push_back({"Sharpen videos", "graphics.video_sharpen", kToggle,
                             "Sharpens the game's videos and scales them up smoothly, live (no waiting).", {}});
    Tab audio{"Audio", {}};
    audio.rows.push_back({"Volume", "audio.master", kSlider, "The game's overall volume.", {}, 0, 100, 5});
    audio.rows.push_back({"Mute in the background", "audio.mute_unfocused", kToggle,
                          "Silence while another window is in front (games started from the launcher).", {}});
    {
        // Output device: the list the launcher shows (lib/audiodev.h), switched live. Strings live as long as the menu.
        static std::vector<AudioDev> devs;
        static std::vector<std::string> labels, effects;
        devs = AudioDev_List();
        bool wine = AudioDev_UnderWine();
        int screen = AudioDev_WineAlsaNames(devs) ? AudioDev_ScreenOutput(devs) : -1, pref = AudioDev_PreferredId();
        std::string prefName;
        for (auto& d : devs)
            if ((int)d.id == pref) prefName = d.name;
        int dflt = AudioDev_GameChoice(devs, "default", wine);
        labels.clear();
        effects.clear();
        labels.reserve(devs.size() + 1);
        effects.reserve(devs.size() + 1);
        labels.push_back("System default");
        const int lin = AudioDev_ServerMissing(devs, wine) ? AudioDev_LinuxDefault(devs) : -1;
        if (dflt >= 0 && dflt == lin)
            effects.push_back("Plays on " + devs[dflt].name + ", the system's default output (asked from Linux: Wine "
                              "can't reach the sound settings directly here).");
        else if (dflt >= 0)
            effects.push_back("Plays on " + devs[dflt].name + ", your screen's own sound (Wine can't reach the system's "
                              "sound settings here).");
        else if (AudioDev_ServerMissing(devs, wine))
            effects.push_back("Plays on " + (prefName.empty() ? std::string("device 0") : prefName) +
                              ". Wine can't reach the system's sound settings, so this may not be your TV: test it.");
        else
            effects.push_back(prefName.empty() ? std::string("The output your system's sound settings chose.")
                                               : "Plays on " + prefName + ", your system's choice.");
        for (size_t i = 0; i < devs.size(); i++) {
            std::string n = devs[i].name;
            if (n.compare(0, 15, "Speakers (Out: ") == 0 && n.back() == ')') n = n.substr(15, n.size() - 16);  // Wine's ALSA names
            labels.push_back(n + ((int)i == screen ? " (your screen)" : ""));
            effects.push_back("Plays on " + devs[i].name + ".");
        }
        Row o{"Output device", "audio.device", kChoice, "Where the sound goes. Switches at once; press Test sound to check.", {}};
        o.choices.push_back({"default", labels[0].c_str(), effects[0].c_str()});
        for (size_t i = 0; i < devs.size(); i++)
            o.choices.push_back({devs[i].name.c_str(), labels[i + 1].c_str(), effects[i + 1].c_str()});
        audio.rows.push_back(o);
        audio.rows.push_back({"Test sound", "", kAction, "Plays a short chime on the output above. Silent? Choose another output.",
                              {}, 0, 0, 0, aTestSound});
    }
    Tab controls{"Controls", {}};
    controls.rows.push_back({"Controllers", "", kInfo, "What the game sees, live. Player 1 also has the keyboard. "
                             "Plug in or switch on a pad and it shows here within a second.", {}});
    controls.rows.push_back({"What each button does", "", kButtons, "Change them in the launcher: Settings > Controls.", {}});
    controls.rows.push_back({"Back = Nice Crash menu", "controls.back_menu", kToggle,
                             "On: Back opens this menu, like holding Start. Off: Back opens the Wii HOME menu (the original game's own menu); the launcher can give that to another button.", {}});
    controls.rows.push_back({"Steer with", "controls.steer_source", kChoice, "What turns the truck.",
                             {{"stick", "Stick", "The left stick and the keys steer."},
                              {"motion", "Tilt the pad", "Press L3 + R3 (both sticks in) to set how you hold the pad as level. PS4 pad or Switch 2 Pro (USB): tilt it like a wheel to steer, its front down or up to lean."}}});
    controls.rows.push_back({"Rumble", "controls.rumble", kToggle, "Controller vibration when the truck hits and lands.", {}});
    controls.rows.push_back({"Nintendo button layout", "controls.nintendo_layout", kToggle,
                             "Switch 2 Pro: the button printed A acts as A. Off: by position, like an Xbox pad.", {}});
    controls.rows.push_back({"Hide doubled pads", "controls.hide_doubles", kToggle,
                             "One pad drives two players (DS4Windows, Steam)? On: other pads are ignored while an Xbox-type pad is connected.", {}});
    controls.rows.push_back({"Keyboard in Versus", "controls.keyboard_versus", kChoice,
                             "Two players with one controller: which one the keyboard is. The controller is the other. Outside Versus both drive the same truck, as always.",
                             {{"0", "Off", "The keyboard and the first controller are both player 1."},
                              {"1", "Player 1", "The controller is player 2."},
                              {"2", "Player 2", "The controller is player 1."}}});
    controls.rows.push_back({"Stick dead zone", "controls.deadzone", kSlider,
                             "How far the stick moves before the truck steers. Raise it if the truck drifts.", {}, 0, 40, 5});
    controls.rows.push_back({"Invert steering", "controls.invert_steer", kToggle, "Swap left and right on the stick, a wheel or when tilting the pad.", {}});
    controls.rows.push_back({"Steering curve", "controls.steer_curve", kChoice, "How the stick and keys turn the truck.",
                             {{"smooth", "Smooth", "The original feel: the keys ease into a turn."},
                              {"linear", "Linear", "The keys turn fully at once; the stick as Smooth."},
                              {"sharp", "Sharp", "Small stick movements turn more; the keys turn at once."}}});
    controls.rows.push_back({"Steering sensitivity", "controls.tilt_sensitivity", kSlider,
                             "How far the truck turns for the same stick, key, tilt or wheel. 100 is the original. At 0 the truck doesn't steer.", {}, 0, 200, 10});
    controls.rows.push_back({"Wheel: full steering at", "controls.wheel_lock", kSlider,
                             "Steering wheels: how much of the wheel's turn steers fully. Lower: smaller movements turn more.", {}, 10, 100, 5});
    controls.rows.push_back({"Wheel: pedals", "controls.wheel_pedals", kChoice, "Steering wheels: which pedal does what.",
                             {{"auto", "Auto", "The wheel's usual accelerator and brake."},
                              {"swap", "Swapped", "If the brake pedal accelerates."},
                              {"one", "One axis", "Older wheels whose two pedals share an axis."}}});
    // The Wii Remote tab. Pairing and the full
    // test area are in the launcher's Wii Remote page; these settings are the same ones.
    Tab wii{"Wii Remote", {}};
    wii.rows.push_back({"Wii Remotes", "", kWiiInfo,
                        "Hold it sideways and turn it: the panel shows what the truck gets. How to pair one: the launcher's Wii Remote page.", {}});
    wii.rows.push_back({"Tilt to steer", "controls.wiimote_tilt", kToggle,
                        "On: tilt the remote like a wheel to steer; tip it back or forward to lean in the air. Off: its buttons only.", {}});
    wii.rows.push_back({"Full steering at", "controls.wiimote_lock", kSlider,
                        "How many degrees you turn the remote for full steering. 27 is the Wii's.", {}, 15, 60, 1});
    wii.rows.push_back({"Level", "controls.wiimote_level", kChoice, "Which way is level when you lean in the air.",
                        {{"held", "As I hold it", "Your grip as each race starts counts as level. Hold it still a moment as the race begins."},
                         {"wii", "As on the Wii", "Face up and flat is level. Held tipped toward you, the nose points up in the air."}}});
    wii.rows.push_back({"Extra dead zone", "controls.wiimote_deadzone", kSlider,
                        "Tenths of a degree that do nothing, on top of the Wii's own (about 4 degrees), for a shaky hand.", {}, 0, 50, 5});
    wii.rows.push_back({"Invert steering", "controls.wiimote_invert", kToggle, "The remote steers the other way. Other controllers aren't changed.", {}});
    Tab game{"Game", {}};
    game.rows.push_back({"Pause in the background", "game.pause_unfocused", kToggle,
                         "The game stops while another window is in front (games started from the launcher).", {}});
    game.rows.push_back({"Tab opens this menu", "game.menu_on_tab", kToggle, "Esc always opens it; Tab too when this is on.", {}});
    game.rows.push_back({"Screenshot key", "game.screenshot_key", kChoice, "Saves the picture as a PNG in Pictures\\Nice Crash.",
                         {{"F12", "F12", "Press F12 to save a screenshot."},
                          {"F11", "F11", "Press F11 to save a screenshot."},
                          {"PrintScreen", "Print Screen", "Press Print Screen to save a screenshot."},
                          {"none", "None", "No screenshot key."}}});
    Tab sys{"System", {}};
    Row r;
    sys.rows.push_back({"Resume", "", kAction, "Back to the game.", {}, 0, 0, 0, aResume});
    sys.rows.push_back({"Reset all settings", "", kAction, "Every setting on these pages back to its default.", {}, 0, 0, 0, aResetAll, true});
    sys.rows.push_back({"Open settings folder", "", kAction, "settings.ini, logs and saves.", {}, 0, 0, 0, aOpenFolder});
    sys.rows.push_back({"Measure performance", "", kAction,
                        "Back to the game and measure the next 60 s of play. The report goes in the logs folder.", {}, 0, 0, 0,
                        aMeasure});
    const char* l = getenv("NICECRASH_LAUNCHED");
    if (l && l[0] == '1')
        sys.rows.push_back({"Quit to launcher", "", kAction, "Close the game and go back to the Nice Crash launcher.", {}, 0, 0, 0, aQuitLauncher, true});
    sys.rows.push_back({"Quit game", "", kAction, "Close Nice Crash. Progress since the game last saved is lost.", {}, 0, 0, 0, aQuitGame, true});
    g_tabsHaveWii = WiiTabWanted();
    if (g_tabsHaveWii) g_tabs = {display, graphics, audio, controls, wii, game, sys};
    else g_tabs = {display, graphics, audio, controls, game, sys};
}

// ---- values ----
const struct {
    int w, h;
} kSizes[] = {{1280, 720}, {1600, 900}, {1920, 1080}, {2560, 1440}, {3840, 2160}};

bool IsPreset(const Row& r) { return r.key && !strcmp(r.key, kPresetKey); }
int ChoiceIndex(const Row& r) {
    if (IsPreset(r)) return preset::Current();
    std::string v = settings::Get(r.key);
    for (size_t i = 0; i < r.choices.size(); i++)
        if (v == r.choices[i].value) return (int)i;
    if (!strcmp(r.key, "audio.device")) {  // a cut or older name: the device the game matched it to (looked up once)
        static std::string lastV;
        static int lastI = 0;
        if (v == lastV) return lastI;
        lastV = v;
        lastI = 0;
        std::vector<AudioDev> devs = AudioDev_List();
        int f = AudioDev_Find(devs, v);
        for (size_t i = 0; f >= 0 && i < r.choices.size(); i++)
            if (devs[f].name == r.choices[i].value) lastI = (int)i;
        return lastI;
    }
    return 0;
}
int SizeIndex() {
    const HostCfg& c = host_cfg();
    for (int i = 0; i < 5; i++)
        if (kSizes[i].w == c.windowW && kSizes[i].h == c.windowH) return i;
    return -1;
}

void Applied(const char* key) {
    host_cfg_reload();
    if (key && Settings_NeedsRestart(key)) g_restartChanged = true;
    if (!key || !strncmp(key, "display.", 8)) sdk_vi_apply_display();
    if (key && !strcmp(key, "audio.device")) sdk_ax_set_device(settings::Get("audio.device").c_str());
}

void SetPreset(int p) {
    std::string was[preset::KEYS];
    for (int i = 0; i < preset::KEYS; i++) was[i] = settings::Get(preset::Of(i).key);
    preset::Apply(p);
    for (int i = 0; i < preset::KEYS; i++)
        if (was[i] != settings::Get(preset::Of(i).key)) Applied(preset::Of(i).key);
}

void Change(Row& r, int dir) {
    if (Settings_PrepareEdit() && r.kind == kWinSize) host_cfg_reload();  // SizeIndex uses the cached dimensions
    if (IsPreset(r)) {
        int c = preset::Current(), n = preset::COUNT;
        SetPreset(c == preset::CUSTOM ? (dir > 0 ? 0 : n - 1) : (c + dir + n) % n);
        return;
    }
    switch (r.kind) {
    case kChoice: {
        int n = (int)r.choices.size(), i = (ChoiceIndex(r) + dir + n) % n;
        Settings_Set(r.key, r.choices[i].value);
        Applied(r.key);
        break;
    }
    case kToggle:
        Settings_SetInt(r.key, Settings_GetInt(r.key) ? 0 : 1);
        Applied(r.key);
        break;
    case kSlider: {
        int v = Settings_GetInt(r.key) + dir * r.step;
        v = v < r.lo ? r.lo : v > r.hi ? r.hi : v;
        Settings_SetInt(r.key, v);
        Applied(r.key);
        break;
    }
    case kWinSize: {
        int i = SizeIndex();
        i = i < 0 ? 0 : (i + dir + 5) % 5;
        Settings_SetInt("display.window_width", kSizes[i].w);
        Settings_SetInt("display.window_height", kSizes[i].h);
        Applied("display.window_width");
        break;
    }
    default:
        break;
    }
}

void ResetRow(Row& r) {
    if (r.kind == kWinSize) {
        Settings_Reset("display.window_width");
        Settings_Reset("display.window_height");
        Applied("display.window_width");
    } else if (IsPreset(r)) {
        SetPreset(preset::AUTO);
    } else if (r.key && r.key[0]) {
        Settings_Reset(r.key);
        Applied(r.key);
    }
}

// "Quit to launcher" and "Quit game". The launcher that started the game is usually still there, hidden or minimised:
// it is told to come back (a second one would only poke it and leave), and it ends the game itself if this process
// hangs on the way out. On Batocera it did: a black screen, with the game still there.
[[noreturn]] void EndFromMenu(NiceCrashEnd how) {
    Settings_FlushWithRetry();  // The background writer cannot retry after ExitProcess.
    fprintf(stderr, "[menu] %s\n",
            how == NC_TO_LAUNCHER ? "quit to launcher" : how == NC_EXIT_ALL ? "Select + Start held: exit" : "quit game");
    if (HWND w = FindWindowW(L"NiceCrashLauncher", nullptr)) {
        DWORD pid = 0;
        GetWindowThreadProcessId(w, &pid);
        AllowSetForegroundWindow(pid);
        PostMessageW(w, RegisterWindowMessageW(NICECRASH_END_MSG), how, 0);
    } else if (how == NC_TO_LAUNCHER) {
        char exe[MAX_PATH];
        GetModuleFileNameA(nullptr, exe, sizeof exe);
        std::string dir = exe;
        dir.resize(dir.find_last_of("\\/") + 1);
        std::string launcher = dir + "NiceCrash.exe";
        ShellExecuteA(nullptr, "open", launcher.c_str(), nullptr, dir.c_str(), SW_SHOWNORMAL);
    }
    if (getenv("NICECRASH_TEST_HANGEXIT")) Sleep(INFINITE);  // test hook: the launcher has to end us
    sdk_input_shutdown();
    fflush(nullptr);
    // Under Wine, ExitProcess can hang while the audio and GL libraries unload: end without unloading them. Everything
    // worth keeping is already written (settings above, saves as the game makes them).
    HMODULE nt = GetModuleHandleA("ntdll.dll");
    if (nt && GetProcAddress(nt, "wine_get_version")) TerminateProcess(GetCurrentProcess(), 0);
    ExitProcess(0);
}

void Close() { g_open = false; }

void Activate(Row& r) {
    if (r.kind != kAction) {
        Change(r, 1);
        return;
    }
    if (r.confirm && !g_armed) {
        g_armed = true;
        return;
    }
    g_armed = false;
    switch (r.action) {
    case aResume:
        Close();
        break;
    case aTestSound:
        sdk_ax_chime();
        break;
    case aMeasure:
        sdk_perf_start(60);
        Close();
        break;
    case aResetAll:
        for (const char* s : {"display", "graphics", "audio", "controls", "game"}) Settings_ResetSection(s);
        Applied(nullptr);
        break;
    case aOpenFolder: {
        std::string dir = Settings_Path();
        size_t k = dir.find_last_of("\\/");
        if (k != std::string::npos) dir.resize(k);
        ShellExecuteA(nullptr, "open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        break;
    }
    case aQuitLauncher:
        EndFromMenu(NC_TO_LAUNCHER);
    case aQuitGame:
        EndFromMenu(NC_QUIT_GAME);
    default:
        break;
    }
}

// ---- input ----
std::vector<unsigned> g_keys;  // WM_KEYDOWN while open (auto-repeat included)
enum Cmd { cNone, cUp, cDown, cLeft, cRight, cTabPrev, cTabNext, cActivate, cBack, cDefault };

Cmd KeyCmd(unsigned vk) {
    switch (vk) {
    case VK_UP: case 'W': return cUp;
    case VK_DOWN: case 'S': return cDown;
    case VK_LEFT: case 'A': return cLeft;
    case VK_RIGHT: case 'D': return cRight;
    case 'Q': return cTabPrev;
    case 'E': return cTabNext;
    case VK_RETURN: case VK_SPACE: case '2': return cActivate;
    case VK_ESCAPE: case VK_BACK: case '1': return cBack;
    case VK_TAB: return host_cfg().menuOnTab ? cBack : cNone;
    case 'R': return cDefault;
    }
    return cNone;
}

void Run(Cmd c) {
    Tab& t = g_tabs[g_tab];
    int n = (int)t.rows.size();
    int& sel = g_sel[g_tab];
    if (c != cActivate && c != cNone) g_armed = false;
    switch (c) {
    case cUp: sel = (sel + n - 1) % n; break;
    case cDown: sel = (sel + 1) % n; break;
    case cLeft: if (t.rows[sel].kind != kAction) Change(t.rows[sel], -1); break;
    case cRight: if (t.rows[sel].kind != kAction) Change(t.rows[sel], 1); break;
    case cTabPrev: g_tab = (g_tab + (int)g_tabs.size() - 1) % (int)g_tabs.size(); break;
    case cTabNext: g_tab = (g_tab + 1) % (int)g_tabs.size(); break;
    case cActivate: Activate(t.rows[sel]); break;
    case cBack: Close(); break;
    case cDefault: ResetRow(t.rows[sel]); break;
    default: break;
    }
}

// Pad: edges, with repeat for the directions (0.4 s, then every 90 ms).
unsigned g_padPrev, g_padIgnore;
DWORD g_repeatAt;
void PadInput() {
    unsigned b = sdk_input_menu_pad();
    sdk_input_exit_combo(4, b);
    b &= ~g_padIgnore;  // the buttons held when the menu opened, until let go
    g_padIgnore &= sdk_input_menu_pad();
    unsigned edge = b & ~g_padPrev;
    unsigned dirs = b & (0x1 | 0x2 | 0x4 | 0x8 | 0x10000 | 0x20000 | 0x40000 | 0x80000);
    DWORD now = GetTickCount();
    if (edge) {
        g_padLast = true;
        g_repeatAt = now + 400;
    } else if (dirs && now >= g_repeatAt) {
        edge |= dirs;
        g_repeatAt = now + 90;
    }
    g_padPrev = b;
    if (edge & (0x1 | 0x10000)) Run(cUp);
    if (edge & (0x2 | 0x20000)) Run(cDown);
    if (edge & (0x4 | 0x40000)) Run(cLeft);
    if (edge & (0x8 | 0x80000)) Run(cRight);
    if (edge & (0x100 | 0x100000)) Run(cTabPrev);
    if (edge & (0x200 | 0x200000)) Run(cTabNext);
    if (edge & 0x1000) Run(cActivate);
    if (edge & (0x2000 | 0x10)) Run(cBack);
    if (edge & 0x8000) Run(cDefault);
}

// Mouse: click a tab, click a row (selects it), click the left/right half of a value; wheel scrolls.
bool g_mousePrev;
struct Hit {
    float x, y, w, h;
    int tab, row, side;  // side: -1 left half of the value, 1 right half, 0 the label
};
std::vector<Hit> g_hits;
void MouseInput() {
    HWND hw = (HWND)sdk_vi_hwnd();
    bool down = GetForegroundWindow() == hw && (GetAsyncKeyState(VK_LBUTTON) & 0x8000);
    bool click = down && !g_mousePrev;
    g_mousePrev = down;
    if (!click) return;
    POINT p;
    GetCursorPos(&p);
    ScreenToClient(hw, &p);
    float mx = (p.x - g_ox) / g_s, my = (p.y - g_oy) / g_s;
    for (const Hit& h : g_hits)
        if (mx >= h.x && mx < h.x + h.w && my >= h.y && my < h.y + h.h) {
            g_padLast = false;
            if (h.row < 0) {
                g_tab = h.tab;
            } else {
                bool same = g_sel[g_tab] == h.row;
                g_sel[g_tab] = h.row;
                Row& r = g_tabs[g_tab].rows[h.row];
                if (h.side) Change(r, h.side);
                else if (r.kind == kAction && (same || !r.confirm)) Activate(r);
            }
            return;
        }
}

// ---- test script ----
struct TestCmd {
    std::string cmd;
};
std::vector<std::string> g_test;
size_t g_testAt;
int g_testOpenAt = -1;
void LoadTest() {
    static bool done;
    if (done) return;
    done = true;
    const char* s = getenv("NICECRASH_MENUTEST");
    if (!s) return;
    g_testOpenAt = atoi(s);
    const char* c = strchr(s, ':');
    if (!c) return;
    std::string rest = c + 1, cur;
    for (char ch : rest + ",") {
        if (ch == ',') {
            if (!cur.empty()) g_test.push_back(cur);
            cur.clear();
        } else {
            cur += ch;
        }
    }
}

void SaveShot(const char* path) {
    std::vector<unsigned char> px((size_t)g_winW * g_winH * 3);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadBuffer(GL_BACK);
    glReadPixels(0, 0, g_winW, g_winH, GL_BGR_EXT, GL_UNSIGNED_BYTE, px.data());
    FILE* f = fopen(path, "wb");
    if (!f) return;
    int stride = (g_winW * 3 + 3) & ~3;
    BITMAPFILEHEADER fh{};
    BITMAPINFOHEADER ih{};
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof fh + sizeof ih;
    fh.bfSize = fh.bfOffBits + stride * g_winH;
    ih.biSize = sizeof ih;
    ih.biWidth = g_winW;
    ih.biHeight = g_winH;
    ih.biPlanes = 1;
    ih.biBitCount = 24;
    fwrite(&fh, sizeof fh, 1, f);
    fwrite(&ih, sizeof ih, 1, f);
    std::vector<unsigned char> row(stride);
    for (int y = 0; y < g_winH; y++) {
        memcpy(row.data(), &px[(size_t)y * g_winW * 3], g_winW * 3);
        fwrite(row.data(), stride, 1, f);
    }
    fclose(f);
    fprintf(stderr, "[menu] saved %s\n", path);
}

const char* g_pendingShot;
std::string g_shotPath;
void TestStep() {
    if (g_testAt >= g_test.size() || g_frames % 8 != 7) return;
    const std::string& c = g_test[g_testAt++];
    if (c.rfind("SHOT=", 0) == 0) {
        g_shotPath = c.substr(5);
        g_pendingShot = g_shotPath.c_str();
        return;
    }
    static const struct {
        const char* n;
        Cmd c;
    } map[] = {{"UP", cUp}, {"DOWN", cDown}, {"LEFT", cLeft}, {"RIGHT", cRight}, {"Q", cTabPrev}, {"E", cTabNext},
               {"A", cActivate}, {"B", cBack}, {"ESC", cBack}, {"R", cDefault}};
    for (auto& m : map)
        if (c == m.n) Run(m.c);
}

// The button guide (sdk/padguide.cpp) in the panel's (x, y, w, h), design units: drawn again when the device, the
// bindings or the window's scale change. Drawn at least at the 1280x720 size, so in a small window it shrinks
// whole rather than being laid out again with unreadable text.
void DrawGuide(float x, float y, float w, float h) {
    static GLuint tex;
    static std::string drawn;
    PadGuideLook l;
    prompts_device(&l.keys, &l.ps, &l.psLayout);
    if (g_padLast && l.keys) l.keys = false;  // the menu was opened or driven by a pad
    l.nin = Settings_GetInt("controls.nintendo_layout") != 0;
    l.backMenu = Settings_GetInt("controls.back_menu") != 0;
    // The picture keeps its shape, as large as the space allows.
    const float a = padguide_aspect(l);
    float dw = w, dh = w / a;
    if (dh > h) dh = h, dw = h * a;
    const float sc = fmaxf(g_s, 1.0f);
    const int pw = (int)(dw * sc + 0.5f), ph = (int)(dh * sc + 0.5f);
    if (pw < 8 || ph < 8) return;
    const std::string state = padguide_state(l) + "@" + std::to_string(pw) + "x" + std::to_string(ph);
    if (!tex || state != drawn) {
        std::vector<u8> rgba;
        padguide_image(l, pw, ph, rgba);
        if (!tex) glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, 0x812F);  // GL_CLAMP_TO_EDGE
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812F);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, pw, ph, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
        drawn = state;
    }
    const float x0 = x + (w - dw) / 2;
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, tex);
    glColor4f(1, 1, 1, 1);
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0); glVertex2f(X(x0), Y(y));
    glTexCoord2f(1, 0); glVertex2f(X(x0 + dw), Y(y));
    glTexCoord2f(1, 1); glVertex2f(X(x0 + dw), Y(y + dh));
    glTexCoord2f(0, 1); glVertex2f(X(x0), Y(y + dh));
    glEnd();
}

// ---- drawing ----
// A Wii Remote is talking on player 1 with its tilt on: it steers (sdk/input.cpp, unless a stick or key is steering).
bool WiiSteering() {
    WiimoteState s;
    return host_cfg().wiimoteTilt && sdk_wiimote_read(0, &s) && s.haveAcc;
}

// A bar from -1 to 1, filled from the middle.
void WiiBar(float x, float y, float w, float v) {
    Rect(x, y, w, 8, kTrack);
    const float mid = x + w / 2, end = mid + (v < -1 ? -1 : v > 1 ? 1 : v) * w / 2;
    Rect(end < mid ? end : mid, y, fabsf(end - mid), 8, kBoost);
    Rect(mid - 1, y - 3, 2, 14, kFg);
}

// The Wii Remote tab's panel: each player's remote and battery, then remote 1's tilt as the truck gets it (the
// launcher's page draws the same with pictures of the remote).
float DrawWiiPanel(float x, float y, float w) {
    for (int c = 0; c < 4; c++) {
        WiimoteState s;
        std::string n = "Player " + std::to_string(c + 1) + ": ";
        const bool on = sdk_wiimote_read(c, &s);
        if (!sdk_wiimote_name(c)) n += "-";
        else if (!on) n += "Wii Remote, not answering";
        else {
            const int step = wiiproto::BatteryLevel(s.battery);
            n += std::string("Wii Remote, battery ") + (s.lowBattery || step <= 1 ? "low" : step <= 3 ? "half" : "good");
        }
        y += TextWrap(fHelp, n, x, y, w, sdk_wiimote_name(c) ? kTilt : kDim) + 4;
    }
    if (!sdk_wiimote_name(0) && sdk_wiimote_bar_mode3())
        y += TextWrap(fSmall,
                      "A DolphinBar is in mode 3 (a gamepad). To steer by tilt, press the bar's MODE button until it shows "
                      "mode 4 (or hold HOME on a remote synced to it and press Right). DolphinBar support should work, but "
                      "is untested.", x, y + 4, w, kDim) + 8;
    WiimoteState s;
    if (!sdk_wiimote_read(0, &s) || !s.haveAcc) return y;
    y += 12;
    const float turn = asinf(fmaxf(-1, fminf(1, -s.acc[2]))) * 57.29578f;
    const HostCfg h = host_cfg();
    float z = wiiproto::SteerZ(s.acc[2], h.wiimoteLock, h.wiimoteDead, h.wiimoteInvert) * h.tiltSens * (h.invertSteer ? -1.f : 1.f);
    const float st = h.wiimoteTilt ? wiiproto::TruckSteer(z) : 0, ln = h.wiimoteTilt ? wiiproto::GameLeanFrom(s.acc, sdk_wiimote_level(0)) : 0;
    char b[96];
    snprintf(b, sizeof b, "Turned %.0f\xC2\xB0 %s: steering %d%% %s", fabsf(turn), turn > 0.5f ? "right" : turn < -0.5f ? "left" : "",
             (int)lroundf(fabsf(st) * 100), st > 0.005f ? "right" : st < -0.005f ? "left" : "");
    y += TextWrap(fHelp, b, x, y, w, kFg) + 6;
    WiiBar(x, y, w, st);
    y += 22;
    snprintf(b, sizeof b, "Lean: %d%% %s", (int)lroundf(fabsf(ln) * 100), ln > 0.005f ? "nose up" : ln < -0.005f ? "nose down" : "");
    y += TextWrap(fHelp, b, x, y, w, kFg) + 6;
    WiiBar(x, y, w, ln);
    y += 22;
    if (!h.wiimoteTilt) y += TextWrap(fSmall, "Tilt to steer is off: the remote's buttons only.", x, y, w, kDim) + 4;
    return y;
}

void DrawValue(Row& r, float x, float y, float w, float h, bool sel) {
    float cy = y + (h - fRow.size * 1.33f) / 2;
    Col arrow = sel ? kGold : kDim;
    if (r.kind == kChoice || r.kind == kWinSize) {
        char buf[64];
        const char* label;
        if (r.kind == kWinSize) {
            snprintf(buf, sizeof buf, "%d \xC3\x97 %d", host_cfg().windowW, host_cfg().windowH);
            label = buf;
        } else {
            label = r.choices[ChoiceIndex(r)].label;
            // While a Wii Remote steers by its tilt, that is what turns the truck, whatever this row is set to.
            if (r.key && !strcmp(r.key, "controls.steer_source") && WiiSteering()) label = "Wii Remote (tilt)";
        }
        Text(fRow, "\xE2\x97\x80", x, cy + 2, arrow, sel ? 1 : 0.5f);
        Text(fRow, "\xE2\x96\xB6", x + w - 18, cy + 2, arrow, sel ? 1 : 0.5f);
        // A value wider than the box (a long sound device name) is cut with "..."; the panel shows it whole.
        std::string fit = label;
        float room = w - 48;
        if (TextW(fRow, fit.c_str()) > room) {
            while (fit.size() > 4 && TextW(fRow, (fit + "...").c_str()) > room) {
                fit.pop_back();
                while (!fit.empty() && ((unsigned char)fit.back() & 0xC0) == 0x80) fit.pop_back();  // whole UTF-8 characters
                if (!fit.empty() && (unsigned char)fit.back() >= 0xC0) fit.pop_back();
            }
            fit += "...";
        }
        float tw = TextW(fRow, fit.c_str());
        Text(fRow, fit.c_str(), x + (w - tw) / 2, cy, kFg);
    } else if (r.kind == kInfo) {
        std::string n = sdk_pad_name(0);
        if (n.empty())
            if (const char* wm = sdk_wiimote_name(0)) n = wm;  // one call: a drop between two gave null (a reviewer's find)
        if (n.empty()) n = "Keyboard";
        if (n.find(" (") != std::string::npos) n = n.substr(0, n.find(" ("));  // "(USB)" etc. in the panel
        if (n.size() > 28) n = n.substr(0, 27) + "...";
        float tw = TextW(fRow, n.c_str());
        Text(fRow, n.c_str(), x + w - tw, cy, kFg);
    } else if (r.kind == kWiiInfo) {
        const char* n = sdk_wiimote_name(0) ? "Wii Remote 1" : "None";
        Text(fRow, n, x + w - TextW(fRow, n), cy, sdk_wiimote_name(0) ? kFg : kDim);
    } else if (r.kind == kButtons) {
        const char* n = "See the picture";
        Text(fRow, n, x + w - TextW(fRow, n), cy, kDim);
    } else if (r.kind == kToggle) {
        bool on = Settings_GetInt(r.key) != 0;
        float pw = 92, px = x + w - pw;
        Rect(px, y + 12, pw, h - 24, on ? kGold : kTrack, on ? 1 : 0.9f, 0);
        const char* t = on ? "On" : "Off";
        Text(fRow, t, px + (pw - TextW(fRow, t)) / 2, cy, on ? kHill : kDim);
    } else if (r.kind == kSlider) {
        int v = Settings_GetInt(r.key);
        float bw = w - 70, frac = (float)(v - r.lo) / (float)(r.hi - r.lo);
        Rect(x, y + h / 2 - 4, bw, 8, kTrack);
        Rect(x, y + h / 2 - 4, bw * frac, 8, sel ? kGold : kTilt);
        Rect(x + bw * frac - 5, y + h / 2 - 12, 10, 24, kFg);
        char buf[16];
        snprintf(buf, sizeof buf, r.key && (strstr(r.key, "deadzone") || strstr(r.key, "wheel_lock")) ? "%d%%" : "%d", v);
        Text(fRow, buf, x + w - TextW(fRow, buf), cy, kFg);
    }
}

void Draw() {
    g_hits.clear();
    // Scrim: Night Plum, 94% at the left fading to 72% at the right, over the whole window.
    glDisable(GL_TEXTURE_2D);
    glBegin(GL_QUADS);
    glColor4f(kSkyTop.r, kSkyTop.g, kSkyTop.b, 0.94f);
    glVertex2f(0, 0);
    glColor4f(kSkyTop.r, kSkyTop.g, kSkyTop.b, 0.72f);
    glVertex2f((float)g_winW, 0);
    glVertex2f((float)g_winW, (float)g_winH);
    glColor4f(kSkyTop.r, kSkyTop.g, kSkyTop.b, 0.94f);
    glVertex2f(0, (float)g_winH);
    glEnd();

    // Top bar.
    float tx = Text(fTitle, "\xE2\x98\x85 ", 72, 18, kGold);
    tx += Text(fTitle, "NICE CRASH", 72 + tx, 18, kFg);
    Text(fTitle, "  \xC2\xB7  Paused", 72 + tx, 18, kDim);
    float x = 72, ty = 70;
    const bool wiiHints = g_padLast && g_menuWiiLast;
    const char* prevKey = wiiHints ? "-" : g_padLast ? "LB" : "Q";  // the remote's - (the menu font has no real minus sign)
    const char* nextKey = wiiHints ? "+" : g_padLast ? "RB" : "E";
    x += Text(fSmall, prevKey, x, ty + 6, kDim) + 18;
    for (size_t i = 0; i < g_tabs.size(); i++) {
        float w = TextW(fTab, g_tabs[i].name) + 36;
        bool act = (int)i == g_tab;
        if (act) {
            Rect(x, ty - 4, w, 40, kPanelHi, 1, 8);
            Rect(x + 6, ty + 34, w - 6, 3, kGold);
        }
        Text(fTab, g_tabs[i].name, x + 18 + (act ? 4 : 0), ty + 2, act ? kFg : kDim);
        g_hits.push_back({x, ty - 4, w, 40, (int)i, -1, 0});
        x += w + 6;
    }
    Text(fSmall, nextKey, x + 12, ty + 6, kDim);

    // Rows.
    Tab& t = g_tabs[g_tab];
    int n = (int)t.rows.size(), sel = g_sel[g_tab];
    if (sel >= n) sel = g_sel[g_tab] = n - 1;
    const int kVisible = 8;
    int& sc = g_scroll[g_tab];
    if (sel < sc) sc = sel;
    if (sel >= sc + kVisible) sc = sel - kVisible + 1;
    float ly = 132;
    for (int i = sc; i < n && i < sc + kVisible; i++) {
        Row& r = t.rows[i];
        bool s = i == sel;
        float rh = 54;
        bool danger = s && g_armed && r.confirm;
        Rect(72, ly, 700, rh, danger ? kRed : s ? kPanelHi : kPanel, s ? 1 : 0.85f);
        if (s) Rect(72, ly, 5, rh, danger ? kFg : kBoost);
        const char* label = danger ? (g_padLast ? "Press A again to confirm" : "Press Enter again to confirm") : r.label;
        float lw = Text(fRow, label, 96, ly + (rh - fRow.size * 1.33f) / 2, s ? (danger ? kFg : kGold) : kFg);
        if (r.key && r.key[0] && Settings_NeedsRestart(r.key)) {
            float bx = 96 + lw + 12;
            Rect(bx, ly + 17, TextW(fSmall, "Next start") + 14, 22, kAmber, 0.18f);
            Text(fSmall, "Next start", bx + 7, ly + 18, kAmber);
        }
        if (r.kind != kAction) {
            DrawValue(r, 72 + 700 - 330 - 18, ly, 330, rh, s);
            g_hits.push_back({72, ly, 700 - 330 - 18, rh, g_tab, i, 0});
            g_hits.push_back({72 + 700 - 330 - 18, ly, 165, rh, g_tab, i, -1});
            g_hits.push_back({72 + 700 - 165 - 18, ly, 183, rh, g_tab, i, 1});
        } else {
            g_hits.push_back({72, ly, 700, rh, g_tab, i, 0});
        }
        ly += rh + 8;
    }
    if (n > kVisible) {  // the scroll thumb
        float trackH = kVisible * 62.0f - 8, th = trackH * kVisible / n;
        Rect(62, 132 + trackH * sc / n, 3, th, kGold);
    }

    // Description panel.
    Row& r = t.rows[sel];
    float px = 820, pw = 384, py = 132;
    Rect(px, py, pw, 440, kPanel, 0.85f);
    Text(fRow, r.label, px + 22, py + 18, kGold);
    float yy = py + 56;
    yy += TextWrap(fHelp, r.help, px + 22, yy, pw - 44, kFg) + 10;
    if (r.kind == kInfo) {  // the Controllers list
        for (int c = 0; c < 4; c++) {
            std::string n = sdk_pad_name(c);
            if (const char* wm = sdk_wiimote_name(c)) n = n.empty() ? std::string(wm) : std::string(wm) + " + " + n;  // sdk/wiimote.cpp
            if (c == sdk_keys_player()) n = n.empty() ? "Keyboard" : n + " + keyboard";
            else if (n.empty()) n = "-";
            yy += TextWrap(fHelp, "Player " + std::to_string(c + 1) + ": " + n, px + 22, yy, pw - 44, n != "-" ? kTilt : kDim) + 4;
        }
        const char* m = sdk_hid_pad_name(0);
        yy += 6;
        yy += TextWrap(fSmall, WiiSteering() ? std::string("Tilt steering reads: Wii Remote 1")
                               : m        ? std::string("Tilt steering reads: ") + m
                                          : std::string("Tilt steering: no PS4 pad, Switch 2 Pro or Wii Remote found"),
                       px + 22, yy, pw - 44, kDim) + 6;
    }
    if (r.kind == kWiiInfo) yy = DrawWiiPanel(px + 22, yy, pw - 44);
    if (r.kind == kButtons) DrawGuide(px + 8, yy, pw - 16, py + 440 - 10 - yy);
    if (r.kind == kChoice) {
        const Choice& c = r.choices[ChoiceIndex(r)];
        if (c.effect && c.effect[0]) yy += TextWrap(fHelp, std::string(c.label) + ": " + c.effect, px + 22, yy, pw - 44, kTilt) + 10;
    }
    if (r.key && r.key[0]) {
        std::string def = Settings_Default(r.key);
        if (r.kind == kToggle) def = def == "1" ? "On" : "Off";
        if (r.kind == kChoice)
            for (auto& c : r.choices)
                if (def == c.value) def = c.label;
        if (IsPreset(r)) def = "Auto";
        Text(fSmall, ("Default: " + def).c_str(), px + 22, yy, kDim);
        yy += 24;
        bool restart = Settings_NeedsRestart(r.key);
        Text(fSmall, IsPreset(r) ? "Some of it takes effect next start" : restart ? "Takes effect next start" : "Applies now", px + 22, yy, restart ? kAmber : kDim);
        yy += 24;
        if (const char* env = Settings_OverriddenBy(r.key)) {
            yy += TextWrap(fSmall, std::string("Overridden for this run by ") + env, px + 22, yy, pw - 44, kRed);
        }
    }
    if (g_restartChanged) {
        Rect(px, py + 452, pw, 40, kAmber, 0.15f);
        Text(fSmall, "Some changes take effect when you next start the game.", px + 14, py + 463, kAmber);
    }

    // Hint bar.
    Rect(0, 656, 1280, 64, kHill, 0.6f);
    Text(fSmall, "Changes save to settings.ini as you make them", 72, 678, kDim);
    // A Wii Remote held sideways: its D-pad moves, - and + change category, 2 chooses, 1 resumes (no Default button).
    const char* hints = wiiHints ? "D-pad Select and Change    - + Category    2 OK    1 Resume"
                      : g_padLast ? "\xE2\x86\x91\xE2\x86\x93 Select    \xE2\x86\x90\xE2\x86\x92 Change    LB RB Category    Y Default    B Resume"
                                  : "\xE2\x86\x91\xE2\x86\x93 Select    \xE2\x86\x90\xE2\x86\x92 Change    Q E Category    R Default    Esc Resume";
    Text(fSmall, hints, 1280 - 72 - TextW(fSmall, hints), 678, kFg);
}

}  // namespace

bool sdk_menu_open() { return g_open; }

void sdk_menu_key(unsigned vk) { g_keys.push_back(vk); }

// sdk/vi.cpp, at each retrace: the test script's open time.
bool sdk_menu_test_wants_open() {
    LoadTest();
    if (g_testOpenAt >= 0 && (int)sdk_vi_retrace_count() >= g_testOpenAt) {
        g_testOpenAt = -1;
        return true;
    }
    return false;
}

void sdk_menu_begin() {
    rt_run([] { LoadGL(); });
    if (g_tabs.empty() || g_tabsHaveWii != WiiTabWanted()) {  // the Wii Remote tab came (or went, after a reset)
        const char* cur = g_tabs.empty() ? nullptr : g_tabs[g_tab].name;
        BuildRows();
        g_tab = 0;
        for (int i = 0; cur && i < (int)g_tabs.size(); i++)
            if (!strcmp(g_tabs[i].name, cur)) g_tab = i;
        memset(g_sel, 0, sizeof g_sel);
        memset(g_scroll, 0, sizeof g_scroll);
    }
    g_open = true;
    g_armed = false;
    g_frames = 0;
    g_keys.clear();
    g_padIgnore = sdk_input_menu_pad();  // the Start hold (or a held A) that opened it
    if (g_padIgnore) g_padLast = true;   // opened by a pad's Start or a Wii Remote's + held: its hints from the start
    g_padPrev = 0;
    g_mousePrev = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    // Swallow the key-up / repeat of the key that opened the menu.
    MSG m;
    while (PeekMessageA(&m, nullptr, WM_KEYDOWN, WM_KEYUP, PM_REMOVE)) {
    }
    fprintf(stderr, "[menu] open\n");
}

void sdk_fps_restart();
void sdk_menu_end() {
    sdk_fps_restart();
    Settings_Flush();
    sdk_input_swallow_held();
    gxr_state_dirty();
    fprintf(stderr, "[menu] closed\n");
}

// ---- graphics.show_fps: new pictures shown per second, in the top left corner ----
// The game's picture leaves 16 of 480 lines black above it; the counter fits in that strip, clear of the HUD.
static LARGE_INTEGER g_fpsT0, g_fpsPrev;
static int g_fpsCount, g_fpsValue = -1;
void sdk_fps_restart() { g_fpsT0.QuadPart = 0; }
// sdk/vi.cpp, after a screenshot: said in the corner for 2 s. It is drawn after the picture was saved, so it is never in it.
static std::string g_shotNote;
static DWORD g_shotAt;
void sdk_shot_note(bool ok) {
    g_shotNote = ok ? "Screenshot saved (Pictures\\Nice Crash)" : "The screenshot could not be saved";
    g_shotAt = GetTickCount();
}
const char* sdk_motion_note();  // sdk/motion.cpp
std::string sdk_perf_frame();  // sdk/perf.cpp: the performance report, its on-screen note  // after the menu or a pause: that time is not slowness

// sdk/vi.cpp, for each new picture, over it and before the swap (the default framebuffer is bound).
void sdk_fps_frame(int w, int h) {
    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    if (!g_fpsT0.QuadPart || now.QuadPart - g_fpsPrev.QuadPart > 2 * freq.QuadPart) {
        g_fpsT0 = now;
        g_fpsCount = 0;
    } else {
        g_fpsCount++;
        double s = (double)(now.QuadPart - g_fpsT0.QuadPart) / (double)freq.QuadPart;
        if (s >= 0.5) {
            g_fpsValue = (int)(g_fpsCount / s + 0.5);
            g_fpsT0 = now;
            g_fpsCount = 0;
        }
    }
    g_fpsPrev = now;
    std::string note = sdk_perf_frame();
    if (note.empty() && g_shotAt && GetTickCount() - g_shotAt < 2000) note = g_shotNote;
    if (note.empty()) note = sdk_input_note();  // "Player 1: PS4 pad (Bluetooth)" when controllers change
    if (note.empty())
        if (const char* m = sdk_motion_note()) note = m;  // "Tilt level set" after L3 + R3 (sdk/motion.cpp)
    if ((!host_cfg().showFps || g_fpsValue < 0) && note.empty()) return;
    char t[160];
    if (!host_cfg().showFps || g_fpsValue < 0) snprintf(t, sizeof t, "%s", note.c_str());
    else if (note.empty()) snprintf(t, sizeof t, "%d fps", g_fpsValue);
    else snprintf(t, sizeof t, "%d fps - %s", g_fpsValue, note.c_str());
    glPushAttrib(GL_ALL_ATTRIB_BITS);
    glViewport(0, 0, w, h);
    glDisable(GL_CULL_FACE);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_LIGHTING);
    glDisable(GL_FOG);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, w, h, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    g_s = fmaxf(fminf(w / 1280.0f, h / 720.0f), 0.8f);  // readable in a small window too
    g_ox = g_oy = 0;
    float tw = TextW(fFps, t);
    Rect(0, 0, tw + 16, fFps.h / g_s + 2, {0, 0, 0}, 0.6f);
    Text(fFps, t, 8, 1, kFg);
    glPopAttrib();
    gxr_state_dirty();
}

// One menu frame over the presented game picture (the default framebuffer is bound, sdk/vi.cpp swaps after).
// False once the menu has closed.
void sdk_menu_exit_all() { EndFromMenu(NC_EXIT_ALL); }

bool sdk_menu_frame(int w, int h) {
    g_winW = w;
    g_winH = h;
    g_s = fminf(w / 1280.0f, h / 720.0f);
    g_ox = (w - 1280.0f * g_s) / 2;
    g_oy = (h - 720.0f * g_s) / 2;
    std::vector<unsigned> keys;
    keys.swap(g_keys);
    for (unsigned vk : keys) {
        g_padLast = false;
        Run(KeyCmd(vk));
    }
    if (g_open) PadInput();
    if (g_open) MouseInput();
    if (g_open) TestStep();
    if (!g_open) return false;
    g_frames++;

    if (p_glBindFramebuffer) p_glBindFramebuffer(0x8D40 /* GL_FRAMEBUFFER */, 0);
    if (p_glUseProgram) p_glUseProgram(0);
    if (p_glBindVertexArray) p_glBindVertexArray(0);
    if (p_glActiveTexture) p_glActiveTexture(0x84C0 /* GL_TEXTURE0 */);
    glViewport(0, 0, w, h);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_LIGHTING);
    glDisable(GL_FOG);
    glDisable(GL_COLOR_LOGIC_OP);
    glColorMask(1, 1, 1, 1);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, w, h, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    Draw();
    glDisable(GL_BLEND);
    glColor4f(1, 1, 1, 1);
    if (g_pendingShot) {
        SaveShot(g_pendingShot);
        g_pendingShot = nullptr;
    }
    return true;
}
