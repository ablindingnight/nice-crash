// Trying another disc image keeps the unpacked copy the game plays from (tools/tests/disc_try.py runs it).
// tasks.cpp is compiled in, with a fake disc check (every dump "verifies" as REXE01) and a stand-in disc reader beside
// this exe (tools/tests/disc_try_dtk.c), so no disc data is needed. The arguments are steps, done in order, each printing
// one line:
//   refresh        tasks::Refresh(), as Home does: the image in launcher.dump_path
//   look:<image>   tasks::InspectDump(<image>), as the Disc screen does for a picked or dropped image
//   use:<image>    launcher.dump_path = <image>, then Refresh(), as Continue does
//   report         tasks::BugReport(), as Copy report does
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

static HANDLE WINAPI NoThread(LPSECURITY_ATTRIBUTES, SIZE_T, LPTHREAD_START_ROUTINE, void*, DWORD, LPDWORD) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);  // no worker runs here
    return nullptr;
}
#define CreateThread NoThread
#define CheckDump FakeCheckDump
#include "../../host/src/launcher/tasks.cpp"
// The mods list (host/src/launcher/mods.cpp) is not part of this test: no mod is on, nothing is written.
namespace mods {
int Prepare() { return 0; }
std::string Describe() { return std::string(); }
}  // namespace mods
#undef CreateThread
#undef CheckDump

DumpCheck FakeCheckDump(const std::string&, const std::string& dol) {
    DumpCheck c;
    c.dolPath = dol;
    c.sha1 = "fake";
    c.verified = true;
    c.id = "REXE01";
    c.label = "fake";
    return c;
}
update::Hold::Hold() : ok(true) {}
update::Hold::~Hold() {}

static void Show(const char* step, const tasks::DumpInfo& d) {
    printf("%s found=%d files=%s why=%s\n", step, d.found ? 1 : 0, d.files.c_str(), d.why.c_str());
}

int main(int argc, char** argv) {
    if (argc < 2 || !getenv("DISC_TRY_TEST")) return 2;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "refresh") {
            Show("refresh", tasks::Refresh().dump);
        } else if (a.rfind("look:", 0) == 0) {
            Show("look", tasks::InspectDump(a.substr(5), false));
        } else if (a.rfind("use:", 0) == 0) {
            Settings_Set("launcher.dump_path", a.substr(4).c_str());
            Show("use", tasks::Refresh().dump);
        } else if (a == "report") {
            const std::string r = tasks::BugReport();
            const size_t at = r.find("\ndump: ");
            printf("report bytes=%u %s\n", (unsigned)r.size(), at == std::string::npos ? "no dump line" : r.substr(at + 1, r.find('\n', at + 1) - at - 1).c_str());
        } else {
            return 2;
        }
        fflush(stdout);
    }
    return 0;
}
