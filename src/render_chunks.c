/* render_chunks.c - chunk section meshes (RenderGlobal / ViewFrustum / RenderChunk / ChunkRenderDispatcher in 1.12.2)
 * for OpenGL 1.1: per 16^3 section and RenderLayer a client-side interleaved T2F_C4UB_V3F array (positions relative
 * to the section origin) plus per-vertex base colour and lightmap coordinates used to recolour on the CPU when the
 * lightmap changes.
 *
 * Coordinate convention for chunks_draw_layer: the caller's modelview must contain only the camera rotation (camera at
 * the origin, like vanilla's RenderGlobal); each section is drawn with glTranslatef(origin - camera). The Frustum
 * passed in must therefore be built (frustum_from_gl) with that same camera-relative modelview.
 *
 * Internal exports:
 *   const uint8_t *chunks_lightmap_table(void);
 *   int chunks_debug_build_section(World *w, int cx, int sy, int cz, int layer_quad_counts[LAYER_COUNT]);
 *   int chunks_debug_vertex(int layer, int index, float out[10]);   x,y,z,u,v,r,g,b,sky,blk of the last debug build
 */
#include "render.h"
#include "blocks_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

/* ---- keep in sync with render_util.c / render_block.c ---- */
typedef struct RVAttr { float sky, blk; uint8_t r, g, b, a; } RVAttr;
typedef struct RMesh { Vertex *v; RVAttr *a; int count, cap; } RMesh;

void   rmesh_reserve(RMesh *m, int extra);
void   rmesh_free(RMesh *m);
void   lightmap_sample(const uint8_t *rgb256, float sky, float blk, uint8_t out[3]);
double render_now_seconds(void);
int    blockrender_block(World *w, BState stored, int x, int y, int z, RMesh *out, float ox, float oy, float oz, int smooth);
void   blockrender_reset_cache(void);
void   render_colors_set_biome_blend(int enabled);

const uint8_t *chunks_lightmap_table(void);
int chunks_debug_build_section(World *w, int cx, int sy, int cz, int layer_quad_counts[LAYER_COUNT]);
int chunks_debug_vertex(int layer, int index, float out[10]);

/* ======================================================================== state */

/* Quads of a layer grouped by the face they belong to (Facing order, 6 = not axis aligned), so a group whose faces
 * all point away from the camera is never submitted. plane_min/plane_max are the group's face coordinates relative
 * to the section origin. */
typedef struct FaceGroup { int start, count; float plane_min, plane_max; } FaceGroup;

typedef struct Section {
    uint8_t built, dirty;
    RMesh layer[LAYER_COUNT];
    FaceGroup group[LAYER_COUNT][7];
    int lm_rev[LAYER_COUNT];
    uint64_t vis;          /* SetVisibility: bit (from * 6 + to) set when faces connect through the section */
    int frame;             /* last BFS frame that reached this section */
} Section;

typedef struct Column {
    int cx, cz;
    Section sec[CHUNK_SECTIONS];
    struct Column *next;
} Column;

#define COL_BUCKETS 4096

static World *g_w;
static RenderSettings g_set = {8, 2, 1, 4, 1};
static Column *g_cols[COL_BUCKETS];
static uint8_t g_lightmap[768];
static int g_lm_rev = 1;
static uint8_t *g_lut;          /* (blk * 241 + sky) * 3, for integer coords, built lazily per revision */
static int g_lut_rev;
static double g_sort_x = -1e30, g_sort_y = -1e30, g_sort_z = -1e30;
static ChunkStats g_stats;

static uint32_t col_hash(int cx, int cz) { return ((uint32_t)cx * 0x9E3779B1u ^ (uint32_t)cz * 0x85EBCA77u) & (COL_BUCKETS - 1); }

static Column *col_find(int cx, int cz) {
    for (Column *c = g_cols[col_hash(cx, cz)]; c; c = c->next)
        if (c->cx == cx && c->cz == cz) return c;
    return NULL;
}

static Column *col_get(int cx, int cz) {
    Column *c = col_find(cx, cz);
    if (c) return c;
    c = xcalloc(1, sizeof *c);
    c->cx = cx; c->cz = cz;
    uint32_t h = col_hash(cx, cz);
    c->next = g_cols[h];
    g_cols[h] = c;
    return c;
}

static void col_free(Column *c) {
    for (int s = 0; s < CHUNK_SECTIONS; s++)
        for (int l = 0; l < LAYER_COUNT; l++) rmesh_free(&c->sec[s].layer[l]);
    free(c);
}

static void default_lightmap(void) {
    for (int b = 0; b < 16; b++)
        for (int s = 0; s < 16; s++) {
            int v = (b > s ? b : s) * 17;
            uint8_t *p = &g_lightmap[(b * 16 + s) * 3];
            p[0] = p[1] = p[2] = (uint8_t)v;
        }
}

const uint8_t *chunks_lightmap_table(void) { return g_lightmap; }

static void apply_settings(const RenderSettings *s) {
    if (s) g_set = *s;
    g_leaves_fancy = g_set.fancy_graphics ? 1 : 0;
    render_colors_set_biome_blend(g_set.biome_blend);
    blockrender_reset_cache();
}

/* BlockLeaves.getRenderLayer depends on the graphics setting */
static RenderLayer block_layer(const Block *b) {
    if (b->id == ID_LEAVES || b->id == ID_LEAVES2) return g_leaves_fancy ? LAYER_CUTOUT_MIPPED : LAYER_SOLID;
    return b->layer;
}

void chunks_init(World *w, const RenderSettings *s) {
    chunks_shutdown();
    g_w = w;
    default_lightmap();
    g_lm_rev++;
    apply_settings(s);
}

void chunks_shutdown(void) {
    for (int i = 0; i < COL_BUCKETS; i++) {
        Column *c = g_cols[i];
        while (c) { Column *n = c->next; col_free(c); c = n; }
        g_cols[i] = NULL;
    }
    free(g_lut); g_lut = NULL; g_lut_rev = 0;
    g_sort_x = g_sort_y = g_sort_z = -1e30;
    memset(&g_stats, 0, sizeof g_stats);
    g_w = NULL;
}

void chunks_settings_changed(const RenderSettings *s) {
    apply_settings(s);
    for (int i = 0; i < COL_BUCKETS; i++)
        for (Column *c = g_cols[i]; c; c = c->next)
            for (int sy = 0; sy < CHUNK_SECTIONS; sy++) c->sec[sy].dirty = 1;
}

void chunks_mark_dirty(int x0, int y0, int z0, int x1, int y1, int z1) {
    x0 -= 1; y0 -= 1; z0 -= 1; x1 += 1; y1 += 1; z1 += 1;
    int sy0 = clampi(y0 >> 4, 0, CHUNK_SECTIONS - 1), sy1 = clampi(y1 >> 4, 0, CHUNK_SECTIONS - 1);
    if (y1 < 0 || y0 > 255) return;
    for (int cx = x0 >> 4; cx <= x1 >> 4; cx++)
        for (int cz = z0 >> 4; cz <= z1 >> 4; cz++) {
            Column *c = col_find(cx, cz);
            if (!c) continue;
            for (int sy = sy0; sy <= sy1; sy++) c->sec[sy].dirty = 1;
        }
}

void chunks_set_lightmap(const uint8_t *rgb256) {
    if (!memcmp(g_lightmap, rgb256, sizeof g_lightmap)) return;
    /* A new lightmap recolours every visible section's vertices on the CPU (vanilla just re-uploads a texture), and
     * the sky light drifts by a fraction of a level most ticks. Ignore changes below one step against the lightmap
     * currently applied, so dawn and dusk do not rebuild colours every frame; the error stays under 3/255. */
    int max_delta = 0;
    for (size_t i = 0; i < sizeof g_lightmap; i++) {
        int d = (int)g_lightmap[i] - (int)rgb256[i];
        if (d < 0) d = -d;
        if (d > max_delta) max_delta = d;
    }
    if (max_delta < 3) return;
    memcpy(g_lightmap, rgb256, sizeof g_lightmap);
    g_lm_rev++;
}

/* ======================================================================== translucency sort */

/* BufferBuilder.sortVertexData: quads sorted by squared distance of their centre from the camera, farthest first
 * (stable, like Arrays.sort on Integer[]). cam is relative to the section origin. */
static float *g_sort_key;
static int cmp_quad_desc(const void *a, const void *b) {
    int ia = *(const int *)a, ib = *(const int *)b;
    float fa = g_sort_key[ia], fb = g_sort_key[ib];
    if (fb < fa) return -1;
    if (fb > fa) return 1;
    return ia - ib;   /* stable */
}

static void sort_quads(RMesh *m, float cx, float cy, float cz) {
    int n = m->count / 4;
    if (n < 2) return;
    float *key = xmalloc(sizeof(float) * (size_t)n);
    int *idx = xmalloc(sizeof(int) * (size_t)n);
    for (int i = 0; i < n; i++) {
        const Vertex *v = &m->v[i * 4];
        float x = (v[0].x + v[1].x + v[2].x + v[3].x) * 0.25f - cx;
        float y = (v[0].y + v[1].y + v[2].y + v[3].y) * 0.25f - cy;
        float z = (v[0].z + v[1].z + v[2].z + v[3].z) * 0.25f - cz;
        key[i] = x * x + y * y + z * z;
        idx[i] = i;
    }
    g_sort_key = key;
    qsort(idx, (size_t)n, sizeof(int), cmp_quad_desc);
    Vertex *nv = xmalloc(sizeof(Vertex) * (size_t)m->cap);
    RVAttr *na = xmalloc(sizeof(RVAttr) * (size_t)m->cap);
    for (int i = 0; i < n; i++) {
        memcpy(&nv[i * 4], &m->v[idx[i] * 4], sizeof(Vertex) * 4);
        memcpy(&na[i * 4], &m->a[idx[i] * 4], sizeof(RVAttr) * 4);
    }
    free(m->v); free(m->a);
    m->v = nv; m->a = na;
    free(key); free(idx);
}

/* ======================================================================== building */

static void mesh_shrink(RMesh *m) {
    if (m->count == 0) { rmesh_free(m); return; }
    if (m->cap > m->count + m->count / 2 + 64) {
        m->v = xrealloc(m->v, sizeof(Vertex) * (size_t)m->count);
        m->a = xrealloc(m->a, sizeof(RVAttr) * (size_t)m->count);
        m->cap = m->count;
    }
}

/* VisGraph.computeVisibility: flood fill the non-opaque cells of a section and record which faces each connected
 * region touches. Fewer than 256 opaque blocks means everything is visible (like vanilla). */
static uint64_t compute_visibility(const ChunkSection *cs) {
    const uint64_t ALL = (1ULL << 36) - 1;
    if (!cs || cs->block_ref_count < 256) return ALL;
    static uint8_t opaque[4096];
    int opaque_count = 0;
    for (int i = 0; i < 4096; i++) {
        uint16_t raw = cs->blocks[i];
        int o = 0;
        if (raw >> 4) {
            BState st = block_state_from_legacy(raw >> 4, raw & 15);
            o = blk_opaque(st);
        }
        opaque[i] = (uint8_t)o;
        opaque_count += o;
    }
    if (opaque_count < 256) return ALL;
    static uint8_t seen[4096];
    static uint16_t queue[4096];
    memset(seen, 0, sizeof seen);
    uint64_t vis = 0;
    for (int start = 0; start < 4096; start++) {
        int sx = start & 15, sz = start >> 4 & 15, sy = start >> 8 & 15;
        int edge = sx == 0 || sx == 15 || sy == 0 || sy == 15 || sz == 0 || sz == 15;
        if (!edge || opaque[start] || seen[start]) continue;
        int head = 0, tail = 0, faces = 0;
        queue[tail++] = (uint16_t)start;
        seen[start] = 1;
        while (head < tail) {
            int c = queue[head++];
            int x = c & 15, z = c >> 4 & 15, y = c >> 8 & 15;
            if (y == 0) faces |= 1 << FACE_DOWN;
            if (y == 15) faces |= 1 << FACE_UP;
            if (z == 0) faces |= 1 << FACE_NORTH;
            if (z == 15) faces |= 1 << FACE_SOUTH;
            if (x == 0) faces |= 1 << FACE_WEST;
            if (x == 15) faces |= 1 << FACE_EAST;
            for (int f = 0; f < 6; f++) {
                int nx = x + FACE_DX[f], ny = y + FACE_DY[f], nz = z + FACE_DZ[f];
                if (nx < 0 || ny < 0 || nz < 0 || nx > 15 || ny > 15 || nz > 15) continue;
                int n = (ny << 8) | (nz << 4) | nx;
                if (seen[n] || opaque[n]) continue;
                seen[n] = 1;
                queue[tail++] = (uint16_t)n;
            }
        }
        for (int a = 0; a < 6; a++)
            if (faces >> a & 1)
                for (int b = 0; b < 6; b++)
                    if (faces >> b & 1) vis |= 1ULL << (a * 6 + b);
    }
    return vis;
}

/* Facing of an axis-aligned quad from its winding (front faces are counter-clockwise), or 6 when the quad is not
 * flat on an axis (cross models, stairs' slanted faces, fluids). plane receives the face coordinate. */
static int quad_facing(const Vertex *q, float *plane) {
    float ax = q[1].x - q[0].x, ay = q[1].y - q[0].y, az = q[1].z - q[0].z;
    float bx = q[2].x - q[0].x, by = q[2].y - q[0].y, bz = q[2].z - q[0].z;
    float nx = ay * bz - az * by, ny = az * bx - ax * bz, nz = ax * by - ay * bx;
    const float eps = 1e-6f;
    if (fabsf(ny) < eps && fabsf(nz) < eps && fabsf(nx) > eps &&
        q[0].x == q[1].x && q[0].x == q[2].x && q[0].x == q[3].x) { *plane = q[0].x; return nx > 0 ? FACE_EAST : FACE_WEST; }
    if (fabsf(nx) < eps && fabsf(nz) < eps && fabsf(ny) > eps &&
        q[0].y == q[1].y && q[0].y == q[2].y && q[0].y == q[3].y) { *plane = q[0].y; return ny > 0 ? FACE_UP : FACE_DOWN; }
    if (fabsf(nx) < eps && fabsf(ny) < eps && fabsf(nz) > eps &&
        q[0].z == q[1].z && q[0].z == q[2].z && q[0].z == q[3].z) { *plane = q[0].z; return nz > 0 ? FACE_SOUTH : FACE_NORTH; }
    return 6;
}

/* Reorders the mesh so each facing's quads are contiguous and records the groups. */
static void group_mesh(RMesh *m, FaceGroup *groups, int enabled) {
    memset(groups, 0, sizeof(FaceGroup) * 7);
    int nq = m->count / 4;
    if (!enabled || nq == 0) {
        groups[6].start = 0;
        groups[6].count = m->count;
        return;
    }
    static uint8_t *face;
    static float *plane;
    static int cap;
    if (nq > cap) { cap = nq * 2; face = xrealloc(face, (size_t)cap); plane = xrealloc(plane, sizeof(float) * (size_t)cap); }
    int counts[7] = {0, 0, 0, 0, 0, 0, 0};
    for (int i = 0; i < nq; i++) {
        face[i] = (uint8_t)quad_facing(&m->v[i * 4], &plane[i]);
        counts[face[i]]++;
    }
    int at = 0;
    for (int g = 0; g < 7; g++) {
        groups[g].start = at * 4;
        groups[g].count = counts[g] * 4;
        groups[g].plane_min = 1e30f;
        groups[g].plane_max = -1e30f;
        at += counts[g];
    }
    Vertex *nv = xmalloc(sizeof(Vertex) * (size_t)m->count);
    RVAttr *na = xmalloc(sizeof(RVAttr) * (size_t)m->count);
    int at_g[7];
    for (int g = 0; g < 7; g++) at_g[g] = groups[g].start;
    for (int i = 0; i < nq; i++) {
        int g = face[i];
        memcpy(nv + at_g[g], m->v + i * 4, sizeof(Vertex) * 4);
        memcpy(na + at_g[g], m->a + i * 4, sizeof(RVAttr) * 4);
        at_g[g] += 4;
        if (g < 6) {
            if (plane[i] < groups[g].plane_min) groups[g].plane_min = plane[i];
            if (plane[i] > groups[g].plane_max) groups[g].plane_max = plane[i];
        }
    }
    free(m->v);
    free(m->a);
    m->v = nv;
    m->a = na;
    m->cap = m->count;      /* the regrouped arrays are exactly count long */
}

/* RenderChunk.rebuildChunk for one section. Returns total quads. */
static int build_section(World *w, Section *sec, Chunk *ch, int cx, int sy, int cz, double cam_x, double cam_y, double cam_z) {
    for (int l = 0; l < LAYER_COUNT; l++) { sec->layer[l].count = 0; sec->lm_rev[l] = 0; }
    ChunkSection *cs = ch ? ch->sections[sy] : NULL;
    int ox = cx * 16, oy = sy * 16, oz = cz * 16;
    int smooth = g_set.smooth_lighting > 0;
    if (cs && cs->block_ref_count > 0) {
        for (int lz = 0; lz < 16; lz++)          /* BlockPos.getAllInBoxMutable order: x fastest, then y, then z */
            for (int ly = 0; ly < 16; ly++)
                for (int lx = 0; lx < 16; lx++) {
                    uint16_t raw = cs->blocks[(ly << 8) | (lz << 4) | lx];
                    if ((raw >> 4) == 0) continue;
                    BState s = block_state_from_legacy(raw >> 4, raw & 15);
                    const Block *b = bs_block(s);
                    if (b->cls->render_type(b, b->default_state) == RENDER_INVISIBLE) continue;
                    blockrender_block(w, s, ox + lx, oy + ly, oz + lz, &sec->layer[block_layer(b)],
                                      (float)ox, (float)oy, (float)oz, smooth);
                }
    }
    int quads = 0;
    for (int l = 0; l < LAYER_COUNT; l++) {
        RMesh *m = &sec->layer[l];
        m->count -= m->count % 4;
        if (l == LAYER_TRANSLUCENT && m->count)
            sort_quads(m, (float)(cam_x - ox), (float)(cam_y - oy), (float)(cam_z - oz));
        mesh_shrink(m);
        /* the translucent layer is re-sorted by distance as the camera moves, so it stays one group */
        group_mesh(m, sec->group[l], l != LAYER_TRANSLUCENT && !getenv("SC_NO_FACEGROUPS"));
        quads += m->count / 4;
    }
    sec->vis = compute_visibility(cs);
    sec->built = 1;
    sec->dirty = 0;
    if (ch) ch->dirty_sections[sy] = 0;
    return quads;
}

static Section g_debug_sec;

int chunks_debug_build_section(World *w, int cx, int sy, int cz, int layer_quad_counts[LAYER_COUNT]) {
    World *saved = g_w;
    g_w = w;
    Chunk *ch = world_get_chunk_if_loaded(w, cx, cz);
    int total = build_section(w, &g_debug_sec, ch, cx, sy, cz, cx * 16 + 8.0, sy * 16 + 8.0, cz * 16 + 8.0);
    for (int l = 0; l < LAYER_COUNT; l++) if (layer_quad_counts) layer_quad_counts[l] = g_debug_sec.layer[l].count / 4;
    g_w = saved;
    return total;
}

int chunks_debug_vertex(int layer, int index, float out[10]) {
    if (layer < 0 || layer >= LAYER_COUNT) return 0;
    const RMesh *m = &g_debug_sec.layer[layer];
    if (index < 0 || index >= m->count) return 0;
    const Vertex *v = &m->v[index];
    const RVAttr *a = &m->a[index];
    out[0] = v->x; out[1] = v->y; out[2] = v->z; out[3] = v->u; out[4] = v->v;
    out[5] = a->r; out[6] = a->g; out[7] = a->b; out[8] = a->sky; out[9] = a->blk;
    return 1;
}

/* Face group of the last debug build: start/count are vertex indices, plane the face coordinate range. */
int chunks_debug_group(int layer, int face, int *start, int *count, float *plane_min, float *plane_max) {
    if (layer < 0 || layer >= LAYER_COUNT || face < 0 || face > 6) return 0;
    const FaceGroup *g = &g_debug_sec.group[layer][face];
    *start = g->start;
    *count = g->count;
    *plane_min = g->plane_min;
    *plane_max = g->plane_max;
    return 1;
}

typedef struct Cand { int cx, sy, cz; double d2; } Cand;
static int cmp_cand(const void *a, const void *b) {
    double da = ((const Cand *)a)->d2, db = ((const Cand *)b)->d2;
    return da < db ? -1 : da > db ? 1 : 0;
}

static int neighbours_loaded(World *w, int cx, int cz) {
    for (int dz = -1; dz <= 1; dz++)
        for (int dx = -1; dx <= 1; dx++)
            if (!world_get_chunk_if_loaded(w, cx + dx, cz + dz)) return 0;
    return 1;
}

void chunks_update(double cam_x, double cam_y, double cam_z, double budget_seconds) {
    if (!g_w) return;
    double t0 = render_now_seconds();
    int ccx = floor_i(cam_x) >> 4, ccz = floor_i(cam_z) >> 4;
    int r = g_set.render_distance < 2 ? 2 : g_set.render_distance;

    /* drop meshes out of range */
    int total = 0;
    for (int i = 0; i < COL_BUCKETS; i++) {
        Column **pp = &g_cols[i];
        while (*pp) {
            Column *c = *pp;
            if (abs(c->cx - ccx) > r + 1 || abs(c->cz - ccz) > r + 1 || !world_get_chunk_if_loaded(g_w, c->cx, c->cz)) {
                *pp = c->next;
                col_free(c);
                continue;
            }
            for (int sy = 0; sy < CHUNK_SECTIONS; sy++) total += c->sec[sy].built;
            pp = &c->next;
        }
    }
    g_stats.sections_total = total;

    static Cand *cands;
    static int cand_cap;
    int nc = 0;
    for (int dz = -r; dz <= r; dz++)
        for (int dx = -r; dx <= r; dx++) {
            int cx = ccx + dx, cz = ccz + dz;
            Chunk *ch = world_get_chunk_if_loaded(g_w, cx, cz);
            if (!ch) continue;
            Column *col = col_find(cx, cz);
            int checked = 0, ready = 0;
            for (int sy = 0; sy < CHUNK_SECTIONS; sy++) {
                Section *s = col ? &col->sec[sy] : NULL;
                if (s && s->built && !s->dirty && !ch->dirty_sections[sy]) continue;
                if (!checked) { ready = neighbours_loaded(g_w, cx, cz); checked = 1; }
                if (!ready) break;
                if (nc == cand_cap) { cand_cap = cand_cap ? cand_cap * 2 : 1024; cands = xrealloc(cands, sizeof(Cand) * (size_t)cand_cap); }
                double ex = cx * 16 + 8.0 - cam_x, ey = sy * 16 + 8.0 - cam_y, ez = cz * 16 + 8.0 - cam_z;
                cands[nc].cx = cx; cands[nc].sy = sy; cands[nc].cz = cz; cands[nc].d2 = ex * ex + ey * ey + ez * ez;
                nc++;
            }
        }
    if (nc > 1) qsort(cands, (size_t)nc, sizeof(Cand), cmp_cand);
    int built = 0;
    for (int i = 0; i < nc; i++) {
        Chunk *ch = world_get_chunk_if_loaded(g_w, cands[i].cx, cands[i].cz);
        ChunkSection *cs = ch->sections[cands[i].sy];
        int empty = !cs || cs->block_ref_count <= 0;
        if (!empty && built > 0 && render_now_seconds() - t0 > budget_seconds) break;
        Column *col = col_get(cands[i].cx, cands[i].cz);
        build_section(g_w, &col->sec[cands[i].sy], ch, cands[i].cx, cands[i].sy, cands[i].cz, cam_x, cam_y, cam_z);
        if (!empty) built++;
    }
    g_stats.sections_built_last = built;
}

/* ======================================================================== drawing */

static void build_lut(void) {
    if (g_lut && g_lut_rev == g_lm_rev) return;
    if (!g_lut) g_lut = xmalloc(241 * 241 * 3);
    for (int b = 0; b <= 240; b++)
        for (int s = 0; s <= 240; s++) lightmap_sample(g_lightmap, (float)s, (float)b, &g_lut[(b * 241 + s) * 3]);
    g_lut_rev = g_lm_rev;
}

static void recolour(RMesh *m) {
    build_lut();
    for (int i = 0; i < m->count; i++) {
        const RVAttr *a = &m->a[i];
        Vertex *v = &m->v[i];
        uint8_t tmp[3];
        const uint8_t *lm;
        int si = (int)a->sky, bi = (int)a->blk;
        if ((float)si == a->sky && (float)bi == a->blk && si >= 0 && si <= 240 && bi >= 0 && bi <= 240) {
            lm = &g_lut[(bi * 241 + si) * 3];
        } else {
            lightmap_sample(g_lightmap, a->sky, a->blk, tmp);
            lm = tmp;
        }
        v->r = (uint8_t)((a->r * lm[0] + 127) / 255);
        v->g = (uint8_t)((a->g * lm[1] + 127) / 255);
        v->b = (uint8_t)((a->b * lm[2] + 127) / 255);
        v->a = a->a;
    }
}

typedef struct Vis { Section *s; int ox, oy, oz; double d2; } Vis;
static int cmp_vis_near(const void *a, const void *b) {
    double da = ((const Vis *)a)->d2, db = ((const Vis *)b)->d2;
    return da < db ? -1 : da > db ? 1 : 0;
}

int chunks_draw_layer(RenderLayer layer, double cam_x, double cam_y, double cam_z, const Frustum *f) {
    if ((int)layer < 0 || layer >= LAYER_COUNT) return 0;
    static Vis *vis;
    static int vis_cap;
    int nv = 0;
    int ccx = floor_i(cam_x) >> 4, ccz = floor_i(cam_z) >> 4;
    int r = g_set.render_distance < 2 ? 2 : g_set.render_distance;
    /* RenderGlobal.setupTerrain: breadth-first walk from the camera's section, only leaving a section through a face
     * that its VisGraph connects to the face we entered by, never walking back towards the camera, and only into
     * sections inside the frustum. Done on the solid layer (first each frame) and reused for the others. */
    static struct Walk { Section *s; int cx, sy, cz; uint8_t dirs; int8_t from; } *walk;
    static int walk_cap, walk_n, frame_no;
    if (layer == LAYER_SOLID || frame_no == 0) {
        frame_no++;
        walk_n = 0;
        static int occlusion = -1;
        if (occlusion < 0) occlusion = getenv("SC_NO_OCCLUSION") == NULL;
        int csy = clampi(floor_i(cam_y) >> 4, 0, CHUNK_SECTIONS - 1);
        Column *start = col_find(ccx, ccz);
        if (start) {
            if (!walk_cap) { walk_cap = 4096; walk = xmalloc(sizeof *walk * (size_t)walk_cap); }
            walk[0].s = &start->sec[csy]; walk[0].cx = ccx; walk[0].sy = csy; walk[0].cz = ccz;
            walk[0].dirs = 0; walk[0].from = -1;
            walk[0].s->frame = frame_no;
            walk_n = 1;
            for (int head = 0; head < walk_n; head++) {
                struct Walk cur_w = walk[head];
                uint64_t sv = cur_w.s->built ? cur_w.s->vis : ~0ULL;
                for (int face = 0; face < 6; face++) {
                    if (cur_w.dirs >> FACE_OPPOSITE[face] & 1) continue;
                    if (cur_w.from >= 0 && occlusion && !(sv >> (FACE_OPPOSITE[cur_w.from] * 6 + face) & 1)) continue;
                    int nx = cur_w.cx + FACE_DX[face], ny = cur_w.sy + FACE_DY[face], nz = cur_w.cz + FACE_DZ[face];
                    if (ny < 0 || ny >= CHUNK_SECTIONS || abs(nx - ccx) > r || abs(nz - ccz) > r) continue;
                    Column *nc = col_find(nx, nz);
                    if (!nc) continue;
                    Section *ns = &nc->sec[ny];
                    if (ns->frame == frame_no) continue;
                    ns->frame = frame_no;
                    float x0 = (float)(nx * 16 - cam_x), y0 = (float)(ny * 16 - cam_y), z0 = (float)(nz * 16 - cam_z);
                    if (f && !frustum_box_visible(f, x0, y0, z0, x0 + 16.0f, y0 + 16.0f, z0 + 16.0f)) continue;
                    if (walk_n == walk_cap) { walk_cap *= 2; walk = xrealloc(walk, sizeof *walk * (size_t)walk_cap); }
                    walk[walk_n].s = ns; walk[walk_n].cx = nx; walk[walk_n].sy = ny; walk[walk_n].cz = nz;
                    walk[walk_n].dirs = (uint8_t)(cur_w.dirs | 1 << face);
                    walk[walk_n].from = (int8_t)face;
                    walk_n++;
                }
            }
        }
    }
    for (int i = 0; i < walk_n; i++) {
        Section *s = walk[i].s;
        if (s->layer[layer].count == 0) continue;
        int ox = walk[i].cx * 16, oy = walk[i].sy * 16, oz = walk[i].cz * 16;
        if (nv == vis_cap) { vis_cap = vis_cap ? vis_cap * 2 : 512; vis = xrealloc(vis, sizeof(Vis) * (size_t)vis_cap); }
        double ex = ox + 8.0 - cam_x, ey = oy + 8.0 - cam_y, ez = oz + 8.0 - cam_z;
        vis[nv].s = s; vis[nv].ox = ox; vis[nv].oy = oy; vis[nv].oz = oz; vis[nv].d2 = ex * ex + ey * ey + ez * ez;
        nv++;
    }
    if (nv > 1) qsort(vis, (size_t)nv, sizeof(Vis), cmp_vis_near);

    if (layer == LAYER_TRANSLUCENT) {
        /* RenderGlobal.renderBlockLayer: resort (up to 15 nearest) when the camera moved more than 1 block */
        double dx = cam_x - g_sort_x, dy = cam_y - g_sort_y, dz = cam_z - g_sort_z;
        if (dx * dx + dy * dy + dz * dz > 1.0) {
            g_sort_x = cam_x; g_sort_y = cam_y; g_sort_z = cam_z;
            for (int i = 0; i < nv && i < 15; i++) {
                RMesh *m = &vis[i].s->layer[layer];
                sort_quads(m, (float)(cam_x - vis[i].ox), (float)(cam_y - vis[i].oy), (float)(cam_z - vis[i].oz));
            }
        }
    }

    int quads = 0;
    int back_to_front = layer == LAYER_TRANSLUCENT;
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    for (int k = 0; k < nv; k++) {
        Vis *vi = &vis[back_to_front ? nv - 1 - k : k];
        RMesh *m = &vi->s->layer[layer];
        if (vi->s->lm_rev[layer] != g_lm_rev) { recolour(m); vi->s->lm_rev[layer] = g_lm_rev; }
        glPushMatrix();
        glTranslatef((float)(vi->ox - cam_x), (float)(vi->oy - cam_y), (float)(vi->oz - cam_z));
        glInterleavedArrays(GL_T2F_C4UB_V3F, 0, m->v);
        /* submit only the facings that can be seen from here (positions are relative to the section origin) */
        float rx = (float)(cam_x - vi->ox), ry = (float)(cam_y - vi->oy), rz = (float)(cam_z - vi->oz);
        const FaceGroup *gr = vi->s->group[layer];
        for (int g = 0; g < 7; g++) {
            if (gr[g].count == 0) continue;
            if (g == FACE_DOWN && ry >= gr[g].plane_max) continue;
            if (g == FACE_UP && ry <= gr[g].plane_min) continue;
            if (g == FACE_NORTH && rz >= gr[g].plane_max) continue;
            if (g == FACE_SOUTH && rz <= gr[g].plane_min) continue;
            if (g == FACE_WEST && rx >= gr[g].plane_max) continue;
            if (g == FACE_EAST && rx <= gr[g].plane_min) continue;
            glDrawArrays(GL_QUADS, gr[g].start, gr[g].count);
            quads += gr[g].count / 4;
        }
        glPopMatrix();
    }
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glDisableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_VERTEX_ARRAY);

    if (layer == LAYER_SOLID) { g_stats.sections_visible = 0; g_stats.quads = 0; }
    if (nv > g_stats.sections_visible) g_stats.sections_visible = nv;
    g_stats.quads += quads;
    return quads;
}

void chunks_stats(ChunkStats *out) { if (out) *out = g_stats; }
