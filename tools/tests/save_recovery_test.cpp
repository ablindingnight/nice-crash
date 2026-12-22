// Run via save_recovery.py. Link the game's NAND implementation to fresh synthetic folders.
#include "savebackup.h"
#include <cstdio>
#include <cstdlib>
#include <string>

void sdk_claim_save();
void sdk_log(const char*, ...) {}
namespace portcfg {
std::string Dir() { std::abort(); }  // No fallback to profile data.
}

namespace {
using namespace savebackup;
const std::string selected = "2001-01-01_00-00-00";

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
        if (test == "empty_home") Make(live);
        if (test == "completed") REQUIRE(MoveFileA(staged.c_str(), live.c_str()));
        sdk_claim_save();
    }
    bool expectSelected = test == "completed" || test == "retry";
    bool active = Contains(live, "active"), restored = Contains(live, "selected");
    bool preserved = Backed("active"), source = Backed("selected");
    std::printf("active_live=%d selected_live=%d prior_in_replaced=%d active_backup=%d selected_backup=%d\n",
                active, restored, Contains(old, "active"), preserved, source);
    return (expectSelected ? restored : active) && preserved && source;
}

bool Retention(const std::string& test) {
    const bool block = test != "full_success";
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
    if (block) return !ok && !err.empty() && live && source && retained;
    return ok && live && Backed("active") && List().size() <= KEEP;
}
}  // namespace

int main(int argc, char** argv) {
    using namespace savebackup;
    if (argc != 2 || SaveDir() != "mock" || Dir() != "mock_backups" || !Guarded()) return 2;
    const std::string test = argv[1];
    bool interrupted = test == "helper" || test == "startup" || test == "empty_home" ||
                       test == "completed" || test == "retry";
    if (!interrupted && test != "full_success" && test != "spare_failure" && test != "full_failure") return 2;

    // A second invocation must never reuse anything, even when run by hand.
    Make("fixture");
    REQUIRE(SetCurrentDirectoryA("fixture"));
    REQUIRE(!GameHasSave());
    Make(SaveDir());
    Make(Dir());
    Make(Dir() + "\\" + selected);
    REQUIRE(Put(SaveDir() + "\\progress", "active"));
    REQUIRE(Put(Dir() + "\\" + selected + "\\progress", "selected"));
    bool ok = interrupted ? Interrupted(test) : Retention(test);
    std::puts(ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
