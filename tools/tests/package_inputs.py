"""What tools/package/make_package.py builds from. Windows, Zig and Git on PATH; no package is built.

    python -I tools/tests/package_inputs.py [source-root]

1. Uncommitted release inputs stop the build (check_clean_inputs), in a throwaway Git repository: an edit or a new
   file under host, lib, tools/import, tools/enhance or assets/icon, or an edit to build.sh, stops it with the file
   named; an edit elsewhere (docs) doesn't. main() stops there before building anything or removing the last package.
2. --game64 takes only the 64-bit game (add_game64): small fixture programs get the real version resource of each of
   our programs (assets/icon/nicecrash.rc). The launcher and the starter, 64-bit too, are refused, and so are a 32-bit
   game, a 64-bit program with no version resource and a file that isn't a program; the 64-bit game is taken.
   main() refuses a wrong --game64 with the other arguments, before anything is built.
"""
import importlib.util
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else Path(__file__).resolve().parents[2]


def load():
    spec = importlib.util.spec_from_file_location('make_package', ROOT / 'tools/package/make_package.py')
    pkg = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(pkg)
    return pkg


def stops(fn, *args):
    """The make_package message when fn stops, else None."""
    try:
        fn(*args)
    except SystemExit as e:
        return str(e)
    return None


def git(repo, *args):
    subprocess.run(['git', '-C', str(repo), *args], check=True, capture_output=True)


def inputs(pkg, work, failures):
    repo = work / 'repo'
    files = ['host/src/main.cpp', 'lib/settings.cpp', 'tools/import/import.cpp', 'tools/enhance/enhance.cpp',
             'assets/icon/nicecrash.rc', 'build.sh', 'docs/README.md']
    for f in files:
        (repo / f).parent.mkdir(parents=True, exist_ok=True)
        (repo / f).write_text('// committed\n', encoding='ascii')
    git(repo.parent, 'init', '-q', str(repo))
    git(repo, 'add', '-A')
    git(repo, '-c', 'user.name=test', '-c', 'user.email=test@invalid', 'commit', '-q', '-m', 'fixture')
    pkg.PORT = str(repo)
    if not hasattr(pkg, 'check_clean_inputs'):
        print('  no check_clean_inputs: nothing stops an uncommitted release input <- WRONG')
        failures.append('inputs: no check')
        return

    def expect(label, want_stop, name=None):
        msg = stops(pkg.check_clean_inputs)
        ok = (msg is not None) == want_stop and (not want_stop or (name in msg and 'uncommitted' in msg))
        print('  inputs %-34s %s' % (label, 'stops' if msg else 'goes on'), '' if ok else '<- WRONG')
        if not ok:
            failures.append('inputs: ' + label)

    expect('clean', False)
    for f in files[:-1]:
        p = repo / f
        p.write_text('// half-done edit\n', encoding='ascii')
        expect('edit ' + f, True, f)
        git(repo, 'checkout', '-q', '--', f)
    for f in ('host/src/launcher/new.cpp', 'tools/enhance/new.h', 'lib/new.cpp'):
        p = repo / f
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text('// new\n', encoding='ascii')
        expect('new file ' + f, True, f)
        p.unlink()
    (repo / 'docs/README.md').write_text('// edit outside the inputs\n', encoding='ascii')
    expect('edit docs/README.md', False)
    git(repo, 'checkout', '-q', '--', 'docs/README.md')

    # main(): the stop comes before the launcher is built and before the last package is removed.
    (repo / 'host/src/main.cpp').write_text('// half-done edit\n', encoding='ascii')
    out = work / 'out'
    last = out / 'NiceCrash' / 'kept.txt'
    last.parent.mkdir(parents=True)
    last.write_text('the last package', encoding='ascii')
    pkg.OUT, pkg.PKG = str(out), str(out / 'NiceCrash')
    built = []
    pkg.build_launcher = lambda: built.append('launcher')
    pkg.build_game = lambda dol: built.append('game')
    dol = work / 'main.dol'
    dol.write_bytes(b'not a real dol')
    argv, sys.argv = sys.argv, ['make_package.py', '--prebuilt', '--dol', str(dol)]
    try:
        msg = stops(pkg.main)
    finally:
        sys.argv = argv
    ok = msg is not None and 'host/src/main.cpp' in msg and not built and last.exists()
    print('  main() with an edit under host: %s, built %s, last package %s' %
          ('stops' if msg else 'goes on', built or 'nothing', 'kept' if last.exists() else 'REMOVED'), '' if ok else '<- WRONG')
    if not ok:
        failures.append('main: stops before building')


def game64(pkg, work, failures):
    icon = ROOT / 'assets/icon'
    src = work / 'fixture.c'
    src.write_text('int main(void) { return 0; }\n', encoding='ascii')
    exes = {}
    for name, nc_exe, arch in (('launcher', 1, 'x86_64'), ('starter', 2, 'x86_64'), ('game32', 5, 'x86'),
                               ('game64 built 32-bit', 6, 'x86'), ('game64', 6, 'x86_64'), ('no resource', None, 'x86_64')):
        exe = work / (name.replace(' ', '_') + '.exe')
        res = []
        if nc_exe:
            r = work / (name.replace(' ', '_') + '.res')
            subprocess.run(['zig', 'rc', '/d', 'NC_EXE=%d' % nc_exe, '/d', 'NC_VER=1,0,0,0', '/fo', str(r), 'nicecrash.rc'],
                           cwd=icon, check=True)
            res = [str(r)]
        subprocess.run(['zig', 'cc', '-target', arch + '-windows-gnu', '-g0', str(src), *res, '-o', str(exe)], check=True)
        exes[name] = exe
    text = work / 'notes.txt'
    text.write_text('not a program', encoding='ascii')
    exes['a text file'] = text
    pkg.PKG = str(work / 'pkg')
    (work / 'pkg' / 'build').mkdir(parents=True)
    for name, exe in exes.items():
        msg = stops(pkg.add_game64, str(exe))
        want_taken = name == 'game64'
        ok = (msg is None) == want_taken
        print('  --game64 %-20s %s' % (name, 'taken' if msg is None else 'refused: ' + msg.split(': ', 1)[-1][-70:]),
              '' if ok else '<- WRONG')
        if not ok:
            failures.append('game64: ' + name)
    kept = work / 'pkg' / 'build' / 'NiceCrashGame64.exe'
    if not kept.exists() or kept.read_bytes() != exes['game64'].read_bytes():
        failures.append('game64: the real one must be copied in')
    # main(): the starter as --game64 stops with the arguments, before anything is built.
    built = []
    pkg.build_launcher = lambda: built.append('launcher')
    pkg.build_game = lambda dol: built.append('game')
    pkg.check_clean_inputs = lambda: built.append('(inputs checked)')
    argv, sys.argv = sys.argv, ['make_package.py', '--prebuilt', '--dol', str(text), '--game64', str(exes['starter'])]
    try:
        msg = stops(pkg.main)
    finally:
        sys.argv = argv
    ok = msg is not None and 'is not the 64-bit game' in msg and not built
    print('  main() with the starter as --game64: %s, built %s' % ('stops' if msg else 'goes on', built or 'nothing'),
          '' if ok else '<- WRONG')
    if not ok:
        failures.append('main: --game64 refused first')


def main():
    failures = []
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        print('release inputs (row 33)')
        inputs(load(), work, failures)
        print('--game64 (row 32)')
        game64(load(), work, failures)
    print('Failures', failures)
    return int(bool(failures))


if __name__ == '__main__':
    sys.exit(main())
