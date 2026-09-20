/* structure_block.c - net.minecraft.tileentity.TileEntityStructure (usedBy, createdBy, save, load, detectSize,
 * unloadStructure, the redstone trigger of BlockStructure.neighborChanged) and the TemplateManager they go through:
 * templates are cached in memory by path, read from <world>/structures/<path>.nbt or the jar's
 * assets/<namespace>/structures/<path>.nbt, and written (gzip) to <world>/structures/<path>.nbt.
 *
 * The tile entity is the "minecraft:structure_block" compound in the chunk's tile entity list (tileentity.c); the
 * structure editor (gui_command.c) writes the same fields and calls g_structure_block_action, which is installed here
 * by structure_block_install (blocks_terrain.c registration). Placing a loaded template uses the worldgen template
 * code (gen_template_place_nbt). */
#include "entity_internal.h"
#include "assets.h"
#include "gen.h"
#include "datafix.h"
#include <ctype.h>
#include <time.h>

Nbt *tile_get(World *w, int x, int y, int z);                 /* tileentity.c */
Nbt *tile_get_or_create(World *w, int x, int y, int z);
void world_update_comparator_output(World *w, int x, int y, int z, const Block *b);   /* world.c */
static void template_notify_pass(World *w, const Nbt *root, int x, int y, int z, int mirror, int rotation, int ignore_entities);
extern int (*g_structure_block_action)(World *w, int x, int y, int z, int action);   /* gui_command.c (gui.h) */
int player_can_use_command_block(Entity *player);             /* glue.c */
void player_open_container(Entity *player, World *w, int x, int y, int z, int gui_kind);   /* glue.c */

enum { SM_SAVE, SM_LOAD, SM_CORNER, SM_DATA };
enum { ID_STRUCTURE_VOID_ = 217, ID_STRUCTURE_BLOCK_ = 255 };
enum { GUI_STRUCTURE_BLOCK = 31 };

/* ================================================================== TileEntityStructure fields */
typedef struct {
    char name[256], author[256];
    int pos[3], size[3];
    int mirror, rotation, mode;
    int ignore_entities, powered;
    float integrity;
    int64_t seed;
} StructTile;

static int name_index(const char *const *names, int n, const char *v, int def) {
    for (int i = 0; i < n; i++) if (!strcmp(names[i], v)) return i;
    return def;
}
static const char *const MODE_NAMES[4] = {"SAVE", "LOAD", "CORNER", "DATA"};
static const char *const ROT_NAMES[4] = {"NONE", "CLOCKWISE_90", "CLOCKWISE_180", "COUNTERCLOCKWISE_90"};
static const char *const MIRROR_NAMES[3] = {"NONE", "LEFT_RIGHT", "FRONT_BACK"};

static int clampi_(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* readFromNBT. A new tile entity's compound carries the constructor defaults (position 0,1,0, mode DATA,
 * ignoreEntities true, integrity 1; tileentity.c writes them), so absent keys read as vanilla reads them: 0 / false,
 * mode DATA, integrity 1. No tile entity at all is the constructor state. */
static void st_read(const Nbt *t, StructTile *st) {
    memset(st, 0, sizeof *st);
    st->mode = SM_DATA;
    st->integrity = 1.0f;
    if (!t) { st->pos[1] = 1; st->ignore_entities = 1; return; }
    snprintf(st->name, sizeof st->name, "%s", nbt_string(t, "name", ""));
    snprintf(st->author, sizeof st->author, "%s", nbt_string(t, "author", ""));
    st->pos[0] = clampi_((int)nbt_int(t, "posX", 0), -32, 32);
    st->pos[1] = clampi_((int)nbt_int(t, "posY", 0), -32, 32);
    st->pos[2] = clampi_((int)nbt_int(t, "posZ", 0), -32, 32);
    st->size[0] = clampi_((int)nbt_int(t, "sizeX", 0), 0, 32);
    st->size[1] = clampi_((int)nbt_int(t, "sizeY", 0), 0, 32);
    st->size[2] = clampi_((int)nbt_int(t, "sizeZ", 0), 0, 32);
    st->rotation = name_index(ROT_NAMES, 4, nbt_string(t, "rotation", ""), 0);
    st->mirror = name_index(MIRROR_NAMES, 3, nbt_string(t, "mirror", ""), 0);
    if (nbt_has(t, "mode")) st->mode = name_index(MODE_NAMES, 4, nbt_string(t, "mode", ""), SM_DATA);
    st->ignore_entities = nbt_int(t, "ignoreEntities", 0) != 0;
    st->powered = nbt_int(t, "powered", 0) != 0;
    if (nbt_has(t, "integrity")) st->integrity = (float)nbt_double(t, "integrity", 1.0);
    st->seed = nbt_int(t, "seed", 0);
}

static void mark_dirty(World *w, int x, int y, int z) {
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (c) c->is_modified = 1;
    BState s = world_get_state(w, x, y, z);
    if (w->on_block_change) w->on_block_change(w->listener_ctx, x, y, z, s, s, 3);   /* notifyBlockUpdate */
}

/* ================================================================== TemplateManager */
typedef struct { char path[256]; Nbt *root; } CachedTemplate;
static CachedTemplate *g_tpl;
static int g_tpl_count;
static char g_tpl_dir[1024];   /* the save the cache belongs to: SaveHandler holds one TemplateManager for all dimensions */

/* a World of another save directory has another SaveHandler, so another (empty) TemplateManager */
static void tpl_bind(World *w) {
    if (!strcmp(g_tpl_dir, w->dir)) return;
    for (int i = 0; i < g_tpl_count; i++) nbt_free(g_tpl[i].root);
    free(g_tpl);
    g_tpl = NULL;
    g_tpl_count = 0;
    snprintf(g_tpl_dir, sizeof g_tpl_dir, "%s", w->dir);
}

/* ResourceLocation: "ns:path" (namespace minecraft when absent), both lower-cased */
static void resource_location(const char *name, char *ns, size_t nn, char *path, size_t pn) {
    const char *colon = strchr(name, ':');
    if (colon && colon - name > 1) snprintf(ns, nn, "%.*s", (int)(colon - name), name);
    else snprintf(ns, nn, "minecraft");
    snprintf(path, pn, "%s", colon ? colon + 1 : name);
    for (char *p = ns; *p; p++) *p = (char)tolower((unsigned char)*p);
    for (char *p = path; *p; p++) *p = (char)tolower((unsigned char)*p);
}

static CachedTemplate *tpl_cached(const char *path) {
    for (int i = 0; i < g_tpl_count; i++) if (!strcmp(g_tpl[i].path, path)) return &g_tpl[i];
    return NULL;
}

static CachedTemplate *tpl_put(const char *path, Nbt *root) {
    CachedTemplate *c = tpl_cached(path);
    if (!c) {
        g_tpl = xrealloc(g_tpl, sizeof *g_tpl * (size_t)(g_tpl_count + 1));
        c = &g_tpl[g_tpl_count++];
        snprintf(c->path, sizeof c->path, "%s", path);
        c->root = NULL;
    }
    if (c->root != root) nbt_free(c->root);
    c->root = root;
    return c;
}

/* TemplateManager.get: cache, then readTemplate (the world's structures folder, falling back to the jar) */
static const Nbt *tpl_get(World *w, const char *name) {
    tpl_bind(w);
    char ns[128], path[256];
    resource_location(name, ns, sizeof ns, path, sizeof path);
    CachedTemplate *c = tpl_cached(path);
    if (c) return c->root;
    Nbt *root = NULL;
    if (w->dir[0]) {
        char file[1400];
        snprintf(file, sizeof file, "%s/structures/%s.nbt", w->dir, path);
        FILE *f = fopen(file, "rb");
        if (f) { fclose(f); root = nbt_load_gzip(file); if (!root) return NULL; }
    }
    if (!root) {
        char res[300];
        snprintf(res, sizeof res, "structures/%s.nbt", path);
        size_t len = 0, rawlen = 0;
        uint8_t *gz = assets_load(ns, res, &len);
        if (!gz) return NULL;
        uint8_t *raw = gzip_decompress(gz, len, &rawlen);
        free(gz);
        if (!raw) return NULL;
        root = nbt_parse(raw, rawlen);
        free(raw);
        if (!root) return NULL;
    }
    if (!nbt_has(root, "DataVersion")) nbt_set_int(root, TAG_INT, "DataVersion", 500);
    /* then template.read(fixer.process(FixTypes.STRUCTURE, nbt)); a fixer exception makes readTemplate fail */
    if (!datafix_process(DF_STRUCTURE, root)) { nbt_free(root); return NULL; }
    return tpl_put(path, root)->root;
}

/* NBTUtil.writeBlockState */
static Nbt *write_block_state(BState s) {
    const Block *b = bs_block(s);
    Nbt *t = nbt_new(TAG_COMPOUND, NULL);
    char name[160];
    snprintf(name, sizeof name, "minecraft:%s", b->name);
    nbt_set_string(t, "Name", name);
    if (b->prop_count > 0) {
        Nbt *props = nbt_new(TAG_COMPOUND, "Properties");
        for (int i = 0; i < b->prop_count; i++) nbt_set_string(props, b->props[i]->name, bs_value_name(s, b->props[i]));
        nbt_add(t, props);
    }
    return t;
}

static Nbt *int_list(const char *name, int a, int b, int c) {
    Nbt *l = nbt_list(name, TAG_INT);
    int v[3] = {a, b, c};
    for (int i = 0; i < 3; i++) { Nbt *n = nbt_new(TAG_INT, NULL); n->v.i = v[i]; nbt_add(l, n); }
    return l;
}

static int not_player(Entity *o, void *ctx) { (void)ctx; return o->kind != ENT_PLAYER; }

typedef struct { int x, y, z; BState s; Nbt *te; } TakenBlock;

/* Template.takeBlocksFromWorld + Template.writeToNBT. old = the template being overwritten (kept as is when the size
 * is not positive, like vanilla, apart from the author). */
static Nbt *take_blocks(World *w, const int start[3], const int size[3], int take_entities, const char *author, const Nbt *old) {
    if (size[0] < 1 || size[1] < 1 || size[2] < 1) {
        Nbt *t = old ? nbt_clone(old) : NULL;
        if (!t) {   /* new Template() */
            t = nbt_new(TAG_COMPOUND, "");
            nbt_add(t, nbt_list("palette", TAG_COMPOUND));
            nbt_add(t, nbt_list("blocks", TAG_COMPOUND));
            nbt_add(t, nbt_list("entities", TAG_COMPOUND));
            nbt_add(t, int_list("size", 0, 0, 0));
            nbt_set_int(t, TAG_INT, "DataVersion", 1343);
        }
        nbt_set_string(t, "author", author);
        return t;
    }
    int lo[3], hi[3];
    for (int i = 0; i < 3; i++) {
        int end = start[i] + size[i] - 1;
        lo[i] = start[i] < end ? start[i] : end;
        hi[i] = start[i] > end ? start[i] : end;
    }
    int n = size[0] * size[1] * size[2], nfull = 0, nte = 0, nrest = 0;
    TakenBlock *full = xcalloc((size_t)n, sizeof *full), *tes = xcalloc((size_t)n, sizeof *tes), *rest = xcalloc((size_t)n, sizeof *rest);
    for (int z = lo[2]; z <= hi[2]; z++)                /* BlockPos.getAllInBoxMutable: x fastest, then y, then z */
        for (int y = lo[1]; y <= hi[1]; y++)
            for (int x = lo[0]; x <= hi[0]; x++) {
                BState s = world_get_state(w, x, y, z);
                const Block *b = bs_block(s);
                if (b->id == ID_STRUCTURE_VOID_) continue;
                TakenBlock tb = {x - lo[0], y - lo[1], z - lo[2], s, NULL};
                Nbt *te = (b->flags & BF_HAS_TILE_ENTITY) ? tile_get_or_create(w, x, y, z) : tile_get(w, x, y, z);
                if (te) {
                    tb.te = nbt_clone(te);
                    free(tb.te->name); tb.te->name = xstrdup("nbt");
                    nbt_remove(tb.te, "x"); nbt_remove(tb.te, "y"); nbt_remove(tb.te, "z");
                    tes[nte++] = tb;
                } else if ((b->flags & BF_FULL_BLOCK) || b->cls->is_full_cube(b, s)) {
                    full[nfull++] = tb;
                } else {
                    rest[nrest++] = tb;
                }
            }
    BState *pal = xcalloc((size_t)n, sizeof *pal);
    int npal = 0;
    Nbt *blocks = nbt_list("blocks", TAG_COMPOUND);
    TakenBlock *lists[3] = {full, tes, rest};
    int counts[3] = {nfull, nte, nrest};
    for (int l = 0; l < 3; l++)
        for (int i = 0; i < counts[l]; i++) {
            TakenBlock *tb = &lists[l][i];
            int id = 0;
            while (id < npal && pal[id] != tb->s) id++;   /* BasicPalette.idFor */
            if (id == npal) pal[npal++] = tb->s;
            Nbt *c = nbt_new(TAG_COMPOUND, NULL);
            nbt_add(c, int_list("pos", tb->x, tb->y, tb->z));
            nbt_set_int(c, TAG_INT, "state", id);
            if (tb->te) nbt_add(c, tb->te);
            nbt_add(blocks, c);
        }
    Nbt *ents = nbt_list("entities", TAG_COMPOUND);
    if (take_entities) {
        Entity *list[256];
        AABB box = aabb(lo[0], lo[1], lo[2], hi[0] + 1, hi[1] + 1, hi[2] + 1);
        int ne = world_entities_in_aabb(w, NULL, box, not_player, NULL, list, 256);
        for (int i = 0; i < ne; i++) {
            Entity *e = list[i];
            double px = e->posX - lo[0], py = e->posY - lo[1], pz = e->posZ - lo[2];
            int bx = floor_i(px), by = floor_i(py), bz = floor_i(pz);
            if (entity_is_type(e, "painting")) {   /* EntityPainting.getHangingPosition */
                bx = entity_get_int(e, "hanging.x", 0) - lo[0];
                by = entity_get_int(e, "hanging.y", 0) - lo[1];
                bz = entity_get_int(e, "hanging.z", 0) - lo[2];
            }
            Nbt *c = nbt_new(TAG_COMPOUND, NULL);
            nbt_add(c, nbt_double_list("pos", px, py, pz));
            nbt_add(c, int_list("blockPos", bx, by, bz));
            Nbt *data = e->riding ? NULL : entity_to_nbt(e, "nbt");   /* writeToNBTOptional: riders write nothing */
            if (!data) data = nbt_new(TAG_COMPOUND, "nbt");
            nbt_add(c, data);
            nbt_add(ents, c);
        }
    }
    Nbt *palette = nbt_list("palette", TAG_COMPOUND);
    for (int i = 0; i < npal; i++) nbt_add(palette, write_block_state(pal[i]));
    Nbt *root = nbt_new(TAG_COMPOUND, "");
    nbt_add(root, palette);
    nbt_add(root, blocks);
    nbt_add(root, ents);
    nbt_add(root, int_list("size", size[0], size[1], size[2]));
    nbt_set_string(root, "author", author);
    nbt_set_int(root, TAG_INT, "DataVersion", 1343);
    free(full); free(tes); free(rest); free(pal);
    return root;
}

/* ================================================================== TileEntityStructure */
/* save(write): SAVE mode, server side, non-empty name. getTemplate + takeBlocksFromWorld(pos + position, size,
 * !ignoreEntities, STRUCTURE_VOID) + setAuthor, then TemplateManager.writeTemplate when write is set. */
static int st_save(World *w, int x, int y, int z, int write) {
    StructTile st;
    st_read(tile_get(w, x, y, z), &st);
    if (st.mode != SM_SAVE || w->is_remote || !st.name[0]) return 0;
    char ns[128], path[256];
    resource_location(st.name, ns, sizeof ns, path, sizeof path);
    const Nbt *old = tpl_get(w, st.name);   /* binds the cache to this save */
    int start[3] = {x + st.pos[0], y + st.pos[1], z + st.pos[2]};
    Nbt *root = take_blocks(w, start, st.size, !st.ignore_entities, st.author, old);
    tpl_put(path, root);
    if (!write) return 1;
    if (!w->dir[0] || w->read_only) return 0;
    char dir[1300], file[1600];
    snprintf(dir, sizeof dir, "%s/structures", w->dir);
    dir_create(dir);
    snprintf(file, sizeof file, "%s/%s.nbt", dir, path);   /* sub-folders of structures/ are not created (vanilla) */
    return nbt_save_gzip(file, root) ? 1 : 0;
}

/* load(place_only_if_same_size): LOAD mode, server side, non-empty name, template found. The template's author and
 * size are copied into the tile; with the flag set a size change only updates the tile ("load_prepare"). */
static int st_load(World *w, int x, int y, int z, int require_same_size) {
    Nbt *t = tile_get(w, x, y, z);
    StructTile st;
    st_read(t, &st);
    if (st.mode != SM_LOAD || w->is_remote || !st.name[0]) return 0;
    const Nbt *root = tpl_get(w, st.name);
    if (!root) return 0;
    t = tile_get_or_create(w, x, y, z);
    const char *author = nbt_string(root, "author", "?");
    if (author[0]) nbt_set_string(t, "author", author);
    const Nbt *size = nbt_get(root, "size");
    int sz[3] = {0, 0, 0};
    for (int i = 0; size && size->type == TAG_LIST && i < 3 && i < size->count; i++) sz[i] = (int)size->children[i]->v.i;
    int same = sz[0] == st.size[0] && sz[1] == st.size[1] && sz[2] == st.size[2];
    if (!same) {
        nbt_set_int(t, TAG_INT, "sizeX", sz[0]);
        nbt_set_int(t, TAG_INT, "sizeY", sz[1]);
        nbt_set_int(t, TAG_INT, "sizeZ", sz[2]);
        mark_dirty(w, x, y, z);
    }
    if (require_same_size && !same) return 0;
    int64_t seed = st.seed;
    if (st.integrity < 1.0f && seed == 0) seed = (int64_t)time(NULL) * 1000;   /* new Random(System.currentTimeMillis()) */
    gen_template_place_nbt(w, root, x + st.pos[0], y + st.pos[1], z + st.pos[2], st.mirror, st.rotation, st.ignore_entities,
                           st.integrity, seed);
    template_notify_pass(w, root, x + st.pos[0], y + st.pos[1], z + st.pos[2], st.mirror, st.rotation, st.ignore_entities);
    return 1;
}

/* Template.transformedBlockPos(pos, mirror, rotation) */
static void transformed_pos(int x, int y, int z, int mirror, int rotation, int out[3]) {
    int flag = 1;
    if (mirror == 1) z = -z;             /* LEFT_RIGHT */
    else if (mirror == 2) x = -x;        /* FRONT_BACK */
    else flag = 0;
    (void)flag;
    switch (rotation) {
    case 3: out[0] = z; out[1] = y; out[2] = -x; break;    /* COUNTERCLOCKWISE_90 */
    case 1: out[0] = -z; out[1] = y; out[2] = x; break;    /* CLOCKWISE_90 */
    case 2: out[0] = -x; out[1] = y; out[2] = -z; break;   /* CLOCKWISE_180 */
    default: out[0] = x; out[1] = y; out[2] = z; break;
    }
}

/* The second loop of Template.addBlocksToWorld, which the worldgen placement (gen_template_place_nbt) leaves out:
 * for every block of the template (also those the integrity roll skipped) notifyNeighborsRespectDebug(pos, block,
 * false) with the template's block, and TileEntity.markDirty (chunk modified, comparator update) where the block has
 * tile entity data and a tile entity now stands. Skipped when addBlocksToWorld returns early (no blocks and no
 * entities to place, or a size below 1). */
static void template_notify_pass(World *w, const Nbt *root, int x, int y, int z, int mirror, int rotation, int ignore_entities) {
    const Nbt *blocks = nbt_get(root, "blocks"), *palette = nbt_get(root, "palette"), *ents = nbt_get(root, "entities");
    const Nbt *size = nbt_get(root, "size");
    int nblocks = blocks && blocks->type == TAG_LIST ? blocks->count : 0;
    int nents = ents && ents->type == TAG_LIST ? ents->count : 0;
    int sz[3] = {0, 0, 0};
    for (int i = 0; size && size->type == TAG_LIST && i < 3 && i < size->count; i++) sz[i] = (int)size->children[i]->v.i;
    if ((nblocks == 0 && (ignore_entities || nents == 0)) || sz[0] < 1 || sz[1] < 1 || sz[2] < 1) return;
    for (int i = 0; i < nblocks; i++) {
        const Nbt *b = blocks->children[i];
        const Nbt *pos = nbt_get(b, "pos");
        if (!pos || pos->type != TAG_LIST || pos->count < 3) continue;
        int si = (int)nbt_int(b, "state", 0);
        const Nbt *ps = palette && palette->type == TAG_LIST && si >= 0 && si < palette->count ? palette->children[si] : NULL;
        const Block *blk = ps ? block_by_name(nbt_string(ps, "Name", "minecraft:air")) : NULL;   /* NBTUtil.readBlockState */
        if (!blk) blk = block_by_id(0);
        int p[3];
        transformed_pos((int)pos->children[0]->v.i, (int)pos->children[1]->v.i, (int)pos->children[2]->v.i, mirror, rotation, p);
        p[0] += x; p[1] += y; p[2] += z;
        world_notify_neighbors(w, p[0], p[1], p[2], blk, 0);
        if (nbt_get(b, "nbt") && tile_get(w, p[0], p[1], p[2])) {
            Chunk *c = world_get_chunk_if_loaded(w, p[0] >> 4, p[2] >> 4);
            if (c) c->is_modified = 1;
            const Block *here = bs_block(world_get_state(w, p[0], p[1], p[2]));
            if (here->id != 0) world_update_comparator_output(w, p[0], p[1], p[2], here);
        }
    }
}

/* isStructureLoadable */
static int st_loadable(World *w, int x, int y, int z) {
    StructTile st;
    st_read(tile_get(w, x, y, z), &st);
    return st.mode == SM_LOAD && !w->is_remote && tpl_get(w, st.name) != NULL;
}

/* detectSize: SAVE mode; the CORNER blocks with the same name within 80 blocks horizontally (all heights) span the box */
static int st_detect_size(World *w, int x, int y, int z) {
    StructTile st;
    st_read(tile_get(w, x, y, z), &st);
    if (st.mode != SM_SAVE) return 0;
    int n = 0, first = 1;
    int lo[3] = {x, y, z}, hi[3] = {x, y, z};
    for (int cz = z - 80; cz <= z + 80; cz++)          /* getAllInBoxMutable order: x, then y, then z */
        for (int cy = 0; cy <= 255; cy++)
            for (int cx = x - 80; cx <= x + 80; cx++) {
                if (BS_ID(world_get_state(w, cx, cy, cz)) != ID_STRUCTURE_BLOCK_) continue;
                Nbt *ct = tile_get(w, cx, cy, cz);
                if (!ct) continue;
                StructTile o;
                st_read(ct, &o);
                if (o.mode != SM_CORNER || strcmp(o.name, st.name)) continue;
                /* calculateEnclosingBoundingBox: starts at the first corner when there are several, at this block
                 * otherwise; the if / else-if chain grows each axis */
                if (first) { lo[0] = hi[0] = cx; lo[1] = hi[1] = cy; lo[2] = hi[2] = cz; first = 0; }
                int p[3] = {cx, cy, cz};
                for (int i = 0; i < 3; i++) {
                    if (p[i] < lo[i]) lo[i] = p[i];
                    else if (p[i] > hi[i]) hi[i] = p[i];
                }
                n++;
            }
    if (n < 1) return 0;
    if (n == 1) {   /* one corner: the box starts at the structure block itself */
        int c[3] = {lo[0], lo[1], lo[2]};
        lo[0] = hi[0] = x; lo[1] = hi[1] = y; lo[2] = hi[2] = z;
        for (int i = 0; i < 3; i++) {
            if (c[i] < lo[i]) lo[i] = c[i];
            else if (c[i] > hi[i]) hi[i] = c[i];
        }
    }
    if (!(hi[0] - lo[0] > 1 && hi[1] - lo[1] > 1 && hi[2] - lo[2] > 1)) return 0;
    Nbt *t = tile_get_or_create(w, x, y, z);
    nbt_set_int(t, TAG_INT, "posX", lo[0] - x + 1);
    nbt_set_int(t, TAG_INT, "posY", lo[1] - y + 1);
    nbt_set_int(t, TAG_INT, "posZ", lo[2] - z + 1);
    nbt_set_int(t, TAG_INT, "sizeX", hi[0] - lo[0] - 1);
    nbt_set_int(t, TAG_INT, "sizeY", hi[1] - lo[1] - 1);
    nbt_set_int(t, TAG_INT, "sizeZ", hi[2] - lo[2] - 1);
    mark_dirty(w, x, y, z);
    return 1;
}

/* NetHandlerPlayServer "MC|Struct" actions 2 (save), 3 (load), 4 (detect size), as g_structure_block_action */
static int structure_block_action(World *w, int x, int y, int z, int action) {
    if (!w || BS_ID(world_get_state(w, x, y, z)) != ID_STRUCTURE_BLOCK_) return 0;
    switch (action) {
    case 2: return st_save(w, x, y, z, 1);
    case 3: return !st_loadable(w, x, y, z) ? 0 : st_load(w, x, y, z, 1) ? 1 : -1;
    case 4: return st_detect_size(w, x, y, z);
    default: return 0;
    }
}

void structure_block_install(void) { g_structure_block_action = structure_block_action; }

/* BlockStructure.onBlockActivated -> TileEntityStructure.usedBy: needs canUseCommandBlock */
int structure_block_used_by(World *w, int x, int y, int z, Entity *player) {
    if (!player || !player_can_use_command_block(player) || !tile_get_or_create(w, x, y, z)) return 0;
    if (!w->is_remote) player_open_container(player, w, x, y, z, GUI_STRUCTURE_BLOCK);
    return 1;
}

/* BlockStructure.onBlockPlacedBy -> TileEntityStructure.createdBy: author = placer.getName() when not empty */
void structure_block_created_by(World *w, int x, int y, int z, Entity *placer) {
    if (w->is_remote || !placer) return;
    Nbt *t = tile_get_or_create(w, x, y, z);
    if (!t) return;
    char name[256];
    entity_display_name(placer, name, sizeof name);
    if (name[0]) nbt_set_string(t, "author", name);
}

/* BlockStructure.neighborChanged: a rising redstone edge triggers the mode (save / load without writing / waiting
 * for the size, CORNER drops the cached template, DATA nothing) */
void structure_block_neighbor_changed(World *w, int x, int y, int z) {
    if (w->is_remote) return;
    Nbt *t = tile_get(w, x, y, z);
    if (!t) return;
    int powered = world_is_block_powered(w, x, y, z), was = nbt_int(t, "powered", 0) != 0;
    if (powered && !was) {
        nbt_set_int(t, TAG_BYTE, "powered", 1);
        StructTile st;
        st_read(t, &st);
        switch (st.mode) {
        case SM_SAVE: st_save(w, x, y, z, 0); break;
        case SM_LOAD: st_load(w, x, y, z, 0); break;
        case SM_CORNER: {
            char ns[128], path[256];
            resource_location(st.name, ns, sizeof ns, path, sizeof path);
            tpl_bind(w);
            CachedTemplate *c = tpl_cached(path);
            if (c) { nbt_free(c->root); *c = g_tpl[--g_tpl_count]; }   /* TemplateManager.remove */
            break;
        }
        default: break;
        }
    } else if (!powered && was) {
        nbt_set_int(t, TAG_BYTE, "powered", 0);
    }
}
