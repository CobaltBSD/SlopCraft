/* test_portal.c - the seamless portals and gravity regions of portal.h (portal.c, mod_lua_portal.c), with the engine
 * linked whole: the transform and its inverse; a player walked through a turned, scaled portal on a client world
 * (entity_move's crossing) with nothing it carries jumping - eye, look, motion and the interpolation the frame draws;
 * the server, handed that client's packet, checking the move on the near side and ending exactly where the client
 * is (the two agree); an entity the server moved carried through on a client; the SC|portal message and the save
 * (data/slopcraft_portals.dat) read back as what was written; gravity regions pulling up and down; and the Lua API
 * (tests/portal/ptest) with the portal_cross event, and the example mod docs/examples/mods/noneuclid building its
 * rooms. And without a portal: no hook in place, no file written. A portal into another dimension: what the set, the
 * save and the message keep of it, and who crosses it (test_cross); the walk through, in the game with the server's
 * three worlds, is tests/portal/cross.txt (tests/run.sh runs it after this).
 *
 * World: flat_test (tests/testworlds.h), opened read-only twice - one copy plays the client, one the server - with a
 * stone platform laid at y 200; the save round trip writes only under build/tmp/portaltest.
 *
 * Usage: test_portal [root]   (sh tests/run.sh portal, which runs it from build/ with root "..") */
#ifndef SC_HAVE_LUA
#define SC_HAVE_LUA 1
#endif
#include "../src/entity_internal.h"
#include "../src/assets.h"
#include "../src/commands.h"
#include "../src/item.h"
#include "../src/mods.h"
#include "../src/player.h"
#include "../src/portal.h"
#include "../src/server.h"
#include "../src/world.h"
#include "testworlds.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

void blocks_init(void);
extern int (*g_mods_command_hook)(const char *name, const char *sender, struct Entity *who, struct World *w, int perm,
                                  int argc, char **argv, void (*reply)(void *ctx, const char *text), void *ctx);

static int passes, fails;
#define CHECK(cond, ...) do { \
        if (cond) passes++; \
        else { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } \
    } while (0)
#define NEAR(a, b, tol) (fabs((double)(a) - (double)(b)) <= (tol))

static double dist3(const double *a, const double *b) {
    return sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
}

/* ------------------------------------------------------------------ files */

static void rm_tree_cb(void *ctx, const char *name, int is_dir);
static void rm_tree(const char *path) {
    dir_list(path, rm_tree_cb, (void *)path);
    remove(path);
    rmdir(path);
}
static void rm_tree_cb(void *ctx, const char *name, int is_dir) {
    char p[1400];
    snprintf(p, sizeof p, "%s/%s", (const char *)ctx, name);
    if (is_dir) rm_tree(p);
    else remove(p);
}
typedef struct { const char *src, *dst; } CopyCtx;
static void copy_tree(const char *src, const char *dst);
static void copy_cb(void *ctx, const char *name, int is_dir) {
    const CopyCtx *c = ctx;
    char s[1400], d[1400];
    snprintf(s, sizeof s, "%s/%s", c->src, name);
    snprintf(d, sizeof d, "%s/%s", c->dst, name);
    if (is_dir) { copy_tree(s, d); return; }
    size_t len = 0;
    uint8_t *data = file_read(s, &len);
    if (!data || !file_write(d, data, len)) { printf("FAIL could not copy %s\n", s); fails++; }
    free(data);
}
static void copy_tree(const char *src, const char *dst) {
    CopyCtx c = {src, dst};
    dir_create_all(dst);
    dir_list(src, copy_cb, &c);
}

/* ------------------------------------------------------------------ the portal used throughout */

/* in through a doorway at x = 20 facing west (walking east into it), out of one at (40.5, 202, 30) facing north
 * (walking north out of it): a quarter turn, and twice the size on the far side */
static Portal turned_portal(double scale) {
    Portal p;
    memset(&p, 0, sizeof p);
    double o[3] = {20.0, 202.0, 8.5}, n[3] = {-1, 0, 0}, up[3] = {0, 1, 0};
    double o2[3] = {40.5, 202.0, 30.0}, n2[3] = {0, 0, -1};
    portal_frame_make(&p.in, o, n, up);
    portal_frame_make(&p.out, o2, n2, up);
    p.hw = 0.5 * 3; p.hh = 1.0 * 2;
    p.scale = scale;
    p.flags = PORTAL_DEFAULT;
    p.depth = 3;
    p.tint[3] = 1.0f;
    snprintf(p.tag, sizeof p.tag, "turned");
    return p;
}

static void test_maths(void) {
    Portal p = turned_portal(2.0);
    portal_compute(&p);
    double a[3] = {19.0, 202.5, 9.0}, b[3], c[3];
    portal_point(&p, a, b);
    portal_point_inv(&p, b, c);
    CHECK(dist3(a, c) < 1e-9, "T^-1(T(x)) = x");
    double ctr[3];
    portal_point(&p, p.in.o, ctr);
    CHECK(dist3(ctr, p.out.o) < 1e-9, "the entrance's centre goes to the exit's");
    double d[3] = {1, 0, 0}, e[3];
    portal_dir(&p, d, e);
    CHECK(NEAR(e[0], 0, 1e-9) && NEAR(e[1], 0, 1e-9) && NEAR(e[2], -2, 1e-9), "east in, north out, twice as far: %f %f %f", e[0], e[1], e[2]);
    double front[3] = {19.0, 202.0, 8.5}, back[3] = {21.0, 202.0, 8.5}, aside[3] = {19.0, 202.0, 12.5}, aside2[3] = {21.0, 202.0, 12.5};
    CHECK(NEAR(portal_segment_cross(&p, front, back), 0.5, 1e-12), "a segment through it");
    CHECK(portal_segment_cross(&p, back, front) < 0.0, "one-sided");
    CHECK(portal_segment_cross(&p, aside, aside2) < 0.0, "past its edge");
    /* a mirror reflects in its own plane and is its own inverse */
    Portal m = turned_portal(1.0);
    m.flags |= PORTAL_MIRROR;
    portal_compute(&m);
    double q[3] = {18.0, 203.0, 9.0}, r[3], s[3];
    portal_point(&m, q, r);
    portal_point(&m, r, s);
    CHECK(NEAR(r[0], 22.0, 1e-9) && NEAR(r[1], 203.0, 1e-9) && NEAR(r[2], 9.0, 1e-9) && dist3(q, s) < 1e-9, "mirror");
    float yaw = -90.0f, pitch = 10.0f;   /* looking east, a little down: through the quarter turn, north */
    portal_look(&p, 0, &yaw, &pitch);
    CHECK(NEAR(fmod(yaw + 720.0, 360.0), 180.0, 1e-3) && NEAR(pitch, 10.0, 1e-3), "the look turns with it: %f %f", yaw, pitch);
}

/* ------------------------------------------------------------------ crossing */

static Player *walker(World *w, double x, double z) {
    Player *p = player_create(w);
    player_set_game_type(p, 0);
    entity_set_position(&p->e, x, 201.0, z);
    p->e.prevPosX = p->e.lastTickPosX = p->e.posX;
    p->e.prevPosY = p->e.lastTickPosY = p->e.posY;
    p->e.prevPosZ = p->e.lastTickPosZ = p->e.posZ;
    p->e.rotationYaw = p->e.prevRotationYaw = -90.0f;   /* east */
    p->e.rotationYawHead = p->e.prevRotationYawHead = -90.0f;
    return p;
}

static void eye(const Entity *e, double *v) { v[0] = e->posX; v[1] = e->posY + entity_get_eye_height(e); v[2] = e->posZ; }
static void last_eye(const Entity *e, double *v) { v[0] = e->lastTickPosX; v[1] = e->lastTickPosY + entity_get_eye_height(e); v[2] = e->lastTickPosZ; }

/* A player walked east into the turned portal on the client (cw), one tick at a time; then the server (sw) handed
 * each of the client's positions as its move packets. */
static void test_crossing(World *cw, World *sw) {
    Portal def = turned_portal(1.0);
    int sid = portal_add(sw, &def);
    portal_touch(sw);
    CHECK(sid > 0 && g_portal_hooks_on, "a portal installs the hooks");
    /* the client's copy, as SC|portal brings it */
    size_t len;
    uint8_t *msg = portal_encode(sw->portals, sw->dimension, &len);
    CHECK(portal_decode(cw, msg, len) == 1, "the message reads");
    CHECK(cw->portals && cw->portals->n == 1, "the client has the portal");
    const Portal *cp = portal_find(cw, sid), *sp_ = portal_find(sw, sid);
    CHECK(cp && sp_ && memcmp(cp->a, sp_->a, sizeof cp->a) == 0 && memcmp(cp->t, sp_->t, sizeof cp->t) == 0,
          "the client's transform is the server's, bit for bit");
    uint8_t *bad = xmalloc(len);
    memcpy(bad, msg, len);
    CHECK(portal_decode(NULL, bad, len / 2) == 0, "a cut message is refused");
    free(bad);
    free(msg);

    int was = cw->is_remote;
    cw->is_remote = 1;
    Player *p = walker(cw, 16.5, 8.5);
    Entity *e = &p->e;
    double prev_eye[3], step = 0.0, crossed_at = -1;
    float yaw_before = e->rotationYaw;
    double pos_log[80][3];
    float yaw_log[80], pitch_log[80];
    int n = 0;
    eye(e, prev_eye);
    for (int t = 0; t < 40 && n < 80; t++) {
        p->input.move_forward = 1.0f;
        p->input.move_strafe = 0.0f;
        double before[3], mot[3] = {e->motionX, e->motionY, e->motionZ};
        eye(e, before);
        float y0 = e->rotationYaw;
        player_tick(p);
        double now[3];
        eye(e, now);
        pos_log[n][0] = e->posX; pos_log[n][1] = e->posY; pos_log[n][2] = e->posZ;
        yaw_log[n] = e->rotationYaw; pitch_log[n] = e->rotationPitch;
        n++;
        if (crossed_at < 0 && now[0] > 30.0) {
            crossed_at = t;
            /* the step it made, taken back through the portal, is a step like the others */
            const Portal *q = portal_find(cw, sid);
            double back[3];
            portal_point_inv(q, now, back);
            double moved = dist3(before, back);
            CHECK(NEAR(moved, step, 0.02), "the crossing step %.4f is a walking step (%.4f)", moved, step);
            CHECK(back[0] > 20.0 - 1e-9 && before[0] < 20.0, "it went through the entrance");
            /* the frame interpolates from lastTickPos: carried too, so the drawn eye never jumps */
            double le[3], lb[3];
            last_eye(e, le);
            portal_point_inv(q, le, lb);
            CHECK(dist3(lb, before) < 1e-9, "lastTickPos carried through with it");
            CHECK(NEAR(fmod(e->rotationYaw + 720.0, 360.0), 180.0, 1e-3) && NEAR(fabs(e->rotationYaw - y0), 90.0, 1e-3),
                  "the look turned a quarter, east to north, the short way: %f -> %f", y0, e->rotationYaw);
            CHECK(NEAR(e->prevRotationYaw - e->rotationYaw, 0.0, 1e-3), "and the look it is drawn from with it");
            double dm[3];
            portal_dir(q, mot, dm);
            CHECK(fabs(e->motionZ) > fabs(e->motionX) && e->motionZ < 0.0, "the motion turned north: %f %f", e->motionX, e->motionZ);
            (void)dm;
        } else if (crossed_at < 0) {
            step = dist3(before, now);
        }
        memcpy(prev_eye, now, sizeof prev_eye);
    }
    (void)yaw_before;
    CHECK(crossed_at >= 0, "the player went through (at %.4f %.4f)", e->posX, e->posZ);
    CHECK(e->posZ < 28.0 && NEAR(e->posX, 40.5, 0.3), "and kept walking north out of the exit: %f %f", e->posX, e->posZ);
    cw->is_remote = was;

    /* the server: the same walk, each client position a packet. The packet that crossed is checked on the near side
     * and lands where the client said; nothing else moves it */
    Player *sp_player = walker(sw, 16.5, 8.5);
    ServerPlayer *sp = xcalloc(1, sizeof *sp);
    sp->p = sp_player;
    sp->last_good[0] = sp->first_good[0] = sp_player->e.posX;
    sp->last_good[1] = sp->first_good[1] = sp_player->e.posY;
    sp->last_good[2] = sp->first_good[2] = sp_player->e.posZ;
    int crossings = 0;
    for (int k = 0; k < n; k++) {
        double x = pos_log[k][0], y = pos_log[k][1], z = pos_log[k][2];
        float yaw = yaw_log[k], pitch = pitch_log[k];
        int id = g_portal_player_packet_hook(sp, &x, &y, &z, &yaw, &pitch);
        if (id) {
            crossings++;
            CHECK(id == sid, "the server found the portal");
            CHECK(x < 20.5 && fabs(x - sp->last_good[0]) < 1.0, "the move is checked on the near side: %f", x);
            CHECK(NEAR(yaw, -90.0, 1e-3), "with the look it had there: %f", yaw);
        }
        /* NetHandlerPlayServer's move, without the checks: to the (possibly rewritten) position */
        entity_set_position(&sp_player->e, x, y, z);
        sp_player->e.rotationYaw = yaw;
        sp_player->e.rotationPitch = pitch;
        sp->last_good[0] = x; sp->last_good[1] = y; sp->last_good[2] = z;
        if (id) g_portal_player_moved_hook(sp, id);
        double ce[3] = {pos_log[k][0], pos_log[k][1], pos_log[k][2]}, se[3] = {sp_player->e.posX, sp_player->e.posY, sp_player->e.posZ};
        if (dist3(ce, se) > 1e-9) { CHECK(0, "server and client disagree at packet %d: %f %f %f / %f %f %f", k, ce[0], ce[1], ce[2], se[0], se[1], se[2]); break; }
    }
    CHECK(crossings == 1, "the server carried its player through once (%d)", crossings);
    CHECK(NEAR(sp_player->e.rotationYaw, yaw_log[n - 1], 1e-4), "and looks where the client looks");
    free(sp);

    /* an entity the server moved through: the client's copy is carried before it is put there */
    Entity *it = entity_create(cw, entity_type_by_name("item"));
    if (it) {
        it->item = stack_make(item_by_name("stick")->id, 1, 0);
        entity_set_position(it, 19.6, 201.0, 8.5);
        it->prevPosX = it->lastTickPosX = it->posX; it->prevPosY = it->lastTickPosY = it->posY; it->prevPosZ = it->lastTickPosZ = it->posZ;
        double sx[3] = {19.6 + 1.0, 201.0 + it->height * 0.5, 8.5}, out[3];
        portal_point(portal_find(cw, sid), sx, out);
        cw->is_remote = 1;
        g_portal_remote_move_hook(it, out[0], out[1] - it->height * 0.5, out[2]);
        cw->is_remote = was;
        double now[3] = {it->posX, it->posY + it->height * 0.5, it->posZ}, then[3];
        portal_point(portal_find(cw, sid), (double[3]){19.6, 201.0 + it->height * 0.5, 8.5}, then);
        CHECK(dist3(now, then) < 1e-9, "the client's copy of an item went through where the server's did");
    }
    portal_remove(sw, sid);
    portal_remove(cw, sid);
}

/* ------------------------------------------------------------------ the save and the message */

static int same_portal(const Portal *a, const Portal *b) {
    for (int k = 0; k < 3; k++)
        if (!NEAR(a->in.o[k], b->in.o[k], 1e-12) || !NEAR(a->in.n[k], b->in.n[k], 1e-12) || !NEAR(a->in.u[k], b->in.u[k], 1e-12) ||
            !NEAR(a->out.o[k], b->out.o[k], 1e-12) || !NEAR(a->out.n[k], b->out.n[k], 1e-12))
            return 0;
    return a->id == b->id && a->link == b->link && a->flags == b->flags && a->depth == b->depth && a->hw == b->hw &&
           a->hh == b->hh && a->scale == b->scale && !strcmp(a->tag, b->tag) && a->tint[1] == b->tint[1];
}

static void test_persistence(const char *root) {
    char dir[1200], file[1300];
    snprintf(dir, sizeof dir, "%s/build/tmp/portaltest/world", root);
    rm_tree(dir);
    dir_create_all(dir);
    World *a = xcalloc(1, sizeof *a), *b = xcalloc(1, sizeof *b);
    snprintf(a->dir, sizeof a->dir, "%s", dir);
    snprintf(b->dir, sizeof b->dir, "%s", dir);
    a->dimension = b->dimension = -1;
    portal_save(a);
    snprintf(file, sizeof file, "%s/DIM-1/data/slopcraft_portals.dat", dir);
    CHECK(!file_exists(file), "a world with no portal writes nothing");
    Portal p = turned_portal(1.5);
    p.tint[1] = 0.5f;
    int id = portal_add(a, &p);
    Portal q = turned_portal(1.0);
    q.in = p.out; q.out = p.in; q.link = id;
    int id2 = portal_add(a, &q);
    portal_find(a, id)->link = id2;
    GravRegion g;
    memset(&g, 0, sizeof g);
    g.min[0] = 1; g.min[1] = 2; g.min[2] = 3; g.max[0] = 4; g.max[1] = 5; g.max[2] = 6;
    g.gravity = -0.5; g.roll = 90.0f;
    snprintf(g.tag, sizeof g.tag, "r");
    int rid = portal_region_add(a, &g);
    portal_touch(a);
    portal_save(a);
    CHECK(file_exists(file), "saved beside the dimension's data: %s", file);
    CHECK(!a->portals->dirty, "and marked clean");
    portal_load(b);
    CHECK(b->portals && b->portals->n == 2 && b->portals->ng == 1, "read back: %d portals, %d regions",
          b->portals ? b->portals->n : -1, b->portals ? b->portals->ng : -1);
    if (b->portals && b->portals->n == 2) {
        CHECK(same_portal(portal_find(a, id), portal_find(b, id)) && same_portal(portal_find(a, id2), portal_find(b, id2)),
              "the portals are what was saved");
        const GravRegion *gb = portal_region_find(b, rid);
        CHECK(gb && gb->gravity == -0.5 && gb->roll == 90.0f && gb->max[2] == 6.0 && !strcmp(gb->tag, "r"), "and the region");
        int nid = portal_add(b, &p);
        CHECK(nid > id2 && nid > rid, "new ids carry on past the saved ones (%d)", nid);
    }
    /* the message the clients get says the same */
    size_t len;
    uint8_t *msg = portal_encode(a->portals, -1, &len);
    World *c = xcalloc(1, sizeof *c);
    c->dimension = -1;
    c->is_remote = 1;
    CHECK(portal_decode(c, msg, len) == 1 && c->portals->n == 2 && same_portal(portal_find(a, id), portal_find(c, id)),
          "SC|portal brings the same portals");
    c->dimension = 0;
    CHECK(portal_decode(c, msg, len) == 0, "and is refused by another dimension's world");
    free(msg);
    portal_world_free(a);
    portal_world_free(b);
    portal_world_free(c);
    free(a); free(b); free(c);
}

/* ------------------------------------------------------------------ gravity */

static void test_gravity(World *w) {
    GravRegion g;
    memset(&g, 0, sizeof g);
    g.min[0] = 50; g.min[1] = 201; g.min[2] = 0; g.max[0] = 60; g.max[1] = 206; g.max[2] = 16;
    g.gravity = -1.0; g.roll = NAN;
    int id = portal_region_add(w, &g);
    portal_touch(w);
    BState stone = block_by_name("stone")->default_state;
    for (int x = 50; x < 60; x++) for (int z = 0; z < 16; z++) world_set_state(w, x, 206, z, stone, 2);
    Player *p = walker(w, 55.5, 8.5);
    for (int t = 0; t < 30; t++) { p->input.move_forward = 0.0f; player_tick(p); }
    CHECK(NEAR(p->e.bb.maxY, 206.0, 1e-6), "upside down it falls onto the ceiling: %f", p->e.bb.maxY);
    CHECK(p->e.onGround, "and stands there");
    CHECK(portal_roll_at(w, 55.5, 203.0, 8.5) == 180.0f && portal_roll_at(w, 45.5, 203.0, 8.5) == 0.0f, "rolled over inside only");
    p->input.jump = 1;
    player_tick(p);
    p->input.jump = 0;
    CHECK(p->e.motionY < 0.0, "a jump goes down, away from the ceiling: %f", p->e.motionY);
    portal_region_find(w, id)->gravity = 0.0;
    Player *q = walker(w, 55.5, 8.5);
    entity_set_position(&q->e, 55.5, 203.0, 8.5);
    q->e.motionY = 0.0;
    for (int t = 0; t < 20; t++) player_tick(q);
    CHECK(NEAR(q->e.posY, 203.0, 1e-9), "no gravity, no fall: %f", q->e.posY);
    portal_region_remove(w, id);
}

/* ------------------------------------------------------------------ into another dimension */

static int g_transits, g_transit_id, g_transit_dim;
static void transit_probe(const Portal *p, int dim) { g_transits++; g_transit_id = p->id; g_transit_dim = dim; }

/* A portal whose exit is in another dimension's world: kept as one by the set, the save and the message (whose
 * extension comes after everything a reader from before it reads); not crossed by a client on its own - the client's
 * player walks on and the renderer is told - and found by the server in the packet that passed the entrance, which
 * is checked as it stands. The world change itself needs a server with its worlds: tests/portal/cross.txt, in the
 * game. */
static void test_cross(World *cw, World *sw) {
    Portal def = turned_portal(1.0);
    def.cross = 1; def.out_dim = -1; def.link = 7;
    int sid = portal_add(sw, &def);
    Portal same = turned_portal(1.0);
    same.cross = 1; same.out_dim = sw->dimension;
    same.in.o[2] = 30.5;
    int nid = portal_add(sw, &same);
    portal_touch(sw);
    Portal *sp_ = portal_find(sw, sid);
    CHECK(sp_ && sp_->cross && sp_->out_dim == -1 && sp_->link == 7, "a portal into dimension -1 stays one");
    CHECK(portal_find(sw, nid) && !portal_find(sw, nid)->cross && portal_find(sw, nid)->out_dim == sw->dimension,
          "an exit in the portal's own dimension is an ordinary portal");
    /* a link into another dimension names a portal of that world: removing this world's portal 7 leaves it */
    Portal seven = turned_portal(1.0);
    seven.id = 7; seven.in.o[2] = 40.5;
    CHECK(portal_add(sw, &seven) == 7 && portal_remove(sw, 7) && portal_find(sw, sid)->link == 7,
          "another world's portal 7 is not this world's");

    /* the message: format 1 as it was, then the extension */
    size_t len0, len1, len2;
    sp_ = portal_find(sw, sid);
    sp_->cross = 0;
    uint8_t *m0 = portal_encode(sw->portals, sw->dimension, &len0);
    sp_->cross = 1;
    uint8_t *m1 = portal_encode(sw->portals, sw->dimension, &len1);
    CHECK(len1 == len0 + 7 && !memcmp(m0, m1, len0), "the extension follows the message as it always was (%u, %u bytes)",
          (unsigned)len0, (unsigned)len1);
    PortalIncoming inc;
    memset(&inc, 0, sizeof inc);
    inc.id = 5; inc.src_dim = -1; inc.out = def.in; inc.hw = 0.5; inc.hh = 1.0; inc.scale = 2.0;
    uint8_t *m2 = portal_encode_incoming(sw->portals, sw->dimension, &inc, 1, &len2);
    CHECK(portal_decode(cw, m2, len2) == 1, "the message with its extension reads");
    const Portal *cp = portal_find(cw, sid);
    CHECK(cp && cp->cross && cp->out_dim == -1 && !portal_find(cw, nid)->cross, "the client knows which portal leaves its world");
    const PortalSet *cs = cw->portals;
    CHECK(cs->ninc == 1 && cs->inc[0].id == 5 && cs->inc[0].src_dim == -1 && cs->inc[0].hh == 1.0 && cs->inc[0].scale == 2.0 &&
          dist3(cs->inc[0].out.o, def.in.o) < 1e-12 && dist3(cs->inc[0].out.n, def.in.n) < 1e-12,
          "and the exits here of portals elsewhere (%d)", cs->ninc);
    CHECK(portal_decode(NULL, m2, len2 - 5) == 0, "a cut extension is refused");
    CHECK(portal_decode(cw, m0, len0) == 1 && cw->portals->ninc == 0 && !portal_find(cw, sid)->cross,
          "a message without the extension: no crossing of worlds, no exits");
    CHECK(portal_decode(cw, m1, len1) == 1 && portal_find(cw, sid)->cross, "and with it again");
    free(m0); free(m1); free(m2);

    /* the save */
    Nbt *n = portal_to_nbt(sw->portals);
    World *t = xcalloc(1, sizeof *t);
    t->dimension = sw->dimension;
    portal_from_nbt(t, n);
    nbt_free(n);
    CHECK(portal_find(t, sid) && portal_find(t, sid)->cross && portal_find(t, sid)->out_dim == -1 &&
          portal_find(t, sid)->link == 7 && portal_find(t, nid) && !portal_find(t, nid)->cross,
          "the save keeps the exit's dimension, where there is one");
    portal_world_free(t);
    free(t);

    /* where a crossing lands: the eye through the transform, the feet below it, the look and the motion turned */
    Player *probe = walker(sw, 19.9, 8.5);
    double anchor[3], feet[3], want[3], m[3] = {0.2, 0.0, 0.0};
    eye(&probe->e, anchor);
    anchor[0] = 20.1;
    float yaw = -90.0f, pitch = 5.0f;
    portal_carry(portal_find(sw, sid), &probe->e, anchor, feet, &yaw, &pitch, m);
    portal_point(portal_find(sw, sid), anchor, want);
    CHECK(NEAR(feet[0], want[0], 1e-9) && NEAR(feet[1], want[1] - entity_get_eye_height(&probe->e), 1e-9) &&
          NEAR(feet[2], want[2], 1e-9) && NEAR(feet[1], 201.0, 1e-9), "the feet arrive under the carried eye: %f %f %f",
          feet[0], feet[1], feet[2]);
    CHECK(NEAR(fmod(yaw + 720.0, 360.0), 180.0, 1e-3) && NEAR(pitch, 5.0, 1e-3) && NEAR(m[2], -0.2, 1e-9) && NEAR(m[0], 0.0, 1e-9),
          "looking and moving out of the exit: yaw %f, motion %f %f", yaw, m[0], m[2]);

    /* a client: its own player walks through the entrance and stays in its world - the server's to send on */
    void (*hook)(const Portal *, int) = g_portal_transit_hook;
    g_portal_transit_hook = transit_probe;
    g_transits = 0;
    int was = cw->is_remote;
    cw->is_remote = 1;
    Player *p = walker(cw, 18.5, 8.5);
    double log_[40][3];
    int nlog = 0;
    for (int tk = 0; tk < 14; tk++) {
        p->input.move_forward = 1.0f;
        player_tick(p);
        log_[nlog][0] = p->e.posX; log_[nlog][1] = p->e.posY; log_[nlog][2] = p->e.posZ;
        nlog++;
    }
    cw->is_remote = was;
    g_portal_transit_hook = hook;
    CHECK(p->e.posX > 20.2 && p->e.posX < 24.0 && NEAR(p->e.posZ, 8.5, 1e-6) && NEAR(p->e.rotationYaw, -90.0, 1e-6),
          "the client's player walked on past the entrance: %f %f", p->e.posX, p->e.posZ);
    CHECK(g_transits == 1 && g_transit_id == sid && g_transit_dim == cw->dimension, "and the renderer was told once (%d)", g_transits);

    /* the server: the packet that passed the entrance names the portal and is left as it is */
    Player *sv_player = walker(sw, 18.5, 8.5);
    ServerPlayer *sp = xcalloc(1, sizeof *sp);
    sp->p = sv_player;
    sp->last_good[0] = sv_player->e.posX; sp->last_good[1] = sv_player->e.posY; sp->last_good[2] = sv_player->e.posZ;
    int found = 0;
    for (int k = 0; k < nlog; k++) {
        double x = log_[k][0], y = log_[k][1], z = log_[k][2];
        float yw = -90.0f, pt = 0.0f;
        int id = g_portal_player_packet_hook(sp, &x, &y, &z, &yw, &pt);
        if (id) {
            found++;
            CHECK(id == sid && x == log_[k][0] && z == log_[k][2] && yw == -90.0f && x > 20.0 && sp->last_good[0] < 20.0,
                  "the packet past the entrance is the crossing, unchanged: %f", x);
            break;   /* (the world change follows on a server: sv_portal_transfer_player) */
        }
        sp->last_good[0] = x; sp->last_good[1] = y; sp->last_good[2] = z;
    }
    CHECK(found == 1, "the server found the crossing into the other world");
    free(sp);
    portal_remove(sw, sid);
    portal_remove(sw, nid);
    portal_clear(cw);
}

/* ------------------------------------------------------------------ Lua */

static char g_reply[1 << 16];
static void reply(void *ctx, const char *text) { (void)ctx; snprintf(g_reply, sizeof g_reply, "%s", text); }
static Entity *g_who;   /* the command's sender, when it needs a place */
static const char *run_cmd(World *w, const char *name, const char *a0, const char *a1) {
    char *argv[2] = {(char *)a0, (char *)a1};
    g_reply[0] = 0;
    if (!g_mods_command_hook || g_mods_command_hook(name, "Tester", g_who, w, 4, a1 ? 2 : a0 ? 1 : 0, argv, reply, NULL) != 1)
        snprintf(g_reply, sizeof g_reply, "(the command failed)");
    return g_reply;
}

static void test_lua(World *sw, World *cw) {
    const char *r = run_cmd(sw, "ptest", "add", NULL);
    int a = 0, b = 0, m = 0, reg = 0;
    CHECK(sscanf(r, "%d %d %d %d", &a, &b, &m, &reg) == 4, "/ptest add: %s", r);
    r = run_cmd(sw, "ptest", "list", NULL);
    CHECK(!strcmp(r, "3 2 1"), "/ptest list: %s", r);
    char ida[16];
    snprintf(ida, sizeof ida, "%d", a);
    r = run_cmd(sw, "ptest", "set", ida);
    CHECK(!strcmp(r, "ok"), "/ptest set: %s", r);
    /* a crossing on the server raises portal_cross for the mod */
    Entity *it = entity_create(sw, entity_type_by_name("item"));
    if (it) {
        it->item = stack_make(item_by_name("stick")->id, 1, 0);
        entity_set_position(it, 9.8, 201.5, 8.5);
        entity_move(it, 0, 0.5, 0.0, 0.0);
        r = run_cmd(sw, "ptest", "crossings", NULL);
        char want[32];
        snprintf(want, sizeof want, "%d minecraft:item 9.800", a);
        CHECK(strstr(r, want) != NULL, "portal_cross: %s", r);
        CHECK(it->posZ < 30.0 && NEAR(it->posX, 40.5, 0.5), "the item came out of the exit: %f %f %f", it->posX, it->posY, it->posZ);
    }
    r = run_cmd(sw, "ptest", "clear", NULL);
    CHECK(!strcmp(r, "3"), "/ptest clear: %s", r);
    /* the example mod: its rooms built where the command is given, a pair of portals in the doorway */
    r = run_cmd(sw, "neu", "list", NULL);
    CHECK(strstr(r, "no portals") != NULL, "/neu list with none: %s", r);
    Player *pl = walker(sw, 8.5, 40.5);
    g_who = &pl->e;
    r = run_cmd(sw, "neu", "room", NULL);
    g_who = NULL;
    CHECK(strstr(r, "built the room") != NULL, "/neu room: %s", r);
    r = run_cmd(sw, "neu", "list", NULL);
    CHECK(strstr(r, "neu:room at 12.0 202.0 40.5 -> 13.0 172.0 40.5") != NULL, "/neu list: %s", r);
    CHECK(BS_ID(world_get_state(sw, 12, 201, 40)) == 0 && BS_ID(world_get_state(sw, 12, 203, 40)) != 0,
          "the shed's door is a 1 x 2 hole");
    CHECK(BS_ID(world_get_state(sw, 13, 171, 40)) == 0 && BS_ID(world_get_state(sw, 22, 172, 40)) == 0,
          "the hall 30 below is hollow: %d %d %d", BS_ID(world_get_state(sw, 13, 171, 40)), BS_ID(world_get_state(sw, 20, 171, 40)), BS_ID(world_get_state(sw, 13, 170, 40)));
    r = run_cmd(sw, "neu", "clear", NULL);
    CHECK(!strcmp(r, "removed 2 portal(s) and region(s)"), "/neu clear: %s", r);
    (void)cw;
}

int main(int argc, char **argv) {
    const char *root = argc > 1 ? argv[1] : "..";
    char dir[1200], path[1200], src[1200];
    setvbuf(stdout, NULL, _IONBF, 0);
    snprintf(dir, sizeof dir, "%s/build/tmp/portaltest", root);
    rm_tree(dir);
    snprintf(path, sizeof path, "%s/mods/ptest", dir);
    snprintf(src, sizeof src, "%s/tests/portal/ptest", root);
    copy_tree(src, path);
    snprintf(path, sizeof path, "%s/mods/noneuclid", dir);
    snprintf(src, sizeof src, "%s/docs/examples/mods/noneuclid", root);
    copy_tree(src, path);
    snprintf(path, sizeof path, "%s/config", dir);
    dir_create_all(path);
    snprintf(path, sizeof path, "%s/config/fmlModState.properties", dir);
    {
        static const char on[] = "noneuclid=true\nptest=true\n";
        file_write(path, (const uint8_t *)on, sizeof on - 1);
    }

    CHECK(!g_portal_move_hook && !g_portal_gravity_hook && !g_portal_remote_move_hook && !g_portal_player_packet_hook,
          "no hook before any portal");
    mods_init(dir);
    CHECK(mods_count() == 2, "the two mods loaded (%d; see the log)", mods_count());
    blocks_init();
    item_init();
    if (!assets_init(root)) { printf("assets_init(%s) failed\n", root); return 1; }
    entity_types_init();
    commands_init();
    portal_init();
    World *sw = testworld_open(root, "flat_test"), *cw = testworld_open(root, "flat_test");
    if (!sw || !cw) return 1;
    sw->read_only = cw->read_only = 1;
    CHECK(!sw->portals && !g_portal_hooks_on, "a world with no portals has no set and installs nothing");
    BState stone = block_by_name("stone")->default_state;
    World *ws[2] = {sw, cw};
    for (int k = 0; k < 2; k++) {
        for (int cx = -1; cx <= 4; cx++) for (int cz = -1; cz <= 3; cz++) world_get_chunk(ws[k], cx, cz);
        for (int x = 0; x < 64; x++)
            for (int z = 0; z < 48; z++) world_set_state(ws[k], x, 200, z, stone, 2);
    }

    test_maths();
    test_crossing(cw, sw);
    test_persistence(root);
    test_gravity(sw);
    test_cross(cw, sw);
    if (mods_count() == 2) test_lua(sw, cw);

    mods_shutdown();
    printf("test_portal: %d passed, %d failed\n", passes, fails);
    return fails ? 1 : 0;
}
