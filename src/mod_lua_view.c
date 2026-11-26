/* mod_lua_view.c - sc.view and sc.lod: how far the client sees, for mods (render_lod.h has the engine's side).
 *
 *   sc.view   the render distance's maximum (vanilla's 32, which a mod may raise to OPT_VIEW_MAX_LIMIT), the render
 *             distance itself, the integrated server's simulation distance (past which the view's chunks are sent and
 *             let go rather than held and ticked) and the far ring's figures
 *   sc.lod    the level-of-detail horizon past the loaded chunks: on and off, its distance and detail, its sources,
 *             a sampler of the mod's own for land nothing has generated, and its figures
 *
 * Every setter may run on either side's thread (a mod's init, a command, a tick): it writes settings the client's frame
 * takes in (g_view_pending, lod_configure), never the renderer's state itself. Nothing here does anything while no mod
 * calls it: the maximum stays 32, the simulation distance 32 and the horizon off, which is the client as it was. */
#include "mods.h"
#include "util.h"

#ifdef SC_HAVE_LUA

#include "options.h"
#include "render.h"
#include "render_lod.h"
#include <lauxlib.h>
#include <lua.h>
#include "mod_lua_internal.h"
#include <stdlib.h>
#include <string.h>

static const char K_SAMPLER = 0;        /* the sampler function, in the registry */
static char g_sampler_mod[64];          /* the mod it belongs to: its errors are that mod's */

/* ------------------------------------------------------------------ sc.view */
static int l_view_max_distance(lua_State *ls) { lua_pushinteger(ls, g_view_max); return 1; }

/* sc.view.set_max_distance(n) -> the maximum now (n held to 32..128). The render distance follows: lowered into a
 * smaller maximum, raised to what options.txt asked for when the larger one first lets it in. */
static int l_view_set_max_distance(lua_State *ls) {
    int n = (int)luaL_checkinteger(ls, 1);
    if (options_set_view_max(&g_options, n))
        log_info("mods: %s set the render distance's maximum to %d (the distance is %d)", cur_mod(ls), g_view_max,
                 g_options.render_distance);
    else
        log_info("mods: %s set the render distance's maximum to %d", cur_mod(ls), g_view_max);
    lua_pushinteger(ls, g_view_max);
    return 1;
}

static int l_view_distance(lua_State *ls) { lua_pushinteger(ls, g_options.render_distance); return 1; }

/* sc.view.set_distance(n) -> the distance now (2..the maximum). The client's; options.txt keeps what the player last
 * chose on the slider, this is not saved. */
static int l_view_set_distance(lua_State *ls) {
    int n = (int)luaL_checkinteger(ls, 1);
    options_set_view_distance(&g_options, n);
    lua_pushinteger(ls, g_options.render_distance);
    return 1;
}

static int l_view_simulation_distance(lua_State *ls) { lua_pushinteger(ls, g_view_sim); return 1; }

/* sc.view.set_simulation_distance(n) -> the distance now (3..32) */
static int l_view_set_simulation_distance(lua_State *ls) {
    int n = (int)luaL_checkinteger(ls, 1);
    g_view_sim = n < 3 ? 3 : n > OPT_VIEW_VANILLA_MAX ? OPT_VIEW_VANILLA_MAX : n;
    lua_pushinteger(ls, g_view_sim);
    return 1;
}

/* sc.view.set_far_detail("full" | "reduced") -> the detail now. Reduced: past 32 chunks leaves are drawn as fast
 * graphics draws them and plants not at all, which is most of a forest's geometry at a distance where a block is a
 * pixel or less. */
static int l_view_set_far_detail(lua_State *ls) {
    const char *s = luaL_checkstring(ls, 1);
    if (strcmp(s, "full") && strcmp(s, "reduced")) return luaL_error(ls, "sc.view.set_far_detail: \"full\" or \"reduced\", not \"%s\"", s);
    chunks_set_far_detail(!strcmp(s, "reduced"));
    lua_pushstring(ls, chunks_far_detail() ? "reduced" : "full");
    return 1;
}

static int l_view_far_detail(lua_State *ls) { lua_pushstring(ls, chunks_far_detail() ? "reduced" : "full"); return 1; }

static void set_int(lua_State *ls, const char *k, long long v) { lua_pushinteger(ls, (lua_Integer)v); lua_setfield(ls, -2, k); }
static void set_num(lua_State *ls, const char *k, double v) { lua_pushnumber(ls, v); lua_setfield(ls, -2, k); }

/* sc.view.stats() -> the far ring's figures (render.h, ChunksFarStats) and the distances */
static int l_view_stats(lua_State *ls) {
    ChunksFarStats fs;
    chunks_far_stats(&fs);
    lua_newtable(ls);
    set_int(ls, "distance", g_options.render_distance);
    set_int(ls, "max", g_view_max);
    set_int(ls, "simulation", g_view_sim);
    set_int(ls, "near", fs.near_radius);
    set_int(ls, "far_columns", fs.far_columns);
    set_int(ls, "far_sections", fs.far_sections);
    set_int(ls, "far_drawn", fs.far_drawn);
    set_num(ls, "far_walk_ms", fs.walk_ms);
    set_int(ls, "far_walks", fs.walks);
    set_int(ls, "far_walk_sections", fs.walk_entries);
    set_int(ls, "far_freed", fs.freed);
    lua_pushstring(ls, chunks_far_detail() ? "reduced" : "full"); lua_setfield(ls, -2, "far_detail");
    return 1;
}

/* ------------------------------------------------------------------ sc.lod */
/* the fields of the table at idx over s */
static void lod_opts(lua_State *ls, int idx, LodSettings *s) {
    if (!lua_istable(ls, idx)) return;
    s->distance = (int)tnum(ls, idx, "distance", s->distance);
    s->detail = (int)tnum(ls, idx, "detail", s->detail);
    s->generator = tbool(ls, idx, "generator", s->generator);
    s->saves = tbool(ls, idx, "saves", s->saves);
}

static void push_settings(lua_State *ls, const LodSettings *s) {
    lua_newtable(ls);
    lua_pushboolean(ls, s->enabled); lua_setfield(ls, -2, "enabled");
    set_int(ls, "distance", s->distance);
    set_int(ls, "detail", s->detail);
    lua_pushboolean(ls, s->generator); lua_setfield(ls, -2, "generator");
    lua_pushboolean(ls, s->saves); lua_setfield(ls, -2, "saves");
}

/* sc.lod.enable([opts]) -> the settings now */
static int l_lod_enable(lua_State *ls) {
    LodSettings s;
    lod_get_settings(&s);
    lod_opts(ls, 1, &s);
    s.enabled = 1;
    lod_configure(&s);
    lod_get_settings(&s);
    log_info("mods: %s turned the horizon on: %d blocks, detail %d%s%s", cur_mod(ls), s.distance, s.detail,
             s.generator ? ", from the generator" : "", s.saves ? ", from the saves" : "");
    push_settings(ls, &s);
    return 1;
}

static int l_lod_disable(lua_State *ls) {
    LodSettings s;
    lod_get_settings(&s);
    s.enabled = 0;
    lod_configure(&s);
    return 0;
}

/* sc.lod.set(opts) -> the settings now (on or off as they were) */
static int l_lod_set(lua_State *ls) {
    luaL_checktype(ls, 1, LUA_TTABLE);
    LodSettings s;
    lod_get_settings(&s);
    lod_opts(ls, 1, &s);
    if (lua_getfield(ls, 1, "enabled"), !lua_isnil(ls, -1)) s.enabled = lua_toboolean(ls, -1);
    lua_pop(ls, 1);
    lod_configure(&s);
    lod_get_settings(&s);
    push_settings(ls, &s);
    return 1;
}

static int l_lod_settings(lua_State *ls) {
    LodSettings s;
    lod_get_settings(&s);
    push_settings(ls, &s);
    return 1;
}

/* the hook render_lod.c asks (render_lod.h): the mods' lock is held, this is the client's thread */
static int sampler_hook(int x, int z, int cell, int *height, uint32_t *rgb) {
    if (!L) return 0;
    reg_get(&K_SAMPLER);
    if (!lua_isfunction(L, -1)) { lua_pop(L, 1); return 0; }
    lua_pushinteger(L, x);
    lua_pushinteger(L, z);
    lua_pushinteger(L, cell);
    if (!modlua_call_as(g_sampler_mod, 3, 2)) {   /* an error disables the mod; its sampler with it */
        if (mod_is_broken(g_sampler_mod)) g_lod_sampler_hook = NULL;
        return 0;
    }
    int ok = lua_isnumber(L, -2);
    if (ok) {
        int h = (int)lua_tonumber(L, -2);
        *height = h < 0 ? 0 : h > 256 ? 256 : h;
        *rgb = lua_isnumber(L, -1) ? (uint32_t)lua_tonumber(L, -1) & 0xFFFFFFu : 0x7F7F7Fu;
    }
    lua_pop(L, 2);
    return ok;
}

/* sc.lod.sampler(fn | nil): fn(x, z, cell) -> height [, 0xRRGGBB], or nil for "ask the generator". One sampler for
 * the game: a second mod's replaces the first's (and says so). */
static int l_lod_sampler(lua_State *ls) {
    if (lua_isnoneornil(ls, 1)) {
        lua_pushnil(ls);
        reg_set(&K_SAMPLER);
        g_lod_sampler_hook = NULL;
        g_sampler_mod[0] = 0;
        return 0;
    }
    luaL_checktype(ls, 1, LUA_TFUNCTION);
    const char *mod = cur_mod(ls);
    if (g_sampler_mod[0] && strcmp(g_sampler_mod, mod))
        log_warn("mods: %s's horizon sampler replaces %s's", mod, g_sampler_mod);
    snprintf(g_sampler_mod, sizeof g_sampler_mod, "%s", mod);
    lua_pushvalue(ls, 1);
    reg_set(&K_SAMPLER);
    g_lod_sampler_hook = sampler_hook;
    return 0;
}

static int l_lod_stats(lua_State *ls) {
    LodStats st;
    lod_stats(&st);
    lua_newtable(ls);
    set_int(ls, "tiles", st.tiles);
    set_int(ls, "meshed", st.tiles_meshed);
    set_int(ls, "pending", st.tiles_pending);
    set_int(ls, "cells_drawn", st.cells_drawn);
    set_int(ls, "gpu_bytes", st.gpu_bytes);
    set_int(ls, "cpu_bytes", st.cpu_bytes);
    set_int(ls, "from_client", st.samples_client);
    set_int(ls, "from_saves", st.samples_region);
    set_int(ls, "from_generator", st.samples_generator);
    set_int(ls, "from_sampler", st.samples_lua);
    set_num(ls, "mesh_ms", st.mesh_ms);
    return 1;
}

static void sub_table(const char *name) {
    lua_getfield(L, -1, name);
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_setfield(L, -3, name);
    }
}

void modlua_view_open(void) {
    static const luaL_Reg VIEW_F[] = {
        {"max_distance", l_view_max_distance}, {"set_max_distance", l_view_set_max_distance},
        {"distance", l_view_distance}, {"set_distance", l_view_set_distance},
        {"simulation_distance", l_view_simulation_distance}, {"set_simulation_distance", l_view_set_simulation_distance},
        {"set_far_detail", l_view_set_far_detail}, {"far_detail", l_view_far_detail},
        {"stats", l_view_stats}, {NULL, NULL}};
    static const luaL_Reg LOD_F[] = {
        {"enable", l_lod_enable}, {"disable", l_lod_disable}, {"set", l_lod_set}, {"settings", l_lod_settings},
        {"sampler", l_lod_sampler}, {"stats", l_lod_stats}, {NULL, NULL}};
    lua_getglobal(L, "sc");
    sub_table("view"); set_fns(L, VIEW_F);
    lua_pushinteger(L, OPT_VIEW_VANILLA_MAX); lua_setfield(L, -2, "VANILLA_MAX");
    lua_pushinteger(L, OPT_VIEW_MAX_LIMIT); lua_setfield(L, -2, "LIMIT");
    lua_pop(L, 1);
    sub_table("lod"); set_fns(L, LOD_F);
    lua_pushinteger(L, LOD_MIN_DISTANCE); lua_setfield(L, -2, "MIN_DISTANCE");
    lua_pushinteger(L, LOD_MAX_DISTANCE); lua_setfield(L, -2, "MAX_DISTANCE");
    lua_pop(L, 1);
    lua_pop(L, 1);
}

/* the mods are going (modlua_close): what they set goes back to vanilla's */
void modlua_view_close(void) {
    g_lod_sampler_hook = NULL;
    g_sampler_mod[0] = 0;
    LodSettings s;
    lod_defaults(&s);
    lod_configure(&s);
    g_view_sim = OPT_VIEW_VANILLA_MAX;
    options_set_view_max(&g_options, OPT_VIEW_VANILLA_MAX);
}

#else

typedef int mod_lua_view_no_lua;   /* no LuaJIT: no sc.view, and the defaults stand */

#endif /* SC_HAVE_LUA */
