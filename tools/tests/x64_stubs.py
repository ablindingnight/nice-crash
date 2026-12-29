"""The 64-bit build doesn't count as linked when a function the game calls was filled with a stub (tools/x64check.py).

    python -I tools/tests/x64_stubs.py

Made-up lists of the kind tools/gametrial/link64.py writes (missing.tsv): the stubs every good build has pass; a port
function among them, or a name that differs on 64-bit, is named. No build is made. Exit 0 when every case holds.
"""
import os
import sys
import tempfile

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import x64check  # noqa: E402

HEAD = 'cause\tsymbol\tkind\twhy\taddress\tsize\tused by\n'
GOOD = [
    'link.py-generated\tAXGetLpfCoefs\tfunc\tstub in the 32-bit build (sdk-code)\t80033BD0\t188\t',
    'link.py-generated\tport_dolfix_table\t?\tmain.dol swap/pointer table\t\t0\truntime_dolload.cpp.o',
    'link.py-generated\t__dt__5ThingFv\t?\tMWCC-name bridge\t\t0\t',
    'other\tWinMain\t?\t?\t\t0\tlibmingw32.lib(crtexewin.o',
]
CASES = {  # name: (rows, the symbols that must be named)
    'good build': (GOOD, []),
    'empty list': ([], []),
    'a port function the commit lacks': (GOOD + ['other\tport_repair_banner\t?\t?\t\t0\tgame_rmemcard.cpp.o'], ['port_repair_banner']),
    'a name that differs on 64-bit': (GOOD + ['name-differs-on-64\t_Z3FoomPv\tfunc\tsdk_nand.cpp\t\t0\tgame_x.cpp.o'], ['_Z3FoomPv']),
    'a unit that did not compile': (['unit-not-compiled\tBar\tfunc\tgame_bar.cpp\t80001000\t8\t'] + GOOD, ['Bar']),
}


def main():
    bad = 0
    with tempfile.TemporaryDirectory() as d:
        for name, (rows, want) in CASES.items():
            p = os.path.join(d, 'missing.tsv')
            with open(p, 'w', encoding='utf-8') as f:
                f.write(HEAD + ''.join(r + '\n' for r in rows))
            got = x64check.unexpected_stubs(p)
            ok = got == want
            bad += not ok
            print('%-4s %-36s %s' % ('ok' if ok else 'FAIL', name, got))
    print('%d failed' % bad)
    return int(bool(bad))


if __name__ == '__main__':
    sys.exit(main())
