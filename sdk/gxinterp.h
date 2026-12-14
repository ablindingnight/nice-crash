// GX FIFO interpreter (milestone 2): consumes the command stream the game and the SDK's GX library write to the
// write-gather pipe and turns it into host rendering. Register meanings follow the GX hardware as documented
// publicly (YAGCD, Dolphin's VideoCommon); the code here is written for this port.
#pragma once
#include "sdk.h"

// GPU register state the interpreter keeps (CP vertex formats, BP raster/TEV/texture, XF transform).
struct GXRegs {
    u32 cp[256];
    u32 bp[256];
    u32 xf[0x1100];  // XF memory (pos/tex matrices 0x000-, normals 0x400-, post 0x500-, lights 0x600-) + regs 0x1000-
    // TEV registers BP 0xE0-0xE7 (RA/BG pairs for PREV, C0, C1, C2): bit 23 of a write selects the konst bank.
    u32 tevReg[8], tevKonst[8];
};
extern GXRegs g_gx;
// Bumped when a CP / XF register changes value: what a draw prepares from them is kept until then (never 0).
extern u32 g_cpVer, g_xfVer;
extern u32 g_xfSetVer;  // XF writes at 0x500 and up (post matrices, lights, registers): not the position/normal/texture matrices
extern u32 g_reuse;  // bumped when vertices already in the batch may no longer stand for the same input

// Renderer hooks (sdk/gxrender.cpp), called by the interpreter.
int gxr_vertex_size(int vat);
void gxr_draw(int prim, int vat, int count, const u8* data);
void gxr_copy(u32 bp52);
void gxr_regs_dirty();   // a BP register changed: the next draw brings the GL state up to date
void gxr_state_dirty();  // other code changed the GL state: the next draw sets all of it up again
void gxr_resolve_copies();  // write the RAM images of pending GPU copies now (draw done, GXDrawDone)
void gxr_host_quad(unsigned tex, float x0, float y0, float x1, float y1);  // GL texture over an EFB rect
void gxr_end_batch();    // draw the batched vertices and release the GL state
void gxr_tlut_load(u32 bp64, u32 bp65);

struct GXFrameStats {
    u32 bytes, bpLoads, cpLoads, xfLoads, idxLoads, displayLists, draws, vertices, copies, unknown;
};

// Interpret everything written since the last call (sdk/gxfifo.cpp's buffer), then reset it.
void gxi_flush();
// Counters since the last call.
GXFrameStats gxi_take_stats();
// Last EFB->XFB copy: the frame to show (0 if none yet).
u32 gxi_last_copy_dst();
