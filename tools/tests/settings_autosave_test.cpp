// zig c++ -std=c++17 -I lib tools/tests/settings_autosave_test.cpp lib/portconfig.cpp -o build/autosave.exe
// Run each case in a fresh scratch directory with NICECRASH_SETTINGS_FILE=synthetic.ini.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include "../../lib/settings.cpp"

static DWORD WINAPI ReleaseLater(void* file) {
    Sleep(500);
    CloseHandle(file);
    return 0;
}

int main(int argc, char** argv) {
    const char* file = getenv("NICECRASH_SETTINGS_FILE");
    if (!file || strcmp(file, "synthetic.ini") || argc != 2) return 2;
    HANDLE fresh = CreateFileA(file, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (fresh == INVALID_HANDLE_VALUE) return 3;
    CloseHandle(fresh);
    std::ofstream(file) << "[audio]\nmaster = 25\n";
    if (Settings_GetInt("audio.master") != 25) return 4;
    std::ofstream(file, std::ios::app) << "[future]\nkeep = other writer\n";

    DWORD longest = 0;
    if (!strcmp(argv[1], "mutex") || !strcmp(argv[1], "reads")) {
        FileMutex busy(file);
        if (!busy.h) return 5;
        Settings_SetInt("audio.master", 10);
        if (!strcmp(argv[1], "mutex")) {
            Sleep(3000);  // No further calls into settings until after the disk check.
        } else {
            DWORD start = GetTickCount();
            while (GetTickCount() - start < 3000) {
                DWORD before = GetTickCount();
                if (Settings_GetInt("audio.master") != 10) return 6;
                DWORD elapsed = GetTickCount() - before;
                if (elapsed > longest) longest = elapsed;
                Sleep(16);
            }
            printf("longest menu read %lu ms\n", longest);
        }
    } else if (!strcmp(argv[1], "file") || !strcmp(argv[1], "exit") || !strcmp(argv[1], "timeout")) {
        HANDLE busy = CreateFileA(file, GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (busy == INVALID_HANDLE_VALUE) return 7;
        Settings_SetInt("audio.master", 10);
        if (!strcmp(argv[1], "file")) {
            Sleep(3000);
            CloseHandle(busy);
        } else {
            bool release = !strcmp(argv[1], "exit");
            if (release) {
                HANDLE t = CreateThread(nullptr, 0, ReleaseLater, busy, 0, nullptr);
                if (!t) return 8;
                CloseHandle(t);
            }
            DWORD start = GetTickCount();
            Settings_FlushWithRetry();
            DWORD elapsed = GetTickCount() - start;
            printf("exit flush %lu ms\n", elapsed);
            if (elapsed > 1200) return 9;
            if (!release) {
                CloseHandle(busy);
                return elapsed < 800 || Settings_GetInt("audio.master") != 10;
            }
        }
    } else return 2;

    if (strcmp(argv[1], "exit")) Sleep(1500);
    std::ifstream input(file);
    std::string saved((std::istreambuf_iterator<char>(input)), {});
    printf("%s", saved.c_str());
    return longest > 200 || saved.find("master = 10") == std::string::npos ||
           saved.find("keep = other writer") == std::string::npos;
}
