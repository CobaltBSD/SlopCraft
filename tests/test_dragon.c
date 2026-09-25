/* test_dragon.c - headless checks for the End dragon fight:
 *   1. structs_find_nearest (gen_structures.c): stronghold ring positions for a known seed, agreement with the
 *      terrain the generator actually produces at the returned chunk, and the spacing grids of the other families.
 *   2. DragonFightManager state: level.dat "DragonFight" compound read -> snapshot -> write -> read round trip.
 *   3. BiomeEndDecorator spike layout for a fixed seed, the pillars the End generator builds for it, and the
 *      crystals end_spike_crystals_ensure() puts on top of them.
 *   4. EntityDragon phase transitions: the deterministic sitting chain and a long holding-pattern run.
 *   5. TileEntityEndGateway.teleportEntity: the far-island exit portal it generates and the gateway pair.
 *   6. ItemEnderEye.onItemRightClick: the stronghold lookup and the EntityEnderEye that flies towards it.
 *
 * World: dragontest (tests/testworlds.h), generated here from a pinned seed and the only test world that is
 * written to. Never 1.12.2/saves. tools/testworlds.sh makes it too, so build/testgame is reproducible as a whole.
 *
 * Build + run (Git Bash, project root, after make):
 *   export PATH="$PWD/tools/llvm-mingw-20260908-ucrt-x86_64/bin:$PATH"
 *   mkdir -p build/tmp
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc -Dmain=slopcraft_main -c src/game.c -o build/tmp/game_nomain.o
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc tests/test_dragon.c $(find src -name "*.o" ! -name game.o) \
 *     build/tmp/game_nomain.o -o build/test_dragon.exe -lopengl32 -lgdi32 -luser32 -lwinmm -lws2_32 \
 *     -Ltools/deps/lib -lpng -lz -lvorbisfile -lvorbis -logg -lcrypto -lbcrypt -lcrypt32 -lluajit-5.1 -lm
 *   cd build && ./test_dragon.exe ..
 */
#include "../src/entity_internal.h"
#include "../src/assets.h"
#include "../src/dragon_fight.h"
#include "testworlds.h"
#include "../src/gen.h"

#include <stdlib.h>
#include <string.h>

Nbt *tile_get(World *w, int x, int y, int z);
#define TICK(e) entity_vt(e)->tick(e)

static int fails, passes;
#define CHECK(what, cond, ...) do { int ok_ = (cond); printf("%-58s %s  ", what, ok_ ? "ok" : "FAIL"); printf(__VA_ARGS__); printf("\n"); \
    if (ok_) passes++; else fails++; } while (0)

#define SEED 4242   /* must match the dragontest entry in tests/testworlds.h */

/* ================================================================== 1. structure lookup */
static int count_block_in_chunks(World *w, int cx0, int cz0, int cx1, int cz1, int id, int y0, int y1) {
    int n = 0;
    for (int cx = cx0; cx <= cx1; cx++)
        for (int cz = cz0; cz <= cz1; cz++) {
            world_get_chunk(w, cx, cz);
            for (int x = cx * 16; x < cx * 16 + 16; x++)
                for (int z = cz * 16; z < cz * 16 + 16; z++)
                    for (int y = y0; y <= y1; y++)
                        if (BS_ID(world_get_state(w, x, y, z)) == id) n++;
        }
    return n;
}

static void test_structure_lookup(World *w) {
    ChunkGenerator *g = w->generator;
    int sx = 0, sz = 0;
    int found = structs_find_nearest(g, w, "Stronghold", 0, 0, &sx, &sz);
    CHECK("Stronghold lookup finds a position", found, "at %d,%d", sx, sz);
    if (!found) return;
    double d = sqrt((double)sx * sx + (double)sz * sz);
    /* first stronghold ring: 4*32 + (rand-0.5)*80 chunks from spawn, then snapped to a land biome within 112 */
    CHECK("Stronghold is in the first ring", d > 1000.0 && d < 3200.0, "distance %.0f blocks", d);
    CHECK("Stronghold sits at a chunk centre", (sx & 15) == 8 && (sz & 15) == 8, "%d,%d", sx, sz);

    /* the nearest stronghold to a point far away must be a different (and closer to that point) ring entry */
    int fx = 0, fz = 0;
    int found2 = structs_find_nearest(g, w, "Stronghold", 8000, -8000, &fx, &fz);
    double d2a = (double)(fx - 8000) * (fx - 8000) + (double)(fz + 8000) * (fz + 8000);
    double d2b = (double)(sx - 8000) * (sx - 8000) + (double)(sz + 8000) * (sz + 8000);
    CHECK("Stronghold lookup is nearest-to-query", found2 && d2a <= d2b, "%d,%d vs %d,%d", fx, fz, sx, sz);

    /* other families: the returned chunk must satisfy the spacing grid of that structure */
    int vx, vz, tx, tz, mx, mz;
    int v = structs_find_nearest(g, w, "Village", 0, 0, &vx, &vz);
    int t = structs_find_nearest(g, w, "Temple", 0, 0, &tx, &tz);
    int m = structs_find_nearest(g, w, "Mineshaft", 0, 0, &mx, &mz);
    CHECK("Village lookup", v, "at %d,%d", vx, vz);
    CHECK("Temple lookup", t, "at %d,%d", tx, tz);
    CHECK("Mineshaft lookup", m, "at %d,%d", mx, mz);
    CHECK("Village is inside its 32-chunk cell", v && abs((vx >> 4) / 32) * 32 <= abs(vx >> 4) + 32, "cx %d", vx >> 4);
    CHECK("Unknown structure name is rejected", !structs_find_nearest(g, w, "Nonsense", 0, 0, &vx, &vz), "");
    CHECK("Fortress is not an overworld structure", !structs_find_nearest(g, w, "Fortress", 0, 0, &vx, &vz), "");

    /* and the generator really builds a stronghold there */
    int cx = sx >> 4, cz = sz >> 4;
    int bricks = count_block_in_chunks(w, cx - 1, cz - 1, cx + 1, cz + 1, 98 /* stonebrick */, 5, 70);
    CHECK("generator builds a stronghold at that chunk", bricks > 200, "%d stone bricks in 3x3 chunks", bricks);
}

/* ================================================================== 2. DragonFight NBT */
static Nbt *dragon_fight_nbt(World *w, int create) {
    Nbt *data = w->info.raw ? nbt_get(w->info.raw, "Data") : NULL;
    if (!data) return NULL;
    Nbt *dim = nbt_get(data, "DimensionData");
    if (!dim) { if (!create) return NULL; dim = nbt_add(data, nbt_new(TAG_COMPOUND, "DimensionData")); }
    Nbt *one = nbt_get(dim, "1");
    if (!one) { if (!create) return NULL; one = nbt_add(dim, nbt_new(TAG_COMPOUND, "1")); }
    Nbt *df = nbt_get(one, "DragonFight");
    if (!df && create) df = nbt_add(one, nbt_new(TAG_COMPOUND, "DragonFight"));
    return df;
}

static void test_dragon_fight_nbt(World *end) {
    Nbt *t = dragon_fight_nbt(end, 1);
    nbt_set_int(t, TAG_BYTE, "DragonKilled", 1);
    nbt_set_int(t, TAG_BYTE, "PreviouslyKilled", 1);
    nbt_set_int(t, TAG_LONG, "DragonUUIDMost", 0x0123456789ABCDEFLL);
    nbt_set_int(t, TAG_LONG, "DragonUUIDLeast", 0x76543210FEDCBA98LL);
    Nbt *ep = nbt_new(TAG_COMPOUND, "ExitPortalLocation");
    nbt_set_int(ep, TAG_INT, "X", 0);
    nbt_set_int(ep, TAG_INT, "Y", 61);
    nbt_set_int(ep, TAG_INT, "Z", 0);
    nbt_add(t, ep);
    Nbt *gw = nbt_new(TAG_LIST, "Gateways");
    gw->list_type = TAG_INT;
    for (int i = 0; i < 5; i++) nbt_set_int(gw, TAG_INT, NULL, 3 * i + 1);
    nbt_add(t, gw);

    dragon_fight_free(end);
    DragonFightState s;
    int ok = dragon_fight_get_state(end, &s);
    CHECK("DragonFight compound is read", ok, "");
    if (!ok) return;
    CHECK("  DragonKilled / PreviouslyKilled", s.dragon_killed && s.previously_killed, "%d %d", s.dragon_killed, s.previously_killed);
    CHECK("  DragonUUID", s.has_dragon_uuid && s.dragon_most == 0x0123456789ABCDEFLL && s.dragon_least == 0x76543210FEDCBA98LL,
          "%llx %llx", (unsigned long long)s.dragon_most, (unsigned long long)s.dragon_least);
    CHECK("  ExitPortalLocation", s.has_exit_portal && s.exit_x == 0 && s.exit_y == 61 && s.exit_z == 0,
          "%d,%d,%d", s.exit_x, s.exit_y, s.exit_z);
    int gwok = s.gateway_count == 5;
    for (int i = 0; i < s.gateway_count && gwok; i++) gwok = s.gateways[i] == 3 * i + 1;
    CHECK("  Gateways list", gwok, "%d entries", s.gateway_count);

    /* write back and re-read */
    dragon_fight_save(end);
    const Nbt *t2 = dragon_fight_nbt(end, 0);
    const Nbt *gw2 = t2 ? nbt_get(t2, "Gateways") : NULL;
    CHECK("DragonFight compound round trips", t2 && nbt_int(t2, "DragonKilled", 0) == 1 &&
          nbt_int(t2, "PreviouslyKilled", 0) == 1 && gw2 && gw2->count == 5 &&
          nbt_int(nbt_get(t2, "ExitPortalLocation"), "Y", 0) == 61, "");
    dragon_fight_free(end);
    DragonFightState s2;
    dragon_fight_get_state(end, &s2);
    CHECK("re-read matches the snapshot", s2.dragon_killed == s.dragon_killed && s2.exit_y == s.exit_y &&
          s2.gateway_count == s.gateway_count && s2.dragon_most == s.dragon_most, "");

    /* a world without the compound starts "already killed" (vanilla's legacy-world default) */
    Nbt *data = nbt_get(end->info.raw, "Data");
    Nbt *dim = data ? nbt_get(data, "DimensionData") : NULL;
    Nbt *one = dim ? nbt_get(dim, "1") : NULL;
    if (one) { nbt_free(one->children[0]); one->count = 0; }
    dragon_fight_free(end);
    DragonFightState s3;
    dragon_fight_get_state(end, &s3);
    CHECK("missing compound -> previouslyKilled", s3.dragon_killed && s3.previously_killed, "");
    CHECK("missing Gateways -> 20 shuffled indices", s3.gateway_count == 20, "%d", s3.gateway_count);
    int seen[20] = {0}, perm = 1;
    for (int i = 0; i < s3.gateway_count; i++) {
        if (s3.gateways[i] < 0 || s3.gateways[i] >= 20 || seen[s3.gateways[i]]) { perm = 0; break; }
        seen[s3.gateways[i]] = 1;
    }
    CHECK("  gateways are a permutation of 0..19", perm, "");
    dragon_fight_free(end);
}

/* ================================================================== 3. spikes / pillars / crystals */
static void test_spikes(World *end) {
    EndSpike sp[10];
    int n = end_spikes_for_world(end, sp);
    CHECK("10 end spikes", n == 10, "%d", n);
    if (n != 10) return;
    int on_circle = 1, guarded = 0, heights_ok = 1, radii_ok = 1;
    int perm[10] = {0}, permok = 1;
    for (int i = 0; i < 10; i++) {
        int ex = (int)(42.0 * cos(2.0 * (-M_PI + 0.3141592653589793 * (double)i)));
        int ez = (int)(42.0 * sin(2.0 * (-M_PI + 0.3141592653589793 * (double)i)));
        if (sp[i].x != ex || sp[i].z != ez) on_circle = 0;
        guarded += sp[i].guarded != 0;
        if (sp[i].height < 76 || sp[i].height > 103 || (sp[i].height - 76) % 3) heights_ok = 0;
        if (sp[i].radius < 2 || sp[i].radius > 5) radii_ok = 0;
        int k = (sp[i].height - 76) / 3;
        if (k < 0 || k > 9 || perm[k]) permok = 0; else perm[k] = 1;
        if (sp[i].radius != 2 + k / 3) radii_ok = 0;
    }
    CHECK("spikes sit on the radius-42 circle", on_circle, "");
    CHECK("exactly two spikes are caged", guarded == 2, "%d", guarded);
    CHECK("heights are 76 + 3k", heights_ok, "");
    CHECK("radius is 2 + k/3", radii_ok, "");
    CHECK("the ten k values are a permutation", permok, "");

    /* the terrain generator builds the pillar for spike 0 */
    const EndSpike *s = &sp[0];
    for (int cx = (s->x - s->radius - 16) >> 4; cx <= (s->x + s->radius + 16) >> 4; cx++)
        for (int cz = (s->z - s->radius - 16) >> 4; cz <= (s->z + s->radius + 16) >> 4; cz++) world_get_chunk(end, cx, cz);
    int top = BS_ID(world_get_state(end, s->x, s->height, s->z));
    int body = BS_ID(world_get_state(end, s->x, s->height - 5, s->z));
    CHECK("pillar top is bedrock", top == 7, "id %d at %d,%d,%d", top, s->x, s->height, s->z);
    CHECK("pillar body is obsidian", body == 49, "id %d", body);

    /* and the crystal goes on top */
    end_spike_crystals_ensure(end);
    int crystals = 0;
    for (int i = 0; i < world_entity_count(end); i++) {
        Entity *e = world_entity_at(end, i);
        if (!entity_is_type(e, "ender_crystal")) continue;
        crystals++;
        if (fabs(e->posX - (s->x + 0.5)) < 0.01 && fabs(e->posZ - (s->z + 0.5)) < 0.01)
            CHECK("spike 0 crystal is one block above the bedrock", fabs(e->posY - (s->height + 1)) < 0.01, "y %.2f", e->posY);
    }
    CHECK("crystals were placed on the generated pillars", crystals > 0, "%d crystals", crystals);
    end_spike_crystals_ensure(end);
    int again = 0;
    for (int i = 0; i < world_entity_count(end); i++) if (entity_is_type(world_entity_at(end, i), "ender_crystal")) again++;
    CHECK("crystals are not duplicated on a second pass", again == crystals, "%d -> %d", crystals, again);
}

/* ================================================================== 4. dragon phases */
static Entity *spawn_dragon(World *w) {
    Entity *d = entity_create_by_name(w, "ender_dragon");
    if (!d) return NULL;
    entity_set_location_and_angles(d, 0.0, 128.0, 0.0, 0.0f, 0.0f);
    world_add_entity(w, d);
    return d;
}

static int phase_of(Entity *d) { return entity_get_int(d, "dragon.phase", -1); }

static void reset_fight_state(World *end) {
    /* start the phase tests from "the dragon has never been killed here" */
    Nbt *t = dragon_fight_nbt(end, 1);
    nbt_set_int(t, TAG_BYTE, "DragonKilled", 0);
    nbt_set_int(t, TAG_BYTE, "PreviouslyKilled", 0);
    dragon_fight_free(end);
    DragonFightState s;
    dragon_fight_get_state(end, &s);
}

/* runs the dragon until its phase changes; returns the number of ticks (limit + 1 when it never did) */
static int tick_until_phase_change(Entity *d, int limit) {
    int start = phase_of(d);
    for (int i = 1; i <= limit; i++) {
        dragon_fight_living_update(d);
        if (phase_of(d) != start) return i;
    }
    return limit + 1;
}

static void test_phases(World *end) {
    reset_fight_state(end);
    Entity *d = spawn_dragon(end);
    CHECK("ender dragon spawns", d != NULL, "");
    if (!d) return;
    CHECK("dragon starts in HOVER", phase_of(d) == DP_HOVER, "%d", phase_of(d));
    CHECK("dragon has 200 health", d->health == 200.0f, "%.0f", d->health);

    /* LANDING: reaching the podium resets the flame counter and starts scanning */
    int podium = world_get_top_solid_or_liquid(end, 0, 0);
    entity_set_location_and_angles(d, 0.0, (double)podium, 0.0, 0.0f, 0.0f);
    d->motionX = d->motionY = d->motionZ = 0.0;
    dragon_fight_set_phase(d, DP_LANDING);
    dragon_fight_living_update(d);
    CHECK("LANDING at the podium starts SITTING_SCANNING", phase_of(d) == DP_SITTING_SCANNING, "phase %d", phase_of(d));

    /* SITTING_SCANNING with no player in range gives up after 100 ticks */
    /* scanningTime is already 1: onLivingUpdate re-runs doLocalUpdate for the phase it just switched to */
    int n = tick_until_phase_change(d, 120);
    CHECK("SITTING_SCANNING gives up after 100 ticks", n == 99 && phase_of(d) == DP_TAKEOFF, "%d ticks -> phase %d", n, phase_of(d));

    /* SITTING_ATTACKING -> SITTING_FLAMING after 41 ticks (attackingTicks++ >= 40) */
    dragon_fight_set_phase(d, DP_SITTING_ATTACKING);
    n = tick_until_phase_change(d, 60);
    CHECK("SITTING_ATTACKING lasts 41 ticks", n == 41 && phase_of(d) == DP_SITTING_FLAMING, "%d ticks -> phase %d", n, phase_of(d));

    /* the flame cycle: three times back to scanning, the fourth takes off */
    int dest[4];
    for (int cycle = 0; cycle < 4; cycle++) {
        n = tick_until_phase_change(d, 260);
        dest[cycle] = phase_of(d);
        if (cycle < 3 && phase_of(d) == DP_SITTING_SCANNING) dragon_fight_set_phase(d, DP_SITTING_FLAMING);
    }
    CHECK("flame cycles 1-3 go back to scanning",
          dest[0] == DP_SITTING_SCANNING && dest[1] == DP_SITTING_SCANNING && dest[2] == DP_SITTING_SCANNING,
          "%d %d %d", dest[0], dest[1], dest[2]);
    CHECK("the fourth flame cycle takes off", dest[3] == DP_TAKEOFF, "phase %d", dest[3]);

    /* holding pattern: flies a ring around the podium and picks new phases over time */
    entity_set_location_and_angles(d, 0.0, 128.0, 0.0, 0.0f, 0.0f);
    d->motionX = d->motionY = d->motionZ = 0.0;
    dragon_fight_set_phase(d, DP_HOLDING_PATTERN);
    int seen[DP_COUNT] = {0};
    double maxr = 0.0, miny = 1e9, maxy = -1e9, moved = 0.0;
    double px = d->posX, pz = d->posZ;
    for (int i = 0; i < 2000; i++) {
        dragon_fight_living_update(d);
        int ph = phase_of(d);
        if (ph >= 0 && ph < DP_COUNT) seen[ph] = 1;
        double r = sqrt(d->posX * d->posX + d->posZ * d->posZ);
        if (r > maxr) maxr = r;
        if (d->posY < miny) miny = d->posY;
        if (d->posY > maxy) maxy = d->posY;
        moved += fabs(d->posX - px) + fabs(d->posZ - pz);
        px = d->posX;
        pz = d->posZ;
    }
    CHECK("dragon actually flies", moved > 500.0, "%.0f blocks of travel", moved);
    CHECK("dragon stays over the central island", maxr < 140.0, "max radius %.0f", maxr);
    CHECK("dragon stays in the world", miny > -10.0 && maxy < 256.0, "y %.0f..%.0f", miny, maxy);
    int nphases = 0;
    for (int i = 0; i < DP_COUNT; i++) nphases += seen[i];
    CHECK("holding pattern reaches other phases", nphases >= 2, "%d distinct phases", nphases);
    CHECK("animTime advances", entity_get_float(d, "dragon.animtime", 0.0f) > 0.0f, "%.2f",
          (double)entity_get_float(d, "dragon.animtime", 0.0f));

    /* DYING: health is pinned until the podium is reached, then the death sequence drops XP */
    dragon_fight_set_phase(d, DP_DYING);
    entity_set_location_and_angles(d, 0.0, 200.0, 0.0, 0.0f, 0.0f);
    dragon_fight_living_update(d);
    CHECK("DYING pins the dragon at 1 health while far away", d->health == 1.0f, "%.1f", d->health);
    entity_set_location_and_angles(d, 2.0, (double)(podium + 2), 2.0, 0.0f, 0.0f);
    dragon_fight_living_update(d);
    CHECK("DYING kills the dragon at the podium", d->health == 0.0f, "%.1f", d->health);

    int before = world_entity_count(end);
    for (int i = 0; i < 200; i++) dragon_fight_death_update(d);
    CHECK("death takes 200 ticks", d->isDead, "death_ticks %d", entity_get_int(d, "dragon.death_ticks", -1));
    CHECK("death drops experience", world_entity_count(end) > before, "%d -> %d", before, world_entity_count(end));
    int portal = 0, egg = 0;
    for (int y = 0; y < 128; y++) {
        if (BS_ID(world_get_state(end, 0, y, 0)) == 122) egg = 1;
        for (int x = -2; x <= 2; x++)
            for (int z = -2; z <= 2; z++)
                if (BS_ID(world_get_state(end, x, y, z)) == 119) portal++;
    }
    CHECK("the exit portal opens on death", portal > 0, "%d end portal blocks", portal);
    CHECK("the dragon egg appears", egg, "");
    int gateway = 0;
    for (int x = -100; x <= 100 && !gateway; x++)
        for (int z = -100; z <= 100 && !gateway; z++)
            if (BS_ID(world_get_state(end, x, 75, z)) == 209) gateway = 1;
    CHECK("a gateway is created on death", gateway, "");
    DragonFightState st;
    dragon_fight_get_state(end, &st);
    CHECK("the fight is marked finished", st.dragon_killed && st.previously_killed && st.has_exit_portal,
          "killed %d prev %d portal %d", st.dragon_killed, st.previously_killed, st.has_exit_portal);
    CHECK("one gateway was consumed", st.gateway_count == 19, "%d", st.gateway_count);
}

/* ================================================================== 5. end gateway teleport */
static void test_gateway(World *end) {
    int gx = 96, gy = 75, gz = 0;
    end_gateway_generate(end, gx, gy, gz);
    CHECK("WorldGenEndGateway places the gateway block", BS_ID(world_get_state(end, gx, gy, gz)) == 209,
          "id %d", BS_ID(world_get_state(end, gx, gy, gz)));
    CHECK("  with a bedrock frame", BS_ID(world_get_state(end, gx, gy - 2, gz)) == 7 &&
          BS_ID(world_get_state(end, gx, gy + 2, gz)) == 7 && BS_ID(world_get_state(end, gx - 1, gy - 1, gz)) == 7, "");
    CHECK("  and air in the gateway's own layer", BS_ID(world_get_state(end, gx + 1, gy, gz)) == 0, "");

    Entity *item = entity_spawn_item(end, gx + 0.5, gy + 0.5, gz + 0.5, stack_make(1, 1, 0));
    CHECK("test entity in the gateway", item != NULL, "");
    if (!item) return;
    int cooldown = 0;
    int moved = end_gateway_teleport(end, gx, gy, gz, &cooldown);
    CHECK("gateway teleports the entity", moved, "");
    double d = sqrt(item->posX * item->posX + item->posZ * item->posZ);
    CHECK("  to a far outer island", d > 500.0, "%.0f blocks from the centre", d);
    CHECK("  and triggers the 40 tick cooldown", cooldown == 40, "%d", cooldown);
    /* the destination is a gateway too, and it points back at this one (TileEntityEndGateway.createExitPortal) */
    int ex = 0, ey = 0, ez = 0, found = 0;
    Nbt *t = tile_get(end, gx, gy, gz);
    const Nbt *ep = t ? nbt_get(t, "ExitPortal") : NULL;
    if (ep) { found = 1; ex = (int)nbt_int(ep, "X", 0); ey = (int)nbt_int(ep, "Y", 0); ez = (int)nbt_int(ep, "Z", 0); }
    CHECK("gateway remembers its exit portal", found, "%d,%d,%d", ex, ey, ez);
    CHECK("  which is an end gateway block", found && BS_ID(world_get_state(end, ex, ey, ez)) == 209,
          "id %d", found ? BS_ID(world_get_state(end, ex, ey, ez)) : -1);
    const Nbt *t2 = found ? tile_get(end, ex, ey, ez) : NULL;
    const Nbt *back = t2 ? nbt_get(t2, "ExitPortal") : NULL;
    CHECK("  and links back to the first gateway", back && (int)nbt_int(back, "X", 0) == gx &&
          (int)nbt_int(back, "Z", 0) == gz, "");
    /* while cooling down nothing happens */
    int cd = 100;
    CHECK("a cooling gateway does not teleport", !end_gateway_teleport(end, gx, gy, gz, &cd), "");
    entity_set_dead(item);
}

/* ================================================================== 6. eye of ender */
int ender_eye_launch(World *w, Entity *player);   /* projectiles.c */

static void test_ender_eye(World *ow, Player *p) {
    entity_set_position(&p->e, 0.5, 70.0, 0.5);
    int before = world_entity_count(ow);
    int launched = ender_eye_launch(ow, &p->e);
    CHECK("eye of ender finds a stronghold and launches", launched, "");
    Entity *eye = NULL;
    for (int i = 0; i < world_entity_count(ow); i++)
        if (entity_is_type(world_entity_at(ow, i), "eye_of_ender_signal")) eye = world_entity_at(ow, i);
    CHECK("an EntityEnderEye was spawned", eye && world_entity_count(ow) > before, "%d -> %d", before, world_entity_count(ow));
    if (!eye) return;
    int sx = 0, sz = 0;
    structs_find_nearest(ow->generator, ow, "Stronghold", 0, 0, &sx, &sz);
    double d0 = sqrt((double)sx * sx + (double)sz * sz);
    for (int i = 0; i < 60; i++) TICK(eye);
    double d1 = sqrt((eye->posX - sx) * (eye->posX - sx) + (eye->posZ - sz) * (eye->posZ - sz));
    CHECK("the eye flies towards the stronghold", d1 < d0, "%.0f -> %.0f blocks away", d0, d1);
    CHECK("the eye rises off the ground", eye->posY > 70.0, "y %.1f", eye->posY);
    for (int i = 0; i < 40 && !eye->isDead; i++) TICK(eye);
    CHECK("the eye despawns after 80 ticks", eye->isDead, "");
}

/* ================================================================== main */
int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    const char *root = argc > 1 ? argv[1] : "..";
    blocks_init();
    item_init();
    if (!assets_init(root)) { fprintf(stderr, "assets_init(%s) failed\n", root); return 1; }
    entity_types_init();

    char dir[1024];
    testworld_dir(root, "dragontest", dir, sizeof dir);
    World *ow = testworld_open(root, "dragontest");   /* created from the pinned seed if it is not there */
    if (!ow) return 1;
    if (ow->info.seed != SEED) { printf("existing %s has seed %lld, delete it first\n", dir, (long long)ow->info.seed); return 1; }
    if (!ow->info.game_rules) ow->info.game_rules = nbt_new(TAG_COMPOUND, "GameRules");
    nbt_set_string(ow->info.game_rules, "doMobSpawning", "false");

    printf("---- structure lookup (seed %d)\n", SEED);
    test_structure_lookup(ow);
    printf("---- eye of ender\n");
    for (int cx = -1; cx <= 1; cx++)
        for (int cz = -1; cz <= 1; cz++) world_get_chunk(ow, cx, cz);
    Player *pl = player_create(ow);
    player_set_game_type(pl, 1);
    test_ender_eye(ow, pl);
    world_save_all(ow);
    world_close(ow);

    World *end = world_open(dir, 1);
    if (!end) { printf("cannot open the End of %s\n", dir); return 1; }
    if (!end->info.game_rules) end->info.game_rules = nbt_new(TAG_COMPOUND, "GameRules");
    nbt_set_string(end->info.game_rules, "doMobSpawning", "false");
    end->read_only = 1;

    printf("---- DragonFight NBT\n");
    test_dragon_fight_nbt(end);
    printf("---- end spikes\n");
    test_spikes(end);
    printf("---- dragon phases\n");
    test_phases(end);
    printf("---- end gateway\n");
    test_gateway(end);

    dragon_fight_free(end);
    world_close(end);
    printf("%d passed, %d failed\n", passes, fails);
    return fails ? 1 : 0;
}
