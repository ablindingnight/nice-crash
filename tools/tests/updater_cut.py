"""The launcher's self-update against a fake release: failures and stops at chosen points, offline.

    python -I tools/tests/updater_cut.py [case ...]

Compiles tools/tests/updater_cut_test.cpp with the checkout's host/src/launcher/selfupdate.cpp and update.cpp (x86_64,
the project's Zig) and runs each case in a scratch folder holding four inert "files" of an old install, a fake release
(NICECRASH_UPDATE_TEST: a folder with the answer and the zip, no network) and a stand-in for the new launcher
(tools/tests/updater_ack.c). For each case it checks what is on the disk afterwards (O old, N new, - missing, for the
game placeholder, build_info.txt, the top starter and the inner launcher), what the updater told the player, and what the
launcher's next start (TidyUp) does. Evidence stays under build/tests.
Exit 0 when every case holds, 1 for a failed case, 2 for a setup or build error.
"""
import hashlib
import json
import os
import shutil
import stat
import subprocess
import sys
import tempfile
import time
import uuid
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
KEYS = ["build/NiceCrashGame.exe", "build/build_info.txt", "NiceCrash.exe", "build/NiceCrash.exe"]
KILLS = ("mid", "topgap", "innergap", "premarkack", "editedrow", "heldmatch")
GAP = ("editedrow", "heldmatch")  # stopped as innergap; at the next start the first file is held open (and, for editedrow, a later one replaced)
# journals cut off or damaged (no install ran: a "missingdigest" run, then this is written as update.old\files.txt)
JOURNALS = {"jempty": b"", "jpart": b"-aaaa bbbb build/Nice", "jdamaged": b"-aaaa bbbb build/Nice"}
# case: (disk after the run, disk after the next start (None: not run), text the player is told must hold)
EXPECT = {
    "ok": ("NNNN", None, "phase=7"),
    "resume": ("NNNN", None, "phase=7"),
    "brief": ("NNNN", None, "phase=7"),
    "missingdigest": ("OOOO", None, "ineligible"),
    "hash": ("OOOO", None, "phase=8"),
    "size": ("OOOO", None, "phase=8"),
    "cut": ("OOOO", None, "phase=8"),
    "cancel": ("OOOO", None, "phase=8"),
    "low": ("OOOO", None, "phase=8"),
    "diskfull": ("OOOO", None, "phase=8"),
    "readonly": ("OOOO", None, "phase=8"),
    "backupfail": ("OOOO", None, "phase=8"),
    "lock": ("OOOO", None, "phase=8"),
    "childfail": ("OOOO", None, "The new version didn't start, so the one you had is back in place."),
    "marker": ("OOOO", None, "back in place"),
    "publishfail": ("OOOO", None, "The new version didn't start, so the one you had is back in place."),
    "blockedrollback": ("O-OO", "OOOO", "Restart the PC"),
    "mid": ("N-OO", "OOOO", None),
    "topgap": ("NN-O", "OOOO", None),
    "innergap": ("NNN-", "OOOO", None),
    "premarkack": ("NNNN", "OOOO", None),
    # stopped in the gap (as innergap), then the first file can't be read for a while and a later one was put right by hand:
    # the next start must leave the hand-made file (and not roll back over it)
    "editedrow": ("NNN-", "NN?-", None),
    # the same stop, nobody has touched anything, the first file is only held for a while: nothing is decided until it is free
    "heldmatch": ("NNN-", "NNN-", None),
    # a journal cut off before anything moved is tidied away; one that is damaged while update.old holds files is kept
    "jempty": ("OOOO", "OOOO", None),
    "jpart": ("OOOO", "OOOO", None),
    "jdamaged": ("OOOO", "OOOO", None),
}
AFTER_RELEASE = {"editedrow": "NN?-", "heldmatch": "OOOO"}


def hold_open(path):
    """Opens a file with no sharing, so that nobody else can read it, until the handle is closed. Returns the closer."""
    import ctypes
    k = ctypes.windll.kernel32
    k.CreateFileW.restype = ctypes.c_void_p
    k.CreateFileW.argtypes = [ctypes.c_wchar_p, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p, ctypes.c_uint32,
                              ctypes.c_uint32, ctypes.c_void_p]
    h = k.CreateFileW(str(path), 0x80000000, 0, None, 3, 0x80, None)
    if h in (None, ctypes.c_void_p(-1).value):
        raise RuntimeError("could not hold %s" % path)
    k.CloseHandle.argtypes = [ctypes.c_void_p]
    return lambda: k.CloseHandle(h)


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
    work = Path(tempfile.mkdtemp(prefix="updcut_", dir=tests))
    print("Test folder", work.relative_to(ROOT), flush=True)
    header = (ROOT / "lib/savebackup.h").read_text(encoding="utf-8")
    marker = '"NiceCrashSaveInUse"'
    if header.count(marker) != 1:
        raise RuntimeError("Check the save marker before running")
    inc = work / "inc"
    inc.mkdir()
    (inc / "savebackup.h").write_text(header.replace(marker, '"NiceCrashTest_%s"' % uuid.uuid4().hex), encoding="utf-8")
    env = dict(os.environ, ZIG_LOCAL_CACHE_DIR=str(work / "cache"))
    helper = work / "helper.exe"
    subprocess.run([zig, "cc", "-target", "x86_64-windows-gnu", "-O1", Path(__file__).with_name("updater_ack.c"), "-o", helper],
                   check=True, cwd=work, env=env)
    exe = work / "updater_cut_test.exe"
    launcher = ROOT / "host/src/launcher"
    subprocess.run([zig, "c++", "-target", "x86_64-windows-gnu", "-std=c++20", "-O1", "-g0", "-I", inc, "-I", ROOT / "lib",
                    "-I", launcher, Path(__file__).with_name("updater_cut_test.cpp").resolve(), launcher / "update.cpp",
                    "-lwinhttp", "-lbcrypt", "-luser32", "-o", exe], check=True, cwd=work, env=env)

    ack = helper.read_bytes()

    def version(v):
        return {k: (ack if k == "build/NiceCrash.exe" else b"") + v.encode() + k.encode() for k in KEYS}

    old, new = version("old"), version("new")
    new[KEYS[0]] += b"0" * 1200000  # the updater wants a package of at least a million bytes
    asset = work / "asset.zip"
    with zipfile.ZipFile(asset, "w", zipfile.ZIP_STORED) as z:
        for k, payload in new.items():
            z.writestr("NiceCrash/" + k, payload)
    digest = hashlib.sha256(asset.read_bytes()).hexdigest()

    def state(d):
        def one(f, k):
            try:
                got = f.read_bytes()
            except PermissionError:  # held open by this test (cases GAP): it is the new file
                return "N"
            return "O" if got == old[k] else "N" if got == new[k] else "?"
        return "".join("-" if not (d / k).is_file() else one(d / k, k) for k in KEYS)

    failures = []
    cases = sys.argv[1:] or list(EXPECT)
    for key in cases:
        want_disk, want_tidy, want_text = EXPECT[key]
        d = work / key
        (d / "build").mkdir(parents=True)
        (d / "scratch.only").touch()
        for k, b in old.items():
            (d / k).write_bytes(b)
        probe = d / "build" / "qa.exe"
        shutil.copyfile(exe, probe)
        answer = d / "test"
        answer.mkdir()
        shutil.copyfile(asset, answer / "asset.zip")
        obj = {"name": "NiceCrash-1.0-windows-x64.zip", "size": asset.stat().st_size + (key == "size"),
               "digest": "sha256:" + ("0" * 64 if key == "hash" else digest),
               "browser_download_url": "https://github.com/ablindingnight/nice-crash/releases/download/v1.0/NiceCrash-1.0-windows-x64.zip"}
        if key == "missingdigest" or key in JOURNALS:
            del obj["digest"]
        (answer / "answer.txt").write_text("200\n" + json.dumps({"tag_name": "v1.0", "assets": [obj]}))
        if key in ("resume", "cut"):
            (answer / "cut.txt").write_text("20000 2" if key == "resume" else "0 9")
        if key == "readonly":
            lock = d / "update.lock"
            lock.touch()
            lock.chmod(stat.S_IREAD)
        (d / "nand").mkdir()
        (d / "nand/foo.bar").write_bytes(b"synthetic save")
        if key == "backupfail":
            (d / "nand_backups").write_bytes(b"busy")
        run_env = {k: v for k, v in os.environ.items() if not k.upper().startswith(("NICECRASH", "RECOMPLAUNCHER", "UPDATER_"))}
        run_env.update(CASE="innergap" if key in GAP else "missingdigest" if key in JOURNALS else key, NICECRASH_UPDATE_TEST=str(answer), NICECRASH_NAND=str(d / "nand"), NICECRASH_SAVEBACKUP="1",
                       NICECRASH_UPDATE_TEST_MS="150" if key == "cancel" else "2", LOCALAPPDATA=str(d))
        if key == "childfail":
            run_env["UPDATER_FAIL"] = "1"
        args = dict(cwd=d, env=run_env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, creationflags=subprocess.CREATE_NO_WINDOW)
        t = time.monotonic()
        p = subprocess.Popen([probe], **args)
        if key in KILLS:
            while not (d / "ready").exists() and p.poll() is None and time.monotonic() - t < 25:
                time.sleep(0.01)
            ready = (d / "ready").exists()
            if p.poll() is None:
                p.kill()
            p.wait()
            if not ready:
                raise RuntimeError("%s never reached its stop (exit %s)" % (key, p.returncode))
        out, err = p.communicate(timeout=40)
        if key not in KILLS and p.returncode:
            raise RuntimeError("%s: exit %s %s" % (key, p.returncode, out + err))
        disk, text = state(d), out.decode().strip()
        tidy = ""
        bad_early = ""
        if want_tidy:
            run_env["CASE"] = "recover"
            release = None
            if key in JOURNALS:
                shutil.rmtree(d / "update.old", ignore_errors=True)
                (d / "update.old").mkdir()
                (d / "update.old/files.txt").write_bytes(JOURNALS[key])
                if key == "jdamaged":
                    (d / "update.old/build").mkdir()
                    (d / "update.old/build/NiceCrashGame.exe").write_bytes(b"an old copy")
            if key in GAP:
                release = hold_open(d / KEYS[0])
                if key == "editedrow":
                    (d / KEYS[2]).write_bytes(b"put right by hand")
            r = subprocess.run([probe, "tidy"], timeout=15, **args)
            tidy = state(d)
            if release:
                if (d / "update.old/files.txt").exists() is False:
                    bad_early = "the journal went while a file was held"
                release()
                r = subprocess.run([probe, "tidy"], timeout=15, **args)
                if state(d) != AFTER_RELEASE[key]:
                    bad_early = "after the file was free %s, wanted %s" % (state(d), AFTER_RELEASE[key])
        bad = [bad_early] if bad_early else []
        if key in JOURNALS and (d / "update.old/files.txt").exists() != (key == "jdamaged"):
            bad.append("update.old\\files.txt %s" % ("kept" if key != "jdamaged" else "gone"))
        if disk != want_disk:
            bad.append("disk %s, wanted %s" % (disk, want_disk))
        if want_tidy and tidy != want_tidy:
            bad.append("after the next start %s, wanted %s" % (tidy, want_tidy))
        if want_text and want_text not in text:
            bad.append("told %r, wanted %r" % (text, want_text))
        # The marker that says "the new version works" exists only after it answered (and the rollback journal until then).
        swapped = (d / "update.old/swapped").exists()
        if swapped != (key in ("ok", "resume", "brief")):
            bad.append("update.old\\swapped %s" % ("present" if swapped else "absent"))
        if (d / "nand/foo.bar").read_bytes() != b"synthetic save":
            bad.append("the save changed")
        print("%-16s %-4s %s%s %s%s" % (key, "ok" if not bad else "FAIL", disk, "->" + tidy if tidy else "", text[:90],
              ("   WRONG: " + "; ".join(bad)) if bad else ""), flush=True)
        if bad:
            failures.append(key)
    if failures:
        print("Failed:", ", ".join(failures))
    return int(bool(failures))


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, KeyError, RuntimeError, subprocess.SubprocessError) as error:
        print(error, file=sys.stderr)
        sys.exit(2)
