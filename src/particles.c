/* particles.c - net.minecraft.client.particle: ParticleManager plus every Particle subclass that a 1.12.2 client
 * can spawn (EnumParticleTypes 0..48).  Particles are camera-facing quads built exactly like
 * Particle.renderParticle, drawn in ParticleManager.renderParticles order: FX layer 0 (particles.png) then layer 1
 * (the block/item atlas), each split into a depth-mask-off pass (shouldDisableDepth) and a normal pass, then the
 * "lit" layer 3 particles (explosion.png, sweep.png, footprint.png) like ParticleManager.renderLitParticles.
 *
 * Particle.getBrightnessForRender is resolved on the CPU through the current 16x16 lightmap (rw_lightmap_argb) and
 * folded into the vertex colour: vanilla's per-vertex lightmap coordinates sample exactly that texel, and a particle
 * has no GL lighting for the order of the two products to matter. */
#include "particles.h"
#include "render.h"
#include "render_gl.h"
#include "render_world.h"
#include "textures.h"
#include "model.h"
#include "events.h"
#include "options.h"
#include "sound.h"
#include "audio.h"
#include "util.h"
#include "ultrafps.h"   /* UltraFPS: particle distance, particle limit, pool trimming */
#include <stdlib.h>
#include <string.h>

/* behaviour kinds - one per vanilla Particle class (several enum types share a class) */
enum {
    PK_DIGGING,          /* ParticleDigging / ParticleBlockDust */
    PK_BREAKING,         /* ParticleBreaking (item sprite) */
    PK_BARRIER,          /* Barrier */
    PK_SMOKE,            /* ParticleSmokeNormal / ParticleSmokeLarge */
    PK_EXPLOSION,        /* ParticleExplosion / ParticleSpit */
    PK_EXPLOSION_LARGE,  /* ParticleExplosionLarge */
    PK_EXPLOSION_HUGE,   /* ParticleExplosionHuge (emitter) */
    PK_FLAME,            /* ParticleFlame */
    PK_LAVA,             /* ParticleLava */
    PK_REDSTONE,         /* ParticleRedstone */
    PK_SNOW_SHOVEL,      /* ParticleSnowShovel */
    PK_CLOUD,            /* ParticleCloud */
    PK_CRIT,             /* ParticleCrit (+ magic crit, damage indicator) */
    PK_HEART,            /* ParticleHeart (+ angry villager) */
    PK_NOTE,             /* ParticleNote */
    PK_PORTAL,           /* ParticlePortal */
    PK_ENCHANT,          /* ParticleEnchantmentTable */
    PK_SPELL,            /* ParticleSpell (+ instant/mob/ambient/witch) */
    PK_SUSPEND,          /* ParticleSuspend */
    PK_SUSPENDED_TOWN,   /* ParticleSuspendedTown (+ happy villager) */
    PK_BUBBLE,           /* ParticleBubble */
    PK_RAIN,             /* ParticleRain / ParticleSplash */
    PK_WAKE,             /* ParticleWaterWake */
    PK_DRIP,             /* ParticleDrip */
    PK_SIMPLE_ANIM,      /* ParticleSimpleAnimated: end rod, totem, firework spark */
    PK_DRAGON_BREATH,    /* ParticleDragonBreath */
    PK_FALLING_DUST,     /* ParticleFallingDust */
    PK_SWEEP,            /* ParticleSweepAttack */
    PK_FOOTSTEP,         /* ParticleFootStep */
    PK_FW_STARTER,       /* ParticleFirework.Starter (emitter, draws nothing) */
    PK_FW_OVERLAY,       /* ParticleFirework.Overlay (the flash) */
    PK_ITEM_PICKUP,      /* ParticleItemPickup: the collected entity flying into the collector */
    PK_MOB_APPEARANCE,   /* ParticleMobAppearance: the elder guardian face */
    PK_NONE              /* spawned but never drawn */
};

typedef struct {
    int type;               /* PT_* the caller asked for, -1 for locally spawned digging particles */
    uint8_t kind, layer, disable_depth, no_collide_move;
    double x, y, z, px, py, pz, mx, my, mz;
    float r, g, b, a;
    float scale, o_size;
    int age, max_age;       /* max_age is a countdown for the classes that decrement it */
    float gravity;
    uint8_t on_ground, collide;
    float width, height;
    const Sprite *sprite;   /* layer 1: block/item sprite */
    float u_jit, v_jit;
    int tex_index;          /* layer 0: particles.png cell */
    /* per-class extras */
    double cx, cy, cz;      /* ParticlePortal / ParticleEnchantmentTable anchor */
    int bob;                /* ParticleDrip.bobTimer */
    uint8_t lava;           /* ParticleDrip material == LAVA */
    float fr, fg, fb; uint8_t fading;      /* ParticleSimpleAnimated colour fade */
    float friction, y_accel;
    int tex_base, frames;                  /* ParticleSimpleAnimated */
    float angle, prev_angle, rot_speed;    /* ParticleFallingDust */
    int life, lifetime;                    /* layer 3 classes */
    float size;                            /* ParticleExplosionLarge / ParticleSweepAttack */
    int bx, by, bz;                        /* ParticleDigging source block (getBrightnessForRender) */
    uint8_t expired;
    uint8_t trail, twinkle;                /* ParticleFirework.Spark */
    int fw_slot;                           /* ParticleFirework.Starter: index into fw_rockets */
    Entity *snap;                          /* ParticleItemPickup: copy of the collected entity (owned) */
    int target_id;                         /* ParticleItemPickup: the collector */
    double tx, ty, tz, ltx, lty, ltz;      /* the collector's pos / lastTickPos when last seen */
    float y_off;                           /* ParticleItemPickup.yOffset */
} Particle;

/* the Explosions list of a rocket being shown by a Starter, copied out of the NBT */
#define FW_MAX_EXPL 8
#define FW_MAX_COL 16
typedef struct {
    int used, count, twinkle;
    struct { int type, trail, flicker, ncol, nfade; int col[FW_MAX_COL], fade[FW_MAX_COL]; } ex[FW_MAX_EXPL];
} FwRocket;
static FwRocket fw_rockets[32];

float liquid_height_percent(int level);   /* blocks_liquids.c */

/* ParticleManager.fxLayers: every live particle in one array in insertion order; the layer and depth list a particle
 * belongs to (list_of) decide the draw passes and the 16384-per-list cap. New particles wait in the queue
 * (ParticleManager.queue) until the end of the next particles_tick, so they are neither ticked nor drawn before. */
#define LIST_CAP 16384
static Particle *parts;
static int part_count, part_cap;
static Particle *pqueue;
static int queue_count, queue_cap;
/* ParticleManager.particleEmitters */
typedef struct { int entity_id, type, age, lifetime; double x, min_y, z; float width, height; } Emitter;
static Emitter *emitters;
static int emitter_count, emitter_cap;
static JRandom prand;
static int prand_ready;
/* camera position cached by particles_render, used for RenderGlobal.spawnParticle0's 32-block range cull */
static double cam_px, cam_py, cam_pz;
static float cam_yaw;
static int cam_valid;
static Player *cam_player;   /* the viewer of the last frame: range checks use its render view entity's position */

/* RenderGlobal.spawnParticle0 / WorldClient.playSound: the render view entity's current position */
static int view_pos(double *x, double *y, double *z) {
    if (cam_player) {
        Entity *v = rw_view_entity(cam_player);
        if (v) { *x = v->posX; *y = v->posY; *z = v->posZ; return 1; }
    }
    if (!cam_valid) return 0;
    *x = cam_px; *y = cam_py; *z = cam_pz;
    return 1;
}

static void prand_init(void) { if (!prand_ready) { jr_seed(&prand, 42); prand_ready = 1; } }
static double rnd(void) { prand_init(); return jr_next_double(&prand); }
static float rndf(void) { prand_init(); return jr_next_float(&prand); }
/* rand.nextDouble() - rand.nextDouble() (and the float form), the left one drawn first as Java does */
static double rnd_diff(void) { double a = rnd(); return a - rnd(); }
static float rndf_diff(void) { float a = rndf(); return a - rndf(); }

/* ------------------------------------------------------------------ construction */

/* Particle(World, x, y, z): no motion, jitter/scale/maxAge randomisation, 0.2x0.2 box. */
static Particle *new_particle3(double x, double y, double z) {
    prand_init();
    if (queue_count == queue_cap) {
        queue_cap = queue_cap ? queue_cap * 2 : 256;
        pqueue = xrealloc(pqueue, sizeof *pqueue * (size_t)queue_cap);
    }
    Particle *p = &pqueue[queue_count++];
    memset(p, 0, sizeof *p);
    p->x = p->px = x; p->y = p->py = y; p->z = p->pz = z;
    p->r = p->g = p->b = p->a = 1.0f;
    p->collide = 1;
    p->width = p->height = 0.2f;
    p->friction = 0.91f;
    p->u_jit = jr_next_float(&prand) * 3.0f;
    p->v_jit = jr_next_float(&prand) * 3.0f;
    p->scale = (jr_next_float(&prand) * 0.5f + 0.5f) * 2.0f;
    p->max_age = (int)(4.0f / (jr_next_float(&prand) * 0.9f + 0.1f));
    return p;
}

/* Particle(World, x, y, z, vx, vy, vz): the normalised random kick shared by most factories. */
static Particle *new_particle6(double x, double y, double z, double vx, double vy, double vz) {
    Particle *p = new_particle3(x, y, z);
    p->mx = vx + (rnd() * 2.0 - 1.0) * (double)0.4f;
    p->my = vy + (rnd() * 2.0 - 1.0) * (double)0.4f;
    p->mz = vz + (rnd() * 2.0 - 1.0) * (double)0.4f;
    float f = (float)(rnd() + rnd() + 1.0) * 0.15f;
    float len = (float)sqrt(p->mx * p->mx + p->my * p->my + p->mz * p->mz);
    if (len == 0.0f) len = 1.0f;
    p->mx = p->mx / (double)len * (double)f * (double)0.4f;
    p->my = p->my / (double)len * (double)f * (double)0.4f + (double)0.1f;
    p->mz = p->mz / (double)len * (double)f * (double)0.4f;
    return p;
}

static void set_size(Particle *p, float w, float h) { p->width = w; p->height = h; }

/* ------------------------------------------------------------------ ParticleDigging / ParticleBlockDust */

static Particle *add_digging(World *w, double x, double y, double z, double vx, double vy, double vz,
                             BState s, int bx, int by, int bz, int use_velocity) {
    Particle *p = new_particle6(x, y, z, vx, vy, vz);
    if (use_velocity) { p->mx = vx; p->my = vy; p->mz = vz; }   /* ParticleBlockDust overrides motion */
    p->type = -1;
    p->kind = PK_DIGGING;
    p->layer = 1;
    p->sprite = models_particle_sprite(s);
    p->gravity = 1.0f;
    p->r = p->g = p->b = 0.6f;
    p->scale /= 2.0f;
    p->bx = bx; p->by = by; p->bz = bz;
    /* ParticleDigging.init/setBlockPos: grass keeps the flat 0.6 grey, everything else is tinted */
    if (BS_ID(s) != 2) {
        int c = block_color_multiplier(s, w, bx, by, bz, 0);
        p->r *= (float)(c >> 16 & 255) / 255.0f;
        p->g *= (float)(c >> 8 & 255) / 255.0f;
        p->b *= (float)(c & 255) / 255.0f;
    }
    return p;
}

void particles_add_block_destroy(World *w, int x, int y, int z, BState s) {
    thread_guard_client_only("particles_add_block_destroy");
    if (g_options.particles == 2) return;
    const Block *b = bs_block(s);
    BState actual = b->cls->actual_state(b, s, w, x, y, z);
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            for (int k = 0; k < 4; k++) {
                double px = ((double)i + 0.5) / 4.0, py = ((double)j + 0.5) / 4.0, pz = ((double)k + 0.5) / 4.0;
                add_digging(w, x + px, y + py, z + pz, px - 0.5, py - 0.5, pz - 0.5, actual, x, y, z, 0);
            }
}

void particles_add_block_hit(World *w, int x, int y, int z, Facing face) {
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    if (b->cls->render_type(b, s) == RENDER_INVISIBLE) return;
    AABB bb = b->cls->bounding_box(b, s, w, x, y, z);
    prand_init();
    double px = x + jr_next_double(&prand) * (bb.maxX - bb.minX - 0.2) + 0.1 + bb.minX;
    double py = y + jr_next_double(&prand) * (bb.maxY - bb.minY - 0.2) + 0.1 + bb.minY;
    double pz = z + jr_next_double(&prand) * (bb.maxZ - bb.minZ - 0.2) + 0.1 + bb.minZ;
    switch (face) {
    case FACE_DOWN: py = y + bb.minY - 0.1; break;
    case FACE_UP: py = y + bb.maxY + 0.1; break;
    case FACE_NORTH: pz = z + bb.minZ - 0.1; break;
    case FACE_SOUTH: pz = z + bb.maxZ + 0.1; break;
    case FACE_WEST: px = x + bb.minX - 0.1; break;
    case FACE_EAST: px = x + bb.maxX + 0.1; break;
    }
    Particle *p = add_digging(w, px, py, pz, 0, 0, 0, b->cls->actual_state(b, s, w, x, y, z), x, y, z, 0);
    /* multiplyVelocity(0.2f).multipleParticleScaleBy(0.6f) */
    p->mx *= (double)0.2f; p->my = (p->my - (double)0.1f) * (double)0.2f + (double)0.1f; p->mz *= (double)0.2f;
    p->scale *= 0.6f;
    set_size(p, 0.2f * 0.6f, 0.2f * 0.6f);
}

/* ------------------------------------------------------------------ spawn */

/* World.getClosestPlayer(x, y, z, distance, false): the nearest player within distance (spectators count) */
static Entity *closest_player(World *w, double x, double y, double z, double dist) {
    Entity *best = NULL;
    double bd = -1.0;
    for (int i = 0; i < world_player_count(w); i++) {
        Entity *e = world_player_at(w, i);
        if (e->kind != ENT_PLAYER || e->isDead) continue;
        double dx = e->posX - x, dy = e->posY - y, dz = e->posZ - z, d = dx * dx + dy * dy + dz * dz;
        if ((dist < 0.0 || d < dist * dist) && (bd == -1.0 || d < bd)) { bd = d; best = e; }
    }
    return best;
}

/* the item / orb / arrow a pickup spawned ITEM_TAKE for: the entity standing exactly at (x, y, z) */
static Entity *find_collected(World *w, double x, double y, double z, int collector) {
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (e->id == collector || e->kind == ENT_PLAYER) continue;
        if (e->posX == x && e->posY == y && e->posZ == z) return e;
    }
    return NULL;
}

/* a detached copy of a collected entity for ParticleItemPickup: the per-type state and the stack are duplicated,
 * links to other entities and NBT are dropped; count > 0 is the number of items taken (SPacketCollectItem amount) */
static Entity *snapshot_entity(const Entity *src, int count) {
    Entity *e = xmalloc(sizeof *e);
    *e = *src;
    e->raw_nbt = NULL;
    e->custom_name = NULL;
    e->lv = NULL;
    e->riding = NULL;
    e->passengers = NULL;   /* a display copy carries no passengers */
    e->passenger_count = 0;
    e->passenger_cap = 0;
    e->player = NULL;
    e->item = stack_copy(&src->item);
    if (count > 0 && e->kind == ENT_ITEM) e->item.count = count;
    e->data = NULL;
    if (src->data && src->type && src->type->data_size) {
        e->data = xmalloc(src->type->data_size);
        memcpy(e->data, src->data, src->type->data_size);
    }
    e->isDead = 0;
    return e;
}

/* EnumParticleTypes.shouldIgnoreRange */
static int ignores_range(int type) {
    return type == PT_EXPLOSION_NORMAL || type == PT_EXPLOSION_LARGE || type == PT_EXPLOSION_HUGE ||
           type == PT_MOB_APPEARANCE || type == PT_DAMAGE_INDICATOR || type == PT_SWEEP_ATTACK || type == PT_SPIT;
}

/* RenderGlobal.calculateParticleLevel: "decreased" drops one particle in three, "minimal" drops them all - but for
 * an always-visible particle (minimise) one in ten under "minimal" is treated as "decreased". Both rolls are the
 * client World's rand (this.world.rand), as vanilla's are. */
static int particle_level_drops(World *w, int minimise) {
    JRandom *r = w ? &w->rand : &prand;
    prand_init();
    int n = g_options.particles;   /* 0 all, 1 decreased, 2 minimal */
    if (minimise && n == 2 && jr_next_int_n(r, 10) == 0) n = 1;
    if (n == 1 && jr_next_int_n(r, 3) == 0) n = 2;
    return n > 1;
}

static void make_simple_anim(Particle *p, int tex_base, int frames, float y_accel) {
    p->kind = PK_SIMPLE_ANIM;
    p->tex_base = tex_base;
    p->frames = frames;
    p->y_accel = y_accel;
    p->disable_depth = 1;
    p->friction = 0.91f;
}

/* ParticleFirework.Spark(world, x, y, z, vx, vy, vz): a ParticleSimpleAnimated with frames 160..167 */
static Particle *fw_spark(double x, double y, double z, double vx, double vy, double vz) {
    Particle *p = new_particle3(x, y, z);
    p->type = PT_FIREWORKS_SPARK;
    p->mx = vx; p->my = vy; p->mz = vz;
    p->scale *= 0.75f;
    make_simple_anim(p, 160, 8, -0.004f);
    p->max_age = 48 + jr_next_int_n(&prand, 12);
    return p;
}

static void set_rgb(float *r, float *g, float *b, int c) {
    *r = (float)((c & 0xFF0000) >> 16) / 255.0f;
    *g = (float)((c & 0xFF00) >> 8) / 255.0f;
    *b = (float)(c & 0xFF) / 255.0f;
}

/* Starter.createParticle */
static void fw_create(const Particle *st, int ei, double vx, double vy, double vz) {
    const FwRocket *rk = &fw_rockets[st->fw_slot];
    int trail = rk->ex[ei].trail, flick = rk->ex[ei].flicker;
    Particle *q = fw_spark(st->x, st->y, st->z, vx, vy, vz);
    q->a = 0.99f;
    q->trail = (uint8_t)trail;
    q->twinkle = (uint8_t)flick;
    int n = rk->ex[ei].ncol;
    set_rgb(&q->r, &q->g, &q->b, rk->ex[ei].col[jr_next_int_n(&prand, n)]);
    if (rk->ex[ei].nfade > 0) {
        set_rgb(&q->fr, &q->fg, &q->fb, rk->ex[ei].fade[jr_next_int_n(&prand, rk->ex[ei].nfade)]);
        q->fading = 1;
    }
}

static double gauss(void) { prand_init(); return jr_next_gaussian(&prand); }

static void fw_ball(const Particle *st, int ei, double speed, int n) {
    for (int i = -n; i <= n; i++)
        for (int j = -n; j <= n; j++)
            for (int k = -n; k <= n; k++) {
                double a1 = rnd(), a2 = rnd(); double d5 = (double)j + (a1 - a2) * 0.5;
                double b1 = rnd(), b2 = rnd(); double d6 = (double)i + (b1 - b2) * 0.5;
                double c1 = rnd(), c2 = rnd(); double d7 = (double)k + (c1 - c2) * 0.5;
                double d8 = (double)(float)sqrt(d5 * d5 + d6 * d6 + d7 * d7) / speed + gauss() * 0.05;
                fw_create(st, ei, d5 / d8, d6 / d8, d7 / d8);
                if (i == -n || i == n || j == -n || j == n) continue;
                k += n * 2 - 1;
            }
}

static void fw_shaped(const Particle *st, int ei, double speed, const double (*pts)[2], int npts, int creeper) {
    double d2 = pts[0][0], d3 = pts[0][1];
    fw_create(st, ei, d2 * speed, d3 * speed, 0.0);
    float f = rndf() * 3.1415927f;
    double d4 = creeper ? 0.034 : 0.34;
    for (int i = 0; i < 3; i++) {
        double d5 = (double)f + (double)((float)i * 3.1415927f) * d4;
        double d6 = d2, d7 = d3;
        for (int j = 1; j < npts; j++) {
            double d8 = pts[j][0], d9 = pts[j][1];
            for (double d10 = 0.25; d10 <= 1.0; d10 += 0.25) {
                double d11 = (d6 + (d8 - d6) * d10) * speed;
                double d12 = (d7 + (d9 - d7) * d10) * speed;
                double d13 = d11 * sin(d5);
                d11 *= cos(d5);
                for (double d14 = -1.0; d14 <= 1.0; d14 += 2.0) fw_create(st, ei, d11 * d14, d12, d13 * d14);
            }
            d6 = d8; d7 = d9;
        }
    }
}

static void fw_burst(const Particle *st, int ei) {
    double d = gauss() * 0.05, d2 = gauss() * 0.05;
    for (int i = 0; i < 70; i++) {
        double d3 = st->mx * 0.5 + gauss() * 0.15 + d;
        double d4 = st->mz * 0.5 + gauss() * 0.15 + d2;
        double d5 = st->my * 0.5 + rnd() * 0.5;
        fw_create(st, ei, d3, d5, d4);
    }
}

/* WorldClient.playSound(..., distanceDelay = true): beyond 10 blocks the sound arrives sqrt(d)/40 seconds late */
static void fw_sound(const char *ev, const Particle *p, float pitch) {
    int delay = 0;
    double vx, vy, vz;
    if (view_pos(&vx, &vy, &vz)) {
        double dx = vx - p->x, dy = vy - p->y, dz = vz - p->z, d = dx * dx + dy * dy + dz * dz;
        if (d > 100.0) delay = (int)(sqrt(d) / 40.0 * 20.0);
    }
    sound_play_delayed(ev, SC_AMBIENT, (float)p->x, (float)p->y, (float)p->z, 20.0f, pitch, delay);
}

static int fw_far(const Particle *p) {
    double vx, vy, vz;
    if (!view_pos(&vx, &vy, &vz)) return 1;
    double dx = vx - p->x, dy = vy - p->y, dz = vz - p->z;
    return !(dx * dx + dy * dy + dz * dz < 256.0);
}

/* ParticleFirework.Starter.onUpdate: blast sound on the first tick, one explosion every other tick with its flash,
 * the twinkle sound at the end */
static void fw_starter_tick(World *w, Particle *p) {
    (void)w;
    FwRocket *rk = &fw_rockets[p->fw_slot];
    int n = rk->count;
    if (p->life == 0 && n > 0) {
        int large = n >= 3;
        for (int i = 0; i < n && !large; i++) if (rk->ex[i].type == 1) large = 1;
        int is_far = fw_far(p);
        const char *ev = large ? (is_far ? "entity.firework.large_blast_far" : "entity.firework.large_blast")
                               : (is_far ? "entity.firework.blast_far" : "entity.firework.blast");
        fw_sound(ev, p, 0.95f + rndf() * 0.1f);
    }
    if (p->life % 2 == 0 && p->life / 2 < n) {
        int i = p->life / 2;
        static const double STAR[6][2] = {{0.0, 1.0}, {0.3455, 0.309}, {0.9511, 0.309}, {0.3795918367346939, -0.12653061224489795},
                                          {0.6122448979591837, -0.8040816326530612}, {0.0, -0.35918367346938773}};
        static const double CREEPER[12][2] = {{0.0, 0.2}, {0.2, 0.2}, {0.2, 0.6}, {0.6, 0.6}, {0.6, 0.2}, {0.2, 0.2},
                                              {0.2, 0.0}, {0.4, 0.0}, {0.4, -0.6}, {0.2, -0.6}, {0.2, -0.4}, {0.0, -0.4}};
        switch (rk->ex[i].type) {
        case 1: fw_ball(p, i, 0.5, 4); break;
        case 2: fw_shaped(p, i, 0.5, STAR, 6, 0); break;
        case 3: fw_shaped(p, i, 0.5, CREEPER, 12, 1); break;
        case 4: fw_burst(p, i); break;
        default: fw_ball(p, i, 0.25, 2); break;
        }
        Particle st = *p;
        Particle *o = new_particle3(st.x, st.y, st.z);
        o->type = PT_FIREWORKS_SPARK;
        o->kind = PK_FW_OVERLAY;
        o->max_age = 4;
        set_rgb(&o->r, &o->g, &o->b, rk->ex[i].col[0]);
    }
    if (++p->life > p->max_age) {
        if (rk->twinkle)
            fw_sound(fw_far(p) ? "entity.firework.twinkle_far" : "entity.firework.twinkle", p, 0.9f + rndf() * 0.15f);
        rk->used = 0;
        p->expired = 1;
    }
}

/* World.makeFireworks (client, from the rocket's entity status 17): tag is the rocket item's "Fireworks" compound */
void particles_firework(World *w, double x, double y, double z, double vx, double vy, double vz, const Nbt *fireworks) {
    (void)w;
    const Nbt *list = fireworks ? nbt_get(fireworks, "Explosions") : NULL;
    int slot = -1;
    for (int i = 0; i < 32; i++) if (!fw_rockets[i].used) { slot = i; break; }
    if (slot < 0) return;
    FwRocket *rk = &fw_rockets[slot];
    memset(rk, 0, sizeof *rk);
    rk->used = 1;
    Particle *p = new_particle6(x, y, z, 0, 0, 0);
    p->type = PT_FIREWORKS_SPARK;
    p->kind = PK_FW_STARTER;
    p->layer = 4;
    p->collide = 0;
    p->mx = vx; p->my = vy; p->mz = vz;
    p->fw_slot = slot;
    p->max_age = 8;
    if (list && list->type == TAG_LIST && list->count > 0) {
        rk->count = list->count < FW_MAX_EXPL ? list->count : FW_MAX_EXPL;
        p->max_age = list->count * 2 - 1;
        for (int i = 0; i < rk->count; i++) {
            const Nbt *e = list->children[i];
            rk->ex[i].type = (int)nbt_int(e, "Type", 0);
            rk->ex[i].trail = nbt_int(e, "Trail", 0) != 0;
            rk->ex[i].flicker = nbt_int(e, "Flicker", 0) != 0;
            const Nbt *c = nbt_get(e, "Colors"), *f = nbt_get(e, "FadeColors");
            if (c && c->type == TAG_INT_ARRAY)
                for (int k = 0; k < c->count && k < FW_MAX_COL; k++) rk->ex[i].col[rk->ex[i].ncol++] = c->ints[k];
            if (f && f->type == TAG_INT_ARRAY)
                for (int k = 0; k < f->count && k < FW_MAX_COL; k++) rk->ex[i].fade[rk->ex[i].nfade++] = f->ints[k];
            if (rk->ex[i].ncol == 0) rk->ex[i].col[rk->ex[i].ncol++] = 0x1E1B1B;   /* ItemDye.DYE_COLORS[0] */
        }
        for (int i = 0; i < list->count; i++)
            if (nbt_int(list->children[i], "Flicker", 0)) { rk->twinkle = 1; p->max_age += 15; break; }
    }
}

void particles_spawn(World *w, int type, double x, double y, double z, double vx, double vy, double vz, int param) {
    if (w && !w->rendered) return;          /* not the World the renderer is showing: see particles_emit_at_entity */
    thread_guard_client_only("particles_spawn");
    /* RenderGlobal.spawnParticle0: cull beyond 32 blocks and honour the particles option, unless the type ignores the
     * range or the caller asked for it (ignoreRange: SPacketParticles' long distance flag); ParticleItemPickup is
     * added with addEffect directly, so neither applies to it */
    int long_distance = (type & PT_FLAG_LONG_DISTANCE) != 0, minimise = (type & PT_FLAG_ALWAYS_VISIBLE) != 0;
    type &= ~(PT_FLAG_LONG_DISTANCE | PT_FLAG_ALWAYS_VISIBLE);
    if (type != PT_ITEM_TAKE) {
        double vx0, vy0, vz0;
        if (view_pos(&vx0, &vy0, &vz0)) {
            /* calculateParticleLevel comes first, so its rolls are made whether or not the particle is then kept */
            int drops = particle_level_drops(w, minimise);
            if (!ignores_range(type) && !long_distance) {
                double dx = vx0 - x, dy = vy0 - y, dz = vz0 - z;
                if (dx * dx + dy * dy + dz * dz > 1024.0) return;
                if (drops) return;
                /* UltraFPS "Particle Distance": after vanilla's checks, so its rolls above are made all the same */
                if (g_ultrafps && dx * dx + dy * dy + dz * dz > ultra_particle_distance_sq()) return;
            }
        }
    }

    /* the three types whose behaviour is a block/item sprite go through their own constructors */
    if (type == PT_BLOCK_CRACK || type == PT_BLOCK_DUST) {
        BState s = block_state_from_legacy(param & 4095, param >> 12 & 15);
        const Block *b = bs_block(s);
        if (b->cls->render_type(b, s) == RENDER_INVISIBLE) return;
        add_digging(w, x, y, z, vx, vy, vz, s, floor_i(x), floor_i(y), floor_i(z), type == PT_BLOCK_DUST);
        return;
    }
    if (type == PT_ITEM_CRACK || type == PT_SNOWBALL || type == PT_SLIME || type == PT_BARRIER) {
        int item_id, damage = 0;
        switch (type) {
        case PT_SNOWBALL: item_id = 332; break;               /* Items.SNOWBALL */
        case PT_SLIME:    item_id = 341; break;               /* Items.SLIME_BALL */
        case PT_BARRIER:  item_id = 166; break;               /* Blocks.BARRIER */
        default:          item_id = param & 0xFFFF; damage = (param >> 16) & 0xFFFF; break;
        }
        const BakedModel *m = models_get_item(item_id, damage);
        Particle *p = new_particle6(x, y, z, 0, 0, 0);   /* every ParticleBreaking/Barrier ctor passes 0,0,0 */
        p->type = type;
        p->layer = 1;
        p->sprite = m ? models_sprite(m->particle_sprite) : models_missing_sprite();
        p->r = p->g = p->b = 1.0f;
        if (type == PT_BARRIER) {
            p->kind = PK_BARRIER;
            p->mx = p->my = p->mz = 0.0;
            p->gravity = 0.0f;
            p->max_age = 80;
        } else {
            p->kind = PK_BREAKING;
            p->gravity = 1.0f;   /* Blocks.SNOW.blockParticleGravity */
            p->scale /= 2.0f;
            if (type == PT_ITEM_CRACK) {   /* the 9-arg ParticleBreaking constructor adds the velocity */
                p->mx = p->mx * (double)0.1f + vx; p->my = p->my * (double)0.1f + vy; p->mz = p->mz * (double)0.1f + vz;
            }
        }
        return;
    }

    switch (type) {
    case PT_SMOKE_NORMAL: case PT_SMOKE_LARGE: {
        float f = type == PT_SMOKE_LARGE ? 2.5f : 1.0f;
        Particle *p = new_particle6(x, y, z, 0, 0, 0);
        p->type = type; p->kind = PK_SMOKE;
        p->mx = p->mx * (double)0.1f + vx; p->my = p->my * (double)0.1f + vy; p->mz = p->mz * (double)0.1f + vz;
        p->r = p->g = p->b = (float)(rnd() * (double)0.3f);
        p->scale *= 0.75f * f;
        p->o_size = p->scale;
        p->max_age = (int)((float)(int)(8.0 / (rnd() * 0.8 + 0.2)) * f);
        break;
    }
    case PT_EXPLOSION_NORMAL: case PT_SPIT: {
        Particle *p = new_particle6(x, y, z, vx, vy, vz);
        p->type = type; p->kind = PK_EXPLOSION;
        p->mx = vx + (rnd() * 2.0 - 1.0) * (double)0.05f;
        p->my = vy + (rnd() * 2.0 - 1.0) * (double)0.05f;
        p->mz = vz + (rnd() * 2.0 - 1.0) * (double)0.05f;
        p->r = p->g = p->b = rndf() * 0.3f + 0.7f;
        p->scale = rndf() * rndf() * 6.0f + 1.0f;
        p->max_age = (int)(16.0 / ((double)rndf() * 0.8 + 0.2)) + 2;
        if (type == PT_SPIT) p->gravity = 0.5f;
        break;
    }
    case PT_EXPLOSION_LARGE: {
        Particle *p = new_particle6(x, y, z, 0, 0, 0);
        p->type = type; p->kind = PK_EXPLOSION_LARGE; p->layer = 3;
        p->lifetime = 6 + jr_next_int_n(&prand, 4);
        p->r = p->g = p->b = rndf() * 0.6f + 0.4f;
        p->size = 1.0f - (float)vx * 0.5f;
        p->collide = 0;
        break;
    }
    case PT_EXPLOSION_HUGE: {
        Particle *p = new_particle6(x, y, z, 0, 0, 0);
        p->type = type; p->kind = PK_EXPLOSION_HUGE; p->layer = 4;   /* emitter: layer 1 in vanilla but renders nothing */
        p->lifetime = 8;
        p->collide = 0;
        break;
    }
    case PT_FLAME: {
        Particle *p = new_particle6(x, y, z, vx, vy, vz);
        p->type = type; p->kind = PK_FLAME; p->no_collide_move = 1;
        p->mx = p->mx * (double)0.01f + vx;
        p->my = p->my * (double)0.01f + vy;
        p->mz = p->mz * (double)0.01f + vz;
        p->x += (double)(rndf_diff() * 0.05f);
        p->y += (double)(rndf_diff() * 0.05f);
        p->z += (double)(rndf_diff() * 0.05f);
        p->px = p->x; p->py = p->y; p->pz = p->z;
        p->o_size = p->scale;
        p->max_age = (int)(8.0 / (rnd() * 0.8 + 0.2)) + 4;
        p->tex_index = 48;
        break;
    }
    case PT_LAVA: {
        Particle *p = new_particle6(x, y, z, 0, 0, 0);
        p->type = type; p->kind = PK_LAVA;
        p->mx *= (double)0.8f; p->mz *= (double)0.8f;
        p->my = rndf() * 0.4f + 0.05f;
        p->scale *= rndf() * 2.0f + 0.2f;
        p->o_size = p->scale;
        p->max_age = (int)(16.0 / (rnd() * 0.8 + 0.2));
        p->tex_index = 49;
        break;
    }
    case PT_REDSTONE: {
        Particle *p = new_particle6(x, y, z, 0, 0, 0);
        p->type = type; p->kind = PK_REDSTONE;
        p->mx *= (double)0.1f; p->my *= (double)0.1f; p->mz *= (double)0.1f;
        float cr = vx == 0.0 ? 1.0f : (float)vx, cg = (float)vy, cb = (float)vz;
        float f5 = rndf() * 0.4f + 0.6f;
        p->r = ((float)(rnd() * (double)0.2f) + 0.8f) * cr * f5;
        p->g = ((float)(rnd() * (double)0.2f) + 0.8f) * cg * f5;
        p->b = ((float)(rnd() * (double)0.2f) + 0.8f) * cb * f5;
        p->scale *= 0.75f;
        p->o_size = p->scale;
        p->max_age = (int)(8.0 / (rnd() * 0.8 + 0.2));
        break;
    }
    case PT_SNOW_SHOVEL: {
        Particle *p = new_particle6(x, y, z, vx, vy, vz);
        p->type = type; p->kind = PK_SNOW_SHOVEL;
        p->mx = p->mx * (double)0.1f + vx; p->my = p->my * (double)0.1f + vy; p->mz = p->mz * (double)0.1f + vz;
        p->r = p->g = p->b = 1.0f - (float)(rnd() * (double)0.3f);
        p->scale *= 0.75f;
        p->o_size = p->scale;
        p->max_age = (int)(8.0 / (rnd() * 0.8 + 0.2));
        break;
    }
    case PT_CLOUD: {
        Particle *p = new_particle6(x, y, z, 0, 0, 0);
        p->type = type; p->kind = PK_CLOUD;
        p->mx = p->mx * (double)0.1f + vx; p->my = p->my * (double)0.1f + vy; p->mz = p->mz * (double)0.1f + vz;
        p->r = p->g = p->b = 1.0f - (float)(rnd() * (double)0.3f);
        p->scale *= 0.75f * 2.5f;
        p->o_size = p->scale;
        p->max_age = (int)((float)(int)(8.0 / (rnd() * 0.8 + 0.3)) * 2.5f);
        break;
    }
    case PT_CRIT: case PT_CRIT_MAGIC: case PT_DAMAGE_INDICATOR: {
        Particle *p = new_particle6(x, y, z, 0, 0, 0);
        p->type = type; p->kind = PK_CRIT;
        p->mx *= (double)0.1f; p->my *= (double)0.1f; p->mz *= (double)0.1f;
        p->mx += vx * 0.4; p->my += (type == PT_DAMAGE_INDICATOR ? vy + 1.0 : vy) * 0.4; p->mz += vz * 0.4;
        p->r = p->g = p->b = (float)(rnd() * (double)0.3f + (double)0.6f);
        p->scale *= 0.75f;
        p->o_size = p->scale;
        p->max_age = (int)(6.0 / (rnd() * 0.8 + 0.6));
        p->tex_index = 65;
        if (type == PT_CRIT_MAGIC) { p->r *= 0.3f; p->g *= 0.8f; p->tex_index = 66; }
        if (type == PT_DAMAGE_INDICATOR) { p->max_age = 20; p->tex_index = 67; }
        break;
    }
    case PT_HEART: case PT_VILLAGER_ANGRY: {
        Particle *p = new_particle6(x, type == PT_VILLAGER_ANGRY ? y + 0.5 : y, z, 0, 0, 0);
        p->type = type; p->kind = PK_HEART;
        p->mx *= (double)0.01f; p->my *= (double)0.01f; p->mz *= (double)0.01f;
        p->my += 0.1;
        p->scale *= 0.75f * 2.0f;
        p->o_size = p->scale;
        p->max_age = 16;
        p->tex_index = type == PT_VILLAGER_ANGRY ? 81 : 80;
        break;
    }
    case PT_NOTE: {
        Particle *p = new_particle6(x, y, z, 0, 0, 0);
        p->type = type; p->kind = PK_NOTE;
        p->mx *= (double)0.01f; p->my *= (double)0.01f; p->mz *= (double)0.01f;
        p->my += 0.2;
        float n = (float)vx;
        p->r = mh_sin((n + 0.0f) * 6.2831855f) * 0.65f + 0.35f;
        p->g = mh_sin((n + 0.33333334f) * 6.2831855f) * 0.65f + 0.35f;
        p->b = mh_sin((n + 0.6666667f) * 6.2831855f) * 0.65f + 0.35f;
        p->scale *= 0.75f * 2.0f;
        p->o_size = p->scale;
        p->max_age = 6;
        p->tex_index = 64;
        break;
    }
    case PT_PORTAL: {
        Particle *p = new_particle6(x, y, z, vx, vy, vz);
        p->type = type; p->kind = PK_PORTAL; p->no_collide_move = 1;
        p->mx = vx; p->my = vy; p->mz = vz;
        p->x = p->px = x; p->y = p->py = y; p->z = p->pz = z;
        p->cx = x; p->cy = y; p->cz = z;
        float f = rndf() * 0.6f + 0.4f;
        p->scale = p->o_size = rndf() * 0.2f + 0.5f;
        p->r = f * 0.9f; p->g = f * 0.3f; p->b = f;
        p->max_age = (int)(rnd() * 10.0) + 40;
        p->tex_index = (int)(rnd() * 8.0);
        break;
    }
    case PT_ENCHANTMENT_TABLE: {
        Particle *p = new_particle6(x, y, z, vx, vy, vz);
        p->type = type; p->kind = PK_ENCHANT; p->no_collide_move = 1;
        p->mx = vx; p->my = vy; p->mz = vz;
        p->cx = x; p->cy = y; p->cz = z;
        p->px = p->x = x + vx; p->py = p->y = y + vy; p->pz = p->z = z + vz;
        float f = rndf() * 0.6f + 0.4f;
        p->scale = p->o_size = rndf() * 0.5f + 0.2f;
        p->r = 0.9f * f; p->g = 0.9f * f; p->b = f;
        p->max_age = (int)(rnd() * 10.0) + 30;
        p->tex_index = (int)(rnd() * 26.0 + 1.0 + 224.0);
        break;
    }
    case PT_SPELL: case PT_SPELL_INSTANT: case PT_SPELL_MOB: case PT_SPELL_MOB_AMBIENT: case PT_SPELL_WITCH: {
        double rv0 = rnd();
        double rv1 = rnd();
        Particle *p = new_particle6(x, y, z, 0.5 - rv0, vy, 0.5 - rv1);
        p->type = type; p->kind = PK_SPELL; p->disable_depth = 1;
        p->my *= (double)0.2f;
        if (vx == 0.0 && vz == 0.0) { p->mx *= (double)0.1f; p->mz *= (double)0.1f; }
        p->scale *= 0.75f;
        p->max_age = (int)(8.0 / (rnd() * 0.8 + 0.2));
        p->tex_base = (type == PT_SPELL_INSTANT || type == PT_SPELL_WITCH) ? 144 : 128;
        if (type == PT_SPELL_WITCH) {
            float f = rndf() * 0.5f + 0.35f;
            p->r = 1.0f * f; p->g = 0.0f; p->b = 1.0f * f;
        } else if (type == PT_SPELL_MOB || type == PT_SPELL_MOB_AMBIENT) {
            p->r = (float)vx; p->g = (float)vy; p->b = (float)vz;
            if (type == PT_SPELL_MOB_AMBIENT) p->a = 0.15f;
        }
        break;
    }
    case PT_SUSPENDED: {
        Particle *p = new_particle6(x, y - 0.125, z, vx, vy, vz);
        p->type = type; p->kind = PK_SUSPEND;
        p->r = 0.4f; p->g = 0.4f; p->b = 0.7f;
        p->tex_index = 0;
        set_size(p, 0.01f, 0.01f);
        p->scale *= rndf() * 0.6f + 0.2f;
        p->mx = p->my = p->mz = 0.0;
        p->max_age = (int)(16.0 / (rnd() * 0.8 + 0.2));
        break;
    }
    case PT_SUSPENDED_DEPTH: case PT_TOWN_AURA: case PT_VILLAGER_HAPPY: {
        Particle *p = new_particle6(x, y, z, vx, vy, vz);
        p->type = type; p->kind = PK_SUSPENDED_TOWN; p->no_collide_move = 1;
        float f = rndf() * 0.1f + 0.2f;
        p->r = p->g = p->b = f;
        p->tex_index = 0;
        set_size(p, 0.02f, 0.02f);
        p->scale *= rndf() * 0.6f + 0.5f;
        p->mx *= (double)0.02f; p->my *= (double)0.02f; p->mz *= (double)0.02f;
        p->max_age = (int)(20.0 / (rnd() * 0.8 + 0.2));
        if (type == PT_VILLAGER_HAPPY) { p->tex_index = 82; p->r = p->g = p->b = 1.0f; }
        break;
    }
    case PT_WATER_BUBBLE: {
        Particle *p = new_particle6(x, y, z, vx, vy, vz);
        p->type = type; p->kind = PK_BUBBLE;
        p->tex_index = 32;
        set_size(p, 0.02f, 0.02f);
        p->scale *= rndf() * 0.6f + 0.2f;
        p->mx = vx * (double)0.2f + (rnd() * 2.0 - 1.0) * (double)0.02f;
        p->my = vy * (double)0.2f + (rnd() * 2.0 - 1.0) * (double)0.02f;
        p->mz = vz * (double)0.2f + (rnd() * 2.0 - 1.0) * (double)0.02f;
        p->max_age = (int)(8.0 / (rnd() * 0.8 + 0.2));
        break;
    }
    case PT_WATER_DROP: case PT_WATER_SPLASH: {
        Particle *p = new_particle6(x, y, z, 0, 0, 0);
        p->type = type; p->kind = PK_RAIN;
        p->mx *= (double)0.3f; p->my = rnd() * (double)0.2f + (double)0.1f; p->mz *= (double)0.3f;
        p->tex_index = 19 + jr_next_int_n(&prand, 4);
        set_size(p, 0.01f, 0.01f);
        p->gravity = 0.06f;
        p->max_age = (int)(8.0 / (rnd() * 0.8 + 0.2));
        if (type == PT_WATER_SPLASH) {
            p->gravity = 0.04f;
            p->tex_index += 1;   /* nextTextureIndexX is a plain ++, so 19..22 becomes 20..23 with no wrap */
            if (vy == 0.0 && (vx != 0.0 || vz != 0.0)) { p->mx = vx; p->my = vy + 0.1; p->mz = vz; }
        }
        break;
    }
    case PT_WATER_WAKE: {
        Particle *p = new_particle6(x, y, z, 0, 0, 0);
        p->type = type; p->kind = PK_WAKE;
        p->tex_index = 19;
        set_size(p, 0.01f, 0.01f);
        p->max_age = (int)(8.0 / (rnd() * 0.8 + 0.2));
        p->gravity = 0.0f;
        p->mx = vx; p->my = vy; p->mz = vz;
        break;
    }
    case PT_DRIP_WATER: case PT_DRIP_LAVA: {
        Particle *p = new_particle6(x, y, z, 0, 0, 0);
        p->type = type; p->kind = PK_DRIP;
        p->mx = p->my = p->mz = 0.0;
        p->lava = type == PT_DRIP_LAVA;
        if (p->lava) { p->r = 1.0f; p->g = 0.0f; p->b = 0.0f; }
        else { p->r = 0.0f; p->g = 0.0f; p->b = 1.0f; }
        p->tex_index = 113;
        set_size(p, 0.01f, 0.01f);
        p->gravity = 0.06f;
        p->max_age = (int)(64.0 / (rnd() * 0.8 + 0.2));
        p->bob = 40;
        break;
    }
    case PT_END_ROD: case PT_TOTEM: case PT_FIREWORKS_SPARK: {
        Particle *p = new_particle3(x, y, z);
        p->type = type;
        p->mx = vx; p->my = vy; p->mz = vz;
        p->scale *= 0.75f;
        if (type == PT_FIREWORKS_SPARK) {
            make_simple_anim(p, 160, 8, -0.004f);
            p->max_age = 48 + jr_next_int_n(&prand, 12);
            p->a = 0.99f;
        } else if (type == PT_END_ROD) {
            make_simple_anim(p, 176, 8, -5.0E-4f);
            p->no_collide_move = 1;
            p->max_age = 60 + jr_next_int_n(&prand, 12);
            p->fr = (float)(15916745 >> 16 & 255) / 255.0f;
            p->fg = (float)(15916745 >> 8 & 255) / 255.0f;
            p->fb = (float)(15916745 & 255) / 255.0f;
            p->fading = 1;
        } else {
            make_simple_anim(p, 176, 8, -0.05f);
            p->max_age = 60 + jr_next_int_n(&prand, 12);
            if (jr_next_int_n(&prand, 4) == 0) {
                p->r = 0.6f + rndf() * 0.2f; p->g = 0.6f + rndf() * 0.3f; p->b = rndf() * 0.2f;
            } else {
                p->r = 0.1f + rndf() * 0.2f; p->g = 0.4f + rndf() * 0.3f; p->b = rndf() * 0.2f;
            }
            p->friction = 0.6f;
        }
        break;
    }
    case PT_DRAGON_BREATH: {
        Particle *p = new_particle6(x, y, z, vx, vy, vz);
        p->type = type; p->kind = PK_DRAGON_BREATH;
        p->mx = vx; p->my = vy; p->mz = vz;
        p->r = 0.7176471f + rndf() * (0.8745098f - 0.7176471f);
        p->g = 0.0f;
        p->b = 0.8235294f + rndf() * (0.9764706f - 0.8235294f);
        p->scale *= 0.75f;
        p->o_size = p->scale;
        p->max_age = (int)(20.0 / ((double)rndf() * 0.8 + 0.2));
        break;
    }
    case PT_FALLING_DUST: {
        BState s = block_state_from_legacy(param & 4095, param >> 12 & 15);
        const Block *b = bs_block(s);
        if (BS_ID(s) != 0 && b->cls->render_type(b, s) == RENDER_INVISIBLE) return;
        int c = block_color_multiplier(s, w, floor_i(x), floor_i(y), floor_i(z), 0);
        /* BlockFalling.getDustColor overrides the tint: sand/red sand/gravel colours, black for the others */
        switch (BS_ID(s)) {
        case 12: c = (param >> 12 & 15) == 1 ? -5679071 : -2370656; break;   /* BlockSand.EnumType dust colours */
        case 13: c = -8356741; break;                                /* BlockGravel */
        case 122: case 145: case 252: c = -16777216; break;          /* dragon egg, anvil, concrete powder */
        default: break;
        }
        Particle *p = new_particle6(x, y, z, 0, 0, 0);
        p->type = type; p->kind = PK_FALLING_DUST;
        p->mx = p->my = p->mz = 0.0;
        p->r = (float)(c >> 16 & 255) / 255.0f;
        p->g = (float)(c >> 8 & 255) / 255.0f;
        p->b = (float)(c & 255) / 255.0f;
        p->scale *= 0.75f * 0.9f;
        p->o_size = p->scale;
        p->max_age = (int)((float)(int)(32.0 / (rnd() * 0.8 + 0.2)) * 0.9f);
        p->rot_speed = ((float)rnd() - 0.5f) * 0.1f;
        p->angle = (float)rnd() * 6.2831855f;
        break;
    }
    case PT_SWEEP_ATTACK: {
        Particle *p = new_particle6(x, y, z, 0, 0, 0);
        p->type = type; p->kind = PK_SWEEP; p->layer = 3;
        p->lifetime = 4;
        p->r = p->g = p->b = rndf() * 0.6f + 0.4f;
        p->size = 1.0f - (float)vx * 0.5f;
        p->collide = 0;
        break;
    }
    case PT_FOOTSTEP: {
        Particle *p = new_particle6(x, y, z, 0, 0, 0);
        p->type = type; p->kind = PK_FOOTSTEP; p->layer = 3;
        p->mx = p->my = p->mz = 0.0;
        p->lifetime = 200;
        p->collide = 0;
        break;
    }
    case PT_ITEM_TAKE: {
        /* NetHandlerPlayClient.handleCollectItem -> ParticleItemPickup(world, item, collector, 0.5f): the pickup code
         * spawns this at the collected entity's exact position while it is still in the world (vx = the collector's
         * id, param = the number of items taken, 0 for orbs and arrows); the entity is copied because the world
         * removes it right after, as the client does */
        Entity *it = find_collected(w, x, y, z, (int)vx);
        if (!it) break;
        Particle *p = new_particle6(it->posX, it->posY, it->posZ, it->motionX, it->motionY, it->motionZ);
        p->type = type; p->kind = PK_ITEM_PICKUP; p->layer = 3; p->collide = 0;
        p->max_age = 3;
        p->snap = snapshot_entity(it, param);
        p->target_id = (int)vx;
        p->y_off = 0.5f;
        Entity *t = world_entity_by_id(w, p->target_id);
        if (t) { p->tx = t->posX; p->ty = t->posY; p->tz = t->posZ; p->ltx = t->lastTickPosX; p->lty = t->lastTickPosY; p->ltz = t->lastTickPosZ; }
        else { p->tx = p->ltx = x; p->ty = p->lty = y; p->tz = p->ltz = z; }
        break;
    }
    case PT_MOB_APPEARANCE: {
        /* ParticleMobAppearance: motionless, no gravity, 30 ticks, white */
        Particle *p = new_particle6(x, y, z, 0, 0, 0);
        p->type = type; p->kind = PK_MOB_APPEARANCE; p->layer = 3;
        p->r = p->g = p->b = 1.0f;
        p->mx = p->my = p->mz = 0.0;
        p->gravity = 0.0f;
        p->max_age = 30;
        break;
    }
    default: {
        /* unknown id from a server: vanilla has no factory and spawns nothing */
        (void)param;
        break;
    }
    }
}

/* ------------------------------------------------------------------ physics */

static void particle_move(World *w, Particle *p, double dx0, double dy0, double dz0) {
    double hw = p->width / 2.0;
    AABB bb = aabb(p->x - hw, p->y, p->z - hw, p->x + hw, p->y + (double)p->height, p->z + hw);
    double dx = dx0, dy = dy0, dz = dz0;
    if (p->collide && !p->no_collide_move) {
        BoxList l = {0};
        world_get_collision_boxes(w, NULL, aabb_expand(bb, dx, dy, dz), &l);
        for (int i = 0; i < l.count; i++) dy = aabb_calc_y_offset(l.boxes[i], bb, dy);
        bb = aabb_offset(bb, 0, dy, 0);
        for (int i = 0; i < l.count; i++) dx = aabb_calc_x_offset(l.boxes[i], bb, dx);
        bb = aabb_offset(bb, dx, 0, 0);
        for (int i = 0; i < l.count; i++) dz = aabb_calc_z_offset(l.boxes[i], bb, dz);
        bb = aabb_offset(bb, 0, 0, dz);
        free(l.boxes);
    } else {
        bb = aabb_offset(bb, dx, dy, dz);
    }
    p->x = (bb.minX + bb.maxX) / 2.0; p->y = bb.minY; p->z = (bb.minZ + bb.maxZ) / 2.0;
    p->on_ground = dy0 != dy && dy0 < 0.0;
    if (dx0 != dx) p->mx = 0.0;
    if (dz0 != dz) p->mz = 0.0;
}

static void move(World *w, Particle *p) { particle_move(w, p, p->mx, p->my, p->mz); }

/* height of the top surface of the block the particle is inside, for the rain/drip "landed in water" test */
static double surface_height(World *w, Particle *p, int *is_liquid_or_solid) {
    int bx = floor_i(p->x), by = floor_i(p->y), bz = floor_i(p->z);
    BState s = world_get_state(w, bx, by, bz);
    const Material *m = blk_material(s);
    *is_liquid_or_solid = m->liquid || m->solid;
    if (!*is_liquid_or_solid) return 0.0;
    if (m->liquid) {
        const Block *b = bs_block(s);
        return (double)by + (double)(1.0f - liquid_height_percent(b->cls->meta_from_state(b, s)));
    }
    const Block *b = bs_block(s);
    AABB bb = b->cls->bounding_box(b, s, w, bx, by, bz);
    return (double)by + bb.maxY;
}

/* getMaterial() != Material.WATER (lava does not keep bubbles alive) */
static int in_water(World *w, Particle *p) {
    return blk_material(world_get_state(w, floor_i(p->x), floor_i(p->y), floor_i(p->z))) == &MAT_WATER;
}

static void tick_one(World *w, Particle *p) {
    switch (p->kind) {
    case PK_DIGGING: case PK_BREAKING: case PK_BARRIER:
        /* the plain Particle.onUpdate */
        if (p->age++ >= p->max_age) { p->expired = 1; return; }
        p->my -= 0.04 * (double)p->gravity;
        move(w, p);
        p->mx *= (double)0.98f; p->my *= (double)0.98f; p->mz *= (double)0.98f;
        if (p->on_ground) { p->mx *= (double)0.7f; p->mz *= (double)0.7f; }
        break;

    case PK_SMOKE: case PK_REDSTONE:
        if (p->age++ >= p->max_age) { p->expired = 1; return; }
        p->tex_index = 7 - p->age * 8 / p->max_age;
        if (p->kind == PK_SMOKE) p->my += 0.004;
        move(w, p);
        if (p->y == p->py) { p->mx *= 1.1; p->mz *= 1.1; }
        p->mx *= (double)0.96f; p->my *= (double)0.96f; p->mz *= (double)0.96f;
        if (p->on_ground) { p->mx *= (double)0.7f; p->mz *= (double)0.7f; }
        break;

    case PK_EXPLOSION:
        if (p->age++ >= p->max_age) { p->expired = 1; return; }
        p->tex_index = 7 - p->age * 8 / p->max_age;
        p->my += 0.004;
        move(w, p);
        p->mx *= (double)0.9f; p->my *= (double)0.9f; p->mz *= (double)0.9f;
        if (p->on_ground) { p->mx *= (double)0.7f; p->mz *= (double)0.7f; }
        if (p->type == PT_SPIT) p->my -= 0.004 + 0.04 * (double)p->gravity;
        break;

    case PK_SNOW_SHOVEL:
        if (p->age++ >= p->max_age) { p->expired = 1; return; }
        p->tex_index = 7 - p->age * 8 / p->max_age;
        p->my -= 0.03;
        move(w, p);
        p->mx *= (double)0.99f; p->my *= (double)0.99f; p->mz *= (double)0.99f;
        if (p->on_ground) { p->mx *= (double)0.7f; p->mz *= (double)0.7f; }
        break;

    case PK_CLOUD: {
        if (p->age++ >= p->max_age) p->expired = 1;   /* ParticleCloud keeps moving in its last tick */
        p->tex_index = 7 - p->age * 8 / p->max_age;
        move(w, p);
        p->mx *= (double)0.96f; p->my *= (double)0.96f; p->mz *= (double)0.96f;
        /* World.getClosestPlayer(x, y, z, 2.0, false): a cloud above the feet of a player within 2 blocks is pulled
         * down to them and takes on their vertical motion */
        Entity *pl = closest_player(w, p->x, p->y, p->z, 2.0);
        if (pl && p->y > pl->bb.minY) {
            p->y += (pl->bb.minY - p->y) * 0.2;
            p->my += (pl->motionY - p->my) * 0.2;
        }
        if (p->on_ground) { p->mx *= (double)0.7f; p->mz *= (double)0.7f; }
        break;
    }

    case PK_FLAME:
        if (p->age++ >= p->max_age) { p->expired = 1; return; }
        move(w, p);
        p->mx *= (double)0.96f; p->my *= (double)0.96f; p->mz *= (double)0.96f;
        if (p->on_ground) { p->mx *= (double)0.7f; p->mz *= (double)0.7f; }
        break;

    case PK_LAVA: {
        if (p->age++ >= p->max_age) { p->expired = 1; return; }
        float f = (float)p->age / (float)p->max_age;
        if (rndf() > f) particles_spawn(w, PT_SMOKE_NORMAL, p->x, p->y, p->z, p->mx, p->my, p->mz, 0);
        p->my -= 0.03;
        move(w, p);
        p->mx *= (double)0.999f; p->my *= (double)0.999f; p->mz *= (double)0.999f;
        if (p->on_ground) { p->mx *= (double)0.7f; p->mz *= (double)0.7f; }
        break;
    }

    case PK_CRIT:
        if (p->age++ >= p->max_age) { p->expired = 1; return; }
        move(w, p);
        p->g = (float)((double)p->g * 0.96);
        p->b = (float)((double)p->b * 0.9);
        p->mx *= (double)0.7f; p->my *= (double)0.7f; p->mz *= (double)0.7f;
        p->my -= (double)0.02f;
        if (p->on_ground) { p->mx *= (double)0.7f; p->mz *= (double)0.7f; }
        break;

    case PK_HEART: case PK_NOTE:
        if (p->age++ >= p->max_age) { p->expired = 1; return; }
        move(w, p);
        if (p->y == p->py) { p->mx *= 1.1; p->mz *= 1.1; }
        {
            double d = p->kind == PK_HEART ? (double)0.86f : (double)0.66f;
            p->mx *= d; p->my *= d; p->mz *= d;
        }
        if (p->on_ground) { p->mx *= (double)0.7f; p->mz *= (double)0.7f; }
        break;

    case PK_PORTAL: {
        float f2 = (float)p->age / (float)p->max_age;
        float f = f2;
        f = -f + f * f * 2.0f;
        f = 1.0f - f;
        p->x = p->cx + p->mx * (double)f;
        p->y = p->cy + p->my * (double)f + (double)(1.0f - f2);
        p->z = p->cz + p->mz * (double)f;
        if (p->age++ >= p->max_age) p->expired = 1;
        break;
    }

    case PK_ENCHANT: {
        float f = (float)p->age / (float)p->max_age;
        f = 1.0f - f;
        float f2 = 1.0f - f;
        f2 *= f2; f2 *= f2;
        p->x = p->cx + p->mx * (double)f;
        p->y = p->cy + p->my * (double)f - (double)(f2 * 1.2f);
        p->z = p->cz + p->mz * (double)f;
        if (p->age++ >= p->max_age) p->expired = 1;
        break;
    }

    case PK_SPELL:
        if (p->age++ >= p->max_age) { p->expired = 1; return; }
        p->tex_index = p->tex_base + (7 - p->age * 8 / p->max_age);
        p->my += 0.004;
        move(w, p);
        if (p->y == p->py) { p->mx *= 1.1; p->mz *= 1.1; }
        p->mx *= (double)0.96f; p->my *= (double)0.96f; p->mz *= (double)0.96f;
        if (p->on_ground) { p->mx *= (double)0.7f; p->mz *= (double)0.7f; }
        break;

    case PK_SUSPEND:
        move(w, p);
        if (!in_water(w, p)) { p->expired = 1; return; }
        if (p->max_age-- <= 0) { p->expired = 1; return; }
        break;

    case PK_SUSPENDED_TOWN:
        move(w, p);
        p->mx *= 0.99; p->my *= 0.99; p->mz *= 0.99;
        if (p->max_age-- <= 0) { p->expired = 1; return; }
        break;

    case PK_BUBBLE:
        p->my += 0.002;
        move(w, p);
        p->mx *= (double)0.85f; p->my *= (double)0.85f; p->mz *= (double)0.85f;
        if (!in_water(w, p)) { p->expired = 1; return; }
        if (p->max_age-- <= 0) { p->expired = 1; return; }
        break;

    case PK_RAIN: {
        p->my -= (double)p->gravity;
        move(w, p);
        p->mx *= (double)0.98f; p->my *= (double)0.98f; p->mz *= (double)0.98f;
        if (p->max_age-- <= 0) { p->expired = 1; return; }
        if (p->on_ground) {
            if (rnd() < 0.5) { p->expired = 1; return; }
            p->mx *= (double)0.7f; p->mz *= (double)0.7f;
        }
        int hit; double top = surface_height(w, p, &hit);
        if (hit && p->y < top) { p->expired = 1; return; }
        break;
    }

    case PK_WAKE: {
        p->my -= (double)p->gravity;
        move(w, p);
        p->mx *= (double)0.98f; p->my *= (double)0.98f; p->mz *= (double)0.98f;
        int n = 60 - p->max_age;
        float f = (float)n * 0.001f;
        set_size(p, f, f);
        p->tex_index = 19 + (n < 0 ? 0 : n % 4);
        if (p->max_age-- <= 0) { p->expired = 1; return; }
        break;
    }

    case PK_DRIP: {
        if (p->lava) {
            p->r = 1.0f;
            p->g = 16.0f / (float)(40 - p->bob + 16);
            p->b = 4.0f / (float)(40 - p->bob + 8);
        } else {
            p->r = 0.2f; p->g = 0.3f; p->b = 1.0f;
        }
        p->my -= (double)p->gravity;
        if (p->bob-- > 0) {
            p->mx *= 0.02; p->my *= 0.02; p->mz *= 0.02;
            p->tex_index = 113;
        } else {
            p->tex_index = 112;
        }
        move(w, p);
        p->mx *= (double)0.98f; p->my *= (double)0.98f; p->mz *= (double)0.98f;
        /* ParticleDrip.onUpdate sets expired here and carries straight on, so a water drip that runs out of age on
         * the tick it lands still leaves its splash */
        if (p->max_age-- <= 0) p->expired = 1;
        if (p->on_ground) {
            if (!p->lava) {
                particles_spawn(w, PT_WATER_SPLASH, p->x, p->y, p->z, 0, 0, 0, 0);
                p->expired = 1; return;
            }
            p->tex_index = 114;
            p->mx *= (double)0.7f; p->mz *= (double)0.7f;
        }
        int hit; double top = surface_height(w, p, &hit);
        if (hit && p->y < top) { p->expired = 1; return; }
        break;
    }

    case PK_SIMPLE_ANIM:
        if (p->age++ >= p->max_age) { p->expired = 1; return; }
        if (p->age > p->max_age / 2) {
            p->a = 1.0f - ((float)p->age - (float)(p->max_age / 2)) / (float)p->max_age;
            if (p->fading) {
                p->r += (p->fr - p->r) * 0.2f;
                p->g += (p->fg - p->g) * 0.2f;
                p->b += (p->fb - p->b) * 0.2f;
            }
        }
        p->tex_index = p->tex_base + (p->frames - 1 - p->age * p->frames / p->max_age);
        p->my += (double)p->y_accel;
        move(w, p);
        p->mx *= (double)p->friction; p->my *= (double)p->friction; p->mz *= (double)p->friction;
        if (p->on_ground) { p->mx *= (double)0.7f; p->mz *= (double)0.7f; }
        /* Spark.onUpdate: trailing sparks leave a motionless half-aged copy every other tick in their first half */
        if (p->trail && p->age < p->max_age / 2 && (p->age + p->max_age) % 2 == 0) {
            Particle src = *p;
            Particle *q = fw_spark(src.x, src.y, src.z, 0, 0, 0);
            q->a = 0.99f;
            q->r = src.r; q->g = src.g; q->b = src.b;
            q->age = q->max_age / 2;
            if (src.fading) { q->fading = 1; q->fr = src.fr; q->fg = src.fg; q->fb = src.fb; }
            q->twinkle = src.twinkle;
        }
        break;

    case PK_FW_OVERLAY:
        if (p->age++ >= p->max_age) { p->expired = 1; return; }
        break;

    case PK_FW_STARTER:
        fw_starter_tick(w, p);
        break;

    case PK_DRAGON_BREATH:
        if (p->age++ >= p->max_age) { p->expired = 1; return; }
        p->tex_index = 3 * p->age / p->max_age + 5;
        if (p->on_ground) { p->my = 0.0; p->bob = 1; }
        if (p->bob) p->my += 0.002;
        move(w, p);
        if (p->y == p->py) { p->mx *= 1.1; p->mz *= 1.1; }
        p->mx *= (double)0.96f; p->mz *= (double)0.96f;
        if (p->bob) p->my *= (double)0.96f;
        break;

    case PK_FALLING_DUST:
        if (p->age++ >= p->max_age) { p->expired = 1; return; }
        p->prev_angle = p->angle;
        p->angle += 3.1415927f * p->rot_speed * 2.0f;
        if (p->on_ground) { p->angle = 0.0f; p->prev_angle = 0.0f; }
        p->tex_index = 7 - p->age * 8 / p->max_age;
        move(w, p);
        p->my -= (double)0.003f;
        if (p->my < (double)-0.14f) p->my = (double)-0.14f;
        break;

    case PK_EXPLOSION_HUGE:
        for (int i = 0; i < 6; i++) {
            double dx = p->x + rnd_diff() * 4.0;
            double dy = p->y + rnd_diff() * 4.0;
            double dz = p->z + rnd_diff() * 4.0;
            particles_spawn(w, PT_EXPLOSION_LARGE, dx, dy, dz, (double)((float)p->life / (float)p->lifetime), 0.0, 0.0, 0);
        }
        if (++p->life >= p->lifetime) { p->expired = 1; return; }
        break;

    case PK_EXPLOSION_LARGE: case PK_SWEEP:
        if (++p->life >= p->lifetime) { p->expired = 1; return; }
        break;

    case PK_FOOTSTEP:
        if (++p->life >= p->lifetime) { p->expired = 1; return; }
        break;

    case PK_ITEM_PICKUP:   /* ParticleItemPickup.onUpdate: only ages; remember where the collector is */
        {
            Entity *t = world_entity_by_id(w, p->target_id);
            if (t) { p->tx = t->posX; p->ty = t->posY; p->tz = t->posZ; p->ltx = t->lastTickPosX; p->lty = t->lastTickPosY; p->ltz = t->lastTickPosZ; }
        }
        if (++p->age == p->max_age) p->expired = 1;
        break;

    case PK_MOB_APPEARANCE:   /* the plain Particle.onUpdate with no motion and no gravity */
        if (p->age++ >= p->max_age) { p->expired = 1; return; }
        move(w, p);
        p->mx *= (double)0.98f; p->my *= (double)0.98f; p->mz *= (double)0.98f;
        if (p->on_ground) { p->mx *= (double)0.7f; p->mz *= (double)0.7f; }
        break;

    case PK_NONE:
        if (p->age++ >= p->max_age) { p->expired = 1; return; }
        break;
    }
}

/* SC_PARTICLE_DEMO=1: every second, spawn a row of the common particle types 5 blocks in front of the camera at eye
 * height (a visual check of textures/colours/motion, since vanilla has no single place that shows them all) */
static void demo_spawn(World *w) {
    static int t;
    if (!cam_valid || t++ % 20) return;
    static const int types[] = { PT_CRIT, PT_CRIT_MAGIC, PT_HEART, PT_VILLAGER_ANGRY, PT_VILLAGER_HAPPY, PT_NOTE,
                                 PT_SPELL, PT_SPELL_WITCH, PT_ENCHANTMENT_TABLE, PT_PORTAL, PT_FLAME, PT_LAVA,
                                 PT_SMOKE_NORMAL, PT_CLOUD, PT_REDSTONE, PT_END_ROD, PT_TOTEM, PT_DRAGON_BREATH,
                                 PT_EXPLOSION_NORMAL, PT_SNOWBALL, PT_BLOCK_CRACK, PT_DAMAGE_INDICATOR };
    int n = (int)(sizeof types / sizeof types[0]);
    float yaw = cam_yaw * 0.017453292f;
    double fx = -mh_sin(yaw), fz = mh_cos(yaw), rx = -fz, rz = fx;
    for (int i = 0; i < n; i++) {
        double off = ((double)i - (n - 1) / 2.0) * 0.45;
        double x = cam_px + fx * 5.0 + rx * off, y = cam_py + 1.62, z = cam_pz + fz * 5.0 + rz * off;
        int k = types[i] == PT_ENCHANTMENT_TABLE || types[i] == PT_PORTAL ? 4 : 2;
        for (int j = 0; j < k; j++) {
            double vx = 0, vy = 0, vz = 0;
            if (types[i] == PT_ENCHANTMENT_TABLE) { vx = rnd() - 0.5; vy = rnd() * 0.5; vz = rnd() - 0.5; }
            if (types[i] == PT_PORTAL) { vx = (rnd() - 0.5) * 0.5; vy = rnd() * 0.5 - 0.25; vz = (rnd() - 0.5) * 0.5; }
            if (types[i] == PT_NOTE) vx = rnd();
            if (types[i] == PT_SPELL) { vx = 1.0; vy = 1.0; vz = 1.0; }
            particles_spawn(w, types[i], x, y + (j - 0.5) * 0.3, z, vx, vy, vz, types[i] == PT_BLOCK_CRACK ? 1 : 0);
        }
    }
}

/* the fxLayers list a particle lives in: layer * 2 + (shouldDisableDepth ? 0 : 1). ParticleExplosionHuge (layer 1)
 * and ParticleFirework.Starter (layer 0) draw nothing and are kept in layer 4 here, but count against their lists. */
static int list_of(const Particle *p) {
    int layer = p->kind == PK_EXPLOSION_HUGE ? 1 : p->kind == PK_FW_STARTER ? 0 : p->layer;
    return layer * 2 + (p->disable_depth ? 0 : 1);
}

static void particle_release(Particle *p) {
    if (p->snap) {
        stack_free(&p->snap->item);
        free(p->snap->data);
        free(p->snap);
        p->snap = NULL;
    }
}

/* ParticleEmitter.onUpdate: 16 tries at points inside a sphere scaled to the entity's box, then age */
static void emitter_update(World *w, Emitter *em) {
    Entity *e = world_entity_by_id(w, em->entity_id);
    if (e) {   /* a removed entity keeps its last position, like the reference vanilla holds */
        em->x = e->posX; em->min_y = e->bb.minY; em->z = e->posZ; em->width = e->width; em->height = e->height;
    }
    for (int i = 0; i < 16; i++) {
        double d3 = (double)(rndf() * 2.0f - 1.0f), d2 = (double)(rndf() * 2.0f - 1.0f), d = (double)(rndf() * 2.0f - 1.0f);
        if (d3 * d3 + d2 * d2 + d * d > 1.0) continue;
        double x = em->x + d3 * (double)em->width / 4.0;
        double y = em->min_y + (double)(em->height / 2.0f) + d2 * (double)em->height / 4.0;
        double z = em->z + d * (double)em->width / 4.0;
        particles_spawn(w, em->type, x, y, z, d3, d2 + 0.2, d, 0);
    }
    em->age++;
}

void particles_emit_at_entity(World *w, Entity *e, int type, int lifetime) {
    /* ParticleManager.emitParticleAtEntity is the client's answer to SPacketAnimation(4 / 5) and the totem's
     * SPacketEntityStatus(35). A World the renderer is not showing - the integrated server's own, once single
     * player runs split (server.h) - has no ParticleManager, and is not this thread's to write into. */
    if (!w || !e || !w->rendered) return;
    thread_guard_client_only("particles_emit_at_entity");
    if (emitter_count == emitter_cap) {
        emitter_cap = emitter_cap ? emitter_cap * 2 : 16;
        emitters = xrealloc(emitters, sizeof *emitters * (size_t)emitter_cap);
    }
    Emitter *em = &emitters[emitter_count++];
    memset(em, 0, sizeof *em);
    em->entity_id = e->id;
    em->type = type;
    em->lifetime = lifetime;
    em->x = e->posX; em->min_y = e->bb.minY; em->z = e->posZ; em->width = e->width; em->height = e->height;
    emitter_update(w, em);   /* the constructor runs onUpdate once */
}

void particles_tick(World *w) {
    thread_guard_client_only("particles_tick");
    if (getenv("SC_PARTICLE_DEMO")) demo_spawn(w);
    /* ParticleManager.updateEffects: tick the lists layer by layer (depth-mask-off list first) in insertion order;
     * particles spawned meanwhile (lava smoke, huge-explosion children, drip splashes, everything the world and entity
     * ticks spawned since the last call) wait in the queue */
    for (int list = 0; list < 8; list++)
        for (int i = 0; i < part_count; i++) {
            Particle *p = &parts[i];
            if (p->expired || list_of(p) != list) continue;
            p->px = p->x; p->py = p->y; p->pz = p->z;
            tick_one(w, p);
        }
    int j = 0;
    for (int i = 0; i < part_count; i++) {
        if (parts[i].expired) { particle_release(&parts[i]); continue; }
        if (j != i) parts[j] = parts[i];
        j++;
    }
    part_count = j;
    /* then the emitters */
    for (int i = 0; i < emitter_count; i++) emitter_update(w, &emitters[i]);
    j = 0;
    for (int i = 0; i < emitter_count; i++)
        if (emitters[i].age < emitters[i].lifetime) emitters[j++] = emitters[i];
    emitter_count = j;
    /* then the queue joins the lists; a list at 16384 drops its oldest particle for each new one, so it ends up with
     * the newest 16384 of old + new */
    if (queue_count) {
        if (part_count + queue_count > part_cap) {
            while (part_count + queue_count > part_cap) part_cap = part_cap ? part_cap * 2 : 1024;
            parts = xrealloc(parts, sizeof *parts * (size_t)part_cap);
        }
        memcpy(parts + part_count, pqueue, sizeof *pqueue * (size_t)queue_count);
        part_count += queue_count;
        queue_count = 0;
        int total[8] = {0}, drop[8];
        for (int i = 0; i < part_count; i++) total[list_of(&parts[i])]++;
        int any = 0;
        int cap = ultra_particle_limit(LIST_CAP);   /* UltraFPS "Particle Limit"; LIST_CAP otherwise */
        for (int l = 0; l < 8; l++) { drop[l] = total[l] > cap ? total[l] - cap : 0; any |= drop[l]; }
        if (any) {
            j = 0;
            for (int i = 0; i < part_count; i++) {
                int l = list_of(&parts[i]);
                if (drop[l] > 0) { drop[l]--; particle_release(&parts[i]); continue; }
                if (j != i) parts[j] = parts[i];
                j++;
            }
            part_count = j;
        }
    }
    /* UltraFPS: the arrays give back what a burst grew them to once it is over (vanilla's ArrayDeques never shrink
     * either; here it is memory a constrained machine wants back) */
    if (g_ultrafps && part_cap > 4096 && part_count < part_cap / 4) {
        part_cap /= 2;
        parts = xrealloc(parts, sizeof *parts * (size_t)part_cap);
    }
    if (g_ultrafps && queue_cap > 4096 && queue_count < queue_cap / 4) {
        queue_cap /= 2;
        pqueue = xrealloc(pqueue, sizeof *pqueue * (size_t)queue_cap);
    }
}

void particles_clear(void) {
    cam_player = NULL;
    cam_valid = 0;
    for (int i = 0; i < part_count; i++) particle_release(&parts[i]);
    for (int i = 0; i < queue_count; i++) particle_release(&pqueue[i]);
    part_count = queue_count = emitter_count = 0;
}
/* ------------------------------------------------------------------ rendering */

/* Particle.getBrightnessForRender (Particle.java:271-276): World.isBlockLoaded first, so a particle over an unloaded
 * column - or outside the build height, which World.isValid rejects - renders black rather than at full sky light.
 * Every override below that calls super goes through this. */
static int particle_light(World *w, int x, int y, int z) {
    if (y < 0 || y >= 256 || !world_is_chunk_loaded(w, x >> 4, z >> 4)) return 0;
    return world_get_combined_light(w, x, y, z, 0);
}

/* Particle.getBrightnessForRender with the per-class overrides, resolved to an RGB multiplier. */
static void brightness(World *w, const Particle *p, float partial, float *lr, float *lg, float *lb) {
    int packed;
    switch (p->kind) {
    case PK_SIMPLE_ANIM:   /* ParticleSimpleAnimated.getBrightnessForRender: 15728880 */
        packed = 0xF000F0;
        break;
    case PK_DIGGING: {
        /* ParticleDigging.getBrightnessForRender: super, else the source block's light - each isBlockLoaded-guarded */
        int here = particle_light(w, floor_i(p->x), floor_i(p->y), floor_i(p->z));
        packed = here == 0 ? particle_light(w, p->bx, p->by, p->bz) : here;
        break;
    }
    case PK_LAVA: {
        int n = particle_light(w, floor_i(p->x), floor_i(p->y), floor_i(p->z));
        packed = 0xF0 | (n >> 16 & 0xFF) << 16;
        break;
    }
    case PK_DRIP:
        packed = p->lava ? 257 : particle_light(w, floor_i(p->x), floor_i(p->y), floor_i(p->z));
        break;
    case PK_FLAME: {
        float f2 = clampf(((float)p->age + partial) / (float)p->max_age, 0.0f, 1.0f);
        int n = particle_light(w, floor_i(p->x), floor_i(p->y), floor_i(p->z));
        int blk = n & 0xFF, sky = n >> 16 & 0xFF;
        blk += (int)(f2 * 15.0f * 16.0f);
        if (blk > 240) blk = 240;
        packed = blk | sky << 16;
        break;
    }
    case PK_PORTAL: case PK_ENCHANT: {
        float f2 = (float)p->age / (float)p->max_age;
        f2 *= f2; f2 *= f2;
        int n = particle_light(w, floor_i(p->x), floor_i(p->y), floor_i(p->z));
        int blk = n & 0xFF, sky = n >> 16 & 0xFF;
        sky += (int)(f2 * 15.0f * 16.0f);
        if (sky > 240) sky = 240;
        packed = blk | sky << 16;
        break;
    }
    default:
        packed = particle_light(w, floor_i(p->x), floor_i(p->y), floor_i(p->z));
        break;
    }
    uint32_t lm = rw_lightmap_argb(packed);
    *lr = (float)(lm >> 16 & 255) / 255.0f;
    *lg = (float)(lm >> 8 & 255) / 255.0f;
    *lb = (float)(lm & 255) / 255.0f;
}

/* the animated particleScale overrides (renderParticle), returning the scale to draw with */
static float render_scale(const Particle *p, float partial) {
    float age;
    switch (p->kind) {
    case PK_SMOKE: case PK_REDSTONE: case PK_SNOW_SHOVEL: case PK_CLOUD: case PK_CRIT:
    case PK_HEART: case PK_NOTE: case PK_DRAGON_BREATH: case PK_FALLING_DUST:
        age = clampf(((float)p->age + partial) / (float)p->max_age * 32.0f, 0.0f, 1.0f);
        return p->o_size * age;
    case PK_FLAME:
        age = ((float)p->age + partial) / (float)p->max_age;
        return p->o_size * (1.0f - age * age * 0.5f);
    case PK_LAVA:
        age = ((float)p->age + partial) / (float)p->max_age;
        return p->o_size * (1.0f - age * age);
    case PK_PORTAL:
        age = ((float)p->age + partial) / (float)p->max_age;
        age = 1.0f - age; age *= age; age = 1.0f - age;
        return p->o_size * age;
    default:
        return p->scale;
    }
}

/* rotate a billboard offset around the camera view direction (Particle.particleAngle) */
static void spin(float *vx, float *vy, float *vz, float ang, float dx, float dy, float dz) {
    float c = mh_cos(ang * 0.5f), s = mh_sin(ang * 0.5f);
    float qx = s * dx, qy = s * dy, qz = s * dz;
    float dot = qx * *vx + qy * *vy + qz * *vz;
    float qq = qx * qx + qy * qy + qz * qz;
    float cx = qy * *vz - qz * *vy, cy = qz * *vx - qx * *vz, cz = qx * *vy - qy * *vx;
    float nx = qx * 2.0f * dot + *vx * (c * c - qq) + cx * 2.0f * c;
    float ny = qy * 2.0f * dot + *vy * (c * c - qq) + cy * 2.0f * c;
    float nz = qz * 2.0f * dot + *vz * (c * c - qq) + cz * 2.0f * c;
    *vx = nx; *vy = ny; *vz = nz;
}

typedef struct { float rx, ry, rz, ryz, rxy; float lx, ly, lz; } Billboard;

static void emit_quad(const Particle *p, const Billboard *bb, float px, float py, float pz, float scale,
                      float u0, float v0, float u1, float v1, float partial, float yscale) {
    float o[4][3] = {
        { -bb->rx * scale - bb->ryz * scale, -bb->ry * scale * yscale, -bb->rz * scale - bb->rxy * scale },
        { -bb->rx * scale + bb->ryz * scale,  bb->ry * scale * yscale, -bb->rz * scale + bb->rxy * scale },
        {  bb->rx * scale + bb->ryz * scale,  bb->ry * scale * yscale,  bb->rz * scale + bb->rxy * scale },
        {  bb->rx * scale - bb->ryz * scale, -bb->ry * scale * yscale,  bb->rz * scale - bb->rxy * scale },
    };
    if (p->angle != 0.0f) {
        float a = p->angle + (p->angle - p->prev_angle) * partial;
        for (int i = 0; i < 4; i++) spin(&o[i][0], &o[i][1], &o[i][2], a, bb->lx, bb->ly, bb->lz);
    }
    /* Particle.renderParticle maps maxU to the left edge; ParticleDigging/ParticleBreaking map minU there */
    if (p->kind == PK_DIGGING || p->kind == PK_BREAKING) { float t = u0; u0 = u1; u1 = t; }
    const float uv[4][2] = { {u1, v1}, {u1, v0}, {u0, v0}, {u0, v1} };
    for (int i = 0; i < 4; i++) {
        rb_texcoord2f(uv[i][0], uv[i][1]);
        rb_vertex3f(px + o[i][0], py + o[i][1], pz + o[i][2]);
    }
}

/* ---- FX layer 3 (renderLitParticles): each class binds its own texture and sets its own state */
float world_light_brightness(World *w, int x, int y, int z);   /* World.getLightBrightness */
/* ParticleItemPickup / ParticleMobAppearance draw an entity through the RenderManager (render_entities.c) */
void render_particle_entity(Entity *e, double x, double y, double z, float yaw, float partial, int packed_light, int shadow);
void render_particle_mob_appearance(World *w, Entity *view, float partial, float age_frac);
void rm_lighting_off(void);

static void render_lit(World *w, const Particle *p, const Billboard *bb, double cx, double cy, double cz, float partial,
                       Entity *view) {
    switch (p->kind) {
    case PK_EXPLOSION_LARGE: case PK_SWEEP: {
        /* ParticleExplosionLarge / ParticleSweepAttack: colour 1, lighting off, lightmap (0, 240) = block light 15 */
        int n = p->kind == PK_SWEEP ? (int)(((float)p->life + partial) * 3.0f / (float)p->lifetime)
                                    : (int)(((float)p->life + partial) * 15.0f / (float)p->lifetime);
        if (n > (p->kind == PK_SWEEP ? 7 : 15)) return;
        tex_bind(p->kind == PK_SWEEP ? "textures/entity/sweep.png" : "textures/entity/explosion.png");
        float u0 = (float)(n % 4) / 4.0f, u1 = u0 + 0.24975f, v0, v1, scale, ys;
        if (p->kind == PK_SWEEP) { v0 = (float)(n / 2) / 2.0f; v1 = v0 + 0.4995f; scale = 1.0f * p->size; ys = 0.5f; }
        else { v0 = (float)(n / 4) / 4.0f; v1 = v0 + 0.24975f; scale = 2.0f * p->size; ys = 1.0f; }
        float px = (float)(p->px + (p->x - p->px) * partial - cx);
        float py = (float)(p->py + (p->y - p->py) * partial - cy);
        float pz = (float)(p->pz + (p->z - p->pz) * partial - cz);
        glDisable(GL_LIGHTING);
        uint32_t lm = rw_lightmap_argb(0xF0);
        glColor4f(p->r * (float)(lm >> 16 & 255) / 255.0f, p->g * (float)(lm >> 8 & 255) / 255.0f,
                  p->b * (float)(lm & 255) / 255.0f, 1.0f);
        rb_begin(GL_QUADS);
        emit_quad(p, bb, px, py, pz, scale, u0, v0, u1, v1, partial, ys);
        rb_end();
        break;
    }
    case PK_FOOTSTEP: {
        /* ParticleFootStep: World.getLightBrightness at the print, fading out over the last half of its 200 ticks;
         * the lightmap multiplies in at the print's own light (vanilla's vertex format has no lightmap coordinate, so
         * it uses whatever coordinate the last drawn entity left behind) */
        float f8 = ((float)p->life + partial) / (float)p->lifetime;
        f8 *= f8;
        float f7 = 2.0f - f8 * 2.0f;
        if (f7 > 1.0f) f7 = 1.0f;
        f7 *= 0.2f;
        glDisable(GL_LIGHTING);
        float px = (float)(p->x - cx), py = (float)(p->y - cy), pz = (float)(p->z - cz);
        float f13 = world_light_brightness(w, floor_i(p->x), floor_i(p->y), floor_i(p->z));
        float lr, lg, lb;
        brightness(w, p, partial, &lr, &lg, &lb);
        tex_bind("textures/particle/footprint.png");
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glColor4f(f13 * lr, f13 * lg, f13 * lb, f7);
        rb_begin(GL_QUADS);
        rb_texcoord2f(0.0f, 1.0f); rb_vertex3f(px - 0.125f, py, pz + 0.125f);
        rb_texcoord2f(1.0f, 1.0f); rb_vertex3f(px + 0.125f, py, pz + 0.125f);
        rb_texcoord2f(1.0f, 0.0f); rb_vertex3f(px + 0.125f, py, pz - 0.125f);
        rb_texcoord2f(0.0f, 0.0f); rb_vertex3f(px - 0.125f, py, pz - 0.125f);
        rb_end();
        glDisable(GL_BLEND);
        break;
    }
    case PK_ITEM_PICKUP: {
        /* ParticleItemPickup.renderParticle: the entity eases (t^2) from where it was taken to the collector's
         * interpolated position + yOffset, lit by the particle's own brightness */
        if (!p->snap) return;
        float f7 = ((float)p->age + partial) / (float)p->max_age;
        f7 *= f7;
        double ix = p->snap->posX, iy = p->snap->posY, iz = p->snap->posZ;
        double tx = p->ltx + (p->tx - p->ltx) * (double)partial;
        double ty = p->lty + (p->ty - p->lty) * (double)partial + (double)p->y_off;
        double tz = p->ltz + (p->tz - p->ltz) * (double)partial;
        double x = ix + (tx - ix) * (double)f7, y = iy + (ty - iy) * (double)f7, z = iz + (tz - iz) * (double)f7;
        int light = particle_light(w, floor_i(p->x), floor_i(p->y), floor_i(p->z));
        glColor4f(1, 1, 1, 1);
        render_particle_entity(p->snap, x - cx, y - cy, z - cz, p->snap->rotationYaw, partial, light, 1);
        break;
    }
    case PK_MOB_APPEARANCE:
        render_particle_mob_appearance(w, view, partial, ((float)p->age + partial) / (float)p->max_age);
        break;
    default:
        break;
    }
}

void particles_render(World *w, Player *pl, float partial) {
    Entity *e = rw_view_entity(pl);   /* interpPos: the render view entity */
    double cx = e->lastTickPosX + (e->posX - e->lastTickPosX) * partial;
    double cy = e->lastTickPosY + (e->posY - e->lastTickPosY) * partial;
    double cz = e->lastTickPosZ + (e->posZ - e->lastTickPosZ) * partial;
    cam_px = cx; cam_py = cy; cam_pz = cz; cam_yaw = e->rotationYaw; cam_valid = 1;
    cam_player = pl;
    if (!part_count) return;

    /* ActiveRenderInfo.updateRenderInfo(mc.player, ...): the billboard follows the local player's rotation, also while
     * the camera looks from a spectated entity, and flips its X/Z vectors in the third-person front view */
    float yaw = pl->e.rotationYaw * 0.017453292f, pitch = pl->e.rotationPitch * 0.017453292f;
    Billboard bb;
    bb.rx = mh_cos(yaw);
    bb.rz = mh_sin(yaw);
    bb.ryz = -bb.rz * mh_sin(pitch);
    bb.rxy = bb.rx * mh_sin(pitch);
    bb.ry = mh_cos(pitch);
    if (g_options.third_person_view == 2) { bb.rx = -bb.rx; bb.rz = -bb.rz; }
    /* Particle.cameraViewDir = view entity.getLook(partial): the axis ParticleFallingDust spins around */
    {
        Vec3d look = entity_look(e, partial);
        bb.lx = (float)look.x; bb.ly = (float)look.y; bb.lz = (float)look.z;
    }
    /* renderLitParticles builds its vectors from the view entity's rotation, never flipped */
    Billboard bb_lit;
    {
        float ly = e->rotationYaw * 0.017453292f, lp = e->rotationPitch * 0.017453292f;
        bb_lit.rx = mh_cos(ly);
        bb_lit.rz = mh_sin(ly);
        bb_lit.ryz = -bb_lit.rz * mh_sin(lp);
        bb_lit.rxy = bb_lit.rx * mh_sin(lp);
        bb_lit.ry = mh_cos(lp);
        bb_lit.lx = bb.lx; bb_lit.ly = bb.ly; bb_lit.lz = bb.lz;
    }

    /* ---- EntityRenderer.renderWorldPass: renderLitParticles (FX layer 3) comes first. Blending is off there (each
     * class turns on what it needs), depth writes are on and the alpha test is at 0.1. */
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
    glAlphaFunc(GL_GREATER, 0.1f);
    for (int list = 6; list < 8; list++)
        for (int i = 0; i < part_count; i++) {
            const Particle *p = &parts[i];
            if (p->layer != 3 || list_of(p) != list) continue;
            render_lit(w, p, &bb_lit, cx, cy, cz, partial, e);
        }
    rm_lighting_off();

    /* ---- renderParticles: FX layers 0 (particles.png) and 1 (block atlas); within each, shouldDisableDepth first */
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glAlphaFunc(GL_GREATER, 0.003921569f);
    glDisable(GL_LIGHTING);
    for (int layer = 0; layer < 2; layer++) {
        for (int pass = 0; pass < 2; pass++) {
            int any = 0;
            for (int i = 0; i < part_count; i++) {
                const Particle *p = &parts[i];
                if (p->layer != layer || (p->disable_depth ? 0 : 1) != pass) continue;
                any = 1; break;
            }
            if (!any) continue;
            glDepthMask(pass == 0 ? GL_FALSE : GL_TRUE);
            if (layer == 0) tex_bind("textures/particle/particles.png");
            else glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
            glColor4f(1, 1, 1, 1);
            rb_begin(GL_QUADS);
            for (int i = 0; i < part_count; i++) {
                const Particle *p = &parts[i];
                if (p->layer != layer || (p->disable_depth ? 0 : 1) != pass) continue;
                /* Spark.renderParticle: twinkling sparks blink off every third of a cycle in their last two thirds */
                if (p->twinkle && !(p->age < p->max_age / 3 || (p->age + p->max_age) / 3 % 2 == 0)) continue;
                float u0, v0, u1, v1;
                if (layer == 1) {
                    const Sprite *s = p->sprite ? p->sprite : models_missing_sprite();
                    if (p->kind == PK_BARRIER) {        /* Barrier draws the whole sprite */
                        u0 = s->u0; u1 = s->u1; v0 = s->v0; v1 = s->v1;
                    } else {                           /* getInterpolatedU(jitter / 4 * 16): a quarter-size cell */
                        float du = (s->u1 - s->u0) / 4.0f, dv = (s->v1 - s->v0) / 4.0f;
                        u0 = s->u0 + p->u_jit * du; u1 = u0 + du;
                        v0 = s->v0 + p->v_jit * dv; v1 = v0 + dv;
                    }
                } else if (p->kind == PK_FW_OVERLAY) {   /* the 64x64 flash cell of particles.png */
                    u0 = 0.25f; u1 = 0.5f; v0 = 0.125f; v1 = 0.375f;
                } else {
                    int idx = p->tex_index < 0 ? 0 : p->tex_index > 255 ? 255 : p->tex_index;
                    u0 = (float)(idx % 16) / 16.0f; u1 = u0 + 0.0624375f;
                    v0 = (float)(idx / 16) / 16.0f; v1 = v0 + 0.0624375f;
                }
                float scale = p->kind == PK_BARRIER ? 0.5f : 0.1f * render_scale(p, partial);
                float alpha_override = -1.0f;
                if (p->kind == PK_FW_OVERLAY) {         /* Overlay: 7.1 * sin((age + t - 1) pi / 4), fading from 0.6 */
                    float t = (float)p->age + partial - 1.0f;
                    scale = 7.1f * mh_sin(t * 0.25f * 3.1415927f);
                    alpha_override = 0.6f - t * 0.25f * 0.5f;
                }
                float px = (float)(p->px + (p->x - p->px) * partial - cx);
                float py = (float)(p->py + (p->y - p->py) * partial - cy);
                float pz = (float)(p->pz + (p->z - p->pz) * partial - cz);
                float lr, lg, lb;
                brightness(w, p, partial, &lr, &lg, &lb);
                /* ParticleDigging/Breaking/Barrier always draw opaque */
                float a = layer == 1 ? 1.0f : alpha_override >= 0.0f ? alpha_override : p->a;
                rb_color4f(p->r * lr, p->g * lg, p->b * lb, a);
                emit_quad(p, &bb, px, py, pz, scale, u0, v0, u1, v1, partial, 1.0f);
            }
            rb_end();
        }
    }
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glAlphaFunc(GL_GREATER, 0.1f);
    glColor4f(1, 1, 1, 1);
}
/* ------------------------------------------------------------------ test hooks */

/* the live particles followed by the queued ones (index part_count.. = the queue) */
int particles_spawn_adjusted(World *w, int type, double x, double y, double z, double vx, double vy, double vz, int param,
                             float vel_mul) {
    int before = queue_count;
    particles_spawn(w, type, x, y, z, vx, vy, vz, param);
    if (queue_count <= before) return 0;   /* beyond 32 blocks, or dropped by the particles option */
    Particle *p = &pqueue[queue_count - 1];
    /* Particle.multiplyVelocity */
    p->mx *= (double)vel_mul;
    p->my = (p->my - (double)0.1f) * (double)vel_mul + (double)0.1f;
    p->mz *= (double)vel_mul;
    return 1;
}

void particles_tint_last(float r, float g, float b) {
    if (queue_count <= 0) return;
    Particle *p = &pqueue[queue_count - 1];
    p->r = r; p->g = g; p->b = b;   /* Particle.setRBGColorF */
}

int particles_count(void) { return part_count + queue_count; }
int particles_queued(void) { return queue_count; }
void particles_debug_motion(int i, double *mx, double *my, double *mz) {
    const Particle *p = i < part_count ? &parts[i] : &pqueue[i - part_count];
    if (mx) *mx = p->mx;
    if (my) *my = p->my;
    if (mz) *mz = p->mz;
}
void particles_debug_set_view(double x, double y, double z) {
    cam_player = NULL;
    cam_px = x; cam_py = y; cam_pz = z;
    cam_valid = 1;
}
void particles_debug_get(int i, int *type, double *x, double *y, double *z, float *r, float *g, float *b, int *tex) {
    const Particle *p = i < part_count ? &parts[i] : &pqueue[i - part_count];
    if (type) *type = p->type;
    if (x) *x = p->x;
    if (y) *y = p->y;
    if (z) *z = p->z;
    if (r) *r = p->r;
    if (g) *g = p->g;
    if (b) *b = p->b;
    if (tex) *tex = p->tex_index;
}
