// Build with -I lib and lib/portconfig.cpp. Run in an empty scratch directory with NICECRASH_NAND=mock.
#include "savebackup.h"
#include <cstdio>

int main() {
    using namespace savebackup;
    if (SaveDir() != "mock" || !CreateDirectoryA("mock", nullptr) || !CreateDirectoryA("mock_backups", nullptr)) return 2;
    if (GameHasSave()) return 3;
    std::string err;
    Files contents;
    if (!Put("mock\\progress", "first") || BackUp() != 1 || BackUp() != 0) return 4;
    const auto first = List().front();
    if (!Put("mock\\progress", "second") || !Restore(first, err)) return 5;
    if (!Load("mock", contents) || contents["progress"] != "first" || List().size() != 2) return 6;
    if (!MoveFileA("mock", "mock_replaced")) return 7;
    RecoverInterrupted();
    if (!Load("mock", contents) || contents["progress"] != "first") return 8;
    puts("PASS backup, duplicate, restore and interrupted rename recovery");
    std::string name = "2020-06-12_10-00-00", path = Dir() + "\\" + name;
    if (!CreateDirectoryA(path.c_str(), nullptr) || !Put(path + "\\foo.bar", "short")) return 9;
    Files broken;
    if (!Load(path, broken) || !Damaged(broken)) return 10;
    bool accepted = Restore(name, err);
    Files after;
    bool preserved = Load("mock", after) && after == contents;
    printf("damaged restore accepted %d, active files preserved %d, message %s\n", accepted, preserved, err.c_str());
    return accepted || !preserved || err.empty();
}
