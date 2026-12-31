"""The DLLs a Windows program imports, read from its PE import tables (normal and delay-load). No tools needed.

    python -I tools/package/peimports.py EXE [EXE ...]          prints each program's imports
    python -I tools/package/peimports.py --dtk EXE              exit 1 unless EXE passes the disc reader's rule

The disc reader's rule (make_package.py runs it on the packaged dtk.exe): it may import only DLLs that every
Windows 10/11 has, so a fresh PC can read a disc image (2026-12-31: decomp-toolkit's own build needed
VCRUNTIME140.dll and stopped new players at CAN'T READ). Allowed are kernel32, ntdll, bcryptprimitives, the
api-ms-win-core-* sets, and the Universal C Runtime's api-ms-win-crt-* sets, which are part of Windows 10/11 and
which our own launcher, importer and games import too. Anything else fails, Microsoft's Visual C++ runtime
(vcruntime*, msvcp*, concrt*, vcomp*) and MinGW's DLLs (libgcc_s*, libwinpthread*, libstdc++*) included.
"""
import struct, sys

DTK_ALLOWED = {'kernel32.dll', 'ntdll.dll', 'bcryptprimitives.dll'}
DTK_ALLOWED_PREFIXES = ('api-ms-win-core-', 'api-ms-win-crt-')


def imports(path):
    """Lower-case DLL names the program at path imports, normal and delay-load; ValueError if it isn't a PE file."""
    b = open(path, 'rb').read()
    if b[:2] != b'MZ':
        raise ValueError('%s: not a Windows program' % path)
    pe = struct.unpack_from('<I', b, 0x3c)[0]
    if b[pe:pe + 4] != b'PE\0\0':
        raise ValueError('%s: not a Windows program' % path)
    nsec = struct.unpack_from('<H', b, pe + 6)[0]
    osz = struct.unpack_from('<H', b, pe + 20)[0]
    opt = pe + 24
    dd = opt + (96 if struct.unpack_from('<H', b, opt)[0] == 0x10b else 112)  # data directories, PE32 or PE32+
    secs = []
    for i in range(nsec):
        s = opt + osz + 40 * i
        vs, va, rs, raw = struct.unpack_from('<IIII', b, s + 8)
        secs.append((va, max(vs, rs), raw))

    def off(rva):
        for va, size, raw in secs:
            if va <= rva < va + size:
                return rva - va + raw
        return None

    names = []
    for index, step, name_at in ((1, 20, 12), (13, 32, 4)):  # import directory, delay-load import directory
        rva = struct.unpack_from('<I', b, dd + 8 * index)[0]
        o = off(rva) if rva else None
        while o is not None:
            n = struct.unpack_from('<I', b, o + name_at)[0]
            if not n:
                break
            no = off(n)
            names.append(b[no:b.index(b'\0', no)].decode('ascii', 'replace').lower())
            o += step
    return sorted(set(names))


def dtk_problems(path):
    """The imports of path that break the disc reader's rule (empty if it passes)."""
    return [n for n in imports(path) if n not in DTK_ALLOWED and not n.startswith(DTK_ALLOWED_PREFIXES)]


def main(argv):
    if argv[:1] == ['--dtk'] and len(argv) == 2:
        bad = dtk_problems(argv[1])
        print('%s: %s' % (argv[1], 'imports only DLLs every Windows 10/11 has' if not bad
                          else 'imports DLLs a fresh Windows may lack: ' + ', '.join(bad)))
        return 1 if bad else 0
    if not argv or argv[0].startswith('-'):
        print(__doc__)
        return 2
    for p in argv:
        print('%s: %s' % (p, ' '.join(imports(p))))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
