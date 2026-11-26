/* render_portal.c - drawing the seamless portals of portal.h: the world seen through a portal, recursively, and the
 * camera roll of a gravity region (the manual, ch. 11 "Portals").
 *
 * WHAT A PORTAL SHOWS. Looking at a portal's entrance from its front, the eye E sees what an eye at T(E) sees through
 * the exit, T the portal's transform (portal.h): the same rays, carried through. So the view through a portal is the
 * world drawn once more from a second camera - its eye T(E), its orientation the main camera's turned by T's linear
 * part - and shown inside the outline the entrance makes on the screen.
 *
 * HOW. Render to texture, which needs nothing past OpenGL 1.1 and so works on every driver the client runs on, the
 * software rasteriser of the terminal front end included (it has no stencil buffer). At the start of the frame's
 * world pass (game.c's render_world_pass calls views_hook first) each portal in view gets its own pass: the remote
 * camera is put in place (a copy of the view entity standing at the remote eye: rw_view_entity answers it, so the
 * sky, the fog, the clouds, the weather, the chunk walk and every entity renderer use it without knowing), the pass
 * is drawn into the back buffer clipped by the scissor to the bounding box of the portal's outline, and that box is
 * copied into a texture. Then the frame's own pass clears the screen and draws as ever, and when its opaque world and
 * entities are down, each portal's outline - the entrance rectangle projected, clipped to the near plane and to the
 * screen (or to the outline of the portal it is seen through) - is drawn as a polygon with that texture, at the depth
 * of the entrance plane, so that whatever stands in front of the portal still hides it and whatever stood behind it
 * is covered (composite_hook). The texture is read at the window position of each pixel: the remote pass was drawn
 * with the same viewport and projection, so pixel (x, y) of the texture is what the portal shows at pixel (x, y).
 *
 * RECURSION. The remote pass is render_world_pass itself, so it runs views_hook for the portals visible from the
 * remote camera before it draws: a corridor that loops through a portal onto itself shows itself again, inside the
 * first view, to the depth the portal allows (Portal.depth, at most PV_MAX_DEPTH), with no more than PV_MAX_VIEWS
 * passes in a frame and PV_MAX_KIDS portals per view (the nearest). Past the last level a portal is filled with its
 * tint. Each level's cumulative transform G (from the main camera's space) gives its camera; every level's portals are
 * found by projecting with that level's own matrices.
 *
 * CLIPPING. What lies between the remote eye and the exit plane - the wall behind a doorway - must not show: the
 * remote pass's projection has its near plane replaced by the exit plane (Lengyel's oblique near-plane clip), which
 * any GL, the software one included, clips against as it clips against the near plane. The remote chunk walk is
 * started from the sections the exit lies in and does without the occlusion graph (chunks_portal_view), and the
 * frustum it and the entity renderers cull by has its side planes through the remote eye and the exit's edges.
 *
 * THE EYE AT THE PLANE. Between the frame the eye reaches the entrance plane and the frame it is carried through,
 * the entrance can be nearer than the near plane (0.05): clipped by it, the outline would vanish and show what is
 * behind the portal for a frame. Within PV_NEAR of the plane and over the rectangle the outline is therefore made
 * from the rays alone (no near clip) and drawn at depth 0 in front of everything - nothing can stand between the eye
 * and a plane that near.
 *
 * ENTITIES. The local player is drawn in a remote pass (its camera is elsewhere: seeing yourself through a portal),
 * except where the camera would be inside its head. Anything straddling a portal - half through - is drawn again on
 * the other side through the transform (ghosts_hook), the half on the wrong side of the plane clipped away by the
 * same oblique plane or covered by the outline. A mirror's transform is a reflection: its pass is drawn with the
 * front faces wound the other way (glFrontFace).
 *
 * COST. Nothing here runs until a world has a portal set (the hooks are installed with the first one: portal.c):
 * game.c's calls are NULL tests. With portals and none in view, views_hook projects each portal's four corners. */
#include "portal.h"
#include "render.h"
#include "render_world.h"
#include "render_mobs.h"
#include "entity.h"
#include "game.h"
#include "options.h"
#include "player.h"
#include "platform.h"
#include "util.h"
#include "world.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define PV_MAX_DEPTH 6       /* levels of portals inside portals */
#define PV_MAX_VIEWS 16      /* remote passes in a frame */
#define PV_MAX_KIDS 4        /* portals shown in one view (the nearest); the rest get their tint */
#define PV_NEAR 0.15         /* the eye this near an entrance plane (and over it) is "at" the portal */
#define PV_POLY 24

/* game.c's calls (portal.h) */
void (*g_portal_views_hook)(struct Game *g, float partial, int pass, void (*pass_fn)(struct Game *, float, int));
void (*g_portal_frustum_hook)(Frustum *f);
void (*g_portal_ghosts_hook)(float partial);
void (*g_portal_composite_hook)(float partial);

typedef struct PvPoly { int n; double v[PV_POLY][3]; } PvPoly;   /* window x, y and depth (0..1) */

typedef struct PvItem {
    int portal;            /* the portal's id */
    PvPoly poly;             /* its outline in this level's window */
    int tex;               /* the slot of its view, -1: drawn with its tint */
    int near;              /* the eye is at its plane: drawn in front of everything */
    int bx, by, bw, bh;    /* the box its view was copied from */
    float tint[3];
} PvItem;

typedef struct PvLevel {
    double B[9], Bt[3];    /* the cumulative transform from the main camera's space: x -> B x + Bt */
    double eye[3], feet[3];
    int via;               /* the portal this level is seen through (0 at level 0) */
    int mirrored;          /* det B < 0 */
    PvPoly clip;             /* where this level is on the screen */
    int sx, sy, sw, sh;    /* and its bounding box (the scissor) */
    double M[16], P[16];   /* the camera's modelview (camera-relative, as rw_setup_camera's) and projection */
    int max_depth;         /* the deepest level a view started at level 1 may reach */
    PvItem items[PV_MAX_KIDS];
    int nitems;
    Entity proxy;          /* the camera (levels > 0) */
} PvLevel;

static PvLevel g_lv[PV_MAX_DEPTH + 1];
static int g_depth;                     /* the level being drawn */
static int g_views;                     /* remote passes this frame */
static float g_eye_h;
static int g_vp[4];
static World *g_world;
static Entity *g_real_view;             /* the main camera's view entity */
static GLuint g_tex[PV_MAX_DEPTH + 1][PV_MAX_KIDS];
static int g_tex_w[PV_MAX_DEPTH + 1][PV_MAX_KIDS], g_tex_h[PV_MAX_DEPTH + 1][PV_MAX_KIDS];

/* ------------------------------------------------------------------ small maths */

static double dot3(const double *a, const double *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static void mat3_mul(const double *a, const double *b, double *o) {   /* row-major 3x3: o = a b */
    double t[9];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) t[i * 3 + j] = a[i * 3] * b[j] + a[i * 3 + 1] * b[3 + j] + a[i * 3 + 2] * b[6 + j];
    memcpy(o, t, sizeof t);
}
static void mat3_vec(const double *m, const double *v, double *o) {
    double x = m[0] * v[0] + m[1] * v[1] + m[2] * v[2], y = m[3] * v[0] + m[4] * v[1] + m[5] * v[2],
           z = m[6] * v[0] + m[7] * v[1] + m[8] * v[2];
    o[0] = x; o[1] = y; o[2] = z;
}
static double mat3_det(const double *m) {
    return m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) + m[2] * (m[3] * m[7] - m[4] * m[6]);
}
static int mat3_inv(const double *m, double *o) {
    double d = mat3_det(m);
    if (fabs(d) < 1e-12) return 0;
    double t[9] = {
        (m[4] * m[8] - m[5] * m[7]) / d, (m[2] * m[7] - m[1] * m[8]) / d, (m[1] * m[5] - m[2] * m[4]) / d,
        (m[5] * m[6] - m[3] * m[8]) / d, (m[0] * m[8] - m[2] * m[6]) / d, (m[2] * m[3] - m[0] * m[5]) / d,
        (m[3] * m[7] - m[4] * m[6]) / d, (m[1] * m[6] - m[0] * m[7]) / d, (m[0] * m[4] - m[1] * m[3]) / d};
    memcpy(o, t, sizeof t);
    return 1;
}
/* column-major 4x4 */
static void mat4_mul(const double *a, const double *b, double *o) {
    double t[16];
    for (int c = 0; c < 4; c++)
        for (int r = 0; r < 4; r++) {
            double s = 0.0;
            for (int k = 0; k < 4; k++) s += a[k * 4 + r] * b[c * 4 + k];
            t[c * 4 + r] = s;
        }
    memcpy(o, t, sizeof t);
}
static void mat4_affine(const double *lin, const double *tr, double *o) {   /* row-major 3x3 + translation */
    memset(o, 0, sizeof(double) * 16);
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) o[c * 4 + r] = lin[r * 3 + c];
        o[12 + r] = tr ? tr[r] : 0.0;
    }
    o[15] = 1.0;
}
static void mat4_vec(const double *m, const double *v, double *o) {
    for (int r = 0; r < 4; r++) o[r] = m[r] * v[0] + m[4 + r] * v[1] + m[8 + r] * v[2] + m[12 + r] * v[3];
}
static int mat4_inv(const double *m, double *out) {
    double inv[16];
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    double det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (det == 0.0) return 0;
    for (int i = 0; i < 16; i++) out[i] = inv[i] / det;
    return 1;
}

/* Lengyel's oblique near plane: the projection's near plane becomes c (eye space, the camera on its negative side) */
static void oblique(double *P, const double c[4]) {
    double Pi[16];
    if (!mat4_inv(P, Pi)) return;
    double qc[4] = {c[0] > 0.0 ? 1.0 : c[0] < 0.0 ? -1.0 : 0.0, c[1] > 0.0 ? 1.0 : c[1] < 0.0 ? -1.0 : 0.0, 1.0, 1.0}, q[4];
    mat4_vec(Pi, qc, q);
    double cq = c[0] * q[0] + c[1] * q[1] + c[2] * q[2] + c[3] * q[3];
    if (fabs(cq) < 1e-12) return;
    double r4[4] = {P[3], P[7], P[11], P[15]};
    double a = 2.0 * (r4[0] * q[0] + r4[1] * q[1] + r4[2] * q[2] + r4[3] * q[3]) / cq;
    for (int k = 0; k < 4; k++) P[k * 4 + 2] = a * c[k] - r4[k];
}

/* ------------------------------------------------------------------ polygons */

/* v[k] >= 0 inside: Sutherland-Hodgman on 4D clip-space points (x, y, z, w) */
static int clip4(double (*in)[4], int n, double (*out)[4], int which) {
    int m = 0;
    for (int i = 0; i < n && m < PV_POLY - 1; i++) {
        double *a = in[i], *b = in[(i + 1) % n];
        double da = which ? a[3] - 1e-6 : a[2] + a[3], db = which ? b[3] - 1e-6 : b[2] + b[3];
        if (da >= 0.0) { memcpy(out[m++], a, sizeof(double) * 4); }
        if ((da >= 0.0) != (db >= 0.0)) {
            double t = da / (da - db);
            for (int k = 0; k < 4; k++) out[m][k] = a[k] + (b[k] - a[k]) * t;
            m++;
        }
    }
    return m;
}

/* the 2D polygon s clipped to the convex polygon c (both window coordinates; depth interpolated along) */
static void clip_poly(PvPoly *s, const PvPoly *c) {
    if (c->n < 3) { s->n = 0; return; }
    double area = 0.0;
    for (int i = 0; i < c->n; i++) {
        const double *a = c->v[i], *b = c->v[(i + 1) % c->n];
        area += a[0] * b[1] - b[0] * a[1];
    }
    double sg = area >= 0.0 ? 1.0 : -1.0;
    for (int e = 0; e < c->n && s->n > 0; e++) {
        const double *p0 = c->v[e], *p1 = c->v[(e + 1) % c->n];
        double ex = p1[0] - p0[0], ey = p1[1] - p0[1];
        PvPoly o;
        o.n = 0;
        for (int i = 0; i < s->n && o.n < PV_POLY - 1; i++) {
            const double *a = s->v[i], *b = s->v[(i + 1) % s->n];
            double da = sg * (ex * (a[1] - p0[1]) - ey * (a[0] - p0[0])), db = sg * (ex * (b[1] - p0[1]) - ey * (b[0] - p0[0]));
            if (da >= 0.0) memcpy(o.v[o.n++], a, sizeof(double) * 3);
            if ((da >= 0.0) != (db >= 0.0)) {
                double t = da / (da - db);
                for (int k = 0; k < 3; k++) o.v[o.n][k] = a[k] + (b[k] - a[k]) * t;
                o.n++;
            }
        }
        *s = o;
    }
    if (s->n < 3) s->n = 0;
}

static void rect_poly(PvPoly *p, double x0, double y0, double x1, double y1) {
    p->n = 4;
    p->v[0][0] = x0; p->v[0][1] = y0; p->v[1][0] = x1; p->v[1][1] = y0;
    p->v[2][0] = x1; p->v[2][1] = y1; p->v[3][0] = x0; p->v[3][1] = y1;
    for (int i = 0; i < 4; i++) p->v[i][2] = 0.0;
}

static double poly_area(const PvPoly *p) {
    double a = 0.0;
    for (int i = 0; i < p->n; i++) {
        const double *u = p->v[i], *v = p->v[(i + 1) % p->n];
        a += u[0] * v[1] - v[0] * u[1];
    }
    return fabs(a) * 0.5;
}

static void portal_corners(const PortalFrame *f, double hw, double hh, double c[4][3]) {
    static const int S[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
    for (int i = 0; i < 4; i++)
        for (int k = 0; k < 3; k++) c[i][k] = f->o[k] + S[i][0] * hw * f->r[k] + S[i][1] * hh * f->u[k];
}

/* the outline of portal q's entrance in level L's window: 0 when none of it is seen. near: the eye is at its plane */
static int outline(const PvLevel *L, const Portal *q, PvPoly *out, int *near) {
    double c[4][3];
    portal_corners(&q->in, q->hw, q->hh, c);
    double rel[3] = {L->eye[0] - q->in.o[0], L->eye[1] - q->in.o[1], L->eye[2] - q->in.o[2]};
    double d = dot3(rel, q->in.n);
    if (!(d > 0.0)) return 0;                       /* one-sided: from behind it is not there */
    *near = d < PV_NEAR && fabs(dot3(rel, q->in.r)) < q->hw + PV_NEAR && fabs(dot3(rel, q->in.u)) < q->hh + PV_NEAR;
    double MP[16], cl[PV_POLY][4], tmp[PV_POLY][4];
    mat4_mul(L->P, L->M, MP);
    for (int i = 0; i < 4; i++) {
        double y[4] = {c[i][0] - L->feet[0], c[i][1] - L->feet[1], c[i][2] - L->feet[2], 1.0};
        mat4_vec(MP, y, cl[i]);
    }
    int n = 4;
    if (!*near) { n = clip4(cl, n, tmp, 0); memcpy(cl, tmp, sizeof(double) * 4 * (size_t)n); }
    n = clip4(cl, n, tmp, 1);
    if (n < 3) return 0;
    out->n = n;
    for (int i = 0; i < n; i++) {
        double w = tmp[i][3];
        double x = tmp[i][0] / w, y = tmp[i][1] / w, z = tmp[i][2] / w;
        /* far outside the screen (a ray nearly along the plane): clamp before the 2D clip, which keeps the shape */
        if (x > 1e6) x = 1e6;
        if (x < -1e6) x = -1e6;
        if (y > 1e6) y = 1e6;
        if (y < -1e6) y = -1e6;
        out->v[i][0] = g_vp[0] + (x + 1.0) * 0.5 * g_vp[2];
        out->v[i][1] = g_vp[1] + (y + 1.0) * 0.5 * g_vp[3];
        out->v[i][2] = *near ? 0.0 : (z + 1.0) * 0.5;
    }
    clip_poly(out, &L->clip);
    return out->n >= 3;
}

/* ------------------------------------------------------------------ the levels */

static void level_camera_matrices(PvLevel *K, const PvLevel *L0, const Portal *via) {
    /* M_k = M_0 Tr(0, h, 0) B^-1 Tr(0, -h, 0): the main camera's orientation turned by the inverse of the transform,
     * for camera-relative coordinates measured from feet = eye - (0, h, 0) */
    double Bi[9];
    if (!mat3_inv(K->B, Bi)) memcpy(Bi, K->B, sizeof Bi);
    double up[3] = {0.0, g_eye_h, 0.0}, t[3];
    mat3_vec(Bi, up, t);
    double tr[3] = {-t[0], -t[1], -t[2]};
    double A[16], Tu[16];
    mat4_affine(Bi, tr, A);
    double I[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    mat4_affine(I, up, Tu);
    mat4_mul(L0->M, Tu, K->M);
    mat4_mul(K->M, A, K->M);
    memcpy(K->P, L0->P, sizeof K->P);
    /* the exit plane in eye space, the camera behind it: the oblique near plane, unless the eye is all but on it */
    double n[3] = {via->out.n[0], via->out.n[1], via->out.n[2]};
    double pl[4] = {n[0], n[1], n[2], dot3(n, K->feet) - dot3(n, via->out.o)};   /* camera-relative */
    double Mi[16];
    if (!mat4_inv(K->M, Mi)) return;
    double ce[4];
    for (int j = 0; j < 4; j++) ce[j] = pl[0] * Mi[j * 4] + pl[1] * Mi[j * 4 + 1] + pl[2] * Mi[j * 4 + 2] + pl[3] * Mi[j * 4 + 3];
    double len = sqrt(ce[0] * ce[0] + ce[1] * ce[1] + ce[2] * ce[2]);
    if (len > 0.0 && ce[3] < -0.1 * len) oblique(K->P, ce);
}

static void level_proxy(PvLevel *K, const Entity *real, float partial) {
    Entity *e = &K->proxy;
    *e = *real;
    e->posX = e->lastTickPosX = e->prevPosX = K->feet[0];
    e->posY = e->lastTickPosY = e->prevPosY = K->feet[1];
    e->posZ = e->lastTickPosZ = e->prevPosZ = K->feet[2];
    /* the box moved by hand: entity_set_position would put the copy in the world's entity grid */
    float hw = e->width / 2.0f;
    e->bb = aabb(K->feet[0] - hw, K->feet[1], K->feet[2] - hw, K->feet[0] + hw, K->feet[1] + e->height, K->feet[2] + hw);
    Vec3d lk = entity_look(real, partial);
    double v[3] = {lk.x, lk.y, lk.z}, o[3];
    mat3_vec(K->B, v, o);
    double l = sqrt(dot3(o, o));
    if (l > 1e-9) {
        o[0] /= l; o[1] /= l; o[2] /= l;
        float pitch = (float)(-asin(o[1] < -1.0 ? -1.0 : o[1] > 1.0 ? 1.0 : o[1]) * 180.0 / M_PI);
        float yaw = (float)(atan2(-o[0], o[2]) * 180.0 / M_PI);
        e->rotationYaw = e->prevRotationYaw = e->rotationYawHead = e->prevRotationYawHead = yaw;
        e->rotationPitch = e->prevRotationPitch = pitch;
    }
}

/* the sections the exit lies in: where the remote walk starts */
static int exit_seeds(const Portal *q, int (*seeds)[3]) {
    double c[4][3];
    portal_corners(&q->out, q->hw * q->scale, q->hh * q->scale, c);
    int n = 0;
    for (int i = 0; i < 5; i++) {
        const double *p = i < 4 ? c[i] : q->out.o;
        int s[3] = {(int)floor(p[0]) >> 4, (int)floor(p[1]) >> 4, (int)floor(p[2]) >> 4};
        int k = 0;
        while (k < n && memcmp(seeds[k], s, sizeof s)) k++;
        if (k == n) { memcpy(seeds[n], s, sizeof s); n++; }
    }
    return n;
}

static void apply_level(int k) {
    PvLevel *K = &g_lv[k];
    g_rw_view_proxy = k > 0 ? &K->proxy : NULL;
    g_rm_portal_view = k > 0;
    glFrontFace(K->mirrored ? GL_CW : GL_CCW);
    if (k > 0) {
        glEnable(GL_SCISSOR_TEST);
        glScissor(K->sx, K->sy, K->sw, K->sh);
    } else {
        glDisable(GL_SCISSOR_TEST);
    }
}

/* rw_setup_camera's last step in a remote pass */
static void camera_override(void) {
    if (g_depth <= 0) return;
    const PvLevel *K = &g_lv[g_depth];
    glMatrixMode(GL_PROJECTION);
    glLoadMatrixd(K->P);
    glMatrixMode(GL_MODELVIEW);
    glLoadMatrixd(K->M);
}

static void copy_to_texture(int k, int i, int bx, int by, int bw, int bh) {
    if (!g_tex[k][i]) glGenTextures(1, &g_tex[k][i]);
    glBindTexture(GL_TEXTURE_2D, g_tex[k][i]);
    if (g_tex_w[k][i] < bw || g_tex_h[k][i] < bh) {
        int tw = 1, th = 1;
        while (tw < bw) tw <<= 1;
        while (th < bh) th <<= 1;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, tw, th, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        g_tex_w[k][i] = tw;
        g_tex_h[k][i] = th;
    }
#ifdef SC_SOFTGL
    /* the software rasteriser has no glCopyTexSubImage2D: the same bytes through client memory */
    static uint8_t *buf;
    static size_t cap;
    size_t need = (size_t)bw * (size_t)bh * 4;
    if (need > cap) { cap = need; buf = xrealloc(buf, cap); }
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glReadPixels(bx, by, bw, bh, GL_RGBA, GL_UNSIGNED_BYTE, buf);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, bw, bh, GL_RGBA, GL_UNSIGNED_BYTE, buf);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
#else
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, bx, by, bw, bh);
#endif
}

typedef struct PvCand { const Portal *q; PvPoly poly; int near; double d2; } PvCand;
static int cmp_cand(const void *a, const void *b) {
    double x = ((const PvCand *)a)->d2, y = ((const PvCand *)b)->d2;
    return x < y ? -1 : x > y;
}

/* render_world_pass's first step: the views of the portals this level sees, each drawn by a pass of its own and kept
 * in a texture for composite_hook */
static void views_hook(Game *g, float partial, int pass, void (*pass_fn)(Game *, float, int)) {
    PvLevel *L = &g_lv[g_depth];
    L->nitems = 0;
    World *w = g->world;
    Player *pl = g->player;
    if (!w || !pl || !w->portals || !w->portals->n) return;
    PortalSet *set = w->portals;
    if (g_depth == 0) {
        /* the main camera, as this pass is about to set it up */
        g_world = w;
        g_views = 0;
        g_real_view = rw_view_entity(pl);
        g_eye_h = rw_camera_eye_height(pl, partial);
        rw_setup_camera(w, pl, partial, g->display_width, g->display_height);
        float m[16], p[16];
        glGetFloatv(GL_MODELVIEW_MATRIX, m);
        glGetFloatv(GL_PROJECTION_MATRIX, p);
        for (int i = 0; i < 16; i++) { L->M[i] = m[i]; L->P[i] = p[i]; }
        g_vp[0] = 0; g_vp[1] = 0; g_vp[2] = g->display_width; g_vp[3] = g->display_height;
        rw_view_pos(pl, partial, &L->feet[0], &L->feet[1], &L->feet[2]);
        L->eye[0] = L->feet[0]; L->eye[1] = L->feet[1] + g_eye_h; L->eye[2] = L->feet[2];
        static const double I[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
        memcpy(L->B, I, sizeof L->B);
        memset(L->Bt, 0, sizeof L->Bt);
        L->via = 0;
        L->mirrored = 0;
        L->max_depth = PV_MAX_DEPTH;
        rect_poly(&L->clip, g_vp[0], g_vp[1], g_vp[0] + g_vp[2], g_vp[1] + g_vp[3]);
        L->sx = g_vp[0]; L->sy = g_vp[1]; L->sw = g_vp[2]; L->sh = g_vp[3];
    }
    /* the portals this level sees, nearest first */
    PvCand cand[PV_MAX_KIDS * 2];
    int nc = 0;
    double far2 = (double)(g_options.render_distance * 16) * (double)(g_options.render_distance * 16);
    const Portal *via = L->via ? portal_find(w, L->via) : NULL;
    for (int i = 0; i < set->n; i++) {
        const Portal *q = &set->p[i];
        if (!(q->flags & PORTAL_VISIBLE)) continue;
        double rel[3] = {q->in.o[0] - L->eye[0], q->in.o[1] - L->eye[1], q->in.o[2] - L->eye[2]};
        double d2 = dot3(rel, rel);
        if (d2 > far2) continue;
        if (via) {   /* beyond the exit this level is seen through, or clipped away */
            double c[4][3];
            int ahead = 0;
            portal_corners(&q->in, q->hw, q->hh, c);
            for (int k = 0; k < 4; k++) {
                double r2[3] = {c[k][0] - via->out.o[0], c[k][1] - via->out.o[1], c[k][2] - via->out.o[2]};
                if (dot3(r2, via->out.n) > 0.0) ahead = 1;
            }
            if (!ahead) continue;
        }
        PvCand cd;
        if (!outline(L, q, &cd.poly, &cd.near)) continue;
        if (poly_area(&cd.poly) < 1.0) continue;
        cd.q = q;
        cd.d2 = d2;
        /* the nearest ones are kept: the farthest goes when there is no room */
        if (nc < PV_MAX_KIDS * 2) cand[nc++] = cd;
        else {
            int far = 0;
            for (int k = 1; k < nc; k++) if (cand[k].d2 > cand[far].d2) far = k;
            if (cand[far].d2 > d2) cand[far] = cd;
        }
    }
    if (!nc) return;
    qsort(cand, (size_t)nc, sizeof *cand, cmp_cand);
    if (nc > PV_MAX_KIDS) nc = PV_MAX_KIDS;
    for (int i = 0; i < nc; i++) {
        const Portal *q = cand[i].q;
        PvItem *it = &L->items[L->nitems++];
        it->portal = q->id;
        it->poly = cand[i].poly;
        it->near = cand[i].near;
        it->tex = -1;
        for (int k = 0; k < 3; k++) it->tint[k] = q->tint[k];
        int limit = g_depth == 0 ? (q->depth < PV_MAX_DEPTH ? q->depth : PV_MAX_DEPTH) : L->max_depth;
        if (g_depth >= limit || g_views >= PV_MAX_VIEWS) continue;
        /* the box of the outline, in whole pixels inside the viewport */
        double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
        for (int k = 0; k < it->poly.n; k++) {
            if (it->poly.v[k][0] < x0) x0 = it->poly.v[k][0];
            if (it->poly.v[k][0] > x1) x1 = it->poly.v[k][0];
            if (it->poly.v[k][1] < y0) y0 = it->poly.v[k][1];
            if (it->poly.v[k][1] > y1) y1 = it->poly.v[k][1];
        }
        int bx = (int)floor(x0), by = (int)floor(y0), bx1 = (int)ceil(x1), by1 = (int)ceil(y1);
        if (bx < g_vp[0]) bx = g_vp[0];
        if (by < g_vp[1]) by = g_vp[1];
        if (bx1 > g_vp[0] + g_vp[2]) bx1 = g_vp[0] + g_vp[2];
        if (by1 > g_vp[1] + g_vp[3]) by1 = g_vp[1] + g_vp[3];
        if (bx1 - bx < 1 || by1 - by < 1) continue;
        /* the next level: its transform, camera, clip region */
        PvLevel *K = &g_lv[g_depth + 1];
        mat3_mul(q->a, L->B, K->B);
        mat3_vec(q->a, L->Bt, K->Bt);
        for (int k = 0; k < 3; k++) K->Bt[k] += q->t[k];
        portal_point(q, L->eye, K->eye);
        K->feet[0] = K->eye[0]; K->feet[1] = K->eye[1] - g_eye_h; K->feet[2] = K->eye[2];
        K->via = q->id;
        K->mirrored = mat3_det(K->B) < 0.0;
        K->clip = it->poly;
        K->sx = bx; K->sy = by; K->sw = bx1 - bx; K->sh = by1 - by;
        K->max_depth = limit;
        level_camera_matrices(K, &g_lv[0], q);
        level_proxy(K, g_real_view, partial);
        int seeds[8][3], ns = exit_seeds(q, seeds);
        g_views++;
        g_depth++;
        apply_level(g_depth);
        chunks_portal_view((const int (*)[3])seeds, ns);
        pass_fn(g, partial, pass);
        chunks_portal_view(NULL, 0);
        copy_to_texture(g_depth, i, bx, by, bx1 - bx, by1 - by);
        g_depth--;
        apply_level(g_depth);
        glDepthMask(GL_TRUE);
        glDisable(GL_BLEND);
        glEnable(GL_DEPTH_TEST);
        it->tex = i;
        it->bx = bx; it->by = by; it->bw = bx1 - bx; it->bh = by1 - by;
    }
}

/* the frustum of a remote pass: its side planes through the remote eye and the exit's edges (camera-relative) */
static void frustum_hook(Frustum *f) {
    if (g_depth <= 0 || !g_world) return;
    const PvLevel *K = &g_lv[g_depth];
    const Portal *q = portal_find(g_world, K->via);
    if (!q) return;
    double c[4][3], e[3] = {0.0, g_eye_h, 0.0}, ctr[3];
    portal_corners(&q->out, q->hw * q->scale, q->hh * q->scale, c);
    for (int k = 0; k < 4; k++)
        for (int j = 0; j < 3; j++) c[k][j] -= K->feet[j];
    for (int j = 0; j < 3; j++) ctr[j] = q->out.o[j] - K->feet[j] + q->out.n[j];
    for (int k = 0; k < 4; k++) {
        const double *a = c[k], *b = c[(k + 1) % 4];
        double u[3] = {a[0] - e[0], a[1] - e[1], a[2] - e[2]}, v[3] = {b[0] - e[0], b[1] - e[1], b[2] - e[2]};
        double n[3] = {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};
        double l = sqrt(dot3(n, n));
        if (!(l > 1e-12)) continue;
        n[0] /= l; n[1] /= l; n[2] /= l;
        double d = -dot3(n, e);
        if (dot3(n, ctr) + d < 0.0) { n[0] = -n[0]; n[1] = -n[1]; n[2] = -n[2]; d = -d; }
        f->p[k][0] = (float)n[0]; f->p[k][1] = (float)n[1]; f->p[k][2] = (float)n[2]; f->p[k][3] = (float)d;
    }
}

/* how much of e's box lies past a portal plane, and whether it straddles the rectangle */
static int straddles(const Entity *e, const PortalFrame *f, double hw, double hh) {
    double c[3] = {(e->bb.minX + e->bb.maxX) * 0.5, (e->bb.minY + e->bb.maxY) * 0.5, (e->bb.minZ + e->bb.maxZ) * 0.5};
    double ext[3] = {(e->bb.maxX - e->bb.minX) * 0.5, (e->bb.maxY - e->bb.minY) * 0.5, (e->bb.maxZ - e->bb.minZ) * 0.5};
    double rel[3] = {c[0] - f->o[0], c[1] - f->o[1], c[2] - f->o[2]};
    double rad = ext[0] * fabs(f->n[0]) + ext[1] * fabs(f->n[1]) + ext[2] * fabs(f->n[2]);
    if (fabs(dot3(rel, f->n)) > rad) return 0;
    double rr = ext[0] * fabs(f->r[0]) + ext[1] * fabs(f->r[1]) + ext[2] * fabs(f->r[2]);
    double ru = ext[0] * fabs(f->u[0]) + ext[1] * fabs(f->u[1]) + ext[2] * fabs(f->u[2]);
    return fabs(dot3(rel, f->r)) <= hw + rr && fabs(dot3(rel, f->u)) <= hh + ru;
}

static void draw_ghost(Entity *e, const Portal *q, int inverse, const double feet[3], float partial) {
    /* xf(Y) = A Y + (T(V) - V), V the camera feet the entity renderers measure from */
    double lin[9], tv[3];
    memcpy(lin, inverse ? q->ai : q->a, sizeof lin);
    if (inverse) portal_point_inv(q, feet, tv); else portal_point(q, feet, tv);
    for (int k = 0; k < 3; k++) tv[k] -= feet[k];
    double xf[16];
    mat4_affine(lin, tv, xf);
    render_world_entity_xf(e, xf, partial);
}

/* render_world_pass, after the entities: what is half through a portal, drawn again on the other side */
static void ghosts_hook(float partial) {
    World *w = g_game.world;
    if (!w || !w->portals || !w->portals->n) return;
    const PvLevel *L = &g_lv[g_depth];
    Entity *self = g_game.player ? &g_game.player->e : NULL;
    const Portal *via = L->via ? portal_find(w, L->via) : NULL;
    int n = world_entity_count(w);
    for (int i = 0; i < n; i++) {
        Entity *e = world_entity_at(w, i);
        if (e->isDead || e->removed) continue;
        /* through the portal this level is seen through: what is half into its entrance shows past its exit (not
         * the local player: the camera is where its head goes) */
        if (via && e != self && straddles(e, &via->in, via->hw, via->hh)) draw_ghost(e, via, 0, L->feet, partial);
        /* at the portals this level sees: what is half out of an exit shows at the entrance */
        for (int k = 0; k < L->nitems; k++) {
            const Portal *q = portal_find(w, L->items[k].portal);
            if (!q || (q->flags & PORTAL_MIRROR)) continue;
            if (straddles(e, &q->out, q->hw * q->scale, q->hh * q->scale)) draw_ghost(e, q, 1, L->feet, partial);
        }
    }
}

/* render_world_pass, after the opaque world and the entities: each portal's outline with its view (or its tint) */
static void composite_hook(float partial) {
    (void)partial;
    PvLevel *L = &g_lv[g_depth];
    if (!L->nitems) return;
    glPushAttrib(GL_ENABLE_BIT | GL_DEPTH_BUFFER_BIT | GL_CURRENT_BIT | GL_COLOR_BUFFER_BIT | GL_TEXTURE_BIT);
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    glOrtho(0.0, (double)g_vp[2], 0.0, (double)g_vp[3], -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();
    glDisable(GL_FOG);
    glDisable(GL_LIGHTING);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
    for (int i = 0; i < L->nitems; i++) {
        const PvItem *it = &L->items[i];
        int k = g_depth + 1;
        glDepthFunc(it->near ? GL_ALWAYS : GL_LEQUAL);
        if (it->tex >= 0) {
            glEnable(GL_TEXTURE_2D);
            glBindTexture(GL_TEXTURE_2D, g_tex[k][it->tex]);
            glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
        } else {
            glDisable(GL_TEXTURE_2D);
            glColor4f(it->tint[0], it->tint[1], it->tint[2], 1.0f);
        }
        double tw = it->tex >= 0 ? (double)g_tex_w[k][it->tex] : 1.0, th = it->tex >= 0 ? (double)g_tex_h[k][it->tex] : 1.0;
        glBegin(GL_POLYGON);
        for (int v = 0; v < it->poly.n; v++) {
            double x = it->poly.v[v][0], y = it->poly.v[v][1], z = it->poly.v[v][2];
            if (it->tex >= 0) glTexCoord2d((x - it->bx) / tw, (y - it->by) / th);
            glVertex3d(x - g_vp[0], y - g_vp[1], 1.0 - 2.0 * z);
        }
        glEnd();
    }
    glDepthFunc(GL_LEQUAL);
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();
    glPopAttrib();
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
}

/* ------------------------------------------------------------------ the roll of a gravity region */

/* the roll the camera turns to in a gravity region, eased in and out, and upside down the eye where the feet are
 * (the box stands on the ceiling head first): called once or twice a frame, which the easing does not mind */
static float roll_hook(Player *p, float partial, float *eye) {
    static float cur;
    static double last;
    World *w = p ? p->e.world : NULL;
    float target = 0.0f;
    if (w && w->portals && w->portals->ng) {
        double x, y, z;
        rw_view_pos(p, partial, &x, &y, &z);
        target = portal_roll_at(w, x, y + p->e.height * 0.5, z);
    }
    double now = plat_time(), dt = last > 0.0 ? now - last : 0.0;
    last = now;
    if (dt > 0.25) dt = 0.25;
    float k = (float)(dt * 6.0);
    if (k > 1.0f) k = 1.0f;
    cur += (target - cur) * k;
    if (fabsf(target - cur) < 0.01f) cur = target;
    if (eye && p && w && w->portals && w->portals->ng) {
        float f = fabsf(cur) / 180.0f;
        if (f > 1.0f) f = 1.0f;
        if (portal_gravity(&p->e) < 0.0 || f > 0.0f) *eye += (p->e.height - 2.0f * *eye) * f;
    }
    return cur;
}

void render_portal_install(void) {
    g_portal_views_hook = views_hook;
    g_portal_frustum_hook = frustum_hook;
    g_portal_ghosts_hook = ghosts_hook;
    g_portal_composite_hook = composite_hook;
    g_rw_camera_override = camera_override;
    g_rw_roll_hook = roll_hook;
}
