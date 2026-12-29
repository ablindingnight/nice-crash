// The missing-controller messages in French, German, Italian and Spanish (sdk/words.cpp words_swap): the game's own
// sentence, with its word for the Wii Remote made a word for any controller. The rows below are made-up sentences in
// the shape of the game's (no game text here).
// From the port root:
//   zig c++ -std=c++17 -I lib -I sdk tools/tests/words_swap_test.cpp -o build/wordsswap.exe
//   build\wordsswap.exe          (prints each row; exit 0 = all as expected)
//   build\wordsswap.exe <file>   (each line "lang<TAB>text": prints the swapped text, or "(kept)"; for a check on a
//                                 player's own disc text, kept out of the repo)
#include <cstdio>
#include <cstring>
#include <string>

// sdk/words.cpp's neighbours, for the test alone.
void BumpLocaleVersion(void) {}
const char* LookupLocalizedString(const char*) { return nullptr; }
const char* port_language_code() { return "en"; }
#include "../../sdk/words.cpp"

static int g_bad;
static void Row(const char* lang, const char* text, const char* want) {
    const std::string got = words_swap(text, lang);
    const bool ok = got == want;
    printf("%s %s %-44s -> %s\n", ok ? "ok " : "BAD", lang, text, got.empty() ? "(kept)" : got.c_str());
    if (!ok) printf("    want %s\n", *want ? want : "(kept)");
    g_bad += !ok;
}

int main(int argc, char** argv) {
    if (argc > 1) {
        FILE* f = fopen(argv[1], "rb");
        if (!f) return 2;
        char line[2048];
        while (fgets(line, sizeof line, f)) {
            line[strcspn(line, "\r\n")] = 0;
            char* tab = strchr(line, '\t');
            if (!tab) continue;
            *tab = 0;
            const std::string got = words_swap(tab + 1, line);
            printf("%s\t%s\n", line, got.empty() ? "(kept)" : got.c_str());
        }
        fclose(f);
        return 0;
    }
    Row("fr", "Trouvez la Wiimote.", "Trouvez la manette.");
    Row("fr", "Wiimote perdue!", "Manette perdue!");
    Row("de", "Ein Kabel zur Wii-Fernbedienung fehlt.", "Ein Kabel zum Controller fehlt.");
    Row("de", "Keine Wii-Fernbedienung da.", "Kein Controller da.");
    Row("it", "Manca un telecomando^Wii!", "Manca un controller!");
    Row("it", "Telecomando Wii perso", "Controller perso");
    Row("it", "Dov'e il telecomando Wii?", "Dov'e il controller?");
    Row("es", "Busca un mando^de^Wii.", "Busca un mando.");
    Row("es", "Hay un mando de Wii.", "Hay un mando.");
    // Bytes that are not plain letters (the fonts' own codes for accented letters) pass through unchanged.
    Row("fr", "\xC3\x89t\xC3\xA9 la Wiimote \xC2\xA4!", "\xC3\x89t\xC3\xA9 la manette \xC2\xA4!");
    // Nothing to swap, or a language with no swaps: the game's text stays.
    Row("fr", "Joueur 1", "");
    Row("de", "Bitte die Fernbedienung nehmen.", "");
    Row("ja", "Wiimote", "");
    Row("en", "Missing Wii Remote", "");
    Row("xx", "la Wiimote", "");
    printf(g_bad ? "%d BAD\n" : "all as expected\n", g_bad);
    return g_bad ? 1 : 0;
}
