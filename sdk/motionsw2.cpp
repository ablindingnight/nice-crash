// Host SDK: starting a Nintendo Switch 2 Pro Controller (USB 057E:2069) so it sends its input and motion reports.
// Over USB the controller is a HID device (interface 0) that reports nothing until it is told to start over its
// second, vendor interface (interface 1, two bulk pipes). Windows binds its own WinUSB driver to that interface from
// the controller's descriptors, so winusb.dll (loaded at run time) can talk to it: nothing to install.
//
// Written for Nice Crash from the protocol as documented by SDL's driver (src/joystick/hidapi/SDL_hidapi_switch2.c,
// zlib licence, code and logic contributed by Valve) and by Longshot's notes on Windows (git.magicbean.dev,
// MagicBeanDev/Longshot): command bytes, flash addresses and report offsets are facts of the controller, not their
// code. Report format 0x05 is the one Longshot runs on real hardware; SDL asks the Pro for 0x09 instead.
// Bluetooth is not handled (Windows cannot pair the controller as a normal pad).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>

#include "motionsw2.h"

namespace {

struct PipeInfo {
    int PipeType;  // 2 = bulk
    UCHAR PipeId;
    USHORT MaximumPacketSize;
    UCHAR Interval;
};
struct DevInfoData {
    DWORD cbSize;
    GUID ClassGuid;
    DWORD DevInst;
    ULONG_PTR Reserved;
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

typedef BOOL(WINAPI* WuInitFn)(HANDLE, PVOID*);
typedef BOOL(WINAPI* WuFreeFn)(PVOID);
typedef BOOL(WINAPI* WuQueryPipeFn)(PVOID, UCHAR, UCHAR, PipeInfo*);
typedef BOOL(WINAPI* WuXferFn)(PVOID, UCHAR, PUCHAR, ULONG, PULONG, LPOVERLAPPED);
typedef BOOL(WINAPI* WuPolicyFn)(PVOID, UCHAR, ULONG, ULONG, PVOID);
typedef BOOL(WINAPI* WuFlushFn)(PVOID, UCHAR);
typedef HANDLE(WINAPI* GetClassDevsFn)(const GUID*, PCWSTR, HWND, DWORD);
typedef BOOL(WINAPI* EnumInfoFn)(HANDLE, DWORD, DevInfoData*);
typedef BOOL(WINAPI* InstIdFn)(HANDLE, DevInfoData*, PWSTR, DWORD, PDWORD);
typedef HKEY(WINAPI* OpenDevKeyFn)(HANDLE, DevInfoData*, DWORD, DWORD, DWORD, REGSAM);
typedef BOOL(WINAPI* EnumIfFn)(HANDLE, PVOID, const GUID*, DWORD, DevIfData*);
typedef BOOL(WINAPI* IfDetailFn)(HANDLE, DevIfData*, DevIfDetailW*, DWORD, PDWORD, PVOID);
typedef BOOL(WINAPI* DestroyListFn)(HANDLE);
typedef LONG(WINAPI* RegQueryFn)(HKEY, LPCWSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
typedef LONG(WINAPI* RegCloseFn)(HKEY);

WuInitFn wuInit;
WuFreeFn wuFree;
WuQueryPipeFn wuQueryPipe;
WuXferFn wuWrite, wuRead;
WuPolicyFn wuPolicy;
WuFlushFn wuFlush;
GetClassDevsFn sdGetClassDevs;
EnumInfoFn sdEnumInfo;
InstIdFn sdInstId;
OpenDevKeyFn sdOpenDevKey;
EnumIfFn sdEnumIf;
IfDetailFn sdIfDetail;
DestroyListFn sdDestroy;
RegQueryFn regQuery;
RegCloseFn regClose;

bool Load() {
    static int ok = -1;
    if (ok >= 0) return ok;
    HMODULE w = LoadLibraryA("winusb.dll"), s = LoadLibraryA("setupapi.dll"), a = LoadLibraryA("advapi32.dll");
    if (w && s && a) {
        wuInit = (WuInitFn)GetProcAddress(w, "WinUsb_Initialize");
        wuFree = (WuFreeFn)GetProcAddress(w, "WinUsb_Free");
        wuQueryPipe = (WuQueryPipeFn)GetProcAddress(w, "WinUsb_QueryPipe");
        wuWrite = (WuXferFn)GetProcAddress(w, "WinUsb_WritePipe");
        wuRead = (WuXferFn)GetProcAddress(w, "WinUsb_ReadPipe");
        wuPolicy = (WuPolicyFn)GetProcAddress(w, "WinUsb_SetPipePolicy");
        wuFlush = (WuFlushFn)GetProcAddress(w, "WinUsb_FlushPipe");
        sdGetClassDevs = (GetClassDevsFn)GetProcAddress(s, "SetupDiGetClassDevsW");
        sdEnumInfo = (EnumInfoFn)GetProcAddress(s, "SetupDiEnumDeviceInfo");
        sdInstId = (InstIdFn)GetProcAddress(s, "SetupDiGetDeviceInstanceIdW");
        sdOpenDevKey = (OpenDevKeyFn)GetProcAddress(s, "SetupDiOpenDevRegKey");
        sdEnumIf = (EnumIfFn)GetProcAddress(s, "SetupDiEnumDeviceInterfaces");
        sdIfDetail = (IfDetailFn)GetProcAddress(s, "SetupDiGetDeviceInterfaceDetailW");
        sdDestroy = (DestroyListFn)GetProcAddress(s, "SetupDiDestroyDeviceInfoList");
        regQuery = (RegQueryFn)GetProcAddress(a, "RegQueryValueExW");
        regClose = (RegCloseFn)GetProcAddress(a, "RegCloseKey");
    }
    ok = wuInit && wuFree && wuQueryPipe && wuWrite && wuRead && wuPolicy && wuFlush && sdGetClassDevs && sdEnumInfo &&
         sdInstId && sdOpenDevKey && sdEnumIf && sdIfDetail && sdDestroy && regQuery && regClose;
    return ok;
}

bool Log() {
    static const bool on = getenv("NICECRASH_GYRO_LOG") != nullptr;
    return on;
}

// "{xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx}" -> GUID.
bool ParseGuid(const wchar_t* s, GUID* g) {
    unsigned long d1;
    unsigned d2, d3, b[8];
    if (swscanf(s, L"{%8lx-%4x-%4x-%2x%2x-%2x%2x%2x%2x%2x%2x}", &d1, &d2, &d3, &b[0], &b[1], &b[2], &b[3], &b[4], &b[5],
                &b[6], &b[7]) != 11)
        return false;
    g->Data1 = d1;
    g->Data2 = (USHORT)d2;
    g->Data3 = (USHORT)d3;
    for (int i = 0; i < 8; i++) g->Data4[i] = (UCHAR)b[i];
    return true;
}

// The device path of the controller's vendor interface (USB\VID_057E&PID_2069&MI_01), through the interface GUID
// WinUSB registered for it.
bool FindVendorPath(wchar_t* out, size_t cap) {
    HANDLE list = sdGetClassDevs(nullptr, L"USB", nullptr, 0x2 | 0x4 /* DIGCF_PRESENT | DIGCF_ALLCLASSES */);
    if (list == INVALID_HANDLE_VALUE) return false;
    GUID g{};
    bool haveGuid = false;
    for (DWORD i = 0; !haveGuid; i++) {
        DevInfoData d{};
        d.cbSize = sizeof d;
        if (!sdEnumInfo(list, i, &d)) break;
        wchar_t id[256];
        if (!sdInstId(list, &d, id, 256, nullptr)) continue;
        _wcsupr(id);
        if (!wcsstr(id, L"VID_057E&PID_2069&MI_01")) continue;
        HKEY k = sdOpenDevKey(list, &d, 1 /* DICS_FLAG_GLOBAL */, 0, 1 /* DIREG_DEV */, KEY_READ);
        if (k == INVALID_HANDLE_VALUE || !k) continue;
        wchar_t v[512];
        DWORD n = sizeof v - 4, type = 0;
        memset(v, 0, sizeof v);
        if (regQuery(k, L"DeviceInterfaceGUIDs", nullptr, &type, (LPBYTE)v, &n) == 0 ||
            (n = sizeof v - 4, regQuery(k, L"DeviceInterfaceGUID", nullptr, &type, (LPBYTE)v, &n) == 0))
            haveGuid = ParseGuid(v, &g);  // the first of a multi-string
        regClose(k);
    }
    sdDestroy(list);
    if (!haveGuid) {
        if (Log()) fprintf(stderr, "[sw2] no WinUSB interface found for 057E:2069 interface 1\n");
        return false;
    }
    list = sdGetClassDevs(&g, nullptr, nullptr, 0x2 | 0x10 /* DIGCF_PRESENT | DIGCF_DEVICEINTERFACE */);
    if (list == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    DevIfData d{};
    d.cbSize = sizeof d;
    if (sdEnumIf(list, nullptr, &g, 0, &d)) {
        DWORD need = 0;
        sdIfDetail(list, &d, nullptr, 0, &need, nullptr);
        if (need) {
            DevIfDetailW* det = (DevIfDetailW*)calloc(1, need);
            det->cbSize = sizeof(void*) == 8 ? 8 : sizeof(DWORD) + sizeof(WCHAR);  // 6 on x86, 8 on x64 (setupapi.h)
            if (sdIfDetail(list, &d, det, need, nullptr, nullptr) && wcslen(det->DevicePath) < cap) {
                wcscpy(out, det->DevicePath);
                found = true;
            }
            free(det);
        }
    }
    sdDestroy(list);
    return found;
}

struct Session {
    HANDLE file;
    PVOID usb;
    UCHAR in, out;
};

bool Send(Session* s, const unsigned char* cmd, ULONG n, unsigned char* reply, ULONG replyCap, ULONG* got) {
    ULONG done = 0;
    if (!wuWrite(s->usb, s->out, (PUCHAR)cmd, n, &done, nullptr) || done != n) return false;
    ULONG r = 0;
    wuRead(s->usb, s->in, reply, replyCap, &r, nullptr);  // a missing reply is not fatal (SDL ignores them)
    if (got) *got = r;
    return true;
}

}  // namespace

void* sw2_start(float gyroBiasRad[3]) {
    gyroBiasRad[0] = gyroBiasRad[1] = gyroBiasRad[2] = 0;
    if (!Load()) return nullptr;
    wchar_t path[512];
    if (!FindVendorPath(path, 512)) return nullptr;
    Session* s = new Session{};
    s->file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                          FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr);
    if (s->file == INVALID_HANDLE_VALUE || !wuInit(s->file, &s->usb)) {
        if (Log()) fprintf(stderr, "[sw2] could not open the vendor interface (error %lu)\n", GetLastError());
        if (s->file != INVALID_HANDLE_VALUE) CloseHandle(s->file);
        delete s;
        return nullptr;
    }
    for (UCHAR i = 0; i < 8; i++) {
        PipeInfo p{};
        if (!wuQueryPipe(s->usb, 0, i, &p)) break;
        if (p.PipeType != 2) continue;
        if (p.PipeId & 0x80) { if (!s->in) s->in = p.PipeId; }
        else if (!s->out) s->out = p.PipeId;
    }
    if (!s->in || !s->out) {
        if (Log()) fprintf(stderr, "[sw2] bulk pipes not found\n");
        sw2_stop(s);
        return nullptr;
    }
    ULONG tin = 100, tout = 1000;
    wuPolicy(s->usb, s->in, 0x03 /* PIPE_TRANSFER_TIMEOUT */, sizeof tin, &tin);
    wuPolicy(s->usb, s->out, 0x03, sizeof tout, &tout);
    wuFlush(s->usb, s->in);
    unsigned char reply[0x80];
    ULONG got = 0;
    // Gyro bias from the controller's flash (0x13040): three floats (radians per second) at block offset 4.
    {
        unsigned char rd[16] = {0x02, 0x91, 0x00, 0x01, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                0x40, 0x30, 0x01, 0x00};
        if (Send(s, rd, sizeof rd, reply, 0x50, &got) && got >= 0x10 + 16) {
            memcpy(gyroBiasRad, reply + 0x10 + 4, 12);
            for (int a = 0; a < 3; a++)
                if (!(gyroBiasRad[a] > -1.0f && gyroBiasRad[a] < 1.0f)) gyroBiasRad[a] = 0;  // not a sane bias
        }
    }
    // The start-up commands (byte 0 command, byte 1 0x91, byte 5 payload length after the 8-byte header).
    static const unsigned char c1[] = {0x07, 0x91, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00};
    static const unsigned char c2[] = {0x0c, 0x91, 0x00, 0x02, 0x00, 0x04, 0x00, 0x00, 0x27, 0x00, 0x00, 0x00};
    static const unsigned char c3[] = {0x11, 0x91, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00};
    static const unsigned char c4[] = {0x0a, 0x91, 0x00, 0x08, 0x00, 0x14, 0x00, 0x00, 0x01, 0xff, 0xff, 0xff, 0xff, 0xff,
                                       0xff, 0xff, 0xff, 0x35, 0x00, 0x46, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    static const unsigned char c5[] = {0x0c, 0x91, 0x00, 0x04, 0x00, 0x04, 0x00, 0x00, 0x27, 0x00, 0x00, 0x00};  // motion on
    static const unsigned char c6[] = {0x01, 0x91, 0x00, 0x0c, 0x00, 0x00, 0x00, 0x00};
    static const unsigned char c7[] = {0x01, 0x91, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00};
    static const unsigned char c8[] = {0x03, 0x91, 0x00, 0x0a, 0x00, 0x04, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00};  // report 0x05
    static const unsigned char c9[] = {0x03, 0x91, 0x00, 0x0d, 0x00, 0x08, 0x00, 0x00, 0x01, 0x00,
                                       0xff, 0xff, 0xff, 0xff, 0xff, 0xff};  // start the reports
    static const unsigned char c10[] = {0x09, 0x91, 0x00, 0x07, 0x00, 0x08, 0x00, 0x00, 0x01, 0x00,
                                        0x00, 0x00, 0x00, 0x00, 0x00, 0x00};  // player 1 light
    struct Cmd { const unsigned char* b; ULONG n; } cmds[] = {
        {c1, sizeof c1}, {c2, sizeof c2}, {c3, sizeof c3}, {c4, sizeof c4}, {c5, sizeof c5},
        {c6, sizeof c6}, {c7, sizeof c7}, {c8, sizeof c8}, {c9, sizeof c9}, {c10, sizeof c10}};
    int failed = 0;
    for (auto& c : cmds)
        if (!Send(s, c.b, c.n, reply, 0x40, nullptr)) failed++;
    if (Log())
        fprintf(stderr, "[sw2] started (%d of 10 commands failed), gyro bias %.4f %.4f %.4f\n", failed, gyroBiasRad[0],
                gyroBiasRad[1], gyroBiasRad[2]);
    if (failed > 2) {
        sw2_stop(s);
        return nullptr;
    }
    return s;
}

void sw2_stop(void* p) {
    Session* s = (Session*)p;
    if (!s) return;
    if (s->usb) wuFree(s->usb);
    if (s->file != INVALID_HANDLE_VALUE) CloseHandle(s->file);
    delete s;
}
