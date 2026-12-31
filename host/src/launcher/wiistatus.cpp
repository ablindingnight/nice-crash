// See wiistatus.h.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "wiistatus.h"

#include <atomic>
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
// then HidD_SetOutputReport (never on a 0330, which that call switches off; and, having no time limit, only once per
// path, as in the game). The way that answered is tried first next time. The motor bit is off: the launcher looks
// only while no game is running, so it cuts no game's rumble.
std::vector<std::wstring> g_setTried;
int g_goodWay = -1;
void Ask(const std::wstring& path, HANDLE h, USHORT outLen, USHORT inLen, bool plus, WiiRemoteSeen* r) {
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const wiiproto::Report q = wiiproto::Out(wiiproto::OUT_STATUS, false, {0x00});
    int order[wiihid::kWays + 1], n = 0;
    if (wiihid::WayAllowed(g_goodWay, plus)) order[n++] = g_goodWay;
    for (int w = 0; w < wiihid::kWays; w++)
        if (w != g_goodWay) order[n++] = w;
    for (int k = 0; k < n && !r->answers; k++) {
        const int w = order[k];
        DWORD err = 0;
        if (!wiihid::WayAllowed(w, plus)) continue;
        if (w == wiihid::SET) {
            bool tried = false;
            for (auto& p : g_setTried) tried |= _wcsicmp(p.c_str(), path.c_str()) == 0;
            if (tried && g_goodWay != wiihid::SET) continue;
            if (!tried) g_setTried.push_back(path);
        }
        if (wiihid::WriteWay(h, ev, q, outLen, w, plus, &err, 300) && WaitStatus(h, ev, inLen, r)) g_goodWay = w;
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
    } else if (wiihid::Hid().ok) {
        for (const std::wstring& path : wiihid::ListPaths()) {
            if (seen.size() >= 8) break;
            const std::wstring low = wiihid::Lower(path);
            if (!wiihid::IsNintendoPath(low)) continue;  // only Nintendo's devices are opened
            HANDLE h = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                   FILE_FLAG_OVERLAPPED, nullptr);
            if (h == INVALID_HANDLE_VALUE) continue;
            wiihid::Attributes a{};
            a.Size = sizeof a;
            if (wiihid::Hid().GetAttributes(h, &a) && wiiproto::IsRemote(a.VendorID, a.ProductID) && !wiihid::NotARemote(h)) {
                const bool bt = wiihid::IsBluetoothPath(low);  // the game's test (sdk/wiimote.cpp)
                // "Wii Remote" for every kind (0306 is also an early Wii Remote Plus, and any remote on a DolphinBar).
                WiiRemoteSeen r{bt ? L"Wii Remote" : L"Wii Remote (DolphinBar)", false, -1, false};
                USHORT inLen = 0, outLen = 0;
                wiihid::ReportSizes(h, &inLen, &outLen);
                Ask(path, h, outLen ? outLen : 22, inLen ? inLen : 22, a.ProductID == wiiproto::kRemotePlus, &r);
                // A DolphinBar lists its 4 slots with or without a remote: an empty slot (no answer) is not a remote.
                if (bt || r.answers) seen.push_back(r);
            }
            CloseHandle(h);
        }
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
