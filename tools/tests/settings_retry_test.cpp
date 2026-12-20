// From the port root, compile with zig c++ -std=c++17 -I lib tools/tests/settings_retry_test.cpp lib/portconfig.cpp -o build/retry.exe
// Run in a scratch directory with NICECRASH_SETTINGS_FILE=synthetic.ini. No launcher or user profile is needed.
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

static bool failReads;
static int failures;
static FILE* OpenForTest(const char* path, const char* mode) {
    if (failReads && !strcmp(mode, "rb")) {
        ++failures;
        return nullptr;
    }
    return std::fopen(path, mode);
}
#define fopen OpenForTest
#include "../../lib/settings.cpp"
#undef fopen

int main() {
    const char* file = getenv("NICECRASH_SETTINGS_FILE");
    if (!file || strcmp(file, "synthetic.ini")) return 2;
    HANDLE fresh = CreateFileA(file, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (fresh == INVALID_HANDLE_VALUE) return 4;
    CloseHandle(fresh);
    std::ofstream(file) << "[audio]\nmaster = 25\n";
    if (Settings_GetInt("audio.master") != 25) return 3;
    std::ofstream(file) << "[audio]\nmaster = 25\n[future]\nkeep = other writer\n";
    failReads = true;
    Settings_SetInt("audio.master", 10);
    Settings_Flush();
    failReads = false;
    Settings_Flush();
    Settings_Reload();
    std::ifstream f(file);
    std::string saved((std::istreambuf_iterator<char>(f)), {});
    printf("failed reads %d\n%s", failures, saved.c_str());
    return failures == 0 || saved.find("keep = other writer") == std::string::npos || Settings_GetInt("audio.master") != 10;
}
