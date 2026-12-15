// The game's text language (settings.ini game.language), shared by the game and the launcher.
//
// Every disc has usenglish.res. The European and Japanese discs also carry french.res, german.res, italian.res,
// spanish.res and japanese.res (text, fonts and units, complete: every key the USA code asks for). The USA disc has
// only usenglish.res. The HOME menu has its own files for all of them on every disc; it follows the game's language.
#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstring>

namespace lang {

struct Language {
    const char* code;      // game.language value
    const char* res;       // the disc's archive
    const wchar_t* label;  // its name in the launcher
    unsigned winLang;      // Windows' primary language id
    unsigned char sc;      // the Wii's SC_LANG_* (the HOME menu's choice)
};

// English first: it is what every disc has.
inline const Language kAll[] = {
    {"en", "usenglish.res", L"English", LANG_ENGLISH, 1},
    {"de", "german.res", L"Deutsch", LANG_GERMAN, 2},
    {"fr", "french.res", L"Français", LANG_FRENCH, 3},
    {"es", "spanish.res", L"Español", LANG_SPANISH, 4},
    {"it", "italian.res", L"Italiano", LANG_ITALIAN, 5},
    {"ja", "japanese.res", L"日本語", LANG_JAPANESE, 0},
};

// The language to play in. `setting` is game.language ("auto" or a code); `onDisc(res)` says whether the player's
// disc has that archive. "auto" is Windows' display language. Anything the disc lacks is English.
template <class F>
const Language& Pick(const char* setting, F onDisc) {
    bool automatic = !setting || !*setting || !strcmp(setting, "auto");
    unsigned pc = PRIMARYLANGID(GetUserDefaultUILanguage());
    for (const Language& l : kAll)
        if ((automatic ? l.winLang == pc : !strcmp(setting, l.code)) && onDisc(l.res)) return l;
    return kAll[0];
}

}  // namespace lang
