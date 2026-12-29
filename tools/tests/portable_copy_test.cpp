// The first portable run copies the profile's settings and saves into <install>\userdata (lib/portconfig.cpp, MakePortableDir).
// tools/tests/portable_copy.py runs this; not meant to be run by hand. portconfig.cpp is compiled in with two Windows calls
// wrapped. CopyFileW: with STOP_AT=<n> the process says "ready" at the n-th file copy (before it is made) and waits to be killed,
// as a power cut or a crash would. MessageBoxW: the dialog is not shown; it is counted (dialogs=), and DIALOG=cancel answers
// Cancel, anything else Retry after letting go of the file HOLD held. HOLD=<path> opens that file with no sharing first, so that
// copying it fails until it is let go. ENUM_FAIL=<text>: the first folder listing whose pattern contains it fails once
// (access denied), as a scanner or a sync program holding the folder would make it. PEER_AT=<n> with PEER_DIR=<folder>: at
// the n-th file copy another program's save appears in that folder. MUTEX_TIMEOUT=1: the first wait for the copy's mutex
// times out, as when another copy of the program is still busy.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
static int g_copies, g_dialogs;
static HANDLE g_hold = INVALID_HANDLE_VALUE;
static void PutFile(const std::string& path, const char* text) {
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) ExitProcess(79);
    fputs(text, f);
    fclose(f);
}
static HANDLE WINAPI FindCounted(LPCWSTR pattern, WIN32_FIND_DATAW* data) {
    static bool failed;
    if (const char* e = getenv("ENUM_FAIL")) {
        const std::wstring want(e, e + strlen(e));
        if (!failed && std::wstring(pattern).find(want) != std::wstring::npos) {
            failed = true;
            SetLastError(ERROR_ACCESS_DENIED);
            return INVALID_HANDLE_VALUE;
        }
    }
    return FindFirstFileW(pattern, data);
}
static DWORD WINAPI WaitCounted(HANDLE h, DWORD ms) {
    static bool timedOut;
    if (getenv("MUTEX_TIMEOUT") && !timedOut) {
        timedOut = true;
        return WAIT_TIMEOUT;
    }
    return WaitForSingleObject(h, ms);
}
static BOOL WINAPI CopyCounted(LPCWSTR from, LPCWSTR to, BOOL failIfExists) {
    const int at = getenv("STOP_AT") ? atoi(getenv("STOP_AT")) : 0;
    if (getenv("PEER_AT") && g_copies + 1 == atoi(getenv("PEER_AT"))) {
        const std::string dir = getenv("PEER_DIR");
        CreateDirectoryA(dir.c_str(), nullptr);
        PutFile(dir + "\\foo.bar", "peer save");
        PutFile(dir + "\\banner.bin", "peer banner");
    }
    if (++g_copies == at) {
        FILE* f = fopen("ready", "wb");
        if (!f) ExitProcess(76);
        fputs("ready", f);
        fclose(f);
        Sleep(30000);
        ExitProcess(77);
    }
    return CopyFileW(from, to, failIfExists);
}
static int WINAPI AskCounted(HWND, LPCWSTR, LPCWSTR, UINT type) {
    g_dialogs++;
    if (type != (MB_RETRYCANCEL | MB_ICONERROR)) ExitProcess(78);  // the only question there is
    const char* d = getenv("DIALOG");
    if (d && !strcmp(d, "cancel")) return IDCANCEL;
    if (g_hold != INVALID_HANDLE_VALUE) CloseHandle(g_hold);
    g_hold = INVALID_HANDLE_VALUE;
    return IDRETRY;
}
#define CopyFileW CopyCounted
#define MessageBoxW AskCounted
#define FindFirstFileW FindCounted
#define WaitForSingleObject WaitCounted
#include "../../lib/portconfig.cpp"
#undef CopyFileW
#undef MessageBoxW
#undef FindFirstFileW
#undef WaitForSingleObject
int main() {
    if (GetFileAttributesA("..\\scratch.only") == INVALID_FILE_ATTRIBUTES) return 81;  // only inside the test's folders
    if (const char* h = getenv("HOLD")) {
        g_hold = CreateFileA(h, GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (g_hold == INVALID_HANDLE_VALUE) return 82;
    }
    printf("dir=%s copies=%d dialogs=%d\n", portcfg::Dir().c_str(), g_copies, g_dialogs);
    return 0;
}
