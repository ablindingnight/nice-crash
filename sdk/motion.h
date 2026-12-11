// Host SDK: tilt steering from a pad's motion sensor (controls.steer_source = motion). The Wii Remote steers by gravity: the game
// reads how far the remote is rolled (steering) and pitched (leaning the truck in the air). A PlayStation or Switch
// pad's accelerometer sees the same gravity, so rolling the pad like a steering wheel steers and tilting its front
// up or down leans, at the Wii's own angles (full lock at 30 degrees of roll, full lean at 67.5 degrees of pitch).
// The pad's gyro smooths the reading (a complementary filter) so bumps and shakes do not jerk the truck.
//
// Pad frame used by the device readers: x = right, y = up out of the face, z = toward the player. Lying flat on a
// table the pad reads gravity (0, -1, 0).
//
// Pressing both sticks (L3 + R3) makes the current pitch the new "level" (players hold a pad tilted toward them).
// NICECRASH_GYRO_FAKE="<roll>,<pitch>[@<frame>]" (degrees, testing): pretend pad 1 is held at that angle (from that
// retrace on; the menus read the tilt too).
#pragma once

struct MotionSample {
    float grav[3];  // accelerometer, in g (pad frame above)
    float gyro[3];  // degrees per second around x, y, z (pad frame)
    bool recentre;  // L3 + R3 held
};

// The device layer (sdk/motionhid.cpp): a reading from the motion-capable pad behind remote `chan`, if any.
bool sdk_motion_poll(int chan, MotionSample* s);
// Steering -1..1 (right +) and lean -1..1 (back +) from the pad's tilt. False when controls.steer_source is not "motion" or no pad
// with a motion sensor is there; the sticks and keys then steer as before.
bool sdk_motion_tilt(int chan, float* steer, float* lean);

// A Switch 2 Pro Controller as a whole pad (it sends nothing until sdk/motionsw2.cpp starts it, so neither XInput
// nor DirectInput can use it): buttons as XInput bits (by position: south = A), sticks and triggers as XInput's.
struct PadReport {
    unsigned short buttons;
    unsigned char lt, rt;
    short lx, ly, rx, ry;
};
void sdk_motion_start();                // starts the reader thread (sdk/input.cpp's pad thread calls it)
bool sdk_switch2_pad(PadReport* r);     // the controller's latest state, if one is connected and started
                                        // (a Switch 2 Pro, or a PS4 pad on Bluetooth)
bool sdk_hid_reads_ds4();
const char* sdk_hid_pad_name();        // the pad sdk/motionhid.cpp reads (tilt, and buttons for kind 3), or nullptr               // a Bluetooth PS4 pad's buttons are read by sdk/motionhid.cpp now
void sdk_motion_rumble(bool on);        // a PS4 pad's motors and light bar (sdk/motionhid.cpp)
void sdk_motion_shutdown();             // motors off now, before the process ends
