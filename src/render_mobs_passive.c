/* render_mobs_passive.c - renderers for passive / neutral mobs: RenderPig (+LayerSaddle), RenderCow, RenderMooshroom
 * (+LayerMooshroomMushroom), RenderSheep (+LayerSheepWool), RenderChicken, RenderWolf (+LayerWolfCollar), RenderOcelot,
 * RenderRabbit, RenderHorse / RenderAbstractHorse, RenderLlama (+LayerLlamaDecor), RenderParrot, RenderBat,
 * RenderSquid, RenderPolarBear, RenderVillager (+LayerCustomHead), RenderIronGolem (+LayerIronGolemFlower),
 * RenderSnowMan (+LayerSnowmanHead). Ports of the 1.12.2 classes. */
#include "render_mobs.h"
#include "model_entity_passive.h"
#include "model.h"
#include "block.h"
#include "item.h"
#include "mathx.h"
#include "assets.h"   /* assets_generation */
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define PI_F ((float)M_PI)

static void reg(const char *type, LivingRenderer *r) {
    EntityRenderDef d = {0};
    d.type = type;
    d.living = r;
    render_register(&d);
}

static const char *custom_name(Entity *e) {
    const char *n = ent_string(e, "custom_name");
    return n && *n ? n : NULL;
}

/* EnumDyeColor.colorValue by metadata */
static const int DYE_RGB[16] = {0xF9FFFE, 16351261, 13061821, 3847130, 16701501, 8439583, 15961002, 4673362,
                                0x9D9D97, 1481884, 8991416, 3949738, 8606770, 6192150, 11546150, 0x1D1D21};

static void dye_components(int meta, float out[3]) {
    int c = DYE_RGB[(meta % 16 + 16) % 16];
    out[0] = (float)(c >> 16 & 255) / 255.0f;
    out[1] = (float)(c >> 8 & 255) / 255.0f;
    out[2] = (float)(c & 255) / 255.0f;
}

/* EntitySheep.getDyeRgb */
static void sheep_dye_rgb(int meta, float out[3]) {
    meta = (meta % 16 + 16) % 16;
    if (meta == 0) { out[0] = out[1] = out[2] = 0.9019608f; return; }
    dye_components(meta, out);
    out[0] *= 0.75f; out[1] *= 0.75f; out[2] *= 0.75f;
}

/* BlockRendererDispatcher.renderBlockBrightness(state, 1.0f) at the current matrix (block space 0..1) */
static void render_block_brightness(Entity *e, BState state) {
    glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
    GLboolean lit = glIsEnabled(GL_LIGHTING);
    glDisable(GL_LIGHTING);
    glPushMatrix();
    glRotatef(90.0f, 0.0f, 1.0f, 0.0f);   /* BlockModelRenderer.renderModelBrightness */
    blockrender_model_immediate(state, NULL, 0, 0, 0, rm_entity_light(e), NULL, 1.0f);
    glPopMatrix();
    if (lit) glEnable(GL_LIGHTING);
    rm_color(1, 1, 1, 1);
}

static BState block_default(const char *name) { return block_by_name(name)->default_state; }

/* ================================================================== RenderPig + LayerSaddle */
static void layer_saddle(LivingRenderer *r, Entity *e, float f, float f2, float f3, float f4, float f5, float f6, float f7, void *data) {
    (void)f3;
    Model *saddle = data;
    if (!ent_int(e, "pig.saddled", 0)) return;
    rm_bind("textures/entity/pig/pig_saddle.png");
    model_copy_attributes(saddle, r->model);
    rm_model_render(saddle, e, f, f2, f4, f5, f6, f7);
}

/* ================================================================== RenderMooshroom + LayerMooshroomMushroom */
static void layer_mooshroom_mushroom(LivingRenderer *r, Entity *e, float f, float f2, float f3, float f4, float f5, float f6, float f7, void *data) {
    (void)data; (void)f; (void)f2; (void)f3; (void)f4; (void)f5; (void)f6; (void)f7;
    if (ent_is_child(e) || e->invisible) return;
    BState mush = block_default("red_mushroom");
    glEnable(GL_CULL_FACE);
    glCullFace(GL_FRONT);
    glPushMatrix();
    glScalef(1.0f, -1.0f, 1.0f);
    glTranslatef(0.2f, 0.35f, 0.5f);
    glRotatef(42.0f, 0.0f, 1.0f, 0.0f);
    glPushMatrix();
    glTranslatef(-0.5f, -0.5f, 0.5f);
    render_block_brightness(e, mush);
    glPopMatrix();
    glPushMatrix();
    glTranslatef(0.1f, 0.0f, -0.6f);
    glRotatef(42.0f, 0.0f, 1.0f, 0.0f);
    glTranslatef(-0.5f, -0.5f, 0.5f);
    render_block_brightness(e, mush);
    glPopMatrix();
    glPopMatrix();
    glPushMatrix();
    mp_post_render(((ModelQuadruped *)r->model)->head, 0.0625f);
    glScalef(1.0f, -1.0f, 1.0f);
    glTranslatef(0.0f, 0.7f, -0.2f);
    glRotatef(12.0f, 0.0f, 1.0f, 0.0f);
    glTranslatef(-0.5f, -0.5f, 0.5f);
    render_block_brightness(e, mush);
    glPopMatrix();
    glCullFace(GL_BACK);
    glDisable(GL_CULL_FACE);
}

/* ================================================================== RenderSheep + LayerSheepWool */
static void layer_sheep_wool(LivingRenderer *r, Entity *e, float f, float f2, float f3, float f4, float f5, float f6, float f7, void *data) {
    Model *wool = data;
    if (ent_int(e, "sheep.sheared", 0) || e->invisible) return;
    rm_bind("textures/entity/sheep/sheep_fur.png");
    const char *name = custom_name(e);
    if (name && !strcmp(name, "jeb_")) {
        int n2 = e->ticksExisted / 25 + e->id;
        int n4 = n2 % 16, n5 = (n2 + 1) % 16;
        if (n4 < 0) n4 += 16;
        if (n5 < 0) n5 += 16;
        float f8 = ((float)(e->ticksExisted % 25) + f3) / 25.0f;
        float a[3], b[3];
        sheep_dye_rgb(n4, a);
        sheep_dye_rgb(n5, b);
        rm_color(a[0] * (1.0f - f8) + b[0] * f8, a[1] * (1.0f - f8) + b[1] * f8, a[2] * (1.0f - f8) + b[2] * f8, 1.0f);
    } else {
        float c[3];
        sheep_dye_rgb(ent_int(e, "sheep.color", 0), c);
        rm_color(c[0], c[1], c[2], 1.0f);
    }
    model_copy_attributes(wool, r->model);
    model_living_anims(wool, e, f, f2, f3);
    rm_model_render(wool, e, f, f2, f4, f5, f6, f7);
}

/* ================================================================== RenderChicken */
static float chicken_rotation_float(LivingRenderer *r, Entity *e, float p) {
    (void)r;
    float wr = ent_float(e, "chicken.wing_rotation", 0.0f), owr = ent_float(e, "chicken.prev_wing_rotation", wr);
    float dp = ent_float(e, "chicken.dest_pos", 0.0f), odp = ent_float(e, "chicken.prev_dest_pos", dp);
    float f2 = owr + (wr - owr) * p;
    float f3 = odp + (dp - odp) * p;
    return (mh_sin(f2) + 1.0f) * f3;
}

/* ================================================================== RenderWolf + LayerWolfCollar */
static int wolf_tamed(Entity *e) { return ent_int(e, "wolf.tamed", ent_int(e, "tamed", 0)); }

static const char *wolf_texture(LivingRenderer *r, Entity *e) {
    (void)r;
    if (wolf_tamed(e)) return "textures/entity/wolf/wolf_tame.png";
    if (ent_int(e, "wolf.angry", 0)) return "textures/entity/wolf/wolf_angry.png";
    return "textures/entity/wolf/wolf.png";
}

static float wolf_rotation_float(LivingRenderer *r, Entity *e, float p) {
    (void)r; (void)p;
    float def;
    if (ent_int(e, "wolf.angry", 0)) def = 1.5393804f;
    else if (wolf_tamed(e)) def = (0.55f - (ent_float(e, "max_health", 20.0f) - ent_float(e, "health", 20.0f)) * 0.02f) * PI_F;
    else def = 0.62831855f;
    return ent_float(e, "wolf.tail_rotation", def);
}

static void wolf_render_model(LivingRenderer *r, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    if (ent_int(e, "wolf.wet", 0)) {
        /* RenderWolf.doRender: GlStateManager.color(brightness * getShadingWhileWet) */
        float s = ent_float(e, "wolf.shake", 0.0f), ps = ent_float(e, "wolf.prev_shake", s);
        float shade = 0.75f + (ps + (s - ps) * g_rm.partial) / 2.0f * 0.25f;
        float f7 = rm_entity_brightness(e) * shade;
        rm_color(f7, f7, f7, 1.0f);
    }
    rl_render_model_default(r, e, f, f2, f3, f4, f5, f6);
}

static void layer_wolf_collar(LivingRenderer *r, Entity *e, float f, float f2, float f3, float f4, float f5, float f6, float f7, void *data) {
    (void)f3; (void)data;
    if (!wolf_tamed(e) || e->invisible) return;
    rm_bind("textures/entity/wolf/wolf_collar.png");
    float c[3];
    dye_components(ent_int(e, "wolf.collar", 14), c);
    rm_color(c[0], c[1], c[2], 1.0f);
    rm_model_render(r->model, e, f, f2, f4, f5, f6, f7);
}

/* ================================================================== RenderOcelot */
static const char *ocelot_texture(LivingRenderer *r, Entity *e) {
    (void)r;
    switch (ent_int(e, "cat.type", 0)) {
    case 1: return "textures/entity/cat/black.png";
    case 2: return "textures/entity/cat/red.png";
    case 3: return "textures/entity/cat/siamese.png";
    default: return "textures/entity/cat/ocelot.png";
    }
}

static void ocelot_pre_render(LivingRenderer *r, Entity *e, float p) {
    (void)r; (void)p;
    if (ent_int(e, "tamed", ent_int(e, "cat.type", 0) != 0)) glScalef(0.8f, 0.8f, 0.8f);
}

/* ================================================================== RenderRabbit */
static const char *rabbit_texture(LivingRenderer *r, Entity *e) {
    (void)r;
    const char *name = custom_name(e);
    if (name && !strcmp(name, "Toast")) return "textures/entity/rabbit/toast.png";
    switch (ent_int(e, "rabbit.type", 0)) {
    case 1: return "textures/entity/rabbit/white.png";
    case 2: return "textures/entity/rabbit/black.png";
    case 3: return "textures/entity/rabbit/white_splotched.png";
    case 4: return "textures/entity/rabbit/gold.png";
    case 5: return "textures/entity/rabbit/salt.png";
    case 99: return "textures/entity/rabbit/caerbannog.png";
    default: return "textures/entity/rabbit/brown.png";
    }
}

/* ================================================================== RenderHorse / RenderAbstractHorse */
static const char *const HORSE_TEXTURES[7] = {"textures/entity/horse/horse_white.png", "textures/entity/horse/horse_creamy.png",
    "textures/entity/horse/horse_chestnut.png", "textures/entity/horse/horse_brown.png", "textures/entity/horse/horse_black.png",
    "textures/entity/horse/horse_gray.png", "textures/entity/horse/horse_darkbrown.png"};
static const char *const HORSE_TEXTURES_ABBR[7] = {"hwh", "hcr", "hch", "hbr", "hbl", "hgr", "hdb"};
static const char *const HORSE_MARKING_TEXTURES[5] = {NULL, "textures/entity/horse/horse_markings_white.png",
    "textures/entity/horse/horse_markings_whitefield.png", "textures/entity/horse/horse_markings_whitedots.png",
    "textures/entity/horse/horse_markings_blackdots.png"};
static const char *const HORSE_MARKING_TEXTURES_ABBR[5] = {"", "wo_", "wmo", "wdo", "bdo"};
static const char *const HORSE_ARMOR_TEXTURES[4] = {NULL, "textures/entity/horse/armor/horse_armor_iron.png",
    "textures/entity/horse/armor/horse_armor_gold.png", "textures/entity/horse/armor/horse_armor_diamond.png"};
static const char *const HORSE_ARMOR_HASH[4] = {"", "meo", "goo", "dio"};

typedef struct { char key[32]; GLuint id; } LayeredTex;
static LayeredTex g_layered[7 * 5 * 4];
static int g_layered_count;

/* LayeredTexture: draw each existing layer over a transparent image (Graphics.drawImage = SRC_OVER) */
static GLuint layered_texture(const char *key, const char *const *layers, int n) {
    static int cache_gen = -1;
    if (cache_gen != assets_generation()) {   /* [gui] resource packs changed: rebuild the layered textures */
        for (int i = 0; i < g_layered_count; i++) if (g_layered[i].id) glDeleteTextures(1, &g_layered[i].id);
        g_layered_count = 0;
        cache_gen = assets_generation();
    }
    for (int i = 0; i < g_layered_count; i++) if (!strcmp(g_layered[i].key, key)) return g_layered[i].id;
    uint8_t *img = NULL;
    int W = 0, H = 0;
    for (int l = 0; l < n; l++) {
        if (!layers[l]) continue;
        int w, h;
        uint8_t *px = tex_pixels(layers[l], &w, &h);
        if (!px) continue;
        if (!img) { W = w; H = h; img = xcalloc((size_t)W * (size_t)H, 4); }
        for (int y = 0; y < H && y < h; y++)
            for (int x = 0; x < W && x < w; x++) {
                uint8_t *s = px + ((size_t)y * (size_t)w + (size_t)x) * 4, *d = img + ((size_t)y * (size_t)W + (size_t)x) * 4;
                float sa = (float)s[3] / 255.0f, da = (float)d[3] / 255.0f;
                float oa = sa + da * (1.0f - sa);
                if (oa <= 0.0f) { d[0] = d[1] = d[2] = d[3] = 0; continue; }
                for (int c = 0; c < 3; c++)
                    d[c] = (uint8_t)clampi((int)(((float)s[c] * sa + (float)d[c] * da * (1.0f - sa)) / oa + 0.5f), 0, 255);
                d[3] = (uint8_t)clampi((int)(oa * 255.0f + 0.5f), 0, 255);
            }
        free(px);
    }
    GLuint id = 0;
    if (img) {
        Texture t = tex_create(img, W, H, 0, 0);
        id = t.id;
        free(img);
    }
    if (g_layered_count < (int)(sizeof g_layered / sizeof g_layered[0])) {
        snprintf(g_layered[g_layered_count].key, sizeof g_layered[0].key, "%s", key);
        g_layered[g_layered_count].id = id;
        g_layered_count++;
    }
    return id;
}

static void horse_render_model(LivingRenderer *r, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    if (e->invisible) return;
    int v = ent_int(e, "horse.variant", 0);
    int n2 = (v & 0xFF) % 7, n3 = ((v & 0xFF00) >> 8) % 5;
    int armor = ent_int(e, "horse.armor", 0);
    if (armor < 0 || armor > 3) armor = 0;
    char key[32];
    snprintf(key, sizeof key, "horse/%s%s%s", HORSE_TEXTURES_ABBR[n2], HORSE_MARKING_TEXTURES_ABBR[n3], HORSE_ARMOR_HASH[armor]);
    const char *layers[3] = {HORSE_TEXTURES[n2], HORSE_MARKING_TEXTURES[n3], HORSE_ARMOR_TEXTURES[armor]};
    GLuint id = layered_texture(key, layers, 3);
    if (id) glBindTexture(GL_TEXTURE_2D, id);
    else rm_bind(HORSE_TEXTURES[n2]);
    rm_model_render(r->model, e, f, f2, f3, f4, f5, f6);
}

static void abstract_horse_pre_render(LivingRenderer *r, Entity *e, float p) {
    (void)e; (void)p;
    float s = *(float *)r->data;
    glScalef(s, s, s);
}

static LivingRenderer *abstract_horse_renderer(const char *tex, float scale) {
    LivingRenderer *r = rl_new(mdl_horse_new(), 0.75f, tex);
    float *s = xmalloc(sizeof *s);
    *s = scale;
    r->data = s;
    r->pre_render = abstract_horse_pre_render;
    return r;
}

/* ================================================================== RenderLlama + LayerLlamaDecor */
static const char *llama_texture(LivingRenderer *r, Entity *e) {
    (void)r;
    static const char *const T[4] = {"textures/entity/llama/llama_creamy.png", "textures/entity/llama/llama_white.png",
                                     "textures/entity/llama/llama_brown.png", "textures/entity/llama/llama_gray.png"};
    int v = ent_int(e, "llama.variant", 0);
    return T[v >= 0 && v < 4 ? v : 0];
}

static void layer_llama_decor(LivingRenderer *r, Entity *e, float f, float f2, float f3, float f4, float f5, float f6, float f7, void *data) {
    (void)f3;
    static const char *const DECOR[16] = {"white", "orange", "magenta", "light_blue", "yellow", "lime", "pink", "gray",
                                          "silver", "cyan", "purple", "blue", "brown", "green", "red", "black"};
    Model *m = data;
    int c = ent_int(e, "llama.carpet", -1);
    if (c < 0 || c > 15) return;
    char path[80];
    snprintf(path, sizeof path, "textures/entity/llama/decor/decor_%s.png", DECOR[c]);
    rm_bind(path);
    model_copy_attributes(m, r->model);
    rm_model_render(m, e, f, f2, f4, f5, f6, f7);
}

/* ================================================================== RenderParrot */
static const char *parrot_texture(LivingRenderer *r, Entity *e) {
    (void)r;
    static const char *const T[5] = {"textures/entity/parrot/parrot_red_blue.png", "textures/entity/parrot/parrot_blue.png",
                                     "textures/entity/parrot/parrot_green.png", "textures/entity/parrot/parrot_yellow_blue.png",
                                     "textures/entity/parrot/parrot_grey.png"};
    int v = ent_int(e, "parrot.variant", 0);
    return T[v >= 0 && v < 5 ? v : 0];
}

static float parrot_rotation_float(LivingRenderer *r, Entity *e, float p) {
    (void)r;
    float fl = ent_float(e, "parrot.flap", 0.0f), ofl = ent_float(e, "parrot.prev_flap", fl);
    float sp = ent_float(e, "parrot.flap_speed", 0.0f), osp = ent_float(e, "parrot.prev_flap_speed", sp);
    float f2 = ofl + (fl - ofl) * p;
    float f3 = osp + (sp - osp) * p;
    return (mh_sin(f2) + 1.0f) * f3;
}

/* ================================================================== RenderBat */
static void bat_pre_render(LivingRenderer *r, Entity *e, float p) {
    (void)r; (void)e; (void)p;
    glScalef(0.35f, 0.35f, 0.35f);
}

static void bat_apply_rotations(LivingRenderer *r, Entity *e, float f, float f2, float f3) {
    if (ent_int(e, "bat.hanging", 0)) glTranslatef(0.0f, -0.1f, 0.0f);
    else glTranslatef(0.0f, mh_cos(f * 0.3f) * 0.1f, 0.0f);
    rl_apply_rotations_default(r, e, f, f2, f3);
}

/* ================================================================== RenderSquid */
static void squid_apply_rotations(LivingRenderer *r, Entity *e, float f, float f2, float f3) {
    (void)r; (void)f;
    float pitch = ent_float(e, "squid.pitch", 0.0f), ppitch = ent_float(e, "squid.prev_pitch", pitch);
    float yaw = ent_float(e, "squid.yaw", 0.0f), pyaw = ent_float(e, "squid.prev_yaw", yaw);
    float f4 = ppitch + (pitch - ppitch) * f3;
    float f5 = pyaw + (yaw - pyaw) * f3;
    glTranslatef(0.0f, 0.5f, 0.0f);
    glRotatef(180.0f - f2, 0.0f, 1.0f, 0.0f);
    glRotatef(f4, 1.0f, 0.0f, 0.0f);
    glRotatef(f5, 0.0f, 1.0f, 0.0f);
    glTranslatef(0.0f, -1.2f, 0.0f);
}

static float squid_rotation_float(LivingRenderer *r, Entity *e, float p) {
    (void)r;
    float t = ent_float(e, "squid.tentacle", 0.0f), pt = ent_float(e, "squid.prev_tentacle", t);
    return pt + (t - pt) * p;
}

/* ================================================================== RenderPolarBear */
static void polar_bear_pre_render(LivingRenderer *r, Entity *e, float p) {
    (void)r; (void)e; (void)p;
    glScalef(1.2f, 1.2f, 1.2f);
}

/* ================================================================== RenderVillager */
static const char *villager_texture(LivingRenderer *r, Entity *e) {
    (void)r;
    switch (ent_int(e, "villager.profession", 0)) {
    case 0: return "textures/entity/villager/farmer.png";
    case 1: return "textures/entity/villager/librarian.png";
    case 2: return "textures/entity/villager/priest.png";
    case 3: return "textures/entity/villager/smith.png";
    case 4: return "textures/entity/villager/butcher.png";
    default: {
        /* a Forge mod's profession: the skin its VillagerProfession names */
        const char *s = g_villager_mod_hooks && g_villager_mod_hooks->skin ? g_villager_mod_hooks->skin(ent_int(e, "villager.profession", 0)) : NULL;
        return s ? s : "textures/entity/villager/villager.png";
    }
    }
}

static void villager_pre_render(LivingRenderer *r, Entity *e, float p) {
    (void)p;
    float f2 = 0.9375f;
    if (ent_int(e, "age", 0) < 0 || ent_is_child(e)) {
        f2 = (float)((double)f2 * 0.5);
        r->shadow_size = 0.25f;
    } else {
        r->shadow_size = 0.5f;
    }
    glScalef(f2, f2, f2);
}

/* ================================================================== RenderIronGolem + LayerIronGolemFlower */
static void iron_golem_apply_rotations(LivingRenderer *r, Entity *e, float f, float f2, float f3) {
    rl_apply_rotations_default(r, e, f, f2, f3);
    if ((double)e->limbSwingAmount < 0.01) return;
    float f5 = e->limbSwing - e->limbSwingAmount * (1.0f - f3) + 6.0f;
    float f6 = (fabsf(fmodf(f5, 13.0f) - 6.5f) - 3.25f) / 3.25f;
    glRotatef(6.5f * f6, 0.0f, 0.0f, 1.0f);
}

static void layer_iron_golem_flower(LivingRenderer *r, Entity *e, float f, float f2, float f3, float f4, float f5, float f6, float f7, void *data) {
    (void)f; (void)f2; (void)f3; (void)f4; (void)f5; (void)f6; (void)f7; (void)data;
    if (ent_int(e, "iron_golem.holding_rose", 0) == 0) return;
    glEnable(GL_NORMALIZE);
    glPushMatrix();
    glRotatef(5.0f + 180.0f * ((ModelIronGolem *)r->model)->right_arm->rx / PI_F, 1.0f, 0.0f, 0.0f);
    glRotatef(90.0f, 1.0f, 0.0f, 0.0f);
    glTranslatef(-0.9375f, -0.625f, -0.9375f);
    glScalef(0.5f, -0.5f, 0.5f);
    rm_set_light_packed(rm_entity_light(e));
    rm_color(1, 1, 1, 1);
    render_block_brightness(e, block_default("red_flower"));
    glPopMatrix();
}

/* ================================================================== RenderSnowMan + LayerSnowmanHead */
static void layer_snowman_head(LivingRenderer *r, Entity *e, float f, float f2, float f3, float f4, float f5, float f6, float f7, void *data) {
    (void)f; (void)f2; (void)f3; (void)f4; (void)f5; (void)f6; (void)f7; (void)data;
    if (e->invisible || !ent_int(e, "snowman.pumpkin", 1)) return;
    glPushMatrix();
    mp_post_render(((ModelSnowMan *)r->model)->head, 0.0625f);
    glTranslatef(0.0f, -0.34375f, 0.0f);
    glRotatef(180.0f, 0.0f, 1.0f, 0.0f);
    glScalef(0.625f, -0.625f, -0.625f);
    ItemStack pumpkin = stack_make(86, 1, 0);
    rm_render_item(e, &pumpkin, XFS_HEAD, 0);
    glPopMatrix();
}

/* ================================================================== registration */
void render_mobs_register_passive(void) {
    LivingRenderer *r;
    /* RenderPig */
    r = rl_new(mdl_pig_new(0.0f), 0.7f, "textures/entity/pig/pig.png");
    rl_add_layer(r, layer_saddle, 0, mdl_pig_new(0.5f));
    reg("minecraft:pig", r);
    /* RenderCow */
    reg("minecraft:cow", rl_new(mdl_cow_new(), 0.7f, "textures/entity/cow/cow.png"));
    /* RenderMooshroom */
    r = rl_new(mdl_cow_new(), 0.7f, "textures/entity/cow/mooshroom.png");
    rl_add_layer(r, layer_mooshroom_mushroom, 1, NULL);
    reg("minecraft:mooshroom", r);
    /* RenderSheep */
    r = rl_new(mdl_sheep2_new(), 0.7f, "textures/entity/sheep/sheep.png");
    rl_add_layer(r, layer_sheep_wool, 1, mdl_sheep1_new());
    reg("minecraft:sheep", r);
    /* RenderChicken */
    r = rl_new(mdl_chicken_new(), 0.3f, "textures/entity/chicken.png");
    r->handle_rotation_float = chicken_rotation_float;
    reg("minecraft:chicken", r);
    /* RenderWolf */
    r = rl_new(mdl_wolf_new(), 0.5f, "textures/entity/wolf/wolf.png");
    r->get_texture = wolf_texture;
    r->handle_rotation_float = wolf_rotation_float;
    r->render_model = wolf_render_model;
    rl_add_layer(r, layer_wolf_collar, 1, NULL);
    reg("minecraft:wolf", r);
    /* RenderOcelot */
    r = rl_new(mdl_ocelot_new(), 0.4f, "textures/entity/cat/ocelot.png");
    r->get_texture = ocelot_texture;
    r->pre_render = ocelot_pre_render;
    reg("minecraft:ocelot", r);
    /* RenderRabbit */
    r = rl_new(mdl_rabbit_new(), 0.3f, "textures/entity/rabbit/brown.png");
    r->get_texture = rabbit_texture;
    reg("minecraft:rabbit", r);
    /* RenderHorse (layered textures) */
    r = rl_new(mdl_horse_new(), 0.75f, "textures/entity/horse/horse_white.png");
    r->render_model = horse_render_model;
    reg("minecraft:horse", r);
    /* RenderAbstractHorse */
    reg("minecraft:skeleton_horse", abstract_horse_renderer("textures/entity/horse/horse_skeleton.png", 1.0f));
    reg("minecraft:zombie_horse", abstract_horse_renderer("textures/entity/horse/horse_zombie.png", 1.0f));
    reg("minecraft:mule", abstract_horse_renderer("textures/entity/horse/mule.png", 0.92f));
    reg("minecraft:donkey", abstract_horse_renderer("textures/entity/horse/donkey.png", 0.87f));
    /* RenderLlama */
    r = rl_new(mdl_llama_new(0.0f), 0.7f, "textures/entity/llama/llama_creamy.png");
    r->get_texture = llama_texture;
    rl_add_layer(r, layer_llama_decor, 0, mdl_llama_new(0.5f));
    reg("minecraft:llama", r);
    /* RenderParrot */
    r = rl_new(mdl_parrot_new(), 0.3f, "textures/entity/parrot/parrot_red_blue.png");
    r->get_texture = parrot_texture;
    r->handle_rotation_float = parrot_rotation_float;
    reg("minecraft:parrot", r);
    /* RenderBat */
    r = rl_new(mdl_bat_new(), 0.25f, "textures/entity/bat.png");
    r->pre_render = bat_pre_render;
    r->apply_rotations = bat_apply_rotations;
    reg("minecraft:bat", r);
    /* RenderSquid */
    r = rl_new(mdl_squid_new(), 0.7f, "textures/entity/squid.png");
    r->apply_rotations = squid_apply_rotations;
    r->handle_rotation_float = squid_rotation_float;
    reg("minecraft:squid", r);
    /* RenderPolarBear */
    r = rl_new(mdl_polar_bear_new(), 0.7f, "textures/entity/bear/polarbear.png");
    r->pre_render = polar_bear_pre_render;
    reg("minecraft:polar_bear", r);
    /* RenderVillager */
    {
        Model *m = mdl_villager_new(0.0f, 0.0f, 64, 64);
        r = rl_new(m, 0.5f, "textures/entity/villager/villager.png");
        r->get_texture = villager_texture;
        r->pre_render = villager_pre_render;
        rl_add_layer(r, layer_custom_head, 0, ((ModelVillager *)m)->head);
        reg("minecraft:villager", r);
    }
    /* RenderIronGolem */
    r = rl_new(mdl_iron_golem_new(0.0f, -7.0f), 0.5f, "textures/entity/iron_golem.png");
    r->apply_rotations = iron_golem_apply_rotations;
    rl_add_layer(r, layer_iron_golem_flower, 0, NULL);
    reg("minecraft:villager_golem", r);
    /* RenderSnowMan */
    r = rl_new(mdl_snowman_new(), 0.5f, "textures/entity/snowman.png");
    rl_add_layer(r, layer_snowman_head, 1, NULL);
    reg("minecraft:snowman", r);
}
