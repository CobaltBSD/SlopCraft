/* mods.c - the mod loader, the event bus and the mod registries. See mods.h for the shape and the rules.
 *
 * What is in this file, in order:
 *
 *   1. the mod list       discovery of <gamedir>/mods, the mod.json manifest, dependency ordering
 *   2. file access        reading a file out of a mod, whether the mod is a directory or a .zip
 *   3. the asset layer    the loader assets.c consults last, and the blockstate / model JSON generated for a
 *                         mod that ships only a texture
 *   4. the registries     the queues the Lua API fills, and turning them into real Block and Item objects
 *   5. the event bus      listeners, priorities, cancellation, and the game-thread rule
 *   6. lifecycle          mods_init and friends, called from game.c, block.c, item.c and gui.c
 *
 * Nothing in here runs at all when <gamedir>/mods is missing or empty: mods_init returns before it creates a Lua
 * state, g_active stays 0, and every hook the engine calls returns on its first line.
 */
#include "mods.h"
#include "assets.h"
#include "block.h"
#include "blocks_internal.h"
#include "entity.h"
#include "entity_internal.h"
#include "gui.h"
#include "item.h"
#include "model.h"
#include "util.h"
#include "world.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <pthread.h>
#endif

#define MAX_MODS 64
#define MAX_DEPS 16
#define MAX_MOD_BLOCKS 256
#define MAX_MOD_ITEMS 256
#define MAX_MOD_ENTITIES 128
#define MAX_MOD_DIMENSIONS 16
#define MAX_MOD_GUIS 32

typedef struct Mod {
    char id[64];
    char name[128];
    char version[32];
    char description[256];
    char entry[128];              /* the Lua file, relative to the mod root */
    char path[1024];              /* the directory, or the .zip */
    Zip *zip;                     /* non-NULL for a .zip mod */
    char deps[MAX_DEPS][64];
    int dep_optional[MAX_DEPS];
    int dep_count;
    int loaded;
} Mod;

static Mod g_mods[MAX_MODS];
static int g_mod_count;

typedef struct { char id[64]; char reason[256]; } FailedMod;
static FailedMod g_failed[MAX_MODS];
static int g_failed_count;

static int g_active;              /* 1 once at least one mod has loaded */
static int g_disabled;            /* --no-mods */
static char g_jars[MAX_MODS][128]; /* Forge .jar files seen in the directory, for the summary and the mods screen */
static int g_jar_count;
static char g_mods_dir[1100];

int mods_jar_count(void) { return g_jar_count; }
const char *mods_jar_at(int i) { return (i >= 0 && i < g_jar_count) ? g_jars[i] : NULL; }

int mods_active(void) { return g_active; }
int mods_count(void) { return g_mod_count; }
const char *mods_id_at(int i) { return (i >= 0 && i < g_mod_count) ? g_mods[i].id : NULL; }
const char *mods_version_at(int i) { return (i >= 0 && i < g_mod_count) ? g_mods[i].version : NULL; }
const char *mods_name_at(int i) { return (i >= 0 && i < g_mod_count) ? g_mods[i].name : ""; }
const char *mods_desc_at(int i) { return (i >= 0 && i < g_mod_count) ? g_mods[i].description : ""; }
int mods_failed_count(void) { return g_failed_count; }
const char *mods_failed_at(int i, const char **reason) {
    if (i < 0 || i >= g_failed_count) return NULL;
    if (reason) *reason = g_failed[i].reason;
    return g_failed[i].id;
}

static void fail(const char *id, const char *fmt, ...) {
    va_list ap;
    if (g_failed_count >= MAX_MODS) return;
    snprintf(g_failed[g_failed_count].id, sizeof g_failed[0].id, "%s", id);
    va_start(ap, fmt);
    vsnprintf(g_failed[g_failed_count].reason, sizeof g_failed[0].reason, fmt, ap);
    va_end(ap);
    log_warn("mods: %s: %s", id, g_failed[g_failed_count].reason);
    g_failed_count++;
}

/* =========================================================================== 1. the mod list */

/* A mod id is what the rest of the game sees: a namespace, a path component and half a registry name, so it is
 * restricted to what all three can carry. Same rule as a ResourceLocation's namespace. */
static int valid_id(const char *s) {
    if (!s || !*s || strlen(s) >= 64) return 0;
    for (const char *p = s; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_')) return 0;
    return 1;
}

static Mod *mod_by_id(const char *id) {
    for (int i = 0; i < g_mod_count; i++)
        if (!strcmp(g_mods[i].id, id)) return &g_mods[i];
    return NULL;
}

/* the manifest: mod.json at the root of the directory or the zip */
static int read_manifest(Mod *m, const char *display) {
    size_t len = 0;
    uint8_t *txt;
    if (m->zip) txt = zip_read(m->zip, "mod.json", &len);
    else {
        char p[1200];
        snprintf(p, sizeof p, "%s/mod.json", m->path);
        txt = file_read(p, &len);
    }
    if (!txt) { fail(display, "no mod.json"); return 0; }
    JVal *j = json_parse((const char *)txt);
    free(txt);
    if (!j || j->type != J_OBJ) { fail(display, "mod.json is not a JSON object"); json_free(j); return 0; }

    const char *id = json_str(j, "id", NULL);
    if (!valid_id(id)) {
        fail(display, "mod.json has no usable \"id\" (lower-case letters, digits and _ only)");
        json_free(j);
        return 0;
    }
    snprintf(m->id, sizeof m->id, "%s", id);
    snprintf(m->name, sizeof m->name, "%s", json_str(j, "name", id));
    snprintf(m->version, sizeof m->version, "%s", json_str(j, "version", "0.0.0"));
    snprintf(m->description, sizeof m->description, "%s", json_str(j, "description", ""));
    snprintf(m->entry, sizeof m->entry, "%s", json_str(j, "entry", "init.lua"));
    if (strstr(m->entry, "..")) { fail(m->id, "\"entry\" may not contain .."); json_free(j); return 0; }

    JVal *deps = json_get(j, "dependencies");
    if (deps && deps->type == J_ARR) {
        for (int i = 0; i < deps->count && m->dep_count < MAX_DEPS; i++) {
            JVal *d = deps->items[i];
            if (!d || d->type != J_STR || !d->str) continue;
            /* "othermod" is required, "othermod?" is optional - the shortest spelling that covers both */
            const char *s = d->str;
            size_t n = strlen(s);
            int opt = n > 0 && s[n - 1] == '?';
            if (opt) n--;
            if (n == 0 || n >= 64) continue;
            memcpy(m->deps[m->dep_count], s, n);
            m->deps[m->dep_count][n] = 0;
            m->dep_optional[m->dep_count] = opt;
            m->dep_count++;
        }
    }
    json_free(j);
    return 1;
}

/* File.listFiles over <gamedir>/mods: a directory holding mod.json, or a .zip - and, so that the loader can say
 * something about them rather than ignoring them silently, the .jar files that belong to the Forge layer. */
typedef struct { char name[256]; int folder; int jar; } ModFile;

static int has_ext(const char *name, const char *ext) {
    size_t l = strlen(name), e = strlen(ext);
    return l > e && !strcmp(name + l - e, ext);
}

static int list_mod_files(const char *dir, ModFile *out, int max) {
    int n = 0;
#ifdef _WIN32
    char pattern[1300];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    snprintf(pattern, sizeof pattern, "%s\\*", dir);
    h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..") || n >= max) continue;
        int is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        int is_jar = !is_dir && has_ext(fd.cFileName, ".jar");
        if (!is_dir && !is_jar && !has_ext(fd.cFileName, ".zip")) continue;
        snprintf(out[n].name, sizeof out[n].name, "%s", fd.cFileName);
        out[n].jar = is_jar;
        out[n++].folder = is_dir;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(dir);
    struct dirent *e;
    if (!d) return 0;
    while ((e = readdir(d)) && n < max) {
        struct stat st;
        char full[1400];
        int is_dir, is_jar;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        snprintf(full, sizeof full, "%s/%s", dir, e->d_name);
        if (stat(full, &st) != 0) continue;
        is_dir = S_ISDIR(st.st_mode) != 0;
        is_jar = !is_dir && S_ISREG(st.st_mode) && has_ext(e->d_name, ".jar");
        if (!is_dir && !is_jar && !(S_ISREG(st.st_mode) && has_ext(e->d_name, ".zip"))) continue;
        snprintf(out[n].name, sizeof out[n].name, "%s", e->d_name);
        out[n].jar = is_jar;
        out[n++].folder = is_dir;
    }
    closedir(d);
#endif
    /* File.listFiles is directory order, which differs between machines; mods load in a fixed order or a bug
     * reproduces on one machine and not another. Sort by file name, then let the dependency sort move them. */
    for (int i = 1; i < n; i++) {
        ModFile t = out[i];
        int j = i - 1;
        while (j >= 0 && strcmp(out[j].name, t.name) > 0) { out[j + 1] = out[j]; j--; }
        out[j + 1] = t;
    }
    return n;
}

/* Dependency order. Two passes, both boring on purpose:
 *
 *   1. drop every mod whose required dependency is not installed, and repeat - dropping a mod orphans the mods
 *      that required IT, and a player who removed one file should be told about all of them at once.
 *   2. repeatedly take the first mod whose surviving dependencies are all placed. Stable, so two mods that do not
 *      depend on each other keep the file-name order and the load order is the same on every machine. Whatever is
 *      still unplaced when nothing moves is in a cycle, and is named as such.
 */
static void sort_by_deps(void) {
    Mod ordered[MAX_MODS];
    int state[MAX_MODS];                 /* 0 pending, 1 placed, -1 dropped */
    int placed = 0, changed = 1;
    memset(state, 0, sizeof state);

    while (changed) {
        changed = 0;
        for (int i = 0; i < g_mod_count; i++) {
            if (state[i]) continue;
            for (int d = 0; d < g_mods[i].dep_count; d++) {
                Mod *dep = mod_by_id(g_mods[i].deps[d]);
                if (g_mods[i].dep_optional[d]) continue;
                if (dep && state[dep - g_mods] != -1) continue;
                fail(g_mods[i].id, dep ? "requires \"%s\", which could not be loaded"
                                       : "requires \"%s\", which is not installed", g_mods[i].deps[d]);
                state[i] = -1;
                changed = 1;
                break;
            }
        }
    }

    changed = 1;
    while (changed) {
        changed = 0;
        for (int i = 0; i < g_mod_count; i++) {
            int ready = 1;
            if (state[i]) continue;
            for (int d = 0; d < g_mods[i].dep_count && ready; d++) {
                Mod *dep = mod_by_id(g_mods[i].deps[d]);
                if (dep && state[dep - g_mods] == 0) ready = 0;
            }
            if (!ready) continue;
            ordered[placed++] = g_mods[i];
            state[i] = 1;
            changed = 1;
        }
    }
    for (int i = 0; i < g_mod_count; i++) {
        if (state[i] == 0) fail(g_mods[i].id, "is in a dependency cycle and was not loaded");
        if (state[i] != 1 && g_mods[i].zip) zip_close(g_mods[i].zip);
    }
    memcpy(g_mods, ordered, sizeof(Mod) * (size_t)placed);
    g_mod_count = placed;
}

/* =========================================================================== 2. file access */

/* Reads a file out of a mod, whether it is a directory or a .zip. rel is always '/'-separated and relative to the
 * mod root; ".." is refused so a manifest cannot reach outside the mods directory. */
static uint8_t *mod_read(const Mod *m, const char *rel, size_t *len) {
    char p[1400];
    if (strstr(rel, "..")) return NULL;
    if (m->zip) return zip_read(m->zip, rel, len);
    snprintf(p, sizeof p, "%s/%s", m->path, rel);
    return file_read(p, len);
}

/* =========================================================================== 3. the asset layer */

static ModBlockDef g_block_defs[MAX_MOD_BLOCKS];
static int g_block_def_count;
static ModItemDef g_item_defs[MAX_MOD_ITEMS];
static int g_item_def_count;
static ModEntityDef g_entity_defs[MAX_MOD_ENTITIES];
static int g_entity_def_count;
static ModDimensionDef g_dim_defs[MAX_MOD_DIMENSIONS];
static int g_dim_def_count;
static ModGuiDef g_gui_defs[MAX_MOD_GUIS];
static int g_gui_def_count;
static ItemStack g_gui_items[MAX_MOD_GUIS][54];   /* one inventory per screen definition */

static const ModBlockDef *block_def(const char *mod, const char *name) {
    for (int i = 0; i < g_block_def_count; i++)
        if (!strcmp(g_block_defs[i].mod, mod) && !strcmp(g_block_defs[i].name, name)) return &g_block_defs[i];
    return NULL;
}
static const ModItemDef *item_def(const char *mod, const char *name) {
    for (int i = 0; i < g_item_def_count; i++)
        if (!strcmp(g_item_defs[i].mod, mod) && !strcmp(g_item_defs[i].name, name)) return &g_item_defs[i];
    return NULL;
}

static uint8_t *dup_text(const char *s, size_t *len) {
    size_t n = strlen(s);
    uint8_t *d = xmalloc(n + 1);
    memcpy(d, s, n + 1);
    if (len) *len = n;
    return d;
}

/* The rewrite. The engine asks for vanilla-shaped paths, and a mod's resources live under its own directory, so
 * one rule connects them: in "a/b/<modid>/c.png", the segment that names a loaded mod is the hand-off point, and
 * the rest is looked up in that mod as "a/b/c.png" under its assets/. Vanilla has no path with a mod id in it, so
 * this can only ever fire for a mod's own resources - and assets.c asks this loader last in any case.
 *
 * Sets *m and writes the mod-relative name. Returns 0 when no segment names a mod. */
static int split_mod_path(const char *path, const Mod **m, char *out, size_t out_len) {
    const char *p = path;
    char pre[512];
    size_t pre_len = 0;
    while (*p) {
        const char *slash = strchr(p, '/');
        size_t seg = slash ? (size_t)(slash - p) : strlen(p);
        char id[64];
        if (seg < sizeof id) {
            Mod *cand;
            memcpy(id, p, seg);
            id[seg] = 0;
            cand = mod_by_id(id);
            if (cand && slash) {
                snprintf(out, out_len, "assets/%.*s%s", (int)pre_len, pre, slash + 1);
                *m = cand;
                return 1;
            }
        }
        if (!slash) break;
        if (pre_len + seg + 1 < sizeof pre) {
            memcpy(pre + pre_len, p, seg);
            pre_len += seg;
            pre[pre_len++] = '/';
            pre[pre_len] = 0;
        }
        p = slash + 1;
    }
    return 0;
}

/* The JSON a mod does not have to write. A block that says only "texture = copper_block" still needs a
 * blockstate, a block model and an item model, and vanilla's own block/cube_all and item/generated parents do all
 * the real work - so these three files are generated rather than demanded of every mod. A mod that ships the file
 * itself wins: mod_read is tried first. */
static uint8_t *generated_json(const Mod *m, const char *path_in, size_t *len) {
    char buf[512], path[256];
    const char *name;
    size_t pl = strlen(path_in);
    if (pl < 6 || pl >= sizeof path || strcmp(path_in + pl - 5, ".json")) return NULL;
    memcpy(path, path_in, pl - 5);
    path[pl - 5] = 0;
    if (!strncmp(path, "blockstates/", 12)) {
        const ModBlockDef *d;
        name = path + 12;
        if (!(d = block_def(m->id, name))) return NULL;
        snprintf(buf, sizeof buf, "{\"variants\":{\"normal\":{\"model\":\"%s/%s\"}}}", m->id, d->name);
        return dup_text(buf, len);
    }
    if (!strncmp(path, "models/block/", 13)) {
        const ModBlockDef *d;
        name = path + 13;
        if (!(d = block_def(m->id, name))) return NULL;
        snprintf(buf, sizeof buf, "{\"parent\":\"block/cube_all\",\"textures\":{\"all\":\"blocks/%s/%s\"}}",
                 m->id, d->texture);
        return dup_text(buf, len);
    }
    if (!strncmp(path, "models/item/", 12)) {
        const ModItemDef *it;
        const ModBlockDef *d;
        name = path + 12;
        if ((d = block_def(m->id, name)) != NULL) {
            /* the item form of a mod block: vanilla renders an ItemBlock with the block's own model */
            snprintf(buf, sizeof buf, "{\"parent\":\"block/%s/%s\"}", m->id, d->name);
            return dup_text(buf, len);
        }
        if (!(it = item_def(m->id, name))) return NULL;
        snprintf(buf, sizeof buf, "{\"parent\":\"item/generated\",\"textures\":{\"layer0\":\"items/%s/%s\"}}",
                 m->id, it->texture);
        return dup_text(buf, len);
    }
    return NULL;
}

static uint8_t *mod_asset_load(void *ctx, const char *ns, const char *path, size_t *len) {
    const Mod *m = NULL;
    char rel[1400];
    uint8_t *d;
    (void)ctx;
    if (!g_active) return NULL;

    /* lang files are a merge, not a lookup: every mod's is concatenated so assets_load_all sees them all. This is
     * the one place a mod can overwrite a vanilla string, which is deliberate - Forge mods retranslate vanilla
     * keys - and a resource pack still wins over both, because assets_load_all visits the packs after this. */
    if (!strncmp(path, "lang/", 5) && (!ns || !strcmp(ns, "minecraft"))) {
        Buf b = {0};
        for (int i = 0; i < g_mod_count; i++) {
            size_t n = 0;
            char p[256];
            uint8_t *t;
            snprintf(p, sizeof p, "assets/%s", path);
            if (!(t = mod_read(&g_mods[i], p, &n))) continue;
            buf_push(&b, t, n);
            buf_push(&b, "\n", 1);
            free(t);
        }
        if (!b.len) { buf_free(&b); return NULL; }
        buf_push(&b, "", 1);
        if (len) *len = b.len - 1;
        return b.data;
    }

    /* a mod's own namespace, for code that asks for it directly */
    if (ns && *ns && strcmp(ns, "minecraft") && (m = mod_by_id(ns)) != NULL) {
        snprintf(rel, sizeof rel, "assets/%s", path);
        if ((d = mod_read(m, rel, len)) != NULL) return d;
        return generated_json(m, path, len);
    }
    if (!ns || !strcmp(ns, "minecraft")) {
        if (!split_mod_path(path, &m, rel, sizeof rel)) return NULL;
        if ((d = mod_read(m, rel, len)) != NULL) return d;
        return generated_json(m, rel + 7 /* skip "assets/" */, len);
    }
    return NULL;
}

/* assets_list's mod half. The atlas stitcher finds item textures by listing models/item/, so a mod item whose
 * model is generated has to appear in that listing or its texture never reaches the atlas and the item renders
 * with the missing-texture checkerboard. */
static void mod_asset_list(void *ctx, const char *ns, const char *dir_prefix, AssetVisitor fn, void *fn_ctx) {
    char rel[256];
    (void)ctx;
    if (!g_active || (ns && *ns && strcmp(ns, "minecraft"))) return;
    if (strncmp(dir_prefix, "models/item/", 12) && strcmp(dir_prefix, "models/item")) return;
    for (int i = 0; i < g_item_def_count; i++) {
        snprintf(rel, sizeof rel, "models/item/%s/%s.json", g_item_defs[i].mod, g_item_defs[i].name);
        fn(fn_ctx, rel);
    }
    for (int i = 0; i < g_block_def_count; i++) {
        snprintf(rel, sizeof rel, "models/item/%s/%s.json", g_block_defs[i].mod, g_block_defs[i].name);
        fn(fn_ctx, rel);
    }
}

/* =========================================================================== 4. the registries */

static const struct { const char *name; const Material *m; } MATERIALS[] = {
    {"rock", &MAT_ROCK}, {"ground", &MAT_GROUND}, {"wood", &MAT_WOOD}, {"iron", &MAT_IRON},
    {"glass", &MAT_GLASS}, {"cloth", &MAT_CLOTH}, {"sand", &MAT_SAND}, {"plants", &MAT_PLANTS},
    {"clay", &MAT_CLAY}, {"ice", &MAT_ICE},
};
static const char *const SOUND_NAMES[SOUND_COUNT] = {
    "wood", "ground", "plant", "stone", "metal", "glass", "cloth", "sand", "snow", "ladder", "anvil", "slime"
};

int mods_material_index(const char *name) {
    for (size_t i = 0; i < sizeof MATERIALS / sizeof MATERIALS[0]; i++)
        if (!strcmp(MATERIALS[i].name, name)) return (int)i;
    return -1;
}
int mods_sound_index(const char *name) {
    for (int i = 0; i < SOUND_COUNT; i++)
        if (!strcmp(SOUND_NAMES[i], name)) return i;
    return -1;
}

/* ---- the creative menu ----
 * See the long note in mods.h. A tab is declared once (explicitly by sc.creative.tab, or implicitly the first
 * time one of a mod's items asks for "its own tab") and items name it by id; both the declaration and the
 * naming happen while the mod loads, so an unknown tab is a load-time error with a line number rather than an
 * item that quietly goes missing. The item ids are not known until mods_register_items has run, which is why
 * g_creative is built there and not here. */

/* vanilla's CreativeTabs, in vanilla's order. Indices 4 (hotbar) and 11 (inventory) hold no items and are not
 * in this table, so they can never be named. gui_inventory.c's TAB_LABELS is the same list including those two. */
static const struct { const char *name; int index; } VANILLA_TABS[] = {
    {"buildingBlocks", 0}, {"decorations", 1}, {"redstone", 2}, {"transportation", 3}, {"misc", 6},
    {"food", 7}, {"tools", 8}, {"combat", 9}, {"brewing", 10},
};

int mods_creative_vanilla_tab(const char *name) {
    for (size_t i = 0; i < sizeof VANILLA_TABS / sizeof VANILLA_TABS[0]; i++)
        if (!strcmp(VANILLA_TABS[i].name, name)) return VANILLA_TABS[i].index;
    return -1;
}

#define MAX_MOD_TABS 32

typedef struct { char id[64], label[128], icon[96]; } ModTabDef;
static ModTabDef g_tab_defs[MAX_MOD_TABS];
static int g_tab_def_count;

static ModCreativeItem g_creative_items[MAX_MOD_BLOCKS + MAX_MOD_ITEMS];
static ModCreativeTab g_creative_tabs[MAX_MOD_TABS];
static ModCreative g_creative;
static void build_creative(void);

static int mod_tab_find(const char *id) {
    for (int i = 0; i < g_tab_def_count; i++)
        if (!strcmp(g_tab_defs[i].id, id)) return i;
    return -1;
}

int mods_creative_tab_declare(const char *mod, const char *id, const char *label, const char *icon, const char **err) {
    ModTabDef *t;
    if (!valid_id(id)) { *err = "a creative tab id must be lower-case letters, digits and _"; return 0; }
    if (mods_creative_vanilla_tab(id) >= 0 || !strcmp(id, "none") || !strcmp(id, "hotbar") || !strcmp(id, "inventory")) {
        *err = "that creative tab id is one of vanilla's";
        return 0;
    }
    if (mod_tab_find(id) >= 0) { *err = "a creative tab with that id already exists"; return 0; }
    if (g_tab_def_count >= MAX_MOD_TABS) { *err = "too many creative tabs"; return 0; }
    t = &g_tab_defs[g_tab_def_count++];
    memset(t, 0, sizeof *t);
    snprintf(t->id, sizeof t->id, "%s", id);
    snprintf(t->label, sizeof t->label, "%s", label && label[0] ? label : id);
    snprintf(t->icon, sizeof t->icon, "%s", icon ? icon : "");
    (void)mod;
    return 1;
}

/* The tab a queued definition ends up on: MOD_TAB_NONE, a vanilla index, or MOD_TAB_FIRST + n. An empty name is
 * "the mod's own tab", and declares it on first use with the mod's manifest name as its label. */
static int resolve_tab(const char *mod, const char *name, const char **err) {
    const Mod *m;
    int n;
    if (!strcmp(name, "none")) return MOD_TAB_NONE;
    if (name[0]) {
        int v = mods_creative_vanilla_tab(name);
        if (v >= 0) return v;
        n = mod_tab_find(name);
        if (n >= 0) return MOD_TAB_FIRST + n;
        *err = "unknown creative tab: one of buildingBlocks, decorations, redstone, transportation, misc, food, "
               "tools, combat, brewing, \"none\", or a tab already declared with sc.creative.tab";
        return -2;
    }
    n = mod_tab_find(mod);
    if (n < 0) {
        m = mod_by_id(mod);
        if (!mods_creative_tab_declare(mod, mod, m && m->name[0] ? m->name : mod, "", err)) return -2;
        n = mod_tab_find(mod);
    }
    return MOD_TAB_FIRST + n;
}

static int name_taken(const char *mod, const char *name) {
    for (int i = 0; i < g_block_def_count; i++)
        if (!strcmp(g_block_defs[i].mod, mod) && !strcmp(g_block_defs[i].name, name)) return 1;
    for (int i = 0; i < g_item_def_count; i++)
        if (!strcmp(g_item_defs[i].mod, mod) && !strcmp(g_item_defs[i].name, name)) return 1;
    return 0;
}

/* the creative tab each queued definition resolved to, in the same order: see resolve_tab */
static int g_block_tab[MAX_MOD_BLOCKS];
static int g_item_tab[MAX_MOD_ITEMS];

int mods_queue_block(const ModBlockDef *def, const char **err) {
    int tab;
    if (g_block_def_count >= MAX_MOD_BLOCKS) { *err = "too many mod blocks"; return 0; }
    if (!valid_id(def->name)) { *err = "block name must be lower-case letters, digits and _"; return 0; }
    if (name_taken(def->mod, def->name)) { *err = "a block or item of that name is already registered"; return 0; }
    tab = resolve_tab(def->mod, def->tab, err);
    if (tab == -2) return 0;
    g_block_defs[g_block_def_count] = *def;
    g_block_defs[g_block_def_count].id = -1;
    g_block_tab[g_block_def_count] = tab;
    g_block_def_count++;
    return 1;
}

int mods_queue_item(const ModItemDef *def, const char **err) {
    int tab;
    if (g_item_def_count >= MAX_MOD_ITEMS) { *err = "too many mod items"; return 0; }
    if (!valid_id(def->name)) { *err = "item name must be lower-case letters, digits and _"; return 0; }
    if (name_taken(def->mod, def->name)) { *err = "a block or item of that name is already registered"; return 0; }
    tab = resolve_tab(def->mod, def->tab, err);
    if (tab == -2) return 0;
    g_item_defs[g_item_def_count] = *def;
    g_item_defs[g_item_def_count].id = -1;
    g_item_tab[g_item_def_count] = tab;
    g_item_def_count++;
    return 1;
}

/* ---- entities, dimensions and screens ----
 * The three registries added after blocks and items. They queue here during loading exactly as those two do; what
 * differs is when they are drained. Blocks and items wait for blocks_init and item_init, because those tables are
 * built once at start-up. The entity table is filled lazily by entity_types_init, so mods_register_entities runs
 * from mods_init itself; dimensions and screens are read where they are used and need no draining pass at all. */

int mods_category_index(const char *name) {
    static const char *const NAMES[] = { "monster", "creature", "ambient", "water", "misc" };
    if (!name) return -1;
    for (int i = 0; i < (int)(sizeof NAMES / sizeof NAMES[0]); i++) if (!strcmp(NAMES[i], name)) return i;
    return -1;
}

int mods_queue_entity(const ModEntityDef *def, const char **err) {
    if (g_entity_def_count >= MAX_MOD_ENTITIES) { *err = "too many mod entities"; return 0; }
    if (!valid_id(def->name)) { *err = "entity name must be lower-case letters, digits and _"; return 0; }
    /* EntityList is its own namespace: a mob may share a name with one of the mod's blocks, as it may in Forge */
    for (int i = 0; i < g_entity_def_count; i++)
        if (!strcmp(g_entity_defs[i].mod, def->mod) && !strcmp(g_entity_defs[i].name, def->name)) {
            *err = "an entity of that name is already registered"; return 0;
        }
    if (!entity_type_by_name(def->base)) { *err = "base is not an entity type"; return 0; }
    if (def->model[0] && !entity_type_by_name(def->model)) { *err = "model is not an entity type"; return 0; }
    g_entity_defs[g_entity_def_count] = *def;
    g_entity_defs[g_entity_def_count].legacy_id = -1;
    g_entity_def_count++;
    return 1;
}

int mods_queue_dimension(ModDimensionDef *def, const char **err) {
    if (g_dim_def_count >= MAX_MOD_DIMENSIONS) { *err = "too many mod dimensions"; return 0; }
    if (!valid_id(def->name)) { *err = "dimension name must be lower-case letters, digits and _"; return 0; }
    /* 0 is "give me one", not "the overworld": a mod that wants a particular id says so, and one that does
     * not care leaves the field out and reads the id back from the call. -1 and 1 are refused outright. */
    if (def->id == -1 || def->id == 1) { *err = "dimensions -1 and 1 are the nether and the end"; return 0; }
    for (int i = 0; i < g_dim_def_count; i++) {
        if (!strcmp(g_dim_defs[i].mod, def->mod) && !strcmp(g_dim_defs[i].name, def->name)) { *err = "a dimension of that name is already registered"; return 0; }
        if (def->id && g_dim_defs[i].id == def->id) { *err = "another mod dimension already has that id"; return 0; }
    }
    g_dim_defs[g_dim_def_count] = *def;
    if (!g_dim_defs[g_dim_def_count].id) {
        int next = MOD_DIM_ID_FIRST;
        for (int i = 0; i < g_dim_def_count; i++) if (g_dim_defs[i].id >= next) next = g_dim_defs[i].id + 1;
        g_dim_defs[g_dim_def_count].id = next;
    }
    def->id = g_dim_defs[g_dim_def_count].id;   /* the caller asked for one; tell it which it got */
    g_dim_def_count++;
    return 1;
}

int mods_queue_gui(const ModGuiDef *def, const char **err) {
    if (g_gui_def_count >= MAX_MOD_GUIS) { *err = "too many mod screens"; return 0; }
    if (!valid_id(def->name)) { *err = "screen name must be lower-case letters, digits and _"; return 0; }
    if (def->rows < 1 || def->rows > 6) { *err = "a screen has between 1 and 6 rows"; return 0; }
    for (int i = 0; i < g_gui_def_count; i++)
        if (!strcmp(g_gui_defs[i].mod, def->mod) && !strcmp(g_gui_defs[i].name, def->name)) { *err = "a screen of that name is already registered"; return 0; }
    g_gui_defs[g_gui_def_count] = *def;
    g_gui_defs[g_gui_def_count].index = g_gui_def_count;
    g_gui_def_count++;
    return 1;
}

int mods_dimension_count(void) { return g_dim_def_count; }
const ModDimensionDef *mods_dimension_at(int i) { return i >= 0 && i < g_dim_def_count ? &g_dim_defs[i] : NULL; }
const ModDimensionDef *mods_dimension_by_id(int id) {
    for (int i = 0; i < g_dim_def_count; i++) if (g_dim_defs[i].id == id) return &g_dim_defs[i];
    return NULL;
}
int mods_gui_count(void) { return g_gui_def_count; }
const ModGuiDef *mods_gui_at(int i) { return i >= 0 && i < g_gui_def_count ? &g_gui_defs[i] : NULL; }
const ModGuiDef *mods_gui_find(const char *mod, const char *name) {
    for (int i = 0; i < g_gui_def_count; i++)
        if (!strcmp(g_gui_defs[i].mod, mod) && !strcmp(g_gui_defs[i].name, name)) return &g_gui_defs[i];
    return NULL;
}

/* The definition behind a live entity, or NULL for a vanilla one. The legacy id is the key because it is what the
 * type carries, what the save holds and what goes over the wire. */
const ModEntityDef *mods_entity_def_of(const struct Entity *e);
const ModEntityDef *mods_entity_def_by_id(int legacy_id) {
    if (legacy_id < MOD_ENTITY_ID_FIRST) return NULL;
    for (int i = 0; i < g_entity_def_count; i++) if (g_entity_defs[i].legacy_id == legacy_id) return &g_entity_defs[i];
    return NULL;
}

/* The two hooks gui_containers.c reaches this file through, and the one this file reaches the client through.
 * The last is a pointer rather than a call for the reason the others are: mods.o must not drag the whole client
 * into test_mods, which links the mod loader and little else. game.c assigns it at start-up. */
int (*g_mods_open_gui_impl)(int index);

static const ModGuiDef *mod_gui_lookup(int index, ItemStack **storage) {
    if (index < 0 || index >= g_gui_def_count) return NULL;
    if (storage) *storage = g_gui_items[index];
    return &g_gui_defs[index];
}

static void mod_gui_click(int index) {
    if (index < 0 || index >= g_gui_def_count) return;
    modlua_gui_click(g_gui_defs[index].mod, g_gui_defs[index].name);
}

/* the registration order of a mod dimension, which is the server world slot it gets above the vanilla three */
static int mod_dim_slot(int dim) {
    for (int i = 0; i < g_dim_def_count; i++) if (g_dim_defs[i].id == dim) return i;
    return -1;
}

static int mod_entity_count(void) { return g_entity_def_count; }
static const ModEntityDef *mod_entity_at(int i) { return i >= 0 && i < g_entity_def_count ? &g_entity_defs[i] : NULL; }

int mods_open_gui(int index) {
    if (index < 0 || index >= g_gui_def_count || !g_mods_open_gui_impl) return 0;
    return g_mods_open_gui_impl(index);
}

/* sc.player.change_dimension. The travel itself is the engine's (dimension.c), which is also what decides
 * whether a dimension can be opened at all; this only checks that the mod named one that exists. */
int (*g_mods_change_dimension_impl)(int dim);

int mods_change_dimension(int dim, const char **err) {
    if (dim != -1 && dim != 0 && dim != 1 && !mods_dimension_by_id(dim)) { *err = "no dimension with that id is registered"; return 0; }
    if (!g_mods_change_dimension_impl) { *err = "there is no world open to travel from"; return 0; }
    if (!g_mods_change_dimension_impl(dim)) { *err = "the dimension could not be opened"; return 0; }
    return 1;
}

void mods_register_entities(void) {
    int next = MOD_ENTITY_ID_FIRST;
    if (!g_active) return;
    for (int i = 0; i < g_entity_def_count; i++) {
        ModEntityDef *d = &g_entity_defs[i];
        const EntityType *base = entity_type_by_name(d->base), *added;
        EntityType t;
        char full[160], old[160];
        if (!base) { fail(d->mod, "entity \"%s\": unknown base type \"%s\"", d->name, d->base); continue; }
        snprintf(full, sizeof full, "%s:%s", d->mod, d->name);
        snprintf(old, sizeof old, "%s.%s", d->mod, d->name);
        t = *base;
        t.legacy_id = next;
        t.name = xstrdup(full);
        t.old_name = xstrdup(old);         /* the translation key is entity.<mod>.<name>.name */
        t.width = d->width > 0.0f ? d->width : base->width;
        t.height = d->height > 0.0f ? d->height : base->height;
        t.category = d->category;
        t.flags = d->flags ? d->flags : base->flags;
        t.egg_primary = d->egg_primary;
        t.egg_secondary = d->egg_secondary;
        t.loot_table = NULL;               /* a mod mob drops what its Lua on_death gives it, not the base's loot */
        t.vt = NULL;                       /* entity_type_register_mod takes the base's resolved table */
        added = entity_type_register_mod(&t, base);
        if (!added) { fail(d->mod, "entity \"%s\" could not be registered (table full or name taken)", d->name); continue; }
        d->legacy_id = next++;
    }
}

/* entity_create's tail, for a mod type only: the base's constructor has just registered the base's attributes, so
 * this is EntityLivingBase.applyEntityAttributes followed by the subclass's own setBaseValue calls - which is
 * where a Forge mob that extends EntityZombie puts its health and speed too. */
static void mod_entity_created(struct Entity *e) {
    const ModEntityDef *d;
    if (!g_active || !e || !e->type) return;
    d = mods_entity_def_by_id(e->type->legacy_id);
    if (!d || !e->lv) return;
    if (d->health > 0.0f) {
        living_register_attr(e, ATTR_MAX_HEALTH, (double)d->health);
        e->health = d->health;
    }
    if (d->speed > 0.0f) living_register_attr(e, ATTR_MOVEMENT_SPEED, (double)d->speed);
    if (d->attack_damage > 0.0f) living_register_attr(e, ATTR_ATTACK_DAMAGE, (double)d->attack_damage);
}

/* ---- the block class ----
 * One class for every mod block, completed from BLOCK_BASE like any other. It overrides exactly two things: where
 * its model lives (under the mod's own path, so no two mods can collide and nothing can collide with vanilla) and
 * what it drops. Everything else - collision, light, sounds, placement, harvest - is vanilla Block behaviour, set
 * through the ordinary Block fields. */

static int mod_model_location(const Block *b, BState s, char *file, int flen, char *variant, int vlen) {
    const ModBlockDef *d = (const ModBlockDef *)b->data;
    (void)s;
    snprintf(file, (size_t)flen, "%s/%s", d->mod, d->name);
    snprintf(variant, (size_t)vlen, "normal");
    return 1;
}

static int mod_item_dropped(const Block *b, BState s, JRandom *r, int fortune) {
    const ModBlockDef *d = (const ModBlockDef *)b->data;
    (void)s; (void)r; (void)fortune;
    return d->drop[0] ? b->data_int : b->item_id;
}

static int mod_quantity_dropped(const Block *b, BState s, int fortune, JRandom *r) {
    const ModBlockDef *d = (const ModBlockDef *)b->data;
    (void)s; (void)fortune; (void)r;
    return d->drop[0] && d->drop_count > 0 ? d->drop_count : 1;
}

/* One class object, built once. block_register completes every pointer left NULL from BLOCK_BASE, so the honest
 * spelling for "vanilla Block, except for these three" is: zero it, name it, set the three that are ours. */
static BlockClass g_mod_block_class;
static int g_mod_block_class_ready;

static const BlockClass *mod_block_class(void) {
    if (!g_mod_block_class_ready) {
        memset(&g_mod_block_class, 0, sizeof g_mod_block_class);
        g_mod_block_class.java_name = "ModBlock";
        g_mod_block_class.model_location = mod_model_location;
        g_mod_block_class.item_dropped = mod_item_dropped;
        g_mod_block_class.quantity_dropped = mod_quantity_dropped;
        g_mod_block_class_ready = 1;
    }
    return &g_mod_block_class;
}

void mods_register_blocks(void) {
    int next = MOD_BLOCK_ID_FIRST;
    if (!g_active) return;
    for (int i = 0; i < g_block_def_count; i++) {
        ModBlockDef *d = &g_block_defs[i];
        char full[160];
        Block *b;
        while (next < 4096 && BLOCKS[next]) next++;
        if (next >= 4096) { fail(d->mod, "no free block id left for \"%s\"", d->name); continue; }
        /* "examplemod:copper_block": block_by_name strips only "minecraft:", so a mod block is reached by its
         * full name and can never collide with a vanilla one */
        snprintf(full, sizeof full, "%s:%s", d->mod, d->name);
        b = block_register(next, xstrdup(full), mod_block_class(), MATERIALS[d->material].m, 0);
        b->data = d;
        snprintf(full, sizeof full, "%s.%s", d->mod, d->name);
        b->translation_key = xstrdup(full);
        b->sound = (SoundTypeId)d->sound;
        b->layer = d->opaque ? LAYER_SOLID : LAYER_CUTOUT;
        block_set_hardness(b, d->hardness);
        block_set_resistance(b, d->resistance);
        b->light_value = d->light;   /* 0..15 directly: setLightLevel's float round trip loses a level */
        d->id = next;
        next++;
    }
}

void mods_register_items(void) {
    if (!g_active) return;
    /* before models_init, which is where the atlas is stitched and the first item model is baked */
    models_set_mod_item_name_resolver(mods_item_model_name);
    /* the item form of every mod block first, so a mod item that drops one can name it */
    for (int i = 0; i < g_block_def_count; i++) {
        ModBlockDef *d = &g_block_defs[i];
        char full[160], key[160];
        if (d->id < 0) continue;
        snprintf(full, sizeof full, "%s:%s", d->mod, d->name);
        snprintf(key, sizeof key, "%s.%s", d->mod, d->name);
        item_register_mod(full, key, d->id, 64, 0);
    }
    for (int i = 0; i < g_item_def_count; i++) {
        ModItemDef *d = &g_item_defs[i];
        char full[160], key[160];
        snprintf(full, sizeof full, "%s:%s", d->mod, d->name);
        snprintf(key, sizeof key, "%s.%s", d->mod, d->name);
        d->id = item_register_mod(full, key, -1, d->max_stack > 0 ? d->max_stack : 64, d->has_use);
    }
    /* drops are resolved now that every mod item exists */
    for (int i = 0; i < g_block_def_count; i++) {
        ModBlockDef *d = &g_block_defs[i];
        const Item *it;
        if (d->id < 0 || !d->drop[0]) continue;
        it = item_by_name(d->drop);
        if (!it) { fail(d->mod, "block \"%s\" drops \"%s\", which is not an item", d->name, d->drop); d->drop[0] = 0; continue; }
        BLOCKS[d->id]->data_int = it->id;
    }
    build_creative();
}

/* The creative list, built once the ids exist. Block items come first and then plain items, which is the order
 * they were registered in and therefore the order of their ids; within that, declaration order. An entry with
 * no tab (tab = "none") is left out entirely and is then reachable only through /give, which is what Forge's
 * own default does. */
static void build_creative(void) {
    int n = 0;
    for (int i = 0; i < g_block_def_count; i++) {
        const Item *it;
        if (g_block_defs[i].id < 0 || g_block_tab[i] == MOD_TAB_NONE) continue;
        it = item_from_block(BLOCKS[g_block_defs[i].id]);
        if (!it) continue;
        g_creative_items[n].item_id = it->id;
        g_creative_items[n].tab = g_block_tab[i];
        n++;
    }
    for (int i = 0; i < g_item_def_count; i++) {
        if (g_item_defs[i].id < 0 || g_item_tab[i] == MOD_TAB_NONE) continue;
        g_creative_items[n].item_id = g_item_defs[i].id;
        g_creative_items[n].tab = g_item_tab[i];
        n++;
    }
    for (int t = 0; t < g_tab_def_count; t++) {
        const Item *it = g_tab_defs[t].icon[0] ? item_by_name(g_tab_defs[t].icon) : NULL;
        snprintf(g_creative_tabs[t].id, sizeof g_creative_tabs[0].id, "%s", g_tab_defs[t].id);
        snprintf(g_creative_tabs[t].label, sizeof g_creative_tabs[0].label, "%s", g_tab_defs[t].label);
        if (g_tab_defs[t].icon[0] && !it)
            fail(g_tab_defs[t].id, "creative tab icon \"%s\" is not an item", g_tab_defs[t].icon);
        g_creative_tabs[t].icon_item = it ? it->id : 0;
        /* no icon named, or one that does not exist: the first item that landed on the tab */
        if (!g_creative_tabs[t].icon_item)
            for (int i = 0; i < n; i++)
                if (g_creative_items[i].tab == MOD_TAB_FIRST + t) { g_creative_tabs[t].icon_item = g_creative_items[i].item_id; break; }
    }
    g_creative.items = g_creative_items;
    g_creative.item_count = n;
    g_creative.tabs = g_creative_tabs;
    g_creative.tab_count = g_tab_def_count;
}

const ModCreative *mods_creative(void) { return &g_creative; }

void mods_lang(void) {
    if (!g_active) return;
    /* A display name given in Lua is the simplest thing a mod can do, and it goes straight into the table rather
     * than through a .lang file. A mod that ships assets/lang/en_us.lang has already been merged by
     * assets_load_all before this runs, so the file wins where both name the same key - the same way a resource
     * pack wins over the default resources. */
    for (int i = 0; i < g_block_def_count; i++) {
        char key[200];
        if (!g_block_defs[i].display[0]) continue;
        snprintf(key, sizeof key, "tile.%s.%s.name", g_block_defs[i].mod, g_block_defs[i].name);
        if (!i18n_has(key)) i18n_put(key, g_block_defs[i].display);
    }
    for (int i = 0; i < g_item_def_count; i++) {
        char key[200];
        if (!g_item_defs[i].display[0]) continue;
        snprintf(key, sizeof key, "item.%s.%s.name", g_item_defs[i].mod, g_item_defs[i].name);
        if (!i18n_has(key)) i18n_put(key, g_item_defs[i].display);
    }
    for (int i = 0; i < g_entity_def_count; i++) {
        char key[200];
        if (!g_entity_defs[i].display[0]) continue;
        /* EntityList.getTranslationName: entity.<name>.name, and a mod type's name is "<mod>.<name>" */
        snprintf(key, sizeof key, "entity.%s.%s.name", g_entity_defs[i].mod, g_entity_defs[i].name);
        if (!i18n_has(key)) i18n_put(key, g_entity_defs[i].display);
    }
    for (int i = 0; i < g_gui_def_count; i++) {
        char key[200];
        if (!g_gui_defs[i].title[0]) continue;
        snprintf(key, sizeof key, "container.%s.%s", g_gui_defs[i].mod, g_gui_defs[i].name);
        if (!i18n_has(key)) i18n_put(key, g_gui_defs[i].title);
    }
    /* a mod's own creative tab is titled by the same key vanilla's tabs use, itemGroup.<name> */
    for (int i = 0; i < g_tab_def_count; i++) {
        char key[200];
        snprintf(key, sizeof key, "itemGroup.%s", g_tab_defs[i].id);
        if (!i18n_has(key)) i18n_put(key, g_tab_defs[i].label);
    }
}

const char *mods_item_model_name(int item_id, int damage) {
    static char buf[160];
    (void)damage;
    if (!g_active) return NULL;
    for (int i = 0; i < g_item_def_count; i++)
        if (g_item_defs[i].id == item_id) {
            snprintf(buf, sizeof buf, "%s/%s", g_item_defs[i].mod, g_item_defs[i].name);
            return buf;
        }
    for (int i = 0; i < g_block_def_count; i++) {
        const Item *it;
        if (g_block_defs[i].id < 0) continue;
        it = item_from_block(BLOCKS[g_block_defs[i].id]);
        if (it && it->id == item_id) {
            snprintf(buf, sizeof buf, "%s/%s", g_block_defs[i].mod, g_block_defs[i].name);
            return buf;
        }
    }
    return NULL;
}

/* item.c's two hooks for a mod item. The registry name is "<mod>:<name>", which is all the Lua side needs to find
 * the callback the mod registered. */
static int split_item_name(const struct Item *it, char *mod, size_t mod_len, const char **name) {
    const char *colon;
    if (!it || !it->name) return 0;
    colon = strchr(it->name, ':');
    if (!colon || (size_t)(colon - it->name) >= mod_len) return 0;
    memcpy(mod, it->name, (size_t)(colon - it->name));
    mod[colon - it->name] = 0;
    *name = colon + 1;
    return 1;
}

int mods_item_use_on_block(const struct Item *it, struct Entity *player, struct World *w,
                           int x, int y, int z, int hand, int face, float hx, float hy, float hz) {
    char mod[64];
    const char *name;
    (void)hand; (void)face; (void)hx; (void)hy; (void)hz;
    if (!g_active || !split_item_name(it, mod, sizeof mod, &name)) return 0;
    return modlua_item_use(mod, name, "on_use_block", player, w, x, y, z);
}

int mods_item_right_click(const struct Item *it, struct World *w, struct Entity *player, int hand) {
    char mod[64];
    const char *name;
    (void)hand;
    if (!g_active || !split_item_name(it, mod, sizeof mod, &name)) return 0;
    return modlua_item_use(mod, name, "on_use", player, w, 0, 0, 0);
}

/* =========================================================================== 5. the event bus */

typedef struct Listener {
    ModListener fn;
    void *ctx;
    int priority;
    int receive_cancelled;
    int seq;                       /* registration order, to keep equal priorities stable */
} Listener;

#define MAX_LISTENERS 128
static Listener g_listeners[MOD_EV_COUNT][MAX_LISTENERS];
static int g_listener_count[MOD_EV_COUNT];
static int g_listener_seq;

#ifdef _WIN32
static DWORD g_game_thread;
static int thread_is_game(void) { return GetCurrentThreadId() == g_game_thread; }
static void thread_record(void) { g_game_thread = GetCurrentThreadId(); }
#else
static pthread_t g_game_thread;
static int thread_is_game(void) { return pthread_equal(pthread_self(), g_game_thread) != 0; }
static void thread_record(void) { g_game_thread = pthread_self(); }
#endif

void mods_listen(int type, int priority, int receive_cancelled, ModListener fn, void *ctx) {
    int n;
    int i;
    if (type < 0 || type >= MOD_EV_COUNT) return;
    if (priority < 0 || priority >= MOD_PRIO_COUNT) priority = MOD_PRIO_NORMAL;
    n = g_listener_count[type];
    if (n >= MAX_LISTENERS) { log_warn("mods: too many listeners for event %d", type); return; }
    /* insertion sort by (priority, registration order): Forge delivers HIGHEST first, and within one priority in
     * the order the handlers were registered */
    for (i = n; i > 0 && g_listeners[type][i - 1].priority > priority; i--)
        g_listeners[type][i] = g_listeners[type][i - 1];
    g_listeners[type][i].fn = fn;
    g_listeners[type][i].ctx = ctx;
    g_listeners[type][i].priority = priority;
    g_listeners[type][i].receive_cancelled = receive_cancelled;
    g_listeners[type][i].seq = g_listener_seq++;
    g_listener_count[type] = n + 1;
}

void mods_listeners_clear(void) {
    memset(g_listener_count, 0, sizeof g_listener_count);
    g_listener_seq = 0;
}

int mods_fire(ModEvent *ev) {
    int n;
    if (!g_active || ev->type < 0 || ev->type >= MOD_EV_COUNT) return 1;
    n = g_listener_count[ev->type];
    if (!n) return 1;
    /* The threading rule, enforced rather than documented. A worker thread reaching this would be running Lua
     * concurrently with the game thread inside one lua_State, which corrupts it silently and crashes somewhere
     * else entirely; refusing here turns that into one line in the log at the place it happened. */
    if (!thread_is_game()) {
        static int warned;
        if (!warned) {
            warned = 1;
            log_warn("mods: an event was fired from a thread that is not the game thread and was dropped - "
                     "Lua runs on the game thread only (mods.h)");
        }
        return 1;
    }
    for (int i = 0; i < n; i++) {
        if (ev->cancelled && !g_listeners[ev->type][i].receive_cancelled) continue;
        g_listeners[ev->type][i].fn(g_listeners[ev->type][i].ctx, ev);
        /* Forge's Event.setCanceled throws on an event that is not cancellable; here the flag is simply not
         * honoured, so a listener that sets it on a tick event is a mistake with no consequences. */
        if (!ev->cancellable) ev->cancelled = 0;
    }
    return !ev->cancelled;
}

void mods_event_tick(int phase) {
    ModEvent ev;
    if (!g_active) return;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_TICK;
    ev.i0 = phase;
    mods_fire(&ev);
}

int mods_event_block_break(struct World *w, struct Entity *breaker, int x, int y, int z, uint32_t state) {
    ModEvent ev;
    if (!g_active) return 1;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_BLOCK_BREAK;
    ev.cancellable = 1;
    ev.w = w;
    ev.entity = breaker;
    ev.x = x; ev.y = y; ev.z = z;
    ev.i0 = (int)state;
    return mods_fire(&ev);
}

int mods_event_block_place(struct World *w, struct Entity *placer, int x, int y, int z, int item_id) {
    ModEvent ev;
    if (!g_active) return 1;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_BLOCK_PLACE;
    ev.cancellable = 1;
    ev.w = w;
    ev.entity = placer;
    ev.x = x; ev.y = y; ev.z = z;
    ev.i0 = item_id;
    return mods_fire(&ev);
}

void mods_event_player_join(const char *name) {
    ModEvent ev;
    if (!g_active) return;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_PLAYER_JOIN;
    ev.s0 = name;
    mods_fire(&ev);
}

int mods_event_chat(const char *sender, const char *message, char **out) {
    ModEvent ev;
    int ok;
    if (out) *out = NULL;
    if (!g_active) return 1;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_CHAT;
    ev.cancellable = 1;
    ev.s0 = sender;
    ev.s1 = message;
    ok = mods_fire(&ev);
    if (out && ok) *out = ev.replacement;
    else free(ev.replacement);
    return ok;
}

/* =========================================================================== 6. lifecycle */

void mods_disable(void) { g_disabled = 1; }

/* The body of mods_init. Every "nothing to load" path returns from here rather than from mods_init, so that the
 * one summary line below is printed whatever happened: a mod that loads invisibly is indistinguishable from one
 * that failed, which is exactly the complaint this answers. */
static void mods_load(const char *game_dir) {
    ModFile files[MAX_MODS];
    int n;
    int loaded = 0;

    snprintf(g_mods_dir, sizeof g_mods_dir, "%s/mods", game_dir);
    if (!file_exists(g_mods_dir)) return;                 /* the normal case: no mods directory, nothing to do */

    n = list_mod_files(g_mods_dir, files, MAX_MODS);
    if (n <= 0) return;

    for (int i = 0; i < n && g_mod_count < MAX_MODS; i++) {
        Mod *m = &g_mods[g_mod_count];
        /* A .jar is a Forge mod, not a Lua one. A build with the Forge layer picks it up straight after this; a
         * build without one would otherwise ignore it in complete silence, which is the worst of both. */
        if (files[i].jar) {
            if (g_jar_count < MAX_MODS) snprintf(g_jars[g_jar_count], sizeof g_jars[0], "%s", files[i].name);
            g_jar_count++;
#ifdef FORGE
            log_info("mods: %s is a Forge mod, left to the Forge layer", files[i].name);
#else
            log_warn("mods: %s is a Forge mod (.jar) and this build has no Forge layer, so it is ignored "
                     "- build the client with \"make forge\" to load it", files[i].name);
#endif
            continue;
        }
        memset(m, 0, sizeof *m);
        snprintf(m->path, sizeof m->path, "%s/%s", g_mods_dir, files[i].name);
        if (!files[i].folder) {
            m->zip = zip_open(m->path);
            if (!m->zip) { fail(files[i].name, "not a readable zip"); continue; }
        }
        if (!read_manifest(m, files[i].name)) {
            if (m->zip) zip_close(m->zip);
            memset(m, 0, sizeof *m);
            continue;
        }
        if (mod_by_id(m->id)) {
            fail(m->id, "a mod with that id is already loaded (%s)", files[i].name);
            if (m->zip) zip_close(m->zip);
            memset(m, 0, sizeof *m);
            continue;
        }
        g_mod_count++;
    }
    if (!g_mod_count) return;
    sort_by_deps();
    if (!g_mod_count) return;

    if (!modlua_available()) {
        for (int i = 0; i < g_mod_count; i++)
            fail(g_mods[i].id, "this build has no Lua runtime (build with LuaJIT; see docs/manual ch. 19)");
        g_mod_count = 0;
        return;
    }
    if (!modlua_open()) {
        for (int i = 0; i < g_mod_count; i++) fail(g_mods[i].id, "the Lua runtime could not be created");
        g_mod_count = 0;
        return;
    }

    /* g_active has to be on before the entry points run: the Lua API registers event listeners and queues blocks,
     * and both check it. It is turned off again below if every mod failed. */
    g_active = 1;
    assets_set_fallback(mod_asset_load, mod_asset_list, NULL);

    for (int i = 0; i < g_mod_count; i++) {
        Mod *m = &g_mods[i];
        size_t len = 0;
        const char *err = NULL;
        char chunk[200];
        uint8_t *src = mod_read(m, m->entry, &len);
        if (!src) { fail(m->id, "entry point \"%s\" is missing", m->entry); continue; }
        snprintf(chunk, sizeof chunk, "@%s/%s", m->id, m->entry);
        if (!modlua_run(m->id, chunk, (const char *)src, len, &err)) {
            fail(m->id, "%s", err ? err : "failed to load");
            free(src);
            continue;
        }
        free(src);
        m->loaded = 1;
        loaded++;
        log_info("mods: loaded %s %s (%s)", m->id, m->version, m->name);
    }

    /* compact out the ones that failed, so g_mods is exactly the mods that are running */
    {
        int k = 0;
        for (int i = 0; i < g_mod_count; i++) {
            if (!g_mods[i].loaded) { if (g_mods[i].zip) zip_close(g_mods[i].zip); continue; }
            if (k != i) g_mods[k] = g_mods[i];
            k++;
        }
        g_mod_count = k;
    }
    if (!loaded) {
        g_active = 0;
        assets_set_fallback(NULL, NULL, NULL);
        modlua_close();
        return;
    }
    modlua_lifecycle("init");
}

void mods_init(const char *game_dir) {
    thread_record();
    /* the three registry hooks, before anything can go wrong below: blocks_init and item_init run after this and
     * are where the queued registrations become real objects */
    g_mods_blocks_hook = mods_register_blocks;
    g_mods_items_hook = mods_register_items;
    g_mods_lang_hook = mods_lang;
    g_mods_creative_hook = mods_creative;
    g_mods_entity_created_hook = mod_entity_created;
    g_mods_gui_lookup_hook = mod_gui_lookup;
    g_mods_gui_click_hook = mod_gui_click;
    g_mods_entity_count_hook = mod_entity_count;
    g_mods_entity_at_hook = mod_entity_at;
    g_mods_dimension_by_id_hook = mods_dimension_by_id;
    g_mods_dim_slot_hook = mod_dim_slot;
    if (g_disabled) { log_info("mods: disabled (--no-mods)"); return; }

    mods_load(game_dir);

    /* The entity table has no init of its own to hang a hook on - entity_types_init fills it lazily on the
     * first lookup, and entity_type_register_mod calls that itself - so the mod types go in here, once the
     * mods have declared them. */
    mods_register_entities();

    /* One line, always, naming the directory that was searched. Nothing else tells a player whether the mod they
     * dropped in was even seen, so this is printed for the empty and missing cases too. */
    if (g_mod_count || g_failed_count)
        log_info("mods: %s: %d Lua mod(s) loaded, %d failed, %d blocks, %d items, %d mobs, %d dimensions, %d screens"
                 " (main menu -> Mods for the list)",
                 g_mods_dir, g_mod_count, g_failed_count, g_block_def_count, g_item_def_count,
                 g_entity_def_count, g_dim_def_count, g_gui_def_count);
    else if (!file_exists(g_mods_dir))
        log_info("mods: no Lua mods loaded: %s does not exist (create it and put a mod directory, .zip or .jar in it)",
                 g_mods_dir);
    else if (g_jar_count)
        log_info("mods: no Lua mods loaded from %s (%d Forge .jar file(s) there, which the Forge layer handles)",
                 g_mods_dir, g_jar_count);
    else
        log_info("mods: no Lua mods loaded: %s is empty", g_mods_dir);
}

void mods_start(struct Game *g) {
    (void)g;
    if (!g_active) return;
    modlua_lifecycle("ready");
}

void mods_shutdown(void) {
    if (!g_active) return;
    modlua_lifecycle("shutdown");
    modlua_close();
    for (int i = 0; i < g_mod_count; i++) if (g_mods[i].zip) zip_close(g_mods[i].zip);
    g_mod_count = 0;
    g_active = 0;
    assets_set_fallback(NULL, NULL, NULL);
    mods_listeners_clear();
}
