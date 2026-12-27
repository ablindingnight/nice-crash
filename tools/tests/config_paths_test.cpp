// settings.ini and dump.ini in deep or non-Latin folders (tools/tests/config_paths.py runs it; not meant to be run by hand).
//   settings : read audio.master, set it to 23, flush, reload; prints what it read, whether the edit stayed pending, what it reads back.
//   dump     : read the importer's flat map (portcfg::Read), add a key, write it back (skipped when the read failed, as the launcher does).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "settings.h"
#include "portconfig.h"

int main(int argc, char** argv) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    if (argc != 2 || !getenv("NICECRASH_SETTINGS_FILE") || !getenv("RECOMPLAUNCHER_DATA")) return 3;
    printf("ACP=%u ", GetACP());
    if (!strcmp(argv[1], "dump")) {
        portcfg::Values v;
        const bool ok = portcfg::Read(portcfg::DumpIniPath(), v);
        printf("read=%d count=%zu disc=%s ", (int)ok, v.size(), v["disc"].substr(0, 30).c_str());
        if (!ok) {
            puts("write=skipped");
            return 0;
        }
        v["changed"] = "yes";
        printf("write=%d\n", (int)portcfg::Write(portcfg::DumpIniPath(), v, "probe"));
        return 0;
    }
    printf("first=%d ", Settings_GetInt("audio.master"));
    Settings_SetInt("audio.master", 23);
    Settings_Flush();
    const bool pending = Settings_Unsaved();
    Settings_Reload();
    printf("pending=%d now=%d\n", (int)pending, Settings_GetInt("audio.master"));
    fflush(stdout);
    ExitProcess(0);
}
