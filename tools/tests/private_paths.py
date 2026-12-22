"""Fails if a tracked file names someone's own user folder (C:\\Users\\<name>, /c/Users/<name>, /home/<name>).

    python -I tools/tests/private_paths.py

make_package.py runs it before every package. Write %LOCALAPPDATA%, %USERPROFILE%, $HOME or a placeholder such as
<you> instead. Exit 0 clean, 1 with the lines to fix.
"""
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
# A drive or Git Bash /c/ prefix, then Users, then a real-looking name (placeholders like <you> or %USERNAME% pass).
PATTERN = re.compile(r'(?i)(?:\b[a-z]:[\\/]+|/[a-z]/)users[\\/]+(?![<%$])([a-z0-9._-]+)|/home/(?![<%$])([a-z0-9._-]+)')
GENERIC = {'public', 'default', 'all users', 'you', 'name', 'user', 'username', 'yourname', 'me', 'someone', 'runner'}


def main():
    files = subprocess.run(['git', 'ls-files', '-z'], cwd=ROOT, capture_output=True, check=True).stdout.split(b'\0')
    found = []
    for name in filter(None, files):
        path = ROOT / name.decode('utf-8', 'replace')
        try:
            data = path.read_bytes()
        except OSError:
            continue
        if b'\0' in data[:8000]:  # a binary file
            continue
        for n, line in enumerate(data.decode('utf-8', 'replace').splitlines(), 1):
            for m in PATTERN.finditer(line):
                who = (m.group(1) or m.group(2) or '').lower()
                if who.strip('.') and who not in GENERIC:  # '...' is an ellipsis, not a name
                    found.append(f'{path.relative_to(ROOT)}:{n}: {line.strip()[:120]}')
    for f in found:
        print(f)
    print(f'private_paths: {"clean" if not found else str(len(found)) + " line(s) name a user folder"}')
    return 1 if found else 0


if __name__ == '__main__':
    sys.exit(main())
