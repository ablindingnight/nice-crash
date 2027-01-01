"""64-bit progress meter: compile (never link, never run) everything that goes into NiceCrashGame.exe for x86_64
Windows and, as the baseline, for 32-bit x86, with the warnings that expose pointer-size trouble.

  python -I tools/probe64/probe.py OUTDIR [--jobs 2] [--only game,sdk,hbm,mp3,host] [--arch x86,x64] [--nolayout]

It reuses the port's own build scripts (trial.py, sdkbuild.py, hbmbuild.py, mp3build.py) for sources and flags,
and only changes the target, the warning switches and the output folder. Then: python -I tools/probe64/report.py OUTDIR

Needs: the pinned decomp snapshot (decomp.py) and, for the MP3 decoder, build/mp3src/include (written by a normal
build). Results: OUTDIR/<arch>/<group>/<unit>.log, OUTDIR/<arch>/results.json, OUTDIR/<arch>/layouts.json.
"""
import argparse, concurrent.futures, glob, json, os, re, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
PORT = os.path.normpath(os.path.join(HERE, '..', '..'))
sys.path.insert(0, os.path.join(PORT, 'tools', 'gametrial'))
import decomp, hbmbuild, mp3build, sdkbuild, trial  # noqa: E402,E401

LOW = 0x08000000 | 0x00004000  # no window, below-normal priority

# The 64-bit variant: MinGW's own x86_64 ABI. The 32-bit build borrows the Cygwin triple (methods cdecl); x64 has one
# calling convention so that is not needed, and x86_64-cygwin would make `long` 8 bytes. -mno-ms-bitfields keeps the
# GCC/MWCC bitfield packing the Cygwin triple gave.
X64_TRIPLE = ['-D_WIN32', '-DWIN32', '-D_LIBCPP_HAS_THREAD_API_WIN32', '-Wno-macro-redefined', '-mno-ms-bitfields']

WARNINGS = ['-Wno-everything'] + ['-W' + w for w in (
    'pointer-to-int-cast', 'void-pointer-to-int-cast', 'int-to-pointer-cast', 'int-to-void-pointer-cast',
    'pointer-to-enum-cast', 'shorten-64-to-32', 'int-conversion', 'incompatible-pointer-types',
    'implicit-function-declaration', 'format')]
DIAG = ['-ferror-limit=0', '-fno-caret-diagnostics', '-fno-color-diagnostics']


# The HOME button library keeps game addresses in u32 (callback arguments, its pointer asserts): every one of them
# points into game memory, which a 64-bit build keeps at the Wii addresses (Option L), so the cut to 32 bits loses
# nothing. Clang makes such casts an error unless Microsoft extensions are on; they stay warnings in the log.
# The helpers that go back from number to pointer use uintptr_t (hbmbuild.py PTR_HELPERS).
X64_HBM = ['-fms-extensions']


def adapt(cmd, arch, extra):
    """A build script's compiler command, retargeted."""
    out, i = [], 0
    while i < len(cmd):
        a = cmd[i]
        if a == '-w' or a.startswith('-ferror-limit') or a == '-g':
            i += 1
            continue
        if arch == 'x64':
            if a == '-target':
                out += ['-target', 'x86_64-windows-gnu', *X64_TRIPLE]
                i += 2
                continue
            if a == '-Xclang' and cmd[i + 1] in ('-triple', 'i686-pc-windows-cygnus'):
                i += 2
                continue
            if a in ('-U__CYGWIN__', '-U__CYGWIN32__', '-U__unix__', '-U__unix', '-Uunix', '-D__MINGW32__'):
                i += 1
                continue
        out.append(a)
        i += 1
    return out + DIAG + extra


def capture(fn):
    """Run a build script's compile function without compiling; return its command and environment."""
    got = {}
    real = subprocess.run

    def fake(cmd, **kw):
        got['cmd'], got['env'] = list(cmd), kw.get('env')
        raise StopIteration

    subprocess.run = fake
    try:
        fn()
    except StopIteration:
        pass
    finally:
        subprocess.run = real
    return got['cmd'], got['env']


def host_sources():
    """The list link.py builds (runtime, sdk, three lib files)."""
    srcs = glob.glob(os.path.join(PORT, 'runtime', '*.cpp')) + glob.glob(os.path.join(PORT, 'sdk', '*.cpp'))
    return sorted(srcs + [os.path.join(PORT, 'lib', f) for f in ('portconfig.cpp', 'texture.cpp', 'settings.cpp')])


def jobs_list(groups, zig, scratch):
    """[(group, unit name, source path, thunk that builds the 32-bit command)]"""
    jobs = []
    trial.OUT = scratch  # capture() lets nothing be written, but keep the scripts' paths out of the tree anyway
    sdkbuild.OBJ = hbmbuild.OBJ = scratch
    if 'game' in groups:
        for s in sorted(glob.glob(os.path.join(PORT, 'build', 'gamesrc', 'game', '*.c*'))):
            jobs.append(('game', os.path.basename(s), s, lambda s=s: trial.run(zig, s, True)))
    if 'sdk' in groups:
        for lib in sdkbuild.LIBS:
            for s in sorted(glob.glob(os.path.join(sdkbuild.OUT, 'src', 'RVL_SDK', lib, '*.c'))):
                jobs.append(('sdk', os.path.basename(s), s, lambda s=s: sdkbuild.compile_one(zig, s)))
    if 'hbm' in groups:
        for tree, unit in hbmbuild.units():
            jobs.append(('hbm', hbmbuild.obj_name(tree, unit), os.path.join(hbmbuild.tree_root(tree), unit),
                         lambda t=tree, u=unit: hbmbuild.compile_one(zig, t, u, False)))
    if 'mp3' in groups:
        d = os.path.join(decomp.root(), 'src', 'sdk_mp3')
        inc = os.path.join(mp3build.SRC, 'include', 'sdk_mp3')
        for s in sorted(glob.glob(os.path.join(d, '*.c'))):
            src = mp3build.prepared(s, meter=True)
            cmd = [zig, 'cc', '-target', 'x86-windows-gnu', *trial.HOST_TRIPLE, '-std=gnu99', '-O2', '-fno-sanitize=all',
                   '-fno-strict-aliasing', '-fwrapv', '-c', '-I', d, '-I', inc, src, '-o', 'x.o']  # as mp3build.main
            jobs.append(('mp3', os.path.basename(s), src, lambda c=cmd: subprocess.run(c, env=dict(os.environ))))
    if 'host' in groups:
        for s in host_sources():
            rel = os.path.relpath(s, PORT)
            cmd = [zig, 'c++', '-target', 'x86-windows-gnu', '-std=c++17', '-O2', '-fno-omit-frame-pointer', '-c',
                   '-I', 'lib', '-I', 'sdk', '-fno-sanitize=all', '-Werror=return-type', *trial.PATH_MAPS, rel, '-o', 'x.o']  # as link.py
            jobs.append(('host', rel.replace(os.sep, '_'), s, lambda c=cmd: subprocess.run(c, env=dict(os.environ))))
    return jobs


def parse_layouts(text):
    """-fdump-record-layouts-complete -> {record name: [sizeof, {field: offset}]}"""
    out = {}
    for blk in text.split('*** Dumping AST Record Layout')[1:]:
        lines = blk.strip('\n').split('\n')
        head = re.match(r'\s*0 \| (?:struct|class|union) (.*)$', lines[0])
        size = re.search(r'\[sizeof=(\d+)', blk)
        if not head or not size:
            continue
        fields = {}
        for l in lines[1:]:
            m = re.match(r'\s*(\d+)(?::[\d-]+)? \|   (\S.*)$', l)  # direct members only
            if m:
                fields[m.group(2).split()[-1]] = int(m.group(1))
        out[head.group(1).strip()] = [int(size.group(1)), fields]
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('out')
    ap.add_argument('--jobs', type=int, default=2)
    ap.add_argument('--only', default='game,sdk,hbm,mp3,host')
    ap.add_argument('--arch', default='x86,x64')
    ap.add_argument('--extra', default='', help='more compiler flags, space separated')
    ap.add_argument('--tag', default='', help='suffix for the result folder')
    ap.add_argument('--nolayout', action='store_true')
    ap.add_argument('--noprep', action='store_true')
    ap.add_argument('--layoutonly', action='store_true')
    a = ap.parse_args()
    out = os.path.abspath(a.out)
    groups = a.only.split(',')
    os.makedirs(out, exist_ok=True)
    if not a.noprep:
        subprocess.run([sys.executable, '-I', os.path.join(PORT, 'tools', 'gametrial', 'prep.py')], check=True,
                       capture_output=True, creationflags=LOW)
        sdkbuild.prep()
        hbmbuild.prep()
        os.makedirs(mp3build.SRC, exist_ok=True)
    zig = trial.find_zig()
    jobs = jobs_list(groups, zig, os.path.join(out, 'scratch'))
    os.makedirs(os.path.join(out, 'scratch', 'obj'), exist_ok=True)
    # Commands are captured one at a time (capture swaps subprocess.run), then run in parallel.
    cmds = [(g, u, src, *capture(thunk)) for g, u, src, thunk in jobs]

    for arch in a.arch.split(','):
        name = arch + a.tag

        def compile_one(job, layout):
            g, u, src, cmd, env = job
            d = os.path.join(out, name, g)
            os.makedirs(d, exist_ok=True)
            c = adapt(cmd, arch, WARNINGS + a.extra.split() + (X64_HBM if arch == 'x64' and g == 'hbm' else []))
            o = c.index('-o')
            del c[o:o + 2]
            if '-fsyntax-only' in c:
                c.remove('-fsyntax-only')
            if layout:  # -c stays: without it zig goes on to link, building its C/C++ libraries first
                if '-c' not in c:
                    c.append('-c')
                c += ['-fsyntax-only', '-Xclang', '-fdump-record-layouts-complete']
            else:
                c += ['-o', os.path.join(d, u + '.o')]
            env = dict(env or os.environ, ZIG_LOCAL_CACHE_DIR=os.path.join(out, 'zigcache', name, g, u))
            p = subprocess.run(c, env=env, cwd=PORT, capture_output=True, text=True, errors='replace',
                               creationflags=LOW)
            if layout:
                return parse_layouts(p.stdout)
            log = p.stdout + p.stderr
            open(os.path.join(d, u + '.log'), 'w', encoding='utf-8').write(log)
            ok = p.returncode == 0 and os.path.exists(os.path.join(d, u + '.o'))
            return {'group': g, 'unit': u, 'src': src, 'ok': ok}

        with concurrent.futures.ThreadPoolExecutor(a.jobs) as ex:
            if not a.layoutonly:
                res = list(ex.map(lambda j: compile_one(j, False), cmds))
                json.dump(res, open(os.path.join(out, name, 'results.json'), 'w'), indent=1)
                print('%s: %d units, %d compile, %d fail' % (name, len(res), sum(r['ok'] for r in res),
                                                             sum(not r['ok'] for r in res)), flush=True)
            if not a.nolayout:
                layouts = {}
                for g, recs in zip((c[0] for c in cmds), ex.map(lambda j: compile_one(j, True), cmds)):
                    for k, v in recs.items():
                        layouts.setdefault(g + '::' + k, v)
                json.dump(layouts, open(os.path.join(out, name, 'layouts.json'), 'w'))
                print('%s: %d record layouts' % (name, len(layouts)), flush=True)


if __name__ == '__main__':
    main()
