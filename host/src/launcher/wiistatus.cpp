// See wiistatus.h.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "wiistatus.h"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

#include "wiiproto.h"

namespace {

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

std::mutex g_mu;
std::vector<WiiRemoteSeen> g_seen;
std::atomic<ULONGLONG> g_wantedAt{0};
std::atomic<bool> g_looked{false};

// One status request and up to 400 ms for its reply (other reports are skipped). The game, if it is running, gets the
// reply too and simply asks for its reports again (sdk/wiimote.cpp does so after every status report).
void Ask(HANDLE h, USHORT outLen, USHORT inLen, bool noSet, WiiRemoteSeen* r) {
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    uint8_t buf[64] = {};
    wiiproto::Report q = wiiproto::Out(wiiproto::OUT_STATUS, false, {0x00});
    memcpy(buf, q.b, q.len);
    const DWORD n = outLen >= q.len && outLen <= sizeof buf ? outLen : (DWORD)q.len;
    OVERLAPPED ov{};
    ov.hEvent = ev;
    DWORD put = 0;
    bool ok = WriteFile(h, buf, n, &put, &ov) != 0;
    if (!ok && GetLastError() == ERROR_IO_PENDING) {
        if (WaitForSingleObject(ev, 300) != WAIT_OBJECT_0) CancelIo(h);
        ok = GetOverlappedResult(h, &ov, &put, TRUE) && put > 0;
    }
    // Other Bluetooth stacks; never a Wii Remote Plus, which that call (the control channel) switches off.
    if (!ok && !noSet) ok = pSetOutput && pSetOutput(h, buf, n);
    const ULONGLONG until = GetTickCount64() + 400;
    while (ok && GetTickCount64() < until) {
        uint8_t in[256];
        DWORD got = 0;
        OVERLAPPED ro{};
        ro.hEvent = ev;
        ResetEvent(ev);
        const DWORD cap = inLen && inLen <= sizeof in ? inLen : sizeof in;
        if (!ReadFile(h, in, cap, &got, &ro)) {
            if (GetLastError() != ERROR_IO_PENDING) break;
            const ULONGLONG now = GetTickCount64();
            const DWORD left = now < until ? (DWORD)(until - now) : 0;  // worked out once: never a wrapped wait
            if (WaitForSingleObject(ev, left) != WAIT_OBJECT_0) CancelIo(h);
            if (!GetOverlappedResult(h, &ro, &got, TRUE)) break;
        }
        if (got >= 7 && in[0] == wiiproto::IN_STATUS) {
            r->answers = true;
            r->battery = in[6];
            r->low = (in[3] & 1) != 0;
            break;
        }
    }
    CloseHandle(ev);
}

void Look() {
    std::vector<WiiRemoteSeen> seen;
    if (getenv("NICECRASH_WIIMOTE_FAKE")) {
        // "lowbat" in it: a low battery; "silent" (pictures of the page only, not the game's form): paired, not answering.
        const char* f = getenv("NICECRASH_WIIMOTE_FAKE");
        const bool low = strstr(f, "lowbat") != nullptr, silent = strstr(f, "silent") != nullptr;
        seen.push_back({L"Wii Remote (pretend)", !silent, silent ? -1 : low ? 0x20 : 0xC8, low});
    } else if (LoadApis()) {
        GUID g;
        pGetHidGuid(&g);
        HANDLE list = pGetClassDevs(&g, nullptr, nullptr, 0x12);
        for (DWORD i = 0; list != INVALID_HANDLE_VALUE && seen.size() < 8; i++) {
            DevIfData di{};
            di.cbSize = sizeof di;
            if (!pEnumIf(list, nullptr, &g, i, &di)) break;
            DWORD need = 0;
            pIfDetail(list, &di, nullptr, 0, &need, nullptr);
            if (!need) continue;
            DevIfDetailW* det = (DevIfDetailW*)calloc(1, need);
            if (!det) break;
            det->cbSize = sizeof(void*) == 8 ? 8 : sizeof(DWORD) + sizeof(WCHAR);
            std::wstring path;
            if (pIfDetail(list, &di, det, need, nullptr, nullptr)) path = det->DevicePath;
            free(det);
            std::wstring low = path;
            for (auto& c : low) c = (wchar_t)towlower(c);
            if (low.find(L"057e") == std::wstring::npos) continue;  // only Nintendo's devices are opened
            HANDLE h = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                   FILE_FLAG_OVERLAPPED, nullptr);
            if (h == INVALID_HANDLE_VALUE) continue;
            HiddAttributes a{};
            a.Size = sizeof a;
            if (pGetAttributes(h, &a) && wiiproto::IsRemote(a.VendorID, a.ProductID)) {
                const bool bt = low.find(L"00001124-0000-1000-8000-00805f9b34fb") != std::wstring::npos || low.find(L"bthenum") != std::wstring::npos ||
                                low.find(L"&0002057e") != std::wstring::npos;  // the game's test (sdk/wiimote.cpp)
                WiiRemoteSeen r{a.ProductID == wiiproto::kRemotePlus ? L"Wii Remote Plus" : L"Wii Remote", false, -1, false};
                if (!bt) r.name += L" (DolphinBar)";
                USHORT inLen = 22, outLen = 22;
                PVOID pp = nullptr;
                if (pGetPreparsed && pGetCaps && pFreePreparsed && pGetPreparsed(h, &pp)) {
                    HidpCaps c{};
                    if (pGetCaps(pp, &c) == 0x110000) inLen = c.InputReportByteLength, outLen = c.OutputReportByteLength;
                    pFreePreparsed(pp);
                }
                Ask(h, outLen, inLen, a.ProductID == wiiproto::kRemotePlus, &r);  // a 0330 is never on a DolphinBar (it shows 0306)
                // A DolphinBar lists its 4 slots with or without a remote: an empty slot (no answer) is not a remote.
                if (bt || r.answers) seen.push_back(r);
            }
            CloseHandle(h);
        }
        if (list != INVALID_HANDLE_VALUE) pDestroyList(list);
    }
    std::lock_guard<std::mutex> l(g_mu);
    g_seen = seen;
    g_looked = true;
}

}  // namespace

void wiistatus_wanted() {
    const ULONGLONG now = GetTickCount64();
    // An idle page repaints only every 2 s, so "away" means well over that: 6 s without a frame of the page. Coming back
    // after that, the row says "looking" until a new look.
    if (now - g_wantedAt > 6000) g_looked = false;
    g_wantedAt = now;
    static std::once_flag started;
    std::call_once(started, [] {
        std::thread([] {
            ULONGLONG last = 0;
            for (;;) {
                const ULONGLONG t = GetTickCount64();
                // A look every 3 s while the page was drawn in the last 5 s, and at once when it comes back.
                if (t - g_wantedAt < 5000 && (!g_looked || t - last >= 3000)) {
                    Look();
                    last = GetTickCount64();
                }
                Sleep(200);
            }
        }).detach();
    });
}

std::vector<WiiRemoteSeen> wiistatus_get() {
    std::lock_guard<std::mutex> l(g_mu);
    return g_seen;
}

bool wiistatus_looked() { return g_looked; }
