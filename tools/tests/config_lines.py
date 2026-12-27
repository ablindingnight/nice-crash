"""settings.ini and the importer's dump.ini with odd contents: repeated sections, long lines, binary bytes, a byte-order
mark, silly numbers. Also runs the four older settings tests (short read, retry, two writers, autosave).

    python -I -X utf8 tools/tests/config_lines.py

Builds tools/tests/config_paths_test.cpp (see config_paths.py) and runs each case on a synthetic file in a scratch folder under
build/tests, then checks what the program read and what is on the disk afterwards. Exit 0 when every case holds, 1 for a failed
case, 2 for a setup or build error.
"""
import importlib.util
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("config_paths", Path(__file__).with_name("config_paths.py"))
cp = importlib.util.module_from_spec(spec)
spec.loader.exec_module(cp)

DUP = ("[audio]\nMASTER=17\nmaster=92\n[launcher]\ngame_bits=64\ndump_path=KEEP\n[graphics]\ndetected_gpu=KEEP\n[other]\nx=KEEP\n"
       "[audio]\nMaster=71\n[launcher]\ngame_bits=12\n")
D = "disc=OLD\nverified=1\nextra=KEEP\n"
BIG = "a" * 1021
# name: (op, file body, [(what, test on (stdout, file text))])
def has(s):
    return lambda out, disk, nc=None: s in out
def disk_has(s):
    # the settings writer may put spaces around "="
    rx = r"\s*=\s*".join(re.escape(part) for part in s.split("="))
    return lambda out, disk, nc=None: re.search(rx, disk) is not None
def disk_lacks(rx):
    return lambda out, disk, nc=None: not re.search(rx, disk, re.I | re.M)
def aside(body, suffix=".damaged"):
    """The refused file was moved to settings.ini<suffix> with these bytes (None: only that it is there)."""
    def test(out, disk, nc):
        f = nc / ("settings.ini" + suffix)
        return f.is_file() and (body is None or f.read_bytes() == body)
    return test
def same_as_before(body):
    return lambda out, disk, nc=None: disk.encode("utf-8", "surrogateescape") == body if isinstance(body, bytes) else disk == body
CASES = {
    # reset, default and section reset must not bring back a repeated value
    "dup-edit": ("edit", DUP, [("17 read, 23 saved", has("first=17")), ("now 23", has("now=23"))]),
    "dup-reset": ("reset", DUP, [("back to 80, none of 17/92/71", has("now=80")), ("no master line left", disk_lacks(r"^\s*master\s*="))]),
    "dup-default": ("default", DUP, [("80", has("now=80")), ("no master line left", disk_lacks(r"^\s*master\s*="))]),
    "dup-section": ("section", DUP, [("80", has("now=80")), ("game_bits back to 32, not 12", has("bitsNow=32")),
                                     ("other keys stay", disk_has("x=KEEP")), ("dump_path stays", disk_has("dump_path=KEEP")),
                                     ("detected_gpu stays", disk_has("detected_gpu=KEEP"))]),
    # a long comment is not a setting
    "comment": ("edit", "[audio]\n#" + "x" * 4094 + "master=99\nmaster=17\n[future]\nx=KEEP\n", [("17 read", has("first=17")), ("KEEP", disk_has("x=KEEP"))]),
    "long-value": ("edit", "[future]\nlong=" + "ü" * 4096 + "\nx=KEEP\n[audio]\nmaster=17\n", [("8192 bytes after", has("keyLen=8192")), ("KEEP", disk_has("x=KEEP"))]),
    "bom": ("edit", "\ufeff[audio]\nmaster=17\ndevice=名前é\n[launcher]\ndump_path=é\\東京\n[future]\nx=KEEP\n",
            [("17 read", has("first=17")), ("saved", has("now=23")), ("names kept", disk_has("名前é")), ("path kept", disk_has("é\\東京"))]),
    "huge": ("edit", "[audio]\nmaster=17\n" + ("#" + BIG + "\n") * 16384 + "[future]\nx=KEEP\n", [("17 read", has("first=17")), ("KEEP", disk_has("x=KEEP"))]),
    # a settings.ini the reader refuses (zero bytes, Ctrl-Z, too large) is moved aside, never deleted; the settings go on from the
    # defaults plus the edit, and the player is told once
    "nul-after-lines": ("edit", b"[audio]\nmaster=17\n[future]\nx=before\x00KEEP\n",
                        [("edit saved on the defaults", has("first=80")), ("pending=0 now=23", has("pending=0 now=23")),
                         ("new file has the edit", disk_has("master=23")), ("old file kept whole", aside(b"[audio]\nmaster=17\n[future]\nx=before\x00KEEP\n")),
                         ("told once", has("notice=settings.ini.damaged again=0"))]),
    "all-nul": ("edit", b"\x00" * 4096, [("edit saved on the defaults", has("first=80")), ("pending=0 now=23", has("pending=0 now=23")),
                                        ("new file has the edit", disk_has("master=23")), ("old file kept whole", aside(b"\x00" * 4096)),
                                        ("told once", has("notice=settings.ini.damaged again=0"))]),
    "ctrl-z": ("edit", b"[audio]\nmaster=17\n\x1a[future]\nx=KEEP\n", [("edit saved", has("now=23")), ("old file kept whole", aside(b"[audio]\nmaster=17\n\x1a[future]\nx=KEEP\n")),
                                                                      ("told once", has("notice=settings.ini.damaged again=0"))]),
    "too-big": ("edit", b"[audio]\nmaster=17\n" + b"#" + b"a" * (33 * 1024 * 1024) + b"\n", [("edit saved", has("now=23")), ("old file kept", aside(None)),
                                                                                           ("told once", has("notice=settings.ini.damaged again=0"))]),
    "damaged-twice": ("edit", b"\x00\x00 second", [("edit saved", has("now=23")), ("second gets a number", has("notice=settings.ini.damaged2 again=0")),
                                                   ("first untouched", aside(b"first damage", ".damaged")), ("second kept whole", aside(b"\x00\x00 second", ".damaged2"))],
                      {"settings.ini.damaged": b"first damage"}),
    "ok-file-no-notice": ("edit", "[audio]\nmaster=17\n", [("no notice", has("notice=- again=0")), ("no damaged file", lambda out, disk, nc=None: not list(nc.glob("settings.ini.damaged*")))]),
    # the importer's map
    "dump-dup": ("dump", "disc=first\ndisc=last\nverified=1\nverified=0\nother=KEEP\n", [("last wins", has("disc=last")), ("saved", has("write=1"))]),
    "dump-bom": ("dump", "\ufeffdisc=東京é\nverified=1\nother=KEEP\n", [("first key readable", has("disc=東京é")), ("KEEP", disk_has("other=KEEP"))]),
    "dump-long": ("dump", "disc=" + "x" * 5000 + "\nverified=1\nother=KEEP\n", [("5000 bytes read", has("discLen=5000")), ("KEEP", disk_has("other=KEEP"))]),
    "dump-comment": ("dump", D + "#" + "x" * 2046 + "disc=fragment\n", [("OLD", has("disc=OLD")), ("KEEP", disk_has("extra=KEEP"))]),
    "dump-nul": ("dump", b"disc=OLD\x00KEEP\nverified=1\n", [("read refused", has("read=0")), ("file untouched", None)]),
    "dump-ctrlz": ("dump", b"disc=OLD\n\x1averified=1\nother=KEEP\n", [("read refused", has("read=0")), ("file untouched", None)]),
    # numbers the game reads
    "numbers": ("host", "[display]\nwindow_width=2147483647\nwindow_height=-50\n[graphics]\nmsaa=9\ninternal_scale=134217729\n"
                        "[controls]\ndeadzone=-10\ntilt_sensitivity=900\nwheel_lock=-5\n[audio]\nmaster=999\n",
                [("huge width falls back to 1280", has("w=1280")), ("height 720", has("h=720")), ("scale ignored (window)", has("lines=0")),
                 ("msaa off", has("msaa=0"))]),
    "scale-3abc": ("host", "[graphics]\ninternal_scale=3abc\n", [("not 1440", has("lines=0"))]),
    "scale-1.5": ("host", "[graphics]\ninternal_scale=1.5\n", [("720", has("lines=720"))]),
    "scale-2": ("host", "[graphics]\ninternal_scale=2\n", [("960", has("lines=960"))]),
    "scale-auto": ("host", "[graphics]\ninternal_scale=auto\n", [("auto", has("lines=-1"))]),
}


def main():
    work, exe = cp.build("cfglines_")
    zig = cp.compiler()
    env0 = dict(os.environ, ZIG_LOCAL_CACHE_DIR=str(work / "cache"))
    out = work / "cases"
    out.mkdir()
    base_env = {k: v for k, v in os.environ.items() if not k.upper().startswith(("NICECRASH", "RECOMPLAUNCHER"))}
    failures = []
    for tag, (op, body, checks, *more) in CASES.items():
        root = out / tag
        nc = root / "NiceCrash"
        nc.mkdir(parents=True)
        f = nc / ("dump.ini" if op == "dump" else "settings.ini")
        raw = body if isinstance(body, bytes) else body.encode("utf-8")
        f.write_bytes(raw)
        for name, data in (more[0] if more else {}).items():
            (nc / name).write_bytes(data)
        e = dict(base_env, RECOMPLAUNCHER_DATA=str(root), NICECRASH_SETTINGS_FILE=str(nc / "settings.ini"), NICECRASH_NO_REAL_INPUT="1",
                 NICECRASH_MUTE="1", USERPROFILE=str(root), APPDATA=str(root), LOCALAPPDATA=str(root), TMP=str(root), TEMP=str(root))
        if op == "host":
            e["NICECRASH_SETTINGS_FILE"] = str(f)
        p = subprocess.run([exe, op], cwd=root, env=e, capture_output=True, timeout=60, creationflags=subprocess.CREATE_NO_WINDOW)
        text = p.stdout.decode("utf8", "replace").strip()
        data = f.read_bytes()
        disk = data.decode("utf-8", "replace")
        bad = []
        if p.returncode:
            bad.append("exit %d" % p.returncode)
        for what, test in checks:
            ok = (data == raw) if test is None else test(text, disk, nc)
            if not ok:
                bad.append(what)
        print("%-13s %-4s %s%s" % (tag, "ok" if not bad else "FAIL", text[-80:], ("   WRONG: " + "; ".join(bad)) if bad else ""), flush=True)
        if bad:
            failures.append(tag)
    # the older settings tests, and the new one: each in a fresh folder, NICECRASH_SETTINGS_FILE=synthetic.ini
    suites = {
        "settings_lines": ["settings.cpp", "portconfig.cpp"], "settings_short_read": ["portconfig.cpp"],
        "settings_retry": ["portconfig.cpp"], "settings_writers": ["portconfig.cpp"], "settings_autosave": ["portconfig.cpp"],
    }
    for name, libs in suites.items():
        t = work / (name + ".exe")
        subprocess.run([zig, "c++", "-target", "x86_64-windows-gnu", "-std=c++17", "-O1", "-g0", "-I", ROOT / "lib",
                        ROOT / "tools/tests" / (name + "_test.cpp")] + [ROOT / "lib" / l for l in libs] + ["-o", t],
                       check=True, cwd=work, env=env0)
        runs = ({"settings_writers": [["first"], ["second"]], "settings_autosave": [[c] for c in ("mutex", "reads", "file", "exit", "timeout")]}
                .get(name, [[]]))
        scratch = work / ("run_" + name)
        scratch.mkdir()
        ev = dict(base_env, NICECRASH_SETTINGS_FILE="synthetic.ini", LOCALAPPDATA=str(scratch), APPDATA=str(scratch))
        codes = []
        if name == "settings_autosave":  # one fresh folder per case
            for i, a in enumerate(runs):
                d = scratch / str(i)
                d.mkdir()
                r = subprocess.run([t] + a, cwd=d, env=ev, capture_output=True, timeout=60, creationflags=subprocess.CREATE_NO_WINDOW)
                codes.append(r.returncode)
        else:
            procs = []
            for a in runs:
                procs.append(subprocess.Popen([t] + a, cwd=scratch, env=ev, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                              creationflags=subprocess.CREATE_NO_WINDOW))
                if name == "settings_writers":
                    time.sleep(0.2)
            for pr in procs:
                pr.communicate(timeout=60)
                codes.append(pr.returncode)
        ok = all(c == 0 for c in codes)
        print("%-20s %-4s exit %s" % (name, "ok" if ok else "FAIL", codes), flush=True)
        if not ok:
            failures.append(name)
    print("%d checks, %d failed" % (len(CASES) + len(suites), len(failures)))
    return int(bool(failures))


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, KeyError, RuntimeError, subprocess.SubprocessError) as error:
        print(error, file=sys.stderr)
        sys.exit(2)
