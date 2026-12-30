"""From a port tree on Windows run python -I -B host/src/launcher/tests/save_busy.py.
An optional argument names another exported port root, e.g. the unpatched base.
No launcher or game runs. Each case gets its own synthetic save, log and private claim.
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = Path(sys.argv[1]).resolve() if len(sys.argv) == 2 else HERE.parents[3]
LAUNCHER = ROOT / "host/src/launcher"


def span(text, begin, end):
    start = text.index(begin)
    return text[start:text.index(end, start)]


def assemble():
    tasks = (LAUNCHER / "tasks.cpp").read_text(encoding="utf8")
    ui = (LAUNCHER / "launcher.cpp").read_text(encoding="utf8")
    code = (HERE / "save_busy.cpp.in").read_text(encoding="utf8")
    parts = {
        "history": span(tasks, "static std::string RunsPath()", "static void Rotate()"),
        "backup": span(tasks, "static bool BackUpBefore64(", "bool StartGame("),
        "banner": span(ui, "    } else if (fail64", "    } else if (badDisc)"),
    }
    for key, body in parts.items():
        code = code.replace("// @" + key, body.rstrip())
    return code


CASES = ("new", "empty", "already", "recorded", "unlock1", "unlock10", "unlockSame", "unlockRange",
         "shared", "range", "deny",
         "changed", "stale", "busy64", "busy32", "oldlog", "other", "different", "off", "split",
         "missing", "success", "memory", "unrelated", "startbusy", "startother",
         "cancel", "retryother", "retrybusy", "retryrepair", "repair", "repairretry", "oldrepair", "portable", "direct", "otherstart", "words")


def main():
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith(("NICECRASH", "RECOMPLAUNCHER"))}
    failures = []
    with tempfile.TemporaryDirectory() as tmp:
        top = Path(tmp)
        src = top / "probe.cpp"
        src.write_text(assemble(), encoding="utf8")
        for arch in ("x86", "x86_64"):
            exe = top / (arch + ".exe")
            subprocess.run(["zig", "c++", "-target", arch + "-windows-gnu", "-std=c++17", "-O1", "-g0",
                            "-I", ROOT / "lib", "-I", LAUNCHER, src, "-o", exe], cwd=top, check=True)
            for case in CASES:
                wd = top / (arch + "-" + case)
                wd.mkdir()
                e = dict(env, NICECRASH_NAND="nand", NICECRASH_SAVEBACKUP="1", LOCALAPPDATA=str(wd),
                         APPDATA=str(wd), USERPROFILE=str(wd), TEMP=str(wd), TMP=str(wd))
                r = subprocess.run([exe, case], cwd=wd, env=e, capture_output=True, timeout=10)
                if r.returncode:
                    failures.append((arch, case))
                print(arch, case, r.returncode, (r.stdout + r.stderr).decode(errors="replace").strip(), flush=True)
    print(2 * len(CASES), "checks. Failures", failures)
    return int(bool(failures))


if __name__ == "__main__":
    sys.exit(main())
