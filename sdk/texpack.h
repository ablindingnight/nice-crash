// Texture packs by content (sdk/texpack.cpp): Dolphin-compatible names, replacement loading, dumping.
#pragma once
#include <string>
#include <vector>
#include "sdk.h"

bool texpack_active();  // a pack is installed (and enhanced files are on) or dumping is on
// Dolphin's custom-texture name. data/bytes: the level-0 image as the GPU reads it (whole blocks); tlut: TMEM at the
// palette (paletted formats 8-10), else nullptr.
std::string texpack_name(int fmt, int w, int h, bool mips, const u8* data, size_t bytes, const u8* tlut);
// The replacement for `name`. 0: the pack has none. -1: it is being loaded on another thread; the caller shows the
// game's own picture and asks texpack_take(id, sum) for it at the texture's next draws. 1 (testing only): it is in the
// bound GL texture. id: the texture's key, sum: its content's.
int texpack_replace(const std::string& name, int fmt, unsigned long long id, u32 sum, int frame);
// 1: ready, *tex is a new GL texture with it (and its mip levels), now bound. 0: not yet. -1: it won't come, or was
// dropped: start again (another texture may be bound after any of these).
int texpack_take(unsigned long long id, u32 sum, int frame, unsigned* tex);
void texpack_forget(unsigned long long id);  // render thread, may delete a partial upload
void texpack_dump(const std::string& name, const std::vector<u8>& rgba, int w, int h);  // NICECRASH_TEXPACK_DUMP
// A PNG file (WIC) from RGBA rows, top row first; the screenshot key (sdk/vi.cpp) uses it too.
bool host_save_png(const char* path, const u8* rgba, int w, int h);
