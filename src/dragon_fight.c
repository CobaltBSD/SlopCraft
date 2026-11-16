/* dragon_fight.c - the End dragon fight of Minecraft 1.12.2:
 *   net.minecraft.world.end.DragonFightManager          (state machine, level.dat "DragonFight" compound)
 *   net.minecraft.world.end.DragonSpawnManager          (the four-crystal respawn sequence)
 *   net.minecraft.entity.boss.EntityDragon              (onLivingUpdate, body parts, path nodes, findPath, death)
 *   net.minecraft.entity.boss.dragon.phase.*            (all eleven phases)
 *   net.minecraft.world.gen.feature.WorldGenEndPodium   (exit portal)
 *   net.minecraft.world.gen.feature.WorldGenSpikes      (pillar crystals; the pillars themselves come from
 *                                                        gen_end.c's BiomeEndDecorator port)
 *
 * The dragon's eight MultiPartEntityParts are entities of their own (DragonData.part_ent, ids after the dragon's),
 * found by id and by the entity-excluding box queries (entity.c), so a hit lands on a part and attackEntityFromPart
 * tells the head from the rest. The boss bar is derived from the live dragon by mobs_hostile2.c (entity_boss_bar);
 * BossInfoServer's player set survives here as the players the fight ticks for (and SUMMONED_ENTITY goes to).
 * EntityEnderCrystal reports its destruction through dragon_fight_on_crystal_destroyed and ItemEndCrystal asks for a
 * respawn through dragon_fight_try_respawn (mobs_misc.c).
 */
#include "entity_internal.h"
#include "mods.h"   /* Forge's LivingDestroyBlockEvent (mods agent) */
#include "dragon_fight.h"
#include "gen.h"
#include "advancements.h"   /* CriteriaTriggers.SUMMONED_ENTITY */
#include <math.h>
#include <string.h>

#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#endif

void world_new_explosion(World *w, Entity *exploder, double x, double y, double z, float size, int fire, int smoke);
Entity *area_effect_cloud_create(World *w, double x, double y, double z);
void area_effect_cloud_setup(Entity *cloud, float radius, float radius_on_use, int wait, int duration, int mode);
void area_effect_cloud_add_effect(Entity *c, int potion, int duration, int amplifier, int ambient, int particles);
void area_effect_cloud_set_owner(Entity *c, Entity *owner, int particle);
Entity *fireball_create(World *w, const char *name, Entity *shooter, double ax, double ay, double az);
int nbt_has(const Nbt *c, const char *name);

#define DRD(e) DATA(e, DragonData)
static JRandom *R(Entity *e) { return &e->rand; }

#define END_PODIUM_X 0
#define END_PODIUM_Z 0
#define END_SEA_LEVEL 63

/* ================================================================== small world helpers */
static void set_block(World *w, int x, int y, int z, int id, int meta) {
    if (y < 0 || y > 255) return;
    world_set_state(w, x, y, z, id ? block_state_from_legacy(id, meta) : BS_AIR, 3);
}
static int block_id_at(World *w, int x, int y, int z) { return BS_ID(world_get_state(w, x, y, z)); }

/* World.getNearestAttackablePlayer (the armour-visibility part of the invisibility check is left out) */
static Entity *nearest_attackable_player(World *w, double x, double y, double z, double max_xz, double max_y) {
    Entity *best = NULL;
    double bd = -1.0;
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *p = world_entity_at(w, i);
        if (p->kind != ENT_PLAYER || !entity_is_alive(p)) continue;
        if (p->player && (p->player->disable_damage || p->player->game_type == 3)) continue;
        double d = entity_dist_sq_xyz(p, x, p->posY, z);
        double r = max_xz;
        if (entity_is_sneaking(p)) r = max_xz * 0.8;
        if (p->invisible) r *= 0.7 * 0.1;
        if (max_xz >= 0.0 && !(d < r * r)) continue;
        if (max_y >= 0.0 && !(fabs(p->posY - y) < max_y)) continue;
        if (bd < 0.0 || d < bd) { bd = d; best = p; }
    }
    return best;
}

static int is_crystal_filter(Entity *o, void *ctx) { (void)ctx; return !o->isDead && entity_is_type(o, "ender_crystal"); }
/* getEntitiesWithinAABBExcludingEntity's NOT_SPECTATING, then the instanceof EntityLivingBase of the loops */
static int is_living_filter(Entity *o, void *ctx) {
    (void)ctx;
    if (o->kind == ENT_PLAYER && o->player && o->player->game_type == 3) return 0;
    return entity_is_living(o) || o->kind == ENT_PLAYER;
}

/* ================================================================== WorldGenEndPodium */
void end_podium_generate(World *w, int x, int y, int z, int active) {
    for (int bx = x - 4; bx <= x + 4; bx++)
        for (int by = y - 1; by <= y + 32; by++)
            for (int bz = z - 4; bz <= z + 4; bz++) {
                double dx = (double)bx - (double)x, dz = (double)bz - (double)z;
                double d = sqrt(dx * dx + dz * dz);
                if (!(d <= 3.5)) continue;
                if (by < y) {
                    if (d <= 2.5) set_block(w, bx, by, bz, ID_BEDROCK, 0);
                    else set_block(w, bx, by, bz, ID_END_STONE, 0);
                } else if (by > y) {
                    set_block(w, bx, by, bz, ID_AIR, 0);
                } else if (d > 2.5) {
                    set_block(w, bx, by, bz, ID_BEDROCK, 0);
                } else {
                    set_block(w, bx, by, bz, active ? ID_END_PORTAL : ID_AIR, 0);
                }
            }
    for (int i = 0; i < 4; i++) set_block(w, x, y + i, z, ID_BEDROCK, 0);
    /* torches on the pillar, two blocks up (BlockTorch.FACING legacy meta: east 1, west 2, south 3, north 4) */
    set_block(w, x, y + 2, z - 1, ID_TORCH, 4);
    set_block(w, x, y + 2, z + 1, ID_TORCH, 3);
    set_block(w, x - 1, y + 2, z, ID_TORCH, 2);
    set_block(w, x + 1, y + 2, z, ID_TORCH, 1);
}

/* ================================================================== BiomeEndDecorator.getSpikesForWorld */
int end_spikes_for_world(World *w, EndSpike out[10]) {
    if (!w) return 0;
    JRandom r;
    jr_seed(&r, w->info.seed);
    int64_t key = jr_next_long(&r) & 0xFFFF;
    int list[10];
    for (int i = 0; i < 10; i++) list[i] = i;
    jr_seed(&r, key);
    for (int i = 10; i > 1; i--) {            /* Collections.shuffle */
        int j = jr_next_int_n(&r, i);
        int t = list[i - 1];
        list[i - 1] = list[j];
        list[j] = t;
    }
    for (int i = 0; i < 10; i++) {
        out[i].x = (int)(42.0 * cos(2.0 * (-M_PI + 0.3141592653589793 * (double)i)));
        out[i].z = (int)(42.0 * sin(2.0 * (-M_PI + 0.3141592653589793 * (double)i)));
        out[i].radius = 2 + list[i] / 3;
        out[i].height = 76 + list[i] * 3;
        out[i].guarded = list[i] == 1 || list[i] == 2;
    }
    return 10;
}

/* WorldGenSpikes.generate */
void end_spike_generate(World *w, const EndSpike *s, int crystal_invulnerable, const int beam_target[3]) {
    int n = s->radius;
    for (int x = s->x - n; x <= s->x + n; x++)
        for (int y = 0; y <= s->height + 10; y++)
            for (int z = s->z - n; z <= s->z + n; z++) {
                double dx = (double)x - (double)s->x, dz = (double)z - (double)s->z;
                if (dx * dx + dz * dz <= (double)(n * n + 1) && y < s->height) { set_block(w, x, y, z, ID_OBSIDIAN, 0); continue; }
                if (y <= 65) continue;
                set_block(w, x, y, z, ID_AIR, 0);
            }
    if (s->guarded) {
        for (int i = -2; i <= 2; i++)
            for (int j = -2; j <= 2; j++) {
                if (abs(i) == 2 || abs(j) == 2) {
                    set_block(w, s->x + i, s->height, s->z + j, ID_IRON_BARS, 0);
                    set_block(w, s->x + i, s->height + 1, s->z + j, ID_IRON_BARS, 0);
                    set_block(w, s->x + i, s->height + 2, s->z + j, ID_IRON_BARS, 0);
                }
                set_block(w, s->x + i, s->height + 3, s->z + j, ID_IRON_BARS, 0);
            }
    }
    Entity *c = entity_create_by_name(w, "ender_crystal");
    if (c) {
        if (beam_target) {
            entity_set_int(c, "end_crystal.beam_x", beam_target[0]);
            entity_set_int(c, "end_crystal.beam_y", beam_target[1]);
            entity_set_int(c, "end_crystal.beam_z", beam_target[2]);
            entity_set_int(c, "end_crystal.has_beam", 1);
        }
        c->invulnerable = crystal_invulnerable != 0;
        entity_set_location_and_angles(c, (double)((float)s->x + 0.5f), (double)(s->height + 1), (double)((float)s->z + 0.5f),
                                       jr_next_float(&w->rand) * 360.0f, 0.0f);
        world_add_entity(w, c);
    }
    set_block(w, s->x, s->height, s->z, ID_BEDROCK, 0);
}

/* The chunk decorator (gen_end.c) builds the pillars but cannot create entities, so the crystal that
 * WorldGenSpikes spawns is placed here the first time the fight manager looks at a pillar. */
void end_spike_crystals_ensure(World *w) {
    EndSpike sp[10];
    int n = end_spikes_for_world(w, sp);
    for (int i = 0; i < n; i++) {
        if (!world_is_chunk_loaded(w, sp[i].x >> 4, sp[i].z >> 4)) continue;
        if (block_id_at(w, sp[i].x, sp[i].height, sp[i].z) != ID_BEDROCK) continue;   /* pillar not generated */
        Entity *list[8];
        AABB box = aabb(sp[i].x - sp[i].radius, 0.0, sp[i].z - sp[i].radius,
                        sp[i].x + sp[i].radius, 256.0, sp[i].z + sp[i].radius);
        if (world_entities_in_aabb(w, NULL, box, is_crystal_filter, NULL, list, 8) > 0) continue;
        Entity *c = entity_create_by_name(w, "ender_crystal");
        if (!c) continue;
        entity_set_location_and_angles(c, (double)((float)sp[i].x + 0.5f), (double)(sp[i].height + 1),
                                       (double)((float)sp[i].z + 0.5f), jr_next_float(&w->rand) * 360.0f, 0.0f);
        world_add_entity(w, c);
    }
}

/* ================================================================== DragonFightManager */
enum { RS_NONE = -1, RS_START = 0, RS_PREPARING = 1, RS_SUMMONING_PILLARS = 2, RS_SUMMONING_DRAGON = 3, RS_END = 4 };

typedef struct DFight {
    World *w;
    const Nbt *raw;                 /* w->info.raw when the manager was created (staleness guard) */
    int gateways[20], gateway_count;
    int ticks_since_dragon_seen, alive_crystals, ticks_since_crystals_scanned, ticks_since_player_scan;
    int dragon_killed, previously_killed;
    int64_t dragon_most, dragon_least;
    int has_dragon_uuid;
    int scan_for_legacy;
    int has_exit_portal, exit_x, exit_y, exit_z;
    int respawn_state, respawn_ticks;
    int crystal_ids[8], crystal_count, has_crystals;
    int has_players;
    int boss_players[64], boss_player_count;   /* BossInfoServer.getPlayers: the ids updatePlayers found */
} DFight;

static DFight *g_fight;

static void fight_write(DFight *f);

static Nbt *level_dragon_fight(World *w, int create) {
    /* DerivedWorldInfo.setDimensionData / getDimensionData go to the overworld's WorldInfo: only the overworld
     * writes level.dat, so an End opened by the server as a WorldServerMulti has to put its state there. */
    if (w->derived_from) w = w->derived_from;
    if (!w->info.raw) return NULL;
    Nbt *data = nbt_get(w->info.raw, "Data");
    if (!data) return NULL;
    Nbt *dim = nbt_get(data, "DimensionData");
    if (!dim) { if (!create) return NULL; dim = nbt_add(data, nbt_new(TAG_COMPOUND, "DimensionData")); }
    Nbt *one = nbt_get(dim, "1");
    if (!one) { if (!create) return NULL; one = nbt_add(dim, nbt_new(TAG_COMPOUND, "1")); }
    Nbt *df = nbt_get(one, "DragonFight");
    if (!df && create) df = nbt_add(one, nbt_new(TAG_COMPOUND, "DragonFight"));
    return df;
}

/* DragonFightManager.scanForLegacyFight is a manager field, and the integrated server keeps one WorldServer (so one
 * manager) for the End from the moment the world is loaded until it is closed. Here the End World is opened and
 * closed on every visit, so the flag has to be remembered for the save instead: otherwise the scan re-runs each time
 * the player re-enters, and its legacy branch ("a dragon is alive but there is no exit portal yet") sets that live
 * dragon dead and creates a fresh full-health one on every trip. Cleared by dragon_fight_free(NULL), which
 * server_stop calls once every world is closed - a reload really is a new server and does re-scan, as in vanilla,
 * and so does a new world that took a deleted one's folder name. */
static char g_legacy_scanned[1024];
static int g_legacy_scanned_set;

static void fight_read(DFight *f) {
    const Nbt *t = level_dragon_fight(f->w, 0);
    f->respawn_state = RS_NONE;
    f->scan_for_legacy = !(g_legacy_scanned_set && !strcmp(f->w->dir, g_legacy_scanned));
    if (t && nbt_has(t, "DragonKilled")) {
        if (nbt_has(t, "DragonUUIDMost") && nbt_has(t, "DragonUUIDLeast")) {
            f->dragon_most = nbt_int(t, "DragonUUIDMost", 0);
            f->dragon_least = nbt_int(t, "DragonUUIDLeast", 0);
            f->has_dragon_uuid = 1;
        }
        f->dragon_killed = nbt_int(t, "DragonKilled", 0) != 0;
        f->previously_killed = nbt_int(t, "PreviouslyKilled", 0) != 0;
        if (nbt_int(t, "IsRespawning", 0)) f->respawn_state = RS_START;
        const Nbt *ep = t ? nbt_get(t, "ExitPortalLocation") : NULL;
        if (ep) {
            f->has_exit_portal = 1;
            f->exit_x = (int)nbt_int(ep, "X", 0);
            f->exit_y = (int)nbt_int(ep, "Y", 0);
            f->exit_z = (int)nbt_int(ep, "Z", 0);
        }
    } else {
        f->dragon_killed = 1;
        f->previously_killed = 1;
    }
    const Nbt *gw = t ? nbt_get(t, "Gateways") : NULL;
    if (gw && gw->type == TAG_LIST) {
        for (int i = 0; i < gw->count && f->gateway_count < 20; i++) f->gateways[f->gateway_count++] = (int)gw->children[i]->v.i;
    } else {
        JRandom r;
        for (int i = 0; i < 20; i++) f->gateways[i] = i;
        f->gateway_count = 20;
        jr_seed(&r, f->w->info.seed);
        for (int i = 20; i > 1; i--) {         /* Collections.shuffle(gateways, new Random(seed)) */
            int j = jr_next_int_n(&r, i);
            int tmp = f->gateways[i - 1];
            f->gateways[i - 1] = f->gateways[j];
            f->gateways[j] = tmp;
        }
    }
}

static void fight_write(DFight *f) {
    Nbt *t = level_dragon_fight(f->w, 1);
    if (!t) return;
    if (f->has_dragon_uuid) {
        nbt_set_int(t, TAG_LONG, "DragonUUIDMost", f->dragon_most);
        nbt_set_int(t, TAG_LONG, "DragonUUIDLeast", f->dragon_least);
    }
    nbt_set_int(t, TAG_BYTE, "DragonKilled", f->dragon_killed);
    nbt_set_int(t, TAG_BYTE, "PreviouslyKilled", f->previously_killed);
    nbt_set_int(t, TAG_BYTE, "IsRespawning", f->respawn_state != RS_NONE);
    if (f->has_exit_portal) {
        Nbt *ep = nbt_new(TAG_COMPOUND, "ExitPortalLocation");
        nbt_set_int(ep, TAG_INT, "X", f->exit_x);
        nbt_set_int(ep, TAG_INT, "Y", f->exit_y);
        nbt_set_int(ep, TAG_INT, "Z", f->exit_z);
        nbt_add(t, ep);
    }
    Nbt *gw = nbt_new(TAG_LIST, "Gateways");
    gw->list_type = TAG_INT;
    for (int i = 0; i < f->gateway_count; i++) nbt_set_int(gw, TAG_INT, NULL, f->gateways[i]);
    nbt_add(t, gw);
}

static DFight *fight_get(World *w) {
    if (!w || w->is_remote || w->dimension != 1) return NULL;
    /* level.dat's root is compared too: a World freed elsewhere can be replaced at the same address */
    if (g_fight && g_fight->w == w && g_fight->raw == w->info.raw) return g_fight;
    if (g_fight) free(g_fight);
    g_fight = xcalloc(1, sizeof *g_fight);
    g_fight->w = w;
    g_fight->raw = w->info.raw;
    fight_read(g_fight);
    return g_fight;
}

void dragon_fight_free(World *w) {
    if (g_fight && (!w || g_fight->w == w)) { free(g_fight); g_fight = NULL; }
    if (!w) { g_legacy_scanned[0] = 0; g_legacy_scanned_set = 0; }   /* the whole session is ending */
}

void dragon_fight_save(World *w) {
    DFight *f = g_fight && g_fight->w == w ? g_fight : NULL;
    if (f) fight_write(f);
}

int dragon_fight_get_state(World *w, DragonFightState *out) {
    DFight *f = fight_get(w);
    if (!f || !out) return 0;
    memset(out, 0, sizeof *out);
    out->dragon_killed = f->dragon_killed;
    out->previously_killed = f->previously_killed;
    out->respawning = f->respawn_state != RS_NONE;
    out->has_exit_portal = f->has_exit_portal;
    out->exit_x = f->exit_x;
    out->exit_y = f->exit_y;
    out->exit_z = f->exit_z;
    out->gateway_count = f->gateway_count;
    memcpy(out->gateways, f->gateways, sizeof f->gateways);
    out->has_dragon_uuid = f->has_dragon_uuid;
    out->dragon_most = f->dragon_most;
    out->dragon_least = f->dragon_least;
    out->alive_crystals = f->alive_crystals;
    return 1;
}

int dragon_fight_alive_crystals(World *w) {
    DFight *f = g_fight && g_fight->w == w ? g_fight : NULL;
    return f ? f->alive_crystals : 0;
}
int dragon_fight_previously_killed(World *w) {
    DFight *f = g_fight && g_fight->w == w ? g_fight : NULL;
    return f ? f->previously_killed : 0;
}

static Entity *find_live_dragon(World *w) {
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (!e->isDead && entity_is_type(e, "ender_dragon") && entity_is_alive(e)) return e;
    }
    return NULL;
}

static void fight_load_chunks(DFight *f) {
    for (int i = -8; i <= 8; i++)
        for (int j = -8; j <= 8; j++) world_get_chunk(f->w, i, j);
}

/* hasDragonBeenKilled(): any TileEntityEndPortal in the chunks -8..8 around the origin */
static int has_dragon_been_killed(DFight *f) {
    for (int i = -8; i <= 8; i++)
        for (int j = -8; j <= 8; j++) {
            Chunk *c = world_get_chunk(f->w, i, j);
            const Nbt *l = c ? c->tile_entities_nbt : NULL;
            for (int k = 0; l && k < l->count; k++)
                if (!strcmp(nbt_string(l->children[k], "id", ""), "minecraft:end_portal")) return 1;
        }
    return 0;
}

/* DragonFightManager.portalPattern (FactoryBlockPattern): five aisles (the finger direction) of seven rows (thumb) of
 * seven columns (palm) - the 3-tall pillar, the ring layer with the pillar's foot in the middle, the base disk;
 * '#' is bedrock, ' ' anything */
static const char *const EXIT_PORTAL_AISLES[5][7] = {
    {"       ", "       ", "       ", "   #   ", "       ", "       ", "       "},
    {"       ", "       ", "       ", "   #   ", "       ", "       ", "       "},
    {"       ", "       ", "       ", "   #   ", "       ", "       ", "       "},
    {"  ###  ", " #   # ", "#     #", "#  #  #", "#     #", " #   # ", "  ###  "},
    {"       ", "  ###  ", " ##### ", " ##### ", " ##### ", "  ###  ", "       "},
};
typedef struct { int x, y, z, finger, thumb; } PortalMatch;   /* BlockPattern.PatternHelper */

/* BlockPattern.translateOffset(frontTopLeft, finger, thumb, palm, thumbOffset, fingerOffset) */
static void portal_translate(const PortalMatch *m, int palm, int thumb, int finger, int out[3]) {
    int f[3] = {FACE_DX[m->finger], FACE_DY[m->finger], FACE_DZ[m->finger]};
    int t[3] = {FACE_DX[m->thumb], FACE_DY[m->thumb], FACE_DZ[m->thumb]};
    int c[3] = {f[1] * t[2] - f[2] * t[1], f[2] * t[0] - f[0] * t[2], f[0] * t[1] - f[1] * t[0]};   /* crossProduct */
    int base[3] = {m->x, m->y, m->z};
    for (int i = 0; i < 3; i++) out[i] = base[i] + t[i] * -thumb + c[i] * palm + f[i] * finger;
}

/* BlockPattern.checkPatternAt */
static int portal_check_at(World *w, const PortalMatch *m) {
    for (int i = 0; i < 7; i++)
        for (int j = 0; j < 7; j++)
            for (int k = 0; k < 5; k++) {
                if (EXIT_PORTAL_AISLES[k][j][i] != '#') continue;
                int p[3];
                portal_translate(m, i, j, k, p);
                if (block_id_at(w, p[0], p[1], p[2]) != ID_BEDROCK) return 0;
            }
    return 1;
}

/* BlockPattern.match(world, pos): every corner in pos .. pos + 6 (x fastest, then y, then z), every finger and every
 * thumb not on the finger's axis, in EnumFacing order */
static int portal_match(World *w, int x, int y, int z, PortalMatch *out) {
    for (int dz = 0; dz < 7; dz++)
        for (int dy = 0; dy < 7; dy++)
            for (int dx = 0; dx < 7; dx++)
                for (int fi = 0; fi < 6; fi++)
                    for (int th = 0; th < 6; th++) {
                        if (th == fi || th == (int)FACE_OPPOSITE[fi]) continue;
                        PortalMatch m = {x + dx, y + dy, z + dz, fi, th};
                        if (!portal_check_at(w, &m)) continue;
                        *out = m;
                        return 1;
                    }
    return 0;
}

/* findExitPortal(): the pattern around any TileEntityEndPortal in chunks -8..8 (the first one that matches), else down
 * the column at the podium location from the height map; the first match becomes exitPortalLocation (its 3, 3, 3
 * cell: the foot of the pillar) when there is none yet - from a tile entity only when that is at x = z = 0 */
static int find_exit_portal_pattern(DFight *f, PortalMatch *out) {
    World *w = f->w;
    for (int i = -8; i <= 8; i++)
        for (int j = -8; j <= 8; j++) {
            Chunk *c = world_get_chunk(w, i, j);
            const Nbt *l = c ? c->tile_entities_nbt : NULL;
            for (int k = 0; l && k < l->count; k++) {
                const Nbt *t = l->children[k];
                if (strcmp(nbt_string(t, "id", ""), "minecraft:end_portal")) continue;
                PortalMatch m;
                if (!portal_match(w, (int)nbt_int(t, "x", 0), (int)nbt_int(t, "y", 0), (int)nbt_int(t, "z", 0), &m)) continue;
                int p[3];
                portal_translate(&m, 3, 3, 3, p);
                if (!f->has_exit_portal && p[0] == 0 && p[2] == 0) {
                    f->has_exit_portal = 1; f->exit_x = p[0]; f->exit_y = p[1]; f->exit_z = p[2];
                }
                *out = m;
                return 1;
            }
        }
    for (int y = world_get_height(w, END_PODIUM_X, END_PODIUM_Z); y >= 0; y--) {
        PortalMatch m;
        if (!portal_match(w, END_PODIUM_X, y, END_PODIUM_Z, &m)) continue;
        if (!f->has_exit_portal) {
            int p[3];
            portal_translate(&m, 3, 3, 3, p);
            f->has_exit_portal = 1; f->exit_x = p[0]; f->exit_y = p[1]; f->exit_z = p[2];
        }
        *out = m;
        return 1;
    }
    return 0;
}

static int find_exit_portal(DFight *f) {
    PortalMatch m;
    return find_exit_portal_pattern(f, &m) ? 0 : -1;
}

static void fight_generate_portal(DFight *f, int active) {
    World *w = f->w;
    if (!f->has_exit_portal) {
        f->exit_x = END_PODIUM_X;
        f->exit_z = END_PODIUM_Z;
        f->exit_y = world_get_top_solid_or_liquid(w, END_PODIUM_X, END_PODIUM_Z) - 1;
        while (block_id_at(w, f->exit_x, f->exit_y, f->exit_z) == ID_BEDROCK && f->exit_y > END_SEA_LEVEL) f->exit_y--;
        f->has_exit_portal = 1;
    }
    end_podium_generate(w, f->exit_x, f->exit_y, f->exit_z, active);
    fight_write(f);
}

static Entity *fight_create_new_dragon(DFight *f) {
    World *w = f->w;
    world_get_chunk(w, 0, 0);
    Entity *d = entity_create_by_name(w, "ender_dragon");
    if (!d) return NULL;
    DRD(d)->phase = DP_HOLDING_PATTERN;
    entity_set_location_and_angles(d, 0.0, 128.0, 0.0, jr_next_float(&w->rand) * 360.0f, 0.0f);
    world_add_entity(w, d);
    f->dragon_most = d->uuid_most;
    f->dragon_least = d->uuid_least;
    f->has_dragon_uuid = 1;
    fight_write(f);
    return d;
}

static void fight_find_alive_crystals(DFight *f) {
    EndSpike sp[10];
    int n = end_spikes_for_world(f->w, sp);
    f->ticks_since_crystals_scanned = 0;
    f->alive_crystals = 0;
    for (int i = 0; i < n; i++) {
        Entity *local[256], **list;
        AABB box = aabb(sp[i].x - sp[i].radius, 0.0, sp[i].z - sp[i].radius,
                        sp[i].x + sp[i].radius, 256.0, sp[i].z + sp[i].radius);
        int c;
        list = world_entities_in_aabb_alloc(f->w, NULL, box, is_crystal_filter, NULL, local, 256, &c);
        if (list != local) free(list);
        f->alive_crystals += c;
    }
}

static void fight_reset_spike_crystals(DFight *f) {
    EndSpike sp[10];
    int n = end_spikes_for_world(f->w, sp);
    for (int i = 0; i < n; i++) {
        Entity *local[256], **list;
        AABB box = aabb(sp[i].x - sp[i].radius, 0.0, sp[i].z - sp[i].radius,
                        sp[i].x + sp[i].radius, 256.0, sp[i].z + sp[i].radius);
        int c;
        list = world_entities_in_aabb_alloc(f->w, NULL, box, is_crystal_filter, NULL, local, 256, &c);
        for (int j = 0; j < c; j++) {
            list[j]->invulnerable = 0;
            entity_set_int(list[j], "end_crystal.has_beam", 0);
        }
        if (list != local) free(list);
    }
}

static void fight_spawn_new_gateway(DFight *f) {
    if (f->gateway_count <= 0) return;
    int n = f->gateways[--f->gateway_count];
    int x = (int)(96.0 * cos(2.0 * (-M_PI + 0.15707963267948966 * (double)n)));
    int z = (int)(96.0 * sin(2.0 * (-M_PI + 0.15707963267948966 * (double)n)));
    world_play_event(f->w, NULL, 3000, x, 75, z, 0);
    end_gateway_generate(f->w, x, 75, z);
    fight_write(f);
}

void dragon_fight_process_dragon_death(Entity *dragon) {
    DFight *f = fight_get(dragon->world);
    if (!f) return;
    if (f->has_dragon_uuid && (dragon->uuid_most != f->dragon_most || dragon->uuid_least != f->dragon_least)) return;
    fight_generate_portal(f, 1);
    fight_spawn_new_gateway(f);
    if (!f->previously_killed) {
        int y = world_get_height(f->w, END_PODIUM_X, END_PODIUM_Z);
        set_block(f->w, END_PODIUM_X, y, END_PODIUM_Z, 122 /* dragon_egg */, 0);
    }
    f->previously_killed = 1;
    f->dragon_killed = 1;
    fight_write(f);
}

/* ---------------------------------------------------------------- DragonSpawnManager */
static void fight_set_respawn_state(DFight *f, int state);

static void spawn_state_process(DFight *f, int state, int n) {
    World *w = f->w;
    switch (state) {
    case RS_START:
        for (int i = 0; i < f->crystal_count; i++) {
            Entity *c = world_entity_by_id(w, f->crystal_ids[i]);
            if (!c) continue;
            entity_set_int(c, "end_crystal.beam_x", 0);
            entity_set_int(c, "end_crystal.beam_y", 128);
            entity_set_int(c, "end_crystal.beam_z", 0);
            entity_set_int(c, "end_crystal.has_beam", 1);
        }
        fight_set_respawn_state(f, RS_PREPARING);
        break;
    case RS_PREPARING:
        if (n < 100) {
            if (n == 0 || n == 50 || n == 51 || n == 52 || n >= 95) world_play_event(w, NULL, 3001, 0, 128, 0, 0);
        } else {
            fight_set_respawn_state(f, RS_SUMMONING_PILLARS);
        }
        break;
    case RS_SUMMONING_PILLARS: {
        int begin = n % 40 == 0, end = n % 40 == 39;
        if (!begin && !end) break;
        int idx = n / 40;
        EndSpike sp[10];
        int count = end_spikes_for_world(w, sp);
        if (idx < count) {
            if (begin) {
                for (int i = 0; i < f->crystal_count; i++) {
                    Entity *c = world_entity_by_id(w, f->crystal_ids[i]);
                    if (!c) continue;
                    entity_set_int(c, "end_crystal.beam_x", sp[idx].x);
                    entity_set_int(c, "end_crystal.beam_y", sp[idx].height + 1);
                    entity_set_int(c, "end_crystal.beam_z", sp[idx].z);
                    entity_set_int(c, "end_crystal.has_beam", 1);
                }
            } else {
                for (int x = sp[idx].x - 10; x <= sp[idx].x + 10; x++)
                    for (int y = sp[idx].height - 10; y <= sp[idx].height + 10; y++)
                        for (int z = sp[idx].z - 10; z <= sp[idx].z + 10; z++) set_block(w, x, y, z, ID_AIR, 0);
                /* World.createExplosion(null, ..., 5, true): not flaming, breaking blocks */
                world_new_explosion(w, NULL, (double)((float)sp[idx].x + 0.5f), (double)sp[idx].height,
                                    (double)((float)sp[idx].z + 0.5f), 5.0f, 0, 1);
                int beam[3] = {0, 128, 0};
                end_spike_generate(w, &sp[idx], 1, beam);
            }
        } else if (begin) {
            fight_set_respawn_state(f, RS_SUMMONING_DRAGON);
        }
        break;
    }
    case RS_SUMMONING_DRAGON:
        if (n >= 100) {
            fight_set_respawn_state(f, RS_END);
            fight_reset_spike_crystals(f);
            for (int i = 0; i < f->crystal_count; i++) {
                Entity *c = world_entity_by_id(w, f->crystal_ids[i]);
                if (!c) continue;
                entity_set_int(c, "end_crystal.has_beam", 0);
                world_new_explosion(w, c, c->posX, c->posY, c->posZ, 6.0f, 0, 0);   /* createExplosion(crystal, ..., false) */
                entity_set_dead(c);
            }
            f->crystal_count = 0;
        } else if (n >= 80) {
            world_play_event(w, NULL, 3001, 0, 128, 0, 0);
        } else if (n == 0) {
            for (int i = 0; i < f->crystal_count; i++) {
                Entity *c = world_entity_by_id(w, f->crystal_ids[i]);
                if (!c) continue;
                entity_set_int(c, "end_crystal.beam_x", 0);
                entity_set_int(c, "end_crystal.beam_y", 128);
                entity_set_int(c, "end_crystal.beam_z", 0);
                entity_set_int(c, "end_crystal.has_beam", 1);
            }
        } else if (n < 5) {
            world_play_event(w, NULL, 3001, 0, 128, 0, 0);
        }
        break;
    default:
        break;
    }
}

static void fight_set_respawn_state(DFight *f, int state) {
    if (f->respawn_state == RS_NONE) return;
    f->respawn_ticks = 0;
    if (state == RS_END) {
        f->respawn_state = RS_NONE;
        f->dragon_killed = 0;
        Entity *d = fight_create_new_dragon(f);
        /* CriteriaTriggers.SUMMONED_ENTITY for every player of the boss bar */
        for (int i = 0; d && i < f->boss_player_count; i++) {
            Entity *p = world_entity_by_id(f->w, f->boss_players[i]);
            if (p && p->kind == ENT_PLAYER && p->player) adv_trigger_summoned_entity(p->player, d);
        }
    } else {
        f->respawn_state = state;
    }
    fight_write(f);
}

static void fight_respawn_dragon_with(DFight *f, const int *ids, int count) {
    if (!f->dragon_killed || f->respawn_state != RS_NONE) return;
    /* every bedrock and end portal block of each exit portal pattern found becomes end stone, until none is left;
     * then the podium is rebuilt inactive */
    PortalMatch m;
    while (find_exit_portal_pattern(f, &m)) {
        for (int i = 0; i < 7; i++)
            for (int j = 0; j < 7; j++)
                for (int k = 0; k < 5; k++) {
                    int p[3];
                    portal_translate(&m, i, j, k, p);
                    int id = block_id_at(f->w, p[0], p[1], p[2]);
                    if (id == ID_BEDROCK || id == ID_END_PORTAL) set_block(f->w, p[0], p[1], p[2], ID_END_STONE, 0);
                }
    }
    f->respawn_state = RS_START;
    f->respawn_ticks = 0;
    fight_generate_portal(f, 0);
    f->crystal_count = 0;
    for (int i = 0; i < count && f->crystal_count < 8; i++) f->crystal_ids[f->crystal_count++] = ids[i];
    f->has_crystals = 1;
    fight_write(f);
}

/* DragonFightManager.respawnDragon(): with no exit portal location, find the portal, or build an active one; then
 * the crystals on the four sides of the portal (two blocks out, one up, Plane.HORIZONTAL: north, east, south, west) */
void dragon_fight_try_respawn(World *w) {
    DFight *f = fight_get(w);
    if (!f || !f->dragon_killed || f->respawn_state != RS_NONE) return;
    if (!f->has_exit_portal && find_exit_portal(f) < 0) fight_generate_portal(f, 1);
    if (!f->has_exit_portal) return;   /* a portal found away from x = z = 0 leaves the location unset (vanilla: NPE) */
    static const int off[4][2] = {{0, -2}, {2, 0}, {0, 2}, {-2, 0}};
    int ids[8], n = 0;
    for (int i = 0; i < 4; i++) {
        double bx = f->exit_x + off[i][0], by = f->exit_y + 1, bz = f->exit_z + off[i][1];
        Entity *list[8];
        int c = world_entities_in_aabb(w, NULL, aabb(bx, by, bz, bx + 1.0, by + 1.0, bz + 1.0), is_crystal_filter, NULL, list, 8);
        if (c <= 0) return;
        for (int j = 0; j < c && n < 8; j++) ids[n++] = list[j]->id;
    }
    log_info("dragon fight: found all crystals, respawning the dragon");
    fight_respawn_dragon_with(f, ids, n);
}

void dragon_fight_on_crystal_destroyed(Entity *crystal, const DamageSource *s) {
    if (!crystal) return;
    DFight *f = fight_get(crystal->world);
    if (!f) return;
    int in_respawn = 0;
    for (int i = 0; i < f->crystal_count; i++) if (f->crystal_ids[i] == crystal->id) in_respawn = 1;
    if (f->respawn_state != RS_NONE && in_respawn) {
        f->respawn_state = RS_NONE;
        f->respawn_ticks = 0;
        fight_reset_spike_crystals(f);
        fight_generate_portal(f, 1);
        fight_write(f);
        return;
    }
    fight_find_alive_crystals(f);
    Entity *d = find_live_dragon(crystal->world);
    if (!d) return;
    int bx = floor_i(crystal->posX), by = floor_i(crystal->posY), bz = floor_i(crystal->posZ);
    void dragon_on_crystal_destroyed(Entity *e, Entity *crystal, int x, int y, int z, const DamageSource *s);
    dragon_on_crystal_destroyed(d, crystal, bx, by, bz, s);
}

void dragon_fight_tick(World *w) {
    DFight *f = fight_get(w);
    if (!f) return;
    if (++f->ticks_since_player_scan >= 20) {
        /* updatePlayers: the bar's players are the world's players that are alive (spectators too) and within 192
         * blocks of (0, 128, 0) (EntitySelectors.withinRange: getDistanceSq <= 192 * 192) */
        f->boss_player_count = 0;
        for (int i = 0; i < world_entity_count(w); i++) {
            Entity *p = world_entity_at(w, i);
            if (p->kind != ENT_PLAYER || !entity_is_alive(p) || f->boss_player_count >= 64) continue;
            if (entity_dist_sq_xyz(p, 0.0, 128.0, 0.0) <= 192.0 * 192.0) f->boss_players[f->boss_player_count++] = p->id;
        }
        f->has_players = f->boss_player_count > 0;
        f->ticks_since_player_scan = 0;
    }
    if (!f->has_players) return;
    if (f->scan_for_legacy) {
        log_info("dragon fight: scanning for a legacy world dragon fight");
        fight_load_chunks(f);
        end_spike_crystals_ensure(w);
        f->scan_for_legacy = 0;
        snprintf(g_legacy_scanned, sizeof g_legacy_scanned, "%s", f->w->dir);
        g_legacy_scanned_set = 1;
        int killed = has_dragon_been_killed(f);
        if (killed) {
            f->previously_killed = 1;
        } else {
            f->previously_killed = 0;
            fight_generate_portal(f, 0);
        }
        Entity *d = find_live_dragon(w);
        if (!d) {
            f->dragon_killed = 1;
        } else {
            f->dragon_most = d->uuid_most;
            f->dragon_least = d->uuid_least;
            f->has_dragon_uuid = 1;
            f->dragon_killed = 0;
            if (!killed) { entity_set_dead(d); f->has_dragon_uuid = 0; }
        }
        if (!f->previously_killed && f->dragon_killed) f->dragon_killed = 0;
        fight_write(f);
    }
    if (f->respawn_state != RS_NONE) {
        /* a respawn read from level.dat has no crystal list: look for the crystals again (vanilla then goes on to
         * process a null state when there are none, and throws; here the sequence just stays off) */
        if (!f->has_crystals) { f->respawn_state = RS_NONE; dragon_fight_try_respawn(w); }
        if (f->respawn_state != RS_NONE) spawn_state_process(f, f->respawn_state, f->respawn_ticks++);
    }
    if (!f->dragon_killed) {
        if (!f->has_dragon_uuid || ++f->ticks_since_dragon_seen >= 1200) {
            fight_load_chunks(f);
            Entity *d = find_live_dragon(w);
            if (!d) {
                log_info("dragon fight: haven't seen the dragon, respawning it");
                fight_create_new_dragon(f);
            } else {
                f->dragon_most = d->uuid_most;
                f->dragon_least = d->uuid_least;
                f->has_dragon_uuid = 1;
            }
            f->ticks_since_dragon_seen = 0;
        }
        if (++f->ticks_since_crystals_scanned >= 100) fight_find_alive_crystals(f);
    }
}

/* ================================================================== EntityDragon: path nodes */
static const int DRAGON_NEIGHBORS[24] = {
    6146, 8197, 8202, 16404, 32808, 32848, 65696, 131392, 131712, 263424, 526848, 525313,
    1581057, 3166214, 2138120, 6373424, 4358208, 12910976, 9044480, 9706496, 15216640, 0xD0E000, 11763712, 0x7E0000,
};

static void dragon_init_path_points(Entity *e) {
    DragonData *d = DRD(e);
    if (d->pp_ready) return;
    World *w = e->world;
    for (int i = 0; i < 24; i++) {
        int n3 = 5, n4 = i, n2, n;
        if (i < 12) {
            n2 = (int)(60.0f * mh_cos(2.0f * (-(float)M_PI + 0.2617994f * (float)n4)));
            n = (int)(60.0f * mh_sin(2.0f * (-(float)M_PI + 0.2617994f * (float)n4)));
        } else if (i < 20) {
            n4 -= 12;
            n2 = (int)(40.0f * mh_cos(2.0f * (-(float)M_PI + 0.3926991f * (float)n4)));
            n = (int)(40.0f * mh_sin(2.0f * (-(float)M_PI + 0.3926991f * (float)n4)));
            n3 += 10;
        } else {
            n4 -= 20;
            n2 = (int)(20.0f * mh_cos(2.0f * (-(float)M_PI + 0.7853982f * (float)n4)));
            n = (int)(20.0f * mh_sin(2.0f * (-(float)M_PI + 0.7853982f * (float)n4)));
        }
        int top = world_get_top_solid_or_liquid(w, n2, n) + n3;
        int n5 = END_SEA_LEVEL + 10 > top ? END_SEA_LEVEL + 10 : top;
        d->pp[i][0] = n2;
        d->pp[i][1] = n5;
        d->pp[i][2] = n;
    }
    d->pp_ready = 1;
}

static int dragon_crystal_gate(Entity *e) {   /* the "no crystals left" node offset used all over the phases */
    return dragon_fight_alive_crystals(e->world) == 0 ? 12 : 0;
}

static int dragon_nearest_pp(Entity *e, double x, double y, double z) {
    DragonData *d = DRD(e);
    dragon_init_path_points(e);
    float best = 10000.0f;
    int n = 0;
    int px = floor_i(x), py = floor_i(y), pz = floor_i(z);
    int start = dragon_crystal_gate(e);
    for (int i = start; i < 24; i++) {
        float dx = (float)(d->pp[i][0] - px), dy = (float)(d->pp[i][1] - py), dz = (float)(d->pp[i][2] - pz);
        float f2 = dx * dx + dy * dy + dz * dz;
        if (!(f2 < best)) continue;
        best = f2;
        n = i;
    }
    return n;
}

typedef struct { int x, y, z; float total, tonext, totarget; int prev, visited, open; } DPP;

static float pp_dist(const DPP *a, const DPP *b) {
    float dx = (float)(b->x - a->x), dy = (float)(b->y - a->y), dz = (float)(b->z - a->z);
    return (float)sqrt((double)(dx * dx + dy * dy + dz * dz));
}

static void dragon_build_path(const DPP *p, int start, int end, const int *extra, DragonPath *out) {
    int chain[32], n = 0;
    for (int i = end; i >= 0 && n < 30; i = p[i].prev) {
        chain[n++] = i;
        if (i == start) break;
    }
    out->len = 0;
    out->index = 0;
    for (int i = n - 1; i >= 0; i--) {
        out->x[out->len] = p[chain[i]].x;
        out->y[out->len] = p[chain[i]].y;
        out->z[out->len] = p[chain[i]].z;
        out->len++;
    }
    if (extra && out->len < 26) {
        out->x[out->len] = extra[0];
        out->y[out->len] = extra[1];
        out->z[out->len] = extra[2];
        out->len++;
    }
}

/* EntityDragon.findPath: A* over the 24 ring nodes (PathHeap replaced with a linear min scan) */
static int dragon_find_path(Entity *e, int from, int to, const int *extra, DragonPath *out) {
    DragonData *d = DRD(e);
    dragon_init_path_points(e);
    if (from < 0 || from >= 24 || to < 0 || to >= 24) return 0;
    DPP p[24];
    for (int i = 0; i < 24; i++) {
        p[i].x = d->pp[i][0]; p[i].y = d->pp[i][1]; p[i].z = d->pp[i][2];
        p[i].total = p[i].tonext = p[i].totarget = 0.0f;
        p[i].prev = -1; p[i].visited = 0; p[i].open = 0;
    }
    p[from].total = 0.0f;
    p[from].tonext = p[from].totarget = pp_dist(&p[from], &p[to]);
    p[from].open = 1;
    int best = from;
    for (;;) {
        int cur = -1;
        for (int i = 0; i < 24; i++)
            if (p[i].open && (cur < 0 || p[i].totarget < p[cur].totarget)) cur = i;
        if (cur < 0) break;
        p[cur].open = 0;
        if (cur == to) { dragon_build_path(p, from, to, extra, out); return 1; }
        if (pp_dist(&p[cur], &p[to]) < pp_dist(&p[best], &p[to])) best = cur;
        p[cur].visited = 1;
        int lo = dragon_crystal_gate(e);
        for (int n4 = lo; n4 < 24; n4++) {
            if ((DRAGON_NEIGHBORS[cur] & (1 << n4)) <= 0) continue;
            if (p[n4].visited) continue;
            float f = p[cur].total + pp_dist(&p[cur], &p[n4]);
            if (p[n4].open && !(f < p[n4].total)) continue;
            p[n4].prev = cur;
            p[n4].total = f;
            p[n4].tonext = pp_dist(&p[n4], &p[to]);
            p[n4].totarget = p[n4].total + p[n4].tonext;
            p[n4].open = 1;
        }
    }
    if (best == from) return 0;
    dragon_build_path(p, from, best, extra, out);
    return 1;
}

static int path_finished(const DragonPath *p) { return p->index >= p->len; }

/* ================================================================== phases */
int dragon_fight_phase_is_stationary(int phase) {
    return phase == DP_SITTING_FLAMING || phase == DP_SITTING_SCANNING || phase == DP_SITTING_ATTACKING || phase == DP_HOVER;
}

static float phase_max_rise_or_fall(int phase) {
    switch (phase) {
    case DP_LANDING: return 1.5f;
    case DP_CHARGING_PLAYER: case DP_DYING: return 3.0f;
    case DP_HOVER: return 1.0f;
    default: return 0.6f;
    }
}

static float phase_yaw_factor(Entity *e, int phase) {
    float f = mhf_sqrt(e->motionX * e->motionX + e->motionZ * e->motionZ) + 1.0f;
    float f2 = f < 40.0f ? f : 40.0f;
    if (phase == DP_LANDING) return f2 / f;
    return 0.7f / f2 / f;
}

static void phase_remove_area_effect(Entity *e) {
    DragonData *d = DRD(e);
    if (!d->cloud_id) return;
    Entity *c = world_entity_by_id(e->world, d->cloud_id);
    if (c) entity_set_dead(c);
    d->cloud_id = 0;
}

void dragon_fight_set_phase(Entity *e, int phase) {
    DragonData *d = DRD(e);
    if (phase < 0 || phase >= DP_COUNT) phase = DP_HOLDING_PATTERN;
    if (d->phase == phase) return;
    phase_remove_area_effect(e);
    d->phase = phase;
    /* IPhase.initPhase() for every phase: all the shared per-phase state is reset here */
    d->has_target = 0;
    d->has_path = 0;
    d->path.len = d->path.index = 0;
    d->t1 = 0;
    d->attack_target_id = 0;
    if (phase == DP_TAKEOFF) d->first_tick = 1;
    if (phase == DP_SITTING_FLAMING) d->flame_count++;
}

static void navigate_to_next_path_node(Entity *e) {
    DragonData *d = DRD(e);
    if (!d->has_path || path_finished(&d->path)) return;
    double vx = d->path.x[d->path.index], vy = d->path.y[d->path.index], vz = d->path.z[d->path.index];
    d->path.index++;
    double y;
    do { y = vy + (double)(jr_next_float(R(e)) * 20.0f); } while (y < vy);
    d->has_target = 1;
    d->tx = vx;
    d->ty = y;
    d->tz = vz;
}

/* the ring hop shared by PhaseHoldingPattern / PhaseStrafePlayer / PhaseTakeoff */
static void find_ring_path(Entity *e, int *clockwise) {
    DragonData *d = DRD(e);
    int n3 = dragon_nearest_pp(e, e->posX, e->posY, e->posZ);
    int n = n3;
    if (jr_next_int_n(R(e), 8) == 0) { *clockwise = !*clockwise; n += 6; }
    n = *clockwise ? n + 1 : n - 1;
    if (dragon_fight_alive_crystals(e->world) <= 0) {
        n -= 12;
        n &= 7;
        n += 12;
    } else {
        n %= 12;
        if (n < 0) n += 12;
    }
    d->has_path = dragon_find_path(e, n3, n, NULL, &d->path);
    if (d->has_path) d->path.index++;
}

static void phase_strafe_set_target(Entity *e, Entity *target) {
    DragonData *d = DRD(e);
    d->attack_target_id = target->id;
    int n = dragon_nearest_pp(e, e->posX, e->posY, e->posZ);
    int n2 = dragon_nearest_pp(e, target->posX, target->posY, target->posZ);
    int n3 = floor_i(target->posX), n4 = floor_i(target->posZ);
    double dx = (double)n3 - e->posX, dz = (double)n4 - e->posZ;
    double d3 = mhf_sqrt(dx * dx + dz * dz);
    double d4 = (double)0.4f + d3 / 80.0 - 1.0;
    if (d4 > 10.0) d4 = 10.0;
    int n5 = floor_i(target->posY + d4);
    int extra[3] = {n3, n5, n4};
    d->has_path = dragon_find_path(e, n, n2, extra, &d->path);
    if (d->has_path) {
        d->path.index++;
        navigate_to_next_path_node(e);
    }
}

static void phase_strafe_player(Entity *e, Entity *player) {
    dragon_fight_set_phase(e, DP_STRAFE_PLAYER);
    phase_strafe_set_target(e, player);
}

static void phase_holding_find_new_target(Entity *e) {
    DragonData *d = DRD(e);
    World *w = e->world;
    if (d->has_path && path_finished(&d->path)) {
        int py = world_get_top_solid_or_liquid(w, END_PODIUM_X, END_PODIUM_Z);
        int n = dragon_fight_alive_crystals(w);
        if (jr_next_int_n(R(e), n + 3) == 0) { dragon_fight_set_phase(e, DP_LANDING_APPROACH); return; }
        double dist = 64.0;
        Entity *pl = nearest_attackable_player(w, END_PODIUM_X + 0.5, py + 0.5, END_PODIUM_Z + 0.5, dist, dist);
        if (pl) dist = entity_dist_sq_xyz(pl, END_PODIUM_X + 0.5, py + 0.5, END_PODIUM_Z + 0.5) / 512.0;
        if (pl && (jr_next_int_n(R(e), abs((int)dist) + 2) == 0 || jr_next_int_n(R(e), n + 2) == 0)) {
            phase_strafe_player(e, pl);
            return;
        }
    }
    if (!d->has_path || path_finished(&d->path)) find_ring_path(e, &d->holding_clockwise);
    navigate_to_next_path_node(e);
}

static void phase_landing_approach_find_new_target(Entity *e) {
    DragonData *d = DRD(e);
    World *w = e->world;
    if (!d->has_path || path_finished(&d->path)) {
        int n2 = dragon_nearest_pp(e, e->posX, e->posY, e->posZ);
        int py = world_get_top_solid_or_liquid(w, END_PODIUM_X, END_PODIUM_Z);
        Entity *pl = nearest_attackable_player(w, END_PODIUM_X + 0.5, py + 0.5, END_PODIUM_Z + 0.5, 128.0, 128.0);
        int n;
        if (pl) {
            double len = sqrt(pl->posX * pl->posX + pl->posZ * pl->posZ);
            double nx = len < 1.0E-4 ? 0.0 : pl->posX / len, nz = len < 1.0E-4 ? 0.0 : pl->posZ / len;
            n = dragon_nearest_pp(e, -nx * 40.0, 105.0, -nz * 40.0);
        } else {
            n = dragon_nearest_pp(e, 40.0, py, 0.0);
        }
        int extra[3] = {END_PODIUM_X, py, END_PODIUM_Z};
        d->has_path = dragon_find_path(e, n2, n, extra, &d->path);
        if (d->has_path) d->path.index++;
    }
    navigate_to_next_path_node(e);
    if (d->has_path && path_finished(&d->path)) dragon_fight_set_phase(e, DP_LANDING);
}

static void phase_takeoff_find_new_target(Entity *e) {
    DragonData *d = DRD(e);
    int n = dragon_nearest_pp(e, e->posX, e->posY, e->posZ);
    Vec3d look = entity_look(e, 1.0f);
    int n2 = dragon_nearest_pp(e, -look.x * 40.0, 105.0, -look.z * 40.0);
    if (dragon_fight_alive_crystals(e->world) <= 0) {
        n2 -= 12;
        n2 &= 7;
        n2 += 12;
    } else {
        n2 %= 12;
        if (n2 < 0) n2 += 12;
    }
    d->has_path = dragon_find_path(e, n, n2, NULL, &d->path);
    if (d->has_path) {
        d->path.index++;
        navigate_to_next_path_node(e);
    }
}

static void phase_sitting_flaming_update(Entity *e) {
    DragonData *d = DRD(e);
    World *w = e->world;
    d->t1++;
    if (d->t1 >= 200) {
        dragon_fight_set_phase(e, d->flame_count >= 4 ? DP_TAKEOFF : DP_SITTING_SCANNING);
        return;
    }
    if (d->t1 != 10) return;
    const DragonPart *head = &d->parts[DPART_HEAD];
    double vx = head->x - e->posX, vz = head->z - e->posZ;
    double len = sqrt(vx * vx + vz * vz);
    if (len < 1.0E-4) { vx = 0.0; vz = 0.0; } else { vx /= len; vz /= len; }
    double x = head->x + vx * 5.0 / 2.0;
    double z = head->z + vz * 5.0 / 2.0;
    double y = head->y + (double)(head->h / 2.0f);
    while (world_is_air(w, floor_i(x), floor_i(y), floor_i(z)) && y > 0.0) y -= 1.0;
    y = (double)(floor_i(y) + 1);
    Entity *c = area_effect_cloud_create(w, x, y, z);
    if (!c) return;
    area_effect_cloud_set_owner(c, e, PT_DRAGON_BREATH);
    area_effect_cloud_setup(c, 5.0f, 0.0f, 20, 200, 0);
    area_effect_cloud_add_effect(c, EFF_INSTANT_DAMAGE, 0, 0, 0, 1);
    world_add_entity(w, c);
    d->cloud_id = c->id;
}

static void phase_sitting_scanning_update(Entity *e) {
    DragonData *d = DRD(e);
    World *w = e->world;
    d->t1++;
    Entity *pl = nearest_attackable_player(w, e->posX, e->posY, e->posZ, 20.0, 10.0);
    if (pl) {
        if (d->t1 > 25) { dragon_fight_set_phase(e, DP_SITTING_ATTACKING); return; }
        double vx = pl->posX - e->posX, vz = pl->posZ - e->posZ;
        double len = sqrt(vx * vx + vz * vz);
        if (len >= 1.0E-4) { vx /= len; vz /= len; }
        double sx = mh_sin(e->rotationYaw * RAD), sz = -mh_cos(e->rotationYaw * RAD);
        double slen = sqrt(sx * sx + sz * sz);
        if (slen >= 1.0E-4) { sx /= slen; sz /= slen; }
        float dot = (float)(sx * vx + sz * vz);
        float f2 = (float)(acos((double)clampf(dot, -1.0f, 1.0f)) * 57.2957763671875) + 0.5f;
        if (f2 < 0.0f || f2 > 10.0f) {
            double dx = pl->posX - d->parts[DPART_HEAD].x;
            double dz = pl->posZ - d->parts[DPART_HEAD].z;
            double d3 = clampd(wrapd(180.0 - atan2(dx, dz) * 57.2957763671875 - (double)e->rotationYaw), -100.0, 100.0);
            e->randomYawVelocity *= 0.8f;
            float f4 = mhf_sqrt(dx * dx + dz * dz) + 1.0f;
            float f3 = f4 > 40.0f ? 40.0f : f4;
            e->randomYawVelocity = (float)((double)e->randomYawVelocity + d3 * (double)(0.7f / f3 / f4));
            e->rotationYaw += e->randomYawVelocity;
        }
    } else if (d->t1 >= 100) {
        pl = nearest_attackable_player(w, e->posX, e->posY, e->posZ, 150.0, 150.0);
        dragon_fight_set_phase(e, DP_TAKEOFF);
        if (pl) {
            dragon_fight_set_phase(e, DP_CHARGING_PLAYER);
            d->has_target = 1;
            d->tx = pl->posX;
            d->ty = pl->posY;
            d->tz = pl->posZ;
        }
    }
}

static void phase_strafe_update(Entity *e) {
    DragonData *d = DRD(e);
    World *w = e->world;
    Entity *target = d->attack_target_id ? world_entity_by_id(w, d->attack_target_id) : NULL;
    if (!target || target->isDead) {
        dragon_fight_set_phase(e, DP_HOLDING_PATTERN);
        return;
    }
    if (d->has_path && path_finished(&d->path)) {
        double d4 = target->posX - e->posX, d5 = target->posZ - e->posZ;
        double dist = mhf_sqrt(d4 * d4 + d5 * d5);
        double d6 = (double)0.4f + dist / 80.0 - 1.0;
        if (d6 > 10.0) d6 = 10.0;
        d->has_target = 1;
        d->tx = target->posX;
        d->ty = target->posY + d6;
        d->tz = target->posZ;
    }
    double d3 = d->has_target ? (d->tx - e->posX) * (d->tx - e->posX) + (d->ty - e->posY) * (d->ty - e->posY) +
                                (d->tz - e->posZ) * (d->tz - e->posZ) : 0.0;
    if (d3 < 100.0 || d3 > 22500.0) {
        if (!d->has_path || path_finished(&d->path)) find_ring_path(e, &d->strafe_clockwise);
        navigate_to_next_path_node(e);
    }
    if (entity_dist_sq(target, e) >= 4096.0) { if (d->t1 > 0) d->t1--; return; }
    if (!entity_can_see(e, target)) { if (d->t1 > 0) d->t1--; return; }
    d->t1++;
    double vx = target->posX - e->posX, vz = target->posZ - e->posZ;
    double len = sqrt(vx * vx + vz * vz);
    if (len >= 1.0E-4) { vx /= len; vz /= len; }
    double sx = mh_sin(e->rotationYaw * RAD), sz = -mh_cos(e->rotationYaw * RAD);
    double slen = sqrt(sx * sx + sz * sz);
    if (slen >= 1.0E-4) { sx /= slen; sz /= slen; }
    float dot = (float)(sx * vx + sz * vz);
    float f2 = (float)(acos((double)clampf(dot, -1.0f, 1.0f)) * 57.2957763671875) + 0.5f;
    if (!(d->t1 >= 5 && f2 >= 0.0f && f2 < 10.0f)) return;
    Vec3d look = entity_look(e, 1.0f);
    const DragonPart *head = &d->parts[DPART_HEAD];
    double d8 = head->x - look.x;
    double d9 = head->y + (double)(head->h / 2.0f) + 0.5;
    double d10 = head->z - look.z;
    double d11 = target->posX - d8;
    double d12 = target->posY + (double)(target->height / 2.0f) - (d9 + (double)(head->h / 2.0f));
    double d13 = target->posZ - d10;
    world_play_event(w, NULL, 1017, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ), 0);
    Entity *fb = fireball_create(w, "dragon_fireball", e, d11, d12, d13);
    if (fb) {
        entity_set_location_and_angles(fb, d8, d9, d10, 0.0f, 0.0f);
        world_add_entity(w, fb);
    }
    d->t1 = 0;
    if (d->has_path) d->path.index = d->path.len;
    dragon_fight_set_phase(e, DP_HOLDING_PATTERN);
}

static void phase_do_local_update(Entity *e) {
    DragonData *d = DRD(e);
    World *w = e->world;
    double dist = d->has_target ? (d->tx - e->posX) * (d->tx - e->posX) + (d->ty - e->posY) * (d->ty - e->posY) +
                                  (d->tz - e->posZ) * (d->tz - e->posZ) : 0.0;
    switch (d->phase) {
    case DP_HOLDING_PATTERN:
        if (dist < 100.0 || dist > 22500.0 || e->collidedHorizontally || e->collidedVertically) phase_holding_find_new_target(e);
        break;
    case DP_STRAFE_PLAYER:
        phase_strafe_update(e);
        break;
    case DP_LANDING_APPROACH:
        if (dist < 100.0 || dist > 22500.0 || e->collidedHorizontally || e->collidedVertically) phase_landing_approach_find_new_target(e);
        break;
    case DP_LANDING: {
        if (!d->has_target) {
            int py = world_get_top_solid_or_liquid(w, END_PODIUM_X, END_PODIUM_Z);
            d->has_target = 1;
            d->tx = END_PODIUM_X;
            d->ty = py;
            d->tz = END_PODIUM_Z;
            dist = (d->tx - e->posX) * (d->tx - e->posX) + (d->ty - e->posY) * (d->ty - e->posY) + (d->tz - e->posZ) * (d->tz - e->posZ);
        }
        if (dist < 1.0) {
            d->flame_count = 0;                 /* PhaseSittingFlaming.resetFlameCount */
            dragon_fight_set_phase(e, DP_SITTING_SCANNING);
        }
        break;
    }
    case DP_TAKEOFF:
        if (d->first_tick || !d->has_path) {
            d->first_tick = 0;
            phase_takeoff_find_new_target(e);
        } else {
            int py = world_get_top_solid_or_liquid(w, END_PODIUM_X, END_PODIUM_Z);
            double dx = e->posX - (END_PODIUM_X + 0.5), dy = e->posY - (py + 0.5), dz = e->posZ - (END_PODIUM_Z + 0.5);
            if (dx * dx + dy * dy + dz * dz > 100.0) dragon_fight_set_phase(e, DP_HOLDING_PATTERN);
        }
        break;
    case DP_SITTING_FLAMING:
        phase_sitting_flaming_update(e);
        break;
    case DP_SITTING_SCANNING:
        phase_sitting_scanning_update(e);
        break;
    case DP_SITTING_ATTACKING:
        if (d->t1++ >= 40) dragon_fight_set_phase(e, DP_SITTING_FLAMING);
        break;
    case DP_CHARGING_PLAYER:
        if (!d->has_target) { dragon_fight_set_phase(e, DP_HOLDING_PATTERN); break; }
        if (d->t1 > 0 && d->t1++ >= 10) { dragon_fight_set_phase(e, DP_HOLDING_PATTERN); break; }
        if (dist < 100.0 || dist > 22500.0 || e->collidedHorizontally || e->collidedVertically) d->t1++;
        break;
    case DP_DYING:
        d->t1++;
        if (!d->has_target) {
            int py = world_get_height(w, END_PODIUM_X, END_PODIUM_Z);
            d->has_target = 1;
            d->tx = END_PODIUM_X;
            d->ty = py;
            d->tz = END_PODIUM_Z;
            dist = (d->tx - e->posX) * (d->tx - e->posX) + (d->ty - e->posY) * (d->ty - e->posY) + (d->tz - e->posZ) * (d->tz - e->posZ);
        }
        if (dist < 100.0 || dist > 22500.0 || e->collidedHorizontally || e->collidedVertically) living_set_health(e, 0.0f);
        else living_set_health(e, 1.0f);
        break;
    case DP_HOVER:
        if (!d->has_target) { d->has_target = 1; d->tx = e->posX; d->ty = e->posY; d->tz = e->posZ; }
        break;
    default:
        break;
    }
}

/* PhaseHoldingPattern.onCrystalDestroyed / EntityDragon.onCrystalDestroyed */
void dragon_on_crystal_destroyed(Entity *e, Entity *crystal, int x, int y, int z, const DamageSource *s) {
    DragonData *d = DRD(e);
    Entity *player = s && s->source && s->source->kind == ENT_PLAYER ? s->source
                                                                     : nearest_attackable_player(e->world, x + 0.5, y + 0.5, z + 0.5, 64.0, 64.0);
    if (crystal && crystal->id == d->healing_crystal_id) {
        DamageSource ex = ds_generic(DMG_EXPLOSION);
        ex.source = player;
        ex.flags |= DS_EXPLOSION;
        dragon_fight_attack_from(e, &ex, 10.0f, 1);
    }
    if (d->phase == DP_HOLDING_PATTERN && player && !(player->player && player->player->disable_damage))
        phase_strafe_player(e, player);
}

/* ================================================================== MultiPartEntityPart
 * Not in EntityList (no registry name: EntityList.getKey is null, its name entity.generic.name), never saved,
 * ticked or tracked by itself: the dragon moves it and the box queries and id lookups find it (entity.c). */
typedef struct { Entity *parent; int index; } PartData;
static void dragon_update_parts(Entity *e, int server);
static void dragon_parts_prev_pos(Entity *e);

/* MultiPartEntityPart.attackEntityFrom: isEntityInvulnerable, then the parent's attackEntityFromPart */
static int part_attack_from(Entity *p, const DamageSource *s, float amount) {
    PartData *pd = p->data;
    if (!pd || !pd->parent || entity_invulnerable_to(p, s)) return 0;
    return dragon_fight_attack_from(pd->parent, s, amount, pd->index);
}
static void part_tick(Entity *p) { (void)p; }
static int part_collidable(const Entity *p) { (void)p; return 1; }   /* canBeCollidedWith */
static int part_not_pushable(const Entity *p) { (void)p; return 0; }
static const EntityVT PART_VT = {
    .tick = part_tick, .attack_from = part_attack_from, .can_be_collided_with = part_collidable,
    .can_be_pushed = part_not_pushable,
};
static const EntityType PART_TYPE = {-1, "MultiPartEntityPart", NULL, 0.0f, 0.0f, 0, 0, CAT_MISC, ENT_MISC, &PART_VT,
                                     sizeof(PartData), NULL, ETF_NO_SAVE};

Entity *entity_part_parent(const Entity *e) {
    return e && e->type == &PART_TYPE && e->data ? ((const PartData *)e->data)->parent : NULL;
}

/* ================================================================== EntityDragon */
void dragon_fight_construct(Entity *e) {
    DragonData *d = DRD(e);
    e->isImmuneToFire = 1;
    e->noClip = 1;
    e->lv->experience_value = 0;
    living_set_base(e, ATTR_MAX_HEALTH, 200.0);
    e->health = 200.0f;
    d->phase = DP_HOVER;
    d->ring_index = -1;
    d->growl_time = 100;
    /* the sizes onLivingUpdate assigns every tick (the constructor's setSize only lasts until the first update) */
    static const float pw[DPART_COUNT] = {1.0f, 3.0f, 5.0f, 2.0f, 2.0f, 2.0f, 4.0f, 4.0f};
    static const float ph[DPART_COUNT] = {1.0f, 3.0f, 3.0f, 2.0f, 2.0f, 2.0f, 2.0f, 3.0f};
    for (int i = 0; i < DPART_COUNT; i++) { d->parts[i].w = pw[i]; d->parts[i].h = ph[i]; }
    /* new MultiPartEntityPart(this, name, w, h) for head 6x6, neck 6x6, body 8x8, three tails and two wings 4x4,
     * right after the dragon's own Entity constructor: their ids follow the dragon's */
    static const float cw[DPART_COUNT] = {6.0f, 6.0f, 8.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f};
    for (int i = 0; i < DPART_COUNT; i++) {
        Entity *p = entity_create(e->world, &PART_TYPE);
        ((PartData *)p->data)->parent = e;
        ((PartData *)p->data)->index = i;
        entity_set_size(p, cw[i], cw[i]);
        entity_set_position(p, 0.0, 0.0, 0.0);
        d->part_ent[i] = p;
    }
}

int dragon_fight_parts(Entity *e, Entity ***out) {
    DragonData *d = DRD(e);
    if (!d->part_ent[0]) return 0;
    *out = d->part_ent;
    return DPART_COUNT;
}

void dragon_fight_free_parts(Entity *e) {
    DragonData *d = DRD(e);
    for (int i = 0; i < DPART_COUNT; i++) { entity_free(d->part_ent[i]); d->part_ent[i] = NULL; }
}

/* MultiPartEntityPart.onUpdate (Entity.onUpdate: prevPos, water, fire, lava, the void), then
 * setLocationAndAngles(x, y, z, 0, 0) with the width / height onLivingUpdate assigned */
static void part_entity_update(Entity *e, int i) {
    DragonData *d = DRD(e);
    Entity *p = d->part_ent[i];
    if (!p) return;
    p->world = e->world;
    entity_base_update(p);
    p->width = d->parts[i].w;
    p->height = d->parts[i].h;
    p->posX = d->parts[i].x; p->posY = d->parts[i].y; p->posZ = d->parts[i].z;
    p->rotationYaw = p->prevRotationYaw = 0.0f;
    p->rotationPitch = p->prevRotationPitch = 0.0f;
    entity_set_position(p, d->parts[i].x, d->parts[i].y, d->parts[i].z);
}

static double movement_offset_y(Entity *e, int n);

static void movement_offsets(Entity *e, int n, float f, double out[3]) {
    DragonData *d = DRD(e);
    if (e->health <= 0.0f) f = 0.0f;
    f = 1.0f - f;
    int n2 = (d->ring_index - n) & 63;
    int n3 = (d->ring_index - n - 1) & 63;
    double a = d->ring_buffer[n2][0];
    double b = wrapd(d->ring_buffer[n3][0] - a);
    out[0] = a + b * (double)f;
    a = d->ring_buffer[n2][1];
    b = d->ring_buffer[n3][1] - a;
    out[1] = a + b * (double)f;
    out[2] = d->ring_buffer[n2][2] + (d->ring_buffer[n3][2] - d->ring_buffer[n2][2]) * (double)f;
}

static float dragon_head_y_offset(Entity *e) {
    if (dragon_fight_phase_is_stationary(DRD(e)->phase)) return -1.0f;
    double a[3], b[3];
    movement_offsets(e, 5, 1.0f, a);
    movement_offsets(e, 0, 1.0f, b);
    return (float)(a[1] - b[1]);
}

static AABB part_bb(const DragonPart *p) {
    double h = p->w / 2.0;
    return aabb(p->x - h, p->y, p->z - h, p->x + h, p->y + (double)p->h, p->z + h);
}

static void part_set(DragonPart *p, double x, double y, double z) {
    p->prev_x = p->x; p->prev_y = p->y; p->prev_z = p->z;
    p->x = x; p->y = y; p->z = z;
}

static void dragon_update_ender_crystal(Entity *e) {
    DragonData *d = DRD(e);
    World *w = e->world;
    if (d->healing_crystal_id) {
        Entity *c = world_entity_by_id(w, d->healing_crystal_id);
        if (!c || c->isDead) d->healing_crystal_id = 0;
        else if (e->ticksExisted % 10 == 0 && e->health < entity_max_health(e)) living_set_health(e, e->health + 1.0f);
    }
    if (jr_next_int_n(R(e), 10) != 0) return;
    Entity *list[256];
    int n = world_entities_in_aabb(w, NULL, aabb_grow(e->bb, 32.0, 32.0, 32.0), is_crystal_filter, NULL, list, 256);
    Entity *best = NULL;
    double bd = 0.0;
    for (int i = 0; i < n; i++) {
        double d2 = entity_dist_sq(list[i], e);
        if (best && !(d2 < bd)) continue;
        bd = d2;
        best = list[i];
    }
    d->healing_crystal_id = best ? best->id : 0;
}

static void collide_with_entities(Entity *e, AABB box) {
    DragonData *d = DRD(e);
    AABB body = part_bb(&d->parts[DPART_BODY]);
    double cx = (body.minX + body.maxX) / 2.0, cz = (body.minZ + body.maxZ) / 2.0;
    Entity *local[256], **list;
    int n;
    list = world_entities_in_aabb_alloc(e->world, e, box, is_living_filter, NULL, local, 256, &n);
    for (int i = 0; i < n; i++) {
        Entity *o = list[i];
        double d3 = o->posX - cx, d4 = o->posZ - cz;
        double d5 = d3 * d3 + d4 * d4;
        /* vanilla divides by d5 as it is; at the exact centre that is 0 / 0 and the entity's motion becomes NaN,
         * which would corrupt it for good: the centre gets the push of a hundredth of a block instead */
        if (d5 < 1.0E-4) d5 = 1.0E-4;
        entity_add_velocity(o, d3 / d5 * 4.0, 0.20000000298023224, d4 / d5 * 4.0);
        if (dragon_fight_phase_is_stationary(d->phase)) continue;
        if (o->lv && o->lv->revenge_timer >= o->ticksExisted - 2) continue;
        DamageSource s = ds_mob(e);
        entity_attack_from(o, &s, 5.0f);
        combat_apply_thorns(o, e);   /* applyEnchantments: the victim's Thorns hits the dragon (its body part) */
    }
    if (list != local) free(list);
}

static void attack_entities_in_list(Entity *e, AABB box) {
    Entity *local[256], **list;
    int n;
    list = world_entities_in_aabb_alloc(e->world, e, box, is_living_filter, NULL, local, 256, &n);
    for (int i = 0; i < n; i++) {
        DamageSource s = ds_mob(e);
        entity_attack_from(list[i], &s, 10.0f);
        combat_apply_thorns(list[i], e);   /* applyEnchantments */
    }
    if (list != local) free(list);
}

static int destroy_blocks_in_aabb(Entity *e, AABB box) {
    World *w = e->world;
    int x0 = floor_i(box.minX), y0 = floor_i(box.minY), z0 = floor_i(box.minZ);
    int x1 = floor_i(box.maxX), y1 = floor_i(box.maxY), z1 = floor_i(box.maxZ);
    int blocked = 0, broke = 0;
    int griefing = gamerule_bool(w, "mobGriefing", 1);
    for (int x = x0; x <= x1; x++)
        for (int y = y0; y <= y1; y++)
            for (int z = z0; z <= z1; z++) {
                if (y < 0 || y > 255) continue;
                BState s = world_get_state(w, x, y, z);
                const Material *m = blk_material(s);
                if (m == &MAT_AIR || m == &MAT_FIRE) continue;
                if (!griefing) { blocked = 1; continue; }
                int id = BS_ID(s);
                if (id == 166 || id == ID_OBSIDIAN || id == ID_END_STONE || id == ID_BEDROCK || id == ID_END_PORTAL ||
                    id == ID_END_PORTAL_FRAME) { blocked = 1; continue; }
                if (id == 137 || id == 210 || id == 211 || id == ID_IRON_BARS || id == ID_END_GATEWAY) { blocked = 1; continue; }
                /* Forge: ForgeEventFactory.onEntityDestroyBlock - a cancelled LivingDestroyBlockEvent stops the dragon */
                if (!mods_event_living_destroy_block(e, x, y, z, s)) { blocked = 1; continue; }
                broke = world_set_air(w, x, y, z) || broke;
            }
    if (broke) {
        double px = box.minX + (box.maxX - box.minX) * (double)jr_next_float(R(e));
        double py = box.minY + (box.maxY - box.minY) * (double)jr_next_float(R(e));
        double pz = box.minZ + (box.maxZ - box.minZ) * (double)jr_next_float(R(e));
        world_spawn_particle(w, PT_EXPLOSION_LARGE, px, py, pz, 0, 0, 0, 0);
    }
    return blocked;
}

void dragon_fight_living_update(Entity *e) {
    DragonData *d = DRD(e);
    World *w = e->world;
    d->prev_anim_time = d->anim_time;
    if (e->health <= 0.0f) {
        float f4 = (jr_next_float(R(e)) - 0.5f) * 8.0f;
        float f3 = (jr_next_float(R(e)) - 0.5f) * 4.0f;
        float f5 = (jr_next_float(R(e)) - 0.5f) * 8.0f;
        world_spawn_particle(w, PT_EXPLOSION_LARGE, e->posX + (double)f4, e->posY + 2.0 + (double)f3, e->posZ + (double)f5, 0, 0, 0, 0);
        return;
    }
    dragon_update_ender_crystal(e);
    float f4 = 0.2f / (mhf_sqrt(e->motionX * e->motionX + e->motionZ * e->motionZ) * 10.0f + 1.0f);
    if (dragon_fight_phase_is_stationary(d->phase)) d->anim_time += 0.1f;
    else if (d->slowed) d->anim_time += f4 * 0.5f;
    else { f4 *= (float)pow(2.0, e->motionY); d->anim_time += f4; }
    e->rotationYaw = wrapf(e->rotationYaw);
    if (e->lv && e->lv->no_ai) { d->anim_time = 0.5f; return; }   /* isAIDisabled */
    if (d->ring_index < 0) {
        for (int i = 0; i < 64; i++) { d->ring_buffer[i][0] = e->rotationYaw; d->ring_buffer[i][1] = e->posY; }
    }
    if (++d->ring_index == 64) d->ring_index = 0;
    d->ring_buffer[d->ring_index][0] = e->rotationYaw;
    d->ring_buffer[d->ring_index][1] = e->posY;
    /* ---- server branch ---- */
    int before = d->phase;
    phase_do_local_update(e);
    if (d->phase != before) phase_do_local_update(e);
    if (d->has_target) {
        double d3 = d->tx - e->posX, d2 = d->ty - e->posY, dz = d->tz - e->posZ;
        double d5 = d3 * d3 + d2 * d2 + dz * dz;
        float f2 = phase_max_rise_or_fall(d->phase);
        double horiz = mhf_sqrt(d3 * d3 + dz * dz);
        d2 = clampd(horiz > 1.0E-8 ? d2 / horiz : (d2 > 0 ? 1e9 : -1e9), -(double)f2, (double)f2);
        e->motionY += d2 * (double)0.1f;
        e->rotationYaw = wrapf(e->rotationYaw);
        double d6 = clampd(wrapd(180.0 - atan2(d3, dz) * 57.2957763671875 - (double)e->rotationYaw), -50.0, 50.0);
        double vx = d->tx - e->posX, vy = d->ty - e->posY, vz = d->tz - e->posZ;
        double vlen = sqrt(vx * vx + vy * vy + vz * vz);
        if (vlen < 1.0E-4) { vx = vy = vz = 0.0; } else { vx /= vlen; vy /= vlen; vz /= vlen; }
        double sx = mh_sin(e->rotationYaw * RAD), sy = e->motionY, sz = -mh_cos(e->rotationYaw * RAD);
        double slen = sqrt(sx * sx + sy * sy + sz * sz);
        if (slen < 1.0E-4) { sx = sy = sz = 0.0; } else { sx /= slen; sy /= slen; sz /= slen; }
        float f = ((float)(sx * vx + sy * vy + sz * vz) + 0.5f) / 1.5f;
        if (f < 0.0f) f = 0.0f;
        e->randomYawVelocity *= 0.8f;
        e->randomYawVelocity = (float)((double)e->randomYawVelocity + d6 * (double)phase_yaw_factor(e, d->phase));
        e->rotationYaw += e->randomYawVelocity * 0.1f;
        float f6 = (float)(2.0 / (d5 + 1.0));
        entity_move_relative(e, 0.0f, 0.0f, -1.0f, 0.06f * (f * f6 + (1.0f - f6)));
        if (d->slowed) entity_move(e, 0, e->motionX * (double)0.8f, e->motionY * (double)0.8f, e->motionZ * (double)0.8f);
        else entity_move(e, 0, e->motionX, e->motionY, e->motionZ);
        double mx = e->motionX, my = e->motionY, mz = e->motionZ;
        double mlen = sqrt(mx * mx + my * my + mz * mz);
        if (mlen < 1.0E-4) { mx = my = mz = 0.0; } else { mx /= mlen; my /= mlen; mz /= mlen; }
        float f8 = ((float)(mx * sx + my * sy + mz * sz) + 1.0f) / 2.0f;
        f8 = 0.8f + 0.15f * f8;
        e->motionX *= (double)f8;
        e->motionZ *= (double)f8;
        e->motionY *= (double)0.91f;
    }
    e->renderYawOffset = e->rotationYaw;
    e->rotationYawHead = e->rotationYaw;
    dragon_update_parts(e, 1);
    d->slowed = destroy_blocks_in_aabb(e, part_bb(&d->parts[DPART_HEAD])) |
                destroy_blocks_in_aabb(e, part_bb(&d->parts[DPART_NECK])) |
                destroy_blocks_in_aabb(e, part_bb(&d->parts[DPART_BODY]));
    DFight *f = fight_get(w);
    if (f && f->has_dragon_uuid && e->uuid_most == f->dragon_most && e->uuid_least == f->dragon_least)
        f->ticks_since_dragon_seen = 0;
    dragon_parts_prev_pos(e);
}

/* onLivingUpdate's last loop: each part's prevPos is where it stood before this update */
static void dragon_parts_prev_pos(Entity *e) {
    DragonData *d = DRD(e);
    for (int i = 0; i < DPART_COUNT; i++) {
        Entity *p = d->part_ent[i];
        if (!p) continue;
        p->prevPosX = d->parts[i].prev_x; p->prevPosY = d->parts[i].prev_y; p->prevPosZ = d->parts[i].prev_z;
    }
}

/* EntityDragon.onLivingUpdate's body parts, both sides: body and wings, the wing knock-back and head / neck bites
 * (server only, while hurtTime is 0), then head, neck and the three tail segments; each part entity has its own
 * Entity.onUpdate first */
static void dragon_update_parts(Entity *e, int server) {
    DragonData *d = DRD(e);
    float f9 = (float)(movement_offset_y(e, 5) - movement_offset_y(e, 10)) * 10.0f * RAD;
    float f10 = mh_cos(f9), f11 = mh_sin(f9);
    float f12 = e->rotationYaw * RAD;
    float f13 = mh_sin(f12), f14 = mh_cos(f12);
    part_set(&d->parts[DPART_BODY], e->posX + (double)(f13 * 0.5f), e->posY, e->posZ - (double)(f14 * 0.5f));
    part_entity_update(e, DPART_BODY);
    part_set(&d->parts[DPART_WING1], e->posX + (double)(f14 * 4.5f), e->posY + 2.0, e->posZ + (double)(f13 * 4.5f));
    part_entity_update(e, DPART_WING1);
    part_set(&d->parts[DPART_WING2], e->posX - (double)(f14 * 4.5f), e->posY + 2.0, e->posZ - (double)(f13 * 4.5f));
    part_entity_update(e, DPART_WING2);
    if (server && e->hurtTime == 0) {
        collide_with_entities(e, aabb_offset(aabb_grow(part_bb(&d->parts[DPART_WING1]), 4.0, 2.0, 4.0), 0.0, -2.0, 0.0));
        collide_with_entities(e, aabb_offset(aabb_grow(part_bb(&d->parts[DPART_WING2]), 4.0, 2.0, 4.0), 0.0, -2.0, 0.0));
        attack_entities_in_list(e, aabb_grow(part_bb(&d->parts[DPART_HEAD]), 1.0, 1.0, 1.0));
        attack_entities_in_list(e, aabb_grow(part_bb(&d->parts[DPART_NECK]), 1.0, 1.0, 1.0));
    }
    double off5[3];
    movement_offsets(e, 5, 1.0f, off5);
    float f15 = mh_sin(e->rotationYaw * RAD - e->randomYawVelocity * 0.01f);
    float f16 = mh_cos(e->rotationYaw * RAD - e->randomYawVelocity * 0.01f);
    float hy = dragon_head_y_offset(e);
    part_set(&d->parts[DPART_HEAD], e->posX + (double)(f15 * 6.5f * f10), e->posY + (double)hy + (double)(f11 * 6.5f),
             e->posZ - (double)(f16 * 6.5f * f10));
    part_set(&d->parts[DPART_NECK], e->posX + (double)(f15 * 5.5f * f10), e->posY + (double)hy + (double)(f11 * 5.5f),
             e->posZ - (double)(f16 * 5.5f * f10));
    part_entity_update(e, DPART_HEAD);
    part_entity_update(e, DPART_NECK);
    for (int n = 0; n < 3; n++) {
        double off2[3];
        movement_offsets(e, 12 + n * 2, 1.0f, off2);
        float f17 = e->rotationYaw * RAD + wrapf((float)(off2[0] - off5[0])) * RAD;
        float f18 = mh_sin(f17), f19 = mh_cos(f17);
        float f = (float)(n + 1) * 2.0f;
        part_set(&d->parts[DPART_TAIL1 + n], e->posX - (double)((f13 * 1.5f + f18 * f) * f10),
                 e->posY + (off2[1] - off5[1]) - (double)((f + 1.5f) * f11) + 1.5,
                 e->posZ + (double)((f14 * 1.5f + f19 * f) * f10));
        part_entity_update(e, DPART_TAIL1 + n);
    }
    d->parts_ready = 1;
}

static double movement_offset_y(Entity *e, int n) {
    double o[3];
    movement_offsets(e, n, 1.0f, o);
    return o[1];
}

/* EntityDragon.onLivingUpdate on a client (the dragon has no super.onLivingUpdate; entity_net.c has already moved it
 * toward the server position, which vanilla does inside its isRemote branch): the wing flap and growl sounds, which
 * only the client plays (World.playSound(x, y, z, ...) on a WorldClient), animTime from the motion, the healing
 * crystal the beam is drawn to, the phase's client effects, and the ring buffer of past yaw / height the neck and
 * tail follow. The death explosions are this copy's own (onDeathUpdate counts deathTicks for the death beams too). */
/* Vec3d.normalize: the length through MathHelper.sqrt (a float), zero below 1.0E-4 */
static Vec3d vec_normalize(Vec3d v) {
    double l = (double)(float)sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    return l < 1.0E-4 ? v3d(0.0, 0.0, 0.0) : v3d(v.x / l, v.y / l, v.z / l);
}

/* EntityDragon.getHeadLookVec(1.0f): landing or taking off, pitched down by the distance to the podium; sitting,
 * 45 degrees down; otherwise the plain look */
static Vec3d dragon_head_look(Entity *e) {
    DragonData *d = DRD(e);
    float pitch = e->rotationPitch;
    if (d->phase == DP_LANDING || d->phase == DP_TAKEOFF) {
        int py = world_get_top_solid_or_liquid(e->world, END_PODIUM_X, END_PODIUM_Z);
        double dx = (double)END_PODIUM_X + 0.5 - e->posX, dy = (double)py + 0.5 - e->posY, dz = (double)END_PODIUM_Z + 0.5 - e->posZ;
        float f2 = fmaxf((float)sqrt(dx * dx + dy * dy + dz * dz) / 4.0f, 1.0f);   /* getDistanceSqToCenter */
        float f3 = 6.0f / f2;
        e->rotationPitch = -f3 * 1.5f * 5.0f;
    } else if (dragon_fight_phase_is_stationary(d->phase)) {
        e->rotationPitch = -45.0f;
    }
    Vec3d v = entity_look(e, 1.0f);
    e->rotationPitch = pitch;
    return v;
}

/* IPhase.doClientRenderEffects, the client's half of the current phase (EntityDragon.onLivingUpdate, world.isRemote):
 * PhaseDying's huge explosions every tenth tick, PhaseLanding's and PhaseSittingFlaming's dragon breath from the head
 * (their vec3d.rotateYaw results are thrown away, so every particle leaves the same way), PhaseSittingAttacking's
 * growl. d->t1 is the phase's own counter (time / flameTicks), which initPhase zeroes when the data watcher changes
 * the phase (dragon_set_int, mobs_hostile2.c). */
static void dragon_client_render_effects(Entity *e) {
    DragonData *d = DRD(e);
    World *w = e->world;
    const DragonPart *head = &d->parts[DPART_HEAD];
    switch (d->phase) {
    case DP_DYING:
        if (d->t1++ % 10 == 0) {
            float f = (jr_next_float(R(e)) - 0.5f) * 8.0f;
            float f2 = (jr_next_float(R(e)) - 0.5f) * 4.0f;
            float f3 = (jr_next_float(R(e)) - 0.5f) * 8.0f;
            world_spawn_particle(w, PT_EXPLOSION_HUGE, e->posX + (double)f, e->posY + 2.0 + (double)f2, e->posZ + (double)f3, 0, 0, 0, 0);
        }
        break;
    case DP_LANDING: {
        Vec3d v = vec_normalize(dragon_head_look(e));
        double x = head->x, y = head->y + (double)(head->h / 2.0f), z = head->z;
        for (int i = 0; i < 8; i++) {
            double px = x + jr_next_gaussian(R(e)) / 2.0;
            double py = y + jr_next_gaussian(R(e)) / 2.0;
            double pz = z + jr_next_gaussian(R(e)) / 2.0;
            world_spawn_particle(w, PT_DRAGON_BREATH, px, py, pz, -v.x * (double)0.08f + e->motionX, -v.y * (double)0.3f + e->motionY,
                                 -v.z * (double)0.08f + e->motionZ, 0);
        }
        break;
    }
    case DP_SITTING_ATTACKING:
        world_play_sound(w, NULL, e->posX, e->posY, e->posZ, "entity.enderdragon.growl", living_sound_category(e), 2.5f,
                         0.8f + jr_next_float(R(e)) * 0.3f);
        break;
    case DP_SITTING_FLAMING:
        if (++d->t1 % 2 == 0 && d->t1 < 10) {
            Vec3d v = vec_normalize(dragon_head_look(e));
            double x = head->x, y = head->y + (double)(head->h / 2.0f), z = head->z;
            for (int i = 0; i < 8; i++) {
                double px = x + jr_next_gaussian(R(e)) / 2.0;
                double py = y + jr_next_gaussian(R(e)) / 2.0;
                double pz = z + jr_next_gaussian(R(e)) / 2.0;
                for (int j = 0; j < 6; j++)
                    world_spawn_particle(w, PT_DRAGON_BREATH, px, py, pz, -v.x * (double)0.08f * (double)j, -v.y * (double)0.6f,
                                         -v.z * (double)0.08f * (double)j, 0);
            }
        }
        break;
    default: break;
    }
}

void dragon_fight_client_living_update(Entity *e) {
    DragonData *d = DRD(e);
    World *w = e->world;
    if (e->health <= 0.0f) {
        /* EntityLivingBase.onEntityUpdate -> EntityDragon.onDeathUpdate, before onLivingUpdate and on both sides:
         * deathTicks, and from 180 to 200 a huge explosion a tick on the client's world */
        d->death_ticks++;
        if (d->death_ticks >= 180 && d->death_ticks <= 200) {
            float f = (jr_next_float(R(e)) - 0.5f) * 8.0f;
            float f2 = (jr_next_float(R(e)) - 0.5f) * 4.0f;
            float f3 = (jr_next_float(R(e)) - 0.5f) * 8.0f;
            world_spawn_particle(w, PT_EXPLOSION_HUGE, e->posX + (double)f, e->posY + 2.0 + (double)f2, e->posZ + (double)f3, 0, 0, 0, 0);
        }
    }
    if (!e->silent) {
        float f = mh_cos(d->anim_time * ((float)M_PI * 2.0f)), f2 = mh_cos(d->prev_anim_time * ((float)M_PI * 2.0f));
        if (f2 <= -0.3f && f >= -0.3f)
            world_play_sound(w, NULL, e->posX, e->posY, e->posZ, "entity.enderdragon.flap", living_sound_category(e), 5.0f,
                             0.8f + jr_next_float(R(e)) * 0.3f);
        if (!dragon_fight_phase_is_stationary(d->phase) && --d->growl_time < 0) {
            world_play_sound(w, NULL, e->posX, e->posY, e->posZ, "entity.enderdragon.growl", living_sound_category(e), 2.5f,
                             0.8f + jr_next_float(R(e)) * 0.3f);
            d->growl_time = 200 + jr_next_int_n(R(e), 200);
        }
    }
    d->prev_anim_time = d->anim_time;
    if (e->health <= 0.0f) {
        float f4 = (jr_next_float(R(e)) - 0.5f) * 8.0f;
        float f3 = (jr_next_float(R(e)) - 0.5f) * 4.0f;
        float f5 = (jr_next_float(R(e)) - 0.5f) * 8.0f;
        world_spawn_particle(w, PT_EXPLOSION_LARGE, e->posX + (double)f4, e->posY + 2.0 + (double)f3, e->posZ + (double)f5, 0, 0, 0, 0);
        return;
    }
    dragon_update_ender_crystal(e);
    float f4 = 0.2f / (mhf_sqrt(e->motionX * e->motionX + e->motionZ * e->motionZ) * 10.0f + 1.0f);
    if (dragon_fight_phase_is_stationary(d->phase)) d->anim_time += 0.1f;
    else if (d->slowed) d->anim_time += f4 * 0.5f;
    else { f4 *= (float)pow(2.0, e->motionY); d->anim_time += f4; }
    e->rotationYaw = wrapf(e->rotationYaw);
    if (e->lv && e->lv->no_ai) { d->anim_time = 0.5f; return; }   /* isAIDisabled */
    if (d->ring_index < 0) {
        for (int i = 0; i < 64; i++) { d->ring_buffer[i][0] = e->rotationYaw; d->ring_buffer[i][1] = e->posY; }
    }
    if (++d->ring_index == 64) d->ring_index = 0;
    d->ring_buffer[d->ring_index][0] = e->rotationYaw;
    d->ring_buffer[d->ring_index][1] = e->posY;
    dragon_client_render_effects(e);   /* phaseManager.getCurrentPhase().doClientRenderEffects() */
    e->renderYawOffset = e->rotationYaw;
    e->rotationYawHead = e->rotationYaw;
    /* the parts follow on the client too: the crosshair picks them, and an attack names a part's id */
    dragon_update_parts(e, 0);
    dragon_parts_prev_pos(e);
}

/* EntityDragon.getMovementOffsets for the renderer: 0 until the ring buffer has its first entry */
int dragon_fight_movement_offsets(const Entity *e, int n, float partial, double out[3]) {
    if (!e || !e->data || !entity_is_type(e, "ender_dragon") || DRD(e)->ring_index < 0) return 0;
    movement_offsets((Entity *)e, n, partial, out);
    return 1;
}

/* EntityDragon.onDeathUpdate */
void dragon_fight_death_update(Entity *e) {
    DragonData *d = DRD(e);
    World *w = e->world;
    d->death_ticks++;
    if (d->death_ticks >= 180 && d->death_ticks <= 200) {
        float f = (jr_next_float(R(e)) - 0.5f) * 8.0f;
        float f2 = (jr_next_float(R(e)) - 0.5f) * 4.0f;
        float f3 = (jr_next_float(R(e)) - 0.5f) * 8.0f;
        world_spawn_particle(w, PT_EXPLOSION_HUGE, e->posX + (double)f, e->posY + 2.0 + (double)f2, e->posZ + (double)f3, 0, 0, 0, 0);
    }
    int loot = gamerule_bool(w, "doMobLoot", 1);
    /* 12000 only when the dragon has a fight manager (a server's End) that has never seen a dragon die */
    int total = fight_get(w) && !dragon_fight_previously_killed(w) ? 12000 : 500;
    if (d->death_ticks > 150 && d->death_ticks % 5 == 0 && loot) {
        int n = (int)((float)total * 0.08f);
        while (n > 0) { int k = xp_orb_split(n); n -= k; entity_spawn_xp_orb(w, e->posX, e->posY, e->posZ, k); }
    }
    if (d->death_ticks == 1) world_play_event(w, NULL, 1028, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ), 0);
    entity_move(e, 0, 0.0, 0.10000000149011612, 0.0);
    e->rotationYaw += 20.0f;
    e->renderYawOffset = e->rotationYaw;
    if (d->death_ticks != 200) return;
    if (loot) {
        int n = (int)((float)total * 0.2f);
        while (n > 0) { int k = xp_orb_split(n); n -= k; entity_spawn_xp_orb(w, e->posX, e->posY, e->posZ, k); }
    }
    dragon_fight_process_dragon_death(e);
    entity_set_dead(e);
}

/* EntityDragon.attackEntityFromPart: the phase's getAdjustedDamage (PhaseSittingBase: an arrow is set on fire and
 * does nothing), a quarter plus at most 1 for any part but the head, and only a player's or an explosion's damage
 * reaches the health (attackDragonFrom = EntityLivingBase.attackEntityFrom); a hit worth less than 0.01 is refused,
 * which is what makes an arrow bounce off a sitting dragon */
int dragon_fight_attack_from(Entity *e, const DamageSource *s, float amount, int part) {
    DragonData *d = DRD(e);
    if ((d->phase == DP_SITTING_FLAMING || d->phase == DP_SITTING_SCANNING || d->phase == DP_SITTING_ATTACKING) &&
        s->immediate && s->immediate->kind == ENT_ARROW) {
        entity_set_fire(s->immediate, 1);
        amount = 0.0f;
    }
    if (part != DPART_HEAD) amount = amount / 4.0f + (amount < 1.0f ? amount : 1.0f);
    if (amount < 0.01f) return 0;
    if (!(s->source && s->source->kind == ENT_PLAYER) && !(s->flags & DS_EXPLOSION)) return 1;
    float before = e->health;
    living_attack_from(e, s, amount);
    if (e->health <= 0.0f && !dragon_fight_phase_is_stationary(d->phase)) {
        living_set_health(e, 1.0f);
        dragon_fight_set_phase(e, DP_DYING);
    }
    if (dragon_fight_phase_is_stationary(d->phase)) {
        d->sitting_damage = (int)((float)d->sitting_damage + (before - e->health));
        if ((float)d->sitting_damage > 0.25f * entity_max_health(e)) {
            d->sitting_damage = 0;
            dragon_fight_set_phase(e, DP_TAKEOFF);
        }
    }
    return 1;
}
