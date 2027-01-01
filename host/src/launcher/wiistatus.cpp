// See wiistatus.h.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "wiistatus.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

#include "wiihid.h"
#include "wiiproto.h"

namespace {

std::mutex g_mu;
std::vector<WiiRemoteSeen> g_seen;
std::atomic<ULONGLONG> g_wantedAt{0};
std::atomic<bool> g_looked{false};
std::atomic<bool> g_mode3{false};  // the last look saw a DolphinBar in mode 3
std::wstring g_livePath;  // the first remote that answered the last look (real remotes only)
std::atomic<ULONGLONG> g_liveWantedAt{0};
// wiistatus_stop: no more looks or live stretches until the page asks again; g_busy while one runs (set before
// g_stopped is checked, so a stop that finds it false knows none will start).
std::atomic<bool> g_stopped{false}, g_busy{false};
std::atomic<ULONGLONG> g_rumbleUntil{0};  // the page's Rumble button: the motor is on until then

// The motor, from the page's Rumble button: on for its 0.4 s, then off (each change is one report).
void RumbleStep(wiiproto::Remote& p) { p.SetRumble(GetTickCount64() < g_rumbleUntil); }
WiiLive g_live;

// The status reply within 400 ms (other reports are skipped). False when none came.
bool WaitStatus(HANDLE h, HANDLE ev, USHORT inLen, WiiRemoteSeen* r) {
    const ULONGLONG until = GetTickCount64() + 400;
    while (GetTickCount64() < until) {
        uint8_t in[256];
        DWORD got = 0;
        OVERLAPPED ro{};
        ro.hEvent = ev;
        ResetEvent(ev);
        const DWORD cap = inLen && inLen <= sizeof in ? inLen : sizeof in;
        if (!ReadFile(h, in, cap, &got, &ro)) {
            if (GetLastError() != ERROR_IO_PENDING) return false;
            const ULONGLONG now = GetTickCount64();
            const DWORD left = now < until ? (DWORD)(until - now) : 0;  // worked out once: never a wrapped wait
            if (WaitForSingleObject(ev, left) != WAIT_OBJECT_0) CancelIo(h);
            if (!GetOverlappedResult(h, &ro, &got, TRUE)) return false;
        }
        if (got >= 7 && in[0] == wiiproto::IN_STATUS) {
            r->answers = true;
            r->battery = in[6];
            r->low = (in[3] & 1) != 0;
            return true;
        }
    }
    return false;
}

// One status request, down the game's ladder (lib/wiihid.h) until the remote answers: the report's own size, padded,
// then HidD_SetOutputReport (never on a 0330, which that call switches off; and, having no time limit, tried once per
// path, as in the game: one that came back within a second gives its try back). The way that answered is tried first
// next time. The motor bit is off: the launcher looks only while no game is running, so it cuts no game's rumble.
// Per path (the look's thread only): a second remote may take another way, and must not change the first's (a
// reviewer found Try it opened a SET-only remote with the other's way and skipped its SET).
struct PathWrite {
    std::wstring path;
    int good = -1;          // the way that last answered, or -1
    bool triedSet = false;  // HidD_SetOutputReport tried once already
};
PathWrite& ForPath(const std::wstring& path) {
    static std::vector<PathWrite> ways;
    for (PathWrite& e : ways)
        if (!_wcsicmp(e.path.c_str(), path.c_str())) return e;
    ways.push_back({path});
    return ways.back();
}
void Ask(const std::wstring& path, HANDLE h, USHORT outLen, USHORT inLen, bool plus, WiiRemoteSeen* r) {
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const wiiproto::Report q = wiiproto::Out(wiiproto::OUT_STATUS, false, {0x00});
    PathWrite& pw = ForPath(path);
    int order[wiihid::kWays + 1], n = 0;
    if (wiihid::WayAllowed(pw.good, plus)) order[n++] = pw.good;
    for (int w = 0; w < wiihid::kWays; w++)
        if (w != pw.good) order[n++] = w;
    for (int k = 0; !g_stopped && k < n && !r->answers; k++) {  // stopped (Play, or the launcher closing): no more writes
        const int w = order[k];
        DWORD err = 0;
        if (!wiihid::WayAllowed(w, plus)) continue;
        if (w == wiihid::SET) {
            if (pw.triedSet && pw.good != wiihid::SET) continue;
            pw.triedSet = true;
        }
        const ULONGLONG start = GetTickCount64();
        const bool sent = wiihid::WriteWay(h, ev, q, outLen, w, plus, &err, 300);
        // A fast SET whose status reply was lost must not keep the path from its only way until the launcher
        // restarts (a reviewer's find).
        if (w == wiihid::SET && GetTickCount64() - start < 1000) pw.triedSet = false;
        if (sent) {
            if (WaitStatus(h, ev, inLen, r)) pw.good = w;
        } else if (wiihid::GoneError(err) || (err == ERROR_GEN_FAILURE && !wiihid::IsBluetoothPath(wiihid::Lower(path)))) {
            break;  // gone, or an empty DolphinBar slot: no other way is tried (as in the game)
        }
    }
    CloseHandle(ev);
}

void Look() {
    std::vector<WiiRemoteSeen> seen;
    std::wstring livePath;
    if (getenv("NICECRASH_WIIMOTE_FAKE")) {
        // "lowbat" in it: a low battery; "silent" (pictures of the page only, not the game's form): paired, not answering.
        const char* f = getenv("NICECRASH_WIIMOTE_FAKE");
        const bool low = strstr(f, "lowbat") != nullptr, silent = strstr(f, "silent") != nullptr;
        if (!strstr(f, "none")) seen.push_back({L"Wii Remote (pretend)", !silent, silent ? -1 : low ? 0x20 : 0xC8, low});  // "none": no remote
        if (strstr(f, "two")) seen.push_back({L"Wii Remote (DolphinBar)", true, 0x50, false});  // pictures: a second, half full
    } else if (wiihid::Hid().ok) {
        const std::vector<std::wstring> all = wiihid::ListPaths();
        bool mode3 = false;  // a DolphinBar in mode 3 (a gamepad): the page says how to switch it (lib/wiihid.h IsBarInMode3)
        for (const std::wstring& path : all)
            if (wiihid::IsMode3Path(wiihid::Lower(path)) && wiihid::IsBarInMode3(path)) mode3 = true;
        g_mode3 = mode3;
        for (const std::wstring& path : all) {
            if (g_stopped || seen.size() >= 8) break;  // nor another remote
            const std::wstring low = wiihid::Lower(path);
            if (!wiihid::IsNintendoPath(low)) continue;  // only Nintendo's devices are opened
            HANDLE h = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                   FILE_FLAG_OVERLAPPED, nullptr);
            if (h == INVALID_HANDLE_VALUE) continue;
            wiihid::Attributes a{};
            a.Size = sizeof a;
            if (wiihid::Hid().GetAttributes(h, &a) && wiiproto::IsRemote(a.VendorID, a.ProductID) && !wiihid::NotARemote(h)) {
                const bool bt = wiihid::IsBluetoothPath(low);  // the game's test (sdk/wiimote.cpp)
                // "Wii Remote" for every kind (0306 is also an early Wii Remote Plus, and any remote on a DolphinBar); a
                // USB slot is a DolphinBar's when its parent says so (the game's test, lib/wiihid.h ParentBusDesc).
                WiiRemoteSeen r{bt ? L"Wii Remote" : wiihid::IsDolphinBarDesc(wiihid::ParentBusDesc(path)) ? L"Wii Remote (DolphinBar)" : L"Wii Remote (USB)",
                                false, -1, false};
                USHORT inLen = 0, outLen = 0;
                wiihid::ReportSizes(h, &inLen, &outLen);
                // Never HidD_SetOutputReport on a USB slot either: a DolphinBar shows a Plus as 0306 (the game's and
                // Try it's rule; a reviewer found Look still could).
                Ask(path, h, outLen ? outLen : 22, inLen ? inLen : 22, !bt || a.ProductID == wiiproto::kRemotePlus, &r);
                // A DolphinBar lists its 4 slots with or without a remote: an empty slot (no answer) is not a remote.
                if (bt || r.answers) seen.push_back(r);
                if (r.answers && livePath.empty()) livePath = path;
            }
            CloseHandle(h);
        }
    }
    std::lock_guard<std::mutex> l(g_mu);
    g_seen = seen;
    g_livePath = livePath;
    g_looked = true;
}

bool LiveWanted() { return !g_stopped && GetTickCount64() - g_liveWantedAt < 1000; }

// Publishes the protocol's tilt and buttons, and counts the data reports a second. `fresh`: tilt came within the last
// second (the game keeps a remote's last tilt that long through a Bluetooth stall, sdk/wiimote.cpp). Decided once
// per loop, here: two answers in one loop made the page flicker between the gauge and its waiting line (day one).
void Publish(const wiiproto::Remote& p, int perSec, bool motor, bool fresh) {
    std::lock_guard<std::mutex> l(g_mu);
    if (motor != g_live.motor) fprintf(stderr, "[wiistatus] remote motor %s\n", motor ? "on" : "off");
    g_live.running = true;
    g_live.motor = motor;
    g_live.have = p.haveAcc && fresh;
    memcpy(g_live.acc, p.acc, sizeof g_live.acc);
    g_live.buttons = p.buttons;
    g_live.reportsPerSec = perSec;
}
void Unpublish() {
    std::lock_guard<std::mutex> l(g_mu);
    g_live = WiiLive();
}

// The pretend remote: turns up to 35 degrees each way and tips 25, slowly, pressing 2 now and then.
void LiveFake() {
    wiiproto::FakeRemote f;
    wiiproto::Remote p;
    const ULONGLONG t0 = GetTickCount64() - 1000;  // the protocol's clock starts at 1 s, never 0
    p.Start(0, 1000);
    int count = 0, perSec = 0;
    ULONGLONG second = t0;
    while (LiveWanted()) {
        const ULONGLONG now = GetTickCount64();
        const float t = (now - t0) / 1000.f;
        wiiproto::SidewaysAcc(35 * sinf(t * 0.9f), 25 * sinf(t * 0.55f), f.grav);
        f.buttons = fmodf(t, 4.f) < 1.f ? 0x0100 : 0;  // 2 (the remote's bit, as in the second button byte)
        RumbleStep(p);
        p.Tick((uint32_t)(now - t0));
        while (p.Pending()) {
            const wiiproto::Report r = p.Pop();
            f.Write(r.b, r.len);
        }
        // "|stall" in NICECRASH_WIIMOTE_FAKE: it goes quiet for 1.5 s of every 4 (pictures of the page in a stall).
        static const bool stalls = getenv("NICECRASH_WIIMOTE_FAKE") && strstr(getenv("NICECRASH_WIIMOTE_FAKE"), "stall");
        wiiproto::Report in;
        while (!(stalls && fmodf(t, 4.f) >= 2.5f) && f.Read((uint32_t)(now - t0), &in)) {
            p.Feed(in.b, in.len, (uint32_t)(now - t0));
            if (in.b[0] == wiiproto::kMode) count++;
        }
        if (now - second >= 1000) perSec = count, count = 0, second = now;
        Publish(p, perSec, f.rumble, (uint32_t)(now - t0) - p.LastAccAt() <= 1000);
        Sleep(10);
    }
    Unpublish();
}

// A real remote: the protocol's writes down the game's ladder (the way that answered the status look first), its
// reports read with a short wait so the page sees them at once.
// False when it couldn't be opened (gone from the list).
bool LiveReal(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_OVERLAPPED, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    wiihid::Attributes a{};
    a.Size = sizeof a;
    // No HidD_SetOutputReport unless it is surely no Plus: not when the ids can't be read, and not on a USB slot (a
    // DolphinBar shows a Plus as 0306). SET switches a Plus off (a reviewer's find).
    const bool plus = !wiihid::Hid().GetAttributes(h, &a) || a.ProductID == wiiproto::kRemotePlus || !wiihid::IsBluetoothPath(wiihid::Lower(path));
    USHORT inLen = 0, outLen = 0;
    wiihid::ReportSizes(h, &inLen, &outLen);
    if (!outLen) outLen = 22;
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr), rev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const int good = ForPath(path).good;  // read on the look's own thread, which also runs this
    int way = wiihid::WayAllowed(good, plus) ? good : wiihid::EXACT;
    auto send = [&](const wiiproto::Report& r) {
        DWORD err = 0;
        for (int k = 0; k < wiihid::kWays; k++) {
            if (wiihid::WayAllowed(way, plus) && (way != wiihid::SET || way == good) &&
                wiihid::WriteWay(h, ev, r, outLen, way, plus, &err, 300))
                return true;
            if (wiihid::GoneError(err)) return false;
            way = (way + 1) % wiihid::kWays;
        }
        return false;
    };
    wiiproto::Remote p;
    const ULONGLONG t0 = GetTickCount64();
    p.Start(0, 0);
    int count = 0, perSec = 0, fails = 0;
    ULONGLONG second = t0;
    uint8_t buf[256];
    OVERLAPPED ro{};
    ro.hEvent = rev;
    bool reading = false;
    while (LiveWanted() && fails < 3) {
        const ULONGLONG now = GetTickCount64();
        RumbleStep(p);
        p.Tick((uint32_t)(now - t0));
        while (p.Pending()) {
            if (send(p.Pop())) fails = 0;
            else fails++;
        }
        DWORD got = 0;
        const DWORD cap = inLen && inLen <= sizeof buf ? inLen : sizeof buf;
        if (!reading) {
            ResetEvent(rev);
            if (ReadFile(h, buf, cap, &got, &ro)) {
                p.Feed(buf, (int)got, (uint32_t)(now - t0));
                if (buf[0] == wiiproto::kMode) count++;
            } else if (GetLastError() == ERROR_IO_PENDING) {
                reading = true;
            } else {
                fails++;
            }
        }
        if (reading && WaitForSingleObject(rev, 20) == WAIT_OBJECT_0) {
            reading = false;
            if (GetOverlappedResult(h, &ro, &got, FALSE)) {
                p.Feed(buf, (int)got, (uint32_t)(GetTickCount64() - t0));
                if (buf[0] == wiiproto::kMode) count++;
            }
        }
        if (now - second >= 1000) perSec = count, count = 0, second = now;
        // Fresh by the clock after the reads: a read that finished later than `now` was timed after it, and the
        // difference wrapped, so new tilt read as stale (a reviewer's find).
        const uint32_t tNow = (uint32_t)(GetTickCount64() - t0), accAt = p.LastAccAt();
        Publish(p, perSec, p.Rumble() && fails == 0, accAt >= tNow || tNow - accAt <= 1000);
    }
    if (reading) {
        CancelIo(h);
        DWORD got = 0;
        GetOverlappedResult(h, &ro, &got, TRUE);
    }
    // Back to buttons only, reported on change, motor off: as the game leaves it.
    send(wiiproto::Out(wiiproto::OUT_MODE, false, {0x00, 0x30}));
    CloseHandle(ev);
    CloseHandle(rev);
    CloseHandle(h);
    Unpublish();
    return true;
}

}  // namespace

void wiistatus_wanted() {
    const ULONGLONG now = GetTickCount64();
    // An idle page repaints only every 2 s, so "away" means well over that: 6 s without a frame of the page. Coming back
    // after that, the row says "looking" until a new look.
    if (now - g_wantedAt > 6000) g_looked = false;
    g_wantedAt = now;
    g_stopped = false;
    static std::once_flag started;
    std::call_once(started, [] {
        std::thread([] {
            ULONGLONG last = 0;
            bool lookFirst = false;
            for (;;) {
                const ULONGLONG t = GetTickCount64();
                // A look every 3 s while the page was drawn in the last 5 s, and at once when it comes back.
                std::wstring path;
                {
                    std::lock_guard<std::mutex> l(g_mu);
                    path = g_livePath;
                }
                const char* fk = getenv("NICECRASH_WIIMOTE_FAKE");
                g_busy = true;
                if (g_stopped) {
                    g_busy = false;
                    Sleep(200);
                    continue;
                }
                struct Idle {
                    ~Idle() { g_busy = false; }
                } idle;
                // Only with a remote to read; with none, the looks go on (a page repainting often kept the first
                // look for good).
                // A look first after each live stretch: the list may have changed (a remote added or gone), and a path that
                // no longer opens is let go rather than tried again before any look (a reviewer found: Status stayed "connected").
                if (LiveWanted() && g_looked && !lookFirst && (fk ? !strstr(fk, "silent") : !path.empty())) {
                    if (fk) LiveFake();
                    else if (!LiveReal(path)) {
                        std::lock_guard<std::mutex> l(g_mu);
                        g_livePath.clear();
                    }
                    lookFirst = true;
                    if (LiveWanted()) Sleep(1000);  // it went: don't reopen at once
                    continue;
                }
                if (lookFirst) {
                    lookFirst = false;
                    Look();
                    last = GetTickCount64();
                    continue;
                }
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

bool wiistatus_bar_mode3() {
    const char* f = getenv("NICECRASH_WIIMOTE_FAKE");
    return (f && strstr(f, "mode3")) || g_mode3;  // "mode3" in the pretend: pictures of the hint
}

void wiistatus_live_wanted() {
    g_liveWantedAt = GetTickCount64();
    wiistatus_wanted();
}

WiiLive wiistatus_live() {
    std::lock_guard<std::mutex> l(g_mu);
    return g_live;
}

void wiistatus_stop(int waitMs) {
    g_stopped = true;
    g_rumbleUntil = 0;
    const ULONGLONG t0 = GetTickCount64();
    while (g_busy && GetTickCount64() - t0 < (ULONGLONG)waitMs) Sleep(5);
}

void wiistatus_rumble() {
    if (wiistatus_live().have) g_rumbleUntil = GetTickCount64() + 400;
}

bool wiistatus_rumbling() { return GetTickCount64() < g_rumbleUntil; }
