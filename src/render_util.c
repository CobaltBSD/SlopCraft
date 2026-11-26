/* render_util.c - GL 1.1 helpers shared by the world/GUI renderers (VertexBuf, Frustum) plus internal helpers used
 * by render_block.c / render_chunks.c: the chunk mesh builder (RMesh), CPU lightmap sampling, a monotonic clock and
 * the ChunkCache-style packed light lookup (Block.getPackedLightmapCoords and its overrides). All of it is declared in
 * render.h, the internal half under "section meshes".
 */
#include "render.h"
#include "blocks_internal.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>   /* QueryPerformanceCounter */
#else
#include <time.h>
#endif

/* ======================================================================== VertexBuf */

void vb_clear(VertexBuf *b) { b->count = 0; }

void vb_push(VertexBuf *b, float x, float y, float z, float u, float v, uint32_t argb) {
    if (b->count == b->cap) {
        b->cap = b->cap ? b->cap * 2 : 256;
        b->v = xrealloc(b->v, sizeof(Vertex) * (size_t)b->cap);
    }
    Vertex *p = &b->v[b->count++];
    p->u = u; p->v = v;
    p->r = (uint8_t)(argb >> 16); p->g = (uint8_t)(argb >> 8); p->b = (uint8_t)argb; p->a = (uint8_t)(argb >> 24);
    p->x = x; p->y = y; p->z = z;
}

void vb_draw(const VertexBuf *b, GLenum mode) {
    if (!b->count) return;
    glInterleavedArrays(GL_T2F_C4UB_V3F, 0, b->v);
    glDrawArrays(mode, 0, b->count);
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glDisableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_VERTEX_ARRAY);
}

/* ======================================================================== Frustum */

static void plane_norm(float *p) {
    float l = (float)sqrt((double)(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]));
    if (l > 0.0f) { p[0] /= l; p[1] /= l; p[2] /= l; p[3] /= l; }
}

void frustum_from_gl(Frustum *f) {
    float pr[16], mv[16], c[16];
    glGetFloatv(GL_PROJECTION_MATRIX, pr);
    glGetFloatv(GL_MODELVIEW_MATRIX, mv);
    /* column-major: c = pr * mv */
    for (int col = 0; col < 4; col++)
        for (int row = 0; row < 4; row++) {
            float s = 0.0f;
            for (int k = 0; k < 4; k++) s += pr[k * 4 + row] * mv[col * 4 + k];
            c[col * 4 + row] = s;
        }
    for (int i = 0; i < 3; i++) {
        for (int k = 0; k < 4; k++) {
            float r3 = c[k * 4 + 3], ri = c[k * 4 + i];
            f->p[i * 2][k] = r3 + ri;       /* left, bottom, near */
            f->p[i * 2 + 1][k] = r3 - ri;   /* right, top, far */
        }
    }
    for (int i = 0; i < 6; i++) plane_norm(f->p[i]);
}

int frustum_box_visible(const Frustum *f, float x0, float y0, float z0, float x1, float y1, float z1) {
    for (int i = 0; i < 6; i++) {
        const float *p = f->p[i];
        float x = p[0] >= 0.0f ? x1 : x0, y = p[1] >= 0.0f ? y1 : y0, z = p[2] >= 0.0f ? z1 : z0;
        if (p[0] * x + p[1] * y + p[2] * z + p[3] < 0.0f) return 0;
    }
    return 1;
}

/* ======================================================================== RMesh */

void rmesh_reserve(RMesh *m, int extra) {
    if (m->count + extra <= m->cap) return;
    int nc = m->cap ? m->cap : 64;
    while (nc < m->count + extra) nc *= 2;
    m->v = xrealloc(m->v, sizeof(Vertex) * (size_t)nc);
    m->a = xrealloc(m->a, sizeof(RVAttr) * (size_t)nc);
    m->cap = nc;
}

void rmesh_push(RMesh *m, float x, float y, float z, float u, float v,
                uint8_t r, uint8_t g, uint8_t b, uint8_t a, float sky, float blk) {
    if (m->count == m->cap) rmesh_reserve(m, 1);
    Vertex *p = &m->v[m->count];
    RVAttr *q = &m->a[m->count++];
    p->u = u; p->v = v; p->x = x; p->y = y; p->z = z;
    p->r = r; p->g = g; p->b = b; p->a = a;
    q->sky = sky; q->blk = blk; q->r = r; q->g = g; q->b = b; q->a = a;
}

void rmesh_free(RMesh *m) { free(m->v); free(m->a); memset(m, 0, sizeof *m); }

/* ======================================================================== lightmap */

/* Bilinear sample of the 16x16 lightmap (vanilla layout: index = sky * 16 + block, texel x = block, y = sky) exactly
 * as GL would sample the lightmap texture with GL_LINEAR/GL_CLAMP and the texture matrix scale(1/256) translate(8):
 * texel = (c + 8) / 256 * 16 - 0.5 = c / 16, clamped to [0, 15]. c is in 0..240 space. */
#define LM_IDX(b, s) (((s) * 16 + (b)) * 3)
void lightmap_sample(const uint8_t *rgb256, float sky, float blk, uint8_t out[3]) {
    float tb = clampf(blk / 16.0f, 0.0f, 15.0f), ts = clampf(sky / 16.0f, 0.0f, 15.0f);
    int b0 = (int)tb, s0 = (int)ts;
    int b1 = b0 < 15 ? b0 + 1 : 15, s1 = s0 < 15 ? s0 + 1 : 15;
    float fb = tb - (float)b0, fs = ts - (float)s0;
    const uint8_t *c00 = &rgb256[LM_IDX(b0, s0)], *c01 = &rgb256[LM_IDX(b0, s1)];
    const uint8_t *c10 = &rgb256[LM_IDX(b1, s0)], *c11 = &rgb256[LM_IDX(b1, s1)];
    for (int i = 0; i < 3; i++) {
        float lo = (float)c00[i] + ((float)c01[i] - (float)c00[i]) * fs;
        float hi = (float)c10[i] + ((float)c11[i] - (float)c10[i]) * fs;
        float v = lo + (hi - lo) * fb;
        int iv = (int)(v + 0.5f);
        out[i] = (uint8_t)clampi(iv, 0, 255);
    }
}

/* ======================================================================== clock */

#ifdef _WIN32
double render_now_seconds(void) {
    static LARGE_INTEGER freq;
    LARGE_INTEGER t;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)freq.QuadPart;
}
#else
double render_now_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}
#endif

/* ======================================================================== packed light (ChunkCache semantics) */

int g_mesh_direct = 1;

/* sc: the mesh build's section cache (world.h world_section_cache_for), read directly inside its window - the same
 * answers world_get_state and world_get_light_for give, without a call and a thread-local read each; NULL (any
 * caller outside a build, or SC_MESHDIRECT=0) goes through the world calls */
static inline BState cc_state(const WorldSectionCache *sc, World *w, int x, int y, int z) {
    int i = sc ? world_scache_index(sc, x, y, z) : -1;
    return i >= 0 ? sc->state[i] : world_get_state(w, x, y, z);
}

/* ChunkCache.getLightFor */
static int cc_light_for(const WorldSectionCache *sc, World *w, LightType t, int x, int y, int z) {
    if (y < 0 || y >= 256) return t == LIGHT_SKY ? 15 : 0;
    int i = sc ? world_scache_index(sc, x, y, z) : -1;
    if (i >= 0) {
        uint8_t v = (t == LIGHT_SKY ? sc->sky : sc->blk)[i];
        if (v != 0xFF) return v;   /* 0xFF: not read yet (SC_LIGHTPREFILL=0), which the world call does */
    }
    return world_get_light_for(w, t, x, y, z);
}

/* ChunkCache.getLightForExt */
static int cc_light_ext(const WorldSectionCache *sc, World *w, LightType t, int x, int y, int z) {
    if (t == LIGHT_SKY && !w->has_sky_light) return 0;
    if (y < 0 || y >= 256) return t == LIGHT_SKY ? 15 : 0;
    BState s = cc_state(sc, w, x, y, z);
    const Block *b = bs_block(s);
    if (b->cls->use_neighbor_brightness(b, s)) {
        int n = 0;
        for (int f = 0; f < 6; f++) {
            int v = cc_light_for(sc, w, t, x + FACE_DX[f], y + FACE_DY[f], z + FACE_DZ[f]);
            if (v > n) n = v;
            if (n >= 15) return n;
        }
        return n;
    }
    return cc_light_for(sc, w, t, x, y, z);
}

/* ChunkCache.getCombinedLight */
static int cc_combined(const WorldSectionCache *sc, World *w, int x, int y, int z, int min_block) {
    int sky = cc_light_ext(sc, w, LIGHT_SKY, x, y, z);
    int blk = cc_light_ext(sc, w, LIGHT_BLOCK, x, y, z);
    if (blk < min_block) blk = min_block;
    return sky << 20 | blk << 4;
}

/* IBlockState.getPackedLightmapCoords(access, pos) for the state `s` being rendered, evaluated at x,y,z.
 * Overrides: BlockLiquid (max of pos and pos.up), BlockMagma (0xF000F0), Block default incl. the BlockSlab
 * fallback to the block below. (BlockStairs delegates to its model state, which uses the default path.) */
int render_packed_light_sc(const WorldSectionCache *sc, World *w, BState s, int x, int y, int z) {
    const Block *b = bs_block(s);
    int id = b->id;
    if (id == ID_FLOWING_WATER || id == ID_WATER || id == ID_FLOWING_LAVA || id == ID_LAVA) {
        int n = cc_combined(sc, w, x, y, z, 0), n2 = cc_combined(sc, w, x, y + 1, z, 0);
        int n3 = n & 0xFF, n4 = n2 & 0xFF, n5 = n >> 16 & 0xFF, n6 = n2 >> 16 & 0xFF;
        return (n3 > n4 ? n3 : n4) | (n5 > n6 ? n5 : n6) << 16;
    }
    /* [luasys] BlockFluidBase.getPackedLightmapCoords: the same over the block past the surface, pos.down(densityDir) -
     * above it, below a gas */
    if (b->flags & BF_FLUID_LIGHT) {
        int dy = b->flags & BF_FLUID_LIGHT_DOWN ? -1 : 1;
        int n = cc_combined(sc, w, x, y, z, 0), n2 = cc_combined(sc, w, x, y + dy, z, 0);
        int n3 = n & 0xFF, n4 = n2 & 0xFF, n5 = n >> 16 & 0xFF, n6 = n2 >> 16 & 0xFF;
        return (n3 > n4 ? n3 : n4) | (n5 > n6 ? n5 : n6) << 16;
    }
    if (id == ID_MAGMA) return 0xF000F0;
    int n = cc_combined(sc, w, x, y, z, b->cls->light_value(b, s));
    if (n == 0 && b->cls->java_name && !strncmp(b->cls->java_name, "BlockSlab", 9)) {
        BState below = cc_state(sc, w, x, y - 1, z);
        const Block *bb = bs_block(below);
        return cc_combined(sc, w, x, y - 1, z, bb->cls->light_value(bb, below));
    }
    return n;
}

int render_packed_light(World *w, BState s, int x, int y, int z) {
    return render_packed_light_sc(g_mesh_direct ? world_section_cache_for(w) : NULL, w, s, x, y, z);
}
