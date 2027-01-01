"""Fails if a tracked file names a person or a helper AI from our working notes (Theo, Fable, Claude, Codex,
Antigravity), as whole words in any case.

    python -I tools/tests/private_names.py [--root <checkout>]

Meant to go beside private_paths.py and to run from make_package.py before every package. The release zip ships
sdk/ and lib/, so a source comment such as "Theo's pick" would be published (found by the 0.6.8 reader, 12-31).
Say what the code does instead ("the player's choice", "a reviewer found").
A line that must keep such a word (a credits line, say) carries the marker anywhere on it: private-names: ok
File names are checked too. UTF-16 text files are read by their BOM.
Exit 0 clean, 1 with the lines to fix.
"""
import argparse
import re
import subprocess
import sys
from pathlib import Path

# letters only on either side, so theo_pick and CODEX_DIR count, while theodolite and theop don't
WORDS = re.compile(r'(?i)(?<![a-z])(theo|fable|claude|codex|antigravity)(?![a-z])')
MARK = 'private-names: ok'
SKIP_SUFFIX = ('.png', '.jpg', '.ico', '.bin', '.zip', '.exe', '.dll', '.pdb', '.lib')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--root', default=str(Path(__file__).resolve().parents[2]))
    root = Path(ap.parse_args().root)
    files = subprocess.run(['git', 'ls-files', '-z'], cwd=root, capture_output=True, check=True).stdout.split(b'\0')
    found = []
    for name in filter(None, files):
        rel = name.decode('utf-8', 'replace')
        if Path(rel).name == 'private_names.py':
            continue
        m = WORDS.search(rel)
        if m:
            found.append(f'{rel}: [{m.group(1)}] (in the file name)')
        if rel.lower().endswith(SKIP_SUFFIX):
            continue
        try:
            data = (root / rel).read_bytes()
        except OSError:
            continue
        if data[:2] in (b'\xff\xfe', b'\xfe\xff'):
            text = data.decode('utf-16', 'replace')
        elif b'\0' in data[:8000]:
            continue
        else:
            text = data.decode('utf-8', 'replace')
        for n, line in enumerate(text.splitlines(), 1):
            if MARK in line:
                continue
            m = WORDS.search(line)
            if m:
                found.append(f'{rel}:{n}: [{m.group(1)}] {line.strip()[:110]}')
    for f in found:
        print(f)
    print(f'private_names: {"clean" if not found else str(len(found)) + " line(s) name a person or helper"}')
    return 1 if found else 0


if __name__ == '__main__':
    sys.exit(main())
