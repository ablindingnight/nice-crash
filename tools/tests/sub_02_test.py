"""Exercise real WIC reads and writes with simulated active code pages and synthetic pixels.
Run on Windows with python -I tools/tests/sub_02_test.py and Zig on PATH.
"""
from pathlib import Path
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[2]
source = (ROOT / "sdk/texpack.cpp").read_text(encoding="utf-8")


def span(first, after):
    start = source.index(first)
    return source[start:source.index(after, start)]


code = r"""
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincodec.h>
#include <cstdio>
#include <string>
#include <vector>
using u32 = unsigned;
using u8 = unsigned char;
static UINT page;
static int Convert(UINT cp, DWORD flags, LPCSTR s, int n, LPWSTR out, int size) {
    return MultiByteToWideChar(cp == CP_ACP ? page : cp, flags, s, n, out, size);
}
#define MultiByteToWideChar Convert
""" + span("IWICImagingFactory* Wic()", "}  // namespace") + span(
    "bool host_save_png(", "std::string texpack_name(") + r"""
static bool Dump(const std::string& path, const std::vector<u8>& rgba, int w, int h) {
""" + span("    if (!SavePng(", " fprintf(stderr,").rstrip() + r"""
        return false;
    return true;
}
static bool Check(UINT cp, const char* path, const wchar_t* expected) {
    page = cp;
    const std::vector<u8> pixel{12, 35, 156, 255};
    if (!Dump(path, pixel, 1, 1) || GetFileAttributesW(expected) == INVALID_FILE_ATTRIBUTES) return false;
    std::vector<u8> out;
    u32 w = 0, h = 0;
    return LoadPng(path, out, &w, &h) && w == 1 && h == 1 && out == pixel;
}
int main() {
    if (!Check(1252, "plain.png", L"plain.png")) return 1;
    if (!Check(1252, "caf\xe9.png", L"caf\u00e9.png")) return 2;
    if (!Check(65001, "th\xc3\xa9.png", L"th\u00e9.png")) return 3;
    if (!Check(932, "\x93\xfa.png", L"\u65e5.png")) return 4;
    page = 1252;
    u8 px[] = {7, 8, 9, 255};
    if (!host_save_png("shot-\xe6\x97\xa5.png", px, 1, 1)) return 5;
    return GetFileAttributesW(L"shot-\u65e5.png") == INVALID_FILE_ATTRIBUTES ? 6 : 0;
}
"""

with tempfile.TemporaryDirectory() as folder:
    src = Path(folder) / "test.cpp"
    src.write_text(code, encoding="utf-8")
    for arch in ("x86", "x86_64"):
        exe = src.with_name(arch + ".exe")
        subprocess.run(["zig", "c++", "-std=c++17", "-target", arch + "-windows-gnu",
                        "-O1", "-g0", src, "-lole32", "-lwindowscodecs", "-o", exe], check=True)
        case = Path(folder) / arch
        case.mkdir()
        subprocess.run([exe], cwd=case, timeout=10, check=True)
        print(arch, "passed")
