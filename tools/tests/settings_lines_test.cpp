// zig c++ -std=c++17 -I lib tools/tests/settings_lines_test.cpp lib/settings.cpp lib/portconfig.cpp -o lines.exe
// Set NICECRASH_SETTINGS_FILE=synthetic.ini in a fresh empty scratch folder.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include "settings.h"
#include "portconfig.h"
#include "inilines.h"

static bool New(const char* path, const std::string& s) {
    HANDLE f = CreateFileA(path, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD n = 0;
    bool ok = WriteFile(f, s.data(), (DWORD)s.size(), &n, nullptr) && n == s.size();
    return CloseHandle(f) && ok;
}
int main() {
    const char* f = getenv("NICECRASH_SETTINGS_FILE");
    if (!f || strcmp(f, "synthetic.ini")) return 2;
    std::string value(8192, 'v');
    if (!New(f, "[audio]\n#" + std::string(4094, 'x') + "master=99\nMASTER=17\n"
                "[future]\nkeep=" + value + "\n[audio]\nmaster=92")) return 3;
    if (Settings_GetInt("audio.master") != 17 || settings::Get("future.keep") != value) return 4;
    Settings_Reset("audio.master");
    Settings_Flush();
    Settings_Reload();
    if (Settings_Unsaved() || Settings_IsSetInFile("audio.master") || settings::Get("future.keep") != value) return 5;
    portcfg::Values map;
    if (!New("map.ini", "\xEF\xBB\xBF" "disc=" + value + "\r\n#" + std::string(2046, 'x') +
                        "disc=fragment\nverified=0\nverified=1")) return 6;
    if (!portcfg::Read("map.ini", map) || map["disc"] != value || map["verified"] != "1") return 7;
    if (!New("bad.ini", "disc=partial\nx=" + std::string(1, '\0') + "skip")) return 8;
    if (portcfg::Read("bad.ini", map) || map["disc"] != value) return 9;
    std::string blank(inilines::MaxLines, '\n');
    if (!inilines::Fits(blank) || inilines::Fits(blank + "more")) return 10;
    return 0;
}
