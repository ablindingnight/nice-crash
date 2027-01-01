"""Trying another disc image never costs the unpacked copy the game plays from.

    python -I -X utf8 tools/tests/disc_try.py [case ...]

Compiles tools/tests/disc_try_test.cpp (x86_64, the project's Zig) with host/src/launcher/tasks.cpp, and a stand-in disc
reader (tools/tests/disc_try_dtk.c) that unpacks a made-up disc from a few lines of text, then runs each case in scratch
folders under build/tests. No disc data anywhere. The launcher keeps the copy in use in <data>\\disc\\DATA (stamp
image.txt) and a try in DATA.try (try.txt); each case checks which copy each folder holds afterwards (its tag.txt), the
stamps, and how often the reader ran.

  first            the image in use, unpacked for the first time, ends in DATA
  try-fails        a picked image that fails partway leaves DATA as it was, also once the image in use is gone
  try-back         a picked image that unpacks goes to DATA.try; going Back reads DATA again without unpacking
  try-continue     Continue with it: DATA.try becomes DATA, with no second unpack
  second-try       a second pick replaces the first try, not DATA
  changed          the image in use changed on disk: unpacked again, into DATA
  changed-fails    the same, failing partway: DATA is left as it was
  swap-cut-N       the swap cut off after step N of 3 (a crash): the next look finishes or undoes it; 4: while the old
                   copy is removed (the switch is whole: nothing put back, the rest of the old copy removed)
  swap-journal-N   swap.txt not whole (zeros, cut short, cut in its second line) before the switch moved anything:
                   left alone, nothing undone
  swap-cut-first   the first unpack's switch (no old copy: swap.txt's second line empty) cut off, then finished
  swap-cut-oldstamp the copy in use under an old-format stamp (before v0.4): a cut switch is undone back to it
  stamp-fails      the switch can't write DATA's stamp: not played from unstamped, finished at the next look
  stale-try        a try left by an earlier run is removed at the next run's first look
  try-stamp-readonly  a try's stamp (try.txt) that can't be removed: another image isn't unpacked under its name (DATA
                   kept), and the try it names is still the one it names
  try-stamp-unwritable  the new try's stamp can't be written after the unpack: not switched in under whatever try.txt
                   holds (DATA kept, the unpacked copy removed)
  room-one         room for one copy only, the image in use still there: DATA makes way for the try
  room-one-gone    the same, the image in use gone: the try is refused with what to free, DATA kept
  room-one-changed the same, the image in use changed since (and broken): unpacking it again, or a try, keeps DATA
  room-none        no room even without DATA: the old message
  full-drive       the drive fills during the unpack: said so, not "damaged"
  report           Copy report never unpacks (with the copy missing, the report doesn't run the reader)
  setup-other      --setup on an image not in use: it is switched in before dump.ini is written, which names DATA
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
    work = Path(tempfile.mkdtemp(prefix="disctry_", dir=tests))
    print("Test folder", work.relative_to(ROOT), flush=True)
    env = dict(os.environ, ZIG_LOCAL_CACHE_DIR=str(work / "cache"))
    exe, dtk = work / "disc_try_test.exe", work / "dtk.exe"
    here = Path(__file__).resolve().parent
    subprocess.run([zig, "cc", "-target", "x86_64-windows-gnu", "-O1", here / "disc_try_dtk.c", "-o", dtk], check=True, cwd=work, env=env)
    subprocess.run([zig, "c++", "-target", "x86_64-windows-gnu", "-std=c++17", "-O1", "-g0", "-I", ROOT / "lib",
                    here / "disc_try_test.cpp", ROOT / "lib/settings.cpp", ROOT / "lib/portconfig.cpp", ROOT / "lib/dumpcheck.cpp",
                    "-lole32", "-lshell32", "-lbcrypt", "-luser32", "-luuid", "-lwinhttp", "-o", exe], check=True, cwd=work, env=env)
    base_env = {k: v for k, v in os.environ.items() if not k.upper().startswith(("NICECRASH", "RECOMPLAUNCHER", "DISC_TRY"))}
    failures = []

    class Case:
        def __init__(self, tag):
            self.root = work / tag
            self.build = self.root / "build"
            (self.build / "tools/dtk").mkdir(parents=True)
            shutil.copy(exe, self.build / "t.exe")
            shutil.copy(dtk, self.build / "tools/dtk/dtk.exe")
            shutil.copy(dtk, self.build / "import.exe")  # the stand-in importer (setup)
            (self.build / "NiceCrashGame.exe").write_bytes(b"")  # a ready-made download: set-up builds nothing
            (self.root / "images").mkdir()
            self.cache = self.root / "gamedata/disc"
            self.calls = self.root / "calls.txt"
            self.free = self.root / "free.txt"
            self.a = self.image("a", "ok", "A")
            self.settings(self.a)

        def image(self, name, mode, tag):
            p = self.root / "images" / (name + ".iso")
            p.write_text("REXE01 %s %s\n" % (mode, tag))
            return p

        def settings(self, in_use):
            (self.root / "settings.ini").write_text("[launcher]\ndata_dir = %s\ndump_path = %s\ncheck_updates = 0\n"
                                                   % (self.root / "gamedata", in_use))

        def run(self, *steps, **extra):
            e = dict(base_env, DISC_TRY_TEST="1", NICECRASH_SETTINGS_FILE=str(self.root / "settings.ini"),
                     RECOMPLAUNCHER_DATA=str(self.root / "data"), LOCALAPPDATA=str(self.root), APPDATA=str(self.root),
                     USERPROFILE=str(self.root), TEMP=str(self.root), TMP=str(self.root), NICECRASH_PORTABLE="0",
                     DISC_TRY_CALLS=str(self.calls), NICECRASH_TEST_FREE=str(self.free), **extra)
            (self.root / "data").mkdir(exist_ok=True)
            p = subprocess.run([str(self.build / "t.exe")] + [str(s) for s in steps], cwd=self.build, env=e, capture_output=True,
                               timeout=120, creationflags=subprocess.CREATE_NO_WINDOW)
            return p.returncode, p.stdout.decode("utf8", "replace").strip().splitlines()

        def tag(self, folder):  # whose copy a folder holds, "-" for none, "?" for a part-filled one
            d = self.cache / folder
            if not d.is_dir():
                return "-"
            t = d / "files/tag.txt"
            return t.read_text().strip() if t.is_file() and (d / "sys/main.dol").is_file() else "?"

        def stamp(self, name):  # the image a stamp file names, by its file name
            f = self.cache / name
            return Path(f.read_text().split("|")[0]).stem if f.is_file() else "-"

        def unpacks(self):  # how many copies of sys and files the reader made so far
            return sum(1 for l in self.calls.read_text().splitlines() if l.split()[0] in ("sys", "files")) if self.calls.is_file() else 0

        def state(self):
            return "DATA=%s try=%s old=%s image.txt=%s try.txt=%s swap=%s" % (
                self.tag("DATA"), self.tag("DATA.try"), self.tag("DATA.old"), self.stamp("image.txt"), self.stamp("try.txt"),
                "yes" if (self.cache / "swap.txt").exists() else "no")

    def check(tag, ok, detail):
        print("%-16s %-4s %s" % (tag, "ok" if ok else "FAIL", detail), flush=True)
        if not ok:
            failures.append(tag)

    def working(c):  # A unpacked as the copy in use
        rc, out = c.run("refresh")
        return rc == 0 and c.tag("DATA") == "A" and c.unpacks() == 2, out

    cases = sys.argv[1:]

    def wanted(name):
        return not cases or name in cases or any(name.startswith(x.rstrip("*")) for x in cases if x.endswith("*"))

    if wanted("try-stamp-readonly"):
        import stat
        c = Case("try-stamp-readonly")
        ok, _ = working(c)
        b = c.image("b", "ok", "B")
        d = c.image("d", "ok", "D")
        rc, _ = c.run("look:%s" % b)
        st = c.cache / "try.txt"
        before = c.state()
        st.chmod(stat.S_IREAD)
        try:
            rc1, first = c.run("use:%s" % d)
            after = c.state()
            wrong = c.tag("DATA") == "D" and c.stamp("image.txt") == "b"
            rc2, second = c.run("use:%s" % b)
            check("try-stamp-readonly", ok and rc == rc1 == rc2 == 0 and "try=B" in before and
                  "found=0" in first[0] and "DATA=A " in after and not wrong and
                  "found=1" in second[0] and c.tag("DATA") == "B",
                  before + " | D " + first[0] + " " + after + " | B " + second[0] + " " + c.state())
        finally:
            if st.is_file():
                st.chmod(stat.S_IWRITE)

    if wanted("try-stamp-unwritable"):
        c = Case("try-stamp-unwritable")
        ok, _ = working(c)
        e = c.image("e", "lockstamp", "E")
        rc, out = c.run("use:%s" % e)
        check("try-stamp-unwritable", ok and rc == 0 and "found=0" in out[0] and "couldn't switch" in out[0]
              and c.state() == "DATA=A try=- old=- image.txt=a try.txt=- swap=no", c.state() + " | " + out[0][:60])

    if wanted("first"):
        c = Case("first")
        ok, out = working(c)
        check("first", ok and c.state() == "DATA=A try=- old=- image.txt=a try.txt=- swap=no" and out[0].endswith("DATA\\files why="),
              c.state() + " | " + " ".join(out))

    if wanted("try-fails"):
        c = Case("try-fails")
        ok, _ = working(c)
        b = c.image("b", "failfiles", "B")
        rc, out = c.run("look:%s" % b)
        s1 = c.state()
        c.a.unlink()  # the image in use is gone: its copy is all the game has
        rc2, out2 = c.run("refresh")
        check("try-fails", ok and rc == 0 and "found=0" in out[0] and s1 == "DATA=A try=- old=- image.txt=a try.txt=- swap=no"
              and "found=1" in out2[0] and out2[0].endswith("DATA\\files why="), s1 + " | " + out[0] + " | " + out2[0])

    if wanted("try-back"):
        c = Case("try-back")
        ok, _ = working(c)
        b = c.image("b", "ok", "B")
        rc, out = c.run("look:%s" % b, "refresh")
        check("try-back", ok and c.state() == "DATA=A try=B old=- image.txt=a try.txt=b swap=no" and c.unpacks() == 4
              and out[0].endswith("DATA.try\\files why=") and out[1].endswith("DATA\\files why="), c.state() + " | " + " | ".join(out))

    if wanted("try-continue"):
        c = Case("try-continue")
        ok, _ = working(c)
        b = c.image("b", "ok", "B")
        rc, out = c.run("look:%s" % b, "use:%s" % b, "refresh")
        check("try-continue", ok and c.state() == "DATA=B try=- old=- image.txt=b try.txt=- swap=no" and c.unpacks() == 4
              and all(l.endswith("files why=") and "found=1" in l for l in out) and out[1].endswith("DATA\\files why="),
              c.state() + " | unpacks %d | " % c.unpacks() + " | ".join(out))

    if wanted("second-try"):
        c = Case("second-try")
        ok, _ = working(c)
        b, d = c.image("b", "ok", "B"), c.image("d", "ok", "D")
        rc, out = c.run("look:%s" % b, "look:%s" % d)
        check("second-try", ok and c.state() == "DATA=A try=D old=- image.txt=a try.txt=d swap=no", c.state())

    if wanted("changed"):
        c = Case("changed")
        ok, _ = working(c)
        c.image("a", "ok", "A2")  # the same file, written again: a new stamp
        os.utime(c.a, (1700000000, 1700000000))
        rc, out = c.run("refresh")
        check("changed", ok and c.state() == "DATA=A2 try=- old=- image.txt=a try.txt=- swap=no" and "found=1" in out[0], c.state())

    if wanted("changed-fails"):
        c = Case("changed-fails")
        ok, _ = working(c)
        c.image("a", "failfiles", "A2")
        os.utime(c.a, (1700000000, 1700000000))
        rc, out = c.run("refresh")
        check("changed-fails", ok and "found=0" in out[0] and c.tag("DATA") == "A" and c.tag("DATA.try") == "-",
              c.state() + " | " + out[0])

    # The swap's three steps (tasks.cpp PromoteTry): 1 the copy in use put aside, 2 the try put in its place, 3 stamped;
    # then 4, the old copy being removed. NICECRASH_TEST_SWAP_CUT=N ends the process right after step N, as a crash or a
    # power cut would; at 4 the old copy is then part-removed by hand, as a cut in the middle of its removal leaves it.
    for n in (1, 2, 3, 4):
        name = "swap-cut-%d" % n
        if not wanted(name):
            continue
        c = Case(name)
        ok, _ = working(c)
        b = c.image("b", "ok", "B")
        c.run("look:%s" % b)
        rc, _ = c.run("use:%s" % b, NICECRASH_TEST_SWAP_CUT=str(n))
        if n == 4:
            (c.cache / "DATA.old/files/tag.txt").unlink()
        cut = c.state()
        c.settings(b)  # the choice saved before the cut (the settings file is written a moment after Continue)
        rc2, out = c.run("refresh")  # the next start: b is the image in use, so the swap is finished
        check(name, ok and rc == 9 and c.state() == "DATA=B try=- old=- image.txt=b try.txt=- swap=no" and "found=1" in out[0]
              and out[0].endswith("DATA\\files why=") and c.unpacks() == 4, "cut: " + cut + " | then: " + c.state() + " | " + out[0])
        # The same cut with the old image still in use at the next look (the choice not saved yet, or chosen again):
        # the swap is undone, not finished.
        # At 4 the switch is whole: the old image chosen again is unpacked again (the old copy is part-removed).
        if n != 3:
            c = Case(name + "-back")
            ok, _ = working(c)
            b = c.image("b", "ok", "B")
            c.run("look:%s" % b)
            c.run("use:%s" % b, NICECRASH_TEST_SWAP_CUT=str(n))
            if n == 4:
                (c.cache / "DATA.old/files/tag.txt").unlink()
            c.settings(c.a)
            rc2, out = c.run("refresh")
            check(name + "-back", ok and c.state() == "DATA=A try=- old=- image.txt=a try.txt=- swap=no" and "found=1" in out[0]
                  and c.unpacks() == (6 if n == 4 else 4), c.state() + " | unpacks %d | " % c.unpacks() + out[0])

    if wanted("room-one"):
        c = Case("room-one")
        ok, _ = working(c)
        c.free.write_text("300")  # room for one copy, not two (the figure stays put: the case runs in one go)
        b = c.image("b", "ok", "B")
        rc, out = c.run("look:%s" % b, "refresh")  # then Back: the image in use is there, so it is unpacked again
        check("room-one", ok and out[0].endswith("DATA.try\\files why=") and "found=1" in out[0] and c.tag("DATA") == "A"
              and out[1].endswith("DATA\\files why=") and c.unpacks() == 6, c.state() + " | unpacks %d | " % c.unpacks() + " | ".join(out))

    # swap.txt written but not whole when the power went (before the flush, so before anything moved), and the image in
    # use gone since: the copy in use must stay stamped, so the game can still play from it.
    journals = (("swap-journal-zeros", lambda c, b: b"\0" * 96),
                ("swap-journal-cut", lambda c, b: (str(b) + "|12").encode()),  # cut short: the size, no time
                # cut in the old stamp's path (the undo would write that over a good image.txt)
                ("swap-journal-cut-line2", lambda c, b: ((c.cache / "try.txt").read_text() + "\n" + str(c.a)[:12]).encode()))
    for name, make in journals:
        if not wanted(name):
            continue
        c = Case(name)
        ok, _ = working(c)
        b = c.image("b", "ok", "B")
        c.run("look:%s" % b)
        journal = c.cache / "swap.txt"
        text = make(c, b)
        journal.write_bytes(text)
        c.a.unlink()
        rc, out = c.run("refresh")
        check(name, ok and rc == 0 and out and out[0].endswith("DATA\\files why=") and c.unpacks() == 4
              and c.state() == "DATA=A try=- old=- image.txt=a try.txt=- swap=yes" and journal.read_bytes() == text,
              c.state() + " | unpacks %d | " % c.unpacks() + " | ".join(out))

    if wanted("swap-cut-first"):
        c = Case("swap-cut-first")
        rc, _ = c.run("refresh", NICECRASH_TEST_SWAP_CUT="2")  # DATA.try moved into DATA, not stamped yet
        cut = c.state()
        rc2, out = c.run("refresh")
        check("swap-cut-first", rc == 9 and cut == "DATA=A try=- old=- image.txt=- try.txt=a swap=yes" and out
              and out[0].endswith("DATA\\files why=") and c.unpacks() == 2
              and c.state() == "DATA=A try=- old=- image.txt=a try.txt=- swap=no", "cut: " + cut + " | then: " + c.state()
              + " | unpacks %d | " % c.unpacks() + " | ".join(out))

    if wanted("swap-cut-oldstamp"):
        c = Case("swap-cut-oldstamp")
        ok, _ = working(c)
        (c.cache / "image.txt").write_text("%s|%d|2026-12-31 20:00" % (c.a, c.a.stat().st_size))  # as v0.3 wrote it
        b = c.image("b", "ok", "B")
        c.run("look:%s" % b)
        rc, _ = c.run("use:%s" % b, NICECRASH_TEST_SWAP_CUT="2")
        c.settings(c.a)  # the old image still in use: undone
        rc2, out = c.run("refresh")
        check("swap-cut-oldstamp", ok and rc == 9 and out and out[0].endswith("DATA\\files why=") and c.unpacks() == 4
              and c.state() == "DATA=A try=- old=- image.txt=a try.txt=- swap=no", c.state() + " | unpacks %d | " % c.unpacks() + " | ".join(out))

    if wanted("stamp-fails"):
        c = Case("stamp-fails")
        ok, _ = working(c)
        b = c.image("b", "ok", "B")
        c.run("look:%s" % b)
        stamp_file = c.cache / "image.txt"
        stamp_file.unlink()
        stamp_file.mkdir()  # image.txt can't be written now
        rc, out = c.run("use:%s" % b)
        s1 = c.state()
        stamp_file.rmdir()
        c.settings(b)  # the choice saved
        b.unlink()  # and the image gone since: the copy is all the game has
        rc2, out2 = c.run("refresh")
        switch = ("Nice Crash couldn't switch to this disc because another program is using its files. Close any File "
                  "Explorer windows or programs open in the Nice Crash folder, then try again.")
        check("stamp-fails", ok and out and out[0] == "use found=0 files= why=" + switch
              and s1 == "DATA=B try=- old=A image.txt=- try.txt=b swap=yes" and out2 and out2[0].endswith("DATA\\files why=")
              and c.state() == "DATA=B try=- old=- image.txt=b try.txt=- swap=no", s1 + " | then " + c.state() + " | " + " | ".join(out + out2))

    if wanted("stale-try"):
        c = Case("stale-try")
        ok, _ = working(c)
        b = c.image("b", "ok", "B")
        c.run("look:%s" % b)
        s1 = c.state()
        rc, out = c.run("refresh")  # the next run: the try of b is left over
        check("stale-try", ok and s1 == "DATA=A try=B old=- image.txt=a try.txt=b swap=no"
              and c.state() == "DATA=A try=- old=- image.txt=a try.txt=- swap=no" and "found=1" in out[0], s1 + " | then " + c.state())

    if wanted("room-one-gone"):
        c = Case("room-one-gone")
        ok, _ = working(c)
        c.a.unlink()
        c.free.write_text("300")
        b = c.image("b", "ok", "B")
        rc, out = c.run("look:%s" % b)
        want = "There isn't room to unpack this disc and keep the one you play from. Free about 0.4 GB, then try again."
        check("room-one-gone", ok and out[0].endswith("why=" + want) and c.state() == "DATA=A try=- old=- image.txt=a try.txt=- swap=no",
              c.state() + " | " + out[0])

    if wanted("room-one-changed"):
        c = Case("room-one-changed")
        ok, _ = working(c)
        c.free.write_text("300")
        c.image("a", "failfiles", "A2")  # the image in use, changed on disk and cut short
        b = c.image("b", "ok", "B")
        rc, out = c.run("refresh", "look:%s" % b)
        line = "why=There isn't room to unpack this disc and keep the one you play from. Free about 0.4 GB, then try again."
        check("room-one-changed", ok and len(out) == 2 and all(o.endswith(line) for o in out) and c.unpacks() == 2
              and c.state() == "DATA=A try=- old=- image.txt=a try.txt=- swap=no", c.state() + " | unpacks %d | " % c.unpacks() + " | ".join(out))

    if wanted("room-none"):
        c = Case("room-none")
        c.free.write_text("100")
        rc, out = c.run("refresh")
        check("room-none", "why=Not enough free space: unpacking the disc needs about 0.7 GB on" in out[0] and c.tag("DATA") == "-"
              and c.unpacks() == 0, c.state() + " | " + out[0])

    if wanted("full-drive"):
        c = Case("full-drive")
        ok, _ = working(c)
        c.free.write_text("5000")
        d = c.image("d", "fullfiles", "D")
        rc, out = c.run("look:%s" % d)
        check("full-drive", ok and "why=Not enough free space: unpacking the disc needs about 0.7 GB on" in out[0]
              and c.state() == "DATA=A try=- old=- image.txt=a try.txt=- swap=no", c.state() + " | " + out[0])

    if wanted("setup-other"):
        c = Case("setup-other")
        ok, _ = working(c)
        b = c.image("b", "ok", "B")
        rc, out = c.run("setup:%s" % b)
        data_files = str(c.cache / "DATA" / "files")
        check("setup-other", ok and rc == 0 and out and out[0] == "setup failed= disc=%s imported=1 dump=%s" % (data_files, b)
              and c.state() == "DATA=B try=- old=- image.txt=b try.txt=- swap=no" and c.unpacks() == 4,
              c.state() + " | unpacks %d | " % c.unpacks() + " | ".join(out))

    if wanted("report"):
        c = Case("report")
        rc, out = c.run("report")
        s1, n1 = c.state(), c.unpacks()
        rc2, out2 = c.run("refresh")
        check("report", rc == 0 and out[0].startswith("report bytes=") and "(not unpacked yet" in out[0] and n1 == 0
              and s1.startswith("DATA=- try=-")
              and c.tag("DATA") == "A" and c.unpacks() == 2, "report: %s, unpacks %d | then %s" % (s1, n1, c.state()))

    print("%d failed" % len(failures))
    return int(bool(failures))


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, KeyError, RuntimeError, subprocess.SubprocessError) as error:
        print(error, file=sys.stderr)
        sys.exit(2)
