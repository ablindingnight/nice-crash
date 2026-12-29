"""x64check.py: check both builds after a change, in one command.

  python -I tools/x64check.py --nand DIR [--ref OBJDIR | --save-ref OBJDIR] [--x64-patches DIR] [--work DIR]
                              [--secs 240] [--jobs 2] [--skip32] [--skip64]

1. 32-bit: builds the plain game (tools/gametrial/link.sh) and compares every game object's code and data with
   a reference set (--ref, e.g. a folder saved earlier with --save-ref from the base commit). The 32-bit release
   must stay identical.
2. 64-bit: exports HEAD to <work>/tree, copies this checkout's prepared sources (build/gamesrc and friends, from
   step 1), applies the decomp patches in --x64-patches (X64_*.patch, decomp paths: src/game/ -> game/) that have
   not landed yet, then runs tools/probe64/probe.py and tools/gametrial/link64.py.
3. Runs one scripted race of each exe (hidden off screen, muted, window class renamed to NiceCrashTest, no real
   input, portable test folder, the save in --nand as the start) and saves a picture sheet of each.
4. Prints a pass/fail summary: objects identical, both exes built, each race finished (deity's "car 0 finishes"),
   no crash, panic or call to a missing function ([unimpl]: the game stops there, as players run it), pictures
   written. Look at the sheets: a pass needs the pictures to show the race too.

Builds run at low priority with at most --jobs compile jobs. Everything goes under --work (default build/x64check).
Windows only (the builds and the test runs are Windows ones).
"""
import argparse
import glob
import os
import re
import shutil
import struct
import subprocess
import sys
import tarfile
import io
import time
import msvcrt
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LOW = 0x00004000  # BELOW_NORMAL_PRIORITY_CLASS
RACE_INPUT = ','.join(['%d:2' % f for f in range(790, 2591, 200)] + ['%d:2' % f for f in range(9300, 26101, 300)])
PREPARED = ['gamesrc', 'hbmsrc', 'sdksrc', 'mp3src', 'mp3gen', 'dumptables', 'decomp']


def run(cmd, log, cwd=ROOT, env=None):
    with open(log, 'wb') as f:
        return subprocess.run(cmd, cwd=cwd, env=env, stdout=f, stderr=subprocess.STDOUT, creationflags=LOW).returncode


def sections(path):
    """An object's code and data (debug sections, long-named ones and removed ones aside)."""
    b = open(path, 'rb').read()
    n = struct.unpack_from('<H', b, 2)[0]
    opt = struct.unpack_from('<H', b, 16)[0]
    out = {}
    for i in range(n):
        o = 20 + opt + 40 * i
        name = b[o:o + 8].rstrip(b'\0').decode('latin-1')
        size, ptr = struct.unpack_from('<II', b, o + 16)
        flags = struct.unpack_from('<I', b, o + 36)[0]
        if name.startswith('.debug') or name.startswith('/') or flags & 0x800:
            continue
        out.setdefault(name, []).append(b[ptr:ptr + size] if ptr else b'\0' * size)
    return out


def compare(a, b):
    names = sorted(set(os.listdir(a)) & set(os.listdir(b)))
    names = [n for n in names if n.endswith('.o')]
    differ = [n for n in names if sections(os.path.join(a, n)) != sections(os.path.join(b, n))]
    only = sorted(set(x for x in os.listdir(a) if x.endswith('.o')) ^ set(x for x in os.listdir(b) if x.endswith('.o')))
    return len(names) - len(differ), differ, only


def build32(work, jobs):
    log = os.path.join(work, 'build32.log')
    env = dict(os.environ, NICECRASH_JOBS=str(jobs))
    env.pop('PORT_CFLAGS', None)
    rc = run([shutil.which('sh') or 'sh', 'tools/gametrial/link.sh'], log, env=env)
    stray = os.path.join(ROOT, 'probe.lib')  # the link leaves this behind
    if os.path.exists(stray):
        dest = os.path.join(work, 'probe.lib')
        if os.path.exists(dest):
            os.remove(dest)
        shutil.move(stray, dest)  # not os.replace: --work may be on another drive than the checkout
    exe = os.path.join(ROOT, 'build', 'NiceCrashGame.exe')
    ok = rc == 0 and os.path.exists(exe) and 'link OK' in open(log, errors='replace').read()
    obj = os.path.join(work, 'obj32')
    shutil.rmtree(obj, ignore_errors=True)
    os.makedirs(obj)
    for o in glob.glob(os.path.join(ROOT, 'tools', 'gametrial', 'out', 'obj', '*.o')):
        shutil.copy2(o, obj)
    return ok, exe, obj, log


def apply_patch(patch, gamesrc):
    """Apply one decomp patch to the prepared game sources, unless it is already in. Returns a word."""
    text = open(patch, encoding='utf-8', errors='replace').read()
    text = re.sub(r'^(---|\+\+\+) ([ab])/src/game/', r'\1 \2/game/', text, flags=re.M)
    text = re.sub(r'^diff --git a/src/game/(\S+) b/src/game/', r'diff --git a/game/\1 b/game/', text, flags=re.M)
    tmp = os.path.join(gamesrc, '..', os.path.basename(patch) + '.mapped')
    open(tmp, 'w', encoding='utf-8', newline='\n').write(text)
    git = ['git', 'apply', '--ignore-whitespace']
    # Inside another git checkout, git apply skips these files without a word: stop it from finding one.
    env = dict(os.environ, GIT_CEILING_DIRECTORIES=os.path.dirname(os.path.abspath(gamesrc)).replace(os.sep, '/'))
    if subprocess.run(git + ['--check', '-R', tmp], cwd=gamesrc, env=env, capture_output=True).returncode == 0:
        return 'already in'
    r = subprocess.run(git + [tmp], cwd=gamesrc, env=env, capture_output=True, text=True)
    return 'applied' if r.returncode == 0 else 'FAILED: ' + r.stderr.strip().splitlines()[0]


def unexpected_stubs(missing_tsv):
    """The symbols the 64-bit link filled with a stub that the 32-bit build has as real code.

    link64.py stubs every missing symbol so that the link finishes. The ones the 32-bit link generates as well (its own
    stubs, name bridges, the main.dol tables) are expected, and so is the C runtime's WinMain. Any other is a function
    the game calls and this build lacks: the 64-bit game would call a stub there, so the build doesn't count as linked.
    (Seen when the game source was prepared from a tree that had a new port function and the commit being built didn't.)
    """
    bad = []
    with open(missing_tsv, encoding='utf-8') as f:
        for row in list(f)[1:]:
            cols = row.rstrip('\n').split('\t')
            if len(cols) >= 2 and cols[0] != 'link.py-generated' and cols[1] != 'WinMain':
                bad.append(cols[1])
    return bad


def build64(work, patches, jobs):
    tree = os.path.join(work, 'tree')
    shutil.rmtree(tree, ignore_errors=True)
    os.makedirs(os.path.join(tree, 'build'))
    tar = subprocess.run(['git', 'archive', 'HEAD'], cwd=ROOT, capture_output=True, check=True).stdout
    tarfile.open(fileobj=io.BytesIO(tar)).extractall(tree)
    for d in PREPARED:
        src = os.path.join(ROOT, 'build', d)
        if os.path.isdir(src):
            shutil.copytree(src, os.path.join(tree, 'build', d))
    for f in ('syms.json', 'bridges.tsv'):
        if os.path.exists(os.path.join(ROOT, 'build', f)):
            shutil.copy2(os.path.join(ROOT, 'build', f), os.path.join(tree, 'build', f))
    notes = []
    if patches:
        for p in sorted(glob.glob(os.path.join(patches, 'X64_*.patch')), key=lambda s: int(re.search(r'X64_(\d+)', s).group(1))):
            notes.append('%s: %s' % (os.path.basename(p), apply_patch(p, os.path.join(tree, 'build', 'gamesrc'))))
    meter = os.path.join(work, 'meter64')
    log = os.path.join(work, 'build64.log')
    py = sys.executable
    rc = run([py, '-I', 'tools/probe64/probe.py', meter, '--jobs', str(jobs), '--only', 'game,sdk,hbm,mp3,host', '--arch', 'x64',
              '--nolayout', '--noprep'], log, cwd=tree)
    rc2 = run([py, '-I', 'tools/gametrial/link64.py', meter, '--x86syms', os.path.join(ROOT, 'build', 'syms.json')],
              log + '.link', cwd=tree)
    exe = os.path.join(meter, 'link64', 'NiceCrashGame64.exe')
    linked = rc2 == 0 and os.path.exists(exe) and '0 linker errors' in open(log + '.link', errors='replace').read()
    missing = os.path.join(meter, 'link64', 'missing.tsv')
    stubbed = unexpected_stubs(missing) if os.path.exists(missing) else ['(no missing.tsv)']
    if linked and stubbed:
        notes.append('FAILED: the 64-bit link put a stub where the 32-bit build has real code: ' + ', '.join(stubbed[:12]))
        linked = False
    return linked, exe, notes, log


_slot = None  # the open lock file while this process may run a test game
_shared = None  # the held shared game slot (tools/tests/game_slot.py), taken before the lock file


def slot_done():
    """Let the next waiting test start its game."""
    global _slot, _shared
    if _slot is not None:
        _slot.close()
        _slot = None
    if _shared is not None:
        cm, _shared = _shared, None
        cm.__exit__(None, None, None)


def take_shared_slot(most):
    """The shared game slot of this desktop's test runners (tools/tests/game_slot.py: a named mutex, handed out in
    the order the runners asked), held until slot_done(). Order: this slot first, then wait_free's lock file."""
    global _shared
    if _shared is not None:
        return
    sys.path.insert(0, os.path.join(ROOT, 'tools', 'tests'))
    import game_slot
    cm = game_slot.game_slot(timeout=most)
    try:
        cm.__enter__()
    except TimeoutError as e:
        sys.exit('x64check: %s' % e)
    _shared = cm


def wait_free(quiet=20, most=7200):
    """Wait until no other NiceCrashGame.exe has run for `quiet` seconds (test runs take turns on this PC). Scripts that
    wait here also hold a lock, so that two of them never start together; it goes with slot_done() or the process."""
    global _slot
    take_shared_slot(most)
    t0 = last = time.time()
    if _slot is None:
        _slot = open(os.path.join(tempfile.gettempdir(), 'nicecrash_test_slot.lock'), 'a+')
        while True:
            try:
                _slot.seek(0)
                msvcrt.locking(_slot.fileno(), msvcrt.LK_NBLCK, 1)
                break
            except OSError:
                if time.time() - t0 > most:
                    sys.exit('x64check: another test has held the game slot for %d min' % (most / 60))
                time.sleep(2)
        last = time.time()
    while time.time() - last < quiet:
        try:
            out = subprocess.run(['tasklist', '/FI', 'IMAGENAME eq NiceCrashGame.exe', '/NH'], capture_output=True,
                                 text=True, errors='replace', timeout=60).stdout
        except subprocess.TimeoutExpired:  # a loaded PC: no answer counts as a game running, and is asked again
            out = 'NiceCrashGame'
        if 'NiceCrashGame' in out:
            last = time.time()
        if time.time() - t0 > most:
            sys.exit('x64check: another NiceCrashGame.exe has been running for %d min: no race started' % (most / 60))
        time.sleep(2)


def race(work, tag, exe, nand, secs, extra=()):
    """One scripted race in a portable test folder; returns (finished, problems, pictures, sheet)."""
    wait_free()
    d = os.path.join(work, 'run' + tag)
    shutil.rmtree(d, ignore_errors=True)
    os.makedirs(os.path.join(d, 'build'))
    os.makedirs(os.path.join(d, 'userdata', 'NiceCrash'))
    open(os.path.join(d, 'portable.txt'), 'w').close()
    b = open(exe, 'rb').read().replace(b'\0NiceCrashGame\0', b'\0NiceCrashTest\0')
    open(os.path.join(d, 'build', 'NiceCrashGame.exe'), 'wb').write(b)
    user = os.path.join(os.environ.get('LOCALAPPDATA', ''), 'NiceCrash')  # read only: the player's dump settings
    for f in ('dump.ini', 'sets.tsv'):
        if os.path.exists(os.path.join(user, f)):
            shutil.copy2(os.path.join(user, f), os.path.join(d, 'userdata', 'NiceCrash', f))
    nd = os.path.join(d, 'nand')
    shutil.copytree(nand, nd)
    ini = os.path.join(d, 's.ini')
    open(ini, 'w').write('[audio]\nmaster = 0\n[game]\npause_unfocused = 0\n')
    shots = ','.join('%d:%s' % (f, os.path.join(d, 's_%d.bmp' % f)) for f in range(600, secs * 60, 1200))
    env = {k: v for k, v in os.environ.items() if not k.startswith('NICECRASH')}
    env.update(NICECRASH_MUTE='1', NICECRASH_SETTINGS_FILE=ini, NICECRASH_NAND=nd, NICECRASH_HIDEWINDOW='offscreen',
               NICECRASH_DISPLAY_WINDOW_MODE='windowed', NICECRASH_DISPLAY_WINDOW_WIDTH='640',
               NICECRASH_DISPLAY_WINDOW_HEIGHT='360', NICECRASH_NO_REAL_INPUT='1', NICECRASH_AUTOPILOT='1',
               NICECRASH_INPUT=RACE_INPUT, NICECRASH_SHOT=shots)
    env.update(x.split('=', 1) for x in extra)
    with open(os.path.join(d, 'out.txt'), 'wb') as o, open(os.path.join(d, 'err.txt'), 'wb') as e:
        p = subprocess.Popen([os.path.join(d, 'build', 'NiceCrashGame.exe')], cwd=os.path.join(d, 'build'), env=env,
                             stdout=o, stderr=e, creationflags=LOW)
        try:
            p.wait(secs)
        except subprocess.TimeoutExpired:
            p.kill()
            p.wait()
    slot_done()
    text = open(os.path.join(d, 'out.txt'), errors='replace').read() + open(os.path.join(d, 'err.txt'), errors='replace').read()
    finished = len(re.findall(r'car 0 finishes', text))
    problems = sorted(set(m.strip()[:120] for m in re.findall(r'^.*(?:\[crash\]|PANIC|ABEND|\[unimpl\]).*$', text, re.M)))
    pics = sorted(glob.glob(os.path.join(d, 's_*.bmp')), key=lambda s: int(re.search(r's_(\d+)', s).group(1)))
    sheet = os.path.join(work, 'sheet%s.png' % tag)
    if pics:
        ps = ("Add-Type -AssemblyName System.Drawing; $f=@(%s); $w=320;$h=180;$c=4;$r=[math]::Ceiling($f.Count/$c);"
              "$b=New-Object System.Drawing.Bitmap ($w*$c),($h*$r);$g=[System.Drawing.Graphics]::FromImage($b);"
              "$n=New-Object System.Drawing.Font 'Arial',10;$i=0;foreach($p in $f){$m=[System.Drawing.Image]::FromFile($p);"
              "$x=($i%%$c)*$w;$y=[math]::Floor($i/$c)*$h;$g.DrawImage($m,$x,$y,$w,$h);"
              "$g.DrawString([IO.Path]::GetFileNameWithoutExtension($p),$n,[System.Drawing.Brushes]::Yellow,$x+2,$y+2);$m.Dispose();$i++};"
              "$b.Save('%s',[System.Drawing.Imaging.ImageFormat]::Png)") % (','.join("'%s'" % p for p in pics), sheet)
        subprocess.run(['powershell', '-NoProfile', '-Command', ps], capture_output=True)
    return finished, problems, len(pics), sheet if os.path.exists(sheet) else None


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--nand', required=True, help='the save folder the scripted race starts from (copied)')
    ap.add_argument('--ref', help='reference 32-bit objects to compare with')
    ap.add_argument('--save-ref', help='save this build\'s 32-bit objects here as a reference')
    ap.add_argument('--x64-patches', help='folder of X64_*.patch decomp patches not landed yet')
    ap.add_argument('--work', default=os.path.join(ROOT, 'build', 'x64check'))
    ap.add_argument('--secs', type=int, default=240)
    ap.add_argument('--jobs', type=int, default=2)
    ap.add_argument('--env', action='append', default=[], help='VAR=val for both races (e.g. NICECRASH_NOHBM=1 while the\n'
                    'HOME menu library does not build for 64-bit)')
    ap.add_argument('--skip32', action='store_true')
    ap.add_argument('--skip64', action='store_true')
    a = ap.parse_args()
    os.makedirs(a.work, exist_ok=True)
    t0 = time.time()
    res = []

    def line(ok, what):
        res.append(ok)
        print('%s  %s' % ('PASS' if ok else 'FAIL', what), flush=True)

    if not a.skip32:
        ok, exe32, obj, log = build32(a.work, a.jobs)
        line(ok, '32-bit build (%s)' % log)
        if a.save_ref and ok:  # a failed build saves nothing to compare with later
            shutil.rmtree(a.save_ref, ignore_errors=True)
            shutil.copytree(obj, a.save_ref)
            print('      objects saved as the reference: %s' % a.save_ref)
        if a.ref:
            same, differ, only = compare(a.ref, obj)
            line(same > 0 and not differ and not only, '32-bit objects vs the reference: %d same, %d differ%s%s' % (
                same, len(differ), (': ' + ' '.join(differ[:12])) if differ else '',
                ('; in one folder only: ' + ' '.join(only[:8])) if only else ''))
        if ok:
            fin, probs, pics, sheet = race(a.work, '32', exe32, a.nand, a.secs, a.env)
            line(fin > 0 and not probs and pics > 0, '32-bit race: %d finish(es), %d pictures, sheet %s%s' % (
                fin, pics, sheet, ('; ' + ' | '.join(probs[:3])) if probs else ''))
    if not a.skip64:
        ok, exe64, notes, log = build64(a.work, a.x64_patches, a.jobs)
        for n in notes:
            print('      ' + n)
        line(ok and not any('FAILED' in n for n in notes), '64-bit build (%s)' % log)
        if ok:
            fin, probs, pics, sheet = race(a.work, '64', exe64, a.nand, a.secs, a.env)
            line(fin > 0 and not probs and pics > 0, '64-bit race: %d finish(es), %d pictures, sheet %s%s' % (
                fin, pics, sheet, ('; ' + ' | '.join(probs[:3])) if probs else ''))
    print('%s after %d min: %d of %d checks passed. Look at the sheets before calling it a pass.' % (
        'PASS' if all(res) else 'FAIL', (time.time() - t0) / 60, sum(res), len(res)))
    return 0 if all(res) else 1


if __name__ == '__main__':
    sys.exit(main())
