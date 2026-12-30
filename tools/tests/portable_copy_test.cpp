// The first portable run copies the profile's settings and saves into <install>\userdata (lib/portconfig.cpp, MakePortableDir).
// tools/tests/portable_copy.py runs this; not meant to be run by hand. portconfig.cpp is compiled in with two Windows calls
// wrapped. CopyFileW: with STOP_AT=<n> the process says "ready" at the n-th file copy (before it is made) and waits to be killed,
// as a power cut or a crash would. MessageBoxW: the dialog is not shown; it is counted (dialogs=), and DIALOG=cancel answers
// Cancel, anything else Retry after letting go of the file HOLD held. HOLD=<path> opens that file with no sharing first, so that
// copying it fails until it is let go. ENUM_FAIL=<text>: the first folder listing whose pattern contains it fails once
// (access denied), as a scanner or a sync program holding the folder would make it. PEER_AT=<n> with PEER_DIR=<folder>: at
// the n-th file copy another program's save appears in that folder. MUTEX_TIMEOUT=1: the first wait for the copy's mutex
// times out, as when another copy of the program is still busy. MARKER_FAIL=1: the marker file can't be made (access denied),
// as in a folder that takes no new file; markers= counts the tries. FLUSH_FAIL=<n>: flushing a file fails with error n (1: a
// drive that can't flush). ATTR_FAIL=<text>: the first lookup of a path that ends with it fails once (access denied), or
// ATTR_TIMES=<n> times. MUTEX_FAIL=1: the copy's mutex can't be made or opened once (access denied), as when another
// copy of the program, started under another account, holds it.
// NO_DIALOG=1: a dialog ends the test with exit 83 (the kiosk, hidden and windowless cases, where none may be shown).
// MODE=<argument>: the program was started as NiceCrash.exe is with that first argument (host/src/modes.h decides whether
// it has a window). TWICE=1: the folder is asked for twice. FAKE_WINE=1: the program takes itself to run under Wine.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
static int g_copies, g_dialogs, g_markers;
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
static bool EndsWith(const std::wstring& p, const std::wstring& tail) {
    return p.size() >= tail.size() && !p.compare(p.size() - tail.size(), tail.size(), tail);
}
static HANDLE WINAPI CreateCounted(LPCWSTR path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD how, DWORD flags,
                                   HANDLE like) {
    if (EndsWith(path, L".copy-complete")) {
        g_markers++;
        if (getenv("MARKER_FAIL")) {
            SetLastError(ERROR_ACCESS_DENIED);
            return INVALID_HANDLE_VALUE;
        }
    }
    return CreateFileW(path, access, share, sa, how, flags, like);
}
static BOOL WINAPI FlushCounted(HANDLE h) {
    if (const char* e = getenv("FLUSH_FAIL")) {
        SetLastError((DWORD)atoi(e));
        return FALSE;
    }
    return FlushFileBuffers(h);
}
static DWORD WINAPI AttrCounted(LPCWSTR path) {
    static int failed;
    if (const char* e = getenv("ATTR_FAIL")) {
        const int times = getenv("ATTR_TIMES") ? atoi(getenv("ATTR_TIMES")) : 1;
        if (failed < times && EndsWith(path, std::wstring(e, e + strlen(e)))) {
            failed++;
            SetLastError(ERROR_ACCESS_DENIED);
            return INVALID_FILE_ATTRIBUTES;
        }
    }
    return GetFileAttributesW(path);
}
static HANDLE WINAPI MutexCounted(LPSECURITY_ATTRIBUTES sa, BOOL owned, LPCWSTR name) {
    static bool failed;
    if (getenv("MUTEX_FAIL") && !failed) {
        failed = true;
        SetLastError(ERROR_ACCESS_DENIED);
        return nullptr;
    }
    return CreateMutexW(sa, owned, name);
}
static FARPROC WINAPI ProcCounted(HMODULE m, LPCSTR name) {
    if (getenv("FAKE_WINE") && !strcmp(name, "wine_get_version")) return (FARPROC)&Sleep;  // only tested for being there
    return GetProcAddress(m, name);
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
    if (getenv("NO_DIALOG")) ExitProcess(83);  // a box where nobody could answer it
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
#define CreateFileW CreateCounted
#define FlushFileBuffers FlushCounted
#define GetFileAttributesW AttrCounted
#define CreateMutexW MutexCounted
#define GetProcAddress ProcCounted
#include "../../lib/portconfig.cpp"
#undef CreateFileW
#undef FlushFileBuffers
#undef GetFileAttributesW
#undef CreateMutexW
#undef GetProcAddress
#include "../../host/src/modes.h"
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
    // SINK=1: reports go where the launcher sends them, to a log that first asks where its folder is.
    if (getenv("SINK")) persist::sink = [](const char* line) {
        portcfg::Dir();
        fprintf(stderr, "%s\n", line);
    };
    if (modes::NobodyToAsk(getenv("MODE"), portcfg::UnderWine())) portcfg::Unattended();
    std::string dir = portcfg::Dir();
    if (getenv("TWICE")) dir = portcfg::Dir();
    printf("dir=%s copies=%d dialogs=%d markers=%d\n", dir.c_str(), g_copies, g_dialogs, g_markers);
    return 0;
}
