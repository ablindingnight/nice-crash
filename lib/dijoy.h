// DirectInput game controllers, for the game (sdk/input.cpp) and the launcher (its Controls page): the joystick data
// format and what tells an Xbox-type pad. GUIDs and the format are spelled out here (no dxguid/dinput8 libs).
// Include after windows.h and dinput.h (DIRECTINPUT_VERSION 0x0800).
#pragma once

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
