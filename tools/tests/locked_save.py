"""Run after decomp preparation, or pass --decomp PATH to the pinned source archive.
Build the real reload gates and both writer state machines against the host NAND.
Run from the patched tree with --port PATH to test a different NAND revision.
"""
from pathlib import Path
import argparse
import os
import re
import shutil
import subprocess
import tempfile
import uuid

ROOT = Path(__file__).resolve().parents[2]


def extracts(port, game):
    # Pinned line ranges. The test supplies resource, allocator, dialog and chunk-owner stand-ins.
    pin = (port / "tools/gametrial/decomp_ref.txt").read_text().strip()
    assert pin == "c32b1fda346f3acf0dcd4821083633a74c19b53e"
    r = (game / "src/game/rmemcard.cpp").read_text(encoding="utf8").splitlines()
    m = (game / "src/game/mcsys.cpp").read_text(encoding="utf8").splitlines()
    fixture = (port / "tools/tests/save_cut_test.cpp").read_text(encoding="utf8")
    crc = fixture[fixture.index("static unsigned SaveCrc"):fixture.index("static std::string GameSave")]
    table = fixture[fixture.index("const unsigned chunks[7]"):fixture.index("    memcpy(&b[0x2058]")]
    parts = [crc, table.replace("chunks[7]", "testChunks[7]"),
             'u32 ComputeCrc32(const void* p, s32 n) { return SaveCrc(std::string(0x20D0, 0) + '
             'std::string((const char*)p, n), n); }',
             (game / "include/game/mcchunk.h").read_text(encoding="utf8")]
    for first, last in [(30, 48), (51, 244), (270, 270), (279, 279), (379, 427),
                        (492, 580), (590, 608)]:
        parts += [f'#line {first} "rmemcard.cpp"', *r[first-1:last]]
    parts += ['#line 15 "mcsys.cpp"', *m[14:]]
    return "\n".join(parts) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=Path, default=ROOT)
    parser.add_argument("--decomp", type=Path)
    args = parser.parse_args()
    port = args.port.resolve()
    game = args.decomp or port / "build/decomp/c32b1fda346f"
    zig = os.getenv("ZIG") or shutil.which("zig.exe")
    build = port / "build"
    build.mkdir(exist_ok=True)
    lab = Path(tempfile.mkdtemp(prefix="locked_save_", dir=build))
    print("Evidence", lab, flush=True)
    (lab / "reload.inc").write_text(extracts(port, game), encoding="utf8")
    header = (port / "lib/savebackup.h").read_text(encoding="utf8")
    marker = '"NiceCrashSaveInUse"'
    assert header.count(marker) == 1
    (lab / "savebackup.h").write_text(header.replace(marker, '"SaveTest_%s"' % uuid.uuid4().hex), encoding="utf8")
    failures = []
    nand = (port / "sdk/nand.cpp").read_text(encoding="utf8")
    state = [d for d, s in (("-DTEST_HAS_SEEN", "bool g_seen[2]"), ("-DTEST_HAS_UNREAD", "bool g_saveUnread")) if s in nand]
    for arch in ("x86", "x86_64"):
        exe = lab / (arch + ".exe")
        subprocess.run([zig, "c++", "-target", arch + "-windows-gnu", "-std=c++17", "-O1", "-g0", *state, "-I", lab,
                        "-I", port / "lib", "-I", port / "sdk", Path(__file__).with_name("locked_save_test.cpp").resolve(),
                        "-luser32", "-o", exe], cwd=lab, check=True)
        for case in ("pulse", "held", "whole", "retry", "normal", "access", "vanish", "vanishfirst", "empty", "short",
                     "shortfail", "delete", "deletefail", "deletedenied"):
            d = lab / (arch + "-" + case)
            d.mkdir()
            (d / "scratch.only").touch()
            env = {k: v for k, v in os.environ.items() if not k.upper().startswith(("NICECRASH", "RECOMPLAUNCHER"))}
            env.update(NICECRASH_NAND="nand", NICECRASH_SAVEBACKUP="1", NICECRASH_KIOSK="0",
                       USERPROFILE=str(d), LOCALAPPDATA=str(d), APPDATA=str(d), TMP=str(d), TEMP=str(d))
            p = subprocess.run([exe, case], cwd=d, env=env, capture_output=True, text=True, timeout=12)
            log = p.stderr + p.stdout
            (d / "result.log").write_text(log)
            if not (d / "before").exists():
                raise RuntimeError(f"{arch} {case} fixture failed ({p.returncode}): {log}")
            main = d / "nand/foo.bar"
            same = main.exists() and (d / "before").read_bytes() == main.read_bytes()
            clean = not list((d / "nand").glob("*.nctmp"))
            dialog = ("dialog at denial 10 (topmost=1 foreground=1):" in log
                      and "Another program is using your save file" in log and "try again" in log)
            read = "prompts=0 loaded=7 resets=0 queued=0" in log
            # The game's own lines, as typed here: the launcher reads them back to say why a run closed
            # (lib/savelog.h), so a change to the game's text must fail here.
            said = log.splitlines()
            busy = any(re.fullmatch(r"\[nand\] \S+ is in use by another program or can't be opened \(error \d+\): "
                                    r"asking to retry or cancel", x) for x in said)
            ok = p.returncode == 0 and read and clean
            if case in ("held", "whole"):
                ok = p.returncode == 1 and dialog and same and clean and "real read denial" in log
                ok = ok and busy and "[nand] cancel: closing, the save unchanged" in said and "[nand] retry" not in said
            elif case in ("pulse", "retry"):
                ok &= same and "real read denial" in log and dialog == (case == "retry")
                if case == "retry":
                    ok &= busy and "[nand] retry" in said
            elif case == "access":
                ok &= same and "denied=1" in log
            elif case in ("vanish", "vanishfirst"):  # seen, then missing at the reopen: asked, put back, loaded whole
                ok &= (same and "main save missing at the reopen" in log and "saved=1 prior_backup=0" in log
                       and log.count("dialog at denial 0 (topmost=1 foreground=1): Another program is using") == 1)
            elif case == "empty":  # no save at all: the game's create question, no box
                ok = (p.returncode == 0 and "valid=1 empty prompts=1 loaded=0 main=0 banner=0" in log
                      and "dialog" not in log)
            elif case == "short":  # a short read, then a save: the save on disk is backed up first
                ok = (p.returncode == 0 and "prompts=1" in log and clean and not same and "saved=1 prior_backup=1" in log
                      and "short=1" in log)
            elif case == "shortfail":  # the same with no backup possible: the save kept, the player told once
                ok = (p.returncode == 0 and "prompts=1" in log and clean and same and "saved=0" in log
                      and "save refused" in log and log.count("dialog at denial") == 1
                      and "(topmost=1 foreground=1): Your progress wasn't saved" in log)
            elif case == "delete":  # always backed up first; both files go
                ok = p.returncode == 0 and "deleted=1 kept=0 banner_kept=0 prior_backup=1 saved_over=0 backup_after=1" in log
            elif case == "deletefail":  # no backup possible: both files kept, and the save over them refused
                ok = (p.returncode == 0 and same and "deleted=0 kept=1 banner_kept=1 prior_backup=0 saved_over=0 backup_after=0" in log
                      and "delete refused" in log and "banner.bin kept" in log and "save refused" in log
                      and log.count("dialog at denial") == 1)
            elif case == "deletedenied":  # foo.bar's attributes denied: both files kept; a save over them backs up first
                ok = (p.returncode == 0 and "deleted=0 kept=1 banner_kept=1 prior_backup=0 saved_over=1 backup_after=1" in log
                      and "foo.bar can't be checked (error 5)" in log and "banner.bin kept" in log
                      and "dialog at denial" not in log)
            else:  # normal: a save after a whole read is written as in 0.6.5, with no backup
                ok &= (not same and "saved=1" in log and "first_payload=4e" in log and "prior_backup=0" in log)
            print(arch, case, "PASS" if ok else "FAIL", "exit", p.returncode, "same", same,
                  " ".join(log.split()), flush=True)
            if not ok:
                failures.append(arch + "/" + case)
    if failures:
        raise SystemExit("Failed: " + ", ".join(failures))


if __name__ == "__main__":
    main()
