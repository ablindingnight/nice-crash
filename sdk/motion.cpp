// See motion.h.
#include "motion.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "settings.h"

typedef unsigned int u32;
u32 sdk_vi_retrace_count();

namespace {

const float kFullRoll = 30.0f;   // the game: steer = -2 * accZ, full lock at accZ = 0.5 = sin(30 degrees)
const float kFullPitch = 67.5f;  // where rjoy.cpp clamps the lean
// A pad held like a wheel pitches much less than a pointed remote (a wrist turn, not an arm), and 67.5 degrees forward
// is out of reach when the player sits back: full lean at 35 degrees, about the steering's 30 (user test 2026-12-10:
// the truck wouldn't nose down after jumps).
const float kPadFullPitch = 35.0f;
const float kDeg = 57.2957795f;

struct Track {
    bool have = false;
    float roll = 0, pitch = 0;  // degrees, filtered
    float level = 0;            // the pitch that counts as level (set by the first reading, then by L3 + R3)
    bool levelSet = false, recentreHeld = false;
    u32 lastFrame = 0;
};
Track g_track[4];

bool On() {
    static int cached = -1;
    static u32 readAt;
    u32 now = sdk_vi_retrace_count();
    if (cached < 0 || now - readAt > 120) {  // the in-game menu may change it: re-read every ~2 s
        cached = strcmp(Settings_Get("controls.steer_source"), "motion") == 0;
        readAt = now;
    }
    return cached != 0;
}

bool Fake(int chan, MotionSample* s) {
    static const char* f = getenv("NICECRASH_GYRO_FAKE");
    if (!f || chan != 0) return false;
    float r = 0, p = 0;
    unsigned from = 0;  // "<roll>,<pitch>@<frame>": only from that retrace on (menus also read the tilt)
    if (sscanf(f, "%f,%f@%u", &r, &p, &from) < 1) return false;
    if (sdk_vi_retrace_count() < from) return false;
    // Gravity for a pad rolled r degrees (right side down) and pitched p degrees (front up).
    float cr = cosf(r / kDeg), sr = sinf(r / kDeg), cp = cosf(p / kDeg), sp = sinf(p / kDeg);
    s->grav[0] = sr * cp;
    s->grav[1] = -cr * cp;
    s->grav[2] = sp;
    s->gyro[0] = s->gyro[1] = s->gyro[2] = 0;
    s->recentre = false;
    return true;
}

u32 g_levelNoteAt;  // retrace of the last L3 + R3 (sdk_motion_note)

}  // namespace

// A short note for the top-left corner (sdk/menu.cpp sdk_fps_frame) for 2 s after L3 + R3 set the tilt level.
const char* sdk_motion_note() {
    u32 at = g_levelNoteAt;
    return at && sdk_vi_retrace_count() - at < 120 ? "Tilt level set" : nullptr;
}

bool sdk_motion_tilt(int chan, float* steer, float* lean) {
    if (chan < 0 || chan > 3) return false;
    // The fake (tests) works without the setting, so a scripted run can show it.
    MotionSample s;
    bool fake = Fake(chan, &s);
    if (!fake && (!On() || !sdk_motion_poll(chan, &s))) {
        g_track[chan].have = false;
        return false;
    }
    Track& t = g_track[chan];
    float gx = s.grav[0], gy = s.grav[1], gz = s.grav[2];
    float mag = sqrtf(gx * gx + gy * gy + gz * gz);
    if (mag < 0.2f) return t.have ? (*steer = 0, *lean = 0, false) : false;  // free fall or a bad reading
    // Angles from gravity: roll around the pad's forward axis, pitch of its front edge.
    float accRoll = atan2f(gx, sqrtf(gy * gy + gz * gz)) * kDeg;
    float accPitch = atan2f(gz, -gy) * kDeg;
    u32 now = sdk_vi_retrace_count();
    float dt = t.have ? (now - t.lastFrame) / 60.0f : 0;
    if (dt > 0.1f) dt = 0.1f;
    t.lastFrame = now;
    if (!t.have) {
        t.roll = accRoll;
        t.pitch = accPitch;
        t.have = true;
    } else {
        // Complementary filter: the gyro for quick, smooth changes, gravity to stay true. Roll turns around the pad's
        // z axis (toward the player), pitch around its x axis. The weight on gravity rises when the reading is a clean
        // 1 g (held still) and falls during bumps.
        float trust = fabsf(mag - 1.0f) < 0.15f ? 0.08f : 0.02f;
        t.roll = (1 - trust) * (t.roll - s.gyro[2] * dt) + trust * accRoll;
        t.pitch = (1 - trust) * (t.pitch + s.gyro[0] * dt) + trust * accPitch;
    }
    if (!t.levelSet || (s.recentre && !t.recentreHeld)) {
        if (t.levelSet) g_levelNoteAt = now ? now : 1;  // L3 + R3 pressed (not the first reading): say so on screen
        t.level = fake ? 0 : t.pitch;  // the fake's pitch is already relative to level
        t.levelSet = true;
    }
    t.recentreHeld = s.recentre;
    float st = sinf(t.roll / kDeg) / sinf(kFullRoll / kDeg);
    float ln = (t.pitch - t.level) / kPadFullPitch;
    *steer = st < -1 ? -1 : st > 1 ? 1 : st;
    *lean = ln < -1 ? -1 : ln > 1 ? 1 : ln;
    return true;
}
