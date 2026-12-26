// EFB and XFBs as the Wii has them. The GX renderer draws into an off-screen EFB (an OpenGL framebuffer object the
// size of the window); a display copy stores the EFB into a texture for that XFB address; at each retrace the VI
// shows the XFB the game selected with VISetNextFrameBuffer (sdk/vi.cpp). So a copy the game makes but never
// displays (a black copy of a cleared EFB while loading, a second copy in one retrace) never reaches the screen,
// which removes the flashes of presenting at every copy.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include "glq.h"  // after gl.h: the calls go through the GL thread's wrappers
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <cstring>
#include <vector>
#include "env.h"
#include "sdk.h"
#include "xfb.h"
#include "hostcfg.h"
#include "gxinterp.h"
extern "C" void port_trace(const char* what, unsigned a, unsigned b);  // runtime/trace.cpp (NICECRASH_TRACE)

namespace {

#define GL_FRAMEBUFFER_ 0x8D40
#define GL_RENDERBUFFER_ 0x8D41
#define GL_COLOR_ATTACHMENT0_ 0x8CE0
#define GL_DEPTH_STENCIL_ATTACHMENT_ 0x821A
#define GL_DEPTH24_STENCIL8_ 0x88F0
#define GL_FRAMEBUFFER_COMPLETE_ 0x8CD5

typedef void(APIENTRY* GenFB)(GLsizei, GLuint*);
typedef void(APIENTRY* BindFB)(GLenum, GLuint);
typedef void(APIENTRY* FBTex)(GLenum, GLenum, GLenum, GLuint, GLint);
typedef void(APIENTRY* RBStorage)(GLenum, GLenum, GLsizei, GLsizei);
typedef void(APIENTRY* FBRB)(GLenum, GLenum, GLenum, GLuint);
typedef GLenum(APIENTRY* CheckFB)(GLenum);
GenFB p_glGenFramebuffers, p_glGenRenderbuffers;
BindFB p_glBindFramebuffer, p_glBindRenderbuffer;
FBTex p_glFramebufferTexture2D;
RBStorage p_glRenderbufferStorage;
FBRB p_glFramebufferRenderbuffer;
CheckFB p_glCheckFramebufferStatus;
typedef void(APIENTRY* RBStorageMS)(GLenum, GLsizei, GLenum, GLsizei, GLsizei);
typedef void(APIENTRY* BlitFB)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);
RBStorageMS p_glRenderbufferStorageMultisample;
BlitFB p_glBlitFramebuffer;
#define GL_READ_FRAMEBUFFER_ 0x8CA8
#define GL_DRAW_FRAMEBUFFER_ 0x8CA9
#define GL_MAX_SAMPLES_ 0x8D57
#define GL_RGBA8_ 0x8058

int g_ok = -1;
GLuint g_fbo, g_color, g_depth;  // the EFB as the readers see it (copies, the XFB): colour texture + depth
// graphics.msaa: the game draws into a multisampled framebuffer, resolved into g_fbo before anything reads the
// EFB (xfb_resolve: texture copies, display copies).
GLuint g_msFbo, g_msColor, g_msDepth;
int g_samples;
bool g_msDirty;
int g_w, g_h;
int g_presW, g_presH;  // window size at the last presentation

struct Xfb {
    GLuint tex = 0;
    int w = 0, h = 0;
    u32 serial = 0;  // display copies so far, when this XFB was written
    int lines = 480;  // EFB lines the copy took (the game's 448): centred on the screen as a TV shows them
};
std::map<u32, Xfb> g_xfbs;
u32 g_serial, g_lastAddr;

bool Load() {
    if (g_ok >= 0) return g_ok;
    p_glGenFramebuffers = (GenFB)(void*)wglGetProcAddress("glGenFramebuffers");
    p_glGenRenderbuffers = (GenFB)(void*)wglGetProcAddress("glGenRenderbuffers");
    p_glBindFramebuffer = (BindFB)(void*)wglGetProcAddress("glBindFramebuffer");
    p_glBindRenderbuffer = (BindFB)(void*)wglGetProcAddress("glBindRenderbuffer");
    p_glFramebufferTexture2D = (FBTex)(void*)wglGetProcAddress("glFramebufferTexture2D");
    p_glRenderbufferStorage = (RBStorage)(void*)wglGetProcAddress("glRenderbufferStorage");
    p_glFramebufferRenderbuffer = (FBRB)(void*)wglGetProcAddress("glFramebufferRenderbuffer");
    p_glCheckFramebufferStatus = (CheckFB)(void*)wglGetProcAddress("glCheckFramebufferStatus");
    p_glRenderbufferStorageMultisample =
        (RBStorageMS)(void*)wglGetProcAddress("glRenderbufferStorageMultisample");
    p_glBlitFramebuffer = (BlitFB)(void*)wglGetProcAddress("glBlitFramebuffer");
    g_ok = p_glGenFramebuffers && p_glGenRenderbuffers && p_glBindFramebuffer && p_glBindRenderbuffer &&
           p_glFramebufferTexture2D && p_glRenderbufferStorage && p_glFramebufferRenderbuffer &&
           p_glCheckFramebufferStatus;
    if (!g_ok) fprintf(stderr, "[xfb] no framebuffer objects: presenting at every display copy\n");
    return g_ok;
}

}  // namespace

bool xfb_active() { return Load(); }

void xfb_bind_efb(int w, int h) {
    if (!Load()) return;
    if (!g_fbo || w != g_w || h != g_h) {
        port_trace("efb-alloc", w, h);
        if (!g_fbo) {
            p_glGenFramebuffers(1, &g_fbo);
            glGenTextures(1, &g_color);
            p_glGenRenderbuffers(1, &g_depth);
        }
        g_w = w;
        g_h = h;
        // The draw code has the game's textures bound already (a resize lands here mid-frame): put back what the
        // active unit held, or the next draws would sample the EFB itself.
        GLint keep = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &keep);
        glBindTexture(GL_TEXTURE_2D, g_color);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glBindTexture(GL_TEXTURE_2D, (GLuint)keep);
        p_glBindRenderbuffer(GL_RENDERBUFFER_, g_depth);
        p_glRenderbufferStorage(GL_RENDERBUFFER_, GL_DEPTH24_STENCIL8_, w, h);
        p_glBindFramebuffer(GL_FRAMEBUFFER_, g_fbo);
        p_glFramebufferTexture2D(GL_FRAMEBUFFER_, GL_COLOR_ATTACHMENT0_, GL_TEXTURE_2D, g_color, 0);
        p_glFramebufferRenderbuffer(GL_FRAMEBUFFER_, GL_DEPTH_STENCIL_ATTACHMENT_, GL_RENDERBUFFER_, g_depth);
        if (p_glCheckFramebufferStatus(GL_FRAMEBUFFER_) != GL_FRAMEBUFFER_COMPLETE_) {
            fprintf(stderr, "[xfb] EFB framebuffer incomplete: presenting at every display copy\n");
            p_glBindFramebuffer(GL_FRAMEBUFFER_, 0);
            g_ok = 0;
            return;
        }
        // The multisampled drawing target (graphics.msaa), at the card's limit at most.
        g_samples = host_cfg().msaa;
        if (g_samples > 1 && p_glRenderbufferStorageMultisample && p_glBlitFramebuffer) {
            GLint maxS = 0;
            glGetIntegerv(GL_MAX_SAMPLES_, &maxS);
            if (g_samples > maxS) g_samples = maxS;
        } else {
            g_samples = 0;
        }
        if (g_samples > 1) {
            if (!g_msFbo) {
                p_glGenFramebuffers(1, &g_msFbo);
                p_glGenRenderbuffers(1, &g_msColor);
                p_glGenRenderbuffers(1, &g_msDepth);
            }
            p_glBindRenderbuffer(GL_RENDERBUFFER_, g_msColor);
            p_glRenderbufferStorageMultisample(GL_RENDERBUFFER_, g_samples, GL_RGBA8_, w, h);
            p_glBindRenderbuffer(GL_RENDERBUFFER_, g_msDepth);
            p_glRenderbufferStorageMultisample(GL_RENDERBUFFER_, g_samples, GL_DEPTH24_STENCIL8_, w, h);
            p_glBindFramebuffer(GL_FRAMEBUFFER_, g_msFbo);
            p_glFramebufferRenderbuffer(GL_FRAMEBUFFER_, GL_COLOR_ATTACHMENT0_, GL_RENDERBUFFER_, g_msColor);
            p_glFramebufferRenderbuffer(GL_FRAMEBUFFER_, GL_DEPTH_STENCIL_ATTACHMENT_, GL_RENDERBUFFER_, g_msDepth);
            if (p_glCheckFramebufferStatus(GL_FRAMEBUFFER_) != GL_FRAMEBUFFER_COMPLETE_) {
                fprintf(stderr, "[xfb] %dx MSAA framebuffer incomplete: anti-aliasing off\n", g_samples);
                g_samples = 0;
            } else {
                static bool told;
                if (!told) fprintf(stderr, "[xfb] EFB %dx%d, %dx MSAA\n", w, h, g_samples);
                told = true;
            }
        }
    }
    g_msDirty = g_samples > 1;  // drawing follows
    p_glBindFramebuffer(GL_FRAMEBUFFER_, g_samples > 1 ? g_msFbo : g_fbo);
}

// NICECRASH_COMPARE: draw the next frame with or without the MSAA set.
void xfb_compare(bool ms) {
    static int full;
    if (g_samples > full) full = g_samples;
    g_samples = ms ? full : 0;
}

void xfb_resolve(bool depth) {
    if (g_samples <= 1 || !g_msDirty) {
        if (g_fbo) p_glBindFramebuffer(GL_FRAMEBUFFER_, g_fbo);
        return;
    }
    port_trace("resolve", g_w, depth);
    // The game's last draw state is still set: a blit is affected by the scissor and the masks. Plain state for
    // the blit; the next draw sets everything up again.
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_COLOR_LOGIC_OP);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_ALPHA_TEST);
    glColorMask(1, 1, 1, 1);
    glDepthMask(1);
    gxr_state_dirty();
    // Submit the drawing first. Without this flush the NVIDIA driver's threaded path raced the resolve against
    // drawing still queued for the multisampled buffer: a GPU fault (System log: nvlddmkm event 153) and the driver
    // ending the process (fast fail 7, exit 0xC0000409) at the Tutorial's loading in 3-4 of 6 runs with 2x or 4x.
    // Measured 2026-11-17, 4x at 854x480: flush first 0/9 crashes (finish first 0/9, finish after 2/9, no blit 0/6).
    glFlush();
    p_glBindFramebuffer(GL_READ_FRAMEBUFFER_, g_msFbo);
    p_glBindFramebuffer(GL_DRAW_FRAMEBUFFER_, g_fbo);
    p_glBlitFramebuffer(0, 0, g_w, g_h, 0, 0, g_w, g_h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    // Depth only when a depth copy reads it.
    if (depth) p_glBlitFramebuffer(0, 0, g_w, g_h, 0, 0, g_w, g_h, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
    p_glBindFramebuffer(GL_FRAMEBUFFER_, g_fbo);
    g_msDirty = false;
}

void xfb_copy(u32 addr, int lines) {
    if (!Load() || !g_fbo) return;
    addr &= 0x1FFFFFFF;
    Xfb& x = g_xfbs[addr];
    if (NC_ENV("NICECRASH_XFBLOG")) fprintf(stderr, "[xfb] copy %08x lines %d%c", addr, lines, 10);
    if (!x.tex) glGenTextures(1, &x.tex);
    port_trace("xfb-copy", addr, lines);
    xfb_resolve();  // binds g_fbo
    glBindTexture(GL_TEXTURE_2D, x.tex);
    if (x.w != g_w || x.h != g_h) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, g_w, g_h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        x.w = g_w;
        x.h = g_h;
    }
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, g_w, g_h);
    x.serial = ++g_serial;
    x.lines = lines > 0 && lines <= 480 ? lines : 480;
    g_lastAddr = addr;
}

static bool g_forcePresent;
void xfb_force_next() { g_forcePresent = true; }  // the in-game menu draws over the same picture every frame

bool xfb_present(u32 addr, bool black, int ww, int wh) {
    if (!Load() || !g_fbo) return false;
    addr &= 0x1FFFFFFF;
    auto it = g_xfbs.find(addr);
    if (NC_ENV("NICECRASH_XFBLOG"))
        fprintf(stderr, "[xfb] present %08x %s serial %u (latest copy %08x serial %u)%c", addr,
                it == g_xfbs.end() ? "MISSING" : "ok", it == g_xfbs.end() ? 0 : it->second.serial, g_lastAddr, g_serial, 10);
    if (it == g_xfbs.end()) it = g_xfbs.find(g_lastAddr);  // the game never named one: show the latest copy
    if (it == g_xfbs.end() && !black) return false;
    // The same picture as the last presentation (the game draws a new frame every second or third retrace): the
    // window already shows it, so skip the draw and the swap (NICECRASH_PRESENTALL=1 presents every retrace).
    static u32 lastAddr = ~0u, lastSerial;
    static bool lastBlack, lastValid;
    static const bool all = getenv("NICECRASH_PRESENTALL") != nullptr;
    u32 serial = it != g_xfbs.end() ? it->second.serial : 0, shown = it != g_xfbs.end() ? it->first : 0;
    if (g_forcePresent) lastValid = false;
    g_forcePresent = false;
    if (!all && lastValid && shown == lastAddr && serial == lastSerial && black == lastBlack && ww == g_presW && wh == g_presH)
        return false;
    lastValid = true;
    lastAddr = shown;
    lastSerial = serial;
    lastBlack = black;
    g_presW = ww;
    g_presH = wh;
    p_glBindFramebuffer(GL_FRAMEBUFFER_, 0);
    glViewport(0, 0, ww, wh);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_ALPHA_TEST);
    glColorMask(1, 1, 1, 1);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    if (!black && it != g_xfbs.end()) {
        // The picture keeps its shape (16:9 or 4:3) in any window: centred, black bars outside.
        float want = sdk_widescreen() ? 16.0f / 9.0f : 4.0f / 3.0f, have = (float)ww / (float)(wh ? wh : 1);
        int vw = ww, vh = wh;
        if (have > want * 1.01f) vw = (int)(wh * want + 0.5f);
        else if (have < want / 1.01f) vh = (int)(ww / want + 0.5f);
        glViewport((ww - vw) / 2, (wh - vh) / 2, vw, vh);
        glMatrixMode(GL_PROJECTION);
        glLoadIdentity();
        glOrtho(0, 1, 0, 1, -1, 1);
        glMatrixMode(GL_MODELVIEW);
        glLoadIdentity();
        glEnable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, it->second.tex);
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
        // The EFB's first `lines` rows (the top of the texture) fill the middle of the screen, black above and below.
        float used = it->second.lines / 480.0f, v0 = 1.0f - used, y0 = (1.0f - used) * 0.5f, y1 = y0 + used;
        glBegin(GL_QUADS);
        glTexCoord2f(0, v0); glVertex2f(0, y0);
        glTexCoord2f(1, v0); glVertex2f(1, y0);
        glTexCoord2f(1, 1); glVertex2f(1, y1);
        glTexCoord2f(0, 1); glVertex2f(0, y1);
        glEnd();
        glDisable(GL_TEXTURE_2D);
    }
    return true;
}

void xfb_rebind_efb() {
    if (g_ok > 0 && g_fbo) p_glBindFramebuffer(GL_FRAMEBUFFER_, g_samples > 1 ? g_msFbo : g_fbo);
}

unsigned xfb_efb_color() { return g_color; }

bool xfb_target_tex(unsigned tex, int w, int h) {
    if (!Load() || !g_fbo) return false;
    port_trace("target-tex", tex, w);
    static GLuint fbo;
    if (!fbo) p_glGenFramebuffers(1, &fbo);
    p_glBindFramebuffer(GL_FRAMEBUFFER_, fbo);
    p_glFramebufferTexture2D(GL_FRAMEBUFFER_, GL_COLOR_ATTACHMENT0_, GL_TEXTURE_2D, tex, 0);
    static bool checked;  // RGBA8 colour-only targets: one completeness check is enough
    if (!checked) {
        if (p_glCheckFramebufferStatus(GL_FRAMEBUFFER_) != GL_FRAMEBUFFER_COMPLETE_) {
            p_glBindFramebuffer(GL_FRAMEBUFFER_, g_fbo);
            return false;
        }
        checked = true;
    }
    glViewport(0, 0, w, h);
    return true;
}

namespace {
GLuint g_shFbo, g_shColor, g_shDepth;
int g_shW, g_shH;
}  // namespace

bool xfb_shadow_start() {
    if (!Load() || !g_fbo || !p_glBlitFramebuffer || g_samples > 1) return false;
    if (!g_shFbo || g_shW != g_w || g_shH != g_h) {
        if (!g_shFbo) {
            p_glGenFramebuffers(1, &g_shFbo);
            p_glGenRenderbuffers(1, &g_shColor);
            p_glGenRenderbuffers(1, &g_shDepth);
        }
        p_glBindRenderbuffer(GL_RENDERBUFFER_, g_shColor);
        p_glRenderbufferStorage(GL_RENDERBUFFER_, GL_RGBA8_, g_w, g_h);
        p_glBindRenderbuffer(GL_RENDERBUFFER_, g_shDepth);
        p_glRenderbufferStorage(GL_RENDERBUFFER_, GL_DEPTH24_STENCIL8_, g_w, g_h);
        p_glBindFramebuffer(GL_FRAMEBUFFER_, g_shFbo);
        p_glFramebufferRenderbuffer(GL_FRAMEBUFFER_, GL_COLOR_ATTACHMENT0_, GL_RENDERBUFFER_, g_shColor);
        p_glFramebufferRenderbuffer(GL_FRAMEBUFFER_, GL_DEPTH_STENCIL_ATTACHMENT_, GL_RENDERBUFFER_, g_shDepth);
        const bool ok = p_glCheckFramebufferStatus(GL_FRAMEBUFFER_) == GL_FRAMEBUFFER_COMPLETE_;
        p_glBindFramebuffer(GL_FRAMEBUFFER_, g_fbo);
        if (!ok) return false;
        g_shW = g_w, g_shH = g_h;
    }
    // A blit is cut by the scissor and the write masks: plain state for it (the next draw sets everything up again).
    glDisable(GL_SCISSOR_TEST);
    glColorMask(1, 1, 1, 1);
    glDepthMask(1);
    glStencilMask(0xFF);
    gxr_state_dirty();
    p_glBindFramebuffer(GL_READ_FRAMEBUFFER_, g_fbo);
    p_glBindFramebuffer(GL_DRAW_FRAMEBUFFER_, g_shFbo);
    p_glBlitFramebuffer(0, 0, g_w, g_h, 0, 0, g_w, g_h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    p_glBlitFramebuffer(0, 0, g_w, g_h, 0, 0, g_w, g_h, GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT, GL_NEAREST);
    p_glBindFramebuffer(GL_FRAMEBUFFER_, g_fbo);
    return true;
}

void xfb_shadow_bind(bool shadow) { p_glBindFramebuffer(GL_FRAMEBUFFER_, shadow ? g_shFbo : g_fbo); }

// d (may be null): the first differing pixel's values in both, its stencil in the EFB, the largest channel difference,
// the box of the differing pixels; dump (a path stem): both pictures as <stem>_late.bmp and <stem>_inorder.bmp.
long xfb_shadow_compare(int* x, int* y, ShadowDiff* d, const char* dump) {
    std::vector<unsigned char> a((size_t)g_w * g_h * 4), b(a.size());
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    p_glBindFramebuffer(GL_FRAMEBUFFER_, g_fbo);
    glReadPixels(0, 0, g_w, g_h, GL_RGBA, GL_UNSIGNED_BYTE, a.data());
    p_glBindFramebuffer(GL_FRAMEBUFFER_, g_shFbo);
    glReadPixels(0, 0, g_w, g_h, GL_RGBA, GL_UNSIGNED_BYTE, b.data());
    p_glBindFramebuffer(GL_FRAMEBUFFER_, g_fbo);
    long n = 0;
    int x0 = g_w, y0 = g_h, x1 = -1, y1 = -1, big = 0;
    for (size_t i = 0; i < a.size(); i += 4)
        if (memcmp(&a[i], &b[i], 4)) {
            const int px = (int)(i / 4 % g_w), py = (int)(i / 4 / g_w);
            if (!n) *x = px, *y = py;
            if (px < x0) x0 = px;
            if (px > x1) x1 = px;
            if (py < y0) y0 = py;
            if (py > y1) y1 = py;
            for (int c = 0; c < 4; c++) big = std::max(big, std::abs((int)a[i + c] - (int)b[i + c]));
            n++;
        }
    if (d && n) {
        const size_t i = ((size_t)*y * g_w + *x) * 4;
        memcpy(d->late, &a[i], 4);
        memcpy(d->inOrder, &b[i], 4);
        unsigned char st = 0;
        glReadPixels(*x, *y, 1, 1, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, &st);
        d->stencil = st;
        d->maxDiff = big;
        d->x0 = x0, d->y0 = y0, d->x1 = x1, d->y1 = y1;
    }
    if (dump && n) {
        for (int k = 0; k < 2; k++) {
            char path[300];
            snprintf(path, sizeof path, "%s_%s.bmp", dump, k ? "inorder" : "late");
            const std::vector<unsigned char>& px = k ? b : a;
            if (FILE* f = fopen(path, "wb")) {
                BITMAPFILEHEADER fh{};
                BITMAPINFOHEADER ih{};
                ih.biSize = sizeof ih, ih.biWidth = g_w, ih.biHeight = g_h, ih.biPlanes = 1, ih.biBitCount = 32;
                fh.bfType = 0x4D42, fh.bfOffBits = sizeof fh + sizeof ih, fh.bfSize = fh.bfOffBits + g_w * g_h * 4;
                fwrite(&fh, sizeof fh, 1, f);
                fwrite(&ih, sizeof ih, 1, f);
                for (size_t j = 0; j < px.size(); j += 4) {
                    unsigned char q[4] = {px[j + 2], px[j + 1], px[j], 255};
                    fwrite(q, 4, 1, f);
                }
                fclose(f);
            }
        }
    }
    return n;
}
