// zig c++ -std=c++17 -I lib tools/tests/settings_short_read_test.cpp lib/portconfig.cpp -o build/short.exe
// Run once in a fresh scratch directory on Windows with NICECRASH_SETTINGS_FILE=synthetic.ini.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <fstream>
#include <string>
#include "settings.h"
#include <vector>

static HANDLE locked = INVALID_HANDLE_VALUE;
static bool sawError;
static int CloseAfterRead(FILE* f) {
    int error = ferror(f);
    int rc = std::fclose(f);
    // Simulate the other process releasing its lock as soon as the failed merge read ends.
    if (locked != INVALID_HANDLE_VALUE && error) {
        sawError = true;
        UnlockFile(locked, 16384, 0, 1, 0);
        CloseHandle(locked);
        locked = INVALID_HANDLE_VALUE;
    }
    return rc;
}
#define fclose CloseAfterRead
#include "../../lib/settings.cpp"
#undef fclose

int main() {
    const char* file = getenv("NICECRASH_SETTINGS_FILE");
    if (!file || strcmp(file, "synthetic.ini")) return 2;
    HANDLE h = CreateFileA(file, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return 3;
    std::string text = "[audio]\nmaster = 25\n";
    while (text.size() < 16384) text += "# padding for the next read\n";
    text += "[future]\nkeep = another writer\n";
    DWORD n = 0;
    if (!WriteFile(h, text.data(), (DWORD)text.size(), &n, nullptr) || n != text.size()) return 4;
    if (Settings_GetInt("audio.master") != 25) return 5;
    // Allow opens and replacement. Only the read of the last block fails.
    if (!LockFile(h, 16384, 0, 1, 0)) return 6;
    FILE* f = fopen(file, "rb");
    if (!f) return 7;
    unsigned lines = 0;
    char line[4096];
    while (fgets(line, sizeof line, f)) ++lines;
    bool partial = lines > 0 && ferror(f);
    fclose(f);
    if (!partial) return 8;
    locked = h;
    Settings_SetInt("audio.master", 10);
    Settings_Flush();
    int pending = Settings_GetInt("audio.master");
    if (!sawError) return 9;

    Settings_Flush();
    Settings_Reload();
    std::ifstream input(file);
    std::string saved((std::istreambuf_iterator<char>(input)), {});
    bool kept = saved.find("keep = another writer") != std::string::npos;
    int result = Settings_GetInt("audio.master");
    printf("read error after %u lines, pending master %d, saved master %d, final section retained %d\n",
           lines, pending, result, kept);
    return !kept || pending != 10 || result != 10;
}
