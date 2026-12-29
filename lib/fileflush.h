// Call after fflush and before closing a staged file.
#pragma once
#include <io.h>
#include "persist.h"

inline persist::Error FileFlushError(BOOL flushed, const char* kind) {
    if (flushed) return {};
    const DWORD e = GetLastError();
    // Some virtual drives cannot flush. Keep their existing best-effort behaviour.
    if (e == ERROR_INVALID_FUNCTION || e == ERROR_NOT_SUPPORTED) {
        persist::Report(kind, {"flush (unsupported, continuing)", e});
        return {};
    }
    return {"flush", e};
}
