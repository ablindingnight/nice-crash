// Waiting for the GPU before the CPU touches memory it may still use (sdk/gxrender.cpp readbacks, sdk/gxtev.cpp rings).
// Include after glq.h: with the GL thread on, glFinish must run on that thread, which owns the context.
#pragma once
#include <cstdio>

inline void gx_finish_pending(const char* use, unsigned status) {
    std::fprintf(stderr, "[gl] %s fence unavailable (0x%x), waiting for glFinish\n", use, status);
    glFinish();
}

// A timeout leaves the GPU free to keep reading or writing the mapping.
// Give it one more interval, then drain all earlier commands before CPU access.
template <class Wait, class Delete>
inline void gx_wait_fence(void* fence, Wait wait, Delete destroy, unsigned long long ns, const char* use) {
    if (!fence) return gx_finish_pending(use, 0);
    unsigned status = wait(fence, 1 /* flush */, ns);
    if (status == 0x911b /* GL_TIMEOUT_EXPIRED */) status = wait(fence, 1, ns);
    if (status != 0x911a /* GL_ALREADY_SIGNALED */ && status != 0x911c /* GL_CONDITION_SATISFIED */)
        gx_finish_pending(use, status);
    destroy(fence);
}
