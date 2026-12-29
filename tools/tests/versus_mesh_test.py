"""Offline Versus MEM2 regression. After prep.py, run python -I tools/tests/versus_mesh_test.py.
Uses the real prepared allocator and two synthetic arenas. No game, save or disc access.
"""
from pathlib import Path
import hashlib
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/probe64"))
import probe  # noqa: E402


def check():
    src = ROOT / "build/gamesrc/game/mem.cpp"
    text = src.read_text(encoding="utf-8")
    hunk = (ROOT / "patches/x64-mesh-reuse.patch.txt").read_text(encoding="utf-8")
    old, new = hunk.split("<<<\n", 1)[1].split("\n>>>", 1)[0].split("\n===\n")
    if text.count(new) != 1:
        raise RuntimeError("Expected one mesh reuse hunk in mem.cpp. Run prep.py first.")
    zig = probe.trial.find_zig()
    cmd, env = probe.capture(lambda: probe.trial.run(zig, str(src), True))
    work = Path(tempfile.mkdtemp(prefix="versus_mesh_", dir=ROOT / "build"))
    unit = work / "mem.cpp"
    cmd[cmd.index(str(src))] = str(unit)
    # Use the same input name and omit debug line records. Compare the x86 assembly directly.
    # COFF would also record Zig cache paths and the source checksum.
    cmd[cmd.index("-g")] = "-g0"
    before = None
    for label, body in (("base", text.replace(new, old)), ("reuse", text)):
        unit.write_text(body, encoding="utf-8", newline="\n")
        asm = work / (label + "32.s")
        args = cmd.copy()
        args[args.index("-c")] = "-S"
        args[args.index("-o") + 1] = str(asm)
        subprocess.run(args, env=env, cwd=ROOT, check=True)
        # Zig emits a CodeView S_OBJNAME with a random temporary path even under -g0.
        code = b"".join(line for line in asm.read_bytes().splitlines(keepends=True)
                        if not (line.lstrip().startswith(b".asciz") and line.rstrip().endswith(b"# Object name")))
        if not code:
            raise RuntimeError("No x86 assembly produced")
        if before is None:
            before = code
        elif before != code:
            raise RuntimeError("x86 allocator changed")
        else:
            print("PASS x86 assembly identical excluding CodeView object path", hashlib.sha256(code).hexdigest(), flush=True)

        args = probe.adapt(cmd, "x64", ["-w"])
        obj = work / (label + "64.o")
        args[args.index("-o") + 1] = str(obj)
        subprocess.run(args, env=env, cwd=ROOT, check=True)
        exe = work / (label + ".exe")
        subprocess.run([zig, "c++", "-target", "x86_64-windows-gnu", "-std=c++17", "-O2",
                        "-I", ROOT / "shim/include", Path(__file__).resolve().with_suffix(".cpp"),
                        obj, "-o", exe], cwd=work, check=True)
        subprocess.run([exe] + (["reuse"] if label == "reuse" else []), cwd=work, check=True, timeout=15)
        if label == "reuse":
            r = subprocess.run([exe, "reuse", "corrupt"], cwd=work, capture_output=True, timeout=15)
            if r.returncode != 43 or b"damaged free block" not in r.stderr:
                raise RuntimeError("Damaged free footer was not rejected")
            print("PASS corrupt footer rejected")


if __name__ == "__main__":
    check()
