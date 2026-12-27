"""The shortcut the launcher makes points at the program that can recover from a cut-off update.

    python -I tools/tests/shortcut_target.py

Compiles tools/tests/shortcut_target_test.cpp (x86_64, the project's Zig) with host/src/launcher/tasks.cpp and, in scratch folders
under build/tests, runs it as <install>\\build\\test.exe, next to a stand-in for the top starter (<install>\\NiceCrash.exe) or
without one, with NICECRASH_SHORTCUT_DIR set so nothing is made on the desktop or in the Start menu. Reads the link back:
  release layout   the target is the top NiceCrash.exe (the starter, which puts the launcher back if an update left it missing)
  no starter       the target is the launcher itself, as before
Exit 0 when every case holds, 1 for a failed case, 2 for a setup or build error.
"""
import os
import shutil
import subprocess
import sys
import tempfile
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
    work = Path(tempfile.mkdtemp(prefix="shortcut_", dir=tests))
    print("Test folder", work.relative_to(ROOT), flush=True)
    env = dict(os.environ, ZIG_LOCAL_CACHE_DIR=str(work / "cache"))
    exe = work / "t.exe"
    subprocess.run([zig, "c++", "-target", "x86_64-windows-gnu", "-std=c++17", "-O1", "-g0", "-I", ROOT / "lib",
                    Path(__file__).with_name("shortcut_target_test.cpp").resolve(), ROOT / "lib/settings.cpp",
                    ROOT / "lib/portconfig.cpp", ROOT / "lib/dumpcheck.cpp", "-lole32", "-lshell32", "-lbcrypt", "-luser32",
                    "-luuid", "-lwinhttp", "-o", exe], check=True, cwd=work, env=env)
    failures = []
    for case in ("release_layout", "no_starter"):
        install = work / case / "install"
        (install / "build").mkdir(parents=True)
        (install / "scratch.only").write_bytes(b"")
        if case == "release_layout":
            (install / "NiceCrash.exe").write_bytes(b"MZ starter")
        test = install / "build" / "NiceCrash.exe"
        shutil.copy(exe, test)
        sc = work / case / "shortcuts"
        sc.mkdir()
        e = {k: v for k, v in os.environ.items() if not k.upper().startswith(("NICECRASH", "RECOMPLAUNCHER"))}
        e.update(NICECRASH_SHORTCUT_DIR=str(sc), NICECRASH_SETTINGS_FILE=str(work / case / "settings.ini"),
                 LOCALAPPDATA=str(work / case), USERPROFILE=str(work / case), APPDATA=str(work / case),
                 NICECRASH_PORTABLE="0")
        r = subprocess.run([str(test)], cwd=install / "build", env=e, capture_output=True, timeout=60,
                           creationflags=subprocess.CREATE_NO_WINDOW)
        out = r.stdout.decode("utf8", "replace")
        target = next((l[7:].strip() for l in out.splitlines() if l.startswith("target=")), "")
        want = str(install / ("NiceCrash.exe" if case == "release_layout" else "build/NiceCrash.exe"))
        def field(name):
            return next((l[len(name) + 1:].strip() for l in out.splitlines() if l.startswith(name + "=")), "")
        same = lambda x, y: os.path.normcase(os.path.normpath(x)) == os.path.normcase(os.path.normpath(y))
        # the icon is the target's, and the folder it starts in is the target's
        ok = (r.returncode == 0 and same(target, want) and same(field("icon"), want) and
              same(field("workdir"), os.path.dirname(want)))
        print("%-15s %-4s target=%s%s" % (case, "ok" if ok else "FAIL", target,
                                           "" if ok else "   wanted %s (exit %s)" % (want, r.returncode)), flush=True)
        if not ok:
            failures.append(case)
    print("%d failed" % len(failures))
    return int(bool(failures))


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, KeyError, RuntimeError, subprocess.SubprocessError) as error:
        print(error, file=sys.stderr)
        sys.exit(2)
