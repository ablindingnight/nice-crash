// Host SDK: NAND (the Wii's internal save memory). The game's home directory is a folder on the PC,
// %LOCALAPPDATA%\NiceCrash\nand\ (NICECRASH_NAND overrides it). Paths are relative to the home directory, as the
// game uses them ("banner.bin", the save files). Operations complete synchronously; the async forms call their
// callback before returning. Result codes follow the SDK (revolution/nand/nand.h).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include "portconfig.h"
#include "project.h"
#include "kiosk.h"
#include "savebackup.h"
#include "savelog.h"
#include "fileflush.h"
#include "sdk.h"

namespace {

enum {
    NAND_RESULT_OK = 0,
    NAND_RESULT_ACCESS = -1,
    NAND_RESULT_EXISTS = -6,
    NAND_RESULT_INVALID = -8,
    NAND_RESULT_MAXFD = -10,
    NAND_RESULT_NOEXISTS = -12,
};

// The SDK structs, as far as the host uses them (layout per revolution/nand/nand.h).
struct NANDFileInfo {
    s32 fd;
    s32 tempFd;
    char openPath[64];
    char tempPath[64];
    u8 access;
    u8 stage;
    u8 mark;
};
struct NANDCommandBlock;
typedef void (*NANDAsyncCallback)(s32 result, NANDCommandBlock* block);
struct NANDCommandBlock {
    void* userData;
    NANDAsyncCallback callback;
    NANDFileInfo* info;
};

FILE* g_fds[16];
bool g_readFailed[16];  // ferror is sticky until close, even across repeated reads.
bool g_writeFailed[16];  // A later successful flush cannot repair an earlier short write.
// A file opened for writing is written as a copy, <name>.nctmp, which replaces the save only when the game closes it
// complete: a crash, power cut or quit in the middle leaves the last whole save, not a torn one (review finding 9).
std::string g_commitTo[16];
const char* const kTmp = ".nctmp";
// The save on disk is backed up before it is replaced only when this run hasn't read it whole: a read of it failed, came
// up short or found it missing (the game then starts over and saves over it), and no save of ours replaced it since.
// The game deletes its save only from its "corrupted" screen: that is always backed up first. A normal save, made
// after the save was read, is written as in 0.6.5, with no backup.
bool g_mainRead[16];  // the descriptor reads foo.bar
bool g_readBad[16];
unsigned long long g_readGot[16], g_readLen[16];
bool g_saveUnread = true;
// foo.bar [0] and banner.bin [1], once this process has seen them (found, created or written): from then on a missing
// one is a save another program is replacing, not a new player, until the game itself deletes it.
bool g_seen[2];
bool g_mainDeleteRefused;  // the last delete of foo.bar was refused: banner.bin is kept with it

// Another copy of the game holds the save: bring it to the front, tell the player, and end this one before it
// touches any save file.
[[noreturn]] void AnotherCopyRunning() {
    if (savebackup::BackingUp()) {  // the launcher is backing up the save for an update: a moment, no game to switch to
        fprintf(stderr, "[nand] the save is being backed up for an update: closing this one\n");
        if (!getenv("NICECRASH_HIDEWINDOW"))
        MessageBoxA(nullptr, "Your save is being backed up for an update.\n\nTry again in a moment.", PROJECT_NAME,
                    MB_OK | MB_ICONINFORMATION | MB_TOPMOST | MB_SETFOREGROUND);
        ExitProcess(0);
    }
    if (savebackup::Restoring()) {  // the launcher is putting a backup back (Game files page): the same, a moment
        fprintf(stderr, "[nand] a save backup is being restored: closing this one\n");
        if (!getenv("NICECRASH_HIDEWINDOW"))
        MessageBoxA(nullptr, "A save backup is being restored.\n\nTry again in a moment.", PROJECT_NAME,
                    MB_OK | MB_ICONINFORMATION | MB_TOPMOST | MB_SETFOREGROUND);
        ExitProcess(0);
    }
    fprintf(stderr, "[nand] another copy of the game is using the save: closing this one\n");
    if (HWND other = FindWindowA("NiceCrashGame", nullptr)) {
        if (IsIconic(other)) ShowWindow(other, SW_RESTORE);
        SetForegroundWindow(other);
    }
    if (!getenv("NICECRASH_HIDEWINDOW"))  // hidden test runs: the log line only, no box on the screen
    MessageBoxA(nullptr,
                PROJECT_NAME " is already running.\n\nOnly one copy can play at a time, because both would write the "
                "same save. Switch to the open game window, or close it first.",
                PROJECT_NAME, MB_OK | MB_ICONINFORMATION | MB_TOPMOST | MB_SETFOREGROUND);
    ExitProcess(0);
}

std::string Home();

// A damaged save: the newest good backup takes its place, and the player is told. No box where a pad can't close it.
void HealSave() {
    std::string from;
    const int r = savebackup::Heal(&from);
    if (!r) return;
    std::string m;
    if (r > 0) {
        const std::string when = from.substr(0, 10) + " at " + from.substr(11, 2) + ":" + from.substr(14, 2);
        m = "Your save file was damaged, so your last good save was put back. It is from " + when + ".";
    } else if (r == -1) {
        m = "Your save file is damaged, and there is no good backup of it. The game will start a new one.";
    } else {
        m = "Your save file is damaged, and a backup couldn't be put back. Close the game, then try Restore in the "
            "launcher, under Settings > Files.";
    }
    if (r != -2) fprintf(stderr, "[nand] %s\n", m.c_str());  // Put reports the write error.
    if (getenv("NICECRASH_HIDEWINDOW") || kiosk::Active()) return;
    if (r != -2) m += "\n\nThe damaged file is kept with your save backups (launcher, Settings > Files).";
    MessageBoxA(nullptr, m.c_str(), PROJECT_NAME, MB_OK | MB_ICONINFORMATION | MB_TOPMOST | MB_SETFOREGROUND);
}

}  // namespace

// Claims the save for this copy of the game (once; also called before the window opens, so a second copy leaves
// before showing anything, and a message about the save isn't behind the game).
void sdk_claim_save() {
    static bool claimed;
    if (claimed) return;
    claimed = true;
    if (savebackup::Guarded() && !savebackup::MarkRunning()) AnotherCopyRunning();
    Home();
}

namespace {

std::string Home() {
    static std::string home;
    if (home.empty()) {
        const char* e = getenv("NICECRASH_NAND");
        home = e ? e : portcfg::Dir() + "\\nand";
        // Home can also be reached before the window opens. Claim the save first.
        // Creating an empty folder here used to hide a restore interrupted between renames.
        sdk_claim_save();
        if (savebackup::Guarded() && !savebackup::RecoverInterrupted()) {
            const char* message = "Couldn't recover the previous save. Keep both save folders. "
                                  "Close any apps using them and try again.";
            if (!getenv("NICECRASH_HIDEWINDOW") && !kiosk::Active())
                MessageBoxA(nullptr, message, PROJECT_NAME, MB_OK | MB_ICONERROR);
            ExitProcess(1);
        }
        if (!CreateDirectoryA(home.c_str(), nullptr)) {
            DWORD e = GetLastError();
            if (e != ERROR_ALREADY_EXISTS) persist::Report("nand", {"mkdir", e});
            else {
                DWORD attr = GetFileAttributesA(home.c_str());
                if (attr == INVALID_FILE_ATTRIBUTES) persist::Report("nand", {"lookup", GetLastError()});
                else if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) persist::Report("nand", {"mkdir", ERROR_DIRECTORY});
            }
        }
        // A copy left by a run that stopped mid-write: the save it was meant to replace is still whole.
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA((home + "\\*" + kTmp).c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (!DeleteFileA((home + "\\" + fd.cFileName).c_str()))
                    persist::Report("nand", {"discard unfinished write", GetLastError()});
            } while (FindNextFileA(h, &fd));
            FindClose(h);
        }
        int b = savebackup::AtGameStart();
        if (b > 0) sdk_log("save backed up");
        if (savebackup::Guarded() && b >= 0) HealSave();
    }
    return home;
}

std::string HostPath(const char* path) {
    std::string p = Home();
    if (*path != '/') p += '\\';
    for (const char* c = path; *c; c++) p += (*c == '/') ? '\\' : *c;
    return p;
}

// A failed read open is not a recoverable error to ReadMemoryCardFile: after the checks,
// even "busy" makes MemCardSystemLoad reset the chunks and request a new save.
int SaveIndex(const char* path) {
    if (*path == '/') ++path;
    return !_stricmp(path, "foo.bar") ? 0 : !_stricmp(path, "banner.bin") ? 1 : -1;
}
bool SavePart(const char* path) { return SaveIndex(path) >= 0; }

void RetrySave(const char* path, DWORD error) {
    const char* message = "Another program is using your save file (often an antivirus, or a cloud sync like OneDrive), "
                          "so the game can't read it yet.\n\n"
                          "Retry to try again, or Cancel to close the game. Your save isn't changed either way.";
    const bool ask = !getenv("NICECRASH_HIDEWINDOW") && !kiosk::Active();
    // The launcher finds this line, the repair's and the retry line in the log (lib/savelog.h) to say why a run closed.
    fprintf(stderr, "[nand] %s " NC_LOG_SAVE_BUSY " or can't be opened (error %lu): %s\n", path, error,
            ask ? "asking to retry or cancel" : "closing, the save unchanged (no box in a hidden or kiosk run)");
    fflush(stderr);
    if (ask && MessageBoxA(nullptr, message, PROJECT_NAME,
                           MB_RETRYCANCEL | MB_ICONWARNING | MB_TOPMOST | MB_SETFOREGROUND) == IDRETRY) {
        fprintf(stderr, NC_LOG_RETRY "\n");
        return;
    }
    if (ask) fprintf(stderr, "[nand] cancel: closing, the save unchanged\n");
    fflush(stderr);
    ExitProcess(1);
}

// Return null only for an absent file this process has never seen. Once seen, a missing file is not a new player.
FILE* OpenSave(const char* path, const std::string& p) {
    bool& seen = g_seen[SaveIndex(path)];
    for (;;) {
        DWORD error = 0;
        for (int i = 0; i < 10; ++i) {
            if (i) Sleep(100);
            if (GetFileAttributesA(p.c_str()) == INVALID_FILE_ATTRIBUTES) {
                error = GetLastError();
                if (!seen && (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)) return nullptr;
            } else {
                seen = true;
                if (FILE* f = fopen(p.c_str(), "rb")) return f;
                error = GetLastError();
                if (errno != EACCES && error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION) break;
            }
        }
        RetrySave(path, error);
        seen = true;
    }
}

bool IsMain(const char* path) {
    if (*path == '/') ++path;
    return !_stricmp(path, "foo.bar");
}

// The main save, held open for the length of a banner repair: opened for reading and shared for reading only, so no
// other program can write, rename or delete it meanwhile.
struct MainPin {
    HANDLE file;
    explicit MainPin(const std::string& path)
        : file(CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr)) {}
    ~MainPin() {
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    }
    bool Matches(const std::string& expected) const {
        LARGE_INTEGER size, zero = {};
        if (!GetFileSizeEx(file, &size) || size.QuadPart != (LONGLONG)expected.size() ||
            !SetFilePointerEx(file, zero, nullptr, FILE_BEGIN))
            return false;
        std::string bytes(expected.size(), 0);
        DWORD n;
        return ReadFile(file, &bytes[0], (DWORD)bytes.size(), &n, nullptr) && n == bytes.size() && bytes == expected;
    }
};

// A banner repair that can't finish: the player retries or closes the game. There is no "carry on", because the game
// would go on to take the save for a broken one and start a new one. Where no box can be shown, the game closes.
void RetryRepair(const char* why) {
    const std::string message = std::string("Part of your save (the file banner.bin) is missing or damaged, and ") + why +
                                "\n\nRetry to try again, or Cancel to close the game. Your progress isn't changed either way.";
    const bool ask = !getenv("NICECRASH_HIDEWINDOW") && !kiosk::Active();
    // One line, and always this beginning: the launcher finds it and says why the game closed (lib/savelog.h).
    fprintf(stderr, NC_LOG_BANNER_REPAIR "%s %s\n", why,
            ask ? "Asking to retry or cancel." : "Closing, the progress unchanged (no box in a hidden or kiosk run).");
    fflush(stderr);
    if (ask && MessageBoxA(nullptr, message.c_str(), PROJECT_NAME,
                           MB_RETRYCANCEL | MB_ICONWARNING | MB_TOPMOST | MB_SETFOREGROUND) == IDRETRY) {
        fprintf(stderr, NC_LOG_RETRY "\n");
        return;
    }
    if (ask) fprintf(stderr, "[nand] cancel: closing, the progress unchanged\n");
    fflush(stderr);
    ExitProcess(1);
}

// The game found banner.bin missing or the wrong size, with a save beside it. A save that is exactly what the game
// writes gets a new banner, the one the game itself would write (`load`: its banner resource, from the player's game
// files), and loads as usual. The pair as found goes to the save backups first, and the save itself is never written.
// 1 = the banner is right now. 0 = not a case for this (the save isn't whole): the game goes on as it did before.
// Null `why` with -1 = a file of the save was busy (the caller asks, as for any save in use); otherwise *why says what
// couldn't be done.
int RepairBanner(const char* name, void* (*load)(s32*), int (*release)(void*), int (*bannerOK)(), const char** why) {
    using namespace savebackup;
    *why = nullptr;
    const auto fail = [&](const char* what) {
        *why = what;
        return -1;
    };
    const std::string dir = Home(), path = HostPath("banner.bin");
    MainPin main(HostPath(name));
    Files before;
    if (main.file == INVALID_HANDLE_VALUE) return -1;
    persist::Error unread;
    std::string which;
    if (!Load(dir, before, nullptr, nullptr, &unread, &which)) {
        // Another file in the save folder that can't be read (held by a sync program, too big, a name this PC's code
        // page can't hold) is not "your save is in use", and no Retry would end it: no repair then, and the game goes on
        // as it did before there was one. With such a file no backup can be made either, so the save guard keeps the
        // save from being replaced.
        const bool listing = !unread || !strcmp(unread.step, "enumerate") || !strcmp(unread.step, "resolve");
        if (listing || !_stricmp(which.c_str(), "foo.bar") || !_stricmp(which.c_str(), "banner.bin")) return -1;
        fprintf(stderr, "[nand] banner repair left out: a file in the save folder that isn't part of the save couldn't be "
                        "read (%s, %s=%lu). The game goes on as it does without the repair.\n",
                unread.step, unread.domain, (unsigned long)unread.code);
        return 0;
    }
    if (!before.count("foo.bar")) return -1;
    if (!WholeMain(before)) return 0;
    if (!main.Matches(before.at("foo.bar"))) return -1;  // changed while it was read
    if (WholePair(before)) return bannerOK() ? 1 : 0;    // put right meanwhile (a sync program), or not about its size

    s32 size = 0;
    void* data = load(&size);
    std::string banner;
    if (data) {
        if (size == (s32)BannerSize) banner.assign((const char*)data, BannerSize);
        release(data);
    }
    if (banner.size() != BannerSize) return fail("the game couldn't read a new one from your game files.");

    // The pair as it was found is kept with the save backups, and read back, before anything is written.
    std::string copy;
    Files saved;
    if (BackUp(&copy) < 0 || copy.empty() || !Load(Dir() + "\\" + copy, saved) || saved != before)
        return fail("the game couldn't make a backup of your save before replacing it. Check that the drive has free space.");
    // The new banner is written whole beside the old one, read back, and moved over it in one step. (The game's own
    // writer opens the old file for update, which would leave the end of a banner that is too long.)
    const std::string stage = path + ".repair.nctmp";
    const char* unwritten = "the game couldn't write a new one. Check that the drive has free space and that no other program is "
                            "using your save. Your save as it was found is kept with your save backups (launcher, Settings > Files).";
    if (!Put(stage, banner)) return fail(unwritten);
    std::string bytes(BannerSize, 0);
    FILE* f = fopen(stage.c_str(), "rb");
    bool ok = f && fread(&bytes[0], 1, bytes.size(), f) == bytes.size() && fgetc(f) == EOF && !ferror(f) && bytes == banner;
    if (f && fclose(f)) ok = false;
    Files current;
    ok = ok && Load(dir, current) && current == before && main.Matches(before.at("foo.bar"));
    const auto prior = before.find("banner.bin");
    const bool had = prior != before.end();
    if (!ok || !MoveFileExA(stage.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH | (had ? MOVEFILE_REPLACE_EXISTING : 0))) {
        DeleteFileA(stage.c_str());
        return fail(unwritten);
    }
    Files after;
    if (!Load(dir, after) || !WholePair(after) || after.at("banner.bin") != banner || after.at("foo.bar") != before.at("foo.bar") ||
        !main.Matches(before.at("foo.bar")) || !bannerOK()) {
        // The old banner goes back, unless something else has changed the file since: that is never written over.
        // Either way the pair as found is in the save backups.
        Files check;
        if (Load(dir, check) && check.count("banner.bin") && check.at("banner.bin") == banner) {
            if (had) Put(path, prior->second);
            else DeleteFileA(path.c_str());
        }
        return fail("the new one didn't pass the game's check. Your save as it was found is kept with your save backups (launcher, "
                    "Settings > Files).");
    }
    fprintf(stderr, "[nand] banner.bin was missing or the wrong size: a new one was written from the game files. The save "
                    "itself is unchanged, and the files as found are in the save backups (%s).\n", copy.c_str());
    return 1;
}

// Before a delete (always) or a replacement of a save this run hasn't read whole (g_saveUnread): a reset image can pass
// the checksum, so the previous bytes are kept as a verified copy in nand_backups. BackUp ignores .nctmp and reuses an
// identical copy. If no copy can be made, the save is not touched.
bool PreserveSave(const char* path, bool always) {
    if (!IsMain(path) || (!always && !g_saveUnread) || !savebackup::Guarded() || savebackup::BackUp() >= 0) return true;
    const char* message = "Your progress wasn't saved, to keep your previous save safe: the game couldn't make a backup "
                          "of it first. Check that the drive has free space.";
    fprintf(stderr, "[nand] %s\n", always ? "delete refused: no backup of the save could be made, so it was kept"
                                            : "save refused: no backup of the previous save could be made, so it was kept");
    // A refused delete only logs: the game goes on to save a new profile, and that save, refused in turn, tells the player.
    if (!always && !getenv("NICECRASH_HIDEWINDOW") && !kiosk::Active())
        MessageBoxA(nullptr, message, PROJECT_NAME, MB_OK | MB_ICONERROR | MB_TOPMOST | MB_SETFOREGROUND);
    return false;
}

s32 Done(s32 r, NANDAsyncCallback cb, NANDCommandBlock* block, NANDFileInfo* info = nullptr) {
    if (block) {
        block->callback = cb;
        if (info) block->info = info;
    }
    if (cb) cb(r, block);
    return NAND_RESULT_OK;  // the request was accepted
}

}  // namespace

extern "C" {

// From the game's save check (patches/banner-repair.patch.txt), when its banner test failed and a save is there.
// 1 = the banner is right now, 0 = go on as before.
int port_repair_banner(const char* name, void* (*load)(s32*), int (*release)(void*), int (*bannerOK)()) {
    for (;;) {
        const char* why;
        const int r = RepairBanner(name, load, release, bannerOK, &why);
        if (r >= 0) return r;
        if (why) RetryRepair(why);
        else RetrySave(name, ERROR_SHARING_VIOLATION);  // 0.6.6's box and log line for a save in use
    }
}

s32 NANDInit(void) { return NAND_RESULT_OK; }

s32 NANDCreate(const char* path, u8 perm, u8 attr) {
    std::string p = HostPath(path);
    if (GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES) return NAND_RESULT_EXISTS;
    if (SavePart(path)) {  // a denied attribute check or a concurrent create must never truncate a save
        HANDLE h = CreateFileA(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            const DWORD e = GetLastError();
            if (e == ERROR_FILE_EXISTS) return NAND_RESULT_EXISTS;
            persist::Report("nand", {"create", e});
            return NAND_RESULT_ACCESS;
        }
        CloseHandle(h);
        g_seen[SaveIndex(path)] = true;
        return NAND_RESULT_OK;
    }
    FILE* f = fopen(p.c_str(), "wb");
    if (!f) {
        persist::Report("nand", persist::Crt("create"));
        return NAND_RESULT_ACCESS;
    }
    if (fclose(f)) {
        persist::Report("nand", persist::Crt("create close"));
        return NAND_RESULT_ACCESS;
    }
    return NAND_RESULT_OK;
}
s32 NANDCreateAsync(const char* path, u8 perm, u8 attr, NANDAsyncCallback cb, NANDCommandBlock* block) {
    return Done(NANDCreate(path, perm, attr), cb, block);
}

s32 NANDDelete(const char* path) {
    std::string p = HostPath(path);
    const int part = SaveIndex(path);
    if (GetFileAttributesA(p.c_str()) == INVALID_FILE_ATTRIBUTES) {
        const DWORD e = GetLastError();
        if (part != 0 || persist::Missing(e)) {
            if (part == 0) g_mainDeleteRefused = false;
            if (!persist::Missing(e)) persist::Report("nand", {"delete lookup", e});
            return NAND_RESULT_NOEXISTS;
        }
        // foo.bar there but not even its attributes readable (access denied): not deleted, and banner.bin stays with it
        fprintf(stderr, "[nand] delete refused: foo.bar can't be checked (error %lu), so it was kept\n", e);
        g_mainDeleteRefused = true;
        g_saveUnread = true;
        return NAND_RESULT_ACCESS;
    }
    if (part == 1 && g_mainDeleteRefused) {  // never half a save: the game deletes foo.bar, then banner.bin
        fprintf(stderr, "[nand] delete refused: banner.bin kept with the save it belongs to\n");
        return NAND_RESULT_ACCESS;
    }
    if (part == 0) g_saveUnread = true;  // deleted or not, the next save over it is guarded
    bool ok = PreserveSave(path, true);
    if (ok && !DeleteFileA(p.c_str())) {
        persist::Report("nand", {"delete", GetLastError()});
        ok = false;
    }
    if (part == 0) g_mainDeleteRefused = !ok;
    if (!ok) return NAND_RESULT_ACCESS;
    if (part >= 0) g_seen[part] = false;  // gone by the game's own choice: a new player from here
    sdk_log("NANDDelete %s", path);
    return NAND_RESULT_OK;
}
s32 NANDDeleteAsync(const char* path, NANDAsyncCallback cb, NANDCommandBlock* block) {
    return Done(NANDDelete(path), cb, block);
}

s32 NANDOpen(const char* path, NANDFileInfo* info, u8 mode) {
    std::string p = HostPath(path);
    const bool readSave = mode == 1 && SavePart(path);
    if (!readSave && GetFileAttributesA(p.c_str()) == INVALID_FILE_ATTRIBUTES) {
        DWORD e = GetLastError();
        if (!persist::Missing(e)) persist::Report("nand", {mode == 1 ? "read lookup" : "write lookup", e});
        return NAND_RESULT_NOEXISTS;
    }
    int fd;
    for (;;) {
        fd = 0;
        while (fd < 16 && g_fds[fd]) fd++;
        if (fd < 16) break;
        if (!readSave) {
            persist::Report("nand", {mode == 1 ? "read open" : "write open", ERROR_TOO_MANY_OPEN_FILES});
            return NAND_RESULT_MAXFD;
        }
        RetrySave(path, ERROR_TOO_MANY_OPEN_FILES);
    }
    std::string open = p;
    if (mode != 1) {  // 1 = read, 2 = write, 3 = read/write: writes go to a copy (g_commitTo)
        open = p + kTmp;
        DWORD error = 0;
        bool copied = false;  // the save may be held for a moment (antivirus, OneDrive): try for about a second
        for (int i = 0; i < 10 && !copied; i++) {
            copied = CopyFileA(p.c_str(), open.c_str(), FALSE) != 0;
            if (copied) break;
            error = GetLastError();
            if (error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION) break;
            Sleep(100);
        }
        if (!copied) {
            persist::Report("nand", {"stage", error});
            return NAND_RESULT_ACCESS;
        }
    }
    FILE* f = readSave ? OpenSave(path, p) : fopen(open.c_str(), mode == 1 ? "rb" : "r+b");
    if (readSave && !f) {
        if (IsMain(path)) g_saveUnread = true;  // missing: whatever is saved next may land on one that comes back
        return NAND_RESULT_NOEXISTS;
    }
    if (!f) {
        persist::Report("nand", persist::Crt(mode == 1 ? "read open" : "write open"));
        return NAND_RESULT_ACCESS;
    }
    g_fds[fd] = f;
    g_readFailed[fd] = g_writeFailed[fd] = false;
    g_mainRead[fd] = readSave && IsMain(path);
    g_readBad[fd] = false;
    g_readGot[fd] = 0;
    g_readLen[fd] = g_mainRead[fd] ? (unsigned long long)_filelengthi64(_fileno(f)) : 0;
    g_commitTo[fd] = mode == 1 ? std::string() : p;
    memset(info, 0, sizeof *info);
    info->fd = fd;
    info->access = mode;
    snprintf(info->openPath, sizeof info->openPath, "%s", path);
    return NAND_RESULT_OK;
}
s32 NANDOpenAsync(const char* path, NANDFileInfo* info, u8 mode, NANDAsyncCallback cb, NANDCommandBlock* block) {
    return Done(NANDOpen(path, info, mode), cb, block, info);
}

s32 NANDClose(NANDFileInfo* info) {
    if (!info || info->fd < 0 || info->fd >= 16 || !g_fds[info->fd]) return NAND_RESULT_INVALID;
    FILE* f = g_fds[info->fd];
    const int fd = info->fd;
    std::string to;
    to.swap(g_commitTo[fd]);
    const bool readFailed = g_readFailed[fd];
    bool ok = !g_writeFailed[fd];
    g_fds[fd] = nullptr;
    info->fd = -1;
    if (to.empty()) {
        if (g_mainRead[fd] && !g_readBad[fd] && g_readLen[fd] && g_readGot[fd] >= g_readLen[fd]) g_saveUnread = false;
        g_mainRead[fd] = false;
        if (fclose(f) && !readFailed) persist::Report("nand", persist::Crt("read close"));
        return NAND_RESULT_OK;
    }
    std::string tmp = to + kTmp;
    persist::Error error;
    errno = 0;
    if (fflush(f) || ferror(f)) error = persist::Crt("buffer");
    if (ok && !error) error = FileFlushError(FlushFileBuffers((HANDLE)_get_osfhandle(_fileno(f))), "nand");
    if (fclose(f) && !error) error = persist::Crt("close");
    // The save on disk is one this run has not read through (locked or cut short earlier): it is set aside first.
    const bool kept = !ok || error || PreserveSave(info->openPath, false);
    if (!ok || error || !kept) {
        if (ok && error && !readFailed) persist::Report("nand", error);  // A transfer error was already reported.
        DeleteFileA(tmp.c_str());
        return NAND_RESULT_ACCESS;
    }
    // Antivirus, OneDrive or the search indexer may hold the save for a moment: try for about a second.
    bool moved = false;
    for (int i = 0; i < 10 && !moved; i++) {
        moved = MoveFileExA(tmp.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
        if (!moved) {
            error = {"replace", GetLastError()};
            Sleep(100);
        }
    }
    if (!moved) {
        persist::Report("nand", error);
        DeleteFileA(tmp.c_str());
        return NAND_RESULT_ACCESS;
    }
    if (IsMain(info->openPath)) g_saveUnread = false;  // the save on disk is now this run's own
    if (SavePart(info->openPath)) g_seen[SaveIndex(info->openPath)] = true;
    return NAND_RESULT_OK;
}
s32 NANDCloseAsync(NANDFileInfo* info, NANDAsyncCallback cb, NANDCommandBlock* block) {
    return Done(NANDClose(info), cb, block, info);
}

// Read/Write return the byte count (>= 0) or an error.
s32 NANDRead(NANDFileInfo* info, void* buf, u32 len) {
    if (!info || info->fd < 0 || info->fd >= 16 || !g_fds[info->fd]) return NAND_RESULT_INVALID;
    FILE* f = g_fds[info->fd];
    errno = 0;
    const size_t n = fread(buf, 1, len, f);
    if (g_mainRead[info->fd]) {
        g_readGot[info->fd] += n;
        if (n != len) g_readBad[info->fd] = g_saveUnread = true;  // short or failed: the game takes the save for unreadable
    }
    // A short read at ordinary EOF is legal. Keep the SDK byte count even on an I/O error.
    if (n < len && ferror(f) && !g_readFailed[info->fd] && !g_writeFailed[info->fd]) {
        g_readFailed[info->fd] = true;
        persist::Report("nand", persist::Crt("read"));
    }
    return (s32)n;
}
s32 NANDReadAsync(NANDFileInfo* info, void* buf, u32 len, NANDAsyncCallback cb, NANDCommandBlock* block) {
    return Done(NANDRead(info, buf, len), cb, block, info);
}

s32 NANDWrite(NANDFileInfo* info, const void* buf, u32 len) {
    if (!info || info->fd < 0 || info->fd >= 16 || !g_fds[info->fd]) return NAND_RESULT_INVALID;
    FILE* f = g_fds[info->fd];
    if (g_writeFailed[info->fd]) return NAND_RESULT_ACCESS;
    errno = 0;
    const size_t n = fwrite(buf, 1, len, f);
    if (n != len || fflush(f) != 0 || ferror(f)) {
        g_writeFailed[info->fd] = true;
        if (!g_readFailed[info->fd] || n != len) persist::Report("nand", persist::Crt(n != len ? "write" : "buffer"));
        return NAND_RESULT_ACCESS;
    }
    return (s32)n;
}
s32 NANDWriteAsync(NANDFileInfo* info, const void* buf, u32 len, NANDAsyncCallback cb, NANDCommandBlock* block) {
    return Done(NANDWrite(info, buf, len), cb, block, info);
}

s32 NANDSeek(NANDFileInfo* info, s32 offset, s32 whence) {
    if (!info || info->fd < 0 || info->fd >= 16 || !g_fds[info->fd]) return NAND_RESULT_INVALID;
    FILE* f = g_fds[info->fd];
    if (fseek(f, offset, whence == 0 ? SEEK_SET : whence == 1 ? SEEK_CUR : SEEK_END)) {
        persist::Report("nand", persist::Crt("seek"));
        return NAND_RESULT_INVALID;
    }
    long pos = ftell(f);
    if (pos < 0) persist::Report("nand", persist::Crt("tell"));
    return (s32)pos;
}

s32 NANDGetLength(NANDFileInfo* info, u32* length) {
    if (!info || info->fd < 0 || info->fd >= 16 || !g_fds[info->fd]) return NAND_RESULT_INVALID;
    FILE* f = g_fds[info->fd];
    // Preserve the SDK result and position-restoration attempt. Report the first failure only.
    persist::Error error;
    long pos = ftell(f);
    if (pos < 0) error = persist::Crt("tell");
    if (fseek(f, 0, SEEK_END) && !error) error = persist::Crt("seek end");
    long end = ftell(f);
    if (end < 0 && !error) error = persist::Crt("length");
    *length = (u32)end;
    if (fseek(f, pos, SEEK_SET) && !error) error = persist::Crt("restore position");
    if (error) persist::Report("nand", error);
    return NAND_RESULT_OK;
}

// Free space: the PC always has room (answer 0 = no shortage).
s32 NANDCheck(u32 neededBlocks, u32 neededFiles, u32* answer) {
    if (answer) *answer = 0;
    return NAND_RESULT_OK;
}

}  // extern "C"
