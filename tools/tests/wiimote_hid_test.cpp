// sdk/wiimote.cpp's real device path with pretend HID devices (NICECRASH_WIIMOTE_FAKEHID): Bluetooth remotes, DolphinBar
// slots with and without a remote, remotes that take only some write ways, stalls, hangs and unplugging. Nothing real
// is opened. Each case runs in a child of this program (the layer starts once per process).
//   zig c++ -target x86_64-windows-gnu -std=c++17 -I lib -I sdk tools/tests/wiimote_hid_test.cpp sdk/wiimote.cpp -o wiimote_hid_test.exe
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdarg>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "wiimote.h"
#include "wiiproto.h"

static volatile unsigned g_retrace;
typedef unsigned int u32;
u32 sdk_vi_retrace_count() { return g_retrace; }
bool sdk_vi_no_real_input() { return true; }
bool sdk_wiimote_fakehid_counts(int k, unsigned c[7]);
unsigned sdk_wiimote_fakehid_led(int k);

static int g_bad, g_ok;
static void Check(bool ok, const char* what, const std::string& detail = "") {
    printf("%s %s%s%s\n", ok ? "ok " : "BAD", what, detail.empty() ? "" : ": ", detail.c_str());
    (ok ? g_ok : g_bad)++;
}
static std::string F(const char* fmt, ...) {
    char b[512];
    va_list a;
    va_start(a, fmt);
    vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    return b;
}

// ---- The child's side ----
static std::string g_errPath;
// Lines of this child's stderr (the layer's messages) that contain `what`.
static int Said(const char* what) {
    fflush(stderr);
    FILE* f = fopen(g_errPath.c_str(), "rb");
    if (!f) return -1;
    int n = 0;
    char line[1024];
    while (fgets(line, sizeof line, f))
        if (strstr(line, what)) n++;
    fclose(f);
    return n;
}
static bool Connected(int chan) {
    WiimoteState s{};
    return sdk_wiimote_read(chan, &s);
}
// Waits up to ms for remote `chan` to be (or not be) connected; the ms it took, or -1.
static int WaitConnected(int chan, bool want, int ms) {
    const DWORD t0 = GetTickCount();
    while ((int)(GetTickCount() - t0) < ms) {
        if (Connected(chan) == want) return (int)(GetTickCount() - t0);
        Sleep(20);
    }
    return -1;
}
static unsigned Count(int k, int which) {
    unsigned c[7] = {};
    sdk_wiimote_fakehid_counts(k, c);
    return c[which];
}
enum { OPENS, SETS, WRITES, KEEPALIVES, AFTERCLOSE, MOTOR, STREAMING };
// closerace: the motor on and off every 2 ms until *p (a WINAPI function, for the 32-bit build).
static DWORD WINAPI Flicker(LPVOID p) {
    for (int k = 0; !static_cast<std::atomic<bool>*>(p)->load(); k++) sdk_wiimote_rumble(0, k & 1), Sleep(2);
    return 0;
}

static DWORD g_t0;  // when the layer started (as the pretend devices' times count)

static int Case(const char* name) {
    g_t0 = GetTickCount();
    sdk_wiimote_start();
    if (!strcmp(name, "bt")) {  // one Bluetooth remote: found as remote 1
        const int t = WaitConnected(0, true, 4000);
        Check(t >= 0, "a pretend Bluetooth remote becomes remote 1", F("%d ms", t));
        Check(sdk_wiimote_name(0) && !strcmp(sdk_wiimote_name(0), "Wii Remote"), "it is named \"Wii Remote\"");
    } else if (!strcmp(name, "setonly")) {  // a remote that takes only HidD_SetOutputReport, gone at 3 s, back at 3.5 s
        Check(WaitConnected(0, true, 5000) >= 0, "a SET-only remote becomes remote 1");
        Check(WaitConnected(0, false, 4000) >= 0, "it goes at 3 s");
        const int t = WaitConnected(0, true, 8000);
        Check(t >= 0, "a SET-only remote comes back after it went (second reader A)", F("%d ms after it went", t));
        Check(Said("takes no writes") == 0, "and the log never says it takes no writes", F("%d lines", Said("takes no writes")));
    } else if (!strcmp(name, "setread") || !strcmp(name, "bt31")) {
        // setread: answers only to HidD_SetOutputReport, its first reads failing for 1.5 s (still coming up): found
        // once they work (the SET try was kept as used up). bt31: over Bluetooth, writes of the exact size fail with 31
        // and the padded size answers: connected, not called an empty DolphinBar slot (both a reviewer's finds).
        const int t = WaitConnected(0, true, 6500);
        Check(t >= 0 && Said("no remote in it") == 0, F("%s: connected", name).c_str(), F("in %d ms, SET calls %u", t, Count(0, SETS)));
    } else if (!strcmp(name, "twoclose")) {
        // Two remotes buzzing at the quit, the first one's HidD_SetOutputReport never returning from 1.5 s: the second
        // still gets its motor off and stops streaming (a reviewer's find: one thread wrote to every remote in turn).
        Check(WaitConnected(0, true, 1500) >= 0 && WaitConnected(1, true, 1500) >= 0, "two remotes at the quit: both connected");
        while (GetTickCount() - g_t0 < 1150) Sleep(5);
        sdk_wiimote_rumble(0, true);
        sdk_wiimote_rumble(1, true);
        Sleep(180);
        Check(Count(0, MOTOR) && Count(1, MOTOR), "both motors on");
        while (GetTickCount() - g_t0 < 1700) Sleep(5);
        const DWORD q0 = GetTickCount();
        sdk_wiimote_shutdown();
        Check(GetTickCount() - q0 <= 1600, "the quit still returns within 1.6 s", F("%lu ms", GetTickCount() - q0));
        Check(!Count(1, MOTOR) && !Count(1, STREAMING), "the second remote is quiet though the first hangs",
              F("motor %u, streaming %u", Count(1, MOTOR), Count(1, STREAMING)));
    } else if (!strcmp(name, "swap")) {
        // Two players, both lose contact, and the second comes back first: it is player 1 now (light 1), the other
        // player 2. This pins the rule as it is (numbers by who answers first), so a lone remote is always player 1;
        // the known-issues line tells players to trade remotes. Both players must be back before the check.
        Check(WaitConnected(0, true, 1500) >= 0 && WaitConnected(1, true, 3000) >= 0, "swap: two players before both go");
        Check(WaitConnected(0, false, 4000) >= 0 && WaitConnected(1, false, 1500) >= 0, "both gone");
        Check(WaitConnected(0, true, 9000) >= 0 && WaitConnected(1, true, 8000) >= 0, "both back, the second first");
        Sleep(250);
        Check(sdk_wiimote_fakehid_led(1) == 0x10 && sdk_wiimote_fakehid_led(0) == 0x20, "the one back first is player 1 (the rule as it is)",
              F("lights %02X, %02X", sdk_wiimote_fakehid_led(0), sdk_wiimote_fakehid_led(1)));
    } else if (!strcmp(name, "twostalls")) {
        // Writes time out at 2-2.6 s and 12-12.8 s (a battery request in each), the remote's reports going on between:
        // each is a passing stall, not 3 s of timeouts (second reader B: the second counted from the first).
        Check(WaitConnected(0, true, 3000) >= 0, "two stalls: remote 1 is there");
        while (GetTickCount() - g_t0 < 2100) Sleep(10);
        sdk_wiimote_ask_status(0);
        while (GetTickCount() - g_t0 < 12300) Sleep(10);  // over 10 s after the first (one request every 10 s)
        sdk_wiimote_ask_status(0);
        while (GetTickCount() - g_t0 < 14000) Sleep(10);
        Check(Connected(0) && sdk_wiimote_drops(0) == 0, "two stalls 10 s apart: still remote 1, never dropped", F("drops %u", sdk_wiimote_drops(0)));
    } else if (!strcmp(name, "longstall")) {  // writes time out from 2 s for good: dropped after about 3 s of it
        Check(WaitConnected(0, true, 3000) >= 0, "a long stall: remote 1 is there");
        while (GetTickCount() - g_t0 < 2100) Sleep(10);
        sdk_wiimote_rumble(0, true);  // a write every 100 ms from here (the motor's state is said again)
        const int t = WaitConnected(0, false, 6000);
        Check(t >= 2500 && t <= 4500, "writes timing out for good: dropped after about 3 s", F("%d ms after the first", t));
    } else if (!strcmp(name, "stuckquit") || !strcmp(name, "stuckrun")) {
        // A SET-only remote whose HidD_SetOutputReport never returns from 3 s. stuckrun: the remote's own thread is the
        // one stuck (a rumble write); stuckquit: the exit's own write is (a reviewer found: the quit could hang for good).
        Check(WaitConnected(0, true, 3000) >= 0, "stuck SET: remote 1 is there");
        while (GetTickCount() - g_t0 < 3100) Sleep(10);
        if (!strcmp(name, "stuckrun")) sdk_wiimote_rumble(0, true);
        Sleep(400);
        const DWORD q0 = GetTickCount();
        sdk_wiimote_shutdown();
        const int q = (int)(GetTickCount() - q0);
        Check(q <= 1600, F("%s: the exit returns within 1.6 s", name).c_str(), F("%d ms", q));
    } else if (!strcmp(name, "closerace")) {
        // The motor switched on and off every 2 ms around the quit (the remote's thread writing all the while): after
        // the quit's own write nothing more reaches the remote, whose motor is off and which no longer streams.
        Check(WaitConnected(0, true, 3000) >= 0, "quit race: remote 1 is there");
        Check(Count(0, STREAMING) == 1, "it streams while playing");
        std::atomic<bool> stop{false};
        HANDLE t = CreateThread(nullptr, 0, Flicker, (LPVOID)&stop, 0, nullptr);
        Sleep(500);
        sdk_wiimote_shutdown();
        Sleep(800);
        stop = true;
        WaitForSingleObject(t, 1000);
        Check(Count(0, AFTERCLOSE) <= 1, "after the quit's own write, nothing more reached the remote", F("%u writes", Count(0, AFTERCLOSE)));
        Check(Count(0, MOTOR) == 0 && Count(0, STREAMING) == 0, "its motor is off and it no longer streams",
              F("motor %u, streaming %u", Count(0, MOTOR), Count(0, STREAMING)));
    } else if (!strcmp(name, "keepalive")) {
        // Idle 4 s: about one 0x10 a second. Then (usb) the slot's remote switched off at 5 s: writes fail with 31 and
        // reads just wait; the keep-alive notices within about 1.5 s (without it, only the 6 s silence rule did).
        Check(WaitConnected(0, true, 3000) >= 0, "keep-alive: remote 1 is there");
        while (GetTickCount() - g_t0 < 4800) Sleep(10);
        const unsigned k = Count(0, KEEPALIVES);
        Check(k >= 3 && k <= 5, "idle, a keep-alive about once a second", F("%u in the first 4.8 s", k));
        const int t = WaitConnected(0, false, 6000);
        Check(t >= 0 && t <= 1800, "switched off behind a DolphinBar slot: dropped by the keep-alive's write", F("%d ms after 4.8 s", t));
        Check(sdk_wiimote_drops(0) == 1, "and counted as gone (the race pauses)");
    } else if (!strcmp(name, "bar")) {
        // A DolphinBar in mode 4: four 057E:0306 slots named "Mayflash Wiimote PC Adapter", a remote in slot 1 only
        // (the other three fail every write with 31), the whole bar unplugged at 8 s. Device 4 is a mode-3 gamepad
        // (0079:1803): never taken for a remote.
        Check(WaitConnected(0, true, 3000) >= 0, "bar: the remote in slot 1 becomes remote 1");
        Check(sdk_wiimote_name(0) && !strcmp(sdk_wiimote_name(0), "Wii Remote (DolphinBar)"), "named by its parent: \"Wii Remote (DolphinBar)\"");
        while (GetTickCount() - g_t0 < 7800) Sleep(10);
        Check(Said("its device \"Mayflash Wiimote PC Adapter\"") == 4,  // by now every slot was looked at a few times
              "each slot's device name said once", F("%d", Said("its device \"Mayflash Wiimote PC Adapter\"")));
        Check(Connected(0) && !Connected(1) && !Connected(2) && !Connected(3), "only the slot with a remote is counted");
        unsigned sets = 0, opens[3];
        for (int k = 1; k <= 3; k++) sets += Count(k, SETS), opens[k - 1] = Count(k, OPENS);
        Check(sets == 0, "an empty slot gets no HidD_SetOutputReport", F("%u calls", sets));
        Check(opens[0] >= 3 && opens[0] <= 6 && opens[2] >= 3 && opens[2] <= 6, "empty slots looked at again about every 2 s",
              F("opened %u, %u, %u times in 7.8 s", opens[0], opens[1], opens[2]));
        Check(Said("no remote in it") == 3, "each empty slot said once in the log", F("%d lines", Said("no remote in it")));
        Check(Said("takes no writes") == 0 && Said("given up") == 0, "and nothing else said about them");
        Check(Count(4, OPENS) == 0 && Count(4, WRITES) == 0, "the mode-3 gamepad is never opened as a remote");
        Check(sdk_wiimote_bar_mode3(), "and it is seen as a DolphinBar in mode 3 (the pages' hint)");
        const int t = WaitConnected(0, false, 4000);
        Check(t >= 0 && t <= 1800, "the bar unplugged: remote 1 dropped at once", F("%d ms after 7.8 s", t));
        Check(sdk_wiimote_drops(0) == 1, "counted as gone once (the race pauses)", F("%u", sdk_wiimote_drops(0)));
        Sleep(3000);
        Check(!Connected(0) && !Connected(1), "and nothing comes back while it is unplugged");
    } else if (!strcmp(name, "readfail")) {
        // Reads fail for the first 1.5 s (a remote still coming up): tried again at the usual pace, not in 30 s.
        const int t = WaitConnected(0, true, 9000);
        Check(t >= 1500 && t <= 6500, "a remote whose first reads failed is found within a few seconds", F("%d ms", t));
    } else if (!strcmp(name, "silent30")) {  // takes writes, never answers: said once, then tried every 30 s
        Sleep(20000);
        Check(!Connected(0), "a device that takes writes and never answers is no remote");
        Check(Count(0, OPENS) <= 2, "tried again only every 30 s", F("opened %u times in 20 s", Count(0, OPENS)));
        Check(Said("given up") <= 1 && Said("] trying 057E") <= 1, "and said once", F("%d, %d", Said("given up"), Said("] trying 057E")));
    } else if (!strcmp(name, "usbplain")) {  // a USB remote whose parent isn't named as a DolphinBar
        Check(WaitConnected(0, true, 3000) >= 0 && sdk_wiimote_name(0) && !strcmp(sdk_wiimote_name(0), "Wii Remote (USB)"),
              "an unnamed USB remote is \"Wii Remote (USB)\", not called a DolphinBar", sdk_wiimote_name(0) ? sdk_wiimote_name(0) : "none");
    } else if (!strcmp(name, "mode3")) {  // device 0 a bar in mode 3, device 1 a generic pad with the same ids
        Sleep(2500);
        Check(sdk_wiimote_bar_mode3() == (getenv("NICECRASH_TEST_BAR3") != nullptr), "mode 3: the hint only for a pad named as a DolphinBar");
        Check(Count(0, OPENS) == 0 && !Connected(0), "and neither is opened as a remote");
    } else if (!strcmp(name, "noset")) {  // SET is never tried (device 0: a USB slot; with err=1, after another error)
        Sleep(5000);
        Check(Count(0, SETS) == 0, "no HidD_SetOutputReport", F("%u calls", Count(0, SETS)));
    } else if (!strcmp(name, "nokeepset")) {
        Check(WaitConnected(0, true, 3000) >= 0, "SET-only: remote 1 is there");
        const unsigned k0 = Count(0, KEEPALIVES);
        Sleep(5000);
        Check(Count(0, KEEPALIVES) == k0, "no keep-alive by HidD_SetOutputReport", F("%u in 5 s", Count(0, KEEPALIVES) - k0));
    } else if (!strcmp(name, "heldback")) {
        // A SET-only remote whose write from 2.6 s returns only at 12 s; reports stop meanwhile. Counted as gone by the
        // game's read, once; when the write returns its thread lets the device go, and it is found again as remote 1
        // (not left as a device nobody reads).
        Check(WaitConnected(0, true, 2500) >= 0, "held back: remote 1 is there");
        while (GetTickCount() - g_t0 < 2700) Sleep(10);
        sdk_wiimote_rumble(0, true);  // a write in the block span
        const int t = WaitConnected(0, false, 12000);  // about 7 s after the last report, some 10 s in
        Check(t >= 0, "then counted as gone", F("%d ms later", t));
        Check(WaitConnected(0, true, 12000) >= 0 && sdk_wiimote_drops(0) == 1, "and back as remote 1, gone once",
              F("drops %u", sdk_wiimote_drops(0)));
    } else if (!strcmp(name, "heldup")) {  // the worker held up in a stuck write: the game's read still ages
        WaitConnected(0, true, 3000);
        while (GetTickCount() - g_t0 < 2600) Sleep(10);
        sdk_wiimote_rumble(0, true);  // a write after 2500: the worker waits in it for good
        Sleep(2000);
        WiimoteState s{};
        const bool on = sdk_wiimote_read(0, &s);
        Check(on && s.ageMs >= 1000 && !s.haveAcc && s.buttons == 0, "a worker held up in a write: the read ages by the game's clock",
              F("connected %d, age %u ms, tilt %d", on, s.ageMs, s.haveAcc));
        // Still held up 7 s after its last report: counted as gone, once, so the race pauses (a reader's find: it
        // stayed "connected" with no input for good).
        while (GetTickCount() - g_t0 < 10500) Sleep(10);
        Check(!sdk_wiimote_read(0, &s) && sdk_wiimote_drops(0) == 1, "and 7 s on it is counted as gone, once",
              F("connected %d, drops %u", sdk_wiimote_read(0, &s), sdk_wiimote_drops(0)));
    } else if (!strcmp(name, "nostatus")) {  // motion reports forever, never a status reply
        Sleep(9000);
        Check(!Connected(0), "reports without a status reply get no player number");
        Check(Said("given up") == 1 && Count(0, OPENS) == 1, "and it is let go, said once, and left for 30 s",
              F("given up %d, opened %u", Said("given up"), Count(0, OPENS)));
    } else {
        printf("unknown case %s\n", name);
        return 2;
    }
    return g_bad ? 1 : 0;
}

// ---- The parent's side ----
static void Run(const char* name, const char* spec, DWORD ms = 30000) {
    char self[MAX_PATH], tmp[MAX_PATH];
    GetModuleFileNameA(nullptr, self, sizeof self);
    GetTempPathA(sizeof tmp, tmp);
    const std::string err = F("%swiimote_hid_%s_%lu.txt", tmp, name, GetCurrentProcessId());
    SetEnvironmentVariableA("NICECRASH_WIIMOTE_FAKEHID", spec);
    SetEnvironmentVariableA("NICECRASH_TEST_ERRLOG", err.c_str());
    std::string cmd = std::string("\"") + self + "\" --case " + name;
    fflush(stdout);
    STARTUPINFOA si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    DWORD rc = 99;
    if (CreateProcessA(nullptr, &cmd[0], nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) {
        if (WaitForSingleObject(pi.hProcess, ms) != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 98);
        GetExitCodeProcess(pi.hProcess, &rc);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
    Check(rc == 0, F("case %s", name).c_str(), F("exit %lu; its messages: %s", rc, err.c_str()));
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc > 2 && !strcmp(argv[1], "--case")) {
        char e[MAX_PATH] = {};
        GetEnvironmentVariableA("NICECRASH_TEST_ERRLOG", e, sizeof e);
        g_errPath = e;
        if (*e) freopen(e, "w", stderr);
        setvbuf(stderr, nullptr, _IONBF, 0);
        const int rc = Case(argv[2]);
        fflush(stdout);
        _exit(rc);  // not through the layer's threads' teardown
    }
    Run("bt", "ways=eps");
    Run("setonly", "ways=s,gone=3000-3600,unlist=3000-3600");
    SetEnvironmentVariableA("NICECRASH_WIIMOTE_WRITE", "set");
    Run("setonly", "ways=s,gone=3000-3600,unlist=3000-3600");  // the same, with the way forced
    SetEnvironmentVariableA("NICECRASH_WIIMOTE_WRITE", nullptr);
    Run("twoclose", "ways=s,stuck=1500;ways=e");
    Run("swap", "ways=e,gone=3500-9500,unlist=3500-9500;pid=0330,ways=p,unlist=0-1200,gone=3500-5400");
    Run("setread", "ways=s,readfail=0-1500");
    Run("bt31", "ways=p,err=31");
    Run("twostalls", "ways=eps,stall=2000-2600,stall2=12000-12800");
    Run("longstall", "ways=eps,stall=2000-60000");
    Run("stuckrun", "ways=s,stuck=3000", 15000);
    Run("stuckquit", "ways=s,stuck=3000", 15000);
    for (int k = 0; k < 3; k++) Run("closerace", "ways=eps");
    Run("readfail", "ways=eps,readfail=0-1500");
    Run("usbplain", "usb=1,ways=eps");
    Run("heldup", "ways=s,stuck=2500");
    Run("nokeepset", "ways=s");  // a SET-only remote idle for 5 s gets no keep-alive
    Run("heldback", "ways=s,block=2600-12000");  // the same, with a write that comes back at last at 12 s
    Run("nostatus", "ways=eps,nostatus=1");
    Run("noset", "usb=1,ways=s");           // behind a USB slot (a Plus shows as 0306 there)
    Run("noset", "ways=s,err=1");           // after an error that isn't about size
    Run("mode3", "usb=1,vid=0079,pid=1803,name=USB Gamepad");
    SetEnvironmentVariableA("NICECRASH_TEST_BAR3", "1");
    Run("mode3", "usb=1,vid=0079,pid=1803,name=Mayflash DolphinBar");
    SetEnvironmentVariableA("NICECRASH_TEST_BAR3", nullptr);
    Run("silent30", "ways=eps,silent=1");
    Run("keepalive", "usb=1,name=Mayflash Wiimote PC Adapter,ways=eps,gone=5000-60000");
    {
        const char* slot = "usb=1,name=Mayflash Wiimote PC Adapter,ways=eps,gone=8000-60000,unlist=8000-60000";
        const std::string bar = F("%s;%s,remote=0;%s,remote=0;%s,remote=0;usb=1,vid=0079,pid=1803,name=Mayflash DolphinBar,unlist=8000-60000",
                                  slot, slot, slot, slot);
        Run("bar", bar.c_str());
    }
    printf("%s: %d ok, %d bad\n", g_bad ? "FAILED" : "PASSED", g_ok, g_bad);
    return g_bad ? 1 : 0;
}
