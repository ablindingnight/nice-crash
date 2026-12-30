"""The first portable run takes the profile's settings and saves along; stopped part-way, the next run must finish the job.

    python -I tools/tests/portable_copy.py

Compiles tools/tests/portable_copy_test.cpp with lib/portconfig.cpp (x86_64 and x86, the project's Zig) and, in scratch folders
under build/tests, plays a profile (%LOCALAPPDATA%\\NiceCrash with settings.ini and nand\\foo.bar, banner.bin) and a portable install
(<install>\\build\\test.exe with portable.txt). Cases: a normal first run; a run stopped before the first, second and third
file copy, each followed by a second run; a save file held open by another program (the player is asked, answers Retry once it
is free: complete copy, one question; or Cancel: exit code 29, no portable folder, nothing half done); a half copy of a killed
run lying beside (removed); a portable folder that already exists (left as it is, never completed or merged). Afterwards the
portable folder must hold all three files exactly as in the profile (the last case: only what it had), nothing is left over
beside it, and the profile is untouched. Then the cases where an older folder must not be harmed or left half filled: a
save folder that is there is never filled, not even an empty one (the player's saves and the profile's are never mixed);
a listing of the profile's saves that fails once; another program's save appearing while the fill runs; a profile
file held open (asked, Retry); the mutex wait timing out; a restore that was cut off (its save in nand_replaced is left
for the game to put back); the player's own folder named like a half copy; and an install folder with an accented letter
under a Windows code page that is not UTF-8 (skipped, and said so, where the code page can't show it).

Where nobody could answer the question (a kiosk run, a hidden one, a mode without a window): no box, one log line, exit
code 1, nothing half done, in a first copy and in a fill. A drive that can't flush: the first copy is made all the same;
a marker that can't be written for another reason leaves nothing beside the folder. A folder that can take no new
file: an older folder with nothing missing starts without the marker, with one log line and one try in the run (also
as 0.6.6 leaves one before an update, as a game launcher's data folder, and with a real "no new files" permission on
the folder, skipped where the drive has no permissions); one that needed a fill is filled and starts too. A folder
left by a finished restore beside the save folder doesn't keep the marker away. A game launcher's data folder
(RECOMPLAUNCHER_DATA) gets the first copy like a portable one. A save folder that can't be looked at once is tried again.

A lookup that fails is never taken for "not there": the profile's saves or settings (they are brought at the next
try, not left behind for good), a save waiting to be put back (the profile's saves don't get in first), and the marker
(a folder that has it is not filled again, so saves deleted on purpose stay deleted). A copy that gets no mutex waits
and tries again instead of filling an older folder unguarded. The same for portable.txt itself: looked at again, not
taken for an install that keeps its files in the profile. If it stays unreadable, the run goes on in the profile as
before and says so once, also through the launcher's log, which asks for the folder itself (that once hung).

A profile whose last restore was cut off has its save in nand_replaced and no save folder: the first copy brings that
folder along as it is, and the game puts it back at its start, as it would have in the profile.

Who gets no box: Batocera's own signs under Wine (a .pc folder), not a portable install under Wine by itself (a Steam
Deck's desktop has a keyboard: asked, Cancel); the launcher's modes without a window (--prepare) and --play under
Wine (a Deck's Gaming Mode), not its file viewer and not --play on Windows (asked). Where there is no box, the reason is also left in <userdata>\\nicecrash_start_log.txt, with the time.

Exit 0 when every case holds, 1 for a failed case, 2 for a setup or build error.
"""
import ctypes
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
         "deleted_save": 0, "fill_cut_1": 1, "fill_cut_2": 2, "enum_dest": 0, "enum_src": 0, "peer": 0, "lock_ini": 0,
         "lock_save": 0, "timeout": 0, "restore": 0, "older_copy": 0, "accent": 0, "empty_nand": 0, "kiosk_held": 0,
         "hidden_held": 0, "headless_held": 0, "kiosk_fill": 0, "no_flush": 0, "flush_denied": 0, "marker_fail": 0,
         "marker_fill": 0, "from_066": 0, "acl_deny": 0, "restore_done": 0, "quiver": 0, "quiver_marker": 0,
         "src_save_denied": 0, "src_ini_denied": 0, "replaced_denied": 0, "marker_denied": 0, "no_mutex": 0,
         "batocera_held": 0, "deck_held": 0, "viewer_held": 0, "deck_play_held": 0, "play_held": 0,
         "root_denied": 0, "src_restore_cut": 0, "root_stays_denied": 0}
NO_BOX = "closing (no box in a hidden, kiosk or windowless run)"
# First copies that must end with no portable folder: (environment, a profile save is held, exit code, log line).
NO_FOLDER = {
    "held_cancel": ({"DIALOG": "cancel"}, True, 29, None),  # 29: ERROR_WRITE_FAULT, the player's Cancel
    "root_stays_denied": ({"ATTR_FAIL": "\\portable.txt", "ATTR_TIMES": "99", "SINK": "1"}, False, 0, None),
    "kiosk_held": ({"NICECRASH_KIOSK": "1", "NO_DIALOG": "1"}, True, 1, "copy failed (win32=32): " + NO_BOX),
    "hidden_held": ({"NICECRASH_HIDEWINDOW": "1", "NO_DIALOG": "1"}, True, 1, "copy failed (win32=32): " + NO_BOX),
    "headless_held": ({"MODE": "--prepare", "NO_DIALOG": "1"}, True, 1, "copy failed (win32=32): " + NO_BOX),
    "batocera_held": ({"FAKE_WINE": "1", "NO_DIALOG": "1"}, True, 1, "copy failed (win32=32): " + NO_BOX),  # a .pc folder
    "deck_held": ({"FAKE_WINE": "1", "DIALOG": "cancel"}, True, 29, None),  # portable.txt under Wine: asked
    "viewer_held": ({"MODE": "--viewer", "DIALOG": "cancel"}, True, 29, None),  # the viewer has a window: asked
    # the launcher started with --play: under Wine nobody may be there (portable.txt, as the Steam Deck guide has it)
    "deck_play_held": ({"FAKE_WINE": "1", "MODE": "--play", "NO_DIALOG": "1"}, True, 1, "copy failed (win32=32): " + NO_BOX),
    "play_held": ({"MODE": "--play", "DIALOG": "cancel"}, True, 29, None),  # on Windows: asked
    "flush_denied": ({"FLUSH_FAIL": "5", "DIALOG": "cancel"}, False, 29, None),  # the marker's own leftovers must go too
}
# A game launcher's data folder instead of <install>\userdata.
QUIVER = ("quiver", "quiver_marker")
CUSTOM = b"[audio]\nmaster = 50\n"
SAVE = b"player save"
DONE = ".copy-complete"
START_LOG = "nicecrash_start_log.txt"  # beside the folder: why a start with no box closed
COMPLETE = {"settings.ini": CUSTOM, "nand/foo.bar": SAVE}  # an older folder with nothing missing
# A portable folder as 0.6.6 leaves it, which the first start after an update meets.
AS_066 = {"settings.ini": CUSTOM, "nand/foo.bar": SAVE, "nand/banner.bin": b"own banner", "dump.ini": b"[dump]\n",
          "sets.tsv": b"sets\n", "logs/launcher.log": b"log\n", "nand_backups/2026-12-01_10-00-00/foo.bar": SAVE}
# Portable folders made by 0.6.5 or older (no marker): what is in them before the run, and what must be in them after.
OLD = {  # case: (before, after)
    "old_settings_only": ({"settings.ini": CUSTOM}, {"settings.ini": CUSTOM, "nand/foo.bar": FILES["nand/foo.bar"],
                                                     "nand/banner.bin": FILES["nand/banner.bin"]}),
    "old_saves_only": ({"nand/foo.bar": SAVE}, {"settings.ini": FILES["settings.ini"], "nand/foo.bar": SAVE}),
    "old_complete": ({"settings.ini": CUSTOM, "nand/foo.bar": SAVE}, {"settings.ini": CUSTOM, "nand/foo.bar": SAVE}),
    "deleted_save": ({"settings.ini": CUSTOM, "nand/banner.bin": SAVE}, {"settings.ini": CUSTOM, "nand/banner.bin": SAVE}),
    "fill_cut_1": ({"settings.ini": CUSTOM}, dict(FILES, **{"settings.ini": CUSTOM})),
    "fill_cut_2": ({"settings.ini": CUSTOM}, dict(FILES, **{"settings.ini": CUSTOM})),
    "enum_dest": ({"settings.ini": CUSTOM, "nand/foo.bar": SAVE, "nand/banner.bin": b"own banner"},
                  {"settings.ini": CUSTOM, "nand/foo.bar": SAVE, "nand/banner.bin": b"own banner"}),
    "enum_src": ({"settings.ini": CUSTOM}, dict(FILES, **{"settings.ini": CUSTOM})),
    "peer": ({"settings.ini": CUSTOM}, {"settings.ini": CUSTOM, "nand/foo.bar": b"peer save", "nand/banner.bin": b"peer banner"}),
    "lock_ini": ({"nand/foo.bar": SAVE}, {"settings.ini": FILES["settings.ini"], "nand/foo.bar": SAVE}),
    "lock_save": ({"settings.ini": CUSTOM}, dict(FILES, **{"settings.ini": CUSTOM})),
    "timeout": ({"settings.ini": CUSTOM}, dict(FILES, **{"settings.ini": CUSTOM})),
    "empty_nand": ({"settings.ini": CUSTOM}, {"settings.ini": CUSTOM}),  # and an empty nand folder, made below
    "restore": ({"settings.ini": CUSTOM, "nand_replaced/foo.bar": SAVE, "nand_replaced/banner.bin": b"own banner"},
                {"settings.ini": CUSTOM, "nand_replaced/foo.bar": SAVE, "nand_replaced/banner.bin": b"own banner"}),
    "kiosk_fill": ({"nand/foo.bar": SAVE}, {"nand/foo.bar": SAVE}),
    "marker_fail": (COMPLETE, COMPLETE),
    "marker_fill": ({"settings.ini": CUSTOM}, dict(FILES, **{"settings.ini": CUSTOM})),
    "from_066": (AS_066, AS_066),
    "acl_deny": (COMPLETE, COMPLETE),
    "quiver_marker": (COMPLETE, COMPLETE),
    "src_save_denied": ({"settings.ini": CUSTOM}, dict(FILES, **{"settings.ini": CUSTOM})),
    "src_ini_denied": ({"nand/foo.bar": SAVE}, {"settings.ini": FILES["settings.ini"], "nand/foo.bar": SAVE}),
    "replaced_denied": ({"settings.ini": CUSTOM, "nand_replaced/foo.bar": SAVE, "nand_replaced/banner.bin": b"own banner"},
                        {"settings.ini": CUSTOM, "nand_replaced/foo.bar": SAVE, "nand_replaced/banner.bin": b"own banner"}),
    "no_mutex": ({"settings.ini": CUSTOM}, dict(FILES, **{"settings.ini": CUSTOM})),
    "restore_done": (dict(COMPLETE, **{"nand_replaced/foo.bar": b"older save"}),
                     dict(COMPLETE, **{"nand_replaced/foo.bar": b"older save"})),
}
# What each of those cases is made to meet, how often the player is asked, and the one log line it leaves.
MEET = {  # case: (environment, questions, log line)
    # The portable saves are never listed, so no listing can fail there: its save folder can't be looked at once
    # instead, and must not be taken for missing.
    "enum_dest": ({"ATTR_FAIL": "userdata\\NiceCrash\\nand"}, 0, "save lookup failed (win32=5)"),
    "enum_src": ({"ENUM_FAIL": "profile\\NiceCrash\\nand\\*"}, 0, "enumerate failed (win32=5)"),
    "peer": ({"PEER_AT": "1"}, 0, "save move failed (win32=183)"),
    "lock_ini": ({"HOLD": "settings.ini"}, 1, "settings fill failed (win32=32)"),
    "lock_save": ({"HOLD": "nand/foo.bar"}, 1, "copy failed (win32=32)"),
    "timeout": ({"MUTEX_TIMEOUT": "1"}, 0, "wait failed (win32=258)"),
    "kiosk_fill": ({"HOLD": "settings.ini", "NICECRASH_KIOSK": "1", "NO_DIALOG": "1"}, 0, "settings fill failed (win32=32): " + NO_BOX),
    "no_flush": ({"FLUSH_FAIL": "1", "DIALOG": "cancel"}, 0, None),
    # DIALOG=cancel: code that still asks here ends with exit 29 instead of asking for ever
    "marker_fail": ({"MARKER_FAIL": "1", "DIALOG": "cancel", "TWICE": "1"}, 0, "marker failed (win32=5)"),
    "marker_fill": ({"MARKER_FAIL": "1", "DIALOG": "cancel"}, 0, "marker failed (win32=5)"),
    "from_066": ({"MARKER_FAIL": "1", "DIALOG": "cancel"}, 0, "marker failed (win32=5)"),
    "acl_deny": ({"DIALOG": "cancel"}, 0, "marker failed (win32=5)"),
    "quiver_marker": ({"MARKER_FAIL": "1", "DIALOG": "cancel"}, 0, "marker failed (win32=5)"),
    # One lookup fails once (the marker's twice: it is looked at before and after the wait); the next try sees it.
    "src_save_denied": ({"ATTR_FAIL": "profile\\NiceCrash\\nand"}, 0, "profile lookup failed (win32=5)"),
    "src_ini_denied": ({"ATTR_FAIL": "profile\\NiceCrash\\settings.ini"}, 0, "profile lookup failed (win32=5)"),
    "replaced_denied": ({"ATTR_FAIL": "userdata\\NiceCrash\\nand_replaced"}, 0, "restore lookup failed (win32=5)"),
    "marker_denied": ({"ATTR_FAIL": DONE, "ATTR_TIMES": "2"}, 0, "marker lookup failed (win32=5)"),
    "no_mutex": ({"MUTEX_FAIL": "1"}, 0, "wait failed (win32=5)"),
    # portable.txt can't be looked at once: a normal first copy all the same, and nothing to say
    "root_denied": ({"ATTR_FAIL": "\\portable.txt"}, 0, None),
}
# Cases that end with another exit code, or without the marker, or must print something more.
EXIT = {"kiosk_fill": 1}
NO_MARKER = ("restore", "kiosk_fill", "marker_fail", "marker_fill", "from_066", "acl_deny", "quiver_marker", "replaced_denied")
MARKED = ("has_marker", "marker_denied")  # a folder with the marker and nothing else: saves deleted on purpose
PRINTS = {"marker_fail": "markers=1"}  # one try in the run, though the folder was asked for twice


def deny_new_files(folder, on):
    """A real "no new files here" permission for everyone on a scratch folder, or its removal. True: it holds."""
    args = ["/deny", "*S-1-1-0:(WD)"] if on else ["/remove:d", "*S-1-1-0"]
    r = subprocess.run(["icacls", str(folder)] + args, capture_output=True, creationflags=subprocess.CREATE_NO_WINDOW)
    if r.returncode or not on:
        return r.returncode == 0
    try:
        (folder / "probe.tmp").write_bytes(b"")
    except OSError:
        return True
    (folder / "probe.tmp").unlink()
    return False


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
            if case == "batocera_held":
                install = base / "nice.pc"  # Batocera's name for a Windows game's folder
            if case == "accent":
                page = ctypes.windll.kernel32.GetACP()
                try:
                    plain = page != 65001 and len("\u00e9".encode("cp%d" % page)) == 1
                except (LookupError, UnicodeError):
                    plain = False
                if not plain:
                    print("%-7s %-14s skipped: Windows' code page here is %d" % (arch, case, page), flush=True)
                    continue
                install = base / "caf\u00e9"
            (install / "build").mkdir(parents=True)
            if case not in QUIVER and case != "batocera_held":
                (install / "portable.txt").write_bytes(b"")
            holder = base / "recompdata" if case in QUIVER else install / "userdata"
            (install / "scratch.only").write_bytes(b"")
            for rel, data in FILES.items():
                f = profile / "NiceCrash" / rel
                f.parent.mkdir(parents=True, exist_ok=True)
                f.write_bytes(data)
            profile_files = dict(FILES)
            if case == "src_restore_cut":  # the profile's last restore was cut off between its two renames
                (profile / "NiceCrash/nand").rename(profile / "NiceCrash/nand_replaced")
                profile_files = {k.replace("nand/", "nand_replaced/"): v for k, v in FILES.items()}
            test = install / "build" / "test.exe"
            shutil.copy(exe, test)
            e = {k: v for k, v in os.environ.items() if not k.upper().startswith(("NICECRASH", "RECOMPLAUNCHER"))}
            e.update(LOCALAPPDATA=str(profile), USERPROFILE=str(base), APPDATA=str(base), TEMP=str(base), TMP=str(base))
            if case in QUIVER:
                e["RECOMPLAUNCHER_DATA"] = str(holder)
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
            data = holder / "NiceCrash"
            want_files = dict(profile_files)
            want_dialogs, want_exit, want_done = 0, 0, True
            want_said = ["[portable copy] copy failed (win32=32)"] if case == "held_then_free" else []
            if case == "held_then_free":
                e["HOLD"] = str(profile / "NiceCrash/nand/foo.bar")
                want_dialogs = 1
            if case in NO_FOLDER:
                more, hold, want_exit, line = NO_FOLDER[case]
                e.update(more)
                if hold:
                    e["HOLD"] = str(profile / "NiceCrash/nand/foo.bar")
                want_said = ["[portable copy] " + line] if line else []
            keep_beside = []
            if case in MEET:
                more, want_dialogs, line = MEET[case]
                more = dict(more)
                if "HOLD" in more:
                    more["HOLD"] = str(profile / "NiceCrash" / more["HOLD"])
                if "PEER_AT" in more:
                    more["PEER_DIR"] = str(data / "nand")
                e.update(more)
                want_said = ["[portable copy] " + line] if line else []
            if case == "older_copy":  # the player's own folder, named like a half copy: not ours to remove
                own = holder / "NiceCrash.migrating-backup"
                (own / "nand").mkdir(parents=True)
                (own / "nand" / "foo.bar").write_bytes(SAVE)
                keep_beside = [own.name]
            if case in NO_MARKER:
                want_done = False
            want_exit = EXIT.get(case, want_exit)
            if case == "old_partial":
                part = holder / "NiceCrash.migrating-1-1"
                (part / "nand").mkdir(parents=True)
                (part / "settings.ini").write_bytes(b"old half copy")
            if case in OLD or case in MARKED:
                before, want_files = OLD[case] if case in OLD else ({DONE: b"1"}, {})
                for rel, payload in before.items():
                    (data / rel).parent.mkdir(parents=True, exist_ok=True)
                    (data / rel).write_bytes(payload)
                if case in OLD:
                    want_files = dict(want_files)
                if case == "empty_nand":  # the player deleted every save, or an old copy stopped right after making it
                    (data / "nand").mkdir()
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
            if case == "acl_deny" and not deny_new_files(data, True):
                deny_new_files(data, False)
                print("%-7s %-14s skipped: this drive doesn't hold a 'no new files' permission" % (arch, case), flush=True)
                continue
            try:
                r = subprocess.run([str(test)], cwd=install / "build", env=e, capture_output=True, timeout=60,
                                   creationflags=subprocess.CREATE_NO_WINDOW)
            except subprocess.TimeoutExpired:
                print("%-7s %-14s FAIL   WRONG: still running after 60 s" % (arch, case), flush=True)
                failures.append(arch + " " + case)
                if case == "acl_deny":
                    deny_new_files(data, False)
                continue
            if case == "acl_deny":
                deny_new_files(data, False)
            if case == "root_stays_denied":  # the profile as before, and said once
                told = r.stderr.decode(errors="replace").count("[portable] portable.txt lookup failed (win32=5)")
                if told != 1 or "profile\\NiceCrash copies=0" not in r.stdout.decode(errors="replace"):
                    bad.append("said %d time(s), printed %s" % (told, r.stdout.decode(errors="replace").strip()[-60:]))
            if r.returncode != want_exit:
                bad.append("exit %s, wanted %s" % (r.returncode, want_exit))
            if want_exit == 0 and "dialogs=%d" % want_dialogs not in r.stdout.decode(errors="replace"):
                bad.append("asked %s, wanted %d question(s)" % (r.stdout.decode(errors="replace").strip().rsplit("dialogs=", 1)[-1], want_dialogs))
            # The step that failed is logged once, and only when there is a folder to hold the log.
            said = [x for x in r.stderr.decode(errors="replace").splitlines() if x.startswith("[portable copy]")]
            if said != want_said:
                bad.append("log lines %s, wanted %s" % (said, want_said))
            if case in PRINTS and PRINTS[case] not in r.stdout.decode(errors="replace"):
                bad.append("printed %s, wanted %s" % (r.stdout.decode(errors="replace").strip()[-40:], PRINTS[case]))
            if case in NO_FOLDER:
                if data.exists():
                    bad.append("a portable folder was made")
                want_files, want_done = {}, False
            for rel, want in want_files.items():
                got = data / rel
                if not got.is_file() or got.read_bytes() != want:
                    bad.append("%s missing or different" % rel)
            if data.exists():
                present = sorted(str(x.relative_to(data)).replace("\\", "/") for x in data.rglob("*") if x.is_file())
                if case in MARKED:
                    want_done = True
                    if present != [DONE]:
                        bad.append("a folder with the marker was touched: %s" % present)
                elif want_files and present != sorted(list(want_files) + ([DONE] if want_done else [])):
                    bad.append("files in the folder: %s" % present)
                if (data / DONE).exists() != want_done:
                    bad.append("marker %s" % ("missing" if want_done else "present"))
            if not holder.is_dir() and case != "root_stays_denied":
                bad.append("no portable folder was made")
            extra = sorted(x.name for x in holder.iterdir() if x.name != "NiceCrash") if holder.is_dir() else []
            if case == "older_copy" and (not (own / "nand" / "foo.bar").is_file() or (own / "nand" / "foo.bar").read_bytes() != SAVE):
                bad.append("the player's own folder beside it was removed or changed")
            if case == "empty_nand" and (not (data / "nand").is_dir() or any((data / "nand").iterdir())):
                bad.append("the empty save folder was filled or removed")
            if case == "accent" and "userdata" not in r.stdout.decode(errors="replace"):
                bad.append("not taken for a portable copy: %s" % r.stdout.decode(errors="replace").strip()[:80])
            closed = [x for x in want_said if x.endswith(NO_BOX)]
            if closed:  # the reason is left where a player can find it, with the time before it
                note = (holder / START_LOG).read_bytes().decode(errors="replace") if (holder / START_LOG).is_file() else ""
                if not (note.endswith(closed[0] + "\r\n") and note[:2] == "20" and note.count("\n") == 1):
                    bad.append("%s: %r" % (START_LOG, note[:120]))
                keep_beside = keep_beside + [START_LOG]
            extra = [x for x in extra if x not in keep_beside]
            if extra:
                bad.append("left beside it: %s" % ", ".join(extra))
            for rel, want in profile_files.items():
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
