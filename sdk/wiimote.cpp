// See wiimote.h. The bytes are moved here; what they mean is lib/wiiproto.h.
//
// Finding remotes: every HID device with Nintendo's vendor id and the remote's product id (0306, or 0330 for a
// Wii Remote Plus with MotionPlus inside), opened shared with hid.dll's calls loaded at run time (nothing to
// install). A device that is listed isn't always a remote that is there: a DolphinBar lists all four of its slots
// whether a remote is synced to them or not (writes to an empty slot fail), and Windows 11 keeps a remote that
// switched off listed for minutes (reads just wait; the first write fails). So a device is tried only once a status
// request written to it goes through, and it becomes a remote of the game only once it answers; it is dropped when
// writes fail, a read fails or nothing comes for 6 s. The scan looks again every 2 s and opens only devices whose
// path names Nintendo's vendor id.
// Writing: WriteFile (the Microsoft Bluetooth stack and the DolphinBar take output reports that way; it is the only
// way a Wii Remote Plus takes them over the Microsoft stack, which sends HidD_SetOutputReport's on the control
// channel), padded to the length Windows gives for the device's output reports. Where the first WriteFile fails and
// HidD_SetOutputReport works (other Bluetooth stacks), that one is used for the device from then on; never for a
// Wii Remote Plus (0330), which that call switches off.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "wiimote.h"
#include "wiiproto.h"

typedef unsigned int u32;
u32 sdk_vi_retrace_count();
bool sdk_vi_no_real_input();

using wiiproto::Report;

namespace {

// hid.dll / setupapi.dll, loaded on first use (as sdk/motionhid.cpp does).
struct HiddAttributes {
    ULONG Size;
    USHORT VendorID, ProductID, VersionNumber;
};
struct DevIfData {
    DWORD cbSize;
    GUID InterfaceClassGuid;
    DWORD Flags;
    ULONG_PTR Reserved;
};
struct DevIfDetailW {
    DWORD cbSize;
    WCHAR DevicePath[1];
};
struct HidpCaps {
    USHORT Usage, UsagePage, InputReportByteLength, OutputReportByteLength, FeatureReportByteLength, Reserved[17];
    USHORT NumberCaps[10];
};
typedef void(WINAPI* GetHidGuidFn)(GUID*);
typedef BOOLEAN(WINAPI* GetAttributesFn)(HANDLE, HiddAttributes*);
typedef BOOLEAN(WINAPI* GetPreparsedFn)(HANDLE, PVOID*);
typedef BOOLEAN(WINAPI* FreePreparsedFn)(PVOID);
typedef LONG(WINAPI* GetCapsFn)(PVOID, HidpCaps*);
typedef BOOLEAN(WINAPI* SetOutputFn)(HANDLE, PVOID, ULONG);
typedef HANDLE(WINAPI* GetClassDevsFn)(const GUID*, PCWSTR, HWND, DWORD);
typedef BOOL(WINAPI* EnumIfFn)(HANDLE, PVOID, const GUID*, DWORD, DevIfData*);
typedef BOOL(WINAPI* IfDetailFn)(HANDLE, DevIfData*, DevIfDetailW*, DWORD, PDWORD, PVOID);
typedef BOOL(WINAPI* DestroyListFn)(HANDLE);
GetHidGuidFn pGetHidGuid;
GetAttributesFn pGetAttributes;
GetPreparsedFn pGetPreparsed;
FreePreparsedFn pFreePreparsed;
GetCapsFn pGetCaps;
SetOutputFn pSetOutput;
GetClassDevsFn pGetClassDevs;
EnumIfFn pEnumIf;
IfDetailFn pIfDetail;
DestroyListFn pDestroyList;

bool LoadApis() {
    static int ok = -1;
    if (ok >= 0) return ok != 0;
    HMODULE h = LoadLibraryA("hid.dll"), s = LoadLibraryA("setupapi.dll");
    if (h && s) {
        pGetHidGuid = (GetHidGuidFn)GetProcAddress(h, "HidD_GetHidGuid");
        pGetAttributes = (GetAttributesFn)GetProcAddress(h, "HidD_GetAttributes");
        pGetPreparsed = (GetPreparsedFn)GetProcAddress(h, "HidD_GetPreparsedData");
        pFreePreparsed = (FreePreparsedFn)GetProcAddress(h, "HidD_FreePreparsedData");
        pGetCaps = (GetCapsFn)GetProcAddress(h, "HidP_GetCaps");
        pSetOutput = (SetOutputFn)GetProcAddress(h, "HidD_SetOutputReport");
        pGetClassDevs = (GetClassDevsFn)GetProcAddress(s, "SetupDiGetClassDevsW");
        pEnumIf = (EnumIfFn)GetProcAddress(s, "SetupDiEnumDeviceInterfaces");
        pIfDetail = (IfDetailFn)GetProcAddress(s, "SetupDiGetDeviceInterfaceDetailW");
        pDestroyList = (DestroyListFn)GetProcAddress(s, "SetupDiDestroyDeviceInfoList");
    }
    ok = pGetHidGuid && pGetAttributes && pGetClassDevs && pEnumIf && pIfDetail && pDestroyList;
    return ok != 0;
}

enum Source { REAL, FAKE, REPLAY };

struct Logged {  // one line of a NICECRASH_WIIMOTE_LOG file
    DWORD ms;
    Report r;
};

// A device being tried or used. Its remote number (chan) comes only once the remote has answered a status request:
// a device that takes writes but never answers (a stale listing) takes no player's place.
struct Dev {
    std::atomic<bool> used{false};
    Source source = REAL;
    HANDLE h = INVALID_HANDLE_VALUE;
    std::wstring path;
    bool plus = false, dolphinBar = false;
    USHORT inLen = 22, outLen = 22;
    bool setOutput = false;  // writes go by HidD_SetOutputReport (chosen once, when the device is first tried)
    std::mutex wmu;          // one write at a time (the remote's thread, and the motors-off call at exit)
    HANDLE readEv = nullptr, writeEv = nullptr;
    // The fake and the replay.
    wiiproto::FakeRemote fake;
    std::vector<Logged> replay;
    size_t replayAt = 0;
    DWORD startMs = 0;
    bool logged = false;  // NICECRASH_WIIMOTE_LOG records this one (the first device that runs)
    // What the game reads (g_mu).
    WiimoteState pub{};
    int chan = -1;
    std::atomic<int> rumbleWant{0}, rumbleSent{0};
};
const int kDevs = 8;  // 4 players, and room for listings being tried (a DolphinBar lists 4)
Dev g_dev[kDevs];
int g_chanDev[4] = {-1, -1, -1, -1};  // remote -> device (g_mu)
std::mutex g_mu;            // g_dev[].pub, .chan, g_chanDev
std::mutex g_pathMu;        // the paths open and the ones resting
std::vector<std::wstring> g_resting;  // paths that failed the last probe (an empty DolphinBar slot, a stale remote)
FILE* g_log;
DWORD g_logStart;
std::mutex g_logMu;
std::atomic<bool> g_logTaken{false};

void LogReport(const Dev& d, const char* dir, const uint8_t* b, int n) {
    if (!g_log || !d.logged) return;
    std::lock_guard<std::mutex> l(g_logMu);
    static long lines;
    if (++lines > 200000) return;  // ~30 minutes at 100 reports a second
    fprintf(g_log, "%lu %s", (unsigned long)(GetTickCount() - g_logStart), dir);
    for (int i = 0; i < n; i++) fprintf(g_log, " %02x", b[i]);
    fputc('\n', g_log);
}

const char* NameOf(const Dev& d) {
    if (d.source == FAKE) return "Wii Remote (pretend)";
    if (d.source == REPLAY) return "Wii Remote (replay)";
    if (d.dolphinBar) return d.plus ? "Wii Remote Plus (DolphinBar)" : "Wii Remote (DolphinBar)";
    return d.plus ? "Wii Remote Plus" : "Wii Remote";
}

// ---- Real remotes: writing and reading with a time limit (overlapped: a remote that is gone never blocks) ----
bool WriteFileTimed(Dev& d, const uint8_t* buf, int n) {
    OVERLAPPED ov{};
    ov.hEvent = d.writeEv;
    ResetEvent(d.writeEv);
    DWORD put = 0;
    if (WriteFile(d.h, buf, n, &put, &ov)) return true;
    if (GetLastError() != ERROR_IO_PENDING) return false;
    if (WaitForSingleObject(d.writeEv, 500) != WAIT_OBJECT_0) CancelIo(d.h);
    return GetOverlappedResult(d.h, &ov, &put, TRUE) && put > 0;
}

// `probe`: the first write to a device: WriteFile, else HidD_SetOutputReport, and the one that worked is used from
// then on. Later writes go only the chosen way (a passing failure must not switch a remote that takes WriteFile only).
bool WriteReal(Dev& d, const Report& r, bool probe = false) {
    std::lock_guard<std::mutex> lock(d.wmu);
    uint8_t buf[64] = {};
    int n = d.outLen >= r.len && d.outLen <= (int)sizeof buf ? d.outLen : r.len;
    memcpy(buf, r.b, r.len);
    if (!probe) return d.setOutput ? pSetOutput && pSetOutput(d.h, buf, n) : WriteFileTimed(d, buf, n);
    d.setOutput = false;
    if (WriteFileTimed(d, buf, n)) return true;
    // Never for a Wii Remote Plus (0330): HidD_SetOutputReport goes by the control channel, which switches it off on
    // the Microsoft stack (WiiBrew; jloehr/Wiimote-HIDAPI). A DolphinBar shows every remote as 0306, so a 0330 is
    // always a remote over Bluetooth, whatever its path looks like.
    if (d.plus) return false;
    if (pSetOutput && pSetOutput(d.h, buf, n)) {
        d.setOutput = true;
        fprintf(stderr, "[wiimote] a remote %s takes output reports by HidD_SetOutputReport (WriteFile failed)\n",
                d.dolphinBar ? "on a DolphinBar" : "over Bluetooth");
        return true;
    }
    return false;
}

int ReadReal(Dev& d, uint8_t* buf, int cap, int* n, DWORD waitMs) {
    OVERLAPPED ov{};
    ov.hEvent = d.readEv;
    ResetEvent(d.readEv);
    DWORD got = 0;
    if (!ReadFile(d.h, buf, cap, &got, &ov)) {
        if (GetLastError() != ERROR_IO_PENDING) return -1;
        if (WaitForSingleObject(d.readEv, waitMs) != WAIT_OBJECT_0) {
            CancelIo(d.h);
            if (!GetOverlappedResult(d.h, &ov, &got, TRUE)) return GetLastError() == ERROR_OPERATION_ABORTED ? 0 : -1;
        } else if (!GetOverlappedResult(d.h, &ov, &got, FALSE)) {
            return -1;
        }
    }
    *n = (int)got;
    return got > 0 ? 1 : 0;
}

// ---- The pretend remote and the replay ----
// NICECRASH_WIIMOTE_FAKE: the pose and buttons for the retrace `now` (the last entry whose retrace has come).
bool FakePose(const char* spec, u32 now, float* roll, float* pitch, unsigned* buttons) {
    bool any = false;
    for (const char* p = spec; p && *p && *p != '|';) {
        float r = 0, t = 0;
        unsigned b = 0, from = 0;
        int used = 0;
        if (sscanf(p, "%f,%f%n", &r, &t, &used) < 2) break;
        const char* q = p + used;
        if (*q == ',') {
            int u2 = 0;
            if (sscanf(q + 1, "%x%n", &b, &u2) >= 1) q += 1 + u2;
        }
        if (*q == '@') {
            int u3 = 0;
            if (sscanf(q + 1, "%u%n", &from, &u3) >= 1) q += 1 + u3;
        }
        if (now >= from) {
            *roll = r, *pitch = t, *buttons = b;
            any = true;
        }
        const char* semi = strchr(q, ';');
        if (!semi) break;
        p = semi + 1;
    }
    return any;
}

bool LoadReplay(const char* file, std::vector<Logged>* out) {
    FILE* f = fopen(file, "r");
    if (!f) return false;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        unsigned long ms;
        char dir[8];
        int used = 0;
        if (sscanf(line, "%lu %7s%n", &ms, dir, &used) < 2 || strcmp(dir, "in") != 0) continue;
        Logged e{(DWORD)ms, {}};
        const char* p = line + used;
        unsigned v;
        int u2;
        while (e.r.len < wiiproto::kMaxReport && sscanf(p, "%x%n", &v, &u2) == 1) {
            e.r.b[e.r.len++] = (uint8_t)v;
            p += u2;
        }
        if (e.r.len) out->push_back(e);
    }
    fclose(f);
    return !out->empty();
}


// ---- One device's thread: reports in, replies out, the game's copy kept fresh ----
bool Write(Dev& d, const Report& r) {
    LogReport(d, "out", r.b, r.len);
    if (d.source == FAKE) {
        d.fake.Write(r.b, r.len);
        return true;
    }
    if (d.source == REPLAY) return true;
    return WriteReal(d, r);
}

void Drop(Dev& d, const char* why) {
    int chan;
    {
        std::lock_guard<std::mutex> l(g_mu);
        chan = d.chan;
        if (chan >= 0) g_chanDev[chan] = -1;
        d.chan = -1;
    }
    if (chan >= 0) fprintf(stderr, "[wiimote] remote %d: gone (%s)\n", chan + 1, why);
    if (d.h != INVALID_HANDLE_VALUE) CloseHandle(d.h);
    d.h = INVALID_HANDLE_VALUE;
    d.rumbleSent = 0;
    {
        std::lock_guard<std::mutex> l(g_pathMu);
        g_resting.push_back(d.path);
        d.path.clear();
    }
    d.used = false;
}

void Run(int i) {
    Dev& d = g_dev[i];
    static const char* fakeSpec = getenv("NICECRASH_WIIMOTE_FAKE");
    d.logged = g_log && !g_logTaken.exchange(true);
    wiiproto::Remote proto;
    d.startMs = GetTickCount();
    proto.Start(-1, d.startMs);
    int sentRumble = 0, writeFails = 0, chan = -1;
    bool calibSaid = false;
    uint8_t buf[256];
    for (;;) {
        DWORD now = GetTickCount();
        // Replies and requests the protocol wants sent (the rumble rides on all of them).
        int want = d.rumbleWant;
        if (want != sentRumble) {
            proto.SetRumble(want != 0);
            sentRumble = want;
        }
        proto.Tick(now);
        while (proto.Pending()) {
            Report r = proto.Pop();
            if (Write(d, r)) {
                writeFails = 0;
                d.rumbleSent = proto.Rumble() ? 1 : 0;
            } else if (++writeFails >= 3) {
                return Drop(d, "writes fail");
            }
        }
        // The next report in.
        int n = 0, got;
        if (d.source == REAL) {
            got = ReadReal(d, buf, d.inLen > 0 && d.inLen <= (int)sizeof buf ? d.inLen : (int)sizeof buf, &n, 100);
            if (got < 0) return Drop(d, "read failed");
        } else if (d.source == FAKE) {
            float roll = 0, pitch = 0;
            unsigned b = 0;
            FakePose(fakeSpec, sdk_vi_retrace_count(), &roll, &pitch, &b);
            wiiproto::SidewaysAcc(roll, pitch, d.fake.grav);
            d.fake.buttons = (uint16_t)b;
            Report r;
            got = d.fake.Read(now, &r) ? 1 : 0;
            if (got) memcpy(buf, r.b, n = r.len);
            else Sleep(2);
        } else {
            got = 0;
            if (d.replayAt < d.replay.size() && now - d.startMs >= d.replay[d.replayAt].ms - d.replay[0].ms) {
                const Report& r = d.replay[d.replayAt++].r;
                memcpy(buf, r.b, n = r.len);
                got = 1;
            } else Sleep(2);
        }
        if (got > 0) {
            LogReport(d, "in", buf, n);
            proto.Feed(buf, n, now);
        } else if (d.source == REAL && now - proto.LastDataAt() > 6000) {
            return Drop(d, chan >= 0 ? "nothing for 6 s" : "no answer");
        }
        // The first answer: the lowest free remote number, and its LED.
        if (chan < 0 && proto.statusSeen) {
            {
                std::lock_guard<std::mutex> l(g_mu);
                for (int c = 0; c < 4 && chan < 0; c++)
                    if (g_chanDev[c] < 0) chan = c;
                if (chan >= 0) {
                    g_chanDev[chan] = i;
                    d.chan = chan;
                }
            }
            if (chan >= 0) {
                proto.SetPlayer(chan);
                fprintf(stderr, "[wiimote] remote %d: %s, battery %u\n", chan + 1, NameOf(d), proto.battery);
            }
        }
        if (chan >= 0 && proto.calibDone && !calibSaid) {
            calibSaid = true;
            fprintf(stderr, "[wiimote] remote %d: 0 g %d %d %d, 1 g %d %d %d (%s)\n", chan + 1, proto.calib.zero[0], proto.calib.zero[1],
                    proto.calib.zero[2], proto.calib.one[0], proto.calib.one[1], proto.calib.one[2],
                    proto.calibFromRemote ? "the remote's" : "defaults");
        }
        std::lock_guard<std::mutex> l(g_mu);
        d.pub.buttons = proto.buttons;
        memcpy(d.pub.acc, proto.acc, sizeof d.pub.acc);
        d.pub.haveAcc = proto.haveAcc;
        d.pub.battery = proto.battery;
        d.pub.lowBattery = proto.lowBattery || (d.source == FAKE && strstr(fakeSpec, "|lowbat"));
    }
}

int FreeDev() {
    for (int i = 0; i < kDevs; i++)
        if (!g_dev[i].used) return i;
    return -1;
}

void Scan() {
    if (!LoadApis()) return;
    GUID g;
    pGetHidGuid(&g);
    HANDLE list = pGetClassDevs(&g, nullptr, nullptr, 0x12 /* DIGCF_PRESENT | DIGCF_DEVICEINTERFACE */);
    if (list == INVALID_HANDLE_VALUE) return;
    for (DWORD k = 0; FreeDev() >= 0; k++) {
        DevIfData di{};
        di.cbSize = sizeof di;
        if (!pEnumIf(list, nullptr, &g, k, &di)) break;
        DWORD need = 0;
        pIfDetail(list, &di, nullptr, 0, &need, nullptr);
        if (!need) continue;
        DevIfDetailW* det = (DevIfDetailW*)calloc(1, need);
        if (!det) break;
        det->cbSize = sizeof(void*) == 8 ? 8 : sizeof(DWORD) + sizeof(WCHAR);
        if (!pIfDetail(list, &di, det, need, nullptr, nullptr)) {
            free(det);
            continue;
        }
        std::wstring path = det->DevicePath;
        free(det);
        // Only Nintendo's devices are opened: the path names the vendor (USB "vid_057e", Bluetooth "vid&0002057e"),
        // so no other device on the PC is touched.
        std::wstring low = path;
        for (auto& ch : low) ch = (wchar_t)towlower(ch);
        if (low.find(L"057e") == std::wstring::npos) continue;
        bool skip = false;
        {
            std::lock_guard<std::mutex> l(g_pathMu);
            for (int i = 0; i < kDevs; i++) skip |= g_dev[i].used && _wcsicmp(g_dev[i].path.c_str(), path.c_str()) == 0;
            for (auto& r : g_resting) skip |= _wcsicmp(r.c_str(), path.c_str()) == 0;
        }
        if (skip) continue;
        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                               FILE_FLAG_OVERLAPPED, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        HiddAttributes a{};
        a.Size = sizeof a;
        if (!pGetAttributes(h, &a) || !wiiproto::IsRemote(a.VendorID, a.ProductID)) {
            CloseHandle(h);
            continue;
        }
        const int i = FreeDev();
        Dev& d = g_dev[i];
        d.source = REAL;
        d.h = h;
        d.path = path;
        d.plus = a.ProductID == wiiproto::kRemotePlus;
        // Bluetooth HID paths name the Bluetooth HID service ({00001124-...}); a DolphinBar's slots are USB devices.
        d.dolphinBar = low.find(L"00001124-0000-1000-8000-00805f9b34fb") == std::wstring::npos && low.find(L"bthenum") == std::wstring::npos &&
                       low.find(L"&0002057e") == std::wstring::npos;
        d.inLen = d.outLen = 22;
        PVOID pp = nullptr;
        if (pGetPreparsed && pGetCaps && pFreePreparsed && pGetPreparsed(h, &pp)) {
            HidpCaps c{};
            if (pGetCaps(pp, &c) == 0x110000 /* HIDP_STATUS_SUCCESS */) {
                if (c.InputReportByteLength) d.inLen = c.InputReportByteLength;
                if (c.OutputReportByteLength) d.outLen = c.OutputReportByteLength;
            }
            pFreePreparsed(pp);
        }
        if (!d.readEv) d.readEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!d.writeEv) d.writeEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        // Is a remote really there? A status request must go through; Run then waits for its answer (6 s) before the
        // device gets a remote number.
        Report probe = wiiproto::Out(wiiproto::OUT_STATUS, false, {0x00});
        if (!WriteReal(d, probe, true)) {
            CloseHandle(h);
            d.h = INVALID_HANDLE_VALUE;
            std::lock_guard<std::mutex> l(g_pathMu);
            g_resting.push_back(path);
            d.path.clear();
            continue;
        }
        d.used = true;
        fprintf(stderr, "[wiimote] trying %04X:%04X %s (reports in %u, out %u bytes, writes by %s)\n", a.VendorID, a.ProductID,
                d.dolphinBar ? "on a DolphinBar" : "over Bluetooth", d.inLen, d.outLen, d.setOutput ? "HidD_SetOutputReport" : "WriteFile");
        std::thread(Run, i).detach();
    }
    pDestroyList(list);
    // A path that failed rests for the next scan (2-4 s), then is tried again.
    std::lock_guard<std::mutex> l(g_pathMu);
    static int rest;
    if (++rest >= 2) {
        rest = 0;
        g_resting.clear();
    }
}

int DevOf(int chan) {  // g_mu held
    return chan >= 0 && chan < 4 ? g_chanDev[chan] : -1;
}

}  // namespace

void sdk_wiimote_start() {
    static std::once_flag started;
    std::call_once(started, [] {
        if (const char* f = getenv("NICECRASH_WIIMOTE_LOG")) {
            if (*f) g_log = fopen(f, "w");
            g_logStart = GetTickCount();
            if (g_log) setvbuf(g_log, nullptr, _IOFBF, 1 << 16);
        }
        const char* fake = getenv("NICECRASH_WIIMOTE_FAKE");
        const char* replay = getenv("NICECRASH_WIIMOTE_REPLAY");
        if (fake && *fake) {
            g_dev[0].source = FAKE;
            g_dev[0].used = true;
            fprintf(stderr, "[wiimote] a pretend remote (NICECRASH_WIIMOTE_FAKE)\n");
            std::thread(Run, 0).detach();
        } else if (replay && *replay) {
            if (LoadReplay(replay, &g_dev[0].replay)) {
                g_dev[0].source = REPLAY;
                g_dev[0].used = true;
                fprintf(stderr, "[wiimote] replaying %u reports from %s\n", (unsigned)g_dev[0].replay.size(), replay);
                std::thread(Run, 0).detach();
            } else {
                fprintf(stderr, "[wiimote] NICECRASH_WIIMOTE_REPLAY: nothing read from %s\n", replay);
            }
        }
        if (sdk_vi_no_real_input()) return;  // tests: no real remote is opened
        std::thread([] {
            for (;;) {
                Scan();
                Sleep(2000);
            }
        }).detach();
    });
}

bool sdk_wiimote_read(int chan, WiimoteState* s) {
    if (chan < 0 || chan > 3) return false;
    sdk_wiimote_start();
    std::lock_guard<std::mutex> l(g_mu);
    const int i = DevOf(chan);
    if (i < 0) return false;
    *s = g_dev[i].pub;
    return true;
}

void sdk_wiimote_rumble(int chan, bool on) {
    std::lock_guard<std::mutex> l(g_mu);
    const int i = DevOf(chan);
    if (i >= 0) g_dev[i].rumbleWant = on ? 1 : 0;
}

bool sdk_wiimote_pretend() {
    sdk_wiimote_start();
    return g_dev[0].used && g_dev[0].source != REAL;
}

const char* sdk_wiimote_name(int chan) {
    std::lock_guard<std::mutex> l(g_mu);
    const int i = DevOf(chan);
    return i < 0 ? nullptr : NameOf(g_dev[i]);
}

// The game is closing: a motor that is on is switched off now (the remote's thread may be stopped before its next
// write). The write waits at most ~100 ms for the remote's thread to finish one of its own.
void sdk_wiimote_shutdown() {
    for (int i = 0; i < kDevs; i++) {
        Dev& d = g_dev[i];
        d.rumbleWant = 0;
        if (!d.used || d.source != REAL || !d.rumbleSent) continue;
        for (int t = 0; t < 10; t++) {
            if (d.wmu.try_lock()) {
                d.wmu.unlock();
                if (d.h != INVALID_HANDLE_VALUE) WriteReal(d, wiiproto::Out(wiiproto::OUT_RUMBLE, false, {0x00}));
                d.rumbleSent = 0;
                break;
            }
            Sleep(10);
        }
    }
    if (g_log) fflush(g_log);
}
