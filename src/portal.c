/* portal.c - the portals and gravity regions of a world: their maths, the crossing, persistence and the SC|portal
 * channel (portal.h says what they are; render_portal.c draws them; mod_lua_portal.c is the Lua API).
 *
 * CROSSING. Every move of an entity (entity_move, through g_portal_move_hook) is a segment from where its anchor -
 * a player's eye, anything else's centre - was to where it is now. When that segment passes through a portal's
 * rectangle from the front to the back, the entity's whole state is carried through the portal's transform at once:
 * position, the last tick's and the previous position (so the frame's interpolation between them stays on one side),
 * the look and the body, motion, and for the local player the hand's lag. Nothing jumps on screen, because the view
 * through the portal was already the view from the transformed eye.
 *
 * Who decides. As in vanilla, the client moves its own player and the server checks it: the client crosses its
 * player in its own move, and the server, handed a position that is far from the last good one, asks whether the
 * position is near the last good one when taken back through some portal along a segment that crosses it
 * (g_portal_player_packet_hook): then it checks the move on the near side as usual and carries its player through
 * afterwards (g_portal_player_moved_hook), so the "moved too quickly" and "moved wrongly" checks never see the jump.
 * Every other entity the server moves itself, and the clients see its new position arrive in the tracker's packets:
 * g_portal_remote_move_hook carries the client's copy through the same portal before the interpolation towards the
 * new position starts, so another player or a mob walks out of the exit instead of sliding across the world.
 *
 * Into another dimension (portal.h) the same segment test decides, but nothing is carried within a world: a client
 * leaves its player where it walked to and tells the renderer (g_portal_transit_hook); the server takes the packet
 * that passed the entrance as it stands (player_packet_hook) and afterwards sends the player to the other world,
 * where the transform puts it (player_moved_hook, sv_portal_transfer_player); an entity the server moves is copied
 * into the other world in its move (move_hook, sv_portal_transfer_entity).
 *
 * The client's sets come from the server: the whole set of a world on SC|portal whenever any world's changes and
 * whenever a player arrives in that world (server_tick_hook), with the exits there of the other worlds' portals.
 * Messages are small - a portal is about two hundred bytes - and a server with no portal sends none. */
#include "portal.h"
#include "entity.h"
#include "game.h"
#include "mathx.h"
#include "net.h"
#include "player.h"
#include "server.h"
#include "server_internal.h"
#include "util.h"
#include "world.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PORTALS 256
#define MAX_REGIONS 256
#define PORTAL_FORMAT 1

int g_portal_hooks_on;
void (*g_portal_cross_event)(Entity *e, int portal, int dim, const double from[3]);

/* ================================================================== maths */

static double dot3(const double *a, const double *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static void cross3(const double *a, const double *b, double *o) {
    double x = a[1] * b[2] - a[2] * b[1], y = a[2] * b[0] - a[0] * b[2], z = a[0] * b[1] - a[1] * b[0];
    o[0] = x; o[1] = y; o[2] = z;
}
static int norm3(double *v) {
    double l = sqrt(dot3(v, v));
    if (!(l > 1e-12)) return 0;
    v[0] /= l; v[1] /= l; v[2] /= l;
    return 1;
}

void portal_frame_make(PortalFrame *f, const double o[3], const double n[3], const double up[3]) {
    double nn[3] = {n[0], n[1], n[2]}, uu[3] = {up[0], up[1], up[2]};
    if (!norm3(nn)) { nn[0] = 0; nn[1] = 0; nn[2] = 1; }
    if (!norm3(uu)) { uu[0] = 0; uu[1] = 1; uu[2] = 0; }
    double r[3];
    cross3(uu, nn, r);
    if (!norm3(r)) {   /* up along the normal (a portal in a floor with no up given): take north, else east */
        double alt[3] = {0, 0, -1};
        if (fabs(nn[2]) > 0.9) { alt[0] = 1; alt[2] = 0; }
        cross3(alt, nn, r);
        norm3(r);
    }
    cross3(nn, r, uu);
    memcpy(f->o, o, sizeof f->o);
    memcpy(f->r, r, sizeof f->r);
    memcpy(f->u, uu, sizeof f->u);
    memcpy(f->n, nn, sizeof f->n);
}

/* a = Bout D Bin^T, D the half turn about up scaled by s (a mirror: Bout = Bin, D = diag(1, 1, -1)) */
void portal_compute(Portal *p) {
    if (!(p->scale > 1e-6)) p->scale = 1.0;
    if (p->flags & PORTAL_MIRROR) p->out = p->in;
    const PortalFrame *in = &p->in, *out = &p->out;
    double d[3], di[3];
    if (p->flags & PORTAL_MIRROR) { d[0] = 1; d[1] = 1; d[2] = -1; }
    else { d[0] = -p->scale; d[1] = p->scale; d[2] = -p->scale; }
    for (int k = 0; k < 3; k++) di[k] = 1.0 / d[k];
    const double *bi[3] = {in->r, in->u, in->n}, *bo[3] = {out->r, out->u, out->n};
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) {
            double s = 0.0, si = 0.0;
            for (int k = 0; k < 3; k++) {
                s += bo[k][i] * d[k] * bi[k][j];
                si += bi[k][i] * di[k] * bo[k][j];
            }
            p->a[i * 3 + j] = s;
            p->ai[i * 3 + j] = si;
        }
    for (int i = 0; i < 3; i++) {
        p->t[i] = out->o[i] - (p->a[i * 3] * in->o[0] + p->a[i * 3 + 1] * in->o[1] + p->a[i * 3 + 2] * in->o[2]);
        p->ti[i] = in->o[i] - (p->ai[i * 3] * out->o[0] + p->ai[i * 3 + 1] * out->o[1] + p->ai[i * 3 + 2] * out->o[2]);
    }
}

static void mul3(const double *m, const double *v, double *o) {
    double x = m[0] * v[0] + m[1] * v[1] + m[2] * v[2];
    double y = m[3] * v[0] + m[4] * v[1] + m[5] * v[2];
    double z = m[6] * v[0] + m[7] * v[1] + m[8] * v[2];
    o[0] = x; o[1] = y; o[2] = z;
}
void portal_point(const Portal *p, const double in[3], double out[3]) {
    mul3(p->a, in, out);
    out[0] += p->t[0]; out[1] += p->t[1]; out[2] += p->t[2];
}
void portal_point_inv(const Portal *p, const double in[3], double out[3]) {
    mul3(p->ai, in, out);
    out[0] += p->ti[0]; out[1] += p->ti[1]; out[2] += p->ti[2];
}
void portal_dir(const Portal *p, const double in[3], double out[3]) { mul3(p->a, in, out); }
void portal_dir_inv(const Portal *p, const double in[3], double out[3]) { mul3(p->ai, in, out); }

double portal_segment_cross(const Portal *p, const double a[3], const double b[3]) {
    double ra[3] = {a[0] - p->in.o[0], a[1] - p->in.o[1], a[2] - p->in.o[2]};
    double rb[3] = {b[0] - p->in.o[0], b[1] - p->in.o[1], b[2] - p->in.o[2]};
    double da = dot3(ra, p->in.n), db = dot3(rb, p->in.n);
    if (!(da >= 0.0 && db < 0.0)) return -1.0;
    double t = da / (da - db);
    double q[3] = {ra[0] + (rb[0] - ra[0]) * t, ra[1] + (rb[1] - ra[1]) * t, ra[2] + (rb[2] - ra[2]) * t};
    if (fabs(dot3(q, p->in.r)) > p->hw || fabs(dot3(q, p->in.u)) > p->hh) return -1.0;
    return t;
}

static double wrap180(double a) {
    a = fmod(a, 360.0);
    if (a >= 180.0) a -= 360.0;
    if (a < -180.0) a += 360.0;
    return a;
}

void portal_look(const Portal *p, int inverse, float *yaw, float *pitch) {
    double y = *yaw * M_PI / 180.0, pi = *pitch * M_PI / 180.0;
    double v[3] = {-sin(y) * cos(pi), -sin(pi), cos(y) * cos(pi)}, o[3];
    mul3(inverse ? p->ai : p->a, v, o);
    if (!norm3(o)) return;
    double np = -asin(o[1] < -1.0 ? -1.0 : o[1] > 1.0 ? 1.0 : o[1]) * 180.0 / M_PI;
    double h = sqrt(o[0] * o[0] + o[2] * o[2]);
    double ny = h > 1e-9 ? atan2(-o[0], o[2]) * 180.0 / M_PI : *yaw;
    *yaw = (float)(*yaw + wrap180(ny - *yaw));
    *pitch = (float)np;
}

static double anchor_height(const Entity *e) {
    return e->kind == ENT_PLAYER ? (double)entity_get_eye_height(e) : (double)e->height * 0.5;
}

static void move_point(const Portal *p, int inverse, double h, double *x, double *y, double *z) {
    double in[3] = {*x, *y + h, *z}, out[3];
    if (inverse) portal_point_inv(p, in, out); else portal_point(p, in, out);
    *x = out[0]; *y = out[1] - h; *z = out[2];
}

void portal_move_entity(Entity *e, const Portal *p, int inverse) {
    double h = anchor_height(e);
    double x = e->posX, y = e->posY, z = e->posZ;
    move_point(p, inverse, h, &x, &y, &z);
    double px = e->prevPosX, py = e->prevPosY, pz = e->prevPosZ;
    move_point(p, inverse, h, &px, &py, &pz);
    double lx = e->lastTickPosX, ly = e->lastTickPosY, lz = e->lastTickPosZ;
    move_point(p, inverse, h, &lx, &ly, &lz);
    entity_set_position(e, x, y, z);
    e->prevPosX = px; e->prevPosY = py; e->prevPosZ = pz;
    e->lastTickPosX = lx; e->lastTickPosY = ly; e->lastTickPosZ = lz;
    /* the look, and everything that lags behind it by the same turn */
    float yaw = e->rotationYaw, pitch = e->rotationPitch;
    portal_look(p, inverse, &yaw, &pitch);
    float dyaw = yaw - e->rotationYaw, dpitch = pitch - e->rotationPitch;
    e->rotationYaw = yaw;
    e->rotationPitch = pitch;
    e->prevRotationYaw += dyaw;
    e->prevRotationPitch += dpitch;
    if (e->prevRotationPitch > 90.0f) e->prevRotationPitch = 90.0f;
    if (e->prevRotationPitch < -90.0f) e->prevRotationPitch = -90.0f;
    e->rotationYawHead += dyaw; e->prevRotationYawHead += dyaw;
    e->renderYawOffset += dyaw; e->prevRenderYawOffset += dyaw;
    if (e->interp_steps > 0) e->interp_yaw += dyaw;
    double m[3] = {e->motionX, e->motionY, e->motionZ}, mo[3];
    if (inverse) portal_dir_inv(p, m, mo); else portal_dir(p, m, mo);
    e->motionX = mo[0]; e->motionY = mo[1]; e->motionZ = mo[2];
    /* the cape's chasing point, a position */
    for (int k = 0; k < 2; k++) {
        double *c = k ? e->prev_chasing : e->chasing;
        if (c[0] == 0.0 && c[1] == 0.0 && c[2] == 0.0) continue;
        double in[3] = {c[0], c[1], c[2]};
        if (inverse) portal_point_inv(p, in, c); else portal_point(p, in, c);
    }
    if (e->player) {
        Player *pl = e->player;
        pl->render_arm_yaw += dyaw; pl->prev_render_arm_yaw += dyaw;
        pl->render_arm_pitch += dpitch; pl->prev_render_arm_pitch += dpitch;
    }
}

/* ================================================================== the set */

PortalSet *portal_set(World *w, int create) {
    if (!w) return NULL;
    if (!w->portals && create) {
        w->portals = xcalloc(1, sizeof(PortalSet));
        w->portals->next_id = 1;
        portal_hooks_install();
    }
    return w->portals;
}

Portal *portal_find(World *w, int id) {
    PortalSet *s = w ? w->portals : NULL;
    if (!s) return NULL;
    for (int i = 0; i < s->n; i++) if (s->p[i].id == id) return &s->p[i];
    return NULL;
}

GravRegion *portal_region_find(World *w, int id) {
    PortalSet *s = w ? w->portals : NULL;
    if (!s) return NULL;
    for (int i = 0; i < s->ng; i++) if (s->g[i].id == id) return &s->g[i];
    return NULL;
}

int portal_add(World *w, const Portal *def) {
    PortalSet *s = portal_set(w, 1);
    if (!s || s->n >= MAX_PORTALS) return 0;
    if (s->n == s->cap) { s->cap = s->cap ? s->cap * 2 : 8; s->p = xrealloc(s->p, sizeof(Portal) * (size_t)s->cap); }
    Portal *p = &s->p[s->n++];
    *p = *def;
    if (!p->cross || p->out_dim == w->dimension || (p->flags & PORTAL_MIRROR)) { p->cross = 0; p->out_dim = w->dimension; }
    if (p->id <= 0 || portal_find(w, p->id) != p) p->id = s->next_id;
    if (p->id >= s->next_id) s->next_id = p->id + 1;
    if (p->depth <= 0) p->depth = 3;
    portal_compute(p);
    return p->id;
}

int portal_remove(World *w, int id) {
    PortalSet *s = w ? w->portals : NULL;
    if (!s) return 0;
    for (int i = 0; i < s->n; i++)
        if (s->p[i].id == id) {
            Portal gone = s->p[i];
            memmove(&s->p[i], &s->p[i + 1], sizeof(Portal) * (size_t)(s->n - i - 1));
            s->n--;
            /* what was linked to it is linked to nothing: here (a link into another dimension names a portal of
             * that world's set, whatever this one's numbers are), and in the world its exit was in */
            for (int k = 0; k < s->n; k++) if (s->p[k].link == id && !s->p[k].cross) s->p[k].link = 0;
            if (gone.cross && gone.link && !w->is_remote) {
                World *ow = server_is_running() ? sv_world(gone.out_dim) : NULL;
                Portal *o = ow && ow != w ? portal_find(ow, gone.link) : NULL;
                if (o && o->cross && o->out_dim == w->dimension && o->link == id) { o->link = 0; portal_touch(ow); }
            }
            g_portal_gen_all++;
            return 1;
        }
    return 0;
}

int portal_region_add(World *w, const GravRegion *def) {
    PortalSet *s = portal_set(w, 1);
    if (!s || s->ng >= MAX_REGIONS) return 0;
    if (s->ng == s->gcap) { s->gcap = s->gcap ? s->gcap * 2 : 4; s->g = xrealloc(s->g, sizeof(GravRegion) * (size_t)s->gcap); }
    GravRegion *g = &s->g[s->ng++];
    *g = *def;
    if (g->id <= 0 || portal_region_find(w, g->id) != g) g->id = s->next_id;
    if (g->id >= s->next_id) s->next_id = g->id + 1;
    return g->id;
}

int portal_region_remove(World *w, int id) {
    PortalSet *s = w ? w->portals : NULL;
    if (!s) return 0;
    for (int i = 0; i < s->ng; i++)
        if (s->g[i].id == id) {
            memmove(&s->g[i], &s->g[i + 1], sizeof(GravRegion) * (size_t)(s->ng - i - 1));
            s->ng--;
            return 1;
        }
    return 0;
}

GravRegion *portal_region_at(World *w, double x, double y, double z) {
    PortalSet *s = w ? w->portals : NULL;
    if (!s) return NULL;
    for (int i = s->ng - 1; i >= 0; i--) {
        GravRegion *g = &s->g[i];
        if (x >= g->min[0] && x < g->max[0] && y >= g->min[1] && y < g->max[1] && z >= g->min[2] && z < g->max[2]) return g;
    }
    return NULL;
}

unsigned g_portal_gen_all;

void portal_touch(World *w) {
    PortalSet *s = w ? w->portals : NULL;
    if (!s) return;
    for (int i = 0; i < s->n; i++) portal_compute(&s->p[i]);
    s->gen++;
    g_portal_gen_all++;
    s->dirty = 1;   /* the server tick sends the set again (gen), the next save writes it */
}

void portal_clear(World *w) {
    PortalSet *s = w ? w->portals : NULL;
    if (!s) return;
    while (s->n > 0) portal_remove(w, s->p[s->n - 1].id);   /* (one by one: the other ends of its pairs elsewhere) */
    s->ng = 0;
    s->gen++;
    g_portal_gen_all++;
    s->dirty = 1;
}

void portal_world_free(World *w) {
    if (!w || !w->portals) return;
    free(w->portals->p);
    free(w->portals->g);
    free(w->portals->inc);
    free(w->portals);
    w->portals = NULL;
}

/* ================================================================== persistence */

static void nbt_vec(Nbt *c, const char *name, const double *v) {
    Nbt *l = nbt_new(TAG_LIST, name);
    l->list_type = TAG_DOUBLE;
    for (int k = 0; k < 3; k++) nbt_add(l, nbt_set_double(nbt_new(TAG_DOUBLE, NULL), TAG_DOUBLE, NULL, v[k]));
    nbt_add(c, l);
}

static int vec_nbt(const Nbt *c, const char *name, double *v) {
    const Nbt *l = nbt_get(c, name);
    if (!l || l->type != TAG_LIST || l->count != 3) return 0;
    for (int k = 0; k < 3; k++) {
        const Nbt *x = l->children[k];
        if (!x || (x->type != TAG_DOUBLE && x->type != TAG_FLOAT)) return 0;
        v[k] = x->v.d;
    }
    return 1;
}

static void nbt_frame(Nbt *c, const char *name, const PortalFrame *f) {
    Nbt *t = nbt_new(TAG_COMPOUND, name);
    nbt_vec(t, "Origin", f->o);
    nbt_vec(t, "Normal", f->n);
    nbt_vec(t, "Up", f->u);
    nbt_add(c, t);
}

static int frame_nbt(const Nbt *c, const char *name, PortalFrame *f) {
    const Nbt *t = nbt_get(c, name);
    double o[3], n[3], u[3];
    if (!t || !vec_nbt(t, "Origin", o) || !vec_nbt(t, "Normal", n) || !vec_nbt(t, "Up", u)) return 0;
    portal_frame_make(f, o, n, u);
    return 1;
}

Nbt *portal_to_nbt(const PortalSet *s) {
    Nbt *root = nbt_new(TAG_COMPOUND, "");
    Nbt *data = nbt_new(TAG_COMPOUND, "data");
    nbt_set_int(data, TAG_INT, "Format", PORTAL_FORMAT);
    nbt_set_int(data, TAG_INT, "NextId", s ? s->next_id : 1);
    Nbt *list = nbt_new(TAG_LIST, "Portals");
    list->list_type = TAG_COMPOUND;
    for (int i = 0; s && i < s->n; i++) {
        const Portal *p = &s->p[i];
        Nbt *c = nbt_new(TAG_COMPOUND, NULL);
        nbt_set_int(c, TAG_INT, "Id", p->id);
        nbt_set_int(c, TAG_INT, "Link", p->link);
        nbt_set_int(c, TAG_INT, "Flags", p->flags);
        nbt_set_int(c, TAG_INT, "Depth", p->depth);
        nbt_frame(c, "In", &p->in);
        nbt_frame(c, "Out", &p->out);
        nbt_set_double(c, TAG_DOUBLE, "HalfWidth", p->hw);
        nbt_set_double(c, TAG_DOUBLE, "HalfHeight", p->hh);
        nbt_set_double(c, TAG_DOUBLE, "Scale", p->scale);
        Nbt *tint = nbt_new(TAG_LIST, "Tint");
        tint->list_type = TAG_FLOAT;
        for (int k = 0; k < 4; k++) nbt_add(tint, nbt_set_double(nbt_new(TAG_FLOAT, NULL), TAG_FLOAT, NULL, p->tint[k]));
        nbt_add(c, tint);
        nbt_set_string(c, "Tag", p->tag);
        if (p->cross) nbt_set_int(c, TAG_INT, "OutDim", p->out_dim);   /* only where the exit is in another world */
        nbt_add(list, c);
    }
    nbt_add(data, list);
    Nbt *regions = nbt_new(TAG_LIST, "Regions");
    regions->list_type = TAG_COMPOUND;
    for (int i = 0; s && i < s->ng; i++) {
        const GravRegion *g = &s->g[i];
        Nbt *c = nbt_new(TAG_COMPOUND, NULL);
        nbt_set_int(c, TAG_INT, "Id", g->id);
        nbt_vec(c, "Min", g->min);
        nbt_vec(c, "Max", g->max);
        nbt_set_double(c, TAG_DOUBLE, "Gravity", g->gravity);
        if (g->roll == g->roll) nbt_set_double(c, TAG_FLOAT, "Roll", g->roll);
        nbt_set_string(c, "Tag", g->tag);
        nbt_add(regions, c);
    }
    nbt_add(data, regions);
    nbt_add(root, data);
    return root;
}

void portal_from_nbt(World *w, const Nbt *root) {
    const Nbt *data = nbt_get(root, "data");
    if (!data) return;
    PortalSet *s = portal_set(w, 1);
    s->n = s->ng = 0;
    const Nbt *list = nbt_get(data, "Portals");
    for (int i = 0; list && list->type == TAG_LIST && i < list->count; i++) {
        const Nbt *c = list->children[i];
        if (!c || c->type != TAG_COMPOUND) continue;
        Portal p;
        memset(&p, 0, sizeof p);
        p.id = (int)nbt_int(c, "Id", 0);
        p.link = (int)nbt_int(c, "Link", 0);
        p.flags = (int)nbt_int(c, "Flags", PORTAL_DEFAULT);
        p.depth = (int)nbt_int(c, "Depth", 3);
        if (!frame_nbt(c, "In", &p.in) || !frame_nbt(c, "Out", &p.out)) continue;
        p.hw = nbt_double(c, "HalfWidth", 0.5);
        p.hh = nbt_double(c, "HalfHeight", 1.0);
        p.scale = nbt_double(c, "Scale", 1.0);
        const Nbt *tint = nbt_get(c, "Tint");
        for (int k = 0; k < 4; k++)
            p.tint[k] = tint && tint->type == TAG_LIST && k < tint->count && tint->children[k] ? (float)tint->children[k]->v.d
                                                                                                 : (k == 3 ? 1.0f : 0.0f);
        snprintf(p.tag, sizeof p.tag, "%s", nbt_string(c, "Tag", ""));
        if (nbt_has(c, "OutDim")) { p.out_dim = (int)nbt_int(c, "OutDim", 0); p.cross = 1; }
        if (p.id > 0) portal_add(w, &p);
    }
    const Nbt *regions = nbt_get(data, "Regions");
    for (int i = 0; regions && regions->type == TAG_LIST && i < regions->count; i++) {
        const Nbt *c = regions->children[i];
        if (!c || c->type != TAG_COMPOUND) continue;
        GravRegion g;
        memset(&g, 0, sizeof g);
        g.id = (int)nbt_int(c, "Id", 0);
        if (!vec_nbt(c, "Min", g.min) || !vec_nbt(c, "Max", g.max)) continue;
        g.gravity = nbt_double(c, "Gravity", 1.0);
        g.roll = nbt_has(c, "Roll") ? nbt_float(c, "Roll", 0.0f) : NAN;
        snprintf(g.tag, sizeof g.tag, "%s", nbt_string(c, "Tag", ""));
        if (g.id > 0) portal_region_add(w, &g);
    }
    int next = (int)nbt_int(data, "NextId", 1);
    if (next > s->next_id) s->next_id = next;
    s->gen++;
    g_portal_gen_all++;
    s->dirty = 0;
}

/* beside the dimension's other saved data: <world>/data, <world>/DIM-1/data, ... */
static void save_path(const World *w, char *out, size_t cap) {
    out[0] = 0;
    if (!w || !w->dir[0]) return;
    if (w->dimension == 0) snprintf(out, cap, "%s/data/slopcraft_portals.dat", w->dir);
    else snprintf(out, cap, "%s/DIM%d/data/slopcraft_portals.dat", w->dir, w->dimension);
}

void portal_save(World *w) {
    PortalSet *s = w ? w->portals : NULL;
    char path[1200], dir[1200];
    if (!s || !s->dirty || w->is_remote || w->read_only) return;
    save_path(w, path, sizeof path);
    if (!path[0]) return;
    snprintf(dir, sizeof dir, "%s", path);
    if (strrchr(dir, '/')) *strrchr(dir, '/') = 0;
    dir_create_all(dir);
    Nbt *root = portal_to_nbt(s);
    if (nbt_save_gzip(path, root)) s->dirty = 0;   /* 1: written */
    else log_warn("portals: could not write %s", path);
    nbt_free(root);
}

void portal_load(World *w) {
    char path[1200];
    if (!w || w->is_remote) return;
    save_path(w, path, sizeof path);
    if (!path[0] || !file_exists(path)) return;
    Nbt *root = nbt_load_gzip(path);
    if (!root) return;
    portal_from_nbt(w, root);
    nbt_free(root);
    if (w->portals) log_info("portals: %d portal(s) and %d region(s) in %s", w->portals->n, w->portals->ng, path);
}

/* ================================================================== the network */

static void pw_vec(Buf *b, const double *v) { for (int k = 0; k < 3; k++) pw_f64(b, v[k]); }
static void pr_vec(PRead *r, double *v) { for (int k = 0; k < 3; k++) v[k] = pr_f64(r); }

uint8_t *portal_encode(const PortalSet *s, int dimension, size_t *len) {
    return portal_encode_incoming(s, dimension, NULL, 0, len);
}

/* The message is format 1 as it always was, and then - where a decoder from before cross-dimension portals stops
 * reading, so it never sees them - the extension: the portals whose exit is in another dimension (id, dimension),
 * and the exits in this dimension of portals elsewhere (id, their dimension, the exit's frame, half sizes and the
 * portal's scale). */
uint8_t *portal_encode_incoming(const PortalSet *s, int dimension, const PortalIncoming *inc, int ninc, size_t *len) {
    Buf b = {0};
    pw_varint(&b, PORTAL_FORMAT);
    pw_varint(&b, dimension);
    pw_varint(&b, s ? s->n : 0);
    for (int i = 0; s && i < s->n; i++) {
        const Portal *p = &s->p[i];
        pw_varint(&b, p->id); pw_varint(&b, p->link); pw_varint(&b, p->flags); pw_varint(&b, p->depth);
        pw_vec(&b, p->in.o); pw_vec(&b, p->in.n); pw_vec(&b, p->in.u);
        pw_vec(&b, p->out.o); pw_vec(&b, p->out.n); pw_vec(&b, p->out.u);
        pw_f64(&b, p->hw); pw_f64(&b, p->hh); pw_f64(&b, p->scale);
        for (int k = 0; k < 4; k++) pw_f32(&b, p->tint[k]);
        pw_string(&b, p->tag);
    }
    pw_varint(&b, s ? s->ng : 0);
    for (int i = 0; s && i < s->ng; i++) {
        const GravRegion *g = &s->g[i];
        pw_varint(&b, g->id);
        pw_vec(&b, g->min); pw_vec(&b, g->max);
        pw_f64(&b, g->gravity);
        pw_f32(&b, g->roll);
        pw_string(&b, g->tag);
    }
    int nx = 0;
    for (int i = 0; s && i < s->n; i++) nx += s->p[i].cross != 0;
    if (nx || ninc) {
        pw_varint(&b, nx);
        for (int i = 0; s && i < s->n; i++)
            if (s->p[i].cross) { pw_varint(&b, s->p[i].id); pw_i32(&b, s->p[i].out_dim); }
        pw_varint(&b, ninc);
        for (int i = 0; i < ninc; i++) {
            pw_varint(&b, inc[i].id);
            pw_i32(&b, inc[i].src_dim);
            pw_vec(&b, inc[i].out.o); pw_vec(&b, inc[i].out.n); pw_vec(&b, inc[i].out.u);
            pw_f64(&b, inc[i].hw); pw_f64(&b, inc[i].hh); pw_f64(&b, inc[i].scale);
        }
    }
    *len = b.len;
    return b.data;
}

int portal_decode(World *w, const uint8_t *data, size_t len) {
    PRead r;
    pr_init(&r, data, len);
    int format = pr_varint(&r);
    int dim = pr_varint(&r);
    int n = pr_varint(&r);
    if (r.err || format != PORTAL_FORMAT || n < 0 || n > MAX_PORTALS) return 0;
    if (w && w->dimension != dim) return 0;
    Portal *ps = n ? xcalloc((size_t)n, sizeof(Portal)) : NULL;
    for (int i = 0; i < n && !r.err; i++) {
        Portal *p = &ps[i];
        double o[3], nn[3], u[3];
        p->id = pr_varint(&r); p->link = pr_varint(&r); p->flags = pr_varint(&r); p->depth = pr_varint(&r);
        pr_vec(&r, o); pr_vec(&r, nn); pr_vec(&r, u);
        portal_frame_make(&p->in, o, nn, u);
        pr_vec(&r, o); pr_vec(&r, nn); pr_vec(&r, u);
        portal_frame_make(&p->out, o, nn, u);
        p->hw = pr_f64(&r); p->hh = pr_f64(&r); p->scale = pr_f64(&r);
        for (int k = 0; k < 4; k++) p->tint[k] = pr_f32(&r);
        pr_string(&r, p->tag, sizeof p->tag, 47);
    }
    int ng = pr_varint(&r);
    if (r.err || ng < 0 || ng > MAX_REGIONS) { free(ps); return 0; }
    GravRegion *gs = ng ? xcalloc((size_t)ng, sizeof(GravRegion)) : NULL;
    for (int i = 0; i < ng && !r.err; i++) {
        GravRegion *g = &gs[i];
        g->id = pr_varint(&r);
        pr_vec(&r, g->min); pr_vec(&r, g->max);
        g->gravity = pr_f64(&r);
        g->roll = pr_f32(&r);
        pr_string(&r, g->tag, sizeof g->tag, 47);
    }
    /* the extension (a server from before it sends none) */
    PortalIncoming *inc = NULL;
    int ninc = 0;
    if (!r.err && r.pos < r.len) {
        int nx = pr_varint(&r);
        if (nx < 0 || nx > n) r.err = 1;
        for (int i = 0; i < nx && !r.err; i++) {
            int id = pr_varint(&r), d = pr_i32(&r);
            for (int k = 0; k < n; k++) if (ps[k].id == id) { ps[k].cross = 1; ps[k].out_dim = d; }
        }
        ninc = r.err ? 0 : pr_varint(&r);
        if (ninc < 0 || ninc > MAX_PORTALS) r.err = 1;
        inc = !r.err && ninc ? xcalloc((size_t)ninc, sizeof *inc) : NULL;
        for (int i = 0; i < ninc && !r.err; i++) {
            double o[3], nn[3], u[3];
            inc[i].id = pr_varint(&r);
            inc[i].src_dim = pr_i32(&r);
            pr_vec(&r, o); pr_vec(&r, nn); pr_vec(&r, u);
            portal_frame_make(&inc[i].out, o, nn, u);
            inc[i].hw = pr_f64(&r); inc[i].hh = pr_f64(&r); inc[i].scale = pr_f64(&r);
        }
    }
    if (r.err || !w) { free(ps); free(gs); free(inc); return !r.err; }
    PortalSet *s = portal_set(w, 1);
    s->n = s->ng = 0;
    for (int i = 0; i < n; i++) portal_add(w, &ps[i]);
    for (int i = 0; i < ng; i++) portal_region_add(w, &gs[i]);
    free(s->inc);
    s->inc = inc;
    s->ninc = r.err ? 0 : ninc;
    s->gen++;
    free(ps);
    free(gs);
    return 1;
}

/* ================================================================== the hooks */

static double dist2(const double *a, const double *b) {
    return (a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]);
}

unsigned g_portal_client_sets;
void (*g_portal_transit_hook)(const Portal *p, int dim);

/* the client's copy of its world's set: what the server sent (net_client.c's SC|portal) */
static void payload_hook(const uint8_t *data, size_t len) {
    World *w = g_game.world;
    if (!w) return;
    g_portal_client_sets++;
    if (!portal_decode(w, data, len)) log_warn("portals: a malformed %s message (%u bytes) was ignored", PORTAL_CHANNEL, (unsigned)len);
}

static void fire_cross(Entity *e, int id, int dim, const double from[3]) {
    if (g_portal_cross_event && !e->world->is_remote) g_portal_cross_event(e, id, dim, from);
}

void portal_carry(const Portal *p, const Entity *e, const double anchor[3], double feet[3], float *yaw, float *pitch,
                  double motion[3]) {
    double h = anchor_height(e), m[3] = {motion[0], motion[1], motion[2]};
    portal_point(p, anchor, feet);
    feet[1] -= h;
    portal_look(p, 0, yaw, pitch);
    portal_dir(p, m, motion);
}

/* the server: an entity through a portal into another dimension's world goes there whole (server_players.c) */
static Entity *cross_world(Entity *e, const Portal *p, const double anchor[3], const double motion[3]) {
    World *to = sv_world_open(p->out_dim);
    if (!to) return NULL;
    double feet[3], m[3] = {motion[0], motion[1], motion[2]};
    float yaw = e->rotationYaw, pitch = e->rotationPitch;
    portal_carry(p, e, anchor, feet, &yaw, &pitch, m);
    return sv_portal_transfer_entity(e, to, feet, yaw, pitch, m);
}

/* which entities a portal moves: a player when PORTAL_CROSSABLE, anything else when PORTAL_ENTITIES */
static int portal_moves(const Portal *p, const Entity *e) {
    if (p->flags & PORTAL_MIRROR) return 0;
    return (p->flags & (e->kind == ENT_PLAYER ? PORTAL_CROSSABLE : PORTAL_ENTITIES)) != 0;
}

/* entity_move. The server moves every entity but its players (whose moves arrive in their packets, below); a client
 * moves its own player and the entities it simulates itself between the server's updates (items, falling blocks):
 * each crosses where it is moved, so the client's picture never waits for the server's word. */
static void move_hook(Entity *e, double x0, double y0, double z0) {
    World *w = e->world;
    PortalSet *s = w ? w->portals : NULL;
    if (!s || !s->n || e->riding || e->passenger_count || e->isDead) return;
    if (e->kind == ENT_PLAYER && (w->is_remote ? !e->player : 1)) return;
    double h = anchor_height(e);
    double a[3] = {x0, y0 + h, z0}, b[3] = {e->posX, e->posY + h, e->posZ};
    Portal *best = NULL;
    double bt = 2.0;
    for (int i = 0; i < s->n; i++) {
        Portal *p = &s->p[i];
        if (!portal_moves(p, e)) continue;
        double t = portal_segment_cross(p, a, b);
        if (t >= 0.0 && t < bt) { bt = t; best = p; }
    }
    if (!best) return;
    if (best->cross && w->is_remote) {
        /* into another world: the server's to do, when this client's own player's move reaches it. Until its
         * word comes the frame shows what the portal showed (render_portal.c's transit) */
        if (e->player && g_portal_transit_hook) g_portal_transit_hook(best, w->dimension);
        return;
    }
    if (best->cross) {
        double m[3] = {e->motionX, e->motionY, e->motionZ};
        int id = best->id, dim = w->dimension;   /* the event names the portal by the world the entity came from */
        Entity *ne = cross_world(e, best, b, m);
        if (ne) fire_cross(ne, id, dim, a);
        return;
    }
    portal_move_entity(e, best, 0);
    fire_cross(e, best->id, w->dimension, a);
}

/* the server: a move packet whose position is across a portal from the last good one is taken back to the near side
 * for the checks (*x.. replaced), and carried through afterwards (moved_hook). Across means: the packet's eye taken
 * back through the portal is nearer the last good eye than the packet's own, by a step a client can make, along a
 * segment that passes through the entrance. */
static struct { int portal, cross; double x, y, z; float yaw, pitch; double from[3], to[3]; } g_pending;

static int player_packet_hook(ServerPlayer *sp, double *x, double *y, double *z, float *yaw, float *pitch) {
    g_pending.portal = 0;
    g_pending.cross = 0;
    Entity *e = &sp->p->e;
    World *w = e->world;
    PortalSet *s = w ? w->portals : NULL;
    if (!s || !s->n || e->riding || e->passenger_count) return 0;
    double h = anchor_height(e);
    double a[3] = {sp->last_good[0], sp->last_good[1] + h, sp->last_good[2]}, b[3] = {*x, *y + h, *z};
    double d2 = dist2(a, b);
    for (int i = 0; i < s->n; i++) {
        Portal *p = &s->p[i];
        if (!portal_moves(p, e)) continue;
        if (p->cross) {
            /* into another world the client does not cross by itself: the packet is simply past the entrance. The
             * move is checked as it is, and the player sent through afterwards */
            if (portal_segment_cross(p, a, b) < 0.0) continue;
            g_pending.portal = p->id;
            g_pending.cross = 1;
            g_pending.yaw = *yaw; g_pending.pitch = *pitch;
            memcpy(g_pending.from, a, sizeof g_pending.from);
            memcpy(g_pending.to, b, sizeof g_pending.to);
            return p->id;
        }
        double pre[3];
        portal_point_inv(p, b, pre);
        double e2 = dist2(pre, a);
        if (e2 > 100.0 || e2 >= d2) continue;
        if (portal_segment_cross(p, a, pre) < 0.0) continue;
        g_pending.portal = p->id;
        g_pending.x = *x; g_pending.y = *y; g_pending.z = *z;
        g_pending.yaw = *yaw; g_pending.pitch = *pitch;
        memcpy(g_pending.from, a, sizeof g_pending.from);
        *x = pre[0]; *y = pre[1] - h; *z = pre[2];
        portal_look(p, 1, yaw, pitch);
        return p->id;
    }
    return 0;
}

static void player_moved_hook(ServerPlayer *sp, int id) {
    if (!id || g_pending.portal != id) return;
    g_pending.portal = 0;
    Entity *e = &sp->p->e;
    Portal *p = portal_find(e->world, id);
    if (!p) return;
    if (g_pending.cross) {
        /* its look and its motion carried through; then the world change. The server does not keep a player's
         * motion (the client moves it), so it is made from the step the packet took, as the client's own tick leaves
         * it after that step: the ground's or the air's drag, and gravity (EntityLivingBase.travel) */
        World *to = sv_world_open(p->out_dim);
        if (!to || e->world == to) return;
        double m[3] = {g_pending.to[0] - g_pending.from[0], g_pending.to[1] - g_pending.from[1], g_pending.to[2] - g_pending.from[2]};
        int flying = sp->p->is_flying;
        double drag = e->onGround ? 0.6 * 0.91 : 0.91;
        m[0] *= drag; m[2] *= drag;
        m[1] = flying ? m[1] * 0.6 : e->onGround ? 0.0 : (m[1] - 0.08) * 0.98;
        double feet[3];
        float yaw = g_pending.yaw, pitch = g_pending.pitch;
        int dim = e->world->dimension;
        portal_carry(p, e, g_pending.to, feet, &yaw, &pitch, m);
        sv_portal_transfer_player(sp, to, feet, yaw, pitch, m);
        if (e->world == to) fire_cross(e, id, dim, g_pending.from);
        return;
    }
    portal_move_entity(e, p, 0);
    /* exactly where the client says it is, not where the arithmetic put it */
    entity_set_position(e, g_pending.x, g_pending.y, g_pending.z);
    float dyaw = g_pending.yaw - e->rotationYaw;
    e->rotationYaw = g_pending.yaw;
    e->rotationPitch = g_pending.pitch;
    e->rotationYawHead += dyaw;
    sp->last_good[0] = sp->first_good[0] = e->posX;
    sp->last_good[1] = sp->first_good[1] = e->posY;
    sp->last_good[2] = sp->first_good[2] = e->posZ;
    fire_cross(e, p->id, e->world->dimension, g_pending.from);
}

/* a client: an entity the server moved, about to be put or interpolated at (x, y, z). When the server's copy went
 * through a portal the client's has not (yet), the client's is carried through it first, so a mob or another player
 * walks out of the exit instead of sliding across the world; when the client's went through and the server's has
 * not (an item the client let fall a little further), it is carried back. */
static void remote_move_hook(Entity *e, double x, double y, double z) {
    World *w = e->world;
    PortalSet *s = w ? w->portals : NULL;
    if (!s || !s->n || e->player || e->riding || e->passenger_count) return;
    double h = anchor_height(e);
    double a[3] = {e->posX, e->posY + h, e->posZ}, b[3] = {x, y + h, z};
    double d2 = dist2(a, b);
    if (d2 < 0.25) return;   /* a step the interpolation can take: nobody crosses a portal in it unseen */
    for (int i = 0; i < s->n; i++) {
        Portal *p = &s->p[i];
        if (!portal_moves(p, e) || p->cross) continue;   /* (into another world: it leaves this one instead) */
        double q[3];
        portal_point_inv(p, b, q);                       /* the server's copy crossed: q is it, taken back */
        double e2 = dist2(q, a);
        if (e2 <= 100.0 && e2 < d2 && portal_segment_cross(p, a, q) >= 0.0) { portal_move_entity(e, p, 0); return; }
        portal_point_inv(p, a, q);                       /* the client's crossed: q is it, taken back */
        e2 = dist2(q, b);
        if (e2 <= 100.0 && e2 < d2 && portal_segment_cross(p, b, q) >= 0.0) { portal_move_entity(e, p, 1); return; }
    }
}

/* the server's tick: every player's client has the current set of the world it is in. A client that changed worlds
 * (joined, respawned, went through a dimension) is sent its new world's set, an empty one when there is none there,
 * so nothing of the old one stays drawn. */
static void server_tick_hook(void) {
    for (int i = 0; i < g_server.player_count; i++) {
        ServerPlayer *sp = g_server.players[i];
        if (!sp || !sp->p || !sp->p->e.world) continue;
        World *w = sp->p->e.world;
        unsigned gen = g_portal_gen_all;
        if (sp->portal_world == (void *)w && sp->portal_gen == gen) continue;
        int had = sp->portal_world != NULL;
        sp->portal_world = w;
        sp->portal_gen = gen;
        /* the exits here of the portals in the server's other worlds (their views are captured here) */
        PortalIncoming inc[32];
        int ninc = 0;
        for (int k = 0; k < SV_MAX_WORLDS && ninc < 32; k++) {
            World *ow = g_server.worlds[k];
            if (!ow || ow == w || !ow->portals) continue;
            for (int j = 0; j < ow->portals->n && ninc < 32; j++) {
                const Portal *p = &ow->portals->p[j];
                if (!p->cross || p->out_dim != w->dimension || !(p->flags & PORTAL_VISIBLE)) continue;
                inc[ninc].id = p->id;
                inc[ninc].src_dim = ow->dimension;
                inc[ninc].out = p->out;
                inc[ninc].hw = p->hw * p->scale;
                inc[ninc].hh = p->hh * p->scale;
                inc[ninc].scale = p->scale;
                ninc++;
            }
        }
        if (!w->portals && !ninc && !had) continue;   /* never had any, has none: nothing to say */
        size_t len;
        uint8_t *data = portal_encode_incoming(w->portals, w->dimension, inc, ninc, &len);
        sv_send_payload(sp, PORTAL_CHANNEL, data, len);
        free(data);
    }
}

void portal_init(void) {
    g_world_portal_load_hook = portal_load;
    g_world_portal_save_hook = portal_save;
    g_world_portals_free_hook = portal_world_free;
    g_portal_payload_hook = payload_hook;
}

void portal_hooks_install(void) {
    if (g_portal_hooks_on) return;
    g_portal_hooks_on = 1;
    g_world_portal_save_hook = portal_save;
    g_world_portals_free_hook = portal_world_free;
    g_portal_move_hook = move_hook;
    g_portal_player_packet_hook = player_packet_hook;
    g_portal_player_moved_hook = player_moved_hook;
    g_portal_remote_move_hook = remote_move_hook;
    g_portal_gravity_hook = portal_gravity;
    g_portal_server_tick_hook = server_tick_hook;
    render_portal_install();   /* the client's half: drawing them (a no-op where nothing is drawn) */
}

/* ================================================================== gravity regions
 * The multiplier of the region the entity's centre is in (1 outside every region). entity.c scales the gravity of
 * whatever falls by it; a negative one pulls upwards, and what stops a move up is then the ground. */
double portal_gravity(Entity *e) {
    World *w = e->world;
    if (!w || !w->portals || !w->portals->ng) return 1.0;
    GravRegion *g = portal_region_at(w, e->posX, e->posY + e->height * 0.5, e->posZ);
    return g ? g->gravity : 1.0;
}

float portal_roll_at(World *w, double x, double y, double z) {
    GravRegion *g = portal_region_at(w, x, y, z);
    if (!g) return 0.0f;
    if (g->roll == g->roll) return g->roll;
    return g->gravity < 0.0 ? 180.0f : 0.0f;
}
