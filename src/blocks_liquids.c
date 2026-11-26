/* blocks_liquids.c - liquids, fire, nether portal, end portal, end gateway, end portal frame.
 * Ports BlockLiquid/BlockDynamicLiquid/BlockStaticLiquid, BlockFire, BlockPortal (+Size), BlockEndPortal,
 * BlockEndGateway and BlockEndPortalFrame from 1.12.2. */
#include "blocks_internal.h"
#include "gen_biome.h"

enum { CAT_BLOCKS = 4 };
enum { P_SUSPENDED = 7, P_SMOKE_NORMAL = 11, P_SMOKE_LARGE = 12, P_DRIP_WATER = 18, P_DRIP_LAVA = 19, P_PORTAL = 24, P_LAVA = 27 };
enum { ID_BOOKSHELF = 47, ID_COAL_BLOCK = 173, ID_HAY_BLOCK = 170, ID_SPRUCE_STAIRS = 134, ID_BIRCH_STAIRS = 135,
       ID_JUNGLE_STAIRS = 136, ID_ACACIA_STAIRS = 163, ID_DARK_OAK_STAIRS = 164 };

static const Facing PLANE[4] = {FACE_NORTH, FACE_EAST, FACE_SOUTH, FACE_WEST}; /* EnumFacing.Plane.HORIZONTAL order */

static const char *const V_BOOL2[] = {"false", "true"};
static const Property PROP_EYE = {"eye", 2, V_BOOL2};

/* ------------------------------------------------------------------ shared world helpers */
static int top_solid(BState s) { const Block *b = bs_block(s); return b->cls->is_top_solid(b, s); }
static int game_rule(World *w, const char *name) { return gamerule_bool(w, name, 1); }   /* GameRules.getBoolean */
/* true when "y in range && !world.isBlockLoaded(pos)" */
static int unloaded(World *w, int x, int y, int z) { return y >= 0 && y < 256 && !world_is_chunk_loaded(w, x >> 4, z >> 4); }
static int vaporizes(World *w) { return w->dimension == -1; }  /* WorldProvider.doesWaterVaporize (hell) */

/* Biome climate table (Biome.registerBiomes): temperature, rainfall, snowy, rain disabled */
typedef struct { float temp, rain; uint8_t snowy, norain, set; } Climate;
static const Climate CLIMATE[168] = {
    [0] = {0.5f, 0.5f, 0, 0, 1},    [1] = {0.8f, 0.4f, 0, 0, 1},    [2] = {2.0f, 0.0f, 0, 1, 1},
    [3] = {0.2f, 0.3f, 0, 0, 1},    [4] = {0.7f, 0.8f, 0, 0, 1},    [5] = {0.25f, 0.8f, 0, 0, 1},
    [6] = {0.8f, 0.9f, 0, 0, 1},    [7] = {0.5f, 0.5f, 0, 0, 1},    [8] = {2.0f, 0.0f, 0, 1, 1},
    [9] = {0.5f, 0.5f, 0, 1, 1},    [10] = {0.0f, 0.5f, 1, 0, 1},   [11] = {0.0f, 0.5f, 1, 0, 1},
    [12] = {0.0f, 0.5f, 1, 0, 1},   [13] = {0.0f, 0.5f, 1, 0, 1},   [14] = {0.9f, 1.0f, 0, 0, 1},
    [15] = {0.9f, 1.0f, 0, 0, 1},   [16] = {0.8f, 0.4f, 0, 0, 1},   [17] = {2.0f, 0.0f, 0, 1, 1},
    [18] = {0.7f, 0.8f, 0, 0, 1},   [19] = {0.25f, 0.8f, 0, 0, 1},  [20] = {0.2f, 0.3f, 0, 0, 1},
    [21] = {0.95f, 0.9f, 0, 0, 1},  [22] = {0.95f, 0.9f, 0, 0, 1},  [23] = {0.95f, 0.8f, 0, 0, 1},
    [24] = {0.5f, 0.5f, 0, 0, 1},   [25] = {0.2f, 0.3f, 0, 0, 1},   [26] = {0.05f, 0.3f, 1, 0, 1},
    [27] = {0.6f, 0.6f, 0, 0, 1},   [28] = {0.6f, 0.6f, 0, 0, 1},   [29] = {0.7f, 0.8f, 0, 0, 1},
    [30] = {-0.5f, 0.4f, 1, 0, 1},  [31] = {-0.5f, 0.4f, 1, 0, 1},  [32] = {0.3f, 0.8f, 0, 0, 1},
    [33] = {0.3f, 0.8f, 0, 0, 1},   [34] = {0.2f, 0.3f, 0, 0, 1},   [35] = {1.2f, 0.0f, 0, 1, 1},
    [36] = {1.0f, 0.0f, 0, 1, 1},   [37] = {2.0f, 0.0f, 0, 1, 1},   [38] = {2.0f, 0.0f, 0, 1, 1},
    [39] = {2.0f, 0.0f, 0, 1, 1},   [127] = {0.5f, 0.5f, 0, 1, 1},  [129] = {0.8f, 0.4f, 0, 0, 1},
    [130] = {2.0f, 0.0f, 0, 1, 1},  [131] = {0.2f, 0.3f, 0, 0, 1},  [132] = {0.7f, 0.8f, 0, 0, 1},
    [133] = {0.25f, 0.8f, 0, 0, 1}, [134] = {0.8f, 0.9f, 0, 0, 1},  [140] = {0.0f, 0.5f, 1, 0, 1},
    [149] = {0.95f, 0.9f, 0, 0, 1}, [151] = {0.95f, 0.8f, 0, 0, 1}, [155] = {0.6f, 0.6f, 0, 0, 1},
    [156] = {0.6f, 0.6f, 0, 0, 1},  [157] = {0.7f, 0.8f, 0, 0, 1},  [158] = {-0.5f, 0.4f, 1, 0, 1},
    [160] = {0.25f, 0.8f, 0, 0, 1}, [161] = {0.25f, 0.8f, 0, 0, 1}, [162] = {0.2f, 0.3f, 0, 0, 1},
    [163] = {1.1f, 0.0f, 0, 1, 1},  [164] = {1.0f, 0.0f, 0, 1, 1},  [165] = {2.0f, 0.0f, 0, 1, 1},
    [166] = {2.0f, 0.0f, 0, 1, 1},  [167] = {2.0f, 0.0f, 0, 1, 1},
};
static const Climate *climate(World *w, int x, int z) {
    int id = world_get_biome(w, x, z);
    return (id >= 0 && id < 168 && CLIMATE[id].set) ? &CLIMATE[id] : &CLIMATE[1]; /* unknown -> plains */
}
/* Biome.getTemperature(pos), incl. the per-column temperature noise above y=64 (gen_biome.c) */
float block_biome_temperature(World *w, int x, int y, int z) { return gen_biome_temperature_at(world_get_biome(w, x, z), x, y, z); }
static int is_raining(World *w) { return (double)w->rain_strength > 0.2; }
static int is_raining_at(World *w, int x, int y, int z) {
    if (!is_raining(w) || !world_can_see_sky(w, x, y, z)) return 0;
    for (int yy = y < 0 ? 0 : y; yy < WORLD_HEIGHT; yy++) {   /* getPrecipitationHeight(pos).getY() > y */
        const Material *m = blk_material(world_get_state(w, x, yy, z));
        if (m->blocks_movement || m->liquid) return 0;
    }
    const Climate *c = climate(w, x, z);
    if (c->snowy || block_biome_temperature(w, x, y, z) < 0.15f) return 0;
    return !c->norain;
}

/* ================================================================== BlockLiquid */
float liquid_height_percent(int level) {
    if (level >= 8) level = 0;
    return (float)(level + 1) / 9.0f;
}

static int get_depth(const Material *m, BState s) { return blk_material(s) == m ? bs_get(s, &PROP_LEVEL15) : -1; }
static int rendered_depth(const Material *m, BState s) { int n = get_depth(m, s); return n >= 8 ? 0 : n; }

static Vec3d vnormalize(Vec3d v) {
    double d = (float)sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    return d < 1.0E-4 ? v3d(0, 0, 0) : v3d(v.x / d, v.y / d, v.z / d);
}

static int causes_downward_current(const Material *m, World *w, int x, int y, int z, Facing f) {
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    if (b->material == m) return 0;
    if (f == FACE_UP) return 1;
    if (b->material == &MAT_ICE) return 0;
    /* isExceptBlockForAttachWithPiston, not the plain isExceptionBlockForAttaching: pistons count too */
    int exc = block_is_exception_for_attaching(b) || b->id == ID_PISTON || b->id == ID_STICKY_PISTON ||
              b->id == ID_PISTON_HEAD || (b->cls->java_name && !strcmp(b->cls->java_name, "BlockStairs"));
    return !exc && b->cls->face_shape(b, s, w, x, y, z, f) == SHAPE_SOLID;
}

static Vec3d flow_for(const Material *m, World *w, int x, int y, int z, BState s) {
    double dx = 0, dy = 0, dz = 0;
    int n = rendered_depth(m, s);
    for (int i = 0; i < 4; i++) {
        Facing f = PLANE[i];
        int nx = x + FACE_DX[f], nz = z + FACE_DZ[f], n2;
        BState ns = world_get_state(w, nx, y, nz);
        int n3 = rendered_depth(m, ns);
        if (n3 < 0) {
            if (blk_material(ns)->blocks_movement || (n3 = rendered_depth(m, world_get_state(w, nx, y - 1, nz))) < 0) continue;
            n2 = n3 - (n - 8);
        } else {
            n2 = n3 - n;
        }
        dx += (double)(FACE_DX[f] * n2);
        dy += (double)(FACE_DY[f] * n2);
        dz += (double)(FACE_DZ[f] * n2);
    }
    Vec3d v = v3d(dx, dy, dz);
    if (bs_get(s, &PROP_LEVEL15) >= 8) {
        for (int i = 0; i < 4; i++) {
            Facing f = PLANE[i];
            int nx = x + FACE_DX[f], nz = z + FACE_DZ[f];
            if (!causes_downward_current(m, w, nx, y, nz, f) && !causes_downward_current(m, w, nx, y + 1, nz, f)) continue;
            v = v3d_add(vnormalize(v), v3d(0.0, -6.0, 0.0));
            break;
        }
    }
    return vnormalize(v);
}

Vec3d liquid_flow_vector(World *w, int x, int y, int z, BState s) { return flow_for(bs_block(s)->material, w, x, y, z, s); }

Vec3d liquid_modify_acceleration(World *w, int x, int y, int z, Entity *e, Vec3d motion) {
    UNUSED(e);
    return v3d_add(motion, liquid_flow_vector(w, x, y, z, world_get_state(w, x, y, z)));
}

/* BlockLiquid.getSlopeAngle */
double liquid_flow_direction(World *w, int x, int y, int z, const Material *m) {
    Vec3d v = flow_for(m, w, x, y, z, world_get_state(w, x, y, z));
    if (v.x == 0.0 && v.z == 0.0) return -1000.0f;
    return (float)mh_atan2(v.z, v.x) - 1.5707964f;
}

/* BlockFluidRenderer.getFluidHeight */
float liquid_block_height(World *w, int x, int y, int z, const Material *m) {
    int n = 0;
    float f = 0.0f;
    for (int i = 0; i < 4; i++) {
        int px = x - (i & 1), pz = z - (i >> 1 & 1);
        if (blk_material(world_get_state(w, px, y + 1, pz)) == m) return 1.0f;
        BState s = world_get_state(w, px, y, pz);
        const Material *m2 = blk_material(s);
        if (m2 == m) {
            int lvl = bs_get(s, &PROP_LEVEL15);
            if (lvl >= 8 || lvl == 0) { f += liquid_height_percent(lvl) * 10.0f; n += 10; }
            f += liquid_height_percent(lvl);
            n++;
            continue;
        }
        if (m2->solid) continue;
        f += 1.0f;
        n++;
    }
    return 1.0f - f / (float)n;
}

static void trigger_mix_effects(World *w, int x, int y, int z) {
    float a = jr_next_float(&w->rand), c = jr_next_float(&w->rand);
    world_play_sound(w, NULL, x + 0.5, y + 0.5, z + 0.5, "block.lava.extinguish", CAT_BLOCKS, 0.5f, 2.6f + (a - c) * 0.8f);
    for (int i = 0; i < 8; i++) {
        double rx = java_math_random(), rz = java_math_random();
        world_spawn_particle(w, P_SMOKE_LARGE, x + rx, y + 1.2, z + rz, 0, 0, 0, 0);
    }
}

static int check_for_mixing(const Block *b, World *w, int x, int y, int z, BState s) {
    if (b->material != &MAT_LAVA) return 0;
    int water = 0;
    for (int f = 0; f < 6; f++) {
        if (f == FACE_DOWN || blk_material(world_get_state(w, x + FACE_DX[f], y + FACE_DY[f], z + FACE_DZ[f])) != &MAT_WATER) continue;
        water = 1;
        break;
    }
    if (!water) return 0;
    int lvl = bs_get(s, &PROP_LEVEL15);
    if (lvl == 0) {
        world_set_state(w, x, y, z, block_by_id(ID_OBSIDIAN)->default_state, SET_DEFAULT);
    } else if (lvl <= 4) {
        world_set_state(w, x, y, z, block_by_id(ID_COBBLESTONE)->default_state, SET_DEFAULT);
    } else {
        return 0;
    }
    trigger_mix_effects(w, x, y, z);
    return 1;
}

static int liquid_opaque(const Block *b, BState s) { UNUSED(b, s); return 0; }
static RenderType liquid_render_type(const Block *b, BState s) { UNUSED(b, s); return RENDER_LIQUID; }
static int liquid_passable(const Block *b, World *w, int x, int y, int z) { UNUSED(w, x, y, z); return b->material != &MAT_LAVA; }
static int liquid_can_collide(const Block *b, BState s, int hit_if_liquid) { UNUSED(b); return hit_if_liquid && bs_get(s, &PROP_LEVEL15) == 0; }
static int no_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) { UNUSED(b, w, x, y, z, s); *damage = 0; return -1; }
static BState liquid_from_meta(const Block *b, int meta) { return bs_with(b->default_state, &PROP_LEVEL15, meta & 15); }
static int liquid_to_meta(const Block *b, BState s) { UNUSED(b); return bs_get(s, &PROP_LEVEL15); }

static int liquid_side(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    if (blk_material(world_get_state(w, x + FACE_DX[side], y + FACE_DY[side], z + FACE_DZ[side])) == b->material) return 0;
    if (side == FACE_UP) return 1;
    return block_default_should_side_render(b, s, w, x, y, z, side);
}

/* BlockLiquid.shouldSideBeRendered, for a mod's subclass of it (mods.c) */
int liquid_should_side_render(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    return liquid_side(b, s, w, x, y, z, side);
}

static int liquid_tick_rate(const Block *b, World *w) {
    if (b->material == &MAT_WATER) return 5;
    if (b->material == &MAT_LAVA) return w->dimension == -1 ? 10 : 30;
    return 0;
}

static void liquid_display_tick(const Block *b, BState s, World *w, int x, int y, int z, JRandom *r) {
    double d = x, d2 = y, d3 = z;
    if (b->material == &MAT_WATER) {
        int n = bs_get(s, &PROP_LEVEL15);
        if (n > 0 && n < 8) {
            if (jr_next_int_n(r, 64) == 0) {
                float vol = jr_next_float(r) * 0.25f + 0.75f;
                float pitch = jr_next_float(r) + 0.5f;
                world_play_sound(w, NULL, d + 0.5, d2 + 0.5, d3 + 0.5, "block.water.ambient", CAT_BLOCKS, vol, pitch);
            }
        } else if (jr_next_int_n(r, 10) == 0) {
            double px = d + (double)jr_next_float(r), py = d2 + (double)jr_next_float(r), pz = d3 + (double)jr_next_float(r);
            world_spawn_particle(w, P_SUSPENDED, px, py, pz, 0, 0, 0, 0);
        }
    }
    if (b->material == &MAT_LAVA) {
        BState up = world_get_state(w, x, y + 1, z);
        if (blk_material(up) == &MAT_AIR && !blk_opaque(up)) {
            if (jr_next_int_n(r, 100) == 0) {
                double d4 = d + (double)jr_next_float(r);
                double d5 = d2 + b->cls->bounding_box(b, s, w, x, y, z).maxY;
                double d6 = d3 + (double)jr_next_float(r);
                world_spawn_particle(w, P_LAVA, d4, d5, d6, 0, 0, 0, 0);
                float vol = 0.2f + jr_next_float(r) * 0.2f;
                float pitch = 0.9f + jr_next_float(r) * 0.15f;
                world_play_sound(w, NULL, d4, d5, d6, "block.lava.pop", CAT_BLOCKS, vol, pitch);
            }
            if (jr_next_int_n(r, 200) == 0) {
                float vol = 0.2f + jr_next_float(r) * 0.2f;
                float pitch = 0.9f + jr_next_float(r) * 0.15f;
                world_play_sound(w, NULL, d, d2, d3, "block.lava.ambient", CAT_BLOCKS, vol, pitch);
            }
        }
    }
    if (jr_next_int_n(r, 10) == 0 && top_solid(world_get_state(w, x, y - 1, z))) {
        const Material *m = blk_material(world_get_state(w, x, y - 2, z));
        if (!m->blocks_movement && !m->liquid) {
            double d7 = d + (double)jr_next_float(r), d8 = d2 - 1.05, d9 = d3 + (double)jr_next_float(r);
            world_spawn_particle(w, b->material == &MAT_WATER ? P_DRIP_WATER : P_DRIP_LAVA, d7, d8, d9, 0, 0, 0, 0);
        }
    }
}

static void liquid_added(const Block *b, World *w, int x, int y, int z, BState s) { check_for_mixing(b, w, x, y, z, s); }
static void liquid_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    UNUSED(from, fx, fy, fz);
    check_for_mixing(b, w, x, y, z, s);
}

/* ------------------------------------------------------------------ BlockDynamicLiquid */
static const Block *flowing_block(const Material *m) { return block_by_id(m == &MAT_WATER ? ID_FLOWING_WATER : ID_FLOWING_LAVA); }
static const Block *static_block(const Material *m) { return block_by_id(m == &MAT_WATER ? ID_WATER : ID_LAVA); }

static void place_static_block(const Block *b, World *w, int x, int y, int z, BState s) {
    world_set_state(w, x, y, z, bs_with(static_block(b->material)->default_state, &PROP_LEVEL15, bs_get(s, &PROP_LEVEL15)), SET_SEND_TO_CLIENT);
}

static int is_blocked(World *w, int x, int y, int z) {
    const Block *b = bs_block(world_get_state(w, x, y, z));
    if ((block_java_kind(b) & BJK_DOOR) || b->id == ID_STANDING_SIGN || b->id == ID_LADDER || b->id == ID_REEDS)
        return 1;
    if (b->material == &MAT_PORTAL || b->material == &MAT_STRUCTURE_VOID) return 1;
    return b->material->blocks_movement;
}

static int can_flow_into(const Block *b, World *w, int x, int y, int z, BState s) {
    const Material *m = blk_material(s);
    return m != b->material && m != &MAT_LAVA && !is_blocked(w, x, y, z);
}

static void try_flow_into(const Block *b, World *w, int x, int y, int z, BState s, int level) {
    if (!can_flow_into(b, w, x, y, z, s)) return;
    if (blk_material(s) != &MAT_AIR) {
        if (b->material == &MAT_LAVA) trigger_mix_effects(w, x, y, z);
        else block_drop_as_item(bs_block(s), w, x, y, z, s, 0);
    }
    world_set_state(w, x, y, z, bs_with(b->default_state, &PROP_LEVEL15, level), SET_DEFAULT);
}

static int slope_find_distance(const Block *b, World *w) { return b->material == &MAT_LAVA && !vaporizes(w) ? 2 : 4; }

static int slope_distance(const Block *b, World *w, int x, int y, int z, int dist, Facing from) {
    int best = 1000;
    for (int i = 0; i < 4; i++) {
        Facing f = PLANE[i];
        if (f == from) continue;
        int nx = x + FACE_DX[f], nz = z + FACE_DZ[f];
        BState ns = world_get_state(w, nx, y, nz);
        if (is_blocked(w, nx, y, nz) || (blk_material(ns) == b->material && bs_get(ns, &PROP_LEVEL15) <= 0)) continue;
        if (is_blocked(w, nx, y - 1, nz)) {
            if (dist >= slope_find_distance(b, w)) continue;
            int d = slope_distance(b, w, nx, y, nz, dist + 1, FACE_OPPOSITE[f]);
            if (d < best) best = d;
            continue;
        }
        return dist;
    }
    return best;
}

/* getPossibleFlowDirections; returns bitmask of Facing (EnumSet iterates in ordinal order) */
static int possible_flow_directions(const Block *b, World *w, int x, int y, int z) {
    int best = 1000, set = 0;
    for (int i = 0; i < 4; i++) {
        Facing f = PLANE[i];
        int nx = x + FACE_DX[f], nz = z + FACE_DZ[f];
        BState ns = world_get_state(w, nx, y, nz);
        if (is_blocked(w, nx, y, nz) || (blk_material(ns) == b->material && bs_get(ns, &PROP_LEVEL15) <= 0)) continue;
        int d = is_blocked(w, nx, y - 1, nz) ? slope_distance(b, w, nx, y, nz, 1, FACE_OPPOSITE[f]) : 0;
        if (d < best) set = 0;
        if (d > best) continue;
        set |= 1 << f;
        best = d;
    }
    return set;
}

static void dynamic_update_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    const Material *m = b->material;
    int level = bs_get(s, &PROP_LEVEL15);
    int step = (m == &MAT_LAVA && !vaporizes(w)) ? 2 : 1;
    int rate = b->cls->tick_rate(b, w);
    if (level > 0) {
        int adj = -100, sources = 0;
        for (int i = 0; i < 4; i++) { /* checkAdjacentBlock */
            int n2 = get_depth(m, world_get_state(w, x + FACE_DX[PLANE[i]], y, z + FACE_DZ[PLANE[i]]));
            if (n2 < 0) continue;
            if (n2 == 0) sources++;
            if (n2 >= 8) n2 = 0;
            adj = (adj < 0 || n2 < adj) ? n2 : adj;
        }
        int nl = adj + step;
        if (nl >= 8 || adj < 0) nl = -1;
        int above = get_depth(m, world_get_state(w, x, y + 1, z));
        if (above >= 0) nl = above >= 8 ? above : above + 8;
        if (sources >= 2 && m == &MAT_WATER) {
            BState below = world_get_state(w, x, y - 1, z);
            if (blk_material(below)->solid) nl = 0;
            else if (blk_material(below) == m && bs_get(below, &PROP_LEVEL15) == 0) nl = 0;
        }
        if (m == &MAT_LAVA && level < 8 && nl < 8 && nl > level && jr_next_int_n(r, 4) != 0) rate *= 4;
        if (nl == level) {
            place_static_block(b, w, x, y, z, s);
        } else {
            level = nl;
            if (level < 0) {
                world_set_air(w, x, y, z);
            } else {
                s = bs_with(s, &PROP_LEVEL15, level);
                world_set_state(w, x, y, z, s, SET_SEND_TO_CLIENT);
                world_schedule_update(w, x, y, z, b, rate, 0);
                world_notify_neighbors(w, x, y, z, b, 0);
            }
        }
    } else {
        place_static_block(b, w, x, y, z, s);
    }
    BState below = world_get_state(w, x, y - 1, z);
    if (can_flow_into(b, w, x, y - 1, z, below)) {
        if (m == &MAT_LAVA && blk_material(world_get_state(w, x, y - 1, z)) == &MAT_WATER) {
            world_set_state(w, x, y - 1, z, block_by_id(ID_STONE)->default_state, SET_DEFAULT);
            trigger_mix_effects(w, x, y - 1, z);
            return;
        }
        try_flow_into(b, w, x, y - 1, z, below, level >= 8 ? level : level + 8);
    } else if (level >= 0 && (level == 0 || is_blocked(w, x, y - 1, z))) {
        int dirs = possible_flow_directions(b, w, x, y, z);
        int nl = level + step;
        if (level >= 8) nl = 1;
        if (nl >= 8) return;
        for (int f = FACE_NORTH; f <= FACE_EAST; f++) {
            if (!(dirs & (1 << f))) continue;
            int nx = x + FACE_DX[f], nz = z + FACE_DZ[f];
            try_flow_into(b, w, nx, y, nz, world_get_state(w, nx, y, nz), nl);
        }
    }
}

static void dynamic_added(const Block *b, World *w, int x, int y, int z, BState s) {
    if (!check_for_mixing(b, w, x, y, z, s)) world_schedule_update(w, x, y, z, b, b->cls->tick_rate(b, w), 0);
}

/* ------------------------------------------------------------------ BlockStaticLiquid */
static void static_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    UNUSED(from, fx, fy, fz);
    if (check_for_mixing(b, w, x, y, z, s)) return;
    const Block *dyn = flowing_block(b->material);   /* updateLiquid */
    world_set_state(w, x, y, z, bs_with(dyn->default_state, &PROP_LEVEL15, bs_get(s, &PROP_LEVEL15)), SET_SEND_TO_CLIENT);
    world_schedule_update(w, x, y, z, dyn, b->cls->tick_rate(b, w), 0);
}

static int can_block_burn(World *w, int x, int y, int z) {
    if (unloaded(w, x, y, z)) return 0;
    return blk_material(world_get_state(w, x, y, z))->flammable;
}

static void static_update_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    UNUSED(s);
    if (b->material != &MAT_LAVA || !game_rule(w, "doFireTick")) return;
    int n = jr_next_int_n(r, 3);
    if (n > 0) {
        int px = x, py = y, pz = z;
        for (int i = 0; i < n; i++) {
            int dx = jr_next_int_n(r, 3) - 1;
            int dz = jr_next_int_n(r, 3) - 1;
            px += dx; py += 1; pz += dz;
            if (unloaded(w, px, py, pz)) return;
            const Block *blk = bs_block(world_get_state(w, px, py, pz));
            if (blk->material == &MAT_AIR) {
                int flammable = 0;
                for (int f = 0; f < 6 && !flammable; f++) flammable = can_block_burn(w, px + FACE_DX[f], py + FACE_DY[f], pz + FACE_DZ[f]);
                if (!flammable) continue;
                world_set_state(w, px, py, pz, block_by_id(ID_FIRE)->default_state, SET_DEFAULT);
                return;
            }
            if (blk->material->blocks_movement) return;
        }
    } else {
        for (int i = 0; i < 3; i++) {
            int dx = jr_next_int_n(r, 3) - 1;
            int dz = jr_next_int_n(r, 3) - 1;
            int px = x + dx, pz = z + dz;
            if (unloaded(w, px, y, pz)) return;
            if (!world_is_air(w, px, y + 1, pz) || !can_block_burn(w, px, y, pz)) continue;
            world_set_state(w, px, y + 1, pz, block_by_id(ID_FIRE)->default_state, SET_DEFAULT);
        }
    }
}

#define LIQUID_COMMON \
    .state_from_meta = liquid_from_meta, .meta_from_state = liquid_to_meta, .is_opaque_cube = liquid_opaque, \
    .is_full_cube = liquid_opaque, .render_type = liquid_render_type, .collision_box = blk_no_collision, \
    .should_side_render = liquid_side, .face_shape = blk_shape_undefined, .is_passable = liquid_passable, \
    .can_collide_check = liquid_can_collide, .model_location = blk_no_model, .random_display_tick = liquid_display_tick, \
    .tick_rate = liquid_tick_rate, .item_dropped = blk_no_item, .quantity_dropped = blk_zero_quantity

static const BlockClass DYNAMIC_LIQUID = {
    .java_name = "BlockDynamicLiquid", LIQUID_COMMON,
    .on_block_added = dynamic_added,
    .neighbor_changed = liquid_neighbor,
    .update_tick = dynamic_update_tick,
    .random_tick = dynamic_update_tick,   /* Block.randomTick -> updateTick */
};
static const BlockClass STATIC_LIQUID = {
    .java_name = "BlockStaticLiquid", LIQUID_COMMON,
    .on_block_added = liquid_added,
    .neighbor_changed = static_neighbor,
    .update_tick = static_update_tick,
    .random_tick = static_update_tick,
};

/* ================================================================== BlockFire */
static uint8_t FIRE_ENCOURAGEMENT[4096], FIRE_FLAMMABILITY[4096];

static void set_fire_info(int id, int enc, int flam) { FIRE_ENCOURAGEMENT[id] = (uint8_t)enc; FIRE_FLAMMABILITY[id] = (uint8_t)flam; }

static void fire_init(void) {
    static const int wood[] = {ID_PLANKS, ID_DOUBLE_WOODEN_SLAB, ID_WOODEN_SLAB, ID_FENCE_GATE, 183, 184, 185, 186, 187,
                               ID_FENCE, 188, 189, 190, 191, 192, ID_OAK_STAIRS, ID_BIRCH_STAIRS, ID_SPRUCE_STAIRS,
                               ID_JUNGLE_STAIRS, ID_ACACIA_STAIRS, ID_DARK_OAK_STAIRS};
    for (size_t i = 0; i < sizeof wood / sizeof wood[0]; i++) set_fire_info(wood[i], 5, 20);
    set_fire_info(ID_LOG, 5, 5);
    set_fire_info(ID_LOG2, 5, 5);
    set_fire_info(ID_LEAVES, 30, 60);
    set_fire_info(ID_LEAVES2, 30, 60);
    set_fire_info(ID_BOOKSHELF, 30, 20);
    set_fire_info(ID_TNT, 15, 100);
    set_fire_info(ID_TALLGRASS, 60, 100);
    set_fire_info(ID_DOUBLE_PLANT, 60, 100);
    set_fire_info(ID_YELLOW_FLOWER, 60, 100);
    set_fire_info(ID_RED_FLOWER, 60, 100);
    set_fire_info(ID_DEADBUSH, 60, 100);
    set_fire_info(ID_WOOL, 30, 60);
    set_fire_info(ID_VINE, 15, 100);
    set_fire_info(ID_COAL_BLOCK, 5, 5);
    set_fire_info(ID_HAY_BLOCK, 60, 20);
    set_fire_info(ID_CARPET, 60, 20);
}

static int can_catch_fire(World *w, int x, int y, int z) { return FIRE_ENCOURAGEMENT[BS_ID(world_get_state(w, x, y, z)) & 0xFFF] > 0; }

static int neighbor_can_catch_fire(World *w, int x, int y, int z) {
    for (int f = 0; f < 6; f++) if (can_catch_fire(w, x + FACE_DX[f], y + FACE_DY[f], z + FACE_DZ[f])) return 1;
    return 0;
}

static int neighbor_encouragement(World *w, int x, int y, int z) {
    if (!world_is_air(w, x, y, z)) return 0;
    int n = 0;
    for (int f = 0; f < 6; f++) {
        int e = FIRE_ENCOURAGEMENT[BS_ID(world_get_state(w, x + FACE_DX[f], y + FACE_DY[f], z + FACE_DZ[f])) & 0xFFF];
        if (e > n) n = e;
    }
    return n;
}

static int fire_can_die(World *w, int x, int y, int z) {
    return is_raining_at(w, x, y, z) || is_raining_at(w, x - 1, y, z) || is_raining_at(w, x + 1, y, z) ||
           is_raining_at(w, x, y, z - 1) || is_raining_at(w, x, y, z + 1);
}

static int fire_can_place(const Block *b, World *w, int x, int y, int z) {
    UNUSED(b);
    return top_solid(world_get_state(w, x, y - 1, z)) || neighbor_can_catch_fire(w, x, y, z);
}

static void catch_on_fire(const Block *b, World *w, int x, int y, int z, int chance, JRandom *r, int age) {
    BState st = world_get_state(w, x, y, z);
    int flam = FIRE_FLAMMABILITY[BS_ID(st) & 0xFFF];
    if (jr_next_int_n(r, chance) >= flam) return;
    if (jr_next_int_n(r, age + 10) < 5 && !is_raining_at(w, x, y, z)) {
        int na = age + jr_next_int_n(r, 5) / 4;
        if (na > 15) na = 15;
        world_set_state(w, x, y, z, bs_with(b->default_state, &PROP_AGE15, na), SET_DEFAULT);
    } else {
        world_set_air(w, x, y, z);
    }
    if (BS_ID(st) == ID_TNT) {
        const Block *tnt = bs_block(st);
        tnt->cls->on_player_destroy(tnt, w, x, y, z, bs_with(st, &PROP_EXPLODE, 1));
    }
}

static void fire_update_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    if (!game_rule(w, "doFireTick")) return;
    if (!fire_can_place(b, w, x, y, z)) world_set_air(w, x, y, z);
    int below = BS_ID(world_get_state(w, x, y - 1, z));
    int forever = below == ID_NETHERRACK || below == ID_MAGMA;
    if (w->dimension == 1 && below == ID_BEDROCK) forever = 1;
    int age = bs_get(s, &PROP_AGE15);
    if (!forever && is_raining(w) && fire_can_die(w, x, y, z) && jr_next_float(r) < 0.2f + (float)age * 0.03f) {
        world_set_air(w, x, y, z);
        return;
    }
    if (age < 15) {
        s = bs_with(s, &PROP_AGE15, age + jr_next_int_n(r, 3) / 2);
        world_set_state(w, x, y, z, s, SET_NO_RERENDER);
    }
    world_schedule_update(w, x, y, z, b, b->cls->tick_rate(b, w) + jr_next_int_n(r, 10), 0);
    if (!forever) {
        if (!neighbor_can_catch_fire(w, x, y, z)) {
            if (!top_solid(world_get_state(w, x, y - 1, z)) || age > 3) world_set_air(w, x, y, z);
            return;
        }
        if (!can_catch_fire(w, x, y - 1, z) && age == 15 && jr_next_int_n(r, 4) == 0) {
            world_set_air(w, x, y, z);
            return;
        }
    }
    int humid = climate(w, x, z)->rain > 0.85f;   /* Biome.isHighHumidity */
    int bonus = humid ? -50 : 0;
    catch_on_fire(b, w, x + 1, y, z, 300 + bonus, r, age);
    catch_on_fire(b, w, x - 1, y, z, 300 + bonus, r, age);
    catch_on_fire(b, w, x, y - 1, z, 250 + bonus, r, age);
    catch_on_fire(b, w, x, y + 1, z, 250 + bonus, r, age);
    catch_on_fire(b, w, x, y, z - 1, 300 + bonus, r, age);
    catch_on_fire(b, w, x, y, z + 1, 300 + bonus, r, age);
    for (int i = -1; i <= 1; i++) {
        for (int j = -1; j <= 1; j++) {
            for (int k = -1; k <= 4; k++) {
                if (i == 0 && k == 0 && j == 0) continue;
                int chance = 100;
                if (k > 1) chance += (k - 1) * 100;
                int px = x + i, py = y + k, pz = z + j;
                int enc = neighbor_encouragement(w, px, py, pz);
                if (enc <= 0) continue;
                int n5 = (enc + 40 + w->info.difficulty * 7) / (age + 30);
                if (humid) n5 /= 2;
                if (n5 <= 0 || jr_next_int_n(r, chance) > n5 || (is_raining(w) && fire_can_die(w, px, py, pz))) continue;
                int na = age + jr_next_int_n(r, 5) / 4;
                if (na > 15) na = 15;
                world_set_state(w, px, py, pz, bs_with(s, &PROP_AGE15, na), SET_DEFAULT);
            }
        }
    }
}

static BState fire_actual_state(const Block *b, BState s, World *w, int x, int y, int z) {
    if (top_solid(world_get_state(w, x, y - 1, z)) || can_catch_fire(w, x, y - 1, z)) return b->default_state;
    s = bs_with(s, &PROP_NORTH, can_catch_fire(w, x, y, z - 1));
    s = bs_with(s, &PROP_EAST, can_catch_fire(w, x + 1, y, z));
    s = bs_with(s, &PROP_SOUTH, can_catch_fire(w, x, y, z + 1));
    s = bs_with(s, &PROP_WEST, can_catch_fire(w, x - 1, y, z));
    return bs_with(s, &PROP_UP, can_catch_fire(w, x, y + 1, z));
}

static void fire_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    UNUSED(b, s, from, fx, fy, fz);
    if (!top_solid(world_get_state(w, x, y - 1, z)) && !neighbor_can_catch_fire(w, x, y, z)) world_set_air(w, x, y, z);
}

static void fire_added(const Block *b, World *w, int x, int y, int z, BState s) {
    UNUSED(s);
    if (w->dimension <= 0 && block_portal_try_create(w, x, y, z)) return;
    if (!top_solid(world_get_state(w, x, y - 1, z)) && !neighbor_can_catch_fire(w, x, y, z)) {
        world_set_air(w, x, y, z);
        return;
    }
    world_schedule_update(w, x, y, z, b, b->cls->tick_rate(b, w) + jr_next_int_n(&w->rand, 10), 0);
}

static void smoke(World *w, double px, double py, double pz) { world_spawn_particle(w, P_SMOKE_LARGE, px, py, pz, 0, 0, 0, 0); }

static void fire_display_tick(const Block *b, BState s, World *w, int x, int y, int z, JRandom *r) {
    UNUSED(b, s);
    if (jr_next_int_n(r, 24) == 0) {
        float vol = 1.0f + jr_next_float(r);
        float pitch = jr_next_float(r) * 0.7f + 0.3f;
        world_play_sound(w, NULL, (float)x + 0.5f, (double)((float)y + 0.5f), (double)((float)z + 0.5f), "block.fire.ambient", CAT_BLOCKS, vol, pitch);
    }
    if (top_solid(world_get_state(w, x, y - 1, z)) || can_catch_fire(w, x, y - 1, z)) {
        for (int i = 0; i < 3; i++) {
            double d4 = x + jr_next_double(r);
            double d5 = y + jr_next_double(r) * 0.5 + 0.5;
            double d6 = z + jr_next_double(r);
            smoke(w, d4, d5, d6);
        }
        return;
    }
    const double tenth = (double)0.1f;
    if (can_catch_fire(w, x - 1, y, z)) for (int n = 0; n < 2; n++) {
        double a = x + jr_next_double(r) * tenth, c = y + jr_next_double(r), d = z + jr_next_double(r);
        smoke(w, a, c, d);
    }
    if (can_catch_fire(w, x + 1, y, z)) for (int n = 0; n < 2; n++) {
        double a = (x + 1) - jr_next_double(r) * tenth, c = y + jr_next_double(r), d = z + jr_next_double(r);
        smoke(w, a, c, d);
    }
    if (can_catch_fire(w, x, y, z - 1)) for (int n = 0; n < 2; n++) {
        double a = x + jr_next_double(r), c = y + jr_next_double(r), d = z + jr_next_double(r) * tenth;
        smoke(w, a, c, d);
    }
    if (can_catch_fire(w, x, y, z + 1)) for (int n = 0; n < 2; n++) {
        double a = x + jr_next_double(r), c = y + jr_next_double(r), d = (z + 1) - jr_next_double(r) * tenth;
        smoke(w, a, c, d);
    }
    if (can_catch_fire(w, x, y + 1, z)) for (int n = 0; n < 2; n++) {
        double a = x + jr_next_double(r), c = (y + 1) - jr_next_double(r) * tenth, d = z + jr_next_double(r);
        smoke(w, a, c, d);
    }
}

static BState fire_from_meta(const Block *b, int meta) { return bs_with(b->default_state, &PROP_AGE15, meta & 15); }
static int fire_to_meta(const Block *b, BState s) { UNUSED(b); return bs_get(s, &PROP_AGE15); }
static int fire_tick_rate(const Block *b, World *w) { UNUSED(b, w); return 30; }
static int never_collide(const Block *b, BState s, int liquid) { UNUSED(b, s, liquid); return 0; }
static int fire_model(const Block *b, BState s, char *file, int fl, char *variant, int vl) {
    static const Property *const ignore[] = {&PROP_AGE15, NULL};
    snprintf(file, (size_t)fl, "%s", b->name);
    block_property_string(s, ignore, variant, vl);
    return 1;
}

static const BlockClass FIRE = {
    .java_name = "BlockFire",
    .state_from_meta = fire_from_meta,
    .meta_from_state = fire_to_meta,
    .actual_state = fire_actual_state,
    .is_opaque_cube = liquid_opaque,
    .is_full_cube = liquid_opaque,
    .collision_box = blk_no_collision,
    .face_shape = blk_shape_undefined,
    .can_collide_check = never_collide,
    .model_location = fire_model,
    .can_place_at = fire_can_place,
    .on_block_added = fire_added,
    .neighbor_changed = fire_neighbor,
    .update_tick = fire_update_tick,
    .random_tick = fire_update_tick,
    .random_display_tick = fire_display_tick,
    .tick_rate = fire_tick_rate,
    .quantity_dropped = blk_zero_quantity,
};

/* ================================================================== BlockPortal */
typedef struct {
    World *w;
    int axis_z;               /* PROP_HAXIS index: 0 = x, 1 = z */
    Facing left, right;
    int portal_count, has_bottom_left, bx, by, bz, height, width;
} PortalSize;

static int portal_empty(BState s) { int id = BS_ID(s); return bs_block(s)->material == &MAT_AIR || id == ID_FIRE || id == ID_PORTAL; }
static int id_at(World *w, int x, int y, int z) { return BS_ID(world_get_state(w, x, y, z)); }

static int portal_edge_distance(PortalSize *p, int x, int y, int z, Facing f) {
    int n;
    for (n = 0; n < 22; n++) {
        int px = x + FACE_DX[f] * n, pz = z + FACE_DZ[f] * n;
        if (!portal_empty(world_get_state(p->w, px, y, pz)) || id_at(p->w, px, y - 1, pz) != ID_OBSIDIAN) break;
    }
    return id_at(p->w, x + FACE_DX[f] * n, y, z + FACE_DZ[f] * n) == ID_OBSIDIAN ? n : 0;
}

static int portal_calc_height(PortalSize *p) {
    int n;
    for (p->height = 0; p->height < 21; p->height++) {
        for (n = 0; n < p->width; n++) {
            int px = p->bx + FACE_DX[p->right] * n, py = p->by + p->height, pz = p->bz + FACE_DZ[p->right] * n;
            BState s = world_get_state(p->w, px, py, pz);
            if (!portal_empty(s)) goto done;
            if (BS_ID(s) == ID_PORTAL) p->portal_count++;
            if (n == 0) {
                if (id_at(p->w, px + FACE_DX[p->left], py, pz + FACE_DZ[p->left]) != ID_OBSIDIAN) goto done;
            } else if (n == p->width - 1) {
                if (id_at(p->w, px + FACE_DX[p->right], py, pz + FACE_DZ[p->right]) != ID_OBSIDIAN) goto done;
            }
        }
    }
done:
    for (n = 0; n < p->width; n++) {
        if (id_at(p->w, p->bx + FACE_DX[p->right] * n, p->by + p->height, p->bz + FACE_DZ[p->right] * n) == ID_OBSIDIAN) continue;
        p->height = 0;
        break;
    }
    if (p->height > 21 || p->height < 3) {
        p->has_bottom_left = 0;
        p->width = 0;
        p->height = 0;
        return 0;
    }
    return p->height;
}

static void portal_size_init(PortalSize *p, World *w, int x, int y, int z, int axis_z) {
    memset(p, 0, sizeof *p);
    p->w = w;
    p->axis_z = axis_z;
    p->left = axis_z ? FACE_NORTH : FACE_EAST;
    p->right = axis_z ? FACE_SOUTH : FACE_WEST;
    int oy = y;
    while (y > oy - 21 && y > 0 && portal_empty(world_get_state(w, x, y - 1, z))) y--;
    int n = portal_edge_distance(p, x, y, z, p->left) - 1;
    if (n >= 0) {
        p->has_bottom_left = 1;
        p->bx = x + FACE_DX[p->left] * n;
        p->by = y;
        p->bz = z + FACE_DZ[p->left] * n;
        p->width = portal_edge_distance(p, p->bx, p->by, p->bz, p->right);
        if (p->width < 2 || p->width > 21) {
            p->has_bottom_left = 0;
            p->width = 0;
        }
    }
    if (p->has_bottom_left) p->height = portal_calc_height(p);
}

static int portal_valid(const PortalSize *p) {
    return p->has_bottom_left && p->width >= 2 && p->width <= 21 && p->height >= 3 && p->height <= 21;
}

static void portal_place(const PortalSize *p) {
    BState s = bs_with(block_by_id(ID_PORTAL)->default_state, &PROP_HAXIS, p->axis_z);
    for (int i = 0; i < p->width; i++)
        for (int j = 0; j < p->height; j++)
            world_set_state(p->w, p->bx + FACE_DX[p->right] * i, p->by + j, p->bz + FACE_DZ[p->right] * i, s, SET_SEND_TO_CLIENT);
}

int block_portal_try_create(World *w, int x, int y, int z) {
    PortalSize p;
    for (int axis = 0; axis < 2; axis++) {
        portal_size_init(&p, w, x, y, z, axis);
        if (portal_valid(&p) && p.portal_count == 0) {
            portal_place(&p);
            return 1;
        }
    }
    return 0;
}

/* BlockPortal.createPatternHelper. The portal's Size along X is tried first (forwards then lies on Z: north or
 * south), then along Z (east or west); with neither valid it is the 1 x 1 x 1 helper at the block itself, facing
 * north. A valid portal faces whichever of its two sides has fewer blocks that are not air in the layer right in
 * front of it (translateOffset(i, j, 1) over width x height), the positive side on a tie; the front top left is the
 * top corner from which forwards.rotateY() runs across the portal. */
void block_portal_pattern(World *w, int x, int y, int z, PortalPattern *out) {
    PortalSize p;
    int facing_x = 0;                                  /* the axis forwards lies on (Z for a portal along X) */
    portal_size_init(&p, w, x, y, z, 0);
    if (!portal_valid(&p)) { facing_x = 1; portal_size_init(&p, w, x, y, z, 1); }
    if (!portal_valid(&p)) {
        out->forwards = FACE_NORTH;
        out->top_left_x = x; out->top_left_y = y; out->top_left_z = z;
        out->width = out->height = 1;
        return;
    }
    Facing e = facing_rotate_y_ccw(p.right);
    int e_positive = FACE_DX[e] + FACE_DZ[e] > 0;
    int tx = p.bx, ty = p.by + p.height - 1, tz = p.bz;          /* bottomLeft.up(height - 1) */
    int fx = tx + FACE_DX[p.right] * (p.width - 1), fz = tz + FACE_DZ[p.right] * (p.width - 1);
    int count[2] = {0, 0};                                       /* AxisDirection.POSITIVE, NEGATIVE */
    for (int ad = 0; ad < 2; ad++) {
        int positive = ad == 0;
        int cx = e_positive == positive ? tx : fx, cz = e_positive == positive ? tz : fz;
        Facing fwd = facing_x ? (positive ? FACE_EAST : FACE_WEST) : (positive ? FACE_SOUTH : FACE_NORTH);
        Facing palm = facing_rotate_y(fwd);                      /* forwards x up */
        for (int i = 0; i < p.width; i++)
            for (int j = 0; j < p.height; j++) {
                BState s = world_get_state(w, cx + FACE_DX[palm] * i + FACE_DX[fwd], ty - j, cz + FACE_DZ[palm] * i + FACE_DZ[fwd]);
                if (bs_block(s)->material != &MAT_AIR) count[ad]++;
            }
    }
    int positive = !(count[1] < count[0]);
    out->forwards = facing_x ? (positive ? FACE_EAST : FACE_WEST) : (positive ? FACE_SOUTH : FACE_NORTH);
    out->top_left_x = e_positive == positive ? tx : fx;
    out->top_left_y = ty;
    out->top_left_z = e_positive == positive ? tz : fz;
    out->width = p.width;
    out->height = p.height;
}

static AABB portal_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    UNUSED(b, w, x, y, z);
    return bs_get(s, &PROP_HAXIS) == 0 ? aabb(0.0, 0.0, 0.375, 1.0, 1.0, 0.625) : aabb(0.375, 0.0, 0.0, 0.625, 1.0, 1.0);
}

/* BlockPortal.updateTick: a zombie pigman walks out of an overworld portal. The RNG draws are unchanged
 * (nextInt(2000) < difficulty); entity_summon is ItemMonsterPlacer.spawnCreature (random yaw + onInitialSpawn
 * + playLivingSound). Entity.getPortalCooldown() is 300. */
static void portal_update_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    UNUSED(b, s);
    if (!(w->dimension == 0 && game_rule(w, "doMobSpawning"))) return;
    if (jr_next_int_n(r, 2000) >= w->info.difficulty) return;
    int by = y;
    while (by > 0) {
        BState bs = world_get_state(w, x, by, z);
        const Block *bb = bs_block(bs);
        if (bb->cls->is_top_solid(bb, bs)) break;
        by--;
    }
    if (y > 0 && !blk_is_normal_cube(world_get_state(w, x, by + 1, z))) {
        Entity *e = entity_summon(w, "zombie_pigman", (double)x + 0.5, (double)by + 1.1, (double)z + 0.5);
        if (e) e->portal_cooldown = 300;
    }
}

static void portal_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    UNUSED(b, from, fx, fy, fz);
    PortalSize p;
    portal_size_init(&p, w, x, y, z, bs_get(s, &PROP_HAXIS));
    if (!portal_valid(&p) || p.portal_count < p.width * p.height) world_set_state(w, x, y, z, BS_AIR, SET_DEFAULT);
}

static int portal_side(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    x += FACE_DX[side]; y += FACE_DY[side]; z += FACE_DZ[side];
    int axis_z = bs_get(s, &PROP_HAXIS);
    if (axis_z && side != FACE_EAST && side != FACE_WEST) return 0;
    if (!axis_z && side != FACE_SOUTH && side != FACE_NORTH) return 0;
    int id = b->id;
    int w1 = id_at(w, x - 1, y, z) == id && id_at(w, x - 2, y, z) != id;
    int e1 = id_at(w, x + 1, y, z) == id && id_at(w, x + 2, y, z) != id;
    int n1 = id_at(w, x, y, z - 1) == id && id_at(w, x, y, z - 2) != id;
    int s1 = id_at(w, x, y, z + 1) == id && id_at(w, x, y, z + 2) != id;
    int xs = w1 || e1 || !axis_z;
    int zs = n1 || s1 || axis_z;
    if (xs && (side == FACE_WEST || side == FACE_EAST)) return 1;
    return zs && (side == FACE_NORTH || side == FACE_SOUTH);
}

/* BlockPortal / BlockEndPortal.onEntityCollidedWithBlock: !isRiding() && !isBeingRidden() && isNonBoss() */
static int portal_takes(const Entity *e) {
    return !e->riding && e->passenger_count == 0 && !(e->type && (e->type->flags & ETF_BOSS));
}

static void portal_collision(const Block *b, World *w, int x, int y, int z, BState s, Entity *e) {
    UNUSED(b, w, s);
    if (portal_takes(e)) entity_set_portal(e, x, y, z);
}

static void portal_display_tick(const Block *b, BState s, World *w, int x, int y, int z, JRandom *r) {
    UNUSED(s);
    if (jr_next_int_n(r, 100) == 0) {
        float pitch = jr_next_float(r) * 0.4f + 0.8f;
        world_play_sound(w, NULL, x + 0.5, y + 0.5, z + 0.5, "block.portal.ambient", CAT_BLOCKS, 0.5f, pitch);
    }
    for (int i = 0; i < 4; i++) {
        double d = (float)x + jr_next_float(r);
        double d2 = (float)y + jr_next_float(r);
        double d3 = (float)z + jr_next_float(r);
        double d4 = ((double)jr_next_float(r) - 0.5) * 0.5;
        double d5 = ((double)jr_next_float(r) - 0.5) * 0.5;
        double d6 = ((double)jr_next_float(r) - 0.5) * 0.5;
        int n = jr_next_int_n(r, 2) * 2 - 1;
        if (id_at(w, x - 1, y, z) == b->id || id_at(w, x + 1, y, z) == b->id) {
            d3 = z + 0.5 + 0.25 * (double)n;
            d6 = jr_next_float(r) * 2.0f * (float)n;
        } else {
            d = x + 0.5 + 0.25 * (double)n;
            d4 = jr_next_float(r) * 2.0f * (float)n;
        }
        world_spawn_particle(w, P_PORTAL, d, d2, d3, d4, d5, d6, 0);
    }
}

static BState portal_from_meta(const Block *b, int meta) { return bs_with(b->default_state, &PROP_HAXIS, (meta & 3) == 2 ? 1 : 0); }
static int portal_to_meta(const Block *b, BState s) { UNUSED(b); return bs_get(s, &PROP_HAXIS) ? 2 : 1; }

static const BlockClass PORTAL = {
    .java_name = "BlockPortal",
    .state_from_meta = portal_from_meta,
    .meta_from_state = portal_to_meta,
    .is_opaque_cube = liquid_opaque,     /* BlockBreakable */
    .is_full_cube = liquid_opaque,
    .bounding_box = portal_bb,
    .collision_box = blk_no_collision,
    .should_side_render = portal_side,
    .face_shape = blk_shape_undefined,
    .on_entity_collision = portal_collision,
    .neighbor_changed = portal_neighbor,
    .update_tick = portal_update_tick,
    .random_tick = portal_update_tick,
    .random_display_tick = portal_display_tick,
    .quantity_dropped = blk_zero_quantity,
    .pick_item = no_pick,
};

/* ================================================================== BlockEndPortal / BlockEndGateway */
static RenderType invisible(const Block *b, BState s) { UNUSED(b, s); return RENDER_INVISIBLE; }
static AABB end_portal_bb(const Block *b, BState s, World *w, int x, int y, int z) { UNUSED(b, s, w, x, y, z); return aabb(0, 0, 0, 1, 0.75, 1); }
static void no_boxes(const Block *b, BState s, World *w, int x, int y, int z, AABB mask, BoxList *out) { UNUSED(b, s, w, x, y, z, mask, out); }
static int end_portal_side(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    return side == FACE_DOWN ? block_default_should_side_render(b, s, w, x, y, z, side) : 0;
}
static void end_portal_collision(const Block *b, World *w, int x, int y, int z, BState s, Entity *e) {
    if (w->is_remote) return;
    if (portal_takes(e) && aabb_intersects(e->bb, aabb_offset(b->cls->bounding_box(b, s, w, x, y, z), x, y, z)))
        entity_change_dimension(e, 1);
}
static void end_portal_display_tick(const Block *b, BState s, World *w, int x, int y, int z, JRandom *r) {
    UNUSED(b, s);
    double d = (float)x + jr_next_float(r);
    double d2 = (float)y + 0.8f;
    double d3 = (float)z + jr_next_float(r);
    world_spawn_particle(w, P_SMOKE_NORMAL, d, d2, d3, 0, 0, 0, 0);
}

static const BlockClass END_PORTAL = {
    .java_name = "BlockEndPortal",
    .is_opaque_cube = liquid_opaque,
    .is_full_cube = liquid_opaque,
    .render_type = invisible,
    .bounding_box = end_portal_bb,
    .add_collision_boxes = no_boxes,
    .should_side_render = end_portal_side,
    .face_shape = blk_shape_undefined,
    .model_location = blk_no_model,
    .on_entity_collision = end_portal_collision,
    .random_display_tick = end_portal_display_tick,
    .quantity_dropped = blk_zero_quantity,
    .pick_item = no_pick,
};

static int gateway_side(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    UNUSED(b, s);
    BState n = world_get_state(w, x + FACE_DX[side], y + FACE_DY[side], z + FACE_DZ[side]);
    return !blk_opaque(n) && BS_ID(n) != ID_END_GATEWAY;
}
static void gateway_display_tick(const Block *b, BState s, World *w, int x, int y, int z, JRandom *r) {
    int amount = 0;   /* TileEntityEndGateway.getParticleAmount */
    for (int f = 0; f < 6; f++) amount += b->cls->should_side_render(b, b->default_state, w, x, y, z, (Facing)f) ? 1 : 0;
    UNUSED(s);
    for (int i = 0; i < amount; i++) {
        double d = (float)x + jr_next_float(r);
        double d2 = (float)y + jr_next_float(r);
        double d3 = (float)z + jr_next_float(r);
        double d4 = ((double)jr_next_float(r) - 0.5) * 0.5;
        double d5 = ((double)jr_next_float(r) - 0.5) * 0.5;
        double d6 = ((double)jr_next_float(r) - 0.5) * 0.5;
        int n = jr_next_int_n(r, 2) * 2 - 1;
        if (jr_next_bool(r)) {
            d3 = z + 0.5 + 0.25 * (double)n;
            d6 = jr_next_float(r) * 2.0f * (float)n;
        } else {
            d = x + 0.5 + 0.25 * (double)n;
            d4 = jr_next_float(r) * 2.0f * (float)n;
        }
        world_spawn_particle(w, P_PORTAL, d, d2, d3, d4, d5, d6, 0);
    }
}

static const BlockClass END_GATEWAY = {
    .java_name = "BlockEndGateway",
    .is_opaque_cube = liquid_opaque,
    .is_full_cube = liquid_opaque,
    .render_type = invisible,
    .collision_box = blk_no_collision,
    .should_side_render = gateway_side,
    .face_shape = blk_shape_undefined,
    .model_location = blk_no_model,
    .random_display_tick = gateway_display_tick,
    .quantity_dropped = blk_zero_quantity,
    .pick_item = no_pick,
};

/* ================================================================== BlockEndPortalFrame */
static const AABB FRAME_AABB = {0.0, 0.0, 0.0, 1.0, 0.8125, 1.0};
static const AABB FRAME_EYE_AABB = {0.3125, 0.8125, 0.3125, 0.6875, 1.0, 0.6875};

static AABB frame_bb(const Block *b, BState s, World *w, int x, int y, int z) { UNUSED(b, s, w, x, y, z); return FRAME_AABB; }
static void frame_boxes(const Block *b, BState s, World *w, int x, int y, int z, AABB mask, BoxList *out) {
    UNUSED(b, s);
    block_add_box_if_intersects(x, y, z, mask, out, FRAME_AABB);
    if (bs_get(world_get_state(w, x, y, z), &PROP_EYE) == 1) block_add_box_if_intersects(x, y, z, mask, out, FRAME_EYE_AABB);
}
static BState frame_placement(const Block *b, World *w, int x, int y, int z, Facing face, float hx, float hy, float hz, int meta, Entity *placer) {
    UNUSED(w, x, y, z, face, hx, hy, hz, meta);
    BState s = bs_with(b->default_state, &PROP_HFACING, face_to_hf(FACE_OPPOSITE[entity_horizontal_facing(placer)]));
    return bs_with(s, &PROP_EYE, 0);
}
static int frame_has_comparator(const Block *b, BState s) { UNUSED(b, s); return 1; }
static int frame_comparator(const Block *b, BState s, World *w, int x, int y, int z) { UNUSED(b, w, x, y, z); return bs_get(s, &PROP_EYE) == 1 ? 15 : 0; }
static BState frame_from_meta(const Block *b, int meta) {
    return bs_with(bs_with(b->default_state, &PROP_EYE, (meta & 4) != 0), &PROP_HFACING, hf_from_horizontal_index(meta & 3));
}
static int frame_to_meta(const Block *b, BState s) {
    UNUSED(b);
    return hf_to_horizontal_index(bs_get(s, &PROP_HFACING)) | (bs_get(s, &PROP_EYE) == 1 ? 4 : 0);
}
static FaceShape frame_shape(const Block *b, BState s, World *w, int x, int y, int z, Facing f) {
    UNUSED(b, s, w, x, y, z);
    return f == FACE_DOWN ? SHAPE_SOLID : SHAPE_UNDEFINED;
}

static const BlockClass END_PORTAL_FRAME = {
    .java_name = "BlockEndPortalFrame",
    .state_from_meta = frame_from_meta,
    .meta_from_state = frame_to_meta,
    .is_opaque_cube = liquid_opaque,
    .is_full_cube = liquid_opaque,
    .bounding_box = frame_bb,
    .add_collision_boxes = frame_boxes,
    .face_shape = frame_shape,
    .state_for_placement = frame_placement,
    .item_dropped = blk_no_item,
    .has_comparator_output = frame_has_comparator,
    .comparator_output = frame_comparator,
};

/* ================================================================== registration */
static Block *reg_liquid(int id, const char *name, const BlockClass *cls, const Material *m, int random_ticks) {
    Block *b = block_register(id, name, cls, m, 1, &PROP_LEVEL15);
    b->default_state = bs_with(b->default_state, &PROP_LEVEL15, 0);
    if (random_ticks) b->flags |= BF_TICKS_RANDOMLY;
    block_set_hardness(b, 100.0f);
    if (m == &MAT_WATER) {
        b->light_opacity = 3;
        b->translation_key = "water";
        b->layer = LAYER_TRANSLUCENT;
    } else {
        block_set_light_level(b, 1.0f);
        b->translation_key = "lava";
    }
    b->flags |= BF_NO_STATS;
    b->item_id = -1;
    return b;
}

void blocks_register_liquids(void) {
    Block *b;

    reg_liquid(8, "flowing_water", &DYNAMIC_LIQUID, &MAT_WATER, 1);
    reg_liquid(9, "water", &STATIC_LIQUID, &MAT_WATER, 0);
    reg_liquid(10, "flowing_lava", &DYNAMIC_LIQUID, &MAT_LAVA, 1);
    reg_liquid(11, "lava", &STATIC_LIQUID, &MAT_LAVA, 1);

    b = block_register(51, "fire", &FIRE, &MAT_FIRE, 6, &PROP_AGE15, &PROP_NORTH, &PROP_EAST, &PROP_SOUTH, &PROP_WEST, &PROP_UP);
    b->flags |= BF_TICKS_RANDOMLY;
    block_set_hardness(b, 0.0f);
    block_set_light_level(b, 1.0f);
    b->sound = SOUND_CLOTH;
    b->translation_key = "fire";
    b->flags |= BF_NO_STATS;
    b->layer = LAYER_CUTOUT;
    b->item_id = -1;
    fire_init();

    b = block_register(90, "portal", &PORTAL, &MAT_PORTAL, 1, &PROP_HAXIS);
    b->default_state = bs_with(b->default_state, &PROP_HAXIS, 0);
    b->flags |= BF_TICKS_RANDOMLY;
    block_set_hardness(b, -1.0f);
    b->sound = SOUND_GLASS;
    block_set_light_level(b, 0.75f);
    b->translation_key = "portal";
    b->layer = LAYER_TRANSLUCENT;
    b->item_id = -1;

    b = block_register(119, "end_portal", &END_PORTAL, &MAT_PORTAL, 0);
    b->flags |= BF_HAS_TILE_ENTITY;
    block_set_light_level(b, 1.0f);
    block_set_hardness(b, -1.0f);
    block_set_resistance(b, 6000000.0f);
    b->item_id = -1;

    b = block_register(120, "end_portal_frame", &END_PORTAL_FRAME, &MAT_ROCK, 2, &PROP_HFACING, &PROP_EYE);
    b->default_state = bs_with(bs_with(b->default_state, &PROP_HFACING, face_to_hf(FACE_NORTH)), &PROP_EYE, 0);
    b->sound = SOUND_GLASS;
    block_set_light_level(b, 0.125f);
    block_set_hardness(b, -1.0f);
    b->translation_key = "endPortalFrame";
    block_set_resistance(b, 6000000.0f);

    b = block_register(209, "end_gateway", &END_GATEWAY, &MAT_PORTAL, 0);
    b->flags |= BF_HAS_TILE_ENTITY;
    block_set_light_level(b, 1.0f);
    block_set_hardness(b, -1.0f);
    block_set_resistance(b, 6000000.0f);
    b->item_id = -1;
}
