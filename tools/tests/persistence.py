"""Run python -I tools/tests/persistence.py on Windows with Zig on PATH.
Build both component probes in a fresh test folder. No game, disc or real profile.
Each row prints the API result and the captured diagnostic, or a dash for silence.
"""
import os
from pathlib import Path as P
import re
import subprocess as sp
import tempfile
import uuid

if not __debug__:
    raise RuntimeError("Assertions must be enabled")

save = """
nand-home nand-fdlimit ini-busy ini-writeclose portable-tree recovery-rename backup-locked nand-create
nand-delete nand-locked nand-readonly nand-replace nand-short nand-buffer nand-full nand-close
nand-unsupported nand-ok ini-locked ini-readonly ini-temp ini-short ini-buffer ini-full ini-limit
ini-ok ini-launcher-readonly ini-launcher-off-readonly put-readonly put-short put-buffer put-full
put-close backup-full backup-rename backup-mkdir backup-ok portable-locked restore-rename
""".split()

def case(d, exe, key):
    d.mkdir()
    (d / 'scratch.only').touch()
    n = d / 'private_nand'
    n.mkdir()
    (d / 'profile/NiceCrash').mkdir(parents=True)
    (d / 'profile/NiceCrash/nand').mkdir()
    (d / 'profile/NiceCrash/nand/private.sav').write_bytes(b'old')
    (d / 'profile/NiceCrash/settings.ini').write_bytes(b'private')
    a = n / 'private.sav'
    b = d / 'private.ini'
    old = b'[audio]\nmaster = 25\n'
    if 'missing' not in key:
        b.write_bytes(b'x\x1a' if 'bad' in key or 'setaside' in key or 'notice' in key else old)
        a.write_bytes(b'old')
    if 'home' in key:
        (n / 'private.nctmp').write_bytes(b'x')
        (n / 'private.nctmp').chmod(292)
    if 'readonly' in key or 'delete' in key:
        (b if key.startswith('ini') else a).chmod(292)
    if 'mkdir' in key:
        (d / 'private_nand_backups').write_bytes(b'file')
    if 'restore' in key:
        sub = d / 'private_nand_backups/2026-10-01_00-00-00'
        sub.mkdir(parents=True)
        (sub / 'private.sav').write_bytes(b'old')
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith(('NICECRASH', 'RECOMPLAUNCHER'))}
    env.update(NICECRASH_NAND='private_nand', NICECRASH_SETTINGS_FILE='private.ini', NICECRASH_HIDEWINDOW='1', NICECRASH_PORTABLE='0', LOCALAPPDATA=str(d / 'profile'), APPDATA=str(d / 'profile'))
    if 'portable' in key:
        env['RECOMPLAUNCHER_DATA'] = str(d / 'portable')
    if 'off' in key:
        env['NICECRASH_ERROR_LOG'] = '0'
    log = d / 'stderr.txt'
    with log.open('wb') as h:
        r = sp.run([exe, key], cwd=d, env=env, stderr=h, stdout=sp.PIPE, timeout=12, creationflags=sp.CREATE_NO_WINDOW)
    assert r.returncode == 0, (r.returncode, key)
    msg = r.stdout.decode()
    lines = log.read_text().splitlines()
    launcher = d / 'profile/NiceCrash/logs/nicecrash_log.txt'
    if launcher.exists():
        lines += [x[20:] for x in launcher.read_text().splitlines()]
    print(key, msg, '|', ' / '.join(lines) or '-', flush=True)
    if 'missing' not in key and 'ok' not in key and ('unsupported' not in key) and ('bad' not in key) and ('setaside' not in key) and ('notice' not in key):
        assert (d / 'private_nand_replaced/private.sav' if key == 'recovery-rename' else a).read_bytes() == b'old', key
        assert b'10' in b.read_bytes() if key == 'ini-locked' else b.read_bytes() == old, key
    if key == 'nand-ok' or key == 'nand-unsupported':
        assert a.read_bytes() == b'new'
    if 'setaside' in key:
        assert b.read_bytes() == b'x\x1a'
    if 'bad' in key or 'notice' in key:
        assert (d / 'private.ini.damaged').read_bytes() == b'x\x1a'
    if key == 'ini-ok':
        assert b'10' in b.read_bytes()
    if key == 'ini-locked':
        assert 'unsaved=1 recovered=1' in msg
    if key in ('ini-load-locked', 'ini-load-readerr', 'ini-load-launcher-locked'):
        assert 'value=80 reload=80 recover=25' in msg
    quiet = any((t in key for t in ('-ok', '-off', '-missing', '-bad')))
    assert len(lines) == int(not quiet), (key, lines)
    assert all((re.fullmatch('\\[[a-z ]+\\] [a-z (),]+ failed \\((win32|errno)=[1-9][0-9]*\\)', x) for x in lines)), lines
    if 'launcher' in key:
        assert log.stat().st_size == 0
    if '-full' in key:
        assert 'win32=112' in lines[0]
    if '-short' in key:
        assert 'errno=28' in lines[0]
    if 'ini-' in key and (not 'load' in key) and (not key.endswith('ok')):
        assert 'unsaved=1' in msg


def main():
    root = P(__file__).resolve().parents[2]
    parent = root / "build/tests"
    parent.mkdir(parents=True, exist_ok=True)
    work = P(tempfile.mkdtemp(dir=parent, prefix="persistence_"))
    print("Evidence", work)
    header = (root / "lib/savebackup.h").read_text(encoding="utf8")
    marker = '"NiceCrashSaveInUse"'
    assert header.count(marker) == 1 and not (root / "sdk/savebackup.h").exists()
    (work / "savebackup.h").write_text(header.replace(marker, '"QTest_' + uuid.uuid4().hex + '"'), encoding="utf8")
    # Use the real debug gate and launcher log routines without linking either application.
    sdk = (root / "sdk/sys.cpp").read_text(encoding="utf8")
    (work / "sdklog.inc").write_text(sdk[sdk.index("void sdk_log("):sdk.index("// display.aspect")], encoding="utf8")
    tasks = (root / "host/src/launcher/tasks.cpp").read_text(encoding="utf8")
    paths = tasks[tasks.index("std::string LogDir()"):tasks.index("std::wstring FormatBytes")]
    log = tasks[tasks.index("static std::string Stamp() {", tasks.index("static void Rotate()")):tasks.index("struct GameWait {")]
    (work / "launcherlog.inc").write_text("namespace tasks {\n" + paths + log + "}\n", encoding="utf8")
    for arch in ("x86", "x86_64"):
        folder = work / arch
        folder.mkdir()
        exe = folder / "persistence.exe"
        sp.run([os.getenv("ZIG") or "zig", "c++", "-target", arch + "-windows-gnu", "-std=c++17", "-O1", "-g0",
                "-I", work, "-I", root / "lib", "-I", root / "sdk", P(__file__).with_name("persistence_test.cpp").resolve(),
                root / "assets/icon/nicecrash.manifest", "-luser32", "-o", exe], cwd=folder, check=True)
        print(arch)
        for key in save:
            case(folder / key, exe, key)
        print("PASS", arch)


if __name__ == "__main__":
    main()
