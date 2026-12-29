"""Test the enhanced movie path using empty files, simulated code pages and a stand-in reader.
Run on Windows with python -I tools/tests/sub_10_test.py and Zig on PATH.
"""
from pathlib import Path
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[2]
source = (ROOT / "sdk/movie.cpp").read_text(encoding="utf-8")


def span(first, after):
    start = source.index(first)
    return source[start:source.index(after, start)]


code = r"""
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string>

static UINT page;
static int Convert(UINT cp, DWORD flags, LPCSTR s, int n, LPWSTR out, int size) {
    return MultiByteToWideChar(cp == CP_ACP ? page : cp, flags, s, n, out, size);
}
#define MultiByteToWideChar Convert
""" + span("std::wstring Wide(", "bool Open(Replacement&") + r"""
// Record the name passed to Media Foundation and open a placeholder with that exact wide path.
static std::wstring received;
static HRESULT MFCreateSourceReaderFromURL(const wchar_t* name, void*, void**) {
    received = name;
    HANDLE h = CreateFileW(name, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return E_FAIL;
    CloseHandle(h);
    return S_OK;
}
static bool Check(UINT cp, const std::string& path, const wchar_t* expected) {
    page = cp;
    HANDLE file = CreateFileW(expected, GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    CloseHandle(file);
    struct { void* reader; } r{};
    void* at = nullptr;
""" + span("    HRESULT hr = MFCreateSourceReaderFromURL(", "    at->Release();") + r"""
    return SUCCEEDED(hr) && received == expected;
}
int main() {
    if (!Check(1252, "plain.mp4", L"plain.mp4")) return 1;
    if (!Check(1252, "caf\xe9.mp4", L"caf\u00e9.mp4")) return 2;
    if (!Check(65001, "th\xc3\xa9.mp4", L"th\u00e9.mp4")) return 3;
    if (!Check(932, "\x93\xfa.mp4", L"\u65e5.mp4")) return 4;
    // A valid UTF-8 sequence can mean two characters in the active code page.
    if (!Check(1252, "\xc3\xa9.mp4", L"\u00c3\u00a9.mp4")) return 5;
    return 0;
}
"""

with tempfile.TemporaryDirectory() as folder:
    src = Path(folder) / "test.cpp"
    src.write_text(code, encoding="utf-8")
    for arch in ("x86", "x86_64"):
        exe = src.with_name(arch + ".exe")
        subprocess.run(["zig", "c++", "-std=c++17", "-target", arch + "-windows-gnu",
                        "-O1", "-g0", src, "-o", exe], check=True)
        case = Path(folder) / arch
        case.mkdir()
        subprocess.run([exe], cwd=case, timeout=10, check=True)
        print(arch, "passed")
