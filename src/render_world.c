/* render_world.c - EntityRenderer / RenderGlobal environment rendering: lightmap, fog colour and fog, sky dome,
 * sunrise glow, sun, moon, stars, clouds, block selection box and camera transforms. */
#include "render_world.h"
#include "mods.h"
#include "render.h"
#include "textures.h"
#include "player.h"
#include "options.h"
#include "render_lod.h"   /* g_lod_fog_far: the horizon's fog (a mod's) */
#include "blocks_internal.h"
#include "render_mobs.h"
#include "game.h"
#include "platform.h"
#include "net.h"
#include "render_shader.h"
#include "render_gl.h"      /* glx_register: the "skyvbo" path */
#include "ultrafps.h"   /* UltraFPS: sky, stars, sun and moon, fog, lightmap rate */
#include "gen_biome.h"  /* the biome's temperature and a Lua biome's own sky colour */
#include "entity_internal.h"   /* ench_level, entity_is_inside_of_material, player_stack_can_destroy/place_on */
#include "model_entity.h"      /* ent_equipment, ent_int */
#include "gui.h"               /* font_draw: DebugRenderer.renderDebugText */
#include "sc_thread.h"         /* the debug views' lock (the server's thread feeds two of them) */
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* RenderGlobal's starVBO / skyVBO / sky2VBO, or the display lists starGLCallList / glSkyList / glSkyList2 (0 stars,
 * 1 the sky above, 2 the plane below) */
enum { SKY_STARS, SKY_ABOVE, SKY_BELOW };
static float light_brightness[16];
static float fog_r, fog_g, fog_b;
static float fog_color1, fog_color2;       /* EntityRenderer.fogColor1/2 */
static float torch_flicker_x, torch_flicker_dx;
static int cloud_ticks;
static JRandom flicker_rand;
static uint8_t lightmap_rgb[256 * 3];
static int lightmap_needed = 1;            /* EntityRenderer.lightmapUpdateNeeded (set by updateTorchFlicker) */
static int boss_flags;                     /* GuiBossOverlay flags: 1 darken sky, 2 end boss music, 4 create fog */
static float boss_mod, boss_mod_prev;      /* EntityRenderer.bossColorModifier / bossColorModifierPrev */
static double cam_off[3];                  /* ActiveRenderInfo.position: camera relative to the view entity's feet */
static int view_entity_id;                 /* Minecraft.renderViewEntity by entity id (0 = the player) */

/* ------------------------------------------------------------------ render view entity
 * Minecraft.renderViewEntity: the spectated entity (SPacketCamera, or a single-player spectator's click) or the local
 * player. A spectated entity that is gone falls back to the player, like updateRenderer's null check. */
static World *view_world;                  /* the world a single-player spectate started in (NULL: set by SPacketCamera) */
void rw_set_view_entity(int id) { view_entity_id = id; view_world = NULL; }

/* render_portal.c: while the view through a portal draws, the camera is a copy of the view entity standing where the
 * portal's transform puts the eye; the camera's matrices are then the portal's (g_rw_camera_override, called at the
 * end of rw_setup_camera), and g_rw_roll_hook adds the roll of a gravity region. All NULL until a portal set exists. */
Entity *g_rw_view_proxy;
void  (*g_rw_camera_override)(void);
float (*g_rw_roll_hook)(Player *p, float partial, float *eye);

Entity *rw_view_entity(Player *p) {
    if (g_rw_view_proxy) return g_rw_view_proxy;
    if (!p) return NULL;
    if (view_world && view_world != p->e.world) { view_entity_id = 0; view_world = NULL; }   /* a new world */
    if (view_entity_id && view_entity_id != p->e.id && p->e.world) {
        Entity *e = world_entity_by_id(p->e.world, view_entity_id);
        if (e && !e->isDead && !e->removed) return e;
    }
    return &p->e;
}

/* the Player behind an entity that is an EntityPlayer (local or remote), else NULL */
static Player *entity_as_player(Player *local, Entity *e) {
    if (e == &local->e) return local;
    return e->kind == ENT_PLAYER ? e->player : NULL;
}

void rw_set_boss_flags(int flags) { boss_flags = flags; }

/* ------------------------------------------------------------------ single-player spectating
 * EntityPlayerMP.setSpectatingEntity / getSpectatingEntity and the follow step of EntityPlayerMP.onUpdate. The server
 * would send SPacketCamera and teleport the client player (setPositionAndUpdate) whenever the target changes. */
void rw_spectate(Player *p, Entity *target) {
    if (!p) return;
    Entity *t = target && target != &p->e ? target : &p->e;
    int id = t == &p->e ? 0 : t->id;
    if (id == view_entity_id) return;
    view_entity_id = id;
    view_world = id ? p->e.world : NULL;
    /* setPositionAndUpdate -> NetHandlerPlayClient.handlePlayerPosLook: position and prevPos, not lastTickPos */
    Entity *e = &p->e;
    entity_set_position(e, t->posX, t->posY, t->posZ);
    e->prevPosX = e->posX; e->prevPosY = e->posY; e->prevPosZ = e->posZ;
}

/* EntityPlayerMP.onUpdate: while spectating, the player follows the target (the server player's position, which is
 * what loads chunks around it); sneaking, a dead or missing target or leaving spectator mode ends it */
void rw_spectate_tick(Player *p) {
    if (!p || !view_entity_id || net_active()) return;
    Entity *t = p->e.world ? world_entity_by_id(p->e.world, view_entity_id) : NULL;
    if (p->game_type != 3 || !t || !entity_is_alive(t)) { rw_spectate(p, NULL); return; }
    entity_set_position(&p->e, t->posX, t->posY, t->posZ);
    p->e.prevPosX = p->e.posX; p->e.prevPosY = p->e.posY; p->e.prevPosZ = p->e.posZ;
    if (entity_is_sneaking(&p->e)) rw_spectate(p, NULL);
}

/* PlayerControllerMP.attackEntity in spectator mode -> NetHandlerPlayServer.processUseEntity ATTACK: items, orbs,
 * arrows and the player itself are refused; anything else becomes the spectated entity */
int rw_spectate_click(Player *p, Entity *target) {
    if (!p || !target || p->game_type != 3 || net_active()) return 0;
    if (target == &p->e || target->kind == ENT_ITEM || target->kind == ENT_XP_ORB || target->kind == ENT_ARROW) return 0;
    rw_spectate(p, target);
    return 1;
}

/* ------------------------------------------------------------------ EntityRenderer.displayItemActivation
 * The totem of undying popping up over the screen: 40 ticks, a random offset per activation */
static ItemStack activation_item;
static int activation_ticks;
static float activation_off_x, activation_off_y;
static JRandom activation_rand;
static int activation_rand_ready;

void rw_display_item_activation(const ItemStack *st) {
    if (!activation_rand_ready) { jr_seed(&activation_rand, (int64_t)(plat_time() * 1.0e6)); activation_rand_ready = 1; }
    stack_free(&activation_item);
    activation_item = stack_copy(st);
    activation_ticks = 40;
    activation_off_x = jr_next_float(&activation_rand) * 2.0f - 1.0f;
    activation_off_y = jr_next_float(&activation_rand) * 2.0f - 1.0f;
}

/* NetHandlerPlayClient.handleEntityStatus 35: only the local player gets the totem animation */
void rw_totem_activation(Entity *e) {
    if (!g_game.player || e != &g_game.player->e) return;
    ItemStack totem = {0};
    totem.id = 449;
    totem.count = 1;
    rw_display_item_activation(&totem);
}


/* EntityRenderer.renderItemActivation, in the GUI projection (scaled width / height) before the HUD */
void rw_render_item_activation(int sw, int sh, float partial) {
    if (activation_ticks <= 0 || stack_empty(&activation_item)) return;
    int n3 = 40 - activation_ticks;
    float f2 = ((float)n3 + partial) / 40.0f;
    float f3 = f2 * f2, f4 = f2 * f3;
    float f5 = 10.25f * f4 * f3 + -24.95f * f3 * f3 + 25.5f * f4 + -13.8f * f3 + 4.0f * f2;
    float f6 = f5 * (float)M_PI;
    float f7 = activation_off_x * (float)(sw / 4), f8 = activation_off_y * (float)(sh / 4);
    glEnable(GL_ALPHA_TEST);
    glPushMatrix();
    glPushAttrib(GL_ENABLE_BIT | GL_LIGHTING_BIT | GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    rm_lighting(1);
    glTranslatef((float)(sw / 2) + f7 * fabsf(mh_sin(f6 * 2.0f)), (float)(sh / 2) + f8 * fabsf(mh_sin(f6 * 2.0f)), -50.0f);
    float f9 = 50.0f + 175.0f * mh_sin(f6);
    glScalef(f9, -f9, f9);
    glRotatef(900.0f * fabsf(mh_sin(f6)), 0.0f, 1.0f, 0.0f);
    glRotatef(6.0f * mh_cos(f2 * 8.0f), 1.0f, 0.0f, 0.0f);
    glRotatef(6.0f * mh_cos(f2 * 8.0f), 0.0f, 0.0f, 1.0f);
    glEnable(GL_NORMALIZE);
    rm_fullbright();                                 /* no lightmap on the GUI pass */
    rm_render_item(NULL, &activation_item, 2, 0);   /* ItemCameraTransforms.TransformType.FIXED */
    glPopAttrib();
    glPopMatrix();
    rm_lighting(0);
    glEnable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glColor4f(1, 1, 1, 1);
}
int  rw_lightmap_update_needed(void) { return lightmap_needed; }

/* ------------------------------------------------------------------ init */
/* the three meshes as RenderGlobal builds them (POSITION: three floats a vertex, drawn as quads) */
static float *sky_verts[3];
static int sky_count[3];
static GLuint sky_names[3];       /* buffer names (sky_kind 2) or display lists (sky_kind 1) */
static int sky_kind;              /* 0 nothing built, 1 display lists, 2 vertex buffers */
#define SKY_ARRAY_BUFFER 0x8892
#define SKY_STATIC_DRAW  0x88E4
typedef void (APIENTRY *SkyGenBuffers)(GLsizei, GLuint *);
typedef void (APIENTRY *SkyBindBuffer)(GLenum, GLuint);
typedef void (APIENTRY *SkyBufferData)(GLenum, ptrdiff_t, const void *, GLenum);
static SkyGenBuffers sky_gen_buffers, sky_delete_buffers_fn;
static SkyBindBuffer sky_bind_buffer;
static SkyBufferData sky_buffer_data;

static void sky_vertex(int which, float x, float y, float z) {
    float *v = &sky_verts[which][sky_count[which]++ * 3];
    v[0] = x; v[1] = y; v[2] = z;
}

/* RenderGlobal.renderSky(bufferBuilder, y, reverse): the 13 x 13 grid of 64-block quads */
static void emit_sky_plane(int which, float y, int reverse) {
    sky_verts[which] = xmalloc(sizeof(float) * 3 * 13 * 13 * 4);
    sky_count[which] = 0;
    for (int i = -384; i <= 384; i += 64)
        for (int j = -384; j <= 384; j += 64) {
            float a = (float)i, b = (float)(i + 64);
            if (reverse) { a = (float)(i + 64); b = (float)i; }
            sky_vertex(which, a, y, (float)j);
            sky_vertex(which, b, y, (float)j);
            sky_vertex(which, b, y, (float)(j + 64));
            sky_vertex(which, a, y, (float)(j + 64));
        }
}

/* RenderGlobal.renderStars: 1500 tries of Random(10842), the vertices doubles stored as BufferBuilder's floats */
static void emit_stars(void) {
    JRandom r;
    jr_seed(&r, 10842LL);
    sky_verts[SKY_STARS] = xmalloc(sizeof(float) * 3 * 1500 * 4);
    sky_count[SKY_STARS] = 0;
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
            double a = (double)((j & 2) - 1) * size, b = (double)(((j + 1) & 2) - 1) * size;
            double c = a * rc - b * rs, d = b * rc + a * rs;
            double e = c * ps + 0.0 * pc, f = 0.0 * ps - c * pc;
            double vx = f * ys - d * yc, vy = e, vz = d * ys + f * yc;
            sky_vertex(SKY_STARS, (float)(px + vx), (float)(py + vy), (float)(pz + vz));
        }
    }
}

/* RenderGlobal.generateStars / generateSky / generateSky2, as loadRenderers runs them: vertex buffers when
 * OpenGlHelper.useVbo() (the driver has them - OpenGL 1.5 or ARB_vertex_buffer_object - and the "Use VBOs" option is
 * on), display lists otherwise. Rebuilt whenever that answer changes. */
static void sky_build(void) {
    if (!sky_verts[SKY_STARS]) {
        emit_stars();
        emit_sky_plane(SKY_ABOVE, 16.0f, 0);
        emit_sky_plane(SKY_BELOW, -16.0f, 1);
        const GlCaps *caps = gl_caps();
        int v = caps->version;
        sky_gen_buffers = (SkyGenBuffers)(uintptr_t)gl_proc_checked(v >= 15, "glGenBuffers", caps->vbo_arb, "glGenBuffersARB");
        sky_delete_buffers_fn = (SkyGenBuffers)(uintptr_t)gl_proc_checked(v >= 15, "glDeleteBuffers", caps->vbo_arb, "glDeleteBuffersARB");
        sky_bind_buffer = (SkyBindBuffer)(uintptr_t)gl_proc_checked(v >= 15, "glBindBuffer", caps->vbo_arb, "glBindBufferARB");
        sky_buffer_data = (SkyBufferData)(uintptr_t)gl_proc_checked(v >= 15, "glBufferData", caps->vbo_arb, "glBufferDataARB");
    }
    /* SC_SKY_LISTS=1, or the script's "glpath skyvbo 0": the display lists whatever useVbo says (for measuring and
     * for comparing the two in one frame) */
    static int vbo_switch = -1;
    if (vbo_switch < 0) {
        /* registered first: glx_register sets the flag to 1 (0 under SC_GLOFF=skyvbo), so SC_SKY_LISTS goes after */
        vbo_switch = 1;
        glx_register("skyvbo", &vbo_switch);
        if (getenv("SC_SKY_LISTS") && atoi(getenv("SC_SKY_LISTS")) != 0) vbo_switch = 0;
    }
    int vbo_ok = sky_gen_buffers && sky_delete_buffers_fn && sky_bind_buffer && sky_buffer_data;
    int want = g_options.use_vbo && vbo_ok && vbo_switch ? 2 : 1;
    if (want == sky_kind) return;
    if (sky_kind == 1) glDeleteLists(sky_names[0], 3);
    else if (sky_kind == 2) sky_delete_buffers_fn(3, sky_names);
    if (want == 2) {
        sky_gen_buffers(3, sky_names);
        for (int k = 0; k < 3; k++) {   /* VertexBuffer.bufferData */
            sky_bind_buffer(SKY_ARRAY_BUFFER, sky_names[k]);
            sky_buffer_data(SKY_ARRAY_BUFFER, (ptrdiff_t)(sizeof(float) * 3 * (size_t)sky_count[k]), sky_verts[k], SKY_STATIC_DRAW);
        }
        sky_bind_buffer(SKY_ARRAY_BUFFER, 0);
    } else {
        GLuint base = glGenLists(3);
        for (int k = 0; k < 3; k++) {
            sky_names[k] = base + (GLuint)k;
            glNewList(sky_names[k], GL_COMPILE);
            glBegin(GL_QUADS);
            for (int i = 0; i < sky_count[k]; i++) glVertex3fv(&sky_verts[k][i * 3]);
            glEnd();
            glEndList();
        }
    }
    sky_kind = want;
}

/* renderSky's draw of one of them: bindBuffer, the vertex array at stride 12, drawArrays(GL_QUADS), unbind - or
 * glCallList */
static void sky_draw(int which) {
    if (sky_kind == 2) {
        sky_bind_buffer(SKY_ARRAY_BUFFER, sky_names[which]);
        glEnableClientState(GL_VERTEX_ARRAY);
        glVertexPointer(3, GL_FLOAT, 12, NULL);
        glDrawArrays(GL_QUADS, 0, sky_count[which]);
        sky_bind_buffer(SKY_ARRAY_BUFFER, 0);
        glDisableClientState(GL_VERTEX_ARRAY);
    } else if (sky_kind == 1) {
        glCallList(sky_names[which]);
    }
}

void rw_init(void) {
    for (int i = 0; i <= 15; i++) {
        float f = 1.0f - (float)i / 15.0f;
        light_brightness[i] = (1.0f - f) / (f * 3.0f + 1.0f);
    }
    jr_seed(&flicker_rand, 1234);
    fog_color1 = fog_color2 = 1.0f;
    sky_build();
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

/* ActiveRenderInfo.projectViewFromEntity: the view entity's position plus the ActiveRenderInfo.position of the last
 * camera setup, so the third-person camera behind the player counts */
static Vec3d view_point(Entity *e, float partial) {
    return v3d(e->prevPosX + (e->posX - e->prevPosX) * (double)partial + cam_off[0],
               e->prevPosY + (e->posY - e->prevPosY) * (double)partial + cam_off[1],
               e->prevPosZ + (e->posZ - e->prevPosZ) * (double)partial + cam_off[2]);
}

/* [luasys] a mod's fluid block (Forge's BlockFluidBase, a Lua one or the Forge layer's) at x, y, z: isWithinFluid -
 * the viewpoint below its surface (above it for a gas, its filled percentage negative) - as 1 / 0, with its
 * densityDir and getFluid().getColor(); -1 when the block is no such fluid (mods.h g_forge_fluid_hook op 2) */
static int mod_fluid_view(World *w, BState s, int x, int y, int z, double vy, int *dir, int *rgb) {
    const Block *b = bs_block(s);
    double info[3] = {0, 0, 0}, filled = 1.0;
    if (!(b->flags & BF_MOD_FLUID) || !g_forge_fluid_hook || !g_forge_fluid_hook(2, b, w, x, y, z, info)) return -1;
    g_forge_fluid_hook(0, b, w, x, y, z, &filled);
    *rgb = (int)info[0];
    *dir = (int)info[1];
    float f = (float)filled;
    return f < 0.0f ? vy > (double)((float)y + f + 1.0f) : vy < (double)((float)y + f);
}

/* [luasys] Forge's Block.getFogColor of the block at the viewpoint (ex, ey, ez): a mod's fluid block (BlockFluidBase)
 * gives its fluid's colour (0xRRGGBB) from within it; from beyond its surface the next block's answers
 * (pos.down(densityDir)) - another of its fluid's blocks, or a block whose material then stands in *m. -1: no fluid's
 * colour. EntityRenderer.updateFogColor's own GL-free half (tests/test_luafluid.c asks it). */
int rw_mod_fluid_fog(World *w, double ex, double ey, double ez, const Material **m) {
    int x = floor_i(ex), y = floor_i(ey), z = floor_i(ez), dir, rgb;
    for (int depth = 0; depth < 16; depth++) {
        BState s = world_get_state(w, x, y, z);
        int in = mod_fluid_view(w, s, x, y, z, ey, &dir, &rgb);
        if (in < 0) { if (depth && m) *m = blk_material(s); break; }
        if (in) return rgb & 0xFFFFFF;
        y -= dir;
    }
    return -1;
}

/* ActiveRenderInfo.getBlockStateAtEntityViewpoint: the block at the camera; a liquid's surface (BlockLiquid's height)
 * passed shows the block above, and Forge's Block.getStateAtViewpoint then answers - BlockFluidBase's the block
 * past its surface (pos.down(densityDir)) when the viewpoint is not within it */
static const Material *material_at_eyes(World *w, Entity *e, float partial) {
    Vec3d eye = view_point(e, partial);
    int x = floor_i(eye.x), y = floor_i(eye.y), z = floor_i(eye.z);
    BState s = world_get_state(w, x, y, z);
    const Material *m = blk_material(s);
    int dir, rgb, in = mod_fluid_view(w, s, x, y, z, eye.y, &dir, &rgb);
    if (in >= 0) return in ? m : blk_material(world_get_state(w, x, y - dir, z));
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
    /* UltraFPS "Lightmap": every n-th tick only (the flicker above still advances every tick); always without it */
    if (ultra_lightmap_due()) lightmap_needed = 1;
    /* past 32 (a mod's maximum, options.h) as at 32: vanilla's formula is a weight that reaches 1 there */
    float d = (float)(g_options.render_distance < 32 ? g_options.render_distance : 32) / 32.0f;
    /* World.getLightBrightness(new BlockPos(renderViewEntity)): the block at the feet, not the eyes */
    Entity *v = rw_view_entity(p);
    int light = world_get_light(w, floor_i(v->posX), floor_i(v->posY), floor_i(v->posZ), 1);
    float target = light_brightness[clampi(light, 0, 15)];
    fog_color2 = fog_color1;
    fog_color1 += (target * (1.0f - d) + d - fog_color1) * 0.1f;
    /* GuiBossOverlay.shouldDarkenSky fades the sky in over 20 ticks and out over 80 */
    boss_mod_prev = boss_mod;
    if (boss_flags & 1) {
        boss_mod += 0.05f;
        if (boss_mod > 1.0f) boss_mod = 1.0f;
    } else if (boss_mod > 0.0f) {
        boss_mod -= 0.0125f;
    }
    cloud_ticks++;
    render_damage_tick();   /* RenderGlobal.updateClouds */
    chunks_light_tick();    /* and its setLightUpdates pass */
    if (activation_ticks > 0 && --activation_ticks == 0) stack_free(&activation_item);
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
        if (boss_mod > 0.0f) {
            float f5 = boss_mod_prev + (boss_mod - boss_mod_prev) * partial;
            r = r * (1.0f - f5) + r * 0.7f * f5;
            g = g * (1.0f - f5) + g * 0.6f * f5;
            b = b * (1.0f - f5) + b * 0.6f * f5;
        }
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
        if (g_options.anaglyph) {   /* DynamicTexture.updateDynamicTexture -> TextureUtil.copyToBufferPos */
            uint32_t c = (uint32_t)tex_anaglyph_color(0xFF000000u | (uint32_t)lightmap_rgb[i * 3] << 16 |
                                                      (uint32_t)lightmap_rgb[i * 3 + 1] << 8 | lightmap_rgb[i * 3 + 2]);
            lightmap_rgb[i * 3] = (uint8_t)(c >> 16); lightmap_rgb[i * 3 + 1] = (uint8_t)(c >> 8); lightmap_rgb[i * 3 + 2] = (uint8_t)c;
        }
    }
    lightmap_needed = 0;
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

/* World.getSkyColor: a mod provider's own answer (WorldProvider.getSkyColor - Twilight Forest's fixed dusk blue),
 * which by default is the world's vanilla body below */
Vec3d rw_sky_color(World *w, Entity *e, float partial) {
    const ModSkyFrame *mf = mods_sky_frame(w->dimension, partial);
    if (mf) return v3d(mf->sky[0], mf->sky[1], mf->sky[2]);
    return rw_sky_color_body(w, e, partial);
}

/* World.getSkyColorBody */
Vec3d rw_sky_color_body(World *w, Entity *e, float partial) {
    float angle = world_get_celestial_angle(w, partial);
    float f = clampf(mh_cos(angle * ((float)M_PI * 2.0f)) * 2.0f + 0.5f, 0.0f, 1.0f);
    int x = floor_i(e->posX), y = floor_i(e->posY), z = floor_i(e->posZ);
    int biome = world_get_biome(w, x, z);
    float temp = gen_biome_temperature_at(biome, x, y, z);
    temp = clampf(temp / 3.0f, -1.0f, 1.0f);
    int c = hsv_to_rgb(0.62222224f - temp * 0.05f, 0.5f + temp * 0.1f, 1.0f);
    int own = gen_biome_sky_color(biome);   /* a Lua mod's biome's getSkyColorByTemp (luareg) */
    if (own >= 0) c = own;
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

/* ------------------------------------------------------------------ 3D anaglyph
 * EntityRenderer.renderWorld draws the world twice with "3D Anaglyph" on: pass 0 (cyan: green and blue written) and
 * pass 1 (red), each with its eye offset in the projection and the view; 2 is the one pass without it. The pass
 * number goes to setupCameraTransform, renderSky, renderClouds and renderHand, which turn the colours they draw
 * grey-red / cyan (the same mix as TextureUtil.anaglyphColor) in passes 0 and 1. */
static int rw_pass = 2;
void rw_set_anaglyph_pass(int pass) { rw_pass = pass; }
int  rw_anaglyph_pass(void) { return rw_pass; }

/* the colour mix of RenderGlobal.renderSky / renderClouds and EntityRenderer.updateFogColor */
static void anaglyph_rgb(float *r, float *g, float *b) {
    float nr = (*r * 30.0f + *g * 59.0f + *b * 11.0f) / 100.0f;
    float ng = (*r * 30.0f + *g * 70.0f) / 100.0f;
    float nb = (*r * 30.0f + *b * 70.0f) / 100.0f;
    *r = nr; *g = ng; *b = nb;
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

Vec3d rw_cloud_color_body(World *w, float partial) { return cloud_colour(w, partial); }

/* EntityRenderer.updateFogColor; sets glClearColor */
void rw_update_fog_color(World *w, Player *p, float partial) {
    Entity *e = rw_view_entity(p);
    float dist = 0.25f + 0.75f * (float)(g_options.render_distance < 32 ? g_options.render_distance : 32) / 32.0f;
    dist = 1.0f - (float)pow(dist, 0.25);   /* 0 at 32 and beyond (a mod's maximum): the fog's own colour */
    Vec3d sky = rw_sky_color(w, e, partial);
    float angle = world_get_celestial_angle(w, partial);
    int mod_fog = world_dimension_fog_color(w->dimension);
    const ModSkyFrame *mf = mods_sky_frame(w->dimension, partial);
    if (mf) {
        /* a mod provider's getFogColor(celestial angle, partial), asked this frame */
        fog_r = mf->fog[0]; fog_g = mf->fog[1]; fog_b = mf->fog[2];
    } else if (mod_fog >= 0) {
        /* a mod's WorldProvider.getFogColor override, read once when the dimension was registered */
        fog_r = (float)(mod_fog >> 16 & 255) / 255.0f; fog_g = (float)(mod_fog >> 8 & 255) / 255.0f; fog_b = (float)(mod_fog & 255) / 255.0f;
    } else if (w->dimension == -1) {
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
    if (g_options.render_distance >= 4 && (w->dimension == 0 || (mf && (mf->flags & MOD_SKY_SUNRISE)))) {
        double sx = mh_sin(angle * ((float)M_PI * 2.0f)) > 0.0f ? -1.0 : 1.0;
        Vec3d look = entity_look(e, partial);
        float dot = (float)(look.x * sx);
        if (dot < 0.0f) dot = 0.0f;
        float sr[4];
        int glow = mf ? 1 : sunrise_colors(angle, sr);
        if (mf) memcpy(sr, mf->sunrise, sizeof sr);   /* the provider's calcSunriseSunsetColors */
        if (dot > 0.0f && glow) {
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
    /* [luasys] Forge's Block.getFogColor of the block at the viewpoint: a mod's fluid block (BlockFluidBase) gives its
     * fluid's colour from within it, and from beyond its surface the next block's (pos.down(densityDir)) */
    Vec3d eye = view_point(e, partial);
    int fluid_rgb = rw_mod_fluid_fog(w, eye.x, eye.y, eye.z, &m);
    if (fluid_rgb >= 0) {
        fog_r = (float)(fluid_rgb >> 16 & 255) / 255.0f;
        fog_g = (float)(fluid_rgb >> 8 & 255) / 255.0f;
        fog_b = (float)(fluid_rgb & 255) / 255.0f;
    } else if (m == &MAT_WATER) {
        /* Respiration and Water Breathing lighten the underwater fog */
        float f4 = 0.0f;
        if (entity_is_living(e)) {
            f4 = (float)respiration_level(e) * 0.2f;
            if (entity_potion_amplifier(e, EFF_WATER_BREATHING) >= 0) f4 = f4 * 0.3f + 0.6f;
        }
        fog_r = 0.02f + f4; fog_g = 0.02f + f4; fog_b = 0.2f + f4;
    } else if (m == &MAT_LAVA) { fog_r = 0.6f; fog_g = 0.1f; fog_b = 0.0f; }
    float bright = fog_color2 + (fog_color1 - fog_color2) * partial;
    fog_r *= bright; fog_g *= bright; fog_b *= bright;
    /* WorldProvider.getVoidFogYFactor: 1.0 for superflat, 1/32 otherwise, in every dimension */
    double factor = mf ? (double)mf->void_fog_factor : !strcmp(w->info.generator_name, "flat") ? 1.0 : 0.03125;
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
    if (boss_mod > 0.0f) {   /* bossColorModifier darkens the fog like the lightmap */
        float f13 = boss_mod_prev + (boss_mod - boss_mod_prev) * partial;
        fog_r = fog_r * (1.0f - f13) + fog_r * 0.7f * f13;
        fog_g = fog_g * (1.0f - f13) + fog_g * 0.6f * f13;
        fog_b = fog_b * (1.0f - f13) + fog_b * 0.6f * f13;
    }
    if (entity_potion_amplifier(e, EFF_NIGHT_VISION) >= 0)
        apply_night_vision(&fog_r, &fog_g, &fog_b, night_vision_brightness(e, partial));
    if (g_options.anaglyph) anaglyph_rgb(&fog_r, &fog_g, &fog_b);   /* both passes' clear and fog colour */
    mods_sky_fog_colors(partial, &fog_r, &fog_g, &fog_b);   /* Forge's EntityViewRenderEvent.FogColors */
    glClearColor(fog_r, fog_g, fog_b, 0.0f);
}

/* EntityRenderer.setupFog's glFogi(GL_FOG_DISTANCE_MODE_NV, GL_EYE_RADIAL_NV) when the context has
 * GL_NV_fog_distance: fog by the true distance from the eye instead of the eye-plane depth. Vanilla sets it on the
 * linear branches only and never clears it, so once set it holds for every later fog mode too, as here. */
static void fog_radial(void) {
    if (gl_caps()->nv_fog_distance) glFogi(0x855A, 0x855B);
}

/* rw_render_clouds_check: the fog being set up is the clouds' (past render distance 32 it stays at 32's) */
static int g_fog_clouds;

/* EntityRenderer.setupFog (mode -1 = sky, 0 = terrain) */
void rw_setup_fog(World *w, Player *p, int mode, float partial) {
    GLfloat col[4] = {fog_r, fog_g, fog_b, 1.0f};
    glFogfv(GL_FOG_COLOR, col);
    glNormal3f(0.0f, -1.0f, 0.0f);
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    Entity *v = rw_view_entity(p);
    const Material *m = material_at_eyes(w, v, partial);
    float far_dist = (float)(g_options.render_distance * 16);
    /* Past render distance 32 (a mod's maximum, options.h) the sky and the clouds keep the fog they have at 32: it is
     * what blends renderSky's planes and the clouds' fixed extent into the horizon, and a farther fog would show their
     * edges. The terrain's fog goes out with the distance, and with the horizon's (render_lod.h) when it is drawn. */
    if (mode == -1 || g_fog_clouds) { if (far_dist > 512.0f) far_dist = 512.0f; }
    else if (g_lod_fog_far > far_dist) far_dist = g_lod_fog_far;
    float mod_density = mods_sky_fog_density(partial);   /* ForgeHooksClient.getFogDensity */
    if (mod_density >= 0.0f) {
        glFogi(GL_FOG_MODE, GL_EXP);
        glFogf(GL_FOG_DENSITY, mod_density);
    } else if (entity_potion_amplifier(v, EFF_BLINDNESS) >= 0) {
        /* blindness pulls a linear fog in to 5 blocks, fading out over the last second */
        float f2 = 5.0f;
        int n2 = entity_potion_duration(v, EFF_BLINDNESS);
        if (n2 < 20) f2 = 5.0f + (far_dist - 5.0f) * (1.0f - (float)n2 / 20.0f);
        glFogi(GL_FOG_MODE, GL_LINEAR);
        if (mode == -1) { glFogf(GL_FOG_START, 0.0f); glFogf(GL_FOG_END, f2 * 0.8f); }
        else { glFogf(GL_FOG_START, f2 * 0.25f); glFogf(GL_FOG_END, f2); }
        fog_radial();
    } else if (m == &MAT_WATER) {
        glFogi(GL_FOG_MODE, GL_EXP);
        if (!entity_is_living(v)) glFogf(GL_FOG_DENSITY, 0.1f);
        else if (entity_potion_amplifier(v, EFF_WATER_BREATHING) >= 0) glFogf(GL_FOG_DENSITY, 0.01f);
        else glFogf(GL_FOG_DENSITY, 0.1f - (float)respiration_level(v) * 0.03f);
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
        fog_radial();
        /* WorldProvider.doesXZShowFog (the Nether) or GuiBossOverlay.shouldCreateFog (the dragon fight) */
        if (w->dimension == -1 || (boss_flags & 4)) {
            glFogf(GL_FOG_START, far_dist * 0.05f);
            glFogf(GL_FOG_END, (far_dist < 192.0f ? far_dist : 192.0f) * 0.5f);
        }
        mods_sky_fog_render(mode, far_dist, partial);   /* ForgeHooksClient.onFogRender */
        /* UltraFPS "Fog: OFF": the distance fog of the terrain pass starts beyond the far plane, so it never shows
         * (the sky's own fog, which blends the sky dome into the horizon, and the fogs of water, lava and
         * blindness stay - those tell the player something) */
        if (mode != -1 && !UF_ON(fog)) {
            glFogf(GL_FOG_START, far_dist * 4.0f);
            glFogf(GL_FOG_END, far_dist * 5.0f);
        }
    }
    glEnable(GL_FOG);
}

/* ------------------------------------------------------------------ camera */
/* [luaevents] the mods' EntityViewRenderEvent.CameraSetup and FOVModifier (mods.h; mods.c sets them, NULL without mods) */
void  (*g_rw_camera_hook)(float partial, float *yaw, float *pitch, float *roll);
float (*g_rw_fov_hook)(float partial, float fov);
/* [bodies] a rider's camera (mod_lua_body.c): the view's yaw, pitch and roll and the third person distance for a view
 * entity that rides; 1 when it set them. NULL without a Lua body type. */
int (*g_rw_rider_camera_hook)(struct Entity *view, float partial, float *yaw, float *pitch, float *roll, double *dist);
static float fov_modifier_hand = 1.0f, fov_modifier_hand_prev = 1.0f;

/* AbstractClientPlayer.getFovModifier */
static float fov_modifier(Player *p) {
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
    /* Forge's last line: ForgeHooksClient.getOffsetFOV(this, f) - FOVUpdateEvent's newfov */
    return mods_event_fov_update(&p->e, f);
}

/* EntityRenderer.updateFovModifierHand: the render view entity's modifier when it is a player, else 1 */
void rw_update_fov(Player *p) {
    Player *vp = entity_as_player(p, rw_view_entity(p));
    float f = vp ? fov_modifier(vp) : 1.0f;
    fov_modifier_hand_prev = fov_modifier_hand;
    fov_modifier_hand += (f - fov_modifier_hand) * 0.5f;
    if (fov_modifier_hand > 1.5f) fov_modifier_hand = 1.5f;
    if (fov_modifier_hand < 0.1f) fov_modifier_hand = 0.1f;
}

/* EntityRenderer.getFOVModifier: the render view entity's death zoom and the underwater narrowing */
float rw_fov(World *w, Player *p, float partial, int use_setting) {
    Entity *v = rw_view_entity(p);
    float fov = 70.0f;
    if (use_setting) {
        fov = options_fov_degrees(&g_options);
        fov *= fov_modifier_hand_prev + (fov_modifier_hand - fov_modifier_hand_prev) * partial;
    }
    if (entity_is_living(v) && v->health <= 0.0f) {
        float t = (float)v->deathTime + partial;
        fov /= (1.0f - 500.0f / (t + 500.0f)) * 2.0f + 1.0f;
    }
    if (material_at_eyes(w, v, partial) == &MAT_WATER) fov = fov * 60.0f / 70.0f;
    if (g_rw_fov_hook) fov = g_rw_fov_hook(partial, fov);   /* [luaevents] ForgeHooksClient.getFOVModifier */
    return fov;
}

/* EntityRenderer.hurtCameraEffect for the render view entity (living entities only) */
void rw_hurt_camera(Player *p, float partial) {
    Entity *e = rw_view_entity(p);
    if (!entity_is_living(e)) return;
    float hurt = (float)e->hurtTime - partial;
    if (e->health <= 0.0f) glRotatef(40.0f - 8000.0f / ((float)e->deathTime + partial + 200.0f), 0.0f, 0.0f, 1.0f);
    if (hurt < 0.0f || e->maxHurtTime <= 0) return;
    hurt /= (float)e->maxHurtTime;
    hurt = mh_sin(hurt * hurt * hurt * hurt * (float)M_PI);
    glRotatef(-e->attackedAtYaw, 0.0f, 1.0f, 0.0f);
    glRotatef(-hurt * 14.0f, 0.0f, 0.0f, 1.0f);
    glRotatef(e->attackedAtYaw, 0.0f, 1.0f, 0.0f);
}

/* EntityRenderer.applyBobbing: only when the render view entity is a player */
void rw_apply_bobbing(Player *p, float partial) {
    Entity *e = rw_view_entity(p);
    Player *vp = entity_as_player(p, e);
    if (!vp) return;
    float dw = e->distanceWalkedModified - e->prevDistanceWalkedModified;
    float walked = -(e->distanceWalkedModified + dw * partial);
    float cy = vp->prev_camera_yaw + (vp->camera_yaw - vp->prev_camera_yaw) * partial;
    float cp = e->prevCameraPitch + (e->cameraPitch - e->prevCameraPitch) * partial;
    glTranslatef(mh_sin(walked * (float)M_PI) * cy * 0.5f, -fabsf(mh_cos(walked * (float)M_PI) * cy), 0.0f);
    glRotatef(mh_sin(walked * (float)M_PI) * cy * 3.0f, 0.0f, 0.0f, 1.0f);
    glRotatef(fabsf(mh_cos(walked * (float)M_PI - 0.2f) * cy) * 5.0f, 1.0f, 0.0f, 0.0f);
    glRotatef(cp, 1.0f, 0.0f, 0.0f);
}

/* 4x4 column-major inverse (GLU's __gluInvertMatrix); 0 when singular */
static int invert4(const double m[16], double out[16]) {
    double inv[16];
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    double det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (det == 0.0) return 0;
    for (int i = 0; i < 16; i++) out[i] = inv[i] / det;
    return 1;
}

/* ActiveRenderInfo.updateRenderInfo: gluUnProject of the viewport centre (integer halves) at window depth 0 */
static void update_render_info(void) {
    GLfloat mv[16], pr[16];
    GLint vp[4];
    glGetFloatv(GL_MODELVIEW_MATRIX, mv);
    glGetFloatv(GL_PROJECTION_MATRIX, pr);
    glGetIntegerv(GL_VIEWPORT, vp);
    double m[16], inv[16];
    for (int c = 0; c < 4; c++)
        for (int r = 0; r < 4; r++) {
            double s = 0.0;
            for (int k = 0; k < 4; k++) s += (double)pr[k * 4 + r] * (double)mv[c * 4 + k];
            m[c * 4 + r] = s;
        }
    if (!invert4(m, inv) || vp[2] <= 0 || vp[3] <= 0) return;
    double wx = (double)((vp[0] + vp[2]) / 2), wy = (double)((vp[1] + vp[3]) / 2);
    double in[4] = {(wx - vp[0]) / vp[2] * 2.0 - 1.0, (wy - vp[1]) / vp[3] * 2.0 - 1.0, -1.0, 1.0}, out[4];
    for (int r = 0; r < 4; r++) out[r] = inv[r] * in[0] + inv[4 + r] * in[1] + inv[8 + r] * in[2] + inv[12 + r] * in[3];
    if (out[3] == 0.0) return;
    cam_off[0] = (float)(out[0] / out[3]);
    cam_off[1] = (float)(out[1] / out[3]);
    cam_off[2] = (float)(out[2] / out[3]);
}

/* EntityRenderer.setupCameraTransform + orientCamera for the render view entity */
void rw_setup_camera(World *w, Player *p, float partial, int width, int height) {
    Entity *e = rw_view_entity(p);
    Player *vp = entity_as_player(p, e);
    float far_dist = (float)(g_options.render_distance * 16);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    if (g_options.anaglyph) glTranslatef((float)(-(rw_pass * 2 - 1)) * 0.07f, 0.0f, 0.0f);   /* the eye's offset */
    {
        float fov = rw_fov(w, p, partial, 1);
        float aspect = (float)width / (float)(height > 0 ? height : 1);
        double zn = 0.05, zf = far_dist * sqrt(2.0);
        double top = zn * tan(fov * M_PI / 360.0);
        glFrustum(-top * aspect, top * aspect, -top, top, zn, zf);
    }
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    if (g_options.anaglyph) glTranslatef((float)(rw_pass * 2 - 1) * 0.1f, 0.0f, 0.0f);
    rw_hurt_camera(p, partial);
    if (g_options.bob_view) rw_apply_bobbing(p, partial);   /* applyBobbing runs in every camera mode */
    /* nether portal / nausea warp (the local player's): a squash along a rotating (0,1,1) axis, faster (20 vs 7
     * deg/tick) in a portal */
    float portal = p->prev_time_in_portal + (p->time_in_portal - p->prev_time_in_portal) * partial;
    if (portal > 0.0f) {
        int speed = entity_potion_amplifier(&p->e, EFF_NAUSEA) >= 0 ? 7 : 20;
        float f4 = 5.0f / (portal * portal + 5.0f) - portal * 0.04f;
        f4 *= f4;
        float ang = ((float)cloud_ticks + partial) * (float)speed;
        glRotatef(ang, 0.0f, 1.0f, 1.0f);
        glScalef(1.0f / f4, 1.0f, 1.0f);
        glRotatef(-ang, 0.0f, 1.0f, 1.0f);
    }
    /* orientCamera */
    float eye = entity_get_eye_height(e);
    float region_roll = g_rw_roll_hook && !g_rw_view_proxy ? g_rw_roll_hook(p, partial, &eye) : 0.0f;   /* portal.h */
    float yaw = e->prevRotationYaw + (e->rotationYaw - e->prevRotationYaw) * partial;
    float pitch = e->prevRotationPitch + (e->rotationPitch - e->prevRotationPitch) * partial;
    /* EntityAnimal cameras (spectating a cow) turn with the head */
    if (e->type && (e->type->flags & ETF_ANIMAL))
        yaw = e->prevRotationYawHead + (e->rotationYawHead - e->prevRotationYawHead) * partial;
    int sleeping = vp && vp->sleeping;
    float rider_roll = 0.0f;
    double rider_dist = 4.0;
    int rider = !sleeping && e->riding && g_rw_rider_camera_hook &&
                g_rw_rider_camera_hook(e, partial, &yaw, &pitch, &rider_roll, &rider_dist);
    if (sleeping) {
        eye += 1.0f;
        glTranslatef(0.0f, 0.3f, 0.0f);
        BState s = world_get_state(w, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ));
        if (BS_ID(s) == ID_BED) glRotatef((float)(hf_to_horizontal_index(bs_get(s, &PROP_HFACING)) * 90), 0.0f, 1.0f, 0.0f);
        /* the yaw/pitch turned here are undone by the unconditional rotation below, leaving only the bed's - unless
         * a CameraSetup handler changes that rotation ([luagui]: Forge posts it in bed too), so with a handler both
         * are made */
        if (g_rw_camera_hook) {
            glRotatef(e->prevRotationYaw + (e->rotationYaw - e->prevRotationYaw) * partial + 180.0f, 0.0f, -1.0f, 0.0f);
            glRotatef(e->prevRotationPitch + (e->rotationPitch - e->prevRotationPitch) * partial, -1.0f, 0.0f, 0.0f);
        }
    } else if (g_options.third_person_view > 0) {
        double dist = rider ? rider_dist : 4.0;
        float ya = rider ? yaw : e->rotationYaw, pa = rider ? pitch : e->rotationPitch;
        if (g_options.third_person_view == 2) pa += 180.0f;
        Vec3d c = v3d(e->prevPosX + (e->posX - e->prevPosX) * (double)partial,
                      e->prevPosY + (e->posY - e->prevPosY) * (double)partial + (double)eye,
                      e->prevPosZ + (e->posZ - e->prevPosZ) * (double)partial);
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
        if (rider) {
            /* [bodies] straight back along the rider's view (in front of it for the front view) */
            glTranslatef(0.0f, 0.0f, (float)(g_options.third_person_view == 2 ? dist : -dist));
        } else {
            glRotatef(e->rotationPitch - pa, 1.0f, 0.0f, 0.0f);
            glRotatef(e->rotationYaw - ya, 0.0f, 1.0f, 0.0f);
            glTranslatef(0.0f, 0.0f, (float)-dist);
            glRotatef(ya - e->rotationYaw, 0.0f, 1.0f, 0.0f);
            glRotatef(pa - e->rotationPitch, 1.0f, 0.0f, 0.0f);
        }
    } else {
        glTranslatef(0.0f, 0.0f, 0.05f);
    }
    if (!sleeping || g_rw_camera_hook) {
        /* [luaevents] Forge's orientCamera posts EntityViewRenderEvent.CameraSetup with the yaw (+180), the pitch and
         * a roll of 0, and turns by what the handlers left: roll, then pitch, then yaw (asleep too: [luagui]) */
        float cyaw = yaw + 180.0f, cpitch = pitch, croll = rider_roll;
        croll += region_roll;   /* portal.h: a gravity region's roll (0 without one) */
        if (g_rw_camera_hook) g_rw_camera_hook(partial, &cyaw, &cpitch, &croll);
        if (croll != 0.0f) glRotatef(croll, 0.0f, 0.0f, 1.0f);
        glRotatef(cpitch, 1.0f, 0.0f, 0.0f);
        glRotatef(cyaw, 0.0f, 1.0f, 0.0f);
    }
    glTranslatef(0.0f, -eye, 0.0f);
    if (g_rw_camera_override) g_rw_camera_override();   /* render_portal.c: the view through a portal */
    update_render_info();
}

/* The eye offset rw_setup_camera applies with its final glTranslatef(0, -eye, 0). rw_view_pos returns the feet, so
 * anything that needs getPositionEyes (the chunk face-group test) adds this. */
float rw_camera_eye_height(Player *p, float partial) {
    (void)partial;
    Entity *e = rw_view_entity(p);
    float eye = entity_get_eye_height(e);
    if (g_rw_roll_hook && !g_rw_view_proxy) g_rw_roll_hook(p, partial, &eye);   /* portal.h: upside down */
    Player *vp = entity_as_player(p, e);
    if (vp && vp->sleeping) eye += 1.0f;   /* the sleeping camera is raised the same way */
    return eye;
}

/* the render view entity's interpolated position (RenderGlobal / renderWorldPass camera, the world origin of every
 * camera-relative draw) */
void rw_view_pos(Player *p, float partial, double *x, double *y, double *z) {
    Entity *e = rw_view_entity(p);
    *x = e->lastTickPosX + (e->posX - e->lastTickPosX) * (double)partial;
    *y = e->lastTickPosY + (e->posY - e->lastTickPosY) * (double)partial;
    *z = e->lastTickPosZ + (e->posZ - e->lastTickPosZ) * (double)partial;
}
/* ------------------------------------------------------------------ DebugRenderer
 * F3 + G toggles DebugRendererChunkBorder: the player's chunk column with its corners (blue, 2 px), every other block
 * and every 2 blocks of height (yellow) and the neighbouring chunks' corner posts (red); a line strip whose connecting
 * segments have alpha 0 and fall to the alpha test (blending is off). Not shown with reduced debug info.
 *
 * The other six views - DebugRendererPathfinding, Water, HeightMap, CollisionBox, NeighborsUpdate and SolidFace -
 * have private switches in 1.12.2 that no key, command or option sets: a player never sees them. They are here as
 * vanilla draws them, for developers, switched on by SC_DEBUG_RENDER / --debug-render (a comma list of pathfinding,
 * water, heightmap, collision, neighbors, solidface, or all), which changes nothing else. Pathfinding draws what the
 * client was sent: NetHandlerPlayClient reads MC|DebugPath whether the view is on or not (MC|DebugNeighborsUpdate is
 * longer than a channel name may be, so it never arrives; no vanilla server sends either). With those two on, the server
 * also hands its own over - each path a mob's navigator takes (PathNavigate.setPath) and each block a neighbour
 * update reaches (World.neighborChanged) - which vanilla 1.12.2 has no code for: that feed is SlopCraft's. */
static int debug_chunk_borders;

int rw_toggle_chunk_borders(void) { debug_chunk_borders = !debug_chunk_borders; return debug_chunk_borders; }

/* Minecraft.isReducedDebug */
int rw_reduced_debug(World *w) {
    if (g_options.reduced_debug_info) return 1;
    if (net_active()) return g_net.reduced_debug;
    return w && gamerule_int(w, "reducedDebugInfo", 0);
}

static void cv(double x, double y, double z, float r, float g, float b, float a) { glColor4f(r, g, b, a); glVertex3d(x, y, z); }

enum { DBG_PATHFINDING = 1, DBG_WATER = 2, DBG_HEIGHTMAP = 4, DBG_COLLISION = 8, DBG_NEIGHBORS = 16, DBG_SOLIDFACE = 32 };
static int debug_views;   /* the DebugRenderer's six private switches */

/* the integrated server's feeds (pathfinding.c, world.c): set only while the view that draws them is on */
extern void (*g_debug_path_hook)(Entity *e, const Path *path, float max_distance);
extern void (*g_debug_neighbor_hook)(World *w, int x, int y, int z);

/* DebugRendererPathfinding.pathMap / pathMaxDistance / creationMap, and DebugRendererNeighborsUpdate.lastUpdate. The
 * server's thread adds to them in single player, so both are behind one lock. */
#define DBG_PATHS 128
typedef struct {
    int used, entity;
    float max_distance;
    double created_ms;          /* System.currentTimeMillis at addPath */
    NetDebugPath p;             /* owned copies of the arrays */
} DbgPath;
static DbgPath dbg_paths[DBG_PATHS];
#define DBG_UPDATES 4096
typedef struct { int64_t time; int x, y, z, count; } DbgUpdate;
static DbgUpdate dbg_updates[DBG_UPDATES];
static int dbg_update_count;
static ScMutex dbg_lock;
static int dbg_lock_ready;

static NetPathPoint *dbg_copy_points(const NetPathPoint *src, int n) {
    if (n <= 0 || !src) return NULL;
    NetPathPoint *d = xmalloc(sizeof *d * (size_t)n);
    memcpy(d, src, sizeof *d * (size_t)n);
    return d;
}

static void dbg_free_path(DbgPath *dp) {
    free(dp->p.pts);
    free(dp->p.open);
    free(dp->p.closed);
    memset(dp, 0, sizeof *dp);
}

/* DebugRendererPathfinding.addPath: the entity's path replaced, its time restarted */
static void rw_debug_add_path(int entity, float max_distance, const NetDebugPath *path) {
    if (!dbg_lock_ready || !path) return;
    sc_mutex_lock(&dbg_lock);
    DbgPath *slot = NULL, *free_slot = NULL, *oldest = NULL;
    for (int i = 0; i < DBG_PATHS; i++) {
        DbgPath *dp = &dbg_paths[i];
        if (dp->used && dp->entity == entity) { slot = dp; break; }
        if (!dp->used && !free_slot) free_slot = dp;
        if (dp->used && (!oldest || dp->created_ms < oldest->created_ms)) oldest = dp;
    }
    if (!slot) slot = free_slot ? free_slot : oldest;   /* (a bound vanilla's HashMap does not have) */
    dbg_free_path(slot);
    slot->used = 1;
    slot->entity = entity;
    slot->max_distance = max_distance;
    slot->created_ms = plat_time() * 1000.0;
    slot->p = *path;
    slot->p.pts = dbg_copy_points(path->pts, path->npts);
    slot->p.open = dbg_copy_points(path->open, path->nopen);
    slot->p.closed = dbg_copy_points(path->closed, path->nclosed);
    sc_mutex_unlock(&dbg_lock);
}

/* DebugRendererNeighborsUpdate.addUpdate: one more update of the block at that world time */
static void rw_debug_add_neighbor_update(int64_t time, int x, int y, int z) {
    if (!dbg_lock_ready) return;
    sc_mutex_lock(&dbg_lock);
    int found = 0;
    for (int i = dbg_update_count - 1; i >= 0 && !found; i--) {
        DbgUpdate *u = &dbg_updates[i];
        if (u->time == time && u->x == x && u->y == y && u->z == z) { u->count++; found = 1; }
    }
    if (!found) {
        /* a full table drops its oldest entry, which the 200-tick expiry would drop soon anyway */
        if (dbg_update_count == DBG_UPDATES) {
            int o = 0;
            for (int k = 1; k < dbg_update_count; k++) if (dbg_updates[k].time < dbg_updates[o].time) o = k;
            dbg_updates[o] = dbg_updates[--dbg_update_count];
        }
        dbg_updates[dbg_update_count++] = (DbgUpdate){time, x, y, z, 1};
    }
    sc_mutex_unlock(&dbg_lock);
}

static void dbg_hook_path(Game *g, int entity, float max_distance, const NetDebugPath *path) {
    (void)g;
    rw_debug_add_path(entity, max_distance, path);
}
static void dbg_hook_neighbor(Game *g, int64_t time, int x, int y, int z) { (void)g; rw_debug_add_neighbor_update(time, x, y, z); }

/* the integrated server's own paths: what MC|DebugPath would carry for them, from the server's thread. A server
 * Path has no open or closed set (vanilla's stay empty until Path.read fills them); each point's node type and cost
 * malus are the entity's own at that block, which is what its path finder gave the PathPoint. */
static void dbg_server_path(Entity *e, const Path *path, float max_distance) {
    if (!e || !e->world || e->world->is_remote || !path || path->count <= 0) return;
    NetDebugPath p;
    memset(&p, 0, sizeof p);
    int count = path->count;
    NetPathPoint *pts = xcalloc((size_t)count, sizeof *pts);
    for (int i = 0; i < count; i++) {
        PathNodeType t = nav_node_type_at(e, path->pts[i].x, path->pts[i].y, path->pts[i].z);
        pts[i] = (NetPathPoint){path->pts[i].x, path->pts[i].y, path->pts[i].z, path_priority(e, t), (int)t};
    }
    p.pts = pts;
    p.npts = path->length < count ? path->length : count;   /* getCurrentPathLength */
    p.index = path->index;
    p.target = pts[count - 1];                              /* Path.getTarget: the last point */
    rw_debug_add_path(e->id, max_distance, &p);
    free(pts);
}

static void dbg_server_neighbor(World *w, int x, int y, int z) {
    if (!w || w->is_remote) return;
    rw_debug_add_neighbor_update(w->info.total_time, x, y, z);
}

/* SC_DEBUG_RENDER / --debug-render: which of the six views are on */
void rw_debug_render_init(const char *spec) {
    if (!dbg_lock_ready) { sc_mutex_init(&dbg_lock); dbg_lock_ready = 1; }
    g_net_hooks.debug_path = dbg_hook_path;
    g_net_hooks.debug_neighbor_update = dbg_hook_neighbor;
    if (!spec || !*spec) return;
    static const struct { const char *name; int bit; } NAMES[] = {
        {"pathfinding", DBG_PATHFINDING}, {"water", DBG_WATER}, {"heightmap", DBG_HEIGHTMAP},
        {"collision", DBG_COLLISION}, {"neighbors", DBG_NEIGHBORS}, {"solidface", DBG_SOLIDFACE}, {"all", 63}};
    char buf[256];
    snprintf(buf, sizeof buf, "%s", spec);
    for (char *tok = strtok(buf, ", "); tok; tok = strtok(NULL, ", ")) {
        int found = 0;
        for (size_t i = 0; i < sizeof NAMES / sizeof NAMES[0]; i++)
            if (!strcmp(tok, NAMES[i].name)) { debug_views |= NAMES[i].bit; found = 1; }
        if (!found) log_warn("debug render: unknown view \"%s\" (pathfinding, water, heightmap, collision, neighbors, solidface, all)", tok);
    }
    if (debug_views) log_info("debug render: views 0x%02x on (DebugRenderer's developer switches)", debug_views);
    g_debug_path_hook = (debug_views & DBG_PATHFINDING) ? dbg_server_path : NULL;
    g_debug_neighbor_hook = (debug_views & DBG_NEIGHBORS) ? dbg_server_neighbor : NULL;
}

/* RenderGlobal.addChainedFilledBoxVertices, inside a GL_TRIANGLE_STRIP */
static void dbg_chained_box(double x0, double y0, double z0, double x1, double y1, double z1, float r, float g, float b, float a) {
    static const signed char V[30][3] = {{0,0,0},{0,0,0},{0,0,0},{0,0,1},{0,1,0},{0,1,1},{0,1,1},{0,0,1},{1,1,1},{1,0,1},
                                         {1,0,1},{1,0,0},{1,1,1},{1,1,0},{1,1,0},{1,0,0},{0,1,0},{0,0,0},{0,0,0},{1,0,0},
                                         {0,0,1},{1,0,1},{1,0,1},{0,1,0},{0,1,0},{0,1,1},{1,1,0},{1,1,1},{1,1,1},{1,1,1}};
    glColor4f(r, g, b, a);
    for (int i = 0; i < 30; i++) glVertex3d(V[i][0] ? x1 : x0, V[i][1] ? y1 : y0, V[i][2] ? z1 : z0);
}

/* RenderGlobal.renderFilledBox: one strip of its own */
static void dbg_filled_box(AABB bb, float r, float g, float b, float a) {
    glBegin(GL_TRIANGLE_STRIP);
    dbg_chained_box(bb.minX, bb.minY, bb.minZ, bb.maxX, bb.maxY, bb.maxZ, r, g, b, a);
    glEnd();
}

/* RenderGlobal.drawSelectionBoundingBox: drawBoundingBox's line strip, its joins at alpha 0 */
static void dbg_outline_box(AABB bb, float r, float g, float b, float a) {
    double x0 = bb.minX, y0 = bb.minY, z0 = bb.minZ, x1 = bb.maxX, y1 = bb.maxY, z1 = bb.maxZ;
    glBegin(GL_LINE_STRIP);
    cv(x0, y0, z0, r, g, b, 0.0f); cv(x0, y0, z0, r, g, b, a); cv(x1, y0, z0, r, g, b, a); cv(x1, y0, z1, r, g, b, a);
    cv(x0, y0, z1, r, g, b, a); cv(x0, y0, z0, r, g, b, a); cv(x0, y1, z0, r, g, b, a); cv(x1, y1, z0, r, g, b, a);
    cv(x1, y1, z1, r, g, b, a); cv(x0, y1, z1, r, g, b, a); cv(x0, y1, z0, r, g, b, a); cv(x0, y1, z1, r, g, b, 0.0f);
    cv(x0, y0, z1, r, g, b, a); cv(x1, y1, z1, r, g, b, 0.0f); cv(x1, y0, z1, r, g, b, a); cv(x1, y1, z0, r, g, b, 0.0f);
    cv(x1, y0, z0, r, g, b, a); cv(x1, y0, z0, r, g, b, 0.0f);
    glEnd();
}

/* DebugRenderer.renderDebugText(text, x, y, z, partialTicks, color): facing the camera, 0.02 a pixel, no shadow */
static void dbg_text(Player *p, const char *text, double x, double y, double z, float partial, uint32_t color) {
    Entity *e = &p->e;
    double px = e->lastTickPosX + (e->posX - e->lastTickPosX) * partial;
    double py = e->lastTickPosY + (e->posY - e->lastTickPosY) * partial;
    double pz = e->lastTickPosZ + (e->posZ - e->lastTickPosZ) * partial;
    glPushMatrix();
    glTranslatef((float)(x - px), (float)(y - py) + 0.07f, (float)(z - pz));
    glNormal3f(0.0f, 1.0f, 0.0f);
    glScalef(0.02f, -0.02f, 0.02f);
    glRotatef(-g_rm.player_view_y, 0.0f, 1.0f, 0.0f);
    glRotatef((float)(g_options.third_person_view == 2 ? 1 : -1) * g_rm.player_view_x, 1.0f, 0.0f, 0.0f);
    glDisable(GL_LIGHTING);
    glEnable(GL_TEXTURE_2D);
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
    glScalef(-1.0f, 1.0f, 1.0f);
    font_draw(text, (float)(-font_width(text) / 2), 0.0f, color);
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    glPopMatrix();
}

static const char *const PATH_NODE_NAMES[17] = {
    "BLOCKED", "OPEN", "WALKABLE", "TRAPDOOR", "FENCE", "LAVA", "WATER", "RAIL", "DANGER_FIRE", "DAMAGE_FIRE",
    "DANGER_CACTUS", "DAMAGE_CACTUS", "DANGER_OTHER", "DAMAGE_OTHER", "DOOR_OPEN", "DOOR_WOOD_CLOSED", "DOOR_IRON_CLOSED"};

/* DebugRendererPathfinding.addDistanceToPlayer: the Manhattan distance to the player */
static float dbg_path_dist(const Entity *e, const NetPathPoint *pt) {
    return (float)(fabs((double)pt->x - e->posX) + fabs((double)pt->y - e->posY) + fabs((double)pt->z - e->posZ));
}

static void dbg_point_texts(Player *p, const NetPathPoint *pts, int n, float partial, uint32_t color) {
    for (int i = 0; i < n; i++) {
        if (dbg_path_dist(&p->e, &pts[i]) > 40.0f) continue;
        char s[32];
        dbg_text(p, PATH_NODE_NAMES[pts[i].node_type], pts[i].x + 0.5, pts[i].y + 0.75, pts[i].z + 0.5, partial, color);
        snprintf(s, sizeof s, "%.2f", pts[i].cost_malus);
        dbg_text(p, s, pts[i].x + 0.5, pts[i].y + 0.25, pts[i].z + 0.5, partial, color);
    }
}

static void dbg_render_pathfinding(Player *p, float partial) {
    sc_mutex_lock(&dbg_lock);
    int any = 0;
    for (int i = 0; i < DBG_PATHS; i++) any |= dbg_paths[i].used;
    if (!any) { sc_mutex_unlock(&dbg_lock); return; }
    double now = plat_time() * 1000.0;
    Entity *e = &p->e;
    double xo = e->lastTickPosX + (e->posX - e->lastTickPosX) * partial;
    double yo = e->lastTickPosY + (e->posY - e->lastTickPosY) * partial;
    double zo = e->lastTickPosZ + (e->posZ - e->lastTickPosZ) * partial;
    glPushMatrix();
    glEnable(GL_BLEND);
    gl_blend_func_separate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ZERO);
    glColor4f(0.0f, 1.0f, 0.0f, 0.75f);
    glDisable(GL_TEXTURE_2D);
    glLineWidth(6.0f);
    for (int k = 0; k < DBG_PATHS; k++) {
        DbgPath *dp = &dbg_paths[k];
        if (!dp->used) continue;
        const NetDebugPath *path = &dp->p;
        float f2 = dp->max_distance;
        /* renderPathLine: a line strip through the points' centres, the first black, the rest along the hue */
        glBegin(GL_LINE_STRIP);
        for (int i = 0; i < path->npts; i++) {
            const NetPathPoint *pt = &path->pts[i];
            if (dbg_path_dist(e, pt) > 40.0f) continue;
            int c = i == 0 ? 0 : hsv_to_rgb((float)i / (float)path->npts * 0.33f, 0.9f, 0.9f);
            glColor4ub((GLubyte)(c >> 16 & 255), (GLubyte)(c >> 8 & 255), (GLubyte)(c & 255), 255);
            glVertex3d(pt->x - xo + 0.5, pt->y - yo + 0.5, pt->z - zo + 0.5);
        }
        glEnd();
        const NetPathPoint *t = &path->target;
        if (dbg_path_dist(e, t) > 40.0f) continue;
        dbg_filled_box((AABB){(float)t->x + 0.25f - xo, (float)t->y + 0.25f - yo, t->z + 0.25 - zo,
                              (float)t->x + 0.75f - xo, (float)t->y + 0.75f - yo, (float)t->z + 0.75f - zo}, 0.0f, 1.0f, 0.0f, 0.5f);
        for (int i = 0; i < path->npts; i++) {
            const NetPathPoint *pt = &path->pts[i];
            if (dbg_path_dist(e, pt) > 40.0f) continue;
            float cur = i == path->index ? 1.0f : 0.0f;
            dbg_filled_box((AABB){(float)pt->x + 0.5f - f2 - xo, (float)pt->y + 0.01f * (float)i - yo, (float)pt->z + 0.5f - f2 - zo,
                                  (float)pt->x + 0.5f + f2 - xo, (float)pt->y + 0.25f + 0.01f * (float)i - yo, (float)pt->z + 0.5f + f2 - zo},
                           cur, 0.0f, 1.0f - cur, 0.5f);
        }
    }
    for (int k = 0; k < DBG_PATHS; k++) {
        DbgPath *dp = &dbg_paths[k];
        if (!dp->used) continue;
        dbg_point_texts(p, dp->p.closed, dp->p.nclosed, partial, 0xFFFF0000u);   /* -65536 */
        dbg_point_texts(p, dp->p.open, dp->p.nopen, partial, 0xFF0000FFu);       /* -16776961 */
        dbg_point_texts(p, dp->p.pts, dp->p.npts, partial, 0xFFFFFFFFu);         /* -1 */
    }
    for (int k = 0; k < DBG_PATHS; k++)   /* creationMap: a path goes 20 seconds after it came */
        if (dbg_paths[k].used && now - dbg_paths[k].created_ms > 20000.0) dbg_free_path(&dbg_paths[k]);
    sc_mutex_unlock(&dbg_lock);
    glEnable(GL_TEXTURE_2D);
    glDisable(GL_BLEND);
    glPopMatrix();
}

static void dbg_render_water(World *w, Player *p, float partial) {
    Entity *e = &p->e;
    double xo = e->lastTickPosX + (e->posX - e->lastTickPosX) * partial;
    double yo = e->lastTickPosY + (e->posY - e->lastTickPosY) * partial;
    double zo = e->lastTickPosZ + (e->posZ - e->lastTickPosZ) * partial;
    int bx = floor_i(e->posX), by = floor_i(e->posY + 0.5), bz = floor_i(e->posZ);   /* Entity.getPosition */
    glEnable(GL_BLEND);
    gl_blend_func_separate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ZERO);
    glColor4f(0.0f, 1.0f, 0.0f, 0.75f);
    glDisable(GL_TEXTURE_2D);
    glLineWidth(6.0f);
    for (int pass = 0; pass < 2; pass++)   /* BlockPos.getAllInBox: x fastest, then y, then z */
        for (int z = bz - 10; z <= bz + 10; z++)
            for (int y = by - 10; y <= by + 10; y++)
                for (int x = bx - 10; x <= bx + 10; x++) {
                    BState s = world_get_state(w, x, y, z);
                    const Block *b = bs_block(s);
                    if (b->id != ID_WATER && b->id != ID_FLOWING_WATER) continue;
                    int level = bs_get(s, &PROP_LEVEL15);
                    if (pass == 0) {
                        /* BlockLiquid.getLiquidHeight: y + 1 below more water of a source, else less by getLiquidHeightPercent */
                        float h = ((level & 7) == 0 && bs_block(world_get_state(w, x, y + 1, z))->material == &MAT_WATER)
                                      ? 1.0f : 1.0f - liquid_height_percent(level);
                        double top = (double)((float)y + h);
                        dbg_filled_box((AABB){(float)x + 0.01f - xo, (float)y + 0.01f - yo, (float)z + 0.01f - zo,
                                              (float)x + 0.99f - xo, top - yo, (float)z + 0.99f - zo}, 1.0f, 1.0f, 1.0f, 0.2f);
                    } else {
                        char s2[16];
                        snprintf(s2, sizeof s2, "%s %d", b->id == ID_FLOWING_WATER ? "f" : "s", level);
                        double d = level > 7 ? 0.9 : 1.0 - 0.11 * (double)level;
                        dbg_text(p, s2, x + 0.5, y + d, z + 0.5, partial, 0xFF000000u);   /* -16777216 */
                    }
                }
    glEnable(GL_TEXTURE_2D);
    glDisable(GL_BLEND);
}

static void dbg_render_heightmap(World *w, Player *p, float partial) {
    Entity *e = &p->e;
    double d = e->lastTickPosX + (e->posX - e->lastTickPosX) * partial;
    double d2 = e->lastTickPosY + (e->posY - e->lastTickPosY) * partial;
    double d3 = e->lastTickPosZ + (e->posZ - e->lastTickPosZ) * partial;
    glPushMatrix();
    glEnable(GL_BLEND);
    gl_blend_func_separate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ZERO);
    glDisable(GL_TEXTURE_2D);
    int bx = floor_i(e->posX), bz = floor_i(e->posZ);
    glBegin(GL_TRIANGLE_STRIP);   /* one strip for every column, chained */
    for (int z = bz - 40; z <= bz + 40; z++)
        for (int x = bx - 40; x <= bx + 40; x++) {
            int n = world_get_height(w, x, z);
            int air = world_get_state(w, x, n - 1, z) == BS_AIR;   /* == Blocks.AIR.getDefaultState() */
            dbg_chained_box((double)((float)x + 0.25f) - d, (double)n - d2, (double)((float)z + 0.25f) - d3,
                            (double)((float)x + 0.75f) - d, (double)n + 0.09375 - d2, (double)((float)z + 0.75f) - d3,
                            0.0f, air ? 0.0f : 1.0f, air ? 1.0f : 0.0f, 0.5f);
        }
    glEnd();
    glEnable(GL_TEXTURE_2D);
    glPopMatrix();
}

static void dbg_render_collision(World *w, Player *p, float partial) {
    Entity *e = &p->e;
    double rx = e->lastTickPosX + (e->posX - e->lastTickPosX) * partial;
    double ry = e->lastTickPosY + (e->posY - e->lastTickPosY) * partial;
    double rz = e->lastTickPosZ + (e->posZ - e->lastTickPosZ) * partial;
    BoxList list = {0};
    world_get_collision_boxes(w, e, aabb_grow(e->bb, 6.0, 6.0, 6.0), &list);
    glEnable(GL_BLEND);
    gl_blend_func_separate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ZERO);
    glLineWidth(2.0f);
    glDisable(GL_TEXTURE_2D);
    glDepthMask(GL_FALSE);
    for (int i = 0; i < list.count; i++)
        dbg_outline_box(aabb_offset(aabb_grow(list.boxes[i], 0.002, 0.002, 0.002), -rx, -ry, -rz), 1.0f, 1.0f, 1.0f, 1.0f);
    free(list.boxes);
    glDepthMask(GL_TRUE);
    glEnable(GL_TEXTURE_2D);
    glDisable(GL_BLEND);
}

static int dbg_update_newer_first(const void *a, const void *b) {
    const DbgUpdate *x = a, *y = b;
    return x->time < y->time ? 1 : x->time > y->time ? -1 : 0;
}

static void dbg_render_neighbors(World *w, Player *p, float partial) {
    int64_t now = w->info.total_time;   /* World.getTotalWorldTime */
    Entity *e = &p->e;
    double d = e->lastTickPosX + (e->posX - e->lastTickPosX) * partial;
    double d2 = e->lastTickPosY + (e->posY - e->lastTickPosY) * partial;
    double d3 = e->lastTickPosZ + (e->posZ - e->lastTickPosZ) * partial;
    glEnable(GL_BLEND);
    gl_blend_func_separate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ZERO);
    glLineWidth(2.0f);
    glDisable(GL_TEXTURE_2D);
    glDepthMask(GL_FALSE);
    static DbgUpdate shown[DBG_UPDATES];
    int nshown = 0;
    sc_mutex_lock(&dbg_lock);
    /* lastUpdate is a TreeMap newest first: older than 200 ticks is removed, a block is drawn at its newest time */
    int n = 0;
    for (int i = 0; i < dbg_update_count; i++) if (now - dbg_updates[i].time <= 200) dbg_updates[n++] = dbg_updates[i];
    dbg_update_count = n;
    qsort(dbg_updates, (size_t)n, sizeof dbg_updates[0], dbg_update_newer_first);
    for (int i = 0; i < n; i++) {
        const DbgUpdate *u = &dbg_updates[i];
        int seen = 0;
        for (int k = 0; k < nshown && !seen; k++) seen = shown[k].x == u->x && shown[k].y == u->y && shown[k].z == u->z;
        if (seen) continue;
        shown[nshown++] = *u;
        double s = 0.0025 * (double)(now - u->time);
        /* new AxisAlignedBB(BlockPos.ORIGIN).grow(0.002).shrink(0.0025 * age), at the block */
        AABB bb = {-0.002 + s, -0.002 + s, -0.002 + s, 1.002 - s, 1.002 - s, 1.002 - s};
        dbg_outline_box(aabb_offset(bb, u->x - d, u->y - d2, u->z - d3), 1.0f, 1.0f, 1.0f, 1.0f);
    }
    sc_mutex_unlock(&dbg_lock);
    for (int k = 0; k < nshown; k++) {   /* renderDebugText(count, x, y, z): the int overload adds 0.5 */
        char s[16];
        snprintf(s, sizeof s, "%d", shown[k].count);
        dbg_text(p, s, shown[k].x + 0.5, shown[k].y + 0.5, shown[k].z + 0.5, partial, 0xFFFFFFFFu);
    }
    glDepthMask(GL_TRUE);
    glEnable(GL_TEXTURE_2D);
    glDisable(GL_BLEND);
}

static void dbg_render_solid_faces(World *w, Player *p, float partial) {
    Entity *e = &p->e;
    double d = e->lastTickPosX + (e->posX - e->lastTickPosX) * partial;
    double d2 = e->lastTickPosY + (e->posY - e->lastTickPosY) * partial;
    double d3 = e->lastTickPosZ + (e->posZ - e->lastTickPosZ) * partial;
    glEnable(GL_BLEND);
    gl_blend_func_separate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ZERO);
    glLineWidth(2.0f);
    glDisable(GL_TEXTURE_2D);
    glDepthMask(GL_FALSE);
    int x0 = floor_i(e->posX - 6.0), y0 = floor_i(e->posY - 6.0), z0 = floor_i(e->posZ - 6.0);
    int x1 = floor_i(e->posX + 6.0), y1 = floor_i(e->posY + 6.0), z1 = floor_i(e->posZ + 6.0);
    static const Facing SIDES[6] = {FACE_WEST, FACE_SOUTH, FACE_EAST, FACE_NORTH, FACE_DOWN, FACE_UP};
    glColor4f(1.0f, 0.0f, 0.0f, 0.5f);
    for (int z = z0; z <= z1; z++)
        for (int y = y0; y <= y1; y++)
            for (int x = x0; x <= x1; x++) {
                BState s = world_get_state(w, x, y, z);
                const Block *b = bs_block(s);
                if (b->id == 0) continue;   /* Blocks.AIR */
                AABB bb = aabb_offset(b->cls->selected_box(b, s, w, x, y, z), x, y, z);   /* getSelectedBoundingBox */
                bb = aabb_offset(aabb_grow(bb, 0.002, 0.002, 0.002), -d, -d2, -d3);
                double a = bb.minX, bm = bb.minY, c = bb.minZ, A = bb.maxX, B = bb.maxY, C = bb.maxZ;
                /* each side whose getBlockFaceShape is SOLID: a strip of four, west, south, east, north, down, up */
                for (int f = 0; f < 6; f++) {
                    if (b->cls->face_shape(b, s, w, x, y, z, SIDES[f]) != SHAPE_SOLID) continue;
                    glBegin(GL_TRIANGLE_STRIP);
                    switch (f) {
                    case 0: glVertex3d(a, bm, c); glVertex3d(a, bm, C); glVertex3d(a, B, c); glVertex3d(a, B, C); break;
                    case 1: glVertex3d(a, B, C); glVertex3d(a, bm, C); glVertex3d(A, B, C); glVertex3d(A, bm, C); break;
                    case 2: glVertex3d(A, bm, C); glVertex3d(A, bm, c); glVertex3d(A, B, C); glVertex3d(A, B, c); break;
                    case 3: glVertex3d(A, B, c); glVertex3d(A, bm, c); glVertex3d(a, B, c); glVertex3d(a, bm, c); break;
                    case 4: glVertex3d(a, bm, c); glVertex3d(A, bm, c); glVertex3d(a, bm, C); glVertex3d(A, bm, C); break;
                    default: glVertex3d(a, B, c); glVertex3d(a, B, C); glVertex3d(A, B, c); glVertex3d(A, B, C); break;
                    }
                    glEnd();
                }
            }
    glDepthMask(GL_TRUE);
    glEnable(GL_TEXTURE_2D);
    glDisable(GL_BLEND);
    glColor4f(1, 1, 1, 1);
}

static void dbg_chunk_borders(World *w, Player *p, float partial);

/* DebugRenderer.renderDebug: pathfinding, the chunk borders (F3 + G, not with reduced debug info), water, height
 * map, collision boxes, neighbour updates, solid faces */
void rw_render_debug(World *w, Player *p, float partial) {
    if (debug_views & DBG_PATHFINDING) dbg_render_pathfinding(p, partial);
    if (debug_chunk_borders && !rw_reduced_debug(w)) dbg_chunk_borders(w, p, partial);
    if (!debug_views) return;
    if (debug_views & DBG_WATER) dbg_render_water(w, p, partial);
    if (debug_views & DBG_HEIGHTMAP) dbg_render_heightmap(w, p, partial);
    if (debug_views & DBG_COLLISION) dbg_render_collision(w, p, partial);
    if (debug_views & DBG_NEIGHBORS) dbg_render_neighbors(w, p, partial);
    if (debug_views & DBG_SOLIDFACE) dbg_render_solid_faces(w, p, partial);
    glDisable(GL_LIGHTING);   /* renderDebugText leaves lighting on; nothing after this pass draws lit */
    glLineWidth(1.0f);
    glColor4f(1, 1, 1, 1);
}

static void dbg_chunk_borders(World *w, Player *p, float partial) {
    (void)w;
    Entity *e = &p->e;   /* DebugRendererChunkBorder uses mc.player, not the view entity */
    double d = e->lastTickPosX + (e->posX - e->lastTickPosX) * (double)partial;
    double d2 = e->lastTickPosY + (e->posY - e->lastTickPosY) * (double)partial;
    double d3 = e->lastTickPosZ + (e->posZ - e->lastTickPosZ) * (double)partial;
    double d4 = 0.0 - d2, d5 = 256.0 - d2;
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_BLEND);
    glDisable(GL_LIGHTING);
    double d6 = (double)((floor_i(e->posX) >> 4) << 4) - d;   /* Entity.chunkCoordX << 4 */
    double d7 = (double)((floor_i(e->posZ) >> 4) << 4) - d3;
    glLineWidth(1.0f);
    glBegin(GL_LINE_STRIP);
    for (int n = -16; n <= 32; n += 16)
        for (int i = -16; i <= 32; i += 16) {
            cv(d6 + n, d4, d7 + i, 1.0f, 0.0f, 0.0f, 0.0f);
            cv(d6 + n, d4, d7 + i, 1.0f, 0.0f, 0.0f, 0.5f);
            cv(d6 + n, d5, d7 + i, 1.0f, 0.0f, 0.0f, 0.5f);
            cv(d6 + n, d5, d7 + i, 1.0f, 0.0f, 0.0f, 0.0f);
        }
    for (int n = 2; n < 16; n += 2) {
        cv(d6 + n, d4, d7, 1.0f, 1.0f, 0.0f, 0.0f);
        cv(d6 + n, d4, d7, 1.0f, 1.0f, 0.0f, 1.0f);
        cv(d6 + n, d5, d7, 1.0f, 1.0f, 0.0f, 1.0f);
        cv(d6 + n, d5, d7, 1.0f, 1.0f, 0.0f, 0.0f);
        cv(d6 + n, d4, d7 + 16.0, 1.0f, 1.0f, 0.0f, 0.0f);
        cv(d6 + n, d4, d7 + 16.0, 1.0f, 1.0f, 0.0f, 1.0f);
        cv(d6 + n, d5, d7 + 16.0, 1.0f, 1.0f, 0.0f, 1.0f);
        cv(d6 + n, d5, d7 + 16.0, 1.0f, 1.0f, 0.0f, 0.0f);
    }
    for (int n = 2; n < 16; n += 2) {
        cv(d6, d4, d7 + n, 1.0f, 1.0f, 0.0f, 0.0f);
        cv(d6, d4, d7 + n, 1.0f, 1.0f, 0.0f, 1.0f);
        cv(d6, d5, d7 + n, 1.0f, 1.0f, 0.0f, 1.0f);
        cv(d6, d5, d7 + n, 1.0f, 1.0f, 0.0f, 0.0f);
        cv(d6 + 16.0, d4, d7 + n, 1.0f, 1.0f, 0.0f, 0.0f);
        cv(d6 + 16.0, d4, d7 + n, 1.0f, 1.0f, 0.0f, 1.0f);
        cv(d6 + 16.0, d5, d7 + n, 1.0f, 1.0f, 0.0f, 1.0f);
        cv(d6 + 16.0, d5, d7 + n, 1.0f, 1.0f, 0.0f, 0.0f);
    }
    for (int n = 0; n <= 256; n += 2) {
        double d8 = (double)n - d2;
        cv(d6, d8, d7, 1.0f, 1.0f, 0.0f, 0.0f);
        cv(d6, d8, d7, 1.0f, 1.0f, 0.0f, 1.0f);
        cv(d6, d8, d7 + 16.0, 1.0f, 1.0f, 0.0f, 1.0f);
        cv(d6 + 16.0, d8, d7 + 16.0, 1.0f, 1.0f, 0.0f, 1.0f);
        cv(d6 + 16.0, d8, d7, 1.0f, 1.0f, 0.0f, 1.0f);
        cv(d6, d8, d7, 1.0f, 1.0f, 0.0f, 1.0f);
        cv(d6, d8, d7, 1.0f, 1.0f, 0.0f, 0.0f);
    }
    glEnd();
    glLineWidth(2.0f);
    glBegin(GL_LINE_STRIP);
    for (int n = 0; n <= 16; n += 16)
        for (int i = 0; i <= 16; i += 16) {
            cv(d6 + n, d4, d7 + i, 0.25f, 0.25f, 1.0f, 0.0f);
            cv(d6 + n, d4, d7 + i, 0.25f, 0.25f, 1.0f, 1.0f);
            cv(d6 + n, d5, d7 + i, 0.25f, 0.25f, 1.0f, 1.0f);
            cv(d6 + n, d5, d7 + i, 0.25f, 0.25f, 1.0f, 0.0f);
        }
    for (int n = 0; n <= 256; n += 16) {
        double d9 = (double)n - d2;
        cv(d6, d9, d7, 0.25f, 0.25f, 1.0f, 0.0f);
        cv(d6, d9, d7, 0.25f, 0.25f, 1.0f, 1.0f);
        cv(d6, d9, d7 + 16.0, 0.25f, 0.25f, 1.0f, 1.0f);
        cv(d6 + 16.0, d9, d7 + 16.0, 0.25f, 0.25f, 1.0f, 1.0f);
        cv(d6 + 16.0, d9, d7, 0.25f, 0.25f, 1.0f, 1.0f);
        cv(d6, d9, d7, 0.25f, 0.25f, 1.0f, 1.0f);
        cv(d6, d9, d7, 0.25f, 0.25f, 1.0f, 0.0f);
    }
    glEnd();
    glLineWidth(1.0f);
    glEnable(GL_BLEND);
    glEnable(GL_TEXTURE_2D);
    glColor4f(1, 1, 1, 1);
}

/* ------------------------------------------------------------------ sky */
/* The sky's untextured draws through a 1x1 white texture (the "skywhite" path, SC_GLOFF=skywhite to leave it off).
 * On the driver this was measured on (manual ch. 16, "The sky, the clouds and the hand") a draw after a change to
 * what the fixed-function pipeline does - texturing, fog, the alpha test, the shade model, alone or together - costs
 * the drawing thread 5 to 7 us of revalidation, where an unchanged draw costs 0.5. renderSky switches texturing off
 * and on around its sun and moon, fog and the alpha test off and on around everything between its two planes, and
 * the fan wants SMOOTH shading, so its six draws (dome, sunrise fan, sun, moon, stars, the plane below) and the
 * clouds after them were five such switches. Texturing with GL_MODULATE against a texel of exactly 1.0 (a white
 * RGBA8 texel, sampled GL_NEAREST) multiplies every channel by 1, so the fragments are the ones the untextured draw
 * makes; the texture stays on and only the binding moves. The shade model is SMOOTH for the whole sky: the sunrise
 * fan needs it, every other sky draw has one colour for all of its vertices (interpolating equal values gives that
 * value), and EntityRenderer sets SMOOTH before the clouds anyway, with no draw between. That leaves two switches
 * (fog and the alpha test off for the fan, sun, moon and stars, and on again). The moon's texture, which renderSky
 * leaves bound, is bound again at the end; with UltraFPS's sun and moon off the path is not taken. Not for the
 * software rasteriser (gl_soft.c), whose cost is per pixel. */
static GLuint sky_white_tex;

static int sky_white_ready(void) {
#ifdef SC_SOFTGL
    return 0;
#else
    static int sky_white_on = -1;
    if (sky_white_on < 0) { sky_white_on = 1; glx_register("skywhite", &sky_white_on); }
    if (!sky_white_on) return 0;
    if (!sky_white_tex) {
        static const unsigned char px[4] = {255, 255, 255, 255};
        GLint was = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &was);
        glGenTextures(1, &sky_white_tex);
        if (!sky_white_tex) { sky_white_on = 0; return 0; }
        glBindTexture(GL_TEXTURE_2D, sky_white_tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
        glBindTexture(GL_TEXTURE_2D, (GLuint)was);
    }
    return 1;
#endif
}

void rw_render_sky(World *w, Player *p, float partial) {
    sky_build();   /* loadRenderers' generateSky & co. after a "Use VBOs" change */
    /* RenderGlobal.renderSky: WorldProvider.getSkyRenderer, when there is one, draws the sky instead */
    if (mods_sky_render(w->dimension, MOD_SKY_RENDERER, partial)) return;
    if (!UF_ON(sky)) return;   /* UltraFPS "Sky: OFF": the frame's clear colour (the fog colour) is the sky */
    if (!world_dimension_is_surface(w->dimension)) {      /* RenderGlobal.renderSky: provider.isSurfaceWorld() */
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
    int white = UF_ON(sun_moon) && sky_white_ready();   /* the sun and moon leave the moon's texture bound */
    if (white) {
        glEnable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, sky_white_tex);
        glShadeModel(GL_SMOOTH);
    } else {
        glDisable(GL_TEXTURE_2D);
    }
    Vec3d sky = rw_sky_color(w, rw_view_entity(p), partial);
    float r = (float)sky.x, g = (float)sky.y, b = (float)sky.z;
    if (rw_pass != 2) anaglyph_rgb(&r, &g, &b);
    glColor3f(r, g, b);
    glDepthMask(GL_FALSE);
    glEnable(GL_FOG);
    sky_draw(SKY_ABOVE);
    glDisable(GL_FOG);
    glDisable(GL_ALPHA_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    float angle = world_get_celestial_angle(w, partial);
    float sr[4];
    if (sunrise_colors(angle, sr)) {
        if (rw_pass != 2) anaglyph_rgb(&sr[0], &sr[1], &sr[2]);
        if (!white) glShadeModel(GL_SMOOTH);
        glPushMatrix();
        glRotatef(90.0f, 1.0f, 0.0f, 0.0f);
        glRotatef(mh_sin(angle * ((float)M_PI * 2.0f)) < 0.0f ? 180.0f : 0.0f, 0.0f, 0.0f, 1.0f);
        glRotatef(90.0f, 0.0f, 0.0f, 1.0f);
        rb_begin(GL_TRIANGLE_FAN);
        rb_color4f(sr[0], sr[1], sr[2], sr[3]);
        rb_vertex3f(0.0f, 100.0f, 0.0f);
        rb_color4f(sr[0], sr[1], sr[2], 0.0f);
        for (int i = 0; i <= 16; i++) {
            float a = (float)i * ((float)M_PI * 2.0f) / 16.0f;
            float s = mh_sin(a), c = mh_cos(a);
            rb_vertex3f(s * 120.0f, c * 120.0f, -c * 40.0f * sr[3]);
        }
        rb_end();
        glPopMatrix();
        if (!white) glShadeModel(GL_FLAT);
    }
    if (!white) glEnable(GL_TEXTURE_2D);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE);
    glPushMatrix();
    float bright = 1.0f - rain(w, partial);
    glColor4f(1.0f, 1.0f, 1.0f, bright);
    glRotatef(-90.0f, 0.0f, 1.0f, 0.0f);
    glRotatef(angle * 360.0f, 1.0f, 0.0f, 0.0f);
    /* the sun and the moon: with the sky's vertex buffers, one more holds the sun's quad and the eight moon phases'
     * (positions and texture coordinates, the floats the quads below make) and each is a glDrawArrays of four
     * vertices ("sunvbo", SC_GLOFF=sunvbo); otherwise a batch each. Either way the same vertices reach GL: what it
     * saves is the driver's conversion of an immediate-mode block (some 5 us of the drawing thread a frame). */
    static GLuint sm_buf;
    static int sm_on = -1;
    if (sm_on < 0) { sm_on = 1; glx_register("sunvbo", &sm_on); }
    if (UF_ON(sun_moon) && sky_kind == 2 && sm_on) {
        if (!sm_buf) {
            float v[9 * 4 * 5];
            int n = 0;
#define SMV(x, y, z, u, vv) do { v[n++] = (x); v[n++] = (y); v[n++] = (z); v[n++] = (u); v[n++] = (vv); } while (0)
            float s = 30.0f;
            SMV(-s, 100.0f, -s, 0, 0); SMV(s, 100.0f, -s, 1, 0); SMV(s, 100.0f, s, 1, 1); SMV(-s, 100.0f, s, 0, 1);
            s = 20.0f;
            for (int phase = 0; phase < 8; phase++) {
                float u0 = (float)(phase % 4) / 4.0f, v0 = (float)(phase / 4 % 2) / 2.0f;
                float u1 = (float)(phase % 4 + 1) / 4.0f, v1 = (float)(phase / 4 % 2 + 1) / 2.0f;
                SMV(-s, -100.0f, s, u1, v1); SMV(s, -100.0f, s, u0, v1); SMV(s, -100.0f, -s, u0, v0); SMV(-s, -100.0f, -s, u1, v0);
            }
#undef SMV
            sky_gen_buffers(1, &sm_buf);
            sky_bind_buffer(SKY_ARRAY_BUFFER, sm_buf);
            sky_buffer_data(SKY_ARRAY_BUFFER, (ptrdiff_t)sizeof v, v, SKY_STATIC_DRAW);
        }
        int phase = world_get_moon_phase(w);
        sky_bind_buffer(SKY_ARRAY_BUFFER, sm_buf);
        glEnableClientState(GL_VERTEX_ARRAY);
        glEnableClientState(GL_TEXTURE_COORD_ARRAY);
        glVertexPointer(3, GL_FLOAT, 20, (const void *)0);
        glTexCoordPointer(2, GL_FLOAT, 20, (const void *)12);
        sky_bind_buffer(SKY_ARRAY_BUFFER, 0);
        tex_bind("textures/environment/sun.png");
        glDrawArrays(GL_QUADS, 0, 4);
        tex_bind("textures/environment/moon_phases.png");
        glDrawArrays(GL_QUADS, 4 + (phase & 7) * 4, 4);
        glDisableClientState(GL_TEXTURE_COORD_ARRAY);
        glDisableClientState(GL_VERTEX_ARRAY);
        float u1 = (float)(phase % 4 + 1) / 4.0f, v0 = (float)(phase / 4 % 2) / 2.0f;
        glTexCoord2f(u1, v0);   /* the last texture coordinate stays current, as after the immediate-mode quad */
    } else if (UF_ON(sun_moon)) {   /* UltraFPS "Sun & Moon" */
        float s = 30.0f;
        tex_bind("textures/environment/sun.png");
        rb_begin(GL_QUADS);
        rb_texcoord2f(0, 0); rb_vertex3f(-s, 100.0f, -s);
        rb_texcoord2f(1, 0); rb_vertex3f(s, 100.0f, -s);
        rb_texcoord2f(1, 1); rb_vertex3f(s, 100.0f, s);
        rb_texcoord2f(0, 1); rb_vertex3f(-s, 100.0f, s);
        rb_end();
        s = 20.0f;
        tex_bind("textures/environment/moon_phases.png");
        int phase = world_get_moon_phase(w);
        float u0 = (float)(phase % 4) / 4.0f, v0 = (float)(phase / 4 % 2) / 2.0f;
        float u1 = (float)(phase % 4 + 1) / 4.0f, v1 = (float)(phase / 4 % 2 + 1) / 2.0f;
        rb_begin(GL_QUADS);
        rb_texcoord2f(u1, v1); rb_vertex3f(-s, -100.0f, s);
        rb_texcoord2f(u0, v1); rb_vertex3f(s, -100.0f, s);
        rb_texcoord2f(u0, v0); rb_vertex3f(s, -100.0f, -s);
        rb_texcoord2f(u1, v0); rb_vertex3f(-s, -100.0f, -s);
        rb_end();
    }
    if (white) glBindTexture(GL_TEXTURE_2D, sky_white_tex);
    else glDisable(GL_TEXTURE_2D);
    float star = clampf(1.0f - (mh_cos(angle * ((float)M_PI * 2.0f)) * 2.0f + 0.25f), 0.0f, 1.0f);
    star = star * star * 0.5f * bright;
    if (star > 0.0f && UF_ON(stars)) {   /* UltraFPS "Stars" */
        glColor4f(star, star, star, star);
        sky_draw(SKY_STARS);
    }
    glDisable(GL_BLEND);
    glEnable(GL_ALPHA_TEST);
    glEnable(GL_FOG);
    glPopMatrix();
    if (!white) glDisable(GL_TEXTURE_2D);
    glColor3f(0.0f, 0.0f, 0.0f);
    /* the local player's eyes against World.getHorizon (0 in superflat worlds, else 63) */
    double horizon = entity_eye_pos(&p->e, partial).y - (!strcmp(w->info.generator_name, "flat") ? 0.0 : 63.0);
    if (horizon < 0.0) {
        glPushMatrix();
        glTranslatef(0.0f, 12.0f, 0.0f);
        sky_draw(SKY_BELOW);
        glPopMatrix();
        /* the black 2x2 box around the camera from the dark plane's depth down to y -1 */
        float f4 = -(float)(horizon + 65.0);
        glBegin(GL_QUADS);
        glVertex3f(-1.0f, f4, 1.0f); glVertex3f(1.0f, f4, 1.0f); glVertex3f(1.0f, -1.0f, 1.0f); glVertex3f(-1.0f, -1.0f, 1.0f);
        glVertex3f(-1.0f, -1.0f, -1.0f); glVertex3f(1.0f, -1.0f, -1.0f); glVertex3f(1.0f, f4, -1.0f); glVertex3f(-1.0f, f4, -1.0f);
        glVertex3f(1.0f, -1.0f, -1.0f); glVertex3f(1.0f, -1.0f, 1.0f); glVertex3f(1.0f, f4, 1.0f); glVertex3f(1.0f, f4, -1.0f);
        glVertex3f(-1.0f, f4, -1.0f); glVertex3f(-1.0f, f4, 1.0f); glVertex3f(-1.0f, -1.0f, 1.0f); glVertex3f(-1.0f, -1.0f, -1.0f);
        glVertex3f(-1.0f, -1.0f, -1.0f); glVertex3f(-1.0f, -1.0f, 1.0f); glVertex3f(1.0f, -1.0f, 1.0f); glVertex3f(1.0f, -1.0f, -1.0f);
        glEnd();
    }
    glColor3f(r * 0.2f + 0.04f, g * 0.2f + 0.04f, b * 0.6f + 0.1f);
    glPushMatrix();
    glTranslatef(0.0f, -(float)(horizon - 16.0), 0.0f);
    sky_draw(SKY_BELOW);
    glPopMatrix();
    if (white) tex_bind("textures/environment/moon_phases.png");
    glEnable(GL_TEXTURE_2D);
    glDepthMask(GL_TRUE);
    gpt_mark("skydome");   /* SC_GPUTIME: the sky itself, apart from the clouds and fog after it ("sky") */
}

/* RenderGlobal.renderCloudsFancy: 12x4x12 cloud cells drawn from the 256x256 cloud texture in an 8x8 grid of 8x8-cell
 * tiles around the camera, first into the depth buffer only, then in colour (so overlapping faces do not double
 * blend). Bottoms are 0.7x, x-facing sides 0.9x, z-facing sides 0.8x the cloud colour; tops only when the camera is
 * less than 5 blocks above them, bottoms only when not more than 5 below. All plain GL 1.0 (glColorMask). */
/* The 8x8 fancy cloud cells are ~1400 quads, drawn twice (the depth pass and the colour pass). Vanilla 1.12.2
 * tessellates them every frame (RenderGlobal.renderCloudsFancy); here the same vertices, in the same order, are made
 * only when what they depend on changes. The sub-cell offset (f20/f21) and the height (f7) are pure translation, so
 * the cells are built at the cell origin with y = 0 / 4 and the camera-dependent part becomes a glTranslatef -
 * leaving the texture offset and the two f7 thresholds to key the geometry on, and the colour.
 * The colour follows the celestial angle, which the partial tick moves every frame from dawn to dusk wherever it is
 * not clamped, so a display list holding the colours too was compiled again nearly every frame (immediate mode,
 * ~5500 vertices: 0.12 ms of the drawing thread a frame). With vertex buffers ("Use VBOs", as the sky has them) the
 * positions and texture coordinates go into one buffer, rebuilt with the geometry, and the colours - one of the four
 * shades of the cloud colour each, the floats the list held - into a second, refilled when the colour changes;
 * the two passes are a glDrawArrays each. Without vertex buffers, or with the "cloudvbo" path off
 * (SC_GLOFF=cloudvbo), it is the display list. */
static float cl_f18, cl_f19;
static float cl_r, cl_g, cl_b;              /* the colour the buffer holds */
static float cl_lr, cl_lg, cl_lb;           /* the colour the display list holds */
static int cl_lo, cl_hi, cl_geom_valid, cl_col_valid;
#define CL_MAXV (64 * (8 + 4 * 32))
static float cl_vert[CL_MAXV * 5];          /* x, y, z, u, v */
static float cl_col[CL_MAXV * 4];
static unsigned char cl_grp[CL_MAXV];       /* the shade: 0 bottom 0.7, 1 top 1.0, 2 x sides 0.9, 3 z sides 0.8 */
static int cl_n;
#define SKY_STREAM_DRAW 0x88E0              /* GL_STREAM_DRAW: the colours, refilled nearly every frame */
static unsigned cloud_list;                 /* the display list path */
static int cl_list_valid;
static GLuint cl_buf[2];                    /* the vertex buffer path: geometry, colours */
static int cl_buf_geom;                     /* cl_buf[0] holds the current geometry */

static void cloud_geometry(float f18, float f19, int lo, int hi) {
    const float k = 0.00390625f, e = 9.765625E-4f;
    int n = 0;
    for (int j = -3; j <= 4; j++)
        for (int kk = -3; kk <= 4; kk++) {
            float f23 = (float)(j * 8), f24 = (float)(kk * 8);
            float x0 = f23, z0 = f24;      /* -f20 / -f21 are applied by the caller's translate */
#define CV(grp, px, py, pz, tu, tv) do { float *o_ = &cl_vert[n * 5]; o_[0] = (px); o_[1] = (py); o_[2] = (pz); \
            o_[3] = (tu) * k + f18; o_[4] = (tv) * k + f19; cl_grp[n++] = (grp); } while (0)
            if (lo) {
                CV(0, x0, 0.0f, z0 + 8.0f, f23, f24 + 8.0f);
                CV(0, x0 + 8.0f, 0.0f, z0 + 8.0f, f23 + 8.0f, f24 + 8.0f);
                CV(0, x0 + 8.0f, 0.0f, z0, f23 + 8.0f, f24);
                CV(0, x0, 0.0f, z0, f23, f24);
            }
            if (hi) {
                float y = 4.0f - e;
                CV(1, x0, y, z0 + 8.0f, f23, f24 + 8.0f);
                CV(1, x0 + 8.0f, y, z0 + 8.0f, f23 + 8.0f, f24 + 8.0f);
                CV(1, x0 + 8.0f, y, z0, f23 + 8.0f, f24);
                CV(1, x0, y, z0, f23, f24);
            }
            if (j > -1)
                for (int m = 0; m < 8; m++) {
                    float x = x0 + (float)m, tu = f23 + (float)m + 0.5f;
                    CV(2, x, 0.0f, z0 + 8.0f, tu, f24 + 8.0f);
                    CV(2, x, 4.0f, z0 + 8.0f, tu, f24 + 8.0f);
                    CV(2, x, 4.0f, z0, tu, f24);
                    CV(2, x, 0.0f, z0, tu, f24);
                }
            if (j <= 1)
                for (int m = 0; m < 8; m++) {
                    float x = x0 + (float)m + 1.0f - e, tu = f23 + (float)m + 0.5f;
                    CV(2, x, 0.0f, z0 + 8.0f, tu, f24 + 8.0f);
                    CV(2, x, 4.0f, z0 + 8.0f, tu, f24 + 8.0f);
                    CV(2, x, 4.0f, z0, tu, f24);
                    CV(2, x, 0.0f, z0, tu, f24);
                }
            if (kk > -1)
                for (int m = 0; m < 8; m++) {
                    float z = z0 + (float)m, tv = f24 + (float)m + 0.5f;
                    CV(3, x0, 4.0f, z, f23, tv);
                    CV(3, x0 + 8.0f, 4.0f, z, f23 + 8.0f, tv);
                    CV(3, x0 + 8.0f, 0.0f, z, f23 + 8.0f, tv);
                    CV(3, x0, 0.0f, z, f23, tv);
                }
            if (kk <= 1)
                for (int m = 0; m < 8; m++) {
                    float z = z0 + (float)m + 1.0f - e, tv = f24 + (float)m + 0.5f;
                    CV(3, x0, 4.0f, z, f23, tv);
                    CV(3, x0 + 8.0f, 4.0f, z, f23 + 8.0f, tv);
                    CV(3, x0 + 8.0f, 0.0f, z, f23 + 8.0f, tv);
                    CV(3, x0, 0.0f, z, f23, tv);
                }
#undef CV
        }
    cl_n = n;
    cl_f18 = f18; cl_f19 = f19; cl_lo = lo; cl_hi = hi;
    cl_geom_valid = 1;
    cl_col_valid = 0;
    cl_list_valid = 0;
    cl_buf_geom = 0;
}

/* the four shades as renderCloudsFancy's colour calls make them */
static void cloud_shades(float r, float g, float b, float out[4][4]) {
    out[0][0] = r * 0.7f; out[0][1] = g * 0.7f; out[0][2] = b * 0.7f;
    out[1][0] = r;        out[1][1] = g;        out[1][2] = b;
    out[2][0] = r * 0.9f; out[2][1] = g * 0.9f; out[2][2] = b * 0.9f;
    out[3][0] = r * 0.8f; out[3][1] = g * 0.8f; out[3][2] = b * 0.8f;
    for (int i = 0; i < 4; i++) out[i][3] = 0.8f;
}

static void build_cloud_list(float r, float g, float b) {
    float sh[4][4];
    cloud_shades(r, g, b, sh);
    if (!cloud_list) cloud_list = glGenLists(1);
    glNewList(cloud_list, GL_COMPILE);
    glBegin(GL_QUADS);
    int prev = -1;
    for (int i = 0; i < cl_n; i++) {
        if (cl_grp[i] != prev) { prev = cl_grp[i]; glColor4fv(sh[prev]); }
        glTexCoord2f(cl_vert[i * 5 + 3], cl_vert[i * 5 + 4]);
        glVertex3f(cl_vert[i * 5], cl_vert[i * 5 + 1], cl_vert[i * 5 + 2]);
    }
    glEnd();
    glEndList();
    cl_lr = r; cl_lg = g; cl_lb = b;
    cl_list_valid = 1;
}

static int cloud_vbo_on = -1;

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
    if (rw_pass != 2) anaglyph_rgb(&r, &g, &b);
    const float k = 0.00390625f;
    float f18 = (float)floor_i(d5) * k, f19 = (float)floor_i(d6) * k;
    float f20 = (float)(d5 - (double)floor_i(d5)), f21 = (float)(d6 - (double)floor_i(d6));
    int lo = f7 > -5.0f, hi = f7 <= 5.0f;
    if (!cl_geom_valid || f18 != cl_f18 || f19 != cl_f19 || lo != cl_lo || hi != cl_hi)
        cloud_geometry(f18, f19, lo, hi);
    if (cloud_vbo_on < 0) { cloud_vbo_on = 1; glx_register("cloudvbo", &cloud_vbo_on); }
    int vbo = cloud_vbo_on && sky_kind == 2;   /* vertex buffers when the sky has them (useVbo) */
    if (vbo && !cl_buf[0]) sky_gen_buffers(2, cl_buf);
    if (!vbo && (!cl_list_valid || r != cl_lr || g != cl_lg || b != cl_lb)) build_cloud_list(r, g, b);
    if (vbo) {
        if (!cl_buf_geom) {
            sky_bind_buffer(SKY_ARRAY_BUFFER, cl_buf[0]);
            sky_buffer_data(SKY_ARRAY_BUFFER, (ptrdiff_t)(sizeof(float) * 5 * (size_t)cl_n), cl_vert, SKY_STATIC_DRAW);
            cl_buf_geom = 1;
        }
        if (!cl_col_valid || r != cl_r || g != cl_g || b != cl_b) {
            float sh[4][4];
            cloud_shades(r, g, b, sh);
            for (int i = 0; i < cl_n; i++) memcpy(&cl_col[i * 4], sh[cl_grp[i]], sizeof sh[0]);
            sky_bind_buffer(SKY_ARRAY_BUFFER, cl_buf[1]);
            sky_buffer_data(SKY_ARRAY_BUFFER, (ptrdiff_t)(sizeof(float) * 4 * (size_t)cl_n), cl_col, SKY_STREAM_DRAW);
            cl_r = r; cl_g = g; cl_b = b;
            cl_col_valid = 1;
        }
    }
    glPushMatrix();
    glScalef(12.0f, 1.0f, 12.0f);
    glTranslatef(-f20, f7, -f21);
    if (vbo) {
        sky_bind_buffer(SKY_ARRAY_BUFFER, cl_buf[0]);
        glEnableClientState(GL_VERTEX_ARRAY);
        glEnableClientState(GL_TEXTURE_COORD_ARRAY);
        glEnableClientState(GL_COLOR_ARRAY);
        glVertexPointer(3, GL_FLOAT, 20, (const void *)0);
        glTexCoordPointer(2, GL_FLOAT, 20, (const void *)12);
        sky_bind_buffer(SKY_ARRAY_BUFFER, cl_buf[1]);
        glColorPointer(4, GL_FLOAT, 16, (const void *)0);
        sky_bind_buffer(SKY_ARRAY_BUFFER, 0);
    }
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 0) glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
        else glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        if (vbo) glDrawArrays(GL_QUADS, 0, cl_n);
        else glCallList(cloud_list);
    }
    if (vbo) {
        glDisableClientState(GL_COLOR_ARRAY);
        glDisableClientState(GL_TEXTURE_COORD_ARRAY);
        glDisableClientState(GL_VERTEX_ARRAY);
        /* the list left its last texture coordinate current; arrays leave it undefined (the colour is set below) */
        if (cl_n) glTexCoord2f(cl_vert[(cl_n - 1) * 5 + 3], cl_vert[(cl_n - 1) * 5 + 4]);
    }
    glPopMatrix();
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    glDisable(GL_BLEND);
}

/* RenderGlobal.renderClouds: GameSettings.shouldRenderClouds (off below 4 chunks), fancy or fast geometry */
static void render_clouds_geometry(World *w, double cx, double cy, double cz, float partial);

/* EntityRenderer.renderCloudsCheck: clouds get a projection reaching 4x the render distance, their own linear fog
 * (setupFog(0)), and fog is off afterwards; below / above y 128 decides whether they come before the terrain or
 * after the translucent layer (the caller picks the call site, pass above = 1 for the late one) */
void rw_render_clouds_check(World *w, Player *p, float partial, int width, int height, int above) {
    Entity *e = rw_view_entity(p);
    int is_above = e->posY + (double)entity_get_eye_height(e) >= 128.0;
    if (is_above != above) return;
    if (ultra_clouds(g_options.render_clouds) == 0 || g_options.render_distance < 4) return;
    /* RenderGlobal.renderClouds: WorldProvider.getCloudRenderer, when there is one, draws them instead */
    if (mods_sky_render(w->dimension, MOD_SKY_CLOUDS, partial)) return;
    if (!world_dimension_is_surface(w->dimension)) return;
    float far_dist = (float)(g_options.render_distance * 16);
    if (far_dist > 512.0f) far_dist = 512.0f;   /* a mod's render distance past 32: the clouds stay as at 32 */
    float fov = rw_fov(w, p, partial, 1);
    double aspect = (double)width / (double)(height > 0 ? height : 1), zn = 0.05;
    double top = zn * tan(fov * M_PI / 360.0);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glFrustum(-top * aspect, top * aspect, -top, top, zn, (double)(far_dist * 4.0f));
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    g_fog_clouds = 1;
    rw_setup_fog(w, p, 0, partial);
    g_fog_clouds = 0;
    rw_render_clouds(w, p, partial);
    glDisable(GL_FOG);
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glFrustum(-top * aspect, top * aspect, -top, top, zn, (double)(g_options.render_distance * 16) * sqrt(2.0));
    glMatrixMode(GL_MODELVIEW);
    if (g_rw_camera_override) g_rw_camera_override();   /* a portal's view: its own projection back (render_portal.c) */
}

void rw_render_clouds(World *w, Player *p, float partial) {
    if (!world_dimension_is_surface(w->dimension) || ultra_clouds(g_options.render_clouds) == 0 || g_options.render_distance < 4) return;
    double cx, cy, cz;
    rw_view_pos(p, partial, &cx, &cy, &cz);
    render_clouds_geometry(w, cx, cy, cz, partial);
}

static void render_clouds_geometry(World *w, double cx, double cy, double cz, float partial) {
    static int fast_clouds = -1;
    if (fast_clouds < 0) fast_clouds = getenv("SC_FAST_CLOUDS") != NULL;
    if (ultra_clouds(g_options.render_clouds) == 2 && !fast_clouds) {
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
    if (rw_pass != 2) {
        float r = (float)col.x, g = (float)col.y, b = (float)col.z;
        anaglyph_rgb(&r, &g, &b);
        col = v3d(r, g, b);
    }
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

/* the block entities that implement IInventory (spectators see the outline only on those) */
static int block_is_inventory(int id) {
    switch (id) {
    case 23: case 54: case 61: case 62: case 117: case 138: case 146: case 154: case 158: return 1;
    default: return id >= 219 && id <= 234;   /* shulker boxes */
    }
}

/* EntityRenderer.isDrawBlockOutline (+ renderWorldPass's not-under-water check): the view entity must be a player; one
 * without allowEdit (adventure, spectator) sees it only on blocks its main-hand item may break or be placed on, or as a
 * spectator on inventories */
static int draw_block_outline(World *w, Player *p, const RayHit *hit) {
    Entity *v = rw_view_entity(p);
    Player *vp = entity_as_player(p, v);
    if (!vp || g_options.hide_gui) return 0;
    if (!vp->allow_edit && hit->type == HIT_BLOCK) {
        const Block *b = bs_block(world_get_state(w, hit->x, hit->y, hit->z));
        if (vp->game_type == 3) {
            if (!block_is_inventory(b->id)) return 0;
        } else {
            const ItemStack *st = &vp->main[vp->current_item];
            if (stack_empty(st) || !(player_stack_can_destroy(st, b) || player_stack_can_place_on(st, b))) return 0;
        }
    }
    return !entity_is_inside_of_material(v, &MAT_WATER);
}

void rw_draw_selection(World *w, Player *p, const RayHit *hit, float partial) {
    if (hit->type != HIT_BLOCK) return;
    if (!draw_block_outline(w, p, hit)) return;
    BState s = world_get_state(w, hit->x, hit->y, hit->z);
    const Block *b = bs_block(s);
    if (b->material == &MAT_AIR || !wb_contains_block(world_border(w), hit->x, hit->z)) return;   /* and inside the border */
    BState actual = b->cls->actual_state(b, s, w, hit->x, hit->y, hit->z);
    const Block *ab = bs_block(actual);
    /* Block.getSelectedBoundingBox ([blocks] selected_box: bounding_box except BlockCactus) */
    /* getSelectedBoundingBox is getBoundingBox(world, pos).offset(pos) and nothing else: the per-block
     * getOffset is applied inside the blocks that want it (BlockFlower), so it must not be added again. */
    AABB bb = aabb_offset(ab->cls->selected_box(ab, actual, w, hit->x, hit->y, hit->z), hit->x, hit->y, hit->z);
    Entity *e = rw_view_entity(p);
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
