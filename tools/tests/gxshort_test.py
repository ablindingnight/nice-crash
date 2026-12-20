"""Compare the actual short vertex path with the general loop, offline.

From the port root: python -I build/low.py python -I tools/tests/gxshort_test.py
Requires Zig on PATH. Set CXX to use another C++17 compiler.
"""
import os
from pathlib import Path
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[2]
HARNESS = r"""
#include <cstdio>
#include <cstdlib>
#include <cstring>
using u8 = unsigned char;
using u32 = unsigned;
static u32 g_reuse = 1;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "draw %d line %d: %s\n", t, __LINE__, #x); std::exit(1); } } while (0)

@SHORT@

static Seen reference[512];
static int General(int count, const u8* data, u8* runAt, unsigned* remap, unsigned first, int bytes) {
    struct { int size; } L{bytes};
    int written = 0;
    const bool reuse = true;
@MASK@
    @LOOP@
        @COPY@
        ++written;
    }
    return written;
}

static unsigned Next() {
    static unsigned seed = 37;
    return seed = seed * 1103515245u + 12345;
}

int main() {
    unsigned first = 0, total = 0, hits = 0;
    u8 input[4 * 256 + 16], a[sizeof input], b[sizeof input];
    unsigned ai[256], bi[256];
    for (int t = 0; t < 100000; ++t) {
        if (t % 37 == 0) {
            ++g_reuse;
            first = 0;
        }
        int size = 1 + t % 4, count = 1 + (Next() >> 24);
        if (t % 10 < 5) count = 3 + t % 5;
        if (t % 199 == 0) count = 256;
        for (int j = 0; j < count; ++j) {
            unsigned x = Next();
            if (j % 3 == 2) memcpy(input + j * size, input + (j - 2) * size, size);
            else memcpy(input + j * size, &x, size);
        }
        memset(input + size * count, 0xd5, 16);
        memset(a, 0x31, sizeof a);
        memset(b, 0x59, sizeof b);
        if (t % 31 == 0) {
            // Same epoch and low word, different upper word. Must miss.
            u32 key = 0;
            memcpy(&key, input, size);
            u32 h = key * 0x9E3779B1u;
            int i = (h ^ h >> 15) >> 6 & 511;
            reference[i] = g_seen[i] = {{key, 0, 1, 0}, g_reuse, 42};
        }
        int n = General(count, input, a, ai, first, size);
        auto run = size == 1 ? ShortRun<1> : size == 2 ? ShortRun<2> : size == 3 ? ShortRun<3> : ShortRun<4>;
        int m = run(count, input, b, bi, first);
        CHECK(n == m);
        CHECK(!memcmp(ai, bi, count * sizeof(unsigned)));
        CHECK(!memcmp(a, b, n * size));
        CHECK(b[n * size] == 0x59);
        CHECK(!memcmp(reference, g_seen, sizeof reference));
        total += count;
        hits += count - n;
        first += n;
    }
    std::printf("PASS: 100000 draws, %u vertices, %u hits, indices, bytes and reuse table match\n", total, hits);
}
"""


def harness(source):
    def between(start, end):
        pos = source.index(start)
        return source[pos:source.index(end, pos)].rstrip()

    short = between("struct Seen {", "// What one vertex")
    mask = between("    u32 keyMask[4];", "    Vtx v;")
    loop = between("for (int n = 0; n < count; n++, data += L.size)", "        if (defer && gpuTL) {")
    copy = between("if (reuse) memcpy(runAt, k, 16);", "            if (rowsWanted) {")
    return (HARNESS.replace("@SHORT@", short).replace("@MASK@", mask)
            .replace("@LOOP@", loop.replace("g_seen", "reference")).replace("@COPY@", copy))


def main():
    source = (ROOT / "sdk/gxvertex.inc").read_text(encoding="utf-8")
    build = ROOT / "build"
    build.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=build) as tmp:
        cpp = Path(tmp) / "short.cpp"
        exe = Path(tmp) / "check.exe"
        cpp.write_text(harness(source), encoding="utf-8")
        compiler = [os.environ["CXX"]] if "CXX" in os.environ else ["zig", "c++", "-target", "x86-windows-gnu"]
        subprocess.run([*compiler, "-std=c++17", "-O2", str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
