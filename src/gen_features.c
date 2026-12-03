/* gen_features.c - WorldGen* features, BiomeDecorator + per-biome decorate() / getRandomTreeFeature() /
 * pickRandomFlower() of Minecraft 1.12.2, plus the World.immediateBlockTick emulation used by liquid springs.
 *
 * Shared mutable Java state that influences seed-exact results during cascading population is reproduced:
 * BiomeDecorator.chunkPos / flowerGen per biome instance, Biome.DOUBLE_PLANT_GENERATOR.plantType and the static
 * Biome.BIG_TREE_FEATURE (heightLimit / leafDistanceLimit / basePos / rand persist between calls). */
#include "gen_biome.h"
#include "world.h"
#include "util.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#endif

typedef struct World W;

static inline uint16_t G(W *w, int x, int y, int z) { return gw_get(w, x, y, z); }
static inline int ID(W *w, int x, int y, int z) { return LEG_ID(gw_get(w, x, y, z)); }
static inline GenMaterial MAT(W *w, int x, int y, int z) { return gen_material(LEG_ID(gw_get(w, x, y, z))); }
static inline int AIR(W *w, int x, int y, int z) { return gw_get(w, x, y, z) == 0; }
static inline void SET(W *w, int x, int y, int z, uint16_t v, int flags) { gw_set(w, x, y, z, v, flags); }
static inline int iabs(int v) { return v < 0 ? -v : v; }

/* EnumFacing.Plane.HORIZONTAL order: NORTH, EAST, SOUTH, WEST */
static const int HDX[4] = {0, 1, 0, -1}, HDZ[4] = {-1, 0, 1, 0};
enum { HN = 0, HE = 1, HS = 2, HW = 3 };
/* EnumFacing.getHorizontalIndex for N,E,S,W (S=0, W=1, N=2, E=3) */
static const int H_INDEX[4] = {2, 3, 0, 1};
/* EnumFacing.getIndex for N,E,S,W (N=2, S=3, W=4, E=5) */
static const int F_INDEX[4] = {2, 5, 3, 4};

/* ------------------------------------------------------------------ block properties */
/* Block.fullBlock (default state's isOpaqueCube at construction): IBlockState.isFullBlock() */
static int full_block(int id) { return gen_full_block(id); }

/* IBlockState.isTopSolid(): material opaque && full cube, slabs/stairs top half, 8-layer snow */
static int top_solid(uint16_t v) {
    int id = LEG_ID(v), meta = LEG_META(v);
    switch (id) {
    case B_STONE_SLAB: case B_WOODEN_SLAB: case 182: case B_PURPUR_SLAB: return (meta & 8) != 0;
    case B_OAK_STAIRS: case B_STONE_STAIRS: case B_BRICK_STAIRS: case B_STONE_BRICK_STAIRS: case B_NETHER_BRICK_STAIRS:
    case B_SANDSTONE_STAIRS: case B_SPRUCE_STAIRS: case B_BIRCH_STAIRS: case B_JUNGLE_STAIRS: case 156:
    case B_ACACIA_STAIRS: case B_DARK_OAK_STAIRS: case 180: case B_PURPUR_STAIRS:
        return (meta & 4) != 0;
    case B_SNOW_LAYER: return meta == 7;
    default: return gen_mat_opaque(gen_material(id)) && gen_is_full_cube(id, meta);
    }
}

/* getBlockFaceShape(face) == SOLID; face: 0 down, 1 up, 2 north, 3 south, 4 west, 5 east */
static int face_solid(uint16_t v, int face) {
    int id = LEG_ID(v), meta = LEG_META(v);
    switch (id) {
    case 0: case 6: case 8: case 9: case 10: case 11: case 26: case 27: case 28: case 30: case 31: case 32: case 36:
    case 37: case 38: case 39: case 40: case 50: case 51: case 54: case 55: case 59: case 63: case 64: case 65: case 66:
    case 68: case 69: case 71: case 75: case 76: case 77: case 81: case 83: case 85: case 90: case 92: case 101:
    case 102: case 104: case 105: case 106: case 107: case 111: case 113: case 115: case 117: case 119: case 122:
    case 127: case 130: case 131: case 132: case 139: case 140: case 141: case 142: case 143: case 144: case 145:
    case 146: case 157: case 160: case 171: case 175: case 176: case 177: case 183: case 184: case 185: case 186:
    case 187: case 188: case 189: case 190: case 191: case 192: case 193: case 194: case 195: case 196: case 197:
    case 198: case 199: case 200: case 207: case 209: case 217:
        return 0;
    case 70: case 72: case 147: case 148: return 0;
    case B_SNOW_LAYER: case B_FARMLAND: case B_GRASS_PATH: case 116: case 120: case 93: case 94: case 149: case 150:
    case 151: case 178:
        return face == 0;
    case B_STONE_SLAB: case B_WOODEN_SLAB: case 182: case B_PURPUR_SLAB:
        return (face == 1 && (meta & 8)) || (face == 0 && !(meta & 8));
    case B_OAK_STAIRS: case B_STONE_STAIRS: case B_BRICK_STAIRS: case B_STONE_BRICK_STAIRS: case B_NETHER_BRICK_STAIRS:
    case B_SANDSTONE_STAIRS: case B_SPRUCE_STAIRS: case B_BIRCH_STAIRS: case B_JUNGLE_STAIRS: case 156:
    case B_ACACIA_STAIRS: case B_DARK_OAK_STAIRS: case 180: case B_PURPUR_STAIRS: {
        if (face <= 1) return (face == 1) == ((meta & 4) != 0);
        static const int stair_facing[4] = {5, 4, 3, 2}; /* meta&3: east, west, south, north */
        return stair_facing[meta & 3] == face;
    }
    case B_CAULDRON: return face >= 2;
    case B_HOPPER: return 0;
    case B_TRAPDOOR: case 167:
        return 0;
    case 29: case 33: /* piston base: extended -> only the back face is solid */
        if (!(meta & 8)) return 1;
        {
            static const int opp[6] = {1, 0, 3, 2, 5, 4};
            return (meta & 7) == opp[face];
        }
    case 34: return (meta & 7) == face;
    default:
        if (id >= 219 && id <= 234) return 0;
        return 1;
    }
}

static int bush_soil(int id) { return id == B_GRASS || id == B_DIRT || id == B_FARMLAND; }

/* ================================================================== immediate block updates (scheduledUpdatesAreImmediate) */
static void sim_set(W *w, int x, int y, int z, uint16_t v, int flags);
static void liquid_tick(W *w, int x, int y, int z, uint16_t state, JRandom *rand);

static JRandom sim_world_rand;  /* stands in for World.rand inside the cascade (drops / lava delay only) */

static int is_liquid_id(int id) { return id >= 8 && id <= 11; }
static int is_falling_id(int id) { return id == B_SAND || id == B_GRAVEL || id == 145 || id == 252; }
static int liquid_level(uint16_t v, GenMaterial m) { return gen_material(LEG_ID(v)) == m ? LEG_META(v) : -1; }

/* WorldServer.updateBlockTick while scheduledUpdatesAreImmediate */
static void sim_schedule(W *w, int x, int y, int z, int block_id) {
    if (!gw_is_area_loaded(w, x - 8, y - 8, z - 8, x + 8, y + 8, z + 8)) return;
    uint16_t s = G(w, x, y, z);
    if (s == 0 || LEG_ID(s) != block_id) return;
    if (is_liquid_id(block_id)) {
        if (block_id == B_FLOWING_WATER || block_id == B_FLOWING_LAVA) liquid_tick(w, x, y, z, s, &sim_world_rand);
        /* BlockStaticLiquid.updateTick only does lava fire spread (needs doFireTick and the world random): skipped */
    } else if (is_falling_id(block_id)) {
        /* BlockFalling.checkFallable with fallInstantly == true */
        uint16_t below = G(w, x, y - 1, z);
        GenMaterial bm = gen_material(LEG_ID(below));
        if (!(LEG_ID(below) == B_FIRE || bm == M_AIR || bm == M_WATER || bm == M_LAVA) || y < 0) return;
        sim_set(w, x, y, z, 0, 3);
        int yy = y - 1;
        for (;;) {
            uint16_t s2 = G(w, x, yy, z);
            GenMaterial m2 = gen_material(LEG_ID(s2));
            if (!((LEG_ID(s2) == B_FIRE || m2 == M_AIR || m2 == M_WATER || m2 == M_LAVA) && yy > 0)) break;
            yy--;
        }
        if (yy > 0) sim_set(w, x, yy + 1, z, LEG(block_id, 0), 3);
    }
}

/* BlockLiquid.checkForMixing */
static int liquid_check_mixing(W *w, int x, int y, int z, uint16_t state) {
    if (gen_material(LEG_ID(state)) != M_LAVA) return 0;
    static const int dx[5] = {0, 0, 0, -1, 1}, dy[5] = {1, 0, 0, 0, 0}, dz[5] = {0, -1, 1, 0, 0}; /* UP,N,S,W,E */
    int water = 0;
    for (int i = 0; i < 5; i++)
        if (MAT(w, x + dx[i], y + dy[i], z + dz[i]) == M_WATER) { water = 1; break; }
    if (!water) return 0;
    int level = LEG_META(state);
    if (level == 0) { sim_set(w, x, y, z, LEG(B_OBSIDIAN, 0), 3); return 1; }
    if (level <= 4) { sim_set(w, x, y, z, LEG(B_COBBLESTONE, 0), 3); return 1; }
    return 0;
}

static void sim_on_block_added(W *w, int x, int y, int z, uint16_t v) {
    int id = LEG_ID(v);
    if (id == B_FLOWING_WATER || id == B_FLOWING_LAVA) {
        if (!liquid_check_mixing(w, x, y, z, v)) sim_schedule(w, x, y, z, id);
    } else if (id == B_WATER || id == B_LAVA) {
        liquid_check_mixing(w, x, y, z, v);
    } else if (is_falling_id(id) && id != 252) {
        sim_schedule(w, x, y, z, id);
    }
}

static void sim_neighbor_changed(W *w, int x, int y, int z) {
    uint16_t s = G(w, x, y, z);
    int id = LEG_ID(s);
    switch (id) {
    case B_FLOWING_WATER: case B_FLOWING_LAVA:
        liquid_check_mixing(w, x, y, z, s);
        break;
    case B_WATER: case B_LAVA:
        if (!liquid_check_mixing(w, x, y, z, s)) {
            int flowing = id - 1;
            sim_set(w, x, y, z, LEG(flowing, LEG_META(s)), 2);
            sim_schedule(w, x, y, z, flowing);
        }
        break;
    case B_SAND: case B_GRAVEL: case 145:
        sim_schedule(w, x, y, z, id);
        break;
    case B_CACTUS: {
        int ok = 1;
        for (int i = 0; i < 4; i++) {
            GenMaterial m = MAT(w, x + HDX[i], y, z + HDZ[i]);
            if (gen_mat_solid(m) || m == M_LAVA) { ok = 0; break; }
        }
        if (ok) {
            int below = ID(w, x, y - 1, z);
            ok = below == B_CACTUS || (below == B_SAND && !gen_mat_liquid(MAT(w, x, y + 1, z)));
        }
        if (!ok) sim_set(w, x, y, z, 0, 3);
        break;
    }
    case B_SAPLING: case B_TALLGRASS: case B_YELLOW_FLOWER: case B_RED_FLOWER:
        if (!bush_soil(ID(w, x, y - 1, z))) sim_set(w, x, y, z, 0, 3);
        break;
    case B_DEADBUSH: {
        int b = ID(w, x, y - 1, z);
        if (!(b == B_SAND || b == B_HARDENED_CLAY || b == B_STAINED_HARDENED_CLAY || b == B_DIRT)) sim_set(w, x, y, z, 0, 3);
        break;
    }
    case B_REEDS: {
        int b = ID(w, x, y - 1, z), ok = 0;
        if (b == B_REEDS) ok = 1;
        else if (b == B_GRASS || b == B_DIRT || b == B_SAND) {
            for (int i = 0; i < 4 && !ok; i++) {
                uint16_t n = G(w, x + HDX[i], y - 1, z + HDZ[i]);
                if (gen_material(LEG_ID(n)) == M_WATER || LEG_ID(n) == 212) ok = 1;
            }
        }
        if (!ok) sim_set(w, x, y, z, 0, 3);
        break;
    }
    case B_SNOW_LAYER: {
        uint16_t b = G(w, x, y - 1, z);
        int bid = LEG_ID(b);
        int ok = 0;
        if (bid != B_ICE && bid != B_PACKED_ICE && bid != B_BARRIER)
            ok = face_solid(b, 1) || gen_material(bid) == M_LEAVES || (bid == B_SNOW_LAYER && LEG_META(b) == 7);
        if (!ok) sim_set(w, x, y, z, 0, 3);
        break;
    }
    default:
        break;
    }
}

/* World.setBlockState inside the cascade: chunk set (onBlockAdded when the block changes) + neighbour notification */
static void sim_set(W *w, int x, int y, int z, uint16_t v, int flags) {
    if (y < 0 || y >= 256) return;
    uint16_t old = G(w, x, y, z);
    if (old == v) return;
    SET(w, x, y, z, v, flags & ~1);
    if (LEG_ID(old) != LEG_ID(v)) sim_on_block_added(w, x, y, z, v);
    if (flags & 1) {
        sim_neighbor_changed(w, x - 1, y, z);
        sim_neighbor_changed(w, x + 1, y, z);
        sim_neighbor_changed(w, x, y - 1, z);
        sim_neighbor_changed(w, x, y + 1, z);
        sim_neighbor_changed(w, x, y, z - 1);
        sim_neighbor_changed(w, x, y, z + 1);
    }
}

/* BlockDynamicLiquid helpers */
static int liquid_blocked(W *w, int x, int y, int z) {
    int id = ID(w, x, y, z);
    if (id == B_WOODEN_DOOR || id == B_IRON_DOOR || (id >= 193 && id <= 197) || id == B_STANDING_SIGN || id == B_LADDER || id == B_REEDS)
        return 1;
    GenMaterial m = gen_material(id);
    if (m == M_PORTAL || m == M_STRUCTURE_VOID) return 1;
    return gen_mat_blocks_movement(m);
}

static int liquid_can_flow_into(W *w, GenMaterial self, int x, int y, int z) {
    GenMaterial m = MAT(w, x, y, z);
    return m != self && m != M_LAVA && !liquid_blocked(w, x, y, z);
}

static void liquid_try_flow_into(W *w, int flowing_id, GenMaterial self, int x, int y, int z, int level) {
    if (!liquid_can_flow_into(w, self, x, y, z)) return;
    /* non-air: lava plays the mix effect, water drops the block as an item (both only touch World.rand) */
    sim_set(w, x, y, z, LEG(flowing_id, level), 3);
}

static int liquid_slope_distance(W *w, GenMaterial self, int x, int y, int z, int dist, int from_dir, int max_dist) {
    int best = 1000;
    for (int i = 0; i < 4; i++) {
        if (i == from_dir) continue;
        int nx = x + HDX[i], nz = z + HDZ[i];
        uint16_t s = G(w, nx, y, nz);
        if (liquid_blocked(w, nx, y, nz) || (gen_material(LEG_ID(s)) == self && LEG_META(s) <= 0)) continue;
        if (liquid_blocked(w, nx, y - 1, nz)) {
            if (dist >= max_dist) continue;
            int d = liquid_slope_distance(w, self, nx, y, nz, dist + 1, (i + 2) % 4, max_dist);
            if (d < best) best = d;
            continue;
        }
        return dist;
    }
    return best;
}

static void liquid_tick(W *w, int x, int y, int z, uint16_t state, JRandom *rand) {
    int flowing_id = LEG_ID(state);
    GenMaterial self = gen_material(flowing_id);
    int lava = self == M_LAVA;
    int nether = w->dimension == -1;
    int level = LEG_META(state);
    int step = (lava && !nether) ? 2 : 1;
    if (level > 0) {
        int lowest = -100, sources = 0;
        for (int i = 0; i < 4; i++) {
            int d = liquid_level(G(w, x + HDX[i], y, z + HDZ[i]), self);
            if (d < 0) continue;
            if (d == 0) sources++;
            if (d >= 8) d = 0;
            lowest = (lowest < 0 || d < lowest) ? d : lowest;
        }
        int nl = lowest + step;
        if (nl >= 8 || lowest < 0) nl = -1;
        int above = liquid_level(G(w, x, y + 1, z), self);
        if (above >= 0) nl = above >= 8 ? above : above + 8;
        if (sources >= 2 && self == M_WATER) {
            uint16_t below = G(w, x, y - 1, z);
            GenMaterial bm = gen_material(LEG_ID(below));
            if (gen_mat_solid(bm)) nl = 0;
            else if (bm == self && LEG_META(below) == 0) nl = 0;
        }
        if (lava && level < 8 && nl < 8 && nl > level) (void)gr_int(rand, 4);
        if (nl == level) {
            sim_set(w, x, y, z, LEG(flowing_id + 1, level), 2);
        } else {
            level = nl;
            if (level < 0) {
                sim_set(w, x, y, z, 0, 3);
            } else {
                sim_set(w, x, y, z, LEG(flowing_id, level), 2);
                sim_schedule(w, x, y, z, flowing_id);
                sim_neighbor_changed(w, x - 1, y, z);
                sim_neighbor_changed(w, x + 1, y, z);
                sim_neighbor_changed(w, x, y - 1, z);
                sim_neighbor_changed(w, x, y + 1, z);
                sim_neighbor_changed(w, x, y, z - 1);
                sim_neighbor_changed(w, x, y, z + 1);
            }
        }
    } else {
        sim_set(w, x, y, z, LEG(flowing_id + 1, level), 2);
    }
    if (liquid_can_flow_into(w, self, x, y - 1, z)) {
        if (lava && MAT(w, x, y - 1, z) == M_WATER) {
            sim_set(w, x, y - 1, z, LEG(B_STONE, 0), 3);
            return;
        }
        liquid_try_flow_into(w, flowing_id, self, x, y - 1, z, level >= 8 ? level : level + 8);
    } else if (level >= 0 && (level == 0 || liquid_blocked(w, x, y - 1, z))) {
        /* getPossibleFlowDirections */
        int best = 1000, dirs[4], nd = 0;
        int max_dist = (lava && !nether) ? 2 : 4;
        for (int i = 0; i < 4; i++) {
            int nx = x + HDX[i], nz = z + HDZ[i];
            uint16_t s = G(w, nx, y, nz);
            if (liquid_blocked(w, nx, y, nz) || (gen_material(LEG_ID(s)) == self && LEG_META(s) <= 0)) continue;
            int d = liquid_blocked(w, nx, y - 1, nz) ? liquid_slope_distance(w, self, nx, y, nz, 1, (i + 2) % 4, max_dist) : 0;
            if (d < best) nd = 0;
            if (d > best) continue;
            dirs[nd++] = i;
            best = d;
        }
        int nl = level + step;
        if (level >= 8) nl = 1;
        if (nl >= 8) return;
        /* EnumSet iteration order is EnumFacing ordinal order: NORTH(2), SOUTH(3), WEST(4), EAST(5) */
        static const int ordinal_order[4] = {HN, HS, HW, HE};
        for (int k = 0; k < 4; k++) {
            int dir = ordinal_order[k], present = 0;
            for (int j = 0; j < nd; j++) if (dirs[j] == dir) present = 1;
            if (!present) continue;
            liquid_try_flow_into(w, flowing_id, self, x + HDX[dir], y, z + HDZ[dir], nl);
        }
    }
}

/* World.immediateBlockTick(pos, block_id's default state, rand) right after a spring was set: the World's own when it
 * has one (gw_immediate_tick_fn: its liquids, mixing, neighbours and scheduled ticks are vanilla's, run at once),
 * else the emulation above */
void gw_immediate_liquid_tick(W *w, int x, int y, int z, int block_id, JRandom *rand) {
    if (gw_immediate_tick_fn) {
        gw_immediate_tick_fn(w, x, y, z, block_id, rand);
        return;
    }
    uint16_t s = G(w, x, y, z);
    int id = LEG_ID(s);
    if (id == B_FLOWING_WATER || id == B_FLOWING_LAVA) liquid_tick(w, x, y, z, s, rand);
}

/* ================================================================== simple features */
/* WorldGenLakes */
int feature_lake(W *w, JRandom *rand, int x, int y, int z, int block_id) {
    x -= 8;
    z -= 8;
    while (y > 5 && AIR(w, x, y, z)) y--;
    if (y <= 4) return 0;
    y -= 4;
    uint8_t set[2048];
    memset(set, 0, sizeof set);
    int n = gr_int(rand, 4) + 4;
    for (int i = 0; i < n; i++) {
        double d = gr_double(rand) * 6.0 + 3.0;
        double d2 = gr_double(rand) * 4.0 + 2.0;
        double d3 = gr_double(rand) * 6.0 + 3.0;
        double d4 = gr_double(rand) * (16.0 - d - 2.0) + 1.0 + d / 2.0;
        double d5 = gr_double(rand) * (8.0 - d2 - 4.0) + 2.0 + d2 / 2.0;
        double d6 = gr_double(rand) * (16.0 - d3 - 2.0) + 1.0 + d3 / 2.0;
        for (int a = 1; a < 15; a++)
            for (int b = 1; b < 15; b++)
                for (int c = 1; c < 7; c++) {
                    double d7 = ((double)a - d4) / (d / 2.0);
                    double d8 = ((double)c - d5) / (d2 / 2.0);
                    double d9 = ((double)b - d6) / (d3 / 2.0);
                    double d10 = d7 * d7 + d8 * d8 + d9 * d9;
                    if (d10 < 1.0) set[(a * 16 + b) * 8 + c] = 1;
                }
    }
#define LAKE_EDGE(a, b, c) (!set[((a) * 16 + (b)) * 8 + (c)] && \
    (((a) < 15 && set[(((a) + 1) * 16 + (b)) * 8 + (c)]) || ((a) > 0 && set[(((a) - 1) * 16 + (b)) * 8 + (c)]) || \
     ((b) < 15 && set[((a) * 16 + (b) + 1) * 8 + (c)]) || ((b) > 0 && set[((a) * 16 + ((b) - 1)) * 8 + (c)]) || \
     ((c) < 7 && set[((a) * 16 + (b)) * 8 + (c) + 1]) || ((c) > 0 && set[((a) * 16 + (b)) * 8 + ((c) - 1)])))
    for (int a = 0; a < 16; a++)
        for (int b = 0; b < 16; b++)
            for (int c = 0; c < 8; c++) {
                if (!LAKE_EDGE(a, b, c)) continue;
                uint16_t s = G(w, x + a, y + c, z + b);
                GenMaterial m = gen_material(LEG_ID(s));
                if (c >= 4 && gen_mat_liquid(m)) return 0;
                if (c < 4 && !gen_mat_solid(m) && LEG_ID(G(w, x + a, y + c, z + b)) != block_id) return 0;
            }
    for (int a = 0; a < 16; a++)
        for (int b = 0; b < 16; b++)
            for (int c = 0; c < 8; c++)
                if (set[(a * 16 + b) * 8 + c]) SET(w, x + a, y + c, z + b, c >= 4 ? 0 : LEG(block_id, 0), 2);
    for (int a = 0; a < 16; a++)
        for (int b = 0; b < 16; b++)
            for (int c = 4; c < 8; c++) {
                if (!set[(a * 16 + b) * 8 + c]) continue;
                if (ID(w, x + a, y + c - 1, z + b) != B_DIRT) continue;
                if (gw_light_sky(w, x + a, y + c, z + b) <= 0) continue;
                int bio = gw_biome(w, x + a, z + b);
                /* WorldGenLakes reads world.getBiome(pos).topBlock, i.e. the generator's current surface block */
                ChunkGenerator *lg = (ChunkGenerator *)w->generator;
                int myc = biome_valid(bio) && lg && LEG_ID(lg->surf[bio].top) == B_MYCELIUM;
                SET(w, x + a, y + c - 1, z + b, myc ? LEG(B_MYCELIUM, 0) : LEG(B_GRASS, 0), 2);
            }
    if (gen_material(block_id) == M_LAVA) {
        for (int a = 0; a < 16; a++)
            for (int b = 0; b < 16; b++)
                for (int c = 0; c < 8; c++) {
                    if (!LAKE_EDGE(a, b, c)) continue;
                    if (c >= 4 && gr_int(rand, 2) == 0) continue;
                    if (!gen_mat_solid(MAT(w, x + a, y + c, z + b))) continue;
                    SET(w, x + a, y + c, z + b, LEG(B_STONE, 0), 2);
                }
    }
#undef LAKE_EDGE
    if (gen_material(block_id) == M_WATER) {
        for (int a = 0; a < 16; a++)
            for (int b = 0; b < 16; b++)
                if (gw_can_block_freeze(w, x + a, y + 4, z + b, 0)) SET(w, x + a, y + 4, z + b, LEG(B_ICE, 0), 2);
    }
    return 1;
}

/* WorldGenDungeons: the chest gets the simple_dungeon loot table and the spawner a random mob (both tile entities) */
int feature_dungeon(W *w, JRandom *rand, int x, int y, int z) {
    int rx = gr_int(rand, 2) + 2;
    int x0 = -rx - 1, x1 = rx + 1;
    int rz = gr_int(rand, 2) + 2;
    int z0 = -rz - 1, z1 = rz + 1;
    int holes = 0;
    for (int i = x0; i <= x1; i++)
        for (int j = -1; j <= 4; j++)
            for (int k = z0; k <= z1; k++) {
                int solid = gen_mat_solid(MAT(w, x + i, y + j, z + k));
                if (j == -1 && !solid) return 0;
                if (j == 4 && !solid) return 0;
                if ((i == x0 || i == x1 || k == z0 || k == z1) && j == 0 && AIR(w, x + i, y + j, z + k) && AIR(w, x + i, y + j + 1, z + k))
                    holes++;
            }
    if (holes < 1 || holes > 5) return 0;
    for (int i = x0; i <= x1; i++)
        for (int j = 3; j >= -1; j--)
            for (int k = z0; k <= z1; k++) {
                int px = x + i, py = y + j, pz = z + k;
                if (i == x0 || j == -1 || k == z0 || i == x1 || j == 4 || k == z1) {
                    if (py >= 0 && !gen_mat_solid(MAT(w, px, py - 1, pz))) {
                        SET(w, px, py, pz, 0, 3);
                        continue;
                    }
                    if (!gen_mat_solid(MAT(w, px, py, pz)) || ID(w, px, py, pz) == B_CHEST) continue;
                    if (j == -1 && gr_int(rand, 4) != 0) SET(w, px, py, pz, LEG(B_MOSSY_COBBLESTONE, 0), 2);
                    else SET(w, px, py, pz, LEG(B_COBBLESTONE, 0), 2);
                    continue;
                }
                if (ID(w, px, py, pz) == B_CHEST) continue;
                SET(w, px, py, pz, 0, 3);
            }
    for (int n = 0; n < 2; n++) {
        for (int t = 0; t < 3; t++) {
            int cx = x + gr_int(rand, rx * 2 + 1) - rx;
            int cy = y;
            int cz = z + gr_int(rand, rz * 2 + 1) - rz;
            if (!AIR(w, cx, cy, cz)) continue;
            int solid = 0;
            for (int i = 0; i < 4; i++) if (gen_mat_solid(MAT(w, cx + HDX[i], cy, cz + HDZ[i]))) solid++;
            if (solid != 1) continue;
            /* BlockChest.correctFacing */
            int facing = -1, adjacent_chest = 0, many = 0;
            for (int i = 0; i < 4; i++) {
                uint16_t s = G(w, cx + HDX[i], cy, cz + HDZ[i]);
                if (LEG_ID(s) == B_CHEST) { adjacent_chest = 1; break; }
                if (!full_block(LEG_ID(s))) continue;
                if (facing < 0 && !many) { facing = i; continue; }
                facing = -1;
                many = 1;
                break;
            }
            int meta = 2; /* default NORTH */
            if (!adjacent_chest) {
                if (facing >= 0) {
                    meta = F_INDEX[(facing + 2) % 4];
                } else {
                    int f = HN;
                    if (full_block(ID(w, cx + HDX[f], cy, cz + HDZ[f]))) f = (f + 2) % 4;
                    if (full_block(ID(w, cx + HDX[f], cy, cz + HDZ[f]))) f = (f + 1) % 4;
                    if (full_block(ID(w, cx + HDX[f], cy, cz + HDZ[f]))) f = (f + 2) % 4;
                    meta = F_INDEX[f];
                }
            }
            SET(w, cx, cy, cz, LEG(B_CHEST, meta), 2);
            gw_set_loot_table(w, cx, cy, cz, "minecraft:chests/simple_dungeon", gr_long(rand)); /* TileEntityChest.setLootTable */
            break;
        }
    }
    SET(w, x, y, z, LEG(B_MOB_SPAWNER, 0), 2);
    {   /* pickMobSpawner: SKELETON, ZOMBIE, ZOMBIE, SPIDER */
        static const char *const TYPES[4] = {"minecraft:skeleton", "minecraft:zombie", "minecraft:zombie", "minecraft:spider"};
        gw_set_spawner_entity(w, x, y, z, TYPES[gr_int(rand, 4)]);
    }
    return 1;
}

/* WorldGenMinable */
static int minable_ok(uint16_t s, int predicate) {
    int id = LEG_ID(s), meta = LEG_META(s);
    switch (predicate) {
    case MINABLE_NETHERRACK: return id == B_NETHERRACK;
    case MINABLE_END_STONE: return id == B_END_STONE;
    default: return id == B_STONE && (meta == 0 || meta == 1 || meta == 3 || meta == 5);
    }
}

#define MINABLE_SPAN 16   /* a blob's box per axis that fits feature_minable's tables; vanilla's sizes reach 7 */

/* [perf3] A vein is `count` overlapping ellipsoids along a line, so nearly every cell is met again by the ellipsoids
 * after the first that holds it - some two thousand tests for the hundred-odd cells of a vein of 33 - and each of
 * those is a block read (the chunk looked up) and, for granite, diorite and andesite, which are stone and so pass
 * the test again, a World.setBlockState that finds the state already there. Neither can do anything: nothing but
 * the vein changes blocks while it is placed (a placed gravel only schedules its tick), so a cell that failed the
 * test still fails it, one that was set either fails it now (an ore is not stone) or is set to the state it has,
 * which Chunk.setBlockState returns from before anything else (its precipitation-height line ran at the first set),
 * and the chunk the read asks for was asked for by the first. So a cell is tested once a vein: `seen` is the cells
 * met so far, a box of 24 x 16 x 24 around the vein's line (a vein of 33, vanilla's largest, stays within
 * 17 x 10 x 17); a cell outside the box is tested every time, as before. The Random is drawn per ellipsoid, not per
 * cell.
 * SC_OREMEMO=0 tests every cell every time. */
#define MSEEN_X 24
#define MSEEN_Y 16
#define MSEEN_Z 24
static int minable_memo(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("SC_OREMEMO");
        on = !(e && e[0] == '0');
    }
    return on;
}

int feature_minable(W *w, JRandom *rand, int x, int y, int z, uint16_t ore, int count, int predicate) {
    float f = gr_float(rand) * 3.1415927f;
    double d = (double)((float)(x + 8) + mh_sin(f) * (float)count / 8.0f);
    double d2 = (double)((float)(x + 8) - mh_sin(f) * (float)count / 8.0f);
    double d3 = (double)((float)(z + 8) + mh_cos(f) * (float)count / 8.0f);
    double d4 = (double)((float)(z + 8) - mh_cos(f) * (float)count / 8.0f);
    double d5 = (double)(y + gr_int(rand, 3) - 2);
    double d6 = (double)(y + gr_int(rand, 3) - 2);
    uint8_t seen[MSEEN_X * MSEEN_Y * MSEEN_Z / 8];
    int memo = minable_memo();
    /* the box's corner: the line's lower end less the largest radius an ellipsoid of this vein can have, and one */
    int reach = count / 16 + 2;
    int ox = mh_floor(d < d2 ? d : d2) - reach, oy = mh_floor(d5 < d6 ? d5 : d6) - reach, oz = mh_floor(d3 < d4 ? d3 : d4) - reach;
    if (memo) memset(seen, 0, sizeof seen);
    for (int i = 0; i < count; i++) {
        float f2 = (float)i / (float)count;
        double d7 = d + (d2 - d) * (double)f2;
        double d8 = d5 + (d6 - d5) * (double)f2;
        double d9 = d3 + (d4 - d3) * (double)f2;
        double d10 = gr_double(rand) * (double)count / 16.0;
        double d11 = (double)(mh_sin(3.1415927f * f2) + 1.0f) * d10 + 1.0;
        double d12 = (double)(mh_sin(3.1415927f * f2) + 1.0f) * d10 + 1.0;
        int x0 = mh_floor(d7 - d11 / 2.0), y0 = mh_floor(d8 - d12 / 2.0), z0 = mh_floor(d9 - d11 / 2.0);
        int x1 = mh_floor(d7 + d11 / 2.0), y1 = mh_floor(d8 + d12 / 2.0), z1 = mh_floor(d9 + d11 / 2.0);
        if (x1 - x0 < MINABLE_SPAN && y1 - y0 < MINABLE_SPAN && z1 - z0 < MINABLE_SPAN) {
            /* d13 depends on a alone, d14 on b alone and d15 on c alone, so their squares are worked out once per
             * axis instead of once per cell - the divisions were most of this function's time. The test below is
             * vanilla's expression on the very same doubles, so the same cells pass it. */
            double sa[MINABLE_SPAN], sb[MINABLE_SPAN], sc[MINABLE_SPAN];
            for (int a = x0; a <= x1; a++) { double d13 = ((double)a + 0.5 - d7) / (d11 / 2.0); sa[a - x0] = d13 * d13; }
            for (int b = y0; b <= y1; b++) { double d14 = ((double)b + 0.5 - d8) / (d12 / 2.0); sb[b - y0] = d14 * d14; }
            for (int c = z0; c <= z1; c++) { double d15 = ((double)c + 0.5 - d9) / (d11 / 2.0); sc[c - z0] = d15 * d15; }
            for (int a = x0; a <= x1; a++) {
                double s13 = sa[a - x0];
                if (!(s13 < 1.0)) continue;
                for (int b = y0; b <= y1; b++) {
                    double s1314 = s13 + sb[b - y0];
                    if (!(s1314 < 1.0)) continue;
                    for (int c = z0; c <= z1; c++) {
                        if (!(s1314 + sc[c - z0] < 1.0)) continue;
                        if (memo) {
                            unsigned ia = (unsigned)(a - ox), ib = (unsigned)(b - oy), ic = (unsigned)(c - oz);
                            if (ia < MSEEN_X && ib < MSEEN_Y && ic < MSEEN_Z) {
                                unsigned bit = (ia * MSEEN_Y + ib) * MSEEN_Z + ic;
                                if (seen[bit >> 3] & (1u << (bit & 7))) continue;
                                seen[bit >> 3] |= (uint8_t)(1u << (bit & 7));
                            }
                        }
                        if (!minable_ok(G(w, a, b, c), predicate)) continue;
                        SET(w, a, b, c, ore, 2);
                    }
                }
            }
            continue;
        }
        for (int a = x0; a <= x1; a++) {
            double d13 = ((double)a + 0.5 - d7) / (d11 / 2.0);
            if (!(d13 * d13 < 1.0)) continue;
            for (int b = y0; b <= y1; b++) {
                double d14 = ((double)b + 0.5 - d8) / (d12 / 2.0);
                if (!(d13 * d13 + d14 * d14 < 1.0)) continue;
                for (int c = z0; c <= z1; c++) {
                    double d15 = ((double)c + 0.5 - d9) / (d11 / 2.0);
                    if (!(d13 * d13 + d14 * d14 + d15 * d15 < 1.0)) continue;
                    if (!minable_ok(G(w, a, b, c), predicate)) continue;
                    SET(w, a, b, c, ore, 2);
                }
            }
        }
    }
    return 1;
}

/* WorldGenSand (radius 7 sand / 6 gravel) */
static int feature_sand(W *w, JRandom *rand, int x, int y, int z, int block_id, int radius) {
    if (MAT(w, x, y, z) != M_WATER) return 0;
    int r = gr_int(rand, radius - 2) + 2;
    for (int i = x - r; i <= x + r; i++)
        for (int j = z - r; j <= z + r; j++) {
            int dx = i - x, dz = j - z;
            if (dx * dx + dz * dz > r * r) continue;
            for (int k = y - 2; k <= y + 2; k++) {
                int id = ID(w, i, k, j);
                if (id != B_DIRT && id != B_GRASS) continue;
                SET(w, i, k, j, LEG(block_id, 0), 2);
            }
        }
    return 1;
}

/* WorldGenClay(4) */
static int feature_clay(W *w, JRandom *rand, int x, int y, int z, int count) {
    if (MAT(w, x, y, z) != M_WATER) return 0;
    int r = gr_int(rand, count - 2) + 2;
    for (int i = x - r; i <= x + r; i++)
        for (int j = z - r; j <= z + r; j++) {
            int dx = i - x, dz = j - z;
            if (dx * dx + dz * dz > r * r) continue;
            for (int k = y - 1; k <= y + 1; k++) {
                int id = ID(w, i, k, j);
                if (id != B_DIRT && id != B_CLAY) continue;
                SET(w, i, k, j, LEG(B_CLAY, 0), 2);
            }
        }
    return 1;
}

/* random offset (nextInt(a) - nextInt(a), nextInt(b) - nextInt(b), nextInt(a) - nextInt(a)) with Java ordering */
static void rand_offset(JRandom *rand, int a, int b, int *dx, int *dy, int *dz) {
    int r1 = gr_int(rand, a), r2 = gr_int(rand, a);
    int r3 = gr_int(rand, b), r4 = gr_int(rand, b);
    int r5 = gr_int(rand, a), r6 = gr_int(rand, a);
    *dx = r1 - r2;
    *dy = r3 - r4;
    *dz = r5 - r6;
}

/* WorldGenFlowers */
static int feature_flowers(W *w, JRandom *rand, int x, int y, int z, uint16_t state) {
    int nether = w->dimension == -1;
    for (int i = 0; i < 64; i++) {
        int dx, dy, dz;
        rand_offset(rand, 8, 4, &dx, &dy, &dz);
        int px = x + dx, py = y + dy, pz = z + dz;
        if (!AIR(w, px, py, pz) || (nether && py >= 255) || !bush_soil(ID(w, px, py - 1, pz))) continue;
        SET(w, px, py, pz, state, 2);
    }
    return 1;
}

/* WorldGenTallGrass */
static int feature_tallgrass(W *w, JRandom *rand, int x, int y, int z, int type) {
    for (;;) {
        GenMaterial m = MAT(w, x, y, z);
        if (!((m == M_AIR || m == M_LEAVES) && y > 0)) break;
        y--;
    }
    for (int i = 0; i < 128; i++) {
        int dx, dy, dz;
        rand_offset(rand, 8, 4, &dx, &dy, &dz);
        int px = x + dx, py = y + dy, pz = z + dz;
        if (!AIR(w, px, py, pz) || !bush_soil(ID(w, px, py - 1, pz))) continue;
        SET(w, px, py, pz, LEG(B_TALLGRASS, type), 2);
    }
    return 1;
}

/* WorldGenDeadBush */
static int feature_deadbush(W *w, JRandom *rand, int x, int y, int z) {
    for (;;) {
        GenMaterial m = MAT(w, x, y, z);
        if (!((m == M_AIR || m == M_LEAVES) && y > 0)) break;
        y--;
    }
    for (int i = 0; i < 4; i++) {
        int dx, dy, dz;
        rand_offset(rand, 8, 4, &dx, &dy, &dz);
        int px = x + dx, py = y + dy, pz = z + dz;
        if (!AIR(w, px, py, pz)) continue;
        int b = ID(w, px, py - 1, pz);
        if (!(b == B_SAND || b == B_HARDENED_CLAY || b == B_STAINED_HARDENED_CLAY || b == B_DIRT)) continue;
        SET(w, px, py, pz, LEG(B_DEADBUSH, 0), 2);
    }
    return 1;
}

/* WorldGenWaterlily */
static int feature_waterlily(W *w, JRandom *rand, int x, int y, int z) {
    for (int i = 0; i < 10; i++) {
        int a = gr_int(rand, 8), b = gr_int(rand, 8);
        int px = x + a - b;
        a = gr_int(rand, 4); b = gr_int(rand, 4);
        int py = y + a - b;
        a = gr_int(rand, 8); b = gr_int(rand, 8);
        int pz = z + a - b;
        if (!AIR(w, px, py, pz)) continue;
        /* BlockBush.canPlaceBlockAt: replaceable here && canSustainBush(down) (still water or ice) */
        uint16_t below = G(w, px, py - 1, pz);
        if (!(LEG_ID(below) == B_WATER || gen_material(LEG_ID(below)) == M_ICE)) continue;
        SET(w, px, py, pz, LEG(B_WATERLILY, 0), 2);
    }
    return 1;
}

/* BlockMushroom.canBlockStay */
static int mushroom_can_stay(W *w, int x, int y, int z) {
    if (y < 0 || y >= 256) return 0;
    uint16_t below = G(w, x, y - 1, z);
    if (LEG_ID(below) == B_MYCELIUM) return 1;
    if (LEG_ID(below) == B_DIRT && LEG_META(below) == 2) return 1;
    return gw_light(w, x, y, z) < 13 && full_block(LEG_ID(below));
}

/* WorldGenBush (mushrooms) */
int feature_bush(W *w, JRandom *rand, int x, int y, int z, int block_id, int nether) {
    for (int i = 0; i < 64; i++) {
        int dx, dy, dz;
        rand_offset(rand, 8, 4, &dx, &dy, &dz);
        int px = x + dx, py = y + dy, pz = z + dz;
        if (!AIR(w, px, py, pz) || (nether && py >= 255)) continue;
        int ok;
        if (block_id == B_BROWN_MUSHROOM || block_id == B_RED_MUSHROOM) ok = mushroom_can_stay(w, px, py, pz);
        else ok = bush_soil(ID(w, px, py - 1, pz));
        if (!ok) continue;
        SET(w, px, py, pz, LEG(block_id, 0), 2);
    }
    return 1;
}

/* BlockReed.canPlaceBlockAt */
static int reed_can_stay(W *w, int x, int y, int z) {
    int b = ID(w, x, y - 1, z);
    if (b == B_REEDS) return 1;
    if (b == B_GRASS || b == B_DIRT || b == B_SAND) {
        for (int i = 0; i < 4; i++) {
            uint16_t s = G(w, x + HDX[i], y - 1, z + HDZ[i]);
            if (gen_material(LEG_ID(s)) == M_WATER || LEG_ID(s) == 212) return 1;
        }
    }
    return 0;
}

/* WorldGenReed */
static int feature_reed(W *w, JRandom *rand, int x, int y, int z) {
    for (int i = 0; i < 20; i++) {
        int a = gr_int(rand, 4), b = gr_int(rand, 4), c = gr_int(rand, 4), d = gr_int(rand, 4);
        int px = x + a - b, pz = z + c - d, py = y;
        if (!AIR(w, px, py, pz)) continue;
        if (MAT(w, px - 1, py - 1, pz) != M_WATER && MAT(w, px + 1, py - 1, pz) != M_WATER &&
            MAT(w, px, py - 1, pz - 1) != M_WATER && MAT(w, px, py - 1, pz + 1) != M_WATER)
            continue;
        int r = gr_int(rand, 3) + 1;
        int h = 2 + gr_int(rand, r);
        for (int j = 0; j < h; j++) {
            if (!reed_can_stay(w, px, py, pz)) continue;
            SET(w, px, py + j, pz, LEG(B_REEDS, 0), 2);
        }
    }
    return 1;
}

/* WorldGenPumpkin */
static int feature_pumpkin(W *w, JRandom *rand, int x, int y, int z) {
    for (int i = 0; i < 64; i++) {
        int dx, dy, dz;
        rand_offset(rand, 8, 4, &dx, &dy, &dz);
        int px = x + dx, py = y + dy, pz = z + dz;
        if (!AIR(w, px, py, pz) || ID(w, px, py - 1, pz) != B_GRASS) continue;
        if (!gen_mat_replaceable(MAT(w, px, py, pz)) || !top_solid(G(w, px, py - 1, pz))) continue;
        int f = gr_int(rand, 4);
        SET(w, px, py, pz, LEG(B_PUMPKIN, H_INDEX[f]), 2);
    }
    return 1;
}

/* BlockCactus.canBlockStay */
static int cactus_can_stay(W *w, int x, int y, int z) {
    for (int i = 0; i < 4; i++) {
        GenMaterial m = MAT(w, x + HDX[i], y, z + HDZ[i]);
        if (gen_mat_solid(m) || m == M_LAVA) return 0;
    }
    int b = ID(w, x, y - 1, z);
    return b == B_CACTUS || (b == B_SAND && !gen_mat_liquid(MAT(w, x, y + 1, z)));
}

/* WorldGenCactus */
static int feature_cactus(W *w, JRandom *rand, int x, int y, int z) {
    for (int i = 0; i < 10; i++) {
        int dx, dy, dz;
        rand_offset(rand, 8, 4, &dx, &dy, &dz);
        int px = x + dx, py = y + dy, pz = z + dz;
        if (!AIR(w, px, py, pz)) continue;
        int r = gr_int(rand, 3) + 1;
        int h = 1 + gr_int(rand, r);
        for (int j = 0; j < h; j++) {
            if (!cactus_can_stay(w, px, py, pz)) continue;
            SET(w, px, py + j, pz, LEG(B_CACTUS, 0), 2);
        }
    }
    return 1;
}

/* WorldGenLiquids */
int feature_liquids(W *w, JRandom *rand, int x, int y, int z, int block_id) {
    if (ID(w, x, y + 1, z) != B_STONE) return 0;
    if (ID(w, x, y - 1, z) != B_STONE) return 0;
    uint16_t s = G(w, x, y, z);
    if (s != 0 && LEG_ID(s) != B_STONE) return 0;
    int stone = 0, air = 0;
    if (ID(w, x - 1, y, z) == B_STONE) stone++;
    if (ID(w, x + 1, y, z) == B_STONE) stone++;
    if (ID(w, x, y, z - 1) == B_STONE) stone++;
    if (ID(w, x, y, z + 1) == B_STONE) stone++;
    if (AIR(w, x - 1, y, z)) air++;
    if (AIR(w, x + 1, y, z)) air++;
    if (AIR(w, x, y, z - 1)) air++;
    if (AIR(w, x, y, z + 1)) air++;
    if (stone == 3 && air == 1) {
        SET(w, x, y, z, LEG(block_id, 0), 2);
        gw_immediate_liquid_tick(w, x, y, z, block_id, rand);
    }
    return 1;
}

/* WorldGenDoublePlant (type = BlockDoublePlant.EnumPlantType meta) */
static int double_plant_type;

static int feature_double_plant(W *w, JRandom *rand, int x, int y, int z) {
    int placed = 0;
    int nether = w->dimension == -1;
    for (int i = 0; i < 64; i++) {
        int dx, dy, dz;
        rand_offset(rand, 8, 4, &dx, &dy, &dz);
        int px = x + dx, py = y + dy, pz = z + dz;
        if (!AIR(w, px, py, pz) || (nether && py >= 254)) continue;
        if (!gen_mat_replaceable(MAT(w, px, py, pz)) || !bush_soil(ID(w, px, py - 1, pz)) || !AIR(w, px, py + 1, pz)) continue;
        SET(w, px, py, pz, LEG(B_DOUBLE_PLANT, double_plant_type), 2);
        SET(w, px, py + 1, pz, LEG(B_DOUBLE_PLANT, 8 | 2), 2);
        placed = 1;
    }
    return placed;
}

/* WorldGenMelon */
static int feature_melon(W *w, JRandom *rand, int x, int y, int z) {
    for (int i = 0; i < 64; i++) {
        int dx, dy, dz;
        rand_offset(rand, 8, 4, &dx, &dy, &dz);
        int px = x + dx, py = y + dy, pz = z + dz;
        if (!gen_mat_replaceable(MAT(w, px, py, pz)) || ID(w, px, py - 1, pz) != B_GRASS) continue;
        SET(w, px, py, pz, LEG(B_MELON_BLOCK, 0), 2);
    }
    return 1;
}

static int vine_exception(int id) {
    return (id >= 219 && id <= 234) || id == B_BEACON || id == B_CAULDRON || id == B_GLASS || id == B_STAINED_GLASS ||
           id == 33 || id == 29 || id == 34 || id == B_TRAPDOOR;
}

/* BlockVine.canAttachTo(pos, facing) with facing given as horizontal index (N,E,S,W) */
static int vine_can_attach(W *w, int x, int y, int z, int dir) {
    static const int face_of_dir[4] = {2, 5, 3, 4};
    int ox = x - HDX[dir], oz = z - HDZ[dir];
    uint16_t n = G(w, ox, y, oz);
    if (!(face_solid(n, face_of_dir[dir]) && !vine_exception(LEG_ID(n)))) return 0;
    uint16_t up = G(w, x, y + 1, z);
    int uid = LEG_ID(up);
    return uid == B_AIR || uid == B_VINE || (face_solid(up, 1) && !vine_exception(uid));
}

static const int VINE_META_NESW[4] = {4, 8, 1, 2};

/* WorldGenVines */
static int feature_vines(W *w, JRandom *rand, int x, int y, int z) {
    while (y < 128) {
        if (AIR(w, x, y, z)) {
            for (int i = 0; i < 4; i++) {
                if (!vine_can_attach(w, x, y, z, i)) continue;
                SET(w, x, y, z, LEG(B_VINE, VINE_META_NESW[i]), 2);
                break;
            }
        } else {
            int a = gr_int(rand, 4), b = gr_int(rand, 4), c = gr_int(rand, 4), d = gr_int(rand, 4);
            x += a - b;
            z += c - d;
        }
        y++;
    }
    return 1;
}

/* WorldGenBlockBlob (mossy cobblestone rocks, flags 4) */
static int feature_block_blob(W *w, JRandom *rand, int x, int y, int z, uint16_t block, int start_radius) {
    for (;;) {
        if (!(y > 3)) break;
        if (!AIR(w, x, y - 1, z)) {
            int b = ID(w, x, y - 1, z);
            if (b == B_GRASS || b == B_DIRT || b == B_STONE) break;
        }
        y--;
    }
    if (y <= 3) return 0;
    int n = start_radius;
    for (int i = 0; n >= 0 && i < 3; i++) {
        int a = n + gr_int(rand, 2);
        int b = n + gr_int(rand, 2);
        int c = n + gr_int(rand, 2);
        float f = (float)(a + b + c) * 0.333f + 0.5f;
        for (int dz = -c; dz <= c; dz++)
            for (int dy = -b; dy <= b; dy++)
                for (int dx = -a; dx <= a; dx++) {
                    double dist = (double)dx * (double)dx + (double)dy * (double)dy + (double)dz * (double)dz;
                    if (!(dist <= (double)(f * f))) continue;
                    SET(w, x + dx, y + dy, z + dz, block, 4);
                }
        int r1 = gr_int(rand, 2 + n * 2);
        int r2 = gr_int(rand, 2);
        int r3 = gr_int(rand, 2 + n * 2);
        x += -(n + 1) + r1;
        y += 0 - r2;
        z += -(n + 1) + r3;
    }
    return 1;
}

/* WorldGenIcePath */
static int feature_ice_path(W *w, JRandom *rand, int x, int y, int z, int width) {
    while (AIR(w, x, y, z) && y > 2) y--;
    if (ID(w, x, y, z) != B_SNOW) return 0;
    int r = gr_int(rand, width - 2) + 2;
    for (int i = x - r; i <= x + r; i++)
        for (int j = z - r; j <= z + r; j++) {
            int dx = i - x, dz = j - z;
            if (dx * dx + dz * dz > r * r) continue;
            for (int k = y - 1; k <= y + 1; k++) {
                int id = ID(w, i, k, j);
                if (id != B_DIRT && id != B_SNOW && id != B_ICE) continue;
                SET(w, i, k, j, LEG(B_PACKED_ICE, 0), 2);
            }
        }
    return 1;
}

static int ice_spike_replaceable(uint16_t s) {
    int id = LEG_ID(s);
    return s == 0 || id == B_DIRT || id == B_SNOW || id == B_ICE;
}

/* WorldGenIceSpike */
static int feature_ice_spike(W *w, JRandom *rand, int x, int y, int z) {
    while (AIR(w, x, y, z) && y > 2) y--;
    if (ID(w, x, y, z) != B_SNOW) return 0;
    y += gr_int(rand, 4);
    int height = gr_int(rand, 4) + 7;
    int radius = height / 4 + gr_int(rand, 2);
    if (radius > 1 && gr_int(rand, 60) == 0) y += 10 + gr_int(rand, 30);
    for (int n2 = 0; n2 < height; n2++) {
        float f = (1.0f - (float)n2 / (float)height) * (float)radius;
        int n = jd2i(f);
        if (f > (float)n) n++;
        for (int i = -n; i <= n; i++) {
            float f2 = (float)iabs(i) - 0.25f;
            for (int j = -n; j <= n; j++) {
                float f3 = (float)iabs(j) - 0.25f;
                if ((i != 0 || j != 0) && f2 * f2 + f3 * f3 > f * f) continue;
                if ((i == -n || i == n || j == -n || j == n) && gr_float(rand) > 0.75f) continue;
                if (ice_spike_replaceable(G(w, x + i, y + n2, z + j))) SET(w, x + i, y + n2, z + j, LEG(B_PACKED_ICE, 0), 2);
                if (n2 == 0 || n <= 1) continue;
                if (!ice_spike_replaceable(G(w, x + i, y - n2, z + j))) continue;
                SET(w, x + i, y - n2, z + j, LEG(B_PACKED_ICE, 0), 2);
            }
        }
    }
    int r = radius - 1;
    if (r < 0) r = 0;
    else if (r > 1) r = 1;
    for (int i = -r; i <= r; i++) {
        for (int j = -r; j <= r; j++) {
            int py = y - 1;
            int cnt = 50;
            if (iabs(i) == 1 && iabs(j) == 1) cnt = gr_int(rand, 5);
            while (py > 50) {
                uint16_t s = G(w, x + i, py, z + j);
                if (!(ice_spike_replaceable(s) || LEG_ID(s) == B_PACKED_ICE)) break;
                SET(w, x + i, py, z + j, LEG(B_PACKED_ICE, 0), 2);
                py--;
                if (--cnt > 0) continue;
                py -= gr_int(rand, 5) + 1;
                cnt = gr_int(rand, 5);
            }
        }
    }
    return 1;
}

/* WorldGenDesertWells */
static int feature_desert_well(W *w, JRandom *rand, int x, int y, int z) {
    (void)rand;
    while (AIR(w, x, y, z) && y > 2) y--;
    if (G(w, x, y, z) != LEG(B_SAND, 0)) return 0;
    for (int i = -2; i <= 2; i++)
        for (int j = -2; j <= 2; j++)
            if (AIR(w, x + i, y - 1, z + j) && AIR(w, x + i, y - 2, z + j)) return 0;
    uint16_t sandstone = LEG(B_SANDSTONE, 0), slab = LEG(B_STONE_SLAB, 1), water = LEG(B_FLOWING_WATER, 0);
    for (int dy = -1; dy <= 0; dy++)
        for (int i = -2; i <= 2; i++)
            for (int j = -2; j <= 2; j++) SET(w, x + i, y + dy, z + j, sandstone, 2);
    SET(w, x, y, z, water, 2);
    for (int i = 0; i < 4; i++) SET(w, x + HDX[i], y, z + HDZ[i], water, 2);
    for (int i = -2; i <= 2; i++)
        for (int j = -2; j <= 2; j++)
            if (i == -2 || i == 2 || j == -2 || j == 2) SET(w, x + i, y + 1, z + j, sandstone, 2);
    SET(w, x + 2, y + 1, z, slab, 2);
    SET(w, x - 2, y + 1, z, slab, 2);
    SET(w, x, y + 1, z + 2, slab, 2);
    SET(w, x, y + 1, z - 2, slab, 2);
    for (int i = -1; i <= 1; i++)
        for (int j = -1; j <= 1; j++) SET(w, x + i, y + 4, z + j, (i == 0 && j == 0) ? sandstone : slab, 2);
    for (int i = 1; i <= 3; i++) {
        SET(w, x - 1, y + i, z - 1, sandstone, 2);
        SET(w, x - 1, y + i, z + 1, sandstone, 2);
        SET(w, x + 1, y + i, z - 1, sandstone, 2);
        SET(w, x + 1, y + i, z + 1, sandstone, 2);
    }
    return 1;
}

/* ================================================================== trees */
enum {
    TREE_OAK, TREE_BIG, TREE_BIRCH, TREE_SUPER_BIRCH, TREE_TAIGA1, TREE_TAIGA2, TREE_SWAMP, TREE_JUNGLE_SHRUB, TREE_MEGA_JUNGLE,
    TREE_MEGA_PINE, TREE_MEGA_SPRUCE, TREE_SAVANNA, TREE_CANOPY, TREE_JUNGLE, TREE_BIG_MUSHROOM
};

#define OAK_LOG LEG(B_LOG, 0)
#define OAK_LEAF LEG(B_LEAVES, 0)
#define SPRUCE_LOG LEG(B_LOG, 1)
#define SPRUCE_LEAF LEG(B_LEAVES, 1)
#define BIRCH_LOG LEG(B_LOG, 2)
#define BIRCH_LEAF LEG(B_LEAVES, 2)
#define JUNGLE_LOG LEG(B_LOG, 3)
#define JUNGLE_LEAF LEG(B_LEAVES, 3)
#define ACACIA_LOG LEG(B_LOG2, 0)
#define ACACIA_LEAF LEG(B_LEAVES2, 0)
#define DARK_OAK_LOG LEG(B_LOG2, 1)
#define DARK_OAK_LEAF LEG(B_LEAVES2, 1)

/* WorldGenAbstractTree.isReplaceable: canGrowInto, and Forge's isAir / isLeaves (the material, here) / isWood */
static int can_grow_into(int id) {
    GenMaterial m = gen_material(id);
    return m == M_AIR || m == M_LEAVES || id == B_GRASS || id == B_DIRT || id == B_LOG || id == B_LOG2 || id == B_SAPLING || id == B_VINE ||
           gen_is_wood(id);
}
static void set_dirt_at(W *w, int x, int y, int z) {
    if (ID(w, x, y, z) != B_DIRT) SET(w, x, y, z, LEG(B_DIRT, 0), 2);
}
static int air_or_leaves(GenMaterial m) { return m == M_AIR || m == M_LEAVES; }

/* WorldGenTrees (also WorldGenShrub's parent) */
static int tree_oak(W *w, JRandom *rand, int x, int y, int z, int min_height, uint16_t wood, uint16_t leaves, int vines) {
    int h = gr_int(rand, 3) + min_height;
    int ok = 1;
    if (y < 1 || y + h + 1 > 256) return 0;
    for (int i = y; i <= y + 1 + h; i++) {
        int r = 1;
        if (i == y) r = 0;
        if (i >= y + 1 + h - 2) r = 2;
        for (int a = x - r; a <= x + r && ok; a++)
            for (int b = z - r; b <= z + r && ok; b++) {
                if (i >= 0 && i < 256) {
                    if (!can_grow_into(ID(w, a, i, b))) ok = 0;
                } else ok = 0;
            }
    }
    if (!ok) return 0;
    int below = ID(w, x, y - 1, z);
    if ((below != B_GRASS && below != B_DIRT && below != B_FARMLAND) || y >= 256 - h - 1) return 0;
    set_dirt_at(w, x, y - 1, z);
    for (int yy = y - 3 + h; yy <= y + h; yy++) {
        int n4 = yy - (y + h);
        int r = 1 - n4 / 2;
        for (int a = x - r; a <= x + r; a++) {
            int dx = a - x;
            for (int b = z - r; b <= z + r; b++) {
                int dz = b - z;
                if (iabs(dx) == r && iabs(dz) == r && (gr_int(rand, 2) == 0 || n4 == 0)) continue;
                GenMaterial m = MAT(w, a, yy, b);
                if (m != M_AIR && m != M_LEAVES && m != M_VINE) continue;
                SET(w, a, yy, b, leaves, 2);
            }
        }
    }
    for (int i = 0; i < h; i++) {
        GenMaterial m = MAT(w, x, y + i, z);
        if (m != M_AIR && m != M_LEAVES && m != M_VINE) continue;
        SET(w, x, y + i, z, wood, 2);
        if (!vines || i <= 0) continue;
        if (gr_int(rand, 3) > 0 && AIR(w, x - 1, y + i, z)) SET(w, x - 1, y + i, z, LEG(B_VINE, 8), 2);
        if (gr_int(rand, 3) > 0 && AIR(w, x + 1, y + i, z)) SET(w, x + 1, y + i, z, LEG(B_VINE, 2), 2);
        if (gr_int(rand, 3) > 0 && AIR(w, x, y + i, z - 1)) SET(w, x, y + i, z - 1, LEG(B_VINE, 1), 2);
        if (gr_int(rand, 3) > 0 && AIR(w, x, y + i, z + 1)) SET(w, x, y + i, z + 1, LEG(B_VINE, 4), 2);
    }
    if (vines) {
        for (int yy = y - 3 + h; yy <= y + h; yy++) {
            int n9 = yy - (y + h);
            int r = 2 - n9 / 2;
            for (int a = x - r; a <= x + r; a++)
                for (int b = z - r; b <= z + r; b++) {
                    if (MAT(w, a, yy, b) != M_LEAVES) continue;
                    static const int vdx[4] = {-1, 1, 0, 0}, vdz[4] = {0, 0, -1, 1}, vmeta[4] = {8, 2, 1, 4};
                    for (int k = 0; k < 4; k++) {
                        if (gr_int(rand, 4) != 0 || MAT(w, a + vdx[k], yy, b + vdz[k]) != M_AIR) continue;
                        /* addHangingVine */
                        int vx = a + vdx[k], vz = b + vdz[k], vy = yy;
                        uint16_t v = LEG(B_VINE, vmeta[k]);
                        SET(w, vx, vy, vz, v, 2);
                        vy--;
                        for (int n = 4; MAT(w, vx, vy, vz) == M_AIR && n > 0; --n) {
                            SET(w, vx, vy, vz, v, 2);
                            vy--;
                        }
                    }
                }
        }
        if (gr_int(rand, 5) == 0 && h > 5) {
            for (int n5 = 0; n5 < 2; n5++)
                for (int f = 0; f < 4; f++) {
                    if (gr_int(rand, 4 - n5) != 0) continue;
                    int opp = (f + 2) % 4;
                    int age = gr_int(rand, 3);
                    SET(w, x + HDX[opp], y + h - 5 + n5, z + HDZ[opp], LEG(B_COCOA, H_INDEX[f] | (age << 2)), 2);
                }
        }
    }
    return 1;
}

/* WorldGenShrub */
static int tree_shrub(W *w, JRandom *rand, int x, int y, int z, uint16_t wood, uint16_t leaves) {
    for (;;) {
        GenMaterial m = MAT(w, x, y, z);
        if (!((m == M_AIR || m == M_LEAVES) && y > 0)) break;
        y--;
    }
    int id = ID(w, x, y, z);
    if (id == B_DIRT || id == B_GRASS) {
        y++;
        SET(w, x, y, z, wood, 2);
        for (int i = y; i <= y + 2; i++) {
            int r = 2 - (i - y);
            for (int a = x - r; a <= x + r; a++) {
                int dx = a - x;
                for (int b = z - r; b <= z + r; b++) {
                    int dz = b - z;
                    if (iabs(dx) == r && iabs(dz) == r && gr_int(rand, 2) == 0) continue;
                    GenMaterial m = MAT(w, a, i, b);
                    if (m != M_AIR && m != M_LEAVES) continue;
                    SET(w, a, i, b, leaves, 2);
                }
            }
        }
    }
    return 1;
}

/* WorldGenBirchTree */
static int tree_birch(W *w, JRandom *rand, int x, int y, int z, int extra) {
    int h = gr_int(rand, 3) + 5;
    if (extra) h += gr_int(rand, 7);
    int ok = 1;
    if (y < 1 || y + h + 1 > 256) return 0;
    for (int i = y; i <= y + 1 + h; i++) {
        int r = 1;
        if (i == y) r = 0;
        if (i >= y + 1 + h - 2) r = 2;
        for (int a = x - r; a <= x + r && ok; a++)
            for (int b = z - r; b <= z + r && ok; b++) {
                if (i >= 0 && i < 256) {
                    if (!can_grow_into(ID(w, a, i, b))) ok = 0;
                } else ok = 0;
            }
    }
    if (!ok) return 0;
    int below = ID(w, x, y - 1, z);
    if ((below != B_GRASS && below != B_DIRT && below != B_FARMLAND) || y >= 256 - h - 1) return 0;
    set_dirt_at(w, x, y - 1, z);
    for (int yy = y - 3 + h; yy <= y + h; yy++) {
        int n5 = yy - (y + h);
        int r = 1 - n5 / 2;
        for (int a = x - r; a <= x + r; a++) {
            int dx = a - x;
            for (int b = z - r; b <= z + r; b++) {
                int dz = b - z;
                if (iabs(dx) == r && iabs(dz) == r && (gr_int(rand, 2) == 0 || n5 == 0)) continue;
                if (!air_or_leaves(MAT(w, a, yy, b))) continue;
                SET(w, a, yy, b, BIRCH_LEAF, 2);
            }
        }
    }
    for (int i = 0; i < h; i++) {
        if (!air_or_leaves(MAT(w, x, y + i, z))) continue;
        SET(w, x, y + i, z, BIRCH_LOG, 2);
    }
    return 1;
}

/* WorldGenTaiga1 (pine) */
static int tree_taiga1(W *w, JRandom *rand, int x, int y, int z) {
    int h = gr_int(rand, 5) + 7;
    int n6 = h - gr_int(rand, 2) - 3;
    int n7 = h - n6;
    int n8 = 1 + gr_int(rand, n7 + 1);
    if (y < 1 || y + h + 1 > 256) return 0;
    int ok = 1;
    for (int i = y; i <= y + 1 + h && ok; i++) {
        int r = i - y < n6 ? 0 : n8;
        for (int a = x - r; a <= x + r && ok; a++)
            for (int b = z - r; b <= z + r && ok; b++) {
                if (i >= 0 && i < 256) {
                    if (!can_grow_into(ID(w, a, i, b))) ok = 0;
                } else ok = 0;
            }
    }
    if (!ok) return 0;
    int below = ID(w, x, y - 1, z);
    if ((below != B_GRASS && below != B_DIRT) || y >= 256 - h - 1) return 0;
    set_dirt_at(w, x, y - 1, z);
    int r = 0;
    for (int yy = y + h; yy >= y + n6; yy--) {
        for (int a = x - r; a <= x + r; a++) {
            int dx = a - x;
            for (int b = z - r; b <= z + r; b++) {
                int dz = b - z;
                if ((iabs(dx) == r && iabs(dz) == r && r > 0) || full_block(ID(w, a, yy, b))) continue;
                SET(w, a, yy, b, SPRUCE_LEAF, 2);
            }
        }
        if (r >= 1 && yy == y + n6 + 1) {
            --r;
            continue;
        }
        if (r >= n8) continue;
        ++r;
    }
    for (int i = 0; i < h - 1; i++) {
        if (!air_or_leaves(MAT(w, x, y + i, z))) continue;
        SET(w, x, y + i, z, SPRUCE_LOG, 2);
    }
    return 1;
}

/* WorldGenTaiga2 (spruce) */
static int tree_taiga2(W *w, JRandom *rand, int x, int y, int z) {
    int h = gr_int(rand, 4) + 6;
    int n5 = 1 + gr_int(rand, 2);
    int n6 = h - n5;
    int n7 = 2 + gr_int(rand, 2);
    int ok = 1;
    if (y < 1 || y + h + 1 > 256) return 0;
    for (int i = y; i <= y + 1 + h && ok; i++) {
        int r = i - y < n5 ? 0 : n7;
        for (int a = x - r; a <= x + r && ok; a++)
            for (int b = z - r; b <= z + r && ok; b++) {
                if (i >= 0 && i < 256) {
                    if (!air_or_leaves(MAT(w, a, i, b))) ok = 0;
                } else ok = 0;
            }
    }
    if (!ok) return 0;
    int below = ID(w, x, y - 1, z);
    if ((below != B_GRASS && below != B_DIRT && below != B_FARMLAND) || y >= 256 - h - 1) return 0;
    set_dirt_at(w, x, y - 1, z);
    int r = gr_int(rand, 2);
    int n8 = 1, n2 = 0;
    for (int n = 0; n <= n6; n++) {
        int yy = y + h - n;
        for (int a = x - r; a <= x + r; a++) {
            int dx = a - x;
            for (int b = z - r; b <= z + r; b++) {
                int dz = b - z;
                if ((iabs(dx) == r && iabs(dz) == r && r > 0) || full_block(ID(w, a, yy, b))) continue;
                SET(w, a, yy, b, SPRUCE_LEAF, 2);
            }
        }
        if (r >= n8) {
            r = n2;
            n2 = 1;
            if (++n8 <= n7) continue;
            n8 = n7;
            continue;
        }
        ++r;
    }
    int top = gr_int(rand, 3);
    for (int i = 0; i < h - top; i++) {
        if (!air_or_leaves(MAT(w, x, y + i, z))) continue;
        SET(w, x, y + i, z, SPRUCE_LOG, 2);
    }
    return 1;
}

/* WorldGenSwamp */
static int tree_swamp(W *w, JRandom *rand, int x, int y, int z) {
    int h = gr_int(rand, 4) + 5;
    while (MAT(w, x, y - 1, z) == M_WATER) y--;
    int ok = 1;
    if (y < 1 || y + h + 1 > 256) return 0;
    for (int i = y; i <= y + 1 + h; i++) {
        int r = 1;
        if (i == y) r = 0;
        if (i >= y + 1 + h - 2) r = 3;
        for (int a = x - r; a <= x + r && ok; a++)
            for (int b = z - r; b <= z + r && ok; b++) {
                if (i >= 0 && i < 256) {
                    uint16_t s = G(w, a, i, b);
                    GenMaterial m = gen_material(LEG_ID(s));
                    if (m == M_AIR || m == M_LEAVES) continue;
                    if (LEG_ID(s) == B_WATER || LEG_ID(s) == B_FLOWING_WATER) {
                        if (i > y) ok = 0;
                        continue;
                    }
                    ok = 0;
                } else ok = 0;
            }
    }
    if (!ok) return 0;
    int below = ID(w, x, y - 1, z);
    if ((below != B_GRASS && below != B_DIRT) || y >= 256 - h - 1) return 0;
    set_dirt_at(w, x, y - 1, z);
    for (int yy = y - 3 + h; yy <= y + h; yy++) {
        int n5 = yy - (y + h);
        int r = 2 - n5 / 2;
        for (int a = x - r; a <= x + r; a++) {
            int dx = a - x;
            for (int b = z - r; b <= z + r; b++) {
                int dz = b - z;
                if ((iabs(dx) == r && iabs(dz) == r && (gr_int(rand, 2) == 0 || n5 == 0)) || full_block(ID(w, a, yy, b))) continue;
                SET(w, a, yy, b, OAK_LEAF, 2);
            }
        }
    }
    for (int i = 0; i < h; i++) {
        uint16_t s = G(w, x, y + i, z);
        GenMaterial m = gen_material(LEG_ID(s));
        if (m != M_AIR && m != M_LEAVES && LEG_ID(s) != B_FLOWING_WATER && LEG_ID(s) != B_WATER) continue;
        SET(w, x, y + i, z, OAK_LOG, 2);
    }
    for (int yy = y - 3 + h; yy <= y + h; yy++) {
        int n8 = yy - (y + h);
        int r = 2 - n8 / 2;
        for (int a = x - r; a <= x + r; a++)
            for (int b = z - r; b <= z + r; b++) {
                if (MAT(w, a, yy, b) != M_LEAVES) continue;
                static const int vdx[4] = {-1, 1, 0, 0}, vdz[4] = {0, 0, -1, 1}, vmeta[4] = {8, 2, 1, 4};
                for (int k = 0; k < 4; k++) {
                    if (gr_int(rand, 4) != 0 || MAT(w, a + vdx[k], yy, b + vdz[k]) != M_AIR) continue;
                    int vx = a + vdx[k], vz = b + vdz[k], vy = yy;
                    uint16_t v = LEG(B_VINE, vmeta[k]);
                    SET(w, vx, vy, vz, v, 2);
                    vy--;
                    for (int n = 4; MAT(w, vx, vy, vz) == M_AIR && n > 0; --n) {
                        SET(w, vx, vy, vz, v, 2);
                        vy--;
                    }
                }
            }
    }
    return 1;
}

/* ---- WorldGenBigTree (the single static Biome.BIG_TREE_FEATURE instance, including its persistent fields) ---- */
typedef struct { int x, y, z, branch_base; } Foliage;
static struct {
    JRandom rand;
    int bx, by, bz;
    int height_limit, height;
    int leaf_distance_limit;
    Foliage *foliage;
    int foliage_count, foliage_cap;
    int initialized;
} BT;

static void bt_init(void) {
    if (BT.initialized) return;
    BT.initialized = 1;
    BT.leaf_distance_limit = 4;
}

static int bt_greatest(int dx, int dy, int dz) {
    int a = iabs(dx), b = iabs(dy), c = iabs(dz);
    if (c > a && c > b) return c;
    if (b > a) return b;
    return a;
}

static int bt_check_line(W *w, int x0, int y0, int z0, int x1, int y1, int z1) {
    int dx = x1 - x0, dy = y1 - y0, dz = z1 - z0;
    int n = bt_greatest(dx, dy, dz);
    if (n == 0) return -1;
    float f = (float)dx / (float)n, f2 = (float)dy / (float)n, f3 = (float)dz / (float)n;
    for (int i = 0; i <= n; i++) {
        int px = mh_floor((double)x0 + (double)(0.5f + (float)i * f));
        int py = mh_floor((double)y0 + (double)(0.5f + (float)i * f2));
        int pz = mh_floor((double)z0 + (double)(0.5f + (float)i * f3));
        if (!can_grow_into(ID(w, px, py, pz))) return i;
    }
    return -1;
}

static float bt_layer_size(int n) {
    if ((float)n < (float)BT.height_limit * 0.3f) return -1.0f;
    float f = (float)BT.height_limit / 2.0f;
    float f2 = f - (float)n;
    float f3 = (float)sqrt((double)(f * f - f2 * f2));
    if (f2 == 0.0f) f3 = f;
    else if (fabsf(f2) >= f) return 0.0f;
    return f3 * 0.5f;
}

static void bt_add_foliage(int x, int y, int z, int base) {
    if (BT.foliage_count == BT.foliage_cap) {
        BT.foliage_cap = BT.foliage_cap ? BT.foliage_cap * 2 : 32;
        BT.foliage = xrealloc(BT.foliage, sizeof(Foliage) * (size_t)BT.foliage_cap);
    }
    Foliage f = {x, y, z, base};
    BT.foliage[BT.foliage_count++] = f;
}

static void bt_limb(W *w, int x0, int y0, int z0, int x1, int y1, int z1) {
    int dx = x1 - x0, dy = y1 - y0, dz = z1 - z0;
    int n = bt_greatest(dx, dy, dz);
    float f = (float)dx / (float)n, f2 = (float)dy / (float)n, f3 = (float)dz / (float)n;
    for (int i = 0; i <= n; i++) {
        int px = mh_floor((double)x0 + (double)(0.5f + (float)i * f));
        int py = mh_floor((double)y0 + (double)(0.5f + (float)i * f2));
        int pz = mh_floor((double)z0 + (double)(0.5f + (float)i * f3));
        int ax = iabs(px - x0), az = iabs(pz - z0);
        int mx = ax > az ? ax : az;
        int meta = 0;
        if (mx > 0) {
            if (ax == mx) meta = 4;
            else if (az == mx) meta = 8;
        }
        SET(w, px, py, pz, LEG(B_LOG, meta), 2);
    }
}

static int tree_big(W *w, JRandom *rand, int x, int y, int z) {
    bt_init();
    BT.bx = x; BT.by = y; BT.bz = z;
    jr_seed(&BT.rand, gr_long(rand));
    if (BT.height_limit == 0) BT.height_limit = 5 + gr_int(&BT.rand, 12);
    /* validTreeLocation */
    {
        int b = ID(w, BT.bx, BT.by - 1, BT.bz);
        if (b != B_DIRT && b != B_GRASS && b != B_FARMLAND) return 0;
        int n = bt_check_line(w, BT.bx, BT.by, BT.bz, BT.bx, BT.by + BT.height_limit - 1, BT.bz);
        if (n != -1) {
            if (n < 6) return 0;
            BT.height_limit = n;
        }
    }
    /* generateLeafNodeList */
    BT.height = jd2i((double)BT.height_limit * 0.618);
    if (BT.height >= BT.height_limit) BT.height = BT.height_limit - 1;
    {
        double v = (double)BT.height_limit / 13.0;
        int per = jd2i(1.382 + v * v);
        if (per < 1) per = 1;
        int top = BT.by + BT.height;
        BT.foliage_count = 0;
        /* the first node is basePos.up(heightLimit - leafDistanceLimit), the loop's starting layer (the bytecode
         * stores that before the add), with the trunk top as its branch base */
        bt_add_foliage(BT.bx, BT.by + BT.height_limit - BT.leaf_distance_limit, BT.bz, top);
        for (int n = BT.height_limit - BT.leaf_distance_limit; n >= 0; --n) {
            float f = bt_layer_size(n);
            if (f < 0.0f) continue;
            for (int i = 0; i < per; i++) {
                double d3 = 1.0 * (double)f * ((double)gr_float(&BT.rand) + 0.328);
                double d2 = (double)(gr_float(&BT.rand) * 2.0f) * M_PI;
                double d4 = d3 * sin(d2) + 0.5;
                double d = d3 * cos(d2) + 0.5;
                int px = mh_floor((double)BT.bx + d4), py = mh_floor((double)BT.by + (double)(n - 1)), pz = mh_floor((double)BT.bz + d);
                if (bt_check_line(w, px, py, pz, px, py + BT.leaf_distance_limit, pz) != -1) continue;
                int dx = BT.bx - px, dz = BT.bz - pz;
                double d5 = (double)py - sqrt((double)(dx * dx + dz * dz)) * 0.381;
                int n6 = d5 > (double)top ? top : jd2i(d5);
                if (bt_check_line(w, BT.bx, n6, BT.bz, px, py, pz) != -1) continue;
                bt_add_foliage(px, py, pz, n6);
            }
        }
    }
    /* generateLeaves */
    for (int k = 0; k < BT.foliage_count; k++) {
        Foliage fc = BT.foliage[k];
        for (int i = 0; i < BT.leaf_distance_limit; i++) {
            float size = (i < 0 || i >= BT.leaf_distance_limit) ? -1.0f : (i == 0 || i == BT.leaf_distance_limit - 1) ? 2.0f : 3.0f;
            int n = jd2i((double)size + 0.618);
            for (int a = -n; a <= n; a++)
                for (int b = -n; b <= n; b++) {
                    double da = (double)iabs(a) + 0.5, db = (double)iabs(b) + 0.5;
                    if (!(da * da + db * db <= (double)(size * size))) continue;
                    int px = fc.x + a, py = fc.y + i, pz = fc.z + b;
                    if (!air_or_leaves(MAT(w, px, py, pz))) continue;
                    SET(w, px, py, pz, LEG(B_LEAVES, 0), 2);
                }
        }
    }
    /* generateTrunk (trunkSize 1) */
    bt_limb(w, BT.bx, BT.by, BT.bz, BT.bx, BT.by + BT.height, BT.bz);
    /* generateLeafNodeBases */
    for (int k = 0; k < BT.foliage_count; k++) {
        Foliage fc = BT.foliage[k];
        int n = fc.branch_base;
        if ((BT.bx == fc.x && n == fc.y && BT.bz == fc.z) || !((double)(n - BT.by) >= (double)BT.height_limit * 0.2)) continue;
        bt_limb(w, BT.bx, n, BT.bz, fc.x, fc.y, fc.z);
    }
    return 1;
}

/* ---- WorldGenHugeTrees family ---- */
static int huge_space_at(W *w, int x, int y, int z, int h) {
    int ok = 1;
    if (y < 1 || y + h + 1 > 256) return 0;
    for (int i = 0; i <= 1 + h; i++) {
        int r = 2;
        if (i == 0) r = 1;
        else if (i >= 1 + h - 2) r = 2;
        for (int a = -r; a <= r && ok; a++)
            for (int b = -r; b <= r && ok; b++) {
                if (y + i >= 0 && y + i < 256 && can_grow_into(ID(w, x + a, y + i, z + b))) continue;
                ok = 0;
            }
    }
    return ok;
}

static int huge_ensure_growable(W *w, int x, int y, int z, int h) {
    if (!huge_space_at(w, x, y, z, h)) return 0;
    int b = ID(w, x, y - 1, z);
    if ((b != B_GRASS && b != B_DIRT) || y < 2) return 0;
    set_dirt_at(w, x, y - 1, z);
    set_dirt_at(w, x + 1, y - 1, z);
    set_dirt_at(w, x, y - 1, z + 1);
    set_dirt_at(w, x + 1, y - 1, z + 1);
    return 1;
}

static void huge_leaves_strict(W *w, int x, int y, int z, int r, uint16_t leaves) {
    int r2 = r * r;
    for (int i = -r; i <= r + 1; i++)
        for (int j = -r; j <= r + 1; j++) {
            int a = i - 1, b = j - 1;
            if (i * i + j * j > r2 && a * a + b * b > r2 && i * i + b * b > r2 && a * a + j * j > r2) continue;
            if (!air_or_leaves(MAT(w, x + i, y, z + j))) continue;
            SET(w, x + i, y, z + j, leaves, 2);
        }
}

static void huge_leaves(W *w, int x, int y, int z, int r, uint16_t leaves) {
    int r2 = r * r;
    for (int i = -r; i <= r; i++)
        for (int j = -r; j <= r; j++) {
            if (i * i + j * j > r2) continue;
            if (!air_or_leaves(MAT(w, x + i, y, z + j))) continue;
            SET(w, x + i, y, z + j, leaves, 2);
        }
}

static int huge_height(JRandom *rand, int base, int extra) {
    int h = gr_int(rand, 3) + base;
    if (extra > 1) h += gr_int(rand, extra);
    return h;
}

static void mj_vine(W *w, JRandom *rand, int x, int y, int z, int meta) {
    if (gr_int(rand, 3) > 0 && AIR(w, x, y, z)) SET(w, x, y, z, LEG(B_VINE, meta), 2);
}

/* WorldGenMegaJungle(false, 10, 20, jungle log, jungle leaf) */
static int tree_mega_jungle(W *w, JRandom *rand, int x, int y, int z) {
    const uint16_t wood = JUNGLE_LOG, leaves = JUNGLE_LEAF;
    int h = huge_height(rand, 10, 20);
    if (!huge_ensure_growable(w, x, y, z, h)) return 0;
    for (int i = -2; i <= 0; i++) huge_leaves_strict(w, x, y + h + i, z, 2 + 1 - i, leaves);
    for (int i = y + h - 2 - gr_int(rand, 4); i > y + h / 2;) {
        float f = gr_float(rand) * 6.2831855f;
        int n3 = x + jd2i((double)(0.5f + mh_cos(f) * 4.0f));
        int n4 = z + jd2i((double)(0.5f + mh_sin(f) * 4.0f));
        for (int n2 = 0; n2 < 5; n2++) {
            n3 = x + jd2i((double)(1.5f + mh_cos(f) * (float)n2));
            n4 = z + jd2i((double)(1.5f + mh_sin(f) * (float)n2));
            SET(w, n3, i - 3 + n2 / 2, n4, wood, 2);
        }
        int n2 = 1 + gr_int(rand, 2);
        for (int j = i - n2; j <= i; j++) huge_leaves(w, n3, j, n4, 1 - (j - i), leaves);
        i -= 2 + gr_int(rand, 4);
    }
    for (int i = 0; i < h; i++) {
        int py = y + i;
        if (can_grow_into(ID(w, x, py, z))) {
            SET(w, x, py, z, wood, 2);
            if (i > 0) {
                mj_vine(w, rand, x - 1, py, z, 8);
                mj_vine(w, rand, x, py, z - 1, 1);
            }
        }
        if (i >= h - 1) continue;
        if (can_grow_into(ID(w, x + 1, py, z))) {
            SET(w, x + 1, py, z, wood, 2);
            if (i > 0) {
                mj_vine(w, rand, x + 2, py, z, 2);
                mj_vine(w, rand, x + 1, py, z - 1, 1);
            }
        }
        if (can_grow_into(ID(w, x + 1, py, z + 1))) {
            SET(w, x + 1, py, z + 1, wood, 2);
            if (i > 0) {
                mj_vine(w, rand, x + 2, py, z + 1, 2);
                mj_vine(w, rand, x + 1, py, z + 2, 4);
            }
        }
        if (!can_grow_into(ID(w, x, py, z + 1))) continue;
        SET(w, x, py, z + 1, wood, 2);
        if (i <= 0) continue;
        mj_vine(w, rand, x - 1, py, z + 1, 8);
        mj_vine(w, rand, x, py, z + 2, 4);
    }
    return 1;
}

/* WorldGenMegaPineTree(false, useBaseHeight) */
static int tree_mega_pine(W *w, JRandom *rand, int x, int y, int z, int use_base_height) {
    int h = huge_height(rand, 13, 15);
    if (!huge_ensure_growable(w, x, y, z, h)) return 0;
    {
        int top = y + h;
        int n5 = gr_int(rand, 5) + (use_base_height ? 13 : 3);
        int n6 = 0;
        for (int i = top - n5; i <= top; i++) {
            int n7 = top - i;
            float fv = (float)n7 / (float)n5 * 3.5f;
            int fl = jd2i((double)fv);
            if (fv < (float)fl) fl--;
            int n8 = 0 + fl;
            huge_leaves_strict(w, x, i, z, n8 + ((n7 > 0 && n8 == n6 && (i & 1) == 0) ? 1 : 0), SPRUCE_LEAF);
            n6 = n8;
        }
    }
    for (int i = 0; i < h; i++) {
        if (air_or_leaves(MAT(w, x, y + i, z))) SET(w, x, y + i, z, SPRUCE_LOG, 2);
        if (i >= h - 1) continue;
        if (air_or_leaves(MAT(w, x + 1, y + i, z))) SET(w, x + 1, y + i, z, SPRUCE_LOG, 2);
        if (air_or_leaves(MAT(w, x + 1, y + i, z + 1))) SET(w, x + 1, y + i, z + 1, SPRUCE_LOG, 2);
        if (!air_or_leaves(MAT(w, x, y + i, z + 1))) continue;
        SET(w, x, y + i, z + 1, SPRUCE_LOG, 2);
    }
    return 1;
}

static void podzol_at(W *w, int x, int y, int z) {
    for (int i = 2; i >= -3; --i) {
        uint16_t s = G(w, x, y + i, z);
        int id = LEG_ID(s);
        if (id == B_GRASS || id == B_DIRT) {
            SET(w, x, y + i, z, LEG(B_DIRT, 2), 2);
            break;
        }
        if (s != 0 && i < 0) break;
    }
}

static void podzol_circle(W *w, int x, int y, int z) {
    for (int i = -2; i <= 2; i++)
        for (int j = -2; j <= 2; j++) {
            if (iabs(i) == 2 && iabs(j) == 2) continue;
            podzol_at(w, x + i, y, z + j);
        }
}

/* WorldGenMegaPineTree.generateSaplings */
static void mega_pine_saplings(W *w, JRandom *rand, int x, int y, int z) {
    podzol_circle(w, x - 1, y, z - 1);
    podzol_circle(w, x + 2, y, z - 1);
    podzol_circle(w, x - 1, y, z + 2);
    podzol_circle(w, x + 2, y, z + 2);
    for (int i = 0; i < 5; i++) {
        int n = gr_int(rand, 64);
        int a = n % 8, b = n / 8;
        if (a != 0 && a != 7 && b != 0 && b != 7) continue;
        podzol_circle(w, x - 3 + a, y, z - 3 + b);
    }
}

/* WorldGenSavannaTree */
static void savanna_leaf(W *w, int x, int y, int z) {
    if (air_or_leaves(MAT(w, x, y, z))) SET(w, x, y, z, ACACIA_LEAF, 2);
}

static int tree_savanna(W *w, JRandom *rand, int x, int y, int z) {
    int a0 = gr_int(rand, 3);
    int h = a0 + gr_int(rand, 3) + 5;
    int ok = 1;
    if (y < 1 || y + h + 1 > 256) return 0;
    for (int i = y; i <= y + 1 + h; i++) {
        int r = 1;
        if (i == y) r = 0;
        if (i >= y + 1 + h - 2) r = 2;
        for (int a = x - r; a <= x + r && ok; a++)
            for (int b = z - r; b <= z + r && ok; b++) {
                if (i >= 0 && i < 256) {
                    if (!can_grow_into(ID(w, a, i, b))) ok = 0;
                } else ok = 0;
            }
    }
    if (!ok) return 0;
    int below = ID(w, x, y - 1, z);
    if ((below != B_GRASS && below != B_DIRT) || y >= 256 - h - 1) return 0;
    set_dirt_at(w, x, y - 1, z);
    int dir = gr_int(rand, 4);
    int n6 = h - gr_int(rand, 4) - 1;
    int n3 = 3 - gr_int(rand, 3);
    int n2 = x, n7 = z, n8 = 0;
    for (int i = 0; i < h; i++) {
        int yy = y + i;
        if (i >= n6 && n3 > 0) {
            n2 += HDX[dir];
            n7 += HDZ[dir];
            --n3;
        }
        if (!air_or_leaves(MAT(w, n2, yy, n7))) continue;
        SET(w, n2, yy, n7, ACACIA_LOG, 2);
        n8 = yy;
    }
    for (int a = -3; a <= 3; a++)
        for (int b = -3; b <= 3; b++) {
            if (iabs(a) == 3 && iabs(b) == 3) continue;
            savanna_leaf(w, n2 + a, n8, n7 + b);
        }
    for (int a = -1; a <= 1; a++)
        for (int b = -1; b <= 1; b++) savanna_leaf(w, n2 + a, n8 + 1, n7 + b);
    savanna_leaf(w, n2 + 2, n8 + 1, n7);
    savanna_leaf(w, n2 - 2, n8 + 1, n7);
    savanna_leaf(w, n2, n8 + 1, n7 + 2);
    savanna_leaf(w, n2, n8 + 1, n7 - 2);
    n2 = x;
    n7 = z;
    int dir2 = gr_int(rand, 4);
    if (dir2 != dir) {
        int n = n6 - gr_int(rand, 2) - 1;
        int n10 = 1 + gr_int(rand, 3);
        n8 = 0;
        for (int i = n; i < h && n10 > 0; ++i, --n10) {
            if (i < 1) continue;
            int n9 = y + i;
            n2 += HDX[dir2];
            n7 += HDZ[dir2];
            if (!air_or_leaves(MAT(w, n2, n9, n7))) continue;
            SET(w, n2, n9, n7, ACACIA_LOG, 2);
            n8 = n9;
        }
        if (n8 > 0) {
            for (int a = -2; a <= 2; a++)
                for (int b = -2; b <= 2; b++) {
                    if (iabs(a) == 2 && iabs(b) == 2) continue;
                    savanna_leaf(w, n2 + a, n8, n7 + b);
                }
            for (int a = -1; a <= 1; a++)
                for (int b = -1; b <= 1; b++) savanna_leaf(w, n2 + a, n8 + 1, n7 + b);
        }
    }
    return 1;
}

/* WorldGenCanopyTree */
static void canopy_log(W *w, int x, int y, int z) {
    if (can_grow_into(ID(w, x, y, z))) SET(w, x, y, z, DARK_OAK_LOG, 2);
}
static void canopy_leaf(W *w, int x, int y, int z) {
    if (MAT(w, x, y, z) == M_AIR) SET(w, x, y, z, DARK_OAK_LEAF, 2);
}

static int tree_canopy(W *w, JRandom *rand, int x, int y, int z) {
    int a0 = gr_int(rand, 3);
    int h = a0 + gr_int(rand, 2) + 6;
    if (y < 1 || y + h + 1 >= 256) return 0;
    int below = ID(w, x, y - 1, z);
    if (below != B_GRASS && below != B_DIRT) return 0;
    for (int i = 0; i <= h + 1; i++) {
        int r = 1;
        if (i == 0) r = 0;
        if (i >= h - 1) r = 2;
        for (int a = -r; a <= r; a++)
            for (int b = -r; b <= r; b++)
                if (!can_grow_into(ID(w, x + a, y + i, z + b))) return 0;
    }
    set_dirt_at(w, x, y - 1, z);
    set_dirt_at(w, x + 1, y - 1, z);
    set_dirt_at(w, x, y - 1, z + 1);
    set_dirt_at(w, x + 1, y - 1, z + 1);
    int dir = gr_int(rand, 4);
    int n7 = h - gr_int(rand, 4);
    int n8 = 2 - gr_int(rand, 3);
    int n9 = x, n10 = z, n11 = y + h - 1;
    for (int i = 0; i < h; i++) {
        if (i >= n7 && n8 > 0) {
            n9 += HDX[dir];
            n10 += HDZ[dir];
            --n8;
        }
        int yy = y + i;
        if (!air_or_leaves(MAT(w, n9, yy, n10))) continue;
        canopy_log(w, n9, yy, n10);
        canopy_log(w, n9 + 1, yy, n10);
        canopy_log(w, n9, yy, n10 + 1);
        canopy_log(w, n9 + 1, yy, n10 + 1);
    }
    for (int a = -2; a <= 0; a++)
        for (int b = -2; b <= 0; b++) {
            int dy = -1;
            canopy_leaf(w, n9 + a, n11 + dy, n10 + b);
            canopy_leaf(w, 1 + n9 - a, n11 + dy, n10 + b);
            canopy_leaf(w, n9 + a, n11 + dy, 1 + n10 - b);
            canopy_leaf(w, 1 + n9 - a, n11 + dy, 1 + n10 - b);
            if ((a <= -2 && b <= -1) || (a == -1 && b == -2)) continue;
            dy = 1;
            canopy_leaf(w, n9 + a, n11 + dy, n10 + b);
            canopy_leaf(w, 1 + n9 - a, n11 + dy, n10 + b);
            canopy_leaf(w, n9 + a, n11 + dy, 1 + n10 - b);
            canopy_leaf(w, 1 + n9 - a, n11 + dy, 1 + n10 - b);
        }
    if (gr_bool(rand)) {
        canopy_leaf(w, n9, n11 + 2, n10);
        canopy_leaf(w, n9 + 1, n11 + 2, n10);
        canopy_leaf(w, n9 + 1, n11 + 2, n10 + 1);
        canopy_leaf(w, n9, n11 + 2, n10 + 1);
    }
    for (int a = -3; a <= 4; a++)
        for (int b = -3; b <= 4; b++) {
            if ((a == -3 && b == -3) || (a == -3 && b == 4) || (a == 4 && b == -3) || (a == 4 && b == 4) || (iabs(a) >= 3 && iabs(b) >= 3)) continue;
            canopy_leaf(w, n9 + a, n11, n10 + b);
        }
    for (int a = -1; a <= 2; a++)
        for (int b = -1; b <= 2; b++) {
            if ((a >= 0 && a <= 1 && b >= 0 && b <= 1) || gr_int(rand, 3) > 0) continue;
            int n15 = gr_int(rand, 3) + 2;
            for (int k = 0; k < n15; k++) canopy_log(w, x + a, n11 - k - 1, z + b);
            for (int i = -1; i <= 1; i++)
                for (int j = -1; j <= 1; j++) canopy_leaf(w, n9 + a + i, n11, n10 + b + j);
            for (int i = -2; i <= 2; i++)
                for (int j = -2; j <= 2; j++) {
                    if (iabs(i) == 2 && iabs(j) == 2) continue;
                    canopy_leaf(w, n9 + a + i, n11 - 1, n10 + b + j);
                }
        }
    return 1;
}

/* WorldGenBigMushroom (type: -1 random, 0 brown, 1 red) */
static int feature_big_mushroom(W *w, JRandom *rand, int x, int y, int z, int type, int flags) {
    int red;
    if (type < 0) red = !gr_bool(rand);
    else red = type == 1;
    int block = red ? B_RED_MUSHROOM_BLOCK : B_BROWN_MUSHROOM_BLOCK;
    int h = gr_int(rand, 3) + 4;
    if (gr_int(rand, 12) == 0) h *= 2;
    int ok = 1;
    if (y < 1 || y + h + 1 >= 256) return 0;
    for (int i = y; i <= y + 1 + h; i++) {
        int r = 3;
        if (i <= y + 3) r = 0;
        for (int a = x - r; a <= x + r && ok; a++)
            for (int b = z - r; b <= z + r && ok; b++) {
                if (i >= 0 && i < 256) {
                    if (!air_or_leaves(MAT(w, a, i, b))) ok = 0;
                } else ok = 0;
            }
    }
    if (!ok) return 0;
    int below = ID(w, x, y - 1, z);
    if (below != B_DIRT && below != B_GRASS && below != B_MYCELIUM) return 0;
    int start = y + h;
    if (red) start = y + h - 3;
    for (int yy = start; yy <= y + h; yy++) {
        int r = 1;
        if (yy < y + h) ++r;
        if (!red) r = 3;
        int x0 = x - r, x1 = x + r, z0 = z - r, z1 = z + r;
        for (int a = x0; a <= x1; a++)
            for (int b = z0; b <= z1; b++) {
                int t = 5;
                if (a == x0) --t;
                else if (a == x1) ++t;
                if (b == z0) t -= 3;
                else if (b == z1) t += 3;
                if (!red || yy < y + h) {
                    if ((a == x0 || a == x1) && (b == z0 || b == z1)) continue;
                    if (a == x - (r - 1) && b == z0) t = 1;
                    if (a == x0 && b == z - (r - 1)) t = 1;
                    if (a == x + (r - 1) && b == z0) t = 3;
                    if (a == x1 && b == z - (r - 1)) t = 3;
                    if (a == x - (r - 1) && b == z1) t = 7;
                    if (a == x0 && b == z + (r - 1)) t = 7;
                    if (a == x + (r - 1) && b == z1) t = 9;
                    if (a == x1 && b == z + (r - 1)) t = 9;
                }
                if (t == 5 && yy < y + h) t = 0;
                if ((y < y + h - 1 && t == 0) || full_block(ID(w, a, yy, b))) continue;
                SET(w, a, yy, b, LEG(block, t), flags);
            }
    }
    for (int i = 0; i < h; i++) {
        if (full_block(ID(w, x, y + i, z))) continue;
        SET(w, x, y + i, z, LEG(block, 10), flags);
    }
    return 1;
}

/* dispatch: returns WorldGenerator.generate result */
int feature_tree(W *w, JRandom *rand, int x, int y, int z, int kind, int p1, int p2, int notify) {
    (void)notify;
    switch (kind) {
    case TREE_OAK: return tree_oak(w, rand, x, y, z, 4, OAK_LOG, OAK_LEAF, 0);
    case TREE_BIG: return tree_big(w, rand, x, y, z);
    case TREE_BIRCH: return tree_birch(w, rand, x, y, z, 0);
    case TREE_SUPER_BIRCH: return tree_birch(w, rand, x, y, z, 1);
    case TREE_TAIGA1: return tree_taiga1(w, rand, x, y, z);
    case TREE_TAIGA2: return tree_taiga2(w, rand, x, y, z);
    case TREE_SWAMP: return tree_swamp(w, rand, x, y, z);
    case TREE_JUNGLE_SHRUB: return tree_shrub(w, rand, x, y, z, JUNGLE_LOG, OAK_LEAF);
    case TREE_MEGA_JUNGLE: return tree_mega_jungle(w, rand, x, y, z);
    case TREE_MEGA_PINE: return tree_mega_pine(w, rand, x, y, z, 0);
    case TREE_MEGA_SPRUCE: return tree_mega_pine(w, rand, x, y, z, 1);
    case TREE_SAVANNA: return tree_savanna(w, rand, x, y, z);
    case TREE_CANOPY: return tree_canopy(w, rand, x, y, z);
    case TREE_JUNGLE: return tree_oak(w, rand, x, y, z, p1, JUNGLE_LOG, JUNGLE_LEAF, 1);
    case TREE_BIG_MUSHROOM: return feature_big_mushroom(w, rand, x, y, z, p2, 2);
    default: return 0;
    }
}

/* ================================================================== biome decoration */
enum { FOREST_NORMAL, FOREST_FLOWER, FOREST_BIRCH, FOREST_ROOFED, FOREST_BIRCH_MUTATED };
enum { TAIGA_NORMAL, TAIGA_MEGA, TAIGA_MEGA_SPRUCE };
enum { HILLS_NORMAL, HILLS_EXTRA_TREES, HILLS_MUTATED };

/* per Biome instance BiomeDecorator fields that other decorate() calls can overwrite mid-way */
static struct { int x, z; uint16_t flower; } deco[256];

typedef struct { int kind, p1; } TreeSel;

int (*g_gen_biome_decorate_hook)(struct World *w, JRandom *rand, int biome, int bx, int bz);
int (*g_gen_biome_tree_hook)(int biome, JRandom *rand, int *kind);

/* Biome.getRandomTreeFeature */
static TreeSel random_tree(int id, JRandom *rand) {
    const GenBiome *b = &gen_biomes[id];
    TreeSel t = {TREE_OAK, 0};
    if (b->lua && g_gen_biome_tree_hook && g_gen_biome_tree_hook(id, rand, &t.kind)) {
        /* a Lua mod's biome's own: a jungle tree's height from the Random, as BiomeJungle's WorldGenTrees is made */
        if (t.kind == TREE_JUNGLE) t.p1 = 4 + gr_int(rand, 7);
        return t;
    }
    switch (b->cls) {
    case BC_PLAINS: t.kind = gr_int(rand, 3) == 0 ? TREE_BIG : TREE_OAK; break;
    case BC_HILLS:
        if (gr_int(rand, 3) > 0) t.kind = TREE_TAIGA2;
        else t.kind = gr_int(rand, 10) == 0 ? TREE_BIG : TREE_OAK;
        break;
    case BC_FOREST:
        if (b->subtype == FOREST_BIRCH_MUTATED) {
            t.kind = gr_bool(rand) ? TREE_SUPER_BIRCH : TREE_BIRCH;
            break;
        }
        if (b->subtype == FOREST_ROOFED && gr_int(rand, 3) > 0) { t.kind = TREE_CANOPY; break; }
        if (b->subtype == FOREST_BIRCH || gr_int(rand, 5) == 0) { t.kind = TREE_BIRCH; break; }
        t.kind = gr_int(rand, 10) == 0 ? TREE_BIG : TREE_OAK;
        break;
    case BC_TAIGA:
        if ((b->subtype == TAIGA_MEGA || b->subtype == TAIGA_MEGA_SPRUCE) && gr_int(rand, 3) == 0) {
            t.kind = (b->subtype == TAIGA_MEGA_SPRUCE || gr_int(rand, 13) == 0) ? TREE_MEGA_SPRUCE : TREE_MEGA_PINE;
            break;
        }
        t.kind = gr_int(rand, 3) == 0 ? TREE_TAIGA1 : TREE_TAIGA2;
        break;
    case BC_SWAMP: t.kind = TREE_SWAMP; break;
    case BC_SNOW: t.kind = TREE_TAIGA2; break;
    case BC_JUNGLE:
        if (gr_int(rand, 10) == 0) { t.kind = TREE_BIG; break; }
        if (gr_int(rand, 2) == 0) { t.kind = TREE_JUNGLE_SHRUB; break; }
        if (!b->subtype && gr_int(rand, 3) == 0) { t.kind = TREE_MEGA_JUNGLE; break; }
        t.kind = TREE_JUNGLE;
        t.p1 = 4 + gr_int(rand, 7);
        break;
    case BC_SAVANNA: t.kind = gr_int(rand, 5) > 0 ? TREE_SAVANNA : TREE_OAK; break;
    case BC_MESA: t.kind = TREE_OAK; break;
    default: t.kind = gr_int(rand, 10) == 0 ? TREE_BIG : TREE_OAK; break;
    }
    return t;
}

static int generate_tree(W *w, JRandom *rand, TreeSel t, int x, int y, int z) {
    if (t.kind == TREE_BIG) {
        bt_init();
        BT.leaf_distance_limit = 5; /* setDecorationDefaults */
    }
    int ok = feature_tree(w, rand, x, y, z, t.kind, t.p1, 0, 0);
    if (ok && (t.kind == TREE_MEGA_PINE || t.kind == TREE_MEGA_SPRUCE)) mega_pine_saplings(w, rand, x, y, z);
    return ok;
}

/* EnumFlowerType -> legacy state */
static uint16_t flower_state(int type) {
    return type == 0 ? LEG(B_YELLOW_FLOWER, 0) : LEG(B_RED_FLOWER, type - 1);
}
enum { FL_DANDELION, FL_POPPY, FL_BLUE_ORCHID, FL_ALLIUM, FL_HOUSTONIA, FL_RED_TULIP, FL_ORANGE_TULIP, FL_WHITE_TULIP,
       FL_PINK_TULIP, FL_OXEYE_DAISY };

/* Biome.pickRandomFlower */
static int pick_flower(int id, JRandom *rand, int x, int z) {
    const GenBiome *b = &gen_biomes[id];
    if (b->cls == BC_PLAINS) {
        double d = biome_grass_noise((double)x / 200.0, (double)z / 200.0);
        if (d < -0.8) {
            int n = gr_int(rand, 4);
            switch (n) {
            case 0: return FL_ORANGE_TULIP;
            case 1: return FL_RED_TULIP;
            case 2: return FL_PINK_TULIP;
            default: return FL_WHITE_TULIP;
            }
        }
        if (gr_int(rand, 3) > 0) {
            int n = gr_int(rand, 3);
            if (n == 0) return FL_POPPY;
            if (n == 1) return FL_HOUSTONIA;
            return FL_OXEYE_DAISY;
        }
        return FL_DANDELION;
    }
    if (b->cls == BC_FOREST && b->subtype == FOREST_FLOWER) {
        double d = (1.0 + biome_grass_noise((double)x / 48.0, (double)z / 48.0)) / 2.0;
        d = d < 0.0 ? 0.0 : d > 0.9999 ? 0.9999 : d;
        int t = jd2i(d * 10.0);
        return t == FL_BLUE_ORCHID ? FL_POPPY : t;
    }
    if (b->cls == BC_SWAMP) return FL_BLUE_ORCHID;
    return gr_int(rand, 3) > 0 ? FL_DANDELION : FL_POPPY;
}

/* Biome.pickRandomFlower for BlockGrass.grow (bone meal): EnumFlowerType ordinal (0 dandelion, n > 0 red flower
 * meta n - 1). An unknown biome id reads as plains, as Chunk.getBiome falls back to it. */
int gen_pick_random_flower(int biome, JRandom *rand, int x, int z) {
    return pick_flower(biome_valid(biome) ? biome : 1, rand, x, z);
}

/* Biome.getRandomWorldGenForGrass -> BlockTallGrass type meta */
static int grass_type(int id, JRandom *rand) {
    const GenBiome *b = &gen_biomes[id];
    if (b->cls == BC_TAIGA) return gr_int(rand, 5) > 0 ? 2 : 1;
    if (b->cls == BC_JUNGLE) return gr_int(rand, 4) == 0 ? 2 : 1;
    return 1;
}

static void gen_ore1(W *w, JRandom *rand, int id, int count, uint16_t ore, int size, int lo, int hi) {
    if (hi < lo) { int t = lo; lo = hi; hi = t; }
    else if (hi == lo) {
        if (lo < 255) ++hi;
        else --lo;
    }
    for (int i = 0; i < count; i++) {
        int x = gr_int(rand, 16);
        int y = gr_int(rand, hi - lo) + lo;
        int z = gr_int(rand, 16);
        feature_minable(w, rand, deco[id].x + x, y, deco[id].z + z, ore, size, MINABLE_STONE);
    }
}

static void gen_ore2(W *w, JRandom *rand, int id, int count, uint16_t ore, int size, int center, int spread) {
    for (int i = 0; i < count; i++) {
        int x = gr_int(rand, 16);
        int a = gr_int(rand, spread);
        int b = gr_int(rand, spread);
        int z = gr_int(rand, 16);
        feature_minable(w, rand, deco[id].x + x, a + b + center - spread, deco[id].z + z, ore, size, MINABLE_STONE);
    }
}

/* BiomeDecorator.generateOres, with Forge's OreGenEvent.Pre, a GenerateMinable for each ore and Post around it (the
 * events a handler of which may deny an ore: it is then skipped, and so are its draws from the Random) */
static void generate_ores(ChunkGenerator *g, W *w, JRandom *rand, int id) {
    const GenSettings *s = &g->deco_settings;
    int bx = deco[id].x, bz = deco[id].z;
#define ORE_EV(type, ore, size) gen_ore_ev(type, w, rand, bx, bz, ore, size, MINABLE_STONE)
    gen_ev(GEV_ORE_PRE, 0, w, rand, bx >> 4, bz >> 4, bx, 0, bz, 0);
    if (ORE_EV(EVO_DIRT, LEG(B_DIRT, 0), s->dirtSize))
        gen_ore1(w, rand, id, s->dirtCount, LEG(B_DIRT, 0), s->dirtSize, s->dirtMinHeight, s->dirtMaxHeight);
    if (ORE_EV(EVO_GRAVEL, LEG(B_GRAVEL, 0), s->gravelSize))
        gen_ore1(w, rand, id, s->gravelCount, LEG(B_GRAVEL, 0), s->gravelSize, s->gravelMinHeight, s->gravelMaxHeight);
    if (ORE_EV(EVO_DIORITE, LEG(B_STONE, 3), s->dioriteSize))
        gen_ore1(w, rand, id, s->dioriteCount, LEG(B_STONE, 3), s->dioriteSize, s->dioriteMinHeight, s->dioriteMaxHeight);
    if (ORE_EV(EVO_GRANITE, LEG(B_STONE, 1), s->graniteSize))
        gen_ore1(w, rand, id, s->graniteCount, LEG(B_STONE, 1), s->graniteSize, s->graniteMinHeight, s->graniteMaxHeight);
    if (ORE_EV(EVO_ANDESITE, LEG(B_STONE, 5), s->andesiteSize))
        gen_ore1(w, rand, id, s->andesiteCount, LEG(B_STONE, 5), s->andesiteSize, s->andesiteMinHeight, s->andesiteMaxHeight);
    if (ORE_EV(EVO_COAL, LEG(B_COAL_ORE, 0), s->coalSize))
        gen_ore1(w, rand, id, s->coalCount, LEG(B_COAL_ORE, 0), s->coalSize, s->coalMinHeight, s->coalMaxHeight);
    if (ORE_EV(EVO_IRON, LEG(B_IRON_ORE, 0), s->ironSize))
        gen_ore1(w, rand, id, s->ironCount, LEG(B_IRON_ORE, 0), s->ironSize, s->ironMinHeight, s->ironMaxHeight);
    if (ORE_EV(EVO_GOLD, LEG(B_GOLD_ORE, 0), s->goldSize))
        gen_ore1(w, rand, id, s->goldCount, LEG(B_GOLD_ORE, 0), s->goldSize, s->goldMinHeight, s->goldMaxHeight);
    if (ORE_EV(EVO_REDSTONE, LEG(B_REDSTONE_ORE, 0), s->redstoneSize))
        gen_ore1(w, rand, id, s->redstoneCount, LEG(B_REDSTONE_ORE, 0), s->redstoneSize, s->redstoneMinHeight, s->redstoneMaxHeight);
    if (ORE_EV(EVO_DIAMOND, LEG(B_DIAMOND_ORE, 0), s->diamondSize))
        gen_ore1(w, rand, id, s->diamondCount, LEG(B_DIAMOND_ORE, 0), s->diamondSize, s->diamondMinHeight, s->diamondMaxHeight);
    if (ORE_EV(EVO_LAPIS, LEG(B_LAPIS_ORE, 0), s->lapisSize))
        gen_ore2(w, rand, id, s->lapisCount, LEG(B_LAPIS_ORE, 0), s->lapisSize, s->lapisCenterHeight, s->lapisSpread);
    gen_ev(GEV_ORE_POST, 0, w, rand, bx >> 4, bz >> 4, bx, 0, bz, 0);
    /* BiomeMesa.Decorator.generateOres: its extra gold after the decorator's (and after its Post) */
    if (gen_biomes[id].cls == BC_MESA && ORE_EV(EVO_GOLD, LEG(B_GOLD_ORE, 0), s->goldSize))
        gen_ore1(w, rand, id, 20, LEG(B_GOLD_ORE, 0), s->goldSize, 32, 80);
#undef ORE_EV
}

/* BiomeDecorator.decorate / genDecorations */
static void decorator_decorate(ChunkGenerator *g, W *w, JRandom *rand, int id, int bx, int bz) {
    GenBiome *b = &gen_biomes[id];
    deco[id].x = bx;
    deco[id].z = bz;
    /* Forge's DecorateBiomeEvent.Pre / Post around it, and a Decorate event before each kind of feature */
    int cx = bx >> 4, cz = bz >> 4;
#define DEC_EV(type) gen_ev(GEV_DECORATE, type, w, rand, cx, cz, 0, 0, 0, 0)
    gen_ev(GEV_DEC_PRE, 0, w, rand, cx, cz, 0, 0, 0, 0);
    generate_ores(g, w, rand, id);
    int nether = w->dimension == -1;
    if (DEC_EV(EVD_SAND))
    for (int i = 0; i < b->sand_patches; i++) {
        int x = gr_int(rand, 16) + 8, z = gr_int(rand, 16) + 8;
        int px = deco[id].x + x, pz = deco[id].z + z;
        feature_sand(w, rand, px, gw_top_solid_or_liquid(w, px, pz), pz, B_SAND, 7);
    }
    if (DEC_EV(EVD_CLAY))
    for (int i = 0; i < b->clay; i++) {
        int x = gr_int(rand, 16) + 8, z = gr_int(rand, 16) + 8;
        int px = deco[id].x + x, pz = deco[id].z + z;
        feature_clay(w, rand, px, gw_top_solid_or_liquid(w, px, pz), pz, 4);
    }
    if (DEC_EV(EVD_SAND_PASS2))
    for (int i = 0; i < b->gravel_patches; i++) {
        int x = gr_int(rand, 16) + 8, z = gr_int(rand, 16) + 8;
        int px = deco[id].x + x, pz = deco[id].z + z;
        feature_sand(w, rand, px, gw_top_solid_or_liquid(w, px, pz), pz, B_GRAVEL, 6);
    }
    int trees = b->trees;
    if (gr_float(rand) < b->extra_tree_chance) ++trees;
    if (DEC_EV(EVD_TREE))
    for (int i = 0; i < trees; i++) {
        int x = gr_int(rand, 16) + 8, z = gr_int(rand, 16) + 8;
        TreeSel t = random_tree(id, rand);
        int px = deco[id].x + x, pz = deco[id].z + z;
        generate_tree(w, rand, t, px, gw_height(w, px, pz), pz);
    }
    if (DEC_EV(EVD_BIG_SHROOM))
    for (int i = 0; i < b->big_mushrooms; i++) {
        int x = gr_int(rand, 16) + 8, z = gr_int(rand, 16) + 8;
        int px = deco[id].x + x, pz = deco[id].z + z;
        feature_big_mushroom(w, rand, px, gw_height(w, px, pz), pz, -1, 2);
    }
    if (DEC_EV(EVD_FLOWERS))
    for (int i = 0; i < b->flowers; i++) {
        int x = gr_int(rand, 16) + 8, z = gr_int(rand, 16) + 8;
        int h = gw_height(w, deco[id].x + x, deco[id].z + z) + 32;
        if (h <= 0) continue;
        int y = gr_int(rand, h);
        int px = deco[id].x + x, pz = deco[id].z + z;
        int type = pick_flower(id, rand, px, pz);
        deco[id].flower = flower_state(type);
        feature_flowers(w, rand, px, y, pz, deco[id].flower);
    }
    if (DEC_EV(EVD_GRASS))
    for (int i = 0; i < b->grass; i++) {
        int x = gr_int(rand, 16) + 8, z = gr_int(rand, 16) + 8;
        int h = gw_height(w, deco[id].x + x, deco[id].z + z) * 2;
        if (h <= 0) continue;
        int y = gr_int(rand, h);
        int type = grass_type(id, rand);
        feature_tallgrass(w, rand, deco[id].x + x, y, deco[id].z + z, type);
    }
    if (DEC_EV(EVD_DEAD_BUSH))
    for (int i = 0; i < b->dead_bush; i++) {
        int x = gr_int(rand, 16) + 8, z = gr_int(rand, 16) + 8;
        int h = gw_height(w, deco[id].x + x, deco[id].z + z) * 2;
        if (h <= 0) continue;
        int y = gr_int(rand, h);
        feature_deadbush(w, rand, deco[id].x + x, y, deco[id].z + z);
    }
    if (DEC_EV(EVD_LILYPAD))
    for (int i = 0; i < b->waterlily; i++) {
        int x = gr_int(rand, 16) + 8, z = gr_int(rand, 16) + 8;
        int h = gw_height(w, deco[id].x + x, deco[id].z + z) * 2;
        if (h <= 0) continue;
        int y = gr_int(rand, h);
        int px = deco[id].x + x, pz = deco[id].z + z;
        while (y > 0 && AIR(w, px, y - 1, pz)) y--;
        feature_waterlily(w, rand, px, y, pz);
    }
    if (DEC_EV(EVD_SHROOM)) {
    for (int i = 0; i < b->mushrooms; i++) {
        if (gr_int(rand, 4) == 0) {
            int x = gr_int(rand, 16) + 8, z = gr_int(rand, 16) + 8;
            int px = deco[id].x + x, pz = deco[id].z + z;
            feature_bush(w, rand, px, gw_height(w, px, pz), pz, B_BROWN_MUSHROOM, nether);
        }
        if (gr_int(rand, 8) == 0) {
            int x = gr_int(rand, 16) + 8, z = gr_int(rand, 16) + 8;
            int h = gw_height(w, deco[id].x + x, deco[id].z + z) * 2;
            if (h <= 0) continue;
            int y = gr_int(rand, h);
            feature_bush(w, rand, deco[id].x + x, y, deco[id].z + z, B_RED_MUSHROOM, nether);
        }
    }
    if (gr_int(rand, 4) == 0) {
        int x = gr_int(rand, 16) + 8, z = gr_int(rand, 16) + 8;
        int h = gw_height(w, deco[id].x + x, deco[id].z + z) * 2;
        if (h > 0) {
            int y = gr_int(rand, h);
            feature_bush(w, rand, deco[id].x + x, y, deco[id].z + z, B_BROWN_MUSHROOM, nether);
        }
    }
    if (gr_int(rand, 8) == 0) {
        int x = gr_int(rand, 16) + 8, z = gr_int(rand, 16) + 8;
        int h = gw_height(w, deco[id].x + x, deco[id].z + z) * 2;
        if (h > 0) {
            int y = gr_int(rand, h);
            feature_bush(w, rand, deco[id].x + x, y, deco[id].z + z, B_RED_MUSHROOM, nether);
        }
    }
    }
    if (DEC_EV(EVD_REED)) {
    for (int i = 0; i < b->reeds; i++) {
        int x = gr_int(rand, 16) + 8, z = gr_int(rand, 16) + 8;
        int h = gw_height(w, deco[id].x + x, deco[id].z + z) * 2;
        if (h <= 0) continue;
        int y = gr_int(rand, h);
        feature_reed(w, rand, deco[id].x + x, y, deco[id].z + z);
    }
    for (int i = 0; i < 10; i++) {
        int x = gr_int(rand, 16) + 8, z = gr_int(rand, 16) + 8;
        int h = gw_height(w, deco[id].x + x, deco[id].z + z) * 2;
        if (h <= 0) continue;
        int y = gr_int(rand, h);
        feature_reed(w, rand, deco[id].x + x, y, deco[id].z + z);
    }
    }
    if (DEC_EV(EVD_PUMPKIN) && gr_int(rand, 32) == 0) {
        int x = gr_int(rand, 16) + 8, z = gr_int(rand, 16) + 8;
        int h = gw_height(w, deco[id].x + x, deco[id].z + z) * 2;
        if (h > 0) {
            int y = gr_int(rand, h);
            feature_pumpkin(w, rand, deco[id].x + x, y, deco[id].z + z);
        }
    }
    if (DEC_EV(EVD_CACTUS))
    for (int i = 0; i < b->cacti; i++) {
        int x = gr_int(rand, 16) + 8, z = gr_int(rand, 16) + 8;
        int h = gw_height(w, deco[id].x + x, deco[id].z + z) * 2;
        if (h <= 0) continue;
        int y = gr_int(rand, h);
        feature_cactus(w, rand, deco[id].x + x, y, deco[id].z + z);
    }
    /* generateFalls */
    if (DEC_EV(EVD_LAKE_WATER))
    for (int i = 0; i < 50; i++) {
        int x = gr_int(rand, 16) + 8, z = gr_int(rand, 16) + 8;
        int yb = gr_int(rand, 248) + 8;
        if (yb <= 0) continue;
        int y = gr_int(rand, yb);
        feature_liquids(w, rand, deco[id].x + x, y, deco[id].z + z, B_FLOWING_WATER);
    }
    if (DEC_EV(EVD_LAKE_LAVA))
    for (int i = 0; i < 20; i++) {
        int x = gr_int(rand, 16) + 8, z = gr_int(rand, 16) + 8;
        int a = gr_int(rand, 240) + 8;
        int b2 = gr_int(rand, a) + 8;
        int y = gr_int(rand, b2);
        feature_liquids(w, rand, deco[id].x + x, y, deco[id].z + z, B_FLOWING_LAVA);
    }
    gen_ev(GEV_DEC_POST, 0, w, rand, cx, cz, 0, 0, 0, 0);
#undef DEC_EV
}

static void double_plants(W *w, JRandom *rand, int bx, int bz, int type, int count) {
    double_plant_type = type;
    for (int i = 0; i < count; i++) {
        int x = gr_int(rand, 16) + 8, z = gr_int(rand, 16) + 8;
        int y = gr_int(rand, gw_height(w, bx + x, bz + z) + 32);
        feature_double_plant(w, rand, bx + x, y, bz + z);
    }
}

static void biome_decorate_class(ChunkGenerator *g, W *w, JRandom *rand, int id, int bx, int bz);

/* Biome.decorate: the biome's class's; a Lua mod's biome then runs its own, which a Forge mod's override does after
 * super.decorate, drawing from the same Random */
void biome_decorate(ChunkGenerator *g, W *w, JRandom *rand, int id, int bx, int bz) {
    biome_decorate_class(g, w, rand, id, bx, bz);
    if (biome_valid(id) && gen_biomes[id].lua && g_gen_biome_decorate_hook) g_gen_biome_decorate_hook(w, rand, id, bx, bz);
}

/* Biome.decorate for every biome class, with the Decorate and ore events Forge's patches to them post */
static void biome_decorate_class(ChunkGenerator *g, W *w, JRandom *rand, int id, int bx, int bz) {
    GenBiome *b = biome_get(id);
    if (!b) return;
    int cx = bx >> 4, cz = bz >> 4;
#define DEC_EV(type) gen_ev(GEV_DECORATE, type, w, rand, cx, cz, 0, 0, 0, 0)
#define DEC_EV_AT(type, x, y, z) gen_ev(GEV_DECORATE, type, w, rand, cx, cz, x, y, z, 1)
    switch (b->cls) {
    case BC_HELL:
        return;
    case BC_VOID: {
        int sx = w->info.spawn_x, sy = w->info.spawn_y, sz = w->info.spawn_z;
        double dx = (double)sx - (double)(bx + 8), dy = (double)sy - (double)(0 + sy), dz = (double)sz - (double)(bz + 8);
        if (dx * dx + dy * dy + dz * dz > 1024.0) return;
        for (int z = bz; z < bz + 16; z++)
            for (int x = bx; x < bx + 16; x++) {
                if (z < sz - 16 || z > sz + 16 || x < sx - 16 || x > sx + 16) continue;
                SET(w, x, sy - 1, z, (x == sx && z == sz) ? LEG(B_COBBLESTONE, 0) : LEG(B_STONE, 0), 2);
            }
        return;
    }
    case BC_END:
        deco[id].x = bx;
        deco[id].z = bz;
        generate_ores(g, w, rand, id);
        end_spikes_decorate(g, w, rand, bx, bz);
        return;
    case BC_PLAINS: {
        double d = biome_grass_noise((double)(bx + 8) / 200.0, (double)(bz + 8) / 200.0);
        if (d < -0.8) {
            b->flowers = 15;
            b->grass = 5;
        } else {
            b->flowers = 4;
            b->grass = 10;
            if (DEC_EV(EVD_GRASS)) double_plants(w, rand, bx, bz, 2, 7);
        }
        if (b->subtype && DEC_EV(EVD_FLOWERS)) double_plants(w, rand, bx, bz, 0, 10);
        decorator_decorate(g, w, rand, id, bx, bz);
        return;
    }
    case BC_DESERT:
        decorator_decorate(g, w, rand, id, bx, bz);
        if (DEC_EV(EVD_DESERT_WELL) && gr_int(rand, 1000) == 0) {
            int x = gr_int(rand, 16) + 8, z = gr_int(rand, 16) + 8;
            feature_desert_well(w, rand, bx + x, gw_height(w, bx + x, bz + z) + 1, bz + z);
        }
        if (DEC_EV(EVD_FOSSIL) && gr_int(rand, 64) == 0) feature_fossils(w, bx, bz);
        return;
    case BC_HILLS: {
        decorator_decorate(g, w, rand, id, bx, bz);
        /* Forge's BiomeHills.decorate: OreGenEvent.Pre, the emeralds (BiomeHills.EmeraldGenerator: its count is drawn
         * inside it, and moved by 8 with forge.cfg's fixVanillaCascading), the silverfish stone one GenerateMinable at
         * a time (at pos.add(j1, k1, l1), Forge's own arguments), OreGenEvent.Post */
        gen_ev(GEV_ORE_PRE, 0, w, rand, cx, cz, bx, 0, bz, 0);
        if (gen_ore_ev(EVO_EMERALD, w, rand, bx, bz, LEG(B_EMERALD_ORE, 0), 0, MINABLE_STONE)) {
            int n = 3 + gr_int(rand, 6), off = g_gen_fix_vanilla_cascading ? 8 : 0;
            for (int i = 0; i < n; i++) {
                int x = gr_int(rand, 16) + off, y = gr_int(rand, 28) + 4, z = gr_int(rand, 16) + off;
                if (ID(w, bx + x, y, bz + z) == B_STONE) SET(w, bx + x, y, bz + z, LEG(B_EMERALD_ORE, 0), 2);
            }
        }
        for (int i = 0; i < 7; i++) {
            int x = gr_int(rand, 16), y = gr_int(rand, 64), z = gr_int(rand, 16);
            if (!(g_gen_event_mask & (1u << GEV_ORE))
                || gen_event_post(GEV_ORE, EVO_SILVERFISH, w, rand, cx, cz, bx + i, x, bz + y, 0, LEG(B_MONSTER_EGG, 0), 9))
                feature_minable(w, rand, bx + x, y, bz + z, LEG(B_MONSTER_EGG, 0), 9, MINABLE_STONE);
        }
        gen_ev(GEV_ORE_POST, 0, w, rand, cx, cz, bx, 0, bz, 0);
        return;
    }
    case BC_FOREST: {
        if (b->subtype == FOREST_ROOFED) {
            for (int i = 0; i < 4; i++)
                for (int j = 0; j < 4; j++) {
                    int x = i * 4 + 1 + 8 + gr_int(rand, 3);
                    int z = j * 4 + 1 + 8 + gr_int(rand, 3);
                    int py = gw_height(w, bx + x, bz + z);
                    /* Forge: a big mushroom only when BIG_SHROOM is allowed, and otherwise a tree when TREE is */
                    if (gr_int(rand, 20) == 0 && DEC_EV_AT(EVD_BIG_SHROOM, bx + x, py, bz + z)) {
                        feature_big_mushroom(w, rand, bx + x, py, bz + z, -1, 2);
                        continue;
                    }
                    if (!DEC_EV_AT(EVD_TREE, bx + x, py, bz + z)) continue;
                    TreeSel t = random_tree(id, rand);
                    generate_tree(w, rand, t, bx + x, py, bz + z);
                }
        }
        if (DEC_EV(EVD_FLOWERS)) {
        int n = gr_int(rand, 5) - 3;
        if (b->subtype == FOREST_FLOWER) n += 2;
        for (int i = 0; i < n; i++) {
            int r = gr_int(rand, 3);
            double_plant_type = r == 0 ? 1 : r == 1 ? 4 : 5;
            for (int j = 0; j < 5; j++) {
                int x = gr_int(rand, 16) + 8, z = gr_int(rand, 16) + 8;
                int y = gr_int(rand, gw_height(w, bx + x, bz + z) + 32);
                if (feature_double_plant(w, rand, bx + x, y, bz + z)) break;
            }
        }
        }
        decorator_decorate(g, w, rand, id, bx, bz);
        return;
    }
    case BC_TAIGA:
        if ((b->subtype == TAIGA_MEGA || b->subtype == TAIGA_MEGA_SPRUCE) && DEC_EV(EVD_ROCK)) {
            int n = gr_int(rand, 3);
            for (int i = 0; i < n; i++) {
                int x = gr_int(rand, 16) + 8, z = gr_int(rand, 16) + 8;
                feature_block_blob(w, rand, bx + x, gw_height(w, bx + x, bz + z), bz + z, LEG(B_MOSSY_COBBLESTONE, 0), 0);
            }
        }
        if (DEC_EV(EVD_FLOWERS)) double_plants(w, rand, bx, bz, 3, 7);
        decorator_decorate(g, w, rand, id, bx, bz);
        return;
    case BC_SWAMP:
        decorator_decorate(g, w, rand, id, bx, bz);
        if (DEC_EV(EVD_FOSSIL) && gr_int(rand, 64) == 0) feature_fossils(w, bx, bz);
        return;
    case BC_SNOW:
        if (b->subtype && DEC_EV(EVD_ICE)) {
            for (int i = 0; i < 3; i++) {
                int x = gr_int(rand, 16) + 8, z = gr_int(rand, 16) + 8;
                feature_ice_spike(w, rand, bx + x, gw_height(w, bx + x, bz + z), bz + z);
            }
            for (int i = 0; i < 2; i++) {
                int x = gr_int(rand, 16) + 8, z = gr_int(rand, 16) + 8;
                feature_ice_path(w, rand, bx + x, gw_height(w, bx + x, bz + z), bz + z, 4);
            }
        }
        decorator_decorate(g, w, rand, id, bx, bz);
        return;
    case BC_JUNGLE: {
        decorator_decorate(g, w, rand, id, bx, bz);
        int x = gr_int(rand, 16) + 8, z = gr_int(rand, 16) + 8;
        /* nextInt(height * 2), which Forge keeps from 0 (vanilla would throw there) */
        int h = gw_height(w, bx + x, bz + z) * 2;
        if (h < 1) h = 1;
        int y = gr_int(rand, h);
        if (DEC_EV_AT(EVD_PUMPKIN, bx + x, y, bz + z)) feature_melon(w, rand, bx + x, y, bz + z);
        if (DEC_EV(EVD_GRASS))
        for (int i = 0; i < 50; i++) {
            int vx = gr_int(rand, 16) + 8, vz = gr_int(rand, 16) + 8;
            feature_vines(w, rand, bx + vx, 128, bz + vz);
        }
        return;
    }
    case BC_SAVANNA:
        if (!b->subtype && DEC_EV(EVD_GRASS)) double_plants(w, rand, bx, bz, 2, 7);
        decorator_decorate(g, w, rand, id, bx, bz);
        return;
    default:
        decorator_decorate(g, w, rand, id, bx, bz);
        return;
    }
#undef DEC_EV
#undef DEC_EV_AT
}

/* WorldGenFossils: uses its own Random (Chunk.getRandomWithSeed(987234911)), templates from the game jar */
void feature_fossils(W *w, int bx, int bz) { gen_fossil(w, w->generator ? w->generator->seed : w->info.seed, bx, bz); }

/* WorldGeneratorBonusChest.generate */
static int feature_bonus_chest(W *w, JRandom *rand, int x, int y, int z) {
    GenMaterial m = MAT(w, x, y, z);
    while ((m == M_AIR || m == M_LEAVES) && y > 1) {
        y--;
        m = MAT(w, x, y, z);
    }
    if (y < 1) return 0;
    y++;
    for (int i = 0; i < 4; i++) {
        int cx = x + gr_int(rand, 4) - gr_int(rand, 4);
        int cy = y + gr_int(rand, 3) - gr_int(rand, 3);
        int cz = z + gr_int(rand, 4) - gr_int(rand, 4);
        if (!AIR(w, cx, cy, cz) || !top_solid(G(w, cx, cy - 1, cz))) continue;
        SET(w, cx, cy, cz, LEG(B_CHEST, 2), 2);
        gw_set_loot_table(w, cx, cy, cz, "minecraft:chests/spawn_bonus_chest", gr_long(rand));
        static const int TD[4][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}}; /* west, east, north, south */
        for (int k = 0; k < 4; k++) {
            int tx = cx + TD[k][0], tz = cz + TD[k][1];
            if (AIR(w, tx, cy, tz) && top_solid(G(w, tx, cy - 1, tz))) SET(w, tx, cy, tz, LEG(B_TORCH, 5), 2);
        }
        return 1;
    }
    return 0;
}

/* WorldServer.createBonusChest: up to 10 tries around the spawn point with the WORLD Random */
void gen_create_bonus_chest(struct World *w) {
    JRandom *r = &w->rand;
    for (int i = 0; i < 10; i++) {
        int x = w->info.spawn_x + gr_int(r, 6) - gr_int(r, 6);
        int z = w->info.spawn_z + gr_int(r, 6) - gr_int(r, 6);
        int y = gw_top_solid_or_liquid(w, x, z) + 1;
        if (feature_bonus_chest(w, r, x, y, z)) return;
    }
}
