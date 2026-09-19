/* explosion.c - Explosion.doExplosionA/doExplosionB (World.newExplosion). The affected-block set is iterated in
 * java.util.HashSet order (BlockPos.hashCode buckets) so drop randomness consumes world.rand like vanilla. */
#include "world.h"
#include "entity.h"
#include "player.h"
#include "blocks_internal.h"
#include "events.h"
#include <stdlib.h>
#include <string.h>

int world_entity_count(World *w);
Entity *world_entity_at(World *w, int i);
DamageSource ds_explosion(Entity *exploder);   /* combat.c */

typedef struct { int x, y, z; int32_t hash; int order; } EPos;

static int32_t blockpos_hash(int x, int y, int z) {
    /* Vec3i.hashCode: (getY() + getZ() * 31) * 31 + getX() */
    return (int32_t)(((uint32_t)y + (uint32_t)z * 31u) * 31u + (uint32_t)x);
}

static int32_t spread(int32_t h) { return h ^ (int32_t)((uint32_t)h >> 16); }

static int g_cap;
static int epos_cmp(const void *a, const void *b) {
    const EPos *p = a, *q = b;
    int ba = spread(p->hash) & (g_cap - 1), bb = spread(q->hash) & (g_cap - 1);
    if (ba != bb) return ba < bb ? -1 : 1;
    return p->order - q->order;
}

float world_block_density(World *w, Vec3d from, AABB bb) {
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
static float exploder_resistance(Entity *exploder, const Block *b) {
    float f = b->resistance / 5.0f;
    if (exploder && entity_is_type(exploder, "wither_skull") && entity_get_int(exploder, "wither_skull.invulnerable", 0) &&
        wither_can_destroy(b->id) && f > 0.8f)
        f = 0.8f;
    return f;
}

void world_new_explosion(World *w, Entity *exploder, double x, double y, double z, float size, int fire, int smoke) {
    /* ---- doExplosionA ---- */
    EPos *set = NULL;
    int n = 0, cap = 0;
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
                    if (b->material != &MAT_AIR) f -= (exploder_resistance(exploder, b) + 0.3f) * 0.3f;
                    if (f > 0.0f) {
                        int32_t h = blockpos_hash(bx, by, bz);
                        int dup = 0;
                        for (int q = 0; q < n; q++) if (set[q].hash == h && set[q].x == bx && set[q].y == by && set[q].z == bz) { dup = 1; break; }
                        if (!dup) {
                            if (n == cap) { cap = cap ? cap * 2 : 256; set = xrealloc(set, sizeof(EPos) * (size_t)cap); }
                            set[n].x = bx; set[n].y = by; set[n].z = bz; set[n].hash = h; set[n].order = n;
                            n++;
                        }
                    }
                    px += rx * (double)0.3f; py += ry * (double)0.3f; pz += rz * (double)0.3f;
                }
            }
    g_cap = 16;
    while (n > g_cap * 3 / 4) g_cap *= 2;
    qsort(set, (size_t)n, sizeof(EPos), epos_cmp);

    float f2 = size * 2.0f;
    AABB area = aabb(floor_i(x - f2 - 1.0), floor_i(y - f2 - 1.0), floor_i(z - f2 - 1.0),
                     floor_i(x + f2 + 1.0), floor_i(y + f2 + 1.0), floor_i(z + f2 + 1.0));
    Vec3d center = v3d(x, y, z);
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (e == exploder || e->isDead || !aabb_intersects(e->bb, area)) continue;
        double dist = sqrt((e->posX - x) * (e->posX - x) + (e->posY - y) * (e->posY - y) + (e->posZ - z) * (e->posZ - z)) / (double)f2;
        if (dist > 1.0) continue;
        double ex = e->posX - x, ey = e->posY + (double)e->eyeHeight - y, ez = e->posZ - z;
        double el = (double)(float)sqrt(ex * ex + ey * ey + ez * ez);
        if (el == 0.0) continue;
        ex /= el; ey /= el; ez /= el;
        double density = world_block_density(w, center, e->bb);
        double impact = (1.0 - dist) * density;
        /* DamageSource.causeExplosionDamage(explosion): "explosion.player" from getExplosivePlacedBy() (the exploder
         * when it is an EntityLivingBase; a primed TNT's placer is not tracked, so TNT gives plain "explosion") */
        DamageSource ds = ds_explosion(exploder && entity_is_living(exploder) ? exploder : NULL);
        entity_attack_from(e, &ds, (float)(int)((impact * impact + impact) / 2.0 * 7.0 * (double)f2 + 1.0));
        if (e->kind == ENT_PLAYER && e->player && (e->player->game_type == 3 || (e->player->is_creative && e->player->is_flying))) continue;
        e->motionX += ex * impact;
        e->motionY += ey * impact;
        e->motionZ += ez * impact;
    }

    /* ---- doExplosionB ---- */
    world_play_sound(w, NULL, x, y, z, "entity.generic.explode", SC_BLOCKS, 4.0f,
                     (1.0f + (jr_next_float(&w->rand) - jr_next_float(&w->rand)) * 0.2f) * 0.7f);
    world_spawn_particle(w, (size < 2.0f || !smoke) ? PT_EXPLOSION_LARGE : PT_EXPLOSION_HUGE, x, y, z, 1.0, 0.0, 0.0, 0);
    if (smoke) {
        for (int i = 0; i < n; i++) {
            int bx = set[i].x, by = set[i].y, bz = set[i].z;
            BState s = world_get_state(w, bx, by, bz);
            const Block *b = bs_block(s);
            double px = (float)bx + jr_next_float(&w->rand), py = (float)by + jr_next_float(&w->rand), pz = (float)bz + jr_next_float(&w->rand);
            double dx = px - x, dy = py - y, dz = pz - z;
            double d = (double)(float)sqrt(dx * dx + dy * dy + dz * dz);
            dx /= d; dy /= d; dz /= d;
            double scale = 0.5 / (d / (double)size + 0.1);
            scale *= (double)(jr_next_float(&w->rand) * jr_next_float(&w->rand) + 0.3f);
            dx *= scale; dy *= scale; dz *= scale;
            world_spawn_particle(w, PT_EXPLOSION_NORMAL, (px + x) / 2.0, (py + y) / 2.0, (pz + z) / 2.0, dx, dy, dz, 0);
            world_spawn_particle(w, PT_SMOKE_NORMAL, px, py, pz, dx, dy, dz, 0);
            if (b->material == &MAT_AIR) continue;
            /* canDropFromExplosion (false only for TNT), then the block's own dropBlockAsItemWithChance(1/size, 0):
             * crop and stem seeds, leaves' saplings and apples, bed and banner items from the tile, ore and spawner
             * XP, silverfish; skulls, shulker boxes and other tile drops follow from breakBlock in world_set_state */
            if (b->id != ID_TNT) block_drop_as_item_with_chance(b, w, bx, by, bz, s, 1.0f / size, 0);
            world_set_state(w, bx, by, bz, BS_AIR, 3);
            if (b->id == ID_TNT) {
                /* BlockTNT.onExplosionDestroy: short random fuse */
                void entity_spawn_tnt(World *w, double x, double y, double z, Entity *igniter);
                entity_spawn_tnt(w, bx + 0.5, by, bz + 0.5, exploder);
            }
        }
    }
    if (fire) {
        JRandom r;
        jr_seed(&r, jr_next_long(&w->rand));
        for (int i = 0; i < n; i++) {
            int bx = set[i].x, by = set[i].y, bz = set[i].z;
            if (blk_material(world_get_state(w, bx, by, bz)) != &MAT_AIR) continue;
            BState below = world_get_state(w, bx, by - 1, bz);
            const Block *bb = bs_block(below);
            if (!bb->cls->is_full_block(bb, below) || jr_next_int_n(&r, 3) != 0) continue;
            world_set_state(w, bx, by, bz, block_by_id(ID_FIRE)->default_state, 3);
        }
    }
    free(set);
}

void world_explode(World *w, Entity *source, double x, double y, double z, float strength, int fire, int smoke) {
    world_new_explosion(w, source, x, y, z, strength, fire, smoke);
}
