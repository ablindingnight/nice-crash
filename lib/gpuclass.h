// The one rule behind the auto graphics settings, shared by the game and the launcher so the two never disagree.
// graphics.internal_scale = auto and graphics.texture_filter = auto (and so the Auto preset, lib/presets.h) go lighter
// on Intel's built-in graphics: the 3D at 720 lines and 4x texture filtering (sdk/vi.cpp sdk_vi_window_size,
// sdk/gxrender.cpp host_tex_filter). Intel's Arc cards get them in full. The game reads the name of the OpenGL renderer
// it draws with; the launcher reads the one the game wrote at its last start (graphics.detected_gpu), else, before the
// game's first start, the primary display adapter's.
#pragma once
#include <cstring>
#include <string>

namespace gpu {

inline bool Lighter(const char* name) { return name && strstr(name, "Intel") && !strstr(name, "Arc"); }

// The name for text: no (R) or (TM), and none of the driver's detail after a '/' or " (":
// "Intel(R) UHD Graphics 620" -> "Intel UHD Graphics 620", "NVIDIA GeForce RTX 3060/PCIe/SSE2" -> "NVIDIA GeForce RTX
// 3060", "Mesa Intel(R) UHD Graphics 620 (KBL GT2)" -> "Mesa Intel UHD Graphics 620".
inline std::string ShortName(const char* name) {
    std::string s = name ? name : "";
    for (const char* t : {"(R)", "(r)", "(TM)", "(tm)"})
        for (size_t p; (p = s.find(t)) != std::string::npos;) s.erase(p, strlen(t));
    size_t cut = s.find('/');
    if (cut != std::string::npos) s.erase(cut);
    cut = s.find(" (");
    if (cut != std::string::npos) s.erase(cut);
    std::string out;
    for (char c : s)
        if (c != ' ' || (!out.empty() && out.back() != ' ')) out += c;
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

}  // namespace gpu
