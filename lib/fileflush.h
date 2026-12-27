// Call after fflush and before closing a staged file. An unsupported flush is different from a failed write.
#pragma once
#include <windows.h>
#include <io.h>
#include <cstdio>

inline bool FileFlushOK(BOOL flushed, const char* path) {
    if (flushed) return true;
    const DWORD e = GetLastError();
    // Some virtual drives cannot flush. Keep their existing best-effort behaviour.
    const bool unsupported = e == ERROR_INVALID_FUNCTION || e == ERROR_NOT_SUPPORTED;
    fprintf(stderr, "[save] flush failed for %s (error %lu): %s\n", path, e,
            unsupported ? "unsupported, continuing" : "keeping the previous file");
    return unsupported;
}
