#define WIN32_LEAN_AND_MEAN
#include "portconfig.h"
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <atomic>
#include <string>
#include <vector>
#include "project.h"
#include "persist.h"
#include "configpath.h"
#include "inilines.h"
#include "winraise.h"

namespace portcfg {

namespace {

bool IsDir(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
bool Exists(const std::string& p) {
    return GetFileAttributesW(configpath::Extended(p).c_str()) != INVALID_FILE_ATTRIBUTES;
}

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

void EnsureDir(const std::string& dir) {
    if (CreateDirectoryA(dir.c_str(), nullptr)) return;
    DWORD e = GetLastError();
    if (e == ERROR_ALREADY_EXISTS && IsDir(configpath::Extended(dir))) return;
    persist::Report("profile", {"mkdir", e});
}

// Remember only paths this attempt made. Never merge into or replace a previous portable save.
struct FirstCopy {
    std::vector<std::wstring> files, dirs;
    persist::Error error;  // the first step that failed, for the log
    bool Fail(const char* step, DWORD code) {
        if (!error) error = {step, code};
        return false;
    }
    bool Folder(const std::wstring& to) {
        if (!CreateDirectoryW(to.c_str(), nullptr)) return Fail("mkdir", GetLastError());
        dirs.push_back(to);
        return true;
    }
    bool File(const std::wstring& from, const std::wstring& to) {
        if (!CopyFileW(from.c_str(), to.c_str(), TRUE)) return Fail("copy", GetLastError());
        files.push_back(to);
        return true;
    }
    bool Tree(const std::wstring& from, const std::wstring& to) {
        if (!Folder(to)) return false;
        WIN32_FIND_DATAW f;
        HANDLE h = FindFirstFileW((from + L"\\*").c_str(), &f);
        if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND || Fail("enumerate", GetLastError());
        bool ok = true;
        do {
            if (!wcscmp(f.cFileName, L".") || !wcscmp(f.cFileName, L"..")) continue;
            const std::wstring a = from + L"\\" + f.cFileName, b = to + L"\\" + f.cFileName;
            if (f.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) { ok = Fail("link", ERROR_NOT_SUPPORTED); break; }
            ok = (f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? Tree(a, b) : File(a, b);
            if (!ok) break;
        } while (FindNextFileW(h, &f));
        if (ok && GetLastError() != ERROR_NO_MORE_FILES) ok = Fail("enumerate", GetLastError());
        FindClose(h);
        return ok;
    }
    bool Optional(const std::wstring& from, const std::wstring& to, bool folder) {
        const DWORD a = GetFileAttributesW(from.c_str());
        if (a == INVALID_FILE_ATTRIBUTES) {
            const DWORD e = GetLastError();
            return persist::Missing(e) || Fail("lookup", e);
        }
        if ((a & FILE_ATTRIBUTE_REPARSE_POINT) || bool(a & FILE_ATTRIBUTE_DIRECTORY) != folder) return Fail("kind", ERROR_NOT_SUPPORTED);
        return folder ? Tree(from, to) : File(from, to);
    }
    void Discard() {
        for (const auto& p : files) {
            SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL);
            DeleteFileW(p.c_str());
        }
        for (auto i = dirs.rbegin(); i != dirs.rend(); ++i) RemoveDirectoryW(i->c_str());
    }
};

std::string ProfileDir() {
    const char* base = getenv("LOCALAPPDATA");
    return std::string(base ? base : ".") + "\\" + PROJECT_DIRNAME;
}

// Removes a half-made copy from an earlier run (a folder, not followed through links).
void RemoveTree(const std::wstring& dir) {
    WIN32_FIND_DATAW f;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &f);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(f.cFileName, L".") || !wcscmp(f.cFileName, L"..")) continue;
            const std::wstring p = dir + L"\\" + f.cFileName;
            if ((f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(f.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) RemoveTree(p);
            else if (f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) RemoveDirectoryW(p.c_str());
            else {
                SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(p.c_str());
            }
        } while (FindNextFileW(h, &f));
        FindClose(h);
    }
    RemoveDirectoryW(dir.c_str());
}

// Copies made by runs that were killed: <portable folder>.migrating-*. Only called while holding the copy's mutex.
void RemoveOldPartials(const std::wstring& dest) {
    const size_t cut = dest.find_last_of(L'\\');
    if (cut == std::wstring::npos) return;
    const std::wstring parent = dest.substr(0, cut + 1), leaf = dest.substr(cut + 1) + L".migrating-";
    WIN32_FIND_DATAW f;
    HANDLE h = FindFirstFileW((parent + leaf + L"*").c_str(), &f);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if ((f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(f.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
            RemoveTree(parent + f.cFileName);
    } while (FindNextFileW(h, &f));
    FindClose(h);
}

// A portable folder made by this code is complete when it appears, and says so with this file. A folder without it was made by
// 0.6.5 or older, which made the folder first and copied into it afterwards: a crash or a save held for a moment left it with
// settings only, or saves only, and every later run took it for finished.
const wchar_t kDoneName[] = L"\\.copy-complete";

bool WriteDone(const std::wstring& folder) {
    const HANDLE h = CreateFileW((folder + kDoneName).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD n = 0;
    const bool ok = WriteFile(h, "1", 1, &n, nullptr) && n == 1 && FlushFileBuffers(h);
    CloseHandle(h);
    return ok;
}

bool PathExists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

// Is there a file anywhere in this folder? (A missing folder, or one holding only empty folders, has none.)
bool HasFiles(const std::wstring& dir) {
    WIN32_FIND_DATAW f;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &f);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool any = false;
    do {
        if (!wcscmp(f.cFileName, L".") || !wcscmp(f.cFileName, L"..")) continue;
        if (f.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        any = (f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? HasFiles(dir + L"\\" + f.cFileName) : true;
    } while (!any && FindNextFileW(h, &f));
    FindClose(h);
    return any;
}

// A folder from an older version, without the marker: a whole kind of file that is missing (no settings.ini, or no save file at
// all) is copied in from the profile, never over anything. Each kind is made beside and moved into place, so a stop leaves
// either all of it or none, and the next run finishes the job. Anything the player deleted from saves that are there is not
// brought back. The marker is written when nothing is left to do; a copy that can't be finished leaves it out for the next run.
void FillMissing(const std::wstring& dest, const std::wstring& src, persist::Error& why) {
    int filled = 0;
    bool whole = true;
    const std::wstring settings = dest + L"\\settings.ini", nand = dest + L"\\nand";
    if (!PathExists(settings) && PathExists(src + L"\\settings.ini")) {
        const std::wstring tmp = settings + L".filling";
        if (CopyFileW((src + L"\\settings.ini").c_str(), tmp.c_str(), FALSE) && MoveFileExW(tmp.c_str(), settings.c_str(), MOVEFILE_WRITE_THROUGH))
            filled++;
        else {
            if (!why) why = {"settings fill", GetLastError()};
            DeleteFileW(tmp.c_str());
            whole = false;
        }
    }
    const DWORD a = GetFileAttributesW((src + L"\\nand").c_str());
    if (!HasFiles(nand) && a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) && !(a & FILE_ATTRIBUTE_REPARSE_POINT) &&
        HasFiles(src + L"\\nand")) {
        const std::wstring tmp = nand + L".filling";
        RemoveTree(tmp);
        FirstCopy copy;
        const size_t before = copy.files.size();
        bool ok = copy.Tree(src + L"\\nand", tmp);
        if (ok && PathExists(nand)) RemoveTree(nand);  // only empty folders are in it (HasFiles said so)
        if (ok && (MoveFileExW(tmp.c_str(), nand.c_str(), MOVEFILE_WRITE_THROUGH) || copy.Fail("save move", GetLastError())))
            filled += (int)(copy.files.size() - before);
        else {
            if (!why) why = copy.error;
            copy.Discard();
            whole = false;
        }
    }
    if (whole && !WriteDone(dest)) {
        if (!why) why = {"marker", GetLastError()};
        return;
    }
    if (whole && filled) fprintf(stderr, "[portable] filled %d missing files from the profile\n", filled);
}

// The first portable run takes the settings and saves along from the profile, if this PC already has some. The disc
// import is not copied: its paths point into the profile, so the launcher imports again.
// The copy is made complete beside the final folder and moved into place, so a run that stops half-way (a crash, a power cut)
// can't leave a folder that later runs take for the finished copy. False: it could not be made (nothing is left half done).
// why: the step that failed, in the first copy or in filling an older folder. Not logged here: the launcher's log lives in
// this folder, so Dir() says it once the folder is there.
bool MakePortableDir(const std::string& data, const std::string& dir, persist::Error& why) {
    const auto dest = configpath::Extended(dir);
    if (dest.empty()) return false;
    if (IsDir(dest) && PathExists(dest + kDoneName)) return true;
    const auto parent = configpath::Extended(data), src = configpath::Extended(ProfileDir());
    if (src.empty() || parent.empty()) return false;
    if (!CreateDirectoryW(parent.c_str(), nullptr) && !IsDir(parent)) return false;

    // The launcher and the game can both be here on a first run: one makes the copy, the other waits for it.
    unsigned long long hash = 1469598103934665603ULL;  // FNV-1a of the folder, a mutex name of its own
    for (wchar_t c : dest) hash = (hash ^ (unsigned long long)towlower(c)) * 1099511628211ULL;
    wchar_t name[64];
    swprintf(name, 64, L"NiceCrashPortableCopy-%016llx", hash);
    const HANDLE mutex = CreateMutexW(nullptr, FALSE, name);
    const DWORD got = mutex ? WaitForSingleObject(mutex, 15000) : WAIT_FAILED;
    const bool mine = got == WAIT_OBJECT_0 || got == WAIT_ABANDONED;
    bool ok = IsDir(dest);  // the other one may have finished while we waited
    if (ok) {
        if (!PathExists(dest + kDoneName)) FillMissing(dest, src, why);
    } else {
        if (mine) RemoveOldPartials(dest);
        // A killed process can leave a partial sibling: a new name every time, and never adopted.
        const auto tmp = dest + L".migrating-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
        FirstCopy copy;
        if (copy.Folder(tmp) && copy.Optional(src + L"\\settings.ini", tmp + L"\\settings.ini", false) &&
            copy.Optional(src + L"\\nand", tmp + L"\\nand", true) && (WriteDone(tmp) || copy.Fail("marker", GetLastError())) &&
            (MoveFileExW(tmp.c_str(), dest.c_str(), MOVEFILE_WRITE_THROUGH) || copy.Fail("move", GetLastError())))
            ok = true;
        else {
            copy.Discard();
            ok = IsDir(dest);  // another launcher may have finished first (its folder is checked at the next start)
            if (!ok) why = copy.error;
        }
    }
    if (mutex) {
        if (mine) ReleaseMutex(mutex);
        CloseHandle(mutex);
    }
    return ok;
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
        EnsureDir(d);
        return d;
    }
    std::string d = data + "\\" + PROJECT_DIRNAME;
    // Callers append filenames and may create directories. Never hand them an incomplete destination. A file held for a
    // moment (a scanner, a backup program) is tried again first; then the player is asked.
    persist::Error first, why;
    for (int tries = 0; !MakePortableDir(data, d, why); tries++) {
        if (!first) first = why;
        if (tries < 3) {
            Sleep(400);
            continue;
        }
        if (MessageBoxW(nullptr, L"Nice Crash couldn't copy your settings and saves into its own folder. Close any program "
                                  L"that is using them and make sure the drive has room, then choose Retry. Cancel closes "
                                  L"Nice Crash. Nothing is lost.",
                        L"Nice Crash", MB_RETRYCANCEL | MB_ICONERROR) != IDRETRY)
            ExitProcess(ERROR_WRITE_FAULT);
        tries = 0;
    }
    // Which step failed, once: on the first try of a copy that worked later, or in filling an older folder.
    static std::atomic<bool> told;
    if (first) why = first;
    if (why && !told.exchange(true)) persist::Report("portable copy", why);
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
