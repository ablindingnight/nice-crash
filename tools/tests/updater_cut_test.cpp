// The launcher's self-update (host/src/launcher/selfupdate.cpp, update.cpp) against a fake release, with stops and failures
// at chosen points. Driven by tools/tests/updater_cut.py; not meant to be run by hand.
//
// selfupdate.cpp is compiled in with a few Windows calls wrapped: free space, the one-byte marker write, moves. A case
// either makes one of them fail or stops the process ("stop_here": say it is ready, wait to be killed) at a point where
// the old and new files are mixed. The release comes from NICECRASH_UPDATE_TEST (a folder with the answer and the asset),
// no network. Nothing of the player's is touched; the files are inert bytes.
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include "savebackup.h"
#include "tasks.h"
#include "settings.h"
#include "update.h"

static bool Case(const char* s) { return getenv("CASE") && !strcmp(getenv("CASE"), s); }
static void StopHere(const char* key) {
    if (!Case(key)) return;
    FILE* f = fopen("ready", "wb");
    if (!f) ExitProcess(76);
    fputs(key, f);
    fclose(f);
    Sleep(30000);
    ExitProcess(77);
}
static BOOL WINAPI Space(LPCWSTR root, PULARGE_INTEGER a, PULARGE_INTEGER b, PULARGE_INTEGER c) {
    if (Case("low")) {
        a->QuadPart = 1;
        return TRUE;
    }
    return GetDiskFreeSpaceExW(root, a, b, c);
}
static BOOL WINAPI SaveBytes(HANDLE h, LPCVOID p, DWORD n, LPDWORD done, LPOVERLAPPED o) {
    if (Case("diskfull") || ((Case("marker") || Case("blockedrollback")) && n == 1)) {
        *done = 0;
        SetLastError(ERROR_DISK_FULL);
        return FALSE;
    }
    return WriteFile(h, p, n, done, o);
}
static bool EndsWith(const std::wstring& s, const wchar_t* e) {
    const size_t n = wcslen(e);
    return s.size() >= n && !wcscmp(s.c_str() + s.size() - n, e);
}
static BOOL WINAPI MoveIt(LPCWSTR from, LPCWSTR to, DWORD flags) {
    const std::wstring a = from, b = to;
    if (Case("blockedrollback") && a.find(L"\\update.old\\build\\build_info.txt") != std::wstring::npos) {
        SetLastError(ERROR_DISK_FULL);
        return FALSE;
    }
    if (Case("publishfail") && EndsWith(a, L"\\swapped.tmp")) {  // the new version answered, but the marker can't be published
        SetLastError(ERROR_DISK_FULL);
        return FALSE;
    }
    const BOOL ok = MoveFileExW(from, to, flags);
    if (ok && b.find(L"\\update.old\\") != std::wstring::npos) {
        if (EndsWith(b, L"\\build_info.txt")) StopHere("mid");
        if (EndsWith(b, L"\\update.old\\NiceCrash.exe")) StopHere("topgap");
        if (EndsWith(b, L"\\build\\NiceCrash.exe")) StopHere("innergap");
    }
    return ok;
}
#define GetDiskFreeSpaceExW Space
#define WriteFile SaveBytes
#define MoveFileExW MoveIt
#include "selfupdate.cpp"
#undef GetDiskFreeSpaceExW
#undef WriteFile
#undef MoveFileExW
namespace portcfg {
std::string Dir() { abort(); }
bool UnderWine() { return false; }
}  // namespace portcfg
namespace tasks {
bool GameRunning() { return false; }
bool Prebuilt() { return true; }
void LogLine(const char*, ...) {}
}  // namespace tasks
namespace settings {
std::string Get(const char*) { return "stable"; }
}
int Settings_GetInt(const char*) { return 1; }
void Settings_FlushWithRetry() { StopHere("premarkack"); }  // after the swap, before the new version is started

int main(int argc, char** argv) {
    if (!getenv("CASE") || !getenv("NICECRASH_UPDATE_TEST") || !getenv("NICECRASH_NAND") ||
        GetFileAttributesA("scratch.only") == INVALID_FILE_ATTRIBUTES)
        return 81;
    if (argc > 1 && !strcmp(argv[1], "tidy")) {  // the next start of the launcher
        const bool restart = update::TidyUp(false);
        for (int i = 0; i < 100 && (update::Exists(update::Old()) || update::Exists(update::New())); i++) Sleep(10);
        printf("tidy restart=%d\n", restart);
        return 0;
    }
    if (Case("lock") || Case("brief") || Case("staleheld")) {
        HANDLE h = CreateFileA(Case("staleheld") ? "update.old\\held" : "build\\build_info.txt", GENERIC_READ, FILE_SHARE_READ,
                               nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) return 82;
        if (Case("brief")) std::thread([h] { Sleep(750); CloseHandle(h); }).detach();
    }
    update::Allow();
    update::Start();
    auto r = update::Get();
    while (r.state == update::CHECKING) {
        Sleep(5);
        r = update::Get();
    }
    if (!update::CanInstall(r)) {
        printf("ineligible\n");
        return 0;
    }
    update::Install(r);
    for (;;) {
        auto p = update::InstallProgress();
        if (Case("cancel") && p.part > 0 && p.phase == update::DOWNLOADING) update::CancelInstall();
        if (p.phase == update::STOPPED || p.phase == update::HANDED_OVER) {
            printf("phase=%d %ls\n", int(p.phase), p.text.c_str());
            fflush(stdout);
            Sleep(60);
            return 0;
        }
        Sleep(5);
    }
}
