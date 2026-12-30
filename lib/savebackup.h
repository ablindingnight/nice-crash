// Automatic save backups. The game, before it first touches the save, copies it to <save folder>_backups\<when it was
// last saved>\ unless an identical copy is there already; the newest KEEP stay. The launcher (Game files page) puts
// one back, after backing up the save it replaces.
// Only the player's own save is backed up: not a test run's (NICECRASH_NAND), unless NICECRASH_SAVEBACKUP=1.
#pragma once
#include <windows.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <io.h>
#include <map>
#include <string>
#include <vector>
#include "portconfig.h"
#include "fileflush.h"

namespace savebackup {

enum { KEEP = 10 };
typedef std::map<std::string, std::string> Files;  // name -> contents

inline std::string SaveDir() {
    const char* e = getenv("NICECRASH_NAND");
    return e && *e ? std::string(e) : portcfg::Dir() + "\\nand";
}
inline std::string Dir() { return SaveDir() + "_backups"; }

// The game holds this while it runs (however it was started), so that the launcher never swaps a save in use.
inline const char* RunningName() { return "NiceCrashSaveInUse"; }
// Existence of the marker is the claim. Create and test it in one operation.
inline HANDLE TryClaimSave() {
    HANDLE h = CreateMutexA(nullptr, FALSE, RunningName());
    if (h && GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(h);
        return nullptr;
    }
    return h;
}
// The game's handle stays open until process exit.
inline bool MarkRunning() { return TryClaimSave() != nullptr; }
// Held with the claim while the launcher's updater backs up the save, so that a game started then can say why it has
// to wait, rather than that it is already running.
inline std::string BackingUpName() { return std::string(RunningName()) + "_BackingUp"; }
// Held the same way while the launcher puts a backup back (Restore).
inline std::string RestoringName() { return std::string(RunningName()) + "_Restoring"; }
inline bool Held(const std::string& name) {
    HANDLE h = OpenMutexA(SYNCHRONIZE, FALSE, name.c_str());
    if (h) CloseHandle(h);
    return h != nullptr;
}
inline bool BackingUp() { return Held(BackingUpName()); }
inline bool Restoring() { return Held(RestoringName()); }
// Saves are guarded (the running marker, backups) unless a test points the game at its own folder.
inline bool Guarded() {
    const char* t = getenv("NICECRASH_SAVEBACKUP");
    return t ? t[0] == '1' : getenv("NICECRASH_NAND") == nullptr;
}
inline bool GameHasSave() {
    HANDLE h = OpenMutexA(SYNCHRONIZE, FALSE, RunningName());
    if (h) CloseHandle(h);
    return h != nullptr;
}

// Every file in `dir`; false if any can't be read in full. `when`: the save's own last write, as a folder name.
// A backup's name: the local time, as 2024-01-31_18-05-09.
inline std::string Stamp(const FILETIME& utc) {
    FILETIME lt;
    SYSTEMTIME t{};
    FileTimeToLocalFileTime(&utc, &lt);
    FileTimeToSystemTime(&lt, &t);
    char s[64];
    snprintf(s, sizeof s, "%04d-%02d-%02d_%02d-%02d-%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    return s;
}

// Moving "working" to a dated folder adds twelve characters. The search
// pattern and the files inside can then need an extended path.
inline std::wstring ReadFolder(const std::string& dir) {
    int count = MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, dir.c_str(), -1, nullptr, 0);
    if (!count) return {};
    std::wstring w(count, 0);
    if (!MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, dir.c_str(), -1, &w[0], count)) return {};
    w.pop_back();
    if (w.compare(0, 4, L"\\\\?\\") == 0) return w;
    DWORD need = GetFullPathNameW(w.c_str(), 0, nullptr, nullptr);
    if (!need) return {};
    std::wstring full(need, 0);
    DWORD n = GetFullPathNameW(w.c_str(), need, &full[0], nullptr);
    if (!n || n >= need) return {};
    full.resize(n);
    return full.compare(0, 2, L"\\\\") == 0 ? L"\\\\?\\UNC\\" + full.substr(2) : L"\\\\?\\" + full;
}

// which: the name of the file that couldn't be read, when the failure was one file's ("" for a name that can't be
// held, or when the folder itself couldn't be listed).
inline bool Load(const std::string& dir, Files& out, std::string* when = nullptr,
                 const char* kind = nullptr, persist::Error* why = nullptr, std::string* which = nullptr) {
    if (which) which->clear();
    auto fail = [kind, why](persist::Error e) {
        if (why) *why = e;
        if (kind) persist::Report(kind, e);
        return false;
    };
    out.clear();
    FILETIME newest{};
    const std::wstring folder = ReadFolder(dir);
    if (folder.empty()) return fail({"resolve", ERROR_INVALID_NAME});
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((folder + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        if (why && persist::Missing(e)) return false;  // optional current save, no folder yet
        return fail({"enumerate", e});
    }
    persist::Error error;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        // Put still takes narrow names. Refuse a name we could not restore exactly.
        char leaf[MAX_PATH * 3];
        wchar_t check[MAX_PATH];
        if (!WideCharToMultiByte(CP_ACP, 0, fd.cFileName, -1, leaf, sizeof leaf, nullptr, nullptr) ||
            !MultiByteToWideChar(CP_ACP, 0, leaf, -1, check, MAX_PATH) || wcscmp(check, fd.cFileName)) {
            error = {"encode name", ERROR_NO_UNICODE_TRANSLATION};
            break;
        }
        std::string n = leaf;
        auto endsWith = [&n](const char* e) { size_t k = strlen(e); return n.size() > k && n.compare(n.size() - k, k, e) == 0; };
        if (endsWith(".tmp") || endsWith(".nctmp")) continue;
        FILE* f = _wfopen((folder + L"\\" + fd.cFileName).c_str(), L"rb");
        if (!f || fd.nFileSizeHigh || fd.nFileSizeLow > (16u << 20)) {
            error = !f ? persist::Crt("open") : persist::Error{"size", ERROR_FILE_TOO_LARGE};
            if (f) fclose(f);
            if (which) *which = n;
            break;
        }
        std::string b(fd.nFileSizeLow, 0);
        errno = 0;
        if (fread(&b[0], 1, b.size(), f) != b.size()) {
            error = ferror(f) ? persist::Crt("read") : persist::Error{"read", ERROR_HANDLE_EOF};
            if (which) *which = n;
        }
        fclose(f);
        if (n != "banner.bin" && CompareFileTime(&fd.ftLastWriteTime, &newest) > 0) newest = fd.ftLastWriteTime;
        out[n] = b;
    } while (!error && FindNextFileW(h, &fd));
    if (!error && GetLastError() != ERROR_NO_MORE_FILES) error = {"enumerate", GetLastError()};
    FindClose(h);
    if (when) *when = Stamp(newest);
    return !error || fail(error);
}
// The launcher polls every two seconds. A missing folder is normal before first play.
// A locked current save must not look like a new player with no explanation in the log.
inline bool LoadCurrent(Files& out, std::string& when, bool& reported) {
    persist::Error error;
    bool ok = Load(SaveDir(), out, &when, nullptr, &error);
    bool failed = !ok && error;
    if (failed && !reported) persist::Report("current save", error);
    reported = failed;
    return ok;
}

// Is there any progress in it (more than the Wii Menu's banner)?
inline bool HasSave(const Files& f) {
    for (auto& kv : f)
        if (kv.first != "banner.bin" && !kv.second.empty()) return true;
    return false;
}

// Writes a file whole or not at all. Its data is on the disk before the rename makes it count: a rename is kept
// through a power cut sooner than the data it names (as NANDClose, sdk/nand.cpp).
inline bool Put(const std::string& path, const std::string& b) {
    std::string tmp = path + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    if (!f) return persist::Report("backup", persist::Crt("stage"));
    persist::Error error;
    errno = 0;
    if (fwrite(b.data(), 1, b.size(), f) != b.size()) error = persist::Crt("write");
    if (fflush(f) && !error) error = persist::Crt("buffer");
    if (!error) error = FileFlushError(FlushFileBuffers((HANDLE)_get_osfhandle(_fileno(f))), "backup");
    if (fclose(f) && !error) error = persist::Crt("close");
    if (!error && !MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        error = {"replace", GetLastError()};
    if (!error) return true;
    DeleteFileA(tmp.c_str());
    return persist::Report("backup", error);
}

inline bool IsBackupName(const std::string& n) {
    const char* pat = "0000-00-00_00-00-00";
    if (n.size() < 19) return false;
    for (int i = 0; i < 19; i++)
        if (pat[i] == '0' ? !(n[i] >= '0' && n[i] <= '9') : n[i] != pat[i]) return false;
    return n.size() == 19 || n[19] == '+';  // "+2": another save from the same second
}
// Newest first.
inline std::vector<std::string> List() {
    std::vector<std::string> v;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((Dir() + "\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return v;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && IsBackupName(fd.cFileName)) v.push_back(fd.cFileName);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    std::sort(v.rbegin(), v.rend());
    return v;
}

inline void RemoveFolder(const std::string& dir) {
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((dir + "\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) DeleteFileA((dir + "\\" + fd.cFileName).c_str());
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryA(dir.c_str());
}

// The game checks its save as below (game/mcsys.cpp, MemCardSystemLoad) and takes one that fails for none at all,
// without a word. Only a save that is there can be damaged: no file is a new player.
// The game reads SIZE bytes: the 0x20D0-byte header, then its seven chunks, rounded up to 8 KiB (GetMemCardFileSize).
// The header must say version 4 and exactly that much data, its checksum must hold, and every chunk it lists must be
// one of the game's, in the game's version and size (FindMemCardChunk). The chunks are those the game adds
// (AddMemCardChunk: options.cpp, ident.cpp, stats.cpp, achieve.cpp, pathcareer.cpp, unk_8020F3B4.cpp, rep.cpp), the same
// in the 32-bit and the 64-bit game. A change to one of them changes the game's own check too: change them here with it.
// `whole`: the stricter question the banner repair asks, "is this exactly what the game writes?": the exact size, and
// all seven chunks in the game's order.
inline bool MainDamaged(const Files& f, bool whole) {
    auto it = f.find("foo.bar");
    if (it == f.end()) return false;
    const std::string& b = it->second;
    enum : unsigned { HEAD = 0x20D0, SIZE = 0x54000, TABLE = 0x2058, MAXCHUNKS = 10 };
    struct Chunk { unsigned cookie, version, size; };
    static const Chunk chunks[] = {
        {0x4F505473, 6, 28008},   // 'OPTs' options
        {0x49646E74, 2, 9788},    // 'Idnt' players' names
        {0x53746174, 7, 255952},  // 'Stat' stats and records
        {0x41434856, 3, 8320},    // 'ACHV' achievements
        {0x50435252, 1, 32},      // 'PCRR' career progress
        {0x546D7573, 0, 25600},   // 'Tmus' track music
        {0x52657030, 0, 12},      // 'Rep0'
    };
    if (b.size() < SIZE) return true;  // more is not read
    unsigned h[6];  // at 0x2040: magic, version, header size, data size, checksum, chunk count
    memcpy(h, b.data() + 0x2040, sizeof h);
    if (h[0] != 0x4D435348 || h[1] != 4 || h[2] != HEAD || h[3] != SIZE - HEAD) return true;
    if (h[5] < 1 || h[5] > MAXCHUNKS) return true;  // none: the game loads nothing; more: not the game's table
    if (whole && (b.size() != SIZE || h[5] != sizeof chunks / sizeof chunks[0])) return true;
    unsigned listed = 0;
    for (unsigned i = 0; i < h[5]; i++) {
        unsigned c[3];  // cookie, version, size
        memcpy(c, b.data() + TABLE + 12 * i, sizeof c);
        if (whole && (c[0] != chunks[i].cookie || c[1] != chunks[i].version || c[2] != chunks[i].size)) return true;
        bool known = false;
        for (const Chunk& k : chunks) known = known || (c[0] == k.cookie && c[1] == k.version && c[2] == k.size);
        if (!known || (listed += c[2]) > h[3]) return true;
    }
    const unsigned char* p = (const unsigned char*)b.data() + HEAD;
    unsigned crc = ~((unsigned)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]);
    for (unsigned i = 4; i < h[3]; i++) {  // game/crc.cpp
        unsigned top = crc & 0xFF000000u;
        for (int k = 0; k < 8; k++) top = top & 0x80000000u ? top << 1 ^ 0x04C11DB7u : top << 1;
        crc = (crc << 8 | p[i]) ^ top;
    }
    return ~crc != h[4];
}
inline bool Damaged(const Files& f) { return MainDamaged(f, false); }
// A backup Heal can put back: progress, and a save the check above passes.
inline bool Good(const Files& f) { return HasSave(f) && f.count("foo.bar") && !Damaged(f); }

// For the banner repair (sdk/nand.cpp). The game tests banner.bin before it reads the save, and takes a save whose
// banner is missing or not BannerSize bytes for a broken one. WholeMain: a save exactly as the game writes it, so one
// worth a new banner. WholePair: that, with a banner of the right size beside it.
constexpr size_t BannerSize = 0xF0A0;
inline bool WholeMain(const Files& f) { return f.count("foo.bar") && !MainDamaged(f, true); }
inline bool WholePair(const Files& f) {
    auto banner = f.find("banner.bin");
    return WholeMain(f) && banner != f.end() && banner->second.size() == BannerSize;
}

// The newest KEEP stay, those named in `keep` (a restore's: the save it replaced, even when its timestamp sorts
// behind the others), and the newest good one, wherever it is: a save damaged on every start (a failing disk) adds a
// new damaged backup each time, and must not push out the last one Heal could put back.
inline void TrimBackups(std::vector<std::string> keep) {
    const std::vector<std::string> all = List();
    if ((int)all.size() <= KEEP) return;  // nothing to trim
    // Keep the latest complete pair even when a newer main could be salvaged.
    // On a read error protect that candidate too and continue to a verified pair.
    // The newest one Heal can put back always stays as well, whatever else is kept.
    bool keptMain = false, keptGood = false;
    for (const auto& n : all) {
        Files f;
        if (!Load(Dir() + "\\" + n, f)) {
            keep.push_back(n);
            continue;
        }
        if (!keptGood && Good(f)) {
            keep.push_back(n);
            keptGood = true;
        }
        auto main = f.find("foo.bar"), banner = f.find("banner.bin");
        if (main == f.end() || main->second.size() != 0x54000) continue;
        if (banner == f.end() || banner->second.size() != 0xF0A0) {
            if (!keptMain) keep.push_back(n);  // leave one full-size candidate for banner repair
            keptMain = true;
            continue;
        }
        if (!Good(f)) continue;
        // The 0.6.6 validator recognizes individual descriptors, including repeats.
        // Require all seven in writer order before letting this copy displace another.
        const unsigned order[] = {0x4F505473, 0x49646E74, 0x53746174, 0x41434856, 0x50435252, 0x546D7573, 0x52657030};
        unsigned count;
        memcpy(&count, main->second.data() + 0x2054, 4);
        bool complete = count == sizeof order / sizeof order[0];
        for (unsigned i = 0; complete && i < count; ++i)
            complete = !memcmp(main->second.data() + 0x2058 + 12 * i, &order[i], 4);
        if (!complete) continue;
        keep.push_back(n);
        break;
    }
    auto kept = [&](const std::string& n) { return std::find(keep.begin(), keep.end(), n) != keep.end(); };
    int count = 0;
    for (const auto& n : all) count += kept(n);
    for (const auto& n : all) {
        if (kept(n) || ++count <= KEEP) continue;
        // Retire a whole backup before deleting files. An open handle can
        // prevent the rename. Leave that copy intact for the next trim.
        std::string work = Dir() + "\\working";
        if (MoveFileA((Dir() + "\\" + n).c_str(), work.c_str())) RemoveFolder(work);
    }
}

// During a restore, postpone retention until both renames have succeeded.
// Pass back the protected name even on a retry that matches an existing backup.
// `from`: another folder to back up than the save (a restore's <save>_replaced). That backup is named by the time
// now, not by its old save time, so that the trims to come take it for a new one and keep it as long as any other.
// 1 = backed up, 0 = nothing to do (no save yet, or already backed up), -1 = failed.
inline int BackUp(std::string* beforeRestore = nullptr, const std::string& from = std::string()) {
    if (beforeRestore) beforeRestore->clear();
    const std::string src = from.empty() ? SaveDir() : from;
    Files now;
    std::string when;
    if (GetFileAttributesA(src.c_str()) == INVALID_FILE_ATTRIBUTES) {
        DWORD e = GetLastError();
        if (persist::Missing(e)) return 0;
        persist::Report("backup", {"source lookup", e});
        return -1;
    }
    if (!Load(src, now, &when, "backup source")) return -1;
    if (!HasSave(now)) return 0;
    for (auto& n : List()) {
        Files old;
        if (Load(Dir() + "\\" + n, old) && old == now) {
            if (beforeRestore) *beforeRestore = n;
            return 0;
        }
    }
    if (!from.empty()) {
        FILETIME now;
        GetSystemTimeAsFileTime(&now);
        when = Stamp(now);
    }
    CreateDirectoryA(Dir().c_str(), nullptr);
    std::string name = when;
    for (int i = 2; GetFileAttributesA((Dir() + "\\" + name).c_str()) != INVALID_FILE_ATTRIBUTES; i++) {
        if (i > 9) {
            persist::Report("backup", {"reserve name", ERROR_ALREADY_EXISTS});
            return -1;
        }
        name = when + "+" + std::to_string(i);
    }
    // Filled under another name first: a half-written copy never looks like a backup.
    std::string work = Dir() + "\\working", dst = Dir() + "\\" + name;
    RemoveFolder(work);
    bool ok = CreateDirectoryA(work.c_str(), nullptr) != 0;
    if (!ok) persist::Report("backup", {"mkdir", GetLastError()});
    for (auto& kv : now) ok = ok && Put(work + "\\" + kv.first, kv.second);
    if (ok && !MoveFileA(work.c_str(), dst.c_str()))
        ok = persist::Report("backup", {"publish", GetLastError()});
    if (!ok) {
        RemoveFolder(work);
        return -1;
    }
    // A rename can succeed even if the new names are too long to open.
    // Keep the copy, but never prune older backups or approve a swap on that basis.
    Files saved;
    if (!Load(dst, saved, nullptr, "backup verify")) return -1;
    if (saved != now) {
        persist::Report("backup", {"verify", ERROR_INVALID_DATA});
        return -1;
    }
    if (beforeRestore) *beforeRestore = name;
    else TrimBackups({name});
    return 1;
}

// After AtGameStart: a damaged save gives way to the newest good backup. 0 = the save is fine (or there is none);
// 1 = *from was put back; -1 = damaged, and no good backup; -2 = damaged, but nothing could be written.
// Nothing is lost: AtGameStart has put the damaged save among the backups.
inline int Heal(std::string* from) {
    Files now, good;
    if (!Load(SaveDir(), now, nullptr, "save check") || !Damaged(now)) return 0;
    for (auto& n : List()) {
        if (!Load(Dir() + "\\" + n, good) || !Good(good)) continue;
        for (auto& kv : good)
            if (!Put(SaveDir() + "\\" + kv.first, kv.second)) return -2;
        *from = n;
        return 1;
    }
    return -1;
}

// A restore stopped between its two renames (power cut, crash) leaves the save in <save>_replaced and no save
// folder: put it back. Called before a restore and when the game starts.
inline bool RecoverInterrupted() {
    std::string dir = SaveDir(), old = dir + "_replaced";
    DWORD prior = GetFileAttributesA(old.c_str());
    if (prior == INVALID_FILE_ATTRIBUTES) {
        DWORD e = GetLastError();
        return persist::Missing(e) || persist::Report("recovery", {"lookup", e});
    }
    if (!(prior & FILE_ATTRIBUTE_DIRECTORY)) return persist::Report("recovery", {"lookup", ERROR_DIRECTORY});
    DWORD attr = GetFileAttributesA(dir.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) {
        if (GetLastError() != ERROR_FILE_NOT_FOUND) return persist::Report("recovery", {"lookup", GetLastError()});
        return MoveFileA(old.c_str(), dir.c_str()) || persist::Report("recovery", {"restore", GetLastError()});
    }
    // A completed second rename wins. An older build may also have created an
    // empty folder first. Never recursively clear a folder to make recovery fit.
    Files cur, prev;
    if (!Load(dir, cur, nullptr, "recovery current")) return false;
    if (HasSave(cur)) return true;
    if (!Load(old, prev, nullptr, "recovery previous")) return false;
    if (!HasSave(prev)) return true;
    if (RemoveDirectoryA(dir.c_str()))
        return MoveFileA(old.c_str(), dir.c_str()) || persist::Report("recovery", {"restore", GetLastError()});
    // Files but no progress (a 0.5.6 game started a new folder after its restore was cut off, and wrote its banner):
    // that folder is set aside whole, nothing deleted, and the progress goes back in its place.
    std::string aside;
    for (int n = 1; n < 100 && aside.empty(); n++) {
        std::string a = dir + "_set_aside_" + std::to_string(n);
        if (GetFileAttributesA(a.c_str()) == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND) aside = a;
    }
    if (aside.empty()) return persist::Report("recovery", {"reserve name", ERROR_ALREADY_EXISTS});
    if (!MoveFileA(dir.c_str(), aside.c_str())) return persist::Report("recovery", {"set aside", GetLastError()});
    if (!MoveFileA(old.c_str(), dir.c_str())) {
        persist::Report("recovery", {"restore", GetLastError()});
        if (!MoveFileA(aside.c_str(), dir.c_str())) persist::Report("recovery", {"rollback", GetLastError()});
        return false;
    }
    fprintf(stderr, "[save] interrupted restore finished, previous folder kept aside\n");
    return true;
}

// Hold the same running marker as the game through the entire transaction,
// including rollback and pruning. A game can start while the launcher is open.
inline bool Restore(const std::string& name, std::string& err) {
    // The restoring marker before the claim, as BackUpClaimed: a game started meanwhile says the save is being put
    // back, not that the game is already running.
    struct Claim {
        HANDLE busy = CreateMutexA(nullptr, FALSE, RestoringName().c_str());
        HANDLE h = TryClaimSave();
        ~Claim() {
            if (h) CloseHandle(h);
            if (busy) CloseHandle(busy);
        }
    } claim;
    if (!claim.h) {
        err = "Close the game and finish any other restore first.";
        return false;
    }
    Files f;
    // Scanning the list is speculative. A selected backup is a player request.
    const bool loaded = IsBackupName(name) && Load(Dir() + "\\" + name, f, nullptr, "restore source");
    if (!loaded || !HasSave(f) || Damaged(f)) {
        if (loaded) persist::Report("restore source", {"validate", ERROR_INVALID_DATA});
        err = "That backup couldn't be read.";
        return false;
    }
    if (!RecoverInterrupted()) {
        err = "Couldn't recover the previous save. Keep both save folders and close any apps using them.";
        return false;
    }
    std::string previous;
    if (BackUp(&previous) < 0) {
        err = "Your current save couldn't be backed up, so nothing was changed.";
        return false;
    }
    // Stage a complete folder. Keep the prior progress recoverable across both renames.
    std::string dir = SaveDir(), fresh = dir + "_restoring", old = dir + "_replaced";
    // A save still in <save>_replaced beside the save (an earlier restore cut off, and a save made since in its place)
    // may be the player's only copy of that progress: it is backed up before it goes, under the time now (BackUp), and
    // kept by this restore's trim.
    // The two folders are looked at once, and that answer decides everything below. A lookup that fails (a scanner or a
    // sync program holding the folder) is not "no folder": taken for that, the save in <save>_replaced went without its
    // backup, and was removed all the same when the next lookup worked.
    DWORD lookup = 0;
    const auto there = [&lookup](const std::string& p) {  // 1: yes, 0: no, -1: couldn't be told
        if (GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES) return 1;
        lookup = GetLastError();
        return persist::Missing(lookup) ? 0 : -1;
    };
    const int current = there(dir), prior = current > 0 ? there(old) : 0;
    if (current < 0 || prior < 0) {
        persist::Report("restore", {"lookup", lookup});
        err = current < 0 ? "Your current save couldn't be backed up, so nothing was changed."
                          : "The save in nand_replaced couldn't be backed up, so nothing was changed.";
        return false;
    }
    std::string replaced;
    if (prior > 0 && BackUp(&replaced, old) < 0) {
        err = "The save in nand_replaced couldn't be backed up, so nothing was changed.";
        return false;
    }
    RemoveFolder(fresh);
    if (current > 0) RemoveFolder(old);
    bool ok = CreateDirectoryA(fresh.c_str(), nullptr) != 0;
    if (!ok) persist::Report("restore", {"mkdir", GetLastError()});
    for (auto& kv : f) ok = ok && Put(fresh + "\\" + kv.first, kv.second);
    const bool had = current > 0;
    if (ok && had && !MoveFileA(dir.c_str(), old.c_str()))
        ok = persist::Report("restore", {"set aside", GetLastError()});
    if (ok && !MoveFileA(fresh.c_str(), dir.c_str())) {
        persist::Report("restore", {"publish", GetLastError()});
        if (had && !MoveFileA(old.c_str(), dir.c_str())) {
            persist::Report("restore", {"rollback", GetLastError()});
            RemoveFolder(fresh);
            err = "Restore failed. Your previous save is in nand_replaced. Close apps using the save and restart the game.";
            return false;
        }
        ok = false;
    }
    if (!ok) {
        RemoveFolder(fresh);
        err = "The backup couldn't be put back, so nothing was changed. Try again.";
        return false;
    }
    if (had) RemoveFolder(old);
    TrimBackups({previous, replaced});
    return true;
}

// A backup made outside the game and a restore (the launcher's updater): under the same claim, so that a game started
// meanwhile can't run its own backup in the same working folder. A restore cut off between its renames is finished
// first, as at a game start: else the save it left in <save>_replaced would go unbacked. -2 = the save is in use (the
// game runs, or a restore); -1 also when that recovery failed.
inline int BackUpClaimed() {
    HANDLE busy = CreateMutexA(nullptr, FALSE, BackingUpName().c_str());  // before the claim: no gap a game could see
    HANDLE claim = TryClaimSave();
    const int r = !claim ? -2 : RecoverInterrupted() ? BackUp() : -1;
    if (claim) CloseHandle(claim);
    if (busy) CloseHandle(busy);
    return r;
}

// Home has claimed the save and completed recovery before creating a new folder.
inline int AtGameStart() {
    if (!Guarded()) return 0;
    return BackUp();
}

}  // namespace savebackup
