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
// English: the lines below, written for PC. French, German, Italian and Spanish (European and Japanese discs) keep the
// game's own text, except that the missing-controller messages say "controller" in the game's own sentence (Foreign
// below); their Tutorial lines describe tilting the remote and need new sentences (handoff PORT_PC_WORDS, 0.7).
#include "words.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include "sdk.h"

void BumpLocaleVersion(void);                     // game/locale.cpp
const char* LookupLocalizedString(const char* key);  // game/locale.cpp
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

// Another language's missing-controller messages: the disc's own sentence with its word for the Wii Remote swapped
// for a word for any controller. The European text is in the font's own codes (accented letters are not Latin-1), so
// only plain-letter runs are matched and the rest of the sentence is kept byte for byte; a sentence that has none of
// the expected words (another disc's text) stays as it is. Japanese is not changed (its text is glyph numbers).
const char* const kMissingKeys[] = {"Pause:MISSING_CTRL_TITLE", "Pause:MISSING_CTRL_0", "Pause:MISSING_CTRL_1",
                                    "UIMain:VERSUS_MISSING_CONTROLLER_TITLE", "UIMain:VERSUS_MISSING_CONTROLLER_TEXT"};
struct Swap {
    const char* from;
    const char* to;
};
// Longest first: the first that matches at a place wins. '^' is the game's non-breaking space.
const Swap kFr[] = {{"la Wiimote", "la manette"}, {"Wiimote", "Manette"}, {nullptr, nullptr}};
const Swap kDe[] = {{"zur Wii-Fernbedienung", "zum Controller"}, {"Keine Wii-Fernbedienung", "Kein Controller"},
                    {nullptr, nullptr}};
const Swap kIt[] = {{"telecomando^Wii", "controller"}, {"telecomando Wii", "controller"},
                    {"Telecomando^Wii", "Controller"}, {"Telecomando Wii", "Controller"}, {nullptr, nullptr}};
const Swap kEs[] = {{"mando^de^Wii", "mando"}, {"mando de Wii", "mando"}, {nullptr, nullptr}};

const Swap* SwapsFor(const char* lang) {
    if (!lang) return nullptr;
    if (!strcmp(lang, "fr")) return kFr;
    if (!strcmp(lang, "de")) return kDe;
    if (!strcmp(lang, "it")) return kIt;
    if (!strcmp(lang, "es")) return kEs;
    return nullptr;
}

std::atomic<const Swap*> g_foreign{nullptr};  // set while the PC words are on in one of those languages
std::mutex g_foreignLock;
std::map<std::string, const char*> g_foreignText;  // key -> swapped text (the language and the disc's text stay for the run)
thread_local bool t_inLookup;                      // port_words asking the game for its own text

bool IsMissingKey(const char* key) {
    for (const char* k : kMissingKeys)
        if (!strcmp(k, key)) return true;
    return false;
}

}  // namespace

// The text with every swap made, or "" when none matched. Shared with tools/tests/words_swap_test.cpp.
std::string words_swap(const char* text, const char* lang) {
    const Swap* sw = SwapsFor(lang);
    if (!sw || !text) return std::string();
    std::string out;
    bool any = false;
    for (const char* p = text; *p;) {
        const Swap* hit = nullptr;
        for (const Swap* s = sw; s->from; s++)
            if (!strncmp(p, s->from, strlen(s->from))) {
                hit = s;
                break;
            }
        if (hit) {
            out += hit->to;
            p += strlen(hit->from);
            any = true;
        } else {
            out += *p++;
        }
    }
    return any ? out : std::string();
}

void words_update(const WordsState& w) {
    // NICECRASH_WORDS_LOG=1 (testing): once the language file is in, each missing-controller message as the game would
    // get it, in hex (the font's own codes), to stderr.
    static bool logged = !getenv("NICECRASH_WORDS_LOG");
    if (!logged && g_foreign.load()) {
        const char* got[5] = {};
        bool all = true;
        for (int i = 0; i < 5; i++) all &= (got[i] = port_words(kMissingKeys[i])) != nullptr;
        if (all) {
            logged = true;
            for (int i = 0; i < 5; i++) {
                std::string hex;
                char b[4];
                for (const unsigned char* c = (const unsigned char*)got[i]; *c; c++) snprintf(b, sizeof b, "%02x", *c), hex += b;
                fprintf(stderr, "[words] %s (%s) = %s\n", kMissingKeys[i], port_language_code(), hex.c_str());
            }
        }
    }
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
    g_foreign = w.device ? SwapsFor(lang) : nullptr;
    BumpLocaleVersion();
}

bool words_active() { return g_table.load() != nullptr; }

extern "C" const char* port_words(const char* key) {
    if (!key) return nullptr;
    if (const Table* t = g_table.load()) {
        auto it = t->find(key);
        return it == t->end() ? nullptr : it->second;
    }
    if (!g_foreign.load() || t_inLookup || !IsMissingKey(key)) return nullptr;
    {
        std::lock_guard<std::mutex> l(g_foreignLock);
        auto it = g_foreignText.find(key);
        if (it != g_foreignText.end()) return it->second;
    }
    t_inLookup = true;  // the game's own text: LookupLocalizedString asks here first
    const char* own = LookupLocalizedString(key);
    t_inLookup = false;
    if (!own) return nullptr;  // the language file is not loaded yet: ask again next time
    const std::string swapped = words_swap(own, port_language_code());
    const char* text = swapped.empty() ? own : Keep(key, swapped);
    std::lock_guard<std::mutex> l(g_foreignLock);
    g_foreignText[key] = text;
    if (getenv("NICECRASH_WORDS_LOG")) fprintf(stderr, "[words] %s: %s\n", key, swapped.empty() ? "the game's own text" : "swapped");
    return text;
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
