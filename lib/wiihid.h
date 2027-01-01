// Windows' HID calls for Wii Remotes, shared by the game (sdk/wiimote.cpp), the launcher's status row
// (host/src/launcher/wiistatus.cpp) and tools/wiiprobe: hid.dll and setupapi.dll loaded at run time (nothing to
// install), the list of Nintendo's HID devices, and the three ways of sending a remote an output report.
//
// Sending: the sources disagree on how many bytes a write should carry, and nobody has tried this PC's Bluetooth
// adapter (handoff/PORT_WIIMOTE.md sections 8 and 11). Dolphin writes the report's own size; Wiimote-HIDAPI's notes
// say the report's own size works on Windows 8.1 and 10 with Microsoft's stack and the longest size doesn't; hidapi
// (and so SDL and Steam) pads to the longest size. So the callers go down a ladder, decided by whether the remote
// answers (not by whether the call returns): WriteFile with the report's own size, WriteFile padded to the size
// Windows gives, then HidD_SetOutputReport. That last one goes by the control channel, which switches a Wii Remote
// Plus (0330) off on Microsoft's stack (WiiBrew; jloehr/Wiimote-HIDAPI), so it is never used on a 0330.
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <string>
#include <vector>

#include "wiiproto.h"

namespace wiihid {

struct Attributes {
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
struct Caps {
    USHORT Usage, UsagePage, InputReportByteLength, OutputReportByteLength, FeatureReportByteLength, Reserved[17];
    USHORT NumberCaps[10];
};

struct Api {
    void(WINAPI* GetHidGuid)(GUID*) = nullptr;
    BOOLEAN(WINAPI* GetAttributes)(HANDLE, Attributes*) = nullptr;
    BOOLEAN(WINAPI* GetProduct)(HANDLE, PVOID, ULONG) = nullptr;
    BOOLEAN(WINAPI* GetMaker)(HANDLE, PVOID, ULONG) = nullptr;
    BOOLEAN(WINAPI* GetSerial)(HANDLE, PVOID, ULONG) = nullptr;
    BOOLEAN(WINAPI* GetPreparsed)(HANDLE, PVOID*) = nullptr;
    BOOLEAN(WINAPI* FreePreparsed)(PVOID) = nullptr;
    LONG(WINAPI* GetCaps)(PVOID, Caps*) = nullptr;
    BOOLEAN(WINAPI* SetOutput)(HANDLE, PVOID, ULONG) = nullptr;
    HANDLE(WINAPI* GetClassDevs)(const GUID*, PCWSTR, HWND, DWORD) = nullptr;
    BOOL(WINAPI* EnumIf)(HANDLE, PVOID, const GUID*, DWORD, DevIfData*) = nullptr;
    BOOL(WINAPI* IfDetail)(HANDLE, DevIfData*, DevIfDetailW*, DWORD, PDWORD, PVOID) = nullptr;
    BOOL(WINAPI* DestroyList)(HANDLE) = nullptr;
    bool ok = false;
};

template <class F>
inline void Get(HMODULE m, const char* name, F* f) {
    *f = (F)(void*)GetProcAddress(m, name);
}

// Wine (Batocera, Linux): a remote there belongs to the system, which may use it for its own menus, so nothing is
// opened unless the player asks with NICECRASH_WIIMOTE_WINE=1. Hid() is then "not available".
inline bool UnderWine() {
    HMODULE nt = GetModuleHandleA("ntdll.dll");
    return nt && GetProcAddress(nt, "wine_get_version");
}
inline bool WineSkips() {
    const char* e = getenv("NICECRASH_WIIMOTE_WINE");
    return UnderWine() && !(e && !strcmp(e, "1"));  // exactly 1 (a reviewer found: "10" counted)
}

inline const Api& Hid() {
    static const Api api = [] {
        Api a;
        if (WineSkips()) return a;
        HMODULE h = LoadLibraryA("hid.dll"), s = LoadLibraryA("setupapi.dll");
        if (!h || !s) return a;
        Get(h, "HidD_GetHidGuid", &a.GetHidGuid);
        Get(h, "HidD_GetAttributes", &a.GetAttributes);
        Get(h, "HidD_GetProductString", &a.GetProduct);
        Get(h, "HidD_GetManufacturerString", &a.GetMaker);
        Get(h, "HidD_GetSerialNumberString", &a.GetSerial);
        Get(h, "HidD_GetPreparsedData", &a.GetPreparsed);
        Get(h, "HidD_FreePreparsedData", &a.FreePreparsed);
        Get(h, "HidP_GetCaps", &a.GetCaps);
        Get(h, "HidD_SetOutputReport", &a.SetOutput);
        Get(s, "SetupDiGetClassDevsW", &a.GetClassDevs);
        Get(s, "SetupDiEnumDeviceInterfaces", &a.EnumIf);
        Get(s, "SetupDiGetDeviceInterfaceDetailW", &a.IfDetail);
        Get(s, "SetupDiDestroyDeviceInfoList", &a.DestroyList);
        a.ok = a.GetHidGuid && a.GetAttributes && a.GetClassDevs && a.EnumIf && a.IfDetail && a.DestroyList;
        return a;
    }();
    return api;
}

inline std::wstring Lower(std::wstring s) {
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}
// A path names Nintendo's vendor id: USB (a DolphinBar slot) "vid_057e", Bluetooth "vid&0002057e" (and "vid&0001057e",
// the other form a Bluetooth vendor id can take). Only these are opened, so no other device on the PC is touched.
// Of those, only a Wii Remote's product ids (0306, 0330: a Balance Board is also 0306 and is turned away after
// opening) where the path names one ("pid&0306" over Bluetooth, "pid_0306" over USB): Switch pads (2006, 2007, 2009)
// and other Nintendo devices are never opened.
inline bool IsNintendoPath(const std::wstring& low) {
    if (low.find(L"vid_057e") == std::wstring::npos && low.find(L"vid&0002057e") == std::wstring::npos &&
        low.find(L"vid&0001057e") == std::wstring::npos)
        return false;
    size_t p = low.find(L"pid&");
    if (p == std::wstring::npos) p = low.find(L"pid_");
    if (p == std::wstring::npos || p + 8 > low.size()) return true;  // no product id in the path: the attributes decide
    const std::wstring pid = low.substr(p + 4, 4);
    return pid == L"0306" || pid == L"0330";
}
// Bluetooth HID paths name the Bluetooth HID service ({00001124-...}); a DolphinBar's slots are USB devices.
inline bool IsBluetoothPath(const std::wstring& low) {
    return low.find(L"00001124-0000-1000-8000-00805f9b34fb") != std::wstring::npos || low.find(L"bthenum") != std::wstring::npos ||
           low.find(L"vid&0002057e") != std::wstring::npos || low.find(L"vid&0001057e") != std::wstring::npos;
}

// Every HID device path Windows lists now (all of them: callers pick).
inline std::vector<std::wstring> ListPaths() {
    std::vector<std::wstring> out;
    const Api& a = Hid();
    if (!a.ok) return out;
    GUID g;
    a.GetHidGuid(&g);
    HANDLE list = a.GetClassDevs(&g, nullptr, nullptr, 0x12 /* DIGCF_PRESENT | DIGCF_DEVICEINTERFACE */);
    if (list == INVALID_HANDLE_VALUE) return out;
    for (DWORD k = 0;; k++) {
        DevIfData di{};
        di.cbSize = sizeof di;
        if (!a.EnumIf(list, nullptr, &g, k, &di)) break;
        DWORD need = 0;
        a.IfDetail(list, &di, nullptr, 0, &need, nullptr);
        if (!need) continue;
        DevIfDetailW* det = (DevIfDetailW*)calloc(1, need);
        if (!det) break;
        det->cbSize = sizeof(void*) == 8 ? 8 : sizeof(DWORD) + sizeof(WCHAR);
        if (a.IfDetail(list, &di, det, need, nullptr, nullptr)) out.push_back(det->DevicePath);
        free(det);
    }
    a.DestroyList(list);
    return out;
}

// The bus-reported description of a HID interface's parent device: "Mayflash Wiimote PC Adapter" for every DolphinBar
// slot, whatever remote is in it (Dolphin's test; a -TR or Plus also shows as 0306 there). "" when Windows has none or
// cfgmgr32 is missing. The device node's own description is the fallback.
inline std::wstring ParentBusDesc(const std::wstring& path) {
    struct Key {
        GUID fmtid;
        ULONG pid;
    };
    typedef DWORD(WINAPI * IfProp)(LPCWSTR, const Key*, ULONG*, PBYTE, PULONG, ULONG);
    typedef DWORD(WINAPI * Locate)(DWORD*, LPCWSTR, ULONG);
    typedef DWORD(WINAPI * Parent)(DWORD*, DWORD, ULONG);
    typedef DWORD(WINAPI * NodeProp)(DWORD, const Key*, ULONG*, PBYTE, PULONG, ULONG);
    static HMODULE m = LoadLibraryA("cfgmgr32.dll");
    if (!m) return L"";
    static IfProp ifProp = (IfProp)(void*)GetProcAddress(m, "CM_Get_Device_Interface_PropertyW");
    static Locate locate = (Locate)(void*)GetProcAddress(m, "CM_Locate_DevNodeW");
    static Parent parent = (Parent)(void*)GetProcAddress(m, "CM_Get_Parent");
    static NodeProp nodeProp = (NodeProp)(void*)GetProcAddress(m, "CM_Get_DevNode_PropertyW");
    if (!ifProp || !locate || !parent || !nodeProp) return L"";
    static const Key kInstanceId = {{0x78c34fc8, 0x104a, 0x4aca, {0x9e, 0xa4, 0x52, 0x4d, 0x52, 0x99, 0x6e, 0x57}}, 256};
    static const Key kBusDesc = {{0x540b947e, 0x8b40, 0x45bc, {0xa8, 0xa2, 0x6a, 0x0b, 0x89, 0x4c, 0xbd, 0xa2}}, 4};
    wchar_t id[512] = {};
    ULONG type = 0, size = sizeof id - sizeof(wchar_t);
    if (ifProp(path.c_str(), &kInstanceId, &type, (PBYTE)id, &size, 0) != 0) return L"";
    DWORD node = 0, up = 0;
    if (locate(&node, id, 0) != 0) return L"";
    wchar_t desc[256] = {};
    size = sizeof desc - sizeof(wchar_t);
    if (parent(&up, node, 0) == 0 && nodeProp(up, &kBusDesc, &type, (PBYTE)desc, &size, 0) == 0 && desc[0]) return desc;
    size = sizeof desc - sizeof(wchar_t);
    desc[0] = 0;
    if (nodeProp(node, &kBusDesc, &type, (PBYTE)desc, &size, 0) == 0) return desc;
    return L"";
}
inline bool IsDolphinBarDesc(const std::wstring& desc) {
    const std::wstring low = Lower(desc);
    return low.find(L"mayflash") != std::wstring::npos || low.find(L"dolphinbar") != std::wstring::npos;
}
// A DolphinBar in mode 3 is a plain USB gamepad, 0079:1803: ids other cheap pads share too, so the name decides
// (IsDolphinBarDesc of its parent's description or its own product name). Opened with no read or write access, only
// to read the name: the pad is left to the pad code.
inline bool IsMode3Path(const std::wstring& low) { return low.find(L"vid_0079&pid_1803") != std::wstring::npos; }
inline std::wstring ProductName(const std::wstring& path) {
    const Api& a = Hid();
    if (!a.GetProduct) return L"";
    HANDLE h = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return L"";
    wchar_t s[128] = {};
    const bool ok = a.GetProduct(h, s, sizeof s - sizeof(wchar_t));
    CloseHandle(h);
    return ok ? s : L"";
}
inline bool IsBarInMode3(const std::wstring& path) {
    return IsDolphinBarDesc(ParentBusDesc(path)) || IsDolphinBarDesc(ProductName(path));
}

// Other Nintendo devices with a remote's ids: a Wii Balance Board is 057E:0306 ("Nintendo RVL-WBC-01") and a Wii U
// Pro Controller 057E:0330 ("Nintendo RVL-CNT-01-UC"). Told apart by the name Windows gives (true: skip it).
inline bool NotARemote(HANDLE h, std::wstring* name = nullptr) {
    const Api& a = Hid();
    wchar_t s[128] = {};
    if (!a.GetProduct || !a.GetProduct(h, s, sizeof s)) return false;
    if (name) *name = s;
    const std::wstring low = Lower(s);
    return low.find(L"wbc") != std::wstring::npos || (low.size() >= 3 && low.compare(low.size() - 3, 3, L"-uc") == 0);
}

// A write error that means the remote is gone: one is enough (as Dolphin and WiiCompiled do). 995 is what Windows 11
// gives the first write to a remote that has gone while it is still listed; WriteWay reports its own time limit as
// ERROR_TIMEOUT instead, so a passing stall doesn't drop a remote mid-race.
inline bool GoneError(DWORD e) { return e == ERROR_OPERATION_ABORTED || e == ERROR_DEVICE_NOT_CONNECTED; }

// What an error code has meant for Wii Remotes (other projects' notes).
inline const char* ErrMeaning(DWORD e) {
    switch (e) {
        case ERROR_OPERATION_ABORTED: return "the remote has gone (Windows 11 still lists it)";
        case ERROR_GEN_FAILURE: return "an empty DolphinBar slot, or a remote that isn't there";
        case ERROR_INVALID_USER_BUFFER: return "Windows refused that write size";
        case ERROR_INVALID_PARAMETER: return "a buffer the wrong size for that call";
        case ERROR_DEVICE_NOT_CONNECTED: return "the remote has gone";
        case ERROR_HANDLE_EOF: return "the remote has gone";
        case ERROR_TIMEOUT: return "no answer within the write's time limit";
        case ERROR_NOT_SUPPORTED: return "never used on this remote";
        default: return "";
    }
}

// The report sizes Windows gives for an open device (0 when it doesn't say).
inline void ReportSizes(HANDLE h, USHORT* in, USHORT* out) {
    const Api& a = Hid();
    *in = *out = 0;
    PVOID pp = nullptr;
    if (a.GetPreparsed && a.GetCaps && a.FreePreparsed && a.GetPreparsed(h, &pp)) {
        Caps c{};
        if (a.GetCaps(pp, &c) == 0x110000 /* HIDP_STATUS_SUCCESS */) *in = c.InputReportByteLength, *out = c.OutputReportByteLength;
        a.FreePreparsed(pp);
    }
}

// ---- Sending ----
enum Way { EXACT, PADDED, SET, kWays };
inline const char* WayWord(int w) { return w == EXACT ? "exact" : w == PADDED ? "padded" : "set"; }
inline const char* WayName(int w) {
    return w == EXACT ? "WriteFile, the report's own size" : w == PADDED ? "WriteFile, padded to Windows' size" : "HidD_SetOutputReport";
}
// "exact", "padded" or "set" (NICECRASH_WIIMOTE_WRITE, wiiprobe --write); -1 for anything else.
inline int ParseWay(const char* s) {
    if (!s || !*s) return -1;
    for (int w = 0; w < kWays; w++)
        if (!_stricmp(s, WayWord(w))) return w;
    return -1;
}
// Whether a way may be used on this remote: never HidD_SetOutputReport on a 0330 (it switches it off).
inline bool WayAllowed(int w, bool plus) { return w >= 0 && w < kWays && !(w == SET && plus); }

// One output report, one way. `ev` is a manual-reset event for the overlapped WriteFile (the handle must be opened
// with FILE_FLAG_OVERLAPPED); a WriteFile still pending after `waitMs` is cancelled. False with *err set when it
// didn't go through. HidD_SetOutputReport has no time limit of its own (callers use it sparingly).
inline bool WriteWay(HANDLE h, HANDLE ev, const wiiproto::Report& r, USHORT outLen, int way, bool plus, DWORD* err, DWORD waitMs = 500) {
    *err = 0;
    if (!WayAllowed(way, plus)) {
        *err = ERROR_NOT_SUPPORTED;
        return false;
    }
    uint8_t buf[64] = {};
    memcpy(buf, r.b, r.len);
    const DWORD padded = outLen >= r.len && outLen <= sizeof buf ? outLen : (DWORD)r.len;
    if (way == SET) {
        const Api& a = Hid();
        if (!a.SetOutput) {
            *err = ERROR_PROC_NOT_FOUND;
            return false;
        }
        if (a.SetOutput(h, buf, padded)) return true;  // it takes the full output report
        *err = GetLastError();
        return false;
    }
    const DWORD n = way == EXACT ? (DWORD)r.len : padded;
    OVERLAPPED ov{};
    ov.hEvent = ev;
    ResetEvent(ev);
    DWORD put = 0;
    if (WriteFile(h, buf, n, &put, &ov)) return true;
    DWORD e = GetLastError();
    if (e != ERROR_IO_PENDING) {
        *err = e;
        return false;
    }
    const bool late = WaitForSingleObject(ev, waitMs) != WAIT_OBJECT_0;
    if (late) CancelIo(h);
    if (GetOverlappedResult(h, &ov, &put, TRUE)) {
        if (put > 0) return true;
        *err = ERROR_WRITE_FAULT;
        return false;
    }
    *err = GetLastError();
    if (late && *err == ERROR_OPERATION_ABORTED) *err = ERROR_TIMEOUT;  // our own time limit, not Windows saying "gone"
    return false;
}

// A high-resolution clock in milliseconds since the first call (log times).
inline double NowMs() {
    static LARGE_INTEGER f, t0;
    static const bool init = (QueryPerformanceFrequency(&f), QueryPerformanceCounter(&t0), true);
    (void)init;
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)(t.QuadPart - t0.QuadPart) * 1000.0 / (double)f.QuadPart;
}

}  // namespace wiihid
