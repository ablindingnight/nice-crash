"""The first portable run takes the profile's settings and saves along; stopped part-way, the next run must finish the job.

    python -I tools/tests/portable_copy.py

Compiles tools/tests/portable_copy_test.cpp with lib/portconfig.cpp (x86_64 and x86, the project's Zig) and, in scratch folders
under build/tests, plays a profile (%LOCALAPPDATA%\\NiceCrash with settings.ini and nand\\foo.bar, banner.bin) and a portable install
(<install>\\build\\test.exe with portable.txt). Cases: a normal first run; a run stopped before the first, second and third
file copy, each followed by a second run; a save file held open by another program (the player is asked, answers Retry once it
is free: complete copy, one question; or Cancel: exit code 29, no portable folder, nothing half done); a half copy of a killed
run lying beside (removed); a portable folder that already exists (left as it is, never completed or merged). Afterwards the
portable folder must hold all three files exactly as in the profile (the last case: only what it had), nothing is left over
beside it, and the profile is untouched. Exit 0 when every case holds, 1 for a failed case, 2 for a setup or build error.
"""
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
FILES = {"settings.ini": b"[audio]\nmaster = 33\n", "nand/foo.bar": b"S" * 5000, "nand/banner.bin": b"B" * 300}
# case: stop before copy number n (0: run through)
CASES = {"normal": 0, "stop_before_1": 1, "stop_before_2": 2, "stop_before_3": 3, "held_then_free": 0, "held_cancel": 0,
         "old_partial": 0, "two_at_once": 0, "old_settings_only": 0, "old_saves_only": 0, "old_complete": 0, "has_marker": 0,
         "deleted_save": 0, "fill_cut_1": 1, "fill_cut_2": 2}
CUSTOM = b"[audio]\nmaster = 50\n"
SAVE = b"player save"
DONE = ".copy-complete"
# Portable folders made by 0.6.5 or older (no marker): what is in them before the run, and what must be in them after.
OLD = {  # case: (before, after)
    "old_settings_only": ({"settings.ini": CUSTOM}, {"settings.ini": CUSTOM, "nand/foo.bar": FILES["nand/foo.bar"],
                                                     "nand/banner.bin": FILES["nand/banner.bin"]}),
    "old_saves_only": ({"nand/foo.bar": SAVE}, {"settings.ini": FILES["settings.ini"], "nand/foo.bar": SAVE}),
    "old_complete": ({"settings.ini": CUSTOM, "nand/foo.bar": SAVE}, {"settings.ini": CUSTOM, "nand/foo.bar": SAVE}),
    "deleted_save": ({"settings.ini": CUSTOM, "nand/banner.bin": SAVE}, {"settings.ini": CUSTOM, "nand/banner.bin": SAVE}),
    "fill_cut_1": ({"settings.ini": CUSTOM}, dict(FILES, **{"settings.ini": CUSTOM})),
    "fill_cut_2": ({"settings.ini": CUSTOM}, dict(FILES, **{"settings.ini": CUSTOM})),
}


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
    work = Path(tempfile.mkdtemp(prefix="portcopy_", dir=tests))
    print("Test folder", work.relative_to(ROOT), flush=True)
    env = dict(os.environ, ZIG_LOCAL_CACHE_DIR=str(work / "cache"))
    failures = []
    for arch in ("x86_64", "x86"):
        exe = work / ("t_%s.exe" % arch)
        subprocess.run([zig, "c++", "-target", arch + "-windows-gnu", "-std=c++17", "-O1", "-g0", "-I", ROOT / "lib",
                        Path(__file__).with_name("portable_copy_test.cpp").resolve(), "-o", exe], check=True, cwd=work, env=env)
        for case, stop in CASES.items():
            base = work / arch / case
            install, profile = base / "install", base / "profile"
            (install / "build").mkdir(parents=True)
            (install / "portable.txt").write_bytes(b"")
            (install / "scratch.only").write_bytes(b"")
            for rel, data in FILES.items():
                f = profile / "NiceCrash" / rel
                f.parent.mkdir(parents=True, exist_ok=True)
                f.write_bytes(data)
            test = install / "build" / "test.exe"
            shutil.copy(exe, test)
            e = {k: v for k, v in os.environ.items() if not k.upper().startswith(("NICECRASH", "RECOMPLAUNCHER"))}
            e.update(LOCALAPPDATA=str(profile), USERPROFILE=str(base), APPDATA=str(base), TEMP=str(base), TMP=str(base))
            bad = []
            if stop and not case.startswith("fill_cut"):
                p = subprocess.Popen([str(test)], cwd=install / "build", env=dict(e, STOP_AT=str(stop)), stdout=subprocess.PIPE,
                                     creationflags=subprocess.CREATE_NO_WINDOW)
                t = time.monotonic()
                while not (install / "build/ready").exists() and p.poll() is None and time.monotonic() - t < 20:
                    time.sleep(0.01)
                if not (install / "build/ready").exists():
                    raise RuntimeError("%s %s never reached its stop" % (arch, case))
                p.kill()
                p.wait()
            data = install / "userdata" / "NiceCrash"
            want_files = dict(FILES)
            want_dialogs, want_exit, want_done = 0, 0, True
            if case.startswith("held_"):
                e["HOLD"] = str(profile / "NiceCrash/nand/foo.bar")
                want_dialogs = 1
                if case == "held_cancel":
                    e["DIALOG"] = "cancel"
                    want_exit = 29  # ERROR_WRITE_FAULT
            if case == "old_partial":
                part = install / "userdata" / "NiceCrash.migrating-1-1"
                (part / "nand").mkdir(parents=True)
                (part / "settings.ini").write_bytes(b"old half copy")
            if case in OLD or case == "has_marker":
                before, want_files = OLD[case] if case in OLD else ({DONE: b"1"}, {})
                for rel, payload in before.items():
                    (data / rel).parent.mkdir(parents=True, exist_ok=True)
                    (data / rel).write_bytes(payload)
                if case in OLD:
                    want_files = dict(want_files)
            if case.startswith("fill_cut"):
                # the fill is stopped part-way: what is there must still be usable, and the next start finishes it
                p = subprocess.Popen([str(test)], cwd=install / "build", env=dict(e, STOP_AT=str(stop)), stdout=subprocess.PIPE,
                                     creationflags=subprocess.CREATE_NO_WINDOW)
                t = time.monotonic()
                while not (install / "build/ready").exists() and p.poll() is None and time.monotonic() - t < 20:
                    time.sleep(0.01)
                if not (install / "build/ready").exists():
                    raise RuntimeError("%s %s never reached its stop" % (arch, case))
                p.kill()
                p.wait()
                if (data / "settings.ini").read_bytes() != CUSTOM or (data / "nand").exists() or (data / DONE).exists():
                    bad.append("after the stop the folder is not as it was")
            if case == "two_at_once":  # the launcher and the game, started together
                others = [subprocess.Popen([str(test)], cwd=install / "build", env=e, stdout=subprocess.PIPE,
                                           creationflags=subprocess.CREATE_NO_WINDOW) for _ in range(3)]
                for o in others:
                    o.wait(timeout=60)
                    if o.returncode:
                        bad.append("one of them exited %s" % o.returncode)
            r = subprocess.run([str(test)], cwd=install / "build", env=e, capture_output=True, timeout=60,
                               creationflags=subprocess.CREATE_NO_WINDOW)
            if r.returncode != want_exit:
                bad.append("exit %s, wanted %s" % (r.returncode, want_exit))
            if want_exit == 0 and "dialogs=%d" % want_dialogs not in r.stdout.decode():
                bad.append("asked %s, wanted %d question(s)" % (r.stdout.decode().strip().rsplit("dialogs=", 1)[-1], want_dialogs))
            # The step that failed is logged once, and only when there is a folder to hold the log.
            said = [x for x in r.stderr.decode(errors="replace").splitlines() if x.startswith("[portable copy]")]
            want_said = ["[portable copy] copy failed (win32=32)"] if case == "held_then_free" else []
            if said != want_said:
                bad.append("log lines %s, wanted %s" % (said, want_said))
            if case == "held_cancel":
                if data.exists():
                    bad.append("a portable folder was made")
                want_files, want_done = {}, False
            for rel, want in want_files.items():
                got = data / rel
                if not got.is_file() or got.read_bytes() != want:
                    bad.append("%s missing or different" % rel)
            if data.exists():
                present = sorted(str(x.relative_to(data)).replace("\\", "/") for x in data.rglob("*") if x.is_file())
                if case == "has_marker":
                    want_done = True
                    if present != [DONE]:
                        bad.append("a folder with the marker was touched: %s" % present)
                elif want_files and present != sorted(list(want_files) + [DONE]):
                    bad.append("files in the folder: %s" % present)
                if (data / DONE).exists() != want_done:
                    bad.append("marker %s" % ("missing" if want_done else "present"))
            extra = sorted(x.name for x in (install / "userdata").iterdir() if x.name != "NiceCrash")
            if extra:
                bad.append("left beside it: %s" % ", ".join(extra))
            for rel, want in FILES.items():
                if (profile / "NiceCrash" / rel).read_bytes() != want:
                    bad.append("profile %s changed" % rel)
            print("%-7s %-14s %-4s%s" % (arch, case, "ok" if not bad else "FAIL", ("   WRONG: " + "; ".join(bad)) if bad else ""),
                  flush=True)
            if bad:
                failures.append(arch + " " + case)
    print("%d failed" % len(failures))
    return int(bool(failures))


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, KeyError, RuntimeError, subprocess.SubprocessError) as error:
        print(error, file=sys.stderr)
        sys.exit(2)
