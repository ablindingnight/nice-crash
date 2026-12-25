// GX TEV as GLSL: each distinct TEV configuration (stage count, combiner inputs/ops, orders, konst selections, swap
// tables, alpha compare) becomes one generated fragment program; register and konst colours are uniforms. Covers
// the colour/alpha combiners including the compare modes, konst colours, raster/texture swap tables and the alpha
// compare with its two references and logic op. Indirect texturing and fog (not its range adjustment) too.
// Register layouts follow public GX documentation (YAGCD, Dolphin's VideoCommon); this code is the port's own.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include "glq.h"  // after gl.h: the calls go through the GL thread's wrappers
#include "gxsync.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <string>
#include <unordered_map>
#include <vector>
#include "env.h"
#include "gxinterp.h"
#include "gxtev.h"
#include "hostcfg.h"
#include "portconfig.h"

namespace {

typedef char GLchar_;
#define GL_FRAGMENT_SHADER_ 0x8B30
#define GL_VERTEX_SHADER_ 0x8B31
#define GL_COMPILE_STATUS_ 0x8B81
#define GL_LINK_STATUS_ 0x8B82
#define GL_TEXTURE0_ 0x84C0

#define GLFUNCS(X)                                                                         \
    X(GLuint, glCreateShader, (GLenum))                                                    \
    X(void, glShaderSource, (GLuint, GLsizei, const GLchar_* const*, const GLint*))        \
    X(void, glCompileShader, (GLuint))                                                     \
    X(void, glGetShaderiv, (GLuint, GLenum, GLint*))                                       \
    X(void, glGetShaderInfoLog, (GLuint, GLsizei, GLsizei*, GLchar_*))                     \
    X(GLuint, glCreateProgram, (void))                                                     \
    X(void, glAttachShader, (GLuint, GLuint))                                              \
    X(void, glBindAttribLocation, (GLuint, GLuint, const GLchar_*))                        \
    X(void, glLinkProgram, (GLuint))                                                       \
    X(void, glGetProgramiv, (GLuint, GLenum, GLint*))                                      \
    X(void, glGetProgramInfoLog, (GLuint, GLsizei, GLsizei*, GLchar_*))                    \
    X(void, glUseProgram, (GLuint))                                                        \
    X(GLint, glGetUniformLocation, (GLuint, const GLchar_*))                               \
    X(void, glUniform1i, (GLint, GLint))                                                   \
    X(void, glUniform1iv, (GLint, GLsizei, const GLint*))                                  \
    X(void, glUniform2f, (GLint, GLfloat, GLfloat))                                        \
    X(void, glUniform4fv, (GLint, GLsizei, const GLfloat*))                                    X(void, glUniform3fv, (GLint, GLsizei, const GLfloat*))                                    X(void, glUniform2fv, (GLint, GLsizei, const GLfloat*))                                    X(void, glUniform1fv, (GLint, GLsizei, const GLfloat*))                                \
    X(void, glVertexAttrib4f, (GLuint, GLfloat, GLfloat, GLfloat, GLfloat))               \
    X(void, glActiveTexture, (GLenum))                                                     \
    X(void, glMultiTexCoord2f, (GLenum, GLfloat, GLfloat))                                     X(void, glClientActiveTexture, (GLenum))                                                   X(void, glVertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void*))     X(void, glEnableVertexAttribArray, (GLuint))                                               X(void, glDisableVertexAttribArray, (GLuint))

#define DECL(ret, name, args) typedef ret(APIENTRY* name##_t) args; name##_t p_##name;
GLFUNCS(DECL)
#undef DECL

// Blend entry points (named by hand: the system gl.h may declare these names itself).
typedef void(APIENTRY* BlendFuncSep_t)(GLenum, GLenum, GLenum, GLenum);
typedef void(APIENTRY* BlendEqSep_t)(GLenum, GLenum);
typedef void(APIENTRY* BlendColor_t)(GLfloat, GLfloat, GLfloat, GLfloat);
BlendFuncSep_t p_blendFuncSep;
BlendEqSep_t p_blendEqSep;
BlendColor_t p_blendColor;

int g_ok = -1;  // -1 = not tried yet

bool Load() {
    if (g_ok >= 0) return g_ok;
    g_ok = 1;
#define LOAD(ret, name, args)                                         \
    p_##name = (name##_t)(void*)wglGetProcAddress(#name);              \
    if (!p_##name) {                                                   \
        fprintf(stderr, "[tev] %s missing: TEV shaders off\n", #name); \
        g_ok = 0;                                                      \
    }
    GLFUNCS(LOAD)
#undef LOAD
    p_blendFuncSep = (BlendFuncSep_t)(void*)wglGetProcAddress("glBlendFuncSeparate");
    p_blendEqSep = (BlendEqSep_t)(void*)wglGetProcAddress("glBlendEquationSeparate");
    p_blendColor = (BlendColor_t)(void*)wglGetProcAddress("glBlendColor");
    if (NC_ENV("NICECRASH_NOTEV")) g_ok = 0;
    return g_ok;
}

struct Prog {
    GLuint id;
    bool gpu;  // the GPU transform-and-lighting vertex program (UberVS)
    GLint reg, kon, aref, tex, tdim, imtx, ishift;
    GLint tmap[8];  // the named samplers (BuildFS); -1 for a map the program does not sample
    // The uniform values last given to this program (programs keep them).
    bool sent = false;
    float vReg[16], vKon[16], vAref[4], vDims[16], vMtx[18], vShift[3], vFog[8];
    GLint fog = -1;
    bool homeKept = false;  // HOME drew with this text this run (its fields are in home.txt)
};
// By key (the register fields). Several keys often generate the same program text (293 keys, 78 texts in a menus-race-
// menus run): those share one Prog, so the text is linked once and draws that differ only in such fields keep the
// program bound. NICECRASH_SHADERSHARE=0 (testing): one program per key, as before.
std::unordered_map<std::string, Prog*> g_progs;

const char* kVS =
    "#version 120\n"
    "attribute vec4 col1in;\n"
    "varying vec4 col1;\n"
    "void main() {\n"
    "  gl_Position = ftransform();\n"
    "  gl_FrontColor = gl_Color;\n"
    "  col1 = col1in;\n"
    "  gl_TexCoord[0] = gl_MultiTexCoord0; gl_TexCoord[1] = gl_MultiTexCoord1;\n"
    "  gl_TexCoord[2] = gl_MultiTexCoord2; gl_TexCoord[3] = gl_MultiTexCoord3;\n"
    "  gl_TexCoord[4] = gl_MultiTexCoord4; gl_TexCoord[5] = gl_MultiTexCoord5;\n"
    "  gl_TexCoord[6] = gl_MultiTexCoord6; gl_TexCoord[7] = gl_MultiTexCoord7;\n"
    "}\n";

const char* kCIn[16] = {"r0.rgb", "r0.aaa", "r1.rgb", "r1.aaa", "r2.rgb", "r2.aaa", "r3.rgb", "r3.aaa",
                        "tx.rgb", "tx.aaa", "ras.rgb", "ras.aaa", "vec3(1.0)", "vec3(0.5)", "kc", "vec3(0.0)"};
const char* kAIn[8] = {"r0.a", "r1.a", "r2.a", "r3.a", "tx.a", "ras.a", "ka", "0.0"};
const char* kReg[4] = {"r0", "r1", "r2", "r3"};

std::string Swizzle(int table) {
    u32 k0 = g_gx.bp[0xF6 + table * 2], k1 = g_gx.bp[0xF7 + table * 2];
    const char* c = "rgba";
    std::string s = ".";
    s += c[k0 & 3];
    s += c[(k0 >> 2) & 3];
    s += c[k1 & 3];
    s += c[(k1 >> 2) & 3];
    return s;
}

std::string KColor(int sel) {
    if (sel < 8) {
        char b[32];
        snprintf(b, sizeof b, "vec3(%.6f)", (8 - sel) / 8.0);
        return b;
    }
    if (sel < 12) return "vec3(1.0)";  // reserved
    if (sel < 16) return std::string("kon[") + char('0' + (sel - 12)) + "].rgb";
    const char* comp = "rgba";
    return std::string("kon[") + char('0' + (sel & 3)) + "]." + std::string(3, comp[(sel - 16) / 4]);
}

std::string KAlpha(int sel) {
    if (sel < 8) {
        char b[32];
        snprintf(b, sizeof b, "%.6f", (8 - sel) / 8.0);
        return b;
    }
    if (sel < 16) return "1.0";  // reserved
    const char* comp = "rgba";
    return std::string("kon[") + char('0' + (sel & 3)) + "]." + comp[(sel - 16) / 4];
}

const char* kBias[3] = {"", " + 0.5", " - 0.5"};
const char* kScale[4] = {"1.0", "2.0", "4.0", "0.5"};

// Packed comparison operands of the compare modes (8-bit integer values).
std::string Packed(const std::string& v, int mode) {
    switch (mode >> 1) {
    case 0: return "q8(" + v + ".r)";
    case 1: return "(q8(" + v + ".g) * 256.0 + q8(" + v + ".r))";
    default: return "(q8(" + v + ".b) * 65536.0 + q8(" + v + ".g) * 256.0 + q8(" + v + ".r))";
    }
}

// Fog type (BP 0xF1 bits 21-23) and projection (bit 20: orthographic); 0 = no fog. NICECRASH_NOFOG=1 turns fog off.
u32 FogKey() {
    static const bool off = getenv("NICECRASH_NOFOG") != nullptr;
    u32 f = (g_gx.bp[0xF1] >> 20) & 15;
    return off || (f >> 1) == 0 ? 0 : f;
}

// The alpha compare (BP 0xF3) as the program depends on it. GX's compare functions come in complementary pairs, c and
// 7 - c (never/always, less/gequal, equal/nequal, lequal/greater), so a program tests the pair's first function and
// the aref uniform says whether to invert: the two passes of the game's alpha-tested models (lequal, then greater:
// SetAlphaPassState) share one program instead of switching programs ~1800 times a race frame. ~0u: no compare.
// NICECRASH_RW=<word>,<word>...: measuring switches of the render-waste study (handoff/PORT_RENDER_WASTE_2026-12-19.md).
// Most of them draw a wrong picture: they bound what a part of the frame costs.
}  // namespace
bool rw_flag(const char* name) {
    static const char* e = getenv("NICECRASH_RW");
    if (!e) return false;
    const size_t n = strlen(name);
    for (const char* p = e; (p = strstr(p, name)) != nullptr; p += n)
        if ((p == e || p[-1] == ',') && (p[n] == 0 || p[n] == ',')) return true;
    return false;
}
namespace {
// The alpha compare register as drawn. noac: the game's default compare (alpha > 0) is not tested (a bound).
u32 EffAcmp() {
    u32 acmp = g_gx.bp[0xF3];
    static const bool noac = rw_flag("noac");
    if (noac && ((acmp >> 16) & 0xFF) == (4 | 0 << 3 | 1 << 6) && (acmp & 0xFF) == 0) acmp |= 0x3F0000, acmp &= ~0xC00000u;
    return acmp;
}
u32 AlphaKey() {
    u32 acmp = EffAcmp();
    int comp0 = (acmp >> 16) & 7, comp1 = (acmp >> 19) & 7, logic = (acmp >> 22) & 3;
    if (comp0 == 7 && comp1 == 7 && logic == 0) return ~0u;
    auto base = [](int c) { return c < 4 ? c : 7 - c; };
    return (u32)(base(comp0) | base(comp1) << 2 | logic << 4);
}

std::string BuildFS(int nStages, const bool texOk[8]) {
    std::string s =
        "#version 120\n"
        "uniform sampler2D tex[8];\n"
        "uniform vec4 reg[4];\n"
        "uniform vec4 kon[4];\n"
        "uniform vec4 aref;\n"  // the two 8-bit refs; z, w: invert the first, second compare (AlphaKey)
        "uniform vec2 tdim[8];\n"
        "uniform vec3 imtx[6];\n"
        "uniform float ishift[3];\n"
        "uniform vec4 fog[2];\n"
        "varying vec4 col1;\n"
        "float q8(float x) { return floor(clamp(x, 0.0, 1.0) * 255.0 + 0.5); }\n"
        "vec3 q8(vec3 x) { return floor(clamp(x, 0.0, 1.0) * 255.0 + 0.5); }\n"
        // Manual texture sampling, as the hardware (and Dolphin's \"manual texture sampling\"): the coordinate in
        // 1/128 texel, the texel index wrapped by the texture's own mode (0 clamp, 1 repeat, 2 mirror), bilinear
        // weights in 1/16, every fetch at an exact texel centre. The GL sampler's rounding drew a band of shifted
        // blocks across the Bink title video.
        "float wrapc(float i, float n, float m) {\n"
        "  if (m == 1.0) return mod(i, n);\n"
        "  if (m == 2.0) { float k = mod(i, 2.0 * n); return k < n ? k : 2.0 * n - 1.0 - k; }\n"
        "  return clamp(i, 0.0, n - 1.0);\n"
        "}\n"
        "vec4 fetch(sampler2D t, vec2 i, vec2 n, vec2 m) {\n"
        "  return texture2D(t, (vec2(wrapc(i.x, n.x, m.x), wrapc(i.y, n.y, m.y)) + 0.5) / n);\n"
        "}\n"
        "vec4 sampleGX(sampler2D t, vec2 tc, vec2 n, vec2 m, float lin) {\n"
        "  if (lin < 0.5) return fetch(t, floor(tc / 128.0), n, m);\n"
        "  vec2 c = tc - 64.0;\n"
        "  vec2 i0 = floor(c / 128.0);\n"
        "  vec2 f = floor((c - i0 * 128.0) / 8.0) / 16.0;\n"
        "  vec4 a = fetch(t, i0, n, m), b = fetch(t, i0 + vec2(1.0, 0.0), n, m);\n"
        "  vec4 d = fetch(t, i0 + vec2(0.0, 1.0), n, m), e = fetch(t, i0 + vec2(1.0, 1.0), n, m);\n"
        "  return mix(mix(a, b, f.x), mix(d, e, f.x), f.y);\n"
        "}\n"
        // The same without the hardware's rounding, for smooth lookups (see fine[] below).
        "vec4 sampleFine(sampler2D t, vec2 tc, vec2 n, vec2 m) {\n"
        "  vec2 c = tc / 128.0 - 0.5;\n"
        "  vec2 i0 = floor(c);\n"
        "  vec2 f = c - i0;\n"
        "  vec4 a = fetch(t, i0, n, m), b = fetch(t, i0 + vec2(1.0, 0.0), n, m);\n"
        "  vec4 d = fetch(t, i0 + vec2(0.0, 1.0), n, m), e = fetch(t, i0 + vec2(1.0, 1.0), n, m);\n"
        "  return mix(mix(a, b, f.x), mix(d, e, f.x), f.y);\n"
        "}\n"
        "void main() {\n"
        "  vec4 r0 = reg[0], r1 = reg[1], r2 = reg[2], r3 = reg[3];\n"
        "  vec4 tx = vec4(0.0), ras = vec4(0.0);\n"
        "  vec3 kc = vec3(0.0); float ka = 0.0;\n"
        "  vec3 ca, cb, cc, cd; float aa, ab, ac, ad;\n"
        "  vec2 tc = vec2(0.0), prevtc = vec2(0.0), itr; vec3 ic;\n";
    int lastC = 0, lastA = 0;
    char b[512];
    // Indirect stages (BP 0x27 order, 0x25/0x26 coordinate scales): each looks up its texture once; the 8-bit values
    // (alpha, blue, green = s, t, u) feed the TEV stages that reference the stage.
    int nInd = (g_gx.bp[0x00] >> 16) & 7;
    // fine[i]: a filtered lookup whose whole 8-bit values only move coordinates (the truck paint's reflection). The
    // hardware rounds its weights to 1/16 and its values to 8 bits: too small to see at 480 lines, blocks at 1080.
    // Everything else (Bink's ramp lookups need the exact values) keeps the rounding.
    bool fine[4] = {};
    for (int i = 0; i < nInd && i < 4; i++) {
        int imap = (g_gx.bp[0x27] >> (6 * i)) & 7;
        fine[i] = (g_gx.bp[(imap < 4 ? 0x80 : 0xA0) + (imap & 3)] >> 4) & 1;
    }
    for (int st = 0; st < nStages; st++) {
        u32 ind = g_gx.bp[0x10 + st];
        int mid = (ind >> 9) & 15;
        int sw = ind >> 13 & 7, tw = ind >> 16 & 7;  // 0 = no wrap, 6 = the plain coordinate is dropped
        bool plain = (sw == 0 || sw == 6) && (tw == 0 || tw == 6) && !(ind >> 20 & 1);
        if (mid && ((ind >> 2 & 3) || mid >= 4 || (ind >> 7 & 3) || !plain)) fine[ind & 3] = false;
    }
    for (int i = 0; i < nInd && i < 4; i++) {
        u32 iref = g_gx.bp[0x27] >> (6 * i);
        int imap = iref & 7, icoord = (iref >> 3) & 7;
        u32 ss = g_gx.bp[0x25 + i / 2] >> ((i & 1) * 8);
        int sS = ss & 15, sT = (ss >> 4) & 15;
        if (texOk[imap]) {
            // Fixed point as the hardware: the coordinate in 1/128 texels shifted by the indirect scale, then the
            // same sampler as a TEV stage (sampleGX: exact texel fetches, so no GL rounding puts a row of the Bink
            // ramp lookups one row off), with the map's own wrap and filter. The lookup is bilinear when the
            // texture says so (Dolphin samples it the same way): the truck paint's reflection offsets ("imap%d.tex")
            // were point-sampled, which drew the envmap as stepped blocks.
            u32 imode = g_gx.bp[(imap < 4 ? 0x80 : 0xA0) + (imap & 3)];
            static const int kIWrap[4] = {0, 1, 2, 1};
            if (fine[i])
                snprintf(b, sizeof b,
                         "  vec2 ic%d = gl_TexCoord[%d].st * tdim[%d] * 128.0 / vec2(%d.0, %d.0);\n"
                         "  vec3 ind%d = sampleFine(tex[%d], ic%d, tdim[%d], vec2(%d.0, %d.0)).abg * 255.0;\n",
                         i, icoord, imap, 1 << sS, 1 << sT, i, imap, i, imap, kIWrap[imode & 3], kIWrap[(imode >> 2) & 3]);
            else
            snprintf(b, sizeof b,
                     "  vec2 ic%d = floor(floor(gl_TexCoord[%d].st * tdim[%d] * 128.0) / vec2(%d.0, %d.0));\n"
                     "  vec3 ind%d = floor(sampleGX(tex[%d], ic%d, tdim[%d], vec2(%d.0, %d.0), %d.0).abg * 255.0 + 0.5);\n",
                     i, icoord, imap, 1 << sS, 1 << sT, i, imap, i, imap, kIWrap[imode & 3], kIWrap[(imode >> 2) & 3],
                     (int)((imode >> 4) & 1));
        } else {
            snprintf(b, sizeof b, "  vec3 ind%d = vec3(0.0);\n", i);
        }
        s += b;
    }
    for (int st = 0; st < nStages; st++) {
        u32 ord = g_gx.bp[0x28 + st / 2] >> ((st & 1) * 12);
        int map = ord & 7, coord = (ord >> 3) & 7, en = (ord >> 6) & 1, chan = (ord >> 7) & 7;
        u32 cenv = g_gx.bp[0xC0 + st * 2], aenv = g_gx.bp[0xC1 + st * 2];
        u32 ksel = g_gx.bp[0xF6 + st / 2] >> ((st & 1) * 10);
        int kcs = (ksel >> 4) & 31, kas = (ksel >> 9) & 31;
        int rswap = aenv & 3, tswap = (aenv >> 2) & 3;
        snprintf(b, sizeof b, "  // stage %d: map %d coord %d en %d chan %d cenv %06x aenv %06x\n", st, map, coord, en, chan,
                 cenv, aenv);
        s += b;
        // Indirect texturing for this stage (BP 0x10 + stage): coordinates in 1/128 texel units, as the hardware.
        u32 ind = g_gx.bp[0x10 + st];
        int bt = ind & 3, ifmt = (ind >> 2) & 3, ibias = (ind >> 4) & 7, mid = (ind >> 9) & 15;
        int sw = (ind >> 13) & 7, tw = (ind >> 16) & 7, addprev = (ind >> 20) & 1;
        bool indOn = nInd > 0 && (mid || sw || tw || addprev);
        const bool fineSt = indOn && mid && bt < nInd && fine[bt];
        if (indOn) {
            static const int kWrap[8] = {0, 256, 128, 64, 32, 16, 0, 0};
            snprintf(b, sizeof b, fineSt ? "  tc = gl_TexCoord[%d].st * tdim[%d] * 128.0;\n"
                                         : "  tc = floor(gl_TexCoord[%d].st * tdim[%d] * 128.0);\n", coord, map);
            s += b;
            if (sw) s += sw == 6 ? "  tc.x = 0.0;\n" : "  tc.x = mod(tc.x, " + std::to_string(kWrap[sw] * 128) + ".0);\n";
            if (tw) s += tw == 6 ? "  tc.y = 0.0;\n" : "  tc.y = mod(tc.y, " + std::to_string(kWrap[tw] * 128) + ".0);\n";
            if (mid && bt < nInd) {
                static const int kBits[4] = {256, 32, 16, 8};
                if (fineSt) snprintf(b, sizeof b, "  ic = ind%d;\n", bt);
                else snprintf(b, sizeof b, "  ic = mod(ind%d, %d.0);\n", bt, kBits[ifmt]);
                s += b;
                const char* comp = "xyz";
                for (int k = 0; k < 3; k++)
                    if ((ibias >> k) & 1) s += std::string("  ic.") + comp[k] + (ifmt == 0 ? " -= 128.0;\n" : " += 1.0;\n");
                int m = (mid & 3) - 1;
                if (m >= 0) {
                    if (fineSt) {
                        snprintf(b, sizeof b, "  itr = vec2(dot(imtx[%d], ic), dot(imtx[%d], ic)) / 8.0 * exp2(-ishift[%d]);\n",
                                 2 * m, 2 * m + 1, m);
                    } else if (mid < 4) {
                        snprintf(b, sizeof b, "  itr = floor(vec2(dot(imtx[%d], ic), dot(imtx[%d], ic)) / 8.0);\n", 2 * m, 2 * m + 1);
                    } else {  // dynamic S/T matrices: the coordinate times one indirect component
                        snprintf(b, sizeof b, "  itr = floor(tc * ic.%c / 256.0);\n", mid < 8 ? 'x' : 'y');
                    }
                    s += b;
                    if (!fineSt)
                    snprintf(b, sizeof b, "  itr = ishift[%d] >= 0.0 ? floor(itr / exp2(ishift[%d])) : itr * exp2(-ishift[%d]);\n", m,
                             m, m);
                    if (!fineSt) s += b;
                    s += "  tc += itr;\n";
                }
            }
            if (addprev) s += "  tc += prevtc;\n";
            s += "  prevtc = tc;\n";
        } else {
            s += "  prevtc = vec2(0.0);\n";
        }
        if (en && texOk[map]) {
            if (fineSt && ((g_gx.bp[(map < 4 ? 0x80 : 0xA0) + (map & 3)] >> 4) & 1)) {
                u32 mode0 = g_gx.bp[(map < 4 ? 0x80 : 0xA0) + (map & 3)];
                static const int kWrapMode[4] = {0, 1, 2, 1};
                snprintf(b, sizeof b, "  tx = sampleFine(tex[%d], tc, tdim[%d], vec2(%d.0, %d.0))%s;\n", map, map,
                         kWrapMode[mode0 & 3], kWrapMode[(mode0 >> 2) & 3], Swizzle(tswap).c_str());
            } else if (indOn)
            {
                u32 mode0 = g_gx.bp[(map < 4 ? 0x80 : 0xA0) + (map & 3)];
                static const int kWrapMode[4] = {0, 1, 2, 1};
                snprintf(b, sizeof b, "  tx = sampleGX(tex[%d], tc, tdim[%d], vec2(%d.0, %d.0), %d.0)%s;\n", map, map,
                         kWrapMode[mode0 & 3], kWrapMode[(mode0 >> 2) & 3], (int)((mode0 >> 4) & 1), Swizzle(tswap).c_str());
            }
            else
                snprintf(b, sizeof b, "  tx = texture2D(tex[%d], gl_TexCoord[%d].st)%s;\n", map, coord, Swizzle(tswap).c_str());
            s += b;
        } else {
            s += "  tx = vec4(0.0);\n";
        }
        if (const char* dbg = NC_ENV("NICECRASH_TEVDBG"))  // debugging: show this stage's texture sample (and coords)
            if (atoi(dbg + (*dbg >= 'a')) == st && nStages > 3) {
                // c<stage>: final texel coordinate (X low in r, X high in g, Y mod 256 in b); b<stage>: the same
                // before the indirect offset; i<stage>: the biased indirect values + 128; else: sample + coords.
                if (*dbg == 'c' || *dbg == 'b')
                    s += std::string("  { vec2 t = floor((prevtc") + (*dbg == 'b' ? " - itr" : "") +
                         ") / 128.0); gl_FragColor = vec4(mod(t.x, 256.0) / 255.0, floor(t.x / 256.0) / 255.0, "
                         "mod(t.y, 256.0) / 255.0, 1.0); return; }\n";
                else if (*dbg == 'i')
                    s += "  gl_FragColor = vec4((ic + 128.0) / 255.0, 1.0); return;\n";
                else
                    s += "  gl_FragColor = vec4(tx.r, fract(prevtc / 128.0 / 64.0), 1.0); return;\n";
            }
        if (chan == 0) s += "  ras = gl_Color" + Swizzle(rswap) + ";\n";
        else if (chan == 1) s += "  ras = col1" + Swizzle(rswap) + ";\n";
        else s += "  ras = vec4(0.0);\n";
        s += "  kc = " + KColor(kcs) + "; ka = " + KAlpha(kas) + ";\n";
        // Colour combiner.
        int cd = cenv & 15, cc = (cenv >> 4) & 15, cb = (cenv >> 8) & 15, ca = (cenv >> 12) & 15;
        int cbias = (cenv >> 16) & 3, cop = (cenv >> 18) & 1, cclamp = (cenv >> 19) & 1, cscale = (cenv >> 20) & 3;
        int cdest = (cenv >> 22) & 3;
        s += std::string("  ca = clamp(") + kCIn[ca] + ", 0.0, 1.0); cb = clamp(" + kCIn[cb] + ", 0.0, 1.0); cc = clamp(" +
             kCIn[cc] + ", 0.0, 1.0); cd = " + kCIn[cd] + ";\n";
        // Alpha combiner.
        int ad = (aenv >> 4) & 7, ac = (aenv >> 7) & 7, ab = (aenv >> 10) & 7, aa = (aenv >> 13) & 7;
        int abias = (aenv >> 16) & 3, aop = (aenv >> 18) & 1, aclamp = (aenv >> 19) & 1, ascale = (aenv >> 20) & 3;
        int adest = (aenv >> 22) & 3;
        s += std::string("  aa = clamp(") + kAIn[aa] + ", 0.0, 1.0); ab = clamp(" + kAIn[ab] + ", 0.0, 1.0); ac = clamp(" +
             kAIn[ac] + ", 0.0, 1.0); ad = " + kAIn[ad] + ";\n";
        std::string cres, ares;
        if (cbias != 3) {
            cres = std::string("(cd ") + (cop ? "-" : "+") + " mix(ca, cb, cc)" + kBias[cbias] + ") * " + kScale[cscale];
        } else {
            int mode = cscale << 1 | cop;
            if (mode >= 6) {
                cres = mode == 6 ? "cd + cc * vec3(greaterThan(q8(ca), q8(cb)))" : "cd + cc * vec3(equal(q8(ca), q8(cb)))";
            } else {
                std::string pa = Packed("ca", mode), pb = Packed("cb", mode);
                cres = "cd + cc * ((" + pa + (mode & 1 ? " == " : " > ") + pb + ") ? 1.0 : 0.0)";
            }
        }
        if (abias != 3) {
            ares = std::string("(ad ") + (aop ? "-" : "+") + " mix(aa, ab, ac)" + kBias[abias] + ") * " + kScale[ascale];
        } else {
            int mode = ascale << 1 | aop;
            if (mode >= 6) {
                ares = std::string("ad + ac * ((q8(aa)") + (mode == 6 ? " > " : " == ") + "q8(ab)) ? 1.0 : 0.0)";
            } else {  // packed compares take the colour inputs of the stage
                std::string pa = Packed("ca", mode), pb = Packed("cb", mode);
                ares = "ad + ac * ((" + pa + (mode & 1 ? " == " : " > ") + pb + ") ? 1.0 : 0.0)";
            }
        }
        s += std::string("  ") + kReg[cdest] + ".rgb = " +
             (cclamp ? "clamp(" + cres + ", 0.0, 1.0)" : "clamp(" + cres + ", -4.0, 4.0)") + ";\n";
        s += std::string("  ") + kReg[adest] + ".a = " +
             (aclamp ? "clamp(" + ares + ", 0.0, 1.0)" : "clamp(" + ares + ", -4.0, 4.0)") + ";\n";
        lastC = cdest;
        lastA = adest;
    }
    s += std::string("  vec4 outc = clamp(vec4(") + kReg[lastC] + ".rgb, " + kReg[lastA] + ".a), 0.0, 1.0);\n";
    // Alpha compare (BP 0xF3): two comparisons combined by a logic op; refs are 8-bit.
    u32 acmp = EffAcmp();
    int comp0 = (acmp >> 16) & 7, comp1 = (acmp >> 19) & 7, logic = (acmp >> 22) & 3;
    // Each compare is its pair's first function (AlphaKey), inverted by aref.z / aref.w.
    static const char* kCmp[4] = {"false", "(a8 < aref.x)", "(a8 == aref.x)", "(a8 <= aref.x)"};
    if (!(comp0 == 7 && comp1 == 7 && logic == 0)) {
        auto base = [](int c) { return c < 4 ? c : 7 - c; };
        std::string c0 = std::string("(") + kCmp[base(comp0)] + " != (aref.z > 0.5))";
        std::string c1 = std::string("(") + kCmp[base(comp1)] + " != (aref.w > 0.5))";
        for (size_t i; (i = c1.find("aref.x")) != std::string::npos;) c1.replace(i, 6, "aref.y");
        static const char* kLogic[4] = {" && ", " || ", " != ", " == "};
        s += "  float a8 = q8(outc.a);\n";
        s += std::string("  if (!(") + c0 + kLogic[logic] + c1 + ")) discard;\n";
    }
    // Fog (BP 0xEE-0xF2, GXSetFog): from the 24-bit depth; fog[0] = A, B magnitude, 2^B shift, C; fog[1] = colour.
    if (u32 f1 = FogKey()) {
        s += (f1 & 1) ? "  float fz = fog[0].x * gl_FragCoord.z - fog[0].w;\n"
                      : "  float fz = fog[0].x * 16777216.0 / max(fog[0].y - floor(gl_FragCoord.z * 16777215.0 / fog[0].z), 1.0) - fog[0].w;\n";
        s += "  fz = clamp(fz, 0.0, 1.0);\n";
        static const char* kFog[4] = {"1.0 - exp2(-8.0 * fz)", "1.0 - exp2(-8.0 * fz * fz)", "exp2(-8.0 * (1.0 - fz))",
                                      "exp2(-8.0 * (1.0 - fz) * (1.0 - fz))"};
        if ((f1 >> 1) >= 4) s += std::string("  fz = ") + kFog[(f1 >> 1) - 4] + ";\n";
        s += "  outc.rgb = mix(outc.rgb, fog[1].rgb, fz);\n";
    }
    s += "  gl_FragColor = outc;\n}\n";
    // The samplers on Intel graphics: one named uniform per map the program samples (tmap5, tmap6, tmap7), in place of
    // the array of eight the text above is written with. With the array all eight units belong to the program, sampled
    // or not. Intel's Iris Xe driver (Windows, 32.0.101.7095) then read black from map 7 in the one program that samples
    // maps 5 to 7 and none below, the truck paint without a decal map. Map 7's red is that paint's alpha: the
    // Firefly's shell (alpha compare on) was not drawn, and seven other trucks' bodies (Summit, Razor, Mongoose,
    // Dominator, Blaster, Wolverine, Monster Truck) were drawn black. Other makers' drivers keep the array, and so
    // the programs they have saved.
    // NICECRASH_TEXARRAY=1: the array everywhere, =0: the names everywhere (testing).
    static const bool named = [] {
        const char* e = NC_ENV("NICECRASH_TEXARRAY");
        if (e && (*e == '0' || *e == '1')) return *e == '0';
        const char* ren = (const char*)glGetString(GL_RENDERER);
        return ren && strstr(ren, "Intel");
    }();
    if (named) {
        std::string decls;
        for (int m = 0; m < 8; m++) {
            const std::string elem = "tex[" + std::to_string(m) + "]", name = "tmap" + std::to_string(m);
            size_t at = s.find(elem);
            if (at == std::string::npos) continue;
            for (; at != std::string::npos; at = s.find(elem, at)) s.replace(at, elem.size(), name);
            decls += "uniform sampler2D " + name + ";\n";
        }
        // The array's declaration is the second line of every program: this function starts each text with it
        // and has this one way out, so the find below always finds it.
        const std::string decl = "uniform sampler2D tex[8];\n";
        s.replace(s.find(decl), decl.size(), decls);
    }
    return s;
}

GLuint Compile(GLenum type, const std::string& src) {
    GLuint sh = p_glCreateShader(type);
    const GLchar_* p = src.c_str();
    p_glShaderSource(sh, 1, &p, nullptr);
    p_glCompileShader(sh);
    GLint ok = 0;
    p_glGetShaderiv(sh, GL_COMPILE_STATUS_, &ok);
    if (!ok) {
        char log[2048];
        p_glGetShaderInfoLog(sh, sizeof log, nullptr, log);
        fprintf(stderr, "[tev] shader compile failed:\n%s\n%s\n", log, src.c_str());
        return 0;
    }
    return sh;
}

GLuint g_vs;
Prog* g_cur;
Prog* g_bound;  // the program in use in GL, when it is one of ours

float S11(u32 v) {  // 11-bit signed TEV register component -> float (255 = 1.0)
    int x = (int)(v & 0x7FF);
    if (x & 0x400) x -= 0x800;
    return x / 255.0f;
}

// GPU transform and lighting (sdk/gxvertex.inc, gpu namespace): the vertex program for G texture generators. Its
// arithmetic is EmuGpu's, line for line. Uniform blocks: Pal (the batch's matrix palette), Set (the XF setup).
int g_palN;          // palette vec4s (0 = the GPU path is unavailable)
bool g_wantGpu;      // gxt_begin: link/bind the GPU variant
GLuint g_uvs[9];
std::string UberVS(int G) {
    char b[160];
    std::string s =
        "#version 120\n"
        "#extension GL_ARB_uniform_buffer_object : require\n";
    snprintf(b, sizeof b, "layout(std140) uniform Pal { vec4 pal[%d]; };\n", g_palN);
    s += b;
    s += "layout(std140) uniform Set { vec4 su[98]; };\n"
         "attribute vec3 apos;\nattribute vec3 anrm;\nattribute vec4 ac0;\nattribute vec4 ac1;\nattribute float amb;\n";
    for (int i = 0; i < G; i++) {
        snprintf(b, sizeof b, "attribute vec2 atc%d;\n", i);
        s += b;
    }
    s += "varying vec4 col1;\n"
         "vec4 Chan(int c, vec4 vc, vec3 eye, vec3 en) {\n"
         "  vec4 res;\n"
         "  for (int part = 0; part < 2; part++) {\n"
         "    int p = c * 2 + part;\n"
         "    vec4 cfg = su[5 + p], cfg2 = su[9 + p];\n"
         "    vec4 mat = cfg.x > 0.5 ? vc : su[21 + c];\n"
         "    vec4 r = mat;\n"
         "    if (cfg.y > 0.5) {\n"
         "      vec4 lacc = cfg.z > 0.5 ? vc : su[23 + c];\n"
         "      for (int i = 0; i < 8; i++) {\n"
         "        vec4 m = su[13 + p * 2 + i / 4];\n"
         "        int j = i - (i / 4) * 4;\n"
         "        float on = j == 0 ? m.x : j == 1 ? m.y : j == 2 ? m.z : m.w;\n"
         "        if (on < 0.5) continue;\n"
         "        vec3 ld = su[49 + i].xyz - eye;\n"
         "        float dist2 = dot(ld, ld), dist = sqrt(dist2);\n"
         "        if (dist > 0.0) ld /= dist;\n"
         "        float attn = 1.0;\n"
         "        if (cfg2.x > 0.5) {\n"
         "          vec3 cosA = su[33 + i].xyz, dk = su[41 + i].xyz, dir = su[57 + i].xyz;\n"
         "          float a, den;\n"
         "          if (cfg2.x < 1.5) {\n"
         "            a = max(dot(ld, dir), 0.0);\n"
         "            den = dk.x + dk.y * dist + dk.z * dist2;\n"
         "          } else {\n"
         "            a = dot(en, ld) >= 0.0 ? dot(en, dir) : 0.0;\n"
         "            a = max(a, 0.0);\n"
         "            den = dk.x + dk.y * a + dk.z * a * a;\n"
         "          }\n"
         "          float num = cosA.x + cosA.y * a + cosA.z * a * a;\n"
         "          attn = max(num, 0.0) / (den != 0.0 ? den : 1e-6);\n"
         "        }\n"
         "        float dif = 1.0;\n"
         "        if (cfg.w > 0.5) {\n"
         "          dif = dot(ld, en);\n"
         "          if (cfg.w > 1.5 && cfg.w < 2.5) dif = max(dif, 0.0);\n"
         "        }\n"
         "        lacc += attn * dif * su[25 + i];\n"
         "      }\n"
         "      r = mat * clamp(lacc, 0.0, 1.0);\n"
         "    }\n"
         "    if (part == 0) res.rgb = r.rgb; else res.a = r.a;\n"
         "  }\n"
         "  if (su[9 + c * 2].y < 0.5) res = vec4(1.0);\n"
         "  return res;\n"
         "}\n"
         "void main() {\n"
         "  int b = int(amb + 0.5);\n"
         "  vec4 P = vec4(apos, 1.0);\n"
         "  vec3 eye = vec3(dot(pal[b], P), dot(pal[b + 1], P), dot(pal[b + 2], P));\n"
         "  vec4 cl = su[0] * vec4(eye, 0.0) + su[1] * eye.z + su[2];\n"
         "  gl_Position = gl_ModelViewProjectionMatrix * (su[3] * cl.w + cl * su[4]);\n"
         "  vec3 en = vec3(0.0, 0.0, 1.0);\n"
         "  if (su[97].y > 0.5) {\n"
         "    en = vec3(dot(pal[b + 3].xyz, anrm), dot(pal[b + 4].xyz, anrm), dot(pal[b + 5].xyz, anrm));\n"
         "    float l = length(en);\n"
         "    if (l > 0.0) en /= l;\n"
         "  }\n"
         "  gl_FrontColor = Chan(0, ac0, eye, en);\n"
         "  col1 = Chan(1, ac1, eye, en);\n";
    for (int i = 0; i < 8; i++) {
        if (i >= G) {
            snprintf(b, sizeof b, "  gl_TexCoord[%d] = vec4(0.0, 0.0, 0.0, 1.0);\n", i);
            s += b;
            continue;
        }
        char t[2048];
        snprintf(t, sizeof t,
                 "  {\n"
                 "    vec4 g = su[%d];\n"
                 "    vec4 inp = g.x < 0.5 ? P : g.x < 1.5 ? vec4(anrm, 1.0) : vec4(atc%d, 1.0, 1.0);\n"
                 "    int t = b + %d;\n"
                 "    vec3 q = vec3(dot(pal[t], inp), dot(pal[t + 1], inp), dot(pal[t + 2], inp));\n"
                 "    if (g.y < 0.5) q.z = 1.0;\n"
                 "    if (g.w > 0.5) {\n"
                 "      if (g.z > 0.5) { float l = length(q); if (l > 0.0) q /= l; }\n"
                 "      vec4 q4 = vec4(q, 1.0);\n"
                 "      q = vec3(dot(su[%d], q4), dot(su[%d], q4), dot(su[%d], q4));\n"
                 "    }\n"
                 "    if (g.y > 0.5 && q.z != 0.0) q.xy /= q.z;\n"
                 "    gl_TexCoord[%d] = vec4(q.xy, 0.0, 1.0);\n"
                 "  }\n",
                 65 + i, i, 6 + 3 * i, 73 + 3 * i, 74 + 3 * i, 75 + 3 * i, i);
        s += t;
    }
    s += "}\n";
    return s;
}
typedef GLuint(APIENTRY* GetUBI_t)(GLuint, const GLchar_*);
typedef void(APIENTRY* UBB_t)(GLuint, GLuint, GLuint);
GetUBI_t s_getUBI;
UBB_t s_ubb;
// ---- Linked programs kept on disk ----
// The first draw with a new TEV combination compiles and links its program. A driver takes 15-300 ms for one, and a
// screen change needs dozens: the long frames when a menu screen or a course first shows. Some drivers keep their own
// cache between runs; Intel's (UHD 620, Windows) links everything again in every run. A linked program is therefore
// saved (glGetProgramBinary) and loaded the next time (glProgramBinary, about a millisecond), in this run or a later
// one.
// * Where: <the port's own folder>\shadercache\<driver>\<program>.bin. The port's folder is portcfg::Dir(), where the
//   save and settings are: %LOCALAPPDATA%\NiceCrash, or userdata in a portable install. Never beside the exe.
// * <driver> is a hash of the driver's vendor, renderer and version texts, its count of binary formats, and whether
//   this is the 32-bit or the 64-bit game: another card, a driver update or the other game gets a folder of its own
//   and never sees these files. <program> is a hash of both program texts and the attribute layout; a second hash of
//   the same sits inside the file and is compared.
// * A file the driver refuses (the link status says so) is deleted, compiled again and written anew.
// * At most four driver folders are kept; the ones written to longest ago go (only our own *.bin files in them).
// * In the folder in use, a program no run has used for 30 days goes (at the start of the run, once). "Used" is the
//   file's write time: a saved file has its time, and a file loaded from disk gets today's (at most once a day). A file
//   another run has open cannot be deleted (Windows and Wine refuse), and one this run loads is needed again at once, so
//   nothing in use is lost; at worst a program is linked once more.
// * Nothing is cached when the driver offers no binary format, or the folder cannot be made.
// NICECRASH_SHADERCACHE=0 turns it off, =<folder> uses that folder in place of shadercache (testing).
#define GL_PROGRAM_BINARY_LENGTH_ 0x8741
#define GL_NUM_PROGRAM_BINARY_FORMATS_ 0x87FE
#define GL_PROGRAM_BINARY_RETRIEVABLE_HINT_ 0x8257
typedef void(APIENTRY* GetProgBin_t)(GLuint, GLsizei, GLsizei*, GLenum*, void*);
typedef void(APIENTRY* ProgBin_t)(GLuint, GLenum, const void*, GLsizei);
typedef void(APIENTRY* ProgParam_t)(GLuint, GLenum, GLint);
GetProgBin_t s_getProgBin;
ProgBin_t s_progBin;
ProgParam_t s_progParam;
void(APIENTRY* s_delProg)(GLuint);
std::string g_cacheDir;  // with a trailing backslash; empty = no cache
u64 g_cacheSalt;
unsigned g_cacheHits, g_cacheSaves;

u64 Fnv(const void* p, size_t n, u64 h) {
    const unsigned char* b = (const unsigned char*)p;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 1099511628211ull;
    return h;
}
bool CacheName(const char* n, size_t hex, const char* tail) {  // <hex digits><tail>
    size_t i = 0;
    for (; i < hex; i++)
        if (!((n[i] >= '0' && n[i] <= '9') || (n[i] >= 'a' && n[i] <= 'f'))) return false;
    return !strncmp(n + i, tail, strlen(tail));
}
// Keeps the four driver folders written to last (and `mine`); of the others, our files go and then the folder.
void CachePrune(const std::string& root, const char* mine) {
    struct Dir {
        std::string name;
        ULONGLONG when;
    };
    std::vector<Dir> dirs;
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA((root + "\\*").c_str(), &fd);
    if (f == INVALID_HANDLE_VALUE) return;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && CacheName(fd.cFileName, 16, "") && !fd.cFileName[16] && strcmp(fd.cFileName, mine))
            dirs.push_back({fd.cFileName, (ULONGLONG)fd.ftLastWriteTime.dwHighDateTime << 32 | fd.ftLastWriteTime.dwLowDateTime});
    } while (FindNextFileA(f, &fd));
    FindClose(f);
    std::sort(dirs.begin(), dirs.end(), [](const Dir& a, const Dir& b) { return a.when > b.when; });
    for (size_t i = 3; i < dirs.size(); i++) {
        const std::string d = root + "\\" + dirs[i].name;
        f = FindFirstFileA((d + "\\*.bin*").c_str(), &fd);
        if (f != INVALID_HANDLE_VALUE) {
            do {
                if (CacheName(fd.cFileName, 16, ".bin")) DeleteFileA((d + "\\" + fd.cFileName).c_str());
            } while (FindNextFileA(f, &fd));
            FindClose(f);
        }
        RemoveDirectoryA(d.c_str());  // fails, harmlessly, when something else is in it
    }
}
const ULONGLONG kCacheDay = 864000000000ull;  // a day in FILETIME's 100 ns
const ULONGLONG kCacheKeepDays = 30;
ULONGLONG FileTime64(const FILETIME& t) { return (ULONGLONG)t.dwHighDateTime << 32 | t.dwLowDateTime; }
ULONGLONG CacheNow() {
    FILETIME t;
    GetSystemTimeAsFileTime(&t);
    return FileTime64(t);
}
// Goes through the folder in use once per run (CacheOn): deletes a <16 hex digits>.bin whose time is over 30 days old.
// A time in the future (a clock that was set back) is not old. Only our own names go (not a *.bin.<pid> being written).
void CacheExpire(const std::string& dir) {
    const ULONGLONG now = CacheNow();
    unsigned gone = 0;
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA((dir + "\\*.bin").c_str(), &fd);
    if (f == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (!CacheName(fd.cFileName, 16, ".bin") || fd.cFileName[20]) continue;
        const ULONGLONG t = FileTime64(fd.ftLastWriteTime);
        if (now > t && now - t > kCacheKeepDays * kCacheDay && DeleteFileA((dir + "\\" + fd.cFileName).c_str())) gone++;
    } while (FindNextFileA(f, &fd));
    FindClose(f);
    if (gone) fprintf(stderr, "[tev] %u saved programs not used for %d days were deleted\n", gone, (int)kCacheKeepDays);
}
// A program loaded from disk counts as used today. Its file's time is moved up unless it is under a day old, so a run
// writes at most once a day per file: CacheExpire's 30 days count from the last run that needed the file.
void CacheTouch(const std::string& path) {
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExA(path.c_str(), GetFileExInfoStandard, &a)) return;
    const ULONGLONG now = CacheNow(), t = FileTime64(a.ftLastWriteTime);
    if (now <= t || now - t < kCacheDay) return;
    HANDLE h = CreateFileA(path.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    SetFileTime(h, nullptr, nullptr, &ft);
    CloseHandle(h);
}
bool CacheOn() {
    static int on = -1;
    if (on >= 0) return on;
    on = 0;
    const char* e = NC_ENV("NICECRASH_SHADERCACHE");
    if (e && !strcmp(e, "0")) return false;
    s_getProgBin = (GetProgBin_t)(void*)wglGetProcAddress("glGetProgramBinary");
    s_progBin = (ProgBin_t)(void*)wglGetProcAddress("glProgramBinary");
    s_progParam = (ProgParam_t)(void*)wglGetProcAddress("glProgramParameteri");
    s_delProg = (void(APIENTRY*)(GLuint))(void*)wglGetProcAddress("glDeleteProgram");
    if (!s_getProgBin || !s_progBin || !s_progParam) return false;
    GLint formats = 0;
    glGetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS_, &formats);
    if (formats <= 0) return false;
    u64 h = 1469598103934665603ull;
    for (GLenum what : {(GLenum)GL_VENDOR, (GLenum)GL_RENDERER, (GLenum)GL_VERSION}) {
        const char* t = (const char*)glGetString(what);
        if (t) h = Fnv(t, strlen(t) + 1, h);
    }
    h = Fnv(&formats, sizeof formats, h);
    const u32 ptr = sizeof(void*);  // the 32-bit and the 64-bit game load different builds of the driver
    g_cacheSalt = Fnv(&ptr, sizeof ptr, h);
    const std::string root = e && *e ? std::string(e) : portcfg::Dir() + "\\shadercache";
    char sub[24];
    snprintf(sub, sizeof sub, "%016llx", (unsigned long long)g_cacheSalt);
    const std::string dir = root + "\\" + sub;
    CreateDirectoryA(root.c_str(), nullptr);
    CreateDirectoryA(dir.c_str(), nullptr);
    const DWORD attr = GetFileAttributesA(dir.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) return false;
    g_cacheDir = dir + "\\";
    CachePrune(root, sub);
    CacheExpire(dir);
    fprintf(stderr, "[tev] linked programs are kept on disk (%d driver format%s)\n", (int)formats, formats == 1 ? "" : "s");
    return on = 1;
}
struct CacheHead {
    u32 magic, format, size;
    u64 check;  // a second hash of the same sources: a file found by name is still the right one
};
const u32 kCacheMagic = 0x3153434E;  // 'NCS1'
void CacheKey(const std::string& vsrc, const std::string& fsrc, bool gpu, int G, u64* name, u64* check) {
    u64 h[2] = {g_cacheSalt, g_cacheSalt ^ 0x9E3779B97F4A7C15ull};
    const u32 kind = gpu ? 0x100 | (u32)G : 0;  // the plain vertex program is the same for every count
    for (u64& x : h) {
        x = Fnv(&kind, sizeof kind, x);
        x = Fnv(vsrc.c_str(), vsrc.size() + 1, x);
        x = Fnv(fsrc.c_str(), fsrc.size() + 1, x);
    }
    *name = h[0], *check = h[1];
}
std::string CacheFile(u64 name) {
    char b[32];
    snprintf(b, sizeof b, "%016llx.bin", (unsigned long long)name);
    return g_cacheDir + b;
}
// The saved program for these sources, linked; 0 when there is none (or the driver no longer takes it).
GLuint CacheLoad(const std::string& vsrc, const std::string& fsrc, bool gpu, int G) {
    if (!CacheOn()) return 0;
    u64 name, check;
    CacheKey(vsrc, fsrc, gpu, G, &name, &check);
    FILE* f = fopen(CacheFile(name).c_str(), "rb");
    if (!f) return 0;
    CacheHead hd{};
    std::string body;
    bool ok = fread(&hd, sizeof hd, 1, f) == 1 && hd.magic == kCacheMagic && hd.check == check && hd.size > 0 && hd.size < (64u << 20);
    if (ok) {
        body.resize(hd.size);
        ok = fread(&body[0], 1, hd.size, f) == hd.size;
    }
    fclose(f);
    if (!ok) return 0;
    GLuint id = p_glCreateProgram();
    s_progBin(id, hd.format, body.data(), (GLsizei)hd.size);
    GLint linked = 0;
    p_glGetProgramiv(id, GL_LINK_STATUS_, &linked);
    if (!linked) {
        if (s_delProg) s_delProg(id);
        DeleteFileA(CacheFile(name).c_str());
        return 0;
    }
    g_cacheHits++;
    CacheTouch(CacheFile(name));
    return id;
}
void CacheSave(GLuint id, const std::string& vsrc, const std::string& fsrc, bool gpu, int G) {
    if (!CacheOn()) return;
    GLint len = 0;
    p_glGetProgramiv(id, GL_PROGRAM_BINARY_LENGTH_, &len);
    if (len <= 0 || len > (64 << 20)) return;
    std::string body((size_t)len, '\0');
    GLsizei got = 0;
    GLenum format = 0;
    s_getProgBin(id, len, &got, &format, &body[0]);
    if (got <= 0) return;
    u64 name, check;
    CacheKey(vsrc, fsrc, gpu, G, &name, &check);
    CacheHead hd{kCacheMagic, (u32)format, (u32)got, check};
    // Written under another name first: a second game running at the same time never reads half a file.
    const std::string path = CacheFile(name), tmp = path + "." + std::to_string(GetCurrentProcessId());
    FILE* f = fopen(tmp.c_str(), "wb");
    if (!f) return;
    const bool ok = fwrite(&hd, sizeof hd, 1, f) == 1 && fwrite(body.data(), 1, (size_t)got, f) == (size_t)got;
    fclose(f);
    if (ok && MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) g_cacheSaves++;
    else DeleteFileA(tmp.c_str());
}

// Links fs with the vertex program of the kind wanted; 0 when it fails.
GLuint LinkProg(GLuint fs, bool gpu, int G) {
    GLuint vs = g_vs;
    if (gpu) {
        if (!g_uvs[G]) g_uvs[G] = Compile(GL_VERTEX_SHADER_, UberVS(G));
        vs = g_uvs[G];
    }
    if (!vs || !fs) return 0;
    GLuint id = p_glCreateProgram();
    p_glAttachShader(id, vs);
    p_glAttachShader(id, fs);
    if (gpu) {
        static const char* names[5] = {"apos", "anrm", "ac0", "ac1", "amb"};
        for (int i = 0; i < 5; i++) p_glBindAttribLocation(id, i, names[i]);
        for (int i = 0; i < G; i++) {
            char n[8];
            snprintf(n, sizeof n, "atc%d", i);
            p_glBindAttribLocation(id, 5 + i, n);
        }
    } else {
        p_glBindAttribLocation(id, 6, "col1in");
    }
    if (CacheOn()) s_progParam(id, GL_PROGRAM_BINARY_RETRIEVABLE_HINT_, 1);
    p_glLinkProgram(id);
    GLint ok = 0;
    p_glGetProgramiv(id, GL_LINK_STATUS_, &ok);
    if (!ok) {
        char log[2048];
        p_glGetProgramInfoLog(id, sizeof log, nullptr, log);
        fprintf(stderr, "[tev] link failed%s: %s\n", gpu ? " (GPU vertex program)" : "", log);
        return 0;
    }
    if (gpu) {
        s_ubb(id, s_getUBI(id, "Pal"), 0);
        s_ubb(id, s_getUBI(id, "Set"), 1);
    }
    return id;
}

}  // namespace

u32 sdk_vi_retrace_count();
bool gxr_gpu_tl();  // sdk/gxrender.cpp
namespace {
// The program for this fragment text and vertex kind: one already made for the same text (`shared`), one saved on
// disk (`fromDisk`), or compiled and linked now (and saved). Keys with the same text share it.
std::unordered_map<std::string, Prog*> g_byText;
Prog* ProgFor(const std::string& fsrc, bool gpu, int G, bool* shared, bool* fromDisk) {
    static std::string uvsSrc[9];  // the GPU vertex program's text by texture-coordinate count (for the cache's key)
    if (gpu && uvsSrc[G].empty() && CacheOn()) uvsSrc[G] = UberVS(G);
    static const bool share = !(NC_ENV("NICECRASH_SHADERSHARE") && *NC_ENV("NICECRASH_SHADERSHARE") == '0');
    const std::string textKey = (gpu ? std::string(1, (char)('0' + G)) : std::string("c")) + fsrc;
    auto same = share ? g_byText.find(textKey) : g_byText.end();
    *shared = same != g_byText.end();
    *fromDisk = false;
    if (*shared) return same->second;
    Prog pr{};
    pr.gpu = gpu;
    pr.id = CacheLoad(gpu ? uvsSrc[G] : std::string(kVS), fsrc, gpu, G);
    if (pr.id) {
        *fromDisk = true;
        if (gpu) {
            s_ubb(pr.id, s_getUBI(pr.id, "Pal"), 0);
            s_ubb(pr.id, s_getUBI(pr.id, "Set"), 1);
        }
    }
    GLuint fs = 0;
    if (!pr.id) {
        if (!g_vs) g_vs = Compile(GL_VERTEX_SHADER_, kVS);
        fs = g_vs ? Compile(GL_FRAGMENT_SHADER_, fsrc) : 0;
    }
    if (fs || pr.id) {
        if (!pr.id) {
            pr.id = LinkProg(fs, gpu, G);
            if (pr.id) CacheSave(pr.id, gpu ? uvsSrc[G] : std::string(kVS), fsrc, gpu, G);
        }
        if (!pr.id && gpu) {
            fprintf(stderr, "[gputl] the GPU vertex program failed: transform and lighting back on the CPU\n");
            g_palN = 0;
        }
        if (pr.id) {
            pr.reg = p_glGetUniformLocation(pr.id, "reg");
            pr.kon = p_glGetUniformLocation(pr.id, "kon");
            pr.aref = p_glGetUniformLocation(pr.id, "aref");
            pr.tex = p_glGetUniformLocation(pr.id, "tex");
            for (int m = 0; m < 8; m++) {
                const char name[6] = {'t', 'm', 'a', 'p', (char)('0' + m), 0};
                pr.tmap[m] = p_glGetUniformLocation(pr.id, name);
            }
            pr.tdim = p_glGetUniformLocation(pr.id, "tdim");
            pr.imtx = p_glGetUniformLocation(pr.id, "imtx");
            pr.ishift = p_glGetUniformLocation(pr.id, "ishift");
            pr.fog = p_glGetUniformLocation(pr.id, "fog");
        }
    }
    Prog* made = new Prog(pr);
    if (share) g_byText.emplace(textKey, made);
    return made;
}

// ---- HOME's programs, built ahead (0.6.1) ----
// The first HOME open of a run made about 40 programs and its close a dozen more: with no saved copies (a first run,
// a new driver) the links took 0.9-1.1 s at the open on the laptop's Intel driver (handoff/PORT_MENU_HITCHES.md). So
// the register fields each of HOME's programs was made from are kept in <port folder>\shadercache\home.txt, beside the
// driver folders (a driver update keeps it), and at the first course load of each run the render thread makes them
// again while the game loads behind its loading picture: linked once if the driver folder has no copy, or loaded
// from it (about a millisecond each). HOME's first open then finds all of them made. The list is learned on the
// player's own PC, so the very first open on a PC still links; no list is shipped. A HOME open before the first
// course of a run makes its programs itself, as before (from the driver folder when it has them).
// The moment matters on Intel: its driver recompiles a program at its first draw when the GL state differs from the
// state it was linked in. Made at the course load, HOME's draws recompile none of them; made at the run's first
// program 54 and in the course intro 48, about 5 ms each at the HOME open (laptop rounds 20 and 23).
// The fields are the BP registers the program text is built from (BuildFS), the texture maps in use and the vertex
// kind: nothing else goes into the text. Each line carries the hash of the text it made; a newer port that builds
// other texts from the same fields re-keys the line (and drops lines that now make the same text), so the file does
// not grow from version to version. NICECRASH_HOMEAHEAD=0: off (nothing kept, nothing built ahead).
volatile LONG g_homeShowing;  // the game shows the HOME menu (port_hbm_showing)
u32 g_homeUntil;              // ... and the retraces up to this one still count (the render thread is a frame behind)
const unsigned char kHomeRegs[] = {0x00, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B,
                                   0x1C, 0x1D, 0x1E, 0x1F, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x2B, 0x2C, 0x2D,
                                   0x2E, 0x2F, 0x80, 0x81, 0x82, 0x83, 0xA0, 0xA1, 0xA2, 0xA3, 0xC0, 0xC1, 0xC2,
                                   0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xCB, 0xCC, 0xCD, 0xCE, 0xCF,
                                   0xD0, 0xD1, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xDB, 0xDC,
                                   0xDD, 0xDE, 0xDF, 0xF1, 0xF3, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA, 0xFB, 0xFC, 0xFD};
const int kHomeN = (int)sizeof kHomeRegs;
const size_t kHomeMax = 512;  // lines kept at most (HOME makes about 60; the rest of a bad file is ignored)
bool HomeOn() {
    static const bool on = !(NC_ENV("NICECRASH_HOMEAHEAD") && *NC_ENV("NICECRASH_HOMEAHEAD") == '0');
    return on && CacheOn();  // (with no cache folder there is nowhere to keep the list)
}
// When the kept programs are made (NICECRASH_HOMEAHEAD_AT, testing): 'c'ourse = when a course starts loading (the
// default), 's'tart = the run's first program, 'r'ace = the first program drawn 240 retraces after a course started
// loading (the course intro). See above for why the course load.
char HomeAt() {
    static const char at = NC_ENV("NICECRASH_HOMEAHEAD_AT") ? NC_ENV("NICECRASH_HOMEAHEAD_AT")[0] : 'c';
    return at;
}
volatile u32 g_homeRaceAt;  // retrace from which gxt_begin makes them ('r'); 0 = not due
// NICECRASH_HOMEAHEAD=learn (testing): the list is kept, nothing is made ahead.
bool HomeLearnOnly() {
    static const bool on = NC_ENV("NICECRASH_HOMEAHEAD") && !strcmp(NC_ENV("NICECRASH_HOMEAHEAD"), "learn");
    return on;
}
bool HomeWindow() { return g_homeShowing || sdk_vi_retrace_count() < g_homeUntil; }
std::string HomeFile() { return g_cacheDir.substr(0, g_cacheDir.size() - 17) + "home.txt"; }  // shadercache\home.txt
u64 HomeHash(const std::string& fsrc, bool gpu, int G) {
    const std::string textKey = (gpu ? std::string(1, (char)('0' + G)) : std::string("c")) + fsrc;
    return Fnv(textKey.data(), textKey.size(), 1469598103934665603ull);
}
// The lines of the file (and those added this run), by the hash of their program text; the ones made this run.
std::unordered_map<u64, std::string> g_homeLines;
std::unordered_map<u64, bool> g_homeMade;
bool g_homeRead;
void HomeRead() {
    if (g_homeRead) return;
    g_homeRead = true;
    FILE* f = fopen(HomeFile().c_str(), "r");
    if (!f) return;
    char ln[2048];
    while (fgets(ln, sizeof ln, f) && g_homeLines.size() < kHomeMax) {
        unsigned long long h = 0;
        if (!strncmp(ln, "home1 ", 6) && sscanf(ln + 6, "%llx", &h) == 1) {
            std::string t = ln;
            while (!t.empty() && (t.back() == '\n' || t.back() == '\r')) t.pop_back();
            g_homeLines.emplace((u64)h, t);
        }
    }
    fclose(f);
}
// The whole list again (after re-keyed or dropped lines): written beside, then put in place.
void HomeWrite() {
    const std::string path = HomeFile(), tmp = path + ".new";
    FILE* f = fopen(tmp.c_str(), "w");
    if (!f) return;
    bool ok = true;
    for (auto& e : g_homeLines) ok = fprintf(f, "%s\n", e.second.c_str()) > 0 && ok;
    ok = fclose(f) == 0 && ok;
    if (!ok || !MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) DeleteFileA(tmp.c_str());
}
// A program HOME uses, drawn now (the current registers): keep its fields (once per text).
void HomeKeep(const std::string& fsrc, bool gpu, int G, const bool texOk[8]) {
    if (!HomeOn()) return;
    HomeRead();
    const u64 h = HomeHash(fsrc, gpu, G);
    g_homeMade[h] = true;
    if (g_homeLines.count(h) || g_homeLines.size() >= kHomeMax) return;
    unsigned tex = 0;
    for (int i = 0; i < 8; i++) tex |= texOk[i] ? 1u << i : 0;
    char b[32];
    snprintf(b, sizeof b, "home1 %016llx %c %02x", (unsigned long long)h, gpu ? 'g' : 'c', tex);
    std::string line = b;
    for (int i = 0; i < kHomeN; i++) {
        snprintf(b, sizeof b, " %x", g_gx.bp[kHomeRegs[i]]);
        line += b;
    }
    g_homeLines.emplace(h, line);
    if (FILE* f = fopen(HomeFile().c_str(), "a")) {
        fprintf(f, "%s\n", line.c_str());
        fclose(f);
    }
}
// Render thread: make the kept programs not made yet this run. `when` names the moment for the log line.
void HomeAhead(const char* when) {
    if (!Load() || !HomeOn() || HomeLearnOnly()) return;
    HomeRead();
    if (g_homeLines.empty()) return;
    LARGE_INTEGER t0, t1, fq;
    QueryPerformanceCounter(&t0);
    int made = 0, linked = 0, disk = 0, bad = 0, later = 0;
    bool rekey = false;
    u32 keep[kHomeN];
    for (int i = 0; i < kHomeN; i++) keep[i] = g_gx.bp[kHomeRegs[i]];
    std::unordered_map<u64, std::string> now;  // the lines by the text this port makes from them
    for (auto& e : g_homeLines) {
        if (g_homeMade.count(e.first)) {
            now.emplace(e.first, e.second);
            continue;
        }
        const char* p = e.second.c_str() + (e.second.size() > 6 + 16 ? 6 + 16 : 0);  // after "home1 " and the hash
        char kind = 0;
        unsigned tex = 0;
        int used = 0;
        bool ok = e.second.size() > 6 + 16 + 4 &&
                  sscanf(p, " %c %x%n", &kind, &tex, &used) == 2 && (kind == 'g' || kind == 'c');
        u32 v[kHomeN];
        for (int i = 0; ok && i < kHomeN; i++) {
            p += used;
            ok = sscanf(p, " %x%n", &v[i], &used) == 1;
        }
        if (!ok) {  // dropped from the file
            bad++;
            rekey = true;
            continue;
        }
        const bool gpu = kind == 'g';
        if (gpu && g_palN <= 0 && !gxr_gpu_tl()) {  // the GPU vertex path is not (yet) on: kept for a later pass
            later++;
            now.emplace(e.first, e.second);
            continue;
        }
        for (int i = 0; i < kHomeN; i++) g_gx.bp[kHomeRegs[i]] = v[i];
        bool texOk[8];
        for (int i = 0; i < 8; i++) texOk[i] = (tex >> i) & 1;
        const int nStages = ((g_gx.bp[0x00] >> 10) & 15) + 1;
        int G = g_gx.bp[0x00] & 15;
        if (G > 8) G = 8;
        const std::string fsrc = BuildFS(nStages, texOk);
        for (int i = 0; i < kHomeN; i++) g_gx.bp[kHomeRegs[i]] = keep[i];
        const u64 h = HomeHash(fsrc, gpu, G);
        if (h != e.first) {  // a port that builds another text from these fields
            rekey = true;
            if (now.count(h) || g_homeLines.count(h)) continue;  // a line that makes the same text is kept instead
            char hx[24];
            snprintf(hx, sizeof hx, "%016llx", (unsigned long long)h);
            now.emplace(h, e.second.substr(0, 6) + hx + e.second.substr(6 + 16));
        } else {
            now.emplace(h, e.second);
        }
        g_homeMade[h] = true;
        bool shared, fromDisk;
        ProgFor(fsrc, gpu, G, &shared, &fromDisk);
        if (shared) continue;
        made++;
        fromDisk ? disk++ : linked++;
    }
    if (rekey) {
        g_homeLines.swap(now);
        HomeWrite();
    }
    QueryPerformanceCounter(&t1);
    QueryPerformanceFrequency(&fq);
    fprintf(stderr, "[tev] HOME's programs made ahead %s: %d (%d linked, %d from disk) in %.0f ms%s%s\n", when, made,
            linked, disk, (t1.QuadPart - t0.QuadPart) * 1000.0 / fq.QuadPart,
            bad ? " (unreadable lines of home.txt dropped)" : rekey ? " (home.txt re-keyed for this port)" : "",
            later ? " (some wait for the GPU vertex path)" : "");
}
// gxt_begin, HOME on screen: the program now bound, if HOME has not used its text yet this run.
void HomeSeen(Prog* p, int nStages, bool gpu, const bool texOk[8]) {
    p->homeKept = true;
    if (!HomeOn()) return;
    static const bool tevtime = NC_ENV("NICECRASH_TEVTIME") != nullptr;
    LARGE_INTEGER t0, t1, fq;
    if (tevtime) QueryPerformanceCounter(&t0);
    int G = g_gx.bp[0x00] & 15;
    if (G > 8) G = 8;
    HomeKeep(BuildFS(nStages, texOk), gpu, G, texOk);
    if (tevtime) {
        QueryPerformanceCounter(&t1);
        QueryPerformanceFrequency(&fq);
        fprintf(stderr, "[tevtime] retrace %u home list %.2f ms\n", sdk_vi_retrace_count(),
                (t1.QuadPart - t0.QuadPart) * 1000.0 / fq.QuadPart);
    }
}
}  // namespace

// The game shows the HOME menu, or stopped showing it (patches/home-ahead).
extern "C" void port_hbm_showing(int on) {
    InterlockedExchange(&g_homeShowing, on);
    if (!on) g_homeUntil = sdk_vi_retrace_count() + 30;
}

// Render thread, a course starts loading: make HOME's kept programs not made yet this run.
void gxt_home_ahead() {
    if (HomeAt() == 'r') {
        static bool once;
        if (!once) g_homeRaceAt = sdk_vi_retrace_count() + 240;
        once = true;
        return;
    }
    HomeAhead("at a course load");
}

bool gxt_begin(const bool texOk[8]) {
    if (!Load()) return false;
    static bool started;  // the run's first program (NICECRASH_HOMEAHEAD_AT=s: HOME's kept programs are made now)
    if (!started) {
        started = true;
        if (HomeAt() == 's') HomeAhead("at the start");
    }
    if (g_homeRaceAt && sdk_vi_retrace_count() >= g_homeRaceAt) {
        g_homeRaceAt = 0;
        HomeAhead("in the course intro");
    }
    int nStages = ((g_gx.bp[0x00] >> 10) & 15) + 1;
    // Fast path: a numeric hash of the same register fields the string key below is made of (the string is built
    // only for a new combination; tens of thousands of draws per frame look programs up).
    u64 h = 1469598103934665603ull;
    auto mix = [&](u32 v) { h = (h ^ v) * 1099511628211ull; };
    const bool gpu = g_wantGpu && g_palN > 0;
    mix((u32)nStages | (gpu ? 0x80000000u : 0));
    mix(AlphaKey());
    for (int i = 0; i < 8; i++) mix(texOk[i]);
    for (int st = 0; st < nStages; st++) {
        mix(g_gx.bp[0xC0 + st * 2] & 0xFFFFFF);
        mix(g_gx.bp[0xC1 + st * 2] & 0xFFFFFF);
        mix(g_gx.bp[0x10 + st] & 0x1FFFFF);
    }
    mix(FogKey());
    mix(g_gx.bp[0x00] & 0x7FFFFF);
    mix(g_gx.bp[0x25] & 0xFFFFFF);
    mix(g_gx.bp[0x26] & 0xFFFFFF);
    mix(g_gx.bp[0x27] & 0xFFFFFF);
    for (int m = 0; m < 8; m++) mix(g_gx.bp[(m < 4 ? 0x80 : 0xA0) + (m & 3)] & 0x1F);
    for (int i = 0; i < 8; i++) {
        mix(g_gx.bp[0x28 + i] & 0xFFFFFF);
        mix(g_gx.bp[0xF6 + i] & 0xFFFFFF);
    }
    static std::unordered_map<u64, Prog*> fast;
    static const bool tevlog = NC_ENV("NICECRASH_TEVLOG") != nullptr;
    auto fit = fast.find(h);
    if (fit != fast.end() && !tevlog) {
        if (!fit->second->id) return false;
        g_cur = fit->second;
    } else {
    // Key: everything the generated code depends on.
    std::string key;
    char b[64];
    snprintf(b, sizeof b, "%d|%08x|%d%d%d%d%d%d%d%d|", nStages, AlphaKey(),
             texOk[0], texOk[1], texOk[2], texOk[3], texOk[4], texOk[5], texOk[6], texOk[7]);
    key = b;
    if (gpu) key += "G|";
    key += "f" + std::to_string(FogKey()) + "|";
    for (int st = 0; st < nStages; st++) {
        snprintf(b, sizeof b, "%06x%06x", g_gx.bp[0xC0 + st * 2] & 0xFFFFFF, g_gx.bp[0xC1 + st * 2] & 0xFFFFFF);
        key += b;
    }
    snprintf(b, sizeof b, "|%06x|%06x%06x%06x|", g_gx.bp[0x00] & 0x7FFFFF, g_gx.bp[0x25] & 0xFFFFFF, g_gx.bp[0x26] & 0xFFFFFF,
             g_gx.bp[0x27] & 0xFFFFFF);
    key += b;
    for (int st = 0; st < nStages; st++) {
        snprintf(b, sizeof b, "%06x", g_gx.bp[0x10 + st] & 0x1FFFFF);
        key += b;
    }
    for (int m = 0; m < 8; m++) {  // wrap and filter modes (sampleGX literals)
        snprintf(b, sizeof b, "%02x", g_gx.bp[(m < 4 ? 0x80 : 0xA0) + (m & 3)] & 0x1F);
        key += b;
    }
    for (int i = 0; i < 8; i++) {
        snprintf(b, sizeof b, "%06x", g_gx.bp[0x28 + i] & 0xFFFFFF);
        key += b;
        snprintf(b, sizeof b, "%06x", g_gx.bp[0xF6 + i] & 0xFFFFFF);
        key += b;
    }
    auto it = g_progs.find(key);
    if (it == g_progs.end()) {
        LARGE_INTEGER t0, t1, fq;
        QueryPerformanceCounter(&t0);
        std::string fsrc = BuildFS(nStages, texOk);
        int G = g_gx.bp[0x00] & 15;
        if (G > 8) G = 8;
        bool shared = false, fromDisk = false;
        Prog* made = ProgFor(fsrc, gpu, G, &shared, &fromDisk);
        if (NC_ENV("NICECRASH_TEVLOG")) fprintf(stderr, "[tev] program %zu (%s):\n%s\n", g_progs.size(), key.c_str(), fsrc.c_str());
        if (NC_ENV("NICECRASH_TEVTIME")) {  // first-use cost of each TEV program (stutter)
            if (made->id && !shared) {
                GLint ok = 0;
                p_glGetProgramiv(made->id, GL_LINK_STATUS_, &ok);  // forces the driver to finish the link
            }
            QueryPerformanceCounter(&t1);
            QueryPerformanceFrequency(&fq);
            fprintf(stderr, "[tevtime] retrace %u program %zu %.2f ms%s\n", sdk_vi_retrace_count(), g_progs.size(),
                    (t1.QuadPart - t0.QuadPart) * 1000.0 / fq.QuadPart,
                    shared ? " (same text as an earlier one)" : fromDisk ? " (from disk)" : "");
        }
        it = g_progs.emplace(key, made).first;
    }
    fast[h] = it->second;
    if (!it->second->id) return false;
    g_cur = it->second;
    if (NC_ENV("NICECRASH_TEVLOG") && atoi(NC_ENV("NICECRASH_TEVLOG")) > 1)
        fprintf(stderr, "[tev] use %.40s gen %06x F3 %06x reg %06x %06x konst %06x %06x map0 %06x/%06x map1 %06x/%06x tlut %06x %06x\n", it->first.c_str(), g_gx.bp[0] & 0xFFFFFF,
                g_gx.bp[0xF3] & 0xFFFFFF, g_gx.tevReg[2], g_gx.tevReg[3], g_gx.tevKonst[0], g_gx.tevKonst[1], g_gx.bp[0x88] & 0xFFFFFF, g_gx.bp[0x94] & 0xFFFFFF, g_gx.bp[0x89] & 0xFFFFFF, g_gx.bp[0x95] & 0xFFFFFF, g_gx.bp[0x98] & 0xFFFFFF, g_gx.bp[0x99] & 0xFFFFFF);
    }
    if (!g_cur->homeKept && HomeWindow()) HomeSeen(g_cur, nStages, gpu, texOk);
    if (g_bound != g_cur) p_glUseProgram(g_cur->id);
    g_bound = g_cur;
    float reg[16], kon[16];
    for (int i = 0; i < 4; i++) {
        u32 ra = g_gx.tevReg[i * 2], bg = g_gx.tevReg[i * 2 + 1];
        reg[i * 4 + 0] = S11(ra);
        reg[i * 4 + 1] = S11(bg >> 12);
        reg[i * 4 + 2] = S11(bg);
        reg[i * 4 + 3] = S11(ra >> 12);
        ra = g_gx.tevKonst[i * 2];
        bg = g_gx.tevKonst[i * 2 + 1];
        kon[i * 4 + 0] = (ra & 0xFF) / 255.0f;
        kon[i * 4 + 1] = ((bg >> 12) & 0xFF) / 255.0f;
        kon[i * 4 + 2] = (bg & 0xFF) / 255.0f;
        kon[i * 4 + 3] = ((ra >> 12) & 0xFF) / 255.0f;
    }
    const bool first = !g_cur->sent;
    g_cur->sent = true;
    auto changed = [first](float* kept, const float* v, size_t bytes) {
        if (!first && !memcmp(kept, v, bytes)) return false;
        memcpy(kept, v, bytes);
        return true;
    };
    if (changed(g_cur->vReg, reg, sizeof reg)) p_glUniform4fv(g_cur->reg, 4, reg);
    if (changed(g_cur->vKon, kon, sizeof kon)) p_glUniform4fv(g_cur->kon, 4, kon);
    const u32 acmp = g_gx.bp[0xF3];
    float ar[4] = {(float)(acmp & 0xFF), (float)((acmp >> 8) & 0xFF), ((acmp >> 16) & 7) >= 4 ? 1.0f : 0.0f,
                   ((acmp >> 19) & 7) >= 4 ? 1.0f : 0.0f};
    if (changed(g_cur->vAref, ar, sizeof ar)) p_glUniform4fv(g_cur->aref, 1, ar);
    if (first) {  // unit m = map m
        static const GLint units[8] = {0, 1, 2, 3, 4, 5, 6, 7};
        if (g_cur->tex >= 0) p_glUniform1iv(g_cur->tex, 8, units);
        for (int m = 0; m < 8; m++)
            if (g_cur->tmap[m] >= 0) p_glUniform1i(g_cur->tmap[m], m);
    }
    // Texture sizes (BP image registers) and the indirect matrices (BP 0x06-0x0E: raw s11 elements, scale exponent).
    float dims[16], mtx[18], shift[3];
    for (int m = 0; m < 8; m++) {
        u32 img0 = g_gx.bp[(m < 4 ? 0x88 : 0xA8) + (m & 3)];
        dims[m * 2] = (float)((img0 & 0x3FF) + 1);
        dims[m * 2 + 1] = (float)(((img0 >> 10) & 0x3FF) + 1);
    }
    auto s11 = [](u32 v) { int x = (int)(v & 0x7FF); return (float)(x & 0x400 ? x - 0x800 : x); };
    for (int m = 0; m < 3; m++) {
        u32 A = g_gx.bp[0x06 + 3 * m], B = g_gx.bp[0x07 + 3 * m], C = g_gx.bp[0x08 + 3 * m];
        float row0[3] = {s11(A), s11(B), s11(C)}, row1[3] = {s11(A >> 11), s11(B >> 11), s11(C >> 11)};
        for (int k = 0; k < 3; k++) {
            mtx[m * 6 + k] = row0[k];
            mtx[m * 6 + 3 + k] = row1[k];
        }
        int scale = (int)((A >> 22) & 3 | ((B >> 22) & 3) << 2 | ((C >> 22) & 3) << 4);
        shift[m] = (float)(17 - scale);
    }
    if (changed(g_cur->vDims, dims, sizeof dims)) p_glUniform2fv(g_cur->tdim, 8, dims);
    if (changed(g_cur->vMtx, mtx, sizeof mtx)) p_glUniform3fv(g_cur->imtx, 6, mtx);
    if (changed(g_cur->vShift, shift, sizeof shift)) p_glUniform1fv(g_cur->ishift, 3, shift);
    if (g_cur->fog >= 0) {
        auto num = [](u32 v) {  // sign, exponent, 11-bit mantissa
            u32 bits = ((v >> 19) & 1) << 31 | ((v >> 11) & 0xFF) << 23 | (v & 0x7FF) << 12;
            float f;
            memcpy(&f, &bits, 4);
            return f;
        };
        u32 c = g_gx.bp[0xF2];
        float fog[8] = {num(g_gx.bp[0xEE]), (float)(g_gx.bp[0xEF] & 0xFFFFFF), (float)(1u << (g_gx.bp[0xF0] & 31)), num(g_gx.bp[0xF1]),
                        ((c >> 16) & 0xFF) / 255.0f, ((c >> 8) & 0xFF) / 255.0f, (c & 0xFF) / 255.0f, 0.0f};
        if (changed(g_cur->vFog, fog, sizeof fog)) p_glUniform4fv(g_cur->fog, 2, fog);
    }
    return true;
}

void gxt_end() {
    if (g_bound) p_glUseProgram(0);
    g_cur = g_bound = nullptr;
}

void gxt_active_texture(int unit) {
    if (Load()) p_glActiveTexture(GL_TEXTURE0_ + unit);
}

void gxt_texcoord(int unit, float s, float t) { p_glMultiTexCoord2f(GL_TEXTURE0_ + unit, s, t); }

void gxt_color1(const u8 c[4]) { p_glVertexAttrib4f(6, c[0] / 255.0f, c[1] / 255.0f, c[2] / 255.0f, c[3] / 255.0f); }

// One draw of batched vertices (sdk/gxrender.cpp): per vertex, float4 clip position at 0, colour 0 (u8x4) at 16,
// colour 1 (u8x4, the TEV programs' col1in) at 20 and nTex float2 texture coordinates from 24.
//
// Drawn from a buffer the driver keeps mapped (ARB_buffer_storage), written round and round: client arrays made the
// driver copy them at every draw and set the arrays up each time. A fence per quarter keeps the CPU from overwriting
// what the GPU has yet to read. Without the extension, or with NICECRASH_NOVBO=1: client arrays.
namespace {
#define GL_ARRAY_BUFFER_ 0x8892
#define GL_ELEMENT_ARRAY_BUFFER_ 0x8893
typedef void(APIENTRY* GenBuf_t)(GLsizei, GLuint*);
typedef void(APIENTRY* BindBuf_t)(GLenum, GLuint);
typedef void(APIENTRY* BufStorage_t)(GLenum, INT_PTR, const void*, GLbitfield);
typedef void*(APIENTRY* MapRange_t)(GLenum, INT_PTR, INT_PTR, GLbitfield);
typedef void*(APIENTRY* Fence_t)(GLenum, GLbitfield);
typedef GLenum(APIENTRY* WaitSync_t)(void*, GLbitfield, unsigned long long);
typedef void(APIENTRY* DelSync_t)(void*);
typedef void(APIENTRY* DrawBase_t)(GLenum, GLuint, GLuint, GLsizei, GLenum, const void*, GLint);
BindBuf_t s_bind;
Fence_t s_fence;
WaitSync_t s_wait;
DelSync_t s_del;
DrawBase_t s_draw;
struct Ring {  // vertices or indices
    GLuint id;
    unsigned char* p;
    size_t size, at;
    void* fence[4];
    // Room for n bytes at a multiple of `align`; reject empty or oversized requests without moving the cursor.
    INT_PTR Take(size_t n, size_t align) {
        const size_t q = size / 4;
        if (!n || !align || align > q || n > q - align) return -1;
        // at is the next free byte, possibly one past the ring. Fence the quarter of the last byte written,
        // even when a draw filled that quarter exactly and the next allocation needs no padding.
        size_t cur = at ? (at - 1) / q : 0;
        size_t start = (at + align - 1) / align * align;
        if (start / q != (start + n - 1) / q) start = ((start / q + 1) * q + align - 1) / align * align;  // in one quarter
        if (start + n > size) start = 0;
        for (size_t to = start / q; cur != to;) {
            Leave(cur);
            cur = (cur + 1) % 4;
            Enter(cur);
        }
        at = start + n;
        return (INT_PTR)start;
    }
    void Leave(size_t i) {
        if (fence[i]) s_del(fence[i]);
        fence[i] = s_fence(0x9117 /* SYNC_GPU_COMMANDS_COMPLETE */, 0);
        // A null entry means this quarter is safe to enter without a wait.
        if (!fence[i]) gx_finish_pending("ring", 0);
    }
    void Enter(size_t i) {
        if (!fence[i]) return;
        gx_wait_fence(fence[i], s_wait, s_del, 1000000000ull, "ring");
        fence[i] = nullptr;
    }
};
Ring s_vtx, s_idx;
bool Stream() {
    static int ok = -1;
    if (ok >= 0) return ok;
    ok = 0;
    if (NC_ENV("NICECRASH_NOVBO") || !Load()) return false;
    auto gen = (GenBuf_t)(void*)wglGetProcAddress("glGenBuffers");
    s_bind = (BindBuf_t)(void*)wglGetProcAddress("glBindBuffer");
    auto storage = (BufStorage_t)(void*)wglGetProcAddress("glBufferStorage");
    auto map = (MapRange_t)(void*)wglGetProcAddress("glMapBufferRange");
    s_fence = (Fence_t)(void*)wglGetProcAddress("glFenceSync");
    s_wait = (WaitSync_t)(void*)wglGetProcAddress("glClientWaitSync");
    s_del = (DelSync_t)(void*)wglGetProcAddress("glDeleteSync");
    s_draw = (DrawBase_t)(void*)wglGetProcAddress("glDrawRangeElementsBaseVertex");
    if (!gen || !s_bind || !storage || !map || !s_fence || !s_wait || !s_del || !s_draw) return false;
    const GLbitfield flags = 0x02 | 0x40 | 0x80;  // write, persistent, coherent
    auto make = [&](Ring& r, GLenum target, size_t size) {
        gen(1, &r.id);
        s_bind(target, r.id);
        storage(target, (INT_PTR)size, nullptr, flags);
        r.p = (unsigned char*)map(target, 0, (INT_PTR)size, flags);
        r.size = size;
        s_bind(target, 0);
        return r.p != nullptr;
    };
    ok = make(s_vtx, GL_ARRAY_BUFFER_, 32u << 20) && make(s_idx, GL_ELEMENT_ARRAY_BUFFER_, 16u << 20);
    fprintf(stderr, "[gl] vertex streaming %s\n", ok ? "on" : "failed: client arrays");
    return ok;
}
// The vertex arrays as the last streamed draw left them (kept set up until other code runs: gxt_arrays_reset).
int s_stride, s_nTex;
void ArraysOff() {
    if (!s_stride) return;
    for (int i = 0; i < s_nTex; i++) {
        p_glClientActiveTexture(GL_TEXTURE0_ + i);
        glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    }
    p_glClientActiveTexture(GL_TEXTURE0_);
    p_glDisableVertexAttribArray(6);
    glDisableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_VERTEX_ARRAY);
    s_bind(GL_ARRAY_BUFFER_, 0);
    s_bind(GL_ELEMENT_ARRAY_BUFFER_, 0);
    s_stride = s_nTex = 0;
}
void GpuArraysOff();
// Where the last streamed draw's vertices and indices went (gxt_last_stream), for drawing them again.
INT_PTR s_lastV = -1, s_lastI = -1;
void DrawFromRing(unsigned mode, INT_PTR vAt, INT_PTR iAt, int stride, int n, int nTex, bool indexed, int nIdx);
bool DrawStreamed(unsigned mode, const void* base, int stride, int n, int nTex, const unsigned* idx, int nIdx) {
    s_lastV = s_lastI = -1;
    if (!Stream()) return false;
    GpuArraysOff();
    INT_PTR vAt = s_vtx.Take((size_t)n * stride, stride);
    if (vAt < 0) return false;
    INT_PTR iAt = idx ? s_idx.Take((size_t)nIdx * 4, 4) : 0;
    if (iAt < 0) return false;
    memcpy(s_vtx.p + vAt, base, (size_t)n * stride);
    if (idx) memcpy(s_idx.p + iAt, idx, (size_t)nIdx * 4);
    if (idx) s_lastV = vAt, s_lastI = iAt;
    DrawFromRing(mode, vAt, iAt, stride, n, nTex, idx != nullptr, nIdx);
    return true;
}
void DrawFromRing(unsigned mode, INT_PTR vAt, INT_PTR iAt, int stride, int n, int nTex, bool indexed, int nIdx) {
    GpuArraysOff();
    if (stride != s_stride) {
        bool fresh = !s_stride;
        if (fresh) {
            s_bind(GL_ARRAY_BUFFER_, s_vtx.id);
            s_bind(GL_ELEMENT_ARRAY_BUFFER_, s_idx.id);
            glEnableClientState(GL_VERTEX_ARRAY);
            glEnableClientState(GL_COLOR_ARRAY);
            p_glEnableVertexAttribArray(6);
        }
        const char* z = nullptr;
        glVertexPointer(4, GL_FLOAT, stride, z);
        glColorPointer(4, GL_UNSIGNED_BYTE, stride, z + 16);
        p_glVertexAttribPointer(6, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, z + 20);
        for (int i = 0; i < nTex || i < s_nTex; i++) {
            p_glClientActiveTexture(GL_TEXTURE0_ + i);
            if (i >= nTex) {
                glDisableClientState(GL_TEXTURE_COORD_ARRAY);
                continue;
            }
            if (i >= s_nTex) glEnableClientState(GL_TEXTURE_COORD_ARRAY);
            glTexCoordPointer(2, GL_FLOAT, stride, z + 24 + i * 8);
        }
        s_stride = stride;
        s_nTex = nTex;
    }
    GLint first = (GLint)(vAt / stride);
    if (indexed) s_draw(mode, 0, (GLuint)(n - 1), nIdx, GL_UNSIGNED_INT, (const void*)iAt, first);
    else glDrawArrays(mode, first, n);
}
// ---- GPU transform and lighting: the uniform ring and the GV vertex arrays ----
#define GL_UNIFORM_BUFFER_ 0x8A11
typedef void(APIENTRY* BBR_t)(GLenum, GLuint, GLuint, INT_PTR, INT_PTR);
BBR_t s_bbr;
Ring s_ubo;
size_t s_uboAlign = 256;
int s_gStride, s_gN = -1;  // the GV arrays as set up (-1 = off)
void GpuArraysOff() {
    if (s_gN < 0) return;
    for (int i = 0; i < 5 + s_gN; i++) p_glDisableVertexAttribArray(i);
    s_bind(GL_ARRAY_BUFFER_, 0);
    s_bind(GL_ELEMENT_ARRAY_BUFFER_, 0);
    s_gN = -1;
    s_gStride = 0;
}
}  // namespace

// Whether the GPU transform-and-lighting path can run (uniform buffers, the streaming rings, and the vertex program
// compiling); returns the palette size in vec4s, 0 = no.
int gxt_gpu_probe() {
    static int done = -1;
    if (done >= 0) return done;
    done = 0;
    if (!Load() || !Stream()) return 0;
    // Intel graphics (UHD 620 under Mesa, 2026-12-14): the GPU path made races slower there (draw calls +2.7 ms a
    // frame, slowest 1% 32 -> 21 fps), so it stays on the CPU unless NICECRASH_GPUTL=1 asks for it.
    const char* ren0 = (const char*)glGetString(GL_RENDERER);
    const char* want = NC_ENV("NICECRASH_GPUTL");
    if (ren0 && strstr(ren0, "Intel") && !(want && *want == '1')) {
        fprintf(stderr, "[gputl] transform and lighting on the CPU (faster on Intel graphics; NICECRASH_GPUTL=1 tries the GPU; %s)\n", ren0);
        return 0;
    }
    s_getUBI = (GetUBI_t)(void*)wglGetProcAddress("glGetUniformBlockIndex");
    s_ubb = (UBB_t)(void*)wglGetProcAddress("glUniformBlockBinding");
    s_bbr = (BBR_t)(void*)wglGetProcAddress("glBindBufferRange");
    auto gen = (GenBuf_t)(void*)wglGetProcAddress("glGenBuffers");
    auto storage = (BufStorage_t)(void*)wglGetProcAddress("glBufferStorage");
    auto map = (MapRange_t)(void*)wglGetProcAddress("glMapBufferRange");
    if (!s_getUBI || !s_ubb || !s_bbr || !gen || !storage || !map) {
        fprintf(stderr, "[gputl] uniform buffers missing: transform and lighting on the CPU\n");
        return 0;
    }
    GLint maxBlock = 0, align = 0;
    glGetIntegerv(0x8A30 /* MAX_UNIFORM_BLOCK_SIZE */, &maxBlock);
    glGetIntegerv(0x8A34 /* UNIFORM_BUFFER_OFFSET_ALIGNMENT */, &align);
    if (align > 0) s_uboAlign = (size_t)align;
    int palN = maxBlock / 16;
    if (palN > 4096) palN = 4096;
    if (palN < 512) {
        fprintf(stderr, "[gputl] uniform blocks too small (%d bytes): transform and lighting on the CPU\n", maxBlock);
        return 0;
    }
    g_palN = palN;
    const size_t size = 16u << 20, slack = (size_t)palN * 16 + 4096;
    const GLbitfield flags = 0x02 | 0x40 | 0x80;  // write, persistent, coherent
    gen(1, &s_ubo.id);
    s_bind(GL_UNIFORM_BUFFER_, s_ubo.id);
    storage(GL_UNIFORM_BUFFER_, (INT_PTR)(size + slack), nullptr, flags);
    s_ubo.p = (unsigned char*)map(GL_UNIFORM_BUFFER_, 0, (INT_PTR)(size + slack), flags);
    s_ubo.size = size;
    s_bind(GL_UNIFORM_BUFFER_, 0);
    if (!s_ubo.p) {
        g_palN = 0;
        fprintf(stderr, "[gputl] uniform ring failed: transform and lighting on the CPU\n");
        return 0;
    }
    // The vertex program must compile here (a driver without the extension in GLSL 1.20 refuses it).
    g_uvs[1] = Compile(GL_VERTEX_SHADER_, UberVS(1));
    if (!g_uvs[1]) {
        g_palN = 0;
        fprintf(stderr, "[gputl] the vertex program does not compile: transform and lighting on the CPU\n");
        return 0;
    }
    const char* ren = (const char*)glGetString(GL_RENDERER);
    fprintf(stderr, "[gputl] transform and lighting on the GPU (palette %d, uniform alignment %d, %s)\n", palN,
            (int)s_uboAlign, ren ? ren : "?");
    done = palN;
    return done;
}
void gxt_want_gpu(bool on) { g_wantGpu = on; }
bool gxt_bound_gpu() { return g_cur && g_cur->gpu && g_palN > 0; }

// One GPU batch: GV vertices (sdk/gxvertex.inc), the setup (98 vec4s) and the palette (palN vec4s).
void gxt_draw_gpu(const void* base, int stride, int n, int G, const unsigned* idx, int nIdx, const float* su,
                  const float* pal, int palN) {
    if (!nIdx) return;
    ArraysOff();
    INT_PTR vAt = s_vtx.Take((size_t)n * stride, stride);
    INT_PTR iAt = s_idx.Take((size_t)nIdx * 4, 4);
    INT_PTR uAt = s_ubo.Take(2048 + (size_t)palN * 16, s_uboAlign);
    if (vAt < 0 || iAt < 0 || uAt < 0) {
        fprintf(stderr, "[gputl] batch too big for the rings (%d vertices, %d indices, %d matrices): skipped\n", n, nIdx, palN);
        return;
    }
    memcpy(s_vtx.p + vAt, base, (size_t)n * stride);
    memcpy(s_idx.p + iAt, idx, (size_t)nIdx * 4);
    memcpy(s_ubo.p + uAt, su, 98 * 16);
    memcpy(s_ubo.p + uAt + 2048, pal, (size_t)palN * 16);
    s_bbr(GL_UNIFORM_BUFFER_, 1, s_ubo.id, uAt, 98 * 16);
    s_bbr(GL_UNIFORM_BUFFER_, 0, s_ubo.id, uAt + 2048, (INT_PTR)g_palN * 16);
    if (s_gN < 0) {
        s_bind(GL_ARRAY_BUFFER_, s_vtx.id);
        s_bind(GL_ELEMENT_ARRAY_BUFFER_, s_idx.id);
    }
    if (s_gStride != stride || s_gN != G) {
        const char* z = nullptr;
        p_glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, z);
        p_glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride, z + 12);
        p_glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, z + 24);
        p_glVertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, z + 28);
        p_glVertexAttribPointer(4, 1, GL_FLOAT, GL_FALSE, stride, z + 32);
        for (int i = 0; i < G; i++) p_glVertexAttribPointer(5 + i, 2, GL_FLOAT, GL_FALSE, stride, z + 36 + i * 8);
        int was = s_gN < 0 ? 0 : 5 + s_gN, now = 5 + G;
        for (int i = was; i < now; i++) p_glEnableVertexAttribArray(i);
        for (int i = now; i < was; i++) p_glDisableVertexAttribArray(i);
        s_gStride = stride;
        s_gN = G;
    }
    s_draw(GL_TRIANGLES, 0, (GLuint)(n - 1), nIdx, GL_UNSIGNED_INT, (const void*)iAt, (GLint)(vAt / stride));
}

bool gxt_last_stream(INT_PTR* vAt, INT_PTR* iAt) {
    *vAt = s_lastV, *iAt = s_lastI;
    return s_lastV >= 0;
}
const unsigned char* gxt_ring_vertices() { return s_vtx.p; }
const unsigned char* gxt_ring_indices() { return s_idx.p; }
void gxt_redraw_stream(unsigned mode, INT_PTR vAt, INT_PTR iAt, int stride, int n, int nTex, int nIdx) {
    DrawFromRing(mode, vAt, iAt, stride, n, nTex < 0 ? 0 : nTex, true, nIdx);
}

void gxt_arrays_reset() {
    ArraysOff();
    GpuArraysOff();
}

void gxt_draw_arrays(unsigned mode, const void* base, int stride, int n, int nTex, const unsigned* idx, int nIdx) {
    if (nTex < 0) nTex = 0;
    if (DrawStreamed(mode, base, stride, n, nTex, idx, nIdx)) return;
    ArraysOff();
    GpuArraysOff();
    const unsigned char* b = (const unsigned char*)base;
    bool ext = Load();
    glEnableClientState(GL_VERTEX_ARRAY);
    glVertexPointer(4, GL_FLOAT, stride, b);
    glEnableClientState(GL_COLOR_ARRAY);
    glColorPointer(4, GL_UNSIGNED_BYTE, stride, b + 16);
    if (ext) {
        p_glEnableVertexAttribArray(6);
        p_glVertexAttribPointer(6, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, b + 20);
    }
    if (!ext && nTex > 1) nTex = 1;
    for (int i = 0; i < nTex; i++) {
        if (ext) p_glClientActiveTexture(GL_TEXTURE0_ + i);
        glEnableClientState(GL_TEXTURE_COORD_ARRAY);
        glTexCoordPointer(2, GL_FLOAT, stride, b + 24 + i * 8);
    }
    if (idx) {
        // The vertex range given, so the driver need not scan the indices for it.
        typedef void(APIENTRY * DrawRange_t)(GLenum, GLuint, GLuint, GLsizei, GLenum, const void*);
        static DrawRange_t drawRange = (DrawRange_t)(void*)wglGetProcAddress("glDrawRangeElements");
        if (drawRange) drawRange(mode, 0, (GLuint)(n - 1), nIdx, GL_UNSIGNED_INT, idx);
        else glDrawElements(mode, nIdx, GL_UNSIGNED_INT, idx);
    } else {
        glDrawArrays(mode, 0, n);
    }
    for (int i = 0; i < nTex; i++) {
        if (ext) p_glClientActiveTexture(GL_TEXTURE0_ + i);
        glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    }
    if (ext) {
        p_glClientActiveTexture(GL_TEXTURE0_);
        p_glDisableVertexAttribArray(6);
    }
    glDisableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_VERTEX_ARRAY);
}

// PE blending (BP 0x41 PE_CMODE0, 0x42 PE_CMODE1) and the EFB pixel format (BP 0x43): blend factors or subtract,
// logic op, colour/alpha update, the constant destination alpha and formats without alpha (destination alpha = 1).
void gxt_blend(u32 cm, u32 cm1, u32 pe) {
    static const GLenum srcF[8] = {GL_ZERO, GL_ONE, GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR,
                                   GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA};
    static const GLenum dstF[8] = {GL_ZERO, GL_ONE, GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR,
                                   GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA};
    static const int ab = NC_ENV("NICECRASH_BLENDAB") ? atoi(NC_ENV("NICECRASH_BLENDAB")) : 0;  // debugging: 1 = no dst alpha, 2 = alpha always, 4 = no logic op
    bool hasAlpha = (pe & 7) == 1 || (ab & 2);
    if (ab & 1) cm1 = 0;
    if (ab & 4) cm &= ~2u;  // RGBA6_Z24; RGB8_Z24 and RGB565_Z16 read destination alpha as 1
    auto fix = [&](GLenum f) {
        if (hasAlpha) return f;
        return f == GL_DST_ALPHA ? (GLenum)GL_ONE : f == GL_ONE_MINUS_DST_ALPHA ? (GLenum)GL_ZERO : f;
    };
    const GLenum ADD = 0x8006, REVSUB = 0x800B, CONST_ALPHA = 0x8003;
    bool blend = false;
    GLenum eq = ADD, s = GL_ONE, d = GL_ZERO;
    if (cm & 0x800) {  // subtract: dst - src, the factors ignored (GL: dst * ONE - src * ONE; with the default
        // dst factor ZERO it was 0 - src, which wiped instead of subtracting: the shadow volumes' second pass)
        blend = true; eq = REVSUB; s = GL_ONE; d = GL_ONE;
    } else if (cm & 1) {
        blend = true; s = fix(srcF[(cm >> 8) & 7]); d = fix(dstF[(cm >> 5) & 7]);
    }
    static const GLenum logicOps[16] = {GL_CLEAR, GL_AND, GL_AND_REVERSE, GL_COPY, GL_AND_INVERTED, GL_NOOP,
                                        GL_XOR, GL_OR, GL_NOR, GL_EQUIV, GL_INVERT, GL_OR_REVERSE,
                                        GL_COPY_INVERTED, GL_OR_INVERTED, GL_NAND, GL_SET};
    if (!blend && (cm & 2) && ((cm >> 12) & 15) != 3) {
        glEnable(GL_COLOR_LOGIC_OP);
        glLogicOp(logicOps[(cm >> 12) & 15]);
    } else {
        glDisable(GL_COLOR_LOGIC_OP);
    }
    bool dstAlpha = (cm1 >> 8) & 1;
    Load();
    if (!p_blendFuncSep || !p_blendEqSep || !p_blendColor) {  // fixed function only
        if (blend) { glEnable(GL_BLEND); glBlendFunc(s, d); } else glDisable(GL_BLEND);
    } else if (dstAlpha && hasAlpha) {  // written alpha = the constant
        glEnable(GL_BLEND);
        p_blendColor(0, 0, 0, (cm1 & 0xFF) / 255.0f);
        p_blendEqSep(eq, ADD);
        p_blendFuncSep(s, d, CONST_ALPHA, GL_ZERO);
    } else if (blend) {
        glEnable(GL_BLEND);
        p_blendEqSep(eq, eq);
        p_blendFuncSep(s, d, s, d);
    } else {
        glDisable(GL_BLEND);
    }
    glColorMask((cm >> 3) & 1, (cm >> 3) & 1, (cm >> 3) & 1, ((cm >> 4) & 1) && hasAlpha);
}


// ---- EFB copy conversion (gxr_copy) ----
// The same conversions as the CPU path in gxr_copy: intensity (BT.601 Y with +16), the I/IA/A/R/G/B/RG/GB channel
// picks, RGB565 (opaque) and the full-colour formats; alpha only from an RGBA6 EFB.
bool gxt_copy_begin(int real, bool intensity, bool srcAlpha) {
    if (!Load()) return false;
    static GLuint prog;
    static GLint uFmt, uInten, uAlpha, uA6, uEfb;
    static bool tried;
    if (!tried) {
        tried = true;
        static const char* vs =
            "#version 120\n"
            "void main() { gl_Position = ftransform(); gl_TexCoord[0] = gl_MultiTexCoord0; }\n";
        static const char* fs =
            "#version 120\n"
            "uniform sampler2D efb;\n"
            "uniform int fmt;\n"
            "uniform float inten, srcAlpha, a6;\n"
            "void main() {\n"
            "  vec4 s = texture2D(efb, gl_TexCoord[0].st);\n"
            "  float a = srcAlpha > 0.5 ? s.a : 1.0;\n"
            "  float i = inten > 0.5 ? floor(clamp(dot(s.rgb, vec3(0.257, 0.504, 0.098)) * 255.0 + 16.0, 0.0, 255.0)) / 255.0 : s.r;\n"
            "  vec4 o;\n"
            "  if (fmt == 0 || fmt == 1 || fmt == 8) o = vec4(i);\n"
            "  else if (fmt == 2 || fmt == 3) o = vec4(i, i, i, a);\n"
            "  else if (fmt == 7) o = vec4(a6 > 0.5 ? floor(a * 63.0 + 0.5) / 63.0 : a);\n"
            "  else if (fmt == 9) o = vec4(s.g);\n"
            "  else if (fmt == 10) o = vec4(s.b);\n"
            "  else if (fmt == 11) o = vec4(s.g, s.g, s.g, s.r);\n"
            "  else if (fmt == 12) o = vec4(s.b, s.b, s.b, s.g);\n"
            "  else if (fmt == 4) o = vec4(s.rgb, 1.0);\n"
            "  else o = vec4(s.rgb, a);\n"
            "  gl_FragColor = o;\n"
            "}\n";
        GLuint v = Compile(GL_VERTEX_SHADER_, vs), f = v ? Compile(GL_FRAGMENT_SHADER_, fs) : 0;
        if (f) {
            prog = p_glCreateProgram();
            p_glAttachShader(prog, v);
            p_glAttachShader(prog, f);
            p_glLinkProgram(prog);
            GLint ok = 0;
            p_glGetProgramiv(prog, GL_LINK_STATUS_, &ok);
            if (!ok) {
                fprintf(stderr, "[tev] copy program link failed: EFB copies on the CPU\n");
                prog = 0;
            } else {
                uFmt = p_glGetUniformLocation(prog, "fmt");
                uInten = p_glGetUniformLocation(prog, "inten");
                uAlpha = p_glGetUniformLocation(prog, "srcAlpha");
                uA6 = p_glGetUniformLocation(prog, "a6");
                uEfb = p_glGetUniformLocation(prog, "efb");
            }
        }
    }
    if (!prog) return false;
    p_glUseProgram(prog);
    p_glUniform1i(uFmt, real);
    GLfloat fi = intensity ? 1.0f : 0.0f, fa = srcAlpha ? 1.0f : 0.0f;
    p_glUniform1fv(uInten, 1, &fi);
    p_glUniform1fv(uAlpha, 1, &fa);
    // With MSAA, alpha copies round to the Wii EFB's 6 bits. The shadow volumes count in alpha (one 6-bit step each) and
    // any count left over is a full shadow: a sliver in one sample of four averaged to a fraction, and drew a dark line.
    GLfloat f6 = srcAlpha && host_cfg().msaa > 1 ? 1.0f : 0.0f;
    p_glUniform1fv(uA6, 1, &f6);
    p_glUniform1i(uEfb, 0);
    return true;
}

void gxt_copy_end() { p_glUseProgram(0); }

// ---- Movie upscale (gxr_host_quad) ----
// Catmull-Rom bicubic from texture unit 0 (GL_LINEAR filtering): nine bilinear taps give the 16-texel kernel. Sharper
// than bilinear when a 640x448 movie frame fills a large window, without bilinear's blur or nearest's blocks.
bool gxt_bicubic_begin(float texW, float texH) {
    if (!Load()) return false;
    static GLuint prog;
    static GLint uTex, uSize;
    static bool tried;
    if (!tried) {
        tried = true;
        static const char* vs =
            "#version 120\n"
            "void main() { gl_Position = ftransform(); gl_TexCoord[0] = gl_MultiTexCoord0; }\n";
        static const char* fs =
            "#version 120\n"
            "uniform sampler2D tex;\n"
            "uniform vec2 size;\n"
            "vec4 at(float x, float y) { return texture2D(tex, vec2(x, y)); }\n"
            "void main() {\n"
            "  vec2 sp = gl_TexCoord[0].st * size;\n"
            "  vec2 tp = floor(sp - 0.5) + 0.5;\n"
            "  vec2 f = sp - tp;\n"
            "  vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));\n"
            "  vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);\n"
            "  vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));\n"
            "  vec2 w3 = f * f * (-0.5 + 0.5 * f);\n"
            "  vec2 w12 = w1 + w2;\n"
            "  vec2 t0 = (tp - 1.0) / size, t3 = (tp + 2.0) / size, t12 = (tp + w2 / w12) / size;\n"
            "  vec4 c = (at(t0.x, t0.y) * w0.x + at(t12.x, t0.y) * w12.x + at(t3.x, t0.y) * w3.x) * w0.y\n"
            "         + (at(t0.x, t12.y) * w0.x + at(t12.x, t12.y) * w12.x + at(t3.x, t12.y) * w3.x) * w12.y\n"
            "         + (at(t0.x, t3.y) * w0.x + at(t12.x, t3.y) * w12.x + at(t3.x, t3.y) * w3.x) * w3.y;\n"
            "  gl_FragColor = vec4(clamp(c.rgb, 0.0, 1.0), 1.0);\n"
            "}\n";
        GLuint v = Compile(GL_VERTEX_SHADER_, vs), f = v ? Compile(GL_FRAGMENT_SHADER_, fs) : 0;
        if (f) {
            prog = p_glCreateProgram();
            p_glAttachShader(prog, v);
            p_glAttachShader(prog, f);
            p_glLinkProgram(prog);
            GLint ok = 0;
            p_glGetProgramiv(prog, GL_LINK_STATUS_, &ok);
            if (!ok) {
                fprintf(stderr, "[tev] movie upscale program link failed: bilinear\n");
                prog = 0;
            } else {
                uTex = p_glGetUniformLocation(prog, "tex");
                uSize = p_glGetUniformLocation(prog, "size");
            }
        }
    }
    if (!prog) return false;
    p_glUseProgram(prog);
    p_glUniform1i(uTex, 0);
    p_glUniform2f(uSize, texW, texH);
    return true;
}
