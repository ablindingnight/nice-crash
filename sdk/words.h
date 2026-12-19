// PC words for the game's text about the Wii Remote (sdk/words.cpp), with display.button_prompts: the tutorial's
// "tilt the Wii Remote", the air spin's Wii buttons, "Missing Wii Remote". auto: words for the keyboard or the pad in
// use; wii: the game's own text. English only for now (the other languages keep theirs).
#pragma once
#include <string>

struct WordsState {
    int device = 0;  // 0: the game's own words; 1: keyboard; 2: pad (Xbox-style names); 3: PlayStation names
    // The keys or pad buttons of each job, by name ("the Left arrow", "Shift", "Y"); "" = none.
    std::string left, right, up, down, lean, spin;
};

// sdk/prompts.cpp, on the game thread, whenever the prompts are worked out again.
void words_update(const WordsState& s);

// patches/pc-words.patch.txt (game/locale.cpp): the text for `key`, or nullptr for the game's own.
extern "C" const char* port_words(const char* key);
// patches/pc-words.patch.txt (game/tutorial.cpp): 1 = leave out the picture of the lesson page with text `desc`
// ("|Tutorial:T1_1_DESC1"): it shows the Wii Remote next to the PC words.
extern "C" int port_words_hide_picture(const char* desc);
