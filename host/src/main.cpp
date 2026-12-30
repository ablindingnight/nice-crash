// NiceCrash.exe: the Nice Crash launcher (host/src/launcher). With no arguments it opens the launcher window;
// the phase-0 texture viewer is still here for debugging (viewer.cpp):
//
//   NiceCrash                                   the launcher
//   NiceCrash --play                            straight into the game if it is set up (else the launcher)
//   NiceCrash --ui-shot <screen> <out.bmp> [w h]  render a launcher screen to a .bmp (launcher.h lists them)
//   NiceCrash --setup <disc> [--rebuild]         the first-run checklist (import + build) without the window
//   NiceCrash --prepare --game <disc>            the same for a game launcher (recomplauncher.json): progress lines
//   NiceCrash --launch-game [seconds]            start the game as PLAY does, end it after N s, print the run
//   NiceCrash --update                           check for a newer version and install it, without the window
//   NiceCrash --after-update <pid>               how an update starts the new launcher (launcher/update.h)
//   NiceCrash --viewer [--disc ...] [--tex ...]   the phase-0 viewer; --disc, --tex, --dol, --scan and
//                                               --screenshot also select it
//
// Built for the Windows subsystem, so the launcher opens without a console. The viewer and --ui-shot attach to the
// console they were started from, for their printed output.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <string>
#include "launcher/launcher.h"
#include "launcher/tasks.h"
#include "persist.h"
#include "portconfig.h"
#include "launcher/uisound.h"
#include <algorithm>

int ViewerMain(int argc, char** argv);

static void AttachParentConsole() {
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (out && out != INVALID_HANDLE_VALUE && GetFileType(out) != FILE_TYPE_UNKNOWN) return;  // already redirected
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        freopen("CONOUT$", "w", stdout);
        freopen("CONOUT$", "w", stderr);
    }
}

int main(int argc, char** argv) {
    persist::sink = [](const char* line) { tasks::LogLine("%s", line); };
    // Every mode but the window's own (a plain start, --play, --after-update) has no window, and a program may be
    // waiting for its lines: nothing may ask a question there.
    if (argc >= 2 && std::string(argv[1]) != "--play" && std::string(argv[1]) != "--after-update") portcfg::Unattended();
    if (argc >= 4 && std::string(argv[1]) == "--ui-shot") {
        AttachParentConsole();
        int w = argc >= 6 ? atoi(argv[4]) : 1280, h = argc >= 6 ? atoi(argv[5]) : 720;
        return LauncherShot(argv[2], argv[3], w, h);
    }
    if (argc >= 2 && std::string(argv[1]) == "--enhance") {
        AttachParentConsole();
        int LauncherEnhanceTest(bool menus);
        return LauncherEnhanceTest(argc >= 3 && std::string(argv[2]) == "menus");
    }
    if (argc >= 2 && std::string(argv[1]) == "--report") {  // what "Copy report" copies
        AttachParentConsole();
        fputs(tasks::BugReport().c_str(), stdout);
        return 0;
    }
    if (argc >= 2 && std::string(argv[1]) == "--music") {  // the Audio page's music folder check; "open": its button
        AttachParentConsole();
        std::string err;
        if (argc >= 3 && std::string(argv[2]) == "open" && !tasks::OpenMusicFolder(err)) printf("open: %s\n", err.c_str());
        tasks::MusicInfo m = tasks::ScanMusic();
        printf("%s: exists %d default %d, %d songs%s%s; not mp3 %d, under 16 kHz %d, not really mp3 %d\n", m.folder.c_str(),
               m.exists, m.isDefault, m.songs, m.exciteTruck ? " (EXCITE TRUCK)" : "", m.tooMany ? " (more than 100)" : "",
               m.notMp3, m.lowRate, m.notReally);
        for (auto& e : m.examples) printf("  won't play: %s\n", e.c_str());
        return 0;
    }
    if (argc >= 3 && std::string(argv[1]) == "--ui-cues") {  // the launcher's sound cues as .wav files (tests)
        AttachParentConsole();
        for (int c = 0; c < uisound::COUNT; c++) {
            size_t n;
            const short* s = uisound::Samples((uisound::Cue)c, &n);
            int peak = 0;
            for (size_t i = 0; i < n * 2; i++) peak = std::max(peak, abs((int)s[i]));
            std::string path = std::string(argv[2]) + "\\cue_" + uisound::Name((uisound::Cue)c) + ".wav";
            FILE* f = fopen(path.c_str(), "wb");
            if (!f) return 1;
            const unsigned data = (unsigned)(n * 4), riff = 36 + data, fmt = 16, rate = 48000, bps = rate * 4;
            const unsigned short pcm = 1, ch = 2, align = 4, bits = 16;
            fwrite("RIFF", 1, 4, f), fwrite(&riff, 4, 1, f), fwrite("WAVEfmt ", 1, 8, f), fwrite(&fmt, 4, 1, f);
            fwrite(&pcm, 2, 1, f), fwrite(&ch, 2, 1, f), fwrite(&rate, 4, 1, f), fwrite(&bps, 4, 1, f);
            fwrite(&align, 2, 1, f), fwrite(&bits, 2, 1, f), fwrite("data", 1, 4, f), fwrite(&data, 4, 1, f);
            fwrite(s, 2, n * 2, f);
            fclose(f);
            printf("%s: %.1f ms, peak %d at full volume (Test sound: 10000), first %d last %d\n", path.c_str(), n * 1000.0 / 48000,
                   peak, s[0], s[n * 2 - 1]);
        }
        return 0;
    }
    if (argc >= 2 && std::string(argv[1]) == "--start-test") {  // PLAY without the window (tests)
        AttachParentConsole();
        int LauncherStartTest(int seconds);
        return LauncherStartTest(argc >= 3 ? atoi(argv[2]) : 30);
    }
    if (argc >= 3 && std::string(argv[1]) == "--judge") {  // what the launcher makes of a folder or disc image
        AttachParentConsole();
        int LauncherJudgeTest(const char* path);
        return LauncherJudgeTest(argv[2]);
    }
    if (argc >= 3 && std::string(argv[1]) == "--move-data") {  // Settings > Game files > Change, without the window
        AttachParentConsole();
        std::string err;
        bool ok = tasks::ChangeDataDir(argv[2], err);
        printf("%s%s%s\n", ok ? "moved" : "not moved", err.empty() ? "" : ": ", err.c_str());
        return ok ? 0 : 1;
    }
    if (argc >= 3 && std::string(argv[1]) == "--setup") {  // the first-run checklist without the window
        AttachParentConsole();
        int LauncherSetupTest(const char* path, bool rebuild);
        return LauncherSetupTest(argv[2], argc >= 4 && std::string(argv[3]) == "--rebuild");
    }
    if (argc >= 4 && std::string(argv[1]) == "--prepare" && std::string(argv[2]) == "--game") {
        AttachParentConsole();
        int LauncherPrepare(const char* path);
        return LauncherPrepare(argv[3]);
    }
    if (argc >= 2 && std::string(argv[1]) == "--launch-game") {
        AttachParentConsole();
        return LauncherLaunchTest(argc >= 3 ? atoi(argv[2]) : 20);
    }
    // Options a game launcher adds after --play (its player's own) are let through.
    if (argc >= 2 && std::string(argv[1]) == "--play") return LauncherMain(true);
    if (argc >= 3 && std::string(argv[1]) == "--after-update") return LauncherMain(false, strtoul(argv[2], nullptr, 10));
    if (argc >= 2 && std::string(argv[1]) == "--update") {
        AttachParentConsole();
        return LauncherUpdate();
    }
    if (argc > 1) {
        AttachParentConsole();
        return ViewerMain(argc, argv);
    }
    return LauncherMain();
}
