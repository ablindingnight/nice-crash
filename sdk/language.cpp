// The game's text language. The USA code always loads usenglish.res and asks the console for English; patches/
// language.patch.txt routes the archive name through port_language_res, and SCGetLanguage (the HOME menu) agrees.
// Chosen once, at the first ask: the game loads and frees the archive by name, so it must not change while running.
#include <cstring>
#include "language.h"
#include "settings.h"
#include "sdk.h"

static const lang::Language& Chosen() {
    static const lang::Language& l = [] () -> const lang::Language& {
        const lang::Language& c =
            lang::Pick(Settings_Get("game.language"), [](const char* res) { return DVDConvertPathToEntrynum(res) >= 0; });
        sdk_log("language: %s (%s)", c.code, c.res);
        return c;
    }();
    return l;
}

extern "C" const char* port_language_res(const char* usaRes) {
    return strcmp(usaRes, lang::kAll[0].res) ? usaRes : Chosen().res;
}

unsigned char port_sc_language() { return Chosen().sc; }

const char* port_language_code() { return Chosen().code; }  // sdk/words.cpp: PC words are English only for now
