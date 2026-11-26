/* model.c - port of 1.12.2 ModelBakery / ModelBlock / FaceBakery / ModelBlockDefinition (variants + multipart),
 * ItemModelGenerator, TextureMap / Stitcher / TextureAtlasSprite (animations) and TextureUtil mipmaps.
 */
#ifdef _WIN32
#include <windows.h>
#endif
#include <GL/gl.h>

#include "model.h"
#include "render.h"   /* render_item_tint_context */
#include "gui.h"      /* splash_push / splash_step / splash_pop */
#include "mods.h"
#include "assets.h"
#include "util.h"
#include "ultrafps.h"   /* UltraFPS: atlas resolution, atlas limit, animated textures */
#include "textures.h"   /* tex_upload_pixels: TextureUtil.copyToBufferPos (3D anaglyph) */
#include "render_gl.h"   /* glx_register: the "animpbo" switch */
#include "render_shader.h"   /* gl_caps: the pixel buffer object for the animated sprites */
#include "memprofile.h"   /* memp_get: the CPU copy of the atlas for the animated sprites */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

static int models_gl_max_texture_size(void);   /* defined with the other GL entry points at the end of this file */

TextureAtlas g_block_atlas;

#define PI_F 3.1415927f
#define EPS_EQ(a, b) (fabsf((b) - (a)) < 1.0e-5f)

/* ======================================================================== small helpers */

/* ResourceLocation normalisation: strip "minecraft:" and lowercase. Another namespace becomes the path form the
 * mod layer resolves (mods.c, split_mod_path): "coppercraft:items/ingot" is "items/coppercraft/ingot", which it
 * reads as the mod's assets/coppercraft/textures/items/ingot.png, and "coppercraft:ore" is "coppercraft/ore". */
static void norm_loc(const char *in, char *out, size_t n) {
    char tmp[512];
    const char *colon;
    if (!strncmp(in, "minecraft:", 10)) in += 10;
    else if ((colon = strchr(in, ':')) != NULL && colon > in) {
        const char *path = colon + 1, *slash = strchr(path, '/');
        if (slash) snprintf(tmp, sizeof tmp, "%.*s/%.*s/%s", (int)(slash - path), path, (int)(colon - in), in, slash + 1);
        else snprintf(tmp, sizeof tmp, "%.*s/%s", (int)(colon - in), in, path);
        in = tmp;
    }
    size_t i = 0;
    for (; in[i] && i + 1 < n; i++) out[i] = (char)tolower((unsigned char)in[i]);
    out[i] = 0;
}

static char *xstrdup_norm(const char *s) {
    char tmp[256];
    norm_loc(s, tmp, sizeof tmp);
    return xstrdup(tmp);
}

/* JsonElement.getAsString for primitives */
static const char *jv_as_string(const JVal *v, char *buf, size_t n) {
    if (!v) return NULL;
    switch (v->type) {
    case J_STR: return v->str;
    case J_BOOL: return v->boolean ? "true" : "false";
    case J_NUM:
        if (v->num == (double)(long long)v->num) snprintf(buf, n, "%lld", (long long)v->num);
        else snprintf(buf, n, "%g", v->num);
        return buf;
    default: return NULL;
    }
}

static int facing_from_json_name(const char *s) {
    if (!s) return -1;
    for (int i = 0; i < 6; i++) if (!strcmp(s, FACE_NAME[i])) return i;
    return -1;
}

static int axis_of(int f) { return f <= FACE_UP ? 1 : f <= FACE_SOUTH ? 2 : 0; } /* 0=X 1=Y 2=Z */

/* ======================================================================== ModelBlock */

typedef struct MFace {
    uint8_t present, has_uv;
    int8_t cull;
    int tint;
    char *texture;
    float uv[4];
    int rot;
} MFace;

typedef struct MElem {
    float from[3], to[3];
    uint8_t has_rot, rescale, shade;
    int axis;          /* 0=x 1=y 2=z */
    float angle;
    float origin[3];
    MFace face[6];
} MElem;

typedef struct MXform { float v[9]; uint8_t custom; } MXform;

/* ItemCameraTransforms.TransformType order (minus NONE) */
enum { XF_TP_LEFT, XF_TP_RIGHT, XF_FP_LEFT, XF_FP_RIGHT, XF_HEAD, XF_GUI, XF_GROUND, XF_FIXED, XF_COUNT };

typedef struct MBlock {
    char *name;
    char *parent_loc;
    struct MBlock *parent;
    MElem *elems;
    int elem_count;
    char **tex_k, **tex_v;
    int tex_count;
    uint8_t ao, gui3d;
    uint8_t marker;    /* 1 = builtin/generated marker, 2 = builtin/entity marker */
    MXform xf[XF_COUNT];
    /* ItemOverride list ("overrides"), not inherited from parents */
    struct MOverride { int npred; char name[4][24]; float value[4]; char *model; } *overrides;
    int override_count;
} MBlock;

static StrMap g_models;             /* name -> MBlock* (or &g_model_failed) */
static MBlock g_model_failed;

static const char *MISSING_MODEL_MESH =
    "{ \"textures\": { \"particle\": \"missingno\", \"missingno\": \"missingno\" },"
    "  \"elements\": [ { \"from\": [0,0,0], \"to\": [16,16,16], \"faces\": {"
    "   \"down\":  { \"uv\": [0,0,16,16], \"cullface\": \"down\",  \"texture\": \"#missingno\" },"
    "   \"up\":    { \"uv\": [0,0,16,16], \"cullface\": \"up\",    \"texture\": \"#missingno\" },"
    "   \"north\": { \"uv\": [0,0,16,16], \"cullface\": \"north\", \"texture\": \"#missingno\" },"
    "   \"south\": { \"uv\": [0,0,16,16], \"cullface\": \"south\", \"texture\": \"#missingno\" },"
    "   \"west\":  { \"uv\": [0,0,16,16], \"cullface\": \"west\",  \"texture\": \"#missingno\" },"
    "   \"east\":  { \"uv\": [0,0,16,16], \"cullface\": \"east\",  \"texture\": \"#missingno\" } } } ] }";

static const char *EMPTY_MODEL_RAW =
    "{ \"elements\": [ { \"from\": [0,0,0], \"to\": [16,16,16], \"faces\": {"
    "   \"down\": { \"uv\": [0,0,16,16], \"texture\": \"\" } } } ] }";

static void xform_default(MXform *x) {
    memset(x, 0, sizeof *x);
    x->v[6] = x->v[7] = x->v[8] = 1.0f;
}

static int parse_vec3(const JVal *arr, float *out) {
    if (!arr || arr->type != J_ARR || arr->count != 3) return 0;
    for (int i = 0; i < 3; i++) {
        if (arr->items[i]->type != J_NUM) return 0;
        out[i] = (float)arr->items[i]->num;
    }
    return 1;
}

static int parse_xform(const JVal *o, MXform *x) {
    xform_default(x);
    if (!o || o->type != J_OBJ) return 0;
    JVal *r = json_get(o, "rotation"), *t = json_get(o, "translation"), *s = json_get(o, "scale");
    if (r && !parse_vec3(r, x->v)) return 0;
    if (t) {
        if (!parse_vec3(t, x->v + 3)) return 0;
        for (int i = 3; i < 6; i++) x->v[i] = clampf(x->v[i] * 0.0625f, -5.0f, 5.0f);
    }
    if (s) {
        if (!parse_vec3(s, x->v + 6)) return 0;
        for (int i = 6; i < 9; i++) x->v[i] = clampf(x->v[i], -4.0f, 4.0f);
    }
    x->custom = 1;
    return 1;
}

static void mblock_free(MBlock *m) {
    if (!m || m == &g_model_failed) return;
    for (int i = 0; i < m->elem_count; i++)
        for (int f = 0; f < 6; f++) free(m->elems[i].face[f].texture);
    free(m->elems);
    for (int i = 0; i < m->tex_count; i++) { free(m->tex_k[i]); free(m->tex_v[i]); }
    free(m->tex_k); free(m->tex_v);
    free(m->name); free(m->parent_loc);
    for (int i = 0; i < m->override_count; i++) free(m->overrides[i].model);
    free(m->overrides);
    free(m);
}

/* BlockPart.getFaceUvs */
static void default_face_uv(const MElem *e, int f, float *uv) {
    const float *a = e->from, *b = e->to;
    switch (f) {
    case FACE_DOWN:  uv[0] = a[0]; uv[1] = 16.0f - b[2]; uv[2] = b[0]; uv[3] = 16.0f - a[2]; break;
    case FACE_UP:    uv[0] = a[0]; uv[1] = a[2]; uv[2] = b[0]; uv[3] = b[2]; break;
    case FACE_SOUTH: uv[0] = a[0]; uv[1] = 16.0f - b[1]; uv[2] = b[0]; uv[3] = 16.0f - a[1]; break;
    case FACE_WEST:  uv[0] = a[2]; uv[1] = 16.0f - b[1]; uv[2] = b[2]; uv[3] = 16.0f - a[1]; break;
    case FACE_EAST:  uv[0] = 16.0f - b[2]; uv[1] = 16.0f - b[1]; uv[2] = 16.0f - a[2]; uv[3] = 16.0f - a[1]; break;
    default:         uv[0] = 16.0f - b[0]; uv[1] = 16.0f - b[1]; uv[2] = 16.0f - a[0]; uv[3] = 16.0f - a[1]; break;
    }
}

static int in_bounds(const float *v) {
    for (int i = 0; i < 3; i++) if (v[i] < -16.0f || v[i] > 32.0f) return 0;
    return 1;
}

static int parse_element(const JVal *o, MElem *e) {
    memset(e, 0, sizeof *e);
    if (!o || o->type != J_OBJ) return 0;
    if (!parse_vec3(json_get(o, "from"), e->from) || !in_bounds(e->from)) return 0;
    if (!parse_vec3(json_get(o, "to"), e->to) || !in_bounds(e->to)) return 0;
    JVal *rot = json_get(o, "rotation");
    if (rot) {
        if (rot->type != J_OBJ || !parse_vec3(json_get(rot, "origin"), e->origin)) return 0;
        for (int i = 0; i < 3; i++) e->origin[i] *= 0.0625f;
        const char *ax = json_str(rot, "axis", NULL);
        if (!ax) return 0;
        if (!strcmp(ax, "x") || !strcmp(ax, "X")) e->axis = 0;
        else if (!strcmp(ax, "y") || !strcmp(ax, "Y")) e->axis = 1;
        else if (!strcmp(ax, "z") || !strcmp(ax, "Z")) e->axis = 2;
        else return 0;
        JVal *ang = json_get(rot, "angle");
        if (!ang || ang->type != J_NUM) return 0;
        e->angle = (float)ang->num;
        if (e->angle != 0.0f && fabsf(e->angle) != 22.5f && fabsf(e->angle) != 45.0f) return 0;
        e->rescale = (uint8_t)json_bool(rot, "rescale", 0);
        e->has_rot = 1;
    }
    JVal *faces = json_get(o, "faces");
    if (!faces || faces->type != J_OBJ) return 0;
    int nfaces = 0;
    for (int i = 0; i < faces->count; i++) {
        int f = facing_from_json_name(faces->keys[i]);
        if (f < 0) return 0;
        JVal *fo = faces->items[i];
        if (fo->type != J_OBJ) return 0;
        MFace *mf = &e->face[f];
        free(mf->texture);
        memset(mf, 0, sizeof *mf);
        const char *tex = json_str(fo, "texture", NULL);
        if (!tex) return 0;
        mf->texture = xstrdup(tex);
        mf->cull = (int8_t)facing_from_json_name(json_str(fo, "cullface", ""));
        mf->tint = (int)json_num(fo, "tintindex", -1);
        mf->rot = (int)json_num(fo, "rotation", 0);
        if (mf->rot < 0 || mf->rot % 90 != 0 || mf->rot / 90 > 3) return 0;
        JVal *uv = json_get(fo, "uv");
        if (uv) {
            if (uv->type != J_ARR || uv->count != 4) return 0;
            for (int k = 0; k < 4; k++) {
                if (uv->items[k]->type != J_NUM) return 0;
                mf->uv[k] = (float)uv->items[k]->num;
            }
            mf->has_uv = 1;
        }
        mf->present = 1;
    }
    for (int f = 0; f < 6; f++) if (e->face[f].present) nfaces++;
    if (!nfaces) return 0;
    JVal *sh = json_get(o, "shade");
    if (sh && sh->type != J_BOOL) return 0;
    e->shade = (uint8_t)(sh ? sh->boolean : 1);
    /* BlockPart.setDefaultUvs */
    for (int f = 0; f < 6; f++)
        if (e->face[f].present && !e->face[f].has_uv) { default_face_uv(e, f, e->face[f].uv); e->face[f].has_uv = 1; }
    return 1;
}

static MBlock *parse_model(const char *text, const char *name) {
    JVal *j = json_parse(text);
    if (!j || j->type != J_OBJ) { json_free(j); return NULL; }
    MBlock *m = xcalloc(1, sizeof *m);
    m->name = xstrdup(name);
    m->gui3d = 1;
    for (int i = 0; i < XF_COUNT; i++) xform_default(&m->xf[i]);
    int ok = 1;
    JVal *els = json_get(j, "elements");
    if (els && els->type == J_ARR) {
        m->elems = xcalloc((size_t)els->count, sizeof(MElem));
        for (int i = 0; i < els->count && ok; i++) {
            if (!parse_element(els->items[i], &m->elems[i])) ok = 0;
            m->elem_count = i + 1;
        }
    } else if (els) ok = 0;
    const char *parent = json_str(j, "parent", "");
    if (*parent) m->parent_loc = xstrdup_norm(parent);
    JVal *tex = json_get(j, "textures");
    if (tex && tex->type == J_OBJ) {
        m->tex_k = xcalloc((size_t)tex->count + 1, sizeof(char *));
        m->tex_v = xcalloc((size_t)tex->count + 1, sizeof(char *));
        for (int i = 0; i < tex->count; i++) {
            char nb[64];
            const char *s = jv_as_string(tex->items[i], nb, sizeof nb);
            if (!s) { ok = 0; break; }
            /* HashMap.put: later duplicate keys replace earlier ones */
            int k;
            for (k = 0; k < m->tex_count; k++) if (!strcmp(m->tex_k[k], tex->keys[i])) break;
            if (k == m->tex_count) { m->tex_k[k] = xstrdup(tex->keys[i]); m->tex_count++; }
            else free(m->tex_v[k]);
            m->tex_v[k] = xstrdup(s);
        }
    }
    m->ao = (uint8_t)json_bool(j, "ambientocclusion", 1);
    JVal *ovr = json_get(j, "overrides");
    if (ovr && ovr->type == J_ARR && ovr->count > 0) {
        m->overrides = xcalloc((size_t)ovr->count, sizeof *m->overrides);
        for (int i = 0; i < ovr->count; i++) {
            JVal *o = ovr->items[i], *pred = json_get(o, "predicate");
            const char *model = json_str(o, "model", NULL);
            if (!model || !pred || pred->type != J_OBJ) continue;
            struct MOverride *d = &m->overrides[m->override_count++];
            d->model = xstrdup_norm(model);
            for (int k = 0; k < pred->count && d->npred < 4; k++) {
                if (pred->items[k]->type != J_NUM) continue;
                snprintf(d->name[d->npred], sizeof d->name[0], "%s", pred->keys[k]);
                d->value[d->npred++] = (float)pred->items[k]->num;
            }
        }
    }
    JVal *disp = json_get(j, "display");
    if (disp && disp->type == J_OBJ) {
        static const struct { const char *key; int idx; } keys[] = {
            {"thirdperson_righthand", XF_TP_RIGHT}, {"thirdperson_lefthand", XF_TP_LEFT},
            {"firstperson_righthand", XF_FP_RIGHT}, {"firstperson_lefthand", XF_FP_LEFT},
            {"head", XF_HEAD}, {"gui", XF_GUI}, {"ground", XF_GROUND}, {"fixed", XF_FIXED}};
        for (size_t i = 0; i < sizeof keys / sizeof keys[0] && ok; i++) {
            JVal *x = json_get(disp, keys[i].key);
            if (x && !parse_xform(x, &m->xf[keys[i].idx])) ok = 0;
        }
        if (!m->xf[XF_TP_LEFT].custom) m->xf[XF_TP_LEFT] = m->xf[XF_TP_RIGHT];
        if (!m->xf[XF_FP_LEFT].custom) m->xf[XF_FP_LEFT] = m->xf[XF_FP_RIGHT];
    } else if (disp) ok = 0;
    json_free(j);
    if (!ok) { mblock_free(m); return NULL; }
    return m;
}

static MBlock *model_get(const char *name_in);

/* ModelBakery.loadModel + parent linking (loadModels / getParentFromMap). */
static MBlock *model_get(const char *name_in) {
    char name[256];
    norm_loc(name_in, name, sizeof name);
    MBlock *m = strmap_get(&g_models, name);
    if (m) return m == &g_model_failed ? NULL : m;
    if (!strcmp(name, "builtin/generated") || !strcmp(name, "builtin/entity")) {
        m = parse_model(EMPTY_MODEL_RAW, name);
        if (m) m->marker = (uint8_t)(name[8] == 'g' ? 1 : 2);
    } else if (!strncmp(name, "builtin/", 8)) {
        m = !strcmp(name + 8, "missing") ? parse_model(MISSING_MODEL_MESH, name) : NULL;
    } else {
        char path[300];
        snprintf(path, sizeof path, "models/%s.json", name);
        size_t len;
        uint8_t *txt = assets_load("minecraft", path, &len);
        if (txt) {
            m = parse_model((const char *)txt, name);
            if (!m) log_warn("models: unable to parse model %s", name);
            free(txt);
        }
    }
    if (!m) { strmap_put(&g_models, name, &g_model_failed); return NULL; }
    strmap_put(&g_models, name, m);
    if (m->parent_loc) {
        m->parent = model_get(m->parent_loc);
        /* ModelBlock.checkModelHierarchy: break parent loops */
        MBlock *p = m->parent;
        for (int d = 0; p && d < 256; d++, p = p->parent)
            if (p == m) { log_warn("models: parent loop at %s", name); m->parent = NULL; break; }
    }
    return m;
}

static int model_resolved(const MBlock *m) {
    for (int d = 0; m && d < 256; d++) {
        if (!m->parent_loc) return 1;
        m = m->parent;
    }
    return 0;
}

static const MBlock *model_elements_owner(const MBlock *m) {
    for (int d = 0; d < 256 && m->elem_count == 0 && m->parent; d++) m = m->parent;
    return m;
}

static int model_ao(const MBlock *m) {
    for (int d = 0; d < 256 && m->parent; d++) m = m->parent;
    return m->ao;
}

static const MBlock *model_root(const MBlock *m) {
    for (int d = 0; d < 256 && m->parent; d++) m = m->parent;
    return m;
}

static const MXform *model_xform(const MBlock *m, int t) {
    for (int d = 0; d < 256 && m->parent && !m->xf[t].custom; d++) m = m->parent;
    return &m->xf[t];
}

/* ModelBlock.resolveTextureName with its Bookkeep upward-reference guard. */
typedef struct { const MBlock *model, *ext; } Bookkeep;

static const char *tex_lookup(const MBlock *m, const char *key) {
    for (int i = 0; i < m->tex_count; i++) if (!strcmp(m->tex_k[i], key)) return m->tex_v[i];
    return NULL;
}

static const char *resolve_tex_rec(const MBlock *m, const char *s, Bookkeep *bk, int depth) {
    if (s[0] != '#') return s;
    if (depth > 64) return "missingno";
    if (m == bk->ext) return "missingno";
    const char *s2 = tex_lookup(m, s + 1);
    if (!s2 && m->parent) s2 = resolve_tex_rec(m->parent, s, bk, depth + 1);
    bk->ext = m;
    if (s2 && s2[0] == '#') s2 = resolve_tex_rec(bk->model, s2, bk, depth + 1);
    if (!s2 || s2[0] == '#') return "missingno";
    return s2;
}

static const char *resolve_tex(const MBlock *m, const char *name) {
    char tmp[128];
    if (name[0] != '#') { snprintf(tmp, sizeof tmp, "#%s", name); name = tmp; }
    Bookkeep bk = {m, NULL};
    return resolve_tex_rec(m, name, &bk, 0);
}

/* ======================================================================== ModelRotation */

typedef struct { float m[3][3]; int qx, qy; } MRot;   /* m[col][row] like LWJGL Matrix4f */
static MRot g_rot[16];

static void mat_rotate_identity(float M[3][3], float angle, float ax, float ay, float az) {
    float c = (float)cos((double)angle);
    float s = (float)sin((double)angle);
    float omc = 1.0f - c;
    float xy = ax * ay, yz = ay * az, xz = ax * az, xs = ax * s, ys = ay * s, zs = az * s;
    M[0][0] = ax * ax * omc + c; M[0][1] = xy * omc + zs;     M[0][2] = xz * omc - ys;
    M[1][0] = xy * omc - zs;     M[1][1] = ay * ay * omc + c; M[1][2] = yz * omc + xs;
    M[2][0] = xz * omc + ys;     M[2][1] = yz * omc - xs;     M[2][2] = az * az * omc + c;
}

static void mat_mul(const float L[3][3], const float R[3][3], float D[3][3]) {
    float T[3][3];
    for (int c = 0; c < 3; c++)
        for (int r = 0; r < 3; r++)
            T[c][r] = L[0][r] * R[c][0] + L[1][r] * R[c][1] + L[2][r] * R[c][2] + 0.0f;
    memcpy(D, T, sizeof T);
}

static Facing face_rot_x(Facing f) {
    switch (f) {
    case FACE_UP: return FACE_NORTH;
    case FACE_NORTH: return FACE_DOWN;
    case FACE_DOWN: return FACE_SOUTH;
    case FACE_SOUTH: return FACE_UP;
    default: return f;
    }
}
static Facing face_rot_y(Facing f) {
    switch (f) {
    case FACE_NORTH: return FACE_EAST;
    case FACE_EAST: return FACE_SOUTH;
    case FACE_SOUTH: return FACE_WEST;
    case FACE_WEST: return FACE_NORTH;
    default: return f;
    }
}

static void rot_init(void) {
    for (int x = 0; x < 4; x++)
        for (int y = 0; y < 4; y++) {
            MRot *r = &g_rot[x * 4 + y];
            float mx[3][3], my[3][3];
            mat_rotate_identity(mx, (float)(-(x * 90)) * (PI_F / 180.0f), 1.0f, 0.0f, 0.0f);
            mat_rotate_identity(my, (float)(-(y * 90)) * (PI_F / 180.0f), 0.0f, 1.0f, 0.0f);
            mat_mul((const float (*)[3])my, (const float (*)[3])mx, r->m);
            r->qx = x;
            r->qy = y;
        }
}

static Facing rot_face(int rot, Facing f) {
    const MRot *r = &g_rot[rot];
    for (int i = 0; i < r->qx; i++) f = face_rot_x(f);
    if (axis_of(f) != 1)
        for (int i = 0; i < r->qy; i++) f = face_rot_y(f);
    return f;
}

static int rot_vertex(int rot, Facing face, int n) {
    const MRot *r = &g_rot[rot];
    int n2 = n;
    if (axis_of(face) == 0) n2 = (n2 + r->qx) % 4;
    Facing f2 = face;
    for (int i = 0; i < r->qx; i++) f2 = face_rot_x(f2);
    if (axis_of(f2) == 1) n2 = (n2 + r->qy) % 4;
    return n2;
}

/* FaceBakery.UV_ROTATIONS: [rotation ordinal][facing] -> 0=R0 1=R270 2=INVERSE 3=R90 */
static int8_t g_uvrot[16][6];

static void uvrot_init(void) {
    static const struct { int rot, face, kind; } T[] = {
        {0,FACE_DOWN,0},{0,FACE_EAST,0},{0,FACE_NORTH,0},{0,FACE_SOUTH,0},{0,FACE_UP,0},{0,FACE_WEST,0},
        {1,FACE_EAST,0},{1,FACE_NORTH,0},{1,FACE_SOUTH,0},{1,FACE_WEST,0},
        {2,FACE_EAST,0},{2,FACE_NORTH,0},{2,FACE_SOUTH,0},{2,FACE_WEST,0},
        {3,FACE_EAST,0},{3,FACE_NORTH,0},{3,FACE_SOUTH,0},{3,FACE_WEST,0},
        {4,FACE_DOWN,0},{4,FACE_SOUTH,0},{5,FACE_DOWN,0},{6,FACE_DOWN,0},{6,FACE_NORTH,0},{7,FACE_DOWN,0},
        {8,FACE_DOWN,0},{8,FACE_UP,0},{12,FACE_SOUTH,0},{12,FACE_UP,0},{13,FACE_UP,0},{14,FACE_NORTH,0},
        {14,FACE_UP,0},{15,FACE_UP,0},
        {3,FACE_UP,1},{1,FACE_DOWN,1},{4,FACE_WEST,1},{5,FACE_WEST,1},{6,FACE_WEST,1},{7,FACE_NORTH,1},
        {7,FACE_SOUTH,1},{7,FACE_WEST,1},{9,FACE_UP,1},{11,FACE_DOWN,1},{12,FACE_EAST,1},{13,FACE_EAST,1},
        {13,FACE_NORTH,1},{13,FACE_SOUTH,1},{14,FACE_EAST,1},{15,FACE_EAST,1},
        {2,FACE_DOWN,2},{2,FACE_UP,2},{4,FACE_NORTH,2},{4,FACE_UP,2},{5,FACE_UP,2},{6,FACE_SOUTH,2},
        {6,FACE_UP,2},{7,FACE_UP,2},{8,FACE_EAST,2},{8,FACE_NORTH,2},{8,FACE_SOUTH,2},{8,FACE_WEST,2},
        {9,FACE_EAST,2},{9,FACE_NORTH,2},{9,FACE_SOUTH,2},{9,FACE_WEST,2},{10,FACE_DOWN,2},{10,FACE_EAST,2},
        {10,FACE_NORTH,2},{10,FACE_SOUTH,2},{10,FACE_UP,2},{10,FACE_WEST,2},{11,FACE_EAST,2},{11,FACE_NORTH,2},
        {11,FACE_SOUTH,2},{11,FACE_WEST,2},{12,FACE_DOWN,2},{12,FACE_NORTH,2},{13,FACE_DOWN,2},{14,FACE_DOWN,2},
        {14,FACE_SOUTH,2},{15,FACE_DOWN,2},
        {1,FACE_UP,3},{3,FACE_DOWN,3},{4,FACE_EAST,3},{5,FACE_EAST,3},{5,FACE_NORTH,3},{5,FACE_SOUTH,3},
        {6,FACE_EAST,3},{7,FACE_EAST,3},{12,FACE_WEST,3},{9,FACE_DOWN,3},{11,FACE_UP,3},{13,FACE_WEST,3},
        {14,FACE_WEST,3},{15,FACE_NORTH,3},{15,FACE_SOUTH,3},{15,FACE_WEST,3},
    };
    memset(g_uvrot, -1, sizeof g_uvrot);
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) g_uvrot[T[i].rot][T[i].face] = (int8_t)T[i].kind;
}

/* ======================================================================== sprites / atlas */

typedef struct SpriteX {
    uint8_t ok;            /* loaded and uploaded into its own slot */
    uint8_t stitched;      /* occupies a stitcher slot */
    uint8_t animated;
    int png_w, png_h;
    uint8_t *img;          /* full decoded png (freed after atlas build) */
    JVal *anim;            /* parsed "animation" section owner (freed after build) */
    int frame_count;
    uint8_t **frames0;     /* level0 RGBA per (compacted) frame; for non animated a single frame */
    uint8_t ***mips;       /* [frame][level] after upload */
    uint8_t **interp;      /* [level] interpolation buffers */
    int mip_levels;
} SpriteX;

static StrMap g_sprite_index;      /* name -> index+1 */
static SpriteX *g_spx;
static int g_sprite_cap;
static int g_missing_sprite = -1;
static int g_stitch_mips = 4;
static int g_uploaded_levels = -1;
static int g_tex_skip;          /* UltraFPS: mip levels the GPU's atlas starts below the CPU's level 0 */

static int sprite_register(const char *name_in) {
    char name[128];
    norm_loc(name_in, name, sizeof name);
    if (!strcmp(name, "missingno")) return -1;
    intptr_t v = (intptr_t)strmap_get(&g_sprite_index, name);
    if (v) return (int)v - 1;
    if (g_block_atlas.sprite_count == g_sprite_cap) {
        g_sprite_cap = g_sprite_cap ? g_sprite_cap * 2 : 1024;
        g_block_atlas.sprites = xrealloc(g_block_atlas.sprites, sizeof(Sprite) * (size_t)g_sprite_cap);
        g_spx = xrealloc(g_spx, sizeof(SpriteX) * (size_t)g_sprite_cap);
    }
    int idx = g_block_atlas.sprite_count++;
    Sprite *s = &g_block_atlas.sprites[idx];
    memset(s, 0, sizeof *s);
    memset(&g_spx[idx], 0, sizeof g_spx[idx]);
    snprintf(s->name, sizeof s->name, "%s", name);
    strmap_put(&g_sprite_index, name, (void *)(intptr_t)(idx + 1));
    return idx;
}

/* mods.h (mods_models.c): a mod's own sprites and models; NULL without the mod layer */
void (*g_models_mod_before_atlas)(void);
void (*g_models_mod_after_atlas)(void);
void (*g_models_mod_bake)(void);
const struct BakedModel *(*g_models_mod_state)(uint32_t s, int x, int y, int z, int *handled);
const struct BakedModel *(*g_models_mod_item)(int item_id, int damage);
/* [luasys4] the model of one stack (Forge's ItemOverrideList.handleItemState, as RenderItem.getItemModelWithOverrides
 * asks it): a front end's answer for an item whose model depends on the stack's NBT (ModelDynBucket's per fluid);
 * NULL: the item's own model and its JSON overrides */
const struct BakedModel *(*g_models_mod_item_stack)(const struct ItemStack *st);
int (*g_models_mod_sprite_pixels)(const char *name, int *w, int *h, int *frames, int *frametime, const uint8_t **rgba);
/* mods_models.c: 1 for a block whose models a front end gives itself (a Forge block's ModelBakeEvent models), so a
 * blockstate file it does not ship is expected rather than warned about */
int (*g_models_mod_owns_block)(int block_id);
static int g_def_quiet;

int models_find_sprite(const char *name_in) {
    char name[128];
    norm_loc(name_in, name, sizeof name);
    if (!strcmp(name, "missingno")) return g_missing_sprite;
    intptr_t v = (intptr_t)strmap_get(&g_sprite_index, name);
    return v ? (int)v - 1 : -1;
}

static int sprite_lookup(const char *name) {
    int i = models_find_sprite(name);
    return i < 0 ? g_missing_sprite : i;
}

const Sprite *models_sprite(int index) {
    if (index < 0 || index >= g_block_atlas.sprite_count) return NULL;
    return &g_block_atlas.sprites[index];
}

const Sprite *models_missing_sprite(void) { return models_sprite(g_missing_sprite); }

void models_set_mipmap_levels(int levels) { g_stitch_mips = clampi(levels, 0, 4); }

/* TextureAtlasSprite.getInterpolatedU/V */
static float sprite_u(const Sprite *s, float d) { float f = s->u1 - s->u0; return s->u0 + f * d / 16.0f; }
static float sprite_v(const Sprite *s, float d) { float f = s->v1 - s->v0; return s->v0 + f * d / 16.0f; }

/* Loads png + mcmeta (TextureAtlasSprite.loadSprite + loadSpriteFrames). Returns 1 if it should be stitched. */
static int sprite_load(int idx) {
    Sprite *s = &g_block_atlas.sprites[idx];
    SpriteX *x = &g_spx[idx];
    char path[256];
    {
        /* a mod's own pixels for this sprite (mods_models.c): frames stacked vertically, an animation when more
         * than one, as a sheet with an .mcmeta frametime would be */
        int mw, mh, mf, mt;
        const uint8_t *px;
        if (g_models_mod_sprite_pixels && g_models_mod_sprite_pixels(s->name, &mw, &mh, &mf, &mt, &px)) {
            size_t n = (size_t)mw * (size_t)mh * 4 * (size_t)mf;
            x->img = xmalloc(n);
            memcpy(x->img, px, n);
            x->png_w = mw;
            x->png_h = mh * mf;
            s->w = mw;
            s->h = mh;
            x->animated = mf > 1;
            if (x->animated) {
                char js[96];
                snprintf(js, sizeof js, "{\"animation\":{\"frametime\":%d}}", mt);
                x->anim = json_parse(js);
            }
            return 1;
        }
    }
    snprintf(path, sizeof path, "textures/%s.png", s->name);
    size_t len;
    int w, h, found;
    uint8_t *img = assets_load_png_found("minecraft", path, &w, &h, &found);   /* decoded ahead when it could be */
    if (!found) { log_warn("models: using missing texture, unable to load %s", path); return 0; }
    if (!img) { log_warn("models: unable to decode %s", path); return 0; }
    /* [gui] FallbackResourceManager.getResource: the .mcmeta comes from the top-most pack at or above the texture's */
    uint8_t *meta = assets_load_mcmeta("minecraft", path, &len);
    JVal *mj = NULL, *anim = NULL;
    if (meta) {
        mj = json_parse((const char *)meta);
        free(meta);
        if (!mj || mj->type != J_OBJ) {
            log_warn("models: unable to parse metadata from %s", path);
            json_free(mj); free(img);
            return 0;
        }
        anim = json_get(mj, "animation");
        if (anim && anim->type != J_OBJ) { json_free(mj); free(img); return 0; }
    }
    s->w = w;
    s->h = anim ? w : h;
    if (!anim && w != h) {
        log_warn("models: broken aspect ratio and not an animation: %s", path);
        json_free(mj); free(img);
        return 0;
    }
    if (!anim) { json_free(mj); mj = NULL; }
    x->img = img;
    x->png_w = w;
    x->png_h = h;
    x->anim = mj;
    x->animated = anim != NULL;
    return 1;
}

/* TextureAtlasSprite.loadSpriteFrames: returns 0 on failure (sprite then uses the missing texture). */
static int sprite_load_frames(int idx) {
    Sprite *s = &g_block_atlas.sprites[idx];
    SpriteX *x = &g_spx[idx];
    int w = s->w;
    if (!x->animated) {
        x->frame_count = 1;
        x->frames0 = xcalloc(1, sizeof(uint8_t *));
        x->frames0[0] = x->img;
        x->img = NULL;
        return 1;
    }
    JVal *anim = json_get(x->anim, "animation");
    int n2 = x->png_h / w;
    int frametime = (int)json_num(anim, "frametime", 1);
    if (frametime < 1) return 0;
    int interpolate = json_bool(anim, "interpolate", 0);
    JVal *frames = json_get(anim, "frames");
    int *order = NULL, *times = NULL, count = 0;
    if (frames && frames->type == J_ARR) {
        order = xcalloc((size_t)frames->count + 1, sizeof(int));
        times = xcalloc((size_t)frames->count + 1, sizeof(int));
        for (int i = 0; i < frames->count; i++) {
            JVal *f = frames->items[i];
            if (f->type == J_NUM) { order[count] = (int)f->num; times[count++] = -1; }
            else if (f->type == J_OBJ) {
                JVal *ix = json_get(f, "index");
                if (!ix || ix->type != J_NUM || ix->num < 0) { free(order); free(times); return 0; }
                int t = (int)json_num(f, "time", -1);
                if (json_get(f, "time") && t < 1) { free(order); free(times); return 0; }
                order[count] = (int)ix->num;
                times[count++] = t;
            }
        }
    } else if (frames) return 0;
    const uint8_t *img = x->img;
    size_t fsz = (size_t)w * (size_t)w * 4;
    if (count > 0) {
        int maxi = -1;
        for (int i = 0; i < count; i++) {
            if (order[i] >= n2) { log_warn("models: invalid frameindex %d in %s", order[i], s->name); free(order); free(times); return 0; }
            if (order[i] > maxi) maxi = order[i];
        }
        /* framesTextureData.set(index, ...) with null gaps; generateMipmaps later drops the nulls */
        char *used = xcalloc((size_t)maxi + 1, 1);
        for (int i = 0; i < count; i++) used[order[i]] = 1;
        x->frames0 = xcalloc((size_t)maxi + 1, sizeof(uint8_t *));
        for (int i = 0; i <= maxi; i++) {
            if (!used[i]) continue;
            uint8_t *fr = xmalloc(fsz);
            memcpy(fr, img + (size_t)i * fsz, fsz);
            x->frames0[x->frame_count++] = fr;
        }
        free(used);
    } else {
        if (n2 <= 0) { free(order); free(times); return 0; }
        free(order); free(times);
        order = xcalloc((size_t)n2, sizeof(int));
        times = xcalloc((size_t)n2, sizeof(int));
        x->frames0 = xcalloc((size_t)n2, sizeof(uint8_t *));
        for (int i = 0; i < n2; i++) {
            uint8_t *fr = xmalloc(fsz);
            memcpy(fr, img + (size_t)i * fsz, fsz);
            x->frames0[x->frame_count++] = fr;
            order[i] = i;
            times[i] = -1;
        }
        count = n2;
    }
    for (int i = 0; i < count; i++) if (times[i] == -1) times[i] = frametime;
    s->frame_count = x->frame_count;
    s->frames = xmalloc(fsz * (size_t)x->frame_count);
    for (int i = 0; i < x->frame_count; i++) memcpy(s->frames + (size_t)i * fsz, x->frames0[i], fsz);
    s->frame_order = order;
    s->frame_time = times;
    s->anim_len = count;
    s->interpolate = interpolate;
    s->anim_index = 0;
    s->anim_tick = 0;
    free(x->img);
    x->img = NULL;
    return 1;
}

/* ---------------------------------------------------------------- Stitcher */

typedef struct { int x, y, w, h, holder, sub0, nsub; } Slot;
typedef struct { int sprite, w, h, rotated; char sortname[112]; } Holder;

static Slot *g_slots;
static int g_nslots, g_cap_slots;
static Holder *g_holders;
static int g_mip_stitch_level;

static int mip_dim(int n, int l) { return ((n >> l) + ((n & ((1 << l) - 1)) == 0 ? 0 : 1)) << l; }
static int holder_w(const Holder *h) { return mip_dim(h->rotated ? h->h : h->w, g_mip_stitch_level); }
static int holder_h(const Holder *h) { return mip_dim(h->rotated ? h->w : h->h, g_mip_stitch_level); }

static int holder_cmp(const void *pa, const void *pb) {
    const Holder *a = pa, *b = pb;
    if (holder_h(a) == holder_h(b)) {
        if (holder_w(a) == holder_w(b)) return strcmp(a->sortname, b->sortname);
        return holder_w(a) < holder_w(b) ? 1 : -1;
    }
    return holder_h(a) < holder_h(b) ? 1 : -1;
}

static int slot_new(int x, int y, int w, int h) {
    if (g_nslots == g_cap_slots) {
        g_cap_slots = g_cap_slots ? g_cap_slots * 2 : 1024;
        g_slots = xrealloc(g_slots, sizeof(Slot) * (size_t)g_cap_slots);
    }
    Slot s = {x, y, w, h, -1, 0, 0};
    g_slots[g_nslots] = s;
    return g_nslots++;
}

static int slot_add(int si, int hi) {
    const Holder *hd = &g_holders[hi];
    if (g_slots[si].holder >= 0) return 0;
    int n = holder_w(hd), n2 = holder_h(hd);
    int ox = g_slots[si].x, oy = g_slots[si].y, W = g_slots[si].w, H = g_slots[si].h;
    if (n > W || n2 > H) return 0;
    if (n == W && n2 == H) { g_slots[si].holder = hi; return 1; }
    if (g_slots[si].nsub == 0) {
        int first = slot_new(ox, oy, n, n2), cnt = 1;
        int n3 = W - n, n4 = H - n2;
        if (n4 > 0 && n3 > 0) {
            int n6 = n3 > H ? n3 : H;
            int n5 = n4 > W ? n4 : W;
            if (n6 >= n5) { slot_new(ox, oy + n2, n, n4); slot_new(ox + n, oy, n3, H); }
            else { slot_new(ox + n, oy, n3, n2); slot_new(ox, oy + n2, W, n4); }
            cnt = 3;
        } else if (n3 == 0) { slot_new(ox, oy + n2, n, n4); cnt = 2; }
        else if (n4 == 0) { slot_new(ox + n, oy, n3, n2); cnt = 2; }
        g_slots[si].sub0 = first;
        g_slots[si].nsub = cnt;
    }
    int s0 = g_slots[si].sub0, ns = g_slots[si].nsub;
    for (int k = 0; k < ns; k++) if (slot_add(s0 + k, hi)) return 1;
    return 0;
}

static unsigned smallest_pow2(unsigned v) {
    v--; v |= v >> 1; v |= v >> 2; v |= v >> 4; v |= v >> 8; v |= v >> 16; v++;
    return v;
}

typedef struct { int *top; int ntop, cap; int cur_w, cur_h, max_w, max_h; } StitchState;

static int stitch_expand(StitchState *st, int hi) {
    Holder *hd = &g_holders[hi];
    int hw = holder_w(hd), hh = holder_h(hd);
    int n = hw < hh ? hw : hh;
    int n3 = (int)smallest_pow2((unsigned)st->cur_w), n4 = (int)smallest_pow2((unsigned)st->cur_h);
    int n5 = (int)smallest_pow2((unsigned)(st->cur_w + n)), n6 = (int)smallest_pow2((unsigned)(st->cur_h + n));
    int b4 = n5 <= st->max_w, b3 = n6 <= st->max_h;
    if (!b4 && !b3) return 0;
    int b6 = b4 && n3 != n5, b2 = b3 && n4 != n6, bl;
    if (b6 ^ b2) bl = b6;
    else bl = b4 && n3 <= n4;
    int si;
    if (bl) {
        if (holder_w(hd) > holder_h(hd)) hd->rotated = !hd->rotated;
        if (st->cur_h == 0) st->cur_h = holder_h(hd);
        si = slot_new(st->cur_w, 0, holder_w(hd), st->cur_h);
        st->cur_w += holder_w(hd);
    } else {
        si = slot_new(0, st->cur_h, st->cur_w, holder_h(hd));
        st->cur_h += holder_h(hd);
    }
    slot_add(si, hi);
    if (st->ntop == st->cap) { st->cap = st->cap ? st->cap * 2 : 64; st->top = xrealloc(st->top, sizeof(int) * (size_t)st->cap); }
    st->top[st->ntop++] = si;
    return 1;
}

static int stitch_allocate(StitchState *st, int hi) {
    Holder *hd = &g_holders[hi];
    const Sprite *sp = &g_block_atlas.sprites[hd->sprite];
    int non_square = sp->w != sp->h;
    for (int i = 0; i < st->ntop; i++) {
        if (slot_add(st->top[i], hi)) return 1;
        if (!non_square) continue;
        hd->rotated = !hd->rotated;
        if (slot_add(st->top[i], hi)) return 1;
        hd->rotated = !hd->rotated;
    }
    return stitch_expand(st, hi);
}

static void collect_slots(int si, int **list, int *n, int *cap) {
    if (g_slots[si].holder >= 0) {
        if (*n == *cap) { *cap = *cap ? *cap * 2 : 256; *list = xrealloc(*list, sizeof(int) * (size_t)*cap); }
        (*list)[(*n)++] = si;
    } else {
        int s0 = g_slots[si].sub0, ns = g_slots[si].nsub;
        for (int k = 0; k < ns; k++) collect_slots(s0 + k, list, n, cap);
    }
}

static int lowest_one_bit(int v) { return v & -v; }
static int log2i(int v) { int r = 0; while ((1 << (r + 1)) <= v) r++; return r; }

/* SC_TIMELOG=1: how long each step of models_init took */
static void models_time(const char *step) {
    static int enabled = -1;
    static double last;
    if (enabled < 0) enabled = getenv("SC_TIMELOG") != NULL;
    if (!enabled) return;
    double now = (double)util_wall_millis() / 1000.0;
    if (step) log_info("models: %s %.0f ms", step, (now - last) * 1e3);
    last = now;
}

/* TextureMap.loadTextureAtlas (CPU part) */
static int build_atlas(void) {
    TextureAtlas *A = &g_block_atlas;
    /* missing sprite: TextureUtil.MISSING_TEXTURE_DATA */
    g_missing_sprite = A->sprite_count;
    {
        int idx = sprite_register("__missing_placeholder__");
        Sprite *s = &A->sprites[idx];
        snprintf(s->name, sizeof s->name, "missingno");
        s->w = s->h = 16;
        SpriteX *x = &g_spx[idx];
        x->frame_count = 1;
        x->frames0 = xcalloc(1, sizeof(uint8_t *));
        uint8_t *px = x->frames0[0] = xmalloc(16 * 16 * 4);
        for (int i = 0; i < 16; i++)
            for (int k = 0; k < 16; k++) {
                int magenta = (i < 8) == (k < 8);
                uint8_t *p = px + (i * 16 + k) * 4;
                p[0] = magenta ? 0xF8 : 0; p[1] = 0; p[2] = magenta ? 0xF8 : 0; p[3] = 0xFF;
            }
    }
    int n_all = A->sprite_count;
    g_holders = xcalloc((size_t)n_all, sizeof(Holder));
    int nh = 0;
    int levels = g_stitch_mips;
    /* UltraFPS "Textures" / "Atlas Limit": the GPU gets the atlas from a lower mip level down (models_upload_atlas),
     * which needs every sprite on that level's grid - so the sprites are laid out for four levels whatever the
     * Mipmap Levels slider says (the dropping below still caps it at what the smallest sprite allows) */
    if (ultra_texture_skip() > 0 || ultra_atlas_limit(0x40000000) < 0x40000000) levels = 4;
    g_mip_stitch_level = levels;
    int n2 = 0x7FFFFFFF, n3 = 1 << levels;
    for (int i = 0; i < n_all; i++) {
        if (i == g_missing_sprite) continue;
        if (!sprite_load(i)) continue;
        Sprite *s = &A->sprites[i];
        int mn = s->w < s->h ? s->w : s->h;
        if (mn < n2) n2 = mn;
        int lb = lowest_one_bit(s->w) < lowest_one_bit(s->h) ? lowest_one_bit(s->w) : lowest_one_bit(s->h);
        if (lb < n3) {
            log_warn("models: texture %s with size %dx%d limits mip level from %d to %d", s->name, s->w, s->h, log2i(n3), log2i(lb));
            n3 = lb;
        }
        Holder *h = &g_holders[nh++];
        h->sprite = i;
        g_spx[i].stitched = 1;
    }
    models_time("atlas: sprites read and decoded");
    int n5 = n2 < n3 ? n2 : n3;
    int n6 = log2i(n5);
    if (n6 < levels) {
        log_warn("models: dropping miplevel from %d to %d, because of minimum power of two: %d", levels, n6, n5);
        levels = n6;
    }
    A->mip_levels = levels;
    {
        Holder *h = &g_holders[nh++];
        h->sprite = g_missing_sprite;
    }
    for (int i = 0; i < nh; i++) {
        Holder *h = &g_holders[i];
        const Sprite *s = &A->sprites[h->sprite];
        h->w = s->w;
        h->h = s->h;
        h->rotated = mip_dim(h->h, g_mip_stitch_level) > mip_dim(h->w, g_mip_stitch_level);
        if (h->sprite == g_missing_sprite) snprintf(h->sortname, sizeof h->sortname, "missingno");
        else snprintf(h->sortname, sizeof h->sortname, "minecraft:%s", s->name);
    }
    qsort(g_holders, (size_t)nh, sizeof(Holder), holder_cmp);
    StitchState st = {0};
    /* TextureMap.loadTextureAtlas: new Stitcher(Minecraft.getGLMaximumTextureSize(), ...). A high resolution pack
     * can want more than the driver will give; vanilla then throws StitcherException ("Maybe try a lower
     * resolution resourcepack?") and drops every pack, which is at least visible. Building an atlas the driver
     * silently refuses is not. */
    st.max_w = st.max_h = models_gl_max_texture_size();   /* (UltraFPS' Atlas Limit is applied at upload) */
    for (int i = 0; i < nh; i++) {
        if (!stitch_allocate(&st, i)) {
            log_warn("models: unable to fit %s into the atlas", A->sprites[g_holders[i].sprite].name);
            free(st.top);
            return 0;
        }
    }
    st.cur_w = (int)smallest_pow2((unsigned)st.cur_w);
    st.cur_h = (int)smallest_pow2((unsigned)st.cur_h);
    A->width = st.cur_w;
    A->height = st.cur_h;
    log_info("models: created %dx%d blocks-atlas (%d sprites, %d mip levels)", A->width, A->height, n_all, levels);
    A->pixels = xcalloc((size_t)A->width * (size_t)A->height, 4);

    int *list = NULL, nlist = 0, cap = 0;
    for (int i = 0; i < st.ntop; i++) collect_slots(st.top[i], &list, &nlist, &cap);
    for (int k = 0; k < nlist; k++) {
        const Slot *sl = &g_slots[list[k]];
        Holder *h = &g_holders[sl->holder];
        Sprite *s = &A->sprites[h->sprite];
        /* TextureAtlasSprite.initSprite */
        s->x = sl->x;
        s->y = sl->y;
        float fu = (float)((double)0.01f / (double)A->width);
        float fv = (float)((double)0.01f / (double)A->height);
        s->u0 = (float)s->x / (float)(double)A->width + fu;
        s->u1 = (float)(s->x + s->w) / (float)(double)A->width - fu;
        s->v0 = (float)s->y / (float)A->height + fv;
        s->v1 = (float)(s->y + s->h) / (float)A->height - fv;
        if (h->sprite != g_missing_sprite && !sprite_load_frames(h->sprite)) continue;
        g_spx[h->sprite].ok = 1;
        const uint8_t *px = g_spx[h->sprite].frames0[0];
        for (int y = 0; y < s->h; y++)
            memcpy(A->pixels + ((size_t)(s->y + y) * (size_t)A->width + (size_t)s->x) * 4,
                   px + (size_t)y * (size_t)s->w * 4, (size_t)s->w * 4);
    }
    free(list);
    free(st.top);
    /* sprites that were not uploaded copy the missing sprite (TextureAtlasSprite.copyFrom) */
    const Sprite *miss = &A->sprites[g_missing_sprite];
    for (int i = 0; i < n_all; i++) {
        SpriteX *x = &g_spx[i];
        free(x->img); x->img = NULL;
        json_free(x->anim); x->anim = NULL;
        if (x->ok) continue;
        Sprite *s = &A->sprites[i];
        s->x = miss->x; s->y = miss->y; s->w = miss->w; s->h = miss->h;
        s->u0 = miss->u0; s->u1 = miss->u1; s->v0 = miss->v0; s->v1 = miss->v1;
    }
    free(g_holders); g_holders = NULL;
    free(g_slots); g_slots = NULL; g_nslots = g_cap_slots = 0;
    return 1;
}

/* ======================================================================== baking (FaceBakery) */

static float g_scale_22_5, g_scale_general;
static int g_baked_models, g_baked_quads, g_variant_sets;

static void rotate_scale(float *v, const float *origin, const float M[3][3], const float *scale) {
    float x = v[0] - origin[0], y = v[1] - origin[1], z = v[2] - origin[2];
    float tx = M[0][0] * x + M[1][0] * y + M[2][0] * z + 0.0f;
    float ty = M[0][1] * x + M[1][1] * y + M[2][1] * z + 0.0f;
    float tz = M[0][2] * x + M[1][2] * y + M[2][2] * z + 0.0f;
    tx *= scale[0]; ty *= scale[1]; tz *= scale[2];
    v[0] = tx + origin[0]; v[1] = ty + origin[1]; v[2] = tz + origin[2];
}

static void rotate_part(float *v, const MElem *e) {
    if (!e->has_rot) return;
    float M[3][3], sc[3];
    float ang = e->angle * (PI_F / 180.0f);
    switch (e->axis) {
    case 0: mat_rotate_identity(M, ang, 1.0f, 0.0f, 0.0f); sc[0] = 0.0f; sc[1] = 1.0f; sc[2] = 1.0f; break;
    case 1: mat_rotate_identity(M, ang, 0.0f, 1.0f, 0.0f); sc[0] = 1.0f; sc[1] = 0.0f; sc[2] = 1.0f; break;
    default: mat_rotate_identity(M, ang, 0.0f, 0.0f, 1.0f); sc[0] = 1.0f; sc[1] = 1.0f; sc[2] = 0.0f; break;
    }
    if (e->rescale) {
        float s = fabsf(e->angle) == 22.5f ? g_scale_22_5 : g_scale_general;
        for (int i = 0; i < 3; i++) sc[i] = sc[i] * s + 1.0f;
    } else {
        sc[0] = sc[1] = sc[2] = 1.0f;
    }
    rotate_scale(v, e->origin, (const float (*)[3])M, sc);
}

/* EnumFaceDirection vertex information: indices into the positions array (by EnumFacing index) */
static const uint8_t FACE_VERT[6][4][3] = {
    /* DOWN */  {{FACE_WEST, FACE_DOWN, FACE_SOUTH}, {FACE_WEST, FACE_DOWN, FACE_NORTH}, {FACE_EAST, FACE_DOWN, FACE_NORTH}, {FACE_EAST, FACE_DOWN, FACE_SOUTH}},
    /* UP */    {{FACE_WEST, FACE_UP, FACE_NORTH}, {FACE_WEST, FACE_UP, FACE_SOUTH}, {FACE_EAST, FACE_UP, FACE_SOUTH}, {FACE_EAST, FACE_UP, FACE_NORTH}},
    /* NORTH */ {{FACE_EAST, FACE_UP, FACE_NORTH}, {FACE_EAST, FACE_DOWN, FACE_NORTH}, {FACE_WEST, FACE_DOWN, FACE_NORTH}, {FACE_WEST, FACE_UP, FACE_NORTH}},
    /* SOUTH */ {{FACE_WEST, FACE_UP, FACE_SOUTH}, {FACE_WEST, FACE_DOWN, FACE_SOUTH}, {FACE_EAST, FACE_DOWN, FACE_SOUTH}, {FACE_EAST, FACE_UP, FACE_SOUTH}},
    /* WEST */  {{FACE_WEST, FACE_UP, FACE_NORTH}, {FACE_WEST, FACE_DOWN, FACE_NORTH}, {FACE_WEST, FACE_DOWN, FACE_SOUTH}, {FACE_WEST, FACE_UP, FACE_SOUTH}},
    /* EAST */  {{FACE_EAST, FACE_UP, FACE_SOUTH}, {FACE_EAST, FACE_DOWN, FACE_SOUTH}, {FACE_EAST, FACE_DOWN, FACE_NORTH}, {FACE_EAST, FACE_UP, FACE_NORTH}},
};

/* BlockFaceUV.getVertexU / getVertexV */
static float uv_u(const float *uvs, int rot, int n) { int r = (n + rot / 90) % 4; return r == 0 || r == 1 ? uvs[0] : uvs[2]; }
static float uv_v(const float *uvs, int rot, int n) { int r = (n + rot / 90) % 4; return r == 0 || r == 3 ? uvs[1] : uvs[3]; }

static Facing facing_from_vertices(const float p[4][3]) {
    float a[3], b[3], c[3];
    for (int i = 0; i < 3; i++) { a[i] = p[0][i] - p[1][i]; b[i] = p[2][i] - p[1][i]; }
    /* Vector3f.cross(b, a) */
    c[0] = b[1] * a[2] - b[2] * a[1];
    c[1] = a[0] * b[2] - a[2] * b[0];
    c[2] = b[0] * a[1] - b[1] * a[0];
    float f = (float)sqrt((double)(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]));
    c[0] /= f; c[1] /= f; c[2] /= f;
    int best = -1;
    float f2 = 0.0f;
    for (int i = 0; i < 6; i++) {
        float f3 = c[0] * (float)FACE_DX[i] + c[1] * (float)FACE_DY[i] + c[2] * (float)FACE_DZ[i];
        if (!(f3 >= 0.0f) || !(f3 > f2)) continue;
        f2 = f3;
        best = i;
    }
    return best < 0 ? FACE_UP : (Facing)best;
}

static void apply_facing(float pos[4][3], float uv[4][2], Facing face) {
    float opos[4][3], ouv[4][2], ext[6];
    memcpy(opos, pos, sizeof opos);
    memcpy(ouv, uv, sizeof ouv);
    ext[FACE_WEST] = ext[FACE_DOWN] = ext[FACE_NORTH] = 999.0f;
    ext[FACE_EAST] = ext[FACE_UP] = ext[FACE_SOUTH] = -999.0f;
    for (int i = 0; i < 4; i++) {
        float x = opos[i][0], y = opos[i][1], z = opos[i][2];
        if (x < ext[FACE_WEST]) ext[FACE_WEST] = x;
        if (y < ext[FACE_DOWN]) ext[FACE_DOWN] = y;
        if (z < ext[FACE_NORTH]) ext[FACE_NORTH] = z;
        if (x > ext[FACE_EAST]) ext[FACE_EAST] = x;
        if (y > ext[FACE_UP]) ext[FACE_UP] = y;
        if (z > ext[FACE_SOUTH]) ext[FACE_SOUTH] = z;
    }
    for (int n = 0; n < 4; n++) {
        const uint8_t *vi = FACE_VERT[face][n];
        float f = ext[vi[0]], f4 = ext[vi[1]], f5 = ext[vi[2]];
        pos[n][0] = f; pos[n][1] = f4; pos[n][2] = f5;
        for (int i = 0; i < 4; i++) {
            if (!EPS_EQ(f, opos[i][0]) || !EPS_EQ(f4, opos[i][1]) || !EPS_EQ(f5, opos[i][2])) continue;
            uv[n][0] = ouv[i][0];
            uv[n][1] = ouv[i][1];
        }
    }
}

static void bake_quad(BakedQuad *q, const MElem *e, const MFace *mf, Facing face, int sprite, int rot, int uvlock) {
    const Sprite *sp = &g_block_atlas.sprites[sprite];
    float uvs[4];
    int uvr = mf->rot;
    memcpy(uvs, mf->uv, sizeof uvs);
    if (uvlock) {
        int rr = (4 - uvr / 90);
        float f = uv_u(mf->uv, mf->rot, (0 + rr) % 4), f2 = uv_v(mf->uv, mf->rot, (0 + rr) % 4);
        float f3 = uv_u(mf->uv, mf->rot, (2 + rr) % 4), f4 = uv_v(mf->uv, mf->rot, (2 + rr) % 4);
        switch (g_uvrot[rot][face]) {
        case 1: uvs[0] = f4; uvs[1] = 16.0f - f; uvs[2] = f2; uvs[3] = 16.0f - f3; uvr = 270; break;
        case 2: uvs[0] = 16.0f - f; uvs[1] = 16.0f - f2; uvs[2] = 16.0f - f3; uvs[3] = 16.0f - f4; uvr = 0; break;
        case 3: uvs[0] = 16.0f - f2; uvs[1] = f3; uvs[2] = 16.0f - f4; uvs[3] = f; uvr = 90; break;
        default: uvs[0] = f; uvs[1] = f2; uvs[2] = f3; uvs[3] = f4; uvr = 0; break;
        }
    }
    float p[6];
    p[FACE_WEST] = e->from[0] / 16.0f;
    p[FACE_DOWN] = e->from[1] / 16.0f;
    p[FACE_NORTH] = e->from[2] / 16.0f;
    p[FACE_EAST] = e->to[0] / 16.0f;
    p[FACE_UP] = e->to[1] / 16.0f;
    p[FACE_SOUTH] = e->to[2] / 16.0f;
    static const float center[3] = {0.5f, 0.5f, 0.5f}, one[3] = {1.0f, 1.0f, 1.0f};
    float pos[4][3], uv[4][2];
    for (int i = 0; i < 4; i++) {
        const uint8_t *vi = FACE_VERT[face][i];
        float v[3] = {p[vi[0]], p[vi[1]], p[vi[2]]};
        rotate_part(v, e);
        int n3 = i;
        if (rot != 0) {
            rotate_scale(v, center, (const float (*)[3])g_rot[rot].m, one);
            n3 = rot_vertex(rot, face, i);
        }
        memcpy(pos[n3], v, sizeof v);
        uv[n3][0] = sprite_u(sp, uv_u(uvs, uvr, i));
        uv[n3][1] = sprite_v(sp, uv_v(uvs, uvr, i));
    }
    Facing nf = facing_from_vertices((const float (*)[3])pos);
    if (!e->has_rot) apply_facing(pos, uv, nf);
    memcpy(q->pos, pos, sizeof pos);
    memcpy(q->uv, uv, sizeof uv);
    q->face = nf;
    q->tint_index = (int8_t)mf->tint;
    q->shade = e->shade;
    q->cull_face = (int8_t)(mf->cull >= 0 ? (int)rot_face(rot, (Facing)mf->cull) : -1);
    q->sprite = (uint16_t)sprite;
}

static void fill_display(BakedModel *bm, const MBlock *m) {
    /* render_mobs.h's XFS_ order. The two left-hand entries are carried through as their own transforms: vanilla
     * reads firstperson_lefthand / thirdperson_lefthand from the model (falling back to the right-hand ones above,
     * in parse_display) and applyTransformSide only negates translate X and rotate Y/Z on top of whichever it got. */
    static const int order[8] = {XF_GUI, XF_GROUND, XF_FIXED, XF_TP_RIGHT, XF_FP_RIGHT, XF_HEAD,
                                 XF_TP_LEFT, XF_FP_LEFT};
    for (int i = 0; i < 8; i++) {
        const MXform *x = model_xform(m, order[i]);
        memcpy(bm->display[i], x->v, sizeof x->v);
        bm->has_display[i] = x->custom;
    }
}

/* ModelBakery.bakeModel -> SimpleBakedModel (quads ordered: face lists DOWN..EAST, then general quads) */
static BakedModel *bake_model(const MBlock *m, int rot, int uvlock) {
    const MBlock *eo = model_elements_owner(m);
    if (eo->elem_count == 0) return NULL;
    int nq = 0;
    for (int i = 0; i < eo->elem_count; i++)
        for (int f = 0; f < 6; f++) nq += eo->elems[i].face[f].present;
    BakedQuad *tmp = xcalloc((size_t)nq, sizeof(BakedQuad));
    int k = 0;
    for (int i = 0; i < eo->elem_count; i++) {
        const MElem *e = &eo->elems[i];
        for (int f = 0; f < 6; f++) {
            const MFace *mf = &e->face[f];
            if (!mf->present) continue;
            int sprite = sprite_lookup(resolve_tex(m, mf->texture));
            bake_quad(&tmp[k++], e, mf, (Facing)f, sprite, rot, uvlock);
        }
    }
    BakedModel *bm = xcalloc(1, sizeof *bm);
    bm->quads = xcalloc((size_t)(nq ? nq : 1), sizeof(BakedQuad));
    for (int group = 0; group <= 6; group++) {
        int want = group == 6 ? -1 : group;
        for (int i = 0; i < nq; i++) if (tmp[i].cull_face == want) bm->quads[bm->quad_count++] = tmp[i];
    }
    free(tmp);
    bm->ambient_occlusion = (uint8_t)model_ao(m);
    bm->gui_3d = m->gui3d;
    bm->particle_sprite = (uint16_t)sprite_lookup(resolve_tex(m, "particle"));
    fill_display(bm, m);
    g_baked_models++;
    g_baked_quads += bm->quad_count;
    return bm;
}

static StrMap g_bake_cache;   /* "model|rot|uvlock" -> BakedModel* */
static BakedModel g_bake_null;

static BakedModel *bake_cached(const MBlock *m, int rot, int uvlock) {
    char key[300];
    snprintf(key, sizeof key, "%s|%d|%d", m->name, rot, uvlock);
    BakedModel *bm = strmap_get(&g_bake_cache, key);
    if (bm) return bm == &g_bake_null ? NULL : bm;
    bm = bake_model(m, rot, uvlock);
    strmap_put(&g_bake_cache, key, bm ? bm : &g_bake_null);
    return bm;
}

/* ======================================================================== blockstate definitions */

typedef struct Variant { char *model; int rot; uint8_t uvlock; int weight; } Variant;
typedef struct VList { Variant *v; int count; ModelVariantSet *baked; uint8_t bake_done; } VList;

typedef enum { C_TRUE, C_AND, C_OR, C_PROP } CondType;
typedef struct Cond { CondType type; char *key, *value; struct Cond *kids; int nkids; } Cond;
typedef struct MSelector { Cond cond; VList list; } MSelector;

typedef struct BDef {
    char **keys;
    VList *lists;
    int count;
    MSelector *sel;
    int nsel;
    uint8_t multipart;
} BDef;

static StrMap g_defs;          /* file -> BDef* (or &g_def_failed) */
static BDef g_def_failed;

static int parse_variant(const JVal *o, Variant *v) {
    memset(v, 0, sizeof *v);
    if (!o || o->type != J_OBJ) return 0;
    const char *model = json_str(o, "model", NULL);
    if (!model) return 0;
    char norm[256], full[272];
    norm_loc(model, norm, sizeof norm);
    snprintf(full, sizeof full, "block/%s", norm);
    int x = (int)json_num(o, "x", 0), y = (int)json_num(o, "y", 0);
    x = (x % 360 + 360) % 360;
    y = (y % 360 + 360) % 360;
    if (x % 90 || y % 90) return 0;
    v->rot = (x / 90) * 4 + y / 90;
    v->uvlock = (uint8_t)json_bool(o, "uvlock", 0);
    v->weight = (int)json_num(o, "weight", 1);
    if (v->weight < 1) return 0;
    v->model = xstrdup(full);
    return 1;
}

static int parse_vlist(const JVal *j, VList *l) {
    memset(l, 0, sizeof *l);
    if (!j) return 0;
    if (j->type == J_ARR) {
        if (j->count == 0) return 0;
        l->v = xcalloc((size_t)j->count, sizeof(Variant));
        for (int i = 0; i < j->count; i++) {
            if (!parse_variant(j->items[i], &l->v[i])) { l->count = i; return 0; }
        }
        l->count = j->count;
        return 1;
    }
    l->v = xcalloc(1, sizeof(Variant));
    if (!parse_variant(j, &l->v[0])) return 0;
    l->count = 1;
    return 1;
}

static int parse_cond_object(const JVal *o, Cond *c);

static int parse_prop_cond(const char *key, const JVal *val, Cond *c) {
    char nb[64];
    const char *s = jv_as_string(val, nb, sizeof nb);
    if (!s) return 0;
    c->type = C_PROP;
    c->key = xstrdup(key);
    c->value = xstrdup(s);
    return 1;
}

static int parse_cond_object(const JVal *o, Cond *c) {
    memset(c, 0, sizeof *c);
    if (!o || o->type != J_OBJ || o->count == 0) return 0;
    if (o->count == 1 && (!strcmp(o->keys[0], "OR") || !strcmp(o->keys[0], "AND"))) {
        const JVal *arr = o->items[0];
        if (arr->type != J_ARR) return 0;
        c->type = o->keys[0][0] == 'O' ? C_OR : C_AND;
        c->kids = xcalloc((size_t)arr->count + 1, sizeof(Cond));
        for (int i = 0; i < arr->count; i++) {
            c->nkids = i + 1;
            if (!parse_cond_object(arr->items[i], &c->kids[i])) return 0;
        }
        c->nkids = arr->count;
        return 1;
    }
    if (o->count == 1) return parse_prop_cond(o->keys[0], o->items[0], c);
    c->type = C_AND;
    c->kids = xcalloc((size_t)o->count, sizeof(Cond));
    for (int i = 0; i < o->count; i++) {
        c->nkids = i + 1;
        if (!parse_prop_cond(o->keys[i], o->items[i], &c->kids[i])) return 0;
    }
    return 1;
}

static void cond_free(Cond *c) {
    for (int i = 0; i < c->nkids; i++) cond_free(&c->kids[i]);
    free(c->kids); free(c->key); free(c->value);
}

static void vlist_free(VList *l) {
    for (int i = 0; i < l->count; i++) free(l->v[i].model);
    free(l->v);
}

static void def_free(BDef *d) {
    if (!d || d == &g_def_failed) return;
    for (int i = 0; i < d->count; i++) { free(d->keys[i]); vlist_free(&d->lists[i]); }
    free(d->keys); free(d->lists);
    for (int i = 0; i < d->nsel; i++) { cond_free(&d->sel[i].cond); vlist_free(&d->sel[i].list); }
    free(d->sel);
    free(d);
}

static BDef *def_get(const char *file_in) {
    char file[160];
    norm_loc(file_in, file, sizeof file);
    BDef *d = strmap_get(&g_defs, file);
    if (d) return d == &g_def_failed ? NULL : d;
    char path[200];
    snprintf(path, sizeof path, "blockstates/%s.json", file);
    size_t len;
    uint8_t *txt = assets_load("minecraft", path, &len);
    JVal *j = txt ? json_parse((const char *)txt) : NULL;
    free(txt);
    int ok = j && j->type == J_OBJ;
    if (ok) {
        d = xcalloc(1, sizeof *d);
        JVal *vars = json_get(j, "variants");
        if (vars && vars->type == J_OBJ) {
            d->keys = xcalloc((size_t)vars->count + 1, sizeof(char *));
            d->lists = xcalloc((size_t)vars->count + 1, sizeof(VList));
            for (int i = 0; i < vars->count && ok; i++) {
                d->keys[i] = xstrdup(vars->keys[i]);
                d->count = i + 1;
                if (!parse_vlist(vars->items[i], &d->lists[i])) ok = 0;
            }
        } else if (vars) ok = 0;
        JVal *mp = json_get(j, "multipart");
        if (ok && mp) {
            if (mp->type != J_ARR) ok = 0;
            else {
                d->multipart = 1;
                d->sel = xcalloc((size_t)mp->count + 1, sizeof(MSelector));
                for (int i = 0; i < mp->count && ok; i++) {
                    JVal *so = mp->items[i];
                    d->nsel = i + 1;
                    if (so->type != J_OBJ) { ok = 0; break; }
                    JVal *when = json_get(so, "when");
                    if (when) { if (!parse_cond_object(when, &d->sel[i].cond)) ok = 0; }
                    else d->sel[i].cond.type = C_TRUE;
                    if (ok && !parse_vlist(json_get(so, "apply"), &d->sel[i].list)) ok = 0;
                }
            }
        }
        if (ok && d->count == 0 && d->nsel == 0) ok = 0;
    }
    json_free(j);
    if (!ok) {
        if (!g_def_quiet) log_warn("models: unable to load definition blockstates/%s.json", file);
        def_free(d);
        strmap_put(&g_defs, file, &g_def_failed);
        return NULL;
    }
    strmap_put(&g_defs, file, d);
    return d;
}

/* ---- variant key matching ("k=v,k=v" pairs, order-insensitive; "normal"/"" = no properties) */
typedef struct { char k[48], v[48]; } KV;

static int split_kv(const char *s, KV *out, int max) {
    int n = 0;
    if (!s || !*s || !strcmp(s, "normal")) return 0;
    while (*s && n < max) {
        const char *e = strchr(s, ',');
        size_t len = e ? (size_t)(e - s) : strlen(s);
        const char *eq = memchr(s, '=', len);
        if (eq) {
            size_t kl = (size_t)(eq - s), vl = len - kl - 1;
            if (kl >= sizeof out[n].k) kl = sizeof out[n].k - 1;
            if (vl >= sizeof out[n].v) vl = sizeof out[n].v - 1;
            memcpy(out[n].k, s, kl); out[n].k[kl] = 0;
            memcpy(out[n].v, eq + 1, vl); out[n].v[vl] = 0;
            n++;
        } else if (len) {
            size_t kl = len < sizeof out[n].k ? len : sizeof out[n].k - 1;
            memcpy(out[n].k, s, kl); out[n].k[kl] = 0;
            out[n].v[0] = 0;
            n++;
        }
        if (!e) break;
        s = e + 1;
    }
    return n;
}

static int kv_contains(const KV *set, int n, const KV *p) {
    for (int i = 0; i < n; i++) if (!strcmp(set[i].k, p->k) && !strcmp(set[i].v, p->v)) return 1;
    return 0;
}

/* returns list index or -1: exact string, then set-equal, then the largest non-empty subset */
static int def_find_variant(const BDef *d, const char *variant) {
    for (int i = 0; i < d->count; i++) if (!strcmp(d->keys[i], variant)) return i;
    KV st[32], kk[32];
    int ns = split_kv(variant, st, 32);
    int best = -1, best_n = 0;
    for (int i = 0; i < d->count; i++) {
        int nk = split_kv(d->keys[i], kk, 32);
        int sub = 1;
        for (int k = 0; k < nk && sub; k++) if (!kv_contains(st, ns, &kk[k])) sub = 0;
        if (!sub) continue;
        if (nk == ns) return i;
        if (nk > best_n) { best_n = nk; best = i; }
    }
    return best;
}

static int cond_eval(const Cond *c, const Block *b, int sidx) {
    switch (c->type) {
    case C_TRUE: return 1;
    case C_AND:
        for (int i = 0; i < c->nkids; i++) if (!cond_eval(&c->kids[i], b, sidx)) return 0;
        return 1;
    case C_OR:
        for (int i = 0; i < c->nkids; i++) if (cond_eval(&c->kids[i], b, sidx)) return 1;
        return 0;
    case C_PROP: {
        int p;
        for (p = 0; p < b->prop_count; p++) if (!strcmp(b->props[p]->name, c->key)) break;
        if (p == b->prop_count) return 0;
        const char *cur = b->props[p]->values[(sidx / b->prop_stride[p]) % b->props[p]->count];
        const char *s = c->value;
        int neg = s[0] == '!';
        if (neg) s++;
        int match = 0, tokens = 0;
        while (*s) {
            const char *e = strchr(s, '|');
            size_t len = e ? (size_t)(e - s) : strlen(s);
            if (len) {
                tokens++;
                if (strlen(cur) == len && !strncmp(cur, s, len)) match = 1;
            }
            if (!e) break;
            s = e + 1;
        }
        if (!tokens) return 0;
        return neg ? !match : match;
    }
    }
    return 0;
}

/* ModelBakery.createRandomModelForVariantList + WeightedBakedModel.Builder.build */
static ModelVariantSet *vlist_bake(VList *l) {
    if (l->bake_done) return l->baked;
    l->bake_done = 1;
    BakedModel **models = xcalloc((size_t)l->count, sizeof(BakedModel *));
    int *weights = xcalloc((size_t)l->count, sizeof(int));
    int n = 0;
    for (int i = 0; i < l->count; i++) {
        MBlock *m = model_get(l->v[i].model);
        if (!m || !model_resolved(m)) { log_warn("models: missing model %s", l->v[i].model); continue; }
        if (model_elements_owner(m)->elem_count == 0) { log_warn("models: missing elements for %s", l->v[i].model); continue; }
        BakedModel *bm = bake_cached(m, l->v[i].rot, l->v[i].uvlock);
        if (!bm) continue;
        /* stable insertion keeping weight descending (Collections.sort with reversed weight compare) */
        int pos = n;
        while (pos > 0 && weights[pos - 1] < l->v[i].weight) {
            models[pos] = models[pos - 1];
            weights[pos] = weights[pos - 1];
            pos--;
        }
        models[pos] = bm;
        weights[pos] = l->v[i].weight;
        n++;
    }
    if (n == 0) { free(models); free(weights); return NULL; }
    ModelVariantSet *set = xcalloc(1, sizeof *set);
    set->models = models;
    set->weights = weights;
    set->count = n;
    for (int i = 0; i < n; i++) set->total_weight += weights[i];
    g_variant_sets++;
    return l->baked = set;
}

static void vlist_collect_textures(const VList *l) {
    for (int i = 0; i < l->count; i++) {
        MBlock *m = model_get(l->v[i].model);
        if (!m) continue;
        const MBlock *eo = model_elements_owner(m);
        for (int e = 0; e < eo->elem_count; e++)
            for (int f = 0; f < 6; f++)
                if (eo->elems[e].face[f].present) sprite_register(resolve_tex(m, eo->elems[e].face[f].texture));
        sprite_register(resolve_tex(m, "particle"));
    }
}

/* ======================================================================== per state tables */

typedef struct StateEntry {
    ModelVariantSet **parts;
    uint16_t part_count;
    uint16_t particle;
    uint8_t has_model;
} StateEntry;

static StateEntry *g_states[4096];
static ModelVariantSet *g_missing_set;
static VList g_missing_vlist;

typedef struct { BDef *def; int list; uint8_t kind; } StatePlan;   /* kind 0 none, 1 variant, 2 multipart, 3 missing */

static const char *special_particle(const Block *b) {
    static const char *const planks[] = {"wall_sign", "standing_sign", "chest", "trapped_chest", "standing_banner", "wall_banner", "bed"};
    for (size_t i = 0; i < sizeof planks / sizeof planks[0]; i++) if (!strcmp(b->name, planks[i])) return "blocks/planks_oak";
    if (!strcmp(b->name, "ender_chest")) return "blocks/obsidian";
    if (!strcmp(b->name, "flowing_lava") || !strcmp(b->name, "lava")) return "blocks/lava_still";
    if (!strcmp(b->name, "flowing_water") || !strcmp(b->name, "water")) return "blocks/water_still";
    if (!strcmp(b->name, "skull")) return "blocks/soul_sand";
    if (!strcmp(b->name, "barrier")) return "items/barrier";
    if (!strcmp(b->name, "structure_void")) return "items/structure_void";
    size_t l = strlen(b->name);
    if (l > 12 && !strcmp(b->name + l - 12, "_shulker_box")) {
        static char buf[96];
        snprintf(buf, sizeof buf, "blocks/shulker_top_%.*s", (int)(l - 12), b->name);
        return buf;
    }
    return NULL;
}

static const char *const BUILTIN_TEXTURES[] = {
    "blocks/water_flow", "blocks/water_still", "blocks/lava_flow", "blocks/lava_still", "blocks/water_overlay",
    "blocks/destroy_stage_0", "blocks/destroy_stage_1", "blocks/destroy_stage_2", "blocks/destroy_stage_3",
    "blocks/destroy_stage_4", "blocks/destroy_stage_5", "blocks/destroy_stage_6", "blocks/destroy_stage_7",
    "blocks/destroy_stage_8", "blocks/destroy_stage_9", "items/empty_armor_slot_helmet",
    "items/empty_armor_slot_chestplate", "items/empty_armor_slot_leggings", "items/empty_armor_slot_boots",
    "items/empty_armor_slot_shield", "blocks/shulker_top_white", "blocks/shulker_top_orange",
    "blocks/shulker_top_magenta", "blocks/shulker_top_light_blue", "blocks/shulker_top_yellow",
    "blocks/shulker_top_lime", "blocks/shulker_top_pink", "blocks/shulker_top_gray", "blocks/shulker_top_silver",
    "blocks/shulker_top_cyan", "blocks/shulker_top_purple", "blocks/shulker_top_blue", "blocks/shulker_top_brown",
    "blocks/shulker_top_green", "blocks/shulker_top_red", "blocks/shulker_top_black",
    /* extras used by the client outside of models */
    "blocks/fire_layer_0", "blocks/fire_layer_1", "blocks/portal", "blocks/planks_oak", "blocks/obsidian",
    "blocks/soul_sand", "items/barrier", "items/structure_void",
};

/* ---- item model scan (all models/item/<name>.json in the jar, so lazily baked item models find their sprites) */
typedef struct { char **names; int n, cap; } NameList;

static void item_model_visit(void *ctx, const char *path) {
    NameList *nl = ctx;
    const char *p = path + strlen("models/");
    size_t l = strlen(p);
    if (l < 5 || strcmp(p + l - 5, ".json")) return;
    if (nl->n == nl->cap) { nl->cap = nl->cap ? nl->cap * 2 : 512; nl->names = xrealloc(nl->names, sizeof(char *) * (size_t)nl->cap); }
    char *s = xmalloc(l - 4);
    memcpy(s, p, l - 5);
    s[l - 5] = 0;
    nl->names[nl->n++] = s;
}

static void item_collect_textures(const MBlock *m) {
    sprite_register(resolve_tex(m, "particle"));
    const MBlock *root = model_root(m);
    if (root->marker == 1) {
        static const char *const layers[] = {"layer0", "layer1", "layer2", "layer3", "layer4"};
        for (int i = 0; i < 5; i++) sprite_register(resolve_tex(m, layers[i]));
        return;
    }
    if (root->marker == 2) return;
    const MBlock *eo = model_elements_owner(m);
    for (int e = 0; e < eo->elem_count; e++)
        for (int f = 0; f < 6; f++)
            if (eo->elems[e].face[f].present) sprite_register(resolve_tex(m, eo->elems[e].face[f].texture));
}

static int g_models_ready;

/* the loading screen's progress bars (gui.h, gui_splash.c): Forge's ModelLoader and TextureMap push these while the
 * resources load, and they are no-ops when no loading screen is up (a resource reload, the tests) */

int models_init(void) {
    models_time(NULL);
    assets_prefetch_models();          /* the files below, read ahead on workers (assets.c); already running at start-up */
    if (g_models_ready) models_shutdown();
    rot_init();
    uvrot_init();
    g_scale_22_5 = 1.0f / (float)cos((double)0.3926991f) - 1.0f;
    g_scale_general = 1.0f / (float)cos(0.7853981852531433) - 1.0f;

    /* 1. blockstates for every registered block state */
    int total_states = 0, block_count = 0;
    StatePlan *plans[4096] = {0};
    for (int id = 0; id < BLOCK_COUNT_MAX && id < 4096; id++) if (BLOCKS[id]) block_count++;
    int bar = splash_push("ModelLoader: blocks", block_count);   /* ModelLoader.loadBlocks */
    for (int id = 0; id < BLOCK_COUNT_MAX && id < 4096; id++) {
        Block *b = BLOCKS[id];
        if (!b) continue;
        splash_step(bar, b->name);
        plans[id] = xcalloc((size_t)b->state_count, sizeof(StatePlan));
        for (int si = 0; si < b->state_count; si++) {
            StatePlan *pl = &plans[id][si];
            char file[160], variant[512];
            file[0] = variant[0] = 0;
            total_states++;
            if (!b->cls->model_location || !b->cls->model_location(b, BS_MAKE(id, si), file, sizeof file, variant, sizeof variant)) {
                pl->kind = 0;
                continue;
            }
            g_def_quiet = g_models_mod_owns_block && g_models_mod_owns_block(id);
            BDef *d = def_get(file);
            g_def_quiet = 0;
            if (!d) { pl->kind = 3; continue; }
            pl->def = d;
            int li = def_find_variant(d, variant);
            if (li >= 0) { pl->kind = 1; pl->list = li; }
            else if (d->multipart) pl->kind = 2;
            else {
                /* once per file and variant: a mod block's sixteen metadata states all ask for the same one */
                static char last[700];
                char key[700];
                snprintf(key, sizeof key, "%s#%s", file, variant);
                /* a Forge block's models are its Java side's (mods_models.c), which reports its own */
                if (strcmp(key, last) && !(g_models_mod_owns_block && g_models_mod_owns_block(id)))
                    log_warn("models: unable to load variant %s from %s", variant, file);
                snprintf(last, sizeof last, "%s", key);
                pl->kind = 3;
            }
        }
    }

    splash_pop(bar);
    models_time("blockstates");
    /* 2. texture collection (ModelBakery.getVariantsTextureLocations + getItemsTextureLocations) */
    g_missing_vlist.v = xcalloc(1, sizeof(Variant));
    g_missing_vlist.v[0].model = xstrdup("builtin/missing");
    g_missing_vlist.v[0].weight = 1;
    g_missing_vlist.count = 1;
    vlist_collect_textures(&g_missing_vlist);
    for (int id = 0; id < BLOCK_COUNT_MAX && id < 4096; id++) {
        if (!plans[id]) continue;
        for (int si = 0; si < BLOCKS[id]->state_count; si++) {
            StatePlan *pl = &plans[id][si];
            if (pl->kind == 1) vlist_collect_textures(&pl->def->lists[pl->list]);
            else if (pl->kind == 2 && !pl->def->lists) {
                /* handled below via def */
            }
            if (pl->kind == 2) {
                for (int s = 0; s < pl->def->nsel; s++) {
                    if (pl->def->sel[s].list.bake_done) continue;
                    vlist_collect_textures(&pl->def->sel[s].list);
                    pl->def->sel[s].list.bake_done = 2;   /* marks "textures collected" */
                }
            }
        }
    }
    NameList items = {0};
    assets_list("minecraft", "models/item/", item_model_visit, &items);
    bar = splash_push("ModelLoader: items", items.n);           /* ModelLoader.loadItemModels */
    for (int i = 0; i < items.n; i++) {
        splash_step(bar, items.names[i]);
        MBlock *m = model_get(items.names[i]);
        if (m) item_collect_textures(m);
        free(items.names[i]);
    }
    free(items.names);
    splash_pop(bar);
    for (size_t i = 0; i < sizeof BUILTIN_TEXTURES / sizeof BUILTIN_TEXTURES[0]; i++) sprite_register(BUILTIN_TEXTURES[i]);
    models_time("texture collection");
    /* the mods' own sprites (TextureStitchEvent.Pre, sc.models.sprite) */
    if (g_models_mod_before_atlas) {
        g_models_mod_before_atlas();
        for (int i = 0; i < mods_models_sprite_count(); i++) sprite_register(mods_models_sprite_name(i));
    }

    models_time("mods' sprites");
    /* 3. atlas */
    bar = splash_push("Texture stitching", 1);                   /* TextureMap.loadTextureAtlas */
    splash_step(bar, "Stitching the block atlas");
    int stitched = build_atlas();
    splash_pop(bar);
    if (!stitched) { assets_prefetch_end(); return 0; }
    models_time("atlas");
    if (g_models_mod_after_atlas) g_models_mod_after_atlas();   /* TextureStitchEvent.Post: the sprites' places */
    models_time("mods' atlas event");

    /* 4. bake */
    for (int id = 0; id < BLOCK_COUNT_MAX && id < 4096; id++)
        if (plans[id])
            for (int si = 0; si < BLOCKS[id]->state_count; si++)
                if (plans[id][si].kind == 2)
                    for (int s = 0; s < plans[id][si].def->nsel; s++)
                        if (plans[id][si].def->sel[s].list.bake_done == 2) plans[id][si].def->sel[s].list.bake_done = 0;
    g_missing_set = vlist_bake(&g_missing_vlist);
    if (!g_missing_set) { log_warn("models: unable to bake the missing model"); assets_prefetch_end(); return 0; }

    bar = splash_push("ModelLoader: baking", block_count + (g_models_mod_bake ? 1 : 0));   /* ModelLoader.setupModelRegistry */
    for (int id = 0; id < BLOCK_COUNT_MAX && id < 4096; id++) {
        Block *b = BLOCKS[id];
        if (!b) continue;
        splash_step(bar, b->name);
        g_states[id] = xcalloc((size_t)b->state_count, sizeof(StateEntry));
        const char *special = special_particle(b);
        for (int si = 0; si < b->state_count; si++) {
            StatePlan *pl = &plans[id][si];
            StateEntry *se = &g_states[id][si];
            ModelVariantSet *set = NULL;
            if (pl->kind == 0) {
                se->particle = (uint16_t)(special ? sprite_lookup(special) : g_missing_sprite);
                continue;
            }
            se->has_model = 1;
            if (pl->kind == 1) set = vlist_bake(&pl->def->lists[pl->list]);
            if (pl->kind == 2) {
                int cnt = 0, first = -1;
                ModelVariantSet *tmp[64];
                for (int s = 0; s < pl->def->nsel; s++) {
                    ModelVariantSet *ps = vlist_bake(&pl->def->sel[s].list);
                    if (!ps) continue;
                    if (first < 0) first = s;
                    if (cnt < 64 && cond_eval(&pl->def->sel[s].cond, b, si)) tmp[cnt++] = ps;
                }
                if (first >= 0) {
                    se->parts = xcalloc((size_t)(cnt ? cnt : 1), sizeof(ModelVariantSet *));
                    memcpy(se->parts, tmp, sizeof(ModelVariantSet *) * (size_t)cnt);
                    se->part_count = (uint16_t)cnt;
                    se->particle = pl->def->sel[first].list.baked->models[0]->particle_sprite;
                    continue;
                }
            }
            if (!set) {
                set = g_missing_set;
                se->particle = (uint16_t)(special ? sprite_lookup(special) : set->models[0]->particle_sprite);
            } else {
                se->particle = set->models[0]->particle_sprite;
            }
            se->parts = xcalloc(1, sizeof(ModelVariantSet *));
            se->parts[0] = set;
            se->part_count = 1;
        }
        free(plans[id]);
    }
    log_info("models: %d block states, %d variant sets, %d baked models, %d quads, %d sprites",
             total_states, g_variant_sets, g_baked_models, g_baked_quads, g_block_atlas.sprite_count);
    g_models_ready = 1;
    models_time("bake");
    if (g_models_mod_bake) {
        splash_step(bar, "ModelBakeEvent");
        g_models_mod_bake();                      /* ModelBakeEvent: the mods' own models */
    }
    splash_pop(bar);
    models_time("mods' bake");
    assets_prefetch_end();
    return 1;
}

/* ======================================================================== queries */

static int64_t position_random(int x, int y, int z) {
    int64_t l = (int64_t)(int32_t)((uint32_t)x * 3129871u) ^ (int64_t)((uint64_t)(int64_t)z * 116129781ull) ^ (int64_t)y;
    l = (int64_t)((uint64_t)l * (uint64_t)l * 42317861ull + (uint64_t)l * 11ull);
    return l;
}

/* WeightedBakedModel.getRandomModel */
static const BakedModel *pick_weighted(const ModelVariantSet *set, int64_t rand) {
    if (set->count == 1) return set->models[0];
    int32_t r = (int32_t)(uint32_t)(uint64_t)rand >> 16;
    if (r < 0) r = -r;
    int w = r % set->total_weight;
    for (int i = 0; i < set->count; i++) {
        w -= set->weights[i];
        if (w < 0) return set->models[i];
    }
    return set->models[0];
}

static StateEntry *state_entry(BState s) {
    int id = BS_ID(s);
    if (id < 0 || id >= 4096 || !g_states[id] || !BLOCKS[id]) return NULL;
    int idx = BS_INDEX(s);
    if (idx >= BLOCKS[id]->state_count) return NULL;
    return &g_states[id][idx];
}

int models_get_for_state(BState actual, int x, int y, int z, const BakedModel **out, int max) {
    if (g_models_mod_state && max > 0) {
        int handled;
        const BakedModel *m = g_models_mod_state(actual, x, y, z, &handled);
        if (handled) {
            if (!m) return 0;
            out[0] = m;
            return 1;
        }
    }
    StateEntry *se = state_entry(actual);
    if (!se || !se->has_model) return 0;
    int64_t rand = position_random(x, y, z);
    int n = 0;
    for (int i = 0; i < se->part_count && n < max; i++)
        out[n++] = pick_weighted(se->parts[i], rand + i);   /* MultipartBakedModel: l++ per matching part */
    return n;
}

int models_get_state_sets(BState s, const ModelVariantSet **out, int max) {
    StateEntry *se = state_entry(s);
    if (!se || !se->has_model) return 0;
    int n = 0;
    for (int i = 0; i < se->part_count && n < max; i++) out[n++] = se->parts[i];
    return n;
}

const Sprite *models_particle_sprite(BState actual) {
    if (g_models_mod_state) {
        int handled;
        const BakedModel *m = g_models_mod_state(actual, 0, -1, 0, &handled);
        if (handled && m) return models_sprite(m->particle_sprite);
    }
    StateEntry *se = state_entry(actual);
    if (!se) return models_missing_sprite();
    return models_sprite(se->particle);
}

/* ======================================================================== item models */

static const char *(*g_item_resolver)(int, int);
static StrMap g_item_cache;       /* "id:damage" -> BakedModel* */
static StrMap g_item_name_cache;  /* model name -> BakedModel* */
static BakedModel *g_missing_item;

static const char *(*g_mod_item_resolver)(int item_id, int damage);

/* In front of the string-keyed caches: what models_get_item and the name look-up of models_get_item_overridden
 * found for an (id, damage), so a held or dropped item drawn every frame skips two snprintf and three hash look-ups
 * of strings. An entry holds only what those caches would answer again - it is valid while g_item_gen is the one it
 * was made under, and the generation moves wherever g_item_cache is dropped (a resolver set, the models freed). */
typedef struct { int id, damage; unsigned gen; unsigned char has_base, has_ov; const BakedModel *base; MBlock *ov; } ItemFast;
#define ITEM_FAST 256
static ItemFast g_item_fast[ITEM_FAST];
static unsigned g_item_gen = 1;
static ItemFast *item_fast(int id, int damage) {
    ItemFast *f = &g_item_fast[((unsigned)id * 31u + (unsigned)damage) & (ITEM_FAST - 1)];
    if (f->gen != g_item_gen || f->id != id || f->damage != damage) {
        f->gen = g_item_gen; f->id = id; f->damage = damage;
        f->has_base = f->has_ov = 0;
    }
    return f;
}
static void item_cache_drop(void) {
    strmap_free(&g_item_cache);
    g_item_gen++;
}

void models_set_mod_item_name_resolver(const char *(*fn)(int item_id, int damage)) {
    g_mod_item_resolver = fn;
    item_cache_drop();
}

void models_set_item_name_resolver(const char *(*fn)(int item_id, int damage)) {
    g_item_resolver = fn;
    /* cached results depend on the resolver: drop the id cache (models themselves stay cached by name) */
    item_cache_drop();
}

static const char *default_item_resolver(int id, int damage) {
    (void)damage;
    if (id <= 0 || id >= 4096 || !BLOCKS[id]) return NULL;
    return BLOCKS[id]->name;
}

typedef struct { int facing; int min, max, anchor; } Span;   /* facing: 0 UP 1 DOWN 2 LEFT 3 RIGHT */

static int pixel_transparent(const uint8_t *px, int x, int y, int w, int h) {
    if (x < 0 || y < 0 || x >= w || y >= h) return 1;
    return px[(y * w + x) * 4 + 3] == 0;
}

/* ItemModelGenerator.makeItemModel */
static MBlock *generate_item_model(const MBlock *src) {
    static const char *const layers[] = {"layer0", "layer1", "layer2", "layer3", "layer4"};
    static const int span_dx[4] = {0, 0, -1, 1}, span_dy[4] = {-1, 1, 0, 0};
    static const Facing span_face[4] = {FACE_UP, FACE_DOWN, FACE_EAST, FACE_WEST};
    MBlock *m = xcalloc(1, sizeof *m);
    m->name = xstrdup(src->name);
    int cap = 0;
    for (int li = 0; li < 5; li++) {
        const char *tex = resolve_tex(src, layers[li]);
        if (!strcmp(tex, "missingno")) break;
        m->tex_k = xrealloc(m->tex_k, sizeof(char *) * (size_t)(m->tex_count + 2));
        m->tex_v = xrealloc(m->tex_v, sizeof(char *) * (size_t)(m->tex_count + 2));
        m->tex_k[m->tex_count] = xstrdup(layers[li]);
        m->tex_v[m->tex_count] = xstrdup(tex);
        m->tex_count++;
        int si = sprite_lookup(tex);
        const Sprite *sp = &g_block_atlas.sprites[si];
        const SpriteX *sx = &g_spx[si];
        /* main layer element */
        if (m->elem_count + 1 > cap) { cap = cap ? cap * 2 : 16; m->elems = xrealloc(m->elems, sizeof(MElem) * (size_t)cap); }
        MElem *e = &m->elems[m->elem_count++];
        memset(e, 0, sizeof *e);
        e->from[0] = 0.0f; e->from[1] = 0.0f; e->from[2] = 7.5f;
        e->to[0] = 16.0f; e->to[1] = 16.0f; e->to[2] = 8.5f;
        e->shade = 1;
        MFace *fs = &e->face[FACE_SOUTH], *fn = &e->face[FACE_NORTH];
        fs->present = fn->present = 1;
        fs->has_uv = fn->has_uv = 1;
        fs->cull = fn->cull = -1;
        fs->tint = fn->tint = li;
        fs->texture = xstrdup(layers[li]);
        fn->texture = xstrdup(layers[li]);
        fs->uv[0] = 0.0f; fs->uv[1] = 0.0f; fs->uv[2] = 16.0f; fs->uv[3] = 16.0f;
        fn->uv[0] = 16.0f; fn->uv[1] = 0.0f; fn->uv[2] = 0.0f; fn->uv[3] = 16.0f;
        /* spans (only sprites with frame data; sprites that failed to load have none) */
        if (!sx->ok) continue;
        int w = sp->w, h = sp->h;
        Span *spans = NULL;
        int nsp = 0, spcap = 0;
        for (int fr = 0; fr < sx->frame_count; fr++) {
            const uint8_t *px = sx->frames0[fr];
            for (int j = 0; j < h; j++)
                for (int k = 0; k < w; k++) {
                    int opaque = !pixel_transparent(px, k, j, w, h);
                    for (int sf = 0; sf < 4; sf++) {
                        if (!(pixel_transparent(px, k + span_dx[sf], j + span_dy[sf], w, h) && opaque)) continue;
                        int horiz = sf <= 1;
                        int anchor = horiz ? j : k, posv = horiz ? k : j;
                        int found = -1;
                        for (int q = 0; q < nsp; q++)
                            if (spans[q].facing == sf && spans[q].anchor == anchor) { found = q; break; }
                        if (found < 0) {
                            if (nsp == spcap) { spcap = spcap ? spcap * 2 : 64; spans = xrealloc(spans, sizeof(Span) * (size_t)spcap); }
                            spans[nsp].facing = sf;
                            spans[nsp].min = spans[nsp].max = posv;
                            spans[nsp].anchor = anchor;
                            nsp++;
                        } else if (posv < spans[found].min) spans[found].min = posv;
                        else if (posv > spans[found].max) spans[found].max = posv;
                    }
                }
        }
        float f = (float)w, f2 = (float)h;
        for (int q = 0; q < nsp; q++) {
            float f3 = 0, f4 = 0, f5 = 0, f6 = 0, f7 = 0, f8 = 0, f9 = 0, f10 = 0, f11 = 0, f12 = 0;
            float f13 = (float)spans[q].min, f14 = (float)spans[q].max, f15 = (float)spans[q].anchor;
            switch (spans[q].facing) {
            case 0: f3 = f7 = f13; f5 = f8 = f14 + 1.0f; f4 = f9 = f15; f6 = f10 = f15;
                    f11 = 16.0f / f; f12 = 16.0f / (f2 - 1.0f); break;
            case 1: f9 = f10 = f15; f3 = f7 = f13; f5 = f8 = f14 + 1.0f; f4 = f15 + 1.0f; f6 = f15 + 1.0f;
                    f11 = 16.0f / f; f12 = 16.0f / (f2 - 1.0f); break;
            case 2: f3 = f7 = f15; f5 = f8 = f15; f4 = f10 = f13; f6 = f9 = f14 + 1.0f;
                    f11 = 16.0f / (f - 1.0f); f12 = 16.0f / f2; break;
            default: f7 = f8 = f15; f3 = f15 + 1.0f; f5 = f15 + 1.0f; f4 = f10 = f13; f6 = f9 = f14 + 1.0f;
                    f11 = 16.0f / (f - 1.0f); f12 = 16.0f / f2; break;
            }
            float f16 = 16.0f / f, f17 = 16.0f / f2;
            f3 *= f16; f5 *= f16; f4 *= f17; f6 *= f17;
            f4 = 16.0f - f4;
            f6 = 16.0f - f6;
            if (m->elem_count + 1 > cap) { cap = cap ? cap * 2 : 16; m->elems = xrealloc(m->elems, sizeof(MElem) * (size_t)cap); }
            MElem *se = &m->elems[m->elem_count++];
            memset(se, 0, sizeof *se);
            se->shade = 1;
            Facing ff = span_face[spans[q].facing];
            MFace *mf = &se->face[ff];
            mf->present = mf->has_uv = 1;
            mf->cull = -1;
            mf->tint = li;
            mf->texture = xstrdup(layers[li]);
            mf->uv[0] = f7 * f11; mf->uv[1] = f9 * f12; mf->uv[2] = f8 * f11; mf->uv[3] = f10 * f12;
            float fr[3] = {0, 0, 7.5f}, to[3] = {0, 0, 8.5f};
            switch (spans[q].facing) {
            case 0: fr[0] = f3; fr[1] = f4; to[0] = f5; to[1] = f4; break;
            case 1: fr[0] = f3; fr[1] = f6; to[0] = f5; to[1] = f6; break;
            case 2: fr[0] = f3; fr[1] = f4; to[0] = f3; to[1] = f6; break;
            default: fr[0] = f5; fr[1] = f4; to[0] = f5; to[1] = f6; break;
            }
            memcpy(se->from, fr, sizeof fr);
            memcpy(se->to, to, sizeof to);
        }
        free(spans);
    }
    if (m->elem_count == 0) { mblock_free(m); return NULL; }
    const char *particle = resolve_tex(src, "particle");
    m->tex_k = xrealloc(m->tex_k, sizeof(char *) * (size_t)(m->tex_count + 1));
    m->tex_v = xrealloc(m->tex_v, sizeof(char *) * (size_t)(m->tex_count + 1));
    m->tex_k[m->tex_count] = xstrdup("particle");
    m->tex_v[m->tex_count] = xstrdup(strcmp(particle, "missingno") ? particle : m->tex_v[0]);
    m->tex_count++;
    m->ao = 0;
    m->gui3d = 0;
    for (int t = 0; t < XF_COUNT; t++) m->xf[t] = *model_xform(src, t);
    return m;
}

static BakedModel *missing_item_model(void) {
    if (!g_missing_item && g_missing_set) g_missing_item = g_missing_set->models[0];
    return g_missing_item;
}

static BakedModel *bake_item_by_name(const char *name_in) {
    char norm[200], loc[220];
    norm_loc(name_in, norm, sizeof norm);
    snprintf(loc, sizeof loc, "item/%s", norm);
    BakedModel *bm = strmap_get(&g_item_name_cache, loc);
    if (bm) return bm;
    MBlock *m = model_get(loc);
    if (!m || !model_resolved(m) || model_elements_owner(m)->elem_count == 0) {
        log_warn("models: missing item model %s", loc);
        bm = missing_item_model();
    } else {
        const MBlock *root = model_root(m);
        if (root->marker == 1) {
            MBlock *gen = generate_item_model(m);
            if (gen) {
                bm = bake_model(gen, 0, 0);
                if (bm) bm->builtin = 2;
                mblock_free(gen);
            }
            if (!bm) bm = missing_item_model();
        } else if (root->marker == 2) {
            bm = xcalloc(1, sizeof *bm);
            bm->builtin = 1;
            bm->gui_3d = m->gui3d;
            bm->ambient_occlusion = (uint8_t)model_ao(m);
            bm->particle_sprite = (uint16_t)sprite_lookup(resolve_tex(m, "particle"));
            fill_display(bm, m);
        } else {
            bm = bake_model(m, 0, 0);
            if (!bm) bm = missing_item_model();
        }
    }
    if (bm) strmap_put(&g_item_name_cache, loc, bm);
    return bm;
}

/* ItemOverrideList.applyOverride: the last override (in file order) whose predicates all hold */
const BakedModel *models_get_item_overridden(int item_id, int damage, ItemPropertyFn prop, void *ctx) {
    /* ctx starts with the stack being drawn (item_props.c PropCtx): stash its NBT tints for the draw call (ItemColors,
     * MapColor) */
    if (ctx) render_item_tint_context(*(const ItemStack *const *)ctx);
    if (ctx && g_models_mod_item_stack && g_models_ready) {
        const ItemStack *st = *(const ItemStack *const *)ctx;
        const BakedModel *m = st ? g_models_mod_item_stack(st) : NULL;
        if (m) return m;
    }
    const BakedModel *base = models_get_item(item_id, damage);
    if (!base || !prop) return base;
    ItemFast *f = item_fast(item_id, damage);
    MBlock *m;
    if (f->has_ov) m = f->ov;
    else {
        const char *name = g_item_resolver ? g_item_resolver(item_id, damage) : default_item_resolver(item_id, damage);
        /* item_models.c's table names every vanilla item and nothing else, so a NULL here is either a vanilla item
         * with no model or a mod item. Asking the mod resolver second means no vanilla answer can change. */
        if (!name && g_mod_item_resolver) name = g_mod_item_resolver(item_id, damage);
        m = NULL;
        if (name && *name) {
            char norm[200], loc[220];
            norm_loc(name, norm, sizeof norm);
            snprintf(loc, sizeof loc, "item/%s", norm);
            m = model_get(loc);
        }
        f = item_fast(item_id, damage);   /* model_get may have loaded models, never dropped the caches: same entry */
        f->ov = m;
        f->has_ov = 1;
    }
    if (!m || m->override_count == 0) return base;
    for (int i = m->override_count - 1; i >= 0; i--) {
        const struct MOverride *o = &m->overrides[i];
        int ok = 1;
        for (int k = 0; k < o->npred && ok; k++) ok = prop(o->name[k], ctx) >= o->value[k];
        if (!ok) continue;
        const char *target = strncmp(o->model, "item/", 5) ? o->model : o->model + 5;
        const BakedModel *bm = bake_item_by_name(target);
        return bm ? bm : base;
    }
    return base;
}

const BakedModel *models_get_item(int item_id, int damage) {
    if (!g_models_ready) return NULL;
    if (g_models_mod_item) {
        const BakedModel *m = g_models_mod_item(item_id, damage);   /* a mod's own (ModelBakeEvent, sc.models) */
        if (m) return m;
    }
    ItemFast *f = item_fast(item_id, damage);
    if (f->has_base) return f->base;
    char key[32];
    snprintf(key, sizeof key, "%d:%d", item_id, damage);
    BakedModel *bm = strmap_get(&g_item_cache, key);
    if (!bm) {
        const char *name = g_item_resolver ? g_item_resolver(item_id, damage) : default_item_resolver(item_id, damage);
        if (!name && g_mod_item_resolver) name = g_mod_item_resolver(item_id, damage);
        bm = name && *name ? bake_item_by_name(name) : NULL;
        strmap_put(&g_item_cache, key, bm ? bm : &g_bake_null);
        if (!bm) bm = &g_bake_null;
    }
    f = item_fast(item_id, damage);
    f->base = bm == &g_bake_null ? NULL : bm;
    f->has_base = 1;
    return f->base;
}

/* ======================================================================== GL upload, mipmaps, animation */

#ifndef GL_TEXTURE_MAX_LEVEL
#define GL_TEXTURE_MAX_LEVEL 0x813D
#endif
#ifndef GL_TEXTURE_MIN_LOD
#define GL_TEXTURE_MIN_LOD 0x813A
#endif
#ifndef GL_TEXTURE_MAX_LOD
#define GL_TEXTURE_MAX_LOD 0x813B
#endif

/* The headless build has no opengl32.dll to ask and must not load one: <GL/gl.h> is src/headless/GL/gl.h there and
 * the calls below go straight to src/gl_null.c, like every other GL call in the tree. The terminal build
 * (SC_SOFTGL) has an opengl32.dll on the machine but no context in it - its GL is src/gl_soft.c, and resolving
 * these eight entry points from the system library instead would upload the atlas into nothing, leaving every
 * block untextured. Both builds therefore take the plain branch and call the GL they are linked against. */
#if defined(_WIN32) && !defined(SC_HEADLESS) && !defined(SC_SOFTGL)
/* Resolved from opengl32.dll at upload time so this file links without -lopengl32 (headless tests). */
static struct {
    int loaded;
    void (APIENTRY *GenTextures)(GLsizei, GLuint *);
    void (APIENTRY *DeleteTextures)(GLsizei, const GLuint *);
    void (APIENTRY *BindTexture)(GLenum, GLuint);
    void (APIENTRY *TexParameteri)(GLenum, GLenum, GLint);
    void (APIENTRY *TexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const GLvoid *);
    void (APIENTRY *TexSubImage2D)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const GLvoid *);
    void (APIENTRY *PixelStorei)(GLenum, GLint);
    void (APIENTRY *GetTexLevelParameteriv)(GLenum, GLint, GLenum, GLint *);
    void (APIENTRY *GetTexImage)(GLenum, GLint, GLenum, GLenum, GLvoid *);
} GLF;

static int gl_load(void) {
    if (GLF.loaded) return GLF.loaded > 0;
    HMODULE h = GetModuleHandleA("opengl32.dll");
    if (!h) h = LoadLibraryA("opengl32.dll");
    GLF.loaded = -1;
    if (!h) return 0;
    /* a function pointer copied into one of another type: ISO C has no conversion through void * for it */
#define GLSYM(field, name) { FARPROC p_ = GetProcAddress(h, name); memcpy(&GLF.field, &p_, sizeof p_); } if (!GLF.field) return 0
    GLSYM(GenTextures, "glGenTextures");
    GLSYM(DeleteTextures, "glDeleteTextures");
    GLSYM(BindTexture, "glBindTexture");
    GLSYM(TexParameteri, "glTexParameteri");
    GLSYM(TexImage2D, "glTexImage2D");
    GLSYM(TexSubImage2D, "glTexSubImage2D");
    GLSYM(PixelStorei, "glPixelStorei");
    GLSYM(GetTexLevelParameteriv, "glGetTexLevelParameteriv");
    GLSYM(GetTexImage, "glGetTexImage");
#undef GLSYM
    GLF.loaded = 1;
    return 1;
}
#define GLCALL(fn) GLF.fn
#else
static int gl_load(void) { return 1; }
#define GLCALL(fn) gl##fn
#endif

#ifndef GL_PROXY_TEXTURE_2D
#define GL_PROXY_TEXTURE_2D 0x8064
#endif

/* Minecraft.getGLMaximumTextureSize: the largest square RGBA level the driver will actually accept, found by
 * offering it to a proxy texture and halving until one sticks. GL_MAX_TEXTURE_SIZE alone can over-report.
 * Without a GL context (the headless tests) there is nothing to ask, so fall back to the 1.12.2 starting value. */
static int models_gl_max_texture_size(void) {
    if (!gl_load()) return 16384;
    for (int i = 16384; i > 0; i >>= 1) {
        GLCALL(TexImage2D)(GL_PROXY_TEXTURE_2D, 0, GL_RGBA, i, i, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        GLint w = 0;
        GLCALL(GetTexLevelParameteriv)(GL_PROXY_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &w);
        if (w) return i;
    }
    return 16384;
}

static float g_gamma[256];

/* blendColors' Math.pow(v, 0.45454545454545453), remembered for the exact double it was asked: pow is a function,
 * so a hit is the very value the call would return, bit for bit, whatever the C library's pow does in its last
 * place. The arguments are means of four entries of the 256-entry gamma table, and a texture's flat areas ask the
 * same ones over and over: over every block and item texture this halves the pow calls and takes the mipmaps from
 * 56 to 34 Mcycles (the manual, ch. 16; the level bytes compared equal). Only models_upload_atlas, on the main
 * thread, uses it. A slot holding ~0 (a NaN no mean can be) is empty. */
#define GAMMA_MEMO 4096
static struct { uint64_t key; double val; } g_gamma_memo[GAMMA_MEMO];

static double gamma_out(double v) {
    uint64_t k;
    memcpy(&k, &v, 8);
    unsigned slot = (unsigned)(((k ^ (k >> 31)) * 0x9E3779B97F4A7C15ull) >> 52);
    if (g_gamma_memo[slot].key == k) return g_gamma_memo[slot].val;
    double r = pow(v, 0.45454545454545453);
    g_gamma_memo[slot].key = k;
    g_gamma_memo[slot].val = r;
    return r;
}

static void gamma_init(void) {
    for (int n = 0; n < 256; n++) g_gamma[n] = (float)pow((double)((float)n / 255.0f), 2.2);
    for (int i = 0; i < GAMMA_MEMO; i++) g_gamma_memo[i].key = ~0ull;
}

/* TextureUtil.blendColors on RGBA byte pixels */
static void blend_colors(const uint8_t *p[4], int transparent, uint8_t *out) {
    if (transparent) {
        float fa = 0, fr = 0, fg = 0, fb = 0;
        for (int i = 0; i < 4; i++) {
            if (p[i][3] == 0) continue;
            fa += g_gamma[p[i][3]];
            fr += g_gamma[p[i][0]];
            fg += g_gamma[p[i][1]];
            fb += g_gamma[p[i][2]];
        }
        fa /= 4.0f; fr /= 4.0f; fg /= 4.0f; fb /= 4.0f;
        int a = (int)(gamma_out((double)fa) * 255.0);
        int r = (int)(gamma_out((double)fr) * 255.0);
        int g = (int)(gamma_out((double)fg) * 255.0);
        int b = (int)(gamma_out((double)fb) * 255.0);
        if (a < 96) a = 0;
        out[0] = (uint8_t)r; out[1] = (uint8_t)g; out[2] = (uint8_t)b; out[3] = (uint8_t)a;
        return;
    }
    for (int c = 0; c < 4; c++) {
        float f = g_gamma[p[0][c]], f2 = g_gamma[p[1][c]], f3 = g_gamma[p[2][c]], f4 = g_gamma[p[3][c]];
        float f5 = (float)gamma_out((double)(f + f2 + f3 + f4) * 0.25);
        out[c] = (uint8_t)(int)((double)f5 * 255.0);
    }
}

/* TextureUtil.generateMipmapData: levels[0] = lvl0 (not copied) */
static uint8_t **generate_mips(const uint8_t *lvl0, int w, int h, int levels) {
    uint8_t **out = xcalloc((size_t)levels + 1, sizeof(uint8_t *));
    out[0] = (uint8_t *)lvl0;
    if (levels <= 0) return out;
    /* vanilla only inspects the first (levels + 1) pixels here (it loops over the mip array length) */
    int transparent = 0;
    for (int i = 0; i < levels + 1 && i < w * h; i++) if (lvl0[i * 4 + 3] == 0) { transparent = 1; break; }
    for (int l = 1; l <= levels; l++) {
        int pw = w >> (l - 1), ph = h >> (l - 1);
        int n4 = w >> l;
        int n5 = n4 ? ((pw * ph) >> 2) / n4 : 0;
        const uint8_t *prev = out[l - 1];
        uint8_t *cur = xcalloc((size_t)((pw * ph) >> 2) + 1, 4);
        int n6 = n4 << 1;
        for (int i = 0; i < n4; i++)
            for (int j = 0; j < n5; j++) {
                int n7 = 2 * (i + j * n6);
                const uint8_t *p[4] = {prev + n7 * 4, prev + (n7 + 1) * 4, prev + (n7 + n6) * 4, prev + (n7 + 1 + n6) * 4};
                blend_colors(p, transparent, cur + (i + j * n4) * 4);
            }
        out[l] = cur;
    }
    return out;
}

uint8_t **models_generate_mips(const uint8_t *lvl0, int w, int h, int levels) {
    gamma_init();
    return generate_mips(lvl0, w, h, levels);
}

/* Vanilla's TextureUtil.uploadTextureSub hands the driver GL_BGRA with GL_UNSIGNED_INT_8_8_8_8_REV, where this
 * uploads GL_RGBA bytes. Uploading vanilla's way (with the swizzle our RGBA pixel data then needs, which vanilla
 * does not, since its pixels are already ARGB ints) was built and measured here: on the test GPU's driver it made no
 * difference at all to the animate phase of the tick, 3.42 against 3.44 ms, and the same for leaving the unpack
 * alignment at 4. The cost of updateAnimations is the hundred-odd glTexSubImage2D calls themselves, not the
 * format of any one of them, so the swizzle was taken out again rather than paid for nothing. The measurement is
 * in the manual, chapter "Performance".
 *
 * The tick's frames can instead go through a pixel buffer object (OpenGL 2.1 or ARB_pixel_buffer_object): every
 * level of every sprite that changes is copied into one buffer, and the same glTexSubImage2D calls, in the same
 * order and on the same tick, then name offsets into it rather than client memory - so the driver has the bytes
 * before the first call and does not have to take a copy of client memory at each one. The texels written are the
 * same bytes. Two buffers are used in turn, each orphaned (glBufferData with no data) before it is filled, so a
 * tick never writes into what the GPU may still be reading from the last one. "animpbo" (render_gl.h's switches:
 * SC_GLOFF=animpbo, or "glpath animpbo 0") goes back to the direct calls. */
#define SC_PIXEL_UNPACK_BUFFER 0x88EC
#define SC_STREAM_DRAW 0x88E0
typedef struct AnimUpload { int level, x, y, w, h; size_t off; } AnimUpload;
typedef void (APIENTRY *PFNAnimGenBuffers)(GLsizei, GLuint *);
typedef void (APIENTRY *PFNAnimBindBuffer)(GLenum, GLuint);
typedef void (APIENTRY *PFNAnimBufferData)(GLenum, ptrdiff_t, const void *, GLenum);
typedef void (APIENTRY *PFNAnimBufferSubData)(GLenum, ptrdiff_t, ptrdiff_t, const void *);
static struct {
    int ready, on;              /* ready: the entry points were looked for; on: the "animpbo" switch */
    PFNAnimGenBuffers gen;
    PFNAnimBindBuffer bind;
    PFNAnimBufferData data;
    PFNAnimBufferSubData sub;
    GLuint buf[2];
    int cur, collecting;        /* collecting: models_tick_animations_n is gathering this tick's levels */
    uint8_t *stage;
    size_t n, cap;
    AnimUpload *up;
    int nup, upcap;
} g_apbo;

static int anim_pbo_ready(void) {
    if (!g_apbo.ready) {
        g_apbo.ready = 1;
        g_apbo.on = 1;
        glx_register("animpbo", &g_apbo.on);
        const GlCaps *caps = gl_caps();
        int has = caps->version >= 21 || gl_has_extension("GL_ARB_pixel_buffer_object");
        /* GL 1.5's buffer objects (or the ARB names, which ARB_pixel_buffer_object is written against) */
        int core = caps->version >= 15;
        if (has && caps->vbo) {
            g_apbo.gen = (PFNAnimGenBuffers)(uintptr_t)gl_proc_checked(core, "glGenBuffers", 1, "glGenBuffersARB");
            g_apbo.bind = (PFNAnimBindBuffer)(uintptr_t)gl_proc_checked(core, "glBindBuffer", 1, "glBindBufferARB");
            g_apbo.data = (PFNAnimBufferData)(uintptr_t)gl_proc_checked(core, "glBufferData", 1, "glBufferDataARB");
            g_apbo.sub = (PFNAnimBufferSubData)(uintptr_t)gl_proc_checked(core, "glBufferSubData", 1, "glBufferSubDataARB");
        }
        if (g_apbo.gen && g_apbo.bind && g_apbo.data && g_apbo.sub) g_apbo.gen(2, g_apbo.buf);
        log_info("models: animated sprites uploaded %s",
                 g_apbo.buf[0] && g_apbo.on ? "through a pixel buffer object" : "from client memory");
    }
    return g_apbo.buf[0] && g_apbo.on;
}

/* One rectangle per mip level. The driver's cost is per glTexSubImage2D call (some 35 us each on the GPU driver of
 * the manual's measurements), not per byte, and a tick changes a hundred-odd sprite levels. So the client keeps a
 * copy of every GL level of the block atlas exactly as it was uploaded (models_upload_atlas: the bytes handed to
 * glTexImage2D, anaglyph colours included, from the UltraFPS skip down), writes a tick's sprite levels into that copy
 * instead of the driver, notes the rectangles it wrote per level, and at the end of the tick sends each level's
 * rectangles, merged into a few (aband_merge), with one glTexSubImage2D each (packed into the pixel buffer object
 * when there is one). Texels inside a rectangle that
 * no sprite changed are sent again with the bytes they already hold, so the texture after the flush is the one the
 * per-sprite calls leave, on the same tick - provided nothing else writes into the atlas texture, which nothing in
 * the engine does. A Forge mod could, with its own GL calls on the atlas (forge_ext.c tells models_atlas_foreign:
 * a texel upload, copy or mipmap generation with the atlas bound, or the atlas's GL name asked for, which is how a
 * framebuffer attachment or a copy names it); from then until the next atlas upload the per-sprite calls are used. The copy is kept up to date in either arm, so "glpath animband
 * 0|1" can flip mid-run. SC_ANIMBAND=0 keeps no copy (the per-sprite calls only); the low memory profile keeps none
 * either, and the balanced one none past 48 MB (a 512x resource pack's atlas). SC_ANIMCHECK=N reads every level
 * back after every Nth tick's flush (glGetTexImage) and compares it with the copy, in either arm. */
#define ABAND_MAXL 16
#define ABAND_RECTS 64              /* dirty rectangles kept per level (aband_put); past that they are merged */
typedef struct { int x0, y0, x1, y1; } ARect;
static struct {
    int ready, on, check;       /* on: the "animband" switch; check: SC_ANIMCHECK */
    int have, foreign, banding; /* have: the copy is the texture; banding: this tick's levels go to the copy only */
    int levels;                 /* GL levels 0 .. levels held */
    int w[ABAND_MAXL], h[ABAND_MAXL];
    uint8_t *px[ABAND_MAXL];
    ARect r[ABAND_MAXL][ABAND_RECTS];   /* the tick's dirty rectangles: each sprite level written, merged at the flush */
    int rn[ABAND_MAXL];
    size_t bytes;
    long long flushes, calls, check_levels, check_bad;
} g_aband;

static void aband_free(void) {
    for (int l = 0; l < ABAND_MAXL; l++) { free(g_aband.px[l]); g_aband.px[l] = NULL; }
    g_aband.have = 0;
    g_aband.bytes = 0;
}

static void aband_clear_rects(void) {
    for (int l = 0; l < ABAND_MAXL; l++) g_aband.rn[l] = 0;
}

/* The rectangles a level is sent as. One glTexSubImage2D costs the driver some tens of microseconds whatever its
 * size, and every texel sent costs the copy into the staging area, the buffer and the driver's upload: a tick's
 * hundred-odd sprite levels in one rectangle per level (the bounding box of 20-odd sprites scattered over the atlas,
 * some 400 x 270 texels at level 0) send thirty times the texels that changed. So two rectangles are merged into
 * their bounding box while that adds fewer than ABAND_MERGE texels that no sprite wrote (or they overlap), the
 * cheapest merge first: sprites side by side become one call, far-apart ones stay calls of their own, and the small
 * levels end as one. The texels sent are the copy's either way, so the texture after the flush is the same.
 * Measured per tick on the seed-1234 spawn: one box per level 590 us (5 calls, 550 kB), merged 430-490 (8 calls,
 * 280 kB), every sprite level on its own 2600 (98 calls, 31 kB). "animmerge" off (SC_GLOFF=animmerge) sends each level's bounding box, as before. */
#define ABAND_MERGE 12000
static int g_aband_merge = -1;

static long long arect_area(const ARect *a) { return (long long)(a->x1 - a->x0) * (long long)(a->y1 - a->y0); }

static ARect arect_union(const ARect *a, const ARect *b) {
    ARect u = *a;
    if (b->x0 < u.x0) u.x0 = b->x0;
    if (b->y0 < u.y0) u.y0 = b->y0;
    if (b->x1 > u.x1) u.x1 = b->x1;
    if (b->y1 > u.y1) u.y1 = b->y1;
    return u;
}

/* merge the level's rectangles while the cheapest merge adds fewer than `limit` unwritten texels (all of them with
 * a limit past the level's size) */
static void aband_merge(int l, long long limit) {
    ARect *r = g_aband.r[l];
    int n = g_aband.rn[l];
    while (n > 1) {
        int bi = -1, bj = -1;
        long long best = 0;
        for (int i = 0; i < n; i++)
            for (int j = i + 1; j < n; j++) {
                ARect u = arect_union(&r[i], &r[j]);
                long long d = arect_area(&u) - arect_area(&r[i]) - arect_area(&r[j]);
                if (bi < 0 || d < best) { best = d; bi = i; bj = j; }
            }
        if (best >= limit) break;
        r[bi] = arect_union(&r[bi], &r[bj]);
        r[bj] = r[--n];
    }
    g_aband.rn[l] = n;
}

/* a mod's own GL may have written into the block atlas texture: the per-sprite calls until the next upload */
void models_atlas_foreign(void) {
    if (g_aband.have && !g_aband.foreign)
        log_info("models: a mod's GL touched the block atlas; animated sprites per sprite until the next atlas upload");
    g_aband.foreign = 1;
}

/* models_upload_atlas: whether to keep a copy of `levels` + 1 GL levels of `total` bytes */
static int aband_begin(int levels, size_t total) {
    aband_free();
    g_aband.foreign = 0;
    if (!g_aband.ready) {
        g_aband.ready = 1;
        glx_register("animband", &g_aband.on);
        const char *e = getenv("SC_ANIMBAND");
        if (e && !strcmp(e, "0")) g_aband.on = -1;      /* no copy at all */
        const char *c = getenv("SC_ANIMCHECK");   /* every Nth tick (a read-back stalls the pipeline) */
        g_aband.check = c ? (atoi(c) > 0 ? atoi(c) : 1) : 0;
    }
    if (g_aband.on < 0 || levels >= ABAND_MAXL) return 0;
    int mp = memp_get();
    if (mp == MEMP_LOW || (mp == MEMP_BALANCED && total > (size_t)48 << 20)) return 0;
    g_aband.levels = levels;
    g_aband.bytes = total;
    return 1;
}

static void aband_keep(int l, int w, int h, const uint8_t *px) {
    size_t n = (size_t)w * (size_t)h * 4;
    g_aband.px[l] = xmalloc(n ? n : 4);
    memcpy(g_aband.px[l], px, n);
    g_aband.w[l] = w; g_aband.h[l] = h;
    if (l == g_aband.levels) { g_aband.have = 1; aband_clear_rects(); }
}

/* a sprite level into the copy (GL level l at x, y); a rectangle the per-sprite call would refuse (GL_INVALID_VALUE:
 * outside the level) is left out, as that call writes nothing */
static void aband_put(int l, int x, int y, int w, int h, const uint8_t *px) {
    if (l < 0 || l > g_aband.levels || x < 0 || y < 0 || x + w > g_aband.w[l] || y + h > g_aband.h[l]) return;
    for (int r = 0; r < h; r++)
        memcpy(g_aband.px[l] + ((size_t)(y + r) * (size_t)g_aband.w[l] + (size_t)x) * 4, px + (size_t)r * (size_t)w * 4,
               (size_t)w * 4);
    if (g_aband.rn[l] == ABAND_RECTS) aband_merge(l, (long long)1 << 62);   /* full: one bounding box */
    ARect *a = &g_aband.r[l][g_aband.rn[l]++];
    a->x0 = x; a->y0 = y; a->x1 = x + w; a->y1 = y + h;
}

static void stage_reserve(size_t bytes) {
    if (g_apbo.n + bytes > g_apbo.cap) {
        g_apbo.cap = (g_apbo.n + bytes) * 2;
        g_apbo.stage = xrealloc(g_apbo.stage, g_apbo.cap);
    }
}

/* the end of a tick: each level's merged rectangles, packed row after row into one staging area, one call each */
static void aband_flush(void) {
    int pbo = anim_pbo_ready();
    static size_t off[ABAND_MAXL][ABAND_RECTS];
    if (g_aband_merge < 0) glx_register("animmerge", &g_aband_merge);
    g_apbo.n = 0;
    for (int l = 0; l <= g_aband.levels; l++) {
        aband_merge(l, g_aband_merge ? ABAND_MERGE : (long long)1 << 62);
        for (int k = 0; k < g_aband.rn[l]; k++) {
            const ARect *a = &g_aband.r[l][k];
            int x0 = a->x0, y0 = a->y0, w = a->x1 - x0, h = a->y1 - y0;
            off[l][k] = g_apbo.n;
            size_t row = (size_t)w * 4;
            stage_reserve(row * (size_t)h);
            for (int r = 0; r < h; r++)
                memcpy(g_apbo.stage + g_apbo.n + row * (size_t)r,
                       g_aband.px[l] + ((size_t)(y0 + r) * (size_t)g_aband.w[l] + (size_t)x0) * 4, row);
            g_apbo.n += row * (size_t)h;
        }
    }
    if (g_apbo.n) {
        if (pbo) {
            GLuint b = g_apbo.buf[g_apbo.cur];
            g_apbo.cur ^= 1;
            g_apbo.bind(SC_PIXEL_UNPACK_BUFFER, b);
            g_apbo.data(SC_PIXEL_UNPACK_BUFFER, (ptrdiff_t)g_apbo.n, NULL, SC_STREAM_DRAW);   /* orphaned: no wait */
            g_apbo.sub(SC_PIXEL_UNPACK_BUFFER, 0, (ptrdiff_t)g_apbo.n, g_apbo.stage);
        }
        for (int l = 0; l <= g_aband.levels; l++)
            for (int k = 0; k < g_aband.rn[l]; k++) {
                const ARect *a = &g_aband.r[l][k];
                GLCALL(TexSubImage2D)(GL_TEXTURE_2D, l, a->x0, a->y0, a->x1 - a->x0, a->y1 - a->y0, GL_RGBA, GL_UNSIGNED_BYTE,
                                      pbo ? (const void *)off[l][k] : (const void *)(g_apbo.stage + off[l][k]));
                g_aband.calls++;
            }
        if (pbo) g_apbo.bind(SC_PIXEL_UNPACK_BUFFER, 0);
        if (!g_aband.flushes) log_info("models: animated sprites sent as rectangles of each mip level (a %.1f MB copy of the atlas)",
                                       g_aband.bytes / 1048576.0);
        g_aband.flushes++;
    }
    aband_clear_rects();
    g_apbo.n = 0;
}

/* SC_ANIMCHECK: the texture, every level, read back and compared with the copy */
static void aband_check(void) {
    static uint8_t *buf;
    static size_t cap;
    if (!g_aband.have || g_aband.foreign) return;
    for (int l = 0; l <= g_aband.levels; l++) {
        size_t n = (size_t)g_aband.w[l] * (size_t)g_aband.h[l] * 4;
        if (n > cap) { free(buf); buf = xmalloc(n); cap = n; }
        GLCALL(GetTexImage)(GL_TEXTURE_2D, l, GL_RGBA, GL_UNSIGNED_BYTE, buf);
        long long bad = 0;
        for (size_t i = 0; i < n; i += 4) bad += memcmp(buf + i, g_aband.px[l] + i, 4) != 0;
        g_aband.check_levels++;
        g_aband.check_bad += bad;
    }
    static int checks;
    if (++checks % 20 == 0)
        log_info("animcheck: %lld level read-backs (%s), %lld texels differ from the copy", g_aband.check_levels,
                 g_aband.on > 0 ? "rectangles" : "per sprite", g_aband.check_bad);
}

static void upload_frame_levels(const Sprite *s, uint8_t **levels, int nlev) {
    /* g_tex_skip: the CPU levels above the GPU's level 0 (UltraFPS "Textures"; 0 otherwise) */
    for (int l = g_tex_skip; l <= nlev; l++) {
        int w = s->w >> l, h = s->h >> l;
        if (w <= 0 || h <= 0) break;
        const uint8_t *px = tex_upload_pixels(levels[l], (size_t)w * (size_t)h);   /* anaglyph colours */
        if (g_aband.have) aband_put(l - g_tex_skip, s->x >> l, s->y >> l, w, h, px);
        if (g_aband.banding) continue;   /* sent with its level's rectangle (aband_flush) */
        if (g_apbo.collecting) {
            size_t bytes = (size_t)w * (size_t)h * 4;
            if (g_apbo.n + bytes > g_apbo.cap) {
                g_apbo.cap = (g_apbo.n + bytes) * 2;
                g_apbo.stage = xrealloc(g_apbo.stage, g_apbo.cap);
            }
            if (g_apbo.nup == g_apbo.upcap) {
                g_apbo.upcap = g_apbo.upcap ? g_apbo.upcap * 2 : 256;
                g_apbo.up = xrealloc(g_apbo.up, sizeof *g_apbo.up * (size_t)g_apbo.upcap);
            }
            memcpy(g_apbo.stage + g_apbo.n, px, bytes);
            AnimUpload *u = &g_apbo.up[g_apbo.nup++];
            u->level = l - g_tex_skip; u->x = s->x >> l; u->y = s->y >> l; u->w = w; u->h = h; u->off = g_apbo.n;
            g_apbo.n += bytes;
            continue;
        }
        GLCALL(TexSubImage2D)(GL_TEXTURE_2D, l - g_tex_skip, s->x >> l, s->y >> l, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    }
}

/* the levels gathered by upload_frame_levels, through the pixel buffer object, in the order they were gathered */
static void anim_pbo_flush(void) {
    g_apbo.collecting = 0;
    if (!g_apbo.nup) return;
    GLuint b = g_apbo.buf[g_apbo.cur];
    g_apbo.cur ^= 1;
    g_apbo.bind(SC_PIXEL_UNPACK_BUFFER, b);
    g_apbo.data(SC_PIXEL_UNPACK_BUFFER, (ptrdiff_t)g_apbo.n, NULL, SC_STREAM_DRAW);   /* orphaned: no wait */
    g_apbo.sub(SC_PIXEL_UNPACK_BUFFER, 0, (ptrdiff_t)g_apbo.n, g_apbo.stage);
    for (int i = 0; i < g_apbo.nup; i++) {
        const AnimUpload *u = &g_apbo.up[i];
        GLCALL(TexSubImage2D)(GL_TEXTURE_2D, u->level, u->x, u->y, u->w, u->h, GL_RGBA, GL_UNSIGNED_BYTE,
                              (const void *)u->off);
    }
    g_apbo.bind(SC_PIXEL_UNPACK_BUFFER, 0);   /* every other texture upload reads client memory */
    g_apbo.nup = 0;
    g_apbo.n = 0;
}

/* ITextureObject.setBlurMipmap(false, false) on the block atlas (renderWorldPass: the CUTOUT layer and the block
 * damage overlays): nearest filtering without mipmaps; restoreLastBlurMipmap puts the mipmapped filter back */
void models_atlas_no_mipmap(void) {
    if (!gl_load() || !g_block_atlas.gl_texture) return;
    GLCALL(BindTexture)(GL_TEXTURE_2D, g_block_atlas.gl_texture);
    GLCALL(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
}

void models_restore_atlas_filter(void) {
    if (!gl_load() || !g_block_atlas.gl_texture) return;
    GLCALL(BindTexture)(GL_TEXTURE_2D, g_block_atlas.gl_texture);
    GLCALL(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, g_block_atlas.mip_levels > 0 ? GL_NEAREST_MIPMAP_LINEAR : GL_NEAREST);
}

void models_upload_atlas(int mipmap_levels) {
    TextureAtlas *A = &g_block_atlas;
    if (!g_models_ready) return;
    /* The atlas bitmap is released at the end of this function, so an upload has to follow a stitch. Every caller
     * does; say so loudly rather than leaving the atlas black if one ever stops. */
    if (!A->pixels) { log_warn("models: atlas upload without a preceding models_init"); return; }
    if (!gl_load()) { log_warn("models: OpenGL not available for atlas upload"); return; }
    gamma_init();
    int levels = clampi(mipmap_levels, 0, A->mip_levels);
    /* UltraFPS "Textures" and "Atlas Limit": the texture the GPU holds starts `skip` levels down the mip chain - half,
     * a quarter, an eighth of the resolution in each direction - and the sprites' texture coordinates, which are
     * fractions of the atlas, stay what they are. skip is 0 when the mode is off. The chain is built on the CPU as
     * far as skip + the levels the slider asks for, and only the lower part is uploaded. */
    int skip = ultra_texture_skip();
    {
        int limit = ultra_atlas_limit(models_gl_max_texture_size());
        while (skip < A->mip_levels && ((A->width >> skip) > limit || (A->height >> skip) > limit)) skip++;
    }
    if (skip > A->mip_levels) skip = A->mip_levels;
    int gl_levels = levels + skip > A->mip_levels ? A->mip_levels - skip : levels;
    levels = skip + gl_levels;      /* the CPU's chain: levels 0 .. skip + gl_levels */
    g_tex_skip = skip;
    if (skip) log_info("models: UltraFPS atlas at 1/%d resolution (%dx%d), %d mip level(s)", 1 << skip, A->width >> skip,
                       A->height >> skip, gl_levels);
    /* free previous mip data */
    for (int i = 0; i < A->sprite_count; i++) {
        SpriteX *x = &g_spx[i];
        if (x->mips) {
            for (int f = 0; f < x->frame_count; f++) {
                if (!x->mips[f]) continue;
                for (int l = 1; l <= x->mip_levels; l++) free(x->mips[f][l]);
                free(x->mips[f]);
            }
            free(x->mips);
            x->mips = NULL;
        }
        if (x->interp) { for (int l = 0; l <= x->mip_levels; l++) free(x->interp[l]); free(x->interp); x->interp = NULL; }
    }
    /* level buffers */
    uint8_t **lv = xcalloc((size_t)levels + 1, sizeof(uint8_t *));
    lv[0] = A->pixels;
    for (int l = 1; l <= levels; l++) lv[l] = xcalloc((size_t)(A->width >> l) * (size_t)(A->height >> l), 4);
    for (int i = 0; i < A->sprite_count; i++) {
        SpriteX *x = &g_spx[i];
        if (!x->ok) continue;
        const Sprite *s = &A->sprites[i];
        int nf = x->animated ? x->frame_count : 1;
        x->mips = xcalloc((size_t)nf, sizeof(uint8_t **));
        x->mip_levels = levels;
        for (int f = 0; f < nf; f++) x->mips[f] = generate_mips(x->frames0[f], s->w, s->h, levels);
        for (int l = 1; l <= levels; l++) {
            int w = s->w >> l, h = s->h >> l;
            for (int y = 0; y < h; y++)
                memcpy(lv[l] + ((size_t)((s->y >> l) + y) * (size_t)(A->width >> l) + (size_t)(s->x >> l)) * 4,
                       x->mips[0][l] + (size_t)y * (size_t)w * 4, (size_t)w * 4);
        }
    }
    if (!A->gl_texture) {
        GLuint t = 0;
        GLCALL(GenTextures)(1, &t);
        A->gl_texture = t;
    }
    GLCALL(BindTexture)(GL_TEXTURE_2D, A->gl_texture);
    GLCALL(PixelStorei)(GL_UNPACK_ALIGNMENT, 1);
    GLCALL(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, gl_levels);
    GLCALL(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_MIN_LOD, 0);
    GLCALL(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_MAX_LOD, gl_levels);
    GLCALL(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, gl_levels > 0 ? GL_NEAREST_MIPMAP_LINEAR : GL_NEAREST);
    GLCALL(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    GLCALL(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    GLCALL(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    size_t band_bytes = 0;
    for (int l = 0; l <= gl_levels; l++) band_bytes += (size_t)(A->width >> (l + skip)) * (size_t)(A->height >> (l + skip)) * 4;
    int band = aband_begin(gl_levels, band_bytes);   /* the copy of the levels for the animated sprites */
    for (int l = 0; l <= gl_levels; l++) {  /* (skip is 0 outside UltraFPS: GL level l is the CPU's level l) */
        int lw = A->width >> (l + skip), lh = A->height >> (l + skip);
        const uint8_t *px = tex_upload_pixels(lv[l + skip], (size_t)lw * (size_t)lh);
        GLCALL(TexImage2D)(GL_TEXTURE_2D, l, GL_RGBA, lw, lh, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
        if (band) aband_keep(l, lw, lh, px);
    }
    /* OpenGL 1.1 has no GL_TEXTURE_MAX_LEVEL: a mipmapped texture is incomplete (and texturing silently
     * disabled) unless every level down to 1x1 exists. Fill the tail with box-filtered levels; on GL >= 1.2
     * MAX_LEVEL keeps sampling within vanilla's levels. */
    if (gl_levels > 0) {
        int pw = A->width >> levels, ph = A->height >> levels;
        uint8_t *prev = xmalloc((size_t)pw * (size_t)ph * 4);
        memcpy(prev, lv[levels], (size_t)pw * (size_t)ph * 4);
        for (int l = gl_levels + 1; pw > 1 || ph > 1; l++) {
            int nw = pw > 1 ? pw / 2 : 1, nh = ph > 1 ? ph / 2 : 1;
            uint8_t *next = xmalloc((size_t)nw * (size_t)nh * 4);
            for (int y = 0; y < nh; y++)
                for (int x = 0; x < nw; x++)
                    for (int c = 0; c < 4; c++) {
                        int sx = x * pw / nw, sy = y * ph / nh, sx1 = pw > 1 ? sx + 1 : sx, sy1 = ph > 1 ? sy + 1 : sy;
                        int sum = prev[((size_t)sy * pw + sx) * 4 + c] + prev[((size_t)sy * pw + sx1) * 4 + c] +
                                  prev[((size_t)sy1 * pw + sx) * 4 + c] + prev[((size_t)sy1 * pw + sx1) * 4 + c];
                        next[((size_t)y * nw + x) * 4 + c] = (uint8_t)(sum / 4);
                    }
            GLCALL(TexImage2D)(GL_TEXTURE_2D, l, GL_RGBA, nw, nh, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                               tex_upload_pixels(next, (size_t)nw * (size_t)nh));
            free(prev);
            prev = next;
            pw = nw; ph = nh;
        }
        free(prev);
    }
    for (int l = 1; l <= levels; l++) free(lv[l]);
    free(lv);
    g_uploaded_levels = gl_levels;

    /* ModelBakery.setupModelRegistry drops a sprite's pixel data once the atlas is built, and vanilla never keeps
     * a whole-atlas bitmap at all - it uploads sprite by sprite. Both matter at high resolution: with a 512x pack
     * the atlas is 8192x8192, so A->pixels alone is 256 MB and the mip chains another 32 MB. Everything freed here
     * is rebuilt by models_init, which every caller of this function runs first.
     *
     * The level-0 frames (x->frames0) are NOT freed: ItemModelGenerator reads them to extrude an item model, and
     * item models are baked lazily, long after the atlas is uploaded. */
    for (int i = 0; i < A->sprite_count; i++) {
        SpriteX *x = &g_spx[i];
        if (!x->ok || x->animated || !x->mips) continue;   /* an animated sprite re-uploads from its mips each tick */
        for (int l = 1; l <= x->mip_levels; l++) free(x->mips[0][l]);   /* mips[0][0] aliases frames0[0] */
        free(x->mips[0]);
        free(x->mips);
        x->mips = NULL;
        x->mip_levels = 0;
    }
    free(A->pixels);
    A->pixels = NULL;
}

static int interpolate_color(double d, int a, int b) { return (int)(d * (double)a + (1.0 - d) * (double)b); }

/* TextureMap.updateAnimations n times over, as n client ticks run it; each sprite's frame goes up once, the last one
 * those ticks would have uploaded (what the atlas holds afterwards is the same). A frame that ran several ticks - a
 * slow one - pays for the GL uploads once (game.c runs them after the frame's ticks). */
void models_tick_animations_n(int n) {
    TextureAtlas *A = &g_block_atlas;
    if (!g_models_ready || n <= 0) return;
    /* SC_NO_ANIM freezes every animated sprite on its first frame. It exists for screenshot comparisons: water,
     * lava, fire and the portal advance with the tick, which is wall-clock paced, so the same scripted frame of
     * two runs catches them at different phases and tens of thousands of pixels differ between two runs of one
     * binary. With it set the only thing left moving is what the comparison is about. */
    static int frozen = -1;
    if (frozen < 0) frozen = getenv("SC_NO_ANIM") != NULL;
    if (frozen) return;
    if (!UF_ON(animated_textures)) return;   /* UltraFPS "Animated Textures: OFF": the frames shown now stay */
    int gl = A->gl_texture && g_uploaded_levels >= 0 && gl_load();
    if (gl) GLCALL(BindTexture)(GL_TEXTURE_2D, A->gl_texture);
    /* one rectangle per level (aband_flush), or the per-sprite calls gathered and sent by anim_pbo_flush */
    g_aband.banding = gl && g_aband.have && g_aband.on > 0 && !g_aband.foreign;
    g_apbo.collecting = gl && !g_aband.banding && anim_pbo_ready();
    for (int i = 0; i < A->sprite_count; i++) {
        SpriteX *x = &g_spx[i];
        Sprite *s = &A->sprites[i];
        if (!x->ok || !x->animated || s->anim_len <= 0) continue;
        int up = 0, frame = 0, n2 = 0;     /* the last upload of the n ticks: 1 a frame, 2 frame and n2 interpolated */
        double d = 0.0;
        for (int t = 0; t < n; t++) {
            s->anim_tick++;
            if (s->anim_tick >= s->frame_time[s->anim_index]) {
                int f = s->frame_order[s->anim_index];
                s->anim_index = (s->anim_index + 1) % s->anim_len;
                s->anim_tick = 0;
                int n3 = s->frame_order[s->anim_index];
                if (f != n3 && n3 >= 0 && n3 < x->frame_count) { up = 1; frame = n3; }
            } else if (s->interpolate) {
                int n3 = s->frame_order[s->anim_index];
                int nx = s->frame_order[(s->anim_index + 1) % s->anim_len];
                if (n3 == nx || nx < 0 || nx >= x->frame_count || n3 < 0 || n3 >= x->frame_count) continue;
                up = 2; frame = n3; n2 = nx;
                d = 1.0 - (double)s->anim_tick / (double)s->frame_time[s->anim_index];
            }
        }
        if (!up || !gl || !x->mips) continue;
        if (up == 1) { upload_frame_levels(s, x->mips[frame], x->mip_levels); continue; }
        if (!x->interp) x->interp = xcalloc((size_t)x->mip_levels + 1, sizeof(uint8_t *));
        for (int l = 0; l <= x->mip_levels; l++) {
            int npx = (s->w >> l) * (s->h >> l);
            if (!x->interp[l]) x->interp[l] = xcalloc((size_t)npx + 1, 4);
            const uint8_t *a = x->mips[frame][l], *b = x->mips[n2][l];
            uint8_t *o = x->interp[l];
            for (int p = 0; p < npx; p++) {
                o[p * 4 + 0] = (uint8_t)interpolate_color(d, a[p * 4 + 0], b[p * 4 + 0]);
                o[p * 4 + 1] = (uint8_t)interpolate_color(d, a[p * 4 + 1], b[p * 4 + 1]);
                o[p * 4 + 2] = (uint8_t)interpolate_color(d, a[p * 4 + 2], b[p * 4 + 2]);
                o[p * 4 + 3] = a[p * 4 + 3];
            }
        }
        upload_frame_levels(s, x->interp, x->mip_levels);
    }
    if (g_aband.banding) aband_flush();
    else {
        if (g_apbo.collecting) anim_pbo_flush();
        aband_clear_rects();   /* the per-sprite calls sent this tick's levels; the copy has them too */
    }
    g_aband.banding = 0;
    static int check_tick;
    if (gl && g_aband.check && ++check_tick % g_aband.check == 0) aband_check();
}

/* ======================================================================== shutdown */

static int free_model_cb(const char *key, void *val) { (void)key; mblock_free(val); return 0; }

void models_shutdown(void) {
    TextureAtlas *A = &g_block_atlas;
    aband_free();
    if (A->gl_texture && gl_load()) {
        GLuint t = A->gl_texture;
        GLCALL(DeleteTextures)(1, &t);
    }
    for (int id = 0; id < 4096; id++) {
        if (!g_states[id]) continue;
        int n = BLOCKS[id] ? BLOCKS[id]->state_count : 0;
        for (int si = 0; si < n; si++) free(g_states[id][si].parts);
        free(g_states[id]);
        g_states[id] = NULL;
    }
    /* baked models (dedupe: bake cache + item cache) */
    for (uint32_t i = 0; i < g_bake_cache.cap; i++) {
        BakedModel *bm = g_bake_cache.keys[i] ? g_bake_cache.vals[i] : NULL;
        if (bm && bm != &g_bake_null) { free(bm->quads); free(bm); }
    }
    for (uint32_t i = 0; i < g_item_name_cache.cap; i++) {
        BakedModel *bm = g_item_name_cache.keys[i] ? g_item_name_cache.vals[i] : NULL;
        if (!bm || bm == g_missing_item) continue;
        int shared = 0;   /* item models that came from the bake cache are already freed */
        for (uint32_t k = 0; k < g_bake_cache.cap && !shared; k++)
            if (g_bake_cache.keys[k] && g_bake_cache.vals[k] == bm) shared = 1;
        if (!shared) { free(bm->quads); free(bm); }
    }
    strmap_free(&g_bake_cache);
    strmap_free(&g_item_name_cache);
    item_cache_drop();
    g_missing_item = NULL;
    /* variant sets live inside definitions */
    for (uint32_t i = 0; i < g_defs.cap; i++) {
        BDef *d = g_defs.keys[i] ? g_defs.vals[i] : NULL;
        if (!d || d == &g_def_failed) continue;
        for (int k = 0; k < d->count; k++)
            if (d->lists[k].baked) { free(d->lists[k].baked->models); free(d->lists[k].baked->weights); free(d->lists[k].baked); }
        for (int k = 0; k < d->nsel; k++)
            if (d->sel[k].list.baked) { free(d->sel[k].list.baked->models); free(d->sel[k].list.baked->weights); free(d->sel[k].list.baked); }
        def_free(d);
    }
    strmap_free(&g_defs);
    if (g_missing_set) { free(g_missing_set->models); free(g_missing_set->weights); free(g_missing_set); g_missing_set = NULL; }
    vlist_free(&g_missing_vlist);
    memset(&g_missing_vlist, 0, sizeof g_missing_vlist);
    for (uint32_t i = 0; i < g_models.cap; i++)
        if (g_models.keys[i]) free_model_cb(g_models.keys[i], g_models.vals[i]);
    strmap_free(&g_models);
    for (int i = 0; i < A->sprite_count; i++) {
        SpriteX *x = &g_spx[i];
        Sprite *s = &A->sprites[i];
        if (x->mips) {
            for (int f = 0; f < x->frame_count; f++) {
                if (!x->mips[f]) continue;
                for (int l = 1; l <= x->mip_levels; l++) free(x->mips[f][l]);
                free(x->mips[f]);
            }
            free(x->mips);
        }
        if (x->interp) { for (int l = 0; l <= x->mip_levels; l++) free(x->interp[l]); free(x->interp); }
        for (int f = 0; f < x->frame_count; f++) if (x->frames0) free(x->frames0[f]);
        free(x->frames0);
        free(x->img);
        json_free(x->anim);
        free(s->frames); free(s->frame_order); free(s->frame_time);
    }
    free(A->sprites);
    free(g_spx);
    g_spx = NULL;
    g_sprite_cap = 0;
    free(A->pixels);
    memset(A, 0, sizeof *A);
    strmap_free(&g_sprite_index);
    g_missing_sprite = -1;
    g_uploaded_levels = -1;
    g_baked_models = g_baked_quads = g_variant_sets = 0;
    g_models_ready = 0;
}
