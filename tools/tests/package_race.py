"""package_race.py: one scripted race of a packaged game, as a player would get it (Windows).

  python -I tools/tests/package_race.py PACKAGE --nand DIR --out DIR [--exe 32|64|PATH] [--secs 240] [--env K=V ...]

PACKAGE is a release zip or an unzipped package folder (the one holding NiceCrash.exe and build\\, or its parent).
It is copied (or unzipped) to OUT\\pkg first, so the package itself is never changed. --exe picks the game:
32 = build\\NiceCrashGame.exe (default), 64 = build\\NiceCrashGame64.exe, or a path inside the package. The exe runs
as shipped (not renamed), in a portable test folder, starting from a copy of the save in --nand.

The recipe is tools/x64check.py's race: hidden off screen, muted, real keyboard and mouse ignored, autopilot,
x64check's RACE_INPUT, inside the shared game slot (game_slot.py), killed after --secs. NICECRASH_HITCHLOG=1 is on,
so every game frame over 50 ms is logged. --env adds or overrides game settings (e.g. NICECRASH_NOVSYNC=1).

Writes to OUT: game.log (the game's stdout and stderr in one stream, in order: the game flushes every report),
s_<frame>.bmp (a picture every 20 s), sheet.png (all of them), summary.txt (what is printed). Exit 0 when the race
finished (deity's "car 0 finishes"), the log has no crash, panic, fatal or missing-function line, and pictures were
written; look at the sheet as well. Hitches are reported, not judged.
"""
import argparse
import glob
import os
import re
import shutil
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


def main():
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
            try:
                p.wait(a.secs)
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
    pics = sorted(glob.glob(os.path.join(out, 's_*.bmp')), key=lambda s: int(re.search(r's_(\d+)', s).group(1)))
    made = pics and sheet(pics, os.path.join(out, 'sheet.png'))

    r = ['package_race: %s, %s' % (os.path.basename(os.path.normpath(a.package)), rel),
         'slot wait %.0f s, game %.0f s' % (tw - t0, t1 - tw),
         'finished %d, points %s' % (finished, ' '.join(points) or '-'),
         'problem lines %d' % len(problems)] + ['  PROBLEM ' + s for s in problems]
    r.append('hitches over 50 ms: %d (longest %s ms)' % (len(hitches), max((h[0] for h in hitches), default='-')))
    for ms, rt, ctx in sorted(hitches, reverse=True)[:15]:
        r.append('  %5d ms  retrace %6d  after: %s' % (ms, rt, ctx))
    r.append('waiting lines (PhysicsGetStatePacked) %d' % text.count('PhysicsGetStatePacked: waiting'))
    r.append('pictures %d, sheet %s' % (len(pics), os.path.join(out, 'sheet.png') if made else 'none'))
    ok = finished > 0 and not problems and pics
    r.append('PASS (look at the sheet too)' if ok else 'FAIL')
    open(os.path.join(out, 'summary.txt'), 'w').write('\n'.join(r) + '\n')
    print('\n'.join(r))
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
