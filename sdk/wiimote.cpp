// See wiimote.h. The bytes are moved here; what they mean is lib/wiiproto.h; Windows' HID calls are lib/wiihid.h.
//
// Finding remotes: every HID device with Nintendo's vendor id and the remote's product id (0306, or 0330 for a newer
// Wii Remote Plus), opened shared. A device that is listed isn't always a remote that is there: a DolphinBar lists all
// four of its slots whether a remote is synced to them or not (writes to an empty slot fail), and Windows 11 keeps a
// remote that switched off listed for minutes (reads just wait; the first write fails). So a device is tried only
// once a status request written to it goes through, and it becomes a remote of the game only once it answers; it is
// dropped when writes fail, a read fails or nothing comes for 6 s. The scan looks again every 2 s (every 5 s until a
// Nintendo device has been listed once) and opens only devices whose path names Nintendo's vendor id.
// Writing: down the ladder in lib/wiihid.h (the report's own size, padded, HidD_SetOutputReport; never the last on a
// 0330), moving on when a way's writes go through but the remote doesn't answer within 1 s. The way that answered is
// kept for the device. NICECRASH_WIIMOTE_WRITE=exact|padded|set forces one way (bring-up).
// A remote whose reports stop: for 1 s the game keeps its last buttons and tilt (Bluetooth here stalls now and then for
// 0.3-1 s and the remote carries on: day one measured about one a minute in play), then gets none (it stays connected,
// so Versus keeps its player), until reports come again or it is dropped (sdk/input.cpp then pauses the race).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "wiihid.h"
#include "wiimote.h"
#include "wiiproto.h"

typedef unsigned int u32;
u32 sdk_vi_retrace_count();
bool sdk_vi_no_real_input();

using wiiproto::Report;

namespace {

enum Source { REAL, FAKE, REPLAY };

struct Logged {  // one line of a NICECRASH_WIIMOTE_LOG file
    double ms;
    Report r;
};

// A device being tried or used. Its remote number (chan) comes only once the remote has answered a status request:
// a device that takes writes but never answers (a stale listing) takes no player's place.
struct Dev {
    std::atomic<bool> used{false};
    Source source = REAL;
    HANDLE h = INVALID_HANDLE_VALUE;
    std::wstring path;
    bool plus = false, usb = false, dolphinBar = false;  // usb: not over Bluetooth; dolphinBar: its parent says so
    USHORT inLen = 22, outLen = 22;
    std::atomic<int> way{wiihid::EXACT};  // how output reports are sent (lib/wiihid.h)
    bool wayForced = false;
    bool quiet = false;                    // a path that never answered before: its tries go to the log file only
    DWORD wayErr[wiihid::kWays] = {};      // the error of each way that didn't go through at the first write
    std::mutex wmu;                        // one write at a time (the remote's thread, and the call at exit)
    HANDLE readEv = nullptr, writeEv = nullptr;
    // The fake and the replay.
    wiiproto::FakeRemote fake;
    std::vector<Logged> replay;
    size_t replayAt = 0;
    DWORD startMs = 0;
    // What the game reads (g_mu).
    WiimoteState pub{};
    // What pub is worked out from when read: the game's clock, not the worker's, says how old it is (a worker held
    // up in a slow write left buttons and tilt looking fresh, a reviewer found).
    DWORD pubDataAt = 0, pubAccAt = 0;
    bool pubDataReports = false, pubHaveAcc = false;
    uint16_t pubButtons = 0;
    int chan = -1;
    std::atomic<int> rumbleWant{0}, rumbleSent{0};
    std::atomic<bool> statusWant{false};  // the game asked for its battery (WPADGetInfoAsync)
};
const int kDevs = 8;  // 4 players, and room for listings being tried (a DolphinBar lists 4)
Dev g_dev[kDevs];
void Age(Dev& d, DWORD now);  // below: pub as of now
int g_chanDev[4] = {-1, -1, -1, -1};  // remote -> device (g_mu)
unsigned g_drops[4];  // how many times each remote's Wii Remote has gone (g_mu); sdk/input.cpp pauses the game on one
std::mutex g_mu;            // g_dev[].pub, .chan, g_chanDev
std::mutex g_pathMu;        // the paths open, the ones resting, the ones already reported
std::vector<std::wstring> g_resting;  // paths that failed the last probe (an empty DolphinBar slot, a stale remote)
std::vector<std::wstring> g_said;     // paths whose failed probe was already reported (once each)
std::vector<std::wstring> g_named;    // USB paths whose device name was already said (once each)
std::vector<std::pair<std::wstring, bool>> g_mode3;  // 0079:1803 paths seen, and whether each is a DolphinBar in mode 3
std::atomic<bool> g_barMode3{false};  // one is listed now
std::vector<std::wstring> g_setTried; // paths HidD_SetOutputReport was tried on at a probe (once each: no time limit)
// Paths that took writes but never answered (a stale listing, or a device that isn't a remote): said once, then tried
// only every 30 s while listed. An entry goes once its path is no longer listed (a remote paired again).
struct Unanswered {
    std::wstring path;
    DWORD at;
};
std::vector<Unanswered> g_unanswered;
std::atomic<bool> g_closing{false};   // the game is closing: the remotes' threads write nothing more
int g_forcedWay = -1;                 // NICECRASH_WIIMOTE_WRITE
// The way each path last answered to (g_pathMu): its reconnect starts there, and a path that answered only to
// HidD_SetOutputReport may use it again (second reader A: it could never reconnect). Per path: one remote's way is no
// guess for another's.
std::vector<std::pair<std::wstring, int>> g_pathWay;

// ---- NICECRASH_WIIMOTE_LOG: every report to and from every device, and what happened to it ----
// Report lines: "<ms> in<device> <hex bytes>" or "out<device>", ms from the high-resolution clock, taken as the read
// returns. Event lines start with "#". Flushed once a second, so a killed game loses at most a second.
FILE* g_log;
std::mutex g_logMu;
double g_logFlushed;
long g_logLines;
const long kLogCap = 600000;  // ~1.5 hours at 100 reports a second, ~40 MB

void LogFlushLocked(bool now) {
    const double t = wiihid::NowMs();
    if (now || t - g_logFlushed >= 1000) {
        fflush(g_log);
        g_logFlushed = t;
    }
}

bool LogRoomLocked() {
    if (g_logLines < kLogCap) return ++g_logLines, true;
    if (g_logLines == kLogCap) {
        g_logLines++;
        fprintf(g_log, "# %.3f the log is full (%ld lines): nothing more is logged\n", wiihid::NowMs(), kLogCap);
        fflush(g_log);
    }
    return false;
}

void LogReport(int dev, const char* dir, const uint8_t* b, int n, double ms) {
    if (!g_log) return;
    std::lock_guard<std::mutex> l(g_logMu);
    if (!LogRoomLocked()) return;
    fprintf(g_log, "%.3f %s%d", ms, dir, dev);
    for (int i = 0; i < n; i++) fprintf(g_log, " %02x", b[i]);
    fputc('\n', g_log);
    LogFlushLocked(false);
}

void LogEvent(int dev, const char* fmt, ...) {
    if (!g_log) return;
    std::lock_guard<std::mutex> l(g_logMu);
    if (!LogRoomLocked()) return;
    fprintf(g_log, "# %.3f d%d ", wiihid::NowMs(), dev);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fputc('\n', g_log);
    LogFlushLocked(true);
}

const char* NameOf(const Dev& d) {
    // "Wii Remote" for every kind: 0306 is also an early Wii Remote Plus, and every remote on a DolphinBar. The id is
    // in the log ("trying 057E:0306").
    if (d.source == FAKE) return "Wii Remote (pretend)";
    if (d.source == REPLAY) return "Wii Remote (replay)";
    return d.dolphinBar ? "Wii Remote (DolphinBar)" : d.usb ? "Wii Remote (USB)" : "Wii Remote";
}

// ---- NICECRASH_WIIMOTE_FAKEHID: pretend HID devices under the real code path (tests; nothing real is opened) ----
// Devices by ';', each "key=value" by ',': usb=1 (a DolphinBar slot's path; else Bluetooth), vid=057e, pid=0306,
// name=<the parent's bus description>, remote=0 (an empty slot: writes fail with 31), ways=<e|p|s letters: the ways it
// takes; the rest fail with 1784>, silent=1 (takes writes, never answers), gone=<ms>-<ms> (writes fail, 31 on USB and
// 995 over Bluetooth; reads wait on USB and fail with 1167 over Bluetooth), unlist=<ms>-<ms> (not listed then),
// stall=<ms>-<ms> and stall2= (a Bluetooth stall: writes time out, as our own limit does, and nothing comes in),
// stuck=<ms> (from then HidD_SetOutputReport never returns), readfail=<ms>-<ms> (reads fail with 1167, writes go),
// err=<n> (the error a way it doesn't take gives; 1784 unless set).
// Times are ms after the layer started.
struct Span {
    DWORD a = 0, b = 0;
    bool In(DWORD t) const { return b > a && t >= a && t < b; }
};
struct PDev {
    std::wstring path;
    std::string name;
    uint16_t vid = wiiproto::kVendor, pid = wiiproto::kRemote;
    bool usb = false, remote = true, silent = false;
    int ways = 7;  // bit w: way w is taken
    Span gone, unlist, stall, stall2, readfail, block;  // block: a SET begun in it returns only at its end
    DWORD stuck = 0, wayErr = ERROR_INVALID_USER_BUFFER;
    wiiproto::FakeRemote fr;
    std::mutex mu;
    std::atomic<unsigned> opens{0}, setCalls{0}, writes{0}, keepAlives{0}, afterClose{0};
    std::atomic<bool> quitWrote{false};  // the quit's own write has begun (afterClose counts it and all after)
};
std::vector<PDev*> g_pd;
DWORD g_pdStart;
const intptr_t kPdBase = 0x7A000;
DWORD PdNow() { return GetTickCount() - g_pdStart; }
Span PdSpan(const char* v) {
    Span s;
    unsigned a = 0, b = 0;
    if (sscanf(v, "%u-%u", &a, &b) == 2) s.a = a, s.b = b;
    return s;
}
void PdInit(const char* spec) {
    g_pdStart = GetTickCount();
    std::string all(spec);
    size_t at = 0;
    for (int k = 0; at <= all.size() && k < 16; k++) {
        size_t end = all.find(';', at);
        std::string one = all.substr(at, end == std::string::npos ? std::string::npos : end - at);
        at = end == std::string::npos ? all.size() + 1 : end + 1;
        if (one.empty()) continue;
        PDev* p = new PDev;
        char key[32], val[128];
        for (size_t q = 0; q < one.size();) {
            size_t c = one.find(',', q);
            std::string kv = one.substr(q, c == std::string::npos ? std::string::npos : c - q);
            q = c == std::string::npos ? one.size() : c + 1;
            key[0] = val[0] = 0;
            if (sscanf(kv.c_str(), "%31[^=]=%127[^\n]", key, val) < 2) continue;
            const std::string k2 = key;
            if (k2 == "usb") p->usb = atoi(val) != 0;
            else if (k2 == "vid") p->vid = (uint16_t)strtoul(val, nullptr, 16);
            else if (k2 == "pid") p->pid = (uint16_t)strtoul(val, nullptr, 16);
            else if (k2 == "name") p->name = val;
            else if (k2 == "remote") p->remote = atoi(val) != 0;
            else if (k2 == "silent") p->silent = atoi(val) != 0;
            else if (k2 == "nostatus") {  // streams motion from the start (left in 0x31 by another program), no status replies
                p->fr.noStatus = true;
                p->fr.mode = 0x31;
                p->fr.continuous = true;
            }
            else if (k2 == "ways") p->ways = (strchr(val, 'e') ? 1 : 0) | (strchr(val, 'p') ? 2 : 0) | (strchr(val, 's') ? 4 : 0);
            else if (k2 == "gone") p->gone = PdSpan(val);
            else if (k2 == "unlist") p->unlist = PdSpan(val);
            else if (k2 == "stall") p->stall = PdSpan(val);
            else if (k2 == "stall2") p->stall2 = PdSpan(val);
            else if (k2 == "readfail") p->readfail = PdSpan(val);
            else if (k2 == "block") p->block = PdSpan(val);
            else if (k2 == "err") p->wayErr = (DWORD)atoi(val);
            else if (k2 == "stuck") p->stuck = (DWORD)atoi(val);
        }
        wchar_t w[160];
        if (p->usb) swprintf(w, 160, L"\\\\?\\hid#vid_%04x&pid_%04x#pretend&%d#{4d1e55b2-f16f-11cf-88cb-001111000030}", p->vid, p->pid, k);
        else swprintf(w, 160, L"\\\\?\\hid#{00001124-0000-1000-8000-00805f9b34fb}_vid&0002%04x_pid&%04x#pretend&%d#{4d1e55b2-f16f-11cf-88cb-001111000030}",
                      p->vid, p->pid, k);
        p->path = w;
        g_pd.push_back(p);
    }
}
PDev* PdOf(HANDLE h) {
    const intptr_t v = (intptr_t)h - kPdBase;
    return !g_pd.empty() && v >= 0 && v < (intptr_t)g_pd.size() ? g_pd[v] : nullptr;
}
std::vector<std::wstring> PdPaths() {
    std::vector<std::wstring> out;
    for (PDev* p : g_pd)
        if (!p->unlist.In(PdNow())) out.push_back(p->path);
    return out;
}
HANDLE PdOpen(const std::wstring& path) {
    for (size_t k = 0; k < g_pd.size(); k++)
        if (g_pd[k]->path == path && !g_pd[k]->unlist.In(PdNow())) {
            g_pd[k]->opens++;
            return (HANDLE)(kPdBase + (intptr_t)k);
        }
    return INVALID_HANDLE_VALUE;
}
thread_local bool t_quitWrite = false;  // this thread is the quit's (tests)
bool PdWrite(PDev* p, const Report& r, int way, DWORD* err) {
    const DWORD t = PdNow();
    p->writes++;
    // From the quit's own write on: a write already past its closing check when the quit began goes before it and is
    // no harm (the quit's motor-off is still the last).
    if (t_quitWrite) p->quitWrote = true;
    if (p->quitWrote) p->afterClose++;
    if (way == wiihid::SET) p->setCalls++;
    if (way == wiihid::SET && p->stuck && t >= p->stuck) Sleep(INFINITE);  // a stack whose SetOutputReport hangs
    if (way == wiihid::SET && p->block.In(t)) Sleep(p->block.b - t);     // ... or comes back only much later
    if (p->stall.In(t) || p->stall2.In(t)) {
        Sleep(500);
        *err = ERROR_TIMEOUT;
        return false;
    }
    if (p->gone.In(t)) return *err = p->usb ? ERROR_GEN_FAILURE : ERROR_OPERATION_ABORTED, false;
    if (!p->remote) return *err = ERROR_GEN_FAILURE, false;  // a DolphinBar slot with no remote
    if (!(p->ways & (1 << way))) return *err = p->wayErr, false;
    if (r.b[0] == wiiproto::OUT_RUMBLE) p->keepAlives++;
    if (p->silent) return true;
    std::lock_guard<std::mutex> l(p->mu);
    p->fr.Write(r.b, r.len);
    return true;
}
int PdRead(PDev* p, uint8_t* buf, int cap, int* n, DWORD waitMs) {
    const DWORD t0 = GetTickCount();
    do {
        const DWORD t = PdNow();
        if ((p->gone.In(t) && !p->usb) || p->readfail.In(t)) return SetLastError(ERROR_DEVICE_NOT_CONNECTED), -1;
        if (!p->gone.In(t) && !p->stall.In(t) && !p->stall2.In(t) && p->remote && !p->silent) {  // a stall: nothing either way
            std::lock_guard<std::mutex> l(p->mu);
            Report r;
            if (p->fr.Read(t, &r)) {
                const int len = r.len < cap ? r.len : cap;
                memcpy(buf, r.b, len);
                *n = len;
                return 1;
            }
        }
        Sleep(2);
    } while (GetTickCount() - t0 < waitMs);
    return 0;
}
void CloseDevHandle(HANDLE h) {
    if (!PdOf(h)) CloseHandle(h);
}

// HidD_SetOutputReport has no time limit: it is tried at most once per path, at a probe or down Run's ladder.
int PathWay(const std::wstring& path) {  // g_pathMu held; -1 when it never answered
    for (auto& pw : g_pathWay)
        if (_wcsicmp(pw.first.c_str(), path.c_str()) == 0) return pw.second;
    return -1;
}
void SetReturned(const std::wstring& path) {  // g_pathMu not held
    std::lock_guard<std::mutex> l(g_pathMu);
    for (size_t k = 0; k < g_setTried.size(); k++)
        if (_wcsicmp(g_setTried[k].c_str(), path.c_str()) == 0) {
            g_setTried.erase(g_setTried.begin() + k);
            return;
        }
}

bool SetOnce(const std::wstring& path) {  // g_pathMu not held
    std::lock_guard<std::mutex> l(g_pathMu);
    if (g_forcedWay == wiihid::SET || PathWay(path) == wiihid::SET) return true;  // asked for, or it answered to it before
    for (auto& x : g_setTried)
        if (_wcsicmp(x.c_str(), path.c_str()) == 0) return false;
    g_setTried.push_back(path);
    return true;
}

// ---- Real remotes: writing and reading with a time limit (overlapped: a remote that is gone never blocks) ----
// One write by the device's way, the write lock held by the caller.
bool RawWrite(Dev& d, const Report& r, DWORD* err) {
    *err = 0;
    if (PDev* p = PdOf(d.h)) return PdWrite(p, r, d.way, err);
    return wiihid::WriteWay(d.h, d.writeEv, r, d.outLen, d.way, d.plus, err);
}
// The remotes' own writes. Once the game is closing they write nothing: checked here, under the lock the exit's own
// write takes, so none can pass the check and land after it (a mode write could turn streaming back on).
bool WriteReal(Dev& d, const Report& r, DWORD* errOut = nullptr) {
    bool ok, fastSet;
    DWORD err = 0;
    {
        std::lock_guard<std::mutex> lock(d.wmu);
        if (g_closing) return true;
        const DWORD t0 = GetTickCount();
        ok = RawWrite(d, r, &err);
        fastSet = d.way == wiihid::SET && GetTickCount() - t0 < 1000;
    }
    // HidD_SetOutputReport is tried once per path because it has no time limit. One that came back within 1 s gives
    // its try back: only a slow or hung one keeps a path from it (a reader's rule; a remote that didn't answer a fast
    // SET, or whose first reads failed, was locked out of its only way). Outside the write lock.
    if (fastSet) SetReturned(d.path);
    if (errOut) *errOut = err;
    return ok;
}

int ReadReal(Dev& d, uint8_t* buf, int cap, int* n, DWORD waitMs) {
    if (PDev* p = PdOf(d.h)) return PdRead(p, buf, cap, n, waitMs);
    OVERLAPPED ov{};
    ov.hEvent = d.readEv;
    ResetEvent(d.readEv);
    DWORD got = 0;
    if (!ReadFile(d.h, buf, cap, &got, &ov)) {
        if (GetLastError() != ERROR_IO_PENDING) return -1;
        if (WaitForSingleObject(d.readEv, waitMs) != WAIT_OBJECT_0) {
            CancelIo(d.h);
            if (!GetOverlappedResult(d.h, &ov, &got, TRUE)) return GetLastError() == ERROR_OPERATION_ABORTED ? 0 : -1;
        } else if (!GetOverlappedResult(d.h, &ov, &got, FALSE)) {
            return -1;
        }
    }
    *n = (int)got;
    return got > 0 ? 1 : 0;
}

// ---- The pretend remote and the replay ----
// NICECRASH_WIIMOTE_FAKE: the pose and buttons for the retrace `now` (the last entry whose retrace has come).
bool FakePose(const char* spec, u32 now, float* roll, float* pitch, unsigned* buttons) {
    bool any = false;
    for (const char* p = spec; p && *p && *p != '|';) {
        float r = 0, t = 0;
        unsigned b = 0, from = 0;
        int used = 0;
        if (sscanf(p, "%f,%f%n", &r, &t, &used) < 2) break;
        const char* q = p + used;
        if (*q == ',') {
            int u2 = 0;
            if (sscanf(q + 1, "%x%n", &b, &u2) >= 1) q += 1 + u2;
        }
        if (*q == '@') {
            int u3 = 0;
            if (sscanf(q + 1, "%u%n", &from, &u3) >= 1) q += 1 + u3;
        }
        if (now >= from) {
            *roll = r, *pitch = t, *buttons = b;
            any = true;
        }
        const char* semi = strchr(q, ';');
        if (!semi) break;
        p = semi + 1;
    }
    return any;
}

// The "in" lines of one device: the first device the file has an "in" line for (older files, "<ms> in ...", have no
// device number and are all one device).
bool LoadReplay(const char* file, std::vector<Logged>* out) {
    FILE* f = fopen(file, "r");
    if (!f) return false;
    char line[512];
    std::string first;
    bool haveFirst = false;
    while (fgets(line, sizeof line, f)) {
        double ms;
        char dir[16];
        int used = 0;
        if (sscanf(line, "%lf %15s%n", &ms, dir, &used) < 2 || strncmp(dir, "in", 2) != 0) continue;
        if (!haveFirst) first = dir, haveFirst = true;
        if (first != dir) continue;
        Logged e{ms, {}};
        const char* p = line + used;
        unsigned v;
        int u2;
        while (e.r.len < wiiproto::kMaxReport && sscanf(p, "%x%n", &v, &u2) == 1) {
            e.r.b[e.r.len++] = (uint8_t)v;
            p += u2;
        }
        if (e.r.len) out->push_back(e);
    }
    fclose(f);
    return !out->empty();
}

// ---- One device's thread: reports in, replies out, the game's copy kept fresh ----
bool Write(Dev& d, int i, const Report& r, DWORD* err) {
    *err = 0;
    LogReport(i, "out", r.b, r.len, wiihid::NowMs());
    if (d.source == FAKE) {
        d.fake.Write(r.b, r.len);
        return true;
    }
    if (d.source == REPLAY || g_closing) return true;
    return WriteReal(d, r, err);
}

void Drop(Dev& d, int i, const char* why, DWORD err = 0) {
    int chan;
    {
        std::lock_guard<std::mutex> l(g_mu);
        chan = d.chan;
        if (chan >= 0) g_chanDev[chan] = -1, g_drops[chan]++;
        d.chan = -1;
        // Nothing of this remote's is left for the next one to use this slot: until its own first report it shows no
        // buttons, no tilt and no status (a reviewer found: a remote dropped holding gas, its slot reused, was read as still
        // holding it in between).
        d.pub = WiimoteState{};
        d.pubButtons = 0, d.pubDataAt = d.pubAccAt = 0, d.pubDataReports = d.pubHaveAcc = false;
        d.statusWant = false;
    }
    if (chan >= 0 && err) fprintf(stderr, "[wiimote] remote %d: gone (%s, error %lu)\n", chan + 1, why, (unsigned long)err);
    else if (chan >= 0) fprintf(stderr, "[wiimote] remote %d: gone (%s)\n", chan + 1, why);
    // Took writes for 6 s and never answered (a stale listing, or not a remote): the 30 s list. A read or write that
    // failed before an answer is a remote going or coming, tried again at the usual pace (second reader F).
    const bool toThirty = chan < 0 && d.source == REAL && err == 0 && !strcmp(why, "no answer");
    if (chan < 0 && !d.quiet)
        fprintf(stderr, "[wiimote] device %d: given up (%s)%s\n", i, why, toThirty ? "; tried again every 30 s, quietly" : "");
    LogEvent(i, "gone: %s, error %lu (remote %d)", why, (unsigned long)err, chan + 1);
    {
        std::lock_guard<std::mutex> l(d.wmu);  // not while the exit's write uses the handle
        if (d.h != INVALID_HANDLE_VALUE) CloseDevHandle(d.h);
        d.h = INVALID_HANDLE_VALUE;
    }
    d.rumbleSent = 0;
    d.rumbleWant = 0;  // a motor asked for before the drop doesn't buzz at the reconnect
    {
        std::lock_guard<std::mutex> l(g_pathMu);
        if (toThirty) {
            bool had = false;
            for (auto& u : g_unanswered)
                if (_wcsicmp(u.path.c_str(), d.path.c_str()) == 0) u.at = GetTickCount(), had = true;
            if (!had) g_unanswered.push_back({d.path, GetTickCount()});
        }
        g_resting.push_back(d.path);
        d.path.clear();
    }
    d.used = false;
}

// The next way down the ladder for this device, or -1.
int NextWay(const Dev& d) {
    for (int w = d.way + 1; w < wiihid::kWays; w++)
        if (wiihid::WayAllowed(w, d.plus)) return w;
    return -1;
}

void Run(int i) {
    Dev& d = g_dev[i];
    static const char* fakeSpec = getenv("NICECRASH_WIIMOTE_FAKE");
    wiiproto::Remote proto;
    d.startMs = GetTickCount();
    proto.Start(-1, d.startMs);
    DWORD wayAt = d.startMs, statusAt = 0, rumbleRetryAt = 0, rateAt = d.startMs;
    unsigned rateFrom = 0, rate = 0;
    int sentRumble = 0, writeFails = 0, chan = -1;
    DWORD timeoutSince = 0, timeoutLast = 0;  // writes timing out since then (a Bluetooth stall), and the latest
    DWORD wroteAt = d.startMs;                 // the last write that went through (the keep-alive)
    bool calibSaid = false, calibSaidRemote = false;
    uint8_t buf[256];
    for (;;) {
        DWORD now = GetTickCount();
        // No reply of any kind to this way's writes within 1.5 s (the status request goes twice in that time): the
        // next way down the ladder, from the start (status request, calibration, mode), unless a way was forced.
        if (d.source == REAL && !proto.answered && !d.wayForced && now - wayAt > 1500) {
            int next = NextWay(d);
            if (next == wiihid::SET && !SetOnce(d.path)) next = -1;  // the last way, and it has no time limit: once per path
            if (next >= 0) {
                if (!d.quiet)
                    fprintf(stderr, "[wiimote] device %d: no reply in 1.5 s to writes by %s; trying %s\n", i, wiihid::WayName(d.way), wiihid::WayName(next));
                LogEvent(i, "no reply in 1.5 s by %s; now %s", wiihid::WayWord(d.way), wiihid::WayWord(next));
                d.way = next;
                proto = wiiproto::Remote();
                proto.Start(-1, now);
                wayAt = now;
                writeFails = 0;
                timeoutSince = 0;  // a new rung starts its own count
            }
        }
        // Counted as gone by a read while this thread was held up in a write (sdk_wiimote_read): let the device go,
        // so the path is looked at afresh and gets a player number again.
        if (chan >= 0) {
            bool lost;
            {
                std::lock_guard<std::mutex> l(g_mu);
                lost = d.chan != chan;
            }
            if (lost) return Drop(d, i, "counted as gone while a write was held up");
        }
        // Reports but no status reply in 6 s on this rung (a remote left streaming by another program, or a device
        // that isn't one): no player number without a status reply, so let it go rather than hold it open for good
        // (a reviewer found: the reports kept the 6 s silence test from ever firing).
        if (d.source == REAL && chan < 0 && now - wayAt > 6000) return Drop(d, i, "no answer");
        // Replies and requests the protocol wants sent (the rumble rides on all of them).
        int want = d.rumbleWant;
        if (want != sentRumble) {
            proto.SetRumble(want != 0);
            sentRumble = want;
        }
        if (d.statusWant.exchange(false) && proto.statusSeen && (!statusAt || now - statusAt >= 10000)) {
            proto.AskStatus(now);  // the game's 10-second battery check
            statusAt = now;
        }
        proto.Tick(now);
        while (proto.Pending()) {
            Report r = proto.Pop();
            DWORD err = 0;
            if (Write(d, i, r, &err)) {
                writeFails = 0;
                timeoutSince = 0;
                wroteAt = GetTickCount();
                d.rumbleSent = r.b[1] & 1;  // what the remote's motor was last told
            } else {
                LogEvent(i, "write %02x failed by %s, error %lu %s", r.b[0], wiihid::WayWord(d.way), (unsigned long)err, wiihid::ErrMeaning(err));
                if (wiihid::GoneError(err)) return Drop(d, i, "a write says it has gone", err);  // one is enough
                if (err == ERROR_GEN_FAILURE && !wiihid::IsBluetoothPath(wiihid::Lower(d.path)))  // a DolphinBar slot: its remote went
                    return Drop(d, i, "the slot says its remote has gone", err);
                if (err == ERROR_TIMEOUT) {
                    // Our own 500 ms limit ran out: a Bluetooth stall (0.3-2 s, about once a minute on day one), which
                    // the remote comes back from. A crash's rumble in a stall must not pause the race: only 3 s of
                    // nothing but timeouts drops it (a remote really gone says so with an error within ~2 s).
                    // The streak ends with a write that goes through, a report coming in, or a second with no
                    // timeout (second reader B: a stall 10 s later counted from the first and dropped at once).
                    const DWORD t = GetTickCount();
                    if (!timeoutSince || t - timeoutLast > 1000) timeoutSince = t;
                    timeoutLast = t;
                    if (t - timeoutSince >= 3000) return Drop(d, i, "writes time out for 3 s", err);
                } else if (++writeFails >= 3) {
                    return Drop(d, i, "writes fail", err);
                }
            }
        }
        // A write that carried the motor's state failed: say it again (a motor left on, or cut).
        if ((d.rumbleSent != 0) != proto.Rumble() && now - rumbleRetryAt >= 100) {
            proto.SendRumble();
            rumbleRetryAt = now;
        }
        // The keep-alive: a second with nothing written, the motor's state again (0x10). Windows and a DolphinBar say a
        // remote has gone only when a write to it fails (Dolphin does the same); reads just wait. A timeout in a
        // stall counts under the 3 s rule above, as any write's does.
        now = GetTickCount();  // wroteAt is taken after its write, so it can be newer than the loop's first tick
        // Not on a remote written by HidD_SetOutputReport: that call has no time limit, so a keep-alive could hold the
        // thread for good (the reader's find A); such a remote (Bluetooth only) is noticed by the 6 s rule instead.
        if (d.source == REAL && chan >= 0 && d.way != wiihid::SET && !proto.Pending() && now - wroteAt >= 1000 &&
            now - rumbleRetryAt >= 1000) {
            proto.SendRumble();
            rumbleRetryAt = now;
        }
        // The next report in.
        int n = 0, got;
        if (d.source == REAL) {
            got = ReadReal(d, buf, d.inLen > 0 && d.inLen <= (int)sizeof buf ? d.inLen : (int)sizeof buf, &n, 100);
            if (got < 0) return Drop(d, i, "read failed", GetLastError());
        } else if (d.source == FAKE) {
            float roll = 0, pitch = 0;
            unsigned b = 0;
            FakePose(fakeSpec, sdk_vi_retrace_count(), &roll, &pitch, &b);
            wiiproto::SidewaysAcc(roll, pitch, d.fake.grav);
            d.fake.buttons = (uint16_t)b;
            Report r;
            // "|silent@<retrace>": from then on it sends nothing, as a remote whose batteries came out (tests).
            static const char* silentAt = strstr(fakeSpec, "|silent@");
            const bool mute = silentAt && sdk_vi_retrace_count() >= (u32)atoi(silentAt + 8);
            // "|gone@<retrace>": then Windows says it has gone (switched off with Power); "|back@<retrace>": it is
            // found again (paired again), as remote 1 (tests of the game's missing-controller pause).
            static const char* goneAt = strstr(fakeSpec, "|gone@");
            static bool wentOnce = false;
            if (goneAt && !wentOnce && sdk_vi_retrace_count() >= (u32)atoi(goneAt + 6)) {
                wentOnce = true;
                return Drop(d, i, "a write says it has gone", ERROR_OPERATION_ABORTED);  // 995, as Power gave
            }
            got = !mute && d.fake.Read(now, &r) ? 1 : 0;
            if (got) memcpy(buf, r.b, n = r.len);
            else Sleep(2);
        } else {
            got = 0;
            if (d.replayAt < d.replay.size() && (double)(now - d.startMs) >= d.replay[d.replayAt].ms - d.replay[0].ms) {
                const Report& r = d.replay[d.replayAt++].r;
                memcpy(buf, r.b, n = r.len);
                got = 1;
            } else Sleep(2);
        }
        now = GetTickCount();
        if (got > 0) {
            timeoutSince = 0;  // the remote is talking: a timed-out write was a stall
            LogReport(i, "in", buf, n, wiihid::NowMs());
            proto.Feed(buf, n, now);
        } else if (d.source == REAL && now - proto.LastDataAt() > 6000) {
            return Drop(d, i, chan >= 0 ? "nothing for 6 s" : "no answer");
        }
        // The first answer: the lowest free remote number, and its LED.
        if (chan < 0 && proto.statusSeen) {
            {
                std::lock_guard<std::mutex> l(g_mu);
                for (int c = 0; c < 4 && chan < 0; c++)
                    if (g_chanDev[c] < 0) chan = c;
                if (chan >= 0) {
                    g_chanDev[chan] = i;
                    d.chan = chan;
                }
            }
            if (chan >= 0) {
                proto.SetPlayer(chan);
                fprintf(stderr, "[wiimote] remote %d: %s, battery %u (step %d of 4)%s\n", chan + 1, NameOf(d), proto.battery,
                        wiiproto::BatteryLevel(proto.battery), proto.lowBattery ? ", LOW" : "");
                if (d.source == REAL) {
                    {
                        std::lock_guard<std::mutex> l(g_pathMu);
                        bool had = false;
                        for (auto& pw : g_pathWay)
                            if (_wcsicmp(pw.first.c_str(), d.path.c_str()) == 0) pw.second = d.way, had = true;
                        if (!had) g_pathWay.push_back({d.path, d.way.load()});
                    }
                    fprintf(stderr, "[wiimote] remote %d: writes by %s%s\n", chan + 1, wiihid::WayName(d.way), d.wayForced ? " (NICECRASH_WIIMOTE_WRITE)" : "");
                    LogEvent(i, "remote %d answered; writes by %s; first-write errors exact %lu padded %lu set %lu", chan + 1,
                             wiihid::WayWord(d.way), (unsigned long)d.wayErr[0], (unsigned long)d.wayErr[1], (unsigned long)d.wayErr[2]);
                }
            }
        }
        if (chan >= 0 && proto.calibDone && (!calibSaid || (proto.calibFromRemote && !calibSaidRemote))) {
            if (proto.calibFromRemote)
                fprintf(stderr, "[wiimote] remote %d: 0 g %d %d %d, 1 g %d %d %d (the remote's%s)\n", chan + 1, proto.calib.zero[0],
                        proto.calib.zero[1], proto.calib.zero[2], proto.calib.one[0], proto.calib.one[1], proto.calib.one[2],
                        calibSaid ? "; it came late" : "");
            else
                fprintf(stderr, "[wiimote] remote %d: NO CALIBRATION FROM THE REMOTE: the Wii's defaults (0 g 530, 1 g 636) for now; "
                                "it may steer a little off level\n", chan + 1);
            LogEvent(i, "calibration %s: 0 g %d %d %d, 1 g %d %d %d", proto.calibFromRemote ? "the remote's" : "DEFAULTS", proto.calib.zero[0],
                     proto.calib.zero[1], proto.calib.zero[2], proto.calib.one[0], proto.calib.one[1], proto.calib.one[2]);
            calibSaid = true;
            calibSaidRemote = proto.calibFromRemote;
        }
        if (now - rateAt >= 1000) {
            rate = proto.dataReports - rateFrom;
            rateFrom = proto.dataReports;
            rateAt = now;
        }
        // Reports stopped: a Bluetooth stall (the remote carries on within a second) or the remote going (batteries
        // out, out of range: Windows says so within about 2 s and the remote is dropped). The last buttons and tilt
        // are kept for kHoldMs, so a stall goes unfelt; after that no buttons, and no tilt once no report with the
        // accelerometer has come for as long (the truck goes straight, and a keyboard or pad can steer).
        std::lock_guard<std::mutex> l(g_mu);
        d.pubButtons = proto.buttons;
        d.pubDataAt = proto.LastDataAt();
        d.pubAccAt = proto.LastAccAt();
        d.pubDataReports = proto.dataReports;
        d.pubHaveAcc = proto.haveAcc;
        Age(d, now);
        memcpy(d.pub.acc, proto.acc, sizeof d.pub.acc);
        d.pub.battery = proto.battery;
        d.pub.lowBattery = proto.lowBattery || (d.source == FAKE && strstr(fakeSpec, "|lowbat"));
        d.pub.reportsPerSec = (uint16_t)rate;
    }
}

// pub's buttons, tilt and age as of `now` (g_mu held). Reports stopped: a Bluetooth stall (the remote carries on
// within a second) or the remote going. The last buttons and tilt are kept for kHoldMs, so a stall goes unfelt; after
// that no buttons, and no tilt once no report with the accelerometer has come for as long.
void Age(Dev& d, DWORD now) {
    const DWORD kHoldMs = 1000;
    const DWORD age = now - d.pubDataAt;  // the worker's stamps can be a tick ahead of the reader's clock
    const bool ahead = (int32_t)(now - d.pubDataAt) < 0, accAhead = (int32_t)(now - d.pubAccAt) < 0;
    const bool silent = d.pubDataReports && !ahead && age > kHoldMs;
    const bool tiltOld = d.pubHaveAcc && !accAhead && now - d.pubAccAt > kHoldMs;
    d.pub.buttons = silent ? 0 : d.pubButtons;
    d.pub.haveAcc = d.pubHaveAcc && !silent && !tiltOld;
    d.pub.ageMs = (uint16_t)(ahead ? 0 : age > 60000 ? 60000 : age);
}

int FreeDev() {
    for (int i = 0; i < kDevs; i++)
        if (!g_dev[i].used) return i;
    return -1;
}

bool Listed(const std::vector<std::wstring>& v, const std::wstring& p) {
    for (auto& x : v)
        if (_wcsicmp(x.c_str(), p.c_str()) == 0) return true;
    return false;
}

// True when a Nintendo device is listed.
bool Scan() {
    const wiihid::Api& hid = wiihid::Hid();
    const bool pd = !g_pd.empty();
    if (!hid.ok && !pd) return false;
    bool nintendo = false;
    const std::vector<std::wstring> paths = pd ? PdPaths() : wiihid::ListPaths();
    // A DolphinBar in mode 3 (a gamepad, no tilt): the Wii Remote pages say how to switch it to mode 4. Each
    // 0079:1803 path's name is read once; the pad itself is left to the pad code.
    bool mode3 = false;
    for (const std::wstring& path : paths) {
        if (!wiihid::IsMode3Path(wiihid::Lower(path))) continue;
        std::lock_guard<std::mutex> l(g_pathMu);
        int k = -1;
        for (size_t j = 0; j < g_mode3.size(); j++)
            if (g_mode3[j].first == path) k = (int)j;
        if (k < 0) {
            bool bar = false;
            if (pd) {
                for (PDev* p : g_pd)
                    if (p->path == path) bar = wiihid::IsDolphinBarDesc(std::wstring(p->name.begin(), p->name.end()));
            } else {
                bar = wiihid::IsBarInMode3(path);
            }
            g_mode3.push_back({path, bar});
            k = (int)g_mode3.size() - 1;
            if (bar) fprintf(stderr, "[wiimote] a DolphinBar in mode 3 (a gamepad, 0079:1803): mode 4 is for Wii Remotes\n");
        }
        mode3 |= g_mode3[k].second;
    }
    g_barMode3 = mode3;
    for (const std::wstring& path : paths) {
        if (g_closing || FreeDev() < 0) break;  // a look under way when the game began to close opens nothing more
        const std::wstring low = wiihid::Lower(path);
        if (!wiihid::IsNintendoPath(low)) continue;
        nintendo = true;
        bool skip = false, quiet = false;
        {
            std::lock_guard<std::mutex> l(g_pathMu);
            for (int i = 0; i < kDevs; i++) skip |= g_dev[i].used && _wcsicmp(g_dev[i].path.c_str(), path.c_str()) == 0;
            skip |= Listed(g_resting, path);
            for (auto& u : g_unanswered)
                if (_wcsicmp(u.path.c_str(), path.c_str()) == 0) {
                    quiet = true;
                    skip |= GetTickCount() - u.at < 30000;
                }
        }
        if (skip) continue;
        HANDLE h = pd ? PdOpen(path)
                      : CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                    FILE_FLAG_OVERLAPPED, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        wiihid::Attributes a{};
        a.Size = sizeof a;
        if (PDev* p = PdOf(h)) a.VendorID = p->vid, a.ProductID = p->pid;
        else if (!hid.GetAttributes(h, &a)) a.VendorID = 0;
        if (!wiiproto::IsRemote(a.VendorID, a.ProductID)) {
            CloseDevHandle(h);
            continue;
        }
        std::wstring product;
        if (!PdOf(h) && wiihid::NotARemote(h, &product)) {  // a Balance Board or a Wii U Pro Controller: not used as a remote
            CloseHandle(h);
            std::lock_guard<std::mutex> l(g_pathMu);
            if (!Listed(g_said, path)) {
                g_said.push_back(path);
                fprintf(stderr, "[wiimote] %04X:%04X \"%ls\" is not a Wii Remote: not used\n", a.VendorID, a.ProductID, product.c_str());
            }
            continue;
        }
        const int i = FreeDev();
        Dev& d = g_dev[i];
        d.source = REAL;
        d.h = h;
        d.path = path;
        d.quiet = quiet;
        d.usb = !wiihid::IsBluetoothPath(low);
        // plus: never HidD_SetOutputReport (it switches a Plus off). A Plus, and any remote behind a USB slot: a
        // DolphinBar shows a Plus or -TR as 0306, and Dolphin writes to the bar by WriteFile only (a reviewer's find).
        d.plus = a.ProductID == wiiproto::kRemotePlus || d.usb;
        d.dolphinBar = false;
        if (d.usb) {
            // Whose slot: the parent's description (a DolphinBar's is "Mayflash Wiimote PC Adapter"), said once per path.
            PDev* p = PdOf(h);
            std::wstring desc = p ? std::wstring(p->name.begin(), p->name.end()) : wiihid::ParentBusDesc(path);
            d.dolphinBar = wiihid::IsDolphinBarDesc(desc);
            std::lock_guard<std::mutex> l(g_pathMu);
            if (!Listed(g_named, path)) {
                g_named.push_back(path);
                fprintf(stderr, "[wiimote] USB %04X:%04X, its device \"%ls\": %s\n", a.VendorID, a.ProductID, desc.empty() ? L"(no name)" : desc.c_str(),
                        d.dolphinBar ? "a DolphinBar slot" : "not named as a DolphinBar");
            }
        }
        USHORT in = 0, out = 0;
        if (!PdOf(h)) wiihid::ReportSizes(h, &in, &out);
        d.inLen = in ? in : 22;
        d.outLen = out ? out : 22;
        if (!d.readEv) d.readEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!d.writeEv) d.writeEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        // Is a remote really there? A status request must go through, by the first way down the ladder that takes it
        // (HidD_SetOutputReport, which has no time limit, only once per path); Run then waits for its answer and moves
        // down the ladder if none comes.
        d.wayForced = wiihid::WayAllowed(g_forcedWay, d.plus);
        Report probe = wiiproto::Out(wiiproto::OUT_STATUS, false, {0x00});
        bool through = false;
        DWORD setMs = 0;
        for (int w = 0; w < wiihid::kWays; w++) d.wayErr[w] = 0;
        // A reconnect starts at the way this path last answered to (no second wasted on a way that is taken and ignored).
        int known;
        {
            std::lock_guard<std::mutex> l(g_pathMu);
            known = PathWay(path);
        }
        const int first = d.wayForced ? g_forcedWay : wiihid::WayAllowed(known, d.plus) ? known : 0;
        DWORD lastErr = 0;
        for (int w = first; w < wiihid::kWays && !through; w++) {
            if (!wiihid::WayAllowed(w, d.plus)) continue;
            // After a refused write, SET only for a size Windows refused (1784, 87), as Dolphin did before it dropped
            // SET: another error isn't one SET solves (research 3).
            if (w == wiihid::SET && !d.wayForced && lastErr && lastErr != ERROR_INVALID_USER_BUFFER && lastErr != ERROR_INVALID_PARAMETER)
                continue;
            if (w == wiihid::SET && !SetOnce(path)) continue;
            const DWORD t0 = GetTickCount();
            d.way = w;
            through = WriteReal(d, probe, &d.wayErr[w]);
            lastErr = through ? 0 : d.wayErr[w];
            if (w == wiihid::SET) setMs = GetTickCount() - t0;
            if (d.wayForced) break;
            // 31: a DolphinBar slot with no remote (every way gives it; Dolphin stops there too). 995 or 1167: it
            // has gone. Neither is a size problem for the next way down to solve.
            // The 31 stop only on a USB slot, as in Run: over Bluetooth a 31 is no empty slot, and the next way
            // down may still answer (a reviewer's find).
            if (!through && ((d.usb && d.wayErr[w] == ERROR_GEN_FAILURE) || wiihid::GoneError(d.wayErr[w]))) break;
        }
        const bool emptySlot = d.usb && !through && d.wayErr[d.way] == ERROR_GEN_FAILURE;
        if (!through) {
            CloseDevHandle(h);
            d.h = INVALID_HANDLE_VALUE;
            std::lock_guard<std::mutex> l(g_pathMu);
            if (!emptySlot) g_resting.push_back(path);  // an empty slot is tried at every scan (2 s): a remote synced to it is found at once
            if (!Listed(g_said, path) && emptySlot) {
                g_said.push_back(path);
                fprintf(stderr, "[wiimote] %04X:%04X %s: no remote in it (error 31); looked at again every 2 s\n", a.VendorID, a.ProductID,
                        d.dolphinBar ? "a DolphinBar slot" : "a USB slot");  // d.usb here
                LogEvent(i, "empty slot %04X:%04X (31): %ls", a.VendorID, a.ProductID, path.c_str());
            } else if (!Listed(g_said, path)) {  // once per path: "None found" then has a reason in the log
                g_said.push_back(path);
                fprintf(stderr, "[wiimote] %04X:%04X %s takes no writes (exact: error %lu, padded: error %lu, set: %s%lu, %lu ms); "
                                "tried again every 4 s\n",
                        a.VendorID, a.ProductID, d.dolphinBar ? "on a DolphinBar" : d.usb ? "over USB" : "over Bluetooth", (unsigned long)d.wayErr[0],
                        (unsigned long)d.wayErr[1], d.plus ? "never on a 0330, " : "error ", (unsigned long)d.wayErr[2], (unsigned long)setMs);
                LogEvent(i, "probe failed %04X:%04X: exact %lu, padded %lu, set %lu (%lu ms): %ls", a.VendorID, a.ProductID, (unsigned long)d.wayErr[0],
                         (unsigned long)d.wayErr[1], (unsigned long)d.wayErr[2], (unsigned long)setMs, path.c_str());
            }
            d.path.clear();
            continue;
        }
        d.used = true;
        if (!quiet) fprintf(stderr, "[wiimote] trying %04X:%04X %s (reports in %u, out %u bytes, first write by %s)\n", a.VendorID, a.ProductID,
                d.dolphinBar ? "on a DolphinBar" : d.usb ? "over USB" : "over Bluetooth", d.inLen, d.outLen, wiihid::WayName(d.way));
        LogEvent(i, "opened %04X:%04X in %u out %u, first write by %s: %ls", a.VendorID, a.ProductID, d.inLen, d.outLen, wiihid::WayWord(d.way),
                 path.c_str());
        std::thread(Run, i).detach();
    }
    // A path that failed rests for the next scan, then is tried again.
    std::lock_guard<std::mutex> l(g_pathMu);
    for (size_t k = g_unanswered.size(); k-- > 0;) {  // gone from the list: a new pairing starts afresh
        bool listed = false;
        for (const std::wstring& p : paths) listed |= _wcsicmp(p.c_str(), g_unanswered[k].path.c_str()) == 0;
        if (!listed) g_unanswered.erase(g_unanswered.begin() + k);
    }
    static int rest;
    if (++rest >= 2) {
        rest = 0;
        g_resting.clear();
    }
    return nintendo;
}

int DevOf(int chan) {  // g_mu held
    return chan >= 0 && chan < 4 ? g_chanDev[chan] : -1;
}

}  // namespace

void sdk_wiimote_start() {
    static std::once_flag started;
    std::call_once(started, [] {
        if (const char* f = getenv("NICECRASH_WIIMOTE_LOG")) {
            if (*f) g_log = fopen(f, "w");
            if (g_log) {
                setvbuf(g_log, nullptr, _IOFBF, 1 << 16);
                LogEvent(-1, "Nice Crash Wii Remote log: <ms> in<device>|out<device> <bytes>; ms from the high-resolution clock");
            }
        }
        g_forcedWay = wiihid::ParseWay(getenv("NICECRASH_WIIMOTE_WRITE"));
        if (g_forcedWay >= 0) fprintf(stderr, "[wiimote] writes by %s only (NICECRASH_WIIMOTE_WRITE)\n", wiihid::WayName(g_forcedWay));
        const char* fake = getenv("NICECRASH_WIIMOTE_FAKE");
        const char* replay = getenv("NICECRASH_WIIMOTE_REPLAY");
        if (fake && *fake) {
            g_dev[0].source = FAKE;
            g_dev[0].used = true;
            fprintf(stderr, "[wiimote] a pretend remote (NICECRASH_WIIMOTE_FAKE)\n");
            std::thread(Run, 0).detach();
            if (const char* back = strstr(fake, "|back@")) {
                const u32 at = (u32)atoi(back + 6);
                std::thread([at] {
                    for (;;) {
                        Sleep(20);
                        if (sdk_vi_retrace_count() < at) continue;
                        {
                            std::lock_guard<std::mutex> l(g_mu);
                            if (g_dev[0].used) continue;
                            g_dev[0].used = true;
                        }
                        fprintf(stderr, "[wiimote] the pretend remote is back\n");
                        std::thread(Run, 0).detach();
                        return;
                    }
                }).detach();
            }
        } else if (replay && *replay) {
            if (LoadReplay(replay, &g_dev[0].replay)) {
                g_dev[0].source = REPLAY;
                g_dev[0].used = true;
                fprintf(stderr, "[wiimote] replaying %u reports from %s\n", (unsigned)g_dev[0].replay.size(), replay);
                std::thread(Run, 0).detach();
            } else {
                fprintf(stderr, "[wiimote] NICECRASH_WIIMOTE_REPLAY: nothing read from %s\n", replay);
            }
        }
        if (const char* ph = getenv("NICECRASH_WIIMOTE_FAKEHID")) {
            if (*ph) PdInit(ph);
        }
        if (g_pd.empty() && sdk_vi_no_real_input()) return;  // tests: no real remote is opened (pretend HID devices are)
        if (g_pd.empty() && wiihid::WineSkips()) {
            fprintf(stderr, "[wiimote] under Wine: no Wii Remote is looked for (NICECRASH_WIIMOTE_WINE=1 to look)\n");
            return;
        }
        std::thread([] {
            bool seen = false;
            for (;;) {
                if (g_closing) return;  // no device is opened or probed once the game is closing
                seen |= Scan();
                if (g_log) {
                    std::lock_guard<std::mutex> l(g_logMu);
                    LogFlushLocked(false);
                }
                Sleep(seen ? 2000 : 5000);  // players without a remote: a lighter scan
            }
        }).detach();
    });
}

bool sdk_wiimote_read(int chan, WiimoteState* s) {
    if (chan < 0 || chan > 3) return false;
    sdk_wiimote_start();
    std::lock_guard<std::mutex> l(g_mu);
    const int i = DevOf(chan);
    if (i < 0) return false;
    Dev& d = g_dev[i];
    if (d.source == REAL) {
        Age(d, GetTickCount());
        // No report for 7 s: the remote's own thread would have dropped it at 6 s, so it is held up in a write that
        // doesn't return (HidD_SetOutputReport has no time limit). Counted as gone here, once, so the race pauses; the
        // path is looked at again when the thread comes back (a reader's find: it stayed "connected" for good).
        if (d.pubDataAt && d.pub.ageMs >= 7000) {
            g_chanDev[chan] = -1;
            d.chan = -1;
            g_drops[chan]++;
            fprintf(stderr, "[wiimote] remote %d: gone (no report for 7 s, its last write still hasn't returned)\n", chan + 1);
            return false;
        }
    }
    *s = d.pub;
    return true;
}

void sdk_wiimote_rumble(int chan, bool on) {
    std::lock_guard<std::mutex> l(g_mu);
    const int i = DevOf(chan);
    if (i >= 0 && !g_closing) g_dev[i].rumbleWant = on ? 1 : 0;  // closing: the motor stays off
}

void sdk_wiimote_ask_status(int chan) {
    std::lock_guard<std::mutex> l(g_mu);
    const int i = DevOf(chan);
    if (i >= 0) g_dev[i].statusWant = true;
}

// Tests (NICECRASH_WIIMOTE_FAKEHID): pretend device k's opens, HidD_SetOutputReport calls, writes, rumble-only
// writes (the keep-alive), writes after the game began to close, and its motor and streaming now. False when there is
// no such device.
bool sdk_wiimote_fakehid_counts(int k, unsigned c[7]) {
    if (k < 0 || k >= (int)g_pd.size()) return false;
    c[0] = g_pd[k]->opens, c[1] = g_pd[k]->setCalls, c[2] = g_pd[k]->writes, c[3] = g_pd[k]->keepAlives, c[4] = g_pd[k]->afterClose;
    std::lock_guard<std::mutex> l(g_pd[k]->mu);
    c[5] = g_pd[k]->fr.rumble, c[6] = g_pd[k]->fr.continuous;
    return true;
}

// Tests: pretend device k's player lights (0x10 = light 1 ... 0x80 = light 4), which say its player number
// whatever the order it was found in.
unsigned sdk_wiimote_fakehid_led(int k) {
    if (k < 0 || k >= (int)g_pd.size()) return 0;
    std::lock_guard<std::mutex> l(g_pd[k]->mu);
    return g_pd[k]->fr.leds;
}

unsigned sdk_wiimote_drops(int chan) {
    if (chan < 0 || chan > 3) return 0;
    std::lock_guard<std::mutex> l(g_mu);
    return g_drops[chan];
}

bool sdk_wiimote_bar_mode3() {
    sdk_wiimote_start();
    return g_barMode3;
}

bool sdk_wiimote_pretend() {
    sdk_wiimote_start();
    return g_dev[0].used && g_dev[0].source != REAL;
}

const char* sdk_wiimote_name(int chan) {
    std::lock_guard<std::mutex> l(g_mu);
    const int i = DevOf(chan);
    return i < 0 ? nullptr : NameOf(g_dev[i]);
}

// The game is closing: each remote's motor off and its reports back to "only when a button changes" (one report,
// mode 0x30 without the continuous bit and with the motor bit off), so it isn't left streaming 100 reports a second
// to a PC that no longer reads them. The light stays on: the remote is still on (Power switches it off). The writes
// are made on a thread per remote, each under the device's write lock (waiting up to 700 ms for the remote's own
// write, which has a 500 ms limit; Drop closes the handle under it too), and the exit waits at most 1.5 s for them:
// HidD_SetOutputReport has no time limit, and a stack where it never returns hung the quit (a reviewer's find).
// One remote's last write, on a thread of its own (below).
DWORD WINAPI QuietDevice(LPVOID ptr) {
    Dev& d = *static_cast<Dev*>(ptr);
    t_quitWrite = true;
    for (int t = 0; t < 70; t++) {
        std::unique_lock<std::mutex> lock(d.wmu, std::try_to_lock);
        if (lock) {
            if (d.h != INVALID_HANDLE_VALUE) {
                const Report quiet = wiiproto::Out(wiiproto::OUT_MODE, false, {0x00, wiiproto::IN_BUTTONS});
                LogReport((int)(&d - g_dev), "out", quiet.b, quiet.len, wiihid::NowMs());
                DWORD err = 0;
                RawWrite(d, quiet, &err);
            }
            d.rumbleSent = 0;
            break;
        }
        Sleep(10);
    }
    return 0;
}

void sdk_wiimote_shutdown() {
    g_closing = true;
    // A thread per remote, all waited for together at most 1.5 s: one whose write never returns keeps no other from
    // its motor-off (a reviewer's find: one thread wrote to every remote in turn). The stuck one itself can't be helped.
    HANDLE workers[kDevs];
    DWORD count = 0;
    for (int i = 0; i < kDevs; i++) {
        Dev& d = g_dev[i];
        d.rumbleWant = 0;
        if (!d.used || d.source != REAL) continue;
        if (HANDLE w = CreateThread(nullptr, 0, QuietDevice, &d, 0, nullptr)) workers[count++] = w;
        else fprintf(stderr, "[wiimote] device %d: its last write couldn't be started\n", i);
    }
    if (count && WaitForMultipleObjects(count, workers, TRUE, 1500) != WAIT_OBJECT_0)
        fprintf(stderr, "[wiimote] a remote's last write didn't return: left\n");
    for (DWORD k = 0; k < count; k++) CloseHandle(workers[k]);
    if (g_log) {
        LogEvent(-1, "the game is closing");
        std::lock_guard<std::mutex> l(g_logMu);
        fflush(g_log);
    }
}
