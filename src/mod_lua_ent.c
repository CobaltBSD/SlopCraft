/* mod_lua_ent.c - the third part of the sc.* API (mod_lua.c, mod_lua_ext.c are the first two): what a Forge mod's
 * blocks, tile entities and items reach that the first two do not, on the engine layers both front ends share.
 *
 *   shapes           sc.blocks.register's bounding_box, collision_box, collision_boxes, selection_box, full_cube,
 *                    opaque, light_opacity, face_shape, passable - each a value or a function of the state, worked
 *                    out per state when the block registers (mods_blocks.c): Block.getBoundingBox,
 *                    getCollisionBoundingBox, addCollisionBoxToList, getSelectedBoundingBox, isFullCube,
 *                    isOpaqueCube, getLightOpacity, getBlockFaceShape, isPassable
 *   states           actual = {...} (the properties the metadata does not store), to_meta / from_meta
 *                    (getMetaFromState / getStateFromMeta), actual_state (getActualState), extended_state
 *                    (getExtendedState, for a model built in code): a block with more than 16 states
 *   comparators      comparator = n | "inventory" | function: getComparatorInputOverride
 *   inventories      sc.tiles.register{inventory = {size, stack_limit, sides, valid, can_insert, can_extract,
 *                    on_change, drop_on_break, screen}}: a tile entity's own slots (IInventory / ISidedInventory),
 *                    saved in its record as vanilla's "Items", reached by hoppers, droppers and pipes per side,
 *                    dropped when the block is broken, read by comparators; tile:get_item / set_item / insert /
 *                    extract / items / size / open / stack
 *   containers       sc.gui.open(name, player [, x, y, z]) on the server: the screen as a server window
 *                    (EntityPlayerMP.displayGUIChest) over the tile's inventory at x, y, z or the screen's own
 *                    storage, for any player, remote or not
 *   stack caps       sc.capabilities.register{..., items = {...} | attach = fn, sync}: data on item stacks, kept in
 *                    the stack's "ForgeCaps" (Forge's ItemStack.writeToNBT), sent to clients only when synced
 *                    (getNBTShareTag); sc.items.stack / held / read, a callback's e.stack
 *
 * Mobs' AI tasks and models built in code are mod_lua_mob.c. Everything the engine calls in here holds the bus lock. */
#include "mods.h"
#include "util.h"

#ifdef SC_HAVE_LUA

#include "block.h"
#include "entity.h"
#include "game.h"
#include "gui.h"
#include "item.h"
#include "net.h"
#include "player.h"
#include "server.h"
#include "world.h"
#include "crafting.h"
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
#include "mod_lua_internal.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

World *sv_world(int dim);                  /* server_net.c */
int server_is_running(void);
void world_update_comparator_output(World *w, int x, int y, int z, const Block *b);   /* world.c */
void inventory_helper_spawn_item_stack(World *w, double x, double y, double z, ItemStack st);   /* tileentity.c */
int stack_tags_equal(const ItemStack *a, const ItemStack *b);   /* item.c */
void nbt_remove(Nbt *c, const char *name);                      /* entity.c */
Nbt *nbt_clone(const Nbt *t);                                   /* item.c */
void modlua_mob_open(void);                /* mod_lua_mob.c */
void modlua_mob_close(void);
void modlua_mob_lifecycle(const char *phase);

static const char K_SCREENS = 0;     /* "mod:name" -> the screen's definition table (sc.gui.register's) */
static const char K_STACK_CAPS = 0;  /* capability -> {items = {name = true}, attach, default, sync, mod} */
static const char K_PENDING = 0;     /* array of {ref, uid, name, data}: stack capabilities read in this call */
static const char K_ORIG = 0;        /* the API functions this file wraps: "cap_get", "gui_open", ... */

static const char *const FACES[6] = {"down", "up", "north", "south", "west", "east"};
static const char *const FACE_SHAPES[] = {"solid", "bowl", "center_small", "middle_pole_thin", "center", "middle_pole",
                                          "center_big", "middle_pole_thick", "undefined", NULL};

static void orig_get(const char *name) {
    reg_get(&K_ORIG);
    lua_getfield(L, -1, name);
    lua_remove(L, -2);
}

/* a stack as a table: {item, count, damage}, and its capabilities when it has any */
static void push_stack_t(lua_State *ls, const ItemStack *s) {
    if (stack_empty(s)) { lua_pushnil(ls); return; }
    lua_createtable(ls, 0, 4);
    push_item_name(ls, item_by_id(s->id)); lua_setfield(ls, -2, "item");
    lua_pushinteger(ls, s->count); lua_setfield(ls, -2, "count");
    lua_pushinteger(ls, s->damage); lua_setfield(ls, -2, "damage");
    if (s->tag && nbt_get(s->tag, "ForgeCaps")) { modlua_push_nbt(ls, nbt_get(s->tag, "ForgeCaps")); lua_setfield(ls, -2, "caps"); }
}

/* a stack from a table {item, count, damage} or a "mod:item[@damage]" string (count at idx + 1); an empty one for nil */
static ItemStack arg_stack_t(lua_State *ls, int idx) {
    const Item *it = NULL;
    int count = 1, damage = 0;
    idx = idx < 0 ? lua_gettop(ls) + idx + 1 : idx;
    if (lua_isnoneornil(ls, idx)) return stack_make(0, 0, 0);
    if (lua_istable(ls, idx)) {
        lua_getfield(ls, idx, "item");
        it = lua_isstring(ls, -1) ? item_by_name(lua_tostring(ls, -1)) : NULL;
        lua_pop(ls, 1);
        count = (int)tnum(ls, idx, "count", 1);
        damage = (int)tnum(ls, idx, "damage", 0);
    } else {
        char name[160];
        const char *spec = luaL_checkstring(ls, idx), *at = strchr(spec, '@');
        size_t n = at ? (size_t)(at - spec) : strlen(spec);
        if (n >= sizeof name) luaL_error(ls, "item name too long");
        memcpy(name, spec, n);
        name[n] = 0;
        it = item_by_name(name);
        damage = at ? atoi(at + 1) : 0;
        if (lua_isnumber(ls, idx + 1)) count = (int)lua_tonumber(ls, idx + 1);
    }
    if (!it || it->id == 0 || count <= 0) return stack_make(0, 0, 0);
    return stack_make(it->id, count > 64 ? 64 : count, damage);
}

/* ================================================================== block states and shapes */

/* the state table of state index i of a state space: {property = "value"} */
static void push_space_state(lua_State *ls, const ModStateSpace *sp, int i) {
    lua_createtable(ls, 0, sp->n);
    for (int k = 0; k < sp->n; k++) {
        lua_pushstring(ls, sp->value[k][(i / sp->stride[k]) % sp->count[k]]);
        lua_setfield(ls, -2, sp->name[k]);
    }
}

/* the state index of base with the properties of the table at idx; -1 when it names what the block has not */
static int space_with(lua_State *ls, const ModStateSpace *sp, int base, int idx) {
    int s = base;
    idx = idx < 0 ? lua_gettop(ls) + idx + 1 : idx;
    lua_pushnil(ls);
    while (lua_next(ls, idx)) {
        char buf[32];
        const char *k = lua_type(ls, -2) == LUA_TSTRING ? lua_tostring(ls, -2) : NULL, *v = NULL;
        if (lua_type(ls, -1) == LUA_TBOOLEAN) v = lua_toboolean(ls, -1) ? "true" : "false";
        else if (lua_type(ls, -1) == LUA_TNUMBER) { snprintf(buf, sizeof buf, "%d", (int)lua_tonumber(ls, -1)); v = buf; }
        else if (lua_type(ls, -1) == LUA_TSTRING) v = lua_tostring(ls, -1);
        int found = 0;
        for (int p = 0; k && v && p < sp->n && !found; p++) {
            if (strcmp(sp->name[p], k)) continue;
            for (int j = 0; j < sp->count[p]; j++)
                if (!strcmp(sp->value[p][j], v)) {
                    s += (j - (s / sp->stride[p]) % sp->count[p]) * sp->stride[p];
                    found = 1;
                    break;
                }
        }
        lua_pop(ls, 1);
        if (!found) { lua_pop(ls, 1); return -1; }
    }
    return s;
}

/* d->default_props ("k=v,k=v") as a state index of the space */
static int space_default(const ModStateSpace *sp, const char *defaults) {
    char buf[256];
    int s = 0;
    snprintf(buf, sizeof buf, "%s", defaults ? defaults : "");
    for (char *tok = strtok(buf, ","); tok; tok = strtok(NULL, ",")) {
        char *eq = strchr(tok, '=');
        if (!eq) continue;
        *eq = 0;
        for (int p = 0; p < sp->n; p++) {
            if (strcmp(sp->name[p], tok)) continue;
            for (int j = 0; j < sp->count[p]; j++)
                if (!strcmp(sp->value[p][j], eq + 1)) s += j * sp->stride[p];
        }
    }
    return s;
}

/* calls the function at fn_idx with the state table of i (and extra, a string, when given); 1 result left, or an
 * error message */
static const char *call_state_fn(lua_State *ls, int fn_idx, const ModStateSpace *sp, int i, const char *extra) {
    static char err[300];
    lua_pushvalue(ls, fn_idx);
    push_space_state(ls, sp, i);
    if (extra) lua_pushstring(ls, extra);
    if (lua_pcall(ls, extra ? 2 : 1, 1, 0)) {
        snprintf(err, sizeof err, "%s", lua_tostring(ls, -1) ? lua_tostring(ls, -1) : "error");
        lua_pop(ls, 1);
        return err;
    }
    return NULL;
}

/* getMetaFromState / getStateFromMeta: d->state_meta and d->meta_state, for a block that has properties its
 * metadata does not store (actual = {...}) or its own mapping (to_meta / from_meta) */
static const char *meta_map(lua_State *ls, int t, ModBlockDef *d, const ModStateSpace *sp, int states, int def_index) {
    static char err[300];
    int is_actual[10] = {0}, any_actual = 0, top = lua_gettop(ls);
    lua_getfield(ls, t, "actual");
    if (lua_istable(ls, -1)) {
        for (int i = 1; i <= (int)lua_objlen(ls, -1); i++) {
            lua_rawgeti(ls, -1, i);
            const char *n = lua_tostring(ls, -1);
            int found = 0;
            for (int p = 0; n && p < sp->n; p++) if (!strcmp(sp->name[p], n)) { is_actual[p] = 1; found = 1; }
            lua_pop(ls, 1);
            if (!found) { snprintf(err, sizeof err, "actual names \"%s\", which is not one of the block's properties", n ? n : "?"); lua_settop(ls, top); return err; }
            any_actual = 1;
        }
    }
    lua_getfield(ls, t, "to_meta");
    int to_fn = lua_isfunction(ls, -1) ? lua_gettop(ls) : 0;
    lua_getfield(ls, t, "from_meta");
    int from_fn = lua_isfunction(ls, -1) ? lua_gettop(ls) : 0;
    if (!any_actual && !to_fn && !from_fn) { lua_settop(ls, top); return NULL; }
    if (!to_fn != !from_fn) { lua_settop(ls, top); return "to_meta and from_meta go together (Block.getMetaFromState / getStateFromMeta)"; }
    /* the stored properties' own numbering: the metadata, unless the mod gives its own mapping */
    int stored_stride[10], stored = 1;
    for (int p = sp->n - 1; p >= 0; p--) { stored_stride[p] = stored; if (!is_actual[p]) stored *= sp->count[p]; }
    if (!to_fn && stored > 16) { lua_settop(ls, top); return "the properties the metadata stores make more than 16 values: give to_meta / from_meta"; }
    d->state_meta = xmalloc((size_t)states);
    for (int i = 0; i < states; i++) {
        int m = 0;
        if (to_fn) {
            const char *e = call_state_fn(ls, to_fn, sp, i, NULL);
            if (e) { lua_settop(ls, top); return e; }
            m = (int)lua_tonumber(ls, -1);
            lua_pop(ls, 1);
            if (m < 0 || m > 15) { lua_settop(ls, top); return "to_meta returned a value outside 0..15"; }
        } else {
            for (int p = 0; p < sp->n; p++) if (!is_actual[p]) m += ((i / sp->stride[p]) % sp->count[p]) * stored_stride[p];
        }
        d->state_meta[i] = (uint8_t)m;
    }
    for (int m = 0; m < 16; m++) {
        int s = -1;
        if (from_fn) {
            lua_pushvalue(ls, from_fn);
            lua_pushinteger(ls, m);
            if (lua_pcall(ls, 1, 1, 0)) { snprintf(err, sizeof err, "from_meta: %s", lua_tostring(ls, -1)); lua_settop(ls, top); return err; }
            if (lua_istable(ls, -1)) s = space_with(ls, sp, def_index, -1);
            lua_pop(ls, 1);
        } else if (m < stored) {
            /* the stored properties from the metadata, the rest at the default state's values */
            s = def_index;
            for (int p = 0; p < sp->n; p++) {
                if (is_actual[p]) continue;
                int v = (m / stored_stride[p]) % sp->count[p];
                s += (v - (s / sp->stride[p]) % sp->count[p]) * sp->stride[p];
            }
        }
        d->meta_state[m] = (int16_t)s;
    }
    lua_settop(ls, top);
    return NULL;
}

/* a box {x0, y0, z0, x1, y1, z1} at idx into out; 0 when it is not one */
static int read_box(lua_State *ls, int idx, double *out) {
    idx = idx < 0 ? lua_gettop(ls) + idx + 1 : idx;
    if (!lua_istable(ls, idx) || lua_objlen(ls, idx) < 6) return 0;
    for (int k = 0; k < 6; k++) {
        lua_rawgeti(ls, idx, k + 1);
        out[k] = lua_tonumber(ls, -1);
        lua_pop(ls, 1);
    }
    return 1;
}

/* the field's value for state i pushed: the field itself, or what its function returns for the state */
static const char *state_value(lua_State *ls, int t, const char *field, const ModStateSpace *sp, int i, const char *extra) {
    lua_getfield(ls, t, field);
    if (!lua_isfunction(ls, -1)) return NULL;
    int fn = lua_gettop(ls);
    const char *e = call_state_fn(ls, fn, sp, i, extra);
    if (e) { lua_pop(ls, 1); return e; }
    lua_remove(ls, fn);
    return NULL;
}

static int face_shape_index(const char *s) {
    for (int i = 0; s && FACE_SHAPES[i]; i++) if (!strcmp(FACE_SHAPES[i], s)) return i;
    return -1;
}

static const char *const SHAPE_FIELDS[] = {"bounding_box", "collision_box", "collision_boxes", "selection_box",
                                           "full_cube", "light_opacity", "face_shape", "passable", NULL};

/* the per-state shapes of a block that gives any of SHAPE_FIELDS (or a function for opaque) */
static const char *shapes_def(lua_State *ls, int t, ModBlockDef *d, const ModStateSpace *sp, int states, int def_index) {
    static char err[300];
    int any = 0, top = lua_gettop(ls);
    for (int i = 0; SHAPE_FIELDS[i]; i++) { lua_getfield(ls, t, SHAPE_FIELDS[i]); if (!lua_isnil(ls, -1)) any = 1; lua_pop(ls, 1); }
    lua_getfield(ls, t, "opaque");
    int opaque_given = !lua_isnil(ls, -1), opaque_fn = lua_isfunction(ls, -1);
    lua_pop(ls, 1);
    if (opaque_fn) any = 1;
    if (!any) return NULL;
    int cap = states * 2 + 16, nboxes = 0;
    double (*boxes)[6] = xmalloc(sizeof *boxes * (size_t)cap);
    ModBlockShapes *sh = mods_shapes_new(states, 0);
    int opacity_given = 0;
#define FAIL(...) do { snprintf(err, sizeof err, __VA_ARGS__); free(boxes); mods_shapes_free(sh); lua_settop(ls, top); return err; } while (0)
    for (int i = 0; i < states; i++) {
        const char *e;
        double bb[6] = {0, 0, 0, 1, 1, 1};
        /* getBoundingBox */
        if ((e = state_value(ls, t, "bounding_box", sp, i, NULL))) FAIL("bounding_box: %s", e);
        if (!lua_isnil(ls, -1) && !read_box(ls, -1, bb)) FAIL("bounding_box is {x0, y0, z0, x1, y1, z1}");
        lua_pop(ls, 1);
        memcpy(sh->bbox[i], bb, sizeof bb);
        /* getSelectedBoundingBox: the bounding box unless given */
        memcpy(sh->sel[i], bb, sizeof bb);
        if ((e = state_value(ls, t, "selection_box", sp, i, NULL))) FAIL("selection_box: %s", e);
        if (!lua_isnil(ls, -1) && !read_box(ls, -1, sh->sel[i])) FAIL("selection_box is {x0, y0, z0, x1, y1, z1}");
        lua_pop(ls, 1);
        /* getCollisionBoundingBox: the bounding box unless given; false is NULL_AABB */
        int has_cbox = 1;
        memcpy(sh->cbox[i], bb, sizeof bb);
        if ((e = state_value(ls, t, "collision_box", sp, i, NULL))) FAIL("collision_box: %s", e);
        if (lua_type(ls, -1) == LUA_TBOOLEAN && !lua_toboolean(ls, -1)) has_cbox = 0;
        else if (!lua_isnil(ls, -1) && !read_box(ls, -1, sh->cbox[i])) FAIL("collision_box is {x0, y0, z0, x1, y1, z1} or false");
        lua_pop(ls, 1);
        if (!has_cbox) sh->flags[i] |= MSH_NO_CBOX;
        /* addCollisionBoxToList: the boxes given, else the collision box */
        sh->col_first[i] = nboxes;
        if ((e = state_value(ls, t, "collision_boxes", sp, i, NULL))) FAIL("collision_boxes: %s", e);
        if (lua_istable(ls, -1)) {
            int n = (int)lua_objlen(ls, -1);
            for (int k = 1; k <= n; k++) {
                if (nboxes == cap) { cap *= 2; boxes = xrealloc(boxes, sizeof *boxes * (size_t)cap); }
                lua_rawgeti(ls, -1, k);
                if (!read_box(ls, -1, boxes[nboxes])) FAIL("collision_boxes is a list of {x0, y0, z0, x1, y1, z1}");
                lua_pop(ls, 1);
                nboxes++;
            }
        } else if (!lua_isnil(ls, -1)) FAIL("collision_boxes is a list of boxes");
        else if (has_cbox) {
            if (nboxes == cap) { cap *= 2; boxes = xrealloc(boxes, sizeof *boxes * (size_t)cap); }
            memcpy(boxes[nboxes++], sh->cbox[i], sizeof bb);
        }
        lua_pop(ls, 1);
        /* isFullCube: the bounding box is the whole block, unless given */
        int full = bb[0] <= 0 && bb[1] <= 0 && bb[2] <= 0 && bb[3] >= 1 && bb[4] >= 1 && bb[5] >= 1;
        if ((e = state_value(ls, t, "full_cube", sp, i, NULL))) FAIL("full_cube: %s", e);
        if (!lua_isnil(ls, -1)) full = lua_toboolean(ls, -1);
        lua_pop(ls, 1);
        /* isOpaqueCube: as given, else a full cube is opaque */
        int opaque = full;
        if (opaque_given) {
            if ((e = state_value(ls, t, "opaque", sp, i, NULL))) FAIL("opaque: %s", e);
            opaque = lua_toboolean(ls, -1);
            lua_pop(ls, 1);
        }
        sh->flags[i] |= (full ? MSH_FULL_CUBE : 0) | (opaque ? MSH_OPAQUE : 0);
        /* getLightOpacity(state): as given (0..255); else the block's, set below */
        if ((e = state_value(ls, t, "light_opacity", sp, i, NULL))) FAIL("light_opacity: %s", e);
        if (lua_isnumber(ls, -1)) {
            int o = (int)lua_tonumber(ls, -1);
            sh->opacity[i] = (uint8_t)(o < 0 ? 0 : o > 255 ? 255 : o);
            opacity_given = 1;
        }
        lua_pop(ls, 1);
        /* getBlockFaceShape: one shape, one per side ({up = ..., default = ...}) or a function (state, side); a full cube
         * is SOLID and anything else UNDEFINED unless said */
        lua_getfield(ls, t, "face_shape");
        int ftype = lua_type(ls, -1);
        lua_pop(ls, 1);
        for (int f = 0; f < 6; f++) {
            int v = full ? 0 : 8;
            if (ftype == LUA_TFUNCTION) {
                if ((e = state_value(ls, t, "face_shape", sp, i, FACES[f]))) FAIL("face_shape: %s", e);
            } else if (ftype == LUA_TTABLE) {
                lua_getfield(ls, t, "face_shape");
                lua_getfield(ls, -1, FACES[f]);
                if (lua_isnil(ls, -1)) { lua_pop(ls, 1); lua_getfield(ls, -1, "default"); }
                lua_remove(ls, -2);
            } else lua_getfield(ls, t, "face_shape");
            if (!lua_isnil(ls, -1)) {
                v = face_shape_index(lua_tostring(ls, -1));
                if (v < 0) FAIL("face_shape: \"%s\" is not solid, bowl, center_small, middle_pole_thin, center, middle_pole, "
                                "center_big, middle_pole_thick or undefined", lua_tostring(ls, -1) ? lua_tostring(ls, -1) : "?");
            }
            lua_pop(ls, 1);
            sh->faces[i][f] = (uint8_t)v;
        }
        /* isPassable: as given, else the material's (!blocksMovement) */
        if ((e = state_value(ls, t, "passable", sp, i, NULL))) FAIL("passable: %s", e);
        if (lua_isnil(ls, -1)) sh->flags[i] |= MSH_PASS_DEFAULT;
        else if (lua_toboolean(ls, -1)) sh->flags[i] |= MSH_PASSABLE;
        lua_pop(ls, 1);
    }
#undef FAIL
    sh->col_first[states] = nboxes;
    free(sh->col);
    sh->col = xmalloc(sizeof *sh->col * (size_t)(nboxes > 0 ? nboxes : 1));
    if (nboxes) memcpy(sh->col, boxes, sizeof *boxes * (size_t)nboxes);
    free(boxes);
    /* the Block constructor's lightOpacity: 255 when the default state is an opaque cube, else 0, for every state */
    if (!opacity_given)
        for (int i = 0; i < states; i++) sh->opacity[i] = (sh->flags[def_index] & MSH_OPAQUE) ? 255 : 0;
    d->shapes = sh;
    /* what mods.c makes of the block before its shapes are asked: its layer, fullBlock */
    d->opaque = (sh->flags[def_index] & MSH_OPAQUE) != 0;
    d->partial = !(sh->flags[def_index] & MSH_FULL_CUBE);
    lua_settop(ls, top);
    return NULL;
}

const char *modlua_ent_block_def(lua_State *ls, int t, ModBlockDef *d) {
    ModStateSpace sp;
    const char *e;
    int states = 1;
    memset(&sp, 0, sizeof sp);
    for (int m = 0; m < 16; m++) d->meta_state[m] = -1;
    if (d->props[0] && !(states = mods_state_space(d->props, &sp))) return "the block's properties make more states than a block can have";
    int def_index = space_default(&sp, d->default_props);
    lua_getfield(ls, t, "actual_state");
    if (lua_isfunction(ls, -1)) d->callbacks |= MOD_BCB_ACTUAL;
    lua_pop(ls, 1);
    lua_getfield(ls, t, "comparator");
    if (lua_isnumber(ls, -1) || lua_isfunction(ls, -1) || lua_isstring(ls, -1)) d->callbacks |= MOD_BCB_COMPARATOR;
    lua_pop(ls, 1);
    if ((e = meta_map(ls, t, d, &sp, states, def_index))) return e;
    if ((e = shapes_def(ls, t, d, &sp, states, def_index))) return e;
    return NULL;
}

/* ---- the block hooks: getActualState, getComparatorInputOverride */

static uint32_t lb_actual(void *ctx, const ModBlockDef *d, World *w, int x, int y, int z, uint32_t s) {
    uint32_t r = 0;
    (void)ctx;
    if (!modlua_block_field(d, "actual_state")) return 0;
    if (!lua_isfunction(L, -1)) { lua_pop(L, 1); return 0; }
    modlua_push_block_ctx(w, x, y, z, s);
    if (modlua_run_as(d->mod, w, 1, 1)) {
        const char *bad;
        if (lua_istable(L, -1)) r = modlua_with_props(L, s, -1, &bad);
        lua_pop(L, 1);
    }
    return r;
}

typedef struct LuaInv LuaInv;
static LuaInv *inv_find(World *w, int x, int y, int z);
static int inv_comparator(const LuaInv *inv);

static int lb_comparator(void *ctx, const ModBlockDef *d, World *w, int x, int y, int z, uint32_t s) {
    int r = 0;
    (void)ctx;
    if (!modlua_block_field(d, "comparator")) return 0;
    if (lua_type(L, -1) == LUA_TNUMBER) { r = (int)lua_tonumber(L, -1); lua_pop(L, 1); return r; }
    if (lua_type(L, -1) == LUA_TSTRING) {
        /* "inventory": Container.calcRedstone(world.getTileEntity(pos)) */
        LuaInv *inv = !strcmp(lua_tostring(L, -1), "inventory") ? inv_find(w, x, y, z) : NULL;
        lua_pop(L, 1);
        return inv ? inv_comparator(inv) : 0;
    }
    if (!lua_isfunction(L, -1)) { lua_pop(L, 1); return 0; }
    modlua_push_block_ctx(w, x, y, z, s);
    if (modlua_run_as(d->mod, w, 1, 1)) { r = (int)lua_tonumber(L, -1); lua_pop(L, 1); }
    return r;
}

/* Block.getExtendedState for a model built in code (mod_lua_ext.c model_quads): the block's extended_state(ctx), or
 * nil, pushed */
void modlua_ent_push_extended(uint32_t s, World *w, int x, int y, int z) {
    const Block *b = bs_block(s);
    const ModBlockDef *d = mods_block_def(b->id);
    if (!d || !modlua_block_field(d, "extended_state")) { lua_pushnil(L); return; }
    if (!lua_isfunction(L, -1)) { lua_pop(L, 1); lua_pushnil(L); return; }
    modlua_push_block_ctx(w, x, y, z, s);
    if (!modlua_run_as(d->mod, w, 1, 1)) lua_pushnil(L);
}

/* ================================================================== tile entities' inventories
 * A tile type's inventory is the engine's array of stacks (so a hopper, a dropper, a window and a comparator reach it
 * without Lua), one per tile at a position of a server world, made with the tile and freed with it. A window holds a
 * reference: an inventory whose tile went away while a window was open lives on, dead, until the window closes
 * (IInventory.isUsableByPlayer is false from then on, which closes it on the next tick). */
struct LuaInv {
    World *w;                     /* NULL for a screen's own storage */
    int x, y, z;
    int size, limit;
    ItemStack *items;
    int refs, dead;
    char tile_id[96];             /* the tile type (its definition's inventory table says the rules) */
    char screen[160];             /* a screen's own storage: "mod:name" */
    LuaInv *next;
};

#define INV_BUCKETS 1024
static LuaInv *g_inv[INV_BUCKETS];
static LuaInv *g_screen_invs;     /* the screens' own storage, a list */

static unsigned inv_bucket(const World *w, int x, int y, int z) {
    return ((unsigned)(uintptr_t)w * 2654435761u ^ (unsigned)x * 73856093u ^ (unsigned)y * 19349663u ^ (unsigned)z * 83492791u) % INV_BUCKETS;
}

static LuaInv *inv_find(World *w, int x, int y, int z) {
    if (!w) return NULL;
    for (LuaInv *i = g_inv[inv_bucket(w, x, y, z)]; i; i = i->next)
        if (i->w == w && i->x == x && i->y == y && i->z == z && !i->dead) return i;
    return NULL;
}

static void inv_free(LuaInv *inv) {
    for (int i = 0; i < inv->size; i++) stack_free(&inv->items[i]);
    free(inv->items);
    free(inv);
}

/* the inventory leaves the table; freed now, or when the last window lets go */
static void inv_kill(LuaInv *inv) {
    LuaInv **p = &g_inv[inv_bucket(inv->w, inv->x, inv->y, inv->z)];
    while (*p && *p != inv) p = &(*p)->next;
    if (*p) *p = inv->next;
    inv->dead = 1;
    inv->next = NULL;
    if (inv->refs <= 0) inv_free(inv);
}

static LuaInv *inv_new(World *w, int x, int y, int z, int size, int limit, const char *tile_id) {
    LuaInv *old = inv_find(w, x, y, z);
    if (old) inv_kill(old);
    LuaInv *inv = xcalloc(1, sizeof *inv);
    inv->w = w; inv->x = x; inv->y = y; inv->z = z;
    inv->size = size;
    inv->limit = limit > 0 ? limit : 64;
    inv->items = xcalloc((size_t)size, sizeof *inv->items);
    snprintf(inv->tile_id, sizeof inv->tile_id, "%s", tile_id ? tile_id : "");
    unsigned b = inv_bucket(w, x, y, z);
    inv->next = g_inv[b];
    g_inv[b] = inv;
    return inv;
}

/* Container.calcRedstoneFromInventory */
static int inv_comparator(const LuaInv *inv) {
    int n = 0;
    float f = 0.0f;
    if (!inv || inv->size <= 0) return 0;
    for (int j = 0; j < inv->size; j++) {
        const ItemStack *s = &inv->items[j];
        if (stack_empty(s)) continue;
        int max = stack_max_size(s);
        f += (float)s->count / (float)(inv->limit < max ? inv->limit : max);
        n++;
    }
    f /= (float)inv->size;
    return (int)floorf(f * 14.0f) + (n > 0 ? 1 : 0);
}

/* the inventory table of a tile type's definition pushed; 0 and nothing pushed when it has none */
static int inv_spec(const char *tile_id) {
    if (!tile_id || !tile_id[0] || !modlua_tile_def(tile_id)) return 0;
    lua_getfield(L, -1, "inventory");
    lua_remove(L, -2);
    if (lua_istable(L, -1)) return 1;
    lua_pop(L, 1);
    return 0;
}

/* the mod of a tile type ("mod:tile") into buf */
static const char *tile_mod(const char *tile_id, char *buf, size_t cap) {
    const char *c = strchr(tile_id, ':');
    snprintf(buf, cap, "%.*s", c ? (int)(c - tile_id) : 0, tile_id);
    return buf;
}

/* calls the inventory spec's field(tile, args...) with the nargs arguments on the stack; its result's truth, or def when
 * the spec has no such function (or it returned nil) */
static int inv_call_bool(LuaInv *inv, const char *field, int nargs, int def) {
    int base = lua_gettop(L) - nargs, r = def;
    char mod[64];
    if (!inv->w || !inv_spec(inv->tile_id)) { lua_settop(L, base); return def; }
    lua_getfield(L, -1, field);
    lua_remove(L, -2);
    if (!lua_isfunction(L, -1) || !modlua_tile_get_obj(inv->w, inv->x, inv->y, inv->z)) { lua_settop(L, base); return def; }
    lua_insert(L, base + 1);              /* tile, args..., fn */
    lua_insert(L, base + 1);              /* fn, tile, args... */
    if (modlua_run_as(tile_mod(inv->tile_id, mod, sizeof mod), inv->w, 1 + nargs, 1)) {
        if (!lua_isnil(L, -1)) r = lua_toboolean(L, -1);
    }
    lua_settop(L, base);
    return r;
}

/* the slots a side reaches (ISidedInventory.getSlotsForFace): the spec's sides[face] (or sides.default), every slot
 * otherwise; written to out (at most cap), the count returned */
static int inv_side_slots(LuaInv *inv, int side, int *out, int cap) {
    int n = 0;
    if (inv->w && inv_spec(inv->tile_id)) {
        lua_getfield(L, -1, "sides");
        if (lua_istable(L, -1)) {
            lua_getfield(L, -1, side >= 0 && side < 6 ? FACES[side] : "default");
            if (lua_isnil(L, -1)) { lua_pop(L, 1); lua_getfield(L, -1, "default"); }
            if (lua_istable(L, -1)) {
                for (int i = 1; i <= (int)lua_objlen(L, -1) && n < cap; i++) {
                    lua_rawgeti(L, -1, i);
                    int s = (int)lua_tonumber(L, -1);
                    lua_pop(L, 1);
                    if (s >= 0 && s < inv->size) out[n++] = s;
                }
                lua_pop(L, 3);
                return n;
            }
            lua_pop(L, 1);
        }
        lua_pop(L, 2);
    }
    for (int i = 0; i < inv->size && n < cap; i++) out[n++] = i;
    return n;
}

static void push_tile_args_stack(const ItemStack *st) { push_stack_t(L, st); }

/* IInventory.isItemValidForSlot */
static int inv_valid(LuaInv *inv, int slot, const ItemStack *st) {
    lua_pushinteger(L, slot);
    push_tile_args_stack(st);
    return inv_call_bool(inv, "valid", 2, 1);
}

/* ISidedInventory.canInsertItem / canExtractItem */
static int inv_can(LuaInv *inv, const char *field, int slot, const ItemStack *st, int side) {
    lua_pushinteger(L, slot);
    push_tile_args_stack(st);
    lua_pushstring(L, side >= 0 && side < 6 ? FACES[side] : "none");
    return inv_call_bool(inv, field, 3, 1);
}

/* IInventory.markDirty after the engine changed the inventory (a hopper, a window, a dropper): the chunk is saved,
 * the comparators next to it look again, and the spec's on_change(tile) runs */
static void inv_changed(LuaInv *inv) {
    if (!inv->w) return;
    mods_tile_mark_dirty(inv->w, inv->x, inv->z);
    world_update_comparator_output(inv->w, inv->x, inv->y, inv->z, bs_block(world_get_state(inv->w, inv->x, inv->y, inv->z)));
    if (inv_spec(inv->tile_id)) {
        int base = lua_gettop(L) - 1;
        char mod[64];
        lua_getfield(L, -1, "on_change");
        lua_remove(L, -2);
        if (lua_isfunction(L, -1) && modlua_tile_get_obj(inv->w, inv->x, inv->y, inv->z))
            modlua_run_as(tile_mod(inv->tile_id, mod, sizeof mod), inv->w, 1, 0);
        lua_settop(L, base);
    }
}

/* ---- the tile provider's side: made with the tile, saved in its record, dropped when its block is broken */

void modlua_ent_tile_load(World *w, int x, int y, int z, const char *tile_id, const Nbt *tag) {
    if (!w || w->is_remote || !inv_spec(tile_id)) return;
    int size = (int)tnum(L, lua_gettop(L), "size", 27), limit = (int)tnum(L, lua_gettop(L), "stack_limit", 64);
    lua_pop(L, 1);
    if (size < 1) size = 1;
    if (size > 256) size = 256;
    LuaInv *inv = inv_new(w, x, y, z, size, limit, tile_id);
    if (tag) tile_items_load(tag, inv->items, inv->size);
}

void modlua_ent_tile_unload(World *w, int x, int y, int z, int removed) {
    LuaInv *inv = w ? inv_find(w, x, y, z) : NULL;
    if (!inv) return;
    int drop = 1;
    if (inv_spec(inv->tile_id)) { drop = tbool(L, lua_gettop(L), "drop_on_break", 1); lua_pop(L, 1); }
    if (removed && drop) {
        /* BlockContainer.breakBlock: InventoryHelper.dropInventoryItems, then World.updateComparatorOutputLevel */
        for (int i = 0; i < inv->size; i++) {
            if (stack_empty(&inv->items[i])) continue;
            ItemStack st = inv->items[i];
            memset(&inv->items[i], 0, sizeof st);
            inventory_helper_spawn_item_stack(w, x, y, z, st);
        }
        world_update_comparator_output(w, x, y, z, bs_block(world_get_state(w, x, y, z)));
    }
    inv_kill(inv);
}

void modlua_ent_world_closed(World *w) {
    for (int b = 0; b < INV_BUCKETS; b++)
        for (LuaInv *i = g_inv[b], *n; i; i = n) {
            n = i->next;
            if (i->w == w) inv_kill(i);
        }
}

void modlua_ent_tile_save(World *w, int x, int y, int z, Nbt *record) {
    LuaInv *inv = w ? inv_find(w, x, y, z) : NULL;
    if (inv && record) tile_items_save(w, record, inv->items, inv->size);
}

/* a command rewrote the record (/blockdata, /replaceitem block, /setblock's clear): the tile's data and items read it */
static void t_read(void *ctx, World *w, int x, int y, int z, const Nbt *tag) {
    (void)ctx;
    mods_lock();
    LuaInv *inv = inv_find(w, x, y, z);
    if (inv) {
        for (int i = 0; i < inv->size; i++) stack_free(&inv->items[i]);
        tile_items_load(tag, inv->items, inv->size);
    }
    if (modlua_tile_get_obj(w, x, y, z)) {
        modlua_push_nbt(L, nbt_get(tag, "LuaData"));
        if (lua_istable(L, -1)) lua_setfield(L, -2, "data");
        else lua_pop(L, 1);
        lua_pop(L, 1);
    }
    mods_unlock();
}

/* the hoppers' side (Forge's SidedInvWrapper over an ISidedInventory): the slots a side reaches, numbered as the side
 * lists them */
static int t_item_slots(void *ctx, World *w, int x, int y, int z, int side) {
    int slots[256], n;
    (void)ctx;
    mods_lock();
    LuaInv *inv = inv_find(w, x, y, z);
    n = inv ? inv_side_slots(inv, side, slots, 256) : -1;
    mods_unlock();
    return n;
}

static void t_item_insert(void *ctx, World *w, int x, int y, int z, int side, ItemStack *stack, int simulate) {
    int slots[256], n, changed = 0;
    (void)ctx;
    if (stack_empty(stack)) return;
    mods_lock();
    LuaInv *inv = inv_find(w, x, y, z);
    n = inv ? inv_side_slots(inv, side, slots, 256) : 0;
    /* SidedInvWrapper.insertItem slot by slot: isItemValidForSlot and canInsertItem, then into an empty slot or onto a
     * stack it combines with, up to min(the stack's max, getInventoryStackLimit) */
    for (int k = 0; k < n && !stack_empty(stack); k++) {
        int i = slots[k];
        ItemStack *d = &inv->items[i];
        if (!inv_valid(inv, i, stack) || !inv_can(inv, "can_insert", i, stack, side)) continue;
        int max = stack_max_size(stack) < inv->limit ? stack_max_size(stack) : inv->limit;
        if (stack_empty(d)) {
            int take = stack->count < max ? stack->count : max;
            if (!simulate) { stack_free(d); *d = stack_copy(stack); d->count = take; }
            stack->count -= take;
            changed = 1;
        } else if (d->id == stack->id && d->damage == stack->damage && stack_tags_equal(d, stack) && d->count < max) {
            int take = max - d->count < stack->count ? max - d->count : stack->count;
            if (!simulate) d->count += take;
            stack->count -= take;
            changed = 1;
        }
    }
    if (stack->count <= 0) { stack_free(stack); *stack = stack_make(0, 0, 0); }
    if (changed && !simulate) inv_changed(inv);
    mods_unlock();
}

static void t_item_extract(void *ctx, World *w, int x, int y, int z, int side, int slot, int amount, int simulate,
                           ItemStack *out) {
    int slots[256], n;
    (void)ctx;
    *out = stack_make(0, 0, 0);
    mods_lock();
    LuaInv *inv = inv_find(w, x, y, z);
    n = inv ? inv_side_slots(inv, side, slots, 256) : 0;
    if (slot >= 0 && slot < n && amount > 0) {
        int i = slots[slot];
        ItemStack *s = &inv->items[i];
        if (!stack_empty(s) && inv_can(inv, "can_extract", i, s, side)) {
            int take = amount < s->count ? amount : s->count;
            *out = stack_copy(s);
            out->count = take;
            if (!simulate) {
                s->count -= take;
                if (s->count <= 0) stack_free(s);
                inv_changed(inv);
            }
        }
    }
    mods_unlock();
}

/* /replaceitem block's IInventory.getSizeInventory */
static int t_inv_size(World *w, int x, int y, int z) {
    LuaInv *inv = inv_find(w, x, y, z);
    return inv ? inv->size : 0;
}

/* [luagui] a tile's inventory as mod_lua_gui.c's containers reach it, with the bus lock held: its stacks (NULL when the
 * position has none), size and getInventoryStackLimit; isItemValidForSlot; markDirty (on_change and the comparators) */
ItemStack *modlua_ent_inv(World *w, int x, int y, int z, int *size, int *limit) {
    LuaInv *inv = w && !w->is_remote ? inv_find(w, x, y, z) : NULL;
    if (!inv) return NULL;
    if (size) *size = inv->size;
    if (limit) *limit = inv->limit;
    return inv->items;
}
int modlua_ent_inv_valid(World *w, int x, int y, int z, int slot, const ItemStack *st) {
    LuaInv *inv = w ? inv_find(w, x, y, z) : NULL;
    return inv && slot >= 0 && slot < inv->size ? inv_valid(inv, slot, st) : 1;
}
void modlua_ent_inv_changed(World *w, int x, int y, int z) {
    LuaInv *inv = w ? inv_find(w, x, y, z) : NULL;
    if (inv) inv_changed(inv);
}

void modlua_ent_tile_provider(ModTileProvider *p) {
    g_mods_tile_inv_size_hook = t_inv_size;
    p->read = t_read;
    p->item_slots = t_item_slots;
    p->item_insert = t_item_insert;
    p->item_extract = t_item_extract;
}

/* ---- the tile's methods */

static LuaInv *tile_inv(lua_State *ls, int idx) {
    int x, y, z;
    luaL_checktype(ls, idx, LUA_TTABLE);
    World *w = modlua_tile_world(ls, idx);
    modlua_tile_pos(ls, idx, &x, &y, &z);
    LuaInv *inv = w && !w->is_remote ? inv_find(w, x, y, z) : NULL;
    if (!inv) luaL_error(ls, "this tile entity has no inventory on this side (inventories are the server's)");
    return inv;
}

static int check_slot(lua_State *ls, LuaInv *inv, int idx) {
    int s = (int)luaL_checknumber(ls, idx);
    if (s < 0 || s >= inv->size) luaL_error(ls, "slot %d is outside 0..%d", s, inv->size - 1);
    return s;
}

/* a change the mod made: the chunk is saved and the comparators look again (its own on_change is not run for it) */
static void inv_touched(LuaInv *inv) {
    mods_tile_mark_dirty(inv->w, inv->x, inv->z);
    world_update_comparator_output(inv->w, inv->x, inv->y, inv->z, bs_block(world_get_state(inv->w, inv->x, inv->y, inv->z)));
}

static int l_tile_size(lua_State *ls) { lua_pushinteger(ls, tile_inv(ls, 1)->size); return 1; }
static int l_tile_get_item(lua_State *ls) { LuaInv *inv = tile_inv(ls, 1); push_stack_t(ls, &inv->items[check_slot(ls, inv, 2)]); return 1; }
static int l_tile_set_item(lua_State *ls) {
    LuaInv *inv = tile_inv(ls, 1);
    int s = check_slot(ls, inv, 2);
    ItemStack st = arg_stack_t(ls, 3);
    stack_free(&inv->items[s]);
    inv->items[s] = st;
    inv_touched(inv);
    return 0;
}
static int l_tile_items(lua_State *ls) {
    LuaInv *inv = tile_inv(ls, 1);
    lua_createtable(ls, inv->size, 0);
    for (int i = 0; i < inv->size; i++) {
        if (stack_empty(&inv->items[i])) continue;
        push_stack_t(ls, &inv->items[i]);
        lua_rawseti(ls, -2, i);
    }
    return 1;
}
/* tile:insert(stack [, side]) -> what did not fit (a count): as a hopper puts it in from that side */
static int l_tile_insert(lua_State *ls) {
    LuaInv *inv = tile_inv(ls, 1);
    ItemStack st = arg_stack_t(ls, 2);
    int side = lua_isstring(ls, 3) ? -1 : 6;
    for (int i = 0; i < 6 && lua_isstring(ls, 3); i++) if (!strcmp(FACES[i], lua_tostring(ls, 3))) side = i;
    t_item_insert(NULL, inv->w, inv->x, inv->y, inv->z, side, &st, 0);
    lua_pushinteger(ls, stack_empty(&st) ? 0 : st.count);
    stack_free(&st);
    return 1;
}
/* tile:extract(slot, n) -> the stack taken out of that slot, or nil */
static int l_tile_extract(lua_State *ls) {
    LuaInv *inv = tile_inv(ls, 1);
    int s = check_slot(ls, inv, 2), n = (int)luaL_optnumber(ls, 3, 64);
    ItemStack *st = &inv->items[s];
    if (stack_empty(st) || n <= 0) { lua_pushnil(ls); return 1; }
    ItemStack out = stack_copy(st);
    out.count = n < st->count ? n : st->count;
    st->count -= out.count;
    if (st->count <= 0) stack_free(st);
    inv_touched(inv);
    push_stack_t(ls, &out);
    stack_free(&out);
    return 1;
}
static int l_tile_comparator(lua_State *ls) { lua_pushinteger(ls, inv_comparator(tile_inv(ls, 1))); return 1; }

/* ================================================================== containers: sc.gui on the server */

static int screen_open_for(lua_State *ls, ServerPlayer *sp, const char *mod, const char *name, int has_pos, int x, int y, int z);

/* tile:open(player [, screen]): the screen (the tile type's inventory.screen, or the one named) for the player */
static int l_tile_open(lua_State *ls) {
    int x, y, z;
    LuaInv *inv = tile_inv(ls, 1);
    ServerPlayer *sp = NULL;
    arg_player(ls, 2, &sp);
    if (!sp) return luaL_error(ls, "a screen opens for a player the server serves");
    char screen[160] = "";
    if (lua_isstring(ls, 3)) snprintf(screen, sizeof screen, "%s", lua_tostring(ls, 3));
    else if (inv_spec(inv->tile_id)) { snprintf(screen, sizeof screen, "%s", tstr(ls, lua_gettop(ls), "screen", "")); lua_pop(ls, 1); }
    char mod[64], nm[96];
    const char *c = strchr(screen, ':');
    if (!screen[0]) return luaL_error(ls, "the tile's inventory names no screen (inventory.screen)");
    if (c) { snprintf(mod, sizeof mod, "%.*s", (int)(c - screen), screen); snprintf(nm, sizeof nm, "%s", c + 1); }
    else { snprintf(mod, sizeof mod, "%s", cur_mod(ls)); snprintf(nm, sizeof nm, "%s", screen); }
    modlua_tile_pos(ls, 1, &x, &y, &z);
    lua_pushinteger(ls, screen_open_for(ls, sp, mod, nm, 1, x, y, z));
    return 1;
}

/* the screen's own storage (one per screen definition, like an ender chest's), the server's; saved with the world */
static LuaInv *screen_inv(const ModGuiDef *g) {
    char key[160];
    snprintf(key, sizeof key, "%s:%s", g->mod, g->name);
    for (LuaInv *i = g_screen_invs; i; i = i->next) if (!strcmp(i->screen, key)) return i;
    LuaInv *inv = xcalloc(1, sizeof *inv);
    inv->size = g->rows * 9;
    inv->limit = 64;
    inv->items = xcalloc((size_t)inv->size, sizeof *inv->items);
    snprintf(inv->screen, sizeof inv->screen, "%s", key);
    inv->refs = 1;               /* never freed while the game runs */
    inv->next = g_screen_invs;
    g_screen_invs = inv;
    return inv;
}

/* the window's view of an inventory (server_window.c SvModContainer) */
typedef struct WinRef { LuaInv *inv; char screen[160]; World *w; int x, y, z, has_pos; } WinRef;

static int win_valid(void *p, int slot, const ItemStack *st) {
    WinRef *r = p;
    int ok;
    if (!r->inv->w) return 1;
    mods_lock();
    ok = r->inv->dead ? 0 : inv_valid(r->inv, slot, st);
    mods_unlock();
    return ok;
}
static int win_limit(void *p, int slot) { (void)slot; return ((WinRef *)p)->inv->limit; }
static int win_alive(void *p) { return !((WinRef *)p)->inv->dead; }

/* after a click changed the slots: markDirty, then the screen's on_click(ctx) as it always ran */
static void win_changed(void *p, Entity *player) {
    WinRef *r = p;
    mods_lock();
    if (!r->inv->dead && r->inv->w) inv_changed(r->inv);
    reg_get(&K_SCREENS);
    lua_getfield(L, -1, r->screen);
    lua_remove(L, -2);
    if (lua_istable(L, -1)) {
        lua_getfield(L, -1, "on_click");
        lua_getfield(L, -2, "mod");
        const char *mod = lua_tostring(L, -1);
        char modbuf[64];
        snprintf(modbuf, sizeof modbuf, "%s", mod ? mod : "");
        lua_pop(L, 1);
        lua_remove(L, -2);
        if (lua_isfunction(L, -1)) {
            lua_createtable(L, 0, 6);
            if (player) { lua_pushstring(L, entity_player_name(player)); lua_setfield(L, -2, "player"); }
            if (r->has_pos) {
                lua_pushinteger(L, r->x); lua_setfield(L, -2, "x");
                lua_pushinteger(L, r->y); lua_setfield(L, -2, "y");
                lua_pushinteger(L, r->z); lua_setfield(L, -2, "z");
            }
            lua_pushstring(L, r->screen); lua_setfield(L, -2, "screen");
            lua_pushboolean(L, 0); lua_setfield(L, -2, "remote");
            modlua_run_as(modbuf, r->w, 1, 0);
        } else lua_pop(L, 1);
    } else lua_pop(L, 1);
    mods_unlock();
}

static void win_closed(void *p, Entity *player) {
    WinRef *r = p;
    (void)player;
    mods_lock();
    if (--r->inv->refs <= 0 && r->inv->dead) inv_free(r->inv);
    mods_unlock();
    free(r);
}

/* EntityPlayerMP.displayGUIChest: the screen's window for the player, over the tile's inventory at x, y, z (has_pos) or
 * the screen's own storage; the window id, 0 when it could not be opened */
static int screen_open_for(lua_State *ls, ServerPlayer *sp, const char *mod, const char *name, int has_pos, int x, int y, int z) {
    const ModGuiDef *g = mods_gui_find(mod, name);
    LuaInv *inv;
    if (!g) return luaL_error(ls, "no screen \"%s:%s\" is registered", mod, name);
    if (!sp || !sp->p) return luaL_error(ls, "a screen opens for a player the server serves");
    World *w = sp->p->e.world;
    if (has_pos) {
        inv = inv_find(w, x, y, z);
        if (!inv) return luaL_error(ls, "there is no tile entity with an inventory at %d %d %d", x, y, z);
    } else inv = screen_inv(g);
    /* the vanilla GUI that shows that many slots: a hopper's five, a dispenser's nine, a chest's rows */
    const char *type = NULL;
    if (inv->size == 5) type = "minecraft:hopper";
    else if (inv->size == 9 && g->rows != 1) type = "minecraft:dispenser";
    else if (inv->size % 9 == 0 && inv->size <= 54) type = "minecraft:container";
    if (!type) return luaL_error(ls, "an inventory of %d slots has no screen (5, 9 or rows of 9 up to 54)", inv->size);
    /* the title: the mod's translation of container.<mod>.<name> when the game has one, else its title */
    char key[192], json[512];
    Buf b = {0};
    snprintf(key, sizeof key, "container.%s.%s", g->mod, g->name);
    if (i18n_has(key)) { pw_bytes(&b, (const uint8_t *)"{\"translate\":", 13); sv_json_escape(&b, key); }
    else { pw_bytes(&b, (const uint8_t *)"{\"text\":", 8); sv_json_escape(&b, g->title); }
    pw_u8(&b, '}');
    pw_u8(&b, 0);
    snprintf(json, sizeof json, "%s", (const char *)b.data);
    buf_free(&b);
    WinRef *r = xcalloc(1, sizeof *r);
    r->inv = inv;
    snprintf(r->screen, sizeof r->screen, "%s:%s", g->mod, g->name);
    r->w = w; r->x = x; r->y = y; r->z = z; r->has_pos = has_pos;
    SvModContainer mc = {r, win_valid, win_limit, win_changed, win_alive, win_closed};
    int pos[3] = {x, y, z};
    inv->refs++;
    int id = sv_window_open_mod(sp, inv->items, inv->size, type, json, has_pos ? pos : NULL, &mc);
    if (!id) { inv->refs--; free(r); }
    return id;
}

/* the running code is the server's: its event's world is a server world, or it runs on the server's thread */
static int on_server_side(void) {
    if (g_cur_world) return !g_cur_world->is_remote;
    return g_server.thread && net_thread_is_current(g_server.thread);
}

/* sc.gui.open(name [, player [, x, y, z]]): on the server (a callback whose world is the server's, or with a player
 * named) the screen opens as a server window for that player - over the tile's inventory at x, y, z, or the screen's
 * own storage - which is FML's openGui for an EntityPlayerMP; on the client, without a player, the local screen as
 * before (openGui on the client side shows the GUI there and nowhere else) */
static int l_gui_open(lua_State *ls) {
    if (lua_gettop(ls) >= 2 && lua_isstring(ls, 2) && (on_server_side() || lua_gettop(ls) >= 5)) {
        ServerPlayer *sp = NULL;
        const char *name = luaL_checkstring(ls, 1), *c = strchr(name, ':');
        char mod[64], nm[96];
        arg_player(ls, 2, &sp);
        if (c) { snprintf(mod, sizeof mod, "%.*s", (int)(c - name), name); snprintf(nm, sizeof nm, "%s", c + 1); }
        else { snprintf(mod, sizeof mod, "%s", cur_mod(ls)); snprintf(nm, sizeof nm, "%s", name); }
        int has_pos = lua_isnumber(ls, 3) && lua_isnumber(ls, 4) && lua_isnumber(ls, 5);
        lua_pushinteger(ls, screen_open_for(ls, sp, mod, nm, has_pos, has_pos ? (int)lua_tonumber(ls, 3) : 0,
                                            has_pos ? (int)lua_tonumber(ls, 4) : 0, has_pos ? (int)lua_tonumber(ls, 5) : 0));
        return 1;
    }
    orig_get("gui_open");
    lua_insert(ls, 1);
    lua_call(ls, lua_gettop(ls) - 1, LUA_MULTRET);
    return lua_gettop(ls);
}

/* sc.gui.register: the original, and the definition kept for the server's windows (on_click) */
static int l_gui_register(lua_State *ls) {
    luaL_checktype(ls, 1, LUA_TTABLE);
    orig_get("gui_register");
    lua_pushvalue(ls, 1);
    lua_call(ls, 1, 1);                   /* "mod:name" */
    reg_get(&K_SCREENS);
    lua_createtable(ls, 0, 2);
    lua_getfield(ls, 1, "on_click"); lua_setfield(ls, -2, "on_click");
    lua_pushstring(ls, cur_mod(ls)); lua_setfield(ls, -2, "mod");
    lua_setfield(ls, -2, lua_tostring(ls, -3));
    lua_pop(ls, 1);
    return 1;
}

/* the screens' own storage: <world>/data/slopcraft_screens.dat, {"mod:name": {Items}} */
static void screens_path(const World *w, char *out, size_t cap) {
    out[0] = 0;
    if (w && w->dir[0]) snprintf(out, cap, "%s/data/slopcraft_screens.dat", w->dir);
}

static void screens_save(const World *w) {
    char path[1200], dir[1200];
    screens_path(w, path, sizeof path);
    if (!path[0] || !g_screen_invs) return;
    Nbt *root = nbt_new(TAG_COMPOUND, "");
    for (LuaInv *i = g_screen_invs; i; i = i->next) {
        Nbt *c = nbt_new(TAG_COMPOUND, i->screen);
        tile_items_save(NULL, c, i->items, i->size);
        nbt_add(root, c);
    }
    snprintf(dir, sizeof dir, "%s", path);
    if (strrchr(dir, '/')) *strrchr(dir, '/') = 0;
    dir_create_all(dir);
    nbt_save_gzip(path, root);
    nbt_free(root);
}

static void screens_load(const World *w) {
    char path[1200];
    Nbt *root;
    screens_path(w, path, sizeof path);
    if (!path[0] || !(root = nbt_load_gzip(path))) return;
    for (int k = 0; k < root->count; k++) {
        const Nbt *c = root->children[k];
        const char *colon = c && c->name ? strchr(c->name, ':') : NULL;
        if (!colon || c->type != TAG_COMPOUND) continue;
        char mod[64];
        snprintf(mod, sizeof mod, "%.*s", (int)(colon - c->name), c->name);
        const ModGuiDef *g = mods_gui_find(mod, colon + 1);
        if (!g) continue;
        LuaInv *inv = screen_inv(g);
        for (int i = 0; i < inv->size; i++) stack_free(&inv->items[i]);
        tile_items_load(c, inv->items, inv->size);
    }
    nbt_free(root);
}

static void screens_clear(void) {
    while (g_screen_invs) {
        LuaInv *n = g_screen_invs->next;
        inv_free(g_screen_invs);
        g_screen_invs = n;
    }
}

static void screens_listener(void *ctx, ModEvent *ev) {
    (void)ctx;
    if (!L || !ev->w || ev->w->is_remote || ev->w->dimension != 0) return;
    if (ev->type == MOD_EV_WORLD_LOAD) { screens_clear(); screens_load(ev->w); }
    else if (ev->type == MOD_EV_WORLD_SAVE) screens_save(ev->w);
    else if (ev->type == MOD_EV_WORLD_UNLOAD) { screens_save(ev->w); screens_clear(); }
}

/* ================================================================== item stack capabilities
 * A stack is addressed by where it is - a reference table, {_ref = "player", player, slot, remote}, {_ref = "tile",
 * x, y, z, dimension, slot}, {_ref = "entity", id, dimension, remote, slot (-1: a dropped item's own stack)} - and
 * the data a call reads is a table the call may change: when the outermost call into Lua returns, each table read is
 * written back into its stack's "ForgeCaps", if the same stack (its identity, ItemStack.uid) is still there. A
 * capability whose data equals its default is not written, so two stacks that only ever had the default stack
 * together as Forge's do (CapabilityDispatcher.areCompatible). */

#define MAX_SYNCED_CAPS 64
static char g_synced[MAX_SYNCED_CAPS][96];   /* the capabilities that go to clients (getNBTShareTag): set while
                                              * the mods load, read by any thread after */
static int g_synced_count;

static ItemStack *player_slot(Player *p, int slot) {
    if (!p) return NULL;
    if (slot >= 0 && slot < 36) return &p->main[slot];
    if (slot >= 36 && slot < 40) return &p->armor[slot - 36];
    if (slot == 40) return &p->offhand;
    return NULL;
}

static Player *ref_player(const char *name, int remote) {
    if (!name) return NULL;
    if (remote) return g_game.player && !strcmp(entity_player_name(&g_game.player->e), name) ? g_game.player : NULL;
    ServerPlayer *sp = server_is_running() ? sv_player_by_name(name) : NULL;
    return sp ? sp->p : NULL;
}

/* the stack a reference (the table at idx) names, NULL when there is none */
static ItemStack *ref_resolve(lua_State *ls, int idx) {
    idx = idx < 0 ? lua_gettop(ls) + idx + 1 : idx;
    if (!lua_istable(ls, idx)) return NULL;
    const char *kind = tstr(ls, idx, "_ref", "");
    int remote = tbool(ls, idx, "remote", 0), slot = (int)tnum(ls, idx, "slot", 0);
    if (!strcmp(kind, "player")) {
        lua_getfield(ls, idx, "player");
        Player *p = ref_player(lua_tostring(ls, -1), remote);
        lua_pop(ls, 1);
        return player_slot(p, slot);
    }
    if (!strcmp(kind, "tile")) {
        World *w = server_is_running() ? sv_world((int)tnum(ls, idx, "dimension", 0)) : NULL;
        LuaInv *inv = inv_find(w, (int)tnum(ls, idx, "x", 0), (int)tnum(ls, idx, "y", 0), (int)tnum(ls, idx, "z", 0));
        return inv && slot >= 0 && slot < inv->size ? &inv->items[slot] : NULL;
    }
    if (!strcmp(kind, "entity")) {
        int dim = (int)tnum(ls, idx, "dimension", 0);
        World *w = remote ? (g_game.world && g_game.world->dimension == dim ? g_game.world : NULL)
                          : (server_is_running() ? sv_world(dim) : NULL);
        Entity *e = w ? world_entity_by_id(w, (int)tnum(ls, idx, "id", -1)) : NULL;
        if (!e) return NULL;
        if (slot < 0) return &e->item;
        return (ItemStack *)entity_equipment(e, slot);
    }
    return NULL;
}

static void push_ref_player(const char *name, int slot, int remote) {
    lua_createtable(L, 0, 4);
    lua_pushliteral(L, "player"); lua_setfield(L, -2, "_ref");
    lua_pushstring(L, name); lua_setfield(L, -2, "player");
    lua_pushinteger(L, slot); lua_setfield(L, -2, "slot");
    lua_pushboolean(L, remote); lua_setfield(L, -2, "remote");
}

/* a callback's e.stack: the stack in the hand the player used (mod_lua.c, an item's on_use / on_use_block) */
void modlua_ent_push_held(Entity *player, World *w, int hand) {
    Player *p = player ? player->player : NULL;
    if (!p) { lua_pushnil(L); return; }
    push_ref_player(entity_player_name(player), hand ? 40 : p->current_item, w ? w->is_remote : 0);
}

/* sc.items.stack(player, slot) / sc.items.held(player [, "off_hand"]): references; the side is the running code's */
static int l_items_stack(lua_State *ls) {
    const char *name = luaL_checkstring(ls, 1);
    int slot = (int)luaL_checknumber(ls, 2);
    if (slot < 0 || slot > 40) return luaL_error(ls, "a player's slot is 0..40");
    push_ref_player(name, slot, g_cur_world ? g_cur_world->is_remote : 0);
    if (ls != L) lua_xmove(L, ls, 1);
    return 1;
}

static int l_items_held(lua_State *ls) {
    ServerPlayer *sp = NULL;
    int remote = g_cur_world ? g_cur_world->is_remote : 0;
    const char *name = luaL_checkstring(ls, 1);
    Player *p = remote ? ref_player(name, 1) : arg_player(ls, 1, &sp);
    if (!p) return luaL_error(ls, "no player called \"%s\"", name);
    int off = lua_isstring(ls, 2) && !strcmp(lua_tostring(ls, 2), "off_hand");
    push_ref_player(name, off ? 40 : p->current_item, remote);
    if (ls != L) lua_xmove(L, ls, 1);
    return 1;
}

/* tile:stack(slot): a reference to the stack in the tile's slot */
static int l_tile_stack(lua_State *ls) {
    int x, y, z;
    LuaInv *inv = tile_inv(ls, 1);
    int slot = check_slot(ls, inv, 2);
    modlua_tile_pos(ls, 1, &x, &y, &z);
    lua_createtable(ls, 0, 6);
    lua_pushliteral(ls, "tile"); lua_setfield(ls, -2, "_ref");
    lua_pushinteger(ls, x); lua_setfield(ls, -2, "x");
    lua_pushinteger(ls, y); lua_setfield(ls, -2, "y");
    lua_pushinteger(ls, z); lua_setfield(ls, -2, "z");
    lua_pushinteger(ls, inv->w->dimension); lua_setfield(ls, -2, "dimension");
    lua_pushinteger(ls, slot); lua_setfield(ls, -2, "slot");
    return 1;
}

/* sc.items.read(ref) -> {item, count, damage, caps} or nil */
static int l_items_read(lua_State *ls) {
    ItemStack *s = ref_resolve(ls, 1);
    push_stack_t(ls, s);
    return 1;
}

/* the stack-capability definition of name pushed (K_STACK_CAPS), 0 and nothing pushed when it has none */
static int stack_cap_def(lua_State *ls, const char *name) {
    reg_get(&K_STACK_CAPS);
    lua_getfield(ls, -1, name);
    lua_remove(ls, -2);
    if (lua_istable(ls, -1)) return 1;
    lua_pop(ls, 1);
    return 0;
}

/* [luaevents] the mod that registered the capability whose definition is at def (a string kept in the registry's
 * table, so the pointer outlives the pop) */
static const char *cap_mod(lua_State *ls, int def) {
    const char *m;
    lua_getfield(ls, def, "mod");
    m = lua_tostring(ls, -1);
    lua_pop(ls, 1);
    return m ? m : "";
}

/* AttachCapabilitiesEvent<ItemStack>: does the capability (its definition at def) attach to this stack */
static int cap_attaches(lua_State *ls, int def, const ItemStack *s) {
    int r = 0;
    if (stack_empty(s)) return 0;
    def = def < 0 ? lua_gettop(ls) + def + 1 : def;
    lua_getfield(ls, def, "items");
    if (lua_istable(ls, -1)) {
        const Item *it = item_by_id(s->id);
        if (it) {
            char full[160];
            snprintf(full, sizeof full, strchr(it->name, ':') ? "%s" : "minecraft:%s", it->name);
            lua_getfield(ls, -1, full);
            r = lua_toboolean(ls, -1);
            lua_pop(ls, 1);
        }
    }
    lua_pop(ls, 1);
    if (r) return 1;
    lua_getfield(ls, def, "attach");
    if (lua_isfunction(ls, -1)) {
        /* [luaevents] the capability's mod's code, behind its error boundary (it was a bare pcall: an error was
         * neither said nor held against the mod, and the running mod was whoever asked) */
        push_stack_t(ls, s);
        if (modlua_call_as(cap_mod(ls, def), 1, 1)) { r = lua_toboolean(ls, -1); lua_pop(ls, 1); }
        return r;
    }
    lua_pop(ls, 1);
    return 0;
}

/* the capability's default for a stack (its definition at def): a copy of the table, or what the function returns */
static void push_cap_default(lua_State *ls, int def, const ItemStack *s) {
    def = def < 0 ? lua_gettop(ls) + def + 1 : def;
    lua_getfield(ls, def, "default");
    if (lua_isfunction(ls, -1)) {
        push_stack_t(ls, s);
        if (!modlua_call_as(cap_mod(ls, def), 1, 1)) lua_newtable(ls);   /* [luaevents] as attach's */
    } else if (lua_istable(ls, -1)) {
        Nbt *n = modlua_to_nbt(ls, -1, "");   /* a copy, through its saved form */
        lua_pop(ls, 1);
        modlua_push_nbt(ls, n);
        nbt_free(n);
        if (!lua_istable(ls, -1)) { lua_pop(ls, 1); lua_newtable(ls); }
    } else { lua_pop(ls, 1); lua_newtable(ls); }
    if (!lua_istable(ls, -1)) { lua_pop(ls, 1); lua_newtable(ls); }
}

/* [luaevents] a reference as it is now, copied field by field into a table of the runtime's own: what is written
 * back when the call returns is the stack it named when it was read, whatever the mod does to its table after
 * (ref.slot = {} made the write-back raise outside any protected call) */
static void push_ref_copy(lua_State *ls, int idx) {
    static const char *const FIELDS[] = {"_ref", "player", "slot", "remote", "dimension", "x", "y", "z", "id", NULL};
    idx = idx < 0 ? lua_gettop(ls) + idx + 1 : idx;
    lua_createtable(ls, 0, 9);
    for (int i = 0; FIELDS[i]; i++) {
        lua_pushstring(ls, FIELDS[i]);
        lua_rawget(ls, idx);
        int t = lua_type(ls, -1);
        if (t == LUA_TSTRING || t == LUA_TNUMBER || t == LUA_TBOOLEAN) lua_setfield(ls, -2, FIELDS[i]);
        else lua_pop(ls, 1);
    }
}

/* sc.capabilities.get(name, "stack", ref): the capability's data on the stack (nil when it does not attach there) */
static int stack_cap_get(lua_State *ls) {
    const char *name = luaL_checkstring(ls, 1);
    if (!stack_cap_def(ls, name)) return luaL_error(ls, "capability \"%s\" does not attach to item stacks (items / attach)", name);
    int def = lua_gettop(ls);
    ItemStack *s = ref_resolve(ls, 3);
    if (!s || !cap_attaches(ls, def, s)) { lua_pushnil(ls); return 1; }
    /* the table this call already has for the stack, if it read it before */
    reg_get(&K_PENDING);
    int pend = lua_gettop(ls);
    for (int i = 1; i <= (int)lua_objlen(ls, pend); i++) {
        lua_rawgeti(ls, pend, i);
        unsigned uid = (unsigned)tnum(ls, -1, "uid", -1);
        const char *n = tstr(ls, lua_gettop(ls), "name", "");
        if (uid == s->uid && !strcmp(n, name)) { lua_getfield(ls, -1, "data"); return 1; }
        lua_pop(ls, 1);
    }
    const Nbt *caps = s->tag ? nbt_get(s->tag, "ForgeCaps") : NULL;
    const Nbt *mine = caps ? nbt_get(caps, name) : NULL;
    if (mine && mine->type == TAG_COMPOUND) modlua_push_nbt(ls, mine);
    else push_cap_default(ls, def, s);
    int data = lua_gettop(ls);
    lua_createtable(ls, 0, 5);
    push_ref_copy(ls, 3); lua_setfield(ls, -2, "ref");   /* [luaevents] a copy: the mod's own table may change */
    lua_pushnumber(ls, (double)s->uid); lua_setfield(ls, -2, "uid");
    lua_pushstring(ls, name); lua_setfield(ls, -2, "name");
    lua_pushstring(ls, cur_mod(ls)); lua_setfield(ls, -2, "mod");
    lua_pushvalue(ls, data); lua_setfield(ls, -2, "data");
    lua_rawseti(ls, pend, (int)lua_objlen(ls, pend) + 1);
    lua_pushvalue(ls, data);
    return 1;
}

/* the tables read in this call, into their stacks. mod_lua.c runs this under a protected call; when it raises, the
 * mod whose table it was writing is g_flush_mod (modlua_ent_flush_failed) */
static char g_flush_mod[64];

const char *modlua_ent_flush_failed(void) {
    lua_newtable(L);                 /* what was left is dropped: written again it would raise again */
    reg_set(&K_PENDING);
    return g_flush_mod[0] ? g_flush_mod : NULL;
}

void modlua_ent_flush(void) {
    if (!L) return;
    int top = lua_gettop(L);
    g_flush_mod[0] = 0;
    reg_get(&K_PENDING);
    int pend = lua_gettop(L), n = (int)lua_objlen(L, pend);
    for (int i = 1; i <= n; i++) {
        lua_rawgeti(L, pend, i);
        int e = lua_gettop(L);
        snprintf(g_flush_mod, sizeof g_flush_mod, "%s", tstr(L, e, "mod", ""));
        const char *name = tstr(L, e, "name", "");
        unsigned uid = (unsigned)tnum(L, e, "uid", -1);
        lua_getfield(L, e, "ref");
        ItemStack *s = ref_resolve(L, -1);
        lua_pop(L, 1);
        if (s && !stack_empty(s) && s->uid == uid && stack_cap_def(L, name)) {
            int def = lua_gettop(L);
            lua_getfield(L, e, "data");
            Nbt *now = modlua_to_nbt(L, -1, name);
            lua_pop(L, 1);
            push_cap_default(L, def, s);
            Nbt *dflt = modlua_to_nbt(L, -1, name);
            lua_pop(L, 1);
            int is_default = now && dflt && nbt_content_hash(now) == nbt_content_hash(dflt);
            nbt_free(dflt);
            Nbt *caps = s->tag ? (Nbt *)nbt_get(s->tag, "ForgeCaps") : NULL;
            if (caps) nbt_remove(caps, name);
            if (now && !is_default) {
                if (!s->tag) s->tag = nbt_new(TAG_COMPOUND, "tag");
                if (!caps) caps = nbt_add(s->tag, nbt_new(TAG_COMPOUND, "ForgeCaps"));
                nbt_add(caps, now);
                now = NULL;
            }
            nbt_free(now);
            if (caps && caps->count == 0) nbt_remove(s->tag, "ForgeCaps");
            if (s->tag && s->tag->count == 0) { nbt_free(s->tag); s->tag = NULL; }
            lua_pop(L, 1);
        }
        lua_settop(L, pend);
    }
    lua_newtable(L);
    reg_set(&K_PENDING);
    lua_settop(L, top);
}

/* getNBTShareTag: the tag without the capabilities nobody syncs (net_protocol.c pw_slot, any thread) */
static Nbt *share_tag(const ItemStack *s) {
    Nbt *t = nbt_clone(s->tag);
    Nbt *caps = (Nbt *)nbt_get(t, "ForgeCaps");
    for (int i = 0; caps && i < caps->count;) {
        int keep = 0;
        for (int k = 0; k < g_synced_count && !keep; k++) keep = caps->children[i]->name && !strcmp(caps->children[i]->name, g_synced[k]);
        if (keep) { i++; continue; }
        nbt_free(caps->children[i]);
        memmove(&caps->children[i], &caps->children[i + 1], sizeof caps->children[0] * (size_t)(caps->count - i - 1));
        caps->count--;
    }
    if (caps && caps->count == 0) nbt_remove(t, "ForgeCaps");
    if (t->count == 0) { nbt_free(t); return NULL; }
    return t;
}

/* sc.capabilities.register{..., items = {...} | attach = fn, sync}: also an item stack capability */
static int l_cap_register(lua_State *ls) {
    luaL_checktype(ls, 1, LUA_TTABLE);
    lua_getfield(ls, 1, "items");
    int items = lua_istable(ls, -1);
    lua_pop(ls, 1);
    lua_getfield(ls, 1, "attach");
    int attach = lua_isfunction(ls, -1);
    lua_pop(ls, 1);
    orig_get("cap_register");
    lua_pushvalue(ls, 1);
    lua_call(ls, 1, 1);                            /* the full name */
    if (items || attach) {
        const char *name = lua_tostring(ls, -1);
        lua_createtable(ls, 0, 5);
        lua_newtable(ls);
        lua_getfield(ls, 1, "items");
        for (int i = 1; lua_istable(ls, -1) && i <= (int)lua_objlen(ls, -1); i++) {
            lua_rawgeti(ls, -1, i);
            const char *it = lua_tostring(ls, -1);
            char full[160];
            if (it) {
                snprintf(full, sizeof full, strchr(it, ':') ? "%s" : "%s:%s", strchr(it, ':') ? it : cur_mod(ls), it);
                lua_pushboolean(ls, 1);
                lua_setfield(ls, -4, full);
            }
            lua_pop(ls, 1);
        }
        lua_pop(ls, 1);
        lua_setfield(ls, -2, "items");
        lua_getfield(ls, 1, "attach"); lua_setfield(ls, -2, "attach");
        lua_getfield(ls, 1, "default"); lua_setfield(ls, -2, "default");
        lua_pushstring(ls, cur_mod(ls)); lua_setfield(ls, -2, "mod");
        reg_get(&K_STACK_CAPS);
        lua_insert(ls, -2);
        lua_setfield(ls, -2, name);
        lua_pop(ls, 1);
        if (tbool(ls, 1, "sync", 0) && g_synced_count < MAX_SYNCED_CAPS)
            snprintf(g_synced[g_synced_count++], sizeof g_synced[0], "%s", name);
    }
    return 1;
}

static int is_stack_kind(lua_State *ls) { return lua_isstring(ls, 2) && !strcmp(lua_tostring(ls, 2), "stack"); }

static int l_cap_get(lua_State *ls) {
    if (is_stack_kind(ls)) return stack_cap_get(ls);
    orig_get("cap_get");
    lua_insert(ls, 1);
    lua_call(ls, lua_gettop(ls) - 1, 1);
    return 1;
}

static int l_cap_has(lua_State *ls) {
    if (is_stack_kind(ls)) {
        const char *name = luaL_checkstring(ls, 1);
        ItemStack *s = ref_resolve(ls, 3);
        int r = s && stack_cap_def(ls, name) && cap_attaches(ls, -1, s);
        lua_pushboolean(ls, r);
        return 1;
    }
    orig_get("cap_has");
    lua_insert(ls, 1);
    lua_call(ls, lua_gettop(ls) - 1, 1);
    return 1;
}

static int l_cap_remove(lua_State *ls) {
    if (is_stack_kind(ls)) {
        const char *name = luaL_checkstring(ls, 1);
        ItemStack *s = ref_resolve(ls, 3);
        Nbt *caps = s && s->tag ? (Nbt *)nbt_get(s->tag, "ForgeCaps") : NULL;
        if (caps) {
            nbt_remove(caps, name);
            if (caps->count == 0) nbt_remove(s->tag, "ForgeCaps");
            if (s->tag->count == 0) { nbt_free(s->tag); s->tag = NULL; }
        }
        return 0;
    }
    orig_get("cap_remove");
    lua_insert(ls, 1);
    lua_call(ls, lua_gettop(ls) - 1, 0);
    return 0;
}

/* ================================================================== the API, put into sc.* */

static void wrap(const char *table, const char *field, const char *orig_key, lua_CFunction fn) {
    lua_getglobal(L, "sc");
    lua_getfield(L, -1, table);
    if (!lua_istable(L, -1)) { lua_pop(L, 1); lua_newtable(L); lua_pushvalue(L, -1); lua_setfield(L, -3, table); }
    if (orig_key) {
        reg_get(&K_ORIG);
        lua_getfield(L, -2, field);
        lua_setfield(L, -2, orig_key);
        lua_pop(L, 1);
    }
    lua_pushcfunction(L, fn);
    lua_setfield(L, -2, field);
    lua_pop(L, 2);
}

void modlua_ent_open(ModBlockHooks *bh) {
    static const luaL_Reg TILE_M[] = {
        {"size", l_tile_size}, {"get_item", l_tile_get_item}, {"set_item", l_tile_set_item}, {"items", l_tile_items},
        {"insert", l_tile_insert}, {"extract", l_tile_extract}, {"comparator", l_tile_comparator}, {"open", l_tile_open},
        {"stack", l_tile_stack}, {NULL, NULL}};
    bh->actual = lb_actual;
    bh->comparator = lb_comparator;
    lua_newtable(L); reg_set(&K_SCREENS);
    lua_newtable(L); reg_set(&K_STACK_CAPS);
    lua_newtable(L); reg_set(&K_PENDING);
    lua_newtable(L); reg_set(&K_ORIG);
    /* the tiles' methods, beside mod_lua_ext.c's mark_dirty and sync */
    modlua_push_tile_mt();
    lua_getfield(L, -1, "__index");
    for (const luaL_Reg *r = TILE_M; r->name; r++) { lua_pushcfunction(L, r->func); lua_setfield(L, -2, r->name); }
    lua_pop(L, 2);
    wrap("gui", "open", "gui_open", l_gui_open);
    wrap("gui", "register", "gui_register", l_gui_register);
    wrap("capabilities", "register", "cap_register", l_cap_register);
    wrap("capabilities", "get", "cap_get", l_cap_get);
    wrap("capabilities", "has", "cap_has", l_cap_has);
    wrap("capabilities", "remove", "cap_remove", l_cap_remove);
    wrap("items", "stack", NULL, l_items_stack);
    wrap("items", "held", NULL, l_items_held);
    wrap("items", "read", NULL, l_items_read);
    g_stack_share_tag_hook = share_tag;
    g_synced_count = 0;
    mods_listen(MOD_EV_WORLD_LOAD, MOD_PRIO_HIGHEST, 1, screens_listener, NULL);
    mods_listen(MOD_EV_WORLD_SAVE, MOD_PRIO_LOWEST, 1, screens_listener, NULL);
    mods_listen(MOD_EV_WORLD_UNLOAD, MOD_PRIO_LOWEST, 1, screens_listener, NULL);
    modlua_mob_open();
}

void modlua_ent_lifecycle(const char *phase) {
    modlua_mob_lifecycle(phase);
}

void modlua_ent_close(void) {
    for (int b = 0; b < INV_BUCKETS; b++)
        while (g_inv[b]) { LuaInv *n = g_inv[b]->next; g_inv[b]->dead = 1; g_inv[b]->refs = 0; inv_free(g_inv[b]); g_inv[b] = n; }
    screens_clear();
    g_stack_share_tag_hook = NULL;
    g_synced_count = 0;
    modlua_mob_close();
}

#endif /* SC_HAVE_LUA */
