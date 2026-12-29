"""Windows, Zig on PATH. Run python -I tools/tests/locked_settings.py in a scratch tree.
Exercise the game and launcher settings calls without a disc, game or player profile.
"""
import configparser
import os
from pathlib import Path
import re
import subprocess as sp
import tempfile

SEED = (b"# original\r\n[audio]\r\nmaster = 25\r\nmusic = 42\r\nsfx = 31\r\n"
        b"[graphics]\r\ndetected_gpu = old_gpu\r\n[future]\r\nkeep = foreign\r\n")
GPU = {"graphics.detected_gpu": "test_gpu"}
CASES = {
    "game-unlock-left": {**GPU, "audio.master": "20"},
    "launcher-unlock-left": {"audio.master": "20"},
    "launcher-locked-left": {"audio.master": "75"},
    "undo-then-left": {"audio.master": "20"},
    "pending-then-left": {"audio.master": "20", "audio.music": "19", "future.peer": "newer"},
    "unlock-default": {"audio.master": None},
    "unlock-reset": {"audio.master": None},
    "unlock-section": {"audio.master": None, "audio.music": None, "audio.sfx": None},
    "game-toggle": {**GPU, "game.menu_on_tab": "0"},     # 3a
    "exit": {}, "game-exit": GPU,                        # 3b, with and without GPU detection
    "game-left": {**GPU, "audio.master": "75"},          # 3c
    "game-return": GPU,
    "done": {}, "done-edit": {"audio.master": "15"},     # 3d
    "done-return": {},
    "held": {}, "reset": {}, "section": {}, "background": {},
    "mixed": {"audio.music": "19", "future.peer": "newer"},
    "late": {"audio.music": "19"},
    "healthy": {"audio.master": None}, "cached": {"audio.master": None},
}


def values(raw):
    ini = configparser.RawConfigParser()
    ini.read_string(raw.decode("utf8"))
    return {s + "." + k: v for s in ini.sections() for k, v in ini.items(s)}


def check(exe, name, expected):
    d = exe.parent / name
    d.mkdir()
    (d / "scratch.only").touch()
    ini = d / "synthetic.ini"
    ini.write_bytes(SEED)
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("NICECRASH_")}
    env.update(NICECRASH_SETTINGS_FILE=ini.name, LOCALAPPDATA=str(d), APPDATA=str(d),
               USERPROFILE=str(d), TMP=str(d), TEMP=str(d))
    p = sp.run([exe, name], cwd=d, env=env, capture_output=True, timeout=20)
    raw = ini.read_bytes()
    before, after = values(SEED), values(raw)
    delta = {k: after.get(k) for k in sorted(before.keys() | after.keys()) if before.get(k) != after.get(k)}
    disk = (delta == expected and b"# original" in raw and (bool(expected) or raw == SEED)
            and not list(d.glob(ini.name + ".*")))
    lines = p.stderr.decode("utf8", "replace").splitlines()
    # A failed reload of a known snapshot is distinct from a failed first load.
    kinds = [] if name == "healthy" else ["load", "save"] if name == "cached" else ["load"]
    log = len(lines) == len(kinds) and all(
        re.fullmatch(r"\[settings " + kind + r"\] open failed \(errno=\d+\)", line)
        for kind, line in zip(kinds, lines))
    print(name, "rc", p.returncode, "disk", disk, "delta", delta, "log", log, lines, flush=True)
    return disk and log and p.returncode == 0


def main():
    root = Path(__file__).resolve().parents[2]
    parent = root / "build/tests"
    parent.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(dir=parent, prefix="locked_"))
    print("Evidence", work)
    failures = []
    for arch in ("x86", "x86_64"):
        folder = work / arch
        folder.mkdir()
        exe = folder / "locked.exe"
        sp.run([os.getenv("ZIG") or "zig", "c++", "-target", arch + "-windows-gnu", "-std=c++17",
                "-O1", "-g0", "-I", root / "lib", Path(__file__).with_name("locked_settings_test.cpp").resolve(),
                root / "lib/settings.cpp", root / "lib/portconfig.cpp", "-o", exe], cwd=folder, check=True)
        print(arch)
        for name, expected in CASES.items():
            if not check(exe, name, expected):
                failures.append(arch + "/" + name)
    if failures:
        raise SystemExit("FAIL " + ", ".join(failures))
    print("PASS", len(CASES), "cases per target")


if __name__ == "__main__":
    main()
