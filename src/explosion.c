/* explosion.c - Explosion.doExplosionA/doExplosionB (World.newExplosion). The affected-block set is iterated in
 * java.util.HashSet order (BlockPos.hashCode buckets) so drop randomness consumes world.rand like vanilla. */
#include "mods.h"          /* the mod event bus: inert with no mod loaded */
#include "world.h"
#include "entity.h"
#include "player.h"
#include "blocks_internal.h"
#include "events.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>

int entity_parts(Entity *e, Entity ***out);   /* entity.c: Entity.getParts */

int entity_parts(Entity *e, Entity ***out);   /* entity.c: Entity.getParts */

int entity_parts(Entity *e, Entity ***out);   /* entity.c: Entity.getParts */

int world_entity_count(World *w);
Entity *world_entity_at(World *w, int i);
DamageSource ds_explosion(Entity *exploder);   /* combat.c */
double ench_blast_reduction(Entity *e, double amount);   /* combat.c */

typedef struct { int x, y, z; int32_t hash; int order, bucket; } EPos;

static int32_t blockpos_hash(int x, int y, int z) {
    /* Vec3i.hashCode: (getY() + getZ() * 31) * 31 + getX() */
    return (int32_t)(((uint32_t)y + (uint32_t)z * 31u) * 31u + (uint32_t)x);
}

static int32_t spread(int32_t h) { return h ^ (int32_t)((uint32_t)h >> 16); }

/* HashSet iteration order: by bucket (spread(hash) & (table size - 1), filled in before the sort), then insertion
 * order within a bucket. [simperf] the bucket used to come from a file-wide table size, which explosions on the
 * client's and the server's threads at once could trample; it is the entry's own now. */
static int epos_cmp(const void *a, const void *b) {
    const EPos *p = a, *q = b;
    if (p->bucket != q->bucket) return p->bucket < q->bucket ? -1 : 1;
    return p->order - q->order;
}

static float world_block_density(World *w, Vec3d from, AABB bb) {
    double dx = 1.0 / ((bb.maxX - bb.minX) * 2.0 + 1.0);
    double dy = 1.0 / ((bb.maxY - bb.minY) * 2.0 + 1.0);
    double dz = 1.0 / ((bb.maxZ - bb.minZ) * 2.0 + 1.0);
    double ox = (1.0 - floor(1.0 / dx) * dx) / 2.0;
    double oz = (1.0 - floor(1.0 / dz) * dz) / 2.0;
    if (dx < 0.0 || dy < 0.0 || dz < 0.0) return 0.0f;
    int clear = 0, total = 0;
    for (float fx = 0.0f; fx <= 1.0f; fx = (float)((double)fx + dx))
        for (float fy = 0.0f; fy <= 1.0f; fy = (float)((double)fy + dy))
            for (float fz = 0.0f; fz <= 1.0f; fz = (float)((double)fz + dz)) {
                Vec3d p = v3d(bb.minX + (bb.maxX - bb.minX) * fx + ox, bb.minY + (bb.maxY - bb.minY) * fy,
                              bb.minZ + (bb.maxZ - bb.minZ) * fz + oz);
                if (world_ray_trace(w, p, from, 0, 0, 0).type == HIT_MISS) clear++;
                total++;
            }
    return (float)clear / (float)total;
}

/* EntityWither.canDestroyBlock */
static int wither_can_destroy(int id) {
    return id != ID_BEDROCK && id != 119 && id != 120 && id != 137 && id != 210 && id != 211 && id != ID_BARRIER &&
           id != 255 && id != 217 && id != 36 && id != 209;
}

/* exploder == null ? block.getExplosionResistance(null) : exploder.getExplosionResistance(explosion, world, pos, state).
 * Entity's default is the block's resistance / 5; EntityWitherSkull caps it at 0.8 for a blue (invulnerable) skull
 * on every block the wither may destroy. */
/* [entities] EntityMinecartTNT.getExplosionResistance / canExplosionDestroyBlock: an ignited TNT cart spares rails and
 * the blocks under them (resistance 0, never destroyed) */
static int is_rail_id(int id) { return id == 66 || id == 27 || id == 28 || id == 157; }
static int tnt_cart_spares(World *w, Entity *exploder, int x, int y, int z, const Block *b) {
    if (!exploder || !entity_is_type(exploder, "tnt_minecart") || entity_get_int(exploder, "minecart.fuse", -1) < 0) return 0;
    return is_rail_id(b->id) || is_rail_id(BS_ID(world_get_state(w, x, y + 1, z)));
}

static float exploder_resistance(World *w, Entity *exploder, int x, int y, int z, const Block *b) {
    float f = b->resistance / 5.0f;
    if (tnt_cart_spares(w, exploder, x, y, z, b)) return 0.0f;
    if (exploder && entity_is_type(exploder, "wither_skull") && entity_get_int(exploder, "wither_skull.invulnerable", 0) &&
        wither_can_destroy(b->id) && f > 0.8f)
        f = 0.8f;
    return f;
}

/* [entities] Explosion.getExplosivePlacedBy: a primed TNT's placer, a living exploder itself, else nobody */
Entity *entity_tnt_placer(Entity *tnt);   /* entity.c */
static Entity *explosive_placed_by(Entity *exploder) {
    if (!exploder) return NULL;
    if (exploder->kind == ENT_TNT) return entity_tnt_placer(exploder);
    return entity_is_living(exploder) ? exploder : NULL;
}

/* [entities] the client random of NetHandlerPlayClient's Explosion.doExplosionB(true) (block particles) and the
 * Explosion's own Random for fire (audit: both drew from World.rand, shifting the server's sequence) */
static __thread JRandom g_client_rand, g_fire_rand;   /* per thread: the client's and the server's explosions */
static __thread int g_rand_init;
static void expl_rand_init(void) {
    if (g_rand_init) return;
    /* [blocks] both are Java's new Random(), seeded from the clock (seedUniquifier ^ System.nanoTime) */
    int64_t clock_seed = (int64_t)time(NULL) * 1000000007LL ^ (int64_t)clock();
    jr_seed(&g_client_rand, clock_seed ^ INT64_C(8682522807148012));
    jr_seed(&g_fire_rand, clock_seed ^ INT64_C(181783497276652981));
    g_rand_init = 1;
}

int (*g_explosion_hook)(World *w, int send, double x, double y, double z, float size, const int *blocks, int nblocks,
                        Entity *const *players, const double *knockback, int nplayers);

/* Explosion.doExplosionA's rays: the blocks they reach (affectedBlockPositions), in vanilla's HashSet order; *out is
 * malloc'd (NULL when none), the count returned */
static int explosion_rays(World *w, Entity *exploder, double x, double y, double z, float size, EPos **out) {
    EPos *set = NULL;
    int n = 0, cap = 0;
    /* [simperf] HashSet.add's "already there?": an open-addressing table of indices into set, keyed by the position
     * (it was a walk of the whole set at every step of every ray: ~31k steps against ~900 positions per TNT). The set
     * and its insertion order are what they were. */
    int *seen = NULL, seen_cap = 0;
    for (int i = 0; i < 16; i++)
        for (int j = 0; j < 16; j++)
            for (int k = 0; k < 16; k++) {
                if (i != 0 && i != 15 && j != 0 && j != 15 && k != 0 && k != 15) continue;
                double rx = (float)i / 15.0f * 2.0f - 1.0f, ry = (float)j / 15.0f * 2.0f - 1.0f, rz = (float)k / 15.0f * 2.0f - 1.0f;
                double len = sqrt(rx * rx + ry * ry + rz * rz);
                rx /= len; ry /= len; rz /= len;
                double px = x, py = y, pz = z;
                for (float f = size * (0.7f + jr_next_float(&w->rand) * 0.6f); f > 0.0f; f -= 0.22500001f) {
                    int bx = floor_i(px), by = floor_i(py), bz = floor_i(pz);
                    BState s = world_get_state(w, bx, by, bz);
                    const Block *b = bs_block(s);
                    if (b->material != &MAT_AIR) f -= (exploder_resistance(w, exploder, bx, by, bz, b) + 0.3f) * 0.3f;
                    if (f > 0.0f && !tnt_cart_spares(w, exploder, bx, by, bz, b)) {   /* canExplosionDestroyBlock */
                        int32_t h = blockpos_hash(bx, by, bz);
                        if ((n + 1) * 2 > seen_cap) {   /* grow (and start) the table: at most half full */
                            int ncap = seen_cap ? seen_cap * 2 : 1024;
                            free(seen);
                            seen = xmalloc(sizeof *seen * (size_t)ncap);
                            for (int q = 0; q < ncap; q++) seen[q] = -1;
                            seen_cap = ncap;
                            for (int q = 0; q < n; q++) {
                                uint32_t s = ((uint32_t)set[q].hash * 2654435761u) & (uint32_t)(seen_cap - 1);
                                while (seen[s] >= 0) s = (s + 1) & (uint32_t)(seen_cap - 1);
                                seen[s] = q;
                            }
                        }
                        uint32_t s = ((uint32_t)h * 2654435761u) & (uint32_t)(seen_cap - 1);
                        int dup = 0;
                        for (; seen[s] >= 0; s = (s + 1) & (uint32_t)(seen_cap - 1)) {
                            const EPos *q = &set[seen[s]];
                            if (q->hash == h && q->x == bx && q->y == by && q->z == bz) { dup = 1; break; }
                        }
                        if (!dup) {
                            if (n == cap) { cap = cap ? cap * 2 : 256; set = xrealloc(set, sizeof(EPos) * (size_t)cap); }
                            set[n].x = bx; set[n].y = by; set[n].z = bz; set[n].hash = h; set[n].order = n;
                            seen[s] = n;
                            n++;
                        }
                    }
                    px += rx * (double)0.3f; py += ry * (double)0.3f; pz += rz * (double)0.3f;
                }
            }
    free(seen);
    int table = 16;   /* HashMap's table after n adds: doubled whenever the size passes 3/4 of it */
    while (n > table * 3 / 4) table *= 2;
    for (int i = 0; i < n; i++) set[i].bucket = spread(set[i].hash) & (table - 1);
    if (n > 0) qsort(set, (size_t)n, sizeof(EPos), epos_cmp);
    *out = set;
    return n;
}

/* World.getEntitiesWithinAABBExcludingEntity(exploder, area): the entities in doExplosionA's box, each followed by
 * those of its parts (the dragon's MultiPartEntityPart) that are in it too; collected first, as vanilla's list is.
 * *out malloc'd. */
static int explosion_entities(World *w, Entity *exploder, double x, double y, double z, float size, Entity ***out) {
    float f2 = size * 2.0f;
    AABB area = aabb(floor_i(x - f2 - 1.0), floor_i(y - f2 - 1.0), floor_i(z - f2 - 1.0),
                     floor_i(x + f2 + 1.0), floor_i(y + f2 + 1.0), floor_i(z + f2 + 1.0));
    Entity **hit = NULL;
    int nhit = 0, hcap = 0;
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i), **parts;
        if (e->isDead || !aabb_intersects(e->bb, area)) continue;
        int np = entity_parts(e, &parts);
        if (nhit + 1 + np > hcap) { hcap = (nhit + 1 + np) * 2; hit = xrealloc(hit, sizeof *hit * (size_t)hcap); }
        if (e != exploder) hit[nhit++] = e;
        for (int k = 0; k < np; k++)
            if (parts[k] != exploder && !parts[k]->isDead && aabb_intersects(parts[k]->bb, area)) hit[nhit++] = parts[k];
    }
    *out = hit;
    return nhit;
}

/* the rest of doExplosionA: each entity of the list hurt and pushed by how much of it the explosion sees; a player's
 * push goes into *kb_players / *kb (Explosion.playerKnockbackMap, malloc'd) */
static void explosion_hit(World *w, Entity *exploder, double x, double y, double z, float size, Entity **hit, int nhit,
                          Entity ***kb_players_out, double **kb_out, int *nkb_out) {
    float f2 = size * 2.0f;
    Vec3d center = v3d(x, y, z);
    Entity *placer = explosive_placed_by(exploder);
    Entity **kb_players = NULL;
    double *kb = NULL;
    int nkb = 0;
    for (int i = 0; i < nhit; i++) {
        Entity *e = hit[i];
        /* [entities] Entity.isImmuneToExplosions: an invisible armor stand is skipped entirely */
        if (e->type && entity_is_type(e, "armor_stand") && e->invisible) continue;
        double dist = sqrt((e->posX - x) * (e->posX - x) + (e->posY - y) * (e->posY - y) + (e->posZ - z) * (e->posZ - z)) / (double)f2;
        if (dist > 1.0) continue;
        double ex = e->posX - x, ey = e->posY + (double)entity_get_eye_height(e) - y, ez = e->posZ - z;   /* getEyeHeight() */
        double el = (double)(float)sqrt(ex * ex + ey * ey + ez * ez);
        if (el == 0.0) continue;
        ex /= el; ey /= el; ez /= el;
        double density = world_block_density(w, center, e->bb);
        double impact = (1.0 - dist) * density;
        /* DamageSource.causeExplosionDamage(explosion): "explosion.player" from getExplosivePlacedBy() (a primed TNT's
         * placer, a living exploder) */
        DamageSource ds = ds_explosion(placer);
        entity_attack_from(e, &ds, (float)(int)((impact * impact + impact) / 2.0 * 7.0 * (double)f2 + 1.0));
        if (e->kind == ENT_PLAYER && e->player) {
            /* the client applies the SPacketExplosion knockback (unreduced) unless spectating or flying in creative */
            if (e->player->game_type == 3 || (e->player->is_creative && e->player->is_flying)) continue;
            e->motionX += (double)(float)(ex * impact);   /* SPacketExplosion carries floats */
            e->motionY += (double)(float)(ey * impact);
            e->motionZ += (double)(float)(ez * impact);
            kb_players = xrealloc(kb_players, sizeof *kb_players * (size_t)(nkb + 1));
            kb = xrealloc(kb, sizeof *kb * 3 * (size_t)(nkb + 1));
            kb_players[nkb] = e;
            kb[nkb * 3] = ex * impact; kb[nkb * 3 + 1] = ey * impact; kb[nkb * 3 + 2] = ez * impact;
            nkb++;
            continue;
        }
        /* [entities] EnchantmentProtection.getBlastDamageReduction for living entities (audit: never applied) */
        double push = entity_is_living(e) ? ench_blast_reduction(e, impact) : impact;
        e->motionX += ex * push;
        e->motionY += ey * push;
        e->motionZ += ez * push;
    }
    *kb_players_out = kb_players;
    *kb_out = kb;
    *nkb_out = nkb;
}

/* Explosion.doExplosionB over the block list: the sound, the particles, the blocks destroyed (smoke: damagesTerrain),
 * the fire. particles: doExplosionB(spawnParticles)'s block particles. packet: this is WorldServer.newExplosion,
 * whose SPacketExplosion (the blocks, each player's knockback) goes to the served players afterwards. */
static void explosion_b(World *w, Entity *exploder, double x, double y, double z, float size, int fire, int smoke,
                        int particles, EPos *set, int n, int packet, Entity **kb_players, double *kb, int nkb) {
    Entity *placer = explosive_placed_by(exploder);
    world_play_sound(w, NULL, x, y, z, "entity.generic.explode", SC_BLOCKS, 4.0f,
                     (1.0f + jr_float_diff(&w->rand) * 0.2f) * 0.7f);
    /* [entities] the client's Explosion (SPacketExplosion, players within 64 blocks) always damagesTerrain: a big
     * explosion shows EXPLOSION_HUGE even when the server's did not break blocks (then its block list is empty); its
     * block particles use the client's World.rand (audit: LARGE for non-griefing explosions, particles from the server's
     * World.rand) */
    expl_rand_init();
    /* a served world's clients are sent SPacketExplosion below and draw all of this themselves (the server's own
     * World.spawnParticle calls reach nobody - ServerWorldEventHandler.spawnParticle is empty) */
    int served = !w->is_remote && g_explosion_hook && g_explosion_hook(w, 0, x, y, z, size, NULL, 0, NULL, NULL, 0);
    int client = 0;
    for (int i = 0; i < world_entity_count(w) && !client && !served; i++) {
        Entity *p = world_entity_at(w, i);
        if (p->kind != ENT_PLAYER) continue;
        double qx = p->posX - x, qy = p->posY - y, qz = p->posZ - z;
        client = qx * qx + qy * qy + qz * qz < 4096.0;
    }
    if (client) world_spawn_particle(w, size < 2.0f ? PT_EXPLOSION_LARGE : PT_EXPLOSION_HUGE, x, y, z, 1.0, 0.0, 0.0, 0);
    if (smoke) {
        for (int i = 0; i < n; i++) {
            int bx = set[i].x, by = set[i].y, bz = set[i].z;
            BState s = world_get_state(w, bx, by, bz);
            const Block *b = bs_block(s);
            if (client && particles) {
                JRandom *cr = &g_client_rand;
                double px = (float)bx + jr_next_float(cr), py = (float)by + jr_next_float(cr), pz = (float)bz + jr_next_float(cr);
                double dx = px - x, dy = py - y, dz = pz - z;
                double d = (double)(float)sqrt(dx * dx + dy * dy + dz * dz);
                dx /= d; dy /= d; dz /= d;
                double scale = 0.5 / (d / (double)size + 0.1);
                scale *= (double)(jr_next_float(cr) * jr_next_float(cr) + 0.3f);
                dx *= scale; dy *= scale; dz *= scale;
                world_spawn_particle(w, PT_EXPLOSION_NORMAL, (px + x) / 2.0, (py + y) / 2.0, (pz + z) / 2.0, dx, dy, dz, 0);
                world_spawn_particle(w, PT_SMOKE_NORMAL, px, py, pz, dx, dy, dz, 0);
            }
            if (b->material == &MAT_AIR) continue;
            /* canDropFromExplosion (false only for TNT), then the block's own dropBlockAsItemWithChance(1/size, 0):
             * crop and stem seeds, leaves' saplings and apples, bed and banner items from the tile, ore and spawner
             * XP, silverfish; skulls, shulker boxes and other tile drops follow from breakBlock in world_set_state */
            if (b->id != ID_TNT) block_drop_as_item_with_chance(b, w, bx, by, bz, s, 1.0f / size, 0);
            world_set_state(w, bx, by, bz, BS_AIR, 3);
            if (b->id == ID_TNT) {
                /* BlockTNT.onExplosionDestroy: a primed TNT with the explosion's placer and a 10..29 tick fuse, no
                 * sound (audit: fuse 80, the primed sound, the exploder itself as igniter) */
                void entity_spawn_tnt_chain(World *w, double x, double y, double z, Entity *placer);
                entity_spawn_tnt_chain(w, bx + 0.5, by, bz + 0.5, placer);
            }
        }
    }
    if (served && packet) {
        /* WorldServer.newExplosion: clearAffectedBlockPositions when it does not damage terrain, then the packet */
        int *xyz = xmalloc(sizeof *xyz * 3 * (size_t)(n > 0 ? n : 1));
        for (int i = 0; i < n; i++) { xyz[i * 3] = set[i].x; xyz[i * 3 + 1] = set[i].y; xyz[i * 3 + 2] = set[i].z; }
        g_explosion_hook(w, 1, x, y, z, size, xyz, smoke ? n : 0, kb_players, kb, nkb);
        free(xyz);
    }
    if (fire) {
        JRandom r = g_fire_rand;   /* Explosion.random: new Random() per explosion */
        jr_seed(&g_fire_rand, jr_next_long(&g_fire_rand));
        for (int i = 0; i < n; i++) {
            int bx = set[i].x, by = set[i].y, bz = set[i].z;
            if (blk_material(world_get_state(w, bx, by, bz)) != &MAT_AIR) continue;
            BState below = world_get_state(w, bx, by - 1, bz);
            const Block *bb = bs_block(below);
            if (!bb->cls->is_full_block(bb, below) || jr_next_int_n(&r, 3) != 0) continue;
            world_set_state(w, bx, by, bz, block_by_id(ID_FIRE)->default_state, 3);
        }
    }
}

void world_new_explosion(World *w, Entity *exploder, double x, double y, double z, float size, int fire, int smoke) {
    /* ForgeEventFactory.onExplosionStart */
    if (!w->is_remote && !mods_event_explosion(w, exploder, x, y, z, size)) return;
    /* ---- doExplosionA ---- */
    EPos *set = NULL;
    int n = explosion_rays(w, exploder, x, y, z, size, &set), cap = n;
    Entity **hit = NULL;
    int nhit = explosion_entities(w, exploder, x, y, z, size, &hit);
    /* Forge's ForgeEventFactory.onExplosionDetonate(world, this, list, f3): the blocks to destroy and that entity list,
     * which a listener may shorten, before anything is hit */
    if (!w->is_remote && mods_listened(MOD_EV_EXPLOSION_DETONATE)) {
        int *blocks = n > 0 ? xmalloc(sizeof(int) * 3 * (size_t)n) : NULL, nb = n * 3;
        for (int i = 0; i < n; i++) { blocks[i * 3] = set[i].x; blocks[i * 3 + 1] = set[i].y; blocks[i * 3 + 2] = set[i].z; }
        mods_event_explosion_detonate(w, exploder, x, y, z, size, &blocks, &nb, hit, &nhit);
        /* affectedBlockPositions as the listeners left it, in its order */
        n = 0;
        for (int i = 0; i + 2 < nb; i += 3) {
            if (n == cap) { cap = cap ? cap * 2 : 256; set = xrealloc(set, sizeof(EPos) * (size_t)cap); }
            set[n].x = blocks[i]; set[n].y = blocks[i + 1]; set[n].z = blocks[i + 2];
            set[n].hash = blockpos_hash(set[n].x, set[n].y, set[n].z);
            set[n].order = n;
            n++;
        }
        free(blocks);
    }
    Entity **kb_players = NULL;
    double *kb = NULL;
    int nkb = 0;
    explosion_hit(w, exploder, x, y, z, size, hit, nhit, &kb_players, &kb, &nkb);
    free(hit);
    /* ---- doExplosionB ---- */
    explosion_b(w, exploder, x, y, z, size, fire, smoke, 1, set, n, 1, kb_players, kb, nkb);
    free(kb_players);
    free(kb);
    free(set);
}

/* ---- a Forge mod's own Explosion object (forge_ext.c): new Explosion(...), then its doExplosionA and doExplosionB,
 * which run vanilla's halves of the above one at a time - the mod sees and edits affectedBlockPositions between them
 * (clearAffectedBlockPositions for an explosion that breaks nothing), posts ExplosionEvent.Detonate with its own
 * object, and no SPacketExplosion is sent (vanilla sends one only from WorldServer.newExplosion) */
int explosion_affected_blocks(World *w, Entity *exploder, double x, double y, double z, float size, int **xyz) {
    EPos *set = NULL;
    int n = explosion_rays(w, exploder, x, y, z, size, &set);
    int *v = xmalloc(sizeof *v * 3 * (size_t)(n > 0 ? n : 1));
    for (int i = 0; i < n; i++) { v[i * 3] = set[i].x; v[i * 3 + 1] = set[i].y; v[i * 3 + 2] = set[i].z; }
    free(set);
    *xyz = v;
    return n;
}

int explosion_victims(World *w, Entity *exploder, double x, double y, double z, float size, Entity ***out) {
    return explosion_entities(w, exploder, x, y, z, size, out);
}

int explosion_hit_entities(World *w, Entity *exploder, double x, double y, double z, float size, Entity **hit, int nhit,
                           Entity ***players, double **knockback) {
    int nkb = 0;
    explosion_hit(w, exploder, x, y, z, size, hit, nhit, players, knockback, &nkb);
    return nkb;
}

void explosion_destroy(World *w, Entity *exploder, double x, double y, double z, float size, int fire, int damages_terrain,
                       int particles, const int *xyz, int n) {
    EPos *set = xmalloc(sizeof(EPos) * (size_t)(n > 0 ? n : 1));
    for (int i = 0; i < n; i++) {
        set[i].x = xyz[i * 3]; set[i].y = xyz[i * 3 + 1]; set[i].z = xyz[i * 3 + 2];
        set[i].hash = blockpos_hash(set[i].x, set[i].y, set[i].z);
        set[i].order = i;
    }
    explosion_b(w, exploder, x, y, z, size, fire, damages_terrain, particles, set, n, 0, NULL, NULL, 0);
    free(set);
}

void world_explode(World *w, Entity *source, double x, double y, double z, float strength, int fire, int smoke) {
    world_new_explosion(w, source, x, y, z, strength, fire, smoke);
}
