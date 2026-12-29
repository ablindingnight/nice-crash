// Loads the player's main.dol DATA sections at their original addresses in the mapped MEM1 (as the Wii's
// apploader does), so data that only exists in the matching build's assembly (the asm-only labels, defined as
// absolute symbols at their Wii addresses in build/stubs.s) reads real retail bytes, including code that indexes
// past a label. Scalars among those labels (4- and 8-byte values listed in port_dolfix_table) are byte-swapped
// once here; everything else (strings, byte tables) is used as it is. Text sections (PowerPC code) are not loaded.
// The decomp's DUMP_DATA tables and the MP3 decoder's tables live here too (tools/gametrial/dumptables.py): the
// sources see them at their Wii addresses and their multi-byte fields are among port_dolfix_table's runs, so the
// game exe holds no bytes from main.dol.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <io.h>
#include <string>
#include "portconfig.h"
#include "persist.h"
#include "wiimem.h"

struct DolFix {
    u32 addr, size, elem;  // swap each `elem`-byte element of [addr, addr + size)
};
extern "C" const DolFix port_dolfix_table[];  // build/stubs.s, terminated by {0, 0, 0}
struct DolPtr {
    u32 addr, host;
};
extern "C" const DolPtr port_dolptr_table[];  // build/stubs.s, terminated by {0, 0}

// The PAL and Japan discs' revised build: where its main.dol holds the data the USA build has at each USA address
// (tools/gametrial/regionmap.py writes regionmap.inc; addresses and lengths only).
struct RegionCopy {
    u32 dst, src, len;
};
struct RegionWord {
    u32 dst, value;
};
struct RegionBytes {
    u32 dst, len;
    const char* bytes;
};
struct RegionDol {
    const char* id;
    u32 sig[11][2];  // data sections D0-D10: address, size
    const RegionCopy* copies;
    const RegionWord* words;
    const RegionBytes* bytes;
};
#include "regionmap.inc"

static u32 BE(const unsigned char* p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }

static void Swap(unsigned char* p, int n) {
    for (int i = 0; i < n / 2; i++) {
        unsigned char t = p[i];
        p[i] = p[n - 1 - i];
        p[n - 1 - i] = t;
    }
}

// Started on its own (a game launcher's catalog naming NiceCrashGame.exe, a shortcut to it) before the disc is set
// up: open the launcher beside it instead, which sets the disc up and then starts the game, and wait for it, so the
// game launcher sees one session from start to end. Not when the launcher started us (NICECRASH_LAUNCHED).
static void HandToLauncher() {
    if (getenv("NICECRASH_LAUNCHED") || getenv("NICECRASH_DOL") || getenv("NICECRASH_HIDEWINDOW")) return;
    wchar_t exe[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH * 2);
    if (!n || n >= MAX_PATH * 2) return;
    std::wstring dir(exe, n);
    dir.resize(dir.find_last_of(L"\\/") + 1);
    std::wstring launcher = dir + L"NiceCrash.exe";
    if (GetFileAttributesW(launcher.c_str()) == INVALID_FILE_ATTRIBUTES) return;
    std::wstring cmd = L"\"" + launcher + L"\" --play";
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    fprintf(stderr, "[dol] the disc isn't set up yet: opening the launcher (NiceCrash.exe) to set it up\n");
    if (!CreateProcessW(launcher.c_str(), &cmd[0], nullptr, nullptr, FALSE, 0, nullptr, dir.c_str(), &si, &pi)) return;
    CloseHandle(pi.hThread);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    ExitProcess(code);
}

// Started directly by a game launcher (Quiver Launcher starts NiceCrashGame.exe) or a shortcut, once the disc is
// set up: nothing captures our output then, so write the same log the launcher would (logs\nicecrash_log.txt, the
// older ones kept as .1 to .4), which players are asked for when something goes wrong. Off with
// NICECRASH_ERROR_LOG=0, like the launcher's "Save error logs".
static void OwnLog() {
    if (getenv("NICECRASH_LAUNCHED") || getenv("NICECRASH_HIDEWINDOW")) return;
    if (const char* e = getenv("NICECRASH_ERROR_LOG"); e && !strcmp(e, "0")) return;
    std::string d = portcfg::Dir() + "\\logs";
    CreateDirectoryA(d.c_str(), nullptr);
    std::string p = d + "\\nicecrash_log.txt";
    DeleteFileA((p + ".4").c_str());
    for (int i = 3; i >= 1; i--)
        MoveFileExA((p + "." + std::to_string(i)).c_str(), (p + "." + std::to_string(i + 1)).c_str(),
                    MOVEFILE_REPLACE_EXISTING);
    MoveFileExA(p.c_str(), (p + ".1").c_str(), MOVEFILE_REPLACE_EXISTING);
    if (!freopen(p.c_str(), "w", stderr)) return;
    setvbuf(stderr, nullptr, _IONBF, 0);
    // The crash report (runtime/crash.cpp) writes to the Windows stderr handle: point it at the log too.
    SetStdHandle(STD_ERROR_HANDLE, (HANDLE)_get_osfhandle(_fileno(stderr)));
    // stdout (the game's debug prints) into the same file through the same Windows file object as stderr ([hitch] and
    // the other port lines): two opens of the file each kept their own position, so the lines came out of order and
    // stderr's could overwrite stdout's. freopen first makes stdout a working stream (no console in a GUI program),
    // then _dup2 swaps its descriptor for a copy of stderr's, whose handle shares the one file position.
    if (freopen(p.c_str(), "a", stdout)) {
        if (_dup2(_fileno(stderr), _fileno(stdout)) == 0)
            SetStdHandle(STD_OUTPUT_HANDLE, (HANDLE)_get_osfhandle(_fileno(stdout)));
        setvbuf(stdout, nullptr, _IONBF, 0);
    }
    time_t t = time(nullptr);
    char b[32];
    strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S", localtime(&t));
    char cmd[64] = "";
    GetEnvironmentVariableA("RECOMPLAUNCHER", cmd, sizeof cmd);
    fprintf(stderr, "%s [game] started directly, not by NiceCrash.exe%s\n", b,
            cmd[0] ? " (a game launcher, RECOMPLAUNCHER set)" : "");
}

__attribute__((constructor(104))) static void LoadDolData() {
    std::string path;
    portcfg::Values v;
    // First portable migration can fail before stderr has been redirected.
    static std::string pending;
    persist::sink = [](const char* line) { pending += line; pending += '\n'; };
    if (portcfg::Read(portcfg::DumpIniPath(), v)) path = v["dol"];
    persist::sink = nullptr;
    if (const char* e = getenv("NICECRASH_DOL")) path = e;
    FILE* f = path.empty() ? nullptr : fopen(path.c_str(), "rb");
    if (!f) {
        fputs(pending.c_str(), stderr);
        HandToLauncher();
        fprintf(stderr, "[dol] cannot open main.dol (%s): run build/import.exe on your disc first\n", path.c_str());
        exit(94);
    }
    OwnLog();
    fputs(pending.c_str(), stderr);
    pending.clear();
    unsigned char h[0x100];
    if (fread(h, 1, sizeof h, f) != sizeof h) exit(94);
    const RegionDol* region = nullptr;
    for (const RegionDol* r = kRegionDols; r->id && !region; r++) {
        bool same = true;
        for (int i = 0; i < 11 && same; i++)
            same = BE(h + 0x48 + (i + 7) * 4) == r->sig[i][0] && BE(h + 0x90 + (i + 7) * 4) == r->sig[i][1];
        if (same) region = r;
    }
    if (region) {
        // Read the data sections into a scratch buffer, then put each run the port reads at its USA address.
        struct Sec {
            u32 addr, size;
            unsigned char* data;
        } secs[11] = {};
        for (int i = 7; i < 18; i++) {
            u32 off = BE(h + i * 4), addr = BE(h + 0x48 + i * 4), size = BE(h + 0x90 + i * 4);
            Sec& s = secs[i - 7];
            if (!size) continue;
            s.addr = addr, s.size = size, s.data = (unsigned char*)malloc(size);
            fseek(f, (long)off, SEEK_SET);
            if (!s.data || fread(s.data, 1, size, f) != size) {
                fprintf(stderr, "[dol] short read in data section %d\n", i - 7);
                exit(94);
            }
        }
        for (const RegionCopy* c = region->copies; c->len; c++) {
            const unsigned char* src = nullptr;
            for (const Sec& s : secs)
                if (s.data && c->src >= s.addr && c->src + c->len <= s.addr + s.size) src = s.data + (c->src - s.addr);
            if (!src) {
                fprintf(stderr, "[dol] %s: %08X+%X is outside its data\n", region->id, c->src, c->len);
                exit(94);
            }
            memcpy((void*)(uintptr_t)c->dst, src, c->len);
        }
        for (const RegionWord* w = region->words; w->dst; w++) {  // big-endian, as in the DOL (swapped below)
            unsigned char* p = (unsigned char*)(uintptr_t)w->dst;
            p[0] = (unsigned char)(w->value >> 24), p[1] = (unsigned char)(w->value >> 16);
            p[2] = (unsigned char)(w->value >> 8), p[3] = (unsigned char)w->value;
        }
        for (const RegionBytes* b = region->bytes; b->len; b++) memcpy((void*)(uintptr_t)b->dst, b->bytes, b->len);
        for (Sec& s : secs) free(s.data);
        fprintf(stderr, "[dol] %s build: data placed at the USA addresses\n", region->id);
    }
    for (int i = 7; i < 18 && !region; i++) {  // data sections D0-D10
        u32 off = BE(h + i * 4), addr = BE(h + 0x48 + i * 4), size = BE(h + 0x90 + i * 4);
        if (!size) continue;
        if (addr < WII_MEM1_BASE || addr + size > WII_MEM1_BASE + WII_MEM1_SIZE) continue;
        fseek(f, (long)off, SEEK_SET);
        if (fread((void*)(uintptr_t)addr, 1, size, f) != size) {
            fprintf(stderr, "[dol] short read in data section %d\n", i - 7);
            exit(94);
        }
    }
    fclose(f);
    // Pointer words (link.py): a host function for retail code pointers, else a byte-swap of a data pointer
    // (the data image sits at its retail addresses, so the value stays the same once it is native).
    for (const DolPtr* p = port_dolptr_table; p->addr; p++) {
        if (p->host) *(u32*)(uintptr_t)p->addr = p->host;
        else Swap((unsigned char*)(uintptr_t)p->addr, 4);
    }
    for (const DolFix* d = port_dolfix_table; d->addr; d++)
        if (d->elem == 2 || d->elem == 4 || d->elem == 8)
            for (u32 k = 0; k + d->elem <= d->size; k += d->elem) Swap((unsigned char*)(uintptr_t)(d->addr + k), (int)d->elem);
}
