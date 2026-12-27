// One fresh process per case. See locked_settings.py for the independent disk checks.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include "settings.h"

int main(int argc, char** argv) {
    const char* path = getenv("NICECRASH_SETTINGS_FILE");
    if (argc != 2 || !path || strcmp(path, "synthetic.ini") ||
        GetFileAttributesA("scratch.only") == INVALID_FILE_ATTRIBUTES) return 2;
    const std::string test = argv[1];
    const char* master = "audio.master";
    if (test == "healthy") {
        if (Settings_GetInt(master) != 25) return 3;
        Settings_SetInt(master, 80);
        Settings_FlushWithRetry();
        ExitProcess(Settings_Unsaved() ? 4 : 0);
    }
    if (test == "cached" && Settings_GetInt(master) != 25) return 5;
    // Deny the initial read, even in cases where the OS would allow replacement.
    HANDLE h = CreateFileA(path, GENERIC_READ, test == "held" ? 0 : FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return 6;
    if (test == "cached") Settings_Reload();
    const int first = Settings_GetInt(master);
    if (first != (test == "cached" ? 25 : 80)) return 7;
    if (test.compare(0, 5, "game-") == 0) Settings_Set("graphics.detected_gpu", "test_gpu");
    if (test == "game-toggle") Settings_SetInt("game.menu_on_tab", !Settings_GetInt("game.menu_on_tab"));
    else if (test == "game-left") Settings_SetInt(master, first - 5);
    else if (test == "held" || test == "done-edit") Settings_SetInt(master, 15);
    else if (test == "cached") Settings_SetInt(master, 80);
    else if (test == "game-return" || test == "done-return" || test == "reset" ||
             test == "section" || test == "mixed" || test == "late" || test == "background") {
        Settings_SetInt(master, first - 5);
        if (test == "reset") Settings_Reset(master);
        else if (test == "section") Settings_ResetSection("audio");
        else Settings_SetInt(master, Settings_GetInt(master) + 5);
        if (test == "mixed" || test == "late") Settings_SetInt("audio.music", 19);
    } else if (test != "game-exit" && test != "exit" && test != "done") return 8;

    if (test != "late") {
        Settings_Flush();
        Settings_Flush();  // same incident, including a retry while still locked
    }
    if (test == "held") {
        Settings_FlushWithRetry();
        ExitProcess(Settings_Unsaved() ? 0 : 9);  // OS releases h on exit
    }
    if (!CloseHandle(h)) return 10;
    if (test == "mixed") {
        FILE* f = fopen(path, "ab");  // another writer between the failed and successful merges
        if (!f || fputs("peer = newer\n", f) < 0 || fclose(f)) return 11;
    }
    if (test == "background") {
        for (int i = 0; i < 100 && Settings_GetInt(master) != 25; ++i) Sleep(50);
        ExitProcess(Settings_GetInt(master) == 25 ? 0 : 12);
    }
    Settings_FlushWithRetry();
    ExitProcess(Settings_Unsaved() ? 13 : 0);
}
