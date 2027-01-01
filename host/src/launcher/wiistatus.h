// The launcher's Wii Remote row (Settings > Controls): which real Wii Remotes Windows has, and whether each answers.
// A background thread looks every 3 s while the page is shown: Windows' HID list (Nintendo's vendor id only), then a
// status request to each remote (the request the game sends first; it changes nothing on the remote or in Windows),
// whose reply says it is switched on and gives the battery. lib/wiiproto.h has the protocol, lib/wiihid.h the writes.
// Not while a game is running (the caller doesn't ask then): the game has the remotes, and a status request would
// cut its rumble.
// NICECRASH_WIIMOTE_FAKE (the game's test switch): one pretend remote that answers, for pictures of the page ("lowbat"
// in it: low battery; "silent": paired but not answering; "two": a second remote, on a DolphinBar, half full; "stall":
// the live remote goes quiet for 1.5 s of every 4, as Bluetooth stalls do).
#pragma once
#include <string>
#include <vector>

struct WiiRemoteSeen {
    std::wstring name;   // "Wii Remote", "Wii Remote (DolphinBar)" or "Wii Remote (USB)"
    bool answers;        // a status reply came: switched on and connected
    int battery;         // the reply's level, 0-255 (-1: none)
    bool low;            // the remote's own low-battery flag
};

void wiistatus_wanted();                     // the page is on screen (call each frame it is drawn)
std::vector<WiiRemoteSeen> wiistatus_get();  // the last look (empty before the first)
bool wiistatus_looked();                     // a look has finished since the page came up
bool wiistatus_bar_mode3();
// Before the game starts and when the launcher closes: no more looks, the live stretch ends with its motor-off write;
// waits up to waitMs for that (a reviewer's find). The page's next frame starts them again.
void wiistatus_stop(int waitMs);                  // the last look saw a DolphinBar in mode 3 (a gamepad, no tilt)

// The Wii Remote page's "Try it": while it is drawn (call wiistatus_live_wanted each frame; not while a game runs),
// the first remote that answers is put in motion mode (buttons and tilt, 0x31, light 1 on) and read; a second after
// the page goes, it is put back to buttons only (0x30) and let go. Nothing in Windows changes. With
// NICECRASH_WIIMOTE_FAKE, a pretend remote that turns and tips by itself, through the same protocol code.
struct WiiLive {
    bool running = false;   // a remote is being read (the page keeps repainting while it is)
    bool have = false;      // tilt has come in the last second (the game's hold through a stall)
    float acc[3] = {0, -1, 0};  // KPAD's frame and units (lib/wiiproto.h)
    unsigned buttons = 0;   // the remote's own bits (wiiproto)
    int reportsPerSec = 0;
    bool motor = false;     // the motor is on: the pretend remote's own state, or the last motor command a real one took
};
void wiistatus_live_wanted();
void wiistatus_rumble();  // a short buzz (0.4 s) on the live remote, if there is one
bool wiistatus_rumbling();  // the buzz is wanted now
WiiLive wiistatus_live();
