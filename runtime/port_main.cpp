// Nice Crash entry point: host setup, then the game's own main (kernel.cpp main, renamed GameMain).
#include <cstdio>
#include "project.h"

// Laptops with two graphics chips (Intel + NVIDIA or AMD) run the game on the faster one: the drivers look for these
// exported names in the exe (NVIDIA Optimus, AMD PowerXpress / switchable graphics).
extern "C" __declspec(dllexport) unsigned long NvOptimusEnablement = 1;
extern "C" __declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;

int GameMain(void);  // kernel.cpp main, renamed by port_prefix.h
void sdk_cpu_acquire();  // sdk/thread.cpp: the main thread owns the Wii CPU from the start
void port_versus_order_init();  // sdk/versusorder.cpp: decided before this run adds to the evidence of an older one

int main(int argc, char** argv) {
    printf("%s - %s: starting game main\n", PROJECT_NAME, PROJECT_TAGLINE);
    fflush(stdout);
    sdk_cpu_acquire();
    port_versus_order_init();
    int r = GameMain();
    printf("GameMain returned %d\n", r);
    return r;
}
