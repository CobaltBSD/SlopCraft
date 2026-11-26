/* dimension.c - portal travel: Entity.setPortal (lastPortalPos, lastPortalVec, teleportDirection), EntityPlayerSP's
 * time-in-portal warp, and net.minecraft.world.Teleporter (placeInPortal / placeInExistingPortal / makePortal /
 * removeStalePortalLocations).
 *
 * The travel itself is the server's: sv_change_dimension (server_players.c, PlayerList.transferEntityToWorld) moves
 * an EntityPlayerMP between two WorldServers that are both open, with the portal counter beside it, and places it
 * through dimension_place_in_portal here. The per-player counter lives on the Player (player.h) and the record of
 * the portal an entity went into on the Entity, rather than in statics: a remote player standing in a portal must
 * not write over the host's. Each WorldServer has its own Teleporter (World.teleporter: the Random and the
 * destination cache), as vanilla's WorldServer.worldTeleporter.
 *
 * The client - every single player session runs over the loopback to the integrated server too - keeps only the
 * screen warp (dimension_tick): the counter and the travel belong to Entity.onEntityUpdate, which vanilla guards
 * with "!world.isRemote", and the client waits for SPacketRespawn instead.
 *
 * Entity.changeDimension for mobs and items is the server's (server_players.c, sv_entity_change_dimension): the
 * Nether and the End are open on the server from the start, and an entity that walks into a portal is copied into
 * the other WorldServer, with dimension_place_in_existing_portal below putting it into a portal that is already
 * there. */
#include "game.h"
#include "blocks_internal.h"
#include "entity_internal.h"
#include "server_internal.h"   /* dimension_place_in_portal / _existing_portal: the server's Teleporter */
#include <stdlib.h>
#include <string.h>

/* PortalState (player.h) now lives on the Player, because the integrated server has one EntityPlayerMP per
 * connected player and each needs its own counter: a remote player walking into a portal must not write over the
 * host's. ps_of returns the state of the player an Entity belongs to. */
static PortalState *ps_of(Entity *e) { return e && e->kind == ENT_PLAYER && e->player ? &e->player->portal : NULL; }

static double pct(double v, double a, double b) { return (v - a) / (b - a); }   /* MathHelper.pct */
static int facing_positive(Facing f) { return FACE_DX[f] + FACE_DY[f] + FACE_DZ[f] > 0; }   /* getAxisDirection */
static int facing_on_x(Facing f) { return f == FACE_EAST || f == FACE_WEST; }

/* ------------------------------------------------------------------ Entity.setPortal */
/* The cooldown (timeUntilPortal > 0 only restarts it), then - on the server, and only for a portal block other than
 * the last one - the record of where in the portal the entity is: lastPortalVec's x is how far across the portal it
 * stands, measured from the side forwards.rotateY() starts at, and y how far down from the top (both 0..1), and
 * teleportDirection the pattern's forwards (BlockPortal.createPatternHelper). Then inPortal. */
void dimension_entity_in_portal(Entity *e, int x, int y, int z) {
    PortalState *ps = ps_of(e);
    int *until = ps ? &ps->time_until_portal : &e->portal_cooldown;
    if (*until > 0) { *until = entity_portal_cooldown(e); return; }
    World *w = e->world;
    if (w && !w->is_remote &&
        (!e->have_last_portal || e->last_portal_x != x || e->last_portal_y != y || e->last_portal_z != z)) {
        e->last_portal_x = x; e->last_portal_y = y; e->last_portal_z = z; e->have_last_portal = 1;
        PortalPattern pp;
        block_portal_pattern(w, x, y, z, &pp);
        int along_z = facing_on_x(pp.forwards);          /* forwards on X: the portal runs along Z */
        double d0 = along_z ? pp.top_left_z : pp.top_left_x;
        double d1 = along_z ? e->posZ : e->posX;
        d1 = fabs(pct(d1 - (double)(facing_positive(facing_rotate_y(pp.forwards)) ? 0 : 1), d0, d0 - (double)pp.width));
        double d2 = pct(e->posY - 1.0, (double)pp.top_left_y, (double)(pp.top_left_y - pp.height));
        e->portal_vec_x = d1;
        e->portal_vec_y = d2;
        e->teleport_direction = pp.forwards;
    }
    if (ps) ps->in_portal = 1;
    else e->in_portal = 1;
}

/* ------------------------------------------------------------------ Teleporter */
/* Teleporter.PortalPosition in destinationCoordinateCache: the portal found for an entity arriving at one block
 * column, and the last world time it was used */
struct TeleporterPortalPos { int64_t key; int x, y, z; int64_t last_update_time; };

/* World.getActualHeight: WorldProvider's "nether ? 128 : 256" */
static int actual_height(const World *w) { return w->dimension == -1 ? 128 : 256; }

/* World.getTotalWorldTime: the Nether's and the End's are the overworld's (DerivedWorldInfo), read live - an
 * overworld entity travelling during the overworld's tick sees the clock that tick already moved */
static int64_t teleporter_time(const World *w) { return (w->derived_from ? w->derived_from : w)->info.total_time; }

/* Teleporter.random: new Random(world.getSeed()) in the constructor, drawn from by makePortal alone */
static JRandom *teleporter_random(World *w) {
    if (!w->teleporter.seeded) { jr_seed(&w->teleporter.rand, w->info.seed); w->teleporter.seeded = 1; }
    return &w->teleporter.rand;
}

static struct TeleporterPortalPos *teleporter_cached(World *w, int64_t key) {
    for (int i = 0; i < w->teleporter.cache_count; i++)
        if (w->teleporter.cache[i].key == key) return &w->teleporter.cache[i];
    return NULL;
}

static void teleporter_cache_put(World *w, int64_t key, int x, int y, int z, int64_t time) {
    struct TeleporterPortalPos *p = teleporter_cached(w, key);
    if (!p) {
        if (w->teleporter.cache_count == w->teleporter.cache_cap) {
            w->teleporter.cache_cap = w->teleporter.cache_cap ? w->teleporter.cache_cap * 2 : 8;
            w->teleporter.cache = xrealloc(w->teleporter.cache, sizeof *w->teleporter.cache * (size_t)w->teleporter.cache_cap);
        }
        p = &w->teleporter.cache[w->teleporter.cache_count++];
        p->key = key;
    }
    p->x = x; p->y = y; p->z = z;
    p->last_update_time = time;
}

/* Teleporter.removeStalePortalLocations, which WorldServer.tick calls every tick with getTotalWorldTime(): on every
 * hundredth tick the cache entries not used for 300 ticks go */
void dimension_remove_stale_portals(World *w, int64_t world_time) {
    if (!w || world_time % 100 != 0) return;
    int64_t oldest = world_time - 300;
    int n = 0;
    for (int i = 0; i < w->teleporter.cache_count; i++)
        if (!(w->teleporter.cache[i].last_update_time < oldest)) w->teleporter.cache[n++] = w->teleporter.cache[i];
    w->teleporter.cache_count = n;
}

/* the cached portal for an arrival at block column (x, z), or 0 (tests) */
int dimension_portal_cached(World *w, int x, int z, int *px, int *py, int *pz) {
    const struct TeleporterPortalPos *p = teleporter_cached(w, (int64_t)(((uint64_t)(uint32_t)z << 32) | (uint32_t)x));
    if (!p) return 0;
    *px = p->x; *py = p->y; *pz = p->z;
    return 1;
}

static int chunk_portal_at(const Chunk *c, int lx, int y, int lz) {
    if (y < 0 || y >= WORLD_HEIGHT) return 0;
    const ChunkSection *s = c->sections[y >> 4];
    return s && (s->blocks[((y & 15) << 8) | (lz << 4) | lx] >> 4) == ID_PORTAL;
}

/* the sections of c up to top that hold a nether portal block, a bit each: the search skips the others */
static unsigned portal_sections(const Chunk *c, int top) {
    unsigned mask = 0;
    for (int i = 0; i <= top >> 4; i++) {
        const ChunkSection *s = c->sections[i];
        if (!s) continue;
        for (int k = 0; k < 4096; k++)
            if ((s->blocks[k] >> 4) == ID_PORTAL) { mask |= 1u << i; break; }
    }
    return mask;
}

/* placeInExistingPortal's search: every column within 128 blocks (x outside, z inside, as vanilla's loops), each
 * from getActualHeight() - 1 down; a portal block found is followed down to the bottom of its column, which is the
 * candidate, and the search goes on below it. The first nearest (distanceSq to the entity's block, strictly less to
 * replace) wins. Vanilla's world.getBlockState loads or generates every chunk the square touches (provideChunk),
 * strip by strip of chunk columns in that order, and so does this - the terrain workers told the chunks ahead - but
 * the columns are then read out of the chunks directly, skipping the sections with no portal block. -1 for none. */
static double teleporter_search(World *w, int ex, int ey, int ez, int *bx, int *by, int *bz) {
    enum { R = 128, STRIP = ((2 * R) >> 4) + 2 };
    int top = actual_height(w) - 1;
    int cx0 = (ex - R) >> 4, cx1 = (ex + R) >> 4, cz0 = (ez - R) >> 4, cz1 = (ez + R) >> 4;
    int ncz = cz1 - cz0 + 1, n = (cx1 - cx0 + 1) * ncz, ahead = 0;
    Chunk *strip[STRIP];
    unsigned mask[STRIP];
    double best = -1.0;
    for (int cx = cx0; cx <= cx1; cx++) {
        unsigned any = 0;
        for (int k = 0; k < ncz; k++) {
            int idx = (cx - cx0) * ncz + k;
            for (; w->generator && ahead < n && ahead < idx + 40; ahead++)
                world_prefetch_chunk(w, cx0 + ahead / ncz, cz0 + ahead % ncz);
            /* a world with nothing to generate from (no generator) has only what is loaded */
            strip[k] = w->generator ? world_get_chunk(w, cx, cz0 + k) : world_get_chunk_if_loaded(w, cx, cz0 + k);
        }
        for (int k = 0; k < ncz; k++) any |= mask[k] = strip[k] ? portal_sections(strip[k], top) : 0;
        if (!any) continue;
        int xa = ex - R > cx * 16 ? ex - R : cx * 16, xb = ex + R < cx * 16 + 15 ? ex + R : cx * 16 + 15;
        for (int x = xa; x <= xb; x++)
            for (int z = ez - R; z <= ez + R; z++) {
                int k = (z >> 4) - cz0;
                if (!mask[k]) { z |= 15; continue; }          /* on to the next chunk's first column */
                const Chunk *c = strip[k];
                int lx = x & 15, lz = z & 15;
                for (int y = top; y >= 0; y--) {
                    if (!((mask[k] >> (y >> 4)) & 1)) { y &= ~15; continue; }
                    if (!chunk_portal_at(c, lx, y, lz)) continue;
                    while (chunk_portal_at(c, lx, y - 1, lz)) y--;
                    double dx = (double)x - ex, dy = (double)y - ey, dz = (double)z - ez;
                    double d = dx * dx + dy * dy + dz * dz;
                    if (best < 0.0 || d < best) { best = d; *bx = x; *by = y; *bz = z; }
                }
            }
    }
    return best;
}

/* Teleporter.placeInExistingPortal. The destination cache is keyed by ChunkPos.asLong of the entity's BLOCK x and z
 * (vanilla's own quirk: one entry per arrival column, not per chunk); a hit is used as it is - even when the portal
 * has gone since - and has its lastUpdateTime refreshed, a fresh find is put in. The entity is then lined up in the
 * portal's pattern: across it mirrored (1 - lastPortalVec.x), down from its top by lastPortalVec.y, its motion
 * turned by the angle between the portal it went in by (teleportDirection) and this one's forwards, and its yaw
 * likewise; a player is moved with NetHandlerPlayServer.setPlayerLocation (its client is sent the position), anything
 * else with setLocationAndAngles. Pitch is kept. */
static int teleporter_place_in_existing(World *w, Entity *e, float yaw) {
    int ex = floor_i(e->posX), ey = floor_i(e->posY), ez = floor_i(e->posZ);
    int64_t key = (int64_t)(((uint64_t)(uint32_t)ez << 32) | (uint32_t)ex);
    double best = -1.0;
    int bx = 0, by = 0, bz = 0;
    struct TeleporterPortalPos *hit = teleporter_cached(w, key);
    if (hit) {
        best = 0.0;
        bx = hit->x; by = hit->y; bz = hit->z;
        hit->last_update_time = teleporter_time(w);
    } else {
        best = teleporter_search(w, ex, ey, ez, &bx, &by, &bz);
        if (best >= 0.0) teleporter_cache_put(w, key, bx, by, bz, teleporter_time(w));
    }
    if (best < 0.0) return 0;
    PortalPattern pp;
    block_portal_pattern(w, bx, by, bz, &pp);
    Facing fwd = pp.forwards, rot = facing_rotate_y(fwd);
    /* an entity that never went into a portal has no record (vanilla's nulls would throw): it comes out as if it had
     * gone in straight towards this portal, in the middle and at the bottom */
    double vx = e->have_last_portal ? e->portal_vec_x : 0.5, vy = e->have_last_portal ? e->portal_vec_y : 1.0;
    Facing dir = e->have_last_portal ? (Facing)e->teleport_direction : FACE_OPPOSITE[fwd];
    double px = (double)bx + 0.5, pz = (double)bz + 0.5;
    double d2 = facing_on_x(fwd) ? (double)pp.top_left_z : (double)pp.top_left_x;
    double py = (double)(pp.top_left_y + 1) - vy * (double)pp.height;
    if (!facing_positive(rot)) d2++;
    double across = d2 + (1.0 - vx) * (double)pp.width * (double)(facing_positive(rot) ? 1 : -1);
    if (facing_on_x(fwd)) pz = across;
    else px = across;
    float f = 0.0f, f1 = 0.0f, f2 = 0.0f, f3 = 0.0f;
    Facing back = FACE_OPPOSITE[fwd];
    if (back == dir) { f = 1.0f; f1 = 1.0f; }
    else if (back == FACE_OPPOSITE[dir]) { f = -1.0f; f1 = -1.0f; }
    else if (back == facing_rotate_y(dir)) { f2 = 1.0f; f3 = -1.0f; }
    else { f2 = -1.0f; f3 = 1.0f; }
    double mx = e->motionX, mz = e->motionZ;
    e->motionX = mx * (double)f + mz * (double)f3;
    e->motionZ = mx * (double)f2 + mz * (double)f1;
    e->rotationYaw = yaw - (float)(facing_horizontal_index(FACE_OPPOSITE[dir]) * 90) + (float)(facing_horizontal_index(fwd) * 90);
    ServerPlayer *sp = e->kind == ENT_PLAYER ? sv_player_of(e) : NULL;
    if (sp && sp->c && sp->p) sv_set_player_location(sp, px, py, pz, e->rotationYaw, e->rotationPitch, 0);
    else entity_set_location_and_angles(e, px, py, pz, e->rotationYaw, e->rotationPitch);
    return 1;
}

/* Teleporter.makePortal: the place nearest the entity (within 16 blocks across, any height) where a 3-deep, 4-wide
 * floor of something solid has 4 x 4 of air above it, in one of four directions starting at random.nextInt(4); if
 * there is none, a 1-deep one in one of two; if not even that, at the entity's own column with its y kept between 70
 * and getActualHeight() - 10, on an obsidian platform with air cleared above it. A direction that does not fit ends
 * that y (vanilla's "continue label"), the rest of the directions there untried. The frame and the portal are set
 * four times over without neighbour updates (flag 2), each time followed by notifyNeighborsOfStateChange around all
 * twenty blocks. */
static void teleporter_make(World *w, Entity *e) {
    int ex = floor_i(e->posX), ey = floor_i(e->posY), ez = floor_i(e->posZ);
    int best_x = ex, best_y = ey, best_z = ez, best_dir = 0;
    double best = -1.0;
    int start = jr_next_int_n(teleporter_random(w), 4);
    int height = actual_height(w);
    for (int pass = 0; pass < 2 && best < 0.0; pass++) {
        int dirs = pass == 0 ? 4 : 2, depth = pass == 0 ? 3 : 1;
        for (int x = ex - 16; x <= ex + 16; x++) {
            double dx = (double)x + 0.5 - e->posX;
            for (int z = ez - 16; z <= ez + 16; z++) {
                double dz = (double)z + 0.5 - e->posZ;
                for (int y = height - 1; y >= 0; y--) {
                    if (!world_is_air(w, x, y, z)) continue;
                    while (y > 0 && world_is_air(w, x, y - 1, z)) y--;
                    for (int dir = start; dir < start + dirs; dir++) {
                        int ox = dir % 2, oz = 1 - ox;
                        if (pass == 0 && dir % 4 >= 2) { ox = -ox; oz = -oz; }
                        int ok = 1;
                        for (int a = 0; a < depth && ok; a++)
                            for (int b = 0; b < 4 && ok; b++)
                                for (int c = -1; c < 4 && ok; c++) {
                                    int px = x + (b - 1) * ox + a * oz, py = y + c, pz = z + (b - 1) * oz - a * ox;
                                    if (c < 0 ? !blk_material(world_get_state(w, px, py, pz))->solid : !world_is_air(w, px, py, pz)) ok = 0;
                                }
                        if (!ok) break;                  /* continue label: on to the next y */
                        double dy = (double)y + 0.5 - e->posY;
                        double d = dx * dx + dy * dy + dz * dz;
                        if (best < 0.0 || d < best) { best = d; best_x = x; best_y = y; best_z = z; best_dir = pass == 0 ? dir % 4 : dir % 2; }
                    }
                }
            }
        }
    }
    int ox = best_dir % 2, oz = 1 - ox;
    if (best_dir % 4 >= 2) { ox = -ox; oz = -oz; }
    BState obsidian = block_by_id(ID_OBSIDIAN)->default_state;
    if (best < 0.0) {
        best_y = clampi(best_y, 70, height - 10);
        for (int a = -1; a <= 1; a++)
            for (int b = 1; b < 3; b++)
                for (int c = -1; c < 3; c++)
                    world_set_state(w, best_x + (b - 1) * ox + a * oz, best_y + c, best_z + (b - 1) * oz - a * ox, c < 0 ? obsidian : BS_AIR, SET_DEFAULT);
    }
    BState portal = bs_with(block_by_id(ID_PORTAL)->default_state, &PROP_HAXIS, ox == 0 ? 1 : 0);
    for (int pass = 0; pass < 4; pass++) {
        for (int b = 0; b < 4; b++)
            for (int c = -1; c < 4; c++) {
                int frame = b == 0 || b == 3 || c == -1 || c == 3;
                world_set_state(w, best_x + (b - 1) * ox, best_y + c, best_z + (b - 1) * oz, frame ? obsidian : portal, SET_SEND_TO_CLIENT);
            }
        for (int b = 0; b < 4; b++)
            for (int c = -1; c < 4; c++) {
                int x = best_x + (b - 1) * ox, y = best_y + c, z = best_z + (b - 1) * oz;
                world_notify_neighbors(w, x, y, z, bs_block(world_get_state(w, x, y, z)), 0);
            }
    }
}

/* Teleporter.placeInExistingPortal alone: Entity.changeDimension for everything but a player only looks for a
 * portal - loading or generating the chunks the search covers, as vanilla's does - and never builds one; 0 when
 * there is none. Everything the Teleporter reads goes through provideChunk on a WorldServer, hence
 * world_load_on_read around it. */
int dimension_place_in_existing_portal(World *w, Entity *e, float yaw) {
    World *was = world_load_on_read(w);
    int r = teleporter_place_in_existing(w, e, yaw);
    world_load_on_read(was);
    return r;
}

/* Teleporter.makePortal alone (the Forge bridge's, for a mod's Teleporter that overrides placeInExistingPortal):
 * always 1, as vanilla's returns true */
int dimension_make_portal(World *w, Entity *e) {
    World *was = world_load_on_read(w);
    teleporter_make(w, e);
    world_load_on_read(was);
    return 1;
}

/* Teleporter.placeInPortal: also the integrated server's route for an EntityPlayerMP changing dimension
 * (server_players.c, PlayerList.transferEntityToWorld), which is why it is not static. Into the End it is the 5 x 5
 * obsidian platform under the entity with three blocks of air cleared above it, the entity put on it with its own
 * yaw (the 90 transferEntityToWorld gave it) and pitch 0; anywhere else an existing portal, or a new one and then
 * that. */
void dimension_place_in_portal(World *w, Entity *e, float yaw) {
    World *was = world_load_on_read(w);
    if (w->dimension == 1) {
        int x = floor_i(e->posX), y = floor_i(e->posY) - 1, z = floor_i(e->posZ);
        BState obsidian = block_by_id(ID_OBSIDIAN)->default_state;
        for (int i = -2; i <= 2; i++)
            for (int j = -2; j <= 2; j++)
                for (int k = -1; k < 3; k++)
                    world_set_state(w, x + j, y + k, z - i, k < 0 ? obsidian : BS_AIR, SET_DEFAULT);
        entity_set_location_and_angles(e, (double)x, (double)y, (double)z, e->rotationYaw, 0.0f);
        e->motionX = e->motionY = e->motionZ = 0.0;
    } else if (!teleporter_place_in_existing(w, e, yaw)) {
        teleporter_make(w, e);
        teleporter_place_in_existing(w, e, yaw);
    }
    world_load_on_read(was);
}

/* called once per client tick after player_tick */
void dimension_tick(Game *g) {
    Player *p = g->player;
    if (!p) return;
    PortalState *ps = &p->portal;
    /* EntityPlayerSP.onLivingUpdate keeps only timeInPortal - the screen warp. portalCounter and the travel itself
     * belong to Entity.onEntityUpdate, which is guarded by "!world.isRemote && world instanceof WorldServer": the
     * client (single player's too, over the loopback) waits for SPacketRespawn, and the server's player counts
     * (server_players.c). */
    p->prev_time_in_portal = p->time_in_portal;
    if (ps->in_portal) {
        if (p->time_in_portal == 0.0f) sound_play_ui("block.portal.trigger", jr_next_float(&g->world->rand) * 0.4f + 0.8f);
        p->time_in_portal += 0.0125f;
        if (p->time_in_portal >= 1.0f) p->time_in_portal = 1.0f;
        ps->in_portal = 0;
    } else if (entity_potion_duration(&p->e, EFF_NAUSEA) > 60) {
        /* EntityPlayerSP.onLivingUpdate: Nausea drives the same warp, more slowly, while over 3 seconds remain */
        p->time_in_portal += 0.006666667f;
        if (p->time_in_portal > 1.0f) p->time_in_portal = 1.0f;
    } else {
        if (p->time_in_portal > 0.0f) p->time_in_portal -= 0.05f;
        if (p->time_in_portal < 0.0f) p->time_in_portal = 0.0f;
    }
    if (ps->time_until_portal > 0) ps->time_until_portal--;
}
