// The later defaults (air spin, the pad's Wii A) against buttons players set before them (lib/bindings.h Load).
// From the port root:
//   zig c++ -std=c++17 -I lib tools/tests/bindings_late_test.cpp lib/settings.cpp lib/portconfig.cpp -o build/late.exe
//   build\late.exe   (prints each row; exit 0 = all as expected)
// The rows are settings.ini as a player may have it: unstored keys read their default from lib/settings.cpp.
#include <cstdio>
#include <map>
#include <string>
#include "bindings.h"
#include "settings.h"

static std::map<std::string, std::string> g_set;
static const char* Get(const char* k) {
    auto it = g_set.find(k);
    return it != g_set.end() ? it->second.c_str() : Settings_Default(k);
}
static int g_bad;
static void Row(bool pad, const char* what, const char* wantA, const char* wantSpin) {
    auto all = bind::Load(pad, Get);
    const std::string a = bind::Join(pad, all[bind::RA]), s = bind::Join(pad, all[bind::SPIN]);
    const bool ok = a == wantA && s == wantSpin;
    g_bad += !ok;
    printf("%s %-4s %-52s Wii A: %-6s air spin: %-6s (want %s / %s)\n", ok ? "ok  " : "BAD ", pad ? "pad" : "keys", what,
           a.c_str(), s.c_str(), wantA, wantSpin);
    g_set.clear();
}
int main() {
    // The later defaults here are the settings' own.
    for (bool pad : {true, false})
        for (int a : {bind::SPIN, bind::RA}) {
            const std::string want = bind::Join(pad, bind::Parse(pad, bind::LateDefault(pad, a)));
            const std::string have = bind::Join(pad, bind::Parse(pad, Settings_Default(bind::SettingKey(pad, a).c_str())));
            if (a == bind::RA && !pad) continue;  // the keyboard's Space is no later default
            g_bad += want != have;
            printf("%s %-4s default of %-20s %s (settings.cpp: %s)\n", want == have ? "ok  " : "BAD ", pad ? "pad" : "keys",
                   bind::SettingKey(pad, a).c_str(), want.c_str(), have.c_str());
        }
    Row(true, "nothing stored", "RS", "Y");
    g_set["controls.pad_a"] = "Y";
    Row(true, "pad_a = Y (before 0.4.8), pad_spin not stored", "Y", "none");
    g_set["controls.pad_a"] = "Y", g_set["controls.pad_spin"] = "none";
    Row(true, "pad_a = Y, pad_spin = none (0.4.8 to 0.6.0)", "Y", "none");
    g_set["controls.pad_spin"] = "RS";
    Row(true, "pad_spin = RS, pad_a not stored", "none", "RS");
    g_set["controls.pad_b"] = "RS";
    Row(true, "pad_b = RS, pad_a not stored", "none", "Y");
    g_set["controls.pad_a"] = "LB", g_set["controls.pad_minus"] = "none";
    Row(true, "pad_a = LB, pad_minus = none", "LB", "Y");
    Row(false, "nothing stored", "Space", "E");
    g_set["controls.key_a"] = "E";
    Row(false, "key_a = E (before 0.4.8), key_spin not stored", "E", "none");
    g_set["controls.key_gas"] = "E";
    Row(false, "key_gas = E, key_spin not stored", "Space", "none");
    printf(g_bad ? "%d BAD\n" : "all as expected\n", g_bad);
    return g_bad ? 1 : 0;
}
