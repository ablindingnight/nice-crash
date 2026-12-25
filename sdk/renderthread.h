// The render thread (sdk/renderthread.cpp): interprets the GX commands and owns OpenGL, beside the game's thread, as the
// Wii's GPU works beside its CPU. The game waits for it where it waits for the GPU (HandleFrameSync, GXDrawDone).
// NICECRASH_RENDERTHREAD=0: everything on the game's thread.
#pragma once
#include <cstddef>
#include <type_traits>
#include "sdk.h"

bool rt_on();
bool rt_here();  // on the render thread (always true without one)
// Run fn on the render thread after everything already handed to it, and wait for it.
void rt_call(void (*fn)(void*), void* arg);
template <class F> void rt_run(F&& f) {
    rt_call([](void* p) { (*(typename std::remove_reference<F>::type*)p)(); }, (void*)&f);
}
// Run fn on the render thread after everything already handed to it, without waiting for it.
void rt_post(void (*fn)(void*), void* arg);
void rt_submit(const u8* p, size_t n);  // GX commands (copied)
void rt_present();                      // show the picture as soon as possible, between two commands
void rt_present_again();                // render thread: the same, for a picture that missed its retrace
bool rt_present_due();                  // render thread: a picture is to be shown
void rt_present_now();
void rt_post_callback(int token);       // render thread: run the draw-sync (token) or draw-done (-1) callback on the game's
void rt_wait();                         // until everything handed over is done; runs the callbacks

// What the interpreter provides (sdk/gxinterp.cpp).
size_t gxi_interpret(const u8* p, size_t n);  // returns the bytes used (a cut-off command stays); p[n..n+15] readable
void gxi_callback(int token);
