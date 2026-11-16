/* mods_draw.c - a mod drawing in the world and over it (mods.h, "drawing"): Forge's RenderWorldLastEvent, its
 * TileEntitySpecialRenderers and RenderGameOverlayEvent, and the Lua API's sc.render.
 *
 * A front end does not touch GL. It records a draw list - the matrix stack, colour, texture, the few pieces of
 * state mods set (blend, depth test and mask, culling, texturing, line width), batches of vertices in any of the
 * vertex layouts vanilla's BufferBuilder takes, and text - and the engine replays it here, in GL, at the point
 * vanilla draws the same thing: tile entity renderers right after the engine's own tile entities, the world-last
 * pass after the clouds and before the hand, the HUD pass after the engine's HUD. The engine's GL state is saved
 * around a replay and put back, so nothing a mod leaves on can leak into the next frame.
 *
 * In the world passes the modelview is the camera's (rw_setup_camera: rotation, then the eye height), so a mod
 * draws relative to the view entity's interpolated feet, as it does in vanilla; the HUD pass is the GUI's
 * orthographic projection in scaled pixels. */
#include "mods.h"
#include "render.h"
#include "render_world.h"
#include "textures.h"
#include "model.h"
#include "gui.h"
#include "item.h"
#include "block.h"
#include "render_mobs.h"
#include "render_tile.h"
#include "game.h"
#include "platform.h"
#include "render_shader.h"   /* gl_caps: the entry points below only where the GL says it has them */

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifndef GL_RESCALE_NORMAL
#define GL_RESCALE_NORMAL 0x803A
#endif

/* ---- the list ------------------------------------------------------------------------------------------------ */

void mods_draw_init(ModDrawList *l) { memset(l, 0, sizeof *l); }

void mods_draw_free(ModDrawList *l) {
    free(l->ops);
    free(l->f);
    for (int i = 0; i < l->nstr; i++) free(l->strs[i]);
    free(l->strs);
    memset(l, 0, sizeof *l);
}

void mods_draw_clear(ModDrawList *l) {
    l->nops = l->nf = 0;
    for (int i = 0; i < l->nstr; i++) free(l->strs[i]);
    l->nstr = 0;
}

void mods_draw_op(ModDrawList *l, int op) {
    if (l->nops == l->capops) {
        l->capops = l->capops ? l->capops * 2 : 256;
        l->ops = xrealloc(l->ops, sizeof(int) * (size_t)l->capops);
    }
    l->ops[l->nops++] = op;
}

void mods_draw_float(ModDrawList *l, float v) {
    if (l->nf == l->capf) {
        l->capf = l->capf ? l->capf * 2 : 1024;
        l->f = xrealloc(l->f, sizeof(float) * (size_t)l->capf);
    }
    l->f[l->nf++] = v;
}

int *mods_draw_ops_append(ModDrawList *l, int n) {
    if (l->nops + n > l->capops) {
        while (l->nops + n > l->capops) l->capops = l->capops ? l->capops * 2 : 256;
        l->ops = xrealloc(l->ops, sizeof(int) * (size_t)l->capops);
    }
    l->nops += n;
    return l->ops + l->nops - n;
}

float *mods_draw_floats_append(ModDrawList *l, int n) {
    if (l->nf + n > l->capf) {
        while (l->nf + n > l->capf) l->capf = l->capf ? l->capf * 2 : 1024;
        l->f = xrealloc(l->f, sizeof(float) * (size_t)l->capf);
    }
    l->nf += n;
    return l->f + l->nf - n;
}

int mods_draw_string(ModDrawList *l, const char *s) {
    if (l->nstr == l->capstr) {
        l->capstr = l->capstr ? l->capstr * 2 : 16;
        l->strs = xrealloc(l->strs, sizeof(char *) * (size_t)l->capstr);
    }
    l->strs[l->nstr] = xstrdup(s ? s : "");
    return l->nstr++;
}

/* floats per vertex of a layout */
int mods_draw_vertex_floats(int fmt) {
    return 3 + (fmt & MOD_VF_TEX ? 2 : 0) + (fmt & MOD_VF_COLOR ? 4 : 0) + (fmt & MOD_VF_LIGHT ? 2 : 0) + (fmt & MOD_VF_NORMAL ? 3 : 0);
}

/* ---- replay -------------------------------------------------------------------------------------------------- */

static GLenum cap_of(int c) {
    switch (c) {
    case MOD_CAP_BLEND: return GL_BLEND;
    case MOD_CAP_TEXTURE: return GL_TEXTURE_2D;
    case MOD_CAP_DEPTH: return GL_DEPTH_TEST;
    case MOD_CAP_CULL: return GL_CULL_FACE;
    case MOD_CAP_LIGHTING: return GL_LIGHTING;
    case MOD_CAP_ALPHA: return GL_ALPHA_TEST;
    case MOD_CAP_FOG: return GL_FOG;
    case MOD_CAP_RESCALE_NORMAL: return GL_RESCALE_NORMAL;
    case MOD_CAP_POLYGON_OFFSET: return GL_POLYGON_OFFSET_FILL;
    case MOD_CAP_COLOR_MATERIAL: return GL_COLOR_MATERIAL;
    case MOD_CAP_NORMALIZE: return GL_NORMALIZE;
    }
    return 0;
}

/* RenderHelper: 0 disableStandardItemLighting; 1 enableStandardItemLighting - the two directional lights placed by the
 * modelview the mod's drawing has here, as vanilla's glLight calls place them (LIGHT0_POS (0.2, 1, -0.7) and
 * LIGHT1_POS (-0.2, 1, 0.7) normalised, diffuse 0.6, no ambient or specular, flat shading, a 0.4 ambient model);
 * 2 enableGUIStandardItemLighting, the same turned -30 about y and 165 about x. The replay's glPushAttrib puts the
 * engine's lights back afterwards. */
static void std_lighting(int kind) {
    if (kind == 0) {
        glDisable(GL_LIGHTING);
        glDisable(GL_LIGHT0);
        glDisable(GL_LIGHT1);
        glDisable(GL_COLOR_MATERIAL);
        return;
    }
    if (kind == 2) {
        glPushMatrix();
        glRotatef(-30.0f, 0.0f, 1.0f, 0.0f);
        glRotatef(165.0f, 1.0f, 0.0f, 0.0f);
    }
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glEnable(GL_LIGHT1);
    glEnable(GL_COLOR_MATERIAL);
    glColorMaterial(GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE);
    double n = sqrt(0.2 * 0.2 + 1.0 + 0.7 * 0.7);   /* Vec3d.normalize */
    float l0[4] = {(float)(0.2 / n), (float)(1.0 / n), (float)(-0.7 / n), 0.0f};
    float l1[4] = {(float)(-0.2 / n), (float)(1.0 / n), (float)(0.7 / n), 0.0f};
    float dif[4] = {0.6f, 0.6f, 0.6f, 1.0f}, zero[4] = {0.0f, 0.0f, 0.0f, 1.0f}, amb[4] = {0.4f, 0.4f, 0.4f, 1.0f};
    glLightfv(GL_LIGHT0, GL_POSITION, l0);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, dif);
    glLightfv(GL_LIGHT0, GL_AMBIENT, zero);
    glLightfv(GL_LIGHT0, GL_SPECULAR, zero);
    glLightfv(GL_LIGHT1, GL_POSITION, l1);
    glLightfv(GL_LIGHT1, GL_DIFFUSE, dif);
    glLightfv(GL_LIGHT1, GL_AMBIENT, zero);
    glLightfv(GL_LIGHT1, GL_SPECULAR, zero);
    glShadeModel(GL_FLAT);
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, amb);
    if (kind == 2) glPopMatrix();
}

void mods_draw_std_lighting(int kind) { std_lighting(kind); }

static GLenum mode_of(int m) {
    switch (m) {
    case 0: return GL_POINTS;
    case 1: return GL_LINES;
    case 2: return GL_LINE_LOOP;
    case 3: return GL_LINE_STRIP;
    case 4: return GL_TRIANGLES;
    case 5: return GL_TRIANGLE_STRIP;
    case 6: return GL_TRIANGLE_FAN;
    case 7: return GL_QUADS;
    }
    return GL_QUADS;
}

/* ---- GL past 1.1 a replay uses: the context's own entry points, looked up once ------------------------------- */
typedef void (APIENTRY *BlendColorFn)(GLclampf, GLclampf, GLclampf, GLclampf);
typedef void (APIENTRY *BlendEquationFn)(GLenum);
typedef void (APIENTRY *UnitFn)(GLenum);
typedef void (APIENTRY *MultiTexCoordFn)(GLenum, GLfloat, GLfloat);
typedef void (APIENTRY *BindFramebufferFn)(GLenum, GLuint);
typedef void (APIENTRY *BlendFuncSeparateFn)(GLenum, GLenum, GLenum, GLenum);
static struct {
    int looked;
    BlendColorFn blend_color;
    BlendEquationFn blend_equation;
    UnitFn active_texture, client_active_texture;
    MultiTexCoordFn multi_tex_coord;
    BindFramebufferFn bind_framebuffer;
    BlendFuncSeparateFn blend_func_separate;
    int blit;                       /* separate read and draw framebuffers */
} GLX;

static void glx_procs(void) {
    if (GLX.looked) return;
    GLX.looked = 1;
    /* a non-NULL pointer is no proof (GLX's glXGetProcAddressARB answers any name): the version or the extension */
    const GlCaps *c = gl_caps();
    int v = c->version;
    int core_fb = v >= 30 || gl_has_extension("GL_ARB_framebuffer_object"), ext_fb = gl_has_extension("GL_EXT_framebuffer_object");
    GLX.blend_color = (BlendColorFn)(uintptr_t)gl_proc_checked(v >= 14, "glBlendColor", c->blend_color, "glBlendColorEXT");
    GLX.blend_equation = (BlendEquationFn)(uintptr_t)gl_proc_checked(v >= 14, "glBlendEquation", c->blend_equation,
                                                                     "glBlendEquationEXT");
    GLX.active_texture = (UnitFn)(uintptr_t)gl_proc_checked(v >= 13, "glActiveTexture", c->multitexture, "glActiveTextureARB");
    GLX.client_active_texture = (UnitFn)(uintptr_t)gl_proc_checked(v >= 13, "glClientActiveTexture", c->multitexture,
                                                                   "glClientActiveTextureARB");
    GLX.multi_tex_coord = (MultiTexCoordFn)(uintptr_t)gl_proc_checked(v >= 13, "glMultiTexCoord2f", c->multitexture,
                                                                      "glMultiTexCoord2fARB");
    GLX.bind_framebuffer = (BindFramebufferFn)(uintptr_t)gl_proc_checked(core_fb, "glBindFramebuffer", ext_fb,
                                                                         "glBindFramebufferEXT");
    GLX.blit = c->blit_framebuffer;
    GLX.blend_func_separate = (BlendFuncSeparateFn)(uintptr_t)gl_proc_checked(v >= 14, "glBlendFuncSeparate",
                                                                              c->blend_func_separate, "glBlendFuncSeparateEXT");
}

#define SC_TEXTURE0 0x84C0
#define SC_FRAMEBUFFER 0x8D40
#define SC_READ_FRAMEBUFFER 0x8CA8
#define SC_FRAMEBUFFER_BINDING 0x8CA6
#define SC_READ_FRAMEBUFFER_BINDING 0x8CAA
#define SC_RGBA8 0x8058
#define SC_CLAMP_TO_EDGE 0x812F

/* ---- textures by name ------------------------------------------------------------------------------------------ */

/* the framebuffer the frame is drawn into: what the engine has bound as it begins a pass (the window's, 0, or the
 * terminal build's own framebuffer object), remembered then - a mod's own may be bound later in the pass */
static GLint g_frame_fbo = -1;

static void frame_fbo_note(void) {
    glx_procs();
    if (g_frame_fbo >= 0) return;
    g_frame_fbo = 0;
    if (GLX.bind_framebuffer) glGetIntegerv(SC_FRAMEBUFFER_BINDING, &g_frame_fbo);
}

unsigned mods_frame_framebuffer(void) {
    frame_fbo_note();
    return (unsigned)g_frame_fbo;
}

/* "*main": Minecraft.getFramebuffer's texture, the frame's pixels. Vanilla draws the frame into a framebuffer object
 * whose colour texture a mod may read; the engine draws into its own target, so the texture is a copy of that taken
 * when it is bound (glCopyTexSubImage2D, from the frame's framebuffer whatever the mod has bound) - an RGBA8 texture
 * of the frame's size with a framebuffer's NEAREST / CLAMP sampling, as render_shader.c's "minecraft:main" is. */
static GLuint g_main_tex;
static int g_main_w, g_main_h;

static GLuint main_texture(int copy) {
    int w = g_game.display_width, h = g_game.display_height;
    if (!g_main_tex) {
        glGenTextures(1, &g_main_tex);
        glBindTexture(GL_TEXTURE_2D, g_main_tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, SC_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, SC_CLAMP_TO_EDGE);
    }
    if (!copy || w <= 0 || h <= 0) return g_main_tex;
    GLint was = -1;
    frame_fbo_note();
    if (GLX.bind_framebuffer) {
        glGetIntegerv(GLX.blit ? SC_READ_FRAMEBUFFER_BINDING : SC_FRAMEBUFFER_BINDING, &was);
        if (was != g_frame_fbo) GLX.bind_framebuffer(GLX.blit ? SC_READ_FRAMEBUFFER : SC_FRAMEBUFFER, (GLuint)g_frame_fbo);
    }
    glBindTexture(GL_TEXTURE_2D, g_main_tex);
    if (w != g_main_w || h != g_main_h) {
        glTexImage2D(GL_TEXTURE_2D, 0, SC_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        g_main_w = w;
        g_main_h = h;
    }
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, w, h);
    if (GLX.bind_framebuffer && was >= 0 && was != g_frame_fbo) GLX.bind_framebuffer(GLX.blit ? SC_READ_FRAMEBUFFER : SC_FRAMEBUFFER, (GLuint)was);
    return g_main_tex;
}

/* a texture by name, as TextureManager.bindTexture names it: the block atlas, the frame, a mod's own texture
 * ("minecraft:dynamic/..."), or any png the engine can load */
unsigned mods_texture_gl(const char *name) {
    if (!strcmp(name, "minecraft:textures/atlas/blocks.png") || !strcmp(name, "textures/atlas/blocks.png") || !strcmp(name, "*blocks"))
        return g_block_atlas.gl_texture;
    if (!strcmp(name, "*main")) return main_texture(0);
    /* the engine's names: vanilla's path as it is, a mod's "ic2:textures/gui/x.png" as "textures/ic2/gui/x.png" */
    const char *colon = strchr(name, ':');
    char path[320];
    if (!colon || !strncmp(name, "minecraft:", 10)) snprintf(path, sizeof path, "%s", colon ? colon + 1 : name);
    else {
        const char *p = colon + 1, *slash = strchr(p, '/');
        if (slash) snprintf(path, sizeof path, "%.*s/%.*s/%s", (int)(slash - p), p, (int)(colon - name), name, slash + 1);
        else snprintf(path, sizeof path, "%s", p);
    }
    if (!strncmp(path, "dynamic/", 8)) return tex_dynamic_name(path);
    return tex_get(path)->id;
}

void mods_texture_bind(const char *name) {
    glBindTexture(GL_TEXTURE_2D, !strcmp(name, "*main") ? main_texture(1) : mods_texture_gl(name));
}

static void bind_named(const char *name) { mods_texture_bind(name); }

void (*g_mods_draw_raw_hook)(void);

/* ---- one replay's state, which carries over from one piece of a recording to the next ---------------------------- */
enum { REPLAY_UNITS = 4 };
typedef struct DrawReplay {
    int begun, depth, mode, adepth, unit, pdepth;
    int tdepth[REPLAY_UNITS];                 /* the texture matrix's pushes, per unit (GL keeps a stack per unit) */
    int tsaved;                               /* the units whose texture matrix the replay changed, saved at the start */
    int tenabled;                             /* those units' GL_TEXTURE_2D as the replay found it */
    GLfloat tmat[REPLAY_UNITS][16], proj[16];
    int proj_saved;
    int lm_on;                                /* the light map on (LIGHTMAP 1) */
    float lm_s, lm_t;                         /* unit 1's current coordinates (block, sky light 0..240) */
    float color[4];                           /* the current colour, for the light map folded in by hand */
    char bound_buf[320];
} DrawReplay;

/* whether the light map is the engine's texture on unit 1 (GL 1.3 multitexture), or folded into the colours */
static int lm_texture(void) { return chunks_lightmap_tex(); }

/* the light map's colour at a vertex's coordinates (block, sky 0..240), for the colours folded by hand */
static void lm_rgb(float s, float t, float out[3]) {
    int packed = ((int)t & 0xFFFF) << 16 | ((int)s & 0xFFFF);
    uint32_t c = rw_lightmap_argb(packed);
    out[0] = (float)(c >> 16 & 255) / 255.0f;
    out[1] = (float)(c >> 8 & 255) / 255.0f;
    out[2] = (float)(c & 255) / 255.0f;
}

/* the current colour as GL is to have it: the recorded one, times the light map's where it is folded by hand */
static void apply_color(const DrawReplay *st) {
    if (st->lm_on && !lm_texture()) {
        float m[3];
        lm_rgb(st->lm_s, st->lm_t, m);
        glColor4f(st->color[0] * m[0], st->color[1] * m[1], st->color[2] * m[2], st->color[3]);
    } else glColor4f(st->color[0], st->color[1], st->color[2], st->color[3]);
}

/* the texture unit (0, 1, ...) made active, its texture matrix saved the first time the replay goes there */
static void replay_unit(DrawReplay *st, int unit) {
    glx_procs();
    if (unit < 0 || unit >= REPLAY_UNITS || !GLX.active_texture) return;
    GLX.active_texture((GLenum)(SC_TEXTURE0 + unit));
    st->unit = unit;
    if (!(st->tsaved & 1 << unit)) {
        GLint mode;
        glGetIntegerv(GL_MATRIX_MODE, &mode);
        glMatrixMode(GL_TEXTURE);
        glGetFloatv(GL_TEXTURE_MATRIX, st->tmat[unit]);
        glMatrixMode((GLenum)mode);
        st->tsaved |= 1 << unit;
        if (glIsEnabled(GL_TEXTURE_2D)) st->tenabled |= 1 << unit;
    }
}

/* EntityRenderer.enableLightmap / disableLightmap: the engine's light map on unit 1 (chunks_lightmap_bind), whose
 * texels are stored (sky, block) where vanilla's are (block, sky) - so the unit's texture matrix swaps the two
 * coordinates a mod's vertices carry, after vanilla's scale and translation. Unit 0 and the modelview are active
 * after it, as after vanilla's. */
static void replay_lightmap(DrawReplay *st, int on) {
    static const GLfloat swap[16] = {0, 1, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    st->lm_on = on;
    if (!lm_texture()) { apply_color(st); return; }
    replay_unit(st, 1);
    chunks_lightmap_bind(on);
    if (on) {
        GLX.active_texture(SC_TEXTURE0 + 1);
        glMatrixMode(GL_TEXTURE);
        glMultMatrixf(swap);
        glMatrixMode(GL_MODELVIEW);
        GLX.multi_tex_coord(SC_TEXTURE0 + 1, st->lm_s, st->lm_t);
    }
    GLX.active_texture(SC_TEXTURE0);
    st->unit = 0;
    st->mode = GL_MODELVIEW;
}

/* One batch of vertices, straight from the list: the floats are laid out as the arrays want them, so a batch is one
 * draw call rather than a call per vertex attribute - a tile renderer's box is 24 vertices, and a hundred of them
 * were thousands of calls a frame. The arrays are left disabled afterwards, as vb_draw leaves them (render_util.c).
 * What glBegin/glEnd would leave behind is put back by hand: the last vertex's colour, texture coordinate and normal
 * are the current ones after it, which a following batch without colours is drawn in. A vertex's light map
 * coordinates (BufferBuilder.lightmap: a particle's, a glowing quad's) are unit 1's, where the light map is on; with
 * no multitexture the light map's colour is folded into each vertex's own (a copy, in a buffer kept for it). */
static void draw_vertices(DrawReplay *st, GLenum mode, int fmt, const float *p, int n, int per) {
    GLsizei stride = (GLsizei)(sizeof(float) * (size_t)per);
    const float *last;
    int k = 3, lk = -1, ck = -1;
    static float *fold;
    static size_t fold_cap;
    if (n <= 0) return;
    glx_procs();
    if (fmt & MOD_VF_TEX) k += 2;
    if (fmt & MOD_VF_COLOR) { ck = k; k += 4; }
    if (fmt & MOD_VF_LIGHT) lk = k;
    if (st->lm_on && !lm_texture()) {
        /* the colours, times the light map's at each vertex, as a colour array of their own */
        if ((size_t)n * 4 > fold_cap) { fold_cap = (size_t)n * 4; fold = xrealloc(fold, sizeof(float) * fold_cap); }
        for (int v = 0; v < n; v++) {
            const float *q = p + (size_t)v * (size_t)per;
            float m[3];
            lm_rgb(lk >= 0 ? q[lk] : st->lm_s, lk >= 0 ? q[lk + 1] : st->lm_t, m);
            const float *c = ck >= 0 ? q + ck : st->color;
            fold[v * 4] = c[0] * m[0]; fold[v * 4 + 1] = c[1] * m[1]; fold[v * 4 + 2] = c[2] * m[2]; fold[v * 4 + 3] = c[3];
        }
    }
    glVertexPointer(3, GL_FLOAT, stride, p);
    glEnableClientState(GL_VERTEX_ARRAY);
    k = 3;
    if (fmt & MOD_VF_TEX) { glTexCoordPointer(2, GL_FLOAT, stride, p + k); glEnableClientState(GL_TEXTURE_COORD_ARRAY); k += 2; }
    if (st->lm_on && !lm_texture()) { glColorPointer(4, GL_FLOAT, 0, fold); glEnableClientState(GL_COLOR_ARRAY); }
    else if (fmt & MOD_VF_COLOR) { glColorPointer(4, GL_FLOAT, stride, p + k); glEnableClientState(GL_COLOR_ARRAY); }
    if (fmt & MOD_VF_COLOR) k += 4;
    int lm_array = (fmt & MOD_VF_LIGHT) && st->lm_on && lm_texture() && GLX.client_active_texture;
    if (lm_array) {
        GLX.client_active_texture(SC_TEXTURE0 + 1);
        glTexCoordPointer(2, GL_FLOAT, stride, p + k);
        glEnableClientState(GL_TEXTURE_COORD_ARRAY);
        GLX.client_active_texture(SC_TEXTURE0);
    }
    if (fmt & MOD_VF_LIGHT) k += 2;
    if (fmt & MOD_VF_NORMAL) { glNormalPointer(GL_FLOAT, stride, p + k); glEnableClientState(GL_NORMAL_ARRAY); }
    glDrawArrays(mode, 0, n);
    glDisableClientState(GL_VERTEX_ARRAY);
    last = p + (size_t)(n - 1) * (size_t)per;
    k = 3;
    if (fmt & MOD_VF_TEX) { glDisableClientState(GL_TEXTURE_COORD_ARRAY); glTexCoord2f(last[k], last[k + 1]); k += 2; }
    if (st->lm_on && !lm_texture()) glDisableClientState(GL_COLOR_ARRAY);
    if (fmt & MOD_VF_COLOR) {
        if (!(st->lm_on && !lm_texture())) glDisableClientState(GL_COLOR_ARRAY);
        st->color[0] = last[k]; st->color[1] = last[k + 1]; st->color[2] = last[k + 2]; st->color[3] = last[k + 3];
        k += 4;
    }
    if (st->lm_on && !lm_texture() && n > 0) glColor4f(fold[(n - 1) * 4], fold[(n - 1) * 4 + 1], fold[(n - 1) * 4 + 2], fold[(n - 1) * 4 + 3]);
    else if (fmt & MOD_VF_COLOR) glColor4f(st->color[0], st->color[1], st->color[2], st->color[3]);
    if (fmt & MOD_VF_LIGHT) {
        if (lm_array) {
            GLX.client_active_texture(SC_TEXTURE0 + 1);
            glDisableClientState(GL_TEXTURE_COORD_ARRAY);
            GLX.client_active_texture(SC_TEXTURE0);
        }
        st->lm_s = last[k]; st->lm_t = last[k + 1];
        if (lm_array && GLX.multi_tex_coord) GLX.multi_tex_coord(SC_TEXTURE0 + 1, st->lm_s, st->lm_t);
        k += 2;
    }
    if (fmt & MOD_VF_NORMAL) { glDisableClientState(GL_NORMAL_ARRAY); glNormal3f(last[k], last[k + 1], last[k + 2]); }
}

static void replay_begin(DrawReplay *st) {
    memset(st, 0, sizeof *st);
    st->begun = 1;
    st->mode = GL_MODELVIEW;
    st->color[0] = st->color[1] = st->color[2] = st->color[3] = 1.0f;
    glPushAttrib(GL_ALL_ATTRIB_BITS);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
}

static void replay_end(DrawReplay *st) {
    if (!st->begun) return;
    while (st->adepth-- > 0) glPopAttrib();
    for (int u = 0; u < REPLAY_UNITS; u++) {
        if (!st->tdepth[u] && !(st->tsaved & 1 << u)) continue;
        if (GLX.active_texture) GLX.active_texture((GLenum)(SC_TEXTURE0 + u));
        else if (u) continue;
        glMatrixMode(GL_TEXTURE);
        while (st->tdepth[u]-- > 0) glPopMatrix();
        if (st->tsaved & 1 << u) {
            glLoadMatrixf(st->tmat[u]);
            /* the unit's texturing as it was (the attribute stack keeps every unit's; a driver that kept only the
             * active one's would leave the light map's or a hurt flash's unit on under the engine's drawing) */
            if (u && st->tenabled & 1 << u) glEnable(GL_TEXTURE_2D);
            else if (u) glDisable(GL_TEXTURE_2D);
        }
    }
    if (GLX.active_texture) GLX.active_texture(SC_TEXTURE0);
    if (st->pdepth > 0 || st->proj_saved) {
        glMatrixMode(GL_PROJECTION);
        while (st->pdepth-- > 0) glPopMatrix();
        if (st->proj_saved) glLoadMatrixf(st->proj);
    }
    glMatrixMode(GL_MODELVIEW);
    while (st->depth-- > 0) glPopMatrix();
    glPopMatrix();
    glPopAttrib();
    st->begun = 0;
}

static void replay_ops(DrawReplay *st, const ModDrawList *l);

/* r4 ---- a GUI recording's replay (forge_bridge.c, slopcraft.forge.GuiOps) borrows the world replay's handling of
 * what is not the GUI's own: the texture units past 0 (what a mod binds and enables on GL_TEXTURE1 and up, their
 * texture matrices), the light map (EntityRenderer.enableLightmap over a screen or the HUD: the engine's on unit 1,
 * or folded into the colours without multitexture) and the light map coordinates of vertices, under one state of its
 * own for the length of a drawing. The GUI replay keeps its own attribute push and matrices. */
static DrawReplay g_gui_st;

void mods_draw_gui_begin(void) {
    memset(&g_gui_st, 0, sizeof g_gui_st);
    g_gui_st.begun = 1;
    g_gui_st.mode = GL_MODELVIEW;
    g_gui_st.color[0] = g_gui_st.color[1] = g_gui_st.color[2] = g_gui_st.color[3] = 1.0f;
}

void mods_draw_gui_color(float r, float g, float b, float a) {
    g_gui_st.color[0] = r; g_gui_st.color[1] = g; g_gui_st.color[2] = b; g_gui_st.color[3] = a;
    apply_color(&g_gui_st);
}

void mods_draw_gui_unit(int unit) { replay_unit(&g_gui_st, unit); }
int  mods_draw_gui_unit_now(void) { return g_gui_st.unit; }
void mods_draw_gui_lightmap(int on) { replay_lightmap(&g_gui_st, on); }

void mods_draw_gui_multi_tex_coord(int unit, float s, float t) {
    glx_procs();
    if (unit == 1) { g_gui_st.lm_s = s; g_gui_st.lm_t = t; if (g_gui_st.lm_on && !lm_texture()) apply_color(&g_gui_st); }
    if (GLX.multi_tex_coord) GLX.multi_tex_coord((GLenum)(SC_TEXTURE0 + unit), s, t);
}

/* a Tessellator batch of the GUI's, drawn as the world replay draws one (its light map coordinates honoured) */
void mods_draw_gui_vertices(unsigned mode, int fmt, const float *p, int n) {
    draw_vertices(&g_gui_st, (GLenum)mode, fmt, p, n, mods_draw_vertex_floats(fmt));
}

void mods_draw_gui_end(void) {
    if (!g_gui_st.begun) return;
    glx_procs();
    if (g_gui_st.lm_on && lm_texture()) {
        replay_unit(&g_gui_st, 1);
        chunks_lightmap_bind(0);
    }
    for (int u = 1; u < REPLAY_UNITS; u++) {
        if (!(g_gui_st.tsaved & 1 << u) || !GLX.active_texture) continue;
        GLX.active_texture((GLenum)(SC_TEXTURE0 + u));
        glMatrixMode(GL_TEXTURE);
        glLoadMatrixf(g_gui_st.tmat[u]);
        if (g_gui_st.tenabled & 1 << u) glEnable(GL_TEXTURE_2D);
        else glDisable(GL_TEXTURE_2D);
    }
    if (g_gui_st.tsaved & 1 && GLX.active_texture) {
        GLX.active_texture(SC_TEXTURE0);
        glMatrixMode(GL_TEXTURE);
        glLoadMatrixf(g_gui_st.tmat[0]);
    }
    if (GLX.active_texture) GLX.active_texture(SC_TEXTURE0);
    glMatrixMode(GL_MODELVIEW);
    g_gui_st.begun = 0;
}

void mods_draw_replay(const ModDrawList *l) {
    DrawReplay st;
    if (!l || !l->nops) return;
    replay_begin(&st);
    replay_ops(&st, l);
    replay_end(&st);
}

static DrawReplay g_sessions[8];
static int g_session_top = -1;

void mods_draw_session_open(void) {
    if (g_session_top + 1 < (int)(sizeof g_sessions / sizeof g_sessions[0])) g_sessions[++g_session_top].begun = 0;
    else g_session_top++;                /* too deep: pieces at this level are replayed on their own */
}

void mods_draw_session_chunk(const ModDrawList *l) {
    if (!l || !l->nops) return;
    if (g_session_top < 0 || g_session_top >= (int)(sizeof g_sessions / sizeof g_sessions[0])) { mods_draw_replay(l); return; }
    DrawReplay *st = &g_sessions[g_session_top];
    if (!st->begun) replay_begin(st);
    replay_ops(st, l);
}

void mods_draw_session_close(const ModDrawList *rest) {
    if (g_session_top < 0) { mods_draw_replay(rest); return; }
    if (g_session_top >= (int)(sizeof g_sessions / sizeof g_sessions[0])) { g_session_top--; mods_draw_replay(rest); return; }
    DrawReplay *st = &g_sessions[g_session_top];
    if (st->begun) {
        if (rest && rest->nops) replay_ops(st, rest);
        replay_end(st);
    } else mods_draw_replay(rest);
    g_session_top--;
}

static void replay_ops(DrawReplay *st, const ModDrawList *l) {
    int fi = 0;
    int depth = st->depth, adepth = st->adepth;
    const char *bound = st->bound_buf[0] ? st->bound_buf : NULL;
    glx_procs();
    for (int i = 0; i < l->nops; i++) {
        switch (l->ops[i]) {
        case MOD_OP_PUSH:
            /* the projection and texture matrices have shallow stacks (GL guarantees 2): one push each - an
             * enchantment glint pushes the texture matrix once, a framebuffer's own view the projection */
            if (st->mode == GL_TEXTURE) { if (st->tdepth[st->unit] < 1) { glPushMatrix(); st->tdepth[st->unit]++; } }
            else if (st->mode == GL_PROJECTION) { if (st->pdepth < 1) { glPushMatrix(); st->pdepth++; } }
            else if (depth < 24) { glPushMatrix(); depth++; }
            break;
        case MOD_OP_POP:
            if (st->mode == GL_TEXTURE) { if (st->tdepth[st->unit] > 0) { glPopMatrix(); st->tdepth[st->unit]--; } }
            else if (st->mode == GL_PROJECTION) { if (st->pdepth > 0) { glPopMatrix(); st->pdepth--; } }
            else if (depth > 0) { glPopMatrix(); depth--; }
            break;
        case MOD_OP_MATRIX_MODE: {
            int m = l->ops[++i];
            if (m != GL_MODELVIEW && m != GL_PROJECTION && m != GL_TEXTURE) break;
            if (m == GL_PROJECTION && !st->proj_saved) { glGetFloatv(GL_PROJECTION_MATRIX, st->proj); st->proj_saved = 1; }
            if (m == GL_TEXTURE && !(st->tsaved & 1 << st->unit) && st->unit < REPLAY_UNITS) {
                glMatrixMode(GL_TEXTURE);
                glGetFloatv(GL_TEXTURE_MATRIX, st->tmat[st->unit]);
                st->tsaved |= 1 << st->unit;
            }
            st->mode = m;
            glMatrixMode((GLenum)m);
            break;
        }
        case MOD_OP_LOAD_IDENTITY: glLoadIdentity(); break;
        case MOD_OP_SKULL: {
            int type = l->ops[++i], face = l->ops[++i];
            float x = l->f[fi], y = l->f[fi + 1], z = l->f[fi + 2], rot = l->f[fi + 3], anim = l->f[fi + 4];
            fi += 5;
            glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_TEXTURE_BIT | GL_CURRENT_BIT);
            glEnable(GL_TEXTURE_2D);
            render_tile_skull(x, y, z, face, rot, type, NULL, anim);
            glPopAttrib();
            if (bound) bind_named(bound);
            break;
        }
        case MOD_OP_FOG: {
            int mode = l->ops[++i];
            float start = l->f[fi], end = l->f[fi + 1], density = l->f[fi + 2];
            fi += 3;
            if (mode) glFogi(GL_FOG_MODE, mode);
            if (start >= 0.0f) glFogf(GL_FOG_START, start);
            if (end >= 0.0f) glFogf(GL_FOG_END, end);
            if (density >= 0.0f) glFogf(GL_FOG_DENSITY, density);
            break;
        }
        case MOD_OP_TRANSLATE: glTranslatef(l->f[fi], l->f[fi + 1], l->f[fi + 2]); fi += 3; break;
        case MOD_OP_ROTATE: glRotatef(l->f[fi], l->f[fi + 1], l->f[fi + 2], l->f[fi + 3]); fi += 4; break;
        case MOD_OP_SCALE: glScalef(l->f[fi], l->f[fi + 1], l->f[fi + 2]); fi += 3; break;
        case MOD_OP_MULT_MATRIX: glMultMatrixf(l->f + fi); fi += 16; break;
        case MOD_OP_COLOR:
            st->color[0] = l->f[fi]; st->color[1] = l->f[fi + 1]; st->color[2] = l->f[fi + 2]; st->color[3] = l->f[fi + 3];
            fi += 4;
            apply_color(st);
            break;
        case MOD_OP_BIND: {
            int s = l->ops[++i];
            if (s >= 0 && s < l->nstr) {
                bind_named(l->strs[s]);
                if (st->unit == 0) {
                    snprintf(st->bound_buf, sizeof st->bound_buf, "%s", l->strs[s]);
                    bound = st->bound_buf;
                }
            }
            break;
        }
        case MOD_OP_ENABLE: { GLenum c = cap_of(l->ops[++i]); if (c) glEnable(c); break; }
        case MOD_OP_DISABLE: { GLenum c = cap_of(l->ops[++i]); if (c) glDisable(c); break; }
        case MOD_OP_DEPTH_MASK: glDepthMask(l->ops[++i] ? GL_TRUE : GL_FALSE); break;
        case MOD_OP_BLEND_FUNC: { int s = l->ops[++i], d = l->ops[++i]; glBlendFunc((GLenum)s, (GLenum)d); break; }
        case MOD_OP_LINE_WIDTH: glLineWidth(l->f[fi++]); break;
        case MOD_OP_ALPHA_FUNC: { int fn = l->ops[++i]; glAlphaFunc((GLenum)fn, l->f[fi++]); break; }
        case MOD_OP_SHADE: glShadeModel(l->ops[++i] ? GL_SMOOTH : GL_FLAT); break;
        case MOD_OP_DEPTH_FUNC: glDepthFunc((GLenum)l->ops[++i]); break;
        case MOD_OP_CULL_FACE: glCullFace((GLenum)l->ops[++i]); break;
        case MOD_OP_TEX_ENV: { int t = l->ops[++i], pn = l->ops[++i], v = l->ops[++i]; glTexEnvi((GLenum)t, (GLenum)pn, v); break; }
        case MOD_OP_TEX_ENV_COLOR: { int t = l->ops[++i], pn = l->ops[++i]; glTexEnvfv((GLenum)t, (GLenum)pn, l->f + fi); fi += 4; break; }
        case MOD_OP_FOGI: { int pn = l->ops[++i], v = l->ops[++i]; glFogi((GLenum)pn, v); break; }
        case MOD_OP_FOGF: glFogf((GLenum)l->ops[++i], l->f[fi++]); break;
        case MOD_OP_FOGV: glFogfv((GLenum)l->ops[++i], l->f + fi); fi += 4; break;
        case MOD_OP_STD_LIGHTING: std_lighting(l->ops[++i]); break;
        case MOD_OP_NORMAL: glNormal3f(l->f[fi], l->f[fi + 1], l->f[fi + 2]); fi += 3; break;
        case MOD_OP_PUSH_ATTRIB: { int m = l->ops[++i]; if (adepth < 12) { glPushAttrib((GLbitfield)m); adepth++; } break; }
        case MOD_OP_POP_ATTRIB: if (adepth > 0) { glPopAttrib(); adepth--; } break;
        case MOD_OP_LOAD_MATRIX:
            if (st->mode == GL_PROJECTION && !st->proj_saved) { glGetFloatv(GL_PROJECTION_MATRIX, st->proj); st->proj_saved = 1; }
            glLoadMatrixf(l->f + fi);
            fi += 16;
            break;
        case MOD_OP_CLEAR: glClear((GLbitfield)l->ops[++i] & (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT)); break;
        case MOD_OP_BLEND_COLOR: if (GLX.blend_color) GLX.blend_color(l->f[fi], l->f[fi + 1], l->f[fi + 2], l->f[fi + 3]); fi += 4; break;
        case MOD_OP_BLEND_EQUATION: { int m = l->ops[++i]; if (GLX.blend_equation) GLX.blend_equation((GLenum)m); break; }
        case MOD_OP_POLYGON_OFFSET: glPolygonOffset(l->f[fi], l->f[fi + 1]); fi += 2; break;
        case MOD_OP_ACTIVE_TEXTURE: replay_unit(st, l->ops[++i] - SC_TEXTURE0); break;
        case MOD_OP_MULTI_TEX_COORD: {
            int unit = l->ops[++i] - SC_TEXTURE0;
            float s = l->f[fi], t = l->f[fi + 1];
            fi += 2;
            if (unit == 1) { st->lm_s = s; st->lm_t = t; }
            if (unit >= 0 && unit < REPLAY_UNITS && GLX.multi_tex_coord && lm_texture()) GLX.multi_tex_coord((GLenum)(SC_TEXTURE0 + unit), s, t);
            else if (unit == 1 && st->lm_on) apply_color(st);
            break;
        }
        case MOD_OP_LIGHTMAP: replay_lightmap(st, l->ops[++i] != 0); break;
        case MOD_OP_CALL_GL_LIST: {
            /* a mod's own GL compiled into a list as it recorded one: run in its place (its state saved first, put
             * back when the pass is over) */
            GLuint list = (GLuint)l->ops[++i];
            if (g_mods_draw_raw_hook) g_mods_draw_raw_hook();
            if (list) glCallList(list);
            break;
        }
        case MOD_OP_BLEND_FUNC_SEPARATE: {
            /* OpenGlHelper.glBlendFunc: glBlendFuncSeparate where the context has it, the colour's factors for both
             * where it has not (vanilla's own fallback) */
            GLenum s = (GLenum)l->ops[i + 1], d = (GLenum)l->ops[i + 2], sa = (GLenum)l->ops[i + 3], da = (GLenum)l->ops[i + 4];
            i += 4;
            if (GLX.blend_func_separate) GLX.blend_func_separate(s, d, sa, da);
            else glBlendFunc(s, d);
            break;
        }
        case MOD_OP_DRAW: {
            int mode = l->ops[++i], fmt = l->ops[++i], n = l->ops[++i];
            int per = mods_draw_vertex_floats(fmt);
            draw_vertices(st, mode_of(mode), fmt, l->f + fi, n, per);
            fi += n * per;
            break;
        }
        case MOD_OP_TEXT: {
            int s = l->ops[++i], shadow = l->ops[++i];
            uint32_t color = (uint32_t)l->ops[++i];
            float x = l->f[fi], y = l->f[fi + 1];
            fi += 2;
            if (s >= 0 && s < l->nstr) {
                glEnable(GL_TEXTURE_2D);
                if (shadow) font_draw_shadow(l->strs[s], x, y, color);
                else font_draw(l->strs[s], x, y, color);
            }
            break;
        }
        case MOD_OP_ITEM: {
            /* RenderItem.renderItem(stack, transform): the engine's own item model, lit as the world around it */
            int id = l->ops[++i], dmg = l->ops[++i], xf = l->ops[++i];
            ItemStack st = stack_make(id, 1, dmg);
            float saved[3] = {g_rm.light[0], g_rm.light[1], g_rm.light[2]};
            g_rm.light[0] = g_rm.light[1] = g_rm.light[2] = 1.0f;
            glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_TEXTURE_BIT);
            glEnable(GL_TEXTURE_2D);
            rm_render_item(NULL, &st, xf < 0 ? XFS_FIXED : xf, 0);
            glPopAttrib();
            g_rm.light[0] = saved[0]; g_rm.light[1] = saved[1]; g_rm.light[2] = saved[2];
            stack_free(&st);
            if (bound) bind_named(bound);
            break;
        }
        case MOD_OP_BLOCK: {
            /* BlockRendererDispatcher.renderBlockBrightness(state, brightness): the engine's model of the state */
            int id = l->ops[++i], meta = l->ops[++i];
            float br = l->f[fi++];
            void render_block_brightness_state(BState st, int packed_light, float alpha);
            glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_TEXTURE_BIT | GL_CURRENT_BIT);
            glEnable(GL_TEXTURE_2D);
            glColor4f(br, br, br, 1.0f);
            if (id > 0 && id < 4096 && block_by_id(id)) render_block_brightness_state(block_state_from_legacy(id, meta & 15), -1, 1.0f);
            glPopAttrib();
            /* BlockModelRenderer.renderModelBrightness turns the matrix 90 degrees and leaves it turned; a caller such
             * as RenderTNTPrimed counts on that for what it draws next */
            glRotatef(90.0f, 0.0f, 1.0f, 0.0f);
            if (bound) bind_named(bound);
            break;
        }
        default:
            /* an op this build does not know: the list is corrupt from here on */
            i = l->nops;
            break;
        }
    }
    st->depth = depth;
    st->adepth = adepth;
}

/* ---- the front ends' passes --------------------------------------------------------------------------------- */

static ModDrawHooks g_hooks[4];
static int g_hook_count;
static ModDrawList g_scratch;

void mods_draw_hooks(const ModDrawHooks *h) {
    if (g_hook_count < 4) g_hooks[g_hook_count++] = *h;
    g_mods_draw_pass_hook = mods_draw_pass;
    if (h->frame) g_mods_draw_frame_hook = mods_draw_frame;
}

void mods_draw_frame(int passes, float partial, int width, int height) {
    for (int i = 0; i < g_hook_count; i++)
        if (g_hooks[i].frame) g_hooks[i].frame(g_hooks[i].ctx, passes, partial, width, height);
}

int mods_draw_active(void) { return g_hook_count > 0; }

/* each front end records into one list for the pass, which is replayed at once */
void mods_draw_pass(int pass, float partial, int width, int height) {
    frame_fbo_note();
    for (int i = 0; i < g_hook_count; i++) {
        if (!g_hooks[i].pass) continue;
        mods_draw_clear(&g_scratch);
        g_hooks[i].pass(g_hooks[i].ctx, pass, partial, width, height, &g_scratch);
        mods_draw_replay(&g_scratch);
    }
}

/* ---- a mod dimension's sky ---------------------------------------------------------------------------------- */

/* [luaevents] Up to four front ends answer for the dimensions they own - the Forge layer for its WorldProviders, the
 * Lua API for sc.dimensions.register's sky fields (mod_lua.c) - each frame hook saying 0 for a dimension that is not
 * its own; the fog events go to every one in turn, the Forge layer's first, then to the Lua mods' bus. */
#define MAX_SKY_HOOKS 4
static ModSkyHooks g_sky[MAX_SKY_HOOKS];
static int g_sky_count;

void mods_sky_hooks(const ModSkyHooks *h) { if (g_sky_count < MAX_SKY_HOOKS) g_sky[g_sky_count++] = *h; }
int mods_sky_hooks_count(void) { return g_sky_count; }

/* asked once per frame and dimension: the frame's partial tick and the game's frame counter tell the frames apart */
static int g_sky_owner = -1;    /* the front end whose answer the last frame is */
const ModSkyFrame *mods_sky_frame(int dim, float partial) {
    static ModSkyFrame f;
    static int have = -1, key_dim, key_frame, key_fps;
    static float key_partial;
    if (!g_sky_count || !mods_dimension_by_id(dim)) return NULL;
    if (have >= 0 && key_dim == dim && key_partial == partial && key_frame == g_game.frame_counter && key_fps == g_game.fps)
        return have ? &f : NULL;
    key_dim = dim; key_partial = partial; key_frame = g_game.frame_counter; key_fps = g_game.fps;
    have = 0;
    g_sky_owner = -1;
    for (int i = 0; i < g_sky_count && !have; i++) {
        if (!g_sky[i].frame) continue;
        memset(&f, 0, sizeof f);
        if (g_sky[i].frame(g_sky[i].ctx, dim, partial, &f)) { have = 1; g_sky_owner = i; }
    }
    return have ? &f : NULL;
}

/* IRenderHandler.render in place of the engine's sky (MOD_SKY_RENDERER), rain and snow (MOD_SKY_WEATHER) or
 * clouds (MOD_SKY_CLOUDS): recorded by the front end and replayed here, where the engine would have drawn its own */
int mods_sky_render(int dim, int what, float partial) {
    static ModDrawList l;
    const ModSkyFrame *f = mods_sky_frame(dim, partial);
    if (!f || !(f->flags & what) || g_sky_owner < 0 || !g_sky[g_sky_owner].render) return 0;
    mods_draw_clear(&l);
    if (!g_sky[g_sky_owner].render(g_sky[g_sky_owner].ctx, what, partial, &l)) return 0;
    mods_draw_replay(&l);
    return 1;
}

/* EntityViewRenderEvent.FogColors, at the end of EntityRenderer.updateFogColor */
void mods_sky_fog_colors(float partial, float *r, float *g, float *b) {
    for (int i = 0; i < g_sky_count; i++) {
        float c[3] = {*r, *g, *b};
        if (g_sky[i].fog_colors && g_sky[i].fog_colors(g_sky[i].ctx, partial, c)) { *r = c[0]; *g = c[1]; *b = c[2]; }
    }
    if (mods_active()) mods_event_fog_colors(partial, r, g, b);   /* [luaevents] the Lua mods' */
}

/* ForgeHooksClient.getFogDensity, first thing in EntityRenderer.setupFog: < 0 when no handler set one */
float mods_sky_fog_density(float partial) {
    float d = -1.0f;
    for (int i = 0; i < g_sky_count && d < 0.0f; i++) if (g_sky[i].fog_density) d = g_sky[i].fog_density(g_sky[i].ctx, partial);
    return mods_active() ? mods_event_fog_density(partial, d) : d;
}

/* ForgeHooksClient.onFogRender, after setupFog set its linear fog: what a handler set with GlStateManager.setFog*
 * replaces it */
void mods_sky_fog_render(int mode, float far_dist, float partial) {
    for (int i = 0; i < g_sky_count; i++) {
        float o[5];
        if (!g_sky[i].fog_render || !g_sky[i].fog_render(g_sky[i].ctx, mode, far_dist, partial, o)) continue;
        if (o[0] > 0.0f) glFogi(GL_FOG_MODE, (GLint)o[0]);
        if (o[1] >= 0.0f) glFogf(GL_FOG_START, o[1]);
        if (o[2] >= 0.0f) glFogf(GL_FOG_END, o[2]);
        if (o[3] >= 0.0f) glFogf(GL_FOG_DENSITY, o[3]);
        /* GL_FOG_DISTANCE_MODE_NV (a handler that asked GLContext for NV_fog_distance: only offered when the context has it) */
        if (o[4] > 0.0f) glFogi(0x855A, (GLint)o[4]);
    }
    /* [luaevents] the Lua mods' RenderFogEvent: the linear fog's start and end as they stand, which a handler may move */
    if (mods_active() && mods_listened(MOD_EV_RENDER_FOG)) {
        GLfloat st = 0.0f, en = 0.0f;
        glGetFloatv(GL_FOG_START, &st);
        glGetFloatv(GL_FOG_END, &en);
        if (mods_event_render_fog(mode, far_dist, partial, &st, &en)) {
            glFogf(GL_FOG_START, st);
            glFogf(GL_FOG_END, en);
        }
    }
}
