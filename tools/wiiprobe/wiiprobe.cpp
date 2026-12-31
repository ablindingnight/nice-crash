// wiiprobe: looks at real Wii Remotes before the game uses them (bring-up, and a player's "my remote does nothing").
// Changes nothing on Windows: it opens the remote's HID device, prints what Windows says about it, and shows the
// reports. Only with --talk does it send the remote anything (the same requests the game sends: status, the
// calibration read, LED 1, reporting mode 0x31), never a Windows setting.
//
//   wiiprobe                list every HID device with Nintendo's vendor id (057E): path, ids, name, report sizes
//   wiiprobe --listen [s]   also read each remote for s seconds (default 10) without writing: a paired remote sends
//                           a report when a button changes (report 0x30)
//   wiiprobe --talk [s]     the game's start-up, then s seconds (default 20) of decoded readings, 4 a second: buttons,
//                           acc as the game gets it, the game's steering (-2 x acc.z) and lean; and which write way
//                           worked (WriteFile or HidD_SetOutputReport), the battery and the calibration
//   --raw                   with --listen or --talk: every report in hex
//   --log <file>            with --talk: a NICECRASH_WIIMOTE_LOG file, for NICECRASH_WIIMOTE_REPLAY
//
// Build from the port root (either target):
//   zig c++ -target x86_64-windows-gnu -std=c++17 -O2 -I lib tools/wiiprobe/wiiprobe.cpp -o build/wiiprobe.exe
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "wiiproto.h"

using namespace wiiproto;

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
typedef BOOLEAN(WINAPI* GetStringFn)(HANDLE, PVOID, ULONG);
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
GetStringFn pGetProduct, pGetMaker;
GetPreparsedFn pGetPreparsed;
FreePreparsedFn pFreePreparsed;
GetCapsFn pGetCaps;
SetOutputFn pSetOutput;
GetClassDevsFn pGetClassDevs;
EnumIfFn pEnumIf;
IfDetailFn pIfDetail;
DestroyListFn pDestroyList;

bool LoadApis() {
    HMODULE h = LoadLibraryA("hid.dll"), s = LoadLibraryA("setupapi.dll");
    if (!h || !s) return false;
    pGetHidGuid = (GetHidGuidFn)GetProcAddress(h, "HidD_GetHidGuid");
    pGetAttributes = (GetAttributesFn)GetProcAddress(h, "HidD_GetAttributes");
    pGetProduct = (GetStringFn)GetProcAddress(h, "HidD_GetProductString");
    pGetMaker = (GetStringFn)GetProcAddress(h, "HidD_GetManufacturerString");
    pGetPreparsed = (GetPreparsedFn)GetProcAddress(h, "HidD_GetPreparsedData");
    pFreePreparsed = (FreePreparsedFn)GetProcAddress(h, "HidD_FreePreparsedData");
    pGetCaps = (GetCapsFn)GetProcAddress(h, "HidP_GetCaps");
    pSetOutput = (SetOutputFn)GetProcAddress(h, "HidD_SetOutputReport");
    pGetClassDevs = (GetClassDevsFn)GetProcAddress(s, "SetupDiGetClassDevsW");
    pEnumIf = (EnumIfFn)GetProcAddress(s, "SetupDiEnumDeviceInterfaces");
    pIfDetail = (IfDetailFn)GetProcAddress(s, "SetupDiGetDeviceInterfaceDetailW");
    pDestroyList = (DestroyListFn)GetProcAddress(s, "SetupDiDestroyDeviceInfoList");
    return pGetHidGuid && pGetAttributes && pGetClassDevs && pEnumIf && pIfDetail && pDestroyList;
}

struct Found {
    std::wstring path;
    USHORT vid = 0, pid = 0;
    std::wstring product, maker;
    USHORT inLen = 0, outLen = 0;
    bool opened = false, rw = false;
};

std::vector<Found> List() {
    std::vector<Found> out;
    GUID g;
    pGetHidGuid(&g);
    HANDLE list = pGetClassDevs(&g, nullptr, nullptr, 0x12);
    if (list == INVALID_HANDLE_VALUE) return out;
    for (DWORD i = 0;; i++) {
        DevIfData di{};
        di.cbSize = sizeof di;
        if (!pEnumIf(list, nullptr, &g, i, &di)) break;
        DWORD need = 0;
        pIfDetail(list, &di, nullptr, 0, &need, nullptr);
        if (!need) continue;
        DevIfDetailW* det = (DevIfDetailW*)calloc(1, need);
        if (!det) break;
        det->cbSize = sizeof(void*) == 8 ? 8 : sizeof(DWORD) + sizeof(WCHAR);
        if (pIfDetail(list, &di, det, need, nullptr, nullptr)) {
            std::wstring p = det->DevicePath, low = p;
            for (auto& c : low) c = (wchar_t)towlower(c);
            if (low.find(L"057e") != std::wstring::npos) {
                Found f;
                f.path = p;
                // Access 0 is enough for the attributes and strings: nothing is opened for reading or writing yet.
                HANDLE h = CreateFileW(p.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
                if (h != INVALID_HANDLE_VALUE) {
                    f.opened = true;
                    HiddAttributes a{};
                    a.Size = sizeof a;
                    if (pGetAttributes(h, &a)) f.vid = a.VendorID, f.pid = a.ProductID;
                    wchar_t s[128] = {};
                    if (pGetProduct && pGetProduct(h, s, sizeof s)) f.product = s;
                    wchar_t m[128] = {};
                    if (pGetMaker && pGetMaker(h, m, sizeof m)) f.maker = m;
                    PVOID pp = nullptr;
                    if (pGetPreparsed && pGetCaps && pFreePreparsed && pGetPreparsed(h, &pp)) {
                        HidpCaps c{};
                        if (pGetCaps(pp, &c) == 0x110000) f.inLen = c.InputReportByteLength, f.outLen = c.OutputReportByteLength;
                        pFreePreparsed(pp);
                    }
                    CloseHandle(h);
                }
                out.push_back(f);
            }
        }
        free(det);
    }
    pDestroyList(list);
    return out;
}

void Hex(const char* dir, DWORD ms, const uint8_t* b, int n) {
    printf("  %6lu ms %s", (unsigned long)ms, dir);
    for (int i = 0; i < n; i++) printf(" %02x", b[i]);
    printf("\n");
}

struct Io {
    HANDLE h;
    HANDLE rev, wev;
    USHORT inLen, outLen;
    bool viaSet = false;
    bool noSet = false;  // a Wii Remote Plus over Bluetooth: HidD_SetOutputReport would switch it off
};

int Read(Io& io, uint8_t* buf, int cap, DWORD wait) {
    OVERLAPPED ov{};
    ov.hEvent = io.rev;
    ResetEvent(io.rev);
    DWORD got = 0;
    if (!ReadFile(io.h, buf, cap, &got, &ov)) {
        if (GetLastError() != ERROR_IO_PENDING) return -1;
        if (WaitForSingleObject(io.rev, wait) != WAIT_OBJECT_0) {
            CancelIo(io.h);
            if (!GetOverlappedResult(io.h, &ov, &got, TRUE)) return GetLastError() == ERROR_OPERATION_ABORTED ? 0 : -1;
        } else if (!GetOverlappedResult(io.h, &ov, &got, FALSE)) {
            return -1;
        }
    }
    return (int)got;
}

// Like the game (sdk/wiimote.cpp): WriteFile padded to the output length; on the first write, HidD_SetOutputReport
// if WriteFile fails. Prints the error codes, which is what a bring-up needs.
bool Write(Io& io, const Report& r, bool first, bool raw, DWORD t0, FILE* log) {
    uint8_t buf[64] = {};
    int n = io.outLen >= r.len && io.outLen <= (int)sizeof buf ? io.outLen : r.len;
    memcpy(buf, r.b, r.len);
    if (raw) Hex("out", GetTickCount() - t0, r.b, r.len);
    if (log) {
        fprintf(log, "%lu out", (unsigned long)(GetTickCount() - t0));
        for (int i = 0; i < r.len; i++) fprintf(log, " %02x", r.b[i]);
        fputc('\n', log);
    }
    if (!io.viaSet) {
        OVERLAPPED ov{};
        ov.hEvent = io.wev;
        ResetEvent(io.wev);
        DWORD put = 0;
        bool ok = WriteFile(io.h, buf, n, &put, &ov) != 0;
        if (!ok && GetLastError() == ERROR_IO_PENDING) {
            if (WaitForSingleObject(io.wev, 500) != WAIT_OBJECT_0) CancelIo(io.h);
            ok = GetOverlappedResult(io.h, &ov, &put, TRUE) && put > 0;
        }
        if (ok) return true;
        DWORD e = GetLastError();
        if (!first) {
            printf("  WriteFile failed: error %lu\n", (unsigned long)e);
            return false;
        }
        const char* why = e == ERROR_GEN_FAILURE ? ": an empty DolphinBar slot, or a remote that isn't there" :
                          e == ERROR_OPERATION_ABORTED ? ": a remote Windows still lists but that is off" : "";
        if (io.noSet) {  // the control channel switches a Wii Remote Plus off on the Microsoft stack
            printf("  WriteFile failed (error %lu%s); not trying HidD_SetOutputReport on a Wii Remote Plus\n", (unsigned long)e, why);
            return false;
        }
        printf("  WriteFile failed (error %lu%s); trying HidD_SetOutputReport\n", (unsigned long)e, why);
        if (pSetOutput && pSetOutput(io.h, buf, n)) {
            io.viaSet = true;
            printf("  HidD_SetOutputReport worked: this remote takes output reports that way\n");
            return true;
        }
        printf("  HidD_SetOutputReport failed too: error %lu\n", (unsigned long)GetLastError());
        return false;
    }
    if (pSetOutput && pSetOutput(io.h, buf, n)) return true;
    printf("  HidD_SetOutputReport failed: error %lu\n", (unsigned long)GetLastError());
    return false;
}

void Session(const Found& f, bool talk, int secs, bool raw, const char* logPath) {
    printf("\n== %ls\n", f.product.empty() ? L"(no name)" : f.product.c_str());
    HANDLE h = CreateFileW(f.path.c_str(), GENERIC_READ | (talk ? GENERIC_WRITE : 0), FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        printf("  can't open it (error %lu)\n", (unsigned long)GetLastError());
        return;
    }
    Io io{h, CreateEventW(nullptr, TRUE, FALSE, nullptr), CreateEventW(nullptr, TRUE, FALSE, nullptr), f.inLen ? f.inLen : (USHORT)22,
          f.outLen ? f.outLen : (USHORT)22};
    {
        std::wstring lp = f.path;
        for (auto& c : lp) c = (wchar_t)towlower(c);
        const bool bt = lp.find(L"00001124-0000-1000-8000-00805f9b34fb") != std::wstring::npos || lp.find(L"&0002057e") != std::wstring::npos;
        io.noSet = f.pid == wiiproto::kRemotePlus && bt;
    }
    FILE* log = talk && logPath ? fopen(logPath, "w") : nullptr;
    DWORD t0 = GetTickCount(), lastShow = 0;
    Remote proto;
    bool first = true, writesOk = true;
    if (talk) {
        proto.Start(0, t0);
        printf("  sending: status request, LED 1, calibration read (0x16, 10 bytes), mode 0x31 continuous\n");
    } else {
        printf("  listening only (nothing is sent): press buttons on the remote\n");
    }
    unsigned reports = 0, byId[256] = {};
    uint8_t buf[256];
    while (GetTickCount() - t0 < (DWORD)secs * 1000) {
        DWORD now = GetTickCount();
        if (talk) {
            proto.Tick(now);
            while (proto.Pending() && writesOk) {
                writesOk = Write(io, proto.Pop(), first, raw, t0, log);
                first = false;
            }
            if (!writesOk) {
                printf("  stopping: writes fail\n");
                break;
            }
        }
        int n = Read(io, buf, io.inLen <= sizeof buf ? io.inLen : sizeof buf, 100);
        if (n < 0) {
            printf("  read failed (error %lu): the remote went away\n", (unsigned long)GetLastError());
            break;
        }
        if (n == 0) continue;
        reports++;
        byId[buf[0]]++;
        if (raw) Hex("in ", now - t0, buf, n);
        if (log) {
            fprintf(log, "%lu in", (unsigned long)(now - t0));
            for (int i = 0; i < n; i++) fprintf(log, " %02x", buf[i]);
            fputc('\n', log);
        }
        proto.Feed(buf, n, now);
        if (!talk && !raw && HasButtons(buf[0])) printf("  %6lu ms report %02x buttons %04x\n", (unsigned long)(now - t0), buf[0], Buttons(buf));
        if (talk && now - lastShow >= 250 && proto.haveAcc) {
            lastShow = now;
            float steer = -2.0f * proto.acc[2];
            steer = steer < -1 ? -1 : steer > 1 ? 1 : steer;
            float ang = -(float)atan2(proto.acc[0], -proto.acc[1]);
            float lean = -8.0f * ang / 3.14159265f / 6.0f;
            lean = lean < -1 ? -1 : lean > 1 ? 1 : lean;
            printf("  %6lu ms buttons %04x acc %+.2f %+.2f %+.2f  steer %+.2f (right +)  lean %+.2f (back +)\n", (unsigned long)(now - t0),
                   proto.buttons, proto.acc[0], proto.acc[1], proto.acc[2], steer, lean);
        }
    }
    printf("  %u reports in %d s:", reports, secs);
    for (int i = 0; i < 256; i++)
        if (byId[i]) printf(" %02x x%u", i, byId[i]);
    printf("\n");
    if (talk) {
        printf("  status reply: %s; battery level %u%s; extension %s\n", proto.statusSeen ? "yes" : "NO", proto.battery,
               proto.lowBattery ? " (LOW)" : "", proto.extension ? "plugged in" : "none");
        printf("  calibration: %s, 0 g %d %d %d, 1 g %d %d %d\n",
               proto.calibFromRemote ? "read from the remote" : proto.calibDone ? "DEFAULTS (both blocks bad or unreadable)" : "no reply",
               proto.calib.zero[0], proto.calib.zero[1], proto.calib.zero[2], proto.calib.one[0], proto.calib.one[1], proto.calib.one[2]);
        printf("  data reports: %u (%.0f a second), wrong kind %u, error acks %u; writes by %s\n", proto.dataReports,
               proto.dataReports / (double)secs, proto.wrongMode, proto.ackErrors, io.viaSet ? "HidD_SetOutputReport" : "WriteFile");
    }
    if (log) fclose(log);
    CloseHandle(h);
}

}  // namespace

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    bool listen = false, talk = false, raw = false;
    int secs = 0;
    const char* logPath = nullptr;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--listen")) listen = true;
        else if (!strcmp(argv[i], "--talk")) talk = true;
        else if (!strcmp(argv[i], "--raw")) raw = true;
        else if (!strcmp(argv[i], "--log") && i + 1 < argc) logPath = argv[++i];
        else if (atoi(argv[i]) > 0) secs = atoi(argv[i]);
        else {
            printf("usage: wiiprobe [--listen [s] | --talk [s]] [--raw] [--log file]\n");
            return 2;
        }
    }
    if (!secs) secs = talk ? 20 : 10;
    if (!LoadApis()) {
        printf("hid.dll / setupapi.dll not available\n");
        return 1;
    }
    std::vector<Found> all = List();
    printf("%u HID device(s) with Nintendo's vendor id 057E\n", (unsigned)all.size());
    int remotes = 0;
    for (const Found& f : all) {
        std::wstring low = f.path;
        for (auto& c : low) c = (wchar_t)towlower(c);
        const bool bt = low.find(L"00001124-0000-1000-8000-00805f9b34fb") != std::wstring::npos || low.find(L"&0002057e") != std::wstring::npos;
        printf("- %04X:%04X %s  \"%ls\" (%ls)  reports in %u, out %u bytes  %s\n    %ls\n", f.vid, f.pid,
               f.pid == kRemote ? "RVL-CNT-01 (original)" : f.pid == kRemotePlus ? "RVL-CNT-01-TR (Wii Remote Plus)" : "not a remote",
               f.product.c_str(), f.maker.c_str(), f.inLen, f.outLen, bt ? "Bluetooth" : "USB (a DolphinBar slot?)", f.path.c_str());
        if (IsRemote(f.vid, f.pid)) remotes++;
    }
    if (!remotes) printf("No Wii Remote is paired or plugged in (pair it in Windows' Bluetooth settings first).\n");
    if (!listen && !talk) return 0;
    for (const Found& f : all)
        if (IsRemote(f.vid, f.pid)) Session(f, talk, secs, raw, logPath);
    return 0;
}
