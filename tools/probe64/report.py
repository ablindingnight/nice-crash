"""Count the results of probe.py: errors and warnings that exist only (or also) on 64-bit, by kind and by file, and
the records whose layout changes.

  python -I tools/probe64/report.py OUTDIR [--list KIND]     (prints; also writes OUTDIR/summary.json)

Every diagnostic is counted once per (file, line, column, message), however many units include the header.
"""
import argparse, collections, json, os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
PORT = os.path.normpath(os.path.join(HERE, '..', '..'))
DIAG = re.compile(r'^((?:[A-Za-z]:)?[^:\n]*):(\d+):(\d+): (fatal error|error|warning): (.*?)(?: \[(-W[^\]]*)\])?$')

# (kind, pattern over "message [-Wflag]"); first match wins.
KINDS = [
    ('size/offset assert', r'static.assert|static_assert|negative size|array size is negative'),
    ('pointer -> 32-bit int', r'cast from pointer to smaller type|pointer-to-int-cast|to smaller integer type|loses information|pointer-to-enum'),
    ('32-bit int -> pointer', r'int-to-pointer-cast|int-to-void-pointer-cast|from smaller integer type'),
    ('int/pointer mixed without cast', r'int-conversion|incompatible integer to pointer|incompatible pointer to integer'),
    ('function used without a declaration', r'implicit-function-declaration|undeclared function'),
    ('pointer types that no longer match', r'incompatible-pointer-types|incompatible pointer type'),
    ('operator new takes size_t', r"'operator new(\[\])?' takes type"),
    ('x86 inline assembly', r'inline asm|in asm|asm constraint|register name|instruction mnemonic|invalid operand'),
    ('Windows 32-bit API', r"no member named '(E[a-d]x|E[sd]i|E[bsi]p)'|SegFs|IMAGE_NT_HEADERS32"),
    ('64 -> 32 narrowing (mostly sizes and pointer differences)', r'shorten-64-to-32'),
    ('printf format', r'-Wformat'),
    ('constant initializer needs 32-bit address', r'not a compile-time constant|cannot be narrowed'),
    ('redeclared/overload clash (size_t, uintptr_t)', r'conflicting types|cannot be overloaded|redefinition|redeclar|ambiguous|no matching'),
]
RAW = re.compile(r'\b(F32|S32|U32|U16|S16|U8|S8|PTR|FIELD|AT|OFF|FLD|MEMBER)\w*\s*\(\s*[\w\->\.\[\]\(\)]+\s*,\s*0x[0-9A-Fa-f]+'
                 r'|\(\s*(u8|char|s8|int|u32|s32)\s*\*?\s*\)\s*&?\w[\w\->\.]*\s*\)?\s*\+\s*(0x[0-9A-Fa-f]+|\d+)')

_src = {}


def line_of(path, n):
    if path not in _src:
        p = path if os.path.isabs(path) else os.path.join(PORT, path)
        _src[path] = open(p, encoding='utf-8', errors='replace').read().split('\n') if os.path.exists(p) else []
    return _src[path][n - 1] if 0 < n <= len(_src[path]) else ''


def short(path):
    p = path.replace('\\', '/')
    m = re.search(r'/build/decomp/\w+/(.*)', p) or re.search(r'probe-x64[^/]*/(.*)', p)
    p = m.group(1) if m else p
    return re.sub(r'^build/', '', p)


def load(d):
    res = json.load(open(os.path.join(d, 'results.json')))
    diags = {}
    for r in res:
        log = open(os.path.join(d, r['group'], r['unit'] + '.log'), encoding='utf-8', errors='replace').read()
        for l in log.split('\n'):
            m = DIAG.match(l)
            if not m or m.group(5).startswith('failed to rename'):
                continue
            path, ln, col, sev, msg, flag = m.groups()
            key = (short(path), int(ln), int(col), re.sub(r'\d+', 'N', msg))
            if key not in diags:
                text = msg + (' [%s]' % flag if flag else '')
                kind = next((k for k, rx in KINDS if re.search(rx, text)), 'other')
                diags[key] = {'file': key[0], 'line': int(ln), 'path': path, 'msg': msg, 'kind': kind,
                              'sev': 'error' if 'error' in sev else 'warning', 'group': r['group']}
    return res, diags


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('out')
    ap.add_argument('--list')
    a = ap.parse_args()
    runs = {n: load(os.path.join(a.out, n)) for n in ('x86', 'x64', 'x64ms') if os.path.exists(os.path.join(a.out, n, 'results.json'))}
    base = runs['x86'][1]
    if a.list:
        for k, d in sorted(runs['x64'][1].items()):
            if a.list in d['kind'] and k not in base:
                print('%s:%d: %s: %s | %s' % (d['file'], d['line'], d['sev'], d['msg'], line_of(d['path'], d['line']).strip()[:90]))
        return
    summary = {}
    for name, (res, diags) in runs.items():
        new = {k: d for k, d in diags.items() if name == 'x86' or k not in base}
        groups = collections.OrderedDict()
        for r in res:
            g = groups.setdefault(r['group'], [0, 0])
            g[0] += 1
            g[1] += not r['ok']
        print('\n=== %s: %d units, %d do not compile ===' % (name, len(res), sum(not r['ok'] for r in res)))
        for g, (n, bad) in groups.items():
            print('  %-5s %4d units, %4d fail' % (g, n, bad))
        print('diagnostics%s: %d errors, %d warnings' % (
            '' if name == 'x86' else ' not present on 32-bit', sum(d['sev'] == 'error' for d in new.values()),
            sum(d['sev'] == 'warning' for d in new.values())))
        kinds = collections.Counter((d['kind'], d['sev']) for d in new.values())
        for k in sorted({k for k, _ in kinds}, key=lambda k: -(kinds[k, 'error'] + kinds[k, 'warning'])):
            print('  %-62s errors %5d  warnings %5d' % (k, kinds[k, 'error'], kinds[k, 'warning']))
        files = collections.Counter()
        errs = collections.Counter()
        for d in new.values():
            if d['kind'].startswith('64 -> 32') or d['kind'] == 'printf format':
                continue
            files[d['file']] += 1
            errs[d['file']] += d['sev'] == 'error'
        print('files with pointer-size trouble: %d; top 20 (all / errors), narrowing and format not counted:' % len(files))
        for f, n in files.most_common(20):
            print('  %5d %5d  %s' % (n, errs[f], f))
        raw = sum(1 for d in new.values() if RAW.search(line_of(d['path'], d['line'])))
        print('diagnostics on a line that uses a raw offset: %d' % raw)
        other = collections.Counter(re.sub(r"'[^']*'", "'..'", d['msg']) for d in new.values() if d['kind'] == 'other')
        for m, n in other.most_common(15):
            print('    other %4d  %s' % (n, m[:130]))
        summary[name] = {'units': len(res), 'failed': sum(not r['ok'] for r in res),
                         'kinds': {'%s|%s' % k: v for k, v in kinds.items()}, 'files': files.most_common()}

    lay = {n: json.load(open(os.path.join(a.out, n, 'layouts.json'))) for n in ('x86', 'x64')
           if os.path.exists(os.path.join(a.out, n, 'layouts.json'))}
    if len(lay) == 2:
        # Only records the project declares (the dump also holds system headers).
        ours = set()
        for root in ('build/gamesrc', 'build/sdksrc', 'build/hbmsrc', 'sdk', 'runtime', 'lib', 'shim'):
            for d, _, fs in os.walk(os.path.join(PORT, root)):
                for f in fs:
                    if f.endswith(('.c', '.cpp', '.h', '.hpp', '.inc')):
                        t = open(os.path.join(d, f), encoding='utf-8', errors='replace').read()
                        ours.update(re.findall(r'\b(?:struct|class|union)\s+(\w+)\s*(?:final\s*)?(?::[^{;]*)?\{', t))
                        ours.update(re.findall(r'\}\s*(\w+)\s*;', t))
        common = [k for k in lay['x86'] if k in lay['x64'] and re.split('::|<', k.split('::', 1)[1])[-1] in ours]
        changed = [k for k in common if lay['x86'][k] != lay['x64'][k]]
        grew = [k for k in changed if lay['x86'][k][0] != lay['x64'][k][0]]
        bygroup = collections.Counter(k.split('::')[0] for k in changed)
        uniq = {(k.split('::', 1)[1], lay['x86'][k][0]) for k in common}
        uch = {(k.split('::', 1)[1], lay['x86'][k][0]) for k in changed}
        print('\n=== record layouts (project structs/classes) ===')
        print('  %d compared (%d distinct), %d change on 64-bit (%d distinct), %d change size; by group %s' % (
            len(common), len(uniq), len(changed), len(uch), len(grew), dict(bygroup)))
        summary['layouts'] = {'compared': len(uniq), 'changed': len(uch),
                              'list': sorted('%s %d->%d' % (k, lay['x86'][k][0], lay['x64'][k][0]) for k in changed)}
    json.dump(summary, open(os.path.join(a.out, 'summary.json'), 'w'), indent=1)


if __name__ == '__main__':
    main()
