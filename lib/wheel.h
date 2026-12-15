// Steering wheels on DirectInput (the game, sdk/input.cpp, and the launcher's Controls page): which axes are the pedals, how far each is pressed, and which
// button is which. A pad's reading would take the pedals for sticks: with no pedal pressed the truck leaned fully.
#pragma once
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace wheel {

enum { X, Y, Z, RX, RY, RZ, SL0, SL1, AXES };

struct State {
    int gasAxis = Y, brakeAxis = RZ;
    bool oneAxis = false;  // both pedals on Y: up accelerates, down brakes
    LONG rest[AXES] = {};  // where an axis lies with the pedal let go: -32768 or 32767; 0 = not known yet
    int map[10] = {0, 2, 1, 3, 5, 4, 7, 6, 8, 9};  // A B X Y LB RB LT RT Back Start (Logitech's PlayStation wheels)

    void Init(DWORD product, int axes) {  // product id << 16 | vendor id
        const unsigned vendor = product & 0xFFFF, id = product >> 16;
        oneAxis = axes == 2;
        if (vendor == 0x044F) gasAxis = RZ, brakeAxis = Y;  // Thrustmaster
        if (vendor == 0x046D && (id == 0xC262 || id == 0xC26E)) {  // Logitech G920, G923 (Xbox): buttons as an Xbox pad's
            static const int xbox[10] = {0, 1, 2, 3, 5, 4, -1, -1, 7, 6};
            memcpy(map, xbox, sizeof map);
        }
    }
    // 0..1. Windows gives 0 (half way) for an axis that hasn't moved yet, so a pedal counts only once it has been
    // near one end: the first end it is seen at is where it rests.
    float Pressed(int axis, LONG v) {
        if (!rest[axis]) {
            if (v > 26000) rest[axis] = 32767;
            else if (v < -26000) rest[axis] = -32768;
            else return 0;
        }
        float t = (rest[axis] > 0 ? 32767.0f - v : v + 32768.0f) / 65535.0f;
        return t < 0 ? 0 : t > 1 ? 1 : t;
    }
    // What is pressed, as lib/bindings.h's pad bits with the D-pad's (1 up, 2 down, 4 left, 8 right). *own: the
    // buttons the map has no name for, by number.
    unsigned Buttons(const DIJOYSTATE& js, unsigned* own) const {
        static const unsigned bit[10] = {0x1000, 0x2000, 0x4000, 0x8000, 0x100, 0x200, 0x400, 0x800, 0x20, 0x10};
        unsigned r = 0;
        *own = 0;
        for (int b = 0; b < 32; b++) {
            if (!(js.rgbButtons[b] & 0x80)) continue;
            int k = 0;
            while (k < 10 && map[k] != b) k++;
            if (k < 10) r |= bit[k];
            else *own |= 1u << b;
        }
        const DWORD pov = js.rgdwPOV[0];
        if (LOWORD(pov) != 0xFFFF) {  // hundredths of a degree, clockwise from up
            if (pov >= 31500 || pov <= 4500) r |= 1;
            if (pov >= 4500 && pov <= 13500) r |= 8;
            if (pov >= 13500 && pov <= 22500) r |= 2;
            if (pov >= 22500 && pov <= 31500) r |= 4;
        }
        return r;
    }
    void Pedals(const LONG* ax, int mode, float* gas, float* brake) {  // mode: controls.wheel_pedals
        if (mode == 2 || (mode == 0 && oneAxis)) {
            const float v = ax[Y] / 32767.0f;
            *gas = v < 0 ? -v : 0;
            *brake = v > 0 ? v : 0;
            return;
        }
        *gas = Pressed(gasAxis, ax[gasAxis]);
        *brake = Pressed(brakeAxis, ax[brakeAxis]);
        if (mode == 1) {
            float t = *gas;
            *gas = *brake;
            *brake = t;
        }
    }
};

// NICECRASH_FAKEWHEEL="<retrace>:<X>:<Y>:<Rz>:<D-pad, hundredths of a degree or -1>:<button number or -1>,...": a Logitech-style wheel that
// holds each entry's raw values from that retrace on (the launcher: from that 60th of a second on).
struct Fake {
    State state;
    bool Read(unsigned now, DIJOYSTATE* js) {
        static const char* s = getenv("NICECRASH_FAKEWHEEL");
        if (!s) return false;
        js->rgdwPOV[0] = 0xFFFFFFFF;
        for (const char* p = s; p && *p; p = strchr(p, ','), p = p ? p + 1 : p) {
            unsigned at;
            long x, y, rz, pov = -1;
            int btn = -1;
            if (sscanf(p, "%u:%ld:%ld:%ld:%ld:%d", &at, &x, &y, &rz, &pov, &btn) < 4 || now < at) continue;
            memset(js->rgbButtons, 0, sizeof js->rgbButtons);
            if (btn >= 0 && btn < 32) js->rgbButtons[btn] = 0x80;
            js->lX = x, js->lY = y, js->lRz = rz, js->rgdwPOV[0] = (DWORD)pov;
        }
        return true;
    }
};

}  // namespace wheel
