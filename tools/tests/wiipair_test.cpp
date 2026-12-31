// Pairing a Wii Remote from the launcher (lib/wiipair.h) against a pretend radio: every case of
// handoff/PORT_WIIMOTE.md section 16's failure table, the clean-up of stale entries, the PIN, the tries and the time
// limits. No Windows Bluetooth call is made.
// From the port root, for each target:
//   zig c++ -target x86_64-windows-gnu -std=c++17 -I lib tools/tests/wiipair_test.cpp -o build/wiipair_test.exe
#include <cstdarg>
#include <cstdio>
#include <string>

#include "wiipair.h"

using namespace wiipair;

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
static void Show(const Pairing& p) {
    for (auto& l : p.log) printf("      %s\n", l.c_str());
}

static Result Try(const char* script, PretendRadio** out = nullptr, Pairing** pout = nullptr) {
    static PretendRadio* r;
    static Pairing* p;
    delete r;
    delete p;
    r = new PretendRadio(script);
    p = new Pairing;
    const Result res = p->Run(*r);
    if (out) *out = r;
    if (pout) *pout = p;
    return res;
}

int main() {
    PretendRadio* r;
    Pairing* p;
    // 1. The plain case: found in the first round, paired at once with the PC's address as the PIN, HID there in 1 s.
    Result res = Try("", &r, &p);
    Check(res == OK && p->stage == DONE && r->searches == 1 && r->pairTries == 1, "a remote in Sync mode: paired",
          F("%s, %u searches, %u tries", ResultWord(res), r->searches, r->pairTries));
    const uint8_t host[6] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66};
    Check(r->lastPinLen == 6 && memcmp(r->lastPin, host, 6) == 0, "the PIN is the PC's own address, lowest byte first (the Sync button's)");
    Check(r->hidOn && p->paired.name == L"Nintendo RVL-CNT-01", "its HID service is switched on");
    // 2. Stale entries: an unauthenticated remembered remote goes; an authenticated one (a lasting pairing, the remote
    //    just off) and someone else's pad stay.
    res = Try("stale,kept", &r, &p);
    bool staleGone = true, keptThere = false, padThere = false;
    for (auto& d : r->Entries()) {
        staleGone &= d.addr.b[0] != 0xB2;
        keptThere |= d.addr.b[0] == 0xC3;
        padThere |= d.addr.b[0] == 0xD4;
    }
    Check(res == OK && staleGone && keptThere && padThere && r->removed == 1,
          "clean-up: only the unauthenticated, unconnected Wii Remote entry is removed", F("%u removed", r->removed));
    Check(r->pairTries == 1 && p->paired.addr.b[0] == 0xA1, "and the remote in Sync mode is the one paired, not the remembered one that is off");
    // 3. A remote Windows remembers but that answers the search has forgotten the PC: its entry goes, then it pairs.
    res = Try("forgot", &r, &p);
    Check(res == OK && r->removed == 1 && r->pairTries == 1, "a remembered remote in Sync mode: old entry removed, paired again");
    // 4. Found only in the second round.
    res = Try("late2", &r, &p);
    Check(res == OK && r->searches == 2, "found in the second search round", F("%u searches", r->searches));
    // 5. Nobody answers: three rounds, then NOTHING_FOUND.
    res = Try("never", &r, &p);
    Check(res == NOTHING_FOUND && r->searches == 3 && r->pairTries == 0, "nothing in Sync mode: three rounds, then \"nothing found\"",
          ResultWord(res));
    // 6. Another Nintendo device answers: not taken.
    res = Try("wiiu", &r, &p);
    Check(res == NOT_A_REMOTE && r->pairTries == 0, "a Wii U Pro Controller: not paired", ResultWord(res));
    res = Try("board", &r, &p);
    Check(res == NOT_A_REMOTE && r->pairTries == 0, "a Balance Board: not paired", ResultWord(res));
    // 7. The first pairing try refused (as often happens): the second works.
    res = Try("refuse1", &r, &p);
    Check(res == OK && r->pairTries == 2, "first pairing try refused: the second works", F("%u tries", r->pairTries));
    // 8. Every try refused: REFUSED after three.
    res = Try("refuse3", &r, &p);
    Check(res == REFUSED && r->pairTries == 3, "refused three times: \"refused\"", ResultWord(res));
    // 9. The HID device is slow (10 s), or never comes (30 s limit).
    res = Try("hidlate", &r, &p);
    Check(res == OK, "its HID device after 10 s: still paired", ResultWord(res));
    res = Try("nohid", &r, &p);
    Check(res == NO_HID && r->now >= 30000, "its HID device never comes: \"no HID device\" after 30 s", F("%s at %u ms", ResultWord(res), r->now));
    // 10. A call hangs; no radio.
    res = Try("hang", &r, &p);
    Check(res == HUNG && p->stage == FAILED, "a call that hangs: \"a call hung\"", ResultWord(res));
    res = Try("noradio", &r, &p);
    Check(res == NO_RADIO && r->searches == 0, "no Bluetooth: \"no radio\", nothing searched", ResultWord(res));
    // 11. Cancel before it starts searching.
    {
        PretendRadio rr("never");
        Pairing pp;
        pp.cancel = true;
        Check(pp.Run(rr) == CANCELLED && rr.searches == 0, "cancelled: stops before the search");
    }
    // 12. Forget removes that remote only.
    {
        PretendRadio rr("kept");
        Addr a;
        a.b[0] = 0xC3, a.b[5] = 0x00, a.b[4] = 0x1F, a.b[3] = 0x32;
        const size_t before = rr.Entries().size();
        Check(Forget(rr, a) == 0 && rr.Entries().size() == before - 1 && rr.removedList.size() == 1 && rr.removedList[0] == a,
              "Forget removes that remote's entry only");
    }
    // 13. Names.
    Check(IsRemoteName(L"Nintendo RVL-CNT-01") && IsRemoteName(L"Nintendo RVL-CNT-01-TR") && !IsRemoteName(L"Nintendo RVL-CNT-01-UC") &&
              !IsRemoteName(L"Nintendo RVL-WBC-01") && !IsRemoteName(L"Xbox Wireless Controller"),
          "names: RVL-CNT-01 and -TR are remotes; -UC, WBC and others are not");
    printf("%s: %d ok, %d bad\n", g_bad ? "FAILED" : "PASSED", g_ok, g_bad);
    if (g_bad) {
        Try("stale,kept", &r, &p);
        Show(*p);
    }
    return g_bad ? 1 : 0;
}
