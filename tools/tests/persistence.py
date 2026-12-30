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
load = """
ini-load-launcher-bad message-readerr current-launcher-locked current-missing heal-locked
message-locked message-missing ini-load-locked-again ini-load-locked-cached nand-load-close
nand-load-length restore-invalid nand-load-fdlimit nand-load-seek ini-load-notice nand-load-missing
nand-load-locked nand-load-readerr nand-load-ok ini-load-missing ini-load-locked ini-load-readerr
ini-load-close ini-load-ok ini-load-launcher-locked ini-load-launcher-off-locked ini-load-bad
ini-load-setaside restore-locked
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
        (n / 'private.nctmp').chmod(0o444)
    if 'readonly' in key or 'delete' in key:
        (b if key.startswith('ini') else a).chmod(0o444)
    if 'mkdir' in key:
        (d / 'private_nand_backups').write_bytes(b'file')
    if 'restore' in key:
        sub = d / 'private_nand_backups/2026-10-01_00-00-00'
        sub.mkdir(parents=True)
        (sub / ('foo.bar' if 'invalid' in key else 'private.sav')).write_bytes(b'old')
    if key == 'current-missing':
        n.rmdir()
    if key in ('message-locked', 'message-readerr'):
        (d / 'private.ini.notice').write_bytes(b'private.ini.damaged')
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith(('NICECRASH', 'RECOMPLAUNCHER'))}
    env.update(NICECRASH_NAND='private_nand', NICECRASH_SETTINGS_FILE='private.ini', NICECRASH_HIDEWINDOW='1', NICECRASH_PORTABLE='0', LOCALAPPDATA=str(d / 'profile'), APPDATA=str(d / 'profile'))
    if 'portable' in key:
        env['RECOMPLAUNCHER_DATA'] = str(d / 'portable')
        # A hidden run closes without asking (tools/tests/portable_copy.py covers that). These cases are about the
        # question and the report after it, and the test counts the question without showing it.
        del env['NICECRASH_HIDEWINDOW']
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
    # A file set aside is said plainly first, with its own name and the new one (never a folder); the rest keep one shape.
    plain = [x for x in lines if x.startswith('[settings] ')]
    if 'bad' in key or key == 'ini-load-notice':
        assert len(plain) == 1 and lines[0] == plain[0], (key, lines)
        assert re.fullmatch(r'\[settings\] [a-z.]+ was damaged and moved aside as [a-z.]+\.damaged[0-9]*; '
                            r'the settings went back to their defaults', plain[0]), plain
    else:
        assert not plain, (key, lines)
    lines = lines[len(plain):]
    quiet = any((t in key for t in ('-ok', '-off', '-missing')))
    assert len(lines) == (2 if 'again' in key or key == 'ini-load-notice' else int(not quiet)), (key, lines)
    if 'bad' in key or key == 'ini-load-notice':
        assert 'defaults restored' in lines[0] and 'win32=13' in lines[0]
    if key == 'ini-load-notice':
        assert '[settings notice]' in lines[1]
    if key == 'ini-load-locked-cached':
        assert 'prior=25 value=25 reload=25 recover=25' in msg
    if key == 'nand-load-readerr':
        assert 'read=0 retry=0 close=0' in msg
    if key in ('message-locked', 'message-readerr'):
        assert (d / 'private.ini.notice').read_bytes() == b'private.ini.damaged'
    if key == 'current-launcher-locked':
        assert 'poll=0 poll=0' in msg
    if 'portable' in key:
        # The copy is whole or not made: held, it is tried again, the player is asked once, and it is then complete.
        # The step that failed is logged once, however often the folder is asked for.
        assert msg == 'dialogs=1' and lines == ['[portable copy] copy failed (win32=32)'], (key, msg, lines)
        made = d / 'portable/NiceCrash'
        assert (made / 'settings.ini').read_bytes() == b'private' and (made / 'nand/private.sav').read_bytes() == b'old', key
        assert (made / '.copy-complete').exists() and len(list((d / 'portable').iterdir())) == 1, key
    if key == 'nand-load-ok':
        assert 'open=0 read=3 close=0' in msg
    if key == 'nand-load-length':
        # Pins today's behaviour (row 19 may change it later): the failed seek still answers 0 (the SDK's result),
        # the error is logged once, and the reading position comes back, so the rest of the file reads as before.
        # The length it gives is not checked here.
        assert re.fullmatch(r'open=0 pre=1 lengthrc=0 length=[0-9]+ read=2 rest=ld close=0', msg), msg
        assert lines == ['[nand] seek end failed (errno=5)'], lines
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
    # The settings writer lock is named after the path as given, here always the relative "private.ini": two runs of
    # this test on one PC shared it, and one saw the other's lock ("writer lock failed", case ini-locked). This run's
    # copy of the settings code gets a lock name of its own.
    settings = (root / "lib/settings.cpp").read_text(encoding="utf8")
    lock = '"Local\\\\NiceCrashSettings_%08X"'
    assert settings.count(lock) == 1 and not (root / "tools/tests/settings.cpp").exists()
    (work / "settings.cpp").write_text(settings.replace(lock, '"Local\\\\QTest_' + uuid.uuid4().hex + '_%08X"'), encoding="utf8")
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
        for key in save + load:
            case(folder / key, exe, key)
        print("PASS", arch)


if __name__ == "__main__":
    main()
