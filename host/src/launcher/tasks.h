// Nice Crash launcher: the work behind the screens. Dump inspection and search, the first-run checklist (drives
// build/import.exe and the game build), starting NiceCrashGame.exe, run history, logs and bug reports.
// Everything here reads the player's dump; nothing writes to it or copies it.
#pragma once
#include <string>
#include <vector>

namespace tasks {

std::string ExeDir();       // folder of NiceCrash.exe, with a trailing backslash
std::string RepoRoot();     // the source checkout (has tools/gametrial/link.py), or "" in a player install
std::string GameExe();      // ExeDir() + "NiceCrashGame.exe" (NICECRASH_GAME_EXE overrides, for debugging)
std::string GameExe64();    // ExeDir() + "NiceCrashGame64.exe" (NICECRASH_GAME64_EXE overrides)
bool Have64();              // the 64-bit game is there, so the launcher offers it
bool Want64();              // launcher.game_bits is 64: the 64-bit game is the one chosen
bool Use64();               // launcher.game_bits is 64 and the 64-bit game is there: PLAY starts it
bool Missing64();           // 64-bit is chosen but its game is gone: PLAY starts the 32-bit game, and the launcher says so
std::string LogDir();       // %LOCALAPPDATA%\NiceCrash\logs (created)
std::string LogPath();      // LogDir() + "\nicecrash_log.txt"

std::wstring FormatBytes(long long n);
long long FreeBytes(const std::string& path);   // free space for this user on path's drive, -1 if unknown
bool ShortcutExists(int where);                 // 0 = desktop, 1 = Start menu
bool CreateShortcut(int where);
std::string ShortHash(const std::string& sha1);   // "e516…672b"

struct DumpInfo {
    std::string path;          // as chosen (the dump root)
    std::string files, dol;    // located files\ and main.dol
    std::string sha1, gameId;
    bool found = false;        // files\ with tocres.res and a readable main.dol
    bool verified = false;     // main.dol SHA-1 is the retail USA one
    std::string why;           // what's wrong, for the player
    long long bytes = -1;      // size of the dump folder, if measured
};
DumpInfo InspectDump(const std::string& path, bool measure);  // a folder or a disc image (extracted once, cached)
bool IsDiscImage(const std::string& path);                     // .iso .rvz .wia .wbfs .ciso .gcz .nfs
bool LooksLikeDump(const std::string& folder);                 // has the files of an extracted disc
std::string ImageInFolder(const std::string& folder);          // no extracted disc, but a disc image in it: that image
std::string WiiDir();                                          // Batocera's Wii games as Wine shows them, or ""
std::string DiscCacheDir();                                    // <game data folder>\disc
// The game data folder (launcher.data_dir, default %USERPROFILE%\Games\Nice Crash): disc, cache, textures, dump.
bool ChangeDataDir(const std::string& to, std::string& err);  // moves what is there, then switches
void MigrateLegacyData();                                       // once: from the settings folder (older builds)

// The dump the launcher uses: launcher.dump_path, else dump.ini's disc. Re-checked on demand.
struct State {
    DumpInfo dump;
    bool haveDump = false;     // a path is configured
    bool imported = false;     // dump.ini exists and points at this dump
    bool built = false;
    std::string builtWhen;     // the game exe's date
    std::string decompRef;     // pinned decomp commit, if the source is here (or build_info.txt says)
    bool prebuilt = false;     // a download with the game ready-made (Prebuilt())
};
// A download with the game ready-made: NiceCrashGame.exe next to the launcher and no source to build from
// (tools/package/make_package.py --prebuilt). The exe holds no game data; it reads the player's main.dol at start-up.
bool Prebuilt();
State Refresh();

// Disc search: Downloads, Desktop, Documents, the last-used folder.
struct Candidate {
    DumpInfo info;
    int kind = 0;              // 0 ready, 1 not supported (other region/build), 2 incomplete,
                               // 3 a disc image the search found, not read yet (choosing it reads it)
    std::wstring title, why;
    bool file = false;         // a file (an image, or something else), not a folder
};
Candidate JudgeDump(const std::string& path);  // inspect a folder the player chose
void StartDiscScan();
bool DiscScanRunning();
std::vector<Candidate> DiscScanResults();
std::wstring DiscScanSummary();

// The first-run checklist (design 3.3). Runs on a worker thread; the UI polls Snapshot().
enum StepState { PENDING, ACTIVE, DONE, FAILED, SKIPPED };
struct Step {
    std::wstring title, detail;
    StepState state = PENDING;
    double t0 = 0, t1 = 0;     // seconds (GetTickCount64 / 1000)
    float progress = -1;       // 0..1 for the mini bar, -1 = none
};
struct Checklist {
    std::wstring title, sub;
    std::vector<Step> steps;
    std::vector<std::string> log;
    bool running = false, finished = false, failed = false, cancelled = false;
    bool rebuild = false;       // Also true for Check again on a ready-made download.
    int kind = 0;              // 0 first run / rebuild, 1 "Enhance my game"
    bool paused = false;       // "Enhance my game": the upscaler is suspended while the game runs
};
void StartChecklist(const std::string& dumpPath, bool rebuild);

// "Enhance my game" (handoff ENHANCE_MY_GAME): the intro video's frames are read from the player's own movie by
// the game (NICECRASH_VIDEODUMP), scaled (an AI upscaler when one is installed, else Windows' high-quality filter)
// and written to EnhancedDir()\uisingle.mp4 by enhance.exe; the game plays it when graphics.enhanced_assets is on.
// Runs as a checklist (kind 1) on the same screen as the first run.
void StartEnhance();
std::string EnhancedDir();          // %LOCALAPPDATA%\NiceCrash\cache\enhanced
bool HaveEnhancedVideo();           // the enhanced intro exists
long long EnhancedBytes();          // its size on disk, -1 if none
bool RemoveEnhanced();              // deletes the enhanced files and turns the setting off
// Menus, HUD and fonts: the game walks its menus hidden and dumps their textures, which enhance.exe --textures
// AI-upscales into UiPackDir() (a texture pack, loaded with graphics.enhanced_assets on). Same checklist screen.
void StartEnhanceUi();
void RetryEnhance();                // "Try again": whichever of the two ran last
std::string UiPackDir();            // <data>\textures\REXE01\enhanced
bool HaveEnhancedUi();
long long EnhancedUiBytes();        // -1 if none
bool RemoveEnhancedUi();
void CancelChecklist();
Checklist Snapshot();

// The game.
bool StartGame(std::string& err);   // with the current settings; false + err if it couldn't start
// Run by StartGame first when set: the launcher sets it to let the Wii Remote page's remote go (wiistatus_stop).
// Left unset in the tests that build this file alone.
extern void (*g_beforeGame)();
bool GameRunning();
void StopGame(unsigned code = 1);   // ends the game process (debugging, or one that hangs while quitting)
void SetGameExitWindow(void* hwnd, unsigned msg);  // posted when the game exits

// Why a run closed itself with exit code 1 to keep the save safe (the game's log says, lib/savelog.h).
enum class SaveStop { none = 0, busy = 1, bannerRepair = 2 };  // as kept in runs.tsv
// Home's texts for those, and for the first 64-bit start when another program holds the save.
inline constexpr const char* SAVE_BUSY_START64 =
    "Another program is using your save file (often an antivirus, or a cloud sync like OneDrive), so it couldn't be "
    "backed up and the 64-bit game didn't start. Close that program and try again. Your save isn't changed.";
inline constexpr const char* SAVE_BUSY_EXIT1 =
    "Another program was using your save file, so the game closed without changing it. Close that program and press "
    "PLAY again.";
inline constexpr const char* BANNER_REPAIR_EXIT1 =
    "Part of your save file couldn't be repaired, so the game closed without changing your progress. Check that the "
    "drive has free space and press PLAY again.";
// The banner's title for both: the game closed on purpose, not a crash.
inline constexpr const char* SAVE_STOP_TITLE = "The game closed to keep your save safe.";
inline constexpr const char* SAVE_STOP_TOAST = "The game closed to keep your save safe. See Last run.";

struct Run {
    std::string when;          // local time, "2026-11-15 20:31"
    int seconds = 0;
    unsigned code = 0;
    std::string status;        // "OK", "Crashed", "Stopped"
    bool logged = false;
    SaveStop saveStop = SaveStop::none;  // read from the run's log when it ended (exit 1 only), kept in runs.tsv
    int bits = 32;             // which game ran: 32 (NiceCrashGame.exe) or 64 (NiceCrashGame64.exe)
};
std::vector<Run> Runs();       // newest first, at most 10
bool LastRunFailed(Run* run);
// The toast when the game returns to Home with exit code `code`, from the run just recorded: null for 0; a save stop
// keeps its banner's title, anything else is "stopped unexpectedly".
const char* ExitToast(unsigned code);
// The 64-bit game stopped at start-up because Windows wouldn't give it the fixed memory addresses it needs (exit 98).
bool NoRoomFor64(const Run& r);
std::wstring DescribeExit(unsigned code);

// Custom music: the folder the game plays MP3s from (audio.music_folder, default %USERPROFILE%\Music\Nice Crash;
// sdk/vfmusic.cpp), looked at with the game's own rules (game/sdmp3.cpp): an "EXCITE TRUCK" folder in it with songs
// in it is used alone; otherwise the whole folder, 8 folders deep. At most 100 songs; only .mp3 files.
struct MusicInfo {
    std::string folder;
    bool exists = false, isDefault = true;
    bool exciteTruck = false;          // the songs come from its EXCITE TRUCK folder
    int songs = 0;                     // what the game will list (at most 100)
    bool tooMany = false;              // more than 100: the rest are left out
    int notMp3 = 0;                    // sound files of another kind (Windows calls them audio): never listed
    int lowRate = 0;                   // MP3s at 8 to 12 kHz (MPEG 2.5): listed, but the game's decoder can't play them
    int notReally = 0;                 // named .mp3, but no MP3 sound found at its start
    std::vector<std::string> examples; // a few of the files that won't play, by name
};
std::string MusicFolder();
MusicInfo ScanMusic();                 // reads the folder (only the start of each song); a few hundred ms at most
// Creates the default folder if it isn't there (never a custom one), then opens it in Explorer. False + err if not.
bool OpenMusicFolder(std::string& err);

void LogLine(const char* fmt, ...);   // the launcher's errors and warnings, when "Save error logs" is on
std::string BugReport();              // log + settings + build info, with the user's home path and name removed
std::string Scrub(std::string text);  // removes the user's home path and name
// Writes a report folder (report.txt, the logs, settings.ini, all scrubbed) under %LOCALAPPDATA%\NiceCrash\reports;
// returns its path, or "" on failure. Nothing is sent anywhere.
std::string SaveReport();
std::string RunLogPath(int runIndex);  // the log file of Runs()[runIndex], or "" if it wasn't kept / rotated away
long long BuildDiskUse();              // bytes in the build folder; -1 while measuring
void ForgetDiskUse();                  // measure again next time (after a build)
bool CopyToClipboard(void* hwnd, const std::string& text);
void OpenPath(const std::string& path);   // Explorer / the default app

}  // namespace tasks
