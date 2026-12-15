"""Release check: single black frames and sound gaps, from a game log.

    python -I tools/tests/frame_check.py <nicecrash_log.txt> [...]

Run the game with NICECRASH_LUMLOG=300:9000 (each presented frame's brightness) and a scripted input, e.g. on Batocera
the autorun.cmd ENV line:

    NICECRASH_LUMLOG=300:9000 NICECRASH_AUTOPILOT=1 NICECRASH_INPUT=790:2,990:2,...,3990:2

(button 2 every 200 retraces gets through the menus, a lesson and its results into a race). Then copy
userdata/NiceCrash/logs/nicecrash_log.txt here.

A black frame: a frame whose mean brightness is under 20 while the two frames before and after it are over 60. Fades
to black between screens last several frames and are not counted. v0.4.5 showed one or more per 2.5 minute run on an
AMD Radeon 660M under Batocera (the culling bug fixed in v0.4.5.1); hidden test windows on Windows never did, so run
it on a real screen.

Exit code 1 when any log has a black frame.
"""
import re
import sys


def check(path):
    text = open(path, encoding='utf-8', errors='replace').read()
    rows = [(int(r), int(m)) for r, m in re.findall(r'^\[lum\] retrace (\d+) mean (\d+)', text, re.M)]
    dips = []
    for i in range(2, len(rows) - 2):
        r, m = rows[i]
        if m < 20 and min(rows[j][1] for j in (i - 2, i - 1, i + 1, i + 2)) > 60:
            dips.append(r)
    gaps = [(int(n), int(r)) for n, r in re.findall(r'(\d+) of \d+ frames missing \(retrace (\d+)', text)]
    # Underruns at start-up (before retrace 60) are the device starting; later ones over 10 ms are gaps you can hear.
    late = {}
    for n, r in gaps:
        if r >= 60:
            late[r] = late.get(r, 0) + n
    audible = sorted((r, n) for r, n in late.items() if n * 1000 // 32000 >= 10)
    print(f'{path}: {len(rows)} frames, {len(dips)} black frame(s){" at retrace " + ", ".join(map(str, dips)) if dips else ""}')
    if not rows:
        print('  no [lum] lines: was NICECRASH_LUMLOG set?')
    if audible:
        print('  sound gaps of 10 ms or more: ' + ', '.join(f'retrace {r} {n * 1000 // 32000} ms' for r, n in audible))
    return len(dips)


if __name__ == '__main__':
    if len(sys.argv) < 2:
        print(__doc__)
        sys.exit(2)
    sys.exit(1 if sum(check(p) for p in sys.argv[1:]) else 0)
