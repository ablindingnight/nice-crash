// Host SDK: a sampling profiler for performance work (not in normal runs). NICECRASH_PROFILE=<file>: a thread
// suspends the game thread (the one that ran OSInit) and the render thread about every millisecond, records where
// each was (EIP), and every 10 s rewrites <file> with the hottest addresses: for the game's own code as RVAs (match
// them with the link map, build/.../NiceCrashGame.map), elsewhere by module name. Works the same under Wine.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#include <mmsystem.h>
#include <cstring>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

struct Target {
    HANDLE h;
    const char* name;
    std::unordered_map<DWORD, unsigned> exeHits;      // RVA -> samples, inside the game's exe
    std::unordered_map<DWORD, unsigned> other;  // 4 KB page -> samples, outside it (modules named at dump time:
                                                // naming one while the thread is stopped could need its loader lock)
    std::unordered_map<DWORD, unsigned> extCaller;  // outside the exe: the game function that called out (RVA)
    DWORD stackLo = 0, stackHi = 0;                 // the thread's stack (from its TEB), for the walk below
    unsigned total = 0;
};
std::vector<Target*> g_targets;
CRITICAL_SECTION g_lock;
std::string g_file;
HMODULE g_exe;
DWORD g_exeLo, g_exeHi, g_textLo, g_textHi;  // the exe, and its code section (return addresses)

std::string ModuleOf(DWORD eip) {
    HMODULE m = nullptr;
    char name[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)(UINT_PTR)eip, &m) && m) {
        GetModuleFileNameA(m, name, sizeof name);
        const char* b = strrchr(name, '\\');
        return b ? b + 1 : name;
    }
    return "(no module: Wine's own code or JIT)";
}

void Dump() {
    FILE* f = fopen(g_file.c_str(), "w");
    if (!f) return;
    EnterCriticalSection(&g_lock);
    for (Target* t : g_targets) {
        fprintf(f, "== thread %s: %u samples\n", t->name, t->total);
        std::unordered_map<std::string, unsigned> byMod;
        for (auto& kv : t->other) byMod[ModuleOf(kv.first)] += kv.second;
        std::vector<std::pair<unsigned, std::string>> o;
        for (auto& kv : byMod) o.push_back({kv.second, kv.first});
        unsigned inExe = 0;
        for (auto& kv : t->exeHits) inExe += kv.second;
        o.push_back({inExe, "(the game exe)"});
        std::sort(o.rbegin(), o.rend());
        for (auto& p : o) fprintf(f, "module %6u %5.1f%% %s\n", p.first, 100.0 * p.first / (t->total ? t->total : 1), p.second.c_str());
        std::vector<std::pair<unsigned, DWORD>> v;
        for (auto& kv : t->exeHits) v.push_back({kv.second, kv.first});
        std::sort(v.rbegin(), v.rend());
        for (size_t i = 0; i < v.size() && i < 3000; i++) fprintf(f, "rva %08lx %u\n", (unsigned long)v[i].second, v[i].first);
        v.clear();
        for (auto& kv : t->extCaller) v.push_back({kv.second, kv.first});
        std::sort(v.rbegin(), v.rend());
        for (size_t i = 0; i < v.size() && i < 3000; i++) fprintf(f, "ext %08lx %u\n", (unsigned long)v[i].second, v[i].first);
        // Outside the exe by page, with the module and the nearest export below (the GL entry point being run).
        std::vector<std::pair<unsigned, DWORD>> pg;
        for (auto& kv : t->other) pg.push_back({kv.second, kv.first});
        std::sort(pg.rbegin(), pg.rend());
        for (size_t i = 0; i < pg.size() && i < 40; i++) fprintf(f, "page %08lx %u %s\n", (unsigned long)pg[i].second, pg[i].first, ModuleOf(pg[i].second).c_str());
    }
    LeaveCriticalSection(&g_lock);
    fclose(f);
}

DWORD WINAPI Sampler(void*) {
    timeBeginPeriod(1);
    DWORD lastDump = GetTickCount();
    for (;;) {
        Sleep(1);
        EnterCriticalSection(&g_lock);
        for (Target* t : g_targets) {
            // Nothing that allocates or locks while the thread is stopped (it may hold the heap or loader lock).
            if (SuspendThread(t->h) == (DWORD)-1) continue;
            CONTEXT c;
            c.ContextFlags = CONTEXT_CONTROL;
            BOOL ok = GetThreadContext(t->h, &c);
            // Outside the exe (the GL driver, Wine): find the game function that called out, while the stack can't
            // change. Under Wine a thread in Linux code reports the PE side's context, so the time a GL call spends in
            // the driver is charged to the GL entry point and, here, to our caller. First the frame-pointer chain
            // (the exe keeps frame pointers), else the first return address into the exe found on the stack.
            DWORD caller = 0;
            bool outside = ok && !(c.Eip >= g_exeLo && c.Eip < g_exeHi);
            if (outside && t->stackHi) {
                DWORD fp = c.Ebp;
                for (int k = 0; k < 24 && fp >= t->stackLo && fp + 8 <= t->stackHi; k++) {
                    DWORD ret = ((const DWORD*)(UINT_PTR)fp)[1], next = ((const DWORD*)(UINT_PTR)fp)[0];
                    if (ret >= g_textLo && ret < g_textHi) { caller = ret; break; }
                    if (next <= fp) break;
                    fp = next;
                }
                if (!caller && c.Esp >= t->stackLo && c.Esp < t->stackHi) {
                    const DWORD* sp = (const DWORD*)(UINT_PTR)c.Esp;
                    for (int k = 0; k < 1024 && (DWORD)(UINT_PTR)(sp + k + 1) <= t->stackHi; k++)
                        if (sp[k] >= g_textLo && sp[k] < g_textHi) { caller = sp[k]; break; }
                }
            }
            ResumeThread(t->h);
            if (ok) {
                DWORD eip = c.Eip;
                t->total++;
                if (!outside) t->exeHits[eip - g_exeLo]++;
                else {
                    t->other[eip & ~0xFFFu]++;
                    if (caller) t->extCaller[caller - g_exeLo]++;
                }
            }
        }
        LeaveCriticalSection(&g_lock);
        if (GetTickCount() - lastDump >= 10000) {
            lastDump = GetTickCount();
            Dump();
        }
    }
}

}  // namespace

// Adds the calling thread (the game thread from OSInit, the render thread from its start). No-op without the env var.
void sdk_prof_thread(const char* name) {
    static const char* file = getenv("NICECRASH_PROFILE");
    if (!file || !*file) return;
    static bool started;
    if (!started) {
        started = true;
        InitializeCriticalSection(&g_lock);
        g_file = file;
        g_exe = GetModuleHandleA(nullptr);
        MODULEINFO mi{};
        GetModuleInformation(GetCurrentProcess(), g_exe, &mi, sizeof mi);
        g_exeLo = (DWORD)(UINT_PTR)mi.lpBaseOfDll;
        g_exeHi = g_exeLo + mi.SizeOfImage;
        g_textLo = g_exeLo, g_textHi = g_exeHi;
        auto* nt = (IMAGE_NT_HEADERS*)((BYTE*)g_exe + ((IMAGE_DOS_HEADER*)g_exe)->e_lfanew);
        IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
        for (int i = 0; i < nt->FileHeader.NumberOfSections; i++)
            if (!memcmp(sec[i].Name, ".text", 6)) {
                g_textLo = g_exeLo + sec[i].VirtualAddress;
                g_textHi = g_textLo + sec[i].Misc.VirtualSize;
            }
        if (HANDLE h = CreateThread(nullptr, 0, Sampler, nullptr, 0, nullptr)) {
            SetThreadPriority(h, THREAD_PRIORITY_TIME_CRITICAL);
            CloseHandle(h);
        }
        fprintf(stderr, "[prof] sampling into %s (exe at %08lx)\n", file, (unsigned long)g_exeLo);
    }
    Target* t = new Target();
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &t->h,
                    THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0);
    t->name = name;
    NT_TIB* tib = (NT_TIB*)NtCurrentTeb();
    t->stackLo = (DWORD)(UINT_PTR)tib->StackLimit;
    t->stackHi = (DWORD)(UINT_PTR)tib->StackBase;
    EnterCriticalSection(&g_lock);
    g_targets.push_back(t);
    LeaveCriticalSection(&g_lock);
}
