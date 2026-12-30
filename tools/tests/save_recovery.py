"""Opt-in Windows restore regression test. No game, real save files or user settings.

    python -I tools/tests/save_recovery.py

Uses the checkout's sdk/nand.cpp and lib/savebackup.h. Builds x86 and x64
with the project's Zig compiler. Each case uses its own process and fresh
synthetic files. Evidence stays under build/tests. Exit 0 for all passes,
1 for a failed recovery or retention check, 2 for a setup or build error.
"""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import uuid

ROOT = Path(__file__).resolve().parents[2]
CASES = ("deep_backup", "helper", "startup", "empty_home", "occupied_home", "completed", "retry",
         "spare_failure", "full_failure", "full_success", "failed_retry", "older_active", "retry_old",
         "damaged", "running", "blocked_recovery", "occupied", "rollback", "failed_rollback", "launch",
         "locked_file", "locked_directory", "flushed", "flush_refused", "stale_replaced", "stale_lookup", "trim_good", "claimed_backup", "updater_recovers", "updater_recovers_banner", "busy_message",
         "game_check", "restore_message")


def compiler():
    zig = os.getenv("ZIG") or shutil.which("zig.exe")
    if zig:
        return Path(zig).resolve(strict=True)
    packages = Path(os.environ["LOCALAPPDATA"]) / "Microsoft/WinGet/Packages"
    found = sorted(packages.glob("zig.zig*/*/zig.exe"))
    if not found:
        raise RuntimeError("Set ZIG to the path of the project's zig.exe")
    return found[0]


def check():
    if os.name != "nt":
        raise RuntimeError("Windows directory sharing is required")
    zig = compiler()
    tests = ROOT / "build/tests"
    tests.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="recovery_", dir=tests))
    print("Test folder", work.relative_to(ROOT), flush=True)

    # The test must never lock the player's save.
    header = (ROOT / "lib/savebackup.h").read_text(encoding="utf-8")
    marker = '"NiceCrashSaveInUse"'
    if header.count(marker) != 1 or (ROOT / "sdk/savebackup.h").exists():
        raise RuntimeError("Check the save marker and include order before running")
    private = f'"NiceCrashTest_{uuid.uuid4().hex}"'
    # Only the test copy intercepts Restore's renames. All other operations,
    # including the subsequent startup recovery, use the real Windows calls.
    before, restore = header.split("inline bool Restore(")
    if restore.count("MoveFileA(") != 3:
        raise RuntimeError("Check the restore rename sequence before running")
    # Every flush goes through TestFlush too, which notes what was on the disk when it was asked.
    if before.count("namespace savebackup {") != 1 or "FlushFileBuffers(" not in before:
        raise RuntimeError("Check the flush in Put before running")
    before = before.replace("namespace savebackup {", "namespace savebackup {\nBOOL TestFlush(HANDLE);", 1)
    before = before.replace("FlushFileBuffers(", "TestFlush(")
    # And the lookups from Restore on go through TestAttr, which can fail one of them once (case stale_lookup).
    if "GetFileAttributesA(" not in restore.split("inline int BackUpClaimed(")[0]:
        raise RuntimeError("Check the restore lookups before running")
    test_header = (before.replace(marker, private) + "BOOL TestMove(const char*, const char*);\n"
                   + "DWORD TestAttr(const char*);\n"
                   + "inline bool Restore(" + restore.replace("MoveFileA(", "TestMove(").replace("GetFileAttributesA(", "TestAttr("))
    (work / "savebackup.h").write_text(test_header, encoding="utf-8")

    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("NICECRASH")}
    env.update(NICECRASH_NAND="mock", NICECRASH_SAVEBACKUP="1", NICECRASH_HIDEWINDOW="offscreen")
    failures = []
    for arch in ("x86", "x86_64"):
        folder = work / arch
        folder.mkdir()
        exe = folder / "save_recovery_test.exe"
        subprocess.run([zig, "c++", "-target", arch + "-windows-gnu", "-std=c++17", "-O2",
                        "-I", work, "-I", ROOT / "lib", ROOT / "sdk/nand.cpp",
                        Path(__file__).with_name("save_recovery_test.cpp").resolve(),
                        "-luser32", "-o", exe], cwd=folder, check=True,
                       env=dict(env, ZIG_LOCAL_CACHE_DIR=str(folder / "cache")))
        for case in CASES:
            scratch = folder / case
            scratch.mkdir()
            result = subprocess.run([exe, case], cwd=scratch, env=env, capture_output=True,
                                    text=True, timeout=20)
            output = result.stdout.strip().splitlines()
            if result.returncode not in (0, 1) or not output or output[-1] != ("PASS", "FAIL")[result.returncode]:
                raise RuntimeError(f"{arch} {case} did not complete ({result.returncode}) {result.stderr}")
            print(arch, case, output[-1], *output[:-1], flush=True)
            if result.returncode:
                failures.append(f"{arch}/{case}")
    if failures:
        print("Failed cases", ", ".join(failures))
    return int(bool(failures))


if __name__ == "__main__":
    try:
        sys.exit(check())
    except (OSError, KeyError, RuntimeError, subprocess.SubprocessError) as error:
        print(error, file=sys.stderr)
        sys.exit(2)
