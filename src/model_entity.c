/* model_entity.c - ModelBase / ModelRenderer / ModelBox / TexturedQuad port (display lists), the model registry,
 * entity accessor fallbacks, and ModelBiped / ModelPlayer / ModelZombie / ModelSkeleton. */
#include "model_entity.h"
#include "player.h"
#include "util.h"
#include "ultrafps.h"     /* Batched Models */
#include "render_gl.h"    /* glx_register */
#include "render_shader.h"   /* gl_caps, gl_proc_checked: the part buffer */
#include <stddef.h>
#include <stdint.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "gl_include.h"   /* <GL/gl.h>, without <windows.h> */

/* ------------------------------------------------------------------ simulation-agent interface (weak) */
const char *entity_type_name(const Entity *e) SC_WEAK;
int entity_get_int(const Entity *e, const char *key, int def) SC_WEAK;
float entity_get_float(const Entity *e, const char *key, float def) SC_WEAK;
const ItemStack *entity_equipment(const Entity *e, int slot) SC_WEAK;
const ItemStack *entity_display_item(const Entity *e) SC_WEAK;

const ItemStack *ent_display_item(const Entity *e) {
    static const ItemStack empty = {0, 0, 0, NULL, 0, 0};
    const ItemStack *s = entity_display_item ? entity_display_item(e) : NULL;
    return s ? s : &empty;
}
const char *entity_get_string(const Entity *e, const char *key, const char *def) SC_WEAK;

const char *ent_type(const Entity *e) {
    const char *n = entity_type_name ? entity_type_name(e) : NULL;
    if (n) return n;
    switch (e->kind) {
    case ENT_PLAYER: return "minecraft:player";
    case ENT_ITEM: return "minecraft:item";
    case ENT_XP_ORB: return "minecraft:xp_orb";
    case ENT_FALLING_BLOCK: return "minecraft:falling_block";
    case ENT_TNT: return "minecraft:tnt";
    case ENT_ARROW: return "minecraft:arrow";
    default: return "";
    }
}
int ent_int(const Entity *e, const char *key, int def) { return entity_get_int ? entity_get_int(e, key, def) : def; }
float ent_float(const Entity *e, const char *key, float def) { return entity_get_float ? entity_get_float(e, key, def) : def; }
const char *ent_string(const Entity *e, const char *key) { return entity_get_string ? entity_get_string(e, key, NULL) : NULL; }
/* "is_child" is asked only when nothing answers "child" (every living entity does): the look-ups have no side
 * effects, and a renderer asks this of every mob every frame */
int ent_is_child(const Entity *e) {
    int v = ent_int(e, "child", INT_MIN);
    if (v == INT_MIN) v = ent_int(e, "is_child", 0);
    return v != 0;
}

const ItemStack *ent_equipment(const Entity *e, int slot) {
    static const ItemStack empty = {0, 0, 0, NULL, 0, 0};
    if (e->kind == ENT_PLAYER && e->player) {
        const Player *p = e->player;
        switch (slot) {
        case 0: return &p->main[p->current_item >= 0 && p->current_item < 9 ? p->current_item : 0];
        case 1: return &p->offhand;
        case 2: case 3: case 4: case 5: return &p->armor[slot - 2];
        default: return &empty;
        }
    }
    const ItemStack *s = entity_equipment ? entity_equipment(e, slot) : NULL;
    return s ? s : &empty;
}

/* ------------------------------------------------------------------ ModelRenderer */
void model_init(Model *m, const char *name, int tex_w, int tex_h) {
    memset(m, 0, sizeof *m);
    m->name = name;
    m->tex_w = tex_w;
    m->tex_h = tex_h;
    m->is_child = 1;
}

MPart *mp_new_detached(Model *m, int u, int v) {
    MPart *p = xcalloc(1, sizeof *p);
    p->show = 1;
    p->tex_w = (float)m->tex_w;
    p->tex_h = (float)m->tex_h;
    p->tex_u = u;
    p->tex_v = v;
    return p;
}

MPart *mp_new(Model *m, int u, int v) {
    MPart *p = mp_new_detached(m, u, v);
    if (m->part_count == m->part_cap) {
        m->part_cap = m->part_cap ? m->part_cap * 2 : 16;
        m->parts = xrealloc(m->parts, sizeof(MPart *) * (size_t)m->part_cap);
    }
    m->parts[m->part_count++] = p;
    return p;
}

MPart *mp_tex_offset(MPart *p, int u, int v) { p->tex_u = u; p->tex_v = v; return p; }
MPart *mp_tex_size(MPart *p, int w, int h) { p->tex_w = (float)w; p->tex_h = (float)h; return p; }
void mp_set_rp(MPart *p, float x, float y, float z) { p->rpx = x; p->rpy = y; p->rpz = z; }

void mp_add_child(MPart *p, MPart *c) {
    if (p->child_count == p->child_cap) {
        p->child_cap = p->child_cap ? p->child_cap * 2 : 4;
        p->children = xrealloc(p->children, sizeof(MPart *) * (size_t)p->child_cap);
    }
    p->children[p->child_count++] = c;
}

typedef struct { float x, y, z, u, v; } PTV;

/* TexturedQuad(vertices, u1, v1, u2, v2, tw, th) */
static void quad_make(MQuad *q, PTV a, PTV b, PTV c, PTV d, int u1, int v1, int u2, int v2, float tw, float th, int flip) {
    PTV vs[4] = {a, b, c, d};
    vs[0].u = (float)u2 / tw; vs[0].v = (float)v1 / th;
    vs[1].u = (float)u1 / tw; vs[1].v = (float)v1 / th;
    vs[2].u = (float)u1 / tw; vs[2].v = (float)v2 / th;
    vs[3].u = (float)u2 / tw; vs[3].v = (float)v2 / th;
    if (flip) { PTV t = vs[0]; vs[0] = vs[3]; vs[3] = t; t = vs[1]; vs[1] = vs[2]; vs[2] = t; }
    for (int i = 0; i < 4; i++) {
        q->p[i][0] = vs[i].x; q->p[i][1] = vs[i].y; q->p[i][2] = vs[i].z;
        q->uv[i][0] = vs[i].u; q->uv[i][1] = vs[i].v;
    }
    /* normal = (v2 - v1) x (v0 - v1), normalized (TexturedQuad.draw) */
    double ax = (double)vs[0].x - vs[1].x, ay = (double)vs[0].y - vs[1].y, az = (double)vs[0].z - vs[1].z;
    double bx = (double)vs[2].x - vs[1].x, by = (double)vs[2].y - vs[1].y, bz = (double)vs[2].z - vs[1].z;
    double nx = by * az - bz * ay, ny = bz * ax - bx * az, nz = bx * ay - by * ax;
    double len = sqrt(nx * nx + ny * ny + nz * nz);
    if (len < 1.0E-4) { nx = ny = nz = 0.0; } else { nx /= len; ny /= len; nz /= len; }
    q->n[0] = (float)nx; q->n[1] = (float)ny; q->n[2] = (float)nz;
}

MPart *mp_add_box_m(MPart *p, float x, float y, float z, int dx, int dy, int dz, float delta, int mirror) {
    int n = p->tex_u, n2 = p->tex_v, n3 = dx, n4 = dy, n5 = dz;
    float f = x, f2 = y, f3 = z;
    float f5 = x + (float)dx, f6 = y + (float)dy, f7 = z + (float)dz;
    f -= delta; f2 -= delta; f3 -= delta;
    f5 += delta; f6 += delta; f7 += delta;
    if (mirror) { float t = f5; f5 = f; f = t; }
    PTV v1 = {f, f2, f3, 0, 0}, v2 = {f5, f2, f3, 0, 8}, v3 = {f5, f6, f3, 8, 8}, v4 = {f, f6, f3, 8, 0};
    PTV v5 = {f, f2, f7, 0, 0}, v6 = {f5, f2, f7, 0, 8}, v7 = {f5, f6, f7, 8, 8}, v8 = {f, f6, f7, 8, 0};
    if (p->quad_count + 6 > p->quad_cap) {
        p->quad_cap = p->quad_cap ? p->quad_cap * 2 : 6;
        while (p->quad_cap < p->quad_count + 6) p->quad_cap *= 2;
        p->quads = xrealloc(p->quads, sizeof(MQuad) * (size_t)p->quad_cap);
    }
    float tw = p->tex_w, th = p->tex_h;
    MQuad *q = p->quads + p->quad_count;
    quad_make(&q[0], v6, v2, v3, v7, n + n5 + n3, n2 + n5, n + n5 + n3 + n5, n2 + n5 + n4, tw, th, mirror);
    quad_make(&q[1], v1, v5, v8, v4, n, n2 + n5, n + n5, n2 + n5 + n4, tw, th, mirror);
    quad_make(&q[2], v6, v5, v1, v2, n + n5, n2, n + n5 + n3, n2 + n5, tw, th, mirror);
    quad_make(&q[3], v3, v4, v8, v7, n + n5 + n3, n2 + n5, n + n5 + n3 + n3, n2, tw, th, mirror);
    quad_make(&q[4], v2, v1, v4, v3, n + n5, n2 + n5, n + n5 + n3, n2 + n5 + n4, tw, th, mirror);
    quad_make(&q[5], v5, v6, v7, v8, n + n5 + n3 + n5, n2 + n5, n + n5 + n3 + n5 + n3, n2 + n5 + n4, tw, th, mirror);
    p->quad_count += 6;
    p->box_bounds = xrealloc(p->box_bounds, sizeof(float) * 6 * (size_t)(p->box_count + 1));
    {
        float *bb = p->box_bounds + 6 * p->box_count;
        bb[0] = x; bb[1] = y; bb[2] = z; bb[3] = x + (float)dx; bb[4] = y + (float)dy; bb[5] = z + (float)dz;
    }
    p->box_count++;
    if (p->compiled) { glDeleteLists(p->list, 1); p->compiled = 0; }
    p->scale_set = 0;
    return p;
}

MPart *mp_add_box(MPart *p, float x, float y, float z, int dx, int dy, int dz, float delta) {
    return mp_add_box_m(p, x, y, z, dx, dy, dz, delta, p->mirror);
}

static void pv_append(MPart *p, float scale);

static void mp_compile(MPart *p, float scale) {
    pv_append(p, scale);
    p->list_scale = scale;
    p->scale_set = 1;
    p->list = glGenLists(1);
    glNewList(p->list, GL_COMPILE);
    glBegin(GL_QUADS);
    for (int i = 0; i < p->quad_count; i++) {
        const MQuad *q = &p->quads[i];
        glNormal3f(q->n[0], q->n[1], q->n[2]);
        for (int k = 0; k < 4; k++) {
            if (p->vnormals) glNormal3fv(p->vnormals + (i * 4 + k) * 3);
            glTexCoord2f(q->uv[k][0], q->uv[k][1]);
            glVertex3f(q->p[k][0] * scale, q->p[k][1] * scale, q->p[k][2] * scale);
        }
    }
    glEnd();
    glEndList();
    p->compiled = 1;
}

/* ---- the parts in one vertex buffer ("partvbo"). A display list per part, as ModelRenderer.compileDisplayList makes
 * them, is a buffer of its own to this driver: every glCallList binds it and sets up its vertex format again, a
 * cost on top of the new modelview each part draws under. The same quads also go into one shared buffer object when
 * a part is compiled, and a part is drawn from it with glDrawArrays - the vertices, normals and texture coordinates
 * the list holds (glNormal3f per quad is every vertex's normal), in the list's order, with no colour array, so the
 * current colour is used as the list uses it. The arrays are set up at a render's first part and taken down when
 * the outermost model_render / mp_render returns (nothing else is drawn inside one: model_entity*.c's render
 * functions draw parts and change state only), and the list's side effect - the last normal and texture coordinate
 * stay current - is made then by hand. The display lists are still compiled, for the switch (SC_GLOFF=partvbo, the
 * script's "glpath partvbo 0|1") and for a GL without buffer objects, which keeps them. */
typedef struct { float x, y, z, u, v, nx, ny, nz; } PvVertex;
typedef void (APIENTRY *PFNPvGenBuffers)(GLsizei, GLuint *);
typedef void (APIENTRY *PFNPvBindBuffer)(GLenum, GLuint);
typedef void (APIENTRY *PFNPvBufferData)(GLenum, ptrdiff_t, const void *, GLenum);
typedef void (APIENTRY *PFNPvBufferSubData)(GLenum, ptrdiff_t, ptrdiff_t, const void *);
typedef void (APIENTRY *PFNPvClientActiveTexture)(GLenum);
#define PV_ARRAY_BUFFER 0x8892
#define PV_STATIC_DRAW 0x88E4
static struct {
    int ready;                  /* 0 not asked yet, 1 buffer objects usable, -1 not */
    int on;                     /* the "partvbo" switch */
    PFNPvGenBuffers gen;
    PFNPvBindBuffer bind;
    PFNPvBufferData data;
    PFNPvBufferSubData sub;
    PFNPvClientActiveTexture client_unit;
    GLuint buf;
    PvVertex *v;                /* every compiled part's vertices, in compile order */
    int n, cap;
    int uploaded;               /* how many of them the GL buffer holds */
    int gl_cap;                 /* the GL buffer's size, in vertices */
    int depth;                  /* model_render / mp_render nesting */
    int bound;                  /* the arrays are set up */
    int drew;                   /* a part was drawn since they were: last_* are to be made current */
    int lists;                  /* this outermost render keeps the display lists (pv_usable said no) */
    GLint prev_buf;             /* the GL_ARRAY_BUFFER binding found at the set-up, put back at the end */
    float last_uv[2], last_n[3];
} g_pv;

/* the part's vertices into the buffer's copy: where it had room before (a part compiled again after a box was
 * added), else at the end */
static void pv_append(MPart *p, float scale) {
    int count = p->quad_count * 4;
    if (count > p->pv_cap) {
        if (g_pv.n + count > g_pv.cap) {
            while (g_pv.n + count > g_pv.cap) g_pv.cap = g_pv.cap ? g_pv.cap * 2 : 4096;
            g_pv.v = xrealloc(g_pv.v, sizeof(PvVertex) * (size_t)g_pv.cap);
        }
        p->pv_first = g_pv.n;
        p->pv_cap = count;
        g_pv.n += count;
    } else if (p->pv_first < g_pv.uploaded) {
        g_pv.uploaded = p->pv_first;   /* sent again from there at the next set-up */
    }
    p->pv_count = count;
    PvVertex *o = g_pv.v + p->pv_first;
    for (int i = 0; i < p->quad_count; i++) {
        const MQuad *q = &p->quads[i];
        for (int k = 0; k < 4; k++, o++) {   /* the values mp_compile hands glNormal3f / glTexCoord2f / glVertex3f */
            o->x = q->p[k][0] * scale; o->y = q->p[k][1] * scale; o->z = q->p[k][2] * scale;
            o->u = q->uv[k][0]; o->v = q->uv[k][1];
            o->nx = q->n[0]; o->ny = q->n[1]; o->nz = q->n[2];
            if (p->vnormals) { const float *vn = p->vnormals + (i * 4 + k) * 3; o->nx = vn[0]; o->ny = vn[1]; o->nz = vn[2]; }
        }
    }
}

static int pv_wanted(void) {
    if (!g_pv.ready) {
        g_pv.ready = -1;
        g_pv.on = 1;
        glx_register("partvbo", &g_pv.on);
        const GlCaps *caps = gl_caps();
        if (caps->vbo) {
            int core = caps->version >= 15;
            g_pv.gen = (PFNPvGenBuffers)(uintptr_t)gl_proc_checked(core, "glGenBuffers", caps->vbo_arb, "glGenBuffersARB");
            g_pv.bind = (PFNPvBindBuffer)(uintptr_t)gl_proc_checked(core, "glBindBuffer", caps->vbo_arb, "glBindBufferARB");
            g_pv.data = (PFNPvBufferData)(uintptr_t)gl_proc_checked(core, "glBufferData", caps->vbo_arb, "glBufferDataARB");
            g_pv.sub = (PFNPvBufferSubData)(uintptr_t)gl_proc_checked(core, "glBufferSubData", caps->vbo_arb, "glBufferSubDataARB");
            if (caps->multitexture)
                g_pv.client_unit = (PFNPvClientActiveTexture)(uintptr_t)gl_proc_checked(caps->version >= 13,
                                   "glClientActiveTexture", 1, "glClientActiveTextureARB");
            if (g_pv.gen && g_pv.bind && g_pv.data && g_pv.sub && (g_pv.client_unit || !caps->multitexture)) {
                g_pv.gen(1, &g_pv.buf);
                if (g_pv.buf) g_pv.ready = 1;
            }
        }
    }
    return g_pv.ready > 0 && g_pv.on;
}

/* Whether an array draw reads what the list would: only the vertex, texture coordinate and normal arrays may be
 * on, on unit 0. Every array user in the client turns its arrays off again, but a mod's GL calls (the Forge layer)
 * could leave one on - a colour array, or the lightmap's coordinates on unit 1 - which a display list ignores and
 * glDrawArrays would read; such a render keeps the lists. */
#define PV_CLIENT_ACTIVE_TEXTURE 0x84E1
#define PV_ARRAY_BUFFER_BINDING 0x8894
static int pv_unit1_array(void) {   /* the texture coordinate array of unit 1 (the lightmap's) on */
    if (!g_pv.client_unit) return 0;
    g_pv.client_unit(0x84C1);
    int on = glIsEnabled(GL_TEXTURE_COORD_ARRAY);
    g_pv.client_unit(0x84C0);
    return on;
}

static int pv_usable(void) {
    if (glIsEnabled(GL_COLOR_ARRAY) || glIsEnabled(GL_INDEX_ARRAY) || glIsEnabled(GL_EDGE_FLAG_ARRAY)) return 0;
    if (gl_caps()->multitexture) {
        GLint unit = 0;
        glGetIntegerv(PV_CLIENT_ACTIVE_TEXTURE, &unit);
        if (unit != 0x84C0) return 0;
    }
    return !pv_unit1_array();
}

/* the buffer bound, the vertices compiled since the last upload in it, and the three arrays set up */
static void pv_setup(void) {
    const GLsizei st = (GLsizei)sizeof(PvVertex);
    g_pv.prev_buf = 0;
    glGetIntegerv(PV_ARRAY_BUFFER_BINDING, &g_pv.prev_buf);
    g_pv.bind(PV_ARRAY_BUFFER, g_pv.buf);
    if (g_pv.uploaded < g_pv.n) {
        if (g_pv.n > g_pv.gl_cap) {
            g_pv.gl_cap = g_pv.cap;
            g_pv.data(PV_ARRAY_BUFFER, (ptrdiff_t)(sizeof(PvVertex) * (size_t)g_pv.gl_cap), NULL, PV_STATIC_DRAW);
            g_pv.uploaded = 0;
        }
        g_pv.sub(PV_ARRAY_BUFFER, (ptrdiff_t)(sizeof(PvVertex) * (size_t)g_pv.uploaded),
                 (ptrdiff_t)(sizeof(PvVertex) * (size_t)(g_pv.n - g_pv.uploaded)), g_pv.v + g_pv.uploaded);
        g_pv.uploaded = g_pv.n;
    }
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glEnableClientState(GL_NORMAL_ARRAY);
    glVertexPointer(3, GL_FLOAT, st, (const void *)offsetof(PvVertex, x));
    glTexCoordPointer(2, GL_FLOAT, st, (const void *)offsetof(PvVertex, u));
    glNormalPointer(GL_FLOAT, st, (const void *)offsetof(PvVertex, nx));
    g_pv.bound = 1;
}

static void pv_teardown(void) {
    if (!g_pv.bound) return;
    glDisableClientState(GL_NORMAL_ARRAY);
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glDisableClientState(GL_VERTEX_ARRAY);
    g_pv.bind(PV_ARRAY_BUFFER, (GLuint)g_pv.prev_buf);
    g_pv.bound = 0;
    if (g_pv.drew) {   /* what glCallList of the last list drawn would have left current */
        glTexCoord2f(g_pv.last_uv[0], g_pv.last_uv[1]);
        glNormal3f(g_pv.last_n[0], g_pv.last_n[1], g_pv.last_n[2]);
        g_pv.drew = 0;
    }
}

/* 1: drawn from the buffer; 0: the caller draws the list */
static int pv_draw(const MPart *p) {
    if (g_pv.lists) return 0;
    if (p->pv_count <= 0) return 1;   /* an empty list: nothing drawn, nothing made current */
    if (!g_pv.bound) {
        if (!pv_usable()) { g_pv.lists = 1; return 0; }
        pv_setup();
    }
    glDrawArrays(GL_QUADS, p->pv_first, p->pv_count);
    const PvVertex *last = &g_pv.v[p->pv_first + p->pv_count - 1];
    g_pv.last_uv[0] = last->u; g_pv.last_uv[1] = last->v;
    g_pv.last_n[0] = last->nx; g_pv.last_n[1] = last->ny; g_pv.last_n[2] = last->nz;
    g_pv.drew = 1;
    return 1;
}

static void pv_enter(void) { g_pv.depth++; }
static void pv_leave(void) {
    if (--g_pv.depth) return;
    if (g_pv.bound) pv_teardown();
    g_pv.lists = 0;
}
void mp_group_begin(void) { pv_enter(); }
void mp_group_end(void) { pv_leave(); }

/* ---- UltraFPS "Batched Models" (model_entity.h). The batch's matrix is relative to GL's modelview at mb_begin, which
 * the batch leaves alone, so the collected vertices are drawn under it as they are. Vertices go through the matrix in
 * float as GL's fixed-function transform does, but not necessarily in the same order of operations: a vertex can land
 * a rounding step away from where the display list would have put it. A normal goes through the inverse transpose of
 * the batch's 3x3, so with GL_NORMALIZE (on for every entity renderer) or no normalising at all it reaches the
 * lighting as the display list's did; under GL_RESCALE_NORMAL a scaled part's normal would differ (nothing in the
 * client turns that on). */
typedef struct { float x, y, z, u, v, nx, ny, nz; } MbVertex;
#define MB_STACK 32
static struct {
    int active;
    int top;
    float m[MB_STACK][16];      /* column major, as GL keeps it */
    MbVertex *v;
    int n, cap;
    float last_uv[2], last_n[3];
} g_mb;

static void mb_mul(float *m, const float *b) {   /* m = m * b */
    float r[16];
    for (int c = 0; c < 4; c++)
        for (int row = 0; row < 4; row++)
            r[c * 4 + row] = m[row] * b[c * 4] + m[4 + row] * b[c * 4 + 1] + m[8 + row] * b[c * 4 + 2] + m[12 + row] * b[c * 4 + 3];
    memcpy(m, r, sizeof r);
}

static void mb_begin(void) {
    g_mb.active = 1;
    g_mb.top = 0;
    memset(g_mb.m[0], 0, sizeof g_mb.m[0]);
    g_mb.m[0][0] = g_mb.m[0][5] = g_mb.m[0][10] = g_mb.m[0][15] = 1.0f;
    g_mb.n = 0;
}

void mb_flush(void) {
    if (!g_mb.active || g_mb.n == 0) return;
    const GLsizei st = (GLsizei)sizeof(MbVertex);
    const MbVertex *v = g_mb.v;
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glEnableClientState(GL_NORMAL_ARRAY);
    glVertexPointer(3, GL_FLOAT, st, &v->x);
    glTexCoordPointer(2, GL_FLOAT, st, &v->u);
    glNormalPointer(GL_FLOAT, st, &v->nx);
    glDrawArrays(GL_QUADS, 0, g_mb.n);
    glDisableClientState(GL_NORMAL_ARRAY);
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glDisableClientState(GL_VERTEX_ARRAY);
    /* glCallList leaves the list's last texture coordinate and normal current; arrays leave them undefined */
    glTexCoord2f(g_mb.last_uv[0], g_mb.last_uv[1]);
    glNormal3f(g_mb.last_n[0], g_mb.last_n[1], g_mb.last_n[2]);
    g_mb.n = 0;
}

static void mb_end(void) {
    mb_flush();
    g_mb.active = 0;
}

void mb_push(void) {
    if (!g_mb.active) { glPushMatrix(); return; }
    if (g_mb.top + 1 < MB_STACK) { memcpy(g_mb.m[g_mb.top + 1], g_mb.m[g_mb.top], sizeof g_mb.m[0]); g_mb.top++; }
}
void mb_pop(void) {
    if (!g_mb.active) { glPopMatrix(); return; }
    if (g_mb.top > 0) g_mb.top--;
}
void mb_translate(float x, float y, float z) {
    if (!g_mb.active) { glTranslatef(x, y, z); return; }
    float *m = g_mb.m[g_mb.top];
    for (int r = 0; r < 4; r++) m[12 + r] = m[r] * x + m[4 + r] * y + m[8 + r] * z + m[12 + r];
}
void mb_scale(float x, float y, float z) {
    if (!g_mb.active) { glScalef(x, y, z); return; }
    float *m = g_mb.m[g_mb.top];
    for (int r = 0; r < 4; r++) { m[r] *= x; m[4 + r] *= y; m[8 + r] *= z; }
}
/* glRotatef's matrix (the OpenGL 1.1 specification's, axis normalised) */
void mb_rotate(float deg, float x, float y, float z) {
    if (!g_mb.active) { glRotatef(deg, x, y, z); return; }
    float len = sqrtf(x * x + y * y + z * z);
    if (len == 0.0f) return;
    x /= len; y /= len; z /= len;
    float a = deg * (float)(M_PI / 180.0), c = cosf(a), s = sinf(a), t = 1.0f - c;
    float r[16] = { x * x * t + c,     y * x * t + z * s, x * z * t - y * s, 0.0f,
                    x * y * t - z * s, y * y * t + c,     y * z * t + x * s, 0.0f,
                    x * z * t + y * s, y * z * t - x * s, z * z * t + c,     0.0f,
                    0.0f, 0.0f, 0.0f, 1.0f };
    mb_mul(g_mb.m[g_mb.top], r);
}

/* the part's quads into the batch, through the batch's matrix */
static void mb_emit(const MPart *p) {
    if (p->quad_count <= 0) return;
    const float *m = g_mb.m[g_mb.top];
    float sc = p->list_scale;
    /* the inverse transpose of the upper 3x3, as its cofactors over the determinant */
    float a = m[0], b = m[4], c = m[8], d = m[1], e = m[5], f = m[9], g = m[2], h = m[6], i = m[10];
    float c00 = e * i - f * h, c01 = f * g - d * i, c02 = d * h - e * g;
    float c10 = c * h - b * i, c11 = a * i - c * g, c12 = b * g - a * h;
    float c20 = b * f - c * e, c21 = c * d - a * f, c22 = a * e - b * d;
    float det = a * c00 + b * c01 + c * c02, inv = det != 0.0f ? 1.0f / det : 0.0f;
    int need = g_mb.n + p->quad_count * 4;
    if (need > g_mb.cap) {
        g_mb.cap = g_mb.cap ? g_mb.cap : 1024;
        while (g_mb.cap < need) g_mb.cap *= 2;
        g_mb.v = xrealloc(g_mb.v, sizeof(MbVertex) * (size_t)g_mb.cap);
    }
    MbVertex *o = g_mb.v + g_mb.n;
    for (int q = 0; q < p->quad_count; q++) {
        const MQuad *mq = &p->quads[q];
        float n0 = mq->n[0], n1 = mq->n[1], n2 = mq->n[2];
        float nx = (c00 * n0 + c01 * n1 + c02 * n2) * inv;
        float ny = (c10 * n0 + c11 * n1 + c12 * n2) * inv;
        float nz = (c20 * n0 + c21 * n1 + c22 * n2) * inv;
        if (p->vnormals) {   /* [bodies] one normal per vertex */
            for (int k = 0; k < 4; k++, o++) {
                const float *vn = p->vnormals + (q * 4 + k) * 3;
                float x = mq->p[k][0] * sc, y = mq->p[k][1] * sc, z = mq->p[k][2] * sc;
                o->x = m[0] * x + m[4] * y + m[8] * z + m[12];
                o->y = m[1] * x + m[5] * y + m[9] * z + m[13];
                o->z = m[2] * x + m[6] * y + m[10] * z + m[14];
                o->u = mq->uv[k][0];
                o->v = mq->uv[k][1];
                o->nx = (c00 * vn[0] + c01 * vn[1] + c02 * vn[2]) * inv;
                o->ny = (c10 * vn[0] + c11 * vn[1] + c12 * vn[2]) * inv;
                o->nz = (c20 * vn[0] + c21 * vn[1] + c22 * vn[2]) * inv;
            }
            continue;
        }
        for (int k = 0; k < 4; k++, o++) {
            float x = mq->p[k][0] * sc, y = mq->p[k][1] * sc, z = mq->p[k][2] * sc;
            o->x = m[0] * x + m[4] * y + m[8] * z + m[12];
            o->y = m[1] * x + m[5] * y + m[9] * z + m[13];
            o->z = m[2] * x + m[6] * y + m[10] * z + m[14];
            o->u = mq->uv[k][0];
            o->v = mq->uv[k][1];
            o->nx = nx; o->ny = ny; o->nz = nz;
        }
    }
    const MQuad *last = &p->quads[p->quad_count - 1];
    g_mb.last_uv[0] = last->uv[3][0]; g_mb.last_uv[1] = last->uv[3][1];
    g_mb.last_n[0] = last->n[0]; g_mb.last_n[1] = last->n[1]; g_mb.last_n[2] = last->n[2];
    g_mb.n = need;
}

/* the setting, and the "modelbatch" GL path switch (render_gl.h: SC_GLOFF=modelbatch, the script's "glpath modelbatch
 * 0|1") for drawing one frame both ways; registered on the first batched render, so only under the setting */
static int g_mb_switch = -1;
static int mb_wanted(void) {
    if (!ultra_model_batch()) return 0;
    if (g_mb_switch < 0) { g_mb_switch = 1; glx_register("modelbatch", &g_mb_switch); }
    return g_mb_switch;
}

/* the part ready to draw: its display list (vanilla), or, batched, the scale the list would have been made with */
static void mp_prepare(MPart *p, float f) {
    if (!g_mb.active) { if (!p->compiled) mp_compile(p, f); return; }
    if (!p->scale_set) { p->list_scale = f; p->scale_set = 1; }
}
static void mp_draw(const MPart *p) {
    if (g_mb.active) mb_emit(p);
    else if (!pv_wanted() || !pv_draw(p)) glCallList(p->list);
}

static void mp_children(MPart *p, float scale) {
    for (int i = 0; i < p->child_count; i++) mp_render(p->children[i], scale);
}

/* ModelRenderer.render: the offset, the rotation point and the angles (Z, Y, X), the part (its display list, made by
 * compileDisplayList on the first call, or its range of the shared part buffer) and the children */
void mp_render(MPart *p, float f) {
    if (p->hidden || !p->show) return;
    if (!g_mb.active && mb_wanted()) { mb_begin(); mp_render(p, f); mb_end(); return; }
    pv_enter();
    mp_prepare(p, f);
    int off = p->ox != 0.0f || p->oy != 0.0f || p->oz != 0.0f;
    if (off) mb_translate(p->ox, p->oy, p->oz);
    if (p->rx != 0.0f || p->ry != 0.0f || p->rz != 0.0f) {
        mb_push();
        mb_translate(p->rpx * f, p->rpy * f, p->rpz * f);
        if (p->rz != 0.0f) mb_rotate(p->rz * 57.295776f, 0, 0, 1);
        if (p->ry != 0.0f) mb_rotate(p->ry * 57.295776f, 0, 1, 0);
        if (p->rx != 0.0f) mb_rotate(p->rx * 57.295776f, 1, 0, 0);
        mp_draw(p);
        mp_children(p, f);
        mb_pop();
    } else if (p->rpx != 0.0f || p->rpy != 0.0f || p->rpz != 0.0f) {
        mb_push();
        mb_translate(p->rpx * f, p->rpy * f, p->rpz * f);
        mp_draw(p);
        mp_children(p, f);
        mb_pop();
    } else {
        mp_draw(p);
        mp_children(p, f);
    }
    if (off) mb_translate(-p->ox, -p->oy, -p->oz);
    pv_leave();
}

void mp_render_with_rotation(MPart *p, float f) {
    if (p->hidden || !p->show) return;
    if (!g_mb.active && mb_wanted()) { mb_begin(); mp_render_with_rotation(p, f); mb_end(); return; }
    pv_enter();
    mp_prepare(p, f);
    mb_push();
    mb_translate(p->rpx * f, p->rpy * f, p->rpz * f);
    if (p->ry != 0.0f) mb_rotate(p->ry * 57.295776f, 0, 1, 0);
    if (p->rx != 0.0f) mb_rotate(p->rx * 57.295776f, 1, 0, 0);
    if (p->rz != 0.0f) mb_rotate(p->rz * 57.295776f, 0, 0, 1);
    mp_draw(p);
    mb_pop();
    pv_leave();
}

void mp_post_render(MPart *p, float f) {
    if (p->hidden || !p->show) return;
    mp_prepare(p, f);
    if (p->rx != 0.0f || p->ry != 0.0f || p->rz != 0.0f) {
        mb_translate(p->rpx * f, p->rpy * f, p->rpz * f);
        if (p->rz != 0.0f) mb_rotate(p->rz * 57.295776f, 0, 0, 1);
        if (p->ry != 0.0f) mb_rotate(p->ry * 57.295776f, 0, 1, 0);
        if (p->rx != 0.0f) mb_rotate(p->rx * 57.295776f, 1, 0, 0);
    } else if (p->rpx != 0.0f || p->rpy != 0.0f || p->rpz != 0.0f) {
        mb_translate(p->rpx * f, p->rpy * f, p->rpz * f);
    }
}

void mp_copy_angles(const MPart *s, MPart *d) {
    d->rx = s->rx; d->ry = s->ry; d->rz = s->rz;
    d->rpx = s->rpx; d->rpy = s->rpy; d->rpz = s->rpz;
}

void model_copy_attributes(Model *dst, const Model *src) {
    dst->swing_progress = src->swing_progress;
    dst->is_riding = src->is_riding;
    dst->is_child = src->is_child;
    if (dst->is_biped && src->is_biped) {
        ModelBiped *d = (ModelBiped *)dst;
        const ModelBiped *s = (const ModelBiped *)src;
        d->left_arm_pose = s->left_arm_pose;
        d->right_arm_pose = s->right_arm_pose;
        d->is_sneak = s->is_sneak;
        d->main_hand_left = s->main_hand_left;
    }
}

void model_render(Model *m, Entity *e, float f, float f2, float f3, float f4, float f5, float s) {
    if (!m->render) return;
    /* Batched Models: the whole render is one batch, drawn when it returns */
    if (!g_mb.active && mb_wanted()) { mb_begin(); m->render(m, e, f, f2, f3, f4, f5, s); mb_end(); return; }
    pv_enter();   /* the part buffer stays set up across the render's parts */
    m->render(m, e, f, f2, f3, f4, f5, s);
    pv_leave();
}
void model_set_angles(Model *m, float f, float f2, float f3, float f4, float f5, float s, Entity *e) { if (m->set_angles) m->set_angles(m, f, f2, f3, f4, f5, s, e); }
void model_living_anims(Model *m, Entity *e, float f, float f2, float p) { if (m->living_anims) m->living_anims(m, e, f, f2, p); }

static int part_boxes(const MPart *p) { return p->box_count; }

int model_box_count(const Model *m) {
    int n = 0;
    for (int i = 0; i < m->part_count; i++) n += part_boxes(m->parts[i]);
    return n;
}

int model_quad_count(const Model *m) {
    int n = 0;
    for (int i = 0; i < m->part_count; i++) n += m->parts[i]->quad_count;
    return n;
}

/* ------------------------------------------------------------------ ModelBiped */
MPart *mdl_biped_arm(ModelBiped *m, int side) { return side == SIDE_LEFT ? m->left_arm : m->right_arm; }

void mdl_biped_construct(ModelBiped *m, const char *name, float f, float f2, int tw, int th) {
    model_init(&m->base, name, tw, th);
    m->base.is_biped = 1;
    m->head = mp_new(&m->base, 0, 0);
    mp_add_box(m->head, -4, -8, -4, 8, 8, 8, f);
    mp_set_rp(m->head, 0, 0 + f2, 0);
    m->headwear = mp_new(&m->base, 32, 0);
    mp_add_box(m->headwear, -4, -8, -4, 8, 8, 8, f + 0.5f);
    mp_set_rp(m->headwear, 0, 0 + f2, 0);
    m->body = mp_new(&m->base, 16, 16);
    mp_add_box(m->body, -4, 0, -2, 8, 12, 4, f);
    mp_set_rp(m->body, 0, 0 + f2, 0);
    m->right_arm = mp_new(&m->base, 40, 16);
    mp_add_box(m->right_arm, -3, -2, -2, 4, 12, 4, f);
    mp_set_rp(m->right_arm, -5, 2 + f2, 0);
    m->left_arm = mp_new(&m->base, 40, 16);
    m->left_arm->mirror = 1;
    mp_add_box(m->left_arm, -1, -2, -2, 4, 12, 4, f);
    mp_set_rp(m->left_arm, 5, 2 + f2, 0);
    m->right_leg = mp_new(&m->base, 0, 16);
    mp_add_box(m->right_leg, -2, 0, -2, 4, 12, 4, f);
    mp_set_rp(m->right_leg, -1.9f, 12 + f2, 0);
    m->left_leg = mp_new(&m->base, 0, 16);
    m->left_leg->mirror = 1;
    mp_add_box(m->left_leg, -2, 0, -2, 4, 12, 4, f);
    mp_set_rp(m->left_leg, 1.9f, 12 + f2, 0);
    m->base.render = mdl_biped_render;
    m->base.set_angles = mdl_biped_set_angles;
    m->base.post_render_arm = mdl_biped_post_render_arm;
}

Model *mdl_biped_new(float f, float f2, int tw, int th) {
    ModelBiped *m = xcalloc(1, sizeof *m);
    mdl_biped_construct(m, "ModelBiped", f, f2, tw, th);
    return &m->base;
}

void mdl_biped_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelBiped *m = (ModelBiped *)mm;
    model_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    mb_push();
    if (mm->is_child) {
        mb_scale(0.75f, 0.75f, 0.75f);
        mb_translate(0.0f, 16.0f * f6, 0.0f);
        mp_render(m->head, f6);
        mb_pop();
        mb_push();
        mb_scale(0.5f, 0.5f, 0.5f);
        mb_translate(0.0f, 24.0f * f6, 0.0f);
    } else if (e && entity_is_sneaking(e)) {
        mb_translate(0.0f, 0.2f, 0.0f);
    }
    if (!mm->is_child) mp_render(m->head, f6);
    mp_render(m->body, f6);
    mp_render(m->right_arm, f6);
    mp_render(m->left_arm, f6);
    mp_render(m->right_leg, f6);
    mp_render(m->left_leg, f6);
    mp_render(m->headwear, f6);
    mb_pop();
}

#define PI_F ((float)M_PI)

void mdl_biped_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelBiped *m = (ModelBiped *)mm;
    (void)f6;
    /* a glider (getTicksElytraFlying() > 4) looks ahead (head at -45 degrees) and swings its limbs less the faster
     * it goes */
    int gliding = e && ent_int(e, "ticks_elytra_flying", 0) > 4;
    m->head->ry = f4 * (PI_F / 180);
    m->head->rx = gliding ? -0.7853982f : f5 * (PI_F / 180);
    m->body->ry = 0.0f;
    m->right_arm->rpz = 0.0f;
    m->right_arm->rpx = -5.0f;
    m->left_arm->rpz = 0.0f;
    m->left_arm->rpx = 5.0f;
    float f7 = 1.0f;
    if (gliding) {
        f7 = (float)(e->motionX * e->motionX + e->motionY * e->motionY + e->motionZ * e->motionZ);
        f7 /= 0.2f;
        f7 *= f7 * f7;
    }
    if (f7 < 1.0f) f7 = 1.0f;
    m->right_arm->rx = mh_cos(f * 0.6662f + PI_F) * 2.0f * f2 * 0.5f / f7;
    m->left_arm->rx = mh_cos(f * 0.6662f) * 2.0f * f2 * 0.5f / f7;
    m->right_arm->rz = 0.0f;
    m->left_arm->rz = 0.0f;
    m->right_leg->rx = mh_cos(f * 0.6662f) * 1.4f * f2 / f7;
    m->left_leg->rx = mh_cos(f * 0.6662f + PI_F) * 1.4f * f2 / f7;
    m->right_leg->ry = 0.0f;
    m->left_leg->ry = 0.0f;
    m->right_leg->rz = 0.0f;
    m->left_leg->rz = 0.0f;
    if (mm->is_riding) {
        m->right_arm->rx += -0.62831855f;
        m->left_arm->rx += -0.62831855f;
        m->right_leg->rx = -1.4137167f;
        m->right_leg->ry = 0.31415927f;
        m->right_leg->rz = 0.07853982f;
        m->left_leg->rx = -1.4137167f;
        m->left_leg->ry = -0.31415927f;
        m->left_leg->rz = -0.07853982f;
    }
    m->right_arm->ry = 0.0f;
    m->right_arm->rz = 0.0f;
    switch (m->left_arm_pose) {
    case ARM_EMPTY: m->left_arm->ry = 0.0f; break;
    case ARM_BLOCK: m->left_arm->rx = m->left_arm->rx * 0.5f - 0.9424779f; m->left_arm->ry = 0.5235988f; break;
    case ARM_ITEM: m->left_arm->rx = m->left_arm->rx * 0.5f - 0.31415927f; m->left_arm->ry = 0.0f; break;
    default: break;
    }
    switch (m->right_arm_pose) {
    case ARM_EMPTY: m->right_arm->ry = 0.0f; break;
    case ARM_BLOCK: m->right_arm->rx = m->right_arm->rx * 0.5f - 0.9424779f; m->right_arm->ry = -0.5235988f; break;
    case ARM_ITEM: m->right_arm->rx = m->right_arm->rx * 0.5f - 0.31415927f; m->right_arm->ry = 0.0f; break;
    default: break;
    }
    if (mm->swing_progress > 0.0f) {
        int left = m->main_hand_left;
        MPart *arm = mdl_biped_arm(m, left ? SIDE_LEFT : SIDE_RIGHT);
        float f8 = mm->swing_progress;
        m->body->ry = mh_sin((float)sqrt(f8) * (PI_F * 2)) * 0.2f;
        if (left) m->body->ry *= -1.0f;
        m->right_arm->rpz = mh_sin(m->body->ry) * 5.0f;
        m->right_arm->rpx = -mh_cos(m->body->ry) * 5.0f;
        m->left_arm->rpz = -mh_sin(m->body->ry) * 5.0f;
        m->left_arm->rpx = mh_cos(m->body->ry) * 5.0f;
        m->right_arm->ry += m->body->ry;
        m->left_arm->ry += m->body->ry;
        m->left_arm->rx += m->body->ry;
        f8 = 1.0f - mm->swing_progress;
        f8 *= f8;
        f8 *= f8;
        f8 = 1.0f - f8;
        float f9 = mh_sin(f8 * PI_F);
        float f10 = mh_sin(mm->swing_progress * PI_F) * -(m->head->rx - 0.7f) * 0.75f;
        arm->rx = (float)((double)arm->rx - ((double)f9 * 1.2 + (double)f10));
        arm->ry += m->body->ry * 2.0f;
        arm->rz += mh_sin(mm->swing_progress * PI_F) * -0.4f;
    }
    if (m->is_sneak) {
        m->body->rx = 0.5f;
        m->right_arm->rx += 0.4f;
        m->left_arm->rx += 0.4f;
        m->right_leg->rpz = 4.0f;
        m->left_leg->rpz = 4.0f;
        m->right_leg->rpy = 9.0f;
        m->left_leg->rpy = 9.0f;
        m->head->rpy = 1.0f;
    } else {
        m->body->rx = 0.0f;
        m->right_leg->rpz = 0.1f;
        m->left_leg->rpz = 0.1f;
        m->right_leg->rpy = 12.0f;
        m->left_leg->rpy = 12.0f;
        m->head->rpy = 0.0f;
    }
    m->right_arm->rz += mh_cos(f3 * 0.09f) * 0.05f + 0.05f;
    m->left_arm->rz -= mh_cos(f3 * 0.09f) * 0.05f + 0.05f;
    m->right_arm->rx += mh_sin(f3 * 0.067f) * 0.05f;
    m->left_arm->rx -= mh_sin(f3 * 0.067f) * 0.05f;
    if (m->right_arm_pose == ARM_BOW_AND_ARROW) {
        m->right_arm->ry = -0.1f + m->head->ry;
        m->left_arm->ry = 0.1f + m->head->ry + 0.4f;
        m->right_arm->rx = -1.5707964f + m->head->rx;
        m->left_arm->rx = -1.5707964f + m->head->rx;
    } else if (m->left_arm_pose == ARM_BOW_AND_ARROW) {
        m->right_arm->ry = -0.1f + m->head->ry - 0.4f;
        m->left_arm->ry = 0.1f + m->head->ry;
        m->right_arm->rx = -1.5707964f + m->head->rx;
        m->left_arm->rx = -1.5707964f + m->head->rx;
    }
    mp_copy_angles(m->head, m->headwear);
    (void)e;
}

void mdl_biped_set_visible(ModelBiped *m, int v) {
    m->head->show = m->headwear->show = m->body->show = (unsigned char)v;
    m->right_arm->show = m->left_arm->show = m->right_leg->show = m->left_leg->show = (unsigned char)v;
}

void mdl_biped_post_render_arm(Model *mm, float f, int side) {
    mp_post_render(mdl_biped_arm((ModelBiped *)mm, side), f);
}

/* ------------------------------------------------------------------ ModelPlayer */
static void mdl_player_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelPlayer *m = (ModelPlayer *)mm;
    mdl_biped_render(mm, e, f, f2, f3, f4, f5, f6);
    mb_push();
    if (mm->is_child) {
        mb_scale(0.5f, 0.5f, 0.5f);
        mb_translate(0.0f, 24.0f * f6, 0.0f);
    } else if (e && entity_is_sneaking(e)) {
        mb_translate(0.0f, 0.2f, 0.0f);
    }
    mp_render(m->left_legwear, f6);
    mp_render(m->right_legwear, f6);
    mp_render(m->left_armwear, f6);
    mp_render(m->right_armwear, f6);
    mp_render(m->body_wear, f6);
    mb_pop();
}

static void mdl_player_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelPlayer *m = (ModelPlayer *)mm;
    mdl_biped_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    mp_copy_angles(m->b.left_leg, m->left_legwear);
    mp_copy_angles(m->b.right_leg, m->right_legwear);
    mp_copy_angles(m->b.left_arm, m->left_armwear);
    mp_copy_angles(m->b.right_arm, m->right_armwear);
    mp_copy_angles(m->b.body, m->body_wear);
    m->cape->rpy = e && entity_is_sneaking(e) ? 2.0f : 0.0f;
}

static void mdl_player_post_render_arm(Model *mm, float f, int side) {
    ModelPlayer *m = (ModelPlayer *)mm;
    MPart *arm = mdl_biped_arm(&m->b, side);
    if (m->small_arms) {
        float f2 = 0.5f * (side == SIDE_RIGHT ? 1.0f : -1.0f);
        arm->rpx += f2;
        mp_post_render(arm, f);
        arm->rpx -= f2;
    } else {
        mp_post_render(arm, f);
    }
}

void mdl_player_set_visible(ModelPlayer *m, int v) {
    mdl_biped_set_visible(&m->b, v);
    m->left_armwear->show = m->right_armwear->show = m->left_legwear->show = m->right_legwear->show = (unsigned char)v;
    m->body_wear->show = m->cape->show = m->deadmau5->show = (unsigned char)v;
}

Model *mdl_player_new(float f, int small) {
    ModelPlayer *m = xcalloc(1, sizeof *m);
    mdl_biped_construct(&m->b, "ModelPlayer", f, 0.0f, 64, 64);
    Model *b = &m->b.base;
    m->small_arms = small;
    m->deadmau5 = mp_new(b, 24, 0);
    mp_add_box(m->deadmau5, -3, -6, -1, 6, 6, 1, f);
    m->cape = mp_new(b, 0, 0);
    mp_tex_size(m->cape, 64, 32);
    mp_add_box(m->cape, -5, 0, -1, 10, 16, 1, f);
    if (small) {
        m->b.left_arm = mp_new(b, 32, 48);
        mp_add_box(m->b.left_arm, -1, -2, -2, 3, 12, 4, f);
        mp_set_rp(m->b.left_arm, 5, 2.5f, 0);
        m->b.right_arm = mp_new(b, 40, 16);
        mp_add_box(m->b.right_arm, -2, -2, -2, 3, 12, 4, f);
        mp_set_rp(m->b.right_arm, -5, 2.5f, 0);
        m->left_armwear = mp_new(b, 48, 48);
        mp_add_box(m->left_armwear, -1, -2, -2, 3, 12, 4, f + 0.25f);
        mp_set_rp(m->left_armwear, 5, 2.5f, 0);
        m->right_armwear = mp_new(b, 40, 32);
        mp_add_box(m->right_armwear, -2, -2, -2, 3, 12, 4, f + 0.25f);
        mp_set_rp(m->right_armwear, -5, 2.5f, 10);
    } else {
        m->b.left_arm = mp_new(b, 32, 48);
        mp_add_box(m->b.left_arm, -1, -2, -2, 4, 12, 4, f);
        mp_set_rp(m->b.left_arm, 5, 2, 0);
        m->left_armwear = mp_new(b, 48, 48);
        mp_add_box(m->left_armwear, -1, -2, -2, 4, 12, 4, f + 0.25f);
        mp_set_rp(m->left_armwear, 5, 2, 0);
        m->right_armwear = mp_new(b, 40, 32);
        mp_add_box(m->right_armwear, -3, -2, -2, 4, 12, 4, f + 0.25f);
        mp_set_rp(m->right_armwear, -5, 2, 10);
    }
    m->b.left_leg = mp_new(b, 16, 48);
    mp_add_box(m->b.left_leg, -2, 0, -2, 4, 12, 4, f);
    mp_set_rp(m->b.left_leg, 1.9f, 12, 0);
    m->left_legwear = mp_new(b, 0, 48);
    mp_add_box(m->left_legwear, -2, 0, -2, 4, 12, 4, f + 0.25f);
    mp_set_rp(m->left_legwear, 1.9f, 12, 0);
    m->right_legwear = mp_new(b, 0, 32);
    mp_add_box(m->right_legwear, -2, 0, -2, 4, 12, 4, f + 0.25f);
    mp_set_rp(m->right_legwear, -1.9f, 12, 0);
    m->body_wear = mp_new(b, 16, 32);
    mp_add_box(m->body_wear, -4, 0, -2, 8, 12, 4, f + 0.25f);
    mp_set_rp(m->body_wear, 0, 0, 0);
    b->render = mdl_player_render;
    b->set_angles = mdl_player_set_angles;
    b->post_render_arm = mdl_player_post_render_arm;
    return b;
}

/* ------------------------------------------------------------------ ModelZombie */
void mdl_zombie_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelBiped *m = (ModelBiped *)mm;
    mdl_biped_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    /* only EntityZombie (and subclasses) raise arms; the renderer sets user=entity-type flag via zombie.arms_raised */
    int raised = e ? ent_int(e, "zombie.arms_raised", 0) : 0;
    float f8 = mh_sin(mm->swing_progress * PI_F);
    float f9 = mh_sin((1.0f - (1.0f - mm->swing_progress) * (1.0f - mm->swing_progress)) * PI_F);
    m->right_arm->rz = 0.0f;
    m->left_arm->rz = 0.0f;
    m->right_arm->ry = -(0.1f - f8 * 0.6f);
    m->left_arm->ry = 0.1f - f8 * 0.6f;
    float f7 = -PI_F / (raised ? 1.5f : 2.25f);
    m->right_arm->rx = f7;
    m->left_arm->rx = f7;
    m->right_arm->rx += f8 * 1.2f - f9 * 0.4f;
    m->left_arm->rx += f8 * 1.2f - f9 * 0.4f;
    m->right_arm->rz += mh_cos(f3 * 0.09f) * 0.05f + 0.05f;
    m->left_arm->rz -= mh_cos(f3 * 0.09f) * 0.05f + 0.05f;
    m->right_arm->rx += mh_sin(f3 * 0.067f) * 0.05f;
    m->left_arm->rx -= mh_sin(f3 * 0.067f) * 0.05f;
}

Model *mdl_zombie_new(float f, int armor) {
    ModelBiped *m = xcalloc(1, sizeof *m);
    mdl_biped_construct(m, "ModelZombie", f, 0.0f, 64, armor ? 32 : 64);
    m->base.set_angles = mdl_zombie_set_angles;
    return &m->base;
}

/* ------------------------------------------------------------------ ModelSkeleton */
static int holds_bow(Entity *e) {
    const ItemStack *s = ent_equipment(e, 0);
    return !stack_empty(s) && s->id == 261;
}

static void mdl_skeleton_living_anims(Model *mm, Entity *e, float f, float f2, float f3) {
    ModelBiped *m = (ModelBiped *)mm;
    m->right_arm_pose = ARM_EMPTY;
    m->left_arm_pose = ARM_EMPTY;
    if (holds_bow(e) && ent_int(e, "swinging_arms", 0)) {
        if (!m->main_hand_left) m->right_arm_pose = ARM_BOW_AND_ARROW;
        else m->left_arm_pose = ARM_BOW_AND_ARROW;
    }
    (void)f; (void)f2; (void)f3;
}

static void mdl_skeleton_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelBiped *m = (ModelBiped *)mm;
    mdl_biped_set_angles(mm, f, f2, f3, f4, f5, f6, e);
    if (e && ent_int(e, "swinging_arms", 0) && !holds_bow(e)) {
        float f7 = mh_sin(mm->swing_progress * PI_F);
        float f8 = mh_sin((1.0f - (1.0f - mm->swing_progress) * (1.0f - mm->swing_progress)) * PI_F);
        m->right_arm->rz = 0.0f;
        m->left_arm->rz = 0.0f;
        m->right_arm->ry = -(0.1f - f7 * 0.6f);
        m->left_arm->ry = 0.1f - f7 * 0.6f;
        m->right_arm->rx = -1.5707964f;
        m->left_arm->rx = -1.5707964f;
        m->right_arm->rx -= f7 * 1.2f - f8 * 0.4f;
        m->left_arm->rx -= f7 * 1.2f - f8 * 0.4f;
        m->right_arm->rz += mh_cos(f3 * 0.09f) * 0.05f + 0.05f;
        m->left_arm->rz -= mh_cos(f3 * 0.09f) * 0.05f + 0.05f;
        m->right_arm->rx += mh_sin(f3 * 0.067f) * 0.05f;
        m->left_arm->rx -= mh_sin(f3 * 0.067f) * 0.05f;
    }
}

static void mdl_skeleton_post_render_arm(Model *mm, float f, int side) {
    MPart *arm = mdl_biped_arm((ModelBiped *)mm, side);
    float f2 = side == SIDE_RIGHT ? 1.0f : -1.0f;
    arm->rpx += f2;
    mp_post_render(arm, f);
    arm->rpx -= f2;
}

Model *mdl_skeleton_new(float f, int armor) {
    ModelBiped *m = xcalloc(1, sizeof *m);
    mdl_biped_construct(m, "ModelSkeleton", f, 0.0f, 64, 32);
    Model *b = &m->base;
    if (!armor) {
        m->right_arm = mp_new(b, 40, 16);
        mp_add_box(m->right_arm, -1, -2, -1, 2, 12, 2, f);
        mp_set_rp(m->right_arm, -5, 2, 0);
        m->left_arm = mp_new(b, 40, 16);
        m->left_arm->mirror = 1;
        mp_add_box(m->left_arm, -1, -2, -1, 2, 12, 2, f);
        mp_set_rp(m->left_arm, 5, 2, 0);
        m->right_leg = mp_new(b, 0, 16);
        mp_add_box(m->right_leg, -1, 0, -1, 2, 12, 2, f);
        mp_set_rp(m->right_leg, -2, 12, 0);
        m->left_leg = mp_new(b, 0, 16);
        m->left_leg->mirror = 1;
        mp_add_box(m->left_leg, -1, 0, -1, 2, 12, 2, f);
        mp_set_rp(m->left_leg, 2, 12, 0);
    }
    b->living_anims = mdl_skeleton_living_anims;
    b->set_angles = mdl_skeleton_set_angles;
    b->post_render_arm = mdl_skeleton_post_render_arm;
    return b;
}

/* ModelElytra (net.minecraft.client.model.ModelElytra) */
typedef struct ModelElytra { Model base; MPart *right_wing, *left_wing; } ModelElytra;

static void elytra_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelElytra *m = (ModelElytra *)mm;
    (void)f; (void)f2; (void)f3; (void)f4; (void)f5; (void)f6;
    float f7 = 0.2617994f, f8 = -0.2617994f, f9 = 0.0f, f10 = 0.0f;
    int flying = ent_int(e, "elytra_flying", 0);
    if (flying) {
        float f11 = 1.0f;
        if (e->motionY < 0.0) {
            double len = sqrt(e->motionX * e->motionX + e->motionY * e->motionY + e->motionZ * e->motionZ);
            double ny = len > 0 ? e->motionY / len : 0;
            f11 = 1.0f - (float)pow(-ny, 1.5);
        }
        f7 = f11 * 0.34906584f + (1.0f - f11) * f7;
        f8 = f11 * -1.5707964f + (1.0f - f11) * f8;
    } else if (entity_is_sneaking(e)) {
        f7 = 0.6981317f;
        f8 = -0.7853982f;
        f9 = 3.0f;
        f10 = 0.08726646f;
    }
    m->left_wing->rpx = 5.0f;
    m->left_wing->rpy = f9;
    /* AbstractClientPlayer rotateElytra* interpolation is not tracked; use targets directly */
    m->left_wing->rx = f7;
    m->left_wing->ry = f10;
    m->left_wing->rz = f8;
    m->right_wing->rpx = -m->left_wing->rpx;
    m->right_wing->ry = -m->left_wing->ry;
    m->right_wing->rpy = m->left_wing->rpy;
    m->right_wing->rx = m->left_wing->rx;
    m->right_wing->rz = -m->left_wing->rz;
}

static void elytra_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelElytra *m = (ModelElytra *)mm;
    (void)f; (void)f2; (void)f3; (void)f4; (void)f5;
    mb_flush(); glDisable(GL_CULL_FACE);
    if (ent_is_child(e)) {
        mb_push();
        mb_scale(0.5f, 0.5f, 0.5f);
        mb_translate(0.0f, 1.5f, -0.1f);
        mp_render(m->left_wing, f6);
        mp_render(m->right_wing, f6);
        mb_pop();
    } else {
        mp_render(m->left_wing, f6);
        mp_render(m->right_wing, f6);
    }
}

Model *mdl_elytra_new(void) {
    ModelElytra *m = xcalloc(1, sizeof *m);
    model_init(&m->base, "ModelElytra", 64, 32);
    /* ModelElytra: the LEFT wing is the un-mirrored box at -10, the RIGHT one the mirrored box at 0 */
    m->left_wing = mp_new(&m->base, 22, 0);
    mp_add_box(m->left_wing, -10.0f, 0.0f, 0.0f, 10, 20, 2, 1.0f);
    m->right_wing = mp_new(&m->base, 22, 0);
    m->right_wing->mirror = 1;
    mp_add_box(m->right_wing, 0.0f, 0.0f, 0.0f, 10, 20, 2, 1.0f);
    m->base.render = elytra_render;
    m->base.set_angles = elytra_set_angles;
    return &m->base;
}

/* ------------------------------------------------------------------ ModelShulker (shared by RenderShulker and TileEntityShulkerBoxRenderer) */
static void mdl_shulker_set_angles(Model *mm, float f, float f2, float f3, float f4, float f5, float f6, Entity *e) {
    ModelShulker *m = (ModelShulker *)mm;
    (void)f; (void)f2; (void)f6;
    float f7 = f3 - (float)(e ? e->ticksExisted : 0);
    float prev = e ? ent_float(e, "shulker.prev_peek", 0.0f) : 0.0f, cur = e ? ent_float(e, "shulker.peek", 0.0f) : 0.0f;
    float peek = prev + (cur - prev) * f7;
    float f8 = (0.5f + peek) * PI_F;
    float f9 = -1.0f + mh_sin(f8);
    float f10 = 0.0f;
    if (f8 > PI_F) f10 = mh_sin(f3 * 0.1f) * 0.7f;
    mp_set_rp(m->lid, 0.0f, 16.0f + mh_sin(f8) * 8.0f + f10, 0.0f);
    m->lid->ry = peek > 0.3f ? f9 * f9 * f9 * f9 * PI_F * 0.125f : 0.0f;
    m->head->rx = f5 * (PI_F / 180);
    m->head->ry = f4 * (PI_F / 180);
}

static void mdl_shulker_render(Model *mm, Entity *e, float f, float f2, float f3, float f4, float f5, float f6) {
    ModelShulker *m = (ModelShulker *)mm;
    (void)e; (void)f; (void)f2; (void)f3; (void)f4; (void)f5;
    mp_render(m->base, f6);
    mp_render(m->lid, f6);
}

Model *mdl_shulker_new(void) {
    ModelShulker *m = xcalloc(1, sizeof *m);
    model_init(&m->base_model, "ModelShulker", 64, 32);
    m->base_model.tex_h = 64;
    m->base_model.tex_w = 64;
    m->lid = mp_new(&m->base_model, 0, 0);
    m->base = mp_new(&m->base_model, 0, 0);
    m->head = mp_new(&m->base_model, 0, 0);
    mp_add_box(mp_tex_offset(m->lid, 0, 0), -8, -16, -8, 16, 12, 16, 0.0f);
    mp_set_rp(m->lid, 0, 24, 0);
    mp_add_box(mp_tex_offset(m->base, 0, 28), -8, -8, -8, 16, 8, 16, 0.0f);
    mp_set_rp(m->base, 0, 24, 0);
    mp_add_box(mp_tex_offset(m->head, 0, 52), -3, 0, -3, 6, 6, 6, 0.0f);
    mp_set_rp(m->head, 0, 12, 0);
    m->base_model.set_angles = mdl_shulker_set_angles;
    m->base_model.render = mdl_shulker_render;
    return &m->base_model;
}

/* ------------------------------------------------------------------ registry */
static Model *mk_biped(void) { return mdl_biped_new(0.0f, 0.0f, 64, 32); }
static Model *mk_player(void) { return mdl_player_new(0.0f, 0); }
static Model *mk_player_slim(void) { return mdl_player_new(0.0f, 1); }
static Model *mk_zombie(void) { return mdl_zombie_new(0.0f, 0); }
static Model *mk_skeleton(void) { return mdl_skeleton_new(0.0f, 0); }
static Model *mk_elytra(void) { return mdl_elytra_new(); }
static Model *mk_shulker(void) { return mdl_shulker_new(); }

/* expect_parts = ModelRenderer instances in boxList (ModelPlayer: biped 7 + deadmau5 + cape + replaced arms/legs + wear) */
static const ModelInfo CORE_MODELS[] = {
    {"ModelBiped", mk_biped, 7, 7, 64, 32},
    {"ModelPlayer", mk_player, 16, 16, 64, 64},
    {"ModelPlayerSlim", mk_player_slim, 17, 17, 64, 64},
    {"ModelZombie", mk_zombie, 7, 7, 64, 64},
    {"ModelSkeleton", mk_skeleton, 11, 11, 64, 32},
    {"ModelElytra", mk_elytra, 2, 2, 64, 32},
    {"ModelShulker", mk_shulker, 3, 3, 64, 64},
};

#define MAX_MODEL_TABLES 16
static struct { const ModelInfo *t; int n; } g_tables[MAX_MODEL_TABLES];
static int g_table_count;
static StrMap g_model_cache;
static int g_registry_init;

void model_register_table(const ModelInfo *table, int count) {
    for (int i = 0; i < g_table_count; i++) if (g_tables[i].t == table) return;
    if (g_table_count < MAX_MODEL_TABLES) { g_tables[g_table_count].t = table; g_tables[g_table_count].n = count; g_table_count++; }
}

void model_entity_register_passive(void) SC_WEAK;
void model_entity_register_hostile(void) SC_WEAK;
void model_entity_register_misc(void) SC_WEAK;
void model_entity_register_tile(void) SC_WEAK;

static void registry_init(void) {
    if (g_registry_init) return;
    g_registry_init = 1;
    model_register_table(CORE_MODELS, (int)(sizeof CORE_MODELS / sizeof CORE_MODELS[0]));
    if (model_entity_register_passive) model_entity_register_passive();
    if (model_entity_register_hostile) model_entity_register_hostile();
    if (model_entity_register_misc) model_entity_register_misc();
    if (model_entity_register_tile) model_entity_register_tile();
}

int model_info_count(void) {
    registry_init();
    int n = 0;
    for (int i = 0; i < g_table_count; i++) n += g_tables[i].n;
    return n;
}

const ModelInfo *model_info_at(int idx) {
    registry_init();
    for (int i = 0; i < g_table_count; i++) {
        if (idx < g_tables[i].n) return &g_tables[i].t[idx];
        idx -= g_tables[i].n;
    }
    return NULL;
}

Model *model_get(const char *key) {
    registry_init();
    Model *m = strmap_get(&g_model_cache, key);
    if (m) return m;
    for (int i = 0; i < g_table_count; i++)
        for (int j = 0; j < g_tables[i].n; j++)
            if (!strcmp(g_tables[i].t[j].key, key)) {
                m = g_tables[i].t[j].make();
                strmap_put(&g_model_cache, key, m);
                return m;
            }
    log_warn("model_entity: unknown model %s", key);
    return NULL;
}
