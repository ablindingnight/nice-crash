#define WIN32_LEAN_AND_MEAN
#include "portconfig.h"
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "project.h"
#include "winraise.h"

namespace portcfg {

namespace {

bool IsDir(const std::string& p) {
    DWORD a = GetFileAttributesA(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
bool Exists(const std::string& p) { return GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

// The folder the game was unzipped into: the exe's folder, or its parent for <install>\build\*.exe.
std::string InstallDir() {
    char exe[MAX_PATH * 2];
    DWORD n = GetModuleFileNameA(nullptr, exe, sizeof exe);
    if (!n || n >= sizeof exe) return "";
    std::string d = exe;
    size_t cut = d.find_last_of("\\/");
    if (cut == std::string::npos) return "";
    d.resize(cut);
    cut = d.find_last_of("\\/");
    if (cut != std::string::npos && !_stricmp(d.c_str() + cut + 1, "build")) d.resize(cut);
    return d;
}

std::string FindPortableRoot() {
    const char* e = getenv("NICECRASH_PORTABLE");  // 1 or 0 overrides the two tests below
    if (e && !strcmp(e, "0")) return "";
    std::string d = InstallDir();
    if (d.empty()) return "";
    if (e && !strcmp(e, "1")) return d;
    if (Exists(d + "\\portable.txt")) return d;
    // Batocera's Windows games are folders named <name>.pc. Its Wine profile (where %LOCALAPPDATA% lives) can change
    // with the Wine runner, so saves kept there would seem to vanish.
    if (UnderWine() && d.size() > 3 && !_stricmp(d.c_str() + d.size() - 3, ".pc")) return d;
    return "";
}

void CopyTree(const std::string& from, const std::string& to) {
    CreateDirectoryA(to.c_str(), nullptr);
    WIN32_FIND_DATAA f;
    HANDLE h = FindFirstFileA((from + "\\*").c_str(), &f);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!strcmp(f.cFileName, ".") || !strcmp(f.cFileName, "..")) continue;
        std::string a = from + "\\" + f.cFileName, b = to + "\\" + f.cFileName;
        if (f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            CopyTree(a, b);
        else
            CopyFileA(a.c_str(), b.c_str(), TRUE);
    } while (FindNextFileA(h, &f));
    FindClose(h);
}

std::string ProfileDir() {
    const char* base = getenv("LOCALAPPDATA");
    return std::string(base ? base : ".") + "\\" + PROJECT_DIRNAME;
}

// The first portable run takes the settings and saves along from the profile, if this PC already has some. The disc
// import is not copied: its paths point into the profile, so the launcher imports again.
void MakePortableDir(const std::string& root, const std::string& dir) {
    if (IsDir(dir)) return;
    CreateDirectoryA((root + "\\userdata").c_str(), nullptr);
    CreateDirectoryA(dir.c_str(), nullptr);
    std::string old = ProfileDir();
    CopyFileA((old + "\\settings.ini").c_str(), (dir + "\\settings.ini").c_str(), TRUE);
    if (IsDir(old + "\\nand")) CopyTree(old + "\\nand", dir + "\\nand");
}

}  // namespace

bool UnderWine() {
    HMODULE nt = GetModuleHandleA("ntdll.dll");
    return nt && GetProcAddress(nt, "wine_get_version");
}

const std::string& PortableRoot() {
    static const std::string root = FindPortableRoot();
    return root;
}

bool Kiosk() { return getenv(NICECRASH_PLAY_ENV) != nullptr || !PortableRoot().empty(); }

std::string Dir() {
    const std::string& root = PortableRoot();
    if (root.empty()) {
        std::string d = ProfileDir();
        CreateDirectoryA(d.c_str(), nullptr);
        return d;
    }
    std::string d = root + "\\userdata\\" + PROJECT_DIRNAME;
    MakePortableDir(root, d);
    return d;
}

std::string DumpIniPath() { return Dir() + "/dump.ini"; }
std::string SetIndexPath() { return Dir() + "/sets.tsv"; }

bool Read(const std::string& path, Values& out) {
    FILE* f = fopen(path.c_str(), "r");
    if (!f) return false;
    char line[2048];
    while (fgets(line, sizeof line, f)) {
        std::string s = line;
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        if (s.empty() || s[0] == '#' || s[0] == ';') continue;
        size_t eq = s.find('=');
        if (eq != std::string::npos) out[s.substr(0, eq)] = s.substr(eq + 1);
    }
    fclose(f);
    return true;
}

bool Write(const std::string& path, const Values& v, const char* header) {
    FILE* f = fopen(path.c_str(), "w");
    if (!f) return false;
    if (header) fprintf(f, "# %s\n", header);
    for (auto& kv : v) fprintf(f, "%s=%s\n", kv.first.c_str(), kv.second.c_str());
    fclose(f);
    return true;
}

}  // namespace portcfg
