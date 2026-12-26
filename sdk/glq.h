// The GL thread (sdk/glq.cpp): the render thread's OpenGL calls, run by a thread of their own.
//
// Include this after <GL/gl.h> in every file that calls OpenGL. It renames the calls to wrappers (glEnable ->
// glq_glEnable, wglGetProcAddress -> the wrapper of the function asked for, SwapBuffers, wglMakeCurrent). With the GL
// thread off (the setting graphics.draw_thread = 0, fewer than 4 processor threads, or NICECRASH_GLTHREAD=0) a wrapper calls the
// real function at once, as before.
// With it on, the wrapper writes the call into a queue and returns; the GL thread, which then owns the context, makes
// the calls in the same order. Calls that return something, or take a pointer the driver reads later, wait for the
// GL thread to reach them, so everything stays in order.
#pragma once
#include <windows.h>
#include <GL/gl.h>
#include <vector>

namespace glq {
bool Threaded();
void* Proc(const char* name);    // wglGetProcAddress
BOOL Swap(HDC dc);               // SwapBuffers
BOOL MakeCurrent(HDC dc, HGLRC rc);
void Kick();                     // hand over what is queued (before the calling thread sleeps)
void FrameLog(double frames);    // NICECRASH_FRAMETIME: calls queued, calls waited for
void WaitTotals(unsigned long long* n, unsigned long long* tsc);  // study: waits for the GL thread so far, and their time
// New textures' levels (sdk/gxrender.cpp, TexLevel): glTexImage2D of pixels from malloc, into the texture bound when it
// is called. Queued, not waited for: the GL thread uploads the pixels and keeps or frees the buffer.
void TexImageOwned(unsigned level, int w, int h, std::vector<unsigned char>& pixels);
void TexBufTake(std::vector<unsigned char>& out, size_t need);
// The queued swap (display.queued_swap, sdk/vi.cpp): Swap returns before the driver's wait for the display. The
// writer turns it on and off (it stays off with the GL thread off) and may wait for the swap it queued (WaitSwap);
// any thread may wait a while for it to be made (SwapSettled: false if it was not, within ms). The window thread holds
// queued swaps back while it changes the window (HoldSwaps(true) before SwapSettled, HoldSwaps(false) after); a swap
// not made in time, it lets go and tries again later (sdk/winmode.inc).
void SetQueuedSwap(bool on);
bool SwapQueued();
void WaitSwap();
void HoldSwaps(bool on);
LONG SwapsMade(LONGLONG* lastAt);  // queued swaps made so far, and when the last returned (QPC): NICECRASH_PACELOG
bool SwapSettled(DWORD ms);
DWORD SwapOutFor();  // how long the queued swap still out has been (queued, then in the driver), in ms; 0: none
}  // namespace glq

// kind, return type, name, (parameters), (arguments). Kinds: A = queued; S = waits for the GL thread (and gives its
// result); the others are written by hand in glq.cpp.
#define GLQ_CORE(X)                                                                                                    \
    X(A, void, glEnable, (GLenum a), (a))                                                                              \
    X(A, void, glDisable, (GLenum a), (a))                                                                             \
    X(A, void, glTexParameteri, (GLenum a, GLenum b, GLint c), (a, b, c))                                              \
    X(A, void, glTexParameterf, (GLenum a, GLenum b, GLfloat c), (a, b, c))                                            \
    X(A, void, glVertex2f, (GLfloat a, GLfloat b), (a, b))                                                             \
    X(A, void, glBindTexture, (GLenum a, GLuint b), (a, b))                                                            \
    X(A, void, glTexCoord2f, (GLfloat a, GLfloat b), (a, b))                                                           \
    X(A, void, glPixelStorei, (GLenum a, GLint b), (a, b))                                                             \
    X(H, void, glTexImage2D,                                                                                           \
      (GLenum a, GLint b, GLint c, GLsizei d, GLsizei e, GLint f, GLenum g, GLenum h, const GLvoid* i),                \
      (a, b, c, d, e, f, g, h, i))                                                                                     \
    X(S, void, glGenTextures, (GLsizei a, GLuint* b), (a, b))                                                          \
    X(A, void, glMatrixMode, (GLenum a), (a))                                                                          \
    X(A, void, glLoadIdentity, (void), ())                                                                             \
    X(H, void, glReadPixels, (GLint a, GLint b, GLsizei c, GLsizei d, GLenum e, GLenum f, GLvoid* g),                  \
      (a, b, c, d, e, f, g))                                                                                           \
    X(S, const GLubyte*, glGetString, (GLenum a), (a))                                                                 \
    X(A, void, glColor4f, (GLfloat a, GLfloat b, GLfloat c, GLfloat d), (a, b, c, d))                                  \
    X(A, void, glViewport, (GLint a, GLint b, GLsizei c, GLsizei d), (a, b, c, d))                                     \
    X(S, GLboolean, glIsEnabled, (GLenum a), (a))                                                                      \
    X(S, void, glGetIntegerv, (GLenum a, GLint* b), (a, b))                                                            \
    X(A, void, glEnd, (void), ())                                                                                      \
    X(A, void, glBegin, (GLenum a), (a))                                                                               \
    X(A, void, glDisableClientState, (GLenum a), (a))                                                                  \
    X(A, void, glEnableClientState, (GLenum a), (a))                                                                   \
    X(A, void, glColorMask, (GLboolean a, GLboolean b, GLboolean c, GLboolean d), (a, b, c, d))                        \
    X(A, void, glOrtho, (GLdouble a, GLdouble b, GLdouble c, GLdouble d, GLdouble e, GLdouble f), (a, b, c, d, e, f))  \
    X(A, void, glTexEnvi, (GLenum a, GLenum b, GLint c), (a, b, c))                                                    \
    X(H, void, glDeleteTextures, (GLsizei a, const GLuint* b), (a, b))                                                 \
    X(S, void, glTexSubImage2D,                                                                                        \
      (GLenum a, GLint b, GLint c, GLint d, GLsizei e, GLsizei f, GLenum g, GLenum h, const GLvoid* i),                \
      (a, b, c, d, e, f, g, h, i))                                                                                     \
    X(A, void, glReadBuffer, (GLenum a), (a))                                                                          \
    X(A, void, glFlush, (void), ())                                                                                    \
    X(S, void, glFinish, (void), ())                                                                                   \
    X(A, void, glDepthMask, (GLboolean a), (a))                                                                        \
    X(A, void, glBlendFunc, (GLenum a, GLenum b), (a, b))                                                              \
    X(H, void, glVertexPointer, (GLint a, GLenum b, GLsizei c, const GLvoid* d), (a, b, c, d))                         \
    X(H, void, glTexCoordPointer, (GLint a, GLenum b, GLsizei c, const GLvoid* d), (a, b, c, d))                       \
    X(H, void, glColorPointer, (GLint a, GLenum b, GLsizei c, const GLvoid* d), (a, b, c, d))                          \
    X(A, void, glScissor, (GLint a, GLint b, GLsizei c, GLsizei d), (a, b, c, d))                                      \
    X(S, void, glGetTexLevelParameteriv, (GLenum a, GLint b, GLenum c, GLint* d), (a, b, c, d))                        \
    X(S, GLenum, glGetError, (void), ())                                                                               \
    X(H, void, glDrawArrays, (GLenum a, GLint b, GLsizei c), (a, b, c))                                                \
    X(A, void, glClearColor, (GLclampf a, GLclampf b, GLclampf c, GLclampf d), (a, b, c, d))                           \
    X(A, void, glClear, (GLbitfield a), (a))                                                                           \
    X(A, void, glPushAttrib, (GLbitfield a), (a))                                                                      \
    X(A, void, glPopAttrib, (void), ())                                                                                \
    X(A, void, glLogicOp, (GLenum a), (a))                                                                             \
    X(S, void, glGetTexImage, (GLenum a, GLint b, GLenum c, GLenum d, GLvoid* e), (a, b, c, d, e))                     \
    X(A, void, glFrontFace, (GLenum a), (a))                                                                           \
    X(H, void, glDrawElements, (GLenum a, GLsizei b, GLenum c, const GLvoid* d), (a, b, c, d))                         \
    X(A, void, glDepthFunc, (GLenum a), (a))                                                                           \
    X(A, void, glCullFace, (GLenum a), (a))                                                                            \
    X(A, void, glCopyTexSubImage2D, (GLenum a, GLint b, GLint c, GLint d, GLint e, GLint f, GLsizei g, GLsizei h),     \
      (a, b, c, d, e, f, g, h))                                                                                        \
    X(A, void, glClearDepth, (GLclampd a), (a))                                                                        \
    X(A, void, glAlphaFunc, (GLenum a, GLclampf b), (a, b))                                                            \
    X(A, void, glStencilFunc, (GLenum a, GLint b, GLuint c), (a, b, c))                                                \
    X(A, void, glStencilOp, (GLenum a, GLenum b, GLenum c), (a, b, c))                                                 \
    X(A, void, glClearStencil, (GLint a), (a))                                                                         \
    X(A, void, glStencilMask, (GLuint a), (a))

#define GLQ_DECL(kind, ret, name, params, args) ret APIENTRY glq_##name params;
GLQ_CORE(GLQ_DECL)
#undef GLQ_DECL

#ifndef GLQ_IMPL
#define wglGetProcAddress(name) ((PROC)glq::Proc(name))
#define SwapBuffers(dc) glq::Swap(dc)
#define wglMakeCurrent(dc, rc) glq::MakeCurrent(dc, rc)
#define glEnable glq_glEnable
#define glDisable glq_glDisable
#define glTexParameteri glq_glTexParameteri
#define glTexParameterf glq_glTexParameterf
#define glVertex2f glq_glVertex2f
#define glBindTexture glq_glBindTexture
#define glTexCoord2f glq_glTexCoord2f
#define glPixelStorei glq_glPixelStorei
#define glTexImage2D glq_glTexImage2D
#define glGenTextures glq_glGenTextures
#define glMatrixMode glq_glMatrixMode
#define glLoadIdentity glq_glLoadIdentity
#define glReadPixels glq_glReadPixels
#define glGetString glq_glGetString
#define glColor4f glq_glColor4f
#define glViewport glq_glViewport
#define glIsEnabled glq_glIsEnabled
#define glGetIntegerv glq_glGetIntegerv
#define glEnd glq_glEnd
#define glBegin glq_glBegin
#define glDisableClientState glq_glDisableClientState
#define glEnableClientState glq_glEnableClientState
#define glColorMask glq_glColorMask
#define glOrtho glq_glOrtho
#define glTexEnvi glq_glTexEnvi
#define glDeleteTextures glq_glDeleteTextures
#define glTexSubImage2D glq_glTexSubImage2D
#define glReadBuffer glq_glReadBuffer
#define glFlush glq_glFlush
#define glFinish glq_glFinish
#define glDepthMask glq_glDepthMask
#define glBlendFunc glq_glBlendFunc
#define glVertexPointer glq_glVertexPointer
#define glTexCoordPointer glq_glTexCoordPointer
#define glColorPointer glq_glColorPointer
#define glScissor glq_glScissor
#define glGetTexLevelParameteriv glq_glGetTexLevelParameteriv
#define glGetError glq_glGetError
#define glDrawArrays glq_glDrawArrays
#define glClearColor glq_glClearColor
#define glClear glq_glClear
#define glPushAttrib glq_glPushAttrib
#define glPopAttrib glq_glPopAttrib
#define glLogicOp glq_glLogicOp
#define glGetTexImage glq_glGetTexImage
#define glFrontFace glq_glFrontFace
#define glDrawElements glq_glDrawElements
#define glDepthFunc glq_glDepthFunc
#define glCullFace glq_glCullFace
#define glCopyTexSubImage2D glq_glCopyTexSubImage2D
#define glClearDepth glq_glClearDepth
#define glAlphaFunc glq_glAlphaFunc
#define glStencilFunc glq_glStencilFunc
#define glStencilOp glq_glStencilOp
#define glClearStencil glq_glClearStencil
#define glStencilMask glq_glStencilMask
#endif
