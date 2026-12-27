// What a launcher-made shortcut points at (tools/tests/shortcut_target.py runs it; not meant to be run by hand).
// tasks.cpp is compiled in. CreateShortcut(0) writes its .lnk into NICECRASH_SHORTCUT_DIR (a scratch folder); the link is read
// back and its target, icon and working directory printed.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <shobjidl.h>
#include <cstdio>
#include <cstdlib>
#include "../../host/src/launcher/tasks.cpp"

bool update::Managed() { return false; }
update::Hold::Hold() : ok(true) {}
update::Hold::~Hold() {}

int main() {
    if (!getenv("NICECRASH_SHORTCUT_DIR") || GetFileAttributesA("..\\scratch.only") == INVALID_FILE_ATTRIBUTES) return 81;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (!tasks::CreateShortcut(0)) return 2;
    IShellLinkW* link = nullptr;
    IPersistFile* pf = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW, (void**)&link))) return 3;
    if (FAILED(link->QueryInterface(IID_IPersistFile, (void**)&pf))) return 4;
    const std::wstring lnk = std::wstring(_wgetenv(L"NICECRASH_SHORTCUT_DIR")) + L"\\Nice Crash (desktop).lnk";
    if (FAILED(pf->Load(lnk.c_str(), STGM_READ))) return 5;
    wchar_t target[MAX_PATH] = {}, icon[MAX_PATH] = {}, dir[MAX_PATH] = {};
    int idx = 0;
    link->GetPath(target, MAX_PATH, nullptr, SLGP_RAWPATH);
    link->GetIconLocation(icon, MAX_PATH, &idx);
    link->GetWorkingDirectory(dir, MAX_PATH);
    printf("target=%ls\nicon=%ls\nworkdir=%ls\n", target, icon, dir);
    return 0;
}
