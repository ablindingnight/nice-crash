// Host SDK: Wii Remote (WPAD/KPAD) and GameCube pad (PAD). Remote 1 (chan 0) is always connected and driven by
// the keyboard and pad 1; remotes 2-4 appear when pads 2-4 are plugged in (XInput or DirectInput: see Slot).
// Keyboard (the defaults; the launcher remaps keys and pad buttons, lib/bindings.h):
//   2 = 2 (confirm / accelerate: the remote is held sideways), 1 = 1 (back / brake), A = A, B = B,
//   = / + = Plus, - = Minus, Enter or Home = HOME (as in Dolphin's default keyboard mapping),
//   arrow keys = D-pad (the remote is held sideways, so the pad is rotated: screen-up is the pad's Right).
//   Shift + Up/Down (or W/S) leans the truck (the remote tilted forward/back); Left/Right (A/D) steer.
// NICECRASH_INPUT="<frame>:<button>[,...]" presses buttons on given retrace frames (held for 6 frames), for
// scripted bring-up runs. Buttons: A B 1 2 PLUS MINUS HOME UP DOWN LEFT RIGHT (screen directions), or KEY_<name> /
// PAD_<name> (lib/bindings.h names) for a key or pad 1 button that goes through the mappings; PAD_DUP / PAD_DDOWN /
// PAD_DLEFT / PAD_DRIGHT for pad 1's D-pad.
// POINT_<x>_<y> puts the pointer there, in percent of the screen, until the next POINT (the HOME menu).
#define WIN32_LEAN_AND_MEAN
#define DIRECTINPUT_VERSION 0x0800
#include <windows.h>
#include <dinput.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "kiosk.h"
#include "sdk.h"
#include "hostcfg.h"
#include "bindings.h"
#include "settings.h"
#include "winraise.h"
#include "motion.h"
#include "wiihid.h"
#include "wiimote.h"
#include "wiiproto.h"
#include "dijoy.h"
#include "wheel.h"
#include "prompts.h"

typedef void (*WPADConnectCallback)(s32 chan, s32 result);
typedef void (*WPADInfoCallback)(s32 chan, s32 result);

#define WPAD_STATE_SETUP 3
#define WPAD_ERR_NONE 0
#define WPAD_ERR_NO_CONTROLLER (-1)

// WPAD button bits (core remote).
enum : u32 {
    BTN_LEFT = 0x0001, BTN_RIGHT = 0x0002, BTN_DOWN = 0x0004, BTN_UP = 0x0008, BTN_PLUS = 0x0010,
    BTN_2 = 0x0100, BTN_1 = 0x0200, BTN_B = 0x0400, BTN_A = 0x0800, BTN_MINUS = 0x1000, BTN_HOME = 0x8000,
    // Script-only stick bits (never reach the game).
    STICK_UP = 0x10000000, STICK_DOWN = 0x20000000, STICK_LEFT = 0x40000000, STICK_RIGHT = 0x80000000,
};

// The game's view of KPADStatus (rjoy.cpp KStatus, 0x88 bytes).
struct KStatus {
    u32 hold, trig, release;  // 0x0
    f32 accX, accY, accZ;     // 0xC
    u8 pad18[0x20 - 0x18];
    f32 posX, posY;           // 0x20: the pointer, -1..1 (x right, y down)
    u8 pad28[0x5C - 0x28];
    s32 devType;              // 0x5C
    u8 pad60[0x84 - 0x60];
    s8 dpdValid;              // 0x84: > 0 when the pointer is on screen
    s8 err;                   // 0x85
    u8 pad86[2];
};
static_assert(sizeof(KStatus) == 0x88, "KStatus layout");

u32 sdk_vi_retrace_count();
bool sdk_vi_has_focus();
bool sdk_vi_pointer(float* x, float* y);
bool sdk_vi_mouse_button();
bool sdk_vi_no_real_input();
u8 IsHomeButtonActive(void);  // game/homebtn.cpp: the HOME menu is up

static WPADConnectCallback g_connectCb[4];
static bool g_announced[4] = {true, false, false, false};  // remotes the game was told are connected (WPADProbe)
static u32 g_prevHold;

struct Scripted {
    u32 frame;
    u32 bits;
    u32 len = 6;  // frames held ("frame+len:buttons")
    u32 key = 0, pad = 0;  // KEY_ / PAD_ entries: a virtual key / lib/bindings.h pad bits
    bool point = false;    // POINT_<x>_<y>: the pointer, in percent of the screen, until the next one
    f32 px = 0, py = 0;
};
static Scripted g_script[1024];
static int g_nscript = -1;
// NICECRASH_INPUT2 (testing): the same kind of script for remote 2, which then counts as connected without a pad
// (Versus and other two-player menus in scripted runs). NICECRASH_INPUT2_GONE=<retrace>: from then on it is
// unplugged (the missing-controller messages).
static Scripted g_script2[256];
static int g_nscript2 = -1;
static bool Remote2Scripted() {
    static const bool on = getenv("NICECRASH_INPUT2") != nullptr;
    static const char* gone = getenv("NICECRASH_INPUT2_GONE");
    static const unsigned goneAt = gone ? (unsigned)strtoul(gone, nullptr, 10) : 0;
    return on && !(goneAt && sdk_vi_retrace_count() >= goneAt);
}

static u32 ButtonBits(const char* name) {
    struct { const char* n; u32 b; } map[] = {
        {"A", BTN_A}, {"B", BTN_B}, {"1", BTN_1}, {"2", BTN_2}, {"PLUS", BTN_PLUS}, {"MINUS", BTN_MINUS},
        {"HOME", BTN_HOME}, {"STICKUP", STICK_UP}, {"STICKDOWN", STICK_DOWN}, {"STICKLEFT", STICK_LEFT},
        {"STICKRIGHT", STICK_RIGHT}, {"UP", BTN_RIGHT}, {"DOWN", BTN_LEFT}, {"LEFT", BTN_UP}, {"RIGHT", BTN_DOWN}};
    for (auto& m : map)
        if (!_stricmp(m.n, name)) return m.b;
    return 0;
}

static int ParseScript(const char* s, Scripted* out, int cap) {
    int n = 0;
    if (!s) return 0;
    static char buf[32768];
    strncpy(buf, s, sizeof buf - 1);
    buf[sizeof buf - 1] = 0;
    for (char* tok = strtok(buf, ","); tok && n < cap; tok = strtok(nullptr, ",")) {
        char* c = strchr(tok, ':');
        if (!c) continue;
        *c = 0;
        out[n].frame = (u32)atoi(tok);
        const char* plus = strchr(tok, '+');  // "4000+1500:2" holds 2 for 1500 retraces
        out[n].len = plus ? (u32)atoi(plus + 1) : 6;
        out[n].bits = ButtonBits(c + 1);
        out[n].key = !_strnicmp(c + 1, "KEY_", 4) ? bind::Code(false, c + 5) : 0;
        out[n].pad = !_strnicmp(c + 1, "PAD_", 4) ? bind::Code(true, c + 5) & 0xFFFF : 0;
        static const struct { const char* name; u32 bit; } dpad[] = {  // the pad's D-pad (no mapping name of its own)
            {"PAD_DUP", 0x1}, {"PAD_DDOWN", 0x2}, {"PAD_DLEFT", 0x4}, {"PAD_DRIGHT", 0x8}};
        for (const auto& d : dpad)
            if (!_stricmp(c + 1, d.name)) out[n].pad = d.bit;
        int x, y;
        if (sscanf(c + 1, "POINT_%d_%d", &x, &y) == 2) {
            out[n].point = true;
            out[n].px = x / 50.0f - 1.0f;
            out[n].py = y / 50.0f - 1.0f;
        }
        n++;
    }
    return n;
}
static void LoadScript() { g_nscript = ParseScript(getenv("NICECRASH_INPUT"), g_script, 1024); }
static u32 Script2Hold() {
    if (g_nscript2 < 0) g_nscript2 = ParseScript(getenv("NICECRASH_INPUT2"), g_script2, 256);
    u32 hold = 0, now = sdk_vi_retrace_count();
    for (int i = 0; i < g_nscript2; i++)
        if (now >= g_script2[i].frame && now < g_script2[i].frame + g_script2[i].len) hold |= g_script2[i].bits;
    return hold;
}

// Keys pressed since the last read (sdk/vi.cpp's window procedure calls sdk_input_key_down): a quick tap between
// two game frames still counts once. CurrentHold clears them after each read.
static bool g_keyTapped[256];
// The Nice Crash menu (sdk/menu.cpp): Esc, Tab (game.menu_on_tab), the pad's Start or a Wii Remote's + held 0.5 s ask for it; never
// while the game's HOME menu is up. While it is open every key goes to it.
static volatile bool g_menuRequest;
bool sdk_menu_open();
void sdk_menu_key(unsigned vk);
bool sdk_input_take_menu_request() {
    bool r = g_menuRequest;
    g_menuRequest = false;
    return r;
}
// Alt+Enter is the window's full screen toggle (sdk/vi.cpp), not the HOME button, but the keyboard is read by polling
// and Enter is HOME: from the toggle until Enter is let go, Enter is not the game's. Set by the window procedure at the
// toggle (a poll can be a retrace or more ahead of its message) and by the poll itself when Enter comes down with Alt
// held; cleared when Enter is up (a poll or its key-up message) or a new press of it arrives.
static std::atomic<bool> g_altEnter;
void sdk_input_alt_enter(bool on) { g_altEnter = on; }
bool sdk_input_alt_enter_active() { return g_altEnter; }
void sdk_input_key_down(unsigned vk) {
    if (sdk_menu_open()) {
        sdk_menu_key(vk);
        return;
    }
    if ((vk == VK_ESCAPE || (vk == VK_TAB && host_cfg().menuOnTab)) && !IsHomeButtonActive()) {
        g_menuRequest = true;
        return;
    }
    if (vk < 256) g_keyTapped[vk] = true;
}
// Release latch: keys and pad buttons still held when the menu closes don't reach the game until let go.
static bool g_swallowKey[256];
static WORD g_swallowPad[4];
static u16 g_swallowWii[4];  // the same for real Wii Remotes (their WPAD bits)
static bool g_scriptKey[256];  // NICECRASH_INPUT KEY_<name>: held now
static u32 g_scriptPad;        // NICECRASH_INPUT PAD_<name>: held now (pad 1)
static bool KeyState(int vk) {
    if (vk < 256 && g_scriptKey[vk]) return true;
    // The real keyboard only with focus (a script's KEY_ entries get here without it).
    if (!sdk_vi_has_focus() || sdk_vi_no_real_input()) return false;
    bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
    if (vk < 256 && g_swallowKey[vk]) {
        if (down) return false;
        g_swallowKey[vk] = false;
    }
    return down || (vk < 256 && g_keyTapped[vk]);
}
static bool AltHeld() {  // either Alt: a script's, or the real one
    if (g_scriptKey[VK_MENU]) return true;
    return sdk_vi_has_focus() && !sdk_vi_no_real_input() && (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
}
static bool EnterDown() { return g_scriptKey[VK_RETURN] || (GetAsyncKeyState(VK_RETURN) & 0x8000) != 0; }
static bool Key(int vk) {
    if (vk != VK_RETURN) return KeyState(vk);  // (the main Enter and the numpad's are both VK_RETURN)
    // The window's thread clears the latch at Enter's key-up, right after Enter is up: read it before the key, so a
    // poll that straddles the release sees the latch or the key up, never the key down with the latch gone (that was
    // one HOME press in about 6 Alt+Enter presses held longer than Alt, Wine on the NucBox).
    bool latched = g_altEnter;
    const bool k = KeyState(vk);
    // Let go of: the key itself, not "not read" (a swallowed key, or no focus for a moment after the toggle's window
    // change, must not end it while Enter is still held: its next repeat would be HOME).
    if (!EnterDown()) g_altEnter = false;
    if (!k) return false;
    if (!latched && AltHeld()) g_altEnter = latched = true;  // Enter came down with Alt held (or Alt came first): the toggle's
    return !latched;
}
// The mappings (controls.key_* / controls.pad_*). Read at start, and again whenever settings.ini changes (the launcher's
// Settings > Controls page edits it while the game runs): checked twice a second. "none" is a button-less action.
struct Binds {
    std::vector<unsigned> key[bind::COUNT];
    u32 pad[bind::COUNT];
    u32 wheel[bind::COUNT];  // a steering wheel's own buttons ("Wheel11"), by number
    bool backMenu;           // controls.back_menu: Back opens the Nice Crash menu
};
static const Binds* BuildBinds() {
    Binds* r = new Binds{};
    r->backMenu = Settings_Get("controls.back_menu")[0] == '1';
    const auto keys = bind::Load(false, Settings_Get), pads = bind::Load(true, Settings_Get);
    for (int a = 0; a < bind::COUNT; a++) {
        r->key[a] = keys[a];
        for (unsigned c : pads[a]) (bind::WheelCode(c) ? r->wheel[a] |= 1u << (c - bind::WHEEL_FIRST) : r->pad[a] |= c);
    }
    return r;
}
static const Binds& TheBinds() {
    static std::atomic<const Binds*> cur{BuildBinds()};
    static std::atomic<ULONGLONG> checkedAt{GetTickCount64()};
    static std::atomic<ULONGLONG> stamp{0};  // the file's last write time when the mappings were read
    auto fileStamp = [] {
        WIN32_FILE_ATTRIBUTE_DATA d;
        if (!GetFileAttributesExA(Settings_Path(), GetFileExInfoStandard, &d)) return (ULONGLONG)0;
        return ((ULONGLONG)d.ftLastWriteTime.dwHighDateTime << 32) | d.ftLastWriteTime.dwLowDateTime;
    };
    static const bool once = (stamp = fileStamp(), true);
    (void)once;
    const ULONGLONG now = GetTickCount64();
    ULONGLONG last = checkedAt;
    if (now - last >= 500 && checkedAt.compare_exchange_strong(last, now)) {
        const ULONGLONG st = fileStamp();
        if (st != stamp) {
            stamp = st;
            Settings_Reload();
            cur = BuildBinds();  // the old one is left (it is small, and another thread may be reading it)
            sdk_log("buttons: settings.ini changed, mappings read again");
        }
    }
    return *cur.load();
}
static bool KeyFor(int action) {
    bool on = false;
    for (unsigned vk : TheBinds().key[action]) on |= Key((int)vk);  // every one: Key also lets go of swallowed keys
    return on;
}

// patches/random-truck-key: the vehicle picker's poll asks every frame. R going down there is the Wii keyboard's
// 'r' (a random vehicle), unless the player gave R a job of their own. The remote + 1 of the keyboard, else 0.
static int KeysChan();
extern "C" int port_random_pick_key(void) {
    static bool was;
    bool now = Key('R');
    for (int a = 0; a < bind::COUNT && now; a++)
        for (unsigned vk : TheBinds().key[a]) now &= vk != 'R';
    const bool down = now && !was;
    was = now;
    return down ? KeysChan() + 1 : 0;
}

// ---- Pads: XInput and DirectInput (both part of Windows, loaded at run time; nothing to install) ----
// Pad slots 0-3 are the connected XInput pads first, then DirectInput game controllers that are not XInput
// devices (those show up in both APIs). Slot n drives remote n+1, held sideways as Excite Truck wants it:
//   A = 2 (accelerate / OK; the right trigger too with "Right trigger = gas"), B or left trigger = 1 (brake / back),
//   left stick = tilt (left/right steers, forward/back leans the truck in the air),
//   D-pad = the remote's D-pad (menus), X, RB or right trigger = turbo (the D-pad's "up"), Start = +, LB = -,
//   Back = HOME, right stick click = A (Reset). These are the defaults (lib/settings.cpp controls.pad_*).
// A DirectInput pad is read as an XInput one (buttons by position, see dipad in lib/dijoy.h). The game's rumble
// (WPADControlMotor) runs XInput pads' motors.
struct XState {
    DWORD packet;
    WORD buttons;
    BYTE lt, rt;
    SHORT lx, ly, rx, ry;
};
struct XVibration {
    WORD left, right;
};
typedef DWORD(WINAPI* XGetState)(DWORD, XState*);
typedef DWORD(WINAPI* XSetState)(DWORD, XVibration*);
struct XCaps {
    BYTE type, subType;  // subType 2 = a steering wheel
    WORD flags;
    BYTE rest[16];  // XINPUT_GAMEPAD, XINPUT_VIBRATION
};
typedef DWORD(WINAPI* XGetCaps)(DWORD, DWORD, XCaps*);
static XGetCaps p_XInputGetCapabilities;
static XGetState p_XInputGetState;
static XSetState p_XInputSetState;
// XInputGetCapabilitiesEx: exported by number only (108, xinput1_4.dll); unlike the rest of XInput it names the maker.
struct XCapsEx {
    BYTE caps[20];  // XINPUT_CAPABILITIES
    WORD vendor, product, version, pad;
    DWORD id;
};
static DWORD(WINAPI* p_XInputGetCapabilitiesEx)(DWORD one, DWORD user, DWORD flags, XCapsEx* out);
enum : WORD { XDUP = 0x1, XDDOWN = 0x2, XDLEFT = 0x4, XDRIGHT = 0x8, XSTART = 0x10, XBACK = 0x20, XLB = 0x100,
              XRB = 0x200, XA = 0x1000, XB = 0x2000, XX = 0x4000, XY = 0x8000 };

static bool LoadXInput() {
    static int ok = -1;
    if (ok >= 0) return ok;
    HMODULE m = LoadLibraryA("xinput1_4.dll");
    if (!m) m = LoadLibraryA("xinput9_1_0.dll");
    if (m) {
        p_XInputGetState = (XGetState)(void*)GetProcAddress(m, "XInputGetState");
        p_XInputGetCapabilities = (XGetCaps)(void*)GetProcAddress(m, "XInputGetCapabilities");
        p_XInputSetState = (XSetState)(void*)GetProcAddress(m, "XInputSetState");
        if (GetModuleHandleA("xinput1_4.dll") == m)
            p_XInputGetCapabilitiesEx = (decltype(p_XInputGetCapabilitiesEx))(void*)GetProcAddress(m, (LPCSTR)(uintptr_t)108);
    }
    ok = p_XInputGetState != nullptr;
    sdk_log("XInput %s", ok ? "available" : "not found");
    return ok;
}

// Who made XInput pad `user`: vendor and product id. False where Windows doesn't say (Wine, xinput9_1_0).
static bool XInputMaker(int user, WORD* vendor, WORD* product) {
    XCapsEx x{};
    if (!p_XInputGetCapabilitiesEx || p_XInputGetCapabilitiesEx(1, (DWORD)user, 0, &x) != 0 || !x.vendor) return false;
    *vendor = x.vendor;
    *product = x.product;
    return true;
}

// DirectInput 8 (dinput8.dll; its data format: lib/dijoy.h).
void* sdk_vi_hwnd();
static IDirectInput8A* g_di;
struct DiPad {
    IDirectInputDevice8A* dev;
    GUID inst;
    bool lost;
    DWORD product;  // DIDEVICEINSTANCE guidProduct.Data1: product id << 16 | vendor id
    char name[64];  // the product name Windows gives it (the Controllers list)
    bool bt;        // connected over Bluetooth (its device path names the Bluetooth HID service)
    bool isWheel;   // a steering wheel (lib/wheel.h)
    wheel::State wheel;
    bool supplemental;  // DirectInput calls it an extra part of something, not a pad (see SeenPad)
    bool clicks;        // its buttons 11 and 12 are the stick clicks (dipad::HasClicks)
};
static DiPad g_diPads[4];
static bool IsDs4Product(DWORD pr) { return pr == 0x05C4054C || pr == 0x09CC054C || pr == 0x0BA0054C; }
static int g_nDi;
// g_diPads/g_nDi and the slot table change on the scanner thread and are read on the polling thread: g_devLock is
// held only for those short changes and for one polling pass, never across the slow scan itself.
static CRITICAL_SECTION g_devLock;

static bool LoadDInput() {
    static int ok = -1;
    if (ok >= 0) return ok;
    ok = 0;
    if (getenv("NICECRASH_NODINPUT")) return false;
    HMODULE m = LoadLibraryA("dinput8.dll");
    typedef HRESULT(WINAPI * Create_t)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
    Create_t create = m ? (Create_t)(void*)GetProcAddress(m, "DirectInput8Create") : nullptr;
    if (create && SUCCEEDED(create(GetModuleHandleA(nullptr), DIRECTINPUT_VERSION, kIID_IDirectInput8A, (void**)&g_di,
                                   nullptr))) {
        BuildJoyFormat();
        ok = 1;
    }
    sdk_log("DirectInput %s", ok ? "available" : "not found");
    return ok;
}

// Some pads and receivers (8BitDo Pro 3) are several devices to Windows: the pad, and its media keys or settings channel,
// which DirectInput lists as "supplemental" game controllers under the same product id. Those are no players of their own.
// The scan's devices are gathered first, as the extra parts may be listed before the pad.
static std::vector<DIDEVICEINSTANCEA> g_seenPads;  // scanner thread only
static BOOL CALLBACK SeenPad(LPCDIDEVICEINSTANCEA inst, LPVOID) {
    g_seenPads.push_back(*inst);
    return DIENUM_CONTINUE;
}
static bool ExtraPartOfPad(bool supplemental, DWORD product) {
    if (!supplemental) return false;
    for (const DIDEVICEINSTANCEA& o : g_seenPads)
        if (o.guidProduct.Data1 == product && GET_DIDEVICE_TYPE(o.dwDevType) != DI8DEVTYPE_SUPPLEMENTAL) return true;
    return false;
}

static BOOL CALLBACK EnumPad(LPCDIDEVICEINSTANCEA inst, LPVOID) {
    if (g_nDi >= 4) return DIENUM_STOP;
    const bool supplemental = GET_DIDEVICE_TYPE(inst->dwDevType) == DI8DEVTYPE_SUPPLEMENTAL;
    if (ExtraPartOfPad(supplemental, inst->guidProduct.Data1)) return DIENUM_CONTINUE;
    for (int i = 0; i < g_nDi; i++)
        if (IsEqualGUID(g_diPads[i].inst, inst->guidInstance)) return DIENUM_CONTINUE;
    IDirectInputDevice8A* d = nullptr;
    if (FAILED(g_di->CreateDevice(inst->guidInstance, &d, nullptr))) return DIENUM_CONTINUE;
    // A Switch 2 Pro Controller (057E:2069) is read by sdk/motionhid.cpp instead (slot kind 3).
    // A paired Wii Remote is listed here too ("Nintendo RVL-CNT-01", no usable buttons: day one's log had it as Player
    // 1's pad): sdk/wiimote.cpp reads it, so it takes no pad's place (left to DirectInput only where that layer is off,
    // under Wine).
    const bool wiiOwned = wiiproto::IsRemoteProduct(inst->guidProduct.Data1) && !wiihid::WineSkips();
    if (IsXInputDevice(d) || inst->guidProduct.Data1 == 0x2069057E || wiiOwned || FAILED(d->SetDataFormat(&g_joyFormat))) {
        d->Release();
        return DIENUM_CONTINUE;
    }
    if (HWND hw = (HWND)sdk_vi_hwnd()) d->SetCooperativeLevel(hw, DISCL_BACKGROUND | DISCL_NONEXCLUSIVE);
    DIPROPRANGE r{};  // every axis -32768..32767, as XInput's sticks
    r.diph.dwSize = sizeof r;
    r.diph.dwHeaderSize = sizeof(DIPROPHEADER);
    r.diph.dwHow = DIPH_DEVICE;
    r.lMin = -32768;
    r.lMax = 32767;
    d->SetProperty(DIPROP_RANGE, &r.diph);
    d->Acquire();
    EnterCriticalSection(&g_devLock);
    bool bt = false;
    {
        DIPROPGUIDANDPATH gp{};
        gp.diph.dwSize = sizeof gp;
        gp.diph.dwHeaderSize = sizeof(DIPROPHEADER);
        gp.diph.dwHow = DIPH_DEVICE;
        if (SUCCEEDED(d->GetProperty(DIPROP_GUIDANDPATH, &gp.diph))) {
            _wcslwr(gp.wszPath);
            bt = wcsstr(gp.wszPath, L"00001124-0000-1000-8000-00805f9b34fb") || wcsstr(gp.wszPath, L"bth");
        }
    }
    const bool isWheel = GET_DIDEVICE_TYPE(inst->dwDevType) == DI8DEVTYPE_DRIVING;
    g_diPads[g_nDi] = {d, inst->guidInstance, false, inst->guidProduct.Data1, {}, bt, isWheel, {}, supplemental,
                       dipad::HasClicks(GET_DIDEVICE_TYPE(inst->dwDevType), inst->guidProduct.Data1)};
    if (isWheel) {
        DIDEVCAPS caps{};
        caps.dwSize = sizeof caps;
        d->GetCapabilities(&caps);
        g_diPads[g_nDi].wheel.Init(inst->guidProduct.Data1, (int)caps.dwAxes);
        fprintf(stderr, "[pad] steering wheel %04X:%04X \"%s\": %u axes, %u buttons\n", (unsigned)(inst->guidProduct.Data1 & 0xFFFF),
                (unsigned)(inst->guidProduct.Data1 >> 16), inst->tszProductName, (unsigned)caps.dwAxes, (unsigned)caps.dwButtons);
    }
    snprintf(g_diPads[g_nDi].name, sizeof g_diPads[g_nDi].name, "%s", inst->tszProductName);
    g_nDi++;
    LeaveCriticalSection(&g_devLock);
    sdk_log("DirectInput pad %d: %s", g_nDi, inst->tszProductName);
    return DIENUM_CONTINUE;
}

// How a DirectInput pad's buttons and axes are read: lib/dijoy.h (dipad), shared with the launcher.

// A wheel's pedals and steering, beside its pad-like state (which keeps only the buttons).
struct WheelRead {
    bool on;
    bool gas, brake;
    f32 steer;  // -1..1 of the wheel's whole turn
    u32 own;    // buttons a pad has no name for, by number (bind::WHEEL_FIRST)
};
static void WheelFrom(wheel::State& w, const DIJOYSTATE& js, XState* x, WheelRead* r) {
    LONG ax[wheel::AXES] = {js.lX, js.lY, js.lZ, js.lRx, js.lRy, js.lRz, js.rglSlider[0], js.rglSlider[1]};
    f32 gas, brake;
    w.Pedals(ax, host_cfg().wheelPedals, &gas, &brake);
    r->on = true;
    r->gas = gas > 0.15f;
    r->brake = brake > 0.15f;
    r->steer = (f32)js.lX / 32767.0f;
    memset(x, 0, sizeof *x);
    const unsigned b10 = w.Buttons(js, &r->own);
    x->buttons = (WORD)(b10 & ~(bind::PAD_LT | bind::PAD_RT));
    x->lt = b10 & bind::PAD_LT ? 255 : 0;
    x->rt = b10 & bind::PAD_RT ? 255 : 0;
    // The first presses go to the log by number (from 1, as Windows and the launcher count): a report then tells which button is which on that wheel.
    static u32 was;
    static int told;
    u32 now = 0;
    for (int b = 0; b < 32; b++) now |= (js.rgbButtons[b] & 0x80) ? 1u << b : 0;
    for (int b = 0; b < 32 && told < 60; b++)
        if (now & ~was & (1u << b)) told++, fprintf(stderr, "[pad] wheel button %d pressed\n", b + 1);
    was = now;
}

static bool DiRead(int i, XState* x, WheelRead* wr) {
    DiPad& p = g_diPads[i];
    DIJOYSTATE js;
    p.dev->Poll();
    HRESULT hr = p.dev->GetDeviceState(sizeof js, &js);
    if (hr == DIERR_INPUTLOST || hr == DIERR_NOTACQUIRED) {
        p.dev->Acquire();
        p.dev->Poll();
        hr = p.dev->GetDeviceState(sizeof js, &js);
    }
    if (FAILED(hr)) {
        p.lost = true;
        return false;
    }
    memset(x, 0, sizeof *x);
    if (p.isWheel) {
        WheelFrom(p.wheel, js, x, wr);
        return true;
    }
    dipad::Read r;
    dipad::FromState(js, p.product, p.clicks, &r);
    x->buttons = r.buttons;
    x->lt = r.lt;
    x->rt = r.rt;
    x->lx = r.lx;
    x->ly = r.ly;
    x->rx = r.rx;
    x->ry = r.ry;
    return true;
}

// Pad thread: finding pads is slow (DirectInput enumeration takes hundreds of milliseconds on some PCs, and
// XInputGetState on an absent pad is slow too), so a background thread rebuilds the slot table about once a second
// and polls the pads every few milliseconds; the game thread only copies the latest states.
struct Slot {
    int kind;  // 0 none, 1 XInput, 2 DirectInput, 3 Switch 2 Pro Controller (sdk/motionhid.cpp)
    int index;
    DWORD product;  // DirectInput identity at scan time. The device array can move before the next poll.
    char name[sizeof(DiPad::name)];
};
static Slot g_slots[4];             // pad thread's table
static Slot g_slotsPub[4];          // published copy (under g_padLock)
static XState g_padState[4];        // latest states (under g_padLock)
static XState g_padLatch[4];        // buttons pressed / triggers pulled since the last read (under g_padLock)
static bool g_padOn[4];
static WheelRead g_padWheel[4], g_wheelLatch[4];  // steering wheels: latest, and pedals pressed since the last read
static CRITICAL_SECTION g_padLock;

// Runs on the scanner thread (ScanThread). The slow parts (probing absent XInput pads, DirectInput enumeration:
// ~300 ms on some PCs) hold no lock, so the polling thread keeps reading the pads meanwhile. (Before 2026-11-17 the
// scan ran on the polling thread once a second: pads went unread for ~300 ms of every second, so presses arrived
// late and a held reading triggered the menus' auto-repeat: the cursor jumped and "caught up" on the name screen.)
// Which device each remote belongs to. A pad keeps its remote while it is briefly gone (a flat battery, a Bluetooth
// blip, a wobbly cable), so remote 2's pad doesn't take over player 1's truck; after kGoneMs the remote is free and
// the pads behind it move up, as they did before (2026-12-09 review finding 5).
struct PadId {
    int kind;  // as Slot.kind; 0 = no device
    int xi;    // XInput user index
    GUID guid; // DirectInput instance
};
static PadId g_owner[4];

// g_padLock exists from the first use on any thread: the rumble hold (menu, focus pause, window drag, close) can come
// before the game's first pad read, which used to create it (review 2026-12-09 #2, finding 1).
static BOOL CALLBACK PadLockCreate(PINIT_ONCE, PVOID, PVOID*) {
    InitializeCriticalSection(&g_padLock);
    return TRUE;
}
static void PadLockInit() {
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    InitOnceExecuteOnce(&once, PadLockCreate, nullptr, nullptr);
}
static DWORD g_goneSince[4];  // GetTickCount when the owner stopped answering (0 = present)
static const DWORD kGoneMs = 5000;
static volatile LONG g_hideDoubles;  // controls.hide_doubles, refreshed from the game thread (PadState)

static bool SameId(const PadId& a, const PadId& b) {
    if (a.kind != b.kind) return false;
    if (a.kind == 2) return IsEqualGUID(a.guid, b.guid) != 0;
    return a.xi == b.xi;  // XInput user index, or the motionhid reader (kind 3)
}

static void RefreshSlots() {
    LARGE_INTEGER t0, t1, fq;
    QueryPerformanceCounter(&t0);
    Slot slots[4];
    PadId ids[4] = {};
    int n = 0;
    // NICECRASH_NO_REAL_INPUT (testing): the pads of this PC stay out, so a scripted run is the same whoever holds one.
    const bool realPads = !sdk_vi_no_real_input();
    if (realPads && LoadXInput()) {
        for (int i = 0; i < 4; i++) {
            XState s;
            if (p_XInputGetState((DWORD)i, &s) == 0) {
                ids[n] = {1, i, GUID{}};
                slots[n++] = {1, i};
            }
        }
    }
    if (realPads) {  // a started Switch 2 Pro Controller or a Bluetooth PS4 pad (sdk/motionhid.cpp)
        PadReport r;
        for (int i = 0; i < 2; i++)
            if (n < 4 && sdk_hid_pad(i, &r)) {
                ids[n] = {3, i, GUID{}};
                slots[n++] = {3, i};
            }
    }
    if (realPads && LoadDInput()) {
        g_seenPads.clear();
        g_di->EnumDevices(DI8DEVCLASS_GAMECTRL, SeenPad, nullptr, DIEDFL_ATTACHEDONLY);
        EnterCriticalSection(&g_devLock);
        for (int i = 0; i < g_nDi;) {  // drop unplugged devices, and extra parts that were listed before their pad
            if (g_diPads[i].lost || ExtraPartOfPad(g_diPads[i].supplemental, g_diPads[i].product)) {
                sdk_log("DirectInput pad %d gone", i + 1);
                g_diPads[i].dev->Unacquire();
                g_diPads[i].dev->Release();
                g_diPads[i] = g_diPads[--g_nDi];
                // Polling resumes before enumeration finishes. Keep each surviving
                // device on its remote even when it takes the removed one's index.
                for (Slot& slot : g_slots) {
                    if (slot.kind != 2) continue;
                    if (slot.index == i) slot = {};
                    else if (slot.index == g_nDi) slot.index = i;
                }
            } else {
                i++;
            }
        }
        LeaveCriticalSection(&g_devLock);
        for (const DIDEVICEINSTANCEA& i : g_seenPads)  // EnumPad locks to add
            if (EnumPad(&i, nullptr) == DIENUM_STOP) break;
        // controls.hide_doubles: with an Xbox-type pad connected, other pads are left out. DS4Windows and Steam show
        // one PlayStation pad twice (a virtual Xbox pad plus the real one), which would drive two remotes.
        bool hide = g_hideDoubles && n > 0 && ids[0].kind == 1;
        EnterCriticalSection(&g_devLock);
        // Steering wheels come first: with a pad plugged in too, the wheel drives player 1.
        for (int i = g_nDi - 1; i >= 0; i--) {
            if (!g_diPads[i].isWheel || n >= 4) continue;
            for (int k = n++; k > 0; k--) ids[k] = ids[k - 1], slots[k] = slots[k - 1];
            ids[0] = {2, 0, g_diPads[i].inst};
            slots[0] = {2, i};
        }
        // A PS4 pad on Bluetooth is read by sdk/motionhid.cpp (slot kind 3 above): its DirectInput device stops
        // moving once the pad sends full reports, so it would only be a dead second remote.
        bool hidDs4 = sdk_hid_reads_ds4();
        // A PS4 pad plugged in by cable while still paired: Windows lists it twice (USB and a Bluetooth copy that
        // never moves). With a PS4 pad on USB, Bluetooth PS4 pads are left out (two real PS4 pads, one on each, would
        // lose the Bluetooth one).
        bool usbDs4 = false;
        for (int i = 0; i < g_nDi; i++) usbDs4 |= IsDs4Product(g_diPads[i].product) && !g_diPads[i].bt;
        for (int i = 0; i < g_nDi && n < 4 && !hide; i++) {
            if (g_diPads[i].isWheel) continue;
            DWORD pr = g_diPads[i].product;
            if (IsDs4Product(pr) && (hidDs4 || (usbDs4 && g_diPads[i].bt))) continue;
            ids[n] = {2, 0, g_diPads[i].inst};
            slots[n++] = {2, i};
        }
        LeaveCriticalSection(&g_devLock);
    }
    // Present devices -> remotes: owners keep theirs, newcomers take the lowest free remote. Under g_devLock: the polling
    // thread may swap two remotes meanwhile (UntouchedGivesWay).
    EnterCriticalSection(&g_devLock);
    Slot out[4] = {};
    bool used[4] = {};
    DWORD now = GetTickCount();
    for (int c = 0; c < 4; c++) {
        if (!g_owner[c].kind) continue;
        int k = 0;
        while (k < n && (used[k] || !SameId(ids[k], g_owner[c]))) k++;
        if (k < n) {
            out[c] = slots[k];
            used[k] = true;
            g_goneSince[c] = 0;
        } else if (!g_goneSince[c]) {
            g_goneSince[c] = now ? now : 1;
            sdk_log("pad for remote %d gone: kept for %u s", c + 1, (unsigned)(kGoneMs / 1000));
        } else if (now - g_goneSince[c] > kGoneMs) {
            g_owner[c] = PadId{};
            g_goneSince[c] = 0;
        }
    }
    for (int k = 0; k < n; k++) {
        if (used[k]) continue;
        for (int c = 0; c < 4; c++) {
            if (g_owner[c].kind) continue;
            g_owner[c] = ids[k];
            out[c] = slots[k];
            used[k] = true;
            break;
        }
    }
    // Free remotes are filled from behind, so a lone pad becomes remote 1 again once the old one has been gone a while.
    for (int c = 0; c < 4; c++) {
        if (g_owner[c].kind) continue;
        for (int d = c + 1; d < 4; d++) {
            if (!g_owner[d].kind || g_goneSince[d]) continue;
            g_owner[c] = g_owner[d];
            out[c] = out[d];
            g_owner[d] = PadId{};
            out[d] = Slot{};
            break;
        }
    }
    for (Slot& sl : out) {
        if (sl.kind != 2) continue;
        const DiPad& pad = g_diPads[sl.index];
        sl.product = pad.product;
        memcpy(sl.name, pad.name, sizeof sl.name);
    }
    memcpy(slots, out, sizeof slots);
    memcpy(g_slots, slots, sizeof g_slots);
    LeaveCriticalSection(&g_devLock);
    QueryPerformanceCounter(&t1);
    QueryPerformanceFrequency(&fq);
    static int logged;
    if (logged++ < 2)
        sdk_log("pad slots refreshed in %.2f ms: %d/%d/%d/%d", (t1.QuadPart - t0.QuadPart) * 1000.0 / fq.QuadPart,
                slots[0].kind, slots[1].kind, slots[2].kind, slots[3].kind);
}

static volatile LONG g_rescanNow;  // the polling thread saw a pad stop answering: scan again at once

static DWORD WINAPI ScanThread(LPVOID) {
    for (;;) {
        RefreshSlots();
        for (int t = 0; t < 20 && !InterlockedExchange(&g_rescanNow, 0); t++) Sleep(50);  // about once a second
    }
    return 0;
}

// ---- Which controller is which player (the Nice Crash menu's Controllers row, and a corner note on changes) ----
static std::string SlotName(Slot sl) {
    if (sl.kind == 1) return "Xbox-style pad";
    if (sl.kind == 3) {
        const char* n = sdk_hid_pad_name(sl.index);
        return n ? n : "Controller";
    }
    if (sl.kind == 2) {
        if (IsDs4Product(sl.product)) return "PS4 pad (USB)";  // Windows calls every DS4 "Wireless Controller"
        return sl.name[0] ? sl.name : "Controller";
    }
    return "";
}
static SRWLOCK g_noteLock = SRWLOCK_INIT;
static std::string g_note;
static DWORD g_noteAt;
static void NoteSlotChanges(const Slot* now) {
    static Slot prev[4];
    static bool first = true;
    std::string msg;
    for (int c = 0; c < 4; c++) {
        if (!first && now[c].kind == prev[c].kind && now[c].index == prev[c].index) continue;
        if (now[c].kind) msg += (msg.empty() ? "" : ", ") + std::string("Player ") + char('1' + c) + ": " + SlotName(now[c]);
        else if (!first && prev[c].kind) msg += (msg.empty() ? "" : ", ") + std::string("Player ") + char('1' + c) + ": controller gone";
    }
    memcpy(prev, now, sizeof prev);
    first = false;
    if (msg.empty()) return;
    // In the player's log too: which controller is which player, and the way it is read (a report of "my pad does nothing"
    // needs it). Windows' own name for the model, nothing of the player's.
    fprintf(stderr, "[pad] %s |", msg.c_str());
    for (int c = 0; c < 4; c++) {
        if (!now[c].kind) continue;
        fprintf(stderr, " %d: %s %d", c + 1, now[c].kind == 1 ? "XInput" : now[c].kind == 2 ? "DirectInput" : "HID", now[c].index);
        WORD maker, model;
        if (now[c].kind == 1 && XInputMaker(now[c].index, &maker, &model)) fprintf(stderr, " (%04X:%04X)", maker, model);
    }
    fputc('\n', stderr);
    AcquireSRWLockExclusive(&g_noteLock);
    g_note = msg;
    g_noteAt = GetTickCount();
    ReleaseSRWLockExclusive(&g_noteLock);
}
// For the corner (sdk/menu.cpp): the last change, for 4 s.
std::string sdk_input_note() {
    AcquireSRWLockShared(&g_noteLock);
    std::string r = g_noteAt && GetTickCount() - g_noteAt < 4000 ? g_note : std::string();
    ReleaseSRWLockShared(&g_noteLock);
    return r;
}
// controls.keyboard_versus: in Versus the keyboard alone is one remote (1 or 2) and the first pad the other. Everywhere
// else that pad and the keyboard are both remote 1 (only remote 1 works the menus), and remote 2 just counts as
// connected: the main menu offers Versus only then. A second pad, once used, joins the keyboard's remote: two players with
// two pads needn't change the setting, and a spare pad can't push the keyboard out.
static volatile bool g_versus;  // Versus is on, its menus included (patches/versus-seats)
static volatile int g_apart;    // ... with the keyboard as a player of its own: 1 or 2; 0 no
static int KeysChan() { return g_apart == 2 ? 1 : 0; }  // the keyboard's remote
static volatile bool g_pad2Used;  // pad 2 has been touched since it came (UntouchedGivesWay)
static int PadOf(int chan) {  // the pad behind `chan`; -1 none
    if (!g_apart) return chan;
    return chan == 1 - KeysChan() ? 0 : chan == KeysChan() && g_pad2Used ? 1 : -1;
}
int sdk_keys_player() { return KeysChan(); }  // sdk/menu.cpp: the Controllers list

// The Controllers row: what drives player `chan` ("" = nothing; player 1 always has the keyboard too).
std::string sdk_pad_name(int chan) {
    chan = PadOf(chan);
    if (chan < 0 || chan > 3) return "";
    PadLockInit();
    EnterCriticalSection(&g_padLock);
    Slot sl = g_slotsPub[chan];
    bool on = g_padOn[chan];
    LeaveCriticalSection(&g_padLock);
    return on ? SlotName(sl) : "";
}

// Whether player `chan`'s pad has the PlayStation layout (D-pad top left, both sticks low side by side): a PS4 or
// PS5 pad, or a Logitech pad: through DirectInput (F310 / F710 in D mode, Dual Action, RumblePad: Logitech's vendor id
// 046D), or in X mode: XInputGetCapabilitiesEx names the maker. Where that is missing (Wine), XInput doesn't say whose pad it is, but Windows also lists each XInput pad as a raw input
// device with "IG_" in its name: when every one of those is a Logitech pad, so is this one.
// F310, F510, F710 and the ChillStream in X mode (a Logitech wheel has the same vendor id).
static bool LogitechXPad(WORD vid, WORD pid) {
    return vid == 0x046D && (pid == 0xC21D || pid == 0xC21E || pid == 0xC21F || pid == 0xC242);
}
static bool XInputPadIsLogitech(int user) {
    WORD maker, model;
    if (XInputMaker(user, &maker, &model)) return LogitechXPad(maker, model);
    UINT n = 0;
    if (GetRawInputDeviceList(nullptr, &n, sizeof(RAWINPUTDEVICELIST)) != 0 || n == 0) return false;
    std::vector<RAWINPUTDEVICELIST> list(n);
    n = GetRawInputDeviceList(list.data(), &n, sizeof(RAWINPUTDEVICELIST));
    if (n == (UINT)-1) return false;
    bool any = false;
    for (UINT i = 0; i < n; i++) {
        if (list[i].dwType != RIM_TYPEHID) continue;
        char name[512] = "";
        UINT len = sizeof name - 1;
        if (GetRawInputDeviceInfoA(list[i].hDevice, RIDI_DEVICENAME, name, &len) == (UINT)-1) continue;
        for (char* c = name; *c; c++) *c = (char)toupper((unsigned char)*c);
        if (!strstr(name, "IG_")) continue;
        unsigned vid = 0, pid = 0;
        const char* v = strstr(name, "VID_");
        if (!v || sscanf(v, "VID_%4X&PID_%4X", &vid, &pid) != 2 || !LogitechXPad((WORD)vid, (WORD)pid)) return false;
        any = true;
    }
    return any;
}
bool sdk_pad_ps_layout(int chan) {
    chan = PadOf(chan);
    if (chan < 0 || chan > 3) return false;
    PadLockInit();
    EnterCriticalSection(&g_padLock);
    Slot sl = g_slotsPub[chan];
    bool on = g_padOn[chan];
    LeaveCriticalSection(&g_padLock);
    if (!on) return false;
    if (sl.kind == 2) {
        if ((sl.product & 0xFFFF) == 0x046D || IsDs4Product(sl.product) || strstr(sl.name, "Logitech")) return true;
    }
    if (sl.kind == 1) {  // asked twice a second (sdk/prompts.cpp, the game's thread): looked up again every 3 s
        static ULONGLONG at[4];
        static bool logitech[4];
        const int u = sl.index & 3;
        if (!at[u] || GetTickCount64() - at[u] > 3000) at[u] = GetTickCount64(), logitech[u] = XInputPadIsLogitech(u);
        return logitech[u];
    }
    const std::string n = SlotName(sl);
    return n.find("PS4") != std::string::npos || n.find("PS5") != std::string::npos || n.find("DualSense") != std::string::npos;
}

// Only remote 1 works the title screen, the menus and a one-player truck. A controller that Windows lists first but nobody
// holds (a spare or virtual pad, a wheel on the desk) kept the real one out: so one that hasn't been touched since it came
// gives remote 1 to the first that is. Once both have been used nothing moves, so two players keep their places; only a
// wheel touched for the first time takes remote 1 from a pad that lies still. Nothing moves in Versus either: with
// one player on the keyboard (remote 1), pad 1 may lie there unused while pad 2 is the other's. Polling thread, under g_devLock.
static void UntouchedGivesWay(XState* st, bool* on, WheelRead* wr) {
    struct Use {
        PadId who;
        bool touched, seen;
        XState was;
        WheelRead wheel;
        DWORD at;  // last touched
    };
    static Use u[4];
    auto out = [](SHORT v) { return v > 20000 || v < -20000; };
    const DWORD now = GetTickCount();
    int take = 0;
    for (int c = 0; c < 4; c++) {
        Use& k = u[c];
        if (!SameId(k.who, g_owner[c])) k = Use{g_owner[c], false, false, {}, {}, 0};
        if (!on[c]) continue;
        // A change, not a state: a virtual pad may hold something for ever, a wheel may rest turned.
        const XState &a = k.was, &b = st[c];
        const bool used = k.seen && ((b.buttons & ~a.buttons) || (b.lt > 128 && a.lt <= 128) || (b.rt > 128 && a.rt <= 128) ||
                                     (out(b.lx) && !out(a.lx)) || (out(b.ly) && !out(a.ly)) || (wr[c].own & ~k.wheel.own) ||
                                     (wr[c].gas && !k.wheel.gas) || (wr[c].brake && !k.wheel.brake) ||
                                     fabsf(wr[c].steer - k.wheel.steer) > 0.1f);
        const bool first = used && !k.touched;
        if (used || !k.seen) k.wheel.steer = wr[c].steer;
        k.wheel.own = wr[c].own, k.wheel.gas = wr[c].gas, k.wheel.brake = wr[c].brake;
        k.seen = true;
        k.was = b;
        if (used) k.touched = true, k.at = now;
        if (c > 0 && !take && k.touched && on[0] &&
            (!u[0].touched || (first && !g_versus && wr[c].on && !wr[0].on && now - u[0].at > 3000))) take = c;
    }
    g_pad2Used = u[1].touched;
    if (!take || (g_versus && !g_apart)) return;
    std::swap(g_owner[0], g_owner[take]);
    std::swap(g_goneSince[0], g_goneSince[take]);
    std::swap(g_slots[0], g_slots[take]);
    std::swap(st[0], st[take]);
    std::swap(on[0], on[take]);
    std::swap(wr[0], wr[take]);
    std::swap(u[0], u[take]);
    g_pad2Used = u[1].touched;
}

static DWORD WINAPI PadThread(LPVOID) {
    dipad::LoadMap();
    sdk_motion_start();  // finds a PS4 pad's motion sensor and starts a Switch 2 Pro Controller
    InitializeCriticalSection(&g_devLock);
    if (HANDLE h = CreateThread(nullptr, 0, ScanThread, nullptr, 0, nullptr)) CloseHandle(h);
    wheel::Fake fake;  // NICECRASH_FAKEWHEEL (testing)
    for (;;) {
        XState st[4];
        bool on[4];
        WheelRead wr[4] = {};
        bool rescan = false;
        EnterCriticalSection(&g_devLock);
        for (int c = 0; c < 4; c++) {
            memset(&st[c], 0, sizeof st[c]);
            on[c] = false;
            if (g_slots[c].kind == 1) {
                on[c] = p_XInputGetState((DWORD)g_slots[c].index, &st[c]) == 0;
                if (!on[c]) rescan = true;  // unplugged: renumber now
                static DWORD capsAt[4];
                static bool xWheel[4];
                const int u = g_slots[c].index & 3;
                if (p_XInputGetCapabilities && (!capsAt[u] || GetTickCount() - capsAt[u] > 3000)) {
                    XCaps caps{};
                    capsAt[u] = GetTickCount() | 1;
                    const bool was = xWheel[u];
                    xWheel[u] = p_XInputGetCapabilities((DWORD)u, 0, &caps) == 0 && caps.subType == 2;
                    if (xWheel[u] && !was) fprintf(stderr, "[pad] steering wheel, Xbox type (pad %d)\n", u + 1);
                }
                if (on[c] && xWheel[u]) {  // an Xbox-type wheel: the pedals are its triggers
                    const bool swap = host_cfg().wheelPedals == 1;
                    wr[c] = {true, (swap ? st[c].lt : st[c].rt) > 38, (swap ? st[c].rt : st[c].lt) > 38, st[c].lx / 32767.0f, 0};
                    st[c].lt = st[c].rt = 0;
                    st[c].lx = st[c].ly = st[c].rx = st[c].ry = 0;
                }
            } else if (g_slots[c].kind == 2) {
                on[c] = DiRead(g_slots[c].index, &st[c], &wr[c]);
                if (!on[c]) rescan = true;
            } else if (g_slots[c].kind == 3) {
                PadReport r;
                on[c] = sdk_hid_pad(g_slots[c].index, &r);
                if (on[c]) {
                    st[c].buttons = r.buttons;
                    st[c].lt = r.lt;
                    st[c].rt = r.rt;
                    st[c].lx = r.lx;
                    st[c].ly = r.ly;
                    st[c].rx = r.rx;
                    st[c].ry = r.ry;
                } else {
                    rescan = true;
                }
            }
        }
        UntouchedGivesWay(st, on, wr);
        Slot slotsNow[4];
        memcpy(slotsNow, g_slots, sizeof g_slots);
        LeaveCriticalSection(&g_devLock);
        DIJOYSTATE fjs{};
        if (fake.Read(sdk_vi_retrace_count(), &fjs)) {
            on[0] = true;
            memset(&st[0], 0, sizeof st[0]);
            WheelFrom(fake.state, fjs, &st[0], &wr[0]);
        }
        EnterCriticalSection(&g_padLock);
        for (int c = 0; c < 4; c++) {
            g_wheelLatch[c].gas |= wr[c].gas;
            g_wheelLatch[c].brake |= wr[c].brake;
            g_wheelLatch[c].own |= wr[c].own;
        }
        memcpy(g_padWheel, wr, sizeof wr);
        // Presses since the game last read the pad (PadState with consume): the game samples the remote once per
        // game frame (33 ms in 30 fps screens), so a quick tap between two reads would never be seen.
        for (int c = 0; c < 4; c++) {
            g_padLatch[c].buttons |= st[c].buttons;
            if (st[c].lt > g_padLatch[c].lt) g_padLatch[c].lt = st[c].lt;
            if (st[c].rt > g_padLatch[c].rt) g_padLatch[c].rt = st[c].rt;
        }
        memcpy(g_padState, st, sizeof st);
        memcpy(g_padOn, on, sizeof on);
        memcpy(g_slotsPub, slotsNow, sizeof slotsNow);
        LeaveCriticalSection(&g_padLock);
        NoteSlotChanges(slotsNow);
        if (rescan) InterlockedExchange(&g_rescanNow, 1);
        Sleep(2);
    }
    return 0;
}

static bool PadState(int chan, XState* s, bool consume = false, WheelRead* w = nullptr) {
    static bool started;
    if (!started) {
        started = true;
        PadLockInit();
        if (HANDLE h = CreateThread(nullptr, 0, PadThread, nullptr, 0, nullptr)) CloseHandle(h);
    }
    static DWORD hideReadAt;  // controls.hide_doubles for the scanner thread; the in-game menu may change it
    if (!hideReadAt || GetTickCount() - hideReadAt > 2000) {
        hideReadAt = GetTickCount() | 1;
        InterlockedExchange(&g_hideDoubles, Settings_Get("controls.hide_doubles")[0] == '1');
    }
    memset(s, 0, sizeof *s);
    if (w) *w = WheelRead{};
    if (chan < 0 || chan > 3) return false;
    EnterCriticalSection(&g_padLock);
    bool on = g_padOn[chan];
    if (on) *s = g_padState[chan];
    if (on && consume) {  // the buttons pressed since the last read count as held now (see PadThread)
        s->buttons |= g_padLatch[chan].buttons;
        if (g_padLatch[chan].lt > s->lt) s->lt = g_padLatch[chan].lt;
        if (g_padLatch[chan].rt > s->rt) s->rt = g_padLatch[chan].rt;
    }
    if (w && on) {
        *w = g_padWheel[chan];
        w->gas |= g_wheelLatch[chan].gas;
        w->brake |= g_wheelLatch[chan].brake;
        w->own |= g_wheelLatch[chan].own;
    }
    if (consume) memset(&g_padLatch[chan], 0, sizeof g_padLatch[chan]);
    if (consume) g_wheelLatch[chan] = WheelRead{};
    LeaveCriticalSection(&g_padLock);
    return on;
}

static f32 Axis(SHORT v, int dead) {
    // controls.deadzone (percent of the travel) replaces XInput's suggested values for the steering stick.
    dead = 32767 * host_cfg().deadzone / 100;
    int a = v < 0 ? -v : v;
    if (a <= dead) return 0;
    f32 t = (f32)(a - dead) / (32767.0f - dead);
    if (t > 1) t = 1;
    return v < 0 ? -t : t;
}

// Select + Start held for 1.5 s, in a game started with --play or a Batocera run (lib/kiosk.h: a .pc folder, also when
// started from the launcher): the player wants back to Batocera, whose own hotkey never reaches a Wine game. `slot` keeps each caller's own timer (pads 0-3; 4: the Nice Crash menu, every pad OR'd).
void sdk_menu_exit_all();  // sdk/menu.cpp: ends the game and tells the launcher to close
static bool sdk_input_exit_combo_on() {
    static const bool on = getenv(NICECRASH_PLAY_ENV) != nullptr || kiosk::Active();
    return on;
}
void sdk_input_exit_combo(int slot, unsigned buttons) {
    static const bool on = sdk_input_exit_combo_on();
    static const bool test = getenv("NICECRASH_TEST_EXITCOMBO") != nullptr;  // test hook: both held all the time
    static DWORD since[5];
    if (!on) return;
    if (test) buttons |= XSTART | XBACK;
    if ((buttons & (XSTART | XBACK)) != (XSTART | XBACK)) {
        since[slot] = 0;
        return;
    }
    if (!since[slot]) since[slot] = GetTickCount();
    else if (GetTickCount() - since[slot] >= NICECRASH_EXIT_HOLD_MS) sdk_menu_exit_all();
}

static bool g_swallowPedals[4];  // the Nice Crash menu just closed (sdk_input_swallow_held)

// ---- Trucks in the air (patches/air-spin) ----
// Which remote drives which truck, and its jump: the air spin button and a wheel's lean act only there, so neither
// brakes nor moves a menu's cursor on the ground.
// The CarBody fields read here, by their place in the car. The game reports the places (patches/air-spin,
// playcar.cpp port_carbody_offsets): under PORT_FILE_SLOTS (a 64-bit PC, where they move); the Wii's own places otherwise.
static const int kCarUpY = 0;        // the collision frame's up row (0x48: CollVolume::mtx.rot.y)
static const int kCarVel = 1;        // RigidBody::vel (0x118)
static const int kCarWho = 2;        // CarDef::type, who drives (0x1F0: 'P' the player)
static const int kCarOverheat = 3;   // overheatTime (0x2588)
static const int kCarBoostOn = 4;    // usingBoost (0x259C, a byte)
static const int kCarHeat = 5;       // engineHeat (0x25A0)
static const int kCarSpeed = 6;      // speed (0x25D4)
static const int kCarSteer = 7;      // steerAmount (0x25F0)
static const int kCarBoostHeld = 8;  // boostHeld (0x260D, a byte)
static const int kCarAirTime = 9;    // airTime (0x2618)
static const int kCarAirborne = 10;  // airborne (0x2620): wheels on the ground
static const int kCarSpin = 11;      // air_spin_direction (0x2638)
static const int kCarFields = 12;
#if defined(PORT_FILE_SLOTS) || defined(_WIN64)  // as shim/include/port_fileslot.h sets it
extern "C" void port_carbody_offsets(int* out);  // playcar.cpp (patches/air-spin)
static int CarOff(int field) {
    static int off[kCarFields];
    static bool known;
    if (!known) {
        port_carbody_offsets(off);
        known = true;
    }
    return off[field];
}
#else
static int CarOff(int field) {  // the Wii's places, which a 32-bit PC build shares
    static const int off[kCarFields] = {0x48, 0x118, 0x1F0, 0x2588, 0x259C, 0x25A0, 0x25D4, 0x25F0, 0x260D, 0x2618, 0x2620, 0x2638};
    return off[field];
}
#endif
static inline float CarF(const u8* car, int field, int index = 0) {
    float v;
    memcpy(&v, car + CarOff(field) + 4 * index, 4);
    return v;
}
static inline int CarI(const u8* car, int field) {
    int v;
    memcpy(&v, car + CarOff(field), 4);
    return v;
}
static inline u8 CarB(const u8* car, int field) { return car[CarOff(field)]; }
struct Air {
    volatile u32 when;       // retrace of the driver's last frame (menus run none)
    volatile float time;     // seconds in the air (car 0x2618)
    volatile bool spinning;  // an air spin is on (car 0x2638)
};
static Air g_air[4];
extern "C" void port_player_air(int pad, const u8* car) {
    if (pad < 0 || pad > 3) return;
    int spin = CarI(car, kCarSpin);
    float t = CarF(car, kCarAirTime);
    static const bool log = getenv("NICECRASH_SPINLOG") != nullptr;
    // A truck parked behind a menu is off the ground too (speed ~0.5): not a jump.
    g_air[pad].time = CarF(car, kCarSpeed) > 5.0f ? t : 0;
    static float was[4];
    if (log && (spin != 0) != g_air[pad].spinning)
        fprintf(stderr, "[spin] retrace %u remote %d: %.2f s into the jump, %s\n", sdk_vi_retrace_count(), pad + 1, t,
                spin == 0 ? "done" : spin == 1 ? "left" : "right");
    if (log && was[pad] > 0.5f && t < 0.1f)
        fprintf(stderr, "[spin] retrace %u remote %d: landed after %.2f s\n", sdk_vi_retrace_count(), pad + 1, was[pad]);
    was[pad] = t;
    g_air[pad].spinning = spin != 0;
    g_air[pad].when = sdk_vi_retrace_count();
}
static bool InAir(int chan) { return g_air[chan].time > 0.1f && sdk_vi_retrace_count() - g_air[chan].when <= 4; }

// The game starts an air spin with 1 and the D-pad held and the remote swung from one side to the other, after 0.5 s
// in the air (carbody.cpp). The air spin button holds both, and a push of the stick to one side becomes the swing: a
// moment the other way, then that way. One spin per push, as one swing is on the Wii.
static u32 AirSpin(int chan, bool button, f32* steer) {
    struct S {
        bool armed;
        f32 dir;    // the swing under way: -1, 1, or 0
        u32 start;  // its first retrace
    };
    static S all[4];
    S& s = all[chan];
    const u32 now = sdk_vi_retrace_count();
    if (!button || !InAir(chan)) {
        s = {true, 0, 0};
        return 0;
    }
    const f32 push = *steer > 0.5f ? 1.0f : *steer < -0.5f ? -1.0f : 0.0f;
    if (push == 0 && s.dir == 0) s.armed = true;
    if (push != 0 && s.armed && s.dir == 0 && g_air[chan].time > 0.55f && !g_air[chan].spinning) {
        s.armed = false;
        s.dir = push;
        s.start = now;
    }
    // Until the swing 1 and the D-pad stay up: with them held, the game would count a stick already pushed over as the
    // swing's first half and the moment the other way as its second, and take only that direction for this jump.
    if (s.dir == 0) return 0;
    const u32 t = now - s.start;
    if (t >= 24) {  // the game didn't take it (too slow, or still turning the other way): let go, then again
        if (t >= 30) s.dir = 0, s.armed = true;
        return 0;
    }
    *steer = t < 6 ? -s.dir : s.dir;
    if (t >= 6 && g_air[chan].spinning) s.dir = 0;
    return BTN_1 | BTN_RIGHT;
}

// Buttons and the stick of pad `chan` as remote bits and a tilt (steer: -1..1 right; lean: -1..1 back/forward).
static u32 PadHold(int chan, f32* steer, f32* lean, bool* spin, bool* isWheel) {  // lean: +1 = back (remote nose up), -1 = forward
    XState s{};
    *steer = *lean = 0;
    WheelRead w{};
    const int pad = PadOf(chan);
    if (pad < 0 && !g_scriptPad) return 0;
    const bool have = PadState(pad, &s, true, &w);
    *isWheel = w.on;
    if (pad >= 0) sdk_input_exit_combo(pad, have ? s.buttons : 0);  // before the latch: held from inside the menu counts too
    if (!have && !(chan == 0 && g_scriptPad)) return 0;
    // Release latch (after the Nice Crash menu): triggers count as bits 0x400 (LT) and 0x800 (RT) here.
    if (pad >= 0 && g_swallowPad[pad]) {
        WORD now = s.buttons | (s.lt > 64 ? 0x400 : 0) | (s.rt > 64 ? 0x800 : 0);
        g_swallowPad[pad] &= now;
        s.buttons &= ~g_swallowPad[pad];
        if (g_swallowPad[pad] & 0x400) s.lt = 0;
        if (g_swallowPad[pad] & 0x800) s.rt = 0;
    }
    // controls.back_menu: Back opens the Nice Crash menu (as holding Start does) and is no button of the game's.
    {
        static bool backWas[4];
        const bool back = (s.buttons & XBACK) != 0, combo = back && (s.buttons & XSTART);  // Select + Start: the exit hold
        if (TheBinds().backMenu && !combo) {
            if (back && !backWas[chan] && !IsHomeButtonActive()) g_menuRequest = true;
            backWas[chan] = back;
            s.buttons &= ~XBACK;
        } else {
            backWas[chan] = false;
        }
    }
    // Start: a short press is the remote's +; held 0.5 s it opens the Nice Crash menu instead.
    static DWORD startDown[4];
    static bool startOpened[4];
    static u32 plusUntil[4];
    if ((s.buttons & XSTART) && (s.buttons & XBACK) && sdk_input_exit_combo_on()) {
        s.buttons &= ~XSTART;  // part of the exit hold: neither + nor the menu
        startDown[chan] = 0;
        startOpened[chan] = false;
    } else if (s.buttons & XSTART) {
        if (!startDown[chan]) startDown[chan] = GetTickCount();
        else if (!startOpened[chan] && GetTickCount() - startDown[chan] >= 500 && !IsHomeButtonActive()) {
            startOpened[chan] = true;
            g_menuRequest = true;
        }
        s.buttons &= ~XSTART;
    } else {
        if (startDown[chan] && !startOpened[chan]) plusUntil[chan] = sdk_vi_retrace_count() + 6;
        startDown[chan] = 0;
        startOpened[chan] = false;
    }
    if (sdk_vi_retrace_count() < plusUntil[chan]) s.buttons |= XSTART;
    enum { DUP = XDUP, DDOWN = XDDOWN, DLEFT = XDLEFT, DRIGHT = XDRIGHT };
    u32 hold = 0;
    u32 b = (s.buttons & ~(bind::PAD_LT | bind::PAD_RT)) | (s.lt > 64 ? bind::PAD_LT : 0) | (s.rt > 64 ? bind::PAD_RT : 0);
    if (chan == 0) b |= g_scriptPad;
    if ((b & 0xC0) == 0xC0) b &= ~0xC0u;  // L3 + R3 together sets a tilt pad's level (sdk/motion.cpp): no button's job
    const Binds& m = TheBinds();  // the same mapping for every pad
    static u32 ownHeld[4];  // a wheel's buttons held when the Nice Crash menu closed wait until they are let go
    if (pad >= 0 && g_swallowPedals[pad]) ownHeld[chan] = w.own;
    ownHeld[chan] &= w.own;
    const u32 own = w.own & ~ownHeld[chan];
    auto on = [&](int a) { return (b & m.pad[a]) || (own & m.wheel[a]); };
    if (on(bind::GAS)) hold |= BTN_2;  // gas / OK
    if (on(bind::BRAKE)) hold |= BTN_1;
    if (on(bind::UP)) hold |= BTN_RIGHT;  // turbo
    *spin = on(bind::SPIN);
    if (on(bind::RA)) hold |= BTN_A;
    if (on(bind::RB)) hold |= BTN_B;
    if (on(bind::PLUS)) hold |= BTN_PLUS;
    if (on(bind::MINUS)) hold |= BTN_MINUS;
    if (on(bind::HOME)) hold |= BTN_HOME;
    if (w.on) {  // a steering wheel: the pedals are 2 and 1, and in the air the D-pad's up / down lean the truck
        static bool held[4][2];  // a pedal held when the Nice Crash menu closed waits until it is let go
        if (pad >= 0 && g_swallowPedals[pad]) held[chan][0] = w.gas, held[chan][1] = w.brake, g_swallowPedals[pad] = false;
        held[chan][0] &= w.gas;
        held[chan][1] &= w.brake;
        if (w.gas && !held[chan][0]) hold |= BTN_2;
        if (w.brake && !held[chan][1]) hold |= BTN_1;
        if (InAir(chan) && (b & (DUP | DDOWN))) {
            *lean = b & DUP ? -1.0f : 1.0f;
            b &= ~(u32)(DUP | DDOWN);
        }
    }
    // The remote is held sideways: screen-up is the pad's Right (as for the keyboard's arrows).
    if (b & DUP) hold |= BTN_RIGHT;
    if (b & DDOWN) hold |= BTN_LEFT;
    if (b & DLEFT) hold |= BTN_UP;
    if (b & DRIGHT) hold |= BTN_DOWN;
    *steer = Axis(s.lx, 7849);
    if (w.on) {
        const f32 a = fabsf(w.steer), t = a < 0.005f ? 0 : fminf(1.0f, a / host_cfg().wheelLock);
        *steer = w.steer < 0 ? -t : t;
    }
    if (host_cfg().steerCurve == 2)  // controls.steer_curve sharp: more turn from small stick movements
        *steer = *steer < 0 ? -powf(-*steer, 0.6f) : powf(*steer, 0.6f);
    if (host_cfg().invertSteer) *steer = -*steer;  // controls.invert_steer
    // Lean (tilting the remote forward/back): the right stick, or the left stick's forward/back, whichever is
    // pushed further.
    f32 ll = Axis(s.ly, 7849), rl = Axis(s.ry, 8689);
    if (!w.on) *lean = -(fabsf(rl) > fabsf(ll) ? rl : ll);  // stick up = lean forward (nose down), like pushing a flight stick
    return hold;
}

// The Nice Crash menu's hints name a Wii Remote's buttons once one was pressed in it (sdk/menu.cpp clears this when a
// pad or key is used).
bool g_menuWiiLast;
// For the Nice Crash menu: every connected pad's buttons OR'd, plus the left stick as 0x10000 up, 0x20000 down,
// 0x40000 left, 0x80000 right and the triggers as 0x100000 (LT) / 0x200000 (RT).
unsigned sdk_input_menu_pad() {
    unsigned r = 0;
    bool padAny = false, wiiAny = false;
    for (int c = 0; c < 4; c++) {
        XState s;
        if (!PadState(c, &s)) continue;
        r |= s.buttons;
        if (s.buttons || s.lt > 64 || s.rt > 64 || abs(s.lx) > 16000 || abs(s.ly) > 16000) padAny = true;
        if (s.ly > 16000) r |= 0x10000;
        if (s.ly < -16000) r |= 0x20000;
        if (s.lx < -16000) r |= 0x40000;
        if (s.lx > 16000) r |= 0x80000;
        if (s.lt > 64) r |= 0x100000;
        if (s.rt > 64) r |= 0x200000;
    }
    // Real Wii Remotes, held sideways as in a race: the D-pad as the pad's (the remote's Right is up), 2 or A is the
    // pad's A (OK), 1 is B (back, and Resume), - and + are LB and RB (the tabs).
    for (int c = 0; c < 4; c++) {
        WiimoteState wm;
        if (!sdk_wiimote_read(c, &wm)) continue;
        const u16 w = wm.buttons;
        if (w & (BTN_RIGHT | BTN_LEFT | BTN_UP | BTN_DOWN | BTN_2 | BTN_A | BTN_1 | BTN_MINUS | BTN_PLUS)) wiiAny = true;
        if (w & BTN_RIGHT) r |= XDUP;
        if (w & BTN_LEFT) r |= XDDOWN;
        if (w & BTN_UP) r |= XDLEFT;
        if (w & BTN_DOWN) r |= XDRIGHT;
        if (w & (BTN_2 | BTN_A)) r |= XA;
        if (w & BTN_1) r |= XB;
        if (w & BTN_MINUS) r |= XLB;
        if (w & BTN_PLUS) r |= XRB;
    }
    if (wiiAny) g_menuWiiLast = true;
    else if (padAny) g_menuWiiLast = false;
    return r;
}
static void SwallowPads() {
    for (int c = 0; c < 4; c++) {
        XState s;
        g_swallowPad[c] = 0;
        g_swallowPedals[c] = true;
        if (PadState(c, &s, true))  // consume: presses made inside the menu are dropped
            g_swallowPad[c] = s.buttons | (s.lt > 64 ? 0x400 : 0) | (s.rt > 64 ? 0x800 : 0);
        WiimoteState wm;
        g_swallowWii[c] = sdk_wiimote_read(c, &wm) ? wm.buttons : 0;
    }
}
// The menu closed: whatever is still held stays away from the game until released.
void sdk_input_swallow_held() {
    for (int vk = 1; vk < 256; vk++) g_swallowKey[vk] = (GetAsyncKeyState(vk) & 0x8000) != 0;
    memset(g_keyTapped, 0, sizeof g_keyTapped);
    SwallowPads();
}

// patches/versus-seats: Versus was chosen or left. The press that chose it must not count for the pad's new remote too.
static void StopAllMotors();
void port_versus(int on) {
    const int apart = on ? host_cfg().keyboardVersus : 0;
    g_versus = on != 0;
    if (apart == g_apart) return;
    StopAllMotors();
    g_apart = apart;
    SwallowPads();
}
// Remote 2 without a pad of its own: a test script's, or the keyboard's opponent before Versus is chosen.
static bool Remote2Stands() {
    XState s;
    return Remote2Scripted() || g_apart == 2 || (host_cfg().keyboardVersus && PadState(0, &s));
}

// Autopilot in the air (patches/autopilot): playcar's Hybrid reports each game frame whether the truck is airborne
// and hands it to the player's driver while it is; the remote then holds gas, taps turbo frames 2-10 after takeoff
// and leans as NICECRASH_AUTOPILOT_LEAN says.
extern "C" int port_autopilot(void);
static volatile int g_apAir;     // airborne (as of the Hybrid's last update)
static volatile int g_apFrames;  // game frames since takeoff
static volatile u32 g_apWhen;    // retrace of that update: menus and loading screens run no Hybrid, so it goes stale
static volatile float g_apSteer;  // the AI's last steering on the ground (car 0x25F0, -1..1)
static volatile int g_apLastAI = 1;  // the AI drove the last frame (its steering is in 0x25F0)
static volatile int g_apGround;      // a ground frame given to the player's driver (NICECRASH_AUTOPILOT=2)
// NICECRASH_AUTOPILOT=3: the AI drives on the ground with turbo by heat (port_ai_turbo); in the air as mode 2.
// NICECRASH_AUTOPILOT=2: on the ground too, three frames in four go to the player's driver holding gas, with turbo
// by engine heat, and the AI's steering (the fourth frame lets the AI steer and refresh it). For lessons that want
// speed all the way (Cooling Down: 13.5 s from 20 mph to the end line; G7's notes, tutorial.cpp:1189).
static int AutopilotMode() {
    static const int m = getenv("NICECRASH_AUTOPILOT") ? atoi(getenv("NICECRASH_AUTOPILOT")) : 0;
    return m;
}
static volatile float g_apHeat, g_apOverheat;  // car 0x25A0 (0..1) and its overheat timer 0x2588 (turbo locked out)
static volatile float g_apPitch;  // see port_autopilot_air
static volatile float g_apSpeed;  // car 0x25D4

// The remote's tilt this frame came from the pad's motion sensor (controls.steer_source = motion), not a stick or
// key: menus then ignore it (patches/pad-stick-menus), so holding the pad tilted doesn't scroll them.
static volatile int g_tiltMotionAxes[4];  // 1: the remote's sideways tilt came from the pad's motion, 2: its forward tilt
extern "C" int port_tilt_motion_axes(int chan) { return chan >= 0 && chan < 4 ? g_tiltMotionAxes[chan] : 0; }
extern "C" int port_autopilot_air(const u8* car) {
    // The CarBody (include/game/carbody.h): 0x25F0 steering, 0x25A0 heat, 0x2588 overheat timer, 0x260D turbo
    // held, 0x259C turbo active, 0x2618 airtime, 0x2620 wheels down, 0x25D4 speed. NICECRASH_APLOG=1 logs them.
    int wheels = CarI(car, kCarAirborne);
    int airborne = wheels == 0;
    float steer = CarF(car, kCarSteer), heat = CarF(car, kCarHeat), overheat = CarF(car, kCarOverheat);
    static const bool log = getenv("NICECRASH_APLOG") != nullptr;
    if (log)
        fprintf(stderr, "[ap] r %u air %d gnd %d heat %.3f oh %.2f held %d act %d airt %.2f wheels %d speed %.1f steer %.2f pitch %.2f\n",
                sdk_vi_retrace_count(), airborne, g_apGround, heat, overheat, CarB(car, kCarBoostHeld), CarB(car, kCarBoostOn), CarF(car, kCarAirTime),
                wheels, CarF(car, kCarSpeed), steer, g_apPitch);
    if (!airborne && g_apLastAI && steer == steer) g_apSteer = steer;  // the AI's steering, for the other frames
    g_apHeat = heat;
    g_apOverheat = overheat;
    g_apSpeed = CarF(car, kCarSpeed);
    // Pitch error for leveling in the air: the car's up axis (collision frame row y, 0x48) along its velocity
    // (0x118). Positive = nose below the flight path.
    float up[3] = {CarF(car, kCarUpY, 0), CarF(car, kCarUpY, 1), CarF(car, kCarUpY, 2)};
    float v[3] = {CarF(car, kCarVel, 0), CarF(car, kCarVel, 1), CarF(car, kCarVel, 2)};
    float vm = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    g_apPitch = vm > 1.0f ? (up[0] * v[0] + up[1] * v[1] + up[2] * v[2]) / vm : 0.0f;
    g_apAir = airborne;
    g_apFrames = airborne ? g_apFrames + 1 : 0;
    g_apWhen = sdk_vi_retrace_count();
    static unsigned tick;
    int ground = !airborne && AutopilotMode() == 2 && (tick++ & 3) != 0;
    g_apGround = ground;
    g_apLastAI = !(airborne || ground);
    return airborne || ground;
}
static bool AutopilotAirborne(f32* lean, f32* steer) {
    // A stale "airborne" (the title's demo truck, then a menu) would hold 2 down and no menu press would register.
    if (!port_autopilot() || sdk_vi_retrace_count() - g_apWhen > 4) return false;
    if (g_apGround) {  // a ground frame for the player's driver: the AI's steering, gas, turbo pulses
        *steer = fmaxf(-1.0f, fminf(1.0f, g_apSteer));
        return true;
    }
    if (!g_apAir) return false;
    // Nor a truck parked off the ground behind a lesson menu (the Hybrid still runs there: "airborne" at speed
    // ~0.5). Holding 2 and turbo (the D-pad's up) there walked the lesson list's cursor to Exit and picked it.
    if (g_apFrames > 300 || g_apSpeed < 2.0f) return false;
    *steer = fmaxf(-1.0f, fminf(1.0f, g_apSteer));  // point along the course, as the AI was steering at takeoff
    static const char* mode = getenv("NICECRASH_AUTOPILOT_LEAN");
    if (mode && !_stricmp(mode, "up")) *lean = 1;
    if (mode && !_stricmp(mode, "down")) *lean = -1;
    // By default (NICECRASH_AUTOPILOT_LEAN unset or auto; =none: no lean): keep the truck level with its flight path (lean back when the nose drops below
    // it), so it lands parallel to a downhill slope: a landing boost wants the car's up within ~13 degrees of the
    // ground normal after 2 s of air (carbody.cpp, G7's notes).
    if (!mode || !_stricmp(mode, "auto")) *lean = fmaxf(-1.0f, fminf(1.0f, 6.0f * g_apPitch));
    return true;
}
// Turbo while the engine has room: off at 95% heat (an overheat above 99% locks turbo out for 6.25 s), on again
// below 85%. In the air too: the engine still heats for the first 0.2 s of a jump (carbody.cpp).
static bool HeatTurbo(float heat, float overheat) {
    static bool on = true;
    if (overheat > 0 || heat >= 0.95f) on = false;
    else if (heat < 0.85f) on = true;
    return on;
}
// NICECRASH_AUTOPILOT=3 (patches/autopilot, aicar.cpp): the AI drives the player's truck on the ground as in mode 1,
// but its turbo goes by engine heat. The AI's own policy (turbo below 55% heat, then a 4 s wait) ran out of time in
// Power Item. Other cars keep the AI's choice.
extern "C" int port_ai_turbo(const u8* car, int aiTurbo) {
    int who = CarI(car, kCarWho);
    if (AutopilotMode() != 3 || who != 0x50) return aiTurbo;  // 'P': the player's car
    return HeatTurbo(CarF(car, kCarHeat), CarF(car, kCarOverheat));
}
static bool AutopilotTurboNow() {
    if (AutopilotMode() >= 2) {
        bool on = HeatTurbo(g_apHeat, g_apOverheat);
        // A turbo jump needs turbo pressed afresh in the first 0.25 s of air (held for < 0.15 s; carbody.cpp):
        // let go on the first two air frames, then press again.
        if (!g_apGround && g_apAir && g_apFrames <= 2) return false;
        return on;
    }
    return g_apFrames >= 2 && g_apFrames <= 10;  // mode 1, in the air: just after takeoff
}

// Remote 1 drives a truck now (patches/keys-steer, each physics tick of a race: a few retraces apart in slow motion, none
// while the race is paused).
static volatile u32 g_driveWhen = 0;
static volatile u32 g_driveWhenChan[4];  // the same for every remote (a Wii Remote's held level, KPADRead)
// A Wii Remote's held level (KPADRead): the angle taken as level, and the drive and pause tracking that says when.
struct WiiHeldLevel {
    f32 pitch = 0, sx = 0, sy = 0;
    f32 px = 0, py = 0;  // the last still reading (the spread check)
    u32 followAt = 0;    // the retrace the follow last moved on
    f32 saidAt = 0;      // the level last logged (a line per 5 degrees moved)
    int n = 0, still = 0;
    bool want = false, driving = false, pausedOff = false, everSet = false;
};
static WiiHeldLevel g_wiiLevel[4];
// The forward/back angle remote `chan` counts as level now (radians; 0 with controls.wiimote_level = wii): the Nice
// Crash menu's Wii Remote panel shows the lean the truck gets from it.
float sdk_wiimote_level(int chan) { return chan >= 0 && chan < 4 && host_cfg().wiimoteLevelHeld ? g_wiiLevel[chan].pitch : 0; }
int IsEscapeMenuActive(void);         // game/escape.cpp: the game's pause menu
extern volatile LONG g_homeShowing;   // sdk/gxtev.cpp: the HOME menu
void port_driving(int chan) {
    if (chan == 0) g_driveWhen = sdk_vi_retrace_count();
    if (chan >= 0 && chan < 4) g_driveWhenChan[chan] = sdk_vi_retrace_count() | 1;
}
static bool Driving() { return g_driveWhen && sdk_vi_retrace_count() - g_driveWhen <= 20; }

// One log line after each drive (the first 30): which remotes' pads sent gas, brake and turbo meanwhile, and whether the
// keys did. Remote 1 drives; a pad that is remote 2 shows here as one the truck never heard.
static void NoteDrive(int chan, u32 padBits, u32 keyBits, bool ending = false) {
    static u32 pad[4], key, from;
    static int said;
    const bool on = Driving() && !ending;
    pad[chan & 3] |= on ? padBits : 0;
    key |= on && chan == KeysChan() ? keyBits : 0;
    if (chan != 0) return;
    if (on && !from) from = sdk_vi_retrace_count() | 1;
    if (on || !from) return;
    const u32 s = (sdk_vi_retrace_count() - from) / 60;
    from = 0;
    if (s >= 5 && said++ < 30) {
        auto names = [](u32 b) { return std::string(b & BTN_2 ? " gas" : "") + (b & BTN_1 ? " brake" : "") + (b & BTN_RIGHT ? " turbo" : ""); };
        std::string m = "keys:" + (key & (BTN_2 | BTN_1 | BTN_RIGHT) ? names(key) : " none");
        for (int c = 0; c < 4; c++)
            if (c == 0 || pad[c]) m += ", pad " + std::to_string(c + 1) + ":" + (pad[c] & (BTN_2 | BTN_1 | BTN_RIGHT) ? names(pad[c]) : " none");
        fprintf(stderr, "[pad] %u s of driving, pressed: %s\n", s, m.c_str());
        fflush(stderr);
    }
    memset(pad, 0, sizeof pad);
    key = 0;
}

static bool g_keySpin;  // the air spin key is down (as of the last CurrentHold)
static bool g_keyAny;   // any mapped key is down (as of the last CurrentHold): the keyboard is in use (sdk/prompts.cpp)
static u32 CurrentHold(f32* tilt, f32* keyLean) {
    g_keySpin = false;
    g_keyAny = false;
    if (g_nscript < 0) LoadScript();
    u32 hold = 0;
    u32 now = sdk_vi_retrace_count();
    bool scriptKeys = false;
    memset(g_scriptKey, 0, sizeof g_scriptKey);
    g_scriptPad = 0;
    for (int i = 0; i < g_nscript; i++) {
        const Scripted& e = g_script[i];
        if (e.key) scriptKeys = true;
        if (now < e.frame || now >= e.frame + e.len) continue;
        hold |= e.bits;
        g_scriptPad |= e.pad;
        if (e.key) g_scriptKey[e.key] = true;
    }
    *tilt = 0;
    *keyLean = 0;
    if (sdk_vi_has_focus() || scriptKeys) {
        bool shift = KeyFor(bind::LEAN);
        for (int a = 0; a < bind::COUNT && !g_keyAny; a++) g_keyAny = KeyFor(a);
        // The remote's 1 and 2: the number keys (Dolphin-like), and . and / for the right hand while WASD steers.
        // Enter brings up the HOME menu; Space is the remote's A, the B key its B.
        // (All of these are the defaults: lib/bindings.h.)
        if (KeyFor(bind::GAS)) hold |= BTN_2;
        if (KeyFor(bind::BRAKE)) hold |= BTN_1;
        g_keySpin = KeyFor(bind::SPIN);
        if (KeyFor(bind::RA)) hold |= BTN_A;
        if (KeyFor(bind::RB)) hold |= BTN_B;
        if (KeyFor(bind::PLUS)) hold |= BTN_PLUS;
        if (KeyFor(bind::MINUS)) hold |= BTN_MINUS;
        {
            static bool homeWas;
            const bool home = KeyFor(bind::HOME);
            if (home) hold |= BTN_HOME;
            if (home && !homeWas) sdk_log("[input] HOME button pressed (keyboard)");
            homeWas = home;
        }
        // Directions: the arrows or WASD (screen directions; the remote is held sideways, so screen up = pad right).
        // With Shift, Up/W and Down/S lean the truck instead (tilting the remote forward/back, as the sticks'
        // up/down do); without it they are the D-pad. In a race the game takes any of its directions as turbo: there
        // only Up is sent, or steering and Down would burn turbo too.
        const bool driving = Driving();
        bool up = KeyFor(bind::UP), down = KeyFor(bind::DOWN);
        if (shift) {
            *keyLean = (down ? 1.0f : 0.0f) - (up ? 1.0f : 0.0f);  // Up = forward, Down = back
        } else {
            if (up) hold |= BTN_RIGHT;  // up = turbo in a race
            if (down && !driving) hold |= BTN_LEFT;
        }
        // Left/Right steer (the remote's tilt; KPADRead doubles *tilt, so 0.5 = full lock) and are also the D-pad
        // for menus. The steering ramps in over ~0.15 s and back out,
        // so a tap is a small correction.
        bool l = KeyFor(bind::LEFT), r = KeyFor(bind::RIGHT);
        if (l && !driving) hold |= BTN_UP;
        if (r && !driving) hold |= BTN_DOWN;
        static f32 steer;
        static u32 lastFrame;
        f32 want = (r ? 1.0f : 0.0f) - (l ? 1.0f : 0.0f);
        // controls.steer_curve: smooth (the original) ramps in over ~0.15 s; linear and sharp turn at once.
        f32 step = (host_cfg().steerCurve == 0 ? 0.11f : 1.0f) * (f32)(now != lastFrame ? now - lastFrame : 0);
        if (step > 1.0f) step = 1.0f;
        lastFrame = now;
        steer = want > steer ? (steer + step < want ? steer + step : want) : (steer - step > want ? steer - step : want);
        *tilt = 0.5f * steer;
    }
    memset(g_keyTapped, 0, sizeof g_keyTapped);  // taps since the last read have been counted
    return hold;
}

extern "C" {

void WPADRegisterAllocator(void* (*)(u32), int (*)(void*)) {}
s32 WPADGetStatus(void) { return WPAD_STATE_SETUP; }

WPADConnectCallback WPADSetConnectCallback(s32 chan, WPADConnectCallback cb) {
    if (chan < 0 || chan > 3) return nullptr;
    WPADConnectCallback o = g_connectCb[chan];
    g_connectCb[chan] = cb;
    if (cb && chan == 0 && g_announced[0]) cb(0, WPAD_ERR_NONE);  // remote 0 is connected from the start (unless its remote went)
    if (cb && chan == 1 && Remote2Scripted()) {
        g_announced[1] = true;
        cb(1, WPAD_ERR_NONE);
    }
    return o;
}

// Remote 1's Wii Remote went: Windows said so (switched off with Power, batteries out, out of range), which a stall
// never does. The game is then told remote 1 is disconnected, so it pauses a race with its own "A controller has been
// disconnected!" (escape.cpp, gameloop.cpp), as on the Wii, instead of driving on with nobody steering. Remote 1 is
// connected again once a Wii Remote is back on it (paired again) or the keyboard or pad 1 is used: a player who goes
// on without the remote is never stuck behind the message.
static bool g_r1Lost;
static unsigned g_r1Drops;
static volatile bool g_r1OtherUsed;  // KPADRead: the keyboard or pad 1 gave remote 1 something
static volatile DWORD g_r1OtherAt, g_r1WiiAt;  // KPADRead: when they last did, and when remote 1's remote last gave a button
static bool Remote1Lost() {
    const unsigned d = sdk_wiimote_drops(0);
    if (d != g_r1Drops) {
        g_r1Drops = d;
        // A keyboard or pad player whose idle remote went (a spare that ran flat): no box.
        const DWORD now = GetTickCount();
        const bool othersPlaying = g_r1OtherAt && now - g_r1OtherAt < 2000 && !(g_r1WiiAt && now - g_r1WiiAt < 2000);
        g_r1Lost = !othersPlaying;
        g_r1OtherUsed = false;
        if (othersPlaying) sdk_log("remote 1's Wii Remote went while the keyboard or pad 1 played: no pause");
    }
    if (g_r1Lost) {
        WiimoteState wm;
        if (sdk_wiimote_read(0, &wm) || g_r1OtherUsed) g_r1Lost = false;
    }
    return g_r1Lost;
}

s32 WPADProbe(s32 chan, s32* type) {
    XState s;
    WiimoteState wm;
    bool on = (chan == 0 && !Remote1Lost()) || (chan == 1 && Remote2Stands()) || (chan > 0 && chan < 4 && PadState(PadOf(chan), &s)) ||
              (chan > 0 && chan < 4 && sdk_wiimote_read(chan, &wm));
    // Remotes 2-4 come and go with pads: tell the game, as the Wii's connect callback does (rjoy.cpp marks a remote
    // present only from that callback, so without it a second pad never counted and Versus stayed greyed out).
    // rjoy probes every remote each frame on the game thread, so the callback runs where the game expects it.
    if (chan >= 0 && chan < 4 && on != g_announced[chan] && g_connectCb[chan]) {
        g_announced[chan] = on;
        sdk_log("remote %d %s", chan + 1, on ? (sdk_wiimote_name(chan) ? "connected (a Wii Remote)" : chan == 0 ? "connected (the keyboard or pad 1)" : "connected (a pad)") : "disconnected");
        g_connectCb[chan](chan, on ? WPAD_ERR_NONE : WPAD_ERR_NO_CONTROLLER);
    }
    if (on) {  // remote 1 always (keyboard) but for a Wii Remote that went; 2-4 with a pad
        if (type) *type = 0;  // WPAD_DEV_CORE
        return WPAD_ERR_NONE;
    }
    if (type) *type = 253;  // WPAD_DEV_NOT_FOUND
    return WPAD_ERR_NO_CONTROLLER;
}

s32 WPADGetInfoAsync(s32 chan, void* info, WPADInfoCallback cb) {
    XState s;
    WiimoteState wm;
    const bool wii = sdk_wiimote_read(chan, &wm);
    if (chan != 0 && !(chan == 1 && Remote2Stands()) && !(chan > 0 && chan < 4 && PadState(PadOf(chan), &s)) && !wii)
        return WPAD_ERR_NO_CONTROLLER;
    if (info) memset(info, 0, 0x18);  // WPADInfo: no extension, battery etc. zero
    if (info) {  // WPADInfo: lowBat 0x0C (the game's low battery notice, rjoy.cpp), battery level 0x14 (4 = full), player LED 0x15
        ((u8*)info)[0x14] = 4;
        ((u8*)info)[0x15] = (u8)(1 << chan);
        if (wii) {  // a real remote's: the status report's level in WPAD's own five steps, its low-battery flag
            ((u8*)info)[0x14] = (u8)wiiproto::BatteryLevel(wm.battery);
            ((u8*)info)[0x0C] = wm.lowBattery ? 1 : 0;
            sdk_wiimote_ask_status(chan);  // the game asks every 10 s (rjoy.cpp): the next answer is a fresh reading
        }
    }
    if (cb) cb(chan, WPAD_ERR_NONE);
    return WPAD_ERR_NONE;
}

// NICECRASH_FPTRAP=<retrace frame>: NaN hunting (runtime/crash.cpp): re-arm the trap once per frame from then on.
extern "C" void port_fptrap_rearm();
static void FpTrapCheck() {
    static int want = -2;
    if (want == -2) {
        const char* s = getenv("NICECRASH_FPTRAP");
        want = s ? atoi(s) : -1;
    }
    if (want >= 0 && (int)sdk_vi_retrace_count() >= want) port_fptrap_rearm();
}

// A player's races, frame by frame, for tests that drive like a person (tools/tests/racerec.md).
// NICECRASH_INPUT_RECORD=<file>: remote 1 as the game reads it (buttons and tilt), from the first frame of each race
// (port_driving) to its end; one "race" line, then one line per frame. NICECRASH_INPUT_REPLAY=<file>: the same frames
// replace remote 1 in the same order (race 1 of the file in this run's first race, and so on), counted in the game's
// own reads, so a slower load or a hitch doesn't shift them. The menus around the races are not recorded.
struct RecFrame {
    u32 hold;
    f32 x, y, z;
};
static int g_raceFrame = -1;  // the recorded or replayed race's frame being driven (-1 = none yet)
int sdk_input_race_frame() { return g_raceFrame; }  // sdk/vi.cpp NICECRASH_RACEHASH
static void RecordOrReplay(KStatus* k) {
    static const char* recPath = getenv("NICECRASH_INPUT_RECORD");
    static const char* playPath = getenv("NICECRASH_INPUT_REPLAY");
    if (!recPath && !playPath) return;
    static FILE* rec;
    static std::vector<std::vector<RecFrame>> races;
    static bool loaded;
    static u32 lastOn;  // the last retrace that drove: a new race only after a real break (5 s), not the countdown's gaps
    static int race = -1;
    static size_t frame;
    static u32 prevHold;
    if (playPath && !loaded) {
        loaded = true;
        if (FILE* f = fopen(playPath, "r")) {
            char line[128];
            while (fgets(line, sizeof line, f)) {
                RecFrame r;
                if (!strncmp(line, "race", 4)) races.emplace_back();
                else if (!races.empty() && sscanf(line, "%x %f %f %f", &r.hold, &r.x, &r.y, &r.z) == 4) races.back().push_back(r);
            }
            fclose(f);
            fprintf(stderr, "[replay] %zu race(s) from %s\n", races.size(), playPath);
        } else fprintf(stderr, "[replay] can't read %s\n", playPath);
    }
    const bool driving = Driving();
    const u32 now = sdk_vi_retrace_count();
    if (driving && (race < 0 || now - lastOn > 300)) {
        race++;
        frame = 0;
        if (recPath) {
            if (!rec) rec = fopen(recPath, "w");
            if (rec) fprintf(rec, "race %d at retrace %u\n", race + 1, now);
        }
        if (playPath) fprintf(stderr, "[replay] race %d starts at retrace %u\n", race + 1, now);
    }
    if (!driving) return;
    lastOn = now;
    g_raceFrame = (int)frame;
    if (rec) {
        fprintf(rec, "%x %.4f %.4f %.4f\n", k->hold, k->accX, k->accY, k->accZ);
        if ((frame & 63) == 0) fflush(rec);
    }
    if (race >= 0 && race < (int)races.size() && frame < races[race].size()) {
        const RecFrame& r = races[race][frame];
        k->hold = r.hold;
        k->trig = r.hold & ~prevHold;
        k->release = prevHold & ~r.hold;
        k->accX = r.x;
        k->accY = r.y;
        k->accZ = r.z;
        prevHold = r.hold;
    }
    frame++;
}

s32 KPADRead(s32 chan, void* buf, u32 n) {
    if (chan == 0) FpTrapCheck();
    if (chan < 0 || chan > 3 || !buf || !n) return 0;
    f32 steer = 0, lean = 0;
    u32 hold = 0;
    f32 keyLean = 0;
    if (chan == KeysChan()) {  // the keyboard (and the bring-up script): remote 1, together with pad 1, or a player of its own
        f32 tilt;
        hold = CurrentHold(&tilt, &keyLean);
        steer = tilt * 2.0f;
    }
    if (chan == 1 && Remote2Scripted()) hold |= Script2Hold();
    f32 ps, pl;
    bool spinPad = false, isWheel = false;
    static const bool fakeWheel = getenv("NICECRASH_FAKEWHEEL") != nullptr;
    const u32 keyBits = hold;
    u32 padBits = 0;
    if (sdk_vi_has_focus() || chan != 0 || g_scriptPad || fakeWheel) padBits = PadHold(chan, &ps, &pl, &spinPad, &isWheel);
    else ps = pl = 0;
    // A real Wii Remote on this remote (sdk/wiimote.cpp): its buttons as they come, as one more pad. Its tilt goes
    // to the game's acc as it is, below. Remote 1's is read only while the game has the focus, as pad 1 is (a
    // pretend or replayed one always: hidden test runs have no focus).
    WiimoteState wm;
    const bool wii = (sdk_vi_has_focus() || chan != 0 || sdk_wiimote_pretend()) && sdk_wiimote_read(chan, &wm);
    if (chan == 0 && (keyBits != 0 || padBits != 0 || ps != 0 || pl != 0)) g_r1OtherUsed = true, g_r1OtherAt = GetTickCount();  // Remote1Lost
    if (chan == 0 && wii && wm.buttons) g_r1WiiAt = GetTickCount();
    // A real Wii Remote used in the game: its tab in the Nice Crash menu shows from now on (sdk/menu.cpp). A pretend
    // or replayed one (tests) leaves the setting alone.
    static bool seenSaid;
    if (wii && !seenSaid && !sdk_wiimote_pretend()) {
        seenSaid = true;
        if (Settings_Get("controls.wiimote_seen")[0] != '1') Settings_Set("controls.wiimote_seen", "1");
    }
    // + held 0.5 s opens the Nice Crash menu, as the pad's Start does; a short press is the game's + (pause),
    // given when it is let go. Buttons still held when the menu closes stay away from the game until let go.
    // The half second counts only fresh reports (a stall repeats the last buttons for up to 1 s, and a tap must
    // not read as a hold), and starts again when the remote stops being read.
    static DWORD plusDown[4];
    static bool plusOpened[4];
    static u32 plusUntil[4];
    if (!wii) plusDown[chan] = 0, plusOpened[chan] = false;
    if (wii) {
        u16 b = wm.buttons;
        g_swallowWii[chan] &= b;
        b &= ~g_swallowWii[chan];
        if (b & BTN_PLUS) {
            if (!plusDown[chan]) plusDown[chan] = GetTickCount() | 1;
            else if (wm.ageMs > 100) plusDown[chan] = GetTickCount() | 1;  // a stall: no fresh word that it is still held
            // Signed: plusDown is made odd (0 means not held), so it can be a tick ahead of the clock, which unsigned
            // read as a 49-day hold and opened the menu at once (a reviewer's find).
            else if (!plusOpened[chan] && (int32_t)(GetTickCount() - plusDown[chan]) >= 500 && !IsHomeButtonActive()) {
                plusOpened[chan] = true;
                g_menuRequest = true;
            }
            b &= ~BTN_PLUS;
        } else {
            if (plusDown[chan] && !plusOpened[chan]) plusUntil[chan] = sdk_vi_retrace_count() + 6;
            plusDown[chan] = 0;
            plusOpened[chan] = false;
        }
        if (sdk_vi_retrace_count() < plusUntil[chan]) b |= BTN_PLUS;
        padBits |= b;
    }
    hold |= padBits;
    NoteDrive(chan, padBits, keyBits);
    // display.button_prompts (sdk/prompts.cpp): the prompts show the device used last (any pad button counts, below).
    const bool keyUsed = chan == KeysChan() && (keyBits != 0 || g_keyAny);
    // Used just now (the prompts follow it): a button, or the remote turned since it last counted (a remote lying
    // still, level or not, doesn't take the prompts from a keyboard or pad player).
    static f32 wiiRoll[4];
    bool wiiUsed = wii && wm.buttons != 0;
    if (wii && wm.haveAcc && fabsf(wm.acc[2] - wiiRoll[chan]) > 0.2f) {
        wiiRoll[chan] = wm.acc[2];
        wiiUsed = true;
    }
    bool padUsed = (padBits & ~(wii ? (u32)wm.buttons : 0u)) != 0 || ps != 0 || pl != 0;
    if (ps != 0) steer = ps;
    // controls.steer_source = motion: the pad's own tilt (sdk/motion.cpp), as the remote's. A deflected stick or a
    // steering key still wins, so a player can always fall back to them.
    f32 ms, ml;
    // A real remote's tilt comes first, but only when it steers: a buttons-only remote (Tilt to steer off, or no
    // motion in its reports) leaves the pad's motion on (a reviewer's find).
    const bool wiiTilts = wii && wm.haveAcc && host_cfg().wiimoteTilt;
    bool motion = !wiiTilts && sdk_motion_tilt(PadOf(chan), &ms, &ml);
    if (motion && host_cfg().invertSteer) ms = -ms;  // controls.invert_steer: also for a pad read the other way round
    bool motionSteer = motion && ps == 0 && steer == 0;
    if (motionSteer) steer = ms;
    // controls.tilt_sensitivity: how far the remote turns for the same stick or key (100% = the original).
    steer = fmaxf(-1.0f, fminf(1.0f, steer * host_cfg().tiltSens));
    lean = pl;
    bool motionLean = motion && pl == 0 && keyLean == 0;
    if (motion && pl == 0) lean = ml;
    if (keyLean != 0) lean = keyLean;  // Shift + Up/Down (W/S)
    // Scripted stick (NICECRASH_INPUT STICKUP/STICKDOWN/STICKLEFT/STICKRIGHT): full deflection, for tests. Like the
    // pad's stick, it takes its axis from the motion.
    if (hold & STICK_UP) lean = -1, motionLean = false;
    if (hold & STICK_DOWN) lean = 1, motionLean = false;
    if (hold & STICK_LEFT) steer = -1, motionSteer = false;
    if (hold & STICK_RIGHT) steer = 1, motionSteer = false;
    // Menus read the remote's tilt as arrows (patches/pad-stick-menus, for the pad's stick); a tilt that came from
    // the pad's motion sensor must not scroll them (port_tilt_motion_axes, read by joy.cpp). Axis by axis: the stick
    // pushed one way leaves the other axis to the motion, and that axis must not add a press (tilting the pad while
    // the stick holds a menu down gave a stray Left or Right), while the stick's own axis still moves the menu.
    // A steering wheel's turn is no menu arrow either.
    if (chan >= 0 && chan < 4) g_tiltMotionAxes[chan] = isWheel ? 3 : (motionSteer ? 1 : 0) | (motionLean ? 2 : 0);
    hold &= ~(u32)(STICK_UP | STICK_DOWN | STICK_LEFT | STICK_RIGHT);
    f32 spinSteer = steer;
    const u32 spinHold = AirSpin(chan, spinPad || (chan == KeysChan() && g_keySpin), &spinSteer);
    // The autopilot in the air (patches/autopilot: the player's driver has the truck): gas held, turbo tapped just
    // after takeoff (a turbo jump), and NICECRASH_AUTOPILOT_LEAN=up|down leans the truck back or forward.
    if (chan == 0 && AutopilotAirborne(&lean, &steer)) {
        hold |= BTN_2;
        if (AutopilotTurboNow()) hold |= BTN_RIGHT;  // the remote's up: turbo
    }
    if (spinHold) {
        hold |= spinHold;
        steer = spinSteer;
    }
    // The pointer (the HOME menu points and presses A). Each pad's right stick moves its remote's pointer; on
    // remote 1 the mouse does too, and whichever moved last wins. A left click is A; in the HOME menu the pad's A
    // is the remote's A as well (elsewhere it stays button 2).
    static f32 padX[4], padY[4], wiiX[4], wiiY[4];
    static bool padPointing[4], mouseLast, wiiPointing[4], wiiLast[4];
    static float lastMouseX = -9, lastMouseY = -9;
    f32 px = 0, py = 0;
    bool pointing = false;
    XState pad;
    bool havePad = (sdk_vi_has_focus() || chan != 0) && PadState(PadOf(chan), &pad);
    if (havePad)
        padUsed |= pad.buttons || pad.lt > 64 || pad.rt > 64 || abs(pad.lx) > 16000 || abs(pad.ly) > 16000 ||
                   abs(pad.rx) > 16000 || abs(pad.ry) > 16000;
    if (chan == KeysChan()) prompts_note_input(keyUsed, padUsed, wiiUsed);
    if (havePad) {
        // The right stick is the pointer in the HOME menu only (elsewhere it leans the truck, PadHold).
        f32 rx = 0, ry = 0;
        if (IsHomeButtonActive()) {  // in the HOME menu the right stick, the left stick and the D-pad move the pointer
            rx = Axis(pad.rx, 8689);
            ry = Axis(pad.ry, 8689);
            if (rx == 0 && ry == 0) {
                rx = Axis(pad.lx, 7849);
                ry = Axis(pad.ly, 7849);
            }
            if (pad.buttons & 0x4) rx = -1;  // XINPUT_GAMEPAD_DPAD_LEFT
            if (pad.buttons & 0x8) rx = 1;   // RIGHT
            if (pad.buttons & 0x1) ry = 1;   // UP
            if (pad.buttons & 0x2) ry = -1;  // DOWN
        }
        if (rx != 0 || ry != 0) {
            const f32 speed = 0.035f;  // full deflection crosses the screen in about a second
            padX[chan] = fminf(1.0f, fmaxf(-1.0f, padX[chan] + rx * speed));
            padY[chan] = fminf(1.0f, fmaxf(-1.0f, padY[chan] - ry * speed));  // stick up = pointer up
            padPointing[chan] = true;
            if (chan == 0) mouseLast = false;
        }
        if (IsHomeButtonActive() && (pad.buttons & 0x1000)) hold |= BTN_A;  // XINPUT_GAMEPAD_A
        if (rx != 0 || ry != 0) wiiLast[chan] = false;
    }
    // A real Wii Remote alone (it has no pointer without the Wii's sensor bar): in the HOME menu its D-pad moves the
    // pointer, held sideways as the game wants it (the D-pad on the left: its Right is up, Left down, Up left, Down
    // right, as rjoy.cpp turns them). Its own A presses, as always. Whichever of it, a pad or the mouse moved last wins.
    if (wii && IsHomeButtonActive()) {
        f32 wx = 0, wy = 0;
        if (wm.buttons & BTN_UP) wx = -1;
        if (wm.buttons & BTN_DOWN) wx = 1;
        if (wm.buttons & BTN_RIGHT) wy = 1;
        if (wm.buttons & BTN_LEFT) wy = -1;
        if (wx != 0 || wy != 0) {
            const f32 speed = 0.025f;  // a held button crosses the screen in about 1.3 s
            wiiX[chan] = fminf(1.0f, fmaxf(-1.0f, wiiX[chan] + wx * speed));
            wiiY[chan] = fminf(1.0f, fmaxf(-1.0f, wiiY[chan] - wy * speed));
            wiiPointing[chan] = wiiLast[chan] = true;
            if (chan == 0) mouseLast = false;
        }
    }
    if (chan == 0) {
        f32 mx, my;
        if (sdk_vi_pointer(&mx, &my)) {
            if (mx != lastMouseX || my != lastMouseY) mouseLast = true;
            lastMouseX = mx;
            lastMouseY = my;
            if (mouseLast || (!padPointing[0] && !wiiPointing[0])) {
                px = mx;
                py = my;
                pointing = true;
            }
        }
        if (sdk_vi_mouse_button()) hold |= BTN_A;
    }
    if (!pointing && wiiPointing[chan] && wii && (wiiLast[chan] || !padPointing[chan] || !havePad)) {
        px = wiiX[chan];
        py = wiiY[chan];
        pointing = true;
    }
    if (!pointing && padPointing[chan] && havePad) {
        px = padX[chan];
        py = padY[chan];
        pointing = true;
    }
    if (chan == 0) {  // a script's pointer (NICECRASH_INPUT POINT_<x>_<y>), for the HOME menu in hidden test runs
        const u32 now = sdk_vi_retrace_count();
        for (int i = 0; i < g_nscript; i++)
            if (g_script[i].point && now >= g_script[i].frame) {
                px = g_script[i].px;
                py = g_script[i].py;
                pointing = true;
            }
    }
    XState probe;
    if (chan != 0 && !(chan == 1 && Remote2Stands()) && !PadState(PadOf(chan), &probe) && !wii) return 0;  // no pad or Wii Remote: no remote
    static u32 prev[4];
    KStatus* k = (KStatus*)buf;
    memset(k, 0, sizeof *k);
    if (hold != prev[chan]) sdk_log("KPADRead %d: hold %04x at retrace %u", chan, hold, sdk_vi_retrace_count());
    k->hold = hold;
    k->trig = hold & ~prev[chan];
    k->release = prev[chan] & ~hold;
    prev[chan] = hold;
    if (chan == 0) g_prevHold = hold;
    // The remote held sideways and level reads gravity on -Y (the game: steer = -2 * accZ, lean from atan2(accX,
    // -accY), 0 when level). Steering rolls gravity into Z (full lock at accZ = -/+0.5), leaning pitches it into X:
    // a full stick is 67.5 degrees, which rjoy.cpp turns into half lean (lean = 4 * angle / (3 pi): full lean at 135
    // degrees, which a real Wii Remote can reach).
    f32 roll = 0.5f * steer, pitch = 1.178097f * lean;
    k->accZ = -roll;
    k->accX = sinf(pitch);
    k->accY = -sqrtf(fmaxf(0.0f, 1.0f - roll * roll)) * cosf(pitch);
    // A real Wii Remote: its own acc, as KPAD gave it to the game on the Wii (lib/wiiproto.h), unless a stick, key or
    // the autopilot is steering or leaning just now (any of those still wins, as over a pad's tilt). Its tilt is no
    // menu arrow (retail menus ignore tilt). controls.wiimote_lock, _deadzone and _invert, then controls.invert_steer and
// controls.tilt_sensitivity act on its roll.
    // controls.wiimote_level = held: the forward/back angle the remote is held at when a drive starts counts as level for
    // that drive, then follows the hold slowly (below); only forward/back: a side-to-side offset would steer. A drive starts after 2 s without one, unless a
    // pause menu (the game's, the HOME menu or the Nice Crash menu) was up in between: a pause keeps the level. Kept
    // here for every remote, present or not, so a remote that comes back mid-race keeps its drive's level.
    {
        WiiHeldLevel& L = g_wiiLevel[chan];
        const u32 dw = g_driveWhenChan[chan];
        const bool driving = dw && (s32)(sdk_vi_retrace_count() - dw) <= 120;
        if (!driving && (IsEscapeMenuActive() || g_homeShowing || sdk_menu_open())) L.pausedOff = true;
        if (driving && !L.driving) {
            if (!L.pausedOff || !L.everSet) L.want = true, L.n = L.still = 0, L.sx = L.sy = 0, L.everSet = true;
            L.pausedOff = false;
        }
        L.driving = driving;
    }
    if (wii && wm.haveAcc && host_cfg().wiimoteTilt && steer == 0 && lean == 0) {
        f32 ax = wm.acc[0], ay = wm.acc[1];
        if (host_cfg().wiimoteLevelHeld) {
            WiiHeldLevel& L = g_wiiLevel[chan];
            const f32 g = sqrtf(ax * ax + ay * ay + wm.acc[2] * wm.acc[2]);
            const bool fresh = wm.ageMs <= 50;  // a stall repeats the last reading: it says nothing new
            if (L.want && L.n < 180 && fresh) {  // half a second of steady readings, within the first 3 s of the drive
                // Still: the pull near 1 g and each reading within 0.15 g of the one before (a remote turned slowly
                // passes the first test alone).
                const bool steady = g >= 0.85f && g <= 1.15f && (L.still == 0 || (fabsf(ax - L.px) < 0.15f && fabsf(ay - L.py) < 0.15f));
                if (!steady) L.sx = L.sy = 0, L.still = 0;  // moving: start the half second again
                else L.sx += ax, L.sy += ay, L.still++;
                L.px = ax, L.py = ay;
                L.n++;
                if (L.still >= 30) {
                    L.pitch = fmaxf(-0.785f, fminf(0.785f, atan2f(L.sx, -L.sy)));  // at most 45 degrees
                    L.want = false;
                    fprintf(stderr, "[wiimote] remote %d: level set to how it is held (%.0f degrees)\n", chan + 1, L.pitch * 57.29578f);
                    L.saidAt = L.pitch;
                } else if (L.n >= 180) {
                    L.want = false;
                    fprintf(stderr, "[wiimote] remote %d: not held still at the start; level kept at %.0f degrees\n", chan + 1,
                            L.pitch * 57.29578f);
                }
            }
            // Then it follows the hold slowly (8 s), while gas is held and the remote isn't being swung: a grip
            // that shifts during the race (day one: one player held it flat through the countdown, then tipped it
            // 37 degrees back to race) becomes level within seconds, while a tip to lean in a jump (a second or two)
            // moves it little. At most 60 degrees.
            const u32 rc = sdk_vi_retrace_count();
            if (!L.want && L.driving && fresh && (wm.buttons & BTN_2) && g >= 0.85f && g <= 1.15f && rc != L.followAt) {
                L.followAt = rc;
                const f32 target = fmaxf(-1.047f, fminf(1.047f, atan2f(wm.acc[0], -wm.acc[1])));
                L.pitch += (target - L.pitch) * (1.0f / 480.0f);  // 8 s at 60 retraces a second
                if (fabsf(L.pitch - L.saidAt) > 0.0873f) {  // 5 degrees
                    L.saidAt = L.pitch;
                    fprintf(stderr, "[wiimote] remote %d: level follows the hold: %.0f degrees\n", chan + 1, L.pitch * 57.29578f);
                }
            }
            if (L.pitch != 0) {
                // Turn gravity back by that angle in the remote's forward/back plane (acc.x against -acc.y).
                const f32 c = cosf(L.pitch), sn = sinf(L.pitch), x = wm.acc[0], u = -wm.acc[1];
                ax = x * c - u * sn;
                ay = -(x * sn + u * c);
            }
        }
        k->accX = ax;
        k->accY = ay;
        // The Wii Remote page's full-steering angle, extra dead zone and invert, then the sensitivity and invert every
        // controller shares.
        const f32 z = wiiproto::SteerZ(wm.acc[2], host_cfg().wiimoteLock, host_cfg().wiimoteDead, host_cfg().wiimoteInvert);
        k->accZ = fmaxf(-3.4f, fminf(3.4f, z * host_cfg().tiltSens * (host_cfg().invertSteer ? -1.0f : 1.0f)));
        if (chan >= 0 && chan < 4) g_tiltMotionAxes[chan] = 3;
    }
    // NICECRASH_WIIMOTE_TRACE=1: once a second, what a Wii Remote gave this remote and what the game gets (bring-up).
    static const bool wiiTrace = getenv("NICECRASH_WIIMOTE_TRACE") != nullptr;
    static u32 wiiTraceAt[4];
    if (wiiTrace && chan >= 0 && chan < 4 && sdk_vi_retrace_count() - wiiTraceAt[chan] >= 60) {
        wiiTraceAt[chan] = sdk_vi_retrace_count();
        fprintf(stderr, "[wiimote] trace remote %d retrace %u: wii %d acc %d (%.2f %.2f %.2f) buttons %04x, %u reports/s, last %u ms ago, steer %.2f lean %.2f -> game acc %.2f %.2f %.2f hold %04x\n",
                chan + 1, sdk_vi_retrace_count(), wii, wii && wm.haveAcc, wii ? wm.acc[0] : 0.0f, wii ? wm.acc[1] : 0.0f, wii ? wm.acc[2] : 0.0f,
                wii ? wm.buttons : 0, wii ? wm.reportsPerSec : 0u, wii ? wm.ageMs : 0u, steer, lean, k->accX, k->accY, k->accZ, hold);
    }
    k->devType = 0;  // WPAD_DEV_CORE
    k->err = 0;      // WPAD_ERR_NONE
    k->posX = px;
    k->posY = py;
    k->dpdValid = pointing ? 1 : 0;
    if (chan == 0) RecordOrReplay(k);
    return 1;
}

void WPADDisconnect(s32) {}
}  // extern "C"

// What the game last asked each remote's motor to do, and whether the game is held (menu, pause, window drag, exit):
// held, every motor stops; released, the game's last wish comes back.
static volatile LONG g_motorWant[4], g_motorsHeld;
static void SetMotor(s32 chan, bool on);
static void StopAllMotors() {
    for (int c = 0; c < 4; c++) SetMotor(c, false);
}
void sdk_input_motors_hold(bool hold) {
    if ((g_motorsHeld != 0) == hold) return;
    InterlockedExchange(&g_motorsHeld, hold ? 1 : 0);
    // Released: the game's last wish, unless rumble was switched off in the menu meanwhile.
    for (int c = 0; c < 4; c++) SetMotor(c, !hold && g_motorWant[c] && host_cfg().rumble);
}

// Before the game ends (ExitProcess skips atexit handlers): every motor off now, the PS4 pad's too.
void sdk_input_shutdown() {
    NoteDrive(0, 0, 0, true);  // the game is closed in the middle of a race
    InterlockedExchange(&g_motorsHeld, 1);
    StopAllMotors();
    sdk_motion_shutdown();
    sdk_wiimote_shutdown();
}

static void SetMotor(s32 chan, bool on) {
    sdk_wiimote_rumble(chan, on);  // a real Wii Remote on this remote: its own motor
    chan = PadOf(chan);
    if (chan < 0) return;
    PadLockInit();
    EnterCriticalSection(&g_padLock);
    Slot sl = g_slotsPub[chan];
    LeaveCriticalSection(&g_padLock);
    if (chan == 0) sdk_motion_rumble(on);  // a PS4 pad (read by sdk/motionhid.cpp), whatever its slot
    if (sl.kind != 1 || !p_XInputSetState) return;  // other DirectInput pads: no rumble yet
    XVibration v{on ? (WORD)36000 : (WORD)0, on ? (WORD)36000 : (WORD)0};
    p_XInputSetState((DWORD)sl.index, &v);
}

extern "C" {
// The game's rumble on remote `chan` -> that pad's motors.
void WPADControlMotor(s32 chan, u32 on) {
    if (chan < 0 || chan > 3) return;
    if (on && !host_cfg().rumble) on = 0;  // controls.rumble
    static bool atExit;
    if (!atExit) {
        atExit = true;
        atexit(StopAllMotors);  // a pad left rumbling after the game closes
    }
    InterlockedExchange(&g_motorWant[chan], on ? 1 : 0);
    if (g_motorsHeld) on = 0;
    XState unused;
    PadState(chan, &unused);  // starts the pad thread
    SetMotor(chan, on != 0);
}
u8 WPADGetRadioSensitivity(s32) { return 100; }
void __WPADShutdown(void) {}
void __WPADReconnect(void) {}
void KPADEnableDPD(s32) {}   // the pointer is always on (the mouse)
void KPADDisableDPD(s32) {}

void PADInit(void) {}
void KPADInit(void) {}

}  // extern "C"

// NICECRASH_AUTOPILOT=1 (testing, patches/autopilot): the game's AI drives the player's truck, as in the attract mode.
extern "C" int port_autopilot(void) {  // C name: playcar.cpp declares it inside its extern "C" block
    static const int on = getenv("NICECRASH_AUTOPILOT") ? 1 : 0;
    return on;
}

// NICECRASH_UNLOCKALL=1|2 (testing, patches/unlockall): 1 keeps the game's own unlock-all flag set (every cup and
// truck); 2 also opens every contest and bracket (challenge levels). Scratch saves only: a race run with it can save.
extern "C" int port_unlockall(void) {
    static const int v = getenv("NICECRASH_UNLOCKALL") ? atoi(getenv("NICECRASH_UNLOCKALL")) : 0;
    return v;
}

// NICECRASH_TUTLEVEL=<n> (testing, patches/autopilot): the profile's Tutorial progress reads as at least lesson n
// (1 = Drive ... 6 = Cooling Down), so a scripted run can start at a later lesson without replaying the earlier ones.
extern "C" int port_tutlevel(int level) {
    static const int want = getenv("NICECRASH_TUTLEVEL") ? atoi(getenv("NICECRASH_TUTLEVEL")) : 0;
    return level > want ? level : want;
}
