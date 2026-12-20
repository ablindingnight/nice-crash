// The Tutorial's lesson pictures for the keyboard or pad in use (see lessonpic.cpp).
#pragma once
#include <vector>
#include "sdk.h"

struct LessonState {
    int device = 0;          // 0 the game's own pictures; 1 keyboard; 2 Xbox-style pad; 3 PlayStation pad
    bool psLayout = false;   // the pad has the PlayStation layout (sdk_pad_ps_layout)
    bool nin = false;        // controls.nintendo_layout
    unsigned job[16] = {};   // each job's key (virtual key) or pad button (lib/bindings.h bit); 0 = none
};
// From sdk/prompts.cpp's Refresh (the game thread). True when the pictures change.
bool lessonpic_update(const LessonState& s);

// The GX side (sdk/prompts.cpp prompts_glyph_key / prompts_glyph_image): a texture of ours being bound.
unsigned long long lessonpic_key(u32 addr);
void lessonpic_image(unsigned long long key, std::vector<u8>& rgba, int& w, int& h);
constexpr u32 kLessonKind = 0xEu << 28;

// patches/pc-words.patch.txt (game/tutorial.cpp, game/ovlayout.cpp).
extern "C" void port_lesson_page(void* cmd, const char* name);
extern "C" int port_lesson_art(void* cmd, const char* elem, const char* art, const char** where);
extern "C" void port_lesson_tex(int pic, const void* data);
