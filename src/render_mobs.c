/* render_mobs.c - RenderManager (entity renderer registry, renderEntityStatic, shadows, fire, name tags),
 * Render / RenderLivingBase / RenderLiving core, and the shared layers LayerBipedArmor, LayerHeldItem,
 * LayerCustomHead, LayerElytra. GL 1.1 fixed function. */
#include "render_mobs.h"
#include "render_tile.h"
#include "render_world.h"
#include "game.h"
#include "gui.h"
#include "options.h"
#include "net.h"   /* scoreboard team colours on name tags */
#include "scoreboard.h"   /* scoreboard teams (commands agent) */
#include "model.h"
#include "blocks_internal.h"
#include "mods.h"   /* ModEntityDef: types only, reached through the hooks below */
#include "render_shader.h"
#include "render_gl.h"   /* gpt_mark: SC_GPUTIME's "ents" stretch */
#include "assets.h"
#include "ultrafps.h"   /* UltraFPS mode: render distances and detail */
#include "entity_internal.h"   /* world_entity_count / world_entity_at, entity_parts */
#include <stdlib.h>
#include <string.h>
#include <math.h>

/* optional pieces implemented by other files (weak so partial builds link) */
void render_mobs_register_passive(void) SC_WEAK;
void render_mobs_register_hostile(void) SC_WEAK;
void render_misc_register(void) SC_WEAK;
void render_player_register(void) SC_WEAK;
void render_item_stack_builtin(const ItemStack *st, int transform_slot) SC_WEAK;
void render_tile_skull(float x, float y, float z, int facing, float rotation, int skull_type, const Nbt *owner, float anim) SC_WEAK;

RenderMgr g_rm;

static void outline_mode(int on, uint32_t color);   /* GlStateManager.enableOutlineMode (below) */
static uint32_t team_color(Entity *e);              /* Render.getTeamColor */

/* ------------------------------------------------------------------ state helpers */
void rm_color(float r, float g, float b, float a) {
    if (g_rm.overlay_active < 0) return;   /* inside the overlay pass the overlay colour wins */
    glColor4f(r * g_rm.light[0], g * g_rm.light[1], b * g_rm.light[2], g_rm.alpha > 0.0f ? a * g_rm.alpha : a);
}

void rm_set_light_packed(int packed) {
    g_rm.light_packed = packed;
    if (g_rm.lm_unit) {
        /* OpenGlHelper.setLightmapTextureCoords: unit 1 multiplies after GL lighting, as in vanilla */
        chunks_lightmap_coords(packed);
        g_rm.light[0] = g_rm.light[1] = g_rm.light[2] = 1.0f;
        return;
    }
    uint32_t c = rw_lightmap_argb(packed);
    g_rm.light[0] = (float)(c >> 16 & 255) / 255.0f;
    g_rm.light[1] = (float)(c >> 8 & 255) / 255.0f;
    g_rm.light[2] = (float)(c & 255) / 255.0f;
}

void rm_lightmap_begin(void) {
    g_rm.lm_unit = chunks_lightmap_tex();
    if (g_rm.lm_unit) chunks_lightmap_bind(1);
}

void rm_lightmap_end(void) {
    if (g_rm.lm_unit) chunks_lightmap_bind(0);
    g_rm.lm_unit = 0;
}

void rm_light_rgb_at(World *w, int x, int y, int z, float rgb[3]) {
    int packed = w ? world_get_combined_light(w, x, y, z, 0) : 0xF000F0;
    if (g_rm.lm_unit) {
        g_rm.light_packed = packed;
        chunks_lightmap_coords(packed);
        rgb[0] = rgb[1] = rgb[2] = 1.0f;
        return;
    }
    uint32_t c = rw_lightmap_argb(packed);
    rgb[0] = (float)(c >> 16 & 255) / 255.0f;
    rgb[1] = (float)(c >> 8 & 255) / 255.0f;
    rgb[2] = (float)(c & 255) / 255.0f;
}

void rm_fullbright(void) { rm_set_light_packed(0xF000F0); }

void rm_bind(const char *path) { tex_bind(path); }

/* glBegin for the entity pass's primitive blocks (shadow, fire, leash, name plate backing; render_misc.c's item frame,
 * painting, arrow, XP orb), whose vertices go through rb_* and rb_end: one array draw (render_gl.h) of the vertices,
 * attributes and order immediate mode would submit. Between the models' buffer draws an immediate-mode block costs
 * this driver a switch of its own each time; an array draw does not. "entbatch" (SC_GLOFF=entbatch, the script's
 * "glpath entbatch 0|1") puts glBegin back, the rb_* setters then being the GL calls themselves. */
void rm_begin(GLenum mode) {
    static int on = -1;
    if (on < 0) glx_register("entbatch", &on);
    if (on) rb_begin(mode); else glBegin(mode);
}

void rm_lighting(int on) {
    if (!on) { glDisable(GL_LIGHTING); glDisable(GL_LIGHT0); glDisable(GL_LIGHT1); glDisable(GL_COLOR_MATERIAL); return; }
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glEnable(GL_LIGHT1);
    glEnable(GL_COLOR_MATERIAL);
    glColorMaterial(GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE);
    double n0 = sqrt((double)0.2f * 0.2f + 1.0 + (double)0.7f * 0.7f);
    float l0[4] = {(float)(0.2f / n0), (float)(1.0 / n0), (float)(-0.7f / n0), 0.0f};
    float l1[4] = {(float)(-0.2f / n0), (float)(1.0 / n0), (float)(0.7f / n0), 0.0f};
    float dif[4] = {0.6f, 0.6f, 0.6f, 1.0f}, zero[4] = {0, 0, 0, 1}, amb[4] = {0.4f, 0.4f, 0.4f, 1.0f};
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
}

void rm_lighting_off(void) { rm_lighting(0); }

float rm_interp_rot(float f, float f2, float f3) {
    float f4 = f2 - f;
    while (f4 < -180.0f) f4 += 360.0f;
    while (f4 >= 180.0f) f4 -= 360.0f;
    return f + f3 * f4;
}

int rm_main_hand_left(Entity *e) {
    if (e->kind == ENT_PLAYER && e->player) return !g_options.main_hand_right;
    return ent_int(e, "left_handed", 0);   /* another player's MAIN_HAND metadata, a mob's LeftHanded */
}

int rm_entity_light(Entity *e) {
    World *w = e->world ? e->world : g_rm.world;
    int x = floor_i(e->posX), z = floor_i(e->posZ);
    if (!w || !world_is_chunk_loaded(w, x >> 4, z >> 4)) return 0;
    return world_get_combined_light(w, x, floor_i(e->posY + (double)e->eyeHeight), z, 0);
}

static float light_brightness_table(World *w, int level) {
    float f1 = w && w->dimension == -1 ? 0.1f : 0.0f;
    float f = 1.0f - (float)level / 15.0f;
    return (1.0f - f) / (f * 3.0f + 1.0f) * (1.0f - f1) + f1;
}

float rm_entity_brightness(Entity *e) {
    World *w = e->world ? e->world : g_rm.world;
    int x = floor_i(e->posX), z = floor_i(e->posZ);
    if (!w || !world_is_chunk_loaded(w, x >> 4, z >> 4)) return 0.0f;
    return light_brightness_table(w, world_get_light(w, x, floor_i(e->posY + (double)e->eyeHeight), z, 1));
}

static void overlay_pass_begin(void) {
    glDepthFunc(GL_EQUAL);
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_LIGHTING);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColor4f(g_rm.overlay[0] * g_rm.light[0], g_rm.overlay[1] * g_rm.light[1], g_rm.overlay[2] * g_rm.light[2], g_rm.overlay[3]);
}

static void overlay_pass_end(void) {
    glDepthFunc(GL_LEQUAL);
    glEnable(GL_TEXTURE_2D);
    glEnable(GL_LIGHTING);
    glDisable(GL_BLEND);
    glColor4f(g_rm.light[0], g_rm.light[1], g_rm.light[2], 1.0f);
}

void rm_model_render(Model *m, Entity *e, float f, float f2, float f3, float f4, float f5, float scale) {
    if (!m) return;
    model_render(m, e, f, f2, f3, f4, f5, scale);
    if (g_rm.overlay_active > 0) {
        GLboolean blend = glIsEnabled(GL_BLEND);
        g_rm.overlay_active = -1;
        overlay_pass_begin();
        model_render(m, e, f, f2, f3, f4, f5, scale);
        overlay_pass_end();
        if (blend) glEnable(GL_BLEND);
        g_rm.overlay_active = 1;
    }
}

void rm_part_render(MPart *p, float scale) {
    mp_render(p, scale);
    if (g_rm.overlay_active > 0) {
        GLboolean blend = glIsEnabled(GL_BLEND);
        g_rm.overlay_active = -1;
        overlay_pass_begin();
        mp_render(p, scale);
        overlay_pass_end();
        if (blend) glEnable(GL_BLEND);
        g_rm.overlay_active = 1;
    }
}

/* ------------------------------------------------------------------ items */
static void apply_transform_side(const BakedModel *m, int slot, int left) {
    if (slot < 0 || slot > 5 || !m->has_display[slot]) return;
    const float *d = m->display[slot];
    float s = left ? -1.0f : 1.0f;
    glTranslatef(s * d[3], d[4], d[5]);
    glRotatef(d[0], 1, 0, 0);
    glRotatef(left ? -d[1] : d[1], 0, 1, 0);
    glRotatef(left ? -d[2] : d[2], 0, 0, 1);
    glScalef(d[6], d[7], d[8]);
}



void rm_render_item(Entity *holder, const ItemStack *st, int slot, int left) {
    if (stack_empty(st)) return;
    const BakedModel *m = item_model_for(st, holder, holder ? holder->world : NULL);
    if (!m) return;
    glPushMatrix();
    glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
    glColor4f(1, 1, 1, 1);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    /* ItemCameraTransforms.getTransform: the left hand reads its own entry, not the right-hand one negated */
    int xf = !left ? slot
           : slot == XFS_THIRD_PERSON ? XFS_THIRD_PERSON_LEFT
           : slot == XFS_FIRST_PERSON ? XFS_FIRST_PERSON_LEFT : slot;
    apply_transform_side(m, xf, left);
    glTranslatef(-0.5f, -0.5f, -0.5f);
    if (m->builtin == 1) {
        if (render_item_stack_builtin) {
            rm_color(1, 1, 1, 1);
            render_item_stack_builtin(st, slot);
        }
    } else {
        blockrender_item_model_rgb(m, st->id, st->damage, g_rm.light);   /* the lightmap colour, or white + unit 1 */
        if (item_has_effect(st)) render_item_glint(m);
    }
    glPopMatrix();
    glDisable(GL_BLEND);
    rm_color(1, 1, 1, 1);
}

int rm_stack_enchanted(const ItemStack *st) {
    if (stack_empty(st) || !st->tag) return 0;
    Nbt *e = nbt_get(st->tag, "ench");
    if (e && e->count > 0) return 1;
    e = nbt_get(st->tag, "StoredEnchantments");
    return e && e->count > 0;
}

void rm_enchant_glint(Entity *e, Model *m, float f, float f2, float partial, float f4, float f5, float f6, float scale) {
    float f8 = (float)e->ticksExisted + partial;
    glEnable(GL_BLEND);
    glDepthFunc(GL_EQUAL);
    glDepthMask(GL_FALSE);
    for (int i = 0; i < 2; i++) {
        glDisable(GL_LIGHTING);
        /* GL_SRC_COLOR, GL_ONE (or on OpenGL 1.1 the squared texture times the squared colour, render_glint.c) */
        int sq = render_glint_begin();
        glColor4f(sq ? 0.38f * 0.38f : 0.38f, sq ? 0.19f * 0.19f : 0.19f, sq ? 0.608f * 0.608f : 0.608f, 1.0f);
        glMatrixMode(GL_TEXTURE);
        glLoadIdentity();
        glScalef(0.33333334f, 0.33333334f, 0.33333334f);
        glRotatef(30.0f - (float)i * 60.0f, 0, 0, 1);
        glTranslatef(0.0f, f8 * (0.001f + (float)i * 0.003f) * 20.0f, 0.0f);
        glMatrixMode(GL_MODELVIEW);
        model_render(m, e, f, f2, f4, f5, f6, scale);
        glBlendFunc(GL_ONE, GL_ZERO);
    }
    glMatrixMode(GL_TEXTURE);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glEnable(GL_LIGHTING);
    glDepthMask(GL_TRUE);
    glDepthFunc(GL_LEQUAL);
    glDisable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
}

/* ------------------------------------------------------------------ name tags */
void rm_draw_nameplate(const char *text, float x, float y, float z, int n, float f4, float f5, int bl, int bl2) {
    glPushMatrix();
    glTranslatef(x, y, z);
    glNormal3f(0.0f, 1.0f, 0.0f);
    glRotatef(-f4, 0.0f, 1.0f, 0.0f);
    glRotatef((float)(bl ? -1 : 1) * f5, 1.0f, 0.0f, 0.0f);
    glScalef(-0.025f, -0.025f, 0.025f);
    glDisable(GL_LIGHTING);
    glDepthMask(GL_FALSE);
    if (!bl2) glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    int n2 = font_width(text) / 2;
    glDisable(GL_TEXTURE_2D);
    glColor4f(0.0f, 0.0f, 0.0f, 0.25f);
    rm_begin(GL_QUADS);
    rb_vertex3f((float)(-n2 - 1), (float)(-1 + n), 0.0f);
    rb_vertex3f((float)(-n2 - 1), (float)(8 + n), 0.0f);
    rb_vertex3f((float)(n2 + 1), (float)(8 + n), 0.0f);
    rb_vertex3f((float)(n2 + 1), (float)(-1 + n), 0.0f);
    rb_end();
    glEnable(GL_TEXTURE_2D);
    if (!bl2) {
        font_draw(text, (float)(-font_width(text) / 2), (float)n, 0x20FFFFFF);
        glEnable(GL_DEPTH_TEST);
    }
    glDepthMask(GL_TRUE);
    font_draw(text, (float)(-font_width(text) / 2), (float)n, bl2 ? 0x20FFFFFF : 0xFFFFFFFFu);
    glEnable(GL_LIGHTING);
    glDisable(GL_BLEND);
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    glPopMatrix();
}

static double dist_sq_to_view(Entity *e) {
    Entity *v = g_rm.view_entity;
    if (!v) return 0.0;
    double dx = e->posX - v->posX, dy = e->posY - v->posY, dz = e->posZ - v->posZ;
    return dx * dx + dy * dy + dz * dz;
}

void rm_name_label(Entity *e, const char *text, double x, double y, double z, int max) {
    if (!text || !*text || g_rm.in_gui) return;
    if (dist_sq_to_view(e) > (double)(max * max)) return;
    int sneak = entity_is_sneaking(e);
    float f3 = e->height + 0.5f - (sneak ? 0.25f : 0.0f);
    int n2 = !strcmp(text, "deadmau5") ? -10 : 0;
    rm_draw_nameplate(text, (float)x, (float)y + f3, (float)z, n2, g_rm.player_view_y, g_rm.player_view_x,
                      g_options.third_person_view == 2, sneak);
}

static const char *custom_name(Entity *e) {
    const char *n = ent_string(e, "custom_name");
    return n && *n ? n : NULL;
}

/* ------------------------------------------------------------------ RenderLivingBase */
LivingRenderer *rl_new(Model *model, float shadow_size, const char *texture) {
    LivingRenderer *r = xcalloc(1, sizeof *r);
    r->model = model;
    r->shadow_size = shadow_size;
    r->shadow_opaque = 1.0f;
    r->texture = texture;
    r->is_render_living = 1;
    return r;
}

void rl_add_layer(LivingRenderer *r, LayerFn fn, int combine, void *data) {
    if (r->layer_count >= (int)(sizeof r->layers / sizeof r->layers[0])) return;
    r->layers[r->layer_count].fn = fn;
    r->layers[r->layer_count].combine_textures = combine;
    r->layers[r->layer_count].data = data;
    r->layer_count++;
}

float rl_swing_progress(Entity *e, float partial) {
    float f2 = e->swingProgress - e->prevSwingProgress;
    if (f2 < 0.0f) f2 += 1.0f;
    return e->prevSwingProgress + f2 * partial;
}

void rl_bind_texture(LivingRenderer *r, Entity *e) {
    const char *t = r->get_texture ? r->get_texture(r, e) : r->texture;
    if (t) rm_bind(t);
}

void rl_apply_rotations_default(LivingRenderer *r, Entity *e, float f, float f2, float f3) {
    (void)f;
    glRotatef(180.0f - f2, 0.0f, 1.0f, 0.0f);
    if (e->deathTime > 0) {
        float f4 = ((float)e->deathTime + f3 - 1.0f) / 20.0f * 1.6f;
        f4 = (float)sqrt(f4);
        if (f4 > 1.0f) f4 = 1.0f;
        glRotatef(f4 * (r->death_max_rotation != 0.0f ? r->death_max_rotation : 90.0f), 0.0f, 0.0f, 1.0f);
    } else {
        const char *name = custom_name(e);
        if (name && (!strcmp(name, "Dinnerbone") || !strcmp(name, "Grumm"))) {
            glTranslatef(0.0f, e->height + 0.1f, 0.0f);
            glRotatef(180.0f, 0.0f, 0.0f, 1.0f);
        }
    }
}

void rl_render_model_default(LivingRenderer *r, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    if (e->invisible && !g_rm.outline) {   /* isVisible: !isInvisible() || renderOutlines */
        /* RenderLivingBase.renderModel: an invisible entity that is not invisible to the player (a scoreboard team
         * mate with seeFriendlyInvisibles, or any to a spectator) is drawn with the TRANSPARENT_MODEL profile
         * (commands agent) */
        if (sb_client_invisible_to_player(e)) return;
        float old = g_rm.alpha;
        g_rm.alpha = 0.15f;
        rm_color(1.0f, 1.0f, 1.0f, 1.0f);
        glDepthMask(GL_FALSE);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glAlphaFunc(GL_GREATER, 0.003921569f);
        rl_bind_texture(r, e);
        rm_model_render(r->model, e, f, f2, f3, f4, f5, f6);
        glDisable(GL_BLEND);
        glAlphaFunc(GL_GREATER, 0.1f);
        glDepthMask(GL_TRUE);
        g_rm.alpha = old;
        rm_color(1.0f, 1.0f, 1.0f, 1.0f);
        return;
    }
    rl_bind_texture(r, e);
    rm_model_render(r->model, e, f, f2, f3, f4, f5, f6);
}

/* RenderLivingBase.setBrightness / unsetBrightness with vanilla's own texture combiners (OpenGL 1.3's
 * texture_env_combine, 1.4's crossbar, three texture units - what every driver vanilla starts on has):
 *   unit 0  COMBINE: rgb = texture * primary colour, alpha = the texture's alpha (REPLACE);
 *   unit 1  (the lightmap's unit) INTERPOLATE: rgb = constant.rgb * constant.a + previous * (1 - constant.a), the
 *           constant being GL_TEXTURE_ENV_COLOR = the tint and its weight; alpha = previous;
 *   unit 2  TEXTURE_BRIGHTNESS (a white 16x16 texture) bound, rgb = previous * the lightmap (GL_TEXTURE1 through the
 *           crossbar), so the light still multiplies after the tint, as it does without one.
 * unsetBrightness puts the three units back as they were (unit 2 off). Only on the OpenGL 1.1 fallback - no
 * lightmap texture, units or combiners, where vanilla does not start - is the tint drawn as a second, depth-EQUAL
 * pass in the tint colour over the model instead (rm_model_render), the same mix up to the framebuffer's rounding. */
#define SC_TEXTURE0 0x84C0
#define SC_TEXTURE1 0x84C1
#define SC_TEXTURE2 0x84C2
#define SC_MAX_TEXTURE_UNITS 0x84E2
#define SC_COMBINE 0x8570
#define SC_COMBINE_RGB 0x8571
#define SC_COMBINE_ALPHA 0x8572
#define SC_INTERPOLATE 0x8575
#define SC_CONSTANT 0x8576
#define SC_PRIMARY_COLOR 0x8577
#define SC_PREVIOUS 0x8578
#define SC_SOURCE0_RGB 0x8580
#define SC_SOURCE1_RGB 0x8581
#define SC_SOURCE2_RGB 0x8582
#define SC_SOURCE0_ALPHA 0x8588
#define SC_OPERAND0_RGB 0x8590
#define SC_OPERAND1_RGB 0x8591
#define SC_OPERAND2_RGB 0x8592
#define SC_OPERAND0_ALPHA 0x8598
typedef void (APIENTRY *PFNActiveTextureRM)(GLenum);
static PFNActiveTextureRM p_rm_active_texture;
static int g_combiners = -1;       /* -1 not asked yet */
static GLuint g_brightness_tex;    /* RenderLivingBase.TEXTURE_BRIGHTNESS */
static int g_combined;             /* the combiners are set (unset_brightness restores them) */

static int combiners_ok(void) {
    if (g_combiners < 0) {
        const GlCaps *c = gl_caps();
        int combine = c->version >= 13 || gl_has_extension("GL_ARB_texture_env_combine");
        int crossbar = c->version >= 14 || gl_has_extension("GL_ARB_texture_env_crossbar");
        GLint units = 0;
        glGetIntegerv(SC_MAX_TEXTURE_UNITS, &units);
        p_rm_active_texture = (PFNActiveTextureRM)(uintptr_t)gl_proc_checked(c->version >= 13, "glActiveTexture", c->multitexture,
                                                                  "glActiveTextureARB");
        g_combiners = combine && crossbar && units >= 3 && p_rm_active_texture != NULL;
    }
    return g_combiners && chunks_lightmap_tex();
}

static void texenv_modulate(GLenum src0) {   /* COMBINE_RGB = MODULATE of (src0, ...) with SRC_COLOR operands */
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, SC_COMBINE);
    glTexEnvi(GL_TEXTURE_ENV, SC_COMBINE_RGB, GL_MODULATE);
    glTexEnvi(GL_TEXTURE_ENV, SC_SOURCE0_RGB, (GLint)src0);
    glTexEnvi(GL_TEXTURE_ENV, SC_OPERAND0_RGB, GL_SRC_COLOR);
    glTexEnvi(GL_TEXTURE_ENV, SC_OPERAND1_RGB, GL_SRC_COLOR);
}

static void combiners_set(const float color[4]) {
    if (!g_brightness_tex || !glIsTexture(g_brightness_tex)) {   /* a 16x16 white DynamicTexture */
        static uint8_t white[16 * 16 * 4];
        memset(white, 0xFF, sizeof white);
        glGenTextures(1, &g_brightness_tex);
        glBindTexture(GL_TEXTURE_2D, g_brightness_tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    }
    /* outside the world's entity pass (GuiInventory.drawEntityOnScreen) the lightmap's unit is off but still holds the
     * lightmap and its matrix, and the coordinates last set (OpenGlHelper.setLightmapTextureCoords: the hand's light,
     * for the inventory) are still the current ones: setBrightness's enableTexture2D brings it back, so vanilla's
     * tinted preview is darkened by that light - and stays so for the layers, until drawEntityOnScreen turns it off */
    if (!g_rm.lm_unit) chunks_lightmap_bind(1);
    p_rm_active_texture(SC_TEXTURE0);
    glEnable(GL_TEXTURE_2D);
    texenv_modulate(SC_TEXTURE0);
    glTexEnvi(GL_TEXTURE_ENV, SC_SOURCE1_RGB, SC_PRIMARY_COLOR);
    glTexEnvi(GL_TEXTURE_ENV, SC_COMBINE_ALPHA, GL_REPLACE);
    glTexEnvi(GL_TEXTURE_ENV, SC_SOURCE0_ALPHA, SC_TEXTURE0);
    glTexEnvi(GL_TEXTURE_ENV, SC_OPERAND0_ALPHA, GL_SRC_ALPHA);
    p_rm_active_texture(SC_TEXTURE1);
    glEnable(GL_TEXTURE_2D);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, SC_COMBINE);
    glTexEnvi(GL_TEXTURE_ENV, SC_COMBINE_RGB, SC_INTERPOLATE);
    glTexEnvi(GL_TEXTURE_ENV, SC_SOURCE0_RGB, SC_CONSTANT);
    glTexEnvi(GL_TEXTURE_ENV, SC_SOURCE1_RGB, SC_PREVIOUS);
    glTexEnvi(GL_TEXTURE_ENV, SC_SOURCE2_RGB, SC_CONSTANT);
    glTexEnvi(GL_TEXTURE_ENV, SC_OPERAND0_RGB, GL_SRC_COLOR);
    glTexEnvi(GL_TEXTURE_ENV, SC_OPERAND1_RGB, GL_SRC_COLOR);
    glTexEnvi(GL_TEXTURE_ENV, SC_OPERAND2_RGB, GL_SRC_ALPHA);
    glTexEnvi(GL_TEXTURE_ENV, SC_COMBINE_ALPHA, GL_REPLACE);
    glTexEnvi(GL_TEXTURE_ENV, SC_SOURCE0_ALPHA, SC_PREVIOUS);
    glTexEnvi(GL_TEXTURE_ENV, SC_OPERAND0_ALPHA, GL_SRC_ALPHA);
    glTexEnvfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, color);
    p_rm_active_texture(SC_TEXTURE2);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, g_brightness_tex);
    texenv_modulate(SC_PREVIOUS);
    glTexEnvi(GL_TEXTURE_ENV, SC_SOURCE1_RGB, SC_TEXTURE1);
    glTexEnvi(GL_TEXTURE_ENV, SC_COMBINE_ALPHA, GL_REPLACE);
    glTexEnvi(GL_TEXTURE_ENV, SC_SOURCE0_ALPHA, SC_PREVIOUS);
    glTexEnvi(GL_TEXTURE_ENV, SC_OPERAND0_ALPHA, GL_SRC_ALPHA);
    p_rm_active_texture(SC_TEXTURE0);
}

/* unsetBrightness: vanilla leaves units 0 and 1 in COMBINE modes that compute what GL_MODULATE does, which is the
 * mode the rest of this renderer sets them to; unit 2 off with nothing bound */
static void combiners_unset(void) {
    p_rm_active_texture(SC_TEXTURE0);
    glEnable(GL_TEXTURE_2D);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    p_rm_active_texture(SC_TEXTURE1);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    p_rm_active_texture(SC_TEXTURE2);
    glDisable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, 0);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    p_rm_active_texture(SC_TEXTURE0);
}

/* setBrightness: returns 1 when a tint applies, with the combiners set (or the overlay pass armed) */
static int set_brightness(LivingRenderer *r, Entity *e, float partial, int combine) {
    int n = r->color_multiplier ? r->color_multiplier(r, e, rm_entity_brightness(e), partial) : 0;
    int has_mult = (n >> 24 & 0xFF) > 0;
    int hurt = e->hurtTime > 0 || e->deathTime > 0;
    if (!has_mult && !hurt) return 0;
    if (!has_mult && !combine) return 0;
    if (hurt) {
        g_rm.overlay[0] = 1.0f; g_rm.overlay[1] = 0.0f; g_rm.overlay[2] = 0.0f; g_rm.overlay[3] = 0.3f;
    } else {
        g_rm.overlay[0] = (float)(n >> 16 & 0xFF) / 255.0f;
        g_rm.overlay[1] = (float)(n >> 8 & 0xFF) / 255.0f;
        g_rm.overlay[2] = (float)(n & 0xFF) / 255.0f;
        /* RenderLivingBase.setBrightness writes 1 - alpha into GL_TEXTURE_ENV_COLOR: the constant is the
         * interpolation weight of the overlay colour, so a creeper's alpha 51 means a near-white flash. */
        g_rm.overlay[3] = 1.0f - (float)(n >> 24 & 0xFF) / 255.0f;
    }
    if (combiners_ok()) {
        combiners_set(g_rm.overlay);
        g_combined = 1;
        return 1;
    }
    g_rm.overlay_active = 1;
    return 1;
}

/* unsetBrightness */
static void unset_brightness(void) {
    if (g_combined) { combiners_unset(); g_combined = 0; }
    g_rm.overlay_active = 0;
}

/* RenderLivingBase.canRenderName, which decides whether Render.renderLivingLabel draws the name: the scoreboard
 * team's nameTagVisibility first */
static int can_render_name_living(LivingRenderer *r, Entity *e) {
    if (g_rm.in_gui) return 0;
    /* every way through below ends in "no name, no tag" for an entity other than a player without a custom name, so
     * its team (a UUID formatted and looked up per mob per frame) is not asked; the lookups have no side effects
     * (SC_TEAMFAST=0: asked anyway, scoreboard.c) */
    static int fast = -1;
    if (fast < 0) { const char *s = getenv("SC_TEAMFAST"); fast = !(s && !strcmp(s, "0")); }
    if (fast && e->kind != ENT_PLAYER && !custom_name(e)) return 0;
    /* RenderLivingBase.canRenderName: flag = !isInvisibleToPlayer(mc.player); an entity (other than the player) on a
     * scoreboard team answers by the team's nameTagVisibility and skips the gui / view entity / riding checks
     * (commands agent: scoreboard teams from the client mirror) */
    int flag = !sb_client_invisible_to_player(e);
    int team = sb_client_name_visible(e, flag);
    if (team == 0) return 0;
    /* (in a portal's view the camera is a copy of the view entity: the real one is still its own camera) */
    int is_view = e == g_rm.view_entity || (g_rm_portal_view && g_rm.viewer && e == &g_rm.viewer->e);
    if (team < 0 && (g_options.hide_gui || is_view || !flag || e->passenger_count > 0)) return 0;
    if (e->kind == ENT_PLAYER) return 1;
    const char *name = custom_name(e);
    if (!name) return 0;
    if (!r->is_render_living) return 1;
    return ent_int(e, "custom_name_visible", 0) || e == g_rm.pointed;
}

int  (*g_rm_render_event_hook)(Entity *e, int player, int phase, double x, double y, double z, float partial);
void (*g_rm_layers_hook)(Entity *e, float limb_swing, float limb_amount, float partial, float age, float head_yaw,
                         float head_pitch, float scale);
int  (*g_rm_hand_hook)(int hand, float partial, float pitch, float swing, float equip, const ItemStack *stack);
unsigned g_rm_player_layers = ~0u;

void rl_do_render(LivingRenderer *r, Entity *e, double x, double y, double z, float yaw, float partial) {
    (void)yaw;
    Model *m = r->model;
    /* Forge's RenderLivingBase.doRender: RenderLivingEvent.Pre first, which a handler may cancel */
    if (g_rm_render_event_hook && g_rm_render_event_hook(e, 0, 0, x, y, z, partial)) return;
    glPushMatrix();
    glDisable(GL_CULL_FACE);
    m->swing_progress = rl_swing_progress(e, partial);
    m->is_riding = ent_int(e, "riding", 0);
    m->is_child = ent_is_child(e);
    if (m->is_biped) ((ModelBiped *)m)->main_hand_left = rm_main_hand_left(e);
    float f4 = rm_interp_rot(e->prevRenderYawOffset, e->renderYawOffset, partial);
    float f5 = rm_interp_rot(e->prevRotationYawHead, e->rotationYawHead, partial);
    float f6 = f5 - f4;
    if (m->is_riding) {
        float f3 = wrap_degrees(f6);
        if (f3 < -85.0f) f3 = -85.0f;
        if (f3 >= 85.0f) f3 = 85.0f;
        f4 = f5 - f3;
        if (f3 * f3 > 2500.0f) f4 += f3 * 0.2f;
        f6 = f5 - f4;
    }
    float f7 = e->prevRotationPitch + (e->rotationPitch - e->prevRotationPitch) * partial;
    glTranslatef((float)x, (float)y, (float)z);
    float f3 = r->handle_rotation_float ? r->handle_rotation_float(r, e, partial) : (float)e->ticksExisted + partial;
    if (r->apply_rotations) r->apply_rotations(r, e, f3, f4, partial);
    else rl_apply_rotations_default(r, e, f3, f4, partial);
    glEnable(GL_NORMALIZE);
    glScalef(-1.0f, -1.0f, 1.0f);
    if (r->pre_render) r->pre_render(r, e, partial);
    glTranslatef(0.0f, -1.501f, 0.0f);
    float f8 = 0.0625f;
    float f9 = 0.0f, f10 = 0.0f;
    if (!m->is_riding) {
        f9 = e->prevLimbSwingAmount + (e->limbSwingAmount - e->prevLimbSwingAmount) * partial;
        f10 = e->limbSwing - e->limbSwingAmount * (1.0f - partial);
        if (m->is_child) f10 *= 3.0f;
        if (f9 > 1.0f) f9 = 1.0f;
    }
    glEnable(GL_ALPHA_TEST);
    model_living_anims(m, e, f10, f9, partial);
    model_set_angles(m, f10, f9, f3, f6, f7, f8, e);
    rm_color(1, 1, 1, 1);
    /* RenderLivingBase.doRender: renderLayers is skipped for a spectator player */
    int layers = !(e->kind == ENT_PLAYER && (e->player ? e->player->game_type == 3 : entity_is_spectator(e)));
    /* UltraFPS "Entity Detail": beyond its distance the model alone - no armour, held items or other layers */
    int lod_far = g_ultrafps && ultra_entity_lod_far(dist_sq_to_view(e));
    if (lod_far) layers = 0;
    if (g_rm.outline) {
        /* setScoreTeamColor (lighting and the lightmap texture off), enableOutlineMode(getTeamColor) */
        glDisable(GL_LIGHTING);
        chunks_lightmap_texturing(0);
        glEnable(GL_COLOR_MATERIAL);
        outline_mode(1, team_color(e));
        if (r->render_model) r->render_model(r, e, f10, f9, f3, f6, f7, f8);
        else rl_render_model_default(r, e, f10, f9, f3, f6, f7, f8);
        for (int i = 0; layers && i < r->layer_count; i++)
            if (e->kind != ENT_PLAYER || g_rm_player_layers & 1u << i) r->layers[i].fn(r, e, f10, f9, partial, f3, f6, f7, f8, r->layers[i].data);
        if (layers && g_rm_layers_hook) g_rm_layers_hook(e, f10, f9, partial, f3, f6, f7, f8);
        outline_mode(0, 0);
        glDisable(GL_COLOR_MATERIAL);
        glEnable(GL_LIGHTING);                     /* unsetScoreTeamColor */
        chunks_lightmap_texturing(g_rm.lm_unit);
        glEnable(GL_CULL_FACE);
        glPopMatrix();
        return;                                    /* Render.doRender: no name while renderOutlines */
    }
    int bl = set_brightness(r, e, partial, 1);
    if (r->render_model) r->render_model(r, e, f10, f9, f3, f6, f7, f8);
    else rl_render_model_default(r, e, f10, f9, f3, f6, f7, f8);
    if (bl) unset_brightness();
    glDepthMask(GL_TRUE);
    for (int i = 0; layers && i < r->layer_count; i++) {
        if (e->kind == ENT_PLAYER && !(g_rm_player_layers & 1u << i)) continue;
        int b2 = set_brightness(r, e, partial, r->layers[i].combine_textures);
        rm_color(1, 1, 1, 1);
        r->layers[i].fn(r, e, f10, f9, partial, f3, f6, f7, f8, r->layers[i].data);
        if (b2) unset_brightness();
    }
    g_rm.overlay_active = 0;
    /* the layers a mod added to the renderer, after vanilla's (renderLayers walks them in the order added) */
    if (layers && g_rm_layers_hook) { rm_color(1, 1, 1, 1); g_rm_layers_hook(e, f10, f9, partial, f3, f6, f7, f8); }
    rm_color(1, 1, 1, 1);
    glEnable(GL_CULL_FACE);
    glPopMatrix();
    /* Render.doRender -> RenderLivingBase.renderName (UltraFPS "Entity Detail": far mobs lose their name tags,
     * players keep theirs), between Forge's RenderLivingEvent.Specials.Pre - a handler may cancel the name tag - and
     * .Post ([luaevents]: phases 2 and 3 of the hook, the Lua mods' only) */
    int specials = !g_rm_render_event_hook || !g_rm_render_event_hook(e, 0, 2, x, y, z, partial);
    if (specials && (!lod_far || e->kind == ENT_PLAYER) && can_render_name_living(r, e)) {
        double d4 = dist_sq_to_view(e);
        float lim = entity_is_sneaking(e) ? 32.0f : 64.0f;
        if (d4 < (double)(lim * lim)) {
            const char *name = custom_name(e);
            if (!name && e->kind == ENT_PLAYER) name = net_player_entity_name(e);   /* EntityPlayer.getName: the profile */
            if (name) {
                glAlphaFunc(GL_GREATER, 0.1f);
                char tag[192];
                /* RenderPlayer.renderEntityName: within 10 blocks the belowName objective's "<score> <name>" goes first
                 * and lifts the name (commands agent) */
                if (e->kind == ENT_PLAYER && d4 < 100.0 && sb_client_below_name(e, tag, sizeof tag)) {
                    rm_name_label(e, tag, x, y, z, 64);
                    y += (double)(9.0f * 1.15f * 0.025f);
                }
                /* getDisplayName: ScorePlayerTeam.formatPlayerName(getTeam(), name) (commands agent) */
                rm_name_label(e, sb_client_decorate(e, name, tag, sizeof tag), x, y, z, 64);
            }
        }
    }
    if (specials && g_rm_render_event_hook) g_rm_render_event_hook(e, 0, 3, x, y, z, partial);   /* Specials.Post */
    if (g_rm_render_event_hook) g_rm_render_event_hook(e, 0, 1, x, y, z, partial);   /* RenderLivingEvent.Post */
}

/* ------------------------------------------------------------------ layers */
ArmorLayerData *armor_layer_data(Model *legs, Model *armor) {
    ArmorLayerData *d = xcalloc(1, sizeof *d);
    d->legs = legs;
    d->armor = armor;
    return d;
}

/* armor item ids 298..317: material leather, chainmail, iron, diamond, gold; slot order helmet, chest, legs, boots */
static const char *const ARMOR_MAT[5] = {"leather", "chainmail", "iron", "diamond", "gold"};

static void biped_slot_visible(ModelBiped *mb, int slot) {
    mdl_biped_set_visible(mb, 0);
    switch (slot) {
    case 5: mb->head->show = 1; mb->headwear->show = 1; break;
    case 4: mb->body->show = 1; mb->right_arm->show = 1; mb->left_arm->show = 1; break;
    case 3: mb->body->show = 1; mb->right_leg->show = 1; mb->left_leg->show = 1; break;
    case 2: mb->right_leg->show = 1; mb->left_leg->show = 1; break;
    default: break;
    }
}

/* LayerArmorBase.renderArmorLayer for a mod's ItemArmor: its texture from ForgeHooksClient.getArmorTexture (the
 * material's "<domain>:textures/models/armor/<name>_layer_<n>.png" unless the item names its own), its colour and
 * overlay as a dyeable piece has them, on vanilla's biped armour model. 0 when the piece is not a mod's armour. */
static int render_mod_armor_slot(LivingRenderer *r, Entity *e, const ItemStack *st, float f, float f2, float f3, float f4,
                                 float f5, float f6, float f7, ArmorLayerData *d, int slot) {
    const Item *it = item_by_id(st->id);
    int fl = 0, rgb = -1, tfl = 0;
    char path[256];
    if (!it || it->mod_handle <= 0 || !g_item_mod_hooks || !g_item_mod_hooks->armor_texture) return 0;
    if (stack_mod_equip_slot(st, &fl) != slot || !(fl & 1)) return 0;
    if (!g_item_mod_hooks->armor_texture(e, st, slot, 0, path, (int)sizeof path, &rgb, &tfl)) return 1;
    Model *m = slot == 3 ? d->legs : d->armor;
    if (!m) return 1;
    model_copy_attributes(m, r->model);
    model_living_anims(m, e, f, f2, f3);
    if (m->is_biped) biped_slot_visible((ModelBiped *)m, slot);
    rm_bind(path);
    if (rgb >= 0) {
        /* a coloured piece: the dyed layer, then the overlay when it has one (vanilla's leather) */
        rm_color((float)(rgb >> 16 & 255) / 255.0f, (float)(rgb >> 8 & 255) / 255.0f, (float)(rgb & 255) / 255.0f, 1.0f);
        model_render(m, e, f, f2, f4, f5, f6, f7);
        int has_overlay = tfl & 1;
        if (has_overlay && g_item_mod_hooks->armor_texture(e, st, slot, 1, path, (int)sizeof path, &rgb, &tfl)) {
            rm_bind(path);
            rm_color(1, 1, 1, 1);
            model_render(m, e, f, f2, f4, f5, f6, f7);
        }
    } else {
        rm_color(1, 1, 1, 1);
        model_render(m, e, f, f2, f4, f5, f6, f7);
    }
    if (rm_stack_enchanted(st)) rm_enchant_glint(e, m, f, f2, f3, f4, f5, f6, f7);
    rm_color(1, 1, 1, 1);
    return 1;
}

static void render_armor_slot(LivingRenderer *r, Entity *e, float f, float f2, float f3, float f4, float f5, float f6, float f7, ArmorLayerData *d, int slot) {
    const ItemStack *st = ent_equipment(e, slot);
    if (!stack_empty(st) && st->id > 317 && render_mod_armor_slot(r, e, st, f, f2, f3, f4, f5, f6, f7, d, slot)) return;
    if (!stack_empty(st) && st->id > 317) {
        /* a Lua mod's armour: its own material texture, "<mod>:<name>" as an ArmorMaterial's name is */
        const Item *it = item_by_id(st->id);
        const char *tex = item_armor_texture(it);
        if (!tex || it->kind != ITEM_ARMOR || EQ_FEET + it->armor_slot != slot) return;
        Model *m = slot == 3 ? d->legs : d->armor;
        if (!m) return;
        model_copy_attributes(m, r->model);
        model_living_anims(m, e, f, f2, f3);
        if (m->is_biped) biped_slot_visible((ModelBiped *)m, slot);
        const char *colon = strchr(tex, ':');
        char path[256];
        if (colon) snprintf(path, sizeof path, "textures/%.*s/models/armor/%s_layer_%d.png", (int)(colon - tex), tex, colon + 1, slot == 3 ? 2 : 1);
        else snprintf(path, sizeof path, "textures/models/armor/%s_layer_%d.png", tex, slot == 3 ? 2 : 1);
        rm_bind(path);
        rm_color(1, 1, 1, 1);
        model_render(m, e, f, f2, f4, f5, f6, f7);
        if (rm_stack_enchanted(st)) rm_enchant_glint(e, m, f, f2, f3, f4, f5, f6, f7);
        rm_color(1, 1, 1, 1);
        return;
    }
    if (stack_empty(st) || st->id < 298 || st->id > 317) return;
    int k = st->id - 298, mat = k / 4, piece = k % 4;   /* piece 0 helmet 1 chest 2 legs 3 boots */
    static const int PIECE_SLOT[4] = {5, 4, 3, 2};
    if (PIECE_SLOT[piece] != slot) return;
    int legs = slot == 3;
    Model *m = legs ? d->legs : d->armor;
    if (!m) return;
    model_copy_attributes(m, r->model);
    model_living_anims(m, e, f, f2, f3);
    if (m->is_biped) biped_slot_visible((ModelBiped *)m, slot);
    char path[96];
    snprintf(path, sizeof path, "textures/models/armor/%s_layer_%d.png", ARMOR_MAT[mat], legs ? 2 : 1);
    rm_bind(path);
    if (mat == 0) {
        int color = 10511680;
        Nbt *disp = st->tag ? nbt_get(st->tag, "display") : NULL;
        if (disp && nbt_get(disp, "color")) color = (int)nbt_int(disp, "color", 10511680);
        rm_color((float)(color >> 16 & 255) / 255.0f, (float)(color >> 8 & 255) / 255.0f, (float)(color & 255) / 255.0f, 1.0f);
        model_render(m, e, f, f2, f4, f5, f6, f7);
        snprintf(path, sizeof path, "textures/models/armor/%s_layer_%d_overlay.png", ARMOR_MAT[mat], legs ? 2 : 1);
        rm_bind(path);
    }
    rm_color(1, 1, 1, 1);
    model_render(m, e, f, f2, f4, f5, f6, f7);
    if (rm_stack_enchanted(st)) rm_enchant_glint(e, m, f, f2, f3, f4, f5, f6, f7);
    rm_color(1, 1, 1, 1);
}

void layer_biped_armor(LivingRenderer *r, Entity *e, float f, float f2, float f3, float f4, float f5, float f6, float f7, void *data) {
    ArmorLayerData *d = data;
    render_armor_slot(r, e, f, f2, f3, f4, f5, f6, f7, d, 4);
    render_armor_slot(r, e, f, f2, f3, f4, f5, f6, f7, d, 3);
    render_armor_slot(r, e, f, f2, f3, f4, f5, f6, f7, d, 2);
    render_armor_slot(r, e, f, f2, f3, f4, f5, f6, f7, d, 5);
}

static void render_held(LivingRenderer *r, Entity *e, const ItemStack *st, int left) {
    if (stack_empty(st)) return;
    glPushMatrix();
    if (r->model->post_render_arm) r->model->post_render_arm(r->model, 0.0625f, left ? SIDE_LEFT : SIDE_RIGHT);
    if (entity_is_sneaking(e)) glTranslatef(0.0f, 0.2f, 0.0f);
    glRotatef(-90.0f, 1.0f, 0.0f, 0.0f);
    glRotatef(180.0f, 0.0f, 1.0f, 0.0f);
    glTranslatef((float)(left ? -1 : 1) / 16.0f, 0.125f, -0.625f);
    rm_render_item(e, st, XFS_THIRD_PERSON, left);
    glPopMatrix();
}

void layer_held_item(LivingRenderer *r, Entity *e, float f, float f2, float f3, float f4, float f5, float f6, float f7, void *data) {
    (void)f; (void)f2; (void)f3; (void)f4; (void)f5; (void)f6; (void)f7; (void)data;
    int right_handed = !rm_main_hand_left(e);
    const ItemStack *main = ent_equipment(e, 0), *off = ent_equipment(e, 1);
    const ItemStack *left_st = right_handed ? off : main;
    const ItemStack *right_st = right_handed ? main : off;
    if (stack_empty(left_st) && stack_empty(right_st)) return;
    glPushMatrix();
    if (r->model->is_child) {
        glTranslatef(0.0f, 0.75f, 0.0f);
        glScalef(0.5f, 0.5f, 0.5f);
    }
    render_held(r, e, right_st, 0);
    render_held(r, e, left_st, 1);
    glPopMatrix();
}

void layer_custom_head(LivingRenderer *r, Entity *e, float f, float f2, float f3, float f4, float f5, float f6, float f7, void *data) {
    (void)r; (void)f2; (void)f4; (void)f5; (void)f6;
    MPart *head = data;
    const ItemStack *st = ent_equipment(e, 5);
    if (stack_empty(st)) return;
    const char *type = ent_type(e);
    int villager = !strcmp(type, "minecraft:villager") || !strcmp(type, "minecraft:zombie_villager");
    int is_armor_helmet = st->id >= 298 && st->id <= 317 && (st->id - 298) % 4 == 0;
    if (!is_armor_helmet && st->id > 317) {
        /* "!(item instanceof ItemArmor) || armorType != HEAD": a mod's helmet is LayerBipedArmor's to draw */
        int fl = 0;
        const Item *hi = item_by_id(st->id);
        if ((hi && hi->kind == ITEM_ARMOR && hi->armor_slot == 3) || (stack_mod_equip_slot(st, &fl) == EQ_HEAD && (fl & 1)))
            is_armor_helmet = 1;
    }
    glPushMatrix();
    if (entity_is_sneaking(e)) glTranslatef(0.0f, 0.2f, 0.0f);
    if (ent_is_child(e) && strcmp(type, "minecraft:villager")) {
        glTranslatef(0.0f, 0.5f * f7, 0.0f);
        glScalef(0.7f, 0.7f, 0.7f);
        glTranslatef(0.0f, 16.0f * f7, 0.0f);
    }
    mp_post_render(head, 0.0625f);
    rm_color(1, 1, 1, 1);
    if (st->id == 397) {
        glScalef(1.1875f, -1.1875f, -1.1875f);
        if (villager) glTranslatef(0.0f, 0.0625f, 0.0f);
        const Nbt *owner = st->tag ? nbt_get(st->tag, "SkullOwner") : NULL;
        if (render_tile_skull) render_tile_skull(-0.5f, 0.0f, -0.5f, FACE_UP, 180.0f, st->damage, owner, f);
    } else if (!is_armor_helmet) {
        glTranslatef(0.0f, -0.25f, 0.0f);
        glRotatef(180.0f, 0.0f, 1.0f, 0.0f);
        glScalef(0.625f, -0.625f, -0.625f);
        if (villager) glTranslatef(0.0f, 0.1875f, 0.0f);
        rm_render_item(e, st, XFS_HEAD, 0);
    }
    glPopMatrix();
    (void)f3;
}

void layer_elytra(LivingRenderer *r, Entity *e, float f, float f2, float f3, float f4, float f5, float f6, float f7, void *data) {
    (void)r; (void)data;
    const ItemStack *st = ent_equipment(e, 4);
    if (stack_empty(st) || st->id != 443) return;
    static Model *elytra;
    if (!elytra) elytra = model_get("ModelElytra");
    if (!elytra) return;
    rm_color(1, 1, 1, 1);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ZERO);
    /* a player's own elytra texture, or its cape when it wears one (AbstractClientPlayer.getLocationElytra /
     * getLocationCape) */
    const char *tex = e->kind == ENT_PLAYER ? render_player_elytra_texture(e) : NULL;
    rm_bind(tex ? tex : "textures/entity/elytra.png");
    glPushMatrix();
    glTranslatef(0.0f, 0.0f, 0.125f);
    model_set_angles(elytra, f, f2, f4, f5, f6, f7, e);
    model_render(elytra, e, f, f2, f4, f5, f6, f7);
    if (rm_stack_enchanted(st)) rm_enchant_glint(e, elytra, f, f2, f3, f4, f5, f6, f7);
    glDisable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glPopMatrix();
}

/* ------------------------------------------------------------------ registry */
static StrMap g_renderers;
static int g_inited;

void render_register(const EntityRenderDef *def) {
    EntityRenderDef *d = xmalloc(sizeof *d);
    *d = *def;
    if (d->living && d->living->shadow_opaque == 0.0f) d->living->shadow_opaque = 1.0f;
    if (!d->living && d->shadow_opaque == 0.0f) d->shadow_opaque = 1.0f;
    strmap_put(&g_renderers, def->type, d);
}

const EntityRenderDef *render_lookup(const char *type) { return type ? strmap_get(&g_renderers, type) : NULL; }

/* Mod mobs (mods.h). Forge mods call RenderingRegistry.registerEntityRenderingHandler with a renderer of their
 * own; a mod mob here borrows a vanilla one, because a renderer needs a ModelBase subclass written in C and a
 * manifest cannot express one. Borrowing means copying the EntityRenderDef under the new registry name, and -
 * when the mod gave a texture - copying the LivingRenderer too so the re-skin does not change the mob it was
 * borrowed from. Reached through pointers because render_mobs.o is linked into programs with no mod loader. */
int (*g_mods_entity_count_hook)(void);
const ModEntityDef *(*g_mods_entity_at_hook)(int i);
int (*g_mods_entity_render_hook)(const ModEntityDef *d);   /* [luaent] a mob drawn with a model of its own */

static void register_mod_renderers(void) {
    int count = g_mods_entity_count_hook ? g_mods_entity_count_hook() : 0;
    for (int i = 0; i < count; i++) {
        const ModEntityDef *d = g_mods_entity_at_hook(i);
        const EntityRenderDef *base;
        EntityRenderDef def;
        char full[160];
        if (!d || d->legacy_id < 0) continue;
        /* [luaent] a Lua mob with a model built in code: its own RenderLiving (mod_lua_mob.c); [bodies] a Lua body:
         * its own renderer (mod_lua_body.c) */
        if (g_mods_entity_render_hook && g_mods_entity_render_hook(d)) continue;
        if (!d->base[0] && !d->model[0]) continue;   /* an entity of the mod's own kind: its Java draws it */
        if (d->java_render) continue;                 /* a Forge mob its own Render draws (Draw's entity pass) */
        snprintf(full, sizeof full, "minecraft:%s", d->model[0] ? d->model : d->base);
        base = render_lookup(full);
        if (!base) base = render_lookup(d->model[0] ? d->model : d->base);
        if (!base) { log_warn("mods: %s:%s has no renderer to borrow from \"%s\"", d->mod, d->name,
                              d->model[0] ? d->model : d->base); continue; }
        def = *base;
        snprintf(full, sizeof full, "%s:%s", d->mod, d->name);
        def.type = xstrdup(full);
        if (d->texture[0] && base->living) {
            LivingRenderer *r = xmalloc(sizeof *r);
            char *tex = xmalloc(160);
            *r = *base->living;
            const char *colon = strchr(d->texture, ':');
            if (colon) {
                /* a ResourceLocation (a Forge renderer's getEntityTexture): the mod layer's path form puts the
                 * namespace after the first segment, "textures/<mod>/entity/x.png" (mods.c, split_mod_path) */
                const char *path = colon + 1, *slash = strchr(path, '/');
                if (slash) snprintf(tex, 160, "%.*s/%.*s/%s", (int)(slash - path), path, (int)(colon - d->texture), d->texture, slash + 1);
                else snprintf(tex, 160, "%s", path);
            } else snprintf(tex, 160, "textures/entity/%s.png", d->texture);
            r->texture = tex;
            r->get_texture = NULL;          /* the borrowed one would answer with the borrowed mob's skin */
            def.living = r;
        }
        render_register(&def);
    }
}

void render_mobs_init(void) {
    if (g_inited) return;
    g_inited = 1;
    g_rm.light[0] = g_rm.light[1] = g_rm.light[2] = 1.0f;
    g_rm.render_shadow = 1;
    if (render_player_register) render_player_register();
    if (render_mobs_register_passive) render_mobs_register_passive();
    if (render_mobs_register_hostile) render_mobs_register_hostile();
    if (render_misc_register) render_misc_register();
    register_mod_renderers();      /* after the vanilla ones: a mod borrows from them */
}

/* ------------------------------------------------------------------ shadow & fire (Render) */
static void shadow_single(World *w, BState st, double d, double d2, double d3, int bx, int by, int bz, float f, float f2, double d4, double d5, double d6) {
    if (!blk_full_cube(st)) return;
    double d7 = ((double)f - (d2 - ((double)by + d5)) / 2.0) * 0.5 * (double)light_brightness_table(w, world_get_light(w, bx, by, bz, 1));
    if (d7 < 0.0) return;
    if (d7 > 1.0) d7 = 1.0;
    const Block *b = bs_block(st);
    AABB bb = b->cls->bounding_box(b, st, w, bx, by - 1, bz);
    double d8 = (double)bx + bb.minX + d4, d9 = (double)bx + bb.maxX + d4;
    double d10 = (double)by + bb.minY + d5 + 0.015625;
    double d11 = (double)bz + bb.minZ + d6, d12 = (double)bz + bb.maxZ + d6;
    float f3 = (float)((d - d8) / 2.0 / (double)f2 + 0.5), f4 = (float)((d - d9) / 2.0 / (double)f2 + 0.5);
    float f5 = (float)((d3 - d11) / 2.0 / (double)f2 + 0.5), f6 = (float)((d3 - d12) / 2.0 / (double)f2 + 0.5);
    /* glVertex3d: GL keeps the position as floats, rounded to nearest as the cast does */
    rb_color4f(1, 1, 1, (float)d7);
    rb_texcoord2f(f3, f5); rb_vertex3f((float)d8, (float)d10, (float)d11);
    rb_texcoord2f(f3, f6); rb_vertex3f((float)d8, (float)d10, (float)d12);
    rb_texcoord2f(f4, f6); rb_vertex3f((float)d9, (float)d10, (float)d12);
    rb_texcoord2f(f4, f5); rb_vertex3f((float)d9, (float)d10, (float)d11);
}

static void render_shadow(Entity *e, double d, double d2, double d3, float f, float partial, float size) {
    World *w = g_rm.world;
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    rm_bind("textures/misc/shadow.png");
    glDepthMask(GL_FALSE);
    float f3 = size;
    /* EntityLiving only: players and armor stands (whose isChild is isSmall) keep the full size */
    if (e->kind != ENT_PLAYER && !entity_is_type(e, "armor_stand") && ent_is_child(e)) f3 *= 0.5f;
    double d4 = e->lastTickPosX + (e->posX - e->lastTickPosX) * (double)partial;
    double d5 = e->lastTickPosY + (e->posY - e->lastTickPosY) * (double)partial;
    double d6 = e->lastTickPosZ + (e->posZ - e->lastTickPosZ) * (double)partial;
    int x0 = floor_i(d4 - (double)f3), x1 = floor_i(d4 + (double)f3);
    int y0 = floor_i(d5 - (double)f3), y1 = floor_i(d5);
    int z0 = floor_i(d6 - (double)f3), z1 = floor_i(d6 + (double)f3);
    double d7 = d - d4, d8 = d2 - d5, d9 = d3 - d6;
    rm_begin(GL_QUADS);
    for (int x = x0; x <= x1; x++)
        for (int y = y0; y <= y1; y++)
            for (int z = z0; z <= z1; z++) {
                if (y - 1 < 0 || y - 1 > 255) continue;
                BState st = world_get_state(w, x, y - 1, z);
                const Block *b = bs_block(st);
                if (b->cls->render_type(b, st) == RENDER_INVISIBLE || world_get_light(w, x, y, z, 1) <= 3) continue;
                shadow_single(w, st, d, d2, d3, x, y, z, f, f3, d7, d8, d9);
            }
    rb_end();
    glColor4f(1, 1, 1, 1);
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
}

/* RenderLiving.renderLeash: two twisted strips of untextured quads from the mob's shoulder to the holder's hand
 * (or to the fence knot). d/d2/d3 are the mob's position relative to the camera. */
static void render_leash(Entity *e, double d, double d2, double d3, float partial) {
    double hx = (double)ent_float(e, "leash.x", 0.0f), hy = (double)ent_float(e, "leash.y", 0.0f),
           hz = (double)ent_float(e, "leash.z", 0.0f);
    if (hx == 0.0 && hy == 0.0 && hz == 0.0) return;
    d2 -= (1.6 - (double)e->height) * 0.5;
    double holder_x = hx - g_rm.view_x, holder_y = hy - g_rm.view_y, holder_z = hz - g_rm.view_z;
    double yaw = (double)(e->prevRenderYawOffset + (e->renderYawOffset - e->prevRenderYawOffset) * partial) * 0.01745329238474369
                 + 1.5707963267948966;
    double ox = cos(yaw) * (double)e->width * 0.4, oz = sin(yaw) * (double)e->width * 0.4;
    d += ox;
    d3 += oz;
    double dx = holder_x - d, dy = holder_y - (d2 + (1.6 - (double)e->height) * 0.5), dz = holder_z - d3;
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_LIGHTING);
    glDisable(GL_CULL_FACE);
    for (int pass = 0; pass < 2; pass++) {
        rm_begin(GL_TRIANGLE_STRIP);
        for (int i = 0; i <= 24; i++) {
            float r = 0.5f, g = 0.4f, b = 0.3f;
            if (i % 2 == 0) { r *= 0.7f; g *= 0.7f; b *= 0.7f; }
            float t = (float)i / 24.0f;
            double sag = d2 + dy * (double)(t * t + t) * 0.5 + (double)((24.0f - (float)i) / 18.0f + 0.125f);
            rb_color4f(r, g, b, 1.0f);
            if (pass == 0) {   /* glVertex3d: the position as floats, rounded to nearest */
                rb_vertex3f((float)(d + dx * (double)t), (float)sag, (float)(d3 + dz * (double)t));
                rb_vertex3f((float)(d + dx * (double)t + 0.025), (float)(sag + 0.025), (float)(d3 + dz * (double)t));
            } else {
                rb_vertex3f((float)(d + dx * (double)t), (float)(sag + 0.025), (float)(d3 + dz * (double)t));
                rb_vertex3f((float)(d + dx * (double)t + 0.025), (float)sag, (float)(d3 + dz * (double)t + 0.025));
            }
        }
        rb_end();
    }
    glColor4f(1, 1, 1, 1);
    glEnable(GL_CULL_FACE);
    glEnable(GL_LIGHTING);
    glEnable(GL_TEXTURE_2D);
}

static void render_on_fire(Entity *e, double d, double d2, double d3) {
    int s0 = models_find_sprite("blocks/fire_layer_0"), s1 = models_find_sprite("blocks/fire_layer_1");
    if (s0 < 0 || s1 < 0) return;
    const Sprite *sp0 = models_sprite(s0), *sp1 = models_sprite(s1);
    glDisable(GL_LIGHTING);
    glPushMatrix();
    glTranslatef((float)d, (float)d2, (float)d3);
    float f2 = e->width * 1.4f;
    glScalef(f2, f2, f2);
    float f3 = 0.5f, f5 = e->height / f2, f6 = (float)(e->posY - e->bb.minY);
    glRotatef(-g_rm.player_view_y, 0.0f, 1.0f, 0.0f);
    glTranslatef(0.0f, 0.0f, -0.3f + (float)(int)f5 * 0.02f);
    glColor4f(1, 1, 1, 1);
    float f7 = 0.0f;
    int n = 0;
    glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
    rm_begin(GL_QUADS);
    while (f5 > 0.0f) {
        const Sprite *sp = n % 2 == 0 ? sp0 : sp1;
        float u0 = sp->u0, v0 = sp->v0, u1 = sp->u1, v1 = sp->v1;
        if (n / 2 % 2 == 0) { float t = u1; u1 = u0; u0 = t; }
        rb_texcoord2f(u1, v1); rb_vertex3f(f3, 0.0f - f6, f7);
        rb_texcoord2f(u0, v1); rb_vertex3f(-f3, 0.0f - f6, f7);
        rb_texcoord2f(u0, v0); rb_vertex3f(-f3, 1.4f - f6, f7);
        rb_texcoord2f(u1, v0); rb_vertex3f(f3, 1.4f - f6, f7);
        f5 -= 0.45f;
        f6 -= 0.45f;
        f3 *= 0.9f;
        f7 += 0.03f;
        n++;
    }
    rb_end();
    glPopMatrix();
    glEnable(GL_LIGHTING);
}

/* ------------------------------------------------------------------ RenderManager.renderDebugBoundingBox (F3+B) */
static int g_debug_bb;

int rm_toggle_debug_bounding_box(void) { g_debug_bb = !g_debug_bb; return g_debug_bb; }

/* RenderGlobal.drawBoundingBox: one line strip, the connecting segments at alpha 0 (dropped by the alpha test) */
static void draw_bounding_box(double d, double d2, double d3, double d4, double d5, double d6, float r, float g, float b, float a) {
#define BV(x, y, z, al) (glColor4f(r, g, b, al), glVertex3d(x, y, z))
    glBegin(GL_LINE_STRIP);
    BV(d, d2, d3, 0.0f); BV(d, d2, d3, a); BV(d4, d2, d3, a); BV(d4, d2, d6, a); BV(d, d2, d6, a); BV(d, d2, d3, a);
    BV(d, d5, d3, a); BV(d4, d5, d3, a); BV(d4, d5, d6, a); BV(d, d5, d6, a); BV(d, d5, d3, a);
    BV(d, d5, d6, 0.0f); BV(d, d2, d6, a); BV(d4, d5, d6, 0.0f); BV(d4, d2, d6, a); BV(d4, d5, d3, 0.0f);
    BV(d4, d2, d3, a); BV(d4, d2, d3, 0.0f);
    glEnd();
#undef BV
}

/* the white bounding box, the green boxes of its parts (the dragon's MultiPartEntityPart; drawn from their boxes
 * relative to the camera, moved by the part's own last step times the partial tick, as vanilla does), the red
 * eye-height slab (living entities) and the blue 2-block look vector */
static void render_debug_bounding_box(Entity *e, double d, double d2, double d3, float partial) {
    glDepthMask(GL_FALSE);
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_LIGHTING);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    GLint shade;
    glGetIntegerv(GL_SHADE_MODEL, &shade);
    glShadeModel(GL_FLAT);   /* the entity pass runs flat-shaded: a segment takes its end vertex's alpha */
    float f3 = e->width / 2.0f;
    AABB bb = e->bb;
    draw_bounding_box(bb.minX - e->posX + d, bb.minY - e->posY + d2, bb.minZ - e->posZ + d3,
                      bb.maxX - e->posX + d, bb.maxY - e->posY + d2, bb.maxZ - e->posZ + d3, 1.0f, 1.0f, 1.0f, 1.0f);
    Entity **parts;
    int np = entity_parts(e, &parts);
    for (int i = 0; i < np; i++) {
        const Entity *p = parts[i];
        double d4 = (p->posX - p->prevPosX) * (double)partial, d5 = (p->posY - p->prevPosY) * (double)partial;
        double d6 = (p->posZ - p->prevPosZ) * (double)partial;
        draw_bounding_box(p->bb.minX - g_rm.view_x + d4, p->bb.minY - g_rm.view_y + d5, p->bb.minZ - g_rm.view_z + d6,
                          p->bb.maxX - g_rm.view_x + d4, p->bb.maxY - g_rm.view_y + d5, p->bb.maxZ - g_rm.view_z + d6,
                          0.25f, 1.0f, 0.0f, 1.0f);
    }
    float eye = entity_get_eye_height(e);
    if (entity_is_living(e) || e->kind == ENT_PLAYER)
        draw_bounding_box(d - (double)f3, d2 + (double)eye - (double)0.01f, d3 - (double)f3,
                          d + (double)f3, d2 + (double)eye + (double)0.01f, d3 + (double)f3, 1.0f, 0.0f, 0.0f, 1.0f);
    Vec3d look = entity_look(e, partial);
    glBegin(GL_LINE_STRIP);
    glColor4ub(0, 0, 255, 255);
    glVertex3d(d, d2 + (double)eye, d3);
    glVertex3d(d + look.x * 2.0, d2 + (double)eye + look.y * 2.0, d3 + look.z * 2.0);
    glEnd();
    glShadeModel((GLenum)shade);
    glEnable(GL_TEXTURE_2D);
    glEnable(GL_LIGHTING);
    glEnable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
    glColor4f(1, 1, 1, 1);
}

/* Render.renderOffsetAABB: the box untextured and white, its faces with their normals (POSITION_NORMAL), moved by
 * (x, y, z) */
static void render_offset_aabb(const AABB *b, double x, double y, double z) {
    glDisable(GL_TEXTURE_2D);
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    glPushMatrix();
    glTranslated(x, y, z);
    glBegin(GL_QUADS);
    glNormal3f(0.0f, 0.0f, -1.0f);
    glVertex3d(b->minX, b->maxY, b->minZ); glVertex3d(b->maxX, b->maxY, b->minZ);
    glVertex3d(b->maxX, b->minY, b->minZ); glVertex3d(b->minX, b->minY, b->minZ);
    glNormal3f(0.0f, 0.0f, 1.0f);
    glVertex3d(b->minX, b->minY, b->maxZ); glVertex3d(b->maxX, b->minY, b->maxZ);
    glVertex3d(b->maxX, b->maxY, b->maxZ); glVertex3d(b->minX, b->maxY, b->maxZ);
    glNormal3f(0.0f, -1.0f, 0.0f);
    glVertex3d(b->minX, b->minY, b->minZ); glVertex3d(b->maxX, b->minY, b->minZ);
    glVertex3d(b->maxX, b->minY, b->maxZ); glVertex3d(b->minX, b->minY, b->maxZ);
    glNormal3f(0.0f, 1.0f, 0.0f);
    glVertex3d(b->minX, b->maxY, b->maxZ); glVertex3d(b->maxX, b->maxY, b->maxZ);
    glVertex3d(b->maxX, b->maxY, b->minZ); glVertex3d(b->minX, b->maxY, b->minZ);
    glNormal3f(-1.0f, 0.0f, 0.0f);
    glVertex3d(b->minX, b->minY, b->maxZ); glVertex3d(b->minX, b->maxY, b->maxZ);
    glVertex3d(b->minX, b->maxY, b->minZ); glVertex3d(b->minX, b->minY, b->minZ);
    glNormal3f(1.0f, 0.0f, 0.0f);
    glVertex3d(b->maxX, b->minY, b->minZ); glVertex3d(b->maxX, b->maxY, b->minZ);
    glVertex3d(b->maxX, b->maxY, b->maxZ); glVertex3d(b->maxX, b->minY, b->maxZ);
    glEnd();
    glPopMatrix();
    glEnable(GL_TEXTURE_2D);
}

/* Render.doRenderShadowAndFire: the shadow, then the fire */
static void do_render_shadow_and_fire(Entity *e, const EntityRenderDef *d, double x, double y, double z, float partial) {
    float size = d->living ? d->living->shadow_size : d->shadow_size;
    float opaque = d->living ? d->living->shadow_opaque : d->shadow_opaque;
    /* the Entity Shadows option alone decides (graphics mode does not matter) */
    if (g_options.entity_shadows && size > 0.0f && !e->invisible && g_rm.render_shadow) {
        double dx = e->posX - g_rm.view_x, dy = e->posY - g_rm.view_y, dz = e->posZ - g_rm.view_z;
        double dist = dx * dx + dy * dy + dz * dz;
        float f3 = (float)((1.0 - dist / 256.0) * (double)opaque);
        if (f3 > 0.0f) render_shadow(e, x, y, z, f3, partial, size);
    }
    /* Entity.canRenderOnFire = isBurning (a charging blaze burns without fire ticks) */
    if (entity_is_burning(e) && !(e->kind == ENT_PLAYER && e->player && e->player->game_type == 3))
        render_on_fire(e, x, y, z);
}

/* RenderManager.renderEntity: the renderer's doRender, then Render.doRenderShadowAndFire, the leash and the F3+B box */
void rm_render_entity(Entity *e, double x, double y, double z, float yaw, float partial, int shadow_and_fire) {
    const EntityRenderDef *d = render_lookup(ent_type(e));
    if (!d) {
        /* RenderEntity: RenderManager.getEntityClassRenderObject's fallback (the renderer registered for Entity.class)
         * for an entity class nothing registered a renderer for - a mod's. Its bounding box, then Render.doRender's
         * renderName (getAlwaysRenderNameTagForRender && hasCustomName) unless outlines are being drawn; its
         * shadowSize is 0, so doRenderShadowAndFire draws only the fire. */
        AABB bb = e->bb;
        render_offset_aabb(&bb, x - e->lastTickPosX, y - e->lastTickPosY, z - e->lastTickPosZ);
        if (!g_rm.outline && !g_rm.in_gui && ent_int(e, "custom_name_visible", 0) && custom_name(e))
            rm_name_label(e, custom_name(e), x, y, z, 64);
        if (!shadow_and_fire || g_rm.in_gui) return;
        if (entity_is_burning(e) && !(e->kind == ENT_PLAYER && e->player && e->player->game_type == 3))
            render_on_fire(e, x, y, z);
        return;
    }
    if (d->living) {
        if (d->living->do_render) d->living->do_render(d->living, e, x, y, z, yaw, partial);
        else rl_do_render(d->living, e, x, y, z, yaw, partial);
    } else if (d->do_render) {
        /* the non-living renderers' "if (this.renderOutlines) enableOutlineMode(getTeamColor(entity))" */
        if (g_rm.outline) { glEnable(GL_COLOR_MATERIAL); outline_mode(1, team_color(e)); }
        d->do_render(e, x, y, z, yaw, partial);
        if (g_rm.outline) { outline_mode(0, 0); glDisable(GL_COLOR_MATERIAL); return; }
        int show = d->can_render_name ? d->can_render_name(e) : ent_int(e, "custom_name_visible", 0) && custom_name(e);
        if (show && !g_rm.in_gui) rm_name_label(e, custom_name(e), x, y, z, 64);
    }
    if (!shadow_and_fire || g_rm.in_gui) return;
    do_render_shadow_and_fire(e, d, x, y, z, partial);
    if (ent_int(e, "leash.leashed", 0)) render_leash(e, x, y, z, partial);
    if (g_debug_bb && !e->invisible && !rw_reduced_debug(g_rm.world ? g_rm.world : e->world))
        render_debug_bounding_box(e, x, y, z, partial);
}

/* ------------------------------------------------------------------ RenderGlobal.renderEntities (entity part) */
static int should_render_default(Entity *e, const Frustum *f, double cx, double cy, double cz, double weight) {
    AABB bb = e->bb;
    double edge = ((bb.maxX - bb.minX) + (bb.maxY - bb.minY) + (bb.maxZ - bb.minZ)) / 3.0;
    if (edge != edge) edge = 1.0;
    double dx = e->posX - cx, dy = e->posY - cy, dz = e->posZ - cz;
    double d2 = edge * 64.0 * weight;
    if (!(dx * dx + dy * dy + dz * dz < d2 * d2)) return 0;
    bb = aabb_grow(bb, 0.5, 0.5, 0.5);
    if (edge == 0.0) bb = aabb(e->posX - 2.0, e->posY - 2.0, e->posZ - 2.0, e->posX + 2.0, e->posY + 2.0, e->posZ + 2.0);
    return frustum_box_visible(f, (float)(bb.minX - cx), (float)(bb.minY - cy), (float)(bb.minZ - cz),
                               (float)(bb.maxX - cx), (float)(bb.maxY - cy), (float)(bb.maxZ - cz));
}

/* ------------------------------------------------------------------ entity outlines
 * RenderGlobal.isOutlineActive / entityOutlineShader. The entities that glow (Entity.isGlowing: the Glowing tag or
 * effect), and other players while a spectator holds key.spectatorOutlines, are drawn a second time into the
 * "final" target of shaders/post/entity_outline.json - flat in their team colour (GlStateManager.enableOutlineMode:
 * the texture environment replaces the colour by a constant and keeps the texture's alpha), with the depth test
 * passing always - and the group's Sobel edge and blur passes turn the silhouettes into a soft ring that
 * RenderGlobal.renderEntityOutlineFramebuffer lays over the finished world. render_shader.c runs vanilla's JSON and
 * GLSL for it. Without framebuffers and GLSL (or with "Use FBOs" off) vanilla draws no outlines at all, and neither
 * does this renderer; only under --ultrafps does a GL without them get a hard 3 pixel ring in the team colour, built
 * with the stencil buffer (render_outlines_stencil). */
static int entity_glows(Entity *e) {
    return e->glowing || entity_potion_amplifier(e, EFF_GLOWING) >= 0;
}

/* Render.getTeamColor: FontRenderer.getFormatFromString(team prefix), its second character through getColorCode */
static uint32_t team_color(Entity *e) {
    const unsigned char *s = (const unsigned char *)sb_client_team_prefix(e);
    char code = 0;
    int have = 0;
    for (size_t i = 0; s[i]; i++) {
        size_t adv;
        if (s[i] == 0xC2 && s[i + 1] == 0xA7) adv = 2;
        else continue;
        char c = (char)s[i + adv];
        if (!c) break;
        int color = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        int special = (c >= 'k' && c <= 'o') || (c >= 'K' && c <= 'O') || c == 'r' || c == 'R';
        if (color) { code = c; have = 1; }           /* s = "�" + c */
        else if (special && !have) { code = c; have = 1; }   /* s += "�" + c: only the first one is charAt(1) */
        i += adv - 1;
    }
    if (!have) return 0xFFFFFF;
    const char *hex = "0123456789abcdef";
    const char *at = strchr(hex, code);
    if (!at || !code) return 0xFFFFFFFFu;            /* getColorCode answers -1 */
    int i = (int)(at - hex);
    int j = (i >> 3 & 1) * 85;
    int r = (i >> 2 & 1) * 170 + j, g = (i >> 1 & 1) * 170 + j, b = (i & 1) * 170 + j;
    if (i == 6) r += 85;
    return (uint32_t)((r & 255) << 16 | (g & 255) << 8 | (b & 255));
}

#define SC_COMBINE 0x8570
#define SC_COMBINE_RGB 0x8571
#define SC_COMBINE_ALPHA 0x8572
#define SC_SOURCE0_RGB 0x8580
#define SC_SOURCE0_ALPHA 0x8588
#define SC_OPERAND0_RGB 0x8590
#define SC_OPERAND0_ALPHA 0x8598
#define SC_CONSTANT 0x8576

/* GlStateManager.enableOutlineMode / disableOutlineMode (texture unit 0) */
static void outline_mode(int on, uint32_t color) {
    if (on) {
        float c[4] = {(float)(color >> 16 & 255) / 255.0f, (float)(color >> 8 & 255) / 255.0f,
                      (float)(color & 255) / 255.0f, (float)(color >> 24 & 255) / 255.0f};
        glTexEnvfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, c);
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, SC_COMBINE);
        glTexEnvi(GL_TEXTURE_ENV, SC_COMBINE_RGB, GL_REPLACE);
        glTexEnvi(GL_TEXTURE_ENV, SC_SOURCE0_RGB, SC_CONSTANT);
        glTexEnvi(GL_TEXTURE_ENV, SC_OPERAND0_RGB, GL_SRC_COLOR);
        glTexEnvi(GL_TEXTURE_ENV, SC_COMBINE_ALPHA, GL_REPLACE);
        glTexEnvi(GL_TEXTURE_ENV, SC_SOURCE0_ALPHA, GL_TEXTURE);
        glTexEnvi(GL_TEXTURE_ENV, SC_OPERAND0_ALPHA, GL_SRC_ALPHA);
    } else {
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
        glTexEnvi(GL_TEXTURE_ENV, SC_COMBINE_RGB, GL_MODULATE);
        glTexEnvi(GL_TEXTURE_ENV, SC_COMBINE_ALPHA, GL_MODULATE);
        glTexEnvi(GL_TEXTURE_ENV, SC_SOURCE0_RGB, GL_TEXTURE);
        glTexEnvi(GL_TEXTURE_ENV, SC_SOURCE0_ALPHA, GL_TEXTURE);
        glTexEnvi(GL_TEXTURE_ENV, SC_OPERAND0_RGB, GL_SRC_COLOR);
        glTexEnvi(GL_TEXTURE_ENV, SC_OPERAND0_ALPHA, GL_SRC_ALPHA);
    }
}

/* RenderGlobal.isOutlineActive(entity, viewEntity, camera) */
static int outline_active(Entity *e, Entity *view, int view_sleeping, Player *viewer, const Frustum *f) {
    if (e == view && g_options.third_person_view == 0 && !view_sleeping) return 0;
    if (entity_glows(e)) return 1;
    if (viewer && viewer->game_type == 3 && key_is_down(&g_options, KB_SPECTATOR_OUTLINES) && e->kind == ENT_PLAYER) {
        if (e->riding == &viewer->e || viewer->e.riding == e) return 1;   /* isRidingOrBeingRiddenBy(mc.player) */
        AABB bb = e->bb;
        return frustum_box_visible(f, (float)(bb.minX - g_rm.view_x), (float)(bb.minY - g_rm.view_y), (float)(bb.minZ - g_rm.view_z),
                                   (float)(bb.maxX - g_rm.view_x), (float)(bb.maxY - g_rm.view_y), (float)(bb.maxZ - g_rm.view_z));
    }
    return 0;
}

#define MAX_OUTLINED 512
static Entity *g_outlined[MAX_OUTLINED];
static int g_outlined_n;

static ShaderGroup *g_outline_sg;         /* RenderGlobal.entityOutlineShader */
static int g_outline_final = -1;          /* entityOutlineFramebuffer: the group's "final" target */
static int g_outline_gen = -1, g_outline_failed;
static int g_outlines_rendered;           /* RenderGlobal.entityOutlinesRendered */

/* RenderGlobal.makeEntityOutlineShader: made when the shaders are supported, again after a resource reload */
static ShaderGroup *outline_group(void) {
    if (g_outline_gen != assets_generation()) {
        sg_free(g_outline_sg);
        g_outline_sg = NULL;
        g_outline_failed = 0;
        g_outline_gen = assets_generation();
    }
    if (!sg_supported()) return NULL;
    int w = g_game.display_width, h = g_game.display_height;
    if (!g_outline_sg && !g_outline_failed) {
        g_outline_sg = sg_load("shaders/post/entity_outline.json", w, h);
        g_outline_failed = g_outline_sg == NULL;
        g_outline_final = g_outline_sg ? sg_target(g_outline_sg, "final") : -1;
        if (g_outline_final < 0 && g_outline_sg) { sg_free(g_outline_sg); g_outline_sg = NULL; g_outline_failed = 1; }
    }
    if (g_outline_sg) sg_resize(g_outline_sg, w, h);
    return g_outline_sg;
}

/* RenderManager.renderEntityStatic(entity, partial, false) for an outline pass */
static void render_outlined(Entity *e, float partial) {
    double lx = e->lastTickPosX, ly = e->lastTickPosY, lz = e->lastTickPosZ;
    if (e->ticksExisted == 0) { lx = e->posX; ly = e->posY; lz = e->posZ; }
    double ex = lx + (e->posX - lx) * (double)partial;
    double ey = ly + (e->posY - ly) * (double)partial;
    double ez = lz + (e->posZ - lz) * (double)partial;
    float yaw = e->prevRotationYaw + (e->rotationYaw - e->prevRotationYaw) * partial;
    int light = rm_entity_light(e);
    if (entity_is_burning(e)) light = 0xF000F0;
    rm_set_light_packed(light);
    glColor4f(1, 1, 1, 1);
    rm_render_entity(e, ex - g_rm.view_x, ey - g_rm.view_y, ez - g_rm.view_z, yaw, partial, 0);
    g_rm.overlay_active = 0;
}

/* the second half of RenderGlobal.renderEntities on the GLSL path: the silhouettes into "final", then the group */
static void render_outlines_shader(ShaderGroup *sg, float partial) {
    if (!g_outlined_n && !g_outlines_rendered) return;
    sg_target_clear(sg, g_outline_final);
    g_outlines_rendered = g_outlined_n > 0;
    if (g_outlined_n) {
        glDepthFunc(GL_ALWAYS);
        glDisable(GL_FOG);
        sg_target_bind(sg, g_outline_final, 0);
        rm_lighting(0);                            /* RenderHelper.disableStandardItemLighting */
        g_rm.outline = 1;
        for (int i = 0; i < g_outlined_n; i++) render_outlined(g_outlined[i], partial);
        g_rm.outline = 0;
        rm_lighting(1);
        glDepthMask(GL_FALSE);
        glPushAttrib(GL_ALL_ATTRIB_BITS);
        sg_render(sg, partial);
        glPopAttrib();
        glEnable(GL_LIGHTING);
        glDepthMask(GL_TRUE);
        glEnable(GL_FOG);
        glEnable(GL_BLEND);
        glEnable(GL_COLOR_MATERIAL);
        glDepthFunc(GL_LEQUAL);
        glEnable(GL_DEPTH_TEST);
        glEnable(GL_ALPHA_TEST);
    }
    sg_target_bind(sg, SG_MAIN, 0);                /* mc.getFramebuffer().bindFramebuffer(false) */
}

void render_entity_outline_overlay(int width, int height) {
    if (!g_outline_sg || g_outline_final < 0 || !g_game.player || !sg_supported()) return;
    /* While nothing has been outlined since the target was last cleared (entityOutlinesRendered false: it is
     * cleared when made, resized, and on the frame the last outline went), every texel of it is (0, 0, 0, 0), and
     * this draw - alpha 0 through SRC_ALPHA, ONE_MINUS_SRC_ALPHA with the alpha channel masked, no depth, and every
     * attribute pushed and popped around it - leaves every pixel and every piece of GL state as it found them.
     * Vanilla makes the draw anyway, every frame; it is left out ("outlineskip", SC_GLOFF=outlineskip to keep it),
     * which saves the attribute push and pop and a validated draw (the manual's performance chapter). */
    static int skip = -1;
    if (skip < 0) glx_register("outlineskip", &skip);
    if (skip && !g_outlines_rendered) return;
    glPushAttrib(GL_ALL_ATTRIB_BITS);
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glEnable(GL_BLEND);
    gl_blend_func_separate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
    sg_target_draw(g_outline_sg, g_outline_final, width, height);
    glDisable(GL_BLEND);
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();
    glPopAttrib();
}

/* UltraFPS's OpenGL 1.1 fallback: pass 1 marks each silhouette in the stencil buffer (depth test off, colour writes off),
 * pass 2 draws the models as 3 px wide lines where the stencil is NOT marked, which leaves a ring just outside the
 * silhouette. The flat team colour comes from a fog whose factor is 0 at every depth (fragment colour = fog colour),
 * a GL 1.0 way to override textured colours. Hard-edged: the blur needs the shader. */
static void render_outlines_stencil(float partial) {
    if (!g_outlined_n) return;
    GLint stencil_bits = 0;
    glGetIntegerv(GL_STENCIL_BITS, &stencil_bits);
    if (stencil_bits <= 0) return;
    GLfloat fog_col[4], fog_start, fog_end, fog_density;
    GLint fog_mode;
    GLboolean fog_on = glIsEnabled(GL_FOG);
    glGetFloatv(GL_FOG_COLOR, fog_col);
    glGetFloatv(GL_FOG_START, &fog_start);
    glGetFloatv(GL_FOG_END, &fog_end);
    glGetFloatv(GL_FOG_DENSITY, &fog_density);
    glGetIntegerv(GL_FOG_MODE, &fog_mode);

    int saved_in_gui = g_rm.in_gui;
    g_rm.in_gui = 1;                                  /* no name tags, shadows or fire in the outline passes */
    glClear(GL_STENCIL_BUFFER_BIT);
    glEnable(GL_STENCIL_TEST);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 0) {
            glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
            glStencilFunc(GL_ALWAYS, 1, 0xFF);
            glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
        } else {
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glStencilFunc(GL_NOTEQUAL, 1, 0xFF);
            glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
            glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
            glLineWidth(3.0f);
            glFogi(GL_FOG_MODE, GL_LINEAR);
            glFogf(GL_FOG_START, -2.0f);
            glFogf(GL_FOG_END, -1.0f);               /* factor (end - z) / (end - start) < 0 -> clamped to 0 */
        }
        for (int i = 0; i < g_outlined_n; i++) {
            Entity *e = g_outlined[i];
            if (pass == 1) {                          /* renderers may touch the fog colour (eye layers): set per entity */
                uint32_t c = team_color(e);
                GLfloat col[4] = {(float)(c >> 16 & 255) / 255.0f, (float)(c >> 8 & 255) / 255.0f, (float)(c & 255) / 255.0f, 1.0f};
                glEnable(GL_FOG);
                glFogfv(GL_FOG_COLOR, col);
            }
            render_outlined(e, partial);
        }
    }
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    glLineWidth(1.0f);
    glDisable(GL_STENCIL_TEST);
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
    glFogfv(GL_FOG_COLOR, fog_col);
    glFogi(GL_FOG_MODE, fog_mode);
    glFogf(GL_FOG_START, fog_start);
    glFogf(GL_FOG_END, fog_end);
    glFogf(GL_FOG_DENSITY, fog_density);
    if (fog_on) glEnable(GL_FOG); else glDisable(GL_FOG);
    g_rm.in_gui = saved_in_gui;
}

typedef struct { Entity *e; int key, seq; } EntOrder;
static int cmp_ent_order(const void *a, const void *b) {
    const EntOrder *x = a, *y = b;
    if (x->key != y->key) return x->key < y->key ? -1 : 1;
    return x->seq - y->seq;
}
/* [gui] RenderGlobal.countEntitiesRendered / countEntitiesTotal of the last frame, for the F3 screen's "E:" line */
int g_rm_entities_rendered, g_rm_entities_total;

int g_rm_portal_view;

/* render_portal.c: entity e drawn once more, carried by xf (a column-major affine matrix applied to the entity's
 * geometry in camera-relative coordinates: the portal's transform, put where render_world_entities left the camera).
 * What is half through a portal is drawn on both sides of it this way. Same light and state as the loop above. */
void render_world_entity_xf(Entity *e, const double xf[16], float partial) {
    const EntityRenderDef *d = render_lookup(ent_type(e));
    if (!d || e->isDead || e->removed) return;
    double lx = e->lastTickPosX, ly = e->lastTickPosY, lz = e->lastTickPosZ;
    if (e->ticksExisted == 0) { lx = e->posX; ly = e->posY; lz = e->posZ; }
    double ex = lx + (e->posX - lx) * (double)partial;
    double ey = ly + (e->posY - ly) * (double)partial;
    double ez = lz + (e->posZ - lz) * (double)partial;
    float yaw = e->prevRotationYaw + (e->rotationYaw - e->prevRotationYaw) * partial;
    rm_lightmap_begin();
    rm_lighting(1);
    glEnable(GL_NORMALIZE);
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.1f);
    int light = rm_entity_light(e);
    if (entity_is_burning(e)) light = 0xF000F0;
    rm_set_light_packed(light);
    glColor4f(1, 1, 1, 1);
    glPushMatrix();
    glMultMatrixd(xf);
    int shadow = g_rm.render_shadow;
    g_rm.render_shadow = 0;
    rm_render_entity(e, ex - g_rm.view_x, ey - g_rm.view_y, ez - g_rm.view_z, yaw, partial, 1);
    g_rm.render_shadow = shadow;
    g_rm.overlay_active = 0;
    glPopMatrix();
    rm_lighting(0);
    rm_lightmap_end();
    glDisable(GL_NORMALIZE);
    glEnable(GL_CULL_FACE);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glColor4f(1, 1, 1, 1);
    glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
}

void render_world_entities(World *w, Player *viewer, float partial, const Frustum *f) {
    render_mobs_init();
    Entity *v = rw_view_entity(viewer);   /* RenderManager.renderViewEntity */
    int view_sleeping = v == &viewer->e ? viewer->sleeping : (v->kind == ENT_PLAYER && v->player ? v->player->sleeping :
                        v->kind == ENT_PLAYER && net_player_entity_bed(v, NULL, NULL, NULL));
    memset(&g_rm, 0, sizeof g_rm);
    g_rm.world = w;
    g_rm.viewer = viewer;
    g_rm.view_entity = v;
    g_rm.partial = partial;
    g_rm.render_shadow = 1;
    g_rm.light[0] = g_rm.light[1] = g_rm.light[2] = 1.0f;
    if (g_game.hit.type == HIT_ENTITY) g_rm.pointed = g_game.hit.entity;
    if (view_sleeping) {
        BState bs = world_get_state(w, floor_i(v->posX), floor_i(v->posY), floor_i(v->posZ));
        g_rm.player_view_y = v->prevRotationYaw + (v->rotationYaw - v->prevRotationYaw) * partial;
        g_rm.player_view_x = v->prevRotationPitch + (v->rotationPitch - v->prevRotationPitch) * partial;
        if (BS_ID(bs) == ID_BED) {
            g_rm.player_view_y = (float)(facing_horizontal_index((Facing)(bs_get(bs, &PROP_HFACING) + 2)) * 90 + 180);
            g_rm.player_view_x = 0.0f;
        }
    } else {
        g_rm.player_view_y = v->prevRotationYaw + (v->rotationYaw - v->prevRotationYaw) * partial;
        g_rm.player_view_x = v->prevRotationPitch + (v->rotationPitch - v->prevRotationPitch) * partial;
    }
    if (g_options.third_person_view == 2) g_rm.player_view_y += 180.0f;
    g_rm.view_x = v->lastTickPosX + (v->posX - v->lastTickPosX) * partial;
    g_rm.view_y = v->lastTickPosY + (v->posY - v->lastTickPosY) * partial;
    g_rm.view_z = v->lastTickPosZ + (v->posZ - v->lastTickPosZ) * partial;
    double weight = clampd((double)g_options.render_distance / 8.0, 1.0, 2.5);
    weight = ultra_entity_weight(weight);   /* UltraFPS "Entity Distance" (the same weight when it is off) */

    rm_lightmap_begin();                  /* EntityRenderer.enableLightmap */
    rm_lighting(1);
    glEnable(GL_NORMALIZE);
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.1f);
    g_outlined_n = 0;
    /* RenderGlobal.renderEntities: the weather effects (lightning) first, then the entities section by section in
     * renderInfos order - an entity whose section the visibility walk did not reach is not drawn, nor outlined, nor
     * name-tagged - and within a section in the order they joined the world */
    int n = world_entity_count(w);
    static EntOrder *order;
    static int order_cap;
    int no = 0;
    g_rm_entities_total = n;
    g_rm_entities_rendered = 0;
    for (int i = 0; i < n; i++) {
        Entity *e = world_entity_at(w, i);
        if (e->isDead || e->removed) continue;
        int key;
        if (entity_is_type(e, "lightning_bolt")) key = -1;
        else {
            int sy = floor_i(e->posY / 16.0);
            if (sy < 0) sy = 0;
            if (sy > 15) sy = 15;
            key = chunks_section_walk_index(floor_i(e->posX) >> 4, sy, floor_i(e->posZ) >> 4);
            if (key < 0) continue;
        }
        if (no == order_cap) { order_cap = order_cap ? order_cap * 2 : 256; order = xrealloc(order, sizeof *order * (size_t)order_cap); }
        order[no].e = e;
        order[no].key = key;
        order[no].seq = i;
        no++;
    }
    qsort(order, (size_t)no, sizeof *order, cmp_ent_order);
    for (int i = 0; i < no; i++) {
        Entity *e = order[i].e;
        int lightning = order[i].key < 0;
        const char *type = ent_type(e);
        const EntityRenderDef *d = render_lookup(type);
        if (!d) continue;
        /* RenderPlayer.doRender: the local player (isUser) is drawn only while it is the render view entity - and in
         * the view through a portal (render_portal.c), whose camera is somewhere else */
        if (e == &viewer->e && e != v && !g_rm_portal_view) continue;
        if (e != v && !entity_client_tracked(e)) continue;   /* [entities] EntityTracker: never sent to the client */
        int vis = d->should_render ? d->should_render(e, f, g_rm.view_x, g_rm.view_y, g_rm.view_z)
                                   : should_render_default(e, f, g_rm.view_x, g_rm.view_y, g_rm.view_z, weight);
        if (!vis && !(e->riding == &viewer->e || viewer->e.riding == e)) continue;   /* || isRidingOrBeingRiddenBy */
        if (e == v && g_options.third_person_view == 0 && !view_sleeping) continue;
        if (!lightning && e->posY >= 0.0 && e->posY < 256.0 && !world_is_chunk_loaded(w, floor_i(e->posX) >> 4, floor_i(e->posZ) >> 4)) continue;
        /* renderEntityStatic */
        double lx = e->lastTickPosX, ly = e->lastTickPosY, lz = e->lastTickPosZ;
        if (e->ticksExisted == 0) { lx = e->posX; ly = e->posY; lz = e->posZ; }
        double ex = lx + (e->posX - lx) * (double)partial;
        double ey = ly + (e->posY - ly) * (double)partial;
        double ez = lz + (e->posZ - lz) * (double)partial;
        float yaw = e->prevRotationYaw + (e->rotationYaw - e->prevRotationYaw) * partial;
        int light = rm_entity_light(e);
        if (entity_is_burning(e)) light = 0xF000F0;   /* renderEntityStatic: Entity.isBurning */
        rm_set_light_packed(light);
        glColor4f(1, 1, 1, 1);
        g_rm_entities_rendered++;
        rm_render_entity(e, ex - g_rm.view_x, ey - g_rm.view_y, ez - g_rm.view_z, yaw, partial, 1);
        g_rm.overlay_active = 0;
        if (!lightning && g_outlined_n < MAX_OUTLINED && outline_active(e, v, view_sleeping, viewer, f)) g_outlined[g_outlined_n++] = e;
    }
    ShaderGroup *sg = outline_group();
    if (sg) render_outlines_shader(sg, partial);
    else if (g_ultrafps && !gl_caps()->shaders) render_outlines_stencil(partial);   /* UltraFPS only: vanilla, none */
    rm_lighting(0);
    rm_lightmap_end();                    /* EntityRenderer.disableLightmap */
    glDisable(GL_NORMALIZE);
    glEnable(GL_CULL_FACE);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glColor4f(1, 1, 1, 1);
    glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
    gpt_mark("ents");   /* SC_GPUTIME: the entities, apart from the block entities after them ("entities") */
}
