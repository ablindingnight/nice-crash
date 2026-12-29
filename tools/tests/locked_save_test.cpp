// Component test. locked_save.py supplies unmodified extracts of the pinned loader and writer.
// The only progress here is seven synthetic chunks. No game executable or player data.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "check failed at %d: %s\n", __LINE__, #x); exit(91); } } while (0)
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include "savebackup.h"
static std::string scenario;
static HANDLE lockFile = INVALID_HANDLE_VALUE;
static int reads, denied, prompts, resets, loaded;
static bool armed;
static void Lock() {
    lockFile = CreateFileA("nand\\foo.bar", GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(lockFile != INVALID_HANDLE_VALUE);
    fprintf(stderr, "exclusive lock after %d main opens\n", reads);
}
static void Unlock() {
    CHECK(CloseHandle(lockFile));
    lockFile = INVALID_HANDLE_VALUE;
}
static FILE* TestOpen(const char* path, const char* mode) {
    if (armed && scenario == "access" && reads == 2 && !denied && !strcmp(mode, "rb")) {
        ++denied;
        errno = EACCES;
        SetLastError(ERROR_ACCESS_DENIED);
        return nullptr;
    }
    FILE* f = fopen(path, mode);
    if (!f && lockFile != INVALID_HANDLE_VALUE && !strcmp(mode, "rb")) {
        const int e = errno;
        const DWORD w = GetLastError();
        CHECK(e == EACCES);
        if (!denied++) fprintf(stderr, "real read denial errno=%d win32=%lu\n", e, w);
        if (scenario == "pulse") Unlock();  // disappears before the retry or any queued write
        SetLastError(w);
        errno = e;
    }
    return f;
}
static int WINAPI Dialog(HWND, LPCSTR text, LPCSTR, UINT flags) {
    fprintf(stderr, "dialog at denial %d: %s\n", denied, text);
    if (scenario == "retry" && (flags & MB_RETRYCANCEL) == MB_RETRYCANCEL) {
        Unlock();
        return IDRETRY;
    }
    return IDCANCEL;
}
#define fopen TestOpen
#define MessageBoxA Dialog
#include "nand.cpp"
#undef MessageBoxA
#undef fopen
namespace portcfg {
std::string Dir() { abort(); }
const std::string& UserDataDir() { abort(); }
}
void sdk_log(const char*, ...) {}
static s32 OpenForTest(const char* path, NANDFileInfo* info, u8 mode) {
    if (armed && mode == 1 && !strcmp(path, "foo.bar")) {
        if (reads == 1 && (scenario == "pulse" || scenario == "held" || scenario == "retry")) Lock();
        // The save gone for a moment at the reopen (a sync replacing it): the game starts over and saves over it.
        if (reads == 1 && (scenario == "replace" || scenario == "backupfail")) {
            CHECK(MoveFileA("nand\\foo.bar", "away.bar"));
            const s32 r = NANDOpen(path, info, mode);
            CHECK(MoveFileA("away.bar", "nand\\foo.bar"));
            fprintf(stderr, "main save missing at the reopen\n");
            ++reads;
            return r;
        }
        ++reads;
    }
    return NANDOpen(path, info, mode);
}
#define NANDOpen OpenForTest
enum { NAND_ACCESS_READ=1, NAND_ACCESS_WRITE=2, NAND_PERM_RUSR=16, NAND_PERM_WUSR=32, NAND_RESULT_MAXFILES=-11 };
static void SafeStrCopy(char* d, const char* s, int n) { snprintf(d, n, "%s", s); }
static void DebugPrint(const char*, ...) {}
static void GamePanic(const char*, ...) { abort(); }
static int ShowNandDialog(int) { abort(); }
static void ReleaseResource(void*) {}
static int GetMilliseconds() { return int(GetTickCount() & 0x3fffffff); }
static void MemCardEndCallback() { abort(); }  // no pending task at either gate
static void ValidateMemoryCardSpace(int) { ++prompts; }
static void PromptNandWearCorrupt() { ++prompts; }
extern u8 gSavingDisabled;
static bool PromptDeleteCorruptSave() { ++prompts; gSavingDisabled = 1; return false; }
struct FileNameGuard { explicit FileNameGuard(const char*) {} };
static unsigned char banner[0xF0A0], buffer[0x55730];
static u8* gMemcardAsyncBuffer = buffer;
u8 gSavingDisabled;
static void* LoadBanner(s32* n) { *n = sizeof banner; return banner; }
static void* MemAlloc(const char*, int n) { return malloc(n); }
static void MemFreeType1(void* p) { free(p); }
static int MemCardSystemSave();
#include "reload.inc"
#undef NANDOpen

static void Event(int event) {
    if (event == kChunkLoaded) ++loaded;
    if (event == kChunkNotLoaded) {
        ++resets;
        for (auto& c : gMemCardChunks) if (c.data) memset(c.data, 0, c.size);
    }
}
static bool Drain() {
    for (int i=0; i<32 && gMemcardSaveTask.state >= kSaveStart; ++i) ProcessSaveTask();
    return gMemcardSaveTask.state == kSaveIdle;
}
static std::string Current() {
    savebackup::Files files;
    CHECK(savebackup::Load("nand", files) && savebackup::Good(files));
    return files.at("foo.bar");
}
int main(int argc, char** argv) {
    if (argc != 2 || !getenv("NICECRASH_NAND") || strcmp(getenv("NICECRASH_NAND"), "nand") ||
        !savebackup::Guarded() || GetFileAttributesA("scratch.only") == INVALID_FILE_ATTRIBUTES ||
        GetFileAttributesA("nand") != INVALID_FILE_ATTRIBUTES) return 90;
    scenario = argv[1];
    sdk_claim_save();  // start empty, so startup cannot already have backed up the test bytes
    NANDFileInfo missing = {};
    CHECK(NANDOpen("foo.bar", &missing, 1) == NAND_RESULT_NOEXISTS);
    CHECK(NANDOpen("banner.bin", &missing, 1) == NAND_RESULT_NOEXISTS);
    for (const auto& c : testChunks) {
        void* data = malloc(c[2]);
        memset(data, 0x57, c[2]);
        AddMemCardChunk(c[0], c[1], data, c[2], Event);
    }
    CHECK(GetMemCardFileSize() == 0x54000 && MemCardSystemSave() && Drain());
    const std::string before = Current();
    CHECK(savebackup::Put("before", before));
    MemCardSystemLoad();
    CHECK(!gFirstMemcardRead && loaded == 7 && !resets && !prompts);
    loaded = 0;
    armed = true;
    if (scenario == "whole") Lock();
    MemCardSystemLoad();
    armed = false;
    bool queued = gMemcardSaveTask.state == kSaveStart;
    fprintf(stderr, "opens=%d denied=%d prompts=%d loaded=%d resets=%d queued=%d\n",
            reads, denied, prompts, loaded, resets, int(queued));
    if (lockFile != INVALID_HANDLE_VALUE) Unlock();
    if (scenario == "backupfail" || scenario == "deletefail") CHECK(savebackup::Put("nand_backups", "blocked"));
    if (scenario == "delete" || scenario == "deletefail") {  // the "corrupted" screen's Delete file
        const s32 r = NANDDelete("foo.bar");
        bool backup = false;
        for (const auto& n : savebackup::List()) {
            savebackup::Files f;
            if (savebackup::Load("nand_backups\\" + n, f) && f.count("foo.bar") && f.at("foo.bar") == before) backup = true;
        }
        const bool kept = GetFileAttributesA("nand\\foo.bar") != INVALID_FILE_ATTRIBUTES;
        // The game ignores a failed delete and saves a new profile: over a kept save, that save must be refused too.
        bool over = false;
        if (kept) {
            for (auto& c : gMemCardChunks) if (c.data) memset(c.data, 0, c.size);
            CHECK(MemCardSystemSave());
            over = Drain() && !(GetFileAttributesA("nand\\foo.bar") != INVALID_FILE_ATTRIBUTES && Current() == before);
        }
        printf("valid=1 deleted=%d kept=%d prior_backup=%d saved_over=%d\n", int(r == 0), int(kept), int(backup), int(over));
        return 0;
    }
    if (scenario == "normal" || scenario == "replace" || scenario == "backupfail") {
        for (auto& c : gMemCardChunks) if (c.data)
            memset(c.data, scenario == "normal" ? 0x4e : 0, c.size);
        if (!queued) CHECK(MemCardSystemSave());  // replace, backupfail: the queued reset save is the replacement
    }
    const bool saved = Drain();
    const std::string after = Current();
    bool backup = false;
    for (const auto& n : savebackup::List()) {
        savebackup::Files f;
        if (savebackup::Load("nand_backups\\" + n, f) && savebackup::Good(f) && f.at("foo.bar") == before)
            backup = true;
    }
    printf("valid=1 same=%d saved=%d prior_backup=%d first_payload=%02x\n",
           int(before == after), int(saved), int(backup), (unsigned char)after[0x20D0]);
    return 0;
}
