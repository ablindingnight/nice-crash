"""Run the mixer output ladder with simulated waveOut calls. No sound device is opened.
Run on Windows with python -I tools/tests/ax_03_test.py and Zig on PATH.
"""
from pathlib import Path
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[2]
source = (ROOT / "sdk/ax.cpp").read_text(encoding="utf-8")


def span(first, after):
    start = source.index(first)
    return source[start:source.index(after, start)]


code = r"""
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <cstdio>
#include <string>
#include <vector>
using u32 = unsigned;
static HWAVEOUT g_wo;
static LONG g_waiting;
static WAVEHDR g_hdr[8];
static short g_bufs[8][4096];
static int kNBuf, kBuf = 1024, kRate = 32000, g_bufFrames, g_written, g_step, g_frac, g_blk, g_blkMode;
static int g_rounds, g_stall, g_stalled, failAt, failCount, opens, closes, live, invalid;
static size_t g_cur, g_next;
static std::string g_fail;
static std::string MmErr(MMRESULT) { return "injected"; }
struct Attempt { UINT dev; int rate; std::string name; };
static std::vector<Attempt> g_ladder{{1,32000,"one"}, {2,48000,"two"}};
static MMRESULT Open(HWAVEOUT* out, UINT, WAVEFORMATEX*, int, int, int) {
    if (*out || live) ++invalid;
    *out = (HWAVEOUT)g_hdr;
    ++opens;
    return 0;
}
static MMRESULT Prepare(HWAVEOUT, WAVEHDR* h, UINT) {
    if (h != &g_hdr[live] || h->dwFlags || h->dwBufferLength != g_bufFrames * 4u) ++invalid;
    if (opens <= failCount && live == failAt) return MMSYSERR_ERROR;
    ++live;
    h->dwFlags |= WHDR_PREPARED;
    return 0;
}
static void Release(HWAVEOUT, WAVEHDR* h, UINT) {
    if (!(h->dwFlags & WHDR_PREPARED) || (opens <= failCount && (h->dwFlags & WHDR_DONE))) ++invalid;
    h->dwFlags = 0;
    --live;
}
static void Close(HWAVEOUT) { if (live) ++invalid; ++closes; }
#define waveOutOpen Open
#define waveOutPrepareHeader Prepare
#define waveOutReset(x) ((void)0)
#define waveOutUnprepareHeader Release
#define waveOutClose Close
""" + span("void CloseDevice(", "// The feeder thread.") + r"""
static bool Try() {
    bool logFail = false;
""" + span("    for (size_t k = g_next;", "        static bool outWavTried;") + r"""
        return true;
    }
    return false;
}
int main() {
    for (kNBuf = 2; kNBuf <= 8; ++kNBuf) {
        for (failAt = 0; failAt < kNBuf; ++failAt) {
            for (failCount = 0; failCount <= 2; ++failCount) {
                g_next = opens = closes = 0;
                g_cur = 99;
                bool ok = Try();
                if (ok != (failCount < 2) || opens != (failCount ? 2 : 1) || closes != failCount) return 1;
                if (ok) {
                    if (!g_wo || g_cur != (size_t)failCount || live != kNBuf) return 2;
                    for (int i = 0; i < kNBuf; ++i)
                        if (!(g_hdr[i].dwFlags & WHDR_DONE)) return 3;
                    CloseDevice();
                }
                if (live || invalid || g_wo || opens != closes) return 4;
            }
        }
    }
    return 0;
}
"""

with tempfile.TemporaryDirectory() as folder:
    src = Path(folder) / "test.cpp"
    src.write_text(code, encoding="utf-8")
    for arch in ("x86", "x86_64"):
        exe = src.with_name(arch + ".exe")
        subprocess.run(["zig", "c++", "-std=c++17", "-target", arch + "-windows-gnu",
                        "-O1", "-g0", src, "-o", exe], check=True)
        subprocess.run([exe], timeout=10, check=True)
        print(arch, "passed")
