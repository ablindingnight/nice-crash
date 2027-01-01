// Host SDK: real Wii Remotes (sdk/wiimote.cpp), paired with Windows over Bluetooth or through a Mayflash DolphinBar in
// mode 4. Each one drives a remote of the game directly: its buttons are the game's buttons and its accelerometer is
// the game's KPAD acc (lib/wiiproto.h), so the game's own steering and leaning read it as they did on the Wii.
// The first remote found is remote 1, the next remote 2, and so on (its player LED says which).
//
// Testing without one (all honoured with NICECRASH_NO_REAL_INPUT=1, which keeps real remotes unopened):
//   NICECRASH_WIIMOTE_FAKE="<roll>,<pitch>[,<buttons hex>][@<retrace>][;...][|lowbat]": a pretend remote 1 that speaks the
//     protocol (lib/wiiproto.h FakeRemote), held sideways at that roll and pitch in degrees (right and back +),
//     holding those WPAD buttons (0100 = 2, gas), from that retrace on. "|lowbat": its battery reads low.
//     "|silent@<retrace>": it stops sending from that retrace on (a remote whose batteries came out).
//     "|gone@<retrace>": Windows says it has gone (switched off); "|back@<retrace>": it is found again.
//   NICECRASH_WIIMOTE_REPLAY=<file>: remote 1's input reports from a NICECRASH_WIIMOTE_LOG file (the first device in
//     it), through the same parser.
//   NICECRASH_WIIMOTE_LOG=<file>: every report to and from every device, with times, and what happened to each
//     (opened, which write way answered, gone and why), flushed once a second (for bring-up and a player's bug report).
//   NICECRASH_WIIMOTE_TRACE=1: once a second per remote, what its Wii Remote gave and what the game got (sdk/input.cpp).
//   NICECRASH_WIIMOTE_WRITE=exact|padded|set: send output reports one way only (lib/wiihid.h; bring-up).
#pragma once

#include <cstdint>

struct WiimoteState {
    uint16_t buttons;   // WPAD bits
    float acc[3];       // KPADStatus.acc (g, the remote's frame)
    bool haveAcc;       // a data report with the accelerometer has come
    uint8_t battery;    // the status report's level (0-255; wiiproto::BatteryLevel gives WPAD's steps)
    bool lowBattery;
    uint16_t reportsPerSec;  // data reports in the last second (100 when all is well)
    uint16_t ageMs;          // since the last data report
};

void sdk_wiimote_start();                            // the device scan (sdk/input.cpp's pad thread starts it)
bool sdk_wiimote_read(int chan, WiimoteState* s);    // remote `chan`'s real Wii Remote, if one is there and talking
void sdk_wiimote_rumble(int chan, bool on);          // its motor
void sdk_wiimote_ask_status(int chan);               // a fresh battery reading (at most one every 10 s)
const char* sdk_wiimote_name(int chan);              // "Wii Remote" etc., or nullptr
void sdk_wiimote_shutdown();                         // motors off now, before the process ends
unsigned sdk_wiimote_drops(int chan);               // times remote `chan`'s Wii Remote has gone (Windows said so)
bool sdk_wiimote_pretend();                          // remote 1 is NICECRASH_WIIMOTE_FAKE's or _REPLAY's (tests)
bool sdk_wiimote_bar_mode3();                        // a DolphinBar in mode 3 (a gamepad) is plugged in
