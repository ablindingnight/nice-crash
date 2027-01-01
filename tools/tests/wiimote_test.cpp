// The Wii Remote layer without a Wii Remote (lib/wiiproto.h, sdk/wiimote.cpp): the host side talks to a pretend
// remote that speaks the protocol (FakeRemote), and the game's steering and leaning are worked out from what comes
// back, with rjoy.cpp's own formulas. Then the whole of sdk/wiimote.cpp runs on its fake (NICECRASH_WIIMOTE_FAKE), logs
// the reports (NICECRASH_WIIMOTE_LOG) and reads that log back (NICECRASH_WIIMOTE_REPLAY, in a second run of itself).
// From the port root, for each target:
//   zig c++ -target x86-windows-gnu -std=c++17 -I lib -I sdk tools/tests/wiimote_test.cpp sdk/wiimote.cpp -o build/wiimote_test32.exe
//   zig c++ -target x86_64-windows-gnu -std=c++17 -I lib -I sdk tools/tests/wiimote_test.cpp sdk/wiimote.cpp -o build/wiimote_test64.exe
//   build\wiimote_test32.exe   (prints each check; exit 0 = all as expected)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cmath>
#include <cstdarg>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "wiimote.h"
#include "wiiproto.h"
#include "wiihid.h"

using namespace wiiproto;

// What sdk/wiimote.cpp needs from the rest of the game.
static volatile unsigned g_retrace;
typedef unsigned int u32;
u32 sdk_vi_retrace_count() { return g_retrace; }
bool sdk_vi_no_real_input() { return true; }  // never open a real remote here

static int g_bad, g_ok;
static void Check(bool ok, const char* what, const std::string& detail = "") {
    printf("%s %s%s%s\n", ok ? "ok " : "BAD", what, detail.empty() ? "" : ": ", detail.c_str());
    (ok ? g_ok : g_bad)++;
}
static std::string F(const char* fmt, ...) {
    char b[256];
    va_list a;
    va_start(a, fmt);
    vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    return b;
}

// rjoy.cpp UpdateJoystickInput: the steering before its response curve, and the lean (status.y). Named Raw* so they
// stay apart from lib/wiiproto.h's GameSteer (after the response curve) and GameLean.
static float RawSteer(const float acc[3]) {
    float v = -2.0f * acc[2];
    return v < -1 ? -1 : v > 1 ? 1 : v;
}
static float RawLean(const float acc[3]) {
    float ang = -(float)atan2(acc[0], -acc[1]);
    float y = (1.0f / 6.0f) * (-8.0f * ang / 3.14159265f);
    return y < -1 ? -1 : y > 1 ? 1 : y;
}
// sdk/input.cpp KPADRead's acc for a stick or key at (steer, lean): what pads have given the game until now.
static void PortAcc(float steer, float lean, float acc[3]) {
    float roll = 0.5f * steer, pitch = 1.178097f * lean;
    acc[2] = -roll;
    acc[0] = sinf(pitch);
    acc[1] = -sqrtf(fmaxf(0.0f, 1.0f - roll * roll)) * cosf(pitch);
}

// Moves reports between the host side and the pretend remote for `ms` milliseconds of pretend time.
struct Link {
    Remote host;
    FakeRemote dev;
    uint32_t now = 1000;
    unsigned toDev = 0, toHost = 0;
    void Run(int ms) {
        for (int t = 0; t < ms; t++, now++) {
            host.Tick(now);
            while (host.Pending()) {
                Report r = host.Pop();
                dev.Write(r.b, r.len);
                toDev++;
            }
            Report in;
            while (dev.Read(now, &in)) {
                host.Feed(in.b, in.len, now);
                toHost++;
            }
        }
    }
};

static void ProtocolChecks() {
    // 1. Start-up: status, LED, calibration, mode.
    {
        Link l;
        l.host.Start(1, l.now);
        l.Run(100);
        Check(l.host.statusSeen, "start-up: the status reply came");
        Check(l.dev.leds == 0x20, "start-up: remote 2 lights LED 2", F("LEDs %02x", l.dev.leds));
        Check(l.host.calibFromRemote && l.host.calib.zero[0] == l.dev.calib.zero[0] && l.host.calib.one[2] == l.dev.calib.one[2],
              "start-up: the calibration is read from the remote's memory",
              F("0 g %d %d %d, 1 g %d %d %d", l.host.calib.zero[0], l.host.calib.zero[1], l.host.calib.zero[2], l.host.calib.one[0],
                l.host.calib.one[1], l.host.calib.one[2]));
        Check(l.dev.mode == 0x31 && l.dev.continuous, "start-up: buttons + accelerometer, continuous (report 0x31, bit 0x04)",
              F("mode %02x continuous %d", l.dev.mode, l.dev.continuous));
        Check(l.host.dataReports >= 8 && l.host.dataReports <= 11, "data reports come 100 a second",
              F("%u in the first 100 ms", l.host.dataReports));
        Check(l.host.wrongMode == 0 && l.host.ackErrors == 0, "no report of the wrong kind, no error acks");
    }
    // 2. Poses: the game's steering and lean, and how they match a pad's stick at the same input.
    {
        Link l;
        l.host.Start(0, l.now);
        struct P {
            float roll, pitch, wantSteer;
            const char* what;
        } poses[] = {
            {0, 0, 0, "level"},
            {15, 0, 0.5176f, "rolled 15 degrees right"},
            {-15, 0, -0.5176f, "rolled 15 degrees left"},
            {30, 0, 1.0f, "rolled 30 degrees right: full lock"},
            {-45, 0, -1.0f, "rolled 45 degrees left: full lock"},
            {0, 30, 0, "tipped back 30 degrees"},
            {0, -30, 0, "tipped forward 30 degrees"},
            {10, 20, 0.3473f, "rolled 10 right and tipped back 20"},
        };
        for (const P& p : poses) {
            SidewaysAcc(p.roll, p.pitch, l.dev.grav);
            l.Run(30);
            const float* a = l.host.acc;
            float s = RawSteer(a), ln = RawLean(a);
            // rjoy.cpp: angle = -atan2(acc.x, -acc.y) = -pitch (rolled or not), lean = -8 * angle / pi / 6
            float wantLean = 8.0f * (p.pitch / 57.29578f) / 3.14159265f / 6.0f;
            wantLean = fmaxf(-1, fminf(1, wantLean));
            bool ok = fabsf(s - p.wantSteer) < 0.03f && fabsf(ln - wantLean) < 0.03f;
            Check(ok, p.what, F("acc %.3f %.3f %.3f -> steer %.3f (want %.3f), lean %.3f (want %.3f)", a[0], a[1], a[2], s, p.wantSteer, ln, wantLean));
        }
        // The pad's synthetic acc for the same steering: the same game steering (the two paths agree on the frame).
        for (float st : {-0.8f, -0.3f, 0.3f, 0.8f}) {
            float pa[3];
            PortAcc(st, 0, pa);
            float roll = asinf(0.5f * st) * 57.29578f;
            SidewaysAcc(roll, 0, l.dev.grav);
            l.Run(30);
            Check(fabsf(RawSteer(l.host.acc) - RawSteer(pa)) < 0.03f && fabsf(l.host.acc[1] - pa[1]) < 0.03f,
                  F("a remote rolled %.1f degrees steers as a stick at %.1f", roll, st).c_str(),
                  F("remote acc z %.3f, stick acc z %.3f", l.host.acc[2], pa[2]));
        }
        // Lean: the port maps a full stick back to 67.5 degrees; a remote tipped back 67.5 gives the same lean.
        {
            float pa[3];
            PortAcc(0, 1, pa);
            SidewaysAcc(0, 67.5f, l.dev.grav);
            l.Run(30);
            Check(fabsf(RawLean(l.host.acc) - RawLean(pa)) < 0.03f, "a remote tipped 67.5 degrees leans as the stick pushed fully",
                  F("remote %.3f stick %.3f", RawLean(l.host.acc), RawLean(pa)));
        }
    }
    // 3. Buttons: every one, alone, with the accelerometer's low bits set in the same bytes.
    {
        Link l;
        l.host.Start(0, l.now);
        l.Run(50);
        const struct {
            uint16_t bit;
            const char* name;
        } b[] = {{0x0001, "Left"},  {0x0002, "Right"}, {0x0004, "Down"},  {0x0008, "Up"},    {0x0010, "Plus"}, {0x0100, "2"},
                 {0x0200, "1"},     {0x0400, "B"},     {0x0800, "A"},     {0x1000, "Minus"}, {0x8000, "HOME"}};
        // A pose whose counts have every low bit set: X ends in 3, Y and Z in 2.
        l.dev.calib = Calib{{0x203, 0x1FE, 0x206}, {0x26B, 0x266, 0x26E}};
        bool all = true;
        std::string bad;
        for (auto& e : b) {
            l.dev.buttons = e.bit;
            l.Run(15);
            if (l.host.buttons != e.bit) {
                all = false;
                bad += F(" %s->%04x", e.name, l.host.buttons);
            }
        }
        l.dev.buttons = 0x0100 | 0x0002;
        l.Run(15);
        all &= l.host.buttons == 0x0102;
        l.dev.buttons = 0;
        l.Run(15);
        all &= l.host.buttons == 0;
        Check(all, "buttons: each of the 11 comes through as the game's WPAD bit (accelerometer bits kept out)", bad);
    }
    // 4. Calibration damaged: the copy at 0x20; both damaged: KPAD's defaults.
    {
        Link l;
        l.dev.damageCalib = true;
        l.host.Start(0, l.now);
        l.Run(100);
        Check(l.host.calibFromRemote && l.host.calib.one[1] == l.dev.calib.one[1], "a damaged calibration block: its copy at 0x20 is read");
        Link m;
        m.dev.damageCalib = m.dev.damageBoth = true;
        m.host.Start(0, m.now);
        SidewaysAcc(15, 0, m.dev.grav);
        m.Run(100);
        // The Wii's defaults (530 / 636) are 22 counts off this remote's zero on Y, so a 15-degree roll right reads
        // more right than it is (as on the Wii with such a remote): the right way, and no more asking (it answered).
        const unsigned reads = m.dev.writes;
        m.Run(5000);
        Check(m.host.calibDone && !m.host.calibFromRemote && m.host.calib.zero[1] == 530 && m.host.calib.one[1] == 636 &&
                  RawSteer(m.host.acc) > 0.3f && m.dev.writes == reads,
              "both blocks damaged: the Wii's defaults (530 / 636), steering the right way, not asked again",
              F("steer %.3f, %u writes after", RawSteer(m.host.acc), m.dev.writes - reads));
    }
    // 4b. A remote slow to wake: no reply to the first three reads, the defaults, then a later read is taken.
    {
        Link l;
        l.dev.dropReads = 3;
        l.host.Start(0, l.now);
        l.Run(2000);
        const bool defaults = l.host.calibDone && !l.host.calibFromRemote;
        l.Run(3000);
        Check(defaults && l.host.calibFromRemote && l.host.calib.zero[1] == l.dev.calib.zero[1],
              "no calibration reply for 1.5 s: the defaults, then the remote's from a later read", F("defaults at 2 s %d", defaults));
    }
    // 4b2. Slow to wake and its first block damaged: a late damaged reply from 0x16 asks the copy, which is taken.
    {
        Link l;
        l.dev.dropReads = 3;
        l.dev.damageCalib = true;
        l.host.Start(0, l.now);
        l.Run(8000);
        Check(l.host.calibFromRemote && l.host.calib.one[1] == l.dev.calib.one[1], "slow to wake, first block damaged: the copy is read later");
    }
    // 4b3. The write ladder's test: a reply of any kind counts (the first status reply lost, the read reply comes).
    {
        Link l;
        l.dev.missFirstStatus = true;
        l.host.Start(0, l.now);
        l.Run(100);
        Check(l.host.answered && !l.host.statusSeen, "first status reply lost: other replies still show the writes get through");
    }
    // 4b4. The day-one pose 2 (the sideways hold turned right to 90 degrees, D-pad end up) is acc.z -1, full right.
    {
        float a[3];
        SidewaysAcc(90, 0, a);
        Check(fabsf(a[2] + 1) < 1e-4f && RawSteer(a) == 1.0f, "pose 2: D-pad end up reads acc.z -1, steer full right", F("acc.z %.3f", a[2]));
    }
    // 4c. Battery steps as WPAD counted them (WPADHIDParser.c): >= 0x55 full, 0x44, 0x33, 0x03.
    {
        Check(BatteryLevel(0xC8) == 4 && BatteryLevel(0x60) == 4 && BatteryLevel(0x55) == 4 && BatteryLevel(0x54) == 3 && BatteryLevel(0x44) == 3 &&
                  BatteryLevel(0x43) == 2 && BatteryLevel(0x33) == 2 && BatteryLevel(0x32) == 1 && BatteryLevel(0x03) == 1 && BatteryLevel(0x02) == 0,
              "battery steps: WPAD's");
    }
    // 5. A status request lost: asked again after 1 s.
    {
        Link l;
        l.dev.missFirstStatus = true;
        l.host.Start(0, l.now);
        l.Run(500);
        bool before = l.host.statusSeen;
        l.Run(1000);
        Check(!before && l.host.statusSeen && l.host.dataReports > 50, "the first status reply lost: asked again, then data",
              F("status after 0.5 s %d, after 1.5 s %d, %u data reports", before, l.host.statusSeen, l.host.dataReports));
    }
    // 6. An extension plugged in: the remote sends a status report and stops; the mode is sent again.
    {
        Link l;
        l.host.Start(0, l.now);
        l.Run(200);
        unsigned d0 = l.host.dataReports, modes = l.host.modeSends;
        l.dev.PlugExtension(true);
        l.Run(200);
        Check(l.host.extension && l.host.modeSends == modes + 1 && l.host.dataReports > d0 + 15,
              "a Nunchuk plugged in: the status report is answered with the mode again, and data goes on",
              F("extension %d, modes %u -> %u, data %u -> %u", l.host.extension, modes, l.host.modeSends, d0, l.host.dataReports));
    }
    // 7. The remote stops reporting (a stray status, a busy stack): the mode again after 1 s of nothing.
    {
        Link l;
        l.host.Start(0, l.now);
        l.Run(200);
        l.dev.continuous = false;  // silent from here
        unsigned modes = l.host.modeSends;
        l.Run(1500);
        Check(l.host.modeSends > modes && l.dev.continuous, "no data for 1 s: the reporting mode is asked for again");
    }
    // 7b. Back after a gap (a quick power cycle): its player LED again.
    {
        Link l;
        l.host.Start(0, l.now);
        l.host.SetPlayer(2);
        l.Run(200);
        l.dev.continuous = false;
        l.dev.leds = 0;  // a remote that came back with its lights blinking
        l.Run(1500);
        Check(l.dev.continuous && l.dev.leds == LedBits(2), "data back after over a second: the player LED is sent again", F("LEDs %02x", l.dev.leds));
    }
    // 7c. Button-only reports keep coming (the mode lost, or another program set 0x30): the mode again, and the tilt
    //     follows the remote again.
    {
        Link l;
        l.host.Start(0, l.now);
        l.Run(200);
        SidewaysAcc(25, 0, l.dev.grav);
        l.Run(50);
        l.dev.mode = 0x30;  // continuous, buttons only
        SidewaysAcc(0, 0, l.dev.grav);
        l.Run(1000);
        Check(l.dev.mode == 0x31 && fabsf(RawSteer(l.host.acc)) < 0.05f, "button-only reports: the mode is sent again and the tilt is live",
              F("mode %02x steer %.3f", l.dev.mode, RawSteer(l.host.acc)));
    }
    // 8. Rumble: on and off, and every later report keeps the motor's bit.
    {
        Link l;
        l.host.Start(0, l.now);
        l.Run(50);
        l.host.SetRumble(true);
        l.Run(5);
        bool on = l.dev.rumble;
        l.dev.PlugExtension(false);  // makes the host send a mode report: it must keep the motor on
        l.Run(20);
        bool still = l.dev.rumble;
        l.host.SetRumble(false);
        l.Run(5);
        Check(on && still && !l.dev.rumble, "rumble: on, kept on through other reports, off");
    }
    // 9. Battery and the low-battery flag from the status report.
    {
        Link l;
        l.dev.battery = 0x20;
        l.dev.lowBattery = true;
        l.host.Start(0, l.now);
        l.Run(50);
        Check(l.host.battery == 0x20 && l.host.lowBattery, "battery level and low-battery flag", F("level %02x", l.host.battery));
    }
    // 10. Odd reports don't break it: short ones, unknown ids, a 0x3D (no buttons), an error ack.
    {
        Remote h;
        h.Start(0, 0);
        const uint8_t shortOne[] = {0x31, 0x00};
        const uint8_t unknown[] = {0x5A, 1, 2, 3, 4, 5, 6};
        uint8_t x3d[22] = {0x3D, 0xFF, 0xFF};
        const uint8_t ack[] = {0x22, 0x00, 0x00, 0x12, 0x03};
        h.Feed(shortOne, sizeof shortOne, 1);
        h.Feed(unknown, sizeof unknown, 2);
        h.Feed(x3d, sizeof x3d, 3);
        unsigned modes = h.modeSends;
        h.Feed(ack, sizeof ack, 4);
        Check(h.buttons == 0 && !h.haveAcc && h.ackErrors == 1 && h.modeSends == modes + 1,
              "short, unknown and extension-only reports are ignored; a refused mode is sent again");
        h.Feed(ack, sizeof ack, 104);  // refused again 0.1 s later: not straight back (no ping-pong)
        h.Feed(ack, sizeof ack, 700);  // and 0.7 s later: again
        Check(h.modeSends == modes + 2, "a mode refused over and over is sent again at most twice a second",
              F("%u sends after 3 refusals", h.modeSends - modes));
    }
    // 11. The output reports are as WiiBrew lays them out.
    {
        Report r = ReadMem(true, 0x0016, 10);
        Check(r.len == 7 && r.b[0] == 0x17 && r.b[1] == 0x01 && r.b[2] == 0 && r.b[3] == 0 && r.b[4] == 0x16 && r.b[5] == 0 && r.b[6] == 10,
              "read memory: 17 [rumble] 00 00 16 00 0A");
        Report m = Out(OUT_MODE, false, {0x04, 0x31});
        Check(m.len == 3 && m.b[1] == 0x04 && m.b[2] == 0x31, "reporting mode: 12 04 31");
        Report s = Out(OUT_STATUS, true, {0x00});
        Check(s.len == 2 && s.b[1] == 0x01, "status request with the motor on: 15 01");
        Check(IsRemote(0x057E, 0x0306) && IsRemote(0x057E, 0x0330) && !IsRemote(0x057E, 0x2069) && !IsRemote(0x054C, 0x0306),
              "ids: 057E:0306 and 057E:0330 only");
    }
}

// The whole layer on its fake: threads, the game's copy, the pose by retrace, the log.
static bool WaitFor(bool (*cond)(WiimoteState&), WiimoteState* s, int ms) {
    for (int t = 0; t < ms; t += 10) {
        if (sdk_wiimote_read(0, s) && cond(*s)) return true;
        Sleep(10);
    }
    return false;
}

static int FakeRun(const char* logPath) {
    // Level and holding nothing; from retrace 100 rolled 20 right holding 2; from 200 rolled 20 left, tipped back
    // 30, holding 2 and Right (turbo).
    std::string env = "NICECRASH_WIIMOTE_FAKE=0,0@0;20,0,0100@100;-20,30,0102@200|silent@400";
    _putenv(env.c_str());
    _putenv((std::string("NICECRASH_WIIMOTE_LOG=") + logPath).c_str());
    WiimoteState s{};
    bool talk = WaitFor([](WiimoteState& w) { return w.haveAcc; }, &s, 2000);
    Check(talk, "the layer: the pretend remote talks within 2 s", sdk_wiimote_name(0) ? sdk_wiimote_name(0) : "(no name)");
    Check(talk && fabsf(RawSteer(s.acc)) < 0.03f && s.buttons == 0, "the layer: level, nothing held",
          F("steer %.3f buttons %04x", RawSteer(s.acc), s.buttons));
    Sleep(300);
    g_retrace = 150;
    bool right = WaitFor([](WiimoteState& w) { return w.buttons == 0x0100; }, &s, 1000);
    Check(right && fabsf(RawSteer(s.acc) - 0.684f) < 0.03f, "the layer: retrace 150, rolled 20 right holding 2",
          F("steer %.3f buttons %04x", RawSteer(s.acc), s.buttons));
    Sleep(300);  // each pose lasts a while in the log, so the replay's 10 ms reads can't pass it by
    g_retrace = 250;
    bool left = WaitFor([](WiimoteState& w) { return w.buttons == 0x0102; }, &s, 1000);
    Check(left && fabsf(RawSteer(s.acc) + 0.684f) < 0.03f && RawLean(s.acc) > 0.2f,
          "the layer: retrace 250, rolled 20 left, tipped back 30, holding 2 + Right",
          F("steer %.3f lean %.3f buttons %04x", RawSteer(s.acc), RawLean(s.acc), s.buttons));
    Sleep(300);
    sdk_wiimote_rumble(0, true);
    Sleep(100);
    sdk_wiimote_rumble(0, false);
    Sleep(100);
    // The remote goes silent (retrace 400, "|silent@400"): a stall keeps the last buttons and tilt for 1 s (day one:
    // Bluetooth stalls of 0.3-1 s in play), then the game gets no buttons and no tilt.
    g_retrace = 400;
    const DWORD t0 = GetTickCount();
    Sleep(600);
    WiimoteState held{};
    Check(sdk_wiimote_read(0, &held) && held.buttons == 0x0102 && held.haveAcc,
          "a stall: 0.6 s in, the last buttons and tilt are still there", F("buttons %04x tilt %d", held.buttons, held.haveAcc));
    bool cleared = WaitFor([](WiimoteState& w) { return w.buttons == 0 && !w.haveAcc; }, &s, 2000);
    const DWORD took = GetTickCount() - t0;
    WiimoteState after{};
    Check(cleared && took >= 900 && took < 1500 && sdk_wiimote_read(0, &after),
          "a remote that goes silent: no buttons and no tilt after about 1 s, still connected", F("%lu ms", (unsigned long)took));
    sdk_wiimote_shutdown();  // flushes the log
    // The log has both ways, the rumble reports among them.
    FILE* f = fopen(logPath, "r");
    int in = 0, out = 0, rumbleOn = 0;
    char line[512];
    while (f && fgets(line, sizeof line, f)) {
        if (strstr(line, " in0 ")) in++;
        if (strstr(line, " out0 ")) out++;
        if (strstr(line, " out0 10 01")) rumbleOn++;
    }
    if (f) fclose(f);
    // The fake's clock is GetTickCount's (~64 reports a second here, not 100).
    Check(in >= 10 && out >= 4 && rumbleOn == 1, "the log: reports both ways, one rumble-on report", F("%d in, %d out, %d rumble on", in, out, rumbleOn));
    return 0;
}

static int ReplayRun() {
    // Run by the first run with NICECRASH_WIIMOTE_REPLAY set to its log: the same poses come back, in order.
    WiimoteState s{};
    bool level = WaitFor([](WiimoteState& w) { return w.haveAcc; }, &s, 2000);
    Check(level && sdk_wiimote_name(0) && strstr(sdk_wiimote_name(0), "replay"), "replay: remote 1 is the replay");
    bool right = WaitFor([](WiimoteState& w) { return w.buttons == 0x0100; }, &s, 3000);
    Check(right && fabsf(RawSteer(s.acc) - 0.684f) < 0.03f, "replay: the right turn holding 2 comes back", F("steer %.3f", RawSteer(s.acc)));
    bool left = WaitFor([](WiimoteState& w) { return w.buttons == 0x0102; }, &s, 3000);
    Check(left && fabsf(RawSteer(s.acc) + 0.684f) < 0.03f, "replay: then the left turn holding 2 + Right", F("steer %.3f", RawSteer(s.acc)));
    printf("%s: %d ok, %d bad\n", g_bad ? "FAILED" : "PASSED", g_ok, g_bad);
    return g_bad ? 1 : 0;
}

// The Wii Remote page's steering settings (lib/wiiproto.h SteerZ) through the game's own steering
// (build/gamesrc/game/rjoy.cpp: Clamp1(-2 acc.z), then CalculateSteerResponse).
static float GameDead(float x, float dead) {
    const float k = 1 / (1 - dead);
    return x >= 0 ? std::min(1.5f, std::max(0.f, k * (x - dead))) : std::max(-1.5f, std::min(0.f, k * (x + dead)));
}
static float RawSteer(float accZ) {
    float x = -2 * accZ;
    x = x < -1 ? -1 : x > 1 ? 1 : x;
    return 0.5f * (GameDead(x - 0.05f, 0.1f) + GameDead(x + 0.05f, 0.1f));
}
static float SteerAt(float turnDeg, float lock, float dead, bool inv) {
    float acc[3];
    wiiproto::SidewaysAcc(turnDeg, 10, acc);
    return wiiproto::DeadOver(RawSteer(wiiproto::SteerZ(acc[2], lock, dead, inv)), 0.05f, 0.1f);  // what the truck gets
}
// What the truck gets (lib/wiiproto.h TruckSteer: rjoy's response, then physdriver's dead zone 0.05 and overshoot 0.1),
// the held level's lean, and which Nintendo paths are opened.
static void TruckChecks() {
    float from = -1, full = -1;
    for (int k = 1; k <= 10000 && full < 0; k++) {
        const float v = fabsf(wiiproto::TruckSteer(-k / 10000.f));
        if (from < 0 && v > 0) from = k / 10000.f;
        if (v >= 1) full = k / 10000.f;
    }
    Check(fabsf(from - 0.0642f) < 0.001f && fabsf(full - 0.4609f) < 0.001f, "truck steering: from |acc.z| 0.064, full at 0.461 (TC reader-94)",
          F("from %.4f, full %.4f", from, full));
    Check(wiiproto::TruckSteer(-0.3f) > 0 && wiiproto::TruckSteer(0.3f) < 0, "truck steering: acc.z below 0 steers right");
    float acc[3];
    wiiproto::SidewaysAcc(0, 35, acc);
    Check(fabsf(wiiproto::GameLeanFrom(acc, 35 / 57.2957795f)) < 0.001f && wiiproto::GameLean(acc) > 0.25f,
          "held level: held 35 degrees back, from 35 degrees the lean is nothing (the raw lean ~26% nose up)",
          F("raw %.3f", wiiproto::GameLean(acc)));
    const wchar_t* yes[] = {L"\\\\?\\hid#{00001124-0000-1000-8000-00805f9b34fb}_vid&0002057e_pid&0306#8&1&0&0000#{x}",
                            L"\\\\?\\hid#vid_057e&pid_0330#7&2&0&0000#{x}", L"\\\\?\\hid#vid_057e#odd#{x}"};
    const wchar_t* no[] = {L"\\\\?\\hid#{00001124-0000-1000-8000-00805f9b34fb}_vid&0002057e_pid&2009#8&1#{x}",
                           L"\\\\?\\hid#vid_057e&pid_2006#7&2#{x}", L"\\\\?\\hid#vid_045e&pid_0306#7&2#{x}"};
    bool ok = true;
    for (auto p : yes) ok &= wiihid::IsNintendoPath(wiihid::Lower(p));
    for (auto p : no) ok &= !wiihid::IsNintendoPath(wiihid::Lower(p));
    Check(ok, "paths: Wii Remotes (0306, 0330, or no product id named) are opened; Switch pads and other vendors never");
}

// DirectInput lists a paired remote as a pad; sdk/input.cpp leaves it to the Wii Remote layer.
static void PadChecks() {
    Check(wiiproto::IsRemoteProduct(0x0306057E) && wiiproto::IsRemoteProduct(0x0330057E) && !wiiproto::IsRemoteProduct(0x2009057E) &&
              !wiiproto::IsRemoteProduct(0x1803007B) && !wiiproto::IsRemoteProduct(0x057E0306),
          "DirectInput's product id: a Wii Remote (0306, 0330) is told from a Switch pad, a DolphinBar in mode 3 and a swapped id");
}

static void SteeringSettingChecks() {
    bool same = true;
    for (float z = -1.5f; z <= 1.5f; z += 0.01f) same &= wiiproto::SteerZ(z, 27, 0, false) == z;
    Check(same, "steering settings: the Wii's (27, no extra dead zone, not inverted) leave acc.z exactly as it is");
    Check(SteerAt(27.5f, 27, 0, false) >= 1 && SteerAt(27.3f, 27, 0, false) < 1 && SteerAt(20, 27, 0, false) < 0.8f,
          "steering: the truck fully turned at 27.4 degrees, as on the Wii",
          F("%.3f at 27.5, %.3f at 27.3, %.3f at 20", SteerAt(27.5f, 27, 0, false), SteerAt(27.3f, 27, 0, false), SteerAt(20, 27, 0, false)));
    Check(SteerAt(30.05f, 30, 0, false) >= 1 && SteerAt(29.8f, 30, 0, false) < 1, "full steering at 30: fully turned at 30 degrees",
          F("%.3f at 29.8", SteerAt(29.8f, 30, 0, false)));
    Check(fabsf(SteerAt(45.05f, 45, 0, false) - 1) < 0.01f && SteerAt(30, 45, 0, false) < 0.8f && SteerAt(30, 45, 0, false) > 0.5f,
          "full steering at 45: full at 45 degrees, about two thirds at 30", F("%.3f at 45, %.3f at 30", SteerAt(45, 45, 0, false), SteerAt(30, 45, 0, false)));
    Check(fabsf(SteerAt(20.05f, 20, 0, false) - 1) < 0.01f && fabsf(SteerAt(-20.05f, 20, 0, false) + 1) < 0.01f, "full steering at 20: full both ways at 20");
    Check(SteerAt(5, 27, 2.5f, false) == 0 && SteerAt(5, 27, 0, false) > 0 && SteerAt(-5, 27, 2.5f, false) == 0,
          "an extra dead zone of 2.5 degrees: 5 degrees does nothing (it steered without)",
          F("%.3f with, %.3f without", SteerAt(5, 27, 2.5f, false), SteerAt(5, 27, 0, false)));
    Check(fabsf(SteerAt(30.05f, 27.5f, 2.5f, false) - 1) < 0.01f && SteerAt(29.8f, 27.5f, 2.5f, false) < 1,
          "with that dead zone, full lock moves out by the same 2.5 degrees");
    Check(fabsf(SteerAt(15, 30, 0, true) + SteerAt(15, 30, 0, false)) < 1e-5f && SteerAt(15, 30, 0, true) < 0,
          "invert: the same turn steers the other way");
    Check(fabsf(wiiproto::SteerZ(-2.0f, 27, 1, false)) > 1.5f, "a shake past 1 g keeps its size (the air spin's swing)");
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc > 1 && !strcmp(argv[1], "--replay")) return ReplayRun();
    ProtocolChecks();
    SteeringSettingChecks();
    TruckChecks();
    PadChecks();
    char tmp[MAX_PATH], logPath[MAX_PATH];
    GetTempPathA(sizeof tmp, tmp);
    snprintf(logPath, sizeof logPath, "%swiimote_test_%lu.log", tmp, GetCurrentProcessId());
    FakeRun(logPath);
    // The replay, in a second run of this program (the layer starts once per process).
    char self[MAX_PATH];
    GetModuleFileNameA(nullptr, self, sizeof self);
    std::string cmd = std::string("\"") + self + "\" --replay";
    _putenv("NICECRASH_WIIMOTE_FAKE=");
    _putenv("NICECRASH_WIIMOTE_LOG=");
    _putenv((std::string("NICECRASH_WIIMOTE_REPLAY=") + logPath).c_str());
    fflush(stdout);
    STARTUPINFOA si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    DWORD rc = 1;
    if (CreateProcessA(nullptr, &cmd[0], nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, 20000);
        GetExitCodeProcess(pi.hProcess, &rc);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
    Check(rc == 0, "replay run", F("exit %lu", rc));
    DeleteFileA(logPath);
    printf("%s: %d ok, %d bad\n", g_bad ? "FAILED" : "PASSED", g_ok, g_bad);
    return g_bad ? 1 : 0;
}
