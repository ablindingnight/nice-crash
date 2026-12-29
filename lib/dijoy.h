// DirectInput game controllers, for the game (sdk/input.cpp) and the launcher: the joystick data format, how a pad's
// buttons and axes are read, and what tells an Xbox-type pad. GUIDs and the format are spelled out here (no dxguid/dinput8 libs).
// Include after windows.h and dinput.h (DIRECTINPUT_VERSION 0x0800).
#pragma once
#include <cstdlib>
#include <cstring>

static const GUID kIID_IDirectInput8A = {0xBF798030, 0x483A, 0x4DA2, {0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00}};
static const GUID kGuidX = {0xA36D02E0, 0xC9F3, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
static const GUID kGuidY = {0xA36D02E1, 0xC9F3, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
static const GUID kGuidZ = {0xA36D02E2, 0xC9F3, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
static const GUID kGuidRx = {0xA36D02F4, 0xC9F3, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
static const GUID kGuidRy = {0xA36D02F5, 0xC9F3, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
static const GUID kGuidRz = {0xA36D02E3, 0xC9F3, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
static const GUID kGuidSlider = {0xA36D02E4, 0xC9F3, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
static const GUID kGuidPOV = {0xA36D02F2, 0xC9F3, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};

static DIOBJECTDATAFORMAT g_joyObjs[44];
static DIDATAFORMAT g_joyFormat;
static void BuildJoyFormat() {  // the layout of c_dfDIJoystick: 6 axes, 2 sliders, 4 POVs, 32 buttons -> DIJOYSTATE
    const DWORD axis = 0x80000000 | DIDFT_AXIS | DIDFT_ANYINSTANCE;
    const GUID* axes[8] = {&kGuidX, &kGuidY, &kGuidZ, &kGuidRx, &kGuidRy, &kGuidRz, &kGuidSlider, &kGuidSlider};
    int n = 0;
    for (int i = 0; i < 8; i++) g_joyObjs[n++] = {axes[i], (DWORD)(i * 4), axis, DIDOI_ASPECTPOSITION};
    for (int i = 0; i < 4; i++)
        g_joyObjs[n++] = {&kGuidPOV, (DWORD)(32 + i * 4), 0x80000000 | DIDFT_POV | DIDFT_ANYINSTANCE, 0};
    for (int i = 0; i < 32; i++)
        g_joyObjs[n++] = {nullptr, (DWORD)(48 + i), 0x80000000 | DIDFT_BUTTON | DIDFT_ANYINSTANCE, 0};
    g_joyFormat = {sizeof(DIDATAFORMAT), sizeof(DIOBJECTDATAFORMAT), DIDF_ABSAXIS, sizeof(DIJOYSTATE), 44, g_joyObjs};
}

// A pad that only DirectInput shows, read as an XInput pad: the game's pads and the launcher's menus go the same way.
namespace dipad {
// DirectInput button numbers for A B X Y LB RB LT RT Back Start LS RS. Default = the common DirectInput layout
// (Logitech D mode, DualShock 4, DualSense, most generic pads: 1/X/Square, 2/A/Cross, 3/B/Circle, 4/Y/Triangle, then
// L1 R1 L2 R2 Select Start, then the stick clicks L3 R3). NICECRASH_DIBUTTONS="1,2,0,3,4,5,6,7,8,9,10,11" (0-based, in
// that order; the stick clicks may be left out) remaps.
// Until 0.6.7 the stick clicks were not read at all, so such a pad had no Reset (RS, Wii A) until the player gave it
// another button. They are read only from devices known to be pads (HasClicks): on a wheel that Windows doesn't call a
// wheel, a flight stick or another device, buttons 11 and 12 can be anything (a shifter's gears), so those stay as
// before 0.6.7 unless the player's NICECRASH_DIBUTTONS names the clicks.
enum { kButtons = 12 };
static int g_map[kButtons] = {1, 2, 0, 3, 4, 5, 6, 7, 8, 9, 10, 11};
// Xbox pads (vendor 045E, models from 0200 on: Microsoft's old SideWinder pads come before) that only DirectInput shows,
// because a driver or a tool hides them from XInput, count their buttons A B X Y LB RB Back Start, with both triggers on
// Z and the right stick on Rx/Ry. Read in the common order, A was turbo, B the gas and X the brake. (Wine shows a pad
// plugged in after it started this way too.)
static const int kXboxMap[kButtons] = {0, 1, 2, 3, 4, 5, -1, -1, 6, 7, 8, 9};
static bool g_mapSet;  // NICECRASH_DIBUTTONS is given: it holds for every pad
static int g_given;    // ... with this many numbers (more than 10: it names LS, or LS and RS, itself)
// Does a device read its buttons 11 and 12 as the stick clicks? devType: DIDEVICEINSTANCE dwDevType's low byte
// (GET_DIDEVICE_TYPE). Yes for what DirectInput calls a gamepad, and for the pads known to have them whatever their
// descriptor says: DualShock 4 (two models and the USB wireless adapter), DualSense, DualSense Edge, Logitech F310,
// F510 and F710 in D mode, and Xbox-type pads. Wheels Windows knows as wheels are read through lib/wheel.h instead.
static bool HasClicks(DWORD devType, DWORD product) {
    if (devType == DI8DEVTYPE_GAMEPAD) return true;
    static const DWORD pads[] = {0x05C4054C, 0x09CC054C, 0x0BA0054C, 0x0CE6054C, 0x0DF2054C,
                                 0xC216046D, 0xC218046D, 0xC219046D};
    for (DWORD p : pads)
        if (product == p) return true;
    return (product & 0xFFFF) == 0x045E && product >> 16 >= 0x0200;
}
static void LoadMap() {
    const char* s = getenv("NICECRASH_DIBUTTONS");
    g_mapSet = s && *s;
    int given = 0;
    for (int i = 0; s && *s && i < kButtons; i++, given++) {
        g_map[i] = atoi(s);
        s = strchr(s, ',');
        if (s) s++;
    }
    // An omitted stick click keeps its default only if no earlier job took that button. This includes
    // an explicit LS followed by an omitted RS. Leave explicitly assigned buttons alone.
    for (int k = given > 10 ? given : 10; given && k < kButtons; k++)
        for (int j = 0; j < k; j++)
            if (g_map[j] == g_map[k]) g_map[k] = -1;
    g_given = given;
}
struct Read {
    WORD buttons;  // XInput's bits
    BYTE lt, rt;
    SHORT lx, ly, rx, ry;
};
// js from a device whose axes run -32768..32767 (DIPROP_RANGE); product: product id << 16 | vendor id; clicks: the
// device's HasClicks.
static void FromState(const DIJOYSTATE& js, DWORD product, bool clicks, Read* r) {
    *r = Read{};
    static const WORD bits[kButtons] = {0x1000, 0x2000, 0x4000, 0x8000, 0x100, 0x200, 0, 0, 0x20, 0x10, 0x40, 0x80};
    const bool xbox = (product & 0xFFFF) == 0x045E && product >> 16 >= 0x0200 && !g_mapSet;
    for (int k = 0; k < kButtons; k++) {
        if (k >= 10 && !clicks && !(g_mapSet && k < g_given)) continue;
        int b = xbox ? kXboxMap[k] : g_map[k];
        if (b < 0 || b >= 32 || !(js.rgbButtons[b] & 0x80)) continue;
        if (k == 6) r->lt = 255;
        else if (k == 7) r->rt = 255;
        else r->buttons |= bits[k];
    }
    DWORD pov = js.rgdwPOV[0];
    if (LOWORD(pov) != 0xFFFF) {  // hundredths of a degree, clockwise from up
        if (pov >= 31500 || pov <= 4500) r->buttons |= 0x1;   // up
        if (pov >= 4500 && pov <= 13500) r->buttons |= 0x8;   // right
        if (pov >= 13500 && pov <= 22500) r->buttons |= 0x2;  // down
        if (pov >= 22500 && pov <= 31500) r->buttons |= 0x4;  // left
    }
    auto clampS = [](LONG v) { return (SHORT)(v < -32767 ? -32767 : v > 32767 ? 32767 : v); };
    r->lx = clampS(js.lX);
    r->ly = clampS(-js.lY);  // DirectInput Y grows downwards
    r->rx = clampS(js.lZ);   // the right stick is Z/Rz on most DirectInput pads
    r->ry = clampS(-js.lRz);
    if (xbox) {
        r->rx = clampS(js.lRx);
        r->ry = clampS(-js.lRy);
        if (js.lZ > 8000) r->lt = 255;  // pulled together they cancel out: DirectInput gives no more
        if (js.lZ < -8000) r->rt = 255;
    }
}
}  // namespace dipad

// XInput devices also enumerate through DirectInput; their device path carries "IG_".
static bool IsXInputDevice(IDirectInputDevice8A* d) {
    DIPROPGUIDANDPATH gp{};
    gp.diph.dwSize = sizeof gp;
    gp.diph.dwHeaderSize = sizeof(DIPROPHEADER);
    gp.diph.dwHow = DIPH_DEVICE;
    if (FAILED(d->GetProperty(DIPROP_GUIDANDPATH, &gp.diph))) return false;
    for (const WCHAR* p = gp.wszPath; p[0] && p[1] && p[2]; p++)
        if ((p[0] == 'I' || p[0] == 'i') && (p[1] == 'G' || p[1] == 'g') && p[2] == '_') return true;
    return false;
}
