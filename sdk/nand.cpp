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
bool g_writeFailed[16];  // A later successful flush cannot repair an earlier short write.
// A file opened for writing is written as a copy, <name>.nctmp, which replaces the save only when the game closes it
// complete: a crash, power cut or quit in the middle leaves the last whole save, not a torn one (review finding 9).
std::string g_commitTo[16];
const char* const kTmp = ".nctmp";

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
    fprintf(stderr, "[nand] %s\n", m.c_str());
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
            fprintf(stderr, "[nand] %s\n", message);
            if (!getenv("NICECRASH_HIDEWINDOW") && !kiosk::Active())
                MessageBoxA(nullptr, message, PROJECT_NAME, MB_OK | MB_ICONERROR);
            ExitProcess(1);
        }
        // Said once, and loudly when the folder can't be used: a broken path (a test script's NICECRASH_NAND split
        // at a space, 2026-11-23) made every save fail without a word.
        if (!CreateDirectoryA(home.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
            sdk_log("NAND folder [%s] cannot be created (error %lu): saves will fail", home.c_str(), GetLastError());
        else
            sdk_log("NAND folder %s", home.c_str());
        // A copy left by a run that stopped mid-write: the save it was meant to replace is still whole.
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA((home + "\\*" + kTmp).c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                DeleteFileA((home + "\\" + fd.cFileName).c_str());
                sdk_log("unfinished save write %s discarded", fd.cFileName);
            } while (FindNextFileA(h, &fd));
            FindClose(h);
        }
        int b = savebackup::AtGameStart();
        if (b) sdk_log(b > 0 ? "save backed up to %s" : "the save could not be backed up to %s", savebackup::Dir().c_str());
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
bool SavePart(const char* path) {
    if (*path == '/') ++path;
    return !_stricmp(path, "foo.bar") || !_stricmp(path, "banner.bin");
}

void RetrySave(const char* path, DWORD error) {
    const char* message = "Your save file is busy or can't be opened. Close any app using it and try again.\n\n"
                          "Retry to load your save, or Cancel to close the game without replacing it.";
    fprintf(stderr, "[nand] %s (error %lu): %s\n", path, error, message);
    if (!getenv("NICECRASH_HIDEWINDOW") && !kiosk::Active() &&
        MessageBoxA(nullptr, message, PROJECT_NAME, MB_RETRYCANCEL | MB_ICONWARNING | MB_TOPMOST) == IDRETRY)
        return;
    ExitProcess(1);
}

// Return null only for an absent file. Once seen, a disappearing file is also unsafe.
FILE* OpenSave(const char* path, const std::string& p) {
    bool seen = false;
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

// A reset image can pass the checksum. Keep the previous bytes even if the game has
// saved since startup. BackUp ignores .nctmp and reuses an identical verified copy.
bool PreserveSave(const char* path) {
    if (*path == '/') ++path;
    if (_stricmp(path, "foo.bar") || !savebackup::Guarded() || savebackup::BackUp() >= 0) return true;
    const char* message = "Couldn't back up your save. The previous save was kept. Check free space and file access.";
    fprintf(stderr, "[nand] %s\n", message);
    if (!getenv("NICECRASH_HIDEWINDOW") && !kiosk::Active())
        MessageBoxA(nullptr, message, PROJECT_NAME, MB_OK | MB_ICONERROR);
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

s32 NANDInit(void) { return NAND_RESULT_OK; }

s32 NANDCreate(const char* path, u8 perm, u8 attr) {
    std::string p = HostPath(path);
    if (GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES) return NAND_RESULT_EXISTS;
    if (SavePart(path)) {  // a denied attribute check or a concurrent create must never truncate a save
        HANDLE h = CreateFileA(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE)
            return GetLastError() == ERROR_FILE_EXISTS ? NAND_RESULT_EXISTS : NAND_RESULT_ACCESS;
        CloseHandle(h);
        return NAND_RESULT_OK;
    }
    FILE* f = fopen(p.c_str(), "wb");
    if (!f) {
        sdk_log("NANDCreate %s: cannot create %s", path, p.c_str());
        return NAND_RESULT_ACCESS;
    }
    fclose(f);
    sdk_log("NANDCreate %s", path);
    return NAND_RESULT_OK;
}
s32 NANDCreateAsync(const char* path, u8 perm, u8 attr, NANDAsyncCallback cb, NANDCommandBlock* block) {
    return Done(NANDCreate(path, perm, attr), cb, block);
}

s32 NANDDelete(const char* path) {
    std::string p = HostPath(path);
    if (GetFileAttributesA(p.c_str()) == INVALID_FILE_ATTRIBUTES) return NAND_RESULT_NOEXISTS;
    if (!PreserveSave(path) || !DeleteFileA(p.c_str())) return NAND_RESULT_ACCESS;
    sdk_log("NANDDelete %s", path);
    return NAND_RESULT_OK;
}
s32 NANDDeleteAsync(const char* path, NANDAsyncCallback cb, NANDCommandBlock* block) {
    return Done(NANDDelete(path), cb, block);
}

s32 NANDOpen(const char* path, NANDFileInfo* info, u8 mode) {
    std::string p = HostPath(path);
    const bool readSave = mode == 1 && SavePart(path);
    if (!readSave && GetFileAttributesA(p.c_str()) == INVALID_FILE_ATTRIBUTES) return NAND_RESULT_NOEXISTS;
    int fd;
    for (;;) {
        fd = 0;
        while (fd < 16 && g_fds[fd]) fd++;
        if (fd < 16) break;
        if (!readSave) return NAND_RESULT_MAXFD;
        RetrySave(path, ERROR_TOO_MANY_OPEN_FILES);
    }
    std::string open = p;
    if (mode != 1) {  // 1 = read, 2 = write, 3 = read/write: writes go to a copy (g_commitTo)
        open = p + kTmp;
        bool copied = false;  // the save may be held for a moment (antivirus, OneDrive): try for about a second
        for (int i = 0; i < 10 && !copied; i++) {
            copied = CopyFileA(p.c_str(), open.c_str(), FALSE) != 0;
            if (!copied && GetLastError() != ERROR_SHARING_VIOLATION && GetLastError() != ERROR_LOCK_VIOLATION) break;
            if (!copied) Sleep(100);
        }
        if (!copied) {
            sdk_log("NANDOpen %s (mode %d): cannot copy to %s (error %lu)", path, mode, open.c_str(), GetLastError());
            return NAND_RESULT_ACCESS;
        }
    }
    FILE* f = readSave ? OpenSave(path, p) : fopen(open.c_str(), mode == 1 ? "rb" : "r+b");
    if (readSave && !f) return NAND_RESULT_NOEXISTS;
    if (!f) {
        sdk_log("NANDOpen %s (mode %d): cannot open %s", path, mode, p.c_str());
        return NAND_RESULT_ACCESS;
    }
    g_fds[fd] = f;
    g_writeFailed[fd] = false;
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
    std::string to;
    to.swap(g_commitTo[info->fd]);
    bool ok = !g_writeFailed[info->fd];
    g_fds[info->fd] = nullptr;
    info->fd = -1;
    if (to.empty()) {
        fclose(f);
        return NAND_RESULT_OK;
    }
    std::string tmp = to + kTmp;
    ok = fflush(f) == 0 && !ferror(f) && ok;
    if (ok) ok = FileFlushOK(FlushFileBuffers((HANDLE)_get_osfhandle(_fileno(f))), tmp.c_str());
    ok = fclose(f) == 0 && ok;
    if (ok) ok = PreserveSave(info->openPath);
    if (!ok) {
        sdk_log("NANDClose: incomplete write, keeping %s", to.c_str());
        DeleteFileA(tmp.c_str());
        return NAND_RESULT_ACCESS;
    }
    // Antivirus, OneDrive or the search indexer may hold the save for a moment: try for about a second.
    bool moved = false;
    for (int i = 0; i < 10 && !moved; i++) {
        moved = MoveFileExA(tmp.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
        if (!moved) Sleep(100);
    }
    if (!moved) {
        sdk_log("NANDClose: cannot replace %s (error %lu)", to.c_str(), GetLastError());
        DeleteFileA(tmp.c_str());
        return NAND_RESULT_ACCESS;
    }
    return NAND_RESULT_OK;
}
s32 NANDCloseAsync(NANDFileInfo* info, NANDAsyncCallback cb, NANDCommandBlock* block) {
    return Done(NANDClose(info), cb, block, info);
}

// Read/Write return the byte count (>= 0) or an error.
s32 NANDRead(NANDFileInfo* info, void* buf, u32 len) {
    if (!info || info->fd < 0 || info->fd >= 16 || !g_fds[info->fd]) return NAND_RESULT_INVALID;
    return (s32)fread(buf, 1, len, g_fds[info->fd]);
}
s32 NANDReadAsync(NANDFileInfo* info, void* buf, u32 len, NANDAsyncCallback cb, NANDCommandBlock* block) {
    return Done(NANDRead(info, buf, len), cb, block, info);
}

s32 NANDWrite(NANDFileInfo* info, const void* buf, u32 len) {
    if (!info || info->fd < 0 || info->fd >= 16 || !g_fds[info->fd]) return NAND_RESULT_INVALID;
    FILE* f = g_fds[info->fd];
    if (g_writeFailed[info->fd]) return NAND_RESULT_ACCESS;
    const size_t n = fwrite(buf, 1, len, f);
    if (n != len || fflush(f) != 0 || ferror(f)) {
        g_writeFailed[info->fd] = true;
        return NAND_RESULT_ACCESS;
    }
    return (s32)n;
}
s32 NANDWriteAsync(NANDFileInfo* info, const void* buf, u32 len, NANDAsyncCallback cb, NANDCommandBlock* block) {
    return Done(NANDWrite(info, buf, len), cb, block, info);
}

s32 NANDSeek(NANDFileInfo* info, s32 offset, s32 whence) {
    if (!info || info->fd < 0 || info->fd >= 16 || !g_fds[info->fd]) return NAND_RESULT_INVALID;
    if (fseek(g_fds[info->fd], offset, whence == 0 ? SEEK_SET : whence == 1 ? SEEK_CUR : SEEK_END)) return NAND_RESULT_INVALID;
    return (s32)ftell(g_fds[info->fd]);
}

s32 NANDGetLength(NANDFileInfo* info, u32* length) {
    if (!info || info->fd < 0 || info->fd >= 16 || !g_fds[info->fd]) return NAND_RESULT_INVALID;
    FILE* f = g_fds[info->fd];
    long pos = ftell(f);
    fseek(f, 0, SEEK_END);
    *length = (u32)ftell(f);
    fseek(f, pos, SEEK_SET);
    return NAND_RESULT_OK;
}

// Free space: the PC always has room (answer 0 = no shortage).
s32 NANDCheck(u32 neededBlocks, u32 neededFiles, u32* answer) {
    if (answer) *answer = 0;
    return NAND_RESULT_OK;
}

}  // extern "C"
