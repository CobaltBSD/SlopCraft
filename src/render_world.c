/* render_world.c - EntityRenderer / RenderGlobal environment rendering: lightmap, fog colour and fog, sky dome,
 * sunrise glow, sun, moon, stars, clouds, block selection box and camera transforms. GL 1.1 only. */
#include "render_world.h"
#include "render.h"
#include "textures.h"
#include "player.h"
#include "options.h"
#include "blocks_internal.h"
#include <stdlib.h>
#include <string.h>

int player_is_hand_active(Player *p);   /* item_use.c */
int player_active_hand(Player *p);

float gen_biome_temperature_at(int id, int x, int y, int z);  /* gen_biome.c */

static GLuint sky_list, sky_list2, star_list;
static float light_brightness[16];
static float fog_r, fog_g, fog_b;
static float fog_color1, fog_color2;       /* EntityRenderer.fogColor1/2 */
static float torch_flicker_x, torch_flicker_dx;
static int cloud_ticks;
static JRandom flicker_rand;
static uint8_t lightmap_rgb[256 * 3];

/* ------------------------------------------------------------------ init */
static void emit_sky_plane(float y, int reverse) {
    glBegin(GL_QUADS);
    for (int i = -384; i <= 384; i += 64)
        for (int j = -384; j <= 384; j += 64) {
            float a = (float)i, b = (float)(i + 64);
            if (reverse) { a = (float)(i + 64); b = (float)i; }
            glVertex3f(a, y, (float)j);
            glVertex3f(b, y, (float)j);
            glVertex3f(b, y, (float)(j + 64));
            glVertex3f(a, y, (float)(j + 64));
        }
    glEnd();
}

static void emit_stars(void) {
    JRandom r;
    jr_seed(&r, 10842LL);
    glBegin(GL_QUADS);
    for (int i = 0; i < 1500; i++) {
        double x = jr_next_float(&r) * 2.0f - 1.0f, y = jr_next_float(&r) * 2.0f - 1.0f, z = jr_next_float(&r) * 2.0f - 1.0f;
        double size = 0.15f + jr_next_float(&r) * 0.1f;
        double len = x * x + y * y + z * z;
        if (!(len < 1.0) || !(len > 0.01)) continue;
        len = 1.0 / sqrt(len);
        x *= len; y *= len; z *= len;
        double px = x * 100.0, py = y * 100.0, pz = z * 100.0;
        double yaw = atan2(x, z), ys = sin(yaw), yc = cos(yaw);
        double pitch = atan2(sqrt(x * x + z * z), y), ps = sin(pitch), pc = cos(pitch);
        double rot = jr_next_double(&r) * M_PI * 2.0, rs = sin(rot), rc = cos(rot);
        for (int j = 0; j < 4; j++) {
            double a = (double)((j & 2) - 1) * size, b = (double)((j + 1 & 2) - 1) * size;
            double c = a * rc - b * rs, d = b * rc + a * rs;
            double e = c * ps + 0.0 * pc, f = 0.0 * ps - c * pc;
            double vx = f * ys - d * yc, vy = e, vz = d * ys + f * yc;
            glVertex3d(px + vx, py + vy, pz + vz);
        }
    }
    glEnd();
}

void rw_init(void) {
    for (int i = 0; i <= 15; i++) {
        float f = 1.0f - (float)i / 15.0f;
        light_brightness[i] = (1.0f - f) / (f * 3.0f + 1.0f);
    }
    jr_seed(&flicker_rand, 1234);
    fog_color1 = fog_color2 = 1.0f;
    star_list = glGenLists(3);
    sky_list = star_list + 1;
    sky_list2 = star_list + 2;
    glNewList(star_list, GL_COMPILE); emit_stars(); glEndList();
    glNewList(sky_list, GL_COMPILE); emit_sky_plane(16.0f, 0); glEndList();
    glNewList(sky_list2, GL_COMPILE); emit_sky_plane(-16.0f, 1); glEndList();
}

void rw_set_nether_brightness(int dimension) {
    if (dimension == -1) {
        for (int i = 0; i <= 15; i++) {
            float f = 1.0f - (float)i / 15.0f;
            light_brightness[i] = (1.0f - f) / (f * 3.0f + 1.0f) * 0.9f + 0.1f;
        }
    } else {
        for (int i = 0; i <= 15; i++) {
            float f = 1.0f - (float)i / 15.0f;
            light_brightness[i] = (1.0f - f) / (f * 3.0f + 1.0f);
        }
    }
}

/* ------------------------------------------------------------------ per tick */
static int lightning_flash;          /* World.lastLightningBolt: 2 while a bolt is visible, counts down per tick */
int  ench_level(const ItemStack *s, int id);                   /* combat.c */
const ItemStack *ent_equipment(const Entity *e, int slot);   /* model_entity.c */
int  ent_int(const Entity *e, const char *key, int def);

/* EntityRenderer.getNightVisionBrightness */
static float night_vision_brightness(const Entity *e, float partial) {
    int n = entity_potion_duration(e, EFF_NIGHT_VISION);
    if (n > 200) return 1.0f;
    return 0.7f + mh_sin(((float)n - partial) * (float)M_PI * 0.2f) * 0.3f;
}

/* EnchantmentHelper.getRespirationModifier: highest Respiration level over all equipment */
static int respiration_level(const Entity *e) {
    int best = 0;
    for (int i = 0; i < 6; i++) {
        int l = ench_level(ent_equipment(e, i), 5);
        if (l > best) best = l;
    }
    return best;
}

/* the night vision rescale shared by updateLightmap and updateFogColor: brighten so the largest channel reaches 1 */
static void apply_night_vision(float *r, float *g, float *b, float f) {
    float k = 1.0f / *r;
    if (k > 1.0f / *g) k = 1.0f / *g;
    if (k > 1.0f / *b) k = 1.0f / *b;
    *r = *r * (1.0f - f) + *r * k * f;
    *g = *g * (1.0f - f) + *g * k * f;
    *b = *b * (1.0f - f) + *b * k * f;
}

static const Material *material_at_eyes(World *w, Entity *e, float partial) {
    Vec3d eye = entity_eye_pos(e, partial);
    int x = floor_i(eye.x), y = floor_i(eye.y), z = floor_i(eye.z);
    BState s = world_get_state(w, x, y, z);
    const Material *m = blk_material(s);
    if (m->liquid) {
        const Block *b = bs_block(s);
        float h = liquid_height_percent(b->cls->meta_from_state(b, s)) - 0.11111111f;
        if (eye.y >= (double)((float)(y + 1) - h)) {
            BState up = world_get_state(w, x, y + 1, z);
            return blk_material(up);
        }
    }
    return m;
}

void rw_tick(World *w, Player *p) {
    /* EntityRenderer.updateRenderer: torch flicker and fog brightness smoothing */
    {   /* sequenced: Java evaluates the four draws left to right */
        double a = jr_next_double(&flicker_rand), b = jr_next_double(&flicker_rand);
        double c = jr_next_double(&flicker_rand), d = jr_next_double(&flicker_rand);
        torch_flicker_dx = (float)((double)torch_flicker_dx + (a - b) * c * d);
    }
    torch_flicker_dx = (float)((double)torch_flicker_dx * 0.9);
    torch_flicker_x += torch_flicker_dx - torch_flicker_x;
    float d = (float)g_options.render_distance / 32.0f;
    /* World.getLightBrightness(new BlockPos(renderViewEntity)): the block at the feet, not the eyes */
    int light = world_get_light(w, floor_i(p->e.posX), floor_i(p->e.posY), floor_i(p->e.posZ), 1);
    float target = light_brightness[clampi(light, 0, 15)];
    fog_color2 = fog_color1;
    fog_color1 += (target * (1.0f - d) + d - fog_color1) * 0.1f;
    cloud_ticks++;
    /* Minecraft.runTick decrements lastLightningBolt; a client EntityLightningBolt with lightningState >= 0 sets 2 */
    if (lightning_flash > 0) lightning_flash--;
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (!e->isDead && entity_is_type(e, "lightning_bolt") && ent_int(e, "lightning.state", -1) >= 0) lightning_flash = 2;
    }
}

/* ------------------------------------------------------------------ lightmap */
const uint8_t *rw_update_lightmap(World *w, Player *p, float partial) {
    float sun = world_get_sun_brightness(w, 1.0f);
    float sky_factor = sun * 0.95f + 0.05f;
    int nv = p && entity_potion_amplifier(&p->e, EFF_NIGHT_VISION) >= 0;
    float nv_f = nv ? night_vision_brightness(&p->e, partial) : 0.0f;
    for (int i = 0; i < 256; i++) {
        float sky = light_brightness[i / 16] * sky_factor;
        if (lightning_flash > 0) sky = light_brightness[i / 16];   /* a bolt lights the sky at full strength */
        float blk = light_brightness[i % 16] * (torch_flicker_x * 0.1f + 1.5f);
        float r = sky * (sun * 0.65f + 0.35f), g = sky * (sun * 0.65f + 0.35f), b = sky;
        float br = blk, bg = blk * ((blk * 0.6f + 0.4f) * 0.6f + 0.4f), bb = blk * (blk * blk * 0.6f + 0.4f);
        r += br; g += bg; b += bb;
        r = r * 0.96f + 0.03f; g = g * 0.96f + 0.03f; b = b * 0.96f + 0.03f;
        if (w->dimension == 1) { r = 0.22f + br * 0.75f; g = 0.28f + bg * 0.75f; b = 0.25f + bb * 0.75f; }
        if (nv) apply_night_vision(&r, &g, &b, nv_f);
        if (r > 1.0f) r = 1.0f;
        if (g > 1.0f) g = 1.0f;
        if (b > 1.0f) b = 1.0f;
        float gamma = g_options.gamma;
        float ir = 1.0f - r, ig = 1.0f - g, ib = 1.0f - b;
        ir = 1.0f - ir * ir * ir * ir; ig = 1.0f - ig * ig * ig * ig; ib = 1.0f - ib * ib * ib * ib;
        r = r * (1.0f - gamma) + ir * gamma;
        g = g * (1.0f - gamma) + ig * gamma;
        b = b * (1.0f - gamma) + ib * gamma;
        r = clampf(r * 0.96f + 0.03f, 0.0f, 1.0f);
        g = clampf(g * 0.96f + 0.03f, 0.0f, 1.0f);
        b = clampf(b * 0.96f + 0.03f, 0.0f, 1.0f);
        lightmap_rgb[i * 3] = (uint8_t)(int)(r * 255.0f);
        lightmap_rgb[i * 3 + 1] = (uint8_t)(int)(g * 255.0f);
        lightmap_rgb[i * 3 + 2] = (uint8_t)(int)(b * 255.0f);
    }
    return lightmap_rgb;
}

uint32_t rw_lightmap_argb(int packed) {
    int sky = clampi(((packed >> 16) & 0xFFFF) / 16, 0, 15), blk = clampi((packed & 0xFFFF) / 16, 0, 15);
    const uint8_t *c = lightmap_rgb + (sky * 16 + blk) * 3;
    return 0xFF000000u | (uint32_t)c[0] << 16 | (uint32_t)c[1] << 8 | c[2];
}

/* ------------------------------------------------------------------ colours */
static int hsv_to_rgb(float hue, float sat, float val) {
    int i = (int)(hue * 6.0f) % 6;
    float f = hue * 6.0f - (float)i;
    float p = val * (1.0f - sat), q = val * (1.0f - f * sat), t = val * (1.0f - (1.0f - f) * sat);
    float r, g, b;
    switch (i) {
    case 0: r = val; g = t; b = p; break;
    case 1: r = q; g = val; b = p; break;
    case 2: r = p; g = val; b = t; break;
    case 3: r = p; g = q; b = val; break;
    case 4: r = t; g = p; b = val; break;
    default: r = val; g = p; b = q; break;
    }
    return clampi((int)(r * 255.0f), 0, 255) << 16 | clampi((int)(g * 255.0f), 0, 255) << 8 | clampi((int)(b * 255.0f), 0, 255);
}

static float rain(World *w, float p) { return w->prev_rain_strength + (w->rain_strength - w->prev_rain_strength) * p; }
static float thunder(World *w, float p) { return (w->prev_thunder_strength + (w->thunder_strength - w->prev_thunder_strength) * p) * rain(w, p); }

Vec3d rw_sky_color(World *w, Entity *e, float partial) {
    float angle = world_get_celestial_angle(w, partial);
    float f = clampf(mh_cos(angle * ((float)M_PI * 2.0f)) * 2.0f + 0.5f, 0.0f, 1.0f);
    int x = floor_i(e->posX), y = floor_i(e->posY), z = floor_i(e->posZ);
    float temp = gen_biome_temperature_at(world_get_biome(w, x, z), x, y, z);
    temp = clampf(temp / 3.0f, -1.0f, 1.0f);
    int c = hsv_to_rgb(0.62222224f - temp * 0.05f, 0.5f + temp * 0.1f, 1.0f);
    float r = (float)(c >> 16 & 255) / 255.0f * f, g = (float)(c >> 8 & 255) / 255.0f * f, b = (float)(c & 255) / 255.0f * f;
    float rs = rain(w, partial);
    if (rs > 0.0f) {
        float grey = (r * 0.3f + g * 0.59f + b * 0.11f) * 0.6f, k = 1.0f - rs * 0.75f;
        r = r * k + grey * (1.0f - k); g = g * k + grey * (1.0f - k); b = b * k + grey * (1.0f - k);
    }
    float ts = thunder(w, partial);
    if (ts > 0.0f) {
        float grey = (r * 0.3f + g * 0.59f + b * 0.11f) * 0.2f, k = 1.0f - ts * 0.75f;
        r = r * k + grey * (1.0f - k); g = g * k + grey * (1.0f - k); b = b * k + grey * (1.0f - k);
    }
    if (lightning_flash > 0) {   /* World.getSkyColor: the flash tints the sky pale blue */
        float f2 = (float)lightning_flash - partial;
        if (f2 > 1.0f) f2 = 1.0f;
        f2 *= 0.45f;
        r = r * (1.0f - f2) + 0.8f * f2;
        g = g * (1.0f - f2) + 0.8f * f2;
        b = b * (1.0f - f2) + 1.0f * f2;
    }
    return v3d(r, g, b);
}

static int sunrise_colors(float angle, float out[4]) {
    float c = mh_cos(angle * ((float)M_PI * 2.0f));
    if (c >= -0.4f && c <= 0.4f) {
        float f = c / 0.4f * 0.5f + 0.5f;
        float a = 1.0f - (1.0f - mh_sin(f * (float)M_PI)) * 0.99f;
        out[0] = f * 0.3f + 0.7f;
        out[1] = f * f * 0.7f + 0.2f;
        out[2] = f * f * 0.0f + 0.2f;
        out[3] = a * a;
        return 1;
    }
    return 0;
}

static Vec3d cloud_colour(World *w, float partial) {
    float angle = world_get_celestial_angle(w, partial);
    float f = clampf(mh_cos(angle * ((float)M_PI * 2.0f)) * 2.0f + 0.5f, 0.0f, 1.0f);
    float r = 1.0f, g = 1.0f, b = 1.0f;
    float rs = rain(w, partial);
    if (rs > 0.0f) {
        float grey = (r * 0.3f + g * 0.59f + b * 0.11f) * 0.6f, k = 1.0f - rs * 0.95f;
        r = r * k + grey * (1.0f - k); g = g * k + grey * (1.0f - k); b = b * k + grey * (1.0f - k);
    }
    r *= f * 0.9f + 0.1f; g *= f * 0.9f + 0.1f; b *= f * 0.85f + 0.15f;
    float ts = thunder(w, partial);
    if (ts > 0.0f) {
        float grey = (r * 0.3f + g * 0.59f + b * 0.11f) * 0.2f, k = 1.0f - ts * 0.95f;
        r = r * k + grey * (1.0f - k); g = g * k + grey * (1.0f - k); b = b * k + grey * (1.0f - k);
    }
    return v3d(r, g, b);
}

/* EntityRenderer.updateFogColor; sets glClearColor */
void rw_update_fog_color(World *w, Player *p, float partial) {
    Entity *e = &p->e;
    float dist = 0.25f + 0.75f * (float)g_options.render_distance / 32.0f;
    dist = 1.0f - (float)pow(dist, 0.25);
    Vec3d sky = rw_sky_color(w, e, partial);
    float angle = world_get_celestial_angle(w, partial);
    if (w->dimension == -1) {
        fog_r = 0.2f; fog_g = 0.03f; fog_b = 0.03f;
    } else if (w->dimension == 1) {
        float f = clampf(mh_cos(angle * ((float)M_PI * 2.0f)) * 2.0f + 0.5f, 0.0f, 1.0f);
        fog_r = 0.627451f * (f * 0.0f + 0.15f); fog_g = 0.5019608f * (f * 0.0f + 0.15f); fog_b = 0.627451f * (f * 0.0f + 0.15f);
    } else {
        float f = clampf(mh_cos(angle * ((float)M_PI * 2.0f)) * 2.0f + 0.5f, 0.0f, 1.0f);
        fog_r = 0.7529412f * (f * 0.94f + 0.06f);
        fog_g = 0.84705883f * (f * 0.94f + 0.06f);
        fog_b = 1.0f * (f * 0.91f + 0.09f);
    }
    if (g_options.render_distance >= 4 && w->dimension == 0) {
        double sx = mh_sin(angle * ((float)M_PI * 2.0f)) > 0.0f ? -1.0 : 1.0;
        Vec3d look = entity_look(e, partial);
        float dot = (float)(look.x * sx);
        if (dot < 0.0f) dot = 0.0f;
        float sr[4];
        if (dot > 0.0f && sunrise_colors(angle, sr)) {
            dot *= sr[3];
            fog_r = fog_r * (1.0f - dot) + sr[0] * dot;
            fog_g = fog_g * (1.0f - dot) + sr[1] * dot;
            fog_b = fog_b * (1.0f - dot) + sr[2] * dot;
        }
    }
    fog_r += ((float)sky.x - fog_r) * dist;
    fog_g += ((float)sky.y - fog_g) * dist;
    fog_b += ((float)sky.z - fog_b) * dist;
    float rs = rain(w, partial);
    if (rs > 0.0f) {
        float a = 1.0f - rs * 0.5f, c = 1.0f - rs * 0.4f;
        fog_r *= a; fog_g *= a; fog_b *= c;
    }
    float ts = thunder(w, partial);
    if (ts > 0.0f) {
        float a = 1.0f - ts * 0.5f;
        fog_r *= a; fog_g *= a; fog_b *= a;
    }
    const Material *m = material_at_eyes(w, e, partial);
    if (m == &MAT_WATER) {
        /* Respiration and Water Breathing lighten the underwater fog */
        float f4 = (float)respiration_level(e) * 0.2f;
        if (entity_potion_amplifier(e, EFF_WATER_BREATHING) >= 0) f4 = f4 * 0.3f + 0.6f;
        fog_r = 0.02f + f4; fog_g = 0.02f + f4; fog_b = 0.2f + f4;
    } else if (m == &MAT_LAVA) { fog_r = 0.6f; fog_g = 0.1f; fog_b = 0.0f; }
    float bright = fog_color2 + (fog_color1 - fog_color2) * partial;
    fog_r *= bright; fog_g *= bright; fog_b *= bright;
    /* WorldProvider.getVoidFogYFactor: 1.0 for superflat, 1/32 otherwise, in every dimension */
    double factor = !strcmp(w->info.generator_name, "flat") ? 1.0 : 0.03125;
    double void_fog = (e->lastTickPosY + (e->posY - e->lastTickPosY) * partial) * factor;
    if (entity_potion_amplifier(e, EFF_BLINDNESS) >= 0) {
        int blind = entity_potion_duration(e, EFF_BLINDNESS);
        void_fog = blind < 20 ? void_fog * (double)(1.0f - (float)blind / 20.0f) : 0.0;
    }
    if (void_fog < 1.0) {
        if (void_fog < 0.0) void_fog = 0.0;
        void_fog *= void_fog;
        fog_r = (float)(fog_r * void_fog); fog_g = (float)(fog_g * void_fog); fog_b = (float)(fog_b * void_fog);
    }
    if (entity_potion_amplifier(e, EFF_NIGHT_VISION) >= 0)
        apply_night_vision(&fog_r, &fog_g, &fog_b, night_vision_brightness(e, partial));
    glClearColor(fog_r, fog_g, fog_b, 0.0f);
}

/* EntityRenderer.setupFog (mode -1 = sky, 0 = terrain) */
void rw_setup_fog(World *w, Player *p, int mode, float partial) {
    GLfloat col[4] = {fog_r, fog_g, fog_b, 1.0f};
    glFogfv(GL_FOG_COLOR, col);
    glNormal3f(0.0f, -1.0f, 0.0f);
    const Material *m = material_at_eyes(w, &p->e, partial);
    float far_dist = (float)(g_options.render_distance * 16);
    if (entity_potion_amplifier(&p->e, EFF_BLINDNESS) >= 0) {
        /* blindness pulls a linear fog in to 5 blocks, fading out over the last second */
        float f2 = 5.0f;
        int n2 = entity_potion_duration(&p->e, EFF_BLINDNESS);
        if (n2 < 20) f2 = 5.0f + (far_dist - 5.0f) * (1.0f - (float)n2 / 20.0f);
        glFogi(GL_FOG_MODE, GL_LINEAR);
        if (mode == -1) { glFogf(GL_FOG_START, 0.0f); glFogf(GL_FOG_END, f2 * 0.8f); }
        else { glFogf(GL_FOG_START, f2 * 0.25f); glFogf(GL_FOG_END, f2); }
    } else if (m == &MAT_WATER) {
        glFogi(GL_FOG_MODE, GL_EXP);
        if (entity_potion_amplifier(&p->e, EFF_WATER_BREATHING) >= 0) glFogf(GL_FOG_DENSITY, 0.01f);
        else glFogf(GL_FOG_DENSITY, 0.1f - (float)respiration_level(&p->e) * 0.03f);
    } else if (m == &MAT_LAVA) {
        glFogi(GL_FOG_MODE, GL_EXP);
        glFogf(GL_FOG_DENSITY, 2.0f);
    } else {
        glFogi(GL_FOG_MODE, GL_LINEAR);
        if (mode == -1) {
            glFogf(GL_FOG_START, 0.0f);
            glFogf(GL_FOG_END, far_dist);
        } else {
            glFogf(GL_FOG_START, far_dist * 0.75f);
            glFogf(GL_FOG_END, far_dist);
        }
        if (w->dimension == -1) {
            glFogf(GL_FOG_START, far_dist * 0.05f);
            glFogf(GL_FOG_END, (far_dist < 192.0f ? far_dist : 192.0f) * 0.5f);
        }
    }
    glEnable(GL_FOG);
}

/* ------------------------------------------------------------------ camera */
static float fov_modifier_hand = 1.0f, fov_modifier_hand_prev = 1.0f;

void rw_update_fov(Player *p) {
    /* AbstractClientPlayer.getFovModifier */
    float f = 1.0f;
    if (p->is_flying) f *= 1.1f;
    double speed = entity_attribute(&p->e, ATTR_MOVEMENT_SPEED);
    float walk = p->walk_speed;
    f = (float)((double)f * ((speed / (double)walk + 1.0) / 2.0));
    if (walk == 0.0f || isnan(f) || isinf(f)) f = 1.0f;
    /* drawing a bow zooms in by up to 15 % over the first second (getItemInUseMaxCount / 20, squared) */
    if (player_is_hand_active(p)) {
        const ItemStack *a = player_active_hand(p) ? &p->offhand : &p->main[p->current_item];
        if (a->id == 261) {
            float f1 = (float)(72000 - p->item_in_use_count) / 20.0f;
            f1 = f1 > 1.0f ? 1.0f : f1 * f1;
            f *= 1.0f - f1 * 0.15f;
        }
    }
    fov_modifier_hand_prev = fov_modifier_hand;
    fov_modifier_hand += (f - fov_modifier_hand) * 0.5f;
    if (fov_modifier_hand > 1.5f) fov_modifier_hand = 1.5f;
    if (fov_modifier_hand < 0.1f) fov_modifier_hand = 0.1f;
}

float rw_fov(World *w, Player *p, float partial, int use_setting) {
    float fov = 70.0f;
    if (use_setting) {
        fov = options_fov_degrees(&g_options);
        fov *= fov_modifier_hand_prev + (fov_modifier_hand - fov_modifier_hand_prev) * partial;
    }
    if (p->e.health <= 0.0f) {
        float t = (float)p->e.deathTime + partial;
        fov /= (1.0f - 500.0f / (t + 500.0f)) * 2.0f + 1.0f;
    }
    if (material_at_eyes(w, &p->e, partial) == &MAT_WATER) fov = fov * 60.0f / 70.0f;
    return fov;
}

void rw_setup_camera(World *w, Player *p, float partial, int width, int height) {
    Entity *e = &p->e;
    float far_dist = (float)(g_options.render_distance * 16);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    {
        float fov = rw_fov(w, p, partial, 1);
        float aspect = (float)width / (float)(height > 0 ? height : 1);
        double zn = 0.05, zf = far_dist * sqrt(2.0);
        double top = zn * tan(fov * M_PI / 360.0);
        glFrustum(-top * aspect, top * aspect, -top, top, zn, zf);
    }
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    /* hurtCameraEffect */
    float hurt = (float)e->hurtTime - partial;
    if (e->health <= 0.0f) glRotatef(40.0f - 8000.0f / ((float)e->deathTime + partial + 200.0f), 0.0f, 0.0f, 1.0f);
    if (hurt >= 0.0f && e->maxHurtTime > 0) {
        hurt /= (float)e->maxHurtTime;
        hurt = mh_sin(hurt * hurt * hurt * hurt * (float)M_PI);
        glRotatef(-e->attackedAtYaw, 0.0f, 1.0f, 0.0f);
        glRotatef(-hurt * 14.0f, 0.0f, 0.0f, 1.0f);
        glRotatef(e->attackedAtYaw, 0.0f, 1.0f, 0.0f);
    }
    if (g_options.bob_view) {   /* EntityRenderer.applyBobbing runs in every camera mode */
        float dw = e->distanceWalkedModified - e->prevDistanceWalkedModified;
        float walked = -(e->distanceWalkedModified + dw * partial);
        float cy = p->prev_camera_yaw + (p->camera_yaw - p->prev_camera_yaw) * partial;
        float cp = e->prevCameraPitch + (e->cameraPitch - e->prevCameraPitch) * partial;
        glTranslatef(mh_sin(walked * (float)M_PI) * cy * 0.5f, -fabsf(mh_cos(walked * (float)M_PI) * cy), 0.0f);
        glRotatef(mh_sin(walked * (float)M_PI) * cy * 3.0f, 0.0f, 0.0f, 1.0f);
        glRotatef(fabsf(mh_cos(walked * (float)M_PI - 0.2f) * cy) * 5.0f, 1.0f, 0.0f, 0.0f);
        glRotatef(cp, 1.0f, 0.0f, 0.0f);
    }
    /* nether portal / nausea warp: a squash along a rotating (0,1,1) axis, faster (20 vs 7 deg/tick) in a portal */
    float portal = p->prev_time_in_portal + (p->time_in_portal - p->prev_time_in_portal) * partial;
    if (portal > 0.0f) {
        int speed = entity_potion_amplifier(e, EFF_NAUSEA) >= 0 ? 7 : 20;
        float f4 = 5.0f / (portal * portal + 5.0f) - portal * 0.04f;
        f4 *= f4;
        float ang = ((float)cloud_ticks + partial) * (float)speed;
        glRotatef(ang, 0.0f, 1.0f, 1.0f);
        glScalef(1.0f / f4, 1.0f, 1.0f);
        glRotatef(-ang, 0.0f, 1.0f, 1.0f);
    }
    float eye = e->eyeHeight;
    float yaw = e->prevRotationYaw + (e->rotationYaw - e->prevRotationYaw) * partial;
    float pitch = e->prevRotationPitch + (e->rotationPitch - e->prevRotationPitch) * partial;
    if (p->sleeping) {
        eye += 1.0f;
        glTranslatef(0.0f, 0.3f, 0.0f);
        BState s = world_get_state(w, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ));
        if (BS_ID(s) == ID_BED) glRotatef((float)(hf_to_horizontal_index(bs_get(s, &PROP_HFACING)) * 90), 0.0f, 1.0f, 0.0f);
        glRotatef(yaw + 180.0f, 0.0f, -1.0f, 0.0f);
        glRotatef(pitch, -1.0f, 0.0f, 0.0f);
    } else if (g_options.third_person_view > 0) {
        double dist = 4.0;
        float ya = e->rotationYaw, pa = e->rotationPitch;
        if (g_options.third_person_view == 2) pa += 180.0f;
        Vec3d c = entity_eye_pos(e, partial);
        double dx = (double)(-mh_sin(ya * ((float)M_PI / 180.0f)) * mh_cos(pa * ((float)M_PI / 180.0f))) * dist;
        double dz = (double)(mh_cos(ya * ((float)M_PI / 180.0f)) * mh_cos(pa * ((float)M_PI / 180.0f))) * dist;
        double dy = (double)(-mh_sin(pa * ((float)M_PI / 180.0f))) * dist;
        for (int i = 0; i < 8; i++) {
            float ox = ((i & 1) * 2 - 1) * 0.1f, oy = ((i >> 1 & 1) * 2 - 1) * 0.1f, oz = ((i >> 2 & 1) * 2 - 1) * 0.1f;
            RayHit h = world_ray_trace(w, v3d(c.x + ox, c.y + oy, c.z + oz), v3d(c.x - dx + ox + oz, c.y - dy + oy, c.z - dz + oz), 0, 0, 0);
            if (h.type != HIT_MISS) {
                double d = sqrt(v3d_dist2(h.hit, c));
                if (d < dist) dist = d;
            }
        }
        if (g_options.third_person_view == 2) glRotatef(180.0f, 0.0f, 1.0f, 0.0f);
        glRotatef(e->rotationPitch - pa, 1.0f, 0.0f, 0.0f);
        glRotatef(e->rotationYaw - ya, 0.0f, 1.0f, 0.0f);
        glTranslatef(0.0f, 0.0f, (float)-dist);
        glRotatef(ya - e->rotationYaw, 0.0f, 1.0f, 0.0f);
        glRotatef(pa - e->rotationPitch, 1.0f, 0.0f, 0.0f);
    } else {
        glTranslatef(0.0f, 0.0f, 0.05f);
    }
    if (!p->sleeping) {
        glRotatef(pitch, 1.0f, 0.0f, 0.0f);
        glRotatef(yaw + 180.0f, 0.0f, 1.0f, 0.0f);
    }
    glTranslatef(0.0f, -eye, 0.0f);
}

/* ------------------------------------------------------------------ sky */
void rw_render_sky(World *w, Player *p, float partial) {
    if (w->dimension != 0) {
        if (w->dimension == 1) {
            /* RenderGlobal.renderSkyEnd */
            glDisable(GL_FOG);
            glDisable(GL_ALPHA_TEST);
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glDepthMask(GL_FALSE);
            tex_bind("textures/environment/end_sky.png");
            for (int i = 0; i < 6; i++) {
                glPushMatrix();
                if (i == 1) glRotatef(90.0f, 1.0f, 0.0f, 0.0f);
                if (i == 2) glRotatef(-90.0f, 1.0f, 0.0f, 0.0f);
                if (i == 3) glRotatef(180.0f, 1.0f, 0.0f, 0.0f);
                if (i == 4) glRotatef(90.0f, 0.0f, 0.0f, 1.0f);
                if (i == 5) glRotatef(-90.0f, 0.0f, 0.0f, 1.0f);
                glColor4ub(40, 40, 40, 255);
                glBegin(GL_QUADS);
                glTexCoord2f(0, 0); glVertex3f(-100, -100, -100);
                glTexCoord2f(0, 16); glVertex3f(-100, -100, 100);
                glTexCoord2f(16, 16); glVertex3f(100, -100, 100);
                glTexCoord2f(16, 0); glVertex3f(100, -100, -100);
                glEnd();
                glPopMatrix();
            }
            glDepthMask(GL_TRUE);
            glEnable(GL_TEXTURE_2D);
            glEnable(GL_ALPHA_TEST);
        }
        return;
    }
    glDisable(GL_TEXTURE_2D);
    Vec3d sky = rw_sky_color(w, &p->e, partial);
    float r = (float)sky.x, g = (float)sky.y, b = (float)sky.z;
    glColor3f(r, g, b);
    glDepthMask(GL_FALSE);
    glEnable(GL_FOG);
    glCallList(sky_list);
    glDisable(GL_FOG);
    glDisable(GL_ALPHA_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    float angle = world_get_celestial_angle(w, partial);
    float sr[4];
    if (sunrise_colors(angle, sr)) {
        glShadeModel(GL_SMOOTH);
        glPushMatrix();
        glRotatef(90.0f, 1.0f, 0.0f, 0.0f);
        glRotatef(mh_sin(angle * ((float)M_PI * 2.0f)) < 0.0f ? 180.0f : 0.0f, 0.0f, 0.0f, 1.0f);
        glRotatef(90.0f, 0.0f, 0.0f, 1.0f);
        glBegin(GL_TRIANGLE_FAN);
        glColor4f(sr[0], sr[1], sr[2], sr[3]);
        glVertex3f(0.0f, 100.0f, 0.0f);
        glColor4f(sr[0], sr[1], sr[2], 0.0f);
        for (int i = 0; i <= 16; i++) {
            float a = (float)i * ((float)M_PI * 2.0f) / 16.0f;
            float s = mh_sin(a), c = mh_cos(a);
            glVertex3f(s * 120.0f, c * 120.0f, -c * 40.0f * sr[3]);
        }
        glEnd();
        glPopMatrix();
        glShadeModel(GL_FLAT);
    }
    glEnable(GL_TEXTURE_2D);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE);
    glPushMatrix();
    float bright = 1.0f - rain(w, partial);
    glColor4f(1.0f, 1.0f, 1.0f, bright);
    glRotatef(-90.0f, 0.0f, 1.0f, 0.0f);
    glRotatef(angle * 360.0f, 1.0f, 0.0f, 0.0f);
    float s = 30.0f;
    tex_bind("textures/environment/sun.png");
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0); glVertex3f(-s, 100.0f, -s);
    glTexCoord2f(1, 0); glVertex3f(s, 100.0f, -s);
    glTexCoord2f(1, 1); glVertex3f(s, 100.0f, s);
    glTexCoord2f(0, 1); glVertex3f(-s, 100.0f, s);
    glEnd();
    s = 20.0f;
    tex_bind("textures/environment/moon_phases.png");
    int phase = world_get_moon_phase(w);
    float u0 = (float)(phase % 4) / 4.0f, v0 = (float)(phase / 4 % 2) / 2.0f;
    float u1 = (float)(phase % 4 + 1) / 4.0f, v1 = (float)(phase / 4 % 2 + 1) / 2.0f;
    glBegin(GL_QUADS);
    glTexCoord2f(u1, v1); glVertex3f(-s, -100.0f, s);
    glTexCoord2f(u0, v1); glVertex3f(s, -100.0f, s);
    glTexCoord2f(u0, v0); glVertex3f(s, -100.0f, -s);
    glTexCoord2f(u1, v0); glVertex3f(-s, -100.0f, -s);
    glEnd();
    glDisable(GL_TEXTURE_2D);
    float star = clampf(1.0f - (mh_cos(angle * ((float)M_PI * 2.0f)) * 2.0f + 0.25f), 0.0f, 1.0f);
    star = star * star * 0.5f * bright;
    if (star > 0.0f) {
        glColor4f(star, star, star, star);
        glCallList(star_list);
    }
    glDisable(GL_BLEND);
    glEnable(GL_ALPHA_TEST);
    glEnable(GL_FOG);
    glPopMatrix();
    glDisable(GL_TEXTURE_2D);
    glColor3f(0.0f, 0.0f, 0.0f);
    double horizon = entity_eye_pos(&p->e, partial).y - 63.0;
    if (horizon < 0.0) {
        glPushMatrix();
        glTranslatef(0.0f, 12.0f, 0.0f);
        glCallList(sky_list2);
        glPopMatrix();
    }
    glColor3f(r * 0.2f + 0.04f, g * 0.2f + 0.04f, b * 0.6f + 0.1f);
    glPushMatrix();
    glTranslatef(0.0f, -(float)(horizon - 16.0), 0.0f);
    glCallList(sky_list2);
    glPopMatrix();
    glEnable(GL_TEXTURE_2D);
    glDepthMask(GL_TRUE);
}

/* RenderGlobal.renderCloudsFancy: 12x4x12 cloud cells drawn from the 256x256 cloud texture in an 8x8 grid of 8x8-cell
 * tiles around the camera, first into the depth buffer only, then in colour (so overlapping faces do not double
 * blend). Bottoms are 0.7x, x-facing sides 0.9x, z-facing sides 0.8x the cloud colour; tops only when the camera is
 * less than 5 blocks above them, bottoms only when not more than 5 below. All plain GL 1.0 (glColorMask). */
static void render_clouds_fancy(World *w, double cx, double cy, double cz, float partial) {
    double d4 = (float)cloud_ticks + partial;
    double d5 = (cx + d4 * (double)0.03f) / 12.0;
    double d6 = cz / 12.0 + (double)0.33f;
    float f7 = 128.0f - (float)cy + 0.33f;
    int n2 = floor_i(d5 / 2048.0), n3 = floor_i(d6 / 2048.0);
    d5 -= (double)(n2 * 2048);
    d6 -= (double)(n3 * 2048);
    tex_bind("textures/environment/clouds.png");
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    Vec3d col = cloud_colour(w, partial);
    float r = (float)col.x, g = (float)col.y, b = (float)col.z;
    const float k = 0.00390625f, e = 9.765625E-4f;
    float f18 = (float)floor_i(d5) * k, f19 = (float)floor_i(d6) * k;
    float f20 = (float)(d5 - (double)floor_i(d5)), f21 = (float)(d6 - (double)floor_i(d6));
    glPushMatrix();
    glScalef(12.0f, 1.0f, 12.0f);
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 0) glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
        else glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glBegin(GL_QUADS);
        for (int j = -3; j <= 4; j++)
            for (int kk = -3; kk <= 4; kk++) {
                float f23 = (float)(j * 8), f24 = (float)(kk * 8);
                float x0 = f23 - f20, z0 = f24 - f21;
#define CV(px, py, pz, tu, tv) do { glTexCoord2f((tu) * k + f18, (tv) * k + f19); glVertex3f(px, py, pz); } while (0)
                if (f7 > -5.0f) {
                    glColor4f(r * 0.7f, g * 0.7f, b * 0.7f, 0.8f);
                    CV(x0, f7, z0 + 8.0f, f23, f24 + 8.0f);
                    CV(x0 + 8.0f, f7, z0 + 8.0f, f23 + 8.0f, f24 + 8.0f);
                    CV(x0 + 8.0f, f7, z0, f23 + 8.0f, f24);
                    CV(x0, f7, z0, f23, f24);
                }
                if (f7 <= 5.0f) {
                    float y = f7 + 4.0f - e;
                    glColor4f(r, g, b, 0.8f);
                    CV(x0, y, z0 + 8.0f, f23, f24 + 8.0f);
                    CV(x0 + 8.0f, y, z0 + 8.0f, f23 + 8.0f, f24 + 8.0f);
                    CV(x0 + 8.0f, y, z0, f23 + 8.0f, f24);
                    CV(x0, y, z0, f23, f24);
                }
                glColor4f(r * 0.9f, g * 0.9f, b * 0.9f, 0.8f);
                if (j > -1)
                    for (int n = 0; n < 8; n++) {
                        float x = x0 + (float)n, tu = f23 + (float)n + 0.5f;
                        CV(x, f7, z0 + 8.0f, tu, f24 + 8.0f);
                        CV(x, f7 + 4.0f, z0 + 8.0f, tu, f24 + 8.0f);
                        CV(x, f7 + 4.0f, z0, tu, f24);
                        CV(x, f7, z0, tu, f24);
                    }
                if (j <= 1)
                    for (int n = 0; n < 8; n++) {
                        float x = x0 + (float)n + 1.0f - e, tu = f23 + (float)n + 0.5f;
                        CV(x, f7, z0 + 8.0f, tu, f24 + 8.0f);
                        CV(x, f7 + 4.0f, z0 + 8.0f, tu, f24 + 8.0f);
                        CV(x, f7 + 4.0f, z0, tu, f24);
                        CV(x, f7, z0, tu, f24);
                    }
                glColor4f(r * 0.8f, g * 0.8f, b * 0.8f, 0.8f);
                if (kk > -1)
                    for (int n = 0; n < 8; n++) {
                        float z = z0 + (float)n, tv = f24 + (float)n + 0.5f;
                        CV(x0, f7 + 4.0f, z, f23, tv);
                        CV(x0 + 8.0f, f7 + 4.0f, z, f23 + 8.0f, tv);
                        CV(x0 + 8.0f, f7, z, f23 + 8.0f, tv);
                        CV(x0, f7, z, f23, tv);
                    }
                if (kk <= 1)
                    for (int n = 0; n < 8; n++) {
                        float z = z0 + (float)n + 1.0f - e, tv = f24 + (float)n + 0.5f;
                        CV(x0, f7 + 4.0f, z, f23, tv);
                        CV(x0 + 8.0f, f7 + 4.0f, z, f23 + 8.0f, tv);
                        CV(x0 + 8.0f, f7, z, f23 + 8.0f, tv);
                        CV(x0, f7, z, f23, tv);
                    }
#undef CV
            }
        glEnd();
    }
    glPopMatrix();
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    glDisable(GL_BLEND);
}

/* RenderGlobal.renderClouds: GameSettings.shouldRenderClouds (off below 4 chunks), fancy or fast geometry */
void rw_render_clouds(World *w, Player *p, float partial) {
    if (w->dimension != 0 || g_options.render_clouds == 0 || g_options.render_distance < 4) return;
    Entity *e = &p->e;
    double cx = e->lastTickPosX + (e->posX - e->lastTickPosX) * partial;
    double cy = e->lastTickPosY + (e->posY - e->lastTickPosY) * partial;
    double cz = e->lastTickPosZ + (e->posZ - e->lastTickPosZ) * partial;
    if (g_options.render_clouds == 2 && !getenv("SC_FAST_CLOUDS")) {
        glDisable(GL_CULL_FACE);
        render_clouds_fancy(w, cx, cy, cz, partial);
        glEnable(GL_CULL_FACE);
        return;
    }
    glDisable(GL_CULL_FACE);
    tex_bind("textures/environment/clouds.png");
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    Vec3d col = cloud_colour(w, partial);
    double t = (float)cloud_ticks + partial;
    double dx = cx + t * (double)0.03f, dz = cz;
    int nx = floor_i(dx / 2048.0), nz = floor_i(dz / 2048.0);
    dx -= nx * 2048; dz -= nz * 2048;
    float y = 128.0f - (float)cy + 0.33f;
    float ou = (float)(dx * 4.8828125E-4), ov = (float)(dz * 4.8828125E-4);
    const float k = 4.8828125E-4f;
    glColor4f((float)col.x, (float)col.y, (float)col.z, 0.8f);
    glBegin(GL_QUADS);
    for (int i = -256; i < 256; i += 32)
        for (int j = -256; j < 256; j += 32) {
            glTexCoord2f((float)i * k + ou, (float)(j + 32) * k + ov); glVertex3f((float)i, y, (float)(j + 32));
            glTexCoord2f((float)(i + 32) * k + ou, (float)(j + 32) * k + ov); glVertex3f((float)(i + 32), y, (float)(j + 32));
            glTexCoord2f((float)(i + 32) * k + ou, (float)j * k + ov); glVertex3f((float)(i + 32), y, (float)j);
            glTexCoord2f((float)i * k + ou, (float)j * k + ov); glVertex3f((float)i, y, (float)j);
        }
    glEnd();
    glDisable(GL_BLEND);
    glEnable(GL_CULL_FACE);
}

/* RenderGlobal.drawSelectionBox */
void rw_draw_selection(World *w, Player *p, const RayHit *hit, float partial) {
    if (hit->type != HIT_BLOCK) return;
    BState s = world_get_state(w, hit->x, hit->y, hit->z);
    const Block *b = bs_block(s);
    if (b->material == &MAT_AIR) return;
    BState actual = b->cls->actual_state(b, s, w, hit->x, hit->y, hit->z);
    const Block *ab = bs_block(actual);
    AABB bb = aabb_offset(ab->cls->bounding_box(ab, actual, w, hit->x, hit->y, hit->z), hit->x, hit->y, hit->z);
    Vec3d off = ab->cls->get_offset(ab, actual, w, hit->x, hit->y, hit->z);
    bb = aabb_offset(bb, off.x, off.y, off.z);
    Entity *e = &p->e;
    double ex = e->lastTickPosX + (e->posX - e->lastTickPosX) * partial;
    double ey = e->lastTickPosY + (e->posY - e->lastTickPosY) * partial;
    double ez = e->lastTickPosZ + (e->posZ - e->lastTickPosZ) * partial;
    bb = aabb_offset(aabb_grow(bb, 0.002, 0.002, 0.002), -ex, -ey, -ez);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glLineWidth(2.0f);
    glDisable(GL_TEXTURE_2D);
    glDepthMask(GL_FALSE);
    glColor4f(0.0f, 0.0f, 0.0f, 0.4f);
    float x0 = (float)bb.minX, y0 = (float)bb.minY, z0 = (float)bb.minZ, x1 = (float)bb.maxX, y1 = (float)bb.maxY, z1 = (float)bb.maxZ;
    glBegin(GL_LINE_STRIP);
    glVertex3f(x0, y0, z0); glVertex3f(x1, y0, z0); glVertex3f(x1, y0, z1); glVertex3f(x0, y0, z1); glVertex3f(x0, y0, z0);
    glVertex3f(x0, y1, z0); glVertex3f(x1, y1, z0); glVertex3f(x1, y1, z1); glVertex3f(x0, y1, z1); glVertex3f(x0, y1, z0);
    glEnd();
    glBegin(GL_LINES);
    glVertex3f(x1, y0, z0); glVertex3f(x1, y1, z0);
    glVertex3f(x1, y0, z1); glVertex3f(x1, y1, z1);
    glVertex3f(x0, y0, z1); glVertex3f(x0, y1, z1);
    glEnd();
    glDepthMask(GL_TRUE);
    glEnable(GL_TEXTURE_2D);
    glDisable(GL_BLEND);
}
