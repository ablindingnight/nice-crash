"""From a port tree on Windows run python -I -B host/src/launcher/tests/save_busy.py.
An optional argument names another exported port root, e.g. the unpatched base.
No launcher or game runs. Each case gets its own synthetic save, log and private claim.
"""
import os
from pathlib import Path
import re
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
        "badge": span(ui, "    const bool saveStop = crashed", "    Color badgeCol"),
        "banner": span(ui, "    } else if (fail64", "    } else if (badDisc)"),
        "updates": function(ui, "const wchar_t* UpdatesIdleHelp(") + "\n}",
    }
    for key, body in parts.items():
        code = code.replace("// @" + key, body.rstrip())
    return code


def function(text, head):
    start = text.index(head)
    return text[start:text.index("\n}\n", start)]


def literal(body):
    """C string literals joined as the compiler joins them, with lib/savelog.h's names put in first."""
    return bytes(body, "utf8").decode("unicode_escape").encode("latin1").decode("utf8")


def game_lines():
    """The game's own lines, from sdk/nand.cpp's RetrySave and RetryRepair, rendered as the game prints them."""
    nand = (ROOT / "sdk/nand.cpp").read_text(encoding="utf8")
    defines = dict(re.findall(r'^#define (NC_LOG_\w+) ("(?:[^"\\]|\\.)*")', (ROOT / "lib/savelog.h").read_text(encoding="utf8"), re.M))
    out = []
    for head, args in (("void RetrySave(", ("foo.bar", 32)), ("void RetryRepair(", ("the game files couldn't be read.",))):
        body = function(nand, head)
        for name, value in defines.items():
            body = re.sub(r"\b%s\b" % name, value, body)
        body = re.sub(r'"\s+"', "", body)  # adjacent literals are one
        prints = [literal(m) for m in re.findall(r'fprintf\(stderr,\s*"((?:[^"\\]|\\.)*)"', body)]
        ask, close = [literal(m) for m in re.search(r'ask \?\s*"((?:[^"\\]|\\.)*)"\s*:\s*"((?:[^"\\]|\\.)*)"', body).groups()]
        reason, retry, cancel = prints  # the reason line, then the retry and the cancel lines
        fmt = reason.replace("%lu", "%d")
        out += [fmt % (args + (ask,)), fmt % (args + (close,)), retry, cancel]
    lines = [x.rstrip("\n") for x in (out[0], out[1], out[2], out[3], out[4], out[5], out[6], out[7])]
    assert all(lines) and all("\n" not in x for x in lines), lines
    return lines


CASES = ("new", "empty", "already", "recorded", "unlock1", "unlock10", "unlockSame", "unlockRange",
         "shared", "range", "deny",
         "changed", "stale", "busy64", "busy32", "oldlog", "other", "different", "off", "split",
         "missing", "success", "memory", "unrelated", "startbusy", "startother",
         "cancel", "retryother", "retrybusy", "retryrepair", "repair", "repairretry", "oldrepair", "portable", "nostart", "newerlog", "newerbusy", "oldrow",
         "realclose", "realcancel", "realretry", "realrepair", "laterbusy", "restart", "failedwrite", "historyheld", "historyaside", "words")


def main():
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith(("NICECRASH", "RECOMPLAUNCHER"))}
    failures = []
    lines = game_lines()
    for i, x in enumerate(lines):
        print("game line", i, x)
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
                (wd / "gamelines.txt").write_text("\n".join(lines) + "\n", encoding="utf8")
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
