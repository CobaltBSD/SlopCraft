/* mods_models.c - a mod's own textures and models (mods.h, "models"): Forge's TextureStitchEvent sprites and the
 * IBakedModels of ModelBakeEvent, and the Lua API's sc.models - anything a mod draws its blocks and items with that
 * is not a blockstate / model JSON the engine can read itself.
 *
 * SPRITES. Before the block atlas is stitched (model.c, models_init) the front ends name the sprites they need: by
 * name, loaded from textures/<path>.png like any other, or with their own pixels (a sprite a mod cuts out of a sheet
 * of its own, IC2's). After the stitch they read back where each one landed (models_find_sprite / models_sprite), which
 * is what their UVs are made of.
 *
 * BLOCKS. A block state's model is a list of baked quads (block-local positions, atlas UVs), given per block and
 * per state index - the front end's own numbering, Forge's BlockStateContainer.getValidStates order - with the
 * index each metadata value stands for. A block whose model follows more than its metadata (getActualState reading
 * its tile entity or its neighbours, an extended state) is "dynamic": its model is resolved per position on the game
 * thread (mods_models_touch, when its block, its tile entity or a neighbour changes, and when its chunk arrives),
 * and the chunk mesher, on its own threads, only reads what was resolved - under a lock.
 *
 * ITEMS. An item (and damage value) has one model the same way, with its display transforms. */
#include "mods.h"
#include "model.h"
#include "net.h"
#include "world.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- sprites ---------------------------------------------------------------------------------------------- */

typedef struct ModSprite { char name[128]; int w, h, frames, frametime; uint8_t *rgba; } ModSprite;
static ModSprite *g_sprites;
static int g_sprite_count, g_sprite_cap;

void mods_models_sprite(const char *name, int w, int h, int frames, int frametime, const uint8_t *rgba) {
    ModSprite *s;
    for (int i = 0; i < g_sprite_count; i++) {
        if (!strcmp(g_sprites[i].name, name)) {
            free(g_sprites[i].rgba);
            s = &g_sprites[i];
            goto fill;
        }
    }
    if (g_sprite_count == g_sprite_cap) {
        g_sprite_cap = g_sprite_cap ? g_sprite_cap * 2 : 64;
        g_sprites = xrealloc(g_sprites, sizeof *g_sprites * (size_t)g_sprite_cap);
    }
    s = &g_sprites[g_sprite_count++];
    snprintf(s->name, sizeof s->name, "%s", name);
fill:
    s->w = w; s->h = h; s->frames = frames > 0 ? frames : 1; s->frametime = frametime > 0 ? frametime : 1;
    s->rgba = NULL;
    if (rgba && w > 0 && h > 0) {
        size_t n = (size_t)w * (size_t)h * 4 * (size_t)s->frames;
        s->rgba = xmalloc(n);
        memcpy(s->rgba, rgba, n);
    }
}

int mods_models_sprite_count(void) { return g_sprite_count; }
const char *mods_models_sprite_name(int i) { return i >= 0 && i < g_sprite_count ? g_sprites[i].name : NULL; }

/* model.c's sprite loader asks here first: the pixels a mod gave for a sprite of this name (frames stacked
 * vertically), or 0 to load it from its png as usual */
static int mods_models_sprite_pixels(const char *name, int *w, int *h, int *frames, int *frametime, const uint8_t **rgba) {
    for (int i = 0; i < g_sprite_count; i++) {
        if (strcmp(g_sprites[i].name, name) || !g_sprites[i].rgba) continue;
        *w = g_sprites[i].w; *h = g_sprites[i].h; *frames = g_sprites[i].frames; *frametime = g_sprites[i].frametime;
        *rgba = g_sprites[i].rgba;
        return 1;
    }
    return 0;
}

/* ---- block and item models --------------------------------------------------------------------------------- */

typedef struct ModBlockModels {
    int count;
    BakedModel **models;       /* by state index; NULL = none */
    int16_t meta_index[16];    /* the state index each metadata value stands for, -1 = none */
    uint16_t dynamic;          /* a bit per metadata value whose model is resolved per position */
    uint8_t by_index;          /* [luaent] the models are the engine's state indices' (a Lua block's, whose actual
                                * states are past its metadata): the state a position has picks its model */
    uint16_t positional;       /* [luasys] a bit per metadata value whose colour handler reads the world: resolved per
                                * position for its tints (mods_models_block_positional) */
} ModBlockModels;

static ModBlockModels *g_blocks[4096];

static BakedModel *new_model(const float *q, int quads, int ao, int gui3d, int particle, const uint32_t *colors) {
    BakedModel *m = xcalloc(1, sizeof *m);
    m->quads = quads ? xcalloc((size_t)quads, sizeof(BakedQuad)) : NULL;
    m->quad_count = quads;
    m->ambient_occlusion = (uint8_t)ao;
    m->gui_3d = (uint8_t)gui3d;
    m->particle_sprite = (uint16_t)(particle >= 0 ? particle : 0);
    /* a quad: 12 position floats, 8 uv floats, then face, tint, shade, cull face, sprite */
    for (int i = 0; i < quads; i++) {
        const float *f = q + i * MODS_QUAD_FLOATS;
        BakedQuad *b = &m->quads[i];
        for (int v = 0; v < 4; v++) {
            b->pos[v][0] = f[v * 3]; b->pos[v][1] = f[v * 3 + 1]; b->pos[v][2] = f[v * 3 + 2];
            b->uv[v][0] = f[12 + v * 2]; b->uv[v][1] = f[12 + v * 2 + 1];
        }
        b->face = (Facing)(int)f[20];
        b->tint_index = (int8_t)(int)f[21];
        b->shade = (uint8_t)(int)f[22];
        b->cull_face = (int8_t)(int)f[23];
        b->sprite = (uint16_t)(int)f[24];
        /* [luasys] its vertex colours (UnpackedBakedQuad's COLOR element), when any is not white and opaque */
        for (int v = 0; colors && v < 4; v++) {
            b->color[v] = colors[i * 4 + v];
            if (b->color[v] != 0xFFFFFFFFu) b->has_color = 1;
        }
    }
    return m;
}

/* [luasys4] a model of a front end's own making (the universal bucket's per fluid), and its end: kept until the
 * graveyard is emptied, as a frame may still hold it */
BakedModel *mods_models_new(const float *quads, int quad_count, int ao, int gui3d, int particle) {
    return new_model(quads, quad_count, ao, gui3d, particle, NULL);
}
static void bury(BakedModel *m);
void mods_models_release(BakedModel *m) { bury(m); }

static void free_model(BakedModel *m) {
    if (!m) return;
    free(m->quads);
    free(m);
}

static ModBlockModels *block_models(int block_id, int create) {
    if (block_id <= 0 || block_id >= 4096) return NULL;
    if (!g_blocks[block_id] && create) {
        g_blocks[block_id] = xcalloc(1, sizeof(ModBlockModels));
        for (int i = 0; i < 16; i++) g_blocks[block_id]->meta_index[i] = -1;
    }
    return g_blocks[block_id];
}

void mods_models_block_state(int block_id, int index, const float *quads, int quad_count, int ao, int particle) {
    mods_models_block_state_c(block_id, index, quads, quad_count, ao, particle, NULL);
}

void mods_models_block_state_c(int block_id, int index, const float *quads, int quad_count, int ao, int particle,
                               const uint32_t *colors) {
    ModBlockModels *b = block_models(block_id, 1);
    if (!b || index < 0) return;
    if (index >= b->count) {
        b->models = xrealloc(b->models, sizeof(BakedModel *) * (size_t)(index + 1));
        for (int i = b->count; i <= index; i++) b->models[i] = NULL;
        b->count = index + 1;
    }
    free_model(b->models[index]);
    b->models[index] = new_model(quads, quad_count, ao, 0, particle, colors);
}

void mods_models_block_meta(int block_id, int meta, int index, int dynamic) {
    ModBlockModels *b = block_models(block_id, 1);
    if (!b || meta < 0 || meta > 15) return;
    b->meta_index[meta] = (int16_t)index;
    if (dynamic) b->dynamic |= (uint16_t)(1u << meta);
    else b->dynamic &= (uint16_t)~(1u << meta);
}

void mods_models_block_by_index(int block_id) {
    ModBlockModels *b = block_models(block_id, 1);
    if (b) b->by_index = 1;
}

int mods_models_has_block(int block_id) { return block_id > 0 && block_id < 4096 && g_blocks[block_id] != NULL; }

/* [luasys] a block whose colour handler reads the world (a Lua mod's IBlockColor at a position): every metadata value
 * is resolved per position on the client for its tints; a block with no models here keeps the model its blockstate
 * gives it (mods_models_for answers "not mine" for it) */
static int mods_block_color(BState s, World *w, int x, int y, int z, int tint);
extern int (*g_mods_block_color_hook)(BState s, World *w, int x, int y, int z, int tint);
static int g_any_positional;   /* some block's tints are resolved per position */
extern void (*g_chunks_section_build_hook)(World *w, int cx, int sy, int cz);   /* render_chunks.c */
void mods_models_block_positional(int block_id) {
    ModBlockModels *b = block_models(block_id, 1);
    if (b) b->positional = 0xFFFF;
    g_any_positional = 1;
    g_mods_block_color_hook = mods_block_color;   /* its tints are read per position even with none at bake time */
    g_chunks_section_build_hook = mods_models_section_rebuilt;   /* and asked again at every rebuild of its section */
}

/* per position, for the dynamic blocks of the world being drawn: an open-addressed table under one lock, since the
 * mesher threads read it while the game thread fills it */
typedef struct PosEntry { int x, y, z, used; BakedModel *m; int has_tint; int32_t tint[4]; } PosEntry;
static PosEntry *g_pos;
static int g_pos_cap, g_pos_count;
static NetMutex *g_pos_lock;
/* models replaced while a mesher may still hold them: freed when the world goes */
static BakedModel **g_graveyard;
static int g_graveyard_count, g_graveyard_cap;

static uint32_t pos_hash(int x, int y, int z) { return (uint32_t)x * 73856093u ^ (uint32_t)y * 19349663u ^ (uint32_t)z * 83492791u; }

static PosEntry *pos_find(int x, int y, int z, int create) {
    if (!g_pos_cap) {
        if (!create) return NULL;
        g_pos_cap = 1024;
        g_pos = xcalloc((size_t)g_pos_cap, sizeof *g_pos);
    }
    if (create && (g_pos_count + 1) * 2 > g_pos_cap) {
        PosEntry *old = g_pos;
        int oc = g_pos_cap;
        g_pos_cap *= 2;
        g_pos = xcalloc((size_t)g_pos_cap, sizeof *g_pos);
        g_pos_count = 0;
        for (int i = 0; i < oc; i++) {
            if (!old[i].used) continue;
            PosEntry *n = pos_find(old[i].x, old[i].y, old[i].z, 1);
            n->m = old[i].m;
            n->has_tint = old[i].has_tint;
            memcpy(n->tint, old[i].tint, sizeof n->tint);
        }
        free(old);
    }
    uint32_t h = pos_hash(x, y, z) & (uint32_t)(g_pos_cap - 1);
    for (;;) {
        PosEntry *e = &g_pos[h];
        if (!e->used) {
            if (!create) return NULL;
            e->used = 1; e->x = x; e->y = y; e->z = z; e->m = NULL; e->has_tint = 0;
            g_pos_count++;
            return e;
        }
        if (e->x == x && e->y == y && e->z == z) return e;
        h = (h + 1) & (uint32_t)(g_pos_cap - 1);
    }
}

static void bury(BakedModel *m) {
    if (!m) return;
    if (g_graveyard_count == g_graveyard_cap) {
        g_graveyard_cap = g_graveyard_cap ? g_graveyard_cap * 2 : 256;
        g_graveyard = xrealloc(g_graveyard, sizeof(BakedModel *) * (size_t)g_graveyard_cap);
    }
    g_graveyard[g_graveyard_count++] = m;
}

extern void (*g_chunks_world_released_hook)(void);   /* render_chunks.c */

void mods_models_position(int x, int y, int z, const float *quads, int quad_count, int ao, int particle) {
    mods_models_position_c(x, y, z, quads, quad_count, ao, particle, NULL);
}

void mods_models_position_c(int x, int y, int z, const float *quads, int quad_count, int ao, int particle,
                            const uint32_t *colors) {
    BakedModel *m = new_model(quads, quad_count, ao, 0, particle, colors);
    g_chunks_world_released_hook = mods_models_positions_clear;   /* the positions belong to the world being drawn */
    if (!g_pos_lock) g_pos_lock = net_mutex_new();
    net_mutex_lock(g_pos_lock);
    PosEntry *e = pos_find(x, y, z, 1);
    bury(e->m);
    e->m = m;
    net_mutex_unlock(g_pos_lock);
}

/* a colour handler's answers at a position (a painted cable reads its tile entity): tints 0..3, -1 = none */
void mods_models_position_tints(int x, int y, int z, const int32_t *tints) {
    g_chunks_world_released_hook = mods_models_positions_clear;
    if (!g_pos_lock) g_pos_lock = net_mutex_new();
    net_mutex_lock(g_pos_lock);
    PosEntry *e = pos_find(x, y, z, 1);
    e->has_tint = 1;
    memcpy(e->tint, tints, sizeof e->tint);
    net_mutex_unlock(g_pos_lock);
}

/* positions whose block's model is its state's own and whose colour handler alone follows the position (Twilight
 * Forest's leaves): the tints, and no model of their own - a model a dynamic block left there earlier is dropped,
 * so the state's own is drawn (mods_models_for) */
void mods_models_position_tints_only(int n, const int *xyz, const int32_t *tints) {
    if (n <= 0) return;
    g_chunks_world_released_hook = mods_models_positions_clear;
    if (!g_pos_lock) g_pos_lock = net_mutex_new();
    net_mutex_lock(g_pos_lock);
    for (int i = 0; i < n; i++) {
        PosEntry *e = pos_find(xyz[i * 3], xyz[i * 3 + 1], xyz[i * 3 + 2], 1);
        bury(e->m);
        e->m = NULL;
        e->has_tint = 1;
        memcpy(e->tint, tints + i * 4, sizeof e->tint);
    }
    net_mutex_unlock(g_pos_lock);
}

/* the world the positions belong to went away: everything resolved for it, and the models it outlived */
void mods_models_positions_clear(void) {
    if (g_pos_lock) net_mutex_lock(g_pos_lock);
    for (int i = 0; i < g_pos_cap; i++) if (g_pos[i].used) free_model(g_pos[i].m);
    free(g_pos);
    g_pos = NULL;
    g_pos_cap = g_pos_count = 0;
    for (int i = 0; i < g_graveyard_count; i++) free_model(g_graveyard[i]);
    g_graveyard_count = 0;
    if (g_pos_lock) net_mutex_unlock(g_pos_lock);
}

/* model.c: the model a mod gives a block state, at a position (NULL when the block's models are not a mod's) */
static const BakedModel *mods_models_for(uint32_t s, int x, int y, int z, int *handled) {
    int id = BS_ID(s), lid, meta;
    ModBlockModels *b = block_models(id, 0);
    *handled = 0;
    if (!b) return NULL;
    *handled = 1;
    meta = block_state_to_legacy(s, &lid) & 15;
    if ((b->dynamic >> meta & 1) && g_pos_lock) {
        const BakedModel *m = NULL;
        net_mutex_lock(g_pos_lock);
        PosEntry *e = pos_find(x, y, z, 0);
        if (e) m = e->m;
        net_mutex_unlock(g_pos_lock);
        if (m) return m;
    }
    if (!b->count && b->positional) { *handled = 0; return NULL; }   /* [luasys] only its tints are a mod's */
    int idx = b->by_index ? BS_INDEX(s) : b->meta_index[meta];
    return idx >= 0 && idx < b->count ? b->models[idx] : NULL;
}

/* ---- items ------------------------------------------------------------------------------------------------ */

typedef struct ModItemModel { int item, damage; BakedModel *m; } ModItemModel;
static ModItemModel *g_items;
static int g_item_count, g_item_cap;

void mods_models_item(int item_id, int damage, const float *quads, int quad_count, int gui3d, int particle,
                      const float *display, const uint8_t *has_display) {
    BakedModel *m = new_model(quads, quad_count, 0, gui3d, particle, NULL);
    if (display) memcpy(m->display, display, sizeof m->display);
    if (has_display) memcpy(m->has_display, has_display, sizeof m->has_display);
    for (int i = 0; i < g_item_count; i++) {
        if (g_items[i].item == item_id && g_items[i].damage == damage) {
            bury(g_items[i].m);
            g_items[i].m = m;
            return;
        }
    }
    if (g_item_count == g_item_cap) {
        g_item_cap = g_item_cap ? g_item_cap * 2 : 256;
        g_items = xrealloc(g_items, sizeof *g_items * (size_t)g_item_cap);
    }
    g_items[g_item_count].item = item_id;
    g_items[g_item_count].damage = damage;
    g_items[g_item_count++].m = m;
}

/* the item's model is builtin/entity (IBakedModel.isBuiltInRenderer): its TileEntityItemStackRenderer draws it */
void mods_models_item_builtin(int item_id, int damage) {
    for (int i = 0; i < g_item_count; i++)
        if (g_items[i].item == item_id && g_items[i].damage == damage) g_items[i].m->builtin = 1;
}

/* model.c: a mod's model for an item; an exact damage value first, then the item's damage 0 */
static const BakedModel *mods_models_item_for(int item_id, int damage) {
    const BakedModel *any = NULL;
    for (int i = 0; i < g_item_count; i++) {
        if (g_items[i].item != item_id) continue;
        if (g_items[i].damage == damage) return g_items[i].m;
        if (g_items[i].damage == 0) any = g_items[i].m;
    }
    return any;
}

/* ---- tints: a colour handler's answers per block state and per item damage, written at bake time on the game thread
 * and read by the chunk mesher (an int store each) ------------------------------------------------------------- */

#define MOD_TINTS 4
static int32_t *g_block_tints[4096];     /* [meta * MOD_TINTS + tint], -1 = none */
typedef struct ModItemTint { int item, damage; int32_t c[MOD_TINTS]; } ModItemTint;
static ModItemTint *g_item_tints;
static int g_item_tint_count, g_item_tint_cap;

extern int (*g_mods_block_color_hook)(BState s, World *w, int x, int y, int z, int tint);
extern int (*g_mods_item_color_hook)(int item_id, int damage, int tint);
extern uint8_t g_mods_block_color_owner[4096], g_mods_item_color_owner[32000];   /* render_colors.c */

static int mods_block_color(BState s, World *w, int x, int y, int z, int tint) {
    int id = 0, meta;
    if (tint < 0 || tint >= MOD_TINTS) return -1;
    if (w && w->is_remote && g_pos_lock && g_pos_count) {
        int found = 0, c = -1;
        net_mutex_lock(g_pos_lock);
        PosEntry *e = pos_find(x, y, z, 0);
        if (e && e->has_tint) { found = 1; c = e->tint[tint]; }
        net_mutex_unlock(g_pos_lock);
        if (found) return c;
    }
    meta = block_state_to_legacy(s, &id);
    if (id <= 0 || id >= 4096 || !g_block_tints[id]) return -1;
    return g_block_tints[id][(meta & 15) * MOD_TINTS + tint];
}

static int mods_item_color(int item_id, int damage, int tint) {
    int any = -1;
    if (tint < 0 || tint >= MOD_TINTS) return -1;
    for (int i = 0; i < g_item_tint_count; i++) {
        if (g_item_tints[i].item != item_id) continue;
        if (g_item_tints[i].damage == damage) return g_item_tints[i].c[tint];
        if (g_item_tints[i].damage == 0) any = g_item_tints[i].c[tint];
    }
    return any;
}

void mods_models_block_tint(int block_id, int meta, int tint, int color) {
    if (block_id <= 0 || block_id >= 4096 || meta < 0 || meta > 15 || tint < 0 || tint >= MOD_TINTS) return;
    if (!g_block_tints[block_id]) {
        int32_t *t = xmalloc(16 * MOD_TINTS * sizeof *t);
        for (int i = 0; i < 16 * MOD_TINTS; i++) t[i] = -1;
        g_block_tints[block_id] = t;
    }
    g_block_tints[block_id][meta * MOD_TINTS + tint] = color;
    g_mods_block_color_hook = mods_block_color;
}

/* BlockColors.registerBlockColorHandler / ItemColors.registerItemColorHandler (kind 0 a block, 1 an item): front end
 * `owner` (MODS_COLOR_LUA, MODS_COLOR_FORGE) has the handler of that block or item now - on one of vanilla's tinted
 * blocks or items too, whose own handler it replaces (render_colors.c) as Forge's map replaces it. The answers given
 * before (another front end's) go: the last registration wins, as in the map. */
void mods_models_color_handler(int kind, int id, int owner) {
    if (kind == 0) {
        if (id <= 0 || id >= 4096) return;
        if (g_block_tints[id]) for (int i = 0; i < 16 * MOD_TINTS; i++) g_block_tints[id][i] = -1;
        g_mods_block_color_owner[id] = (uint8_t)owner;
        g_mods_block_color_hook = mods_block_color;
    } else {
        if (id <= 0 || id >= 32000) return;
        for (int i = 0; i < g_item_tint_count; i++)
            if (g_item_tints[i].item == id) for (int t = 0; t < MOD_TINTS; t++) g_item_tints[i].c[t] = -1;
        g_mods_item_color_owner[id] = (uint8_t)owner;
        g_mods_item_color_hook = mods_item_color;
    }
}

/* a front end went (its mods closed): vanilla's handlers are back where its handlers were */
void mods_models_color_handlers_drop(int owner) {
    for (int i = 0; i < 4096; i++) if (g_mods_block_color_owner[i] == owner) g_mods_block_color_owner[i] = 0;
    for (int i = 0; i < 32000; i++) if (g_mods_item_color_owner[i] == owner) g_mods_item_color_owner[i] = 0;
}

void mods_models_item_tint(int item_id, int damage, int tint, int color) {
    ModItemTint *e = NULL;
    if (tint < 0 || tint >= MOD_TINTS) return;
    for (int i = 0; i < g_item_tint_count; i++)
        if (g_item_tints[i].item == item_id && g_item_tints[i].damage == damage) { e = &g_item_tints[i]; break; }
    if (!e) {
        if (g_item_tint_count == g_item_tint_cap) {
            g_item_tint_cap = g_item_tint_cap ? g_item_tint_cap * 2 : 64;
            g_item_tints = xrealloc(g_item_tints, sizeof *g_item_tints * (size_t)g_item_tint_cap);
        }
        e = &g_item_tints[g_item_tint_count++];
        e->item = item_id;
        e->damage = damage;
        for (int i = 0; i < MOD_TINTS; i++) e->c[i] = -1;
    }
    e->c[tint] = color;
    g_mods_item_color_hook = mods_item_color;
}

/* ---- the front ends' hooks ---------------------------------------------------------------------------------- */

ModModelHooks g_mods_model_hooks[8];
int g_mods_model_hook_count;

extern int (*g_models_mod_owns_block)(int block_id);

static int mods_owns_block(int block_id) {
    const ModBlockDef *d = mods_block_def(block_id);
    return d && d->java > 0;
}

/* model.c: the front ends' model of one stack, the first answer winning (ItemOverrideList.handleItemState) */
static const BakedModel *mods_models_item_stack(const ItemStack *st) {
    for (int i = 0; i < g_mods_model_hook_count; i++) {
        const BakedModel *m = g_mods_model_hooks[i].item_stack ? g_mods_model_hooks[i].item_stack(g_mods_model_hooks[i].ctx, st) : NULL;
        if (m) return m;
    }
    return NULL;
}

void mods_models_hooks(const ModModelHooks *h) {
    g_models_mod_owns_block = mods_owns_block;
    if (g_mods_model_hook_count < 8) g_mods_model_hooks[g_mods_model_hook_count++] = *h;
    if (h->item_stack) g_models_mod_item_stack = mods_models_item_stack;
    g_models_mod_before_atlas = mods_models_before_atlas;
    g_models_mod_after_atlas = mods_models_after_atlas;
    g_models_mod_bake = mods_models_bake;
    g_models_mod_state = mods_models_for;
    g_models_mod_item = mods_models_item_for;
    g_models_mod_sprite_pixels = mods_models_sprite_pixels;
    g_mods_models_touch_hook = mods_models_touch;
    g_mods_models_chunk_hook = mods_models_chunk;
}

void mods_models_before_atlas(void) {
    mods_event_models(0);   /* [luaevents] the Lua mods' TextureStitchEvent.Pre / .Post, ModelBakeEvent */
    for (int i = 0; i < g_mods_model_hook_count; i++) if (g_mods_model_hooks[i].sprites) g_mods_model_hooks[i].sprites(g_mods_model_hooks[i].ctx);
}

void mods_models_after_atlas(void) {
    mods_event_models(1);   /* [luaevents] the Lua mods' TextureStitchEvent.Pre / .Post, ModelBakeEvent */
    for (int i = 0; i < g_mods_model_hook_count; i++) if (g_mods_model_hooks[i].atlas) g_mods_model_hooks[i].atlas(g_mods_model_hooks[i].ctx);
}

void mods_models_bake(void) {
    mods_event_models(2);   /* [luaevents] the Lua mods' TextureStitchEvent.Pre / .Post, ModelBakeEvent */
    for (int i = 0; i < g_mods_model_hook_count; i++) if (g_mods_model_hooks[i].bake) g_mods_model_hooks[i].bake(g_mods_model_hooks[i].ctx);
}

/* The positions to resolve go to each front end in one call (resolve_many) where it has one: a chunk of Twilight
 * Forest holds a thousand-odd dynamic leaves, and one crossing into the JVM - with the bus lock taken - for each of
 * them was most of what a chunk's arrival cost the client's thread. */
typedef struct PosList { int *xyz; int n, cap; } PosList;

static void pos_list_add(PosList *l, int x, int y, int z) {
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 256;
        l->xyz = xrealloc(l->xyz, sizeof(int) * 3 * (size_t)l->cap);
    }
    l->xyz[l->n * 3] = x; l->xyz[l->n * 3 + 1] = y; l->xyz[l->n * 3 + 2] = z;
    l->n++;
}

static void resolve_list(World *w, const PosList *l) {
    for (int k = 0; k < g_mods_model_hook_count; k++) {
        const ModModelHooks *h = &g_mods_model_hooks[k];
        if (h->resolve_many) { if (l->n) h->resolve_many(h->ctx, w, l->xyz, l->n); continue; }
        if (!h->resolve) continue;
        for (int i = 0; i < l->n; i++) h->resolve(h->ctx, w, l->xyz[i * 3], l->xyz[i * 3 + 1], l->xyz[i * 3 + 2]);
    }
}

/* [luasys] RenderChunk.rebuildChunk: BlockModelRenderer asks every tinted block of the render chunk (16^3 section)
 * its IBlockColor, on Forge's chunk-render worker threads, at each rebuild whatever set it off - a block change
 * (markBlockRangeForRenderUpdate(x - 1 .. x + 1)), a light change (notifyLightSet, RenderGlobal.updateClouds' pass),
 * a renderer reload (F3+A, the resource packs, the settings), the chunk's arrival. A Lua handler cannot be entered
 * from the engine's mesher threads, so render_chunks.c calls this on the client's thread as it hands each section
 * to them (job_new, g_chunks_section_build_hook): the blocks whose colours are resolved per position are asked
 * there, every rebuild, and the build reads those answers - what Forge's workers would have been told. */
void mods_models_section_rebuilt(World *w, int cx, int sy, int cz) {
    static PosList l;   /* the client's thread only */
    if (!w || !w->is_remote || !g_any_positional || sy < 0 || sy >= CHUNK_SECTIONS) return;
    Chunk *c = world_get_chunk_if_loaded(w, cx, cz);
    ChunkSection *s = c ? c->sections[sy] : NULL;
    if (!s || !s->block_ref_count) return;
    l.n = 0;
    for (int i = 0; i < 4096; i++) {
        int id = s->blocks[i] >> 4;
        if (!id || id >= 4096 || !g_blocks[id] || !(g_blocks[id]->positional >> (s->blocks[i] & 15) & 1)) continue;
        pos_list_add(&l, cx * 16 + (i & 15), sy * 16 + (i >> 8), cz * 16 + ((i >> 4) & 15));
    }
    resolve_list(w, &l);
}

/* a block changed in the world being drawn, or its tile entity did: the dynamic blocks around it are resolved again
 * (the colours that follow the position are asked as the sections it marks are rebuilt: mods_models_section_rebuilt) */
void mods_models_touch(World *w, int x, int y, int z) {
    int xyz[27 * 3];
    PosList l = {xyz, 0, 27};   /* the 27 positions at most: never grown */
    if (!w || !w->is_remote) return;
    mods_blocks_touch(w, x, y, z);   /* [luaent] the actual states first: a dynamic model may read them */
    for (int dx = -1; dx <= 1; dx++)
        for (int dy = -1; dy <= 1; dy++)
            for (int dz = -1; dz <= 1; dz++) {
                int px = x + dx, py = y + dy, pz = z + dz, lid;
                if (py < 0 || py > 255) continue;
                uint32_t st = world_get_state(w, px, py, pz);
                ModBlockModels *b = block_models(BS_ID(st), 0);
                if (!b || !(b->dynamic >> (block_state_to_legacy(st, &lid) & 15) & 1)) continue;
                pos_list_add(&l, px, py, pz);
            }
    resolve_list(w, &l);
}

/* a chunk of the world being drawn arrived: resolve its dynamic blocks */
void mods_models_chunk(World *w, Chunk *c) {
    static PosList l;   /* the client's thread only */
    if (!w || !w->is_remote || !c) return;
    mods_blocks_chunk(w, c);   /* [luaent] the actual states of its blocks */
    l.n = 0;
    for (int sy = 0; sy < CHUNK_SECTIONS; sy++) {
        ChunkSection *s = c->sections[sy];
        if (!s || !s->block_ref_count) continue;
        for (int i = 0; i < 4096; i++) {
            int id = s->blocks[i] >> 4;
            if (!id || id >= 4096 || !g_blocks[id] || !(g_blocks[id]->dynamic >> (s->blocks[i] & 15) & 1)) continue;
            pos_list_add(&l, c->cx * 16 + (i & 15), sy * 16 + (i >> 8), c->cz * 16 + ((i >> 4) & 15));
        }
    }
    resolve_list(w, &l);
}
