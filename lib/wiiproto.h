// The Wii Remote's Bluetooth HID protocol, without Windows: the host side (Remote: what to send, and what the replies
// mean) and a pretend remote (FakeRemote: the device side, for tests and NICECRASH_WIIMOTE_FAKE). The game's
// sdk/wiimote.cpp moves the bytes between Remote and a real remote; the launcher's status row
// (host/src/launcher/wiistatus.cpp) and tools/wiiprobe use it too; tools/tests/wiimote_test.cpp moves the bytes between
// Remote and FakeRemote. The protocol facts are from WiiBrew's Wiimote page (handoff/PORT_WIIMOTE.md has the write-up and
// sources); SDL's HIDAPI Wii driver (zlib) was read as a second set of notes. No code was taken from Dolphin (GPL).
//
// A report here is what Windows' HID calls pass: byte 0 is the report id (Bluetooth's 0xA1 / 0xA2 prefix is not part
// of it), then the payload.
//
// The game's view: KPADStatus.acc in the remote's own frame, in g, and its button bits, which are the HID report's two
// button bytes as they come (WPAD's bits are the same). KPAD turns the remote's accelerometer counts into acc as
//   acc.x = -(X - zeroX) / (oneX - zeroX), acc.y = -(Z - zeroZ) / (oneZ - zeroZ), acc.z = (Y - zeroY) / (oneY - zeroY),
// each clamped to +-3.4, with zero and one (0 g and 1 g) from the calibration block in the remote's memory at 0x16
// (decomp: libs/msc/src/RVL_SDK/kpad/KPAD.c read_kpad_acc; the game sets no smoothing, so acc is the reading). A remote
// lying face up reads acc (0, -1, 0); rjoy.cpp steers by -2 * acc.z with the remote held sideways.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>
#include <initializer_list>

namespace wiiproto {

const uint16_t kVendor = 0x057E;
// 0306: the original RVL-CNT-01, and early Wii Remote Plus remotes ("Wii MotionPlus INSIDE"), and every remote on a
// Mayflash DolphinBar in mode 4. 0330: the newer Wii Remote Plus (RVL-CNT-01-TR). Players see "Wii Remote" for all.
const uint16_t kRemote = 0x0306;
const uint16_t kRemotePlus = 0x0330;
inline bool IsRemote(uint16_t vid, uint16_t pid) { return vid == kVendor && (pid == kRemote || pid == kRemotePlus); }
// DirectInput's guidProduct.Data1 is the product id in its high word and the vendor id in its low one.
inline bool IsRemoteProduct(uint32_t dinputProduct) { return IsRemote((uint16_t)(dinputProduct & 0xFFFF), (uint16_t)(dinputProduct >> 16)); }

// Output reports (host to remote). Bit 0 of the first payload byte of every one is the rumble motor; bit 1 asks the
// remote to answer with an ack (report 0x22 naming the command), which the Wii's library set on every mode and light
// command (decomp libs/revolution/src/wpad/WPAD.c): a confirmed command proves the write got through.
enum : uint8_t { OUT_RUMBLE = 0x10, OUT_LEDS = 0x11, OUT_MODE = 0x12, OUT_STATUS = 0x15, OUT_WRITE = 0x16, OUT_READ = 0x17 };
// Input reports (remote to host).
enum : uint8_t { IN_STATUS = 0x20, IN_READ = 0x21, IN_ACK = 0x22, IN_BUTTONS = 0x30, IN_BUTTONS_ACC = 0x31 };
const int kMaxReport = 22;  // the longest report, id included (0x16 write: 1 + 21; data reports 0x34-0x3D: 1 + 21)
const uint8_t kAckMe = 0x02;
const uint8_t kMode = IN_BUTTONS_ACC;  // what the game needs: buttons and the accelerometer, 100 times a second
const uint16_t kCalibAddr = 0x0016, kCalibMirror = 0x0020;  // the accelerometer calibration, 10 bytes, and its copy
const float kAccMax = 3.4f;  // KPAD's clamp for the remote

struct Report {
    uint8_t b[kMaxReport];
    int len;
};

// The accelerometer calibration: 10-bit counts at 0 g and at 1 g, per axis (x, y, z).
struct Calib {
    int zero[3], one[3];
};
// The defaults when a remote's block is missing or damaged: the Wii's own (WPAD sets 0 g = 530 and 1 g = 636 on every
// axis before the block is read; decomp libs/revolution/src/wpad/WPADHIDParser.c, the copy the game links).
inline Calib DefaultCalib() { return Calib{{530, 530, 530}, {636, 636, 636}}; }

// The status report's battery byte in WPAD's five steps, as the Wii counted them (WPADHIDParser.c): 4 full, 3, 2, 1,
// 0 nearly empty. The launcher's words come from the same steps.
inline int BatteryLevel(uint8_t b) { return b >= 0x55 ? 4 : b >= 0x44 ? 3 : b >= 0x33 ? 2 : b >= 0x03 ? 1 : 0; }

// The 10-byte block: zero x, y, z (high 8 bits), their low 2 bits (--XXYYZZ), one g x, y, z, their low bits, a byte
// that is always 0x40, and a checksum (the 9 bytes before it plus 0x55). False when the checksum or the values are off.
inline bool DecodeCalib(const uint8_t* d, Calib* c) {
    unsigned sum = 0x55;
    for (int i = 0; i < 9; i++) sum += d[i];
    if ((sum & 0xFF) != d[9]) return false;
    Calib k;
    for (int a = 0; a < 3; a++) {
        k.zero[a] = d[a] << 2 | (d[3] >> (4 - 2 * a) & 3);
        k.one[a] = d[4 + a] << 2 | (d[7] >> (4 - 2 * a) & 3);
        int g = k.one[a] - k.zero[a];
        if (g < 40 || g > 250) return false;  // not an ADXL330 at +-3 g in 10 bits (~100 counts a g)
    }
    *c = k;
    return true;
}
inline void EncodeCalib(const Calib& c, uint8_t* d) {  // the other way (FakeRemote's memory)
    for (int a = 0; a < 3; a++) {
        d[a] = (uint8_t)(c.zero[a] >> 2);
        d[4 + a] = (uint8_t)(c.one[a] >> 2);
    }
    d[3] = (uint8_t)((c.zero[0] & 3) << 4 | (c.zero[1] & 3) << 2 | (c.zero[2] & 3));
    d[7] = (uint8_t)((c.one[0] & 3) << 4 | (c.one[1] & 3) << 2 | (c.one[2] & 3));
    d[8] = 0x40;
    unsigned sum = 0x55;
    for (int i = 0; i < 9; i++) sum += d[i];
    d[9] = (uint8_t)sum;
}

// Data reports 0x30-0x3F: whether they start with the two button bytes, and where the accelerometer's three high
// bytes are (0: none). 0x3D is all extension bytes; 0x3E/0x3F (interleaved, half rate) carry it split across two
// reports and are not used here.
inline bool HasButtons(uint8_t id) { return (id >= 0x20 && id <= 0x22) || (id >= 0x30 && id <= 0x37) || id == 0x3E || id == 0x3F; }
inline int AccAt(uint8_t id) { return id == 0x31 || id == 0x33 || id == 0x35 || id == 0x37 ? 3 : 0; }
// The core buttons as WPAD bits: Left Right Down Up Plus in the first byte, 2 1 B A Minus and HOME in the second.
// Bits 0x60 of both bytes are the accelerometer's low bits, 0x80 of the first is unused.
inline uint16_t Buttons(const uint8_t* r) { return (uint16_t)((r[1] & 0x1F) | (r[2] & 0x9F) << 8); }
// The 10-bit counts: X has two low bits (first byte, bits 5-6), Y and Z one each (second byte, bits 5 and 6; their
// lowest bit is always 0).
inline void Counts(const uint8_t* r, int at, int out[3]) {
    out[0] = r[at] << 2 | (r[1] >> 5 & 3);
    out[1] = r[at + 1] << 2 | (r[2] >> 4 & 2);
    out[2] = r[at + 2] << 2 | (r[2] >> 5 & 2);
}
inline float Clamp(float v, float m) { return v < -m ? -m : v > m ? m : v; }
// Counts to KPAD's acc (see the top).
inline void ToKpad(const int n[3], const Calib& c, float acc[3]) {
    float g[3];
    for (int a = 0; a < 3; a++) g[a] = (float)(n[a] - c.zero[a]) / (float)(c.one[a] - c.zero[a]);
    acc[0] = Clamp(-g[0], kAccMax);
    acc[1] = Clamp(-g[2], kAccMax);
    acc[2] = Clamp(g[1], kAccMax);
}

// Builders for the output reports this layer sends.
inline Report Out(uint8_t id, bool rumble, std::initializer_list<uint8_t> rest) {
    Report r{};
    r.b[0] = id;
    int n = 1;
    for (uint8_t v : rest) r.b[n++] = v;
    if (n < 2) n = 2;
    r.b[1] |= rumble ? 1 : 0;
    r.len = n;
    return r;
}
inline Report ReadMem(bool rumble, uint16_t addr, uint16_t size) {  // EEPROM (flags 0x00), big-endian address and size
    return Out(OUT_READ, rumble, {0x00, 0x00, (uint8_t)(addr >> 8), (uint8_t)addr, (uint8_t)(size >> 8), (uint8_t)size});
}
inline uint8_t LedBits(int player) { return (uint8_t)(0x10 << (player & 3)); }  // LED 1 for remote 1, and so on

// The host side of one remote. Feed it every input report; send what Pop() gives (with Tick() called now and then,
// it asks again for replies that never came).
class Remote {
public:
    // What the game reads.
    uint16_t buttons = 0;
    float acc[3] = {0, -1, 0};  // KPAD's frame and units; face up until the first reading
    bool haveAcc = false;
    // From the status report.
    bool statusSeen = false;
    uint8_t battery = 0;  // the raw level (0-255; ~0xC0 with new batteries)
    bool lowBattery = false, extension = false;
    // Calibration: from the remote once read (calibFromRemote), the defaults until then.
    Calib calib = DefaultCalib();
    bool calibDone = false, calibFromRemote = false;
    // Any reply a write caused (a status reply, a read reply, an ack, or a data report of the kind asked for): the way
    // the host writes gets through (the write ladder in lib/wiihid.h moves on only without one).
    bool answered = false;
    // Counters, for the log and the tests.
    unsigned dataReports = 0, statusReports = 0, modeSends = 0, wrongMode = 0, ackErrors = 0;

    // `player` < 0: not known yet (SetPlayer lights the LED once it is).
    void Start(int player, uint32_t ms) {
        lastAccAt_ = ms;
        startedAt_ = ms;
        // Ask how it is (battery, extension; the reply also says it is really there), light its player LED, read
        // the calibration, then ask for buttons + accelerometer, continuously (bit 2: report even when nothing
        // changes, so a held tilt keeps coming).
        Push(Out(OUT_STATUS, rumble_, {0x00}));
        statusAskedAt_ = ms;
        if (player >= 0) SetPlayer(player);
        AskCalib(kCalibAddr, ms);
        SendMode();
    }
    void SetPlayer(int player) {
        player_ = player;
        Push(Out(OUT_LEDS, rumble_, {(uint8_t)(LedBits(player) | kAckMe)}));
    }
    void SetRumble(bool on) {
        if (on == rumble_) return;
        rumble_ = on;
        SendRumble();
    }
    // The motor state again (a write that carried it failed).
    void SendRumble() { Push(Out(OUT_RUMBLE, rumble_, {0x00})); }
    bool Rumble() const { return rumble_; }
    // A fresh battery reading (the game asks every 10 s, as WPAD did); the reply also brings the mode again.
    void AskStatus(uint32_t ms) {
        Push(Out(OUT_STATUS, rumble_, {0x00}));
        statusAskedAt_ = ms;
    }

    void Feed(const uint8_t* r, int n, uint32_t ms) {
        if (n < 1) return;
        const uint8_t id = r[0];
        if (HasButtons(id) && n >= 3) buttons = Buttons(r);
        if (id == IN_STATUS || id == IN_READ || id == IN_ACK || id == kMode) answered = true;
        if (id == IN_STATUS && n >= 7) {
            // Buttons, flags (battery low, extension, speaker, IR, LEDs 1-4), two zero bytes, the battery level.
            // A status report also turns data reporting off until the mode is sent again (it comes on its own when
            // an extension is plugged in or pulled out), so send it every time.
            statusSeen = true;
            statusReports++;
            lowBattery = (r[3] & 0x01) != 0;
            extension = (r[3] & 0x02) != 0;
            battery = r[6];
            SendMode();
        } else if (id == IN_READ && n >= 22) {
            // Buttons, size-1 (high nibble) and error (low), the address's low 16 bits, 16 data bytes.
            // A reply is taken whenever it comes, also after the defaults were settled on (a remote slow to wake).
            const int err = r[3] & 0x0F, size = (r[3] >> 4) + 1;
            const uint16_t addr = (uint16_t)(r[4] << 8 | r[5]);
            if (!calibFromRemote && (addr == kCalibAddr || addr == kCalibMirror)) {
                Calib c;
                if (err == 0 && size >= 10 && DecodeCalib(r + 6, &c)) {
                    calib = c;
                    calibFromRemote = true;
                    calibDone = true;
                } else if (addr == kCalibAddr) {
                    AskCalib(kCalibMirror, ms);  // damaged: the copy (also when the reply came late)
                } else if (addr == kCalibMirror) {
                    calibDone = true;  // both damaged: the defaults, and no more asking (it did answer)
                    calibAnswered_ = true;
                }
            }
        } else if (id == IN_ACK && n >= 5) {
            if (r[4] != 0) ackErrors++;
            if (r[3] == OUT_MODE && r[4] != 0 && (!modeErrAt_ || ms - modeErrAt_ > 500)) {  // refused: again, at most twice a second
                modeErrAt_ = ms ? ms : 1;
                SendMode();
            }
        } else if (id >= 0x30 && id <= 0x3F) {
            // Data back after a gap of over a second (a quick power cycle, a stall): its player LED again, which the
            // remote may have lost.
            if (haveData_ && ms - lastDataAt_ > 1000 && player_ >= 0) SetPlayer(player_);
            dataReports++;
            lastDataAt_ = ms;
            haveData_ = true;
            nearEmpty = n >= 2 && (r[1] & 0x80) != 0;  // WPAD's "nearly empty" bit, in every data report
            if (id != kMode) {
                // Reports of another kind (button-only 0x30 after a lost mode write, or another program changed it):
                // the mode again, at most twice a second, or the tilt would stay where it was.
                wrongMode++;
                if (!wrongAt_ || ms - wrongAt_ >= 500) {
                    wrongAt_ = ms ? ms : 1;
                    SendMode();
                }
            }
            int at = n >= 6 ? AccAt(id) : 0;
            if (at) {
                int c[3];
                Counts(r, at, c);
                ToKpad(c, calib, acc);
                haveAcc = true;
                lastAccAt_ = ms;
            }
        }
    }

    // Asks again for what didn't come: the status reply within 1 s (some remotes miss the first report after
    // connecting), the calibration within 0.5 s (three tries, then the defaults, and then every 3 s while no reply has
    // come, up to 20 more times), and the data reports (the mode again) when none has come for 1 s.
    void Tick(uint32_t ms) {
        if (!statusSeen && ms - statusAskedAt_ > 1000) AskStatus(ms);
        if (!calibDone && ms - calibAskedAt_ > 500) {
            if (++calibTries >= 3) calibDone = true;
            else AskCalib(calibAsked_, ms);
        } else if (calibDone && !calibFromRemote && !calibAnswered_ && lateTries_ < 20 && ms - calibAskedAt_ > 3000) {
            lateTries_++;
            AskCalib(kCalibAddr, ms);
        }
        if (statusSeen && ms - (haveData_ ? lastDataAt_ : startedAt_) > 1000 && ms - modeAt_ > 1000) {
            SendMode();
            modeAt_ = ms;
        }
    }
    int calibTries = 0;

    int Pending() const { return count_; }
    Report Pop() {
        Report r = queue_[head_];
        head_ = (head_ + 1) % kQueue;
        count_--;
        return r;
    }
    // When the last data report came (the start, before the first), and the last with the accelerometer.
    uint32_t LastDataAt() const { return haveData_ ? lastDataAt_ : startedAt_; }
    uint32_t LastAccAt() const { return lastAccAt_; }
    bool nearEmpty = false;

private:
    void Push(const Report& r) {
        if (count_ == kQueue) return;  // the remote isn't taking them: drop the newest
        queue_[(head_ + count_) % kQueue] = r;
        count_++;
    }
    void SendMode() {
        Push(Out(OUT_MODE, rumble_, {(uint8_t)(0x04 | kAckMe), kMode}));  // continuous, confirmed: 12 06 31
        modeSends++;
    }
    void AskCalib(uint16_t addr, uint32_t ms) {
        calibAsked_ = addr;
        calibAskedAt_ = ms;
        Push(ReadMem(rumble_, addr, 10));
    }
    static const int kQueue = 16;
    Report queue_[kQueue];
    int head_ = 0, count_ = 0;
    bool rumble_ = false, haveData_ = false, calibAnswered_ = false;
    int player_ = -1, lateTries_ = 0;
    uint16_t calibAsked_ = 0;
    uint32_t startedAt_ = 0, statusAskedAt_ = 0, calibAskedAt_ = 0, lastDataAt_ = 0, lastAccAt_ = 0, modeAt_ = 0, modeErrAt_ = 0,
             wrongAt_ = 0;
};

// The Wii Remote page's steering settings on a remote's acc.z, before the game sees it (sdk/input.cpp; the launcher's
// gauge shows the same). On the Wii the truck is fully turned at |acc.z| 0.461, a turn of about 27.4 degrees
// (acc.z = -sin(turn); TruckSteer below):
// - lockDeg: the turn at which the truck is fully turned instead (controls.wiimote_lock), by scaling sin(turn) by
//   0.461/sin(lock). 27, the Wii's (rounded), is taken as the Wii's exactly;
// - deadDeg: degrees taken off the turn before that (controls.wiimote_deadzone, in tenths), on top of the game's own
//   dead zones (the truck steers from about 3.7 degrees);
// - invert: the remote steers the other way (controls.wiimote_invert).
// The Wii's settings (27, 0, false) give acc.z back unchanged.
const float kWiiFullLock = 27;        // the setting that is the Wii's
const float kTruckFullZ = 0.4609f;    // |acc.z| at which the truck is fully turned on the Wii (TC reader-94, 12-31)
inline float SteerZ(float accZ, float lockDeg, float deadDeg, bool invert) {
    float z = accZ;
    if (deadDeg > 0 || lockDeg != kWiiFullLock) {
        const float s = z < -1 ? -1 : z > 1 ? 1 : z;
        float turn = asinf(-s) * 57.2957795f;  // degrees, right +
        const float a = fabsf(turn) - (deadDeg > 0 ? deadDeg : 0);
        turn = a > 0 ? (turn < 0 ? -a : a) : 0;
        const float lock = lockDeg == kWiiFullLock ? asinf(kTruckFullZ) * 57.2957795f : lockDeg < 5 ? 5 : lockDeg > 90 ? 90 : lockDeg;
        z = -sinf(turn / 57.2957795f) * kTruckFullZ / sinf(lock / 57.2957795f);
        if (fabsf(accZ) > 1) z *= fabsf(accZ);  // a shake past 1 g keeps its size
    }
    return invert ? -z : z;
}

// The game's own reading of a remote held sideways (build/gamesrc/game/rjoy.cpp UpdateJoystickInput), for pages that
// show what the truck gets: steering from acc.z through CalculateSteerResponse (full at acc.z -0.5, nothing until
// |2 acc.z| passes 0.05), lean from -atan2(acc.x, -acc.y) over 3 pi / 4 (+ is the nose up).
inline float GameDeadClamp(float x, float dead) {
    const float k = 1 / (1 - dead);
    if (x >= 0) return x < dead ? 0 : k * (x - dead) > 1.5f ? 1.5f : k * (x - dead);
    return x > -dead ? 0 : k * (x + dead) < -1.5f ? -1.5f : k * (x + dead);
}
inline float GameSteer(float accZ) {
    float x = -2 * accZ;
    x = x < -1 ? -1 : x > 1 ? 1 : x;
    return 0.5f * (GameDeadClamp(x - 0.05f, 0.1f) + GameDeadClamp(x + 0.05f, 0.1f));
}
inline float GameLean(const float acc[3]) {
    const float y = 4 * atan2f(acc[0], -acc[1]) / (3 * 3.14159265f);
    return y < -1 ? -1 : y > 1 ? 1 : y;
}
// The same with a forward/back angle taken as level (controls.wiimote_level = held, sdk/input.cpp): turning gravity
// back by that angle takes it off the lean's angle.
inline float GameLeanFrom(const float acc[3], float levelRad) {
    const float y = 4 * (atan2f(acc[0], -acc[1]) - levelRad) / (3 * 3.14159265f);
    return y < -1 ? -1 : y > 1 ? 1 : y;
}
// What the truck then steers by: physdriver.cpp's ApplyDeadzoneAndOvershoot on that response, with Init's steerDead
// 0.05 and steerOver 0.1 (a Wii Remote's path). At the Wii's settings the truck steers from |acc.z| 0.064 (a turn of
// about 3.7 degrees) and fully at 0.461 (about 27.4 degrees); GameSteer alone: 0.025 and 0.5 (TC reader-94, 12-31).
inline float DeadOver(float v, float dead, float over) {
    float t = (1 + dead + over) * (v < 0 ? -v : v) - dead;
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    return v >= 0 ? t : -t;
}
inline float TruckSteer(float accZ) { return DeadOver(GameSteer(accZ), 0.05f, 0.1f); }

// The gravity a remote held sideways (the D-pad on the left, as the game wants it) reads in KPAD's frame, rolled
// `roll` degrees like a steering wheel (right +) and tipped `pitch` degrees (its top edge back toward the player +,
// which leans the truck back). Level: (0, -1, 0). Full right lock at 30 degrees (acc.z = -0.5).
inline void SidewaysAcc(float rollDeg, float pitchDeg, float acc[3]) {
    const float r = rollDeg / 57.2957795f, p = pitchDeg / 57.2957795f;
    acc[0] = sinf(p) * cosf(r);
    acc[1] = -cosf(r) * cosf(p);
    acc[2] = -sinf(r);
}

// A pretend remote (the device side), for tests and NICECRASH_WIIMOTE_FAKE: answers the status request, reads its
// calibration block, takes the reporting mode, LEDs and rumble, and sends data reports at 100 a second from a pose and
// buttons the caller sets.
class FakeRemote {
public:
    Calib calib{{0x204, 0x1FC, 0x208}, {0x26A, 0x262, 0x26E}};  // ~102 counts a g, a little off centre, as real ones are
    bool damageCalib = false, damageBoth = false;  // tests: a bad checksum in the block (and its copy)
    bool missFirstStatus = false;                  // tests: swallow the first status request
    bool noStatus = false;                         // tests: never answer a status request
    int dropReads = 0;                             // tests: swallow this many memory reads (a remote slow to wake)
    uint8_t leds = 0, mode = 0x30, battery = 0xC8;
    bool continuous = false, rumble = false, lowBattery = false;
    uint16_t buttons = 0;
    float grav[3] = {0, -1, 0};  // the pose as KPAD's acc (SidewaysAcc)
    unsigned writes = 0, acked = 0;

    // Host to device.
    void Write(const uint8_t* r, int n) {
        if (n < 2) return;
        writes++;
        rumble = (r[1] & 1) != 0;  // every output report carries the rumble bit
        if ((r[1] & kAckMe) && (r[0] == OUT_LEDS || r[0] == OUT_MODE)) acked++, Queue(Ack(r[0], 0));
        switch (r[0]) {
            case OUT_LEDS:
                leds = r[1] & 0xF0;
                break;
            case OUT_MODE:
                if (n >= 3) {
                    continuous = (r[1] & 0x04) != 0;
                    mode = r[2];
                    lastSent_ = 0;
                }
                break;
            case OUT_STATUS:
                if (noStatus) break;
                if (missFirstStatus) {
                    missFirstStatus = false;
                    break;
                }
                Queue(Status());
                break;
            case OUT_READ:
                if (dropReads > 0) {
                    dropReads--;
                    break;
                }
                if (n >= 7) Queue(ReadReply((uint16_t)(r[3] << 8 | r[4]), (uint16_t)(r[5] << 8 | r[6])));
                break;
            default:
                break;
        }
    }
    // Device to host: a reply if one is waiting, else a data report when one is due (every 10 ms in continuous
    // mode). False when there is nothing to send.
    bool Read(uint32_t ms, Report* out) {
        if (count_) {
            *out = queue_[head_];
            head_ = (head_ + 1) % kQueue;
            count_--;
            return true;
        }
        // ms < lastSent_ + 10, not ms - lastSent_ < 10: at ms 0 (lastSent_ then 1) the difference wraps and it never stops.
        if (mode < 0x30 || !continuous || (lastSent_ && ms < lastSent_ + 10)) return false;
        lastSent_ = ms ? ms : 1;
        *out = Data();
        return true;
    }
    // A status report, as the remote sends when an extension is plugged in (data reporting stops after it).
    void PlugExtension(bool in) {
        extension_ = in;
        continuous = false;
        mode = 0x30;
        Queue(Status());
    }
    Report Data() const {
        Report r{};
        r.b[0] = mode;
        r.b[1] = (uint8_t)(buttons & 0x1F);
        r.b[2] = (uint8_t)(buttons >> 8 & 0x9F);
        r.len = 3;
        if (AccAt(mode)) {
            // KPAD's acc back to counts: X = -acc.x, Y = acc.z, Z = -acc.y (in g).
            const float g[3] = {-grav[0], grav[2], -grav[1]};
            int c[3];
            for (int a = 0; a < 3; a++) {
                float v = calib.zero[a] + g[a] * (calib.one[a] - calib.zero[a]);
                c[a] = (int)lroundf(v);
                c[a] = c[a] < 0 ? 0 : c[a] > 1023 ? 1023 : c[a];
            }
            c[1] &= ~1;  // Y and Z have no lowest bit on the wire
            c[2] &= ~1;
            r.b[1] |= (uint8_t)((c[0] & 3) << 5);
            r.b[2] |= (uint8_t)((c[1] & 2) << 4 | (c[2] & 2) << 5);
            r.b[3] = (uint8_t)(c[0] >> 2);
            r.b[4] = (uint8_t)(c[1] >> 2);
            r.b[5] = (uint8_t)(c[2] >> 2);
            r.len = 6;
        }
        if (mode >= 0x32) r.len = kMaxReport;  // extension / IR bytes: zero here
        return r;
    }

private:
    Report Ack(uint8_t cmd, uint8_t err) const {
        Report r{};
        r.b[0] = IN_ACK;
        r.b[1] = (uint8_t)(buttons & 0x1F);
        r.b[2] = (uint8_t)(buttons >> 8 & 0x9F);
        r.b[3] = cmd;
        r.b[4] = err;
        r.len = 5;
        return r;
    }
    Report Status() const {
        Report r{};
        r.b[0] = IN_STATUS;
        r.b[1] = (uint8_t)(buttons & 0x1F);
        r.b[2] = (uint8_t)(buttons >> 8 & 0x9F);
        r.b[3] = (uint8_t)((lowBattery ? 1 : 0) | (extension_ ? 2 : 0) | leds);
        r.b[6] = battery;
        r.len = 7;
        return r;
    }
    Report ReadReply(uint16_t addr, uint16_t size) const {
        Report r{};
        r.b[0] = IN_READ;
        r.b[1] = (uint8_t)(buttons & 0x1F);
        r.b[2] = (uint8_t)(buttons >> 8 & 0x9F);
        r.b[4] = (uint8_t)(addr >> 8);
        r.b[5] = (uint8_t)addr;
        r.len = kMaxReport;
        if ((addr == kCalibAddr || addr == kCalibMirror) && size >= 1 && size <= 16) {
            uint8_t d[10];
            EncodeCalib(calib, d);
            if (damageCalib && (addr == kCalibAddr || damageBoth)) d[9] ^= 0x5A;
            memcpy(r.b + 6, d, 10);
            r.b[3] = (uint8_t)((size - 1) << 4);
        } else {
            r.b[3] = 0xF8;  // error 8: no such address
        }
        return r;
    }
    void Queue(const Report& r) {
        if (count_ == kQueue) return;
        queue_[(head_ + count_) % kQueue] = r;
        count_++;
    }
    static const int kQueue = 8;
    Report queue_[kQueue];
    int head_ = 0, count_ = 0;
    uint32_t lastSent_ = 0;
    bool extension_ = false;
};

}  // namespace wiiproto
