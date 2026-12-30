"""Run with Python -I after applying this patch. Use --port PATH for a different source archive."""
import argparse
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile

here = Path(__file__).resolve().parent
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument("--port", type=Path, default=here.parents[1])
port = ap.parse_args().port.resolve()
build = port / "build"
build.mkdir(exist_ok=True)
work = Path(tempfile.mkdtemp(prefix="trim_pairs_", dir=build))
print("Evidence", work, flush=True)
cut = (here / "save_cut_test.cpp").read_text(encoding="utf8")
seed = cut[cut.index("static unsigned SaveCrc"):cut.index("int main(")]
(work / "seed.inc").write_text("constexpr int kSaveSize = 0x54000;\n" + seed, encoding="utf8")
bad = []
for arch, machine in (("x86", 0x14c), ("x86_64", 0x8664)):
    exe = work / (arch + ".exe")
    subprocess.run([os.getenv("ZIG") or shutil.which("zig.exe"), "c++", "-target", arch + "-windows-gnu",
                    "-std=c++17", "-O1", "-g0", "-I", work, "-I", port / "lib", here / "trim_pairs_test.cpp",
                    "-o", exe], cwd=work, check=True)
    b = exe.read_bytes()
    assert struct.unpack_from("<H", b, struct.unpack_from("<I", b, 60)[0] + 4)[0] == machine
    for case in "startup missing empty one short long whole crc duplicate six unreadable behind eleven".split():
        d = work / (arch + "-" + case)
        d.mkdir()
        (d / "scratch.only").touch()
        env = {k: v for k, v in os.environ.items() if not k.upper().startswith(("NICECRASH", "RECOMPLAUNCHER"))}
        env.update(NICECRASH_NAND="nand", NICECRASH_SAVEBACKUP="1", USERPROFILE=str(d),
                   LOCALAPPDATA=str(d), APPDATA=str(d), TEMP=str(d), TMP=str(d))
        p = subprocess.run([exe, case], cwd=d, env=env, capture_output=True, text=True, timeout=15)
        if p.returncode not in (0, 1):
            raise RuntimeError((case, p.returncode, p.stdout, p.stderr))
        print(arch, case, "FAIL" if p.returncode else "PASS", p.stdout.strip(), flush=True)
        if p.returncode:
            bad.append(arch + "/" + case)
if bad:
    raise SystemExit("Failed: " + ", ".join(bad))
