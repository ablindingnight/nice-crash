"""package_race.py: one scripted race of a packaged game, as a player would get it (Windows).

  python -I tools/tests/package_race.py PACKAGE --nand DIR --out DIR [--exe 32|64|PATH] [--secs 240] [--env K=V ...]
  python -I tools/tests/package_race.py --selftest      (the pass rules alone, on made-up runs: no game, no slot)

PACKAGE is a release zip or an unzipped package folder (the one holding NiceCrash.exe and build\\, or its parent).
It is copied (or unzipped) to OUT\\pkg first, so the package itself is never changed. --exe picks the game:
32 = build\\NiceCrashGame.exe (default), 64 = build\\NiceCrashGame64.exe, or a path inside the package. The exe runs
as shipped (not renamed), in a portable test folder, starting from a copy of the save in --nand.

The recipe is tools/x64check.py's race: hidden off screen, muted, real keyboard and mouse ignored, autopilot,
x64check's RACE_INPUT, inside the shared game slot (game_slot.py), killed after --secs. NICECRASH_HITCHLOG=1 is on,
so every game frame over 50 ms is logged. --env adds or overrides game settings (e.g. NICECRASH_NOVSYNC=1).

Writes to OUT: game.log (the game's stdout and stderr in one stream, in order: the game flushes every report),
s_<frame>.bmp (a picture every 20 s), sheet.png (all of them), summary.txt (what is printed). Exit 0 only when all
of these hold; look at the sheet as well:
  - the game was still running at --secs, when the test stops it (a game that ends by itself, with any exit code,
    is a failed run: this recipe never quits);
  - the race finished (deity's "car 0 finishes");
  - the log has no crash, panic, fatal or missing-function line;
  - every picture due by 15 s before the end is there, every picture written is a whole picture, and all have one
    size;
  - the sheet was made.
The summary gives each reason a run failed. Hitches are reported, not judged.
"""
import argparse
import glob
import os
import re
import shutil
import struct
import subprocess
import sys
import time
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, 'tools', 'tests'))
import game_slot  # noqa: E402

LOW = 0x00004000  # BELOW_NORMAL_PRIORITY_CLASS
RACE_INPUT = ','.join(['%d:2' % f for f in range(790, 2591, 200)] + ['%d:2' % f for f in range(9300, 26101, 300)])
PROBLEM = re.compile(r'^.*(?:\[crash\]|PANIC|ABEND|\[unimpl\]|fatal).*$', re.M | re.I)
HITCH = re.compile(r'^\[hitch\] (\d+) ms before the picture of retrace (\d+)')


def unpack(package, dest):
    """The package's top folder (the one with build\\) under dest."""
    shutil.rmtree(dest, ignore_errors=True)
    os.makedirs(dest)
    if zipfile.is_zipfile(package):
        with zipfile.ZipFile(package) as z:
            for n in z.namelist():
                p = os.path.normpath(n)
                if os.path.isabs(p) or p.startswith('..'):
                    sys.exit('package_race: unsafe path in the zip: %s' % n)
            z.extractall(dest)
    elif os.path.isdir(package):
        shutil.copytree(package, os.path.join(dest, os.path.basename(os.path.normpath(package))))
    else:
        sys.exit('package_race: not a zip or a folder: %s' % package)
    for d, subs, files in os.walk(dest):
        if 'build' in subs and 'NiceCrash.exe' in files:
            return d
    sys.exit('package_race: no folder with NiceCrash.exe and build\\ in %s' % package)


def sheet(pics, out):
    """A contact sheet, 4 pictures a row (System.Drawing through PowerShell: no Python packages needed)."""
    ps = ("Add-Type -AssemblyName System.Drawing; $f=@(%s); $w=320;$h=180;$c=4;$r=[math]::Ceiling($f.Count/$c);"
          "$b=New-Object System.Drawing.Bitmap ($w*$c),($h*$r);$g=[System.Drawing.Graphics]::FromImage($b);"
          "$n=New-Object System.Drawing.Font 'Arial',10;$i=0;foreach($p in $f){$m=[System.Drawing.Image]::FromFile($p);"
          "$x=($i%%$c)*$w;$y=[math]::Floor($i/$c)*$h;$g.DrawImage($m,$x,$y,$w,$h);"
          "$g.DrawString([IO.Path]::GetFileNameWithoutExtension($p),$n,[System.Drawing.Brushes]::Yellow,$x+2,$y+2);$m.Dispose();$i++};"
          "$b.Save('%s',[System.Drawing.Imaging.ImageFormat]::Png)") % (','.join("'%s'" % p for p in pics), out)
    subprocess.run(['powershell', '-NoProfile', '-Command', ps], capture_output=True)
    return os.path.exists(out)


def picture_size(path):
    """(width, height) of a picture the game saved; None when the file is empty, cut short or not a picture."""
    try:
        with open(path, 'rb') as f:
            h = f.read(54)
        n = os.path.getsize(path)
    except OSError:
        return None
    if len(h) < 54 or h[:2] != b'BM':
        return None
    off = struct.unpack_from('<I', h, 10)[0]
    w, ht, _planes, bpp = struct.unpack_from('<iiHH', h, 18)
    if w <= 0 or ht == 0 or bpp not in (24, 32) or off < 54:
        return None
    if n < off + (w * bpp + 31) // 32 * 4 * abs(ht):
        return None
    return w, abs(ht)


def due_frames(secs):
    """The picture frames a run of secs seconds must have written: those due by 15 s before the end."""
    return [f for f in range(600, secs * 60, 1200) if f <= (secs - 15) * 60]


def judge(text, ended, ran, secs, sizes, made):
    """Why this run is not a pass, one line a reason (none: it is a pass).

    text: the game's log. ended: None when the test stopped the game at secs, else the game's own exit code.
    ran: seconds the game ran. sizes: {frame: picture_size() of its file} for every picture file found.
    made: whether the sheet was written."""
    why = []
    if ended is not None:
        why.append('the game ended by itself after %.0f s with exit code %d (it should still be running at %d s)'
                   % (ran, ended, secs))
    if 'car 0 finishes' not in text:
        why.append('the race did not finish (no "car 0 finishes" line)')
    if PROBLEM.search(text):
        why.append('the log has problem lines')
    missing = [f for f in due_frames(secs) if f not in sizes]
    if not sizes:
        why.append('no pictures were written')
    elif missing:
        why.append('pictures missing: %s' % ' '.join('s_%d' % f for f in missing))
    bad = sorted(f for f, z in sizes.items() if z is None)
    if bad:
        why.append('pictures empty or cut short: %s' % ' '.join('s_%d' % f for f in bad))
    kinds = sorted(set(z for z in sizes.values() if z))
    if len(kinds) > 1:
        why.append('pictures of more than one size: %s' % ' '.join('%dx%d' % z for z in kinds))
    if sizes and not made:
        why.append('the sheet could not be made')
    return why


def selftest():
    """judge() and picture_size() on made-up runs. No game is started."""
    import tempfile
    d = tempfile.mkdtemp(prefix='package_race_selftest_')
    try:
        def bmp(name, w=4, h=2, cut=0):
            body = bytes(w * h * 4)
            head = b'BM' + struct.pack('<IHHI', 54 + len(body), 0, 0, 54)
            head += struct.pack('<IiiHHIIiiII', 40, w, h, 1, 32, 0, len(body), 0, 0, 0, 0)
            p = os.path.join(d, name)
            open(p, 'wb').write((head + body)[:len(head + body) - cut])
            return p
        open(os.path.join(d, 'empty.bmp'), 'wb').close()
        open(os.path.join(d, 'text.bmp'), 'wb').write(b'not a picture' * 10)
        assert picture_size(bmp('ok.bmp')) == (4, 2)
        assert picture_size(bmp('cut.bmp', cut=5)) is None
        assert picture_size(os.path.join(d, 'empty.bmp')) is None
        assert picture_size(os.path.join(d, 'text.bmp')) is None
        assert picture_size(os.path.join(d, 'none.bmp')) is None
        assert due_frames(240) == list(range(600, 12601, 1200)) and due_frames(20) == [] and due_frames(31) == [600]

        good_log = '[deity] car 0 finishes\nbetarace: car 0 finished at 100 points\n'
        ok = {f: (640, 360) for f in range(600, 240 * 60, 1200)}  # all twelve of a 240 s run
        cases = [  # (name, judge()'s arguments, a word each expected reason holds; none = a pass)
            ('a whole race', (good_log, None, 240, 240, ok, True), []),
            ('the last picture not written yet is fine',
             (good_log, None, 240, 240, {f: z for f, z in ok.items() if f != 13800}, True), []),
            ('exit 42 after the finish line', (good_log, 42, 0, 240, ok, True), ['ended by itself']),
            ('exit 0 early', (good_log, 0, 30, 240, ok, True), ['ended by itself']),
            ('no finish', ('loading\n', None, 240, 240, ok, True), ['did not finish']),
            ('a crash line', (good_log + '[crash] access violation\n', None, 240, 240, ok, True), ['problem lines']),
            ('no pictures', (good_log, None, 240, 240, {}, False), ['no pictures']),
            ('an empty picture', (good_log, None, 240, 240, {**ok, 600: None}, True), ['empty or cut short']),
            ('a picture missing', (good_log, None, 240, 240, {f: z for f, z in ok.items() if f != 1800}, True),
             ['missing: s_1800']),
            ('two sizes', (good_log, None, 240, 240, {**ok, 600: (320, 180)}, True), ['more than one size']),
            ('no sheet', (good_log, None, 240, 240, ok, False), ['sheet could not']),
            # the audit's case: finish line printed, first picture empty, exit 42 at once
            ('finish line, empty picture, exit 42, 0 s', (good_log, 42, 0, 20, {600: None}, True),
             ['ended by itself', 'empty or cut short']),
        ]
        failed = 0
        for name, args, want in cases:
            got = judge(*args)
            if len(got) != len(want) or any(not any(w in g for g in got) for w in want):
                failed += 1
                print('package_race selftest: WRONG for "%s": %s' % (name, got))
        print('package_race selftest: %d cases, %d wrong' % (len(cases), failed))
        return 1 if failed else 0
    finally:
        shutil.rmtree(d, ignore_errors=True)


def main():
    if sys.argv[1:] == ['--selftest']:
        return selftest()
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('package', help='a release zip or an unzipped package folder')
    ap.add_argument('--nand', required=True, help='the save folder the race starts from (copied)')
    ap.add_argument('--out', required=True, help='output folder (its pkg\\, pictures and log are replaced)')
    ap.add_argument('--exe', default='32', help='32, 64, or a path inside the package (default 32)')
    ap.add_argument('--secs', type=int, default=240, help='how long the game runs (default 240: one Mexico race)')
    ap.add_argument('--env', action='append', default=[], metavar='K=V', help='an extra game setting (repeatable)')
    ap.add_argument('--slot-timeout', type=int, default=1800, help='longest wait for the game slot, in seconds')
    a = ap.parse_args()

    out = os.path.abspath(a.out)
    os.makedirs(out, exist_ok=True)
    for f in glob.glob(os.path.join(out, 's_*.bmp')) + [os.path.join(out, f) for f in ('game.log', 'sheet.png', 'summary.txt')]:
        if os.path.exists(f):
            os.remove(f)
    d = unpack(os.path.abspath(a.package), os.path.join(out, 'pkg'))
    rel = {'32': r'build\NiceCrashGame.exe', '64': r'build\NiceCrashGame64.exe'}.get(a.exe, a.exe)
    exe = os.path.join(d, rel)
    if not os.path.isfile(exe):
        sys.exit('package_race: no %s in the package' % rel)

    open(os.path.join(d, 'portable.txt'), 'w').close()
    os.makedirs(os.path.join(d, 'userdata', 'NiceCrash'), exist_ok=True)
    user = os.path.join(os.environ.get('LOCALAPPDATA', ''), 'NiceCrash')  # read only: this PC's disc dump settings
    for f in ('dump.ini', 'sets.tsv'):
        if os.path.exists(os.path.join(user, f)):
            shutil.copy2(os.path.join(user, f), os.path.join(d, 'userdata', 'NiceCrash', f))
    nd = os.path.join(d, 'nand_test')
    shutil.rmtree(nd, ignore_errors=True)  # a package folder that was raced in before
    shutil.copytree(a.nand, nd)
    ini = os.path.join(d, 's.ini')
    open(ini, 'w').write('[audio]\nmaster = 0\n[game]\npause_unfocused = 0\n')
    shots = ','.join('%d:%s' % (f, os.path.join(out, 's_%d.bmp' % f)) for f in range(600, a.secs * 60, 1200))
    env = {k: v for k, v in os.environ.items() if not k.startswith('NICECRASH')}
    env.update(NICECRASH_MUTE='1', NICECRASH_SETTINGS_FILE=ini, NICECRASH_NAND=nd, NICECRASH_HIDEWINDOW='offscreen',
               NICECRASH_DISPLAY_WINDOW_MODE='windowed', NICECRASH_DISPLAY_WINDOW_WIDTH='640',
               NICECRASH_DISPLAY_WINDOW_HEIGHT='360', NICECRASH_NO_REAL_INPUT='1', NICECRASH_AUTOPILOT='1',
               NICECRASH_INPUT=RACE_INPUT, NICECRASH_SHOT=shots, NICECRASH_HITCHLOG='1')
    env.update(x.split('=', 1) for x in a.env)

    log = os.path.join(out, 'game.log')
    t0 = time.time()
    with game_slot.game_slot(timeout=a.slot_timeout):
        tw = time.time()
        with open(log, 'wb') as o:
            p = subprocess.Popen([exe], cwd=os.path.dirname(exe), env=env, stdout=o, stderr=subprocess.STDOUT,
                                 creationflags=LOW)
            ended = None  # the game's own exit code; None: still running at --secs and stopped here
            try:
                ended = p.wait(a.secs)
            except subprocess.TimeoutExpired:
                p.kill()
                p.wait()
    t1 = time.time()

    lines = open(log, errors='replace').read().splitlines()
    text = '\n'.join(lines)
    finished = len(re.findall(r'car 0 finishes', text))
    points = re.findall(r'betarace: car 0 finished at (\d+) points', text)
    problems = sorted(set(m.strip()[:120] for m in PROBLEM.findall(text)))
    hitches, last = [], ''
    for ln in lines:
        m = HITCH.match(ln)
        if m:
            hitches.append((int(m.group(1)), int(m.group(2)), last))
        elif ln.strip() and not ln.startswith('[vi] saved frame'):
            last = ln.strip()[:100]
    frame = lambda s: int(re.search(r's_(\d+)\.bmp$', s).group(1))  # noqa: E731
    pics = sorted(glob.glob(os.path.join(out, 's_*.bmp')), key=frame)
    sizes = {frame(p): picture_size(p) for p in pics}
    whole = [p for p in pics if sizes[frame(p)]]
    made = bool(whole) and sheet(whole, os.path.join(out, 'sheet.png'))
    why = judge(text, ended, t1 - tw, a.secs, sizes, made)

    r = ['package_race: %s, %s' % (os.path.basename(os.path.normpath(a.package)), rel),
         'slot wait %.0f s, game %.0f s' % (tw - t0, t1 - tw),
         'ended: %s' % ('still running at %d s, stopped by the test' % a.secs if ended is None
                        else 'by itself, exit code %d' % ended),
         'finished %d, points %s' % (finished, ' '.join(points) or '-'),
         'problem lines %d' % len(problems)] + ['  PROBLEM ' + s for s in problems]
    r.append('hitches over 50 ms: %d (longest %s ms)' % (len(hitches), max((h[0] for h in hitches), default='-')))
    for ms, rt, ctx in sorted(hitches, reverse=True)[:15]:
        r.append('  %5d ms  retrace %6d  after: %s' % (ms, rt, ctx))
    r.append('waiting lines (PhysicsGetStatePacked) %d' % text.count('PhysicsGetStatePacked: waiting'))
    r.append('pictures %d (%d whole, %s), sheet %s' % (
        len(pics), len(whole), ' '.join('%dx%d' % z for z in sorted(set(z for z in sizes.values() if z))) or '-',
        os.path.join(out, 'sheet.png') if made else 'none'))
    ok = not why
    r += ['  FAILED: ' + w for w in why]
    r.append('PASS (look at the sheet too)' if ok else 'FAIL')
    open(os.path.join(out, 'summary.txt'), 'w').write('\n'.join(r) + '\n')
    print('\n'.join(r))
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
