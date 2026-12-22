"""Exercise the actual mapped-buffer allocator without a GL context or game data.

From the port root: python -I build/low.py python -I tools/tests/gxring_test.py
Requires Zig on PATH. Set CXX to use another C++17 compiler instead.
"""
import os
from pathlib import Path
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[2]
HARNESS = r"""
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <vector>

using GLuint = unsigned;
using INT_PTR = intptr_t;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

// The consumer sees writes only when a wait forces pending draws to finish.
// Snapshot at submission, then compare against live memory at consumption.
struct Draw {
    unsigned char* address;
    std::vector<unsigned char> snapshot;
};
static std::deque<Draw> pending;
static unsigned submitted, consumed, leaves, waits, deletes;

static void* s_fence(unsigned, unsigned) {
    ++leaves;
    return reinterpret_cast<void*>(uintptr_t(submitted) + 1);
}
static void consume(unsigned through) {
    while (consumed < through) {
        CHECK(!pending.empty());
        const auto& d = pending.front();
        CHECK(!std::memcmp(d.address, d.snapshot.data(), d.snapshot.size()));
        ++consumed;
        pending.pop_front();
    }
}
static unsigned s_wait(void* handle, unsigned, unsigned long long) {
    ++waits;
    consume(static_cast<unsigned>(reinterpret_cast<uintptr_t>(handle) - 1));
    return 0x911c;  // GL_CONDITION_SATISFIED
}
static void s_del(void*) { ++deletes; }
static void glFinish() { CHECK(false); }  // all fences in this test succeed
#include "gxsync.h"

@RING@

int main() {
    Ring ring{};
    ring.size = 32u << 20;
    const size_t q = ring.size / 4;
    for (size_t i = 0; i <= ring.size / 128; ++i) {
        CHECK(ring.Take(128, 32) == INT_PTR(i * 128 % ring.size));
        CHECK(leaves == i * 128 / q);
    }
    CHECK(leaves == 4 && waits == 1 && deletes == 1);
    for (int i = 1; i <= 4; ++i) {
        for (int delta = -1; delta <= 1; ++delta) {
            if (i == 4 && delta == 1) continue;
            Ring edge{};
            edge.size = ring.size;
            edge.at = i * q + delta;
            const unsigned before = leaves;
            const auto expected = INT_PTR(edge.at % edge.size);
            CHECK(edge.Take(1, 1) == expected);
            CHECK(leaves == before + (delta == 0));
        }
    }

    unsigned char data[4096]{};
    Ring small{};
    small.size = sizeof data;
    CHECK(small.Take(1024, 1) == -1);
    CHECK(small.Take(1, 0) == -1);
    CHECK(small.Take(SIZE_MAX, 4) == -1);
    CHECK(small.at == 0);
    for (unsigned i = 0; i < 50000; ++i) {
        // Include non-dividing strides and long stretches that hit every edge.
        const size_t stride = i % 1024 < 512 ? 32 : 24 + 8 * (i % 9);
        const size_t n = stride * (i % 1024 < 512 ? 4 : 1 + i % 8);
        const size_t at = small.at;
        CHECK(small.Take(0, stride) == -1 && small.at == at);
        const auto offset = small.Take(n, stride);
        CHECK(offset >= 0 && offset + n <= small.size && offset % stride == 0);
        CHECK(offset / 1024 == (offset + n - 1) / 1024);
        auto* p = data + offset;
        std::memset(p, i % 251, n);
        pending.push_back({p, {p, p + n}});
        ++submitted;
    }
    consume(submitted);
    CHECK(pending.empty());
    std::puts("PASS: exact wrap, adjacent offsets, invalid sizes, 50000 delayed draws");
}
"""


def main():
    source = (ROOT / "sdk/gxtev.cpp").read_text(encoding="utf-8")
    start = source.index("struct Ring {")
    end = source.index("\n};", start) + 3
    build = ROOT / "build"
    build.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=build) as tmp:
        cpp = Path(tmp) / "ring.cpp"
        exe = Path(tmp) / "check.exe"
        cpp.write_text(HARNESS.replace("@RING@", source[start:end]), encoding="utf-8")
        compiler = [os.environ["CXX"]] if "CXX" in os.environ else ["zig", "c++", "-target", "x86-windows-gnu"]
        subprocess.run([*compiler, "-std=c++17", "-O2", "-I", str(ROOT / "sdk"), str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
