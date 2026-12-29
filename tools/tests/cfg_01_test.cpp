// From the port root, use zig c++ -std=c++17 -Ilib tools/tests/cfg_01_test.cpp -o test.exe
// One settings writer, four readers. No file or launcher access.
#include "../../sdk/hostcfg.cpp"
#include <atomic>
#include <thread>

static bool alternate;  // read only on the thread that loads settings
const char* Settings_Get(const char* key) {
    if (!strcmp(key, "controls.wheel_pedals")) return alternate ? "swap" : "one";
    return "";
}
int Settings_GetInt(const char* key) {
    if (!strcmp(key, "audio.master")) return alternate ? 17 : 81;
    if (!strcmp(key, "graphics.video_sharpen")) return alternate;
    return 0;
}
static bool Valid(const HostCfg& c) {
    return c.videoSharpen ? c.master == 17 && c.wheelPedals == 1 : c.master == 81 && c.wheelPedals == 2;
}

int main() {
    const HostCfg& held = host_cfg();
    alternate = true;
    host_cfg_reload();
    if (held.master != 81 || host_cfg().master != 17) return 1;
    std::atomic<int> ready{0}, bad{0};
    std::atomic<bool> done{false};
    std::thread workers[4];
    for (auto& w : workers) w = std::thread([&] {
        ++ready;
        do {
            const HostCfg& c = host_cfg();
            if (!Valid(c)) ++bad;
        } while (!done);
    });
    while (ready != 4) std::this_thread::yield();
    for (int i = 0; i < 10000; ++i) {
        alternate = !alternate;
        host_cfg_reload();
    }
    done = true;
    for (auto& w : workers) w.join();
    return bad || held.master != 81 ? 2 : 0;
}
