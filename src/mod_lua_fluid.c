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
#include "commands.h"
#include "dispense.h"
#include "mathx.h"
#include "entity.h"
#include "entity_internal.h"
#include "game.h"
#include "gui.h"
#include "item.h"
#include "model.h"
#include "assets.h"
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
    int color;                  /* getFluid().getColor(), 0xRRGGBB (the fog's from within it) */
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
    if (op == 2) { out[0] = (double)(f->color & 0xFFFFFF); out[1] = (double)f->dir; return 1; }   /* the view from it */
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
    f->color = (int)((int64_t)luaL_optnumber(ls, 6, 4294967295.0) & 0xFFFFFF);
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
/* __sys.fl_flow_cs(flow, scale) -> MathHelper.cos(flow) * scale, MathHelper.sin(flow) * scale in float, flow
 * (float)Math.toRadians(flowRound): BakedFluid.buildQuads' c and s, from vanilla's 65536-entry sine table */
static int l_fl_flow_cs(lua_State *ls) {
    float flow = (float)luaL_checknumber(ls, 1), scale = (float)luaL_checknumber(ls, 2);
    lua_pushnumber(ls, (float)(mh_cos(flow) * scale));
    lua_pushnumber(ls, (float)(mh_sin(flow) * scale));
    return 2;
}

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

/* UniversalBucket (forge:bucketfilled): one item, its fluid in the stack's tag ({FluidName, Amount [, Tag]} at the
 * root, FluidStack.writeToNBT). Its name, as getItemStackDisplayName gives it: "item.forge.bucketFilled.<fluid>"
 * when the language has it, else "item.forge.bucketFilled.name" ("%s Bucket", Forge's en_US) with the fluid's
 * localized name (Fluid.getLocalizedName: its unlocalized name translated, which a Lua fluid's display_name stands
 * in for when the language does not have it); with no fluid in it, the item's own name ("item.forge.bucketFilled"). */
typedef struct { char name[64], key[96], display[96]; } UbFluid;
static UbFluid *g_ub_fluids;
static int g_ub_fluid_count, g_ub_id = -1;

static int ub_name(const ItemStack *s, char *out, int len) {
    if (g_ub_id < 0 || s->id != g_ub_id) return 0;
    const Nbt *fn = s->tag ? nbt_get(s->tag, "FluidName") : NULL;
    const UbFluid *f = NULL;
    for (int i = 0; fn && fn->type == TAG_STRING && fn->str && i < g_ub_fluid_count; i++)
        if (!strcmp(g_ub_fluids[i].name, fn->str)) f = &g_ub_fluids[i];
    if (!f) {   /* loadFluidStackFromNBT is null: Item.getItemStackDisplayName */
        snprintf(out, (size_t)len, "%s", i18n_has("item.forge.bucketFilled.name") ? i18n("item.forge.bucketFilled.name") : "item.forge.bucketFilled.name");
        return 1;
    }
    char k[192];
    snprintf(k, sizeof k, "item.forge.bucketFilled.%s", f->name);
    if (i18n_has(k)) { snprintf(out, (size_t)len, "%s", i18n(k)); return 1; }
    const char *local = i18n_has(f->key) ? i18n(f->key) : f->display[0] ? f->display : f->key;
    if (i18n_has("item.forge.bucketFilled.name")) snprintf(out, (size_t)len, "%s", i18n_fmt("item.forge.bucketFilled.name", local));
    else snprintf(out, (size_t)len, "%s Bucket", local);
    return 1;
}

/* __sys.fl_ubucket(item, { {name, unlocalized key, display, tag}, ... }): the bucket's id, its fluids' names, and its
 * creative stacks (getSubItems: a filled bucket of each fluid it takes, in the registry's order) */
static int l_fl_ubucket(lua_State *ls) {
    const Item *it = item_by_name(luaL_checkstring(ls, 1));
    luaL_checktype(ls, 2, LUA_TTABLE);
    if (!it) return 0;
    int n = (int)lua_objlen(ls, 2);
    free(g_ub_fluids);
    g_ub_fluids = xcalloc((size_t)(n ? n : 1), sizeof *g_ub_fluids);
    g_ub_fluid_count = 0;
    int *damages = xcalloc((size_t)(n ? n : 1), sizeof *damages);
    Nbt **tags = xcalloc((size_t)(n ? n : 1), sizeof *tags);
    int nt = 0;
    for (int i = 1; i <= n; i++) {
        lua_rawgeti(ls, 2, i);
        if (lua_istable(ls, -1)) {
            UbFluid *f = &g_ub_fluids[g_ub_fluid_count++];
            lua_rawgeti(ls, -1, 1); snprintf(f->name, sizeof f->name, "%s", lua_tostring(ls, -1) ? lua_tostring(ls, -1) : ""); lua_pop(ls, 1);
            lua_rawgeti(ls, -1, 2); snprintf(f->key, sizeof f->key, "%s", lua_tostring(ls, -1) ? lua_tostring(ls, -1) : ""); lua_pop(ls, 1);
            lua_rawgeti(ls, -1, 3); snprintf(f->display, sizeof f->display, "%s", lua_tostring(ls, -1) ? lua_tostring(ls, -1) : ""); lua_pop(ls, 1);
            lua_rawgeti(ls, -1, 4);
            if (lua_istable(ls, -1)) tags[nt++] = modlua_to_nbt(ls, lua_gettop(ls), "tag");
            lua_pop(ls, 1);
        }
        lua_pop(ls, 1);
    }
    g_ub_id = it->id;
    g_item_lua_name_hook = ub_name;
    mods_creative_subtypes(it->id, nt, damages, tags);
    for (int i = 0; i < nt; i++) nbt_free(tags[i]);
    free(tags);
    free(damages);
    return 0;
}

/* ------------------------------------------------------------------ the universal bucket's model
 * ModelDynBucket as forge:dynbucket#inventory bakes it (Forge's blockstates/dynbucket.json: forge:forgebucket with
 * base forge:items/bucket_base, fluid forge:items/bucket_fluid, cover forge:items/bucket_cover, the
 * forge:default-item transforms, fluid water, flipGas true, applyTint false), one model per fluid, made the first
 * time BakedDynBucketOverrideHandler.handleItemState meets a stack of it (the engine's item_model_for through
 * mods.h's ModModelHooks.item_stack): the base (ItemLayerModel of bucket_base), the fluid's still texture through the
 * fluid mask (ItemTextureQuadConverter.convertTexture, north at 7.498 / 16 and south at 8.502 / 16, tint index 1,
 * untinted), the cover (genQuad over the whole item at 7.496 / 8.504, tint index 2), all turned upside down about
 * the block's centre for a fluid lighter than air. A stack whose FluidStack is not one of the registry's
 * (FluidUtil.getFluidContained null) draws the model's own fluid, water.
 *
 * The sprites are LoaderDynBucket.register's: bucket_base is the vanilla empty bucket's image (BucketBaseSprite) and
 * bucket_cover is that image under forge:items/vanilla_bucket_cover_mask (BucketCoverSprite) - each only when no
 * resource pack has a texture of the name, which then is the sprite. BucketCoverSprite masks only when the bucket
 * and the mask come from the same pack (IResource.getResourcePackName): Forge's own mask is in Forge's jar, the
 * bucket in the game's, so without a pack carrying both the cover is blank, as in Forge. The fluid mask's pixels are
 * Forge's bucket_fluid.png (a pack's, when one has it). ItemLayerModel's base is the vanilla empty bucket's
 * item/generated model with its quads moved onto the bucket_base sprite: the same pixels, so the same faces. */
/* Forge's assets/forge/textures/items/bucket_fluid.png: the opaque pixels, bit x of row y */
static const uint16_t UB_FLUID_MASK[16] = {0, 0, 0, 0x07E0, 0x1FF8, 0x0FF0, 0x03C0, 0x0C00, 0x0440, 0x0400, 0, 0x0400, 0, 0, 0, 0};
typedef struct { char fluid[64]; BakedModel *m; } UbModel;
static UbModel *g_ub_models;
static int g_ub_model_count, g_ub_model_item = -1, g_ub_models_hooked;
static uint8_t *g_ub_mask;            /* the fluid mask's visibility (alpha > 0.1), mask_w x mask_h */
static int g_ub_mask_w, g_ub_mask_h;

/* the fluids the model knows (__sys.fl_ubucket_models): name, still texture, lighter than air */
typedef struct { char name[64], still[128]; int gas; } UbModelFluid;
static UbModelFluid *g_ubm_fluids;
static int g_ubm_fluid_count;

static void ub_put_vertex(float *q, int v, float x, float y, float z, float u, float vv, int flip) {
    if (flip) { x = 1.0f - x; y = 1.0f - y; }   /* blockCenterToCorner(rotation 180 about z) */
    q[v * 3] = x; q[v * 3 + 1] = y; q[v * 3 + 2] = z;
    q[12 + v * 2] = u; q[12 + v * 2 + 1] = vv;
}

/* ItemTextureQuadConverter.genQuad / putQuad: x and y in the template's 0..16, the sprite's UVs at them */
static void ub_gen_quad(float *q, float x1, float y1, float x2, float y2, float z, const Sprite *sp, int sprite, Facing side,
                        int tint, int flip) {
    float du = sp->u1 - sp->u0, dv = sp->v1 - sp->v0;
    float u1 = sp->u0 + du * x1 / 16.0f, v1 = sp->v0 + dv * y1 / 16.0f;
    float u2 = sp->u0 + du * x2 / 16.0f, v2 = sp->v0 + dv * y2 / 16.0f;
    x1 /= 16.0f; y1 /= 16.0f; x2 /= 16.0f; y2 /= 16.0f;
    float tmp = y1;
    y1 = 1.0f - y2;
    y2 = 1.0f - tmp;
    if (side == FACE_SOUTH) {
        ub_put_vertex(q, 0, x1, y1, z, u1, v2, flip);
        ub_put_vertex(q, 1, x2, y1, z, u2, v2, flip);
        ub_put_vertex(q, 2, x2, y2, z, u2, v1, flip);
        ub_put_vertex(q, 3, x1, y2, z, u1, v1, flip);
    } else {
        ub_put_vertex(q, 0, x1, y1, z, u1, v2, flip);
        ub_put_vertex(q, 1, x1, y2, z, u1, v1, flip);
        ub_put_vertex(q, 2, x2, y2, z, u2, v1, flip);
        ub_put_vertex(q, 3, x2, y1, z, u2, v2, flip);
    }
    q[20] = (float)side;
    q[21] = (float)tint;
    q[22] = 1.0f;     /* UnpackedBakedQuad's applyDiffuseLighting */
    q[23] = -1.0f;
    q[24] = (float)sprite;
}

static int ub_vis(int x, int y) { return g_ub_mask[y * g_ub_mask_w + x]; }

/* convertTextureHorizontal (vertical = 0) / convertTextureVertical (1): strips of the mask, grown over the rows (the
 * columns) that match; -> the number of quads, written to out when it is not NULL. Forge's own loop, its quirks
 * kept: a strip running to the template's edge is never closed, and the outer index jumps past merged rows. */
static int ub_strips(int vertical, float z, const Sprite *sp, int sprite, Facing side, int flip, float *out) {
    int w = g_ub_mask_w, h = g_ub_mask_h, n = 0, start = -1;
    float ws = 16.0f / (float)w, hs = 16.0f / (float)h;
    int outer_n = vertical ? w : h, inner_n = vertical ? h : w;
    for (int a = 0; a < outer_n; a++) {
        for (int b = 0; b < inner_n; b++) {
            int x = vertical ? a : b, y = vertical ? b : a;
            int pixel = ub_vis(x, y);
            if (start < 0 && pixel) start = b;
            if (start >= 0 && !pixel) {
                int end = a + 1, same = 1;
                while (same && end < outer_n) {
                    for (int i = 0; i < inner_n; i++) {
                        int p1 = vertical ? ub_vis(a, i) : ub_vis(i, a), p2 = vertical ? ub_vis(end, i) : ub_vis(i, end);
                        if (p1 != p2) { same = 0; break; }
                    }
                    if (same) end++;
                }
                if (out) {
                    if (vertical) ub_gen_quad(out + n * MODS_QUAD_FLOATS, (float)a * ws, (float)start * hs, (float)end * ws, (float)b * hs, z, sp, sprite, side, 1, flip);
                    else ub_gen_quad(out + n * MODS_QUAD_FLOATS, (float)start * ws, (float)a * hs, (float)b * ws, (float)end * hs, z, sp, sprite, side, 1, flip);
                }
                n++;
                if (end - a > 1) a = end - 1;
                start = -1;
            }
        }
    }
    return n;
}

/* ModelDynBucket.bake for one fluid */
static BakedModel *ub_bake(const UbModelFluid *f) {
    const Item *bucket = item_by_name("minecraft:bucket");
    const BakedModel *vb = bucket ? models_get_item(bucket->id, 0) : NULL;
    int base_sprite = models_find_sprite("forge:items/bucket_base"), empty_sprite = models_find_sprite("minecraft:items/bucket_empty");
    int cover_sprite = models_find_sprite("forge:items/bucket_cover");
    int fluid_sprite = f ? models_find_sprite(f->still) : -1;
    const Sprite *bs = models_sprite(base_sprite), *es = models_sprite(empty_sprite);
    const Sprite *fs = models_sprite(fluid_sprite), *cs = models_sprite(cover_sprite);
    int flip = f && f->gas;
    int nh = 0, nv = 0, nf = 0, nb = vb ? vb->quad_count : 0;
    if (fs && g_ub_mask) {
        nh = ub_strips(0, 7.498f / 16.0f, fs, fluid_sprite, FACE_NORTH, flip, NULL);
        nv = ub_strips(1, 7.498f / 16.0f, fs, fluid_sprite, FACE_NORTH, flip, NULL);
        nf = nh <= nv ? nh : nv;
    }
    int total = nb + 2 * nf + (cs ? 2 : 0), k = 0;
    float *q = xcalloc((size_t)(total ? total : 1), MODS_QUAD_FLOATS * sizeof(float));
    for (int i = 0; i < nb; i++, k++) {   /* the base: the empty bucket's layer, on bucket_base */
        const BakedQuad *b = &vb->quads[i];
        float *o = q + k * MODS_QUAD_FLOATS;
        for (int v = 0; v < 4; v++) {
            float u = b->uv[v][0], vv = b->uv[v][1];
            if (bs && es && es->u1 != es->u0 && es->v1 != es->v0) {
                u = bs->u0 + (u - es->u0) * (bs->u1 - bs->u0) / (es->u1 - es->u0);
                vv = bs->v0 + (vv - es->v0) * (bs->v1 - bs->v0) / (es->v1 - es->v0);
            }
            ub_put_vertex(o, v, b->pos[v][0], b->pos[v][1], b->pos[v][2], u, vv, flip);
        }
        o[20] = (float)b->face; o[21] = (float)b->tint_index; o[22] = (float)b->shade; o[23] = -1.0f;
        o[24] = (float)(bs ? base_sprite : b->sprite);
    }
    if (nf) {   /* the liquid, north then south, by whichever of the two scans gives fewer quads */
        int vertical = nh <= nv ? 0 : 1;
        k += ub_strips(vertical, 7.498f / 16.0f, fs, fluid_sprite, FACE_NORTH, flip, q + k * MODS_QUAD_FLOATS);
        k += ub_strips(vertical, 8.502f / 16.0f, fs, fluid_sprite, FACE_SOUTH, flip, q + k * MODS_QUAD_FLOATS);
    }
    if (cs) {
        ub_gen_quad(q + k++ * MODS_QUAD_FLOATS, 0, 0, 16, 16, 7.496f / 16.0f, cs, cover_sprite, FACE_NORTH, 2, flip);
        ub_gen_quad(q + k++ * MODS_QUAD_FLOATS, 0, 0, 16, 16, 8.504f / 16.0f, cs, cover_sprite, FACE_SOUTH, 2, flip);
    }
    /* the particle: the fluid's sprite, else the base's (else the cover's) */
    int particle = fs ? fluid_sprite : bs ? base_sprite : cs ? cover_sprite : 0;
    BakedModel *m = mods_models_new(q, k, 0, 0, particle);
    if (vb) { memcpy(m->display, vb->display, sizeof m->display); memcpy(m->has_display, vb->has_display, sizeof m->has_display); }
    free(q);
    return m;
}

/* BakedDynBucketOverrideHandler.handleItemState: the model of the stack's fluid, baked once per fluid name */
static const BakedModel *ub_item_stack(void *ctx, const ItemStack *st) {
    (void)ctx;
    if (g_ub_model_item < 0 || !st || st->id != g_ub_model_item) return NULL;
    const Nbt *fn = st->tag ? nbt_get(st->tag, "FluidName") : NULL;
    const UbModelFluid *f = NULL, *water = NULL;
    for (int i = 0; i < g_ubm_fluid_count; i++) {
        if (!strcmp(g_ubm_fluids[i].name, "water")) water = &g_ubm_fluids[i];
        if (fn && fn->type == TAG_STRING && fn->str && !strcmp(g_ubm_fluids[i].name, fn->str)) f = &g_ubm_fluids[i];
    }
    if (!f) f = water;
    const char *key = f ? f->name : "water";
    for (int i = 0; i < g_ub_model_count; i++) if (!strcmp(g_ub_models[i].fluid, key)) return g_ub_models[i].m;
    g_ub_models = xrealloc(g_ub_models, sizeof *g_ub_models * (size_t)(g_ub_model_count + 1));
    UbModel *u = &g_ub_models[g_ub_model_count++];
    snprintf(u->fluid, sizeof u->fluid, "%s", key);
    u->m = ub_bake(f);
    return u->m;
}

/* LoaderDynBucket.register: the base and cover sprites, before the atlas is stitched */
static void ub_sprites(void *ctx) {
    (void)ctx;
    const Item *ub = item_by_name("forge:bucketfilled");
    if (!ub) return;
    int w = 0, h = 0, pw = 0, ph = 0;
    /* the atlas's names for forge:items/... (model.c norm_loc) */
    uint8_t *px = assets_load_png("forge", "textures/items/bucket_base.png", &pw, &ph);
    if (px && pw > 0 && ph > 0) mods_models_sprite("items/forge/bucket_base", pw, ph, 1, 1, px);   /* a pack's */
    else {
        uint8_t *empty = assets_load_png("minecraft", "textures/items/bucket_empty.png", &w, &h);
        if (empty) mods_models_sprite("items/forge/bucket_base", w, h, 1, 1, empty);
        free(empty);
    }
    free(px);
    px = assets_load_png("forge", "textures/items/bucket_cover.png", &pw, &ph);
    if (px && pw > 0 && ph > 0) mods_models_sprite("items/forge/bucket_cover", pw, ph, 1, 1, px);
    else {
        /* BucketCoverSprite: the empty bucket's size, blank unless the bucket and the mask share a pack */
        uint8_t *empty = assets_load_png("minecraft", "textures/items/bucket_empty.png", &w, &h);
        const AssetPack *mask_pack = assets_pack_holding("forge", "textures/items/vanilla_bucket_cover_mask.png");
        int same = mask_pack && mask_pack == assets_pack_holding("minecraft", "textures/items/bucket_empty.png");
        uint8_t *mask = same ? assets_load_png("forge", "textures/items/vanilla_bucket_cover_mask.png", &pw, &ph) : NULL;
        if (empty && w > 0 && h > 0) {
            uint8_t *cover = xcalloc((size_t)w * (size_t)h, 4);
            if (mask && pw == w && ph == h) {
                for (int p = 0; p < w * h; p++) {
                    memcpy(cover + p * 4, empty + p * 4, 3);
                    cover[p * 4 + 3] = (uint8_t)(empty[p * 4 + 3] * mask[p * 4 + 3] / 255);
                }
            }
            mods_models_sprite("items/forge/bucket_cover", w, h, 1, 1, cover);
            free(cover);
        }
        free(empty);
        free(mask);
    }
    free(px);
    /* the fluid mask's pixels: a pack's bucket_fluid.png, else Forge's */
    free(g_ub_mask);
    px = assets_load_png("forge", "textures/items/bucket_fluid.png", &pw, &ph);
    if (px && pw > 0 && ph > 0) {
        g_ub_mask_w = pw; g_ub_mask_h = ph;
        g_ub_mask = xmalloc((size_t)pw * (size_t)ph);
        for (int p = 0; p < pw * ph; p++) g_ub_mask[p] = px[p * 4 + 3] / 255.0f > 0.1f;
    } else {
        g_ub_mask_w = g_ub_mask_h = 16;
        g_ub_mask = xmalloc(256);
        for (int y = 0; y < 16; y++) for (int x = 0; x < 16; x++) g_ub_mask[y * 16 + x] = (UB_FLUID_MASK[y] >> x) & 1;
    }
    free(px);
}

/* a new atlas: the models are baked again as stacks meet them */
static void ub_bake_hook(void *ctx) {
    (void)ctx;
    for (int i = 0; i < g_ub_model_count; i++) mods_models_release(g_ub_models[i].m);
    free(g_ub_models);
    g_ub_models = NULL;
    g_ub_model_count = 0;
    const Item *ub = item_by_name("forge:bucketfilled");
    g_ub_model_item = ub ? ub->id : -1;
}

/* the hooks, once: from the Lua state's start, so that a universal bucket the Forge layer registered (none of the
 * Lua mods' own) draws per fluid too */
static void ub_models_hook(void) {
    if (g_ub_models_hooked) return;
    ModModelHooks h;
    memset(&h, 0, sizeof h);
    h.sprites = ub_sprites;
    h.bake = ub_bake_hook;
    h.item_stack = ub_item_stack;
    mods_models_hooks(&h);
    g_ub_models_hooked = 1;
}

/* __sys.fl_item_exists(name): an item of the name is registered (the Forge layer's universal bucket) */
static int l_fl_item_exists(lua_State *ls) { lua_pushboolean(ls, item_by_name(luaL_checkstring(ls, 1)) != NULL); return 1; }

/* __sys.fl_ubucket_models({ {name, still, lighter than air}, ... }): the fluids the bucket's model draws */
static int l_fl_ubucket_models(lua_State *ls) {
    luaL_checktype(ls, 1, LUA_TTABLE);
    int n = (int)lua_objlen(ls, 1);
    free(g_ubm_fluids);
    g_ubm_fluids = xcalloc((size_t)(n ? n : 1), sizeof *g_ubm_fluids);
    g_ubm_fluid_count = 0;
    for (int i = 1; i <= n; i++) {
        lua_rawgeti(ls, 1, i);
        if (lua_istable(ls, -1)) {
            UbModelFluid *f = &g_ubm_fluids[g_ubm_fluid_count++];
            lua_rawgeti(ls, -1, 1); snprintf(f->name, sizeof f->name, "%s", lua_tostring(ls, -1) ? lua_tostring(ls, -1) : ""); lua_pop(ls, 1);
            lua_rawgeti(ls, -1, 2); snprintf(f->still, sizeof f->still, "%s", lua_tostring(ls, -1) ? lua_tostring(ls, -1) : ""); lua_pop(ls, 1);
            lua_rawgeti(ls, -1, 3); f->gas = lua_toboolean(ls, -1); lua_pop(ls, 1);
        }
        lua_pop(ls, 1);
    }
    /* models already made for an older list are made again */
    for (int i = 0; i < g_ub_model_count; i++) mods_models_release(g_ub_models[i].m);
    g_ub_model_count = 0;
    const Item *ub = item_by_name("forge:bucketfilled");
    g_ub_model_item = ub ? ub->id : -1;
    return 0;
}

/* __sys.fl_fill_event(player, stack, hit, x, y, z) -> ForgeEventFactory.onBucketUse's FillBucketEvent: -1 cancelled,
 * 1 ALLOW and the filled bucket, 0 no answer */
static int l_fl_fill_event(lua_State *ls) {
    Player *p = player_named(ls, 1);
    ItemStack st = modlua_to_stack(ls, 2), filled = {0};
    int r = mods_event_fill_bucket(&p->e, &st, (int)luaL_optinteger(ls, 3, 0), ci(ls, 4), ci(ls, 5), ci(ls, 6), &filled);
    stack_free(&st);
    lua_pushinteger(ls, r);
    if (r == 1) { modlua_push_stack(ls, &filled); stack_free(&filled); return 2; }
    return 1;
}

/* DispenseFluidContainer (dispense.h g_dispense_mod_hook): the items the Lua side registered it for -
 * mod_lua_fluid.lua's dispense_fluid_container, with the block in front of the dispenser and the side facing it */
static int dispense_hook(World *w, int x, int y, int z, int facing, const ItemStack *st, ItemStack *result, ItemStack *extra) {
    static const char *const FACES[6] = {"down", "up", "north", "south", "west", "east"};
    int r = 0;
    if (!L || facing < 0 || facing > 5) return 0;
    mods_lock();
    if (modlua_glue_fn("dispense_fluid_container")) {
        World *saved = g_cur_world;
        g_cur_world = w;
        modlua_push_stack(L, st);
        lua_pushinteger(L, x + FACE_DX[facing]);
        lua_pushinteger(L, y + FACE_DY[facing]);
        lua_pushinteger(L, z + FACE_DZ[facing]);
        lua_pushstring(L, FACES[FACE_OPPOSITE[facing]]);
        modlua_glue_call(5, 3);
        g_cur_world = saved;
        r = (int)lua_tointeger(L, -3);
        if (r == 1) {
            *result = lua_istable(L, -2) ? modlua_to_stack(L, -2) : stack_make(0, 0, 0);
            if (lua_istable(L, -1)) *extra = modlua_to_stack(L, -1);
        }
        lua_pop(L, 3);
    }
    mods_unlock();
    return r;
}

/* __sys.fl_dispense(): the dispensers ask the Lua side for the items registered with DispenseFluidContainer */
static int l_fl_dispense(lua_State *ls) {
    (void)ls;
    g_dispense_mod_hook = dispense_hook;
    return 0;
}

/* __sys.fl_count() -> how many fluid blocks C knows (the tests ask) */
/* __sys.fl_forge(op, block id, x, y, z [, fluid, amount, doit, tag]) -> a Java mod's fluid block (the Forge layer's
 * IFluidBlock, mods.h g_forge_fluid_block_hook) as FluidBlockWrapper asks it: op -1 getFilledPercentage (a number),
 * 0 getFluid's name, 1 canDrain, 2 drain ("name\tamount" or "", and the drained FluidStack's tag as a second value),
 * 3 place (the amount; the FluidStack's tag from the 9th argument), 4 a BlockFluidBase's own density and temperature
 * ("density\ttemperature", "" for an IFluidBlock of another kind); nil when it is none */
static int l_fl_forge(lua_State *ls) {
    World *w = cur(ls);
    int op = ci(ls, 1), id = ci(ls, 2), x = ci(ls, 3), y = ci(ls, 4), z = ci(ls, 5);
    const Block *b = id > 0 && id < 4096 ? block_by_id(id) : NULL;
    if (!b || !(b->flags & BF_MOD_FLUID)) return 0;
    if (op < 0) {
        double out[3] = {0, 0, 0};
        if (!g_forge_fluid_hook || !g_forge_fluid_hook(0, b, w, x, y, z, out)) return 0;
        lua_pushnumber(ls, out[0]);
        return 1;
    }
    char r[8192];
    Nbt *tag = op == 3 && lua_istable(ls, 9) ? modlua_to_nbt(ls, 9, NULL) : NULL;
    int ok = g_forge_fluid_block_hook &&
             g_forge_fluid_block_hook(op, b, w, x, y, z, luaL_optstring(ls, 6, NULL), (int)luaL_optnumber(ls, 7, 0), tag,
                                      lua_toboolean(ls, 8), r, (int)sizeof r);
    nbt_free(tag);
    if (!ok) return 0;
    char *t2 = op == 2 ? strchr(r, '\t') : NULL;
    char *t3 = t2 ? strchr(t2 + 1, '\t') : NULL;
    if (t3) {   /* the drained FluidStack's tag, as NBTTagCompound.toString wrote it */
        *t3 = 0;
        Nbt *dt = nbt_parse_snbt(t3 + 1);
        lua_pushstring(ls, r);
        if (dt) { modlua_push_nbt(ls, dt); nbt_free(dt); } else lua_pushnil(ls);
        return 2;
    }
    lua_pushstring(ls, r);
    return 1;
}

/* __sys.fl_forge_fluids() -> the Forge layer's FluidRegistry as text (mods.h g_forge_fluids_hook), or nil */
/* FluidEvent.fireEvent (kind 0 motion, 1 filling, 2 draining, 3 spilled, dimension, x, y, z, fluid, amount, tag,
 * tank, getAmount): posted on the bus every mod shares (mods.h MOD_EV_FLUID_*) - the Lua handlers and the Forge
 * layer's (GameEvents) */
static int l_fl_event(lua_State *ls) {
    int kind = (int)luaL_checkinteger(ls, 1);
    char snbt[8192];
    if (kind < 0 || kind > 3 || !mods_listened(MOD_EV_FLUID_MOTION + kind)) return 0;
    int dim = (int)luaL_optinteger(ls, 2, 0);
    ModEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_FLUID_MOTION + kind;
    ev.w = g_cur_world && g_cur_world->dimension == dim ? g_cur_world : modlua_server_world(dim);
    ev.x = (int)luaL_optinteger(ls, 3, 0);
    ev.y = (int)luaL_optinteger(ls, 4, 0);
    ev.z = (int)luaL_optinteger(ls, 5, 0);
    ev.s0 = lua_tostring(ls, 6);
    ev.i0 = (int)luaL_optinteger(ls, 7, 0);
    Nbt *tag = lua_istable(ls, 8) ? modlua_to_nbt(ls, 8, NULL) : NULL;
    ev.data = tag;
    if (tag && tag->count > 0) ev.s1 = commands_nbt_to_string(tag, snbt, sizeof snbt);   /* the Forge layer's copy */
    ev.i2 = LUA_NOREF;
    if (!lua_isnoneornil(ls, 9)) { lua_pushvalue(ls, 9); ev.i2 = luaL_ref(ls, LUA_REGISTRYINDEX); }
    ev.i1 = (int)luaL_optinteger(ls, 10, 0);
    mods_fire(&ev);
    if (ev.i2 != LUA_NOREF) luaL_unref(ls, LUA_REGISTRYINDEX, ev.i2);
    nbt_free(tag);
    return 0;
}

/* TileFluidHandler: the tile type's record keeps its tank at the root (mod_lua_ext.c tile_root_save / _load) */
static int l_fl_tile_root(lua_State *ls) { modlua_tile_root_fields(luaL_checkstring(ls, 1)); return 0; }

static int l_fl_forge_fluids(lua_State *ls) {
    char *t = g_forge_fluids_hook ? g_forge_fluids_hook() : NULL;
    if (!t) return 0;
    lua_pushstring(ls, t);
    free(t);
    return 1;
}

static int l_fl_count(lua_State *ls) { lua_pushinteger(ls, g_fb_count); return 1; }

/* __sys.fl_block_id(name) -> id or nil */
static int l_fl_block_id(lua_State *ls) {
    const Block *b = block_by_name(luaL_checkstring(ls, 1));
    if (!b || b->id <= 0) return 0;
    lua_pushinteger(ls, b->id);
    return 1;
}

void nbt_remove(Nbt *c, const char *name);   /* entity.c */

/* mods.h g_lua_fluids_hook: the Lua mods' fluids for the Forge layer's FluidRegistry, as the glue writes them */
static char *lua_fluids_text(void) {
    char *t = NULL;
    if (!L) return NULL;
    mods_lock();
    if (modlua_glue_fn("fluids_for_forge")) {
        modlua_glue_call(0, 1);
        if (lua_isstring(L, -1) && lua_objlen(L, -1) > 0) t = xstrdup(lua_tostring(L, -1));
        lua_pop(L, 1);
    }
    mods_unlock();
    return t;
}

/* ForgeModContainer.readData -> FluidRegistry.loadFluidDefaults(tag): the world's DefaultFluidList (each "mod:name",
 * the fluid that was the default of its name when the world was saved), or nil for a world without one - the
 * registry then goes back to the defaults of this installation */
static void fluid_defaults_load(const Nbt *forge) {
    const Nbt *list = forge ? nbt_get(forge, "DefaultFluidList") : NULL;
    if (!L) return;
    mods_lock();
    if (modlua_glue_fn("fluid_defaults_load")) {
        if (list && list->type == TAG_LIST && (list->list_type == TAG_STRING || !list->count)) {
            lua_createtable(L, list->count, 0);
            for (int i = 0; i < list->count; i++) {
                lua_pushstring(L, list->children[i]->str ? list->children[i]->str : "");
                lua_rawseti(L, -2, i + 1);
            }
        } else lua_pushnil(L);
        modlua_glue_call(1, 0);
    }
    mods_unlock();
}

/* getDataForWriting -> FluidRegistry.writeDefaultFluidList: DefaultFluidList, the default fluid of every name */
static void fluid_defaults_save(Nbt *forge) {
    if (!L || !forge) return;
    mods_lock();
    if (modlua_glue_fn("fluid_defaults_save")) {
        modlua_glue_call(0, 1);
        if (lua_istable(L, -1)) {
            nbt_remove(forge, "DefaultFluidList");
            Nbt *list = nbt_add(forge, nbt_new(TAG_LIST, "DefaultFluidList"));
            list->list_type = TAG_STRING;
            for (int i = 1; i <= (int)lua_objlen(L, -1); i++) {
                lua_rawgeti(L, -1, i);
                if (lua_isstring(L, -1)) {
                    Nbt *e = nbt_add(list, nbt_new(TAG_STRING, NULL));
                    e->str = xstrdup(lua_tostring(L, -1));
                }
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
    }
    mods_unlock();
}

void modlua_fluid_sys(lua_State *ls) {
    static const luaL_Reg F[] = {
        {"fl_block", l_fl_block}, {"fl_hook", l_fl_hook}, {"fl_at", l_fl_at}, {"fl_set", l_fl_set},
        {"fl_tick", l_fl_tick}, {"fl_notify", l_fl_notify}, {"fl_drop", l_fl_drop}, {"fl_destroy", l_fl_destroy},
        {"fl_rand", l_fl_rand}, {"fl_tick_rate", l_fl_tick_rate}, {"fl_world", l_fl_world}, {"fl_filled", l_fl_filled},
        {"fl_flow", l_fl_flow}, {"fl_extended", l_fl_extended}, {"fl_sound", l_fl_sound}, {"fl_vaporize", l_fl_vaporize},
        {"fl_player", l_fl_player}, {"fl_hand", l_fl_hand}, {"fl_set_hand", l_fl_set_hand}, {"fl_insert", l_fl_insert},
        {"fl_give", l_fl_give}, {"fl_ray", l_fl_ray}, {"fl_can_edit", l_fl_can_edit}, {"fl_stat", l_fl_stat},
        {"fl_bucket", l_fl_bucket}, {"fl_count", l_fl_count}, {"fl_block_id", l_fl_block_id}, {"fl_f32", l_fl_f32}, {"fl_flow_cs", l_fl_flow_cs},
        {"fl_modifiable", l_fl_modifiable}, {"fl_forge", l_fl_forge}, {"fl_forge_fluids", l_fl_forge_fluids},
        {"fl_tile_root", l_fl_tile_root}, {"fl_event", l_fl_event},
        {"fl_dispense", l_fl_dispense}, {"fl_ubucket", l_fl_ubucket}, {"fl_fill_event", l_fl_fill_event},
        {"fl_ubucket_models", l_fl_ubucket_models}, {"fl_item_exists", l_fl_item_exists}, {NULL, NULL}};
    for (const luaL_Reg *r = F; r->name; r++) { lua_pushcfunction(ls, r->func); lua_setfield(ls, -2, r->name); }
    ub_models_hook();
    g_mods_forge_data_load_hook = fluid_defaults_load;
    g_lua_fluids_hook = lua_fluids_text;
    g_mods_forge_data_save_hook = fluid_defaults_save;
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
    if (g_mods_forge_data_load_hook == fluid_defaults_load) g_mods_forge_data_load_hook = NULL;
    if (g_lua_fluids_hook == lua_fluids_text) g_lua_fluids_hook = NULL;
    if (g_mods_forge_data_save_hook == fluid_defaults_save) g_mods_forge_data_save_hook = NULL;
    g_bucket_on = 0;
    g_bucket_listening = 0;   /* mods_shutdown clears the listeners after this */
    if (g_dispense_mod_hook == dispense_hook) g_dispense_mod_hook = NULL;
    if (g_item_lua_name_hook == ub_name) g_item_lua_name_hook = NULL;
    free(g_ub_fluids);
    g_ub_fluids = NULL;
    g_ub_fluid_count = 0;
    g_ub_id = -1;
    /* the bucket's models stay where a frame may still hold them (mods_models_release); the hook answers nothing */
    for (int i = 0; i < g_ub_model_count; i++) mods_models_release(g_ub_models[i].m);
    free(g_ub_models);
    g_ub_models = NULL;
    g_ub_model_count = 0;
    g_ub_model_item = -1;
    free(g_ubm_fluids);
    g_ubm_fluids = NULL;
    g_ubm_fluid_count = 0;
}

#endif /* SC_HAVE_LUA */
