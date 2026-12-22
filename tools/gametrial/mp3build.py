"""Compile the decomp's matched SDK MP3 decoder (src/sdk_mp3, the TMCCMP3* API) for the host.

The SD-card custom soundtrack (game/sdmp3.cpp) decodes with it; on the PC the "SD card" is a music folder
(sdk/vfmusic.cpp). The decoder's constant tables are not in the decomp: its tools/mp3/gentables.py generates them
from main.dol (NICECRASH_DOL or dump.ini) into build/mp3src/include/sdk_mp3; we then keep only each table's name,
type and shape there (dumptables.rewrite_generated): the tables are read from the player's main.dol at run time
(runtime/dolload.cpp), so the compiled objects carry no DOL data. Nothing from the DOL is stored in the port repo.

Usage: python mp3build.py  -> build/mp3obj/*.o, logs next to them
"""
import glob, os, re, shutil, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
PORT = os.path.normpath(os.path.join(HERE, '..', '..'))
# A Git Bash path such as /c/Users/... in a zig cache variable reaches zig unchanged and becomes C:\c\Users\...:
# turn it into a Windows path first.
for _k in ('ZIG_GLOBAL_CACHE_DIR', 'ZIG_LOCAL_CACHE_DIR'):
    _v = os.environ.get(_k, '')
    if re.match(r'^/[A-Za-z]/', _v):
        os.environ[_k] = _v[1].upper() + ':' + _v[2:]

SRC = os.path.join(PORT, 'build', 'mp3src')
OBJ = os.path.join(PORT, 'build', 'mp3obj')
sys.path.insert(0, HERE)
import trial  # noqa: E402
import decomp  # noqa: E402
ET = decomp.root()

# Changes to the decoder for the PC: (file, old, new), each must match exactly once.
# A damaged MP3 (or another file renamed to .mp3) can have window switching on with the illegal block type 0. The decoder
# then treats the block as a normal one but never set its third Huffman table: a stray value from the stack picks the
# table, which can crash. Such a frame is refused with the decoder's own error 17 (BLOCKTYPE_ERR); sdmp3.cpp's loop logs
# it and goes on with the next frame, as for the decoder's other errors.
FIXES = [('mp3decode.c',
          """                block_type[gr][ch] = MP3_GetBits(d->input_bytes, buf, 2, &d->input_bitpos);
""",
          """                block_type[gr][ch] = MP3_GetBits(d->input_bytes, buf, 2, &d->input_bitpos);
                if (block_type[gr][ch] == 0) {
                    return 17;
                }
""")]


# The meter builds both targets from one source. Keep the ordinary x86 build
# on its original paths. Both levels of the DOL table are unsigned Wii addresses.
METER_FIXES = [
    ('mp3dec.h', '    u16** nodes;', '''#if defined(_WIN64) || defined(__LP64__)
    u32 nodes;
#else
    u16** nodes;
#endif'''),
    ('mp3layer3.c', '#include "mp3layer3_tables.inc"', '''#include "mp3layer3_tables.inc"
_Static_assert(sizeof(gMp3HuffmanPairTables[0]) == 4, "DOL HuffTable stride");'''),
    ('mp3layer3.c', '        u16 e = t->nodes[node][(bits >> shift) & mask];',
     '''#if defined(_WIN64) || defined(__LP64__)
        const u32* nodes = (const u32*)(__UINTPTR_TYPE__)t->nodes;
        const u16* row = (const u16*)(__UINTPTR_TYPE__)nodes[node];
        u16 e = row[(bits >> shift) & mask];
#else
        u16 e = t->nodes[node][(bits >> shift) & mask];
#endif'''),
]


def wide_dequant(source):
    """Keep the large-coefficient product wide through the gain shift on both PC targets."""
    header = '#include "mp3dequant_tables.inc"'
    if source.count(header) != 1:
        sys.exit('mp3build: missing or repeated dequantizer table include')
    # Long and short blocks each occur in the ordinary and mixed paths. Match all four
    # or fail preparation so a new pin cannot silently leave one path uncorrected.
    for adjust, exponent in [('e -= 8', 'e'), ('e2 = e - 8', 'e2')]:
        block = f'''{adjust};
t = (s32)(((s64)p * r) >> 8);
if ({exponent} < 20) {{
    t <<= 20 - {exponent};
}} else {{
    t >>= {exponent} - 20;
}}'''
        pattern = r'(?m)^([ ]*)' + r'\n\1'.join(re.escape(line) for line in block.splitlines())
        source, n = re.subn(pattern, r'\1t = PortScaleLarge(p, r, e);', source)
        if n != 2:
            sys.exit(f'mp3build: expected two large-coefficient shifts for {exponent}, found {n}')
    return source.replace(header, header + '''

/* The product can still exceed 32 bits after the first shift. Retain that
 * rounding step, then scale by 20 - (e - 8). The caller applies the sign. */
static inline s32 PortScaleLarge(s32 gain, s32 power, u16 e) {
    s64 value = ((s64)gain * power) >> 8;
    if (value <= 0) return 0;
    if (e >= 28) {
        if (e - 28 >= 63) return 0;
        value >>= e - 28;
    } else {
        if (value > (0x7fffffff >> (28 - e))) return 0x7fffffff;
        value <<= 28 - e;
    }
    return value > 0x7fffffff ? 0x7fffffff : (s32)value;
}''')


def prepared(path, meter=False):
    """The source to compile: the decomp's file, or a copy in build/mp3src with FIXES applied."""
    b = os.path.basename(path)
    t = open(path, encoding='utf-8', newline='').read().replace('\r\n', '\n')
    todo = [f for f in (FIXES + METER_FIXES if meter else FIXES) if f[0] == b]
    if b == 'mp3dequant.c':
        t = wide_dequant(t)
    elif not todo:
        return path
    for _, old, new in todo:
        if t.count(old) != 1:
            sys.exit('mp3build: a fix for %s matches %d times, not once' % (b, t.count(old)))
        t = t.replace(old, new)
    folder = os.path.join(SRC, 'meter') if meter else SRC
    if meter:
        os.makedirs(folder, exist_ok=True)
        if b == 'mp3layer3.c':
            prepared(os.path.join(os.path.dirname(path), 'mp3dec.h'), meter=True)
    out = os.path.join(folder, b)
    open(out, 'w', encoding='utf-8', newline='\n').write(t)
    return out


def player_dol():
    dol = os.environ.get('NICECRASH_DOL')
    if not dol:
        ini = os.path.join(os.environ.get('LOCALAPPDATA', ''), 'NiceCrash', 'dump.ini')
        if os.path.exists(ini):
            for line in open(ini, encoding='utf-8'):
                if line.startswith('dol='):
                    dol = line[4:].strip()
    if not dol or not os.path.exists(dol):
        sys.exit("mp3build: the decoder tables need the player's main.dol (NICECRASH_DOL or dump.ini)")
    return dol


def gen_tables():
    """gentables.py reads orig/REXE01/sys/main.dol relative to its working directory: give it a private one."""
    tool = os.path.join(ET, 'tools', 'mp3', 'gentables.py')
    work = os.path.join(PORT, 'build', 'mp3gen')
    dol_dst = os.path.join(work, 'orig', 'REXE01', 'sys', 'main.dol')
    os.makedirs(os.path.dirname(dol_dst), exist_ok=True)
    src_dol = player_dol()
    if not os.path.exists(dol_dst) or os.path.getsize(dol_dst) != os.path.getsize(src_dol):
        shutil.copyfile(src_dol, dol_dst)
    sym_dst = os.path.join(work, 'config', 'REXE01', 'symbols.txt')  # it also reads the symbol list there
    os.makedirs(os.path.dirname(sym_dst), exist_ok=True)
    shutil.copyfile(os.path.join(ET, 'config', 'REXE01', 'symbols.txt'), sym_dst)
    out = os.path.join(SRC, 'include', 'sdk_mp3')
    os.makedirs(out, exist_ok=True)
    r = subprocess.run([sys.executable, '-I', tool, out], cwd=work, capture_output=True, text=True,
                       creationflags=0x08000000)
    if r.returncode:
        sys.exit('mp3build: gentables failed:\n' + r.stdout[-2000:] + r.stderr[-2000:])
    # Keep the names and shapes, drop the bytes: each table becomes a view at its Wii address, filled from the
    # player's main.dol at run time (dumptables.py, runtime/dolload.cpp). The exe carries no DOL data.
    import dumptables
    tables = []
    for f in sorted(glob.glob(os.path.join(out, '*.inc'))):
        t = open(f, encoding='utf-8').read()
        t2, found = dumptables.rewrite_generated(t, os.path.basename(f))
        open(f, 'w', encoding='utf-8', newline='\n').write(t2)
        tables += found
    dumptables.write_runs('mp3', tables)
    return out


def main():
    src_dir = os.path.join(ET, 'src', 'sdk_mp3')
    srcs = sorted(glob.glob(os.path.join(src_dir, '*.c')))
    if not srcs:
        sys.exit('mp3build: no src/sdk_mp3 in the pinned decomp')
    inc = gen_tables()
    os.makedirs(OBJ, exist_ok=True)
    zig = trial.find_zig()
    bad = 0
    for s in srcs:
        b = os.path.basename(s)
        o = os.path.join(OBJ, 'mp3_' + b + '.o')
        cmd = [zig, 'cc', '-target', 'x86-windows-gnu', *trial.HOST_TRIPLE, '-std=gnu99', '-O2', '-g', '-w',
               '-fno-sanitize=all', '-fno-strict-aliasing', '-fwrapv', '-c', '-I', src_dir, '-I', inc, prepared(s), '-o', o]
        p = subprocess.run(cmd, cwd=PORT, capture_output=True, text=True, errors='replace', creationflags=0x08000000,
                           env=dict(os.environ, ZIG_LOCAL_CACHE_DIR=os.path.join(PORT, 'build', 'zigcache')))
        log = p.stdout + p.stderr
        open(os.path.join(OBJ, b + '.log'), 'w', encoding='utf-8').write(log)
        if p.returncode:
            bad += 1
            print('mp3build: %s failed: %s' % (b, (re.findall(r' error: (.*)', log) or [log[-300:]])[0]))
    print('mp3 decoder              %d of %d units' % (len(srcs) - bad, len(srcs)))
    return 1 if bad else 0


def objects():
    return sorted(glob.glob(os.path.join(OBJ, '*.o')))


if __name__ == '__main__':
    sys.exit(main())
