// Optional launcher sound cues: see uisound.h.
#include "uisound.h"
#include <mmsystem.h>
#include <algorithm>
#include <cmath>
#include <mutex>
#include <vector>

namespace uisound {
namespace {

const int kRate = 48000;
const double kPi = 3.14159265358979;

// A tone: frequency gliding from f0 to f1 over its length, a 2.5 ms rise, an exponential fall (tau seconds) and the
// last 3 ms brought to zero, so it starts and ends without a click. Added into out from `at` seconds.
void Tone(std::vector<double>& out, double at, double len, double f0, double f1, double tau, double gain) {
    const int start = (int)(at * kRate), n = (int)(len * kRate);
    if ((int)out.size() < start + n) out.resize(start + n, 0.0);
    double phase = 0;
    for (int i = 0; i < n; i++) {
        const double t = (double)i / kRate, f = f0 + (f1 - f0) * t / len;
        phase += 2 * kPi * f / kRate;
        double env = std::exp(-t / tau) * std::min(1.0, t / 0.0025) * std::min(1.0, (len - t) / 0.003);
        out[start + i] += gain * env * std::sin(phase);
    }
}

struct Clip {
    std::vector<short> pcm;  // stereo, interleaved
    size_t frames = 0;
};

// Peaks well under the Test sound's 10000 (lib/audiodev.h): about 13 to 17 dB quieter at full volume.
Clip Make(Cue c) {
    std::vector<double> s;
    double peak = 1400;
    switch (c) {
    case MOVE: Tone(s, 0, 0.018, 520, 440, 0.0055, 1); peak = 1400; break;
    case TAB: Tone(s, 0, 0.036, 600, 740, 0.012, 1); peak = 1800; break;
    case CONFIRM:
        Tone(s, 0, 0.048, 660, 660, 0.016, 1);
        Tone(s, 0, 0.048, 1320, 1320, 0.016, 0.25);
        peak = 2000;
        break;
    case BACK: Tone(s, 0, 0.042, 540, 390, 0.014, 1); peak = 1600; break;
    case LAUNCH:  // a rising fifth, A4 then E5 over it
        Tone(s, 0, 0.055, 440, 440, 0.03, 1);
        Tone(s, 0.04, 0.075, 659.25, 659.25, 0.035, 1);
        peak = 2200;
        break;
    default: break;
    }
    double m = 0;
    for (double v : s) m = std::max(m, std::fabs(v));
    Clip k;
    k.frames = s.size();
    k.pcm.resize(s.size() * 2);
    for (size_t i = 0; i < s.size(); i++) k.pcm[2 * i] = k.pcm[2 * i + 1] = (short)std::lround(m > 0 ? s[i] / m * peak : 0);
    return k;
}

const Clip& Get(Cue c) {
    static Clip clips[COUNT];
    static std::once_flag once;
    std::call_once(once, [] {
        for (int i = 0; i < COUNT; i++) clips[i] = Make((Cue)i);
    });
    return clips[c];
}

// The player: one thread, one output opened when needed and closed after 2.5 s without a cue.
struct Slot {
    WAVEHDR hdr{};
    std::vector<short> pcm;
    bool prepared = false;
};
std::mutex g_mu;
HANDLE g_wake = nullptr, g_closed = nullptr;
bool g_started = false;
int g_pending = -1;          // the cue to play next
UINT g_dev = WAVE_MAPPER;    // where
float g_vol = 0;
int g_closeWait = -1;        // >= 0: close, letting what plays finish for that many ms
ULONGLONG g_lastMove = 0;

HWAVEOUT g_h = nullptr;
UINT g_openDev = 0;
Slot g_slots[4];
ULONGLONG g_lastUse = 0;

bool AllDone() {
    for (Slot& s : g_slots)
        if (s.prepared && !(s.hdr.dwFlags & WHDR_DONE)) return false;
    return true;
}
void Unprepare(Slot& s) {
    if (s.prepared) waveOutUnprepareHeader(g_h, &s.hdr, sizeof s.hdr);
    s.prepared = false;
}
void CloseOut(int waitMs) {
    if (!g_h) return;
    for (ULONGLONG t0 = GetTickCount64(); !AllDone() && GetTickCount64() - t0 < (ULONGLONG)waitMs;) Sleep(5);
    waveOutReset(g_h);
    for (Slot& s : g_slots) Unprepare(s);
    waveOutClose(g_h);
    g_h = nullptr;
}

void Write(int cue, UINT dev, float vol) {
    if (g_h && g_openDev != dev) CloseOut(0);
    if (!g_h) {
        WAVEFORMATEX wf = {WAVE_FORMAT_PCM, 2, (DWORD)kRate, (DWORD)kRate * 4, 4, 16, 0};
        if (waveOutOpen(&g_h, dev, &wf, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {  // no output: no cue, no fuss
            g_h = nullptr;
            return;
        }
        g_openDev = dev;
    }
    // Under Wine (PulseAudio) a stream starts playing only once it holds about its latency's worth of sound
    // (PULSE_LATENCY_MSEC, 60 ms in our packages): a lone 18 ms tick waited there unheard until the next cue pushed
    // both out together. So every cue goes out at least 80 ms long, the rest silence, and a new cue replaces what is
    // still queued (by then only that silence, or the end of a cue the new one cuts short) instead of waiting behind it.
    const size_t minSamples = (size_t)kRate * 80 / 1000 * 2;
    if (!AllDone()) waveOutReset(g_h);
    Slot* use = nullptr;
    for (Slot& s : g_slots)
        if (!s.prepared || (s.hdr.dwFlags & WHDR_DONE)) { use = &s; break; }
    if (!use) {  // not expected after the reset; just in case
        waveOutReset(g_h);
        use = &g_slots[0];
    }
    for (Slot& s : g_slots)
        if (s.prepared && (s.hdr.dwFlags & WHDR_DONE)) Unprepare(s);
    Unprepare(*use);
    const Clip& k = Get((Cue)cue);
    use->pcm.assign(std::max(k.pcm.size(), minSamples), 0);
    for (size_t i = 0; i < k.pcm.size(); i++) use->pcm[i] = (short)(k.pcm[i] * vol);
    use->hdr = WAVEHDR{};
    use->hdr.lpData = (LPSTR)use->pcm.data();
    use->hdr.dwBufferLength = (DWORD)(use->pcm.size() * sizeof(short));
    if (waveOutPrepareHeader(g_h, &use->hdr, sizeof use->hdr) != MMSYSERR_NOERROR) return;
    use->prepared = true;
    if (waveOutWrite(g_h, &use->hdr, sizeof use->hdr) != MMSYSERR_NOERROR) Unprepare(*use);
    g_lastUse = GetTickCount64();
}

DWORD WINAPI Worker(LPVOID) {
    for (;;) {
        WaitForSingleObject(g_wake, 250);
        int cue, closeWait;
        UINT dev;
        float vol;
        {
            std::lock_guard<std::mutex> l(g_mu);
            cue = g_pending, dev = g_dev, vol = g_vol, closeWait = g_closeWait;
            g_pending = -1;
            g_closeWait = -1;
        }
        if (cue >= 0) Write(cue, dev, vol);  // first: a cue asked for just before Close is heard
        if (closeWait >= 0) {
            CloseOut(closeWait);
            SetEvent(g_closed);
            continue;
        }
        if (g_h && AllDone() && GetTickCount64() - g_lastUse > 2500) CloseOut(0);
    }
}

void Start() {
    if (g_started) return;
    g_started = true;
    g_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_closed = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (HANDLE t = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr)) CloseHandle(t);
}

}  // namespace

void Play(Cue c, UINT dev, float volume) {
    if (c < 0 || c >= COUNT || volume <= 0) return;
    std::lock_guard<std::mutex> l(g_mu);
    const ULONGLONG now = GetTickCount64();
    if (c == MOVE) {
        if (now - g_lastMove < 35) return;  // a held key repeats: ticks, not a buzz
        g_lastMove = now;
    }
    Start();
    if (g_pending < 0 || c > g_pending) g_pending = c;  // one at a time: the weightier one (LAUNCH > BACK > ... > MOVE)
    g_dev = dev;
    g_vol = std::min(1.f, volume);
    SetEvent(g_wake);
}

void Close(int waitMs) {
    {
        std::lock_guard<std::mutex> l(g_mu);
        if (!g_started) return;
        g_closeWait = waitMs;
        ResetEvent(g_closed);
        SetEvent(g_wake);
    }
    WaitForSingleObject(g_closed, waitMs + 500);
}

const short* Samples(Cue c, size_t* frames) {
    const Clip& k = Get(c);
    *frames = k.frames;
    return k.pcm.data();
}

const char* Name(Cue c) {
    static const char* n[COUNT] = {"move", "tab", "confirm", "back", "launch"};
    return c >= 0 && c < COUNT ? n[c] : "?";
}

}  // namespace uisound
