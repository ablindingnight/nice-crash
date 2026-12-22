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
CASES = ("helper", "startup", "empty_home", "completed", "retry",
         "spare_failure", "full_failure", "full_success")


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

    # Isolate only the running marker. The test must never lock the player's save.
    header = (ROOT / "lib/savebackup.h").read_text(encoding="utf-8")
    marker = '"NiceCrashSaveInUse"'
    if header.count(marker) != 1 or (ROOT / "sdk/savebackup.h").exists():
        raise RuntimeError("Check the save marker and include order before running")
    private = f'"NiceCrashTest_{uuid.uuid4().hex}"'
    (work / "savebackup.h").write_text(header.replace(marker, private), encoding="utf-8")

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
