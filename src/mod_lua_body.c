/* mod_lua_body.c - bodies: entities of a Lua mod's own kind with a full orientation, for vehicles and anything else
 * that moves as a rigid body (manual ch. 19, "Bodies and vehicles").
 *
 *   sc.bodies.register{name, boxes, seats, camera, model, controls, on_tick, on_client_tick, on_interact, on_hurt}
 *                    an entity type with no vanilla base: no vanilla behaviour at all. Its server tick is the mod's
 *                    on_tick(body), which moves it by writing the body table's pose (x, y, z, the orientation
 *                    quaternion qx..qw, the velocity vx..vz in m/s, the angular velocity wx..wz in rad/s); the engine
 *                    keeps the entity's position, bounding box, yaw and pitch from it, saves it with the world and
 *                    sends it to the clients that track the body every tick (or every sync_every ticks) on the
 *                    SC|body channel, with up to 32 numbers of the mod's own (body.sync). Clients draw it one tick
 *                    behind, between the last two states (position lerped, orientation slerped), so every client
 *                    sees it move smoothly whatever its frame rate. The server is the only authority.
 *   oriented boxes   boxes = {{x0, y0, z0, x1, y1, z1}, ...} in body coordinates (x left, y up, z forward: an
 *                    unturned body faces south, as an entity of yaw 0): the entity's bounding box is the world box
 *                    of all of them, and with solid = true each is solid to players and mobs on its own (the world
 *                    box of each turned box), as a boat is.
 *   meshes           model = {texture, parts = {{name, parent, pivot, rotation, mesh = {vertices, uvs, normals,
 *                    triangles | quads}}}, animate}: the parts are model_entity.c's MParts (one display list or a
 *                    range of the shared part buffer each, drawn as a ModelRenderer is), the triangles degenerate
 *                    quads; animate(pose, body) runs on the client once a tick and the parts' pivots and angles are
 *                    interpolated between ticks.
 *   seats, camera    seats = {{x, y, z [, exit = {x, y, z}]}}: where each rider's eyes are, in body coordinates;
 *                    right-click mounts (unless on_interact took the click), sneaking gets off (vanilla's). The
 *                    rider's yaw turns with the body; camera = {follow = "full", distance = 9} turns the view with
 *                    the body's pitch and roll too (render_world.c's rider camera) and sets the third person distance.
 *   controls         controls = {name = key binding, ...}: while a player drives the body (seat 1), its client sends
 *                    the bindings' states every tick; the server's body.input has them by name beside vanilla's
 *                    steering input (forward, strafe, jump, sneak).
 *   world queries    sc.world.collision_boxes / liquids / entity_boxes: the blocks' collision boxes, the liquids
 *                    and the entities in a box, into a table the caller reuses - what a physics step needs, fast.
 *   physics          sc.physics (mod_lua_body.lua): rigid bodies with an inertia tensor, forces, sub-stepped
 *                    integration, contacts against the world's boxes and between bodies, rays and buoyancy.
 *
 * A vanilla client is never sent a body (server_track.c, player_has_mods). Nothing here runs without a body type:
 * the channel, the camera hook and the renderer are installed by the first sc.bodies.register.
 *
 * Everything the engine calls in here that runs Lua holds the bus lock. */
#include "mods.h"
#include "util.h"

#ifdef SC_HAVE_LUA

#include "entity.h"
#include "entity_internal.h"
#include "game.h"
#include "model_entity.h"
#include "net.h"
#include "options.h"
#include "player.h"
#include "render_mobs.h"
#include "server.h"
#include "world.h"
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
#include "mod_lua_internal.h"
#include "server_internal.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BODY_CHANNEL "SC|body"
#define MAX_BOXES 16
#define MAX_SEATS 8
#define MAX_SYNC 32
#define MAX_PARTS 48
#define MAX_CONTROLS 32

static const char K_BTYPES = 0;   /* "mod:name" -> {on_tick, on_client_tick, on_interact, on_hurt, animate, mod} */
static const char K_SBODY = 0;    /* the server's body tables by entity id */
static const char K_CBODY = 0;    /* the client's */

typedef struct BodySeat { float eye[3], exit[3]; int has_exit; } BodySeat;
typedef struct BodyPart {
    char name[32];
    int parent;
    float rest[6];                /* pivot x y z (blocks), angles rx ry rz (radians) */
    MPart *mp;
} BodyPart;

typedef struct BodyType {
    char full[160], mod[64], name[64];
    const EntityType *etype;
    int nboxes; float boxes[MAX_BOXES][6];
    int nseats; BodySeat seats[MAX_SEATS];
    int follow_first, follow_third; float cam_dist;   /* camera: 1 = the view turns with the whole body */
    int solid, collidable, sync_every;
    float shadow;
    char texture[192];
    int nparts; BodyPart parts[MAX_PARTS];
    int ncontrols; char control_name[MAX_CONTROLS][32]; int control_handle[MAX_CONTROLS];
    int has_tick, has_client_tick, has_animate, has_interact, has_hurt;
} BodyType;

/* the per-entity state (EntityType.data_size) */
typedef struct BodyState {
    const BodyType *bt;
    int inited;
    double pos[3]; float q[4], v[3], w[3];       /* now: the server's truth; the client's last state applied */
    double prev_pos[3]; float prev_q[4];         /* the client's state a tick before (drawn between the two) */
    double net_pos[3]; float net_q[4], net_v[3], net_w[3]; int net_fresh, net_have, stale;
    float heading, prev_heading, yaw_delta;
    float sync[MAX_SYNC]; int nsync;
    float part_cur[MAX_PARTS][6], part_prev[MAX_PARTS][6]; uint8_t part_show[MAX_PARTS]; int parts_set;
    uint32_t keys;                               /* the server's: the driver's controls */
    int sync_counter;
    Nbt *loaded;                                 /* the saved data until the server's table is made */
    int lua_side;                                /* bit 1: a server table exists, bit 2: a client table */
} BodyState;

static BodyType **g_types;
static int g_type_count;
static int g_installed;

static EntityVT g_vt;
static int (*g_prev_render_hook)(const ModEntityDef *d);

/* ================================================================== quaternions (x, y, z, w) */
static void q_norm(float *q) {
    double n = sqrt((double)q[0] * q[0] + (double)q[1] * q[1] + (double)q[2] * q[2] + (double)q[3] * q[3]);
    if (!(n > 1e-9) || n != n) { q[0] = q[1] = q[2] = 0.0f; q[3] = 1.0f; return; }
    for (int i = 0; i < 4; i++) q[i] = (float)(q[i] / n);
}
static void q_rot(const float *q, const double *v, double *out) {
    /* v + 2w(u x v) + 2 u x (u x v) */
    double ux = q[0], uy = q[1], uz = q[2], w = q[3];
    double tx = 2.0 * (uy * v[2] - uz * v[1]), ty = 2.0 * (uz * v[0] - ux * v[2]), tz = 2.0 * (ux * v[1] - uy * v[0]);
    out[0] = v[0] + w * tx + (uy * tz - uz * ty);
    out[1] = v[1] + w * ty + (uz * tx - ux * tz);
    out[2] = v[2] + w * tz + (ux * ty - uy * tx);
}
static void q_mul(const float *a, const float *b, float *o) {
    float r[4];
    r[0] = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    r[1] = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    r[2] = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    r[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
    memcpy(o, r, sizeof r);
}
static void q_axis(float *q, double ax, double ay, double az, double ang) {
    double s = sin(ang * 0.5);
    q[0] = (float)(ax * s); q[1] = (float)(ay * s); q[2] = (float)(az * s); q[3] = (float)cos(ang * 0.5);
}
static void q_slerp(const float *a, const float *b, float t, float *o) {
    double d = (double)a[0] * b[0] + (double)a[1] * b[1] + (double)a[2] * b[2] + (double)a[3] * b[3];
    float bb[4] = {b[0], b[1], b[2], b[3]};
    if (d < 0.0) { d = -d; for (int i = 0; i < 4; i++) bb[i] = -bb[i]; }
    double ka, kb;
    if (d > 0.9995) { ka = 1.0 - t; kb = t; }
    else {
        double th = acos(d), s = sin(th);
        ka = sin((1.0 - t) * th) / s;
        kb = sin(t * th) / s;
    }
    for (int i = 0; i < 4; i++) o[i] = (float)(ka * a[i] + kb * bb[i]);
    q_norm(o);
}
/* the 3x3 of q as a column-major 4x4 for glMultMatrixf */
static void q_matrix(const float *q, float *m) {
    float x = q[0], y = q[1], z = q[2], w = q[3];
    m[0] = 1 - 2 * (y * y + z * z); m[1] = 2 * (x * y + z * w);     m[2] = 2 * (x * z - y * w);     m[3] = 0;
    m[4] = 2 * (x * y - z * w);     m[5] = 1 - 2 * (x * x + z * z); m[6] = 2 * (y * z + x * w);     m[7] = 0;
    m[8] = 2 * (x * z + y * w);     m[9] = 2 * (y * z - x * w);     m[10] = 1 - 2 * (x * x + y * y); m[11] = 0;
    m[12] = m[13] = m[14] = 0; m[15] = 1;
}
/* MC's yaw (degrees, 0 south, turning west) and pitch (degrees, down positive) of the body's forward (+z) */
static void q_yaw_pitch(const float *q, float *yaw, float *pitch) {
    double f[3], z[3] = {0, 0, 1};
    q_rot(q, z, f);
    double h = sqrt(f[0] * f[0] + f[2] * f[2]);
    *yaw = h > 1e-6 ? (float)(atan2(-f[0], f[2]) * 180.0 / M_PI) : 0.0f;
    *pitch = (float)(atan2(-f[1], h) * 180.0 / M_PI);
}
static void q_from_yaw(float *q, float yaw_deg) { q_axis(q, 0, 1, 0, -yaw_deg * M_PI / 180.0); }

/* ================================================================== types and states */
static const BodyType *type_of_etype(const EntityType *t) {
    for (int i = 0; i < g_type_count; i++) {
        if (!g_types[i]->etype) g_types[i]->etype = entity_type_by_name(g_types[i]->full);
        if (g_types[i]->etype == t) return g_types[i];
    }
    return NULL;
}
static const BodyType *type_by_name(const char *full) {
    for (int i = 0; i < g_type_count; i++) if (!strcmp(g_types[i]->full, full)) return g_types[i];
    return NULL;
}

static int is_body(const Entity *e) { return e && e->type && (e->type->flags & ETF_BODY) && e->data; }

/* the state, made ready from the entity the first time (its position, the yaw it was spawned or loaded with) */
static BodyState *state(Entity *e) {
    BodyState *s = e->data;
    if (!s->bt) s->bt = type_of_etype(e->type);
    if (!s->inited) {
        s->inited = 1;
        s->pos[0] = e->posX; s->pos[1] = e->posY; s->pos[2] = e->posZ;
        if (s->q[0] == 0 && s->q[1] == 0 && s->q[2] == 0 && s->q[3] == 0) q_from_yaw(s->q, e->rotationYaw);
        s->v[0] = (float)(e->motionX * 20.0); s->v[1] = (float)(e->motionY * 20.0); s->v[2] = (float)(e->motionZ * 20.0);
        memcpy(s->prev_pos, s->pos, sizeof s->pos);
        memcpy(s->prev_q, s->q, sizeof s->q);
        float p;
        q_yaw_pitch(s->q, &s->heading, &p);
        s->prev_heading = s->heading;
        if (s->bt)
            for (int i = 0; i < s->bt->nparts; i++) {
                memcpy(s->part_cur[i], s->bt->parts[i].rest, sizeof s->part_cur[i]);
                memcpy(s->part_prev[i], s->bt->parts[i].rest, sizeof s->part_prev[i]);
                s->part_show[i] = 1;
            }
    }
    return s;
}

/* the world box of one of the type's boxes, turned by q about pos */
static AABB box_world(const BodyType *bt, int i, const double *pos, const float *q) {
    const float *b = bt->boxes[i];
    AABB r = {1e30, 1e30, 1e30, -1e30, -1e30, -1e30};
    for (int k = 0; k < 8; k++) {
        double c[3] = {b[(k & 1) ? 3 : 0], b[(k & 2) ? 4 : 1], b[(k & 4) ? 5 : 2]}, o[3];
        q_rot(q, c, o);
        o[0] += pos[0]; o[1] += pos[1]; o[2] += pos[2];
        if (o[0] < r.minX) r.minX = o[0];
        if (o[1] < r.minY) r.minY = o[1];
        if (o[2] < r.minZ) r.minZ = o[2];
        if (o[0] > r.maxX) r.maxX = o[0];
        if (o[1] > r.maxY) r.maxY = o[1];
        if (o[2] > r.maxZ) r.maxZ = o[2];
    }
    return r;
}

/* the entity where the state is: its position, its yaw and pitch, its box (all the turned boxes) */
static void apply_pose(Entity *e, BodyState *s) {
    const BodyType *bt = s->bt;
    e->posX = s->pos[0]; e->posY = s->pos[1]; e->posZ = s->pos[2];
    float yaw, pitch;
    q_yaw_pitch(s->q, &yaw, &pitch);
    s->prev_heading = s->heading;
    s->heading = yaw;
    float d = yaw - s->prev_heading;
    while (d > 180.0f) d -= 360.0f;
    while (d < -180.0f) d += 360.0f;
    s->yaw_delta = d;
    /* the entity's yaw is the heading, unwrapped against the yaw it had (no turn of 360 between two ticks) */
    float dy = yaw - e->rotationYaw;
    dy -= 360.0f * floorf((dy + 180.0f) / 360.0f);
    e->rotationYaw += dy;
    e->rotationPitch = pitch;
    if (bt && bt->nboxes) {
        AABB u = box_world(bt, 0, s->pos, s->q);
        for (int i = 1; i < bt->nboxes; i++) {
            AABB b = box_world(bt, i, s->pos, s->q);
            if (b.minX < u.minX) u.minX = b.minX;
            if (b.minY < u.minY) u.minY = b.minY;
            if (b.minZ < u.minZ) u.minZ = b.minZ;
            if (b.maxX > u.maxX) u.maxX = b.maxX;
            if (b.maxY > u.maxY) u.maxY = b.maxY;
            if (b.maxZ > u.maxZ) u.maxZ = b.maxZ;
        }
        e->bb = u;
    } else {
        double hw = e->width / 2.0;
        e->bb = aabb(e->posX - hw, e->posY, e->posZ - hw, e->posX + hw, e->posY + e->height, e->posZ + hw);
    }
}

/* ================================================================== the body tables */
static const char *side_key(int remote) { return remote ? &K_CBODY : &K_SBODY; }

/* the body table of e on its side (made the first time) refreshed from the state, on the stack's top */
static void push_body(Entity *e) {
    BodyState *s = state(e);
    int remote = e->world && e->world->is_remote;
    reg_get(side_key(remote));
    lua_rawgeti(L, -1, e->id);
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        lua_createtable(L, 0, 32);
        lua_pushinteger(L, e->id); lua_setfield(L, -2, "id");
        lua_pushstring(L, s->bt ? s->bt->full : entity_type_name(e)); lua_setfield(L, -2, "type");
        lua_pushboolean(L, remote); lua_setfield(L, -2, "remote");
        if (!remote) {
            if (s->loaded) { modlua_push_nbt(L, s->loaded); nbt_free(s->loaded); s->loaded = NULL; }
            else lua_newtable(L);
            lua_setfield(L, -2, "data");
        }
        lua_newtable(L); lua_setfield(L, -2, "sync");
        lua_pushvalue(L, -1);
        lua_rawseti(L, -3, e->id);
        s->lua_side |= remote ? 2 : 1;
    }
    lua_remove(L, -2);
    int t = lua_gettop(L);
#define SETN(k, v) (lua_pushnumber(L, (v)), lua_setfield(L, t, k))
    SETN("x", s->pos[0]); SETN("y", s->pos[1]); SETN("z", s->pos[2]);
    SETN("qx", s->q[0]); SETN("qy", s->q[1]); SETN("qz", s->q[2]); SETN("qw", s->q[3]);
    SETN("vx", s->v[0]); SETN("vy", s->v[1]); SETN("vz", s->v[2]);
    SETN("wx", s->w[0]); SETN("wy", s->w[1]); SETN("wz", s->w[2]);
    SETN("yaw", s->heading); SETN("pitch", e->rotationPitch);
    SETN("age", e->ticksExisted);
    lua_pushinteger(L, e->world ? e->world->dimension : e->dimension); lua_setfield(L, t, "dimension");
    if (remote) {
        lua_getfield(L, t, "sync");
        if (!lua_istable(L, -1)) { lua_pop(L, 1); lua_newtable(L); lua_pushvalue(L, -1); lua_setfield(L, t, "sync"); }
        for (int i = 0; i < s->nsync; i++) { lua_pushnumber(L, s->sync[i]); lua_rawseti(L, -2, i + 1); }
        for (int i = s->nsync; i < MAX_SYNC; i++) { lua_rawgeti(L, -1, i + 1); int was = !lua_isnil(L, -1); lua_pop(L, 1); if (!was) break; lua_pushnil(L); lua_rawseti(L, -2, i + 1); }
        lua_pop(L, 1);
    }
    /* the riders, the driver and its input */
    lua_createtable(L, e->passenger_count, 0);
    Entity *driver = NULL;
    for (int i = 0; i < e->passenger_count; i++) {
        Entity *p = e->passengers[i];
        if (!p) continue;
        lua_createtable(L, 0, 3);
        lua_pushinteger(L, p->id); lua_setfield(L, -2, "id");
        lua_pushinteger(L, i + 1); lua_setfield(L, -2, "seat");
        if (p->kind == ENT_PLAYER) { lua_pushstring(L, entity_player_name(p)); lua_setfield(L, -2, "name"); }
        lua_rawseti(L, -2, i + 1);
        if (i == 0 && p->kind == ENT_PLAYER) driver = p;
    }
    lua_setfield(L, t, "riders");
    if (driver) lua_pushstring(L, entity_player_name(driver)); else lua_pushnil(L);
    lua_setfield(L, t, "driver");
    lua_createtable(L, 0, 8);
    if (driver) {
        lua_pushnumber(L, driver->moveForward); lua_setfield(L, -2, "forward");
        lua_pushnumber(L, driver->moveStrafing); lua_setfield(L, -2, "strafe");
        lua_pushboolean(L, driver->isJumping); lua_setfield(L, -2, "jump");
        lua_pushboolean(L, driver->sneaking); lua_setfield(L, -2, "sneak");
        for (int i = 0; s->bt && i < s->bt->ncontrols; i++) {
            lua_pushboolean(L, (s->keys >> i) & 1);
            lua_setfield(L, -2, s->bt->control_name[i]);
        }
    } else {
        lua_pushnumber(L, 0); lua_setfield(L, -2, "forward");
        lua_pushnumber(L, 0); lua_setfield(L, -2, "strafe");
    }
    lua_setfield(L, t, "input");
#undef SETN
}

/* the pose a callback left in the body table at idx, read back raw */
static void read_pose(int t, BodyState *s) {
    s->pos[0] = modlua_rnum(L, t, "x", s->pos[0]);
    s->pos[1] = modlua_rnum(L, t, "y", s->pos[1]);
    s->pos[2] = modlua_rnum(L, t, "z", s->pos[2]);
    static const char *const Q[4] = {"qx", "qy", "qz", "qw"}, *const V[3] = {"vx", "vy", "vz"}, *const W[3] = {"wx", "wy", "wz"};
    for (int i = 0; i < 4; i++) s->q[i] = (float)modlua_rnum(L, t, Q[i], s->q[i]);
    for (int i = 0; i < 3; i++) s->v[i] = (float)modlua_rnum(L, t, V[i], s->v[i]);
    for (int i = 0; i < 3; i++) s->w[i] = (float)modlua_rnum(L, t, W[i], s->w[i]);
    q_norm(s->q);
    for (int i = 0; i < 3; i++) if (s->pos[i] != s->pos[i] || fabs(s->pos[i]) > 3.0e7) s->pos[i] = s->prev_pos[i];
    for (int i = 0; i < 3; i++) {
        if (s->v[i] != s->v[i]) s->v[i] = 0;
        if (s->w[i] != s->w[i]) s->w[i] = 0;
    }
    lua_pushliteral(L, "sync");
    lua_rawget(L, t);
    s->nsync = 0;
    if (lua_istable(L, -1))
        for (int i = 1; i <= MAX_SYNC; i++) {
            lua_rawgeti(L, -1, i);
            if (lua_type(L, -1) != LUA_TNUMBER) { lua_pop(L, 1); break; }
            s->sync[s->nsync++] = (float)lua_tonumber(L, -1);
            lua_pop(L, 1);
        }
    lua_pop(L, 1);
}

/* push the type's callback table field fn; 0 (nothing pushed) without one */
static int type_fn(const BodyType *bt, const char *fn) {
    if (!bt || mod_is_broken(bt->mod)) return 0;
    reg_get(&K_BTYPES);
    lua_getfield(L, -1, bt->full);
    lua_remove(L, -2);
    if (!lua_istable(L, -1)) { lua_pop(L, 1); return 0; }
    lua_getfield(L, -1, fn);
    lua_remove(L, -2);
    if (!lua_isfunction(L, -1)) { lua_pop(L, 1); return 0; }
    return 1;
}

/* ================================================================== the wire: SC|body */
enum { MSG_STATE = 1, MSG_INPUT = 2 };

static void write_state(Buf *b, Entity *e, BodyState *s) {
    pw_string(b, BODY_CHANNEL);
    pw_u8(b, MSG_STATE);
    pw_varint(b, e->id);
    for (int i = 0; i < 3; i++) pw_f64(b, s->pos[i]);
    for (int i = 0; i < 4; i++) pw_f32(b, s->q[i]);
    for (int i = 0; i < 3; i++) pw_f32(b, s->v[i]);
    for (int i = 0; i < 3; i++) pw_f32(b, s->w[i]);
    pw_u8(b, s->nsync);
    for (int i = 0; i < s->nsync; i++) pw_f32(b, s->sync[i]);
}

static void send_state(Entity *e, BodyState *s) {
    if (!server_is_running()) return;
    Buf b = {0};
    write_state(&b, e, s);
    sv_track_send_to_tracking(e, SP_CUSTOM_PAYLOAD, &b, 0);
    buf_free(&b);
}

/* a player starts to track the body: its state at once, after the spawn packet */
static void body_track(Entity *e, Entity *player, int added) {
    if (!added || !is_body(e) || !player || player->kind != ENT_PLAYER) return;
    ServerPlayer *sp = NULL;
    for (int i = 0; i < g_server.player_count; i++)
        if (g_server.players[i] && g_server.players[i]->p && &g_server.players[i]->p->e == player) sp = g_server.players[i];
    if (!sp) return;
    Buf b = {0};
    write_state(&b, e, state(e));
    sv_pkt(sp, SP_CUSTOM_PAYLOAD, &b);
}

static void on_message(void *ctx, const char *channel, int to_server, int eid, const char *player, const uint8_t *data, size_t len) {
    (void)ctx; (void)channel; (void)player;
    PRead r;
    pr_init(&r, data, len);
    int kind = pr_u8(&r);
    int id = pr_varint(&r);
    if (r.err) return;
    if (!to_server && kind == MSG_STATE) {
        World *w = g_game.world;
        Entity *e = w ? world_entity_by_id(w, id) : NULL;
        if (!is_body(e)) return;
        BodyState *s = state(e);
        for (int i = 0; i < 3; i++) s->net_pos[i] = pr_f64(&r);
        for (int i = 0; i < 4; i++) s->net_q[i] = pr_f32(&r);
        for (int i = 0; i < 3; i++) s->net_v[i] = pr_f32(&r);
        for (int i = 0; i < 3; i++) s->net_w[i] = pr_f32(&r);
        int n = pr_u8(&r);
        if (r.err) return;
        if (n > MAX_SYNC) n = MAX_SYNC;
        for (int i = 0; i < n; i++) s->sync[i] = pr_f32(&r);
        s->nsync = r.err ? 0 : n;
        q_norm(s->net_q);
        if (!s->net_have) {   /* the first: drawn where it is from the start */
            memcpy(s->pos, s->net_pos, sizeof s->pos);
            memcpy(s->q, s->net_q, sizeof s->q);
            memcpy(s->prev_pos, s->pos, sizeof s->pos);
            memcpy(s->prev_q, s->q, sizeof s->q);
            apply_pose(e, s);
            e->lastTickPosX = e->prevPosX = e->posX; e->lastTickPosY = e->prevPosY = e->posY; e->lastTickPosZ = e->prevPosZ = e->posZ;
            e->prevRotationYaw = e->rotationYaw;
            s->yaw_delta = 0;
        }
        s->net_have = 1;
        s->net_fresh = 1;
        return;
    }
    if (to_server && kind == MSG_INPUT) {
        uint32_t keys = (uint32_t)pr_i32(&r);
        if (r.err) return;
        for (int i = 0; i < g_server.player_count; i++) {
            ServerPlayer *sp = g_server.players[i];
            if (!sp || !sp->p || sp->p->e.id != eid) continue;
            Entity *pe = &sp->p->e, *v = pe->riding;
            if (v && v->id == id && is_body(v) && v->passenger_count > 0 && v->passengers[0] == pe) state(v)->keys = keys;
        }
    }
}

/* ================================================================== the virtual table */
static void body_update_passenger(Entity *v, Entity *p);

static void body_tick(Entity *e) {
    if (!is_body(e) || !e->world || e->world->is_remote) return;
    BodyState *s = state(e);
    const BodyType *bt = s->bt;
    /* a command (/tp) or anything else that moved the entity is where it is now */
    if (fabs(e->posX - s->pos[0]) + fabs(e->posY - s->pos[1]) + fabs(e->posZ - s->pos[2]) > 1e-6) {
        s->pos[0] = e->posX; s->pos[1] = e->posY; s->pos[2] = e->posZ;
    }
    memcpy(s->prev_pos, s->pos, sizeof s->pos);
    memcpy(s->prev_q, s->q, sizeof s->q);
    if (bt && bt->has_tick && L) {
        mods_lock();
        if (type_fn(bt, "on_tick")) {
            push_body(e);
            int t = lua_gettop(L);
            lua_pushvalue(L, t);
            lua_insert(L, t - 1);   /* table, fn, table */
            run_as(bt->mod, e->world, 1, 0);
            read_pose(lua_gettop(L), s);
            lua_pop(L, 1);
        }
        mods_unlock();
    }
    if (e->isDead) return;
    apply_pose(e, s);
    entity_grid_update(e);   /* the box moved: the other bodies' queries this tick find it where it is */
    e->motionX = s->v[0] / 20.0; e->motionY = s->v[1] / 20.0; e->motionZ = s->v[2] / 20.0;
    /* the riding players: the world's tick passes over a player passenger (its client places it), so what
     * EntityPlayer.updateRidden does on the server is done here - a sneaking one gets off (and is told where it now
     * is, as EntityPlayerMP.dismountRidingEntity tells it), the others are put in their seats, where commands,
     * tracking and the chunks round them see them */
    for (int i = e->passenger_count - 1; i >= 0; i--) {
        Entity *p = e->passengers[i];
        if (!p || p->kind != ENT_PLAYER) continue;
        if (p->sneaking) {
            entity_dismount(p);
            p->sneaking = 0;
            ServerPlayer *sp = sv_player_of(p);
            if (sp && !p->riding) sv_set_player_location(sp, p->posX, p->posY, p->posZ, p->rotationYaw, p->rotationPitch, 0);
            continue;
        }
        body_update_passenger(e, p);
    }
    e->isAirBorne = 0;
    e->onGround = 0;
    if (e->posY < -64.0) { entity_set_dead(e); return; }
    if (++s->sync_counter >= (bt && bt->sync_every > 0 ? bt->sync_every : 1)) { s->sync_counter = 0; send_state(e, s); }
}

/* the client's tick: the newest state becomes the one drawn at the end of the tick, the last one its start */
static void body_client_tick(Entity *e) {
    if (!is_body(e)) return;
    BodyState *s = state(e);
    const BodyType *bt = s->bt;
    memcpy(s->prev_pos, s->pos, sizeof s->pos);
    memcpy(s->prev_q, s->q, sizeof s->q);
    if (s->net_fresh) {
        memcpy(s->pos, s->net_pos, sizeof s->pos);
        memcpy(s->q, s->net_q, sizeof s->q);
        memcpy(s->v, s->net_v, sizeof s->v);
        memcpy(s->w, s->net_w, sizeof s->w);
        s->net_fresh = 0;
        s->stale = 0;
    } else if (s->net_have && s->stale++ < 3) {
        /* a state late by a tick or two: carried on with its velocities, put right by the next */
        for (int i = 0; i < 3; i++) s->pos[i] += s->v[i] / 20.0;
        float dq[4], wl = sqrtf(s->w[0] * s->w[0] + s->w[1] * s->w[1] + s->w[2] * s->w[2]);
        if (wl > 1e-6f) {
            q_axis(dq, s->w[0] / wl, s->w[1] / wl, s->w[2] / wl, wl / 20.0);
            q_mul(dq, s->q, s->q);
            q_norm(s->q);
        }
    }
    apply_pose(e, s);
    e->lastTickPosX = e->prevPosX = s->prev_pos[0];
    e->lastTickPosY = e->prevPosY = s->prev_pos[1];
    e->lastTickPosZ = e->prevPosZ = s->prev_pos[2];
    e->motionX = s->v[0] / 20.0; e->motionY = s->v[1] / 20.0; e->motionZ = s->v[2] / 20.0;
    for (int i = 0; bt && i < bt->nparts; i++) memcpy(s->part_prev[i], s->part_cur[i], sizeof s->part_cur[i]);
    /* the controls of the driver, when that is this client's player */
    Player *me = g_game.player;
    if (bt && bt->ncontrols && me && e->passenger_count > 0 && e->passengers[0] == &me->e) {
        uint32_t keys = 0;
        for (int i = 0; i < bt->ncontrols; i++) if (bt->control_handle[i] >= 0 && mods_key_is_down(bt->control_handle[i])) keys |= 1u << i;
        Buf b = {0};
        pw_u8(&b, MSG_INPUT);
        pw_varint(&b, e->id);
        pw_i32(&b, (int32_t)keys);
        mods_channel_send_to_server(BODY_CHANNEL, b.data, b.len);
        buf_free(&b);
    }
    if (bt && (bt->has_client_tick || bt->has_animate) && L) {
        mods_lock();
        if (bt->has_client_tick && type_fn(bt, "on_client_tick")) {
            push_body(e);
            run_as(bt->mod, e->world, 1, 0);
        }
        if (bt->has_animate && type_fn(bt, "animate")) {
            static const char *const F[6] = {"x", "y", "z", "rx", "ry", "rz"};
            lua_createtable(L, 0, bt->nparts);
            int pose = lua_gettop(L);
            for (int k = 0; k < bt->nparts; k++) {
                lua_createtable(L, 0, 7);
                for (int j = 0; j < 6; j++) { lua_pushnumber(L, bt->parts[k].rest[j]); lua_setfield(L, -2, F[j]); }
                lua_pushboolean(L, 1); lua_setfield(L, -2, "visible");
                lua_setfield(L, pose, bt->parts[k].name);
            }
            lua_pushvalue(L, pose);
            lua_insert(L, pose - 1);   /* pose, fn, pose */
            push_body(e);
            run_as(bt->mod, e->world, 2, 0);
            pose = lua_gettop(L);
            for (int k = 0; k < bt->nparts; k++) {
                lua_pushstring(L, bt->parts[k].name);
                lua_rawget(L, pose);
                for (int j = 0; j < 6; j++) s->part_cur[k][j] = (float)modlua_rnum(L, -1, F[j], bt->parts[k].rest[j]);
                s->part_show[k] = (uint8_t)modlua_rbool(L, -1, "visible", 1);
                lua_pop(L, 1);
            }
            lua_pop(L, 1);
            if (!s->parts_set) { s->parts_set = 1; for (int k = 0; k < bt->nparts; k++) memcpy(s->part_prev[k], s->part_cur[k], sizeof s->part_cur[k]); }
        }
        mods_unlock();
    }
}

/* seat i's eye in the world, for the state's pose */
static void seat_eye(const BodyType *bt, const BodyState *s, int i, double *out) {
    double l[3] = {0, 1.0, 0};
    if (bt && bt->nseats) {
        const float *eye = bt->seats[i < bt->nseats ? i : bt->nseats - 1].eye;
        l[0] = eye[0]; l[1] = eye[1]; l[2] = eye[2];
    }
    q_rot(s->q, l, out);
    for (int k = 0; k < 3; k++) out[k] += s->pos[k];
}

static void body_update_passenger(Entity *v, Entity *p) {
    if (!is_body(v)) return;
    BodyState *s = state(v);
    int seat = 0;
    for (int i = 0; i < v->passenger_count; i++) if (v->passengers[i] == p) seat = i;
    double eye[3];
    seat_eye(s->bt, s, seat, eye);
    float eh = entity_get_eye_height(p);
    entity_set_position(p, eye[0], eye[1] - eh, eye[2]);
    /* the rider turns with the body, as a boat turns its passengers (the client's own player; the server's copy has
     * the client's yaw) */
    if (p->player && v->world && v->world->is_remote && s->yaw_delta != 0.0f) {
        p->rotationYaw += s->yaw_delta;
        p->rotationYawHead += s->yaw_delta;
        s->yaw_delta = 0.0f;
    }
}

static int body_can_fit(Entity *v, Entity *p) {
    (void)p;
    const BodyState *s = is_body(v) ? state(v) : NULL;
    return s && s->bt && v->passenger_count < (s->bt->nseats > 0 ? s->bt->nseats : 0);
}

static void body_dismount_at(Entity *v, Entity *p) {
    if (!is_body(v)) return;
    BodyState *s = state(v);
    const BodyType *bt = s->bt;
    if (!bt || !bt->nseats) return;
    /* the seat the rider was in is gone from the list: the nearest seat's exit */
    int best = 0;
    double bd = 1e30;
    for (int i = 0; i < bt->nseats; i++) {
        double eye[3];
        seat_eye(bt, s, i, eye);
        double d = (eye[0] - p->prevPosX) * (eye[0] - p->prevPosX) + (eye[2] - p->prevPosZ) * (eye[2] - p->prevPosZ);
        if (d < bd) { bd = d; best = i; }
    }
    const BodySeat *st = &bt->seats[best];
    double l[3], w[3];
    if (st->has_exit) { l[0] = st->exit[0]; l[1] = st->exit[1]; l[2] = st->exit[2]; }
    else { l[0] = st->eye[0] >= 0 ? st->eye[0] + 1.6 : st->eye[0] - 1.6; l[1] = 0; l[2] = st->eye[2]; }
    q_rot(s->q, l, w);
    double x = s->pos[0] + w[0], z = s->pos[2] + w[2], y = floor(v->bb.minY + 0.01);
    for (int up = 0; up < 3; up++) {
        entity_set_position(p, x, y + up, z);
        if (!world_collides_with_any(p->world, NULL, p->bb)) return;
    }
    entity_set_position(p, v->posX, v->bb.maxY + 0.001, v->posZ);
}

static int body_collidable(const Entity *e) {
    const BodyState *s = e->data;
    return !e->isDead && s && (s->bt ? s->bt->collidable : 1);
}
static int body_pushable(const Entity *e) { (void)e; return 0; }
static int body_solid_box(Entity *e, AABB *out) {
    const BodyState *s = e->data;
    if (!s || !s->bt || !s->bt->solid) return 0;
    *out = e->bb;
    return 1;
}
static void body_solid_boxes(Entity *e, AABB area, BoxList *out) {
    BodyState *s = e->data;
    if (!s || !s->bt || !s->bt->solid || e->isDead) return;
    for (int i = 0; i < s->bt->nboxes; i++) {
        AABB b = box_world(s->bt, i, s->pos, s->q);
        if (aabb_intersects(b, area)) boxlist_add(out, b);
    }
}

static int body_interact(Entity *e, Entity *player, int hand) {
    if (!is_body(e) || !e->world || e->world->is_remote) return 0;
    BodyState *s = state(e);
    const BodyType *bt = s->bt;
    if (bt && bt->has_interact && L) {
        int took = 0;
        mods_lock();
        if (type_fn(bt, "on_interact")) {
            push_body(e);
            push_entity(L, player);
            lua_pushstring(L, hand ? "off_hand" : "main_hand");
            if (run_as(bt->mod, e->world, 3, 1)) { took = lua_toboolean(L, -1); lua_pop(L, 1); }
        }
        mods_unlock();
        if (took) return 1;
    }
    if (hand != 0 || player->sneaking || player->riding == e) return 0;
    return entity_start_riding(player, e, 0) ? 1 : 0;
}

static int body_attack_from(Entity *e, const DamageSource *src, float amount) {
    if (!is_body(e) || !e->world || e->world->is_remote || e->isDead) return 0;
    if (entity_invulnerable_to(e, src)) return 0;
    BodyState *s = state(e);
    const BodyType *bt = s->bt;
    if (bt && bt->has_hurt && L) {
        int r = 0;
        mods_lock();
        if (type_fn(bt, "on_hurt")) {
            push_body(e);
            lua_createtable(L, 0, 3);
            lua_pushstring(L, src && src->name ? src->name : "generic"); lua_setfield(L, -2, "damage_type");
            if (src && src->source) { push_entity(L, src->source); lua_setfield(L, -2, "source"); }
            if (src && src->immediate) { push_entity(L, src->immediate); lua_setfield(L, -2, "immediate"); }
            lua_pushnumber(L, amount);
            if (run_as(bt->mod, e->world, 3, 1)) { r = lua_toboolean(L, -1); lua_pop(L, 1); }
        }
        mods_unlock();
        return r;
    }
    /* without a handler: a creative player's hit takes it away */
    if (src && src->source && entity_is_creative(src->source)) { entity_set_dead(e); return 1; }
    return 0;
}

static void body_write(Entity *e, Nbt *t) {
    if (!is_body(e)) return;
    BodyState *s = state(e);
    Nbt *c = nbt_new(TAG_COMPOUND, "SlopCraftBody");
    static const char *const Q[4] = {"qx", "qy", "qz", "qw"}, *const V[3] = {"vx", "vy", "vz"}, *const W[3] = {"wx", "wy", "wz"};
    for (int i = 0; i < 4; i++) nbt_set_double(c, TAG_FLOAT, Q[i], s->q[i]);
    for (int i = 0; i < 3; i++) nbt_set_double(c, TAG_FLOAT, V[i], s->v[i]);
    for (int i = 0; i < 3; i++) nbt_set_double(c, TAG_FLOAT, W[i], s->w[i]);
    Nbt *data = NULL;
    if ((s->lua_side & 1) && L) {
        mods_lock();
        reg_get(&K_SBODY);
        lua_rawgeti(L, -1, e->id);
        if (lua_istable(L, -1)) {
            lua_getfield(L, -1, "data");
            if (lua_istable(L, -1)) data = modlua_to_nbt(L, lua_gettop(L), "Data");
            lua_pop(L, 1);
        }
        lua_pop(L, 2);
        mods_unlock();
    } else if (s->loaded) {
        data = nbt_clone(s->loaded);
        if (data) { free(data->name); data->name = xstrdup("Data"); }
    }
    if (data) nbt_add(c, data);
    nbt_add(t, c);
}

static void body_read(Entity *e, const Nbt *t) {
    if (!is_body(e)) return;
    BodyState *s = e->data;
    const Nbt *c = nbt_get(t, "SlopCraftBody");
    if (!c) return;
    s->q[0] = nbt_float(c, "qx", 0); s->q[1] = nbt_float(c, "qy", 0); s->q[2] = nbt_float(c, "qz", 0); s->q[3] = nbt_float(c, "qw", 1);
    q_norm(s->q);
    s->w[0] = nbt_float(c, "wx", 0); s->w[1] = nbt_float(c, "wy", 0); s->w[2] = nbt_float(c, "wz", 0);
    s->inited = 0;
    state(e);
    s->v[0] = nbt_float(c, "vx", s->v[0]); s->v[1] = nbt_float(c, "vy", s->v[1]); s->v[2] = nbt_float(c, "vz", s->v[2]);
    const Nbt *d = nbt_get(c, "Data");
    if (d && d->type == TAG_COMPOUND) { nbt_free(s->loaded); s->loaded = nbt_clone(d); }
    apply_pose(e, s);
}

static void body_free(Entity *e) {
    BodyState *s = e->data;
    if (!s) return;
    nbt_free(s->loaded);
    s->loaded = NULL;
    if (s->lua_side && L) {
        mods_lock();
        for (int side = 0; side < 2; side++) {
            if (!(s->lua_side & (1 << side))) continue;
            reg_get(side_key(side));
            lua_pushnil(L);
            lua_rawseti(L, -2, e->id);
            lua_pop(L, 1);
        }
        mods_unlock();
        s->lua_side = 0;
    }
}

static int body_get_float(const Entity *e, const char *key, float *out) {
    (void)e; (void)key; (void)out;
    return 0;
}

/* ================================================================== drawing */
static void part_pose(const BodyState *s, int i, float partial, MPart *mp) {
    const float *a = s->part_prev[i], *b = s->part_cur[i];
    mp->rpx = (a[0] + (b[0] - a[0]) * partial) * 16.0f;
    mp->rpy = (a[1] + (b[1] - a[1]) * partial) * 16.0f;
    mp->rpz = (a[2] + (b[2] - a[2]) * partial) * 16.0f;
    mp->rx = a[3] + (b[3] - a[3]) * partial;
    mp->ry = a[4] + (b[4] - a[4]) * partial;
    mp->rz = a[5] + (b[5] - a[5]) * partial;
    mp->show = s->part_show[i];
}

static void body_render(Entity *e, double x, double y, double z, float yaw, float partial) {
    (void)yaw;
    if (!is_body(e)) return;
    BodyState *s = state(e);
    const BodyType *bt = s->bt;
    if (!bt || !bt->nparts) return;
    float q[4], m[16];
    q_slerp(s->prev_q, s->q, partial, q);
    q_matrix(q, m);
    GLboolean cull = glIsEnabled(GL_CULL_FACE), norm = glIsEnabled(GL_NORMALIZE), blend = glIsEnabled(GL_BLEND),
              alpha = glIsEnabled(GL_ALPHA_TEST);
    glPushMatrix();
    glTranslatef((float)x, (float)y, (float)z);
    glMultMatrixf(m);
    /* both sides of every face (a cabin seen from inside), the texture's clear pixels cut out (open windows) and its
     * part-clear ones blended (a propeller's disc) */
    glDisable(GL_CULL_FACE);
    glEnable(GL_NORMALIZE);
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.1f);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    rm_bind(bt->texture);
    rm_color(1.0f, 1.0f, 1.0f, 1.0f);
    for (int i = 0; i < bt->nparts; i++) part_pose(s, i, partial, bt->parts[i].mp);
    mp_group_begin();
    for (int i = 0; i < bt->nparts; i++) if (bt->parts[i].parent < 0) mp_render(bt->parts[i].mp, 0.0625f);
    mp_group_end();
    if (cull) glEnable(GL_CULL_FACE);
    if (!norm) glDisable(GL_NORMALIZE);
    if (!blend) glDisable(GL_BLEND);
    if (!alpha) glDisable(GL_ALPHA_TEST);
    glPopMatrix();
}

static int body_renderer(const ModEntityDef *d) {
    char full[160];
    snprintf(full, sizeof full, "%s:%s", d->mod, d->name);
    const BodyType *bt = d->own_vt == &g_vt ? type_by_name(full) : NULL;
    if (!bt) return g_prev_render_hook ? g_prev_render_hook(d) : 0;
    EntityRenderDef def;
    memset(&def, 0, sizeof def);
    def.type = xstrdup(full);
    def.do_render = body_render;
    def.shadow_size = bt->shadow;
    def.shadow_opaque = 0.6f;
    render_register(&def);
    return 1;
}

/* ================================================================== the rider's camera */
static int rider_camera(Entity *view, float partial, float *yaw, float *pitch, float *roll, double *dist) {
    Entity *v = view->riding;
    if (!is_body(v)) return 0;
    BodyState *s = state(v);
    const BodyType *bt = s->bt;
    if (!bt) return 0;
    *dist = bt->cam_dist > 0.0f ? bt->cam_dist : 4.0;
    *roll = 0.0f;
    if (!(g_options.third_person_view > 0 ? bt->follow_third : bt->follow_first)) return 1;
    /* the view turned with the whole body: the rider's look relative to the body's heading, then the body's turn */
    float q[4], hy, hp;
    q_slerp(s->prev_q, s->q, partial, q);
    q_yaw_pitch(q, &hy, &hp);
    /* look = q * Ry(-(yaw - heading)) * Rx(pitch): the rider's look in the body's frame, turned by the body */
    float qy[4], qp[4], tmp[4], look[4];
    q_from_yaw(qy, *yaw - hy);
    q_axis(qp, 1, 0, 0, *pitch * M_PI / 180.0);
    q_mul(q, qy, tmp);
    q_mul(tmp, qp, look);
    double f[3], u[3], ez[3] = {0, 0, 1}, ey[3] = {0, 1, 0};
    q_rot(look, ez, f);
    q_rot(look, ey, u);
    double a = atan2(f[0], f[2]), b = asin(f[1] < -1 ? 1 : f[1] > 1 ? -1 : -f[1]);
    double l0[3] = {cos(a), 0, -sin(a)}, u0[3] = {sin(b) * sin(a), cos(b), sin(b) * cos(a)};
    double c = atan2(-(u[0] * l0[0] + u[1] * l0[1] + u[2] * l0[2]), u[0] * u0[0] + u[1] * u0[1] + u[2] * u0[2]);
    *yaw = (float)(-a * 180.0 / M_PI);
    *pitch = (float)(b * 180.0 / M_PI);
    *roll = (float)(c * 180.0 / M_PI);
    return 1;
}

/* ================================================================== registration */
static float tnum_i(lua_State *ls, int t, const char *k, int i, float def) {
    float v = def;
    lua_getfield(ls, t, k);
    if (lua_istable(ls, -1)) { lua_rawgeti(ls, -1, i + 1); if (lua_isnumber(ls, -1)) v = (float)lua_tonumber(ls, -1); lua_pop(ls, 1); }
    lua_pop(ls, 1);
    return v;
}
static float arr_num(lua_State *ls, int t, int i) {
    lua_rawgeti(ls, t, i);
    float v = (float)lua_tonumber(ls, -1);
    lua_pop(ls, 1);
    return v;
}

/* a part's mesh into its MPart: vertices relative to the pivot (blocks), uv 0..1, normals optional; triangles or quads
 * as 1-based indices. NULL or an error message. */
static const char *mesh_part(lua_State *ls, int m, MPart *mp) {
    static char err[160];
    lua_getfield(ls, m, "vertices"); int vt = lua_gettop(ls);
    lua_getfield(ls, m, "uvs"); int ut = lua_gettop(ls);
    lua_getfield(ls, m, "normals"); int nt = lua_gettop(ls);
    lua_getfield(ls, m, "triangles"); int tt = lua_gettop(ls);
    lua_getfield(ls, m, "quads"); int qt = lua_gettop(ls);
    const char *bad = NULL;
    if (!lua_istable(ls, vt)) { bad = "a mesh has vertices = {x, y, z, ...}"; goto out; }
    int nv = (int)lua_objlen(ls, vt) / 3;
    int has_uv = lua_istable(ls, ut) && (int)lua_objlen(ls, ut) >= nv * 2;
    int has_n = lua_istable(ls, nt) && (int)lua_objlen(ls, nt) >= nv * 3;
    int ntri = lua_istable(ls, tt) ? (int)lua_objlen(ls, tt) / 3 : 0;
    int nquad = lua_istable(ls, qt) ? (int)lua_objlen(ls, qt) / 4 : 0;
    if (ntri + nquad == 0) { bad = "a mesh has triangles = {i, j, k, ...} or quads = {i, j, k, l, ...}"; goto out; }
    mp->quads = xcalloc((size_t)(ntri + nquad), sizeof *mp->quads);
    mp->quad_cap = ntri + nquad;
    if (has_n) mp->vnormals = xcalloc((size_t)(ntri + nquad) * 12, sizeof(float));
    for (int f = 0; f < ntri + nquad; f++) {
        int idx[4];
        if (f < ntri) {
            for (int k = 0; k < 3; k++) idx[k] = (int)arr_num(ls, tt, f * 3 + k + 1);
            idx[3] = idx[2];
        } else {
            for (int k = 0; k < 4; k++) idx[k] = (int)arr_num(ls, qt, (f - ntri) * 4 + k + 1);
        }
        MQuad *q = &mp->quads[f];
        for (int k = 0; k < 4; k++) {
            int i = idx[k];
            if (i < 1 || i > nv) { snprintf(err, sizeof err, "a mesh face names vertex %d of %d", i, nv); bad = err; goto out; }
            for (int j = 0; j < 3; j++) q->p[k][j] = arr_num(ls, vt, (i - 1) * 3 + j + 1) * 16.0f;
            q->uv[k][0] = has_uv ? arr_num(ls, ut, (i - 1) * 2 + 1) : 0.0f;
            q->uv[k][1] = has_uv ? arr_num(ls, ut, (i - 1) * 2 + 2) : 0.0f;
            if (has_n) for (int j = 0; j < 3; j++) mp->vnormals[(f * 4 + k) * 3 + j] = arr_num(ls, nt, (i - 1) * 3 + j + 1);
        }
        /* the face's own normal (counter-clockwise front) */
        double ax = q->p[1][0] - q->p[0][0], ay = q->p[1][1] - q->p[0][1], az = q->p[1][2] - q->p[0][2];
        double bx = q->p[2][0] - q->p[0][0], by = q->p[2][1] - q->p[0][1], bz = q->p[2][2] - q->p[0][2];
        double nx = ay * bz - az * by, ny = az * bx - ax * bz, nz = ax * by - ay * bx, len = sqrt(nx * nx + ny * ny + nz * nz);
        if (len > 1e-9) { q->n[0] = (float)(nx / len); q->n[1] = (float)(ny / len); q->n[2] = (float)(nz / len); }
        mp->quad_count++;
    }
out:
    lua_settop(ls, vt - 1);
    return bad;
}

static const char *model_def(lua_State *ls, int m, BodyType *bt) {
    static char err[200];
    const char *tex = tstr(ls, m, "texture", bt->name);
    if (strchr(tex, ':')) {
        const char *colon = strchr(tex, ':'), *path = colon + 1, *slash = strchr(path, '/');
        if (slash) snprintf(bt->texture, sizeof bt->texture, "%.*s/%.*s/%s", (int)(slash - path), path, (int)(colon - tex), tex, slash + 1);
        else snprintf(bt->texture, sizeof bt->texture, "%s", path);
    } else snprintf(bt->texture, sizeof bt->texture, "textures/%s/entity/%s.png", bt->mod, tex);
    lua_getfield(ls, m, "parts");
    int parts = lua_gettop(ls);
    if (!lua_istable(ls, parts)) { lua_pop(ls, 1); return "a model has parts = {{name, mesh}, ...}"; }
    for (int i = 1; i <= (int)lua_objlen(ls, parts); i++) {
        if (bt->nparts == MAX_PARTS) { snprintf(err, sizeof err, "a body's model has at most %d parts", MAX_PARTS); lua_settop(ls, parts - 1); return err; }
        lua_rawgeti(ls, parts, i);
        int p = lua_gettop(ls);
        BodyPart *pd = &bt->parts[bt->nparts];
        snprintf(pd->name, sizeof pd->name, "%s", tstr(ls, p, "name", ""));
        if (!pd->name[0]) { snprintf(err, sizeof err, "model part %d has no name", i); lua_settop(ls, parts - 1); return err; }
        pd->parent = -1;
        const char *parent = tstr(ls, p, "parent", "");
        for (int k = 0; parent[0] && k < bt->nparts; k++) if (!strcmp(bt->parts[k].name, parent)) pd->parent = k;
        if (parent[0] && pd->parent < 0) { snprintf(err, sizeof err, "model part %s: its parent %s is not a part before it", pd->name, parent); lua_settop(ls, parts - 1); return err; }
        for (int k = 0; k < 3; k++) { pd->rest[k] = tnum_i(ls, p, "pivot", k, 0.0f); pd->rest[3 + k] = tnum_i(ls, p, "rotation", k, 0.0f); }
        pd->mp = xcalloc(1, sizeof *pd->mp);
        pd->mp->show = 1;
        pd->mp->tex_w = pd->mp->tex_h = 1.0f;
        lua_getfield(ls, p, "mesh");
        if (lua_istable(ls, -1)) {
            const char *bad = mesh_part(ls, lua_gettop(ls), pd->mp);
            if (bad) { snprintf(err, sizeof err, "model part %s: %s", pd->name, bad); lua_settop(ls, parts - 1); return err; }
        }
        lua_pop(ls, 2);
        bt->nparts++;
    }
    for (int i = 0; i < bt->nparts; i++)
        if (bt->parts[i].parent >= 0) mp_add_child(bt->parts[bt->parts[i].parent].mp, bt->parts[i].mp);
    lua_pop(ls, 1);
    return NULL;
}

static void install(void) {
    if (g_installed) return;
    g_installed = 1;
    memset(&g_vt, 0, sizeof g_vt);
    g_vt.tick = body_tick;
    g_vt.client_tick = body_client_tick;
    g_vt.update_passenger = body_update_passenger;
    g_vt.can_fit_passenger = body_can_fit;
    g_vt.can_be_collided_with = body_collidable;
    g_vt.can_be_pushed = body_pushable;
    g_vt.solid_box = body_solid_box;
    g_vt.solid_boxes = body_solid_boxes;
    g_vt.dismount_at = body_dismount_at;
    g_vt.process_interact = body_interact;
    g_vt.attack_from = body_attack_from;
    g_vt.write_nbt = body_write;
    g_vt.read_nbt = body_read;
    g_vt.free_data = body_free;
    g_vt.get_float = body_get_float;
    mods_channel_open(BODY_CHANNEL, on_message, NULL, NULL);
    g_rw_rider_camera_hook = rider_camera;
}

/* sc.bodies.register{...} -> "mod:name" */
static int l_register(lua_State *ls) {
    if (!g_loading) return luaL_error(ls, "bodies can only be registered while the mod loads");
    luaL_checktype(ls, 1, LUA_TTABLE);
    install();
    BodyType *bt = xcalloc(1, sizeof *bt);
    snprintf(bt->mod, sizeof bt->mod, "%s", cur_mod(ls));
    snprintf(bt->name, sizeof bt->name, "%s", tstr(ls, 1, "name", ""));
    snprintf(bt->full, sizeof bt->full, "%s:%s", bt->mod, bt->name);
    bt->solid = tbool(ls, 1, "solid", 1);
    bt->collidable = tbool(ls, 1, "collidable", 1);
    bt->sync_every = (int)tnum(ls, 1, "sync_every", 1);
    bt->shadow = (float)tnum(ls, 1, "shadow", 0.0);
/* the message is built before bt goes: it may quote bt's own strings (luaL_error's text is "where" + the message) */
#define FAIL(...) do { luaL_where(ls, 1); lua_pushfstring(ls, __VA_ARGS__); lua_concat(ls, 2); free(bt); return lua_error(ls); } while (0)
    if (!bt->name[0]) FAIL("a body needs a name");
    if (type_by_name(bt->full)) FAIL("a body called %s is already registered", bt->full);
    /* boxes */
    lua_getfield(ls, 1, "boxes");
    if (lua_istable(ls, -1)) {
        for (int i = 1; i <= (int)lua_objlen(ls, -1); i++) {
            if (bt->nboxes == MAX_BOXES) { lua_pop(ls, 1); FAIL("a body has at most %d boxes", MAX_BOXES); }
            lua_rawgeti(ls, -1, i);
            if (!lua_istable(ls, -1) || lua_objlen(ls, -1) < 6) { lua_pop(ls, 2); FAIL("a box is {x0, y0, z0, x1, y1, z1}"); }
            float *b = bt->boxes[bt->nboxes++];
            for (int k = 0; k < 6; k++) b[k] = arr_num(ls, lua_gettop(ls), k + 1);
            for (int k = 0; k < 3; k++) if (b[k] > b[k + 3]) { float t = b[k]; b[k] = b[k + 3]; b[k + 3] = t; }
            lua_pop(ls, 1);
        }
    }
    lua_pop(ls, 1);
    /* seats */
    lua_getfield(ls, 1, "seats");
    if (lua_istable(ls, -1)) {
        for (int i = 1; i <= (int)lua_objlen(ls, -1) && bt->nseats < MAX_SEATS; i++) {
            lua_rawgeti(ls, -1, i);
            int st = lua_gettop(ls);
            BodySeat *s = &bt->seats[bt->nseats++];
            for (int k = 0; k < 3; k++) s->eye[k] = arr_num(ls, st, k + 1);
            lua_getfield(ls, st, "exit");
            if (lua_istable(ls, -1)) { s->has_exit = 1; for (int k = 0; k < 3; k++) s->exit[k] = arr_num(ls, lua_gettop(ls), k + 1); }
            lua_pop(ls, 2);
        }
    }
    lua_pop(ls, 1);
    /* camera */
    lua_getfield(ls, 1, "camera");
    if (lua_istable(ls, -1)) {
        int c = lua_gettop(ls);
        const char *follow = tstr(ls, c, "follow", "yaw");
        bt->follow_first = !strcmp(tstr(ls, c, "first", follow), "full");
        bt->follow_third = !strcmp(tstr(ls, c, "third", follow), "full");
        bt->cam_dist = (float)tnum(ls, c, "distance", 4.0);
    }
    lua_pop(ls, 1);
    /* controls: name -> key binding, sorted by name so both sides number them alike */
    lua_getfield(ls, 1, "controls");
    if (lua_istable(ls, -1)) {
        int ct = lua_gettop(ls);
        lua_pushnil(ls);
        while (lua_next(ls, ct)) {
            if (lua_type(ls, -2) == LUA_TSTRING && bt->ncontrols < MAX_CONTROLS) {
                const char *n = lua_tostring(ls, -2);
                int h = -1;
                if (lua_istable(ls, -1)) { lua_getfield(ls, -1, "handle"); h = lua_isnumber(ls, -1) ? (int)lua_tonumber(ls, -1) : -1; lua_pop(ls, 1); }
                else if (lua_isnumber(ls, -1)) h = (int)lua_tonumber(ls, -1);
                int at = bt->ncontrols;
                while (at > 0 && strcmp(bt->control_name[at - 1], n) > 0) {
                    memcpy(bt->control_name[at], bt->control_name[at - 1], sizeof bt->control_name[0]);
                    bt->control_handle[at] = bt->control_handle[at - 1];
                    at--;
                }
                snprintf(bt->control_name[at], sizeof bt->control_name[0], "%s", n);
                bt->control_handle[at] = h;
                bt->ncontrols++;
            }
            lua_pop(ls, 1);
        }
    }
    lua_pop(ls, 1);
    /* model */
    lua_getfield(ls, 1, "model");
    if (lua_istable(ls, -1)) {
        const char *err = model_def(ls, lua_gettop(ls), bt);
        if (err) { lua_pop(ls, 1); FAIL("%s", err); }
        lua_getfield(ls, -1, "animate");
        bt->has_animate = lua_isfunction(ls, -1);
        lua_pop(ls, 1);
    }
    lua_pop(ls, 1);
    static const char *const CBS[] = {"on_tick", "on_client_tick", "on_interact", "on_hurt"};
    int *has[] = {&bt->has_tick, &bt->has_client_tick, &bt->has_interact, &bt->has_hurt};
    for (int i = 0; i < 4; i++) {
        lua_getfield(ls, 1, CBS[i]);
        if (!lua_isnil(ls, -1) && !lua_isfunction(ls, -1)) { lua_pop(ls, 1); FAIL("%s must be a function", CBS[i]); }
        *has[i] = lua_isfunction(ls, -1);
        lua_pop(ls, 1);
    }
    /* the entity type: EntityList's, with the mod's display name, egg and tracking */
    ModEntityDef d;
    memset(&d, 0, sizeof d);
    snprintf(d.mod, sizeof d.mod, "%s", bt->mod);
    snprintf(d.name, sizeof d.name, "%s", bt->name);
    snprintf(d.display, sizeof d.display, "%s", tstr(ls, 1, "display_name", ""));
    d.width = (float)tnum(ls, 1, "width", 2.0);
    d.height = (float)tnum(ls, 1, "height", 1.5);
    d.category = CAT_MISC;
    d.egg_primary = (int)tnum(ls, 1, "egg_primary", 0);
    d.egg_secondary = (int)tnum(ls, 1, "egg_secondary", 0);
    d.track_range = (int)tnum(ls, 1, "tracking_range", 160);
    d.track_freq = 0x7FFFFFFF;   /* the vanilla tracker sends no moves: SC|body does */
    d.track_velocity = 0;
    d.own_vt = &g_vt;
    d.own_data_size = sizeof(BodyState);
    d.own_flags = ETF_BODY;
    d.own_track = body_track;
    const char *err = NULL;
    if (!mods_queue_entity(&d, &err)) FAIL("%s", err);
#undef FAIL
    g_types = xrealloc(g_types, sizeof *g_types * (size_t)(g_type_count + 1));
    g_types[g_type_count++] = bt;
    reg_get(&K_BTYPES);
    lua_createtable(ls, 0, 6);
    lua_getfield(ls, 1, "on_tick"); lua_setfield(ls, -2, "on_tick");
    lua_getfield(ls, 1, "on_client_tick"); lua_setfield(ls, -2, "on_client_tick");
    lua_getfield(ls, 1, "on_interact"); lua_setfield(ls, -2, "on_interact");
    lua_getfield(ls, 1, "on_hurt"); lua_setfield(ls, -2, "on_hurt");
    lua_getfield(ls, 1, "model");
    if (lua_istable(ls, -1)) { lua_getfield(ls, -1, "animate"); lua_remove(ls, -2); } else { lua_pop(ls, 1); lua_pushnil(ls); }
    lua_setfield(ls, -2, "animate");
    lua_setfield(ls, -2, bt->full);
    lua_pop(ls, 1);
    lua_pushstring(ls, bt->full);
    return 1;
}

/* ================================================================== the rest of sc.bodies */
static Entity *arg_body(lua_State *ls, int idx, World *w) {
    int id = (int)luaL_checknumber(ls, idx);
    Entity *e = w ? world_entity_by_id(w, id) : NULL;
    return is_body(e) ? e : NULL;
}

/* sc.bodies.spawn(type, x, y, z [, yaw [, dim]]) -> id (the server's) */
static int l_spawn(lua_State *ls) {
    const char *name = luaL_checkstring(ls, 1);
    char full[160];
    full_name(ls, name, full, sizeof full);
    const BodyType *bt = type_by_name(full);
    if (!bt) return luaL_error(ls, "no body called %s", full);
    double x = luaL_checknumber(ls, 2), y = luaL_checknumber(ls, 3), z = luaL_checknumber(ls, 4);
    float yaw = (float)luaL_optnumber(ls, 5, 0.0);
    World *w = arg_world(ls, 6);
    if (!w || w->is_remote) return luaL_error(ls, "bodies are spawned on the server");
    const EntityType *t = entity_type_by_name(full);
    if (!t) return luaL_error(ls, "%s has no entity type (did the mod load?)", full);
    Entity *e = entity_create(w, t);
    if (!e) return luaL_error(ls, "%s could not be made", full);
    entity_set_location_and_angles(e, x, y, z, yaw, 0.0f);
    BodyState *s = e->data;
    q_from_yaw(s->q, yaw);
    state(e);
    apply_pose(e, s);
    world_add_entity(w, e);
    lua_pushinteger(ls, e->id);
    return 1;
}

/* sc.bodies.get(id [, remote]) -> the body table of that side (the event's side by default), nil when none */
static int l_get(lua_State *ls) {
    int remote = lua_isboolean(ls, 2) ? lua_toboolean(ls, 2) : (g_cur_world && g_cur_world->is_remote);
    World *w = remote ? g_game.world : (g_cur_world && !g_cur_world->is_remote ? g_cur_world : world_for(0));
    Entity *e = NULL;
    if (!remote && server_is_running()) {
        int id = (int)luaL_checknumber(ls, 1);
        for (int d = -1; d <= 1 && !e; d++) {   /* the event's world first, then the vanilla three */
            World *ww = d == -1 ? w : sv_world(d);
            Entity *c = ww ? world_entity_by_id(ww, id) : NULL;
            if (is_body(c)) e = c;
        }
    } else e = arg_body(ls, 1, w);
    if (!e) { lua_pushnil(ls); return 1; }
    push_body(e);
    return 1;
}

/* sc.bodies.riding([player]) -> the body that player (the client's own without one) rides, nil when none */
static int l_riding(lua_State *ls) {
    Entity *pe;
    if (lua_isnoneornil(ls, 1)) pe = g_game.player ? &g_game.player->e : NULL;
    else { Player *p = arg_player(ls, 1, NULL); pe = p ? &p->e : NULL; }
    if (!pe || !is_body(pe->riding)) { lua_pushnil(ls); return 1; }
    push_body(pe->riding);
    lua_pushinteger(ls, 1);
    for (int i = 0; i < pe->riding->passenger_count; i++) if (pe->riding->passengers[i] == pe) { lua_pop(ls, 1); lua_pushinteger(ls, i + 1); }
    return 2;
}

/* sc.bodies.list([remote]) -> every body table of that side's worlds */
static int l_list(lua_State *ls) {
    int remote = lua_isboolean(ls, 1) ? lua_toboolean(ls, 1) : (g_cur_world && g_cur_world->is_remote);
    lua_newtable(ls);
    int n = 0;
    World *ws[64];
    int nw = 0;
    if (remote) { if (g_game.world) ws[nw++] = g_game.world; }
    else if (server_is_running())
        for (int i = 0; i < SV_MAX_WORLDS && nw < 64; i++) { if (g_server.worlds[i]) ws[nw++] = g_server.worlds[i]; }
    else if (g_game.world && !g_game.world->is_remote) ws[nw++] = g_game.world;   /* a world with no server (tests) */
    for (int k = 0; k < nw; k++)
        for (int i = 0; i < world_entity_count(ws[k]); i++) {
            Entity *e = world_entity_at(ws[k], i);
            if (!is_body(e) || e->isDead) continue;
            push_body(e);
            lua_rawseti(ls, -2, ++n);
        }
    return 1;
}

/* sc.bodies.mount(id, player [, dim]) -> true when the player got on (the server's) */
static int l_mount(lua_State *ls) {
    Player *p = arg_player(ls, 2, NULL);
    World *w = arg_world(ls, 3);
    Entity *e = arg_body(ls, 1, w);
    lua_pushboolean(ls, e && p && !e->world->is_remote && entity_start_riding(&p->e, e, 0));
    return 1;
}

/* sc.bodies.dismount(player) */
static int l_dismount(lua_State *ls) {
    Player *p = arg_player(ls, 1, NULL);
    if (p && p->e.riding) entity_dismount(&p->e);
    return 0;
}

/* sc.bodies.remove(id [, dim]): the body is gone (setDead) - its riders get off first (the server's) */
static int l_remove(lua_State *ls) {
    World *w = arg_world(ls, 2);
    Entity *e = arg_body(ls, 1, w);
    if (!e || !e->world || e->world->is_remote) { lua_pushboolean(ls, 0); return 1; }
    entity_remove_passengers(e);
    entity_set_dead(e);
    lua_pushboolean(ls, 1);
    return 1;
}

/* sc.bodies.types() -> the registered body types' names */
static int l_types(lua_State *ls) {
    lua_createtable(ls, g_type_count, 0);
    for (int i = 0; i < g_type_count; i++) { lua_pushstring(ls, g_types[i]->full); lua_rawseti(ls, -2, i + 1); }
    return 1;
}

/* sc.bodies.boxes(type) -> its boxes {{x0, y0, z0, x1, y1, z1}, ...}, and seats */
static int l_shape(lua_State *ls) {
    char full[160];
    full_name(ls, luaL_checkstring(ls, 1), full, sizeof full);
    const BodyType *bt = type_by_name(full);
    if (!bt) return luaL_error(ls, "no body called %s", full);
    lua_createtable(ls, bt->nboxes, 0);
    for (int i = 0; i < bt->nboxes; i++) {
        lua_createtable(ls, 6, 0);
        for (int k = 0; k < 6; k++) { lua_pushnumber(ls, bt->boxes[i][k]); lua_rawseti(ls, -2, k + 1); }
        lua_rawseti(ls, -2, i + 1);
    }
    lua_createtable(ls, bt->nseats, 0);
    for (int i = 0; i < bt->nseats; i++) {
        lua_createtable(ls, 3, 0);
        for (int k = 0; k < 3; k++) { lua_pushnumber(ls, bt->seats[i].eye[k]); lua_rawseti(ls, -2, k + 1); }
        lua_rawseti(ls, -2, i + 1);
    }
    return 2;
}

/* ================================================================== world queries for a physics step */
static void arg_box(lua_State *ls, AABB *b) {
    b->minX = luaL_checknumber(ls, 1); b->minY = luaL_checknumber(ls, 2); b->minZ = luaL_checknumber(ls, 3);
    b->maxX = luaL_checknumber(ls, 4); b->maxY = luaL_checknumber(ls, 5); b->maxZ = luaL_checknumber(ls, 6);
    if (b->minX > b->maxX) { double t = b->minX; b->minX = b->maxX; b->maxX = t; }
    if (b->minY > b->maxY) { double t = b->minY; b->minY = b->maxY; b->maxY = t; }
    if (b->minZ > b->maxZ) { double t = b->minZ; b->minZ = b->maxZ; b->maxZ = t; }
    if ((b->maxX - b->minX) * (b->maxY - b->minY) * (b->maxZ - b->minZ) > 262144.0)
        luaL_error(ls, "a query box is at most 64 x 64 x 64 blocks");
}

/* a whole block's box (stone, dirt, planks) at x y z */
static int unit_box(const AABB *b, int *x, int *y, int *z) {
    double fx = floor(b->minX), fy = floor(b->minY), fz = floor(b->minZ);
    if (b->minX != fx || b->minY != fy || b->minZ != fz || b->maxX != fx + 1 || b->maxY != fy + 1 || b->maxZ != fz + 1) return 0;
    *x = (int)fx; *y = (int)fy; *z = (int)fz;
    return 1;
}

/* sc.world.collision_boxes(x0, y0, z0, x1, y1, z1, out [, dim]) -> n: the blocks' collision boxes meeting the box
 * (World.getCollisionBoxes with no entity: blocks and the world border, no entities), eight numbers each from out[1]:
 * min x y z, max x y z, the slipperiness of the block it belongs to (Block.slipperiness: 0.6 for most, 0.8 slime,
 * 0.98 ice) and the faces of a whole block's box that another whole block covers (1 down, 2 up, 4 north, 8 south,
 * 16 west, 32 east), which a contact against a flat run of blocks must not push along */
static int l_collision_boxes(lua_State *ls) {
    AABB a;
    arg_box(ls, &a);
    luaL_checktype(ls, 7, LUA_TTABLE);
    World *w = arg_world(ls, 8);
    if (!w) return luaL_error(ls, "no world");
    BoxList list = {0};
    world_get_collision_boxes(w, NULL, a, &list);
    static const int D[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
    for (int i = 0; i < list.count; i++) {
        const AABB *b = &list.boxes[i];
        int bx, by, bz, mask = 0;
        double slip = 0.6;
        if (unit_box(b, &bx, &by, &bz)) {
            slip = bs_block(world_get_state(w, bx, by, bz))->slipperiness;
            for (int f = 0; f < 6; f++) {
                int ny = by + D[f][1];
                if (ny < 0 || ny > 255) continue;
                if (blk_full_cube(world_get_state(w, bx + D[f][0], ny, bz + D[f][2]))) mask |= 1 << f;
            }
        } else {
            slip = bs_block(world_get_state(w, floor_i((b->minX + b->maxX) * 0.5), floor_i(b->minY + 1e-4),
                                            floor_i((b->minZ + b->maxZ) * 0.5)))->slipperiness;
        }
        double v[8] = {b->minX, b->minY, b->minZ, b->maxX, b->maxY, b->maxZ, slip, mask};
        for (int k = 0; k < 8; k++) { lua_pushnumber(ls, v[k]); lua_rawseti(ls, 7, i * 8 + k + 1); }
    }
    free(list.boxes);
    lua_pushinteger(ls, list.count);
    return 1;
}

/* sc.world.liquids(x0, y0, z0, x1, y1, z1, out [, dim]) -> n: the liquid blocks in the box, five numbers each: x, y, z
 * of the block, the height of its surface (y + 0..1) and 1 for water, 2 for lava */
static int l_liquids(lua_State *ls) {
    AABB a;
    arg_box(ls, &a);
    luaL_checktype(ls, 7, LUA_TTABLE);
    World *w = arg_world(ls, 8);
    int n = 0;
    int x0 = (int)floor(a.minX), x1 = (int)floor(a.maxX), y0 = (int)floor(a.minY), y1 = (int)floor(a.maxY);
    int z0 = (int)floor(a.minZ), z1 = (int)floor(a.maxZ);
    if (y0 < 0) y0 = 0;
    if (y1 > 255) y1 = 255;
    for (int x = x0; x <= x1; x++)
        for (int z = z0; z <= z1; z++)
            for (int y = y0; y <= y1; y++) {
                BState s = world_get_state(w, x, y, z);
                const Material *m = blk_material(s);
                if (!m || !m->liquid) continue;
                int kind = m == &MAT_LAVA ? 2 : 1;
                int id = 0, meta = block_state_to_legacy(s, &id);
                double top = y + 1.0;
                BState above = world_get_state(w, x, y + 1, z);
                if (blk_material(above) != m) top = y + 1.0 - liquid_height_percent(meta);
                double v[5] = {x, y, z, top, kind};
                for (int k = 0; k < 5; k++) { lua_pushnumber(ls, v[k]); lua_rawseti(ls, 7, n * 5 + k + 1); }
                n++;
            }
    lua_pushinteger(ls, n);
    return 1;
}

typedef struct { int except; } EbCtx;
static int eb_filter(Entity *e, void *ctx) {
    const EbCtx *c = ctx;
    if (e->isDead || e->id == c->except) return 0;
    if (e->riding) return 0;   /* a rider goes where its vehicle does: that one is what is met */
    if (e->kind == ENT_PLAYER && e->player && entity_is_spectator(e)) return 0;
    return e->kind == ENT_PLAYER || e->lv || is_body(e) || e->kind == ENT_VEHICLE;
}

/* sc.world.entity_boxes(x0, y0, z0, x1, y1, z1, out [, except_id [, dim]]) -> n: the players, mobs, vehicles and
 * bodies in the box (not except, nor anything riding: its vehicle is what is met), ten numbers each: id, min x y z, max x y z, and the motion in
 * m/s; and out.kind[i] ("player", "living", "body", "vehicle") */
static int l_entity_boxes(lua_State *ls) {
    AABB a;
    arg_box(ls, &a);
    luaL_checktype(ls, 7, LUA_TTABLE);
    EbCtx c = {(int)luaL_optnumber(ls, 8, -1)};
    World *w = arg_world(ls, 9);
    Entity *local[64];
    int n = world_entities_in_aabb(w, NULL, a, eb_filter, &c, local, 64);
    lua_getfield(ls, 7, "kind");
    if (!lua_istable(ls, -1)) { lua_pop(ls, 1); lua_newtable(ls); lua_pushvalue(ls, -1); lua_setfield(ls, 7, "kind"); }
    int kt = lua_gettop(ls);
    for (int i = 0; i < n; i++) {
        Entity *e = local[i];
        double v[10] = {e->id, e->bb.minX, e->bb.minY, e->bb.minZ, e->bb.maxX, e->bb.maxY, e->bb.maxZ,
                        e->motionX * 20.0, e->motionY * 20.0, e->motionZ * 20.0};
        for (int k = 0; k < 10; k++) { lua_pushnumber(ls, v[k]); lua_rawseti(ls, 7, i * 10 + k + 1); }
        lua_pushstring(ls, e->kind == ENT_PLAYER ? "player" : is_body(e) ? "body" : e->lv ? "living" : "vehicle");
        lua_rawseti(ls, kt, i + 1);
    }
    lua_pop(ls, 1);
    lua_pushinteger(ls, n);
    return 1;
}

/* sc.entities.push(id, vx, vy, vz [, dim]): adds to an entity's motion (m/s), as a knock does; a player's client
 * hears of it (velocityChanged) */
static int l_push(lua_State *ls) {
    World *w = arg_world(ls, 5);
    int id = (int)luaL_checknumber(ls, 1);
    Entity *e = w ? world_entity_by_id(w, id) : NULL;
    if (!e) return luaL_error(ls, "no entity %d", id);
    entity_add_velocity(e, luaL_checknumber(ls, 2) / 20.0, luaL_checknumber(ls, 3) / 20.0, luaL_checknumber(ls, 4) / 20.0);
    e->velocity_changed = 1;
    return 0;
}

/* ================================================================== the Lua half: sc.physics */
#include "mod_lua_body_lua.inc"   /* MOD_LUA_BODY_LUA */

static const char *pieces_read(lua_State *ls, void *ud, size_t *size) {
    const char *const **p = ud;
    (void)ls;
    if (!**p) { *size = 0; return NULL; }
    *size = strlen(**p);
    return *(*p)++;
}

void modlua_body_open(void) {
    static const luaL_Reg BODIES[] = {
        {"register", l_register}, {"spawn", l_spawn}, {"get", l_get}, {"riding", l_riding}, {"list", l_list},
        {"mount", l_mount}, {"dismount", l_dismount}, {"remove", l_remove}, {"types", l_types}, {"shape", l_shape}, {NULL, NULL}};
    lua_newtable(L); reg_set(&K_BTYPES);
    lua_newtable(L); reg_set(&K_SBODY);
    lua_newtable(L); reg_set(&K_CBODY);
    lua_getglobal(L, "sc");
    lua_newtable(L);
    set_fns(L, BODIES);
    lua_setfield(L, -2, "bodies");
    lua_getfield(L, -1, "world");
    lua_pushcfunction(L, l_collision_boxes); lua_setfield(L, -2, "collision_boxes");
    lua_pushcfunction(L, l_liquids); lua_setfield(L, -2, "liquids");
    lua_pushcfunction(L, l_entity_boxes); lua_setfield(L, -2, "entity_boxes");
    lua_pop(L, 1);
    lua_getfield(L, -1, "entities");
    lua_pushcfunction(L, l_push); lua_setfield(L, -2, "push");
    lua_pop(L, 1);
    /* sc.physics: mod_lua_body.lua(sc) returns the library */
    const char *const *src = MOD_LUA_BODY_LUA;
    if (lua_load(L, pieces_read, (void *)&src, "=mod_lua_body.lua") != 0) {
        log_warn("mods: mod_lua_body.lua: %s", lua_tostring(L, -1));
        lua_pop(L, 2);
        return;
    }
    lua_pushvalue(L, -2);
    if (lua_pcall(L, 1, 1, 0) != 0) {
        log_warn("mods: mod_lua_body.lua: %s", lua_tostring(L, -1));
        lua_pop(L, 2);
        return;
    }
    lua_setfield(L, -2, "physics");
    lua_pop(L, 1);
    g_prev_render_hook = g_mods_entity_render_hook;
    g_mods_entity_render_hook = body_renderer;
}

void modlua_body_lifecycle(const char *phase) {
    if (strcmp(phase, "ready")) return;
    for (int i = 0; i < g_type_count; i++) g_types[i]->etype = entity_type_by_name(g_types[i]->full);
}

void modlua_body_close(void) {
    for (int i = 0; i < g_type_count; i++) free(g_types[i]);   /* (the parts' MParts stay: a renderer may hold them) */
    free(g_types);
    g_types = NULL;
    g_type_count = 0;
    if (g_installed) g_rw_rider_camera_hook = NULL;
    g_installed = 0;
    if (g_mods_entity_render_hook == body_renderer) g_mods_entity_render_hook = g_prev_render_hook;
    g_prev_render_hook = NULL;
}

#endif /* SC_HAVE_LUA */
