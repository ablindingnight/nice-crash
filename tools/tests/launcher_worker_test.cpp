// Build with zig c++ -std=c++17 -I lib tools/tests/launcher_worker_test.cpp lib/{settings,portconfig,dumpcheck}.cpp
//   -lole32 -lshell32 -lbcrypt -luser32 -luuid -o build/workers.exe
// Use a portable scratch install, with a fresh synthetic.ini in the working directory. No worker actually runs.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>

static unsigned calls;
static HANDLE WINAPI NoThread(LPSECURITY_ATTRIBUTES, SIZE_T, LPTHREAD_START_ROUTINE, void*, DWORD, LPDWORD) {
    ++calls;
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return nullptr;
}
#define CreateThread NoThread
#include "../../host/src/launcher/tasks.cpp"
#undef CreateThread

update::Hold::Hold() : ok(true) {}
update::Hold::~Hold() {}

int main(int argc, char** argv) {
    const char* f = getenv("NICECRASH_SETTINGS_FILE");
    if (argc != 2 || !f || strcmp(f, "synthetic.ini") || !getenv("NICECRASH_ERROR_LOG") ||
        strcmp(getenv("NICECRASH_ERROR_LOG"), "0") || GetFileAttributesA("..\\portable.txt") == INVALID_FILE_ATTRIBUTES)
        return 2;
    if (GetFileAttributesA(f) != INVALID_FILE_ATTRIBUTES) return 3;
    printf("settings %s\n", Settings_Path());
    if (!strcmp(argv[1], "disk")) {
        // Repainting immediately must not keep trying to create a thread, nor leave the measure stuck.
        if (tasks::BuildDiskUse() != -1 || tasks::BuildDiskUse() != -1 || calls != 1) return 1;
        Sleep(2200);
        return tasks::BuildDiskUse() != -1 || calls != 2;
    }
    bool ok = true;
    for (int i = 1; i <= 2; ++i) {
        unsigned before = calls;
        if (!strcmp(argv[1], "scan")) {
            tasks::StartDiscScan();
            printf("scan %d running %d calls %u\n", i, tasks::DiscScanRunning(), calls - before);
            ok &= !tasks::DiscScanRunning();
        } else {
            if (!strcmp(argv[1], "check")) tasks::StartChecklist("dummy", false);
            else if (!strcmp(argv[1], "ui")) tasks::StartEnhanceUi();
            else if (!strcmp(argv[1], "video")) tasks::StartEnhance();
            else return 4;
            auto c = tasks::Snapshot();
            printf("%s %d running %d finished %d failed %d calls %u\n", argv[1], i, c.running, c.finished,
                   c.failed, calls - before);
            ok &= !c.running && c.finished && c.failed && !c.steps.empty() && c.steps[0].state == tasks::FAILED;
        }
        ok &= calls == before + 1;
    }
    return ok ? 0 : 1;
}
