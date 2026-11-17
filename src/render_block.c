/* render_block.c - BlockRendererDispatcher.renderBlock, BlockModelRenderer (renderModelSmooth / renderModelFlat,
 * AmbientOcclusionFace, EnumNeighborInfo, VertexTranslations, fillQuadBounds) and BlockFluidRenderer.renderFluid
 * from 1.12.2, writing into CPU chunk meshes (RMesh), plus the immediate-mode model helpers from render.h.
 *
 * Internal exports (used by render_chunks.c):
 *   int  blockrender_block(World *w, BState stored, int x, int y, int z, RMesh *out, float ox, float oy, float oz, int smooth);
 *   int  blockrender_block_hidden(World *w, BState stored, int x, int y, int z, BState *memo, int *memo_ok);
 *   void blockrender_reset_cache(void);
 * Needs from render_chunks.c:
 *   const uint8_t *chunks_lightmap_table(void);
 */
#include "render.h"
#include "render_gl.h"
#include "blocks_internal.h"
#include "textures.h"   /* TextureUtil.anaglyphColor */
#include <stdlib.h>
#include <string.h>
#include <math.h>

/* ---- keep in sync with render_util.c / render_chunks.c ---- */
typedef struct RVAttr { float sky, blk; uint8_t r, g, b, a; } RVAttr;
typedef struct RMesh { Vertex *v; RVAttr *a; int count, cap; } RMesh;

void rmesh_reserve(RMesh *m, int extra);
void rmesh_push(RMesh *m, float x, float y, float z, float u, float v,
                uint8_t r, uint8_t g, uint8_t b, uint8_t a, float sky, float blk);
void lightmap_sample(const uint8_t *rgb256, float sky, float blk, uint8_t out[3]);
int  render_packed_light(World *w, BState s, int x, int y, int z);
const uint8_t *chunks_lightmap_table(void);

int  blockrender_block(World *w, BState stored, int x, int y, int z, RMesh *out, float ox, float oy, float oz, int smooth);
int  blockrender_block_hidden(World *w, BState stored, int x, int y, int z, BState *memo, int *memo_ok);
void blockrender_reset_cache(void);
int  models_get_state_sets(BState s, const ModelVariantSet **out, int max);       /* model.c */
extern const struct BakedModel *(*g_models_mod_state)(uint32_t s, int x, int y, int z, int *handled);   /* model.c */

#define MAX_PARTS 32

/* ======================================================================== small helpers */

static BState st(World *w, int x, int y, int z) { return world_get_state(w, x, y, z); }
static float ao_value_at(World *w, int x, int y, int z) {
    BState s = st(w, x, y, z);
    const Block *b = bs_block(s);
    return b->cls->ao_light_value(b, s);
}
static int translucent_at(World *w, int x, int y, int z) { return (bs_block(st(w, x, y, z))->flags & BF_TRANSLUCENT) != 0; }

/* FaceBakery.getFaceShadeColor: vertex colour byte baked into the quad */
static int face_shade_byte(Facing f) {
    static const float B[6] = {0.5f, 1.0f, 0.8f, 0.8f, 0.6f, 0.6f};
    return clampi((int)(B[f] * 255.0f), 0, 255);
}

/* ======================================================================== fillQuadBounds */

enum { AO_D = 0, AO_U, AO_N, AO_S, AO_W, AO_E, AO_FD, AO_FU, AO_FN, AO_FS, AO_FW, AO_FE };

static void fill_quad_bounds(int full_cube, const BakedQuad *q, float *farr, int *flag0, int *flag1) {
    float f2 = 32.0f, f3 = 32.0f, f4 = 32.0f, f5 = -32.0f, f6 = -32.0f, f7 = -32.0f;
    for (int n = 0; n < 4; n++) {
        float f = q->pos[n][0], f8 = q->pos[n][1], f9 = q->pos[n][2];
        if (f < f2) f2 = f;
        if (f8 < f3) f3 = f8;
        if (f9 < f4) f4 = f9;
        if (f > f5) f5 = f;
        if (f8 > f6) f6 = f8;
        if (f9 > f7) f7 = f9;
    }
    if (farr) {
        farr[FACE_WEST] = f2; farr[FACE_EAST] = f5;
        farr[FACE_DOWN] = f3; farr[FACE_UP] = f6;
        farr[FACE_NORTH] = f4; farr[FACE_SOUTH] = f7;
        farr[FACE_WEST + 6] = 1.0f - f2; farr[FACE_EAST + 6] = 1.0f - f5;
        farr[FACE_DOWN + 6] = 1.0f - f3; farr[FACE_UP + 6] = 1.0f - f6;
        farr[FACE_NORTH + 6] = 1.0f - f4; farr[FACE_SOUTH + 6] = 1.0f - f7;
    }
    switch (q->face) {
    case FACE_DOWN:
        *flag1 = f2 >= 1.0E-4f || f4 >= 1.0E-4f || f5 <= 0.9999f || f7 <= 0.9999f;
        *flag0 = (f3 < 1.0E-4f || full_cube) && f3 == f6;
        break;
    case FACE_UP:
        *flag1 = f2 >= 1.0E-4f || f4 >= 1.0E-4f || f5 <= 0.9999f || f7 <= 0.9999f;
        *flag0 = (f6 > 0.9999f || full_cube) && f3 == f6;
        break;
    case FACE_NORTH:
        *flag1 = f2 >= 1.0E-4f || f3 >= 1.0E-4f || f5 <= 0.9999f || f6 <= 0.9999f;
        *flag0 = (f4 < 1.0E-4f || full_cube) && f4 == f7;
        break;
    case FACE_SOUTH:
        *flag1 = f2 >= 1.0E-4f || f3 >= 1.0E-4f || f5 <= 0.9999f || f6 <= 0.9999f;
        *flag0 = (f7 > 0.9999f || full_cube) && f4 == f7;
        break;
    case FACE_WEST:
        *flag1 = f3 >= 1.0E-4f || f4 >= 1.0E-4f || f6 <= 0.9999f || f7 <= 0.9999f;
        *flag0 = (f2 < 1.0E-4f || full_cube) && f2 == f5;
        break;
    default: /* EAST */
        *flag1 = f3 >= 1.0E-4f || f4 >= 1.0E-4f || f6 <= 0.9999f || f7 <= 0.9999f;
        *flag0 = (f5 > 0.9999f || full_cube) && f2 == f5;
        break;
    }
}

/* ======================================================================== AmbientOcclusionFace */

/* EnumNeighborInfo.corners */
static const uint8_t AO_CORNERS[6][4] = {
    {FACE_WEST, FACE_EAST, FACE_NORTH, FACE_SOUTH},
    {FACE_EAST, FACE_WEST, FACE_NORTH, FACE_SOUTH},
    {FACE_UP, FACE_DOWN, FACE_EAST, FACE_WEST},
    {FACE_WEST, FACE_EAST, FACE_DOWN, FACE_UP},
    {FACE_UP, FACE_DOWN, FACE_NORTH, FACE_SOUTH},
    {FACE_DOWN, FACE_UP, FACE_NORTH, FACE_SOUTH},
};

/* EnumNeighborInfo.vert0Weights..vert3Weights (Orientation.shape) */
static const uint8_t AO_WEIGHTS[6][4][8] = {
    { /* DOWN */
        {AO_FW, AO_S, AO_FW, AO_FS, AO_W, AO_FS, AO_W, AO_S},
        {AO_FW, AO_N, AO_FW, AO_FN, AO_W, AO_FN, AO_W, AO_N},
        {AO_FE, AO_N, AO_FE, AO_FN, AO_E, AO_FN, AO_E, AO_N},
        {AO_FE, AO_S, AO_FE, AO_FS, AO_E, AO_FS, AO_E, AO_S},
    },
    { /* UP */
        {AO_E, AO_S, AO_E, AO_FS, AO_FE, AO_FS, AO_FE, AO_S},
        {AO_E, AO_N, AO_E, AO_FN, AO_FE, AO_FN, AO_FE, AO_N},
        {AO_W, AO_N, AO_W, AO_FN, AO_FW, AO_FN, AO_FW, AO_N},
        {AO_W, AO_S, AO_W, AO_FS, AO_FW, AO_FS, AO_FW, AO_S},
    },
    { /* NORTH */
        {AO_U, AO_FW, AO_U, AO_W, AO_FU, AO_W, AO_FU, AO_FW},
        {AO_U, AO_FE, AO_U, AO_E, AO_FU, AO_E, AO_FU, AO_FE},
        {AO_D, AO_FE, AO_D, AO_E, AO_FD, AO_E, AO_FD, AO_FE},
        {AO_D, AO_FW, AO_D, AO_W, AO_FD, AO_W, AO_FD, AO_FW},
    },
    { /* SOUTH */
        {AO_U, AO_FW, AO_FU, AO_FW, AO_FU, AO_W, AO_U, AO_W},
        {AO_D, AO_FW, AO_FD, AO_FW, AO_FD, AO_W, AO_D, AO_W},
        {AO_D, AO_FE, AO_FD, AO_FE, AO_FD, AO_E, AO_D, AO_E},
        {AO_U, AO_FE, AO_FU, AO_FE, AO_FU, AO_E, AO_U, AO_E},
    },
    { /* WEST */
        {AO_U, AO_S, AO_U, AO_FS, AO_FU, AO_FS, AO_FU, AO_S},
        {AO_U, AO_N, AO_U, AO_FN, AO_FU, AO_FN, AO_FU, AO_N},
        {AO_D, AO_N, AO_D, AO_FN, AO_FD, AO_FN, AO_FD, AO_N},
        {AO_D, AO_S, AO_D, AO_FS, AO_FD, AO_FS, AO_FD, AO_S},
    },
    { /* EAST */
        {AO_FD, AO_S, AO_FD, AO_FS, AO_D, AO_FS, AO_D, AO_S},
        {AO_FD, AO_N, AO_FD, AO_FN, AO_D, AO_FN, AO_D, AO_N},
        {AO_FU, AO_N, AO_FU, AO_FN, AO_U, AO_FN, AO_U, AO_N},
        {AO_FU, AO_S, AO_FU, AO_FS, AO_U, AO_FS, AO_U, AO_S},
    },
};

/* VertexTranslations */
static const uint8_t AO_VT[6][4] = {{0, 1, 2, 3}, {2, 3, 0, 1}, {3, 0, 1, 2}, {0, 1, 2, 3}, {3, 0, 1, 2}, {1, 2, 3, 0}};

typedef struct AOFace { float mul[4]; int bright[4]; } AOFace;

static int ao_brightness(int n, int n2, int n3, int n4) {
    if (n == 0) n = n4;
    if (n2 == 0) n2 = n4;
    if (n3 == 0) n3 = n4;
    return (n + n2 + n3 + n4) >> 2 & 0xFF00FF;
}

static int vertex_brightness(int n, int n2, int n3, int n4, float f, float f2, float f3, float f4) {
    int n5 = (int)((float)(n >> 16 & 0xFF) * f + (float)(n2 >> 16 & 0xFF) * f2 + (float)(n3 >> 16 & 0xFF) * f3 + (float)(n4 >> 16 & 0xFF) * f4) & 0xFF;
    int n6 = (int)((float)(n & 0xFF) * f + (float)(n2 & 0xFF) * f2 + (float)(n3 & 0xFF) * f3 + (float)(n4 & 0xFF) * f4) & 0xFF;
    return n5 << 16 | n6;
}

static void ao_update(AOFace *ao, World *w, BState s, int x, int y, int z, Facing face, const float *farr, int flag0, int flag1) {
    int dx = FACE_DX[face], dy = FACE_DY[face], dz = FACE_DZ[face];
    int px = flag0 ? x + dx : x, py = flag0 ? y + dy : y, pz = flag0 ? z + dz : z;
    const uint8_t *cn = AO_CORNERS[face];
    int cx[4], cy[4], cz[4];
    for (int i = 0; i < 4; i++) { cx[i] = px + FACE_DX[cn[i]]; cy[i] = py + FACE_DY[cn[i]]; cz[i] = pz + FACE_DZ[cn[i]]; }
    int n5 = render_packed_light(w, s, cx[0], cy[0], cz[0]);
    int n6 = render_packed_light(w, s, cx[1], cy[1], cz[1]);
    int n7 = render_packed_light(w, s, cx[2], cy[2], cz[2]);
    int n8 = render_packed_light(w, s, cx[3], cy[3], cz[3]);
    float f5 = ao_value_at(w, cx[0], cy[0], cz[0]);
    float f6 = ao_value_at(w, cx[1], cy[1], cz[1]);
    float f7 = ao_value_at(w, cx[2], cy[2], cz[2]);
    float f8 = ao_value_at(w, cx[3], cy[3], cz[3]);
    int bl = translucent_at(w, cx[0] + dx, cy[0] + dy, cz[0] + dz);
    int bl2 = translucent_at(w, cx[1] + dx, cy[1] + dy, cz[1] + dz);
    int bl3 = translucent_at(w, cx[2] + dx, cy[2] + dy, cz[2] + dz);
    int bl4 = translucent_at(w, cx[3] + dx, cy[3] + dy, cz[3] + dz);
    float f4, f3, f2, f;
    int n4, n3, n2, n;
    const int c2 = cn[2], c3 = cn[3];
    if (bl3 || bl) {
        int qx = cx[0] + FACE_DX[c2], qy = cy[0] + FACE_DY[c2], qz = cz[0] + FACE_DZ[c2];
        f4 = ao_value_at(w, qx, qy, qz); n4 = render_packed_light(w, s, qx, qy, qz);
    } else { f4 = f5; n4 = n5; }
    if (bl4 || bl) {
        int qx = cx[0] + FACE_DX[c3], qy = cy[0] + FACE_DY[c3], qz = cz[0] + FACE_DZ[c3];
        f3 = ao_value_at(w, qx, qy, qz); n3 = render_packed_light(w, s, qx, qy, qz);
    } else { f3 = f5; n3 = n5; }
    if (bl3 || bl2) {
        int qx = cx[1] + FACE_DX[c2], qy = cy[1] + FACE_DY[c2], qz = cz[1] + FACE_DZ[c2];
        f2 = ao_value_at(w, qx, qy, qz); n2 = render_packed_light(w, s, qx, qy, qz);
    } else { f2 = f6; n2 = n6; }
    if (bl4 || bl2) {
        int qx = cx[1] + FACE_DX[c3], qy = cy[1] + FACE_DY[c3], qz = cz[1] + FACE_DZ[c3];
        f = ao_value_at(w, qx, qy, qz); n = render_packed_light(w, s, qx, qy, qz);
    } else { f = f6; n = n6; }
    int n9 = render_packed_light(w, s, x, y, z);
    if (flag0 || !blk_opaque(st(w, x + dx, y + dy, z + dz))) n9 = render_packed_light(w, s, x + dx, y + dy, z + dz);
    float f9 = flag0 ? ao_value_at(w, px, py, pz) : ao_value_at(w, x, y, z);
    const uint8_t *vt = AO_VT[face];
    float f10 = (f8 + f5 + f3 + f9) * 0.25f;
    float f11 = (f7 + f5 + f4 + f9) * 0.25f;
    float f12 = (f7 + f6 + f2 + f9) * 0.25f;
    float f13 = (f8 + f6 + f + f9) * 0.25f;
    int b0 = ao_brightness(n8, n5, n3, n9);
    int b1 = ao_brightness(n7, n5, n4, n9);
    int b2 = ao_brightness(n7, n6, n2, n9);
    int b3 = ao_brightness(n8, n6, n, n9);
    if (!flag1 /* || !doNonCubicWeight (always true in 1.12.2) */) {
        ao->bright[vt[0]] = b0; ao->bright[vt[1]] = b1; ao->bright[vt[2]] = b2; ao->bright[vt[3]] = b3;
        ao->mul[vt[0]] = f10; ao->mul[vt[1]] = f11; ao->mul[vt[2]] = f12; ao->mul[vt[3]] = f13;
    } else {
        for (int v = 0; v < 4; v++) {
            const uint8_t *wt = AO_WEIGHTS[face][v];
            float w0 = farr[wt[0]] * farr[wt[1]];
            float w1 = farr[wt[2]] * farr[wt[3]];
            float w2 = farr[wt[4]] * farr[wt[5]];
            float w3 = farr[wt[6]] * farr[wt[7]];
            ao->mul[vt[v]] = f10 * w0 + f11 * w1 + f12 * w2 + f13 * w3;
            ao->bright[vt[v]] = vertex_brightness(b0, b1, b2, b3, w0, w1, w2, w3);
        }
    }
}

/* ======================================================================== model rendering */

typedef struct BlockCtx {
    World *w;
    BState s;             /* actual state */
    BState stored;
    const Block *b;
    int x, y, z;
    float bx, by, bz;     /* block position + offset - origin */
    RMesh *out;
    int tint_cached, tint_color;
    int tint_index_cached;
    int full_cube;
} BlockCtx;

int g_anaglyph_enable;   /* EntityRenderer.anaglyphEnable (set each frame from the option) */

static void quad_tint(BlockCtx *c, const BakedQuad *q, float *tr, float *tg, float *tb) {
    if (!c->tint_cached || c->tint_index_cached != q->tint_index) {
        c->tint_color = block_color_multiplier(c->s, c->w, c->x, c->y, c->z, q->tint_index);
        if (g_anaglyph_enable) c->tint_color = tex_anaglyph_color((uint32_t)c->tint_color);   /* BlockModelRenderer */
        c->tint_index_cached = q->tint_index;
        c->tint_cached = 1;
    }
    int n = c->tint_color;
    *tr = (float)(n >> 16 & 0xFF) / 255.0f;
    *tg = (float)(n >> 8 & 0xFF) / 255.0f;
    *tb = (float)(n & 0xFF) / 255.0f;
}

static void emit_quad(BlockCtx *c, const BakedQuad *q, const int *bright, const float *mul, int tinted, float tr, float tg, float tb) {
    int base = q->shade ? face_shade_byte(q->face) : 255;
    rmesh_reserve(c->out, 4);
    for (int i = 0; i < 4; i++) {
        float mr, mg, mb;
        if (mul) { mr = mul[i] * tr; mg = mul[i] * tg; mb = mul[i] * tb; }
        else { mr = tr; mg = tg; mb = tb; }
        uint8_t r, g, b, a = 255;
        if (q->has_color) {
            /* a vertex colour of the quad's own (UnpackedBakedQuad's COLOR element: ModelFluid's), which Forge's
             * VertexLighterFlat multiplies by the tint, the diffuse shading and the occlusion, keeping its alpha */
            uint32_t vc = q->color[i];
            r = (uint8_t)(int)((float)base * mr * (float)(vc >> 16 & 0xFF) / 255.0f);
            g = (uint8_t)(int)((float)base * mg * (float)(vc >> 8 & 0xFF) / 255.0f);
            b = (uint8_t)(int)((float)base * mb * (float)(vc & 0xFF) / 255.0f);
            a = (uint8_t)(vc >> 24);
        } else if (mul || tinted) {
            r = (uint8_t)(int)((float)base * mr);
            g = (uint8_t)(int)((float)base * mg);
            b = (uint8_t)(int)((float)base * mb);
        } else {
            r = g = b = (uint8_t)base;
        }
        int p = bright[i];
        rmesh_push(c->out, c->bx + q->pos[i][0], c->by + q->pos[i][1], c->bz + q->pos[i][2], q->uv[i][0], q->uv[i][1],
                   r, g, b, a, (float)(p >> 16 & 0xFFFF), (float)(p & 0xFFFF));
    }
}

static void quads_smooth(BlockCtx *c, const BakedQuad *q, float *farr, AOFace *ao) {
    int flag0 = 0, flag1 = 0;
    fill_quad_bounds(c->full_cube, q, farr, &flag0, &flag1);
    ao_update(ao, c->w, c->s, c->x, c->y, c->z, q->face, farr, flag0, flag1);
    float tr = 1.0f, tg = 1.0f, tb = 1.0f;
    if (q->tint_index >= 0) quad_tint(c, q, &tr, &tg, &tb);
    emit_quad(c, q, ao->bright, ao->mul, q->tint_index >= 0, tr, tg, tb);
}

static void quads_flat(BlockCtx *c, const BakedQuad *q, int light, int general) {
    if (general) {
        int flag0 = 0, flag1 = 0;
        fill_quad_bounds(c->full_cube, q, NULL, &flag0, &flag1);
        if (flag0) light = render_packed_light(c->w, c->s, c->x + FACE_DX[q->face], c->y + FACE_DY[q->face], c->z + FACE_DZ[q->face]);
        else light = render_packed_light(c->w, c->s, c->x, c->y, c->z);
    }
    int br[4] = {light, light, light, light};
    float tr = 1.0f, tg = 1.0f, tb = 1.0f;
    if (q->tint_index >= 0) quad_tint(c, q, &tr, &tg, &tb);
    emit_quad(c, q, br, NULL, q->tint_index >= 0, tr, tg, tb);
}

/* BlockModelRenderer.renderModel (checkSides = true) over all multipart parts */
static int render_model(BlockCtx *c, const BakedModel **parts, int np, int smooth) {
    int any = 0;
    float farr[12];
    AOFace ao;
    memset(&ao, 0, sizeof ao);
    int use_ao = smooth && c->b->cls->light_value(c->b, c->s) == 0 && np > 0 && parts[0]->ambient_occlusion;
    /* the cull faces the parts have quads for (bit f), gathered in one pass rather than one pass per face */
    unsigned faces = 0;
    for (int p = 0; p < np; p++)
        for (int i = 0; i < parts[p]->quad_count; i++) {
            int cf = parts[p]->quads[i].cull_face;
            if (cf >= 0 && cf < 6) faces |= 1u << cf;
        }
    int side_default = c->b->cls->should_side_render == block_default_should_side_render, have_bb = 0;
    AABB bb;
    for (int f = 0; f < 6; f++) {
        if (!(faces >> f & 1)) continue;
        /* BlockRendererDispatcher.renderBlock reassigns iBlockState to getActualState before handing it to
         * renderModel, so BlockModelRenderer's shouldSideBeRendered check is on the ACTUAL state, not the stored
         * one. It matters wherever shouldSideBeRendered reads a property getActualState computes. */
        if (side_default) {
            /* Block.shouldSideBeRendered itself (block_default_side_with_box), with the bounding box fetched once
             * for the block rather than once per face: built-in bounding boxes are pure functions of the block,
             * the state and the world, which nothing changes in between, and mod blocks never take this path */
            if (!have_bb) { bb = c->b->cls->bounding_box(c->b, c->s, c->w, c->x, c->y, c->z); have_bb = 1; }
            if (!block_default_side_with_box(&bb, c->w, c->x, c->y, c->z, (Facing)f)) continue;
        } else if (!c->b->cls->should_side_render(c->b, c->s, c->w, c->x, c->y, c->z, (Facing)f)) continue;
        int light = use_ao ? 0 : render_packed_light(c->w, c->s, c->x + FACE_DX[f], c->y + FACE_DY[f], c->z + FACE_DZ[f]);
        for (int p = 0; p < np; p++)
            for (int i = 0; i < parts[p]->quad_count; i++) {
                const BakedQuad *q = &parts[p]->quads[i];
                if (q->cull_face != f) continue;
                if (use_ao) quads_smooth(c, q, farr, &ao); else quads_flat(c, q, light, 0);
            }
        any = 1;
    }
    for (int p = 0; p < np; p++)
        for (int i = 0; i < parts[p]->quad_count; i++) {
            const BakedQuad *q = &parts[p]->quads[i];
            if (q->cull_face != -1) continue;
            if (use_ao) quads_smooth(c, q, farr, &ao); else quads_flat(c, q, -1, 1);
            any = 1;
        }
    return any;
}

/* ======================================================================== fluids */

static int g_spr_cached;
static int g_spr_water[2], g_spr_lava[2], g_spr_overlay;

void blockrender_reset_cache(void) { g_spr_cached = 0; }

static const Sprite *sprite_or_missing(int idx) {
    const Sprite *sp = idx >= 0 ? models_sprite(idx) : NULL;
    return sp ? sp : models_missing_sprite();
}

static void fluid_sprites(void) {
    if (g_spr_cached) return;
    g_spr_water[0] = models_find_sprite("blocks/water_still");
    g_spr_water[1] = models_find_sprite("blocks/water_flow");
    g_spr_lava[0] = models_find_sprite("blocks/lava_still");
    g_spr_lava[1] = models_find_sprite("blocks/lava_flow");
    g_spr_overlay = models_find_sprite("blocks/water_overlay");
    g_spr_cached = 1;
}

static float spr_u(const Sprite *sp, double d) { float f = sp->u1 - sp->u0; return sp->u0 + f * (float)d / 16.0f; }
static float spr_v(const Sprite *sp, double d) { float f = sp->v1 - sp->v0; return sp->v0 + f * (float)d / 16.0f; }
static uint8_t col_b(float f) { return (uint8_t)(int)(f * 255.0f); }

typedef struct FluidOut { RMesh *m; double ox, oy, oz; } FluidOut;

static void fv(FluidOut *o, double x, double y, double z, float r, float g, float b, float u, float v, int sky, int blk) {
    rmesh_push(o->m, (float)(x - o->ox), (float)(y - o->oy), (float)(z - o->oz), u, v, col_b(r), col_b(g), col_b(b), 255,
               (float)sky, (float)blk);
}

/* BlockLiquid.shouldRenderSides */
static int liquid_should_render_sides(World *w, const Material *m, int x, int y, int z) {
    for (int i = -1; i <= 1; i++)
        for (int j = -1; j <= 1; j++) {
            BState s = st(w, x + i, y, z + j);
            const Block *b = bs_block(s);
            if (b->material == m || b->cls->is_full_block(b, s)) continue;
            return 1;
        }
    return 0;
}

/* BlockFluidRenderer.renderFluid */
static int render_fluid(World *w, BState s, int x, int y, int z, RMesh *out, double ox, double oy, double oz) {
    const Block *blk = bs_block(s);
    const Material *material = blk->material;
    int lava = material == &MAT_LAVA;
    fluid_sprites();
    const Sprite *spr0 = sprite_or_missing(lava ? g_spr_lava[0] : g_spr_water[0]);
    const Sprite *spr1 = sprite_or_missing(lava ? g_spr_lava[1] : g_spr_water[1]);
    int n = block_color_multiplier(s, w, x, y, z, 0);
    float f5 = (float)(n >> 16 & 0xFF) / 255.0f, f6 = (float)(n >> 8 & 0xFF) / 255.0f, f7 = (float)(n & 0xFF) / 255.0f;
    int up = blk->cls->should_side_render(blk, s, w, x, y, z, FACE_UP);
    int down = blk->cls->should_side_render(blk, s, w, x, y, z, FACE_DOWN);
    int sides[4] = {
        blk->cls->should_side_render(blk, s, w, x, y, z, FACE_NORTH),
        blk->cls->should_side_render(blk, s, w, x, y, z, FACE_SOUTH),
        blk->cls->should_side_render(blk, s, w, x, y, z, FACE_WEST),
        blk->cls->should_side_render(blk, s, w, x, y, z, FACE_EAST),
    };
    if (!(up || down || sides[0] || sides[1] || sides[2] || sides[3])) return 0;
    int any = 0;
    FluidOut o = {out, ox, oy, oz};
    float f12 = liquid_block_height(w, x, y, z, material);
    float f13 = liquid_block_height(w, x, y, z + 1, material);
    float f14 = liquid_block_height(w, x + 1, y, z + 1, material);
    float f15 = liquid_block_height(w, x + 1, y, z, material);
    double d = x, d2 = y, d3 = z;
    if (up) {
        float f22, f21, f20, f19, f18, f17, f3, f2;
        any = 1;
        float f4 = (float)liquid_flow_direction(w, x, y, z, material);
        const Sprite *sp = f4 > -999.0f ? spr1 : spr0;
        f12 -= 0.001f; f13 -= 0.001f; f14 -= 0.001f; f15 -= 0.001f;
        if (f4 < -999.0f) {
            f3 = spr_u(sp, 0.0);
            f22 = spr_v(sp, 0.0);
            f2 = f3;
            f21 = spr_v(sp, 16.0);
            f20 = spr_u(sp, 16.0);
            f19 = f21;
            f18 = f20;
            f17 = f22;
        } else {
            float f23 = mh_sin(f4) * 0.25f, f24 = mh_cos(f4) * 0.25f;
            f3 = spr_u(sp, 8.0f + (-f24 - f23) * 16.0f);
            f22 = spr_v(sp, 8.0f + (-f24 + f23) * 16.0f);
            f2 = spr_u(sp, 8.0f + (-f24 + f23) * 16.0f);
            f21 = spr_v(sp, 8.0f + (f24 + f23) * 16.0f);
            f20 = spr_u(sp, 8.0f + (f24 + f23) * 16.0f);
            f19 = spr_v(sp, 8.0f + (f24 - f23) * 16.0f);
            f18 = spr_u(sp, 8.0f + (f24 - f23) * 16.0f);
            f17 = spr_v(sp, 8.0f + (-f24 - f23) * 16.0f);
        }
        int n2 = render_packed_light(w, s, x, y, z);
        int n3 = n2 >> 16 & 0xFFFF, n4 = n2 & 0xFFFF;
        float f26 = 1.0f * f5, f27 = 1.0f * f6, f = 1.0f * f7;
        rmesh_reserve(out, 8);
        fv(&o, d + 0.0, d2 + (double)f12, d3 + 0.0, f26, f27, f, f3, f22, n3, n4);
        fv(&o, d + 0.0, d2 + (double)f13, d3 + 1.0, f26, f27, f, f2, f21, n3, n4);
        fv(&o, d + 1.0, d2 + (double)f14, d3 + 1.0, f26, f27, f, f20, f19, n3, n4);
        fv(&o, d + 1.0, d2 + (double)f15, d3 + 0.0, f26, f27, f, f18, f17, n3, n4);
        if (liquid_should_render_sides(w, material, x, y + 1, z)) {
            fv(&o, d + 0.0, d2 + (double)f12, d3 + 0.0, f26, f27, f, f3, f22, n3, n4);
            fv(&o, d + 1.0, d2 + (double)f15, d3 + 0.0, f26, f27, f, f18, f17, n3, n4);
            fv(&o, d + 1.0, d2 + (double)f14, d3 + 1.0, f26, f27, f, f20, f19, n3, n4);
            fv(&o, d + 0.0, d2 + (double)f13, d3 + 1.0, f26, f27, f, f2, f21, n3, n4);
        }
    }
    if (down) {
        float f4 = spr0->u0, f28 = spr0->u1, f3 = spr0->v0, f2 = spr0->v1;
        int n5 = render_packed_light(w, s, x, y - 1, z);
        int n6 = n5 >> 16 & 0xFFFF, n7 = n5 & 0xFFFF;
        rmesh_reserve(out, 4);
        fv(&o, d, d2, d3 + 1.0, 0.5f, 0.5f, 0.5f, f4, f2, n6, n7);
        fv(&o, d, d2, d3, 0.5f, 0.5f, 0.5f, f4, f3, n6, n7);
        fv(&o, d + 1.0, d2, d3, 0.5f, 0.5f, 0.5f, f28, f3, n6, n7);
        fv(&o, d + 1.0, d2, d3 + 1.0, 0.5f, 0.5f, 0.5f, f28, f2, n6, n7);
        any = 1;
    }
    for (int i = 0; i < 4; i++) {
        int n8 = 0, n9 = 0;
        if (i == 0) --n9;
        if (i == 1) ++n9;
        if (i == 2) --n8;
        if (i == 3) ++n8;
        int bx = x + n8, bz = z + n9;
        const Sprite *sp = spr1;
        int overlay = 0;
        if (!lava) {
            int nid = BS_ID(st(w, bx, y, bz));
            if (nid == ID_GLASS || nid == ID_STAINED_GLASS) {
                if (g_spr_overlay >= 0) sp = sprite_or_missing(g_spr_overlay);
                overlay = 1;
            }
        }
        if (!sides[i]) continue;
        float f30, f29;
        double d7, d6, d5, d4;
        if (i == 0) {
            f30 = f12; f29 = f15; d7 = d; d6 = d + 1.0; d5 = d3 + (double)0.001f; d4 = d3 + (double)0.001f;
        } else if (i == 1) {
            f30 = f14; f29 = f13; d7 = d + 1.0; d6 = d; d5 = d3 + 1.0 - (double)0.001f; d4 = d3 + 1.0 - (double)0.001f;
        } else if (i == 2) {
            f30 = f13; f29 = f12; d7 = d + (double)0.001f; d6 = d + (double)0.001f; d5 = d3 + 1.0; d4 = d3;
        } else {
            f30 = f15; f29 = f14; d7 = d + 1.0 - (double)0.001f; d6 = d + 1.0 - (double)0.001f; d5 = d3; d4 = d3 + 1.0;
        }
        any = 1;
        float f = spr_u(sp, 0.0);
        float f31 = spr_u(sp, 8.0);
        float f32 = spr_v(sp, (1.0f - f30) * 16.0f * 0.5f);
        float f33 = spr_v(sp, (1.0f - f29) * 16.0f * 0.5f);
        float f34 = spr_v(sp, 8.0);
        int n10 = render_packed_light(w, s, bx, y, bz);
        int n11 = n10 >> 16 & 0xFFFF, n12 = n10 & 0xFFFF;
        float f35 = i < 2 ? 0.8f : 0.6f;
        float f36 = 1.0f * f35 * f5, f37 = 1.0f * f35 * f6, f38 = 1.0f * f35 * f7;
        rmesh_reserve(out, 8);
        fv(&o, d7, d2 + (double)f30, d5, f36, f37, f38, f, f32, n11, n12);
        fv(&o, d6, d2 + (double)f29, d4, f36, f37, f38, f31, f33, n11, n12);
        fv(&o, d6, d2 + 0.0, d4, f36, f37, f38, f31, f34, n11, n12);
        fv(&o, d7, d2 + 0.0, d5, f36, f37, f38, f, f34, n11, n12);
        if (overlay) continue;
        fv(&o, d7, d2 + 0.0, d5, f36, f37, f38, f, f34, n11, n12);
        fv(&o, d6, d2 + 0.0, d4, f36, f37, f38, f31, f34, n11, n12);
        fv(&o, d6, d2 + (double)f29, d4, f36, f37, f38, f31, f33, n11, n12);
        fv(&o, d7, d2 + (double)f30, d5, f36, f37, f38, f, f32, n11, n12);
    }
    return any;
}

/* ======================================================================== BlockRendererDispatcher.renderBlock */

int blockrender_block(World *w, BState stored, int x, int y, int z, RMesh *out, float ox, float oy, float oz, int smooth) {
    const Block *b = bs_block(stored);
    RenderType rt = b->cls->render_type(b, stored);
    if (rt == RENDER_INVISIBLE || rt == RENDER_ENTITYBLOCK_ANIMATED) return 0;
    BState s = b->cls->actual_state(b, stored, w, x, y, z);
    if (rt == RENDER_LIQUID) return render_fluid(w, s, x, y, z, out, (double)ox, (double)oy, (double)oz);
    const BakedModel *parts[MAX_PARTS];
    int np = models_get_for_state(s, x, y, z, parts, MAX_PARTS);
    if (np <= 0) return 0;
    BlockCtx c;
    memset(&c, 0, sizeof c);
    c.w = w; c.s = s; c.stored = stored; c.b = bs_block(s);
    c.x = x; c.y = y; c.z = z; c.out = out;
    Vec3d off = c.b->cls->get_offset(c.b, s, w, x, y, z);
    c.bx = (float)((double)x + off.x - (double)ox);
    c.by = (float)((double)y + off.y - (double)oy);
    c.bz = (float)((double)z + off.z - (double)oz);
    c.full_cube = c.b->cls->is_full_cube(c.b, s);
    return render_model(&c, parts, np, smooth);
}

/* For a block whose six neighbours are all opaque cubes (the caller has checked that): 1 when blockrender_block would
 * emit nothing for it because it is a plain model buried in them - render type MODEL, Block.getActualState and
 * Block.shouldSideBeRendered not overridden, a full bounding box, and every quad of every variant the state can pick
 * culled against a face. Then every face's shouldSideBeRendered is false and nothing else is drawn, whichever
 * variant the position picks, so the mesher can skip the block without the model lookup and the six face tests -
 * and that is most of the blocks of an underground section. Everything asked here is a pure read, and every "no"
 * falls through to the full path. */
int blockrender_block_hidden(World *w, BState stored, int x, int y, int z, BState *memo, int *memo_ok) {
    const Block *b = bs_block(stored);
    const BlockClass *cls = b->cls;
    if (cls->actual_state != block_default_actual_state || cls->should_side_render != block_default_should_side_render ||
        g_models_mod_state)
        return 0;
    /* what depends on the state alone, kept for the next block of the same state (the caller's memo, one build) */
    if (*memo != stored) {
        int ok = cls->render_type(b, stored) == RENDER_MODEL;
        const ModelVariantSet *sets[MAX_PARTS];
        int n = ok ? models_get_state_sets(stored, sets, MAX_PARTS) : 0;
        for (int p = 0; p < n && ok; p++)
            for (int v = 0; v < sets[p]->count && ok; v++) {
                const BakedModel *m = sets[p]->models[v];
                for (int i = 0; i < m->quad_count; i++)
                    if (m->quads[i].cull_face == -1) { ok = 0; break; }   /* drawn whatever the neighbours are */
            }
        *memo = stored;
        *memo_ok = ok;
    }
    if (!*memo_ok) return 0;
    AABB bb = cls->bounding_box(b, stored, w, x, y, z);
    return !(bb.minX > 0.0 || bb.minY > 0.0 || bb.minZ > 0.0 || bb.maxX < 1.0 || bb.maxY < 1.0 || bb.maxZ < 1.0);
}

/* ======================================================================== immediate helpers */

static VertexBuf g_imm;

static const Sprite *sprite_by_index(int idx) {
    const Sprite *sp = models_sprite(idx);
    return sp ? sp : models_missing_sprite();
}

/* BakedQuadRetextured: u' = new.getInterpolatedU(old.getUnInterpolatedU(u)) */
static void retexture(const BakedQuad *q, int i, const Sprite *ns, float *u, float *v) {
    const Sprite *os = sprite_by_index(q->sprite);
    float du = os->u1 - os->u0, dv = os->v1 - os->v0;
    float lu = du != 0.0f ? (q->uv[i][0] - os->u0) / du * 16.0f : 0.0f;
    float lv = dv != 0.0f ? (q->uv[i][1] - os->v0) / dv * 16.0f : 0.0f;
    *u = spr_u(ns, lu);
    *v = spr_v(ns, lv);
}

void blockrender_model_immediate(BState s, World *w, int x, int y, int z, int light, const Sprite *override_sprite, float alpha) {
    const Block *b = bs_block(s);
    if (b->cls->render_type(b, s) != RENDER_MODEL) return;
    BState actual = w ? b->cls->actual_state(b, s, w, x, y, z) : s;
    const BakedModel *parts[MAX_PARTS];
    int np = models_get_for_state(actual, x, y, z, parts, MAX_PARTS);
    if (np <= 0) return;
    uint8_t lm[3] = {255, 255, 255};
    const uint8_t *table = chunks_lightmap_table();
    if (light != -1 && table) lightmap_sample(table, (float)(light >> 16 & 0xFFFF), (float)(light & 0xFFFF), lm);
    Vec3d off = v3d(0, 0, 0);
    if (w) off = b->cls->get_offset(b, actual, w, x, y, z);
    uint8_t a = (uint8_t)clampi((int)(alpha * 255.0f), 0, 255);
    vb_clear(&g_imm);
    for (int p = 0; p < np; p++)
        for (int i = 0; i < parts[p]->quad_count; i++) {
            const BakedQuad *q = &parts[p]->quads[i];
            if (override_sprite && w && q->cull_face >= 0 && !b->cls->should_side_render(b, s, w, x, y, z, (Facing)q->cull_face))
                continue;
            int base = q->shade ? face_shade_byte(q->face) : 255;
            float tr = 1.0f, tg = 1.0f, tb = 1.0f;
            if (q->tint_index >= 0 && !override_sprite) {
                int n = block_color_multiplier(actual, w, x, y, z, q->tint_index);
                if (g_anaglyph_enable) n = tex_anaglyph_color((uint32_t)n);
                tr = (float)(n >> 16 & 0xFF) / 255.0f; tg = (float)(n >> 8 & 0xFF) / 255.0f; tb = (float)(n & 0xFF) / 255.0f;
            }
            int r = (int)((float)base * tr) * lm[0] / 255;
            int g = (int)((float)base * tg) * lm[1] / 255;
            int bl = (int)((float)base * tb) * lm[2] / 255;
            uint32_t argb = (uint32_t)a << 24 | (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)bl;
            for (int v = 0; v < 4; v++) {
                float u = q->uv[v][0], tv = q->uv[v][1];
                if (override_sprite) retexture(q, v, override_sprite, &u, &tv);
                uint32_t c = argb;
                if (q->has_color && !override_sprite) {   /* the quad's vertex colour (ModelFluid's), its alpha too */
                    uint32_t vc = q->color[v];
                    c = (uint32_t)((int)a * (int)(vc >> 24) / 255) << 24 | (uint32_t)(r * (int)(vc >> 16 & 0xFF) / 255) << 16 |
                        (uint32_t)(g * (int)(vc >> 8 & 0xFF) / 255) << 8 | (uint32_t)(bl * (int)(vc & 0xFF) / 255);
                }
                vb_push(&g_imm, q->pos[v][0] + (float)off.x, q->pos[v][1] + (float)off.y, q->pos[v][2] + (float)off.z, u, tv, c);
            }
        }
    vb_draw(&g_imm, GL_QUADS);
}

/* RenderItem.renderModel / renderQuads: colour = ItemColors tint (or white) * brightness, overwriting the baked
 * shade (putColor4). Normals are emitted per quad so the caller's GL lighting (RenderHelper item lighting) applies. */
void blockrender_item_model(const BakedModel *m, int item_id, int damage, float brightness) {
    float rgb[3] = {brightness, brightness, brightness};
    blockrender_item_model_rgb(m, item_id, damage, rgb);
}

/* the same with the lightmap colour per channel (only the OpenGL 1.1 path folds it in; with the lightmap unit the
 * caller passes white): items lit by a torch are warm and by the moon blue, like the blocks around them */
void blockrender_item_model_rgb(const BakedModel *m, int item_id, int damage, const float light[3]) {
    if (!m || m->quad_count <= 0) return;
    float lr = clampf(light[0], 0.0f, 1.0f), lg = clampf(light[1], 0.0f, 1.0f), lb = clampf(light[2], 0.0f, 1.0f);
    int last_tint = -2, color = 0xFFFFFF;
    rb_begin(GL_QUADS);
    for (int i = 0; i < m->quad_count; i++) {
        const BakedQuad *q = &m->quads[i];
        int c = 0xFFFFFF;
        if (q->tint_index >= 0) {
            if (q->tint_index != last_tint) {
                color = render_item_tint_lookup(item_id, damage, q->tint_index);
                if (g_anaglyph_enable) color = tex_anaglyph_color((uint32_t)color);   /* RenderItem.renderQuads */
                last_tint = q->tint_index;
            }
            c = color;
        }
        GLubyte cr = (GLubyte)(int)((float)(c >> 16 & 0xFF) * lr), cg = (GLubyte)(int)((float)(c >> 8 & 0xFF) * lg);
        GLubyte cb = (GLubyte)(int)((float)(c & 0xFF) * lb);
        rb_color4ub(cr, cg, cb, 255);
        rb_normal3f((float)FACE_DX[q->face], (float)FACE_DY[q->face], (float)FACE_DZ[q->face]);
        for (int v = 0; v < 4; v++) {
            if (q->has_color) {   /* LightUtil.renderQuadColor: the quad's vertex colour times the tint, its alpha kept */
                uint32_t vc = q->color[v];
                rb_color4ub((GLubyte)(cr * (int)(vc >> 16 & 0xFF) / 255), (GLubyte)(cg * (int)(vc >> 8 & 0xFF) / 255),
                            (GLubyte)(cb * (int)(vc & 0xFF) / 255), (GLubyte)(vc >> 24));
            }
            rb_texcoord2f(q->uv[v][0], q->uv[v][1]);
            rb_vertex3f(q->pos[v][0], q->pos[v][1], q->pos[v][2]);
        }
    }
    rb_end();
}
