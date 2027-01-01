// settings.ini: see settings.h. Windows only (CreateThread, MoveFileEx); no third-party code.
#define WIN32_LEAN_AND_MEAN
#include "settings.h"
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <atomic>
#include "portconfig.h"
#include "fileflush.h"
#include "project.h"
#include "configpath.h"
#include "inilines.h"

namespace {

enum { kRestart = 1 };

struct Def {
    const char* key;
    const char* def;  // nullptr = computed (see DefaultOf)
    unsigned flags;
    const char* alias;  // an older environment variable name, or nullptr
};

// Design section 5, in its order. Hidden rows (bloom, music, sfx) are known keys so their values survive.
const Def kDefs[] = {
    {"display.window_mode", "borderless", 0, nullptr},
    {"display.resolution", "desktop", 0, nullptr},
    {"display.aspect", "16:9", kRestart, "NICECRASH_ASPECT"},
    {"display.window_width", "1280", 0, nullptr},
    {"display.window_height", "720", 0, nullptr},
    {"display.window_x", "", 0, nullptr},
    {"display.window_y", "", 0, nullptr},
    {"display.vsync", "1", 0, nullptr},
    {"display.frame_rate", "59.94", 0, nullptr},
    {"display.vsync_lock", "auto", kRestart, nullptr},  // auto | on | off: retraces locked to the display's refreshes while V-sync is on (sdk/vi.cpp)
    {"display.queued_swap", "auto", kRestart, "NICECRASH_ASYNCSWAP"},  // auto | on | off: the render thread does not wait in the swap (sdk/vi.cpp)
    {"display.monitor", "0", kRestart, nullptr},
    {"display.background_animation", "auto", 0, nullptr},  // launcher Home: auto | on | off
    {"display.button_prompts", "auto", 0, nullptr},  // auto: the player's own buttons in the game's prompts | wii (sdk/prompts.cpp)
    {"graphics.internal_scale", "auto", 0, nullptr},  // auto: 1.5 (720 lines) on Intel's built-in graphics, else window
    {"graphics.msaa", "0", kRestart, nullptr},  // 0 | 2 | 4 | 8; the driver crash at the Tutorial loading is fixed (2026-11-17, sdk/xfb.cpp xfb_resolve)
    {"graphics.texture_filter", "auto", 0, nullptr},  // auto: aniso4 on Intel's built-in graphics, else aniso16
    {"graphics.texture_cache", "auto", kRestart, nullptr},  // the model textures' full-size levels: auto (12 MB, wanted at the 3D's size) | game (the Wii's 1.5 MB; patches/texcache-size, sdk/os.cpp)
    {"graphics.bloom", "1", 0, nullptr},
    {"graphics.show_fps", "0", 0, nullptr},
    {"graphics.draw_thread", "1", kRestart, "NICECRASH_GLTHREAD"},  // GL calls on a thread of their own (sdk/glq.cpp); on by default
    {"graphics.renderer", "gl", kRestart, nullptr},
    // "Enhance my game" (handoff/port_refs/ENHANCE_MY_GAME_2026-11-15.md, a later milestone): reserved so the launcher
    // and the in-game menu share them from the start. Nothing reads them yet.
    {"graphics.enhanced_assets", "0", kRestart, nullptr},      // use the player's locally enhanced files when present
    {"graphics.upscale_model", "realesrgan", 0, nullptr}, // realesrgan (x4plus, best) | fast (animevideov3)
    {"graphics.upscale_scale", "2", 0, nullptr},         // 2 | 4
    {"graphics.ui_filter", "sharp", kRestart, nullptr},     // menus/HUD/fonts upscaled live: game | smooth | sharp (sdk/uiscale.cpp)
    {"graphics.video_sharpen", "1", 0, nullptr},         // movies: sharpened, smooth upscale live (sdk/movie.cpp)
    // Not a choice: the OpenGL renderer the game drew with at its last start (sdk/gxrender.cpp host_note_gpu), for the
    // launcher's line on what the Auto preset comes to (lib/gpuclass.h). Kept when a page or everything is reset.
    {"graphics.detected_gpu", "", 0, nullptr},
    {"audio.master", "80", 0, nullptr},
    {"audio.music", "100", 0, nullptr},
    {"audio.sfx", "100", 0, nullptr},
    {"audio.remote_speaker", "main", 0, nullptr},
    {"audio.mute_unfocused", "1", 0, nullptr},
    {"audio.device", "default", 0, nullptr},  // full device name (lib/audiodev.h); "default" = the system's; the pause menu switches it live (sdk/ax.cpp)
    {"audio.output_rate", "auto", kRestart, nullptr},  // auto (32000, then 48000, 44100) | 48000 | 44100 | 32000 (sdk/ax.cpp)
    {"audio.music_folder", "", kRestart, nullptr},  // custom soundtrack (the SD card's MP3s); "" = Music\Nice Crash
    {"controls.device", "auto", 0, nullptr},
    {"controls.steer_source", "stick", 0, nullptr},
    {"controls.tilt_sensitivity", "100", 0, nullptr},
    {"controls.deadzone", "10", 0, nullptr},
    {"controls.steer_curve", "smooth", 0, nullptr},
    {"controls.invert_steer", "0", 0, nullptr},
    {"controls.rumble", "1", 0, nullptr},
    {"controls.nintendo_layout", "0", 0, nullptr},
    {"controls.hide_doubles", "0", 0, nullptr},  // with an Xbox-type pad connected, ignore other pads (DS4Windows, Steam)  // Switch 2 Pro: buttons by their letters, not position
    {"controls.keyboard_versus", "0", 0, nullptr},  // Versus: 0 beside the first pad | 1, 2: the keyboard is that player, the pad the other
    {"controls.wiimote_tilt", "1", 0, nullptr},     // a real Wii Remote steers and leans by its tilt (sdk/wiimote.cpp); 0: its buttons only
    {"controls.wiimote_level", "held", 0, nullptr},  // held: forward/back as held when each drive starts | wii: level is level, as on the Wii
    // The Wii Remote page, read by sdk/input.cpp through
    // lib/wiiproto.h SteerZ.
    {"controls.wiimote_lock", "27", 0, nullptr},      // degrees of turn at which the truck is fully turned (the Wii's: 27.4)
    {"controls.wiimote_deadzone", "0", 0, nullptr},   // extra dead zone, in tenths of a degree, on top of the Wii's own
    {"controls.wiimote_invert", "0", 0, nullptr},     // 1: the remote steers the other way
    {"controls.wiimote_seen", "0", 0, nullptr},       // 1: a real Wii Remote has been used in the game: its in-game tab shows from then on (the launcher's Wii Remote page resets it)
    // Button mappings (lib/bindings.h). No restart: a running game reads them again within half a second of a change
    // (sdk/input.cpp).
    {"controls.wheel_lock", "30", 0, nullptr},       // a steering wheel: full steering at this percent of its turn
    {"controls.wheel_pedals", "auto", 0, nullptr},   // auto | swap (accelerator and brake) | one (both on one axis)
    {"controls.back_menu", "0", 0, nullptr},  // 1: the pad's Back opens the Nice Crash menu (like holding Start), not the Wii HOME menu
    {"controls.key_gas", "2,Num2,Slash", 0, nullptr},
    {"controls.key_brake", "1,Num1,Period", 0, nullptr},
    {"controls.key_up", "Up,W", 0, nullptr},
    {"controls.key_down", "Down,S", 0, nullptr},
    {"controls.key_left", "Left,A", 0, nullptr},
    {"controls.key_right", "Right,D", 0, nullptr},
    {"controls.key_lean", "Shift", 0, nullptr},
    {"controls.key_spin", "E", 0, nullptr},
    {"controls.key_a", "Space", 0, nullptr},
    {"controls.key_b", "B", 0, nullptr},
    {"controls.key_plus", "Equals,NumPlus", 0, nullptr},
    {"controls.key_minus", "Minus,NumMinus", 0, nullptr},
    {"controls.key_home", "Enter,Home", 0, nullptr},
    {"controls.pad_gas", "A", 0, nullptr},
    {"controls.pad_brake", "B,LT", 0, nullptr},
    {"controls.pad_up", "X,RB,RT", 0, nullptr},
    {"controls.pad_spin", "Y", 0, nullptr},
    {"controls.pad_a", "RS", 0, nullptr},  // Wii A: Reset when stuck in a race, Records in menus (0.6.2)
    {"controls.pad_b", "none", 0, nullptr},
    {"controls.pad_plus", "Start", 0, nullptr},
    {"controls.pad_minus", "LB", 0, nullptr},
    {"controls.pad_home", "Back", 0, nullptr},
    {"game.skip_intro", "0", kRestart, nullptr},
    {"game.language", "auto", kRestart, nullptr},  // auto (Windows' language, else English) | a lib/language.h code
    {"game.pause_unfocused", "1", 0, nullptr},
    {"game.ignore_focus", "0", 0, nullptr},  // 1: act as focused always (Wine with no window manager; sdk/vi.cpp)
    {"game.screenshot_key", "F12", 0, nullptr},
    {"game.menu_on_tab", "1", 0, nullptr},
    {"launcher.dump_path", "", 0, nullptr},
    // Where the bulky game data lives (the extracted disc, enhanced files, texture packs and dumps); settings, logs
    // and saves stay in %LOCALAPPDATA%\NiceCrash. Environment variables are expanded.
    {"launcher.data_dir", "%USERPROFILE%\\Games\\Nice Crash", kRestart, nullptr},
    {"launcher.close_on_play", "1", 0, nullptr},
    {"launcher.check_updates", "1", 0, nullptr},
    {"launcher.channel", "stable", 0, nullptr},
    {"launcher.update_url", "", 0, nullptr},
    {"launcher.error_log", nullptr, 0, "NICECRASH_ERROR_LOG"},
    {"launcher.last_seen_version", "", 0, nullptr},
    // Which game exe PLAY starts: 32 (NiceCrashGame.exe) | 64 (NiceCrashGame64.exe, offered only when it is there).
    {"launcher.text_size", "auto", 0, nullptr},  // the launcher's small text: auto (large in a small window) | normal | large
    {"launcher.theme", "dark", 0, nullptr},      // dark (default) | light | auto (follows Windows)
    {"launcher.ui_sounds", "0", 0, nullptr},     // 1: the launcher's own quiet sound cues (host/src/launcher/uisound.cpp)
    {"launcher.game_bits", "32", 0, nullptr},
    // When the save was backed up before the 64-bit game's first start ("" = not yet): once per save folder.
    {"launcher.game64_backup", "", 0, nullptr},
};

const Def* FindDef(const char* key) {
    for (auto& d : kDefs)
        if (!strcmp(d.key, key)) return &d;
    return nullptr;
}

const char* DefaultOf(const Def* d) {
    if (!d) return "";
    if (d->def) return d->def;
    if (!strcmp(d->key, "launcher.error_log")) return NICECRASH_KNOWN_WORKING_RELEASE ? "0" : "1";
    return "";
}

// The file as lines, so comments and unknown keys survive a rewrite.
struct Line {
    std::string section;  // the section this line belongs to ("" before the first header)
    std::string key;      // empty for comments, blanks and headers
    std::string value;
    std::string raw;      // used for everything that isn't a key line
    bool header = false;
};

struct Callback {
    std::string prefix;
    void (*cb)(const char*);
};

CRITICAL_SECTION g_lock;
bool g_init = false, g_loaded = false, g_dirty = false;
std::vector<Line> g_lines;
std::vector<Callback> g_cbs;
std::string g_path;
HANDLE g_wake = nullptr;
DWORD g_lastChange = 0;
// This program's changes since the file was last read: replayed onto a fresh read of the file at every write, so
// the launcher and the game (both open, each with its own copy) don't undo each other's changes.
struct Pending {
    std::string key;
    bool erase;
    std::string value;
};
std::vector<Pending> g_pending;

struct Lock {
    Lock() { EnterCriticalSection(&g_lock); }
    ~Lock() { LeaveCriticalSection(&g_lock); }
};

void Init() {
    static bool once = (InitializeCriticalSection(&g_lock), true);  // thread-safe static init
    g_init = once;
}

std::string Trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) a++;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) b--;
    return s.substr(a, b - a);
}

void Split(const char* key, std::string& sec, std::string& name) {
    const char* dot = strchr(key, '.');
    if (!dot) { sec.clear(); name = key; return; }
    sec.assign(key, dot - key);
    name = dot + 1;
}

// A settings.ini the reader refuses for good (zero bytes, which a power cut can leave; a Ctrl-Z; more than the limits in
// inilines.h) would block every later save, since each write reads the file first. It is moved aside as settings.ini.damaged
// (.damaged2, .damaged3 ... when that is taken; never deleted, never overwritten) and the settings go on from the defaults plus
// the changes waiting to be saved. <settings>.notice holds the new name until the launcher has told the player.
// Returns false (g_lines kept) when the file can't be moved.
bool SetAsideLocked(persist::Error& error) {
    error = {"set aside", ERROR_ALREADY_EXISTS};
    std::string moved;
    for (int n = 1; n < 1000 && moved.empty(); n++) {
        const std::string to = g_path + ".damaged" + (n > 1 ? std::to_string(n) : "");
        if (configpath::MoveNew(g_path, to)) moved = to;
        else {
            error.code = GetLastError();
            if (error.code != ERROR_ALREADY_EXISTS && error.code != ERROR_FILE_EXISTS) return false;
        }
    }
    if (moved.empty()) return false;
    const std::string leaf = moved.substr(moved.find_last_of("\\/") + 1);
    error = {};
    persist::Error notice;
    errno = 0;
    if (FILE* f = configpath::Open(g_path + ".notice", "wb")) {
        if (fwrite(leaf.data(), 1, leaf.size(), f) != leaf.size()) notice = persist::Crt("write");
        if (fclose(f) && !notice) notice = persist::Crt("close");
    } else notice = persist::Crt("open");
    g_lines.clear();
    // Report where the fallback happened, even when no launcher consumes the notice: first plainly, with the new name
    // (the file's own name, never its folder), then in the shared shape.
    const std::string file = g_path.substr(g_path.find_last_of("\\/") + 1);
    char plain[200];
    snprintf(plain, sizeof plain, "[settings] %s was damaged and moved aside as %s; the settings went back to their defaults",
             file.c_str(), leaf.c_str());
    persist::Note(plain);
    persist::Report("settings load", {"validation (moved aside, defaults restored)", ERROR_INVALID_DATA});
    if (notice) persist::Report("settings notice", notice);
    return true;
}

// False (and g_lines kept) when the file is there but can't be read, e.g. a virus scanner holding it for a moment.
bool ReadLocked(int attempts, persist::Error& error) {
    if (g_path.empty()) {
        const char* e = getenv("NICECRASH_SETTINGS_FILE");  // tests and debugging: another file
        g_path = e && *e ? e : portcfg::Dir() + "\\settings.ini";
    }
    g_loaded = true;
    FILE* f = nullptr;
    for (int i = 0; i < attempts; i++) {
        errno = 0;
        f = configpath::Open(g_path, "rb");
        if (f) break;
        error = persist::Crt("open");
        if (configpath::Missing(g_path)) break;  // no file: nothing to read
        if (i + 1 < attempts) Sleep(20);
    }
    if (!f) {
        if (!configpath::Missing(g_path)) return false;
        g_lines.clear();
        return true;
    }
    // A read can fail after a valid prefix. Never merge changes into a partial file.
    std::vector<Line> loaded;
    std::string sec;
    errno = 0;
    const inilines::Result result = inilines::Read(f, [&](const std::string& s) {
        Line l;
        std::string t = Trim(s);
        if (!t.empty() && t[0] == '[' && t.back() == ']') {
            sec = Trim(t.substr(1, t.size() - 2));
            l.header = true;
            l.section = sec;
            l.raw = s;
        } else if (!t.empty() && t[0] != '#' && t[0] != ';' && t.find('=') != std::string::npos) {
            size_t eq = t.find('=');
            l.section = sec;
            l.key = Trim(t.substr(0, eq));
            l.value = Trim(t.substr(eq + 1));
            l.raw = s;
        } else {
            l.section = sec;
            l.raw = s;
        }
        loaded.push_back(l);
    });
    error = result == inilines::IoError ? persist::Crt("read") : persist::Error{};
    if (fclose(f) && !error) error = persist::Crt("read close");
    if (error) return false;
    if (result == inilines::Refused) return SetAsideLocked(error);
    g_lines.swap(loaded);
    return true;
}

// A failed first read leaves defaults, a failed reload keeps the last good view.
// Report only after the open retries, once until the next successful read.
bool g_haveSnapshot = false;  // unlike g_loaded, true only after a successful read (including a missing file)
bool g_loadReported = false;  // protected by g_lock
bool LoadLocked() {
    persist::Error error;
    const bool ok = ReadLocked(5, error);
    if (!ok && !g_loadReported) persist::Report("settings load", error);
    if (ok) g_haveSnapshot = true;
    g_loadReported = !ok;
    return ok;
}

void EnsureLoaded() {
    Init();
    Lock lk;
    if (!g_loaded) LoadLocked();
}

Line* FindLine(const std::string& sec, const std::string& name) {
    for (auto& l : g_lines)
        if (!l.header && !l.key.empty() && l.section == sec && _stricmp(l.key.c_str(), name.c_str()) == 0) return &l;
    return nullptr;
}

std::string TextLocked() {
    std::string out;
    bool any = false;
    for (auto& l : g_lines) {
        if (l.header) out += "[" + l.section + "]\n";
        else if (!l.key.empty()) out += l.key + " = " + l.value + "\n";
        else out += l.raw + "\n";
        any = true;
    }
    if (!any) out = "";
    return out;
}

bool SetLocked(const char* key, const std::string& v);
bool EraseLocked(const std::string& sec, const std::string& name);

// One writer at a time across programs (launcher, game) for this settings file.
struct FileMutex {
    HANDLE h = nullptr;
    DWORD error = 0;
    explicit FileMutex(const std::string& path) {
        unsigned hash = 2166136261u;
        for (char c : path) hash = (hash ^ (unsigned char)tolower((unsigned char)c)) * 16777619u;
        char name[64];
        snprintf(name, sizeof name, "Local\\NiceCrashSettings_%08X", hash);
        h = CreateMutexA(nullptr, FALSE, name);
        if (!h) { error = GetLastError(); return; }
        // Menu and game reads also need g_lock. Retry outside it if another writer is busy.
        DWORD result = WaitForSingleObject(h, 0);
        if (result != WAIT_OBJECT_0 && result != WAIT_ABANDONED) {
            error = result == WAIT_FAILED ? GetLastError() : ERROR_BUSY;
            CloseHandle(h);
            h = nullptr;
        }
    }
    ~FileMutex() {
        if (h) ReleaseMutex(h), CloseHandle(h);
    }
};

bool WriteNow(persist::Error& error);
// Unsaved changes after a write that failed (read without the lock, by the launcher's every frame).
std::atomic<bool> g_unsaved{false};
bool WriteLocked() {
    persist::Error error;
    const bool ok = WriteNow(error);
    // Retries (including shutdown and the background writer) share one pending edit batch.
    if (!ok && error && !g_unsaved) persist::Report("settings save", error);
    g_unsaved = !ok && g_dirty && !g_pending.empty();
    return ok;
}

// With g_lock and the file mutex held, refresh the view without committing pending edits.
// A relative control needs this before computing its new value, even if GPU detection is pending.
bool MergeLocked(persist::Error& error) {
    // Before the first good read, a key edited and returned to its fallback (e.g. 80 -> 75 -> 80)
    // is absent from our view. Cancel the whole sequence, or replay would erase an unseen saved value.
    if (!g_haveSnapshot) {
        g_pending.erase(std::remove_if(g_pending.begin(), g_pending.end(), [](const Pending& p) {
            std::string sec, name;
            Split(p.key.c_str(), sec, name);
            return !FindLine(sec, name);
        }), g_pending.end());
    }
    if (!ReadLocked(1, error)) {
        if (!g_haveSnapshot && g_loadReported) error = {};  // already reported by the initial load
        return false;
    }
    g_haveSnapshot = true;
    g_loadReported = false;
    error = {};
    for (auto& p : g_pending) {
        std::string sec, name;
        Split(p.key.c_str(), sec, name);
        if (p.erase) EraseLocked(sec, name);
        else SetLocked(p.key.c_str(), p.value);
    }
    if (g_pending.empty()) {  // only cancellations, or a read before the first edit
        g_dirty = false;
        g_unsaved = false;
    }
    return true;
}

bool WriteNow(persist::Error& error) {
    FileMutex fm(g_path);
    if (!fm.h) {
        error = {"writer lock", fm.error};
        return false;
    }
    if (!MergeLocked(error)) return false;
    if (g_pending.empty()) return true;
    std::string text = TextLocked();
    if (text.empty())
        text = std::string("# ") + PROJECT_NAME +
               " settings. Only values you changed are listed; delete a line to go back to its default.\n";
    if (!inilines::Fits(text)) {
        error = {"validate", ERROR_INVALID_DATA};
        return false;
    }
    std::string tmp = g_path + "." + std::to_string(GetCurrentProcessId()) + ".tmp";
    errno = 0;
    FILE* f = configpath::Open(tmp, "wb");
    if (!f) {
        error = persist::Crt("stage");
        return false;
    }
    if (fwrite(text.data(), 1, text.size(), f) != text.size()) error = persist::Crt("write");
    if (fflush(f) && !error) error = persist::Crt("buffer");
    if (!error) error = FileFlushError(FlushFileBuffers((HANDLE)_get_osfhandle(_fileno(f))), "settings save");
    if (fclose(f) && !error) error = persist::Crt("close");
    if (!error && !configpath::Replace(tmp, g_path)) error = {"replace", GetLastError()};
    if (error) {
        configpath::Discard(tmp);
        return false;
    }
    g_dirty = false;
    g_pending.clear();
    return true;
}

DWORD WINAPI Writer(void*) {
    const DWORD delays[] = {1000, 2000, 5000, 10000};
    unsigned retry = 0;
    DWORD wait = INFINITE;
    for (;;) {
        // A new edit interrupts even the longest retry and starts a fresh debounce.
        if (WaitForSingleObject(g_wake, wait) == WAIT_OBJECT_0) retry = 0;
        Lock lk;
        wait = INFINITE;
        if (!g_dirty) continue;
        DWORD since = GetTickCount() - g_lastChange;
        if (since < 300) {
            wait = 300 - since;
        } else if (!WriteLocked()) {
            wait = delays[retry];
            if (retry + 1 < sizeof delays / sizeof delays[0]) ++retry;
        }
    }
    return 0;
}

void ScheduleWrite() {  // with the lock held
    g_dirty = true;
    g_lastChange = GetTickCount();
    if (!g_wake) {
        g_wake = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        if (!g_wake) { persist::Report("settings save", {"create event", GetLastError()}); return; }
        HANDLE t = CreateThread(nullptr, 0, Writer, nullptr, 0, nullptr);
        if (!t) {
            persist::Report("settings save", {"start writer", GetLastError()});
            CloseHandle(g_wake);
            g_wake = nullptr;
            return;
        }
        CloseHandle(t);
    }
    if (!SetEvent(g_wake)) persist::Report("settings save", {"wake writer", GetLastError()});
}

std::string EnvName(const char* key) {
    std::string n = "NICECRASH_";
    for (const char* p = key; *p; p++) n += *p == '.' ? '_' : (char)toupper((unsigned char)*p);
    return n;
}

thread_local std::string t_envName;

const char* OverrideOf(const char* key, const char** value) {
    t_envName = EnvName(key);
    if (const char* v = getenv(t_envName.c_str())) { *value = v; return t_envName.c_str(); }
    const Def* d = FindDef(key);
    if (d && d->alias) {
        if (const char* v = getenv(d->alias)) {
            *value = v;
            return d->alias;
        }
    }
    return nullptr;
}

void Fire(const std::vector<std::string>& keys) {
    std::vector<Callback> cbs;
    {
        Lock lk;
        cbs = g_cbs;
    }
    for (auto& k : keys)
        for (auto& c : cbs)
            if (!strncmp(k.c_str(), c.prefix.c_str(), c.prefix.size())) c.cb(k.c_str());
}

// Remove the key from the file (back on the default). Returns whether it was there.
bool EraseLocked(const std::string& sec, const std::string& name) {
    // First occurrence wins on read. Removing only that one would activate a shadowed value.
    auto end = std::remove_if(g_lines.begin(), g_lines.end(), [&](const Line& l) {
        return !l.header && !l.key.empty() && l.section == sec && _stricmp(l.key.c_str(), name.c_str()) == 0;
    });
    if (end == g_lines.end()) return false;
    g_lines.erase(end, g_lines.end());
    return true;
}

// Set key (sec.name) to v in g_lines; a default value removes the line. Returns whether anything changed.
bool SetLocked(const char* key, const std::string& v) {
    std::string sec, name;
    Split(key, sec, name);
    bool changed = false;
    const Def* d = FindDef(key);
    Line* l = FindLine(sec, name);
    if (d && v == DefaultOf(d)) {
        changed = EraseLocked(sec, name);
    } else if (l) {
        changed = l->value != v;
        l->value = v;
    } else {
        // Append to the end of the section, creating it if needed.
        size_t at = g_lines.size();
        bool found = false;
        for (size_t i = 0; i < g_lines.size(); i++) {
            if (g_lines[i].header && g_lines[i].section == sec) found = true;
            if (found && g_lines[i].section == sec) {
                at = i + 1;
                // keep blank lines and comments after the section's last key with the next section
                if (!g_lines[i].header && g_lines[i].key.empty() && Trim(g_lines[i].raw).empty()) at = i;
            }
            if (found && g_lines[i].section != sec) break;
        }
        Line nl;
        nl.section = sec;
        nl.key = name;
        nl.value = v;
        if (!found) {
            if (!g_lines.empty() && !Trim(g_lines.back().raw).empty()) {
                Line blank;
                blank.section = g_lines.back().section;
                g_lines.push_back(blank);
            }
            Line h;
            h.header = true;
            h.section = sec;
            g_lines.push_back(h);
            g_lines.push_back(nl);
        } else {
            g_lines.insert(g_lines.begin() + at, nl);
        }
        changed = true;
    }
    return changed;
}

}  // namespace

std::string Settings_DataDir(void) {
    char out[MAX_PATH * 2] = {};
    std::string v = Settings_Get("launcher.data_dir");
    if (v.empty()) v = Settings_Default("launcher.data_dir");
    // A portable install keeps the game data beside the game too, unless the player chose a folder.
    if (!portcfg::UserDataDir().empty() && v == Settings_Default("launcher.data_dir"))
        v = portcfg::UserDataDir() + "\\Games";
    DWORD expanded = ExpandEnvironmentStringsA(v.c_str(), out, sizeof out);
    if (!expanded || expanded > sizeof out || strchr(out, '%')) return portcfg::Dir();
    std::string d = out;
    while (d.size() > 3 && (d.back() == '\\' || d.back() == '/')) d.pop_back();
    // Create it, parent by parent (the default's Games folder may not exist yet).
    for (size_t i = 3; i <= d.size(); i++)
        if (i == d.size() || d[i] == '\\' || d[i] == '/') CreateDirectoryA(d.substr(0, i).c_str(), nullptr);
    DWORD a = GetFileAttributesA(d.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) ? d : portcfg::Dir();
}

std::string Settings_FindData(const std::string& rel) {
    std::string d = Settings_DataDir() + rel;
    if (GetFileAttributesA(d.c_str()) != INVALID_FILE_ATTRIBUTES) return d;
    std::string legacy = portcfg::Dir() + rel;
    return GetFileAttributesA(legacy.c_str()) != INVALID_FILE_ATTRIBUTES ? legacy : d;
}

bool Settings_TakeDamagedNotice(std::string& name) {
    EnsureLoaded();
    Lock lk;
    const std::string path = g_path + ".notice";
    errno = 0;
    FILE* f = configpath::Open(path, "rb");
    if (!f) {
        auto error = persist::Crt("open");
        if (!configpath::Missing(path)) persist::Report("settings notice", error);
        return false;
    }
    char buf[300];
    const size_t n = fread(buf, 1, sizeof buf - 1, f);
    persist::Error error;
    if (ferror(f)) error = persist::Crt("read");
    if (fclose(f) && !error) error = persist::Crt("close");
    if (error) return persist::Report("settings notice", error);  // retry on a later start
    configpath::Discard(path);
    name.assign(buf, n);
    return !name.empty();
}

const char* Settings_Path(void) {
    EnsureLoaded();
    static thread_local std::string p;
    Lock lk;
    p = g_path;
    return p.c_str();
}

std::string settings::Get(const char* key) {
    EnsureLoaded();
    const char* ov = nullptr;
    if (OverrideOf(key, &ov)) return ov;
    std::string sec, name;
    Split(key, sec, name);
    {
        Lock lk;
        if (Line* l = FindLine(sec, name)) return l->value;
    }
    return DefaultOf(FindDef(key));
}

const char* Settings_Get(const char* key) {
    static thread_local std::string ring[4];
    static thread_local int at = 0;
    std::string& s = ring[at++ & 3];  // a few calls in one expression stay valid
    s = settings::Get(key);
    return s.c_str();
}

int Settings_GetInt(const char* key) { return atoi(settings::Get(key).c_str()); }
float Settings_GetFloat(const char* key) { return (float)atof(settings::Get(key).c_str()); }

bool Settings_PrepareEdit() {
    EnsureLoaded();
    Lock lk;
    if (!g_loadReported) return false;
    FileMutex fm(g_path);
    persist::Error error;
    return fm.h && MergeLocked(error);  // one attempt, no sleep or duplicate load warning
}

void Settings_Set(const char* key, const char* value) {
    Settings_PrepareEdit();
    std::string v = Trim(value ? value : "");
    bool changed;
    {
        Lock lk;
        changed = SetLocked(key, v);
        if (changed) {
            g_pending.push_back({key, false, v});
            ScheduleWrite();
        }
    }
    if (changed) Fire({key});
}

void Settings_SetInt(const char* key, int value) { Settings_Set(key, std::to_string(value).c_str()); }

void Settings_Reset(const char* key) {
    Settings_PrepareEdit();
    std::string sec, name;
    Split(key, sec, name);
    bool changed;
    {
        Lock lk;
        changed = EraseLocked(sec, name);
        if (changed) {
            g_pending.push_back({key, true, ""});
            ScheduleWrite();
        }
    }
    if (changed) Fire({key});
}

void Settings_ResetSection(const char* section) {
    Settings_PrepareEdit();
    std::vector<std::string> keys;
    {
        Lock lk;
        size_t n = strlen(section);
        for (auto& d : kDefs) {
            if (strncmp(d.key, section, n) || d.key[n] != '.') continue;
            std::string sec, name;
            Split(d.key, sec, name);
            if (!strcmp(d.key, "launcher.dump_path")) continue;  // never forget the player's disc
            if (!strcmp(d.key, "graphics.detected_gpu")) continue;  // what the game found, not a choice
            if (EraseLocked(sec, name)) {
                keys.push_back(d.key);
                g_pending.push_back({d.key, true, ""});
            }
        }
        if (!keys.empty()) ScheduleWrite();
    }
    Fire(keys);
}

void Settings_OnChange(const char* key_prefix, void (*cb)(const char* key)) {
    EnsureLoaded();
    Lock lk;
    g_cbs.push_back({key_prefix ? key_prefix : "", cb});
}

bool Settings_NeedsRestart(const char* key) {
    const Def* d = FindDef(key);
    return d && (d->flags & kRestart);
}

const char* Settings_Default(const char* key) { return DefaultOf(FindDef(key)); }
bool Settings_IsKnown(const char* key) { return FindDef(key) != nullptr; }

const char* Settings_OverriddenBy(const char* key) {
    const char* v;
    return OverrideOf(key, &v);
}

bool Settings_GetInFile(const char* key, std::string* value) {
    EnsureLoaded();
    std::string sec, name;
    Split(key, sec, name);
    Lock lk;
    Line* l = FindLine(sec, name);
    if (l && value) *value = l->value;
    return l != nullptr;
}

bool Settings_IsSetInFile(const char* key) {
    EnsureLoaded();
    std::string sec, name;
    Split(key, sec, name);
    Lock lk;
    return FindLine(sec, name) != nullptr;
}

static bool TryFlush() {
    EnsureLoaded();
    Lock lk;
    return !g_dirty || WriteLocked();
}

void Settings_Flush(void) { TryFlush(); }

bool Settings_Unsaved(void) { return g_unsaved; }

void Settings_FlushWithRetry(void) {
    // Only for shutdown and process handoffs. Never sleep with the settings lock held.
    const DWORD start = GetTickCount();
    for (DWORD due : {0u, 300u, 600u, 900u}) {
        DWORD elapsed = GetTickCount() - start;
        if (elapsed < due) Sleep(due - elapsed);
        if (GetTickCount() - start >= 1000 || TryFlush()) return;
    }
}

void Settings_Reload(void) {
    EnsureLoaded();
    Lock lk;
    if (g_dirty) WriteLocked();
    if (!g_dirty) LoadLocked();  // a failed write keeps our changes in memory (and pending) for the next try
}

std::vector<std::string> settings::Keys() {
    std::vector<std::string> r;
    for (auto& d : kDefs) r.push_back(d.key);
    return r;
}

std::string settings::FileText() {
    EnsureLoaded();
    Lock lk;
    return TextLocked();
}
