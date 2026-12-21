// Live smoothing for the game's 2D art (graphics.ui_filter, sdk/uiscale.cpp).
#pragma once
#include <vector>
#include "sdk.h"

// Upload `rgba` (w x h, the decoded Wii texture) into the bound GL texture at a higher resolution, with mip levels,
// when graphics.ui_filter wants it for this texture: one the game samples without mip levels (menus, HUD, fonts,
// the sky and backdrop cards). Returns false when it does nothing (the caller uploads as usual).
// The bigger image of art up to 512 pixels takes a worker thread 1-50 ms, so it comes later: *pending is then set, the
// caller uploads the plain texture, and asks uiscale_take for the bigger one at the texture's next binds.
bool uiscale_upload(const std::vector<u8>& rgba, int w, int h, u32 mode0, int fmt, unsigned long long key, u32 sum,
                    bool* pending);
// 1: the bigger image is now in the bound texture. 0: not ready yet. -1: dropped, decode and upload it again.
int uiscale_take(unsigned long long key, u32 sum, int frame);
void uiscale_forget(unsigned long long key);
