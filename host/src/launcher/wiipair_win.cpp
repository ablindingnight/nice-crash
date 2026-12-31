// See wiipairui.h. Windows' side of lib/wiipair.h's Radio: Microsoft's documented Bluetooth calls (bluetoothapis.h),
// loaded from BluetoothApis.dll at run time, each run on a worker with a 6-second limit (the calls can hang). Reached
// only with NICECRASH_WIIPAIR=real; nothing here has been run against a real radio yet (to be tried in a
// sitting first).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bluetoothapis.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <future>
#include <memory>
#include <mutex>
#include <thread>

#include "wiihid.h"
#include "wiipair.h"  // lib/wiipair.h (the steps); this file's own header is wiipairui.h
#include "wiipairui.h"

namespace {

// The HID service class (Bluetooth's 0x1124).
const GUID kHidService = {0x00001124, 0x0000, 0x1000, {0x80, 0x00, 0x00, 0x80, 0x5F, 0x9B, 0x34, 0xFB}};

struct BtApi {
    decltype(&BluetoothFindFirstRadio) FindFirstRadio = nullptr;
    decltype(&BluetoothFindRadioClose) FindRadioClose = nullptr;
    decltype(&BluetoothGetRadioInfo) GetRadioInfo = nullptr;
    decltype(&BluetoothFindFirstDevice) FindFirstDevice = nullptr;
    decltype(&BluetoothFindNextDevice) FindNextDevice = nullptr;
    decltype(&BluetoothFindDeviceClose) FindDeviceClose = nullptr;
    decltype(&BluetoothRemoveDevice) RemoveDevice = nullptr;
    decltype(&BluetoothAuthenticateDeviceEx) AuthenticateEx = nullptr;
    decltype(&BluetoothRegisterForAuthenticationEx) RegisterAuthEx = nullptr;
    decltype(&BluetoothUnregisterAuthentication) UnregisterAuth = nullptr;
    decltype(&BluetoothSendAuthenticationResponseEx) SendAuthResponseEx = nullptr;
    decltype(&BluetoothEnumerateInstalledServices) EnumServices = nullptr;
    decltype(&BluetoothSetServiceState) SetServiceState = nullptr;
    bool ok = false;
};

template <class F>
void Get(HMODULE m, const char* name, F* f) {
    *f = (F)(void*)GetProcAddress(m, name);
}

const BtApi& Bt() {
    static const BtApi api = [] {
        BtApi a;
        HMODULE m = LoadLibraryA("BluetoothApis.dll");
        if (!m) m = LoadLibraryA("bthprops.cpl");
        if (!m) return a;
        Get(m, "BluetoothFindFirstRadio", &a.FindFirstRadio);
        Get(m, "BluetoothFindRadioClose", &a.FindRadioClose);
        Get(m, "BluetoothGetRadioInfo", &a.GetRadioInfo);
        Get(m, "BluetoothFindFirstDevice", &a.FindFirstDevice);
        Get(m, "BluetoothFindNextDevice", &a.FindNextDevice);
        Get(m, "BluetoothFindDeviceClose", &a.FindDeviceClose);
        Get(m, "BluetoothRemoveDevice", &a.RemoveDevice);
        Get(m, "BluetoothAuthenticateDeviceEx", &a.AuthenticateEx);
        Get(m, "BluetoothRegisterForAuthenticationEx", &a.RegisterAuthEx);
        Get(m, "BluetoothUnregisterAuthentication", &a.UnregisterAuth);
        Get(m, "BluetoothSendAuthenticationResponseEx", &a.SendAuthResponseEx);
        Get(m, "BluetoothEnumerateInstalledServices", &a.EnumServices);
        Get(m, "BluetoothSetServiceState", &a.SetServiceState);
        a.ok = a.FindFirstRadio && a.FindRadioClose && a.GetRadioInfo && a.FindFirstDevice && a.FindNextDevice && a.FindDeviceClose &&
               a.RemoveDevice && a.AuthenticateEx && a.RegisterAuthEx && a.UnregisterAuth && a.SendAuthResponseEx && a.EnumServices &&
               a.SetServiceState;
        return a;
    }();
    return api;
}

// A call with a 6-second limit: run on its own thread; if it hasn't come back, it is left to finish and kHung is
// returned (ResortRecomp's lesson).
template <class Fn>
unsigned Timed(Fn fn, unsigned ms = 6000) {
    auto job = std::make_shared<std::packaged_task<unsigned()>>(fn);
    std::future<unsigned> f = job->get_future();
    std::thread([job] { (*job)(); }).detach();
    if (f.wait_for(std::chrono::milliseconds(ms)) != std::future_status::ready) return wiipair::kHung;
    return f.get();
}

ULONGLONG Ticks(const SYSTEMTIME& st) {
    FILETIME ft;
    if (!SystemTimeToFileTime(&st, &ft)) return 0;
    return (ULONGLONG)ft.dwHighDateTime << 32 | ft.dwLowDateTime;
}

wiipair::Device FromInfo(const BLUETOOTH_DEVICE_INFO& i, ULONGLONG searchFrom) {
    wiipair::Device d;
    memcpy(d.addr.b, i.Address.rgBytes, 6);
    d.name = i.szName;
    d.remembered = i.fRemembered != 0;
    d.authenticated = i.fAuthenticated != 0;
    d.connected = i.fConnected != 0;
    // Answered this search: not remembered (found only by it), or seen since it began (2 s of slack for the clock).
    d.answered = searchFrom && (!d.remembered || Ticks(i.stLastSeen) + 2 * 10000000ull >= searchFrom);
    return d;
}

BLUETOOTH_DEVICE_INFO ToInfo(const wiipair::Device& d) {
    BLUETOOTH_DEVICE_INFO i{};
    i.dwSize = sizeof i;
    memcpy(i.Address.rgBytes, d.addr.b, 6);
    return i;
}

struct AuthCtx {
    HANDLE radio;
    uint8_t pin[16];
    int pinLen;
    std::atomic<unsigned> sent{0};
};

BOOL CALLBACK OnAuth(LPVOID p, PBLUETOOTH_AUTHENTICATION_CALLBACK_PARAMS params) {
    AuthCtx* c = (AuthCtx*)p;
    BLUETOOTH_AUTHENTICATE_RESPONSE r{};
    r.bthAddressRemote = params->deviceInfo.Address;
    r.authMethod = BLUETOOTH_AUTHENTICATION_METHOD_LEGACY;  // a Wii Remote asks for a legacy PIN
    memcpy(r.pinInfo.pin, c->pin, c->pinLen);
    r.pinInfo.pinLength = (UCHAR)c->pinLen;
    c->sent = 1 + Bt().SendAuthResponseEx(c->radio, &r);
    return TRUE;
}

class WindowsRadio : public wiipair::Radio {
public:
    ~WindowsRadio() override {
        if (radio_) CloseHandle(radio_);
    }
    // Results go through shared state, copied out only when the call came back in time (a hung call's worker may
    // finish after its caller has moved on).
    unsigned Find(wiipair::Addr* host) override {
        if (!Bt().ok) return ERROR_PROC_NOT_FOUND;
        struct Out {
            HANDLE radio = nullptr;
            uint8_t addr[6] = {};
        };
        auto o = std::make_shared<Out>();
        const unsigned e = Timed([o]() -> unsigned {
            BLUETOOTH_FIND_RADIO_PARAMS p{sizeof p};
            HANDLE r = nullptr;
            HBLUETOOTH_RADIO_FIND f = Bt().FindFirstRadio(&p, &r);
            if (!f) return GetLastError();
            Bt().FindRadioClose(f);
            BLUETOOTH_RADIO_INFO info{};
            info.dwSize = sizeof info;
            const DWORD e = Bt().GetRadioInfo(r, &info);
            if (e) {
                CloseHandle(r);
                return e;
            }
            o->radio = r;
            memcpy(o->addr, info.address.rgBytes, 6);
            return 0;
        });
        if (e) return e;
        radio_ = o->radio;
        memcpy(host->b, o->addr, 6);
        return 0;
    }
    unsigned List(bool search, std::vector<wiipair::Device>* out) override {
        HANDLE radio = radio_;
        auto found = std::make_shared<std::vector<wiipair::Device>>();
        const unsigned e = Timed(
            [radio, search, found]() -> unsigned {
                SYSTEMTIME now;
                GetSystemTime(&now);  // stLastSeen is in UTC
                const ULONGLONG from = search ? Ticks(now) : 0;
                BLUETOOTH_DEVICE_SEARCH_PARAMS p{};
                p.dwSize = sizeof p;
                p.fReturnAuthenticated = TRUE;
                p.fReturnRemembered = TRUE;
                p.fReturnConnected = TRUE;
                p.fReturnUnknown = search;
                p.fIssueInquiry = search;
                p.cTimeoutMultiplier = search ? 3 : 0;  // 3 x 1.28 s
                p.hRadio = radio;
                BLUETOOTH_DEVICE_INFO i{};
                i.dwSize = sizeof i;
                HBLUETOOTH_DEVICE_FIND f = Bt().FindFirstDevice(&p, &i);
                if (!f) {
                    const DWORD e = GetLastError();
                    return e == ERROR_NO_MORE_ITEMS ? 0 : e;
                }
                do {
                    found->push_back(FromInfo(i, from));
                    i = BLUETOOTH_DEVICE_INFO{};
                    i.dwSize = sizeof i;
                } while (Bt().FindNextDevice(f, &i));
                Bt().FindDeviceClose(f);
                return 0;
            },
            15000);  // a search round takes about 4 s
        if (e != wiipair::kHung) *out = *found;
        return e;
    }
    unsigned Remove(const wiipair::Addr& a) override {
        return Timed([a]() -> unsigned {
            BLUETOOTH_ADDRESS b{};
            memcpy(b.rgBytes, a.b, 6);
            return Bt().RemoveDevice(&b);
        });
    }
    unsigned Pair(const wiipair::Device& d, const uint8_t* pin, int n) override {
        auto ctx = std::make_shared<AuthCtx>();
        ctx->radio = radio_;
        memcpy(ctx->pin, pin, n);
        ctx->pinLen = n;
        return Timed(
            [ctx, d]() -> unsigned {
                BLUETOOTH_DEVICE_INFO i = ToInfo(d);
                HBLUETOOTH_AUTHENTICATION_REGISTRATION reg = nullptr;
                DWORD e = Bt().RegisterAuthEx(&i, &reg, OnAuth, ctx.get());
                if (e) return e;
                e = Bt().AuthenticateEx(nullptr, ctx->radio, &i, nullptr, MITMProtectionNotRequired);
                Bt().UnregisterAuth(reg);
                return e;
            },
            20000);
    }
    unsigned Services(const wiipair::Device& d) override {
        HANDLE radio = radio_;
        return Timed([radio, d]() -> unsigned {
            BLUETOOTH_DEVICE_INFO i = ToInfo(d);
            GUID g[16];
            DWORD n = 16;
            return Bt().EnumServices(radio, &i, &n, g);
        });
    }
    unsigned EnableHid(const wiipair::Device& d) override {
        HANDLE radio = radio_;
        return Timed([radio, d]() -> unsigned {
            BLUETOOTH_DEVICE_INFO i = ToInfo(d);
            return Bt().SetServiceState(radio, &i, &kHidService, BLUETOOTH_SERVICE_ENABLE);
        });
    }
    // Its HID device is listed: a Nintendo HID path naming its address (Microsoft's Bluetooth HID paths hold it as 12
    // hex digits).
    bool HidThere(const wiipair::Addr& a) override {
        char hex[16];
        snprintf(hex, sizeof hex, "%02x%02x%02x%02x%02x%02x", a.b[5], a.b[4], a.b[3], a.b[2], a.b[1], a.b[0]);
        std::wstring want;
        for (const char* p = hex; *p; p++) want += (wchar_t)*p;
        for (const std::wstring& path : wiihid::ListPaths()) {
            const std::wstring low = wiihid::Lower(path);
            if (wiihid::IsNintendoPath(low) && low.find(want) != std::wstring::npos) return true;
        }
        return false;
    }
    void Wait(unsigned ms) override { Sleep(ms); }

private:
    HANDLE radio_ = nullptr;
};

// The pretend radio, slowed to a watchable pace (a search round takes a second) for trying the page by hand.
class SlowPretend : public wiipair::PretendRadio {
public:
    using PretendRadio::PretendRadio;
    unsigned List(bool search, std::vector<wiipair::Device>* out) override {
        if (search) Sleep(1000);
        return PretendRadio::List(search, out);
    }
    void Wait(unsigned ms) override {
        Sleep(ms / 10);
        PretendRadio::Wait(ms);
    }
};

std::mutex g_mu;
std::shared_ptr<wiipair::Pairing> g_job;
std::atomic<bool> g_running{false};

const char* Mode() {
    const char* m = getenv("NICECRASH_WIIPAIR");
    return m ? m : "";
}

}  // namespace

// Real pairing is built in only with -DNICECRASH_WIIPAIR_REAL (not yet in a release: it hasn't met a real radio).
#ifdef NICECRASH_WIIPAIR_REAL
bool wiipair_real() { return !strcmp(Mode(), "real"); }
#else
bool wiipair_real() { return false; }
#endif
bool wiipair_enabled() { return !strcmp(Mode(), "fake") || wiipair_real(); }

void wiipair_start() {
    if (!wiipair_enabled() || g_running.exchange(true)) return;
    auto job = std::make_shared<wiipair::Pairing>();
    {
        std::lock_guard<std::mutex> l(g_mu);
        g_job = job;
    }
    std::thread([job] {
        if (wiipair_real()) {
            WindowsRadio r;
            job->Run(r);
        } else {
            SlowPretend r(getenv("NICECRASH_WIIPAIR_SCRIPT"));
            job->Run(r);
        }
        g_running = false;
    }).detach();
}

void wiipair_cancel() {
    std::lock_guard<std::mutex> l(g_mu);
    if (g_job) g_job->cancel = true;
}

WiiPairView wiipair_view() {
    WiiPairView v;
    // Pictures: NICECRASH_WIIPAIR_SHOW=searching|pairing|finishing|done|<a result word: no-radio, nothing-found,
    // refused, not-a-remote, no-hid, hung>.
    if (const char* s = getenv("NICECRASH_WIIPAIR_SHOW")) {
        static const char* stages[] = {"idle", "cleaning", "searching", "pairing", "finishing"};
        for (int k = 0; k < 5; k++)
            if (!strcmp(s, stages[k])) v.running = k > 0, v.stage = k, v.round = 2, v.tries = 1;
        static const char* results[] = {"done", "no-radio", "nothing-found", "refused", "not-a-remote", "no-hid", "hung"};
        for (int k = 0; k < 7; k++)
            if (!strcmp(s, results[k])) v.finished = true, v.result = k, v.stage = k ? wiipair::FAILED : wiipair::DONE;
        return v;
    }
    std::lock_guard<std::mutex> l(g_mu);
    if (!g_job) return v;
    v.running = g_running;
    v.stage = g_job->stage;
    v.round = g_job->round;
    v.tries = g_job->tries;
    v.finished = !v.running && (v.stage == wiipair::DONE || v.stage == wiipair::FAILED);
    v.result = v.finished ? (int)g_job->result : 0;
    return v;
}

std::vector<std::string> wiipair_log() {
    std::lock_guard<std::mutex> l(g_mu);
    return g_job && !g_running ? g_job->log : std::vector<std::string>();
}
