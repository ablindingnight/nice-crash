// Run via save_recovery.py. Link the game's NAND implementation to fresh synthetic folders.
#include "savebackup.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

void sdk_claim_save();
void sdk_log(const char*, ...) {}
namespace portcfg {
std::string Dir() { std::abort(); }  // No fallback to profile data.
}

namespace {
using namespace savebackup;
const std::string selected = "2001-01-01_00-00-00";
std::string scenario;
bool launchDenied;

void Require(bool ok, int line) {
    if (!ok) {
        std::fprintf(stderr, "fixture setup failed at line %d (Windows error %lu)\n", line, GetLastError());
        std::exit(2);
    }
}
#define REQUIRE(x) Require((x), __LINE__)

void Make(const std::string& dir) {
    REQUIRE(CreateDirectoryA(dir.c_str(), nullptr) != 0);
}

bool Contains(const std::string& path, const std::string& value) {
    Files f;
    return Load(path, f) && f == Files{{"progress", value}};
}

bool Backed(const std::string& value) {
    for (const auto& name : List())
        if (Contains(Dir() + "\\" + name, value)) return true;
    return false;
}

DWORD Child(const wchar_t* mode) {
    wchar_t exe[MAX_PATH];
    DWORD size = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    REQUIRE(size && size < MAX_PATH);
    std::wstring args = std::wstring(L"\"") + exe + L"\" " + mode;
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    REQUIRE(CreateProcessW(exe, args.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                           nullptr, nullptr, &si, &pi));
    REQUIRE(WaitForSingleObject(pi.hProcess, 5000) == WAIT_OBJECT_0);
    DWORD result;
    REQUIRE(GetExitCodeProcess(pi.hProcess, &result));
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return result;
}

// A game started now: what it said (its log, from probe.log).
std::string StartLog() {
    DeleteFileA("probe.log");
    REQUIRE(Child(L"startup_log") == 0);
    std::string log;
    if (FILE* f = fopen("probe.log", "rb")) {
        char b[512];
        for (size_t n; (n = fread(b, 1, sizeof b, f)) > 0;) log.append(b, n);
        fclose(f);
    }
    return log;
}
std::string restoreLog;  // restore_message: what a game started during the restore said

bool Transaction(const std::string& test) {
    const auto live = SaveDir(), old = live + "_replaced", source = Dir() + "\\" + selected;
    std::string err;
    if (test == "damaged") {
        REQUIRE(Put(source + "\\foo.bar", "short"));
        return !Restore(selected, err) && !err.empty() && Contains(live, "active") &&
               List().size() == 1 && !GameHasSave();
    }
    if (test == "running") {
        HANDLE game = TryClaimSave();
        REQUIRE(game);
        bool ok = Restore(selected, err);
        CloseHandle(game);
        return !ok && !err.empty() && Contains(live, "active") && List().size() == 1 && !GameHasSave();
    }
    if (test == "blocked_recovery" || test == "occupied") {
        REQUIRE(MoveFileA(live.c_str(), old.c_str()));
        if (test == "occupied") {
            Make(live);
            REQUIRE(Put(live + "\\banner.bin", "keep"));
        }
        HANDLE lock = CreateFileA(old.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        REQUIRE(lock != INVALID_HANDLE_VALUE);
        bool blocked = test == "occupied" || Child(L"startup_probe") == 1;
        bool ok = Restore(selected, err);
        CloseHandle(lock);
        if (!blocked || ok || err.empty() || !Contains(old, "active") || !Backed("selected") ||
            GameHasSave()) return false;
        Files files;
        if (test == "occupied")
            return Load(live, files) && files == Files{{"banner.bin", "keep"}};
        return GetFileAttributesA(live.c_str()) == INVALID_FILE_ATTRIBUTES &&
               RecoverInterrupted() && Contains(live, "active");
    }
    scenario = test;
    bool ok = Restore(selected, err);
    if (GameHasSave() || !Backed("active") || !Backed("selected")) return false;
    if (test == "launch") return ok && launchDenied && Contains(live, "selected") && Child(L"probe") == 0;
    if (test == "restore_message") {  // a game started during the restore says so, not that a game already runs
        const bool restoring = restoreLog.find("backup is being restored") != std::string::npos;
        const bool notRunning = restoreLog.find("another copy of the game") == std::string::npos;
        std::printf("during_restore_says_restoring=%d not_already_running=%d marker_free_after=%d\n", restoring,
                    notRunning, !Restoring());
        return ok && restoring && notRunning && !Restoring() && Contains(live, "selected");
    }
    if (ok || err.empty()) return false;
    if (test == "failed_rollback") {
        if (err.find("_replaced") == std::string::npos || !Contains(old, "active") ||
            GetFileAttributesA(live.c_str()) != INVALID_FILE_ATTRIBUTES) return false;
        sdk_claim_save();
    }
    return Contains(live, "active");
}

bool Interrupted(const std::string& test) {
    const auto live = SaveDir(), old = live + "_replaced", staged = live + "_restoring";
    REQUIRE(BackUp() == 1 && Backed("active"));
    Make(staged);
    REQUIRE(Put(staged + "\\progress", "selected"));
    REQUIRE(MoveFileA(live.c_str(), old.c_str()));
    // Stopped between Restore's two renames. Each run gets fresh startup state.
    if (test == "helper") {
        RecoverInterrupted();
    } else if (test == "retry") {
        std::string err;
        if (!Restore(selected, err)) return false;
    } else {
        if (test == "empty_home" || test == "occupied_home") Make(live);
        if (test == "occupied_home") {  // a 0.5.6 game wrote its banner (and an empty save) into a new folder
            REQUIRE(Put(live + "\\banner.bin", "keep"));
            REQUIRE(Put(live + "\\foo.bar", ""));
        }
        if (test == "completed") REQUIRE(MoveFileA(staged.c_str(), live.c_str()));
        sdk_claim_save();
    }
    bool expectSelected = test == "completed" || test == "retry";
    bool active = Contains(live, "active"), restored = Contains(live, "selected");
    bool preserved = Backed("active"), source = Backed("selected");
    std::printf("active_live=%d selected_live=%d prior_in_replaced=%d active_backup=%d selected_backup=%d\n",
                active, restored, Contains(old, "active"), preserved, source);
    if (test == "occupied_home") {  // the folder without progress is kept whole beside the save
        Files aside;
        bool kept = Load(live + "_set_aside_1", aside) && aside == Files{{"banner.bin", "keep"}, {"foo.bar", ""}};
        std::printf("set_aside_kept=%d replaced_gone=%d\n", kept,
                    GetFileAttributesA(old.c_str()) == INVALID_FILE_ATTRIBUTES);
        if (!kept || GetFileAttributesA(old.c_str()) != INVALID_FILE_ATTRIBUTES) return false;
    }
    return (expectSelected ? restored : active) && preserved && source;
}

bool LockedTrim(bool directory) {
    const auto oldest = Dir() + "\\" + selected;
    REQUIRE(Put(oldest + "\\other", "keep"));
    for (int i = 1; i < KEEP; ++i) {
        auto path = Dir() + "\\2001-01-01_00-00-0" + std::to_string(i);
        Make(path);
        REQUIRE(Put(path + "\\progress", std::to_string(i)));
    }
    const auto recent = List().front();
    HANDLE lock = CreateFileA((directory ? oldest : oldest + "\\other").c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                              directory ? FILE_FLAG_BACKUP_SEMANTICS : 0, nullptr);
    REQUIRE(lock != INVALID_HANDLE_VALUE);
    std::string err;
    bool ok = Restore(recent, err);
    CloseHandle(lock);
    Files f;
    bool intact = Load(oldest, f) && f == Files{{"progress", "selected"}, {"other", "keep"}};
    std::printf("restored=%d listed=%zu oldest_intact=%d\n", ok, List().size(), intact);
    if (!ok || !Backed("active") || !Contains(SaveDir(), "9") || !intact || List().size() != KEEP + 1)
        return false;
    return Restore(recent, err) && List().size() == KEEP && Backed("active") && Contains(SaveDir(), "9");
}

bool Retention(const std::string& test) {
    const bool block = test != "full_success" && test != "older_active";
    if (test == "older_active" || test == "retry_old") {
        // The prior live progress predates all ten backups. Sorting alone cannot protect it.
        const auto path = SaveDir() + "\\progress";
        HANDLE h = CreateFileA(path.c_str(), FILE_WRITE_ATTRIBUTES, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        REQUIRE(h != INVALID_HANDLE_VALUE);
        SYSTEMTIME utc{1999, 1, 0, 1, 12, 0, 0, 0};
        FILETIME ft;
        REQUIRE(SystemTimeToFileTime(&utc, &ft));
        REQUIRE(SetFileTime(h, nullptr, nullptr, &ft));
        CloseHandle(h);
    }
    const int count = test == "spare_failure" ? KEEP - 1 : KEEP;
    std::map<std::string, std::string> originals{{selected, "selected"}};
    for (int i = 1; i < count; ++i) {
        char suffix[32];
        std::snprintf(suffix, sizeof suffix, "2001-01-01_00-%02d-%02d", i / 60, i % 60);
        const auto path = Dir() + "\\" + suffix;
        Make(path);
        REQUIRE(Put(path + "\\progress", std::to_string(i)));
        originals.emplace(suffix, std::to_string(i));
    }
    const auto before = List();
    REQUIRE(int(before.size()) == count && before.back() == selected);
    // Hold an ordinary directory handle that allows reads and writes but denies rename.
    HANDLE lock = INVALID_HANDLE_VALUE;
    if (block) {
        lock = CreateFileA(SaveDir().c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        REQUIRE(lock != INVALID_HANDLE_VALUE);
    }
    std::string err;
    const bool ok = Restore(selected, err);
    if (block) CloseHandle(lock);
    bool live = Contains(SaveDir(), block ? "active" : "selected");
    bool source = Contains(Dir() + "\\" + selected, "selected");
    bool retained = true;
    for (const auto& kv : originals)
        if (!Contains(Dir() + "\\" + kv.first, kv.second)) retained = false;
    std::printf("before=%d after=%zu restored=%d expected_live=%d selected_backup=%d all_prior_backups=%d\n",
                count, List().size(), ok, live, source, retained);
    if (test == "failed_retry" || test == "retry_old") {
        if (ok || err.empty() || !live || !retained || !source) return false;
        std::string again;
        bool second = Restore(selected, again);
        std::printf("retry_ok=%d after_retry=%zu prior_safe=%d\n", second, List().size(), Backed("active"));
        return second && Contains(SaveDir(), "selected") && Backed("active") && List().size() == KEEP;
    }
    if (block) return !ok && !err.empty() && live && source && retained;
    return ok && live && Backed("active") && List().size() == KEEP;
}
void Age(const std::string& path) {  // last written in 1999: behind every backup when sorted
    HANDLE h = CreateFileA(path.c_str(), FILE_WRITE_ATTRIBUTES, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    REQUIRE(h != INVALID_HANDLE_VALUE);
    SYSTEMTIME utc{1999, 1, 0, 1, 12, 0, 0, 0};
    FILETIME ft;
    REQUIRE(SystemTimeToFileTime(&utc, &ft));
    REQUIRE(SetFileTime(h, nullptr, nullptr, &ft));
    CloseHandle(h);
}

// An earlier restore was cut off and a save made since: progress no backup holds is left in <save>_replaced, older
// than the KEEP backups there are. A restore must back it up, and keep that backup, before the folder goes; and the
// backup must still be there after the player plays on and starts the game again (whose trim takes it for a new one).
bool StaleReplaced() {
    const auto live = SaveDir(), old = live + "_replaced";
    Make(old);
    REQUIRE(Put(old + "\\progress", "lost"));
    Age(old + "\\progress");
    for (int i = 1; i < KEEP; ++i) {
        const auto path = Dir() + "\\2001-01-01_00-00-0" + std::to_string(i);
        Make(path);
        REQUIRE(Put(path + "\\progress", std::to_string(i)));
    }
    std::string err;
    const bool ok = Restore(selected, err);
    const bool gone = GetFileAttributesA(old.c_str()) == INVALID_FILE_ATTRIBUTES;
    const bool restored = ok && Contains(live, "selected") && gone && Backed("lost") && Backed("active");
    std::printf("restored=%d live_selected=%d replaced_gone=%d lost_backed=%d active_backed=%d listed=%zu\n", ok,
                Contains(live, "selected"), gone, Backed("lost"), Backed("active"), List().size());
    REQUIRE(Put(live + "\\progress", "played"));  // played on: the next start backs up, then trims
    const int started = AtGameStart();
    std::printf("next_start=%d played_backed=%d lost_still_backed=%d listed=%zu\n", started, Backed("played"),
                Backed("lost"), List().size());
    return restored && started == 1 && Backed("played") && Backed("lost") && (int)List().size() == KEEP;
}

// As stale_replaced, but the restore can't look at <save>_replaced the first time (a scanner or a sync program holds
// it for a moment). It must change nothing then, and say so: taken for "not there", that save went without its backup
// and was removed a moment later. The next try backs it up and goes through.
bool StaleLookup() {
    const auto live = SaveDir(), old = live + "_replaced";
    Make(old);
    REQUIRE(Put(old + "\\progress", "lost"));
    scenario = "stale_lookup";
    std::string err, again;
    const bool first = Restore(selected, err);
    const bool kept = !first && !err.empty() && Contains(live, "active") && Contains(old, "lost");
    std::printf("first=%d message=%d live_active=%d replaced_kept=%d\n", first, !err.empty(), Contains(live, "active"),
                Contains(old, "lost"));
    const bool second = Restore(selected, again);
    const bool gone = GetFileAttributesA(old.c_str()) == INVALID_FILE_ATTRIBUTES;
    std::printf("second=%d live_selected=%d replaced_gone=%d lost_backed=%d active_backed=%d\n", second,
                Contains(live, "selected"), gone, Backed("lost"), Backed("active"));
    return kept && second && Contains(live, "selected") && gone && Backed("lost") && Backed("active");
}

// The game's checksum (game/crc.cpp) of a foo.bar's data, as Damaged reads it.
unsigned SaveCrc(const std::string& b, unsigned n) {
    const unsigned char* p = (const unsigned char*)b.data() + 0x20D0;
    unsigned crc = ~((unsigned)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]);
    for (unsigned i = 4; i < n; i++) {
        unsigned top = crc & 0xFF000000u;
        for (int k = 0; k < 8; k++) top = top & 0x80000000u ? top << 1 ^ 0x04C11DB7u : top << 1;
        crc = (crc << 8 | p[i]) ^ top;
    }
    return ~crc;
}
void SetHeader(std::string& b, unsigned at, unsigned v) { memcpy(&b[at], &v, 4); }
void Resum(std::string& b) { SetHeader(b, 0x2050, SaveCrc(b, *(const unsigned*)(b.data() + 0x204C))); }

// A foo.bar the game's check passes (savebackup::Damaged), as the game writes it: 0x54000 bytes, the header at 0x2040,
// its seven chunks listed from 0x2058, the data from 0x20D0.
std::string GameSave(char fill) {
    std::string b(0x54000, fill);
    const unsigned h[6] = {0x4D435348, 4, 0x20D0, 0x54000 - 0x20D0, 0, 7};
    memcpy(&b[0x2040], h, sizeof h);
    const unsigned chunks[7][3] = {{0x4F505473, 6, 28008}, {0x49646E74, 2, 9788}, {0x53746174, 7, 255952},
                                   {0x41434856, 3, 8320},  {0x50435252, 1, 32},   {0x546D7573, 0, 25600},
                                   {0x52657030, 0, 12}};
    memcpy(&b[0x2058], chunks, sizeof chunks);
    Resum(b);
    return b;
}

// Damaged refuses what the game refuses (game/mcsys.cpp): another version, a size other than the game's, a chunk
// the game doesn't know or knows in another format, an empty chunk table; it passes what the game takes, a longer
// file too (the game reads its own size). And Heal then puts the good backup back over a save of another version.
bool GameCheck() {
    struct Case { const char* what; std::string b; bool damaged; };
    std::vector<Case> cases;
    const std::string good = GameSave('g');
    cases.push_back({"good", good, false});
    std::string b = good;
    SetHeader(b, 0x2044, 3);
    cases.push_back({"version_3", b, true});
    b = good;  // a data size the game doesn't use, its checksum right for that size
    SetHeader(b, 0x204C, 0x54000 - 0x20D0 - 0x2000);
    Resum(b);
    cases.push_back({"data_size_smaller", b, true});
    cases.push_back({"short_by_one", good.substr(0, good.size() - 1), true});
    b = good + std::string(0x2000, 'x');
    cases.push_back({"longer", b, false});
    b = good;  // the 0.6.0 check's own format: 64 bytes of data after the header, a right checksum
    b.resize(0x20D0 + 64);
    SetHeader(b, 0x204C, 64);
    Resum(b);
    cases.push_back({"small_old_format", b, true});
    b = good;
    SetHeader(b, 0x2058 + 12 * 2 + 4, 6);  // 'Stat' version 6
    cases.push_back({"chunk_version", b, true});
    b = good;
    SetHeader(b, 0x2058 + 12 * 6, 0x52657031);  // 'Rep1'
    cases.push_back({"chunk_unknown", b, true});
    b = good;
    SetHeader(b, 0x2054, 0);
    cases.push_back({"no_chunks", b, true});
    b = good;
    SetHeader(b, 0x2054, 11);
    cases.push_back({"eleven_chunks", b, true});
    b = good;
    b[0x20D0 + 1000] ^= 1;
    cases.push_back({"checksum", b, true});
    bool ok = true;
    for (const Case& c : cases) {
        const bool d = Damaged(Files{{"foo.bar", c.b}});
        std::printf("%s damaged=%d\n", c.what, d);
        ok = ok && d == c.damaged;
    }
    // Heal: the save says version 3, so the good backup goes back in its place.
    const auto backup = Dir() + "\\2000-01-01_00-00-00";
    Make(backup);
    REQUIRE(Put(backup + "\\foo.bar", good));
    b = good;
    SetHeader(b, 0x2044, 3);
    REQUIRE(Put(SaveDir() + "\\foo.bar", b));
    std::string from;
    const int healed = Heal(&from);
    Files live;
    const bool back = Load(SaveDir(), live) && live.count("foo.bar") && live["foo.bar"] == good;
    std::printf("heal=%d from=%s live_good=%d\n", healed, from.c_str(), back);
    return ok && healed == 1 && from == "2000-01-01_00-00-00" && back;
}

// The save is damaged on every start (a failing disk): each start backs up another damaged copy. The one good
// backup, older than KEEP of those, must stay, so that Heal can still put it back.
bool TrimGood() {
    const auto good = Dir() + "\\2000-01-01_00-00-00";
    Make(good);
    REQUIRE(Put(good + "\\foo.bar", GameSave('g')));
    REQUIRE(Damaged(Files{{"foo.bar", GameSave('g').substr(0, 0x2100)}}) && !Damaged(Files{{"foo.bar", GameSave('g')}}));
    for (int i = 1; i < KEEP; ++i) {
        const auto path = Dir() + "\\2001-01-01_00-00-0" + std::to_string(i);
        Make(path);
        REQUIRE(Put(path + "\\foo.bar", "damaged " + std::to_string(i)));
    }
    REQUIRE(DeleteFileA((SaveDir() + "\\progress").c_str()));
    REQUIRE(Put(SaveDir() + "\\foo.bar", "damaged now"));  // newest: backed up at this start, then the trim
    const int b = BackUp();
    Files f;
    const bool kept = Load(good, f) && f == Files{{"foo.bar", GameSave('g')}};
    std::string from;
    const int healed = Heal(&from);
    Files live;
    const bool back = Load(SaveDir(), live) && live.count("foo.bar") && live["foo.bar"] == GameSave('g');
    std::printf("backed=%d listed=%zu good_kept=%d heal=%d from=%s live_good=%d\n", b, List().size(), kept, healed,
                from.c_str(), back);
    return b == 1 && kept && healed == 1 && back && (int)List().size() == KEEP;
}

// The launcher's updater backs up under the save's claim: none while a game holds it, and the claim is free after.
bool ClaimedBackup() {
    HANDLE game = TryClaimSave();
    REQUIRE(game);
    const int whileRunning = BackUpClaimed();
    const size_t listedRunning = List().size();
    CloseHandle(game);
    const int after = BackUpClaimed();
    HANDLE again = TryClaimSave();
    std::printf("while_running=%d listed=%zu after=%d active_backed=%d claim_free=%d\n", whileRunning, listedRunning,
                after, Backed("active"), again != nullptr);
    if (again) CloseHandle(again);
    return whileRunning == -2 && listedRunning == 1 && after == 1 && Backed("active") && again && !BackingUp();
}

// A restore was cut off between its renames: the save, never backed up, is in <save>_replaced, and the save folder is
// gone (or a 0.5.6 game left one with only its banner). The updater's backup must put it back and back it up.
bool UpdaterRecovers(bool banner) {
    const auto live = SaveDir(), old = live + "_replaced";
    REQUIRE(Put(live + "\\progress", "unbacked"));
    REQUIRE(MoveFileA(live.c_str(), old.c_str()));
    if (banner) {
        Make(live);
        REQUIRE(Put(live + "\\banner.bin", "keep"));
    }
    const int r = BackUpClaimed();
    Files aside;
    const bool kept = !banner || (Load(live + "_set_aside_1", aside) && aside == Files{{"banner.bin", "keep"}});
    const bool gone = GetFileAttributesA(old.c_str()) == INVALID_FILE_ATTRIBUTES;
    std::printf("backed=%d live_unbacked=%d unbacked_backed=%d replaced_gone=%d banner_kept=%d\n", r,
                Contains(live, "unbacked"), Backed("unbacked"), gone, kept);
    return r == 1 && Contains(live, "unbacked") && Backed("unbacked") && gone && kept;
}

// A game started while the save is claimed says why: during the updater's backup, that the save is being backed up
// (there is no game window to switch to); while a game runs, that it is already running.
bool BusyMessage() {
    HANDLE busy = CreateMutexA(nullptr, FALSE, BackingUpName().c_str());
    HANDLE claim = TryClaimSave();
    REQUIRE(busy && claim);
    const bool backing = StartLog().find("being backed up for an update") != std::string::npos;
    CloseHandle(busy);
    const bool running = StartLog().find("another copy of the game") != std::string::npos;
    CloseHandle(claim);
    std::printf("during_backup_says_backing_up=%d while_running_says_running=%d\n", backing, running);
    return backing && running;
}

// Put's flushes, seen by TestFlush: each must be of the whole file, still under its .tmp name (before the rename).
int flushes, flushedWhole;
bool refuseFlush;  // a drive whose flush fails
size_t expectSize;
bool Flushed() {
    flushes = flushedWhole = 0;
    expectSize = std::string("active").size();
    const bool backed = BackUp() == 1 && Backed("active");
    std::printf("backed=%d flushes=%d whole_before_rename=%d\n", backed, flushes, flushedWhole);
    return backed && flushes == 1 && flushedWhole == 1;
}
// A drive that refuses every flush but keeps the data: backups still work there (as the game's own saves do).
bool FlushRefused() {
    refuseFlush = true;
    flushes = 0;
    const int b = BackUp();
    std::printf("backed=%d flushes=%d active_backed=%d\n", b, flushes, Backed("active"));
    return b == 1 && flushes == 1 && Backed("active");
}
}  // namespace

BOOL savebackup::TestFlush(HANDLE h) {
    flushes++;
    if (refuseFlush) {
        SetLastError(ERROR_INVALID_FUNCTION);
        return FALSE;
    }
    LARGE_INTEGER size{};
    char name[MAX_PATH * 2] = "";
    const DWORD n = GetFinalPathNameByHandleA(h, name, sizeof name, 0);
    const bool tmp = n > 4 && n < sizeof name && !strcmp(name + n - 4, ".tmp");
    if (GetFileSizeEx(h, &size) && (size_t)size.QuadPart == expectSize && tmp) flushedWhole++;
    return FlushFileBuffers(h);
}

DWORD savebackup::TestAttr(const char* path) {
    static bool failed;
    if (scenario == "stale_lookup" && !failed && path == SaveDir() + "_replaced") {
        failed = true;
        SetLastError(ERROR_ACCESS_DENIED);
        return INVALID_FILE_ATTRIBUTES;
    }
    return GetFileAttributesA(path);
}

BOOL savebackup::TestMove(const char* from, const char* to) {
    if (from == SaveDir() + "_restoring") {
        if (scenario == "launch") launchDenied = Child(L"probe") == 3;
        if (scenario == "restore_message") restoreLog = StartLog();
        if (scenario == "rollback" || scenario == "failed_rollback") {
            SetLastError(ERROR_SHARING_VIOLATION);
            return FALSE;
        }
    }
    if (scenario == "failed_rollback" && from == SaveDir() + "_replaced") {
        SetLastError(ERROR_SHARING_VIOLATION);
        return FALSE;
    }
    return MoveFileA(from, to);
}

int main(int argc, char** argv) {
    using namespace savebackup;
    if (argc != 2 || SaveDir() != "mock" || Dir() != "mock_backups" || !Guarded()) return 2;
    const std::string test = argv[1];
    if (test == "deep_backup") {
        // The active file is 239 characters long, its dated copy 267.
        wchar_t cwd[MAX_PATH];
        DWORD n = GetCurrentDirectoryW(MAX_PATH, cwd);
        REQUIRE(n && n < 224);
        std::wstring deep = std::wstring(cwd) + L"\\" + std::wstring(224 - n, L'd');
        REQUIRE(CreateDirectoryW(deep.c_str(), nullptr));
        REQUIRE(SetCurrentDirectoryW(deep.c_str()));
        Make(SaveDir());
        REQUIRE(Put(SaveDir() + "\\progress", "active"));
        bool ok = BackUp() == 1 && Backed("active") && BackUp() == 0 && List().size() == 1;
        std::puts(ok ? "PASS" : "FAIL");
        return ok ? 0 : 1;
    }
    bool interrupted = test == "helper" || test == "startup" || test == "empty_home" || test == "occupied_home" ||
                       test == "completed" || test == "retry";
    if (test == "probe") return MarkRunning() ? 0 : 3;
    if (test == "startup_log") {  // a game start, its log in probe.log
        REQUIRE(freopen("probe.log", "w", stderr));
        sdk_claim_save();
        return 0;
    }
    if (test == "startup_probe") {
        sdk_claim_save();
        return 0;
    }
    bool transaction = test == "damaged" || test == "running" || test == "blocked_recovery" ||
                       test == "occupied" || test == "rollback" || test == "failed_rollback" || test == "launch" || test == "restore_message";
    bool locked = test == "locked_file" || test == "locked_directory";
    if (!interrupted && !transaction && !locked && test != "flushed" && test != "busy_message" && test != "game_check" && test != "flush_refused" && test != "stale_replaced" && test != "stale_lookup" && test != "trim_good" && test != "claimed_backup" && test.rfind("updater_recovers", 0) != 0 && test != "failed_retry" && test != "older_active" &&
        test != "retry_old" && test != "full_success" && test != "spare_failure" && test != "full_failure") return 2;

    // A second invocation must never reuse anything, even when run by hand.
    Make("fixture");
    REQUIRE(SetCurrentDirectoryA("fixture"));
    REQUIRE(!GameHasSave());
    Make(SaveDir());
    Make(Dir());
    Make(Dir() + "\\" + selected);
    REQUIRE(Put(SaveDir() + "\\progress", "active"));
    REQUIRE(Put(Dir() + "\\" + selected + "\\progress", "selected"));
    bool ok = test == "flushed" ? Flushed() : test == "busy_message" ? BusyMessage() : test == "game_check" ? GameCheck() : test == "flush_refused" ? FlushRefused() : test == "stale_replaced" ? StaleReplaced() : test == "stale_lookup" ? StaleLookup() : test == "trim_good" ? TrimGood() : test == "claimed_backup" ? ClaimedBackup() :
              test == "updater_recovers" || test == "updater_recovers_banner" ? UpdaterRecovers(test == "updater_recovers_banner") : interrupted ? Interrupted(test) : transaction ? Transaction(test) :
              locked ? LockedTrim(test == "locked_directory") : Retention(test);
    std::puts(ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
