"""Settings > Display > "Reset this page" puts back every row on the page, the Launcher theme row included.

    python -I tools/tests/reset_page.py [LAUNCHER_EXE]

Runs the built launcher (default build/NiceCrash.exe) in picture mode (--ui-shot, no window) in a scratch portable folder
under build/tests, with a settings.ini that has V-sync off and the Light theme. Nine times Down from the page's first row
reaches the "Reset this page" link, Enter presses it. Afterwards settings.ini must have neither setting left: both are
back at their defaults. Nothing outside the scratch folder is read or written (the folder carries the .copy-complete
marker, so nothing is taken from the profile). Exit 0 when it holds, 1 when not, 2 for a setup error.
"""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def main():
    exe = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "build" / "NiceCrash.exe"
    if not exe.is_file():
        print("No launcher at %s: build it first" % exe, file=sys.stderr)
        return 2
    tests = ROOT / "build" / "tests"
    tests.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="resetpage_", dir=tests))
    data = work / "userdata" / "NiceCrash"
    data.mkdir(parents=True)
    (work / "build").mkdir()
    (work / "portable.txt").write_bytes(b"")
    (data / ".copy-complete").write_bytes(b"1")
    shutil.copy(exe, work / "build" / "NiceCrash.exe")
    ini = data / "settings.ini"
    ini.write_bytes(b"[display]\nvsync = 0\n[launcher]\ntheme = light\n")
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith(("NICECRASH", "RECOMPLAUNCHER"))}
    env.update(NICECRASH_UISHOT_KEY=",".join(["28"] * 9 + ["0D"]), LOCALAPPDATA=str(work / "profile"))
    r = subprocess.run([str(work / "build" / "NiceCrash.exe"), "--ui-shot", "settings:display", str(work / "shot.bmp"), "1280", "800"],
                       cwd=work / "build", env=env, capture_output=True, timeout=120, creationflags=subprocess.CREATE_NO_WINDOW)
    text = ini.read_text(encoding="utf-8", errors="replace")
    left = [k for k in ("vsync", "theme") if k in text]
    bad = []
    if r.returncode:
        bad.append("the launcher exited %d" % r.returncode)
    if "vsync" in left:
        bad.append("Reset this page was not reached (V-sync is still off): the page's rows may have changed")
    elif "theme" in left:
        bad.append("the Launcher theme row was left as it was")
    print("reset_page %s%s" % ("ok" if not bad else "FAIL", ("   WRONG: " + "; ".join(bad)) if bad else ""))
    return int(bool(bad))


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, subprocess.SubprocessError) as error:
        print(error, file=sys.stderr)
        sys.exit(2)
