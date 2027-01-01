// wiiprobe: looks at real Wii Remotes before the game uses them (bring-up, and a player's "my remote does nothing").
// Changes nothing on Windows: it opens the remote's HID device, prints what Windows says about it, and shows the
// reports. Only --talk and --poses send the remote anything (the requests the game sends: status, the calibration
// read, LED 1, reporting mode 0x31; and three harmless reads of its memory 0x0000-0x002F), never a Windows setting.
// At the end it puts the remote back to reporting only when a button changes (as the game does when it closes).
//
//   wiiprobe                list every HID device whose path mentions 057E (Nintendo's vendor id): ids, name, serial,
//                           report sizes, and whether the game would open it
//   wiiprobe --listen [s]   also read each remote for s seconds (default 10) without writing: a paired remote sends
//                           a report when a button changes (report 0x30)
//   wiiprobe --talk [s]     the game's start-up, then s seconds (default 20) of decoded readings, 4 a second: buttons,
//                           acc as the game gets it, the game's steering (-2 x acc.z) and lean; which write way the
//                           remote answered to; the raw status reply, battery, calibration and memory; and a summary of
//                           report timing (longest gap, gaps over 25 ms, slowest write)
//   wiiprobe --poses        --talk, then a guided check of six poses (one line each: pass or fail with the numbers)
//                           (a Balance Board or Wii U Pro Controller, which share a remote's ids, is named and skipped)
//   --write exact|padded|set  only that way of sending (lib/wiihid.h); without it, the game's ladder
//   --raw                   with --listen or --talk: every report in hex
//   --log <file>            with --talk or --poses: a NICECRASH_WIIMOTE_LOG file, for NICECRASH_WIIMOTE_REPLAY
//                           (with several remote paths, separate <file>.1, <file>.2, ... in list order)
//   --fake                  no device: the pretend remote of lib/wiiproto.h, walked through the six poses (a check of
//                           this program)
//
// Build from the port root (either target):
//   zig c++ -target x86_64-windows-gnu -std=c++17 -O2 -I lib tools/wiiprobe/wiiprobe.cpp -o build/wiiprobe.exe
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "wiihid.h"
#include "wiiproto.h"

using namespace wiiproto;

namespace {

struct Found {
    std::wstring path;
    USHORT vid = 0, pid = 0;
    std::wstring product, maker, serial;
    USHORT inLen = 0, outLen = 0;
    bool opened = false, game = false, bt = false;
    DWORD openErr = 0;
};

std::vector<Found> List() {
    std::vector<Found> out;
    const wiihid::Api& a = wiihid::Hid();
    for (const std::wstring& p : wiihid::ListPaths()) {
        const std::wstring low = wiihid::Lower(p);
        if (low.find(L"057e") == std::wstring::npos) continue;  // wider than the game's test, to show what it skips
        Found f;
        f.path = p;
        f.game = wiihid::IsNintendoPath(low);
        f.bt = wiihid::IsBluetoothPath(low);
        // Access 0 is enough for the attributes and strings: nothing is opened for reading or writing yet.
        HANDLE h = CreateFileW(p.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            f.opened = true;
            wiihid::Attributes at{};
            at.Size = sizeof at;
            if (a.GetAttributes(h, &at)) f.vid = at.VendorID, f.pid = at.ProductID;
            wchar_t s[128] = {};
            if (a.GetProduct && a.GetProduct(h, s, sizeof s)) f.product = s;
            wchar_t m[128] = {};
            if (a.GetMaker && a.GetMaker(h, m, sizeof m)) f.maker = m;
            wchar_t n[128] = {};
            if (a.GetSerial && a.GetSerial(h, n, sizeof n)) f.serial = n;
            wiihid::ReportSizes(h, &f.inLen, &f.outLen);
            CloseHandle(h);
        } else {
            f.openErr = GetLastError();
        }
        out.push_back(f);
    }
    return out;
}

double g_t0;
double Ms() { return wiihid::NowMs() - g_t0; }

void Hex(const char* dir, double ms, const uint8_t* b, int n) {
    printf("  %9.1f ms %s", ms, dir);
    for (int i = 0; i < n; i++) printf(" %02x", b[i]);
    printf("\n");
}

void LogLine(FILE* log, const char* dir, double ms, const uint8_t* b, int n) {
    if (!log) return;
    fprintf(log, "%.3f %s0", ms, dir);
    for (int i = 0; i < n; i++) fprintf(log, " %02x", b[i]);
    fputc('\n', log);
    fflush(log);
}

struct Io {
    HANDLE h;
    HANDLE rev, wev;
    USHORT inLen, outLen;
    bool plus = false;  // a 0330: HidD_SetOutputReport would switch it off
    int way = wiihid::EXACT;
    bool forced = false;
    DWORD err[wiihid::kWays] = {};
    double slowest = 0;
    FakeRemote* fake = nullptr;  // --fake
};

// --fake: the pose for the time since the start (3 s each, the six poses of --poses in order).
void FakePoseAt(FakeRemote* f, DWORD ms) {
    static const float rollOf[] = {0, 90, 0, 30, -30, 0}, pitch[] = {0, 0, 0, 0, 0, 30};  // pose 2: turned right to 90 degrees
    const unsigned k = (ms / 3000) % 6;
    SidewaysAcc(rollOf[k], pitch[k], f->grav);
}

int Read(Io& io, uint8_t* buf, int cap, DWORD wait) {
    if (io.fake) {
        static DWORD t0 = GetTickCount();
        FakePoseAt(io.fake, GetTickCount() - t0);
        Report r;
        for (DWORD w = 0; w < wait; w++) {
            if (io.fake->Read(GetTickCount(), &r)) {
                memcpy(buf, r.b, r.len < cap ? r.len : cap);
                return r.len;
            }
            Sleep(1);
        }
        return 0;
    }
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

std::string ErrWhy(DWORD e) {
    const char* m = wiihid::ErrMeaning(e);
    return *m ? std::string(" (") + m + ")" : std::string();
}

// One write by the current way; prints the error code when it fails (what a bring-up needs).
bool Write(Io& io, const Report& r, bool raw, FILE* log) {
    if (raw) Hex("out", Ms(), r.b, r.len);
    LogLine(log, "out", Ms(), r.b, r.len);
    DWORD err = 0;
    const double t = Ms();
    if (io.fake) io.fake->Write(r.b, r.len);
    const bool ok = io.fake || wiihid::WriteWay(io.h, io.wev, r, io.outLen, io.way, io.plus, &err);
    const double took = Ms() - t;
    if (took > io.slowest) io.slowest = took;
    if (!ok) {
        if (!io.err[io.way]) io.err[io.way] = err;
        SYSTEMTIME when{};
        GetLocalTime(&when);
        printf("  write %02x by %s failed: error %lu%s at %02u:%02u:%02u.%03u local (%.1f ms into this session)\n",
               r.b[0], wiihid::WayName(io.way), (unsigned long)err, ErrWhy(err).c_str(),
               (unsigned)when.wHour, (unsigned)when.wMinute, (unsigned)when.wSecond, (unsigned)when.wMilliseconds, Ms());
    }
    return ok;
}

// The poses of the day-one check (handoff/PORT_WIIMOTE.md section 11), as KPAD's acc (lib/wiiproto.h: the remote face
// up reads (0, -1, 0); held sideways, D-pad on the left, rolling right like a wheel turns gravity into -z).
struct Pose {
    const char* say;
    float acc[3];
    float within;  // degrees
    const char* check;
};
Pose kPoses[] = {
    {"flat on the table, buttons up", {0, -1, 0}, 20, "acc near (0, -1, 0)"},
    {"from the sideways hold, turn it right like a wheel all the way, until it stands on its bottom end with the D-pad end on top",
     {0, 0, -1}, 25,
     "acc.z near -1: a full right turn (steer full right). +1 would mean the steering sign is backwards, but change no code on "
     "that alone: poses 4 and 5 and a race decide"},
    {"held sideways, D-pad on your left, level", {0, -1, 0}, 15, "steer 0, lean 0"},
    {"held sideways, rolled right about 30 degrees, like a wheel", {0, -0.866f, -0.5f}, 15, "steer near +1 (right)"},
    {"held sideways, rolled left about 30 degrees", {0, -0.866f, 0.5f}, 15, "steer near -1 (left)"},
    {"held sideways, its far edge tipped up about 30 degrees (tipped back)", {0.5f, -0.866f, 0}, 15, "lean back (+)"},
};

float Angle(const float a[3], const float b[3]) {
    const float la = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]), lb = sqrtf(b[0] * b[0] + b[1] * b[1] + b[2] * b[2]);
    if (la < 1e-3f || lb < 1e-3f) return 180;
    float c = (a[0] * b[0] + a[1] * b[1] + a[2] * b[2]) / (la * lb);
    c = c < -1 ? -1 : c > 1 ? 1 : c;
    return acosf(c) * 57.29578f;
}
float Steer(const float acc[3]) {
    float v = -2.0f * acc[2];
    return v < -1 ? -1 : v > 1 ? 1 : v;
}
float Lean(const float acc[3]) {
    float ang = -(float)atan2(acc[0], -acc[1]);
    float v = -8.0f * ang / 3.14159265f / 6.0f;
    return v < -1 ? -1 : v > 1 ? 1 : v;
}

void Session(const Found& f, bool talk, bool poses, int secs, bool raw, const char* logPath, int forced, FakeRemote* fake = nullptr) {
    printf("\n== %ls\n", f.product.empty() ? L"(no name)" : f.product.c_str());
    HANDLE h = fake ? nullptr /* never used */
                    : CreateFileW(f.path.c_str(), GENERIC_READ | (talk ? GENERIC_WRITE : 0), FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                  OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (!fake && h == INVALID_HANDLE_VALUE) {
        printf("  can't open it (error %lu)\n", (unsigned long)GetLastError());
        return;
    }
    Io io{h, CreateEventW(nullptr, TRUE, FALSE, nullptr), CreateEventW(nullptr, TRUE, FALSE, nullptr), f.inLen ? f.inLen : (USHORT)22,
          f.outLen ? f.outLen : (USHORT)22};
    io.fake = fake;
    // No HidD_SetOutputReport on a 0330 (it switches it off), nor on a USB slot, where a DolphinBar shows a Plus as
    // 0306: the game's rule.
    io.plus = f.pid == wiiproto::kRemotePlus || (!fake && !f.bt);
    io.forced = wiihid::WayAllowed(forced, io.plus);
    if (forced >= 0 && !io.forced) printf("  --write set is never used on a 0330 or a USB slot (it switches a Plus off); using the ladder\n");
    io.way = io.forced ? forced : wiihid::EXACT;
    FILE* log = talk && logPath ? fopen(logPath, "w") : nullptr;
    if (log) fprintf(log, "# wiiprobe log: <ms> in0|out0 <bytes>\n");
    if (talk && logPath) printf("  %s: %s\n", log ? "report log" : "cannot create report log", logPath);
    g_t0 = wiihid::NowMs();
    DWORD wayAt = GetTickCount(), lastShow = 0;
    Remote proto;
    bool writesOk = true, statusShown = false;
    uint16_t memAt = 0;
    DWORD memSentAt = 0;
    if (talk) {
        proto.Start(0, GetTickCount());
        printf("  sending: status request, LED 1, calibration read (0x16, 10 bytes), mode 0x31 continuous; writes by %s%s\n",
               wiihid::WayName(io.way), io.forced ? " (--write)" : " first");
    } else {
        printf("  listening only (nothing is sent): press buttons on the remote\n");
    }
    unsigned reports = 0, byId[256] = {}, gaps25 = 0;
    double lastData = -1, longest = 0, longestAt = 0;
    uint8_t buf[256];
    size_t pose = 0;
    double poseFrom = 0, steadyFrom = -1, poseRest = 0;  // poseRest: 1.5 s between poses, reading on (no false gaps)
    float sum[3] = {}, last[3] = {};
    int sumN = 0;
    const DWORD start = GetTickCount();
    bool posesDone = false;
    while (poses ? !posesDone && GetTickCount() - start < 240000u : GetTickCount() - start < (DWORD)secs * 1000) {
        DWORD now = GetTickCount();
        if (talk) {
            // No reply of any kind within 1.5 s by this way (the status request goes twice): the next way down the
            // ladder, from the start.
            if (!proto.answered && !io.forced && now - wayAt > 1500) {
                int next = -1;
                for (int w = io.way + 1; w < wiihid::kWays && next < 0; w++)
                    if (wiihid::WayAllowed(w, io.plus)) next = w;
                if (next >= 0) {
                    printf("  no reply in 1.5 s to writes by %s; trying %s\n", wiihid::WayName(io.way), wiihid::WayName(next));
                    io.way = next;
                    proto = Remote();
                    proto.Start(0, now);
                    wayAt = now;
                    writesOk = true;
                }
            }
            proto.Tick(now);
            while (proto.Pending() && writesOk) writesOk = Write(io, proto.Pop(), raw, log);
            if (!writesOk && (io.forced || proto.answered)) {
                printf("  stopping: writes fail\n");
                break;
            }
            // The memory, raw, one read every 100 ms (a burst can overrun the remote): 0x00-0x9F holds both
            // calibration blocks and the two "game info" blocks the Wii read at 0x2A and 0x62.
            if (proto.statusSeen && proto.calibDone && memAt < 0xA0 && now - memSentAt >= 100) {
                Write(io, ReadMem(proto.Rumble(), memAt, 16), raw, log);
                memAt += 16;
                memSentAt = now;
            }
        }
        int n = Read(io, buf, io.inLen <= sizeof buf ? io.inLen : sizeof buf, 100);
        if (n < 0) {
            const DWORD e = GetLastError();
        printf("  read failed (error %lu%s): the remote went away\n", (unsigned long)e, ErrWhy(e).c_str());
            break;
        }
        if (n == 0) continue;
        const double t = Ms();  // as the read returns
        now = GetTickCount();
        reports++;
        byId[buf[0]]++;
        if (buf[0] >= 0x30 && buf[0] <= 0x3F) {
            if (lastData >= 0) {
                const double gap = t - lastData;
                if (gap > 25) gaps25++;
                if (gap > longest) longest = gap, longestAt = t;
            }
            lastData = t;
        }
        if (raw) Hex("in ", t, buf, n);
        LogLine(log, "in", t, buf, n);
        if (buf[0] == IN_STATUS && !statusShown) {
            statusShown = true;
            printf("  status reply (raw):");
            for (int i = 0; i < n; i++) printf(" %02x", buf[i]);
            printf("\n");
        }
        if (buf[0] == IN_READ && n >= 22 && buf[4] == 0 && (buf[5] & 0x0F) == 0 && buf[5] < 0xA0) {
            printf("  memory %04x (error %d):", buf[5], buf[3] & 0x0F);
            for (int i = 6; i < 22; i++) printf(" %02x", buf[i]);
            printf("\n");
        }
        proto.Feed(buf, n, now);
        if (!talk && !raw && HasButtons(buf[0])) printf("  %9.1f ms report %02x buttons %04x\n", t, buf[0], Buttons(buf));
        if (talk && !poses && now - lastShow >= 250 && proto.haveAcc) {
            lastShow = now;
            printf("  %9.1f ms buttons %04x acc %+.2f %+.2f %+.2f  steer %+.2f (right +)  lean %+.2f (back +)\n", t, proto.buttons, proto.acc[0],
                   proto.acc[1], proto.acc[2], Steer(proto.acc), Lean(proto.acc));
        }
        // The guided poses: a pose passes on half a second of steady readings within its angle; after 30 s it fails
        // with the last steady reading.
        if (poses && proto.haveAcc && proto.calibDone && pose < sizeof kPoses / sizeof kPoses[0] && t >= poseRest) {
            const Pose& P = kPoses[pose];
            if (poseFrom == 0) {
                poseFrom = t;
                printf("\n  pose %u of 6: %s ... (hold it still)\n", (unsigned)pose + 1, P.say);
            }
            const float* a = proto.acc;
            const float g = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
            const bool still = g > 0.9f && g < 1.1f && Angle(a, last) < 3;
            memcpy(last, a, sizeof last);
            if (!still) {
                steadyFrom = -1;
                sumN = 0;
                sum[0] = sum[1] = sum[2] = 0;
            } else {
                if (steadyFrom < 0) steadyFrom = t;
                for (int k = 0; k < 3; k++) sum[k] += a[k];
                sumN++;
            }
            float mean[3] = {0, 0, 0};
            if (sumN) for (int k = 0; k < 3; k++) mean[k] = sum[k] / sumN;
            const bool steady = steadyFrom >= 0 && t - steadyFrom >= 500;
            const bool pass = steady && Angle(mean, P.acc) <= P.within;
            const bool timeout = t - poseFrom > 30000;
            if (pass || (timeout && steady) || t - poseFrom > 40000) {
                printf("  pose %u %s: acc %+.2f %+.2f %+.2f (length %.2f), %.0f degrees from the pose; steer %+.2f lean %+.2f. Wanted: %s\n",
                       (unsigned)pose + 1, pass ? "PASS" : "FAIL", mean[0], mean[1], mean[2],
                       sqrtf(mean[0] * mean[0] + mean[1] * mean[1] + mean[2] * mean[2]), Angle(mean, P.acc), Steer(mean), Lean(mean), P.check);
                pose++;
                poseFrom = 0;
                steadyFrom = -1;
                sumN = 0;
                sum[0] = sum[1] = sum[2] = 0;
                if (pose == sizeof kPoses / sizeof kPoses[0]) posesDone = true;
                else poseRest = t + 1500;
            }
        }
    }
    const double secsRun = (GetTickCount() - start) / 1000.0;
    printf("\n  %u reports in %.0f s:", reports, secsRun);
    for (int i = 0; i < 256; i++)
        if (byId[i]) printf(" %02x x%u", i, byId[i]);
    printf("\n");
    if (talk) {
        printf("  writes: by %s%s; slowest %.1f ms; first errors: exact %lu, padded %lu, set %lu\n", wiihid::WayName(io.way),
               proto.answered ? " (the remote answered)" : " (NO ANSWER by any way)", io.slowest, (unsigned long)io.err[0], (unsigned long)io.err[1],
               (unsigned long)io.err[2]);
        printf("  status reply: %s; battery level %u (0x%02X, the Wii's step %d of 4)%s; extension %s; nearly-empty bit %s\n",
               proto.statusSeen ? "yes" : "NO", proto.battery, proto.battery, BatteryLevel(proto.battery), proto.lowBattery ? " (LOW flag)" : "",
               proto.extension ? "plugged in" : "none", proto.nearEmpty ? "set" : "clear");
        printf("  calibration: %s, 0 g %d %d %d, 1 g %d %d %d\n",
               proto.calibFromRemote ? "read from the remote" : proto.calibDone ? "DEFAULTS (no good block came)" : "no reply",
               proto.calib.zero[0], proto.calib.zero[1], proto.calib.zero[2], proto.calib.one[0], proto.calib.one[1], proto.calib.one[2]);
        printf("  data reports: %u (%.0f a second; 90-100 is right on a PC), wrong kind %u, acks %u (error acks %u), mode sent %u times\n",
               proto.dataReports, proto.dataReports / (secsRun > 0 ? secsRun : 1), proto.wrongMode, byId[IN_ACK], proto.ackErrors, proto.modeSends);
        printf("  timing: longest gap between data reports %.1f ms (at %.1f ms), gaps over 25 ms: %u\n", longest, longestAt, gaps25);
        // Back to reporting only on a button change, motor off (as the game does when it closes). The light stays on.
        if (proto.statusSeen) {
            DWORD err = 0;
            const Report quiet = Out(OUT_MODE, false, {0x00, IN_BUTTONS});
            LogLine(log, "out", Ms(), quiet.b, quiet.len);
            if (fake) fake->Write(quiet.b, quiet.len);
            if (fake || wiihid::WriteWay(io.h, io.wev, quiet, io.outLen, io.way, io.plus, &err))
                printf("  sent buttons-only request; hold Power to switch it off\n");
            else printf("  buttons-only request failed: error %lu\n", (unsigned long)err);
        }
    }
    if (log) fclose(log);
    if (!fake) CloseHandle(h);
}

}  // namespace

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    bool listen = false, talk = false, raw = false, poses = false, fake = false;
    int secs = 0, forced = -1;
    const char* logPath = nullptr;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--listen")) listen = true;
        else if (!strcmp(argv[i], "--talk")) talk = true;
        else if (!strcmp(argv[i], "--poses")) talk = poses = true;
        else if (!strcmp(argv[i], "--raw")) raw = true;
        else if (!strcmp(argv[i], "--fake")) fake = true;
        else if (!strcmp(argv[i], "--log") && i + 1 < argc) logPath = argv[++i];
        else if (!strcmp(argv[i], "--write") && i + 1 < argc && wiihid::ParseWay(argv[i + 1]) >= 0) forced = wiihid::ParseWay(argv[++i]);
        else if (atoi(argv[i]) > 0) secs = atoi(argv[i]);
        else {
            printf("usage: wiiprobe [--listen [s] | --talk [s] | --poses] [--write exact|padded|set] [--raw] [--log file]\n");
            return 2;
        }
    }
    if (!secs) secs = talk ? 20 : 10;
    if (fake) {
        FakeRemote dev;
        Found f;
        f.product = L"pretend remote (--fake)";
        f.vid = kVendor, f.pid = kRemote;
        Session(f, true, poses, secs, raw, logPath, forced, &dev);
        printf("  the pretend remote ends in mode %02x, continuous %d, motor %d, LEDs %02x\n", dev.mode, dev.continuous, dev.rumble, dev.leds);
        return 0;
    }
    if (!wiihid::Hid().ok) {
        printf("hid.dll / setupapi.dll not available\n");
        return 1;
    }
    std::vector<Found> all = List();
    printf("%u HID device(s) whose path mentions 057E (Nintendo's vendor id)\n", (unsigned)all.size());
    int remotes = 0;
    for (const Found& f : all) {
        printf("- %04X:%04X %s  \"%ls\" (%ls) serial \"%ls\"  reports in %u, out %u bytes  %s%s\n    %ls\n", f.vid, f.pid,
               f.pid == kRemote ? "0306: original, early Plus, or any remote on a DolphinBar"
               : f.pid == kRemotePlus ? "0330: newer Wii Remote Plus"
                                      : "not a remote",
               f.product.c_str(), f.maker.c_str(), f.serial.c_str(), f.inLen, f.outLen, f.bt ? "Bluetooth" : "USB (a DolphinBar slot?)",
               f.game ? "" : "  THE GAME SKIPS THIS PATH", f.path.c_str());
        if (!f.opened) printf("    can't open it even to read its name (error %lu)\n", (unsigned long)f.openErr);
        if (!f.bt) {  // whose slot: the game names a DolphinBar by this (lib/wiihid.h ParentBusDesc)
            const std::wstring desc = wiihid::ParentBusDesc(f.path);
            printf("    its device: \"%ls\"%s\n", desc.empty() ? L"(no name)" : desc.c_str(),
                   wiihid::IsDolphinBarDesc(desc) ? ", a DolphinBar (the game says \"Wii Remote (DolphinBar)\")" : "");
        }
        if (IsRemote(f.vid, f.pid)) remotes++;
    }
    // A DolphinBar in mode 3 is a gamepad (0079:1803), not listed above: named here if one is plugged in.
    for (const std::wstring& path : wiihid::ListPaths())
        if (wiihid::IsMode3Path(wiihid::Lower(path)))
            printf("- 0079:1803 gamepad%s\n    %ls\n", wiihid::IsBarInMode3(path) ? ": a DolphinBar in mode 3 (mode 4 is for Wii Remotes)" : " (not named as a DolphinBar)",
                   path.c_str());
    if (!remotes) printf("No Wii Remote is paired or plugged in (pair it in Windows' Bluetooth settings first).\n");
    if (!listen && !talk) return 0;
    int pathNumber = 0;
    for (const Found& f : all) {
        if (!IsRemote(f.vid, f.pid)) continue;
        ++pathNumber;  // include skipped and inaccessible remotes so numbers match the list of remote IDs
        const std::wstring low = wiihid::Lower(f.product);
        const bool other = low.find(L"wbc") != std::wstring::npos || (low.size() >= 3 && low.compare(low.size() - 3, 3, L"-uc") == 0);
        if (IsRemote(f.vid, f.pid) && other) printf("\n== %ls: a Balance Board or Wii U Pro Controller, not a remote: skipped\n", f.product.c_str());
        else {
            printf("\nRemote path %d of %d: %ls\n", pathNumber, remotes, f.path.c_str());
            std::string separate;
            if (talk && logPath && remotes > 1) separate = std::string(logPath) + "." + std::to_string(pathNumber);
            Session(f, talk, poses, secs, raw, separate.empty() ? logPath : separate.c_str(), forced);
        }
    }
    return 0;
}
