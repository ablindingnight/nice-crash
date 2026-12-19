"""Route A trial: compile-check every excite-truck/src/game unit for 32-bit x86 Windows with zig.

Read-only on the decomp. Each job gets its own zig local cache (parallel zig processes race on a shared one).
Usage: python trial.py [--jobs N] [--only a.cpp,b.cpp] [--obj]   (--obj: compile to .o instead of -fsyntax-only)
Writes out/<unit>.log and out/summary.tsv (unit, errors, first error).
"""
import concurrent.futures, glob, os, re, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
PORT = os.path.normpath(os.path.join(HERE, '..', '..'))
# A Git Bash path such as /c/Users/... in a zig cache variable reaches zig unchanged and becomes C:\c\Users\...:
# turn it into a Windows path first.
for _k in ('ZIG_GLOBAL_CACHE_DIR', 'ZIG_LOCAL_CACHE_DIR'):
    _v = os.environ.get(_k, '')
    if re.match(r'^/[A-Za-z]/', _v):
        os.environ[_k] = _v[1].upper() + ':' + _v[2:]

sys.path.insert(0, HERE)
import decomp  # noqa: E402
ET = decomp.root()  # the pinned decomp snapshot (tools/gametrial/decomp.py)
OUT = os.path.join(HERE, 'out')
SHIM = os.path.join(PORT, 'shim', 'include')



_BTE = None


def bte_dirs():
    """The decomp builds with `-ir include/revolution/BTE` (MWCC searches every subfolder); the Broadcom headers the
    game's WPAD/KPAD headers now pull in (bt_target.h -> data_types.h) need the same, searched last."""
    global _BTE
    if _BTE is None:
        # Built in a local and published whole: compile threads call this concurrently, and a thread that saw a
        # half-filled global compiled rjoy.cpp without these folders ('data_types.h' not found, 2026-12-09).
        root = os.path.join(PORT, 'build', 'gamesrc', 'include', 'revolution', 'BTE')
        dirs = []
        for d, _, fs in sorted(os.walk(root)):
            if any(f.endswith('.h') for f in fs):
                dirs += ['-idirafter', d]
        _BTE = dirs
    return _BTE


_UNITDEF = None


def unit_defines(base):
    """Per-unit -D flags from the decomp's configure.py extra_cflags (rjoy/sysconfig: REVOLUTION and the SDK
    variant, which the BTE/SC headers they include test)."""
    global _UNITDEF
    if _UNITDEF is None:
        import re
        defs = {}  # as bte_dirs: filled locally, then published
        cfg = os.path.join(ET, 'configure.py')
        if os.path.exists(cfg):
            for m in re.finditer(r'"game/([\w.]+)",[^\n]*?extra_cflags=\[([^\]]*)\]', open(cfg, encoding='utf-8').read()):
                defs[m.group(1)] = re.findall(r'"(-D\w+(?:=\w+)?)"', m.group(2))
        _UNITDEF = defs
    return _UNITDEF.get(base, [])


def find_zig():
    if os.environ.get('ZIG') and os.path.exists(os.environ['ZIG']):  # the launcher's bundled zig (tester package)
        return os.environ['ZIG']
    for p in os.environ.get('PATH', '').split(os.pathsep):
        z = os.path.join(p, 'zig.exe')
        if os.path.exists(z):
            return z
    g = glob.glob(os.path.expandvars(r'%LOCALAPPDATA%\Microsoft\WinGet\Packages\zig.zig*\*\zig.exe'))
    return g[0]


# Compile game (and SDK) code with clang's Cygwin x86 triple while using zig's MinGW headers and libraries:
#  - C++ methods are cdecl (MinGW's i386 default is thiscall). `this` becomes the first stack argument, as it is
#    the first register argument on PowerPC, so the decomp's hand-written vtables of free functions and its
#    per-unit virtual declarations with differing parameter lists keep working.
#  - Bitfields are packed GCC/SysV style (as MWCC does), not MS style; doubles stay 8-aligned.
# The macros put the MinGW view back (_WIN32, __MINGW32__) for the system headers.
HOST_TRIPLE = ['-Xclang', '-triple', '-Xclang', 'i686-pc-windows-cygnus', '-U__CYGWIN__', '-U__CYGWIN32__',
               '-U__unix__', '-U__unix', '-Uunix', '-D_WIN32', '-DWIN32', '-D__MINGW32__',
               '-D_LIBCPP_HAS_THREAD_API_WIN32', '-Wno-macro-redefined']


def _path_maps():
    """No paths of the building PC in the exe (__FILE__ in assertion texts, debug info): the user folder becomes ~ and
    this checkout becomes port, in both slash styles. Clang applies the last matching map, so the checkout comes last."""
    out = []
    for frm, to in ((os.path.expanduser('~'), '~'), (PORT, 'port')):
        for f in {frm, frm.replace('\\', '/'), frm.replace('/', '\\')}:
            out.append('-ffile-prefix-map=%s=%s' % (f, to))
    return out


PATH_MAPS = _path_maps()
HOST_TRIPLE = HOST_TRIPLE + PATH_MAPS  # every compile of the game, SDK, HOME menu and MP3 units passes these

# C files the decomp compiles with `#pragma cplusplus on` sections: build them as C++.
CXX_C_FILES = set()


def flags_for(src):
    if os.path.basename(src) in CXX_C_FILES:
        return ['c++', ['-std=gnu++11', '-x', 'c++']]
    if src.endswith('.c'):
        return ['cc', ['-std=gnu99', '-Wno-implicit-function-declaration']]  # C89-style calls (radmemset16)
    return ['c++', ['-std=gnu++11']]


def run(zig, src, obj):
    b = os.path.basename(src)
    mode, std = flags_for(src)
    cache = os.path.join(PORT, 'build', 'zigcache')
    env = dict(os.environ, ZIG_LOCAL_CACHE_DIR=cache)
    out = ['-c', '-o', os.path.join(OUT, 'obj', b + '.o')] if obj else ['-fsyntax-only']
    cmd = [zig, mode, '-target', 'x86-windows-gnu', *HOST_TRIPLE, *std, *out, '-w', '-ferror-limit=100', '-O1', '-g',
           '-fno-sanitize=all', '-fno-strict-aliasing', '-fwrapv', '-fno-omit-frame-pointer',
           # Non-void functions that fall off the end (UICustom::Slot68): PPC returns whatever r3/f1 holds; clang
           # would treat the path as unreachable and run into the next function.
           '-fno-strict-return'] + (['-fno-exceptions'] if mode == 'c++' else []) + os.environ.get('PORT_CFLAGS', '').split() + [
           '-I', SHIM, '-I', os.path.join(PORT, 'build', 'gamesrc', 'include'), '-I', os.path.join(ET, 'include'), '-I', os.path.join(PORT, 'build', 'gamesrc'), '-I', os.path.join(ET, 'src'),
           *bte_dirs(), *unit_defines(b), '-include', os.path.join(SHIM, 'port_prefix.h'), src]
    p = subprocess.run(cmd, env=env, cwd=PORT, capture_output=True, text=True, errors='replace',
                       creationflags=0x08000000)
    log = p.stdout + p.stderr
    open(os.path.join(OUT, b + '.log'), 'w', encoding='utf-8').write(log)
    # zig always reports "failed to rename ... .obj" when only checking syntax (no object written): not a compile error.
    errs = [e for e in re.findall(r' error: (.*)', log) if not e.startswith('failed to rename')]
    return b, len(errs), errs[0] if errs else ''


def main():
    jobs, only, obj, prep = 6, None, False, True
    a = sys.argv[1:]
    while a:
        x = a.pop(0)
        if x == '--jobs': jobs = int(a.pop(0))
        elif x == '--only': only = set(a.pop(0).split(','))
        elif x == '--obj': obj = True
        elif x == '--noprep': prep = False  # debugging: keep hand edits in build/gamesrc
    os.makedirs(os.path.join(OUT, 'obj'), exist_ok=True)
    if prep:
        subprocess.run([sys.executable, '-I', os.path.join(HERE, 'prep.py')], check=True)
    srcs = sorted(glob.glob(os.path.join(PORT, 'build', 'gamesrc', 'game', '*.c*')))
    if only:
        srcs = [s for s in srcs if os.path.basename(s) in only]
    zig = find_zig()
    res = []
    with concurrent.futures.ThreadPoolExecutor(jobs) as ex:
        for r in ex.map(lambda s: run(zig, s, obj), srcs):
            res.append(r)
    res.sort(key=lambda r: (r[1] == 0, -r[1], r[0]))
    if not only:
        with open(os.path.join(OUT, 'summary.tsv'), 'w', encoding='utf-8') as f:
            for r in res:
                f.write('%s\t%d\t%s\n' % r)
    clean = sum(1 for r in res if r[1] == 0)
    print('units %d, clean %d, with errors %d' % (len(res), clean, len(res) - clean))


if __name__ == '__main__':
    main()
