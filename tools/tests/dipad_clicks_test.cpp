// A pad that only DirectInput shows (lib/dijoy.h dipad): its stick clicks come through as LS and RS, so the pad's
// default Reset (RS, the Wii Remote's A) works on a DualShock 4, a DualSense or a Logitech pad in D mode. Only devices
// known to be pads read them: on a joystick-type device (a wheel Windows doesn't call a wheel, a flight stick)
// buttons 11 and 12 stay unread unless the player's map names them.
// From the port root:
//   zig c++ -std=c++17 -I lib tools/tests/dipad_clicks_test.cpp -o build/dipadclicks.exe
//   build\dipadclicks.exe   (prints each row; exit 0 = all as expected)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>
#include <cstdio>
#include <cstdlib>
#include "dijoy.h"

static int g_bad;
// The device kind each row is read as, as the game and launcher find it (dipad::HasClicks).
static DWORD g_type = DI8DEVTYPE_GAMEPAD;
static void Row(const char* what, DWORD product, int button, WORD want, bool wantTriggers = false) {
    DIJOYSTATE js{};
    js.rgdwPOV[0] = 0xFFFFFFFF;
    if (button >= 0) js.rgbButtons[button] = 0x80;
    dipad::Read r;
    dipad::FromState(js, product, dipad::HasClicks(g_type, product), &r);
    const bool ok = r.buttons == want && (!wantTriggers || r.lt || r.rt);
    printf("%s %-48s button %2d -> %04X (want %04X)\n", ok ? "ok " : "BAD", what, button, r.buttons, want);
    g_bad += !ok;
}

int main() {
    const DWORD ds4 = 0x05C4054C, dualsense = 0x0CE6054C, xboxDi = 0x02EA045E;
    dipad::LoadMap();
    // The common layout: Square Cross Circle Triangle L1 R1 L2 R2 Share Options L3 R3.
    Row("DualShock 4: Cross is A", ds4, 1, 0x1000);
    Row("DualShock 4: Options is Start", ds4, 9, 0x10);
    Row("DualShock 4: L3 is LS", ds4, 10, 0x40);
    Row("DualShock 4: R3 is RS (Reset)", ds4, 11, 0x80);
    Row("DualSense: R3 is RS (Reset)", dualsense, 11, 0x80);
    Row("DualShock 4: PS button is nothing", ds4, 12, 0);
    Row("DualShock 4: L2 is LT", ds4, 6, 0, true);
    // An Xbox pad that only DirectInput shows: A B X Y LB RB Back Start LS RS.
    Row("Xbox pad on DirectInput: Start", xboxDi, 7, 0x10);
    Row("Xbox pad on DirectInput: LS", xboxDi, 8, 0x40);
    Row("Xbox pad on DirectInput: RS (Reset)", xboxDi, 9, 0x80);
    Row("Xbox pad on DirectInput: button 11 is nothing", xboxDi, 10, 0);

    // A player's map from before the stick clicks (10 numbers) that gave button 11 (0-based) to the brake: it stays
    // the brake alone, and RS has no button; L3 stays LS.
    _putenv("NICECRASH_DIBUTTONS=1,11,0,3,4,5,6,7,8,9");
    dipad::LoadMap();
    Row("old 10-number map: button 11 stays B only", ds4, 11, 0x2000);
    Row("old 10-number map: L3 still LS", ds4, 10, 0x40);
    Row("old 10-number map: the map holds for Xbox pads too", xboxDi, 11, 0x2000);
    // A full 12-number map moves the clicks.
    _putenv("NICECRASH_DIBUTTONS=1,2,0,3,4,5,6,7,8,9,13,12");
    dipad::LoadMap();
    Row("12-number map: the 13th button is RS", ds4, 12, 0x80);
    Row("12-number map: the 12th button is nothing", ds4, 11, 0);
    // Restore the defaults first, as in a fresh process. Only LS is given, on the usual RS button.
    _putenv("NICECRASH_DIBUTTONS=1,2,0,3,4,5,6,7,8,9,10,11");
    dipad::LoadMap();
    _putenv("NICECRASH_DIBUTTONS=1,2,0,3,4,5,6,7,8,9,11");
    dipad::LoadMap();
    Row("11-number map: LS alone owns button 11", ds4, 11, 0x40);
    Row("11-number map: old LS button unused", ds4, 10, 0);

    // Device kinds, with no map given (as in a fresh process: a full default map, then none).
    _putenv("NICECRASH_DIBUTTONS=1,2,0,3,4,5,6,7,8,9,10,11");
    dipad::LoadMap();
    _putenv("NICECRASH_DIBUTTONS=");
    dipad::LoadMap();
    const DWORD generic = 0x00061234, wheelAsStick = 0xC29B046D, edge = 0x0DF2054C, f310 = 0xC216046D;
    g_type = DI8DEVTYPE_GAMEPAD;
    Row("a pad DirectInput calls a gamepad: R3 is RS", generic, 11, 0x80);
    Row("a pad DirectInput calls a gamepad: L3 is LS", generic, 10, 0x40);
    g_type = DI8DEVTYPE_JOYSTICK;  // what a pad's descriptor often says, and some wheels and shifters
    Row("joystick-type device: button 12 is nothing", wheelAsStick, 11, 0);
    Row("joystick-type device: button 11 is nothing", wheelAsStick, 10, 0);
    Row("joystick-type device: Start still Start", wheelAsStick, 9, 0x10);
    Row("joystick-type DualShock 4: R3 is RS (known pad)", ds4, 11, 0x80);
    Row("joystick-type DualSense Edge: R3 is RS", edge, 11, 0x80);
    Row("joystick-type Logitech F310 (D): R3 is RS", f310, 11, 0x80);
    Row("joystick-type Xbox pad on DirectInput: RS", xboxDi, 9, 0x80);
    g_type = DI8DEVTYPE_FLIGHT;
    Row("flight stick: button 12 is nothing", generic, 11, 0);
    g_type = DI8DEVTYPE_DRIVING;  // never read here (lib/wheel.h), but if it were: no clicks
    Row("wheel type: button 12 is nothing", wheelAsStick, 11, 0);
    // A map that names the clicks holds on any device; a 10-number one doesn't add them.
    g_type = DI8DEVTYPE_JOYSTICK;
    _putenv("NICECRASH_DIBUTTONS=1,2,0,3,4,5,6,7,8,9,10,11");
    dipad::LoadMap();
    Row("joystick-type, 12-number map: RS as named", wheelAsStick, 11, 0x80);
    _putenv("NICECRASH_DIBUTTONS=1,2,0,3,4,5,6,7,8,9,10");
    dipad::LoadMap();
    Row("joystick-type, 11-number map: LS as named", wheelAsStick, 10, 0x40);
    Row("joystick-type, 11-number map: RS not added", wheelAsStick, 11, 0);
    _putenv("NICECRASH_DIBUTTONS=1,2,0,3,4,5,6,7,8,9,10,11");
    dipad::LoadMap();
    _putenv("NICECRASH_DIBUTTONS=1,2,0,3,4,5,6,7,8,9");
    dipad::LoadMap();
    Row("joystick-type, 10-number map: button 12 is nothing", wheelAsStick, 11, 0);
    printf(g_bad ? "%d BAD\n" : "all as expected\n", g_bad);
    return g_bad ? 1 : 0;
}
