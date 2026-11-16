/* mod_lua_fluid.c - [luafluid] the C half of mod_lua_fluid.lua: Forge's fluid system (net.minecraftforge.fluids) for
 * the Lua mods, on the engine hooks the Forge layer's fluids use.
 *
 *   world reads      __sys.fl_at and the writes the flow code makes on every scheduled tick of a fluid block
 *                    (BlockFluidClassic / BlockFluidFinite.updateTick, in the .lua): a block's id, metadata and the
 *                    material facts canDisplace asks, setBlockState with its flags, scheduleUpdate, the neighbours
 *                    told, dropBlockAsItem, World.rand
 *   a fluid block    what the engine asks a block of a Lua fluid without calling Lua, from any thread: how full it is
 *                    and how it pushes an entity (mods.h g_forge_fluid_hook, chained in front of the Forge layer's:
 *                    BlockFluidBase.getFilledPercentage / modifyAcceleration / getFlowVector), its light per state
 *                    (getLightValue: the quanta's share of the fluid's luminosity), which faces it draws
 *                    (shouldSideBeRendered) and the corner heights its model is built from (getExtendedState)
 *   buckets          the vanilla bucket filling from a Lua fluid's source (FillBucketEvent, as UniversalBucket's
 *                    handler answers it), and the players' hands and inventories FluidUtil works with
 *
 * Nothing here is installed until a mod registers a fluid block (__sys.fl_block): a game with no Lua fluid has the
 * engine's own behaviour, untouched. Everything the engine calls in here that runs Lua takes the bus lock; what
 * answers the entities and the mesher reads the world and the table below only. */
#include "mods.h"
#include "util.h"

#ifdef SC_HAVE_LUA

#include "block.h"
#include "entity.h"
#include "entity_internal.h"
#include "game.h"
#include "item.h"
#include "player.h"
#include "server.h"
#include "stats.h"
#include "world.h"
#include <lauxlib.h>
#include <lua.h>
#include "mod_lua_internal.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

World *sv_world(int dim);                  /* server_net.c */
int server_is_running(void);
RayHit player_ray_trace_liquid(Entity *player, int stop_on_liquid);   /* glue.c */
void block_drop_as_item(const Block *b, World *w, int x, int y, int z, BState s, int fortune);   /* blocks_terrain.c */
int  block_is_exception_for_attaching(const Block *b);
float liquid_height_percent(int level);    /* blocks_liquids.c: BlockLiquid.getLiquidHeightPercent */

void modlua_fluid_sys(lua_State *ls);
void modlua_fluid_close(void);

enum { CAT_BLOCKS = 4, CAT_PLAYERS = 7 };
enum { PARTICLE_SMOKE_LARGE = 12 };
enum { FL_STICKY_PISTON = 29, FL_PISTON = 33, FL_PISTON_HEAD = 34 };

/* ================================================================== the Lua fluid blocks, as C sees them */

/* a block of sc.fluids.block: BlockFluidBase's numbers (quantaPerBlock, densityDir, maxScaledLight), and the class
 * of its own it is given (its light per state and its faces), with the one it had */
typedef struct {
    int finite;                 /* BlockFluidFinite, else BlockFluidClassic */
    int quanta;                 /* quantaPerBlock, 1..16 */
    float quanta_f, fraction;   /* quantaPerBlockFloat, quantaFraction = quanta / (quanta + 1) */
    int density, dir;           /* density and densityDir: -1 for a fluid that flows down, 1 for one that rises */
    int light;                  /* maxScaledLight */
    BlockClass *cls;
    const BlockClass *orig;
} FluidBlk;

static FluidBlk *g_fb[4096];
static int g_fb_count;
static int (*g_prev_hook)(int op, const Block *b, World *w, int x, int y, int z, double *out);
static int g_bucket_listening, g_bucket_on;

static const FluidBlk *fb_of(const Block *b) { return b && b->id > 0 && b->id < 4096 ? g_fb[b->id] : NULL; }

/* Block.isAir: the material's (Forge's default, which no vanilla block overrides) */
static int is_air(BState s) { return blk_material(s) == &MAT_AIR; }
/* BlockFluidBase.isFluid: a liquid's material or an IFluidBlock */
static int is_fluid(BState s) { return blk_material(s)->liquid || (bs_block(s)->flags & BF_MOD_FLUID); }
/* a BlockLiquid: vanilla's four and a mod's subclass of it */
static int is_block_liquid(const Block *b) { return (b->id >= 8 && b->id <= 11) || (b->flags & BF_MOD_LIQUID); }
static int meta_of(BState s) { const Block *b = bs_block(s); return b->cls->meta_from_state(b, s); }

/* BlockFluidClassic / BlockFluidFinite.getQuantaValue: 0 for air, -1 for any other block, else from the level */
static int quanta_value(const FluidBlk *f, int id, World *w, int x, int y, int z) {
    BState s = world_get_state(w, x, y, z);
    if (is_air(s)) return 0;
    if (BS_ID(s) != id) return -1;
    return f->finite ? meta_of(s) + 1 : f->quanta - meta_of(s);
}
/* hasVerticalFlow: the same block on the side the fluid comes from (above one that falls) */
static int has_vertical_flow(int id, World *w, int x, int y, int z, int dir) {
    return BS_ID(world_get_state(w, x, y - dir, z)) == id;
}
/* getEffectiveQuanta: a part-full block with the fluid falling into it counts as full */
static int effective_quanta(const FluidBlk *f, int id, World *w, int x, int y, int z) {
    int q = quanta_value(f, id, w, x, y, z);
    return q > 0 && q < f->quanta && has_vertical_flow(id, w, x, y, z, f->dir) ? f->quanta : q;
}
static int flow_decay(const FluidBlk *f, int id, World *w, int x, int y, int z) {
    return f->quanta - effective_quanta(f, id, w, x, y, z);
}

/* getFilledPercentage(IBlockAccess, pos): negative for a gas, which hangs from the top of its block */
static float filled_percentage(const FluidBlk *f, int id, World *w, int x, int y, int z) {
    int q = effective_quanta(f, id, w, x, y, z);
    float r = ((float)q + 1.0f) / (f->quanta_f + 1.0f);
    return r * (f->density > 0 ? 1.0f : -1.0f);
}

/* Vec3d.normalize: MathHelper.sqrt is a float's */
static void vnorm(double v[3]) {
    double d = (float)sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (d < 1.0E-4) { v[0] = v[1] = v[2] = 0.0; return; }
    v[0] /= d; v[1] /= d; v[2] /= d;
}

/* causesDownwardCurrent(world, pos, face) */
static int causes_down(int id, World *w, int x, int y, int z, Facing face, int dir) {
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    if (b->id == id) return 0;
    if (face == (dir < 0 ? FACE_UP : FACE_DOWN)) return 1;
    if (b->material == &MAT_ICE) return 0;
    /* isExceptBlockForAttachWithPiston || BlockStairs */
    int flag = block_is_exception_for_attaching(b) || b->id == FL_PISTON || b->id == FL_STICKY_PISTON ||
               b->id == FL_PISTON_HEAD || (b->cls->java_name && !strcmp(b->cls->java_name, "BlockStairs"));
    return !flag && b->cls->face_shape(b, s, w, x, y, z, face) == SHAPE_SOLID;
}

/* EnumFacing.Plane.HORIZONTAL, in its order */
static const Facing PLANE_H[4] = {FACE_NORTH, FACE_EAST, FACE_SOUTH, FACE_WEST};

/* getFlowVector */
static void flow_vector(const FluidBlk *f, int id, World *w, int x, int y, int z, double v[3]) {
    int decay = flow_decay(f, id, w, x, y, z);
    v[0] = v[1] = v[2] = 0.0;
    for (int i = 0; i < 4; i++) {
        Facing side = PLANE_H[i];
        int ox = x + FACE_DX[side], oz = z + FACE_DZ[side];
        int other = flow_decay(f, id, w, ox, y, oz);
        if (other >= f->quanta) {
            if (!blk_material(world_get_state(w, ox, y, oz))->blocks_movement) {
                other = flow_decay(f, id, w, ox, y + f->dir, oz);
                if (other < f->quanta) {
                    int power = other - (decay - f->quanta);
                    v[0] += FACE_DX[side] * power;
                    v[2] += FACE_DZ[side] * power;
                }
            }
        } else {
            int power = other - decay;
            v[0] += FACE_DX[side] * power;
            v[2] += FACE_DZ[side] * power;
        }
    }
    if (has_vertical_flow(id, w, x, y, z, f->dir)) {
        for (int i = 0; i < 4; i++) {
            Facing side = PLANE_H[i];
            int ox = x + FACE_DX[side], oz = z + FACE_DZ[side];
            if (causes_down(id, w, ox, y, oz, side, f->dir) || causes_down(id, w, ox, y - f->dir, oz, side, f->dir)) {
                vnorm(v);
                v[1] += 6.0 * f->dir;
                break;
            }
        }
    }
    vnorm(v);
}

/* the engine's question of a Forge fluid (mods.h g_forge_fluid_hook): ours answered, any other passed on */
static int fluid_hook(int op, const Block *b, World *w, int x, int y, int z, double *out) {
    const FluidBlk *f = fb_of(b);
    if (!f || !w) return g_prev_hook ? g_prev_hook(op, b, w, x, y, z, out) : 0;
    if (op == 0) { out[0] = filled_percentage(f, b->id, w, x, y, z); return 1; }
    /* modifyAcceleration of a zero motion: densityDir > 0 ? vec : vec.add(getFlowVector) */
    if (f->dir > 0) { out[0] = out[1] = out[2] = 0.0; return 1; }
    flow_vector(f, b->id, w, x, y, z, out);
    return 1;
}

/* getLightValue: maxScaledLight 0 is the block's own, else getQuantaPercentage * maxScaledLight */
static int fl_light_value(const Block *b, BState s) {
    const FluidBlk *f = fb_of(b);
    if (!f) return 0;
    if (!f->light) return f->orig->light_value(b, s);
    int q = f->finite ? meta_of(s) + 1 : f->quanta - meta_of(s);
    return (int)(((float)q / f->quanta_f) * (float)f->light);
}

/* shouldSideBeRendered: never against the same material, always on top (the bottom of a gas), else Block's */
static int fl_should_side_render(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    const FluidBlk *f = fb_of(b);
    BState n = world_get_state(w, x + FACE_DX[side], y + FACE_DY[side], z + FACE_DZ[side]);
    if (blk_material(n) == blk_material(s)) return 0;
    if (f && side == (f->dir < 0 ? FACE_UP : FACE_DOWN)) return 1;
    return f ? f->orig->should_side_render(b, s, w, x, y, z, side) : 1;
}

/* the hook, ours, in front of whatever was there; again when someone installed theirs over it (the Forge layer
 * starts after the Lua mods load) */
static void hook_check(void) {
    if (!g_fb_count || g_forge_fluid_hook == fluid_hook) return;
    g_prev_hook = g_forge_fluid_hook;
    g_forge_fluid_hook = fluid_hook;
}

/* ================================================================== the primitives */

static World *cur(lua_State *ls) { return need_world(ls); }
static int ci(lua_State *ls, int i) { return (int)luaL_checknumber(ls, i); }

/* __sys.fl_block(id, finite, quanta, density, max_scaled_light): a block of sc.fluids.block, its numbers */
static int l_fl_block(lua_State *ls) {
    int id = ci(ls, 1);
    Block *b = id > 0 && id < 4096 ? BLOCKS[id] : NULL;
    if (!b) return luaL_error(ls, "no block %d", id);
    FluidBlk *f = g_fb[id];
    if (!f) {
        f = xcalloc(1, sizeof *f);
        f->orig = b->cls;
        f->cls = xmalloc(sizeof *f->cls);
        *f->cls = *b->cls;
        f->cls->light_value = fl_light_value;
        f->cls->should_side_render = fl_should_side_render;
        b->cls = f->cls;
        g_fb[id] = f;
        g_fb_count++;
    }
    f->finite = lua_toboolean(ls, 2);
    f->quanta = ci(ls, 3);
    if (f->quanta > 16 || f->quanta < 1) f->quanta = 8;   /* setQuantaPerBlock */
    f->quanta_f = (float)f->quanta;
    f->fraction = (float)f->quanta / ((float)f->quanta + 1.0f);
    f->density = ci(ls, 4);
    if (f->density == 0) f->density = 1;                 /* setDensity */
    f->dir = f->density > 0 ? -1 : 1;
    f->light = ci(ls, 5);
    hook_check();
    return 0;
}

/* __sys.fl_hook(): the entity hook checked again (a world loads, the game is ready) */
static int l_fl_hook(lua_State *ls) { (void)ls; hook_check(); return 0; }

/* what canDisplace and the flow ask of a block, as bits */
enum {
    FB_AIR = 1, FB_LIQUID = 2, FB_BLOCKS_MOVEMENT = 4, FB_SOLID = 8, FB_PORTAL_OR_VOID = 16, FB_REPLACEABLE = 32,
    FB_BLOCK_LIQUID = 64, FB_FLUID_BLOCK = 128, FB_WATER = 256, FB_LAVA = 512
};

/* __sys.fl_at(x, y, z) -> block id, metadata, FB_* bits (of the running code's world) */
static int l_fl_at(lua_State *ls) {
    World *w = cur(ls);
    int x = ci(ls, 1), y = ci(ls, 2), z = ci(ls, 3);
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    const Material *m = b->material;
    int bits = (m == &MAT_AIR ? FB_AIR : 0) | (m->liquid ? FB_LIQUID : 0) | (m->blocks_movement ? FB_BLOCKS_MOVEMENT : 0) |
               (m->solid ? FB_SOLID : 0) | (m == &MAT_PORTAL || m == &MAT_STRUCTURE_VOID ? FB_PORTAL_OR_VOID : 0) |
               (b->cls->is_replaceable(b, w, x, y, z) ? FB_REPLACEABLE : 0) | (is_block_liquid(b) ? FB_BLOCK_LIQUID : 0) |
               (b->flags & BF_MOD_FLUID ? FB_FLUID_BLOCK : 0) | (m == &MAT_WATER ? FB_WATER : 0) | (m == &MAT_LAVA ? FB_LAVA : 0);
    lua_pushinteger(ls, b->id);
    lua_pushinteger(ls, b->cls->meta_from_state(b, s));
    lua_pushinteger(ls, bits);
    return 3;
}

/* __sys.fl_set(x, y, z, id, meta [, flags = 3]) -> whether it changed: World.setBlockState */
static int l_fl_set(lua_State *ls) {
    World *w = cur(ls);
    int id = ci(ls, 4), meta = ci(ls, 5);
    BState s = id ? block_state_from_meta(id, meta) : BS_AIR;
    lua_pushboolean(ls, world_set_state(w, ci(ls, 1), ci(ls, 2), ci(ls, 3), s, (int)luaL_optnumber(ls, 6, 3)));
    return 1;
}

/* __sys.fl_tick(x, y, z, id, delay): World.scheduleUpdate(pos, block, delay) */
static int l_fl_tick(lua_State *ls) {
    World *w = cur(ls);
    world_schedule_update(w, ci(ls, 1), ci(ls, 2), ci(ls, 3), block_by_id(ci(ls, 4)), ci(ls, 5), 0);
    return 0;
}

/* __sys.fl_notify(x, y, z, id): World.notifyNeighborsOfStateChange(pos, block, false) */
static int l_fl_notify(lua_State *ls) {
    World *w = cur(ls);
    world_notify_neighbors(w, ci(ls, 1), ci(ls, 2), ci(ls, 3), block_by_id(ci(ls, 4)), 0);
    return 0;
}

/* __sys.fl_drop(x, y, z): Block.dropBlockAsItem(world, pos, state, 0) of what is there */
static int l_fl_drop(lua_State *ls) {
    World *w = cur(ls);
    int x = ci(ls, 1), y = ci(ls, 2), z = ci(ls, 3);
    BState s = world_get_state(w, x, y, z);
    block_drop_as_item(bs_block(s), w, x, y, z, s, 0);
    return 0;
}

/* __sys.fl_destroy(x, y, z, drop): World.destroyBlock */
static int l_fl_destroy(lua_State *ls) {
    World *w = cur(ls);
    lua_pushboolean(ls, world_destroy_block(w, ci(ls, 1), ci(ls, 2), ci(ls, 3), lua_toboolean(ls, 4)));
    return 1;
}

/* __sys.fl_rand(n): World.rand.nextInt(n) */
static int l_fl_rand(lua_State *ls) {
    World *w = cur(ls);
    int n = ci(ls, 1);
    if (n <= 0) return luaL_error(ls, "bound must be positive");
    lua_pushinteger(ls, jr_next_int_n(&w->rand, n));
    return 1;
}

/* __sys.fl_tick_rate(id): Block.tickRate(world) */
static int l_fl_tick_rate(lua_State *ls) {
    World *w = cur(ls);
    const Block *b = block_by_id(ci(ls, 1));
    lua_pushinteger(ls, b->cls->tick_rate(b, w));
    return 1;
}

/* __sys.fl_world() -> dimension, isRemote, provider.doesWaterVaporize (the Nether's) */
static int l_fl_world(lua_State *ls) {
    World *w = cur(ls);
    lua_pushinteger(ls, w->dimension);
    lua_pushboolean(ls, w->is_remote);
    lua_pushboolean(ls, w->dimension == -1);
    return 3;
}

static const FluidBlk *check_fb_at(lua_State *ls, World *w, int x, int y, int z, int *id) {
    *id = BS_ID(world_get_state(w, x, y, z));
    return *id > 0 && *id < 4096 ? g_fb[*id] : NULL;
}

/* __sys.fl_filled(x, y, z [, id]) -> getFilledPercentage of the fluid block id (the one there) at the position */
static int l_fl_filled(lua_State *ls) {
    World *w = cur(ls);
    int x = ci(ls, 1), y = ci(ls, 2), z = ci(ls, 3), id;
    const FluidBlk *f = check_fb_at(ls, w, x, y, z, &id);
    if (lua_isnumber(ls, 4)) { id = ci(ls, 4); f = id > 0 && id < 4096 ? g_fb[id] : NULL; }
    if (!f) return 0;
    lua_pushnumber(ls, filled_percentage(f, id, w, x, y, z));
    return 1;
}

/* __sys.fl_flow(x, y, z [, id]) -> getFlowVector */
static int l_fl_flow(lua_State *ls) {
    World *w = cur(ls);
    int x = ci(ls, 1), y = ci(ls, 2), z = ci(ls, 3), id;
    double v[3];
    const FluidBlk *f = check_fb_at(ls, w, x, y, z, &id);
    if (lua_isnumber(ls, 4)) { id = ci(ls, 4); f = id > 0 && id < 4096 ? g_fb[id] : NULL; }
    if (!f) return 0;
    flow_vector(f, id, w, x, y, z, v);
    for (int i = 0; i < 3; i++) lua_pushnumber(ls, v[i]);
    return 3;
}

/* getFluidHeightForRender */
static float height_for_render(const FluidBlk *f, int id, World *w, int x, int y, int z, BState up) {
    BState here = world_get_state(w, x, y, z);
    const Block *hb = bs_block(here);
    if (hb->id == id) {
        if (is_fluid(up)) return 1.0f;
        if (meta_of(here) == (f->finite ? f->quanta - 1 : 0)) return f->fraction;   /* getMaxRenderHeightMeta */
    }
    if (is_block_liquid(hb)) {
        float h = 1.0f - liquid_height_percent(meta_of(here));
        return h < f->fraction ? h : f->fraction;
    }
    if (!hb->material->solid && BS_ID(up) == id) return 1.0f;
    return ((float)quanta_value(f, id, w, x, y, z) / f->quanta_f) * f->fraction;
}

/* getFluidHeightAverage */
static float height_average(const FluidBlk *f, const float *flow, int n) {
    float total = 0.0f;
    int count = 0;
    for (int i = 0; i < n; i++) {
        if (flow[i] >= f->fraction) { total += flow[i] * 10.0f; count += 10; }
        if (flow[i] >= 0.0f) { total += flow[i]; count++; }
    }
    return total / (float)count;
}

/* __sys.fl_extended(x, y, z) -> flow direction, the four corner heights (LEVEL_CORNERS 0..3), the four side
 * overlays (SIDE_OVERLAYS, EnumFacing.getHorizontal order): getExtendedState of the fluid block there */
static int l_fl_extended(lua_State *ls) {
    World *w = cur(ls);
    int x = ci(ls, 1), y = ci(ls, 2), z = ci(ls, 3), id;
    const FluidBlk *f = check_fb_at(ls, w, x, y, z, &id);
    BState up[3][3];
    float h[3][3], corner[2][2];
    if (!f) return 0;
    /* FLOW_DIRECTION: getFlowDirection */
    double flow = -1000.0;
    if (blk_material(world_get_state(w, x, y, z))->liquid) {
        double v[3];
        flow_vector(f, id, w, x, y, z, v);
        if (!(v[0] == 0.0 && v[2] == 0.0)) flow = mh_atan2(v[2], v[0]) - 3.141592653589793 / 2.0;   /* Math.PI / 2 */
    }
    up[1][1] = world_get_state(w, x, y - f->dir, z);
    h[1][1] = height_for_render(f, id, w, x, y, z, up[1][1]);
    if (h[1][1] == 1.0f) {
        corner[0][0] = corner[0][1] = corner[1][0] = corner[1][1] = 1.0f;
    } else {
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++)
                if (i != 1 || j != 1) {
                    up[i][j] = world_get_state(w, x + i - 1, y - f->dir, z + j - 1);
                    h[i][j] = height_for_render(f, id, w, x + i - 1, y, z + j - 1, up[i][j]);
                }
        for (int i = 0; i < 2; i++)
            for (int j = 0; j < 2; j++) {
                float four[4] = {h[i][j], h[i][j + 1], h[i + 1][j], h[i + 1][j + 1]};
                corner[i][j] = height_average(f, four, 4);
            }
        /* downflow above the corners */
        int n = is_fluid(up[0][1]), s = is_fluid(up[2][1]), we = is_fluid(up[1][0]), e = is_fluid(up[1][2]);
        int nw = is_fluid(up[0][0]), ne = is_fluid(up[0][2]), sw = is_fluid(up[2][0]), se = is_fluid(up[2][2]);
        if (nw || n || we) corner[0][0] = 1.0f;
        if (ne || n || e) corner[0][1] = 1.0f;
        if (sw || s || we) corner[1][0] = 1.0f;
        if (se || s || e) corner[1][1] = 1.0f;
    }
    lua_pushnumber(ls, (float)flow);
    lua_pushnumber(ls, corner[0][0]);
    lua_pushnumber(ls, corner[0][1]);
    lua_pushnumber(ls, corner[1][1]);
    lua_pushnumber(ls, corner[1][0]);
    /* SIDE_OVERLAYS: EnumFacing.getHorizontal(i) is south, west, north, east */
    static const Facing H[4] = {FACE_SOUTH, FACE_WEST, FACE_NORTH, FACE_EAST};
    static const Facing OPP[6] = {FACE_UP, FACE_DOWN, FACE_SOUTH, FACE_NORTH, FACE_EAST, FACE_WEST};
    for (int i = 0; i < 4; i++) {
        int ox = x + FACE_DX[H[i]], oz = z + FACE_DZ[H[i]];
        BState os = world_get_state(w, ox, y, oz);
        const Block *ob = bs_block(os);
        lua_pushboolean(ls, ob->cls->face_shape(ob, os, w, ox, y, oz, OPP[H[i]]) == SHAPE_SOLID);
    }
    return 9;
}

/* __sys.fl_sound(x, y, z, sound [, player]): World.playSound(player, x, y, z, sound, BLOCKS, 1, 1) - everyone near
 * but the player, who heard it predicted (a block's position is its corner plus 0.5, as the BlockPos form does) */
static Player *player_named(lua_State *ls, int idx);
static int l_fl_sound(lua_State *ls) {
    World *w = cur(ls);
    Player *p = lua_isstring(ls, 5) ? player_named(ls, 5) : NULL;
    world_play_sound(w, p ? &p->e : NULL, luaL_checknumber(ls, 1), luaL_checknumber(ls, 2), luaL_checknumber(ls, 3),
                     luaL_checkstring(ls, 4), CAT_BLOCKS, 1.0f, 1.0f);
    return 0;
}

/* __sys.fl_f32(v): v as a Java float (the arithmetic BlockFluidFinite.place does in floats) */
static int l_fl_f32(lua_State *ls) { lua_pushnumber(ls, (float)luaL_checknumber(ls, 1)); return 1; }

/* __sys.fl_vaporize(x, y, z [, player]): Fluid.vaporize - the hiss and the smoke of water poured in the Nether */
static int l_fl_vaporize(lua_State *ls) {
    World *w = cur(ls);
    int x = ci(ls, 1), y = ci(ls, 2), z = ci(ls, 3);
    Player *p = lua_isstring(ls, 4) ? player_named(ls, 4) : NULL;
    float a = jr_next_float(&w->rand), b = jr_next_float(&w->rand);
    world_play_sound(w, p ? &p->e : NULL, x + 0.5, y + 0.5, z + 0.5, "block.fire.extinguish", CAT_BLOCKS, 0.5f,
                     2.6f + (a - b) * 0.8f);
    for (int i = 0; i < 8; i++) {   /* Math.random, not World.rand */
        double px = x + java_math_random(), py = y + java_math_random(), pz = z + java_math_random();
        world_spawn_particle(w, PARTICLE_SMOKE_LARGE, px, py, pz, 0.0, 0.0, 0.0, 0);
    }
    return 0;
}

/* ================================================================== players: the hands and inventories FluidUtil uses */

/* a player by name, on the side of the running code: the client's own player in a client callback */
static Player *player_named(lua_State *ls, int idx) {
    const char *name = luaL_checkstring(ls, idx);
    if (g_cur_world && g_cur_world->is_remote && g_game.player && !strcmp(entity_player_name(&g_game.player->e), name))
        return g_game.player;
    return arg_player(ls, idx, NULL);
}

static ItemStack *hand_slot(Player *p, const char *hand) {
    if (hand && !strcmp(hand, "off_hand")) return &p->offhand;
    return &p->main[p->current_item >= 0 && p->current_item < INV_MAIN ? p->current_item : 0];
}

/* __sys.fl_player(name) -> isCreativeMode, posX, posY, posZ, dimension */
static int l_fl_player(lua_State *ls) {
    Player *p = player_named(ls, 1);
    lua_pushboolean(ls, entity_is_creative(&p->e));
    lua_pushnumber(ls, p->e.posX);
    lua_pushnumber(ls, p->e.posY);
    lua_pushnumber(ls, p->e.posZ);
    lua_pushinteger(ls, p->e.world ? p->e.world->dimension : 0);
    return 5;
}

/* __sys.fl_hand(name, hand) -> the stack held; __sys.fl_set_hand(name, hand, stack): EntityPlayer.setHeldItem */
static int l_fl_hand(lua_State *ls) {
    Player *p = player_named(ls, 1);
    modlua_push_stack(ls, hand_slot(p, lua_tostring(ls, 2)));
    return 1;
}
static int l_fl_set_hand(lua_State *ls) {
    Player *p = player_named(ls, 1);
    ItemStack *slot = hand_slot(p, lua_tostring(ls, 2));
    ItemStack n = modlua_to_stack(ls, 3);
    stack_free(slot);
    *slot = n;
    return 0;
}

/* ItemHandlerHelper.canItemStacksStack */
static int can_stack(const ItemStack *a, const ItemStack *b) {
    if (stack_empty(a) || stack_empty(b) || a->id != b->id) return 0;
    if (stack_max_size(a) <= 1) return 0;
    return stack_can_merge(a, b);
}

/* ItemHandlerHelper.insertItemStacked over the player's IItemHandler (PlayerInvWrapper: the main inventory, the
 * armour - which no container is valid for - and the off hand): first onto stacks of the same item, then into the
 * first empty slot; the remainder. simulate leaves the inventory as it was. */
static ItemStack *inv_slot(Player *p, int i) { return i < INV_MAIN ? &p->main[i] : &p->offhand; }
static int l_fl_insert(lua_State *ls) {
    Player *p = player_named(ls, 1);
    ItemStack st = modlua_to_stack(ls, 2);
    int simulate = lua_toboolean(ls, 3), n = INV_MAIN + 1;
    if (!stack_empty(&st)) {
        int max = stack_max_size(&st);
        if (max > 1) {
            for (int i = 0; i < n && st.count > 0; i++) {
                ItemStack *s = inv_slot(p, i);
                if (!can_stack(s, &st)) continue;
                int room = (max < 64 ? max : 64) - s->count;
                int k = room < st.count ? room : st.count;
                if (k <= 0) continue;
                if (!simulate) s->count += k;
                st.count -= k;
            }
        }
        for (int i = 0; i < n && st.count > 0; i++) {
            ItemStack *s = inv_slot(p, i);
            if (!stack_empty(s)) continue;
            int k = st.count < max ? st.count : max;
            if (!simulate) { *s = stack_copy(&st); s->count = k; }
            st.count -= k;
        }
    }
    if (st.count <= 0) { stack_free(&st); st = stack_make(0, 0, 0); }
    modlua_push_stack(ls, &st);
    stack_free(&st);
    return 1;
}

/* __sys.fl_give(name, stack): ItemHandlerHelper.giveItemToPlayer - into the main inventory, the pick-up sound when
 * any went in, the rest dropped at the player's feet */
static int l_fl_give(lua_State *ls) {
    Player *p = player_named(ls, 1);
    ItemStack st = modlua_to_stack(ls, 2);
    World *w = p->e.world;
    if (stack_empty(&st) || !w) { stack_free(&st); return 0; }
    int before = st.count;
    player_inv_add_stack(p, &st);
    if (st.count < before || stack_empty(&st)) {
        float a = jr_next_float(&w->rand), b = jr_next_float(&w->rand);
        world_play_sound(w, NULL, p->e.posX, p->e.posY + 0.5, p->e.posZ, "entity.item.pickup", CAT_PLAYERS, 0.2f,
                         ((a - b) * 0.7f + 1.0f) * 2.0f);
    }
    if (!stack_empty(&st) && st.count > 0 && !w->is_remote) world_spawn_item(w, p->e.posX, p->e.posY + 0.5, p->e.posZ, st);
    else stack_free(&st);
    return 0;
}

/* __sys.fl_ray(name) -> x, y, z, face of the block the player looks at (Item.rayTrace, liquids passed through) */
static int l_fl_ray(lua_State *ls) {
    static const char *const FACES[6] = {"down", "up", "north", "south", "west", "east"};
    Player *p = player_named(ls, 1);
    RayHit h = player_ray_trace_liquid(&p->e, lua_toboolean(ls, 2));
    if (h.type != HIT_BLOCK) return 0;
    lua_pushinteger(ls, h.x);
    lua_pushinteger(ls, h.y);
    lua_pushinteger(ls, h.z);
    lua_pushstring(ls, FACES[h.face]);
    return 4;
}

/* __sys.fl_can_edit(name, x, y, z, face, stack) -> EntityPlayer.canPlayerEdit(pos, face, stack) */
static int l_fl_can_edit(lua_State *ls) {
    static const char *const FACES[6] = {"down", "up", "north", "south", "west", "east"};
    Player *p = player_named(ls, 1);
    int x = ci(ls, 2), y = ci(ls, 3), z = ci(ls, 4), face = 1;
    const char *f = luaL_optstring(ls, 5, "up");
    for (int i = 0; i < 6; i++) if (!strcmp(f, FACES[i])) face = i;
    ItemStack st = modlua_to_stack(ls, 6);
    lua_pushboolean(ls, p->e.world && player_can_edit(&p->e, x, y, z, face, &st));
    stack_free(&st);
    return 1;
}

/* __sys.fl_modifiable(x, z): World.isBlockModifiable (the world border, as the engine's bucket asks it) */
static int l_fl_modifiable(lua_State *ls) {
    lua_pushboolean(ls, world_border_allows(cur(ls), ci(ls, 1), ci(ls, 2)));
    return 1;
}

/* __sys.fl_stat(name, item): StatList.getObjectUseStats(item) counted */
static int l_fl_stat(lua_State *ls) {
    Player *p = player_named(ls, 1);
    const Item *it = item_by_name(luaL_checkstring(ls, 2));
    if (it) stat_use_item(&p->e, it->id);
    return 0;
}

/* ================================================================== the vanilla bucket and a Lua fluid's source */

/* FillBucketEvent (mods.h MOD_EV_FILL_BUCKET): an empty bucket pointed at a Lua fluid block - UniversalBucket's
 * onFillBucket, through mod_lua_fluid.lua's FluidUtil.tryPickUpFluid: the filled bucket (ALLOW), or the use cancelled
 * when the fluid cannot be picked up. Any other block is vanilla's. */
static void bucket_listener(void *ctx, ModEvent *ev) {
    (void)ctx;
    Entity *e = ev->entity;
    if (!L || !g_bucket_on || ev->cancelled || ev->i1 || ev->i0 != 1 || !e || !e->world || !e->player || ev->nstacks < 1) return;
    const Item *bucket = item_by_name("minecraft:bucket");
    if (!bucket || ev->stacks[0].id != bucket->id || stack_empty(&ev->stacks[0])) return;
    World *w = e->world;
    if (!fb_of(bs_block(world_get_state(w, ev->x, ev->y, ev->z)))) return;
    if (!modlua_glue_fn("fluid_fill_bucket")) return;
    World *saved = g_cur_world;
    g_cur_world = w;
    lua_pushstring(L, entity_player_name(e));
    lua_pushinteger(L, ev->x);
    lua_pushinteger(L, ev->y);
    lua_pushinteger(L, ev->z);
    modlua_glue_call(4, 1);
    g_cur_world = saved;
    if (lua_istable(L, -1) && ev->nstacks > 1) {
        ItemStack filled = modlua_to_stack(L, -1);
        if (!stack_empty(&filled)) {
            stack_free(&ev->stacks[1]);
            ev->stacks[1] = filled;
            ev->i1 = 1;
        } else ev->cancelled = 1;
    } else ev->cancelled = 1;
    lua_pop(L, 1);
}

/* __sys.fl_bucket(): the vanilla bucket fills from the Lua fluids' sources from now on (a fluid with a bucket) */
static int l_fl_bucket(lua_State *ls) {
    (void)ls;
    g_bucket_on = 1;
    if (!g_bucket_listening) {
        mods_listen(MOD_EV_FILL_BUCKET, MOD_PRIO_LOW, 0, bucket_listener, NULL);
        g_bucket_listening = 1;
    }
    return 0;
}

/* __sys.fl_count() -> how many fluid blocks C knows (the tests ask) */
static int l_fl_count(lua_State *ls) { lua_pushinteger(ls, g_fb_count); return 1; }

/* __sys.fl_block_id(name) -> id or nil */
static int l_fl_block_id(lua_State *ls) {
    const Block *b = block_by_name(luaL_checkstring(ls, 1));
    if (!b || b->id <= 0) return 0;
    lua_pushinteger(ls, b->id);
    return 1;
}

void modlua_fluid_sys(lua_State *ls) {
    static const luaL_Reg F[] = {
        {"fl_block", l_fl_block}, {"fl_hook", l_fl_hook}, {"fl_at", l_fl_at}, {"fl_set", l_fl_set},
        {"fl_tick", l_fl_tick}, {"fl_notify", l_fl_notify}, {"fl_drop", l_fl_drop}, {"fl_destroy", l_fl_destroy},
        {"fl_rand", l_fl_rand}, {"fl_tick_rate", l_fl_tick_rate}, {"fl_world", l_fl_world}, {"fl_filled", l_fl_filled},
        {"fl_flow", l_fl_flow}, {"fl_extended", l_fl_extended}, {"fl_sound", l_fl_sound}, {"fl_vaporize", l_fl_vaporize},
        {"fl_player", l_fl_player}, {"fl_hand", l_fl_hand}, {"fl_set_hand", l_fl_set_hand}, {"fl_insert", l_fl_insert},
        {"fl_give", l_fl_give}, {"fl_ray", l_fl_ray}, {"fl_can_edit", l_fl_can_edit}, {"fl_stat", l_fl_stat},
        {"fl_bucket", l_fl_bucket}, {"fl_count", l_fl_count}, {"fl_block_id", l_fl_block_id}, {"fl_f32", l_fl_f32},
        {"fl_modifiable", l_fl_modifiable}, {NULL, NULL}};
    for (const luaL_Reg *r = F; r->name; r++) { lua_pushcfunction(ls, r->func); lua_setfield(ls, -2, r->name); }
}

/* the mods are going: the blocks get their classes back, the hook goes (unless someone chained over it, whose
 * call then finds no fluid of ours and passes on), the bucket listener stops answering */
void modlua_fluid_close(void) {
    for (int id = 0; id < 4096; id++) {
        FluidBlk *f = g_fb[id];
        if (!f) continue;
        if (BLOCKS[id] && BLOCKS[id]->cls == f->cls) {
            BLOCKS[id]->cls = f->orig;
            free(f->cls);
        }   /* else the class stays allocated: something still points at it */
        free(f);
        g_fb[id] = NULL;
    }
    g_fb_count = 0;
    if (g_forge_fluid_hook == fluid_hook) { g_forge_fluid_hook = g_prev_hook; g_prev_hook = NULL; }
    g_bucket_on = 0;
    g_bucket_listening = 0;   /* mods_shutdown clears the listeners after this */
}

#endif /* SC_HAVE_LUA */
