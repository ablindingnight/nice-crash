// Button prompts in the player's own buttons (sdk/prompts.cpp): the game's Wii button pictures (the "\2 OK" icons
// drawn inside its text, and the HOME menu's HOME, + and - pictures) are drawn again as the button the player has
// for that job, on the device used last: keyboard keys, Xbox-style letters or PlayStation shapes.
// display.button_prompts = auto (that) | wii (the original pictures).
#pragma once
#include <vector>
#include "sdk.h"

// sdk/input.cpp, each read of the keyboard's remote: was a key, a pad, or a real Wii Remote (its buttons or its
// tilt) used just now? A Wii Remote used last gets the game's own Wii pictures.
void prompts_note_input(bool keys, bool pad, bool wiimote = false);
// sdk/arc.cpp: a file of a HOME menu archive (its pictures of the HOME, + and - buttons are drawn again too).
void prompts_arc_file(const char* name, const void* start, u32 length);

// GX side (sdk/gxrender.cpp, the render thread). The picture at physical address `addr` (w x h): 0 = draw the game's
// own; otherwise a key naming our picture, the same key for the same picture.
unsigned long long prompts_glyph_key(u32 addr, int w, int h);
// Our picture for `key`: RGBA rows, top first (straight alpha).
void prompts_glyph_image(unsigned long long key, std::vector<u8>& rgba, int& w, int& h);
// Changes when any prompt changes (bound textures are looked up again).
unsigned prompts_generation();

// patches/pc-prompts.patch.txt (game/gtext.cpp): the game loaded the picture of escape `name` ("1", "2", "plus",
// "minus", "dpad", "A", "B"; others are ignored); `data` is its image. And how wide that picture is drawn now
// (1 = square, as the originals).
extern "C" void port_prompt_glyph(const char* name, const void* data);
extern "C" float port_prompt_aspect(const char* name);
