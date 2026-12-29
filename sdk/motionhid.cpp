// Host SDK: the motion sensor of a PlayStation 4 pad (DualShock 4, USB or Bluetooth) or a Switch 2 Pro Controller
// (USB; started by sdk/motionsw2.cpp), read straight from their HID reports with Windows' own hid.dll and setupapi.dll, loaded at run time. Nothing to install; Steam or DS4Windows
// may be open at the same time (the device is opened shared). A PS4 pad's buttons and sticks come through XInput or
// DirectInput (sdk/input.cpp) on USB, but from here on Bluetooth (see Reader); the Switch 2 Pro's always come from here. See motion.h for the frame and what it is used for.
//
// DualShock 4 report (USB id 0x01; Bluetooth id 0x11 carries the same data 2 bytes later):
//   byte 6: L1 R1 L2 R2 Share Options L3 R3 (bits 0-7)
//   bytes 13-18: gyro x, y, z (int16, ~16.4 per degree/s); bytes 19-24: accelerometer x, y, z (int16, ~8192 per g).
// Signs differ between pads and connection kinds, so they are learnt while the pad is used: gravity's sign from the
// first steady reading, each gyro axis from how it agrees with the change in gravity (motion.cpp trusts gravity
// until a sign is known).
// NICECRASH_GYRO_LOG=1: print the raw readings once a second (to stderr), for bring-up with a new pad.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#include "motion.h"
#include "motionsw2.h"
#include "settings.h"

namespace {

// hid.dll / setupapi.dll, loaded on first use.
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
typedef void(WINAPI* GetHidGuidFn)(GUID*);
typedef BOOLEAN(WINAPI* GetAttributesFn)(HANDLE, HiddAttributes*);
typedef BOOLEAN(WINAPI* GetFeatureFn)(HANDLE, PVOID, ULONG);
typedef BOOLEAN(WINAPI* GetPreparsedFn)(HANDLE, PVOID*);
typedef BOOLEAN(WINAPI* FreePreparsedFn)(PVOID);
struct HidpCaps {
    USHORT Usage, UsagePage, InputReportByteLength, OutputReportByteLength, FeatureReportByteLength, Reserved[17];
    USHORT NumberCaps[10];
};
typedef LONG(WINAPI* GetCapsFn)(PVOID, HidpCaps*);
typedef HANDLE(WINAPI* GetClassDevsFn)(const GUID*, PCWSTR, HWND, DWORD);
typedef BOOL(WINAPI* EnumIfFn)(HANDLE, PVOID, const GUID*, DWORD, DevIfData*);
typedef BOOL(WINAPI* IfDetailFn)(HANDLE, DevIfData*, DevIfDetailW*, DWORD, PDWORD, PVOID);
typedef BOOL(WINAPI* DestroyListFn)(HANDLE);

GetHidGuidFn pGetHidGuid;
GetAttributesFn pGetAttributes;
GetFeatureFn pGetFeature;
GetPreparsedFn pGetPreparsed;
FreePreparsedFn pFreePreparsed;
GetCapsFn pGetCaps;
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
        pGetFeature = (GetFeatureFn)GetProcAddress(h, "HidD_GetFeature");
        pGetPreparsed = (GetPreparsedFn)GetProcAddress(h, "HidD_GetPreparsedData");
        pFreePreparsed = (FreePreparsedFn)GetProcAddress(h, "HidD_FreePreparsedData");
        pGetCaps = (GetCapsFn)GetProcAddress(h, "HidP_GetCaps");
        pGetClassDevs = (GetClassDevsFn)GetProcAddress(s, "SetupDiGetClassDevsW");
        pEnumIf = (EnumIfFn)GetProcAddress(s, "SetupDiEnumDeviceInterfaces");
        pIfDetail = (IfDetailFn)GetProcAddress(s, "SetupDiGetDeviceInterfaceDetailW");
        pDestroyList = (DestroyListFn)GetProcAddress(s, "SetupDiDestroyDeviceInfoList");
    }
    ok = pGetHidGuid && pGetAttributes && pGetFeature && pGetClassDevs && pEnumIf && pIfDetail && pDestroyList;
    return ok != 0;
}

enum Kind { NONE, DS4, SW2PRO };
Kind KindOf(USHORT vid, USHORT pid) {
    if (vid == 0x054C && (pid == 0x05C4 || pid == 0x09CC || pid == 0x0BA0)) return DS4;  // v1, v2, the USB adapter
    if (vid == 0x057E && pid == 0x2069) return SW2PRO;  // Switch 2 Pro Controller (USB)
    return NONE;
}

// The newest reading, written by the reader thread.
std::mutex g_mu;
MotionSample g_latest;
std::atomic<bool> g_have{false};
std::atomic<DWORD> g_lastTick{0};
std::atomic<bool> g_running{false};
// Two readers: 0 opens the first supported pad (its motion steers remote 1, its motors rumble, and it gives
// buttons when Windows can't: a Switch 2 Pro, a PS4 pad on Bluetooth); 1 opens a second one for its buttons only,
// so a PS4 pad and a Switch 2 Pro can play together.
const int kReaders = 2;
PadReport g_pad[kReaders];                     // buttons and sticks (Switch 2 Pro, Bluetooth PS4 pad)
std::atomic<DWORD> g_padTick[kReaders];
std::atomic<DWORD> g_ds4BtTick[kReaders];      // last full Bluetooth report from a PS4 pad (its buttons are read here)
std::atomic<int> g_readerKind[kReaders];       // the pad each reader has open (Kind), for the Controllers list
std::atomic<bool> g_readerBt[kReaders];        // ... and whether it is a PS4 pad on Bluetooth
std::mutex g_pathMu;
std::wstring g_path[kReaders];                 // device paths in use, so the two readers never share a pad
float g_gravSign = 0;                    // +1 or -1 once learnt
float g_gyroSign[3] = {0, 0, 0};         // learnt per axis (0 = not yet)
double g_agree[3];                       // evidence: sum of gyro rate x gravity-angle rate

// A second handle on the open pad for output reports (rumble, light bar): the reader's synchronous ReadFile would
// otherwise hold every write until the next input report.
HANDLE g_out = INVALID_HANDLE_VALUE;
USHORT g_outLen = 0;
SRWLOCK g_outLock = SRWLOCK_INIT;  // g_out/g_outLen/g_outBt: the reader thread and the shutdown call both write
bool g_outBt = false;  // the DS4 is on Bluetooth (report 0x11 with a CRC)
std::atomic<int> g_rumbleWant{0}, g_rumbleSent{-1};

HANDLE OpenFirstPad(Kind* kind, int slot, bool* bt) {
    *kind = NONE;
    *bt = false;
    if (!LoadApis()) return INVALID_HANDLE_VALUE;
    GUID g;
    pGetHidGuid(&g);
    HANDLE list = pGetClassDevs(&g, nullptr, nullptr, 0x12 /* DIGCF_PRESENT | DIGCF_DEVICEINTERFACE */);
    if (list == INVALID_HANDLE_VALUE) return INVALID_HANDLE_VALUE;
    HANDLE found = INVALID_HANDLE_VALUE;
    for (DWORD i = 0; found == INVALID_HANDLE_VALUE; i++) {
        DevIfData d{};
        d.cbSize = sizeof d;
        if (!pEnumIf(list, nullptr, &g, i, &d)) break;
        DWORD need = 0;
        pIfDetail(list, &d, nullptr, 0, &need, nullptr);
        if (!need) continue;
        DevIfDetailW* det = (DevIfDetailW*)calloc(1, need);
        det->cbSize = sizeof(void*) == 8 ? 8 : sizeof(DWORD) + sizeof(WCHAR);  // SP_DEVICE_INTERFACE_DETAIL_DATA_W: 6 on x86 (pack 1), 8 on x64
        bool taken = false;
        if (pIfDetail(list, &d, det, need, nullptr, nullptr)) {
            std::lock_guard<std::mutex> l(g_pathMu);
            for (int o = 0; o < kReaders; o++) taken |= o != slot && _wcsicmp(g_path[o].c_str(), det->DevicePath) == 0;
        }
        if (!taken && pIfDetail(list, &d, det, need, nullptr, nullptr)) {
            HANDLE h = CreateFileW(det->DevicePath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                   nullptr, OPEN_EXISTING, 0, nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                HiddAttributes a{};
                a.Size = sizeof a;
                if (pGetAttributes(h, &a) && KindOf(a.VendorID, a.ProductID) != NONE) {
                    found = h;
                    *kind = KindOf(a.VendorID, a.ProductID);
                    {
                        std::lock_guard<std::mutex> l(g_pathMu);
                        g_path[slot] = det->DevicePath;
                    }
                    USHORT outLen = 0;
                    PVOID pp = nullptr;
                    if (pGetPreparsed && pGetCaps && pFreePreparsed && pGetPreparsed(h, &pp)) {
                        HidpCaps c{};
                        if (pGetCaps(pp, &c) == 0x110000 /* HIDP_STATUS_SUCCESS */) {
                            outLen = c.OutputReportByteLength;
                            *bt = c.InputReportByteLength > 64;  // a Bluetooth DS4 has 547-byte reports
                        }
                        pFreePreparsed(pp);
                    }
                    if (slot == 0 && *kind == DS4) {  // a PS4 pad's output handle (rumble, light bar): reader 0's
                        AcquireSRWLockExclusive(&g_outLock);
                        g_outLen = outLen;
                        g_outBt = *bt;
                        g_out = CreateFileW(det->DevicePath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                            nullptr, OPEN_EXISTING, 0, nullptr);
                        ReleaseSRWLockExclusive(&g_outLock);
                        g_rumbleSent = -1;  // send the light bar (and the current rumble) to the new pad
                    }
                }
                else CloseHandle(h);
            }
        }
        free(det);
    }
    pDestroyList(list);
    if (found != INVALID_HANDLE_VALUE && *kind == DS4) {
        // Over Bluetooth the pad sends short reports until a feature report is read; this switches it to full ones
        // (harmless over USB).
        unsigned char f[64] = {0x05};
        pGetFeature(found, f, 41);
        f[0] = 0x02;
        pGetFeature(found, f, 37);
    }
    return found;
}

unsigned Crc32(const unsigned char* p, size_t n, unsigned c = 0xFFFFFFFFu) {
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) c = c >> 1 ^ (0xEDB88320u & (0u - (c & 1)));
    }
    return c;
}

// DualShock 4 output: both motors and the light bar (Nice Crash orange). USB report 0x05; Bluetooth report 0x11 with
// a CRC-32 over 0xA2 + the report. DS4s only: the Switch 2 Pro's rumble format is not wired up yet.
// Over Bluetooth Windows reports the pad's largest output report (547 bytes): report 0x11 fills the first 78 and the
// rest stays zero, as SDL's hidapi pads it.
void Ds4Output(bool rumble) {
    AcquireSRWLockExclusive(&g_outLock);
    if (g_out == INVALID_HANDLE_VALUE || !g_outLen || g_outLen > 1024 || (g_outBt && g_outLen < 78)) {
        ReleaseSRWLockExclusive(&g_outLock);
        return;
    }
    unsigned char b[1024] = {};
    unsigned char strong = rumble ? 150 : 0, weak = rumble ? 150 : 0;
    if (!g_outBt) {
        b[0] = 0x05;
        b[1] = 0x07;  // motors, light bar, flash
        b[4] = weak;
        b[5] = strong;
        b[6] = 255, b[7] = 110, b[8] = 0;
    } else {
        b[0] = 0x11;
        b[1] = 0xC0;  // HID + CRC
        b[3] = 0x07;
        b[6] = weak;
        b[7] = strong;
        b[8] = 255, b[9] = 110, b[10] = 0;
        unsigned char a2 = 0xA2;
        unsigned c = ~Crc32(b, 74, Crc32(&a2, 1));
        b[74] = c & 0xFF, b[75] = c >> 8 & 0xFF, b[76] = c >> 16 & 0xFF, b[77] = c >> 24 & 0xFF;
    }
    DWORD put = 0;
    WriteFile(g_out, b, g_outLen, &put, nullptr);
    ReleaseSRWLockExclusive(&g_outLock);
}

float I16(const unsigned char* p) { return (float)(short)(p[0] | p[1] << 8); }

void Learn(const float grav[3], const float gyro[3]) {
    // Gravity's sign: a pad held normally reads most of 1 g on y. Some report the pull (-y), some the support (+y).
    if (g_gravSign == 0 && fabsf(grav[1]) > 0.6f) g_gravSign = grav[1] > 0 ? -1.0f : 1.0f;
    if (g_gravSign == 0) return;
    // Gyro signs: compare each axis' rate with how the gravity angles moved since the last report.
    static float prevRoll, prevPitch;
    static DWORD prevTick;
    float gx = grav[0] * g_gravSign, gy = grav[1] * g_gravSign, gz = grav[2] * g_gravSign;
    float roll = atan2f(gx, sqrtf(gy * gy + gz * gz)) * 57.29578f, pitch = atan2f(gz, -gy) * 57.29578f;
    DWORD now = GetTickCount();
    float dt = (now - prevTick) / 1000.0f;
    if (prevTick && dt > 0.002f && dt < 0.1f) {
        float dRoll = (roll - prevRoll) / dt, dPitch = (pitch - prevPitch) / dt;
        // motion.cpp: roll grows with -gyro z, pitch with +gyro x.
        if (fabsf(dRoll) > 20 && fabsf(dRoll) < 400) g_agree[2] += -gyro[2] * dRoll;
        if (fabsf(dPitch) > 20 && fabsf(dPitch) < 400) g_agree[0] += gyro[0] * dPitch;
        for (int a : {0, 2})
            if (g_gyroSign[a] == 0 && fabs(g_agree[a]) > 2e5) g_gyroSign[a] = g_agree[a] > 0 ? 1.0f : -1.0f;
    }
    prevRoll = roll;
    prevPitch = pitch;
    prevTick = now;
}

void Reader(int slot) {
    HANDLE h = INVALID_HANDLE_VALUE;
    Kind kind = NONE;
    void* sw2 = nullptr;  // the Switch 2 Pro's start-up session, kept open while it reports
    float sw2Bias[3] = {0, 0, 0};
    unsigned char buf[1024];  // a Bluetooth DS4's reports are up to 547 bytes: a smaller buffer makes every read fail
    DWORD lastLog = 0;
    int stale = 0;  // Switch 2 reports that are not 0x05 (not started yet): start it again after a run of them
    Kind learntFor = NONE;  // the kind of pad the axis signs (Learn) were learnt on
    while (g_running) {
        if (h == INVALID_HANDLE_VALUE) {
            if (slot != 0 && g_readerKind[0] == NONE) {  // the second reader only after the first has a pad
                Sleep(2000);
                continue;
            }
            bool bt = false;
            h = OpenFirstPad(&kind, slot, &bt);
            g_readerKind[slot] = h != INVALID_HANDLE_VALUE ? (int)kind : (int)NONE;
            g_readerBt[slot] = kind == DS4 && bt;
            if (slot == 0 && h != INVALID_HANDLE_VALUE && kind != learntFor) {  // another kind of pad: learn afresh
                if (learntFor != NONE) {
                    g_gravSign = 0;
                    g_gyroSign[0] = g_gyroSign[1] = g_gyroSign[2] = 0;
                    g_agree[0] = g_agree[1] = g_agree[2] = 0;
                }
                learntFor = kind;
            }
            if (h != INVALID_HANDLE_VALUE && kind == SW2PRO) {
                sw2 = sw2_start(sw2Bias);
                stale = 0;
            }
            if (h == INVALID_HANDLE_VALUE) {
                Sleep(2000);  // plugged in later: look again
                continue;
            }
        }
        DWORD got = 0;
        if (!ReadFile(h, buf, sizeof buf, &got, nullptr) || got < 25) {
            CloseHandle(h);  // unplugged or switched off
            g_readerKind[slot] = NONE;
            g_padTick[slot] = 0;  // its last buttons are not held on for another half second
            g_ds4BtTick[slot] = 0;
            {
                std::lock_guard<std::mutex> l(g_pathMu);
                g_path[slot].clear();
            }
            h = INVALID_HANDLE_VALUE;
            if (slot == 0) {
                AcquireSRWLockExclusive(&g_outLock);
                if (g_out != INVALID_HANDLE_VALUE) CloseHandle(g_out);
                g_out = INVALID_HANDLE_VALUE;
                ReleaseSRWLockExclusive(&g_outLock);
            }
            sw2_stop(sw2);
            sw2 = nullptr;
            if (slot == 0) g_have = false;
            Sleep(500);  // not straight back to a device scan: a pad that keeps failing would spin
            continue;
        }
        if (slot == 0 && kind == DS4 && g_rumbleWant != g_rumbleSent) {
            int want = g_rumbleWant;
            Ds4Output(want != 0);
            g_rumbleSent = want;
        }
        float gyro[3], grav[3];
        bool recentre;
        if (kind == SW2PRO) {
            // Report 0x05, 64 bytes: buttons at 5-8 (byte 6: 0x04 R3, 0x08 L3), motion at 0x31-0x3C (int16). Axes as
            // SDL maps them; accelerometer +-8 g, gyro full scale 34.8 rad/s (2000 degrees/s), bias from flash.
            if (got < 64 || buf[0] != 0x05) {
                if (++stale >= 16) {  // plugged in while on Bluetooth, or the start-up was missed: again
                    sw2_stop(sw2);
                    sw2 = sw2_start(sw2Bias);
                    stale = 0;
                }
                continue;
            }
            stale = 0;
            {
                // Buttons (SDL's unified report): byte 5 west/north/south/east, R, ZR; byte 6 -, +, R3, L3;
                // byte 7 D-pad down/up/right/left, L, ZL. Sticks: 12 bits each, centre ~2048, up = larger.
                auto bit = [&](int byte, int mask, unsigned short x) { return (buf[byte] & mask) ? x : 0; };
                PadReport p{};
                // controls.nintendo_layout: by the printed letters (A on the right acts as A) instead of by position.
                // Each reader thread reads it for itself (two Switch 2 Pros: two readers).
                thread_local int byLabel = 0;
                thread_local DWORD readAt = 0;
                if (!readAt || GetTickCount() - readAt > 2000) {
                    byLabel = Settings_GetInt("controls.nintendo_layout");
                    readAt = GetTickCount();
                }
                p.buttons = (byLabel ? bit(5, 0x08, 0x1000) | bit(5, 0x04, 0x2000) | bit(5, 0x02, 0x4000) | bit(5, 0x01, 0x8000)
                                     : bit(5, 0x04, 0x1000) | bit(5, 0x08, 0x2000) | bit(5, 0x01, 0x4000) | bit(5, 0x02, 0x8000)) |
                            bit(5, 0x40, 0x0200) | bit(7, 0x40, 0x0100) | bit(6, 0x02, 0x0010) | bit(6, 0x01, 0x0020) |
                            bit(6, 0x08, 0x0040) | bit(6, 0x04, 0x0080) | bit(7, 0x02, 0x0001) | bit(7, 0x01, 0x0002) |
                            bit(7, 0x08, 0x0004) | bit(7, 0x04, 0x0008);
                p.lt = (buf[7] & 0x80) ? 255 : 0;
                p.rt = (buf[5] & 0x80) ? 255 : 0;
                auto axis = [](int v) {
                    int a = (v - 2048) * 16;
                    return (short)(a < -32768 ? -32768 : a > 32767 ? 32767 : a);
                };
                p.lx = axis(buf[11] | (buf[12] & 0x0F) << 8);
                p.ly = axis(buf[12] >> 4 | buf[13] << 4);
                p.rx = axis(buf[14] | (buf[15] & 0x0F) << 8);
                p.ry = axis(buf[15] >> 4 | buf[16] << 4);
                std::lock_guard<std::mutex> l(g_mu);
                g_pad[slot] = p;
            }
            g_padTick[slot] = GetTickCount();
            const float kG = 8.0f / 32767.0f, kRadToDeg = 57.29578f, kGyro = 34.8f / 32767.0f;
            grav[0] = I16(buf + 0x31) * kG;
            grav[1] = I16(buf + 0x35) * kG;
            grav[2] = -I16(buf + 0x33) * kG;
            gyro[0] = (I16(buf + 0x37) * kGyro - sw2Bias[0]) * kRadToDeg;
            gyro[1] = (I16(buf + 0x3B) * kGyro - sw2Bias[2]) * kRadToDeg;
            gyro[2] = (-I16(buf + 0x39) * kGyro + sw2Bias[1]) * kRadToDeg;
            recentre = (buf[6] & 0x0C) == 0x0C;  // L3 + R3
        } else {
            int o = buf[0] == 0x01 ? 0 : buf[0] == 0x11 && got >= 27 ? 2 : -1;
            if (o < 0) continue;  // a Bluetooth short report: the feature read above should end those
            const unsigned char* r = buf + o;
            if (o == 2) {
                // Bluetooth: once the feature read has switched the pad to full reports (0x11), Windows' own HID
                // driver no longer understands them, so DirectInput sees a pad that never moves. Its buttons and
                // sticks come from here instead (a slot of kind 3, as the Switch 2 Pro; sdk/input.cpp leaves the
                // DirectInput device out while this reads it). Bytes: 1-4 sticks (0-255, up = smaller), 5 hat
                // (low nibble) + Square Cross Circle Triangle, 6 L1 R1 L2 R2 Share Options L3 R3, 8-9 triggers.
                // Xbox positions, as DirectInput's DS4 map: Cross = A, Circle = B, Square = X, Triangle = Y.
                auto bit = [&](int byte, int mask, unsigned short x) { return (r[byte] & mask) ? x : 0; };
                static const unsigned short kHat[9] = {0x1, 0x1 | 0x8, 0x8, 0x2 | 0x8, 0x2, 0x2 | 0x4, 0x4, 0x1 | 0x4, 0};
                PadReport p{};
                p.buttons = kHat[(r[5] & 0x0F) < 9 ? (r[5] & 0x0F) : 8] | bit(5, 0x20, 0x1000) | bit(5, 0x40, 0x2000) |
                            bit(5, 0x10, 0x4000) | bit(5, 0x80, 0x8000) | bit(6, 0x01, 0x0100) | bit(6, 0x02, 0x0200) |
                            bit(6, 0x10, 0x0020) | bit(6, 0x20, 0x0010) | bit(6, 0x40, 0x0040) | bit(6, 0x80, 0x0080);
                p.lt = r[8];
                p.rt = r[9];
                auto axis = [](int v, bool flip) {
                    int a = (flip ? 128 - v : v - 128) * 256;
                    return (short)(a < -32768 ? -32768 : a > 32767 ? 32767 : a);
                };
                p.lx = axis(r[1], false);
                p.ly = axis(r[2], true);
                p.rx = axis(r[3], false);
                p.ry = axis(r[4], true);
                {
                    std::lock_guard<std::mutex> l(g_mu);
                    g_pad[slot] = p;
                }
                g_padTick[slot] = GetTickCount();
                g_ds4BtTick[slot] = g_padTick[slot].load();
            }
            for (int a = 0; a < 3; a++) {
                gyro[a] = I16(r + 13 + 2 * a) / 16.4f;
                grav[a] = I16(r + 19 + 2 * a) / 8192.0f;
            }
            recentre = (r[6] & 0xC0) == 0xC0;  // L3 + R3
        }
        if (slot != 0) continue;  // the second reader: buttons only
        Learn(grav, gyro);
        if (getenv("NICECRASH_GYRO_LOG") && GetTickCount() - lastLog > 1000) {
            lastLog = GetTickCount();
            fprintf(stderr, "[gyro] %s report %02x acc %.2f %.2f %.2f gyro %.0f %.0f %.0f signs grav %.0f gyro %.0f/%.0f\n",
                    kind == SW2PRO ? "switch2pro" : "ds4", buf[0], grav[0], grav[1], grav[2], gyro[0], gyro[1], gyro[2], g_gravSign, g_gyroSign[0],
                    g_gyroSign[2]);
        }
        if (g_gravSign == 0) continue;
        MotionSample s;
        for (int a = 0; a < 3; a++) {
            s.grav[a] = grav[a] * g_gravSign;
            s.gyro[a] = gyro[a] * g_gyroSign[a];  // 0 until learnt: gravity alone until then
        }
        s.recentre = recentre;
        {
            std::lock_guard<std::mutex> l(g_mu);
            g_latest = s;
        }
        g_lastTick = GetTickCount();
        g_have = true;
    }
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    sw2_stop(sw2);
}

}  // namespace

void sdk_motion_start() {
    static std::once_flag started;
    std::call_once(started, [] {
        g_running = true;
        for (int i = 0; i < kReaders; i++) std::thread(Reader, i).detach();
        // A DS4 keeps rumbling until told to stop: stop it when the game closes mid-rumble.
        atexit([] {
            if (g_rumbleSent > 0) Ds4Output(false);
        });
    });
}

bool sdk_hid_pad(int i, PadReport* r) {
    if (i < 0 || i >= kReaders) return false;
    DWORD t = g_padTick[i];
    if (!t || GetTickCount() - t > 500) return false;
    std::lock_guard<std::mutex> l(g_mu);
    *r = g_pad[i];
    return true;
}

// The pad the motion reader has open, for the menu's Controllers list (nullptr: none).
const char* sdk_hid_pad_name(int i) {
    if (i < 0 || i >= kReaders) return nullptr;
    int k = g_readerKind[i];
    if (k == SW2PRO) return "Switch 2 Pro Controller (USB)";
    if (k == DS4) return g_readerBt[i] ? "PS4 pad (Bluetooth)" : "PS4 pad (USB)";
    return nullptr;
}

bool sdk_hid_reads_ds4() {
    for (int i = 0; i < kReaders; i++) {
        DWORD t = g_ds4BtTick[i];
        if (t && GetTickCount() - t < 1000) return true;
    }
    return false;
}

bool sdk_motion_poll(int chan, MotionSample* s) {
    if (chan != 0) return false;  // the first motion pad steers remote 1
    sdk_motion_start();
    if (!g_have || GetTickCount() - g_lastTick > 500) return false;
    std::lock_guard<std::mutex> l(g_mu);
    *s = g_latest;
    return true;
}

void sdk_motion_rumble(bool on) { g_rumbleWant = on ? 1 : 0; }

// The game is ending: the PS4 pad's motors off now (the reader thread is about to stop mid-report).
void sdk_motion_shutdown() {
    g_rumbleWant = 0;
    Ds4Output(false);
}
