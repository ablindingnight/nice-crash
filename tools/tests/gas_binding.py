"""Windows, Zig on PATH. Run python -I tools/tests/gas_binding.py; an optional argument names another exported port
root, e.g. an older commit's. No launcher window, game, disc or player profile.

Accelerate (OK in the menus) must keep a button on the keyboard or the pad. When the launcher's first read of
settings.ini failed, its view held the defaults, where the pad has A on Accelerate; a player whose pad has none
could then clear the keyboard's last Accelerate key, or have it taken for another action, and be left unable to
drive. The launcher's real BindButton and ClearBinding, linked with the real lib/settings.cpp, are run with the file
held at the first read and let go before the click:
  clear    right-click the keyboard's only Accelerate key, the pad has none: refused, the file unchanged
  steal    that key taken for the keyboard's Wii A, which has none to give back: refused, the file unchanged
  clearok  the same right-click when the pad does have A on Accelerate: the key is cleared
"""
import configparser
import os
from pathlib import Path
import subprocess as sp
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = Path(sys.argv[1]).resolve() if len(sys.argv) == 2 else HERE.parents[1]
NO_PAD = b"# original\r\n[controls]\r\npad_gas = none\r\nkey_gas = Num2\r\nkey_a = none\r\n"
PAD_A = b"# original\r\n[controls]\r\npad_gas = A\r\nkey_gas = Num2\r\nkey_a = none\r\n"
CASES = {  # case: (settings.ini, what it must hold afterwards)
    "clear": (NO_PAD, {"pad_gas": "none", "key_gas": "Num2", "key_a": "none"}),
    "steal": (NO_PAD, {"pad_gas": "none", "key_gas": "Num2", "key_a": "none"}),
    "clearok": (PAD_A, {"pad_gas": "A", "key_gas": "none", "key_a": "none"}),
}


def assemble():
    ui = (ROOT / "host/src/launcher/launcher.cpp").read_text(encoding="utf8")
    start = ui.index("struct Capture {")
    body = ui[start:ui.index("void BindRow(int a) {", start)]
    return (HERE / "gas_binding_test.cpp.in").read_text(encoding="utf8").replace("// @bind", body.rstrip())


def controls(raw):
    ini = configparser.RawConfigParser()
    ini.read_string(raw.decode("utf8"))
    return dict(ini.items("controls"))


def main():
    env0 = {k: v for k, v in os.environ.items() if not k.upper().startswith(("NICECRASH", "RECOMPLAUNCHER"))}
    failures = []
    with tempfile.TemporaryDirectory() as tmp:
        top = Path(tmp)
        src = top / "probe.cpp"
        src.write_text(assemble(), encoding="utf8")
        for arch in ("x86", "x86_64"):
            exe = top / (arch + ".exe")
            sp.run([os.getenv("ZIG") or "zig", "c++", "-target", arch + "-windows-gnu", "-std=c++17", "-O1", "-g0",
                    "-I", ROOT / "lib", src, ROOT / "lib/settings.cpp", ROOT / "lib/portconfig.cpp", "-o", exe],
                   cwd=top, check=True)
            for name, (seed, want) in CASES.items():
                d = top / (arch + "-" + name)
                d.mkdir()
                (d / "scratch.only").touch()
                ini = d / "synthetic.ini"
                ini.write_bytes(seed)
                env = dict(env0, NICECRASH_SETTINGS_FILE=ini.name, LOCALAPPDATA=str(d), APPDATA=str(d),
                           USERPROFILE=str(d), TMP=str(d), TEMP=str(d))
                p = sp.run([exe, name], cwd=d, env=env, capture_output=True, timeout=20)
                got = controls(ini.read_bytes())
                ok = p.returncode == 0 and got == want
                if not ok:
                    failures.append((arch, name))
                print(arch, name, "rc", p.returncode, "file", got, p.stdout.decode(errors="replace").strip(), flush=True)
    print(2 * len(CASES), "checks. Failures", failures)
    return int(bool(failures))


if __name__ == "__main__":
    sys.exit(main())
