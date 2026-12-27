// Persistence diagnostics. Pass fixed labels only, never a path, key or value.
#pragma once
#include <windows.h>
#include <cerrno>
#include <cstdio>

namespace persist {
// The game has inherited or redirected stderr. The GUI launcher installs its
// own log writer at startup, before starting worker threads.
inline void (*sink)(const char*) = nullptr;

struct Error {
    const char* step = nullptr;
    DWORD code = 0;
    const char* domain = "win32";
    explicit operator bool() const { return step != nullptr; }
};
inline Error Crt(const char* step) {
    return {step, DWORD(errno ? errno : EIO), "errno"};
}
inline bool Report(const char* kind, Error e) {
    // The launcher's log itself consults settings and resolves the profile.
    static thread_local bool reporting;
    if (reporting) return false;
    reporting = true;
    DWORD last = GetLastError();
    int saved = errno;
    char line[192];
    snprintf(line, sizeof line, "[%s] %s failed (%s=%lu)", kind, e.step, e.domain, e.code);
    if (sink) sink(line);
    else fprintf(stderr, "%s\n", line);
    errno = saved;
    SetLastError(last);
    reporting = false;
    return false;
}
// A plain line for the player's log, by the same route as Report. Never a full path: a file's own name at most.
inline void Note(const char* line) {
    static thread_local bool noting;
    if (noting) return;
    noting = true;
    DWORD last = GetLastError();
    int saved = errno;
    if (sink) sink(line);
    else fprintf(stderr, "%s\n", line);
    errno = saved;
    SetLastError(last);
    noting = false;
}
inline bool Missing(DWORD e) { return e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND; }
}  // namespace persist
