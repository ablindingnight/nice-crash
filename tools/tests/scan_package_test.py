"""scan_package.py must fail, not say "clean", when a comparison input is missing, empty or unusable.

    python -I tools/tests/scan_package_test.py

Builds tiny synthetic packages, discs and DOLs in a temporary folder (no game data) and checks the scanner's exit
status and verdict line for each. Exit 0 when every case behaves.
"""
import os
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
SCAN = os.path.join(HERE, '..', 'package', 'scan_package.py')
RUN = bytes((i * 37 + 11) % 251 for i in range(64))  # 64 distinct bytes: a "byte run of the DOL" the scanner will look for


def make_dol(path, off=0x100, size=0x40):
    h = bytearray(0x100)
    struct.pack_into('>I', h, 0, off)
    struct.pack_into('>I', h, 0x48, 0x80003100)
    struct.pack_into('>I', h, 0x90, size)
    with open(path, 'wb') as f:
        f.write(h + RUN[:size] + bytes(0x40))


def scan(*args):
    r = subprocess.run([sys.executable, '-I', SCAN] + list(args), capture_output=True, text=True)
    return r.returncode, r.stdout + r.stderr


def main():
    t = tempfile.mkdtemp(prefix='scan_package_test_')
    pkg = os.path.join(t, 'pkg')
    os.makedirs(pkg)
    with open(os.path.join(pkg, 'a.txt'), 'wb') as f:
        f.write(b'nothing from the game here\n')
    dol = os.path.join(t, 'main.dol')
    make_dol(dol)
    disc = os.path.join(t, 'disc')
    os.makedirs(disc)
    with open(os.path.join(disc, 'x.bin'), 'wb') as f:
        f.write(b'a disc file, not in the package')
    empty_pkg = os.path.join(t, 'empty_pkg')
    os.makedirs(empty_pkg)
    empty_disc = os.path.join(t, 'empty_disc')
    os.makedirs(empty_disc)
    short_dol = os.path.join(t, 'short.dol')
    open(short_dol, 'wb').write(b'\0' * 16)
    out_dol = os.path.join(t, 'out.dol')
    make_dol(out_dol, off=0x100, size=0x4000)  # a section that runs past the end of the file
    leak = os.path.join(t, 'leak')
    os.makedirs(leak)
    with open(os.path.join(leak, 'b.bin'), 'wb') as f:
        f.write(b'xx' + RUN + b'yy')

    cases = [  # (name, args, exit code, text that must be in the output)
        ('full and clean', [pkg, '--dol', dol, '--disc', disc], 0, 'clean: no file or byte run'),
        ('full flag, full inputs', [pkg, '--dol', dol, '--disc', disc, '--full'], 0, 'clean: no file or byte run'),
        ('partial: package only', [pkg], 0, 'partial scan'),
        ('partial: dol only', [pkg, '--dol', dol], 0, 'partial scan'),
        ('partial: disc only', [pkg, '--disc', disc], 0, 'partial scan'),
        ('--full without inputs', [pkg, '--full'], 2, '--full needs both'),
        ('--full without the disc', [pkg, '--dol', dol, '--full'], 2, '--full needs both'),
        ('missing package', [os.path.join(t, 'nope'), '--dol', dol, '--disc', disc], 2, 'error'),
        ('empty package', [empty_pkg, '--dol', dol, '--disc', disc], 2, 'no files in the package'),
        ('missing dol', [pkg, '--dol', os.path.join(t, 'nope.dol'), '--disc', disc], 2, '--dol must name'),
        ('empty dol argument', [pkg, '--dol', '', '--disc', disc], 2, '--dol must name'),
        ('short dol', [pkg, '--dol', short_dol, '--disc', disc], 2, '--dol must name'),
        ('dol section past the end', [pkg, '--dol', out_dol, '--disc', disc], 2, 'outside the file'),
        ('missing disc', [pkg, '--dol', dol, '--disc', os.path.join(t, 'nope')], 2, '--disc must name'),
        ('empty disc', [pkg, '--dol', dol, '--disc', empty_disc], 2, 'no files in the --disc'),
        ('a dol run in a package file', [leak, '--dol', dol, '--disc', disc], 1, 'main.dol'),
    ]
    bad = 0
    for name, args, code, text in cases:
        got, out = scan(*args)
        ok = got == code and text in out and ('clean:' not in out or code == 0)
        print('%-4s %s (exit %s, wanted %s)' % ('ok' if ok else 'FAIL', name, got, code))
        if not ok:
            bad += 1
            print('     ' + out.strip().replace('\n', '\n     ')[-600:])
    print('%d of %d cases behave' % (len(cases) - bad, len(cases)))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
