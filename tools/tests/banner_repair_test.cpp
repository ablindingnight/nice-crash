// The banner repair (sdk/nand.cpp, RepairBanner) under the game's own save loader and writer, as tools/tests/banner_repair.py
// builds it from the same extracts as locked_save.py. Everything in it is made up here: the "banner" is 61,600 bytes of
// one letter, the save is what the writer makes of filler chunks.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
static std::string test;
static int lookups, releases, questions;
static HANDLE held = INVALID_HANDLE_VALUE;
static bool active, failRead;

static FILE* ReadForTest(const wchar_t* path, const wchar_t* mode) {
    if (failRead && wcsstr(path, L"banner.bin")) {
        failRead = false;
        return nullptr;
    }
    return _wfopen(path, mode);
}
static BOOL WINAPI MoveForTest(const char* src, const char* dest, DWORD flags) {
    const bool publish = active && !strcmp(dest, "nand\\banner.bin");
    if (publish && test == "cut-before") ExitProcess(86);
    BOOL ok = MoveFileExA(src, dest, flags);
    if (ok && publish) {
        if (test == "cut-after") ExitProcess(87);
        if (test == "readback" || test == "missing-readback") failRead = true;
    }
    if (ok && active && test == "stage-short" && strstr(dest, "banner.bin.repair.nctmp")) {
        if (FILE* f = fopen(dest, "wb")) fclose(f);
    }
    return ok;
}
static int WINAPI TestDialog(HWND, LPCSTR text, LPCSTR, UINT flags) {
    fprintf(stderr, "question %s\n", text);
    if ((flags & MB_TYPEMASK) == MB_RETRYCANCEL) {
        ++questions;
        if (test == "retry" && questions == 1) {
            CloseHandle(held);
            held = INVALID_HANDLE_VALUE;
            return IDRETRY;
        }
    }
    return IDCANCEL;
}
static unsigned char synthetic[61600];
inline void* LoadBanner(int* n) {
    *n = sizeof synthetic;
    if (active) {
        ++lookups;
        fprintf(stderr, "installed resource lookup\n");
        if (test == "resource-missing") return nullptr;
        if (test == "resource-short") --*n;
        if (test == "resource-long") ++*n;
        if (test == "main-pin") {
            HANDLE h = CreateFileA("nand\\foo.bar", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                   nullptr, OPEN_EXISTING, 0, nullptr);
            if (h != INVALID_HANDLE_VALUE) ExitProcess(91);
        }
    }
    return synthetic;
}
static int ReleaseResource(void*) { if (active) ++releases; return 0; }
#define _wfopen ReadForTest
#define MoveFileExA MoveForTest
#include "fixture.inc"
#undef MoveFileExA
#undef _wfopen

using namespace savebackup;
int main(int argc, char** argv) {
    if (argc != 2 || !getenv("NICECRASH_NAND") || strcmp(getenv("NICECRASH_NAND"), "nand") ||
        !Guarded() || GetFileAttributesA("scratch.only") == INVALID_FILE_ATTRIBUTES) return 90;
    test = argv[1];
    const bool restart = test == "restart";
    const bool absent = test == "missing" || test == "missing-readback";
    if (!absent && !restart) CHECK(GetFileAttributesA("nand") == INVALID_FILE_ATTRIBUTES);
    sdk_claim_save();
    for (const auto& c : testChunks) {
        void* data = malloc(c[2]);
        memset(data, 0x57, c[2]);
        AddMemCardChunk(c[0], c[1], data, c[2], Event);
    }
    if (restart) {  // the start after a cut: the game's loader runs, and finishes the repair where it wasn't finished
        memset(synthetic, 0x62, sizeof synthetic);
        active = true;
        MemCardSystemLoad();
        CHECK(loaded == 7 && !prompts && !resets && gMemcardSaveTask.state == kSaveIdle && releases == lookups && !questions);
        printf("seven loaded after the restart, no prompt, no reset, resources=%d\n", lookups);
        return 0;
    }
    if (!absent) CHECK(MemCardSystemSave() && Drain());
    std::string before;
    if (absent) {
        Files now;
        CHECK(Load(SaveDir(), now) && !now.count("banner.bin"));
        before = now.at("foo.bar");
    } else before = Current();
    if (test == "seed") {
        for (auto& c : gMemCardChunks) if (c.data) memset(c.data, 0x58, c.size);
        CHECK(MemCardSystemSave() && Drain());
        CHECK(Put("other", Current()) && Put("nand\\foo.bar", before));
        return 0;
    }
    if (test == "reload") {
        MemCardSystemLoad();
        CHECK(loaded == 7);
        loaded = 0;
    }
    if (test == "checksum") before.back() ^= 1;
    if (test == "version") before[0x2044] = 5;
    if (test == "count") before[0x2054] = 6;
    if (test == "reordered") for (int i = 0; i < 12; ++i) std::swap(before[0x2058+i], before[0x2064+i]);
    if (test == "duplicate") memcpy(&before[0x2058], before.data() + 0x2064, 12);
    if (test == "long-main") before += '!';
    if (test == "short-main") before.pop_back();
    const bool whole = WholeMain({{"foo.bar", before}});
    CHECK(Put("nand\\foo.bar", before) && Put("before", before));
    int n = test == "missing" || test == "missing-readback" ? -1 : test == "empty" ? 0 : test == "one" ? 1 :
            test == "short" ? 61599 : test == "valid" || test == "valid-alt" ? 61600 : 61601;
    std::string prior(n < 0 ? 0 : n, test == "valid-alt" ? 'q' : 'p');
    if (n >= 0) CHECK(Put("nand\\banner.bin", prior) && Put("prior", prior));
    if (test == "blocked" || test == "retry" || test == "main-busy" || test == "exclusive") {
        held = CreateFileA(test == "main-busy" ? "nand\\foo.bar" : "nand\\banner.bin", GENERIC_READ,
                           test == "exclusive" || test == "main-busy" ? 0 : FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(held != INVALID_HANDLE_VALUE);
    }
    if (test == "stray-busy") {  // a file that isn't part of the save, held by another program
        CHECK(Put("nand\\desktop.ini", "not a save file"));
        held = CreateFileA("nand\\desktop.ini", GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(held != INVALID_HANDLE_VALUE);
    }
    if (test == "backup-failure") CHECK(Put("nand_backups", "no directory here"));
    if (test == "stage-failure") CHECK(CreateDirectoryA("nand\\banner.bin.repair.nctmp.tmp", nullptr));
    memset(synthetic, 0x62, sizeof synthetic);
    active = true;
    MemCardSystemLoad();
    if (!whole || test == "stray-busy") {  // not a save the game wrote, or a folder that can't be read through: no
                                           // repair, and the game goes on as it does without one
        printf("left to the game: lookups=%d questions=%d loaded=%d prompts=%d resets=%d\n", lookups, questions, loaded, prompts, resets);
        return 0;
    }
    CHECK(loaded == 7 && !prompts && !resets && gMemcardSaveTask.state == kSaveIdle);
    CHECK(Current() == before && releases == lookups);
    CHECK(lookups == (n == 61600 ? 0 : test == "retry" ? 2 : 1));
    CHECK(questions == (test == "retry" ? 1 : 0));
    printf("seven loaded, no prompt, no reset, main exact, resources=%d\n", lookups);
}
