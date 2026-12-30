"""The launcher's reading of a dump's region, a package's build date, and a re-check (what 0.6.4's fresh read found).

    python -I -X utf8 tools/tests/launcher_read.py

Compiles tools/tests/launcher_read_test.cpp (x86_64, the project's Zig) with host/src/launcher/tasks.cpp and runs it in scratch
folders under build/tests. No disc data: the dump is empty files, the disc check is a fake. What it checks:
  region   a verified dump shows the region of its main.dol (the fake's), with no boot.bin, with a matching one, and with a
           conflicting one; an unverified dump still shows its header.
  built    "built=" in build_info.txt shows as the package's date; a bad month, day, hour, minute or trailing text keeps the
           game file's date.
  recheck  a re-check of a ready-made install is remembered as one by the checklist (the screen uses it to not offer shortcuts
           again).
Exit 0 when every case holds, 1 for a failed case, 2 for a setup or build error.
"""
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def compiler():
    zig = os.getenv("ZIG") or shutil.which("zig.exe")
    if zig:
        return Path(zig).resolve(strict=True)
    found = sorted((Path(os.environ["LOCALAPPDATA"]) / "Microsoft/WinGet/Packages").glob("zig.zig*/*/zig.exe"))
    if not found:
        raise RuntimeError("Set ZIG to the path of the project's zig.exe")
    return found[0]


def main():
    zig = compiler()
    tests = ROOT / "build/tests"
    tests.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="lread_", dir=tests))
    print("Test folder", work.relative_to(ROOT), flush=True)
    env = dict(os.environ, ZIG_LOCAL_CACHE_DIR=str(work / "cache"))
    exe_src = work / "launcher_read_test.exe"
    subprocess.run([zig, "c++", "-target", "x86_64-windows-gnu", "-std=c++17", "-O1", "-g0", "-I", ROOT / "lib",
                    Path(__file__).with_name("launcher_read_test.cpp").resolve(), ROOT / "lib/settings.cpp",
                    ROOT / "lib/portconfig.cpp", ROOT / "lib/dumpcheck.cpp", "-lole32", "-lshell32", "-lbcrypt", "-luser32",
                    "-luuid", "-lwinhttp", "-o", exe_src], check=True, cwd=work, env=env)
    base_env = {k: v for k, v in os.environ.items() if not k.upper().startswith(("NICECRASH", "RECOMPLAUNCHER", "FAKE_"))}
    failures = []

    GAME_DATE = time.mktime((2026, 3, 4, 5, 6, 30, 0, 0, -1))  # 4 Mar 2026, 05:06, local time

    def install(tag, build_line=None):
        """A ready-made install: <dir>\\build\\{test exe, NiceCrashGame.exe, build_info.txt}."""
        root = work / tag
        b = root / "build"
        b.mkdir(parents=True)
        shutil.copy(exe_src, b / "t.exe")
        (b / "NiceCrashGame.exe").write_bytes(b"MZ game")
        # One fixed date for every copy's game file: the cases below compare the date shown for one copy with the date
        # shown for another, and copies made either side of a minute's end once differed.
        os.utime(b / "NiceCrashGame.exe", (GAME_DATE, GAME_DATE))
        info = "decomp=abcdef0123\n" + (build_line + "\n" if build_line is not None else "")
        (b / "build_info.txt").write_text(info)
        return root, b

    def run(root, b, args, **extra):
        e = dict(base_env, NICECRASH_SETTINGS_FILE="synthetic.ini", RECOMPLAUNCHER_DATA=str(root / "data"), LOCALAPPDATA=str(root),
                 APPDATA=str(root), USERPROFILE=str(root), TEMP=str(root), TMP=str(root), NICECRASH_PORTABLE="0", **extra)
        (root / "data").mkdir(exist_ok=True)
        p = subprocess.run([str(b / "t.exe")] + [str(a) for a in args], cwd=b, env=e, capture_output=True, timeout=60,
                           creationflags=subprocess.CREATE_NO_WINDOW)
        return p.returncode, p.stdout.decode("utf8", "replace").strip()

    def verdict(tag, ok, text):
        print("%-22s %-4s %s" % (tag, "ok" if ok else "FAIL", text), flush=True)
        if not ok:
            failures.append(tag)

    # region
    for i, (fake, header, verified, want) in enumerate([
            ("REXP01", None, True, "id=REXP01"), ("REXJ01", None, True, "id=REXJ01"), ("REXP01", "REXP01", True, "id=REXP01"),
            ("REXJ01", "REXE01", True, "id=REXJ01"), ("REXE01", None, True, "id=REXE01"),
            ("REXP01", "REXE01", False, "id=REXE01"), ("REXP01", None, False, "id=,")]):
        root, b = install("region%d" % i)
        dump = root / "dump"
        (dump / "files").mkdir(parents=True)
        (dump / "sys").mkdir()
        (dump / "files/tocres.res").write_bytes(b"x")
        (dump / "sys/main.dol").write_bytes(b"x" * 300)
        if header:
            (dump / "sys/boot.bin").write_bytes(header.encode() + b"\0" * 0x400)
        extra = {"FAKE_ID": fake}
        if not verified:
            extra["FAKE_UNVERIFIED"] = "1"
        rc, out = run(root, b, ["region", dump], **extra)
        want_text = want.rstrip(",")
        verdict("region %s hdr=%s %s" % (fake, header or "-", "ok-disc" if verified else "unverified"),
                rc == 0 and (out.endswith(want_text) or (want == "id=," and "id=" in out and "verified=0" in out)), out)

    # build date
    root, b = install("built_none")
    rc, fallback = run(root, b, ["built"])
    verdict("built: no line (file date)", rc == 0 and fallback == "built=4 Mar 2026, 05:06", fallback)
    for i, (line, want) in enumerate([
            ("built=2026-02-28 13:45", "built=28 Feb 2026, 13:45"), ("built=2028-02-29 00:00", "built=29 Feb 2028, 00:00"),
            ("built=2026-12-31 23:59", "built=31 Dec 2026, 23:59"),
            ("built=2026-02-31 25:67extra", fallback), ("built=2026-13-01 10:00", fallback), ("built=2026-00-10 10:00", fallback),
            ("built=2026-02-29 10:00", fallback), ("built=2026-01-01 24:00", fallback), ("built=2026-01-01 10:60", fallback),
            ("built=2026-01-01 10:00 extra", fallback), ("built=garbage", fallback), ("built=", fallback)]):
        root, b = install("built%d" % i, line)
        rc, out = run(root, b, ["built"])
        verdict("built: %s" % line, rc == 0 and out == want, out)

    # re-check
    root, b = install("recheck")
    rc, out = run(root, b, ["recheck"])
    verdict("recheck remembered", rc == 0 and "remembers_recheck=1" in out, out)

    print("%d failed" % len(failures))
    return int(bool(failures))


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, KeyError, RuntimeError, subprocess.SubprocessError) as error:
        print(error, file=sys.stderr)
        sys.exit(2)
