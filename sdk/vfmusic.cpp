// Host SDK: VF, the SD card's FAT file system (game/sdmp3.cpp's custom soundtrack), served from a music folder.
//
// The Wii game plays MP3s from an SD card: an "EXCITE TRUCK" folder first, else the whole card (8 folders deep),
// up to 100 tracks, decoded by the SDK MP3 decoder (tools/gametrial/mp3build.py). On the PC the card is a folder:
// audio.music_folder, default %USERPROFILE%\Music\Nice Crash (NICECRASH_MUSIC_DIR overrides it for tests). The card
// counts as inserted when the folder exists.
//
// The game keeps FAT 8.3 short names (12 characters) and opens files and folders by them, so each listed entry gets
// a stand-in short name ("T0001.MP3", "D0001") mapped back to its real path; the long name (UTF-8) is what the game
// shows. Paths arrive as "<dir>/<short name>" with dir "EXCITE TRUCK", "" or a stand-in folder name.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>
#include "sdk.h"
#include "settings.h"

void sdk_cpu_release();  // sdk/thread.cpp
void sdk_cpu_acquire();
bool sdk_cpu_held();

namespace {

std::wstring g_root;               // the music folder (no trailing slash)
std::map<std::string, std::wstring> g_short;  // stand-in short name -> real path
std::map<std::wstring, std::string> g_named;  // real path -> its stand-in (the same one on every listing)
int g_nextFile, g_nextDir;

std::wstring Wide(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
    return w;
}
std::string Utf8(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &s[0], n, nullptr, nullptr);
    return s;
}

const std::wstring& Root() {
    if (g_root.empty()) {
        // The environment as Windows keeps it (UTF-16): getenv's bytes are UTF-8 only where the manifest's code page
        // is honoured (not on every Wine), and a user name beyond ASCII would come out wrong.
        const wchar_t* env = _wgetenv(L"NICECRASH_MUSIC_DIR");
        std::string set = env ? std::string() : Settings_Get("audio.music_folder");
        if (env && *env) {  // set but empty: the default folder, as before
            g_root = env;
        } else if (!set.empty()) {
            g_root = Wide(set);
        } else {
            const wchar_t* home = _wgetenv(L"USERPROFILE");
            g_root = std::wstring(home ? home : L".") + L"\\Music\\Nice Crash";
        }
        while (!g_root.empty() && (g_root.back() == L'\\' || g_root.back() == L'/')) g_root.pop_back();
    }
    return g_root;
}

// Windows opens a path of 260 characters or more only in its "\\?\" form: a song in deep folders with long names was
// listed, but stayed silent.
std::wstring LongPath(const std::wstring& p) {
    if (p.size() < 240 || p.compare(0, 4, L"\\\\?\\") == 0) return p;
    std::wstring full(p.size() + MAX_PATH, L'\0');
    const DWORD n = GetFullPathNameW(p.c_str(), (DWORD)full.size(), &full[0], nullptr);  // "/" and ".." aren't understood there
    if (!n || n >= full.size()) return p;
    full.resize(n);
    return full.compare(0, 2, L"\\\\") == 0 ? L"\\\\?\\UNC\\" + full.substr(2) : L"\\\\?\\" + full;
}

// While a file operation waits on the disk, the game runs (GitHub issue 8). The MP3 thread opens, seeks and reads
// songs as a game thread, holding the one "CPU" (sdk/thread.cpp), so a slow or cold disk held the whole game: leaving
// the SD Card menu while a song was being prepared froze it for seconds on an N100. On the Wii the SD card is read by
// DMA while other threads run. Only host work happens meanwhile (the file and this file's own read-ahead table, which
// only the MP3 thread uses); the game state stays untouched until the CPU is taken back.
struct DiskWait {
    const bool held = sdk_cpu_held();
    DiskWait() {
        if (held) sdk_cpu_release();
    }
    ~DiskWait() {
        if (held) sdk_cpu_acquire();
    }
};

// NICECRASH_VFSLOWMS=<ms> (testing): a slow, cold disk (an N100 under Proton or Batocera reading a song for the first
// time). Opening a song and every read outside what was already read take that much longer. Each slow read brings in
// the part from its start to 1 MB past its end (the system's read-ahead runs forward from the read, never back to the
// start of the file), and reading inside a part brought in before is free. So a song's tag read at the end of the file
// and its first block at the start are two waits, as on a real disk.
int SlowMs() {
    static const int ms = getenv("NICECRASH_VFSLOWMS") ? atoi(getenv("NICECRASH_VFSLOWMS")) : 0;
    return ms;
}
std::map<FILE*, std::vector<std::pair<long, long>>> g_readAhead;  // per open song: the parts read in (NICECRASH_VFSLOWMS)
void SlowDisk(FILE* f, long start, long end) {
    if (SlowMs() <= 0) return;
    auto& parts = g_readAhead[f];
    for (const auto& p : parts)
        if (start >= p.first && end <= p.second) return;
    Sleep(SlowMs());
    parts.push_back({start, end + (1 << 20)});
}

bool Inserted() {
    DWORD a = GetFileAttributesW(LongPath(Root()).c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

// "<dir>/<name>" as the game writes it -> a real path. dir: "" (the root), "EXCITE TRUCK" (case-insensitive on
// Windows anyway) or a stand-in folder name; name: a stand-in short name, or nothing.
std::wstring Resolve(const char* path) {
    std::string p = path ? path : "";
    for (char& c : p)
        if (c == '\\') c = '/';
    while (!p.empty() && p[0] == '/') p.erase(0, 1);
    std::wstring out = Root();
    size_t i = 0;
    while (i <= p.size()) {
        size_t j = p.find('/', i);
        if (j == std::string::npos) j = p.size();
        std::string part = p.substr(i, j - i);
        if (!part.empty()) {
            auto it = g_short.find(part);
            out = it != g_short.end() ? it->second : out + L"\\" + Wide(part);
        }
        i = j + 1;
    }
    return out;
}

// The game's FindData (sdmp3.cpp): 0x22C bytes of the SDK's own state, then the attribute byte, the 8.3 short name
// and the long name. The first part is left alone: the listing it belongs to is kept by the struct's address
// (g_findDir).
struct FindData {
    u8 pad[0x22C];
    u8 attr;
    char shortName[0xD];
    char longName[0x20E];
};
static_assert(offsetof(FindData, attr) == 0x22C && offsetof(FindData, shortName) == 0x22D, "the game's FindData layout");

// A track's name as the game shows it: its font has only plain letters, so accents come off ("Beyoncé" -> "Beyonce",
// "Motörhead" -> "Motorhead") and other scripts become '?'. (The game opens files by their stand-in short names, so
// this only changes what is shown.)
std::string ShownName(const std::wstring& name) {
    std::wstring d(name.size() * 4 + 8, 0);
    int n = FoldStringW(MAP_COMPOSITE, name.c_str(), (int)name.size(), &d[0], (int)d.size());
    d.resize(n > 0 ? n : 0);
    if (n <= 0) d = name;
    std::string out;
    for (wchar_t c : d) {
        if (c < 0x80) out += (char)c;
        else if (c >= 0x300 && c <= 0x36F) continue;  // an accent split off its letter
        else if (c == 0xDF) out += "ss";
        else if (c == 0xC6) out += "AE";
        else if (c == 0xE6) out += "ae";
        else if (c == 0xD8) out += 'O';
        else if (c == 0xF8) out += 'o';
        else if (c == 0x2018 || c == 0x2019) out += (char)0x27;
        else if (c == 0x201C || c == 0x201D) out += '"';
        else if (c == 0x2013 || c == 0x2014) out += '-';
        else if (c >= 0xDC00 && c <= 0xDFFF) continue;  // second half of a character outside the BMP ('?' already)
        else out += '?';
    }
    return out;
}

// The game remembers a track's song by the first 63 characters of its shown name (any case) and plays the first that
// matches. Songs that would look the same there ("01 Track.mp3" in two albums, titles that are all '?') get their
// folder's name or a number: "01 Track (Album B).mp3", "????? (2).mp3".
std::string UniqueName(const std::wstring& full, const std::wstring& dir, const std::string& shown) {
    static std::map<std::wstring, std::string> given;  // real path -> its name (the same one on every listing)
    static std::set<std::string> used;
    const size_t kKept = 63, kExt = 4;  // ".mp3"
    auto known = given.find(full);
    if (known != given.end()) return known->second;
    auto take = [&](const std::string& s) {
        std::string key = s.substr(0, kKept);
        for (char& c : key) c = (char)tolower((u8)c);
        return used.insert(key).second;
    };
    std::string out = shown;
    if (!take(out)) {
        const std::string base = shown.substr(0, shown.size() - kExt), ext = shown.substr(shown.size() - kExt);
        auto with = [&](const std::string& tag) { return base.substr(0, kKept - kExt - tag.size()) + tag + ext; };
        const std::string folder = dir == Root() ? "" : ShownName(dir.substr(dir.find_last_of(L"\\/") + 1));
        bool ok = false;
        if (!folder.empty() && folder.size() <= 30) ok = take(out = with(" (" + folder + ")"));
        for (int n = 2; !ok; n++) ok = take(out = with(" (" + std::to_string(n) + ")"));
    }
    return given[full] = out;
}

// The open listings, by the game's FindData they fill: the search handle, and the folder being listed (the game's
// struct has room for only 275 characters of a wide path, too few for deep music folders). Keyed by the struct's
// address, never by anything read from it: the game never sets its first bytes, so a value left there on the stack
// could name another listing still in use (a scan of nested folders, one FindData per level).
struct Listing {
    HANDLE h;
    std::wstring dir;
};
std::map<void*, Listing> g_findDir;

// Only folders and .mp3 files are shown to the game: every file is presented as .MP3, so a FLAC or a cover picture
// would otherwise reach the MP3 decoder.
bool Wanted(const WIN32_FIND_DATAW& w) {
    if (w.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return true;
    size_t n = wcslen(w.cFileName);
    return n > 4 && _wcsicmp(w.cFileName + n - 4, L".mp3") == 0;
}

bool Fill(FindData* fd, const WIN32_FIND_DATAW& w, const std::wstring& dir) {
    bool isDir = (w.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    std::wstring name = w.cFileName;
    if (name == L"." || name == L"..") {
        fd->attr = 0x10;
        snprintf(fd->shortName, sizeof fd->shortName, "%s", Utf8(name).c_str());
        snprintf(fd->longName, sizeof fd->longName, "%s", Utf8(name).c_str());
        return true;
    }
    // Stand-ins never repeat (7 digits still fit 8.3): with 4 digits they wrapped at 10,000 in a big library and an
    // old name could point at another file. A path listed again keeps its stand-in.
    char sn[0xD];
    std::wstring full = dir + L"\\" + name;
    auto known = g_named.find(full);
    if (known != g_named.end()) snprintf(sn, sizeof sn, "%s", known->second.c_str());
    else {
        if (isDir) snprintf(sn, sizeof sn, "D%07d", ++g_nextDir % 10000000);
        else snprintf(sn, sizeof sn, "T%07d.MP3", ++g_nextFile % 10000000);
        g_named[full] = sn;
    }
    g_short[sn] = full;
    fd->attr = isDir ? 0x10 : 0x20;
    memcpy(fd->shortName, sn, sizeof sn);
    std::string ln = ShownName(name);
    if (!isDir) ln = UniqueName(full, dir, ln);
    snprintf(fd->longName, sizeof fd->longName, "%s", ln.c_str());
    sdk_log("VF: %s %s = %s", isDir ? "folder" : "file", sn, ln.c_str());
    return true;
}

}  // namespace

extern "C" {

s32 VFInit(u32) { return 0; }

static void (*g_insertCb)(int);
s32 VFSetMediaCallback(s32, void (*ins)(int), void (*rem)(int)) {
    g_insertCb = ins;
    (void)rem;
    return 0;
}

// The game's Drive (sdmp3.cpp): by name, as its pointer is wider on 64-bit.
struct Drive {
    u8 pad0[4];
    void* cache;
    char letter;
    u8 flags;
    u8 padA[2];
};
static_assert(sizeof(void*) != 4 || (offsetof(Drive, letter) == 8 && offsetof(Drive, flags) == 9), "the game's Drive layout");

// The game reads the drive's "inserted" bit (flags bit 4) right after attaching.
s32 VFAttachDrive(s32, s32, s32, void* drive) {
    Drive* d = (Drive*)drive;
    d->letter = 'A';
    if (Inserted()) d->flags |= 0x10;
    else d->flags &= ~0x10;
    sdk_log("VF: music folder %s %s", Utf8(Root()).c_str(), Inserted() ? "found" : "not found (no custom soundtrack)");
    return 0;
}
s32 VFUnmountDrive(char, s32) { return 0; }
s32 VFDetachDrive(char) { return 0; }

s32 VFFindFirst(const char* pattern, s32, void* fdp) {
    FindData* fd = (FindData*)fdp;
    // A listing left unfinished with this FindData (the game stops a scan at 100 songs): closed now.
    auto prev = g_findDir.find(fdp);
    if (prev != g_findDir.end()) {
        FindClose(prev->second.h);
        g_findDir.erase(prev);
    }
    std::string pat = pattern ? pattern : "";
    size_t star = pat.rfind("/*");
    std::string dir = star == std::string::npos ? pat : pat.substr(0, star);
    std::wstring wdir = Resolve(dir.c_str());
    WIN32_FIND_DATAW w;
    HANDLE h;
    {
        DiskWait io;
        h = FindFirstFileW(LongPath(wdir + L"\\*").c_str(), &w);
        if (h == INVALID_HANDLE_VALUE) return -1;
        while (!Wanted(w))
            if (!FindNextFileW(h, &w)) {
                FindClose(h);
                return -1;
            }
    }
    g_findDir[fdp] = {h, wdir};
    Fill(fd, w, wdir);
    return 0;
}

s32 VFFindNext(void* fdp) {
    FindData* fd = (FindData*)fdp;
    WIN32_FIND_DATAW w;
    auto dir = g_findDir.find(fdp);
    if (dir == g_findDir.end()) return -1;
    const HANDLE h = dir->second.h;
    bool more;
    {
        DiskWait io;
        more = FindNextFileW(h, &w) != 0;
        while (more && !Wanted(w)) more = FindNextFileW(h, &w) != 0;
    }
    if (!more) {
        FindClose(h);
        g_findDir.erase(dir);
        return -1;
    }
    Fill(fd, w, dir->second.dir);
    return 0;
}

void* VFOpenFile(const char* path, const char* mode) {
    (void)mode;
    std::wstring p = Resolve(path);
    FILE* f;
    {
        DiskWait io;
        f = _wfopen(LongPath(p).c_str(), L"rb");
        if (f && SlowMs() > 0) {
            Sleep(SlowMs());
            g_readAhead[f].clear();
        }
    }
    if (!f) sdk_log("VF: can't open %s", Utf8(p).c_str());
    else sdk_log("VF: playing %s", Utf8(p).c_str());  // one line per song started (custom soundtrack checks)
    return f;
}
s32 VFCloseFile(void* fp) {
    DiskWait io;
    g_readAhead.erase((FILE*)fp);
    return fp ? fclose((FILE*)fp) : -1;
}

// info[0] = the file size (the rest of the SDK's file info is unused).
s32 VFGetFileInfo(void* fp, void* info) {
    if (!fp) return -1;
    FILE* f = (FILE*)fp;
    DiskWait io;
    long cur = ftell(f);
    fseek(f, 0, SEEK_END);
    ((u32*)info)[0] = (u32)ftell(f);
    fseek(f, cur, SEEK_SET);
    return 0;
}
s32 VFSeekFile(void* fp, s32 pos, s32 origin) {
    DiskWait io;
    return fp && fseek((FILE*)fp, pos, origin == 1 ? SEEK_CUR : origin == 2 ? SEEK_END : SEEK_SET) == 0 ? 0 : -1;
}
s32 VFReadFile(void* buf, u32 size, u32 n, void* fp) {
    DiskWait io;  // the buffer is the MP3 thread's own (sdmp3.cpp's gMp3Buffer): nothing else touches it meanwhile
    if (fp) {
        const long at = ftell((FILE*)fp);
        SlowDisk((FILE*)fp, at, at + (long)(size * n));
    }
    return fp ? (s32)fread(buf, size, n, (FILE*)fp) : 0;
}

}  // extern "C"
