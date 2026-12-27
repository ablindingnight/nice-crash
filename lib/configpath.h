// Long config names, including the staging suffix, can exceed the limits of ANSI file calls.
// Keep the ordinary short-path code and the writer's same-directory replace semantics.
#pragma once
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <string>

namespace configpath {
inline std::wstring FullWide(const std::string& path) {
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.c_str(), -1, nullptr, 0);
    if (!n) return {};
    std::wstring w(n, 0);
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.c_str(), -1, &w[0], n)) return {};
    w.resize(n - 1);
    for (auto& c : w) if (c == L'/') c = L'\\';
    if (w.compare(0, 4, L"\\\\?\\") == 0 || w.compare(0, 4, L"\\\\.\\") == 0) return w;
    DWORD len = GetFullPathNameW(w.c_str(), 0, nullptr, nullptr);
    if (!len) return {};
    std::wstring full(len, 0);
    DWORD got = GetFullPathNameW(w.c_str(), len, &full[0], nullptr);
    if (!got || got >= len) return {};
    full.resize(got);
    return full;
}
inline std::string FullUtf8(const std::string& path) {
    auto w = FullWide(path);
    if (w.empty()) return path;
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (!n) return path;
    std::string s(n, 0);
    if (!WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &s[0], n, nullptr, nullptr)) return path;
    s.resize(n - 1);
    return s;
}
inline std::wstring Extended(const std::string& path) {
    auto full = FullWide(path);
    if (full.empty() || full.compare(0, 4, L"\\\\?\\") == 0 || full.compare(0, 4, L"\\\\.\\") == 0) return full;
    return full.compare(0, 2, L"\\\\") == 0 ? L"\\\\?\\UNC\\" + full.substr(2) : L"\\\\?\\" + full;
}
inline FILE* Open(const std::string& p, const char* mode) {
    if (p.size() < 240) return fopen(p.c_str(), mode);
    std::wstring w = Extended(p);
    if (w.empty()) return nullptr;
    std::wstring m(mode, mode + strlen(mode));
    return _wfopen(w.c_str(), m.c_str());
}
inline bool Missing(const std::string& p) {
    DWORD a;
    if (p.size() < 240) a = GetFileAttributesA(p.c_str());
    else {
        std::wstring w = Extended(p);
        if (w.empty()) return false;
        a = GetFileAttributesW(w.c_str());
    }
    DWORD e = GetLastError();
    return a == INVALID_FILE_ATTRIBUTES && (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND);
}
inline bool Replace(const std::string& tmp, const std::string& path) {
    DWORD flags = MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH;
    if (tmp.size() < 240) return MoveFileExA(tmp.c_str(), path.c_str(), flags) != 0;
    auto a = Extended(tmp), b = Extended(path);
    return !a.empty() && !b.empty() && MoveFileExW(a.c_str(), b.c_str(), flags);
}
// Moves a file to a name that is not taken (fails with ERROR_ALREADY_EXISTS rather than replacing it).
inline bool MoveNew(const std::string& from, const std::string& to) {
    if (from.size() < 240 && to.size() < 240) return MoveFileExA(from.c_str(), to.c_str(), 0) != 0;
    auto a = Extended(from), b = Extended(to);
    return !a.empty() && !b.empty() && MoveFileExW(a.c_str(), b.c_str(), 0);
}
inline void Discard(const std::string& tmp) {
    if (tmp.size() < 240) DeleteFileA(tmp.c_str());
    else if (auto w = Extended(tmp); !w.empty()) DeleteFileW(w.c_str());
}
}  // namespace configpath
