"""disc_drive_test.py: the launcher reads a disc image on another drive than itself (Windows).

  python -I tools/tests/disc_drive_test.py PACKAGE --image IMAGE [--nkit IMAGE] [--other DIR] [--data DIR] [--out DIR]

PACKAGE is an unzipped package folder (the one holding NiceCrash.exe and build\\). IMAGE is your own Excite Truck
disc image (.iso, .rvz and so on): only read, never copied into the repo or the output. Each case runs the setup step
the way Quiver Launcher and RecompLauncher do, `build\\NiceCrash.exe --prepare --game <image>`, headless (no window,
no game started), with a scratch settings file, profile and data folder in OUT, never this PC's own.

Cases (each gets its own scratch folder, so each unpacks the disc once: about 0.7 GB in OUT or --data):
  other_drive     the launcher's current folder on another drive than the image (dtk 1.8 drops the image's drive
                  letter; 0.6.0 failed here with "Failed: /<path> not found")
  same_drive      the current folder on the image's drive (worked before, must still work)
  data_elsewhere  the game data folder (RECOMPLAUNCHER_DATA) in --data, when given (put it on a third drive)
  share           the image through \\\\localhost\\<drive>$\\..., when that admin share can be read
  odd_path        the image hard-linked under a folder with spaces and non-English letters in OUT (only when OUT is on
                  the image's drive; nothing is copied)
  nkit            --nkit, an NKit image (read by the launcher itself, not dtk), from the other drive
  long_path       the image hard-linked under folders that make its full path over 260 characters (0.6.2 to 0.6.4
                  said "The disc image isn't there any more"); same drive rule as odd_path
  long_nkit       the same for the --nkit image, when it is on OUT's drive
  not_a_disc      a small text file named .iso: must fail, with a "[launcher] disc: ... refused:" line in the log and
                  the reason on the last output line (Quiver shows only the last lines that aren't "progress")

The "other drive" is the first fixed drive that isn't the image's (or --other, a folder on it). Exit 0 when every case
that could run passed; a case that can't run here (one drive only, no admin share) is reported as skipped.
For a gate, repeat --require for each case that must pass, e.g. --require long_path --require long_nkit.
A pre-existing link in OUT must still refer to the requested image. Use a fresh OUT if it does not.
"""
import argparse
import ctypes
import os
import shutil
import string
import subprocess
import sys
import tempfile
import time


def fixed_drives():
    """Drive roots Windows calls fixed (3), like 'C:\\'."""
    out = []
    mask = ctypes.windll.kernel32.GetLogicalDrives()
    for i, letter in enumerate(string.ascii_uppercase):
        if mask & (1 << i):
            root = letter + ':\\'
            if ctypes.windll.kernel32.GetDriveTypeW(root) == 3:
                out.append(root)
    return out


def run_case(name, pkg, image, cwd, out, data=None):
    """One --prepare run. Returns (exit code, output lines, the log's disc lines, seconds)."""
    case = os.path.join(out, name)
    shutil.rmtree(case, ignore_errors=True)
    prof = os.path.join(case, 'profile')
    data = os.path.join(data, name) if data else os.path.join(case, 'data')
    shutil.rmtree(data, ignore_errors=True)
    os.makedirs(os.path.join(prof, 'AppData', 'Local'))
    os.makedirs(os.path.join(data, 'NiceCrash'), exist_ok=True)
    ini = os.path.join(case, 'settings.ini')
    open(ini, 'w').close()
    env = {k: v for k, v in os.environ.items() if not k.startswith(('NICECRASH', 'RECOMPLAUNCHER'))}
    env.update(RECOMPLAUNCHER_DATA=data, NICECRASH_SETTINGS_FILE=ini, USERPROFILE=prof,
               LOCALAPPDATA=os.path.join(prof, 'AppData', 'Local'), NICECRASH_UPDATE_FAKE='v0.0.0', NICECRASH_MUTE='1',
               NICECRASH_SHORTCUT_DIR=os.path.join(case, 'shortcuts'))
    exe = os.path.join(pkg, 'build', 'NiceCrash.exe')
    t0 = time.time()
    r = subprocess.run([exe, '--prepare', '--game', image], cwd=cwd, env=env, capture_output=True, timeout=1800,
                       creationflags=0x00004000)  # below normal priority
    lines = (r.stdout + r.stderr).decode('utf-8', 'replace').splitlines()
    log = os.path.join(data, 'NiceCrash', 'logs', 'nicecrash_log.txt')
    disc = []
    if os.path.exists(log):
        with open(log, encoding='utf-8', errors='replace') as f:
            disc = [l.rstrip() for l in f if '[launcher] disc:' in l]
    with open(os.path.join(case, 'output.txt'), 'w', encoding='utf-8') as f:
        f.write('cwd %s\n%s --prepare --game %s\n\n%s\n' % (cwd, exe, image, '\n'.join(lines)))
    return r.returncode, lines, disc, time.time() - t0


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('package')
    ap.add_argument('--image', required=True, help='your own disc image; only read')
    ap.add_argument('--other', help='a folder on another drive than the image (default: that drive\'s root)')
    ap.add_argument('--data', help='a folder for the data_elsewhere case (best on a third drive)')
    ap.add_argument('--nkit', help='an NKit image (.nkit.iso) for the nkit case; only read')
    ap.add_argument('--out', help='scratch folder (default: a new temporary one)')
    ap.add_argument('--require', action='append', default=[], metavar='CASE',
                    choices=('same_drive', 'other_drive', 'data_elsewhere', 'share', 'odd_path', 'nkit',
                             'long_path', 'long_nkit', 'not_a_disc'),
                    help='fail if this case is skipped or absent (repeatable)')
    a = ap.parse_args()
    pkg = os.path.abspath(a.package)
    if not os.path.isfile(os.path.join(pkg, 'build', 'NiceCrash.exe')):
        sys.exit('no build\\NiceCrash.exe in ' + pkg)
    image = os.path.abspath(a.image)
    if not os.path.isfile(image):
        sys.exit('no image at ' + image)
    out = os.path.abspath(a.out) if a.out else tempfile.mkdtemp(prefix='disc_drive_test_')
    os.makedirs(out, exist_ok=True)
    drive = os.path.splitdrive(image)[0].upper() + '\\'
    other = a.other or next((d for d in fixed_drives() if d != drive), None)

    results = []  # (case, 'pass' | 'FAIL' | 'skipped', note)

    def ready(name, cwd, img=image, data=None):
        code, lines, disc, secs = run_case(name, pkg, img, cwd, out, data)
        ok = code == 0 and any(l.startswith('progress 1') for l in lines)
        last = next((l for l in reversed(lines) if l.strip()), '(no output)')
        results.append((name, 'pass' if ok else 'FAIL', '%.0f s, exit %s: %s%s' % (
            secs, code, last[:160], '' if ok or not disc else ' | log: ' + disc[-1][-200:])))

    if other:
        ready('other_drive', other)
    else:
        results.append(('other_drive', 'skipped', 'only one fixed drive here'))
    ready('same_drive', drive)
    if a.data:
        ready('data_elsewhere', other or drive, data=os.path.abspath(a.data))
    else:
        results.append(('data_elsewhere', 'skipped', 'no --data given'))
    share = '\\\\localhost\\' + drive[0] + '$' + image[2:]
    if os.path.isfile(share):
        ready('share', other or drive, img=share)
    else:
        results.append(('share', 'skipped', 'the admin share %s$ can\'t be read here' % drive[0]))

    def link_image(name, src, dst):
        try:
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            if not os.path.exists(dst):
                os.link(src, dst)
            if not os.path.samefile(src, dst):
                results.append((name, 'FAIL', 'existing link names another image; use a fresh --out'))
                return False
        except OSError as e:
            results.append((name, 'skipped', 'cannot create or check hard link: %s' % e))
            return False
        return True

    odd = os.path.join(out, 'Jeux vid\u00e9o \u2013 Wii \u6e38\u620f \u00fc', os.path.basename(image))
    linked = False
    if os.path.splitdrive(out)[0].upper() == drive[:2]:
        linked = link_image('odd_path', image, odd)
    else:
        results.append(('odd_path', 'skipped', 'OUT is not on the image\'s drive (no copy is made)'))
    if linked:
        ready('odd_path', other or drive, img=odd)
    if a.nkit:
        ready('nkit', other or drive, img=os.path.abspath(a.nkit))
    else:
        results.append(('nkit', 'skipped', 'no --nkit given'))

    # Past MAX_PATH: Python makes the folders and the link through the \\?\ form; the launcher gets the plain path,
    # as a player's file manager would pass it.
    def deep_link(name, src):
        # Not under OUT\<case>: run_case clears that folder first.
        deep = os.path.join(out, 'deep', name, *(['a folder with a fairly long name for testing paths'] * 5),
                            os.path.basename(src))
        if os.path.splitdrive(out)[0].upper() != os.path.splitdrive(src)[0].upper():
            results.append((name, 'skipped', 'OUT is not on the image\'s drive (no copy is made)'))
            return None
        if not link_image(name, src, '\\\\?\\' + deep):
            return None
        assert len(deep) > 260, deep
        return deep

    deep = deep_link('long_path', image)
    if deep:
        ready('long_path', other or drive, img=deep)
    if a.nkit:
        deep = deep_link('long_nkit', os.path.abspath(a.nkit))
        if deep:
            ready('long_nkit', other or drive, img=deep)

    fake = os.path.join(out, 'not a disc.iso')
    with open(fake, 'w') as f:
        f.write('this is not a disc image\n')
    code, lines, disc, secs = run_case('not_a_disc', pkg, fake, other or drive, out)
    last = next((l for l in reversed(lines) if l.strip()), '')
    ok = code != 0 and any('refused:' in l for l in disc) and 'failed:' in last
    results.append(('not_a_disc', 'pass' if ok else 'FAIL', 'exit %s, last line: %s | log: %s' % (
        code, last[:160], disc[-1][-160:] if disc else '(no refusal line)')))

    for name, verdict, note in results:
        print('%-15s %-7s %s' % (name, verdict, note))
    print('scratch: ' + out)
    missing = set(a.require) - {name for name, verdict, _ in results if verdict == 'pass'}
    if missing:
        print('required cases did not pass: ' + ', '.join(sorted(missing)))
    return 1 if missing or any(v == 'FAIL' for _, v, _ in results) else 0


if __name__ == '__main__':
    sys.exit(main())
