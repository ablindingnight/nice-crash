// Pairing a Wii Remote with Windows for good, from the launcher (handoff/PORT_WIIMOTE.md section 16): the steps,
// without Windows. The Bluetooth calls are a small table (Radio) with two sides: Windows' own calls
// (host/src/launcher/wiipair_win.cpp, each with a time limit) and a pretend radio (PretendRadio below) for the tests
// (tools/tests/wiipair_test.cpp) and for pictures of the launcher. Nothing here is taken from another project's code;
// the steps are what the projects that pair from their own program describe (Fable research R9).
//
// The steps: find the radio; remove Wii Remote entries Windows remembers that can never reconnect (remembered, not
// connected, not authenticated); search for a remote in Sync mode (up to three rounds); pair it with the PC's own
// address as the PIN (the red Sync button's pairing, the lasting one; up to three tries); read its service list; switch
// its HID service on; wait for its HID device to appear.
#pragma once

#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <cwchar>

namespace wiipair {

struct Addr {
    uint8_t b[6] = {};  // lowest byte first, as Windows stores it
    bool operator==(const Addr& o) const { return memcmp(b, o.b, 6) == 0; }
};
inline std::string AddrText(const Addr& a) {
    char s[24];
    snprintf(s, sizeof s, "%02X:%02X:%02X:%02X:%02X:%02X", a.b[5], a.b[4], a.b[3], a.b[2], a.b[1], a.b[0]);
    return s;
}

struct Device {
    Addr addr;
    std::wstring name;
    bool remembered = false, authenticated = false, connected = false;
    // Answered this search. Windows' search list also holds every remembered entry, answering or not; the real radio
    // tells them apart by the time Windows last saw the device (after the search began).
    bool answered = false;
};

// What a Bluetooth call gave: 0, an error code, or kHung (the call didn't come back within its time limit).
const unsigned kHung = 0xFFFFFFFFu;

class Radio {
public:
    virtual ~Radio() {}
    virtual unsigned Find(Addr* host) = 0;                                         // the PC's radio and its address
    virtual unsigned List(bool search, std::vector<Device>* out) = 0;              // remembered (and found, with search: answered)
    virtual unsigned Remove(const Addr& a) = 0;                                    // forget an entry
    virtual unsigned Pair(const Device& d, const uint8_t* pin, int pinLen) = 0;    // authenticate with that PIN
    virtual unsigned Services(const Device& d) = 0;                                // read its service list
    virtual unsigned EnableHid(const Device& d) = 0;                               // switch its HID service on
    virtual bool HidThere(const Addr& a) = 0;                                      // its HID device is listed
    virtual void Wait(unsigned ms) = 0;                                            // the clock (pretend in tests)
};

// Names: the Wii Remote and Wii Remote Plus say "Nintendo RVL-CNT-01" ("...-TR" for a Plus). A Wii U Pro Controller
// says "Nintendo RVL-CNT-01-UC" and a Balance Board "Nintendo RVL-WBC-01": not remotes.
inline bool StartsWith(const std::wstring& s, const wchar_t* p) { return s.compare(0, wcslen(p), p) == 0; }
inline bool EndsWith(const std::wstring& s, const wchar_t* p) {
    const size_t n = wcslen(p);
    return s.size() >= n && s.compare(s.size() - n, n, p) == 0;
}
inline bool IsRemoteName(const std::wstring& n) { return StartsWith(n, L"Nintendo RVL-CNT-01") && !EndsWith(n, L"-UC"); }
inline bool IsOtherNintendo(const std::wstring& n) {
    return EndsWith(n, L"-UC") || StartsWith(n, L"Nintendo RVL-WBC");
}

enum Stage { IDLE, CLEANING, SEARCHING, PAIRING, FINISHING, DONE, FAILED };
enum Result {
    OK,
    NO_RADIO,       // no Bluetooth, or it is off
    NOTHING_FOUND,  // three rounds, no remote in Sync mode
    REFUSED,        // three pairing tries refused
    NOT_A_REMOTE,   // only a Wii U Pro Controller or a Balance Board answered
    NO_HID,         // paired, but its HID device didn't appear in 30 s
    HUNG,           // a call didn't come back in time
    CANCELLED,
};

inline const char* ResultWord(Result r) {
    static const char* w[] = {"ok", "no radio", "nothing found", "refused", "not a remote", "no HID device", "a call hung", "cancelled"};
    return w[r];
}

// One pairing, start to finish (on the launcher's worker thread). `stage`, `round` and `tries` say where it is for
// the page; `cancel` stops it between steps. Every step and every call's code go to `log`.
struct Pairing {
    std::atomic<int> stage{IDLE}, round{0}, tries{0};
    std::atomic<bool> cancel{false};
    Result result = OK;
    Device paired;
    std::vector<std::string> log;

    static const int kRounds = 3, kTries = 3;
    static const unsigned kHidWaitMs = 30000;

    Result Run(Radio& r) {
        result = Go(r);
        stage = result == OK ? DONE : FAILED;
        Say("result: %s", ResultWord(result));
        return result;
    }

private:
    void Say(const char* fmt, ...) {
        char b[256];
        va_list a;
        va_start(a, fmt);
        vsnprintf(b, sizeof b, fmt, a);
        va_end(a);
        log.push_back(b);
    }
    static std::string Narrow(const std::wstring& w) {
        std::string s;
        for (wchar_t c : w) s += c < 128 ? (char)c : '?';
        return s;
    }
    Result Go(Radio& r) {
        Addr host;
        unsigned e = r.Find(&host);
        if (e == kHung) return HUNG;
        if (e) {
            Say("no radio: error %u", e);
            return NO_RADIO;
        }
        Say("radio %s", AddrText(host).c_str());
        // Entries that can never reconnect: a Wii Remote Windows remembers that isn't connected and was paired without
        // authentication (an empty PIN). Authenticated ones are kept: a lasting pairing to a remote that is just off.
        stage = CLEANING;
        std::vector<Device> known;
        e = r.List(false, &known);
        if (e == kHung) return HUNG;
        for (const Device& d : known) {
            if (!IsRemoteName(d.name) || !d.remembered || d.connected || d.authenticated) continue;
            e = r.Remove(d.addr);
            Say("removed a stale entry %s \"%s\": %u", AddrText(d.addr).c_str(), Narrow(d.name).c_str(), e);
            if (e == kHung) return HUNG;
        }
        // Search for a remote in Sync mode.
        stage = SEARCHING;
        Device found;
        bool have = false, other = false;
        for (int k = 1; k <= kRounds && !have; k++) {
            if (cancel) return CANCELLED;
            round = k;
            std::vector<Device> seen;
            e = r.List(true, &seen);
            if (e == kHung) return HUNG;
            Say("search %d: %u devices, error %u", k, (unsigned)seen.size(), e);
            for (const Device& d : seen) {
                if (IsOtherNintendo(d.name) && d.answered) {
                    other = true;
                    Say("  %s \"%s\": not a Wii Remote", AddrText(d.addr).c_str(), Narrow(d.name).c_str());
                    continue;
                }
                // Only a remote that answered this search is in Sync mode; connected: already paired and working.
                if (!IsRemoteName(d.name) || !d.answered || d.connected) continue;
                found = d;
                have = true;
                Say("  %s \"%s\" remembered %d authenticated %d", AddrText(d.addr).c_str(), Narrow(d.name).c_str(), d.remembered,
                    d.authenticated);
                break;
            }
        }
        if (!have) return other ? NOT_A_REMOTE : NOTHING_FOUND;
        if (cancel) return CANCELLED;
        // A remote Windows remembers that answers the search has forgotten this PC: the old entry goes first.
        if (found.remembered) {
            e = r.Remove(found.addr);
            Say("removed its old entry: %u", e);
            if (e == kHung) return HUNG;
            found.remembered = found.authenticated = false;
        }
        // Pair: the Sync button's PIN is the PC's own address, its 6 bytes as stored.
        stage = PAIRING;
        bool ok = false;
        for (int k = 1; k <= kTries && !ok; k++) {
            if (cancel) return CANCELLED;
            tries = k;
            e = r.Pair(found, host.b, 6);
            Say("pair try %d: %u", k, e);
            if (e == kHung) return HUNG;
            ok = e == 0;
            if (!ok) r.Wait(500);
        }
        if (!ok) return REFUSED;
        // Windows keeps the pairing only after its service list is read (three projects' notes), then the HID part.
        stage = FINISHING;
        e = r.Services(found);
        Say("services: %u", e);
        if (e == kHung) return HUNG;
        e = r.EnableHid(found);
        Say("HID service on: %u", e);
        if (e == kHung) return HUNG;
        for (unsigned t = 0; t <= kHidWaitMs; t += 500) {
            if (r.HidThere(found.addr)) {
                Say("its HID device is there after %u ms", t);
                paired = found;
                return OK;
            }
            if (cancel) return CANCELLED;
            r.Wait(500);
        }
        return NO_HID;
    }
};

// Forget one remote (the page's Forget button).
inline unsigned Forget(Radio& r, const Addr& a) { return r.Remove(a); }

// ---- A pretend radio, for the tests and the launcher's pictures (NICECRASH_WIIPAIR=fake) ----
// `script` sets it up: comma-separated words. "stale" a remembered unauthenticated remote; "kept" a remembered
// authenticated one (switched off); "forgot" the remote in Sync mode is also remembered (it forgot the PC); "late2" it
// is found only in the second search round; "never" no remote answers; "wiiu" / "board" another Nintendo device
// answers instead; "refuse1" / "refuse3" the first / every pairing try is refused (259); "nohid" its HID device never
// appears; "hidlate" it appears after 10 s; "hang" the pairing call hangs; "noradio" no Bluetooth.
class PretendRadio : public Radio {
public:
    explicit PretendRadio(const char* script) : s_(script ? script : "") {
        host_.b[0] = 0x11, host_.b[1] = 0x22, host_.b[2] = 0x33, host_.b[3] = 0x44, host_.b[4] = 0x55, host_.b[5] = 0x66;
        Device rem;
        rem.addr.b[0] = 0xA1, rem.addr.b[5] = 0x00, rem.addr.b[4] = 0x1F, rem.addr.b[3] = 0x32;  // 00:1F:32:..., Nintendo's
        rem.name = L"Nintendo RVL-CNT-01";
        remote_ = rem;
        if (Has("stale")) {
            Device d = rem;
            d.addr.b[0] = 0xB2;
            d.remembered = true;
            list_.push_back(d);
        }
        if (Has("kept")) {
            Device d = rem;
            d.addr.b[0] = 0xC3;
            d.remembered = d.authenticated = true;
            list_.push_back(d);
        }
        if (Has("forgot")) {
            Device d = rem;
            d.remembered = true;
            d.authenticated = true;
            list_.push_back(d);
        }
        Device pad;  // someone else's device, never touched
        pad.addr.b[0] = 0xD4;
        pad.name = L"Xbox Wireless Controller";
        pad.remembered = pad.authenticated = pad.connected = true;
        list_.push_back(pad);
    }
    // What the tests look at.
    unsigned now = 0, searches = 0, pairTries = 0, removed = 0;
    std::vector<Addr> removedList;
    uint8_t lastPin[16] = {};
    int lastPinLen = 0;
    bool hidOn = false;
    const std::vector<Device>& Entries() const { return list_; }

    unsigned Find(Addr* host) override {
        if (Has("noradio")) return 1168;  // ERROR_NOT_FOUND
        *host = host_;
        return 0;
    }
    unsigned List(bool search, std::vector<Device>* out) override {
        *out = list_;
        if (!search) return 0;
        searches++;
        now += 3800;  // a round of about 3.8 s
        if (Has("never")) return 0;
        if (Has("wiiu") || Has("board")) {
            Device d = remote_;
            d.addr.b[0] = 0xE5;
            d.name = Has("wiiu") ? L"Nintendo RVL-CNT-01-UC" : L"Nintendo RVL-WBC-01";
            d.answered = true;
            out->push_back(d);
            return 0;
        }
        if (Has("late2") && searches < 2) return 0;
        bool listed = false;
        for (auto& d : *out)
            if (d.addr == remote_.addr) listed = d.answered = true;
        if (!listed) {
            out->push_back(remote_);
            out->back().answered = true;
        }
        return 0;
    }
    unsigned Remove(const Addr& a) override {
        for (size_t i = 0; i < list_.size(); i++)
            if (list_[i].addr == a) {
                list_.erase(list_.begin() + i);
                removed++;
                removedList.push_back(a);
                return 0;
            }
        return 1168;
    }
    unsigned Pair(const Device& d, const uint8_t* pin, int n) override {
        pairTries++;
        memcpy(lastPin, pin, n);
        lastPinLen = n;
        if (Has("hang")) return kHung;
        if (Has("refuse3") || (Has("refuse1") && pairTries == 1)) return 259;
        Device p = d;
        p.remembered = p.authenticated = p.connected = true;
        list_.push_back(p);
        return 0;
    }
    unsigned Services(const Device&) override { return 0; }
    unsigned EnableHid(const Device&) override {
        hidOn = true;
        hidAt_ = now + (Has("hidlate") ? 10000 : 1000);
        return 0;
    }
    bool HidThere(const Addr&) override { return hidOn && !Has("nohid") && now >= hidAt_; }
    void Wait(unsigned ms) override { now += ms; }

private:
    bool Has(const char* w) const {
        const size_t n = strlen(w);
        for (size_t i = 0; (i = s_.find(w, i)) != std::string::npos; i += n) {
            const bool startOk = i == 0 || s_[i - 1] == ',';
            const bool endOk = i + n == s_.size() || s_[i + n] == ',';
            if (startOk && endOk) return true;
        }
        return false;
    }
    std::string s_;
    Addr host_;
    Device remote_;
    std::vector<Device> list_;
    unsigned hidAt_ = 0;
};

}  // namespace wiipair
