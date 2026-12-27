// A physical line can span many reads. Never parse a continuation as a new key or section.
// Either the caller receives the whole file or it must discard its temporary results.
#pragma once
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

namespace inilines {
// What Read made of the file. Refused: the content itself (a zero byte or Ctrl-Z, more than the limits): it will never read.
// IoError: the read failed (a scanner, a disk hiccup): worth trying again, nothing wrong with the file.
enum Result { Ok = 0, Refused = 1, IoError = 2 };
constexpr size_t MaxBytes = 32u * 1024 * 1024;
constexpr size_t MaxLines = 131072;
// Never publish a rewrite which crosses the reader's limits (spacing, header or a new section).
inline bool Fits(const std::string& text) {
    return text.size() <= MaxBytes && text.find_first_of("\0\x1A", 0, 2) == std::string::npos &&
           size_t(std::count(text.begin(), text.end(), '\n')) + (!text.empty() && text.back() != '\n') <= MaxLines;
}
template<class Add>
Result Read(FILE* file, Add add) {
    char buf[8192];
    std::string line;
    size_t bytes = 0, lines = 0;
    auto emit = [&] {
        if (!lines && line.compare(0, 3, "\xEF\xBB\xBF") == 0) line.erase(0, 3);
        while (!line.empty() && line.back() == '\r') line.pop_back();
        add(line);
        line.clear();
        ++lines;
    };
    while (size_t n = fread(buf, 1, sizeof buf, file)) {
        // Bound both long values and many tiny lines. A rejected settings file cannot be merged over.
        bytes += n;
        if (bytes > MaxBytes || memchr(buf, 0, n) || memchr(buf, 0x1A, n)) return Refused;
        const char* end = buf + n;
        for (const char* p = buf; p < end;) {
            if (lines >= MaxLines) return Refused;
            const char* nl = (const char*)memchr(p, '\n', end - p);
            line.append(p, (nl ? nl : end) - p);
            if (!nl) break;
            emit();
            p = nl + 1;
        }
    }
    if (ferror(file)) return IoError;
    if (!line.empty()) emit();
    return Ok;
}
}  // namespace inilines
