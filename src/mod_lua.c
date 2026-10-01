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
 * THE ERROR BOUNDARY. Every call into Lua goes through lua_pcall with a traceback handler. An error while
 * loading disables that mod; an error inside a handler disables that mod's handlers and says which mod, which
 * file and which line, once. The game keeps running either way. That is the whole point of the boundary: a bad
 * mod is a message in the log and a mod that stopped working, not a crash.
 */
#include "mods.h"
#include "util.h"

#ifndef SC_HAVE_LUA

/* Built without LuaJIT. mods.c asks modlua_available() before anything else and reports the mods it had to skip,
 * so this is a supported configuration and not an error - see the Makefile's REQUIRE fragment. */
int  modlua_available(void) { return 0; }
int  modlua_open(void) { return 0; }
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
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
#include "mod_lua_internal.h"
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
static const char K_GUIS = 0;       /* "mod:name" -> {on_click = fn} */

void reg_get(const char *key) { lua_pushlightuserdata(L, (void *)key); lua_rawget(L, LUA_REGISTRYINDEX); }
void reg_set(const char *key) { lua_pushlightuserdata(L, (void *)key); lua_insert(L, -2); lua_rawset(L, LUA_REGISTRYINDEX); }

static const char *const EVENT_NAMES[MOD_EV_COUNT] = {
    "tick", "block_break", "block_place", "player_join", "chat",
    "player_leave", "player_respawn", "dimension_change", "entity_death", "entity_hurt", "entity_spawn",
    "item_use", "block_interact", "attack_entity", "item_pickup", "item_crafted", "item_smelted", "explosion",
    "command", "server_start", "server_stop", "key_input", "world_load", "world_save", "world_unload", "chunk_watch",
    "entity_attacked", "server_tick", "world_tick"
};
static const char *const PRIORITY_NAMES[MOD_PRIO_COUNT] = {
    "highest", "high", "normal", "low", "lowest"
};

/* ---------------------------------------------------------------- the error boundary */

/* One call, one boundary. Returns 1 on success; on failure the message (already "file:line: text") is in g_err
 * and the mod is marked broken so its handlers stop being called instead of erroring once a tick forever. */
int protected_call(int nargs, int nres, const char *mod) {
    int base = lua_gettop(L) - nargs;      /* the function's own slot */
    int rc;
    reg_get(&K_TRACEBACK);
    lua_insert(L, base);
    rc = lua_pcall(L, nargs, nres, base);
    lua_remove(L, base);
    if (rc == 0) return 1;
    snprintf(g_err, sizeof g_err, "%s", lua_tostring(L, -1) ? lua_tostring(L, -1) : "unknown error");
    lua_pop(L, 1);
    if (mod && *mod) {
        reg_get(&K_BROKEN);
        lua_pushstring(L, mod);
        lua_rawget(L, -2);
        if (lua_isnil(L, -1)) {
            lua_pop(L, 1);
            lua_pushstring(L, mod);
            lua_pushboolean(L, 1);
            lua_rawset(L, -3);
            log_warn("mods: %s raised an error and was disabled: %s", mod, g_err);
        } else lua_pop(L, 1);
        lua_pop(L, 1);
    }
    return 0;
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
    if (!__atomic_load_n(&g_client_op_count, __ATOMIC_RELAXED) || on_server_thread()) return;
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

static int l_item_register(lua_State *ls) {
    ModItemDef d;
    const char *err = NULL;
    int has_use, has_use_block;
    if (!g_loading) return luaL_error(ls, "items can only be registered while the mod loads");
    luaL_checktype(ls, 1, LUA_TTABLE);
    memset(&d, 0, sizeof d);
    d.block_id = -1;
    snprintf(d.mod, sizeof d.mod, "%s", cur_mod(ls));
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
    if (!mods_queue_item(&d, &err)) return luaL_error(ls, "%s", err);
    if (d.has_use) {
        char key[160];
        snprintf(key, sizeof key, "%s:%s", d.mod, d.name);
        reg_get(&K_ITEMS);
        lua_createtable(ls, 0, 2);
        lua_getfield(ls, 1, "on_use");
        lua_setfield(ls, -2, "on_use");
        lua_getfield(ls, 1, "on_use_block");
        lua_setfield(ls, -2, "on_use_block");
        lua_pushstring(ls, cur_mod(ls));
        lua_setfield(ls, -2, "mod");
        lua_setfield(ls, -2, key);
        lua_pop(ls, 1);
    }
    lua_pushfstring(ls, "%s:%s", d.mod, d.name);
    return 1;
}

/* need_world: defined with the rest of sc.world, below */

static int l_entity_register(lua_State *ls) {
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
    if (!mods_queue_entity(&d, &err)) return luaL_error(ls, "%s", err);
    lua_pushfstring(ls, "%s:%s", d.mod, d.name);
    return 1;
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
        d.biome = (int)tnum(ls, 1, "biome", 1);
    }
    d.has_sky = tbool(ls, 1, "has_sky", gen != MOD_GEN_NETHER);
    d.surface = tbool(ls, 1, "surface", gen == MOD_GEN_OVERWORLD || gen == MOD_GEN_FLAT || gen == MOD_GEN_CUSTOM);
    d.sky_color = (int)tnum(ls, 1, "sky_color", -1);
    d.fog_color = (int)tnum(ls, 1, "fog_color", -1);
    d.light_brightness = (float)tnum(ls, 1, "light_brightness", gen == MOD_GEN_NETHER ? 0.1 : 0.0);
    d.respawn_here = tbool(ls, 1, "respawn_here", 1);
    if (!mods_queue_dimension(&d, &err)) return luaL_error(ls, "%s", err);
    lua_pushinteger(ls, d.id);
    return 1;
}

static int l_gui_register(lua_State *ls) {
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

/* sc.gui.open("name"): EntityPlayer.openGui. Only the local player has a screen, so this is the host's - a mod
 * that wants to open a screen for a remote player needs the server-side container path, which is on ch. 19's
 * list. Refused outside a callback for the same reason sc.world is: that is when we are certainly on the game
 * thread with a world open. */
static int l_gui_open(lua_State *ls) {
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
    int dim = (int)luaL_checknumber(ls, 1);
    const char *err = NULL;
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

World *sv_world(int dim);                                    /* server_net.c */
int server_is_running(void);
int potion_id_by_name(const char *n);                        /* potion.c */
void entity_add_potion(Entity *e, int potion, int duration, int amplifier, int ambient, int particles);
int player_inv_add_stack(Player *p, ItemStack *st);          /* player.c */
void world_spawn_item(World *w, double x, double y, double z, ItemStack stack);
void world_new_explosion(World *w, Entity *exploder, double x, double y, double z, float size, int fire, int smoke);
void world_play_sound(World *w, Entity *except, double x, double y, double z, const char *sound, int category, float volume, float pitch);
int world_get_height(World *w, int x, int z);
int world_get_biome(World *w, int x, int z);
int world_get_light(World *w, int x, int y, int z, int check_neighbors);
Entity *world_spawn_mob_at(World *w, const char *name, double x, double y, double z);
void entity_set_location_and_angles(Entity *e, double x, double y, double z, float yaw, float pitch);
int entity_attack(Entity *e, int source, float amount);
void entity_heal(Entity *e, float amount);
const char *gen_biome_name(int id);
void sv_change_dimension(ServerPlayer *sp, int dim);
void sv_change_dimension_ex(ServerPlayer *sp, int dim, int place);
void sv_set_player_location(ServerPlayer *sp, double x, double y, double z, float yaw, float pitch, int flags);
void sv_send_chat_text(ServerPlayer *sp, const char *formatted, int type);
void sv_player_set_game_type(ServerPlayer *sp, int gt);
int commands_execute_console_in(Game *g, World *w, const char *line);
extern int (*g_mods_command_hook)(const char *name, const char *sender, Entity *who, World *w, int perm, int argc,
                                  char **argv, void (*reply)(void *ctx, const char *text), void *ctx);

static const char K_SCHED = 0;      /* array of {at = tick, fn, mod, dim, id} */
static const char K_COMMANDS = 0;   /* name -> {fn, mod, usage, permission} */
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
    lua_pushinteger(ls, e->world ? e->world->dimension : e->dimension); lua_setfield(ls, -2, "dimension");
    lua_pushnumber(ls, e->health); lua_setfield(ls, -2, "health");
    lua_pushboolean(ls, e->isDead); lua_setfield(ls, -2, "dead");
    if (e->kind == ENT_PLAYER) { lua_pushstring(ls, entity_player_name(e)); lua_setfield(ls, -2, "player"); }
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
        snprintf(g_cur_mod, sizeof g_cur_mod, "%s", mod ? mod : "");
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
        g_cur_mod[0] = 0;
    }
    lua_pop(L, 1);
}

/* ---------------------------------------------------------------- sc.commands */

/* sc.commands.register { name = "heal", usage = "/heal [player]", permission = 2, run = function(ctx) ... end }
 * - CommandBase, with ICommand.execute as run. ctx: sender, args, player (when a player ran it), x/y/z,
 * dimension, reply(text). run returns nothing or true for success, false for failure, or a string to say. */
static int l_command_register(lua_State *ls) {
    const char *name;
    luaL_checktype(ls, 1, LUA_TTABLE);
    name = tstr(ls, 1, "name", "");
    if (!name[0] || strchr(name, ' ') || strchr(name, '/')) return luaL_error(ls, "a command needs a name without spaces or slashes");
    lua_getfield(ls, 1, "run");
    if (!lua_isfunction(ls, -1)) return luaL_error(ls, "a command needs a run function");
    reg_get(&K_COMMANDS);
    lua_getfield(ls, -1, name);
    if (!lua_isnil(ls, -1)) return luaL_error(ls, "the command \"%s\" is already registered", name);
    lua_pop(ls, 1);
    /* the dispatcher runs vanilla's command of a name before a mod's: this one would never run */
    if (commands_owner(name) && !strcmp(commands_owner(name), "minecraft"))
        log_warn("mods: %s registers /%s, which is a vanilla command: vanilla's runs, and the mod's never does", cur_mod(ls), name);
    lua_createtable(ls, 0, 4);
    lua_pushvalue(ls, -3); lua_setfield(ls, -2, "fn");
    lua_pushstring(ls, cur_mod(ls)); lua_setfield(ls, -2, "mod");
    lua_pushstring(ls, tstr(ls, 1, "usage", "")); lua_setfield(ls, -2, "usage");
    lua_pushinteger(ls, (int)tnum(ls, 1, "permission", 0)); lua_setfield(ls, -2, "permission");
    lua_setfield(ls, -2, name);
    lua_pop(ls, 2);
    return 0;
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
static int modlua_command_locked(const char *name, const char *sender, Entity *who, World *w, int perm, int argc, char **argv,
                                 void (*reply)(void *ctx, const char *text), void *ctx);
/* the entries into Lua that are not events each take the bus lock (mods.h, mods_lock) */
static int modlua_command(const char *name, const char *sender, Entity *who, World *w, int perm, int argc, char **argv,
                          void (*reply)(void *ctx, const char *text), void *ctx) {
    int r;
    mods_lock();
    r = modlua_command_locked(name, sender, who, w, perm, argc, argv, reply, ctx);
    mods_unlock();
    return r;
}

static int modlua_command_locked(const char *name, const char *sender, Entity *who, World *w, int perm, int argc, char **argv,
                                 void (*reply)(void *ctx, const char *text), void *ctx) {
    ReplyTo to;
    int need, ok = 1;
    const char *mod;
    World *saved = g_cur_world;
    if (!L) return -1;
    reg_get(&K_COMMANDS);
    lua_getfield(L, -1, name);
    if (!lua_istable(L, -1)) { lua_pop(L, 2); return -1; }
    lua_getfield(L, -1, "permission");
    need = (int)lua_tonumber(L, -1);
    lua_pop(L, 1);
    if (perm < need) {
        /* CommandHandler.executeCommand: checkPermission false is commands.generic.permission, in red */
        char line[512];
        snprintf(line, sizeof line, "\xc2\xa7" "c%s", i18n_fmt("commands.generic.permission"));
        reply(ctx, line);
        lua_pop(L, 2);
        return 0;
    }
    lua_getfield(L, -1, "mod");
    mod = lua_tostring(L, -1);
    snprintf(g_cur_mod, sizeof g_cur_mod, "%s", mod ? mod : "");
    lua_pop(L, 1);
    if (mod_is_broken(g_cur_mod)) { lua_pop(L, 2); g_cur_mod[0] = 0; return 0; }
    g_cur_world = w;
    lua_getfield(L, -1, "fn");
    lua_createtable(L, 0, 8);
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
    g_cur_mod[0] = 0;
    return ok;
}

/* ---------------------------------------------------------------- sc.recipes, sc.oredict */

/* sc.recipes.shaped { result = "mod:item", count = 1, pattern = {"III", " S ", " S "}, key = {I = "ore:ingotCopper",
 * S = "minecraft:stick"} } - GameRegistry.addShapedRecipe / ShapedOreRecipe */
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
    return 0;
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

static int l_ent_damage(lua_State *ls) {
    Entity *e = arg_entity(ls, 1, 3);
    lua_pushboolean(ls, entity_attack(e, DMG_GENERIC, (float)luaL_checknumber(ls, 2)));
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
    int potion = potion_id_by_name(strchr(name, ':') ? name : lua_pushfstring(ls, "minecraft:%s", name));
    if (potion <= 0) return luaL_error(ls, "no such effect \"%s\"", name);
    if (!e->lv) return luaL_error(ls, "entity %d cannot take effects", e->id);
    entity_add_potion(e, potion, (int)(luaL_checknumber(ls, 3) * 20.0), (int)luaL_optnumber(ls, 4, 0), 0, 1);
    return 0;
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

static int l_world_seed(lua_State *ls) {
    World *w = arg_world(ls, 1);
    lua_pushnumber(ls, (lua_Number)w->info.seed);
    return 1;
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
    snprintf(g_cur_mod, sizeof g_cur_mod, "%s", mod);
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
    g_cur_mod[0] = 0;
}

static void net_from_client(const char *player, const uint8_t *data, size_t len) { net_deliver(player, 0, data, len); }
static void net_from_server(const uint8_t *data, size_t len) { net_deliver(NULL, 1, data, len); }

static void register_more_api(void) {
    static const luaL_Reg ENTITIES[] = {
        {"spawn", l_ent_spawn}, {"get", l_ent_get}, {"near", l_ent_near}, {"damage", l_ent_damage},
        {"heal", l_ent_heal}, {"kill", l_ent_kill}, {"teleport", l_ent_teleport}, {"set_motion", l_ent_motion},
        {"effect", l_ent_effect}, {NULL, NULL}
    };
    static const luaL_Reg PLAYERS[] = {
        {"list", l_players_list}, {"get", l_player_get}, {"give", l_player_give}, {"message", l_player_message},
        {"teleport", l_player_teleport}, {"set_game_mode", l_player_game_mode}, {"inventory", l_player_inventory},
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
    for (const luaL_Reg *r = ENTITIES; r->name; r++) { lua_pushcfunction(L, r->func); lua_setfield(L, -2, r->name); }
    lua_getfield(L, -2, "entities");                  /* keep sc.entities.register */
    lua_getfield(L, -1, "register");
    lua_setfield(L, -3, "register");
    lua_pop(L, 1);
    lua_setfield(L, -2, "entities");
    lua_newtable(L);
    for (const luaL_Reg *r = PLAYERS; r->name; r++) { lua_pushcfunction(L, r->func); lua_setfield(L, -2, r->name); }
    lua_setfield(L, -2, "players");
    lua_getfield(L, -1, "world");
    for (const luaL_Reg *r = WORLD; r->name; r++) { lua_pushcfunction(L, r->func); lua_setfield(L, -2, r->name); }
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
    lua_newtable(L); reg_set(&K_CONFIG);
    lua_newtable(L); reg_set(&K_NET);
    g_tick_count = 0;
    mods_listen(MOD_EV_TICK, MOD_PRIO_LOWEST, 1, sched_tick, NULL);
    mods_listen(MOD_EV_TICK, MOD_PRIO_HIGHEST, 1, client_ops_run, NULL);
    g_mods_command_hook = modlua_command;
    g_mods_command_owner_hook = modlua_command_owner;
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
             "and gives up the hardening for every other library in the client, so it is the last resort.");
    return NULL;
}

#else
#define lua_state_new_guarded() luaL_newstate()
#endif /* __OpenBSD__ */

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
    for (const luaL_Reg *r = SC_FUNCS; r->name; r++) { lua_pushcfunction(L, r->func); lua_setfield(L, -2, r->name); }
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
    lua_pushcfunction(L, l_entity_register);
    lua_setfield(L, -2, "register");
    lua_setfield(L, -2, "entities");
    lua_newtable(L);
    lua_pushcfunction(L, l_dimension_register);
    lua_setfield(L, -2, "register");
    lua_setfield(L, -2, "dimensions");
    lua_newtable(L);
    lua_pushcfunction(L, l_gui_register);
    lua_setfield(L, -2, "register");
    lua_pushcfunction(L, l_gui_open);
    lua_setfield(L, -2, "open");
    lua_setfield(L, -2, "gui");
    lua_newtable(L);
    lua_pushcfunction(L, l_player_change_dimension);
    lua_setfield(L, -2, "change_dimension");
    lua_setfield(L, -2, "player");
    lua_newtable(L);
    for (const luaL_Reg *r = SC_WORLD; r->name; r++) { lua_pushcfunction(L, r->func); lua_setfield(L, -2, r->name); }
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

    lua_newtable(L); reg_set(&K_HANDLERS);
    lua_newtable(L); reg_set(&K_BROKEN);
    lua_newtable(L); reg_set(&K_ITEMS);
    lua_newtable(L); reg_set(&K_GUIS);
    lua_createtable(L, 0, 3);
    for (int i = 0; i < 3; i++) {
        static const char *const P[3] = {"init", "ready", "shutdown"};
        lua_newtable(L);
        lua_setfield(L, -2, P[i]);
    }
    reg_set(&K_LIFECYCLE);
    register_more_api();
    modlua_ext_open();
    return 1;
}

void modlua_close(void) {
    if (!L) return;
    modlua_ext_close();
    g_mods_command_hook = NULL;
    g_mods_command_owner_hook = NULL;
    g_mods_net_server_hook = NULL;
    g_mods_net_client_hook = NULL;
    for (int i = 0; i < g_client_op_count; i++) free(g_client_ops[i].text);
    free(g_client_ops);
    g_client_ops = NULL;
    g_client_op_count = g_client_op_cap = 0;
    memset(g_block_name_ref, 0, sizeof g_block_name_ref);   /* the refs die with the state */
    memset(g_item_name_ref, 0, sizeof g_item_name_ref);
    lua_close(L);
    L = NULL;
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
    /* the mod's own globals: a fresh table whose __index is the shared sandbox, so a mod reads the API and the
     * standard library but writes only into its own environment and cannot reach another mod's */
    lua_newtable(L);
    lua_createtable(L, 0, 1);
    lua_getglobal(L, "_G");
    lua_setfield(L, -2, "__index");
    lua_setmetatable(L, -2);
    lua_pushstring(L, mod_id);
    lua_setfield(L, -2, "MODID");
    lua_setfenv(L, -2);

    snprintf(g_cur_mod, sizeof g_cur_mod, "%s", mod_id);
    g_loading = 1;
    rc = protected_call(0, 0, NULL);
    g_loading = 0;
    g_cur_mod[0] = 0;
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
        snprintf(g_cur_mod, sizeof g_cur_mod, "%s", mod ? mod : "");
        lua_pop(L, 1);
        if (mod_is_broken(g_cur_mod)) { lua_pop(L, 1); continue; }
        lua_getfield(L, -1, "fn");
        protected_call(0, 0, g_cur_mod);
        lua_pop(L, 1);
        g_cur_mod[0] = 0;
    }
    lua_pop(L, 2);
}

/* ---------------------------------------------------------------- dispatch */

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
    default: break;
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
    lua_getfield(L, t, "cancelled");
    if (ev->cancellable) ev->cancelled = lua_toboolean(L, -1) ? 1 : 0;
    lua_pop(L, 1);
    if (ev->type == MOD_EV_ENTITY_HURT) {
        /* LivingHurtEvent.setAmount */
        lua_getfield(L, t, "amount");
        if (lua_isnumber(L, -1)) ev->f0 = (float)lua_tonumber(L, -1);
        lua_pop(L, 1);
    }
    if (ev->type == MOD_EV_CHAT) {
        lua_getfield(L, t, "message");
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
    snprintf(g_cur_mod, sizeof g_cur_mod, "%s", mod ? mod : "");
    lua_pop(L, 1);
    if (mod_is_broken(g_cur_mod)) { lua_pop(L, 2); g_cur_mod[0] = 0; return; }

    g_cur_world = ev->w ? ev->w : ev->entity ? ev->entity->world : NULL;
    lua_getfield(L, -1, "fn");
    push_event(ev);
    lua_pushvalue(L, -1);           /* keep a copy to read back after the call */
    lua_insert(L, -3);              /* ... evcopy fn ev */
    if (protected_call(1, 0, g_cur_mod)) read_back(ev, -1);
    lua_pop(L, 3);                  /* evcopy, handler entry, handlers */
    g_cur_world = saved;
    g_cur_mod[0] = 0;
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
    snprintf(g_cur_mod, sizeof g_cur_mod, "%s", mod_id);
    if (protected_call(0, 0, g_cur_mod)) { /* nothing to read back */ }
    lua_pop(L, 2);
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
    snprintf(g_cur_mod, sizeof g_cur_mod, "%s", mod_id);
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
    if (protected_call(1, 1, g_cur_mod)) {
        handled = lua_toboolean(L, -1);
        lua_pop(L, 1);
    }
    lua_pop(L, 2);
    g_cur_world = saved;
    g_cur_mod[0] = 0;
    return handled;
}

#endif /* SC_HAVE_LUA */
