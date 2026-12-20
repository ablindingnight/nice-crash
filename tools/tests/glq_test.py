"""Offline Windows GL queue regression. From the port root, run
python -I build/low.py python -I tools/tests/glq_test.py
Requires Zig and Windows with WaitOnAddress. No driver or game files needed.
"""
import os
from pathlib import Path
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[2]
SDK = ROOT / "sdk"


def fragments(directory):
    source = (SDK / "gxtev.cpp").read_text(encoding="utf-8")
    start = source.index("struct Ring {")
    end = source.index("\n};", start) + 3
    (directory / "ring.inc").write_text(source[start:end], encoding="utf-8")

    source = (SDK / "gxrender.cpp").read_text(encoding="utf-8")
    start = source.index("if (pc.mapped) {", source.index("static void ResolveImpl(int before) {"))
    end = source.index("EncodeCopyP(", start)
    # Use the actual wait at the mapped-read site. A removed wait must fail the test.
    start = source.index("gx_wait_fence(", start, end)
    end = source.index(";", start, end) + 1
    (directory / "readback.inc").write_text(source[start:end], encoding="utf-8")


def run(exe, threaded, spin, fail=""):
    env = dict(os.environ, NICECRASH_GLTHREAD=str(threaded), NICECRASH_GLSPIN=str(spin), TEST_GLQ_FAIL=fail)
    result = subprocess.run([exe], env=env, capture_output=True, text=True, timeout=15)
    started = "[glq] GL thread on" in result.stderr
    if fail:
        ok = result.returncode == 96 and not started and "CreateThread" in result.stderr and "error 8" in result.stderr
    else:
        ok = result.returncode == 0 and started == bool(threaded) and "PASS:" in result.stdout
    if not ok:
        raise RuntimeError(f"unexpected exit {result.returncode}\n{result.stdout}\n{result.stderr}")
    print(f"GL thread {threaded}, spin {spin}", "PASS: failed startup" if fail else result.stdout.strip())


def main():
    build = ROOT / "build"
    build.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=build) as tmp:
        directory = Path(tmp)
        fragments(directory)
        exe = directory / "check.exe"
        subprocess.run(["zig", "c++", "-target", "x86-windows-gnu", "-std=c++17", "-O2",
                        "-I", str(SDK), "-I", str(directory), str(Path(__file__).with_suffix(".cpp")),
                        "-lopengl32", "-lgdi32", "-o", str(exe)], check=True)
        run(exe, 1, 4000, "thread")
        run(exe, 0, 4000)
        run(exe, 1, 4000)
        run(exe, 1, 0)


if __name__ == "__main__":
    main()
