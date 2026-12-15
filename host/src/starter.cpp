// "NiceCrash.exe" at the top of the release (tools/package/make_package.py): starts build\NiceCrash.exe, the
// launcher, with the same options, and waits for it, returning its exit code. It replaces "Start Nice Crash.cmd": a
// player double-clicks a program, not a script, and game launchers (Quiver Launcher, RecompLauncher), which guess the
// program to start from the top of the folder, find a real one there (a .cmd under Wine failed for players).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string>

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    wchar_t self[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(nullptr, self, MAX_PATH * 2);
    if (!n || n >= MAX_PATH * 2) return 1;
    std::wstring dir(self, n);
    dir.resize(dir.find_last_of(L"\\/") + 1);
    std::wstring build = dir + L"build\\", launcher = build + L"NiceCrash.exe";
    if (GetFileAttributesW(launcher.c_str()) == INVALID_FILE_ATTRIBUTES)  // an update cut off at the worst moment
        MoveFileW((dir + L"update.old\\build\\NiceCrash.exe").c_str(), launcher.c_str());
    if (GetFileAttributesW(launcher.c_str()) == INVALID_FILE_ATTRIBUTES) {
        MessageBoxW(nullptr, (L"build\\NiceCrash.exe is missing next to this program:\n" + dir +
                              L"\n\nUnzip the whole download again, keeping its folders.").c_str(),
                    L"Nice Crash", MB_ICONERROR);
        return 1;
    }
    // Everything after our own name on the command line goes along as it is.
    const wchar_t* line = GetCommandLineW();
    bool quoted = false;
    while (*line && (quoted || (*line != L' ' && *line != L'\t'))) {
        if (*line == L'"') quoted = !quoted;
        line++;
    }
    std::wstring cmd = L"\"" + launcher + L"\"" + line;
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(launcher.c_str(), &cmd[0], nullptr, nullptr, FALSE, 0, nullptr, build.c_str(), &si, &pi)) {
        MessageBoxW(nullptr, L"Couldn't start build\\NiceCrash.exe.", L"Nice Crash", MB_ICONERROR);
        return 1;
    }
    CloseHandle(pi.hThread);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    return (int)code;
}
