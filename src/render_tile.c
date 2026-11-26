/* render_tile.c - TileEntityRendererDispatcher, the TileEntity*Renderer classes and TileEntityItemStackRenderer
 * (net.minecraft.client.renderer.tileentity), BannerTextures / LayeredColorMaskTexture. GL 1.1 fixed function.
 *
 * Tile entities are NBT compounds (tileentity.c); client-side animation state that vanilla keeps in the TileEntity
 * objects (chest lid angles, shulker progress, enchanting table book, beacon beam segments/scale, dragon head ticks)
 * lives in a small position-keyed table here and is stepped once per elapsed world tick exactly like the Java
 * update() methods, then interpolated with the partial tick. */
#include "render_tile.h"
#include "skins.h"
#include "render_mobs.h"
#include "render_world.h"
#include "model_entity_tile.h"
#include "blocks_internal.h"
#include "options.h"
#include "platform.h"
#include "textures.h"
#include "assets.h"     /* assets_generation */
#include "gui.h"
#include "util.h"
#include "particles.h"
#include "events.h"
#include "ultrafps.h"   /* UltraFPS mode: render distances and detail */
#include "tile_tick.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define PI_F ((float)M_PI)
#define ID_ENCHANTING_TABLE 116
#define ID_ENDER_CHEST 130
#define SECT "\xC2\xA7"

/* ------------------------------------------------------------------ EnumDyeColor */
static const int DYE_RGB[16] = {0xF9FFFE, 16351261, 13061821, 3847130, 16701501, 8439583, 15961002, 4673362,
                                0x9D9D97, 1481884, 8991416, 3949738, 8606770, 6192150, 11546150, 0x1D1D21};
static const char *const DYE_NAME[16] = {"white", "orange", "magenta", "light_blue", "yellow", "lime", "pink", "gray",
                                         "silver", "cyan", "purple", "blue", "brown", "green", "red", "black"};
static int dye_meta_from_damage(int dmg) { return dmg < 0 || dmg > 15 ? 15 : 15 - dmg; }   /* byDyeDamage -> meta */
static void dye_components(int meta, float out[3]) {
    int c = DYE_RGB[meta & 15];
    out[0] = (float)(c >> 16 & 255) / 255.0f;
    out[1] = (float)(c >> 8 & 255) / 255.0f;
    out[2] = (float)(c & 255) / 255.0f;
}

/* ------------------------------------------------------------------ view state */
static World *g_w;
static Player *g_viewer;
static double g_cam_x, g_cam_y, g_cam_z;


static int block_meta(BState s) { int id; return block_state_to_legacy(s, &id); }

/* ------------------------------------------------------------------ per-tile client state */
typedef struct TileState {
    int used, x, y, z;
    int64_t last_tick, created_tick;
    int last_frame;
    /* chest / ender chest / shulker box */
    int open;
    float lid, prev_lid;
    /* enchanting table */
    int tick_count;
    float page_flip, page_flip_prev, flip_t, flip_a, spread, spread_prev, rot, rot_prev, t_rot;
    /* beacon */
    int64_t beam_counter, seg_time;
    float beam_scale;
    int complete, seg_count;
    int seg_h[64];
    float seg_c[64][3];
    /* skull */
    int dragon_ticks, dragon_animated;
    /* mob spawner (MobSpawnerBaseLogic client half) */
    double mob_rot, prev_mob_rot;
    int spawn_delay, player_range;
    Entity *cached;                 /* getCachedEntity: built from SpawnData, never added to the world */
    char cached_id[64];
} TileState;

#define TS_CAP 2048
static TileState g_ts[TS_CAP];
static int g_frame;
/* a bit per slot in use, so that tick_states visits the slots in use - in slot order, as the scan of all 2048 did,
 * so every client tick a state takes (a spawner's particles and their random numbers) comes in the same order -
 * without reading 2048 slots of some 600 bytes each every frame (SC_TSBITS=0: the scan) */
static uint64_t g_ts_bits[TS_CAP / 64];
static int g_ts_bits_on = -1;

static unsigned ts_hash(int x, int y, int z) { return ((unsigned)x * 73856093u ^ (unsigned)y * 19349663u ^ (unsigned)z * 83492791u) & (TS_CAP - 1); }

static TileState *ts_find(int x, int y, int z) {
    unsigned h = ts_hash(x, y, z);
    for (int i = 0; i < 64; i++) {
        TileState *t = &g_ts[(h + (unsigned)i) & (TS_CAP - 1)];
        if (t->used && t->x == x && t->y == y && t->z == z) return t;
    }
    return NULL;
}

static TileState *ts_get(int x, int y, int z) {
    TileState *t = ts_find(x, y, z);
    if (t) { t->last_frame = g_frame; return t; }
    unsigned h = ts_hash(x, y, z);
    TileState *victim = NULL;
    for (int i = 0; i < 64; i++) {
        TileState *c = &g_ts[(h + (unsigned)i) & (TS_CAP - 1)];
        if (!c->used) { victim = c; break; }
        if (!victim || c->last_frame < victim->last_frame) victim = c;
    }
    if (victim->cached) entity_free(victim->cached);
    memset(victim, 0, sizeof *victim);
    victim->used = 1;
    g_ts_bits[(victim - g_ts) >> 6] |= 1ull << ((victim - g_ts) & 63);
    victim->x = x; victim->y = y; victim->z = z;
    victim->last_tick = victim->created_tick = g_w ? g_w->info.total_time : 0;
    victim->last_frame = g_frame;
    victim->seg_time = -1;
    return victim;
}

/* ------------------------------------------------------------------ JSON text components -> formatted text */
typedef struct TStyle { int color, bold, italic, underlined, strike, obf; } TStyle;   /* -1 = unset */
static const char *const COLOR_NAMES[16] = {"black", "dark_blue", "dark_green", "dark_aqua", "dark_red", "dark_purple", "gold", "gray",
                                            "dark_gray", "blue", "green", "aqua", "red", "light_purple", "yellow", "white"};

static void app(char *out, size_t n, const char *s) { size_t l = strlen(out); if (l + 1 < n) snprintf(out + l, n - l, "%s", s); }

static int jflag(const JVal *v, const char *key, int parent) {
    JVal *b = json_get(v, key);
    if (!b) return parent;
    if (b->type == J_BOOL) return b->boolean;
    if (b->type == J_STR) return !strcmp(b->str, "true");
    return parent;
}

static void comp_format(const JVal *v, TStyle st, char *out, size_t n);

static void comp_piece(const char *text, TStyle st, char *out, size_t n) {
    if (!text || !text[0]) return;
    /* Style.getFormattingCode + text + RESET */
    char code[32] = "";
    if (st.color >= 0) { app(code, sizeof code, SECT); char c[2] = {"0123456789abcdef"[st.color], 0}; app(code, sizeof code, c); }
    if (st.bold > 0) app(code, sizeof code, SECT "l");
    if (st.italic > 0) app(code, sizeof code, SECT "o");
    if (st.underlined > 0) app(code, sizeof code, SECT "n");
    if (st.obf > 0) app(code, sizeof code, SECT "k");
    if (st.strike > 0) app(code, sizeof code, SECT "m");
    app(out, n, code);
    app(out, n, text);
    app(out, n, SECT "r");
}

static void comp_format(const JVal *v, TStyle st, char *out, size_t n) {
    if (!v) return;
    if (v->type == J_STR) { comp_piece(v->str, st, out, n); return; }
    if (v->type == J_NUM || v->type == J_BOOL) {
        char b[64];
        if (v->type == J_BOOL) snprintf(b, sizeof b, "%s", v->boolean ? "true" : "false"); else snprintf(b, sizeof b, "%g", v->num);
        comp_piece(b, st, out, n);
        return;
    }
    if (v->type == J_ARR) {
        if (v->count <= 0) return;
        /* first element is the parent; the rest are its siblings and inherit its style */
        const JVal *first = v->items[0];
        TStyle s2 = st;
        if (first->type == J_OBJ) {
            const char *col = json_str(first, "color", NULL);
            if (col) for (int i = 0; i < 16; i++) if (!strcmp(col, COLOR_NAMES[i])) s2.color = i;
            s2.bold = jflag(first, "bold", s2.bold); s2.italic = jflag(first, "italic", s2.italic);
            s2.underlined = jflag(first, "underlined", s2.underlined); s2.strike = jflag(first, "strikethrough", s2.strike);
            s2.obf = jflag(first, "obfuscated", s2.obf);
        }
        comp_format(first, st, out, n);
        for (int i = 1; i < v->count; i++) comp_format(v->items[i], s2, out, n);
        return;
    }
    if (v->type != J_OBJ) return;
    const char *col = json_str(v, "color", NULL);
    if (col) for (int i = 0; i < 16; i++) if (!strcmp(col, COLOR_NAMES[i])) st.color = i;
    st.bold = jflag(v, "bold", st.bold); st.italic = jflag(v, "italic", st.italic);
    st.underlined = jflag(v, "underlined", st.underlined); st.strike = jflag(v, "strikethrough", st.strike);
    st.obf = jflag(v, "obfuscated", st.obf);
    const char *t = json_str(v, "text", NULL);
    if (t) comp_piece(t, st, out, n);
    else if (json_str(v, "translate", NULL)) comp_piece(i18n(json_str(v, "translate", "")), st, out, n);
    JVal *extra = json_get(v, "extra");
    if (extra && extra->type == J_ARR)
        for (int i = 0; i < extra->count; i++) comp_format(extra->items[i], st, out, n);
}

static void sign_line(const char *raw, char *out, size_t n) {
    out[0] = 0;
    if (!raw || !raw[0]) return;
    TStyle st = {-1, -1, -1, -1, -1, -1};
    JVal *v = json_parse(raw);
    if (v) { comp_format(v, st, out, n); json_free(v); }
    else snprintf(out, n, "%s", raw);
}

/* ------------------------------------------------------------------ BannerTextures / LayeredColorMaskTexture */
static const struct { const char *hash, *file; } PATTERNS[] = {
    {"b", "base"}, {"bl", "square_bottom_left"}, {"br", "square_bottom_right"}, {"tl", "square_top_left"},
    {"tr", "square_top_right"}, {"bs", "stripe_bottom"}, {"ts", "stripe_top"}, {"ls", "stripe_left"},
    {"rs", "stripe_right"}, {"cs", "stripe_center"}, {"ms", "stripe_middle"}, {"drs", "stripe_downright"},
    {"dls", "stripe_downleft"}, {"ss", "small_stripes"}, {"cr", "cross"}, {"sc", "straight_cross"},
    {"bt", "triangle_bottom"}, {"tt", "triangle_top"}, {"bts", "triangles_bottom"}, {"tts", "triangles_top"},
    {"ld", "diagonal_left"}, {"rd", "diagonal_up_right"}, {"lud", "diagonal_up_left"}, {"rud", "diagonal_right"},
    {"mc", "circle"}, {"mr", "rhombus"}, {"vh", "half_vertical"}, {"hh", "half_horizontal"},
    {"vhr", "half_vertical_right"}, {"hhb", "half_horizontal_bottom"}, {"bo", "border"}, {"cbo", "curly_border"},
    {"cre", "creeper"}, {"gra", "gradient"}, {"gru", "gradient_up"}, {"bri", "bricks"}, {"sku", "skull"},
    {"flo", "flower"}, {"moj", "mojang"},
};
#define PATTERN_COUNT ((int)(sizeof PATTERNS / sizeof PATTERNS[0]))

typedef struct BannerTex { char *key; GLuint tex; double last_use; } BannerTex;
static BannerTex g_banner_cache[256];
static int g_banner_count;

static GLuint layered_texture(const char *base_path, const char *mask_dir, const int *layers, const int *colors, int n) {
    int w, h;
    uint8_t *base = tex_pixels(base_path, &w, &h);
    if (!base) return tex_get(base_path)->id;
    uint8_t *img = xmalloc((size_t)w * (size_t)h * 4);
    memcpy(img, base, (size_t)w * (size_t)h * 4);
    for (int i = 0; i < 17 && i < n; i++) {
        char path[160];
        snprintf(path, sizeof path, "%s%s.png", mask_dir, PATTERNS[layers[i]].file);
        int mw, mh;
        uint8_t *mask = tex_pixels(path, &mw, &mh);
        if (!mask) continue;
        if (mw != w || mh != h) { free(mask); continue; }
        int dye = DYE_RGB[colors[i] & 15];
        int dr = dye >> 16 & 255, dg = dye >> 8 & 255, db = dye & 255;
        for (int p = 0; p < w * h; p++) {
            const uint8_t *m = mask + p * 4;
            if (m[3] == 0) continue;
            const uint8_t *b = base + p * 4;
            uint8_t *d = img + p * 4;
            /* MathHelper.multiplyColor(base, dye), alpha = mask red; then Graphics.drawImage (SrcOver) */
            float sr = (float)(int)((float)b[0] * (float)dr / 255.0f), sg = (float)(int)((float)b[1] * (float)dg / 255.0f),
                  sb = (float)(int)((float)b[2] * (float)db / 255.0f);
            float sa = (float)m[0] / 255.0f, da = (float)d[3] / 255.0f;
            float oa = sa + da * (1.0f - sa);
            if (oa <= 0.0f) continue;
            d[0] = (uint8_t)((sr * sa + (float)d[0] * da * (1.0f - sa)) / oa + 0.5f);
            d[1] = (uint8_t)((sg * sa + (float)d[1] * da * (1.0f - sa)) / oa + 0.5f);
            d[2] = (uint8_t)((sb * sa + (float)d[2] * da * (1.0f - sa)) / oa + 0.5f);
            d[3] = (uint8_t)(oa * 255.0f + 0.5f);
        }
        free(mask);
    }
    Texture t = tex_create(img, w, h, 0, 0);
    free(img);
    free(base);
    return t.id;
}

/* BannerTextures.Cache.getResourceLocation; base_dmg = dye damage, patterns = "Patterns" list (may be NULL) */
static GLuint banner_texture(int shield, int base_dmg, const Nbt *patterns) {
    int layers[64], colors[64], n = 0;
    char key[1024];
    int kl = snprintf(key, sizeof key, "%sb%d", shield ? "S" : "B", 15 - dye_meta_from_damage(base_dmg));
    layers[n] = 0; colors[n] = dye_meta_from_damage(base_dmg); n++;
    for (int i = 0; patterns && patterns->type == TAG_LIST && i < patterns->count; i++) {
        const Nbt *p = patterns->children[i];
        const char *hash = nbt_string(p, "Pattern", "");
        int pi = -1;
        for (int k = 0; k < PATTERN_COUNT; k++) if (!strcmp(PATTERNS[k].hash, hash)) { pi = k; break; }
        if (pi < 0) continue;
        int col = (int)nbt_int(p, "Color", 0);
        if (n < 64) { layers[n] = pi; colors[n] = dye_meta_from_damage(col); n++; }
        if (kl < (int)sizeof key - 16) kl += snprintf(key + kl, sizeof key - (size_t)kl, "%s%d", hash, col);
    }
    double now = plat_time();
    static int cache_gen = -1;
    if (cache_gen != assets_generation()) {   /* [gui] resource packs changed: the layered textures are rebuilt */
        for (int i = 0; i < g_banner_count; i++) { glDeleteTextures(1, &g_banner_cache[i].tex); free(g_banner_cache[i].key); }
        g_banner_count = 0;
        cache_gen = assets_generation();
    }
    for (int i = 0; i < g_banner_count; i++)
        if (!strcmp(g_banner_cache[i].key, key)) { g_banner_cache[i].last_use = now; return g_banner_cache[i].tex; }
    int slot = g_banner_count;
    if (g_banner_count >= 256) {
        /* freeCacheSlot: evict an entry unused for more than 5 s, else fall back to the plain base texture */
        slot = -1;
        for (int i = 0; i < g_banner_count; i++) if (now - g_banner_cache[i].last_use > 5.0) { slot = i; break; }
        if (slot < 0) return tex_get("textures/entity/banner/base.png")->id;
        glDeleteTextures(1, &g_banner_cache[slot].tex);
        free(g_banner_cache[slot].key);
    } else {
        g_banner_count++;
    }
    g_banner_cache[slot].key = xstrdup(key);
    g_banner_cache[slot].tex = shield ? layered_texture("textures/entity/shield_base.png", "textures/entity/shield/", layers, colors, n)
                                      : layered_texture("textures/entity/banner_base.png", "textures/entity/banner/", layers, colors, n);
    g_banner_cache[slot].last_use = now;
    return g_banner_cache[slot].tex;
}

/* ------------------------------------------------------------------ destroy stages
 * TileEntitySpecialRenderer.DESTROY_STAGES: with a breaking stage the chest, ender chest, shulker box, sign, skull and
 * bed renderers draw their model once more with textures/blocks/destroy_stage_N.png, the texture matrix scaled to the
 * model texture's size in 16 px tiles and moved by 1/16 */
static int g_destroy = -1;

static int bind_or_destroy(const char *tex, float su, float sv) {
    if (g_destroy < 0) { rm_bind(tex); return 0; }
    char p[64];
    snprintf(p, sizeof p, "textures/blocks/destroy_stage_%d.png", g_destroy);
    rm_bind(p);
    glMatrixMode(GL_TEXTURE);
    glPushMatrix();
    glScalef(su, sv, 1.0f);
    glTranslatef(0.0625f, 0.0625f, 0.0625f);
    glMatrixMode(GL_MODELVIEW);
    return 1;
}

static void destroy_end(int pushed) {
    if (!pushed) return;
    glMatrixMode(GL_TEXTURE);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
}

/* ------------------------------------------------------------------ models */
static ModelChest *m_chest(void) { return (ModelChest *)model_get("ModelChest"); }
static ModelChest *m_large_chest(void) { return (ModelChest *)model_get("ModelLargeChest"); }

/* ------------------------------------------------------------------ TileEntityChestRenderer / EnderChest */
static void chest_draw(int large, int n2, int xpos_adj, int zpos_adj, const char *tex, float d, float d2, float d3, float lid, float alpha) {
    ModelChest *m = large ? m_large_chest() : m_chest();
    if (!m) return;
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_TRUE);
    int dst = bind_or_destroy(tex, large ? 8.0f : 4.0f, 4.0f);
    glPushMatrix();
    if (!dst) rm_color(1.0f, 1.0f, 1.0f, alpha);
    glTranslatef(d, d2 + 1.0f, d3 + 1.0f);
    glScalef(1.0f, -1.0f, -1.0f);
    glTranslatef(0.5f, 0.5f, 0.5f);
    int n3 = 0;
    if (n2 == 2) n3 = 180;
    if (n2 == 3) n3 = 0;
    if (n2 == 4) n3 = 90;
    if (n2 == 5) n3 = -90;
    if (n2 == 2 && xpos_adj) glTranslatef(1.0f, 0.0f, 0.0f);
    if (n2 == 5 && zpos_adj) glTranslatef(0.0f, 0.0f, -1.0f);
    glRotatef((float)n3, 0.0f, 1.0f, 0.0f);
    glTranslatef(-0.5f, -0.5f, -0.5f);
    float f4 = 1.0f - lid;
    f4 = 1.0f - f4 * f4 * f4;
    m->lid->rx = -(f4 * 1.5707964f);
    mdl_chest_render_all(m);
    glPopMatrix();
    rm_color(1.0f, 1.0f, 1.0f, 1.0f);
    destroy_end(dst);
}

static float ts_lid(const TileState *t, float partial) { return t ? t->prev_lid + (t->lid - t->prev_lid) * partial : 0.0f; }

static void render_chest(World *w, int x, int y, int z, BState s, float d, float d2, float d3, float partial) {
    int id = BS_ID(s);
    int n2 = block_meta(s);
    /* TileEntityChest.checkForAdjacentChests: same chest type on each horizontal side */
    if (BS_ID(world_get_state(w, x, y, z - 1)) == id || BS_ID(world_get_state(w, x - 1, y, z)) == id) return;
    int xpos = BS_ID(world_get_state(w, x + 1, y, z)) == id;
    int zpos = BS_ID(world_get_state(w, x, y, z + 1)) == id;
    int large = xpos || zpos;
    const char *tex = large ? (id == ID_TRAPPED_CHEST ? "textures/entity/chest/trapped_double.png" : "textures/entity/chest/normal_double.png")
                            : (id == ID_TRAPPED_CHEST ? "textures/entity/chest/trapped.png" : "textures/entity/chest/normal.png");
    chest_draw(large, n2, xpos, zpos, tex, d, d2, d3, ts_lid(ts_find(x, y, z), partial), 1.0f);
}

static void render_ender_chest(World *w, int x, int y, int z, BState s, float d, float d2, float d3, float partial) {
    (void)w;
    chest_draw(0, block_meta(s), 0, 0, "textures/entity/chest/ender.png", d, d2, d3, ts_lid(ts_find(x, y, z), partial), 1.0f);
}

/* ------------------------------------------------------------------ TileEntityShulkerBoxRenderer */
static void shulker_draw(int color, int facing, float progress, float d, float d2, float d3) {
    ModelShulker *m = (ModelShulker *)model_get("ModelShulker");
    if (!m) return;
    char tex[96];
    snprintf(tex, sizeof tex, "textures/entity/shulker/shulker_%s.png", DYE_NAME[color & 15]);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_TRUE);
    glDisable(GL_CULL_FACE);
    int dst = bind_or_destroy(tex, 4.0f, 4.0f);
    glPushMatrix();
    rm_color(1.0f, 1.0f, 1.0f, 1.0f);
    glTranslatef(d + 0.5f, d2 + 1.5f, d3 + 0.5f);
    glScalef(1.0f, -1.0f, -1.0f);
    glTranslatef(0.0f, 1.0f, 0.0f);
    glScalef(0.9995f, 0.9995f, 0.9995f);
    glTranslatef(0.0f, -1.0f, 0.0f);
    switch (facing) {
    case FACE_DOWN: glTranslatef(0.0f, 2.0f, 0.0f); glRotatef(180.0f, 1.0f, 0.0f, 0.0f); break;
    case FACE_UP: break;
    case FACE_NORTH: glTranslatef(0.0f, 1.0f, 1.0f); glRotatef(90.0f, 1.0f, 0.0f, 0.0f); glRotatef(180.0f, 0.0f, 0.0f, 1.0f); break;
    case FACE_SOUTH: glTranslatef(0.0f, 1.0f, -1.0f); glRotatef(90.0f, 1.0f, 0.0f, 0.0f); break;
    case FACE_WEST: glTranslatef(-1.0f, 1.0f, 0.0f); glRotatef(90.0f, 1.0f, 0.0f, 0.0f); glRotatef(-90.0f, 0.0f, 0.0f, 1.0f); break;
    case FACE_EAST: glTranslatef(1.0f, 1.0f, 0.0f); glRotatef(90.0f, 1.0f, 0.0f, 0.0f); glRotatef(90.0f, 0.0f, 0.0f, 1.0f); break;
    default: break;
    }
    mp_group_begin();
    mp_render(m->base, 0.0625f);
    glTranslatef(0.0f, -progress * 0.5f, 0.0f);
    glRotatef(270.0f * progress, 0.0f, 1.0f, 0.0f);
    mp_render(m->lid, 0.0625f);
    mp_group_end();
    glEnable(GL_CULL_FACE);
    glPopMatrix();
    rm_color(1.0f, 1.0f, 1.0f, 1.0f);
    destroy_end(dst);
}

static void render_shulker_box(World *w, int x, int y, int z, BState s, float d, float d2, float d3, float partial) {
    int facing = bs_get(s, &PROP_FACING);
    if (facing < 0) facing = FACE_UP;
    float p = ts_lid(ts_find(x, y, z), partial);
    float p2 = tile_shulker_progress(w, x, y, z, partial);
    if (p2 > p) p = p2;
    shulker_draw(BS_ID(s) - 219, facing, p, d, d2, d3);
}

/* ------------------------------------------------------------------ TileEntitySignRenderer */
static void render_sign(World *w, const Nbt *t, BState s, float d, float d2, float d3) {
    (void)w;
    ModelSign *m = (ModelSign *)model_get("ModelSign");
    if (!m) return;
    int meta = block_meta(s);
    glPushMatrix();
    if (BS_ID(s) == ID_STANDING_SIGN) {
        glTranslatef(d + 0.5f, d2 + 0.5f, d3 + 0.5f);
        float f5 = (float)(meta * 360) / 16.0f;
        glRotatef(-f5, 0.0f, 1.0f, 0.0f);
        m->stick->show = 1;
    } else {
        float f3 = 0.0f;
        if (meta == 2) f3 = 180.0f;
        if (meta == 4) f3 = 90.0f;
        if (meta == 5) f3 = -90.0f;
        glTranslatef(d + 0.5f, d2 + 0.5f, d3 + 0.5f);
        glRotatef(-f3, 0.0f, 1.0f, 0.0f);
        glTranslatef(0.0f, -0.3125f, -0.4375f);
        m->stick->show = 0;
    }
    int dst = bind_or_destroy("textures/entity/sign.png", 4.0f, 2.0f);
    glPushMatrix();
    glScalef(0.6666667f, -0.6666667f, -0.6666667f);
    mdl_sign_render(m);
    glPopMatrix();
    glTranslatef(0.0f, 0.33333334f, 0.046666667f);
    glScalef(0.010416667f, -0.010416667f, 0.010416667f);
    glNormal3f(0.0f, 0.0f, -0.010416667f);
    glDepthMask(GL_FALSE);
    for (int i = 0; i < 4 && !dst; i++) {   /* no text in the destroy pass */
        char key[8], text[1024], wrapped[1024];
        snprintf(key, sizeof key, "Text%d", i + 1);
        sign_line(nbt_string(t, key, NULL), text, sizeof text);
        if (!text[0]) continue;
        /* GuiUtilRenderComponents.splitText(component, 90, ...).get(0) */
        font_wrap(text, 90, wrapped, sizeof wrapped);
        char *nl = strchr(wrapped, '\n');
        if (nl) *nl = 0;
        font_draw(wrapped, (float)(-font_width(wrapped) / 2), (float)(i * 10 - 4 * 5), 0);
    }
    glDepthMask(GL_TRUE);
    rm_color(1.0f, 1.0f, 1.0f, 1.0f);
    glPopMatrix();
    destroy_end(dst);
}

/* ------------------------------------------------------------------ TileEntityBannerRenderer */
static void banner_draw(int standing, int meta, int64_t world_time, int px, int py, int pz, float d, float d2, float d3,
                        float partial, int base_dmg, const Nbt *patterns) {
    ModelBanner *m = (ModelBanner *)model_get("ModelBanner");
    if (!m) return;
    glPushMatrix();
    if (standing) {
        glTranslatef(d + 0.5f, d2 + 0.5f, d3 + 0.5f);
        float f5 = (float)(meta * 360) / 16.0f;
        glRotatef(-f5, 0.0f, 1.0f, 0.0f);
        m->stand->show = 1;
    } else {
        float f3 = 0.0f;
        if (meta == 2) f3 = 180.0f;
        if (meta == 4) f3 = 90.0f;
        if (meta == 5) f3 = -90.0f;
        glTranslatef(d + 0.5f, d2 - 0.16666667f, d3 + 0.5f);
        glRotatef(-f3, 0.0f, 1.0f, 0.0f);
        glTranslatef(0.0f, -0.3125f, -0.4375f);
        m->stand->show = 0;
    }
    float f3 = (float)(px * 7 + py * 9 + pz * 13) + (float)world_time + partial;
    m->slate->rx = (-0.0125f + 0.01f * mh_cos(f3 * PI_F * 0.02f)) * PI_F;
    glBindTexture(GL_TEXTURE_2D, banner_texture(0, base_dmg, patterns));
    glPushMatrix();
    glScalef(0.6666667f, -0.6666667f, -0.6666667f);
    mdl_banner_render(m);
    glPopMatrix();
    rm_color(1.0f, 1.0f, 1.0f, 1.0f);
    glPopMatrix();
}

static void render_banner(World *w, int x, int y, int z, const Nbt *t, BState s, float d, float d2, float d3, float partial) {
    banner_draw(BS_ID(s) == ID_STANDING_BANNER, block_meta(s), w->info.total_time, x, y, z, d, d2, d3, partial,
                (int)nbt_int(t, "Base", 0), nbt_get(t, "Patterns"));
}

/* ------------------------------------------------------------------ TileEntitySkullRenderer */
/* the owner profile's cached skin, else DefaultPlayerSkin for its UUID (skins.c) */
static const char *skull_player_texture(const Nbt *owner) { return skins_for_owner(owner); }

void render_tile_skull(float f, float f2, float f3, int facing, float f4, int n, const Nbt *owner, float f5) {
    Model *model = model_get("ModelSkeletonHead");
    const char *tex;
    switch (n) {
    default: tex = "textures/entity/skeleton/skeleton.png"; break;
    case 1: tex = "textures/entity/skeleton/wither_skeleton.png"; break;
    case 2: tex = "textures/entity/zombie/zombie.png"; model = model_get("ModelHumanoidHead"); break;
    case 3: model = model_get("ModelHumanoidHead"); tex = skull_player_texture(owner); break;
    case 4: tex = "textures/entity/creeper/creeper.png"; break;
    case 5: tex = "textures/entity/enderdragon/dragon.png"; model = model_get("ModelDragonHead"); break;
    }
    if (!model) return;
    int dst = bind_or_destroy(tex, 4.0f, 2.0f);
    glPushMatrix();
    glDisable(GL_CULL_FACE);
    if (facing == FACE_UP) {
        glTranslatef(f + 0.5f, f2, f3 + 0.5f);
    } else {
        switch (facing) {
        case FACE_NORTH: glTranslatef(f + 0.5f, f2 + 0.25f, f3 + 0.74f); break;
        case FACE_SOUTH: glTranslatef(f + 0.5f, f2 + 0.25f, f3 + 0.26f); f4 = 180.0f; break;
        case FACE_WEST: glTranslatef(f + 0.74f, f2 + 0.25f, f3 + 0.5f); f4 = 270.0f; break;
        default: glTranslatef(f + 0.26f, f2 + 0.25f, f3 + 0.5f); f4 = 90.0f; break;
        }
    }
    glEnable(GL_NORMALIZE);
    glScalef(-1.0f, -1.0f, 1.0f);
    glEnable(GL_ALPHA_TEST);
    GLboolean blend = glIsEnabled(GL_BLEND);
    if (n == 3) {
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    }
    model_render(model, NULL, f5, 0.0f, 0.0f, f4, 0.0f, 0.0625f);
    if (n == 3 && !blend) glDisable(GL_BLEND);
    glPopMatrix();
    destroy_end(dst);
}

static void render_skull(World *w, int x, int y, int z, const Nbt *t, BState s, float d, float d2, float d3, float partial) {
    (void)w;
    int type = (int)nbt_int(t, "SkullType", 0);
    float anim = 0.0f;
    if (type == 5) {
        TileState *ts = ts_find(x, y, z);
        if (ts) anim = ts->dragon_animated ? (float)ts->dragon_ticks + partial : (float)ts->dragon_ticks;
    }
    render_tile_skull(d, d2, d3, block_meta(s) & 7, (float)(nbt_int(t, "Rot", 0) * 360) / 16.0f, type, nbt_get(t, "Owner"), anim);
    glEnable(GL_CULL_FACE);
}

/* ------------------------------------------------------------------ TileEntityBedRenderer */
static void bed_piece(int head, float d, float d2, float d3, int n) {
    ModelBed *m = (ModelBed *)model_get("ModelBed");
    if (!m) return;
    mdl_bed_prepare_piece(m, head);
    glPushMatrix();
    float f2 = 0.0f, f3 = 0.0f, f4 = 0.0f;
    if (n == 2) f2 = 0.0f;                                   /* NORTH.getHorizontalIndex() */
    else if (n == 0) { f2 = 180.0f; f3 = 1.0f; f4 = 1.0f; }  /* SOUTH */
    else if (n == 1) { f2 = -90.0f; f4 = 1.0f; }             /* WEST */
    else if (n == 3) { f2 = 90.0f; f3 = 1.0f; }              /* EAST */
    glTranslatef(d + f3, d2 + 0.5625f, d3 + f4);
    glRotatef(90.0f, 1.0f, 0.0f, 0.0f);
    glRotatef(f2, 0.0f, 0.0f, 1.0f);
    glPushMatrix();
    mdl_bed_render(m);
    glPopMatrix();
    rm_color(1.0f, 1.0f, 1.0f, 1.0f);
    glPopMatrix();
}

static void bind_bed(int color) {
    char tex[64];
    snprintf(tex, sizeof tex, "textures/entity/bed/%s.png", DYE_NAME[color & 15]);
    rm_bind(tex);
}

static void render_bed(World *w, const Nbt *t, BState s, float d, float d2, float d3) {
    (void)w;
    int meta = block_meta(s);
    int color = nbt_get(t, "color") ? (int)nbt_int(t, "color", 14) : 14;
    int dst = 0;
    if (g_destroy >= 0) dst = bind_or_destroy(NULL, 4.0f, 4.0f);
    else bind_bed(color);
    bed_piece((meta & 8) != 0, d, d2, d3, meta & 3);
    destroy_end(dst);
}

/* ------------------------------------------------------------------ TileEntityBeaconRenderer */
static void beam_segment(double d, double d2, double d3, double d4, double d5, double d6, int n, int n2, const float *col, double d7, double d8) {
    int n3 = n + n2;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glDisable(GL_LIGHTING);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE);
    double d9 = d6 + d4;
    double d10 = n2 < 0 ? d9 : -d9;
    double fl = d10 * 0.2 - (double)floor_i(d10 * 0.1);
    double d11 = fl - floor(fl);
    float f = col[0], f2 = col[1], f3 = col[2];
    double d12 = d9 * 0.025 * -1.5;
    double d13 = 0.5 + cos(d12 + 2.356194490192345) * d7;
    double d14 = 0.5 + sin(d12 + 2.356194490192345) * d7;
    double d15 = 0.5 + cos(d12 + 0.7853981633974483) * d7;
    double d16 = 0.5 + sin(d12 + 0.7853981633974483) * d7;
    double d17 = 0.5 + cos(d12 + 3.9269908169872414) * d7;
    double d18 = 0.5 + sin(d12 + 3.9269908169872414) * d7;
    double d19 = 0.5 + cos(d12 + 5.497787143782138) * d7;
    double d20 = 0.5 + sin(d12 + 5.497787143782138) * d7;
    double d23 = -1.0 + d11;
    double d24 = (double)n2 * d5 * (0.5 / d7) + d23;
    double y0 = d2 + (double)n, y1 = d2 + (double)n3;
    rm_color(f, f2, f3, 1.0f);
    glBegin(GL_QUADS);
#define BV(px, py, pz, u, v) glTexCoord2d(u, v), glVertex3d(px, py, pz)
    BV(d + d13, y1, d3 + d14, 1.0, d24); BV(d + d13, y0, d3 + d14, 1.0, d23); BV(d + d15, y0, d3 + d16, 0.0, d23); BV(d + d15, y1, d3 + d16, 0.0, d24);
    BV(d + d19, y1, d3 + d20, 1.0, d24); BV(d + d19, y0, d3 + d20, 1.0, d23); BV(d + d17, y0, d3 + d18, 0.0, d23); BV(d + d17, y1, d3 + d18, 0.0, d24);
    BV(d + d15, y1, d3 + d16, 1.0, d24); BV(d + d15, y0, d3 + d16, 1.0, d23); BV(d + d19, y0, d3 + d20, 0.0, d23); BV(d + d19, y1, d3 + d20, 0.0, d24);
    BV(d + d17, y1, d3 + d18, 1.0, d24); BV(d + d17, y0, d3 + d18, 1.0, d23); BV(d + d13, y0, d3 + d14, 0.0, d23); BV(d + d13, y1, d3 + d14, 0.0, d24);
    glEnd();
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDepthMask(GL_FALSE);
    double e12 = 0.5 - d8, e13 = 0.5 - d8, e14 = 0.5 + d8, e15 = 0.5 - d8, e16 = 0.5 - d8, e17 = 0.5 + d8, e18 = 0.5 + d8, e19 = 0.5 + d8;
    double e22 = -1.0 + d11;
    double e23 = (double)n2 * d5 + e22;
    rm_color(f, f2, f3, 0.125f);
    glBegin(GL_QUADS);
    BV(d + e12, y1, d3 + e13, 1.0, e23); BV(d + e12, y0, d3 + e13, 1.0, e22); BV(d + e14, y0, d3 + e15, 0.0, e22); BV(d + e14, y1, d3 + e15, 0.0, e23);
    BV(d + e18, y1, d3 + e19, 1.0, e23); BV(d + e18, y0, d3 + e19, 1.0, e22); BV(d + e16, y0, d3 + e17, 0.0, e22); BV(d + e16, y1, d3 + e17, 0.0, e23);
    BV(d + e14, y1, d3 + e15, 1.0, e23); BV(d + e14, y0, d3 + e15, 1.0, e22); BV(d + e18, y0, d3 + e19, 0.0, e22); BV(d + e18, y1, d3 + e19, 0.0, e23);
    BV(d + e16, y1, d3 + e17, 1.0, e23); BV(d + e16, y0, d3 + e17, 1.0, e22); BV(d + e12, y0, d3 + e13, 0.0, e22); BV(d + e12, y1, d3 + e13, 0.0, e23);
#undef BV
    glEnd();
    glEnable(GL_LIGHTING);
    glEnable(GL_TEXTURE_2D);
    glDepthMask(GL_TRUE);
}

/* TileEntityBeacon.updateSegmentColors */
static void beacon_update_segments(World *w, TileState *t) {
    int x = t->x, y = t->y, z = t->z;
    t->seg_count = 1;
    t->seg_h[0] = 0;
    dye_components(0, t->seg_c[0]);
    t->complete = 1;
    int first = 1;
    for (int n = y + 1; n < 256; n++) {
        BState s = world_get_state(w, x, n, z);
        int id = BS_ID(s);
        float c[3];
        if (id == ID_STAINED_GLASS || id == ID_STAINED_GLASS_PANE) {
            int ci = bs_get(s, &PROP_COLOR);
            dye_components(ci < 0 ? 0 : ci, c);
        } else {
            if (blk_light_opacity(s) < 15 || id == ID_BEDROCK) { t->seg_h[t->seg_count - 1]++; continue; }
            t->complete = 0;
            t->seg_count = 0;
            break;
        }
        float *cur = t->seg_c[t->seg_count - 1];
        if (!first) { c[0] = (cur[0] + c[0]) / 2.0f; c[1] = (cur[1] + c[1]) / 2.0f; c[2] = (cur[2] + c[2]) / 2.0f; }
        if (c[0] == cur[0] && c[1] == cur[1] && c[2] == cur[2]) {
            t->seg_h[t->seg_count - 1]++;
        } else if (t->seg_count < 64) {
            t->seg_h[t->seg_count] = 1;
            memcpy(t->seg_c[t->seg_count], c, sizeof c);
            t->seg_count++;
        } else {
            t->seg_h[t->seg_count - 1]++;
        }
        first = 0;
    }
    if (t->complete) {
        int levels = 0;
        for (int n = 1; n <= 4; n++) {
            int n6 = y - n;
            if (n6 < 0) break;
            int ok = 1;
            for (int i = x - n; i <= x + n && ok; i++)
                for (int j = z - n; j <= z + n; j++) {
                    int b = BS_ID(world_get_state(w, i, n6, j));
                    if (b == 133 || b == 41 || b == 57 || b == 42) continue;   /* emerald, gold, diamond, iron blocks */
                    ok = 0;
                    break;
                }
            if (!ok) break;
            levels = n;
        }
        if (levels == 0) t->complete = 0;
    }
}

static void render_beacon(World *w, int x, int y, int z, float d, float d2, float d3, float partial) {
    TileState *t = ts_get(x, y, z);
    if (t->seg_time < 0) { beacon_update_segments(w, t); t->seg_time = w->info.total_time; }
    /* shouldBeamRender */
    float scale = 0.0f;
    if (t->complete) {
        int n = (int)(w->info.total_time - t->beam_counter);
        t->beam_counter = w->info.total_time;
        if (n > 1) {
            t->beam_scale -= (float)n / 40.0f;
            if (t->beam_scale < 0.0f) t->beam_scale = 0.0f;
        }
        t->beam_scale += 0.025f;
        if (t->beam_scale > 1.0f) t->beam_scale = 1.0f;
        scale = t->beam_scale;
    }
    glAlphaFunc(GL_GREATER, 0.1f);
    rm_bind("textures/entity/beacon_beam.png");
    if (scale > 0.0f) {
        GLboolean fog = glIsEnabled(GL_FOG);
        glDisable(GL_FOG);
        int n = 0;
        for (int i = 0; i < t->seg_count; i++) {
            beam_segment(d, d2, d3, partial, scale, (double)w->info.total_time, n, t->seg_h[i], t->seg_c[i], 0.2, 0.25);
            n += t->seg_h[i];
        }
        if (fog) glEnable(GL_FOG);
    }
    glDisable(GL_BLEND);
    glEnable(GL_CULL_FACE);
}

/* ------------------------------------------------------------------ TileEntityEndPortalRenderer / EndGateway */
static int end_passes(double d) {
    return d > 36864.0 ? 1 : d > 25600.0 ? 3 : d > 16384.0 ? 5 : d > 9216.0 ? 7 : d > 4096.0 ? 9 : d > 1024.0 ? 11 : d > 576.0 ? 13 : d > 256.0 ? 14 : 15;
}

static void end_portal_draw(World *w, int x, int y, int z, int gateway, double d, double d2, double d3) {
    glDisable(GL_LIGHTING);
    JRandom rnd;
    jr_seed(&rnd, 31100);
    float mv[16], pr[16], fog_col[4];
    glGetFloatv(GL_MODELVIEW_MATRIX, mv);
    glGetFloatv(GL_PROJECTION_MATRIX, pr);
    glGetFloatv(GL_FOG_COLOR, fog_col);
    double d4 = d * d + d2 * d2 + d3 * d3;
    int n2 = end_passes(d4) + (gateway ? 1 : 0);
    float f3 = gateway ? 1.0f : 0.75f;
    int faces[6] = {0, 1, 0, 0, 0, 0};   /* DOWN UP NORTH SOUTH WEST EAST */
    if (gateway) {
        BState s = world_get_state(w, x, y, z);
        const Block *b = bs_block(s);
        for (int f = 0; f < 6; f++) faces[f] = b->cls->should_side_render(b, b->default_state, w, x, y, z, (Facing)f);
    }
    int bl = 0;
    double sys = fmod(plat_time() * 1000.0, 800000.0);
    for (int i = 0; i < n2; i++) {
        glPushMatrix();
        float f4 = 2.0f / (float)(18 - i);
        if (i == 0) {
            rm_bind("textures/environment/end_sky.png");
            f4 = 0.15f;
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        }
        if (i >= 1) {
            rm_bind("textures/entity/end_portal.png");
            bl = 1;
            float black[4] = {0, 0, 0, 1};
            glFogfv(GL_FOG_COLOR, black);   /* EntityRenderer.setupFogColor(true) */
        }
        if (i == 1) {
            glEnable(GL_BLEND);
            glBlendFunc(GL_ONE, GL_ONE);
        }
        glTexGeni(GL_S, GL_TEXTURE_GEN_MODE, GL_EYE_LINEAR);
        glTexGeni(GL_T, GL_TEXTURE_GEN_MODE, GL_EYE_LINEAR);
        glTexGeni(GL_R, GL_TEXTURE_GEN_MODE, GL_EYE_LINEAR);
        {
            float ps[4] = {1, 0, 0, 0}, pt[4] = {0, 1, 0, 0}, prr[4] = {0, 0, 1, 0};
            glTexGenfv(GL_S, GL_EYE_PLANE, ps);
            glTexGenfv(GL_T, GL_EYE_PLANE, pt);
            glTexGenfv(GL_R, GL_EYE_PLANE, prr);
        }
        glEnable(GL_TEXTURE_GEN_S);
        glEnable(GL_TEXTURE_GEN_T);
        glEnable(GL_TEXTURE_GEN_R);
        glPopMatrix();
        glMatrixMode(GL_TEXTURE);
        glPushMatrix();
        glLoadIdentity();
        glTranslatef(0.5f, 0.5f, 0.0f);
        glScalef(0.5f, 0.5f, 1.0f);
        float f5 = (float)(i + 1);
        glTranslatef(17.0f / f5, (2.0f + f5 / 1.5f) * ((float)sys / 800000.0f), 0.0f);
        glRotatef((f5 * f5 * 4321.0f + f5 * 9.0f) * 2.0f, 0.0f, 0.0f, 1.0f);
        glScalef(4.5f - f5 / 4.0f, 4.5f - f5 / 4.0f, 1.0f);
        glMultMatrixf(pr);
        glMultMatrixf(mv);
        float f6 = (jr_next_float(&rnd) * 0.5f + 0.1f) * f4;
        float f7 = (jr_next_float(&rnd) * 0.5f + 0.4f) * f4;
        float f8 = (jr_next_float(&rnd) * 0.5f + 0.5f) * f4;
        glColor4f(f6, f7, f8, 1.0f);
        glBegin(GL_QUADS);
        if (faces[FACE_SOUTH]) {
            glVertex3d(d, d2, d3 + 1.0); glVertex3d(d + 1.0, d2, d3 + 1.0); glVertex3d(d + 1.0, d2 + 1.0, d3 + 1.0); glVertex3d(d, d2 + 1.0, d3 + 1.0);
        }
        if (faces[FACE_NORTH]) {
            glVertex3d(d, d2 + 1.0, d3); glVertex3d(d + 1.0, d2 + 1.0, d3); glVertex3d(d + 1.0, d2, d3); glVertex3d(d, d2, d3);
        }
        if (faces[FACE_EAST]) {
            glVertex3d(d + 1.0, d2 + 1.0, d3); glVertex3d(d + 1.0, d2 + 1.0, d3 + 1.0); glVertex3d(d + 1.0, d2, d3 + 1.0); glVertex3d(d + 1.0, d2, d3);
        }
        if (faces[FACE_WEST]) {
            glVertex3d(d, d2, d3); glVertex3d(d, d2, d3 + 1.0); glVertex3d(d, d2 + 1.0, d3 + 1.0); glVertex3d(d, d2 + 1.0, d3);
        }
        if (faces[FACE_DOWN]) {
            glVertex3d(d, d2, d3); glVertex3d(d + 1.0, d2, d3); glVertex3d(d + 1.0, d2, d3 + 1.0); glVertex3d(d, d2, d3 + 1.0);
        }
        if (faces[FACE_UP]) {
            glVertex3d(d, d2 + (double)f3, d3 + 1.0); glVertex3d(d + 1.0, d2 + (double)f3, d3 + 1.0);
            glVertex3d(d + 1.0, d2 + (double)f3, d3); glVertex3d(d, d2 + (double)f3, d3);
        }
        glEnd();
        glPopMatrix();
        glMatrixMode(GL_MODELVIEW);
    }
    glDisable(GL_BLEND);
    glDisable(GL_TEXTURE_GEN_S);
    glDisable(GL_TEXTURE_GEN_T);
    glDisable(GL_TEXTURE_GEN_R);
    glEnable(GL_LIGHTING);
    if (bl) glFogfv(GL_FOG_COLOR, fog_col);
    glColor4f(1, 1, 1, 1);
}

static void render_end_gateway(World *w, int x, int y, int z, const Nbt *t, float d, float d2, float d3, float partial) {
    GLboolean fog = glIsEnabled(GL_FOG);
    glDisable(GL_FOG);
    /* TileEntityEndGateway: the Age the tile tick advances and the teleport cooldown (40 after every teleport and
     * every 2400 ticks, the block event 1 the client receives) */
    int64_t age = nbt_int(t, "Age", 0);
    int cooldown = *tile_gateway_cooldown(w, x, y, z);
    int spawning = age < 200, cooling = cooldown > 0;
    if (spawning || cooling) {
        glAlphaFunc(GL_GREATER, 0.1f);
        rm_bind("textures/entity/end_gateway_beam.png");
        float f3 = spawning ? clampf(((float)age + partial) / 200.0f, 0.0f, 1.0f)           /* getSpawnPercent */
                            : 1.0f - clampf(((float)cooldown - partial) / 40.0f, 0.0f, 1.0f);   /* getCooldownPercent */
        double d4 = spawning ? 256.0 - d2 : 50.0;
        f3 = mh_sin(f3 * PI_F);
        int n2 = floor_i((double)f3 * d4);
        float col[3];
        dye_components(spawning ? 2 : 10, col);   /* MAGENTA while spawning, PURPLE while cooling down */
        beam_segment(d, d2, d3, partial, f3, (double)w->info.total_time, 0, n2, col, 0.15, 0.175);
        beam_segment(d, d2, d3, partial, f3, (double)w->info.total_time, 0, -n2, col, 0.15, 0.175);
    }
    end_portal_draw(w, x, y, z, 1, d, d2, d3);
    if (fog) glEnable(GL_FOG);
    glDisable(GL_BLEND);
    glEnable(GL_CULL_FACE);
}

/* ------------------------------------------------------------------ TileEntityEnchantmentTableRenderer */
static JRandom g_ench_rand;
static int g_ench_rand_init;

static float wrap_pi(float f) {
    while (f >= PI_F) f -= PI_F * 2;
    while (f < -PI_F) f += PI_F * 2;
    return f;
}

static void enchant_tick(TileState *t) {
    if (!g_ench_rand_init) { jr_seed(&g_ench_rand, (int64_t)(plat_time() * 1000.0)); g_ench_rand_init = 1; }
    t->spread_prev = t->spread;
    t->rot_prev = t->rot;
    Entity *p = g_viewer ? &g_viewer->e : NULL;
    int is_near = 0;
    if (p) {
        double dx = p->posX - ((double)t->x + 0.5), dy = p->posY - ((double)t->y + 0.5), dz = p->posZ - ((double)t->z + 0.5);
        is_near = dx * dx + dy * dy + dz * dz < 9.0;
    }
    if (is_near) {
        double d = p->posX - (double)((float)t->x + 0.5f);
        double d2 = p->posZ - (double)((float)t->z + 0.5f);
        t->t_rot = (float)mh_atan2(d2, d);
        t->spread += 0.1f;
        if (t->spread < 0.5f || jr_next_int_n(&g_ench_rand, 40) == 0) {
            float f2 = t->flip_t;
            do { t->flip_t += (float)jr_int_diff(&g_ench_rand, 4); } while (f2 == t->flip_t);
        }
    } else {
        t->t_rot += 0.02f;
        t->spread -= 0.1f;
    }
    t->rot = wrap_pi(t->rot);
    t->t_rot = wrap_pi(t->t_rot);
    float f = wrap_pi(t->t_rot - t->rot);
    t->rot += f * 0.4f;
    if (t->spread < 0.0f) t->spread = 0.0f;
    if (t->spread > 1.0f) t->spread = 1.0f;
    t->tick_count++;
    t->page_flip_prev = t->page_flip;
    float f3 = (t->flip_t - t->page_flip) * 0.4f;
    if (f3 < -0.2f) f3 = -0.2f;
    if (f3 > 0.2f) f3 = 0.2f;
    t->flip_a += (f3 - t->flip_a) * 0.9f;
    t->page_flip += t->flip_a;
}

static void render_enchanting_table(int x, int y, int z, float d, float d2, float d3, float f) {
    Model *book = model_get("ModelBook");
    if (!book) return;
    TileState *t = ts_get(x, y, z);
    glPushMatrix();
    glTranslatef(d + 0.5f, d2 + 0.75f, d3 + 0.5f);
    float f4 = (float)t->tick_count + f;
    glTranslatef(0.0f, 0.1f + mh_sin(f4 * 0.1f) * 0.01f, 0.0f);
    float f3 = wrap_pi(t->rot - t->rot_prev);
    float f5 = t->rot_prev + f3 * f;
    glRotatef(-f5 * 57.295776f, 0.0f, 1.0f, 0.0f);
    glRotatef(80.0f, 0.0f, 0.0f, 1.0f);
    rm_bind("textures/entity/enchanting_table_book.png");
    float f6 = t->page_flip_prev + (t->page_flip - t->page_flip_prev) * f + 0.25f;
    float f7 = t->page_flip_prev + (t->page_flip - t->page_flip_prev) * f + 0.75f;
    f6 = (f6 - (float)floor_i(f6)) * 1.6f - 0.3f;
    f7 = (f7 - (float)floor_i(f7)) * 1.6f - 0.3f;
    if (f6 < 0.0f) f6 = 0.0f;
    if (f7 < 0.0f) f7 = 0.0f;
    if (f6 > 1.0f) f6 = 1.0f;
    if (f7 > 1.0f) f7 = 1.0f;
    float f8 = t->spread_prev + (t->spread - t->spread_prev) * f;
    glEnable(GL_CULL_FACE);
    model_render(book, NULL, f4, f6, f7, f8, 0.0f, 0.0625f);
    glPopMatrix();
}

/* ------------------------------------------------------------------ TileEntityPistonRenderer */
static void render_piston(World *w, int x, int y, int z, const Nbt *t, float d, float d2, float d3, float partial) {
    int bid = (int)nbt_int(t, "blockId", 0);
    BState s = block_state_from_legacy(bid, (int)nbt_int(t, "blockData", 0));
    if (BS_ID(s) == 0) return;
    float progress = (float)nbt_double(t, "progress", 0.0);
    if (progress >= 1.0f) return;
    int extending = (int)nbt_int(t, "extending", 0);
    int facing = (int)nbt_int(t, "facing", 0);
    if (facing < 0 || facing > 5) facing = 0;
    /* getOffsetX(f) = facing.x * getExtendedProgress(progress); no client ticking, so progress is the stored value */
    float ext = extending ? progress - 1.0f : 1.0f - progress;
    glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
    rm_lighting(0);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_CULL_FACE);
    glPushMatrix();
    glTranslatef(d + (float)FACE_DX[facing] * ext, d2 + (float)FACE_DY[facing] * ext, d3 + (float)FACE_DZ[facing] * ext);
    blockrender_model_immediate(s, w, x, y, z, world_get_combined_light(w, x, y, z, 0), NULL, 1.0f);
    glPopMatrix();
    glDisable(GL_BLEND);
    glEnable(GL_CULL_FACE);
    rm_lighting(1);
    (void)partial;
}

/* ------------------------------------------------------------------ client ticking of animation state */
/* MobSpawnerBaseLogic.updateSpawner, isRemote branch: while a player is within RequiredPlayerRange the spawner puffs
 * SMOKE_NORMAL + FLAME at a random point inside the block and spins its mob by 1000 / (delay + 200) degrees/10 a tick;
 * otherwise the rotation freezes. The particle positions use a renderer-local random, not the world's. */
static void spawner_client_tick(World *w, TileState *t) {
    static JRandom r;
    static int r_ready;
    if (!r_ready) { jr_seed(&r, 0x5eed5eedLL); r_ready = 1; }
    double dx = g_viewer ? g_viewer->e.posX - ((double)t->x + 0.5) : 1e9;
    double dy = g_viewer ? g_viewer->e.posY - ((double)t->y + 0.5) : 1e9;
    double dz = g_viewer ? g_viewer->e.posZ - ((double)t->z + 0.5) : 1e9;
    double range = t->player_range > 0 ? t->player_range : 16;
    if (dx * dx + dy * dy + dz * dz >= range * range) { t->prev_mob_rot = t->mob_rot; return; }
    double px = (double)((float)t->x + jr_next_float(&r));
    double py = (double)((float)t->y + jr_next_float(&r));
    double pz = (double)((float)t->z + jr_next_float(&r));
    particles_spawn(w, PT_SMOKE_NORMAL, px, py, pz, 0, 0, 0, 0);
    particles_spawn(w, PT_FLAME, px, py, pz, 0, 0, 0, 0);
    if (t->spawn_delay > 0) t->spawn_delay--;
    t->prev_mob_rot = t->mob_rot;
    t->mob_rot = fmod(t->mob_rot + (double)(1000.0f / ((float)t->spawn_delay + 200.0f)), 360.0);
}

/* TileEntityMobSpawnerRenderer.renderMob: the cached spawn entity, scaled to fit (0.53125 / max(width, height) for
 * mobs larger than a block), spinning at 10x the logic's rotation and tilted 30 degrees */
static void render_spawner(World *w, int x, int y, int z, const Nbt *t, float d, float d2, float d3, float partial) {
    TileState *ts = ts_get(x, y, z);
    ts->player_range = nbt_get(t, "RequiredPlayerRange") ? (int16_t)nbt_int(t, "RequiredPlayerRange", 16) : 16;
    ts->spawn_delay = nbt_get(t, "Delay") ? (int16_t)nbt_int(t, "Delay", 20) : 20;
    const Nbt *data = nbt_get(t, "SpawnData");
    const char *id = data && data->type == TAG_COMPOUND ? nbt_string(data, "id", "") : "minecraft:pig";
    if (strcmp(ts->cached_id, id)) {
        if (ts->cached) entity_free(ts->cached);
        ts->cached = NULL;
        snprintf(ts->cached_id, sizeof ts->cached_id, "%s", id);
        if (data && data->type == TAG_COMPOUND) ts->cached = entity_create_from_nbt(w, data, 0);
        else {                                         /* readFromNBT without SpawnData: the default pig */
            Nbt *pig = nbt_new(TAG_COMPOUND, "");
            nbt_set_string(pig, "id", "minecraft:pig");
            ts->cached = entity_create_from_nbt(w, pig, 0);
            nbt_free(pig);
        }
    }
    Entity *e = ts->cached;
    if (!e) return;
    glPushMatrix();
    glTranslatef(d + 0.5f, d2, d3 + 0.5f);
    float f2 = 0.53125f;
    float f3 = e->width > e->height ? e->width : e->height;
    if ((double)f3 > 1.0) f2 /= f3;
    glTranslatef(0.0f, 0.4f, 0.0f);
    glRotatef((float)(ts->prev_mob_rot + (ts->mob_rot - ts->prev_mob_rot) * (double)partial) * 10.0f, 0.0f, 1.0f, 0.0f);
    glTranslatef(0.0f, -0.2f, 0.0f);
    glRotatef(-30.0f, 1.0f, 0.0f, 0.0f);
    glScalef(f2, f2, f2);
    /* renderMob: setLocationAndAngles(d, d2, d3, 0, 0) with the camera-relative render position, like vanilla (the
     * lightmap stays the one the dispatcher set for the spawner; what reads the entity's own position - the shadow and
     * name tag distance checks, Entity.getBrightness - sees those small coordinates), then renderEntity(..., false) */
    e->posX = e->prevPosX = e->lastTickPosX = (double)x - g_cam_x;
    e->posY = e->prevPosY = e->lastTickPosY = (double)y - g_cam_y;
    e->posZ = e->prevPosZ = e->lastTickPosZ = (double)z - g_cam_z;
    {
        float hw = e->width / 2.0f;
        e->bb = aabb(e->posX - hw, e->posY, e->posZ - hw, e->posX + hw, e->posY + e->height, e->posZ + hw);
    }
    e->rotationYaw = e->prevRotationYaw = 0.0f;
    e->rotationPitch = e->prevRotationPitch = 0.0f;
    rm_render_entity(e, 0.0, 0.0, 0.0, 0.0f, partial, 1);
    glPopMatrix();
}

static void tick_state(World *w, TileState *t, int64_t now);
static void tick_states(World *w) {
    int64_t now = w->info.total_time;
    if (g_ts_bits_on < 0) g_ts_bits_on = !(getenv("SC_TSBITS") && atoi(getenv("SC_TSBITS")) == 0);
    if (!g_ts_bits_on) {
        for (int i = 0; i < TS_CAP; i++) if (g_ts[i].used) tick_state(w, &g_ts[i], now);
        return;
    }
    for (int k = 0; k < TS_CAP / 64; k++)
        for (uint64_t b = g_ts_bits[k]; b; b &= b - 1) tick_state(w, &g_ts[k * 64 + sc_ctzll((unsigned long long)b)], now);
}

static void tick_state(World *w, TileState *t, int64_t now) {
    if (g_frame - t->last_frame > 600) {
        if (t->cached) entity_free(t->cached);
        g_ts_bits[(t - g_ts) >> 6] &= ~(1ull << ((t - g_ts) & 63));
        memset(t, 0, sizeof *t);
        return;
    }
    int64_t steps = now - t->last_tick;
    if (steps <= 0) { if (steps < 0) t->last_tick = now; return; }
    if (steps > 40) steps = 40;
    t->last_tick = now;
    BState s = world_get_state(w, t->x, t->y, t->z);
    int id = BS_ID(s);
    for (int k = 0; k < steps; k++) {
        if (id == ID_CHEST || id == ID_TRAPPED_CHEST || id == ID_ENDER_CHEST || (id >= 219 && id <= 234)) {
            t->prev_lid = t->lid;
            if ((!t->open && t->lid > 0.0f) || (t->open && t->lid < 1.0f)) {
                t->lid += t->open ? 0.1f : -0.1f;
                if (t->lid > 1.0f) t->lid = 1.0f;
                if (t->lid < 0.0f) t->lid = 0.0f;
            }
        } else if (id == ID_ENCHANTING_TABLE) {
            enchant_tick(t);
        } else if (id == ID_SKULL) {
            if (world_is_block_powered(w, t->x, t->y, t->z)) { t->dragon_animated = 1; t->dragon_ticks++; }
            else t->dragon_animated = 0;
        } else if (id == ID_BEACON) {
            if ((now - (steps - 1 - k)) % 80 == 0) beacon_update_segments(w, t);
        } else if (id == 52) {
            spawner_client_tick(w, t);
        }
    }
}

void render_tile_set_chest_open(int x, int y, int z, int open) {
    TileState *t = ts_get(x, y, z);
    t->open = open;
    if (!g_w) return;
    /* InventoryLargeChest opens/closes both halves */
    int id = BS_ID(world_get_state(g_w, x, y, z));
    if (id != ID_CHEST && id != ID_TRAPPED_CHEST) return;
    static const int dx[4] = {1, -1, 0, 0}, dz[4] = {0, 0, 1, -1};
    for (int i = 0; i < 4; i++)
        if (BS_ID(world_get_state(g_w, x + dx[i], y, z + dz[i])) == id) ts_get(x + dx[i], y, z + dz[i])->open = open;
}

/* ------------------------------------------------------------------ TileEntityRendererDispatcher */
typedef enum { TE_NONE, TE_CHEST, TE_ENDER_CHEST, TE_SHULKER, TE_SIGN, TE_BANNER, TE_SKULL, TE_BED, TE_BEACON,
               TE_END_PORTAL, TE_END_GATEWAY, TE_ENCHANT, TE_PISTON, TE_SPAWNER, TE_STRUCTURE } TeKind;

/* ------------------------------------------------------------------ TileEntityStructureRenderer
 * For players who may use command blocks (and spectators): a SAVE or LOAD structure block with a size of at least 1
 * shows its (mirrored, rotated) bounding box when in SAVE mode or with "show bounding box"; SAVE mode with "show air"
 * also marks every air (blue) and structure void (red) block inside it with a small black-outlined box. Full bright,
 * no fog, blended. */

static int nbt_enum(const Nbt *t, const char *key, const char *const *names, int n, int def) {
    const char *v = nbt_string(t, key, "");
    for (int i = 0; i < n; i++) if (!strcmp(names[i], v)) return i;
    return def;
}

static void struct_box(double d, double d2, double d3, double d4, double d5, double d6) {
    /* renderBox: the strip's first and last vertices use BufferBuilder.color(float) with 223 and 0, which overflows
     * into (33, 255, 255, 222); both only start or end the strip */
    glLineWidth(2.0f);
    glBegin(GL_LINE_STRIP);
#define SV(x, y, z, r, g, b, a) (glColor4ub(r, g, b, a), glVertex3d(x, y, z))
    SV(d, d2, d3, 33, 255, 255, 222);
    SV(d, d2, d3, 223, 223, 223, 255);
    SV(d4, d2, d3, 223, 127, 127, 255);
    SV(d4, d2, d6, 223, 223, 223, 255);
    SV(d, d2, d6, 223, 223, 223, 255);
    SV(d, d2, d3, 127, 127, 223, 255);
    SV(d, d5, d3, 127, 223, 127, 255);
    SV(d4, d5, d3, 223, 223, 223, 255);
    SV(d4, d5, d6, 223, 223, 223, 255);
    SV(d, d5, d6, 223, 223, 223, 255);
    SV(d, d5, d3, 223, 223, 223, 255);
    SV(d, d5, d6, 223, 223, 223, 255);
    SV(d, d2, d6, 223, 223, 223, 255);
    SV(d4, d2, d6, 223, 223, 223, 255);
    SV(d4, d5, d6, 223, 223, 223, 255);
    SV(d4, d5, d3, 223, 223, 223, 255);
    SV(d4, d2, d3, 223, 223, 223, 255);
    SV(d4, d2, d3, 33, 255, 255, 222);
#undef SV
    glEnd();
    glLineWidth(1.0f);
}

/* RenderGlobal.drawBoundingBox into an open line strip */
static void struct_bb(double d, double d2, double d3, double d4, double d5, double d6, float r, float g, float b, float a) {
#define BV(x, y, z, al) (glColor4f(r, g, b, al), glVertex3d(x, y, z))
    BV(d, d2, d3, 0.0f); BV(d, d2, d3, a); BV(d4, d2, d3, a); BV(d4, d2, d6, a); BV(d, d2, d6, a); BV(d, d2, d3, a);
    BV(d, d5, d3, a); BV(d4, d5, d3, a); BV(d4, d5, d6, a); BV(d, d5, d6, a); BV(d, d5, d3, a);
    BV(d, d5, d6, 0.0f); BV(d, d2, d6, a); BV(d4, d5, d6, 0.0f); BV(d4, d2, d6, a); BV(d4, d5, d3, 0.0f);
    BV(d4, d2, d3, a); BV(d4, d2, d3, 0.0f);
#undef BV
}

/* renderInvisibleBlocks: the black 3 px pass, then the coloured 1 px pass */
static void struct_invisible(World *w, int x, int y, int z, const int pos[3], const int size[3], double d, double d2,
                             double d3, int outline) {
    glLineWidth(outline ? 3.0f : 1.0f);
    glBegin(GL_LINE_STRIP);
    int x0 = x + pos[0], y0 = y + pos[1], z0 = z + pos[2];
    BState air_s = block_by_id(0)->default_state, void_s = block_by_id(217)->default_state;
    for (int bx = x0; bx <= x0 + size[0] - 1; bx++)
        for (int by = y0; by <= y0 + size[1] - 1; by++)
            for (int bz = z0; bz <= z0 + size[2] - 1; bz++) {
                BState s = world_get_state(w, bx, by, bz);
                int air = s == air_s, vd = s == void_s;
                if (!air && !vd) continue;
                float f = air ? 0.05f : 0.0f;
                double a0 = (double)((float)(bx - x) + 0.45f) + d - (double)f;
                double b0 = (double)((float)(by - y) + 0.45f) + d2 - (double)f;
                double c0 = (double)((float)(bz - z) + 0.45f) + d3 - (double)f;
                double a1 = (double)((float)(bx - x) + 0.55f) + d + (double)f;
                double b1 = (double)((float)(by - y) + 0.55f) + d2 + (double)f;
                double c1 = (double)((float)(bz - z) + 0.55f) + d3 + (double)f;
                if (outline) struct_bb(a0, b0, c0, a1, b1, c1, 0.0f, 0.0f, 0.0f, 1.0f);
                else if (air) struct_bb(a0, b0, c0, a1, b1, c1, 0.5f, 0.5f, 1.0f, 1.0f);
                else struct_bb(a0, b0, c0, a1, b1, c1, 1.0f, 0.25f, 0.25f, 1.0f);
            }
    glEnd();
}

static void render_structure(World *w, int x, int y, int z, const Nbt *t, float fd, float fd2, float fd3) {
    Player *pl = g_viewer;
    if (!pl || (!player_can_use_command_block(&pl->e) && pl->game_type != 3)) return;
    static const char *const MODES[4] = {"SAVE", "LOAD", "CORNER", "DATA"};
    static const char *const ROTS[4] = {"NONE", "CLOCKWISE_90", "CLOCKWISE_180", "COUNTERCLOCKWISE_90"};
    static const char *const MIRRORS[3] = {"NONE", "LEFT_RIGHT", "FRONT_BACK"};
    int mode = nbt_enum(t, "mode", MODES, 4, 3);
    int pos[3] = {clampi((int)nbt_int(t, "posX", 0), -32, 32), clampi((int)nbt_int(t, "posY", 0), -32, 32),
                  clampi((int)nbt_int(t, "posZ", 0), -32, 32)};
    int size[3] = {clampi((int)nbt_int(t, "sizeX", 0), 0, 32), clampi((int)nbt_int(t, "sizeY", 0), 0, 32),
                   clampi((int)nbt_int(t, "sizeZ", 0), 0, 32)};
    if (size[0] < 1 || size[1] < 1 || size[2] < 1) return;
    if (mode != 0 && mode != 1) return;
    int rot = nbt_enum(t, "rotation", ROTS, 4, 0), mirror = nbt_enum(t, "mirror", MIRRORS, 3, 0);
    int show_bb = nbt_int(t, "showboundingbox", 0) != 0, show_air = nbt_int(t, "showair", 0) != 0;
    double d = fd, d2 = fd2, d3 = fd3;
    double d11 = pos[0], d12 = pos[2];
    double d13 = d2 + (double)pos[1] - 0.01, d14 = d13 + (double)size[1] + 0.02;
    double d9, d8, d7, d6, d5, d4;
    switch (mirror) {
    case 1: d9 = (double)size[0] + 0.02; d8 = -((double)size[2] + 0.02); break;
    case 2: d9 = -((double)size[0] + 0.02); d8 = (double)size[2] + 0.02; break;
    default: d9 = (double)size[0] + 0.02; d8 = (double)size[2] + 0.02; break;
    }
    switch (rot) {
    case 1:
        d7 = d + (d8 < 0.0 ? d11 - 0.01 : d11 + 1.0 + 0.01);
        d6 = d3 + (d9 < 0.0 ? d12 + 1.0 + 0.01 : d12 - 0.01);
        d5 = d7 - d8; d4 = d6 + d9;
        break;
    case 2:
        d7 = d + (d9 < 0.0 ? d11 - 0.01 : d11 + 1.0 + 0.01);
        d6 = d3 + (d8 < 0.0 ? d12 - 0.01 : d12 + 1.0 + 0.01);
        d5 = d7 - d9; d4 = d6 - d8;
        break;
    case 3:
        d7 = d + (d8 < 0.0 ? d11 + 1.0 + 0.01 : d11 - 0.01);
        d6 = d3 + (d9 < 0.0 ? d12 - 0.01 : d12 + 1.0 + 0.01);
        d5 = d7 + d8; d4 = d6 - d9;
        break;
    default:
        d7 = d + (d9 < 0.0 ? d11 + 1.0 + 0.01 : d11 - 0.01);
        d6 = d3 + (d8 < 0.0 ? d12 + 1.0 + 0.01 : d12 - 0.01);
        d5 = d7 + d9; d4 = d6 + d8;
        break;
    }
    GLint shade;
    glGetIntegerv(GL_SHADE_MODEL, &shade);
    glShadeModel(GL_FLAT);   /* the block entity pass is flat-shaded: each segment takes its end vertex's colour */
    glDisable(GL_FOG);
    glDisable(GL_LIGHTING);
    glDisable(GL_TEXTURE_2D);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    if (mode == 0 || show_bb) struct_box(d7, d13, d6, d5, d14, d4);
    if (mode == 0 && show_air) {
        struct_invisible(w, x, y, z, pos, size, d, d2, d3, 1);
        struct_invisible(w, x, y, z, pos, size, d, d2, d3, 0);
    }
    glLineWidth(1.0f);
    glShadeModel((GLenum)shade);
    glEnable(GL_LIGHTING);
    glEnable(GL_TEXTURE_2D);
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
    glEnable(GL_FOG);
    glDisable(GL_BLEND);
    glColor4f(1, 1, 1, 1);
}


/* the block entity compound at x/y/z in its chunk's list (NULL when none) */
static const Nbt *tile_find_nbt(World *w, int x, int y, int z) {
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (!c || !c->tile_entities_nbt) return NULL;
    const Nbt *list = c->tile_entities_nbt;
    for (int i = 0; i < list->count; i++) {
        const Nbt *t = list->children[i];
        if (t->type == TAG_COMPOUND && nbt_int(t, "x", 0) == x && nbt_int(t, "y", 0) == y && nbt_int(t, "z", 0) == z) return t;
    }
    return NULL;
}

static TeKind te_kind(const char *id) {
    if (!strncmp(id, "minecraft:", 10)) id += 10;
    static const struct { const char *n; TeKind k; } K[] = {
        {"chest", TE_CHEST}, {"Chest", TE_CHEST}, {"ender_chest", TE_ENDER_CHEST}, {"EnderChest", TE_ENDER_CHEST},
        {"shulker_box", TE_SHULKER}, {"sign", TE_SIGN}, {"Sign", TE_SIGN}, {"banner", TE_BANNER}, {"Banner", TE_BANNER},
        {"skull", TE_SKULL}, {"Skull", TE_SKULL}, {"bed", TE_BED}, {"beacon", TE_BEACON}, {"Beacon", TE_BEACON},
        {"end_portal", TE_END_PORTAL}, {"Airportal", TE_END_PORTAL}, {"end_gateway", TE_END_GATEWAY}, {"EndGateway", TE_END_GATEWAY},
        {"enchanting_table", TE_ENCHANT}, {"EnchantTable", TE_ENCHANT}, {"piston", TE_PISTON}, {"Piston", TE_PISTON},
        {"mob_spawner", TE_SPAWNER}, {"MobSpawner", TE_SPAWNER}, {"structure_block", TE_STRUCTURE}, {"Structure", TE_STRUCTURE},
    };
    for (int i = 0; i < (int)(sizeof K / sizeof K[0]); i++) if (!strcmp(K[i].n, id)) return K[i].k;
    return TE_NONE;
}

static int kind_matches_block(TeKind k, int id) {
    switch (k) {
    case TE_CHEST: return id == ID_CHEST || id == ID_TRAPPED_CHEST;
    case TE_ENDER_CHEST: return id == ID_ENDER_CHEST;
    case TE_SHULKER: return id >= 219 && id <= 234;
    case TE_SIGN: return id == ID_STANDING_SIGN || id == ID_WALL_SIGN;
    case TE_BANNER: return id == ID_STANDING_BANNER || id == ID_WALL_BANNER;
    case TE_SKULL: return id == ID_SKULL;
    case TE_BED: return id == ID_BED;
    case TE_BEACON: return id == ID_BEACON;
    case TE_END_PORTAL: return id == ID_END_PORTAL;
    case TE_END_GATEWAY: return id == ID_END_GATEWAY;
    case TE_ENCHANT: return id == ID_ENCHANTING_TABLE;
    case TE_PISTON: return id == ID_PISTON_EXTENSION;
    case TE_SPAWNER: return id == 52;
    case TE_STRUCTURE: return id == 255;
    default: return 0;
    }
}

void render_tile_entities(World *w, Player *viewer, float partial, const Frustum *fr) {
    (void)fr;   /* the sections of renderInfos are already the frustum's */
    if (!w || !viewer) return;
    g_w = w;
    g_viewer = viewer;

    g_frame++;
    Entity *e = rw_view_entity(viewer);   /* TileEntityRendererDispatcher.entity: the render view entity */
    g_cam_x = e->lastTickPosX + (e->posX - e->lastTickPosX) * partial;
    g_cam_y = e->lastTickPosY + (e->posY - e->lastTickPosY) * partial;
    g_cam_z = e->lastTickPosZ + (e->posZ - e->lastTickPosZ) * partial;
    tick_states(w);

    g_rm.world = w;
    g_rm.viewer = viewer;
    g_rm.partial = partial;
    g_rm.overlay_active = 0;
    GLboolean was_lit = glIsEnabled(GL_LIGHTING);
    rm_lightmap_begin();   /* still inside renderEntities' enableLightmap */
    glEnable(GL_TEXTURE_2D);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.1f);
    glEnable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glEnable(GL_NORMALIZE);

    int rd = g_options.render_distance > 0 ? g_options.render_distance : 8;
    if (rd > 32) rd = 32;   /* a mod's render distance past 32: the chunk renderer's renderInfos stop at 32 */
    int pcx = floor_i(g_cam_x) >> 4, pcz = floor_i(g_cam_z) >> 4;
    /* Only a section the renderer has a column for can pass chunks_section_rendered below, so where the chunk
     * renderer's drop pass has just looked every column's chunk up, its answer is taken instead of a hash look-up
     * per chunk of the window (no column there: nothing of it can be drawn). SC_CHUNKUPD=0 asks the world. */
    for (int cx = pcx - rd; cx <= pcx + rd; cx++)
        for (int cz = pcz - rd; cz <= pcz + rd; cz++) {
            int known;
            Chunk *c = chunks_column_chunk(w, cx, cz, &known);
            if (!known) c = world_get_chunk_if_loaded(w, cx, cz);
            if (!c || !c->tile_entities_nbt) continue;
            Nbt *list = c->tile_entities_nbt;
            for (int i = 0; i < list->count; i++) {
                const Nbt *t = list->children[i];
                if (t->type != TAG_COMPOUND) continue;
                /* The distance test first, because it rejects most of them and costs three tag lookups, where
                 * te_kind costs a tag lookup and then up to twenty-six string comparisons. 65536 is the loosest
                 * of the two ranges below (the global renderers'), so nothing that would have been drawn is
                 * rejected here; the exact per-kind range is still applied once the kind is known. */
                int x = (int)nbt_int(t, "x", 0), y = (int)nbt_int(t, "y", 0), z = (int)nbt_int(t, "z", 0);
                double dx = (double)x + 0.5 - g_cam_x, dy = (double)y + 0.5 - g_cam_y, dz = (double)z + 0.5 - g_cam_z;
                double d2sq = dx * dx + dy * dy + dz * dz;
                if (d2sq >= 65536.0) continue;
                TeKind k = te_kind(nbt_string(t, "id", ""));
                if (k == TE_NONE) continue;
                /* getMaxRenderDistanceSquared: 65536 for beacons and end gateways, 4096 for the rest */
                if (d2sq >= (k == TE_BEACON || k == TE_END_GATEWAY ? 65536.0 : ultra_tile_distance_sq(4096.0))) continue;
                /* (UltraFPS "Block Entities" shortens the 4096; ultra_tile_distance_sq is 4096 when it is off) */
                /* isGlobalRenderer (beacons, structure blocks): RenderGlobal.setTileEntities, drawn wherever their
                 * section was compiled; the others come from the compiled sections of renderInfos */
                int global = k == TE_BEACON || k == TE_STRUCTURE;
                if (!chunks_section_rendered(cx, y >> 4, cz, !global, 1)) continue;
                float d = (float)((double)x - g_cam_x), d2 = (float)((double)y - g_cam_y), d3 = (float)((double)z - g_cam_z);
                BState s = world_get_state(w, x, y, z);
                if (!kind_matches_block(k, BS_ID(s))) continue;

                /* dispatcher: standard item lighting, lightmap at the tile position, colour white */
                rm_lighting(1);
                rm_set_light_packed(world_get_combined_light(w, x, y, z, 0));
                rm_color(1.0f, 1.0f, 1.0f, 1.0f);
                switch (k) {
                case TE_CHEST: ts_get(x, y, z); render_chest(w, x, y, z, s, d, d2, d3, partial); break;
                case TE_ENDER_CHEST: ts_get(x, y, z); render_ender_chest(w, x, y, z, s, d, d2, d3, partial); break;
                case TE_SHULKER: ts_get(x, y, z); render_shulker_box(w, x, y, z, s, d, d2, d3, partial); break;
                case TE_SIGN: render_sign(w, t, s, d, d2, d3); break;
                case TE_BANNER: render_banner(w, x, y, z, t, s, d, d2, d3, partial); break;
                case TE_SKULL:
                    if (nbt_int(t, "SkullType", 0) == 5) ts_get(x, y, z);
                    render_skull(w, x, y, z, t, s, d, d2, d3, partial);
                    break;
                case TE_BED: render_bed(w, t, s, d, d2, d3); break;
                case TE_BEACON: render_beacon(w, x, y, z, d, d2, d3, partial); break;
                case TE_END_PORTAL: end_portal_draw(w, x, y, z, 0, d, d2, d3); break;
                case TE_END_GATEWAY: render_end_gateway(w, x, y, z, t, d, d2, d3, partial); break;
                case TE_ENCHANT: render_enchanting_table(x, y, z, d, d2, d3, partial); break;
                case TE_PISTON: render_piston(w, x, y, z, t, d, d2, d3, partial); break;
                case TE_SPAWNER: render_spawner(w, x, y, z, t, d, d2, d3, partial); break;
                case TE_STRUCTURE: render_structure(w, x, y, z, t, d, d2, d3); break;
                default: break;
                }
                glEnable(GL_CULL_FACE);
                glDepthMask(GL_TRUE);
                glAlphaFunc(GL_GREATER, 0.1f);
            }
        }

    /* RenderGlobal.renderEntities, after the block entities: those with hasCustomBreakingProgress are drawn again with
     * their breaking stage, blended DST_COLOR / SRC_COLOR with polygon offset -3 (preRenderDamagedBlocks); a chest's
     * stage goes to the chest that draws the double chest */
    int dmg[64][4];
    int nd = render_damaged_list(dmg, 64);
    if (nd > 0) {
        glEnable(GL_BLEND);
        glBlendFunc(GL_DST_COLOR, GL_SRC_COLOR);
        glEnable(GL_POLYGON_OFFSET_FILL);
        glPolygonOffset(-3.0f, -3.0f);
        glEnable(GL_ALPHA_TEST);
        glAlphaFunc(GL_GREATER, 0.1f);
        for (int i = 0; i < nd; i++) {
            int x = dmg[i][0], y = dmg[i][1], z = dmg[i][2];
            BState s = world_get_state(w, x, y, z);
            int id = BS_ID(s);
            int custom = id == ID_CHEST || id == ID_TRAPPED_CHEST || id == ID_ENDER_CHEST || id == ID_STANDING_SIGN ||
                         id == ID_WALL_SIGN || id == ID_SKULL || id == ID_BED || (id >= 219 && id <= 234);
            if (!custom) continue;
            if (id == ID_CHEST || id == ID_TRAPPED_CHEST) {   /* adjacentChestXNeg, then adjacentChestZNeg */
                if (BS_ID(world_get_state(w, x - 1, y, z)) == id) x--;
                else if (BS_ID(world_get_state(w, x, y, z - 1)) == id) z--;
                s = world_get_state(w, x, y, z);
            }
            const Nbt *t = tile_find_nbt(w, x, y, z);
            if (!t) continue;
            double dx = (double)x + 0.5 - g_cam_x, dy = (double)y + 0.5 - g_cam_y, dz = (double)z + 0.5 - g_cam_z;
            if (dx * dx + dy * dy + dz * dz >= ultra_tile_distance_sq(4096.0)) continue;   /* UltraFPS: as above */
            float d = (float)((double)x - g_cam_x), d2 = (float)((double)y - g_cam_y), d3 = (float)((double)z - g_cam_z);
            rm_lighting(1);
            rm_set_light_packed(world_get_combined_light(w, x, y, z, 0));
            rm_color(1.0f, 1.0f, 1.0f, 1.0f);
            g_destroy = dmg[i][3];
            switch (te_kind(nbt_string(t, "id", ""))) {
            case TE_CHEST: render_chest(w, x, y, z, s, d, d2, d3, partial); break;
            case TE_ENDER_CHEST: render_ender_chest(w, x, y, z, s, d, d2, d3, partial); break;
            case TE_SHULKER: render_shulker_box(w, x, y, z, s, d, d2, d3, partial); break;
            case TE_SIGN: render_sign(w, t, s, d, d2, d3); break;
            case TE_SKULL: render_skull(w, x, y, z, t, s, d, d2, d3, partial); break;
            case TE_BED: render_bed(w, t, s, d, d2, d3); break;
            default: break;
            }
            g_destroy = -1;
            glEnable(GL_BLEND);
            glBlendFunc(GL_DST_COLOR, GL_SRC_COLOR);
        }
        glPolygonOffset(0.0f, 0.0f);
        glDisable(GL_POLYGON_OFFSET_FILL);
        glDepthMask(GL_TRUE);
    }

    rm_lighting(was_lit);
    rm_lightmap_end();
    glDisable(GL_BLEND);
    glColor4f(1, 1, 1, 1);
    glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
}

/* ------------------------------------------------------------------ TileEntityItemStackRenderer.renderByItem */
/* a mod's item whose model is builtin/entity: its own TileEntityItemStackRenderer draws it (the Forge layer records
 * it and replays it here); 0 when the item is no mod's */
int (*g_mods_item_builtin_hook)(const ItemStack *st, int transform_slot);

void render_item_stack_builtin(const ItemStack *st, int transform_slot) {
    (void)transform_slot;
    if (stack_empty(st)) return;
    if (g_mods_item_builtin_hook && g_mods_item_builtin_hook(st, transform_slot)) return;
    glEnable(GL_NORMALIZE);
    const Nbt *bet = st->tag ? nbt_get(st->tag, "BlockEntityTag") : NULL;
    if (bet && bet->type != TAG_COMPOUND) bet = NULL;
    int id = st->id;
    if (id == 425) {
        /* banner.setItemValues(stack, false): base = ItemBanner.getBaseColor (damage & 15) */
        const Nbt *pat = bet ? nbt_get(bet, "Patterns") : NULL;
        banner_draw(1, 0, 0, 0, 0, 0, 0.0f, 0.0f, 0.0f, 0.0f, st->damage & 15, pat);
    } else if (id == 355) {
        bind_bed(st->damage);
        glPushMatrix();
        bed_piece(1, 0.0f, 0.0f, 0.0f, 0);
        bed_piece(0, 0.0f, 0.0f, -1.0f, 0);
        glPopMatrix();
    } else if (id == 442) {
        ModelShield *m = (ModelShield *)model_get("ModelShield");
        if (!m) return;
        if (bet) {
            /* TileEntityBanner.getColor(stack): BlockEntityTag.Base, default BLACK (dye damage 0) */
            int base = nbt_get(bet, "Base") ? (int)nbt_int(bet, "Base", 0) : 0;
            glBindTexture(GL_TEXTURE_2D, banner_texture(1, base, nbt_get(bet, "Patterns")));
        } else {
            rm_bind("textures/entity/shield_base_nopattern.png");
        }
        glPushMatrix();
        glScalef(1.0f, -1.0f, -1.0f);
        mdl_shield_render(m);
        glPopMatrix();
    } else if (id == 397) {
        const Nbt *owner = st->tag ? nbt_get(st->tag, "SkullOwner") : NULL;
        glPushMatrix();
        glDisable(GL_CULL_FACE);
        render_tile_skull(0.0f, 0.0f, 0.0f, FACE_UP, 180.0f, st->damage, owner, 0.0f);
        glEnable(GL_CULL_FACE);
        glPopMatrix();
    } else if (id == 130) {
        chest_draw(0, 0, 0, 0, "textures/entity/chest/ender.png", 0.0f, 0.0f, 0.0f, 0.0f, 1.0f);
    } else if (id == 146) {
        chest_draw(0, 0, 0, 0, "textures/entity/chest/trapped.png", 0.0f, 0.0f, 0.0f, 0.0f, 1.0f);
    } else if (id >= 219 && id <= 234) {
        shulker_draw(id - 219, FACE_UP, 0.0f, 0.0f, 0.0f, 0.0f);
    } else {
        chest_draw(0, 0, 0, 0, "textures/entity/chest/normal.png", 0.0f, 0.0f, 0.0f, 0.0f, 1.0f);
    }
}
