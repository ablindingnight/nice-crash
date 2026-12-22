// Nice Crash launcher: optional sound cues (launcher.ui_sounds, off by default). Tiny tones made here from sine
// waves, no recorded sound. One output, opened when a cue plays and closed after a few quiet seconds.
#pragma once
#include <string>
#include <windows.h>

namespace uisound {

enum Cue { MOVE, TAB, CONFIRM, BACK, LAUNCH, COUNT };

// Plays a cue on output dev (a waveOut id or WAVE_MAPPER) at volume 0..1. Returns at once; the caller has already
// decided the cue may sound (setting on, game not running, window shown). A MOVE within 35 ms of the last is dropped.
void Play(Cue c, UINT dev, float volume);
// Waits for what is playing (at most `waitMs`) and closes the output: before the game starts, so it never shares it.
void Close(int waitMs);
// The cue as 48 kHz 16-bit stereo samples at full level (tests: --ui-cues writes them as .wav files).
const short* Samples(Cue c, size_t* frames);
const char* Name(Cue c);

}  // namespace uisound
