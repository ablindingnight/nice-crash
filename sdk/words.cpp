// PC words for the game's text about the Wii Remote (see words.h).
//
// The game's text is looked up by key in lang.lng (game/locale.cpp LookupLocalizedString); patches/pc-words asks
// port_words first. The keys below are the lines that tell a player what to do with the Wii Remote: the Tutorial's
// lessons (hold it sideways, tilt it to steer and lean, the D-pad's turbo, the air spin's "hold 1 and the D-pad,
// then swing it") and the missing-controller messages. With display.button_prompts = auto they say what to do on the
// keyboard or the pad the player uses now, with the player's own keys (lib/bindings.h names); button pictures in
// them (\2, \dpad) are the game's escapes, so they show the player's buttons too (sdk/prompts.cpp).
// A change (device, mapping, setting) bumps the game's text version, so text it has looked up and cached
// (LocString) is looked up again.
// English only: another language keeps the game's own text (see handoff PORT_PC_WORDS for the other languages' lines).
#include "words.h"
#include <atomic>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include "sdk.h"

extern "C" void BumpLocaleVersion(void);                     // game/locale.cpp
extern "C" const char* LookupLocalizedString(const char* key);  // game/locale.cpp
const char* port_language_code();         // sdk/language.cpp

namespace {

typedef std::map<std::string, const char*> Table;
std::atomic<const Table*> g_table{nullptr};

// Texts live for the whole run: the game may hold a pointer. Each key has its own copies, so a text leads back to its
// key (port_words_now).
std::mutex g_poolLock;
std::set<std::pair<std::string, std::string>> g_pool;  // key, text
std::map<const void*, const char*> g_keyOf;            // text -> key
const char* Keep(const char* key, const std::string& s) {
    std::lock_guard<std::mutex> l(g_poolLock);
    const auto& e = *g_pool.insert({key, s}).first;
    g_keyOf[e.second.c_str()] = e.first.c_str();
    return e.second.c_str();
}

std::string Cap(std::string s) {
    if (!s.empty() && s[0] >= 'a' && s[0] <= 'z') s[0] = (char)(s[0] - 'a' + 'A');
    return s;
}

Table Build(const WordsState& w) {
    Table t;
    auto put = [&](const char* key, const std::string& s) { t[key] = Keep(key, s); };
    const bool keys = w.device == 1;
    // How to steer, lean and spin, in words.
    std::string steer;  // "the Left or Right arrow" / "A or D"
    if (w.left == "the Left arrow" && w.right == "the Right arrow") steer = "the Left or Right arrow";
    else steer = (w.left.empty() ? "a steering key" : w.left) + " or " + (w.right.empty() ? "the other" : w.right);
    const std::string lean = w.lean.empty() ? "the lean key" : w.lean;
    const std::string spin = w.spin.empty() ? "the Air spin button (give it one in the launcher)" : w.spin;
    const std::string leanBack = keys ? "hold " + lean + " and press " + (w.down.empty() ? "Down" : w.down)
                                      : "pull the left stick back";
    const std::string leanFwd = keys ? "hold " + lean + " and press " + (w.up.empty() ? "Up" : w.up)
                                     : "push the left stick forward";
    const std::string steerDo = keys ? "press " + steer : "push the left stick left or right";

    put("Tutorial:T1_1_DESC1", keys ? "Play with the keyboard. You can change the keys in the launcher: Settings > Controls."
                                    : "Hold the controller in both hands. The launcher shows what each button does: Settings > Controls.");
    put("Tutorial:T1_1_DESC3", Cap(steerDo) + " to steer your truck.");
    put("Tutorial:T1_2_DESC1", "Hold \\dpad to activate your turbo and gain extra speed.");
    put("Tutorial:T1_3_DESC1", "While airborne, " + leanBack + " to lean back and fly farther and faster.");
    put("Tutorial:T1_3_DESC2", "If you lean back too far, your truck will stall and won't fly as far.");
    put("Tutorial:T1_4_DESC1", "While airborne, " + leanFwd + " to lean forward, shorten the distance your truck travels and land sooner.");
    put("Tutorial:T1_5_DESC2", "While airborne, " + steerDo + " to guide your truck.");
    put("Tutorial:T2_2_DESC1", "When jumping, you can get an extra lift by tapping \\dpad just after you take off.");
    put("Tutorial:T3_1_DESC3", "Use your turbo to jump at full speed, and lean back to extend your air time.");
    put("Tutorial:T3_4_DESC2", "While airborne, press and hold " + spin + ", then " + steerDo + ".");
    put("Tutorial:T4_3_DESC2", "When your first spin ends, keep holding " + (w.spin.empty() ? "the button" : spin) + " and " + steerDo + " again to spin once more.");
    put("Pause:MISSING_CTRL_TITLE", "Missing Controller");
    put("Pause:MISSING_CTRL_0", "A controller has been disconnected!");
    put("Pause:MISSING_CTRL_1", "A controller has been disconnected!");
    put("UIMain:VERSUS_MISSING_CONTROLLER_TITLE", "Missing Controller");
    put("UIMain:VERSUS_MISSING_CONTROLLER_TEXT", "A controller has been disconnected!");
    return t;
}

}  // namespace

void words_update(const WordsState& w) {
    static WordsState last;
    static bool first = true;
    if (!first && w.device == last.device && w.left == last.left && w.right == last.right && w.up == last.up &&
        w.down == last.down && w.lean == last.lean && w.spin == last.spin)
        return;
    first = false;
    last = w;
    const char* lang = port_language_code();
    const Table* t = w.device && lang && !strcmp(lang, "en") ? new Table(Build(w)) : nullptr;
    g_table = t;  // the old table is kept (another lookup may be using it; it is small)
    BumpLocaleVersion();
}

bool words_active() { return g_table.load() != nullptr; }

extern "C" const char* port_words(const char* key) {
    const Table* t = g_table.load();
    if (!t || !key) return nullptr;
    auto it = t->find(key);
    return it == t->end() ? nullptr : it->second;
}

// The Tutorial looks its pages' texts up once, when the lessons load, and keeps them: a player who then takes the pad
// after the keyboard would read the keyboard's words beside the pad's picture. So a page asks here as it is drawn.
extern "C" const char* port_words_now(const char* text) {
    const char* key = nullptr;
    {
        std::lock_guard<std::mutex> l(g_poolLock);
        auto it = g_keyOf.find(text);
        if (it != g_keyOf.end()) key = it->second;
    }
    const char* now = key ? LookupLocalizedString(key) : nullptr;
    return now ? now : text;
}
