"""Offscreen checks for required programs and the published list of hashes.

From a Windows export, run python -I tools/tests/package_contents.py [source-root].
Needs Zig on PATH. Both architectures use a small resource fixture, never run.
"""
import hashlib
import importlib.util
import inspect
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import zipfile


def check(pkg, folder, arch):
    icon = Path(pkg.PORT) / 'assets/icon'
    res = folder / 'fixture.res'
    src = folder / 'fixture.c'
    exe = folder / 'fixture.exe'
    src.write_text('int main(void) { return 0; }\n', encoding='ascii')
    subprocess.run(['zig', 'rc', '/d', 'NC_EXE=3', '/d', 'NC_VER=1,0,0,0', '/fo', res, 'nicecrash.rc'],
                   cwd=icon, check=True)
    subprocess.run(['zig', 'cc', '-target', arch + '-windows-gnu', '-g0', src, res, '-o', exe], check=True)
    pkg.OUT = str(folder)
    root = folder / 'NiceCrash'
    pkg.PKG = str(root)
    (root / 'build').mkdir(parents=True)
    for rel in pkg.OWN_EXES:
        shutil.copyfile(exe, root / rel)
    failures = []

    def expect(label, prebuilt, missing='', required64=False):
        try:
            if required64 and 'game64' in inspect.signature(pkg.check_hygiene).parameters:
                pkg.check_hygiene(prebuilt, True)
            else:
                pkg.check_hygiene(prebuilt)
        except SystemExit as exc:
            if not missing or missing not in str(exc):
                raise
        else:
            if missing:
                failures.append(label)

    expect('complete', True)
    for rel in ('build/import.exe', 'build/enhance.exe'):
        (root / rel).unlink()
        expect('prebuilt missing ' + rel, True, rel)
        expect('tester missing ' + rel, False, rel)
        shutil.copyfile(exe, root / rel)
    game64 = 'build/NiceCrashGame64.exe'
    (root / game64).unlink()
    expect('64-bit game optional', True)
    expect('64-bit game requested', True, game64, True)
    shutil.copyfile(exe, root / game64)

    dll = root / 'build/Library.DLL'
    dll.write_bytes(b'packaged')
    (root / 'README.txt').write_text('fixture', encoding='ascii')
    archive = folder / 'NiceCrash-fixture-windows-x64.zip'
    with zipfile.ZipFile(archive, 'w', zipfile.ZIP_DEFLATED) as z:
        for path in sorted(root.rglob('*')):
            if path.is_file():
                z.write(path, path.relative_to(folder))
    # A later build changes this directory. The release list must still describe this ZIP.
    dll.write_bytes(b'next build')
    (root / 'build/import.exe').unlink()
    shutil.copyfile(exe, root / 'later.exe')
    pkg.write_sums(str(archive))
    rows = archive.with_suffix('.sha256.txt').read_bytes()
    first = hashlib.sha256(archive.read_bytes()).hexdigest() + '  ' + archive.name
    with zipfile.ZipFile(archive) as z:
        expected = [hashlib.sha256(z.read(name)).hexdigest() + '  ' + name for name in z.namelist()
                    if name.lower().endswith(('.exe', '.dll'))]
    lines = rows.decode('ascii').splitlines()
    if (not lines or lines[0] != first or sorted(lines[1:]) != sorted(expected)
            or b'\r' in rows or not rows.endswith(b'\n')):
        failures.append('hashes must describe exactly the ZIP and its EXE/DLL members')
    print(arch, failures or 'PASS')
    return failures


def main():
    root = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else Path(__file__).resolve().parents[2]
    spec = importlib.util.spec_from_file_location('make_package', root / 'tools/package/make_package.py')
    pkg = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(pkg)
    failed = []
    for arch in ('x86', 'x86_64'):
        with tempfile.TemporaryDirectory() as work:
            failed += check(pkg, Path(work), arch)
    return int(bool(failed))


if __name__ == '__main__':
    sys.exit(main())
