// zig c++ -std=c++17 -I lib tools/tests/auto_preset_test.cpp lib/portconfig.cpp -o build/autopreset.exe
// Run it in a fresh scratch directory with NICECRASH_SETTINGS_FILE=synthetic.ini (it writes that file).
// The Auto graphics preset (lib/presets.h) and the one rule it rests on (lib/gpuclass.h): which graphics go lighter,
// the names said for them, which preset a settings file is, and that resets keep what the game found.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include "../../lib/settings.cpp"
#include "../../lib/presets.h"

static int g_fail = 0;
#define CHECK(c)                                                  \
    do {                                                          \
        if (!(c)) {                                               \
            printf("FAIL line %d: %s\n", __LINE__, #c);          \
            g_fail++;                                             \
        }                                                         \
    } while (0)

static void Fresh(const char* file, const char* text) {  // the earlier changes written first: a reload keeps unwritten ones
    Settings_Flush();
    std::ofstream(file, std::ios::trunc) << text;
    Settings_Reload();
}

int main() {
    const char* file = getenv("NICECRASH_SETTINGS_FILE");
    if (!file || strcmp(file, "synthetic.ini")) return 2;

    // The rule, as sdk/gxrender.cpp host_weak_gpu had it: "Intel" in the renderer's name and no "Arc".
    CHECK(gpu::Lighter("Intel(R) UHD Graphics 620"));
    CHECK(gpu::Lighter("Intel(R) Iris(R) Xe Graphics"));
    CHECK(gpu::Lighter("Mesa Intel(R) UHD Graphics 620 (KBL GT2)"));  // Wine on Linux
    CHECK(!gpu::Lighter("Intel(R) Arc(TM) A770 Graphics"));
    CHECK(!gpu::Lighter("Intel(R) Arc(TM) Graphics"));
    CHECK(!gpu::Lighter("NVIDIA GeForce RTX 3060/PCIe/SSE2"));
    CHECK(!gpu::Lighter("AMD Radeon(TM) Graphics"));
    CHECK(!gpu::Lighter(""));
    CHECK(!gpu::Lighter(nullptr));

    CHECK(gpu::ShortName("Intel(R) UHD Graphics 620") == "Intel UHD Graphics 620");
    CHECK(gpu::ShortName("Intel(R) Iris(R) Xe Graphics") == "Intel Iris Xe Graphics");
    CHECK(gpu::ShortName("NVIDIA GeForce RTX 3060/PCIe/SSE2") == "NVIDIA GeForce RTX 3060");
    CHECK(gpu::ShortName("Mesa Intel(R) UHD Graphics 620 (KBL GT2)") == "Mesa Intel UHD Graphics 620");
    CHECK(gpu::ShortName("AMD Radeon(TM) RX 7900 XTX") == "AMD Radeon RX 7900 XTX");
    CHECK(gpu::ShortName("  Intel(R)  Arc(TM) A770  ") == "Intel Arc A770");
    CHECK(gpu::ShortName(nullptr).empty());

    CHECK(preset::AutoIs("Intel(R) UHD Graphics 620") == preset::BALANCED);
    CHECK(preset::AutoIs("Intel(R) Arc(TM) A770 Graphics") == preset::MEDIUM);
    CHECK(preset::AutoIs("NVIDIA GeForce RTX 3060/PCIe/SSE2") == preset::MEDIUM);
    CHECK(preset::AutoIs("") == preset::MEDIUM);

    // A new player (nothing in the file) is on Auto: the defaults. Nothing is written for it.
    Fresh(file, "");
    CHECK(preset::Current() == preset::AUTO);
    // 0.6.0's Medium was the defaults written out: still the same settings, so it reads as Auto (the game draws the same).
    Fresh(file, "[graphics]\ninternal_scale = auto\nmsaa = 0\ntexture_filter = auto\nui_filter = sharp\nvideo_sharpen = 1\n");
    CHECK(preset::Current() == preset::AUTO);
    // A player's own choices stay theirs: each preset reads back as itself, a mix as Custom.
    for (int p = 0; p < preset::COUNT; p++) {
        Fresh(file, "");
        preset::Apply(p);
        CHECK(preset::Current() == p);
    }
    Fresh(file, "[graphics]\ninternal_scale = 1.5\nmsaa = 0\ntexture_filter = auto\nui_filter = sharp\nvideo_sharpen = 1\n");
    CHECK(preset::Current() == preset::BALANCED);
    Fresh(file, "[graphics]\ninternal_scale = 2\n");
    CHECK(preset::Current() == preset::CUSTOM);
    // Medium is the window's size whatever the graphics; Auto's rows stay Auto, for the game to settle.
    Fresh(file, "");
    preset::Apply(preset::MEDIUM);
    CHECK(settings::Get("graphics.internal_scale") == "window");
    CHECK(settings::Get("graphics.texture_filter") == "auto");
    preset::Apply(preset::AUTO);
    CHECK(settings::Get("graphics.internal_scale") == "auto");
    CHECK(preset::Current() == preset::AUTO);

    // What the game found is not a choice: resetting the Graphics page (or everything) keeps it.
    Fresh(file, "[graphics]\ninternal_scale = 1\ndetected_gpu = Intel(R) UHD Graphics 620\n");
    CHECK(settings::Get("graphics.detected_gpu") == "Intel(R) UHD Graphics 620");
    Settings_ResetSection("graphics");
    CHECK(settings::Get("graphics.internal_scale") == "auto");
    CHECK(settings::Get("graphics.detected_gpu") == "Intel(R) UHD Graphics 620");
    CHECK(preset::Current() == preset::AUTO);
    Settings_Flush();

    printf(g_fail ? "%d FAILED\n" : "all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
