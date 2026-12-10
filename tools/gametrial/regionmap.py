"""PAL (REXP01) and Japan (REXJ01) discs: where the data the port reads from main.dol sits in their main.dol.

The port reads a few hundred runs of the USA main.dol's data at their USA addresses (runtime/dolload.cpp): the
DUMP_DATA tables, the MP3 and HOME-menu tables, a few constants. The PAL and Japan discs carry a revised build whose
data sits elsewhere (and whose pointers point elsewhere). This tool, run on a PC that has all three main.dol files,
finds each run in the other build and writes runtime/regionmap.inc: for each build, copies (USA address <- that
build's address, length), pointer words (the USA address the word must hold) and, for the one table the revised build
no longer has (the name-entry keyboard, now drawn differently there), the layout spelled out below. Only addresses and
lengths are written, never bytes from a DOL; every run is checked: rebuilding the USA view from the other DOL must give
the USA bytes exactly.

    python tools/gametrial/regionmap.py            regenerate (needs the three main.dol files, see DOLS)
    python tools/gametrial/regionmap.py --check    (link.py) every run the current build reads is in the map

The DOL paths default to the unpacked discs next to the repo; set NICECRASH_DOL_USA / _PAL / _JPN to override.
"""
import bisect, os, re, struct, sys

HERE = os.path.dirname(os.path.abspath(__file__))
PORT = os.path.normpath(os.path.join(HERE, '..', '..'))
B = os.path.join(PORT, 'build')
OUT = os.path.join(PORT, 'runtime', 'regionmap.inc')
TOP = os.path.normpath(os.path.join(PORT, '..'))
DOLS = {'USA': ('REXE01', 'Excite Truck Entire Disc'), 'PAL': ('REXP01', 'Excite Truck PAL Entire Disc'),
        'JPN': ('REXJ01', 'Excite Truck Japan Entire Disc')}
ULO, UHI = 0x802ED060, 0x80565240  # the USA data image

# The name-entry keyboard (keyboard.cpp gKeyboardKeys, 5 rows of 16 {label, kind, width}): the revised build has no
# such table, so the USA layout is written out here and checked against the USA DOL when the map is generated.
KEYBOARD_ADDR, KEYBOARD_STRINGS = 0x803428B0, 0x8055BD68
KEYBOARD_ROWS = [list('1234567890'), [c + c.upper() for c in 'abcdefghij'], [c + c.upper() for c in 'klmnopqrst'],
                 [c + c.upper() for c in 'uvwxyz'] + list(',.!?'), [('', 2, 3), ('', 4, 2), ('', 4, 5)]]


def dol_path(region):
    return os.environ.get('NICECRASH_DOL_' + region) or os.path.join(TOP, DOLS[region][1], 'DATA', 'sys', 'main.dol')


class Dol:
    def __init__(self, path):
        d = open(path, 'rb').read()
        offs, addrs, sizes = (struct.unpack('>18I', d[i:i + 72]) for i in (0, 72, 144))
        self.d = d
        self.secs = [(addrs[i], offs[i], sizes[i]) for i in range(7, 18) if sizes[i]]
        self.sig = [(addrs[i], sizes[i]) for i in range(7, 18)]

    def read(self, addr, n):
        for a, o, s in self.secs:
            if a <= addr and addr + n <= a + s:
                return self.d[o + addr - a:o + addr - a + n]
        return None

    def word(self, addr):
        b = self.read(addr, 4)
        return None if b is None else struct.unpack('>I', b)[0]

    def cstr(self, a, cap=512):
        out = b''
        while len(out) < cap:
            b = self.read(a + len(out), 1)
            if b is None: return None
            if b == b'\0': return out
            out += b
        return None


def needed_runs():
    """[(name, usa addr, size)] the current build reads: DUMP_DATA manifests, swap runs and asm-only labels."""
    out = []
    def tsv(p):
        if os.path.exists(p):
            for l in open(p, encoding='utf-8'):
                f = l.rstrip('\n').split('\t')
                if len(f) >= 3 and re.fullmatch(r'[0-9A-Fa-f]{8}', f[1]): out.append((f[0], int(f[1], 16), int(f[2], 16)))
    tsv(os.path.join(B, 'gamesrc', 'dumptables.tsv'))
    for part in ('mp3', 'hbm', 'game'):
        tsv(os.path.join(B, 'dumptables', part + '.tsv'))
    stubs = open(os.path.join(B, 'stubs.s'), encoding='utf-8').read()
    fix = stubs.split('_port_dolfix_table:', 1)[1] if '_port_dolfix_table:' in stubs else ''
    for m in re.finditer(r'\.long 0x([0-9A-F]{8}), (\d+), (\d+)', fix):
        out.append(('swap@' + m.group(1), int(m.group(1), 16), int(m.group(2))))
    for m in re.finditer(r'\.set "?([^",]+)"?, 0x([0-9A-Fa-f]{8})\b', stubs):
        a = int(m.group(2), 16)
        if ULO <= a < UHI: out.append((m.group(1), a, 4))
    best = {}
    for n, a, s in out:  # one entry per address, the largest
        if a not in best or s > best[a][2]: best[a] = (n, a, s)
    return [best[a] for a in sorted(best)]


def keyboard_words(usa):
    """{usa addr: word} for the keyboard table and {usa addr: bytes} for its labels, from KEYBOARD_ROWS."""
    words, strs, sp = {}, {}, KEYBOARD_STRINGS
    empty = None
    for r, row in enumerate(KEYBOARD_ROWS):
        for c in range(16):
            at = KEYBOARD_ADDR + (r * 16 + c) * 12
            if c >= len(row):
                for k in range(3): words[at + 4 * k] = 0
                continue
            lab, kind, width = (row[c], 1, 1) if isinstance(row[c], str) else row[c]
            if lab == '' and empty is not None: p = empty
            else:
                p = sp; strs[p] = lab.encode() + b'\0'; sp += (len(lab) + 4) // 4 * 4
                if lab == '': empty = p
            words[at], words[at + 4], words[at + 8] = p, kind, width
    for a, w in words.items():
        if usa.word(a) != w: raise SystemExit('regionmap: KEYBOARD_ROWS no longer matches the USA DOL at %08X' % a)
    for a, s in strs.items():
        if usa.read(a, len(s)) != s: raise SystemExit('regionmap: keyboard label at %08X differs' % a)
    return words, strs


def place(usa, other, runs, log):
    """copies [(usa, src, n)], words {usa addr: value}, problems"""
    blob = b''.join(other.d[o:o + s] for a, o, s in other.secs)
    starts, acc = [], 0
    for a, o, s in other.secs: starts.append((acc, a, s)); acc += s
    def addr_of(i):
        for st, a, s in starts:
            if st <= i < st + s: return a + i - st
    def usec(a):
        for i, (sa, o, s) in enumerate(usa.secs):
            if sa <= a < sa + s: return i
        return -1
    info = {}
    for name, addr, size in runs:
        ub = usa.read(addr, size)
        if ub is None: raise SystemExit('regionmap: %s %08X+%X is not in the USA data' % (name, addr, size))
        mask, pat, k = set(), b'', 0
        while k < size:
            if (addr + k) % 4 == 0 and k + 4 <= size and ULO <= struct.unpack('>I', ub[k:k + 4])[0] < UHI:
                mask.add(k); pat += b'....'; k += 4; continue
            pat += re.escape(ub[k:k + 1]); k += 1
        hits = []
        if len(mask) * 4 < size:
            for m in re.compile(pat, re.S).finditer(blob):
                a = addr_of(m.start())
                if a is not None and a % 4 == addr % 4: hits.append(a)
                if len(hits) > 40: break
        info[name] = (addr, size, mask, hits)
    def owner(u):
        for m, v in info.items():
            if v[0] <= u < v[0] + v[1]: return m
    placed = {n: v[3][0] - v[0] for n, v in info.items() if len(v[3]) == 1}
    def neighbours(addr):
        pl = sorted((info[m][0], s) for m, s in placed.items() if info[m][0] != addr)
        k = bisect.bisect_right([a for a, _ in pl], addr) - 1
        return [pl[j] for j in range(k - 3, k + 5) if 0 <= j < len(pl)]
    for _ in range(4):  # ambiguous plain runs: the hit nearest the neighbours' shift (same section)
        for n, (addr, size, mask, hits) in info.items():
            if n in placed or not hits: continue
            near = [x for x in neighbours(addr) if usec(x[0]) == usec(addr)]
            if near:
                s0 = min(near, key=lambda x: abs(x[0] - addr))[1]
                placed[n] = min(hits, key=lambda h: abs(h - addr - s0)) - addr
    def score(n, s):  # pointer words that point at the same thing in both builds
        addr, size, mask, hits = info[n]
        ob = other.read(addr + s, size)
        if ob is None: return -1
        good = 0
        for k in mask:
            u, p = usa.word(addr + k), struct.unpack('>I', ob[k:k + 4])[0]
            m = owner(u)
            if u == p: good += 1
            elif m in placed: good += u + placed[m] == p
            else:
                a, b = usa.read(u, 8), other.read(p, 8)
                good += a is not None and a == b
        return good
    for _ in range(3):  # pointer tables, again after each pass (they point at each other)
        for n, (addr, size, mask, hits) in info.items():
            if not mask: continue
            cands = set(h - addr for h in hits[:40])
            for _a, s0 in neighbours(addr): cands.update(range(s0 - 0x800, s0 + 0x800, 4))
            if not cands: continue
            best = max(sorted(cands), key=lambda s: score(n, s))
            if score(n, best) == len(mask): placed[n] = best
    copies, words, problems = [], {}, []
    for n, (addr, size, mask, hits) in info.items():
        if n not in placed:
            problems.append('%s %08X+%X: not found' % (n, addr, size)); continue
        s = placed[n]
        copies.append((addr, addr + s, size))
        for k in sorted(mask):
            u, p = usa.word(addr + k), other.word(addr + s + k)
            if u == p: continue
            words[addr + k] = u
            m = owner(u)
            if m is not None:
                if m not in placed or u + placed[m] != p: problems.append('%s+%X: pointer to %s does not line up' % (n, k, m))
                continue
            su, so = usa.cstr(u), other.cstr(p)
            if su is None or su != so:
                problems.append('%s+%X -> %08X: not the same string' % (n, k, u)); continue
            copies.append((u, p, len(su) + 1))
    return copies, words, problems


def merge(copies):
    out = []
    for u, p, n in sorted(set(copies)):
        if out and out[-1][0] + out[-1][2] >= u and out[-1][1] - out[-1][0] == p - u:
            e = max(out[-1][0] + out[-1][2], u + n); out[-1] = (out[-1][0], out[-1][1], e - out[-1][0])
        else: out.append((u, p, n))
    return out


def generate():
    usa = Dol(dol_path('USA'))
    runs = needed_runs()
    kb_words, kb_strs = keyboard_words(usa)
    kb_lo, kb_hi = KEYBOARD_ADDR, KEYBOARD_ADDR + 5 * 16 * 12
    runs = [r for r in runs if not (kb_lo <= r[1] < kb_hi)]
    lines = ['// Generated by tools/gametrial/regionmap.py: where the data the port reads from the USA main.dol sits in the',
             '// PAL and Japan main.dol. Addresses and lengths only (no bytes from any DOL); see that tool for how it is checked.',
             '// Keyboard: the name-entry layout written out in regionmap.py (the revised build has no such table).', '']
    for k, a in enumerate(sorted(kb_strs)):
        lines.append('static const char kRegionKbLabel%d[] = "%s";' % (k, kb_strs[a][:-1].decode()))
    lines.append('static const RegionBytes kRegionKeyboard[] = {')
    lines += ['    {0x%08X, %d, kRegionKbLabel%d},' % (a, len(kb_strs[a]), k) for k, a in enumerate(sorted(kb_strs))]
    lines += ['    {0, 0, nullptr}};', '']
    dols = []
    for region in ('PAL', 'JPN'):
        other = Dol(dol_path(region))
        copies, words, problems = place(usa, other, runs, print)
        words.update(kb_words)
        # the check: the USA view rebuilt from this DOL equals the USA bytes, byte for byte
        img = {}
        for u, p, n in copies:
            b = other.read(p, n)
            for i in range(n): img[u + i] = b[i]
        for a, w in words.items():
            for i, c in enumerate(struct.pack('>I', w)): img[a + i] = c
        for a, s in kb_strs.items():
            for i, c in enumerate(s): img[a + i] = c
        diff = sum(1 for a, c in img.items() if usa.read(a, 1)[0] != c)
        missing = sum(1 for _n, a, s in needed_runs() for i in range(s) if a + i not in img)
        copies = merge(copies)
        print('%s %s: %d runs, %d copies, %d words, %d bytes, %d differ, %d missing, %d problems'
              % (region, DOLS[region][0], len(runs) + 1, len(copies), len(words), len(img), diff, missing, len(problems)))
        for p in problems[:20]: print('   ', p)
        if problems or diff or missing: raise SystemExit('regionmap: %s is not complete; nothing written' % region)
        t = region.lower()
        lines.append('static const RegionCopy kRegionCopies_%s[] = {' % t)
        lines += ['    {0x%08X, 0x%08X, 0x%X},' % c for c in copies] + ['    {0, 0, 0}};']
        lines.append('static const RegionWord kRegionWords_%s[] = {' % t)
        lines += ['    {0x%08X, 0x%08X},' % (a, words[a]) for a in sorted(words)] + ['    {0, 0}};']
        dols.append('    {"%s", {%s}, kRegionCopies_%s, kRegionWords_%s, kRegionKeyboard},' % (
            DOLS[region][0], ', '.join('{0x%08X, 0x%X}' % s for s in other.sig), t, t))
    lines += ['', 'static const RegionDol kRegionDols[] = {'] + dols + ['    {nullptr, {}, nullptr, nullptr, nullptr}};', '']
    lines.append('// Covered USA ranges (regionmap.py --check): ' + str(len(runs) + 1) + ' runs')
    for _n, a, s in sorted(runs + [('keyboard', kb_lo, kb_hi - kb_lo)], key=lambda r: r[1]):
        lines.append('// cover %08X %X' % (a, s))
    open(OUT, 'w', encoding='utf-8', newline='\n').write('\n'.join(lines) + '\n')
    print('wrote', os.path.relpath(OUT, PORT))


def check():
    """Every run the current build reads is covered by the committed map (no DOL needed)."""
    if not os.path.exists(OUT):
        return ['runtime/regionmap.inc is missing']
    cover = [(int(a, 16), int(s, 16)) for a, s in re.findall(r'// cover ([0-9A-F]{8}) ([0-9A-F]+)', open(OUT).read())]
    starts = [a for a, _ in cover]
    bad = []
    for n, a, s in needed_runs():
        k = bisect.bisect_right(starts, a) - 1
        if k < 0 or a + s > cover[k][0] + cover[k][1]:
            bad.append('%s %08X+%X' % (n, a, s))
    return bad


if __name__ == '__main__':
    if '--check' in sys.argv:
        bad = check()
        for b in bad[:20]: print('regionmap: not covered:', b)
        sys.exit(1 if bad else 0)
    generate()
