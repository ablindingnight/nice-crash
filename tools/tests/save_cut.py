"""Kill-point and failed-write cases for the game's save, the settings file and the dated backup.

    python -I tools/tests/save_cut.py

Compiles tools/tests/save_cut_test.cpp with the checkout's sdk/nand.cpp, lib/settings.cpp and lib/savebackup.h (x86 and
x86_64, the project's Zig) and runs each case in a scratch folder: the child is stopped at a chosen point and killed, or
one write or flush is made to fail, then the files are checked and a second start is run on them. Synthetic saves only;
no game, no game data, nothing of the player's (the save-in-use marker is renamed for the test copy). It measures what
the files hold after a process dies or an API call fails; a power cut also needs the disk to keep its promises.
Evidence stays under build/tests. Exit 0 when every case holds, 1 for a failed case, 2 for a setup or build error.
Method: the cases of the earlier lab runs, here with assertions instead of a table to compare.
"""
import os
import shutil
import subprocess
import sys
import tempfile
import time
import uuid
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SETTINGS = "[audio]\nmaster = 25\n[other]\nkeep = old\n"


def compiler():
    zig = os.getenv("ZIG") or shutil.which("zig.exe")
    if zig:
        return Path(zig).resolve(strict=True)
    found = sorted((Path(os.environ["LOCALAPPDATA"]) / "Microsoft/WinGet/Packages").glob("zig.zig*/*/zig.exe"))
    if not found:
        raise RuntimeError("Set ZIG to the path of the project's zig.exe")
    return found[0]


class Lab:
    def __init__(self, exe, work):
        self.exe, self.work = exe, work
        self.old = self.new = None

    def launch(self, d, op, cut="", kill=False):
        env = {k: v for k, v in os.environ.items() if not k.upper().startswith(("NICECRASH", "RECOMPLAUNCHER", "CUT_"))}
        env.update(NICECRASH_NAND=str(d / "nand"), NICECRASH_SAVEBACKUP="1", NICECRASH_SETTINGS_FILE=str(d / "settings.ini"),
                   NICECRASH_HIDEWINDOW="1", LOCALAPPDATA=str(d), CUT_CASE=cut)
        (d / "scratch.only").touch()
        p = subprocess.Popen([self.exe, op], cwd=d, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                             creationflags=subprocess.CREATE_NO_WINDOW)
        if kill:
            t = time.monotonic()
            while not (d / "ready").exists() and p.poll() is None and time.monotonic() - t < 15:
                time.sleep(0.01)
            ready = (d / "ready").exists()
            if p.poll() is None:
                p.kill()
            p.wait()
            if not ready:
                raise RuntimeError("%s %s never reached its cut (exit %s)" % (op, cut, p.returncode))
        out, err = p.communicate(timeout=20)
        (d / ("%s-%s.log" % (op, cut or "normal"))).write_bytes(out + err)
        if not kill and p.returncode:
            raise RuntimeError("%s %s exited %s: %s" % (op, cut, p.returncode, (out + err).decode(errors="replace")))
        return out.decode().strip()

    def make(self, cut):
        d = self.work / cut
        d.mkdir()
        (d / "settings.ini").write_text(SETTINGS)
        nand = d / "nand"
        nand.mkdir()
        (nand / "banner.bin").write_text("O")
        (nand / "foo.bar").write_bytes(self.old)
        return d

    def kind(self, f):
        if not f.exists():
            return "-"
        b = f.read_bytes()
        return "O" if b == self.old else "N" if b == self.new else "0" if not b else "D"

    def state(self, d):
        tmp = sorted(p.name for p in (d / "nand").glob("*.nctmp"))
        return {"save": self.kind(d / "nand" / "foo.bar"), "tmp": tmp,
                "master": 10 if b"= 10" in (d / "settings.ini").read_bytes() else 25,
                "keep": b"keep = old" in (d / "settings.ini").read_bytes(),
                "inis": len(list(d.glob("settings.ini.*.tmp")))}


def main():
    zig = compiler()
    tests = ROOT / "build/tests"
    tests.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="savecut_", dir=tests))
    print("Test folder", work.relative_to(ROOT), flush=True)
    header = (ROOT / "lib/savebackup.h").read_text(encoding="utf-8")
    marker = '"NiceCrashSaveInUse"'
    if header.count(marker) != 1:
        raise RuntimeError("Check the save marker before running")
    private = work / "inc"
    private.mkdir()
    (private / "savebackup.h").write_text(header.replace(marker, '"NiceCrashTest_%s"' % uuid.uuid4().hex), encoding="utf-8")
    failures = []
    for arch in ("x86", "x86_64"):
        folder = work / arch
        folder.mkdir()
        exe = folder / "save_cut_test.exe"
        subprocess.run([zig, "c++", "-target", arch + "-windows-gnu", "-std=c++20", "-O1", "-g0", "-I", private,
                        "-I", ROOT / "lib", "-I", ROOT / "sdk", Path(__file__).with_name("save_cut_test.cpp").resolve(),
                        "-luser32", "-o", exe], cwd=folder, check=True,
                       env=dict(os.environ, ZIG_LOCAL_CACHE_DIR=str(folder / "cache")))
        lab = Lab(exe, folder)
        gen = folder / "gen"
        gen.mkdir()
        lab.launch(gen, "generate")
        lab.old, lab.new = (gen / "old").read_bytes(), (gen / "new").read_bytes()

        def case(name, op, cut, kill, expect, after=None):
            d = lab.make(name)
            msg = lab.launch(d, op, cut, kill)
            first = lab.state(d)
            lab.launch(d, "reload" if op == "settings" else "boot")
            second = lab.state(d)
            bad = [k for k, v in expect.items() if first.get(k) != v] + [
                "after:" + k for k, v in (after or expect).items() if second.get(k) != v]
            if not first["keep"] or not second["keep"]:
                bad.append("the other settings were lost")
            print("%-6s %-22s %-4s %s -> %s %s" % (arch, name, "ok" if not bad else "FAIL",
                  {k: first[k] for k in ("save", "master")}, {k: second[k] for k in ("save", "master", "tmp")}, msg), flush=True)
            if bad:
                print("       wrong: " + ", ".join(bad) + "  first=%s second=%s" % (first, second), flush=True)
                failures.append("%s/%s" % (arch, name))
            return msg

        keep_old = {"save": "O", "tmp": []}
        # The game's save: a copy is written, flushed and renamed over the save; a stop anywhere leaves a whole file.
        case("nand_half", "write", "nand_half", True, {"save": "O"}, keep_old)
        case("nand_pre", "write", "nand_pre", True, {"save": "O"}, keep_old)
        case("nand_post", "write", "nand_post", True, {"save": "N"}, {"save": "N", "tmp": []})
        # A write that fails or is short must not replace the save, and the game is told.
        msg = case("nand_short", "write", "nand_short", False, {"save": "O", "tmp": []}, keep_old)
        if "close=0" in msg or "write=%d" % len(lab.new) in msg and "close=0" in msg:
            print("       wrong: a short write was reported as a success: " + msg)
            failures.append("%s/nand_short reported" % arch)
        msg = case("nand_flush", "write", "nand_flush", False, {"save": "O", "tmp": []}, keep_old)
        if "close=0" in msg:
            print("       wrong: a refused flush was reported as a success: " + msg)
            failures.append("%s/nand_flush reported" % arch)
        # A drive that cannot flush at all still gets the save (network and virtual drives, Wine).
        case("nand_flush_unsupported", "write", "nand_flush_unsupported", False, {"save": "N", "tmp": []},
             {"save": "N", "tmp": []})
        # settings.ini: whole old or whole new, never a mix; a failed flush keeps the old file and says it is unsaved.
        case("ini_dirty", "settings", "ini_dirty", True, {"master": 25}, {"master": 25})
        case("ini_half", "settings", "ini_half", True, {"master": 25}, {"master": 25})
        case("ini_pre", "settings", "ini_pre", True, {"master": 25}, {"master": 25})
        case("ini_post", "settings", "ini_post", True, {"master": 10}, {"master": 10})
        msg = case("ini_flush", "settings", "ini_flush", False, {"master": 25}, {"master": 25})
        if "unsaved=1" not in msg:
            print("       wrong: a refused flush did not leave the setting marked unsaved: " + msg)
            failures.append("%s/ini_flush unsaved" % arch)
        # The dated backup: nothing is published from a file that did not reach the disk.
        d = lab.make("backup_flush")
        msg = lab.launch(d, "backup", "backup_flush", False)
        dated = [p for p in (d / "nand_backups").glob("2*")] if (d / "nand_backups").exists() else []
        ok = "backup=-1" in msg and not dated
        print("%-6s %-22s %-4s %s %s" % (arch, "backup_flush", "ok" if ok else "FAIL", msg, [p.name for p in dated]), flush=True)
        if not ok:
            failures.append("%s/backup_flush" % arch)
    if failures:
        print("Failed:", ", ".join(failures))
    return int(bool(failures))


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, KeyError, RuntimeError, subprocess.SubprocessError) as error:
        print(error, file=sys.stderr)
        sys.exit(2)
