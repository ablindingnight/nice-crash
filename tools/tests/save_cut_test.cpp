// Kill-point and failed-write cases for the game's save writes (sdk/nand.cpp), the settings writer (lib/settings.cpp)
// and the dated backup (lib/savebackup.h). Driven by tools/tests/save_cut.py; not meant to be run by hand.
//
// The real sources are compiled in with a few Windows calls wrapped so that a case can stop the process at a chosen
// point ("cut": say it is ready, then wait to be killed) or make one call fail (a short write, a refused flush).
// Everything works on a scratch folder (NICECRASH_NAND, NICECRASH_SETTINGS_FILE); nothing of the player's is read.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include "portconfig.h"
#include "settings.h"

static bool Case(const char* name) {
    const char* c = getenv("CUT_CASE");
    return c && !strcmp(c, name);
}
static void Cut(const char* name) {
    if (!Case(name)) return;
    HANDLE h = CreateFileA("ready", GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) ExitProcess(75);
    CloseHandle(h);
    Sleep(30000);
    ExitProcess(76);
}
static bool EndsWith(const std::string& s, const char* e) {
    const size_t n = strlen(e);
    return s.size() >= n && !strcmp(s.c_str() + s.size() - n, e);
}
static bool IsNandTemp(HANDLE h) {
    wchar_t p[1024] = {};
    if (GetFinalPathNameByHandleW(h, p, 1024, 0) >= 1024) return false;
    std::wstring w(p);
    return w.size() > 6 && w.compare(w.size() - 6, 6, L".nctmp") == 0;
}
static BOOL WINAPI TestFlush(HANDLE h) {
    if ((Case("nand_flush") && IsNandTemp(h)) || Case("ini_flush") || Case("backup_flush")) {
        SetLastError(ERROR_DISK_FULL);
        return FALSE;
    }
    if (Case("nand_flush_unsupported") && IsNandTemp(h)) {
        SetLastError(ERROR_INVALID_FUNCTION);
        return FALSE;
    }
    return FlushFileBuffers(h);
}
static BOOL WINAPI TestReplace(const char* src, const char* dest, DWORD flags) {
    const std::string d(dest), s(src);
    const bool ini = d.find("settings.ini") != std::string::npos;
    const bool nand = EndsWith(s, ".nctmp");
    if (ini) Cut("ini_pre");
    if (nand) Cut("nand_pre");
    if (d.find("working") != std::string::npos && EndsWith(d, "foo.bar")) Cut("backup_tmp");
    const BOOL ok = MoveFileExA(src, dest, flags);
    if (ok && ini) Cut("ini_post");
    if (ok && nand) Cut("nand_post");
    return ok;
}
static BOOL WINAPI TestRename(const char* src, const char* dest) {
    const std::string s(src);
    if (EndsWith(s, "\\working")) Cut("backup_pre");
    const BOOL ok = MoveFileA(src, dest);
    if (ok && EndsWith(s, "\\working")) Cut("backup_post");
    return ok;
}
static const size_t kSaveSize = 0x54000;
static size_t TestWrite(const void* bytes, size_t size, size_t n, FILE* f) {
    if (Case("ini_half")) {
        const size_t w = fwrite(bytes, size, n / 2, f);
        fflush(f);
        Cut("ini_half");
        return w;
    }
    // Half of the save and "success": a full disk or a failing device may do that.
    if (Case("nand_short") && n == kSaveSize && IsNandTemp((HANDLE)_get_osfhandle(_fileno(f)))) return fwrite(bytes, size, n / 2, f);
    return fwrite(bytes, size, n, f);
}
#define MoveFileExA TestReplace
#define MoveFileA TestRename
#define FlushFileBuffers TestFlush
#define fwrite TestWrite
#include "nand.cpp"
#include "settings.cpp"
#undef fwrite
#undef FlushFileBuffers
#undef MoveFileExA
#undef MoveFileA
namespace portcfg {
std::string Dir() { std::abort(); }  // never the player's folders
const std::string& UserDataDir() { std::abort(); }
}  // namespace portcfg
void sdk_log(const char*, ...) {}

// A foo.bar the game's own check passes (savebackup::Damaged): header at 0x2040, seven chunks, checksum.
static unsigned SaveCrc(const std::string& b, unsigned n) {
    const unsigned char* p = (const unsigned char*)b.data() + 0x20D0;
    unsigned crc = ~((unsigned)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]);
    for (unsigned i = 4; i < n; i++) {
        unsigned top = crc & 0xFF000000u;
        for (int k = 0; k < 8; k++) top = top & 0x80000000u ? top << 1 ^ 0x04C11DB7u : top << 1;
        crc = (crc << 8 | p[i]) ^ top;
    }
    return ~crc;
}
static std::string GameSave(char fill) {
    std::string b(kSaveSize, fill);
    const unsigned h[6] = {0x4D435348, 4, 0x20D0, (unsigned)kSaveSize - 0x20D0, 0, 7};
    memcpy(&b[0x2040], h, sizeof h);
    const unsigned chunks[7][3] = {{0x4F505473, 6, 28008}, {0x49646E74, 2, 9788}, {0x53746174, 7, 255952},
                                   {0x41434856, 3, 8320},  {0x50435252, 1, 32},   {0x546D7573, 0, 25600},
                                   {0x52657030, 0, 12}};
    memcpy(&b[0x2058], chunks, sizeof chunks);
    const unsigned crc = SaveCrc(b, *(const unsigned*)(b.data() + 0x204C));
    memcpy(&b[0x2050], &crc, 4);
    return b;
}

int main(int argc, char** argv) {
    if (argc != 2 || !getenv("NICECRASH_NAND") || !getenv("NICECRASH_SETTINGS_FILE") ||
        GetFileAttributesA("scratch.only") == INVALID_FILE_ATTRIBUTES)
        return 90;
    const std::string op = argv[1];
    if (op == "generate") {
        if (!savebackup::Put("old", GameSave('O')) || !savebackup::Put("new", GameSave('N'))) return 91;
    } else if (op == "backup") {
        printf("backup=%d\n", savebackup::BackUp());
    } else if (op == "settings") {
        Settings_SetInt("audio.master", 10);
        Cut("ini_dirty");
        Settings_Flush();
        printf("unsaved=%d\n", int(Settings_Unsaved()));
    } else if (op == "reload") {
        printf("master=%d\n", Settings_GetInt("audio.master"));
    } else if (op == "boot") {
        sdk_claim_save();
        printf("booted\n");
    } else if (op == "write") {
        NANDFileInfo info = {};
        if (NANDOpen("foo.bar", &info, 3) != 0) return 93;
        const std::string b = GameSave('N');
        if (Case("nand_half")) {
            NANDWrite(&info, b.data(), (u32)(b.size() / 2));
            Cut("nand_half");
        }
        const int n = NANDWrite(&info, b.data(), (u32)b.size());
        const int r = NANDClose(&info);
        printf("write=%d close=%d\n", n, r);
    } else {
        return 94;
    }
    return 0;
}
