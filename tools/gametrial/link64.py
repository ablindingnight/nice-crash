"""64-bit link trial (plan Phase D1): link what the 64-bit meter compiled into an x86_64 exe and list what blocks it.

  python -I tools/probe64/probe.py OUT --jobs 2 --arch x64 --nolayout      (all groups: game, sdk, hbm, mp3, host)
  python -I tools/gametrial/link64.py OUT [--base 0x400000]

Not a playable build. It takes every object probe.py compiled for x86_64 (OUT/x64/<group>/<unit>.o), links them with
zig's lld-link, and turns every symbol nobody defines into a stub so the link can finish:
  - functions -> call port_unimpl("<name> (unit)") (runtime/unimpl.cpp ends the game with the name)
  - data labels the decomp keeps at a Wii address (symbols.txt) -> an absolute symbol at that address, as link.py does
  - other data -> zeroed storage
Then it writes OUT/link64/BLOCKERS.md: each missing symbol with why it is missing, by cause:
  - unit-not-compiled: defined by a game/SDK/HOME-menu unit that still fails the 64-bit compile (the meter's list)
  - link.py-generated: made by the 32-bit link.py today (MWCC-name bridges, translated retail vtables, the main.dol
    pointer and swap tables, ctor/dtor bridges): those generators are i386 assembly and need x86_64 versions
  - name-differs-on-64: its 32-bit definer compiles for x86_64 but spells the name differently (C++ parameter types
    that change size: size_t, ptrdiff_t)
  - wii-data: a Wii-address data label (asm-only data); here an absolute symbol, as in the 32-bit build
  - other: none of the above
and every other linker error (relocations that do not reach, duplicate definitions, ...), which are the real link
blockers. 32-bit link.py is untouched.

The image base (--base, default 0x400000) is low, fixed and below 4 GB, as Option L and plan A1 want. Checked
(2026-12-19, a two-line test): clang for x86_64-windows-gnu reaches every extern variable through an 8-byte .refptr
slot (`movq .refptr.x(%rip), %rax`), so the Wii-address data labels (absolute symbols at 0x80000000+) resolve at any
base; RIP-relative +-2 GB reach only matters for data defined in the same unit.
"""
import argparse, collections, glob, json, os, re, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
PORT = os.path.normpath(os.path.join(HERE, '..', '..'))
sys.path.insert(0, HERE)
import trial  # noqa: E402
import coffsyms  # noqa: E402
import classify  # noqa: E402

LOW = 0x08000000 | 0x00004000  # no window, below-normal priority


def version_defines(exe):
    """/d arguments for assets/icon/nicecrash.rc's version resource: which program (NC_EXE) and lib/project.h's
    NICECRASH_VERSION as numbers (NC_VER, e.g. 0,6,5,0)."""
    v = re.search(r'#define NICECRASH_VERSION "([0-9.]+)', open(os.path.join(PORT, 'lib', 'project.h')).read())
    n = (v.group(1).split('.') if v else []) + ['0'] * 3
    return ['/d', 'NC_EXE=%d' % exe, '/d', 'NC_VER=%s,0' % ','.join(str(int(x or 0)) for x in n[:3])]


def zig(*args, cache):
    return subprocess.run([trial.find_zig(), *args], cwd=PORT, capture_output=True, text=True, errors='replace',
                          env=dict(os.environ, ZIG_LOCAL_CACHE_DIR=cache), creationflags=LOW)


def rsp(out, cmd):
    path = os.path.join(out, 'link.rsp')
    with open(path, 'w', encoding='utf-8') as f:
        for a in cmd[2:]:
            f.write('"%s"\n' % a.replace('"', '\\"'))
    return cmd[:2] + ['@' + path]


def x86_name(sym):
    """The 32-bit COFF spelling (one leading underscore), which classify.py and the 32-bit build's syms.json use."""
    return '_' + sym


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('probe_out')
    ap.add_argument('--base', default='0x400000')
    ap.add_argument('--x86syms', default=os.path.join(PORT, 'build', 'syms.json'),
                    help="the 32-bit link's syms.json (who defines what), to name the unit behind a missing symbol")
    a = ap.parse_args()
    P = os.path.abspath(a.probe_out)
    out = os.path.join(P, 'link64')
    os.makedirs(out, exist_ok=True)
    cache = os.path.join(P, 'zigcache', 'link64')
    res = json.load(open(os.path.join(P, 'x64', 'results.json')))
    groups = sorted({r['group'] for r in res})
    objs = [os.path.join(P, 'x64', r['group'], r['unit'] + '.o') for r in res if r['ok']]
    failed = {(r['group'], r['unit']) for r in res if not r['ok']}
    print('objects: %d compiled, %d units failed (%s)' % (len(objs), len(failed), ', '.join(groups)))
    if 'host' not in groups:
        sys.exit('link64: the probe output has no host group (runtime, sdk): run probe.py without --only')

    # zig's lld-link line for x86_64, learnt from a probe link (as link.py does for x86).
    host = [o for o in objs if os.sep + 'host' + os.sep in o]
    probe = zig('build-exe', '-target', 'x86_64-windows-gnu', '-O', 'ReleaseFast', '-lc', '-lc++', '-lopengl32',
                '-lgdi32', '-luser32', '-lbcrypt', '-ldbghelp', '-lwinmm', '-lmfplat', '-lmfreadwrite', '-lole32',
                '-lwindowscodecs', next(o for o in host if 'unimpl' in o), '--name', 'probe64', '--verbose-link',
                cache=cache)
    line = next((l for l in (probe.stdout + probe.stderr).splitlines() if l.startswith('lld-link ')), None)
    if not line:
        sys.exit('link64: no lld-link line from zig:\n' + probe.stderr[:3000])
    keep = [x for x in line.split()[1:] if (x.startswith('-') and not x.startswith(('-OUT:', '-PDB', '-IMPLIB:')))
            or x.lower().endswith(('.lib', '.obj'))]
    exe = os.path.join(out, 'NiceCrashGame64.exe')
    base = [trial.find_zig(), 'lld-link', *keep, '-OUT:' + exe, '-PDB:' + exe[:-4] + '.pdb',
            '/pdbaltpath:%_PDB%', '/MAP:' + exe[:-4] + '.map',
            '/force:multiple', '/errorlimit:0', '/demangle:no', '/BASE:' + a.base, '/DYNAMICBASE:NO',
            '/HIGHENTROPYVA:NO', *objs]

    # Pass 1: what nobody defines.
    r1 = subprocess.run(rsp(out, base), cwd=PORT, capture_output=True, text=True, errors='replace', creationflags=LOW)
    log1 = r1.stdout + r1.stderr
    open(os.path.join(out, 'pass1.log'), 'w', encoding='utf-8').write(log1)
    undef = sorted(set(re.findall(r'undefined symbol: (\S+)', log1)))
    refs = collections.defaultdict(set)  # symbol -> objects that use it
    for m in re.finditer(r'undefined symbol: (\S+)\n((?:>>> .*\n?)+)', log1):
        for o in re.findall(r'>>> referenced by (\S+?\.o)', m.group(2)):
            refs[m.group(1)].add(os.path.basename(o))

    # Who defines each missing symbol in the 32-bit build, and what link.py generated there.
    x86def, gen32 = {}, {}
    if os.path.exists(a.x86syms):
        j = json.load(open(a.x86syms))
        for o, s in j['objs'].items():
            for d in s['def']:
                x86def.setdefault(d, o)
    unres32 = os.path.join(os.path.dirname(a.x86syms), 'unresolved.tsv')
    if os.path.exists(unres32):
        for l in open(unres32, encoding='utf-8').read().splitlines()[1:]:
            p = l.split('\t')
            gen32[p[0]] = p
    bridges32 = {}
    b32 = os.path.join(os.path.dirname(a.x86syms), 'bridges.tsv')
    if os.path.exists(b32):
        bridges32 = {p[0]: p for p in (l.rstrip('\n').split('\t') for l in open(b32, encoding='utf-8')) if len(p) > 3}
    defined = set()  # what the x86_64 objects define: a plain name bridge needs its target there
    if bridges32:
        for o in objs:
            defined.update(coffsyms.read_syms(o)['def'])
    syms = classify.load_symbols()
    units = classify.load_splits()
    failed_units = {u for _, u in failed}
    # The main.dol swap runs come from the 32-bit link (build/stubs.s, link.py): they depend only on the DOL and the
    # source's declarations, so they are the same on x64. Without them every word table read from main.dol stays
    # big-endian (the CRC table first: 'res: Bad TOC crc on tocres.res'). Pointer words with a host function would
    # need that function's x64 address; the x64 link stops if the 32-bit table has any.
    dolfix, dolptr = [], []
    s32 = os.path.join(os.path.dirname(a.x86syms), 'stubs.s')
    if os.path.exists(s32):
        cur = None
        for l in open(s32, encoding='utf-8').read().splitlines():
            if l.startswith('_port_dolfix_table:'):
                cur = dolfix
            elif l.startswith('_port_dolptr_table:'):
                cur = dolptr
            elif cur is not None and l.strip().startswith('.long'):
                cur.append(l.strip()[len('.long'):].strip())
            elif cur is not None:
                cur = None
    dolptr = [x for x in dolptr if x != '0, 0']
    if dolptr:
        sys.exit('link64: the 32-bit main.dol pointer table has %d entries; link64 cannot place them yet' % len(dolptr))
    print('dol scalars from the 32-bit link: %d swap runs' % sum(1 for x in dolfix if x != '0, 0, 0'))

    rows = []
    for s in undef:
        xs = x86_name(s)
        leaf, scope = classify.itanium_leaf(xs)
        hit = syms.get(leaf)
        kind, addr, size, unit = '?', None, 0, '?'
        if hit:
            sec, addr, typ, size = hit
            kind = 'data' if typ == 'object' else 'func'
            unit = classify.unit_of(units, addr)
        definer = x86def.get(xs, '')
        dunit = re.sub(r'^rt_|\.o$', '', definer)
        if definer and (dunit in failed_units or os.path.splitext(dunit)[0] in {os.path.splitext(u)[0] for u in failed_units}):
            cause = 'unit-not-compiled'
            why = definer[:-2] if definer.endswith('.o') else definer
        elif xs in bridges32:
            cause, why = 'link.py-generated', 'MWCC-name bridge'
        elif xs in ('_port_dolfix_table', '_port_dolptr_table'):
            cause, why = 'link.py-generated', 'main.dol swap/pointer table'
        elif xs in gen32 and gen32[xs][7] in ('game-data', 'sdk-data') and addr and 0x80000000 <= addr < 0x81800000:
            cause, why = 'wii-data', '%s %s' % (gen32[xs][3], gen32[xs][4])
        elif kind == 'data' and addr and 0x80000000 <= addr < 0x81800000:
            cause, why = 'wii-data', unit
        elif definer:
            # Its 32-bit definer compiled for x86_64 too, but defines another spelling there: a C++ name whose
            # parameter types differ between 32 and 64 bits (size_t, ptrdiff_t, long in a declaration).
            cause, why = 'name-differs-on-64', definer[:-2] if definer.endswith('.o') else definer
        elif xs in gen32:
            cause, why = 'link.py-generated', 'stub in the 32-bit build (%s)' % gen32[xs][7]
        else:
            cause, why = 'other', unit
        rows.append((cause, s, kind, why, addr, size, sorted(refs.get(s, ()))[:4]))

    # Pass 2: stubs for all of them.
    asm, data, rodata = ['\t.text'], ['\t.bss'], ['\t.section .rdata,"dr"']
    bridged = []
    for i, (cause, s, kind, why, addr, size, _) in enumerate(rows):
        q = '"%s"' % s
        if s == 'port_dolfix_table' and dolfix:
            rodata += ['\t.balign 4', '\t.globl %s' % q, '%s:' % q] + ['\t.long ' + x for x in dolfix]
        elif s in ('port_dolfix_table', 'port_dolptr_table'):
            rodata += ['\t.balign 8', '\t.globl %s' % q, '%s:' % q, '\t.quad 0, 0, 0']
        elif kind == 'data' and addr and 0x80000000 <= addr < 0x81800000:
            data += ['\t.globl %s' % q, '\t.set %s, 0x%08X' % (q, addr)]
        elif kind == 'data':
            data += ['\t.balign 8', '\t.globl %s' % q, '%s:' % q, '\t.space %d' % max(size, 8)]
        else:
            # A C name whose definition has a C++ one (or an MWCC name): one calling convention on x64, so a jump.
            b = bridges32.get(x86_name(s))
            if b and b[3] == 'jump' and b[1][1:] in defined:
                asm += ['\t.globl %s' % q, '%s:' % q, '\tjmp "%s"' % b[1][1:]]
                bridged.append(s)
                continue
            rodata += ['Ln%d: .asciz "%s (%s)"' % (i, s.replace('"', ''), why.replace('"', ''))]
            asm += ['\t.globl %s' % q, '%s:' % q, '\tleaq Ln%d(%%rip), %%rcx' % i, '\tjmp port_unimpl']
    print('name bridges: %d (%s)' % (len(bridged), ', '.join(bridged)))
    so = os.path.join(out, 'stubs64.s')
    open(so, 'w').write('\n'.join(asm + data + rodata) + '\n')
    r = zig('cc', '-target', 'x86_64-windows-gnu', '-c', so, '-o', so[:-2] + '.o', cache=cache)
    if r.returncode:
        sys.exit('link64: stubs did not assemble:\n' + r.stderr[:3000])
    # Embed the game icon and UTF-8 manifest, as in the 32-bit link.
    icons = os.path.join(PORT, 'assets', 'icon')
    res = os.path.join(out, 'nicecrash.res')
    rr = subprocess.run([trial.find_zig(), 'rc', *version_defines(6), '/fo', res, os.path.join(icons, 'nicecrash.rc')],
                        cwd=icons, capture_output=True, text=True, errors='replace', creationflags=LOW)
    if rr.returncode:
        sys.exit('link64: icon/manifest resource not built:\n' + rr.stderr[:500])
    r2 = subprocess.run(rsp(out, base + [so[:-2] + '.o', res]), cwd=PORT, capture_output=True, text=True,
                        errors='replace', creationflags=LOW)
    log2 = r2.stdout + r2.stderr
    open(os.path.join(out, 'pass2.log'), 'w', encoding='utf-8').write(log2)
    errs = [l for l in log2.splitlines() if 'error:' in l]
    kinds = collections.Counter(re.sub(r'0x[0-9a-fA-F]+|\d+', 'N', re.sub(r'.*error: ', '', l))[:90] for l in errs)

    # The report.
    by = collections.defaultdict(list)
    for r_ in rows:
        by[r_[0]].append(r_)
    md = ['# 64-bit link trial (%s)' % os.path.basename(P), '',
          'Objects linked: %d (%d units still fail to compile and are left out). Image base %s, fixed, no ASLR.' %
          (len(objs), len(failed), a.base), '',
          '**Link with stubs: %s.** Pass 1 left %d symbols undefined; pass 2 linked with a stub for each.' %
          ('OK, %s written' % os.path.basename(exe) if r2.returncode == 0 else 'FAILED (%d errors)' % len(errs),
           len(undef)), '',
          '## Missing symbols by cause', '', '| Cause | Symbols |', '|---|---:|']
    for c in ('unit-not-compiled', 'name-differs-on-64', 'link.py-generated', 'wii-data', 'other'):
        md.append('| %s | %d |' % (c, len(by[c])))
    md += ['', '## Units whose symbols are missing (unit-not-compiled)', '']
    per = collections.Counter(r_[3] for r_ in by['unit-not-compiled'])
    md += ['- %s: %d' % (u, n) for u, n in per.most_common()]
    md += ['', '## link.py-generated (need x86_64 generators)', '']
    per = collections.Counter(r_[3] for r_ in by['link.py-generated'])
    md += ['- %s: %d' % (u, n) for u, n in per.most_common()]
    md += ['', '## name-differs-on-64 (first 60)', ''] + ['- `%s` defined by %s in the 32-bit build, used by %s' % (
        r_[1], r_[3], ', '.join(r_[6])) for r_ in by['name-differs-on-64'][:60]]
    md += ['', '## other (first 60)', ''] + ['- `%s` %s, used by %s' % (r_[1], r_[3], ', '.join(r_[6]))
                                              for r_ in by['other'][:60]]
    md += ['', '## Linker errors with every symbol stubbed (the real link blockers)', '']
    md += ['- %d x %s' % (n, k) for k, n in kinds.most_common(40)] or ['- none']
    md += ['', 'First lines:', '```'] + errs[:40] + ['```']
    open(os.path.join(out, 'BLOCKERS.md'), 'w', encoding='utf-8').write('\n'.join(md) + '\n')
    with open(os.path.join(out, 'missing.tsv'), 'w', encoding='utf-8') as f:
        f.write('cause\tsymbol\tkind\twhy\taddress\tsize\tused by\n')
        for r_ in rows:
            f.write('%s\t%s\t%s\t%s\t%s\t%s\t%s\n' % (r_[0], r_[1], r_[2], r_[3], '%08X' % r_[4] if r_[4] else '',
                                                    r_[5], ','.join(r_[6])))
    print('undefined %d (%s); pass 2 %s, %d linker errors; report %s' % (
        len(undef), ', '.join('%s %d' % (c, len(by[c])) for c in by), 'OK' if r2.returncode == 0 else 'FAILED',
        len(errs), os.path.join(out, 'BLOCKERS.md')))


if __name__ == '__main__':
    main()
