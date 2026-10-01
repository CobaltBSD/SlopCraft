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
#include "textures.h"
#include "model.h"
#include "gui.h"
#include "item.h"
#include "block.h"
#include "render_mobs.h"
#include "render_tile.h"
#include "game.h"
#include "platform.h"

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
    }
    return 0;
}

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

/* a texture by resource name, as TextureManager.bindTexture names it: the block atlas, or any png the engine can load */
static void bind_named(const char *name) {
    if (!strcmp(name, "minecraft:textures/atlas/blocks.png") || !strcmp(name, "textures/atlas/blocks.png") || !strcmp(name, "*blocks")) {
        glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
        return;
    }
    /* the engine's names: vanilla's path as it is, a mod's "ic2:textures/gui/x.png" as "textures/ic2/gui/x.png" */
    const char *colon = strchr(name, ':');
    char path[320];
    if (!colon || !strncmp(name, "minecraft:", 10)) snprintf(path, sizeof path, "%s", colon ? colon + 1 : name);
    else {
        const char *p = colon + 1, *slash = strchr(p, '/');
        if (slash) snprintf(path, sizeof path, "%.*s/%.*s/%s", (int)(slash - p), p, (int)(colon - name), name, slash + 1);
        else snprintf(path, sizeof path, "%s", p);
    }
    tex_bind(path);
}

/* One batch of vertices, straight from the list: the floats are laid out as the arrays want them, so a batch is one
 * draw call rather than a call per vertex attribute - a tile renderer's box is 24 vertices, and a hundred of them
 * were thousands of calls a frame. The arrays are left disabled afterwards, as vb_draw leaves them (render_util.c).
 * What glBegin/glEnd would leave behind is put back by hand: the last vertex's colour, texture coordinate and normal
 * are the current ones after it, which a following batch without colours is drawn in. */
static void draw_vertices(GLenum mode, int fmt, const float *p, int n, int per) {
    GLsizei stride = (GLsizei)(sizeof(float) * (size_t)per);
    const float *last;
    int k = 3;
    if (n <= 0) return;
    glVertexPointer(3, GL_FLOAT, stride, p);
    glEnableClientState(GL_VERTEX_ARRAY);
    if (fmt & MOD_VF_TEX) { glTexCoordPointer(2, GL_FLOAT, stride, p + k); glEnableClientState(GL_TEXTURE_COORD_ARRAY); k += 2; }
    if (fmt & MOD_VF_COLOR) { glColorPointer(4, GL_FLOAT, stride, p + k); glEnableClientState(GL_COLOR_ARRAY); k += 4; }
    if (fmt & MOD_VF_LIGHT) k += 2;
    if (fmt & MOD_VF_NORMAL) { glNormalPointer(GL_FLOAT, stride, p + k); glEnableClientState(GL_NORMAL_ARRAY); }
    glDrawArrays(mode, 0, n);
    glDisableClientState(GL_VERTEX_ARRAY);
    last = p + (size_t)(n - 1) * (size_t)per;
    k = 3;
    if (fmt & MOD_VF_TEX) { glDisableClientState(GL_TEXTURE_COORD_ARRAY); glTexCoord2f(last[k], last[k + 1]); k += 2; }
    if (fmt & MOD_VF_COLOR) { glDisableClientState(GL_COLOR_ARRAY); glColor4f(last[k], last[k + 1], last[k + 2], last[k + 3]); k += 4; }
    if (fmt & MOD_VF_LIGHT) k += 2;
    if (fmt & MOD_VF_NORMAL) { glDisableClientState(GL_NORMAL_ARRAY); glNormal3f(last[k], last[k + 1], last[k + 2]); }
}

/* GL 1.4's (or ARB_imaging's) entry points a recording may use: the context's own, looked up once */
typedef void (APIENTRY *BlendColorFn)(GLclampf, GLclampf, GLclampf, GLclampf);
typedef void (APIENTRY *BlendEquationFn)(GLenum);
static BlendColorFn blend_color_fn(void) {
    static int looked;
    static BlendColorFn fn;
    if (!looked) { looked = 1; fn = (BlendColorFn)(uintptr_t)plat_gl_proc("glBlendColor"); }
    return fn;
}
static BlendEquationFn blend_equation_fn(void) {
    static int looked;
    static BlendEquationFn fn;
    if (!looked) { looked = 1; fn = (BlendEquationFn)(uintptr_t)plat_gl_proc("glBlendEquation"); }
    return fn;
}

/* one replay's state, which carries over from one piece of a recording to the next */
typedef struct DrawReplay {
    int begun, depth, tdepth, texture_mode, adepth;
    char bound_buf[320];
} DrawReplay;

static void replay_begin(DrawReplay *st) {
    st->begun = 1;
    st->depth = st->tdepth = st->texture_mode = st->adepth = 0;
    st->bound_buf[0] = 0;
    glPushAttrib(GL_ALL_ATTRIB_BITS);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
}

static void replay_end(DrawReplay *st) {
    if (!st->begun) return;
    while (st->adepth-- > 0) glPopAttrib();
    if (st->tdepth > 0) {
        glMatrixMode(GL_TEXTURE);
        while (st->tdepth-- > 0) glPopMatrix();
    }
    glMatrixMode(GL_MODELVIEW);
    while (st->depth-- > 0) glPopMatrix();
    glPopMatrix();
    glPopAttrib();
    st->begun = 0;
}

static void replay_ops(DrawReplay *st, const ModDrawList *l);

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
    int depth = st->depth, tdepth = st->tdepth, texture_mode = st->texture_mode, adepth = st->adepth;
    const char *bound = st->bound_buf[0] ? st->bound_buf : NULL;
    for (int i = 0; i < l->nops; i++) {
        switch (l->ops[i]) {
        case MOD_OP_PUSH:
            /* the texture matrix has a shallow stack (GL guarantees 2): an enchantment glint pushes it once */
            if (texture_mode) { if (tdepth < 1) { glPushMatrix(); tdepth++; } }
            else if (depth < 24) { glPushMatrix(); depth++; }
            break;
        case MOD_OP_POP:
            if (texture_mode) { if (tdepth > 0) { glPopMatrix(); tdepth--; } }
            else if (depth > 0) { glPopMatrix(); depth--; }
            break;
        case MOD_OP_MATRIX_MODE: {
            int m = l->ops[++i];
            texture_mode = m == GL_TEXTURE;
            glMatrixMode(texture_mode ? GL_TEXTURE : GL_MODELVIEW);
            break;
        }
        case MOD_OP_LOAD_IDENTITY:
            /* only the texture matrix: the modelview is the engine's camera, which a recording is relative to */
            if (texture_mode) glLoadIdentity();
            break;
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
        case MOD_OP_COLOR: glColor4f(l->f[fi], l->f[fi + 1], l->f[fi + 2], l->f[fi + 3]); fi += 4; break;
        case MOD_OP_BIND: {
            int s = l->ops[++i];
            if (s >= 0 && s < l->nstr) {
                bind_named(l->strs[s]);
                snprintf(st->bound_buf, sizeof st->bound_buf, "%s", l->strs[s]);
                bound = st->bound_buf;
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
        case MOD_OP_PUSH_ATTRIB: { int m = l->ops[++i]; if (adepth < 12) { glPushAttrib((GLbitfield)m); adepth++; } break; }
        case MOD_OP_POP_ATTRIB: if (adepth > 0) { glPopAttrib(); adepth--; } break;
        case MOD_OP_LOAD_MATRIX: if (!texture_mode) glLoadMatrixf(l->f + fi); fi += 16; break;
        case MOD_OP_CLEAR: glClear((GLbitfield)l->ops[++i] & (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT)); break;
        case MOD_OP_BLEND_COLOR: { BlendColorFn f = blend_color_fn(); if (f) f(l->f[fi], l->f[fi + 1], l->f[fi + 2], l->f[fi + 3]); fi += 4; break; }
        case MOD_OP_BLEND_EQUATION: { BlendEquationFn f = blend_equation_fn(); int m = l->ops[++i]; if (f) f((GLenum)m); break; }
        case MOD_OP_POLYGON_OFFSET: glPolygonOffset(l->f[fi], l->f[fi + 1]); fi += 2; break;
        case MOD_OP_DRAW: {
            int mode = l->ops[++i], fmt = l->ops[++i], n = l->ops[++i];
            int per = mods_draw_vertex_floats(fmt);
            draw_vertices(mode_of(mode), fmt, l->f + fi, n, per);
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
    st->tdepth = tdepth;
    st->texture_mode = texture_mode;
    st->adepth = adepth;
}

/* ---- the front ends' passes --------------------------------------------------------------------------------- */

static ModDrawHooks g_hooks[4];
static int g_hook_count;
static ModDrawList g_scratch;

void mods_draw_hooks(const ModDrawHooks *h) {
    if (g_hook_count < 4) g_hooks[g_hook_count++] = *h;
    g_mods_draw_pass_hook = mods_draw_pass;
}

int mods_draw_active(void) { return g_hook_count > 0; }

/* each front end records into one list for the pass, which is replayed at once */
void mods_draw_pass(int pass, float partial, int width, int height) {
    for (int i = 0; i < g_hook_count; i++) {
        if (!g_hooks[i].pass) continue;
        mods_draw_clear(&g_scratch);
        g_hooks[i].pass(g_hooks[i].ctx, pass, partial, width, height, &g_scratch);
        mods_draw_replay(&g_scratch);
    }
}

/* ---- a mod dimension's sky ---------------------------------------------------------------------------------- */

static ModSkyHooks g_sky;
static int g_sky_set;

void mods_sky_hooks(const ModSkyHooks *h) { g_sky = *h; g_sky_set = 1; }

/* asked once per frame and dimension: the frame's partial tick and the game's frame counter tell the frames apart */
const ModSkyFrame *mods_sky_frame(int dim, float partial) {
    static ModSkyFrame f;
    static int have = -1, key_dim, key_frame, key_fps;
    static float key_partial;
    const ModDimensionDef *d;
    if (!g_sky_set || !g_sky.frame || !(d = mods_dimension_by_id(dim)) || d->java <= 0) return NULL;
    if (have >= 0 && key_dim == dim && key_partial == partial && key_frame == g_game.frame_counter && key_fps == g_game.fps)
        return have ? &f : NULL;
    key_dim = dim; key_partial = partial; key_frame = g_game.frame_counter; key_fps = g_game.fps;
    memset(&f, 0, sizeof f);
    have = g_sky.frame(g_sky.ctx, dim, partial, &f) ? 1 : 0;
    return have ? &f : NULL;
}

/* IRenderHandler.render in place of the engine's sky (MOD_SKY_RENDERER), rain and snow (MOD_SKY_WEATHER) or
 * clouds (MOD_SKY_CLOUDS): recorded by the front end and replayed here, where the engine would have drawn its own */
int mods_sky_render(int dim, int what, float partial) {
    static ModDrawList l;
    const ModSkyFrame *f = mods_sky_frame(dim, partial);
    if (!f || !(f->flags & what) || !g_sky.render) return 0;
    mods_draw_clear(&l);
    if (!g_sky.render(g_sky.ctx, what, partial, &l)) return 0;
    mods_draw_replay(&l);
    return 1;
}

/* EntityViewRenderEvent.FogColors, at the end of EntityRenderer.updateFogColor */
void mods_sky_fog_colors(float partial, float *r, float *g, float *b) {
    float c[3] = {*r, *g, *b};
    if (!g_sky_set || !g_sky.fog_colors) return;
    if (g_sky.fog_colors(g_sky.ctx, partial, c)) { *r = c[0]; *g = c[1]; *b = c[2]; }
}

/* ForgeHooksClient.getFogDensity, first thing in EntityRenderer.setupFog: < 0 when no handler set one */
float mods_sky_fog_density(float partial) {
    if (!g_sky_set || !g_sky.fog_density) return -1.0f;
    return g_sky.fog_density(g_sky.ctx, partial);
}

/* ForgeHooksClient.onFogRender, after setupFog set its linear fog: what a handler set with GlStateManager.setFog*
 * replaces it */
void mods_sky_fog_render(int mode, float far_dist, float partial) {
    float o[5];
    if (!g_sky_set || !g_sky.fog_render || !g_sky.fog_render(g_sky.ctx, mode, far_dist, partial, o)) return;
    if (o[0] > 0.0f) glFogi(GL_FOG_MODE, (GLint)o[0]);
    if (o[1] >= 0.0f) glFogf(GL_FOG_START, o[1]);
    if (o[2] >= 0.0f) glFogf(GL_FOG_END, o[2]);
    if (o[3] >= 0.0f) glFogf(GL_FOG_DENSITY, o[3]);
    /* GL_FOG_DISTANCE_MODE_NV (a handler that asked GLContext for NV_fog_distance: only offered when the context has it) */
    if (o[4] > 0.0f) glFogi(0x855A, (GLint)o[4]);
}
