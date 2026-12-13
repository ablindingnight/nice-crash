// The file chooser's start folder (host/src/launcher/browsepath.h). From the port folder:
//   zig c++ -std=c++17 -o build/browsepath_test.exe tools/tests/browsepath_test.cpp && build/browsepath_test.exe
#include <cstdio>
#include <set>
#include <string>
#include "../../host/src/launcher/browsepath.h"

using browse::NearestDir;
using browse::ParentDir;

static int failed;
static void Check(const std::wstring& got, const std::wstring& want, const char* what) {
    if (got == want) return;
    printf("FAIL %s: got \"%ls\", want \"%ls\"\n", what, got.c_str(), want.c_str());
    failed++;
}

int main() {
    const std::set<std::wstring> there = {L"C:\\", L"C:\\Games", L"Z:\\", L"Z:\\userdata\\roms"};
    auto isDir = [&](const std::wstring& d) { return there.count(d) != 0; };

    Check(ParentDir(L"C:\\Games\\Data"), L"C:\\Games", "parent");
    Check(ParentDir(L"C:/Games/Data"), L"C:/Games", "parent with /");
    Check(ParentDir(L"C:\\Games"), L"C:\\", "parent is the drive");
    Check(ParentDir(L"C:\\"), L"", "above the drive");
    Check(ParentDir(L"Games"), L"", "no separator");
    Check(ParentDir(L"\\\\server"), L"", "network name");

    Check(NearestDir(L"C:\\Games", isDir), L"C:\\Games", "there");
    Check(NearestDir(L"C:/Games/", isDir), L"C:\\Games", "there, with /");
    Check(NearestDir(L"C:/Games/Nice Crash/Data", isDir), L"C:\\Games", "missing, with /");
    Check(NearestDir(L"Z:/userdata/roms\\wii/none", isDir), L"Z:\\userdata\\roms", "missing, mixed");
    Check(NearestDir(L"E:/gone/away", isDir), L"", "missing drive");
    Check(NearestDir(L"relative/missing/folder", isDir), L"", "relative");
    Check(NearestDir(L"nothing", isDir), L"", "bare name");
    Check(NearestDir(L"\\\\server\\share\\gone", isDir), L"", "network share gone");
    Check(NearestDir(L"", isDir), L"", "empty");

    printf(failed ? "%d failed\n" : "all passed\n", failed);
    return failed != 0;
}
