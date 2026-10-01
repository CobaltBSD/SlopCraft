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
#include "crafting.h"      /* crafting_mods_clear */
#include "gen_biome.h"     /* feature_minable, LEG, MINABLE_*: a mod's ores */
#include "mods.h"
#include "sound.h"
#include "net.h"           /* NetMutex: the bus lock */
#include "assets.h"
#include "advancements.h"   /* g_adv_namespaces_hook */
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
#include <math.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <pthread.h>
#endif

#define MAX_MODS 64
/* Forge mods are loaded by the layer; here they are only resources and names, and a modpack has hundreds */
#define MAX_FORGE_SOURCES 512
#define MAX_MOD_FILES 512
#define MAX_DEPS 16
#define MAX_MOD_BLOCKS 1024
#define MAX_MOD_ITEMS 2048
#define MAX_MOD_ENTITIES 256
#define MAX_MOD_DIMENSIONS 16
#define MAX_MOD_GUIS 32

typedef struct Mod {
    char id[64];
    char name[128];
    char version[32];
    char description[256];
    char entry[128];              /* the Lua file, relative to the mod root */
    char coremod[128];            /* mod.json "coremod": a Lua file run before every mod's entry point, "" = none */
    char path[1024];              /* the directory, or the .zip */
    Zip *zip;                     /* non-NULL for a .zip mod */
    char deps[MAX_DEPS][64];
    int dep_optional[MAX_DEPS];
    int dep_count;
    int loaded;
    int forge;                    /* a Forge mod's jar: its files are under assets/<id>/, Forge's layout */
} Mod;

static Mod g_mods[MAX_MODS];
/* Forge mods' jars, as asset sources only: the Forge layer loads the mods themselves (src/forge), and they are
 * listed on the Mods screen through it, so they are kept apart from the Lua mods and counted separately. */
static Mod g_forge_sources[MAX_FORGE_SOURCES];
static int g_forge_source_count;
static int g_mod_count;

typedef struct { char id[64]; char reason[256]; } FailedMod;
static FailedMod g_failed[MAX_MODS];
static int g_failed_count;

static int g_active;              /* 1 once at least one mod has loaded */
static void world_event(struct World *w, int what);   /* g_mods_world_hook: WorldEvent.Load / Save / Unload */
static void chunk_watch_event(struct World *w, Entity *player, int cx, int cz, int watch);   /* g_mods_chunk_watch_hook */
static int g_disabled;            /* --no-mods */
static char g_jars[MAX_MOD_FILES][128]; /* Forge .jar files seen in the directory, for the summary and the mods screen */
static int g_jar_count;
static char g_mods_dir[1100];

int mods_jar_count(void) { return g_jar_count; }
const char *mods_jar_at(int i) { return (i >= 0 && i < g_jar_count) ? g_jars[i] : NULL; }

int mods_active(void) { return g_active; }
void mods_client_frame(void) { if (g_active) modlua_client_frame(); }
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
    for (int i = 0; i < g_forge_source_count; i++)
        if (!strcmp(g_forge_sources[i].id, id)) return &g_forge_sources[i];
    return NULL;
}

/* A Lua mod may require a Forge mod - an addon naming "ic2" among its dependencies. The Forge layer finds its mods
 * only after the Lua ones have loaded, so what can be known here is whether a .jar in the directory declares that
 * mod id: in its mcmod.info, or, for a jar without one (IndustrialCraft Classic), in a class that carries @Mod and
 * has the id among its constants. A build without the layer loads no jar, so there it never does. */
#ifdef FORGE
static int bytes_find(const uint8_t *hay, size_t n, const uint8_t *needle, size_t k) {
    for (size_t i = 0; k && i + k <= n; i++)
        if (hay[i] == needle[0] && !memcmp(hay + i, needle, k)) return 1;
    return 0;
}

static int jar_declares(const char *path, const char *id) {
    Zip *z = zip_open(path);
    int found = 0;
    size_t len = 0, idn = strlen(id);
    if (!z) return 0;
    char *info = (char *)zip_read(z, "mcmod.info", &len);
    if (info) {
        char *t = xmalloc(len + 1);
        memcpy(t, info, len);
        t[len] = 0;
        JVal *j = json_parse(t);
        JVal *list = j && j->type == J_OBJ ? json_get(j, "modList") : j;
        for (int i = 0; list && list->type == J_ARR && i < list->count && !found; i++)
            found = list->items[i] && list->items[i]->type == J_OBJ && !strcmp(json_str(list->items[i], "modid", ""), id);
        json_free(j);
        free(t);
        free(info);
    }
    /* the class file constant pool's CONSTANT_Utf8 entry for the id: tag 1, a big-endian length, the bytes */
    uint8_t want[80];
    static const char MOD_DESC[] = "Lnet/minecraftforge/fml/common/Mod;";
    if (idn + 3 <= sizeof want) {
        want[0] = 1;
        want[1] = (uint8_t)(idn >> 8);
        want[2] = (uint8_t)idn;
        memcpy(want + 3, id, idn);
    }
    for (int i = 0; !found && idn + 3 <= sizeof want && i < z->count; i++) {
        const char *name = z->entries[i].name;
        size_t nl = name ? strlen(name) : 0;
        if (nl < 7 || strcmp(name + nl - 6, ".class")) continue;
        uint8_t *c = zip_read(z, name, &len);
        if (!c) continue;
        found = bytes_find(c, len, (const uint8_t *)MOD_DESC, sizeof MOD_DESC - 1) && bytes_find(c, len, want, idn + 3);
        free(c);
    }
    zip_close(z);
    return found;
}

static int forge_jar_mod(const char *id) {
    static struct { char id[64]; int found; } cache[32];
    static int cached;
    char path[512];
    for (int i = 0; i < cached; i++) if (!strcmp(cache[i].id, id)) return cache[i].found;
    int found = 0;
    for (int i = 0; i < g_jar_count && i < MAX_MOD_FILES && !found; i++) {
        snprintf(path, sizeof path, "%s/%s", g_mods_dir, g_jars[i]);
        found = jar_declares(path, id);
    }
    if (cached < 32) { snprintf(cache[cached].id, sizeof cache[0].id, "%s", id); cache[cached++].found = found; }
    return found;
}
#else
static int forge_jar_mod(const char *id) { (void)id; return 0; }
#endif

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
    snprintf(m->coremod, sizeof m->coremod, "%s", json_str(j, "coremod", ""));
    if (strstr(m->coremod, "..")) { fail(m->id, "\"coremod\" may not contain .."); json_free(j); return 0; }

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
                if (!dep && forge_jar_mod(g_mods[i].deps[d])) continue;     /* a Forge mod's, loaded after these */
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
    /* a Forge jar keeps a mod's resources under assets/<modid>/, where a Lua mod keeps them under assets/ */
    if (m->forge && !strncmp(rel, "assets/", 7)) {
        snprintf(p, sizeof p, "assets/%s/%s", m->id, rel + 7);
        return m->zip ? zip_read(m->zip, p, len) : NULL;
    }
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

/* The texture variant_textures gives a state ("cond:texture;..."; cond "k=v[,k=v]", every pair true), or NULL */
static const char *variant_texture(const ModBlockDef *d, BState s, char *out, size_t cap) {
    const char *p = d->variant_textures;
    char variant[256];
    block_property_string(s, NULL, variant, sizeof variant);
    while (*p) {
        const char *semi = strchr(p, ';'), *colon = strchr(p, ':');
        size_t n = semi ? (size_t)(semi - p) : strlen(p);
        if (colon && colon < p + n) {
            char cond[256];
            size_t cn = (size_t)(colon - p);
            int all = 1;
            if (cn >= sizeof cond) cn = sizeof cond - 1;
            memcpy(cond, p, cn);
            cond[cn] = 0;
            for (char *tok = strtok(cond, ","); tok; tok = strtok(NULL, ",")) {
                /* "k=v" is in the variant as a whole item: at its start or after a comma, then a comma or the end */
                size_t tl = strlen(tok);
                const char *hit = variant;
                int found = 0;
                while ((hit = strstr(hit, tok)) != NULL) {
                    if ((hit == variant || hit[-1] == ',') && (hit[tl] == 0 || hit[tl] == ',')) { found = 1; break; }
                    hit += tl;
                }
                if (!found) { all = 0; break; }
            }
            if (all) {
                size_t tn = n - cn - 1;
                if (tn >= cap) tn = cap - 1;
                memcpy(out, colon + 1, tn);
                out[tn] = 0;
                return out;
            }
        }
        p += n;
        if (*p == ';') p++;
    }
    return NULL;
}

/* A block with properties and no blockstate file of its own: every variant, each with the block's model (or the
 * per-variant one variant_textures names), turned the way vanilla's orientable blocks are for a "facing" */
static uint8_t *generated_variants(const Mod *m, const ModBlockDef *d, const Block *b, size_t *len) {
    Buf out = {0};
    buf_push(&out, "{\"variants\":{", 13);
    for (int i = 0; i < b->state_count; i++) {
        BState s = BS_MAKE(b->id, i);
        char variant[256], tex[96], entry[640], rot[32] = "";
        const char *vt = variant_texture(d, s, tex, sizeof tex);
        const Property *facing = NULL;
        block_property_string(s, NULL, variant, sizeof variant);
        for (int k = 0; k < b->prop_count; k++) if (!strcmp(b->props[k]->name, "facing")) facing = b->props[k];
        if (facing) {
            const char *f = bs_value_name(s, facing);
            if (!strcmp(f, "east")) snprintf(rot, sizeof rot, ",\"y\":90");
            else if (!strcmp(f, "south")) snprintf(rot, sizeof rot, ",\"y\":180");
            else if (!strcmp(f, "west")) snprintf(rot, sizeof rot, ",\"y\":270");
            else if (!strcmp(f, "up")) snprintf(rot, sizeof rot, ",\"x\":270");
            else if (!strcmp(f, "down")) snprintf(rot, sizeof rot, ",\"x\":90");
        }
        if (vt) snprintf(entry, sizeof entry, "%s\"%s\":{\"model\":\"%s/%s__%s\"%s}", i ? "," : "", variant, m->id, d->name, vt, rot);
        else snprintf(entry, sizeof entry, "%s\"%s\":{\"model\":\"%s/%s\"%s}", i ? "," : "", variant, m->id, d->name, rot);
        buf_push(&out, entry, strlen(entry));
    }
    buf_push(&out, "}}", 3);
    if (len) *len = out.len - 1;
    return out.data;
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
        if (d->java > 0) return NULL;   /* a Forge block's models come from its Java side (ModelBakeEvent) */
        if (d->props[0] && d->id >= 0 && BLOCKS[d->id]) return generated_variants(m, d, BLOCKS[d->id], len);
        snprintf(buf, sizeof buf, "{\"variants\":{\"normal\":{\"model\":\"%s/%s\"}}}", m->id, d->name);
        return dup_text(buf, len);
    }
    if (!strncmp(path, "models/block/", 13)) {
        const ModBlockDef *d;
        const char *tex, *sep;
        char base[64];
        name = path + 13;
        /* "<block>__<texture>": one of a block's per-variant models (generated_variants) */
        if ((sep = strstr(name, "__")) != NULL && (size_t)(sep - name) < sizeof base) {
            memcpy(base, name, (size_t)(sep - name));
            base[sep - name] = 0;
            if (!(d = block_def(m->id, base))) return NULL;
            tex = sep + 2;
        } else {
            if (!(d = block_def(m->id, name))) return NULL;
            tex = d->texture;
        }
        if (d->java > 0) return NULL;
        snprintf(buf, sizeof buf, "{\"parent\":\"block/cube_all\",\"textures\":{\"all\":\"blocks/%s/%s\"}}",
                 m->id, tex);
        return dup_text(buf, len);
    }
    if (!strncmp(path, "models/item/", 12)) {
        const ModItemDef *it;
        const ModBlockDef *d;
        name = path + 12;
        if ((d = block_def(m->id, name)) != NULL) {
            if (d->java > 0) return NULL;
            /* the item form of a mod block: vanilla renders an ItemBlock with the block's own model */
            snprintf(buf, sizeof buf, "{\"parent\":\"block/%s/%s\"}", m->id, d->name);
            return dup_text(buf, len);
        }
        if (!(it = item_def(m->id, name)) || it->java > 0) return NULL;
        snprintf(buf, sizeof buf, "{\"parent\":\"item/generated\",\"textures\":{\"layer0\":\"items/%s/%s\"}}",
                 m->id, it->texture);
        return dup_text(buf, len);
    }
    return NULL;
}

uint8_t *(*g_mods_pack_read_hook)(const char *ns, const char *path, size_t *len);
int g_mods_pack_count;
static uint8_t *pack_read(const char *ns, const char *path, size_t *len) {
    return g_mods_pack_count > 0 && g_mods_pack_read_hook ? g_mods_pack_read_hook(ns, path, len) : NULL;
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
        for (int i = 0; i < g_forge_source_count; i++) {
            size_t n = 0;
            char p[256];
            uint8_t *t;
            snprintf(p, sizeof p, "assets/%s", path);
            if (!(t = mod_read(&g_forge_sources[i], p, &n))) continue;
            buf_push(&b, t, n);
            buf_push(&b, "\n", 1);
            free(t);
        }
        {
            size_t n = 0;
            uint8_t *t = pack_read("*", path, &n);
            if (t) { buf_push(&b, t, n); buf_push(&b, "\n", 1); free(t); }
        }
        if (!b.len) { buf_free(&b); return NULL; }
        buf_push(&b, "", 1);
        if (len) *len = b.len - 1;
        return b.data;
    }

    /* a mod's own namespace, for code that asks for it directly */
    if (ns && *ns && strcmp(ns, "minecraft") && (m = mod_by_id(ns)) != NULL) {
        snprintf(rel, sizeof rel, "assets/%s", path);
        if ((d = pack_read(ns, path, len)) != NULL) return d;
        if ((d = mod_read(m, rel, len)) != NULL) return d;
        return generated_json(m, path, len);
    }
    if (!ns || !strcmp(ns, "minecraft")) {
        if (!split_mod_path(path, &m, rel, sizeof rel)) return NULL;
        if ((d = pack_read(m->id, rel + 7, len)) != NULL) return d;
        if ((d = mod_read(m, rel, len)) != NULL) return d;
        return generated_json(m, rel + 7 /* skip "assets/" */, len);
    }
    /* a domain no mod has: only a pack can */
    return pack_read(ns, path, len);
}

/* assets_list's mod half. The atlas stitcher finds item textures by listing models/item/, so a mod item whose
 * model is generated has to appear in that listing or its texture never reaches the atlas and the item renders
 * with the missing-texture checkerboard. */
static void mod_asset_list(void *ctx, const char *ns, const char *dir_prefix, AssetVisitor fn, void *fn_ctx) {
    char rel[256];
    (void)ctx;
    /* a Forge mod's own namespace: what its jar has under assets/<modid>/ (its advancements, its functions) */
    if (ns && *ns && strcmp(ns, "minecraft")) {
        for (int i = 0; i < g_forge_source_count; i++) {
            const Mod *m = &g_forge_sources[i];
            char pre[300];
            size_t base, pl;
            if (strcmp(m->id, ns) || !m->zip) continue;
            base = (size_t)snprintf(pre, sizeof pre, "assets/%s/", ns);
            snprintf(pre + base, sizeof pre - base, "%s", dir_prefix ? dir_prefix : "");
            pl = strlen(pre);
            for (int k = 0; k < m->zip->count; k++) {
                const char *n = m->zip->entries[k].name;
                size_t nl = n ? strlen(n) : 0;
                if (nl > pl && !strncmp(n, pre, pl) && n[nl - 1] != '/') fn(fn_ctx, n + base);
            }
        }
        return;
    }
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
    /* the rest of vanilla's materials, which a Forge block names exactly (slopcraft.forge.Registrar.materialName) */
    {"air", &MAT_AIR}, {"grass", &MAT_GRASS}, {"anvil", &MAT_ANVIL}, {"water", &MAT_WATER}, {"lava", &MAT_LAVA},
    {"leaves", &MAT_LEAVES}, {"vine", &MAT_VINE}, {"sponge", &MAT_SPONGE}, {"fire", &MAT_FIRE},
    {"circuits", &MAT_CIRCUITS}, {"carpet", &MAT_CARPET}, {"redstone_light", &MAT_REDSTONE_LIGHT}, {"tnt", &MAT_TNT},
    {"coral", &MAT_CORAL}, {"packed_ice", &MAT_PACKED_ICE}, {"snow", &MAT_SNOW}, {"crafted_snow", &MAT_CRAFTED_SNOW},
    {"cactus", &MAT_CACTUS}, {"gourd", &MAT_GOURD}, {"dragon_egg", &MAT_DRAGON_EGG}, {"portal", &MAT_PORTAL},
    {"cake", &MAT_CAKE}, {"web", &MAT_WEB}, {"piston", &MAT_PISTON}, {"barrier", &MAT_BARRIER},
    {"structure_void", &MAT_STRUCTURE_VOID},
};
static const char *const SOUND_NAMES[SOUND_COUNT] = {
    "wood", "ground", "plant", "stone", "metal", "glass", "cloth", "sand", "snow", "ladder", "anvil", "slime"
};

/* A Forge mod's own Material ("~<identity>:" and its properties, slopcraft.forge.Registrar.materialName): a material
 * of its own here too, since vanilla's checks compare a Material's identity, with the mod's properties. */
#define MAX_MOD_MATERIALS 32
static Material g_mod_materials[MAX_MOD_MATERIALS];
static char g_mod_material_names[MAX_MOD_MATERIALS][48];
static int g_mod_material_count;
#define N_MATERIALS ((int)(sizeof MATERIALS / sizeof MATERIALS[0]))

static const Material *material_at(int index) {
    if (index >= 0 && index < N_MATERIALS) return MATERIALS[index].m;
    if (index >= N_MATERIALS && index < N_MATERIALS + g_mod_material_count) return &g_mod_materials[index - N_MATERIALS];
    return &MAT_ROCK;
}

int mods_material_index(const char *name) {
    for (size_t i = 0; i < sizeof MATERIALS / sizeof MATERIALS[0]; i++)
        if (!strcmp(MATERIALS[i].name, name)) return (int)i;
    if (name[0] == '~') {
        const char *c = strchr(name, ':');
        for (int i = 0; i < g_mod_material_count; i++) if (!strcmp(g_mod_material_names[i], name)) return N_MATERIALS + i;
        if (!c || strlen(c + 1) < 10 || g_mod_material_count == MAX_MOD_MATERIALS) return -1;
        Material *m = &g_mod_materials[g_mod_material_count];
        snprintf(g_mod_material_names[g_mod_material_count], sizeof g_mod_material_names[0], "%s", name);
        const char *f = c + 1;
        m->name = g_mod_material_names[g_mod_material_count];
        m->liquid = f[0] == '1'; m->solid = f[1] == '1'; m->blocks_light = f[2] == '1'; m->blocks_movement = f[3] == '1';
        m->translucent = f[4] == '1'; m->requires_tool = f[5] == '1'; m->replaceable = f[6] == '1'; m->opaque = f[7] == '1';
        m->push_reaction = (uint8_t)(f[8] - '0'); m->flammable = f[9] == '1';
        return N_MATERIALS + g_mod_material_count++;
    }
    return -1;
}
int mods_sound_index(const char *name) {
    for (int i = 0; i < SOUND_COUNT; i++)
        if (!strcmp(SOUND_NAMES[i], name)) return i;
    return -1;
}
const char *mods_material_name(int index) {
    if (index >= N_MATERIALS && index < N_MATERIALS + g_mod_material_count) return g_mod_material_names[index - N_MATERIALS];
    return index >= 0 && index < (int)(sizeof MATERIALS / sizeof MATERIALS[0]) ? MATERIALS[index].name : "rock";
}
const char *mods_sound_name(int index) { return index >= 0 && index < SOUND_COUNT ? SOUND_NAMES[index] : "stone"; }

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

static ModCreativeItem *g_creative_items;
static int g_creative_cap;
Nbt *nbt_clone(const Nbt *t);   /* item.c */
/* the items whose creative entries are their subtypes (mods_creative_subtypes) */
typedef struct { int item_id, count; int *damage; Nbt **tag; } Subtypes;
static Subtypes *g_subtypes;
static int g_subtype_count, g_subtype_cap;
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
static int g_block_item_done[MAX_MOD_BLOCKS];   /* its item form exists: registration runs more than once */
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

/* The id a queued block will have, by its full name ("mod:name"): a Forge block asks for the id Forge gave it,
 * and its ItemBlock is queued in the same pass, before either is registered. -1 when no queued block has the name
 * or it has no id of its own yet. */
int mods_queued_block_id(const char *full) {
    for (int i = 0; i < g_block_def_count; i++) {
        const ModBlockDef *d = &g_block_defs[i];
        size_t n = strlen(d->mod);
        if (strncmp(full, d->mod, n) || full[n] != ':' || strcmp(full + n + 1, d->name)) continue;
        return d->id >= 0 ? d->id : d->want_id > 0 ? d->want_id : -1;
    }
    return -1;
}

int mods_queue_item(const ModItemDef *def, const char **err) {
    int tab;
    if (g_item_def_count >= MAX_MOD_ITEMS) { *err = "too many mod items"; return 0; }
    if (!valid_id(def->name)) { *err = "item name must be lower-case letters, digits and _"; return 0; }
    /* A Forge item may have a block's name, as it may in Forge: the two registries are separate there (an ItemBlock
     * has its block's name; Twilight Forest's trophy item is not an ItemBlock but shares the trophy block's name).
     * Only another item of the same name is a clash for it. */
    if (def->java > 0) {
        for (int i = 0; i < g_item_def_count; i++)
            if (!strcmp(g_item_defs[i].mod, def->mod) && !strcmp(g_item_defs[i].name, def->name)) { *err = "an item of that name is already registered"; return 0; }
    } else if (name_taken(def->mod, def->name)) { *err = "a block or item of that name is already registered"; return 0; }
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
    /* a Forge entity with no vanilla ancestor the engine runs is its Java's alone (ETF_JAVA) */
    if (!(def->java > 0 && !def->base[0]) && !entity_type_by_name(def->base)) { *err = "base is not an entity type"; return 0; }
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

/* world.c's view of a mod dimension's provider: hasSkyLight, isSurfaceWorld, getFogColor; -1 for no such dimension */
static int mod_dimension_info(int dim, int what) {
    const ModDimensionDef *d = mods_dimension_by_id(dim);
    if (!d) return -1;
    switch (what) {
    case WORLD_DIM_HAS_SKY: return d->has_sky != 0;
    case WORLD_DIM_SURFACE: return d->surface != 0;
    case WORLD_DIM_CELESTIAL: return d->celestial_fixed ? (int)(d->celestial * 1000000.0f) : -1;
    default: return d->fog_color;
    }
}

void mods_dimension_set_celestial(int dim, float angle) {
    for (int i = 0; i < g_dim_def_count; i++)
        if (g_dim_defs[i].id == dim) { g_dim_defs[i].celestial_fixed = angle >= 0.0f; g_dim_defs[i].celestial = angle; }
}

float mods_dimension_celestial(int dim) {
    const ModDimensionDef *d = mods_dimension_by_id(dim);
    return d && d->celestial_fixed ? d->celestial : -1.0f;
}

/* sound.c's view of IResourceManager.getResourceDomains: every loaded mod's own namespace, the Lua mods' and the
 * Forge mods' jars (a mod's sounds.json is in it) */
static int mod_asset_domains(const char **out, int max) {
    int n = 0;
    if (!g_active) return 0;
    for (int i = 0; i < g_mod_count && n < max; i++) if (g_mods[i].loaded) out[n++] = g_mods[i].id;
    for (int i = 0; i < g_forge_source_count && n < max; i++) out[n++] = g_forge_sources[i].id;
    return n;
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

const ModEntityDef *mods_entity_def_by_java(int handle) {
    for (int i = 0; i < g_entity_def_count; i++) if (handle > 0 && g_entity_defs[i].java == handle) return &g_entity_defs[i];
    return NULL;
}

void mods_entity_set_tracking(const char *mod, const char *name, int range, int freq, int velocity) {
    for (int i = 0; i < g_entity_def_count; i++) {
        ModEntityDef *d = &g_entity_defs[i];
        if (strcmp(d->mod, mod) || strcmp(d->name, name)) continue;
        d->track_range = range;
        d->track_freq = freq;
        d->track_velocity = velocity;
    }
}

void mods_entity_set_java_render(const char *mod, const char *name, int on) {
    for (int i = 0; i < g_entity_def_count; i++) {
        ModEntityDef *d = &g_entity_defs[i];
        if (!strcmp(d->mod, mod) && !strcmp(d->name, name)) d->java_render = on;
    }
}

void mods_entity_set_overrides(const char *mod, const char *name, int mask) {
    for (int i = 0; i < g_entity_def_count; i++) {
        ModEntityDef *d = &g_entity_defs[i];
        if (!strcmp(d->mod, mod) && !strcmp(d->name, name)) d->overrides = mask;
    }
}

void (*g_forge_sim_type_hook)(const EntityType *t, const ModEntityDef *d);

void mods_entity_set_sim(const char *mod, const char *name, int flags) {
    for (int i = 0; i < g_entity_def_count; i++) {
        ModEntityDef *d = &g_entity_defs[i];
        if (!strcmp(d->mod, mod) && !strcmp(d->name, name)) { d->sim = flags & 0xFFFF; d->parts = (flags >> 16) & 0xFF; }
    }
}

/* a sim's flags as the engine's type has them: what its Java class is, over what its vanilla base was */
static int sim_type_flags(int flags, int sim) {
    flags = (flags & ~ETF_SCRIPTED) | ETF_SIM;
    if (sim & SIM_F_MONSTER) flags |= ETF_MONSTER;
    if (sim & SIM_F_BOSS) flags |= ETF_BOSS;
    if (sim & SIM_F_FIRE) flags |= ETF_IMMUNE_FIRE; else flags &= ~ETF_IMMUNE_FIRE;
    return flags;
}

void mods_entity_set_flags(const char *mod, const char *name, int collidable, int pushable, int solid) {
    for (int i = 0; i < g_entity_def_count; i++) {
        ModEntityDef *d = &g_entity_defs[i];
        if (strcmp(d->mod, mod) || strcmp(d->name, name)) continue;
        d->collidable = collidable;
        d->pushable = pushable;
        d->solid = solid;
    }
}

/* the vt of an entity of a mod's own kind: what its class answers (Registrar reads it from an instance) - whether
 * the crosshair can pick it (a boat to ride), whether it is pushed, whether it is solid for others */
static int java_collidable(const Entity *e) {
    const ModEntityDef *d = e->type ? mods_entity_def_by_id(e->type->legacy_id) : NULL;
    return d && d->collidable && !e->isDead;
}
static int java_pushable(const Entity *e) {
    const ModEntityDef *d = e->type ? mods_entity_def_by_id(e->type->legacy_id) : NULL;
    return d && d->pushable;
}
static int java_solid_box(Entity *e, AABB *out) {
    const ModEntityDef *d = e->type ? mods_entity_def_by_id(e->type->legacy_id) : NULL;
    if (!d || !d->solid) return 0;
    *out = e->bb;
    return 1;
}
static const EntityVT JAVA_VT = {
    .can_be_collided_with = java_collidable,
    .can_be_pushed = java_pushable,
    .solid_box = java_solid_box,
};

/* entity.h g_mods_entity_base_hook: the vanilla type a mod type was made from */
static const char *mods_entity_base(const EntityType *t) {
    const ModEntityDef *d = t ? mods_entity_def_by_id(t->legacy_id) : NULL;
    if (!d || !d->base[0]) return NULL;
    return !strncmp(d->base, "minecraft:", 10) ? d->base + 10 : d->base;
}

/* entity.h g_mods_entity_tracking_hook: an ETF_JAVA type's EntityRegistry numbers */
static int mods_entity_tracking(const EntityType *t, int *range, int *freq, int *velocity) {
    const ModEntityDef *d = t ? mods_entity_def_by_id(t->legacy_id) : NULL;
    if (!d || d->track_range <= 0) return 0;
    *range = d->track_range;
    *freq = d->track_freq > 0 ? d->track_freq : 1;
    *velocity = d->track_velocity;
    return 1;
}

void mods_register_entities(void) {
    int next = MOD_ENTITY_ID_FIRST;
    if (!g_active) return;
    /* this runs again for the Forge layer's late registrations: carry on from the ids the first pass gave out */
    for (int i = 0; i < g_entity_def_count; i++) if (g_entity_defs[i].legacy_id >= next) next = g_entity_defs[i].legacy_id + 1;
    for (int i = 0; i < g_entity_def_count; i++) {
        ModEntityDef *d = &g_entity_defs[i];
        const EntityType *base = entity_type_by_name(d->base), *added;
        EntityType t;
        char full[160], old[160];
        if (d->legacy_id >= 0) continue;
        snprintf(full, sizeof full, "%s:%s", d->mod, d->name);
        if (d->old_name[0]) snprintf(old, sizeof old, "%s", d->old_name);
        else snprintf(old, sizeof old, "%s.%s", d->mod, d->name);
        if (!base && d->java > 0 && !d->base[0]) {
            /* an entity of the mod's own kind: no vanilla behaviour, the Java class ticks, saves and draws it */
            memset(&t, 0, sizeof t);
            t.legacy_id = next;
            t.name = xstrdup(full);
            t.old_name = xstrdup(old);
            t.width = d->width > 0.0f ? d->width : 0.5f;
            t.height = d->height > 0.0f ? d->height : 0.5f;
            t.category = CAT_MISC;
            t.kind = ENT_MISC;
            t.flags = ETF_SCRIPTED | ETF_JAVA;
            if (d->sim) t.flags = sim_type_flags(t.flags, d->sim);
            t.vt = &JAVA_VT;
            added = entity_type_register_mod(&t, NULL);
            if (!added) { fail(d->mod, "entity \"%s\" could not be registered (table full or name taken)", d->name); continue; }
            d->legacy_id = next++;
            if (d->sim && g_forge_sim_type_hook) g_forge_sim_type_hook(added, d);
            continue;
        }
        if (!base) { fail(d->mod, "entity \"%s\": unknown base type \"%s\"", d->name, d->base); continue; }
        t = *base;
        t.legacy_id = next;
        t.name = xstrdup(full);
        t.old_name = xstrdup(old);         /* the translation key is entity.<old name>.name */
        t.width = d->width > 0.0f ? d->width : base->width;
        t.height = d->height > 0.0f ? d->height : base->height;
        t.category = d->category;
        t.flags = d->flags ? d->flags : base->flags;
        t.egg_primary = d->egg_primary;
        t.egg_secondary = d->egg_secondary;
        t.loot_table = NULL;               /* a mod mob drops what its Lua on_death gives it, not the base's loot */
        t.vt = NULL;                       /* entity_type_register_mod takes the base's resolved table */
        if (d->java > 0) t.flags |= ETF_SCRIPTED;   /* its Java onLivingUpdate runs after the base's tick */
        if (d->sim) t.flags = sim_type_flags(t.flags, d->sim);   /* ... or its Java is its whole simulation */
        added = entity_type_register_mod(&t, base);
        if (!added) { fail(d->mod, "entity \"%s\" could not be registered (table full or name taken)", d->name); continue; }
        d->legacy_id = next++;
        if (d->sim && g_forge_sim_type_hook) g_forge_sim_type_hook(added, d);
    }
}

/* entity_create's tail, for a mod type only: the base's constructor has just registered the base's attributes, so
 * this is EntityLivingBase.applyEntityAttributes followed by the subclass's own setBaseValue calls - which is
 * where a Forge mob that extends EntityZombie puts its health and speed too. */
/* A Forge entity's attributes are whatever its applyEntityAttributes set (forge_bridge.c asks the Java class once
 * per type); its per-tick overrides run through g_mods_entity_tick_hook, which forge_bridge.c also sets. */
void (*g_forge_entity_created_hook)(int handle, struct Entity *e);

static void mod_entity_created(struct Entity *e) {
    const ModEntityDef *d;
    if (!g_active || !e || !e->type) return;
    d = mods_entity_def_by_id(e->type->legacy_id);
    /* a multi-part entity's parts take the ids after its own, as their constructors run in its (IEntityMultiPart) */
    if (d && d->parts > 0) entity_reserve_ids(d->parts);
    if (!d || !e->lv) return;
    if (d->java > 0) { if (g_forge_entity_created_hook) g_forge_entity_created_hook(d->java, e); return; }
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
    snprintf(file, (size_t)flen, "%s/%s", d->mod, d->name);
    /* a Forge block's models are its own baked ones (mods_models.c), whatever its synthetic meta property says */
    if (d->java > 0) snprintf(variant, (size_t)vlen, "normal");
    else block_property_string(s, NULL, variant, vlen);
    return 1;
}

/* A mod block's states are its metadata values (ModBlockDef.props: at most 16 of them) */
static BState mod_state_from_meta(const Block *b, int meta) {
    return b->state_count <= 16 && meta >= 0 && meta < b->state_count ? BS_MAKE(b->id, meta) : b->default_state;
}
static int mod_meta_from_state(const Block *b, BState s) { return b->state_count <= 16 ? BS_INDEX(s) & 15 : 0; }

/* ---- the behaviour: the front end that registered the block answers (mods.h, ModBlockHooks) */
static ModBlockHooks g_block_hooks[2];
static int g_block_hooks_set[2];

void mods_block_hooks(int forge, const ModBlockHooks *h) {
    g_block_hooks[forge ? 1 : 0] = *h;
    g_block_hooks_set[forge ? 1 : 0] = 1;
}

static const ModBlockHooks *bhooks(const Block *b, uint32_t bit) {
    const ModBlockDef *d = (const ModBlockDef *)b->data;
    int f = d->java > 0;
    return (d->callbacks & bit) && g_block_hooks_set[f] ? &g_block_hooks[f] : NULL;
}
#define BDEF(b) ((const ModBlockDef *)(b)->data)

int (*g_forge_bonemeal_hook)(struct World *w, struct Entity *player, int x, int y, int z, int hand);

int mods_block_bonemeal(World *w, int x, int y, int z) {
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    if (!mods_block_def(BS_ID(s)) || !b->data) return 0;
    const ModBlockHooks *h = bhooks(b, MOD_BCB_GROWABLE);
    if (!h || !h->grow) return 0;
    mods_lock();
    int r = h->grow(h->ctx, BDEF(b), w, x, y, z, s);
    mods_unlock();
    return r > 0;
}

static BState mod_state_for_placement(const Block *b, World *w, int x, int y, int z, Facing face, float hx, float hy,
                                      float hz, int meta, Entity *placer) {
    const ModBlockHooks *h = bhooks(b, MOD_BCB_PLACEMENT);
    if (h && h->placement) {
        uint32_t s;
        mods_lock();
        s = h->placement(h->ctx, BDEF(b), w, x, y, z, (int)face, hx, hy, hz, meta, placer);
        mods_unlock();
        if (s && BS_ID(s) == b->id) return s;
    }
    return BLOCK_BASE.state_for_placement(b, w, x, y, z, face, hx, hy, hz, meta, placer);
}

static void mod_on_placed_by(const Block *b, World *w, int x, int y, int z, BState s, Entity *placer, ItemStack *stack) {
    const ModBlockHooks *h = bhooks(b, MOD_BCB_PLACED_BY);
    BLOCK_BASE.on_placed_by(b, w, x, y, z, s, placer, stack);
    if (h && h->placed_by) { mods_lock(); h->placed_by(h->ctx, BDEF(b), w, x, y, z, s, placer, stack); mods_unlock(); }
}

static int mod_on_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *player, int hand,
                            Facing face, float hx, float hy, float hz) {
    const ModBlockHooks *h = bhooks(b, MOD_BCB_ACTIVATED);
    int r;
    if (!h || !h->activated) return BLOCK_BASE.on_activated(b, w, x, y, z, s, player, hand, face, hx, hy, hz);
    mods_lock();
    r = h->activated(h->ctx, BDEF(b), w, x, y, z, s, player, hand, (int)face, hx, hy, hz);
    mods_unlock();
    return r;
}

static void mod_on_clicked(const Block *b, World *w, int x, int y, int z, Entity *player) {
    const ModBlockHooks *h = bhooks(b, MOD_BCB_CLICKED);
    if (!h || !h->clicked) { BLOCK_BASE.on_clicked(b, w, x, y, z, player); return; }
    mods_lock();
    h->clicked(h->ctx, BDEF(b), w, x, y, z, player);
    mods_unlock();
}

static void mod_neighbor_changed(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx,
                                 int fy, int fz) {
    const ModBlockHooks *h = bhooks(b, MOD_BCB_NEIGHBOR);
    if (!h || !h->neighbor) { BLOCK_BASE.neighbor_changed(b, s, w, x, y, z, from, fx, fy, fz); return; }
    mods_lock();
    h->neighbor(h->ctx, BDEF(b), w, x, y, z, s, from ? from->id : 0, fx, fy, fz);
    mods_unlock();
}

static void mod_tick_kind(const Block *b, World *w, int x, int y, int z, BState s, int kind) {
    const ModBlockHooks *h = bhooks(b, (uint32_t)kind);
    mods_lock();
    h->tick(h->ctx, BDEF(b), w, x, y, z, s, kind);
    mods_unlock();
}

static void mod_update_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    const ModBlockHooks *h = bhooks(b, MOD_BCB_TICK);
    if (h && h->tick) mod_tick_kind(b, w, x, y, z, s, MOD_BCB_TICK);
    else BLOCK_BASE.update_tick(b, w, x, y, z, s, r);
}

static void mod_random_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    const ModBlockHooks *h = bhooks(b, MOD_BCB_RANDOM);
    if (h && h->tick) mod_tick_kind(b, w, x, y, z, s, MOD_BCB_RANDOM);
    else BLOCK_BASE.random_tick(b, w, x, y, z, s, r);
}

static void mod_display_tick(const Block *b, BState s, World *w, int x, int y, int z, JRandom *r) {
    const ModBlockHooks *h = bhooks(b, MOD_BCB_DISPLAY);
    if (h && h->tick) mod_tick_kind(b, w, x, y, z, s, MOD_BCB_DISPLAY);
    else BLOCK_BASE.random_display_tick(b, s, w, x, y, z, r);
}

static int mod_tick_rate(const Block *b, World *w) {
    return BDEF(b)->tick_rate > 0 ? BDEF(b)->tick_rate : BLOCK_BASE.tick_rate(b, w);
}

static void mod_entity_collision(const Block *b, World *w, int x, int y, int z, BState s, Entity *e) {
    const ModBlockHooks *h = bhooks(b, MOD_BCB_COLLIDE);
    if (!h || !h->entity) { BLOCK_BASE.on_entity_collision(b, w, x, y, z, s, e); return; }
    mods_lock();
    h->entity(h->ctx, BDEF(b), w, x, y, z, s, e, 0);
    mods_unlock();
}

static void mod_entity_walk(const Block *b, World *w, int x, int y, int z, Entity *e) {
    const ModBlockHooks *h = bhooks(b, MOD_BCB_WALK);
    if (!h || !h->entity) { BLOCK_BASE.on_entity_walk(b, w, x, y, z, e); return; }
    mods_lock();
    h->entity(h->ctx, BDEF(b), w, x, y, z, world_get_state(w, x, y, z), e, 1);
    mods_unlock();
}

static void mod_block_added(const Block *b, World *w, int x, int y, int z, BState s) {
    const ModBlockHooks *h = bhooks(b, MOD_BCB_ADDED);
    BLOCK_BASE.on_block_added(b, w, x, y, z, s);
    if (h && h->added) { mods_lock(); h->added(h->ctx, BDEF(b), w, x, y, z, s); mods_unlock(); }
}

static void mod_break_block(const Block *b, World *w, int x, int y, int z, BState s) {
    const ModBlockHooks *h = bhooks(b, MOD_BCB_BROKEN);
    if (h && h->broken) { mods_lock(); h->broken(h->ctx, BDEF(b), w, x, y, z, s); mods_unlock(); }
    BLOCK_BASE.break_block(b, w, x, y, z, s);
}

static int mod_can_provide_power(const Block *b, BState s) {
    return bhooks(b, MOD_BCB_POWER) ? 1 : BLOCK_BASE.can_provide_power(b, s);
}

static int mod_power(const Block *b, BState s, World *w, int x, int y, int z, Facing side, int strong) {
    const ModBlockHooks *h = bhooks(b, MOD_BCB_POWER);
    int r;
    if (!h || !h->power) return strong ? BLOCK_BASE.strong_power(b, s, w, x, y, z, side) : BLOCK_BASE.weak_power(b, s, w, x, y, z, side);
    mods_lock();
    r = h->power(h->ctx, BDEF(b), w, x, y, z, s, (int)side, strong);
    mods_unlock();
    return r < 0 ? 0 : r > 15 ? 15 : r;
}
static int mod_weak_power(const Block *b, BState s, World *w, int x, int y, int z, Facing side) { return mod_power(b, s, w, x, y, z, side, 0); }
static int mod_strong_power(const Block *b, BState s, World *w, int x, int y, int z, Facing side) { return mod_power(b, s, w, x, y, z, side, 1); }

const ModBlockDef *mods_block_def(int block_id) {
    const Block *b = block_id > 0 && block_id < 4096 ? BLOCKS[block_id] : NULL;
    return b && b->cls->model_location == mod_model_location ? (const ModBlockDef *)b->data : NULL;
}

/* ---- properties: "name=v1|v2;name2=..." (mods.h, ModBlockDef.props) */
static int prop_word(const char *s, size_t n) {
    if (!n || n >= 32) return 0;
    for (size_t i = 0; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '_')) return 0;
    return 1;
}

/* Parses spec into out (names and values allocated); the number of properties, -1 with *err set */
static void free_values(const char *const *vals, int vc) {
    for (int v = 0; v < vc; v++) free((void *)vals[v]);
    free((void *)vals);
}

static int parse_props(const char *spec, Property *out, int max, int *states, const char **err) {
    int n = 0, total = 1;
    const char *p = spec;
    while (*p) {
        const char *semi = strchr(p, ';'), *eq = strchr(p, '=');
        size_t len = semi ? (size_t)(semi - p) : strlen(p);
        const char **vals;
        int vc = 0, dup = 0;
        if (!eq || eq >= p + len || !prop_word(p, (size_t)(eq - p))) { *err = "a property is \"name=value|value|...\" of lower-case letters, digits and _"; goto bad; }
        if (n == max) { *err = "too many properties (10 at most)"; goto bad; }
        vals = xcalloc(16, sizeof *vals);
        for (const char *v = eq + 1; v < p + len;) {
            const char *bar = memchr(v, '|', (size_t)(p + len - v));
            size_t vl = bar ? (size_t)(bar - v) : (size_t)(p + len - v);
            if (!prop_word(v, vl) || vc == 16) { free_values(vals, vc); *err = "a property value is lower-case letters, digits and _, 16 values at most"; goto bad; }
            for (int k = 0; k < vc; k++) if (strlen(vals[k]) == vl && !memcmp(vals[k], v, vl)) dup = 1;
            if (dup) { free_values(vals, vc); *err = "a property value is listed twice"; goto bad; }
            vals[vc] = xmalloc(vl + 1);
            memcpy((char *)vals[vc], v, vl);
            ((char *)vals[vc])[vl] = 0;
            vc++;
            v += vl + (bar ? 1 : 0);
        }
        if (vc < 2) { free_values(vals, vc); *err = "a property needs at least two values"; goto bad; }
        for (int k = 0; k < n; k++)
            if (strlen(out[k].name) == (size_t)(eq - p) && !memcmp(out[k].name, p, (size_t)(eq - p))) {
                free_values(vals, vc); *err = "a property is declared twice"; goto bad;
            }
        out[n].name = xmalloc((size_t)(eq - p) + 1);
        memcpy((char *)out[n].name, p, (size_t)(eq - p));
        ((char *)out[n].name)[eq - p] = 0;
        out[n].values = vals;
        out[n].count = vc;
        n++;
        total *= vc;
        if (total > 16) { *err = "more than 16 states: every state of a mod block is a metadata value"; goto bad; }
        p += len;
        if (*p == ';') p++;
    }
    if (states) *states = total;
    return n;
bad:
    for (int k = 0; k < n; k++) {
        free_values(out[k].values, out[k].count);
        free((void *)out[k].name);
    }
    return -1;
}

/* the index of "name=v,name2=v" among b's states (b's properties already set); -1 when it names what b lacks */
static int default_index(const Block *b, const char *defaults) {
    BState s = BS_MAKE(b->id, 0);
    char buf[256];
    snprintf(buf, sizeof buf, "%s", defaults);
    for (char *tok = strtok(buf, ","); tok; tok = strtok(NULL, ",")) {
        char *eq = strchr(tok, '=');
        int found = 0;
        if (!eq) return -1;
        *eq = 0;
        for (int k = 0; k < b->prop_count && !found; k++) {
            if (strcmp(b->props[k]->name, tok)) continue;
            for (int v = 0; v < b->props[k]->count; v++)
                if (!strcmp(b->props[k]->values[v], eq + 1)) { s = bs_with(s, b->props[k], v); found = 1; break; }
        }
        if (!found) return -1;
    }
    return BS_INDEX(s);
}

int mods_props_check(const char *props, const char *defaults, const char **err) {
    Property tmp[MAX_BLOCK_PROPS];
    int states = 1, ok = 1, n = props && *props ? parse_props(props, tmp, MAX_BLOCK_PROPS, &states, err) : 0;
    char buf[256];
    if (n < 0) return 0;
    snprintf(buf, sizeof buf, "%s", defaults ? defaults : "");
    for (char *tok = strtok(buf, ","); tok && ok; tok = strtok(NULL, ",")) {
        char *eq = strchr(tok, '=');
        int found = 0;
        if (eq) {
            *eq = 0;
            for (int k = 0; k < n && !found; k++)
                if (!strcmp(tmp[k].name, tok))
                    for (int v = 0; v < tmp[k].count; v++) if (!strcmp(tmp[k].values[v], eq + 1)) found = 1;
        }
        if (!found) { *err = "the default state names a property or value the block does not have"; ok = 0; }
    }
    for (int k = 0; k < n; k++) {
        free_values(tmp[k].values, tmp[k].count);
        free((void *)tmp[k].name);
    }
    return ok ? states : 0;
}

/* What a mod block is beyond its registration: its properties, its default state, its random ticking */
static void setup_mod_block(Block *b, ModBlockDef *d) {
    if (d->props[0]) {
        Property *props = xcalloc(MAX_BLOCK_PROPS, sizeof *props);
        const Property *ptr[MAX_BLOCK_PROPS];
        const char *err = NULL;
        int n = parse_props(d->props, props, MAX_BLOCK_PROPS, NULL, &err);
        if (n < 0) { fail(d->mod, "block \"%s\": %s", d->name, err); free(props); }
        else {
            for (int i = 0; i < n; i++) ptr[i] = &props[i];
            block_set_properties(b, n, ptr);
            if (d->default_props[0]) {
                int idx = default_index(b, d->default_props);
                if (idx < 0) fail(d->mod, "block \"%s\": its default state is not one of its states", d->name);
                else b->default_state = BS_MAKE(b->id, idx);
            }
        }
    }
    if (d->callbacks & MOD_BCB_RANDOM) b->flags |= BF_TICKS_RANDOMLY;
}

/* A Forge block's drops are its Java getItemDropped / quantityDropped / damageDropped, which is exactly what
 * vanilla's Block.getDrops asks and in the same order (forge_bridge.c). NULL in a build without the Forge layer. */
int (*g_forge_block_drop_hook)(int handle, int what, int meta, int fortune);
int (*g_forge_block_drop_chance_hook)(int handle, struct World *w, int x, int y, int z, uint32_t state, float chance, int fortune);
int (*g_forge_block_harvest_hook)(int handle, struct World *w, int x, int y, int z, uint32_t state, struct Entity *player,
                                  int can_harvest);

static int mod_item_dropped(const Block *b, BState s, JRandom *r, int fortune) {
    const ModBlockDef *d = (const ModBlockDef *)b->data;
    (void)r;
    if (d->java > 0 && g_forge_block_drop_hook)
        return g_forge_block_drop_hook(d->java, 0, b->cls->meta_from_state(b, s), fortune);
    return d->drop[0] ? b->data_int : b->item_id;
}

static int mod_quantity_dropped(const Block *b, BState s, int fortune, JRandom *r) {
    const ModBlockDef *d = (const ModBlockDef *)b->data;
    (void)r;
    if (d->java > 0 && g_forge_block_drop_hook)
        return g_forge_block_drop_hook(d->java, 1, b->cls->meta_from_state(b, s), fortune);
    return d->drop[0] && d->drop_count > 0 ? d->drop_count : 1;
}

static int mod_damage_dropped(const Block *b, BState s) {
    const ModBlockDef *d = (const ModBlockDef *)b->data;
    if (d->java > 0 && g_forge_block_drop_hook)
        return g_forge_block_drop_hook(d->java, 2, b->cls->meta_from_state(b, s), 0);
    return 0;
}

/* Block.isOpaqueCube / isFullCube: a see-through mod block neither hides its neighbours' faces nor blocks the
 * light (block_register takes fullBlock and lightOpacity from the class before the block has its def, so
 * mods_register_blocks settles those two after) */
static int mod_is_opaque_cube(const Block *b, BState s) {
    const ModBlockDef *d = (const ModBlockDef *)b->data;
    (void)s;
    if (d && d->leaves) return !g_leaves_fancy;       /* BlockLeaves.isOpaqueCube: !leavesFancy */
    return !d || d->opaque;
}

/* BlockLeaves.shouldSideBeRendered: with fast graphics the faces between two of the same leaves are not drawn */
int liquid_should_side_render(const Block *b, BState s, World *w, int x, int y, int z, Facing side);   /* blocks_liquids.c */

static int mod_should_side_render(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    const ModBlockDef *d = (const ModBlockDef *)b->data;
    if (d && d->fluid == MOD_FLUID_LIQUID) return liquid_should_side_render(b, s, w, x, y, z, side);
    if (d && d->leaves && !g_leaves_fancy &&
        BS_ID(world_get_state(w, x + FACE_DX[side], y + FACE_DY[side], z + FACE_DZ[side])) == b->id) return 0;
    return block_default_should_side_render(b, s, w, x, y, z, side);
}
static int mod_is_full_cube(const Block *b, BState s) {
    const ModBlockDef *d = (const ModBlockDef *)b->data;
    (void)s;
    return !d || !d->partial;
}

/* ---- what vanilla's code asks of a Forge block's state, beyond its metadata (mods_block_extra) ---- */

typedef struct ForeignProp { char *name; int count; char **values; } ForeignProp;
#define FOREIGN_MAX 12
typedef struct ForeignProps { int n; ForeignProp p[FOREIGN_MAX]; int8_t val[16][FOREIGN_MAX]; } ForeignProps;

static int mod_meta(const Block *b, BState s) { return b->cls->meta_from_state(b, s) & 15; }
static int mod_state_flags(const Block *b, BState s) {
    const ModBlockDef *d = (const ModBlockDef *)b->data;
    return d && d->has_state_flags ? d->state_flags[mod_meta(b, s)] : 0;
}

/* Block.getCollisionBoundingBox: none where the mod's has none (a fluid, a plant); otherwise the block's box */
static int mod_collision_box(const Block *b, BState s, World *w, int x, int y, int z, AABB *out) {
    int f = mod_state_flags(b, s);
    if ((f & MSF_VALID) && (f & MSF_NO_COLLISION)) return 0;
    return block_default_collision_box(b, s, w, x, y, z, out);
}

/* Block.canCollideCheck(state, hitIfLiquid): what a ray stops at (a fluid's source only when it looks for one) */
static int mod_can_collide_check(const Block *b, BState s, int hit_if_liquid) {
    int f = mod_state_flags(b, s);
    if (!(f & MSF_VALID)) return 1;
    return (f & (hit_if_liquid ? MSF_COLLIDE_LIQUID : MSF_COLLIDE)) != 0;
}

/* a mod's BlockLiquid subclass is drawn by vanilla's BlockFluidRenderer and hides its faces as BlockLiquid does */
static RenderType mod_render_type(const Block *b, BState s) {
    const ModBlockDef *d = (const ModBlockDef *)b->data;
    if (d && d->fluid == MOD_FLUID_LIQUID) return RENDER_LIQUID;
    return BLOCK_BASE.render_type(b, s);
}

/* IProperty.equals: vanilla's property p of a Forge block (BlockLiquid.LEVEL of a BlockFluidBase), for block.c */
static int mod_foreign_prop(const Block *b, BState s, const Property *p) {
    const ModBlockDef *d = (const ModBlockDef *)b->data;
    const ForeignProps *f = d ? (const ForeignProps *)d->foreign : NULL;
    if (!f) return -1;
    for (int i = 0; i < f->n; i++) {
        const ForeignProp *q = &f->p[i];
        if (q->count != p->count || strcmp(q->name, p->name)) continue;
        int same = 1;
        for (int j = 0; j < p->count && same; j++) {
            int found = 0;
            for (int k = 0; k < q->count; k++) if (!strcmp(q->values[k], p->values[j])) { found = 1; break; }
            same = found;
        }
        if (!same) continue;
        int v = f->val[mod_meta(b, s)][i];
        if (v < 0 || v >= q->count) return -1;
        for (int j = 0; j < p->count; j++) if (!strcmp(p->values[j], q->values[v])) return j;
        return -1;
    }
    return -1;
}

static void settle_mod_block_extra(Block *b, const ModBlockDef *d);

int (*g_forge_fluid_hook)(int op, const struct Block *b, struct World *w, int x, int y, int z, double *out);

void mods_block_extra(int want_id, const char *props, const char *values, const int *flags, int fluid) {
    ModBlockDef *d = NULL;
    for (int i = 0; i < g_block_def_count; i++)
        if (g_block_defs[i].want_id == want_id || (g_block_defs[i].want_id <= 0 && g_block_defs[i].id == want_id)) { d = &g_block_defs[i]; break; }
    if (!d) return;
    for (int m = 0; m < 16; m++) d->state_flags[m] = (uint8_t)flags[m];
    d->has_state_flags = 1;
    d->fluid = fluid & 15;
    d->fluid_layer = fluid >> 4;     /* the Java block's getRenderLayer + 1 (a fluid's) */
    if (props && props[0]) {
        ForeignProps *f = xcalloc(1, sizeof *f);
        const char *p = props;
        while (*p && f->n < FOREIGN_MAX) {
            const char *semi = strchr(p, ';'), *eq = strchr(p, '=');
            size_t len = semi ? (size_t)(semi - p) : strlen(p);
            if (!eq || eq >= p + len) break;
            ForeignProp *q = &f->p[f->n];
            q->name = xmalloc((size_t)(eq - p) + 1);
            memcpy(q->name, p, (size_t)(eq - p));
            q->name[eq - p] = 0;
            q->values = xcalloc(64, sizeof *q->values);
            for (const char *v = eq + 1; v < p + len && q->count < 64;) {
                const char *bar = memchr(v, '|', (size_t)(p + len - v));
                size_t vl = bar ? (size_t)(bar - v) : (size_t)(p + len - v);
                q->values[q->count] = xmalloc(vl + 1);
                memcpy(q->values[q->count], v, vl);
                q->values[q->count][vl] = 0;
                q->count++;
                v += vl + (bar ? 1 : 0);
            }
            f->n++;
            p += len;
            if (*p == ';') p++;
        }
        /* values: per metadata "i,i,...", ';' between, '-' for a metadata value that is not a state */
        const char *v = values ? values : "";
        for (int m = 0; m < 16; m++) {
            for (int i = 0; i < FOREIGN_MAX; i++) f->val[m][i] = -1;
            for (int i = 0; *v && *v != ';'; i++) {
                if (*v == '-') { v++; break; }
                int n = atoi(v);
                if (i < FOREIGN_MAX) f->val[m][i] = (int8_t)(n >= 0 && n < 128 ? n : -1);
                while (*v && *v != ',' && *v != ';') v++;
                if (*v == ',') v++;
            }
            if (*v == ';') v++;
        }
        d->foreign = f;
    }
    if (d->id > 0) settle_mod_block_extra(BLOCKS[d->id], d);
}
/* what mods_block_extra told of a Forge block, onto the engine's block */
static void settle_mod_block_extra(Block *b, const ModBlockDef *d) {
    if (!b) return;
    if (d->foreign) b->flags |= BF_FOREIGN_PROPS;
    if (d->fluid == MOD_FLUID_LIQUID) b->flags |= BF_MOD_LIQUID;
    if (d->fluid == MOD_FLUID_FORGE) b->flags |= BF_MOD_FLUID;
    if (d->fluid && d->fluid_layer > 0 && d->fluid_layer <= LAYER_COUNT) b->layer = (RenderLayer)(d->fluid_layer - 1);
}

static void settle_mod_block_shape(Block *b, const ModBlockDef *d) {
    if (d->wood) b->flags |= BF_WOOD;
    if (!d->opaque) {
        b->flags &= ~BF_FULL_BLOCK;
        b->light_opacity = 0;
    }
    /* a Forge block's own lightOpacity, which its constructor may have set (BlockLeaves: 1, so that a canopy is
     * in the height map and dims the light under it, as vanilla's leaves do) */
    if (d->light_opacity > 0) b->light_opacity = d->light_opacity - 1;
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
        g_mod_block_class.damage_dropped = mod_damage_dropped;
        g_mod_block_class.state_from_meta = mod_state_from_meta;
        g_mod_block_class.meta_from_state = mod_meta_from_state;
        g_mod_block_class.state_for_placement = mod_state_for_placement;
        g_mod_block_class.on_placed_by = mod_on_placed_by;
        g_mod_block_class.on_activated = mod_on_activated;
        g_mod_block_class.on_clicked = mod_on_clicked;
        g_mod_block_class.neighbor_changed = mod_neighbor_changed;
        g_mod_block_class.update_tick = mod_update_tick;
        g_mod_block_class.random_tick = mod_random_tick;
        g_mod_block_class.random_display_tick = mod_display_tick;
        g_mod_block_class.tick_rate = mod_tick_rate;
        g_mod_block_class.on_entity_collision = mod_entity_collision;
        g_mod_block_class.on_entity_walk = mod_entity_walk;
        g_mod_block_class.on_block_added = mod_block_added;
        g_mod_block_class.break_block = mod_break_block;
        g_mod_block_class.can_provide_power = mod_can_provide_power;
        g_mod_block_class.weak_power = mod_weak_power;
        g_mod_block_class.strong_power = mod_strong_power;
        g_mod_block_class.is_opaque_cube = mod_is_opaque_cube;
        g_mod_block_class.is_full_cube = mod_is_full_cube;
        g_mod_block_class.should_side_render = mod_should_side_render;
        g_mod_block_class.collision_box = mod_collision_box;
        g_mod_block_class.can_collide_check = mod_can_collide_check;
        g_mod_block_class.render_type = mod_render_type;
        g_mod_block_class_ready = 1;
        g_block_foreign_prop_hook = mod_foreign_prop;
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
        if (d->id >= 0) continue;          /* registered by an earlier pass: this runs again for the Forge layer */
        if (d->want_id > 0) {
            /* A Forge block keeps the id Forge's registry gave it, so that the state ids the Java side computes
             * (Block.getStateId) and the engine's legacy ids are the same numbers. */
            if (d->want_id >= 4096 || BLOCKS[d->want_id]) { fail(d->mod, "block id %d for \"%s\" is taken", d->want_id, d->name); continue; }
            snprintf(full, sizeof full, "%s:%s", d->mod, d->name);
            b = block_register(d->want_id, xstrdup(full), mod_block_class(), material_at(d->material), 0);
            b->data = d;
            snprintf(full, sizeof full, "%s.%s", d->mod, d->name);
            b->translation_key = xstrdup(full);
            b->sound = (SoundTypeId)d->sound;
            b->layer = d->leaves ? LAYER_CUTOUT_MIPPED : d->opaque ? LAYER_SOLID : LAYER_CUTOUT;
            if (d->leaves) b->flags |= BF_LEAVES;
            block_set_hardness(b, d->hardness);
            block_set_resistance(b, d->resistance);
            b->light_value = d->light;
            settle_mod_block_shape(b, d);
            setup_mod_block(b, d);
            settle_mod_block_extra(b, d);
            d->id = d->want_id;
            continue;
        }
        while (next < 4096 && BLOCKS[next]) next++;
        if (next >= 4096) { fail(d->mod, "no free block id left for \"%s\"", d->name); continue; }
        /* "examplemod:copper_block": block_by_name strips only "minecraft:", so a mod block is reached by its
         * full name and can never collide with a vanilla one */
        snprintf(full, sizeof full, "%s:%s", d->mod, d->name);
        b = block_register(next, xstrdup(full), mod_block_class(), material_at(d->material), 0);
        b->data = d;
        snprintf(full, sizeof full, "%s.%s", d->mod, d->name);
        b->translation_key = xstrdup(full);
        b->sound = (SoundTypeId)d->sound;
        b->layer = d->opaque ? LAYER_SOLID : LAYER_CUTOUT;
        block_set_hardness(b, d->hardness);
        block_set_resistance(b, d->resistance);
        b->light_value = d->light;   /* 0..15 directly: setLightLevel's float round trip loses a level */
        settle_mod_block_shape(b, d);
        setup_mod_block(b, d);
        d->id = next;
        next++;
    }
}

void mods_register_items(void) {
    if (!g_active) return;
    /* before models_init, which is where the atlas is stitched and the first item model is baked */
    models_set_mod_item_name_resolver(mods_item_model_name);
    /* the item form of every mod block first, so a mod item that drops one can name it. Every pass after the
     * first (the Forge layer registers late) only adds what is new. A Forge block's item is a Forge ItemBlock
     * registered as an item in its own right, so it is not made here. */
    for (int i = 0; i < g_block_def_count; i++) {
        ModBlockDef *d = &g_block_defs[i];
        char full[160], key[160];
        if (d->id < 0 || g_block_item_done[i] || d->java > 0) continue;
        snprintf(full, sizeof full, "%s:%s", d->mod, d->name);
        snprintf(key, sizeof key, "%s.%s", d->mod, d->name);
        item_register_mod(full, key, d->id, 64, 0);
        g_block_item_done[i] = 1;
    }
    for (int i = 0; i < g_item_def_count; i++) {
        ModItemDef *d = &g_item_defs[i];
        char full[160], key[160];
        if (d->id >= 0) continue;
        snprintf(full, sizeof full, "%s:%s", d->mod, d->name);
        snprintf(key, sizeof key, "%s.%s", d->mod, d->name);
        /* a Forge item names the block it places (an ItemBlock), and its use is always Java's */
        d->id = item_register_mod(full, key, d->block_id, d->max_stack > 0 ? d->max_stack : 64, d->has_use || d->java > 0);
        if (d->id >= 0 && d->java > 0) item_set_mod(d->id, d->java, d->max_damage, d->has_subtypes);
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
/* one creative entry, or its subtypes when the item has them */
static int creative_add(int n, int item_id, int tab) {
    const Subtypes *s = NULL;
    for (int i = 0; i < g_subtype_count; i++) if (g_subtypes[i].item_id == item_id) { s = &g_subtypes[i]; break; }
    int want = n + (s ? s->count : 1);
    if (want > g_creative_cap) {
        while (want > g_creative_cap) g_creative_cap = g_creative_cap ? g_creative_cap * 2 : 1024;
        g_creative_items = xrealloc(g_creative_items, sizeof *g_creative_items * (size_t)g_creative_cap);
    }
    if (!s) {
        g_creative_items[n].item_id = item_id;
        g_creative_items[n].tab = tab;
        g_creative_items[n].damage = 0;
        g_creative_items[n].tag = NULL;
        return n + 1;
    }
    for (int k = 0; k < s->count; k++) {
        g_creative_items[n].item_id = item_id;
        g_creative_items[n].tab = tab;
        g_creative_items[n].damage = s->damage[k];
        g_creative_items[n].tag = s->tag[k];
        n++;
    }
    return n;
}

void mods_creative_subtypes(int item_id, int count, const int *damages, struct Nbt *const *tags) {
    Subtypes *s = NULL;
    if (count < 0) return;             /* 0 is a list of its own: getSubItems gave the item's tab nothing */
    for (int i = 0; i < g_subtype_count; i++) if (g_subtypes[i].item_id == item_id) { s = &g_subtypes[i]; break; }
    if (s) {
        for (int k = 0; k < s->count; k++) nbt_free(s->tag[k]);
        free(s->damage);
        free(s->tag);
    } else {
        if (g_subtype_count == g_subtype_cap) {
            g_subtype_cap = g_subtype_cap ? g_subtype_cap * 2 : 256;
            g_subtypes = xrealloc(g_subtypes, sizeof *g_subtypes * (size_t)g_subtype_cap);
        }
        s = &g_subtypes[g_subtype_count++];
    }
    s->item_id = item_id;
    s->count = count;
    s->damage = xmalloc(sizeof *s->damage * (size_t)(count ? count : 1));
    s->tag = xmalloc(sizeof *s->tag * (size_t)(count ? count : 1));
    for (int k = 0; k < count; k++) {
        s->damage[k] = damages[k];
        s->tag[k] = tags && tags[k] ? nbt_clone(tags[k]) : NULL;
    }
    build_creative();
}

static void build_creative(void) {
    int n = 0;
    for (int i = 0; i < g_block_def_count; i++) {
        const Item *it;
        if (g_block_defs[i].id < 0 || g_block_tab[i] == MOD_TAB_NONE) continue;
        /* a Forge block is in creative through its ItemBlock, an item in its own right (below), as vanilla's
         * creative menu lists items only: listing the block too put each one there twice */
        if (g_block_defs[i].java > 0) continue;
        it = item_from_block(BLOCKS[g_block_defs[i].id]);
        if (!it) continue;
        n = creative_add(n, it->id, g_block_tab[i]);
    }
    for (int i = 0; i < g_item_def_count; i++) {
        if (g_item_defs[i].id < 0 || g_item_tab[i] == MOD_TAB_NONE) continue;
        n = creative_add(n, g_item_defs[i].id, g_item_tab[i]);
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

static char **g_injected;               /* key, value, key, value ... (mods_lang_inject) */
static int g_injected_count, g_injected_cap;

void mods_lang_inject(const char *key, const char *value) {
    if (!key || !value) return;
    for (int i = 0; i < g_injected_count; i += 2)
        if (!strcmp(g_injected[i], key)) {
            free(g_injected[i + 1]);
            g_injected[i + 1] = xstrdup(value);
            i18n_put(key, value);
            return;
        }
    if (g_injected_count + 2 > g_injected_cap) {
        g_injected_cap = g_injected_cap ? g_injected_cap * 2 : 64;
        g_injected = xrealloc(g_injected, sizeof *g_injected * (size_t)g_injected_cap);
    }
    g_injected[g_injected_count++] = xstrdup(key);
    g_injected[g_injected_count++] = xstrdup(value);
    i18n_put(key, value);
}

void mods_lang(void) {
    /* LanguageMap.inject's entries win over the files, as its putAll does, whenever the table is rebuilt */
    for (int i = 0; i < g_injected_count; i += 2) i18n_put(g_injected[i], g_injected[i + 1]);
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
        if (!i18n_has(key)) {
            /* a Forge tab whose label is not a valid id ("twilightForest") is declared under a lower-cased id:
             * its lang file still keys the title on the label */
            char lkey[200], title[256];
            snprintf(lkey, sizeof lkey, "itemGroup.%s", g_tab_defs[i].label);
            snprintf(title, sizeof title, "%s", strcmp(lkey, key) && i18n_has(lkey) ? i18n(lkey) : g_tab_defs[i].label);
            i18n_put(key, title);
        }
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

/* A Forge item's use is its Java onItemUse / onItemRightClick (forge_bridge.c); NULL without the Forge layer. */
int (*g_forge_item_use_hook)(int handle, struct Entity *player, struct World *w, int on_block,
                             int x, int y, int z, int hand, int face, float hx, float hy, float hz);

static const ModItemDef *item_def_of(const struct Item *it) {
    for (int i = 0; i < g_item_def_count; i++) if (g_item_defs[i].id == it->id) return &g_item_defs[i];
    return NULL;
}

int mods_item_use_on_block(const struct Item *it, struct Entity *player, struct World *w,
                           int x, int y, int z, int hand, int face, float hx, float hy, float hz) {
    char mod[64];
    const char *name;
    const ModItemDef *d;
    if (!g_active) return 0;
    d = item_def_of(it);
    if (d && d->java > 0) return g_forge_item_use_hook ? g_forge_item_use_hook(d->java, player, w, 1, x, y, z, hand, face, hx, hy, hz) : 0;
    if (!split_item_name(it, mod, sizeof mod, &name)) return 0;
    return modlua_item_use(mod, name, "on_use_block", player, w, x, y, z);
}

int mods_item_right_click(const struct Item *it, struct World *w, struct Entity *player, int hand) {
    char mod[64];
    const char *name;
    const ModItemDef *d;
    if (!g_active) return 0;
    d = item_def_of(it);
    if (d && d->java > 0) return g_forge_item_use_hook ? g_forge_item_use_hook(d->java, player, w, 0, 0, 0, 0, hand, 0, 0, 0, 0) : 0;
    if (!split_item_name(it, mod, sizeof mod, &name)) return 0;
    return modlua_item_use(mod, name, "on_use", player, w, 0, 0, 0);
}

/* advancements.h g_adv_namespaces_hook: the Forge mods' namespaces, whose jars' advancements load beside vanilla's */
static int forge_namespaces(const char **out, int max) {
    int n = 0;
    for (int i = 0; i < g_forge_source_count && n < max; i++) out[n++] = g_forge_sources[i].id;
    return n;
}

/* The Forge jars as the resource packs FML makes of them (assets.h, assets_set_override): a jar's own
 * assets/minecraft/<path> stands above vanilla's file, the jar added last first, as the last pack added wins. A jar
 * that holds several mods is one pack, asked once. */
static uint8_t *forge_jar_asset(void *ctx, const char *ns, const char *path, size_t *len) {
    char p[1400];
    (void)ctx;
    if (!ns || strcmp(ns, "minecraft") || strstr(path, "..")) return NULL;
    snprintf(p, sizeof p, "assets/minecraft/%s", path);
    for (int i = g_forge_source_count - 1; i >= 0; i--) {
        const Mod *m = &g_forge_sources[i];
        int again = 0;
        uint8_t *d;
        if (!m->zip) continue;
        for (int k = i + 1; k < g_forge_source_count && !again; k++) again = !strcmp(g_forge_sources[k].path, m->path);
        if (again) continue;
        if ((d = zip_read(m->zip, p, len)) != NULL) return d;
    }
    return NULL;
}

void mods_add_forge_source(const char *modid, const char *name, const char *jar_path) {
    Mod *m;
    if (g_forge_source_count >= MAX_FORGE_SOURCES || !modid || !jar_path) return;
    for (int i = 0; i < g_forge_source_count; i++) if (!strcmp(g_forge_sources[i].id, modid)) return;
    m = &g_forge_sources[g_forge_source_count];
    memset(m, 0, sizeof *m);
    snprintf(m->id, sizeof m->id, "%s", modid);
    snprintf(m->name, sizeof m->name, "%s", name ? name : modid);
    snprintf(m->path, sizeof m->path, "%s", jar_path);
    m->zip = zip_open(jar_path);
    if (!m->zip) { log_warn("mods: cannot read %s for %s's resources", jar_path, modid); return; }
    m->forge = 1;
    m->loaded = 1;
    g_forge_source_count++;
    /* installed by mods_load when there are Lua mods; a game with only Forge mods needs it here */
    assets_set_fallback(mod_asset_load, mod_asset_list, NULL);
    assets_set_override(forge_jar_asset, NULL);
    g_adv_namespaces_hook = forge_namespaces;
    /* the jar is a resource pack to FML: every namespace under its assets/ is found in it, not only the mod id's
     * (Xaero's minimap draws its frame from "xaerobetterpvp:gui/...") */
    {
        const Zip *z = m->zip;
        char ns[64];
        for (int k = 0; z && k < z->count; k++) {
            const char *e = z->entries[k].name, *slash;
            size_t nl;
            if (!e || strncmp(e, "assets/", 7)) continue;
            slash = strchr(e + 7, '/');
            if (!slash) continue;
            nl = (size_t)(slash - (e + 7));
            if (!nl || nl >= sizeof ns) continue;
            memcpy(ns, e + 7, nl);
            ns[nl] = 0;
            if (!strcmp(ns, "minecraft") || mod_by_id(ns)) continue;
            mods_add_forge_source(ns, name, jar_path);
        }
    }
}

/* The Forge layer's registrations arrive after blocks_init and item_init have run (forge_boot comes after them,
 * because a Forge mod's registry events need the vanilla registries to exist). This registers whatever is new
 * exactly as the first pass registered the Lua mods' - the same ids, the same classes, the same creative list -
 * and gives each new block the treatment blocks_init gave the rest (block_post_register_late). */
void mods_flush_late(void) {
    int first_new_block = 0;
    g_active = 1;
    g_mods_world_hook = world_event;
    g_mods_chunk_watch_hook = chunk_watch_event;
    for (int i = 0; i < g_block_def_count; i++) if (g_block_defs[i].id < 0) { first_new_block = i; break; }
    mods_register_blocks();
    for (int i = first_new_block; i < g_block_def_count; i++)
        if (g_block_defs[i].id >= 0) block_post_register_late(g_block_defs[i].id);
    mods_register_items();
    mods_register_entities();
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

/* An event type with any listener but the Forge layer's needs the tick lock as well as the bus lock (mods_lock):
 * the Lua runtime's listeners run Lua code, and a listener nobody declared bus-only is treated as one that may. */
static unsigned char g_listener_lua[MOD_EV_COUNT];

static void add_listener(int type, int priority, int receive_cancelled, ModListener fn, void *ctx, int bus_only);

void mods_listen(int type, int priority, int receive_cancelled, ModListener fn, void *ctx) {
    add_listener(type, priority, receive_cancelled, fn, ctx, 0);
}

/* the Forge layer's own listener, which reaches only the Java side and the world of its own thread */
void mods_listen_forge(int type, int priority, int receive_cancelled, ModListener fn, void *ctx) {
    add_listener(type, priority, receive_cancelled, fn, ctx, 1);
}

static void add_listener(int type, int priority, int receive_cancelled, ModListener fn, void *ctx, int bus_only) {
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
    if (!bus_only) g_listener_lua[type] = 1;
}

void mods_listeners_clear(void) {
    memset(g_listener_count, 0, sizeof g_listener_count);
    memset(g_listener_lua, 0, sizeof g_listener_lua);
    g_listener_seq = 0;
}

int mods_fire(ModEvent *ev) {
    int n;
    if (!g_active || ev->type < 0 || ev->type >= MOD_EV_COUNT) return 1;
    n = g_listener_count[ev->type];
    if (!n) return 1;
    /* The threading rule. The integrated server runs on a thread of its own, and its events (a block broken, a
     * player joining) reach the bus there; the listeners - the Lua state, the Java side - are not reentrant across
     * threads, so a whole dispatch holds the bus lock (mods_lock), and the other thread waits for it. The lock is
     * recursive: a listener may fire an event of its own. An event no Lua handler listens to needs only the bus
     * lock and not the server's tick (mods_lock_forge; see the tick lock below). */
    if (g_listener_lua[ev->type]) mods_lock();
    else mods_lock_forge();
    for (int i = 0; i < n; i++) {
        if (ev->cancelled && !g_listeners[ev->type][i].receive_cancelled) continue;
        g_listeners[ev->type][i].fn(g_listeners[ev->type][i].ctx, ev);
        /* Forge's Event.setCanceled throws on an event that is not cancellable; here the flag is simply not
         * honoured, so a listener that sets it on a tick event is a mistake with no consequences. */
        if (!ev->cancellable) ev->cancelled = 0;
    }
    mods_unlock();
    return !ev->cancelled;
}

/* Two locks (mods.h, THREADING).
 *
 * The BUS LOCK serialises every call into the mods' code - the Lua state and the Java side are one thread at a time
 * - and is held for the length of one call: an event dispatch, a hook, a drawing pass.
 *
 * The TICK LOCK is what the integrated server's thread holds across each whole tick when Lua mods are loaded
 * (server_net.c): a Lua handler on the client's thread - the tick event, sc.schedule, drawing, key bindings - reads
 * and changes the server's worlds through the sc.* API, and must never see one in the middle of a tick. So an entry
 * that can run Lua (mods_lock) takes the tick lock before the bus lock on the client's thread; the server's thread
 * already holds it. An entry that cannot - the Forge layer's calls, which reach only the world of their own side
 * (forge_bridge.c, THREADING), and events no Lua handler listens to - takes the bus lock alone (mods_lock_forge),
 * and so no longer waits for the server's tick. Before the split one lock was both, and every Forge drawing pass of
 * the client's frame waited out whatever was left of the server's tick.
 *
 * Order: tick lock, then bus lock. A thread in a bus-only section that reaches Lua (a Forge callback that fires an
 * event a Lua handler listens to) lets the bus lock go, takes the tick lock and then the bus lock back at the same
 * depth, so no thread ever waits for the tick lock while holding the bus lock; the tick lock is then released when
 * the bus depth drops below the level that took it. */
#ifdef _WIN32
typedef DWORD LockOwner;
static LockOwner self_id(void) { return GetCurrentThreadId(); }
static int same_id(LockOwner a, LockOwner b) { return a == b; }
#else
typedef pthread_t LockOwner;
static LockOwner self_id(void) { return pthread_self(); }
static int same_id(LockOwner a, LockOwner b) { return pthread_equal(a, b); }
#endif

static NetMutex *g_bus_mutex;
static volatile int g_bus_depth;
static volatile LockOwner g_bus_owner;
static int bus_mine(void) { return g_bus_depth > 0 && same_id(g_bus_owner, self_id()); }

static NetMutex *g_tick_mutex;
static volatile int g_tick_depth;
static volatile LockOwner g_tick_owner;
static int tick_mine(void) { return g_tick_depth > 0 && same_id(g_tick_owner, self_id()); }
static volatile int g_tick_in_use;          /* the server thread holds it across its ticks (mods_tick_set_in_use) */
static __thread int g_tick_mark;            /* this thread took the tick lock for bus depth >= g_tick_mark (0: not so) */

/* threads blocked on the tick lock right now: the server lets one in between two ticks and between two chunks it
 * generates (mods_lock_yield) */
static volatile int g_tick_waiters;

/* SC_TICKLOG: how long the client's thread waited for either lock (mods_lock_client_waits) */
static int g_bus_stats = -1;
static double g_bus_wait_s, g_bus_wait_max_s;
static int g_bus_wait_n;

void mods_lock_client_waits(double *total_s, double *max_s, int *count) {
    *total_s = g_bus_wait_s; *max_s = g_bus_wait_max_s; *count = g_bus_wait_n;
    g_bus_wait_s = g_bus_wait_max_s = 0.0;
    g_bus_wait_n = 0;
}

static double wait_begin(void) {
    if (g_bus_stats < 0) g_bus_stats = getenv("SC_TICKLOG") != NULL;
    return g_bus_stats ? net_time() : 0.0;
}

static void wait_end(double t0) {
    if (!g_bus_stats || !thread_is_client()) return;
    double d = net_time() - t0;
    g_bus_wait_s += d;
    g_bus_wait_n++;
    if (d > g_bus_wait_max_s) g_bus_wait_max_s = d;
}

static void bus_acquire(int depth) {
    if (!g_bus_mutex) g_bus_mutex = net_mutex_new();
    double t0 = wait_begin();
    net_mutex_lock(g_bus_mutex);
    wait_end(t0);
    g_bus_owner = self_id();
    g_bus_depth = depth;
}

static void tick_acquire(int depth) {
    if (!g_tick_mutex) g_tick_mutex = net_mutex_new();
    double t0 = wait_begin();
    __atomic_add_fetch(&g_tick_waiters, 1, __ATOMIC_SEQ_CST);
    net_mutex_lock(g_tick_mutex);
    __atomic_sub_fetch(&g_tick_waiters, 1, __ATOMIC_SEQ_CST);
    wait_end(t0);
    g_tick_owner = self_id();
    g_tick_depth = depth;
}

static void tick_release_all(void) {
    g_tick_depth = 0;
    net_mutex_unlock(g_tick_mutex);
}

void mods_lock_forge(void) {
    if (bus_mine()) { g_bus_depth++; return; }
    bus_acquire(1);
}

void mods_lock(void) {
    if (!g_tick_in_use || tick_mine()) { mods_lock_forge(); return; }
    if (bus_mine()) {
        /* inside a bus-only section: never wait for the tick lock with the bus lock held */
        int depth = g_bus_depth;
        g_bus_depth = 0;
        net_mutex_unlock(g_bus_mutex);
        tick_acquire(1);
        bus_acquire(depth + 1);
        g_tick_mark = depth + 1;
        return;
    }
    tick_acquire(1);
    bus_acquire(1);
    g_tick_mark = 1;
}

void mods_unlock(void) {
    if (!bus_mine()) return;
    --g_bus_depth;
    if (g_tick_mark && g_bus_depth < g_tick_mark && tick_mine()) { g_tick_mark = 0; tick_release_all(); }
    if (g_bus_depth == 0) net_mutex_unlock(g_bus_mutex);
}

int mods_lock_try(void) {
    if (bus_mine() || tick_mine()) { mods_lock(); return 1; }
    if (!g_bus_mutex) return 0;                /* made by mods_tick_set_in_use before a second thread exists */
    if (g_tick_in_use) {
        if (!g_tick_mutex || !net_mutex_trylock(g_tick_mutex)) return 0;
        g_tick_owner = self_id();
        g_tick_depth = 1;
        if (!net_mutex_trylock(g_bus_mutex)) { tick_release_all(); return 0; }
        g_bus_owner = self_id();
        g_bus_depth = 1;
        g_tick_mark = 1;
        return 1;
    }
    if (!net_mutex_trylock(g_bus_mutex)) return 0;
    g_bus_owner = self_id();
    g_bus_depth = 1;
    return 1;
}

/* the server's thread, around everything it runs while Lua mods are loaded (server_net.c) */
void mods_tick_set_in_use(int on) {
    if (!g_bus_mutex) g_bus_mutex = net_mutex_new();     /* made here, before the second thread exists */
    if (!g_tick_mutex) g_tick_mutex = net_mutex_new();
    g_tick_in_use = on;
}

void mods_tick_hold(void) {
    if (tick_mine()) { g_tick_depth++; return; }
    tick_acquire(1);
}

void mods_tick_release(void) {
    if (!tick_mine()) return;
    if (--g_tick_depth == 0) net_mutex_unlock(g_tick_mutex);
}

/* The mutex is not fair: a thread that unlocks and at once locks again can starve one that is waiting. So a holder
 * of the outermost tick lock that means to keep it checks for a waiter, and if there is one steps aside - and stays
 * aside for the rest of the waiter's turn. The client's frame takes the lock several times (the tick event, each
 * Lua drawing pass), and a server that took it back after the first would make every one of them wait out another
 * piece of its tick; so the turn lasts until the client's frame is on screen (mods_lock_turn_end), and at most
 * BUS_TURN_MAX_S in case the waiter was some other thread, or the frame is a slow one. Never with the bus lock
 * held: the thread let in may need it. */
#define BUS_TURN_MAX_S 0.025
static volatile int g_bus_turn;

void mods_lock_yield(void) {
    double start;
    if (!tick_mine() || g_tick_depth != 1 || bus_mine() || !__atomic_load_n(&g_tick_waiters, __ATOMIC_SEQ_CST)) return;
    g_bus_turn = 1;
    tick_release_all();
    start = net_time();
    for (int i = 0; (__atomic_load_n(&g_tick_waiters, __ATOMIC_SEQ_CST) > 0 || g_bus_turn) && net_time() - start < BUS_TURN_MAX_S; i++)
        net_sleep_ms(i < 50 ? 0 : 1);
    g_bus_turn = 0;
    tick_acquire(1);
}

void mods_lock_turn_end(void) { g_bus_turn = 0; }

/* The calling thread lets go of both locks however deep it holds them, and later takes them back to those depths:
 * for a thread about to wait for another that may be blocked on one (server_thread_stop joining the server thread).
 * The value packs the bus depth with the tick mark. */
int mods_lock_release_all(void) {
    int depth = 0, mark = 0;
    if (bus_mine()) {
        depth = g_bus_depth;
        g_bus_depth = 0;
        net_mutex_unlock(g_bus_mutex);
    }
    if (g_tick_mark && tick_mine()) {
        mark = g_tick_mark;
        g_tick_mark = 0;
        tick_release_all();
    }
    return depth | mark << 16;
}

void mods_lock_restore(int packed) {
    int depth = packed & 0xFFFF, mark = packed >> 16;
    if (mark) { tick_acquire(1); g_tick_mark = mark; }
    if (depth > 0) bus_acquire(depth);
}

static void world_event(struct World *w, int what) {
    ModEvent ev;
    if (!g_active || !w) return;
    memset(&ev, 0, sizeof ev);
    ev.type = what == 0 ? MOD_EV_WORLD_LOAD : what == 1 ? MOD_EV_WORLD_SAVE : MOD_EV_WORLD_UNLOAD;
    ev.w = w;
    mods_fire(&ev);
}

static void chunk_watch_event(struct World *w, Entity *player, int cx, int cz, int watch) {
    ModEvent ev;
    if (!g_active || !w || !player) return;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_CHUNK_WATCH;
    ev.w = w;
    ev.entity = player;
    ev.x = cx;
    ev.z = cz;
    ev.i0 = watch;
    mods_fire(&ev);
}

void mods_event_key_input(int code, int down) {
    ModEvent ev;
    if (!g_active) return;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_KEY_INPUT;
    ev.i0 = code;
    ev.i1 = down;
    mods_fire(&ev);
}

static int key_ok(int h) { return h >= 0 && h < g_options.key_count; }
int mods_key_register(const char *name, const char *category, int default_code, const char *owner) {
    return options_key_add(&g_options, name, category, default_code, owner);
}
int mods_key_is_down(int h) { return key_ok(h) && g_options.keys[h].pressed; }
int mods_key_consume(int h) { return key_ok(h) && key_is_pressed(&g_options, (KeyBindId)h); }
int mods_key_code(int h) { return key_ok(h) ? g_options.keys[h].code : 0; }
void mods_key_set_code(int h, int code) { if (key_ok(h)) g_options.keys[h].code = code; }
const char *mods_key_name(int h) { return key_ok(h) ? g_options.keys[h].name : NULL; }
const char *mods_key_category(int h) { return key_ok(h) ? g_options.keys[h].category : NULL; }

void mods_event_tick(int phase) {
    ModEvent ev;
    if (!g_active) return;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_TICK;
    ev.i0 = phase;
    mods_fire(&ev);
}

void mods_event_server_tick(int phase) {
    ModEvent ev;
    if (!g_active) return;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_SERVER_TICK;
    ev.i0 = phase;
    mods_fire(&ev);
}

void mods_event_world_tick(struct World *w, int phase) {
    ModEvent ev;
    if (!g_active) return;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_WORLD_TICK;
    ev.w = w;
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

int mods_event_chat_ex(const char *sender, const char *message, char **out, char **component) {
    ModEvent ev;
    int ok;
    if (out) *out = NULL;
    if (component) *component = NULL;
    if (!g_active) return 1;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_CHAT;
    ev.cancellable = 1;
    ev.s0 = sender;
    ev.s1 = message;
    ok = mods_fire(&ev);
    if (out && ok) *out = ev.replacement;
    else free(ev.replacement);
    if (component && ok) *component = ev.component;
    else free(ev.component);
    return ok;
}

int mods_event_chat(const char *sender, const char *message, char **out) {
    return mods_event_chat_ex(sender, message, out, NULL);
}

/* The rest of the events. Each is inert with no mod loaded (one load and a branch) and fills in what its Forge
 * counterpart carries; the Lua side turns entities into tables (mod_lua.c, push_entity). */
static void fire_plain(int type, const char *s0, struct Entity *e, int i0, int i1) {
    ModEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.type = type;
    ev.s0 = s0;
    ev.entity = e;
    ev.i0 = i0;
    ev.i1 = i1;
    mods_fire(&ev);
}

void mods_event_player_leave(const char *name, struct Entity *player) {
    if (g_active) fire_plain(MOD_EV_PLAYER_LEAVE, name, player, 0, 0);
}

void mods_event_player_respawn(const char *name, struct Entity *player, int end_exit) {
    if (g_active) fire_plain(MOD_EV_PLAYER_RESPAWN, name, player, end_exit, 0);
}

void mods_event_dimension_change(const char *name, struct Entity *player, int from, int to) {
    if (g_active) fire_plain(MOD_EV_DIMENSION_CHANGE, name, player, from, to);
}

void mods_event_item_crafted(struct Entity *player, int item_id, int count) {
    if (g_active) fire_plain(MOD_EV_ITEM_CRAFTED, NULL, player, item_id, count);
}

void mods_event_item_smelted(struct Entity *player, int item_id, int count) {
    if (g_active) fire_plain(MOD_EV_ITEM_SMELTED, NULL, player, item_id, count);
}

void mods_event_server(int started, const char *world_name) {
    if (g_active) fire_plain(started ? MOD_EV_SERVER_START : MOD_EV_SERVER_STOP, world_name, NULL, 0, 0);
}

int mods_event_entity_death(struct Entity *e, const char *damage_type, struct Entity *killer) {
    return mods_event_entity_death_by(e, damage_type, killer, NULL);
}

int mods_event_entity_death_by(struct Entity *e, const char *damage_type, struct Entity *killer, struct Entity *immediate) {
    ModEvent ev;
    if (!g_active) return 1;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_ENTITY_DEATH;
    ev.cancellable = 1;
    ev.entity = e;
    ev.other = killer;
    ev.s0 = damage_type;
    ev.i1 = immediate ? immediate->id + 1 : 0;
    return mods_fire(&ev);
}

int mods_event_entity_attacked(struct Entity *e, const char *damage_type, struct Entity *source, float amount) {
    return mods_event_entity_attacked_by(e, damage_type, source, NULL, amount);
}

int mods_event_entity_attacked_by(struct Entity *e, const char *damage_type, struct Entity *source,
                                  struct Entity *immediate, float amount) {
    ModEvent ev;
    if (!g_active) return 1;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_ENTITY_ATTACKED;
    ev.cancellable = 1;
    ev.entity = e;
    ev.other = source;
    ev.s0 = damage_type;
    ev.f0 = amount;
    ev.i1 = immediate ? immediate->id + 1 : 0;
    return mods_fire(&ev);
}

int mods_event_entity_hurt(struct Entity *e, const char *damage_type, struct Entity *source, float *amount) {
    return mods_event_entity_hurt_by(e, damage_type, source, NULL, amount);
}

int mods_event_entity_hurt_by(struct Entity *e, const char *damage_type, struct Entity *source, struct Entity *immediate,
                              float *amount) {
    ModEvent ev;
    int ok;
    if (!g_active) return 1;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_ENTITY_HURT;
    ev.cancellable = 1;
    ev.entity = e;
    ev.other = source;
    ev.s0 = damage_type;
    ev.f0 = *amount;
    ev.i1 = immediate ? immediate->id + 1 : 0;
    ok = mods_fire(&ev);
    if (ok) *amount = ev.f0;
    return ok;
}

int mods_event_entity_spawn(struct World *w, struct Entity *e) {
    ModEvent ev;
    if (!g_active) return 1;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_ENTITY_SPAWN;
    ev.cancellable = 1;
    ev.w = w;
    ev.entity = e;
    return mods_fire(&ev);
}

int mods_event_item_use(struct World *w, struct Entity *player, int item_id, int hand) {
    ModEvent ev;
    if (!g_active) return 1;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_ITEM_USE;
    ev.cancellable = 1;
    ev.w = w;
    ev.entity = player;
    ev.i0 = item_id;
    ev.i1 = hand;
    return mods_fire(&ev);
}

int mods_event_block_interact(struct World *w, struct Entity *player, int x, int y, int z, uint32_t state, int face) {
    int deny;
    return mods_event_block_interact_ex(w, player, x, y, z, state, face, &deny);
}

int mods_event_block_interact_ex(struct World *w, struct Entity *player, int x, int y, int z, uint32_t state, int face, int *deny) {
    ModEvent ev;
    int r;
    *deny = 0;
    if (!g_active) return 1;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_BLOCK_INTERACT;
    ev.cancellable = 1;
    ev.w = w;
    ev.entity = player;
    ev.x = x; ev.y = y; ev.z = z;
    ev.i0 = (int)state;
    ev.i1 = face;
    r = mods_fire(&ev);
    *deny = ev.result;
    return r;
}

int mods_event_attack_entity(struct World *w, struct Entity *player, struct Entity *target) {
    ModEvent ev;
    if (!g_active) return 1;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_ATTACK_ENTITY;
    ev.cancellable = 1;
    ev.w = w;
    ev.entity = player;
    ev.other = target;
    return mods_fire(&ev);
}

int mods_event_item_pickup(struct World *w, struct Entity *player, struct Entity *item, int item_id, int count) {
    ModEvent ev;
    if (!g_active) return 1;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_ITEM_PICKUP;
    ev.cancellable = 1;
    ev.w = w;
    ev.entity = player;
    ev.other = item;
    ev.i0 = item_id;
    ev.i1 = count;
    return mods_fire(&ev);
}

int mods_event_explosion(struct World *w, struct Entity *exploder, double x, double y, double z, float strength) {
    ModEvent ev;
    if (!g_active) return 1;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_EXPLOSION;
    ev.cancellable = 1;
    ev.w = w;
    ev.entity = exploder;
    ev.x = (int)floor(x); ev.y = (int)floor(y); ev.z = (int)floor(z);
    ev.f0 = strength;
    return mods_fire(&ev);
}

int mods_event_command(const char *sender, const char *line) {
    ModEvent ev;
    if (!g_active) return 1;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_COMMAND;
    ev.cancellable = 1;
    ev.s0 = sender;
    ev.s1 = line;
    return mods_fire(&ev);
}

/* =========================================================================== 6. lifecycle */

void mods_disable(void) { g_disabled = 1; }

/* The body of mods_init. Every "nothing to load" path returns from here rather than from mods_init, so that the
 * one summary line below is printed whatever happened: a mod that loads invisibly is indistinguishable from one
 * that failed, which is exactly the complaint this answers. */
static void mods_load(const char *game_dir) {
    static ModFile files[MAX_MOD_FILES];
    int n;
    int loaded = 0;

    snprintf(g_mods_dir, sizeof g_mods_dir, "%s/mods", game_dir);
    if (!file_exists(g_mods_dir)) return;                 /* the normal case: no mods directory, nothing to do */

    n = list_mod_files(g_mods_dir, files, MAX_MOD_FILES);
    if (n <= 0) return;

    for (int i = 0; i < n && g_mod_count < MAX_MODS; i++) {
        Mod *m = &g_mods[g_mod_count];
        /* A .jar is a Forge mod, not a Lua one. A build with the Forge layer picks it up straight after this; a
         * build without one would otherwise ignore it in complete silence, which is the worst of both. */
        if (files[i].jar) {
            if (g_jar_count < MAX_MOD_FILES) snprintf(g_jars[g_jar_count], sizeof g_jars[0], "%s", files[i].name);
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
    g_mods_world_hook = world_event;
    g_mods_chunk_watch_hook = chunk_watch_event;
    assets_set_fallback(mod_asset_load, mod_asset_list, NULL);

    /* Coremods first, as FML loads its coremods before any mod: each one's "coremod" file, with sc.core open, in
     * dependency order. A coremod that fails takes its mod with it. */
    modlua_core_phase(1);
    for (int i = 0; i < g_mod_count; i++) {
        Mod *m = &g_mods[i];
        size_t len = 0;
        const char *err = NULL;
        char chunk[200];
        uint8_t *src;
        if (!m->coremod[0]) continue;
        if (!(src = mod_read(m, m->coremod, &len))) { fail(m->id, "coremod \"%s\" is missing", m->coremod); m->coremod[0] = 0; m->loaded = -1; continue; }
        snprintf(chunk, sizeof chunk, "@%s/%s", m->id, m->coremod);
        if (!modlua_run(m->id, chunk, (const char *)src, len, &err)) { fail(m->id, "coremod: %s", err ? err : "failed to load"); m->loaded = -1; }
        else log_info("mods: coremod %s (%s) loaded", m->id, m->coremod);
        free(src);
    }
    modlua_core_phase(0);

    for (int i = 0; i < g_mod_count; i++) {
        Mod *m = &g_mods[i];
        size_t len = 0, tlen = 0;
        const char *err = NULL;
        char chunk[200];
        uint8_t *src, *t;
        if (m->loaded < 0) { m->loaded = 0; continue; }
        src = mod_read(m, m->entry, &len);
        if (!src) { fail(m->id, "entry point \"%s\" is missing", m->entry); continue; }
        /* the coremods' transformers see every entry point, their own mods' too */
        if ((t = modlua_transform_source(m->id, m->entry, src, len, &tlen)) != NULL) { free(src); src = t; len = tlen; }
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
        assets_set_fallback(NULL, NULL, NULL); assets_set_override(NULL, NULL);
        modlua_close();
        return;
    }
    modlua_lifecycle("init");
}

/* ------------------------------------------------------------------ ore generation (sc.worldgen.ore) */
#define MAX_MOD_ORES 64
static ModOreDef g_ores_def[MAX_MOD_ORES];
static int g_ore_def_count;
static char g_game_dir_copy[1024];

const char *mods_game_dir(void) { return g_game_dir_copy; }

int mods_worldgen_ore_add(const ModOreDef *def, const char **err) {
    if (g_ore_def_count >= MAX_MOD_ORES) { *err = "too many ore generators"; return 0; }
    if (!def->block[0]) { *err = "an ore generator needs a block"; return 0; }
    if (def->min_y < 0 || def->max_y > 256 || def->max_y <= def->min_y) { *err = "min_y .. max_y must be a range inside 0..256"; return 0; }
    if (def->veins < 1 || def->veins > 128) { *err = "veins must be 1..128"; return 0; }
    if (def->size < 1 || def->size > 64) { *err = "size must be 1..64"; return 0; }
    g_ores_def[g_ore_def_count++] = *def;
    return 1;
}

/* GameRegistry.generateWorld: one Random per chunk, seeded from the world seed and the chunk position exactly as
 * Forge seeds it (note Java's precedence: nextLong() >> 2 + 1 is a shift by three), then every generator in turn. */
#define MAX_POPULATE_LISTENERS 4
static void (*g_populate_listeners[MAX_POPULATE_LISTENERS])(World *w, int cx, int cz);
static int g_populate_listener_count;

void mods_populate_listener(void (*fn)(World *w, int cx, int cz)) {
    for (int i = 0; i < g_populate_listener_count; i++) if (g_populate_listeners[i] == fn) return;
    if (g_populate_listener_count < MAX_POPULATE_LISTENERS) g_populate_listeners[g_populate_listener_count++] = fn;
}

static void mods_populate_ores(World *w, int cx, int cz);

static int mods_ores_in(const World *w) {
    for (int i = 0; i < g_ore_def_count; i++) if (g_ores_def[i].dimension == w->dimension) return 1;
    return 0;
}

/* Whether chunk (cx, cz) and the eight around it have all been populated, and none of them is still being: then
 * nothing that populates later can reach the blocks a vein of (cx, cz) may take (a vein of chunk c, like any
 * populator's features, lies in chunks c and c + 1; a populate of chunk d writes into d - 1 .. d + 1 at most). */
static int mods_neighbourhood_populated(World *w, int cx, int cz) {
    for (int dx = -1; dx <= 1; dx++)
        for (int dz = -1; dz <= 1; dz++) {
            Chunk *n = world_get_chunk_if_loaded(w, cx + dx, cz + dz);
            if (!n || !n->terrain_populated || gen_chunk_populating(w, cx + dx, cz + dz)) return 0;
        }
    return 1;
}

/* The Lua mods' ores of every chunk within r of (cx, cz) that owes them and may have them now. */
static void mods_ores_settle(World *w, int cx, int cz, int r) {
    for (int dx = -r; dx <= r; dx++)
        for (int dz = -r; dz <= r; dz++) {
            Chunk *c = world_get_chunk_if_loaded(w, cx + dx, cz + dz);
            if (!c || !c->mod_ores_pending || !mods_neighbourhood_populated(w, cx + dx, cz + dz)) continue;
            c->mod_ores_pending = 0;
            c->is_modified = 1;
            mods_populate_ores(w, cx + dx, cz + dz);
        }
}

/* The end of Chunk.populate: GameRegistry.generateWorld (the Forge mods' IWorldGenerators, through the listeners),
 * then the Lua mods' ores. A Lua mod has no place in a Forge installation, so its ores must not change a block any
 * Forge mod's generator would have seen: a vein placed now could take the stone a later neighbour's IndustrialCraft
 * vein is placed into, and a world with Lua mods would differ from one generated by Forge with the same Forge mods
 * everywhere the two overlap. So a chunk's Lua ores wait (Chunk.mod_ores_pending, saved with it) until it and the
 * eight chunks around it have been populated, which no later populate can reach into; they then take only what
 * every generator left, the same whatever order the chunks were generated in. */
static void mods_populate(World *w, int cx, int cz) {
    if (!w || w->is_remote) return;
    for (int i = 0; i < g_populate_listener_count; i++) g_populate_listeners[i](w, cx, cz);
    if (g_ore_def_count && mods_ores_in(w)) {
        Chunk *c = world_get_chunk_if_loaded(w, cx, cz);
        if (c) c->mod_ores_pending = 1;
        mods_ores_settle(w, cx, cz, 1);
    }
}

/* a chunk was loaded (world.c, after the populates its load set off): a chunk read from disk may owe its ores, and
 * it may be the last of a neighbourhood that was never loaded all at once until now. Its load populated chunks up to
 * one to the north-west of it, which completes the neighbourhoods of chunks up to two away. */
static void mods_chunk_loaded(World *w, int cx, int cz) {
    if (!w || w->is_remote || !g_ore_def_count || !mods_ores_in(w)) return;
    mods_ores_settle(w, cx, cz, 2);
}

static void mods_populate_ores(World *w, int cx, int cz) {
    JRandom r;
    int64_t xs, zs, seed;
    jr_seed(&r, w->info.seed);
    xs = jr_next_long(&r) >> 3;
    zs = jr_next_long(&r) >> 3;
    seed = (int64_t)((uint64_t)xs * (uint64_t)(int64_t)cx + (uint64_t)zs * (uint64_t)(int64_t)cz) ^ w->info.seed;
    for (int i = 0; i < g_ore_def_count; i++) {
        const ModOreDef *d = &g_ores_def[i];
        const Block *b;
        if (d->dimension != w->dimension) continue;
        if (!(b = block_by_name(d->block))) continue;
        jr_seed(&r, seed);
        for (int v = 0; v < d->veins; v++) {
            int x = cx * 16 + jr_next_int_n(&r, 16);
            int y = d->min_y + jr_next_int_n(&r, d->max_y - d->min_y);
            int z = cz * 16 + jr_next_int_n(&r, 16);
            feature_minable(w, &r, x, y, z, LEG(b->id, d->meta), d->size, d->replace);
        }
    }
}

/* FML's ModList in level.dat (world.c): the Lua mods that loaded, with their versions */
static void mod_list_nbt(Nbt *list) {
    for (int i = 0; i < g_mod_count; i++) {
        Nbt *m = nbt_add(list, nbt_new(TAG_COMPOUND, NULL));
        nbt_set_string(m, "ModId", g_mods[i].id);
        nbt_set_string(m, "ModVersion", g_mods[i].version);
    }
}

void mods_init(const char *game_dir) {
    /* the three registry hooks, before anything can go wrong below: blocks_init and item_init run after this and
     * are where the queued registrations become real objects */
    g_mods_blocks_hook = mods_register_blocks;
    g_mods_items_hook = mods_register_items;
    world_add_mod_list_hook(mod_list_nbt);
    g_mods_lang_hook = mods_lang;
    g_mods_creative_hook = mods_creative;
    g_mods_entity_created_hook = mod_entity_created;
    g_mods_gui_lookup_hook = mod_gui_lookup;
    g_mods_gui_click_hook = mod_gui_click;
    g_mods_entity_count_hook = mod_entity_count;
    g_mods_entity_at_hook = mod_entity_at;
    g_mods_dimension_by_id_hook = mods_dimension_by_id;
    g_world_mod_dimension_hook = mod_dimension_info;
    g_sound_mod_domains_hook = mod_asset_domains;
    g_mods_dim_slot_hook = mod_dim_slot;
    g_mods_populate_hook = mods_populate;
    g_mods_chunk_loaded_hook = mods_chunk_loaded;
    g_mods_entity_tracking_hook = mods_entity_tracking;
    g_mods_entity_base_hook = mods_entity_base;
    snprintf(g_game_dir_copy, sizeof g_game_dir_copy, "%s", game_dir ? game_dir : ".");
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
    g_ore_def_count = 0;
    crafting_mods_clear();
    if (!g_active) return;
    modlua_lifecycle("shutdown");
    modlua_close();
    for (int i = 0; i < g_mod_count; i++) if (g_mods[i].zip) zip_close(g_mods[i].zip);
    g_mod_count = 0;
    g_active = 0;
    assets_set_fallback(NULL, NULL, NULL); assets_set_override(NULL, NULL);
    mods_listeners_clear();
}
