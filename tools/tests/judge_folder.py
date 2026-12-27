"""A disc image is recognised when its folder is chosen, also when the folder is deep or has non-Latin names.

    python -I -X utf8 tools/tests/judge_folder.py [--exe build\\NiceCrash.exe]

Without --exe it builds the launcher (build.sh) into build/tests. For six folders (plain, Renée Müller, 東京, and three past 260
characters) it makes a synthetic NKit-looking image (game ID ABC123, not a real game: no disc data), asks the launcher what it
makes of the image file and of its folder (`NiceCrash.exe --judge <path>`), and expects the same answer for both. Only the
launcher's judging is run: no window, no game, no real save or settings (USERPROFILE and the like point into the scratch folder).
Exit 0 when every case holds, 1 for a failed case, 2 for a setup or build error.
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
FOLDERS = ["case", "Renée Müller", "東京", "d" * 85 + "\\" + "q" * 85 + "\\" + "x" * 56, "あ" * 90,
           "ミュージック\\" + "d" * 85 + "\\" + "z" * 85 + "\\" + "x" * 53]


def ext(p):
    return Path("\\\\?\\" + str(p))


def main():
    args = sys.argv[1:]
    work = Path(tempfile.mkdtemp(prefix="judge_", dir=ROOT / "build" / "tests" if (ROOT / "build/tests").is_dir() else None))
    if args[:1] == ["--exe"]:
        exe = Path(args[1]).resolve(strict=True)
    else:
        env = dict(os.environ, NICECRASH_OUT=str(work / "bin"), ZIG_LOCAL_CACHE_DIR=str(work / "zc"))
        subprocess.run(["sh", str(ROOT / "build.sh")], check=True, env=env, stdout=subprocess.DEVNULL)
        exe = work / "bin" / "NiceCrash.exe"
    print("Test folder", work, flush=True)
    failures = []
    for i, sub in enumerate(FOLDERS):
        base = work / "cases" / str(i)
        folder = base / sub
        home = base / "home"
        home.mkdir(parents=True)
        ext(folder).mkdir(parents=True)
        image = folder / "sample.nkit.iso"
        ext(image).write_bytes(b"ABC123" + b"\0" * (512 - 6) + b"NKIT" + b"\0" * 12)
        e = {k: v for k, v in os.environ.items() if not k.startswith(("NICECRASH", "RECOMPLAUNCHER", "EXCITE_TRUCK"))}
        e.update(USERPROFILE=str(home), LOCALAPPDATA=str(home), APPDATA=str(home), TEMP=str(home), TMP=str(home),
                 NICECRASH_PORTABLE="0", NICECRASH_UPDATE_FAKE="v0.0.0", NICECRASH_MUTE="1", NICECRASH_AUDIO_MASTER="0",
                 NICECRASH_HIDEWINDOW="1")
        said = {}
        for what, path in (("image", image), ("folder", folder)):
            r = subprocess.run([str(exe), "--judge", str(path)], env=e, cwd=home, capture_output=True, timeout=30)
            txt = (r.stdout + r.stderr).decode("utf8", "replace").replace("\r", "").strip().replace(str(base), "BASE")
            said[what] = txt.replace("\n", " / ")
        ok = "ABC123" in said["image"] and "ABC123" in said["folder"]
        print("%d %-4s path=%d image: %s | folder: %s" % (i, "ok" if ok else "FAIL", len(str(folder)), said["image"][:70], said["folder"][:70]),
              flush=True)
        if not ok:
            failures.append(i)
    print("%d folders, %d failed" % (len(FOLDERS), len(failures)))
    return int(bool(failures))


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, KeyError, RuntimeError, subprocess.SubprocessError) as error:
        print(error, file=sys.stderr)
        sys.exit(2)
