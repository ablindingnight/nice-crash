"""Opt-in Windows custom music check. Requires NumPy and local FFmpeg with libmp3lame.

    python -I tools/tests/mp3_check.py --nand build/tests/t/nand0 --exe path/to/game.exe
    python -I tools/tests/mp3_check.py --wav path/to/recorded_mix.wav

Repeat --exe to test multiple builds in sequence. Use only a disposable test NAND
that starts on the first profile. Reuse --wav for recordings of this exact input
sequence. Inspect the printed sheets before accepting a result. No sound device,
real input, network, or shipped game data needed by the signal analysis.
"""
import argparse
import hashlib
from itertools import groupby
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import wave

import numpy as np

ROOT = Path(__file__).resolve().parents[2]
TRACKS = [('01-mono', 64, 440, 440, 3), ('02-stereo', 192, 550, 880, 0), ('03-joint', 128, 660, 990, 1)]
PREVIEWS = [(60, 0), (69, 1), (78, 2), (87, 1)]
KEYS = (','.join(f'{i}:2' for i in range(790, 2191, 200)) +
        ',2600:PLUS,2900:DOWN,3100:DOWN,3300:2,3600:DOWN,4140:DOWN,4680:DOWN,5220:UP,5760:1')
RATE = 32000


def ffmpeg(*args):
    return subprocess.check_output(['ffmpeg', '-nostdin', '-loglevel', 'error', '-threads', '1',
                                    '-filter_threads', '1', *args])


def generate(folder):
    """The filename order matches the preview rows. Verify the MPEG-1 Layer III header."""
    def signal(hz):
        return (f'(0.24+0.06*sin(2*PI*3*t))*(sin(2*PI*{hz}*t)+0.2*sin(2*PI*{hz*2}*t)'
                f'+0.11*sin(2*PI*{hz*3}*t))')

    folder.mkdir()
    refs = []
    for name, kbps, left, right, mode in TRACKS:
        expr = signal(left) if mode == 3 else signal(left) + '|' + signal(right)
        path = folder / (name + '.mp3')
        ffmpeg('-f', 'lavfi', '-i', 'aevalsrc=' + expr + ':s=44100:d=16', '-c:a', 'libmp3lame',
               '-threads', '1', '-joint_stereo', str(int(mode == 1)), '-b:a', f'{kbps}k',
               '-write_xing', '0', '-id3v2_version', '0', path)
        header = path.read_bytes()[:4]
        bitrate = {64: 5, 128: 9, 192: 11}[kbps]
        if header[:2] != b'\xff\xfb' or header[2] >> 4 != bitrate or header[3] >> 6 != mode:
            raise ValueError(f'Unexpected MP3 format for {name}: {header.hex()}')
        raw = ffmpeg('-i', path, '-ac', '2', '-ar', str(RATE), '-f', 's16le', '-')
        pcm = np.frombuffer(raw, dtype='<i2').reshape(-1, 2)
        peaks, fractions = spectrum(pcm[RATE:2 * RATE])
        if tuple(peaks) != (left, right) or min(fractions) < 0.85:
            raise ValueError(f'Invalid FFmpeg reference for {name}')
        refs.append((peaks, fractions))
    return refs


def spectrum(samples):
    """Peak frequency and fraction of power within 5 Hz of it, per one-second channel."""
    power = abs(np.fft.rfft(samples * np.hanning(RATE)[:, None], axis=0)) ** 2
    peaks = power.argmax(axis=0)
    fractions = [power[max(0, p-5):p+6, i].sum() / max(1, power[:, i].sum()) for i, p in enumerate(peaks)]
    return peaks, np.array(fractions)


def check(path, refs):
    print(path)
    with wave.open(str(path), 'rb') as wav:
        if (wav.getframerate(), wav.getnchannels(), wav.getsampwidth()) != (RATE, 2, 2):
            raise ValueError('Expected the 32 kHz stereo signed 16-bit NICECRASH_WAV mix')
        mix = np.frombuffer(wav.readframes(wav.getnframes()), dtype='<i2').reshape(-1, 2)
    okay = True
    for start, index in PREVIEWS:
        # Switch latency varies. Skip the first second and allow up to five
        # seconds of startup. Inspect the last three full seconds before moving.
        end = start + 8
        name = TRACKS[index][0]
        if len(mix) < end * RATE:
            print(f'FAIL {start}s {name} missing preview')
            okay = False
            continue
        region = mix[(start+1)*RATE:end*RATE].astype(float).reshape(-1, RATE // 20, 2)
        quiet = (abs(region).max(axis=1) < 300).sum(axis=0)
        values = [spectrum(mix[s*RATE:(s+1)*RATE]) for s in range(end-3, end)]
        for channel in range(2):
            expected, power = (x[channel] for x in refs[index])
            peaks = [int(p[channel]) for p, _ in values]
            share = np.median([f[channel] for _, f in values])
            # Permit one noisy second. The remaining two must agree on pitch
            # and keep most of the reference tone's spectral concentration.
            good = sum(abs(p[channel]-expected) <= 2 and f[channel] >= 0.75 * power
                       for p, f in values) >= 2
            print('PASS' if good else 'FAIL', f'{start}s {name} {"LR"[channel]}',
                  f'Hz {peaks} vs {expected}, peak power {share:.1%} vs {power:.1%},',
                  f'quiet including switch {quiet[channel]*50} ms')
            okay &= bool(good)
    return okay


def previews_started(log):
    """Allow a song to loop. Reject a menu walk that never reached the previews."""
    events = re.findall(r'mp3: file /T(\d+)\.MP3|channelCount = ([12])', log)
    track = None
    starts = []
    for number, channels in events:
        if number:
            track = int(number)
        elif track:
            starts.append((track, int(channels)))
    sequence = [start for start, _ in groupby(starts)]
    return sequence[:4] == [(1, 1), (2, 2), (3, 2), (2, 2)]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, action='append', default=[])
    parser.add_argument('--nand', type=Path, help='Disposable test NAND to copy')
    parser.add_argument('--wav', type=Path, action='append', default=[])
    args = parser.parse_args()
    if not (args.exe or args.wav) or (args.exe and not args.nand):
        parser.error('Supply --exe with --nand, or --wav')
    parent = ROOT / 'build' / 'tests'
    parent.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix='mp3-', dir=parent))
    print('Evidence', work, flush=True)
    refs = generate(work / 'music')
    okay = True
    if args.exe:
        sys.path.insert(0, str(ROOT / 'tools'))
        import x64check
        for i, exe in enumerate(args.exe):
            binary = exe.read_bytes()
            if b'\0NiceCrashGame\0' not in binary:
                parser.error(f'Missing expected game window class in {exe}')
            print(exe, hashlib.sha256(binary).hexdigest(), flush=True)
            mix = work / f'mix{i}.wav'
            shots = ','.join(f'{f}:{work.as_posix()}/run{i}/s_{f}.bmp'
                             for f in (3300, 4020, 4560, 5100, 5640, 5900))
            _, errors, count, sheet = x64check.race(
                work, str(i), exe, args.nand, 120,
                ['NICECRASH_INPUT=' + KEYS, 'NICECRASH_SHOT=' + shots, 'NICECRASH_QUIT_AT=6000',
                 'NICECRASH_MUSIC_DIR=' + (work / 'music').as_posix(),
                 'NICECRASH_WAV=' + mix.as_posix(), 'NICECRASH_WAV_SECS=101'])
            print('Review', sheet, errors)
            if errors or count != 6 or not sheet:
                print('FAIL game stopped or pictures missing')
                okay = False
                continue
            if not previews_started((work / f'run{i}' / 'out.txt').read_text(errors='replace')):
                print('FAIL missing song previews. Check the menu walk before judging the audio.')
                okay = False
                continue
            args.wav.append(mix)
    for wav in args.wav:
        try:
            okay &= check(wav, refs)
        except (OSError, ValueError, EOFError, wave.Error) as exc:
            print('FAIL', wav, exc)
            okay = False
    return 0 if okay else 1


if __name__ == '__main__':
    sys.exit(main())
