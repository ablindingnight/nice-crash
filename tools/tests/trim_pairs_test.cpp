// Built by trim_pairs.py in a private, synthetic NAND.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>
static bool denyOnce, denyNewer;
static FILE* ProbeRead(const wchar_t* path, const wchar_t* mode) {
    if (denyNewer && wcsstr(path, L"\\2002-01-01_")) return nullptr;  // every newer backup is unreadable
    if (denyOnce && wcsstr(path, L"2001-01-01_00-00-02\\banner.bin")) {
        denyOnce = false;
        return nullptr;
    }
    return _wfopen(path, mode);
}
#define _wfopen ProbeRead
#include "savebackup.h"
#undef _wfopen
#include "seed.inc"
namespace portcfg { std::string Dir() { std::abort(); } }
using namespace savebackup;
#define CHECK(x) do { if (!(x)) { printf("failure at %d\n", __LINE__); return 2; } } while (0)
int main(int argc, char** argv) {
    CHECK(argc == 2 && SaveDir() == "nand" && GetFileAttributesA("scratch.only") != INVALID_FILE_ATTRIBUTES);
    CHECK(CreateDirectoryA(Dir().c_str(), nullptr));
    const std::string c = argv[1];
    const std::string a = "2001-01-01_00-00-01", b = "2001-01-01_00-00-02";
    auto path = [](const std::string& name) { return Dir() + "\\" + name; };
    auto seed = [&](std::string name, std::string main, int n) {
        std::string p = path(name);
        return CreateDirectoryA(p.c_str(), nullptr) && Put(p + "\\foo.bar", main) &&
               (n < 0 || Put(p + "\\banner.bin", std::string(n, 'x')));
    };
    std::string first = GameSave('A'), second = GameSave('B');
    int n = c == "missing" || c == "behind" ? -1 : c == "empty" ? 0 : c == "one" || c == "startup" ? 1 :
            c == "short" ? 61599 : c == "long" ? 61601 : 61600;
    if (c == "crc") second.back() ^= 1;
    if (c == "duplicate") memcpy(&second[0x2058], second.data() + 0x2064, 12);
    if (c == "six") second[0x2054] = 6;
    CHECK(seed(a, first, 61600) && seed(b, second, n));
    if (c == "behind") {  // a newer copy with a damaged save and no banner must not take B's place
        std::string third = GameSave('C');
        third.back() ^= 1;
        CHECK(seed("2001-01-01_00-00-03", third, -1));
    }
    const std::string requested = "2002-01-01_00-00-10";
    // "eleven": more backups than the ten are kept by rule, because none of the eleven newer ones can be read. They
    // all stay (a backup that can't be read is never trimmed), and so does B, the newest one Heal could put back;
    // A, an older good one, goes.
    const int newer = c == "startup" ? 8 : c == "eleven" ? 11 : 10;
    for (int i = 0; i < newer; ++i)
        CHECK(seed("2002-01-01_00-00-" + std::to_string(i + 10), "bad", 61600));
    if (c == "startup") {
        CHECK(CreateDirectoryA("nand", nullptr) && Put("nand\\foo.bar", "short"));
        CHECK(AtGameStart() == 1);
    } else {
        denyOnce = c == "unreadable";
        denyNewer = c == "eleven";
        TrimBackups({requested});
        denyNewer = false;
    }
    Files x, y, z;
    bool keptA = Load(path(a), x) && x.at("foo.bar") == first && x.at("banner.bin") == std::string(61600, 'x');
    bool keptB = Load(path(b), y) && y.at("foo.bar") == second &&
                 (n < 0 ? !y.count("banner.bin") : y.at("banner.bin") == std::string(n, 'x'));
    bool explicitKeep = c == "startup" || (Load(path(requested), z) && z.at("foo.bar") == "bad");
    // A copy the game's check passes is one Heal would put back, so it stays even when its table is not the usual one.
    bool wantB = c == "whole" || c == "eleven" || c == "unreadable" || c == "duplicate" || c == "six" || n != 61600;
    const size_t wantCount = c == "eleven" ? 12 : KEEP;
    printf("A=%d B=%d requested=%d count=%zu\n", keptA, keptB, explicitKeep, List().size());
    return !denyOnce && keptA == (c != "whole" && c != "eleven") && keptB == wantB && explicitKeep && List().size() == wantCount ? 0 : 1;
}
