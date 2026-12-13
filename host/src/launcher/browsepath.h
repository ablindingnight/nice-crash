// Path handling for the launcher's file chooser (browse.cpp), apart so it can be tested (tools/tests).
#pragma once
#include <string>

namespace browse {

// The folder above d, or "" for the list of drives. Always shorter than d, so walking up ends.
inline std::wstring ParentDir(const std::wstring& d) {
    if (d.size() <= 3) return L"";  // "C:\"
    size_t cut = d.find_last_of(L"\\/");
    if (cut == std::wstring::npos || cut <= 1) return L"";  // a bare name; "\\server"
    return cut == 2 ? d.substr(0, 3) : d.substr(0, cut);
}

// d, or the nearest folder above it that is there ("" if none). '/' works like '\'.
template <class IsDir>
std::wstring NearestDir(std::wstring d, IsDir isDir) {
    for (auto& c : d)
        if (c == L'/') c = L'\\';
    while (d.size() > 3 && d.back() == L'\\') d.pop_back();
    while (!d.empty() && !isDir(d)) {
        std::wstring up = ParentDir(d);
        d = up.size() < d.size() ? up : L"";
    }
    return d;
}

}  // namespace browse
