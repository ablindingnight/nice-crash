// Nice Crash launcher work (see tasks.h). Windows only: CreateProcess, job objects, the shell.
#define WIN32_LEAN_AND_MEAN
#include "tasks.h"
#include "update.h"
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <objidl.h>
#include <cstdarg>
#include <cerrno>
#include <fstream>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <algorithm>
#include <map>
#include "dumpcheck.h"
#include "portconfig.h"
#include "project.h"
#include "configpath.h"
#include "savebackup.h"
#include "savelog.h"
#include "settings.h"

namespace tasks {

static std::wstring W(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}
static std::wstring LongW(const std::wstring& p) {  // as vfmusic.cpp: deep folders need the \\?\ form
    if (p.size() < 240 || p.compare(0, 4, L"\\\\?\\") == 0) return p;
    std::wstring full(p.size() + MAX_PATH, L'\0');
    const DWORD n = GetFullPathNameW(p.c_str(), (DWORD)full.size(), &full[0], nullptr);
    if (!n || n >= full.size()) return p;
    full.resize(n);
    return full.compare(0, 2, L"\\\\") == 0 ? L"\\\\?\\UNC\\" + full.substr(2) : L"\\\\?\\" + full;
}
// Past MAX_PATH (260 characters) the "A" calls fail, so a disc image in a deep folder read as missing (0.6.2 to
// 0.6.4: "The disc image isn't there any more"). A long path gets a second try through the "W" call in the \\?\ form;
// every shorter one goes exactly as before. dtk takes long paths itself.
static bool LongPath(const std::string& p) { return p.size() >= 240; }
static DWORD AttrsOf(const std::string& p) {
    DWORD a = GetFileAttributesA(p.c_str());
    if (a == INVALID_FILE_ATTRIBUTES && LongPath(p)) a = GetFileAttributesW(LongW(W(p)).c_str());
    return a;
}
static bool AttrsExOf(const std::string& p, WIN32_FILE_ATTRIBUTE_DATA* a) {
    return GetFileAttributesExA(p.c_str(), GetFileExInfoStandard, a) ||
           (LongPath(p) && GetFileAttributesExW(LongW(W(p)).c_str(), GetFileExInfoStandard, a));
}
static FILE* OpenRead(const std::string& p) {
    FILE* f = fopen(p.c_str(), "rb");
    if (!f && LongPath(p)) f = _wfopen(LongW(W(p)).c_str(), L"rb");
    return f;
}
// CreateProcessW passing the child only its own standard handles (si's), not every inheritable handle the launcher
// has open: otherwise a game started while Enhance runs would hold Enhance's output pipe, and the launcher would wait
// for that pipe to close until the game exits (2026-12-09 review finding 10).
static BOOL StartProcess(const wchar_t* app, wchar_t* cmd, DWORD flags, void* env, const wchar_t* cwd,
                         const STARTUPINFOW& si, PROCESS_INFORMATION* pi) {
    HANDLE list[3];
    int n = 0;
    for (HANDLE h : {si.hStdInput, si.hStdOutput, si.hStdError}) {
        if (!h || h == INVALID_HANDLE_VALUE) continue;
        bool dup = false;
        for (int i = 0; i < n; i++) dup = dup || list[i] == h;
        if (!dup) list[n++] = h;
    }
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::string mem(size, 0);
    STARTUPINFOEXW sx{};
    sx.StartupInfo = si;
    sx.StartupInfo.cb = sizeof sx;
    sx.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)&mem[0];
    bool listed = n > 0 && InitializeProcThreadAttributeList(sx.lpAttributeList, 1, 0, &size) &&
                  UpdateProcThreadAttribute(sx.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, list,
                                            n * sizeof(HANDLE), nullptr, nullptr);
    BOOL ok = listed ? CreateProcessW(app, cmd, nullptr, nullptr, TRUE, flags | EXTENDED_STARTUPINFO_PRESENT, env, cwd,
                                      &sx.StartupInfo, pi)
                     : CreateProcessW(app, cmd, nullptr, nullptr, TRUE, flags, env, cwd, (STARTUPINFOW*)&si, pi);
    DWORD e = GetLastError();
    if (n > 0 && size) DeleteProcThreadAttributeList(sx.lpAttributeList);
    SetLastError(e);
    return ok;
}

static std::string A(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}
static bool IsFile(const std::string& p) {
    DWORD a = AttrsOf(p);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
static bool IsDir(const std::string& p) {
    DWORD a = AttrsOf(p);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
static std::string Full(const std::string& p) {
    char b[MAX_PATH * 4];
    DWORD n = GetFullPathNameA(p.c_str(), sizeof b, b, nullptr);
    std::string r = n && n < sizeof b ? std::string(b, n) : configpath::FullUtf8(p);
    while (r.size() > 3 && (r.back() == '\\' || r.back() == '/')) r.pop_back();
    return r;
}
static double Now() { return GetTickCount64() / 1000.0; }

std::string ExeDir() {
    char p[MAX_PATH];
    GetModuleFileNameA(nullptr, p, MAX_PATH);
    std::string s = p;
    return s.substr(0, s.find_last_of("\\/") + 1);
}

std::string RepoRoot() {
    std::string r = Full(ExeDir() + "..");
    return IsFile(r + "\\tools\\gametrial\\link.py") ? r : "";
}

std::string GameExe() {
    if (const char* e = getenv("NICECRASH_GAME_EXE")) return e;  // debugging: run a game built elsewhere
    return ExeDir() + "NiceCrashGame.exe";
}
std::string GameExe64() {
    if (const char* e = getenv("NICECRASH_GAME64_EXE")) return e;
    return ExeDir() + "NiceCrashGame64.exe";
}
bool Have64() { return IsFile(GameExe64()); }
bool Want64() { return Settings_Get("launcher.game_bits") == std::string("64"); }
bool Use64() { return Want64() && Have64(); }
bool Missing64() { return Want64() && !Have64(); }

std::string LogDir() {
    std::string d = portcfg::Dir() + "\\logs";
    CreateDirectoryA(d.c_str(), nullptr);
    return d;
}
std::string LogPath() { return LogDir() + "\\nicecrash_log.txt"; }

std::wstring FormatBytes(long long n) {
    wchar_t b[32];
    if (n >= (1LL << 30)) swprintf(b, 32, L"%.2f GB", n / 1073741824.0);
    else if (n >= (1LL << 20)) swprintf(b, 32, L"%.0f MB", n / 1048576.0);
    else swprintf(b, 32, L"%lld KB", n / 1024);
    return b;
}

std::string ShortHash(const std::string& h) {
    if (h.size() < 8) return h;
    return h.substr(0, 4) + "\xE2\x80\xA6" + h.substr(h.size() - 4);
}

long long FreeBytes(const std::string& path) {
    if (const char* t = getenv("NICECRASH_TEST_FREE"))  // tests: a file holding the free space to report, in MB
        if (FILE* f = fopen(t, "rb")) {
            long long mb = -1;
            if (fscanf(f, "%lld", &mb) != 1) mb = -1;
            fclose(f);
            if (mb >= 0) return mb << 20;
        }
    ULARGE_INTEGER avail;
    if (!GetDiskFreeSpaceExA(path.c_str(), &avail, nullptr, nullptr)) return -1;
    return (long long)avail.QuadPart;
}

// Shortcuts to the launcher (design 9: offered on the last first-run step). NICECRASH_SHORTCUT_DIR puts both in
// one folder instead (testing).
static std::wstring ShortcutPath(int where) {
    if (const char* e = getenv("NICECRASH_SHORTCUT_DIR"))
        return W(e) + (where == 0 ? L"\\Nice Crash (desktop).lnk" : L"\\Nice Crash (start).lnk");
    PWSTR dir = nullptr;
    std::wstring r;
    if (SUCCEEDED(SHGetKnownFolderPath(where == 0 ? FOLDERID_Desktop : FOLDERID_Programs, 0, nullptr, &dir)))
        r = std::wstring(dir) + L"\\" + W(PROJECT_NAME) + L".lnk";
    CoTaskMemFree(dir);
    return r;
}

bool ShortcutExists(int where) {
    std::wstring p = ShortcutPath(where);
    return !p.empty() && GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool CreateShortcut(int where) {
    std::wstring path = ShortcutPath(where);
    if (path.empty()) return false;
    wchar_t exe[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!n || n >= MAX_PATH) return false;
    std::wstring target(exe, n);
    // In a release the top-level starter can restore a missing inner launcher.
    // A developer build or a copy without the starter still uses the running program.
    const wchar_t suffix[] = L"\\build\\NiceCrash.exe";
    const size_t len = wcslen(suffix);
    if (n > len && !_wcsicmp(exe + n - len, suffix)) {
        const std::wstring starter = target.substr(0, n - len) + L"\\NiceCrash.exe";
        const DWORD a = GetFileAttributesW(starter.c_str());
        if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) target = starter;
    }
    const std::wstring work = target.substr(0, target.find_last_of(L"\\/") + 1);
    IShellLinkW* link = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW, (void**)&link)))
        return false;
    IPersistFile* pf = nullptr;
    bool ok = SUCCEEDED(link->SetPath(target.c_str())) && SUCCEEDED(link->SetWorkingDirectory(work.c_str())) &&
              SUCCEEDED(link->SetIconLocation(target.c_str(), 0)) && SUCCEEDED(link->SetDescription(L"Nice Crash launcher")) &&
              SUCCEEDED(link->QueryInterface(IID_IPersistFile, (void**)&pf)) && SUCCEEDED(pf->Save(path.c_str(), TRUE));
    if (pf) pf->Release();
    link->Release();
    if (!ok) LogLine("[launcher] couldn't create the shortcut %s", A(path).c_str());
    return ok;
}

static long long DirSize(const std::string& d, int depth = 0) {
    if (depth > 12) return 0;
    long long sum = 0;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((d + "\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) sum += DirSize(d + "\\" + fd.cFileName, depth + 1);
        else sum += ((long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return sum;
}

static std::string FileDate(const std::string& p);
static std::string RunCrashPath(const Run& r);
// ---- disc images (.iso .rvz .wia .wbfs .ciso .gcz .nfs) ----
// Read with decomp-toolkit's disc layer (dtk vfs; nod handles the formats and the Wii partition): the player's own
// image is checked (game ID from sys/boot.bin) and extracted once into %LOCALAPPDATA%\NiceCrash\disc\DATA\ (sys
// and files, as Dolphin's "Extract Entire Disc" lays them out); the rest of the launcher then uses that folder.
// The image itself is only read.
bool IsDiscImage(const std::string& p) {
    size_t dot = p.find_last_of('.');
    if (dot == std::string::npos || IsDir(p)) return false;
    std::string e = p.substr(dot + 1);
    for (char& c : e) c = (char)tolower((unsigned char)c);
    return e == "iso" || e == "rvz" || e == "wia" || e == "wbfs" || e == "ciso" || e == "gcz" || e == "nfs";
}

static std::string DtkExe() {
    std::string p = ExeDir() + "tools\\dtk\\dtk.exe";  // player installs ship it here (MIT OR Apache-2.0)
    if (IsFile(p)) return p;
    std::string root = RepoRoot();  // a source checkout: the matching repo's own copy
    if (!root.empty() && IsFile(root + "\\..\\excite-truck\\build\\tools\\dtk.exe"))
        return Full(root + "\\..\\excite-truck\\build\\tools\\dtk.exe");
    return "";
}

// How a dtk run went: its exit code, or the Windows error that kept it from starting, and what it printed.
struct DtkRun {
    int code = -1;
    DWORD startError = 0;  // CreateProcess refused (an antivirus, Smart App Control or the file's permissions)
    std::string out;       // its output (errors), up to 4 KB
};
static std::wstring WorkerError(DWORD code);

// The last dtk run that failed on this thread, for the refusal line (LogRefusal); cleared before each disc check.
static thread_local std::string t_dtkNote;

// The root of the drive or network share a path is on: "D:\", "\\server\share\" (also from "\\?\D:\..." and
// "\\?\UNC\server\share\..."); "" when it has neither.
static std::string ImageRoot(std::string p) {
    for (char& c : p)
        if (c == '/') c = '\\';
    if (!p.compare(0, 8, "\\\\?\\UNC\\")) p = "\\\\" + p.substr(8);
    else if (!p.compare(0, 4, "\\\\?\\")) p = p.substr(4);
    if (p.size() >= 3 && isalpha((unsigned char)p[0]) && p[1] == ':' && p[2] == '\\') return p.substr(0, 3);
    if (!p.compare(0, 2, "\\\\")) {
        const size_t host = p.find('\\', 2), share = host == std::string::npos ? host : p.find('\\', host + 1);
        if (host > 2 && share != std::string::npos && share > host + 1) return p.substr(0, share + 1);
    }
    return "";
}

// Runs dtk without a window on the disc image img. dtk (1.8) reads "<image>:<path in the disc>" with the image's drive
// letter or network share dropped ("D:\Games\x.rvz:sys" is looked for as \Games\x.rvz on the drive of its current
// folder), so it runs with its current folder at the root of the image's drive or share. Started in the launcher's own
// folder, an image on any other drive failed with "...x.rvz not found" (2026-12-24).
static DtkRun Dtk(const std::string& args, const std::string& img) {
    DtkRun r;
    std::string dtk = DtkExe();
    if (dtk.empty()) return r;
    const std::wstring cwd = W(ImageRoot(img));
    char tmp[MAX_PATH], log[MAX_PATH];
    GetTempPathA(MAX_PATH, tmp);
    GetTempFileNameA(tmp, "dtk", 0, log);
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE h = CreateFileA(log, GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = h;
    PROCESS_INFORMATION pi{};
    std::wstring cmd = W("\"" + dtk + "\" " + args);
    DWORD code = (DWORD)-1;
    BOOL started = StartProcess(nullptr, &cmd[0], CREATE_NO_WINDOW, nullptr, cwd.empty() ? nullptr : cwd.c_str(), si, &pi);
    if (!started && !cwd.empty())  // the drive's root refused as a current folder: as before, then
        started = StartProcess(nullptr, &cmd[0], CREATE_NO_WINDOW, nullptr, nullptr, si, &pi);
    if (started) {
        WaitForSingleObject(pi.hProcess, INFINITE);
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    } else {
        r.startError = GetLastError();
    }
    CloseHandle(h);
    if (FILE* f = fopen(log, "rb")) {
        char b[1024];
        size_t n;
        while ((n = fread(b, 1, sizeof b, f)) > 0 && r.out.size() < 4096) r.out.append(b, n);
        fclose(f);
    }
    DeleteFileA(log);
    r.code = (int)code;
    if (r.startError || r.code) {  // for the refusal line (LogRefusal)
        char b[160];
        if (r.startError)
            snprintf(b, sizeof b, "dtk didn't start: Windows error %lu", r.startError);
        else
            snprintf(b, sizeof b, "dtk exit 0x%08X", (unsigned)code);
        std::string o = r.out.substr(0, 300);
        for (char& c : o)
            if (c == '\r' || c == '\n') c = ' ';
        t_dtkNote = b + (o.empty() ? std::string() : ", output: " + o);
    }
    return r;
}

// When dtk itself couldn't run, what to tell the player (the disc image is not to blame then), else "".
// dtk's message on one line (it adds "Caused by:" and the causes on lines of their own).
static std::string OneLine(const std::string& t, size_t most) {
    std::string r;
    for (char ch : t) {
        if (ch == '\r' || ch == '\n' || ch == '\t') ch = ' ';
        if (ch == ' ' && (r.empty() || r.back() == ' ')) continue;
        r += ch;
    }
    while (!r.empty() && r.back() == ' ') r.pop_back();
    return r.size() > most ? r.substr(0, most) : r;
}

static std::string DtkTrouble(const DtkRun& r) {
    if (r.startError) {
        std::string e = A(WorkerError(r.startError));
        while (!e.empty() && (e.back() == '.' || e.back() == ' ')) e.pop_back();
        // Short enough for one line under the disc's name (Game files screen).
        return "Windows wouldn't start the disc reader, tools\\dtk\\dtk.exe (" + e + "). An antivirus may be blocking it.";
    }
    if ((unsigned)r.code == 0xC0000135u)  // STATUS_DLL_NOT_FOUND: VCRUNTIME140.dll, its one DLL Windows doesn't include
        return "The disc reader (tools\\dtk\\dtk.exe) needs Microsoft's Visual C++ Redistributable (x64). Install it, then try again.";
    if ((unsigned)r.code >= 0xC0000000u && r.out.empty()) {  // stopped by Windows before it printed anything
        char b[200];
        snprintf(b, sizeof b, "The disc reader (tools\\dtk\\dtk.exe) stopped before reading the disc (error 0x%08X). "
                 "An antivirus may be stopping it.", (unsigned)r.code);
        return b;
    }
    return "";
}

static long long FileSize64(const std::string& p) {
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!AttrsExOf(p, &a)) return -1;
    return ((long long)a.nFileSizeHigh << 32) | a.nFileSizeLow;
}

static void RemoveTree(const std::string& dir) {  // only ever our own disc cache
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((dir + "\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            std::string n = fd.cFileName;
            if (n == "." || n == "..") continue;
            std::string p = dir + "\\" + n;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)  // a link: remove it, never what it points at
                (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? RemoveDirectoryA(p.c_str()) : DeleteFileA(p.c_str());
            else if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) RemoveTree(p);
            else DeleteFileA(p.c_str());
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryA(dir.c_str());
}

std::string DiscCacheDir() { return Settings_DataDir() + "\\disc"; }

// ---- the game data folder (launcher.data_dir) ----
static const char* kDataSubdirs[] = {"disc", "cache", "textures", "dump"};

// Moves one folder (any drive) with the shell's own mover; false if it failed.
static bool MoveTree(const std::string& from, const std::string& to) {
    if (MoveFileExA(from.c_str(), to.c_str(), MOVEFILE_WRITE_THROUGH)) return true;  // same drive: a rename
    std::wstring f = W(from) + L'\0', t = W(to) + L'\0';  // double-null-terminated lists
    SHFILEOPSTRUCTW op{};
    op.wFunc = FO_MOVE;
    op.pFrom = f.c_str();
    op.pTo = t.c_str();
    op.fFlags = FOF_NO_UI;
    return SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted;
}

// dump.ini points at the extracted disc: follow it when the disc folder moves.
static void RebaseDumpIni(const std::string& from, const std::string& to) {
    portcfg::Values v;
    if (!portcfg::Read(portcfg::DumpIniPath(), v)) return;
    bool changed = false;
    for (const char* k : {"disc", "dol"}) {
        std::string p = v[k];
        if (p.size() >= from.size() && !_strnicmp(p.c_str(), from.c_str(), from.size())) {
            v[k] = to + p.substr(from.size());
            changed = true;
        }
    }
    if (changed) portcfg::Write(portcfg::DumpIniPath(), v, "written by the dump importer; paths to the player's own dump");
}

// moved: the subfolders that did move (ChangeDataDir moves them back if another one failed).
static bool MoveData(const std::string& from, const std::string& to, std::string& err,
                     std::vector<std::string>* moved = nullptr) {
    bool ok = true;
    for (const char* sub : kDataSubdirs) {
        std::string a = from + "\\" + sub, b = to + "\\" + sub;
        if (!IsDir(a)) continue;
        if (IsDir(b)) {
            err += std::string("A ") + sub + " folder is already in the new place; the old one was left. ";
            ok = false;
            continue;
        }
        if (!MoveTree(a, b)) {
            err += std::string("Couldn't move ") + sub + ". ";
            ok = false;
            continue;
        }
        RebaseDumpIni(a, b);
        if (moved) moved->push_back(sub);
    }
    return ok;
}

bool ChangeDataDir(const std::string& to, std::string& err) {
    std::string from = Settings_DataDir(), dest = Full(to);
    if (!_stricmp(from.c_str(), dest.c_str())) return true;
    if (GameRunning()) {  // its files are open: a move would stop half-way
        err = "Close the game first, then move its data.";
        return false;
    }
    // Into one of the folders being moved (e.g. ...\disc\new): the move would have to go inside itself.
    for (const char* sub : kDataSubdirs) {
        std::string s = from + "\\" + sub;
        if (dest.size() >= s.size() && !_strnicmp(dest.c_str(), s.c_str(), s.size()) &&
            (dest.size() == s.size() || dest[s.size()] == '\\')) {
            err = "Choose a folder outside the current game data folder's " + std::string(sub) + " folder.";
            return false;
        }
    }
    CreateDirectoryA(dest.c_str(), nullptr);
    if (!IsDir(dest)) {
        err = "That folder can't be created.";
        return false;
    }
    std::vector<std::string> moved;
    bool ok = MoveData(from, dest, err, &moved);
    if (!ok) {
        // Keep everything in one place: put back what already moved and stay on the old folder.
        std::string back;
        for (auto& sub : moved)
            if (MoveTree(dest + "\\" + sub, from + "\\" + sub)) RebaseDumpIni(dest + "\\" + sub, from + "\\" + sub);
            else back += sub + " ";
        if (!back.empty()) {  // couldn't put it all back: the new place holds part of it, so use the new place
            err += "Some of it is in the new place now (" + back + "), so Nice Crash uses that folder. ";
            Settings_Set("launcher.data_dir", dest.c_str());
            Settings_Flush();
        } else
            err += "Nothing was moved; Nice Crash keeps using the old folder.";
        LogLine("[launcher] game data folder move %s -> %s failed: %s", from.c_str(), dest.c_str(), err.c_str());
        return false;
    }
    Settings_Set("launcher.data_dir", dest.c_str());
    Settings_Flush();
    LogLine("[launcher] game data folder: %s -> %s", from.c_str(), dest.c_str());
    return true;
}

// Before launcher.data_dir existed everything lived in the settings folder: move it once into the data folder.
void MigrateLegacyData() {
    std::string legacy = portcfg::Dir(), to = Settings_DataDir();
    if (!_stricmp(legacy.c_str(), to.c_str())) return;
    std::string err;
    for (const char* sub : kDataSubdirs)
        if (IsDir(legacy + "\\" + sub)) {
            MoveData(legacy, to, err);
            LogLine("[launcher] moved the game data from %s to %s%s%s", legacy.c_str(), to.c_str(), err.empty() ? "" : ": ",
                    err.c_str());
            return;
        }
}

// ---- NKit images (.nkit.iso) ----
// dtk's disc library reads NKit only inside WBFS/CISO containers. A plain Wii .nkit.iso ("NKIT" at 0x200) keeps the
// game partition decrypted and without hash blocks, and its FST already points at where each file sits in the image,
// so the files can be copied straight out (checked 2026-11-23: all 261 files and main.dol identical to a Dolphin
// extraction; only sys/boot.bin and fst.bin differ, NKit rewrote their offsets). Anything else NKit-shaped gets a
// message asking for a Dolphin conversion.
static const char kNKitConvert[] =
    "NKit images can't be read directly. Convert it with Dolphin: right-click the game > Convert File > ISO or RVZ, "
    "then pick that file.";

static bool HasNKitName(const std::string& p) {
    std::string l = p;
    for (char& c : l) c = (char)tolower((unsigned char)c);
    return l.find(".nkit.") != std::string::npos;
}

static uint32_t BE32(const unsigned char* p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

static bool ReadAt(FILE* f, long long off, void* buf, size_t n) {
    return _fseeki64(f, off, SEEK_SET) == 0 && fread(buf, 1, n, f) == n;
}

// Copies n bytes at off into a new file at path.
static bool CopyOut(FILE* f, long long off, long long n, const std::string& path) {
    FILE* o = fopen(path.c_str(), "wb");
    if (!o) return false;
    std::vector<unsigned char> b(1 << 20);
    bool ok = _fseeki64(f, off, SEEK_SET) == 0;
    while (ok && n > 0) {
        size_t k = (size_t)std::min<long long>(n, (long long)b.size());
        ok = fread(b.data(), 1, k, f) == k && fwrite(b.data(), 1, k, o) == k;
        n -= (long long)k;
    }
    return fclose(o) == 0 && ok;
}

// 1 = NKit image, 0 = not NKit, -1 = unreadable. id gets the game ID from the image header.
static int IsNKitImage(const std::string& img, std::string& id) {
    FILE* f = OpenRead(img);
    if (!f) return -1;
    unsigned char h[0x210];
    bool ok = ReadAt(f, 0, h, sizeof h);
    fclose(f);
    if (!ok) return 0;
    if (memcmp(h + 0x200, "NKIT", 4)) return 0;
    id.assign((const char*)h, 6);
    return 1;
}

// Extracts sys and files from a plain Wii NKit image into data. False with why when the layout isn't the one above.
static bool ExtractNKit(const std::string& img, const std::string& data, std::string& why) {
    FILE* f = OpenRead(img);
    if (!f) {
        why = "The disc image can't be opened.";
        return false;
    }
    std::string fail;
    unsigned char b[0x440];
    long long part = -1, base = 0;
    // Partition table: four groups of (count, offset >> 2); the data partition has type 0.
    if (ReadAt(f, 0x40000, b, 0x20)) {
        for (int g = 0; g < 4 && part < 0; g++) {
            uint32_t n = BE32(b + g * 8), at = BE32(b + g * 8 + 4);
            for (uint32_t i = 0; i < n && i < 16 && part < 0; i++) {
                unsigned char e[8];
                if (ReadAt(f, (long long)at * 4 + i * 8, e, 8) && BE32(e + 4) == 0) part = (long long)BE32(e) * 4;
            }
        }
    }
    unsigned char ph[4];
    if (part < 0 || !ReadAt(f, part + 0x2b8, ph, 4)) fail = "no data partition";
    else base = part + (long long)BE32(ph) * 4;
    // A decrypted partition starts with the game ID again.
    if (fail.empty() && (!ReadAt(f, base, b, sizeof b) || !SupportedGameId(std::string((const char*)b, 6)))) fail = "partition is encrypted";
    std::vector<unsigned char> fst;
    long long dolOff = 0, dolSize = 0;
    if (fail.empty()) {
        dolOff = (long long)BE32(b + 0x420) * 4;
        long long fstOff = (long long)BE32(b + 0x424) * 4, fstSize = (long long)BE32(b + 0x428) * 4;
        unsigned char dh[0x100], al[0x20];
        if (fstSize < 12 || fstSize > (16 << 20)) fail = "bad FST";
        else {
            fst.resize((size_t)fstSize);
            if (!ReadAt(f, base + fstOff, fst.data(), fst.size()) || !ReadAt(f, base + dolOff, dh, sizeof dh) ||
                !ReadAt(f, base + 0x2440, al, sizeof al))
                fail = "short read";
            else {
                for (int i = 0; i < 18; i++)
                    dolSize = std::max<long long>(dolSize, (long long)BE32(dh + i * 4) + BE32(dh + 0x90 + i * 4));
                std::string sys = data + "\\sys";
                CreateDirectoryA(sys.c_str(), nullptr);
                if (!CopyOut(f, base, 0x440, sys + "\\boot.bin") || !CopyOut(f, base + 0x440, 0x2000, sys + "\\bi2.bin") ||
                    !CopyOut(f, base + 0x2440, 0x20 + (long long)BE32(al + 0x14) + BE32(al + 0x18), sys + "\\apploader.img") ||
                    !CopyOut(f, base + dolOff, dolSize, sys + "\\main.dol") ||
                    !CopyOut(f, base + fstOff, fstSize, sys + "\\fst.bin"))
                    fail = "writing sys failed";
            }
        }
    }
    // The FST: 12-byte entries (flags|name offset, offset >> 2 or parent, size or next index), then the names.
    if (fail.empty()) {
        uint32_t n = BE32(fst.data() + 8);
        size_t names = (size_t)n * 12;
        if (n < 1 || names > fst.size()) fail = "bad FST";
        std::vector<std::pair<uint32_t, std::string>> dirs{{n, data + "\\files"}};  // (end index, path)
        CreateDirectoryA(dirs[0].second.c_str(), nullptr);
        for (uint32_t i = 1; fail.empty() && i < n; i++) {
            while (dirs.size() > 1 && i >= dirs.back().first) dirs.pop_back();
            const unsigned char* e = fst.data() + i * 12;
            size_t no = names + (BE32(e) & 0xffffff);
            if (no >= fst.size()) {
                fail = "bad FST name";
                break;
            }
            std::string name((const char*)fst.data() + no, strnlen((const char*)fst.data() + no, fst.size() - no));
            if (name.empty() || name.find_first_of("\\/:") != std::string::npos || name == "." || name == "..") {
                fail = "bad FST name";
                break;
            }
            std::string path = dirs.back().second + "\\" + name;
            if (e[0]) {
                CreateDirectoryA(path.c_str(), nullptr);
                dirs.push_back({BE32(e + 8), path});
            } else if (!CopyOut(f, base + (long long)BE32(e + 4) * 4, BE32(e + 8), path))
                fail = "writing " + name + " failed";
        }
    }
    fclose(f);
    if (!fail.empty()) {
        LogLine("[launcher] NKit image %s: %s", img.c_str(), fail.c_str());
        why = kNKitConvert;
        return false;
    }
    LogLine("[launcher] NKit image read directly: %s", img.c_str());
    return true;
}

// The image's game ID, and (for the USA disc) the extracted folder. False with why when it can't be used.
//
// The game plays from disc\DATA, unpacked once from the image in launcher.dump_path (its stamp in image.txt). Any other
// image (one picked on the Disc screen, not yet chosen with Continue) is unpacked beside it, in disc\DATA.try (stamp
// try.txt): a try that fails, or one the player goes Back from, leaves the working copy as it was. That copy may be all
// the game has, as its image can be gone since (see CopyOf). Once Continue has made the try's image the one in use, the
// next look at it swaps DATA.try in (PromoteTry). The image in use, unpacked again (its file changed), goes through
// DATA.try the same way, so a failed unpack never leaves DATA half-filled.
static const char kTryDir[] = "\\DATA.try", kTryStamp[] = "\\try.txt", kSwapJournal[] = "\\swap.txt";
// Set while BugReport looks (Copy report, Save report): the disc is only read as it is. Preparing the image there
// could run the disc reader on the window's thread (a minute with the launcher frozen) or switch a copy.
static thread_local bool t_lookOnly = false;

static std::string NoRoomWhy(const std::string& dir) {
    char b[320];
    snprintf(b, sizeof b, "Not enough free space: unpacking the disc needs about 0.7 GB on %.3s, and %.1f GB is free. "
             "Free some space, or choose another data folder in Settings > Files.", dir.c_str(),
             (double)FreeBytes(dir) / (1 << 30));
    return b;
}

// The unpacked disc takes ~560 MB, and a try is unpacked beside the copy in use: check before unpacking, so a full
// drive gets a clear message instead of a failed unpack. A try already in DATA.try is replaced, so its space counts as
// free. The copy in DATA counts too when it can make way (dataCanGo; *dropData: it is removed first). When it can't
// (it is all the game has), the try is refused with how much to free.
static bool RoomToUnpack(const std::string& dir, bool dataCanGo, bool* dropData, std::string& why) {
    *dropData = false;
    const long long need = (long long)700 << 20, copy = (long long)560 << 20;
    long long have = FreeBytes(dir);
    if (have < 0) return true;  // can't tell: try
    if (IsDir(dir + kTryDir + "\\files")) have += copy;
    if (have >= need) return true;
    const bool data = IsDir(dir + "\\DATA\\files");
    if (data && !dataCanGo) {
        const long long tenths = std::max(1LL, ((need - have) * 10 + (1LL << 30) - 1) >> 30);  // GB to free, rounded up
        char b[200];
        snprintf(b, sizeof b, "There isn't room to unpack this disc and keep the one you play from. Free about %lld.%lld GB, "
                 "then try again.", tenths / 10, tenths % 10);
        why = b;
        return false;
    }
    if (data && have + copy >= need) {
        *dropData = true;
        return true;
    }
    why = NoRoomWhy(dir);
    return false;
}

// A drive that filled up while a disc was unpacked (measured before the part-filled folder is removed): the unpack
// failed for want of room, not because the image is damaged.
static bool FilledUp(const std::string& dir) {
    const long long f = FreeBytes(dir);
    return f >= 0 && f < ((long long)64 << 20);
}

static std::string ReadStamp(const std::string& file) {
    std::string r;
    if (FILE* f = fopen(file.c_str(), "rb")) {
        char b[2048] = {};
        size_t n = fread(b, 1, sizeof b - 1, f);
        fclose(f);
        r.assign(b, n);
    }
    return r;
}
// On the disk when it returns (FlushFileBuffers): folders are renamed right after, and a power cut must not leave a
// stamp, or swap.txt, that the renames outlived as zeros.
static bool WriteStamp(const std::string& file, const std::string& stamp) {
    HANDLE h = CreateFileA(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD n = 0;
    const bool ok = WriteFile(h, stamp.data(), (DWORD)stamp.size(), &n, nullptr) && n == stamp.size() && FlushFileBuffers(h);
    return CloseHandle(h) && ok;
}

// Whether the copy in <folder> (stamp in <stampFile>) was unpacked from this image and is whole. *gone: it was, and the
// image was deleted or its drive unplugged since: the unpacked copy is all the game needs. *restamp: it is this image,
// under an older stamp, to be rewritten.
static bool CopyOf(const std::string& folder, const std::string& stampFile, const std::string& img, const std::string& stamp,
                   long long size, bool* gone, bool* restamp) {
    *gone = *restamp = false;
    const std::string old = ReadStamp(stampFile);
    if (old.empty()) return false;
    bool complete = IsFile(folder + "\\sys\\main.dol") && IsDir(folder + "\\files");
    size_t bar = old.find('|');
    bool samePath = bar != std::string::npos && _stricmp(old.substr(0, bar).c_str(), img.c_str()) == 0;
    long long oldSize = samePath ? _atoi64(old.c_str() + bar + 1) : -2;
    // An older stamp (local-time date) of the same file and size counts too: no second unpack after an update.
    // (Only an old-format stamp: Wii ISOs all have the same size, so a new stamp must match exactly.)
    bool legacy = old.find("|utc ") == std::string::npos;
    bool same = old == stamp || (legacy && samePath && size >= 0 && oldSize == size);
    *gone = samePath && size < 0;
    *restamp = same && old != stamp;
    return (same || *gone) && complete;
}

// The image's identity: path, size and its last write in UTC ticks. (Until v0.4 the date was local time, which moved by
// an hour at every daylight-saving change and made the launcher unpack the whole disc again.)
static std::string ImageStamp(const std::string& img, long long* size) {
    *size = FileSize64(img);
    unsigned long long utc = 0;
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (AttrsExOf(img, &fa))
        utc = (unsigned long long)fa.ftLastWriteTime.dwHighDateTime << 32 | fa.ftLastWriteTime.dwLowDateTime;
    char st[128];
    snprintf(st, sizeof st, "|%lld|utc %llu", *size, utc);
    return img + st;
}

// The image a stamp file names ("" without one).
static std::string StampedImage(const std::string& stampFile) {
    const std::string t = ReadStamp(stampFile);
    return t.substr(0, t.find('|'));
}

// launcher.dump_path names this image: the game plays from its copy.
static bool InUse(const std::string& img) {
    const std::string p = Settings_Get("launcher.dump_path");
    return !p.empty() && _stricmp(Full(p).c_str(), img.c_str()) == 0;
}

// A folder of the disc cache renamed, a few tries apart: an antivirus or the search indexer can hold a file a moment.
static bool MoveDir(const std::string& from, const std::string& to) {
    for (int i = 0; i < 10; i++) {
        if (MoveFileExA(from.c_str(), to.c_str(), 0)) return true;
        Sleep(100);
    }
    LogLine("[launcher] disc cache: couldn't rename %s to %s (Windows error %lu)", from.c_str(), to.c_str(), GetLastError());
    return false;
}

static const char kCantSwitch[] =
    "Nice Crash couldn't switch to this disc because another program is using its files. Close any File Explorer windows "
    "or programs open in the Nice Crash folder, then try again.";

// NICECRASH_TEST_SWAP_CUT=<1|2|3|4> (tools/tests/disc_try.py): the process ends right after that step of the swap, as a
// crash or a power cut would.
static void SwapCut(int step) {
    const char* e = getenv("NICECRASH_TEST_SWAP_CUT");
    if (e && atoi(e) == step) ExitProcess(9);
}

// DATA.try becomes DATA, its image being the one in use now; the old copy is put aside, then removed. swap.txt, written
// first, holds the new stamp and the old one, so RecoverSwap can finish or undo a swap cut off between its steps.
static bool PromoteTry(const std::string& dir, std::string& why) {
    const std::string data = dir + "\\DATA", old = dir + "\\DATA.old", tryDir = dir + kTryDir, stampFile = dir + "\\image.txt";
    const std::string journal = dir + kSwapJournal, stamp = ReadStamp(dir + kTryStamp);
    const std::string oldStamp = IsDir(data) ? ReadStamp(stampFile) : std::string();
    RemoveTree(old);
    if (!WriteStamp(journal, stamp + "\n" + oldStamp + "\n")) {  // both lines ended: see WholeJournal
        DeleteFileA(journal.c_str());
        why = kCantSwitch;
        return false;
    }
    DeleteFileA(stampFile.c_str());  // no stamp names DATA while it changes
    if (IsDir(data) && !MoveDir(data, old)) {
        if (!oldStamp.empty()) WriteStamp(stampFile, oldStamp);
        DeleteFileA(journal.c_str());
        why = kCantSwitch;
        return false;
    }
    SwapCut(1);
    if (!MoveDir(tryDir, data)) {
        if (!IsDir(old) || MoveDir(old, data)) {  // as it was (else swap.txt stays, for RecoverSwap)
            if (!oldStamp.empty()) WriteStamp(stampFile, oldStamp);
            DeleteFileA(journal.c_str());
        }
        why = kCantSwitch;
        return false;
    }
    SwapCut(2);
    if (!WriteStamp(stampFile, stamp)) {  // swap.txt stays: the next look writes the stamp (RecoverSwap)
        LogLine("[launcher] disc cache: couldn't write image.txt; the switch is finished at the next look");
        why = kCantSwitch;
        return false;
    }
    SwapCut(3);
    DeleteFileA((dir + kTryStamp).c_str());
    // swap.txt goes before the old copy: cut off while that is removed, the switch is whole already, and a half-removed
    // copy must not be put back in DATA by RecoverSwap. (What is left of it goes at the next run's first look.)
    DeleteFileA(journal.c_str());
    SwapCut(4);
    RemoveTree(old);
    LogLine("[launcher] disc cache: the copy of %s is the one in use now", stamp.substr(0, stamp.find('|')).c_str());
    return true;
}

// An old-format stamp (until v0.4): "<path>|<size>|<local date>".
static bool OldFormatStamp(const std::string& t) {
    const size_t bar = t.find('|');
    if (bar == 0 || bar == std::string::npos) return false;
    size_t i = bar + 1;
    if (i < t.size() && t[i] == '-') i++;
    const size_t digits = i;
    while (i < t.size() && isdigit((unsigned char)t[i])) i++;
    return i > digits && i < t.size() && t[i] == '|' && t.find('|', i + 1) == std::string::npos;
}

// swap.txt as PromoteTry writes it: "<new stamp>\n<old stamp, or nothing when there was no copy>\n". Written and
// flushed before anything moves, so one that isn't whole (zeros, or cut short anywhere: the power gone as it was
// written) means nothing moved yet. Each stamp must look whole too, as the undo writes the old one back.
static bool WholeJournal(const std::string& j, std::string& stamp, std::string& oldStamp) {
    if (j.empty() || j.back() != '\n' || j.find('\0') != std::string::npos) return false;
    const size_t nl = j.find('\n');
    if (nl == j.size() - 1) return false;  // no line between the stamps: cut after the first
    stamp = j.substr(0, nl);
    oldStamp = j.substr(nl + 1, j.size() - nl - 2);
    return stamp.find("|utc ") != std::string::npos && oldStamp.find('\n') == std::string::npos &&
           (oldStamp.empty() || oldStamp.find("|utc ") != std::string::npos || OldFormatStamp(oldStamp));
}

// A swap cut off between its steps (a crash, a power cut), found at the next look: finished when its image is still
// the one in use, else undone (the old copy back in DATA, the new one back in DATA.try). Left for the next look when a
// folder can't be renamed now; swap.txt goes only once no stamp can name a copy it doesn't hold.
static void RecoverSwap(const std::string& dir) {
    const std::string journal = dir + kSwapJournal, j = ReadStamp(journal);
    if (j.empty()) return;
    std::string stamp, oldStamp;
    if (!WholeJournal(j, stamp, oldStamp)) {  // nothing moved yet: left alone, said once
        static bool said = false;
        if (!said) LogLine("[launcher] disc cache: swap.txt isn't whole (%u bytes): left alone, nothing undone", (unsigned)j.size());
        said = true;
        return;
    }
    const std::string data = dir + "\\DATA", old = dir + "\\DATA.old", tryDir = dir + kTryDir, stampFile = dir + "\\image.txt";
    const std::string img = stamp.substr(0, stamp.find('|'));
    if (InUse(img)) {
        if (IsDir(tryDir)) {  // DATA not replaced yet
            if (IsDir(data) && !MoveDir(data, old)) return;
            if (!MoveDir(tryDir, data)) return;
        }
        if (!WriteStamp(stampFile, stamp)) return;
        DeleteFileA((dir + kTryStamp).c_str());
        DeleteFileA(journal.c_str());  // before the old copy goes, as in PromoteTry
        RemoveTree(old);
        LogLine("[launcher] disc cache: an interrupted switch to %s was finished", img.c_str());
        return;
    } else {
        if (!IsDir(tryDir) && IsDir(data) && !MoveDir(data, tryDir)) return;
        WriteStamp(dir + kTryStamp, stamp);
        if (!IsDir(data) && IsDir(old) && !MoveDir(old, data)) return;
        if (!oldStamp.empty() && IsDir(data)) {
            if (!WriteStamp(stampFile, oldStamp)) return;
        } else {
            DeleteFileA(stampFile.c_str());
        }
        LogLine("[launcher] disc cache: an interrupted switch to %s was undone", img.c_str());
    }
    DeleteFileA(journal.c_str());
}

static bool PrepareImage(const std::string& img, std::string& folder, std::string& id, std::string& why) {
    const std::string dir = DiscCacheDir(), data = dir + "\\DATA", stampFile = dir + "\\image.txt";
    const std::string tryDir = dir + kTryDir, tryStamp = dir + kTryStamp;
    long long size;
    const std::string stamp = ImageStamp(img, &size);
    if (!t_lookOnly) RecoverSwap(dir);
    const bool inUse = InUse(img);
    // A try left by an earlier run (the player went Back, or quit before Continue) is removed at the first look, for
    // its ~560 MB, unless it is the one in use (a switch to it not made yet) or the one being looked at now.
    static bool triesChecked = false;
    if (!triesChecked && !t_lookOnly) {
        triesChecked = true;
        const std::string t = StampedImage(tryStamp);
        if (IsDir(tryDir) && !InUse(t) && _stricmp(t.c_str(), img.c_str()) != 0) {
            LogLine("[launcher] disc cache: removed the unpacked try of %s, left by an earlier run", t.c_str());
            if (DeleteFileA(tryStamp.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND) RemoveTree(tryDir);
        }
        // The copy a switch put aside, its removal cut off (with no swap.txt, no switch can need it back).
        if (IsDir(dir + "\\DATA.old") && !IsFile(dir + kSwapJournal)) {
            LogLine("[launcher] disc cache: removed what was left of a copy replaced earlier");
            RemoveTree(dir + "\\DATA.old");
        }
    }
    bool gone, restamp;
    // Same image as the copy in use: already extracted.
    if (CopyOf(data, stampFile, img, stamp, size, &gone, &restamp)) {
        if (gone) LogLine("[launcher] disc image %s is gone: using the copy unpacked from it", img.c_str());
        else if (restamp && !t_lookOnly) WriteStamp(stampFile, stamp);
        folder = data;
        id = DumpGameId(data + "\\files");
        return true;
    }
    // Unpacked as a try already: used from there, or, now that it is the image in use (Continue), swapped in.
    if (CopyOf(tryDir, tryStamp, img, stamp, size, &gone, &restamp)) {
        const bool swap = inUse && !t_lookOnly;
        if (restamp && !t_lookOnly) WriteStamp(tryStamp, stamp);
        if (swap && !PromoteTry(dir, why)) return false;
        folder = swap ? data : tryDir;
        id = DumpGameId(folder + "\\files");
        return true;
    }
    if (size < 0) {  // dtk would only say "Failed: /<the path without its drive> not found"
        why = "The disc image isn't there any more: it was moved or deleted, or its drive isn't plugged in. Choose it "
              "again.";
        return false;
    }
    if (t_lookOnly) {
        why = "not unpacked yet; a report only looks";
        return false;
    }
    CreateDirectoryA(dir.c_str(), nullptr);
    bool dropData = false;
    // The copy in DATA can make way when there's no room for two only if losing it costs nothing: it isn't the copy in
    // use, or the image it came from is there, unchanged, to unpack it again. Else (that image gone, changed or broken:
    // the image in use unpacked again is one) it is all the game has.
    const std::string dataImg = StampedImage(stampFile);
    bool dataCanGo = dataImg.empty() || !InUse(dataImg);
    if (!dataCanGo) {
        long long dataSize;
        const std::string now = ImageStamp(dataImg, &dataSize);
        bool dataGone, dataRestamp;
        dataCanGo = CopyOf(data, stampFile, dataImg, now, dataSize, &dataGone, &dataRestamp) && !dataGone;
    }
    // Into DATA.try, emptied first (stopped half-way, its old stamp must not make a part-filled folder count); the copy
    // in DATA only when there is no room beside it.
    auto makeRoom = [&]() {
        if (!RoomToUnpack(dir, dataCanGo, &dropData, why)) return false;
        // A stale name must never be attached to a different image's files.
        if (!DeleteFileA(tryStamp.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND &&
            GetLastError() != ERROR_PATH_NOT_FOUND) {
            why = kCantSwitch;
            return false;
        }
        RemoveTree(tryDir);
        if (dropData) {
            LogLine("[launcher] disc cache: no room for two copies; the one of %s is removed first",
                    ReadStamp(stampFile).substr(0, ReadStamp(stampFile).find('|')).c_str());
            DeleteFileA(stampFile.c_str());
            RemoveTree(data);
        }
        CreateDirectoryA(tryDir.c_str(), nullptr);
        return true;
    };
    // Unpacked: the try's stamp, and the image in use swapped in at once.
    auto unpacked = [&]() {
        // The stamp read back before the switch reads it: a stale or unwritten one must never name these files.
        if (!WriteStamp(tryStamp, stamp) || ReadStamp(tryStamp) != stamp) {
            LogLine("[launcher] disc cache: couldn't write try.txt; the unpacked copy is removed");
            DeleteFileA(tryStamp.c_str());
            RemoveTree(tryDir);
            why = kCantSwitch;
            return false;
        }
        if (inUse && !PromoteTry(dir, why)) return false;
        folder = inUse ? data : tryDir;
        return true;
    };
    std::string nkId;
    if (IsNKitImage(img, nkId) == 1) {
        id = nkId;
        if (!SupportedGameId(id)) {
            why = id.substr(0, 3) == "REX" ? "This version of Excite Truck isn't supported." : "This isn't Excite Truck.";
            return false;
        }
        if (!makeRoom()) return false;
        if (!ExtractNKit(img, tryDir, why)) {
            if (FilledUp(dir)) why = NoRoomWhy(dir);
            RemoveTree(tryDir);
            return false;
        }
        return unpacked();
    }
    if (DtkExe().empty()) {
        why = HasNKitName(img) ? kNKitConvert
                               : "The disc reader (tools\\dtk\\dtk.exe) is missing: unzip the whole download again, or "
                                 "check your antivirus's quarantine.";  // one line under the disc's name
        return false;
    }
    std::string probe = dir + "\\probe";
    RemoveTree(probe);
    CreateDirectoryA(probe.c_str(), nullptr);
    DtkRun run = Dtk("vfs cp --no-decompress -q \"" + img + ":sys/boot.bin\" \"" + probe + "\\boot.bin\"", img);
    if (run.code != 0) {
        const std::string trouble = DtkTrouble(run);  // the reader couldn't run: not the image's fault
        why = !trouble.empty()   ? trouble
              : HasNKitName(img) ? std::string(kNKitConvert)
                                 : "This file couldn't be read as a Wii disc image. " + OneLine(run.out, 200);
        return false;
    }
    char b[7] = {};
    if (FILE* f = fopen((probe + "\\boot.bin").c_str(), "rb")) {
        fread(b, 1, 6, f);
        fclose(f);
    }
    id = b;
    RemoveTree(probe);
    if (!SupportedGameId(id)) {
        why = id.substr(0, 3) == "REX" ? "This version of Excite Truck isn't supported." : "This isn't Excite Truck.";
        return false;
    }
    if (!makeRoom()) return false;
    run = Dtk("vfs cp --no-decompress -q \"" + img + ":sys\" \"" + tryDir + "\\sys\"", img);  // dtk creates sys and files
    if (run.code == 0) run = Dtk("vfs cp --no-decompress -q \"" + img + ":files\" \"" + tryDir + "\\files\"", img);
    if (run.code != 0) {
        const std::string trouble = DtkTrouble(run);
        why = !trouble.empty()   ? trouble
              : FilledUp(dir)    ? NoRoomWhy(dir)
              : HasNKitName(img) ? std::string(kNKitConvert)
                                 // dtk's own words (a file and "incomplete frame") go to the log, with LogRefusal
                                 : "Reading the disc image stopped partway: the file is damaged or wasn't copied "
                                   "completely. Copy it again from your dump.";
        RemoveTree(tryDir);
        return false;
    }
    // dtk (1.8.3) writes the three vc.cfg empty, though the disc has 5, 6 and 6 bytes in them (`dtk vfs ls` shows
    // the sizes; copying one alone is empty too). Nothing reads them. Log every empty file (the player sees
    // nothing), so a resource that matters one day doesn't go missing silently.
    {
        std::vector<std::string> stack{tryDir};
        while (!stack.empty()) {
            std::string d = stack.back();
            stack.pop_back();
            WIN32_FIND_DATAA fd;
            HANDLE h = FindFirstFileA((d + "\\*").c_str(), &fd);
            if (h == INVALID_HANDLE_VALUE) continue;
            do {
                std::string n = fd.cFileName;
                if (n == "." || n == "..") continue;
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) stack.push_back(d + "\\" + n);
                else if (!fd.nFileSizeLow && !fd.nFileSizeHigh) {
                    if (!_stricmp(n.c_str(), "vc.cfg"))
                        LogLine("[launcher] disc image: %s\\%s is empty here, but the disc has a few bytes in it: the unpacking tool "
                                "drops them. The game never reads this file.",
                                d.c_str(), n.c_str());
                    else
                        LogLine("[launcher] disc image: %s\\%s is empty after unpacking. It may be empty on the disc too, or the "
                                "unpacking tool dropped what it had.",
                                d.c_str(), n.c_str());
                }
            } while (FindNextFileA(h, &fd));
            FindClose(h);
        }
    }
    return unpacked();
}

DumpInfo InspectDump(const std::string& path, bool measure) {
    if (IsDiscImage(path)) {
        DumpInfo d;
        d.path = Full(path);
        std::string folder, id;
        if (!PrepareImage(d.path, folder, id, d.why)) {
            d.gameId = id;
            // A readable disc of another region or game: "not supported", not "broken". Excite Truck itself whose
            // files couldn't be unpacked (a cut-off image, no room) is "can't read", with that reason: before, it
            // went on to the retail check and was called "not a retail disc".
            d.found = !id.empty() && !SupportedGameId(id);
            return d;
        }
        DumpInfo e = InspectDump(folder, false);
        e.path = d.path;  // shown and remembered as the image
        if (measure && FileSize64(d.path) >= 0) e.bytes = FileSize64(d.path);  // (the image may be gone: see above)
        return e;
    }
    DumpInfo d;
    d.path = Full(path);
    if (!LocateDump(d.path, d.files, d.dol, d.why)) {
        // A folder holding a disc image, not an extracted disc: the image (the launcher's Folder... button and a drop
        // map it first, to read it on the worker thread; this covers --setup and a folder remembered in settings).
        const std::string img = ImageInFolder(d.path);
        if (!img.empty()) return InspectDump(img, measure);
        if (IsFile(d.path)) {  // a file that isn't one of the disc images IsDiscImage knows
            std::string ext = d.path.substr(std::min(d.path.size(), d.path.find_last_of('.')));
            for (char& c : ext) c = (char)tolower((unsigned char)c);
            d.why = ext == ".zip" || ext == ".7z" || ext == ".rar"
                        ? "This is a compressed file: extract it first, then choose the .iso or .rvz inside."
                        : "This isn't a Wii disc image. Choose an .iso, .rvz, .wbfs and so on, or a folder with sys and files.";
        } else if (!IsDir(d.path)) d.why = "The folder isn't there any more: " + d.path;
        else if (d.why.find("no tocres.res") != std::string::npos)
            d.why = "This folder isn't a disc dump. Pick your disc image (.iso, .rvz) or Dolphin's extracted folder.";
        return d;
    }
    // Show the dump by its root: <root>\DATA\files (whole disc), <root>\files, or a files folder picked directly.
    {
        std::string root = Full(d.files + "\\..");
        size_t slash = root.find_last_of('\\');
        std::string base = slash == std::string::npos ? root : root.substr(slash + 1);
        if (!_stricmp(base.c_str(), "DATA") && slash != std::string::npos && slash > 2) root = root.substr(0, slash);
        d.path = root;
    }
    d.gameId = DumpGameId(d.files);
    DumpCheck c = CheckDump(d.files, d.dol);
    d.sha1 = c.sha1;
    if (c.sha1.empty()) {
        d.why = "main.dol is missing (sys\\main.dol). Dump or extract your disc again.";
        return d;
    }
    d.found = true;
    d.verified = c.verified;
    if (c.verified) d.gameId = c.id;  // Use the verified main.dol region even if boot.bin is missing or disagrees.
    if (!d.verified)
        d.why = "This disc doesn't match a retail Excite Truck disc (USA, Europe or Japan), so Nice Crash can't "
                "run it. A damaged or modified dump looks like this: dump or extract it again.";
    if (measure) {
        std::string root = Full(d.files + "\\..");
        d.bytes = DirSize(root);
    }
    return d;
}

static std::string DateText(int y, int mo, int d, int h, int mi) {
    char b[64];
    static const char* mon[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    snprintf(b, sizeof b, "%d %s %d, %02d:%02d", d, mon[(mo + 11) % 12], y, h, mi);
    return b;
}
// make_package.py writes the packager's wall clock. Validate the calendar without a time-zone conversion.
static bool PackageDate(const char* line, std::string& result) {
    int y, mo, d, h, mi;
    if (sscanf(line, "built=%4d-%2d-%2d %2d:%2d", &y, &mo, &d, &h, &mi) != 5) return false;
    char canonical[32];
    snprintf(canonical, sizeof canonical, "built=%04d-%02d-%02d %02d:%02d", y, mo, d, h, mi);
    const size_t n = strcspn(line, "\r\n");
    if (n != strlen(canonical) || strncmp(line, canonical, n) != 0) return false;
    SYSTEMTIME stamp = {};
    stamp.wYear = (WORD)y;
    stamp.wMonth = (WORD)mo;
    stamp.wDay = (WORD)d;
    stamp.wHour = (WORD)h;
    stamp.wMinute = (WORD)mi;
    FILETIME unused;
    if (y < 1601 || !SystemTimeToFileTime(&stamp, &unused)) return false;
    result = DateText(y, mo, d, h, mi);
    return true;
}
static std::string FileDate(const std::string& p) {
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExA(p.c_str(), GetFileExInfoStandard, &a)) return "";
    FILETIME lt;
    SYSTEMTIME st;
    FileTimeToLocalFileTime(&a.ftLastWriteTime, &lt);
    FileTimeToSystemTime(&lt, &st);
    return DateText(st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
}

State Refresh() {
    State s;
    std::string path = Settings_Get("launcher.dump_path");
    portcfg::Values v;
    bool haveIni = portcfg::Read(portcfg::DumpIniPath(), v);
    if (path.empty() && haveIni && !v["disc"].empty()) path = Full(v["disc"] + "\\..");
    if (!path.empty()) {
        s.haveDump = true;
        s.dump = InspectDump(path, false);
        s.imported = haveIni && s.dump.found && _stricmp(Full(v["disc"]).c_str(), Full(s.dump.files).c_str()) == 0 &&
                     v["verified"] == "1";
    }
    s.built = IsFile(GameExe());
    if (s.built) s.builtWhen = FileDate(GameExe());
    std::string root = RepoRoot();
    if (!root.empty()) {
        FILE* f = fopen((root + "\\tools\\gametrial\\decomp_ref.txt").c_str(), "r");
        if (f) {
            char b[128] = {};
            if (fgets(b, sizeof b, f)) s.decompRef = std::string(b).substr(0, 7);
            fclose(f);
        }
    } else if (FILE* f = fopen((ExeDir() + "build_info.txt").c_str(), "r")) {  // make_package.py --prebuilt
        char b[256];
        while (fgets(b, sizeof b, f)) {
            if (!strncmp(b, "decomp=", 7)) s.decompRef = std::string(b + 7).substr(0, 7);
            // When the package was made (its maker's clock), not the game file's time: an update that copies the
            // files over gives them the time of the copy.
            else if (s.built) PackageDate(b, s.builtWhen);
        }
        fclose(f);
    }
    s.prebuilt = s.built && root.empty();
    return s;
}

bool Prebuilt() { return RepoRoot().empty() && IsFile(GameExe()); }

// ---------------------------------------------------------------- disc search

static CRITICAL_SECTION s_lock;
static struct LockInit { LockInit() { InitializeCriticalSection(&s_lock); } } s_lockInit;
struct Lk {
    Lk() { EnterCriticalSection(&s_lock); }
    ~Lk() { LeaveCriticalSection(&s_lock); }
};

static bool s_scanRunning = false;
static std::vector<Candidate> s_cands;
static std::wstring s_scanSummary;

bool LooksLikeDump(const std::string& dir) {
    return IsFile(dir + "\\sys\\main.dol") || IsFile(dir + "\\DATA\\sys\\main.dol") || IsFile(dir + "\\files\\tocres.res") ||
           IsFile(dir + "\\DATA\\files\\tocres.res");
}

// A file name like a copy of Excite Truck: both words, or one of its game IDs (REXE01 and so on).
static bool NamedLikeTheGame(const std::string& name) {
    std::string l = name;
    for (char& c : l) c = (char)tolower((unsigned char)c);
    return (l.find("excite") != std::string::npos && l.find("truck") != std::string::npos) || l.find("rexe") != std::string::npos ||
           l.find("rexp") != std::string::npos || l.find("rexj") != std::string::npos;
}

// A folder the player chose that holds a disc image rather than an extracted disc: that image. With several, the USA
// one named like Excite Truck, else the first named like it; else "". Windows' folder window shows no files, so a
// player who keeps "Excite Truck (USA).rvz" in a folder easily picks the folder.
std::string ImageInFolder(const std::string& dir) {
    if (!IsDir(dir) || LooksLikeDump(dir)) return "";
    std::vector<std::string> images;
    std::string named, usa;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(LongW(W(dir) + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return "";
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        const std::string leaf = A(fd.cFileName);
        std::string p = dir + "\\" + leaf;
        if (!IsDiscImage(p)) continue;
        images.push_back(p);
        if (!NamedLikeTheGame(leaf)) continue;
        if (named.empty()) named = p;
        std::string l = leaf;
        for (char& c : l) c = (char)tolower((unsigned char)c);
        if (usa.empty() && (l.find("usa") != std::string::npos || l.find("rexe") != std::string::npos)) usa = p;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return images.size() == 1 ? images[0] : !usa.empty() ? usa : named;
}

static void FindDumps(const std::string& dir, int depth, std::vector<std::string>& out) {
    if (depth < 0 || out.size() > 20) return;
    if (LooksLikeDump(dir)) {
        out.push_back(dir);
        return;
    }
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((dir + "\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
            continue;
        if (fd.cFileName[0] == '.' || fd.cFileName[0] == '$') continue;
        if (!_stricmp(fd.cFileName, "node_modules") || !_stricmp(fd.cFileName, "AppData")) continue;
        FindDumps(dir + "\\" + fd.cFileName, depth - 1, out);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

// One log line for every disc or folder the launcher turns down: what the player was shown, the file's size and the
// disc reader's exit code and output. Without it a player's Copy report couldn't say why (2026-12-24). The same line
// twice in a row (the search runs again) is written once.
static void LogRefusal(const std::string& path, const std::string& why) {
    static SRWLOCK lock = SRWLOCK_INIT;
    static std::string last;
    const long long size = FileSize64(path);
    char sz[64];
    if (IsDir(path)) snprintf(sz, sizeof sz, "a folder");
    else if (size < 0) snprintf(sz, sizeof sz, "not found");
    else snprintf(sz, sizeof sz, "%lld bytes", size);
    const std::string line = "[launcher] disc: " + path + " refused: " + why + " (" + sz +
                             (t_dtkNote.empty() ? "" : "; " + t_dtkNote) + ")";
    AcquireSRWLockExclusive(&lock);
    const bool again = line == last;
    last = line;
    ReleaseSRWLockExclusive(&lock);
    if (!again) LogLine("%s", line.c_str());
}

Candidate JudgeDump(const std::string& path) {
    Candidate c;
    t_dtkNote.clear();
    c.info = InspectDump(path, true);
    // What was read: a folder holding one image is judged as that image.
    const std::string& seen = c.info.path.empty() ? path : c.info.path;
    c.file = IsFile(seen);
    std::string id = c.info.gameId;
    if (c.info.verified) {
        c.kind = 0;
        c.title = L"Wii disc, " + W(RegionName(id)) + L" (" + W(id) + L")";
    } else if (c.info.found) {
        c.kind = 1;
        c.title = id.empty() ? L"Wii disc (unknown game)"
                             : id.substr(0, 4) == "REXP" ? L"Wii disc, Europe (" + W(id) + L")"
                             : id.substr(0, 4) == "REXJ" ? L"Wii disc, Japan (" + W(id) + L")"
                                                         : L"Wii disc (" + W(id) + L")";
        c.why = SupportedGameId(id) ? L"This disc's main.dol doesn't match the retail one. Dump or extract it again."
                                    : L"This isn't a retail Excite Truck disc (USA, Europe or Japan).";
    } else {
        c.kind = 2;
        c.title = SupportedGameId(id) ? L"Wii disc, " + W(RegionName(id)) + L" (" + W(id) + L")"
                  : IsDiscImage(seen)  ? L"Disc image"
                  : c.file             ? L"Not a disc image"  // a .zip, a .txt...
                                       : L"Disc folder";
        c.why = W(c.info.why);
    }
    if (c.kind != 0) LogRefusal(path, A(c.why));
    return c;
}

// Batocera keeps the player's Wii games in /userdata/roms/wii, which Wine shows as this folder (NICECRASH_WII_DIR:
// another one, for tests). The disc image there named like Excite Truck is offered with no file window, so a
// controller is enough. One only: checking an image unpacks it.
std::string WiiDir() {
    const char* e = getenv("NICECRASH_WII_DIR");
    std::string d = e && *e ? e : "Z:\\userdata\\roms\\wii";
    return IsDir(d) ? d : "";
}

static void FindBatoceraImage(const std::string& dir, std::vector<std::string>& out) {
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((dir + "\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        std::string name = fd.cFileName;
        for (char& c : name) c = (char)tolower((unsigned char)c);
        if (name.find("excite") == std::string::npos || name.find("truck") == std::string::npos) continue;
        std::string p = dir + "\\" + fd.cFileName;
        if (!IsDiscImage(p)) continue;
        out.push_back(p);
        break;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

// Disc images named like Excite Truck (NamedLikeTheGame) in dir, depth folders down: listed, not read (reading one
// unpacks it, so that waits until the player chooses it).
static void FindImages(const std::string& dir, int depth, std::vector<std::string>& out) {
    if (depth < 0 || out.size() >= 8) return;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((dir + "\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == '.' || fd.cFileName[0] == '$') continue;
        const std::string p = dir + "\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || !_stricmp(fd.cFileName, "node_modules") ||
                !_stricmp(fd.cFileName, "AppData"))
                continue;
            FindImages(p, depth - 1, out);
        } else if (IsDiscImage(p) && NamedLikeTheGame(fd.cFileName) && out.size() < 8) {
            out.push_back(p);
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

static DWORD WINAPI ScanThread(void*) {
    std::vector<std::string> roots, found, images;
    const char* home = getenv("USERPROFILE");
    if (home) {
        for (const char* sub : {"Downloads", "Desktop", "Documents"}) roots.push_back(std::string(home) + "\\" + sub);
        roots.push_back(std::string(home) + "\\OneDrive\\Desktop");
        roots.push_back(std::string(home) + "\\OneDrive\\Documents");
    }
    std::string last = Settings_Get("launcher.dump_path");
    portcfg::Values v;
    if (last.empty() && portcfg::Read(portcfg::DumpIniPath(), v) && !v["disc"].empty()) last = Full(v["disc"] + "\\..");
    if (!last.empty()) {
        if (Full(last).size() > 3) FindDumps(Full(last), 0, found);
        FindDumps(Full(last + "\\.."), 1, found);
        // Disc images there too: a player's ROM folder holds the image beside other folders (2026-12-24: the search
        // showed only an "Excite Truck System Files" folder, INCOMPLETE, with the .iso beside it unlisted).
        if (IsDiscImage(last) && IsFile(last)) images.push_back(last);  // the one in use, whatever its name
        if (IsDir(last)) FindImages(Full(last), 0, images);
        FindImages(Full(last + "\\.."), 1, images);
    }
    for (auto& r : roots)
        if (IsDir(r)) FindDumps(r, 3, found);
    for (auto& r : roots)
        if (IsDir(r)) FindImages(r, 3, images);
    for (size_t i = 0, n = found.size(); i < n; i++) FindImages(Full(found[i] + "\\.."), 0, images);  // beside a dump
    std::string wii = WiiDir();
    if (!wii.empty()) {
        FindDumps(wii, 1, found);
        FindBatoceraImage(wii, found);
    }
    // A whole-disc extraction (DATA\files) can also show up as its DATA folder; keep the outermost.
    std::vector<std::string> uniq;
    for (auto& f : found) {
        std::string ff = Full(f);
        bool dup = false;
        for (auto& u : uniq)
            if (!_stricmp(u.c_str(), ff.c_str()) ||
                (ff.size() > u.size() && !_strnicmp(ff.c_str(), u.c_str(), u.size()) && ff[u.size()] == '\\'))
                dup = true;
        if (!dup) uniq.push_back(ff);
    }
    std::vector<Candidate> cands;
    for (auto& u : uniq) {
        Candidate c = JudgeDump(u);  // normalises the path to the dump's root, so check for repeats again
        bool dup = false;
        for (auto& e : cands) dup |= !_stricmp(e.info.path.c_str(), c.info.path.c_str());
        if (!dup) cands.push_back(c);
    }
    for (auto& img : images) {
        const std::string fi = Full(img);
        bool dup = false;
        for (auto& e : cands) dup |= !_stricmp(e.info.path.c_str(), fi.c_str());  // read already (Batocera's), or twice
        if (dup) continue;
        if (!last.empty() && !_stricmp(Full(last).c_str(), fi.c_str())) {  // the one in use: read before, its copy answers
            cands.push_back(JudgeDump(fi));
            continue;
        }
        Candidate c;
        c.kind = 3;
        c.info.path = fi;
        c.info.bytes = FileSize64(fi);
        c.title = L"Disc image, not read yet";
        c.why = L"Choose it to check it. The first time, its files are unpacked: usually under a minute.";
        cands.push_back(c);
    }
    // Ready first, then the images to check, then the ones that can't be used.
    auto rank = [](int kind) { return kind == 0 ? 0 : kind == 3 ? 1 : kind == 1 ? 2 : 3; };
    std::stable_sort(cands.begin(), cands.end(),
                     [&](const Candidate& a, const Candidate& b) { return rank(a.kind) < rank(b.kind); });
    wchar_t sum[128];
    swprintf(sum, 128, L"Searched Downloads, Desktop, Documents%ls · %d found", wii.empty() ? L"" : L", Wii games",
             (int)cands.size());
    Lk lk;
    s_cands = cands;
    s_scanSummary = sum;
    s_scanRunning = false;
    return 0;
}

static std::wstring WorkerError(DWORD code) {
    wchar_t msg[512];
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0,
                             msg, 512, nullptr);
    while (n && (msg[n - 1] == L'\r' || msg[n - 1] == L'\n')) --n;
    return n ? std::wstring(msg, n) : std::to_wstring(code);
}

void StartDiscScan() {
    {
        Lk lk;
        if (s_scanRunning) return;
        s_scanRunning = true;
        s_scanSummary = L"Searching Downloads, Desktop, Documents…";
    }
    HANDLE t = CreateThread(nullptr, 0, ScanThread, nullptr, 0, nullptr);
    if (t) {
        CloseHandle(t);
    } else {
        auto why = WorkerError(GetLastError());
        Lk lk;
        s_scanSummary = why;
        s_scanRunning = false;
    }
}
bool DiscScanRunning() { Lk lk; return s_scanRunning; }
std::vector<Candidate> DiscScanResults() { Lk lk; return s_cands; }
std::wstring DiscScanSummary() { Lk lk; return s_scanSummary; }

// ---------------------------------------------------------------- child processes

static HANDLE s_job = nullptr;          // the checklist's current child (killed on cancel)
static volatile LONG s_cancel = 0;

static std::wstring Quote(const std::wstring& a) {
    if (a.find_first_of(L" \t\"") == std::wstring::npos && !a.empty()) return a;
    std::wstring r = L"\"";
    for (wchar_t c : a) {
        if (c == L'"') r += L'\\';
        r += c;
    }
    return r + L"\"";
}

static std::string FindOnPath(const char* exe) {
    char b[MAX_PATH];
    DWORD n = SearchPathA(nullptr, exe, nullptr, MAX_PATH, b, nullptr);
    return n && n < MAX_PATH ? std::string(b) : "";
}

static std::wstring EnvBlock(const std::vector<std::pair<std::string, std::string>>& set) {
    std::vector<std::wstring> vars;
    wchar_t* env = GetEnvironmentStringsW();
    for (wchar_t* p = env; *p; p += wcslen(p) + 1) vars.push_back(p);
    FreeEnvironmentStringsW(env);
    for (auto& kv : set) {
        std::wstring k = W(kv.first) + L"=";
        vars.erase(std::remove_if(vars.begin(), vars.end(),
                                  [&](const std::wstring& v) { return !_wcsnicmp(v.c_str(), k.c_str(), k.size()); }),
                   vars.end());
        if (!kv.second.empty()) vars.push_back(k + W(kv.second));
    }
    std::sort(vars.begin(), vars.end(), [](const std::wstring& a, const std::wstring& b) {
        return _wcsicmp(a.c_str(), b.c_str()) < 0;
    });
    std::wstring block;
    for (auto& v : vars) { block += v; block += L'\0'; }
    block += L'\0';
    return block;
}

// Runs a command, feeding each output line to onLine. Returns the exit code, or -1 if it couldn't start.
template <class F>
static int RunCapture(const std::wstring& cmd, const std::string& cwd,
                      const std::vector<std::pair<std::string, std::string>>& env, F onLine) {
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE rd, wr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return -1;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileA("NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul;
    si.hStdOutput = wr;
    si.hStdError = wr;
    PROCESS_INFORMATION pi{};
    std::wstring c = cmd, envb = EnvBlock(env), wcwd = W(cwd);
    HANDLE job = CreateJobObjectA(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li);
    BOOL ok = StartProcess(nullptr, &c[0], CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED,
                           (void*)envb.c_str(), wcwd.empty() ? nullptr : wcwd.c_str(), si, &pi);
    CloseHandle(wr);
    CloseHandle(nul);
    if (!ok) {
        CloseHandle(rd);
        CloseHandle(job);
        return -1;
    }
    AssignProcessToJobObject(job, pi.hProcess);
    {
        Lk lk;
        s_job = job;
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    std::string buf;
    char tmp[4096];
    DWORD n;
    while (ReadFile(rd, tmp, sizeof tmp, &n, nullptr) && n) {
        buf.append(tmp, n);
        size_t nl;
        while ((nl = buf.find_first_of("\r\n")) != std::string::npos) {
            std::string line = buf.substr(0, nl);
            buf.erase(0, nl + 1);
            if (!line.empty()) onLine(line);
        }
    }
    if (!buf.empty()) onLine(buf);
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    {
        Lk lk;
        s_job = nullptr;
    }
    CloseHandle(job);
    return (int)code;
}

// ---------------------------------------------------------------- checklist

static Checklist s_check;

// The build's zig and Python. A tester package ships both under tools\ next to the launcher (tools\zig\zig.exe,
// tools\python\python.exe, docs/TESTER_PACKAGE.md); a source checkout uses the developer's own. A bare "python.exe"
// on PATH can be Windows' Microsoft Store stub, which only opens the Store: it must answer a version probe.
struct BuildTools {
    std::string python, zig;
    bool bundled = false;
};
static bool PythonWorks(const std::string& py) {
    std::string out;
    int code = RunCapture(Quote(W(py)) + L" -I -c \"import sys; print('py', *sys.version_info[:2])\"", ExeDir(), {},
                          [&](const std::string& l) { out += l; });
    int maj = 0, min = 0;
    return code == 0 && sscanf(out.c_str(), "py %d %d", &maj, &min) == 2 && (maj > 3 || (maj == 3 && min >= 11));
}
static BuildTools FindBuildTools() {
    BuildTools t;
    std::string bpy = ExeDir() + "tools\\python\\python.exe", bzig = ExeDir() + "tools\\zig\\zig.exe";
    if (IsFile(bpy) && IsFile(bzig)) {
        t.python = bpy;
        t.zig = bzig;
        t.bundled = true;
        return t;
    }
    t.python = IsFile(bpy) ? bpy : FindOnPath("python.exe");
    if (!t.python.empty() && !PythonWorks(t.python)) t.python.clear();
    t.zig = IsFile(bzig) ? bzig : getenv("ZIG") ? getenv("ZIG") : FindOnPath("zig.exe");
    if (t.zig.empty()) {  // trial.py also finds a winget zig; it reports its own error if that fails too
        const char* la = getenv("LOCALAPPDATA");
        if (la && IsDir(std::string(la) + "\\Microsoft\\WinGet\\Packages")) t.zig = "(winget)";
    }
    return t;
}

static void SetStep(int i, StepState st, const std::wstring& detail = L"\x01", float progress = -2) {
    Lk lk;
    Step& s = s_check.steps[i];
    if (st == ACTIVE && s.state != ACTIVE) s.t0 = Now();
    if ((st == DONE || st == FAILED || st == SKIPPED) && s.state == ACTIVE) s.t1 = Now();
    if ((st == DONE || st == SKIPPED) && s.state == PENDING) s.t0 = s.t1 = Now();
    s.state = st;
    if (detail != L"\x01") s.detail = detail;
    if (progress != -2) s.progress = progress;
}
static void AddLog(const std::string& line) {
    Lk lk;
    s_check.log.push_back(line);
    if (s_check.log.size() > 400) s_check.log.erase(s_check.log.begin(), s_check.log.begin() + 100);
}
static void Fail(int i, const std::wstring& why) {
    SetStep(i, FAILED, why);
    LogLine("[launcher] %s: %s", A(s_check.steps[i].title).c_str(), A(why).c_str());
    std::vector<std::string> tail;
    {
        Lk lk;
        s_check.failed = true;
        for (size_t k = s_check.log.size(); k-- && tail.size() < 30;)
            if (s_check.log[k].rfind("progress ", 0) != 0) tail.insert(tail.begin(), s_check.log[k]);
    }
    // What led up to it (the tool's own messages): the player's report carries the log file, not the screen.
    for (const std::string& l : tail) LogLine("    %s", l.c_str());
}

struct CheckArgs {
    std::string dump;
    bool rebuild;
};

static bool Cancelled(int step) {
    if (!s_cancel) return false;
    SetStep(step, FAILED, L"Cancelled. Your current game stays as it is.");
    return true;
}

// The one end of every checklist, under the lock CancelChecklist takes: a cancel that came after the last step's test
// (the worker still finishing) is a cancel too. Cancelled = failed, so the screen says Cancelled with Try again (not
// All set with PLAY) and --setup exits 1. ready: the step that says "Press PLAY", set only when nothing failed.
static void FinishChecklist(int ready = -1) {
    Lk lk;
    s_check.running = false;
    s_check.cancelled = s_cancel != 0;
    if (s_check.cancelled) s_check.failed = true;
    if (ready >= 0 && !s_check.failed) SetStep(ready, DONE, L"Press PLAY to start.");
    // The first run's screen refreshes the game's state once finished, failed or not; for Enhance, finished means
    // the enhanced files are ready.
    s_check.finished = s_check.kind == 0 || !s_check.failed;
}

static DWORD WINAPI CheckThread(void* p) {
    CheckArgs args = *(CheckArgs*)p;
    delete (CheckArgs*)p;
    enum { FIND, VERIFY, TOOLS, SOURCE, INDEX, BUILD, SHADERS, READY };
    std::string root = RepoRoot();
    bool haveGame = IsFile(GameExe());
    // A ready-made download (no source here) never builds: "Check again" re-verifies and re-indexes the disc.
    bool prebuilt = haveGame && root.empty();
    // A ready-made download whose game file is gone (an antivirus may have taken it) can't build one either: no
    // source, no compiler. The disc is still checked and indexed; the build step says what is missing.
    const bool gone = !haveGame && root.empty();
    bool needBuild = (args.rebuild && !prebuilt) || !haveGame;
    const wchar_t* notNeeded = prebuilt || gone ? L"Not needed: this download comes with the game ready-made"
                                                : L"Not needed: the game is already built";

    // 1. Find the dump.
    SetStep(FIND, ACTIVE);
    AddLog("[launcher] looking at " + args.dump);
    t_dtkNote.clear();
    DumpInfo d = InspectDump(args.dump, true);
    if (!d.found) {
        LogRefusal(args.dump, d.why);
        Fail(FIND, W(d.why));
        goto out;
    }
    SetStep(FIND, DONE, W(d.path) + (IsDiscImage(d.path) ? L" (disc image, " : L" (extracted folder, ") +
                            FormatBytes(d.bytes) + L")");
    if (Cancelled(VERIFY)) goto out;

    // 2. Check it's a retail disc (USA, Europe or Japan).
    SetStep(VERIFY, ACTIVE);
    AddLog("[launcher] main.dol sha1 " + d.sha1);
    if (!d.verified) {
        LogRefusal(args.dump, "main.dol doesn't match a retail disc (sha1 " + d.sha1 + ", id " + d.gameId + ")");
        Fail(VERIFY, L"This disc doesn't match a retail Excite Truck disc, so Nice Crash can't run it.");
        goto out;
    }
    SetStep(VERIFY, DONE, L"main.dol SHA-1 matches " + W(d.gameId.empty() ? std::string("REXE01") : d.gameId) + L" " +
                              W(ShortHash(d.sha1)));
    if (Cancelled(TOOLS)) goto out;

    // 3. Build tools. A player install will unpack the bundled zig and Python here (handoff Q14); a source
    // checkout uses the developer's own.
    if (!needBuild || gone) {
        SetStep(TOOLS, SKIPPED, notNeeded);
    } else {
        SetStep(TOOLS, ACTIVE);
        // Space check before anything big starts (design 9): a build takes about 1 GB (objects, zig cache, exe).
        {
            const long long need = 1536LL << 20;
            long long free = FreeBytes(root.empty() ? ExeDir() : root);
            if (free >= 0 && free < need) {
                Fail(TOOLS, L"Building needs about " + FormatBytes(need) + L" free on this drive; there's " +
                                FormatBytes(free) + L". Free some space, then try again.");
                goto out;
            }
        }
        BuildTools t = FindBuildTools();
        if (t.python.empty() || t.zig.empty()) {
            Fail(TOOLS, t.python.empty()
                            ? L"Python wasn't found. The Nice Crash download has it in tools\\python; download it again."
                            : L"zig wasn't found. The Nice Crash download has it in tools\\zig; download it again.");
            goto out;
        }
        SetStep(TOOLS, DONE, t.bundled ? L"Using the bundled zig and Python"
                                       : L"Using zig and Python already on this PC (developer setup)");
    }
    if (Cancelled(SOURCE)) goto out;

    // 4. Source (with no source here, needBuild means gone).
    if (!needBuild || gone) {
        SetStep(SOURCE, SKIPPED, notNeeded);
    } else {
        State st = Refresh();
        SetStep(SOURCE, DONE,
                (IsDir(root + "\\.git") ? L"Using this PC's checkout" : L"Using the source in this download") +
                    (st.decompRef.empty() ? L"" : L" · decomp " + W(st.decompRef)));
    }
    if (Cancelled(INDEX)) goto out;

    // 5. Index the game files with the importer (writes dump.ini and sets.tsv).
    {
        SetStep(INDEX, ACTIVE, L"Reading every resource set and checking its CRCs", -1);
        // A disc image that isn't the one in use yet (--setup, or a game launcher's prepare step, given another image)
        // was unpacked as a try, into DATA.try. It becomes the one in use here, before the importer writes where its
        // files are into dump.ini: switched in later, they would have moved from there.
        if (IsDiscImage(d.path) && !InUse(d.path)) {
            const std::string was = Settings_Get("launcher.dump_path");
            Settings_Set("launcher.dump_path", d.path.c_str());
            const DumpInfo now = InspectDump(d.path, false);
            if (!now.found) {
                Settings_Set("launcher.dump_path", was.c_str());
                Fail(INDEX, W(now.why));
                goto out;
            }
            d.files = now.files;
            d.dol = now.dol;
        }
        std::string imp = ExeDir() + "import.exe";
        if (!IsFile(imp)) { Fail(INDEX, L"import.exe is missing next to the launcher."); goto out; }
        std::string summary, lastErr;
        // A disc image was extracted into the disc cache (InspectDump): the importer reads that folder.
        std::string dumpDir = IsDiscImage(d.path) ? Full(d.files + "\\..") : d.path;
        int code = RunCapture(Quote(W(imp)) + L" " + Quote(W(dumpDir)), ExeDir(), {}, [&](const std::string& l) {
            AddLog("[import] " + l);
            if (l.rfind("sets:", 0) == 0) summary = l;
            if (l.rfind("error:", 0) == 0) lastErr = l.substr(7);
        });
        if (s_cancel) { Cancelled(INDEX); goto out; }
        if (code != 0) {
            Fail(INDEX, code == -1 ? L"Couldn't start import.exe." : W(lastErr.empty() ? "The importer failed." : lastErr));
            goto out;
        }
        int ok = 0, bad = 0;
        long long res = 0;
        sscanf(summary.c_str(), "sets: %d ok, %d failed, %lld resources", &ok, &bad, &res);
        wchar_t b[128];
        swprintf(b, 128, L"%d resource sets, %lld resources, every CRC checked", ok, res);
        SetStep(INDEX, DONE, b, -1);
        Settings_Set("launcher.dump_path", d.path.c_str());
    }
    if (Cancelled(BUILD)) goto out;

    // 6. Build.
    if (!needBuild) {
        State st = Refresh();
        SetStep(BUILD, SKIPPED, prebuilt ? W("Ready-made (" + st.builtWhen + "), no build needed")
                                         : W("Already built (" + st.builtWhen + ")"));
    } else if (gone) {
        // One line under the row (it shrinks to fit): Home and Builds show the longer help with its links.
        Fail(BUILD, update::Managed() ? L"NiceCrashGame.exe isn't in the build folder. Repair Nice Crash in your game launcher."
                                      : L"NiceCrashGame.exe isn't in the build folder (an antivirus may have taken it). Put it "
                                        L"back, or get Nice Crash again.");
        goto out;
    } else {
        SetStep(BUILD, ACTIVE, L"Compiling the decomp into a PC game. This takes a few minutes.", -1);
        FILETIME before{};
        WIN32_FILE_ATTRIBUTE_DATA a;
        if (GetFileAttributesExA(GameExe().c_str(), GetFileExInfoStandard, &a)) before = a.ftLastWriteTime;
        BuildTools t = FindBuildTools();
        std::wstring cmd = Quote(W(t.python)) + L" -I " + Quote(W(root + "\\tools\\gametrial\\link.py"));
        std::string last;
        std::vector<std::pair<std::string, std::string>> env = {{"NICECRASH_DOL", d.dol}, {"PYTHONUNBUFFERED", "1"}};
        if (!t.zig.empty() && t.zig[0] != '(') env.push_back({"ZIG", t.zig});  // tools/gametrial/trial.py find_zig
        AddLog("[launcher] python " + t.python + ", zig " + t.zig);
        int code = RunCapture(cmd, root, env, [&](const std::string& l) {
            AddLog("[build] " + l);
            last = l;
            if (l.size() < 120) SetStep(BUILD, ACTIVE, W(l));
        });
        if (s_cancel) { Cancelled(BUILD); goto out; }
        bool newer = GetFileAttributesExA(GameExe().c_str(), GetFileExInfoStandard, &a) &&
                     CompareFileTime(&a.ftLastWriteTime, &before) > 0;
        if (code != 0 || !newer) {
            LogLine("[launcher] build failed (exit %d): %s", code, last.c_str());
            Fail(BUILD, L"Build failed. Show details for the log.");
            goto out;
        }
        SetStep(BUILD, DONE, L"Built " + W(Refresh().builtWhen));
        ForgetDiskUse();
    }

    // 7. Shaders: the port builds them as the game runs.
    SetStep(SHADERS, SKIPPED, L"Not needed: shaders are made as the game runs");
out:
    FinishChecklist(READY);
    return 0;
}

// The UI polls the checklist until the worker finishes. On startup failure nobody else can finish it.
static bool StartCheckWorker(LPTHREAD_START_ROUTINE worker, CheckArgs* args = nullptr) {
    HANDLE t = CreateThread(nullptr, 0, worker, args, 0, nullptr);
    if (t) {
        CloseHandle(t);
        return true;
    }
    DWORD error = GetLastError();
    delete args;
    Fail(0, WorkerError(error));
    Lk lk;
    s_check.running = false;
    s_check.finished = true;
    return false;
}

void StartChecklist(const std::string& dumpPath, bool rebuild) {
    const update::Hold hold;
    if (!hold) return;
    {
        Lk lk;
        if (s_check.running) return;
        s_check = Checklist();
        s_check.rebuild = rebuild;
        bool ready = Prebuilt();
        s_check.title = rebuild ? (ready ? L"Checking your game again" : L"Rebuilding Nice Crash") : L"Getting Nice Crash ready";
        s_check.sub = ready ? L"We check your disc dump and read its files. This takes a few seconds."
                            : L"We read your disc dump and build the game on this PC. This takes a few minutes.";
        const wchar_t* titles[] = {L"Find your disc dump", L"Check it's a retail disc", L"Unpack the build tools",
                                   L"Get the Nice Crash source", L"Index the game files", L"Build Nice Crash",
                                   L"Prepare the shaders", L"Ready to play"};
        for (auto t : titles) {
            Step s;
            s.title = t;
            s_check.steps.push_back(s);
        }
        s_check.running = true;
        s_cancel = 0;
    }
    StartCheckWorker(CheckThread, new CheckArgs{dumpPath, rebuild});
}

void CancelChecklist() {
    Lk lk;
    if (!s_check.running) return;  // finished already: nothing to cancel, and the next run must not start cancelled
    InterlockedExchange(&s_cancel, 1);
    if (s_job) TerminateJobObject(s_job, 1);
}

Checklist Snapshot() { Lk lk; return s_check; }

// ---------------------------------------------------------------- enhance my game

std::string EnhancedDir() { return Settings_DataDir() + "\\cache\\enhanced"; }
static std::string FramesDir() { return Settings_DataDir() + "\\cache\\frames"; }

static long long FileBytes(const std::string& p) {
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExA(p.c_str(), GetFileExInfoStandard, &fa)) return -1;
    return ((long long)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
}
bool HaveEnhancedVideo() { return FileBytes(EnhancedDir() + "\\uisingle.mp4") > 0; }
long long EnhancedBytes() { return FileBytes(EnhancedDir() + "\\uisingle.mp4"); }

// enhance.exe's plain-named work folders for data folders the upscaler cannot write to (tools/enhance); it removes
// them itself, except after a cancel or a failure.
static void DeleteUpscaleTemp() {
    const char* pd = getenv("ProgramData");
    if (!pd) return;
    std::string base = std::string(pd) + "\\NiceCrash";
    DWORD at = GetFileAttributesA(base.c_str());
    if (at == INVALID_FILE_ATTRIBUTES || (at & FILE_ATTRIBUTE_REPARSE_POINT)) return;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((base + "\\upscale-*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do  // ProgramData is shared by every Windows user: a link there is never followed
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
            RemoveTree(base + "\\" + fd.cFileName);
    while (FindNextFileA(h, &fd));
    FindClose(h);
}

static void DeleteFrames() {
    WIN32_FIND_DATAA fd;
    std::string dir = FramesDir();
    for (const char* sub : {"\\up\\*", "\\*"}) {
        std::string base = dir + (sub[1] == 'u' ? "\\up" : "");
        HANDLE h = FindFirstFileA((dir + sub).c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) DeleteFileA((base + "\\" + fd.cFileName).c_str());
        while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryA((dir + "\\up").c_str());
    RemoveDirectoryA(dir.c_str());
    // enhance.exe's batch folders, left by a cancelled or failed upscale (hundreds of MB).
    RemoveTree(dir + "_in");
    RemoveTree(dir + "_up");
    DeleteFileA((dir + "_upscaler.log").c_str());
    DeleteUpscaleTemp();
}

bool RemoveEnhanced() {
    DeleteFrames();
    bool ok = !HaveEnhancedVideo() || DeleteFileA((EnhancedDir() + "\\uisingle.mp4").c_str());
    Settings_Set("graphics.enhanced_assets", "0");
    return ok;
}

// The AI upscaler, when the player has one: tools\realesrgan\realesrgan-ncnn-vulkan.exe next to the launcher
// (not bundled; see ENHANCE_MY_GAME on licences). Without it the frames are scaled with Windows' filter.
static std::string Upscaler() {
    std::string p = ExeDir() + "tools\\realesrgan\\realesrgan-ncnn-vulkan.exe";
    return FileBytes(p) > 0 ? p : "";
}

// The game and the AI upscaler would fight over the GPU (the upscaler keeps it ~2/3 busy and the game stutters):
// while the game runs, every process of the upscaling step is suspended, and resumed when the game exits.
typedef LONG(NTAPI* NtProcessFn)(HANDLE);
static void SuspendJob(HANDLE job, bool suspend) {
    HMODULE nt = GetModuleHandleA("ntdll.dll");
    NtProcessFn fn = (NtProcessFn)GetProcAddress(nt, suspend ? "NtSuspendProcess" : "NtResumeProcess");
    if (!fn) return;
    struct {
        JOBOBJECT_BASIC_PROCESS_ID_LIST list;
        ULONG_PTR more[63];
    } b{};
    b.list.NumberOfAssignedProcesses = 64;
    if (!QueryInformationJobObject(job, JobObjectBasicProcessIdList, &b, sizeof b, nullptr)) return;
    for (DWORD i = 0; i < b.list.NumberOfProcessIdsInList; i++) {
        HANDLE h = OpenProcess(PROCESS_SUSPEND_RESUME, FALSE, (DWORD)b.list.ProcessIdList[i]);
        if (h) {
            fn(h);
            CloseHandle(h);
        }
    }
}
bool GameRunning();
static DWORD WINAPI PauseWatch(void*) {
    HANDLE pausedJob = nullptr;
    for (;;) {
        bool game = GameRunning();
        {
            Lk lk;
            bool scaling = s_check.running && s_check.kind == 1 && s_check.steps.size() > 2 &&
                           s_check.steps[2].state == ACTIVE;
            bool want = scaling && game && s_job && !s_cancel;
            if (pausedJob && (!want || pausedJob != s_job)) {
                if (pausedJob == s_job) SuspendJob(pausedJob, false);
                pausedJob = nullptr;
            }
            if (want && !pausedJob) {
                SuspendJob(s_job, true);
                pausedJob = s_job;
            }
            s_check.paused = pausedJob != nullptr;
            if (!s_check.running) return 0;
        }
        Sleep(500);
    }
}

static std::wstring EnhanceFailure(int code) {
    if (code == 14)  // tools/enhance: kNoVulkan
        return L"The AI upscaler found no graphics driver it can use (Vulkan). See Common problems.";
    return L"enhance.exe failed (exit code " + std::to_wstring(code) + L").";
}

static DWORD WINAPI EnhanceThread(void*) {
    enum { SPACE, FRAMES, SCALE, SWITCH, CLEAN };
    std::string frames = FramesDir(), out = EnhancedDir();
    CreateDirectoryA((Settings_DataDir() + "\\cache").c_str(), nullptr);
    CreateDirectoryA(out.c_str(), nullptr);
    int scale = Settings_GetInt("graphics.upscale_scale");
    if (scale != 4) scale = 2;
    std::string up = Upscaler();
    {
        SetStep(SPACE, ACTIVE);
        long long need = (long long)2200 << 20, have = FreeBytes(Settings_DataDir());  // ~1.7 GB of frames + the video
        if (have >= 0 && have < need) {
            Fail(SPACE, L"About " + FormatBytes(need) + L" free space is needed; " + FormatBytes(have) + L" is free.");
            goto out;
        }
        SetStep(SPACE, DONE, have >= 0 ? FormatBytes(have) + L" free" : L"");
    }
    {
        SetStep(FRAMES, ACTIVE, L"The game plays your intro video once, without sound (about a minute).", 0);
        DeleteFrames();
        std::string exe = GameExe();
        if (!IsFile(exe)) { Fail(FRAMES, L"NiceCrashGame.exe isn't built yet."); goto out; }
        // A throwaway Wii system memory: the player's save is never touched, and a fresh one always shows "create a
        // save file?" first, over a still picture (no video), so the run presses 2 there (and once more in case the
        // prompt came late; on the title or profile list that's harmless, the intro keeps playing behind them).
        std::string dumpNand = Settings_DataDir() + "\\cache\\dumpnand";
        RemoveTree(dumpNand);
        CreateDirectoryA(dumpNand.c_str(), nullptr);
        int code = RunCapture(Quote(W(exe)), RepoRoot().empty() ? ExeDir() : RepoRoot(),
                              {{"NICECRASH_VIDEODUMP", frames}, {"NICECRASH_VIDEODUMP_QUIT", "1"},
                               {"NICECRASH_NAND", dumpNand}, {"NICECRASH_INPUT", "200:2,600:2"},
                               {"NICECRASH_MUTE", "1"}, {"NICECRASH_HIDEWINDOW", "1"},
                               {"NICECRASH_DISPLAY_WINDOW_MODE", "windowed"}, {"NICECRASH_LAUNCHED", ""}},
                              [&](const std::string& l) {
                                  AddLog(l);
                                  unsigned a = 0, b = 0;
                                  if (sscanf(l.c_str(), "[movie] dumped %u/%u", &a, &b) == 2 && b)
                                      SetStep(FRAMES, ACTIVE, std::to_wstring(a) + L" of " + std::to_wstring(b) + L" frames",
                                              (float)a / b);
                              });
        if (s_cancel) { Cancelled(FRAMES); goto out; }
        if (code != 0) { Fail(FRAMES, L"The game stopped before the video finished (exit code " + std::to_wstring(code) + L")."); goto out; }
        SetStep(FRAMES, DONE, L"", 1);
    }
    {
        // graphics.upscale_model: realesrgan = realesrgan-x4plus (sharpest, ~1.3 s a frame on an RTX 3090),
        // fast = realesr-animevideov3 at the chosen scale (~0.5 s a frame).
        bool fast = !strcmp(Settings_Get("graphics.upscale_model"), "fast");
        std::string model = fast ? "realesr-animevideov3-x" + std::to_string(scale) : "realesrgan-x4plus";
        SetStep(SCALE, ACTIVE, up.empty() ? L"Scaling with Windows' high-quality filter (no AI upscaler installed)."
                               : fast     ? L"AI upscaling with Real-ESRGAN (fast model)."
                                          : L"AI upscaling with Real-ESRGAN (best quality: this takes a while).", 0);
        std::wstring cmd = Quote(W(ExeDir() + "enhance.exe")) + L" --frames " + Quote(W(frames)) +
                           L" --name uisingle --scale " + std::to_wstring(scale) + L" --out " +
                           Quote(W(out + "\\uisingle.part.mp4"));
        if (!up.empty()) cmd += L" --upscaler " + Quote(W(up)) + L" --model " + W(model);
        int code = RunCapture(cmd, ExeDir(), {}, [&](const std::string& l) {
            AddLog(l);
            unsigned a = 0, b = 0;
            char what[32] = {};
            if (sscanf(l.c_str(), "progress %u %u %31s", &a, &b, what) == 3 && b)
                SetStep(SCALE, ACTIVE, std::to_wstring(a) + L" of " + std::to_wstring(b) +
                                           (strcmp(what, "upscale") ? L" frames encoded" : L" frames upscaled"),
                        (float)a / b);
        });
        if (s_cancel) { Cancelled(SCALE); DeleteFileA((out + "\\uisingle.part.mp4").c_str()); goto out; }
        // Written under another name and moved into place at the end, so a game started meanwhile never opens a
        // half-written video. A running game may hold the old one open: wait for it to close.
        if (code == 0) {
            bool told = false;
            while (!MoveFileExA((out + "\\uisingle.part.mp4").c_str(), (out + "\\uisingle.mp4").c_str(),
                                MOVEFILE_REPLACE_EXISTING)) {
                if (s_cancel || GetLastError() == ERROR_FILE_NOT_FOUND) break;
                if (!told) SetStep(SCALE, ACTIVE, L"Finished: waiting for the game to close to put it in place.", 1);
                told = true;
                Sleep(1000);
            }
        }
        if (s_cancel) { Cancelled(SCALE); goto out; }
        if (code != 0 || !HaveEnhancedVideo()) { Fail(SCALE, EnhanceFailure(code)); goto out; }
        SetStep(SCALE, DONE, FormatBytes(EnhancedBytes()), 1);
    }
    SetStep(SWITCH, ACTIVE);
    Settings_Set("graphics.enhanced_assets", "1");
    Settings_Flush();
    SetStep(SWITCH, DONE, L"Settings > Graphics > Use enhanced files is on.");
    SetStep(CLEAN, ACTIVE);
    DeleteFrames();
    SetStep(CLEAN, DONE);
out:
    if (s_cancel || Snapshot().failed) DeleteFrames();  // ~1.7 GB; "Try again" dumps them afresh
    FinishChecklist();
    return 0;
}

// ---- menus, HUD and fonts: a texture pack made from the player's own game ----
// The game walks its menus by itself (hidden, muted, on a copy of the player's save so their profile's menus show;
// the save itself is never touched): title, profiles, main menu, Tutorial, Options, Records, then an Excite Race the
// game's AI drives, for the HUD. Every texture it uses is dumped (NICECRASH_TEXPACK_DUMP); enhance.exe --textures
// AI-upscales the 2D art among them into UiPackDir(), Dolphin-named, which the game loads with enhanced files on.
std::string UiPackDir() { return Settings_DataDir() + "\\textures\\REXE01\\enhanced"; }
static std::string UiDumpDir() { return Settings_DataDir() + "\\dump\\textures\\REXE01"; }
static long long TreeBytes(const std::string& dir, int* files) {
    long long n = 0;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((dir + "\\*.png").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            n += ((long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            if (files) ++*files;
        }
    while (FindNextFileA(h, &fd));
    FindClose(h);
    return n;
}
long long EnhancedUiBytes() {
    int files = 0;
    long long n = TreeBytes(UiPackDir(), &files);
    return files ? n : -1;
}
bool HaveEnhancedUi() { return EnhancedUiBytes() > 0; }
bool RemoveEnhancedUi() {
    RemoveTree(UiPackDir());
    return !HaveEnhancedUi();
}
static void CopyTree(const std::string& from, const std::string& to) {
    CreateDirectoryA(to.c_str(), nullptr);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((from + "\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        std::string n = fd.cFileName;
        if (n == "." || n == "..") continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) CopyTree(from + "\\" + n, to + "\\" + n);
        else CopyFileA((from + "\\" + n).c_str(), (to + "\\" + n).c_str(), FALSE);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

// The walk, in retraces (60 a second) from the game's start. Buttons on screens that aren't there are harmless
// (2 = OK, 1 = back), and the cursor never goes near Options > Erase Data (and the save is a copy anyway).
static const char kUiWalk[] =
    "790:2,950:2,"                                       // title, first profile
    "1150:DOWN,1250:DOWN,1350:2,1600:1,"                 // Tutorial and back
    "1750:DOWN,1850:2,2350:1,"                           // Options and back
    "2500:DOWN,2600:2,2950:1,"                           // Records and back
    "3100:UP,3200:UP,3300:UP,3400:UP,3500:2,"            // Excite Race: difficulty, level, track, truck...
    "3700:2,3900:2,4100:2,4300:2,4500:2,4700:2,4900:2";  // ...and the race (the AI drives)
static const int kUiWalkEnd = 7200;

static DWORD WINAPI EnhanceUiThread(void*) {
    enum { SPACE, DUMP, SCALE, SWITCH, CLEAN };
    std::string dump = UiDumpDir(), out = UiPackDir();
    std::string up = Upscaler();
    {
        SetStep(SPACE, ACTIVE);
        long long need = (long long)400 << 20, have = FreeBytes(Settings_DataDir());  // ~100 MB pack + the dump
        if (have >= 0 && have < need) {
            Fail(SPACE, L"About " + FormatBytes(need) + L" free space is needed; " + FormatBytes(have) + L" is free.");
            goto out;
        }
        SetStep(SPACE, DONE, have >= 0 ? FormatBytes(have) + L" free" : L"");
    }
    {
        SetStep(DUMP, ACTIVE, L"The game walks its menus and drives one race by itself, hidden and muted (about two minutes).", 0);
        std::string exe = GameExe();
        if (!IsFile(exe)) { Fail(DUMP, L"NiceCrashGame.exe isn't built yet."); goto out; }
        RemoveTree(dump);
        std::string nand = Settings_DataDir() + "\\cache\\texnand";
        const char* e = getenv("NICECRASH_NAND");
        std::string mine = e && *e ? e : portcfg::Dir() + "\\nand";
        RemoveTree(nand);
        CreateDirectoryA((Settings_DataDir() + "\\cache").c_str(), nullptr);
        CopyTree(mine, nand);
        int code = RunCapture(Quote(W(exe)), RepoRoot().empty() ? ExeDir() : RepoRoot(),
                              {{"NICECRASH_TEXPACK_DUMP", "1"}, {"NICECRASH_NAND", nand},
                               {"NICECRASH_GRAPHICS_ENHANCED_ASSETS", "0"},  // every original texture, none replaced
                               {"NICECRASH_INPUT", kUiWalk}, {"NICECRASH_AUTOPILOT", "1"},
                               {"NICECRASH_QUIT_AT", std::to_string(kUiWalkEnd)}, {"NICECRASH_MUTE", "1"},
                               {"NICECRASH_HIDEWINDOW", "offscreen"}, {"NICECRASH_DISPLAY_WINDOW_MODE", "windowed"},
                               {"NICECRASH_GAME_PAUSE_UNFOCUSED", "0"}, {"NICECRASH_GAME_SKIP_INTRO", "0"},
                               {"NICECRASH_LAUNCHED", ""}},
                              [&](const std::string& l) {
                                  AddLog(l);
                                  unsigned a = 0;
                                  if (sscanf(l.c_str(), "[texpack] dumped %u", &a) == 1)
                                      SetStep(DUMP, ACTIVE, std::to_wstring(a) + L" textures so far", -2);
                              });
        RemoveTree(nand);
        if (s_cancel) { Cancelled(DUMP); goto out; }
        int files = 0;
        TreeBytes(dump, &files);
        if (code != 0 || files == 0) {
            Fail(DUMP, L"The game stopped before the walk finished (exit code " + std::to_wstring(code) + L").");
            goto out;
        }
        SetStep(DUMP, DONE, std::to_wstring(files) + L" textures", 1);
    }
    {
        SetStep(SCALE, ACTIVE, up.empty() ? L"Scaling with Windows' high-quality filter (no AI upscaler installed)."
                                          : L"AI upscaling the menus, HUD and fonts with Real-ESRGAN.", 0);
        std::wstring cmd = Quote(W(ExeDir() + "enhance.exe")) + L" --textures " + Quote(W(dump)) + L" --out " +
                           Quote(W(out));
        if (!up.empty()) cmd += L" --upscaler " + Quote(W(up)) + L" --model realesr-animevideov3";
        int code = RunCapture(cmd, ExeDir(), {}, [&](const std::string& l) {
            AddLog(l);
            unsigned a = 0, b = 0;
            if (sscanf(l.c_str(), "progress %u %u", &a, &b) == 2 && b)
                SetStep(SCALE, ACTIVE, std::to_wstring(a) + L" of " + std::to_wstring(b) + L" textures", (float)a / b);
        });
        if (s_cancel) { Cancelled(SCALE); goto out; }
        if (code != 0 || !HaveEnhancedUi()) { Fail(SCALE, EnhanceFailure(code)); goto out; }
        SetStep(SCALE, DONE, FormatBytes(EnhancedUiBytes()), 1);
    }
    SetStep(SWITCH, ACTIVE);
    Settings_Set("graphics.enhanced_assets", "1");
    Settings_Flush();
    SetStep(SWITCH, DONE, L"Settings > Graphics > Use enhanced files is on.");
    SetStep(CLEAN, ACTIVE);
    RemoveTree(dump);
    SetStep(CLEAN, DONE);
out:
    RemoveTree(dump);
    DeleteUpscaleTemp();
    FinishChecklist();
    return 0;
}

static bool s_lastUi;
void RetryEnhance() {
    if (s_lastUi) StartEnhanceUi();
    else StartEnhance();
}

void StartEnhanceUi() {
    const update::Hold hold;
    if (!hold) return;
    {
        Lk lk;
        if (s_check.running) return;
        s_check = Checklist();
        s_check.kind = 1;
        s_check.title = L"Enhancing your menus and HUD";
        s_check.sub = L"The game shows its menus and one race to itself, hidden; their art is upscaled on this PC and "
                      L"kept next to your settings. Your save and disc dump are only read.";
        const wchar_t* titles[] = {L"Check free space", L"Collect the menu and HUD art", L"Upscale",
                                   L"Turn on enhanced files", L"Remove the temporary files"};
        for (auto t : titles) {
            Step s;
            s.title = t;
            s_check.steps.push_back(s);
        }
        s_check.running = true;
        s_cancel = 0;
        s_lastUi = true;
    }
    if (!StartCheckWorker(EnhanceUiThread)) return;
    HANDLE t = CreateThread(nullptr, 0, PauseWatch, nullptr, 0, nullptr);
    if (t) CloseHandle(t);
}

void StartEnhance() {
    const update::Hold hold;
    if (!hold) return;
    if (!s_check.running) s_lastUi = false;
    {
        Lk lk;
        if (s_check.running) return;
        s_check = Checklist();
        s_check.kind = 1;
        s_check.title = L"Enhancing your intro video";
        s_check.sub = L"Your own intro video is upscaled on this PC and kept next to your settings. The disc dump "
                      L"is only read.";
        const wchar_t* titles[] = {L"Check free space", L"Read the intro video's frames", L"Upscale and encode",
                                   L"Turn on enhanced files", L"Remove the temporary frames"};
        for (auto t : titles) {
            Step s;
            s.title = t;
            s_check.steps.push_back(s);
        }
        s_check.running = true;
        s_cancel = 0;
    }
    if (!StartCheckWorker(EnhanceThread)) return;
    HANDLE t = CreateThread(nullptr, 0, PauseWatch, nullptr, 0, nullptr);
    if (t) CloseHandle(t);
}

// ---------------------------------------------------------------- the game

static HANDLE s_game = nullptr;
static HWND s_notify = nullptr;
static UINT s_notifyMsg = 0;

void SetGameExitWindow(void* hwnd, unsigned msg) {
    s_notify = (HWND)hwnd;
    s_notifyMsg = msg;
}

bool GameRunning() { Lk lk; return s_game != nullptr; }

void StopGame(unsigned code) {
    Lk lk;
    if (s_game) TerminateProcess(s_game, code);
}

static std::string RunsPath() { return LogDir() + "\\runs.tsv"; }

// The history as read. False when runs.tsv is there but couldn't be read whole (another program holds it, a read
// error): what came back may be short. A missing file is fine: no runs yet.
static bool ReadRuns(std::vector<Run>& r) {
    r.clear();
    FILE* f = fopen(RunsPath().c_str(), "r");
    if (!f) {
        const bool gone = GetFileAttributesA(RunsPath().c_str()) == INVALID_FILE_ATTRIBUTES;
        const DWORD e = GetLastError();
        return gone && (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND);
    }
    char line[512];
    while (fgets(line, sizeof line, f)) {
        Run x;
        char when[64] = {}, status[64] = {};
        int logged = 0, bits = 32, stop = 0;  // older lists have no bits column (those runs were all 32-bit), no stop column
        if (sscanf(line, "%63[^\t]\t%d\t%x\t%63[^\t]\t%d\t%d\t%d", when, &x.seconds, &x.code, status, &logged, &bits,
                   &stop) >= 4) {
            x.when = when;
            x.status = status;
            x.logged = logged != 0;
            x.bits = bits == 64 ? 64 : 32;
            x.saveStop = stop == 1 ? SaveStop::busy : stop == 2 ? SaveStop::bannerRepair : SaveStop::none;
            r.push_back(x);
        }
    }
    const bool whole = !ferror(f);
    fclose(f);
    std::reverse(r.begin(), r.end());
    if (r.size() > 10) r.resize(10);
    return whole;
}

std::vector<Run> Runs() {
    std::vector<Run> r;
    ReadRuns(r);
    return r;
}

static void AddRun(const Run& x) {
    std::vector<Run> r;
    if (!ReadRuns(r)) {
        // A history that couldn't be read is never replaced by a shorter one: it's kept aside under its own name and a
        // new one started. If it can't be moved either (held by another program), it's left as it is and this row
        // isn't written; Home still shows this session's run (Record).
        time_t t = time(nullptr);
        char stamp[32];
        strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", localtime(&t));
        const std::string aside = RunsPath() + ".unread-" + stamp;
        if (!MoveFileExA(RunsPath().c_str(), aside.c_str(), 0)) {
            LogLine("[launcher] runs.tsv couldn't be read or moved aside: this run isn't added to the history");
            return;
        }
        LogLine("[launcher] runs.tsv couldn't be read: kept as %s, a new history started", aside.substr(LogDir().size() + 1).c_str());
        r.clear();
    }
    std::reverse(r.begin(), r.end());
    r.push_back(x);
    while (r.size() > 10) r.erase(r.begin());
    std::string tmp = RunsPath() + ".tmp";
    FILE* f = fopen(tmp.c_str(), "w");
    if (!f) return;
    bool ok = true;
    for (auto& e : r)
        ok = fprintf(f, "%s\t%d\t%08x\t%s\t%d\t%d\t%d\n", e.when.c_str(), e.seconds, e.code, e.status.c_str(),
                     e.logged ? 1 : 0, e.bits, (int)e.saveStop) > 0 && ok;  // the 7th column, older launchers read the first 6
    ok = !ferror(f) && ok;
    ok = fclose(f) == 0 && ok;
    if (!ok) {  // a short or failed write never replaces the history
        DeleteFileA(tmp.c_str());
        return;
    }
    MoveFileExA(tmp.c_str(), RunsPath().c_str(), MOVEFILE_REPLACE_EXISTING);
}

// The run this launcher recorded last, kept in memory too: if runs.tsv can't be written (a full disk), Home and the
// toast still say how this session's run ended, its save-stop reason included.
static SRWLOCK s_lastLock = SRWLOCK_INIT;
static Run s_last;
static bool s_haveLast;
static void Record(const Run& x) {
    AcquireSRWLockExclusive(&s_lastLock);
    s_last = x;
    s_haveLast = true;
    ReleaseSRWLockExclusive(&s_lastLock);
    AddRun(x);
}

// Why the game closed itself with exit code 1, from its log (lib/savelog.h): before each Retry/Cancel box, or before
// closing where no box can be shown, the game logs a reason line, and "[nand] retry" when the player retried, so the
// last of these decides. Read once, when the game has just ended (WaitThread), so the log is that run's: only lines
// after the last "[launcher] starting " count, and a log without one says nothing. The reason is kept with the run in
// runs.tsv, and Home shows what was kept, never a newer log's.
static SaveStop SaveStopInLog() {
    std::ifstream log(LogPath());
    std::string line;
    SaveStop why = SaveStop::none;
    bool started = false;
    const size_t repair = strlen(NC_LOG_BANNER_REPAIR);
    while (std::getline(log, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.find("[launcher] starting ") != std::string::npos) {
            started = true;
            why = SaveStop::none;
        } else if (!started) {
            continue;
        } else if (line.compare(0, repair, NC_LOG_BANNER_REPAIR) == 0) {
            why = SaveStop::bannerRepair;
        } else if (line.compare(0, 7, "[nand] ") == 0 && line.find(" " NC_LOG_SAVE_BUSY, 7) != std::string::npos) {
            why = SaveStop::busy;
        } else if (line == NC_LOG_RETRY) {
            why = SaveStop::none;
        }
    }
    return why;
}
// The reason kept for a run that has just ended.
static SaveStop StopOf(unsigned code, bool logged) {
    return code == 1 && logged ? SaveStopInLog() : SaveStop::none;
}

bool LastRunFailed(Run* run) {
    Run latest;
    AcquireSRWLockShared(&s_lastLock);
    const bool mine = s_haveLast;
    if (mine) latest = s_last;
    ReleaseSRWLockShared(&s_lastLock);
    if (!mine) {  // nothing ran in this session: the history says
        std::vector<Run> r = Runs();
        if (r.empty()) return false;
        latest = r[0];
    }
    if (latest.status == "OK") return false;
    if (run) *run = latest;
    return true;
}

const char* ExitToast(unsigned code) {
    if (!code) return nullptr;
    Run r;
    if (LastRunFailed(&r) && r.saveStop != SaveStop::none) return SAVE_STOP_TOAST;
    return "The game stopped unexpectedly. See Last run.";
}

bool NoRoomFor64(const Run& r) { return r.bits == 64 && r.code == 98; }

std::wstring DescribeExit(unsigned code) {
    wchar_t b[96];
    switch (code) {
    case 0: return L"OK";
    case 0xC0000005: return L"Crashed (access violation)";
    case 0xC0000094: return L"Crashed (divide by zero)";
    case 0xC00000FD: return L"Crashed (stack overflow)";
    case 0xC000001D: return L"Crashed (illegal instruction)";
    case 0x80000003: return L"Crashed (breakpoint)";
    case 0xC0000409: return L"Crashed (stopped by a check)";
    // The port's own exits (runtime/, sdk/).
    case 93: return L"Stopped: no OpenGL 3.0 graphics driver (install your graphics card's own driver)";
    case 94: return L"Stopped: couldn't read main.dol";
    case 95: return L"Stopped: no disc configured";
    case 96: return L"Stopped: the game reported a fatal error";
    case 97: return L"Stopped: the game panicked";
    case 98: return L"Stopped: couldn't set up the Wii memory map (another program may be in the way: see the log)";
    case 99: return L"Stopped: reached a part of the port not written yet";
    }
    if (code >= 0xC0000000) swprintf(b, 96, L"Crashed (0x%08X)", code);
    else swprintf(b, 96, L"Stopped (exit code %u)", code);
    return b;
}

static void Rotate() {
    std::string p = LogPath();
    DeleteFileA((p + ".4").c_str());
    for (int i = 3; i >= 1; i--)
        MoveFileExA((p + "." + std::to_string(i)).c_str(), (p + "." + std::to_string(i + 1)).c_str(), MOVEFILE_REPLACE_EXISTING);
    MoveFileExA(p.c_str(), (p + ".1").c_str(), MOVEFILE_REPLACE_EXISTING);
}

static std::string Stamp() {
    time_t t = time(nullptr);
    char b[32];
    strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S", localtime(&t));
    return b;
}

void LogLine(const char* fmt, ...) {
    if (!Settings_GetInt("launcher.error_log")) return;
    FILE* f = fopen(LogPath().c_str(), "a");
    if (!f) return;
    va_list ap;
    va_start(ap, fmt);
    fprintf(f, "%s ", Stamp().c_str());
    vfprintf(f, fmt, ap);
    fprintf(f, "\n");
    va_end(ap);
    fclose(f);
}

struct GameWait {
    HANDLE proc;
    double t0;
    std::string when;
    bool logged;
    int bits;
};

static DWORD WINAPI WaitThread(void* p) {
    GameWait w = *(GameWait*)p;
    delete (GameWait*)p;
    WaitForSingleObject(w.proc, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(w.proc, &code);
    CloseHandle(w.proc);
    Run r;
    r.when = w.when;
    r.seconds = (int)(Now() - w.t0 + 0.5);
    r.code = code;
    r.status = code == 0 ? "OK" : code >= 0xC0000000 ? "Crashed" : "Stopped";
    r.logged = w.logged;
    r.bits = w.bits;
    r.saveStop = StopOf(code, w.logged);  // the log is this run's now: the game has ended and nothing else has started
    Record(r);
    if (w.logged) LogLine("[launcher] %d-bit game exited after %d s: %s", r.bits, r.seconds, A(DescribeExit(code)).c_str());
    {
        Lk lk;
        CloseHandle(s_game);
        s_game = nullptr;
    }
    if (s_notify) PostMessageA(s_notify, s_notifyMsg, code, 0);
    return 0;
}

// Before the 64-bit game first starts, the save is backed up (lib/savebackup.h), so trying it never risks the
// progress made with the 32-bit one. Once: launcher.game64_backup remembers when. No save yet: nothing to keep, and
// asked again next time. A test run on its own save folder (NICECRASH_NAND) is left alone, as the game does.
static bool BackUpBefore64(std::string& err) {
    if (Settings_Get("launcher.game64_backup")[0] || !savebackup::Guarded()) return true;
    // The same claim the game and a restore take (lib/savebackup.h), held until this backup is done.
    struct Claim {
        HANDLE h = savebackup::TryClaimSave();
        ~Claim() { if (h) CloseHandle(h); }
    } claim;
    if (!claim.h) {
        err = "The game is already running, or a backup is being restored.";
        return false;
    }
    if (!savebackup::RecoverInterrupted()) {
        err = "Your save couldn't be checked, so the 64-bit game didn't start. Try again, or use the 32-bit game.";
        return false;
    }
    // Read the save first, without logging: a save another program holds fails here, at its open (no sharing) or its
    // read (a locked range), and is waited for, up to ten times 100 ms. Only this read decides "held", so an error a
    // later backup step leaves behind (an older backup it couldn't open, then a full drive) can't look like one.
    const auto locked = [](DWORD e) { return e == ERROR_SHARING_VIOLATION || e == ERROR_LOCK_VIOLATION; };
    bool have = false;
    for (int tries = 1;; ++tries) {
        savebackup::Files now;
        persist::Error why;
        _doserrno = 0;
        SetLastError(ERROR_SUCCESS);
        const bool read = savebackup::Load(savebackup::SaveDir(), now, nullptr, nullptr, &why);
        // The CRT keeps the file's error even when closing the directory search changed GetLastError.
        const DWORD win = GetLastError(), crt = _doserrno;
        const bool held = !read && why && (!strcmp(why.step, "open") || !strcmp(why.step, "read")) &&
                          (locked(win) || locked(crt));
        if (!held) {
            have = read && savebackup::HasSave(now);
            break;
        }
        if (tries == 11) {
            err = SAVE_BUSY_START64;
            LogLine("[launcher] the save is in use by another program: the 64-bit game wasn't started (%d tries)", tries);
            return false;
        }
        Sleep(100);
    }
    const int r = savebackup::BackUp();
    if (r < 0) {  // the failed step has logged its own line (lib/persist.h)
        err = "Your save couldn't be backed up, so the 64-bit game didn't start. Try again, or use the 32-bit game.";
        return false;
    }
    if (r > 0 || have) {  // 0 with a save: an identical backup is there already
        Settings_Set("launcher.game64_backup", Stamp().c_str());
        Settings_Flush();
        LogLine("[launcher] save backed up before the first 64-bit start (%s)", r > 0 ? "new backup" : "already in the backups");
    }
    return true;
}

void (*g_beforeGame)() = nullptr;

bool StartGame(std::string& err) {
    if (GameRunning()) { err = "The game is already running."; return false; }
    if (g_beforeGame) g_beforeGame();  // the Wii Remote page lets the remote go first: nothing of ours reaches it once the game has it
    const update::Hold hold;
    if (!hold) { err = "The new version is being put in place. One moment."; return false; }
    const bool b64 = Use64();
    std::string exe = b64 ? GameExe64() : GameExe();
    const char* exeName = b64 ? "NiceCrashGame64.exe" : "NiceCrashGame.exe";
    if (!IsFile(exe)) { err = "NiceCrashGame.exe isn't built yet."; return false; }
    Settings_FlushWithRetry();
    // The game reads display.aspect from settings.ini itself (sdk/hostcfg.cpp). Setting NICECRASH_ASPECT here made the
    // game's own menu show the setting as overridden for the whole run.
    std::vector<std::pair<std::string, std::string>> env = {
        {"NICECRASH_LAUNCHED", "1"},
    };
    bool logOn = Settings_GetInt("launcher.error_log") != 0;
    env.push_back({"NICECRASH_ERROR_LOG", logOn ? "1" : "0"});

    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE out = INVALID_HANDLE_VALUE;
    if (logOn) {
        Rotate();
        FILE* f = fopen(LogPath().c_str(), "w");
        if (f) {
            fprintf(f, "%s %s %s, launcher %s\n", Stamp().c_str(), PROJECT_NAME, NICECRASH_VERSION, LAUNCHER_VERSION);
            fprintf(f, "%s [launcher] starting %s, the %s game (aspect %s)\n", Stamp().c_str(), exeName, b64 ? "64-bit" : "32-bit",
                    Settings_Get("display.aspect"));
            fclose(f);
        }
        out = CreateFileA(LogPath().c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_ALWAYS,
                          FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    if (b64 && !BackUpBefore64(err)) {  // after the log is started, so its lines land in this run's log
        if (out != INVALID_HANDLE_VALUE) CloseHandle(out);
        return false;
    }
    HANDLE nul = CreateFileA("NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                             OPEN_EXISTING, 0, nullptr);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul;
    si.hStdOutput = nul;  // the game's progress chatter; errors and warnings go to stderr
    si.hStdError = out != INVALID_HANDLE_VALUE ? out : nul;
    PROCESS_INFORMATION pi{};
    std::wstring cmd = Quote(W(exe)), envb = EnvBlock(env);
    std::string root = RepoRoot();
    std::wstring cwd = W(root.empty() ? ExeDir() : root);  // the game's debug outputs are relative to the checkout
    std::wstring wexe = W(exe);
    BOOL ok = StartProcess(wexe.c_str(), &cmd[0], CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, (void*)envb.c_str(),
                           cwd.c_str(), si, &pi);
    DWORD e = GetLastError();
    if (out != INVALID_HANDLE_VALUE) CloseHandle(out);
    CloseHandle(nul);
    if (!ok) {
        char b[200];
        // 193 not a program any more (cut off), 216 not one for this PC, 225 and 226 stopped by an antivirus program,
        // 5 not allowed, 2 gone
        const bool file = e == ERROR_BAD_EXE_FORMAT || e == ERROR_EXE_MACHINE_TYPE_MISMATCH || e == 225 || e == 226 || e == ERROR_ACCESS_DENIED || e == ERROR_FILE_NOT_FOUND;
        snprintf(b, sizeof b, "Couldn't start the %s game (Windows error %lu).%s%s%s", b64 ? "64-bit" : "32-bit", e,
                 file ? " " : "", file ? exeName : "", file ? " is damaged or blocked, maybe by an antivirus program. Get Nice Crash again." : "");
        err = b;
        LogLine("[launcher] %s", b);
        return false;
    }
    CloseHandle(pi.hThread);
    {
        Lk lk;
        s_game = pi.hProcess;
    }
    time_t t = time(nullptr);
    char when[32];
    strftime(when, sizeof when, "%Y-%m-%d %H:%M", localtime(&t));
    HANDLE dup;
    DuplicateHandle(GetCurrentProcess(), pi.hProcess, GetCurrentProcess(), &dup, 0, FALSE, DUPLICATE_SAME_ACCESS);
    HANDLE th = CreateThread(nullptr, 0, WaitThread, new GameWait{dup, Now(), when, logOn, b64 ? 64 : 32}, 0, nullptr);
    if (th) CloseHandle(th);
    return true;
}

// ---------------------------------------------------------------- reports

static void ReplaceAll(std::string& s, const std::string& from, const std::string& to) {
    if (from.empty()) return;
    for (size_t i = 0; (i = s.find(from, i)) != std::string::npos; i += to.size()) s.replace(i, from.size(), to);
}

// The last `n` lines of a log, at most `chars` of them; "" when there is none.
static std::string LogTail(const std::string& path, size_t n, size_t chars) {
    FILE* f = fopen(path.c_str(), "r");
    if (!f) return "";
    std::vector<std::string> lines;
    char b[2048];
    while (fgets(b, sizeof b, f)) {
        lines.push_back(b);
        if (lines.size() > n) lines.erase(lines.begin());
    }
    fclose(f);
    size_t from = lines.size(), size = 0;
    while (from > 0 && size + lines[from - 1].size() <= chars) size += lines[--from].size();
    std::string r;
    for (size_t i = from; i < lines.size(); i++) r += lines[i];
    return r;
}
static bool EndedInCrash(const std::string& log) { return log.find("[launcher] game exited after") != std::string::npos && log.find(": Crashed") != std::string::npos; }

std::string BugReport() {
    t_lookOnly = true;  // the disc as it is: never unpacked or switched for a report
    State st = Refresh();
    t_lookOnly = false;
    std::string r;
    r += std::string(PROJECT_NAME) + " bug report\n";
    r += "version " NICECRASH_VERSION ", launcher " LAUNCHER_VERSION "\n";
    r += "build: " + (st.built ? st.builtWhen : std::string("not built")) +
         (st.decompRef.empty() ? "" : ", decomp " + st.decompRef) + "\n";
    r += "dump: " + std::string(st.dump.verified ? "verified " + st.dump.gameId : std::string("not verified")) + ", main.dol sha1 " +
         (st.dump.sha1.empty() ? "-" : st.dump.sha1) + (st.dump.why.empty() ? "" : " (" + st.dump.why + ")") + "\n";
    std::vector<Run> runs = Runs();
    r += "\n## Last runs\n";
    for (auto& x : runs)
        r += x.when + "  " + std::to_string(x.seconds) + " s  " + std::to_string(x.bits) + "-bit  " + A(DescribeExit(x.code)) + "\n";
    r += "\n## settings.ini (changed values only)\n" + settings::FileText();
    r += "\n## nicecrash_log.txt (last 200 lines)\n";
    // All of it has to fit a GitHub issue (65,536 characters).
    const std::string last = LogTail(LogPath(), 200, 24000);
    r += last.empty() ? "(no log: \"Save error logs\" is off or the game hasn't run yet)\n" : last;
    // A crash is often reported after a run or two more (GitHub issue 7's was lost): the last two crashes, this one included.
    int crashes = EndedInCrash(last) ? 1 : 0;
    for (int i = 1; i <= 4 && crashes < 2; i++) {
        const std::string t = LogTail(LogPath() + "." + std::to_string(i), 120, 14000);
        if (!EndedInCrash(t)) continue;
        r += "\n## nicecrash_log.txt." + std::to_string(i) + ", an earlier run that crashed (last 120 lines)\n" + t;
        crashes++;
    }
    if (!runs.empty()) {  // logs off: the last run's crash report, if it wrote one (runtime/crash.cpp)
        std::string cp = RunCrashPath(runs[0]);
        if (FILE* cf = cp.empty() ? nullptr : fopen(cp.c_str(), "r")) {
            r += "\n## " + cp.substr(cp.find_last_of('\\') + 1) + "\n";
            char b[2048];
            for (int n = 0; n < 200 && fgets(b, sizeof b, cf); n++) r += b;
            fclose(cf);
        }
    }
    return Scrub(r);
}

// The player's home folder and name, removed from anything that may be sent.
std::string Scrub(std::string r) {
    if (const char* home = getenv("USERPROFILE")) {
        ReplaceAll(r, home, "%USERPROFILE%");
        std::string h2 = home;
        for (auto& c : h2) if (c == '\\') c = '/';
        ReplaceAll(r, h2, "%USERPROFILE%");
    }
    if (const char* user = getenv("USERNAME")) if (strlen(user) >= 3) ReplaceAll(r, user, "<user>");
    return r;
}

static std::string ReadFileText(const std::string& p) {
    std::string s;
    FILE* f = fopen(p.c_str(), "rb");
    if (!f) return s;
    char b[8192];
    size_t n;
    while ((n = fread(b, 1, sizeof b, f)) > 0) s.append(b, n);
    fclose(f);
    return s;
}

static bool WriteFileText(const std::string& p, const std::string& s) {
    FILE* f = fopen(p.c_str(), "wb");
    if (!f) return false;
    bool ok = fwrite(s.data(), 1, s.size(), f) == s.size();
    return fclose(f) == 0 && ok;
}

std::string SaveReport() {
    std::string base = portcfg::Dir() + "\\reports";
    CreateDirectoryA(base.c_str(), nullptr);
    time_t t = time(nullptr);
    char name[64];
    strftime(name, sizeof name, "report_%Y-%m-%d_%H%M%S", localtime(&t));
    std::string dir = base + "\\" + name;
    if (!CreateDirectoryA(dir.c_str(), nullptr)) return "";
    bool ok = WriteFileText(dir + "\\report.txt", BugReport());
    for (int i = 0; i <= 4; i++) {
        std::string src = LogPath() + (i ? "." + std::to_string(i) : "");
        if (GetFileAttributesA(src.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        std::string dst = dir + "\\nicecrash_log" + (i ? "." + std::to_string(i) : "") + ".txt";
        ok &= WriteFileText(dst, Scrub(ReadFileText(src)));
    }
    ok &= WriteFileText(dir + "\\settings.ini", Scrub(settings::FileText()));
    return ok ? dir : "";
}

// Minutes since year 0 (roughly; only differences matter) from "YYYY-MM-DD HH:MM" or "YYYY-MM-DD_HH-MM".
static long long StampMinutes(const char* s) {
    int y, mo, d, h, mi;
    char a, b;
    if (sscanf(s, "%d-%d-%d%c%d%c%d", &y, &mo, &d, &a, &h, &b, &mi) != 7) return -1;
    static const int before[] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
    long long days = y * 365LL + y / 4 + before[(mo + 11) % 12] + d;
    return (days * 24 + h) * 60 + mi;
}

// A run without a log that crashed: the game wrote logs\crash_<date>_<time>.txt itself (runtime/crash.cpp).
static std::string RunCrashPath(const Run& r) {
    if (r.status != "Crashed") return "";
    long long t0 = StampMinutes(r.when.c_str());
    if (t0 < 0) return "";
    long long t1 = t0 + r.seconds / 60 + 2;
    std::string best;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((LogDir() + "\\crash_*.txt").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return "";
    do {
        long long t = StampMinutes(fd.cFileName + 6);
        if (t >= t0 && t <= t1 && (best.empty() || strcmp(fd.cFileName, best.c_str()) > 0)) best = fd.cFileName;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return best.empty() ? "" : LogDir() + "\\" + best;
}

std::string RunLogPath(int runIndex) {
    std::vector<Run> runs = Runs();
    if (runIndex < 0 || runIndex >= (int)runs.size()) return "";
    if (!runs[runIndex].logged) return RunCrashPath(runs[runIndex]);
    int k = 0;  // logged runs newer than this one = how many times its log has been rotated
    for (int i = 0; i < runIndex; i++) k += runs[i].logged ? 1 : 0;
    if (k > 4) return "";
    std::string p = LogPath() + (k ? "." + std::to_string(k) : "");
    return GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES ? p : "";
}

// Disk use of the build folder, measured once on a worker thread (it can hold tens of thousands of files).
static long long s_diskUse = -2;  // -2 not started, -1 measuring
static DWORD WINAPI DiskUseThread(void*) {
    std::string root = RepoRoot();
    long long n = DirSize(root.empty() ? Full(ExeDir()) : root + "\\build");
    Lk lk;
    s_diskUse = n;
    return 0;
}
long long BuildDiskUse() {
    Lk lk;
    static ULONGLONG retryAt;
    if (s_diskUse == -2 && GetTickCount64() >= retryAt) {
        s_diskUse = -1;
        HANDLE t = CreateThread(nullptr, 0, DiskUseThread, nullptr, 0, nullptr);
        if (t) {
            CloseHandle(t);
        } else {
            // The Builds page polls every frame while measuring. Back off before a new attempt.
            s_diskUse = -2;
            retryAt = GetTickCount64() + 2000;
        }
    }
    return s_diskUse < 0 ? -1 : s_diskUse;
}
void ForgetDiskUse() {
    Lk lk;
    if (s_diskUse >= 0) s_diskUse = -2;
}

bool CopyToClipboard(void* hwnd, const std::string& text) {
    std::wstring w = W(text);
    if (!OpenClipboard((HWND)hwnd)) return false;
    EmptyClipboard();
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (w.size() + 1) * sizeof(wchar_t));
    if (!mem) { CloseClipboard(); return false; }
    memcpy(GlobalLock(mem), w.c_str(), (w.size() + 1) * sizeof(wchar_t));
    GlobalUnlock(mem);
    SetClipboardData(CF_UNICODETEXT, mem);
    CloseClipboard();
    return true;
}

// ---------------------------------------------------------------- custom music

std::string MusicFolder() {  // as sdk/vfmusic.cpp's Root()
    const char* env = getenv("NICECRASH_MUSIC_DIR");
    std::string f = env ? env : Settings_Get("audio.music_folder");
    if (f.empty()) {
        const char* home = getenv("USERPROFILE");
        f = std::string(home ? home : ".") + "\\Music\\Nice Crash";
    }
    while (!f.empty() && (f.back() == '\\' || f.back() == '/')) f.pop_back();
    return f;
}

// The first MP3 frame header after an ID3v2 tag: 0 MPEG 2.5 (8 to 12 kHz), 2 MPEG 2, 3 MPEG 1, -1 none found.
static int Mp3Version(const std::wstring& path) {
    HANDLE h = CreateFileW(LongW(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return -2;  // can't tell: no note
    unsigned char b[1 << 16];
    DWORD got = 0;
    ReadFile(h, b, 10, &got, nullptr);
    if (got == 10 && !memcmp(b, "ID3", 3)) {
        LONG skip = 10 + ((b[6] & 0x7F) << 21 | (b[7] & 0x7F) << 14 | (b[8] & 0x7F) << 7 | (b[9] & 0x7F)) + (b[5] & 0x10 ? 10 : 0);
        SetFilePointer(h, skip, nullptr, FILE_BEGIN);
    } else {
        SetFilePointer(h, 0, nullptr, FILE_BEGIN);
    }
    got = 0;
    ReadFile(h, b, sizeof b, &got, nullptr);
    CloseHandle(h);
    for (DWORD i = 0; i + 4 <= got; i++) {
        if (b[i] != 0xFF || (b[i + 1] & 0xE0) != 0xE0) continue;
        const int ver = b[i + 1] >> 3 & 3, layer = b[i + 1] >> 1 & 3, rate = b[i + 2] >> 4, freq = b[i + 2] >> 2 & 3;
        if (ver != 1 && layer != 0 && rate != 15 && freq != 3) return ver;
    }
    return -1;
}

// What Windows itself calls a sound file (the extension's PerceivedType), so no list of formats is kept here.
static bool IsSoundFile(const wchar_t* name) {
    const wchar_t* dot = wcsrchr(name, L'.');
    if (!dot) return false;
    wchar_t v[32];
    DWORD n = sizeof v;
    return RegGetValueW(HKEY_CLASSES_ROOT, dot, L"PerceivedType", RRF_RT_REG_SZ, nullptr, v, &n) == ERROR_SUCCESS &&
           !_wcsicmp(v, L"audio");
}

namespace {
struct MusicWalk {
    MusicInfo& m;
    int budget = 20000;  // folder entries looked at, at most: a huge library still answers quickly
    bool full = false;   // 100 songs listed: the game stops looking
    void Note(const std::wstring& name) {
        if (m.examples.size() < 3) m.examples.push_back(A(name));
    }
    // The game's ScanMp3Folder: folders entered while depth > 0, .mp3 files listed, the rest ignored.
    void Walk(const std::wstring& dir, int depth, bool countOnly) {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(LongW(dir + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return;
        do {
            if (--budget < 0) break;
            const std::wstring name = fd.cFileName;
            if (name == L"." || name == L"..") continue;
            const bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            const size_t n = name.size();
            const bool mp3 = !isDir && n > 4 && !_wcsicmp(name.c_str() + n - 4, L".mp3");
            if (isDir) {
                if (depth > 0) Walk(dir + L"\\" + name, depth - 1, countOnly);
            } else if (mp3) {
                if (countOnly) { m.songs++; continue; }
                if (full) { m.tooMany = true; break; }
                m.songs++;
                full = m.songs >= 100;
                // The Audio page looks again every few seconds: a song unchanged since is not read again.
                const std::wstring path = dir + L"\\" + name;
                const unsigned long long stamp = (unsigned long long)fd.ftLastWriteTime.dwHighDateTime << 32 ^
                                                 fd.ftLastWriteTime.dwLowDateTime ^ fd.nFileSizeLow;
                static std::map<std::wstring, std::pair<unsigned long long, int>> known;  // one scan at a time
                auto k = known.find(path);
                const int v = k != known.end() && k->second.first == stamp ? k->second.second : Mp3Version(path);
                if (known.size() > 5000) known.clear();
                known[path] = {stamp, v};
                if (v == 0) m.lowRate++, Note(name);
                else if (v == -1) m.notReally++, Note(name);
            } else if (!countOnly && IsSoundFile(name.c_str())) {
                m.notMp3++;
                Note(name);
            }
        } while (!(full && m.tooMany) && FindNextFileW(h, &fd));
        FindClose(h);
    }
};
}  // namespace

MusicInfo ScanMusic() {
    MusicInfo m;
    m.folder = MusicFolder();
    m.isDefault = !getenv("NICECRASH_MUSIC_DIR") && !Settings_Get("audio.music_folder")[0];
    const std::wstring root = W(m.folder);
    const DWORD a = GetFileAttributesW(LongW(root).c_str());
    m.exists = a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
    if (!m.exists) return m;
    // An EXCITE TRUCK folder with songs right in it is all the game plays (game/sdmp3.cpp InitMp3TrackList).
    MusicInfo probe;
    MusicWalk et{probe};
    et.Walk(root + L"\\EXCITE TRUCK", 0, true);
    MusicWalk w{m};
    if (probe.songs > 0) {
        m.exciteTruck = true;
        w.Walk(root + L"\\EXCITE TRUCK", 0, false);
    } else {
        w.Walk(root, 8, false);
    }
    return m;
}

bool OpenMusicFolder(std::string& err) {
    const std::string f = MusicFolder();
    const std::wstring wf = W(f);
    DWORD a = GetFileAttributesW(LongW(wf).c_str());
    if (a == INVALID_FILE_ATTRIBUTES) {
        const bool isDefault = !getenv("NICECRASH_MUSIC_DIR") && !Settings_Get("audio.music_folder")[0];
        if (!isDefault) {  // a folder the player chose, maybe on a drive that isn't there now: never made up
            err = "Your music folder isn't there: " + f;
            return false;
        }
        const size_t cut = wf.find_last_of(L'\\');
        if (cut != std::wstring::npos) CreateDirectoryW(wf.substr(0, cut).c_str(), nullptr);  // Music, if even that is missing
        if (!CreateDirectoryW(wf.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
            err = "Couldn't make the folder " + f;
            return false;
        }
        LogLine("[launcher] made the music folder");
        a = GetFileAttributesW(wf.c_str());
    }
    if (!(a & FILE_ATTRIBUTE_DIRECTORY)) {
        err = f + " is a file, not a folder.";
        return false;
    }
    if (!getenv("NICECRASH_MUSIC_TEST")) OpenPath(f);  // tests: the folder is made, Explorer stays closed
    return true;
}

void OpenPath(const std::string& path) {
    ShellExecuteW(nullptr, L"open", W(path).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

}  // namespace tasks
