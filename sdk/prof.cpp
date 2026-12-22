// Host SDK: a sampling profiler for performance work (not in normal runs). NICECRASH_PROFILE=<file>: a thread
// suspends the game thread (the one that ran OSInit) and the render thread about every millisecond, records where
// each was (the instruction pointer; x86 and x86_64), and every 10 s rewrites <file> with the hottest addresses: for the game's own code as RVAs (match
// them with the link map, build/.../NiceCrashGame.map), elsewhere by module name. Works the same under Wine.
// With NICECRASH_FRAMETIME=2 as well, a picture that took over 60 ms gets its own samples, one line each with the call
// chain, in <file>.slow (sdk_prof_slow): what happened in that one picture.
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

unsigned sdk_vi_retrace_count();  // sdk/vi.cpp

#if defined(_M_IX86) || defined(__i386__) || defined(_M_X64) || defined(__x86_64__)
// The sampled thread's instruction, stack and frame pointer (x86 and x86_64 CONTEXT), and addresses as pointer-sized
// numbers. RVAs (offsets inside the exe) stay 32-bit.
#if defined(_M_X64) || defined(__x86_64__)
#define PROF_IP(c) ((c).Rip)
#define PROF_SP(c) ((c).Rsp)
#define PROF_FP(c) ((c).Rbp)
#else
#define PROF_IP(c) ((c).Eip)
#define PROF_SP(c) ((c).Esp)
#define PROF_FP(c) ((c).Ebp)
#endif
namespace {
typedef UINT_PTR Addr;

struct Target {
    HANDLE h;
    const char* name;
    std::unordered_map<DWORD, unsigned> exeHits;      // RVA -> samples, inside the game's exe
    std::unordered_map<Addr, unsigned> other;   // 4 KB page -> samples, outside it (modules named at dump time:
                                                // naming one while the thread is stopped could need its loader lock)
    std::unordered_map<DWORD, unsigned> extCaller;  // outside the exe: the game function that called out (RVA)
    Addr stackLo = 0, stackHi = 0;                  // the thread's stack (from its TEB), for the walk below
    unsigned total = 0;
};
std::vector<Target*> g_targets;
struct Sample {
    LONGLONG at;
    int thread;
    Addr eip, chain[10];   // return addresses into the exe, nearest first
};
Sample g_recent[8192];
unsigned g_nRecent;
CRITICAL_SECTION g_lock;
std::string g_file;
HMODULE g_exe;
Addr g_exeLo, g_exeHi, g_textLo, g_textHi;  // the exe, and its code section (return addresses)

std::string ModuleOf(Addr eip) {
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
        std::vector<std::pair<unsigned, Addr>> pg;
        for (auto& kv : t->other) pg.push_back({kv.second, kv.first});
        std::sort(pg.rbegin(), pg.rend());
        for (size_t i = 0; i < pg.size() && i < 40; i++) fprintf(f, "page %08llx %u %s\n", (unsigned long long)pg[i].second, pg[i].first, ModuleOf(pg[i].second).c_str());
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
            Addr caller = 0;
            Sample& smp = g_recent[g_nRecent % 8192];
            memset(&smp, 0, sizeof smp);
            if (ok && t->stackHi) {
                Addr fp = PROF_FP(c);
                int n = 0;
                for (int k = 0; k < 40 && n < 10 && fp >= t->stackLo && fp + 2 * sizeof(Addr) <= t->stackHi; k++) {
                    Addr ret = ((const Addr*)fp)[1], next = ((const Addr*)fp)[0];
                    if (ret >= g_textLo && ret < g_textHi) smp.chain[n++] = ret;
                    if (next <= fp) break;
                    fp = next;
                }
                if (!n && PROF_SP(c) >= t->stackLo && PROF_SP(c) < t->stackHi) {  // frames lost in the driver: what looks like one
                    const Addr* sp = (const Addr*)PROF_SP(c);
                    for (int k = 0; k < 2048 && n < 10 && (Addr)(sp + k + 1) <= t->stackHi; k++)
                        if (sp[k] >= g_textLo && sp[k] < g_textHi) smp.chain[n++] = sp[k];
                }
            }
            bool outside = ok && !(PROF_IP(c) >= g_exeLo && PROF_IP(c) < g_exeHi);
            if (outside && t->stackHi) {
                Addr fp = PROF_FP(c);
                for (int k = 0; k < 24 && fp >= t->stackLo && fp + 2 * sizeof(Addr) <= t->stackHi; k++) {
                    Addr ret = ((const Addr*)fp)[1], next = ((const Addr*)fp)[0];
                    if (ret >= g_textLo && ret < g_textHi) { caller = ret; break; }
                    if (next <= fp) break;
                    fp = next;
                }
                if (!caller && PROF_SP(c) >= t->stackLo && PROF_SP(c) < t->stackHi) {
                    const Addr* sp = (const Addr*)PROF_SP(c);
                    for (int k = 0; k < 1024 && (Addr)(sp + k + 1) <= t->stackHi; k++)
                        if (sp[k] >= g_textLo && sp[k] < g_textHi) { caller = sp[k]; break; }
                }
            }
            ResumeThread(t->h);
            if (ok) {
                Addr eip = PROF_IP(c);
                LARGE_INTEGER now;
                QueryPerformanceCounter(&now);
                smp.at = now.QuadPart;
                smp.eip = eip;
                smp.thread = 0;
                while (g_targets[smp.thread] != t) smp.thread++;
                g_nRecent++;
                t->total++;
                if (!outside) t->exeHits[(DWORD)(eip - g_exeLo)]++;
                else {
                    t->other[eip & ~(Addr)0xFFF]++;
                    if (caller) t->extCaller[(DWORD)(caller - g_exeLo)]++;
                }
            }
        }
        // NICECRASH_PROFILE_FROM=<retrace>: counting starts there (a race without the menus before it).
        static const char* fromEnv = getenv("NICECRASH_PROFILE_FROM");
        static bool fromDone = !fromEnv;
        if (!fromDone && sdk_vi_retrace_count() >= (unsigned)atoi(fromEnv)) {
            fromDone = true;
            for (Target* t : g_targets) {
                t->exeHits.clear();
                t->other.clear();
                t->extCaller.clear();
                t->total = 0;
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

void sdk_prof_slow(double ms, unsigned retrace) {
    static const char* file = getenv("NICECRASH_PROFILE");
    if (!file || !*file || ms < 60 || g_targets.empty()) return;
    LARGE_INTEGER now, f;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&f);
    EnterCriticalSection(&g_lock);
    if (FILE* o = fopen((g_file + ".slow").c_str(), "a")) {
        fprintf(o, "== retrace %u %.0f ms\n", retrace, ms);
        for (unsigned i = g_nRecent > 8192 ? g_nRecent - 8192 : 0; i < g_nRecent; i++) {
            const Sample& s = g_recent[i % 8192];
            const double ago = (double)(now.QuadPart - s.at) * 1000.0 / (double)f.QuadPart;
            if (ago > ms) continue;
            const bool in = s.eip >= g_exeLo && s.eip < g_exeHi;
            fprintf(o, "%.1f %s %s %llx", ms - ago, g_targets[s.thread]->name, in ? "exe" : ModuleOf(s.eip).c_str(),
                    (unsigned long long)(in ? s.eip - g_exeLo : s.eip));
            for (Addr r : s.chain)
                if (r) fprintf(o, " %llx", (unsigned long long)(r - g_exeLo));
            fputc('\n', o);
        }
        fclose(o);
    }
    LeaveCriticalSection(&g_lock);
}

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
        g_exeLo = (Addr)mi.lpBaseOfDll;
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
        fprintf(stderr, "[prof] sampling into %s (exe at %08llx)\n", file, (unsigned long long)g_exeLo);
    }
    Target* t = new Target();
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &t->h,
                    THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0);
    t->name = name;
    NT_TIB* tib = (NT_TIB*)NtCurrentTeb();
    t->stackLo = (Addr)tib->StackLimit;
    t->stackHi = (Addr)tib->StackBase;
    EnterCriticalSection(&g_lock);
    g_targets.push_back(t);
    LeaveCriticalSection(&g_lock);
}
#else
// Another CPU (ARM64 later): no sampler; NICECRASH_PROFILE says so once and is otherwise ignored.
void sdk_prof_slow(double, unsigned) {}
void sdk_prof_thread(const char*) {
    static bool told;
    if (!told && getenv("NICECRASH_PROFILE")) {
        told = true;
        fprintf(stderr, "[prof] NICECRASH_PROFILE: no sampling profiler for this CPU\n");
    }
}
#endif

// NICECRASH_THREADLOG=1: how much of a core each of the game's own threads uses. A thread adds itself with
// sdk_thread_meter(name); sdk_thread_meter_log() prints each one's share since the last call, and what the rest of the
// process used (the graphics driver's, Wine's and the sound system's threads).
namespace {
struct Metered {
    HANDLE h;
    char name[32];
    ULONGLONG last;
};
Metered g_metered[32];
volatile LONG g_nMetered;
ULONGLONG Cpu100ns(HANDLE h, bool process) {
    FILETIME c, e, k, u;
    if (!(process ? GetProcessTimes(h, &c, &e, &k, &u) : GetThreadTimes(h, &c, &e, &k, &u))) return 0;
    return ((ULONGLONG)k.dwHighDateTime << 32 | k.dwLowDateTime) + ((ULONGLONG)u.dwHighDateTime << 32 | u.dwLowDateTime);
}
}  // namespace
void sdk_thread_meter(const char* name) {
    static const bool on = getenv("NICECRASH_THREADLOG") != nullptr;
    if (!on) return;
    LONG i = InterlockedIncrement(&g_nMetered) - 1;
    if (i >= 32) return;
    Metered& m = g_metered[i];
    snprintf(m.name, sizeof m.name, "%s", name);
    m.last = 0;
    HANDLE h = nullptr;
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &h, 0, FALSE, DUPLICATE_SAME_ACCESS);
    m.h = h;  // set last: the log skips an entry without it
}
void sdk_thread_meter_log() {
    static const bool on = getenv("NICECRASH_THREADLOG") != nullptr;
    if (!on) return;
    static LARGE_INTEGER q0, f;
    static ULONGLONG p0;
    LARGE_INTEGER q1;
    QueryPerformanceCounter(&q1);
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    const ULONGLONG p1 = Cpu100ns(GetCurrentProcess(), true);
    const double wall = q0.QuadPart ? (double)(q1.QuadPart - q0.QuadPart) / f.QuadPart : 0;
    char line[900];
    int at = 0;
    ULONGLONG named = 0;
    const LONG n = g_nMetered < 32 ? g_nMetered : 32;
    for (LONG i = 0; i < n; i++) {
        Metered& m = g_metered[i];
        if (!m.h) continue;
        const ULONGLONG c = Cpu100ns(m.h, false), d = c - m.last;
        const bool first = !m.last;
        m.last = c;
        if (first || wall <= 0) continue;
        named += d;
        if (d / 1e7 / wall >= 0.005 && at < 800) at += snprintf(line + at, sizeof line - at, " %s %.0f%%", m.name, d / 1e5 / wall);
    }
    if (wall > 0)
        fprintf(stderr, "[threads] retrace %u, %.2f s:%s; the process's other threads %.0f%%; all %.0f%% (of one core)\n",
                sdk_vi_retrace_count(), wall, at ? line : " -", ((p1 - p0) > named ? (p1 - p0 - named) : 0) / 1e5 / wall, (p1 - p0) / 1e5 / wall);
    q0 = q1;
    p0 = p1;
}
