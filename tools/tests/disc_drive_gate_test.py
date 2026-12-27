"""disc_drive_test.py's verdict must not cover the wrong image or a case that never ran.

    python -I tools/tests/disc_drive_gate_test.py

Runs disc_drive_test.main() with a stub in place of the launcher (no game, no disc data: one-byte fixtures), against
hard links the test makes itself. Checks that:
  - a fresh OUT makes odd_path/long_path/long_nkit links to the requested images, and the cases pass;
  - a second run with other images and the same OUT does NOT reuse the first run's links (the case FAILs, the launcher
    stub is never given the stale link, and the exit status is 1);
  - --require makes a skipped or absent case (here long_nkit with no --nkit) a failure;
  - without --require a skipped case still exits 0.
Needs an NTFS temp folder (hard links). Exit 0 when every check holds.
"""
import contextlib
import importlib.util
import io
import os
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location('disc_drive_test', os.path.join(HERE, 'disc_drive_test.py'))
ddt = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ddt)

calls = []  # (case name, image the launcher stub was given)


def stub_run_case(name, pkg, image, cwd, out, data=None):
    calls.append((name, image))
    if name == 'not_a_disc':
        return 1, ['failed: not a disc image'], ['[launcher] disc: refused: not a disc'], 0.0
    return 0, ['progress 1'], [], 0.0


ddt.run_case = stub_run_case


def run(pkg, image, out, *extra):
    calls.clear()
    argv = ['disc_drive_test.py', pkg, '--image', image, '--out', out, '--other', os.path.dirname(image)] + list(extra)
    buf = io.StringIO()
    old = sys.argv
    sys.argv = argv
    try:
        with contextlib.redirect_stdout(buf):
            code = ddt.main()
    finally:
        sys.argv = old
    return code, buf.getvalue(), list(calls)


def main():
    t = tempfile.mkdtemp(prefix='disc_drive_gate_test_')
    pkg = os.path.join(t, 'pkg')
    os.makedirs(os.path.join(pkg, 'build'))
    open(os.path.join(pkg, 'build', 'NiceCrash.exe'), 'wb').close()
    imgs = {}
    for k in 'AB':  # the same file names in two folders: the stale-link case of a second source with the same OUT
        os.makedirs(os.path.join(t, k))
        imgs[k] = os.path.join(t, k, 'game.iso')
        imgs[k + 'n'] = os.path.join(t, k, 'game.nkit.iso')
        for p, c in ((imgs[k], k), (imgs[k + 'n'], k.lower())):
            with open(p, 'w') as f:
                f.write(c)
    out = os.path.join(t, 'out')
    bad = 0

    def check(name, ok, note=''):
        nonlocal bad
        print('%-4s %s%s' % ('ok' if ok else 'FAIL', name, (' | ' + note) if note and not ok else ''))
        bad += 0 if ok else 1

    req = ['--require', 'odd_path', '--require', 'long_path', '--require', 'long_nkit']
    code, text, calls1 = run(pkg, imgs['A'], out, '--nkit', imgs['An'], *req)
    check('fresh OUT, image A: exit 0 with the required cases', code == 0, text[-800:])
    links = {n: i for n, i in calls1 if n in ('odd_path', 'long_path', 'long_nkit')}
    check('the link cases ran', sorted(links) == ['long_nkit', 'long_path', 'odd_path'], str(links))
    same = all(os.path.samefile(i, imgs['A' if n != 'long_nkit' else 'An']) for n, i in links.items())
    check('each link is the requested image', same)

    code, text, calls2 = run(pkg, imgs['B'], out, '--nkit', imgs['Bn'], *req)
    stale = [n for n, i in calls2 if n in ('odd_path', 'long_path', 'long_nkit')]
    check('second run, same OUT, other images: exit 1', code == 1, text[-800:])
    check('the stale links were not handed to the launcher', not stale, str(stale))
    check('the stale cases say FAIL', text.count('existing link names another image') == 3, text[-800:])

    out2 = os.path.join(t, 'out2')
    code, text, _ = run(pkg, imgs['B'], out2, '--nkit', imgs['Bn'], *req)
    check('fresh OUT again, image B: exit 0', code == 0, text[-800:])

    out3 = os.path.join(t, 'out3')
    code, text, _ = run(pkg, imgs['A'], out3, *req)
    check('--require long_nkit with no --nkit: exit 1', code == 1 and 'long_nkit' in text.split('did not pass')[-1], text[-800:])
    code, text, _ = run(pkg, imgs['A'], os.path.join(t, 'out4'))
    check('no --require: the skipped nkit cases still exit 0', code == 0, text[-800:])
    print('%d check(s) failed' % bad)
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
