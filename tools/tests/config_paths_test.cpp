// settings.ini and dump.ini in deep or non-Latin folders (tools/tests/config_paths.py runs it; not meant to be run by hand).
//   settings : read audio.master, set it to 23, flush, reload; prints what it read, whether the edit stayed pending, what it reads back.
//   reset / default / section : the same read, then Settings_Reset("audio.master"), Settings_SetInt(..., 80), or ResetSection of
//              audio, launcher and graphics instead of the edit.
//   dump     : read the importer's flat map (portcfg::Read), add a key, write it back (skipped when the read failed, as the launcher does).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include "settings.h"
#include "portconfig.h"
#include "hostcfg.h"

int main(int argc, char** argv) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    if (argc != 2 || !getenv("NICECRASH_SETTINGS_FILE") || !getenv("RECOMPLAUNCHER_DATA")) return 3;
    printf("ACP=%u ", GetACP());
    if (!strcmp(argv[1], "dump")) {
        portcfg::Values v;
        const bool ok = portcfg::Read(portcfg::DumpIniPath(), v);
        printf("read=%d count=%zu discLen=%zu disc=%s ", (int)ok, v.size(), v["disc"].size(), v["disc"].substr(0, 30).c_str());
        if (!ok) {
            puts("write=skipped");
            return 0;
        }
        v["changed"] = "yes";
        printf("write=%d\n", (int)portcfg::Write(portcfg::DumpIniPath(), v, "probe"));
        return 0;
    }
    if (!strcmp(argv[1], "host")) {  // what the game makes of the numbers
        const HostCfg& c = host_cfg();
        printf("w=%d h=%d mon=%d vol=%d dead=%d tilt=%.2f wheel=%.2f msaa=%d lines=%d\n", c.windowW, c.windowH, c.monitor, c.master,
               c.deadzone, c.tiltSens, c.wheelLock, c.msaa, c.internalLines);
        return 0;
    }
    printf("first=%d bits=%s ", Settings_GetInt("audio.master"), settings::Get("launcher.game_bits").substr(0, 10).c_str());
    const std::string op = argv[1];
    if (op == "reset") Settings_Reset("audio.master");
    else if (op == "section") {
        Settings_ResetSection("audio");
        Settings_ResetSection("launcher");
        Settings_ResetSection("graphics");
    } else if (op == "default") Settings_SetInt("audio.master", 80);
    else Settings_SetInt("audio.master", 23);
    Settings_Flush();
    const bool pending = Settings_Unsaved();
    Settings_Reload();
    printf("pending=%d now=%d bitsNow=%s keyLen=%zu", (int)pending, Settings_GetInt("audio.master"),
           settings::Get("launcher.game_bits").substr(0, 10).c_str(), settings::Get("future.long").size());
    std::string damaged;  // set when settings.ini was unreadable and moved aside: told once
    const bool told = Settings_TakeDamagedNotice(damaged);
    std::string again;
    printf(" notice=%s again=%d\n", told ? damaged.c_str() : "-", (int)Settings_TakeDamagedNotice(again));
    fflush(stdout);
    ExitProcess(0);
}
