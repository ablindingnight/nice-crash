"""The banner repair: a whole save whose banner.bin is missing or the wrong size gets a new banner and loads.

    python -I tools/tests/banner_repair.py [--port PATH] [--decomp PATH]

Needs the game source the build prepares (build/decomp/<pin>, or --decomp). Builds the game's own save loader and
writer (the extracts locked_save.py uses, with patches/banner-repair.patch.txt applied) around sdk/nand.cpp for x86 and
x86_64 and runs each case in its own scratch folder under build/. The banner and the save contents are made up by
the test: no disc, no game file and no profile is read.

LOAD: banner missing, empty, one byte, one short, one long, or right (two kinds: left alone): the save loads, all seven
parts, nothing asked, the save byte for byte as before; where a banner was written, the pair as found is in the save
backups. CANCEL: the repair can't finish (a file held by another program, no backup possible, the new banner can't be
written or checked, the game's banner can't be read or is the wrong size): a Retry / Cancel box, Cancel closes with
exit 1, the save and the old banner as before. KIOSK: the same in a kiosk run: no box at all, the one log line, exit 1.
CUT: the program ends just before or just after the new banner is moved into place; the next start runs the game's
loader, which loads all seven parts and leaves a good banner (it finishes the repair after the first kind of cut). LEFT: a save that isn't exactly what the game writes (bad checksum,
other version, parts missing, out of order or repeated, a byte too long or short) is not repaired: nothing is read from
the game files and nothing is asked, and the game goes on as it does without the repair. STRAY: a whole save with a
banner of the wrong size and, beside them, a file that isn't part of the save and is held by another program: the same, with one
log line that says so, and not the box for a save in use.
"""
import argparse
from pathlib import Path
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import uuid

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from locked_save import extracts  # noqa: E402

LOAD = "missing empty one short valid valid-alt long reload main-pin retry".split()
CANCEL = ("blocked exclusive main-busy backup-failure stage-failure stage-short readback missing-readback "
          "resource-missing resource-short resource-long").split()
CUT = ["cut-before", "cut-after"]
LEFT = "checksum version count reordered duplicate long-main short-main".split()
STRAY = ["stray-busy"]
KIOSK = ["kiosk-blocked"]  # the case "blocked" with NICECRASH_KIOSK=1
REPAIRED = "a new one was written from the game files"


def prepare(port, game, lab):
    # Use the pinned game loader, queue and writer as in locked_save. Apply the actual new
    # prep hunks. Only the installed-resource and dialog stand-ins differ for this probe.
    text = extracts(port, game)
    delta = port / "patches/banner-repair.patch.txt"
    if delta.exists():
        blocks = delta.read_text().split("@@@ ")[1:]
        assert len(blocks) == 2
        for block in blocks:
            old, new = block.split("<<<\n", 1)[1].split("\n>>>", 1)[0].split("\n===\n")
            assert text.count(old) == 1
            text = text.replace(old, new)
    (lab / "reload.inc").write_text(text, encoding="utf8")
    fixture = (HERE / "locked_save_test.cpp").read_text(encoding="utf8").split("int main(")[0]
    fixture = fixture[:fixture.index("static int WINAPI Dialog")] + fixture[fixture.index("#define fopen TestOpen"):]
    fixture = fixture.replace("#define MessageBoxA Dialog", "#define MessageBoxA TestDialog")
    fixture = re.sub(r"^static (?:void ReleaseResource|void\* LoadBanner).*?$", "", fixture, flags=re.M)
    (lab / "fixture.inc").write_text(fixture, encoding="utf8")
    header = (port / "lib/savebackup.h").read_text(encoding="utf8")
    marker = '"NiceCrashSaveInUse"'
    assert header.count(marker) == 1 and not (port / "sdk/savebackup.h").exists()
    (lab / "savebackup.h").write_text(header.replace(marker, '"BannerTest_%s"' % uuid.uuid4().hex), encoding="utf8")


def check(exe, case):
    d = exe.parent / (exe.stem + "-" + case)
    d.mkdir()
    (d / "scratch.only").touch()
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith(("NICECRASH", "EXCITE_TRUCK", "RECOMPLAUNCHER"))}
    env.update(NICECRASH_NAND="nand", NICECRASH_SAVEBACKUP="1", NICECRASH_KIOSK="0",
               USERPROFILE=str(d), LOCALAPPDATA=str(d), APPDATA=str(d), TMP=str(d), TEMP=str(d))

    if case in KIOSK:
        env["NICECRASH_KIOSK"] = "1"

    def run(arg):
        arg = "blocked" if arg in KIOSK else arg
        result = subprocess.run([exe, arg], cwd=d, env=env, capture_output=True, text=True, timeout=15)
        (d / (arg + ".log")).write_text(result.stderr + result.stdout, encoding="utf8")
        return result.returncode, result.stderr + result.stdout

    if case in ("missing", "missing-readback"):
        assert run("seed")[0] == 0
    if case in ("missing", "missing-readback"):
        # The current guard deliberately refuses disappearance after a successful open.
        (d / "nand/banner.bin").unlink()
    rc, log = run(case)
    nand = d / "nand"
    mid = (nand / "banner.bin").read_bytes() if (nand / "banner.bin").exists() else None  # as the cut left it
    restarted = False
    if case in CUT and rc in (86, 87):
        rc2, log2 = run("restart")
        restarted = rc2 == 0 and "seven loaded after the restart" in log2
    previous = (d / "before").read_bytes()
    prior = (d / "prior").read_bytes() if (d / "prior").exists() else None
    banner = (nand / "banner.bin").read_bytes() if (nand / "banner.bin").exists() else None
    unchanged = (nand / "foo.bar").exists() and (nand / "foo.bar").read_bytes() == previous
    good = b"b" * 61600
    backup = any(f.read_bytes() == previous and
                 (f.with_name("banner.bin").read_bytes() if f.with_name("banner.bin").exists() else None) == prior
                 for f in (d / "nand_backups").glob("2*/foo.bar"))
    if case in LEFT + STRAY:
        ok = (rc == 0 and "left to the game: lookups=0 questions=0 " in log and "installed resource lookup" not in log and
              REPAIRED not in log and not list(nand.glob("*.repair.nctmp")))
        if case in STRAY:
            ok = ok and unchanged and banner == prior and "[nand] banner repair left out: " in log and "Another program is using" not in log
        return ok, f"rc={rc} main_in_place={unchanged} prior_copy={backup} " + (re.findall(r"loaded=.*", log) or ["-"])[0]
    ok = unchanged and not list(nand.glob("*.nctmp"))
    said = log.splitlines()
    if case in KIOSK:
        ok &= (rc == 1 and banner == prior and "question " not in log and REPAIRED not in log and
               "[nand] banner repair couldn't finish: " in log and "no box in a hidden or kiosk run" in log)
    elif case in CANCEL:
        ok &= rc == 1 and banner == prior and "question " in log and "Cancel" in log and REPAIRED not in log
        # The game's own lines, as typed here (the launcher reads them back: lib/savelog.h). A held save file ends in
        # the "save in use" box instead, with its own lines.
        if case in ("main-busy", "exclusive"):
            ok &= (any(re.fullmatch(r"\[nand\] \S+ is in use by another program or can't be opened \(error \d+\): "
                                    r"asking to retry or cancel", x) for x in said)
                   and "[nand] cancel: closing, the save unchanged" in said)
        else:
            ok &= (any(x.startswith("[nand] banner repair couldn't finish: ") and x.endswith(" Asking to retry or cancel.")
                       for x in said) and "[nand] cancel: closing, the progress unchanged" in said)
        if case == "main-busy":
            ok &= "installed resource lookup" not in log
    elif case in CUT:
        ok &= backup and restarted and banner == good and ((case == "cut-before" and rc == 86 and mid == prior) or
                                                           (case == "cut-after" and rc == 87 and mid == good))
    elif case in ("valid", "valid-alt"):
        ok &= rc == 0 and banner == prior and not backup and "installed resource lookup" not in log
    else:
        ok &= rc == 0 and banner == good and backup and "seven loaded" in log
        if case == "retry":
            ok &= "[nand] retry" in said
    return ok, f"rc={rc} main_exact={unchanged} banner={len(banner) if banner is not None else '-'} prior_copy={backup}"


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--port", type=Path, default=HERE.parents[1])
    ap.add_argument("--decomp", type=Path)
    args = ap.parse_args()
    port = args.port.resolve()
    game = args.decomp or port / "build/decomp/c32b1fda346f"
    build = port / "build"
    build.mkdir(exist_ok=True)
    lab = Path(tempfile.mkdtemp(prefix="banner_repair_", dir=build))
    print("Evidence", lab, flush=True)
    prepare(port, game, lab)
    failures = []
    for arch, machine in (("x86", 0x14c), ("x86_64", 0x8664)):
        exe = lab / (arch + ".exe")
        subprocess.run([os.getenv("ZIG") or shutil.which("zig.exe"), "c++", "-target", arch + "-windows-gnu",
                        "-std=c++17", "-O1", "-g0", "-I", lab, "-I", port / "lib", "-I", port / "sdk",
                        HERE / "banner_repair_test.cpp", "-luser32", "-o", exe], check=True, cwd=lab)
        b = exe.read_bytes()
        assert struct.unpack_from("<H", b, struct.unpack_from("<I", b, 60)[0] + 4)[0] == machine
        for case in LOAD + CANCEL + KIOSK + CUT + LEFT + STRAY:
            ok, detail = check(exe, case)
            print(arch, case, "PASS" if ok else "FAIL", detail, flush=True)
            if not ok:
                failures.append(arch + "/" + case)
    if failures:
        raise SystemExit("Failed: " + ", ".join(failures))


if __name__ == "__main__":
    main()
