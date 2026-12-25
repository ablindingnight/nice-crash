// Button mappings, shared by the launcher (which changes them) and the game (which reads them at start).
// Settings controls.key_<action> and controls.pad_<action>: comma-separated names ("2,Num2,Slash", "B,LT") or "none".
// Any of an action's buttons does it. Keyboard names are Windows virtual keys; pad names are XInput's.
// The D-pad, the sticks, Esc / Tab (the Nice Crash menu) and holding Start (the same menu) can't be remapped, so the
// menus always work from a pad.
#pragma once
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace bind {

enum Action { GAS, BRAKE, UP, DOWN, LEFT, RIGHT, LEAN, SPIN, RA, RB, PLUS, MINUS, HOME, COUNT };

struct Info {
    const char* id;
    const wchar_t* label;
    const wchar_t* fixedPad;  // not nullptr: the pad side can't be remapped, and this says what it is
};
inline const Info& Of(int a) {
    static const Info k[COUNT] = {
        {"gas", L"Accelerate, OK", nullptr},  {"brake", L"Brake, back", nullptr},
        {"up", L"Turbo, up", nullptr},        {"down", L"Down", L"D-pad"},
        {"left", L"Steer left", L"Stick, D-pad"}, {"right", L"Steer right", L"Stick, D-pad"},
        {"lean", L"Lean (+ up / down)", L"Stick up / down"},
        {"spin", L"Air spin (+ left / right)", nullptr}, {"a", L"Reset (Wii Remote A)", nullptr},
        {"b", L"Wii Remote B", nullptr},      {"plus", L"Pause (+)", nullptr},
        {"minus", L"Wii Remote −", nullptr}, {"home", L"Wii HOME menu", nullptr},
    };
    return k[a];
}
inline std::string SettingKey(bool pad, int a) { return std::string(pad ? "controls.pad_" : "controls.key_") + Of(a).id; }

struct Name {
    const char* name;
    unsigned code;
    const wchar_t* label;  // nullptr: the name as it is
};
// Letters and digits are their own names ("W", "2"); anything else unlisted is "vk<hex>".
inline const std::vector<Name>& KeyNames() {
    static const std::vector<Name> k = {
        // (no arrow signs: the launcher's fonts have none, and Wine shows a box)
        {"Up", 0x26, L"Up arrow"}, {"Down", 0x28, L"Down arrow"}, {"Left", 0x25, L"Left arrow"},
        {"Right", 0x27, L"Right arrow"},
        {"Space", 0x20, nullptr}, {"Enter", 0x0D, nullptr}, {"Backspace", 0x08, nullptr}, {"Shift", 0x10, nullptr},
        {"Ctrl", 0x11, nullptr}, {"Home", 0x24, nullptr}, {"End", 0x23, nullptr}, {"PageUp", 0x21, L"Page Up"},
        {"PageDown", 0x22, L"Page Down"}, {"Insert", 0x2D, nullptr}, {"Delete", 0x2E, nullptr},
        {"Num0", 0x60, L"Num 0"}, {"Num1", 0x61, L"Num 1"}, {"Num2", 0x62, L"Num 2"}, {"Num3", 0x63, L"Num 3"},
        {"Num4", 0x64, L"Num 4"}, {"Num5", 0x65, L"Num 5"}, {"Num6", 0x66, L"Num 6"}, {"Num7", 0x67, L"Num 7"},
        {"Num8", 0x68, L"Num 8"}, {"Num9", 0x69, L"Num 9"}, {"NumMultiply", 0x6A, L"Num *"},
        {"NumPlus", 0x6B, L"Num +"}, {"NumMinus", 0x6D, L"Num −"}, {"NumPeriod", 0x6E, L"Num ."},
        {"NumSlash", 0x6F, L"Num /"}, {"Semicolon", 0xBA, L";"}, {"Equals", 0xBB, L"="}, {"Comma", 0xBC, L","},
        {"Minus", 0xBD, L"−"}, {"Period", 0xBE, L"."}, {"Slash", 0xBF, L"/"}, {"Backquote", 0xC0, L"`"},
        {"LeftBracket", 0xDB, L"["}, {"Backslash", 0xDC, L"\\"}, {"RightBracket", 0xDD, L"]"}, {"Quote", 0xDE, L"'"},
        {"F1", 0x70, nullptr}, {"F2", 0x71, nullptr}, {"F3", 0x72, nullptr}, {"F4", 0x73, nullptr},
        {"F5", 0x74, nullptr}, {"F6", 0x75, nullptr}, {"F7", 0x76, nullptr}, {"F8", 0x77, nullptr},
        {"F9", 0x78, nullptr},
    };
    return k;
}
// XInput's button bits; the triggers take two bits it doesn't use.
enum : unsigned { PAD_START = 0x10, PAD_LT = 0x400, PAD_RT = 0x800 };
// A steering wheel's buttons that a pad has no name for (lib/wheel.h): "Wheel11" is its 11th, code WHEEL_FIRST + 10.
enum : unsigned { WHEEL_FIRST = 0x10000, WHEEL_COUNT = 32 };
inline bool WheelCode(unsigned c) { return c >= WHEEL_FIRST && c < WHEEL_FIRST + WHEEL_COUNT; }
inline const std::vector<Name>& PadNames() {
    static const std::vector<Name> k = {
        {"A", 0x1000, nullptr}, {"B", 0x2000, nullptr}, {"X", 0x4000, nullptr}, {"Y", 0x8000, nullptr},
        {"LB", 0x100, nullptr}, {"RB", 0x200, nullptr}, {"LT", PAD_LT, nullptr}, {"RT", PAD_RT, nullptr},
        {"LS", 0x40, L"LS click"}, {"RS", 0x80, L"RS click"}, {"Start", PAD_START, nullptr}, {"Back", 0x20, nullptr},
    };
    return k;
}

inline const Name* FindName(bool pad, const std::string& s) {
    for (auto& n : pad ? PadNames() : KeyNames())
        if (!_stricmp(n.name, s.c_str())) return &n;
    return nullptr;
}
// 0 = not a button (an unknown name is ignored).
inline unsigned Code(bool pad, const std::string& s) {
    if (const Name* n = FindName(pad, s)) return n->code;
    if (pad) {
        const int n = !_strnicmp(s.c_str(), "Wheel", 5) ? atoi(s.c_str() + 5) : 0;
        return n >= 1 && n <= (int)WHEEL_COUNT ? WHEEL_FIRST + n - 1 : 0;
    }
    if (s.size() == 1) {
        char c = s[0];
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ? (unsigned char)c : 0;
    }
    if (s.size() > 2 && !_strnicmp(s.c_str(), "vk", 2)) {
        unsigned v = (unsigned)strtoul(s.c_str() + 2, nullptr, 16);
        return v < 256 ? v : 0;
    }
    return 0;
}
inline std::string NameOf(bool pad, unsigned code) {
    for (auto& n : pad ? PadNames() : KeyNames())
        if (n.code == code) return n.name;
    if (pad) return WheelCode(code) ? "Wheel" + std::to_string(code - WHEEL_FIRST + 1) : "";
    if ((code >= 'A' && code <= 'Z') || (code >= '0' && code <= '9')) return std::string(1, (char)code);
    char b[8];
    snprintf(b, sizeof b, "vk%02X", code & 0xFF);
    return b;
}
inline std::vector<unsigned> Parse(bool pad, const std::string& list) {
    std::vector<unsigned> r;
    std::string t;
    for (size_t i = 0; i <= list.size(); i++) {
        char c = i < list.size() ? list[i] : ',';
        if (c == ' ') continue;
        if (c != ',') { t += c; continue; }
        unsigned v = Code(pad, t);
        bool dup = v == 0;
        for (unsigned o : r) dup |= o == v;
        if (!dup) r.push_back(v);
        t.clear();
    }
    return r;
}
// The defaults that came after players had set their own buttons: air spin's (v0.4.8) and the pad's Wii A, the
// race's Reset (v0.6.2). They must equal lib/settings.cpp's (tools/tests/bindings_late_test.cpp checks).
inline const char* LateDefault(bool pad, int a) {
    if (a == SPIN) return pad ? "Y" : "E";
    if (a == RA) return pad ? "RS" : "";  // the keyboard's Space was always there
    return "";
}
// Every action's buttons on that device. Where one of those later defaults is a button the player gave to
// something else, that stays and the newer job has none there. Only a button from the job's own later default
// gives way: a button the player chose for it (Wii A on Y before air spin existed) stays.
template <class Get>
std::vector<std::vector<unsigned>> Load(bool pad, Get setting) {
    std::vector<std::vector<unsigned>> all(COUNT);
    for (int a = 0; a < COUNT; a++)
        if (!(pad && Of(a).fixedPad)) all[a] = Parse(pad, setting(SettingKey(pad, a).c_str()));
    for (int late : {RA, SPIN}) {
        const std::vector<unsigned> dflt = Parse(pad, LateDefault(pad, late));
        std::vector<unsigned> left;
        for (unsigned c : all[late]) {
            bool taken = false, isDefault = false;
            for (int a = 0; a < COUNT; a++)
                if (a != late)
                    for (unsigned o : all[a]) taken |= o == c;
            for (unsigned d : dflt) isDefault |= d == c;
            if (!taken || !isDefault) left.push_back(c);
        }
        all[late] = left;
    }
    return all;
}
inline std::string Join(bool pad, const std::vector<unsigned>& v) {
    std::string r;
    for (unsigned c : v) r += (r.empty() ? "" : ",") + NameOf(pad, c);
    return r.empty() ? "none" : r;
}
inline std::wstring Label(bool pad, const std::vector<unsigned>& v) {
    std::wstring r;
    for (unsigned c : v) {
        std::string s = NameOf(pad, c);
        const Name* n = FindName(pad, s);
        if (!r.empty()) r += L",  ";
        r += n && n->label ? n->label : pad && WheelCode(c) ? L"Wheel " + std::to_wstring(c - WHEEL_FIRST + 1) : std::wstring(s.begin(), s.end());
    }
    return r.empty() ? L"None" : r;
}

// Keys with a job of their own: Tab and Esc (menu), the mouse buttons, Alt, the locks, the Windows keys, the
// screenshot keys.
inline bool KeyAllowed(unsigned vk) {
    return vk > 7 && vk < 255 && vk != 0x09 && vk != 0x1B && vk != 0x12 && vk != 0x14 && vk != 0x90 && vk != 0x91 &&
           vk != 0x5B && vk != 0x5C && vk != 0x5D && vk != 0x2C && !(vk >= 0x79 && vk <= 0x7B);
}
// Start is read as a tap (held, it opens the menu), so it can't be something you hold down while driving.
inline bool Fits(bool pad, int a, unsigned code) {
    if (pad) return !Of(a).fixedPad && !(code == PAD_START && (a == GAS || a == BRAKE || a == UP));
    return KeyAllowed(code);
}

// Makes `code` the one button for `a`. Whatever else used it loses it, and if that leaves it with nothing it gets
// a's old buttons (a swap). `all` holds every action's buttons on that device.
inline void Assign(bool pad, std::vector<std::vector<unsigned>>& all, int a, unsigned code) {
    std::vector<unsigned> old;
    for (unsigned c : all[a])
        if (c != code) old.push_back(c);
    all[a] = {code};
    for (int o = 0; o < COUNT; o++) {
        if (o == a) continue;
        std::vector<unsigned> left;
        for (unsigned c : all[o])
            if (c != code) left.push_back(c);
        if (left.size() == all[o].size()) continue;
        if (left.empty()) {
            for (unsigned c : old)
                if (Fits(pad, o, c)) left.push_back(c);
            old.clear();
        }
        all[o] = left;
    }
}

// The preset "Right trigger = gas": on the pad A and the right trigger accelerate, X and RB are the turbo.
// (Every other pad button stays as it is; the right trigger is taken from the turbo.)
inline void PresetRightTriggerGas(std::vector<std::vector<unsigned>>& pad) {
    pad[GAS] = {0x1000, PAD_RT};          // A, RT
    pad[UP] = {0x4000, 0x200};            // X, RB
    for (int a = 0; a < COUNT; a++) {
        if (a == GAS || a == UP) continue;
        std::vector<unsigned> keep;
        for (unsigned c : pad[a])
            if (c != PAD_RT && c != 0x4000 && c != 0x200 && c != 0x1000) keep.push_back(c);
        pad[a] = keep;
    }
}

}  // namespace bind
