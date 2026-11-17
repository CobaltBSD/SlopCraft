/* mod_lua_ext.c - the second half of the sc.* API (mod_lua.c is the first): what a Forge mod has beyond registries
 * and events, in the shape a Lua mod uses, on the same engine layers the Forge front end uses (src/mods_*.c).
 *
 *   block states     sc.blocks.register{properties = {...}, default = {...}, textures = {...}}: up to 16 states,
 *                    each a metadata value; sc.world.get_state / set_state / get_property / set_property
 *   block behaviour  on_place, on_placed, on_activate, on_click, on_neighbor_changed, on_tick, on_random_tick,
 *                    on_display_tick, on_entity_collide, on_entity_walk, on_added, on_removed, power,
 *                    strong_power (Block's overridable methods; mods.h ModBlockHooks); sc.blocks.schedule
 *   tile entities    sc.tiles.register{id, blocks, on_load, on_remove, tick, client_tick, on_sync, render}: a per
 *                    position table whose .data is saved with the chunk and sent to clients (mods_tiles.c)
 *   capabilities     sc.capabilities.register / get / has / remove: data attached to players, entities, worlds and
 *                    tile positions, kept with the world
 *   key bindings     sc.keys.register{name, category, key}: in the controls screen, saved with the options
 *   drawing          sc.render.on("world" | "hud", fn(draw)) and a tile type's render(tile, draw): recorded draw
 *                    lists the engine replays (mods_draw.c) - Forge's RenderWorldLastEvent, RenderGameOverlayEvent
 *                    and TileEntitySpecialRenderer
 *   models           sc.models.sprite, sc.models.cube, sc.models.block: sprites and baked quads (mods_models.c) -
 *                    Forge's TextureStitchEvent and ModelBakeEvent, a block's model built in code
 *   named channels   sc.net.channel(name): a plugin channel of the mod's own (mods_net.c), Forge's
 *                    NetworkRegistry.newChannel / SimpleNetworkWrapper, with every target FML's has
 *   chunk generators sc.worldgen.generator(name, {generate, populate}) and a dimension with generator = "custom"
 *   coremods         mod.json "coremod": a file run before every mod's entry point, whose sc.core.transform
 *                    rewrites the other mods' Lua source as it loads - FML's IClassTransformer, for Lua
 *
 * Everything the engine calls in here takes the bus lock (mods_lock) first: the integrated server's thread and
 * the client's both reach the one Lua state. */
#include "mods.h"
#include "util.h"

#ifdef SC_HAVE_LUA

#include "block.h"
#include "entity.h"
#include "game.h"
#include "item.h"
#include "model.h"
#include "net.h"
#include "options.h"
#include "player.h"
#include "render_world.h"
#include "server.h"
#include "world.h"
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

static const char K_BLOCKS = 0;      /* "mod:name" -> the block's definition table */
static const char K_TILES = 0;       /* tile id -> {def = table, mod = "id"} */
static const char K_TILE_OBJS = 0;   /* "<world>:x:y:z" -> the tile table */
static const char K_TILE_MT = 0;     /* the tiles' metatable */
static const char K_CHANNELS = 0;    /* channel -> array of {fn, mod} */
static const char K_CHANNEL_MT = 0;
static const char K_KEY_MT = 0;
static const char K_RENDER = 0;      /* "world" / "hud" -> array of {fn, mod} */
static const char K_DRAW_MT = 0;
static const char K_GENS = 0;        /* generator name -> {generate, populate, mod} */
static const char K_CHUNK_MT = 0;
static const char K_CAP_DEFS = 0;    /* capability -> {default, persist, mod} */
static const char K_CAP_DATA = 0;    /* capability -> {key -> table} */
static const char K_MODELS = 0;      /* block name -> {fn, mod, dynamic, ao} */
static const char K_SPRITES = 0;     /* array of sprite names to stitch */
static const char K_CORE_SRC = 0;    /* array of {fn, mod}: source transformers */

static const char *const FACES[6] = {"down", "up", "north", "south", "west", "east"};

static int face_index(const char *s) {
    for (int i = 0; i < 6; i++) if (s && !strcmp(FACES[i], s)) return i;
    return -1;
}

/* fn and nargs arguments on the stack: runs as mod, in world w; nres results left on success, nothing on failure */
static int run_as(const char *mod, World *w, int nargs, int nres) {
    char saved_mod[64];
    World *saved_w = g_cur_world;
    int ok;
    if (mod_is_broken(mod)) { lua_pop(L, nargs + 1); return 0; }
    snprintf(saved_mod, sizeof saved_mod, "%s", g_cur_mod);
    snprintf(g_cur_mod, sizeof g_cur_mod, "%s", mod);
    g_cur_world = w;
    ok = protected_call(nargs, nres, mod);
    snprintf(g_cur_mod, sizeof g_cur_mod, "%s", saved_mod);
    g_cur_world = saved_w;
    return ok;
}

/* "name" in the running mod's namespace unless it has one */
static void full_name(lua_State *ls, const char *name, char *out, size_t cap) {
    if (strchr(name, ':')) snprintf(out, cap, "%s", name);
    else snprintf(out, cap, "%s:%s", cur_mod(ls), name);
}

/* a value as a property value's name: strings as they are, booleans and whole numbers spelled out */
static const char *value_name(lua_State *ls, int idx, char *buf, size_t cap) {
    if (lua_type(ls, idx) == LUA_TBOOLEAN) return lua_toboolean(ls, idx) ? "true" : "false";
    if (lua_type(ls, idx) == LUA_TNUMBER) { snprintf(buf, cap, "%d", (int)lua_tonumber(ls, idx)); return buf; }
    if (lua_type(ls, idx) == LUA_TSTRING) return lua_tostring(ls, idx);
    return NULL;
}

/* ================================================================== NBT <-> Lua tables
 * A table is a compound: string keys as they are, integer keys as "#n". Whole numbers are ints, the rest doubles,
 * booleans bytes (so a byte reads back as a boolean), strings strings. */

static Nbt *to_nbt(lua_State *ls, int idx, const char *name, int depth) {
    Nbt *t = NULL;
    idx = idx < 0 ? lua_gettop(ls) + idx + 1 : idx;
    switch (lua_type(ls, idx)) {
    case LUA_TBOOLEAN: t = nbt_new(TAG_BYTE, name); t->v.i = lua_toboolean(ls, idx); break;
    case LUA_TNUMBER: {
        double d = lua_tonumber(ls, idx);
        if (d == floor(d) && d >= -2147483648.0 && d <= 2147483647.0) { t = nbt_new(TAG_INT, name); t->v.i = (int64_t)d; }
        else { t = nbt_new(TAG_DOUBLE, name); t->v.d = d; }
        break;
    }
    case LUA_TSTRING: t = nbt_new(TAG_STRING, name); t->str = xstrdup(lua_tostring(ls, idx)); break;
    case LUA_TTABLE:
        if (depth > 32) return NULL;
        t = nbt_new(TAG_COMPOUND, name);
        lua_pushnil(ls);
        while (lua_next(ls, idx)) {
            char key[64];
            const char *k = NULL;
            if (lua_type(ls, -2) == LUA_TSTRING) k = lua_tostring(ls, -2);
            else if (lua_type(ls, -2) == LUA_TNUMBER) { snprintf(key, sizeof key, "#%d", (int)lua_tonumber(ls, -2)); k = key; }
            if (k) { Nbt *c = to_nbt(ls, -1, k, depth + 1); if (c) nbt_add(t, c); }
            lua_pop(ls, 1);
        }
        break;
    default: break;
    }
    return t;
}

static void push_nbt(lua_State *ls, const Nbt *t) {
    if (!t) { lua_pushnil(ls); return; }
    switch (t->type) {
    case TAG_BYTE: lua_pushboolean(ls, t->v.i != 0); break;
    case TAG_SHORT: case TAG_INT: case TAG_LONG: lua_pushnumber(ls, (lua_Number)t->v.i); break;
    case TAG_FLOAT: case TAG_DOUBLE: lua_pushnumber(ls, t->v.d); break;
    case TAG_STRING: lua_pushstring(ls, t->str ? t->str : ""); break;
    case TAG_COMPOUND:
        lua_createtable(ls, 0, t->count);
        for (int i = 0; i < t->count; i++) {
            const Nbt *c = t->children[i];
            if (!c || !c->name) continue;
            if (c->name[0] == '#') lua_pushnumber(ls, atoi(c->name + 1));
            else lua_pushstring(ls, c->name);
            push_nbt(ls, c);
            lua_rawset(ls, -3);
        }
        break;
    case TAG_LIST:
        lua_createtable(ls, t->count, 0);
        for (int i = 0; i < t->count; i++) { push_nbt(ls, t->children[i]); lua_rawseti(ls, -2, i + 1); }
        break;
    case TAG_INT_ARRAY:
        lua_createtable(ls, t->count, 0);
        for (int i = 0; i < t->count; i++) { lua_pushnumber(ls, t->ints[i]); lua_rawseti(ls, -2, i + 1); }
        break;
    case TAG_BYTE_ARRAY:
        lua_createtable(ls, t->count, 0);
        for (int i = 0; i < t->count; i++) { lua_pushnumber(ls, (int8_t)t->bytes[i]); lua_rawseti(ls, -2, i + 1); }
        break;
    default: lua_pushnil(ls); break;
    }
}

/* ================================================================== block states */

static void push_props(lua_State *ls, BState s) {
    const Block *b = bs_block(s);
    lua_createtable(ls, 0, b->prop_count);
    for (int k = 0; k < b->prop_count; k++) {
        lua_pushstring(ls, bs_value_name(s, b->props[k]));
        lua_setfield(ls, -2, b->props[k]->name);
    }
}

/* base with the properties of the table (or "k=v,..." string) at idx; *bad names what b does not have */
static BState with_props(lua_State *ls, BState base, int idx, const char **bad) {
    const Block *b = bs_block(base);
    BState s = base;
    idx = idx < 0 ? lua_gettop(ls) + idx + 1 : idx;
    *bad = NULL;
    if (lua_type(ls, idx) != LUA_TTABLE) return s;
    lua_pushnil(ls);
    while (lua_next(ls, idx)) {
        char buf[32];
        const char *name = lua_type(ls, -2) == LUA_TSTRING ? lua_tostring(ls, -2) : NULL, *v = value_name(ls, -1, buf, sizeof buf);
        int found = 0;
        for (int k = 0; name && v && k < b->prop_count && !found; k++) {
            if (strcmp(b->props[k]->name, name)) continue;
            for (int j = 0; j < b->props[k]->count; j++)
                if (!strcmp(b->props[k]->values[j], v)) { s = bs_with(s, b->props[k], j); found = 1; break; }
        }
        if (!found && !*bad) *bad = name ? name : "?";
        lua_pop(ls, 1);
    }
    return s;
}

/* properties = {facing = "horizontal", lit = "bool", level = 4, color = {"red", "green"}} -> "facing=...;..." */
static const char *props_spec(lua_State *ls, int t, char *out, size_t cap) {
    static char err[160];
    size_t n = 0;
    out[0] = 0;
    lua_getfield(ls, t, "properties");
    if (lua_isnil(ls, -1)) { lua_pop(ls, 1); return NULL; }
    if (!lua_istable(ls, -1)) { lua_pop(ls, 1); return "properties must be a table"; }
    lua_pushnil(ls);
    while (lua_next(ls, -2)) {
        char vals[400] = "";
        const char *name = lua_type(ls, -2) == LUA_TSTRING ? lua_tostring(ls, -2) : NULL;
        if (!name) { lua_pop(ls, 2); return "a property's name must be a string"; }
        if (lua_type(ls, -1) == LUA_TSTRING) {
            const char *k = lua_tostring(ls, -1);
            const char *v = !strcmp(k, "bool") ? "false|true" : !strcmp(k, "facing") ? "down|up|north|south|west|east"
                          : !strcmp(k, "horizontal") ? "north|south|west|east" : !strcmp(k, "axis") ? "x|y|z" : NULL;
            if (!v) { snprintf(err, sizeof err, "property %s: \"%s\" is not bool, facing, horizontal or axis", name, k); lua_pop(ls, 3); return err; }
            snprintf(vals, sizeof vals, "%s", v);
        } else if (lua_type(ls, -1) == LUA_TNUMBER) {
            int c = (int)lua_tonumber(ls, -1);
            if (c < 2 || c > 16) { snprintf(err, sizeof err, "property %s: a count is 2..16", name); lua_pop(ls, 3); return err; }
            for (int i = 0; i < c; i++) {
                size_t l = strlen(vals);
                snprintf(vals + l, sizeof vals - l, "%s%d", i ? "|" : "", i);
            }
        } else if (lua_istable(ls, -1)) {
            int c = (int)lua_objlen(ls, -1);
            for (int i = 1; i <= c; i++) {
                char buf[32];
                const char *v;
                size_t l = strlen(vals);
                lua_rawgeti(ls, -1, i);
                v = value_name(ls, -1, buf, sizeof buf);
                if (v) snprintf(vals + l, sizeof vals - l, "%s%s", i > 1 ? "|" : "", v);
                lua_pop(ls, 1);
            }
        } else { snprintf(err, sizeof err, "property %s: a list of values, a count, or bool / facing / horizontal / axis", name); lua_pop(ls, 3); return err; }
        n += (size_t)snprintf(out + n, n < cap ? cap - n : 0, "%s%s=%s", n ? ";" : "", name, vals);
        lua_pop(ls, 1);
    }
    lua_pop(ls, 1);
    if (n >= cap) return "too many properties";
    return NULL;
}

/* default = {facing = "north"} / textures = {["lit=true"] = "lamp_on"}: "k=v,k=v" and "cond:tex;cond:tex" */
static void pairs_spec(lua_State *ls, int t, const char *field, const char *kv, const char *sep, char *out, size_t cap) {
    size_t n = 0;
    out[0] = 0;
    lua_getfield(ls, t, field);
    if (lua_istable(ls, -1)) {
        lua_pushnil(ls);
        while (lua_next(ls, -2)) {
            char buf[32];
            const char *k = lua_type(ls, -2) == LUA_TSTRING ? lua_tostring(ls, -2) : NULL, *v = value_name(ls, -1, buf, sizeof buf);
            if (k && v) n += (size_t)snprintf(out + n, n < cap ? cap - n : 0, "%s%s%s%s", n ? sep : "", k, kv, v);
            lua_pop(ls, 1);
        }
    }
    lua_pop(ls, 1);
    if (n >= cap) out[cap - 1] = 0;
}

static const struct { const char *field; uint32_t bit; } BLOCK_FNS[] = {
    {"on_place", MOD_BCB_PLACEMENT}, {"on_placed", MOD_BCB_PLACED_BY}, {"on_activate", MOD_BCB_ACTIVATED},
    {"on_click", MOD_BCB_CLICKED}, {"on_neighbor_changed", MOD_BCB_NEIGHBOR}, {"on_tick", MOD_BCB_TICK},
    {"on_random_tick", MOD_BCB_RANDOM}, {"on_display_tick", MOD_BCB_DISPLAY}, {"on_entity_collide", MOD_BCB_COLLIDE},
    {"on_entity_walk", MOD_BCB_WALK}, {"on_added", MOD_BCB_ADDED}, {"on_removed", MOD_BCB_BROKEN},
    {"power", MOD_BCB_POWER}, {"strong_power", MOD_BCB_POWER},
};

const char *modlua_ext_block_def(lua_State *ls, int t, ModBlockDef *d) {
    const char *err;
    err = props_spec(ls, t, d->props, sizeof d->props);
    if (err) return err;
    pairs_spec(ls, t, "default", "=", ",", d->default_props, sizeof d->default_props);
    pairs_spec(ls, t, "textures", ":", ";", d->variant_textures, sizeof d->variant_textures);
    if ((d->props[0] || d->default_props[0]) && !mods_props_check(d->props, d->default_props, &err)) return err;
    for (size_t i = 0; i < sizeof BLOCK_FNS / sizeof BLOCK_FNS[0]; i++) {
        lua_getfield(ls, t, BLOCK_FNS[i].field);
        if (lua_isfunction(ls, -1) || (BLOCK_FNS[i].bit == MOD_BCB_POWER && lua_isnumber(ls, -1))) d->callbacks |= BLOCK_FNS[i].bit;
        lua_pop(ls, 1);
    }
    d->tick_rate = (int)tnum(ls, t, "tick_rate", 0);
    /* [luasys] Block.getRenderLayer, and an IFluidBlock's own (sc.fluids.block, mod_lua_fluid.lua): no collision box,
     * a ray that looks for liquids stops at a classic fluid's source and at any level of a finite one
     * (BlockFluidBase.canCollideCheck), and entities ask it how full it is (mods.h g_forge_fluid_hook) */
    {
        static const char *const LAYERS[] = {"solid", "cutout_mipped", "cutout", "translucent", NULL};
        const char *layer = tstr(ls, t, "render_layer", NULL), *fb = tstr(ls, t, "fluid_block", NULL);
        for (int i = 0; layer && LAYERS[i]; i++) if (!strcmp(layer, LAYERS[i])) d->render_layer = i + 1;
        if (layer && !d->render_layer) return "render_layer is solid, cutout_mipped, cutout or translucent";
        if (fb) {
            int finite = !strcmp(fb, "finite");
            if (!finite && strcmp(fb, "classic")) return "fluid_block is classic or finite";
            d->fluid = MOD_FLUID_FORGE;
            /* BlockFluidBase.getPackedLightmapCoords: past the surface is above it, below for a gas (densityDir) */
            d->fluid_light = 1 | (tnum(ls, t, "fluid_density", 1) <= 0 ? 2 : 0);
            d->has_state_flags = 1;
            for (int m = 0; m < 16; m++)
                d->state_flags[m] = (uint8_t)(MSF_VALID | MSF_NO_COLLISION | (finite || m == 0 ? MSF_COLLIDE_LIQUID : 0));
        }
    }
    return modlua_ent_block_def(ls, t, d);   /* [luaent] shapes, states past the metadata, comparators */
}

void modlua_ext_block_store(lua_State *ls, int t, const char *mod, const char *name) {
    char key[160];
    snprintf(key, sizeof key, "%s:%s", mod, name);
    reg_get(&K_BLOCKS);
    lua_pushvalue(ls, t);
    lua_setfield(ls, -2, key);
    lua_pop(ls, 1);
}

/* the block's field pushed (the function, or a number for power); 0 and nothing pushed when it has none */
static int block_field(const ModBlockDef *d, const char *field) {
    char key[160];
    snprintf(key, sizeof key, "%s:%s", d->mod, d->name);
    reg_get(&K_BLOCKS);
    lua_getfield(L, -1, key);
    lua_remove(L, -2);
    if (!lua_istable(L, -1)) { lua_pop(L, 1); return 0; }
    lua_getfield(L, -1, field);
    lua_remove(L, -2);
    if (lua_isnil(L, -1)) { lua_pop(L, 1); return 0; }
    return 1;
}

/* the table a block function gets: where, which world, the block and its state */
static void push_block_ctx(World *w, int x, int y, int z, BState s) {
    lua_createtable(L, 0, 16);
    lua_pushinteger(L, x); lua_setfield(L, -2, "x");
    lua_pushinteger(L, y); lua_setfield(L, -2, "y");
    lua_pushinteger(L, z); lua_setfield(L, -2, "z");
    lua_pushinteger(L, w->dimension); lua_setfield(L, -2, "dimension");
    lua_pushboolean(L, w->is_remote); lua_setfield(L, -2, "remote");
    push_block_name(L, bs_block(s)); lua_setfield(L, -2, "block");
    push_props(L, s); lua_setfield(L, -2, "state");
}

static void ctx_entity(Entity *e, const char *field) {
    if (!e) return;
    push_entity(L, e);
    lua_setfield(L, -2, field);
    if (e->kind == ENT_PLAYER) { lua_pushstring(L, entity_player_name(e)); lua_setfield(L, -2, "player"); }
}

/* EntityLivingBase.getHorizontalFacing: {south, west, north, east}[floor(yaw * 4 / 360 + 0.5) & 3] */
static const char *horizontal_facing(const Entity *e) {
    static const char *const H[4] = {"south", "west", "north", "east"};
    return H[(int)floor(e->rotationYaw * 4.0 / 360.0 + 0.5) & 3];
}
static const char *opposite(const char *f) {
    int i = face_index(f);
    static const int OPP[6] = {1, 0, 3, 2, 5, 4};
    return i < 0 ? f : FACES[OPP[i]];
}

static uint32_t lb_placement(void *ctx, const ModBlockDef *d, World *w, int x, int y, int z, int face, float hx,
                             float hy, float hz, int meta, Entity *placer) {
    const Block *b = block_by_id(d->id);
    BState base = block_state_from_meta(d->id, meta), s = 0;
    (void)ctx;
    if (!block_field(d, "on_place")) return 0;
    push_block_ctx(w, x, y, z, base);
    lua_pushstring(L, face >= 0 && face < 6 ? FACES[face] : "up"); lua_setfield(L, -2, "face");
    lua_pushnumber(L, hx); lua_setfield(L, -2, "hit_x");
    lua_pushnumber(L, hy); lua_setfield(L, -2, "hit_y");
    lua_pushnumber(L, hz); lua_setfield(L, -2, "hit_z");
    if (placer) {
        const char *f = horizontal_facing(placer);
        ctx_entity(placer, "entity");
        lua_pushstring(L, f); lua_setfield(L, -2, "facing");
        lua_pushstring(L, opposite(f)); lua_setfield(L, -2, "facing_opposite");
        /* BlockPistonBase.getFacingFromEntity's vertical half: looking steeply up or down */
        lua_pushstring(L, placer->rotationPitch > 45.0f ? "up" : placer->rotationPitch < -45.0f ? "down" : opposite(f));
        lua_setfield(L, -2, "look");
    }
    if (run_as(d->mod, w, 1, 1)) {
        const char *bad;
        if (lua_istable(L, -1)) s = with_props(L, b->default_state, -1, &bad);
        lua_pop(L, 1);
    }
    return s;
}

static void lb_placed_by(void *ctx, const ModBlockDef *d, World *w, int x, int y, int z, uint32_t s, Entity *placer,
                         const ItemStack *stack) {
    (void)ctx;
    if (!block_field(d, "on_placed")) return;
    push_block_ctx(w, x, y, z, s);
    ctx_entity(placer, "entity");
    if (stack && stack->count > 0) { push_item_name(L, item_by_id(stack->id)); lua_setfield(L, -2, "item"); }
    run_as(d->mod, w, 1, 0);
}

static int lb_activated(void *ctx, const ModBlockDef *d, World *w, int x, int y, int z, uint32_t s, Entity *player,
                        int hand, int face, float hx, float hy, float hz) {
    int r = 0;
    (void)ctx;
    if (!block_field(d, "on_activate")) return 0;
    push_block_ctx(w, x, y, z, s);
    ctx_entity(player, "entity");
    lua_pushstring(L, hand ? "off_hand" : "main_hand"); lua_setfield(L, -2, "hand");
    lua_pushstring(L, face >= 0 && face < 6 ? FACES[face] : "up"); lua_setfield(L, -2, "face");
    lua_pushnumber(L, hx); lua_setfield(L, -2, "hit_x");
    lua_pushnumber(L, hy); lua_setfield(L, -2, "hit_y");
    lua_pushnumber(L, hz); lua_setfield(L, -2, "hit_z");
    if (player) { lua_pushboolean(L, player->sneaking); lua_setfield(L, -2, "sneaking"); }
    if (run_as(d->mod, w, 1, 1)) { r = lua_toboolean(L, -1); lua_pop(L, 1); }
    return r;
}

static void lb_clicked(void *ctx, const ModBlockDef *d, World *w, int x, int y, int z, Entity *player) {
    (void)ctx;
    if (!block_field(d, "on_click")) return;
    push_block_ctx(w, x, y, z, world_get_state(w, x, y, z));
    ctx_entity(player, "entity");
    run_as(d->mod, w, 1, 0);
}

static void lb_neighbor(void *ctx, const ModBlockDef *d, World *w, int x, int y, int z, uint32_t s, int from, int fx,
                        int fy, int fz) {
    (void)ctx;
    if (!block_field(d, "on_neighbor_changed")) return;
    push_block_ctx(w, x, y, z, s);
    push_block_name(L, block_by_id(from)); lua_setfield(L, -2, "neighbor");
    lua_pushinteger(L, fx); lua_setfield(L, -2, "neighbor_x");
    lua_pushinteger(L, fy); lua_setfield(L, -2, "neighbor_y");
    lua_pushinteger(L, fz); lua_setfield(L, -2, "neighbor_z");
    run_as(d->mod, w, 1, 0);
}

static void lb_tick(void *ctx, const ModBlockDef *d, World *w, int x, int y, int z, uint32_t s, int kind) {
    (void)ctx;
    if (!block_field(d, kind == MOD_BCB_RANDOM ? "on_random_tick" : kind == MOD_BCB_DISPLAY ? "on_display_tick" : "on_tick")) return;
    push_block_ctx(w, x, y, z, s);
    run_as(d->mod, w, 1, 0);
}

static void lb_entity(void *ctx, const ModBlockDef *d, World *w, int x, int y, int z, uint32_t s, Entity *e, int walk) {
    (void)ctx;
    if (!block_field(d, walk ? "on_entity_walk" : "on_entity_collide")) return;
    push_block_ctx(w, x, y, z, s);
    ctx_entity(e, "entity");
    run_as(d->mod, w, 1, 0);
}

static void lb_added(void *ctx, const ModBlockDef *d, World *w, int x, int y, int z, uint32_t s) {
    (void)ctx;
    if (!block_field(d, "on_added")) return;
    push_block_ctx(w, x, y, z, s);
    run_as(d->mod, w, 1, 0);
}

static void lb_broken(void *ctx, const ModBlockDef *d, World *w, int x, int y, int z, uint32_t s) {
    (void)ctx;
    if (!block_field(d, "on_removed")) return;
    push_block_ctx(w, x, y, z, s);
    run_as(d->mod, w, 1, 0);
}

static int lb_power(void *ctx, const ModBlockDef *d, World *w, int x, int y, int z, uint32_t s, int side, int strong) {
    int r = 0;
    (void)ctx;
    if (!block_field(d, strong ? "strong_power" : "power")) return 0;
    if (lua_isnumber(L, -1)) { r = (int)lua_tonumber(L, -1); lua_pop(L, 1); return r; }
    push_block_ctx(w, x, y, z, s);
    lua_pushstring(L, side >= 0 && side < 6 ? FACES[side] : "up"); lua_setfield(L, -2, "side");
    if (run_as(d->mod, w, 1, 1)) { r = (int)lua_tonumber(L, -1); lua_pop(L, 1); }
    return r;
}

/* sc.world.get_state(x, y, z [, dim]) -> "mod:block", {property = value} */
static int l_get_state(lua_State *ls) {
    World *w = arg_world(ls, 4);
    int x = (int)luaL_checknumber(ls, 1), y = (int)luaL_checknumber(ls, 2), z = (int)luaL_checknumber(ls, 3);
    BState s = world_get_state(w, x, y, z);
    push_block_name(ls, bs_block(s));
    push_props(ls, s);
    return 2;
}

/* sc.world.set_state(x, y, z, "mod:block" [, {property = value}] [, dim]) -> true when it changed */
static int l_set_state(lua_State *ls) {
    int x = (int)luaL_checknumber(ls, 1), y = (int)luaL_checknumber(ls, 2), z = (int)luaL_checknumber(ls, 3);
    const char *name = luaL_checkstring(ls, 4), *bad;
    int props = lua_istable(ls, 5) ? 5 : 0;
    World *w = arg_world(ls, props ? 6 : 5);
    const Block *b = block_by_name(name);
    BState s;
    if (!b || (b->id == 0 && strcmp(name, "air") && strcmp(name, "minecraft:air"))) return luaL_error(ls, "no such block \"%s\"", name);
    s = props ? with_props(ls, b->default_state, props, &bad) : b->default_state;
    if (props && bad) return luaL_error(ls, "%s has no property or value \"%s\"", name, bad);
    lua_pushboolean(ls, world_set_state(w, x, y, z, s, 3));
    return 1;
}

/* sc.world.get_property(x, y, z, name [, dim]) -> value or nil */
static int l_get_property(lua_State *ls) {
    World *w = arg_world(ls, 5);
    int x = (int)luaL_checknumber(ls, 1), y = (int)luaL_checknumber(ls, 2), z = (int)luaL_checknumber(ls, 3);
    const char *name = luaL_checkstring(ls, 4);
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    for (int k = 0; k < b->prop_count; k++)
        if (!strcmp(b->props[k]->name, name)) { lua_pushstring(ls, bs_value_name(s, b->props[k])); return 1; }
    lua_pushnil(ls);
    return 1;
}

/* sc.world.set_property(x, y, z, name, value [, dim]) -> true when it changed */
static int l_set_property(lua_State *ls) {
    World *w = arg_world(ls, 6);
    int x = (int)luaL_checknumber(ls, 1), y = (int)luaL_checknumber(ls, 2), z = (int)luaL_checknumber(ls, 3);
    BState s = world_get_state(w, x, y, z), n;
    const char *bad;
    luaL_checkstring(ls, 4);
    lua_createtable(ls, 0, 1);
    lua_pushvalue(ls, 5);
    lua_setfield(ls, -2, lua_tostring(ls, 4));
    n = with_props(ls, s, -1, &bad);
    lua_pop(ls, 1);
    if (bad) return luaL_error(ls, "the block here has no property or value \"%s\"", bad);
    lua_pushboolean(ls, n != s && world_set_state(w, x, y, z, n, 3));
    return 1;
}

/* sc.blocks.schedule(x, y, z, ticks [, dim]): World.scheduleUpdate - the block's on_tick runs then */
static int l_schedule_block(lua_State *ls) {
    World *w = arg_world(ls, 5);
    int x = (int)luaL_checknumber(ls, 1), y = (int)luaL_checknumber(ls, 2), z = (int)luaL_checknumber(ls, 3);
    int delay = (int)luaL_checknumber(ls, 4);
    world_schedule_update(w, x, y, z, bs_block(world_get_state(w, x, y, z)), delay < 0 ? 0 : delay, 0);
    return 0;
}

/* sc.blocks.properties("mod:block") -> {property = {values...}} */
static int l_block_properties(lua_State *ls) {
    const char *name = luaL_checkstring(ls, 1);
    const Block *b = block_by_name(name);
    if (!b) return luaL_error(ls, "no such block \"%s\"", name);
    lua_createtable(ls, 0, b->prop_count);
    for (int k = 0; k < b->prop_count; k++) {
        lua_createtable(ls, b->props[k]->count, 0);
        for (int v = 0; v < b->props[k]->count; v++) { lua_pushstring(ls, b->props[k]->values[v]); lua_rawseti(ls, -2, v + 1); }
        lua_setfield(ls, -2, b->props[k]->name);
    }
    return 1;
}

/* ================================================================== tile entities */

#define MAX_LUA_TILES 128
static char g_tile_ids[MAX_LUA_TILES][96];
static int g_tile_count;
static int16_t g_tile_of_block[4096];    /* tile index + 1 */
static int g_tile_provider = -1;
/* tiles in the client's world (keys "<dim>c:..."). Only the client's thread adds and removes those, so it reads this
 * without the bus lock: a frame or a tick with none to draw or tick does not wait for the server to take it. */
static int g_remote_tiles;

static int tile_index(const char *id) {
    for (int i = 0; id && i < g_tile_count; i++) if (!strcmp(g_tile_ids[i], id)) return i;
    return -1;
}
/* [luasys] tile types whose record carries fields of the Lua side's at its root, beside id and LuaData: a
 * TileFluidHandler's tank (FluidTank.writeToNBT into the tile's own compound), mod_lua_fluid.lua's tile_root_save /
 * tile_root_load */
static unsigned char g_tile_root[MAX_LUA_TILES];
void modlua_tile_root_fields(const char *id) { int ti = tile_index(id); if (ti >= 0) g_tile_root[ti] = 1; }
static int tile_root(const char *id) { int ti = tile_index(id); return ti >= 0 && g_tile_root[ti]; }
/* the tile table on the stack's top reads its root fields from its record (TileEntity.readFromNBT) */
void modlua_tile_root_load(const Nbt *tag) {
    lua_getfield(L, -1, "id");
    int on = tile_root(lua_tostring(L, -1));
    lua_pop(L, 1);
    if (!on || !tag || !modlua_glue_fn("tile_root_load")) return;
    lua_pushvalue(L, -2);
    push_nbt(L, tag);
    modlua_glue_call(2, 0);
}

static void world_key(char *out, size_t cap, const World *w) { snprintf(out, cap, "%d%c", w->dimension, w->is_remote ? 'c' : 's'); }
static void tile_key(char *out, size_t cap, const World *w, int x, int y, int z) {
    char wk[24];
    world_key(wk, sizeof wk, w);
    snprintf(out, cap, "%s:%d:%d:%d", wk, x, y, z);
}

/* pushes the tile's definition table and returns its mod; NULL and nothing pushed when the id is unknown */
static const char *tile_def(const char *id) {
    const char *mod;
    reg_get(&K_TILES);
    lua_getfield(L, -1, id);
    lua_remove(L, -2);
    if (!lua_istable(L, -1)) { lua_pop(L, 1); return NULL; }
    lua_getfield(L, -1, "mod");
    mod = lua_tostring(L, -1);          /* the registry keeps the string alive */
    lua_pop(L, 1);
    lua_getfield(L, -1, "def");
    lua_remove(L, -2);
    return mod;
}

/* calls the tile's def.<field>(tile, extra...) - the tile table at tidx, nargs more values on the stack */
static void tile_call(int tidx, const char *field, int nargs, World *w) {
    const char *id, *mod;
    tidx = tidx < 0 ? lua_gettop(L) + tidx + 1 : tidx;
    lua_getfield(L, tidx, "id");
    id = lua_tostring(L, -1);
    lua_pop(L, 1);
    if (!id || !(mod = tile_def(id))) { lua_pop(L, nargs); return; }
    lua_getfield(L, -1, field);
    lua_remove(L, -2);
    if (!lua_isfunction(L, -1)) { lua_pop(L, 1 + nargs); return; }
    lua_insert(L, -1 - nargs);
    lua_pushvalue(L, tidx);
    lua_insert(L, -1 - nargs);
    run_as(mod, w, 1 + nargs, 0);
}

static void tile_new(World *w, int x, int y, int z, int ti, const Nbt *tag) {
    char key[96];
    tile_key(key, sizeof key, w, x, y, z);
    lua_createtable(L, 0, 8);
    lua_pushstring(L, g_tile_ids[ti]); lua_setfield(L, -2, "id");
    lua_pushinteger(L, x); lua_setfield(L, -2, "x");
    lua_pushinteger(L, y); lua_setfield(L, -2, "y");
    lua_pushinteger(L, z); lua_setfield(L, -2, "z");
    lua_pushinteger(L, w->dimension); lua_setfield(L, -2, "dimension");
    lua_pushboolean(L, w->is_remote); lua_setfield(L, -2, "remote");
    push_nbt(L, tag ? nbt_get(tag, "LuaData") : NULL);
    if (lua_isnil(L, -1)) { lua_pop(L, 1); lua_newtable(L); }
    lua_setfield(L, -2, "data");
    reg_get(&K_TILE_MT);
    lua_setmetatable(L, -2);
    reg_get(&K_TILE_OBJS);
    if (w->is_remote) {
        lua_getfield(L, -1, key);
        if (lua_isnil(L, -1)) g_remote_tiles++;
        lua_pop(L, 1);
    }
    lua_pushvalue(L, -2);
    lua_setfield(L, -2, key);
    lua_pop(L, 1);
}

/* the tile table at x,y,z of w pushed; 0 and nothing pushed when there is none */
static int tile_get_obj(World *w, int x, int y, int z) {
    char key[96];
    tile_key(key, sizeof key, w, x, y, z);
    reg_get(&K_TILE_OBJS);
    lua_getfield(L, -1, key);
    lua_remove(L, -2);
    if (lua_istable(L, -1)) return 1;
    lua_pop(L, 1);
    return 0;
}

static void t_load(void *ctx, World *w, int x, int y, int z, const Nbt *tag) {
    const char *id = tag ? nbt_string(tag, "id", NULL) : NULL;
    int ti = tile_index(id);
    (void)ctx;
    if (ti < 0) ti = g_tile_of_block[BS_ID(world_get_state(w, x, y, z)) & 4095] - 1;
    if (ti < 0 || !L) return;
    mods_lock();
    tile_new(w, x, y, z, ti, tag);
    modlua_ent_tile_load(w, x, y, z, g_tile_ids[ti], tag);   /* [luaent] its inventory, before on_load sees it */
    modlua_tile_root_load(tag);   /* [luasys] readFromNBT of the root's fields */
    tile_call(-1, "on_load", 0, w);
    lua_pop(L, 1);
    mods_unlock();
}

static void t_unload(void *ctx, World *w, int x, int y, int z, int removed) {
    char key[96];
    (void)ctx;
    if (!L) return;
    mods_lock();
    if (tile_get_obj(w, x, y, z)) {
        modlua_ent_tile_unload(w, x, y, z, removed);   /* [luaent] its inventory: dropped when broken, then freed */
        lua_pushboolean(L, removed);
        tile_call(-2, "on_remove", 1, w);
        lua_pop(L, 1);
        tile_key(key, sizeof key, w, x, y, z);
        reg_get(&K_TILE_OBJS);
        lua_pushnil(L);
        lua_setfield(L, -2, key);
        lua_pop(L, 1);
        if (w->is_remote && g_remote_tiles > 0) g_remote_tiles--;
    }
    mods_unlock();
}

/* the tile's record: {id, LuaData = tile.data} */
static Nbt *tile_record(void) {
    Nbt *t = nbt_new(TAG_COMPOUND, NULL), *d;
    lua_getfield(L, -1, "id");
    nbt_set_string(t, "id", lua_tostring(L, -1) ? lua_tostring(L, -1) : "");
    lua_pop(L, 1);
    lua_getfield(L, -1, "data");
    d = lua_istable(L, -1) ? to_nbt(L, -1, "LuaData", 0) : NULL;
    lua_pop(L, 1);
    if (d) nbt_add(t, d);
    if (tile_root(nbt_string(t, "id", NULL)) && modlua_glue_fn("tile_root_save")) {   /* [luasys] writeToNBT's root fields */
        lua_pushvalue(L, -2);
        modlua_glue_call(1, 1);
        if (lua_istable(L, -1)) {
            int r = lua_gettop(L);
            lua_pushnil(L);
            while (lua_next(L, r)) {
                Nbt *c = lua_type(L, -2) == LUA_TSTRING ? to_nbt(L, -1, lua_tostring(L, -2), 0) : NULL;
                if (c) nbt_add(t, c);
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
    }
    return t;
}

static Nbt *t_save(void *ctx, World *w, int x, int y, int z) {
    Nbt *t = NULL;
    (void)ctx;
    if (!L) return NULL;
    mods_lock();
    if (tile_get_obj(w, x, y, z)) { t = tile_record(); lua_pop(L, 1); modlua_ent_tile_save(w, x, y, z, t); }
    mods_unlock();
    return t;
}

static void t_client(void *ctx, World *w, int x, int y, int z, const Nbt *tag, int action) {
    (void)ctx;
    if (!L) return;
    mods_lock();
    if (!tile_get_obj(w, x, y, z)) {
        const char *id = tag ? nbt_string(tag, "id", NULL) : NULL;
        int ti = tile_index(id);
        if (ti < 0) ti = g_tile_of_block[BS_ID(world_get_state(w, x, y, z)) & 4095] - 1;
        if (ti < 0) { mods_unlock(); return; }
        tile_new(w, x, y, z, ti, tag);
    } else if (tag) {
        push_nbt(L, nbt_get(tag, "LuaData"));
        if (lua_istable(L, -1)) lua_setfield(L, -2, "data");
        else lua_pop(L, 1);
    }
    lua_pushinteger(L, action);
    tile_call(-2, "on_sync", 1, w);
    lua_pop(L, 1);
    mods_unlock();
}

/* every tile of w: their keys first, since a tick may add or remove tiles */
static int tiles_of(World *w) {
    char wk[24];
    size_t wl;
    int n = 0;
    world_key(wk, sizeof wk, w);
    wl = strlen(wk);
    lua_newtable(L);
    reg_get(&K_TILE_OBJS);
    lua_pushnil(L);
    while (lua_next(L, -2)) {
        const char *k = lua_type(L, -2) == LUA_TSTRING ? lua_tostring(L, -2) : NULL;
        if (k && !strncmp(k, wk, wl) && k[wl] == ':') { lua_pushvalue(L, -2); lua_rawseti(L, -5, ++n); }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    return n;
}

static void t_tick(void *ctx, World *w) {
    int n;
    (void)ctx;
    if (!L || !g_tile_count || (w->is_remote && !g_remote_tiles)) return;
    mods_lock();
    n = tiles_of(w);
    for (int i = 1; i <= n; i++) {
        reg_get(&K_TILE_OBJS);
        lua_rawgeti(L, -2, i);
        lua_rawget(L, -2);
        lua_remove(L, -2);
        if (lua_istable(L, -1)) tile_call(-1, w->is_remote ? "client_tick" : "tick", 0, w);
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    mods_unlock();
}

/* one tile's tick, in vanilla's tickable order (tile_tick.c) - the server's; the client's world ticks them all (t_tick) */
static void t_tick_one(void *ctx, World *w, int x, int y, int z) {
    char key[96];
    (void)ctx;
    if (!L || !g_tile_count) return;
    mods_lock();
    tile_key(key, sizeof key, w, x, y, z);
    reg_get(&K_TILE_OBJS);
    lua_getfield(L, -1, key);
    if (lua_istable(L, -1)) tile_call(-1, w->is_remote ? "client_tick" : "tick", 0, w);
    lua_pop(L, 2);
    mods_unlock();
}

static void t_closed(void *ctx, World *w) {
    int n;
    (void)ctx;
    if (!L) return;
    mods_lock();
    modlua_ent_world_closed(w);   /* [luaent] the inventories of its tiles */
    n = tiles_of(w);
    reg_get(&K_TILE_OBJS);
    for (int i = 1; i <= n; i++) { lua_rawgeti(L, -2, i); lua_pushnil(L); lua_rawset(L, -3); }
    lua_pop(L, 2);
    if (w->is_remote) g_remote_tiles = g_remote_tiles > n ? g_remote_tiles - n : 0;
    mods_unlock();
}

/* the world a tile table (at idx) lives in */
static World *tile_world(lua_State *ls, int idx) {
    int dim, remote;
    idx = idx < 0 ? lua_gettop(ls) + idx + 1 : idx;
    lua_getfield(ls, idx, "dimension");
    dim = (int)lua_tonumber(ls, -1);
    lua_getfield(ls, idx, "remote");
    remote = lua_toboolean(ls, -1);
    lua_pop(ls, 2);
    if (remote) return g_game.world && g_game.world->dimension == dim ? g_game.world : NULL;
    return server_is_running() ? sv_world(dim) : NULL;
}

static void tile_pos(lua_State *ls, int idx, int *x, int *y, int *z) {
    idx = idx < 0 ? lua_gettop(ls) + idx + 1 : idx;
    lua_getfield(ls, idx, "x"); *x = (int)lua_tonumber(ls, -1);
    lua_getfield(ls, idx, "y"); *y = (int)lua_tonumber(ls, -1);
    lua_getfield(ls, idx, "z"); *z = (int)lua_tonumber(ls, -1);
    lua_pop(ls, 3);
}

/* tile:mark_dirty(): TileEntity.markDirty - its chunk is saved */
static int l_tile_mark_dirty(lua_State *ls) {
    World *w;
    int x, y, z;
    luaL_checktype(ls, 1, LUA_TTABLE);
    w = tile_world(ls, 1);
    tile_pos(ls, 1, &x, &y, &z);
    if (w) mods_tile_mark_dirty(w, x, z);
    return 0;
}

/* tile:sync(): its data to every client watching it (SPacketUpdateTileEntity); on_sync runs there */
static int l_tile_sync(lua_State *ls) {
    World *w;
    int x, y, z;
    Nbt *t;
    luaL_checktype(ls, 1, LUA_TTABLE);
    w = tile_world(ls, 1);
    if (!w || w->is_remote) return 0;
    tile_pos(ls, 1, &x, &y, &z);
    lua_pushvalue(ls, 1);
    t = tile_record();
    lua_pop(ls, 1);
    nbt_set_int(t, TAG_INT, "x", x);
    nbt_set_int(t, TAG_INT, "y", y);
    nbt_set_int(t, TAG_INT, "z", z);
    mods_tile_send_update(w, x, y, z, 127, t);
    nbt_free(t);
    mods_tile_mark_dirty(w, x, z);
    return 0;
}

/* sc.tiles.register{id, blocks = {...}, on_load, on_remove, tick, client_tick, on_sync, render} */
static int l_tiles_register(lua_State *ls) {
    char id[96];
    if (!g_loading) return luaL_error(ls, "tile entities can only be registered while the mod loads");
    luaL_checktype(ls, 1, LUA_TTABLE);
    full_name(ls, tstr(ls, 1, "id", ""), id, sizeof id);
    if (!strchr(id, ':') || id[strlen(id) - 1] == ':') return luaL_error(ls, "a tile entity needs an id");
    if (tile_index(id) >= 0) return luaL_error(ls, "tile entity \"%s\" is already registered", id);
    if (g_tile_count == MAX_LUA_TILES) return luaL_error(ls, "too many tile entity types");
    snprintf(g_tile_ids[g_tile_count++], sizeof g_tile_ids[0], "%s", id);
    reg_get(&K_TILES);
    lua_createtable(ls, 0, 2);
    lua_pushvalue(ls, 1); lua_setfield(ls, -2, "def");
    lua_pushstring(ls, cur_mod(ls)); lua_setfield(ls, -2, "mod");
    lua_setfield(ls, -2, id);
    lua_pop(ls, 1);
    lua_pushstring(ls, id);
    return 1;
}

/* sc.tiles.get(x, y, z [, dim]) -> the tile table, or nil (the side of the running code: the client's world in a
 * client callback) */
static int l_tiles_get(lua_State *ls) {
    World *w = arg_world(ls, 4);
    int x = (int)luaL_checknumber(ls, 1), y = (int)luaL_checknumber(ls, 2), z = (int)luaL_checknumber(ls, 3);
    if (g_cur_world && g_cur_world->is_remote && g_cur_world->dimension == w->dimension) w = g_cur_world;
    if (!tile_get_obj(w, x, y, z)) lua_pushnil(ls);
    else if (ls != L) lua_xmove(L, ls, 1);
    return 1;
}

/* which blocks carry which tiles: the block ids exist once the registries are frozen */
static void tiles_resolve(void) {
    if (!g_tile_count || g_tile_provider >= 0) return;
    ModTileProvider p;
    memset(&p, 0, sizeof p);
    p.load = t_load;
    p.unload = t_unload;
    p.save = t_save;
    p.client_data = t_client;
    p.tick = t_tick;
    p.tick_one = t_tick_one;
    p.world_closed = t_closed;
    modlua_ent_tile_provider(&p);   /* [luaent] the inventories' hopper side (ISidedInventory) */
    g_tile_provider = mods_tile_provider(&p);
    if (g_tile_provider < 0) { log_warn("mods: no room for the Lua tile entities"); return; }
    for (int i = 0; i < g_tile_count; i++) {
        mods_tile_id(g_tile_ids[i], g_tile_provider);
        if (!tile_def(g_tile_ids[i])) continue;
        lua_getfield(L, -1, "blocks");
        for (int k = 1; lua_istable(L, -1) && k <= (int)lua_objlen(L, -1); k++) {
            const Block *b;
            lua_rawgeti(L, -1, k);
            b = lua_isstring(L, -1) ? block_by_name(lua_tostring(L, -1)) : NULL;
            if (b && b->id > 0) {
                g_tile_of_block[b->id] = (int16_t)(i + 1);
                mods_tile_block(b->id, 0xFFFF, g_tile_provider);
            } else log_warn("mods: tile entity %s names a block that does not exist", g_tile_ids[i]);
            lua_pop(L, 1);
        }
        lua_pop(L, 2);
    }
}

/* ================================================================== capabilities */

/* the key a capability's data is kept under: "player:<uuid>", "entity:<uuid>", "world:<dim>", "tile:<dim>:x:y:z" */
static const char *cap_key(lua_State *ls, char *out, size_t cap) {
    const char *kind = luaL_checkstring(ls, 2);
    if (!strcmp(kind, "player") || !strcmp(kind, "entity")) {
        Entity *e;
        if (!strcmp(kind, "player")) {
            ServerPlayer *sp;
            Player *p = arg_player(ls, 3, &sp);
            e = &p->e;
        } else {
            World *w = arg_world(ls, 4);
            e = world_entity_by_id(w, (int)luaL_checknumber(ls, 3));
            if (!e) luaL_error(ls, "no entity %d", (int)lua_tonumber(ls, 3));
        }
        snprintf(out, cap, "%s:%016llx%016llx", kind, (unsigned long long)e->uuid_most, (unsigned long long)e->uuid_least);
    } else if (!strcmp(kind, "world")) {
        snprintf(out, cap, "world:%d", (int)luaL_optnumber(ls, 3, 0));
    } else if (!strcmp(kind, "tile")) {
        snprintf(out, cap, "tile:%d:%d:%d:%d", (int)luaL_optnumber(ls, 6, g_cur_world ? g_cur_world->dimension : 0),
                 (int)luaL_checknumber(ls, 3), (int)luaL_checknumber(ls, 4), (int)luaL_checknumber(ls, 5));
    } else luaL_error(ls, "a capability attaches to a player, an entity, a world or a tile, not \"%s\"", kind);
    return out;
}

/* sc.capabilities.register{name, default = function(kind, ...) or table, persist = true} */
static int l_cap_register(lua_State *ls) {
    char name[96];
    luaL_checktype(ls, 1, LUA_TTABLE);
    full_name(ls, tstr(ls, 1, "name", ""), name, sizeof name);
    reg_get(&K_CAP_DEFS);
    lua_getfield(ls, -1, name);
    if (!lua_isnil(ls, -1)) return luaL_error(ls, "capability \"%s\" is already registered", name);
    lua_pop(ls, 1);
    lua_createtable(ls, 0, 3);
    lua_getfield(ls, 1, "default"); lua_setfield(ls, -2, "default");
    lua_pushboolean(ls, tbool(ls, 1, "persist", 1)); lua_setfield(ls, -2, "persist");
    lua_pushstring(ls, cur_mod(ls)); lua_setfield(ls, -2, "mod");
    lua_setfield(ls, -2, name);
    lua_pop(ls, 1);
    reg_get(&K_CAP_DATA);
    lua_newtable(ls);
    lua_setfield(ls, -2, name);
    lua_pop(ls, 1);
    lua_pushstring(ls, name);
    return 1;
}

static void deep_copy(lua_State *ls, int idx, int depth) {
    idx = idx < 0 ? lua_gettop(ls) + idx + 1 : idx;
    if (!lua_istable(ls, idx) || depth > 32) { lua_pushvalue(ls, idx); return; }
    lua_newtable(ls);
    lua_pushnil(ls);
    while (lua_next(ls, idx)) {
        lua_pushvalue(ls, -2);            /* new, key, value, key */
        deep_copy(ls, -2, depth + 1);     /* new, key, value, key, copy */
        lua_rawset(ls, -5);
        lua_pop(ls, 1);
    }
}

/* the capability's data table (name at 1) pushed, made with its default when create */
static int cap_lookup(lua_State *ls, int create) {
    char key[96];
    const char *name = luaL_checkstring(ls, 1);
    cap_key(ls, key, sizeof key);
    reg_get(&K_CAP_DATA);
    lua_getfield(ls, -1, name);
    lua_remove(ls, -2);
    if (!lua_istable(ls, -1)) return luaL_error(ls, "no capability \"%s\"", name);
    lua_getfield(ls, -1, key);
    if (!lua_isnil(ls, -1) || !create) { lua_remove(ls, -2); return 1; }
    lua_pop(ls, 1);
    reg_get(&K_CAP_DEFS);
    lua_getfield(ls, -1, name);
    lua_remove(ls, -2);
    lua_getfield(ls, -1, "default");
    lua_remove(ls, -2);
    if (lua_isfunction(ls, -1)) {
        int top = lua_gettop(ls);
        lua_pushvalue(ls, 2);
        lua_pushvalue(ls, 3);
        lua_call(ls, 2, 1);
        (void)top;
    } else if (lua_istable(ls, -1)) {
        deep_copy(ls, -1, 0);
        lua_remove(ls, -2);
    } else { lua_pop(ls, 1); lua_newtable(ls); }
    if (!lua_istable(ls, -1)) { lua_pop(ls, 1); lua_newtable(ls); }
    lua_pushvalue(ls, -1);
    lua_setfield(ls, -3, key);
    lua_remove(ls, -2);
    return 1;
}

/* sc.capabilities.get(name, kind, ...) -> the data table (made from the default the first time) */
static int l_cap_get(lua_State *ls) { return cap_lookup(ls, 1); }
static int l_cap_has(lua_State *ls) { cap_lookup(ls, 0); lua_pushboolean(ls, !lua_isnil(ls, -1)); return 1; }
static int l_cap_remove(lua_State *ls) {
    char key[96];
    const char *name = luaL_checkstring(ls, 1);
    cap_key(ls, key, sizeof key);
    reg_get(&K_CAP_DATA);
    lua_getfield(ls, -1, name);
    if (lua_istable(ls, -1)) { lua_pushnil(ls); lua_setfield(ls, -2, key); }
    return 0;
}

/* <world>/data/slopcraft_capabilities.dat: {capability: {key: data}} for the persistent ones */
static void caps_path(const World *w, char *out, size_t cap) {
    out[0] = 0;
    if (w && w->dir[0]) snprintf(out, cap, "%s/data/slopcraft_capabilities.dat", w->dir);
}

static void caps_save(const World *w) {
    char path[1200], dir[1200];
    Nbt *root;
    caps_path(w, path, sizeof path);
    if (!path[0]) return;
    root = nbt_new(TAG_COMPOUND, "");
    reg_get(&K_CAP_DATA);
    lua_pushnil(L);
    while (lua_next(L, -2)) {
        const char *name = lua_tostring(L, -2);
        int persist = 0;
        reg_get(&K_CAP_DEFS);
        lua_getfield(L, -1, name);
        if (lua_istable(L, -1)) { lua_getfield(L, -1, "persist"); persist = lua_toboolean(L, -1); lua_pop(L, 1); }
        lua_pop(L, 2);
        if (persist) { Nbt *c = to_nbt(L, -1, name, 0); if (c) nbt_add(root, c); }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    snprintf(dir, sizeof dir, "%s", path);
    if (strrchr(dir, '/')) *strrchr(dir, '/') = 0;
    dir_create_all(dir);
    if (root->count) nbt_save_gzip(path, root);
    nbt_free(root);
}

static void caps_load(const World *w) {
    char path[1200];
    Nbt *root;
    caps_path(w, path, sizeof path);
    if (!path[0] || !(root = nbt_load_gzip(path))) return;
    reg_get(&K_CAP_DATA);
    for (int i = 0; i < root->count; i++) {
        const Nbt *c = root->children[i];
        if (!c || !c->name || c->type != TAG_COMPOUND) continue;
        lua_getfield(L, -1, c->name);
        if (lua_istable(L, -1)) {
            push_nbt(L, c);
            lua_pushnil(L);
            while (lua_next(L, -2)) { lua_pushvalue(L, -2); lua_insert(L, -2); lua_rawset(L, -5); }
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    nbt_free(root);
}

static void caps_clear(void) {
    reg_get(&K_CAP_DATA);
    lua_pushnil(L);
    while (lua_next(L, -2)) {
        lua_pop(L, 1);
        lua_pushvalue(L, -1);
        lua_newtable(L);
        lua_rawset(L, -4);
    }
    lua_pop(L, 1);
}

/* the overworld of the server: its load reads the capabilities, its save writes them, the stop forgets them */
static void cap_world_listener(void *ctx, ModEvent *ev) {
    (void)ctx;
    if (!L || !ev->w || ev->w->is_remote || ev->w->dimension != 0) return;
    if (ev->type == MOD_EV_WORLD_LOAD) { caps_clear(); caps_load(ev->w); }
    else if (ev->type == MOD_EV_WORLD_SAVE) caps_save(ev->w);
    else if (ev->type == MOD_EV_WORLD_UNLOAD) { caps_save(ev->w); caps_clear(); }
}

/* ================================================================== key bindings */

static int key_code_by_name(const char *s) {
    for (int c = 1; c < 256; c++) {
        const char *n = key_display_name(c);
        if (n && !strcasecmp(n, s)) return c;
    }
    return -1;
}

static int key_handle(lua_State *ls) {
    luaL_checktype(ls, 1, LUA_TTABLE);
    lua_getfield(ls, 1, "handle");
    int h = (int)lua_tonumber(ls, -1);
    lua_pop(ls, 1);
    return h;
}
static int l_key_is_down(lua_State *ls) { lua_pushboolean(ls, mods_key_is_down(key_handle(ls))); return 1; }
static int l_key_pressed(lua_State *ls) { lua_pushboolean(ls, mods_key_consume(key_handle(ls))); return 1; }
static int l_key_code(lua_State *ls) { lua_pushinteger(ls, mods_key_code(key_handle(ls))); return 1; }
static int l_key_set_code(lua_State *ls) { mods_key_set_code(key_handle(ls), (int)luaL_checknumber(ls, 2)); return 0; }

/* sc.keys.register{name = "key.mod.x", category = "key.categories.mod", key = "K" or a code} -> the binding */
static int l_keys_register(lua_State *ls) {
    const char *name, *cat;
    int code = 0, h;
    luaL_checktype(ls, 1, LUA_TTABLE);
    name = tstr(ls, 1, "name", "");
    cat = tstr(ls, 1, "category", "key.categories.misc");
    if (!name[0]) return luaL_error(ls, "a key binding needs a name (its translation key)");
    lua_getfield(ls, 1, "key");
    if (lua_type(ls, -1) == LUA_TNUMBER) code = (int)lua_tonumber(ls, -1);
    else if (lua_type(ls, -1) == LUA_TSTRING && (code = key_code_by_name(lua_tostring(ls, -1))) < 0)
        return luaL_error(ls, "no key called \"%s\"", lua_tostring(ls, -1));
    lua_pop(ls, 1);
    {
        char owner[80];
        snprintf(owner, sizeof owner, "lua:%s", g_cur_mod[0] ? g_cur_mod : "?");
        h = mods_key_register(name, cat, code, owner);
    }
    if (h < 0) return luaL_error(ls, "the key binding \"%s\" could not be added", name);
    lua_createtable(ls, 0, 3);
    lua_pushinteger(ls, h); lua_setfield(ls, -2, "handle");
    lua_pushstring(ls, name); lua_setfield(ls, -2, "name");
    reg_get(&K_KEY_MT);
    lua_setmetatable(ls, -2);
    return 1;
}

/* ================================================================== drawing */

static ModDrawList *g_dl;          /* the list of the pass being recorded */
static double g_cam[3];
static int g_draw_hooked;
static int g_render_count[2];        /* sc.render.on handlers: world, hud */

static ModDrawList *need_dl(lua_State *ls) {
    if (!g_dl) luaL_error(ls, "draw calls belong inside a render callback");
    return g_dl;
}
static void op_f(ModDrawList *l, int op, int n, lua_State *ls, int first, const float *defs) {
    mods_draw_op(l, op);
    for (int i = 0; i < n; i++) mods_draw_float(l, (float)luaL_optnumber(ls, first + i, defs ? defs[i] : 0.0));
}

static int l_d_push(lua_State *ls) { mods_draw_op(need_dl(ls), MOD_OP_PUSH); return 0; }
static int l_d_pop(lua_State *ls) { mods_draw_op(need_dl(ls), MOD_OP_POP); return 0; }
static int l_d_translate(lua_State *ls) { op_f(need_dl(ls), MOD_OP_TRANSLATE, 3, ls, 2, NULL); return 0; }
static int l_d_scale(lua_State *ls) { static const float one[3] = {1, 1, 1}; op_f(need_dl(ls), MOD_OP_SCALE, 3, ls, 2, one); return 0; }
static int l_d_rotate(lua_State *ls) { op_f(need_dl(ls), MOD_OP_ROTATE, 4, ls, 2, NULL); return 0; }
static int l_d_color(lua_State *ls) { static const float white[4] = {1, 1, 1, 1}; op_f(need_dl(ls), MOD_OP_COLOR, 4, ls, 2, white); return 0; }
static int l_d_line_width(lua_State *ls) { op_f(need_dl(ls), MOD_OP_LINE_WIDTH, 1, ls, 2, NULL); return 0; }
static int l_d_bind(lua_State *ls) {
    ModDrawList *l = need_dl(ls);
    int s = mods_draw_string(l, luaL_checkstring(ls, 2));
    mods_draw_op(l, MOD_OP_BIND);
    mods_draw_op(l, s);
    return 0;
}
static int cap_of(lua_State *ls, int idx) {
    static const char *const CAPS[] = {"blend", "texture", "depth", "cull", "lighting", "alpha", "fog", "rescale_normal", "polygon_offset", "color_material", NULL};
    const char *s = luaL_checkstring(ls, idx);
    for (int i = 0; CAPS[i]; i++) if (!strcmp(CAPS[i], s)) return i + 1;
    return luaL_error(ls, "no capability \"%s\" (blend, texture, depth, cull, lighting, alpha, fog, ...)", s);
}
static int l_d_enable(lua_State *ls) { ModDrawList *l = need_dl(ls); int c = cap_of(ls, 2); mods_draw_op(l, MOD_OP_ENABLE); mods_draw_op(l, c); return 0; }
static int l_d_disable(lua_State *ls) { ModDrawList *l = need_dl(ls); int c = cap_of(ls, 2); mods_draw_op(l, MOD_OP_DISABLE); mods_draw_op(l, c); return 0; }
static int l_d_depth_mask(lua_State *ls) { ModDrawList *l = need_dl(ls); mods_draw_op(l, MOD_OP_DEPTH_MASK); mods_draw_op(l, lua_toboolean(ls, 2)); return 0; }
static int l_d_blend_func(lua_State *ls) {
    ModDrawList *l = need_dl(ls);
    mods_draw_op(l, MOD_OP_BLEND_FUNC);
    mods_draw_op(l, (int)luaL_optnumber(ls, 2, 0x0302));   /* GL_SRC_ALPHA */
    mods_draw_op(l, (int)luaL_optnumber(ls, 3, 0x0303));   /* GL_ONE_MINUS_SRC_ALPHA */
    return 0;
}

/* draw:lightmap(on) - EntityRenderer.enableLightmap / disableLightmap: the world's light map on unit 1, which a
 * vertex's "light" coordinates (block, sky, 0..240) or draw:light's look up; draw:light(block, sky) -
 * OpenGlHelper.setLightmapTextureCoords: those for the vertices that carry none */
static int l_d_lightmap(lua_State *ls) {
    ModDrawList *l = need_dl(ls);
    mods_draw_op(l, MOD_OP_LIGHTMAP);
    mods_draw_op(l, lua_isnoneornil(ls, 2) || lua_toboolean(ls, 2));
    return 0;
}
static int l_d_light(lua_State *ls) {
    ModDrawList *l = need_dl(ls);
    mods_draw_op(l, MOD_OP_MULTI_TEX_COORD);
    mods_draw_op(l, 0x84C1);                             /* GL_TEXTURE1, the light map's unit */
    mods_draw_float(l, (float)luaL_optnumber(ls, 2, 240.0));
    mods_draw_float(l, (float)luaL_optnumber(ls, 3, 240.0));
    return 0;
}
/* draw:blend_func_separate(src, dst, src_alpha, dst_alpha) - OpenGlHelper.glBlendFunc's four factors */
static int l_d_blend_func_separate(lua_State *ls) {
    ModDrawList *l = need_dl(ls);
    mods_draw_op(l, MOD_OP_BLEND_FUNC_SEPARATE);
    mods_draw_op(l, (int)luaL_optnumber(ls, 2, 0x0302));
    mods_draw_op(l, (int)luaL_optnumber(ls, 3, 0x0303));
    mods_draw_op(l, (int)luaL_optnumber(ls, 4, 1));
    mods_draw_op(l, (int)luaL_optnumber(ls, 5, 0));
    return 0;
}

static int mode_of(lua_State *ls, int idx) {
    static const char *const MODES[] = {"points", "lines", "line_loop", "line_strip", "triangles", "triangle_strip", "triangle_fan", "quads", NULL};
    const char *s = luaL_checkstring(ls, idx);
    for (int i = 0; MODES[i]; i++) if (!strcmp(MODES[i], s)) return i;
    return luaL_error(ls, "no drawing mode \"%s\"", s);
}
static int format_of(const char *s) {
    int f = 0;
    if (strstr(s, "tex")) f |= MOD_VF_TEX;
    if (strstr(s, "color")) f |= MOD_VF_COLOR;
    if (strstr(s, "light")) f |= MOD_VF_LIGHT;
    if (strstr(s, "normal")) f |= MOD_VF_NORMAL;
    return f;
}

/* draw:draw(mode, format, {x, y, z, [u, v,] [r, g, b, a,] [block, sky,] [nx, ny, nz,] ...}) */
static int l_d_draw(lua_State *ls) {
    ModDrawList *l = need_dl(ls);
    int mode = mode_of(ls, 2), fmt = format_of(luaL_checkstring(ls, 3)), per = mods_draw_vertex_floats(fmt), n, count;
    luaL_checktype(ls, 4, LUA_TTABLE);
    n = (int)lua_objlen(ls, 4);
    count = n / per;
    if (count <= 0) return 0;
    mods_draw_op(l, MOD_OP_DRAW);
    mods_draw_op(l, mode);
    mods_draw_op(l, fmt);
    mods_draw_op(l, count);
    for (int i = 1; i <= count * per; i++) { lua_rawgeti(ls, 4, i); mods_draw_float(l, (float)lua_tonumber(ls, -1)); lua_pop(ls, 1); }
    return 0;
}

static void colored_lines(ModDrawList *l, const float *pts, int count, const float *rgba) {
    mods_draw_op(l, MOD_OP_DRAW);
    mods_draw_op(l, 1);                  /* GL_LINES */
    mods_draw_op(l, MOD_VF_COLOR);
    mods_draw_op(l, count);
    for (int i = 0; i < count; i++) {
        for (int k = 0; k < 3; k++) mods_draw_float(l, pts[i * 3 + k]);
        for (int k = 0; k < 4; k++) mods_draw_float(l, rgba[k]);
    }
}
static void rgba_args(lua_State *ls, int first, float *c) {
    c[0] = (float)luaL_optnumber(ls, first, 1.0);
    c[1] = (float)luaL_optnumber(ls, first + 1, 1.0);
    c[2] = (float)luaL_optnumber(ls, first + 2, 1.0);
    c[3] = (float)luaL_optnumber(ls, first + 3, 1.0);
}

/* draw:line(x0, y0, z0, x1, y1, z1 [, r, g, b, a]) */
static int l_d_line(lua_State *ls) {
    float p[6], c[4];
    for (int i = 0; i < 6; i++) p[i] = (float)luaL_checknumber(ls, 2 + i);
    rgba_args(ls, 8, c);
    colored_lines(need_dl(ls), p, 2, c);
    return 0;
}

/* draw:box(x0, y0, z0, x1, y1, z1 [, r, g, b, a]): the twelve edges, as RenderGlobal.drawSelectionBoundingBox */
static int l_d_box(lua_State *ls) {
    float a[3], b[3], c[4], p[72];
    int n = 0;
    for (int i = 0; i < 3; i++) { a[i] = (float)luaL_checknumber(ls, 2 + i); b[i] = (float)luaL_checknumber(ls, 5 + i); }
    rgba_args(ls, 8, c);
    for (int e = 0; e < 12; e++) {
        /* the edges: 4 along x, 4 along y, 4 along z */
        int axis = e / 4, s1 = e & 1, s2 = (e >> 1) & 1;
        float q0[3], q1[3];
        for (int k = 0; k < 3; k++) { q0[k] = a[k]; q1[k] = a[k]; }
        int o1 = (axis + 1) % 3, o2 = (axis + 2) % 3;
        q0[o1] = q1[o1] = s1 ? b[o1] : a[o1];
        q0[o2] = q1[o2] = s2 ? b[o2] : a[o2];
        q0[axis] = a[axis];
        q1[axis] = b[axis];
        for (int k = 0; k < 3; k++) p[n++] = q0[k];
        for (int k = 0; k < 3; k++) p[n++] = q1[k];
    }
    colored_lines(need_dl(ls), p, 24, c);
    return 0;
}

/* draw:rect(x, y, w, h [, argb]): a filled rectangle, as Gui.drawRect (the HUD's coordinates) */
static int l_d_rect(lua_State *ls) {
    ModDrawList *l = need_dl(ls);
    float x = (float)luaL_checknumber(ls, 2), y = (float)luaL_checknumber(ls, 3);
    float w = (float)luaL_checknumber(ls, 4), h = (float)luaL_checknumber(ls, 5);
    unsigned argb = (unsigned)luaL_optnumber(ls, 6, (lua_Number)0xFFFFFFFFu);
    float c[4] = {((argb >> 16) & 255) / 255.0f, ((argb >> 8) & 255) / 255.0f, (argb & 255) / 255.0f, ((argb >> 24) & 255) / 255.0f};
    float v[4][2] = {{x, y + h}, {x + w, y + h}, {x + w, y}, {x, y}};
    mods_draw_op(l, MOD_OP_DISABLE); mods_draw_op(l, MOD_CAP_TEXTURE);
    mods_draw_op(l, MOD_OP_ENABLE); mods_draw_op(l, MOD_CAP_BLEND);
    mods_draw_op(l, MOD_OP_DRAW);
    mods_draw_op(l, 7);
    mods_draw_op(l, MOD_VF_COLOR);
    mods_draw_op(l, 4);
    for (int i = 0; i < 4; i++) {
        mods_draw_float(l, v[i][0]); mods_draw_float(l, v[i][1]); mods_draw_float(l, 0.0f);
        for (int k = 0; k < 4; k++) mods_draw_float(l, c[k]);
    }
    mods_draw_op(l, MOD_OP_ENABLE); mods_draw_op(l, MOD_CAP_TEXTURE);
    return 0;
}

/* draw:text(s, x, y [, argb, shadow]) */
static int l_d_text(lua_State *ls) {
    ModDrawList *l = need_dl(ls);
    int s = mods_draw_string(l, luaL_checkstring(ls, 2));
    mods_draw_op(l, MOD_OP_TEXT);
    mods_draw_op(l, s);
    mods_draw_op(l, lua_isnone(ls, 6) ? 1 : lua_toboolean(ls, 6));
    mods_draw_op(l, (int)(unsigned)luaL_optnumber(ls, 5, (lua_Number)0xFFFFFFFFu));
    mods_draw_float(l, (float)luaL_checknumber(ls, 3));
    mods_draw_float(l, (float)luaL_checknumber(ls, 4));
    return 0;
}

/* the draw object a callback gets: the methods, and where the camera is (world) or how big the screen is (HUD) */
static void push_draw(int pass, float partial, int width, int height) {
    lua_createtable(L, 0, 6);
    lua_pushnumber(L, partial); lua_setfield(L, -2, "partial");
    if (pass == MOD_PASS_HUD) {
        lua_pushinteger(L, width); lua_setfield(L, -2, "width");
        lua_pushinteger(L, height); lua_setfield(L, -2, "height");
    } else {
        lua_createtable(L, 0, 3);
        lua_pushnumber(L, g_cam[0]); lua_setfield(L, -2, "x");
        lua_pushnumber(L, g_cam[1]); lua_setfield(L, -2, "y");
        lua_pushnumber(L, g_cam[2]); lua_setfield(L, -2, "z");
        lua_setfield(L, -2, "camera");
    }
    reg_get(&K_DRAW_MT);
    lua_setmetatable(L, -2);
}

/* [luagui] a screen's layers (mod_lua_gui.c): a HUD-style draw object recording into out, pushed */
ModDrawList *modlua_draw_begin(ModDrawList *out, float partial, int width, int height) {
    ModDrawList *prev = g_dl;
    g_dl = out;
    push_draw(MOD_PASS_HUD, partial, width, height);
    return prev;
}
void modlua_draw_end(ModDrawList *prev) { g_dl = prev; }

/* [luagui] the world pass's draw object for a RenderWorldLastEvent handler (push_event): what it draws goes into the
 * recording being made, as a sc.render.on("world") callback's does */
void modlua_push_world_draw(float partial) {
    if (g_dl) push_draw(MOD_PASS_WORLD, partial, 0, 0);
    else lua_pushnil(L);
}

static int pass_wanted(int pass) {
    if (pass == MOD_PASS_WORLD && mods_listened(MOD_EV_RENDER_WORLD_LAST)) return 1;   /* [luagui] */
    return pass == MOD_PASS_TILES ? g_remote_tiles > 0 : g_render_count[pass == MOD_PASS_HUD] > 0;
}

/* One pass's callbacks, recorded into out. The caller holds the locks. */
static void record_pass(int pass, float partial, int width, int height, ModDrawList *out) {
    g_dl = out;
    rw_view_pos(g_game.player, partial, &g_cam[0], &g_cam[1], &g_cam[2]);
    if (pass == MOD_PASS_TILES) {
        /* TileEntityRendererDispatcher: every tile of the world being drawn whose type has a render, translated to
         * its corner relative to the camera */
        int n = tiles_of(g_game.world);
        for (int i = 1; i <= n; i++) {
            int x, y, z;
            reg_get(&K_TILE_OBJS);
            lua_rawgeti(L, -2, i);
            lua_rawget(L, -2);
            lua_remove(L, -2);
            if (lua_istable(L, -1)) {
                tile_pos(L, -1, &x, &y, &z);
                mods_draw_op(out, MOD_OP_PUSH);
                mods_draw_op(out, MOD_OP_TRANSLATE);
                mods_draw_float(out, (float)(x - g_cam[0]));
                mods_draw_float(out, (float)(y - g_cam[1]));
                mods_draw_float(out, (float)(z - g_cam[2]));
                push_draw(pass, partial, width, height);
                tile_call(-2, "render", 1, g_game.world);
                mods_draw_op(out, MOD_OP_POP);
            }
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
    } else {
        reg_get(&K_RENDER);
        lua_getfield(L, -1, pass == MOD_PASS_HUD ? "hud" : "world");
        for (int i = 1; lua_istable(L, -1) && i <= (int)lua_objlen(L, -1); i++) {
            const char *mod;
            lua_rawgeti(L, -1, i);
            lua_getfield(L, -1, "mod");
            mod = lua_tostring(L, -1);
            lua_pop(L, 1);
            lua_getfield(L, -1, "fn");
            push_draw(pass, partial, width, height);
            if (mod) run_as(mod, g_game.world, 1, 0); else lua_pop(L, 2);
            lua_pop(L, 1);
        }
        lua_pop(L, 2);
        /* [luagui] RenderWorldLastEvent (ForgeHooksClient.dispatchRenderLast, after the world, before the hand): a
         * bus event whose handlers draw into this recording through e.draw */
        if (pass == MOD_PASS_WORLD && mods_listened(MOD_EV_RENDER_WORLD_LAST)) {
            ModEvent ev;
            memset(&ev, 0, sizeof ev);
            ev.type = MOD_EV_RENDER_WORLD_LAST;
            ev.w = g_game.world;
            ev.f0 = partial;
            mods_fire(&ev);
            g_dl = out;
        }
    }
    g_dl = NULL;
}

/* [luaevents] a Lua dimension's sky, cloud or weather renderer (IRenderHandler.render; mod_lua.c): the function on
 * top of the stack called as mod's code with a world pass's draw object, what it draws recorded into out. The caller
 * holds the locks. */
int modlua_draw_into(const char *mod, ModDrawList *out, float partial) {
    int ok;
    ModDrawList *saved = g_dl;
    g_dl = out;
    if (g_game.player) rw_view_pos(g_game.player, partial, &g_cam[0], &g_cam[1], &g_cam[2]);
    push_draw(MOD_PASS_WORLD, partial, 0, 0);
    ok = run_as(mod, g_game.world, 1, 0);
    g_dl = saved;
    return ok;
}

/* THE FRAME'S RECORDINGS. A drawing callback runs on the client's thread with the tick lock (mods.h, THREADING), and
 * the server's thread holds that lock across each of its ticks: drawn where the pass is, a callback made the frame
 * wait out the rest of whatever tick was running - 12 ms of a Twilight Forest tick's mobs, a whole chunk of its
 * terrain - two or three times a frame. So the passes are recorded together once a frame, before the frame is drawn
 * (lua_draw_frame, from game.c after the ticks), and each pass replays its recording where it is drawn. The frame
 * takes the locks only if it can have them at once: the server between two ticks, or standing aside for the client
 * (a tick event of this frame waited for it). Otherwise each pass draws the last recording it has, moved by however
 * far the camera has moved since (the world and tile passes are recorded relative to the camera); a recording older
 * than PREP_STALE_MAX, or none at all, or one of another world, and the frame waits for the locks as before. So a
 * callback runs at most once a frame, and on a frame that came while the server was ticking it does not run: what it
 * drew last is drawn again. */
#define PREP_STALE_MAX 0.5
static struct { ModDrawList list; double cam[3]; double at; World *w; int dim, frame; } g_prep[3];
/* the client world a recording was made in, a new one at the same address told apart by its dimension */
static int prep_world_is(int p) { return g_prep[p].w == g_game.world && g_prep[p].dim == g_game.world->dimension; }
static int g_prep_frame;              /* lua_draw_frame's count: a pass prepared for this frame has it */

static void lua_draw_frame(void *ctx, int passes, float partial, int width, int height) {
    int want = 0, fresh = 0;
    double now = net_time();
    (void)ctx;
    g_prep_frame++;
    if (!L || !g_game.player || !g_game.world) return;
    for (int p = MOD_PASS_TILES; p <= MOD_PASS_HUD; p++) if ((passes >> p & 1) && pass_wanted(p)) want |= 1 << p;
    if (!want) return;
    if (mods_lock_try()) fresh = 1;
    else {
        for (int p = MOD_PASS_TILES; p <= MOD_PASS_HUD; p++)
            if ((want >> p & 1) && (!prep_world_is(p) || g_prep[p].at == 0.0 || now - g_prep[p].at > PREP_STALE_MAX)) fresh = 1;
        if (fresh) mods_lock();
    }
    for (int p = MOD_PASS_TILES; p <= MOD_PASS_HUD; p++) {
        if (!(want >> p & 1)) continue;
        if (fresh) {
            mods_draw_clear(&g_prep[p].list);
            rw_view_pos(g_game.player, partial, &g_prep[p].cam[0], &g_prep[p].cam[1], &g_prep[p].cam[2]);
            record_pass(p, partial, width, height, &g_prep[p].list);
            g_prep[p].at = now;
            g_prep[p].w = g_game.world;
            g_prep[p].dim = g_game.world->dimension;
        }
        g_prep[p].frame = g_prep_frame;
    }
    if (fresh) mods_unlock();
}

/* a recording appended to out (which holds nothing yet: the strings keep their indices) */
static void append_list(ModDrawList *out, const ModDrawList *l) {
    if (l->nops) memcpy(mods_draw_ops_append(out, l->nops), l->ops, sizeof *l->ops * (size_t)l->nops);
    if (l->nf) memcpy(mods_draw_floats_append(out, l->nf), l->f, sizeof *l->f * (size_t)l->nf);
    for (int i = 0; i < l->nstr; i++) mods_draw_string(out, l->strs[i]);
}

static void lua_draw_pass(void *ctx, int pass, float partial, int width, int height, ModDrawList *out) {
    (void)ctx;
    if (!L || !g_game.player || !g_game.world) return;
    /* nothing to draw in this pass: no lock taken, so no wait for a server tick that holds it */
    if (!pass_wanted(pass)) return;
    if (g_prep[pass].frame == g_prep_frame && prep_world_is(pass)) {
        const ModDrawList *l = &g_prep[pass].list;
        double cam[3];
        if (!l->nops) return;
        if (pass == MOD_PASS_HUD) { append_list(out, l); return; }
        rw_view_pos(g_game.player, partial, &cam[0], &cam[1], &cam[2]);
        if (cam[0] == g_prep[pass].cam[0] && cam[1] == g_prep[pass].cam[1] && cam[2] == g_prep[pass].cam[2]) { append_list(out, l); return; }
        mods_draw_op(out, MOD_OP_PUSH);
        mods_draw_op(out, MOD_OP_TRANSLATE);
        for (int i = 0; i < 3; i++) mods_draw_float(out, (float)(g_prep[pass].cam[i] - cam[i]));
        append_list(out, l);
        mods_draw_op(out, MOD_OP_POP);
        return;
    }
    /* a pass the frame did not prepare (drawn from somewhere other than game.c's frame): recorded where it is */
    mods_lock();
    record_pass(pass, partial, width, height, out);
    mods_unlock();
}

static void draw_hook(void) {
    ModDrawHooks h;
    if (g_draw_hooked) return;
    memset(&h, 0, sizeof h);
    h.pass = lua_draw_pass;
    h.frame = lua_draw_frame;
    mods_draw_hooks(&h);
    g_draw_hooked = 1;
}

/* sc.render.on("world" | "hud", fn(draw)) */
static int l_render_on(lua_State *ls) {
    const char *pass = luaL_checkstring(ls, 1);
    luaL_checktype(ls, 2, LUA_TFUNCTION);
    if (strcmp(pass, "world") && strcmp(pass, "hud")) return luaL_error(ls, "no render pass \"%s\" (world or hud)", pass);
    reg_get(&K_RENDER);
    lua_getfield(ls, -1, pass);
    lua_createtable(ls, 0, 2);
    lua_pushvalue(ls, 2); lua_setfield(ls, -2, "fn");
    lua_pushstring(ls, cur_mod(ls)); lua_setfield(ls, -2, "mod");
    lua_rawseti(ls, -2, (int)lua_objlen(ls, -2) + 1);
    lua_pop(ls, 2);
    g_render_count[strcmp(pass, "hud") == 0]++;
    draw_hook();
    return 0;
}

/* ================================================================== models */

static int g_models_hooked;

/* sc.models.cube{from = {0,0,0}, to = {16,16,16}, texture = "blocks/mod/x" or textures = {north = ..., ...},
 * faces = {"north", ...}} -> a list of quads, as a block model's element with default UVs */
static int l_models_cube(lua_State *ls) {
    /* EnumFaceDirection's corner order per face, with BlockPart.getFaceUvs' default UVs */
    static const int CORNERS[6][4][3] = {   /* 0 = from, 1 = to, per axis */
        {{0, 0, 1}, {0, 0, 0}, {1, 0, 0}, {1, 0, 1}},   /* down */
        {{0, 1, 0}, {0, 1, 1}, {1, 1, 1}, {1, 1, 0}},   /* up */
        {{1, 1, 0}, {1, 0, 0}, {0, 0, 0}, {0, 1, 0}},   /* north */
        {{0, 1, 1}, {0, 0, 1}, {1, 0, 1}, {1, 1, 1}},   /* south */
        {{0, 1, 0}, {0, 0, 0}, {0, 0, 1}, {0, 1, 1}},   /* west */
        {{1, 1, 1}, {1, 0, 1}, {1, 0, 0}, {1, 1, 0}},   /* east */
    };
    float from[3] = {0, 0, 0}, to[3] = {16, 16, 16};
    int n = 0;
    luaL_checktype(ls, 1, LUA_TTABLE);
    for (int k = 0; k < 2; k++) {
        lua_getfield(ls, 1, k ? "to" : "from");
        for (int i = 0; lua_istable(ls, -1) && i < 3; i++) { lua_rawgeti(ls, -1, i + 1); (k ? to : from)[i] = (float)lua_tonumber(ls, -1); lua_pop(ls, 1); }
        lua_pop(ls, 1);
    }
    lua_newtable(ls);
    for (int f = 0; f < 6; f++) {
        const char *tex = NULL;
        float u0, u1, v0, v1;
        lua_getfield(ls, 1, "textures");
        if (lua_istable(ls, -1)) { lua_getfield(ls, -1, FACES[f]); tex = lua_tostring(ls, -1); lua_pop(ls, 1); }
        lua_pop(ls, 1);
        if (!tex) tex = tstr(ls, 1, "texture", NULL);
        if (!tex) continue;
        switch (f) {
        case 0: u0 = from[0]; u1 = to[0]; v0 = 16 - to[2]; v1 = 16 - from[2]; break;
        case 1: u0 = from[0]; u1 = to[0]; v0 = from[2]; v1 = to[2]; break;
        case 2: u0 = 16 - to[0]; u1 = 16 - from[0]; v0 = 16 - to[1]; v1 = 16 - from[1]; break;
        case 3: u0 = from[0]; u1 = to[0]; v0 = 16 - to[1]; v1 = 16 - from[1]; break;
        case 4: u0 = from[2]; u1 = to[2]; v0 = 16 - to[1]; v1 = 16 - from[1]; break;
        default: u0 = 16 - to[2]; u1 = 16 - from[2]; v0 = 16 - to[1]; v1 = 16 - from[1]; break;
        }
        {
            const float uv[4][2] = {{u0, v0}, {u0, v1}, {u1, v1}, {u1, v0}};
            int touches = (f == 0 && from[1] == 0) || (f == 1 && to[1] == 16) || (f == 2 && from[2] == 0) ||
                          (f == 3 && to[2] == 16) || (f == 4 && from[0] == 0) || (f == 5 && to[0] == 16);
            lua_createtable(ls, 0, 4);
            lua_pushstring(ls, tex); lua_setfield(ls, -2, "sprite");
            lua_pushstring(ls, FACES[f]); lua_setfield(ls, -2, "face");
            if (touches) { lua_pushstring(ls, FACES[f]); lua_setfield(ls, -2, "cull"); }
            lua_pushinteger(ls, (int)tnum(ls, 1, "tint", -1)); lua_setfield(ls, -2, "tint");
            lua_createtable(ls, 20, 0);
            for (int v = 0; v < 4; v++) {
                for (int a = 0; a < 3; a++) {
                    lua_pushnumber(ls, (CORNERS[f][v][a] ? to[a] : from[a]) / 16.0);
                    lua_rawseti(ls, -2, v * 5 + a + 1);
                }
                lua_pushnumber(ls, uv[v][0]); lua_rawseti(ls, -2, v * 5 + 4);
                lua_pushnumber(ls, uv[v][1]); lua_rawseti(ls, -2, v * 5 + 5);
            }
            lua_setfield(ls, -2, "vertices");
            lua_rawseti(ls, -2, ++n);
        }
    }
    return 1;
}

/* the quads of the list at idx (nested lists flattened) into out: MODS_QUAD_FLOATS each, and their vertex colours
 * into colors (4 each: a quad's color, one ARGB for all four, or colors, one per vertex - an UnpackedBakedQuad's
 * COLOR element; white and opaque without); the count */
static int quads_of(int idx, float *out, uint32_t *colors, int cap, int *particle) {
    int n = 0;
    idx = idx < 0 ? lua_gettop(L) + idx + 1 : idx;
    /* [luaevents] the reads are raw: the quads are the mod's tables, read outside any protected call */
    if (!lua_istable(L, idx)) return 0;
    (lua_pushliteral(L, "vertices"), lua_rawget(L, idx));
    if (lua_istable(L, -1)) {
        const Sprite *sp;
        const char *name;
        int si, face, cull;
        (lua_pushliteral(L, "sprite"), lua_rawget(L, idx));
        name = lua_tostring(L, -1);
        si = name ? models_find_sprite(name) : -1;
        lua_pop(L, 1);
        sp = si >= 0 ? models_sprite(si) : NULL;
        (lua_pushliteral(L, "face"), lua_rawget(L, idx)); face = face_index(lua_tostring(L, -1)); lua_pop(L, 1);
        (lua_pushliteral(L, "cull"), lua_rawget(L, idx)); cull = face_index(lua_tostring(L, -1)); lua_pop(L, 1);
        if (cap > 0) {
            for (int v = 0; v < 4; v++) {
                for (int a = 0; a < 3; a++) { lua_rawgeti(L, -1, v * 5 + a + 1); out[v * 3 + a] = (float)lua_tonumber(L, -1); lua_pop(L, 1); }
                lua_rawgeti(L, -1, v * 5 + 4);
                float u = (float)lua_tonumber(L, -1) / 16.0f;
                lua_rawgeti(L, -2, v * 5 + 5);
                float w = (float)lua_tonumber(L, -1) / 16.0f;
                lua_pop(L, 2);
                out[12 + v * 2] = sp ? sp->u0 + (sp->u1 - sp->u0) * u : u;
                out[13 + v * 2] = sp ? sp->v0 + (sp->v1 - sp->v0) * w : w;
            }
            out[20] = (float)(face < 0 ? 1 : face);
            (lua_pushliteral(L, "tint"), lua_rawget(L, idx)); out[21] = lua_isnumber(L, -1) ? (float)lua_tonumber(L, -1) : -1.0f; lua_pop(L, 1);
            (lua_pushliteral(L, "shade"), lua_rawget(L, idx)); out[22] = lua_isnil(L, -1) || lua_toboolean(L, -1) ? 1.0f : 0.0f; lua_pop(L, 1);
            out[23] = (float)cull;
            out[24] = (float)si;
            for (int v = 0; v < 4; v++) colors[v] = 0xFFFFFFFFu;
            (lua_pushliteral(L, "color"), lua_rawget(L, idx));
            if (lua_isnumber(L, -1)) for (int v = 0; v < 4; v++) colors[v] = (uint32_t)(int64_t)lua_tonumber(L, -1);
            lua_pop(L, 1);
            (lua_pushliteral(L, "colors"), lua_rawget(L, idx));
            for (int v = 0; lua_istable(L, -1) && v < 4; v++) {
                lua_rawgeti(L, -1, v + 1);
                if (lua_isnumber(L, -1)) colors[v] = (uint32_t)(int64_t)lua_tonumber(L, -1);
                lua_pop(L, 1);
            }
            lua_pop(L, 1);
            if (*particle < 0) *particle = si;
            n = 1;
        }
        lua_pop(L, 1);
        return n;
    }
    lua_pop(L, 1);
    for (int i = 1; i <= (int)lua_objlen(L, idx) && n < cap; i++) {
        lua_rawgeti(L, idx, i);
        n += quads_of(-1, out + n * MODS_QUAD_FLOATS, colors + n * 4, cap - n, particle);
        lua_pop(L, 1);
    }
    return n;
}

#define MAX_LUA_QUADS 512
static float g_quad_buf[MAX_LUA_QUADS * MODS_QUAD_FLOATS];
static uint32_t g_quad_colors[MAX_LUA_QUADS * 4];

/* the model function of the block (def at the top of the stack) for state s, called; the quad count */
static int model_quads(BState s, World *w, int x, int y, int z, int *particle, int *ao) {
    const char *mod;
    int n = 0;
    lua_getfield(L, -1, "mod");
    mod = lua_tostring(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, -1, "ao");
    *ao = lua_isnil(L, -1) || lua_toboolean(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, -1, "fn");
    push_props(L, s);
    if (w) {
        lua_createtable(L, 0, 4);
        lua_pushinteger(L, x); lua_setfield(L, -2, "x");
        lua_pushinteger(L, y); lua_setfield(L, -2, "y");
        lua_pushinteger(L, z); lua_setfield(L, -2, "z");
        lua_pushinteger(L, w->dimension); lua_setfield(L, -2, "dimension");
    } else lua_pushnil(L);
    *particle = -1;
    /* [luaent] Block.getExtendedState: what the model reads beyond the state, as a third argument */
    if (w) modlua_ent_push_extended(s, w, x, y, z);
    else lua_pushnil(L);
    if (mod && run_as(mod, w, 3, 1)) { n = quads_of(-1, g_quad_buf, g_quad_colors, MAX_LUA_QUADS, particle); lua_pop(L, 1); }
    return n;
}

static void mh_sprites(void *ctx) {
    (void)ctx;
    mods_lock();
    reg_get(&K_SPRITES);
    for (int i = 1; i <= (int)lua_objlen(L, -1); i++) {
        lua_rawgeti(L, -1, i);
        if (lua_istable(L, -1)) {
            const char *name, *px;
            size_t len = 0;
            int w, h, frames, ft;
            lua_getfield(L, -1, "name"); name = lua_tostring(L, -1);
            lua_getfield(L, -2, "width"); w = (int)lua_tonumber(L, -1);
            lua_getfield(L, -3, "height"); h = (int)lua_tonumber(L, -1);
            lua_getfield(L, -4, "frames"); frames = lua_isnumber(L, -1) ? (int)lua_tonumber(L, -1) : 1;
            lua_getfield(L, -5, "frametime"); ft = lua_isnumber(L, -1) ? (int)lua_tonumber(L, -1) : 1;
            lua_getfield(L, -6, "pixels"); px = lua_tolstring(L, -1, &len);
            if (name) {
                if (px && w > 0 && h > 0 && frames > 0 && len >= (size_t)w * (size_t)h * 4u * (size_t)frames)
                    mods_models_sprite(name, w, h, frames, ft, (const uint8_t *)px);
                else mods_models_sprite(name, 0, 0, 0, 0, NULL);
            }
            lua_pop(L, 6);
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    mods_unlock();
}

static void mh_bake(void *ctx) {
    (void)ctx;
    mods_lock();
    reg_get(&K_MODELS);
    lua_pushnil(L);
    while (lua_next(L, -2)) {
        const Block *b = block_by_name(lua_tostring(L, -2));
        int dynamic;
        lua_getfield(L, -1, "dynamic");
        dynamic = lua_toboolean(L, -1);
        lua_pop(L, 1);
        if (b && b->id > 0) {
            /* [luaent] every state, by the engine's state index: a block whose actual states are past its metadata
             * picks its model by the state a position has */
            for (int i = 0; i < b->state_count; i++) {
                int particle, ao, n = model_quads(BS_MAKE(b->id, i), NULL, 0, 0, 0, &particle, &ao);
                mods_models_block_state_c(b->id, i, g_quad_buf, n, ao, particle, g_quad_colors);
            }
            for (int m = 0; m < 16; m++) {
                BState ms = b->cls->state_from_meta(b, m);
                if (b->cls->meta_from_state(b, ms) == m) mods_models_block_meta(b->id, m, BS_INDEX(ms), dynamic);
            }
            mods_models_block_by_index(b->id);
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    mods_unlock();
}

static void mh_resolve(void *ctx, World *w, int x, int y, int z) {
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    s = b->cls->actual_state(b, s, w, x, y, z);   /* [luaent] getActualState, as BlockRendererDispatcher asks it */
    (void)ctx;
    if (!b->name || !strchr(b->name, ':')) return;     /* only mod blocks have Lua models */
    mods_lock();
    reg_get(&K_MODELS);
    lua_getfield(L, -1, b->name);
    if (lua_istable(L, -1)) {
        int dyn;
        lua_getfield(L, -1, "dynamic");
        dyn = lua_toboolean(L, -1);
        lua_pop(L, 1);
        if (dyn) {
            int particle, ao, n = model_quads(s, w, x, y, z, &particle, &ao);
            mods_models_position_c(x, y, z, g_quad_buf, n, ao, particle, g_quad_colors);
        }
    }
    lua_pop(L, 2);
    mods_unlock();
}

static void models_hook(void) {
    ModModelHooks h;
    if (g_models_hooked) return;
    memset(&h, 0, sizeof h);
    h.sprites = mh_sprites;
    h.bake = mh_bake;
    h.resolve = mh_resolve;
    mods_models_hooks(&h);
    g_models_hooked = 1;
}

/* sc.models.sprite(name [, {width, height, pixels = RGBA string, frames, frametime}]): into the block atlas */
static int l_models_sprite(lua_State *ls) {
    const char *name = luaL_checkstring(ls, 1);
    reg_get(&K_SPRITES);
    lua_createtable(ls, 0, 6);
    lua_pushstring(ls, name); lua_setfield(ls, -2, "name");
    if (lua_istable(ls, 2)) {
        static const char *const F[] = {"width", "height", "pixels", "frames", "frametime"};
        for (int i = 0; i < 5; i++) { lua_getfield(ls, 2, F[i]); lua_setfield(ls, -2, F[i]); }
    }
    lua_rawseti(ls, -2, (int)lua_objlen(ls, -2) + 1);
    lua_pop(ls, 1);
    models_hook();
    return 0;
}

/* sc.models.block("mod:block", fn(state [, pos]) -> quads [, {dynamic = true, ao = false, textures = {...}}]) */
static int l_models_block(lua_State *ls) {
    char name[160];
    full_name(ls, luaL_checkstring(ls, 1), name, sizeof name);
    luaL_checktype(ls, 2, LUA_TFUNCTION);
    reg_get(&K_MODELS);
    lua_createtable(ls, 0, 4);
    lua_pushvalue(ls, 2); lua_setfield(ls, -2, "fn");
    lua_pushstring(ls, cur_mod(ls)); lua_setfield(ls, -2, "mod");
    lua_pushboolean(ls, lua_istable(ls, 3) && tbool(ls, 3, "dynamic", 0)); lua_setfield(ls, -2, "dynamic");
    lua_pushboolean(ls, !lua_istable(ls, 3) || tbool(ls, 3, "ao", 1)); lua_setfield(ls, -2, "ao");
    lua_setfield(ls, -2, name);
    lua_pop(ls, 1);
    /* the textures the model uses must be in the atlas */
    if (lua_istable(ls, 3)) {
        lua_getfield(ls, 3, "textures");
        for (int i = 1; lua_istable(ls, -1) && i <= (int)lua_objlen(ls, -1); i++) {
            lua_pushcfunction(ls, l_models_sprite);
            lua_rawgeti(ls, -2, i);
            lua_call(ls, 1, 0);
        }
        lua_pop(ls, 1);
    }
    models_hook();
    return 0;
}

/* ================================================================== named channels */

static void lua_channel_rx(void *ctx, const char *channel, int to_server, int player_eid, const char *player,
                           const uint8_t *data, size_t len) {
    World *w = NULL;
    (void)ctx; (void)player_eid;
    if (!L) return;
    mods_lock();
    if (to_server) {
        ServerPlayer *sp = player ? sv_player_by_name(player) : NULL;
        w = sp && sp->p ? sp->p->e.world : world_for(0);
    } else w = g_game.world;
    reg_get(&K_CHANNELS);
    lua_getfield(L, -1, channel);
    for (int i = 1; lua_istable(L, -1) && i <= (int)lua_objlen(L, -1); i++) {
        const char *mod;
        lua_rawgeti(L, -1, i);
        lua_getfield(L, -1, "mod");
        mod = lua_tostring(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, -1, "fn");
        lua_createtable(L, 0, 4);
        lua_pushlstring(L, (const char *)data, len); lua_setfield(L, -2, "data");
        lua_pushstring(L, channel); lua_setfield(L, -2, "channel");
        lua_pushboolean(L, !to_server); lua_setfield(L, -2, "remote");
        if (player) { lua_pushstring(L, player); lua_setfield(L, -2, "player"); }
        if (mod) run_as(mod, w, 1, 0); else lua_pop(L, 2);
        lua_pop(L, 1);
    }
    lua_pop(L, 2);
    mods_unlock();
}

static const char *channel_name(lua_State *ls) {
    const char *n;
    luaL_checktype(ls, 1, LUA_TTABLE);
    lua_getfield(ls, 1, "name");
    n = lua_tostring(ls, -1);
    lua_pop(ls, 1);
    return n ? n : "";
}

/* ch:on(fn(msg)): msg = {data, channel, remote, player (on the server)} */
static int l_ch_on(lua_State *ls) {
    const char *name = channel_name(ls);
    luaL_checktype(ls, 2, LUA_TFUNCTION);
    reg_get(&K_CHANNELS);
    lua_getfield(ls, -1, name);
    lua_createtable(ls, 0, 2);
    lua_pushvalue(ls, 2); lua_setfield(ls, -2, "fn");
    lua_pushstring(ls, cur_mod(ls)); lua_setfield(ls, -2, "mod");
    lua_rawseti(ls, -2, (int)lua_objlen(ls, -2) + 1);
    lua_pop(ls, 2);
    return 0;
}

static int send_target(lua_State *ls, ModNetTarget *t, int data_idx) {
    size_t len;
    const char *data = luaL_checklstring(ls, data_idx, &len);
    lua_pushinteger(ls, mods_channel_send(channel_name(ls), t, (const uint8_t *)data, len));
    return 1;
}

static int l_ch_send_to_server(lua_State *ls) {
    size_t len;
    const char *data = luaL_checklstring(ls, 2, &len);
    lua_pushboolean(ls, mods_channel_send_to_server(channel_name(ls), (const uint8_t *)data, len));
    return 1;
}
static int l_ch_send_all(lua_State *ls) { ModNetTarget t; memset(&t, 0, sizeof t); t.kind = MOD_NET_ALL; return send_target(ls, &t, 2); }
static int l_ch_send_to(lua_State *ls) {
    ModNetTarget t;
    ServerPlayer *sp = server_is_running() ? sv_player_by_name(luaL_checkstring(ls, 2)) : NULL;
    if (!sp || !sp->p) return luaL_error(ls, "no player called \"%s\" on this server", lua_tostring(ls, 2));
    memset(&t, 0, sizeof t);
    t.kind = MOD_NET_PLAYER;
    t.player_eid = sp->p->e.id;
    return send_target(ls, &t, 3);
}
static int l_ch_send_dimension(lua_State *ls) {
    ModNetTarget t;
    memset(&t, 0, sizeof t);
    t.kind = MOD_NET_DIMENSION;
    t.dimension = (int)luaL_checknumber(ls, 2);
    return send_target(ls, &t, 3);
}
/* ch:send_around(dim, x, y, z, range, data) */
static int l_ch_send_around(lua_State *ls) {
    ModNetTarget t;
    memset(&t, 0, sizeof t);
    t.kind = MOD_NET_AROUND;
    t.dimension = (int)luaL_checknumber(ls, 2);
    t.x = luaL_checknumber(ls, 3); t.y = luaL_checknumber(ls, 4); t.z = luaL_checknumber(ls, 5);
    t.range = luaL_checknumber(ls, 6);
    return send_target(ls, &t, 7);
}
/* ch:send_tracking(dim, x, y, z, data): every player who has that point's chunk loaded */
static int l_ch_send_tracking(lua_State *ls) {
    ModNetTarget t;
    memset(&t, 0, sizeof t);
    t.kind = MOD_NET_TRACKING_POINT;
    t.dimension = (int)luaL_checknumber(ls, 2);
    t.x = luaL_checknumber(ls, 3); t.y = luaL_checknumber(ls, 4); t.z = luaL_checknumber(ls, 5);
    return send_target(ls, &t, 6);
}
/* ch:send_tracking_entity(dim, entity_id, data) */
static int l_ch_send_tracking_entity(lua_State *ls) {
    ModNetTarget t;
    memset(&t, 0, sizeof t);
    t.kind = MOD_NET_TRACKING_ENTITY;
    t.dimension = (int)luaL_checknumber(ls, 2);
    t.entity_id = (int)luaL_checknumber(ls, 3);
    return send_target(ls, &t, 4);
}

/* sc.net.channel(name) -> the channel; the first call opens it (FML's newChannel), later ones share it */
static int l_net_channel(lua_State *ls) {
    const char *name = luaL_checkstring(ls, 1), *err = NULL;
    reg_get(&K_CHANNELS);
    lua_getfield(ls, -1, name);
    if (lua_isnil(ls, -1)) {
        lua_pop(ls, 1);
        if (!mods_channel_open(name, lua_channel_rx, NULL, &err)) return luaL_error(ls, "channel \"%s\": %s", name, err ? err : "refused");
        lua_newtable(ls);
        lua_setfield(ls, -2, name);
    } else lua_pop(ls, 1);
    lua_pop(ls, 1);
    lua_createtable(ls, 0, 1);
    lua_pushstring(ls, name); lua_setfield(ls, -2, "name");
    reg_get(&K_CHANNEL_MT);
    lua_setmetatable(ls, -2);
    return 1;
}

/* ================================================================== chunk generators */

static uint16_t *g_primer;
static uint8_t *g_biomes;
/* a few block names' legacy values, by the (interned) string pointer and properties-less */
static const char *g_cache_name[8];
static uint16_t g_cache_val[8];
static int g_cache_next;

static uint16_t legacy_of(lua_State *ls, int name_idx, int props_idx) {
    const char *name = luaL_checkstring(ls, name_idx), *bad;
    const Block *b;
    BState s;
    int id = 0, meta;
    if (!props_idx) for (int i = 0; i < 8; i++) if (g_cache_name[i] == name) return g_cache_val[i];
    b = block_by_name(name);
    if (!b) { luaL_error(ls, "no such block \"%s\"", name); return 0; }
    s = props_idx ? with_props(ls, b->default_state, props_idx, &bad) : b->default_state;
    meta = block_state_to_legacy(s, &id);
    if (!props_idx) { g_cache_name[g_cache_next] = name; g_cache_val[g_cache_next] = (uint16_t)((id << 4) | meta); g_cache_next = (g_cache_next + 1) & 7; }
    return (uint16_t)((id << 4) | (meta & 15));
}

static uint16_t *need_primer(lua_State *ls) {
    if (!g_primer) luaL_error(ls, "a chunk is only there while its generate runs");
    return g_primer;
}
#define PIDX(x, y, z) (((x) & 15) << 12 | ((z) & 15) << 8 | ((y) & 255))

/* chunk:set(x, y, z, block [, props]) - chunk-local x, z */
static int l_chunk_set(lua_State *ls) {
    uint16_t *p = need_primer(ls);
    int x = (int)luaL_checknumber(ls, 2), y = (int)luaL_checknumber(ls, 3), z = (int)luaL_checknumber(ls, 4);
    uint16_t v = legacy_of(ls, 5, lua_istable(ls, 6) ? 6 : 0);
    if (x >= 0 && x < 16 && z >= 0 && z < 16 && y >= 0 && y < 256) p[PIDX(x, y, z)] = v;
    return 0;
}
static int l_chunk_get(lua_State *ls) {
    uint16_t *p = need_primer(ls);
    int x = (int)luaL_checknumber(ls, 2), y = (int)luaL_checknumber(ls, 3), z = (int)luaL_checknumber(ls, 4);
    uint16_t v = x >= 0 && x < 16 && z >= 0 && z < 16 && y >= 0 && y < 256 ? p[PIDX(x, y, z)] : 0;
    push_block_name(ls, block_by_id(v >> 4));
    lua_pushinteger(ls, v & 15);
    return 2;
}
/* chunk:fill(x0, y0, z0, x1, y1, z1, block [, props]) */
static int l_chunk_fill(lua_State *ls) {
    uint16_t *p = need_primer(ls);
    int a[6];
    uint16_t v;
    for (int i = 0; i < 6; i++) a[i] = (int)luaL_checknumber(ls, 2 + i);
    v = legacy_of(ls, 8, lua_istable(ls, 9) ? 9 : 0);
    for (int x = a[0] < 0 ? 0 : a[0]; x <= a[3] && x < 16; x++)
        for (int z = a[2] < 0 ? 0 : a[2]; z <= a[5] && z < 16; z++)
            for (int y = a[1] < 0 ? 0 : a[1]; y <= a[4] && y < 256; y++) p[PIDX(x, y, z)] = v;
    return 0;
}
/* chunk:biome(x, z [, id]) -> the biome id */
static int l_chunk_biome(lua_State *ls) {
    int x = (int)luaL_checknumber(ls, 2) & 15, z = (int)luaL_checknumber(ls, 3) & 15;
    need_primer(ls);
    if (lua_isnumber(ls, 4)) g_biomes[x + z * 16] = (uint8_t)lua_tonumber(ls, 4);
    lua_pushinteger(ls, g_biomes[x + z * 16]);
    return 1;
}
/* chunk:height(x, z) -> the highest y with a block, or -1 */
static int l_chunk_height(lua_State *ls) {
    uint16_t *p = need_primer(ls);
    int x = (int)luaL_checknumber(ls, 2) & 15, z = (int)luaL_checknumber(ls, 3) & 15;
    for (int y = 255; y >= 0; y--) if (p[PIDX(x, y, z)]) { lua_pushinteger(ls, y); return 1; }
    lua_pushinteger(ls, -1);
    return 1;
}

static int gen_fn(const char *name, const char *field, const char **mod) {
    reg_get(&K_GENS);
    lua_getfield(L, -1, name);
    lua_remove(L, -2);
    if (!lua_istable(L, -1)) { lua_pop(L, 1); return 0; }
    lua_getfield(L, -1, "mod");
    *mod = lua_tostring(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, -1, field);
    lua_remove(L, -2);
    if (!lua_isfunction(L, -1) || !*mod) { lua_pop(L, 1); return 0; }
    return 1;
}

static int lg_generate(void *ctx, const char *name, World *w, int cx, int cz, uint16_t *primer, uint8_t *biomes) {
    const char *mod;
    int ok;
    (void)ctx;
    if (!L || !gen_fn(name, "generate", &mod)) return 0;
    lua_createtable(L, 0, 4);
    lua_pushinteger(L, cx); lua_setfield(L, -2, "x");
    lua_pushinteger(L, cz); lua_setfield(L, -2, "z");
    lua_pushinteger(L, w ? w->dimension : 0); lua_setfield(L, -2, "dimension");
    lua_pushnumber(L, w ? (lua_Number)w->info.seed : 0); lua_setfield(L, -2, "seed");
    /* [luasys] the seed exactly, as its halves (a Lua number is exact only to 2^53) */
    lua_pushnumber(L, w ? (lua_Number)(int32_t)(uint32_t)((uint64_t)w->info.seed >> 32) : 0); lua_setfield(L, -2, "seed_hi");
    lua_pushnumber(L, w ? (lua_Number)(uint32_t)(uint64_t)w->info.seed : 0); lua_setfield(L, -2, "seed_lo");
    reg_get(&K_CHUNK_MT);
    lua_setmetatable(L, -2);
    g_primer = primer;
    g_biomes = biomes;
    ok = run_as(mod, w, 1, 0);
    g_primer = NULL;
    g_biomes = NULL;
    return ok;
}

static void lg_populate(void *ctx, const char *name, World *w, int cx, int cz) {
    const char *mod;
    (void)ctx;
    if (!L || !gen_fn(name, "populate", &mod)) return;
    lua_createtable(L, 0, 4);
    lua_pushinteger(L, cx); lua_setfield(L, -2, "x");
    lua_pushinteger(L, cz); lua_setfield(L, -2, "z");
    lua_pushinteger(L, w ? w->dimension : 0); lua_setfield(L, -2, "dimension");
    lua_pushnumber(L, w ? (lua_Number)w->info.seed : 0); lua_setfield(L, -2, "seed");
    /* [luasys] the seed exactly, as its halves (a Lua number is exact only to 2^53) */
    lua_pushnumber(L, w ? (lua_Number)(int32_t)(uint32_t)((uint64_t)w->info.seed >> 32) : 0); lua_setfield(L, -2, "seed_hi");
    lua_pushnumber(L, w ? (lua_Number)(uint32_t)(uint64_t)w->info.seed : 0); lua_setfield(L, -2, "seed_lo");
    run_as(mod, w, 1, 0);
}

/* sc.worldgen.generator(name, {generate = fn(chunk), populate = fn(ctx)}) -> its full name, for a dimension's
 * chunk_generator */
static int l_worldgen_generator(lua_State *ls) {
    char name[96];
    ModChunkGenHooks h;
    full_name(ls, luaL_checkstring(ls, 1), name, sizeof name);
    luaL_checktype(ls, 2, LUA_TTABLE);
    memset(&h, 0, sizeof h);
    h.generate = lg_generate;
    h.populate = lg_populate;
    if (!mods_chunk_generator(name, &h)) return luaL_error(ls, "chunk generator \"%s\" is taken (or there are too many)", name);
    reg_get(&K_GENS);
    lua_createtable(ls, 0, 3);
    lua_getfield(ls, 2, "generate"); lua_setfield(ls, -2, "generate");
    lua_getfield(ls, 2, "populate"); lua_setfield(ls, -2, "populate");
    lua_pushstring(ls, cur_mod(ls)); lua_setfield(ls, -2, "mod");
    lua_setfield(ls, -2, name);
    lua_pop(ls, 1);
    lua_pushstring(ls, name);
    return 1;
}

/* ================================================================== coremods */

static int g_core_phase;

void modlua_core_phase(int on) { g_core_phase = on; }
int modlua_core_phase_open(void) { return g_core_phase; }   /* [luaevents] mod_lua.c sandbox_view */

/* sc.core.transform(fn(modid, file, source) -> source): every later mod's Lua passes through it as it loads */
static int l_core_transform(lua_State *ls) {
    luaL_checktype(ls, 1, LUA_TFUNCTION);
    if (!g_core_phase) return luaL_error(ls, "sc.core is only open to a coremod, while it loads");
    reg_get(&K_CORE_SRC);
    lua_createtable(ls, 0, 2);
    lua_pushvalue(ls, 1); lua_setfield(ls, -2, "fn");
    lua_pushstring(ls, cur_mod(ls)); lua_setfield(ls, -2, "mod");
    lua_rawseti(ls, -2, (int)lua_objlen(ls, -2) + 1);
    lua_pop(ls, 1);
    return 0;
}

uint8_t *modlua_transform_source(const char *mod_id, const char *file, const uint8_t *src, size_t len, size_t *out_len) {
    uint8_t *out = NULL;
    int n;
    if (!L) return NULL;
    reg_get(&K_CORE_SRC);
    n = (int)lua_objlen(L, -1);
    if (!n) { lua_pop(L, 1); return NULL; }
    lua_pushlstring(L, (const char *)src, len);          /* the current source */
    for (int i = 1; i <= n; i++) {
        const char *mod;
        lua_rawgeti(L, -2, i);
        lua_getfield(L, -1, "mod");
        mod = lua_tostring(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, -1, "fn");
        lua_remove(L, -2);
        lua_pushstring(L, mod_id);
        lua_pushstring(L, file);
        lua_pushvalue(L, -4);
        if (mod && run_as(mod, NULL, 3, 1)) {
            if (lua_isstring(L, -1)) lua_replace(L, -2);
            else lua_pop(L, 1);
        }
    }
    {
        size_t n2;
        const char *s = lua_tolstring(L, -1, &n2);
        out = xmalloc(n2 + 1);
        memcpy(out, s, n2);
        out[n2] = 0;
        *out_len = n2;
    }
    lua_pop(L, 2);
    return out;
}

/* ================================================================== install */

static void set_fns(lua_State *ls, const luaL_Reg *r) { for (; r->name; r++) { lua_pushcfunction(ls, r->func); lua_setfield(ls, -2, r->name); } }

/* a metatable whose __index is a table of these methods */
static void make_mt(const char *key, const luaL_Reg *methods) {
    lua_newtable(L);
    lua_newtable(L);
    set_fns(L, methods);
    lua_setfield(L, -2, "__index");
    reg_set(key);
}

/* sc.<table>, created when missing */
static void sc_table(const char *name) {
    lua_getfield(L, -1, name);
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_setfield(L, -3, name);
    }
}

/* ---------------------------------------------------------------- sc.json
 * What Forge mods have in Gson, for the Lua mods: a loot table (LootTableLoadEvent), a mod's own data files. decode
 * makes tables of JSON's objects and arrays (null is nil); encode writes a table whose keys are 1..n as an array and
 * any other as an object. */

static void push_jval(lua_State *ls, const JVal *v) {
    if (!v) { lua_pushnil(ls); return; }
    switch (v->type) {
    case J_BOOL: lua_pushboolean(ls, v->boolean); break;
    case J_NUM: lua_pushnumber(ls, v->num); break;
    case J_STR: lua_pushstring(ls, v->str ? v->str : ""); break;
    case J_ARR:
        lua_createtable(ls, v->count, 0);
        for (int i = 0; i < v->count; i++) { push_jval(ls, v->items[i]); lua_rawseti(ls, -2, i + 1); }
        break;
    case J_OBJ:
        lua_createtable(ls, 0, v->count);
        for (int i = 0; i < v->count; i++) {
            if (!v->keys[i]) continue;
            push_jval(ls, v->items[i]);
            lua_setfield(ls, -2, v->keys[i]);
        }
        break;
    default: lua_pushnil(ls); break;
    }
}

static int l_json_decode(lua_State *ls) {
    JVal *v = json_parse(luaL_checkstring(ls, 1));
    if (!v) { lua_pushnil(ls); lua_pushliteral(ls, "not JSON"); return 2; }
    push_jval(ls, v);
    json_free(v);
    return 1;
}

static void json_str_out(Buf *b, const char *s, size_t n) {
    buf_push(b, "\"", 1);
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        char esc[8];
        if (c == '"' || c == '\\') { esc[0] = '\\'; esc[1] = (char)c; buf_push(b, esc, 2); }
        else if (c == '\n') buf_push(b, "\\n", 2);
        else if (c == '\r') buf_push(b, "\\r", 2);
        else if (c == '\t') buf_push(b, "\\t", 2);
        else if (c < 0x20) { snprintf(esc, sizeof esc, "\\u%04x", c); buf_push(b, esc, 6); }
        else buf_push(b, &s[i], 1);
    }
    buf_push(b, "\"", 1);
}

static int json_out(lua_State *ls, Buf *b, int idx, int depth) {
    char num[64];
    if (depth > 64) return 0;
    switch (lua_type(ls, idx)) {
    case LUA_TNIL: buf_push(b, "null", 4); return 1;
    case LUA_TBOOLEAN: if (lua_toboolean(ls, idx)) buf_push(b, "true", 4); else buf_push(b, "false", 5); return 1;
    case LUA_TNUMBER: {
        double d = lua_tonumber(ls, idx);
        if (d != d || d > 1e300 || d < -1e300) { buf_push(b, "null", 4); return 1; }
        if (d == floor(d) && fabs(d) < 1e15) snprintf(num, sizeof num, "%.0f", d);
        else snprintf(num, sizeof num, "%.17g", d);
        buf_push(b, num, strlen(num));
        return 1;
    }
    case LUA_TSTRING: { size_t n; const char *s = lua_tolstring(ls, idx, &n); json_str_out(b, s, n); return 1; }
    case LUA_TTABLE: {
        int t = idx < 0 ? lua_gettop(ls) + idx + 1 : idx;
        int n = (int)lua_objlen(ls, t), keys = 0;
        lua_pushnil(ls);
        while (lua_next(ls, t)) { keys++; lua_pop(ls, 1); }
        if (n > 0 && keys == n) {
            buf_push(b, "[", 1);
            for (int i = 1; i <= n; i++) {
                if (i > 1) buf_push(b, ",", 1);
                lua_rawgeti(ls, t, i);
                int ok = json_out(ls, b, -1, depth + 1);
                lua_pop(ls, 1);
                if (!ok) return 0;
            }
            buf_push(b, "]", 1);
            return 1;
        }
        buf_push(b, "{", 1);
        int first = 1;
        lua_pushnil(ls);
        while (lua_next(ls, t)) {
            if (lua_type(ls, -2) == LUA_TSTRING || lua_type(ls, -2) == LUA_TNUMBER) {
                if (!first) buf_push(b, ",", 1);
                first = 0;
                lua_pushvalue(ls, -2);
                size_t kn;
                const char *k = lua_tolstring(ls, -1, &kn);
                json_str_out(b, k, kn);
                lua_pop(ls, 1);
                buf_push(b, ":", 1);
                if (!json_out(ls, b, -1, depth + 1)) { lua_pop(ls, 2); return 0; }
            }
            lua_pop(ls, 1);
        }
        buf_push(b, "}", 1);
        return 1;
    }
    default: return 0;
    }
}

static int l_json_encode(lua_State *ls) {
    Buf b = {0};
    luaL_checkany(ls, 1);
    if (!json_out(ls, &b, 1, 0)) { buf_free(&b); return luaL_error(ls, "sc.json.encode: a value JSON cannot hold (a function, or a table nested too deep)"); }
    lua_pushlstring(ls, b.data ? (const char *)b.data : "", b.len);
    buf_free(&b);
    return 1;
}

void modlua_ext_open(void) {
    static const luaL_Reg TILE_M[] = {{"mark_dirty", l_tile_mark_dirty}, {"sync", l_tile_sync}, {NULL, NULL}};
    static const luaL_Reg CH_M[] = {
        {"on", l_ch_on}, {"send_to_server", l_ch_send_to_server}, {"send_to", l_ch_send_to}, {"send_all", l_ch_send_all},
        {"send_dimension", l_ch_send_dimension}, {"send_around", l_ch_send_around}, {"send_tracking", l_ch_send_tracking},
        {"send_tracking_entity", l_ch_send_tracking_entity}, {NULL, NULL}};
    static const luaL_Reg KEY_M[] = {{"is_down", l_key_is_down}, {"pressed", l_key_pressed}, {"code", l_key_code}, {"set_code", l_key_set_code}, {NULL, NULL}};
    static const luaL_Reg DRAW_M[] = {
        {"push", l_d_push}, {"pop", l_d_pop}, {"translate", l_d_translate}, {"rotate", l_d_rotate}, {"scale", l_d_scale},
        {"color", l_d_color}, {"bind", l_d_bind}, {"enable", l_d_enable}, {"disable", l_d_disable},
        {"depth_mask", l_d_depth_mask}, {"blend_func", l_d_blend_func}, {"line_width", l_d_line_width},
        {"lightmap", l_d_lightmap}, {"light", l_d_light}, {"blend_func_separate", l_d_blend_func_separate},
        {"draw", l_d_draw}, {"line", l_d_line}, {"box", l_d_box}, {"rect", l_d_rect}, {"text", l_d_text}, {NULL, NULL}};
    static const luaL_Reg CHUNK_M[] = {{"set", l_chunk_set}, {"get", l_chunk_get}, {"fill", l_chunk_fill}, {"biome", l_chunk_biome}, {"height", l_chunk_height}, {NULL, NULL}};
    static const luaL_Reg WORLD_F[] = {{"get_state", l_get_state}, {"set_state", l_set_state}, {"get_property", l_get_property}, {"set_property", l_set_property}, {NULL, NULL}};
    static const luaL_Reg BLOCKS_F[] = {{"schedule", l_schedule_block}, {"properties", l_block_properties}, {NULL, NULL}};
    static const luaL_Reg TILES_F[] = {{"register", l_tiles_register}, {"get", l_tiles_get}, {NULL, NULL}};
    static const luaL_Reg CAPS_F[] = {{"register", l_cap_register}, {"get", l_cap_get}, {"has", l_cap_has}, {"remove", l_cap_remove}, {NULL, NULL}};
    static const luaL_Reg KEYS_F[] = {{"register", l_keys_register}, {NULL, NULL}};
    static const luaL_Reg RENDER_F[] = {{"on", l_render_on}, {NULL, NULL}};
    static const luaL_Reg MODELS_F[] = {{"sprite", l_models_sprite}, {"cube", l_models_cube}, {"block", l_models_block}, {NULL, NULL}};
    static const luaL_Reg CORE_F[] = {{"transform", l_core_transform}, {NULL, NULL}};
    ModBlockHooks bh;

    lua_newtable(L); reg_set(&K_BLOCKS);
    lua_newtable(L); reg_set(&K_TILES);
    lua_newtable(L); reg_set(&K_TILE_OBJS);
    lua_newtable(L); reg_set(&K_CHANNELS);
    lua_newtable(L); reg_set(&K_GENS);
    lua_newtable(L); reg_set(&K_CAP_DEFS);
    lua_newtable(L); reg_set(&K_CAP_DATA);
    lua_newtable(L); reg_set(&K_MODELS);
    lua_newtable(L); reg_set(&K_SPRITES);
    lua_newtable(L); reg_set(&K_CORE_SRC);
    lua_createtable(L, 0, 2);
    lua_newtable(L); lua_setfield(L, -2, "world");
    lua_newtable(L); lua_setfield(L, -2, "hud");
    reg_set(&K_RENDER);
    make_mt(&K_TILE_MT, TILE_M);
    make_mt(&K_CHANNEL_MT, CH_M);
    make_mt(&K_KEY_MT, KEY_M);
    make_mt(&K_DRAW_MT, DRAW_M);
    make_mt(&K_CHUNK_MT, CHUNK_M);

    lua_getglobal(L, "sc");
    sc_table("world"); set_fns(L, WORLD_F); lua_pop(L, 1);
    sc_table("blocks"); set_fns(L, BLOCKS_F); lua_pop(L, 1);
    sc_table("tiles"); set_fns(L, TILES_F); lua_pop(L, 1);
    sc_table("capabilities"); set_fns(L, CAPS_F); lua_pop(L, 1);
    sc_table("keys"); set_fns(L, KEYS_F); lua_pop(L, 1);
    sc_table("render"); set_fns(L, RENDER_F); lua_pop(L, 1);
    sc_table("models"); set_fns(L, MODELS_F); lua_pop(L, 1);
    sc_table("core"); set_fns(L, CORE_F); lua_pop(L, 1);
    sc_table("json"); lua_pushcfunction(L, l_json_decode); lua_setfield(L, -2, "decode");
    lua_pushcfunction(L, l_json_encode); lua_setfield(L, -2, "encode"); lua_pop(L, 1);
    sc_table("net"); lua_pushcfunction(L, l_net_channel); lua_setfield(L, -2, "channel"); lua_pop(L, 1);
    sc_table("worldgen"); lua_pushcfunction(L, l_worldgen_generator); lua_setfield(L, -2, "generator"); lua_pop(L, 1);
    lua_pushinteger(L, 3);
    lua_setfield(L, -2, "api_version");
    lua_pop(L, 1);

    memset(&bh, 0, sizeof bh);
    bh.placement = lb_placement;
    bh.placed_by = lb_placed_by;
    bh.activated = lb_activated;
    bh.clicked = lb_clicked;
    bh.neighbor = lb_neighbor;
    bh.tick = lb_tick;
    bh.entity = lb_entity;
    bh.added = lb_added;
    bh.broken = lb_broken;
    bh.power = lb_power;
    modlua_ent_open(&bh);   /* [luaent] the third part of the API (mod_lua_ent.c), and its block hooks */
    mods_block_hooks(0, &bh);
    mods_listen(MOD_EV_WORLD_LOAD, MOD_PRIO_HIGHEST, 1, cap_world_listener, NULL);
    mods_listen(MOD_EV_WORLD_SAVE, MOD_PRIO_LOWEST, 1, cap_world_listener, NULL);
    mods_listen(MOD_EV_WORLD_UNLOAD, MOD_PRIO_LOWEST, 1, cap_world_listener, NULL);
    modlua_sys_open();   /* [luasys] the fourth part of the API (mod_lua_sys.c) */
}

void modlua_ext_lifecycle(const char *phase) {
    modlua_ent_lifecycle(phase);   /* [luaent] */
    modlua_sys_lifecycle(phase);   /* [luasys] */
    /* by "ready" the registries are frozen and the mods' blocks have their ids ("init" runs before the blocks are
     * registered): the tiles' blocks are known; tile types with a render draw */
    if (!strcmp(phase, "ready")) {
        tiles_resolve();
        for (int i = 0; i < g_tile_count; i++) {
            if (!tile_def(g_tile_ids[i])) continue;
            lua_getfield(L, -1, "render");
            if (lua_isfunction(L, -1)) draw_hook();
            lua_pop(L, 2);
        }
    }
}

void modlua_ext_close(void) {
    modlua_sys_close();   /* [luasys] */
    modlua_ent_close();   /* [luaent] */
    g_tile_count = 0;
    g_tile_provider = -1;
    memset(g_tile_of_block, 0, sizeof g_tile_of_block);
    g_dl = NULL;
    g_draw_hooked = 0;
    for (int p = 0; p < 3; p++) { mods_draw_free(&g_prep[p].list); memset(&g_prep[p], 0, sizeof g_prep[p]); }
    g_render_count[0] = g_render_count[1] = 0;
    g_remote_tiles = 0;
    g_models_hooked = 0;
    g_core_phase = 0;
    for (int i = 0; i < 8; i++) g_cache_name[i] = NULL;
}

/* ================================================================== [luaent] what mod_lua_ent.c shares of this file */
int  modlua_run_as(const char *mod, World *w, int nargs, int nres) { return run_as(mod, w, nargs, nres); }
void modlua_push_nbt(lua_State *ls, const Nbt *t) { push_nbt(ls, t); }
Nbt *modlua_to_nbt(lua_State *ls, int idx, const char *name) { return to_nbt(ls, idx, name, 0); }
void modlua_push_props(lua_State *ls, BState s) { push_props(ls, s); }
BState modlua_with_props(lua_State *ls, BState base, int idx, const char **bad) { return with_props(ls, base, idx, bad); }
void modlua_push_block_ctx(World *w, int x, int y, int z, BState s) { push_block_ctx(w, x, y, z, s); }
int  modlua_block_field(const ModBlockDef *d, const char *field) { return block_field(d, field); }
const char *modlua_tile_def(const char *id) { return tile_def(id); }
int  modlua_tile_get_obj(World *w, int x, int y, int z) { return tile_get_obj(w, x, y, z); }
World *modlua_tile_world(lua_State *ls, int idx) { return tile_world(ls, idx); }
void modlua_tile_pos(lua_State *ls, int idx, int *x, int *y, int *z) { tile_pos(ls, idx, x, y, z); }
void modlua_push_tile_mt(void) { reg_get(&K_TILE_MT); }
void modlua_ctx_entity(Entity *e, const char *field) { ctx_entity(e, field); }

#else

/* no LuaJIT: no coremods to run (mods.c asks anyway) */
void modlua_core_phase(int on) { (void)on; }
uint8_t *modlua_transform_source(const char *mod_id, const char *file, const uint8_t *src, size_t len, size_t *out_len) {
    (void)mod_id; (void)file; (void)src; (void)len; (void)out_len;
    return NULL;
}

#endif /* SC_HAVE_LUA */
