// The launcher's "Pair a Wii Remote" (handoff/PORT_WIIMOTE.md section 16): runs lib/wiipair.h's steps on a worker
// thread and reports where they are for the page. Behind a switch until Theo says yes: NICECRASH_WIIPAIR=fake uses a
// pretend radio (NICECRASH_WIIPAIR_SCRIPT sets it up, lib/wiipair.h PretendRadio), =real uses Windows' Bluetooth
// calls (wiipair_win.cpp), which change Windows' list of Bluetooth devices. Without the switch nothing here runs and
// nothing touches Bluetooth. NICECRASH_WIIPAIR_SHOW=<stage or result> draws one state, for pictures of the page.
#pragma once
#include <string>
#include <vector>

struct WiiPairView {
    bool running = false, finished = false;
    int stage = 0, round = 0, tries = 0;  // wiipair::Stage, the search round, the pairing try
    int result = 0;                       // wiipair::Result, once finished
};

bool wiipair_enabled();  // the switch is set (fake or real)
bool wiipair_real();     // =real: Windows' own Bluetooth calls
void wiipair_start();    // a pairing on its worker (no-op while one runs)
void wiipair_cancel();
WiiPairView wiipair_view();
std::vector<std::string> wiipair_log();  // the last pairing's steps and codes
