// From the port root with Zig on PATH, use zig c++ -std=c++17 tools/tests/core_02_test.cpp -o test.exe
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
static bool reject = true;
static HANDLE Start(LPSECURITY_ATTRIBUTES sa, SIZE_T size, LPTHREAD_START_ROUTINE fn, LPVOID arg, DWORD flags, DWORD* id) {
    if (!reject) return CreateThread(sa, size, fn, arg, flags, id);
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return nullptr;
}
#define CreateThread Start
#include "../../sdk/thread.cpp"
#undef CreateThread
void sdk_log(const char*, ...) {}
void sdk_thread_meter(const char*) {}
static void* Echo(void* value) { return value; }
int main() {
    int keys[17]{};
    void* result = keys + 1;
    sdk_cpu_acquire();
    if (!OSCreateThread(keys, Echo, keys, nullptr, 0, 1, 0)) return 1;
    if (OSResumeThread(keys) != 0 || OSJoinThread(keys, &result) || result != keys + 1) return 2;
    reject = false;
    if (OSResumeThread(keys) != 1 || OSResumeThread(keys) != 0) return 3;
    if (!OSJoinThread(keys, &result) || result != keys) return 4;
    // Fill the table with suspended entries and one failed start. Only that slot can be reused.
    reject = true;
    for (int i = 0; i < 16; ++i)
        if (!OSCreateThread(keys + i, Echo, keys + i, nullptr, 0, 1, 0)) return 5;
    if (OSResumeThread(keys + 5) || !OSCreateThread(keys + 16, Echo, keys, nullptr, 0, 1, 0)) return 6;
    if (FindThread(keys + 5)) return 7;
    sdk_cpu_release();
    return 0;
}
