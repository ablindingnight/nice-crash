// zig c++ -std=c++17 -I lib tools/tests/settings_infile_test.cpp lib/settings.cpp lib/portconfig.cpp -o infile.exe
// Set NICECRASH_SETTINGS_FILE=infile.ini in a fresh empty scratch folder. Settings_GetInFile gives the file's own
// value: not a default, not an environment override (the launcher's Controls reset puts the Wii Remote keys back
// with it, and must not save a default or an override into the file: second reader E).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include "settings.h"

int main() {
    const char* f = getenv("NICECRASH_SETTINGS_FILE");
    if (!f || strcmp(f, "infile.ini")) return 2;
    FILE* o = fopen(f, "wb");
    if (!o) return 3;
    fputs("[controls]\nwiimote_deadzone = 15\n", o);
    fclose(o);
    _putenv("NICECRASH_CONTROLS_WIIMOTE_DEADZONE=40");
    std::string v;
    if (!Settings_GetInFile("controls.wiimote_deadzone", &v) || v != "15") return printf("file value %s\n", v.c_str()), 4;
    if (strcmp(Settings_Get("controls.wiimote_deadzone"), "40")) return 5;  // the override still wins for reading
    if (Settings_GetInFile("controls.wiimote_lock", &v)) return 6;  // a default is not in the file
    puts("ok  Settings_GetInFile: the file's own value, no default, no override");
    return 0;
}
