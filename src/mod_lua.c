/* mod_lua.c - the LuaJIT runtime behind mods.h: one state, a sandbox, an error boundary and the sc.* API.
 *
 * ONE STATE, ONE THREAD. Every mod shares a single lua_State, on the game thread, and gets its own global table;
 * a mod cannot see or overwrite another mod's globals, but they do share the engine. There is no coroutine, no
 * lua_State per mod and no lock, because there is no second thread that may touch this - mods.c refuses an event
 * fired from anywhere else (see mods.h, THREADING).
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
int  modlua_item_use(const char *mod_id, const char *item_name, const char *which,
                     struct Entity *player, struct World *w, int x, int y, int z) {
    (void)mod_id; (void)item_name; (void)which; (void)player; (void)w; (void)x; (void)y; (void)z;
    return 0;
}

#else

#include "block.h"
#include "entity.h"
#include "game.h"
#include "item.h"
#include "player.h"
#include "world.h"
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static lua_State *L;
static char g_cur_mod[64];          /* the mod whose code is running, for sc.log and for registration */
static int g_loading;               /* registration is only legal while a mod's entry point runs */
static World *g_cur_world;          /* the world the event being dispatched belongs to, or NULL */
static char g_err[512];

/* registry keys, as light userdata addresses so nothing a mod writes can collide with them */
static const char K_TRACEBACK = 0;  /* debug.traceback */
static const char K_HANDLERS = 0;   /* array of {fn = function, mod = "id"} */
static const char K_BROKEN = 0;     /* set of mod ids whose handlers raised and are no longer called */
static const char K_LIFECYCLE = 0;  /* phase -> array of {fn, mod} */
static const char K_ITEMS = 0;      /* "mod:name" -> {on_use = fn, on_use_block = fn} */
static const char K_GUIS = 0;       /* "mod:name" -> {on_click = fn} */

static void reg_get(const char *key) { lua_pushlightuserdata(L, (void *)key); lua_rawget(L, LUA_REGISTRYINDEX); }
static void reg_set(const char *key) { lua_pushlightuserdata(L, (void *)key); lua_insert(L, -2); lua_rawset(L, LUA_REGISTRYINDEX); }

static const char *const EVENT_NAMES[MOD_EV_COUNT] = {
    "tick", "block_break", "block_place", "player_join", "chat"
};
static const char *const PRIORITY_NAMES[MOD_PRIO_COUNT] = {
    "highest", "high", "normal", "low", "lowest"
};

/* ---------------------------------------------------------------- the error boundary */

/* One call, one boundary. Returns 1 on success; on failure the message (already "file:line: text") is in g_err
 * and the mod is marked broken so its handlers stop being called instead of erroring once a tick forever. */
static int protected_call(int nargs, int nres, const char *mod) {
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

static int mod_is_broken(const char *mod) {
    int broken;
    reg_get(&K_BROKEN);
    lua_pushstring(L, mod);
    lua_rawget(L, -2);
    broken = !lua_isnil(L, -1);
    lua_pop(L, 2);
    return broken;
}

/* ---------------------------------------------------------------- the sc.* API */

static const char *cur_mod(lua_State *ls) {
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

static int l_chat(lua_State *ls) {
    const char *s = luaL_checkstring(ls, 1);
    game_chat(&g_game, "%s", s);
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
static const char *tstr(lua_State *ls, int t, const char *k, const char *def) {
    const char *v;
    lua_getfield(ls, t, k);
    if (lua_isnil(ls, -1)) v = def;
    else if (lua_isstring(ls, -1)) v = lua_tostring(ls, -1);
    else { luaL_error(ls, "field \"%s\" must be a string", k); return def; }
    lua_pop(ls, 1);
    return v;
}
static double tnum(lua_State *ls, int t, const char *k, double def) {
    double v;
    lua_getfield(ls, t, k);
    if (lua_isnil(ls, -1)) v = def;
    else if (lua_isnumber(ls, -1)) v = lua_tonumber(ls, -1);
    else { luaL_error(ls, "field \"%s\" must be a number", k); return def; }
    lua_pop(ls, 1);
    return v;
}
static int tbool(lua_State *ls, int t, const char *k, int def) {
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
    if (!mods_queue_block(&d, &err)) return luaL_error(ls, "%s", err);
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

static World *need_world(lua_State *ls);   /* defined with the rest of sc.world, below */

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
    static const char *const GENS[] = { "overworld", "flat", "nether", "end", NULL };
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
    if (gen < 0) return luaL_error(ls, "unknown generator \"%s\" (overworld, flat, nether or end)", s);
    d.generator = gen;
    d.has_sky = tbool(ls, 1, "has_sky", gen != MOD_GEN_NETHER);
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
static void push_block_name(lua_State *ls, const Block *b) {
    if (!b || !b->name) { lua_pushliteral(ls, ""); return; }
    if (strchr(b->name, ':')) lua_pushstring(ls, b->name);
    else lua_pushfstring(ls, "minecraft:%s", b->name);
}
static void push_item_name(lua_State *ls, const Item *it) {
    if (!it || !it->name) { lua_pushliteral(ls, ""); return; }
    if (strchr(it->name, ':')) lua_pushstring(ls, it->name);
    else lua_pushfstring(ls, "minecraft:%s", it->name);
}

static World *need_world(lua_State *ls) {
    if (!g_cur_world) luaL_error(ls, "sc.world is only available inside an event handler");
    return g_cur_world;
}

static int l_world_get_block(lua_State *ls) {
    World *w = need_world(ls);
    int x = (int)luaL_checknumber(ls, 1), y = (int)luaL_checknumber(ls, 2), z = (int)luaL_checknumber(ls, 3);
    push_block_name(ls, bs_block(world_get_state(w, x, y, z)));
    return 1;
}

static int l_world_set_block(lua_State *ls) {
    World *w = need_world(ls);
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
    return 1;
}

void modlua_close(void) {
    if (!L) return;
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
        lua_pushstring(L, ev->i0 ? "end" : "start");
        lua_setfield(L, -2, "phase");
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
        lua_pushstring(L, ev->s1 ? ev->s1 : "");
        lua_setfield(L, -2, "message");
        break;
    default: break;
    }
}

static void read_back(ModEvent *ev, int t) {
    lua_getfield(L, t, "cancelled");
    if (ev->cancellable && lua_toboolean(L, -1)) ev->cancelled = 1;
    lua_pop(L, 1);
    if (ev->type == MOD_EV_CHAT) {
        lua_getfield(L, t, "message");
        if (lua_isstring(L, -1)) {
            const char *s = lua_tostring(L, -1);
            if (!ev->s1 || strcmp(s, ev->s1)) {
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

    g_cur_world = ev->w;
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
void modlua_gui_click(const char *mod_id, const char *gui_name) {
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

int modlua_item_use(const char *mod_id, const char *item_name, const char *which,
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
