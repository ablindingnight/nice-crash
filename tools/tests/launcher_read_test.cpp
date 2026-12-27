// What the launcher makes of a dump's region, a package's build stamp, and a re-check (tools/tests/launcher_read.py runs it).
// tasks.cpp is compiled in; the disc check is replaced by a fake that "verifies" and names the region in FAKE_ID, so no disc data is
// needed. Modes (argv[1]):
//   region <dump folder>  prints InspectDump's game ID and verified flag
//   built                 prints Refresh().builtWhen (build_info.txt and NiceCrashGame.exe sit beside this exe)
//   recheck               StartChecklist(..., rebuild = true) on a ready-made install; prints whether the checklist remembers it was a re-check
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <type_traits>

static HANDLE WINAPI NoThread(LPSECURITY_ATTRIBUTES, SIZE_T, LPTHREAD_START_ROUTINE, void*, DWORD, LPDWORD) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);  // no worker runs: the checklist stops at once, its title and flags stay as set
    return nullptr;
}
#define CreateThread NoThread
#define CheckDump FakeCheckDump
#include "../../host/src/launcher/tasks.cpp"
#undef CreateThread
#undef CheckDump

DumpCheck FakeCheckDump(const std::string&, const std::string& dol) {
    DumpCheck c;
    c.dolPath = dol;
    c.sha1 = "fake";
    c.verified = !getenv("FAKE_UNVERIFIED");
    if (c.verified) {
        c.id = getenv("FAKE_ID") ? getenv("FAKE_ID") : "REXE01";
        c.label = "fake";
    }
    return c;
}
update::Hold::Hold() : ok(true) {}
update::Hold::~Hold() {}

template <class T> static auto Rebuild(const T& c, int) -> decltype(c.rebuild) { return c.rebuild; }
template <class T> static int Rebuild(const T&, long) { return -1; }  // this build has no such field

int main(int argc, char** argv) {
    if (argc < 2 || !getenv("NICECRASH_SETTINGS_FILE") || strcmp(getenv("NICECRASH_SETTINGS_FILE"), "synthetic.ini")) return 2;
    const std::string mode = argv[1];
    if (mode == "region" && argc == 3) {
        const tasks::DumpInfo d = tasks::InspectDump(argv[2], false);
        printf("found=%d verified=%d id=%s\n", d.found, d.verified, d.gameId.c_str());
        return 0;
    }
    if (mode == "built") {
        printf("built=%s\n", tasks::Refresh().builtWhen.c_str());
        return 0;
    }
    if (mode == "recheck") {
        tasks::StartChecklist("dummy", true);
        const auto c = tasks::Snapshot();
        const int r = Rebuild(c, 0);
        printf("kind=%d remembers_recheck=%d\n", c.kind, r);
        return 0;
    }
    return 2;
}
