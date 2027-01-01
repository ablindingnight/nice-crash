// sdk/wiimote.cpp's real device path with pretend HID devices (NICECRASH_WIIMOTE_FAKEHID): Bluetooth remotes, DolphinBar
// slots with and without a remote, remotes that take only some write ways, stalls, hangs and unplugging. Nothing real
// is opened. Each case runs in a child of this program (the layer starts once per process).
//   zig c++ -target x86_64-windows-gnu -std=c++17 -I lib -I sdk tools/tests/wiimote_hid_test.cpp sdk/wiimote.cpp -o wiimote_hid_test.exe
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdarg>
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
bool sdk_wiimote_fakehid_counts(int k, unsigned c[5]);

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
    unsigned c[5] = {};
    sdk_wiimote_fakehid_counts(k, c);
    return c[which];
}
enum { OPENS, SETS, WRITES, KEEPALIVES, AFTERCLOSE };

static int Case(const char* name) {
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
    printf("%s: %d ok, %d bad\n", g_bad ? "FAILED" : "PASSED", g_ok, g_bad);
    return g_bad ? 1 : 0;
}
