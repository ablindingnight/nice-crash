// Host SDK: the performance report (Nice Crash menu > System > Measure performance). Records the time between new
// pictures for 60 seconds of play, then writes logs\performance_<date>_<time>.txt next to settings.ini: average fps,
// the slowest 1% and 0.1% of frames, the worst frame, slow-frame counts, fps per second, and the PC (graphics card,
// processor, Windows) and graphics settings, so a player can send one file that says how the game runs for them.
// Gaps over 250 ms (a pause, the menu, a loading screen) are counted apart, not as slowness.
// NICECRASH_PERF=<seconds>: start a measurement that long at the first picture (tests).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include "glq.h"  // after gl.h: the calls go through the GL thread's wrappers

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>
#include <vector>

#include "hostcfg.h"
#include "project.h"
#include "settings.h"

bool sdk_vi_display_mode(int* w, int* h, int* hz);  // sdk/vi.cpp: the display the game window is on
int sdk_vi_swap_interval();  // sdk/vi.cpp: -1 if WGL could not set it
bool sdk_vi_frame60();  // sdk/vi.cpp: the retraces' rate this run
const char* sdk_vi_lock_note();  // sdk/vi.cpp: the V-sync lock's state, for the report
bool sdk_vi_swap_queued();   // sdk/vi.cpp: display.queued_swap is in effect

namespace {

bool g_active = false;
double g_seconds = 60;       // how long to measure
double g_measured = 0;       // seconds of play measured so far (gaps not counted)
LARGE_INTEGER g_prev, g_freq;
std::vector<float> g_ms;     // each frame's time, ms
std::vector<int> g_perSecond;
double g_secondAcc = 0;
int g_secondFrames = 0;
int g_gaps = 0;
double g_gapSeconds = 0;
std::string g_gpu;
std::string g_done;          // the report's file name, for the on-screen note
DWORD g_doneTick = 0;

std::string RegString(HKEY root, const char* key, const char* value) {
    char buf[256] = {};
    DWORD n = sizeof buf - 1;
    if (RegGetValueA(root, key, value, RRF_RT_REG_SZ, nullptr, buf, &n) != ERROR_SUCCESS) return "";
    std::string s = buf;
    while (!s.empty() && s.back() == ' ') s.pop_back();
    while (!s.empty() && s[0] == ' ') s.erase(0, 1);
    return s;
}

double Pct(std::vector<float> v, double worstShare) {  // average fps of the slowest share of frames
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end(), [](float a, float b) { return a > b; });
    size_t n = std::max<size_t>(1, (size_t)(v.size() * worstShare));
    double sum = 0;
    for (size_t i = 0; i < n; i++) sum += v[i];
    return 1000.0 * n / sum;
}

void Write() {
    std::string dir = Settings_Path();
    size_t k = dir.find_last_of("\\/");
    dir = (k == std::string::npos ? std::string(".") : dir.substr(0, k)) + "\\logs";
    CreateDirectoryA(dir.c_str(), nullptr);
    time_t t = time(nullptr);
    tm lt;
    localtime_s(&lt, &t);
    char name[64];
    strftime(name, sizeof name, "performance_%Y-%m-%d_%H%M%S.txt", &lt);
    std::string path = dir + "\\" + name;
    FILE* f = fopen(path.c_str(), "w");
    if (!f) return;
    double total = 0, worst = 0;
    int over20 = 0, over34 = 0, over50 = 0, even = 0;
    for (float m : g_ms) {
        total += m;
        worst = std::max(worst, (double)m);
        over20 += m > 20.0f;
        over34 += m > 34.0f;
        over50 += m > 50.0f;
        even += fabsf(m - 1000.0f / 60.0f) <= 2.0f;  // a race picture on time, within 2 ms of 1/60 s
    }
    char when[64];
    strftime(when, sizeof when, "%Y-%m-%d %H:%M", &lt);
    const HostCfg& c = host_cfg();
    fprintf(f, "Nice Crash performance report\n");
    fprintf(f, "%s, Nice Crash %s, %s game\n\n", when, NICECRASH_VERSION, sizeof(void*) == 8 ? "64-bit" : "32-bit");
    fprintf(f, "RESULT\n");
    fprintf(f, "  Average:        %.1f fps\n", total > 0 ? 1000.0 * g_ms.size() / total : 0.0);
    fprintf(f, "  Slowest 1%%:     %.1f fps\n", Pct(g_ms, 0.01));
    fprintf(f, "  Slowest 0.1%%:   %.1f fps\n", Pct(g_ms, 0.001));
    fprintf(f, "  Worst frame:    %.1f ms\n", worst);
    fprintf(f, "  Frames:         %zu in %.1f s of play\n", g_ms.size(), g_measured);
    fprintf(f, "  Slow frames:    %d over 20 ms, %d over 34 ms, %d over 50 ms\n", over20, over34, over50);
    fprintf(f, "  Even pacing:    %.1f%% of frames within 2 ms of 1/60 s\n", g_ms.empty() ? 0.0 : 100.0 * even / g_ms.size());
    fprintf(f, "  Left out:       %d pauses or loads (%.1f s)\n", g_gaps, g_gapSeconds);
    fprintf(f, "  (The game runs at 60 pictures a second in races and 30 in some menus, as on the Wii.)\n\n");
    fprintf(f, "PC\n");
    fprintf(f, "  Graphics:       %s\n", g_gpu.c_str());
    fprintf(f, "  Processor:      %s\n",
            RegString(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", "ProcessorNameString").c_str());
    SYSTEM_INFO si;
    GetNativeSystemInfo(&si);
    fprintf(f, "  Threads:        %lu\n", si.dwNumberOfProcessors);
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof ms;
    GlobalMemoryStatusEx(&ms);
    fprintf(f, "  Memory:         %.0f GB\n", ms.ullTotalPhys / 1073741824.0);
    std::string win = RegString(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", "ProductName");
    std::string build = RegString(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", "CurrentBuild");
    // Windows 11 still names itself "Windows 10" in ProductName: go by the build number.
    if (atoi(build.c_str()) >= 22000 && win.compare(0, 10, "Windows 10") == 0) win.replace(0, 10, "Windows 11");
    fprintf(f, "  Windows:        %s (build %s)\n\n", win.c_str(), build.c_str());
    fprintf(f, "SETTINGS\n");
    fprintf(f, "  Window:         %s, %dx%d\n", c.windowMode == 0 ? "windowed" : c.windowMode == 1 ? "borderless" : "full screen",
            c.windowW, c.windowH);
    int dw = 0, dh = 0, dhz = 0;
    if (sdk_vi_display_mode(&dw, &dh, &dhz))
        fprintf(f, "  Display:        %dx%d at %d Hz%s\n", dw, dh, dhz,
                dhz >= 100 && dhz % 60 && dhz % 50 ? " (not a multiple of 60: pictures show for uneven times unless G-Sync/FreeSync is on)" : "");
    const int interval = sdk_vi_swap_interval();
    fprintf(f, "  V-sync:         %s%s;  frame rate %s\n", interval < 0 ? "unknown" : interval ? "on" : "off",
            sdk_vi_lock_note(), sdk_vi_frame60() ? "60 Hz" : "59.94 Hz (the Wii's)");
    fprintf(f, "  MSAA:           %s\n", c.msaa ? (std::to_string(c.msaa) + "x").c_str() : "off");
    fprintf(f, "  Resolution:     %s\n", c.internalLines < 0 ? "auto" : c.internalLines ? (std::to_string(c.internalLines) + " lines").c_str() : "window size");
    const int tf = host_tex_filter();
    fprintf(f, "  Textures:       %s%s;  UI %s\n",
            tf == 0 ? "game" : tf == 1 ? "bilinear" : tf == 2 ? "trilinear" : tf == 4 ? "anisotropic 4x" : "anisotropic 16x",
            c.texFilter == 5 ? " (auto)" : "",
            c.uiFilter == 0 ? "game" : c.uiFilter == 1 ? "smooth" : "sharp");
    fprintf(f, "  Swap:           %s\n", sdk_vi_swap_queued() ? "queued (display.queued_swap)" : "waited for");
    fprintf(f, "\n");
    fprintf(f, "FPS EACH SECOND\n ");
    for (size_t i = 0; i < g_perSecond.size(); i++) fprintf(f, " %d%s", g_perSecond[i], i % 20 == 19 ? "\n " : "");
    fprintf(f, "\n");
    fclose(f);
    g_done = std::string("logs\\") + name;
    g_doneTick = GetTickCount();
    fprintf(stderr, "[perf] report written: %s\n", path.c_str());
}

}  // namespace

void sdk_perf_start(double seconds) {
    g_active = true;
    g_seconds = seconds;
    g_measured = 0;
    g_prev.QuadPart = 0;
    g_ms.clear();
    g_ms.reserve((size_t)(seconds * 65));
    g_perSecond.clear();
    g_secondAcc = 0;
    g_secondFrames = 0;
    g_gaps = 0;
    g_gapSeconds = 0;
    g_done.clear();
    fprintf(stderr, "[perf] measuring %.0f s\n", seconds);
}

unsigned sdk_vi_retrace_count();
bool sdk_perf_active() {
    static bool envChecked;
    // NICECRASH_PERF_FROM=<retrace>: the NICECRASH_PERF measurement starts there (a race, without the menus before it).
    static const char* from = getenv("NICECRASH_PERF_FROM");
    if (!envChecked && (!from || sdk_vi_retrace_count() >= (unsigned)atoi(from))) {
        envChecked = true;
        if (const char* e = getenv("NICECRASH_PERF")) sdk_perf_start(atof(e) > 0 ? atof(e) : 60);
    }
    return g_active || (!g_done.empty() && GetTickCount() - g_doneTick < 6000);
}

// A new picture (sdk/vi.cpp, on the GL thread). Returns the on-screen note, or "".
std::string sdk_perf_frame() {
    if (!g_active) return g_done.empty() || GetTickCount() - g_doneTick >= 6000 ? "" : "Saved " + g_done;
    if (g_gpu.empty()) {
        const char* r = (const char*)glGetString(GL_RENDERER);
        const char* v = (const char*)glGetString(GL_VERSION);
        g_gpu = std::string(r ? r : "?") + " (OpenGL " + (v ? v : "?") + ")";
    }
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (!g_freq.QuadPart) QueryPerformanceFrequency(&g_freq);
    if (g_prev.QuadPart) {
        double dt = (double)(now.QuadPart - g_prev.QuadPart) / g_freq.QuadPart;
        if (dt > 0.25) {
            g_gaps++;
            g_gapSeconds += dt;
        } else {
            g_ms.push_back((float)(dt * 1000));
            g_measured += dt;
            g_secondAcc += dt;
            g_secondFrames++;
            if (g_secondAcc >= 1.0) {
                g_perSecond.push_back((int)(g_secondFrames / g_secondAcc + 0.5));
                g_secondAcc = 0;
                g_secondFrames = 0;
            }
        }
    }
    g_prev = now;
    if (g_measured >= g_seconds) {
        g_active = false;
        Write();
        return g_done.empty() ? "" : "Saved " + g_done;
    }
    char t[48];
    snprintf(t, sizeof t, "Measuring %d s", (int)ceil(g_seconds - g_measured));
    return t;
}
