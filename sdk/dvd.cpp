// Host SDK: DVD. Serves the disc's file system from the player's own extracted disc (the files/ folder recorded
// by the dump importer in %LOCALAPPDATA%\NiceCrash\dump.ini). Reads complete before they return; "async" requests are
// done by the time they return, so DVDGetCommandBlockStatus always reports DVD_STATE_END (0).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstddef>
#include <cstring>
#include <string>
#include "portconfig.h"
#include "project.h"
#include "sdk.h"
int sdk_prio_mask();              // sdk/thread.cpp
bool sdk_cpu_held();              // sdk/thread.cpp: this thread holds the Wii CPU
extern "C" int sdk_vi_overdue();  // sdk/vi.cpp: retraces due but not delivered yet
void sdk_ax_pump(int due);        // sdk/ax.cpp: mix sound for those retraces ahead of them

// The game's view of DVDFileInfo (filecd.cpp, SDK dvd.h): the command block, then start offset and length. The
// members have the header's types, so the layout matches the game's on a 64-bit PC too, where the block's pointers
// are 8 bytes (with a fixed 0x30-byte block the game's size field stayed 0 there, and every seek was refused).
struct DVDCommandBlockView {
    void* next;
    void* prev;
    u32 command;
    s32 state;
    u32 offset;
    u32 length;
    void* addr;
    u32 transferSize;
    u32 transferTotal;
    void* id;
    void* callback;  // the file tag goes here and in userData, which the game never reads (0x28 on the Wii)
    void* userData;
};
struct DVDFileInfo {
    union {
        DVDCommandBlockView cmd;
        u8 block[sizeof(DVDCommandBlockView)];
    };
    u32 startAddr;  // offset 0x30 on the Wii
    u32 length;     // offset 0x34
    void* callback; // offset 0x38
};
static const size_t kTagAt = offsetof(DVDCommandBlockView, callback);
#ifndef _WIN64
static_assert(sizeof(DVDFileInfo) == 0x3C && offsetof(DVDFileInfo, length) == 0x34 && kTagAt == 0x28,
              "DVDFileInfo keeps the SDK layout");
#endif

struct DvdFile {
    DVDFileInfo* info;
    HANDLE h;
    u32 gen;  // bumped on every open, kept in the tag: a closed file's old struct (or copy) no longer matches
};
static DvdFile g_files[64];
static char g_fileName[64][40];  // NICECRASH_FILELOG (testing)
extern "C" const char* sdk_log_stamp(void);
static bool FileLog() {
    static const bool on = getenv("NICECRASH_FILELOG") != nullptr;
    return on;
}

static std::string g_root;

static const std::string& Root() {
    if (g_root.empty()) {
        portcfg::Values v;
        if (const char* e = getenv("EXCITE_TRUCK_DISC")) g_root = e;
        else if (portcfg::Read(portcfg::DumpIniPath(), v)) g_root = v["disc"];
        if (g_root.empty()) {
            fprintf(stderr, "[dvd] no disc configured: run build/import.exe <your extracted disc folder> first\n");
            // Started by double-clicking the game's exe instead of the launcher: say what to do instead of vanishing.
            if (!getenv("NICECRASH_LAUNCHED") && !getenv("NICECRASH_HIDEWINDOW"))
                MessageBoxA(nullptr,
                            "The game hasn't been set up yet.\n\nStart " PROJECT_NAME " with NiceCrash.exe and give "
                            "it your Excite Truck disc image first.",
                            PROJECT_NAME, MB_OK | MB_ICONINFORMATION | MB_TOPMOST | MB_SETFOREGROUND);
            exit(95);
        }
    }
    return g_root;
}

// The open file's slot is also stored inside the DVDFileInfo (in its command block, which the game never reads),
// so a copy of the struct still finds its file: Bink opens into one DVDFileInfo and reads through a copy.
static const u32 kDvdTag = 0x4E434456;  // 'NCDV'

static DvdFile* Find(DVDFileInfo* info) {
    if (!info) {
        for (auto& f : g_files)
            if (!f.info) return &f;
        return nullptr;
    }
    u32 tag, idx;
    memcpy(&tag, info->block + kTagAt, 4);
    memcpy(&idx, info->block + kTagAt + 4, 4);
    if (tag == kDvdTag && (idx & 0xFF) < 64) {
        DvdFile& f = g_files[idx & 0xFF];
        if (f.info && f.gen == (idx >> 8)) return &f;
    }
    for (auto& f : g_files)
        if (f.info == info) return &f;
    return nullptr;
}

void gxr_disc_read_into(const void* p, size_t n);  // sdk/gxrender.cpp (NICECRASH_COPYRAMCHECK)
// One read, at its own offset (the handle's position isn't used: a read inside another one would move it).
static s32 ReadAt(HANDLE h, void* dst, s32 size, s32 offset) {
    gxr_disc_read_into(dst, (size_t)size);
    static const int slow = getenv("NICECRASH_SLOWDISC") ? atoi(getenv("NICECRASH_SLOWDISC")) : 0;  // testing: ms per read
    if (slow) Sleep(slow);
    OVERLAPPED o{};
    o.Offset = (DWORD)offset;
    DWORD got = 0;
    if (!ReadFile(h, dst, (DWORD)size, &got, &o) && GetLastError() != ERROR_HANDLE_EOF) return -1;
    return (s32)got;
}
// The game's threads take turns with one "CPU", and the sound is mixed by whoever has it. On the Wii the disc works on
// its own; here a read that takes long (a sleeping hard disk, a USB stick, a virus scanner) held the CPU and the sound ran
// out. So another thread reads, and this one keeps the sound going meanwhile (sdk_ax_pump, as during waits for the
// graphics). Quick reads, nearly all of them, end within the short spin. NICECRASH_PLAINDISC=1 (testing): as before.
static struct Reader {
    HANDLE go, done;
    HANDLE h;
    void* dst;
    s32 size, offset, got;
    volatile LONG busy;
} g_reader;
static DWORD WINAPI ReaderMain(void*) {
    for (;;) {
        WaitForSingleObject(g_reader.go, INFINITE);
        g_reader.got = ReadAt(g_reader.h, g_reader.dst, g_reader.size, g_reader.offset);
        InterlockedExchange(&g_reader.busy, 0);
        SetEvent(g_reader.done);
    }
}
static s32 ReadKeepingSound(HANDLE h, void* dst, s32 size, s32 offset) {
    static const bool plain = getenv("NICECRASH_PLAINDISC") != nullptr;
    static thread_local bool inside;  // the sound's own refill reads while we wait for another read
    static int ready = -1;
    if (plain || inside || !sdk_cpu_held()) return ReadAt(h, dst, size, offset);
    if (ready < 0) {
        g_reader.go = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        g_reader.done = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        HANDLE t = g_reader.go && g_reader.done ? CreateThread(nullptr, 256 << 10, ReaderMain, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr) : nullptr;
        if (t) {
            if (sdk_prio_mask() & 2) SetThreadPriority(t, THREAD_PRIORITY_ABOVE_NORMAL);  // like the game's own threads
            CloseHandle(t);
        }
        ready = t != nullptr;
    }
    if (!ready) return ReadAt(h, dst, size, offset);
    inside = true;
    g_reader.h = h;
    g_reader.dst = dst;
    g_reader.size = size;
    g_reader.offset = offset;
    InterlockedExchange(&g_reader.busy, 1);
    SetEvent(g_reader.go);
    for (int i = 0; i < 2000 && g_reader.busy; i++) YieldProcessor();
    while (WaitForSingleObject(g_reader.done, 2) != WAIT_OBJECT_0) sdk_ax_pump(sdk_vi_overdue());
    inside = false;
    return g_reader.got;
}

static void Tag(DVDFileInfo* info, DvdFile* f) {
    u32 idx = (u32)(f - g_files) | (f->gen << 8);
    memcpy(info->block + kTagAt, &kDvdTag, 4);
    memcpy(info->block + kTagAt + 4, &idx, 4);
}

extern "C" {

int DVDOpen(const char* path, DVDFileInfo* info) {
    std::string p = Root();
    if (*path != '/' && *path != '\\') p += '\\';
    for (const char* c = path; *c; c++) p += (*c == '/') ? '\\' : *c;
    HANDLE h = CreateFileA(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        sdk_log("DVDOpen %s: not found", path);
        return 0;
    }
    DvdFile* slot = Find(info);  // the same struct reopened without a close: reuse its slot (closing the old file)
    if (slot && slot->info != info) slot = nullptr;  // a copy of another open file's struct: that file stays open
    if (slot && slot->h) CloseHandle(slot->h);
    if (!slot) slot = Find(nullptr);
    if (!slot) {
        CloseHandle(h);
        return 0;
    }
    slot->info = info;
    slot->h = h;
    slot->gen = (slot->gen + 1) & 0xFFFFFF;
    memset(info, 0, sizeof(*info));
    Tag(info, slot);
    info->length = GetFileSize(h, nullptr);
    sdk_log("DVDOpen %s (%u bytes)", path, info->length);
    if (FileLog()) {
        const char* b = path;
        for (const char* c = path; *c; c++)
            if (*c == '/' || *c == '\\') b = c + 1;
        snprintf(g_fileName[slot - g_files], sizeof g_fileName[0], "%s", b);
        fprintf(stderr, "%s[file] open %s (%u bytes)\n", sdk_log_stamp(), b, info->length);
    }
    return 1;
}

// Entry numbers: the SDK maps a path to its FST index. The host hands out numbers on demand and remembers the path
// (the game only passes them back to DVDFastOpen). -1 = not found, as the SDK reports.
static std::string g_entries[1024];
static int g_nentries;

s32 DVDConvertPathToEntrynum(const char* path) {
    std::string p = Root();
    if (*path != '/' && *path != '\\') p += '\\';
    for (const char* c = path; *c; c++) p += (*c == '/') ? '\\' : *c;
    DWORD a = GetFileAttributesA(p.c_str());
    if (a == INVALID_FILE_ATTRIBUTES) {
        sdk_log("DVDConvertPathToEntrynum %s: not found", path);
        return -1;
    }
    for (int i = 0; i < g_nentries; i++)
        if (g_entries[i] == path) return i;
    if (g_nentries == 1024) return -1;
    g_entries[g_nentries] = path;
    return g_nentries++;
}

int DVDFastOpen(s32 entry, DVDFileInfo* info) {
    if (entry < 0 || entry >= g_nentries) return 0;
    return DVDOpen(g_entries[entry].c_str(), info);
}

int DVDCancel(void* block) { return 0; }

int DVDClose(DVDFileInfo* info) {
    DvdFile* f = Find(info);
    if (!f) return 0;
    CloseHandle(f->h);
    f->info = nullptr;
    f->h = nullptr;
    memset(info->block + kTagAt, 0, 8);  // untag
    return 1;
}

s32 DVDReadPrio(DVDFileInfo* info, void* dst, s32 size, s32 offset, s32 prio) {
    DvdFile* f = Find(info);
    if (!f) return -1;
    if (FileLog()) {
        LARGE_INTEGER q, t0, t1;
        QueryPerformanceFrequency(&q), QueryPerformanceCounter(&t0);
        s32 r = ReadKeepingSound(f->h, dst, size, offset);
        QueryPerformanceCounter(&t1);
        fprintf(stderr, "%s[file] read %s %d bytes at %d: %.2f ms\n", sdk_log_stamp(), g_fileName[f - g_files], size, offset,
                (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)q.QuadPart);
        return r;
    }
    return ReadKeepingSound(f->h, dst, size, offset);
}

int DVDReadAsyncPrio(DVDFileInfo* info, void* dst, s32 size, s32 offset, void (*cb)(s32, DVDFileInfo*), s32 prio) {
    s32 r = DVDReadPrio(info, dst, size, offset, prio);
    if (r < 0) return 0;
    if (cb) cb(r, info);
    return 1;
}

s32 DVDGetCommandBlockStatus(const void*) { return 0; }  // DVD_STATE_END
s32 DVDGetDriveStatus(void) { return 0; }                // DVD_STATE_END: idle, disc present
int DVDCancelAll(void) { return 1; }

}  // extern "C"
