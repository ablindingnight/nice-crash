"""settings.ini and dump.ini under long and non-Latin folder names (260 characters and more, UTF-8).

    python -I -X utf8 tools/tests/config_paths.py

Compiles tools/tests/config_paths_test.cpp with lib/settings.cpp and lib/portconfig.cpp (x86_64, the project's Zig, the release
manifest that asks for the UTF-8 code page) and runs 28 cases in scratch folders under build/tests: the file sits at 240 ..
575 characters, or under folders named in Chinese, Japanese and accented letters. Each case reads a file with a value (17,
or disc=OLD) and a line that must survive (KEEP), edits it, and checks the bytes on disk after the process ends: the old
value read, the edit saved (settings.ini master=23; dump.ini gained "changed"), KEEP still there. Evidence stays in the folder.
Exit 0 when every case holds, 1 for a failed case, 2 for a setup or build error.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SETTINGS = "[audio]\nmaster=17\n[future]\nx=KEEP\n"
DUMP = "disc=OLD\nverified=1\nextra=KEEP\n"


def compiler():
    zig = os.getenv("ZIG") or shutil.which("zig.exe")
    if zig:
        return Path(zig).resolve(strict=True)
    found = sorted((Path(os.environ["LOCALAPPDATA"]) / "Microsoft/WinGet/Packages").glob("zig.zig*/*/zig.exe"))
    if not found:
        raise RuntimeError("Set ZIG to the path of the project's zig.exe")
    return found[0]


def build(prefix="cfgpath_"):
    """Compiles the probe; returns (scratch folder, exe)."""
    zig = compiler()
    tests = ROOT / "build/tests"
    tests.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix=prefix, dir=tests))
    print("Test folder", work.relative_to(ROOT), flush=True)
    env = dict(os.environ, ZIG_LOCAL_CACHE_DIR=str(work / "cache"))
    res = work / "probe.res"
    subprocess.run([zig, "rc", "/fo", str(res), "nicecrash.rc"], check=True, cwd=ROOT / "assets/icon", env=env)
    exe = work / "config_paths_test.exe"
    subprocess.run([zig, "c++", "-target", "x86_64-windows-gnu", "-std=c++17", "-O1", "-g0", "-I", ROOT / "lib", "-I", ROOT / "sdk",
                    Path(__file__).with_name("config_paths_test.cpp").resolve(), ROOT / "lib/settings.cpp",
                    ROOT / "lib/portconfig.cpp", ROOT / "sdk/hostcfg.cpp", res, "-o", exe], check=True, cwd=work, env=env)
    return work, exe


def main():
    work, exe = build()
    out = work / "cases"
    out.mkdir()
    base_env = {k: v for k, v in os.environ.items() if not k.upper().startswith(("NICECRASH", "RECOMPLAUNCHER"))}
    failures = []

    def case(tag, op, n=0, suffix=""):
        root = out / tag
        root.mkdir()
        rel = root / suffix if suffix else root
        name = "dump.ini" if op == "dump" else "settings.ini"
        if n:  # fill with folders of at most 76 characters until the file is n characters long
            while n - len(str(rel / "NiceCrash" / name)) > 100:
                rel = rel / ("d" * 76)
            k = n - len(str(rel / "NiceCrash" / name)) - 1
            rel = rel / ("x" * k)
        f = rel / "NiceCrash" / name
        long_f = Path("\\\\?\\" + str(f))  # creating the test file needs the extended form
        os.makedirs(str(long_f.parent), exist_ok=True)
        long_f.write_bytes((DUMP if op == "dump" else SETTINGS).encode("utf-8"))
        e = dict(base_env, RECOMPLAUNCHER_DATA=str(rel), NICECRASH_SETTINGS_FILE=str(f.parent / "settings.ini"),
                 NICECRASH_NO_REAL_INPUT="1", NICECRASH_MUTE="1", USERPROFILE=str(root), APPDATA=str(root),
                 LOCALAPPDATA=str(root), TMP=str(root), TEMP=str(root))
        t = time.monotonic()
        p = subprocess.run([exe, op], cwd=root, env=e, capture_output=True, timeout=45, creationflags=subprocess.CREATE_NO_WINDOW)
        data = long_f.read_bytes().decode("utf-8", "replace")
        text = p.stdout.decode("utf8", "replace").strip()
        bad = []
        if p.returncode:
            bad.append("exit %d" % p.returncode)
        if "KEEP" not in data:
            bad.append("KEEP lost")
        if op == "dump":
            if "read=1" not in text or "disc=OLD" not in text:
                bad.append("did not read the map")
            if "write=1" not in text or "changed=yes" not in data:
                bad.append("did not save the map")
        else:
            if "first=17" not in text:
                bad.append("did not read 17")
            if "now=23" not in text or not re.search(r"master\s*=\s*23", data) or "pending=0" not in text:
                bad.append("edit not saved")
        print("%-12s %-4s chars=%-4d %s%s" % (tag, "ok" if not bad else "FAIL", len(str(f)), text[-70:],
              ("   WRONG: " + "; ".join(bad)) if bad else ""), flush=True)
        if bad:
            failures.append(tag)

    for k in ("éü", "名前", "名前éü"):
        case("s" + k, "settings", suffix=k)
        case("d" + k, "dump", suffix=k)
    for n in (240, 249, 250, 251, 254, 259, 260, 310, 575):
        case("s%d" % n, "settings", n=n)
        case("d%d" % n, "dump", n=n)
    case("sU310", "settings", n=310, suffix="日本語é")
    case("dU310", "dump", n=310, suffix="日本語é")
    case("sU248", "settings", n=248, suffix="名前" * 32)
    case("dU248", "dump", n=248, suffix="名前" * 32)
    print("%d cases, %d failed" % (28, len(failures)))
    return int(bool(failures))


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, KeyError, RuntimeError, subprocess.SubprocessError) as error:
        print(error, file=sys.stderr)
        sys.exit(2)
