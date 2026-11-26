/* gl_soft.c - OpenGL 1.1 with a software rasteriser behind it: the GL a front end with no display server draws
 * through when there is no EGL to draw through instead.
 *
 * This is the third GL in the tree. The windowed builds link the system's driver; the headless build links
 * src/gl_null.c, which keeps real state and rasterises nothing; this file keeps the same state and then actually
 * fills pixels, so that a build with no display server and no GPU still has a picture to show. src/platform_tty.c
 * takes that picture and prints it as ANSI colour, but nothing here knows about terminals - glfb_pixels() hands
 * out an ordinary RGBA framebuffer and any front end could present it.
 *
 * It is the FALLBACK, not the first choice. src/gl_egl.c is the other implementation of src/gl_fb.h, and where
 * EGL exists it is preferred: Mesa's llvmpipe rasterises in software too, but it is a conformant GL doing it and
 * the client then gets the whole of GL rather than the subset below. This file is what "make tty" builds when
 * the EGL probe fails - always on Windows, where this tree has no Mesa and the bundled toolchain has no EGL -
 * and it is what the DRM front end's software path (-DSC_DRM_SOFT) scans out of a dumb buffer.
 *
 * Correctness and legibility come before speed: a terminal is a couple of hundred cells across, and there is no
 * binner. But the DRM front end fills a whole screen with it, so the span loop and the fragment stage also have a
 * vector form (four pixels, or four channels, in the lanes of a register: SSE2 on x86_64, NEON on arm64, RVV on
 * riscv64) that computes the same bits as the portable code, operation for operation; tests/test_gl_soft.c compares
 * the two pixel for pixel (the manual, ch. 16). What
 * is here is the ordinary fixed-function pipeline, once, in floats:
 *
 *   vertex stage   object -> eye (modelview) -> clip (projection); per-vertex lighting when GL_LIGHTING is on;
 *                  texture coordinates through each unit's texture matrix.
 *   primitives     glBegin/glEnd for points, lines, triangles, quads, strips, fans and polygons, and the same
 *                  set from client arrays (glDrawArrays, glDrawElements, glMultiDrawArrays, glInterleavedArrays).
 *                  Display lists record the immediate-mode calls and replay them.
 *   clipping       against the near plane only, which is the one that cannot be left to the scissor; the other
 *                  five are handled by clamping the screen bounding box and by rejecting whole triangles that
 *                  are outside one plane.
 *   raster         edge functions with the top-left fill rule, perspective-correct colour, texture coordinates
 *                  and eye-space depth (the barycentrics are divided by the interpolated 1/w), window depth
 *                  interpolated linearly, as GL does it.
 *   fragment       nearest or bilinear sampling of unit 0 and of the lightmap on unit 1, GL_MODULATE / GL_REPLACE
 *                  texture environment, fog, alpha test, depth test, depth and colour masks, blending.
 *
 * Not implemented, and the generated header leaves each one an inline no-op so it is visible at the call site:
 *
 *   mipmaps            glTexImage2D stores level 0 and drops the rest; a minifying filter samples the base level.
 *                      Distant terrain therefore shimmers, where a driver would have filtered it.
 *   the stencil buffer glGetIntegerv(GL_STENCIL_BITS) answers 0, so the client takes its no-stencil path (that is
 *                      what render_mobs already checks for) and glStencilFunc / glStencilOp are never reached.
 *   glTexGen           the eye-linear texture coordinate generation render_tile uses for the enchantment glint.
 *                      Glint quads are drawn with whatever texture coordinates their vertices carry.
 *   glPolygonMode      the GL_LINE debug pass in render_mobs draws filled instead of as a wireframe.
 *   glLogicOp          the GL_OR_REVERSE inversion gui.c uses for one highlight; it draws normally.
 *   specular lighting  GL_DIFFUSE and the light model ambient only, which is all RenderHelper ever sets.
 *   line width         lines are one pixel wide whatever glLineWidth asked for.
 *   accumulation, selection/feedback, evaluators, display list state other than geometry.
 *
 * Vertex buffer objects are absent on purpose rather than by omission: glfb_proc resolves glActiveTexture,
 * glClientActiveTexture and glMultiDrawArrays and nothing else, so the chunk renderer takes its client-array path
 * and no geometry is ever copied into a buffer this file would then have to manage. The lightmap still goes onto
 * texture unit 1, which is the path the windowed build takes.
 *
 * Coordinates: the colour buffer's row 0 is the BOTTOM row, as OpenGL has it, so glReadPixels is a straight copy
 * and the existing screenshot code needs no special case. Front ends flip it themselves if they draw top-down. */

#ifdef _WIN32
#include <windows.h>
#endif
#include <GL/gl.h>

#include "gl_fb.h"
#include "cpu.h"        /* the vector fragment path */
#include "compat.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Every float operation rounded on its own, so that the vector path (one lane per channel or per pixel, the same
 * operations in the same order) and the scalar one compute the same bits whatever -march a build is given. */
#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#endif

#ifndef GL_BGR
#define GL_BGR 0x80E0
#endif
#ifndef GL_BGRA
#define GL_BGRA 0x80E1
#endif
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif
#define SC_TEXTURE0 0x84C0
#define SC_MAX_TEXTURE_UNITS 0x84E2     /* GL_MAX_TEXTURE_UNITS_ARB, not in the 1.1 header */

enum { UNITS = 2 };             /* unit 0 is the atlas, unit 1 the lightmap; the client uses no more */
enum { MAX_LIGHTS = 8 };

/* ================================================================= matrices
 * Four stacks: modelview, projection and one texture matrix per unit, because glMatrixMode(GL_TEXTURE) names the
 * active unit's matrix and the chunk renderer relies on that for the lightmap's 1/256 scale. */

static int g_active_unit, g_client_unit;

/* The stacks, glMatrixMode and the glLoad / glMult / glPush / glPop / glTranslate / glRotate / glScale / glOrtho /
 * glFrustum that act on them are gl_null.c's too: src/gl_fixed_state.inc, included in two halves (the second after
 * GLState below). */
#define GLFS_MATRICES (2 + UNITS)
#define GLFS_TEXTURE_MATRIX (2 + g_active_unit)
#define GLFS_PART 1
#include "gl_fixed_state.inc"

/* out = m * v, column major */
static void mat_xform(float *out, const float *m, const float *v) {
    for (int row = 0; row < 4; row++)
        out[row] = m[row] * v[0] + m[4 + row] * v[1] + m[8 + row] * v[2] + m[12 + row] * v[3];
}

/* ================================================================= state */

typedef struct {
    float diffuse[4], ambient[4], pos[4];   /* pos already in eye space, as GL stores it */
} Light;

typedef struct {
    GLenum caps[MAX_CAPS];
    int ncaps;
    int tex2d[UNITS];                       /* GL_TEXTURE_2D is per unit, so it is not in caps[] */
    GLuint bound[UNITS];
    GLint env_mode[UNITS];
    GLenum blend_s, blend_d;
    GLenum alpha_func; float alpha_ref;
    GLenum depth_func; int depth_mask;
    int color_mask[4];
    GLenum cull_face, front_face;
    GLenum shade;
    GLint fog_mode; float fog_color[4], fog_start, fog_end, fog_density;
    float clear[4], clear_depth;
    GLint viewport[4], scissor[4];
    float poly_factor, poly_units, line_width;
    float model_ambient[4];
    Light light[MAX_LIGHTS];
    GLenum color_material_mode;
} GLState;

static GLState S = {
    { 0 }, 0,
    { 0, 0 }, { 0, 0 }, { GL_MODULATE, GL_MODULATE },
    GL_ONE, GL_ZERO,
    GL_ALWAYS, 0.0f,
    GL_LESS, 1,
    { 1, 1, 1, 1 },
    GL_BACK, GL_CCW,
    GL_SMOOTH,
    GL_EXP, { 0.0f, 0.0f, 0.0f, 0.0f }, 0.0f, 1.0f, 1.0f,
    { 0.0f, 0.0f, 0.0f, 0.0f }, 1.0f,
    { 0, 0, 0, 0 }, { 0, 0, 0, 0 },
    0.0f, 0.0f, 1.0f,
    { 0.2f, 0.2f, 0.2f, 1.0f },
    { { { 0 }, { 0 }, { 0 } } },
    GL_AMBIENT_AND_DIFFUSE
};

/* glPushAttrib has to honour its mask, not save and restore everything: render_world pushes
 * GL_ENABLE_BIT | GL_LIGHTING_BIT | GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT around the sky, and restoring the
 * texture bindings along with it would put back whatever was bound before the sky for the whole rest of the frame
 * - which is exactly what left the terrain untextured until this was written properly. */
typedef struct { GLState s; GLbitfield mask; } AttribSave;
static AttribSave g_attrib[ATTRIB_STACK];
static int g_attrib_top;

#undef GLFS_PART
#define GLFS_PART 2
#include "gl_fixed_state.inc"

static int enabled(GLenum cap) { return cap_index(cap) >= 0; }

void APIENTRY glEnable(GLenum cap) {
    if (cap == GL_TEXTURE_2D) { S.tex2d[g_active_unit] = 1; return; }
    if (cap_index(cap) >= 0 || S.ncaps >= MAX_CAPS) return;
    S.caps[S.ncaps++] = cap;
}

void APIENTRY glDisable(GLenum cap) {
    int i;
    if (cap == GL_TEXTURE_2D) { S.tex2d[g_active_unit] = 0; return; }
    i = cap_index(cap);
    if (i < 0) return;
    S.caps[i] = S.caps[--S.ncaps];
}

GLboolean APIENTRY glIsEnabled(GLenum cap) {
    if (cap == GL_TEXTURE_2D) return (GLboolean)(S.tex2d[g_active_unit] ? GL_TRUE : GL_FALSE);
    return (GLboolean)(enabled(cap) ? GL_TRUE : GL_FALSE);
}

void APIENTRY glPushAttrib(GLbitfield mask) {
    if (g_attrib_top >= ATTRIB_STACK) return;
    g_attrib[g_attrib_top].s = S;
    g_attrib[g_attrib_top].mask = mask;
    g_attrib_top++;
}

/* Restores exactly the groups the matching glPushAttrib named. The enables all travel together under
 * GL_ENABLE_BIT rather than each following its own buffer's bit, which is a simplification: both callers in the
 * tree ask for GL_ENABLE_BIT alongside the buffer bits, so it never shows. */
void APIENTRY glPopAttrib(void) {
    const GLState *o;
    GLbitfield m;
    if (g_attrib_top <= 0) return;
    g_attrib_top--;
    o = &g_attrib[g_attrib_top].s;
    m = g_attrib[g_attrib_top].mask;
    if (m & GL_ENABLE_BIT) {
        memcpy(S.caps, o->caps, sizeof S.caps);
        S.ncaps = o->ncaps;
        memcpy(S.tex2d, o->tex2d, sizeof S.tex2d);
    }
    if (m & GL_COLOR_BUFFER_BIT) {
        S.blend_s = o->blend_s; S.blend_d = o->blend_d;
        S.alpha_func = o->alpha_func; S.alpha_ref = o->alpha_ref;
        memcpy(S.color_mask, o->color_mask, sizeof S.color_mask);
        memcpy(S.clear, o->clear, sizeof S.clear);
    }
    if (m & GL_DEPTH_BUFFER_BIT) {
        S.depth_func = o->depth_func; S.depth_mask = o->depth_mask; S.clear_depth = o->clear_depth;
    }
    if (m & GL_TEXTURE_BIT) {
        memcpy(S.bound, o->bound, sizeof S.bound);
        memcpy(S.env_mode, o->env_mode, sizeof S.env_mode);
    }
    if (m & GL_VIEWPORT_BIT) memcpy(S.viewport, o->viewport, sizeof S.viewport);
    if (m & GL_SCISSOR_BIT) memcpy(S.scissor, o->scissor, sizeof S.scissor);
    if (m & GL_FOG_BIT) {
        S.fog_mode = o->fog_mode; S.fog_start = o->fog_start; S.fog_end = o->fog_end;
        S.fog_density = o->fog_density;
        memcpy(S.fog_color, o->fog_color, sizeof S.fog_color);
    }
    if (m & GL_LIGHTING_BIT) {
        memcpy(S.light, o->light, sizeof S.light);
        memcpy(S.model_ambient, o->model_ambient, sizeof S.model_ambient);
        S.color_material_mode = o->color_material_mode;
        S.shade = o->shade;
    }
    if (m & GL_POLYGON_BIT) {
        S.cull_face = o->cull_face; S.front_face = o->front_face;
        S.poly_factor = o->poly_factor; S.poly_units = o->poly_units;
    }
    if (m & GL_LINE_BIT) S.line_width = o->line_width;
}

void APIENTRY glBlendFunc(GLenum s, GLenum d) { S.blend_s = s; S.blend_d = d; }
void APIENTRY glAlphaFunc(GLenum f, GLclampf ref) { S.alpha_func = f; S.alpha_ref = ref; }
void APIENTRY glDepthFunc(GLenum f) { S.depth_func = f; }
void APIENTRY glDepthMask(GLboolean f) { S.depth_mask = f ? 1 : 0; }
void APIENTRY glDepthRange(GLclampd n, GLclampd f) { (void)n; (void)f; }   /* always 0..1 here */
void APIENTRY glCullFace(GLenum m) { S.cull_face = m; }
void APIENTRY glFrontFace(GLenum m) { S.front_face = m; }
void APIENTRY glLineWidth(GLfloat w) { S.line_width = w; }
void APIENTRY glPolygonOffset(GLfloat factor, GLfloat units) { S.poly_factor = factor; S.poly_units = units; }
void APIENTRY glFinish(void) {}
void APIENTRY glFlush(void) {}
void APIENTRY glListBase(GLuint base) { (void)base; }

void APIENTRY glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a) {
    S.color_mask[0] = r ? 1 : 0; S.color_mask[1] = g ? 1 : 0;
    S.color_mask[2] = b ? 1 : 0; S.color_mask[3] = a ? 1 : 0;
}

void APIENTRY glColorMaterial(GLenum face, GLenum mode) { (void)face; S.color_material_mode = mode; }

/* GL_POSITION is transformed by the modelview in force when it is set, which is what RenderHelper relies on: it
 * rotates the matrix into the item's frame first and then places the two lights. */
void APIENTRY glLightfv(GLenum light, GLenum pname, const GLfloat *params) {
    int i = (int)(light - GL_LIGHT0);
    if (!params || i < 0 || i >= MAX_LIGHTS) return;
    switch (pname) {
    case GL_DIFFUSE: memcpy(S.light[i].diffuse, params, 4 * sizeof(float)); break;
    case GL_AMBIENT: memcpy(S.light[i].ambient, params, 4 * sizeof(float)); break;
    case GL_POSITION: mat_xform(S.light[i].pos, mat_of(0), params); break;
    default: break;
    }
}

void APIENTRY glLightf(GLenum light, GLenum pname, GLfloat param) { (void)light; (void)pname; (void)param; }

void APIENTRY glLightModelfv(GLenum pname, const GLfloat *params) {
    if (params && pname == GL_LIGHT_MODEL_AMBIENT) memcpy(S.model_ambient, params, sizeof S.model_ambient);
}

void APIENTRY glLightModelf(GLenum pname, GLfloat param) { (void)pname; (void)param; }
void APIENTRY glLightModeli(GLenum pname, GLint param) { (void)pname; (void)param; }
void APIENTRY glMaterialfv(GLenum f, GLenum p, const GLfloat *v) { (void)f; (void)p; (void)v; }
void APIENTRY glMaterialf(GLenum f, GLenum p, GLfloat v) { (void)f; (void)p; (void)v; }

void APIENTRY glScissor(GLint x, GLint y, GLsizei w, GLsizei h) {
    S.scissor[0] = x; S.scissor[1] = y; S.scissor[2] = (GLint)w; S.scissor[3] = (GLint)h;
}

/* ================================================================= the framebuffer */

static uint8_t *g_color;
static float *g_depth;
static int g_fb_w, g_fb_h;

void glfb_resize(int w, int h) {
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (w == g_fb_w && h == g_fb_h && g_color) return;
    free(g_color);
    free(g_depth);
    g_fb_w = w; g_fb_h = h;
    g_color = (uint8_t *)calloc((size_t)w * (size_t)h, 4);
    g_depth = (float *)malloc(sizeof(float) * (size_t)w * (size_t)h);
    if (g_depth) for (int i = 0; i < w * h; i++) g_depth[i] = 1.0f;
    /* A real context starts with the viewport and the scissor box covering the whole buffer. The client sets the
     * viewport itself every frame, so this only matters for whatever draws before the first glViewport - but a
     * zero viewport would collapse those triangles to nothing, which is a confusing way to find out. */
    if (S.viewport[2] <= 0 || S.viewport[3] <= 0) {
        S.viewport[0] = S.viewport[1] = 0;
        S.viewport[2] = w; S.viewport[3] = h;
        S.scissor[0] = S.scissor[1] = 0;
        S.scissor[2] = w; S.scissor[3] = h;
    }
}

const uint8_t *glfb_pixels(int *w, int *h) {
    if (w) *w = g_fb_w;
    if (h) *h = g_fb_h;
    return g_color;
}

void APIENTRY glClearDepth(GLclampd d) { S.clear_depth = (float)d; }

/* The scissor box intersected with the framebuffer, in pixels, as [x0, x1) x [y0, y1). */
static void clip_box(int *x0, int *y0, int *x1, int *y1) {
    *x0 = 0; *y0 = 0; *x1 = g_fb_w; *y1 = g_fb_h;
    if (!enabled(GL_SCISSOR_TEST)) return;
    if (S.scissor[0] > *x0) *x0 = S.scissor[0];
    if (S.scissor[1] > *y0) *y0 = S.scissor[1];
    if (S.scissor[0] + S.scissor[2] < *x1) *x1 = S.scissor[0] + S.scissor[2];
    if (S.scissor[1] + S.scissor[3] < *y1) *y1 = S.scissor[1] + S.scissor[3];
}

void APIENTRY glClear(GLbitfield mask) {
    int x0, y0, x1, y1;
    if (!g_color || !g_depth) return;
    clip_box(&x0, &y0, &x1, &y1);
    if (mask & GL_COLOR_BUFFER_BIT) {
        uint8_t px[4] = { to_byte(S.clear[0]), to_byte(S.clear[1]), to_byte(S.clear[2]), to_byte(S.clear[3]) };
        for (int y = y0; y < y1; y++) {
            uint8_t *row = g_color + ((size_t)y * (size_t)g_fb_w + (size_t)x0) * 4;
            for (int x = x0; x < x1; x++, row += 4) memcpy(row, px, 4);
        }
    }
    if (mask & GL_DEPTH_BUFFER_BIT) {
        float d = S.clear_depth < 0.0f ? 0.0f : S.clear_depth > 1.0f ? 1.0f : S.clear_depth;
        for (int y = y0; y < y1; y++) {
            float *row = g_depth + (size_t)y * (size_t)g_fb_w + (size_t)x0;
            for (int x = x0; x < x1; x++) *row++ = d;
        }
    }
}

/* ================================================================= textures */

typedef struct {
    int w, h;
    uint8_t *px;            /* RGBA, row 0 = the first row handed to glTexImage2D (GL's bottom row) */
    GLint min_filter, mag_filter, wrap_s, wrap_t;
    int used;
} Tex;

static Tex *g_tex;
static int g_tex_cap;
static GLuint g_next_texture = 1;
static GLint g_unpack_align = 4, g_pack_align = 4;

static Tex *tex_slot(GLuint name) {
    if (!name) return NULL;
    if ((int)name >= g_tex_cap) {
        int ncap = g_tex_cap ? g_tex_cap * 2 : 256;
        while ((int)name >= ncap) ncap *= 2;
        g_tex = (Tex *)realloc(g_tex, sizeof(Tex) * (size_t)ncap);
        if (!g_tex) { g_tex_cap = 0; return NULL; }
        memset(g_tex + g_tex_cap, 0, sizeof(Tex) * (size_t)(ncap - g_tex_cap));
        for (int i = g_tex_cap; i < ncap; i++) {
            g_tex[i].min_filter = GL_NEAREST_MIPMAP_LINEAR;
            g_tex[i].mag_filter = GL_LINEAR;
            g_tex[i].wrap_s = g_tex[i].wrap_t = GL_REPEAT;
        }
        g_tex_cap = ncap;
    }
    return &g_tex[name];
}

void APIENTRY glGenTextures(GLsizei n, GLuint *textures) {
    if (!textures) return;
    for (GLsizei i = 0; i < n; i++) {
        GLuint name = g_next_texture++;
        Tex *t = tex_slot(name);
        if (t) { free(t->px); memset(t, 0, sizeof *t); t->min_filter = GL_NEAREST_MIPMAP_LINEAR;
                 t->mag_filter = GL_LINEAR; t->wrap_s = t->wrap_t = GL_REPEAT; t->used = 1; }
        textures[i] = name;
    }
}

void APIENTRY glDeleteTextures(GLsizei n, const GLuint *textures) {
    if (!textures) return;
    for (GLsizei i = 0; i < n; i++) {
        Tex *t = tex_slot(textures[i]);
        if (t) { free(t->px); memset(t, 0, sizeof *t); }
        for (int u = 0; u < UNITS; u++) if (S.bound[u] == textures[i]) S.bound[u] = 0;
    }
}

void APIENTRY glBindTexture(GLenum target, GLuint texture) {
    if (target != GL_TEXTURE_2D) return;
    S.bound[g_active_unit] = texture;
    tex_slot(texture);
}

GLboolean APIENTRY glIsTexture(GLuint texture) {
    Tex *t = tex_slot(texture);
    return (GLboolean)(t && t->used ? GL_TRUE : GL_FALSE);
}

void APIENTRY glPixelStorei(GLenum pname, GLint param) {
    if (pname == GL_UNPACK_ALIGNMENT) g_unpack_align = param > 0 ? param : 1;
    else if (pname == GL_PACK_ALIGNMENT) g_pack_align = param > 0 ? param : 1;
}

/* How many bytes one source pixel of `format` occupies, 0 when this file cannot read it. */
static int src_bpp(GLenum format, GLenum type) {
    if (type != GL_UNSIGNED_BYTE) return 0;
    switch (format) {
    case GL_RGBA: case GL_BGRA: return 4;
    case GL_RGB:  case GL_BGR:  return 3;
    case GL_LUMINANCE_ALPHA:    return 2;
    case GL_LUMINANCE: case GL_ALPHA: return 1;
    default: return 0;
    }
}

static void read_texel(const uint8_t *s, GLenum format, uint8_t out[4]) {
    switch (format) {
    case GL_RGBA: out[0] = s[0]; out[1] = s[1]; out[2] = s[2]; out[3] = s[3]; break;
    case GL_BGRA: out[0] = s[2]; out[1] = s[1]; out[2] = s[0]; out[3] = s[3]; break;
    case GL_RGB:  out[0] = s[0]; out[1] = s[1]; out[2] = s[2]; out[3] = 255; break;
    case GL_BGR:  out[0] = s[2]; out[1] = s[1]; out[2] = s[0]; out[3] = 255; break;
    case GL_LUMINANCE_ALPHA: out[0] = out[1] = out[2] = s[0]; out[3] = s[1]; break;
    case GL_LUMINANCE: out[0] = out[1] = out[2] = s[0]; out[3] = 255; break;
    case GL_ALPHA: out[0] = out[1] = out[2] = 255; out[3] = s[0]; break;
    default: out[0] = out[1] = out[2] = out[3] = 255; break;
    }
}

void APIENTRY glTexImage2D(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height,
                           GLint border, GLenum format, GLenum type, const GLvoid *pixels) {
    (void)internalformat; (void)border;
    if (target == GL_PROXY_TEXTURE_2D) { g_proxy_w = (GLint)width; g_proxy_h = (GLint)height; return; }
    if (target != GL_TEXTURE_2D) return;
    Tex *t = tex_slot(S.bound[g_active_unit]);
    if (!t) return;
    if (level != 0) return;         /* no mipmaps: the base level is all this rasteriser samples */
    free(t->px);
    t->px = NULL;
    t->w = width > 0 ? (int)width : 0;
    t->h = height > 0 ? (int)height : 0;
    t->used = 1;
    if (t->w <= 0 || t->h <= 0) return;
    t->px = (uint8_t *)calloc((size_t)t->w * (size_t)t->h, 4);
    if (!t->px) { t->w = t->h = 0; return; }
    int bpp = src_bpp(format, type);
    if (!pixels || !bpp) {          /* a format we cannot read, or a null image: leave it transparent black */
        return;
    }
    size_t row_bytes = ((size_t)t->w * (size_t)bpp + (size_t)g_unpack_align - 1)
                       / (size_t)g_unpack_align * (size_t)g_unpack_align;
    const uint8_t *src = (const uint8_t *)pixels;
    for (int y = 0; y < t->h; y++)
        for (int x = 0; x < t->w; x++)
            read_texel(src + (size_t)y * row_bytes + (size_t)x * (size_t)bpp, format,
                       t->px + ((size_t)y * (size_t)t->w + (size_t)x) * 4);
}

void APIENTRY glTexSubImage2D(GLenum target, GLint level, GLint xoff, GLint yoff, GLsizei width, GLsizei height,
                              GLenum format, GLenum type, const GLvoid *pixels) {
    if (target != GL_TEXTURE_2D || level != 0) return;
    Tex *t = tex_slot(S.bound[g_active_unit]);
    int bpp = src_bpp(format, type);
    if (!t || !t->px || !pixels || !bpp) return;
    size_t row_bytes = ((size_t)width * (size_t)bpp + (size_t)g_unpack_align - 1)
                       / (size_t)g_unpack_align * (size_t)g_unpack_align;
    const uint8_t *src = (const uint8_t *)pixels;
    for (int y = 0; y < (int)height; y++) {
        int ty = yoff + y;
        if (ty < 0 || ty >= t->h) continue;
        for (int x = 0; x < (int)width; x++) {
            int tx = xoff + x;
            if (tx < 0 || tx >= t->w) continue;
            read_texel(src + (size_t)y * row_bytes + (size_t)x * (size_t)bpp, format,
                       t->px + ((size_t)ty * (size_t)t->w + (size_t)tx) * 4);
        }
    }
}

void APIENTRY glTexParameteri(GLenum target, GLenum pname, GLint param) {
    Tex *t;
    if (target != GL_TEXTURE_2D) return;
    t = tex_slot(S.bound[g_active_unit]);
    if (!t) return;
    switch (pname) {
    case GL_TEXTURE_MIN_FILTER: t->min_filter = param; break;
    case GL_TEXTURE_MAG_FILTER: t->mag_filter = param; break;
    case GL_TEXTURE_WRAP_S:     t->wrap_s = param; break;
    case GL_TEXTURE_WRAP_T:     t->wrap_t = param; break;
    default: break;
    }
}

void APIENTRY glTexParameterf(GLenum target, GLenum pname, GLfloat param) {
    glTexParameteri(target, pname, (GLint)param);
}

void APIENTRY glTexParameteriv(GLenum target, GLenum pname, const GLint *p) {
    if (p) glTexParameteri(target, pname, p[0]);
}

void APIENTRY glTexParameterfv(GLenum target, GLenum pname, const GLfloat *p) {
    if (p) glTexParameteri(target, pname, (GLint)p[0]);
}

void APIENTRY glGetTexImage(GLenum target, GLint level, GLenum format, GLenum type, GLvoid *pixels) {
    Tex *t;
    if (!pixels || target != GL_TEXTURE_2D || level != 0 || format != GL_RGBA || type != GL_UNSIGNED_BYTE) return;
    t = tex_slot(S.bound[g_active_unit]);
    if (!t || !t->px) return;
    memcpy(pixels, t->px, (size_t)t->w * (size_t)t->h * 4);
}

void APIENTRY glTexEnvi(GLenum target, GLenum pname, GLint param) {
    if (target == GL_TEXTURE_ENV && pname == GL_TEXTURE_ENV_MODE) S.env_mode[g_active_unit] = param;
}

void APIENTRY glTexEnvf(GLenum target, GLenum pname, GLfloat param) { glTexEnvi(target, pname, (GLint)param); }
void APIENTRY glTexEnvfv(GLenum t, GLenum p, const GLfloat *v) { if (v) glTexEnvi(t, p, (GLint)v[0]); }

static int wrap_coord(int i, int n, GLint mode) {
    if (mode == GL_REPEAT) {
        if (!(n & (n - 1))) return i & (n - 1);   /* a power of two (every texture the client makes): the same, no divide */
        i %= n;
        if (i < 0) i += n;
        return i;
    }
    return i < 0 ? 0 : i >= n ? n - 1 : i;   /* GL_CLAMP / GL_CLAMP_TO_EDGE */
}

/* (int)floorf(v) without the library call (x86_64 has no rounding instruction before SSE4.1, so floorf is a call
 * per texture coordinate): truncate, and step down where truncating went up. The same int wherever (int)floorf(v)
 * is defined; NaN and out-of-range values give what the conversion alone gives, as they did. */
static inline int ifloor(float v) {
    int i = (int)v;
    if ((float)i > v && i != INT_MIN) i--;
    return i;
}

/* Nearest or bilinear, base level only. `linear` follows the magnification filter, which is the only one a
 * rasteriser without mipmaps can honour meaningfully. */
static void tex_sample(const Tex *t, float s, float u, float out[4]) {
    int linear = (t->mag_filter == GL_LINEAR);
    if (!linear) {
        int x = wrap_coord(ifloor(s * (float)t->w), t->w, t->wrap_s);
        int y = wrap_coord(ifloor(u * (float)t->h), t->h, t->wrap_t);
        const uint8_t *p = t->px + ((size_t)y * (size_t)t->w + (size_t)x) * 4;
        for (int i = 0; i < 4; i++) out[i] = (float)p[i] * (1.0f / 255.0f);
        return;
    }
    float fx = s * (float)t->w - 0.5f, fy = u * (float)t->h - 0.5f;
    int x0 = ifloor(fx), y0 = ifloor(fy);
    float ax = fx - (float)x0, ay = fy - (float)y0;
    int xs[2] = { wrap_coord(x0, t->w, t->wrap_s), wrap_coord(x0 + 1, t->w, t->wrap_s) };
    int ys[2] = { wrap_coord(y0, t->h, t->wrap_t), wrap_coord(y0 + 1, t->h, t->wrap_t) };
    for (int i = 0; i < 4; i++) {
        float c00 = (float)t->px[((size_t)ys[0] * (size_t)t->w + (size_t)xs[0]) * 4 + (size_t)i];
        float c10 = (float)t->px[((size_t)ys[0] * (size_t)t->w + (size_t)xs[1]) * 4 + (size_t)i];
        float c01 = (float)t->px[((size_t)ys[1] * (size_t)t->w + (size_t)xs[0]) * 4 + (size_t)i];
        float c11 = (float)t->px[((size_t)ys[1] * (size_t)t->w + (size_t)xs[1]) * 4 + (size_t)i];
        out[i] = ((c00 * (1.0f - ax) + c10 * ax) * (1.0f - ay) + (c01 * (1.0f - ax) + c11 * ax) * ay) * (1.0f / 255.0f);
    }
}

/* ================================================================= the vertex, and the fragment pipeline */

typedef struct {
    float clip[4];          /* after the projection matrix */
    float eye[3];
    float r, g, b, a;
    float s[UNITS], t[UNITS];
} SV;

/* current immediate-mode attributes */
static float g_cur_color[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
static float g_cur_normal[3] = { 0.0f, 0.0f, 1.0f };
static float g_cur_tc[UNITS][4] = { { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f, 1.0f } };

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

/* GL_LIGHTING with GL_COLOR_MATERIAL(GL_AMBIENT_AND_DIFFUSE), diffuse only, which is exactly what
 * RenderHelper.enableStandardItemLighting sets up. The normal is taken through the modelview's upper 3x3 and
 * renormalised (the client enables GL_NORMALIZE, and its item transforms are uniform scales, so the difference
 * from the proper inverse transpose does not show). */
static void shade_vertex(const float *mv, SV *v) {
    float n[3], len;
    n[0] = mv[0] * g_cur_normal[0] + mv[4] * g_cur_normal[1] + mv[8] * g_cur_normal[2];
    n[1] = mv[1] * g_cur_normal[0] + mv[5] * g_cur_normal[1] + mv[9] * g_cur_normal[2];
    n[2] = mv[2] * g_cur_normal[0] + mv[6] * g_cur_normal[1] + mv[10] * g_cur_normal[2];
    len = (float)sqrt((double)(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]));
    if (len > 1e-8f) { n[0] /= len; n[1] /= len; n[2] /= len; }
    float acc[3];
    for (int i = 0; i < 3; i++) acc[i] = S.model_ambient[i] * g_cur_color[i];
    for (int li = 0; li < MAX_LIGHTS; li++) {
        if (!enabled((GLenum)(GL_LIGHT0 + li))) continue;
        const Light *L = &S.light[li];
        float d[3] = { L->pos[0], L->pos[1], L->pos[2] }, dl;
        if (L->pos[3] != 0.0f) { d[0] -= v->eye[0]; d[1] -= v->eye[1]; d[2] -= v->eye[2]; }
        dl = (float)sqrt((double)(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]));
        if (dl <= 1e-8f) continue;
        float ndl = (n[0] * d[0] + n[1] * d[1] + n[2] * d[2]) / dl;
        if (ndl <= 0.0f) { for (int i = 0; i < 3; i++) acc[i] += L->ambient[i] * g_cur_color[i]; continue; }
        for (int i = 0; i < 3; i++) acc[i] += (L->ambient[i] + L->diffuse[i] * ndl) * g_cur_color[i];
    }
    v->r = clampf(acc[0], 0.0f, 1.0f);
    v->g = clampf(acc[1], 0.0f, 1.0f);
    v->b = clampf(acc[2], 0.0f, 1.0f);
    v->a = g_cur_color[3];
}

/* object coordinates + the current attributes -> a clip-space vertex */
static void make_vertex(SV *v, float x, float y, float z, float w) {
    const float *mv = mat_of(0), *pr = mat_of(1);
    float obj[4] = { x, y, z, w }, eye[4];
    mat_xform(eye, mv, obj);
    v->eye[0] = eye[0]; v->eye[1] = eye[1]; v->eye[2] = eye[2];
    mat_xform(v->clip, pr, eye);
    if (enabled(GL_LIGHTING)) {
        shade_vertex(mv, v);
    } else {
        v->r = g_cur_color[0]; v->g = g_cur_color[1]; v->b = g_cur_color[2]; v->a = g_cur_color[3];
    }
    for (int u = 0; u < UNITS; u++) {
        float out[4];
        mat_xform(out, mat_of(2 + u), g_cur_tc[u]);
        v->s[u] = out[0]; v->t[u] = out[1];
    }
}

static float fog_factor(float eye_z) {
    float d = eye_z < 0.0f ? -eye_z : eye_z, f;
    switch (S.fog_mode) {
    case GL_LINEAR:
        f = (S.fog_end - d) / (S.fog_end - S.fog_start != 0.0f ? S.fog_end - S.fog_start : 1.0f);
        break;
    case GL_EXP2: f = (float)exp(-(double)(S.fog_density * d) * (double)(S.fog_density * d)); break;
    default:      f = (float)exp(-(double)(S.fog_density * d)); break;
    }
    return clampf(f, 0.0f, 1.0f);
}

static int depth_pass(float src, float dst) {
    switch (S.depth_func) {
    case GL_NEVER:    return 0;
    case GL_LESS:     return src < dst;
    case GL_EQUAL:    return src == dst;
    case GL_LEQUAL:   return src <= dst;
    case GL_GREATER:  return src > dst;
    case GL_NOTEQUAL: return src != dst;
    case GL_GEQUAL:   return src >= dst;
    default:          return 1;
    }
}

static int alpha_pass(float a) {
    switch (S.alpha_func) {
    case GL_NEVER:    return 0;
    case GL_LESS:     return a < S.alpha_ref;
    case GL_EQUAL:    return a == S.alpha_ref;
    case GL_LEQUAL:   return a <= S.alpha_ref;
    case GL_GREATER:  return a > S.alpha_ref;
    case GL_NOTEQUAL: return a != S.alpha_ref;
    case GL_GEQUAL:   return a >= S.alpha_ref;
    default:          return 1;
    }
}

/* One blend factor, per channel; `i` is the channel, src / dst the two colours. */
static float blend_factor(GLenum f, int i, const float *src, const float *dst) {
    switch (f) {
    case GL_ZERO: return 0.0f;
    case GL_ONE: return 1.0f;
    case GL_SRC_COLOR: return src[i];
    case GL_ONE_MINUS_SRC_COLOR: return 1.0f - src[i];
    case GL_DST_COLOR: return dst[i];
    case GL_ONE_MINUS_DST_COLOR: return 1.0f - dst[i];
    case GL_SRC_ALPHA: return src[3];
    case GL_ONE_MINUS_SRC_ALPHA: return 1.0f - src[3];
    case GL_DST_ALPHA: return dst[3];
    case GL_ONE_MINUS_DST_ALPHA: return 1.0f - dst[3];
    case GL_SRC_ALPHA_SATURATE: { float m = 1.0f - dst[3]; return i == 3 ? 1.0f : (src[3] < m ? src[3] : m); }
    default: return 1.0f;
    }
}

/* What the fragment stage needs to know about the GL state, looked up once per primitive rather than once per
 * fragment (glEnable's caps are a list, and a fragment asked it four times): nothing a primitive draws can change
 * any of it. */
typedef struct {
    const Tex *tex[UNITS];  /* the unit's texture, NULL when the unit is off or has nothing bound */
    int replace[UNITS];     /* GL_REPLACE (else GL_MODULATE) */
    int fog, alpha_test, depth_test, blend;
    int simd;               /* the vector path: SSE2, NEON or RVV (cpu.h) */
} FragState;

static void frag_setup(FragState *fs) {
    for (int u = 0; u < UNITS; u++) {
        Tex *t = S.tex2d[u] ? tex_slot(S.bound[u]) : NULL;
        fs->tex[u] = t && t->px ? t : NULL;
        fs->replace[u] = S.env_mode[u] == GL_REPLACE;
    }
    fs->fog = enabled(GL_FOG);
    fs->alpha_test = enabled(GL_ALPHA_TEST);
    fs->depth_test = enabled(GL_DEPTH_TEST);
    fs->blend = enabled(GL_BLEND);
#if SC_X86_SIMD
    fs->simd = (cpu_features() & CPU_SSE2) != 0;
#elif SC_NEON
    fs->simd = (cpu_features() & CPU_NEON) != 0;
#elif SC_RVV
    fs->simd = (cpu_features() & CPU_RVV) != 0;
#else
    fs->simd = 0;
#endif
}

/* Texture, fog, alpha test, depth test, blend, the two masks. (x, y) is a pixel inside the clip box. */
static void shade_fragment(const FragState *fs, int x, int y, float depth, const float *color, const float st[UNITS][2],
                           float eye_z) {
    float c[4] = { color[0], color[1], color[2], color[3] };
    size_t idx = (size_t)y * (size_t)g_fb_w + (size_t)x;
    /* The depth test first: it and the alpha test only ever discard, and nothing between them writes, so taking it
     * before the texture lookups changes nothing but the work an occluded fragment costs. */
    if (fs->depth_test && !depth_pass(depth, g_depth[idx])) return;

    for (int u = 0; u < UNITS; u++) {
        float tc[4];
        if (!fs->tex[u]) continue;
        tex_sample(fs->tex[u], st[u][0], st[u][1], tc);
        if (fs->replace[u]) {
            c[0] = tc[0]; c[1] = tc[1]; c[2] = tc[2]; c[3] = tc[3];
        } else {                      /* GL_MODULATE, and anything else this file does not model */
            for (int i = 0; i < 4; i++) c[i] *= tc[i];
        }
    }
    if (fs->fog) {
        float f = fog_factor(eye_z);
        for (int i = 0; i < 3; i++) c[i] = c[i] * f + S.fog_color[i] * (1.0f - f);
    }
    if (fs->alpha_test && !alpha_pass(c[3])) return;

    uint8_t *px = g_color + idx * 4;
    if (fs->blend) {
        float dst[4];
        for (int i = 0; i < 4; i++) dst[i] = (float)px[i] * (1.0f / 255.0f);
        for (int i = 0; i < 4; i++) {
            float v = c[i] * blend_factor(S.blend_s, i, c, dst) + dst[i] * blend_factor(S.blend_d, i, c, dst);
            c[i] = clampf(v, 0.0f, 1.0f);
        }
    }
    for (int i = 0; i < 4; i++) if (S.color_mask[i]) px[i] = to_byte(c[i]);
    if (S.depth_mask) g_depth[idx] = depth;
}

#if SC_X86_SIMD || SC_NEON || SC_RVV
/* The same fragment stage with the four channels in the four lanes of a vector register, and the span loop below with
 * four pixels in them: every step is the same operation on each channel (or, for fog, on the first three), or on each
 * pixel, so doing them side by side rounds each one exactly as the scalar code does - tests/test_gl_soft.c draws
 * scenes both ways and compares every pixel and depth.
 *
 * The two loops are written once, against the few four-lane operations below (V4: four floats; M4: the lane mask a
 * comparison gives), which each architecture spells in its own instructions:
 *   x86_64   SSE2, which every x86_64 CPU has;
 *   arm64    NEON, which every arm64 CPU has;
 *   riscv64  RVV at a vector length of 4 (the V extension guarantees 128-bit registers, so four floats always fit),
 *            compiled for V function by function (CPU_RVV_TARGET) and only called where cpu_features() has it.
 * The rules that keep the three bit-identical to the scalar code and to each other:
 *   - v4_min(a, b) is a < b ? a : b and v4_max(a, b) is a > b ? a : b, operand order and all, which is what MINPS
 *     and MAXPS do and what clampf's comparisons do with a NaN; NEON's FMIN/FMAX and RVV's vfmin/vfmax treat a NaN
 *     differently, so on those two they are a compare and a select;
 *   - the "not less than" style comparisons (m4_nlt, m4_ngt) are true for a NaN, as the scalar code's negated
 *     comparisons are;
 *   - v4_rgba8 is to_byte on each lane, NaN included (0).
 * V4_FN marks the helpers and V4_TARGET the two loops: on riscv64 both carry the V target attribute. */
#if SC_X86_SIMD
#include <immintrin.h>
typedef __m128 V4;
typedef __m128 M4;
#define V4_TARGET
#define V4_FN static inline
V4_FN V4 v4_set1(float f) { return _mm_set1_ps(f); }
V4_FN V4 v4_setr(float a, float b, float c, float d) { return _mm_setr_ps(a, b, c, d); }
V4_FN V4 v4_load(const float *p) { return _mm_loadu_ps(p); }
V4_FN void v4_store(float *p, V4 v) { _mm_storeu_ps(p, v); }
V4_FN V4 v4_add(V4 a, V4 b) { return _mm_add_ps(a, b); }
V4_FN V4 v4_sub(V4 a, V4 b) { return _mm_sub_ps(a, b); }
V4_FN V4 v4_mul(V4 a, V4 b) { return _mm_mul_ps(a, b); }
V4_FN V4 v4_div(V4 a, V4 b) { return _mm_div_ps(a, b); }
V4_FN V4 v4_min(V4 a, V4 b) { return _mm_min_ps(a, b); }
V4_FN V4 v4_max(V4 a, V4 b) { return _mm_max_ps(a, b); }
V4_FN M4 m4_eq(V4 a, V4 b) { return _mm_cmpeq_ps(a, b); }
V4_FN M4 m4_ne(V4 a, V4 b) { return _mm_cmpneq_ps(a, b); }
V4_FN M4 m4_nlt(V4 a, V4 b) { return _mm_cmpnlt_ps(a, b); }
V4_FN M4 m4_ngt(V4 a, V4 b) { return _mm_cmpngt_ps(a, b); }
V4_FN M4 m4_and(M4 a, M4 b) { return _mm_and_ps(a, b); }
V4_FN M4 m4_andnot(M4 a, M4 b) { return _mm_andnot_ps(b, a); }   /* a and not b */
V4_FN int m4_bits(M4 m) { return _mm_movemask_ps(m); }
V4_FN M4 m4_rgb(void) { return _mm_castsi128_ps(_mm_setr_epi32(-1, -1, -1, 0)); }
V4_FN V4 v4_sel(M4 m, V4 a, V4 b) { return _mm_or_ps(_mm_and_ps(m, a), _mm_andnot_ps(m, b)); }
V4_FN V4 v4_splat3(V4 v) { return _mm_shuffle_ps(v, v, 0xFF); }
V4_FN float v4_lane3(V4 v) { return _mm_cvtss_f32(_mm_shuffle_ps(v, v, 0xFF)); }
/* four bytes to four floats 0..255 */
V4_FN V4 v4_texel(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    __m128i z = _mm_setzero_si128(), b = _mm_cvtsi32_si128((int)v);
    return _mm_cvtepi32_ps(_mm_unpacklo_epi16(_mm_unpacklo_epi8(b, z), z));
}
/* to_byte on each lane, packed RGBA: (v * 255 + 0.5) truncated inside (0, 1), 0 at or below (and for a NaN, whose
 * conversion's low byte is 0), 255 at or above */
V4_FN uint32_t v4_rgba8(V4 c) {
    __m128 le0 = _mm_cmple_ps(c, _mm_setzero_ps()), ge1 = _mm_cmpge_ps(c, _mm_set1_ps(1.0f));
    __m128i b = _mm_cvttps_epi32(_mm_add_ps(_mm_mul_ps(c, _mm_set1_ps(255.0f)), _mm_set1_ps(0.5f)));
    b = _mm_and_si128(b, _mm_set1_epi32(0xFF));
    b = _mm_andnot_si128(_mm_castps_si128(le0), b);
    b = _mm_or_si128(_mm_andnot_si128(_mm_castps_si128(le0), _mm_and_si128(_mm_castps_si128(ge1), _mm_set1_epi32(0xFF))),
                     _mm_andnot_si128(_mm_castps_si128(ge1), b));
    b = _mm_packs_epi32(b, b);
    return (uint32_t)_mm_cvtsi128_si32(_mm_packus_epi16(b, b));
}
/* channel ch (0 R .. 3 A) of four packed RGBA pixels, as four floats 0..255 */
V4_FN V4 v4_chan(const uint32_t *p, int ch) {
    __m128i v = _mm_loadu_si128((const __m128i *)(const void *)p), ff = _mm_set1_epi32(0xFF);
    switch (ch) {
    case 0: return _mm_cvtepi32_ps(_mm_and_si128(v, ff));
    case 1: return _mm_cvtepi32_ps(_mm_and_si128(_mm_srli_epi32(v, 8), ff));
    case 2: return _mm_cvtepi32_ps(_mm_and_si128(_mm_srli_epi32(v, 16), ff));
    default: return _mm_cvtepi32_ps(_mm_srli_epi32(v, 24));
    }
}

#elif SC_NEON
#include <arm_neon.h>
typedef float32x4_t V4;
typedef uint32x4_t M4;
#define V4_TARGET
#define V4_FN static inline
V4_FN V4 v4_set1(float f) { return vdupq_n_f32(f); }
V4_FN V4 v4_setr(float a, float b, float c, float d) { float t[4] = {a, b, c, d}; return vld1q_f32(t); }
V4_FN V4 v4_load(const float *p) { return vld1q_f32(p); }
V4_FN void v4_store(float *p, V4 v) { vst1q_f32(p, v); }
V4_FN V4 v4_add(V4 a, V4 b) { return vaddq_f32(a, b); }
V4_FN V4 v4_sub(V4 a, V4 b) { return vsubq_f32(a, b); }
V4_FN V4 v4_mul(V4 a, V4 b) { return vmulq_f32(a, b); }
V4_FN V4 v4_div(V4 a, V4 b) { return vdivq_f32(a, b); }
V4_FN V4 v4_min(V4 a, V4 b) { return vbslq_f32(vcltq_f32(a, b), a, b); }
V4_FN V4 v4_max(V4 a, V4 b) { return vbslq_f32(vcgtq_f32(a, b), a, b); }
V4_FN M4 m4_eq(V4 a, V4 b) { return vceqq_f32(a, b); }
V4_FN M4 m4_ne(V4 a, V4 b) { return vmvnq_u32(vceqq_f32(a, b)); }
V4_FN M4 m4_nlt(V4 a, V4 b) { return vmvnq_u32(vcltq_f32(a, b)); }
V4_FN M4 m4_ngt(V4 a, V4 b) { return vmvnq_u32(vcgtq_f32(a, b)); }
V4_FN M4 m4_and(M4 a, M4 b) { return vandq_u32(a, b); }
V4_FN M4 m4_andnot(M4 a, M4 b) { return vbicq_u32(a, b); }
V4_FN int m4_bits(M4 m) {
    static const uint32_t weight[4] = {1, 2, 4, 8};
    return (int)vaddvq_u32(vandq_u32(m, vld1q_u32(weight)));
}
V4_FN M4 m4_rgb(void) { static const uint32_t rgb[4] = {~0u, ~0u, ~0u, 0}; return vld1q_u32(rgb); }
V4_FN V4 v4_sel(M4 m, V4 a, V4 b) { return vbslq_f32(m, a, b); }
V4_FN V4 v4_splat3(V4 v) { return vdupq_laneq_f32(v, 3); }
V4_FN float v4_lane3(V4 v) { return vgetq_lane_f32(v, 3); }
V4_FN V4 v4_texel(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    uint16x8_t w = vmovl_u8(vreinterpret_u8_u32(vdup_n_u32(v)));
    return vcvtq_f32_u32(vmovl_u16(vget_low_u16(w)));
}
/* FCVTZS truncates as CVTTPS2DQ does, and gives 0 for a NaN */
V4_FN uint32_t v4_rgba8(V4 c) {
    uint32x4_t le0 = vcleq_f32(c, vdupq_n_f32(0.0f)), ge1 = vcgeq_f32(c, vdupq_n_f32(1.0f));
    uint32x4_t b = vreinterpretq_u32_s32(vcvtq_s32_f32(vaddq_f32(vmulq_f32(c, vdupq_n_f32(255.0f)), vdupq_n_f32(0.5f))));
    b = vandq_u32(b, vdupq_n_u32(0xFF));
    b = vbicq_u32(vbslq_u32(ge1, vdupq_n_u32(0xFF), b), le0);
    uint16x4_t h = vmovn_u32(b);
    return vget_lane_u32(vreinterpret_u32_u8(vmovn_u16(vcombine_u16(h, h))), 0);
}
V4_FN V4 v4_chan(const uint32_t *p, int ch) {
    uint32x4_t v = vld1q_u32(p), ff = vdupq_n_u32(0xFF);
    switch (ch) {
    case 0: return vcvtq_f32_u32(vandq_u32(v, ff));
    case 1: return vcvtq_f32_u32(vandq_u32(vshrq_n_u32(v, 8), ff));
    case 2: return vcvtq_f32_u32(vandq_u32(vshrq_n_u32(v, 16), ff));
    default: return vcvtq_f32_u32(vshrq_n_u32(v, 24));
    }
}

#else /* SC_RVV */
#include <riscv_vector.h>
typedef vfloat32m1_t V4;
typedef vbool32_t M4;
#define V4_TARGET CPU_RVV_TARGET
#define V4_FN CPU_RVV_TARGET static inline
V4_FN V4 v4_set1(float f) { return __riscv_vfmv_v_f_f32m1(f, 4); }
V4_FN V4 v4_setr(float a, float b, float c, float d) { float t[4] = {a, b, c, d}; return __riscv_vle32_v_f32m1(t, 4); }
V4_FN V4 v4_load(const float *p) { return __riscv_vle32_v_f32m1(p, 4); }
V4_FN void v4_store(float *p, V4 v) { __riscv_vse32_v_f32m1(p, v, 4); }
V4_FN V4 v4_add(V4 a, V4 b) { return __riscv_vfadd_vv_f32m1(a, b, 4); }
V4_FN V4 v4_sub(V4 a, V4 b) { return __riscv_vfsub_vv_f32m1(a, b, 4); }
V4_FN V4 v4_mul(V4 a, V4 b) { return __riscv_vfmul_vv_f32m1(a, b, 4); }
V4_FN V4 v4_div(V4 a, V4 b) { return __riscv_vfdiv_vv_f32m1(a, b, 4); }
V4_FN V4 v4_sel(M4 m, V4 a, V4 b) { return __riscv_vmerge_vvm_f32m1(b, a, m, 4); }
V4_FN V4 v4_min(V4 a, V4 b) { return v4_sel(__riscv_vmflt_vv_f32m1_b32(a, b, 4), a, b); }
V4_FN V4 v4_max(V4 a, V4 b) { return v4_sel(__riscv_vmfgt_vv_f32m1_b32(a, b, 4), a, b); }
V4_FN M4 m4_eq(V4 a, V4 b) { return __riscv_vmfeq_vv_f32m1_b32(a, b, 4); }
V4_FN M4 m4_ne(V4 a, V4 b) { return __riscv_vmfne_vv_f32m1_b32(a, b, 4); }
V4_FN M4 m4_nlt(V4 a, V4 b) { return __riscv_vmnot_m_b32(__riscv_vmflt_vv_f32m1_b32(a, b, 4), 4); }
V4_FN M4 m4_ngt(V4 a, V4 b) { return __riscv_vmnot_m_b32(__riscv_vmfgt_vv_f32m1_b32(a, b, 4), 4); }
V4_FN M4 m4_and(M4 a, M4 b) { return __riscv_vmand_mm_b32(a, b, 4); }
V4_FN M4 m4_andnot(M4 a, M4 b) { return __riscv_vmandn_mm_b32(a, b, 4); }
/* the mask register's first byte: lanes 0-3 are its low four bits, the rest is tail */
V4_FN int m4_bits(M4 m) { uint8_t b[1]; __riscv_vsm_v_b32(b, m, 4); return b[0] & 15; }
V4_FN M4 m4_rgb(void) { return __riscv_vmsltu_vx_u32m1_b32(__riscv_vid_v_u32m1(4), 3, 4); }
V4_FN V4 v4_splat3(V4 v) { return __riscv_vrgather_vx_f32m1(v, 3, 4); }
V4_FN float v4_lane3(V4 v) { return __riscv_vfmv_f_s_f32m1_f32(__riscv_vslidedown_vx_f32m1(v, 3, 4)); }
V4_FN V4 v4_texel(const uint8_t *p) {
    return __riscv_vfcvt_f_xu_v_f32m1(__riscv_vzext_vf4_u32m1(__riscv_vle8_v_u8mf4(p, 4), 4), 4);
}
/* vfcvt_rtz truncates as CVTTPS2DQ does; a NaN, which it would turn into 0x7FFFFFFF, is made 0 first */
V4_FN uint32_t v4_rgba8(V4 c) {
    M4 le0 = __riscv_vmfle_vf_f32m1_b32(c, 0.0f, 4), ge1 = __riscv_vmfge_vf_f32m1_b32(c, 1.0f, 4);
    V4 t = __riscv_vfadd_vf_f32m1(__riscv_vfmul_vf_f32m1(c, 255.0f, 4), 0.5f, 4);
    vuint32m1_t b = __riscv_vand_vx_u32m1(__riscv_vreinterpret_v_i32m1_u32m1(__riscv_vfcvt_rtz_x_f_v_i32m1(t, 4)), 0xFF, 4);
    b = __riscv_vmerge_vxm_u32m1(b, 0, __riscv_vmfne_vv_f32m1_b32(c, c, 4), 4);
    b = __riscv_vmerge_vxm_u32m1(b, 0xFF, ge1, 4);
    b = __riscv_vmerge_vxm_u32m1(b, 0, le0, 4);
    uint8_t out[4];
    __riscv_vse8_v_u8mf4(out, __riscv_vncvt_x_x_w_u8mf4(__riscv_vncvt_x_x_w_u16mf2(b, 4), 4), 4);
    uint32_t v;
    memcpy(&v, out, 4);
    return v;
}
V4_FN V4 v4_chan(const uint32_t *p, int ch) {
    vuint32m1_t v = __riscv_vle32_v_u32m1(p, 4);
    if (ch) v = __riscv_vsrl_vx_u32m1(v, (size_t)(8 * ch), 4);
    return __riscv_vfcvt_f_xu_v_f32m1(__riscv_vand_vx_u32m1(v, 0xFF, 4), 4);
}
#endif

V4_FN V4 tex_sample_v4(const Tex *t, float s, float u) {
    const V4 k = v4_set1(1.0f / 255.0f);
    if (t->mag_filter != GL_LINEAR) {
        int x = wrap_coord(ifloor(s * (float)t->w), t->w, t->wrap_s);
        int y = wrap_coord(ifloor(u * (float)t->h), t->h, t->wrap_t);
        return v4_mul(v4_texel(t->px + ((size_t)y * (size_t)t->w + (size_t)x) * 4), k);
    }
    float fx = s * (float)t->w - 0.5f, fy = u * (float)t->h - 0.5f;
    int x0 = ifloor(fx), y0 = ifloor(fy);
    float ax = fx - (float)x0, ay = fy - (float)y0;
    int xs0 = wrap_coord(x0, t->w, t->wrap_s), xs1 = wrap_coord(x0 + 1, t->w, t->wrap_s);
    int ys0 = wrap_coord(y0, t->h, t->wrap_t), ys1 = wrap_coord(y0 + 1, t->h, t->wrap_t);
    V4 c00 = v4_texel(t->px + ((size_t)ys0 * (size_t)t->w + (size_t)xs0) * 4);
    V4 c10 = v4_texel(t->px + ((size_t)ys0 * (size_t)t->w + (size_t)xs1) * 4);
    V4 c01 = v4_texel(t->px + ((size_t)ys1 * (size_t)t->w + (size_t)xs0) * 4);
    V4 c11 = v4_texel(t->px + ((size_t)ys1 * (size_t)t->w + (size_t)xs1) * 4);
    V4 vax = v4_set1(ax), vay = v4_set1(ay), nax = v4_set1(1.0f - ax), nay = v4_set1(1.0f - ay);
    V4 r0 = v4_add(v4_mul(c00, nax), v4_mul(c10, vax));
    V4 r1 = v4_add(v4_mul(c01, nax), v4_mul(c11, vax));
    return v4_mul(v4_add(v4_mul(r0, nay), v4_mul(r1, vay)), k);
}

/* blend_factor for all four channels */
V4_FN V4 blend_factor_v4(GLenum f, V4 src, V4 dst) {
    const V4 one = v4_set1(1.0f);
    switch (f) {
    case GL_ZERO: return v4_set1(0.0f);
    case GL_ONE: return one;
    case GL_SRC_COLOR: return src;
    case GL_ONE_MINUS_SRC_COLOR: return v4_sub(one, src);
    case GL_DST_COLOR: return dst;
    case GL_ONE_MINUS_DST_COLOR: return v4_sub(one, dst);
    case GL_SRC_ALPHA: return v4_splat3(src);
    case GL_ONE_MINUS_SRC_ALPHA: return v4_sub(one, v4_splat3(src));
    case GL_DST_ALPHA: return v4_splat3(dst);
    case GL_ONE_MINUS_DST_ALPHA: return v4_sub(one, v4_splat3(dst));
    case GL_SRC_ALPHA_SATURATE: {
        float s3 = v4_lane3(src), m = 1.0f - v4_lane3(dst);
        return v4_setr(s3 < m ? s3 : m, s3 < m ? s3 : m, s3 < m ? s3 : m, 1.0f);
    }
    default: return one;
    }
}

V4_TARGET static void shade_v4(const FragState *fs, int x, int y, float depth, V4 c, const float st[UNITS][2], float eye_z) {
    size_t idx = (size_t)y * (size_t)g_fb_w + (size_t)x;
    /* The depth test first: it and the alpha test only ever discard, and nothing between them writes, so taking it
     * before the texture lookups changes nothing but the work an occluded fragment costs. */
    if (fs->depth_test && !depth_pass(depth, g_depth[idx])) return;
    for (int u = 0; u < UNITS; u++) {
        if (!fs->tex[u]) continue;
        V4 tc = tex_sample_v4(fs->tex[u], st[u][0], st[u][1]);
        c = fs->replace[u] ? tc : v4_mul(c, tc);
    }
    if (fs->fog) {
        float f = fog_factor(eye_z);
        V4 fogged = v4_add(v4_mul(c, v4_set1(f)), v4_mul(v4_load(S.fog_color), v4_set1(1.0f - f)));
        c = v4_sel(m4_rgb(), fogged, c);   /* alpha is not fogged */
    }
    if (fs->alpha_test && !alpha_pass(v4_lane3(c))) return;

    uint8_t *px = g_color + idx * 4;
    if (fs->blend) {
        V4 dst = v4_mul(v4_texel(px), v4_set1(1.0f / 255.0f));
        V4 v = v4_add(v4_mul(c, blend_factor_v4(S.blend_s, c, dst)), v4_mul(dst, blend_factor_v4(S.blend_d, c, dst)));
        /* clampf: max(0, v) and min(1, v) in this operand order keep a NaN, as the comparisons there do */
        c = v4_min(v4_set1(1.0f), v4_max(v4_set1(0.0f), v));
    }
    uint32_t out = v4_rgba8(c);
    if (S.color_mask[0] && S.color_mask[1] && S.color_mask[2] && S.color_mask[3]) memcpy(px, &out, 4);
    else for (int i = 0; i < 4; i++) if (S.color_mask[i]) px[i] = (uint8_t)(out >> (8 * i));
    if (S.depth_mask) g_depth[idx] = depth;
}

V4_TARGET static void shade_fragment_v4(const FragState *fs, int x, int y, float depth, const float *color,
                                        const float st[UNITS][2], float eye_z) {
    shade_v4(fs, x, y, depth, v4_load(color), st, eye_z);
}

/* ---- The fragment stage four PIXELS at a time (raster_span4's quads), each channel a V4 whose lane i is pixel i:
 * the per-pixel broadcasts and lane shuffles of shade_v4 go, and every value is still made by the operation
 * shade_v4 makes it with - the texel's bytes times 1/255, the bilinear weights in the same order, c * f +
 * fog * (1 - f), c * sfactor + dst * dfactor, the clamp, to_byte - so each lane is bit for bit the pixel shade_v4
 * (and the portable shade_fragment) writes; tests/test_gl_soft.c checks it. What is per pixel and not arithmetic -
 * the depth and alpha tests, the texel addresses, the exponential fogs' factor - stays scalar, per covered pixel
 * (the linear fog factor is four lanes, as its scalar operations are). Pixels are
 * independent (each test reads and each write lands on its own pixel), so taking four together changes nothing. */
typedef struct {
    int linear;
    uint32_t c00[4], c10[4], c01[4], c11[4];   /* the texels (one for nearest), packed RGBA */
    float ax[4], ay[4], nax[4], nay[4];         /* the bilinear weights: ax and 1 - ax as tex_sample_v4 has them */
} Tex4;

static void tex4_fetch(const Tex *t, const float *s4, const float *u4, int m, Tex4 *q) {
    q->linear = t->mag_filter == GL_LINEAR;
    for (int i = 0; i < 4; i++) {
        if (!(m >> i & 1)) {
            q->c00[i] = q->c10[i] = q->c01[i] = q->c11[i] = 0;
            q->ax[i] = q->ay[i] = q->nax[i] = q->nay[i] = 0.0f;
            continue;
        }
        float s = s4[i], u = u4[i];
        if (!q->linear) {
            int x = wrap_coord(ifloor(s * (float)t->w), t->w, t->wrap_s);
            int y = wrap_coord(ifloor(u * (float)t->h), t->h, t->wrap_t);
            memcpy(&q->c00[i], t->px + ((size_t)y * (size_t)t->w + (size_t)x) * 4, 4);
            continue;
        }
        float fx = s * (float)t->w - 0.5f, fy = u * (float)t->h - 0.5f;
        int x0 = ifloor(fx), y0 = ifloor(fy);
        float ax = fx - (float)x0, ay = fy - (float)y0;
        int xs0 = wrap_coord(x0, t->w, t->wrap_s), xs1 = wrap_coord(x0 + 1, t->w, t->wrap_s);
        int ys0 = wrap_coord(y0, t->h, t->wrap_t), ys1 = wrap_coord(y0 + 1, t->h, t->wrap_t);
        memcpy(&q->c00[i], t->px + ((size_t)ys0 * (size_t)t->w + (size_t)xs0) * 4, 4);
        memcpy(&q->c10[i], t->px + ((size_t)ys0 * (size_t)t->w + (size_t)xs1) * 4, 4);
        memcpy(&q->c01[i], t->px + ((size_t)ys1 * (size_t)t->w + (size_t)xs0) * 4, 4);
        memcpy(&q->c11[i], t->px + ((size_t)ys1 * (size_t)t->w + (size_t)xs1) * 4, 4);
        q->ax[i] = ax; q->ay[i] = ay; q->nax[i] = 1.0f - ax; q->nay[i] = 1.0f - ay;
    }
}

/* channel ch of the four samples: tex_sample_v4's arithmetic on that channel of each */
V4_FN V4 tex4_chan(const Tex4 *q, int ch) {
    const V4 k = v4_set1(1.0f / 255.0f);
    if (!q->linear) return v4_mul(v4_chan(q->c00, ch), k);
    V4 vax = v4_load(q->ax), vay = v4_load(q->ay), nax = v4_load(q->nax), nay = v4_load(q->nay);
    V4 r0 = v4_add(v4_mul(v4_chan(q->c00, ch), nax), v4_mul(v4_chan(q->c10, ch), vax));
    V4 r1 = v4_add(v4_mul(v4_chan(q->c01, ch), nax), v4_mul(v4_chan(q->c11, ch), vax));
    return v4_mul(v4_add(v4_mul(r0, nay), v4_mul(r1, vay)), k);
}

/* blend_factor_v4's factor for channel ch of four pixels: sc / sa the source's channel and alpha, dc / da the
 * destination's */
V4_FN V4 blend4(GLenum f, int ch, V4 sc, V4 sa, V4 dc, V4 da) {
    const V4 one = v4_set1(1.0f);
    switch (f) {
    case GL_ZERO: return v4_set1(0.0f);
    case GL_ONE: return one;
    case GL_SRC_COLOR: return sc;
    case GL_ONE_MINUS_SRC_COLOR: return v4_sub(one, sc);
    case GL_DST_COLOR: return dc;
    case GL_ONE_MINUS_DST_COLOR: return v4_sub(one, dc);
    case GL_SRC_ALPHA: return sa;
    case GL_ONE_MINUS_SRC_ALPHA: return v4_sub(one, sa);
    case GL_DST_ALPHA: return da;
    case GL_ONE_MINUS_DST_ALPHA: return v4_sub(one, da);
    case GL_SRC_ALPHA_SATURATE: return ch == 3 ? one : v4_min(sa, v4_sub(one, da));   /* s3 < m ? s3 : m */
    default: return one;
    }
}

/* the covered pixels m (bit i: x + i) of a quad: shade_v4 on each, four at a time */
V4_TARGET static void shade4(const FragState *fs, int x, int y, int m, const float *d4, V4 cr, V4 cg, V4 cb, V4 ca,
                             const float s4[UNITS][4], const float t4[UNITS][4], const float *ez4) {
    size_t idx = (size_t)y * (size_t)g_fb_w + (size_t)x;
    if (fs->depth_test)
        for (int i = 0; i < 4; i++)
            if (m >> i & 1 && !depth_pass(d4[i], g_depth[idx + (size_t)i])) m &= ~(1 << i);
    if (!m) return;
    for (int u = 0; u < UNITS; u++) {
        if (!fs->tex[u]) continue;
        Tex4 q;
        tex4_fetch(fs->tex[u], s4[u], t4[u], m, &q);
        V4 tr = tex4_chan(&q, 0), tg = tex4_chan(&q, 1), tb = tex4_chan(&q, 2), ta = tex4_chan(&q, 3);
        if (fs->replace[u]) { cr = tr; cg = tg; cb = tb; ca = ta; }
        else { cr = v4_mul(cr, tr); cg = v4_mul(cg, tg); cb = v4_mul(cb, tb); ca = v4_mul(ca, ta); }
    }
    if (fs->fog) {
        V4 f, nf;
        if (S.fog_mode == GL_LINEAR) {
            /* fog_factor's linear case in four lanes: |z| as eye_z < 0 ? -eye_z : eye_z (0 - z is -z for every z
             * below 0), the same division, and clampf as its two comparisons (so a NaN and a zero's sign come out as
             * there) */
            const V4 zero = v4_set1(0.0f), one = v4_set1(1.0f), ez = v4_load(ez4);
            float den = S.fog_end - S.fog_start != 0.0f ? S.fog_end - S.fog_start : 1.0f;
            V4 dist = v4_sel(m4_nlt(ez, zero), ez, v4_sub(zero, ez));
            V4 v = v4_div(v4_sub(v4_set1(S.fog_end), dist), v4_set1(den));
            v = v4_sel(m4_nlt(v, zero), v, zero);   /* v < 0 ? 0 : v */
            f = v4_sel(m4_ngt(v, one), v, one);     /* v > 1 ? 1 : v */
            nf = v4_sub(one, f);
        } else {
            float f4[4], nf4[4];
            for (int i = 0; i < 4; i++) { f4[i] = m >> i & 1 ? fog_factor(ez4[i]) : 1.0f; nf4[i] = 1.0f - f4[i]; }
            f = v4_load(f4); nf = v4_load(nf4);
        }
        cr = v4_add(v4_mul(cr, f), v4_mul(v4_set1(S.fog_color[0]), nf));
        cg = v4_add(v4_mul(cg, f), v4_mul(v4_set1(S.fog_color[1]), nf));
        cb = v4_add(v4_mul(cb, f), v4_mul(v4_set1(S.fog_color[2]), nf));
    }
    if (fs->alpha_test) {
        float a4[4];
        v4_store(a4, ca);
        for (int i = 0; i < 4; i++) if (m >> i & 1 && !alpha_pass(a4[i])) m &= ~(1 << i);
        if (!m) return;
    }
    uint8_t *px = g_color + idx * 4;
    if (fs->blend) {
        uint32_t dpx[4] = {0, 0, 0, 0};
        for (int i = 0; i < 4; i++) if (m >> i & 1) memcpy(&dpx[i], px + i * 4, 4);
        const V4 k = v4_set1(1.0f / 255.0f), zero = v4_set1(0.0f), one = v4_set1(1.0f);
        V4 dr = v4_mul(v4_chan(dpx, 0), k), dg = v4_mul(v4_chan(dpx, 1), k), db = v4_mul(v4_chan(dpx, 2), k),
           da = v4_mul(v4_chan(dpx, 3), k);
        GLenum bs = S.blend_s, bd = S.blend_d;
        V4 nr = v4_add(v4_mul(cr, blend4(bs, 0, cr, ca, dr, da)), v4_mul(dr, blend4(bd, 0, cr, ca, dr, da)));
        V4 ng = v4_add(v4_mul(cg, blend4(bs, 1, cg, ca, dg, da)), v4_mul(dg, blend4(bd, 1, cg, ca, dg, da)));
        V4 nb = v4_add(v4_mul(cb, blend4(bs, 2, cb, ca, db, da)), v4_mul(db, blend4(bd, 2, cb, ca, db, da)));
        V4 na = v4_add(v4_mul(ca, blend4(bs, 3, ca, ca, da, da)), v4_mul(da, blend4(bd, 3, ca, ca, da, da)));
        cr = v4_min(one, v4_max(zero, nr));
        cg = v4_min(one, v4_max(zero, ng));
        cb = v4_min(one, v4_max(zero, nb));
        ca = v4_min(one, v4_max(zero, na));
    }
    uint32_t r8 = v4_rgba8(cr), g8 = v4_rgba8(cg), b8 = v4_rgba8(cb), a8 = v4_rgba8(ca);
    int all = S.color_mask[0] && S.color_mask[1] && S.color_mask[2] && S.color_mask[3];
    for (int i = 0; i < 4; i++) {
        if (!(m >> i & 1)) continue;
        int sh = 8 * i;
        uint32_t out = (r8 >> sh & 0xFF) | (g8 >> sh & 0xFF) << 8 | (b8 >> sh & 0xFF) << 16 | (a8 >> sh & 0xFF) << 24;
        uint8_t *p = px + i * 4;
        if (all) memcpy(p, &out, 4);
        else for (int c = 0; c < 4; c++) if (S.color_mask[c]) p[c] = (uint8_t)(out >> (8 * c));
        if (S.depth_mask) g_depth[idx + (size_t)i] = d4[i];
    }
}

/* SC_SOFT_SOA=0: raster_span4 hands its pixels to shade_v4 one by one, as before the four-pixel stage (the measuring
 * arm) */
static int g_soa = -1;
#endif

/* SC_SOFT_FETCH=0: client arrays of the terrain's layout go through array_get like every other (array_vertex) */
static int g_fetch28 = -1;
static int env_on(const char *name) { const char *e = getenv(name); return !(e && !strcmp(e, "0")); }


/* one fragment, down whichever path frag_setup chose */
static void fragment(const FragState *fs, int x, int y, float depth, const float *color, const float st[UNITS][2],
                     float eye_z) {
#if SC_X86_SIMD || SC_NEON || SC_RVV
    if (fs->simd) { shade_fragment_v4(fs, x, y, depth, color, st, eye_z); return; }
#endif
    shade_fragment(fs, x, y, depth, color, st, eye_z);
}

/* ================================================================= triangle setup and rasterisation */

typedef struct { float x, y, z, iw, r, g, b, a, s[UNITS], t[UNITS], ez; } RV;   /* window space */

static void to_window(const SV *v, RV *o) {
    float iw = 1.0f / v->clip[3];
    o->x = (float)S.viewport[0] + (v->clip[0] * iw * 0.5f + 0.5f) * (float)S.viewport[2];
    o->y = (float)S.viewport[1] + (v->clip[1] * iw * 0.5f + 0.5f) * (float)S.viewport[3];
    o->z = v->clip[2] * iw * 0.5f + 0.5f;
    o->iw = iw;
    o->r = v->r * iw; o->g = v->g * iw; o->b = v->b * iw; o->a = v->a * iw;
    for (int u = 0; u < UNITS; u++) { o->s[u] = v->s[u] * iw; o->t[u] = v->t[u] * iw; }
    o->ez = v->eye[2] * iw;
}

/* A top or left edge, for the fill rule: shared edges are drawn by exactly one of the two triangles. */
static int top_left(float dx, float dy) { return dy > 0.0f || (dy == 0.0f && dx < 0.0f); }

/* What raster_tri works out once per triangle and the span loop reads: the edge functions, the fill rule, and the
 * attributes' deltas from v0 (see raster_tri for why deltas) */
typedef struct {
    float e0dx, e0dy, e1dx, e1dy, e2dx, e2dy;
    int tl0, tl1, tl2;
    float inv_area, zbias;
    float dz1, dz2, dw1, dw2, dr1, dr2, dg1, dg2, db1, db2, da1, da2, de1, de2;
    float ds1[UNITS], ds2[UNITS], dt1[UNITS], dt2[UNITS];
} TriSetup;

#if SC_X86_SIMD || SC_NEON || SC_RVV
/* raster_tri's loop four pixels at a time: the edge functions, the coverage and range tests and every interpolated
 * attribute are the same operations on each pixel, in four lanes. The tests are written as "not less than" and the
 * like so that a NaN passes them as it passes the scalar comparisons. The covered pixels then go to the fragment
 * stage together (shade4), or with SC_SOFT_SOA=0 one by one, left to right, to shade_v4. */
V4_TARGET static void raster_span4(const FragState *fs, const RV *v0, const RV *v1, const RV *v2, const TriSetup *d,
                                   int x0, int x1, int y0, int y1) {
    const V4 zero = v4_set1(0.0f), one = v4_set1(1.0f), half = v4_set1(0.5f);
    const V4 vinv = v4_set1(d->inv_area);
    const V4 e0y = v4_set1(d->e0dy), e1y = v4_set1(d->e1dy), e2y = v4_set1(d->e2dy);
    const V4 v1x = v4_set1(v1->x), v2x = v4_set1(v2->x), v0x = v4_set1(v0->x);
    const V4 lanes = v4_setr(0.0f, 1.0f, 2.0f, 3.0f);
    if (g_soa < 0) g_soa = env_on("SC_SOFT_SOA");
    const int soa = g_soa;
    /* the attributes' broadcasts, made once a triangle rather than once a quad (the same values) */
    typedef char units_are_two[UNITS == 2 ? 1 : -1];
    (void)sizeof(units_are_two);
#define HOIST(n, base, d1, d2) const V4 n##0 = v4_set1(base), n##1 = v4_set1(d1), n##2 = v4_set1(d2)
    HOIST(hz, v0->z, d->dz1, d->dz2);
    HOIST(hw, v0->iw, d->dw1, d->dw2);
    HOIST(hr, v0->r, d->dr1, d->dr2);
    HOIST(hg, v0->g, d->dg1, d->dg2);
    HOIST(hb, v0->b, d->db1, d->db2);
    HOIST(ha, v0->a, d->da1, d->da2);
    HOIST(he, v0->ez, d->de1, d->de2);
    HOIST(hs0, v0->s[0], d->ds1[0], d->ds2[0]);
    HOIST(ht0, v0->t[0], d->dt1[0], d->dt2[0]);
    HOIST(hs1, v0->s[1], d->ds1[1], d->ds2[1]);
    HOIST(ht1, v0->t[1], d->dt1[1], d->dt2[1]);
#undef HOIST
    const V4 zbias = v4_set1(d->zbias);
    for (int y = y0; y < y1; y++) {
        float py = (float)y + 0.5f;
        const V4 a0 = v4_set1(d->e0dx * (py - v1->y)), a1 = v4_set1(d->e1dx * (py - v2->y)),
                 a2 = v4_set1(d->e2dx * (py - v0->y));
        for (int x = x0; x < x1; x += 4) {
            /* (float)x + 0.5f for x .. x + 3: (float)(x + i) is exact, and so is adding i to (float)x */
            V4 px = v4_add(v4_add(v4_set1((float)x), lanes), half);
            V4 w0 = v4_sub(a0, v4_mul(e0y, v4_sub(px, v1x)));
            V4 w1 = v4_sub(a1, v4_mul(e1y, v4_sub(px, v2x)));
            V4 w2 = v4_sub(a2, v4_mul(e2y, v4_sub(px, v0x)));
            M4 in = m4_and(m4_and(m4_nlt(w0, zero), m4_nlt(w1, zero)), m4_nlt(w2, zero));
            if (!d->tl0) in = m4_andnot(in, m4_eq(w0, zero));
            if (!d->tl1) in = m4_andnot(in, m4_eq(w1, zero));
            if (!d->tl2) in = m4_andnot(in, m4_eq(w2, zero));
            int m = m4_bits(in) & (x1 - x >= 4 ? 15 : (1 << (x1 - x)) - 1);
            if (!m) continue;
            V4 b1 = v4_mul(w1, vinv), b2 = v4_mul(w2, vinv);
#define SPAN_LERP(base, d1, d2) v4_add(v4_add(v4_set1(base), v4_mul(b1, v4_set1(d1))), v4_mul(b2, v4_set1(d2)))
#define SPAN_LERP4(n) v4_add(v4_add(n##0, v4_mul(b1, n##1)), v4_mul(b2, n##2))
            V4 depth = v4_add(SPAN_LERP4(hz), zbias);
            V4 iw = SPAN_LERP4(hw);
            m &= m4_bits(m4_and(m4_and(m4_nlt(depth, zero), m4_ngt(depth, one)), m4_ne(iw, zero)));
            if (!m) continue;
            V4 rw = v4_div(one, iw);
            if (soa) {
                float s4[UNITS][4], t4[UNITS][4], ez4[4], d4[4];
                v4_store(s4[0], v4_mul(SPAN_LERP4(hs0), rw));
                v4_store(t4[0], v4_mul(SPAN_LERP4(ht0), rw));
                v4_store(s4[1], v4_mul(SPAN_LERP4(hs1), rw));
                v4_store(t4[1], v4_mul(SPAN_LERP4(ht1), rw));
                v4_store(ez4, v4_mul(SPAN_LERP4(he), rw));
                v4_store(d4, depth);
                shade4(fs, x, y, m, d4, v4_mul(SPAN_LERP4(hr), rw), v4_mul(SPAN_LERP4(hg), rw), v4_mul(SPAN_LERP4(hb), rw),
                       v4_mul(SPAN_LERP4(ha), rw), s4, t4, ez4);
                continue;
            }
            float c4[4][4], st4[UNITS][2][4], ez4[4], d4[4];   /* [channel or coordinate][pixel] */
            v4_store(c4[0], v4_mul(SPAN_LERP(v0->r, d->dr1, d->dr2), rw));
            v4_store(c4[1], v4_mul(SPAN_LERP(v0->g, d->dg1, d->dg2), rw));
            v4_store(c4[2], v4_mul(SPAN_LERP(v0->b, d->db1, d->db2), rw));
            v4_store(c4[3], v4_mul(SPAN_LERP(v0->a, d->da1, d->da2), rw));
            for (int u = 0; u < UNITS; u++) {
                v4_store(st4[u][0], v4_mul(SPAN_LERP(v0->s[u], d->ds1[u], d->ds2[u]), rw));
                v4_store(st4[u][1], v4_mul(SPAN_LERP(v0->t[u], d->dt1[u], d->dt2[u]), rw));
            }
            v4_store(ez4, v4_mul(SPAN_LERP(v0->ez, d->de1, d->de2), rw));
#undef SPAN_LERP
#undef SPAN_LERP4
            v4_store(d4, depth);
            for (; m; m &= m - 1) {
                int i = sc_ctz((unsigned)m);
                float st[UNITS][2];
                for (int u = 0; u < UNITS; u++) { st[u][0] = st4[u][0][i]; st[u][1] = st4[u][1][i]; }
                shade_v4(fs, x + i, y, d4[i], v4_setr(c4[0][i], c4[1][i], c4[2][i], c4[3][i]), (const float (*)[2])st, ez4[i]);
            }
        }
    }
}
#endif

static void raster_tri(const RV *v0, const RV *v1, const RV *v2) {
    int bx0, by0, bx1, by1;
    float area = (v1->x - v0->x) * (v2->y - v0->y) - (v2->x - v0->x) * (v1->y - v0->y);
    if (area == 0.0f) return;
    if (enabled(GL_CULL_FACE)) {
        int front = (area > 0.0f) == (S.front_face == GL_CCW);
        if (S.cull_face == GL_FRONT_AND_BACK) return;
        if (front ? S.cull_face == GL_FRONT : S.cull_face == GL_BACK) return;
    }
    if (area < 0.0f) { const RV *t = v1; v1 = v2; v2 = t; area = -area; }

    clip_box(&bx0, &by0, &bx1, &by1);
    float minx = v0->x, maxx = v0->x, miny = v0->y, maxy = v0->y;
    if (v1->x < minx) minx = v1->x;
    if (v1->x > maxx) maxx = v1->x;
    if (v2->x < minx) minx = v2->x;
    if (v2->x > maxx) maxx = v2->x;
    if (v1->y < miny) miny = v1->y;
    if (v1->y > maxy) maxy = v1->y;
    if (v2->y < miny) miny = v2->y;
    if (v2->y > maxy) maxy = v2->y;
    if (minx > (float)bx1 || maxx < (float)bx0 || miny > (float)by1 || maxy < (float)by0) return;
    int x0 = (int)floorf(minx), x1 = (int)ceilf(maxx), y0 = (int)floorf(miny), y1 = (int)ceilf(maxy);
    if (x0 < bx0) x0 = bx0;
    if (y0 < by0) y0 = by0;
    if (x1 > bx1) x1 = bx1;
    if (y1 > by1) y1 = by1;

    float e0dx = v2->x - v1->x, e0dy = v2->y - v1->y;
    float e1dx = v0->x - v2->x, e1dy = v0->y - v2->y;
    float e2dx = v1->x - v0->x, e2dy = v1->y - v0->y;
    int tl0 = top_left(e0dx, e0dy), tl1 = top_left(e1dx, e1dy), tl2 = top_left(e2dx, e2dy);
    float inv_area = 1.0f / area;
    /* GL adds the polygon offset in window depth units; without a real depth slope this is the constant term
     * only, which is what the client uses it for (pulling the block outline and the shadow off the surface). */
    float zbias = enabled(GL_POLYGON_OFFSET_FILL) ? S.poly_units * 1e-5f : 0.0f;
    FragState fs;
    frag_setup(&fs);

    /* Attributes are interpolated as v0 + b1*(v1 - v0) + b2*(v2 - v0) rather than b0*v0 + b1*v1 + b2*v2. The two
     * are the same in exact arithmetic, but not in floating point: b0 + b1 + b2 is only approximately 1, so the
     * three-term form varies by an ULP or so from pixel to pixel even when the attribute is the same at all three
     * vertices. For depth that is not cosmetic. The GUI draws overlapping quads that are all at exactly the same
     * z (the 2D projection puts every one of them at window depth 0.5), with GL_DEPTH_TEST on, GL_LEQUAL and
     * depth writes on; a real GL interpolates a constant exactly and every quad after the first passes. With the
     * three-term form a quad's depth lands one ULP above the 0.5 the quad underneath wrote at a scattering of
     * pixels, LEQUAL fails there, and the quad comes out as dithered noise - which is exactly what the survival
     * inventory's background panel did. The delta form reproduces a constant attribute bit for bit. */
    float dz1 = v1->z - v0->z, dz2 = v2->z - v0->z;
    float dw1 = v1->iw - v0->iw, dw2 = v2->iw - v0->iw;
    float dr1 = v1->r - v0->r, dr2 = v2->r - v0->r;
    float dg1 = v1->g - v0->g, dg2 = v2->g - v0->g;
    float db1 = v1->b - v0->b, db2 = v2->b - v0->b;
    float da1 = v1->a - v0->a, da2 = v2->a - v0->a;
    float de1 = v1->ez - v0->ez, de2 = v2->ez - v0->ez;
    float ds1[UNITS], ds2[UNITS], dt1[UNITS], dt2[UNITS];
    for (int u = 0; u < UNITS; u++) {
        ds1[u] = v1->s[u] - v0->s[u]; ds2[u] = v2->s[u] - v0->s[u];
        dt1[u] = v1->t[u] - v0->t[u]; dt2[u] = v2->t[u] - v0->t[u];
    }

#if SC_X86_SIMD || SC_NEON || SC_RVV
    if (fs.simd) {
        TriSetup d = {e0dx, e0dy, e1dx, e1dy, e2dx, e2dy, tl0, tl1, tl2, inv_area, zbias,
                      dz1, dz2, dw1, dw2, dr1, dr2, dg1, dg2, db1, db2, da1, da2, de1, de2, {0}, {0}, {0}, {0}};
        memcpy(d.ds1, ds1, sizeof ds1); memcpy(d.ds2, ds2, sizeof ds2);
        memcpy(d.dt1, dt1, sizeof dt1); memcpy(d.dt2, dt2, sizeof dt2);
        raster_span4(&fs, v0, v1, v2, &d, x0, x1, y0, y1);
        return;
    }
#endif
    for (int y = y0; y < y1; y++) {
        float py = (float)y + 0.5f;
        for (int x = x0; x < x1; x++) {
            float px = (float)x + 0.5f;
            float w0 = e0dx * (py - v1->y) - e0dy * (px - v1->x);
            float w1 = e1dx * (py - v2->y) - e1dy * (px - v2->x);
            float w2 = e2dx * (py - v0->y) - e2dy * (px - v0->x);
            if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f) continue;
            if ((w0 == 0.0f && !tl0) || (w1 == 0.0f && !tl1) || (w2 == 0.0f && !tl2)) continue;
            float b1 = w1 * inv_area, b2 = w2 * inv_area;
            float depth = v0->z + b1 * dz1 + b2 * dz2 + zbias;
            if (depth < 0.0f || depth > 1.0f) continue;
            float iw = v0->iw + b1 * dw1 + b2 * dw2;
            if (iw == 0.0f) continue;
            float rw = 1.0f / iw;
            float color[4], st[UNITS][2];
            color[0] = (v0->r + b1 * dr1 + b2 * dr2) * rw;
            color[1] = (v0->g + b1 * dg1 + b2 * dg2) * rw;
            color[2] = (v0->b + b1 * db1 + b2 * db2) * rw;
            color[3] = (v0->a + b1 * da1 + b2 * da2) * rw;
            for (int u = 0; u < UNITS; u++) {
                st[u][0] = (v0->s[u] + b1 * ds1[u] + b2 * ds2[u]) * rw;
                st[u][1] = (v0->t[u] + b1 * dt1[u] + b2 * dt2[u]) * rw;
            }
            fragment(&fs, x, y, depth, color, (const float (*)[2])st, (v0->ez + b1 * de1 + b2 * de2) * rw);
        }
    }
}

static void sv_lerp(SV *o, const SV *a, const SV *b, float f) {
    for (int i = 0; i < 4; i++) o->clip[i] = a->clip[i] + (b->clip[i] - a->clip[i]) * f;
    for (int i = 0; i < 3; i++) o->eye[i] = a->eye[i] + (b->eye[i] - a->eye[i]) * f;
    o->r = a->r + (b->r - a->r) * f;
    o->g = a->g + (b->g - a->g) * f;
    o->b = a->b + (b->b - a->b) * f;
    o->a = a->a + (b->a - a->a) * f;
    for (int u = 0; u < UNITS; u++) {
        o->s[u] = a->s[u] + (b->s[u] - a->s[u]) * f;
        o->t[u] = a->t[u] + (b->t[u] - a->t[u]) * f;
    }
}

/* Sutherland-Hodgman against the near plane (z + w >= 0), then fan the result. The far plane and the four sides
 * are left to the depth range check and the bounding box: neither can make a vertex's w cross zero, which is the
 * only thing that would turn the perspective divide into nonsense. */
static void clip_and_raster(const SV *a, const SV *b, const SV *c) {
    const SV *in[3] = { a, b, c };
    SV poly[8], out[8];
    int n = 0;
    float d[3];
    for (int i = 0; i < 3; i++) d[i] = in[i]->clip[2] + in[i]->clip[3];
    if (d[0] >= 0.0f && d[1] >= 0.0f && d[2] >= 0.0f) {
        RV r0, r1, r2;
        if (a->clip[3] <= 0.0f || b->clip[3] <= 0.0f || c->clip[3] <= 0.0f) return;
        to_window(a, &r0); to_window(b, &r1); to_window(c, &r2);
        raster_tri(&r0, &r1, &r2);
        return;
    }
    if (d[0] < 0.0f && d[1] < 0.0f && d[2] < 0.0f) return;
    for (int i = 0; i < 3; i++) {
        int j = (i + 1) % 3;
        if (d[i] >= 0.0f) out[n++] = *in[i];
        if ((d[i] >= 0.0f) != (d[j] >= 0.0f)) {
            float f = d[i] / (d[i] - d[j]);
            sv_lerp(&out[n++], in[i], in[j], f);
        }
    }
    memcpy(poly, out, sizeof(SV) * (size_t)n);
    for (int i = 2; i < n; i++) {
        RV r0, r1, r2;
        if (poly[0].clip[3] <= 0.0f || poly[i - 1].clip[3] <= 0.0f || poly[i].clip[3] <= 0.0f) continue;
        to_window(&poly[0], &r0); to_window(&poly[i - 1], &r1); to_window(&poly[i], &r2);
        raster_tri(&r0, &r1, &r2);
    }
}

/* A line, as two pixels-wide-ish segments would be overkill: Bresenham through the fragment pipeline, one pixel
 * wide, with depth and colour interpolated along it. */
static void draw_line(const SV *a, const SV *b) {
    RV p, q;
    int bx0, by0, bx1, by1;
    if (a->clip[2] + a->clip[3] < 0.0f || b->clip[2] + b->clip[3] < 0.0f) return;
    if (a->clip[3] <= 0.0f || b->clip[3] <= 0.0f) return;
    to_window(a, &p);
    to_window(b, &q);
    clip_box(&bx0, &by0, &bx1, &by1);
    float dx = q.x - p.x, dy = q.y - p.y;
    FragState fs;
    frag_setup(&fs);
    int steps = (int)(fabsf(dx) > fabsf(dy) ? fabsf(dx) : fabsf(dy));
    if (steps > 4096) steps = 4096;
    for (int i = 0; i <= steps; i++) {
        float f = steps ? (float)i / (float)steps : 0.0f;
        int x = (int)(p.x + dx * f), y = (int)(p.y + dy * f);
        if (x < bx0 || x >= bx1 || y < by0 || y >= by1) continue;
        float iw = p.iw + (q.iw - p.iw) * f;
        if (iw == 0.0f) continue;
        float rw = 1.0f / iw, color[4], st[UNITS][2];
        color[0] = (p.r + (q.r - p.r) * f) * rw;
        color[1] = (p.g + (q.g - p.g) * f) * rw;
        color[2] = (p.b + (q.b - p.b) * f) * rw;
        color[3] = (p.a + (q.a - p.a) * f) * rw;
        for (int u = 0; u < UNITS; u++) {
            st[u][0] = (p.s[u] + (q.s[u] - p.s[u]) * f) * rw;
            st[u][1] = (p.t[u] + (q.t[u] - p.t[u]) * f) * rw;
        }
        float depth = p.z + (q.z - p.z) * f;
        if (depth < 0.0f || depth > 1.0f) continue;
        fragment(&fs, x, y, depth, color, (const float (*)[2])st, (p.ez + (q.ez - p.ez) * f) * rw);
    }
}

static void draw_point(const SV *a) {
    RV p;
    int bx0, by0, bx1, by1, x, y;
    if (a->clip[3] <= 0.0f || a->clip[2] + a->clip[3] < 0.0f) return;
    to_window(a, &p);
    clip_box(&bx0, &by0, &bx1, &by1);
    x = (int)p.x; y = (int)p.y;
    if (x < bx0 || x >= bx1 || y < by0 || y >= by1) return;
    if (p.z < 0.0f || p.z > 1.0f) return;
    float rw = p.iw != 0.0f ? 1.0f / p.iw : 0.0f, color[4], st[UNITS][2];
    color[0] = p.r * rw; color[1] = p.g * rw; color[2] = p.b * rw; color[3] = p.a * rw;
    for (int u = 0; u < UNITS; u++) { st[u][0] = p.s[u] * rw; st[u][1] = p.t[u] * rw; }
    FragState fs;
    frag_setup(&fs);
    fragment(&fs, x, y, p.z, color, (const float (*)[2])st, p.ez * rw);
}

/* ================================================================= primitive assembly */

/* Primitives are emitted as soon as they are complete, so this holds only the vertices still waiting for one:
 * at most four, for a quad strip. */
static SV g_imm[4];
static int g_imm_n;
static int g_strip_parity;      /* GL_TRIANGLE_STRIP alternates winding; GL does, so this has to */
static GLenum g_prim;
static int g_in_begin;

static void emit_vertex(const SV *v) {
    if (!g_in_begin || !g_color) return;
    switch (g_prim) {
    case GL_POINTS: draw_point(v); return;
    case GL_LINES:
        if (g_imm_n == 0) { g_imm[g_imm_n++] = *v; return; }
        draw_line(&g_imm[0], v);
        g_imm_n = 0;
        return;
    case GL_LINE_STRIP: case GL_LINE_LOOP:
        if (g_imm_n == 0) { g_imm[0] = g_imm[1] = *v; g_imm_n = 2; return; }
        draw_line(&g_imm[1], v);
        g_imm[1] = *v;
        return;
    case GL_TRIANGLES:
        g_imm[g_imm_n++] = *v;
        if (g_imm_n == 3) { clip_and_raster(&g_imm[0], &g_imm[1], &g_imm[2]); g_imm_n = 0; }
        return;
    case GL_TRIANGLE_STRIP:
        if (g_imm_n < 2) { g_imm[g_imm_n++] = *v; return; }
        if (g_strip_parity) clip_and_raster(&g_imm[1], &g_imm[0], v);
        else clip_and_raster(&g_imm[0], &g_imm[1], v);
        g_strip_parity ^= 1;
        g_imm[0] = g_imm[1];
        g_imm[1] = *v;
        return;
    case GL_TRIANGLE_FAN: case GL_POLYGON:
        if (g_imm_n < 2) { g_imm[g_imm_n++] = *v; return; }
        clip_and_raster(&g_imm[0], &g_imm[1], v);
        g_imm[1] = *v;
        return;
    case GL_QUADS:
        g_imm[g_imm_n++] = *v;
        if (g_imm_n == 4) {
            clip_and_raster(&g_imm[0], &g_imm[1], &g_imm[2]);
            clip_and_raster(&g_imm[0], &g_imm[2], &g_imm[3]);
            g_imm_n = 0;
        }
        return;
    case GL_QUAD_STRIP:
        g_imm[g_imm_n++] = *v;
        if (g_imm_n < 4) return;
        /* v0 v1 v2 v3 is the quad v0 v1 v3 v2; the last pair starts the next one */
        clip_and_raster(&g_imm[0], &g_imm[1], &g_imm[3]);
        clip_and_raster(&g_imm[0], &g_imm[3], &g_imm[2]);
        g_imm[0] = g_imm[2];
        g_imm[1] = g_imm[3];
        g_imm_n = 2;
        return;
    default:
        return;
    }
}

/* ================================================================= display lists
 * Only geometry is recorded: every call the client makes between glNewList and glEndList is one of these (the sky
 * plane, the stars, the cloud mesh, and every entity model part). Anything else inside a list executes at once,
 * where GL would have compiled it - no caller in the tree does that. */

enum { DL_BEGIN, DL_END, DL_VERTEX, DL_TEXCOORD, DL_COLOR, DL_NORMAL };

typedef struct { uint8_t op; float v[4]; } DLCmd;
typedef struct { DLCmd *cmd; int n, cap; int used; } DList;

static DList *g_lists;
static int g_lists_cap;
static GLuint g_next_list = 1;
static GLuint g_compiling;      /* 0 when not inside glNewList */

static DList *list_slot(GLuint name) {
    if (!name) return NULL;
    if ((int)name >= g_lists_cap) {
        int ncap = g_lists_cap ? g_lists_cap * 2 : 256;
        while ((int)name >= ncap) ncap *= 2;
        g_lists = (DList *)realloc(g_lists, sizeof(DList) * (size_t)ncap);
        if (!g_lists) { g_lists_cap = 0; return NULL; }
        memset(g_lists + g_lists_cap, 0, sizeof(DList) * (size_t)(ncap - g_lists_cap));
        g_lists_cap = ncap;
    }
    return &g_lists[name];
}

static void list_push(uint8_t op, float a, float b, float c, float d) {
    DList *l = list_slot(g_compiling);
    if (!l) return;
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 64;
        l->cmd = (DLCmd *)realloc(l->cmd, sizeof(DLCmd) * (size_t)l->cap);
        if (!l->cmd) { l->cap = l->n = 0; return; }
    }
    l->cmd[l->n].op = op;
    l->cmd[l->n].v[0] = a; l->cmd[l->n].v[1] = b; l->cmd[l->n].v[2] = c; l->cmd[l->n].v[3] = d;
    l->n++;
}

GLuint APIENTRY glGenLists(GLsizei range) {
    GLuint base;
    if (range <= 0) return 0;
    base = g_next_list;
    g_next_list += (GLuint)range;
    for (GLsizei i = 0; i < range; i++) {
        DList *l = list_slot(base + (GLuint)i);
        if (l) { free(l->cmd); memset(l, 0, sizeof *l); l->used = 1; }
    }
    return base;
}

void APIENTRY glDeleteLists(GLuint list, GLsizei range) {
    for (GLsizei i = 0; i < range; i++) {
        DList *l = list_slot(list + (GLuint)i);
        if (l) { free(l->cmd); memset(l, 0, sizeof *l); }
    }
}

GLboolean APIENTRY glIsList(GLuint list) {
    DList *l = list_slot(list);
    return (GLboolean)(l && l->used ? GL_TRUE : GL_FALSE);
}

void APIENTRY glNewList(GLuint list, GLenum mode) {
    DList *l = list_slot(list);
    (void)mode;                  /* GL_COMPILE; GL_COMPILE_AND_EXECUTE is never asked for here */
    if (!l) return;
    free(l->cmd);
    memset(l, 0, sizeof *l);
    l->used = 1;
    g_compiling = list;
}

void APIENTRY glEndList(void) { g_compiling = 0; }

/* glCallList replays through the real entry points below (glBegin, glVertex4f, ...): src/soft/GL/gl.h, the only
 * <GL/gl.h> this file is compiled against, declares them */
void APIENTRY glCallList(GLuint list) {
    DList *l = list_slot(list);
    GLuint saved = g_compiling;
    if (!l || !l->cmd) return;
    g_compiling = 0;             /* a nested glCallList while compiling would be recorded by GL; none happens here */
    for (int i = 0; i < l->n; i++) {
        const DLCmd *c = &l->cmd[i];
        switch (c->op) {
        case DL_BEGIN:    glBegin((GLenum)c->v[0]); break;
        case DL_END:      glEnd(); break;
        case DL_VERTEX:   glVertex4f(c->v[0], c->v[1], c->v[2], c->v[3]); break;
        case DL_TEXCOORD: glTexCoord2f(c->v[0], c->v[1]); break;
        case DL_COLOR:    glColor4f(c->v[0], c->v[1], c->v[2], c->v[3]); break;
        case DL_NORMAL:   glNormal3f(c->v[0], c->v[1], c->v[2]); break;
        default: break;
        }
    }
    g_compiling = saved;
}

void APIENTRY glCallLists(GLsizei n, GLenum type, const GLvoid *lists) {
    if (!lists || type != GL_UNSIGNED_INT) return;
    for (GLsizei i = 0; i < n; i++) glCallList(((const GLuint *)lists)[i]);
}

/* ================================================================= immediate mode */

void APIENTRY glBegin(GLenum mode) {
    if (g_compiling) { list_push(DL_BEGIN, (float)mode, 0, 0, 0); return; }
    g_prim = mode;
    g_imm_n = 0;
    g_strip_parity = 0;
    g_in_begin = 1;
}

void APIENTRY glEnd(void) {
    if (g_compiling) { list_push(DL_END, 0, 0, 0, 0); return; }
    if (g_prim == GL_LINE_LOOP && g_imm_n == 2) draw_line(&g_imm[1], &g_imm[0]);
    g_in_begin = 0;
    g_imm_n = 0;
}

void APIENTRY glVertex4f(GLfloat x, GLfloat y, GLfloat z, GLfloat w) {
    SV v;
    if (g_compiling) { list_push(DL_VERTEX, x, y, z, w); return; }
    make_vertex(&v, x, y, z, w);
    emit_vertex(&v);
}

void APIENTRY glVertex3f(GLfloat x, GLfloat y, GLfloat z) { glVertex4f(x, y, z, 1.0f); }
void APIENTRY glVertex3d(GLdouble x, GLdouble y, GLdouble z) { glVertex4f((GLfloat)x, (GLfloat)y, (GLfloat)z, 1.0f); }
void APIENTRY glVertex3i(GLint x, GLint y, GLint z) { glVertex4f((GLfloat)x, (GLfloat)y, (GLfloat)z, 1.0f); }
void APIENTRY glVertex2f(GLfloat x, GLfloat y) { glVertex4f(x, y, 0.0f, 1.0f); }
void APIENTRY glVertex2d(GLdouble x, GLdouble y) { glVertex4f((GLfloat)x, (GLfloat)y, 0.0f, 1.0f); }
void APIENTRY glVertex2i(GLint x, GLint y) { glVertex4f((GLfloat)x, (GLfloat)y, 0.0f, 1.0f); }
void APIENTRY glVertex4d(GLdouble x, GLdouble y, GLdouble z, GLdouble w) {
    glVertex4f((GLfloat)x, (GLfloat)y, (GLfloat)z, (GLfloat)w);
}
void APIENTRY glVertex2fv(const GLfloat *v) { if (v) glVertex4f(v[0], v[1], 0.0f, 1.0f); }
void APIENTRY glVertex3fv(const GLfloat *v) { if (v) glVertex4f(v[0], v[1], v[2], 1.0f); }
void APIENTRY glVertex2iv(const GLint *v) { if (v) glVertex4f((GLfloat)v[0], (GLfloat)v[1], 0.0f, 1.0f); }
void APIENTRY glVertex3dv(const GLdouble *v) { if (v) glVertex4f((GLfloat)v[0], (GLfloat)v[1], (GLfloat)v[2], 1.0f); }

void APIENTRY glTexCoord2f(GLfloat s, GLfloat t) {
    if (g_compiling) { list_push(DL_TEXCOORD, s, t, 0, 0); return; }
    g_cur_tc[0][0] = s; g_cur_tc[0][1] = t; g_cur_tc[0][2] = 0.0f; g_cur_tc[0][3] = 1.0f;
}

void APIENTRY glTexCoord1f(GLfloat s) { glTexCoord2f(s, 0.0f); }
void APIENTRY glTexCoord2d(GLdouble s, GLdouble t) { glTexCoord2f((GLfloat)s, (GLfloat)t); }
void APIENTRY glTexCoord2i(GLint s, GLint t) { glTexCoord2f((GLfloat)s, (GLfloat)t); }
void APIENTRY glTexCoord2fv(const GLfloat *v) { if (v) glTexCoord2f(v[0], v[1]); }
void APIENTRY glTexCoord3f(GLfloat s, GLfloat t, GLfloat r) { (void)r; glTexCoord2f(s, t); }
void APIENTRY glTexCoord4f(GLfloat s, GLfloat t, GLfloat r, GLfloat q) { (void)r; (void)q; glTexCoord2f(s, t); }

void APIENTRY glColor4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a) {
    if (g_compiling) { list_push(DL_COLOR, r, g, b, a); return; }
    g_cur_color[0] = r; g_cur_color[1] = g; g_cur_color[2] = b; g_cur_color[3] = a;
}

void APIENTRY glColor3f(GLfloat r, GLfloat g, GLfloat b) { glColor4f(r, g, b, 1.0f); }
void APIENTRY glColor3d(GLdouble r, GLdouble g, GLdouble b) { glColor4f((GLfloat)r, (GLfloat)g, (GLfloat)b, 1.0f); }
void APIENTRY glColor4d(GLdouble r, GLdouble g, GLdouble b, GLdouble a) {
    glColor4f((GLfloat)r, (GLfloat)g, (GLfloat)b, (GLfloat)a);
}
void APIENTRY glColor3ub(GLubyte r, GLubyte g, GLubyte b) {
    glColor4f((float)r / 255.0f, (float)g / 255.0f, (float)b / 255.0f, 1.0f);
}
void APIENTRY glColor4ub(GLubyte r, GLubyte g, GLubyte b, GLubyte a) {
    glColor4f((float)r / 255.0f, (float)g / 255.0f, (float)b / 255.0f, (float)a / 255.0f);
}
void APIENTRY glColor3fv(const GLfloat *v) { if (v) glColor4f(v[0], v[1], v[2], 1.0f); }
void APIENTRY glColor4fv(const GLfloat *v) { if (v) glColor4f(v[0], v[1], v[2], v[3]); }
void APIENTRY glColor3ubv(const GLubyte *v) { if (v) glColor3ub(v[0], v[1], v[2]); }
void APIENTRY glColor4ubv(const GLubyte *v) { if (v) glColor4ub(v[0], v[1], v[2], v[3]); }

void APIENTRY glNormal3f(GLfloat x, GLfloat y, GLfloat z) {
    if (g_compiling) { list_push(DL_NORMAL, x, y, z, 0); return; }
    g_cur_normal[0] = x; g_cur_normal[1] = y; g_cur_normal[2] = z;
}

void APIENTRY glNormal3d(GLdouble x, GLdouble y, GLdouble z) { glNormal3f((GLfloat)x, (GLfloat)y, (GLfloat)z); }
void APIENTRY glNormal3i(GLint x, GLint y, GLint z) { glNormal3f((GLfloat)x, (GLfloat)y, (GLfloat)z); }
void APIENTRY glNormal3fv(const GLfloat *v) { if (v) glNormal3f(v[0], v[1], v[2]); }

/* ================================================================= client arrays */

typedef struct { int size; GLenum type; int stride; const uint8_t *ptr; int on; } Array;

static Array g_va, g_ca, g_na, g_ta[UNITS];

static int type_bytes(GLenum t) {
    switch (t) {
    case GL_BYTE: case GL_UNSIGNED_BYTE: return 1;
    case GL_SHORT: case GL_UNSIGNED_SHORT: return 2;
    case GL_INT: case GL_UNSIGNED_INT: case GL_FLOAT: return 4;
    case GL_DOUBLE: return 8;
    default: return 0;
    }
}

static int array_stride(const Array *a) {
    return a->stride ? a->stride : a->size * type_bytes(a->type);
}

/* Reads `n` components of element `i`; `norm` scales integer types into 0..1, as GL does for colours. */
static void array_get(const Array *a, int i, float *out, int n, int norm) {
    const uint8_t *p = a->ptr + (size_t)array_stride(a) * (size_t)i;
    for (int k = 0; k < n; k++) {
        if (k >= a->size) { out[k] = k == 3 ? 1.0f : 0.0f; continue; }
        switch (a->type) {
        case GL_FLOAT:  out[k] = ((const float *)(const void *)p)[k]; break;
        case GL_DOUBLE: out[k] = (float)((const double *)(const void *)p)[k]; break;
        case GL_UNSIGNED_BYTE: out[k] = norm ? (float)p[k] / 255.0f : (float)p[k]; break;
        case GL_BYTE: out[k] = norm ? (float)((const signed char *)p)[k] / 127.0f : (float)((const signed char *)p)[k]; break;
        case GL_SHORT: out[k] = (float)((const short *)(const void *)p)[k]; break;
        case GL_UNSIGNED_SHORT: out[k] = (float)((const unsigned short *)(const void *)p)[k]; break;
        case GL_INT: out[k] = (float)((const int *)(const void *)p)[k]; break;
        case GL_UNSIGNED_INT: out[k] = (float)((const unsigned int *)(const void *)p)[k]; break;
        default: out[k] = 0.0f; break;
        }
    }
}

void APIENTRY glVertexPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *ptr) {
    g_va.size = size; g_va.type = type; g_va.stride = (int)stride; g_va.ptr = (const uint8_t *)ptr;
}

void APIENTRY glColorPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *ptr) {
    g_ca.size = size; g_ca.type = type; g_ca.stride = (int)stride; g_ca.ptr = (const uint8_t *)ptr;
}

void APIENTRY glNormalPointer(GLenum type, GLsizei stride, const GLvoid *ptr) {
    g_na.size = 3; g_na.type = type; g_na.stride = (int)stride; g_na.ptr = (const uint8_t *)ptr;
}

void APIENTRY glTexCoordPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *ptr) {
    Array *a = &g_ta[g_client_unit];
    a->size = size; a->type = type; a->stride = (int)stride; a->ptr = (const uint8_t *)ptr;
}

void APIENTRY glEnableClientState(GLenum array) {
    switch (array) {
    case GL_VERTEX_ARRAY: g_va.on = 1; break;
    case GL_COLOR_ARRAY: g_ca.on = 1; break;
    case GL_NORMAL_ARRAY: g_na.on = 1; break;
    case GL_TEXTURE_COORD_ARRAY: g_ta[g_client_unit].on = 1; break;
    default: break;
    }
}

void APIENTRY glDisableClientState(GLenum array) {
    switch (array) {
    case GL_VERTEX_ARRAY: g_va.on = 0; break;
    case GL_COLOR_ARRAY: g_ca.on = 0; break;
    case GL_NORMAL_ARRAY: g_na.on = 0; break;
    case GL_TEXTURE_COORD_ARRAY: g_ta[g_client_unit].on = 0; break;
    default: break;
    }
}

/* The one interleaved format the client uses: 2 floats of texture coordinate, 4 unsigned bytes of colour, 3 floats
 * of position, 24 bytes a vertex. Anything else is ignored rather than guessed at. */
void APIENTRY glInterleavedArrays(GLenum format, GLsizei stride, const GLvoid *pointer) {
    const uint8_t *p = (const uint8_t *)pointer;
    int st = stride ? (int)stride : 24;
    if (format != GL_T2F_C4UB_V3F || !p) return;
    g_ta[0].size = 2; g_ta[0].type = GL_FLOAT; g_ta[0].stride = st; g_ta[0].ptr = p; g_ta[0].on = 1;
    g_ca.size = 4; g_ca.type = GL_UNSIGNED_BYTE; g_ca.stride = st; g_ca.ptr = p + 8; g_ca.on = 1;
    g_va.size = 3; g_va.type = GL_FLOAT; g_va.stride = st; g_va.ptr = p + 12; g_va.on = 1;
    g_na.on = 0;
}

/* The section meshes' layout - three float coordinates, four unsigned byte colours, two floats of texture coordinate
 * on unit 0 and two shorts (the lightmap's) or floats on unit 1, no normals, any stride - is nearly every vertex the
 * terrain draws; for it glDrawArrays and glDrawElements read the fields directly instead of through array_get's
 * per-component switch: the same values into the same calls (the colour bytes divided by 255, the missing
 * components 0 and 1). Worked out once a draw call (array_fast). */
static int array_fast(void) {
    if (g_fetch28 < 0) g_fetch28 = env_on("SC_SOFT_FETCH");
    if (!g_fetch28 || !g_va.on || !g_va.ptr || g_va.size != 3 || g_va.type != GL_FLOAT) return 0;
    if (!g_ca.on || !g_ca.ptr || g_ca.size != 4 || g_ca.type != GL_UNSIGNED_BYTE || (g_na.on && g_na.ptr)) return 0;
    for (int u = 0; u < UNITS; u++)
        if (g_ta[u].on && g_ta[u].ptr && (g_ta[u].size != 2 || (g_ta[u].type != GL_FLOAT && g_ta[u].type != GL_SHORT))) return 0;
    return 1;
}

static void array_vertex_fast(int i) {
    const uint8_t *c = g_ca.ptr + (size_t)array_stride(&g_ca) * (size_t)i;
    glColor4f((float)c[0] / 255.0f, (float)c[1] / 255.0f, (float)c[2] / 255.0f, (float)c[3] / 255.0f);
    for (int u = 0; u < UNITS; u++) {
        const Array *a = &g_ta[u];
        if (!a->on || !a->ptr) continue;
        const uint8_t *p = a->ptr + (size_t)array_stride(a) * (size_t)i;
        if (a->type == GL_FLOAT) { float t[2]; memcpy(t, p, sizeof t); g_cur_tc[u][0] = t[0]; g_cur_tc[u][1] = t[1]; }
        else { short t[2]; memcpy(t, p, sizeof t); g_cur_tc[u][0] = (float)t[0]; g_cur_tc[u][1] = (float)t[1]; }
        g_cur_tc[u][2] = 0.0f; g_cur_tc[u][3] = 1.0f;
    }
    float v[3];
    memcpy(v, g_va.ptr + (size_t)array_stride(&g_va) * (size_t)i, sizeof v);
    glVertex4f(v[0], v[1], v[2], 1.0f);
}

static void array_vertex(int i) {
    float v[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    if (g_ca.on && g_ca.ptr) { float c[4]; array_get(&g_ca, i, c, 4, 1); glColor4f(c[0], c[1], c[2], g_ca.size >= 4 ? c[3] : 1.0f); }
    if (g_na.on && g_na.ptr) { float n[3]; array_get(&g_na, i, n, 3, 1); glNormal3f(n[0], n[1], n[2]); }
    for (int u = 0; u < UNITS; u++) {
        float t[4];
        if (!g_ta[u].on || !g_ta[u].ptr) continue;
        array_get(&g_ta[u], i, t, 4, 0);
        g_cur_tc[u][0] = t[0]; g_cur_tc[u][1] = t[1]; g_cur_tc[u][2] = 0.0f; g_cur_tc[u][3] = 1.0f;
    }
    if (!g_va.on || !g_va.ptr) return;
    array_get(&g_va, i, v, 4, 0);
    glVertex4f(v[0], v[1], v[2], g_va.size >= 4 ? v[3] : 1.0f);
}

void APIENTRY glArrayElement(GLint i) { array_vertex(i); }

void APIENTRY glDrawArrays(GLenum mode, GLint first, GLsizei count) {
    if (!g_va.on || !g_va.ptr || count <= 0) return;
    glBegin(mode);
    if (array_fast()) for (GLsizei i = 0; i < count; i++) array_vertex_fast(first + (int)i);
    else for (GLsizei i = 0; i < count; i++) array_vertex(first + (int)i);
    glEnd();
}

void APIENTRY glDrawElements(GLenum mode, GLsizei count, GLenum type, const GLvoid *indices) {
    if (!g_va.on || !g_va.ptr || !indices || count <= 0) return;
    int fast = array_fast();
    glBegin(mode);
    for (GLsizei i = 0; i < count; i++) {
        int idx;
        switch (type) {
        case GL_UNSIGNED_BYTE:  idx = ((const GLubyte *)indices)[i]; break;
        case GL_UNSIGNED_SHORT: idx = ((const GLushort *)indices)[i]; break;
        case GL_UNSIGNED_INT:   idx = (int)((const GLuint *)indices)[i]; break;
        default: glEnd(); return;
        }
        if (fast) array_vertex_fast(idx);
        else array_vertex(idx);
    }
    glEnd();
}

/* ================================================================= beyond GL 1.1, via glfb_proc */

static void APIENTRY soft_active_texture(GLenum unit) {
    int u = (int)(unit - SC_TEXTURE0);
    if (u < 0 || u >= UNITS) return;
    g_active_unit = u;
    select_matrix();
}

static void APIENTRY soft_client_active_texture(GLenum unit) {
    int u = (int)(unit - SC_TEXTURE0);
    if (u >= 0 && u < UNITS) g_client_unit = u;
}

static void APIENTRY soft_multi_draw_arrays(GLenum mode, const GLint *first, const GLsizei *count, GLsizei n) {
    if (!first || !count) return;
    for (GLsizei i = 0; i < n; i++) glDrawArrays(mode, first[i], count[i]);
}

/* the GL 1.1 entry points this file implements, by name: a caller that looks GL up by name (the Forge layer's
 * LWJGL classes, a mod's own GL calls) finds them as it would in a GL library */
#define GL1(n) {#n, (void *)(uintptr_t)n}
static const struct { const char *name; void *fn; } SOFT_GL11[] = {
    GL1(glAlphaFunc), GL1(glArrayElement), GL1(glBegin), GL1(glBindTexture), GL1(glBlendFunc), GL1(glCallList),
    GL1(glCallLists), GL1(glClear), GL1(glClearColor), GL1(glClearDepth), GL1(glColor3d), GL1(glColor3f),
    GL1(glColor3fv), GL1(glColor3ub), GL1(glColor3ubv), GL1(glColor4d), GL1(glColor4f), GL1(glColor4fv),
    GL1(glColor4ub), GL1(glColor4ubv), GL1(glColorMask), GL1(glColorMaterial), GL1(glColorPointer), GL1(glCullFace),
    GL1(glDeleteLists), GL1(glDeleteTextures), GL1(glDepthFunc), GL1(glDepthMask), GL1(glDepthRange),
    GL1(glDisable), GL1(glDisableClientState), GL1(glDrawArrays), GL1(glDrawElements), GL1(glDrawPixels),
    GL1(glEnable), GL1(glEnableClientState), GL1(glEnd), GL1(glEndList), GL1(glFinish), GL1(glFlush), GL1(glFogf),
    GL1(glFogfv), GL1(glFogi), GL1(glFogiv), GL1(glFrontFace), GL1(glFrustum), GL1(glGenLists), GL1(glGenTextures),
    GL1(glGetBooleanv), GL1(glGetDoublev), GL1(glGetError), GL1(glGetFloatv), GL1(glGetIntegerv), GL1(glGetString),
    GL1(glGetTexImage), GL1(glGetTexLevelParameteriv), GL1(glInterleavedArrays), GL1(glIsEnabled), GL1(glIsList),
    GL1(glIsTexture), GL1(glLightModelf), GL1(glLightModelfv), GL1(glLightModeli), GL1(glLightf), GL1(glLightfv),
    GL1(glLineWidth), GL1(glListBase), GL1(glLoadIdentity), GL1(glLoadMatrixd), GL1(glLoadMatrixf),
    GL1(glMaterialf), GL1(glMaterialfv), GL1(glMatrixMode), GL1(glMultMatrixd), GL1(glMultMatrixf), GL1(glNewList),
    GL1(glNormal3d), GL1(glNormal3f), GL1(glNormal3fv), GL1(glNormal3i), GL1(glNormalPointer), GL1(glOrtho),
    GL1(glPixelStorei), GL1(glPixelZoom), GL1(glPolygonOffset), GL1(glPopAttrib), GL1(glPopMatrix),
    GL1(glPushAttrib), GL1(glPushMatrix), GL1(glRasterPos2i), GL1(glReadPixels), GL1(glRotated), GL1(glRotatef),
    GL1(glScaled), GL1(glScalef), GL1(glScissor), GL1(glShadeModel), GL1(glTexCoord1f), GL1(glTexCoord2d),
    GL1(glTexCoord2f), GL1(glTexCoord2fv), GL1(glTexCoord2i), GL1(glTexCoord3f), GL1(glTexCoord4f),
    GL1(glTexCoordPointer), GL1(glTexEnvf), GL1(glTexEnvfv), GL1(glTexEnvi), GL1(glTexImage2D),
    GL1(glTexParameterf), GL1(glTexParameterfv), GL1(glTexParameteri), GL1(glTexParameteriv), GL1(glTexSubImage2D),
    GL1(glTranslated), GL1(glTranslatef), GL1(glVertex2d), GL1(glVertex2f), GL1(glVertex2fv), GL1(glVertex2i),
    GL1(glVertex2iv), GL1(glVertex3d), GL1(glVertex3dv), GL1(glVertex3f), GL1(glVertex3fv), GL1(glVertex3i),
    GL1(glVertex4d), GL1(glVertex4f), GL1(glVertexPointer), GL1(glViewport),
};
#undef GL1

void *glfb_proc(const char *name) {
    if (!name) return NULL;
    if (!strcmp(name, "glActiveTexture") || !strcmp(name, "glActiveTextureARB")) return (void *)(uintptr_t)soft_active_texture;
    if (!strcmp(name, "glClientActiveTexture") || !strcmp(name, "glClientActiveTextureARB"))
        return (void *)(uintptr_t)soft_client_active_texture;
    if (!strcmp(name, "glMultiDrawArrays") || !strcmp(name, "glMultiDrawArraysEXT")) return (void *)(uintptr_t)soft_multi_draw_arrays;
    for (size_t i = 0; i < sizeof SOFT_GL11 / sizeof SOFT_GL11[0]; i++)
        if (!strcmp(name, SOFT_GL11[i].name)) return SOFT_GL11[i].fn;
    return NULL;   /* no vertex buffer objects: the chunk renderer keeps its geometry in client memory */
}

/* ================================================================= pixel transfer */

static GLint g_raster[2];
static float g_zoom[2] = { 1.0f, 1.0f };

void APIENTRY glRasterPos2i(GLint x, GLint y) {
    float obj[4] = { (float)x, (float)y, 0.0f, 1.0f }, eye[4], clip[4];
    mat_xform(eye, mat_of(0), obj);
    mat_xform(clip, mat_of(1), eye);
    if (clip[3] == 0.0f) return;
    g_raster[0] = (GLint)((float)S.viewport[0] + (clip[0] / clip[3] * 0.5f + 0.5f) * (float)S.viewport[2]);
    g_raster[1] = (GLint)((float)S.viewport[1] + (clip[1] / clip[3] * 0.5f + 0.5f) * (float)S.viewport[3]);
}

void APIENTRY glPixelZoom(GLfloat xf, GLfloat yf) { g_zoom[0] = xf; g_zoom[1] = yf; }

/* Straight into the colour buffer at the raster position, no depth and no blending: the one caller
 * (render_post.c) draws a full-screen opaque image with both of those off. */
void APIENTRY glDrawPixels(GLsizei width, GLsizei height, GLenum format, GLenum type, const GLvoid *pixels) {
    int bpp = src_bpp(format, type);
    int bx0, by0, bx1, by1;
    if (!pixels || !bpp || !g_color || width <= 0 || height <= 0) return;
    clip_box(&bx0, &by0, &bx1, &by1);
    size_t row_bytes = ((size_t)width * (size_t)bpp + (size_t)g_unpack_align - 1)
                       / (size_t)g_unpack_align * (size_t)g_unpack_align;
    const uint8_t *src = (const uint8_t *)pixels;
    for (int y = 0; y < (int)height; y++) {
        for (int ry = 0; ry < (g_zoom[1] < 1.0f ? 1 : (int)g_zoom[1]); ry++) {
            int fy = g_raster[1] + (int)((float)y * g_zoom[1]) + ry;
            if (fy < by0 || fy >= by1) continue;
            for (int x = 0; x < (int)width; x++) {
                uint8_t rgba[4];
                read_texel(src + (size_t)y * row_bytes + (size_t)x * (size_t)bpp, format, rgba);
                for (int rx = 0; rx < (g_zoom[0] < 1.0f ? 1 : (int)g_zoom[0]); rx++) {
                    int fx = g_raster[0] + (int)((float)x * g_zoom[0]) + rx;
                    if (fx < bx0 || fx >= bx1) continue;
                    memcpy(g_color + ((size_t)fy * (size_t)g_fb_w + (size_t)fx) * 4, rgba, 4);
                }
            }
        }
    }
}

/* Rows bottom-to-top from (x, y), as GL specifies; the framebuffer is stored that way round so this is a copy. */
void APIENTRY glReadPixels(GLint x, GLint y, GLsizei width, GLsizei height,
                           GLenum format, GLenum type, GLvoid *pixels) {
    uint8_t *out = (uint8_t *)pixels;
    int bpp;
    if (!out || width <= 0 || height <= 0) return;
    switch (format) {
    case GL_RGBA: case GL_BGRA: bpp = 4; break;
    case GL_RGB: case GL_BGR: bpp = 3; break;
    default: bpp = 0; break;
    }
    if (type != GL_UNSIGNED_BYTE) bpp = 0;
    if (!bpp) { memset(out, 0, (size_t)width * (size_t)height * 4); return; }
    size_t row_bytes = ((size_t)width * (size_t)bpp + (size_t)g_pack_align - 1)
                       / (size_t)g_pack_align * (size_t)g_pack_align;
    int swap = (format == GL_BGR || format == GL_BGRA);
    for (int r = 0; r < (int)height; r++) {
        uint8_t *dst = out + (size_t)r * row_bytes;
        int sy = y + r;
        for (int c = 0; c < (int)width; c++, dst += bpp) {
            int sx = x + c;
            if (!g_color || sx < 0 || sy < 0 || sx >= g_fb_w || sy >= g_fb_h) { memset(dst, 0, (size_t)bpp); continue; }
            const uint8_t *p = g_color + ((size_t)sy * (size_t)g_fb_w + (size_t)sx) * 4;
            dst[0] = swap ? p[2] : p[0];
            dst[1] = p[1];
            dst[2] = swap ? p[0] : p[2];
            if (bpp == 4) dst[3] = p[3];
        }
    }
}

/* ================================================================= queries */

const GLubyte *APIENTRY glGetString(GLenum name) {
    switch (name) {
    case GL_VENDOR:     return (const GLubyte *)"SlopCraft";
    case GL_RENDERER:   return (const GLubyte *)"soft GL (software rasteriser, src/gl_soft.c)";
    case GL_VERSION:    return (const GLubyte *)"1.1.0 SlopCraft software";
    case GL_EXTENSIONS: return (const GLubyte *)"GL_ARB_multitexture GL_EXT_multi_draw_arrays";   /* as glfb_proc has */
    default:            return (const GLubyte *)"";
    }
}

/* The answers that are this GL's own; the rest are gl_fixed_state.inc's. */
static int query_float(GLenum pname, float *out) {
    switch (pname) {
    case GL_CURRENT_COLOR:     memcpy(out, g_cur_color, 4 * sizeof *out); return 4;
    case GL_DEPTH_FUNC:        out[0] = (float)S.depth_func; return 1;
    case GL_DEPTH_WRITEMASK:   out[0] = (float)S.depth_mask; return 1;
    case GL_BLEND_SRC:         out[0] = (float)S.blend_s; return 1;
    case GL_BLEND_DST:         out[0] = (float)S.blend_d; return 1;
    case GL_CULL_FACE_MODE:    out[0] = (float)S.cull_face; return 1;
    case GL_SCISSOR_BOX:       for (int i = 0; i < 4; i++) out[i] = (float)S.scissor[i]; return 4;
    /* No stencil buffer, and saying so is what keeps render_mobs off its stencil path rather than having it draw
     * through a stencil test this file does not implement. */
    case GL_STENCIL_BITS: out[0] = 0.0f; return 1;
    case SC_MAX_TEXTURE_UNITS: out[0] = (float)UNITS; return 1;
    case GL_TEXTURE_BINDING_2D: out[0] = (float)S.bound[g_active_unit]; return 1;
    case GL_UNPACK_ALIGNMENT: out[0] = (float)g_unpack_align; return 1;
    case GL_PACK_ALIGNMENT: out[0] = (float)g_pack_align; return 1;
    default: return fixed_query_float(pname, out);
    }
}
