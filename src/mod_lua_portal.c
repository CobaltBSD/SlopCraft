/* mod_lua_portal.c - sc.portals and sc.regions: the seamless portals and gravity regions of portal.h for Lua mods,
 * and the portal_cross event (the manual, ch. 19 "Non-Euclidean space"; docs/examples/mods/noneuclid uses all of it).
 *
 *   local a, b = sc.portals.add {             -- the entrance: a rectangle, its centre and the side it is seen from
 *       x = 10.5, y = 65, z = 3, facing = "north",            -- or normal = {0, 0, -1}; up = {0, 1, 0} by default
 *       width = 1, height = 2,
 *       to = { x = 40.5, y = 65, z = 3, facing = "south" },   -- the exit: what is in front of it is behind the entrance
 *                                             -- (to.dimension = -1: in another dimension's world)
 *       pair = true,                          -- and the way back (b, in the exit's world), the two linked
 *       scale = 1, depth = 3, tint = {0.1, 0.1, 0.15}, tag = "door", mirror = false,
 *       visible = true, players = true, entities = true, dimension = 0,
 *   }
 *   sc.portals.get(id [, dim]) / list([dim [, tag]]) / set(id, fields [, dim]) / remove(id [, dim]) /
 *       clear([dim [, tag]]) / transform(id, x, y, z [, dim]) / direction(id, dx, dy, dz [, dim]) /
 *       trace(x0, y0, z0, x1, y1, z1 [, dim])
 *   sc.regions.add { min = {x, y, z}, max = {x, y, z}, gravity = -1, roll = 180, tag = "..." } and get / list / set /
 *       remove / clear / at(x, y, z [, dim])
 *   sc.on("portal_cross", function(e) ... e.entity, e.portal, e.portal_dimension, e.from_x .. end)
 *
 * A portal into another dimension is the same table with to.dimension: get and list answer it there, and link is
 * then the way back's id in that dimension - sc.portals.get(p.link, p.to.dimension). trace answers a third value,
 * the dimension the portal it found leads into. Removing one end of a pair leaves the other with no link, in
 * whichever world it is.
 *
 * A change goes to the world the server keeps (the client's copy follows over SC|portal within a tick) and is saved
 * with it; the event is the server's. Mods change portals from server-side code - commands, server events, an item's
 * use with e.remote false - as they change blocks. */
#include "mods.h"
#include "util.h"

#ifdef SC_HAVE_LUA
#include "entity.h"
#include "game.h"
#include "portal.h"
#include "server.h"
#include "server_internal.h"
#include "world.h"
#include <lauxlib.h>
#include <lua.h>
#include "mod_lua_internal.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ arguments */

/* the server's world of the dimension (the authoritative copy), else the client's when that is all there is */
static World *portal_world(lua_State *ls, int idx, int change) {
    /* (the event's own dimension, named: its world - a portal_cross handler asks for e.portal_dimension's) */
    World *w = lua_isnumber(ls, idx) && g_cur_world && g_cur_world->dimension == (int)lua_tonumber(ls, idx)
                   ? g_cur_world : arg_world(ls, idx);
    if (w && w->is_remote) {
        World *sw = server_is_running() ? sv_world(w->dimension) : NULL;
        if (sw) w = sw;
        else if (change) luaL_error(ls, "portals are the server's to change (this game is connected to another server)");
    }
    return w;
}

static int read_vec(lua_State *ls, int t, const char *k, double *v) {
    lua_getfield(ls, t, k);
    int ok = lua_istable(ls, -1);
    if (ok) {
        for (int i = 0; i < 3; i++) {
            lua_rawgeti(ls, -1, i + 1);
            if (!lua_isnumber(ls, -1)) ok = 0;
            else v[i] = lua_tonumber(ls, -1);
            lua_pop(ls, 1);
        }
        if (!ok) luaL_error(ls, "%s must be {x, y, z}", k);
    }
    lua_pop(ls, 1);
    return ok;
}

static int facing_vec(const char *f, double *n) {
    static const struct { const char *name; double v[3]; } F[] = {
        {"north", {0, 0, -1}}, {"south", {0, 0, 1}}, {"west", {-1, 0, 0}}, {"east", {1, 0, 0}},
        {"up", {0, 1, 0}}, {"down", {0, -1, 0}}};
    for (size_t i = 0; i < sizeof F / sizeof F[0]; i++)
        if (!strcmp(f, F[i].name)) { memcpy(n, F[i].v, sizeof F[i].v); return 1; }
    return 0;
}

/* a frame from {x, y, z, facing | normal, up}; *have is 0 when the table gives no position (set's partial update) */
static void read_frame(lua_State *ls, int t, PortalFrame *f, int keep) {
    double o[3], n[3], u[3];
    memcpy(o, f->o, sizeof o); memcpy(n, f->n, sizeof n); memcpy(u, f->u, sizeof u);
    if (!keep) { n[0] = 0; n[1] = 0; n[2] = -1; u[0] = 0; u[1] = 1; u[2] = 0; }
    const char *k[3] = {"x", "y", "z"};
    for (int i = 0; i < 3; i++) {
        lua_getfield(ls, t, k[i]);
        if (lua_isnumber(ls, -1)) o[i] = lua_tonumber(ls, -1);
        else if (!keep) luaL_error(ls, "a portal's %s is missing", k[i]);
        lua_pop(ls, 1);
    }
    lua_getfield(ls, t, "facing");
    if (lua_isstring(ls, -1)) {
        if (!facing_vec(lua_tostring(ls, -1), n)) luaL_error(ls, "facing must be north, south, east, west, up or down");
        if (fabs(n[1]) > 0.5 && !keep) { u[0] = 0; u[1] = 0; u[2] = -1; }   /* a floor or ceiling: north is up */
    }
    lua_pop(ls, 1);
    read_vec(ls, t, "normal", n);
    read_vec(ls, t, "up", u);
    portal_frame_make(f, o, n, u);
}

static int opt_bool(lua_State *ls, int t, const char *k, int def) {
    lua_getfield(ls, t, k);
    int v = lua_isnil(ls, -1) ? def : lua_toboolean(ls, -1);
    lua_pop(ls, 1);
    return v;
}

/* the fields of t into p (keep: a change to an existing one, where a field left out stays as it was) */
static void read_portal(lua_State *ls, int t, Portal *p, int keep) {
    if (!keep) {
        memset(p, 0, sizeof *p);
        p->flags = PORTAL_DEFAULT;
        p->depth = 3;
        p->hw = 0.5; p->hh = 1.0;
        p->scale = 1.0;
        p->tint[0] = 0.08f; p->tint[1] = 0.08f; p->tint[2] = 0.12f; p->tint[3] = 1.0f;
    }
    lua_getfield(ls, t, "x");
    int has_pos = !lua_isnil(ls, -1);
    lua_pop(ls, 1);
    lua_getfield(ls, t, "facing");
    int has_dir = !lua_isnil(ls, -1);
    lua_pop(ls, 1);
    lua_getfield(ls, t, "normal");
    has_dir |= !lua_isnil(ls, -1);
    lua_pop(ls, 1);
    if (!keep || has_pos || has_dir) read_frame(ls, t, &p->in, keep);
    lua_getfield(ls, t, "width");
    if (lua_isnumber(ls, -1)) p->hw = lua_tonumber(ls, -1) * 0.5;
    lua_pop(ls, 1);
    lua_getfield(ls, t, "height");
    if (lua_isnumber(ls, -1)) p->hh = lua_tonumber(ls, -1) * 0.5;
    lua_pop(ls, 1);
    if (!(p->hw > 0.0) || !(p->hh > 0.0) || p->hw > 64.0 || p->hh > 64.0) luaL_error(ls, "a portal is 0..128 blocks wide and high");
    lua_getfield(ls, t, "scale");
    if (lua_isnumber(ls, -1)) p->scale = lua_tonumber(ls, -1);
    lua_pop(ls, 1);
    if (!(p->scale >= 0.0625 && p->scale <= 16.0)) luaL_error(ls, "a portal's scale is 1/16..16");
    lua_getfield(ls, t, "depth");
    if (lua_isnumber(ls, -1)) p->depth = (int)lua_tonumber(ls, -1);
    lua_pop(ls, 1);
    if (p->depth < 1) p->depth = 1;
    if (p->depth > 6) p->depth = 6;
    lua_getfield(ls, t, "tint");
    if (lua_istable(ls, -1))
        for (int i = 0; i < 3; i++) {
            lua_rawgeti(ls, -1, i + 1);
            if (lua_isnumber(ls, -1)) p->tint[i] = (float)lua_tonumber(ls, -1);
            lua_pop(ls, 1);
        }
    lua_pop(ls, 1);
    lua_getfield(ls, t, "tag");
    if (lua_isstring(ls, -1)) snprintf(p->tag, sizeof p->tag, "%s", lua_tostring(ls, -1));
    lua_pop(ls, 1);
    int f = p->flags;
    f = opt_bool(ls, t, "visible", f & PORTAL_VISIBLE) ? f | PORTAL_VISIBLE : f & ~PORTAL_VISIBLE;
    f = opt_bool(ls, t, "players", f & PORTAL_CROSSABLE) ? f | PORTAL_CROSSABLE : f & ~PORTAL_CROSSABLE;
    f = opt_bool(ls, t, "entities", f & PORTAL_ENTITIES) ? f | PORTAL_ENTITIES : f & ~PORTAL_ENTITIES;
    f = opt_bool(ls, t, "mirror", f & PORTAL_MIRROR) ? f | PORTAL_MIRROR : f & ~PORTAL_MIRROR;
    p->flags = f;
    lua_getfield(ls, t, "to");
    if (lua_istable(ls, -1)) {
        /* the exit's world: another dimension's (portal_add takes the portal's own as no other) */
        lua_getfield(ls, -1, "dimension");
        if (lua_isnumber(ls, -1)) { p->cross = 1; p->out_dim = (int)lua_tonumber(ls, -1); }
        lua_pop(ls, 1);
        read_frame(ls, lua_gettop(ls), &p->out, keep && !(p->flags & PORTAL_MIRROR));
    } else if (!keep && !(p->flags & PORTAL_MIRROR)) {
        luaL_error(ls, "a portal needs to = {x, y, z, facing} (or mirror = true)");
    }
    lua_pop(ls, 1);
}

static void push_frame(lua_State *ls, const PortalFrame *f) {
    lua_createtable(ls, 0, 5);
    lua_pushnumber(ls, f->o[0]); lua_setfield(ls, -2, "x");
    lua_pushnumber(ls, f->o[1]); lua_setfield(ls, -2, "y");
    lua_pushnumber(ls, f->o[2]); lua_setfield(ls, -2, "z");
    const double *v[2] = {f->n, f->u};
    const char *k[2] = {"normal", "up"};
    for (int j = 0; j < 2; j++) {
        lua_createtable(ls, 3, 0);
        for (int i = 0; i < 3; i++) { lua_pushnumber(ls, fabs(v[j][i]) < 1e-12 ? 0.0 : v[j][i]); lua_rawseti(ls, -2, i + 1); }
        lua_setfield(ls, -2, k[j]);
    }
}

static void push_portal(lua_State *ls, const World *w, const Portal *p) {
    push_frame(ls, &p->in);
    lua_pushinteger(ls, p->id); lua_setfield(ls, -2, "id");
    lua_pushinteger(ls, w->dimension); lua_setfield(ls, -2, "dimension");
    if (p->link) { lua_pushinteger(ls, p->link); lua_setfield(ls, -2, "link"); }
    push_frame(ls, &p->out);
    lua_pushinteger(ls, p->cross ? p->out_dim : w->dimension); lua_setfield(ls, -2, "dimension");
    lua_setfield(ls, -2, "to");
    lua_pushnumber(ls, p->hw * 2.0); lua_setfield(ls, -2, "width");
    lua_pushnumber(ls, p->hh * 2.0); lua_setfield(ls, -2, "height");
    lua_pushnumber(ls, p->scale); lua_setfield(ls, -2, "scale");
    lua_pushinteger(ls, p->depth); lua_setfield(ls, -2, "depth");
    lua_createtable(ls, 3, 0);
    for (int i = 0; i < 3; i++) { lua_pushnumber(ls, p->tint[i]); lua_rawseti(ls, -2, i + 1); }
    lua_setfield(ls, -2, "tint");
    lua_pushstring(ls, p->tag); lua_setfield(ls, -2, "tag");
    lua_pushboolean(ls, (p->flags & PORTAL_VISIBLE) != 0); lua_setfield(ls, -2, "visible");
    lua_pushboolean(ls, (p->flags & PORTAL_CROSSABLE) != 0); lua_setfield(ls, -2, "players");
    lua_pushboolean(ls, (p->flags & PORTAL_ENTITIES) != 0); lua_setfield(ls, -2, "entities");
    lua_pushboolean(ls, (p->flags & PORTAL_MIRROR) != 0); lua_setfield(ls, -2, "mirror");
}

static int dim_arg_index(lua_State *ls, int t) {   /* the "dimension" field of the table at t, pushed: its index */
    lua_getfield(ls, t, "dimension");
    return lua_gettop(ls);
}

/* ------------------------------------------------------------------ sc.portals */

static int l_portal_add(lua_State *ls) {
    luaL_checktype(ls, 1, LUA_TTABLE);
    World *w = portal_world(ls, dim_arg_index(ls, 1), 1);
    lua_pop(ls, 1);
    Portal p;
    read_portal(ls, 1, &p, 0);
    if (p.flags & PORTAL_MIRROR) p.out = p.in;
    int pair = opt_bool(ls, 1, "pair", 0) && !(p.flags & PORTAL_MIRROR);
    int id = portal_add(w, &p);
    if (!id) return luaL_error(ls, "too many portals in dimension %d", w->dimension);
    int id2 = 0;
    World *w2 = w;
    if (pair) {
        /* the way back is in the exit's world: the other dimension's, for a portal into one */
        const Portal *pp0 = portal_find(w, id);
        if (pp0 && pp0->cross) {
            int od = pp0->out_dim;
            w2 = server_is_running() && !w->is_remote ? sv_world_open(od) : NULL;
            if (!w2) {
                portal_remove(w, id);
                return luaL_error(ls, "dimension %d is not one this server has (a pair into it needs its world)", od);
            }
        }
        Portal q = p;
        q.id = 0;
        q.in = p.out;
        q.out = p.in;
        q.hw = p.hw * p.scale;
        q.hh = p.hh * p.scale;
        q.scale = 1.0 / p.scale;
        q.link = id;
        q.cross = w2 != w;
        q.out_dim = w->dimension;
        id2 = portal_add(w2, &q);
        if (!id2) {
            portal_remove(w, id);
            return luaL_error(ls, "too many portals in dimension %d", w2->dimension);
        }
        Portal *pp = portal_find(w, id);
        if (pp) pp->link = id2;
        if (w2 != w) portal_touch(w2);
    }
    portal_touch(w);
    lua_pushinteger(ls, id);
    if (pair) { lua_pushinteger(ls, id2); return 2; }
    return 1;
}

static int l_portal_get(lua_State *ls) {
    World *w = portal_world(ls, 2, 0);
    const Portal *p = portal_find(w, (int)luaL_checknumber(ls, 1));
    if (!p) { lua_pushnil(ls); return 1; }
    push_portal(ls, w, p);
    return 1;
}

static int l_portal_list(lua_State *ls) {
    World *w = portal_world(ls, 1, 0);
    const char *tag = luaL_optstring(ls, 2, NULL);
    PortalSet *s = w->portals;
    lua_newtable(ls);
    int k = 0;
    for (int i = 0; s && i < s->n; i++) {
        if (tag && strcmp(tag, s->p[i].tag)) continue;
        push_portal(ls, w, &s->p[i]);
        lua_rawseti(ls, -2, ++k);
    }
    return 1;
}

static int l_portal_set(lua_State *ls) {
    luaL_checktype(ls, 2, LUA_TTABLE);
    World *w = portal_world(ls, 3, 1);
    Portal *p = portal_find(w, (int)luaL_checknumber(ls, 1));
    if (!p) return luaL_error(ls, "no portal %d in dimension %d", (int)lua_tonumber(ls, 1), w->dimension);
    Portal q = *p;
    read_portal(ls, 2, &q, 1);
    if (q.flags & PORTAL_MIRROR) q.out = q.in;
    /* the exit moved to another world, or back into this one: a link stays with the world it was made for */
    if (q.out_dim == w->dimension || (q.flags & PORTAL_MIRROR)) q.cross = 0;
    if (!q.cross) q.out_dim = w->dimension;
    if (q.link && (q.cross != p->cross || q.out_dim != p->out_dim)) {
        World *ow = p->cross && server_is_running() ? sv_world(p->out_dim) : w;
        Portal *o = ow ? portal_find(ow, p->link) : NULL;
        if (o && o->link == p->id && (ow == w ? !o->cross : o->cross && o->out_dim == w->dimension)) {
            o->link = 0;
            if (ow != w) portal_touch(ow);
        }
        q.link = 0;
    }
    *p = q;
    portal_touch(w);
    return 0;
}

static int l_portal_remove(lua_State *ls) {
    World *w = portal_world(ls, 2, 1);
    int ok = portal_remove(w, (int)luaL_checknumber(ls, 1));
    if (ok) portal_touch(w);
    lua_pushboolean(ls, ok);
    return 1;
}

static int l_portal_clear(lua_State *ls) {
    World *w = portal_world(ls, 1, 1);
    const char *tag = luaL_optstring(ls, 2, NULL);
    PortalSet *s = w->portals;
    int n = 0;
    for (int i = s ? s->n - 1 : -1; i >= 0; i--)
        if (!tag || !strcmp(tag, s->p[i].tag)) { portal_remove(w, s->p[i].id); n++; }
    for (int i = s ? s->ng - 1 : -1; i >= 0; i--)
        if (!tag || !strcmp(tag, s->g[i].tag)) { portal_region_remove(w, s->g[i].id); n++; }
    if (n) portal_touch(w);
    lua_pushinteger(ls, n);
    return 1;
}

/* where a point (transform) or a direction (direction) goes through the portal */
static int portal_map(lua_State *ls, int dir) {
    World *w = portal_world(ls, 5, 0);
    const Portal *p = portal_find(w, (int)luaL_checknumber(ls, 1));
    if (!p) return luaL_error(ls, "no portal %d in dimension %d", (int)lua_tonumber(ls, 1), w->dimension);
    double v[3] = {luaL_checknumber(ls, 2), luaL_checknumber(ls, 3), luaL_checknumber(ls, 4)}, o[3];
    if (dir) portal_dir(p, v, o); else portal_point(p, v, o);
    for (int i = 0; i < 3; i++) lua_pushnumber(ls, o[i]);
    return 3;
}
static int l_portal_transform(lua_State *ls) { return portal_map(ls, 0); }
static int l_portal_direction(lua_State *ls) { return portal_map(ls, 1); }

/* the first entrance the segment passes through front to back: its id and the fraction of the way, or nil */
static int l_portal_trace(lua_State *ls) {
    World *w = portal_world(ls, 7, 0);
    double a[3] = {luaL_checknumber(ls, 1), luaL_checknumber(ls, 2), luaL_checknumber(ls, 3)};
    double b[3] = {luaL_checknumber(ls, 4), luaL_checknumber(ls, 5), luaL_checknumber(ls, 6)};
    PortalSet *s = w->portals;
    int best = 0;
    double bt = 2.0;
    for (int i = 0; s && i < s->n; i++) {
        if (s->p[i].flags & PORTAL_MIRROR) continue;
        double t = portal_segment_cross(&s->p[i], a, b);
        if (t >= 0.0 && t < bt) { bt = t; best = s->p[i].id; }
    }
    if (!best) { lua_pushnil(ls); return 1; }
    const Portal *bp = portal_find(w, best);
    lua_pushinteger(ls, best);
    lua_pushnumber(ls, bt);
    lua_pushinteger(ls, bp && bp->cross ? bp->out_dim : w->dimension);   /* the world it leads into */
    return 3;
}

/* ------------------------------------------------------------------ sc.regions */

static void read_region(lua_State *ls, int t, GravRegion *g, int keep) {
    if (!keep) { memset(g, 0, sizeof *g); g->gravity = 1.0; g->roll = NAN; }
    double a[3], b[3];
    int ha = read_vec(ls, t, "min", a), hb = read_vec(ls, t, "max", b);
    if (!keep && !(ha && hb)) luaL_error(ls, "a region needs min = {x, y, z} and max = {x, y, z}");
    if (ha) memcpy(g->min, a, sizeof a);
    if (hb) memcpy(g->max, b, sizeof b);
    for (int i = 0; i < 3; i++)
        if (g->min[i] > g->max[i]) { double x = g->min[i]; g->min[i] = g->max[i]; g->max[i] = x; }
    lua_getfield(ls, t, "gravity");
    if (lua_isnumber(ls, -1)) g->gravity = lua_tonumber(ls, -1);
    lua_pop(ls, 1);
    if (!(g->gravity >= -4.0 && g->gravity <= 4.0)) luaL_error(ls, "a region's gravity is -4..4 times vanilla's");
    lua_getfield(ls, t, "roll");
    if (lua_isnumber(ls, -1)) g->roll = (float)lua_tonumber(ls, -1);
    else if (lua_isboolean(ls, -1) && !lua_toboolean(ls, -1)) g->roll = 0.0f;
    lua_pop(ls, 1);
    lua_getfield(ls, t, "tag");
    if (lua_isstring(ls, -1)) snprintf(g->tag, sizeof g->tag, "%s", lua_tostring(ls, -1));
    lua_pop(ls, 1);
}

static void push_region(lua_State *ls, const World *w, const GravRegion *g) {
    lua_createtable(ls, 0, 7);
    lua_pushinteger(ls, g->id); lua_setfield(ls, -2, "id");
    lua_pushinteger(ls, w->dimension); lua_setfield(ls, -2, "dimension");
    const double *v[2] = {g->min, g->max};
    const char *k[2] = {"min", "max"};
    for (int j = 0; j < 2; j++) {
        lua_createtable(ls, 3, 0);
        for (int i = 0; i < 3; i++) { lua_pushnumber(ls, v[j][i]); lua_rawseti(ls, -2, i + 1); }
        lua_setfield(ls, -2, k[j]);
    }
    lua_pushnumber(ls, g->gravity); lua_setfield(ls, -2, "gravity");
    lua_pushnumber(ls, g->roll == g->roll ? g->roll : (g->gravity < 0.0 ? 180.0 : 0.0)); lua_setfield(ls, -2, "roll");
    lua_pushstring(ls, g->tag); lua_setfield(ls, -2, "tag");
}

static int l_region_add(lua_State *ls) {
    luaL_checktype(ls, 1, LUA_TTABLE);
    World *w = portal_world(ls, dim_arg_index(ls, 1), 1);
    lua_pop(ls, 1);
    GravRegion g;
    read_region(ls, 1, &g, 0);
    int id = portal_region_add(w, &g);
    if (!id) return luaL_error(ls, "too many regions in dimension %d", w->dimension);
    portal_touch(w);
    lua_pushinteger(ls, id);
    return 1;
}

static int l_region_get(lua_State *ls) {
    World *w = portal_world(ls, 2, 0);
    const GravRegion *g = portal_region_find(w, (int)luaL_checknumber(ls, 1));
    if (!g) { lua_pushnil(ls); return 1; }
    push_region(ls, w, g);
    return 1;
}

static int l_region_list(lua_State *ls) {
    World *w = portal_world(ls, 1, 0);
    const char *tag = luaL_optstring(ls, 2, NULL);
    PortalSet *s = w->portals;
    lua_newtable(ls);
    int k = 0;
    for (int i = 0; s && i < s->ng; i++) {
        if (tag && strcmp(tag, s->g[i].tag)) continue;
        push_region(ls, w, &s->g[i]);
        lua_rawseti(ls, -2, ++k);
    }
    return 1;
}

static int l_region_set(lua_State *ls) {
    luaL_checktype(ls, 2, LUA_TTABLE);
    World *w = portal_world(ls, 3, 1);
    GravRegion *g = portal_region_find(w, (int)luaL_checknumber(ls, 1));
    if (!g) return luaL_error(ls, "no region %d in dimension %d", (int)lua_tonumber(ls, 1), w->dimension);
    GravRegion q = *g;
    read_region(ls, 2, &q, 1);
    *g = q;
    portal_touch(w);
    return 0;
}

static int l_region_remove(lua_State *ls) {
    World *w = portal_world(ls, 2, 1);
    int ok = portal_region_remove(w, (int)luaL_checknumber(ls, 1));
    if (ok) portal_touch(w);
    lua_pushboolean(ls, ok);
    return 1;
}

static int l_region_at(lua_State *ls) {
    World *w = portal_world(ls, 4, 0);
    const GravRegion *g = portal_region_at(w, luaL_checknumber(ls, 1), luaL_checknumber(ls, 2), luaL_checknumber(ls, 3));
    if (!g) { lua_pushnil(ls); return 1; }
    push_region(ls, w, g);
    return 1;
}

/* ------------------------------------------------------------------ the event */

static void cross_event(Entity *e, int portal, int dim, const double from[3]) {
    if (!mods_listened(MOD_EV_PORTAL_CROSS)) return;
    ModEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_PORTAL_CROSS;
    ev.w = e->world;
    ev.entity = e;
    ev.i0 = portal;
    ev.i1 = dim;
    ev.d0 = from[0]; ev.d1 = from[1]; ev.d2 = from[2];
    mods_fire(&ev);
}

void modlua_portal_open(void) {
    static const luaL_Reg PORTALS[] = {
        {"add", l_portal_add}, {"get", l_portal_get}, {"list", l_portal_list}, {"set", l_portal_set},
        {"remove", l_portal_remove}, {"clear", l_portal_clear}, {"transform", l_portal_transform},
        {"direction", l_portal_direction}, {"trace", l_portal_trace}, {NULL, NULL}};
    static const luaL_Reg REGIONS[] = {
        {"add", l_region_add}, {"get", l_region_get}, {"list", l_region_list}, {"set", l_region_set},
        {"remove", l_region_remove}, {"at", l_region_at}, {NULL, NULL}};
    lua_getglobal(L, "sc");
    if (!lua_istable(L, -1)) { lua_pop(L, 1); return; }
    lua_newtable(L);
    set_fns(L, PORTALS);
    lua_setfield(L, -2, "portals");
    lua_newtable(L);
    set_fns(L, REGIONS);
    lua_setfield(L, -2, "regions");
    lua_pop(L, 1);
    g_portal_cross_event = cross_event;
}

void modlua_portal_close(void) {
    if (g_portal_cross_event == cross_event) g_portal_cross_event = NULL;
}

#endif /* SC_HAVE_LUA */
