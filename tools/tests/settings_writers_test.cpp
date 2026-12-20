// zig c++ -std=c++17 -I lib tools/tests/settings_writers_test.cpp lib/portconfig.cpp -o build/writers.exe
// In a new scratch directory set NICECRASH_SETTINGS_FILE=synthetic.ini and start two copies:
// writers.exe first and writers.exe second. The second reports whether both edits survived.
// The first simulates a slow disk between writing the temporary file and replacing the old file.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>

static bool first;
static void SignalFile(const char* name) {
    HANDLE h = CreateFileA(name, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) ExitProcess(3);
    CloseHandle(h);
}
static void AwaitFile(const char* name) {
    for (int i = 0; i < 1500; ++i) {
        if (GetFileAttributesA(name) != INVALID_FILE_ATTRIBUTES) return;
        Sleep(10);
    }
    ExitProcess(4);
}
static BOOL WINAPI TestReplace(LPCSTR from, LPCSTR to, DWORD flags) {
    if (first) {
        SignalFile("ready");
        AwaitFile("proceed");
    }
    return MoveFileExA(from, to, flags);
}
#define MoveFileExA TestReplace
#include "../../lib/settings.cpp"
#undef MoveFileExA

int main(int argc, char** argv) {
    const char* file = getenv("NICECRASH_SETTINGS_FILE");
    if (!file || strcmp(file, "synthetic.ini") || argc != 2) return 2;
    if (!strcmp(argv[1], "first")) {
        first = true;
        SignalFile(file);
        Settings_SetInt("audio.master", 10);
        Settings_Flush();
        SignalFile("done");
        return 0;
    }
    if (strcmp(argv[1], "second")) return 2;
    AwaitFile("ready");
    Settings_SetInt("display.window_width", 960);
    Settings_Flush();
    SignalFile("proceed");
    AwaitFile("done");
    Settings_Flush();
    Settings_Reload();
    std::ifstream input(file);
    std::string saved((std::istreambuf_iterator<char>(input)), {});
    printf("%s", saved.c_str());
    return Settings_GetInt("audio.master") != 10 || Settings_GetInt("display.window_width") != 960;
}
