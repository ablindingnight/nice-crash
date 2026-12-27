#define WIN32_LEAN_AND_MEAN
#include "portconfig.h"
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "project.h"
#include "configpath.h"
#include "inilines.h"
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
void MakePortableDir(const std::string& data, const std::string& dir) {
    if (IsDir(dir)) return;
    CreateDirectoryA(data.c_str(), nullptr);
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

// A game launcher that installs Nice Crash (Quiver Launcher, RecompLauncher) names the folder for everything it writes
// (RECOMPLAUNCHER_DATA, its {data}: recompdata in the install folder), so updates, backups and uninstalls keep it.
const std::string& UserDataDir() {
    static const std::string dir = [] {
        const char* e = getenv("RECOMPLAUNCHER_DATA");
        if (e && *e) {
            std::string d = e;
            while (d.size() > 3 && (d.back() == '\\' || d.back() == '/')) d.pop_back();
            return d;
        }
        const std::string& root = PortableRoot();
        return root.empty() ? std::string() : root + "\\userdata";
    }();
    return dir;
}


std::string Dir() {
    const std::string& data = UserDataDir();
    if (data.empty()) {
        std::string d = ProfileDir();
        CreateDirectoryA(d.c_str(), nullptr);
        return d;
    }
    std::string d = data + "\\" + PROJECT_DIRNAME;
    MakePortableDir(data, d);
    return d;
}

std::string DumpIniPath() { return Dir() + "/dump.ini"; }
std::string SetIndexPath() { return Dir() + "/sets.tsv"; }

bool Read(const std::string& path, Values& out) {
    FILE* f = configpath::Open(path, "rb");
    if (!f) return false;
    Values loaded;
    bool ok = inilines::Ok == inilines::Read(f, [&](const std::string& s) {
        if (s.empty() || s[0] == '#' || s[0] == ';') return;
        size_t eq = s.find('=');
        if (eq != std::string::npos) loaded[s.substr(0, eq)] = s.substr(eq + 1);
    });
    if (fclose(f) != 0 || !ok) return false;
    for (const auto& kv : loaded) out[kv.first] = kv.second;
    return true;
}

bool Write(const std::string& path, const Values& v, const char* header) {
    std::string text;
    if (header) text = std::string("# ") + header + "\r\n";
    for (const auto& kv : v) text += kv.first + "=" + kv.second + "\r\n";
    if (!inilines::Fits(text)) return false;
    FILE* f = configpath::Open(path, "wb");
    if (!f) return false;
    bool ok = fwrite(text.data(), 1, text.size(), f) == text.size();
    return fclose(f) == 0 && ok;
}

}  // namespace portcfg
