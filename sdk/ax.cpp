// Host SDK: AX audio. A software mixer for the game's voices: PCM16, PCM8 and DSP-ADPCM samples in the Wii's
// memory, linear sample-rate conversion, the volume envelope (VE) and the main L/R mix, at 32 kHz stereo. Voice
// state lives in the real VPB fields (Excite Truck's older AX: parameter block at VPB+0x138), so code that reads
// a voice's current address (VPB+0x1BC) sees it advance. The game's AX frame callback runs once per 96-sample
// frame (3 ms), paced by the retrace (sdk_ax_tick). Output goes through waveOut (winmm) from a ring buffer (see
// "output" below: device/format fallback, logging, test hooks).
// Not emulated yet: the aux (reverb) sends, surround, the low-pass filter and the Wii Remote speaker
// (AXRmtGetSamples reports no samples). NICECRASH_WAV=<file>: also write the mix to a WAV file (first 60 s; NICECRASH_WAV_SECS=<n> for longer).
// NICECRASH_MUTE: no output device.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <climits>
#include <cmath>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include "sdk.h"
bool sdk_vi_frame60();  // sdk/vi.cpp: the retraces' rate this run (display.frame_rate, or the display's with the V-sync lock)
#include "hostcfg.h"
#include "settings.h"
#include "audiodev.h"
u32 sdk_vi_retrace_count();  // sdk/vi.cpp
#include <vector>
bool sdk_vi_player_away();  // another window has been in front for a while
bool sdk_vi_holding();  // the menu or the focus pause holds the game

typedef void (*AXCallback)(void);
typedef void (*AXVoiceCallback)(void* vpb);

void sdk_tl(const char* what, int v);  // sdk/renderthread.cpp (NICECRASH_STALLLOG)
void sdk_tl_stall(double lateMs);
int sdk_prio_mask();  // sdk/thread.cpp
void sdk_thread_meter(const char* name);  // sdk/prof.cpp: NICECRASH_THREADLOG
double sdk_ax_seconds();
namespace {

const int kRate = 32000, kFrame = 96;
const int kVoices = 96;
const int kVpbSize = 0x400;  // larger than Excite Truck's AXVPB (0x138 + 0x120)
alignas(32) u8 g_vpb[kVoices][kVpbSize];
bool g_used[kVoices];
AXCallback g_frameCb;

// Offsets in the VPB (Excite Truck's AX; revolution/ax/AXVPB.h and AXPB.h under GAME_REXE01).
const int PB = 0x138;
const int PB_STATE = PB + 0x10, PB_TYPE = PB + 0x12, PB_MIX = PB + 0x14, PB_VE = PB + 0x74, PB_ADDR = PB + 0x78,
          PB_ADPCM = PB + 0x88, PB_SRC = PB + 0xB0, PB_ADPCMLOOP = PB + 0xBE;

inline u16& F16(u8* v, int off) { return *(u16*)(v + off); }
u32 Addr32(u8* v, int off) { return (u32)F16(v, off) << 16 | F16(v, off + 2); }
void SetAddr32(u8* v, int off, u32 a) {
    F16(v, off) = (u16)(a >> 16);
    F16(v, off + 2) = (u16)a;
}

// Host-side per-voice state that is not in the PB.
struct Mix {
    double frac;    // position between the two samples (0..1)
    s16 prev, cur;  // linear interpolation pair
    bool primed;
    s32 lastL, lastR;  // what it last added to the mix
};
Mix g_mix[kVoices];
// A voice cut off mid-wave (stopped, restarted or given up) would leave a step in the sound, a click. The Wii's AX library
// lets its last value run out over a few milliseconds instead (its "depop"); so does this: kPopKeep/256 of it is left
// after each sample, about 2 ms to nothing.
s32 g_popL, g_popR;
const int kPopKeep = 246;
void CutOff(Mix& m) {
    g_popL += m.lastL;
    g_popR += m.lastR;
    m.lastL = m.lastR = 0;
}

// PCM16 byte order in memory: little-endian by default (the host's CPU-built PCM, e.g. the game's MP3 decoder;
// sample banks stay in the disc's order because the port neutralises the game's byte-swap helpers).
// NICECRASH_PCMBE=1 reads big-endian, as the Wii DSP does.
bool g_pcmBE = getenv("NICECRASH_PCMBE") != nullptr;

int Index(void* vpb) { return (int)(((u8*)vpb - &g_vpb[0][0]) / kVpbSize); }

// Physical sample address (bytes) -> host pointer in the mapped Wii memory (MEM1 at 0x80000000, MEM2 at 0x90000000).
const u8* Mem(u32 byte) {
    u32 phys = byte & 0x1FFFFFFF;
    if (phys < 0x01800000) return (const u8*)(uintptr_t)(0x80000000u + phys);
    if (phys >= 0x10000000 && phys < 0x14000000) return (const u8*)(uintptr_t)(0x90000000u + (phys - 0x10000000));
    return nullptr;
}

// Decode the sample at the voice's current address, then advance (loop or stop at the end as the DSP does).
bool NextSample(u8* v, s16* out) {
    u16 format = F16(v, PB_ADDR + 2);
    u32 cur = Addr32(v, PB_ADDR + 0xC), end = Addr32(v, PB_ADDR + 8), loop = Addr32(v, PB_ADDR + 4);
    s32 s = 0;
    if (format == 0) {  // DSP-ADPCM: addresses in nibbles; each 16-nibble frame starts with a header byte
        if ((cur & 15) == 0) {
            const u8* h = Mem(cur >> 1);
            if (!h) return false;
            F16(v, PB_ADPCM + 0x22) = *h;  // pred_scale
            {
                static unsigned hdrs, bad;
                hdrs++;
                if ((*h >> 4) > 7 || (*h & 15) > 12) {
                    bad++;
                    static const bool log = getenv("NICECRASH_AXLOG") != nullptr;
                    static int told;
                    if (log && told++ < 200)
                        fprintf(stderr, "[ax] bad adpcm header %02x: voice %d at %08x (loop %08x, end %08x), volume %04x x %04x/%04x, mixed %.3f s\n",
                                *h, Index(v), cur, loop, end, F16(v, PB_VE), F16(v, PB_MIX), F16(v, PB_MIX + 4), sdk_ax_seconds());
                }
                if ((hdrs & 0xFFFF) == 0 && getenv("NICECRASH_AXLOG"))  // getenv per header was 5% of a race frame
                    fprintf(stderr, "[ax] adpcm headers %u, out of range %u\n", hdrs, bad);
            }
            cur += 2;
        }
        const u8* p = Mem(cur >> 1);
        if (!p) return false;
        int nib = (cur & 1) ? (*p & 15) : (*p >> 4);
        if (nib >= 8) nib -= 16;
        u16 ps = F16(v, PB_ADPCM + 0x22);
        int pred = (ps >> 4) & 7, scale = ps & 15;
        s32 c1 = (s16)F16(v, PB_ADPCM + pred * 4), c2 = (s16)F16(v, PB_ADPCM + pred * 4 + 2);
        s32 yn1 = (s16)F16(v, PB_ADPCM + 0x24), yn2 = (s16)F16(v, PB_ADPCM + 0x26);
        s32 x = ((nib << scale) << 11) + c1 * yn1 + c2 * yn2;
        x = (x + 1024) >> 11;
        if (x > 32767) x = 32767;
        if (x < -32768) x = -32768;
        F16(v, PB_ADPCM + 0x26) = (u16)yn1;
        F16(v, PB_ADPCM + 0x24) = (u16)x;
        s = x;
    } else if (format == 10) {  // PCM16, big-endian, addresses in samples
        const u8* p = Mem(cur * 2);
        if (!p) return false;
        s = g_pcmBE ? (s16)(p[0] << 8 | p[1]) : (s16)(p[1] << 8 | p[0]);
    } else if (format == 25) {  // PCM8, addresses in bytes
        const u8* p = Mem(cur);
        if (!p) return false;
        s = (s8)*p * 256;
    } else {
        return false;
    }
    *out = (s16)s;
    if (cur >= end) {
        if (F16(v, PB_ADDR)) {  // loopFlag
            cur = loop;
            if (format == 0 && F16(v, PB_TYPE) == 1) {  // streams restart the predictor from the loop context
                F16(v, PB_ADPCM + 0x22) = F16(v, PB_ADPCMLOOP);
                F16(v, PB_ADPCM + 0x24) = F16(v, PB_ADPCMLOOP + 2);
                F16(v, PB_ADPCM + 0x26) = F16(v, PB_ADPCMLOOP + 4);
            }
        } else {
            F16(v, PB_STATE) = 0;
            SetAddr32(v, PB_ADDR + 0xC, cur);
            return false;
        }
    } else {
        cur++;
    }
    SetAddr32(v, PB_ADDR + 0xC, cur);
    return true;
}

void MixFrame(s32* acc, int n) {
    static const bool noDepop = getenv("NICECRASH_AXNODEPOP") != nullptr;  // testing: hard cuts, as before
    for (int i = 0; i < kVoices; i++) {
        Mix& m = g_mix[i];
        if (!g_used[i]) {
            CutOff(m);
            continue;
        }
        u8* v = g_vpb[i];
        if (F16(v, PB_STATE) != 1) {
            CutOff(m);
            m.primed = false;
            continue;
        }
        if (!m.primed) CutOff(m);  // started anew
        double step = (double)Addr32(v, PB_SRC) / 65536.0;  // ratioHi:ratioLo (16.16)
        if (step <= 0) step = 1.0;
        double vol = F16(v, PB_VE) / 32768.0;  // 0x8000 = 1.0
        double vl = F16(v, PB_MIX) / 32768.0 * vol, vr = F16(v, PB_MIX + 4) / 32768.0 * vol;
        if (!m.primed) {
            static int logged = getenv("NICECRASH_AXLOG") ? 0 : 1000;
            if (logged < 40) {
                logged++;
                fprintf(stderr, "[ax] voice %d start: fmt %u type %u loop %u cur %08x end %08x loop %08x ratio %08x ve %04x mix %04x/%04x\n", i,
                        F16(v, PB_ADDR + 2), F16(v, PB_TYPE), F16(v, PB_ADDR), Addr32(v, PB_ADDR + 0xC), Addr32(v, PB_ADDR + 8),
                        Addr32(v, PB_ADDR + 4), Addr32(v, PB_SRC), F16(v, PB_VE), F16(v, PB_MIX), F16(v, PB_MIX + 4));
            }
            m.primed = true;
            m.frac = 0;
            if (!NextSample(v, &m.prev) || !NextSample(v, &m.cur)) {
                m.primed = false;
                continue;
            }
        }
        for (int k = 0; k < n; k++) {
            double s = m.prev + (m.cur - m.prev) * m.frac;
            acc[k * 2] += m.lastL = (s32)(s * vl);
            acc[k * 2 + 1] += m.lastR = (s32)(s * vr);
            m.frac += step;
            bool alive = true;
            while (m.frac >= 1.0 && alive) {
                m.frac -= 1.0;
                m.prev = m.cur;
                alive = NextSample(v, &m.cur);
            }
            if (!alive) {  // its sound ended here: let the last value run out within this block, not from the next one on
                m.primed = false;
                while (++k < n && !noDepop) {
                    m.lastL = m.lastL * kPopKeep / 256;
                    m.lastR = m.lastR * kPopKeep / 256;
                    acc[k * 2] += m.lastL;
                    acc[k * 2 + 1] += m.lastR;
                }
                break;
            }
        }
    }
    if (noDepop) g_popL = g_popR = 0;
    for (int k = 0; k < n && (g_popL | g_popR); k++) {
        g_popL = g_popL * kPopKeep / 256;
        g_popR = g_popR * kPopKeep / 256;
        acc[k * 2] += g_popL;
        acc[k * 2 + 1] += g_popR;
    }
}

// ---- output: ring buffer -> waveOut ----
// The mix is 32 kHz stereo 16-bit (the Wii's rate). The output is opened at the first of these that works:
//   the chosen device (audio.device) at 32000, 48000, 44100 Hz, then the system default (WAVE_MAPPER) at the same.
// audio.output_rate = 48000 | 44100 | 32000 puts that rate first; at 48000/44100 Fill resamples (cubic). An output
// that opens but takes no sound for 1.5 s moves on to the next entry (GitHub issue 2: a Wine HDMI sink stayed
// silent with no error). Every attempt and failure goes to stderr (the launcher's error log), with the device list.
// Test hooks: NICECRASH_AXFAIL=dev,map,32000,... (opens of the chosen device / the default / at that rate fail as if
// the driver refused them), NICECRASH_AXSTALL=<n> (the first n opened outputs take no sound), NICECRASH_AXLOSE=<s>
// (the device goes away after s seconds, once), NICECRASH_AXOUTWAV=<file> (what goes to the device, before the
// volume, at the output rate; first 60 s).
const int kRing = kRate * 2;  // 2 s of stereo frames
s16 g_ring[kRing * 2];
long long g_wr, g_rd;         // stereo frames, increasing (64-bit: 32-bit ones overflow after 18 hours)
CRITICAL_SECTION g_cs;
HWAVEOUT g_wo;     // the feeder thread's (closed and reopened when the device goes away)
bool g_outOn;      // sound output started (the ring is filled from then on)
// kBuf frames at 32 kHz (32 ms) per buffer, kNBuf buffers; more frames at higher rates, the same time. Testing the
// latency: NICECRASH_AXBUFMS=<ms per buffer, 8-64>, NICECRASH_AXNBUF=<buffers, 2-8>.
int kBuf = 1024, kNBuf = 4;
const int kBufMaxBase = 2048, kNBufMax = 8;
const int kBufMax = kBufMaxBase * 48000 / kRate;
WAVEHDR g_hdr[kNBufMax];
s16 g_bufs[kNBufMax][kBufMax * 2];
int g_bufFrames = 1024;  // per buffer at the output rate
long long g_written;     // frames given to waveOutWrite since the open (NICECRASH_AXLAT)
u32 g_step = 0x10000;    // ring frames per output frame, 16.16 (1.0 at 32 kHz: no resampling)
u32 g_frac;              // position between g_rd and g_rd + 1, 16.16
// The slack keeping below stretches or squeezes the sound by a frame in kSkipEvery. 0.6.0 did that by playing one
// frame twice, or leaving one out: a step in the wave 250 times a second, about 20 dB under the game's own mix
// (handoff/tools/port_tests/sound061/stretchcheck.py), likely to be heard as a buzz on held notes for the seconds it
// lasts. Now it reads the ring a little slower or faster for whole blocks of kSkipEvery frames (127/128 or 129/128 of
// the speed), between the frames by cubic interpolation: about 33 dB under the mix, 57 dB under it below 4 kHz. A
// block takes exactly one frame more or less, so at 32 kHz the position is back on a frame after it.
// NICECRASH_AXHARDTRIM=1 (testing): 0.6.0's way.
int g_blk;      // frames read in the current block of kSkipEvery
int g_blkMode;  // this block: 0 as it is, 1 squeezed (a frame less), -1 stretched (a frame more)
FILE* g_wav;
u32 g_wavFrames;
FILE* g_outWav;
u32 g_outWavFrames;

// Kept between the two clocks: the mix follows the retraces (the performance counter), the sound card plays by its
// own crystal. If the card is a little slow, sound would slowly fall behind the picture (up to the ring's 2 s); above
// kHigh queued, the sound is squeezed by one frame in kSkipEvery (0.8% faster, see g_blk) until it is back under kLow.
const long long kHigh = kRate / 5, kLow = kRate / 10;  // 200 ms, 100 ms
const int kSkipEvery = 128;
// The ring's slack: frames queued beyond what a fill takes. When the game stalls for a few retraces, the device plays
// silence (an underrun) and the retraces are caught up afterwards, so the mix makes up the missed sound: from then
// on that much more is queued for good (below kHigh nothing trimmed it), and the delay grew during a run (ring 34 ->
// 42 ms in a 60 s race on the Batocera laptop). So the least slack of each half second is measured, and what is
// above kSlack is dropped the same gradual way. NICECRASH_AXSLACK=<ms> changes the margin (-1: off).
int kSlack = kRate * 16 / 1000;
// The other way round, a slack under kLeast (a load, or a card a little faster than the clock) is built up again by
// stretching it by one frame in kSkipEvery (g_blk), before it runs out. Nothing did that before: each skip had to
// come first.
int kLeast = kRate * 6 / 1000;
// A PC that stalls now and then (busy, a slow disc, a driver) needs a thicker cushion than one that doesn't: each time
// the sound ran out, or nearly did (less than a buffer left while buffers waited for it, see g_waiting), the slack to
// keep grows by kGrow, up to kMostSlack, and shrinks by half of that after a minute without. It costs that much more
// delay, only there. NICECRASH_AXFIXED=1 (testing): always kSlack.
const int kGrow = kRate * 16 / 1000, kMostSlack = kRate * 64 / 1000;
int g_extra;         // kept beyond kSlack now
DWORD g_ranOutAt;    // the last time it ran out (0 = never)
DWORD g_shrunkAt;    // the last time g_extra shrank
long long g_minSlack = LLONG_MAX, g_dropLeft, g_addLeft;
DWORD g_slackAt;
bool g_trimming;
int g_trims;
int g_skips;  // "queued: skipped" events (the device clock check below reports them)
long long g_missed;  // frames (at kRate) the sound card had to be given as silence, not counting pauses
int g_gaps;          // buffers that had any
int g_reopens;       // the output was lost and opened again
volatile LONG g_pauses;  // the game paused because another window was in front
// Waiting for the sound (0.6.1). A buffer the device gives back used to be refilled at once with what the ring held,
// and silence for the rest: when the game had stalled for a moment, that silence went into the device's queue about
// 100 ms before it was due, while the game was often back long before then (0.6.0, a skip at the truck picker: 99 ms
// missing in 4 buffers). Now a buffer that would be short waits, as long as the device still has sound queued; it is
// filled as soon as the game has made a whole buffer, or with what there is when the device is about to run out. So
// a stall is covered by everything queued (the device's buffers and the ring), not only by the ring's slack, and
// normal play queues as much as before (handoff/PORT_SOUND_HOME_061.md: 147 against 145 ms in a simulation; a 150 ms
// stall loses 28 ms of sound instead of 115). NICECRASH_AXNOWAIT=1 (testing): the old way.
volatile LONG g_waiting;  // buffers back from the device and not refilled yet (sdk_ax_skipped makes their sound)
int g_waits, g_waitLogs;  // stalls the waiting covered (waits of 20 ms or more), and lines printed about them
int g_waitMost;           // the longest a buffer waited, ms (for the 30 s line)
int g_dry;                // rounds in which the device had nothing queued at all (after the start)

// Settings, read once on the game thread (Settings_Get's pointer is per thread).
std::string g_wantDev;
bool g_wine;  // running under Wine
int g_wantRate;  // 0 = auto

// The fallback ladder and where the feeder is on it.
struct Attempt {
    UINT dev;  // waveOut device number or WAVE_MAPPER
    int rate;
    std::string name;
};
std::vector<Attempt> g_ladder;
size_t g_next;      // the entry the next open starts from
size_t g_cur;       // the entry that is open
int g_rounds;       // whole ladders that failed (failures are logged for the first 2)
int g_stall;        // NICECRASH_AXSTALL: opens left that take no sound
bool g_stalled;     // this open takes no sound (test hook)
std::string g_fail; // NICECRASH_AXFAIL, ",dev,map,32000,"

// The pause menu: switch to the saved audio.device now (sdk_ax_set_device), and a test chime mixed into the output
// (sdk_ax_chime). A chime of its own on another waveOut handle would fail on a raw ALSA device the game holds.
volatile LONG g_switchReq;
std::string g_switchTo;  // under g_cs
volatile LONG g_chimeReq;
int g_chimePos = -1;  // frames into the chime, -1 = none

// Levels for the health line: peaks before and after the volume, and how long the focus mute was on.
int g_peakMix, g_peakOut;
bool g_mutedNow;
int g_muteChanges;

std::string MmErr(MMRESULT r) {
    char t[MAXERRORLENGTH] = "";
    waveOutGetErrorTextA(r, t, sizeof t);
    char b[MAXERRORLENGTH + 32];
    snprintf(b, sizeof b, "error %u (%s)", r, t[0] ? t : "?");
    return b;
}

void WavHeader(FILE* f, u32 frames, u32 rate);

// The sound ran out (or nearly did, see g_waiting): keep kGrow more in reserve, once per stall.
void MoreReserve() {
    const DWORD at = GetTickCount();
    EnterCriticalSection(&g_cs);
    if (!g_ranOutAt || at - g_ranOutAt >= 500) {  // once per gap, not per buffer
        g_extra = std::max(0, std::min(g_extra + kGrow, kMostSlack - kSlack));
        g_slackAt = at - 500;  // build it up from the next buffer on
    }
    g_ranOutAt = at ? at : 1;
    LeaveCriticalSection(&g_cs);
}

constexpr int kEdge = 64;  // frames to fade sound back in after an underrun (2 ms at 32 kHz)
bool Fill(WAVEHDR* h) {  // false: the device no longer takes buffers
    s16* d = (s16*)h->lpData;
    // audio.master (0-100), and silence while another window has the focus (audio.mute_unfocused, launched runs).
    const HostCfg& cfg = host_cfg();
    int gain = cfg.master * 256 / 100;
    bool muted = cfg.muteUnfocused && sdk_vi_player_away();
    if (muted) gain = 0;
    static int gainNow = gain;  // moves to `gain` within the buffer: no click
    const int gainFrom = gainNow, gainTo = gainNow = gain;
    if (muted != g_mutedNow) {
        g_mutedNow = muted;
        if (g_muteChanges++ < 40)
            fprintf(stderr, muted ? "[ax] muted: the game window is not in front (audio.mute_unfocused)\n"
                                  : "[ax] unmuted: the game window is in front\n");
    }
    EnterCriticalSection(&g_cs);
    long long queued = g_wr - g_rd;
    if (queued > kRate / 2) {  // half a second or more behind (the device was gone, a long stall): skip it at once
        fprintf(stderr, "[ax] %lld ms of sound queued: skipped\n", queued * 1000 / kRate);
        g_skips++;
        g_rd = g_wr - kLow;
        queued = kLow;
    }
    static const bool oldStall = getenv("NICECRASH_OLDSTALL") != nullptr;  // testing (sdk/vi.cpp)
    if (kSlack >= 0) {
        if (queued - kBuf < g_minSlack) g_minSlack = queued - kBuf;
        DWORD now = GetTickCount();
        if (!g_slackAt) g_slackAt = now;
        if (now - g_slackAt >= 500) {
            static const bool fixed = getenv("NICECRASH_AXFIXED") != nullptr;
            if (fixed) g_extra = 0;
            if (g_extra && now - g_ranOutAt >= 60000 && now - g_shrunkAt >= 60000) {
                g_extra -= std::min(g_extra, kGrow / 2);
                g_shrunkAt = now;
            }
            const int want = kSlack + g_extra;
            g_dropLeft = g_minSlack > want ? g_minSlack - want : 0;
            g_addLeft = oldStall ? 0
                      : g_extra && g_minSlack < want - kLeast ? want - g_minSlack
                      : g_minSlack < kLeast ? std::min<long long>(kLeast + kRate * 2 / 1000 - g_minSlack, kSlack) : 0;
            g_minSlack = LLONG_MAX;
            g_slackAt = now;
        }
    }
    if (!g_trimming && queued > kHigh) {
        g_trimming = true;
        if (g_trims++ < 5) fprintf(stderr, "[ax] %lld ms of sound queued: catching up\n", queued * 1000 / kRate);
    } else if (g_trimming && queued < kLow) {
        g_trimming = false;
    }
    s16 raw[kBufMax * 2];
    int missing = 0;  // frames the game had not made yet (underrun: played as silence)
    static const bool hardTrim = getenv("NICECRASH_AXHARDTRIM") != nullptr;
    for (int i = 0; i < g_bufFrames; i++) {
        if (hardTrim && (g_trimming || g_dropLeft > 0) && i % kSkipEvery == kSkipEvery - 1 && g_rd + 1 < g_wr) {
            g_rd++;  // drop one frame
            if (g_dropLeft > 0) g_dropLeft--;
        }
        int l = 0, r = 0;
        if (g_rd < g_wr) {
            long a = (long)(g_rd % kRing);
            l = g_ring[a * 2];
            r = g_ring[a * 2 + 1];
            if (g_frac && g_rd + 2 < g_wr && g_rd >= 1 && !hardTrim) {  // between two frames: cubic (Catmull-Rom)
                const long p = (long)((g_rd - 1) % kRing), b = (long)((g_rd + 1) % kRing),
                           c = (long)((g_rd + 2) % kRing);
                const double t = g_frac / 65536.0;
                for (int ch = 0; ch < 2; ch++) {
                    const double p0 = g_ring[p * 2 + ch], p1 = g_ring[a * 2 + ch], p2 = g_ring[b * 2 + ch],
                                 p3 = g_ring[c * 2 + ch];
                    const double v =
                        p1 + 0.5 * t * (p2 - p0 + t * (2 * p0 - 5 * p1 + 4 * p2 - p3 + t * (3 * (p1 - p2) + p3 - p0)));
                    (ch ? r : l) = v > 32767 ? 32767 : v < -32768 ? -32768 : (int)std::lround(v);
                }
            } else if (g_frac && g_rd + 1 < g_wr) {  // between two frames (48/44.1 kHz output), linear
                long b = (long)((g_rd + 1) % kRing);
                l += (int)((long long)(g_ring[b * 2] - l) * g_frac >> 16);
                r += (int)((long long)(g_ring[b * 2 + 1] - r) * g_frac >> 16);
            }
            if (hardTrim && g_addLeft > 0 && i % kSkipEvery == kSkipEvery / 2) {  // play this one again
                g_addLeft--;
            } else {
                // A squeezed or stretched block reads g_step / kSkipEvery more or less a frame, which adds up to one
                // frame over the block.
                const u32 step = g_blkMode > 0   ? g_step + g_step / kSkipEvery
                                 : g_blkMode < 0 ? g_step - g_step / kSkipEvery
                                                 : g_step;
                g_frac += step;
                g_rd += g_frac >> 16;
                g_frac &= 0xFFFF;
                if (++g_blk == kSkipEvery) {  // the block is over: the next one is as it is, squeezed or stretched
                    g_blk = 0;
                    g_blkMode = 0;
                    if (hardTrim) {
                    } else if ((g_trimming || g_dropLeft > 0) && g_rd + 1 < g_wr) {
                        g_blkMode = 1;
                        if (g_dropLeft > 0) g_dropLeft--;
                    } else if (g_addLeft > 0) {
                        g_blkMode = -1;
                        g_addLeft--;
                    }
                }
            }
        } else {  // underrun: the game made no sound yet (it stalls while loading)
            missing++;
        }
        // No clicks at a gap's edges: into a gap, the last sound fades to silence over ~2 ms instead of stopping
        // mid-wave; out of it, the sound fades back in over 2 ms (GitHub issue 2: "static" when the pre-race
        // screen loads, where the game stalls ~85 ms). g_edge: 0..kEdge, the share of the game's sound let through.
        static int g_edge = kEdge, g_lastL, g_lastR;
        static const bool noDeclick = getenv("NICECRASH_AXNODECLICK") != nullptr;  // testing: hard edges
        if (noDeclick) {
        } else if (g_rd >= g_wr && missing) {
            g_lastL = g_lastL * 15 / 16;
            g_lastR = g_lastR * 15 / 16;
            l = g_lastL;
            r = g_lastR;
            g_edge = 0;
        } else {
            if (g_edge < kEdge) {
                g_edge++;
                l = (l * g_edge + g_lastL * (kEdge - g_edge)) / kEdge;
                r = (r * g_edge + g_lastR * (kEdge - g_edge)) / kEdge;
            }
            g_lastL = l;
            g_lastR = r;
        }
        raw[i * 2] = (s16)l;
        raw[i * 2 + 1] = (s16)r;
        int al = l < 0 ? -l : l, ar = r < 0 ? -r : r;
        if (al > g_peakMix) g_peakMix = al;
        if (ar > g_peakMix) g_peakMix = ar;
        const int gn = gainTo == gainFrom ? gainTo : gainFrom + (gainTo - gainFrom) * i / g_bufFrames;
        d[i * 2] = (s16)(l * gn >> 8);
        d[i * 2 + 1] = (s16)(r * gn >> 8);
        al = al * gn >> 8;
        ar = ar * gn >> 8;
        if (al > g_peakOut) g_peakOut = al;
        if (ar > g_peakOut) g_peakOut = ar;
    }
    LeaveCriticalSection(&g_cs);
    // NICECRASH_WAVOUT=<file> (testing): what goes to the device, first 120 s, 16-bit stereo at the device rate.
    static FILE* wavOut = getenv("NICECRASH_WAVOUT") ? fopen(getenv("NICECRASH_WAVOUT"), "wb") : nullptr;
    static u32 wavOutFrames;
    if (wavOut && wavOutFrames < (u32)g_ladder[g_cur].rate * 120) {
        if (!wavOutFrames) WavHeader(wavOut, 0, g_ladder[g_cur].rate);
        fwrite(d, 4, g_bufFrames, wavOut);
        wavOutFrames += g_bufFrames;
        if (wavOutFrames % (g_bufFrames * 16) == 0) {
            WavHeader(wavOut, wavOutFrames, g_ladder[g_cur].rate);
            fseek(wavOut, 0, SEEK_END);
            fflush(wavOut);
        }
    }
    if (missing && !sdk_vi_holding()) {  // (silence in a pause is meant, and would use up the lines)
        static int logged;
        g_missed += (long long)missing * kRate / g_ladder[g_cur].rate;
        g_gaps++;
        if (sdk_vi_retrace_count() > 60) MoreReserve();  // (the first second is the start of everything)
        if (logged++ < 40)
            fprintf(stderr, "[ax] underrun: %d of %d frames missing (retrace %u)\n", missing, g_bufFrames, sdk_vi_retrace_count());
        sdk_tl("f.missing", missing);
    }
    // NICECRASH_STALLLOG: what the threads did up to the end of a gap of two buffers or more.
    static int run;
    if (missing >= g_bufFrames / 2) run++;
    else {
        if (run >= 2) sdk_tl_stall(350);
        run = 0;
    }
    // The test chime: two notes (E5, A5), 0.35 s each, at a fixed level over whatever plays (the menu has the focus).
    if (InterlockedExchange(&g_chimeReq, 0)) g_chimePos = 0;
    if (g_chimePos >= 0) {
        int rate = g_ladder[g_cur].rate, half = rate * 35 / 100;
        for (int i = 0; i < g_bufFrames && g_chimePos < 2 * half; i++, g_chimePos++) {
            int k = g_chimePos < half ? g_chimePos : g_chimePos - half;
            double f = g_chimePos < half ? 659.25 : 880.0;
            double env = std::min(1.0, std::min(k, half - k) / (rate * 0.015));
            int v = (int)(9000.0 * env * std::sin(2 * 3.14159265358979 * f * g_chimePos / rate));
            int l = d[i * 2] + v, r = d[i * 2 + 1] + v;
            d[i * 2] = (s16)(l > 32767 ? 32767 : l < -32768 ? -32768 : l);
            d[i * 2 + 1] = (s16)(r > 32767 ? 32767 : r < -32768 ? -32768 : r);
        }
        if (g_chimePos >= 2 * half) g_chimePos = -1;
    }
    if (g_outWav && g_outWavFrames < (u32)g_ladder[g_cur].rate * 60) {
        fwrite(raw, 4, g_bufFrames, g_outWav);
        g_outWavFrames += g_bufFrames;
        if (g_outWavFrames % (u32)(g_bufFrames * 16) == 0) {  // keep the header current (runs are often killed)
            WavHeader(g_outWav, g_outWavFrames, g_ladder[g_cur].rate);
            fseek(g_outWav, 0, SEEK_END);
            fflush(g_outWav);
        }
    }
    h->dwFlags &= ~WHDR_DONE;
    if (g_stalled) return true;  // test hook: the buffer never comes back
    MMRESULT e = waveOutWrite(g_wo, h, sizeof *h);
    g_written += g_bufFrames;
    if (e != MMSYSERR_NOERROR) {
        fprintf(stderr, "[ax] waveOutWrite failed: %s\n", MmErr(e).c_str());
        return false;
    }
    return true;
}

bool OpenDevice();
void CloseDevice(int prepared = kNBuf) {
    waveOutReset(g_wo);
    for (int i = 0; i < prepared; i++) waveOutUnprepareHeader(g_wo, &g_hdr[i], sizeof g_hdr[i]);
    waveOutClose(g_wo);
    g_wo = nullptr;
    // No buffer waits on a closed device: otherwise a long stall before the reopen would mix their sound ahead
    // (sdk_ax_skipped) and the delay would be that much longer after it.
    InterlockedExchange(&g_waiting, 0);
}

// The feeder thread. A device that goes away (a USB or Bluetooth headset switched off, a monitor's speakers on a
// cable pulled out) stops taking buffers or finishing them: the output is then reopened (the chosen device if it is
// back, otherwise the system default), every 2 s until it works, instead of staying silent until a restart. An output
// that never took a buffer is not reopened as it was: the next format/device on the ladder is tried instead.
DWORD WINAPI Feeder(void*) {
    sdk_thread_meter("sound-feeder");
    // Ahead of other programs: this thread needs a moment every few milliseconds, whatever else the PC does. Windows'
    // own service for sound threads, or the highest plain priority where there is none.
    if (sdk_prio_mask() & 1) {
        typedef HANDLE(WINAPI * SetMm)(const wchar_t*, DWORD*);
        DWORD task = 0;
        HMODULE av = g_wine ? nullptr : LoadLibraryA("avrt.dll");
        SetMm mm = av ? (SetMm)(void*)GetProcAddress(av, "AvSetMmThreadCharacteristicsW") : nullptr;
        if ((!mm || !mm(L"Pro Audio", &task)) && !SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL))
            fprintf(stderr, "[ax] the sound thread could not be put ahead of other programs (error %lu)\n", GetLastError());
    }
    DWORD start = GetTickCount(), lastDone = start, lastTry = 0, openedAt = start;
    // Test hook, NICECRASH_AXLOSE=<seconds>: act as if the device went away then (once).
    static DWORD loseAfter = getenv("NICECRASH_AXLOSE") ? (DWORD)(atof(getenv("NICECRASH_AXLOSE")) * 1000) : 0;
    int sinceReopen = -1;  // buffers played since a reopen (logged once it is clearly working)
    int played = 0;        // buffers played since this open
    bool healthLogged = false;
    // Device clock check: every 30 s, how fast the device really took sound. Logged (at most 20 times) when it is
    // more than 2% off the rate it was opened at, or sound had to be skipped: a sink that takes data too slowly or
    // in bursts (seen under Wine with WSLg's PulseAudio) shows up here with numbers.
    DWORD winStart = start;
    int winPlayed = 0, winSkips = 0, clockLogs = 0;
    long long winMissed = 0;
    int winGaps = 0, gapLogs = 0, winMutes = 0, winReopens = 0, winWaits = 0;
    LONG winPauses = 0;
    // Waiting for the sound (see g_waiting): when the latest buffer came back (the one after it started playing then),
    // and since when buffers have been waiting.
    static const bool noWait = getenv("NICECRASH_AXNOWAIT") != nullptr;
    LARGE_INTEGER qf, backAt{}, waitFrom{};
    QueryPerformanceFrequency(&qf);
    int backBefore = 0;  // buffers that were back after the last pass
    double leastLeft = 1e9;  // the least sound the device had left while buffers waited, ms
    bool waitRanOut = false;  // the device was about to run out before the game's sound came (a gap after all)
    static const double kWaitMargin = getenv("NICECRASH_AXWAITMS") ? atof(getenv("NICECRASH_AXWAITMS")) : 12.0;
    for (;;) {
        // The pause menu chose another output (also while none is open: the chosen one may be the one that works).
        if (InterlockedExchange(&g_switchReq, 0)) {
            EnterCriticalSection(&g_cs);
            std::string want = g_switchTo;
            LeaveCriticalSection(&g_cs);
            if (want != g_wantDev) {
                fprintf(stderr, "[ax] audio.device changed to \"%s\": switching\n", want.c_str());
                g_wantDev = want;
                if (g_wo) CloseDevice();
                g_next = 0;
                lastTry = GetTickCount() - 2000;
                continue;
            }
        }
        if (!g_wo) {
            if (GetTickCount() - lastTry >= 2000) {
                lastTry = GetTickCount();
                if (OpenDevice()) {
                    fprintf(stderr, "[ax] sound output reopened\n");
                    lastDone = openedAt = GetTickCount();
                    sinceReopen = 0;
                    played = 0;
                    healthLogged = false;
                    winStart = GetTickCount();
                    winPlayed = 0;
                    winSkips = g_skips;
                    backBefore = 0;  // a new device: no buffer is waiting
                    waitFrom.QuadPart = 0;
                    waitRanOut = false;
                    leastLeft = 1e9;
                    InterlockedExchange(&g_waiting, 0);
                }
            }
            Sleep(50);
            continue;
        }
        bool lost = false;
        // NICECRASH_AXLAT=1: every 5 s, the delay from the mix to the speaker as far as Windows (Wine) tells it: what was
        // written and not yet played by the device's own count, plus the ring; and how often every buffer had come
        // back at once (the device had nothing left queued: a gap, or close to one).
        static const bool latLog = getenv("NICECRASH_AXLAT") != nullptr;
        if (latLog && played > kNBuf) {
            static DWORD latAt;
            static double latSum, latMax, ringSum;
            static int latN, dry;
            int done = 0;
            for (int i = 0; i < kNBuf; i++) done += (g_hdr[i].dwFlags & WHDR_DONE) != 0;
            if (done == kNBuf) dry++;
            MMTIME t{};
            t.wType = TIME_SAMPLES;
            if (waveOutGetPosition(g_wo, &t, sizeof t) == MMSYSERR_NOERROR && t.wType == TIME_SAMPLES) {
                const int rate = g_ladder[g_cur].rate;
                EnterCriticalSection(&g_cs);
                long long ring = g_wr - g_rd;
                LeaveCriticalSection(&g_cs);
                double ms = (g_written - (long long)t.u.sample) * 1000.0 / rate + ring * 1000.0 / kRate;
                latSum += ms;
                ringSum += ring * 1000.0 / kRate;
                latN++;
                if (ms > latMax) latMax = ms;
            }
            if (!latAt) latAt = GetTickCount();
            if (GetTickCount() - latAt >= 5000 && latN) {
                fprintf(stderr, "[ax] delay %.0f ms average, %.0f ms most, ring %.0f ms (%d x %d ms buffers); device ran dry %d times; missing so far %lld ms in %d\n",
                        latSum / latN, latMax, ringSum / latN, kNBuf, g_bufFrames * 1000 / g_ladder[g_cur].rate, dry,
                        g_missed * 1000 / kRate, g_gaps);
                latAt = GetTickCount();
                latSum = latMax = ringSum = 0;
                latN = dry = 0;
            }
        }
        // Which buffers are back, and has the game made the sound to fill them? (g_waiting)
        int back = 0;
        for (int i = 0; i < kNBuf; i++) back += (g_hdr[i].dwFlags & WHDR_DONE) != 0;
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        if (back > backBefore) {  // one came back: the next one has been playing since about now
            backAt = now;
            lastDone = GetTickCount();
        }
        if (back == kNBuf && played > kNBuf) g_dry++;  // nothing left in the device at all
        const double bufMs = g_bufFrames * 1000.0 / g_ladder[g_cur].rate;
        // Ring frames one buffer takes (resampled, and the frames the trim may drop).
        const long long need = ((long long)g_bufFrames * g_step >> 16) + g_bufFrames / kSkipEvery + 2;
        int filled = 0;
        for (int i = 0; i < kNBuf && !lost; i++)
            if (g_hdr[i].dwFlags & WHDR_DONE) {
                if (!noWait && played >= kNBuf && !g_stalled) {
                    const int inDevice = kNBuf - back + filled;  // buffers still queued, one of them playing
                    const double left = inDevice ? inDevice * bufMs - (now.QuadPart - backAt.QuadPart) * 1000.0 / qf.QuadPart : 0;
                    EnterCriticalSection(&g_cs);
                    const bool whole = g_wr - g_rd >= need;
                    LeaveCriticalSection(&g_cs);
                    // Keep kWaitMargin ms in the device (two of this thread's 4 ms rounds, and Windows' own mixing);
                    // under Wine, where buffers can come back in bursts, a whole buffer besides the playing one.
                    const bool room = g_wine ? inDevice >= 2 : left > kWaitMargin;
                    if (!whole && room) {
                        if (!waitFrom.QuadPart) {
                            waitFrom = now;
                            sdk_tl("f.wait", (int)left);
                        }
                        if (left < leastLeft) leastLeft = left;
                        continue;
                    }
                    if (!whole && waitFrom.QuadPart) waitRanOut = true;  // the device is about to run out: fill as it is
                }
                sdk_tl("f.fill", i);
                lost = !Fill(&g_hdr[i]);
                sdk_tl("f.filled", i);
                filled++;
                played++;
                winPlayed++;
                if (sinceReopen >= 0 && ++sinceReopen == 100) {
                    fprintf(stderr, "[ax] sound playing again\n");
                    sinceReopen = -1;
                }
            }
        const int stillBack = back - filled;
        backBefore = stillBack;
        InterlockedExchange(&g_waiting, waitFrom.QuadPart ? stillBack : 0);
        if (waitFrom.QuadPart && !stillBack) {  // every buffer is filled again: the wait is over
            const int ms = (int)((now.QuadPart - waitFrom.QuadPart) * 1000 / qf.QuadPart);
            if (ms > g_waitMost) g_waitMost = ms;
            sdk_tl("f.waited", ms);
            if (!waitRanOut && ms >= 20) {  // (shorter waits are the retraces' own unevenness)
                g_waits++;
                // A close call (less than a buffer was left): on this PC the game stalls that long, so keep more in
                // reserve from now on, as after a gap; it goes back down after a minute without (g_extra).
                if (leastLeft < bufMs && sdk_vi_retrace_count() > 60) MoreReserve();
                if (ms >= 50 && g_waitLogs++ < 40)
                    fprintf(stderr, "[ax] the game stalled: buffers waited %d ms for its sound, and the device still had "
                                    "%.0f ms of it (retrace %u)\n", ms, leastLeft, sdk_vi_retrace_count());
            }
            waitFrom.QuadPart = 0;
            waitRanOut = false;
            leastLeft = 1e9;
        }
        // Once, 5 s after an open: is sound reaching the device, and is it loud? (A report with "out peak 0" and
        // "mix peak" > 0 means the volume or the focus mute; "mix peak 0" means the game made no sound.)
        if (GetTickCount() - winStart >= 30000) {
            double secs = (GetTickCount() - winStart) / 1000.0;
            int rate = g_ladder[g_cur].rate;
            double hz = winPlayed * (double)g_bufFrames / secs;
            int skips = g_skips - winSkips;
            if (clockLogs < 20 && (hz < rate * 0.98 || hz > rate * 1.02 || skips)) {
                clockLogs++;
                fprintf(stderr, "[ax] device clock: %.0f Hz over %.0f s (opened at %d Hz), %d skips\n", hz, secs, rate, skips);
            }
            // The lines for single gaps and mutes stop after 40; this goes on telling whether they do, and which kind.
            const LONG pauses = g_pauses;
            if ((g_gaps != winGaps || g_muteChanges != winMutes || pauses != winPauses || g_reopens != winReopens ||
                 g_waits != winWaits) && gapLogs++ < 200)
                fprintf(stderr, "[ax] last %.0f s: %lld ms missing in %d buffers, %d mute changes, %ld pauses, %d reopened; "
                                "reserve %d ms; %d stalls covered by waiting (longest wait %d ms), device empty %d times\n",
                        secs, (g_missed - winMissed) * 1000 / kRate, g_gaps - winGaps, g_muteChanges - winMutes, pauses - winPauses,
                        g_reopens - winReopens, (kSlack + g_extra) * 1000 / kRate, g_waits - winWaits, g_waitMost, g_dry);
            g_waitMost = 0;
            winWaits = g_waits;
            winMissed = g_missed;
            winGaps = g_gaps;
            winMutes = g_muteChanges;
            winPauses = pauses;
            winReopens = g_reopens;
            winStart = GetTickCount();
            winPlayed = 0;
            winSkips = g_skips;
        }
        if (!healthLogged && played > kNBuf && GetTickCount() - openedAt > 5000) {
            healthLogged = true;
            EnterCriticalSection(&g_cs);
            int pm = g_peakMix, po = g_peakOut;
            g_peakMix = g_peakOut = 0;
            LeaveCriticalSection(&g_cs);
            const Attempt& a = g_ladder[g_cur];
            fprintf(stderr, "[ax] output ok: \"%s\" %d Hz, %d buffers in %.1f s, mix peak %d, out peak %d, volume %d%%%s\n",
                    a.name.c_str(), a.rate, played, (GetTickCount() - openedAt) / 1000.0, pm, po, host_cfg().master,
                    g_mutedNow ? ", muted (window not in front)" : "");
        }
        if (!lost && GetTickCount() - lastDone > 1500) {  // nothing played for 1.5 s: stuck
            lost = true;
            if (played <= kNBuf) {  // this output never took sound: try the next entry, not the same again
                const Attempt& a = g_ladder[g_cur];
                fprintf(stderr, "[ax] \"%s\" at %d Hz took no sound for 1.5 s: trying the next output\n", a.name.c_str(), a.rate);
                g_next = g_cur + 1;
            }
        }
        if (loseAfter && GetTickCount() - start > loseAfter) {
            loseAfter = 0;
            lost = true;
        }
        if (lost) {
            fprintf(stderr, "[ax] sound output lost: reopening\n");
            g_reopens++;
            CloseDevice();
            if (played > kNBuf) {  // it was working (the device went away): the preferred output again, in 2 s
                g_next = 0;
                lastTry = GetTickCount();
            } else {  // it never worked (no sound taken, or the first writes refused): the next entry at once
                g_next = g_cur + 1;
                lastTry = GetTickCount() - 2000;
            }
            continue;
        }
        Sleep(4);
    }
}

void WavHeader(FILE* f, u32 frames, u32 rate) {
    u32 data = frames * 4, v;
    fseek(f, 0, SEEK_SET);
    fwrite("RIFF", 1, 4, f);
    v = 36 + data;
    fwrite(&v, 4, 1, f);
    fwrite("WAVEfmt ", 1, 8, f);
    v = 16;
    fwrite(&v, 4, 1, f);
    u16 fmt[2] = {1, 2};
    fwrite(fmt, 2, 2, f);
    v = rate;
    fwrite(&v, 4, 1, f);
    v = rate * 4;
    fwrite(&v, 4, 1, f);
    u16 ba[2] = {4, 16};
    fwrite(ba, 2, 2, f);
    fwrite("data", 1, 4, f);
    fwrite(&data, 4, 1, f);
}

void OpenOutput() {
    static bool done;
    if (done) return;
    done = true;
    InitializeCriticalSection(&g_cs);
    if (const char* b = getenv("NICECRASH_AXBUFMS")) {
        int ms = atoi(b);
        kBuf = (ms < 8 ? 8 : ms > 64 ? 64 : ms) * kRate / 1000;
    }
    if (const char* sl = getenv("NICECRASH_AXSLACK")) kSlack = atoi(sl) < 0 ? -1 : atoi(sl) * kRate / 1000;
    if (const char* n = getenv("NICECRASH_AXNBUF")) kNBuf = atoi(n) < 2 ? 2 : atoi(n) > kNBufMax ? kNBufMax : atoi(n);
    if (const char* w = getenv("NICECRASH_WAV")) {
        g_wav = fopen(w, "wb");
        if (g_wav) WavHeader(g_wav, 0, kRate);
    }
    if (getenv("NICECRASH_MUTE")) return;
    g_wantDev = Settings_Get("audio.device");
    g_wantRate = atoi(Settings_Get("audio.output_rate"));
    if (g_wantRate != 32000 && g_wantRate != 44100 && g_wantRate != 48000) g_wantRate = 0;
    if (const char* f = getenv("NICECRASH_AXFAIL")) g_fail = std::string(",") + f + ",";
    if (const char* s = getenv("NICECRASH_AXSTALL")) g_stall = atoi(s);
    typedef const char*(__cdecl * WineVer)(void);
    if (WineVer wv = (WineVer)(void*)GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_version")) {
        fprintf(stderr, "[ax] running under Wine %s\n", wv());
        g_wine = true;
        // Wine's waveOut queues all 4 buffers ahead of PulseAudio's own latency: 4 x 32 ms came out as ~145 ms from
        // mix to speaker on Batocera, 4 x 16 ms (with the slack trim) as ~75 ms, with no more underruns than before
        // (null-sink measurement, handoff/knowledge/PORT_PERF_INTEL_2026-12-14.md). Windows keeps 32 ms.
        if (!getenv("NICECRASH_AXBUFMS")) kBuf = 16 * kRate / 1000;
    }
    fprintf(stderr, "[ax] audio.device \"%s\", audio.output_rate %s\n", g_wantDev.c_str(),
            g_wantRate ? std::to_string(g_wantRate).c_str() : "auto");
    if (!OpenDevice()) fprintf(stderr, "[ax] no audio output device (trying again every 2 s)\n");
    g_outOn = true;
    CreateThread(nullptr, 0, Feeder, nullptr, 0, nullptr);
}

// Opens the first entry of the ladder that works, from g_next on. The device list is logged when it changes.
bool OpenDevice() {
    std::vector<AudioDev> list = AudioDev_List();
    static std::string lastList;
    std::string desc;
    for (auto& d : list) {
        char b[600];
        // The short name is Windows' old sound interface's (31 characters at most); the game matches on the full one.
        snprintf(b, sizeof b, "[ax]   device %u: \"%s\"%s%s%s\n", d.id, d.name.c_str(),
                 d.name != d.waveName ? " (short name: \"" : "", d.name != d.waveName ? d.waveName.c_str() : "",
                 d.name != d.waveName ? "\")" : "");
        desc += b;
    }
    // Which device "system default" is: under Wine it follows the Linux sound server's default output, which may not
    // be the one the TV is on.
    int pref = AudioDev_PreferredId();
    std::string defEp = AudioDev_DefaultEndpointName();
    std::string prefName;
    for (auto& d : list)
        if ((int)d.id == pref) prefName = d.name;
    char db[700];
    snprintf(db, sizeof db, "[ax] system default plays on: %s%s%s%s%s\n",
             prefName.empty() ? "(unknown)" : "\"", prefName.c_str(), prefName.empty() ? "" : "\"",
             defEp.empty() || defEp == prefName ? "" : "; default endpoint: ", defEp == prefName ? "" : defEp.c_str());
    desc += db;
    if (desc != lastList) {
        lastList = desc;
        fprintf(stderr, "[ax] %u output devices:\n%s", (unsigned)list.size(), desc.c_str());
    }
    int found = AudioDev_Find(list, g_wantDev);
    if (!g_wantDev.empty() && g_wantDev != "default") {
        static std::string lastFind;
        std::string f = found >= 0 ? list[found].name : std::string();
        if (f != lastFind || g_rounds == 0) {
            lastFind = f;
            if (found >= 0) fprintf(stderr, "[ax] audio.device \"%s\" is device %u \"%s\"\n", g_wantDev.c_str(), list[found].id, f.c_str());
            else if (AudioDev_Ambiguous(list, g_wantDev))
                fprintf(stderr, "[ax] audio.device \"%s\" is a cut name several devices share (saved by v0.4.1 or older): using the "
                                "system default; choose the device again in the launcher\n", g_wantDev.c_str());
            else fprintf(stderr, "[ax] audio.device \"%s\" not found: using the system default\n", g_wantDev.c_str());
        }
    }
    // Under Wine with no sound-server "default" entry, "system default" is just device 0: prefer the screen's own HDMI
    // output when exactly one entry is named after a screen, and say so either way.
    int screen = -1;
    if (found < 0 && (g_wantDev.empty() || g_wantDev == "default") && AudioDev_ServerMissing(list, g_wine)) {
        const int lin = AudioDev_LinuxDefault(list);
        screen = lin >= 0 ? lin : AudioDev_ScreenOutput(list);
        static std::string lastWarn = "\x01";  // the first warning prints even when the name is unknown
        std::string w = screen >= 0 ? list[screen].name : prefName;
        if (w != lastWarn) {
            lastWarn = w;
            if (lin >= 0)
                fprintf(stderr, "[ax] Wine lists no \"default\" output (the system's sound server can't be reached "
                                "from Wine), so \"system default\" would play on \"%s\": playing on \"%s\" instead, "
                                "the Linux sound server's default output (from pactl)\n",
                        prefName.empty() ? "device 0" : prefName.c_str(), list[screen].name.c_str());
            else if (screen >= 0)
                fprintf(stderr, "[ax] Wine lists no \"default\" output (the system's sound server can't be reached from Wine), "
                                "so \"system default\" would play on \"%s\": playing on \"%s\" instead, the connected "
                                "screen's own sound\n", prefName.empty() ? "device 0" : prefName.c_str(), list[screen].name.c_str());
            else
                fprintf(stderr, "[ax] warning: Wine lists no \"default\" output (the system's sound server can't be reached "
                                "from Wine): \"system default\" plays on \"%s\", which may not be your TV or speakers. If "
                                "there's no sound, choose your TV's entry in the launcher: Settings > Audio > Output device\n",
                        prefName.empty() ? "device 0" : prefName.c_str());
        }
        if (screen >= 0) found = screen;
    }
    std::vector<int> rates = {kRate, 48000, 44100};
    if (g_wantRate) {
        for (size_t i = 0; i < rates.size(); i++)
            if (rates[i] == g_wantRate) rates.erase(rates.begin() + i);
        rates.insert(rates.begin(), g_wantRate);
    }
    g_ladder.clear();
    if (found >= 0)
        for (int r : rates) g_ladder.push_back({list[found].id, r, list[found].name});
    for (int r : rates) g_ladder.push_back({WAVE_MAPPER, r, "system default"});
    if (g_next >= g_ladder.size()) {
        g_next = 0;
        g_rounds++;
    }
    bool logFail = g_rounds < 2;
    for (size_t k = g_next; k < g_ladder.size(); k++) {
        const Attempt& a = g_ladder[k];
        WAVEFORMATEX wf{};
        wf.wFormatTag = WAVE_FORMAT_PCM;
        wf.nChannels = 2;
        wf.nSamplesPerSec = a.rate;
        wf.wBitsPerSample = 16;
        wf.nBlockAlign = 4;
        wf.nAvgBytesPerSec = a.rate * 4;
        MMRESULT e;
        char tok[16];
        snprintf(tok, sizeof tok, ",%d,", a.rate);
        if (g_fail.find(a.dev == WAVE_MAPPER ? ",map," : ",dev,") != std::string::npos) e = MMSYSERR_BADDEVICEID;  // test hook
        else if (g_fail.find(tok) != std::string::npos || g_fail.find(",all,") != std::string::npos) e = WAVERR_BADFORMAT;
        else e = waveOutOpen(&g_wo, a.dev, &wf, 0, 0, CALLBACK_NULL);
        if (e != MMSYSERR_NOERROR) {
            g_wo = nullptr;
            if (logFail) fprintf(stderr, "[ax] open \"%s\" at %d Hz stereo 16-bit failed: %s\n", a.name.c_str(), a.rate, MmErr(e).c_str());
            continue;
        }
        g_bufFrames = kBuf * a.rate / kRate;
        int prepared = 0;
        for (; prepared < kNBuf; ++prepared) {
            WAVEHDR& h = g_hdr[prepared];
            h = WAVEHDR{};
            h.lpData = (LPSTR)g_bufs[prepared];
            h.dwBufferLength = g_bufFrames * 4;
            MMRESULT p = waveOutPrepareHeader(g_wo, &h, sizeof h);
            if (p != MMSYSERR_NOERROR) {
                if (logFail) fprintf(stderr, "[ax] waveOutPrepareHeader failed: %s\n", MmErr(p).c_str());
                break;
            }
        }
        if (prepared != kNBuf) {
            CloseDevice(prepared);
            continue;  // try the next format or output, just as for a failed open
        }
        for (int i = 0; i < kNBuf; ++i) g_hdr[i].dwFlags |= WHDR_DONE;
        g_cur = k;
        g_next = k;  // a reopen after a loss tries this again first (unless it never played: Feeder moves on)
        g_rounds = 0;
        g_written = 0;
        g_step = (u32)(((unsigned long long)kRate << 16) / a.rate);
        g_frac = 0;
        g_blk = g_blkMode = 0;
        g_stalled = g_stall > 0;
        if (g_stall > 0) g_stall--;
        static bool outWavTried;
        if (!outWavTried) {
            outWavTried = true;
            if (const char* w = getenv("NICECRASH_AXOUTWAV")) g_outWav = fopen(w, "wb");
        }
        if (g_outWav) {  // restarted at each open: the file holds the latest output, at its rate
            WavHeader(g_outWav, g_outWavFrames, g_ladder[g_cur].rate);
            fseek(g_outWav, 0, SEEK_END);
        }
        fprintf(stderr, "[ax] sound output: \"%s\" at %d Hz stereo 16-bit (%d ms buffers x %d)%s%s\n", a.name.c_str(), a.rate,
                g_bufFrames * 1000 / a.rate, kNBuf, a.rate != kRate ? ", resampled from 32000 Hz" : "",
                g_stalled ? " [AXSTALL: takes no sound]" : "");
        return true;
    }
    if (logFail) fprintf(stderr, "[ax] no output format worked on any device\n");
    g_next = g_ladder.size();  // next call: a new round from the top
    return false;
}

void Push(const s32* acc, int n) {
    s16 out[kFrame * 2];
    for (int i = 0; i < n * 2; i++) out[i] = (s16)(acc[i] > 32767 ? 32767 : acc[i] < -32768 ? -32768 : acc[i]);
    static const u32 wavSecs = getenv("NICECRASH_WAV_SECS") ? (u32)atoi(getenv("NICECRASH_WAV_SECS")) : 60;
    if (g_wav && g_wavFrames < (u32)kRate * wavSecs) {
        // With NICECRASH_AXLAT: every second, which frame of the NICECRASH_WAV file was mixed when (wall clock, the
        // same clock as Linux's under Wine), to line a recording of the device's output up with the mix.
        static const bool latLog = getenv("NICECRASH_AXLAT") != nullptr;
        if (latLog && g_wavFrames % kRate < (u32)n) {
            FILETIME ft;
            GetSystemTimePreciseAsFileTime(&ft);
            unsigned long long t = (unsigned long long)ft.dwHighDateTime << 32 | ft.dwLowDateTime;
            fprintf(stderr, "[ax] clock: wav frame %u mixed at unix %.4f\n", g_wavFrames, t / 1e7 - 11644473600.0);
        }
        fwrite(out, 4, n, g_wav);
        g_wavFrames += n;
        if (g_wavFrames % (kRate / 2) < (u32)n) {  // keep the header current (runs are often killed)
            long pos = ftell(g_wav);
            WavHeader(g_wav, g_wavFrames, kRate);
            fseek(g_wav, pos, SEEK_SET);
            fflush(g_wav);
        }
    }
    if (!g_outOn) return;
    EnterCriticalSection(&g_cs);
    if (g_wr - g_rd > kRing - n) g_rd = g_wr - (kRing - n);  // overrun: drop the oldest
    for (int i = 0; i < n; i++) {
        long w = (long)((g_wr + i) % kRing);
        g_ring[w * 2] = out[i * 2];
        g_ring[w * 2 + 1] = out[i * 2 + 1];
    }
    g_wr += n;
    LeaveCriticalSection(&g_cs);
}

double g_produced;  // frames mixed so far
u32 g_ticks;

}  // namespace

void sdk_ax_set_device(const char* name) {
    if (!g_outOn) return;  // no output thread (NICECRASH_MUTE, or not started yet): the next start reads the setting
    EnterCriticalSection(&g_cs);
    g_switchTo = name ? name : "";
    LeaveCriticalSection(&g_cs);
    InterlockedExchange(&g_switchReq, 1);
}
void sdk_ax_count_pause() { InterlockedIncrement(&g_pauses); }
void sdk_ax_chime() {
    if (g_outOn) InterlockedExchange(&g_chimeReq, 1);
}
// The output the game plays on now ("" before one opens), for the pause menu.
std::string sdk_ax_output_name() {
    if (!g_wo || g_cur >= g_ladder.size()) return std::string();
    return g_ladder[g_cur].name;
}

double sdk_ax_seconds() { return g_produced / kRate; }  // audio mixed so far (NICECRASH_SPEEDLOG)
// For the stall test hook (sdk/vi.cpp, NICECRASH_STALLTEST): sound the device was given as silence so far, ms, and the
// stalls the waiting covered.
void sdk_ax_test_counts(double* missedMs, int* covered) {
    *missedMs = g_missed * 1000.0 / kRate;
    *covered = g_waits;
}

// Retraces whose sound was mixed ahead of them (sdk_ax_pump): their sdk_ax_tick only counts them off.
static int g_ahead;
static void Tick();
// Called on every emulated retrace (59.94 Hz): run AX frames until the mix has caught up with that much time.
void sdk_ax_tick() {
    if (g_ahead > 0) {
        g_ahead--;
        return;
    }
    Tick();
}
// While the game waits on the render thread (rt_call), `due` retraces have fallen due without being delivered: mix
// their sound now, as the Wii's audio interrupt would keep going, so the music doesn't stop during loads.
void sdk_ax_pump(int due) {
    while (g_ahead < due) {
        g_ahead++;
        Tick();
    }
}
// The video skipped `n` overdue retraces (a long stall): those were never delivered, so their sound is not owed again.
// Without a pump (the game itself was busy), the sound that ran out meanwhile is gone, but the queue is filled up to
// its usual slack again: otherwise the next short wait would be a skip too. Buffers that waited for the sound
// (g_waiting) are part of that queue: their sound is made too, so the sound goes on where it was, without a gap and
// without the delay growing.
void sdk_ax_skipped(int n) {
    int owed = n - g_ahead;
    g_ahead = n >= g_ahead ? 0 : g_ahead - n;
    static const bool oldStall = getenv("NICECRASH_OLDSTALL") != nullptr;  // testing (sdk/vi.cpp)
    while (!oldStall && g_outOn && owed-- > 0) {
        EnterCriticalSection(&g_cs);
        const bool low = g_wr - g_rd < kBuf * (1 + (long long)g_waiting) + kSlack + g_extra;
        LeaveCriticalSection(&g_cs);
        if (!low) break;
        Tick();
    }
}
static void Tick() {
    OpenOutput();
    g_ticks++;
    sdk_tl("a.mix", (int)g_ticks);
    double target = g_ticks * (double)kRate / (sdk_vi_frame60() ? 60.0 : 60000.0 / 1001.0);  // the retraces' rate
    while (g_produced + kFrame <= target) {
        if (g_frameCb) g_frameCb();
        s32 acc[kFrame * 2] = {};
        MixFrame(acc, kFrame);
        Push(acc, kFrame);
        g_produced += kFrame;
    }
    sdk_tl("a.mixed", 0);
}

extern "C" {

void AIInit(void* stack) {}
void AIReset(void) {}
void AXInit(void) { sdk_log("AXInit"); }
void AXQuit(void) {}
void AXSetMode(u32 mode) {}
AXCallback AXRegisterCallback(AXCallback cb) {
    AXCallback o = g_frameCb;
    g_frameCb = cb;
    return o;
}

void* AXAcquireVoice(u32 prio, AXVoiceCallback cb, u32 context) {
    for (int i = 0; i < kVoices; i++) {
        if (!g_used[i]) {
            g_used[i] = true;
            memset(g_vpb[i], 0, kVpbSize);
            CutOff(g_mix[i]);
            memset(&g_mix[i], 0, sizeof g_mix[i]);
            *(u32*)(g_vpb[i] + 0x0C) = prio;     // priority
            *(u32*)(g_vpb[i] + 0x10) = (u32)(uintptr_t)cb;
            *(u32*)(g_vpb[i] + 0x14) = context;  // userContext
            *(u32*)(g_vpb[i] + 0x18) = i;        // index
            SetAddr32(g_vpb[i], PB_SRC, 0x10000);  // ratio 1.0
            return g_vpb[i];
        }
    }
    return nullptr;
}

void AXFreeVoice(void* vpb) {
    int i = Index(vpb);
    if (i >= 0 && i < kVoices) {
        g_used[i] = false;
        F16(g_vpb[i], PB_STATE) = 0;
    }
}

void AXSetVoiceAddr(void* vpb, const void* addr) {
    memcpy((u8*)vpb + PB_ADDR, addr, 0x10);
    int i = Index(vpb);
    if (i >= 0 && i < kVoices) g_mix[i].primed = false;
}
void AXSetVoiceAdpcm(void* vpb, const void* adpcm) { memcpy((u8*)vpb + PB_ADPCM, adpcm, 0x28); }
void AXSetVoiceAdpcmLoop(void* vpb, const void* loop) { memcpy((u8*)vpb + PB_ADPCMLOOP, loop, 6); }
void AXSetVoiceMix(void* vpb, const void* mix) { memcpy((u8*)vpb + PB_MIX, mix, 0x30); }
void AXSetVoiceRmtMix(void*, const void*) {}
void AXSetVoiceRmtOn(void*, u16) {}
void AXSetVoiceSrc(void* vpb, const void* src) { memcpy((u8*)vpb + PB_SRC, src, 0xE); }
void AXSetVoiceSrcRatio(void* vpb, f32 ratio) { SetAddr32((u8*)vpb, PB_SRC, (u32)(ratio * 65536.0f)); }
void AXSetVoiceSrcType(void*, u32) {}
void AXSetVoiceState(void* vpb, u16 state) { F16((u8*)vpb, PB_STATE) = state; }
void AXSetVoiceType(void* vpb, u16 type) { F16((u8*)vpb, PB_TYPE) = type; }
void AXSetVoiceVe(void* vpb, const void* ve) { memcpy((u8*)vpb + PB_VE, ve, 4); }
s32 AXRmtGetSamples(s32, void*, s32) { return 0; }
s32 AXRmtAdvancePtr(s32, s32) { return 0; }

}  // extern "C"
