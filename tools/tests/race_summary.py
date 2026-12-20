"""Summarize a scripted 50-second Mexico race, offline.

    python -I tools/tests/race_summary.py [--versus] out/a.log out/b.log

Use NICECRASH_FRAMETIME=1, NICECRASH_THREADLOG=1 and NICECRASH_PERF=50.
Start PERF_FROM at retrace 3000 for solo or 4200 for Versus. Keep tag.log,
tag.perf.txt and tag_3300.bmp / tag_6000.bmp (Versus 4300 / 7000) together.
Inspect the pictures before accepting results. This script checks file
presence, not the scene. Exit 1 for missing evidence or unusable timing.
"""
import argparse
import re
from collections import Counter
from pathlib import Path
from statistics import mean

# These elapsed times overlap. In particular, some vertex work runs on another core.
PARTS = {
    'render thread busy': ('render', 'game wait', 'present'),
    'render parts ms/frame': ('draw', 'bind', 'vertex', 'state', 'copy', 'resolve'),
    'vertex workers:': ('worker records', 'render help', 'worker wait'),
}


def windows(text, first, last):
    """Use the previous report as the interval start. Never include the first partial interval."""
    previous = {}
    cpu, times, parts = [], [], {}
    for line in text.splitlines():
        if line.startswith('[ft] '):
            for prefix, names in PARTS.items():
                if line[5:].startswith(prefix):
                    values = re.findall(r'\d+\.\d+', line)
                    if len(values) != len(names):
                        raise ValueError('incomplete frame timing')
                    parts.update(zip(names, map(float, values)))
        match = re.match(r'^\[(threads|ft)\] retrace (\d+)(.*)', line)
        if not match:
            continue
        kind, r, data = match.groups()
        end = int(r)
        start = previous.get(kind)
        previous[kind] = end
        if start is not None and end < start:
            raise ValueError('retraces went backwards, split the log by race')
        inside = start is not None and first <= start < end <= last
        if kind == 'ft':
            if inside:
                if 'render' not in parts or 'vertex' not in parts:
                    raise ValueError('missing render times')
                times.append(parts)
            parts = {}
        elif inside:
            m = re.match(r', ([\d.]+) s: (.*)', data)
            if not m or float(m[1]) <= 0:
                raise ValueError('missing thread duration')
            usage = Counter()
            for name, percent in re.findall(r"([\w-]+) (\d+)%", m[2].replace("the process's other threads", 'other')):
                # Multiple workers may register with the same name.
                usage[name] += int(percent)
            if 'all' not in usage:
                raise ValueError('incomplete thread data')
            cpu.append((float(m[1]), usage))
    if not cpu or not times:
        raise ValueError('no complete thread or frame intervals in the race')
    # Thread percentages are rounded. The game omits threads below 0.5% of a core.
    duration = sum(dt for dt, _ in cpu)
    names = sorted(set().union(*(u.keys() for _, u in cpu)))
    busy = {k: sum(dt * u[k] for dt, u in cpu) / duration for k in names}
    # Frame reports each cover 120 display copies. Only report metrics present in every window.
    elapsed = {k: mean(t[k] for t in times) for k in times[0] if all(k in t for t in times)}
    return duration, len(times), busy, elapsed


def summarize(path, versus):
    first, shots = (4200, (4300, 7000)) if versus else (3000, (3300, 6000))
    for retrace in shots:
        bmp = path.with_name(f'{path.stem}_{retrace}.bmp')
        if not bmp.is_file() or bmp.stat().st_size <= 54:
            raise ValueError(f'missing or empty picture {bmp.name}')
    report = path.with_suffix('.perf.txt').read_text(encoding='utf-8', errors='replace')
    fps = re.search(r'Average:\s+([\d.]+) fps', report)
    low = re.search(r'Slowest 1%:\s+([\d.]+) fps', report)
    seconds = re.search(r'Frames:\s+\d+ in ([\d.]+) s', report)
    if not fps or not low or not seconds or not 49.9 <= float(seconds[1]) <= 50.1:
        raise ValueError('expected a 50-second performance report')
    text = path.read_text(encoding='utf-8', errors='replace')
    duration, count, busy, elapsed = windows(text, first, first + 3000)
    print(f'{path.name}  {fps[1]} fps  slowest 1% {low[1]} fps  review pictures {shots[0]} and {shots[1]}')
    print(f'  % of a core over {duration:.2f} s  ' + '  '.join(f'{k} {v:.1f}' for k, v in busy.items()))
    print(f'  ms/frame over {count * 120} copies (overlap)  ' + '  '.join(f'{k} {v:.2f}' for k, v in elapsed.items()))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--versus', action='store_true')
    parser.add_argument('logs', nargs='+', type=Path)
    args = parser.parse_args()
    failed = False
    for path in args.logs:
        try:
            summarize(path, args.versus)
        except (OSError, ValueError) as error:
            print(f'{path.name}  INCOMPLETE  {error}')
            failed = True
    raise SystemExit(int(failed))
