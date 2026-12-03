/* mod_lua.c - the LuaJIT runtime behind mods.h: one state, a sandbox, an error boundary and the sc.* API.
 *
 * ONE STATE. Every mod shares a single lua_State and gets its own global table; a mod cannot see or overwrite
 * another mod's globals, but they do share the engine. The client's thread and the integrated server's both call
 * in, one at a time: every entry from the engine holds the bus lock (mods_lock; see mods.h, THREADING). The rest of
 * the API - tile entities, block states and behaviour, capabilities, keys, drawing, models, channels, chunk
 * generators, coremods - is mod_lua_ext.c.
 *
 * THE SANDBOX. luaL_openlibs opens everything LuaJIT has, including io, os, package and the FFI, and the FFI
 * alone would make the rest pointless: ffi.C.system("...") is a shell. So the libraries are opened and then the
 * dangerous ones are removed by hand, which is the way round that survives a LuaJIT upgrade adding a library -
 * a new library arrives closed only if we enumerate what to keep, and arrives open if we enumerate what to
 * drop, so what is kept is enumerated below and everything else in _G is deleted. What a mod gets:
 *
 *     kept        base (minus dofile/loadfile/require/module/print), coroutine, table, string, math, bit, jit,
 *                 os.time / os.clock / os.date / os.difftime, and sc.*
 *     removed     io, package, ffi, debug, os.execute / os.remove / os.rename / os.exit / os.getenv / os.tmpname,
 *                 dofile, loadfile, require, module, and the C loader
 *     replaced    print, which goes to the game log with the mod's id in front of it
 *
 * This is a sandbox against accidents and against a careless mod, and it is worth being plain about what it is
 * not: a mod is still arbitrary code running in the game's address space, it can still loop forever and stall
 * the tick, and loadstring is still there. It is not a defence against a mod written to be hostile. Install mods
 * you trust, the same as everywhere else.
 *
 * [luaevents] What every mod shares - sc and everything under it, string, table, math, bit, coroutine, os, jit - each
 * mod reads through read-only proxies of its own (sandbox_view): a mod cannot change what another mod calls, and its
 * _G, getfenv(0) and the chunks it loadstrings are its own environment, not the state's globals. A coremod, while it
 * loads, may still replace sc.* functions for every mod (ch. 19, Coremods).
 *
 * THE ERROR BOUNDARY. Every call into Lua goes through lua_pcall with a traceback handler. An error while
 * loading disables that mod; an error inside a handler disables that mod's handlers and says which mod, which
 * file and which line, once. The game keeps running either way. That is the whole point of the boundary: a bad
 * mod is a message in the log and a mod that stopped working, not a crash. [luaevents] What the engine reads back
 * after a call - an event table, a pose, a capability's table - is read raw and without raising, and inside a
 * protected call of its own where it is more than a field or two: a value of the wrong type is no value.
 */
#include "mods.h"
#include "util.h"

#ifndef SC_HAVE_LUA

/* Built without LuaJIT. mods.c asks modlua_available() before anything else and reports the mods it had to skip,
 * so this is a supported configuration and not an error - see the Makefile's REQUIRE fragment. */
int  modlua_available(void) { return 0; }
int  modlua_open(void) { return 0; }
long modlua_memory_kb(void) { return 0; }
void modlua_close(void) {}
int  modlua_run(const char *mod_id, const char *chunkname, const char *src, size_t len, const char **err) {
    (void)mod_id; (void)chunkname; (void)src; (void)len;
    if (err) *err = "this build has no Lua runtime";
    return 0;
}
void modlua_lifecycle(const char *phase) { (void)phase; }
void modlua_dispatch(void *ctx, ModEvent *ev) { (void)ctx; (void)ev; }
void modlua_client_frame(void) {}
int  modlua_item_use(const char *mod_id, const char *item_name, const char *which,
                     struct Entity *player, struct World *w, int x, int y, int z) {
    (void)mod_id; (void)item_name; (void)which; (void)player; (void)w; (void)x; (void)y; (void)z;
    return 0;
}
int  modlua_item_lifespan(const char *mod_id, const char *item_name, const struct ItemStack *s, struct World *w, int *out) {
    (void)mod_id; (void)item_name; (void)s; (void)w; (void)out;
    return 0;
}
void modlua_entity_tick(const char *mod_id, const char *name, struct Entity *e) { (void)mod_id; (void)name; (void)e; }
int  modlua_entity_interact(const char *mod_id, const char *name, struct Entity *e, struct Entity *player, int hand) {
    (void)mod_id; (void)name; (void)e; (void)player; (void)hand;
    return 0;
}
int  modlua_entity_hurt(const char *mod_id, const char *name, struct Entity *e, const struct DamageSource *s,
                        float amount, int *result) {
    (void)mod_id; (void)name; (void)e; (void)s; (void)amount; (void)result;
    return 0;
}
int  modlua_entity_fall(const char *mod_id, const char *name, struct Entity *e, double dy, int on_ground, float *fall) {
    (void)mod_id; (void)name; (void)e; (void)dy; (void)on_ground; (void)fall;
    return 0;
}
void modlua_entity_tracking(const char *mod_id, const char *name, struct Entity *e, struct Entity *player, int added) {
    (void)mod_id; (void)name; (void)e; (void)player; (void)added;
}

#else

#include "block.h"
#include "commands.h"
#include "crafting.h"
#include "entity.h"
#include "events.h"
#include "game.h"
#include "gen_biome.h"
#include "gui.h"
#include "net.h"
#include "server.h"
#include "item.h"
#include "player.h"
#include "world.h"
#include "mods_reg.h"     /* luareg: sc.potions ... sc.config.open (mod_lua_reg.c) */
#include "render_world.h" /* [luaevents] a dimension's sky: the view entity, vanilla's sky colour */
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
#include "mod_lua_internal.h"
#include "blocks_internal.h"
#include "server_internal.h"
#include "entity_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

lua_State *L;
char g_cur_mod[64];                 /* the mod whose code is running, for sc.log and for registration */
int g_loading;                      /* registration is only legal while a mod's entry point runs */
World *g_cur_world;                 /* the world the event being dispatched belongs to, or NULL */
static char g_err[512];

/* registry keys, as light userdata addresses so nothing a mod writes can collide with them */
static const char K_TRACEBACK = 0;  /* debug.traceback */
static const char K_HANDLERS = 0;   /* array of {fn = function, mod = "id"} */
static const char K_BROKEN = 0;     /* set of mod ids whose handlers raised and are no longer called */
static const char K_LIFECYCLE = 0;  /* phase -> array of {fn, mod} */
static const char K_ITEMS = 0;      /* "mod:name" -> {on_use = fn, on_use_block = fn} */
static const char K_ENTITIES = 0;   /* "mod:name" -> {on_tick = fn, on_interact = fn, on_hurt = fn} */
static const char K_GUIS = 0;       /* "mod:name" -> {on_click = fn} */
static const char K_DIMS = 0;       /* [luaevents] "mod:name" -> a dimension's provider functions (dim_sky_*) */

void reg_get(const char *key) { lua_pushlightuserdata(L, (void *)key); lua_rawget(L, LUA_REGISTRYINDEX); }
void reg_set(const char *key) { lua_pushlightuserdata(L, (void *)key); lua_insert(L, -2); lua_rawset(L, LUA_REGISTRYINDEX); }

static const char *const EVENT_NAMES[MOD_EV_COUNT] = {
    "tick", "block_break", "block_place", "player_join", "chat",
    "player_leave", "player_respawn", "dimension_change", "entity_death", "entity_hurt", "entity_spawn",
    "item_use", "block_interact", "attack_entity", "item_pickup", "item_crafted", "item_smelted", "explosion",
    "command", "server_start", "server_stop", "key_input", "world_load", "world_save", "world_unload", "chunk_watch",
    "entity_attacked", "server_tick", "world_tick",
    "living_update", "living_jump", "living_fall", "living_drops", "living_xp_drop", "living_set_target", "living_heal",
    "living_damage", "living_knockback", "struck_by_lightning", "entity_mount", "travel_dimension", "item_toss",
    "item_expire", "entity_interact", "block_click", "player_clone", "start_tracking", "stop_tracking", "player_sleep",
    "player_wake", "pickup_xp", "harvest_drops", "chunk_load", "chunk_unload", "crop_grow_pre", "crop_grow_post",
    "check_spawn", "allow_despawn", "ender_teleport", "equipment_change", "note_play", "farmland_trample",
    "client_connect", "client_disconnect", "fov_update", "entity_interact_at", "player_set_spawn", "explosion_detonate",
    "neighbor_notify", "container_open", "container_close", "click_empty", "use_hoe", "arrow_nock", "arrow_loose",
    "use_item_start", "use_item_tick", "use_item_stop", "use_item_finish", "critical_hit", "sleep_time_check",
    "sleep_location_check", "looting_level", "anvil_update", "anvil_repair", "projectile_impact", "animal_tame",
    "baby_spawn", "item_fished", "living_destroy_block", "mouse", "play_sound", "loot_table_load", "gui_open",
    "item_tooltip", "break_speed", "harvest_check", "bonemeal", "fill_bucket", "potion_applicable", "potion_added",
    "potion_remove", "potion_expiry", "flyable_fall", "special_spawn",
    "advancement", "potion_brew_pre", "potion_brew_post",   /* luareg */
    "chunk_data_load", "chunk_data_save", "missing_mappings",   /* r4 */
    /* [luaevents] */
    "player_tick", "render_tick", "server_about_to_start", "server_starting", "server_stopped", "item_picked_up",
    "render_living_pre", "render_living_post", "render_player_pre", "render_player_post", "render_specials_pre",
    "render_specials_post", "render_hand", "render_specific_hand", "render_overlay_pre", "render_overlay_post",
    "fog_colors", "fog_density", "render_fog", "camera_setup", "fov_modifier",
    "gui_init_pre", "gui_init_post", "gui_draw_pre", "gui_background_drawn", "gui_draw_post", "gui_key_pre",
    "gui_key_post", "gui_mouse_pre", "gui_mouse_post",
    "populate_pre", "populate_post", "populate", "decorate_pre", "decorate_post", "decorate", "ore_gen_pre",
    "ore_gen_post", "ore_gen", "replace_biome_blocks", "init_noise_field", "sapling_grow_tree",
    "biome_grass_color", "biome_foliage_color", "biome_water_color",
    "texture_stitch_pre", "texture_stitch_post", "model_bake", "color_handler_block", "color_handler_item",
    "play_sound_source", "play_streaming_source", "screenshot", "entity_constructing", "gamerule_change",
    "potential_spawns",
    /* [luagui] */
    "gui_action_pre", "gui_action_post", "render_world_last", "init_map_gen", "force_chunk", "unforce_chunk",
    /* [luasys] */
    "fluid_motion", "fluid_filling", "fluid_draining", "fluid_spilled",
    /* portal.h */
    "portal_cross"
};
/* every event has a name: a new MOD_EV_* without one fails to compile here rather than crash sc.on */
typedef char event_names_complete[sizeof EVENT_NAMES / sizeof EVENT_NAMES[0] == MOD_EV_COUNT ? 1 : -1];
static const char *const PRIORITY_NAMES[MOD_PRIO_COUNT] = {
    "highest", "high", "normal", "low", "lowest"
};

/* ---------------------------------------------------------------- the error boundary */

/* One call, one boundary. Returns 1 on success; on failure the message (already "file:line: text") is in g_err
 * and the mod is marked broken so its handlers stop being called instead of erroring once a tick forever. */
/* [luaent] mod_lua_ent.c: the item stacks' capabilities a call read, written back to their stacks when the outermost
 * call into Lua returns */
static int g_call_depth;
static int g_flushing;                 /* modlua_ent_flush is running: a callback it makes does not flush again */

/* the mod is disabled (once) and the error said, with the mod's name */
void modlua_mark_broken(const char *mod, const char *err) {
    if (!mod || !*mod) return;
    reg_get(&K_BROKEN);
    lua_pushstring(L, mod);
    lua_rawget(L, -2);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        lua_pushstring(L, mod);
        lua_pushboolean(L, 1);
        lua_rawset(L, -3);
        log_warn("mods: %s raised an error and was disabled: %s", mod, err ? err : "unknown error");
    } else lua_pop(L, 1);
    lua_pop(L, 1);
}

/* [luaevents] the stacks' capabilities read in this call, written back under a protected call of their own: what
 * a mod left in a capability's table, or a reference it kept, is the mod's, and a mistake in either is its error,
 * not the game's (modlua_ent_flush names the mod whose table it was) */
static int l_ent_flush(lua_State *ls) { (void)ls; modlua_ent_flush(); return 0; }
static void ent_flush_protected(void) {
    if (g_flushing) return;
    g_flushing = 1;
    lua_pushcfunction(L, l_ent_flush);
    if (lua_pcall(L, 0, 0, 0) != 0) {
        const char *who = modlua_ent_flush_failed();
        modlua_mark_broken(who, lua_tostring(L, -1));
        lua_pop(L, 1);
    }
    g_flushing = 0;
}

int protected_call(int nargs, int nres, const char *mod) {
    int base = lua_gettop(L) - nargs;      /* the function's own slot */
    int rc;
    reg_get(&K_TRACEBACK);
    lua_insert(L, base);
    g_call_depth++;
    rc = lua_pcall(L, nargs, nres, base);
    if (--g_call_depth == 0) ent_flush_protected();
    lua_remove(L, base);
    if (rc == 0) return 1;
    snprintf(g_err, sizeof g_err, "%s", lua_tostring(L, -1) ? lua_tostring(L, -1) : "unknown error");
    lua_pop(L, 1);
    modlua_mark_broken(mod, g_err);
    return 0;
}

/* The running mod is a stack, not a slot: a mod's callback can make the engine call another mod's (a command that
 * damages an entity runs the entity's on_hurt and every entity_hurt handler) and, when that returns, the first one
 * is running again - its errors must still be its own. Each mod_enter has its mod_leave on every path. The stack
 * grows as deep as the calls nest ([luaevents]: it stopped at 32 and then forgot whose code was running). */
static char (*g_mod_stack)[64];
static int g_mod_depth, g_mod_cap;

static void mod_enter(const char *mod) {
    if (g_mod_depth == g_mod_cap) {
        g_mod_cap = g_mod_cap ? g_mod_cap * 2 : 32;
        g_mod_stack = xrealloc(g_mod_stack, sizeof *g_mod_stack * (size_t)g_mod_cap);
    }
    memcpy(g_mod_stack[g_mod_depth], g_cur_mod, sizeof g_cur_mod);
    g_mod_depth++;
    snprintf(g_cur_mod, sizeof g_cur_mod, "%s", mod ? mod : "");
}

static void mod_leave(void) {
    if (g_mod_depth > 0) memcpy(g_cur_mod, g_mod_stack[--g_mod_depth], sizeof g_cur_mod);
    else g_cur_mod[0] = 0;
}

/* [luaevents] a callback of mod's (pushed with its nargs arguments) run as that mod's code: the running mod is
 * mod for its length, a mod that is disabled is not called (its function and arguments are popped, 0), and an error
 * is the mod's (protected_call) */
int modlua_call_as(const char *mod, int nargs, int nres) {
    int ok;
    if (mod && *mod && mod_is_broken(mod)) { lua_pop(L, nargs + 1); return 0; }
    mod_enter(mod);
    ok = protected_call(nargs, nres, g_cur_mod);
    mod_leave();
    return ok;
}

int mod_is_broken(const char *mod) {
    int broken;
    reg_get(&K_BROKEN);
    lua_pushstring(L, mod);
    lua_rawget(L, -2);
    broken = !lua_isnil(L, -1);
    lua_pop(L, 2);
    return broken;
}

/* ---------------------------------------------------------------- the sc.* API */

const char *cur_mod(lua_State *ls) {
    (void)ls;
    return g_cur_mod;
}

static int l_log(lua_State *ls) {
    int n = lua_gettop(ls);
    luaL_Buffer b;
    luaL_buffinit(ls, &b);
    for (int i = 1; i <= n; i++) {
        if (i > 1) luaL_addchar(&b, ' ');
        lua_pushvalue(ls, i);
        if (!lua_isstring(ls, -1)) { lua_pop(ls, 1); lua_pushstring(ls, luaL_typename(ls, i)); }
        luaL_addvalue(&b);
    }
    luaL_pushresult(&b);
    log_info("[%s] %s", cur_mod(ls), lua_tostring(ls, -1));
    return 0;
}

/* The client's own effects - a line in its chat, a screen - belong to the client's thread. A handler running on the
 * integrated server's (a block broken, a player joining: mods.h, THREADING) that asks for one has it queued, and the
 * client's thread runs it at the start of its next frame (modlua_client_frame) - where vanilla's client runs what
 * its server sent it, Minecraft.runGameLoop's scheduled tasks - or of its next tick, whichever comes first. The queue
 * is only touched under the bus lock. */
typedef struct ClientOp { int gui; char *text; } ClientOp;   /* gui >= 0: open that mod screen; else chat text */
static ClientOp *g_client_ops;
static int g_client_op_count, g_client_op_cap;

static int on_server_thread(void) { return g_server.thread && net_thread_is_current(g_server.thread); }

static void client_op(int gui, const char *text) {
    if (g_client_op_count == g_client_op_cap) {
        g_client_op_cap = g_client_op_cap ? g_client_op_cap * 2 : 16;
        g_client_ops = xrealloc(g_client_ops, sizeof *g_client_ops * (size_t)g_client_op_cap);
    }
    g_client_ops[g_client_op_count].gui = gui;
    g_client_ops[g_client_op_count++].text = text ? xstrdup(text) : NULL;
}

static void client_ops_run_locked(void) {
    for (int i = 0; i < g_client_op_count; i++) {
        if (g_client_ops[i].gui >= 0) mods_open_gui(g_client_ops[i].gui);
        else game_chat(&g_game, "%s", g_client_ops[i].text);
        free(g_client_ops[i].text);
    }
    g_client_op_count = 0;
}

static void client_ops_run(void *ctx, ModEvent *ev) {
    (void)ctx;
    if (ev->i0 != 0 || !g_client_op_count || on_server_thread()) return;
    client_ops_run_locked();
}

/* mods.h: once a frame on the client's thread. The count is read without the lock (a stale answer only defers the
 * work a frame), and the lock is only tried: while the server is in the middle of a tick the queue waits for the
 * next frame rather than the frame for the tick. */
void modlua_client_frame(void) {
    if (!sc_atomic_load_n(&g_client_op_count, SC_ATOMIC_RELAXED) || on_server_thread()) return;
    if (!mods_lock_try()) return;
    if (g_client_op_count) client_ops_run_locked();
    mods_unlock();
}

static void client_chat(const char *s) {
    if (on_server_thread()) client_op(-1, s);
    else game_chat(&g_game, "%s", s);
}

static int l_chat(lua_State *ls) {
    client_chat(luaL_checkstring(ls, 1));
    return 0;
}

/* sc.on(event, fn [, {priority = "high", receive_cancelled = true}])
 * Also takes the three lifecycle phases, which are not bus events: "init", "ready", "shutdown". */
static int l_on(lua_State *ls) {
    const char *name = luaL_checkstring(ls, 1);
    int prio = MOD_PRIO_NORMAL, recv = 0, idx, type = -1;
    luaL_checktype(ls, 2, LUA_TFUNCTION);
    if (!strcmp(name, "init") || !strcmp(name, "ready") || !strcmp(name, "shutdown")) {
        reg_get(&K_LIFECYCLE);
        lua_getfield(ls, -1, name);
        idx = (int)lua_objlen(ls, -1) + 1;
        lua_createtable(ls, 0, 2);
        lua_pushvalue(ls, 2);
        lua_setfield(ls, -2, "fn");
        lua_pushstring(ls, cur_mod(ls));
        lua_setfield(ls, -2, "mod");
        lua_rawseti(ls, -2, idx);
        lua_pop(ls, 2);
        return 0;
    }
    for (int i = 0; i < MOD_EV_COUNT; i++) if (!strcmp(EVENT_NAMES[i], name)) type = i;
    if (type < 0) return luaL_error(ls, "unknown event \"%s\"", name);
    if (lua_istable(ls, 3)) {
        lua_getfield(ls, 3, "priority");
        if (lua_isstring(ls, -1)) {
            const char *p = lua_tostring(ls, -1);
            int found = 0;
            for (int i = 0; i < MOD_PRIO_COUNT; i++) if (!strcmp(PRIORITY_NAMES[i], p)) { prio = i; found = 1; }
            if (!found) return luaL_error(ls, "unknown priority \"%s\"", p);
        }
        lua_pop(ls, 1);
        lua_getfield(ls, 3, "receive_cancelled");
        recv = lua_toboolean(ls, -1);
        lua_pop(ls, 1);
    }
    reg_get(&K_HANDLERS);
    idx = (int)lua_objlen(ls, -1) + 1;
    lua_createtable(ls, 0, 2);
    lua_pushvalue(ls, 2);
    lua_setfield(ls, -2, "fn");
    lua_pushstring(ls, cur_mod(ls));
    lua_setfield(ls, -2, "mod");
    lua_rawseti(ls, -2, idx);
    lua_pop(ls, 1);
    mods_listen(type, prio, recv, modlua_dispatch, (void *)(intptr_t)idx);
    return 0;
}

/* field helpers: a mod's table is arbitrary, so every read is checked and every error names the field */
const char *tstr(lua_State *ls, int t, const char *k, const char *def) {
    const char *v;
    lua_getfield(ls, t, k);
    if (lua_isnil(ls, -1)) v = def;
    else if (lua_isstring(ls, -1)) v = lua_tostring(ls, -1);
    else { luaL_error(ls, "field \"%s\" must be a string", k); return def; }
    lua_pop(ls, 1);
    return v;
}
double tnum(lua_State *ls, int t, const char *k, double def) {
    double v;
    lua_getfield(ls, t, k);
    if (lua_isnil(ls, -1)) v = def;
    else if (lua_isnumber(ls, -1)) v = lua_tonumber(ls, -1);
    else { luaL_error(ls, "field \"%s\" must be a number", k); return def; }
    lua_pop(ls, 1);
    return v;
}
int tbool(lua_State *ls, int t, const char *k, int def) {
    int v;
    lua_getfield(ls, t, k);
    v = lua_isnil(ls, -1) ? def : lua_toboolean(ls, -1);
    lua_pop(ls, 1);
    return v;
}

/* [luaevents] The same three for what a mod hands back after its call returned (a pose, an offer list): no
 * protected call is around the engine's code that reads them, so these read raw (no __index runs) and never raise -
 * a field of the wrong type is the default. tstr / tnum are for arguments, inside the API's own protected call. */
double modlua_rnum(lua_State *ls, int t, const char *k, double def) {
    double v = def;
    t = t < 0 ? lua_gettop(ls) + t + 1 : t;
    if (!lua_istable(ls, t)) return def;
    lua_pushstring(ls, k);
    lua_rawget(ls, t);
    if (lua_isnumber(ls, -1)) { v = lua_tonumber(ls, -1); if (v != v) v = def; }
    lua_pop(ls, 1);
    return v;
}
int modlua_rint(lua_State *ls, int t, const char *k, int def) {
    double v = modlua_rnum(ls, t, k, def);
    return v > 2147483647.0 ? 2147483647 : v < -2147483648.0 ? (-2147483647 - 1) : (int)v;
}
/* the string stays valid while the table holds it (as tstr's) */
const char *modlua_rstr(lua_State *ls, int t, const char *k, const char *def) {
    const char *v = def;
    t = t < 0 ? lua_gettop(ls) + t + 1 : t;
    if (!lua_istable(ls, t)) return def;
    lua_pushstring(ls, k);
    lua_rawget(ls, t);
    if (lua_type(ls, -1) == LUA_TSTRING) v = lua_tostring(ls, -1);
    lua_pop(ls, 1);
    return v;
}
int modlua_rbool(lua_State *ls, int t, const char *k, int def) {
    int v = def;
    t = t < 0 ? lua_gettop(ls) + t + 1 : t;
    if (!lua_istable(ls, t)) return def;
    lua_pushstring(ls, k);
    lua_rawget(ls, t);
    if (!lua_isnil(ls, -1)) v = lua_toboolean(ls, -1);
    lua_pop(ls, 1);
    return v;
}

static int l_block_register(lua_State *ls) {
    ModBlockDef d;
    const char *err = NULL, *s;
    if (!g_loading) return luaL_error(ls, "blocks can only be registered while the mod loads");
    luaL_checktype(ls, 1, LUA_TTABLE);
    memset(&d, 0, sizeof d);
    snprintf(d.mod, sizeof d.mod, "%s", cur_mod(ls));
    snprintf(d.name, sizeof d.name, "%s", tstr(ls, 1, "name", ""));
    snprintf(d.texture, sizeof d.texture, "%s", tstr(ls, 1, "texture", d.name));
    snprintf(d.display, sizeof d.display, "%s", tstr(ls, 1, "display_name", ""));
    d.hardness = (float)tnum(ls, 1, "hardness", 1.5);
    d.resistance = (float)tnum(ls, 1, "resistance", (double)d.hardness * 5.0);
    d.light = (int)tnum(ls, 1, "light", 0);
    d.opaque = tbool(ls, 1, "opaque", 1);
    d.drop_count = (int)tnum(ls, 1, "drop_count", 1);
    snprintf(d.drop, sizeof d.drop, "%s", tstr(ls, 1, "drops", ""));
    snprintf(d.tab, sizeof d.tab, "%s", tstr(ls, 1, "creative_tab", ""));
    s = tstr(ls, 1, "sound", "stone");
    d.sound = mods_sound_index(s);
    if (d.sound < 0) return luaL_error(ls, "unknown sound type \"%s\"", s);
    s = tstr(ls, 1, "material", d.opaque ? "rock" : "glass");
    d.material = mods_material_index(s);
    if (d.material < 0) return luaL_error(ls, "unknown material \"%s\"", s);
    if (d.light < 0 || d.light > 15) return luaL_error(ls, "light must be 0..15");
    if ((err = modlua_ext_block_def(ls, 1, &d)) != NULL) return luaL_error(ls, "%s", err);
    if (!mods_queue_block(&d, &err)) return luaL_error(ls, "%s", err);
    modlua_ext_block_store(ls, 1, d.mod, d.name);
    lua_pushfstring(ls, "%s:%s", d.mod, d.name);
    return 1;
}

/* The kinds Forge's Item subclasses give an item, as fields of sc.items.register's table (Forge's constructors' numbers
 * are the defaults, an iron ToolMaterial's / ArmorMaterial's where one is needed):
 *   durability = n                       Item.setMaxDamage
 *   enchantability = n, repair = "item"  getItemEnchantability, getIsRepairable's material
 *   tool = { type = "pickaxe" | "axe" | "shovel" | "hoe" | "sword" | "shears", level, efficiency, damage,
 *            attack_damage, attack_speed }      ItemPickaxe / ItemAxe / ItemSpade / ItemHoe / ItemSword / ItemShears
 *   armor = { slot = "head" | "chest" | "legs" | "feet", points, toughness, texture, sound }        ItemArmor
 *   food = { hunger, saturation, always_edible, ticks }                                         ItemFood
 * Returns an error message or NULL. */
static const char *item_kind_def(lua_State *ls, ModItemDef *d) {
    static const char *const TOOLS[] = {"pickaxe", "axe", "shovel", "sword", "hoe", "shears", NULL};
    static const int TOOL_KIND[] = {ITEMK_PICKAXE, ITEMK_AXE, ITEMK_SHOVEL, ITEMK_SWORD, ITEMK_HOE, ITEMK_SHEARS};
    static const char *const SLOTS[] = {"feet", "legs", "chest", "head", NULL};
    static const char *const SOUNDS[] = {"leather", "chain", "iron", "gold", "diamond", NULL};
    static const int IRON_ARMOR[4] = {2, 5, 6, 2}, ARMOR_MAX_DAMAGE[4] = {13, 15, 16, 11};
    int top = lua_gettop(ls);
    d->uses = (int)tnum(ls, 1, "durability", 0);
    d->enchantability = (int)tnum(ls, 1, "enchantability", 0);
    snprintf(d->repair, sizeof d->repair, "%s", tstr(ls, 1, "repair", ""));
    if (d->uses < 0) return "durability must be 0 or more";
    if (d->uses > 0 || d->enchantability > 0 || d->repair[0]) { d->has_kind = 1; d->kind = ITEMK_PLAIN; }
    lua_getfield(ls, 1, "tool");
    if (lua_istable(ls, -1)) {
        int t = lua_gettop(ls), k = -1;
        const char *type = tstr(ls, t, "type", "pickaxe");
        for (int i = 0; TOOLS[i]; i++) if (!strcmp(TOOLS[i], type)) k = i;
        if (k < 0) { lua_settop(ls, top); return "tool.type must be pickaxe, axe, shovel, sword, hoe or shears"; }
        d->has_kind = 1;
        d->kind = TOOL_KIND[k];
        d->harvest_level = (int)tnum(ls, t, "level", 2);
        d->efficiency = (float)tnum(ls, t, "efficiency", 6.0);
        double dmg = tnum(ls, t, "damage", 2.0);             /* ToolMaterial.getAttackDamage */
        /* each class's constructor: ItemPickaxe 1 + damage at -2.8, ItemSpade 1.5 + damage at -3.0, ItemAxe 8 at -3.1
         * (an iron axe's), ItemSword 3 + damage at -2.4, ItemHoe none at damage - 3 */
        double ad = 0.0, as = 0.0;
        switch (d->kind) {
        case ITEMK_PICKAXE: ad = 1.0 + dmg; as = -2.8; break;
        case ITEMK_SHOVEL: ad = 1.5 + dmg; as = -3.0; break;
        case ITEMK_AXE: ad = 8.0; as = -3.1; break;
        case ITEMK_SWORD: ad = 3.0 + dmg; as = -2.4; break;
        case ITEMK_HOE: ad = 0.0; as = dmg + 1.0 - 4.0; break;
        default: break;
        }
        d->attack_damage = (float)tnum(ls, t, "attack_damage", ad);
        d->attack_speed = (float)tnum(ls, t, "attack_speed", as);
        if (!d->uses) d->uses = d->kind == ITEMK_SHEARS ? 238 : 250;
        if (!d->enchantability && d->kind != ITEMK_SHEARS && d->kind != ITEMK_HOE) d->enchantability = 14;
    }
    lua_settop(ls, top);
    lua_getfield(ls, 1, "armor");
    if (lua_istable(ls, -1)) {
        int t = lua_gettop(ls), slot = -1, snd = -1;
        if (d->has_kind && d->kind != ITEMK_PLAIN) { lua_settop(ls, top); return "an item is one kind: a tool, armor or food"; }
        const char *s = tstr(ls, t, "slot", "");
        for (int i = 0; SLOTS[i]; i++) if (!strcmp(SLOTS[i], s)) slot = i;
        if (slot < 0) { lua_settop(ls, top); return "armor.slot must be head, chest, legs or feet"; }
        s = tstr(ls, t, "sound", "iron");
        for (int i = 0; SOUNDS[i]; i++) if (!strcmp(SOUNDS[i], s)) snd = i;
        if (snd < 0) { lua_settop(ls, top); return "armor.sound must be leather, chain, iron, gold or diamond"; }
        d->has_kind = 1;
        d->kind = ITEMK_ARMOR;
        d->armor_slot = slot;
        d->equip_sound = snd;                                /* item.c's order: leather chain iron gold diamond */
        d->armor_points = (int)tnum(ls, t, "points", IRON_ARMOR[slot]);
        d->toughness = (float)tnum(ls, t, "toughness", 0.0);
        const char *tex = tstr(ls, t, "texture", d->name);
        if (strchr(tex, ':')) snprintf(d->armor_texture, sizeof d->armor_texture, "%s", tex);
        else snprintf(d->armor_texture, sizeof d->armor_texture, "%s:%s", d->mod, tex);
        if (!d->uses) d->uses = ARMOR_MAX_DAMAGE[slot] * 15;
        if (!d->enchantability) d->enchantability = 9;
    }
    lua_settop(ls, top);
    lua_getfield(ls, 1, "food");
    if (lua_istable(ls, -1)) {
        int t = lua_gettop(ls);
        if (d->has_kind && d->kind != ITEMK_PLAIN) { lua_settop(ls, top); return "an item is one kind: a tool, armor or food"; }
        d->has_kind = 1;
        d->kind = ITEMK_FOOD;
        d->hunger = (int)tnum(ls, t, "hunger", 4);
        d->saturation = (float)tnum(ls, t, "saturation", 0.3);
        d->always_edible = tbool(ls, t, "always_edible", 0);
        d->eat_ticks = (int)tnum(ls, t, "ticks", 32);
        if (d->eat_ticks < 1) { lua_settop(ls, top); return "food.ticks must be 1 or more"; }
    }
    lua_settop(ls, top);
    return NULL;
}

static int l_item_register(lua_State *ls) {
    ModItemDef d;
    const char *err = NULL;
    int has_use, has_use_block;
    if (!g_loading) return luaL_error(ls, "items can only be registered while the mod loads");
    luaL_checktype(ls, 1, LUA_TTABLE);
    memset(&d, 0, sizeof d);
    d.block_id = -1;
    /* [luasys] __namespace: an item the systems layer registers under Forge's own id (forge:bucketfilled) */
    snprintf(d.mod, sizeof d.mod, "%s", tstr(ls, 1, "__namespace", cur_mod(ls)));
    snprintf(d.name, sizeof d.name, "%s", tstr(ls, 1, "name", ""));
    snprintf(d.texture, sizeof d.texture, "%s", tstr(ls, 1, "texture", d.name));
    snprintf(d.display, sizeof d.display, "%s", tstr(ls, 1, "display_name", ""));
    d.max_stack = (int)tnum(ls, 1, "max_stack", 64);
    snprintf(d.tab, sizeof d.tab, "%s", tstr(ls, 1, "creative_tab", ""));
    if (d.max_stack < 1 || d.max_stack > 64) return luaL_error(ls, "max_stack must be 1..64");
    lua_getfield(ls, 1, "on_use");
    has_use = lua_isfunction(ls, -1);
    lua_pop(ls, 1);
    lua_getfield(ls, 1, "on_use_block");
    has_use_block = lua_isfunction(ls, -1);
    lua_pop(ls, 1);
    d.has_use = has_use || has_use_block;
    /* r4: Item.getEntityLifespan - entity_lifespan = ticks, or function(e) returning them (e.stack, e.dimension) */
    lua_getfield(ls, 1, "entity_lifespan");
    if (lua_isfunction(ls, -1)) d.lifespan_fn = 1;
    else if (lua_isnumber(ls, -1)) d.lifespan = (int)lua_tonumber(ls, -1);
    else if (!lua_isnil(ls, -1)) { lua_pop(ls, 1); return luaL_error(ls, "entity_lifespan must be a number of ticks or a function"); }
    lua_pop(ls, 1);
    if (d.lifespan < 0) return luaL_error(ls, "entity_lifespan must be 1 or more ticks");
    if ((err = item_kind_def(ls, &d)) != NULL) return luaL_error(ls, "%s", err);
    if (!mods_queue_item(&d, &err)) return luaL_error(ls, "%s", err);
    if (d.has_use || d.lifespan_fn) {
        char key[160];
        snprintf(key, sizeof key, "%s:%s", d.mod, d.name);
        reg_get(&K_ITEMS);
        lua_createtable(ls, 0, 3);
        lua_getfield(ls, 1, "on_use");
        lua_setfield(ls, -2, "on_use");
        lua_getfield(ls, 1, "on_use_block");
        lua_setfield(ls, -2, "on_use_block");
        lua_getfield(ls, 1, "entity_lifespan");
        if (lua_isfunction(ls, -1)) lua_setfield(ls, -2, "entity_lifespan"); else lua_pop(ls, 1);
        lua_pushstring(ls, cur_mod(ls));
        lua_setfield(ls, -2, "mod");
        lua_setfield(ls, -2, key);
        lua_pop(ls, 1);
    }
    lua_pushfstring(ls, "%s:%s", d.mod, d.name);
    return 1;
}

/* need_world: defined with the rest of sc.world, below */

/* sc.entities.register's definition (mod_lua_mob.c's, which is the one registered, takes a model and AI first) */
int modlua_l_entity_register(lua_State *ls) {
    ModEntityDef d;
    const char *err = NULL, *s;
    if (!g_loading) return luaL_error(ls, "entities can only be registered while the mod loads");
    luaL_checktype(ls, 1, LUA_TTABLE);
    memset(&d, 0, sizeof d);
    snprintf(d.mod, sizeof d.mod, "%s", cur_mod(ls));
    snprintf(d.name, sizeof d.name, "%s", tstr(ls, 1, "name", ""));
    snprintf(d.display, sizeof d.display, "%s", tstr(ls, 1, "display_name", ""));
    snprintf(d.base, sizeof d.base, "%s", tstr(ls, 1, "base", "zombie"));
    snprintf(d.model, sizeof d.model, "%s", tstr(ls, 1, "model", ""));
    snprintf(d.texture, sizeof d.texture, "%s", tstr(ls, 1, "texture", ""));
    d.width = (float)tnum(ls, 1, "width", 0.0);
    d.height = (float)tnum(ls, 1, "height", 0.0);
    d.health = (float)tnum(ls, 1, "health", 0.0);
    d.speed = (float)tnum(ls, 1, "speed", 0.0);
    d.attack_damage = (float)tnum(ls, 1, "attack_damage", 0.0);
    d.egg_primary = (int)tnum(ls, 1, "egg_primary", 0);
    d.egg_secondary = (int)tnum(ls, 1, "egg_secondary", 0);
    s = tstr(ls, 1, "category", "monster");
    d.category = mods_category_index(s);
    if (d.category < 0) return luaL_error(ls, "unknown spawn category \"%s\"", s);
    if (d.health < 0.0f || d.health > 1024.0f) return luaL_error(ls, "health must be 0..1024");
    /* EntityLiving.getLootTable: a table the mod ships (assets/<mod>/loot_tables/...) or a vanilla one */
    s = tstr(ls, 1, "loot_table", "");
    if (s[0]) {
        if (strchr(s, ':')) snprintf(d.loot_table, sizeof d.loot_table, "%s", s);
        else snprintf(d.loot_table, sizeof d.loot_table, "%s:%s", d.mod, s);
    }
    /* the subclass's own onLivingUpdate, processInteract and attackEntityFrom - and [luaevents] updateFallState and
     * add/removeTrackingPlayer (the methods a Forge class overrides that mods_entity_set_overrides names) */
    {
        static const char *const CBS[] = { "on_tick", "on_interact", "on_hurt", "on_fall", "on_tracking" };
        for (int i = 0; i < 5; i++) {
            lua_getfield(ls, 1, CBS[i]);
            if (!lua_isnil(ls, -1) && !lua_isfunction(ls, -1)) return luaL_error(ls, "%s must be a function", CBS[i]);
            if (lua_isfunction(ls, -1)) d.lua_behaviour = 1;
            lua_pop(ls, 1);
        }
    }
    /* [luaevents] EntityRegistry.registerModEntity's trackingRange, updateFrequency and sendsVelocityUpdates:
     * tracking = {range = blocks, frequency = ticks, velocity = bool}; without it the base type's are kept */
    int track_range = 0, track_freq = 0, track_vel = 0;
    lua_getfield(ls, 1, "tracking");
    if (lua_istable(ls, -1)) {
        int t = lua_gettop(ls);
        track_range = (int)tnum(ls, t, "range", 80);
        track_freq = (int)tnum(ls, t, "frequency", 3);
        track_vel = tbool(ls, t, "velocity", 1);
        if (track_range < 1 || track_freq < 1) { lua_pop(ls, 1); return luaL_error(ls, "tracking.range and .frequency must be 1 or more"); }
    } else if (!lua_isnil(ls, -1)) { lua_pop(ls, 1); return luaL_error(ls, "tracking must be a table {range, frequency, velocity}"); }
    lua_pop(ls, 1);
    /* canBeCollidedWith / canBePushed / getCollisionBoundingBox (a boat others stand on): each the base's when nil */
    int flag[3] = {-1, -1, -1};
    {
        static const char *const FL[3] = {"collidable", "pushable", "solid"};
        for (int i = 0; i < 3; i++) {
            lua_getfield(ls, 1, FL[i]);
            if (!lua_isnil(ls, -1)) flag[i] = lua_toboolean(ls, -1);
            lua_pop(ls, 1);
        }
    }
    if (!mods_queue_entity(&d, &err)) return luaL_error(ls, "%s", err);
    if (track_range > 0) mods_entity_set_tracking(d.mod, d.name, track_range, track_freq, track_vel);
    if (flag[0] >= 0 || flag[1] >= 0 || flag[2] >= 0) mods_entity_set_lua_flags(d.mod, d.name, flag[0], flag[1], flag[2]);
    if (d.lua_behaviour) {
        char key[160];
        snprintf(key, sizeof key, "%s:%s", d.mod, d.name);
        reg_get(&K_ENTITIES);
        lua_createtable(ls, 0, 5);
        lua_getfield(ls, 1, "on_tick"); lua_setfield(ls, -2, "on_tick");
        lua_getfield(ls, 1, "on_interact"); lua_setfield(ls, -2, "on_interact");
        lua_getfield(ls, 1, "on_hurt"); lua_setfield(ls, -2, "on_hurt");
        lua_getfield(ls, 1, "on_fall"); lua_setfield(ls, -2, "on_fall");
        lua_getfield(ls, 1, "on_tracking"); lua_setfield(ls, -2, "on_tracking");
        lua_setfield(ls, -2, key);
        lua_pop(ls, 1);
    }
    lua_pushfstring(ls, "%s:%s", d.mod, d.name);
    return 1;
}

/* ---- [luaevents] a Lua dimension's sky: the Lua API's ModSkyHooks (mods_draw.c asks every front end each frame)
 * and the provider's clock (calculateCelestialAngle and getMoonPhase given as functions: asked once a tick, at the
 * end of the dimension's world tick on the server and of the client's tick on the client, and what they answered is
 * the angle / phase until the next one - the engine asks for both far more often than a Lua call can be made) */

/* the dimension's provider table (K_DIMS) pushed, its mod in *mod; 0 (nothing pushed) for none */
static int dim_table(int dim, const char **mod) {
    const ModDimensionDef *d = mods_dimension_by_id(dim);
    char key[160];
    if (!L || !d || d->java > 0) return 0;
    snprintf(key, sizeof key, "%s:%s", d->mod, d->name);
    reg_get(&K_DIMS);
    lua_getfield(L, -1, key);
    lua_remove(L, -2);
    if (!lua_istable(L, -1) || mod_is_broken(d->mod)) { lua_pop(L, 1); return 0; }
    *mod = d->mod;
    return 1;
}

/* a colour a provider function answered: r, g, b (0..1), a table {r, g, b}, or one 0xRRGGBB number; 0 for none */
static int ret_color(int first, float out[3]) {
    if (lua_istable(L, first)) {
        for (int k = 0; k < 3; k++) {
            lua_rawgeti(L, first, k + 1);
            if (!lua_isnumber(L, -1)) { lua_pop(L, 1); return 0; }
            out[k] = (float)lua_tonumber(L, -1);
            lua_pop(L, 1);
        }
        return 1;
    }
    if (lua_isnumber(L, first) && lua_isnumber(L, first + 1) && lua_isnumber(L, first + 2)) {
        for (int k = 0; k < 3; k++) out[k] = (float)lua_tonumber(L, first + k);
        return 1;
    }
    if (lua_isnumber(L, first) && lua_isnil(L, first + 1)) {
        int c = (int)lua_tonumber(L, first);
        out[0] = (float)(c >> 16 & 255) / 255.0f; out[1] = (float)(c >> 8 & 255) / 255.0f; out[2] = (float)(c & 255) / 255.0f;
        return 1;
    }
    return 0;
}

/* the provider table's field `field` called with the frame's context table (on the stack at ctx); its answer as a
 * colour into out, the default kept when it has none or the call failed */
static void dim_call_color(int t, int ctx, const char *field, const char *mod, float out[3]) {
    lua_getfield(L, t, field);
    if (!lua_isfunction(L, -1)) { lua_pop(L, 1); return; }
    lua_pushvalue(L, ctx);
    int top = lua_gettop(L) - 2;
    if (modlua_call_as(mod, 1, 3)) {
        ret_color(top + 1, out);
        lua_settop(L, top);
    }
}

static int dim_frame(void *ctx, int dim, float partial, ModSkyFrame *out) {
    const char *mod = NULL;
    int ok = 0;
    (void)ctx;
    mods_lock();
    World *w = g_game.world;
    if (!w || w->dimension != dim || !g_game.player || !dim_table(dim, &mod)) { mods_unlock(); return 0; }
    int t = lua_gettop(L);
    lua_getfield(L, t, "sky");
    if (!lua_toboolean(L, -1)) { lua_settop(L, t - 1); mods_unlock(); return 0; }
    lua_pop(L, 1);
    const ModDimensionDef *d = mods_dimension_by_id(dim);
    Entity *e = rw_view_entity(g_game.player);
    float angle = world_get_celestial_angle(w, partial);
    float pi2 = 6.2831855f, f = mh_cos(angle * pi2) * 2.0f + 0.5f;
    f = f < 0.0f ? 0.0f : f > 1.0f ? 1.0f : f;
    World *saved = g_cur_world;
    g_cur_world = w;
    /* World.getSkyColorBody unless the provider says otherwise */
    Vec3d body = rw_sky_color_body(w, e, partial);
    out->sky[0] = (float)body.x; out->sky[1] = (float)body.y; out->sky[2] = (float)body.z;
    if (d && d->sky_color >= 0) {
        out->sky[0] = (float)(d->sky_color >> 16 & 255) / 255.0f;
        out->sky[1] = (float)(d->sky_color >> 8 & 255) / 255.0f;
        out->sky[2] = (float)(d->sky_color & 255) / 255.0f;
    }
    /* WorldProvider.getFogColor's default: the overworld's day-tinted grey-blue */
    out->fog[0] = 0.7529412f * (f * 0.94f + 0.06f);
    out->fog[1] = 0.84705883f * (f * 0.94f + 0.06f);
    out->fog[2] = 1.0f * (f * 0.91f + 0.09f);
    if (d && d->fog_color >= 0) {
        out->fog[0] = (float)(d->fog_color >> 16 & 255) / 255.0f;
        out->fog[1] = (float)(d->fog_color >> 8 & 255) / 255.0f;
        out->fog[2] = (float)(d->fog_color & 255) / 255.0f;
    }
    /* calcSunriseSunsetColors' default (WorldProvider) */
    out->flags = MOD_SKY_SUNRISE;
    {
        float c = mh_cos(angle * pi2);
        if (c >= -0.4f && c <= 0.4f) {
            float g = c / 0.4f * 0.5f + 0.5f, a = 1.0f - (1.0f - mh_sin(g * 3.1415927f)) * 0.99f;
            out->sunrise[0] = g * 0.3f + 0.7f; out->sunrise[1] = g * g * 0.7f + 0.2f; out->sunrise[2] = 0.2f;
            out->sunrise[3] = a * a;
        }
    }
    out->void_fog_factor = !strcmp(w->info.generator_name, "flat") ? 1.0f : 0.03125f;
    out->celestial = angle;
    lua_getfield(L, t, "void_fog_factor");
    if (lua_isnumber(L, -1)) out->void_fog_factor = (float)lua_tonumber(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, t, "sunrise_color");
    if (lua_isboolean(L, -1) && !lua_toboolean(L, -1)) out->sunrise[3] = 0.0f;   /* false: no glow at all */
    lua_pop(L, 1);
    /* what the functions get: the frame, and the defaults they may start from */
    lua_createtable(L, 0, 8);
    int c = lua_gettop(L);
    lua_pushnumber(L, partial); lua_setfield(L, c, "partial");
    lua_pushnumber(L, angle); lua_setfield(L, c, "celestial_angle");
    lua_pushinteger(L, dim); lua_setfield(L, c, "dimension");
    lua_pushnumber(L, e->posX); lua_setfield(L, c, "x");
    lua_pushnumber(L, e->posY); lua_setfield(L, c, "y");
    lua_pushnumber(L, e->posZ); lua_setfield(L, c, "z");
    lua_createtable(L, 3, 0);
    for (int k = 0; k < 3; k++) { lua_pushnumber(L, out->sky[k]); lua_rawseti(L, -2, k + 1); }
    lua_setfield(L, c, "sky");
    lua_createtable(L, 3, 0);
    for (int k = 0; k < 3; k++) { lua_pushnumber(L, out->fog[k]); lua_rawseti(L, -2, k + 1); }
    lua_setfield(L, c, "fog");
    dim_call_color(t, c, "sky_color", mod, out->sky);
    dim_call_color(t, c, "fog_color", mod, out->fog);
    lua_getfield(L, t, "sunrise_color");
    if (lua_isfunction(L, -1)) {
        int top = lua_gettop(L) - 1;
        lua_pushvalue(L, c);
        if (modlua_call_as(mod, 1, 1)) {
            if (lua_istable(L, -1)) {
                for (int k = 0; k < 4; k++) {
                    lua_rawgeti(L, -1, k + 1);
                    out->sunrise[k] = lua_isnumber(L, -1) ? (float)lua_tonumber(L, -1) : k == 3 ? 1.0f : 0.0f;
                    lua_pop(L, 1);
                }
            } else out->sunrise[3] = 0.0f;   /* nil: none this frame, as calcSunriseSunsetColors' null */
        }
        lua_settop(L, top);
    } else lua_pop(L, 1);
    lua_getfield(L, t, "void_fog_factor");
    if (lua_isfunction(L, -1)) {
        int top = lua_gettop(L) - 1;
        lua_pushvalue(L, c);
        if (modlua_call_as(mod, 1, 1) && lua_isnumber(L, -1)) out->void_fog_factor = (float)lua_tonumber(L, -1);
        lua_settop(L, top);
    } else lua_pop(L, 1);
    static const char *const R[3] = {"sky_renderer", "weather_renderer", "cloud_renderer"};
    static const int RF[3] = {MOD_SKY_RENDERER, MOD_SKY_WEATHER, MOD_SKY_CLOUDS};
    for (int k = 0; k < 3; k++) {
        lua_getfield(L, t, R[k]);
        if (lua_isfunction(L, -1)) out->flags |= RF[k];
        lua_pop(L, 1);
    }
    ok = 1;
    g_cur_world = saved;
    lua_settop(L, t - 1);
    mods_unlock();
    return ok;
}

static int dim_render(void *ctx, int what, float partial, ModDrawList *out) {
    const char *mod = NULL;
    int ok = 0;
    (void)ctx;
    mods_lock();
    World *w = g_game.world;
    if (!w || !dim_table(w->dimension, &mod)) { mods_unlock(); return 0; }
    lua_getfield(L, -1, what == MOD_SKY_RENDERER ? "sky_renderer" : what == MOD_SKY_WEATHER ? "weather_renderer" : "cloud_renderer");
    lua_remove(L, -2);
    if (lua_isfunction(L, -1)) ok = modlua_draw_into(mod, out, partial);
    else lua_pop(L, 1);
    mods_unlock();
    return ok;
}

/* calculateCelestialAngle(worldTime, partial) / getMoonPhase(worldTime) given as functions: once a tick (above), the
 * value a thread other than the client's and the server's reads ([luagui] those two ask dim_provider_fn) */
static void dim_clock(World *w) {
    const char *mod = NULL;
    if (!w || !dim_table(w->dimension, &mod)) return;
    int t = lua_gettop(L);
    lua_getfield(L, t, "celestial_angle");
    if (lua_isfunction(L, -1)) {
        lua_pushnumber(L, (double)w->info.world_time);
        lua_pushnumber(L, 1.0);   /* World.calculateSkylightSubtracted(1.0F)'s */
        if (modlua_call_as(mod, 2, 1)) {
            if (lua_isnumber(L, -1)) mods_dimension_set_celestial(w->dimension, (float)lua_tonumber(L, -1));
            lua_pop(L, 1);
        }
    } else lua_pop(L, 1);
    lua_getfield(L, t, "moon_phase");
    if (lua_isfunction(L, -1)) {
        lua_pushnumber(L, (double)w->info.world_time);
        if (modlua_call_as(mod, 1, 1)) {
            if (lua_isnumber(L, -1)) mods_dimension_set_moon(w->dimension, (int)lua_tonumber(L, -1) & 7);
            lua_pop(L, 1);
        }
    } else lua_pop(L, 1);
    lua_settop(L, t - 1);
}

/* [luagui] world.c: WorldProvider.calculateCelestialAngle(worldTime, partialTicks) (what 0) and getMoonPhase(worldTime)
 * (what 1) of a Lua dimension that gives them as functions, called whenever the world asks - on the client's and the
 * server's threads; the last answer is kept per side for the same world, time and partial (the sky asks several
 * times a frame) */
static int dim_provider_fn(World *w, int what, float partial, float *out) {
    static struct { World *w; int dim, has; int64_t time; float partial, v; } cache[2][2];
    const char *mod = NULL;
    int side = w && w->is_remote, ok = 0;
    if (!w || !L || what < 0 || what > 1) return 0;
    if (side ? !thread_is_client() : !on_server_thread()) return 0;   /* another thread: dim_clock's value */
    const ModDimensionDef *d = mods_dimension_by_id(w->dimension);
    if (!d || d->java > 0) return 0;
    if (what) partial = 0.0f;
    if (cache[what][side].w == w && cache[what][side].dim == w->dimension && cache[what][side].time == w->info.world_time
        && cache[what][side].partial == partial) {
        if (cache[what][side].has) *out = cache[what][side].v;
        return cache[what][side].has;
    }
    mods_lock();
    if (dim_table(w->dimension, &mod)) {
        lua_getfield(L, -1, what ? "moon_phase" : "celestial_angle");
        lua_remove(L, -2);
        if (lua_isfunction(L, -1)) {
            World *saved = g_cur_world;
            g_cur_world = w;
            lua_pushnumber(L, (double)w->info.world_time);
            if (!what) lua_pushnumber(L, partial);
            if (modlua_call_as(mod, what ? 1 : 2, 1)) {
                if (lua_isnumber(L, -1)) { *out = (float)lua_tonumber(L, -1); ok = 1; }
                lua_pop(L, 1);
            }
            g_cur_world = saved;
        } else lua_pop(L, 1);
    }
    mods_unlock();
    cache[what][side].w = w;
    cache[what][side].dim = w->dimension;
    cache[what][side].time = w->info.world_time;
    cache[what][side].partial = partial;
    cache[what][side].has = ok;
    cache[what][side].v = ok ? *out : 0.0f;
    return ok;
}

static void dim_clock_listener(void *ctx, ModEvent *ev) {
    (void)ctx;
    if (ev->i0 != 1) return;                                   /* the end of the tick */
    if (ev->type == MOD_EV_WORLD_TICK) dim_clock(ev->w);
    else if (!on_server_thread()) dim_clock(g_game.world);     /* the client's world, on the client's tick */
}

static int g_dim_sky, g_dim_clocked;   /* the Lua sky front end is registered; its clock listens */
static void dim_sky_install(int clock) {
    int *sky = &g_dim_sky, *clocked = &g_dim_clocked;
    if (!*sky) {
        ModSkyHooks h;
        memset(&h, 0, sizeof h);
        h.frame = dim_frame;
        h.render = dim_render;
        mods_sky_hooks(&h);
        *sky = 1;
    }
    if (clock && !*clocked) {
        mods_listen(MOD_EV_WORLD_TICK, MOD_PRIO_HIGHEST, 1, dim_clock_listener, NULL);
        mods_listen(MOD_EV_TICK, MOD_PRIO_HIGHEST, 1, dim_clock_listener, NULL);
        *clocked = 1;
    }
    if (clock) g_mods_provider_fn_hook = dim_provider_fn;   /* [luagui] */
}

static int l_dimension_register(lua_State *ls) {
    ModDimensionDef d;
    const char *err = NULL, *s;
    static const char *const GENS[] = { "overworld", "flat", "nether", "end", "custom", NULL };
    int gen = -1;
    if (!g_loading) return luaL_error(ls, "dimensions can only be registered while the mod loads");
    luaL_checktype(ls, 1, LUA_TTABLE);
    memset(&d, 0, sizeof d);
    snprintf(d.mod, sizeof d.mod, "%s", cur_mod(ls));
    snprintf(d.name, sizeof d.name, "%s", tstr(ls, 1, "name", ""));
    snprintf(d.display, sizeof d.display, "%s", tstr(ls, 1, "display_name", ""));
    snprintf(d.flat_preset, sizeof d.flat_preset, "%s", tstr(ls, 1, "flat_preset", ""));
    d.id = (int)tnum(ls, 1, "id", 0);
    s = tstr(ls, 1, "generator", "overworld");
    for (int i = 0; GENS[i]; i++) if (!strcmp(GENS[i], s)) gen = i;
    if (gen < 0) return luaL_error(ls, "unknown generator \"%s\" (overworld, flat, nether, end or custom)", s);
    d.generator = gen;
    if (gen == MOD_GEN_CUSTOM) {
        /* sc.worldgen.generator's name: "mod:name", or a bare name in this mod's own namespace */
        const char *cg = tstr(ls, 1, "chunk_generator", "");
        if (!cg[0]) return luaL_error(ls, "a custom generator names its chunk generator (chunk_generator = \"...\")");
        if (strchr(cg, ':')) snprintf(d.generator_id, sizeof d.generator_id, "%s", cg);
        else snprintf(d.generator_id, sizeof d.generator_id, "%s:%s", d.mod, cg);
    }
    /* luareg: the dimension's one biome (BiomeProviderSingle) - a number, or a biome's name, a Lua mod's included;
     * an overworld generator without one has the overworld's layers */
    lua_getfield(ls, 1, "biome");
    if (lua_type(ls, -1) == LUA_TSTRING) {
        d.biome = mods_reg_biome_id(lua_tostring(ls, -1));
        if (d.biome < 0) return luaL_error(ls, "no biome \"%s\" (register it first)", lua_tostring(ls, -1));
    } else d.biome = lua_isnumber(ls, -1) ? (int)lua_tonumber(ls, -1) : gen == MOD_GEN_CUSTOM ? 1 : 0;
    lua_pop(ls, 1);
    d.has_sky = tbool(ls, 1, "has_sky", gen != MOD_GEN_NETHER);
    d.surface = tbool(ls, 1, "surface", gen == MOD_GEN_OVERWORLD || gen == MOD_GEN_FLAT || gen == MOD_GEN_CUSTOM);
    /* [luaevents] the rest of WorldProvider / IRenderHandler: each of these a fixed value or a function of the
     * frame (getSkyColor, getFogColor, calcSunriseSunsetColors, getVoidFogYFactor), of the time
     * (calculateCelestialAngle, getMoonPhase), or a renderer drawing in the engine's place (setSkyRenderer,
     * setCloudRenderer, setWeatherRenderer) */
    static const char *const FNS[] = {"sky_color", "fog_color", "sunrise_color", "sky_renderer", "cloud_renderer",
                                      "weather_renderer", "celestial_angle", "moon_phase", "void_fog_factor", NULL};
    int has_fn = 0, sky_fields = 0;
    for (int i = 0; FNS[i]; i++) {
        lua_getfield(ls, 1, FNS[i]);
        int ty = lua_type(ls, -1);
        lua_pop(ls, 1);
        int fn_only = i >= 3 && i <= 5;
        if (ty == LUA_TFUNCTION) { has_fn = 1; if (i != 6 && i != 7) sky_fields = 1; }
        else if (ty != LUA_TNIL && fn_only) return luaL_error(ls, "%s must be a function", FNS[i]);
        else if (ty != LUA_TNIL && ty != LUA_TNUMBER && !(i == 2 && ty == LUA_TBOOLEAN))
            return luaL_error(ls, "%s must be a number or a function", FNS[i]);
        else if (ty != LUA_TNIL && (i == 0 || i == 2 || i == 8)) sky_fields = 1;
    }
    lua_getfield(ls, 1, "sky_color");
    d.sky_color = lua_type(ls, -1) == LUA_TNUMBER ? (int)lua_tonumber(ls, -1) : -1;
    lua_pop(ls, 1);
    lua_getfield(ls, 1, "fog_color");
    d.fog_color = lua_type(ls, -1) == LUA_TNUMBER ? (int)lua_tonumber(ls, -1) : -1;
    lua_pop(ls, 1);
    lua_getfield(ls, 1, "celestial_angle");
    if (lua_type(ls, -1) == LUA_TNUMBER) { d.celestial_fixed = 1; d.celestial = (float)lua_tonumber(ls, -1); }
    lua_pop(ls, 1);
    lua_getfield(ls, 1, "moon_phase");
    if (lua_type(ls, -1) == LUA_TNUMBER) { d.moon_fixed = 1; d.moon_phase = (int)lua_tonumber(ls, -1) & 7; }
    lua_pop(ls, 1);
    d.light_brightness = (float)tnum(ls, 1, "light_brightness", gen == MOD_GEN_NETHER ? 0.1 : 0.0);
    d.respawn_here = tbool(ls, 1, "respawn_here", 1);
    if (!mods_queue_dimension(&d, &err)) return luaL_error(ls, "%s", err);
    if (has_fn || sky_fields) {
        char key[160];
        snprintf(key, sizeof key, "%s:%s", d.mod, d.name);
        reg_get(&K_DIMS);
        lua_createtable(ls, 0, 12);
        for (int i = 0; FNS[i]; i++) { lua_getfield(ls, 1, FNS[i]); lua_setfield(ls, -2, FNS[i]); }
        lua_pushstring(ls, d.mod); lua_setfield(ls, -2, "mod");
        lua_pushboolean(ls, sky_fields); lua_setfield(ls, -2, "sky");
        lua_setfield(ls, -2, key);
        lua_pop(ls, 1);
        dim_sky_install(has_fn);
    }
    lua_pushinteger(ls, d.id);
    return 1;
}

/* [luaevents] sc.dimensions.id("mod:name" or "name") -> the dimension's number now (a dimension that asked for no
 * number is given the world's as the world opens, and moves aside for one a Forge mod registers by number) */
static int l_dimension_id(lua_State *ls) {
    const char *n = luaL_checkstring(ls, 1);
    char full[160];
    if (strchr(n, ':')) snprintf(full, sizeof full, "%s", n); else snprintf(full, sizeof full, "%s:%s", cur_mod(ls), n);
    int id = mods_dimension_id_of(full);
    if (id == MOD_DIM_NONE) lua_pushnil(ls); else lua_pushinteger(ls, id);
    return 1;
}

/* sc.gui.register (mod_lua_ent.c's, which is the one registered, keeps the definition for server windows too) */
int modlua_l_gui_register(lua_State *ls) {
    ModGuiDef d;
    const char *err = NULL;
    if (!g_loading) return luaL_error(ls, "screens can only be registered while the mod loads");
    luaL_checktype(ls, 1, LUA_TTABLE);
    memset(&d, 0, sizeof d);
    snprintf(d.mod, sizeof d.mod, "%s", cur_mod(ls));
    snprintf(d.name, sizeof d.name, "%s", tstr(ls, 1, "name", ""));
    snprintf(d.title, sizeof d.title, "%s", tstr(ls, 1, "title", d.name));
    d.rows = (int)tnum(ls, 1, "rows", 3);
    lua_getfield(ls, 1, "on_click");
    d.has_click = lua_isfunction(ls, -1);
    lua_pop(ls, 1);
    if (!mods_queue_gui(&d, &err)) return luaL_error(ls, "%s", err);
    if (d.has_click) {
        char key[160];
        snprintf(key, sizeof key, "%s:%s", d.mod, d.name);
        reg_get(&K_GUIS);
        lua_createtable(ls, 0, 2);
        lua_getfield(ls, 1, "on_click");
        lua_setfield(ls, -2, "on_click");
        lua_pushstring(ls, cur_mod(ls));
        lua_setfield(ls, -2, "mod");
        lua_setfield(ls, -2, key);
        lua_pop(ls, 1);
    }
    lua_pushfstring(ls, "%s:%s", d.mod, d.name);
    return 1;
}

/* sc.gui.open("name"): EntityPlayer.openGui on the client side - the screen shown there and nowhere else. With a
 * player named, or from server code, mod_lua_ent.c's (modlua_ent_l_gui_open, the one registered) opens it as a server
 * window for that player instead, remote or the host, which is FML's openGui for an EntityPlayerMP; this is what it
 * falls back to. Refused outside a callback for the same reason sc.world is: that is when we are certainly on the game
 * thread with a world open. */
int modlua_l_gui_open(lua_State *ls) {
    const char *name = luaL_checkstring(ls, 1);
    const ModGuiDef *d;
    if (g_loading) return luaL_error(ls, "sc.gui.open cannot be called while the mod loads: there is no world yet");
    need_world(ls);
    d = mods_gui_find(cur_mod(ls), name);
    if (!d) return luaL_error(ls, "no screen named \"%s\" is registered by this mod", name);
    if (on_server_thread()) { client_op(d->index, NULL); return 0; }
    if (!mods_open_gui(d->index)) return luaL_error(ls, "the screen could not be opened");
    return 0;
}

/* sc.player.change_dimension(id): Entity.changeDimension for the local player. The id is the one
 * sc.dimensions.register returned, or -1, 0 and 1 for the nether, the overworld and the end - a mod may send a
 * player to a vanilla dimension exactly as Forge's TeleporterDimensionMod does. */
static int l_player_change_dimension(lua_State *ls) {
    int dim;
    const char *err = NULL;
    if (lua_type(ls, 1) == LUA_TSTRING) {   /* [luaevents] a dimension by its name, whatever number it has now */
        char full[160];
        const char *n = lua_tostring(ls, 1);
        if (strchr(n, ':')) snprintf(full, sizeof full, "%s", n); else snprintf(full, sizeof full, "%s:%s", cur_mod(ls), n);
        dim = mods_dimension_id_of(full);
        if (dim == MOD_DIM_NONE) return luaL_error(ls, "no dimension \"%s\"", full);
    } else dim = (int)luaL_checknumber(ls, 1);
    if (g_loading) return luaL_error(ls, "sc.player.change_dimension cannot be called while the mod loads");
    need_world(ls);
    if (!mods_change_dimension(dim, &err)) return luaL_error(ls, "%s", err);
    return 0;
}

/* sc.world.*: only valid while an event or an item callback is running, because that is the only time there is a
 * world to talk about and the only time we are certainly on the game thread. */
/* Every block and item name crossing into Lua is a full "namespace:name". Vanilla's registry names carry no
 * namespace internally and a mod's carry their own, so this is the one place the two are made to look alike -
 * a mod that compares against "minecraft:stone" is then right about every block there is. */
/* Each full name is made once and kept in the registry (a registry ref per block and item id; 0 = not made yet):
 * a mod that looks at thousands of blocks a frame - sc.world.get_block in a draw handler - then gets the interned
 * string back instead of formatting and hashing it again every call. A registered id's name never changes. */
static int g_block_name_ref[4096], g_item_name_ref[4096];

static void push_full_name(lua_State *ls, int *refs, int id, const char *name) {
    int cache = id >= 0 && id < 4096;
    if (cache && refs[id] > 0) { lua_rawgeti(ls, LUA_REGISTRYINDEX, refs[id]); return; }
    if (strchr(name, ':')) lua_pushstring(ls, name);
    else lua_pushfstring(ls, "minecraft:%s", name);
    if (cache) { lua_pushvalue(ls, -1); refs[id] = luaL_ref(ls, LUA_REGISTRYINDEX); }
}

void push_block_name(lua_State *ls, const Block *b) {
    if (!b || !b->name) { lua_pushliteral(ls, ""); return; }
    push_full_name(ls, g_block_name_ref, b->id, b->name);
}
void push_item_name(lua_State *ls, const Item *it) {
    if (!it || !it->name) { lua_pushliteral(ls, ""); return; }
    push_full_name(ls, g_item_name_ref, it->id, it->name);
}

/* arg_world: the optional trailing dimension (below) */

World *need_world(lua_State *ls) {
    if (!g_cur_world) luaL_error(ls, "sc.world is only available inside an event handler");
    return g_cur_world;
}

static int l_world_get_block(lua_State *ls) {
    World *w = arg_world(ls, 4);
    int x = (int)luaL_checknumber(ls, 1), y = (int)luaL_checknumber(ls, 2), z = (int)luaL_checknumber(ls, 3);
    push_block_name(ls, bs_block(world_get_state(w, x, y, z)));
    return 1;
}

static int l_world_set_block(lua_State *ls) {
    World *w = arg_world(ls, 5);
    int x = (int)luaL_checknumber(ls, 1), y = (int)luaL_checknumber(ls, 2), z = (int)luaL_checknumber(ls, 3);
    const char *name = luaL_checkstring(ls, 4);
    const Block *b = block_by_name(name);
    if (!b) return luaL_error(ls, "no such block \"%s\"", name);
    lua_pushboolean(ls, world_set_state(w, x, y, z, b->default_state, 3));
    return 1;
}

/* sc.creative.tab { name = "...", display_name = "...", icon = "mod:item" } - Forge's new CreativeTabs(modid),
 * with getTabIconItem. The name defaults to the mod's own id, which is the tab an item lands on when it names
 * none, so the common case is one call with no arguments at all - or none, since registering an item creates
 * that tab anyway. */
static int l_creative_tab(lua_State *ls) {
    const char *err = NULL, *id, *label, *icon;
    if (!g_loading) return luaL_error(ls, "creative tabs can only be declared while the mod loads");
    luaL_checktype(ls, 1, LUA_TTABLE);
    id = tstr(ls, 1, "name", cur_mod(ls));
    label = tstr(ls, 1, "display_name", "");
    icon = tstr(ls, 1, "icon", "");
    if (!mods_creative_tab_declare(cur_mod(ls), id, label, icon, &err)) return luaL_error(ls, "%s", err);
    lua_pushstring(ls, id);
    return 1;
}

/* ================================================================ the rest of the API
 * What a Forge mod reaches through its registries, its event bus and the game's own objects, in the shape a Lua
 * mod uses: every function below names the Forge call it stands for. Worlds are addressed by dimension number; a
 * function that takes an optional trailing dimension uses the world the event being handled belongs to when it
 * is left out, and the overworld outside any event (a scheduled task, a command run from the console). */

extern int (*g_mods_command_hook)(const char *name, const char *sender, Entity *who, World *w, int perm, int argc,
                                  char **argv, void (*reply)(void *ctx, const char *text), void *ctx);

static const char K_SCHED = 0;      /* array of {at = tick, fn, mod, dim, id} */
static const char K_COMMANDS = 0;   /* name (or an alias) -> {fn, mod, usage, permission, aliases, complete, check} */
static const char K_CCOMMANDS = 0;  /* [luaevents] the client's commands (ClientCommandHandler), the same shape */
static const char K_CONFIG = 0;     /* mod -> {values...} */
static const char K_NET = 0;        /* "mod:channel" -> {fn, mod} */
static long long g_tick_count;
static int g_sched_next = 1;

World *world_for(int dim) {
    World *w = server_is_running() ? sv_world(dim) : NULL;
    if (!w && g_game.world && g_game.world->dimension == dim) w = g_game.world;
    return w;
}

/* the world of an optional dimension argument at idx, else the event's, else the overworld */
World *arg_world(lua_State *ls, int idx) {
    World *w;
    if (lua_isnumber(ls, idx)) {
        int dim = (int)lua_tonumber(ls, idx);
        if (!(w = world_for(dim))) luaL_error(ls, "dimension %d is not loaded", dim);
        return w;
    }
    if (g_cur_world) return g_cur_world;
    if ((w = world_for(0)) != NULL) return w;
    luaL_error(ls, "there is no world loaded");
    return NULL;
}

static void push_type_name(lua_State *ls, const Entity *e) {
    if (e->kind == ENT_PLAYER) lua_pushliteral(ls, "minecraft:player");
    else if (e->type && e->type->name && strchr(e->type->name, ':')) lua_pushstring(ls, e->type->name);
    else lua_pushfstring(ls, "minecraft:%s", e->type && e->type->name ? e->type->name : "unknown");
}

/* An entity as Lua sees it: a snapshot, not a handle - sc.entities.* take the id back to change it */
void push_entity(lua_State *ls, Entity *e) {
    if (!e) { lua_pushnil(ls); return; }
    lua_createtable(ls, 0, 12);
    lua_pushinteger(ls, e->id); lua_setfield(ls, -2, "id");
    push_type_name(ls, e); lua_setfield(ls, -2, "type");
    lua_pushnumber(ls, e->posX); lua_setfield(ls, -2, "x");
    lua_pushnumber(ls, e->posY); lua_setfield(ls, -2, "y");
    lua_pushnumber(ls, e->posZ); lua_setfield(ls, -2, "z");
    lua_pushnumber(ls, e->motionX); lua_setfield(ls, -2, "motion_x");
    lua_pushnumber(ls, e->motionY); lua_setfield(ls, -2, "motion_y");
    lua_pushnumber(ls, e->motionZ); lua_setfield(ls, -2, "motion_z");
    lua_pushnumber(ls, e->rotationYaw); lua_setfield(ls, -2, "yaw");
    lua_pushnumber(ls, e->rotationPitch); lua_setfield(ls, -2, "pitch");
    lua_pushinteger(ls, e->world ? e->world->dimension : e->dimension); lua_setfield(ls, -2, "dimension");
    lua_pushnumber(ls, e->health); lua_setfield(ls, -2, "health");
    lua_pushboolean(ls, e->isDead); lua_setfield(ls, -2, "dead");
    if (e->kind == ENT_PLAYER) { lua_pushstring(ls, entity_player_name(e)); lua_setfield(ls, -2, "player"); }
    /* getHeldItemMainhand / getHeldItemOffhand: what an interaction is made with */
    for (int h = 0; h < 2 && (e->lv || e->player); h++) {
        const ItemStack *s = entity_equipment(e, h ? EQ_OFFHAND : EQ_MAINHAND);
        if (stack_empty(s) || !item_by_id(s->id)) continue;
        push_item_name(ls, item_by_id(s->id));
        lua_setfield(ls, -2, h ? "off_hand" : "main_hand");
    }
    if (e->kind == ENT_ITEM || !stack_empty(&e->item)) {
        const Item *it = item_by_id(e->item.id);
        if (it) { push_item_name(ls, it); lua_setfield(ls, -2, "item"); lua_pushinteger(ls, e->item.count); lua_setfield(ls, -2, "count"); }
    }
}

static Entity *arg_entity(lua_State *ls, int idx, int dim_idx) {
    World *w = arg_world(ls, dim_idx);
    int id = (int)luaL_checknumber(ls, idx);
    Entity *e = world_entity_by_id(w, id);
    if (!e) luaL_error(ls, "no entity %d in dimension %d", id, w->dimension);
    return e;
}

Player *arg_player(lua_State *ls, int idx, ServerPlayer **spo) {
    const char *name = luaL_checkstring(ls, idx);
    ServerPlayer *sp = server_is_running() ? sv_player_by_name(name) : NULL;
    if (spo) *spo = sp;
    if (sp && sp->p) return sp->p;
    if (g_game.player && !strcmp(entity_player_name(&g_game.player->e), name)) return g_game.player;
    luaL_error(ls, "no player called \"%s\"", name);
    return NULL;
}

/* "mod:item" or "mod:item@meta" -> a stack */
static ItemStack arg_stack(lua_State *ls, int idx, int count) {
    const char *spec = luaL_checkstring(ls, idx);
    char name[160];
    const char *at = strchr(spec, '@');
    size_t n = at ? (size_t)(at - spec) : strlen(spec);
    const Item *it;
    if (n >= sizeof name) luaL_error(ls, "item name too long");
    memcpy(name, spec, n);
    name[n] = 0;
    if (!(it = item_by_name(name)) || it->id == 0) luaL_error(ls, "no such item \"%s\"", name);
    return stack_make(it->id, count, at ? atoi(at + 1) : 0);
}

/* ---------------------------------------------------------------- sc.command, sc.schedule */

/* sc.command(line [, dim]): a vanilla command, run as the server console (MinecraftServer.getCommandManager()
 * .executeCommand(server, line)) - particles, effects, titles, scoreboards: everything /help lists */
static int l_command(lua_State *ls) {
    const char *line = luaL_checkstring(ls, 1);
    World *w = arg_world(ls, 2);
    lua_pushinteger(ls, commands_execute_console_in(&g_game, w, line));
    return 1;
}

/* sc.schedule(ticks, fn) -> id: fn runs that many game ticks from now, in the world context it was scheduled from */
static int l_schedule(lua_State *ls) {
    int ticks = (int)luaL_checknumber(ls, 1);
    int id = g_sched_next++;
    luaL_checktype(ls, 2, LUA_TFUNCTION);
    if (ticks < 0) ticks = 0;
    reg_get(&K_SCHED);
    lua_createtable(ls, 0, 5);
    lua_pushnumber(ls, (lua_Number)(g_tick_count + ticks)); lua_setfield(ls, -2, "at");
    lua_pushvalue(ls, 2); lua_setfield(ls, -2, "fn");
    lua_pushstring(ls, cur_mod(ls)); lua_setfield(ls, -2, "mod");
    lua_pushinteger(ls, g_cur_world ? g_cur_world->dimension : 0); lua_setfield(ls, -2, "dim");
    lua_rawseti(ls, -2, id);
    lua_pop(ls, 1);
    lua_pushinteger(ls, id);
    return 1;
}

static int l_cancel(lua_State *ls) {
    int id = (int)luaL_checknumber(ls, 1);
    reg_get(&K_SCHED);
    lua_pushnil(ls);
    lua_rawseti(ls, -2, id);
    lua_pop(ls, 1);
    return 0;
}

/* the scheduler's clock: the end of every game tick */
static void sched_tick(void *ctx, ModEvent *ev) {
    int ids[256], n = 0;
    (void)ctx;
    if (!L || ev->i0 != 1) return;
    g_tick_count++;
    reg_get(&K_SCHED);
    lua_pushnil(L);
    while (lua_next(L, -2) && n < 256) {
        lua_getfield(L, -1, "at");
        if (lua_tonumber(L, -1) <= (lua_Number)g_tick_count) ids[n++] = (int)lua_tonumber(L, -3);
        lua_pop(L, 2);
    }
    for (int i = 0; i < n; i++) {
        World *saved = g_cur_world;
        const char *mod;
        lua_rawgeti(L, -1, ids[i]);
        if (!lua_istable(L, -1)) { lua_pop(L, 1); continue; }
        lua_pushnil(L);
        lua_rawseti(L, -3, ids[i]);                 /* once: gone before it runs, so it may schedule itself again */
        lua_getfield(L, -1, "mod");
        mod = lua_tostring(L, -1);
        mod_enter(mod ? mod : "");
        lua_pop(L, 1);
        lua_getfield(L, -1, "dim");
        g_cur_world = world_for((int)lua_tonumber(L, -1));
        lua_pop(L, 1);
        if (!mod_is_broken(g_cur_mod)) {
            lua_getfield(L, -1, "fn");
            protected_call(0, 0, g_cur_mod);
        }
        lua_pop(L, 1);
        g_cur_world = saved;
        mod_leave();
    }
    lua_pop(L, 1);
}

/* [luagui] ForgeChunkManager.forceChunk / unforceChunk's ForceChunkEvent / UnforceChunkEvent, posted by a Lua mod's
 * ticket (mod_lua_sys.lua Ticket:force / :unforce): __sys.ticket_event(ticket, dim, cx, cz, force) */
int modlua_l_ticket_event(lua_State *ls) {
    int force = lua_toboolean(ls, 5);
    int dim = (int)luaL_checknumber(ls, 2), cx = (int)luaL_checknumber(ls, 3), cz = (int)luaL_checknumber(ls, 4);
    if (!lua_istable(ls, 1)) return 0;
    lua_getfield(ls, 1, "mod");
    char mod[64];
    snprintf(mod, sizeof mod, "%s", lua_tostring(ls, -1) ? lua_tostring(ls, -1) : "");
    lua_pop(ls, 1);
    lua_getfield(ls, 1, "ttype");
    int type = (int)lua_tonumber(ls, -1);
    lua_pop(ls, 1);
    /* [forgegui] Forge has one bus: the Forge layer's handlers hear the Lua mods' tickets too (and the Lua handlers the
     * Forge mods', forge_ext.c n_ticket_event) */
    if (g_forge_ticket_event_hook) g_forge_ticket_event_hook(force, dim, cx, cz, mod, type);
    if (!mods_listened(force ? MOD_EV_FORCE_CHUNK : MOD_EV_UNFORCE_CHUNK)) return 0;
    World *w = modlua_server_world(dim);
    lua_pushvalue(ls, 1);
    int ref = luaL_ref(ls, LUA_REGISTRYINDEX);
    char saved[64];
    snprintf(saved, sizeof saved, "%s", g_cur_mod);
    mods_event_chunk_force(force, w, dim, cx, cz, mod, ref, type);
    snprintf(g_cur_mod, sizeof g_cur_mod, "%s", saved);
    luaL_unref(ls, LUA_REGISTRYINDEX, ref);
    return 0;
}

/* ---------------------------------------------------------------- sc.commands */

/* [luagui] which registry modlua_command_names / modlua_command_complete read: the server's commands, or the client's
 * while ClientCommandHandler completes (modlua_client_complete) */
static const char *g_cmd_reg;

/* sc.commands.register { name = "heal", usage = "/heal [player]", permission = 2, run = function(ctx) ... end }
 * - CommandBase, with ICommand.execute as run. ctx: sender, args, player (when a player ran it), x/y/z,
 * dimension, reply(text). run returns nothing or true for success, false for failure, or a string to say. */
static int l_command_register(lua_State *ls) {
    const char *name;
    int client;
    luaL_checktype(ls, 1, LUA_TTABLE);
    name = tstr(ls, 1, "name", "");
    if (!name[0] || strchr(name, ' ') || strchr(name, '/')) return luaL_error(ls, "a command needs a name without spaces or slashes");
    client = tbool(ls, 1, "client", 0);   /* [luaevents] ClientCommandHandler.registerCommand */
    lua_getfield(ls, 1, "run");
    if (!lua_isfunction(ls, -1)) return luaL_error(ls, "a command needs a run function");
    /* [luaevents] ICommand.getAliases, getTabCompletions and checkPermission */
    static const char *const FNS[] = {"complete", "check_permission"};
    for (int i = 0; i < 2; i++) {
        lua_getfield(ls, 1, FNS[i]);
        if (!lua_isnil(ls, -1) && !lua_isfunction(ls, -1)) return luaL_error(ls, "%s must be a function", FNS[i]);
        lua_pop(ls, 1);
    }
    lua_getfield(ls, 1, "aliases");
    int aliases = lua_gettop(ls);
    if (!lua_isnil(ls, aliases) && !lua_istable(ls, aliases)) return luaL_error(ls, "aliases must be a list of names");
    for (int i = 1; lua_istable(ls, aliases) && i <= (int)lua_objlen(ls, aliases); i++) {
        lua_rawgeti(ls, aliases, i);
        const char *a = lua_tostring(ls, -1);
        lua_pop(ls, 1);
        if (!a || !a[0] || strchr(a, ' ') || strchr(a, '/')) return luaL_error(ls, "alias %d is not a command name", i);
    }
    reg_get(client ? &K_CCOMMANDS : &K_COMMANDS);
    int reg = lua_gettop(ls);
    lua_getfield(ls, reg, name);
    if (!lua_isnil(ls, -1)) return luaL_error(ls, "the command \"%s\" is already registered", name);
    lua_pop(ls, 1);
    /* the dispatcher runs vanilla's command of a name before a mod's: this one would never run */
    if (!client && commands_owner(name) && !strcmp(commands_owner(name), "minecraft"))
        log_warn("mods: %s registers /%s, which is a vanilla command: vanilla's runs, and the mod's never does", cur_mod(ls), name);
    lua_createtable(ls, 0, 8);
    lua_pushvalue(ls, aliases - 1); lua_setfield(ls, -2, "fn");
    lua_pushstring(ls, cur_mod(ls)); lua_setfield(ls, -2, "mod");
    lua_pushstring(ls, name); lua_setfield(ls, -2, "name");
    lua_pushstring(ls, tstr(ls, 1, "usage", "")); lua_setfield(ls, -2, "usage");
    lua_pushinteger(ls, (int)tnum(ls, 1, "permission", 0)); lua_setfield(ls, -2, "permission");
    lua_getfield(ls, 1, "complete"); lua_setfield(ls, -2, "complete");
    lua_getfield(ls, 1, "check_permission"); lua_setfield(ls, -2, "check");
    lua_pushboolean(ls, client); lua_setfield(ls, -2, "client");
    lua_pushvalue(ls, -1);
    lua_setfield(ls, reg, name);
    /* each alias names the same command; one taken already (vanilla's, or another mod's) is left to its owner, as
     * CommandHandler.registerCommand skips an alias already in the command map */
    for (int i = 1; lua_istable(ls, aliases) && i <= (int)lua_objlen(ls, aliases); i++) {
        lua_rawgeti(ls, aliases, i);
        const char *a = lua_tostring(ls, -1);
        lua_getfield(ls, reg, a);
        int taken = !lua_isnil(ls, -1) || (!client && commands_owner(a) && !strcmp(commands_owner(a), "minecraft"));
        lua_pop(ls, 1);
        if (!taken) { lua_pushvalue(ls, -2); lua_setfield(ls, reg, a); }
        lua_pop(ls, 1);
    }
    lua_settop(ls, aliases - 2);
    return 0;
}

/* [luaevents] the context a command's functions get */
static void push_command_ctx(const char *sender, Entity *who, World *w, int perm, int argc, char **argv) {
    lua_createtable(L, 0, 9);
    lua_pushstring(L, sender ? sender : "@"); lua_setfield(L, -2, "sender");
    lua_createtable(L, argc, 0);
    for (int i = 0; i < argc; i++) { lua_pushstring(L, argv[i]); lua_rawseti(L, -2, i + 1); }
    lua_setfield(L, -2, "args");
    if (who && who->kind == ENT_PLAYER) { lua_pushstring(L, entity_player_name(who)); lua_setfield(L, -2, "player"); }
    if (who) {
        lua_pushnumber(L, who->posX); lua_setfield(L, -2, "x");
        lua_pushnumber(L, who->posY); lua_setfield(L, -2, "y");
        lua_pushnumber(L, who->posZ); lua_setfield(L, -2, "z");
    }
    lua_pushinteger(L, w ? w->dimension : 0); lua_setfield(L, -2, "dimension");
    lua_pushinteger(L, perm); lua_setfield(L, -2, "permission");
}

/* ICommand.checkPermission: the command's check_permission(ctx) when it has one, else CommandBase's
 * sender.canUseCommand(getRequiredPermissionLevel()); the command's table on the stack at t */
static int command_permitted(int t, const char *sender, Entity *who, World *w, int perm) {
    lua_getfield(L, t, "check");
    if (!lua_isfunction(L, -1)) {
        lua_pop(L, 1);
        lua_getfield(L, t, "permission");
        int need = (int)lua_tonumber(L, -1);
        lua_pop(L, 1);
        return perm >= need;
    }
    lua_getfield(L, t, "mod");
    char mod[64];
    snprintf(mod, sizeof mod, "%s", lua_tostring(L, -1) ? lua_tostring(L, -1) : "");
    lua_pop(L, 1);
    World *saved = g_cur_world;
    g_cur_world = w;
    push_command_ctx(sender, who, w, perm, 0, NULL);
    int ok = 0;
    if (modlua_call_as(mod, 1, 1)) { ok = lua_toboolean(L, -1); lua_pop(L, 1); }
    g_cur_world = saved;
    return ok;
}

/* the command names (and aliases) the sender may use that start with prefix */
static int modlua_command_names(const char *sender, Entity *who, World *w, int perm, const char *prefix, char out[][64], int max) {
    int n = 0;
    size_t pl = prefix ? strlen(prefix) : 0;
    if (!L) return 0;
    mods_lock();
    reg_get(g_cmd_reg ? g_cmd_reg : &K_COMMANDS);   /* [luagui] or the client's (modlua_client_complete) */
    int reg = lua_gettop(L);
    lua_pushnil(L);
    while (lua_next(L, reg) && n < max) {
        if (lua_type(L, -2) == LUA_TSTRING && lua_istable(L, -1)) {
            const char *nm = lua_tostring(L, -2);
            int match = 1;
            for (size_t i = 0; i < pl && match; i++) match = nm[i] && (nm[i] | 32) == (prefix[i] | 32);
            if (match && command_permitted(lua_gettop(L), sender, who, w, perm)) snprintf(out[n++], 64, "%s", nm);
        }
        lua_pop(L, 1);
    }
    lua_settop(L, reg - 1);
    mods_unlock();
    return n;
}

/* ICommand.getTabCompletions: the command's complete(ctx), a list of candidates for the last argument */
static int modlua_command_complete(const char *name, const char *sender, Entity *who, World *w, int perm, int argc,
                                   char **argv, char out[][64], int max) {
    int n = 0;
    if (!L) return 0;
    mods_lock();
    reg_get(g_cmd_reg ? g_cmd_reg : &K_COMMANDS);   /* [luagui] or the client's (modlua_client_complete) */
    lua_getfield(L, -1, name);
    int t = lua_gettop(L);
    if (lua_istable(L, t) && command_permitted(t, sender, who, w, perm)) {
        lua_getfield(L, t, "mod");
        char mod[64];
        snprintf(mod, sizeof mod, "%s", lua_tostring(L, -1) ? lua_tostring(L, -1) : "");
        lua_pop(L, 1);
        lua_getfield(L, t, "complete");
        if (lua_isfunction(L, -1)) {
            World *saved = g_cur_world;
            g_cur_world = w;
            push_command_ctx(sender, who, w, perm, argc, argv);
            if (modlua_call_as(mod, 1, 1)) {
                for (int i = 1; lua_istable(L, -1) && i <= (int)lua_objlen(L, -1) && n < max; i++) {
                    lua_rawgeti(L, -1, i);
                    if (lua_type(L, -1) == LUA_TSTRING) snprintf(out[n++], 64, "%s", lua_tostring(L, -1));
                    lua_pop(L, 1);
                }
                lua_pop(L, 1);
            }
            g_cur_world = saved;
        } else lua_pop(L, 1);
    }
    lua_settop(L, t - 2);
    mods_unlock();
    return n;
}

static void client_command_reply(void *ctx, const char *text) { (void)ctx; game_chat(&g_game, "%s", text); }


/* ClientCommandHandler.autoComplete(leftOfCursor) without its "/": CommandHandler.getTabCompletions over the client
 * commands - the names the player may use that start with the word (each "\u00a77/name\u00a7r"), or the named
 * command's completions of its last argument (each "\u00a77...\u00a7r") */
static int modlua_client_complete(const char *line, char out[][64], int max) {
    char buf[512], *argv[64], cand[64][64];
    int argc = 0, n, k = 0;
    if (!L || !line) return 0;
    snprintf(buf, sizeof buf, "%s", line);
    for (char *p = buf; argc < 64; ) {   /* input.split(" ", -1) */
        argv[argc++] = p;
        char *sp = strchr(p, ' ');
        if (!sp) break;
        *sp = 0;
        p = sp + 1;
    }
    Entity *who = g_game.player ? &g_game.player->e : NULL;
    const char *sender = who ? entity_player_name(who) : "@";
    g_cmd_reg = &K_CCOMMANDS;
    if (argc == 1) n = modlua_command_names(sender, who, g_game.world, 4, argv[0], cand, 64);
    else n = modlua_command_complete(argv[0], sender, who, g_game.world, 4, argc - 1, argv + 1, cand, 64);
    g_cmd_reg = NULL;
    for (int i = 0; i < n && k < max; i++) {
        if (argc > 1) {   /* the last word's matches, as the server's completions of a Lua command are filtered */
            const char *last = argv[argc - 1];
            size_t ll = strlen(last);
            int match = 1;
            for (size_t j = 0; j < ll && match; j++) match = cand[i][j] && (cand[i][j] | 32) == (last[j] | 32);
            if (!match) continue;
        }
        snprintf(out[k++], 64, "\xC2\xA7" "7%s%s\xC2\xA7" "r", argc == 1 ? "/" : "", cand[i]);
    }
    return k;
}

/* ClientCommandHandler.executeCommand: a typed "/name args" (the slash gone); 1 when it was a client command */
static int modlua_command_run(const char *table, const char *name, const char *sender, Entity *who, World *w, int perm,
                              int argc, char **argv, void (*reply)(void *ctx, const char *text), void *ctx);
static int modlua_client_command(const char *line) {
    char buf[512], *argv[64];
    int argc = 0, is;
    if (!L || !line) return 0;
    snprintf(buf, sizeof buf, "%s", line);
    for (char *p = buf; argc < 64; ) {   /* split(" ") as CommandHandler does */
        argv[argc++] = p;
        char *sp = strchr(p, ' ');
        if (!sp) break;
        *sp = 0;
        p = sp + 1;
    }
    mods_lock();
    reg_get(&K_CCOMMANDS);
    lua_getfield(L, -1, argv[0]);
    is = lua_istable(L, -1);
    lua_pop(L, 2);
    mods_unlock();
    if (!is) return 0;
    /* the client's own permission: ClientCommandHandler asks only the command's checkPermission */
    Entity *who = g_game.player ? &g_game.player->e : NULL;
    modlua_command_run(&K_CCOMMANDS, argv[0], who ? entity_player_name(who) : "@", who, g_game.world, 4, argc - 1,
                       argv + 1, client_command_reply, NULL);
    return 1;
}

typedef struct { void (*reply)(void *ctx, const char *text); void *ctx; } ReplyTo;

static int l_reply(lua_State *ls) {
    ReplyTo *r = (ReplyTo *)lua_touserdata(ls, lua_upvalueindex(1));
    const char *text = luaL_checkstring(ls, 1);
    if (r && r->reply) r->reply(r->ctx, text);
    return 0;
}

/* commands.c commands_owner: the mod that registered /name, or NULL */
static const char *modlua_command_owner(const char *name) {
    static char mod[64];
    const char *r = NULL;
    if (!L || !name) return NULL;
    mods_lock();
    reg_get(&K_COMMANDS);
    lua_getfield(L, -1, name);
    if (lua_istable(L, -1)) {
        lua_getfield(L, -1, "mod");
        snprintf(mod, sizeof mod, "%s", lua_isstring(L, -1) ? lua_tostring(L, -1) : "?");
        lua_pop(L, 1);
        r = mod;
    }
    lua_pop(L, 2);
    mods_unlock();
    return r;
}

/* the dispatcher's hook (commands.c): -1 when no mod has the command */
static int modlua_command_locked(const char *table, const char *name, const char *sender, Entity *who, World *w, int perm,
                                 int argc, char **argv, void (*reply)(void *ctx, const char *text), void *ctx);
/* the entries into Lua that are not events each take the bus lock (mods.h, mods_lock) */
static int modlua_command(const char *name, const char *sender, Entity *who, World *w, int perm, int argc, char **argv,
                          void (*reply)(void *ctx, const char *text), void *ctx) {
    int r;
    mods_lock();
    r = modlua_command_locked(&K_COMMANDS, name, sender, who, w, perm, argc, argv, reply, ctx);
    mods_unlock();
    return r;
}

/* [luaevents] the same against the client's commands (ClientCommandHandler) */
static int modlua_command_run(const char *table, const char *name, const char *sender, Entity *who, World *w, int perm,
                              int argc, char **argv, void (*reply)(void *ctx, const char *text), void *ctx) {
    int r;
    mods_lock();
    r = modlua_command_locked(table, name, sender, who, w, perm, argc, argv, reply, ctx);
    mods_unlock();
    return r;
}

static int modlua_command_locked(const char *table, const char *name, const char *sender, Entity *who, World *w, int perm,
                                 int argc, char **argv, void (*reply)(void *ctx, const char *text), void *ctx) {
    ReplyTo to;
    int ok = 1;
    const char *mod;
    World *saved = g_cur_world;
    if (!L) return -1;
    reg_get(table);
    lua_getfield(L, -1, name);
    if (!lua_istable(L, -1)) { lua_pop(L, 2); return -1; }
    if (!command_permitted(lua_gettop(L), sender, who, w, perm)) {
        /* CommandHandler.executeCommand: checkPermission false is commands.generic.permission, in red */
        char line[512];
        snprintf(line, sizeof line, "\xc2\xa7" "c%s", i18n_fmt("commands.generic.permission"));
        reply(ctx, line);
        lua_pop(L, 2);
        return 0;
    }
    lua_getfield(L, -1, "mod");
    mod = lua_tostring(L, -1);
    mod_enter(mod ? mod : "");
    lua_pop(L, 1);
    if (mod_is_broken(g_cur_mod)) { lua_pop(L, 2); mod_leave(); return 0; }
    g_cur_world = w;
    lua_getfield(L, -1, "fn");
    push_command_ctx(sender, who, w, perm, argc, argv);
    lua_getfield(L, -3, "name");
    lua_setfield(L, -2, "command");   /* [luaevents] the command's own name, when it was typed by an alias */
    lua_pushstring(L, name);
    lua_setfield(L, -2, "alias");
    to.reply = reply;
    to.ctx = ctx;
    lua_pushlightuserdata(L, &to);
    lua_pushcclosure(L, l_reply, 1);
    lua_setfield(L, -2, "reply");
    if (protected_call(1, 1, g_cur_mod)) {
        if (lua_isstring(L, -1)) reply(ctx, lua_tostring(L, -1));
        else if (lua_isboolean(L, -1) && !lua_toboolean(L, -1)) {
            /* a failure says what a CommandBase throwing WrongUsageException(getUsage(sender)) says: "Usage: ..."
             * in red (commands.generic.usage), when the command has a usage. Saying nothing left a bare /copper
             * looking like a command that was never reached. */
            const char *usage;
            ok = 0;
            lua_getfield(L, -2, "usage");
            usage = lua_tostring(L, -1);
            if (usage && usage[0]) {
                char line[640];
                snprintf(line, sizeof line, "\xc2\xa7" "c%s", i18n_fmt("commands.generic.usage", usage));
                reply(ctx, line);
            }
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
    } else {
        /* any other exception: commands.generic.exception, in red */
        char line[512];
        snprintf(line, sizeof line, "\xc2\xa7" "c%s", i18n_fmt("commands.generic.exception"));
        reply(ctx, line);
        ok = 0;
    }
    lua_pop(L, 2);
    g_cur_world = saved;
    mod_leave();
    return ok;
}

/* ---------------------------------------------------------------- sc.recipes, sc.oredict */

/* sc.recipes.shaped { result = "mod:item", count = 1, pattern = {"III", " S ", " S "}, key = {I = "ore:ingotCopper",
 * S = "minecraft:stick"} } - GameRegistry.addShapedRecipe / ShapedOreRecipe */
/* [luaevents] a recipe's nbt = {...}: the output's tag (an NBT-carrying result, as CraftingHelper.getItemStack's "nbt") */
static void recipe_nbt(lua_State *ls) {
    lua_getfield(ls, 1, "nbt");
    if (lua_istable(ls, -1)) crafting_last_result_nbt(modlua_to_nbt(ls, -1, "tag"));
    else if (!lua_isnil(ls, -1)) { lua_pop(ls, 1); luaL_error(ls, "nbt must be a table"); return; }
    lua_pop(ls, 1);
}

static int l_recipe_shaped(lua_State *ls) {
    const char *cells[9], *err = NULL, *rows[3];
    int w = 0, h = 0;
    luaL_checktype(ls, 1, LUA_TTABLE);
    lua_getfield(ls, 1, "pattern");
    if (!lua_istable(ls, -1)) return luaL_error(ls, "a shaped recipe needs a pattern: a list of up to three strings");
    h = (int)lua_objlen(ls, -1);
    if (h < 1 || h > 3) return luaL_error(ls, "a pattern has 1 to 3 rows");
    for (int r = 0; r < h; r++) {
        lua_rawgeti(ls, -1, r + 1);
        rows[r] = lua_tostring(ls, -1);
        lua_pop(ls, 1);
        if (!rows[r] || !rows[r][0] || strlen(rows[r]) > 3) return luaL_error(ls, "pattern rows are 1 to 3 characters");
        if (r == 0) w = (int)strlen(rows[r]);
        else if ((int)strlen(rows[r]) != w) return luaL_error(ls, "pattern rows must all be the same length");
    }
    lua_getfield(ls, 1, "key");
    if (!lua_istable(ls, -1)) return luaL_error(ls, "a shaped recipe needs a key table");
    for (int r = 0; r < h; r++)
        for (int c = 0; c < w; c++) {
            char k[2] = {rows[r][c], 0};
            if (k[0] == ' ') { cells[r * w + c] = ""; continue; }
            lua_getfield(ls, -1, k);
            cells[r * w + c] = lua_tostring(ls, -1);
            lua_pop(ls, 1);
            if (!cells[r * w + c]) return luaL_error(ls, "the pattern uses '%s', which the key does not define", k);
        }
    if (!crafting_add_shaped(tstr(ls, 1, "result", ""), (int)tnum(ls, 1, "count", 1), w, h, cells, &err))
        return luaL_error(ls, "%s", err);
    lua_pop(ls, 2);
    recipe_nbt(ls);
    return 0;
}

/* sc.recipes.shapeless { result = "...", count = 1, ingredients = {"mod:a", "ore:b"} } - addShapelessRecipe */
static int l_recipe_shapeless(lua_State *ls) {
    const char *ings[9], *err = NULL;
    int n;
    luaL_checktype(ls, 1, LUA_TTABLE);
    lua_getfield(ls, 1, "ingredients");
    if (!lua_istable(ls, -1)) return luaL_error(ls, "a shapeless recipe needs an ingredients list");
    n = (int)lua_objlen(ls, -1);
    if (n < 1 || n > 9) return luaL_error(ls, "a shapeless recipe takes 1 to 9 ingredients");
    for (int i = 0; i < n; i++) {
        lua_rawgeti(ls, -1, i + 1);
        ings[i] = lua_tostring(ls, -1);
        lua_pop(ls, 1);
        if (!ings[i]) return luaL_error(ls, "ingredient %d is not a name", i + 1);
    }
    if (!crafting_add_shapeless(tstr(ls, 1, "result", ""), (int)tnum(ls, 1, "count", 1), ings, n, &err))
        return luaL_error(ls, "%s", err);
    lua_pop(ls, 1);
    recipe_nbt(ls);
    return 0;
}

/* [luaevents] sc.recipes.remove("mod:recipe") or sc.recipes.remove{output = "mod:item[@meta]"}: IForgeRegistryModifiable
 * .remove on the recipe registry - a recipe by its name, or every recipe that makes the item. Returns how many went
 * (nil while the mods load: the removal waits for the table, and applies to the mods' JSON recipes too) */
static int l_recipe_remove(lua_State *ls) {
    int n;
    if (lua_type(ls, 1) == LUA_TSTRING) n = crafting_remove(lua_tostring(ls, 1), 0);
    else {
        luaL_checktype(ls, 1, LUA_TTABLE);
        const char *out = tstr(ls, 1, "output", "");
        if (!out[0]) return luaL_error(ls, "sc.recipes.remove takes a recipe's name or {output = item}");
        n = crafting_remove(out, 1);
    }
    if (n < 0) lua_pushnil(ls); else lua_pushinteger(ls, n);
    return 1;
}

static const char K_RECIPES = 0;    /* [luaevents] custom recipes by handle, conditions and factories by "mod:name" */

/* sc.recipes.custom{name, matches = fn(grid) -> bool, result = fn(grid) -> stack, remaining = fn(grid) -> stacks}: an
 * IRecipe of the mod's own (matches, getCraftingResult, getRemainingItems); grid: {width, height, stack...} */
static int l_recipe_custom(lua_State *ls) {
    luaL_checktype(ls, 1, LUA_TTABLE);
    const char *name = tstr(ls, 1, "name", "");
    if (!name[0]) return luaL_error(ls, "a custom recipe needs a name");
    static const char *const F[3] = {"matches", "result", "remaining"};
    for (int i = 0; i < 3; i++) {
        lua_getfield(ls, 1, F[i]);
        int ok = lua_isfunction(ls, -1) || (i == 2 && lua_isnil(ls, -1));
        lua_pop(ls, 1);
        if (!ok) return luaL_error(ls, "a custom recipe's %s must be a function", F[i]);
    }
    reg_get(&K_RECIPES);
    lua_getfield(ls, -1, "custom");
    int handle = (int)lua_objlen(ls, -1) + 1;
    lua_createtable(ls, 0, 5);
    for (int i = 0; i < 3; i++) { lua_getfield(ls, 1, F[i]); lua_setfield(ls, -2, F[i]); }
    lua_pushstring(ls, cur_mod(ls)); lua_setfield(ls, -2, "mod");
    lua_rawseti(ls, -2, handle);
    lua_pop(ls, 2);
    char full[200];
    snprintf(full, sizeof full, strchr(name, ':') ? "%s" : "%s:%s", strchr(name, ':') ? name : cur_mod(ls), name);
    crafting_add_custom(full, handle);
    return 0;
}

/* sc.recipes.condition(name, fn(json) -> bool) and sc.recipes.factory(name, fn(json, recipe_name)): a JSON recipe's
 * "conditions" type and "type" of the mod's own ("mod:name"), _factories.json's IConditionFactory and IRecipeFactory
 * for a Lua mod. A factory registers what it makes of the JSON with sc.recipes.* (shaped, shapeless, custom). */
static int recipe_named_fn(lua_State *ls, const char *which) {
    const char *name = luaL_checkstring(ls, 1);
    luaL_checktype(ls, 2, LUA_TFUNCTION);
    char full[200];
    snprintf(full, sizeof full, strchr(name, ':') ? "%s" : "%s:%s", strchr(name, ':') ? name : cur_mod(ls), name);
    reg_get(&K_RECIPES);
    lua_getfield(ls, -1, which);
    lua_createtable(ls, 0, 2);
    lua_pushvalue(ls, 2); lua_setfield(ls, -2, "fn");
    lua_pushstring(ls, cur_mod(ls)); lua_setfield(ls, -2, "mod");
    lua_setfield(ls, -2, full);
    lua_pop(ls, 2);
    return 0;
}
static int l_recipe_condition(lua_State *ls) { return recipe_named_fn(ls, "conditions"); }
static int l_recipe_factory(lua_State *ls) { return recipe_named_fn(ls, "factories"); }

/* a stack table ({item, count, damage, nbt}) at idx as an ItemStack; empty for none */
static ItemStack stack_from_table(int idx) {
    ItemStack st = stack_make(0, 0, 0);
    idx = idx < 0 ? lua_gettop(L) + idx + 1 : idx;
    if (!lua_istable(L, idx)) return st;
    const Item *it = item_by_name(modlua_rstr(L, idx, "item", ""));
    int count = modlua_rint(L, idx, "count", 1);
    if (!it || it->id <= 0 || count <= 0) return st;
    st = stack_make(it->id, count, modlua_rint(L, idx, "damage", 0));
    lua_pushliteral(L, "nbt");
    lua_rawget(L, idx);
    if (lua_istable(L, -1)) st.tag = modlua_to_nbt(L, -1, "tag");
    lua_pop(L, 1);
    return st;
}

static void push_stack(const ItemStack *s, int index);   /* below, with the events */

static void push_grid(const ItemStack *grid, int w, int h) {
    lua_createtable(L, w * h, 2);
    lua_pushinteger(L, w); lua_setfield(L, -2, "width");
    lua_pushinteger(L, h); lua_setfield(L, -2, "height");
    for (int i = 0; i < w * h; i++) {
        push_stack(&grid[i], -1);
        if (!stack_empty(&grid[i]) && grid[i].tag) { modlua_push_nbt(L, grid[i].tag); lua_setfield(L, -2, "nbt"); }
        lua_rawseti(L, -2, i + 1);
    }
}

/* crafting.c's g_crafting_custom_hook: 0 no match, 1 a match (*out), 2 and *remaining filled */
static int modlua_recipe_custom(int handle, const ItemStack *grid, int w, int h, ItemStack *out, ItemStack *remaining) {
    int r = 0;
    char mod[64];
    if (!L) return 0;
    mods_lock();
    reg_get(&K_RECIPES);
    lua_getfield(L, -1, "custom");
    lua_rawgeti(L, -1, handle);
    int t = lua_gettop(L);
    if (lua_istable(L, t)) {
        lua_getfield(L, t, "mod");
        snprintf(mod, sizeof mod, "%s", lua_tostring(L, -1) ? lua_tostring(L, -1) : "");
        lua_pop(L, 1);
        lua_getfield(L, t, "matches");
        push_grid(grid, w, h);
        if (modlua_call_as(mod, 1, 1)) {
            int m = lua_toboolean(L, -1);
            lua_pop(L, 1);
            if (m) {
                lua_getfield(L, t, "result");
                push_grid(grid, w, h);
                if (modlua_call_as(mod, 1, 1)) {
                    *out = stack_from_table(-1);
                    lua_pop(L, 1);
                    r = 1;
                }
                if (r && remaining) {
                    lua_getfield(L, t, "remaining");
                    if (lua_isfunction(L, -1)) {
                        push_grid(grid, w, h);
                        if (modlua_call_as(mod, 1, 1)) {
                            for (int i = 0; i < w * h; i++) {
                                lua_rawgeti(L, -1, i + 1);
                                remaining[i] = stack_from_table(-1);
                                lua_pop(L, 1);
                            }
                            lua_pop(L, 1);
                            r = 2;
                        }
                    } else lua_pop(L, 1);
                }
            }
        }
    }
    lua_settop(L, t - 3);
    mods_unlock();
    return r;
}

/* the JSON text as a Lua table (sc.json.decode), pushed; nil when it does not parse */
static void push_json(const char *json) {
    lua_getglobal(L, "sc");
    lua_getfield(L, -1, "json");
    lua_getfield(L, -1, "decode");
    lua_remove(L, -2);
    lua_remove(L, -2);
    lua_pushstring(L, json ? json : "null");
    if (lua_pcall(L, 1, 1, 0) != 0) { lua_pop(L, 1); lua_pushnil(L); }
}

/* a mod's condition / factory function by its type, pushed with its mod in mod; 0 for none */
static int recipe_fn(const char *which, const char *type, char *mod, size_t n) {
    reg_get(&K_RECIPES);
    lua_getfield(L, -1, which);
    lua_getfield(L, -1, type);
    if (!lua_istable(L, -1)) { lua_pop(L, 3); return 0; }
    lua_getfield(L, -1, "mod");
    snprintf(mod, n, "%s", lua_tostring(L, -1) ? lua_tostring(L, -1) : "");
    lua_pop(L, 1);
    lua_getfield(L, -1, "fn");
    lua_replace(L, -4);
    lua_pop(L, 2);
    return 1;
}

static int modlua_recipe_condition(const char *modid, const char *type, const char *json) {
    char mod[64];
    int r = -1;
    (void)modid;
    if (!L) return -1;
    mods_lock();
    if (recipe_fn("conditions", type, mod, sizeof mod)) {
        push_json(json);
        if (modlua_call_as(mod, 1, 1)) { r = lua_toboolean(L, -1); lua_pop(L, 1); }
        else r = 0;
    }
    mods_unlock();
    return r;
}

static int modlua_recipe_factory(const char *modid, const char *type, const char *name, const char *json) {
    char mod[64];
    int r = -1;
    (void)modid;
    if (!L) return -1;
    mods_lock();
    if (recipe_fn("factories", type, mod, sizeof mod)) {
        push_json(json);
        lua_pushstring(L, name);
        r = modlua_call_as(mod, 2, 0);
    }
    mods_unlock();
    return r;
}

/* sc.recipes.smelting { input = "...", output = "...", count = 1, xp = 0.1 } - GameRegistry.addSmelting */
static int l_recipe_smelting(lua_State *ls) {
    const char *err = NULL;
    luaL_checktype(ls, 1, LUA_TTABLE);
    if (!crafting_add_smelting(tstr(ls, 1, "input", ""), tstr(ls, 1, "output", ""), (int)tnum(ls, 1, "count", 1),
                               (float)tnum(ls, 1, "xp", 0.0), &err))
        return luaL_error(ls, "%s", err);
    return 0;
}

static int l_ore_register(lua_State *ls) {
    oredict_register(luaL_checkstring(ls, 1), luaL_checkstring(ls, 2));
    return 0;
}

static int l_ore_get(lua_State *ls) {
    const char *ore = luaL_checkstring(ls, 1);
    int n = oredict_count(ore);
    lua_createtable(ls, n, 0);
    for (int i = 0; i < n; i++) { lua_pushstring(ls, oredict_entry(ore, i)); lua_rawseti(ls, -2, i + 1); }
    return 1;
}

static int l_ore_names(lua_State *ls) {
    const char *names[64];
    int n = oredict_names_of(luaL_checkstring(ls, 1), names, 64);
    lua_createtable(ls, n, 0);
    for (int i = 0; i < n; i++) { lua_pushstring(ls, names[i]); lua_rawseti(ls, -2, i + 1); }
    return 1;
}

/* ---------------------------------------------------------------- sc.worldgen */

/* sc.worldgen.ore { block = "mod:ore", dimension = 0, min_y = 0, max_y = 64, veins = 8, size = 8,
 * replace = "stone" | "netherrack" | "end_stone" } - an IWorldGenerator of WorldGenMinables */
static int l_worldgen_ore(lua_State *ls) {
    ModOreDef d;
    const char *err = NULL, *rep;
    luaL_checktype(ls, 1, LUA_TTABLE);
    memset(&d, 0, sizeof d);
    snprintf(d.block, sizeof d.block, "%s", tstr(ls, 1, "block", ""));
    d.meta = (int)tnum(ls, 1, "meta", 0);
    d.dimension = (int)tnum(ls, 1, "dimension", 0);
    d.min_y = (int)tnum(ls, 1, "min_y", 0);
    d.max_y = (int)tnum(ls, 1, "max_y", 64);
    d.veins = (int)tnum(ls, 1, "veins", 8);
    d.size = (int)tnum(ls, 1, "size", 8);
    rep = tstr(ls, 1, "replace", d.dimension == -1 ? "netherrack" : d.dimension == 1 ? "end_stone" : "stone");
    if (!strcmp(rep, "stone")) d.replace = MINABLE_STONE;
    else if (!strcmp(rep, "netherrack")) d.replace = MINABLE_NETHERRACK;
    else if (!strcmp(rep, "end_stone")) d.replace = MINABLE_END_STONE;
    else return luaL_error(ls, "replace must be stone, netherrack or end_stone");
    if (!mods_worldgen_ore_add(&d, &err)) return luaL_error(ls, "%s", err);
    return 0;
}

/* ---------------------------------------------------------------- sc.config */

/* A mod's own settings in <gamedir>/config/<mod>.cfg, one "key=value" a line (Forge's Configuration, flat):
 * sc.config.get(key, default) reads, and writes the default when the key is missing, so the file lists every
 * setting the mod has; sc.config.set(key, value); sc.config.save(). Values are strings, numbers and booleans. */
static void config_path(const char *mod, char *out, size_t n) { snprintf(out, n, "%s/config/%s.cfg", mods_game_dir(), mod); }

static void config_table(lua_State *ls, const char *mod) {
    reg_get(&K_CONFIG);
    lua_getfield(ls, -1, mod);
    if (lua_istable(ls, -1)) { lua_remove(ls, -2); return; }
    lua_pop(ls, 1);
    lua_newtable(ls);
    {
        char path[1200];
        size_t len = 0;
        char *text;
        config_path(mod, path, sizeof path);
        text = (char *)file_read(path, &len);
        if (text) {
            char *p = text;
            while (p && *p) {
                char *eol = strchr(p, 10), *eq;
                if (eol) *eol = 0;
                if (eol && eol > p && eol[-1] == 13) eol[-1] = 0;
                eq = strchr(p, '=');
                if (*p != '#' && eq) {
                    *eq = 0;
                    if (!strcmp(eq + 1, "true") || !strcmp(eq + 1, "false")) lua_pushboolean(ls, !strcmp(eq + 1, "true"));
                    else {
                        char *end;
                        double v = strtod(eq + 1, &end);
                        if (eq[1] && !*end) lua_pushnumber(ls, v); else lua_pushstring(ls, eq + 1);
                    }
                    lua_setfield(ls, -2, p);
                }
                p = eol ? eol + 1 : NULL;
            }
            free(text);
        }
    }
    lua_pushvalue(ls, -1);
    lua_setfield(ls, -3, mod);
    lua_remove(ls, -2);
}

static void cfg_append(char **buf, size_t *len, size_t *cap, const char *s) {
    size_t n = strlen(s);
    if (*len + n + 1 > *cap) {
        *cap = (*len + n + 1) * 2;
        *buf = xrealloc(*buf, *cap);
    }
    memcpy(*buf + *len, s, n + 1);
    *len += n;
}

/* the file is built in C memory, not a luaL_Buffer: walking the table with lua_next puts keys and values on the
 * stack, which a luaL_Buffer in use does not allow */
static int config_save_mod(lua_State *ls, const char *mod) {
    char path[1200], dir[1200], eol[2] = {10, 0};
    char *buf = NULL;
    size_t len = 0, cap = 0;
    int t, ok;
    config_table(ls, mod);
    t = lua_gettop(ls);
    cfg_append(&buf, &len, &cap, "# ");
    cfg_append(&buf, &len, &cap, mod);
    cfg_append(&buf, &len, &cap, "'s settings, written by the mod (sc.config); edit while the game is not running");
    cfg_append(&buf, &len, &cap, eol);
    lua_pushnil(ls);
    while (lua_next(ls, t)) {
        if (lua_type(ls, -2) == LUA_TSTRING) {
            cfg_append(&buf, &len, &cap, lua_tostring(ls, -2));
            cfg_append(&buf, &len, &cap, "=");
            if (lua_isboolean(ls, -1)) cfg_append(&buf, &len, &cap, lua_toboolean(ls, -1) ? "true" : "false");
            else if (lua_type(ls, -1) == LUA_TNUMBER) {
                char num[64];
                lua_Number v = lua_tonumber(ls, -1);
                if (v == (lua_Number)(long long)v) snprintf(num, sizeof num, "%lld", (long long)v);
                else snprintf(num, sizeof num, "%.17g", (double)v);
                cfg_append(&buf, &len, &cap, num);
            } else if (lua_type(ls, -1) == LUA_TSTRING) cfg_append(&buf, &len, &cap, lua_tostring(ls, -1));
            cfg_append(&buf, &len, &cap, eol);
        }
        lua_pop(ls, 1);
    }
    lua_pop(ls, 1);
    snprintf(dir, sizeof dir, "%s/config", mods_game_dir());
    dir_create_all(dir);
    config_path(mod, path, sizeof path);
    ok = file_write(path, (const uint8_t *)buf, len);
    free(buf);
    return ok;
}

static int l_config_get(lua_State *ls) {
    const char *key = luaL_checkstring(ls, 1);
    config_table(ls, cur_mod(ls));
    lua_getfield(ls, -1, key);
    if (lua_isnil(ls, -1) && !lua_isnoneornil(ls, 2)) {
        lua_pop(ls, 1);
        lua_pushvalue(ls, 2);
        lua_setfield(ls, -2, key);
        config_save_mod(ls, cur_mod(ls));
        lua_pushvalue(ls, 2);
    }
    return 1;
}

static int l_config_set(lua_State *ls) {
    const char *key = luaL_checkstring(ls, 1);
    luaL_checkany(ls, 2);
    config_table(ls, cur_mod(ls));
    lua_pushvalue(ls, 2);
    lua_setfield(ls, -2, key);
    lua_pop(ls, 1);
    return 0;
}

static int l_config_save(lua_State *ls) {
    lua_pushboolean(ls, config_save_mod(ls, cur_mod(ls)));
    return 1;
}

/* ---------------------------------------------------------------- sc.entities */

/* sc.entities.spawn(type, x, y, z [, dim]) -> the new entity's table - EntityList.createEntityByIDFromName +
 * World.spawnEntity, as /summon does it */
static int l_ent_spawn(lua_State *ls) {
    const char *type = luaL_checkstring(ls, 1);
    double x = luaL_checknumber(ls, 2), y = luaL_checknumber(ls, 3), z = luaL_checknumber(ls, 4);
    World *w = arg_world(ls, 5);
    Entity *e = world_spawn_mob_at(w, type, x, y, z);
    if (!e) return luaL_error(ls, "cannot spawn \"%s\"", type);
    push_entity(ls, e);
    return 1;
}

static int l_ent_get(lua_State *ls) {
    World *w = arg_world(ls, 2);
    Entity *e = world_entity_by_id(w, (int)luaL_checknumber(ls, 1));
    push_entity(ls, e && !e->isDead ? e : NULL);
    return 1;
}

/* sc.entities.near(x, y, z, radius [, type [, dim]]) -> a list of entity tables, nearest first is not promised */
static int l_ent_near(lua_State *ls) {
    double x = luaL_checknumber(ls, 1), y = luaL_checknumber(ls, 2), z = luaL_checknumber(ls, 3);
    double r = luaL_checknumber(ls, 4);
    const char *type = lua_isstring(ls, 5) ? lua_tostring(ls, 5) : NULL;
    World *w = arg_world(ls, 6);
    int n = 0;
    lua_newtable(ls);
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        double dx = e->posX - x, dy = e->posY - y, dz = e->posZ - z;
        if (e->isDead || dx * dx + dy * dy + dz * dz > r * r) continue;
        if (type) {
            push_type_name(ls, e);
            if (strcmp(lua_tostring(ls, -1), type) && strcmp(strchr(lua_tostring(ls, -1), ':') + 1, type)) { lua_pop(ls, 1); continue; }
            lua_pop(ls, 1);
        }
        push_entity(ls, e);
        lua_rawseti(ls, -2, ++n);
    }
    return 1;
}

/* sc.entities.damage(id, amount [, dim [, type [, attacker id]]]) -> whether it took the hit: attackEntityFrom
 * with DamageSource.GENERIC, one of vanilla's named sources ("inFire", "lava", "fall", "magic", ...) or, given an
 * attacker, causeMobDamage / causePlayerDamage */
static int l_ent_damage(lua_State *ls) {
    Entity *e = arg_entity(ls, 1, 3);
    float amount = (float)luaL_checknumber(ls, 2);
    const char *type = luaL_optstring(ls, 4, NULL);
    DamageSource s = ds_generic(DMG_GENERIC);
    if (!lua_isnoneornil(ls, 5)) {
        Entity *by = world_entity_by_id(e->world, (int)luaL_checknumber(ls, 5));
        if (!by) return luaL_error(ls, "no entity %d", (int)lua_tonumber(ls, 5));
        s = by->kind == ENT_PLAYER ? ds_player(by) : ds_mob(by);
    } else if (type && strcmp(type, "generic")) {
        int found = 0;
        for (int t = 1; t < 64 && !found; t++) {
            DamageSource c = ds_generic(t);
            if (c.name && !strcmp(c.name, type)) { s = c; found = 1; }
        }
        if (!found) return luaL_error(ls, "unknown damage type \"%s\"", type);
    }
    lua_pushboolean(ls, entity_attack_from(e, &s, amount));
    return 1;
}

static int l_ent_heal(lua_State *ls) {
    Entity *e = arg_entity(ls, 1, 3);
    entity_heal(e, (float)luaL_checknumber(ls, 2));
    return 0;
}

static int l_ent_kill(lua_State *ls) {
    Entity *e = arg_entity(ls, 1, 2);
    entity_attack(e, DMG_OUT_OF_WORLD, 3.4028235e38f);   /* Entity.onKillCommand */
    if (!e->lv) entity_set_dead(e);
    return 0;
}

static int l_ent_teleport(lua_State *ls) {
    Entity *e = arg_entity(ls, 1, 5);
    double x = luaL_checknumber(ls, 2), y = luaL_checknumber(ls, 3), z = luaL_checknumber(ls, 4);
    ServerPlayer *sp = e->kind == ENT_PLAYER && server_is_running() ? sv_player_of(e) : NULL;
    if (sp) sv_set_player_location(sp, x, y, z, e->rotationYaw, e->rotationPitch, 0);
    else entity_set_location_and_angles(e, x, y, z, e->rotationYaw, e->rotationPitch);
    return 0;
}

static int l_ent_motion(lua_State *ls) {
    Entity *e = arg_entity(ls, 1, 5);
    e->motionX = luaL_checknumber(ls, 2);
    e->motionY = luaL_checknumber(ls, 3);
    e->motionZ = luaL_checknumber(ls, 4);
    e->velocity_changed = 1;
    return 0;
}

/* sc.entities.effect(id, "minecraft:speed", seconds [, amplifier [, dim]]) - addPotionEffect */
static int l_ent_effect(lua_State *ls) {
    Entity *e = arg_entity(ls, 1, 5);
    const char *name = luaL_checkstring(ls, 2);
    int potion;
    /* luareg: Potion.getPotionFromResourceLocation, a mod's potion (whose id may be 0) included */
    if (!potion_lookup(strchr(name, ':') ? name : lua_pushfstring(ls, "minecraft:%s", name), &potion))
        return luaL_error(ls, "no such effect \"%s\"", name);
    if (!e->lv) return luaL_error(ls, "entity %d cannot take effects", e->id);
    entity_add_potion(e, potion, (int)(luaL_checknumber(ls, 3) * 20.0), (int)luaL_optnumber(ls, 4, 0), 0, 1);
    return 0;
}

/* sc.entities.remove_effect(id, effect [, dim]) - removePotionEffect, which a potion_remove handler may refuse */
static int l_ent_remove_effect(lua_State *ls) {
    Entity *e = arg_entity(ls, 1, 3);
    const char *name = luaL_checkstring(ls, 2);
    int potion;
    if (!potion_lookup(strchr(name, ':') ? name : lua_pushfstring(ls, "minecraft:%s", name), &potion))   /* luareg */
        return luaL_error(ls, "no such effect \"%s\"", name);
    entity_remove_potion(e, potion);
    return 0;
}

/* sc.entities.effects(id [, dim]) -> {{effect, effect_id, amplifier, seconds}, ...} - getActivePotionEffects */
static int l_ent_effects(lua_State *ls) {
    Entity *e = arg_entity(ls, 1, 2);
    int n = entity_effect_count(e);
    lua_createtable(ls, n, 0);
    for (int i = 0; i < n; i++) {
        PotionSpec ps;
        if (!entity_effect_at(e, i, &ps)) continue;
        lua_createtable(ls, 0, 4);
        if (potion_short_name(ps.potion)) { lua_pushfstring(ls, "minecraft:%s", potion_short_name(ps.potion)); lua_setfield(ls, -2, "effect"); }
        else if (mods_reg_potion_by_id(ps.potion)) { lua_pushstring(ls, mods_reg_potion_by_id(ps.potion)->full); lua_setfield(ls, -2, "effect"); }
        lua_pushinteger(ls, ps.potion); lua_setfield(ls, -2, "effect_id");
        lua_pushinteger(ls, ps.amplifier); lua_setfield(ls, -2, "amplifier");
        lua_pushnumber(ls, ps.duration / 20.0); lua_setfield(ls, -2, "seconds");
        lua_rawseti(ls, -2, i + 1);
    }
    return 1;
}

/* ---------------------------------------------------------------- sc.players */

static int l_players_list(lua_State *ls) {
    int n = 0;
    lua_newtable(ls);
    if (server_is_running())
        for (int i = 0; i < g_server.player_count; i++)
            if (g_server.players[i] && g_server.players[i]->p) { lua_pushstring(ls, g_server.players[i]->name); lua_rawseti(ls, -2, ++n); }
    return 1;
}

static int l_player_get(lua_State *ls) {
    Player *p = arg_player(ls, 1, NULL);
    push_entity(ls, &p->e);
    lua_pushinteger(ls, p->food.food_level); lua_setfield(ls, -2, "food");
    lua_pushinteger(ls, p->xp_level); lua_setfield(ls, -2, "xp_level");
    lua_pushinteger(ls, p->game_type); lua_setfield(ls, -2, "game_mode");
    lua_pushboolean(ls, p->e.sneaking); lua_setfield(ls, -2, "sneaking");
    push_item_name(ls, stack_empty(&p->main[p->current_item]) ? NULL : item_by_id(p->main[p->current_item].id));
    lua_setfield(ls, -2, "held");
    /* [bodies] where the player looks (degrees, Minecraft's: yaw 0 south, pitch down positive) */
    lua_pushnumber(ls, p->e.rotationYaw); lua_setfield(ls, -2, "yaw");
    lua_pushnumber(ls, p->e.rotationPitch); lua_setfield(ls, -2, "pitch");
    return 1;
}

/* [bodies] sc.players.take_held(name [, "off_hand" [, count]]) -> how many were taken: ItemStack.shrink on the stack in
 * the hand, as an item that places something (a boat, a minecart) uses itself up - nothing in creative mode */
static int l_player_take_held(lua_State *ls) {
    Player *p = arg_player(ls, 1, NULL);
    int off = lua_isstring(ls, 2) && !strcmp(lua_tostring(ls, 2), "off_hand");
    int n = (int)luaL_optnumber(ls, 3, 1);
    ItemStack *st = off ? &p->offhand : &p->main[p->current_item];
    if (p->game_type == 1 || stack_empty(st) || n <= 0) { lua_pushinteger(ls, 0); return 1; }
    if (n > st->count) n = st->count;
    st->count -= n;
    if (st->count <= 0) stack_free(st);
    lua_pushinteger(ls, n);
    return 1;
}

/* sc.players.give(name, "mod:item[@meta]", count) - EntityPlayer.inventory.addItemStackToInventory, the rest
 * dropped at the player's feet as /give does */
static int l_player_give(lua_State *ls) {
    Player *p = arg_player(ls, 1, NULL);
    int count = (int)luaL_optnumber(ls, 3, 1);
    ItemStack st;
    if (count < 1 || count > 64 * 36) return luaL_error(ls, "count must be 1..%d", 64 * 36);
    while (count > 0) {
        int n;
        st = arg_stack(ls, 2, 1);
        n = count < item_by_id(st.id)->max_stack ? count : item_by_id(st.id)->max_stack;
        st.count = n;
        count -= n;
        if (!player_inv_add_stack(p, &st) || st.count > 0) world_spawn_item(p->e.world, p->e.posX, p->e.posY, p->e.posZ, st);
        else stack_free(&st);
    }
    return 0;
}

static int l_player_message(lua_State *ls) {
    ServerPlayer *sp;
    Player *p = arg_player(ls, 1, &sp);
    const char *text = luaL_checkstring(ls, 2);
    if (sp) sv_send_chat_text(sp, text, 1);
    else if (p == g_game.player) client_chat(text);
    return 0;
}

static int l_player_teleport(lua_State *ls) {
    ServerPlayer *sp;
    Player *p = arg_player(ls, 1, &sp);
    double x = luaL_checknumber(ls, 2), y = luaL_checknumber(ls, 3), z = luaL_checknumber(ls, 4);
    if (lua_isnumber(ls, 5) && p->e.world && (int)lua_tonumber(ls, 5) != p->e.world->dimension) {
        const char *err = NULL;
        if (!sp) return luaL_error(ls, "this player cannot change dimension here");
        /* a teleport, not a portal: the player is put where asked, with no portal found or built */
        sv_change_dimension_ex(sp, (int)lua_tonumber(ls, 5), 0);
        (void)err;
    }
    if (sp) sv_set_player_location(sp, x, y, z, p->e.rotationYaw, p->e.rotationPitch, 0);
    else entity_set_location_and_angles(&p->e, x, y, z, p->e.rotationYaw, p->e.rotationPitch);
    return 0;
}

static int l_player_game_mode(lua_State *ls) {
    ServerPlayer *sp;
    Player *p = arg_player(ls, 1, &sp);
    int mode = (int)luaL_checknumber(ls, 2);
    if (mode < 0 || mode > 3) return luaL_error(ls, "game mode must be 0..3");
    if (sp) sv_player_set_game_type(sp, mode);
    else p->game_type = mode;
    return 0;
}

/* sc.players.inventory(name) -> {[slot] = {item, count, damage}}: InventoryPlayer's numbering, 0-35 the main
 * inventory (0-8 the hotbar), 36-39 the armour from the feet up, 40 the off hand */
static int l_player_inventory(lua_State *ls) {
    Player *p = arg_player(ls, 1, NULL);
    lua_newtable(ls);
    for (int i = 0; i < 41; i++) {
        const ItemStack *s = i < 36 ? &p->main[i] : i < 40 ? &p->armor[i - 36] : &p->offhand;
        if (stack_empty(s)) continue;
        lua_createtable(ls, 0, 3);
        push_item_name(ls, item_by_id(s->id)); lua_setfield(ls, -2, "item");
        lua_pushinteger(ls, s->count); lua_setfield(ls, -2, "count");
        lua_pushinteger(ls, s->damage); lua_setfield(ls, -2, "damage");
        lua_rawseti(ls, -2, i);
    }
    return 1;
}

/* ---------------------------------------------------------------- sc.world, the rest */

static int l_world_light(lua_State *ls) {
    World *w = arg_world(ls, 4);
    lua_pushinteger(ls, world_get_light(w, (int)luaL_checknumber(ls, 1), (int)luaL_checknumber(ls, 2), (int)luaL_checknumber(ls, 3), 1));
    return 1;
}

static int l_world_biome(lua_State *ls) {
    World *w = arg_world(ls, 3);
    int id = world_get_biome(w, (int)luaL_checknumber(ls, 1), (int)luaL_checknumber(ls, 2));
    lua_pushstring(ls, gen_biome_name(id));
    lua_pushinteger(ls, id);
    return 2;
}

static int l_world_height(lua_State *ls) {
    World *w = arg_world(ls, 3);
    lua_pushinteger(ls, world_get_height(w, (int)luaL_checknumber(ls, 1), (int)luaL_checknumber(ls, 2)));
    return 1;
}

static int l_world_time(lua_State *ls) {
    World *w = arg_world(ls, 1);
    lua_pushnumber(ls, (lua_Number)w->info.world_time);
    lua_pushnumber(ls, (lua_Number)w->info.total_time);
    return 2;
}

static int l_world_set_time(lua_State *ls) {
    World *w = arg_world(ls, 2);
    char line[64];
    snprintf(line, sizeof line, "time set %lld", (long long)luaL_checknumber(ls, 1));
    lua_pushinteger(ls, commands_execute_console_in(&g_game, w, line));   /* CommandTime: every world, and the packets */
    return 1;
}

static int l_world_weather(lua_State *ls) {
    World *w = arg_world(ls, 1);
    lua_pushboolean(ls, w->info.raining);
    lua_pushboolean(ls, w->info.thundering);
    return 2;
}

static int l_world_set_weather(lua_State *ls) {
    const char *kind = luaL_checkstring(ls, 1);
    World *w = arg_world(ls, 3);
    char line[96];
    if (strcmp(kind, "clear") && strcmp(kind, "rain") && strcmp(kind, "thunder")) return luaL_error(ls, "weather is clear, rain or thunder");
    snprintf(line, sizeof line, "weather %s %d", kind, (int)luaL_optnumber(ls, 2, 6000) / 20);
    lua_pushinteger(ls, commands_execute_console_in(&g_game, w, line));
    return 1;
}

/* sc.world.explode(x, y, z, strength [, fire [, dim]]) - World.newExplosion with no exploder */
static int l_world_explode(lua_State *ls) {
    World *w = arg_world(ls, 6);
    world_new_explosion(w, NULL, luaL_checknumber(ls, 1), luaL_checknumber(ls, 2), luaL_checknumber(ls, 3),
                        (float)luaL_checknumber(ls, 4), lua_toboolean(ls, 5), 1);
    return 0;
}

/* sc.world.drop_item(x, y, z, "mod:item[@meta]", count [, dim]) - an EntityItem */
static int l_world_drop(lua_State *ls) {
    World *w = arg_world(ls, 6);
    ItemStack st = arg_stack(ls, 4, (int)luaL_optnumber(ls, 5, 1));
    world_spawn_item(w, luaL_checknumber(ls, 1), luaL_checknumber(ls, 2), luaL_checknumber(ls, 3), st);
    return 0;
}

/* sc.world.play_sound("minecraft:block.anvil.land", x, y, z [, volume [, pitch [, dim]]]) - World.playSound to
 * everyone near, in the "master" category a mod sound defaults to */
static int l_world_sound(lua_State *ls) {
    const char *name = luaL_checkstring(ls, 1);
    World *w = arg_world(ls, 7);
    if (!strncmp(name, "minecraft:", 10)) name += 10;
    world_play_sound(w, NULL, luaL_checknumber(ls, 2), luaL_checknumber(ls, 3), luaL_checknumber(ls, 4), name, 0,
                     (float)luaL_optnumber(ls, 5, 1.0), (float)luaL_optnumber(ls, 6, 1.0));
    return 0;
}

/* sc.world.seed([dim]) -> World.getSeed as a number (exact up to 2^53), then exactly as hi (signed), lo (the unsigned
 * low 32 bits): a Lua number is a double, so a long crosses whole only in halves */
static int l_world_seed(lua_State *ls) {
    World *w = arg_world(ls, 1);
    uint64_t v = (uint64_t)w->info.seed;
    lua_pushnumber(ls, (lua_Number)w->info.seed);
    lua_pushnumber(ls, (lua_Number)(int32_t)(uint32_t)(v >> 32));
    lua_pushnumber(ls, (lua_Number)(uint32_t)v);
    return 3;
}

/* ---------------------------------------------------------------- sc.net */

/* sc.net.register(channel, fn): fn(msg) gets {data = string, player = name (on the server), remote = true on the
 * client} - SimpleNetworkWrapper.registerMessage, with the message as a string the mod encodes as it likes */
static int l_net_register(lua_State *ls) {
    const char *ch = luaL_checkstring(ls, 1);
    char key[200];
    luaL_checktype(ls, 2, LUA_TFUNCTION);
    snprintf(key, sizeof key, "%s:%s", cur_mod(ls), ch);
    reg_get(&K_NET);
    lua_createtable(ls, 0, 2);
    lua_pushvalue(ls, 2); lua_setfield(ls, -2, "fn");
    lua_pushstring(ls, cur_mod(ls)); lua_setfield(ls, -2, "mod");
    lua_setfield(ls, -2, key);
    lua_pop(ls, 1);
    return 0;
}

/* the payload: the mod id and the channel as protocol strings (a VarInt length, then UTF-8), then the bytes */
static void put_string(luaL_Buffer *b, const char *s) {
    size_t n = strlen(s);
    unsigned v = (unsigned)n;
    do {
        unsigned char c = (unsigned char)(v & 0x7F);
        v >>= 7;
        if (v) c |= 0x80;
        luaL_addchar(b, (char)c);
    } while (v);
    luaL_addlstring(b, s, n);
}

static void build_payload(lua_State *ls, const char *ch, int data_idx) {
    luaL_Buffer b;
    size_t n;
    const char *data = luaL_checklstring(ls, data_idx, &n);
    luaL_buffinit(ls, &b);
    put_string(&b, cur_mod(ls));
    put_string(&b, ch);
    luaL_addlstring(&b, data, n);
    luaL_pushresult(&b);
}

static int l_net_send_to_server(lua_State *ls) {
    size_t n;
    const char *p;
    build_payload(ls, luaL_checkstring(ls, 1), 2);
    p = lua_tolstring(ls, -1, &n);
    net_send_custom_payload("SC|net", (const uint8_t *)p, n);
    return 0;
}

static int l_net_send_to_player(lua_State *ls) {
    size_t n;
    const char *p;
    ServerPlayer *sp = server_is_running() ? sv_player_by_name(luaL_checkstring(ls, 1)) : NULL;
    if (!sp) return luaL_error(ls, "no player called \"%s\" on this server", lua_tostring(ls, 1));
    build_payload(ls, luaL_checkstring(ls, 2), 3);
    p = lua_tolstring(ls, -1, &n);
    sv_send_payload(sp, "SC|net", (const uint8_t *)p, n);
    return 0;
}

static int l_net_broadcast(lua_State *ls) {
    size_t n;
    const char *p;
    build_payload(ls, luaL_checkstring(ls, 1), 2);
    p = lua_tolstring(ls, -1, &n);
    if (server_is_running())
        for (int i = 0; i < g_server.player_count; i++)
            if (g_server.players[i]) sv_send_payload(g_server.players[i], "SC|net", (const uint8_t *)p, n);
    return 0;
}

static int get_string(const uint8_t *d, size_t len, size_t *pos, char *out, size_t cap) {
    unsigned v = 0;
    int shift = 0;
    size_t n;
    while (*pos < len) {
        unsigned char c = d[(*pos)++];
        v |= (unsigned)(c & 0x7F) << shift;
        if (!(c & 0x80)) break;
        shift += 7;
        if (shift > 28) return 0;
    }
    n = v;
    if (n >= cap || *pos + n > len) return 0;
    memcpy(out, d + *pos, n);
    out[n] = 0;
    *pos += n;
    return 1;
}

static void net_deliver_locked(const char *player, int remote, const uint8_t *data, size_t len);
static void net_deliver(const char *player, int remote, const uint8_t *data, size_t len) {
    mods_lock();
    net_deliver_locked(player, remote, data, len);
    mods_unlock();
}

static void net_deliver_locked(const char *player, int remote, const uint8_t *data, size_t len) {
    char mod[64], ch[128], key[200];
    size_t pos = 0;
    World *saved = g_cur_world;
    if (!L || !mods_active()) return;
    if (!get_string(data, len, &pos, mod, sizeof mod) || !get_string(data, len, &pos, ch, sizeof ch)) return;
    snprintf(key, sizeof key, "%s:%s", mod, ch);
    reg_get(&K_NET);
    lua_getfield(L, -1, key);
    if (!lua_istable(L, -1) || mod_is_broken(mod)) { lua_pop(L, 2); return; }
    mod_enter(mod);
    if (remote) g_cur_world = g_game.world;
    else {
        ServerPlayer *sp = player ? sv_player_by_name(player) : NULL;
        g_cur_world = sp && sp->p ? sp->p->e.world : world_for(0);
    }
    lua_getfield(L, -1, "fn");
    lua_createtable(L, 0, 3);
    lua_pushlstring(L, (const char *)data + pos, len - pos); lua_setfield(L, -2, "data");
    if (player) { lua_pushstring(L, player); lua_setfield(L, -2, "player"); }
    lua_pushboolean(L, remote); lua_setfield(L, -2, "remote");
    protected_call(1, 0, g_cur_mod);
    lua_pop(L, 2);
    g_cur_world = saved;
    mod_leave();
}

static void net_from_client(const char *player, const uint8_t *data, size_t len) { net_deliver(player, 0, data, len); }
static void net_from_server(const uint8_t *data, size_t len) { net_deliver(NULL, 1, data, len); }

static void register_more_api(void) {
    static const luaL_Reg ENTITIES[] = {
        {"spawn", l_ent_spawn}, {"get", l_ent_get}, {"near", l_ent_near}, {"damage", l_ent_damage},
        {"heal", l_ent_heal}, {"kill", l_ent_kill}, {"teleport", l_ent_teleport}, {"set_motion", l_ent_motion},
        {"effect", l_ent_effect}, {"remove_effect", l_ent_remove_effect}, {"effects", l_ent_effects}, {NULL, NULL}
    };
    static const luaL_Reg PLAYERS[] = {
        {"list", l_players_list}, {"get", l_player_get}, {"give", l_player_give}, {"message", l_player_message},
        {"teleport", l_player_teleport}, {"set_game_mode", l_player_game_mode}, {"inventory", l_player_inventory},
        {"take_held", l_player_take_held},   /* [bodies] */
        {NULL, NULL}
    };
    static const luaL_Reg WORLD[] = {
        {"light", l_world_light}, {"biome", l_world_biome}, {"height", l_world_height}, {"time", l_world_time},
        {"set_time", l_world_set_time}, {"weather", l_world_weather}, {"set_weather", l_world_set_weather},
        {"explode", l_world_explode}, {"drop_item", l_world_drop}, {"play_sound", l_world_sound}, {"seed", l_world_seed},
        {NULL, NULL}
    };
    lua_getglobal(L, "sc");
    lua_pushcfunction(L, l_command); lua_setfield(L, -2, "command");
    lua_pushcfunction(L, l_schedule); lua_setfield(L, -2, "schedule");
    lua_pushcfunction(L, l_cancel); lua_setfield(L, -2, "cancel");
    lua_newtable(L);
    lua_pushcfunction(L, l_command_register); lua_setfield(L, -2, "register");
    lua_setfield(L, -2, "commands");
    lua_newtable(L);
    lua_pushcfunction(L, l_recipe_shaped); lua_setfield(L, -2, "shaped");
    lua_pushcfunction(L, l_recipe_shapeless); lua_setfield(L, -2, "shapeless");
    lua_pushcfunction(L, l_recipe_smelting); lua_setfield(L, -2, "smelting");
    lua_pushcfunction(L, l_recipe_remove); lua_setfield(L, -2, "remove");          /* [luaevents] */
    lua_pushcfunction(L, l_recipe_custom); lua_setfield(L, -2, "custom");
    lua_pushcfunction(L, l_recipe_condition); lua_setfield(L, -2, "condition");
    lua_pushcfunction(L, l_recipe_factory); lua_setfield(L, -2, "factory");
    lua_setfield(L, -2, "recipes");
    lua_newtable(L);
    lua_pushcfunction(L, l_ore_register); lua_setfield(L, -2, "register");
    lua_pushcfunction(L, l_ore_get); lua_setfield(L, -2, "get");
    lua_pushcfunction(L, l_ore_names); lua_setfield(L, -2, "names");
    lua_setfield(L, -2, "oredict");
    lua_newtable(L);
    lua_pushcfunction(L, l_worldgen_ore); lua_setfield(L, -2, "ore");
    lua_setfield(L, -2, "worldgen");
    lua_newtable(L);
    lua_pushcfunction(L, l_config_get); lua_setfield(L, -2, "get");
    lua_pushcfunction(L, l_config_set); lua_setfield(L, -2, "set");
    lua_pushcfunction(L, l_config_save); lua_setfield(L, -2, "save");
    lua_setfield(L, -2, "config");
    lua_newtable(L);
    set_fns(L, ENTITIES);
    lua_getfield(L, -2, "entities");                  /* keep sc.entities.register */
    lua_getfield(L, -1, "register");
    lua_setfield(L, -3, "register");
    lua_pop(L, 1);
    lua_setfield(L, -2, "entities");
    lua_newtable(L);
    set_fns(L, PLAYERS);
    lua_setfield(L, -2, "players");
    lua_getfield(L, -1, "world");
    set_fns(L, WORLD);
    lua_pop(L, 1);
    lua_newtable(L);
    lua_pushcfunction(L, l_net_register); lua_setfield(L, -2, "register");
    lua_pushcfunction(L, l_net_send_to_server); lua_setfield(L, -2, "send_to_server");
    lua_pushcfunction(L, l_net_send_to_player); lua_setfield(L, -2, "send_to_player");
    lua_pushcfunction(L, l_net_broadcast); lua_setfield(L, -2, "broadcast");
    lua_setfield(L, -2, "net");
    lua_pushinteger(L, 2);
    lua_setfield(L, -2, "api_version");
    lua_pop(L, 1);
    lua_newtable(L); reg_set(&K_SCHED);
    lua_newtable(L); reg_set(&K_COMMANDS);
    lua_newtable(L); reg_set(&K_CCOMMANDS);
    lua_createtable(L, 0, 3);
    lua_newtable(L); lua_setfield(L, -2, "custom");
    lua_newtable(L); lua_setfield(L, -2, "conditions");
    lua_newtable(L); lua_setfield(L, -2, "factories");
    reg_set(&K_RECIPES);
    lua_newtable(L); reg_set(&K_CONFIG);
    lua_newtable(L); reg_set(&K_NET);
    g_tick_count = 0;
    mods_listen(MOD_EV_TICK, MOD_PRIO_LOWEST, 1, sched_tick, NULL);
    mods_listen(MOD_EV_TICK, MOD_PRIO_HIGHEST, 1, client_ops_run, NULL);
    g_mods_command_hook = modlua_command;
    g_mods_command_owner_hook = modlua_command_owner;
    g_mods_command_names_hook = modlua_command_names;       /* [luaevents] */
    g_mods_command_complete_hook = modlua_command_complete;
    g_mods_client_command_hook = modlua_client_command;
    g_mods_client_complete_hook = modlua_client_complete;   /* [luagui] */
    g_crafting_custom_hook = modlua_recipe_custom;
    g_crafting_condition_hook = modlua_recipe_condition;
    g_crafting_factory_hook = modlua_recipe_factory;
    g_mods_net_server_hook = net_from_client;
    g_mods_net_client_hook = net_from_server;
}

static const luaL_Reg SC_FUNCS[] = {
    {"log", l_log}, {"chat", l_chat}, {"on", l_on}, {NULL, NULL}
};
static const luaL_Reg SC_WORLD[] = {
    {"get_block", l_world_get_block}, {"set_block", l_world_set_block}, {NULL, NULL}
};

/* ---------------------------------------------------------------- the sandbox */

static int l_print(lua_State *ls) { return l_log(ls); }

/* Everything in _G that is not named here is deleted. Enumerating what stays rather than what goes is the point:
 * a LuaJIT upgrade that adds a global arrives closed, not open. */
static const char *const KEEP_GLOBALS[] = {
    "_G", "_VERSION", "assert", "collectgarbage", "error", "getmetatable", "ipairs", "load", "loadstring",
    "next", "pairs", "pcall", "rawequal", "rawget", "rawset", "select", "setmetatable", "tonumber",
    "tostring", "type", "unpack", "xpcall", "coroutine", "string", "table", "math", "bit", "jit", "os", "sc",
    "print", "newproxy", "setfenv", "getfenv", NULL
};
static const char *const KEEP_OS[] = { "time", "clock", "date", "difftime", NULL };

static int in_list(const char *const *list, const char *s) {
    for (int i = 0; list[i]; i++) if (!strcmp(list[i], s)) return 1;
    return 0;
}

/* Deletes every key of the table at the top of the stack that `keep` does not name. Collected first and deleted
 * afterwards: lua_next over a table being modified is undefined. */
static void prune_table(const char *const *keep) {
    char names[128][64];
    int n = 0;
    lua_pushnil(L);
    while (lua_next(L, -2)) {
        if (lua_type(L, -2) == LUA_TSTRING && n < 128) {
            const char *k = lua_tostring(L, -2);
            if (!in_list(keep, k)) snprintf(names[n++], sizeof names[0], "%s", k);
        }
        lua_pop(L, 1);
    }
    for (int i = 0; i < n; i++) {
        lua_pushnil(L);
        lua_setfield(L, -2, names[i]);
    }
}

int modlua_available(void) { return 1; }

/* An error with no protected call around it - an engine hook calling into the API without the boundary - ends
 * the process in LuaJIT, whatever happens next; at least say what it was. */
static int on_panic(lua_State *ls) {
    log_warn("mods: a Lua error escaped every handler (the game cannot continue): %s",
             lua_tostring(ls, -1) ? lua_tostring(ls, -1) : "?");
    return 0;
}

/* luaL_newstate() returns NULL only when LuaJIT cannot set itself up: no memory it can map where it needs it (a
 * LuaJIT built without GC64 on x64 wants its heap in the low 2 GB), or no secure random seed for its allocator. */
static void log_lua_null(void) {
    log_warn("mods: luaL_newstate() returned NULL: LuaJIT could not map memory it can use or seed its "
             "allocator - mods are disabled, the rest of the game is unaffected");
}

/* ------------------------------------------------------------------ OpenBSD: BTCFI
 *
 * OpenBSD 7.4 turned on hardware branch-target control-flow integrity in userland - IBT on amd64, BTI on arm64,
 * "BTCFI" between them.  An indirect call or jump whose target is not a landing pad (endbr64 / bti) raises
 * SIGILL with si_code ILL_BTCFI, and the kernel enforces it for the whole process unless the executable carries
 * the PT_OPENBSD_NOBTCFI program header.
 *
 * LuaJIT is exactly the sort of thing that trips over this.  Its interpreter is hand-written assembly with a
 * threaded dispatch - every bytecode ends in an indirect jump - and its JIT emits machine code at run time; both
 * predate IBT.  Upstream grew landing pads in 2025 (LJ_ABI_BRANCH_TRACK, from -DLUAJIT_ENABLE_CET_BR plus a
 * toolchain that sets __CET__ or __ARM_FEATURE_BTI_DEFAULT; see src/lj_arch.h in LuaJIT), and OpenBSD's
 * lang/luajit has built it that way since 2025-10 on amd64 and 2025-11 on arm64.  A LuaJIT older than that, or
 * one built without the flag, faults on the very first VM entry - which is inside luaL_newstate, during startup.
 *
 * Note what does NOT help: turning the JIT compiler off.  The interpreter is the assembly with the indirect
 * dispatch in it, so an interpreter-only LuaJIT built without landing pads faults in exactly the same place.
 *
 * So the runtime asks, rather than assuming.  The first entry into LuaJIT happens with SIGILL caught: create the
 * state, then run a hot loop, which exercises the interpreter's dispatch and forces one trace to be compiled and
 * executed, so the JIT's own emitter is covered too.  If it faults, the state is abandoned, the Lua layer is
 * switched off for the rest of the run and the log says why.  Mods are optional - mods.c treats a runtime that
 * will not open as "no mods", which it already had to for a build with no LuaJIT at all - so the game carries on.
 * The point is that it carries on, and that nobody has to work out what a bare SIGILL at startup meant.
 *
 * Catching the fault and longjmping out of the handler is only defensible because of what happens next: nothing.
 * The half-built lua_State is never touched again, no further call reaches LuaJIT, and the few hundred kilobytes
 * it had mapped are leaked once.  Everywhere except OpenBSD this compiles to a plain luaL_newstate().
 *
 * None of this was testable where it was written - see docs/manual ch. 2, "BTCFI". */
#ifdef __OpenBSD__

#include <setjmp.h>
#include <signal.h>

static sigjmp_buf g_ill_jmp;
static volatile sig_atomic_t g_ill_code;

static void on_sigill(int sig, siginfo_t *si, void *uap) {
    (void)sig; (void)uap;
    g_ill_code = si ? (sig_atomic_t)si->si_code : 0;
    siglongjmp(g_ill_jmp, 1);
}

/* The chunk the probe runs.  1000 iterations is well past LuaJIT's default hotloop threshold (56), so the loop
 * is recorded, compiled and then run as a trace; "local" only, because the libraries are not open yet. */
static const char LUA_PROBE[] = "local x = 0 for i = 1, 1000 do x = x + i end return x";

static lua_State *lua_state_new_guarded(void) {
    static lua_State *volatile s;            /* volatile and static: it must survive siglongjmp */
    struct sigaction sa, old;
    int faulted;

    s = NULL;
    g_ill_code = -1;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_sigill;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGILL, &sa, &old) == -1) return luaL_newstate();   /* no handler, no probe */

    faulted = sigsetjmp(g_ill_jmp, 1);
    if (!faulted) {
        s = luaL_newstate();
        if (s && luaL_loadstring(s, LUA_PROBE) == 0) lua_pcall(s, 0, 1, 0);
    }
    sigaction(SIGILL, &old, NULL);
    if (!faulted) {
        if (s) lua_settop(s, 0);
        else log_lua_null();
        return s;
    }

    log_warn("mods: LuaJIT died with SIGILL while the Lua runtime was being created - mods are disabled, the "
             "rest of the game is unaffected.");
#ifdef ILL_BTCFI
    if (g_ill_code != ILL_BTCFI)
        log_warn("mods: the fault code was %d, not ILL_BTCFI (%d) - so this may be something other than the "
                 "branch-tracking fault described below, and is worth reporting either way.",
                 (int)g_ill_code, ILL_BTCFI);
#endif
    log_warn("mods: this is OpenBSD branch-target control-flow integrity (BTCFI: IBT on amd64, BTI on arm64). "
             "The LuaJIT on this machine has no landing pads in its interpreter, so the first indirect branch "
             "into it is an illegal instruction.  Confirm with: ktrace -f ktrace.out <this command>; "
             "kdump -f ktrace.out | grep ILL_BTCFI");
    log_warn("mods: to fix it, best first - (1) update LuaJIT: OpenBSD's lang/luajit has been built with "
             "-DLUAJIT_ENABLE_CET_BR since 2025-10, so \"pkg_add -u luajit\" and rebuild; (2) build SlopCraft "
             "with LDEXTRA=-Wl,-z,nobtcfi, which turns BTCFI off for the whole process - it gets the mods back "
             "and gives up the hardening for every other library in the client, so it is the last resort. "
             "The Makefile does (2) by itself when the LuaJIT it finds dies like this (tools/gen/luacheck.sh).");
    return NULL;
}

#else
static lua_State *lua_state_new_guarded(void) {
    lua_State *s = luaL_newstate();
    if (!s) log_lua_null();
    return s;
}
#endif /* __OpenBSD__ */

/* the script op "mem": what the Lua heap holds, under the bus lock (the server's thread may be running Lua) */
long modlua_memory_kb(void) {
    if (!L) return 0;
    mods_lock();
    long kb = (long)lua_gc(L, LUA_GCCOUNT, 0);
    mods_unlock();
    return kb;
}

int modlua_open(void) {
    static int refused;                  /* a runtime that faulted once is not asked a second time */
    if (L) return 1;
    if (refused) return 0;
    L = lua_state_new_guarded();
    if (!L) { refused = 1; return 0; }
    lua_atpanic(L, on_panic);
    luaL_openlibs(L);

    /* keep debug.traceback before debug goes: the error boundary needs it and a mod must not be able to swap it */
    lua_getglobal(L, "debug");
    lua_getfield(L, -1, "traceback");
    reg_set(&K_TRACEBACK);
    lua_pop(L, 1);

    /* sc.* */
    lua_newtable(L);
    set_fns(L, SC_FUNCS);
    lua_newtable(L);
    lua_pushcfunction(L, l_block_register);
    lua_setfield(L, -2, "register");
    lua_setfield(L, -2, "blocks");
    lua_newtable(L);
    lua_pushcfunction(L, l_item_register);
    lua_setfield(L, -2, "register");
    lua_setfield(L, -2, "items");
    lua_newtable(L);
    lua_pushcfunction(L, l_creative_tab);
    lua_setfield(L, -2, "tab");
    lua_setfield(L, -2, "creative");
    lua_newtable(L);
    lua_pushcfunction(L, modlua_mob_l_entity_register);   /* models and AI, then modlua_l_entity_register */
    lua_setfield(L, -2, "register");
    lua_setfield(L, -2, "entities");
    lua_newtable(L);
    lua_pushcfunction(L, l_dimension_register);
    lua_setfield(L, -2, "register");
    lua_pushcfunction(L, l_dimension_id);
    lua_setfield(L, -2, "id");
    lua_setfield(L, -2, "dimensions");
    lua_newtable(L);
    /* mod_lua_ent.c's: server windows, then modlua_l_gui_register / modlua_l_gui_open */
    lua_pushcfunction(L, modlua_ent_l_gui_register);
    lua_setfield(L, -2, "register");
    lua_pushcfunction(L, modlua_ent_l_gui_open);
    lua_setfield(L, -2, "open");
    lua_setfield(L, -2, "gui");
    lua_newtable(L);
    lua_pushcfunction(L, l_player_change_dimension);
    lua_setfield(L, -2, "change_dimension");
    lua_setfield(L, -2, "player");
    lua_newtable(L);
    set_fns(L, SC_WORLD);
    lua_setfield(L, -2, "world");
    lua_pushstring(L, "1.12.2");
    lua_setfield(L, -2, "mc_version");
    lua_pushinteger(L, 1);
    lua_setfield(L, -2, "api_version");
    lua_setglobal(L, "sc");

    lua_pushcfunction(L, l_print);
    lua_setglobal(L, "print");

    lua_getglobal(L, "_G");
    prune_table(KEEP_GLOBALS);
    lua_pop(L, 1);
    lua_getglobal(L, "os");
    if (lua_istable(L, -1)) prune_table(KEEP_OS);
    lua_pop(L, 1);
    /* [luaevents] the strings' metatable, whose __index is the real string library, out of reach: s:format() works
     * as ever, getmetatable("") is false (sandbox_view) */
    lua_pushliteral(L, "");
    if (lua_getmetatable(L, -1)) {
        lua_pushboolean(L, 0);
        lua_setfield(L, -2, "__metatable");
        lua_pop(L, 1);
    }
    lua_pop(L, 1);

    lua_newtable(L); reg_set(&K_HANDLERS);
    lua_newtable(L); reg_set(&K_BROKEN);
    lua_newtable(L); reg_set(&K_ITEMS);
    lua_newtable(L); reg_set(&K_ENTITIES);
    lua_newtable(L); reg_set(&K_GUIS);
    lua_newtable(L); reg_set(&K_DIMS);
    lua_createtable(L, 0, 3);
    for (int i = 0; i < 3; i++) {
        static const char *const P[3] = {"init", "ready", "shutdown"};
        lua_newtable(L);
        lua_setfield(L, -2, P[i]);
    }
    reg_set(&K_LIFECYCLE);
    register_more_api();
    modlua_ext_open();
    modlua_reg_open();     /* luareg: mod_lua_reg.c */
    modlua_portal_open();  /* portal.h: mod_lua_portal.c */
    return 1;
}

void modlua_close(void) {
    if (!L) return;
    modlua_ext_close();
    modlua_reg_close();    /* luareg */
    modlua_portal_close(); /* portal.h */
    g_mods_command_hook = NULL;
    g_mods_command_owner_hook = NULL;
    g_mods_command_names_hook = NULL;          /* [luaevents] */
    g_mods_command_complete_hook = NULL;
    g_mods_client_command_hook = NULL;
    g_mods_client_complete_hook = NULL;   /* [luagui] */
    if (g_mods_provider_fn_hook == dim_provider_fn) g_mods_provider_fn_hook = NULL;
    g_crafting_custom_hook = NULL;
    g_crafting_condition_hook = NULL;
    g_crafting_factory_hook = NULL;
    g_mods_net_server_hook = NULL;
    g_mods_net_client_hook = NULL;
    for (int i = 0; i < g_client_op_count; i++) free(g_client_ops[i].text);
    free(g_client_ops);
    g_client_ops = NULL;
    g_client_op_count = g_client_op_cap = 0;
    memset(g_block_name_ref, 0, sizeof g_block_name_ref);   /* the refs die with the state */
    g_dim_clocked = 0;      /* [luaevents] its listeners go with mods_listeners_clear; the sky hooks stay (they ask L) */
    memset(g_item_name_ref, 0, sizeof g_item_name_ref);
    lua_close(L);
    L = NULL;
}

/* ---------------------------------------------------------------- [luaevents] each mod's view of what is shared
 *
 * The libraries every mod reads - sc and everything under it, string, table, math, bit, coroutine, os, jit - are one
 * set of tables in the one Lua state. Reached through a plain __index, a mod could write into them (sc.on = nil,
 * string.format = mine) and every mod after it would call what it left. So a mod sees each of them through a proxy
 * of its own: reads go through to the real table (an __index chain of tables, which the JIT follows as it does any
 * table), a write raises "read-only", and rawset on a proxy reaches only that mod's proxy. A table under a library
 * (sc.blocks, sc.world) is a proxy too. The one exception is the one ch. 19 documents: a coremod, while it loads
 * (sc.core open), may replace sc.* functions for every mod, as FML's coremods patch classes before any mod sees
 * them - its write goes to the real table.
 *
 * The three ways around a view are closed with it: getfenv(0) or getfenv of a C function answers the caller's own
 * environment rather than the state's real globals, and a chunk made by load / loadstring runs in the environment of
 * the code that made it (in plain Lua 5.1 it would run in the real globals). pairs(sc) on a proxy walks the real
 * table's keys with the values the proxy reads: LuaJIT's own pairs has no __pairs, so the state's pairs is replaced
 * by Lua 5.2's, which honours it (l_proxy_next, below). */
static const char K_VIEWS = 0;      /* the mod's proxies: real table -> proxy, while one view is built */
static const char *const SHARED_LIBS[] = {"sc", "string", "table", "math", "bit", "coroutine", "os", "jit", NULL};


/* [luagui] pairs as Lua 5.2's: a table whose metatable has __pairs is walked by what that returns, so pairs() over a
 * read-only proxy lists the real table's keys with the values the proxy reads (LuaJIT 2.1's own pairs ignores __pairs) */
static int l_proxy_next(lua_State *ls) {
    luaL_checktype(ls, 1, LUA_TTABLE);
    lua_settop(ls, 2);
    if (!lua_getmetatable(ls, 1)) return 0;
    lua_getfield(ls, -1, "_real");
    if (!lua_istable(ls, -1)) return 0;
    lua_pushvalue(ls, 2);
    if (!lua_next(ls, -2)) { lua_pushnil(ls); return 1; }
    lua_pop(ls, 1);
    lua_pushvalue(ls, -1);
    lua_gettable(ls, 1);         /* the proxy's own reading of it: a namespace's proxy, or the live value */
    return 2;
}
static int l_proxy_pairs(lua_State *ls) {
    lua_pushcfunction(ls, l_proxy_next);
    lua_pushvalue(ls, 1);
    lua_pushnil(ls);
    return 3;
}
static int l_pairs_sb(lua_State *ls) {
    luaL_checkany(ls, 1);
    if (lua_getmetatable(ls, 1)) {
        lua_getfield(ls, -1, "__pairs");
        if (lua_isfunction(ls, -1)) {
            lua_pushvalue(ls, 1);
            lua_call(ls, 1, 3);
            return 3;
        }
        lua_pop(ls, 2);
    }
    lua_pushvalue(ls, lua_upvalueindex(1));   /* the base library's pairs */
    lua_insert(ls, 1);
    lua_call(ls, lua_gettop(ls) - 1, 3);
    return 3;
}

/* __newindex of a proxy: (proxy, key, value) */
static int l_ro_newindex(lua_State *ls) {
    const char *name;
    lua_getmetatable(ls, 1);
    lua_getfield(ls, -1, "_name");
    name = lua_tostring(ls, -1) ? lua_tostring(ls, -1) : "?";
    lua_pop(ls, 1);
    lua_getfield(ls, -1, "_core");
    if (lua_toboolean(ls, -1) && modlua_core_phase_open()) {
        lua_pop(ls, 1);
        lua_getfield(ls, -1, "_real");
        lua_pushvalue(ls, 2); lua_pushvalue(ls, 3); lua_rawset(ls, -3);   /* the real table: every mod's */
        lua_pop(ls, 1);
        lua_getfield(ls, -1, "__index");                                    /* this view's own proxy of it goes */
        lua_pushvalue(ls, 2); lua_pushnil(ls); lua_rawset(ls, -3);
        return 0;
    }
    return luaL_error(ls, "%s is shared by every mod and is read-only (a coremod may replace sc.* while it loads); "
                      "keep what you change in a local or a table of your own", name);
}

/* the proxy of the table at idx, for this view (made once per view and real table) */
static void push_proxy(int idx, const char *name, int core, int depth) {
    idx = idx < 0 ? lua_gettop(L) + idx + 1 : idx;
    reg_get(&K_VIEWS);
    lua_pushvalue(L, idx);
    lua_rawget(L, -2);
    if (!lua_isnil(L, -1)) { lua_remove(L, -2); return; }
    lua_pop(L, 1);
    int views = lua_gettop(L);
    lua_newtable(L);                              /* the proxy itself: empty, always */
    int proxy = lua_gettop(L);
    lua_newtable(L);                              /* its shadow: the proxies of the real table's tables */
    int shadow = lua_gettop(L);
    lua_createtable(L, 0, 1);
    lua_pushvalue(L, idx); lua_setfield(L, -2, "__index");
    lua_setmetatable(L, shadow);                  /* ... and through it, the real table's own values, live */
    lua_createtable(L, 0, 6);
    lua_pushvalue(L, shadow); lua_setfield(L, -2, "__index");
    lua_pushcfunction(L, l_ro_newindex); lua_setfield(L, -2, "__newindex");
    lua_pushliteral(L, "read-only"); lua_setfield(L, -2, "__metatable");
    lua_pushcfunction(L, l_proxy_pairs); lua_setfield(L, -2, "__pairs");   /* [luagui] */
    lua_pushvalue(L, idx); lua_setfield(L, -2, "_real");
    lua_pushstring(L, name); lua_setfield(L, -2, "_name");
    lua_pushboolean(L, core); lua_setfield(L, -2, "_core");
    lua_setmetatable(L, proxy);
    lua_pushvalue(L, idx); lua_pushvalue(L, proxy); lua_rawset(L, views);   /* before the children: a cycle ends */
    /* Only the library's own namespaces (sc.blocks, sc.fluids, ...) are proxied, not what is in them: a table under a
     * namespace is a value the API also hands out from its functions (sc.fluids.WATER is what sc.fluids.get("water")
     * returns), and a proxy of it would not be == to it. Tables with a metatable are such objects too. */
    if (depth < 1) {
        lua_pushnil(L);
        while (lua_next(L, idx)) {
            int object = 0;
            if (lua_type(L, -1) == LUA_TTABLE && lua_getmetatable(L, -1)) { lua_pop(L, 1); object = 1; }
            if (!object && lua_type(L, -2) == LUA_TSTRING && lua_type(L, -1) == LUA_TTABLE) {
                char child[128];
                snprintf(child, sizeof child, "%s.%s", name, lua_tostring(L, -2));
                push_proxy(-1, child, core, depth + 1);
                lua_pushvalue(L, -3);
                lua_insert(L, -2);
                lua_rawset(L, shadow);
            }
            lua_pop(L, 1);
        }
    }
    lua_settop(L, proxy);
    lua_remove(L, views);
}

/* the environment of the nearest Lua function up the call stack from the running C function (the mod code that
 * called getfenv or load, past any pcall in between) pushed; nil when there is none */
static void push_caller_env(lua_State *ls) {
    lua_Debug ar;
    for (int level = 1; lua_getstack(ls, level, &ar); level++) {
        if (!lua_getinfo(ls, "f", &ar)) continue;
        if (lua_isfunction(ls, -1) && !lua_iscfunction(ls, -1)) {
            lua_getfenv(ls, -1);
            lua_remove(ls, -2);
            return;
        }
        lua_pop(ls, 1);
    }
    lua_pushnil(ls);
}

/* a level argument of the base library's getfenv / setfenv as it must be passed from inside this C wrapper (one
 * more: the wrapper is a level of its own); 0 stays 0 */
static void shift_level(lua_State *ls) {
    if (lua_gettop(ls) == 0) lua_pushinteger(ls, 2);
    else if (lua_type(ls, 1) == LUA_TNUMBER && lua_tointeger(ls, 1) > 0) {
        lua_pushinteger(ls, lua_tointeger(ls, 1) + 1);
        lua_replace(ls, 1);
    }
}

/* getfenv: as the base library's, except that the state's real globals are never the answer */
static int l_getfenv_sb(lua_State *ls) {
    shift_level(ls);
    int n = lua_gettop(ls);
    lua_pushvalue(ls, lua_upvalueindex(1));
    lua_insert(ls, 1);
    lua_call(ls, n, 1);
    if (lua_rawequal(ls, -1, LUA_GLOBALSINDEX)) { lua_pop(ls, 1); push_caller_env(ls); }
    return 1;
}

/* setfenv: as the base library's, except level 0 - the state's own globals, every mod's and the engine's - */
static int l_setfenv_sb(lua_State *ls) {
    if (lua_type(ls, 1) == LUA_TNUMBER && lua_tointeger(ls, 1) == 0)
        return luaL_error(ls, "setfenv(0, ...) would change every mod's globals; a mod changes its own (setfenv(1, t))");
    shift_level(ls);
    int n = lua_gettop(ls);
    lua_pushvalue(ls, lua_upvalueindex(1));
    lua_insert(ls, 1);
    lua_call(ls, n, 1);
    return 1;
}

/* load / loadstring: as the base library's, the chunk then in its maker's environment (an empty one when no Lua
 * code made it) */
static int l_load_sb(lua_State *ls) {
    int n = lua_gettop(ls), r;
    lua_pushvalue(ls, lua_upvalueindex(1));
    lua_insert(ls, 1);
    lua_call(ls, n, LUA_MULTRET);
    r = lua_gettop(ls);
    if (r >= 1 && lua_isfunction(ls, 1) && !lua_iscfunction(ls, 1)) {
        push_caller_env(ls);
        if (!lua_istable(ls, -1)) { lua_pop(ls, 1); lua_newtable(ls); }
        lua_setfenv(ls, 1);
    }
    return r;
}

/* the view a new mod's environment reads through: _G's names, the shared libraries as this mod's proxies, and
 * getfenv / setfenv / load / loadstring as above */
static void sandbox_view(void) {
    int view;
    lua_newtable(L);
    reg_set(&K_VIEWS);
    lua_newtable(L);
    view = lua_gettop(L);
    lua_pushnil(L);
    while (lua_next(L, LUA_GLOBALSINDEX)) {
        if (lua_type(L, -2) == LUA_TSTRING) {
            const char *k = lua_tostring(L, -2);
            int lib = in_list(SHARED_LIBS, k) && lua_istable(L, -1);
            if (lib) { push_proxy(-1, k, !strcmp(k, "sc"), 0); lua_replace(L, -2); }
            if (!strcmp(k, "getfenv")) lua_pushcclosure(L, l_getfenv_sb, 1);
            else if (!strcmp(k, "setfenv")) lua_pushcclosure(L, l_setfenv_sb, 1);
            else if (!strcmp(k, "load") || !strcmp(k, "loadstring")) lua_pushcclosure(L, l_load_sb, 1);
            else if (!strcmp(k, "pairs")) lua_pushcclosure(L, l_pairs_sb, 1);   /* [luagui] */
            if (strcmp(k, "_G")) { lua_pushvalue(L, -2); lua_insert(L, -2); lua_rawset(L, view); }
            else lua_pop(L, 1);
        } else lua_pop(L, 1);
    }
    lua_pushnil(L);
    reg_set(&K_VIEWS);
}

int modlua_run(const char *mod_id, const char *chunkname, const char *src, size_t len, const char **err) {
    int rc;
    if (!L) { if (err) *err = "no Lua state"; return 0; }
    rc = luaL_loadbuffer(L, src, len, chunkname);
    if (rc != 0) {
        snprintf(g_err, sizeof g_err, "%s", lua_tostring(L, -1) ? lua_tostring(L, -1) : "syntax error");
        lua_pop(L, 1);
        if (err) *err = g_err;
        return 0;
    }
    /* the mod's own globals: a fresh table whose __index is the mod's view of the sandbox (sandbox_view), so a mod
     * reads the API and the standard library but writes only into its own environment and cannot reach another
     * mod's - nor, through sc.*, string.*, table.* and the rest, change what another mod calls */
    lua_newtable(L);
    lua_createtable(L, 0, 2);
    sandbox_view();
    lua_setfield(L, -2, "__index");
    lua_pushboolean(L, 0);
    lua_setfield(L, -2, "__metatable");    /* getmetatable(_G) is false: the view is not the mod's to change */
    lua_setmetatable(L, -2);
    lua_pushvalue(L, -1);
    lua_setfield(L, -2, "_G");             /* the mod's _G is its own globals, not every mod's */
    lua_pushstring(L, mod_id);
    lua_setfield(L, -2, "MODID");
    lua_setfenv(L, -2);

    mod_enter(mod_id);
    g_loading = 1;
    rc = protected_call(0, 0, NULL);
    g_loading = 0;
    mod_leave();
    if (!rc) { if (err) *err = g_err; return 0; }
    return 1;
}

void modlua_lifecycle(const char *phase) {
    int n;
    if (!L) return;
    modlua_ext_lifecycle(phase);
    reg_get(&K_LIFECYCLE);
    lua_getfield(L, -1, phase);
    if (!lua_istable(L, -1)) { lua_pop(L, 2); return; }
    n = (int)lua_objlen(L, -1);
    for (int i = 1; i <= n; i++) {
        const char *mod;
        lua_rawgeti(L, -1, i);
        lua_getfield(L, -1, "mod");
        mod = lua_tostring(L, -1);
        mod_enter(mod ? mod : "");
        lua_pop(L, 1);
        if (mod_is_broken(g_cur_mod)) { lua_pop(L, 1); mod_leave(); continue; }
        lua_getfield(L, -1, "fn");
        protected_call(0, 0, g_cur_mod);
        lua_pop(L, 1);
        mod_leave();
    }
    lua_pop(L, 2);
}

/* ---------------------------------------------------------------- dispatch */

/* A stack crosses as {item = "mod:name", count, damage}, with the index it had in the event's list (_i) so that a
 * stack a listener leaves alone keeps its tag */
static void push_stack(const ItemStack *s, int index) {
    lua_createtable(L, 0, 4);
    push_item_name(L, stack_empty(s) ? NULL : item_by_id(s->id));
    lua_setfield(L, -2, "item");
    lua_pushinteger(L, stack_empty(s) ? 0 : s->count);
    lua_setfield(L, -2, "count");
    lua_pushinteger(L, stack_empty(s) ? 0 : s->damage);
    lua_setfield(L, -2, "damage");
    if (index >= 0) { lua_pushinteger(L, index); lua_setfield(L, -2, "_i"); }
    /* [luaent] its capabilities as the stack has them on this side (a tooltip's: the synced ones), {name = data} */
    if (!stack_empty(s) && s->tag && nbt_get(s->tag, "ForgeCaps")) {
        modlua_push_nbt(L, nbt_get(s->tag, "ForgeCaps"));
        lua_setfield(L, -2, "caps");
    }
}

static void push_stacks(const ModEvent *ev) {
    lua_createtable(L, ev->nstacks, 0);
    for (int i = 0; i < ev->nstacks; i++) {
        push_stack(&ev->stacks[i], i);
        lua_rawseti(L, -2, i + 1);
    }
}

/* [luaevents] Reading back what a handler left in its event table. Everything here runs after the handler returned,
 * on a table the handler owned: it may have put any value in any field, or given the table (or a stack in it) a
 * metatable whose __index raises. So the reads are raw (no metamethod runs) and the conversions never raise - a
 * field of the wrong type is as good as absent and keeps the event's own value - and modlua_dispatch runs the whole
 * read-back inside a protected call of its own besides, so whatever is left to go wrong is the mod's error and not
 * the game's (it used tnum, whose luaL_error had no protected call around it and ended the process). */
static void rawfield(int t, const char *k) {
    t = t < 0 ? lua_gettop(L) + t + 1 : t;
    lua_pushstring(L, k);
    lua_rawget(L, t);
}

static double get_num(int t, const char *k, double def) {
    double v = def;
    t = t < 0 ? lua_gettop(L) + t + 1 : t;
    rawfield(t, k);
    if (lua_isnumber(L, -1)) {                        /* a number, or a string that reads as one: neither raises */
        v = lua_tonumber(L, -1);
        if (v != v) v = def;                          /* NaN is no number to count with */
    }
    lua_pop(L, 1);
    return v;
}

/* a number as an int, clamped so the conversion is defined whatever the handler wrote (1e300, -inf) */
static int get_int(int t, const char *k, int def) {
    double v = get_num(t, k, def);
    if (v > 2147483647.0) return 2147483647;
    if (v < -2147483648.0) return (-2147483647 - 1);
    return (int)v;
}

static int get_bool(int t, const char *k, int def) {
    int v = def;
    rawfield(t, k);
    if (!lua_isnil(L, -1)) v = lua_toboolean(L, -1);
    lua_pop(L, 1);
    return v;
}

/* the item a stack table names ({item = "mod:name", ...}), NULL for none or nonsense */
static const Item *get_item(int t) {
    const Item *it;
    rawfield(t, "item");
    it = lua_type(L, -1) == LUA_TSTRING ? item_by_name(lua_tostring(L, -1)) : NULL;
    lua_pop(L, 1);
    return it;
}

/* the list a listener left in e.drops, made into the event's stacks again */
static void read_stacks(ModEvent *ev, int t, const char *field) {
    rawfield(t, field);
    if (!lua_istable(L, -1)) { lua_pop(L, 1); return; }
    int n = (int)lua_objlen(L, -1), k = 0;
    ItemStack *out = n > 0 ? xcalloc((size_t)n, sizeof *out) : NULL;
    for (int i = 1; i <= n; i++) {
        lua_rawgeti(L, -1, i);
        if (lua_istable(L, -1)) {
            const Item *it = get_item(-1);
            int count = get_int(-1, "count", 1), damage = get_int(-1, "damage", 0);
            int was = get_int(-1, "_i", -1);
            if (it && it->id > 0 && count > 0) {
                out[k] = stack_make(it->id, count, damage);
                if (was >= 0 && was < ev->nstacks && ev->stacks[was].id == it->id && ev->stacks[was].tag)
                    out[k].tag = nbt_clone(ev->stacks[was].tag);
                k++;
            }
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    mods_event_stacks_set(ev, out, k);
}

static const char *const RESULT_NAMES[3] = {"deny", "default", "allow"};

static void push_result(int r, const char *field) {
    lua_pushstring(L, RESULT_NAMES[r < 0 ? 0 : r > 0 ? 2 : 1]);
    lua_setfield(L, -2, field);
}

static int read_result(int t, const char *field, int def) {
    int r = def;
    rawfield(t, field);
    if (lua_type(L, -1) == LUA_TSTRING) {
        const char *s = lua_tostring(L, -1);
        r = !strcmp(s, "allow") ? 1 : !strcmp(s, "deny") ? -1 : 0;
    }
    lua_pop(L, 1);
    return r;
}

static void push_xyz(const ModEvent *ev) {
    lua_pushinteger(L, ev->x); lua_setfield(L, -2, "x");
    lua_pushinteger(L, ev->y); lua_setfield(L, -2, "y");
    lua_pushinteger(L, ev->z); lua_setfield(L, -2, "z");
}

static void push_other(const ModEvent *ev, const char *field) {
    if (!ev->other) return;
    push_entity(L, ev->other);
    lua_setfield(L, -2, field);
}

static void set_num(const char *k, double v) { lua_pushnumber(L, v); lua_setfield(L, -2, k); }
static void set_int(const char *k, int v) { lua_pushinteger(L, v); lua_setfield(L, -2, k); }
static void set_bool(const char *k, int v) { lua_pushboolean(L, v); lua_setfield(L, -2, k); }

static const char *const SLEEP_RESULTS[] = {"ok", "not_possible_here", "not_possible_now", "too_far_away",
                                            "other_problem", "not_safe", NULL};
static const char *const EQUIPMENT_SLOTS[6] = {"mainhand", "offhand", "feet", "legs", "chest", "head"};

/* the fields of the events from MOD_EV_LIVING_UPDATE on (mods.h names what each carries) */
/* r4 ---- ChunkDataEvent's compound: e.data is a window onto the chunk's root compound (the one with Level and
 * DataVersion) for the length of the handler - e.data.key reads a copy of that child as a Lua value, e.data.key = v
 * writes v there (nil removes it) - and e.keys lists the names it has. The compound is tens of kilobytes, so it is
 * never copied whole: a mod reads the part it wants. A window kept past its event reads nothing. */
static Nbt *g_cd_root;
static unsigned g_cd_gen;

static Nbt *cd_check(lua_State *ls) {
    unsigned *gen = luaL_checkudata(ls, 1, "sc.chunkdata");
    if (*gen != g_cd_gen || !g_cd_root) luaL_error(ls, "a chunk's data is there only while its event is handled");
    return g_cd_root;
}

static int l_cd_index(lua_State *ls) {
    Nbt *root = cd_check(ls);
    modlua_push_nbt(ls, nbt_get(root, luaL_checkstring(ls, 2)));
    return 1;
}

static int l_cd_newindex(lua_State *ls) {
    Nbt *root = cd_check(ls);
    const char *k = luaL_checkstring(ls, 2);
    for (int i = 0; i < root->count; i++) {
        if (!root->children[i]->name || strcmp(root->children[i]->name, k)) continue;
        nbt_free(root->children[i]);
        memmove(&root->children[i], &root->children[i + 1], sizeof root->children[0] * (size_t)(root->count - i - 1));
        root->count--;
        break;
    }
    if (!lua_isnil(ls, 3)) {
        Nbt *c = modlua_to_nbt(ls, 3, k);
        if (c) nbt_add(root, c);
    }
    return 0;
}

static void push_chunk_data(ModEvent *ev) {
    set_int("chunk_x", ev->x);
    set_int("chunk_z", ev->z);
    g_cd_root = ev->data;
    unsigned *gen = lua_newuserdata(L, sizeof *gen);
    *gen = ++g_cd_gen;
    if (luaL_newmetatable(L, "sc.chunkdata")) {
        lua_pushcfunction(L, l_cd_index); lua_setfield(L, -2, "__index");
        lua_pushcfunction(L, l_cd_newindex); lua_setfield(L, -2, "__newindex");
    }
    lua_setmetatable(L, -2);
    lua_setfield(L, -2, "data");
    const Nbt *root = ev->data;
    lua_createtable(L, root ? root->count : 0, 0);
    for (int i = 0, n = 0; root && i < root->count; i++)
        if (root->children[i]->name) { lua_pushstring(L, root->children[i]->name); lua_rawseti(L, -2, ++n); }
    lua_setfield(L, -2, "keys");
}

/* r4 ---- RegistryEvent.MissingMappings: e.registry, e.all_mappings (every entry of that registry the world has and
 * the game does not) and e.mappings (those of the handler's own mod, getMappings), each {name, id, action, target};
 * a handler sets action to "ignore", "warn", "fail" or "remap" (with target, the entry's name now) */
static const char *const MISSING_ACTIONS[] = {"default", "ignore", "warn", "fail", "remap", NULL};

static void push_missing(ModEvent *ev) {
    WorldMissing *m = ev->data;
    const char *reg = ev->s0 ? ev->s0 : "";
    size_t own = strlen(g_cur_mod);
    lua_pushstring(L, reg);
    lua_setfield(L, -2, "registry");
    lua_newtable(L);                    /* all_mappings */
    lua_newtable(L);                    /* mappings */
    for (int i = 0, na = 0, no = 0; m && i < m->count; i++) {
        const WorldMissingEntry *e = &m->e[i];
        if (strcmp(e->registry, reg)) continue;
        lua_createtable(L, 0, 4);
        lua_pushstring(L, e->name); lua_setfield(L, -2, "name");
        lua_pushinteger(L, e->id); lua_setfield(L, -2, "id");
        lua_pushstring(L, MISSING_ACTIONS[e->action >= 0 && e->action <= MISSING_REMAP ? e->action : 0]);
        lua_setfield(L, -2, "action");
        if (e->action == MISSING_REMAP && e->target[0]) { lua_pushstring(L, e->target); lua_setfield(L, -2, "target"); }
        if (own && !strncmp(e->name, g_cur_mod, own) && e->name[own] == ':') {
            lua_pushvalue(L, -1);
            lua_rawseti(L, -3, ++no);
        }
        lua_rawseti(L, -3, ++na);
    }
    lua_setfield(L, -3, "mappings");
    lua_setfield(L, -2, "all_mappings");
}

static void read_missing(ModEvent *ev, int t) {
    WorldMissing *m = ev->data;
    const char *reg = ev->s0 ? ev->s0 : "";
    rawfield(t, "all_mappings");
    if (!lua_istable(L, -1)) { lua_pop(L, 1); return; }
    for (int i = 0, k = 0; m && i < m->count; i++) {
        WorldMissingEntry *e = &m->e[i];
        if (strcmp(e->registry, reg)) continue;
        lua_rawgeti(L, -1, ++k);
        if (lua_istable(L, -1)) {
            rawfield(-1, "action");
            const char *a = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : NULL;
            for (int j = 0; a && MISSING_ACTIONS[j]; j++) if (!strcmp(a, MISSING_ACTIONS[j])) e->action = j;
            lua_pop(L, 1);
            rawfield(-1, "target");
            if (lua_type(L, -1) == LUA_TSTRING) {
                const char *s = lua_tostring(L, -1);
                if (strchr(s, ':')) snprintf(e->target, sizeof e->target, "%s", s);
                else snprintf(e->target, sizeof e->target, "minecraft:%s", s);
            }
            lua_pop(L, 1);
            if (e->action == MISSING_REMAP && !e->target[0]) e->action = MISSING_DEFAULT;   /* remap(null) is refused */
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
}

/* [luaevents] ---- the names Forge's enums give what the new events carry, by ordinal */
static const char *const POPULATE_TYPES[] = {"dungeon", "fire", "glowstone", "ice", "lake", "lava", "nether_lava",
                                             "nether_lava2", "nether_magma", "animals", NULL};
static const char *const DECORATE_TYPES[] = {"big_shroom", "cactus", "clay", "dead_bush", "desert_well", "lilypad",
                                             "flowers", "fossil", "grass", "ice", "lake_water", "lake_lava", "pumpkin",
                                             "reed", "rock", "sand", "sand_pass2", "shroom", "tree", NULL};
static const char *const ORE_TYPES[] = {"coal", "diamond", "dirt", "gold", "gravel", "iron", "lapis", "redstone",
                                        "quartz", "diorite", "granite", "andesite", "emerald", "silverfish", NULL};
static const char *const HUD_ELEMENTS[] = {"all", "helmet", "portal", "crosshairs", "bosshealth", "bossinfo", "armor",
                                           "health", "food", "air", "hotbar", "experience", "text", "healthmount",
                                           "jumpbar", "chat", "player_list", "debug", "potion_icons", "subtitles",
                                           "fps_graph", "vignette", NULL};
static const char *const CREATURE_TYPES[] = {"monster", "creature", "ambient", "water_creature", "misc", NULL};

static const char *enum_name(const char *const *names, int i) {
    for (int k = 0; names[k]; k++) if (k == i) return names[k];
    return "?";
}

static void set_str(const char *k, const char *v) { lua_pushstring(L, v ? v : ""); lua_setfield(L, -2, k); }

/* ChunkGeneratorEvent.ReplaceBiomeBlocks' ChunkPrimer: e.primer:get(x, y, z) -> "mod:block", meta; :set(x, y, z,
 * "mod:block" [, meta]) - chunk-local, for the length of the handler (a primer kept past it reads air, sets nothing) */
static void *g_primer;
static unsigned g_primer_gen;

static uint16_t *primer_cell(lua_State *ls) {
    unsigned *gen = luaL_checkudata(ls, 1, "sc.primer");
    int x = (int)luaL_checknumber(ls, 2), y = (int)luaL_checknumber(ls, 3), z = (int)luaL_checknumber(ls, 4);
    if (*gen != g_primer_gen || !g_primer || x < 0 || x > 15 || y < 0 || y > 255 || z < 0 || z > 15) return NULL;
    return &((uint16_t *)g_primer)[(x << 12) | (z << 8) | y];   /* ChunkPrimer.getBlockIndex */
}

static int l_primer_get(lua_State *ls) {
    uint16_t *c = primer_cell(ls);
    push_block_name(ls, block_by_id(c ? *c >> 4 : 0));
    lua_pushinteger(ls, c ? *c & 15 : 0);
    return 2;
}

static int l_primer_set(lua_State *ls) {
    uint16_t *c = primer_cell(ls);
    const Block *b = block_by_name(luaL_checkstring(ls, 5));
    int meta = (int)luaL_optnumber(ls, 6, 0);
    if (!b || (b->id == 0 && strcmp(lua_tostring(ls, 5), "minecraft:air") && strcmp(lua_tostring(ls, 5), "air")))
        return luaL_error(ls, "no block \"%s\"", lua_tostring(ls, 5));
    if (c && b->id < 4096 && meta >= 0 && meta < 16) *c = (uint16_t)(b->id << 4 | meta);
    return 0;
}

static void push_primer(void *p) {
    g_primer = p;
    unsigned *gen = lua_newuserdata(L, sizeof *gen);
    *gen = ++g_primer_gen;
    if (luaL_newmetatable(L, "sc.primer")) {
        lua_createtable(L, 0, 2);
        lua_pushcfunction(L, l_primer_get); lua_setfield(L, -2, "get");
        lua_pushcfunction(L, l_primer_set); lua_setfield(L, -2, "set");
        lua_setfield(L, -2, "__index");
    }
    lua_setmetatable(L, -2);
}

/* [luagui] GuiScreen.buttonList: {id, x, y, width, height, label, enabled, visible} each; [forgegui] the screen's own
 * buttons first, each with `vanilla` (its serial: what ties the table to the button, which the handler may move,
 * relabel, hide or take out of the list), then the Lua mods' */
static void push_gui_buttons(const ModGuiButtons *bl) {
    lua_createtable(L, bl ? bl->n : 0, 0);
    for (int i = 0; bl && i < bl->n; i++) {
        const ModGuiButton *b = &bl->b[i];
        lua_createtable(L, 0, 9);
        set_int("id", b->id); set_int("x", b->x); set_int("y", b->y); set_int("width", b->w); set_int("height", b->h);
        set_str("label", b->label); set_bool("enabled", b->enabled); set_bool("visible", b->visible);
        if (b->serial) set_int("vanilla", (int)b->serial);
        lua_rawseti(L, -2, i + 1);
    }
}

/* the list as a handler left it (a button it added is a table with at least its place; GuiButton's defaults for the
 * rest: 200 x 20, enabled, visible); *pressed, when asked, the index in it of the table e.button is (-1: none) */
static void read_gui_buttons(int t, ModGuiButtons *bl, int *pressed) {
    t = t < 0 ? lua_gettop(L) + t + 1 : t;
    rawfield(t, "buttons");
    rawfield(t, "button");
    int lt = lua_gettop(L) - 1, bt = lt + 1, k = 0, at = -1;
    if (bl && lua_istable(L, lt)) {
        int n = (int)lua_objlen(L, lt);
        if (n > 256) n = 256;
        ModGuiButton *nb = xcalloc((size_t)(n > 0 ? n : 1), sizeof *nb);
        for (int i = 1; i <= n; i++) {
            lua_rawgeti(L, lt, i);
            if (lua_istable(L, -1)) {
                ModGuiButton *b = &nb[k];
                b->id = get_int(-1, "id", 0);
                b->x = get_int(-1, "x", 0);
                b->y = get_int(-1, "y", 0);
                b->w = get_int(-1, "width", 200);
                b->h = get_int(-1, "height", 20);
                b->enabled = get_bool(-1, "enabled", 1);
                b->visible = get_bool(-1, "visible", 1);
                b->serial = (unsigned)get_int(-1, "vanilla", 0);
                rawfield(-1, "label");
                snprintf(b->label, sizeof b->label, "%s", lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : "");
                lua_pop(L, 1);
                if (lua_rawequal(L, -1, bt)) at = k;
                k++;
            }
            lua_pop(L, 1);
        }
        if (bl->cap < k) { bl->b = xrealloc(bl->b, sizeof *bl->b * (size_t)k); bl->cap = k; }
        if (k) memcpy(bl->b, nb, sizeof *nb * (size_t)k);
        bl->n = k;
        free(nb);
        if (pressed) *pressed = at;
    }
    lua_pop(L, 2);
}

/* [luagui] ScreenshotEvent.getImage: the pixels about to be written (a BufferedImage of TYPE_INT_RGB), for the length
 * of the handler - e.image.width / height, e.image:get(x, y) -> 0xFFRRGGBB, e.image:set(x, y, rgb) */
static uint8_t *g_shot_px;
static int g_shot_w, g_shot_h;
static unsigned g_shot_gen;
static uint8_t *shot_at(lua_State *ls) {
    unsigned gen = (unsigned)lua_tonumber(ls, lua_upvalueindex(1));
    int x = (int)luaL_checknumber(ls, 2), y = (int)luaL_checknumber(ls, 3);
    if (gen != g_shot_gen || !g_shot_px) { luaL_error(ls, "the screenshot's image is gone (it lives as long as its handler)"); return NULL; }
    if (x < 0 || y < 0 || x >= g_shot_w || y >= g_shot_h) { luaL_error(ls, "Coordinate out of bounds!"); return NULL; }
    return g_shot_px + ((size_t)y * (size_t)g_shot_w + (size_t)x) * 4;
}
static int l_image_get(lua_State *ls) {
    const uint8_t *p = shot_at(ls);
    lua_pushnumber(ls, (double)(0xFF000000u | (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | (uint32_t)p[2]));
    return 1;
}
static int l_image_set(lua_State *ls) {
    uint8_t *p = shot_at(ls);
    uint32_t c = (uint32_t)(int64_t)luaL_checknumber(ls, 4);
    p[0] = (uint8_t)(c >> 16); p[1] = (uint8_t)(c >> 8); p[2] = (uint8_t)c; p[3] = 255;   /* TYPE_INT_RGB: no alpha */
    return 0;
}
static void push_image(uint8_t *px, int w, int h) {
    g_shot_px = px; g_shot_w = w; g_shot_h = h;
    lua_createtable(L, 0, 4);
    set_int("width", w); set_int("height", h);
    lua_pushnumber(L, g_shot_gen); lua_pushcclosure(L, l_image_get, 1); lua_setfield(L, -2, "get");
    lua_pushnumber(L, g_shot_gen); lua_pushcclosure(L, l_image_set, 1); lua_setfield(L, -2, "set");
}

/* [luagui] a PotentialSpawns entry a handler added, told apart by its table as Forge tells a SpawnListEntry apart by
 * its object (WorldServer.canCreatureTypeSpawnHere's list.contains): the same table, the same number (weak keys) */
static const char K_SPAWN_IDS = 0;
static int g_spawn_ids;
static int spawn_entry_id(int idx) {
    int id;
    idx = idx < 0 ? lua_gettop(L) + idx + 1 : idx;
    reg_get(&K_SPAWN_IDS);
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_createtable(L, 0, 1);
        lua_pushliteral(L, "k");
        lua_setfield(L, -2, "__mode");
        lua_setmetatable(L, -2);
        lua_pushvalue(L, -1);
        reg_set(&K_SPAWN_IDS);
    }
    lua_pushvalue(L, idx);
    lua_rawget(L, -2);
    if (lua_isnumber(L, -1)) id = (int)lua_tonumber(L, -1);
    else {
        id = ++g_spawn_ids;
        if (g_spawn_ids > 1000000000) g_spawn_ids = 0;
        lua_pushvalue(L, idx);
        lua_pushinteger(L, id);
        lua_rawset(L, -4);
    }
    lua_pop(L, 2);
    return id;
}

/* [luagui] RenderGameOverlayEvent.Text's lists: strings, a line some handler took out as false (Forge's null) */
static void push_lines(const char *field, char **lines, int n) {
    lua_createtable(L, n, 0);
    for (int i = 0; i < n; i++) {
        if (lines[i]) lua_pushstring(L, lines[i]); else lua_pushboolean(L, 0);
        lua_rawseti(L, -2, i + 1);
    }
    lua_setfield(L, -2, field);
}
static void read_lines(int t, const char *field, char ***lines, int *n) {
    rawfield(t, field);
    if (lua_istable(L, -1)) {
        int m = (int)lua_objlen(L, -1);
        if (m > 1024) m = 1024;
        for (int i = 0; i < *n; i++) free((*lines)[i]);
        *lines = xrealloc(*lines, sizeof **lines * (size_t)(m > 0 ? m : 1));
        for (int i = 0; i < m; i++) {
            lua_rawgeti(L, -1, i + 1);
            (*lines)[i] = lua_type(L, -1) == LUA_TSTRING ? xstrdup(lua_tostring(L, -1)) : NULL;
            lua_pop(L, 1);
        }
        *n = m;
    }
    lua_pop(L, 1);
}

static const char *const BOSS_COLORS[] = {"pink", "blue", "red", "green", "yellow", "purple", "white", NULL};
static const char *const BOSS_OVERLAYS[] = {"progress", "notched_6", "notched_10", "notched_12", "notched_20", NULL};
static const char *const MAP_GENS[] = {"cave", "mineshaft", "nether_bridge", "nether_cave", "ravine", "scattered_feature",
                                       "stronghold", "village", "ocean_monument", "woodland_mansion", "end_city", NULL};

/* the [luaevents] events' fields (mods.h names what each carries) */
static void push_event_luaevents(ModEvent *ev) {
    switch (ev->type) {
    case MOD_EV_PORTAL_CROSS:
        /* portal.h: the portal and where the entity's eye or centre was before it; where it is now is e.entity's */
        set_int("portal", ev->i0);
        set_int("portal_dimension", ev->i1);   /* the portal's world: the one the entity left, through one into another */
        set_num("from_x", ev->d0); set_num("from_y", ev->d1); set_num("from_z", ev->d2);
        break;
    case MOD_EV_PLAYER_TICK:
        set_str("phase", ev->i0 ? "end" : "start");
        set_str("side", ev->w && ev->w->is_remote ? "client" : "server");
        break;
    case MOD_EV_RENDER_TICK: set_str("phase", ev->i0 ? "end" : "start"); set_num("partial", ev->f0); break;
    case MOD_EV_SERVER_ABOUT_TO_START: case MOD_EV_SERVER_STARTING: set_str("world", ev->s0); break;
    case MOD_EV_ITEM_PICKED_UP:
        push_item_name(L, item_by_id(ev->i0)); lua_setfield(L, -2, "item");
        set_int("count", ev->i1);
        push_other(ev, "item_entity");
        break;
    case MOD_EV_RENDER_LIVING_PRE: case MOD_EV_RENDER_LIVING_POST: case MOD_EV_RENDER_PLAYER_PRE:
    case MOD_EV_RENDER_PLAYER_POST: case MOD_EV_RENDER_SPECIALS_PRE: case MOD_EV_RENDER_SPECIALS_POST:
        set_num("x", ev->d0); set_num("y", ev->d1); set_num("z", ev->d2); set_num("partial", ev->f0);
        break;
    case MOD_EV_RENDER_HAND: set_num("partial", ev->f0); break;
    case MOD_EV_RENDER_SPECIFIC_HAND:
        set_str("hand", ev->i0 ? "off_hand" : "main_hand");
        set_num("partial", ev->f0); set_num("pitch", ev->d0); set_num("swing", ev->d1); set_num("equip", ev->d2);
        if (ev->nstacks) { push_stack(&ev->stacks[0], -1); lua_setfield(L, -2, "stack"); }
        break;
    case MOD_EV_RENDER_OVERLAY_PRE: case MOD_EV_RENDER_OVERLAY_POST:
        set_str("element", enum_name(HUD_ELEMENTS, ev->i0));
        set_num("partial", ev->f0); set_int("width", ev->x); set_int("height", ev->y);
        if (ev->data) {   /* [luagui] RenderGameOverlayEvent.Text / .Chat / .BossInfo */
            const ModHudInfo *h = ev->data;
            if (ev->i0 == HUD_EL_TEXT) { push_lines("left", h->left, h->nleft); push_lines("right", h->right, h->nright); }
            else if (ev->i0 == HUD_EL_CHAT) { set_int("pos_x", h->pos_x); set_int("pos_y", h->pos_y); }
            else if (ev->i0 == HUD_EL_BOSSINFO) {
                set_int("x", h->boss_x); set_int("y", h->boss_y); set_int("increment", h->boss_increment);
                lua_createtable(L, 0, 7);
                set_str("name", h->boss_name); set_num("percent", h->boss_percent);
                set_str("color", enum_name(BOSS_COLORS, h->boss_color)); set_str("overlay", enum_name(BOSS_OVERLAYS, h->boss_overlay));
                set_bool("darken_sky", h->boss_darken); set_bool("play_end_boss_music", h->boss_music);
                set_bool("create_fog", h->boss_fog);
                lua_setfield(L, -2, "boss_info");
            }
        }
        break;
    case MOD_EV_FOG_COLORS:
        set_num("partial", ev->f0); set_num("red", ev->d0); set_num("green", ev->d1); set_num("blue", ev->d2);
        break;
    case MOD_EV_FOG_DENSITY: set_num("partial", ev->f0); set_num("density", ev->f1); break;
    case MOD_EV_RENDER_FOG:
        set_str("mode", ev->i0 < 0 ? "sky" : "terrain");
        set_num("partial", ev->f0); set_num("far", ev->f1); set_num("start", ev->d0); set_num("end", ev->d1);
        break;
    case MOD_EV_CAMERA_SETUP:
        set_num("partial", ev->f0); set_num("yaw", ev->d0); set_num("pitch", ev->d1); set_num("roll", ev->d2);
        break;
    case MOD_EV_FOV_MODIFIER: set_num("partial", ev->f0); set_num("fov", ev->f1); break;
    case MOD_EV_GUI_INIT_PRE: case MOD_EV_GUI_INIT_POST:
        set_str("screen", ev->s0); set_int("width", ev->x); set_int("height", ev->y);
        push_gui_buttons(ev->data); lua_setfield(L, -2, "buttons");   /* [luagui] the buttonList */
        break;
    case MOD_EV_GUI_ACTION_PRE: case MOD_EV_GUI_ACTION_POST:   /* [luagui] */
        set_str("screen", ev->s0);
        push_gui_buttons(ev->data);
        if (ev->i0 >= 0) { lua_rawgeti(L, -1, ev->i0 + 1); lua_setfield(L, -3, "button"); }
        lua_setfield(L, -2, "buttons");
        break;
    case MOD_EV_RENDER_WORLD_LAST:   /* [luagui] RenderWorldLastEvent: getPartialTicks, getContext */
        set_num("partial", ev->f0);
        modlua_push_world_draw(ev->f0);
        lua_createtable(L, 0, 2);
        if (lua_istable(L, -2)) { lua_getfield(L, -2, "camera"); lua_setfield(L, -2, "camera"); }
        if (ev->w) set_int("dimension", ev->w->dimension);
        lua_setfield(L, -3, "context");
        lua_setfield(L, -2, "draw");
        break;
    case MOD_EV_INIT_MAP_GEN:        /* [luagui] InitMapGenEvent: getType; new_gen (rw) */
        set_str("kind", enum_name(MAP_GENS, ev->i0));
        break;
    case MOD_EV_FORCE_CHUNK: case MOD_EV_UNFORCE_CHUNK:   /* [luagui] getTicket, getLocation */
        set_int("dimension", ev->i0); set_int("chunk_x", ev->x); set_int("chunk_z", ev->z); set_str("mod", ev->s0);
        if (ev->i2 != LUA_NOREF && ev->i2 != LUA_REFNIL) lua_rawgeti(L, LUA_REGISTRYINDEX, ev->i2);
        else {
            lua_createtable(L, 0, 2);
            set_str("mod", ev->s0); set_str("type", ev->i1 == 1 ? "entity" : "normal");
        }
        lua_setfield(L, -2, "ticket");
        break;
    case MOD_EV_FLUID_MOTION: case MOD_EV_FLUID_FILLING: case MOD_EV_FLUID_DRAINING: case MOD_EV_FLUID_SPILLED:
        /* [luasys] FluidEvent: getFluid as a FluidStack (mod_lua_fluid.lua), getPos, getWorld; getTank, getAmount */
        push_xyz(ev);
        if (ev->w) set_int("dimension", ev->w->dimension);
        if (ev->s0 && modlua_glue_fn("fluid_event_stack")) {
            lua_pushstring(L, ev->s0);
            lua_pushinteger(L, ev->i0);
            modlua_push_nbt(L, ev->data);
            modlua_glue_call(3, 1);
            lua_setfield(L, -2, "fluid");
        }
        if (ev->type == MOD_EV_FLUID_FILLING || ev->type == MOD_EV_FLUID_DRAINING) {
            set_int("amount", ev->i1);
            if (ev->i2 != LUA_NOREF && ev->i2 != LUA_REFNIL) { lua_rawgeti(L, LUA_REGISTRYINDEX, ev->i2); lua_setfield(L, -2, "tank"); }
        }
        break;
    case MOD_EV_GUI_DRAW_PRE: case MOD_EV_GUI_BACKGROUND_DRAWN: case MOD_EV_GUI_DRAW_POST:
        set_str("screen", ev->s0); set_int("mouse_x", ev->x); set_int("mouse_y", ev->y); set_num("partial", ev->f0);
        break;
    case MOD_EV_GUI_KEY_PRE: case MOD_EV_GUI_KEY_POST: {
        char u[8] = {0};
        unsigned cp = (unsigned)ev->i1;
        if (cp && cp < 0x80) u[0] = (char)cp;   /* the typed character as a string, UTF-8 */
        else if (cp && cp < 0x800) { u[0] = (char)(0xC0 | cp >> 6); u[1] = (char)(0x80 | (cp & 63)); }
        else if (cp && cp < 0x10000) { u[0] = (char)(0xE0 | cp >> 12); u[1] = (char)(0x80 | (cp >> 6 & 63)); u[2] = (char)(0x80 | (cp & 63)); }
        set_str("screen", ev->s0); set_int("key", ev->i0); set_int("char", ev->i1); set_str("text", u);
        break;
    }
    case MOD_EV_GUI_MOUSE_PRE: case MOD_EV_GUI_MOUSE_POST:
        set_str("screen", ev->s0); set_int("x", ev->x); set_int("y", ev->y); set_int("button", ev->i0);
        set_str("action", ev->i1 == 0 ? "press" : ev->i1 == 1 ? "release" : "wheel");
        set_int("wheel", ev->i2);
        break;
    case MOD_EV_POPULATE_PRE: case MOD_EV_POPULATE_POST: case MOD_EV_POPULATE:
        set_int("chunk_x", ev->x); set_int("chunk_z", ev->z); set_bool("village", ev->i1);
        if (ev->type == MOD_EV_POPULATE) { set_str("kind", enum_name(POPULATE_TYPES, ev->i0)); push_result(ev->i2, "result"); }
        break;
    case MOD_EV_DECORATE_PRE: case MOD_EV_DECORATE_POST: case MOD_EV_DECORATE:
        set_int("chunk_x", ev->x); set_int("chunk_z", ev->z);
        if (ev->type == MOD_EV_DECORATE) {
            set_str("kind", enum_name(DECORATE_TYPES, ev->i0));
            if (ev->i1) { set_int("x", (int)ev->d0); set_int("y", (int)ev->d1); set_int("z", (int)ev->d2); }
            push_result(ev->i2, "result");
        }
        break;
    case MOD_EV_ORE_GEN_PRE: case MOD_EV_ORE_GEN_POST: case MOD_EV_ORE_GEN:
        push_xyz(ev); set_int("chunk_x", ev->x >> 4); set_int("chunk_z", ev->z >> 4);
        if (ev->type == MOD_EV_ORE_GEN) { set_str("kind", enum_name(ORE_TYPES, ev->i0)); push_result(ev->i2, "result"); }
        break;
    case MOD_EV_REPLACE_BIOME_BLOCKS:
        set_int("chunk_x", ev->x); set_int("chunk_z", ev->z); push_result(ev->i2, "result");
        push_primer(ev->data); lua_setfield(L, -2, "primer");
        break;
    case MOD_EV_INIT_NOISE_FIELD: {
        const double *f = ev->data;
        push_xyz(ev);
        set_int("size_x", (int)ev->d0); set_int("size_y", (int)ev->d1); set_int("size_z", (int)ev->d2);
        lua_createtable(L, ev->i0, 0);
        for (int i = 0; f && i < ev->i0; i++) { lua_pushnumber(L, f[i]); lua_rawseti(L, -2, i + 1); }
        lua_setfield(L, -2, "field");
        push_result(ev->i2, "result");
        break;
    }
    case MOD_EV_SAPLING_GROW_TREE:
        push_xyz(ev);
        if (ev->w) { push_block_name(L, bs_block(world_get_state(ev->w, ev->x, ev->y, ev->z))); lua_setfield(L, -2, "block"); }
        push_result(ev->i2, "result");
        break;
    case MOD_EV_BIOME_GRASS_COLOR: case MOD_EV_BIOME_FOLIAGE_COLOR: case MOD_EV_BIOME_WATER_COLOR:
        set_int("biome", ev->i0); set_str("biome_name", gen_biome_name(ev->i0));
        set_int("original", ev->i1); set_int("color", ev->i2);
        break;
    case MOD_EV_PLAY_SOUND_SOURCE: case MOD_EV_PLAY_STREAMING_SOURCE:
        set_str("sound", ev->s0); set_int("category", ev->i0);
        set_num("x", ev->d0); set_num("y", ev->d1); set_num("z", ev->d2);
        break;
    case MOD_EV_SCREENSHOT:
        set_str("file", ev->replacement ? ev->replacement : ev->s0);
        if (ev->component) set_str("message", ev->component);
        if (ev->data) { push_image(ev->data, ev->x, ev->y); lua_setfield(L, -2, "image"); }   /* [luagui] */
        break;
    case MOD_EV_GAMERULE_CHANGE: set_str("rule", ev->s0); set_str("value", ev->s1); break;
    case MOD_EV_POTENTIAL_SPAWNS: {
        const ModSpawnList *l = ev->data;
        push_xyz(ev);
        set_str("creature_type", enum_name(CREATURE_TYPES, ev->i0));
        lua_createtable(L, l ? l->n : 0, 0);
        for (int i = 0; l && i < l->n; i++) {
            lua_createtable(L, 0, 5);
            if (strchr(l->e[i].name, ':')) set_str("type", l->e[i].name);
            else { lua_pushfstring(L, "minecraft:%s", l->e[i].name); lua_setfield(L, -2, "type"); }
            set_int("weight", l->e[i].weight); set_int("min", l->e[i].min); set_int("max", l->e[i].max);
            set_int("_i", i);
            lua_rawseti(L, -2, i + 1);
        }
        lua_setfield(L, -2, "list");
        break;
    }
    default: break;
    }
}

/* what a handler may change of the [luaevents] events */
static void read_back_luaevents(ModEvent *ev, int t) {
    switch (ev->type) {
    case MOD_EV_FOG_COLORS:
        ev->d0 = get_num(t, "red", ev->d0); ev->d1 = get_num(t, "green", ev->d1); ev->d2 = get_num(t, "blue", ev->d2);
        break;
    case MOD_EV_FOG_DENSITY: ev->f1 = (float)get_num(t, "density", ev->f1); break;
    case MOD_EV_RENDER_FOG: ev->d0 = get_num(t, "start", ev->d0); ev->d1 = get_num(t, "end", ev->d1); break;
    case MOD_EV_CAMERA_SETUP:
        ev->d0 = get_num(t, "yaw", ev->d0); ev->d1 = get_num(t, "pitch", ev->d1); ev->d2 = get_num(t, "roll", ev->d2);
        break;
    case MOD_EV_FOV_MODIFIER: ev->f1 = (float)get_num(t, "fov", ev->f1); break;
    case MOD_EV_POPULATE: case MOD_EV_DECORATE: case MOD_EV_ORE_GEN: case MOD_EV_SAPLING_GROW_TREE:
    case MOD_EV_REPLACE_BIOME_BLOCKS:
        ev->i2 = read_result(t, "result", ev->i2);
        if (ev->type == MOD_EV_REPLACE_BIOME_BLOCKS) g_primer = NULL;   /* its window is spent */
        break;
    case MOD_EV_INIT_NOISE_FIELD: {
        double *f = ev->data;
        ev->i2 = read_result(t, "result", ev->i2);
        rawfield(t, "field");
        for (int i = 0; f && lua_istable(L, -1) && i < ev->i0; i++) {
            lua_rawgeti(L, -1, i + 1);
            if (lua_isnumber(L, -1)) f[i] = lua_tonumber(L, -1);
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
        break;
    }
    case MOD_EV_BIOME_GRASS_COLOR: case MOD_EV_BIOME_FOLIAGE_COLOR: case MOD_EV_BIOME_WATER_COLOR:
        ev->i2 = get_int(t, "color", ev->i2);
        break;
    case MOD_EV_RENDER_OVERLAY_PRE:   /* [luagui] the Text event's lists, Chat's corner, BossInfo's increment */
        if (ev->data) {
            ModHudInfo *h = ev->data;
            if (ev->i0 == HUD_EL_TEXT) { read_lines(t, "left", &h->left, &h->nleft); read_lines(t, "right", &h->right, &h->nright); }
            else if (ev->i0 == HUD_EL_CHAT) { h->pos_x = get_int(t, "pos_x", h->pos_x); h->pos_y = get_int(t, "pos_y", h->pos_y); }
            else if (ev->i0 == HUD_EL_BOSSINFO) h->boss_increment = get_int(t, "increment", h->boss_increment);
        }
        break;
    case MOD_EV_GUI_INIT_PRE: case MOD_EV_GUI_INIT_POST: case MOD_EV_GUI_ACTION_POST:   /* [luagui] */
        read_gui_buttons(t, ev->data, NULL);
        break;
    case MOD_EV_GUI_ACTION_PRE: read_gui_buttons(t, ev->data, &ev->i0); break;   /* setButton */
    case MOD_EV_INIT_MAP_GEN: {
        /* [luagui] setNewGen: e.new_gen, a table as sc.structures.replace takes, becomes the type's replacement in this
         * world's dimension - registered as though the mod were loading (Forge's registries are not involved) */
        rawfield(t, "new_gen");
        if (lua_istable(L, -1) && ev->w) {
            int nt = lua_gettop(L);
            lua_getglobal(L, "sc");
            lua_getfield(L, -1, "structures");
            lua_getfield(L, -1, "replace");
            if (lua_isfunction(L, -1)) {
                lua_pushstring(L, enum_name(MAP_GENS, ev->i0));
                lua_newtable(L);
                lua_pushnil(L);
                while (lua_next(L, nt)) { lua_pushvalue(L, -2); lua_insert(L, -2); lua_rawset(L, -4); }
                lua_createtable(L, 1, 0);
                lua_pushinteger(L, ev->w->dimension);
                lua_rawseti(L, -2, 1);
                lua_setfield(L, -2, "dimensions");
                int was = g_loading;
                g_loading = 1;
                int rc = lua_pcall(L, 2, 0, 0);
                g_loading = was;
                if (rc != 0) {
                    log_warn("mods: %s: init_map_gen's new_gen: %s", g_cur_mod, lua_tostring(L, -1) ? lua_tostring(L, -1) : "?");
                    lua_pop(L, 1);
                }
            } else lua_pop(L, 1);
            lua_settop(L, nt);
        }
        lua_pop(L, 1);
        break;
    }
    case MOD_EV_SCREENSHOT: {
        g_shot_gen++;   /* [luagui] the image is the handler's only while it runs */
        rawfield(t, "file");
        if (lua_type(L, -1) == LUA_TSTRING && strcmp(lua_tostring(L, -1), ev->replacement ? ev->replacement : ev->s0)) {
            free(ev->replacement);
            ev->replacement = xstrdup(lua_tostring(L, -1));
        }
        lua_pop(L, 1);
        rawfield(t, "message");
        if (lua_type(L, -1) == LUA_TSTRING) { free(ev->component); ev->component = xstrdup(lua_tostring(L, -1)); }
        lua_pop(L, 1);
        break;
    }
    case MOD_EV_POTENTIAL_SPAWNS: {
        /* the list as the handler left it: an entry still carrying its _i (and its type) is the one it was, any
         * other is the handler's own (not in the chunk generator's list: canCreatureTypeSpawnHere refuses it, as
         * Forge's does for a SpawnListEntry a handler made) */
        ModSpawnList *l = ev->data;
        rawfield(t, "list");
        if (l && lua_istable(L, -1)) {
            ModSpawnEntry was[64];
            int nwas = l->n < 64 ? l->n : 64, n = (int)lua_objlen(L, -1), k = 0;
            int worig[64];
            memcpy(was, l->e, sizeof was[0] * (size_t)nwas);
            memcpy(worig, l->orig, sizeof worig[0] * (size_t)nwas);
            for (int i = 1; i <= n && k < l->max; i++) {
                lua_rawgeti(L, -1, i);
                if (lua_istable(L, -1)) {
                    const EntityType *et = NULL;
                    rawfield(-1, "type");
                    if (lua_type(L, -1) == LUA_TSTRING) et = entity_type_by_name(lua_tostring(L, -1));
                    lua_pop(L, 1);
                    int idx = get_int(-1, "_i", -1);
                    if (et) {
                        ModSpawnEntry *d = &l->e[k];
                        int same = idx >= 0 && idx < nwas && entity_type_by_name(was[idx].name) == et;
                        d->name = same ? was[idx].name : et->name;
                        d->weight = get_int(-1, "weight", same ? was[idx].weight : 1);
                        d->min = get_int(-1, "min", same ? was[idx].min : 1);
                        d->max = get_int(-1, "max", same ? was[idx].max : 1);
                        d->placement = same ? was[idx].placement : -1;
                        /* [luagui] a handler's own entry: its table's number (spawner.c in_list) */
                        l->orig[k] = same ? worig[idx] : -2 - spawn_entry_id(-1);
                        if (d->weight > 0) k++;
                    }
                }
                lua_pop(L, 1);
            }
            l->n = k;
        }
        lua_pop(L, 1);
        break;
    }
    default: break;
    }
}

static void push_event_more(ModEvent *ev) {
    if (ev->type >= MOD_EV_PLAYER_TICK) { push_event_luaevents(ev); return; }
    switch (ev->type) {
    case MOD_EV_LIVING_FALL: set_num("distance", ev->f0); set_num("multiplier", ev->f1); break;
    case MOD_EV_LIVING_DROPS:
        lua_pushstring(L, ev->s0 ? ev->s0 : "generic"); lua_setfield(L, -2, "damage_type");
        push_other(ev, "source");
        set_int("looting", ev->i0);
        set_bool("recently_hit", ev->i1);
        push_stacks(ev); lua_setfield(L, -2, "drops");
        break;
    case MOD_EV_LIVING_XP_DROP: push_other(ev, "attacker"); set_int("xp", ev->i0); set_int("original_xp", ev->i1); break;
    case MOD_EV_LIVING_SET_TARGET: push_other(ev, "target"); break;
    case MOD_EV_LIVING_HEAL: set_num("amount", ev->f0); break;
    case MOD_EV_LIVING_DAMAGE:
        lua_pushstring(L, ev->s0 ? ev->s0 : "generic"); lua_setfield(L, -2, "damage_type");
        push_other(ev, "source");
        set_num("amount", ev->f0);
        break;
    case MOD_EV_LIVING_KNOCKBACK:
        push_other(ev, "attacker"); set_num("strength", ev->f0); set_num("ratio_x", ev->d0); set_num("ratio_z", ev->d1);
        break;
    case MOD_EV_STRUCK_BY_LIGHTNING: push_other(ev, "bolt"); break;
    case MOD_EV_ENTITY_MOUNT: push_other(ev, "mount"); set_bool("mounting", ev->i0); break;
    case MOD_EV_TRAVEL_DIMENSION: set_int("to", ev->i0); break;
    case MOD_EV_ITEM_TOSS:
        if (ev->other && ev->other->kind == ENT_PLAYER) { lua_pushstring(L, entity_player_name(ev->other)); lua_setfield(L, -2, "player"); }
        push_stack(&ev->entity->item, -1); lua_setfield(L, -2, "stack");
        break;
    case MOD_EV_ITEM_EXPIRE: set_int("extra_life", ev->i0); push_stack(&ev->entity->item, -1); lua_setfield(L, -2, "stack"); break;
    case MOD_EV_ENTITY_INTERACT:
        push_other(ev, "target");
        lua_pushstring(L, ev->i0 ? "off_hand" : "main_hand"); lua_setfield(L, -2, "hand");
        break;
    case MOD_EV_BLOCK_CLICK:
        push_xyz(ev);
        if (ev->w) { push_block_name(L, bs_block(world_get_state(ev->w, ev->x, ev->y, ev->z))); lua_setfield(L, -2, "block"); }
        set_int("face", ev->i0);
        set_bool("deny_block", ev->result & 1);
        set_bool("deny_item", (ev->result >> 1) & 1);
        break;
    case MOD_EV_PLAYER_CLONE: push_other(ev, "original"); set_bool("was_death", ev->i0); break;
    case MOD_EV_START_TRACKING: case MOD_EV_STOP_TRACKING: push_other(ev, "target"); break;
    case MOD_EV_PLAYER_SLEEP: push_xyz(ev); break;
    case MOD_EV_PLAYER_WAKE:
        set_bool("immediately", ev->i0); set_bool("update_world", ev->i1); set_bool("set_spawn", ev->i2);
        break;
    case MOD_EV_PICKUP_XP: push_other(ev, "orb"); break;
    case MOD_EV_HARVEST_DROPS:
        push_xyz(ev);
        push_block_name(L, bs_block((BState)ev->i0)); lua_setfield(L, -2, "block");
        set_int("fortune", ev->i1);
        set_bool("silk_touch", ev->i2);
        set_num("chance", ev->f0);
        push_stacks(ev); lua_setfield(L, -2, "drops");
        if (ev->entity && ev->entity->kind == ENT_PLAYER) { lua_pushstring(L, entity_player_name(ev->entity)); lua_setfield(L, -2, "harvester"); }
        break;
    case MOD_EV_CHUNK_LOAD: case MOD_EV_CHUNK_UNLOAD: set_int("chunk_x", ev->x); set_int("chunk_z", ev->z); break;
    case MOD_EV_CROP_GROW_PRE:
        push_xyz(ev); push_block_name(L, bs_block((BState)ev->i0)); lua_setfield(L, -2, "block");
        push_result(ev->i1, "result");
        break;
    case MOD_EV_CROP_GROW_POST:
        push_xyz(ev);
        push_block_name(L, bs_block((BState)ev->i0)); lua_setfield(L, -2, "block");
        push_block_name(L, bs_block((BState)ev->i1)); lua_setfield(L, -2, "new_block");
        break;
    case MOD_EV_CHECK_SPAWN:
        set_num("x", ev->d0); set_num("y", ev->d1); set_num("z", ev->d2);
        set_bool("spawner", ev->i0);
        if (ev->s0) { lua_pushstring(L, ev->s0); lua_setfield(L, -2, "entity_type"); }
        push_result(ev->i1, "result");
        break;
    case MOD_EV_ALLOW_DESPAWN: push_result(ev->i1, "result"); break;
    case MOD_EV_ENDER_TELEPORT:
        set_num("target_x", ev->d0); set_num("target_y", ev->d1); set_num("target_z", ev->d2); set_num("damage", ev->f0);
        break;
    case MOD_EV_EQUIPMENT_CHANGE:
        lua_pushstring(L, EQUIPMENT_SLOTS[ev->i0 < 0 || ev->i0 > 5 ? 0 : ev->i0]); lua_setfield(L, -2, "slot");
        if (ev->nstacks > 0) { push_stack(&ev->stacks[0], -1); lua_setfield(L, -2, "from"); }
        if (ev->nstacks > 1) { push_stack(&ev->stacks[1], -1); lua_setfield(L, -2, "to"); }
        break;
    case MOD_EV_NOTE_PLAY: push_xyz(ev); set_int("instrument", ev->i0); set_int("note", ev->i1); break;
    case MOD_EV_FARMLAND_TRAMPLE: push_xyz(ev); set_num("distance", ev->f0); break;
    case MOD_EV_CLIENT_CONNECT: case MOD_EV_CLIENT_DISCONNECT: set_bool("local", ev->i0); break;
    case MOD_EV_FOV_UPDATE: set_num("fov", ev->f0); set_num("new_fov", ev->f1); break;
    case MOD_EV_ENTITY_INTERACT_AT:
        push_other(ev, "target");
        set_num("hit_x", ev->d0); set_num("hit_y", ev->d1); set_num("hit_z", ev->d2);
        lua_pushstring(L, ev->i0 ? "off_hand" : "main_hand"); lua_setfield(L, -2, "hand");
        break;
    case MOD_EV_PLAYER_SET_SPAWN: push_xyz(ev); set_bool("forced", ev->i0); set_bool("cleared", !ev->i2); break;
    case MOD_EV_EXPLOSION_DETONATE: {
        set_num("x", ev->d0); set_num("y", ev->d1); set_num("z", ev->d2); set_num("size", ev->f0);
        lua_createtable(L, ev->nlist / 3, 0);
        for (int i = 0; i + 2 < ev->nlist; i += 3) {
            lua_createtable(L, 3, 0);
            for (int k = 0; k < 3; k++) { lua_pushinteger(L, ev->list[i + k]); lua_rawseti(L, -2, k + 1); }
            lua_rawseti(L, -2, i / 3 + 1);
        }
        lua_setfield(L, -2, "blocks");
        lua_createtable(L, ev->nents, 0);
        for (int i = 0; i < ev->nents; i++) { push_entity(L, ev->ents[i]); lua_rawseti(L, -2, i + 1); }
        lua_setfield(L, -2, "entities");
        break;
    }
    case MOD_EV_NEIGHBOR_NOTIFY:
        push_xyz(ev); push_block_name(L, bs_block((BState)ev->i0)); lua_setfield(L, -2, "block");
        set_int("sides", ev->i1); set_bool("force_redstone", ev->i2);
        break;
    case MOD_EV_CONTAINER_OPEN: case MOD_EV_CONTAINER_CLOSE: set_int("window", ev->i0); break;
    case MOD_EV_CLICK_EMPTY:
        lua_pushstring(L, ev->i0 ? "right" : "left"); lua_setfield(L, -2, "button");
        lua_pushstring(L, ev->i1 ? "off_hand" : "main_hand"); lua_setfield(L, -2, "hand");
        break;
    case MOD_EV_USE_HOE:
        push_xyz(ev);
        if (ev->nstacks) { push_stack(&ev->stacks[0], -1); lua_setfield(L, -2, "stack"); }
        push_result(0, "result");
        break;
    case MOD_EV_ARROW_NOCK: case MOD_EV_ARROW_LOOSE:
        if (ev->nstacks) { push_stack(&ev->stacks[0], -1); lua_setfield(L, -2, "bow"); }
        set_bool("has_ammo", ev->i1);
        if (ev->type == MOD_EV_ARROW_LOOSE) set_int("charge", ev->i0);
        else { lua_pushstring(L, ev->i0 ? "off_hand" : "main_hand"); lua_setfield(L, -2, "hand"); push_result(ev->i2, "result"); }
        break;
    case MOD_EV_USE_ITEM_START: case MOD_EV_USE_ITEM_TICK: case MOD_EV_USE_ITEM_STOP: case MOD_EV_USE_ITEM_FINISH:
        if (ev->nstacks > 0) { push_stack(&ev->stacks[0], -1); lua_setfield(L, -2, "stack"); }
        if (ev->type == MOD_EV_USE_ITEM_FINISH) { if (ev->nstacks > 1) { push_stack(&ev->stacks[1], -1); lua_setfield(L, -2, "result"); } }
        else set_int("duration", ev->i0);
        break;
    case MOD_EV_CRITICAL_HIT:
        push_other(ev, "target"); set_bool("vanilla", ev->i0); set_num("modifier", ev->f0); push_result(ev->i1, "result");
        break;
    case MOD_EV_SLEEP_TIME_CHECK: case MOD_EV_SLEEP_LOCATION_CHECK: push_xyz(ev); push_result(ev->i1, "result"); break;
    case MOD_EV_LOOTING_LEVEL:
        push_other(ev, "killer");
        lua_pushstring(L, ev->s0 ? ev->s0 : "generic"); lua_setfield(L, -2, "damage_type");
        set_int("level", ev->i0);
        break;
    case MOD_EV_ANVIL_UPDATE: case MOD_EV_ANVIL_REPAIR:
        if (ev->nstacks > 0) { push_stack(&ev->stacks[0], -1); lua_setfield(L, -2, "left"); }
        if (ev->nstacks > 1) { push_stack(&ev->stacks[1], -1); lua_setfield(L, -2, "right"); }
        if (ev->type == MOD_EV_ANVIL_REPAIR) {
            if (ev->nstacks > 2) { push_stack(&ev->stacks[2], -1); lua_setfield(L, -2, "output"); }
            set_num("break_chance", ev->f0);
        } else {
            if (ev->s0) { lua_pushstring(L, ev->s0); lua_setfield(L, -2, "name"); }
            set_int("cost", ev->i0);
            set_int("material_cost", ev->i1);
        }
        break;
    case MOD_EV_PROJECTILE_IMPACT:
        lua_pushstring(L, ev->i0 == 2 ? "entity" : "block"); lua_setfield(L, -2, "hit");
        if (ev->i0 == 2) push_other(ev, "target"); else push_xyz(ev);
        break;
    case MOD_EV_ANIMAL_TAME: push_other(ev, "tamer"); break;
    case MOD_EV_BABY_SPAWN:
        push_other(ev, "mate");
        /* r4: BabyEntitySpawnEvent.getChild - the one the parents made, not in the world yet (the pending entity) */
        if (ev->i0 >= 0) { push_entity(L, world_entity_by_id(ev->w, ev->i0)); lua_setfield(L, -2, "child"); }
        break;
    case MOD_EV_CHUNK_DATA_LOAD: case MOD_EV_CHUNK_DATA_SAVE: push_chunk_data(ev); break;
    case MOD_EV_MISSING_MAPPINGS: push_missing(ev); break;
    case MOD_EV_ITEM_FISHED: push_other(ev, "angler"); push_stacks(ev); lua_setfield(L, -2, "drops"); set_int("rod_damage", ev->i0); break;
    case MOD_EV_LIVING_DESTROY_BLOCK: push_xyz(ev); push_block_name(L, bs_block((BState)ev->i0)); lua_setfield(L, -2, "block"); break;
    case MOD_EV_MOUSE: set_int("button", ev->i0); set_bool("pressed", ev->i1); set_int("wheel", ev->i2); break;
    case MOD_EV_PLAY_SOUND:
        lua_pushstring(L, ev->replacement ? ev->replacement : ev->s0 ? ev->s0 : ""); lua_setfield(L, -2, "sound");
        lua_pushstring(L, ev->s0 ? ev->s0 : ""); lua_setfield(L, -2, "original");
        set_int("category", ev->i0); set_num("volume", ev->f0); set_num("pitch", ev->f1);
        set_num("x", ev->d0); set_num("y", ev->d1); set_num("z", ev->d2);
        break;
    case MOD_EV_LOOT_TABLE_LOAD:
        lua_pushstring(L, ev->s0 ? ev->s0 : ""); lua_setfield(L, -2, "name");
        lua_pushstring(L, ev->replacement ? ev->replacement : ev->s1 ? ev->s1 : ""); lua_setfield(L, -2, "json");
        break;
    case MOD_EV_GUI_OPEN: if (ev->s0) { lua_pushstring(L, ev->s0); lua_setfield(L, -2, "screen"); } break;
    case MOD_EV_BREAK_SPEED:
        push_xyz(ev); push_block_name(L, bs_block((BState)ev->i0)); lua_setfield(L, -2, "block");
        set_num("speed", ev->f0); set_num("new_speed", ev->f1);
        break;
    case MOD_EV_HARVEST_CHECK: push_block_name(L, bs_block((BState)ev->i0)); lua_setfield(L, -2, "block"); set_bool("can_harvest", ev->i1); break;
    case MOD_EV_BONEMEAL:
        push_xyz(ev); push_block_name(L, bs_block((BState)ev->i0)); lua_setfield(L, -2, "block"); push_result(ev->i1, "result");
        break;
    case MOD_EV_FILL_BUCKET:
        if (ev->nstacks) { push_stack(&ev->stacks[0], -1); lua_setfield(L, -2, "bucket"); }
        lua_pushstring(L, ev->i0 == 1 ? "block" : ev->i0 == 2 ? "entity" : "miss"); lua_setfield(L, -2, "hit");
        push_xyz(ev);
        push_result(0, "result");
        break;
    case MOD_EV_POTION_APPLICABLE: case MOD_EV_POTION_ADDED: case MOD_EV_POTION_REMOVE: case MOD_EV_POTION_EXPIRY: {
        const char *n = potion_short_name(ev->i0);
        const ModPotionDef *mp = n ? NULL : mods_reg_potion_by_id(ev->i0);   /* luareg: a Lua mod's potion */
        if (n) { lua_pushfstring(L, "minecraft:%s", n); lua_setfield(L, -2, "effect"); }
        else if (mp) { lua_pushstring(L, mp->full); lua_setfield(L, -2, "effect"); }
        set_int("effect_id", ev->i0);
        set_int("amplifier", ev->i2);
        set_num("seconds", (ev->type == MOD_EV_POTION_APPLICABLE ? ev->x : ev->i1) / 20.0);
        if (ev->type == MOD_EV_POTION_APPLICABLE) push_result(ev->i1, "result");
        if (ev->type == MOD_EV_POTION_ADDED && ev->x) {
            lua_createtable(L, 0, 2);
            lua_pushinteger(L, ev->y); lua_setfield(L, -2, "amplifier");
            lua_pushnumber(L, ev->z / 20.0); lua_setfield(L, -2, "seconds");
            lua_setfield(L, -2, "old");
        }
        break;
    }
    case MOD_EV_FLYABLE_FALL: set_num("distance", ev->f0); set_num("multiplier", ev->f1); break;
    case MOD_EV_ADVANCEMENT: if (ev->s0) { lua_pushstring(L, ev->s0); lua_setfield(L, -2, "advancement"); } break;   /* luareg */
    case MOD_EV_POTION_BREW_PRE: case MOD_EV_POTION_BREW_POST:   /* luareg: the stand's five slots, by place */
        push_xyz(ev);
        push_stacks(ev); lua_setfield(L, -2, "stacks");
        break;
    case MOD_EV_SPECIAL_SPAWN:
        set_num("x", ev->d0); set_num("y", ev->d1); set_num("z", ev->d2);
        set_bool("spawner", ev->i0);
        if (ev->s0) { lua_pushstring(L, ev->s0); lua_setfield(L, -2, "entity_type"); }
        break;
    case MOD_EV_ITEM_TOOLTIP:
        if (ev->nstacks) { push_stack(&ev->stacks[0], -1); lua_setfield(L, -2, "stack"); }
        set_bool("advanced", ev->i0);
        lua_createtable(L, ev->nlines, 0);
        for (int i = 0; i < ev->nlines; i++) { lua_pushstring(L, ev->lines[i] ? ev->lines[i] : ""); lua_rawseti(L, -2, i + 1); }
        lua_setfield(L, -2, "lines");
        break;
    default: break;
    }
}

/* what a listener may change of those events ("rw" in mods.h) */
static void read_back_more(ModEvent *ev, int t) {
    if (ev->type >= MOD_EV_PLAYER_TICK) { read_back_luaevents(ev, t); return; }
    switch (ev->type) {
    case MOD_EV_LIVING_FALL: ev->f0 = (float)get_num(t, "distance", ev->f0); ev->f1 = (float)get_num(t, "multiplier", ev->f1); break;
    case MOD_EV_POTION_BREW_PRE: case MOD_EV_POTION_BREW_POST:   /* luareg: setItem(i, stack), slot by slot */
        rawfield(t, "stacks");
        for (int i = 0; lua_istable(L, -1) && i < ev->nstacks; i++) {
            lua_rawgeti(L, -1, i + 1);
            const Item *it = NULL;
            int count = 0, damage = 0;
            if (lua_istable(L, -1)) {
                it = get_item(-1);
                count = get_int(-1, "count", 1);
                damage = get_int(-1, "damage", 0);
            }
            lua_pop(L, 1);
            ItemStack *s = &ev->stacks[i];
            if (!it || it->id <= 0 || count <= 0) { stack_free(s); *s = stack_make(0, 0, 0); continue; }
            if (s->id == it->id) { s->count = count; s->damage = damage; continue; }   /* its tag kept */
            stack_free(s);
            *s = stack_make(it->id, count, damage);
        }
        lua_pop(L, 1);
        break;
    case MOD_EV_LIVING_DROPS: case MOD_EV_HARVEST_DROPS:
        read_stacks(ev, t, "drops");
        if (ev->type == MOD_EV_HARVEST_DROPS) ev->f0 = (float)get_num(t, "chance", ev->f0);
        break;
    case MOD_EV_LIVING_XP_DROP: ev->i0 = get_int(t, "xp", ev->i0); break;
    case MOD_EV_LIVING_HEAL: case MOD_EV_LIVING_DAMAGE: ev->f0 = (float)get_num(t, "amount", ev->f0); break;
    case MOD_EV_LIVING_KNOCKBACK:
        ev->f0 = (float)get_num(t, "strength", ev->f0);
        ev->d0 = get_num(t, "ratio_x", ev->d0);
        ev->d1 = get_num(t, "ratio_z", ev->d1);
        break;
    case MOD_EV_ITEM_EXPIRE: ev->i0 = get_int(t, "extra_life", ev->i0); break;
    case MOD_EV_BABY_SPAWN: {
        /* r4: BabyEntitySpawnEvent.setChild - another entity (one the handler spawned: its table or its id), or nil
         * for none */
        rawfield(t, "child");
        if (lua_isnil(L, -1)) ev->i0 = -1;
        else if (lua_type(L, -1) == LUA_TNUMBER) ev->i0 = (int)lua_tointeger(L, -1);
        else if (lua_istable(L, -1)) ev->i0 = get_int(-1, "id", ev->i0);
        lua_pop(L, 1);
        break;
    }
    case MOD_EV_CHUNK_DATA_LOAD: case MOD_EV_CHUNK_DATA_SAVE: g_cd_root = NULL; break;   /* its proxy is spent */
    case MOD_EV_MISSING_MAPPINGS: read_missing(ev, t); break;
    case MOD_EV_BLOCK_CLICK:
        ev->result = (get_bool(t, "deny_block", ev->result & 1) ? 1 : 0) | (get_bool(t, "deny_item", (ev->result >> 1) & 1) ? 2 : 0);
        break;
    case MOD_EV_PLAYER_SLEEP: {
        rawfield(t, "result");
        if (lua_type(L, -1) == LUA_TSTRING) {
            const char *s = lua_tostring(L, -1);
            for (int i = 0; SLEEP_RESULTS[i]; i++) if (!strcmp(SLEEP_RESULTS[i], s)) ev->i0 = i + 1;
        }
        lua_pop(L, 1);
        break;
    }
    case MOD_EV_CROP_GROW_PRE: case MOD_EV_CHECK_SPAWN: case MOD_EV_ALLOW_DESPAWN:
        ev->i1 = read_result(t, "result", ev->i1);
        break;
    case MOD_EV_ENDER_TELEPORT:
        ev->d0 = get_num(t, "target_x", ev->d0);
        ev->d1 = get_num(t, "target_y", ev->d1);
        ev->d2 = get_num(t, "target_z", ev->d2);
        ev->f0 = (float)get_num(t, "damage", ev->f0);
        break;
    case MOD_EV_NOTE_PLAY: ev->i0 = get_int(t, "instrument", ev->i0); ev->i1 = get_int(t, "note", ev->i1); break;
    case MOD_EV_FOV_UPDATE: ev->f1 = (float)get_num(t, "new_fov", ev->f1); break;
    case MOD_EV_EXPLOSION_DETONATE: {
        /* the blocks: a new list as the listener left it; the entities: those still in its list, in their order */
        rawfield(t, "blocks");
        if (lua_istable(L, -1)) {
            int n = (int)lua_objlen(L, -1), k = 0;
            int *out = n > 0 ? xmalloc(sizeof(int) * 3 * (size_t)n) : NULL;
            for (int i = 1; i <= n; i++) {
                lua_rawgeti(L, -1, i);
                if (lua_istable(L, -1)) {
                    int ok = 1, c3[3] = {0, 0, 0};
                    for (int c = 0; c < 3; c++) {
                        lua_rawgeti(L, -1, c + 1);
                        if (lua_type(L, -1) == LUA_TNUMBER) c3[c] = (int)lua_tointeger(L, -1); else ok = 0;
                        lua_pop(L, 1);
                    }
                    if (ok) { out[k * 3] = c3[0]; out[k * 3 + 1] = c3[1]; out[k * 3 + 2] = c3[2]; k++; }
                }
                lua_pop(L, 1);
            }
            free(ev->list);
            ev->list = out;
            ev->nlist = k * 3;
        }
        lua_pop(L, 1);
        rawfield(t, "entities");
        if (lua_istable(L, -1)) {
            int n = (int)lua_objlen(L, -1), k = 0;
            for (int j = 0; j < ev->nents; j++) {
                int keep = 0;
                for (int i = 1; i <= n && !keep; i++) {
                    lua_rawgeti(L, -1, i);
                    if (lua_istable(L, -1)) keep = get_num(-1, "id", -1.0) == ev->ents[j]->id;
                    lua_pop(L, 1);
                }
                if (keep) ev->ents[k++] = ev->ents[j];
            }
            ev->nents = k;
        }
        lua_pop(L, 1);
        break;
    }
    case MOD_EV_USE_HOE: { int r = read_result(t, "result", 0); ev->i0 = r; break; }
    case MOD_EV_ARROW_NOCK: ev->i2 = read_result(t, "result", ev->i2); break;
    case MOD_EV_ARROW_LOOSE: ev->i0 = get_int(t, "charge", ev->i0); break;
    case MOD_EV_USE_ITEM_START: case MOD_EV_USE_ITEM_TICK: case MOD_EV_USE_ITEM_STOP:
        ev->i0 = get_int(t, "duration", ev->i0);
        break;
    case MOD_EV_USE_ITEM_FINISH: {
        rawfield(t, "result");
        if (lua_istable(L, -1) && ev->nstacks > 1) {
            const Item *it = get_item(-1);
            int count = get_int(-1, "count", 1), damage = get_int(-1, "damage", 0);
            if (!it || it->id != ev->stacks[1].id || count != ev->stacks[1].count || damage != ev->stacks[1].damage) {
                stack_free(&ev->stacks[1]);
                ev->stacks[1] = it && count > 0 ? stack_make(it->id, count, damage) : stack_make(0, 0, 0);
            }
        }
        lua_pop(L, 1);
        break;
    }
    case MOD_EV_CRITICAL_HIT: ev->i1 = read_result(t, "result", ev->i1); ev->f0 = (float)get_num(t, "modifier", ev->f0); break;
    case MOD_EV_SLEEP_TIME_CHECK: case MOD_EV_SLEEP_LOCATION_CHECK: ev->i1 = read_result(t, "result", ev->i1); break;
    case MOD_EV_LOOTING_LEVEL: ev->i0 = get_int(t, "level", ev->i0); break;
    case MOD_EV_ANVIL_UPDATE: {
        ev->i0 = get_int(t, "cost", ev->i0);
        ev->i1 = get_int(t, "material_cost", ev->i1);
        rawfield(t, "output");
        if (lua_istable(L, -1) && ev->nstacks > 2) {
            const Item *it = get_item(-1);
            int count = get_int(-1, "count", 1), damage = get_int(-1, "damage", 0);
            stack_free(&ev->stacks[2]);
            ev->stacks[2] = it && count > 0 ? stack_make(it->id, count, damage) : stack_make(0, 0, 0);
        }
        lua_pop(L, 1);
        break;
    }
    case MOD_EV_ANVIL_REPAIR: ev->f0 = (float)get_num(t, "break_chance", ev->f0); break;
    case MOD_EV_BREAK_SPEED: ev->f1 = (float)get_num(t, "new_speed", ev->f1); break;
    case MOD_EV_HARVEST_CHECK: ev->i1 = get_bool(t, "can_harvest", ev->i1); break;
    case MOD_EV_POTION_APPLICABLE: ev->i1 = read_result(t, "result", ev->i1); break;
    case MOD_EV_BONEMEAL: ev->i1 = read_result(t, "result", ev->i1); break;
    case MOD_EV_FILL_BUCKET: {
        ev->i1 = read_result(t, "result", 0);
        rawfield(t, "filled");
        if (lua_type(L, -1) == LUA_TSTRING && ev->nstacks > 1) {
            const Item *it = item_by_name(lua_tostring(L, -1));
            stack_free(&ev->stacks[1]);
            ev->stacks[1] = it ? stack_make(it->id, 1, 0) : stack_make(0, 0, 0);
        }
        lua_pop(L, 1);
        break;
    }
    case MOD_EV_ITEM_FISHED: ev->i0 = get_int(t, "rod_damage", ev->i0); break;
    case MOD_EV_PLAY_SOUND: case MOD_EV_LOOT_TABLE_LOAD: {
        rawfield(t, ev->type == MOD_EV_PLAY_SOUND ? "sound" : "json");
        if (lua_isstring(L, -1)) {
            const char *s = lua_tostring(L, -1), *was = ev->replacement ? ev->replacement : ev->s1;
            if (!was || strcmp(s, was)) { free(ev->replacement); ev->replacement = xstrdup(s); }
        }
        lua_pop(L, 1);
        break;
    }
    case MOD_EV_ITEM_TOOLTIP: {
        rawfield(t, "lines");
        if (lua_istable(L, -1)) {
            int n = (int)lua_objlen(L, -1), k = 0;
            char **out = n > 0 ? xmalloc(sizeof(char *) * (size_t)n) : NULL;
            for (int i = 1; i <= n; i++) {
                lua_rawgeti(L, -1, i);
                if (lua_isstring(L, -1)) out[k++] = xstrdup(lua_tostring(L, -1));
                lua_pop(L, 1);
            }
            mods_event_lines_set(ev, out, k);
        }
        lua_pop(L, 1);
        break;
    }
    default: break;
    }
}

static void push_event(ModEvent *ev) {
    lua_createtable(L, 0, 10);
    lua_pushstring(L, EVENT_NAMES[ev->type]);
    lua_setfield(L, -2, "type");
    lua_pushboolean(L, ev->cancellable);
    lua_setfield(L, -2, "cancellable");
    lua_pushboolean(L, ev->cancelled);
    lua_setfield(L, -2, "cancelled");
    switch (ev->type) {
    case MOD_EV_TICK:
    case MOD_EV_SERVER_TICK:
        lua_pushstring(L, ev->i0 ? "end" : "start");
        lua_setfield(L, -2, "phase");
        break;
    case MOD_EV_WORLD_TICK:
        lua_pushstring(L, ev->i0 ? "end" : "start");
        lua_setfield(L, -2, "phase");
        if (ev->w) { lua_pushinteger(L, ev->w->dimension); lua_setfield(L, -2, "dimension"); }
        break;
    case MOD_EV_WORLD_LOAD:
    case MOD_EV_WORLD_SAVE:
    case MOD_EV_WORLD_UNLOAD:
        if (ev->w) {
            lua_pushinteger(L, ev->w->dimension); lua_setfield(L, -2, "dimension");
            lua_pushboolean(L, ev->w->is_remote); lua_setfield(L, -2, "remote");
        }
        break;
    case MOD_EV_CHUNK_WATCH:
        lua_pushinteger(L, ev->x); lua_setfield(L, -2, "chunk_x");
        lua_pushinteger(L, ev->z); lua_setfield(L, -2, "chunk_z");
        lua_pushboolean(L, ev->i0); lua_setfield(L, -2, "watch");
        break;
    case MOD_EV_KEY_INPUT:
        lua_pushinteger(L, ev->i0); lua_setfield(L, -2, "key");
        lua_pushboolean(L, ev->i1); lua_setfield(L, -2, "down");
        lua_pushboolean(L, ev->i0 < 0); lua_setfield(L, -2, "mouse");
        break;
    case MOD_EV_BLOCK_BREAK:
    case MOD_EV_BLOCK_PLACE:
        lua_pushinteger(L, ev->x); lua_setfield(L, -2, "x");
        lua_pushinteger(L, ev->y); lua_setfield(L, -2, "y");
        lua_pushinteger(L, ev->z); lua_setfield(L, -2, "z");
        if (ev->type == MOD_EV_BLOCK_BREAK) {
            push_block_name(L, bs_block((BState)ev->i0));
            lua_setfield(L, -2, "block");
        } else {
            push_item_name(L, item_by_id(ev->i0));
            lua_setfield(L, -2, "item");
        }
        if (ev->entity && ev->entity->player) {
            lua_pushstring(L, entity_player_name(ev->entity));
            lua_setfield(L, -2, "player");
        }
        break;
    case MOD_EV_PLAYER_JOIN:
        lua_pushstring(L, ev->s0 ? ev->s0 : "");
        lua_setfield(L, -2, "player");
        break;
    case MOD_EV_CHAT:
        lua_pushstring(L, ev->s0 ? ev->s0 : "");
        lua_setfield(L, -2, "sender");
        /* the message as the listeners before this one left it (ServerChatEvent's message is one object) */
        lua_pushstring(L, ev->replacement ? ev->replacement : ev->s1 ? ev->s1 : "");
        lua_setfield(L, -2, "message");
        break;
    case MOD_EV_PLAYER_LEAVE:
    case MOD_EV_PLAYER_RESPAWN:
    case MOD_EV_DIMENSION_CHANGE:
        lua_pushstring(L, ev->s0 ? ev->s0 : "");
        lua_setfield(L, -2, "player");
        if (ev->type == MOD_EV_PLAYER_RESPAWN) { lua_pushboolean(L, ev->i0); lua_setfield(L, -2, "end_exit"); }
        if (ev->type == MOD_EV_DIMENSION_CHANGE) {
            lua_pushinteger(L, ev->i0); lua_setfield(L, -2, "from");
            lua_pushinteger(L, ev->i1); lua_setfield(L, -2, "to");
        }
        break;
    case MOD_EV_ENTITY_DEATH:
    case MOD_EV_ENTITY_HURT:
    case MOD_EV_ENTITY_ATTACKED:
        lua_pushstring(L, ev->s0 ? ev->s0 : "generic");
        lua_setfield(L, -2, "damage_type");
        if (ev->other) { push_entity(L, ev->other); lua_setfield(L, -2, ev->type == MOD_EV_ENTITY_DEATH ? "killer" : "source"); }
        if (ev->type != MOD_EV_ENTITY_DEATH) { lua_pushnumber(L, ev->f0); lua_setfield(L, -2, "amount"); }
        break;
    case MOD_EV_ITEM_USE:
    case MOD_EV_ITEM_CRAFTED:
    case MOD_EV_ITEM_SMELTED:
    case MOD_EV_ITEM_PICKUP:
        push_item_name(L, item_by_id(ev->i0));
        lua_setfield(L, -2, "item");
        if (ev->type == MOD_EV_ITEM_USE) { lua_pushstring(L, ev->i1 ? "off_hand" : "main_hand"); lua_setfield(L, -2, "hand"); }
        else { lua_pushinteger(L, ev->i1); lua_setfield(L, -2, "count"); }
        break;
    case MOD_EV_BLOCK_INTERACT:
        lua_pushinteger(L, ev->x); lua_setfield(L, -2, "x");
        lua_pushinteger(L, ev->y); lua_setfield(L, -2, "y");
        lua_pushinteger(L, ev->z); lua_setfield(L, -2, "z");
        push_block_name(L, bs_block((BState)ev->i0));
        lua_setfield(L, -2, "block");
        lua_pushinteger(L, ev->i1); lua_setfield(L, -2, "face");
        break;
    case MOD_EV_ATTACK_ENTITY:
        if (ev->other) { push_entity(L, ev->other); lua_setfield(L, -2, "target"); }
        break;
    case MOD_EV_EXPLOSION:
        lua_pushinteger(L, ev->x); lua_setfield(L, -2, "x");
        lua_pushinteger(L, ev->y); lua_setfield(L, -2, "y");
        lua_pushinteger(L, ev->z); lua_setfield(L, -2, "z");
        lua_pushnumber(L, ev->f0); lua_setfield(L, -2, "strength");
        break;
    case MOD_EV_COMMAND:
        lua_pushstring(L, ev->s0 ? ev->s0 : "");
        lua_setfield(L, -2, "sender");
        lua_pushstring(L, ev->s1 ? ev->s1 : "");
        lua_setfield(L, -2, "command");
        break;
    case MOD_EV_SERVER_START:
        lua_pushstring(L, ev->s0 ? ev->s0 : "");
        lua_setfield(L, -2, "world");
        break;
    default:
        if (ev->type >= MOD_EV_FIRST_GATED) push_event_more(ev);
        break;
    }
    /* the entity an event is about, and where: every event that has them */
    if (ev->entity) {
        push_entity(L, ev->entity);
        lua_setfield(L, -2, "entity");
        if (ev->entity->kind == ENT_PLAYER && ev->type != MOD_EV_BLOCK_BREAK && ev->type != MOD_EV_BLOCK_PLACE) {
            lua_pushstring(L, entity_player_name(ev->entity));
            lua_setfield(L, -2, "player");
        }
    }
    if (ev->w) {
        lua_pushinteger(L, ev->w->dimension); lua_setfield(L, -2, "dimension");
        lua_pushboolean(L, ev->w->is_remote); lua_setfield(L, -2, "remote");
    }
}

static void read_back(ModEvent *ev, int t) {
    /* Event.setCanceled both ways, as on Forge's bus: a listener that receives cancelled events may un-cancel one */
    if (ev->cancellable) ev->cancelled = get_bool(t, "cancelled", 0) ? 1 : 0;
    if (ev->type >= MOD_EV_FIRST_GATED) read_back_more(ev, t);
    if (ev->type == MOD_EV_ENTITY_HURT) ev->f0 = (float)get_num(t, "amount", ev->f0);   /* LivingHurtEvent.setAmount */
    if (ev->type == MOD_EV_CHAT) {
        rawfield(t, "message");
        if (lua_isstring(L, -1)) {
            const char *s = lua_tostring(L, -1), *was = ev->replacement ? ev->replacement : ev->s1;
            if (!was || strcmp(s, was)) {
                free(ev->replacement);
                ev->replacement = xstrdup(s);
            }
        }
        lua_pop(L, 1);
    }
}

/* read_back as a protected call: (event table, ModEvent *) */
static int l_read_back(lua_State *ls) {
    read_back(lua_touserdata(ls, 2), 1);
    return 0;
}

void modlua_dispatch(void *ctx, ModEvent *ev) {
    int idx = (int)(intptr_t)ctx;
    const char *mod;
    World *saved = g_cur_world;
    if (!L) return;
    reg_get(&K_HANDLERS);
    lua_rawgeti(L, -1, idx);
    if (!lua_istable(L, -1)) { lua_pop(L, 2); return; }
    lua_getfield(L, -1, "mod");
    mod = lua_tostring(L, -1);
    mod_enter(mod ? mod : "");
    lua_pop(L, 1);
    if (mod_is_broken(g_cur_mod)) { lua_pop(L, 2); mod_leave(); return; }

    g_cur_world = ev->w ? ev->w : ev->entity ? ev->entity->world : NULL;
    lua_getfield(L, -1, "fn");
    push_event(ev);
    lua_pushvalue(L, -1);           /* keep a copy to read back after the call */
    lua_insert(L, -3);              /* ... evcopy fn ev */
    if (protected_call(1, 0, g_cur_mod)) {
        /* [luaevents] the read-back is the mod's too: behind the same boundary as its handler */
        lua_pushcfunction(L, l_read_back);
        lua_pushvalue(L, -2);
        lua_pushlightuserdata(L, ev);
        protected_call(2, 0, g_cur_mod);
    }
    if (ev->type == MOD_EV_CHUNK_DATA_LOAD || ev->type == MOD_EV_CHUNK_DATA_SAVE) g_cd_root = NULL;   /* spent, error or not */
    if (ev->type == MOD_EV_REPLACE_BIOME_BLOCKS) g_primer = NULL;
    lua_pop(L, 3);                  /* evcopy, handler entry, handlers */
    g_cur_world = saved;
    mod_leave();
}

/* A mod screen's on_click, after a slot changed (gui_containers.c: Container.detectAndSendChanges is the same
 * point). Nothing is passed and nothing is returned: the mod reads and writes the screen's slots through
 * sc.gui.* and cannot refuse the click, which is what an IInventory.markDirty listener can do in Forge. */
static void modlua_gui_click_locked(const char *mod_id, const char *gui_name);
void modlua_gui_click(const char *mod_id, const char *gui_name) {
    mods_lock();
    modlua_gui_click_locked(mod_id, gui_name);
    mods_unlock();
}

static void modlua_gui_click_locked(const char *mod_id, const char *gui_name) {
    char key[160];
    if (!L || mod_is_broken(mod_id)) return;
    snprintf(key, sizeof key, "%s:%s", mod_id, gui_name);
    reg_get(&K_GUIS);
    lua_getfield(L, -1, key);
    if (!lua_istable(L, -1)) { lua_pop(L, 2); return; }
    lua_getfield(L, -1, "on_click");
    if (!lua_isfunction(L, -1)) { lua_pop(L, 3); return; }
    mod_enter(mod_id);
    if (protected_call(0, 0, g_cur_mod)) { /* nothing to read back */ }
    lua_pop(L, 2);
    mod_leave();
}

static int modlua_item_use_locked(const char *mod_id, const char *item_name, const char *which,
                                  struct Entity *player, struct World *w, int x, int y, int z);
int modlua_item_use(const char *mod_id, const char *item_name, const char *which,
                    struct Entity *player, struct World *w, int x, int y, int z) {
    int r;
    mods_lock();
    r = modlua_item_use_locked(mod_id, item_name, which, player, w, x, y, z);
    mods_unlock();
    return r;
}

static int modlua_item_use_locked(const char *mod_id, const char *item_name, const char *which,
                                  struct Entity *player, struct World *w, int x, int y, int z) {
    char key[160];
    World *saved = g_cur_world;
    int handled = 0;
    if (!L || mod_is_broken(mod_id)) return 0;
    snprintf(key, sizeof key, "%s:%s", mod_id, item_name);
    reg_get(&K_ITEMS);
    lua_getfield(L, -1, key);
    if (!lua_istable(L, -1)) { lua_pop(L, 2); return 0; }
    lua_getfield(L, -1, which);
    if (!lua_isfunction(L, -1)) { lua_pop(L, 3); return 0; }
    mod_enter(mod_id);
    g_cur_world = w;
    lua_createtable(L, 0, 4);
    lua_pushinteger(L, x); lua_setfield(L, -2, "x");
    lua_pushinteger(L, y); lua_setfield(L, -2, "y");
    lua_pushinteger(L, z); lua_setfield(L, -2, "z");
    if (player && player->player) {
        lua_pushstring(L, entity_player_name(player));
        lua_setfield(L, -2, "player");
    }
    /* The two pieces of state an item callback almost always wants and would otherwise have no way to read:
     * ItemStack.onItemUse gets the player and the world, and a Forge item asks them for exactly these. */
    lua_pushboolean(L, player ? player->sneaking : 0);
    lua_setfield(L, -2, "sneaking");
    lua_pushinteger(L, w ? w->dimension : 0);
    lua_setfield(L, -2, "dimension");
    /* World.isRemote. ItemStack.onItemUse runs on both sides - the client predicts the use and the server
     * performs it - so this callback runs twice for one click, exactly as a Forge item's does. A Forge mod
     * tells them apart with "if (!world.isRemote)" and so must a mod here: without it, anything the callback
     * does with a side effect happens twice. */
    lua_pushboolean(L, w ? w->is_remote : 0);
    lua_setfield(L, -2, "remote");
    /* [luaent] the hand and the stack in it (a reference sc.capabilities and sc.items take: the stack's capabilities) */
    lua_pushstring(L, g_mods_use_hand ? "off_hand" : "main_hand");
    lua_setfield(L, -2, "hand");
    if (player && player->player) { modlua_ent_push_held(player, w, g_mods_use_hand); lua_setfield(L, -2, "stack"); }
    if (protected_call(1, 1, g_cur_mod)) {
        handled = lua_toboolean(L, -1);
        lua_pop(L, 1);
    }
    lua_pop(L, 2);
    g_cur_world = saved;
    mod_leave();
    return handled;
}

/* r4: Item.getEntityLifespan(stack, world) for a Lua item whose entity_lifespan is a function: called with {stack,
 * dimension, remote} as EntityItem's constructor asks (an item dropped, thrown or spilled), its number of ticks back */
int modlua_item_lifespan(const char *mod_id, const char *item_name, const struct ItemStack *s, struct World *w, int *out) {
    char key[160];
    int answered = 0;
    mods_lock();
    if (!L || mod_is_broken(mod_id)) { mods_unlock(); return 0; }
    World *saved = g_cur_world;
    snprintf(key, sizeof key, "%s:%s", mod_id, item_name);
    reg_get(&K_ITEMS);
    lua_getfield(L, -1, key);
    if (!lua_istable(L, -1)) { lua_pop(L, 2); mods_unlock(); return 0; }
    lua_getfield(L, -1, "entity_lifespan");
    if (!lua_isfunction(L, -1)) { lua_pop(L, 3); mods_unlock(); return 0; }
    mod_enter(mod_id);
    g_cur_world = w;
    lua_createtable(L, 0, 3);
    push_stack(s, -1);
    lua_setfield(L, -2, "stack");
    lua_pushinteger(L, w ? w->dimension : 0);
    lua_setfield(L, -2, "dimension");
    lua_pushboolean(L, w ? w->is_remote : 0);
    lua_setfield(L, -2, "remote");
    if (protected_call(1, 1, g_cur_mod)) {
        if (lua_isnumber(L, -1)) { *out = (int)lua_tonumber(L, -1); answered = 1; }
        lua_pop(L, 1);
    }
    lua_pop(L, 2);
    g_cur_world = saved;
    mod_leave();
    mods_unlock();
    return answered;
}

/* ---- a Lua mob type's own behaviour ----
 * Pushes the type's callback `which` and the entity, under the bus lock; 0 (nothing pushed, lock released) when
 * the type has no such callback or its mod is broken. The caller unlocks after its protected_call. */
static int entity_cb_begin(const char *mod_id, const char *name, const char *which, Entity *e) {
    char key[160];
    mods_lock();
    if (!L || mod_is_broken(mod_id)) { mods_unlock(); return 0; }
    snprintf(key, sizeof key, "%s:%s", mod_id, name);
    reg_get(&K_ENTITIES);
    lua_getfield(L, -1, key);
    lua_remove(L, -2);
    if (!lua_istable(L, -1)) { lua_pop(L, 1); mods_unlock(); return 0; }
    lua_getfield(L, -1, which);
    lua_remove(L, -2);
    if (!lua_isfunction(L, -1)) { lua_pop(L, 1); mods_unlock(); return 0; }
    mod_enter(mod_id);
    push_entity(L, e);
    return 1;
}

/* EntityLiving.onLivingUpdate's subclass half: after the base type's own tick, every server tick */
void modlua_entity_tick(const char *mod_id, const char *name, struct Entity *e) {
    World *saved = g_cur_world;
    if (!entity_cb_begin(mod_id, name, "on_tick", e)) return;
    g_cur_world = e->world;
    protected_call(1, 0, g_cur_mod);
    g_cur_world = saved;
    mod_leave();
    mods_unlock();
}

/* processInteract: on_interact(entity, player, hand) returning true takes the click (the base's own interaction -
 * a cow's milking, a saddle - does not happen) */
int modlua_entity_interact(const char *mod_id, const char *name, struct Entity *e, struct Entity *player, int hand) {
    World *saved = g_cur_world;
    int handled = 0;
    if (!entity_cb_begin(mod_id, name, "on_interact", e)) return 0;
    g_cur_world = e->world;
    push_entity(L, player);
    lua_pushstring(L, hand ? "off_hand" : "main_hand");
    if (protected_call(3, 1, g_cur_mod)) {
        handled = lua_toboolean(L, -1);
        lua_pop(L, 1);
    }
    g_cur_world = saved;
    mod_leave();
    mods_unlock();
    return handled;
}

/* attackEntityFrom: on_hurt(entity, {damage_type, source, immediate}, amount) returns false (no damage, the hit
 * is refused), a number (super.attackEntityFrom with that amount) or nothing (super's, unchanged) */
int modlua_entity_hurt(const char *mod_id, const char *name, struct Entity *e, const struct DamageSource *s,
                       float amount, int *result) {
    World *saved = g_cur_world;
    int decided = 0, refused = 0;
    double n = amount;
    if (!entity_cb_begin(mod_id, name, "on_hurt", e)) return 0;
    g_cur_world = e->world;
    lua_createtable(L, 0, 3);
    lua_pushstring(L, s && s->name ? s->name : "generic"); lua_setfield(L, -2, "damage_type");
    if (s && s->source) { push_entity(L, s->source); lua_setfield(L, -2, "source"); }
    if (s && s->immediate) { push_entity(L, s->immediate); lua_setfield(L, -2, "immediate"); }
    lua_pushnumber(L, amount);
    if (protected_call(3, 1, g_cur_mod)) {
        if (lua_isboolean(L, -1) && !lua_toboolean(L, -1)) refused = 1;
        else if (lua_isnumber(L, -1)) { n = lua_tonumber(L, -1); decided = 1; }
        lua_pop(L, 1);
    }
    g_cur_world = saved;
    mod_leave();
    mods_unlock();
    if (refused) { *result = 0; return 1; }
    if (!decided) return 0;
    /* super.attackEntityFrom: entity_attack_from knows this entity's override is running and goes to vanilla's */
    *result = entity_attack_from(e, s, (float)n);
    return 1;
}

/* [luaevents] updateFallState(y, onGround, state, pos): on_fall(entity, {dy, on_ground, fall_distance}) returns the
 * fall distance as it is to be after this move (a number), or nothing for the base's own; the engine asks it where it
 * asks a Forge class's (a boat's: mobs_misc.c) */
int modlua_entity_fall(const char *mod_id, const char *name, struct Entity *e, double dy, int on_ground, float *fall) {
    World *saved = g_cur_world;
    int decided = 0;
    if (!entity_cb_begin(mod_id, name, "on_fall", e)) return 0;
    g_cur_world = e->world;
    lua_createtable(L, 0, 3);
    lua_pushnumber(L, dy); lua_setfield(L, -2, "dy");
    lua_pushboolean(L, on_ground); lua_setfield(L, -2, "on_ground");
    lua_pushnumber(L, e->fallDistance); lua_setfield(L, -2, "fall_distance");
    if (protected_call(2, 1, g_cur_mod)) {
        if (lua_type(L, -1) == LUA_TNUMBER) {
            double v = lua_tonumber(L, -1);
            if (v == v) { *fall = (float)v; decided = 1; }
        }
        lua_pop(L, 1);
    }
    g_cur_world = saved;
    mod_leave();
    mods_unlock();
    return decided;
}

/* [luaevents] Entity.addTrackingPlayer / removeTrackingPlayer: on_tracking(entity, player, started) on the server */
void modlua_entity_tracking(const char *mod_id, const char *name, struct Entity *e, struct Entity *player, int added) {
    World *saved = g_cur_world;
    if (!entity_cb_begin(mod_id, name, "on_tracking", e)) return;
    g_cur_world = e->world;
    push_entity(L, player);
    lua_pushboolean(L, added);
    protected_call(3, 0, g_cur_mod);
    g_cur_world = saved;
    mod_leave();
    mods_unlock();
}

#endif /* SC_HAVE_LUA */
