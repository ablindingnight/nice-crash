"""Simulate a poll during DirectInput removal, with no device or game access.

Run on Windows from the port root with Zig on PATH:
    python -I build/low.py python -I tools/tests/pad_slots_test.py
Pass a local source revision such as v0.5.6 to check an older scanner.
"""
from pathlib import Path
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[2]


def assemble(source):
    """Use input.cpp itself for both sides of the interleaving and the game read."""
    def span(start, end, where=0):
        i = source.index(start, where)
        return source[i:source.index(end, i)]

    def function(start):
        return span(start, '\n}') + '\n}'

    scan = source.index('static void RefreshSlots()')
    poll = source.index('static DWORD WINAPI PadThread(')
    read = source.index('static bool PadState(')
    parts = {
        'types': function('struct XState {') + ';\n' + function('struct WheelRead {') + ';',
        'slots': span('struct Slot {', '// g_padLock exists'),
        'owners': span('static DWORD g_goneSince', 'static void RefreshSlots()'),
        'touch': function('static void UntouchedGivesWay('),
        'read_di': span('                on[c] = DiRead', '            } else if', poll),
        'snapshot': span('        UntouchedGivesWay(st, on, wr);', '        DIJOYSTATE fjs', poll),
        'publish': span('        EnterCriticalSection(&g_padLock);', '        NoteSlotChanges(', poll),
        'consume': span('    memset(s, 0, sizeof *s);', '    return on;', read),
        'compact': span('        EnterCriticalSection(&g_devLock);',
                        '        LeaveCriticalSection(&g_devLock);', scan),
        'rebuild': span('        bool hide = g_hideDoubles', '    QueryPerformanceCounter(&t1);', scan),
    }
    template = Path(__file__).with_suffix('.cpp.in').read_text()
    for name, code in parts.items():
        marker = '// @' + name
        if template.count(marker) != 1:
            raise ValueError(marker)
        template = template.replace(marker, code.rstrip())
    return template


def main():
    if len(sys.argv) > 2:
        sys.exit('usage: pad_slots_test.py [revision]')
    if len(sys.argv) == 2:
        source = subprocess.check_output(
            ['git', 'show', sys.argv[1] + ':sdk/input.cpp'], cwd=ROOT).decode()
    else:
        source = (ROOT / 'sdk/input.cpp').read_text(encoding='utf-8')

    # Each mask removes a subset of devices. Include no removal and losing every pad.
    cases = [(n, mask, 0) for n in range(1, 5) for mask in range(1 << n)]
    if 'static bool ExtraPartOfPad(' in source:
        cases += [(2, 1, 1), (3, 2, 1)]
    failures = 0
    (ROOT / 'build').mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ROOT / 'build') as folder:
        src = Path(folder) / 'test.cpp'
        exe = src.with_suffix('.exe')
        src.write_text(assemble(source), encoding='utf-8')
        subprocess.run(['zig', 'c++', '-std=c++17', '-target', 'x86-windows-gnu',
                        '-O1', '-g0', str(src), '-o', str(exe)], check=True)
        for case in cases:
            # A fresh process isolates the poller's function-local "touched" history.
            run = subprocess.run([exe, *map(str, case)], timeout=5)
            if run.returncode:
                print('Failed: pads=%d removal_mask=%d supplemental=%d' % case, flush=True)
                failures += 1
    print(f'{len(cases) - failures}/{len(cases)} passed')
    return int(failures != 0)


if __name__ == '__main__':
    sys.exit(main())
