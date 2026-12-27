// Installing an update: see update.h.
#include "update.h"

#include <windows.h>
#include <bcrypt.h>
#include <winhttp.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

#include "portconfig.h"
#include "project.h"
#include "savebackup.h"
#include "settings.h"
#include "tasks.h"
#include "unzip.h"

namespace update {
namespace {

typedef std::vector<uint8_t> Bytes;

std::mutex g_mu;
Progress g_p;
std::atomic<bool> g_cancel{false};
int g_holds = 0;  // under g_mu
bool (*g_busy)() = nullptr;
std::wstring g_files, g_aside;  // where this run unpacks, and where a rollback puts what it takes out
HWND g_doneWindow;
UINT g_doneMsg;

void Set(Phase ph, const std::wstring& text, float part = -1) {
    std::lock_guard<std::mutex> l(g_mu);
    if (g_cancel && ph < SWAPPING) return;  // "Cancelling" stays until it has stopped
    g_p.phase = ph;
    g_p.text = text;
    g_p.part = part;
}

// ---- files. Paths go through \\?\ so that an install in a deep folder works too.
std::wstring Wide(const std::string& s) {  // UTF-8
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    if (n) MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}
std::wstring Root() {  // the install folder, the parent of build\ where the launcher is
    static const std::wstring r = [] {
        wchar_t b[2048];
        const DWORD n = GetModuleFileNameW(nullptr, b, 2048);
        std::wstring d(b, n < 2048 ? n : 0);
        for (int i = 0; i < 2; i++) {
            const size_t cut = d.find_last_of(L"\\/");
            if (cut == std::wstring::npos) return std::wstring();
            const std::wstring last = d.substr(cut + 1);
            d.resize(cut);
            if (i == 1 && _wcsicmp(last.c_str(), L"build")) return std::wstring();
        }
        if (d.size() > 2 && d[1] == L':') d = L"\\\\?\\" + d;
        return d;
    }();
    return r;
}
std::wstring New() { return Root() + L"\\update.new"; }
std::wstring Old() { return Root() + L"\\update.old"; }
std::wstring Win(std::string rel) {  // "build/x" -> L"\\build\\x"
    for (char& c : rel)
        if (c == '/') c = '\\';
    return L"\\" + Wide(rel);
}
// New folders for each run: something in an older one may still be open (a NiceCrash.exe that was renamed while it ran).
void FreshNames() {
    const std::wstring id = std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    g_files = New() + L"\\files-" + id;
    g_aside = New() + L"\\aside-" + id;
}
bool Exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

void MakeParents(const std::wstring& file) {
    for (size_t i = Root().size() + 1; (i = file.find(L'\\', i)) != std::wstring::npos; i++)
        CreateDirectoryW(file.substr(0, i).c_str(), nullptr);
}

// Only ever called for New() and Old(). True when it is gone.
bool RemoveTree(const std::wstring& dir) {
    WIN32_FIND_DATAW fd;
    const HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            const std::wstring p = dir + L"\\" + fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL);
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) DeleteFileW(p.c_str());
            else if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) RemoveDirectoryW(p.c_str());  // the link only
            else RemoveTree(p);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir.c_str());
    return !Exists(dir);
}

bool WriteWhole(const std::wstring& p, const void* data, size_t n) {
    const HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD got = 0;
    const bool ok = WriteFile(h, data, (DWORD)n, &got, nullptr) && got == n && FlushFileBuffers(h);
    CloseHandle(h);
    return ok;
}
bool ReadWhole(const std::wstring& p, Bytes& out) {
    const HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                 OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    DWORD got = 0;
    bool ok = GetFileSizeEx(h, &sz) && sz.QuadPart < (1ll << 30);
    if (ok) {
        out.resize((size_t)sz.QuadPart);
        ok = out.empty() || (ReadFile(h, out.data(), (DWORD)out.size(), &got, nullptr) && got == out.size());
    }
    CloseHandle(h);
    return ok;
}

// One at a time on these folders: an update, or the tidying-up after one. Also against a launcher of another Windows user or
// an administrator's, which the launcher's own "already open" check can miss. The file goes away with its handle.
class Lock {
    HANDLE h_ = INVALID_HANDLE_VALUE;

public:
    explicit Lock(int ms) {
        for (;; ms -= 100) {
            h_ = CreateFileW((Root() + L"\\update.lock").c_str(), GENERIC_WRITE | DELETE, 0, nullptr, OPEN_ALWAYS,
                             FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
            if (h_ != INVALID_HANDLE_VALUE || ms <= 0) return;
            const DWORD e = GetLastError();
            if (e != ERROR_SHARING_VIOLATION && e != ERROR_ACCESS_DENIED) return;  // denied: also while it is being deleted
            if (e == ERROR_ACCESS_DENIED && ms > 1000) ms = 1000;
            Sleep(100);
        }
    }
    ~Lock() {
        if (h_ != INVALID_HANDLE_VALUE) CloseHandle(h_);
    }
    Lock(const Lock&) = delete;
    explicit operator bool() const { return h_ != INVALID_HANDLE_VALUE; }
};

// Antivirus programs hold a new file for a moment: a few tries, 4 s in all.
bool Move(const std::wstring& from, const std::wstring& to) {
    for (int i = 0; i < 16; i++) {
        if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_WRITE_THROUGH)) return true;
        const DWORD e = GetLastError();
        if (e != ERROR_SHARING_VIOLATION && e != ERROR_ACCESS_DENIED && e != ERROR_LOCK_VIOLATION) return false;
        Sleep(250);
    }
    return false;
}

std::string Sha256(const Bytes& b) {
    BCRYPT_ALG_HANDLE a = nullptr;
    BCRYPT_HASH_HANDLE h = nullptr;
    uint8_t d[32] = {};
    bool ok = BCryptOpenAlgorithmProvider(&a, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0 &&
              BCryptCreateHash(a, &h, nullptr, 0, nullptr, 0, 0) == 0 &&
              BCryptHashData(h, (PUCHAR)b.data(), (ULONG)b.size(), 0) == 0 && BCryptFinishHash(h, d, 32, 0) == 0;
    if (h) BCryptDestroyHash(h);
    if (a) BCryptCloseAlgorithmProvider(a, 0);
    if (!ok) return "";
    std::string s;
    for (uint8_t x : d) {
        char t[3];
        snprintf(t, 3, "%02x", x);
        s += t;
    }
    return s;
}

// ---- the swap, and the way back. update.old\files.txt is written before anything moves, a line for each file:
// "<SHA-256 of the old file, or - for a file that is new> <SHA-256 of the new one, or - for one taken out> <path>". The old
// files go to update.old.
// update.old\swapped: the new launcher has reported that it works. Until then keep the rollback journal live.
struct Item {
    bool replaced;
    std::string rel, oldSum, newSum;
};

// {} for a list that can't be read (`readable` false: a sharing error, say) or isn't whole (cut off, or damaged).
std::vector<Item> ReadList(bool* readable = nullptr) {
    std::vector<Item> v;
    Bytes b;
    const bool got = ReadWhole(Old() + L"\\files.txt", b);
    if (readable) *readable = got;
    if (!got) return v;
    std::string line;
    for (uint8_t c : b) {
        if (c != '\n') { line += (char)c; continue; }
        const size_t a = line.find(' '), b2 = a == std::string::npos ? a : line.find(' ', a + 1);
        if (b2 == std::string::npos || b2 + 1 == line.size()) return {};
        v.push_back({line[0] != '-', line.substr(b2 + 1), line.substr(0, a), line.substr(a + 1, b2 - a - 1)});
        line.clear();
    }
    if (!line.empty()) return {};
    return v;
}

// True when update.old holds nothing but the journal (or its unfinished copy): no file has been moved yet.
bool OnlyTheJournal() {
    WIN32_FIND_DATAW f;
    const HANDLE h = FindFirstFileW((Old() + L"\\*").c_str(), &f);
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND;
    bool only = true;
    do {
        const std::wstring n = f.cFileName;
        if (n != L"." && n != L".." && _wcsicmp(n.c_str(), L"files.txt") && _wcsicmp(n.c_str(), L"files.txt.tmp")) only = false;
    } while (only && FindNextFileW(h, &f));
    FindClose(h);
    return only;
}

// Only a definite match permits rollback. A sharing error is not evidence either way.
// Keep the whole journal on uncertainty, even when another row was manually replaced.
enum class SwapState { Match, Changed, Retry };
SwapState InspectSwap(const std::vector<Item>& items) {
    if (items.empty()) return SwapState::Retry;
    auto present = [](const std::wstring& path, bool& found) {
        found = GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
        const DWORD e = GetLastError();
        return found || e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND;
    };
    bool changed = false;
    for (const Item& i : items) {
        Bytes b;
        const std::wstring at = Root() + Win(i.rel);
        bool here, moved;
        if (!present(at, here) || !present(Old() + Win(i.rel), moved)) return SwapState::Retry;
        if (here && !ReadWhole(at, b)) return SwapState::Retry;
        const std::string sum = here ? Sha256(b) : "";
        if (here && sum.empty()) return SwapState::Retry;
        if (i.replaced && !moved ? sum != i.oldSum : here && sum != i.newSum) changed = true;
    }
    return changed ? SwapState::Changed : SwapState::Match;
}

// Use the same list we just checked. A missing or unreadable list must never count as success.
bool RollBack(std::set<std::string>* restored = nullptr, const std::vector<Item>& v = ReadList()) {
    DeleteFileW((Old() + L"\\swapped").c_str());
    if (v.empty()) return false;
    bool ok = true;
    for (size_t i = v.size(); i--;) {
        const std::wstring at = Root() + Win(v[i].rel), old = Old() + Win(v[i].rel), aside = g_aside + Win(v[i].rel);
        const bool haveOld = Exists(old);
        if (v[i].replaced && !haveOld) continue;  // not reached
        if (Exists(at)) {
            MakeParents(aside);
            DeleteFileW(aside.c_str());
            if (!Move(at, aside)) { ok = false; continue; }
        }
        if (!haveOld) continue;
        if (!Move(old, at)) ok = false;
        else if (restored) restored->insert(v[i].rel);
    }
    if (ok) DeleteFileW((Old() + L"\\files.txt").c_str());
    return ok;
}

// ---- the download
struct Net {  // one connection to the file
    HINTERNET s = nullptr, c = nullptr, r = nullptr;
    ~Net() {
        for (HINTERNET h : {r, c, s})
            if (h) WinHttpCloseHandle(h);
    }
};

// Appends to `out` from where it ends. 1: complete. 0: cut off (try again). -1: no use trying again.
int Pull(const Result& r, Bytes& out) {
    auto tick = [&] {
        wchar_t t[64];
        swprintf(t, 64, L"Downloading: %.0f of %.0f MB", out.size() / 1e6, r.assetSize / 1e6);
        Set(DOWNLOADING, t, (float)((double)out.size() / (double)r.assetSize));
    };
    const size_t want = (size_t)r.assetSize;
    if (const char* t = getenv("NICECRASH_UPDATE_TEST")) {  // <folder>\cut.txt "<bytes> <times>": the connection breaks there
        Bytes all;
        if (!ReadWhole(Wide(std::string(t) + "\\asset.zip"), all)) return -1;
        static size_t cut = 0;
        static int times = -1;
        if (times < 0) {
            times = 0;
            if (FILE* f = fopen((std::string(t) + "\\cut.txt").c_str(), "r")) {
                unsigned long n = 0;
                if (fscanf(f, "%lu %d", &n, &times) == 2) cut = n;
                fclose(f);
            }
        }
        const size_t stop = times > 0 ? std::min(all.size(), out.size() + cut) : all.size();
        const bool cutNow = times > 0;
        if (times > 0) times--;
        while (out.size() < stop && !g_cancel) {
            const size_t n = std::min<size_t>(1 << 20, stop - out.size());
            out.insert(out.end(), all.begin() + out.size(), all.begin() + out.size() + n);
            tick();
            Sleep(getenv("NICECRASH_UPDATE_TEST_MS") ? atoi(getenv("NICECRASH_UPDATE_TEST_MS")) : 5);
        }
        return g_cancel ? -1 : cutNow ? 0 : 1;
    }
    Net n;
    const std::wstring url = Wide(r.assetUrl), host = L"github.com", prefix = L"https://" + host;
    if (url.compare(0, prefix.size() + 1, prefix + L"/") != 0) return -1;
    n.s = WinHttpOpen(L"NiceCrash-launcher/" LAUNCHER_VERSION, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                      WINHTTP_NO_PROXY_BYPASS, 0);
    if (!n.s) return 0;
    WinHttpSetTimeouts(n.s, 10000, 10000, 20000, 20000);
    n.c = WinHttpConnect(n.s, host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
    // GitHub sends the request on to its file server; WinHTTP follows that, but never from https to http.
    n.r = n.c ? WinHttpOpenRequest(n.c, L"GET", url.c_str() + prefix.size(), nullptr, WINHTTP_NO_REFERER,
                                   WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
              : nullptr;
    if (!n.r) return 0;
    wchar_t range[64] = L"";
    if (!out.empty()) swprintf(range, 64, L"Range: bytes=%llu-\r\n", (unsigned long long)out.size());
    if (!WinHttpSendRequest(n.r, *range ? range : WINHTTP_NO_ADDITIONAL_HEADERS, *range ? (DWORD)-1L : 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(n.r, nullptr))
        return 0;
    DWORD status = 0, sz = sizeof status;
    WinHttpQueryHeaders(n.r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz,
                        WINHTTP_NO_HEADER_INDEX);
    if (status == 200) out.clear();  // the whole file again
    else if (status != 206) return status >= 500 ? 0 : -1;
    Bytes buf(256 << 10);
    while (out.size() < want) {
        DWORD got = 0;
        if (g_cancel) return -1;
        if (!WinHttpReadData(n.r, buf.data(), (DWORD)std::min(buf.size(), want - out.size()), &got) || got == 0) return 0;
        out.insert(out.end(), buf.begin(), buf.begin() + got);
        tick();
    }
    return 1;
}

// ---- the package
const char kTop[] = "NiceCrash/";  // everything in a release zip is in this folder

// A path inside the install folder that an update may write: nothing that climbs out, and nothing of the player's.
bool SafePath(const std::string& rel) {
    if (rel.empty() || rel.size() > 150 || rel.back() == '/') return false;
    size_t i = 0;
    while (i <= rel.size()) {
        size_t e = rel.find('/', i);
        if (e == std::string::npos) e = rel.size();
        const std::string part = rel.substr(i, e - i);
        if (part.empty() || part.front() == ' ' || part.back() == '.' || part.back() == ' ') return false;  // ".", ".." too
        for (char c : part)
            if (!isalnum((unsigned char)c) && !strchr("._-+ ()", c)) return false;
        if (i == 0)
            for (const char* own : {"userdata", "recompdata", "portable.txt", "settings.ini", "nand", "update.old", "update.new", "update.lock"})
                if (!_stricmp(part.c_str(), own)) return false;
        i = e + 1;
    }
    return true;
}

// Unpacks into update.new\files; fills `items` with the files that differ from the installed ones. "" or what went wrong.
std::wstring Unpack(const Bytes& zip, std::vector<Item>& items) {
    static const wchar_t odd[] = L"The download isn't a Nice Crash package. Nothing was changed.";
    std::vector<unzip::Entry> list;
    if (!unzip::List(zip, list) || list.size() > 2000) return odd;
    std::set<std::string> names;
    unsigned long long total = 0;
    for (const unzip::Entry& e : list) {
        if (e.name.compare(0, sizeof kTop - 1, kTop) != 0) return odd;
        const std::string rel = e.name.substr(sizeof kTop - 1);
        if (e.name.back() == '/') continue;
        if (!SafePath(rel) || !names.insert(rel).second) return odd;
        total += e.size;
    }
    for (const char* need : {"NiceCrash.exe", "build/NiceCrash.exe", "build/NiceCrashGame.exe", "build/build_info.txt"})
        if (!names.count(need)) return odd;
    // Files a release may or may not have: one the new version doesn't ship is taken out (into update.old, so that a
    // rollback puts it back), never left behind from an older version. The 64-bit game: the launcher offers it only
    // while it is there, and an old one doesn't belong with a newer launcher and 32-bit game.
    static const char* const kOptional[] = {"build/NiceCrashGame64.exe"};
    ULARGE_INTEGER room{};
    if (total > (1ull << 30)) return odd;
    if (GetDiskFreeSpaceExW((Root() + L"\\").c_str(), &room, nullptr, nullptr) && room.QuadPart < total + (64ull << 20))
        return L"Not enough room on the drive with Nice Crash. Nothing was changed.";
    size_t done = 0;
    for (const unzip::Entry& e : list) {
        if (g_cancel) return L"";
        if (e.name.back() == '/') continue;
        const std::string rel = e.name.substr(sizeof kTop - 1);
        Bytes b, have;
        if (!unzip::Extract(zip, e, b)) return odd;
        const bool exists = Exists(Root() + Win(rel));
        if (exists && !ReadWhole(Root() + Win(rel), have))
            return L"Another program is using " + Wide(rel) + L". Nothing was changed.";
        if (!exists || have != b) {
            const std::wstring to = g_files + Win(rel);
            MakeParents(to);
            if (!WriteWhole(to, b.data(), b.size()))
                return L"Couldn't write in Nice Crash's folder. Nothing was changed.";
            items.push_back({exists, rel, exists ? Sha256(have) : "-", Sha256(b)});
        }
        Set(UNPACKING, L"Unpacking", (float)++done / (float)list.size());
    }
    for (const char* rel : kOptional) {
        Bytes have;
        if (names.count(rel) || !Exists(Root() + Win(rel))) continue;
        if (!ReadWhole(Root() + Win(rel), have)) return L"Another program is using " + Wide(rel) + L". Nothing was changed.";
        items.push_back({true, rel, Sha256(have), "-"});
    }
    return L"";
}

bool GameOpen() { return tasks::GameRunning() || savebackup::GameHasSave() || FindWindowW(L"NiceCrashGame", nullptr); }

std::wstring Swap(const std::vector<Item>& items) {
    std::string list;
    for (const Item& i : items) list += i.oldSum + " " + i.newSum + " " + i.rel + "\n";
    // Written beside and moved into place: a files.txt that exists is whole, and a cut-off write leaves only files.txt.tmp.
    if (!RemoveTree(Old()) || !CreateDirectoryW(Old().c_str(), nullptr) ||
        !WriteWhole(Old() + L"\\files.txt.tmp", list.data(), list.size()) ||
        !Move(Old() + L"\\files.txt.tmp", Old() + L"\\files.txt"))
        return L"Couldn't write in Nice Crash's folder. Nothing was changed.";
    for (const Item& i : items) {
        const std::wstring at = Root() + Win(i.rel), old = Old() + Win(i.rel);
        MakeParents(at);
        MakeParents(old);
        const bool out = i.newSum == "-";  // taken out: nothing comes in its place
        if ((i.replaced && !Move(at, old)) || (!out && !Move(g_files + Win(i.rel), at))) {
            tasks::LogLine("[update] cannot replace %s (error %lu)", i.rel.c_str(), GetLastError());
            if (RollBack()) return L"Another program is using " + Wide(i.rel) + L". The version you had is back in place.";
            return L"The update failed and some files couldn't be put back. Restart the PC, then open Nice Crash again.";
        }
    }
    // Reserve and flush the marker now. Publish it only after the launcher answers.
    if (!WriteWhole(Old() + L"\\swapped.tmp", "1", 1)) {
        if (!RollBack())
            return L"The update failed and some files couldn't be put back. Restart the PC, then open Nice Crash again.";
        return L"Couldn't write in Nice Crash's folder. The version you had is back in place.";
    }
    return L"";
}

std::wstring EventName(DWORD pid) { return L"NiceCrashUpdated-" + std::to_wstring(pid); }

// The launcher that is in place now; it waits for this one to end before it opens.
bool StartLauncher(PROCESS_INFORMATION& pi) {
    std::wstring dir = Root() + L"\\build";
    if (dir.compare(0, 4, L"\\\\?\\") == 0) dir = dir.substr(4);  // a program doesn't start in a \\?\ folder
    const std::wstring exe = dir + L"\\NiceCrash.exe";
    std::wstring cmd = L"\"" + exe + L"\" --after-update " + std::to_wstring(GetCurrentProcessId());
    STARTUPINFOW si{};
    si.cb = sizeof si;
    if (!CreateProcessW(exe.c_str(), &cmd[0], nullptr, nullptr, FALSE, 0, nullptr, dir.c_str(), &si, &pi)) return false;
    AllowSetForegroundWindow(pi.dwProcessId);
    return true;
}

// Starts the new version and waits until it says that it works.
bool StartNew() {
    const HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, EventName(GetCurrentProcessId()).c_str());
    if (!ev) return false;
    PROCESS_INFORMATION pi{};
    bool ok = false;
    if (StartLauncher(pi)) {
        const HANDLE h[2] = {ev, pi.hProcess};
        ok = WaitForMultipleObjects(2, h, FALSE, 45000) == WAIT_OBJECT_0;
        // The new launcher waits for this process to exit. On failure, stop it before restoring its files.
        if (ok && !Move(Old() + L"\\swapped.tmp", Old() + L"\\swapped")) {
            tasks::LogLine("[update] cannot confirm the new version (error %lu)", GetLastError());
            ok = false;
        }
        if (!ok) {
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 5000);
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    CloseHandle(ev);
    return ok;
}

// "" when the new launcher runs; else why not. The old version is in place then.
std::wstring Work(const Result& r) {
    FreshNames();
    if (GameOpen()) return L"The game is running. Close it, then update.";
    if (g_busy && g_busy()) return L"Something is still being prepared. Update when that has finished.";
    if (Exists(Old() + L"\\files.txt") && !Exists(Old() + L"\\swapped"))  // holds files of an update that couldn't be undone
        return L"An earlier update didn't finish. Close Nice Crash, open it again, then update.";
    RemoveTree(New());
    if (!CreateDirectoryW(New().c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
        return L"Couldn't write in Nice Crash's folder. Get the new version from its page instead.";
    Bytes zip;
    zip.reserve((size_t)r.assetSize);
    int got = 0;
    size_t before = 0;
    for (int tries = 0; tries < 5 && !g_cancel; tries++) {
        if (tries) Sleep(tries * 1000);
        got = Pull(r, zip);
        if (got) break;
        if (zip.size() > before) tries = 0;  // it moves on: not a lost cause
        before = std::max(before, zip.size());
    }
    if (g_cancel) return L"";
    if (got != 1) return L"The download broke off. Nothing was changed. Try again.";
    Set(VERIFYING, L"Checking the download");
    if ((long long)zip.size() != r.assetSize || Sha256(zip) != r.assetSha256) {
        tasks::LogLine("[update] %s: the SHA-256 does not match", r.assetUrl.c_str());
        return L"The download is damaged, so it wasn't used. Nothing was changed. Try again.";
    }
    Set(UNPACKING, L"Unpacking", 0);
    std::vector<Item> items;
    const std::wstring bad = Unpack(zip, items);
    if (!bad.empty() || g_cancel) return bad;
    Bytes().swap(zip);
    if (items.empty()) return L"That version's files are already here.";
    // The programs last, so that a power cut half-way leaves one that can put things right.
    std::stable_partition(items.begin(), items.end(), [](const Item& i) {
        return i.rel != "NiceCrash.exe" && i.rel != "build/NiceCrash.exe";
    });
    for (int i = 0;; i++) {  // From here no Cancel, and nothing new starts (Hold).
        std::unique_lock<std::mutex> l(g_mu);
        if (g_cancel) return L"";
        if (g_holds && i < 600) {
            l.unlock();
            Sleep(50);
            continue;
        }
        g_p.phase = SWAPPING;
        g_p.text = L"Putting the new version in place";
        g_p.part = -1;
        break;
    }
    if (GameOpen()) return L"The game is running. Close it, then update.";
    if (g_busy && g_busy()) return L"Something is still being prepared. Update when that has finished.";
    // Under the save's claim: a game started since the check above can't back up into the same folder meanwhile.
    if (savebackup::Guarded()) {
        const int backed = savebackup::BackUpClaimed();
        if (backed == -2) return L"The game is running. Close it, then update.";
        if (backed < 0) return L"Couldn't back up your save, so nothing was changed.";
    }
    const std::wstring why = Swap(items);
    if (!why.empty()) return why;
    Set(STARTING, L"Starting the new version");
    Settings_FlushWithRetry();
    if (StartNew()) return L"";
    tasks::LogLine("[update] could not confirm startup: putting the old version back");
    return RollBack() ? L"The new version didn't start, so the one you had is back in place."
                      : L"The new version didn't start, and some files couldn't be put back. Restart the PC, then open Nice Crash again.";
}

}  // namespace

bool CanInstall(const Result& r) {
    return r.state == AVAILABLE && !r.assetUrl.empty() && !Managed() && !portcfg::UnderWine() && tasks::Prebuilt() &&
           !Root().empty() && Exists(Root() + L"\\NiceCrash.exe") && Exists(Root() + L"\\build\\build_info.txt");
}

void Install(const Result& r) {
    {
        std::lock_guard<std::mutex> l(g_mu);
        if (g_p.Busy() || g_p.phase == HANDED_OVER) return;
        g_cancel = false;
        g_p = Progress();
        g_p.phase = DOWNLOADING;
        g_p.text = L"Starting the download";
        g_p.tag = r.tag;
        g_p.since = GetTickCount64();
    }
    std::thread([r] {
        tasks::LogLine("[update] to %ls: %s", r.tag.c_str(), r.assetUrl.c_str());
        const Lock lock(25000);  // the tidying-up after the last one may still be at it
        if (!lock) {  // nothing of ours in there: touch nothing
            Set(STOPPED, L"Couldn't write in Nice Crash's folder. Get the new version from its page instead.");
            return;
        }
        const std::wstring why = Work(r);
        if (InstallProgress().phase == STARTING && why.empty()) {
            Set(HANDED_OVER, L"The new version is open");
            if (g_doneWindow) PostMessageW(g_doneWindow, g_doneMsg, 0, 0);
            return;
        }
        // update.old stays only if files couldn't go back: the next start tries again.
        if (!Exists(Old() + L"\\files.txt")) RemoveTree(Old());
        RemoveTree(New());
        if (!why.empty()) tasks::LogLine("[update] stopped: %ls", why.c_str());
        Set(STOPPED, why);
    }).detach();
}

void CancelInstall() {
    std::lock_guard<std::mutex> l(g_mu);
    if (!g_p.Busy() || g_p.Final()) return;
    g_cancel = true;
    g_p.text = L"Cancelling";
}

bool Progress::CancelReady() const { return Busy() && !Final() && GetTickCount64() - since > 1500; }

Progress InstallProgress() {
    std::lock_guard<std::mutex> l(g_mu);
    return g_p;
}

void SetDoneWindow(void* hwnd, unsigned msg) {
    g_doneWindow = (HWND)hwnd;
    g_doneMsg = msg;
}

bool ReportRunning(unsigned long oldPid) {
    bool updated = false;
    const HANDLE old = OpenProcess(SYNCHRONIZE, FALSE, oldPid);
    if (const HANDLE ev = OpenEventW(EVENT_MODIFY_STATE, FALSE, EventName(oldPid).c_str())) {
        updated = SetEvent(ev) != 0;
        CloseHandle(ev);
    }
    if (old) {
        WaitForSingleObject(old, 20000);
        CloseHandle(old);
    }
    return updated;
}

void SetBusyCheck(bool (*busy)()) { g_busy = busy; }

Hold::Hold() {
    std::lock_guard<std::mutex> l(g_mu);
    ok = !g_p.Final();
    if (ok) g_holds++;
}
Hold::~Hold() {
    if (!ok) return;
    std::lock_guard<std::mutex> l(g_mu);
    g_holds--;
}

bool MayClose() {
    std::lock_guard<std::mutex> l(g_mu);
    if (g_p.Final() && g_p.phase != HANDED_OVER) return false;
    g_cancel = true;
    return true;
}

bool TidyUp(bool afterUpdate) {
    if (Root().empty() || (!Exists(Old()) && !Exists(New()))) return false;
    std::unique_ptr<Lock> lock(new Lock(5000));
    if (!*lock) return false;  // another launcher is at work here
    FreshNames();
    const bool pending = !afterUpdate && Exists(Old() + L"\\files.txt") && !Exists(Old() + L"\\swapped");
    bool readable = true;
    const auto items = pending ? ReadList(&readable) : std::vector<Item>{};
    // A list that is empty or cut off, with nothing else in update.old, is from a stop before the first file was moved (older
    // versions wrote it in place): there is nothing to put back. Without this such a stop would block every later update.
    const bool nothingMoved = pending && readable && items.empty() && OnlyTheJournal();
    const SwapState state = pending && !nothingMoved ? InspectSwap(items) : SwapState::Match;
    if (nothingMoved) {
        tasks::LogLine("[update] the last one was cut off before it changed anything");
    } else if (state == SwapState::Retry) {
        tasks::LogLine("[update] cannot verify the interrupted update. Keeping its files to retry on next start");
        return false;
    }
    if (state == SwapState::Changed) {
        tasks::LogLine("[update] the last one was cut off, but these files were replaced since: left as they are");
    } else if (pending && !nothingMoved && state == SwapState::Match) {
        std::set<std::string> back;
        const bool ok = RollBack(&back, items);
        tasks::LogLine("[update] the last one was cut off: %s", ok ? "the old version is back" : "some files could not be put back");
        if (!ok) return false;  // the next start tries again
        if (back.count("build/NiceCrash.exe")) {
            PROCESS_INFORMATION pi{};
            lock.reset();
            if (StartLauncher(pi)) {
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
                return true;
            }
        }
    }
    DeleteFileW((Old() + L"\\files.txt").c_str());  // the list first: without it nothing is ever put back
    lock.reset();
    // The old top NiceCrash.exe may run for a moment yet (it waits for the old launcher): a few tries.
    std::thread([] {
        const Lock l(0);
        if (!l) return;
        for (int i = 0; i < 40; i++) {
            const bool a = RemoveTree(Old()), b = RemoveTree(New());
            if (a && b) return;
            Sleep(500);
        }
    }).detach();
    return false;
}

}  // namespace update
