/* gl_null.c - OpenGL 1.1 with nothing behind it: the GL the headless build links instead of a driver.
 *
 * The headless client (make headless) and the dedicated server compile with -Isrc/headless, so <GL/gl.h> is
 * src/headless/GL/gl.h - the generated header in which every GL entry point is an inline no-op except the handful
 * declared at its end, which are these. Nothing is rasterised: no vertex, texel or display list ever reaches a
 * pixel, and a screenshot taken from this GL is a flat rectangle of the last glClearColor. What is real is the
 * state the client reads back and then acts on, because that is what decides which code paths a headless run takes:
 *
 *   the matrix stack     glPushMatrix / glTranslatef / glRotatef / glOrtho / glFrustum and friends multiply real
 *                        4x4s, and glGetFloatv(GL_MODELVIEW_MATRIX / GL_PROJECTION_MATRIX) hands them back. So
 *                        frustum_from_gl builds the true frustum and the chunk renderer's visibility pass, its
 *                        back-face groups and every other "where is the camera looking" decision behave exactly as
 *                        they do on a GPU - only the drawing at the end of them is missing.
 *   enable / fog / shade glIsEnabled and glGetFloatv(GL_FOG_*) answer what was last set, so the renderers that save
 *                        a piece of state, change it and restore it (render_mobs, render_tile, render_glint, ...)
 *                        restore what they actually saved instead of zeroes.
 *   names                glGenTextures / glGenLists hand out distinct non-zero names and never reuse one, so the
 *                        client's own texture and display list bookkeeping is exercised.
 *   strings              glGetString never returns NULL: game.c logs it and the F3 screen prints it with %s.
 *   glClear/glReadPixels share one colour, so the "shot" script op and --screenshot write a defined image rather
 *                        than uninitialised heap. The image is that one colour - usually the sky / fog colour the
 *                        frame cleared to, which is real output, but it is not a picture of the world.
 *
 * Deliberately not here: a rasteriser. The client drives 113 distinct GL entry points across the full fixed-function
 * pipeline (immediate mode, client arrays, display lists, multitexture, alpha/depth/stencil, fog, lighting,
 * blending); a software implementation of that is its own project and could not be checked against a real driver
 * from inside this one. If real pixels are ever wanted headlessly, this file is the single object to replace with
 * an OSMesa (or similar) shim - nothing else in the build knows the difference. */

#ifdef _WIN32
#include <windows.h>
#endif
#include <GL/gl.h>

#include <math.h>
#include <stdint.h>
#include <string.h>

#ifndef GL_BGR
#define GL_BGR 0x80E0
#endif
#ifndef GL_BGRA
#define GL_BGRA 0x80E1
#endif

/* ------------------------------------------------------------------ the shared fixed-function state
 * The matrix stacks, fog, the shade model, the clear colour, the viewport and the glGet family are gl_soft.c's too:
 * src/gl_fixed_state.inc, included in two halves around this file's GLState. */

#define GLFS_MATRICES 3             /* modelview, projection, texture */
#define GLFS_TEXTURE_MATRIX 2
#define GLFS_PART 1
#include "gl_fixed_state.inc"

/* ------------------------------------------------------------------ the state, the enables, the attribute stack */

typedef struct {
    GLenum caps[MAX_CAPS];
    int ncaps;
    float fog_color[4], fog_start, fog_end, fog_density;
    GLint fog_mode;
    GLenum shade;
    float clear[4];
    GLint viewport[4];
} GLState;

static GLState S = {
    { 0 }, 0,
    { 0.0f, 0.0f, 0.0f, 0.0f }, 0.0f, 1.0f, 1.0f,
    GL_EXP,
    GL_SMOOTH,
    { 0.0f, 0.0f, 0.0f, 0.0f },
    { 0, 0, 0, 0 }
};

static GLState g_attrib[ATTRIB_STACK];
static int g_attrib_top;

#undef GLFS_PART
#define GLFS_PART 2
#include "gl_fixed_state.inc"

void APIENTRY glEnable(GLenum cap) {
    if (cap_index(cap) >= 0 || S.ncaps >= MAX_CAPS) return;
    S.caps[S.ncaps++] = cap;
}

void APIENTRY glDisable(GLenum cap) {
    int i = cap_index(cap);
    if (i < 0) return;
    S.caps[i] = S.caps[--S.ncaps];
}

GLboolean APIENTRY glIsEnabled(GLenum cap) { return (GLboolean)(cap_index(cap) >= 0 ? GL_TRUE : GL_FALSE); }

/* The whole state goes on the stack whatever `mask` asks for: it is a handful of words, and the client only ever
 * pushes bits this struct covers (GL_ENABLE_BIT, GL_COLOR_BUFFER_BIT, GL_DEPTH_BUFFER_BIT, GL_VIEWPORT_BIT, ...). */
void APIENTRY glPushAttrib(GLbitfield mask) {
    (void)mask;
    if (g_attrib_top >= ATTRIB_STACK) return;
    g_attrib[g_attrib_top++] = S;
}

void APIENTRY glPopAttrib(void) {
    if (g_attrib_top <= 0) return;
    S = g_attrib[--g_attrib_top];
}

/* ------------------------------------------------------------------ the one-colour framebuffer */

static float g_fb[4];   /* what glReadPixels reports: the colour of the last glClear */

void APIENTRY glClear(GLbitfield mask) {
    if (mask & GL_COLOR_BUFFER_BIT) memcpy(g_fb, S.clear, sizeof g_fb);
}

/* Fills the caller's rectangle with the framebuffer colour, tightly packed. Every caller in the tree sets
 * GL_PACK_ALIGNMENT to 1 and asks for 4-byte pixels, for which packing makes no difference anyway. A format this
 * does not know is zero filled rather than left alone: never hand back uninitialised memory. */
void APIENTRY glReadPixels(GLint x, GLint y, GLsizei width, GLsizei height,
                           GLenum format, GLenum type, GLvoid *pixels) {
    unsigned char px[4], *p = (unsigned char *)pixels;
    size_t n = (size_t)(width > 0 ? width : 0) * (size_t)(height > 0 ? height : 0), bpp;
    (void)x; (void)y;
    if (!p || !n) return;
    px[0] = to_byte(g_fb[0]); px[1] = to_byte(g_fb[1]); px[2] = to_byte(g_fb[2]); px[3] = to_byte(g_fb[3]);
    switch (format) {
    case GL_RGBA: bpp = 4; break;
    case GL_RGB:  bpp = 3; break;
    case GL_BGRA: bpp = 4; { unsigned char t = px[0]; px[0] = px[2]; px[2] = t; } break;
    case GL_BGR:  bpp = 3; { unsigned char t = px[0]; px[0] = px[2]; px[2] = t; } break;
    default:      bpp = 0; break;
    }
    if (type != GL_UNSIGNED_BYTE) bpp = 0;
    if (!bpp) {   /* unknown packing: we cannot say what a pixel looks like, so say nothing at all, loudly */
        memset(p, 0, n * 4);
        return;
    }
    for (size_t i = 0; i < n; i++) memcpy(p + i * bpp, px, bpp);
}

/* ------------------------------------------------------------------ names */

static GLuint g_next_texture = 1, g_next_list = 1;
static GLuint g_bound_texture;

void APIENTRY glGenTextures(GLsizei n, GLuint *textures) {
    if (!textures) return;
    for (GLsizei i = 0; i < n; i++) textures[i] = g_next_texture++;
}

void APIENTRY glDeleteTextures(GLsizei n, const GLuint *textures) {
    if (!textures) return;
    for (GLsizei i = 0; i < n; i++) if (textures[i] == g_bound_texture) g_bound_texture = 0;
}

void APIENTRY glBindTexture(GLenum target, GLuint texture) { (void)target; g_bound_texture = texture; }

GLuint APIENTRY glGenLists(GLsizei range) {
    GLuint base;
    if (range <= 0) return 0;
    base = g_next_list;
    g_next_list += (GLuint)range;
    return base;
}

void APIENTRY glDeleteLists(GLuint list, GLsizei range) { (void)list; (void)range; }

/* ------------------------------------------------------------------ texture images and the proxy query */

/* GL_PROXY_TEXTURE_2D: every size is accepted (gl_fixed_state.inc's glGetTexLevelParameteriv answers it) */
void APIENTRY glTexImage2D(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height,
                           GLint border, GLenum format, GLenum type, const GLvoid *pixels) {
    (void)level; (void)internalformat; (void)border; (void)format; (void)type; (void)pixels;
    if (target == GL_PROXY_TEXTURE_2D) { g_proxy_w = (GLint)width; g_proxy_h = (GLint)height; }
}

/* ------------------------------------------------------------------ queries */

const GLubyte *APIENTRY glGetString(GLenum name) {
    switch (name) {
    case GL_VENDOR:     return (const GLubyte *)"SlopCraft";
    case GL_RENDERER:   return (const GLubyte *)"null GL (headless build, nothing is rasterised)";
    case GL_VERSION:    return (const GLubyte *)"1.1.0 SlopCraft headless";
    case GL_EXTENSIONS: return (const GLubyte *)"";
    default:            return (const GLubyte *)"";
    }
}

/* The answers that are this GL's own; the rest are gl_fixed_state.inc's. A stencil buffer is reported (8 bits) so
 * that render_mobs takes the path a desktop pixel format gives it; nothing is drawn through it. */
static int query_float(GLenum pname, float *out) {
    switch (pname) {
    case GL_STENCIL_BITS: out[0] = 8.0f; return 1;
    case GL_TEXTURE_BINDING_2D: out[0] = (float)g_bound_texture; return 1;
    default: return fixed_query_float(pname, out);
    }
}
