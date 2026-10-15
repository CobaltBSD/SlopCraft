/* end_gateway.c - net.minecraft.tileentity.TileEntityEndGateway.teleportEntity (and the generators it needs,
 * WorldGenEndGateway and WorldGenEndIsland). tile_tick.c owns the Age / cooldown counters of the tile entity and
 * calls end_gateway_teleport() from its gateway branch.
 *
 * The exit portal of a gateway is cached in the tile entity's "ExitPortal" compound exactly like vanilla, so a
 * gateway pair survives a save/load round trip. "ExactTeleport" is honoured for the pair the dragon's death
 * creates (the return gateway teleports straight back to its partner). */
#include "entity_internal.h"
#include "dragon_fight.h"
#include <math.h>

Nbt *tile_get(World *w, int x, int y, int z);
Nbt *tile_get_or_create(World *w, int x, int y, int z);
int nbt_has(const Nbt *c, const char *name);

/* WorldGenerator.setBlockAndNotifyAdequately for the generators built with new WorldGenEndGateway() /
 * new WorldGenEndIsland() (doBlockNotify false): setBlockState(pos, state, 2), no neighbour updates */
static void gw_set(World *w, int x, int y, int z, int id, int meta) {
    if (y < 0 || y > 255) return;
    world_set_state(w, x, y, z, id ? block_state_from_legacy(id, meta) : BS_AIR, 2);
}

/* WorldGenEndGateway.generate */
void end_gateway_generate(World *w, int x, int y, int z) {
    for (int dx = -1; dx <= 1; dx++)
        for (int dy = -2; dy <= 2; dy++)
            for (int dz = -1; dz <= 1; dz++) {
                int bx = dx == 0, by = dy == 0, bz = dz == 0, edge = (dy == 2 || dy == -2);
                if (bx && by && bz) { gw_set(w, x + dx, y + dy, z + dz, ID_END_GATEWAY, 0); continue; }
                if (by) { gw_set(w, x + dx, y + dy, z + dz, 0, 0); continue; }
                if (edge && bx && bz) { gw_set(w, x + dx, y + dy, z + dz, ID_BEDROCK, 0); continue; }
                if ((!bx && !bz) || edge) { gw_set(w, x + dx, y + dy, z + dz, 0, 0); continue; }
                gw_set(w, x + dx, y + dy, z + dz, ID_BEDROCK, 0);
            }
}

static void gateway_set_exit(World *w, int x, int y, int z, int ex, int ey, int ez, int exact) {
    Nbt *t = tile_get_or_create(w, x, y, z);
    if (!t) return;
    Nbt *p = nbt_new(TAG_COMPOUND, "ExitPortal");
    nbt_set_int(p, TAG_INT, "X", ex);
    nbt_set_int(p, TAG_INT, "Y", ey);
    nbt_set_int(p, TAG_INT, "Z", ez);
    nbt_add(t, p);
    if (exact) nbt_set_int(t, TAG_BYTE, "ExactTeleport", 1);
}

void end_gateway_generate_exact(World *w, int x, int y, int z, int ex, int ey, int ez) {
    end_gateway_generate(w, x, y, z);
    gateway_set_exit(w, x, y, z, ex, ey, ez, 1);
}

/* WorldGenEndIsland (only used when a gateway has to make its own landing spot) */
static void end_island(World *w, JRandom *rand, int x, int y, int z) {
    float f = (float)(jr_next_int_n(rand, 3) + 4);
    int dy = 0;
    while (f > 0.5f) {
        int lo = (int)floor((double)-f), hi = (int)ceil((double)f);
        for (int i = lo; i <= hi; i++)
            for (int j = lo; j <= hi; j++) {
                if (!((float)(i * i + j * j) <= (f + 1.0f) * (f + 1.0f))) continue;
                gw_set(w, x + i, y + dy, z + j, ID_END_STONE, 0);
            }
        f = (float)((double)f - ((double)jr_next_int_n(rand, 2) + 0.5));
        --dy;
    }
}

/* Chunk.getTopFilledSegment: the y of the highest section the chunk has (getLastExtendedBlockStorage - a section
 * that has been emptied still counts, as long as it exists), 0 without any */
static int chunk_top_filled_segment(World *w, int cx, int cz) {
    Chunk *c = world_get_chunk(w, cx, cz);
    if (!c) return 0;
    for (int i = CHUNK_SECTIONS - 1; i >= 0; i--)
        if (c->sections[i]) return i << 4;
    return 0;
}

/* TileEntityEndGateway.findHighestBlock */
static int find_highest_block(World *w, int px, int py, int pz, int n, int allow_bedrock, int *ox, int *oy, int *oz) {
    int found = 0, bx = 0, by = 0, bz = 0;
    for (int i = -n; i <= n; i++)
        for (int j = -n; j <= n; j++) {
            if (i == 0 && j == 0 && !allow_bedrock) continue;
            for (int k = 255; k > (found ? by : 0); k--) {
                BState s = world_get_state(w, px + i, k, pz + j);
                /* isBlockNormalCube = material.blocksMovement() && isFullCube(), which accepts glass, ice,
                 * leaves and slime; isOpaqueCube does not. */
                if (!blk_is_block_normal_cube(s)) continue;
                if (!allow_bedrock && BS_ID(s) == ID_BEDROCK) continue;
                found = 1;
                bx = px + i; by = k; bz = pz + j;
                break;
            }
        }
    if (!found) { *ox = px; *oy = py; *oz = pz; return 0; }
    *ox = bx; *oy = by; *oz = bz;
    return 1;
}

/* TileEntityEndGateway.findSpawnpointInChunk: BlockPos.getAllInBox walks x fastest, then y, then z, and the first of
 * equally near candidates is kept */
static int find_spawnpoint_in_chunk(World *w, int cx, int cz, int *ox, int *oy, int *oz) {
    int top = chunk_top_filled_segment(w, cx, cz) + 16 - 1;
    int found = 0;
    double best = 0.0;
    for (int z = cz * 16; z <= cz * 16 + 15; z++)
        for (int y = 30; y <= top; y++)
            for (int x = cx * 16; x <= cx * 16 + 15; x++) {
                if (BS_ID(world_get_state(w, x, y, z)) != ID_END_STONE) continue;
                if (blk_is_block_normal_cube(world_get_state(w, x, y + 1, z))) continue;
                if (blk_is_block_normal_cube(world_get_state(w, x, y + 2, z))) continue;
                double dx = x + 0.5, dy = y + 0.5, dz = z + 0.5;
                double d2 = dx * dx + dy * dy + dz * dz;
                if (found && !(d2 < best)) continue;
                found = 1;
                best = d2;
                *ox = x; *oy = y; *oz = z;
            }
    return found;
}

/* TileEntityEndGateway.findExitPortal: walk out to r = 1024 along the gateway's direction from the origin, find
 * the first non-empty chunk, put the far portal on the highest block there (making an island if there is none). */
static int gateway_find_exit_portal(World *w, int x, int y, int z, int *ox, int *oy, int *oz) {
    /* Vec3d.normalize: the length is MathHelper.sqrt, a float; a zero vector stays zero (the search then stays at
     * the origin) */
    double len = (double)(float)sqrt((double)x * x + (double)z * z);
    double nx = len < 1.0E-4 ? 0.0 : (double)x / len;
    double nz = len < 1.0E-4 ? 0.0 : (double)z / len;
    double vx = nx * 1024.0, vz = nz * 1024.0;
    for (int n = 16; chunk_top_filled_segment(w, floor_i(vx / 16.0), floor_i(vz / 16.0)) > 0 && n-- > 0;) {
        vx += nx * -16.0;
        vz += nz * -16.0;
    }
    for (int n = 16; chunk_top_filled_segment(w, floor_i(vx / 16.0), floor_i(vz / 16.0)) == 0 && n-- > 0;) {
        vx += nx * 16.0;
        vz += nz * 16.0;
    }
    int cx = floor_i(vx / 16.0), cz = floor_i(vz / 16.0);
    int px, py, pz;
    if (!find_spawnpoint_in_chunk(w, cx, cz, &px, &py, &pz)) {
        px = floor_i(vx + 0.5);
        py = 75;
        pz = floor_i(vz + 0.5);
        JRandom r;
        jr_seed(&r, (int64_t)(((uint64_t)(uint32_t)pz & 0x3FFFFFFULL) | (((uint64_t)(uint32_t)px & 0x3FFFFFFULL) << 38) |   /* BlockPos.toLong */
                              (((uint64_t)(uint32_t)py & 0xFFFULL) << 26)));
        end_island(w, &r, px, py, pz);
    }
    int hx, hy, hz;
    find_highest_block(w, px, py, pz, 16, 1, &hx, &hy, &hz);
    hy += 10;
    end_gateway_generate(w, hx, hy, hz);
    gateway_set_exit(w, hx, hy, hz, x, y, z, 0);
    *ox = hx; *oy = hy; *oz = hz;
    return 1;
}

/* World.getEntitiesWithinAABB(Entity.class, box): EntitySelectors.NOT_SPECTATING */
static int any_entity(Entity *o, void *ctx) {
    (void)ctx;
    return !o->isDead && !(o->kind == ENT_PLAYER && entity_is_spectator(o));
}
void server_sync_player_position(Entity *e);   /* server_players.c: EntityPlayerMP.setPositionAndUpdate */

int *tile_gateway_cooldown(World *w, int x, int y, int z);   /* tile_tick.c: TileEntityEndGateway.teleportCooldown */
static int teleport_entity(World *w, int x, int y, int z, Entity *e, int *cooldown);

int end_gateway_teleport(World *w, int x, int y, int z, int *cooldown) {
    if (w->is_remote || (cooldown && *cooldown > 0)) return 0;
    Entity *list[4];
    int n = world_entities_in_aabb(w, NULL, aabb(x, y, z, x + 1.0, y + 1.0, z + 1.0), any_entity, NULL, list, 4);
    if (n <= 0) return 0;
    return teleport_entity(w, x, y, z, list[0], cooldown);
}

/* TileEntityEndGateway.teleportEntity(entity) called from outside the gateway's own tick: EntityEnderPearl.onImpact
 * passes the pearl's thrower (or the pearl itself when it has none). The gateway's cooldown is honoured and set. */
int end_gateway_teleport_entity(World *w, int x, int y, int z, Entity *e) {
    if (!w || !e || w->is_remote || BS_ID(world_get_state(w, x, y, z)) != ID_END_GATEWAY) return 0;
    int *cooldown = tile_gateway_cooldown(w, x, y, z);
    if (cooldown && *cooldown > 0) return 0;   /* isCoolingDown() */
    /* a copy: the teleport may make tile entities, which can move the cache entry the pointer is into */
    int cd = cooldown ? *cooldown : 0;
    int r = teleport_entity(w, x, y, z, e, cooldown ? &cd : NULL);
    if (cooldown) *tile_gateway_cooldown(w, x, y, z) = cd;
    return r;
}

static int teleport_entity(World *w, int x, int y, int z, Entity *e, int *cooldown) {
    if (cooldown) *cooldown = 100;
    Nbt *t = tile_get(w, x, y, z);
    int ex = 0, ey = 0, ez = 0, have = 0, exact = 0;
    if (t) {
        const Nbt *p = nbt_get(t, "ExitPortal");
        if (p) { have = 1; ex = (int)nbt_int(p, "X", 0); ey = (int)nbt_int(p, "Y", 0); ez = (int)nbt_int(p, "Z", 0); }
        exact = nbt_int(t, "ExactTeleport", 0) != 0;
    }
    if (!have && w->dimension == 1) {
        have = gateway_find_exit_portal(w, x, y, z, &ex, &ey, &ez);
        if (have) gateway_set_exit(w, x, y, z, ex, ey, ez, 0);
    }
    if (have) {
        int tx = ex, ty = ey, tz = ez;
        if (!exact) {
            int hx, hy, hz;
            find_highest_block(w, ex, ey, ez, 5, 0, &hx, &hy, &hz);
            tx = hx; ty = hy + 1; tz = hz;
        }
        /* Entity.setPositionAndUpdate: setLocationAndAngles with the entity's own rotation - its motion and fall
         * distance are kept. A player's is EntityPlayerMP's: an absolute SPacketPlayerPosLook, whose handler zeroes
         * the client player's motion (the fall distance stays) */
        entity_set_location_and_angles(e, (double)tx + 0.5, (double)ty + 0.5, (double)tz + 0.5, e->rotationYaw, e->rotationPitch);
        if (e->kind == ENT_PLAYER) {
            e->motionX = e->motionY = e->motionZ = 0.0;
            server_sync_player_position(e);
        }
    }
    /* triggerCooldown */
    if (cooldown) *cooldown = 40;
    world_add_block_event(w, x, y, z, block_by_id(ID_END_GATEWAY), 1, 0);
    return 1;
}
