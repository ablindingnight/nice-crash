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
#include "kiosk.h"
#include "winraise.h"

namespace portcfg {

namespace {

bool IsDir(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
// The paths here come from the exe's own name and the environment, in Windows' own code page (UTF-8 under the release
// manifest, on Windows 10 1903 and later; the PC's code page before that). Read as UTF-8 there, a folder with an
// accented letter gave no path at all, and a portable copy in it was taken for an installed one.
std::wstring Wide(const std::string& p) {
    const int n = MultiByteToWideChar(CP_ACP, 0, p.c_str(), -1, nullptr, 0);
    if (n <= 1) return {};
    std::wstring w(n, 0);
    if (!MultiByteToWideChar(CP_ACP, 0, p.c_str(), -1, &w[0], n)) return {};
    w.resize(n - 1);
    for (auto& c : w) if (c == L'/') c = L'\\';
    if (w.compare(0, 4, L"\\\\?\\") == 0 || w.compare(0, 4, L"\\\\.\\") == 0) return w;
    const DWORD len = GetFullPathNameW(w.c_str(), 0, nullptr, nullptr);
    if (!len) return {};
    std::wstring full(len, 0);
    const DWORD got = GetFullPathNameW(w.c_str(), len, &full[0], nullptr);
    if (!got || got >= len) return {};
    full.resize(got);
    return full.compare(0, 2, L"\\\\") == 0 ? L"\\\\?\\UNC\\" + full.substr(2) : L"\\\\?\\" + full;
}
// Is this path there? 1: yes. 0: no. -1: it couldn't be told (*error says why).
int Present(const std::wstring& path, DWORD* error) {
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return 1;
    *error = GetLastError();
    return persist::Missing(*error) ? 0 : -1;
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

// FindPortableRoot(): portable.txt still couldn't be looked at after its tries (the error), for Dir() to say.
std::atomic<DWORD> g_rootUnread;

std::string FindPortableRoot() {
    const char* e = getenv("NICECRASH_PORTABLE");  // 1 or 0 overrides the two tests below
    if (e && !strcmp(e, "0")) return "";
    std::string d = InstallDir();
    if (d.empty()) return "";
    if (e && !strcmp(e, "1")) return d;
    // portable.txt that couldn't be looked at (a scanner or a sync program holding it, a drive that answers late) is not
    // a missing one: taken for missing, this run kept its settings and saves in the profile while the next one, or the
    // launcher beside it, used the folder here. Looked at again for a moment; if it still can't be told, the log says so
    // (in Dir, not here: the launcher's log asks for this very folder before it writes).
    DWORD code = 0;
    int marked = Present(Wide(d + "\\portable.txt"), &code);
    for (int tries = 0; marked < 0 && tries < 3; tries++) {
        Sleep(400);
        marked = Present(Wide(d + "\\portable.txt"), &code);
    }
    if (marked > 0) return d;
    if (marked < 0) g_rootUnread = code ? code : ERROR_ACCESS_DENIED;
    // Batocera's Windows games are folders named <name>.pc. Its Wine profile (where %LOCALAPPDATA% lives) can change
    // with the Wine runner, so saves kept there would seem to vanish.
    if (UnderWine() && d.size() > 3 && !_stricmp(d.c_str() + d.size() - 3, ".pc")) return d;
    return "";
}

void EnsureDir(const std::string& dir) {
    if (CreateDirectoryA(dir.c_str(), nullptr)) return;
    DWORD e = GetLastError();
    if (e == ERROR_ALREADY_EXISTS && IsDir(Wide(dir))) return;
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
        // Ours are named <process id>-<tick count>. Anything else with this beginning is the player's own folder.
        const wchar_t* tail = f.cFileName + leaf.size();
        size_t digits = wcsspn(tail, L"0123456789"), more = tail[digits] == L'-' ? wcsspn(tail + digits + 1, L"0123456789") : 0;
        if (!digits || !more || tail[digits + 1 + more]) continue;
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
    const std::wstring path = folder + kDoneName;
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD n = 0;
    bool ok = WriteFile(h, "1", 1, &n, nullptr) && n == 1;
    DWORD code = ok ? ERROR_SUCCESS : GetLastError();
    // Some virtual drives cannot flush. The save and settings writers go on there (lib/fileflush.h), and so does this:
    // otherwise a first copy on such a drive could never finish.
    if (ok && !FlushFileBuffers(h)) {
        code = GetLastError();
        ok = code == ERROR_INVALID_FUNCTION || code == ERROR_NOT_SUPPORTED;
    }
    CloseHandle(h);
    if (!ok) {
        DeleteFileW(path.c_str());  // never a marker that may not be whole; and a first copy's folder can then be removed
        SetLastError(code);
    }
    return ok;
}

// This run has looked through an older folder, found nothing missing, and couldn't write the marker (FillMissing).
std::atomic<bool> g_checked;
// Unattended(): nobody is there to answer a question.
std::atomic<bool> g_unattended;

// Is there a file anywhere in this folder? 1: yes. 0: no (a missing folder, or one holding only empty folders). -1: it
// couldn't be listed (*error says why): then nobody may act as if it were empty.
int HasFiles(const std::wstring& dir, DWORD* error) {
    WIN32_FIND_DATAW f;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &f);
    if (h == INVALID_HANDLE_VALUE) {
        *error = GetLastError();
        return persist::Missing(*error) ? 0 : -1;
    }
    int any = 0;
    DWORD last = ERROR_NO_MORE_FILES;
    do {
        if (!wcscmp(f.cFileName, L".") || !wcscmp(f.cFileName, L"..")) continue;
        if (f.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        any = (f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? HasFiles(dir + L"\\" + f.cFileName, error) : 1;
    } while (!any && (FindNextFileW(h, &f) || (last = GetLastError(), false)));
    FindClose(h);
    if (!any && last != ERROR_NO_MORE_FILES) {
        *error = last;
        return -1;
    }
    return any;
}

// A folder from an older version, without the marker: a whole kind of file that is missing (no settings.ini, or no save
// folder) is copied in from the profile, never over or into anything. A save folder that is there, even an empty one, is
// the player's: the profile's saves are never put into it, so the two are never mixed and saves deleted on purpose stay
// deleted. Each kind is made beside and moved into place, so a stop leaves either all of it or none, and the next run
// finishes the job. The marker is written when nothing is left to do; a copy that can't be finished leaves it out for
// the next run.
// False: something that should have been copied couldn't be (why says which step), or a folder couldn't be looked at:
// the caller tries again instead of going on with a folder that lacks the player's settings or saves.
bool FillMissing(const std::wstring& dest, const std::wstring& src, persist::Error& why) {
    int filled = 0;
    bool whole = true;
    const auto fail = [&](const char* step, DWORD code) {
        if (!why) why = {step, code};
        whole = false;
    };
    const std::wstring settings = dest + L"\\settings.ini", nand = dest + L"\\nand";
    // A path that couldn't be looked at (a scanner or a sync program holding it, a drive that answers late) is not a
    // missing one. Taken for missing, the profile's settings or saves were left behind and the marker written, so
    // no later start brought them; or a save waiting to be put back, or the marker itself, went unseen.
    DWORD e = 0;
    const int iniHere = Present(settings, &e);
    const int iniThere = iniHere == 0 ? Present(src + L"\\settings.ini", &e) : 0;
    if (iniHere < 0) fail("settings lookup", e);
    else if (iniThere < 0) fail("profile lookup", e);
    else if (iniThere > 0) {
        const std::wstring tmp = settings + L".filling";
        if (CopyFileW((src + L"\\settings.ini").c_str(), tmp.c_str(), FALSE) && MoveFileExW(tmp.c_str(), settings.c_str(), MOVEFILE_WRITE_THROUGH))
            filled++;
        else {
            fail("settings fill", GetLastError());
            DeleteFileW(tmp.c_str());
        }
    }
    // A restore that was cut off (lib/savebackup.h) leaves the player's save in nand_replaced or nand_restoring with no nand
    // beside it, and puts it back at the next start. Saves from the profile must not get in first: that one is then
    // taken for the save, and the player's own stays hidden. So no saves are brought here, and no marker is written yet.
    // Only while there is no save folder: with one beside it, such a folder is a leftover of a restore that finished
    // (the game keeps it when the save already has progress), and counting it kept the marker away for good.
    const int here = Present(nand, &e);
    int restoring = 0, there = 0;  // 1: yes, 0: no, -1: couldn't be told
    const char* step = "save lookup";
    if (here == 0) {
        step = "restore lookup";
        const int replaced = Present(dest + L"\\nand_replaced", &e);
        const int half = replaced < 0 ? replaced : Present(dest + L"\\nand_restoring", &e);
        restoring = replaced > 0 || half > 0 ? 1 : half;
        if (restoring == 0) {
            step = "profile lookup";
            const DWORD a = GetFileAttributesW((src + L"\\nand").c_str());
            if (a == INVALID_FILE_ATTRIBUTES) {
                e = GetLastError();
                there = persist::Missing(e) ? 0 : -1;
            } else if ((a & FILE_ATTRIBUTE_DIRECTORY) && !(a & FILE_ATTRIBUTE_REPARSE_POINT)) {
                step = "enumerate";
                there = HasFiles(src + L"\\nand", &e);
            }
        }
    }
    if (here < 0 || restoring < 0 || there < 0) fail(step, e);
    else if (there > 0) {
        const std::wstring tmp = nand + L".filling";
        RemoveTree(tmp);
        FirstCopy copy;
        const size_t before = copy.files.size();
        // Moved into place only where there is still no save folder: one that appeared meanwhile (another program, a
        // sync) makes the move fail, and it stays as it is.
        bool ok = copy.Tree(src + L"\\nand", tmp);
        if (ok && (MoveFileExW(tmp.c_str(), nand.c_str(), MOVEFILE_WRITE_THROUGH) || copy.Fail("save move", GetLastError())))
            filled += (int)(copy.files.size() - before);
        else {
            fail(copy.error.step, copy.error.code);
            copy.Discard();
        }
    }
    if (whole && filled) fprintf(stderr, "[portable] filled %d missing files from the profile\n", filled);
    if (whole && restoring == 0 && !WriteDone(dest)) {
        // A folder that can take no new file (write-protected, a full drive, a protected Documents folder): when nothing
        // was missing it is as complete as it gets, and it started before there was a marker. Said once in the log (why),
        // and not looked through again in this run. After a fill the caller tries once more, and ends up here.
        const DWORD code = GetLastError();
        if (filled) fail("marker", code);
        else {
            if (!why) why = {"marker", code};
            g_checked = true;
        }
    }
    return whole;
}

// The first portable run takes the settings and saves along from the profile, if this PC already has some. The disc
// import is not copied: its paths point into the profile, so the launcher imports again.
// The copy is made complete beside the final folder and moved into place, so a run that stops half-way (a crash, a power cut)
// can't leave a folder that later runs take for the finished copy. False: it could not be made (nothing is left half done).
// why: the step that failed, in the first copy or in filling an older folder. Not logged here: the launcher's log lives in
// this folder, so Dir() says it once the folder is there.
bool MakePortableDir(const std::string& data, const std::string& dir, persist::Error& why) {
    const auto dest = Wide(dir);
    if (dest.empty()) return false;
    // A marker that couldn't be looked at is not a missing one either: a folder that has it is never filled again.
    DWORD markerError = 0;
    const int marked = !IsDir(dest) ? 0 : g_checked ? 1 : Present(dest + kDoneName, &markerError);
    if (marked > 0) return true;
    if (marked < 0) {
        why = {"marker lookup", markerError};
        return false;
    }
    const auto parent = Wide(data), src = Wide(ProfileDir());
    if (src.empty() || parent.empty()) return false;
    if (!CreateDirectoryW(parent.c_str(), nullptr) && !IsDir(parent)) return false;

    // The launcher and the game can both be here on a first run: one makes the copy, the other waits for it.
    unsigned long long hash = 1469598103934665603ULL;  // FNV-1a of the folder, a mutex name of its own
    for (wchar_t c : dest) hash = (hash ^ (unsigned long long)towlower(c)) * 1099511628211ULL;
    wchar_t name[64];
    swprintf(name, 64, L"NiceCrashPortableCopy-%016llx", hash);
    const HANDLE mutex = CreateMutexW(nullptr, FALSE, name);
    const DWORD got = mutex ? WaitForSingleObject(mutex, 15000) : WAIT_FAILED;
    const DWORD waitError = got == WAIT_FAILED ? GetLastError() : (DWORD)WAIT_TIMEOUT;
    const bool mine = got == WAIT_OBJECT_0 || got == WAIT_ABANDONED;
    bool ok = IsDir(dest);  // the other one may have finished while we waited
    if (ok) {
        // An older folder is only completed by the one that holds the mutex; the one that waited in vain tries again.
        // So does one that got no mutex at all (another copy's, started under another account, can't be opened): the
        // other one may be filling the folder right now.
        const int now = Present(dest + kDoneName, &markerError);
        if (now > 0) {
        } else if (now < 0) {
            why = {"marker lookup", markerError};
            ok = false;
        } else if (!mine) {
            why = {"wait", waitError};
            ok = false;
        } else {
            ok = FillMissing(dest, src, why);
        }
    } else {
        if (mine) RemoveOldPartials(dest);
        // A killed process can leave a partial sibling: a new name every time, and never adopted.
        const auto tmp = dest + L".migrating-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
        FirstCopy copy;
        if (copy.Folder(tmp) && copy.Optional(src + L"\\settings.ini", tmp + L"\\settings.ini", false) &&
            copy.Optional(src + L"\\nand", tmp + L"\\nand", true) &&
            // A restore cut off in the profile left the player's save in nand_replaced (lib/savebackup.h): it comes along as
            // it is, and the game puts it back at its start. Left behind, this copy began with no progress at all.
            copy.Optional(src + L"\\nand_replaced", tmp + L"\\nand_replaced", true) &&
            (WriteDone(tmp) || copy.Fail("marker", GetLastError())) &&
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


void Unattended() { g_unattended = true; }

// <userdata>\nicecrash_start_log.txt: why the last start that couldn't get its folder closed, with the time. Written
// whole each time (one line), and only if the folder for everything the game writes is there to take it.
const char kStartLog[] = "\\nicecrash_start_log.txt";
static void WriteStartLog(const std::string& data, const char* line) {
    const std::wstring path = Wide(data + kStartLog);
    if (path.empty()) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    char text[320];
    const int n = snprintf(text, sizeof text, "%04d-%02d-%02d %02d:%02d:%02d %s\r\n", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
                           t.wSecond, line);
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD wrote = 0;
    if (n > 0) WriteFile(h, text, (DWORD)(n < (int)sizeof text ? n : (int)sizeof text - 1), &wrote, nullptr);
    CloseHandle(h);
}

std::string Dir() {
    const std::string& data = UserDataDir();
    // portable.txt that stayed unreadable is said once, and only here, where both answers stand: the launcher's log
    // asks for this folder before it writes, and asking while PortableRoot or UserDataDir was still being worked out
    // never came back.
    if (const DWORD code = g_rootUnread.exchange(0)) persist::Report("portable", {"portable.txt lookup", code});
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
        // Nobody can answer a box in a Batocera run (often with a pad only), a hidden one, or a mode without a window
        // that another program waits for: say which step failed and close, as the save code does. Straight to
        // stderr, and into a small file beside the folder (kStartLog): the launcher's log lives in the folder that
        // isn't there, and on Batocera nobody sees stderr.
        if (g_unattended || kiosk::Console() || getenv("NICECRASH_HIDEWINDOW")) {
            const persist::Error& e = first ? first : why;
            char line[256];
            snprintf(line, sizeof line, "[portable copy] %s failed (%s=%lu): closing (no box in a hidden, kiosk or windowless run)",
                     e.step ? e.step : "copy", e.domain, (unsigned long)e.code);
            fprintf(stderr, "%s\n", line);
            fflush(stderr);
            WriteStartLog(data, line);
            ExitProcess(1);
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
