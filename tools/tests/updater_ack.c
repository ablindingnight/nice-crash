/* Stands in for the new launcher in updater_cut.py: answers "--after-update <old pid>" the way the real one does
   (ReportRunning: set the old launcher's event), or does not when UPDATER_FAIL is set. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(int argc, char** argv) {
    if (argc != 3 || strcmp(argv[1], "--after-update")) return 2;
    if (getenv("UPDATER_FAIL")) return 3;
    char name[100];
    snprintf(name, sizeof(name), "NiceCrashUpdated-%s", argv[2]);
    HANDLE h = OpenEventA(EVENT_MODIFY_STATE, FALSE, name);
    if (!h) return 4;
    BOOL ok = SetEvent(h);
    CloseHandle(h);
    return ok ? 0 : 5;
}
