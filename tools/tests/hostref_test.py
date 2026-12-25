"""Offline Windows test of the 64-bit file slots: the HostRef table (runtime/wiimem.cpp) and GameOrExeRef
(shim/include/port_fileslot.h) in a NICECRASH_GAMEADDR_CHECK build. No game or user files.

    python -I tools/tests/hostref_test.py

Builds x86 and x64 with the project's Zig compiler, mapping game memory as the game does. Cases: reuse (a full table
gives entries whose slots were overwritten to new slots; live slots keep theirs), full (every slot still marked: the
game stops with "host pointer table full"), stale (a value copied back into a slot whose entry went elsewhere stops
the game); exe_label (a key label slot takes the DOL's string, then the exe's), heap_label (a pointer in neither
stops), game_ref_exe (the plain GameRef slot 0.6.0 had stops at the exe's string: what a check build hit at name
entry). Exit 0 for all passes, 1 for a failure, 2 for a setup or build error.
"""
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from save_recovery import compiler  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]


def as_the_game(exe):
    """Linked as the game is (tools/gametrial/link.py, link64.py), which the Zig driver can't say: the whole 4 GiB for
    the 32-bit exe (/LARGEADDRESSAWARE: game memory sits above 2 GiB), and the image at its fixed base, 0x400000
    (/DYNAMICBASE:NO). Set both in the PE header."""
    b = bytearray(exe.read_bytes())
    pe = int.from_bytes(b[0x3C:0x40], "little")
    if b[pe:pe + 4] != b"PE\0\0":
        raise RuntimeError("not a PE file")
    b[pe + 22] |= 0x20  # IMAGE_FILE_LARGE_ADDRESS_AWARE in Characteristics
    opt = pe + 24
    b[opt + 70] &= ~0x60 & 0xFF  # DllCharacteristics: no DYNAMIC_BASE, no HIGH_ENTROPY_VA
    exe.write_bytes(bytes(b))


def check():
    zig = compiler()
    tests = ROOT / "build/tests"
    tests.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="hostref_", dir=tests))
    failures = []
    for arch in ("x86", "x86_64"):
        exe = work / f"hostref_{arch}.exe"
        subprocess.run([zig, "c++", "-target", arch + "-windows-gnu", "-std=c++17", "-O2", "-I", ROOT / "runtime",
                        "-I", ROOT / "shim/include", "-DNICECRASH_GAMEADDR_CHECK", "-Wl,--image-base=0x400000",
                        ROOT / "runtime/wiimem.cpp", Path(__file__).with_name("hostref_test.cpp").resolve(),
                        "-o", exe], check=True, cwd=work)
        as_the_game(exe)
        for case, want_code, want_text in (("reuse", 0, ""), ("full", None, "host pointer table full"),
                                           ("stale", None, "not its own"), ("exe_label", 0, ""),
                                           ("heap_label", None, "not in game memory"),
                                           ("game_ref_exe", None, "not in game memory")):
            r = subprocess.run([exe, case], capture_output=True, text=True, timeout=30)
            if want_code == 0:
                ok = r.returncode == 0 and r.stdout.strip().endswith("PASS")
            else:  # abort() after the message
                ok = r.returncode not in (0, 1, 2) and want_text in r.stderr
            print(arch, case, "PASS" if ok else "FAIL", r.stdout.strip().replace("\n", " "),
                  r.stderr.strip().splitlines()[-1] if r.stderr.strip() else "", flush=True)
            if not ok:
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
