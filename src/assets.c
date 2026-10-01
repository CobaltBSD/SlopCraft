/* assets.c - resource manager: the client's default resources as loose files under <root>/resources (extracted
 * once from the vanilla client jar by assets_import_jar), then the asset index objects directory, with the selected
 * resource packs of <gamedir>/resourcepacks stacked on top, and above those the pack a server sent
 * (assets_set_server_pack, ResourcePackRepository.serverPackInstance). No jar is read at run time. */
#include "assets.h"
#include "util.h"
#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#endif

static struct {
    char root[768];
    char game_dir[800];
    char **files;       /* resources/index.txt: "assets/<ns>/<path>" in the jar's entry order */
    int file_count;
    StrMap file_set;    /* the same names, for lookups */
    StrMap index;       /* "minecraft/sounds/x.ogg" -> hash string */
    int inited;
    char packs_dir[1200];
} A;

static void load_index(void) {
    char path[1024];
    snprintf(path, sizeof path, "%s/assets/indexes/1.12.json", A.root);
    size_t n;
    uint8_t *txt = file_read(path, &n);
    if (!txt) { log_warn("assets: no asset index at %s", path); return; }
    JVal *j = json_parse((const char *)txt);
    free(txt);
    JVal *objs = json_get(j, "objects");
    if (objs && objs->type == J_OBJ) {
        for (int i = 0; i < objs->count; i++) {
            const char *h = json_str(objs->items[i], "hash", NULL);
            if (h && strlen(h) >= 2) strmap_put(&A.index, objs->keys[i], xstrdup(h));
        }
    }
    log_info("assets: index has %u objects", A.index.count);
    json_free(j);
}

/* resources/index.txt lists every extracted file, one per line, in the order the jar stored them. Directory
 * listings (recipes, advancements, loot tables, structures...) follow that order, as vanilla's walk over the
 * jar's file system does, so recipe ids and similar orderings match the Java client. */
static int load_resource_list(void) {
    char path[1024];
    snprintf(path, sizeof path, "%s/resources/index.txt", A.root);
    size_t n;
    char *txt = (char *)file_read(path, &n);
    if (!txt) return 0;
    int cap = 0;
    for (char *line = strtok(txt, "\r\n"); line; line = strtok(NULL, "\r\n")) {
        if (!line[0]) continue;
        if (A.file_count == cap) { cap = cap ? cap * 2 : 4096; A.files = xrealloc(A.files, sizeof(char *) * (size_t)cap); }
        A.files[A.file_count++] = xstrdup(line);
        strmap_put(&A.file_set, line, (void *)1);
    }
    free(txt);
    log_info("assets: %d default resource files", A.file_count);
    return A.file_count > 0;
}

int assets_init(const char *root) {
    if (A.inited) assets_shutdown();
    snprintf(A.root, sizeof A.root, "%s", root && *root ? root : ".");
    size_t rl = strlen(A.root);
    while (rl > 1 && (A.root[rl - 1] == '/' || A.root[rl - 1] == '\\')) A.root[--rl] = 0;
    snprintf(A.game_dir, sizeof A.game_dir, "%s/1.12.2", A.root);
    int ok = load_resource_list();
    if (!ok) log_warn("assets: no default resources under %s/resources (run once with --import-jar <client jar>)", A.root);
    else {
        /* DefaultResourcePack.getPackImage: the jar root's pack.png, which an assets-only import never copied */
        char pp[1300];
        snprintf(pp, sizeof pp, "%s/resources/pack.png", A.root);
        if (!file_exists(pp))
            log_warn("assets: %s is missing, so the Default resource pack has no icon (re-run --import-jar)", pp);
    }
    load_index();
    A.inited = 1;
    return ok;
}

void assets_shutdown(void) {
    for (int i = 0; i < A.file_count; i++) free(A.files[i]);
    free(A.files);
    A.files = NULL;
    A.file_count = 0;
    strmap_free(&A.file_set);
    for (uint32_t i = 0; i < A.index.cap; i++) if (A.index.keys[i]) free(A.index.vals[i]);
    strmap_free(&A.index);
    A.inited = 0;
}

const char *assets_root(void) { return A.root; }
const char *assets_game_dir(void) { return A.game_dir; }
void assets_set_game_dir(const char *dir) { if (dir && *dir) snprintf(A.game_dir, sizeof A.game_dir, "%s", dir); }


/* ================================================================== resource packs
 * ResourcePackRepository + FileResourcePack / FolderResourcePack / LegacyV2Adapter. Packs found in
 * <gamedir>/resourcepacks (zip files, and folders holding a pack.mcmeta) are kept in a pool for the whole run, so a
 * pack that disappears from the folder while selected stays readable (vanilla keeps its Entry). The selected packs
 * stack over the default resources: assets_load asks them from the top down (FallbackResourceManager), except for
 * the data vanilla 1.12 reads from the client jar itself (recipes, advancements, loot tables, structures). */
#define PACK_POOL 128
static AssetPack *g_pool[PACK_POOL];
static int g_pool_count;
static AssetPack *g_listed[PACK_POOL];     /* ResourcePackRepository.repositoryEntriesAll, in directory order */
static int g_listed_count;
static AssetPack *g_active[PACK_POOL];     /* the resource manager's packs above the default one, bottom first */
static int g_active_count;
static int g_generation;
static int pack_is_active(const AssetPack *pk);

int assets_generation(void) { return g_generation; }

/* the classpath data of 1.12 (CraftingManager, AdvancementManager, LootTableManager, TemplateManager) */
static int is_jar_only(const char *path) {
    return !strncmp(path, "recipes/", 8) || !strncmp(path, "advancements/", 13) || !strncmp(path, "loot_tables/", 12) ||
           !strncmp(path, "structures/", 11);
}

#ifdef _WIN32
/* FolderResourcePack.validatePath on Windows: every component below the pack folder must match the name on disk
 * exactly (File.getCanonicalPath reports the stored case) */
static int folder_case_matches(const char *folder, const char *name) {
    char prefix[1400], comp[256];
    snprintf(prefix, sizeof prefix, "%s", folder);
    const char *p = name;
    while (*p) {
        const char *slash = strchr(p, '/');
        size_t l = slash ? (size_t)(slash - p) : strlen(p);
        if (l == 0 || l >= sizeof comp) return 0;
        memcpy(comp, p, l);
        comp[l] = 0;
        char probe[1700];
        snprintf(probe, sizeof probe, "%s\\%s", prefix, comp);
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA(probe, &fd);
        if (h == INVALID_HANDLE_VALUE) return 0;
        FindClose(h);
        if (strcmp(fd.cFileName, comp)) return 0;
        snprintf(prefix, sizeof prefix, "%s", probe);
        p = slash ? slash + 1 : p + l;
    }
    return 1;
}
#endif

/* FolderResourcePack.getFile: a regular file whose canonical path ends with the requested name */
static int folder_has(const AssetPack *pk, const char *name) {
    if (strstr(name, "..")) return 0;
    char full[1700];
    snprintf(full, sizeof full, "%s/%s", pk->path, name);
#ifdef _WIN32
    DWORD attr = GetFileAttributesA(full);
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY)) return 0;
    return folder_case_matches(pk->path, name);
#else
    struct stat st;
    if (stat(full, &st) != 0 || !S_ISREG(st.st_mode)) return 0;
    char canon[PATH_MAX];
    if (!realpath(full, canon)) return 0;
    size_t cl = strlen(canon), nl = strlen(name);
    return cl >= nl && !strcmp(canon + cl - nl, name);   /* a symbolic link out of the pack does not count */
#endif
}

static uint8_t *pack_read_name(AssetPack *pk, const char *name, size_t *len) {
    if (pk->folder) {
        if (!folder_has(pk, name)) return NULL;
        char full[1700];
        snprintf(full, sizeof full, "%s/%s", pk->path, name);
        return file_read(full, len);
    }
    if (!pk->zip) pk->zip = zip_open(pk->path);
    return pk->zip ? zip_read(pk->zip, name, len) : NULL;
}

static int pack_has_name(AssetPack *pk, const char *name) {
    if (pk->folder) return folder_has(pk, name);
    if (!pk->zip) pk->zip = zip_open(pk->path);
    return pk->zip && zip_has(pk->zip, name);
}

/* LegacyV2Adapter.fudgePath: pack_format 2 packs name their languages "lang/en_US.lang" */
static void pack_name_for(const AssetPack *pk, const char *ns, const char *path, char *out, size_t n) {
    const char *us;
    if (pk->legacy_v2 && strcmp(path, "lang/swg_de.lang") && !strncmp(path, "lang/", 5) && strlen(path) > 10 &&
        !strcmp(path + strlen(path) - 5, ".lang") && (us = strchr(path, '_')) != NULL) {
        const char *dot = strchr(us, '.');
        char region[64];
        size_t rl = dot ? (size_t)(dot - us - 1) : 0;
        if (rl >= sizeof region) rl = sizeof region - 1;
        for (size_t i = 0; i < rl; i++) region[i] = (char)toupper((unsigned char)us[1 + i]);
        region[rl] = 0;
        snprintf(out, n, "assets/%s/%.*s%s.lang", ns, (int)(us - path + 1), path, region);
        return;
    }
    snprintf(out, n, "assets/%s/%s", ns, path);
}

/* IResourcePack.getResourceDomains contains ns: a lower-case directory assets/<ns>/ in the pack */
static int pack_has_domain(AssetPack *pk, const char *ns) {
    for (int i = 0; i < pk->domain_count; i++) if (!strcmp(pk->domains[i], ns)) return 1;
    return 0;
}

static void pack_add_domain(AssetPack *pk, const char *ns, size_t l) {
    if (l == 0 || l >= sizeof pk->domains[0] || pk->domain_count >= (int)(sizeof pk->domains / sizeof pk->domains[0])) return;
    for (size_t i = 0; i < l; i++) if (ns[i] != tolower((unsigned char)ns[i])) {
        log_warn("ResourcePack: ignored non-lowercase namespace: %.*s in %s", (int)l, ns, pk->path);
        return;
    }
    for (int i = 0; i < pk->domain_count; i++) if (strlen(pk->domains[i]) == l && !strncmp(pk->domains[i], ns, l)) return;
    memcpy(pk->domains[pk->domain_count], ns, l);
    pk->domains[pk->domain_count][l] = 0;
    pk->domain_count++;
}

static void pack_scan_domains(AssetPack *pk) {
    pk->domain_count = 0;
    if (!pk->folder) {
        if (!pk->zip) pk->zip = zip_open(pk->path);
        for (int i = 0; pk->zip && i < pk->zip->count; i++) {
            const char *nm = pk->zip->entries[i].name;   /* Splitter.on('/').omitEmptyStrings(): "assets/<ns>/..." */
            if (strncmp(nm, "assets/", 7)) continue;
            const char *ns = nm + 7;
            while (*ns == '/') ns++;
            const char *e = strchr(ns, '/');
            size_t l = e ? (size_t)(e - ns) : strlen(ns);
            pack_add_domain(pk, ns, l);
        }
        return;
    }
    char dir[1200];
    snprintf(dir, sizeof dir, "%s/assets", pk->path);
#ifdef _WIN32
    char pattern[1300];
    snprintf(pattern, sizeof pattern, "%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        pack_add_domain(pk, fd.cFileName, strlen(fd.cFileName));
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char full[1500];
        struct stat st;
        snprintf(full, sizeof full, "%s/%s", dir, e->d_name);
        if (stat(full, &st) == 0 && S_ISDIR(st.st_mode)) pack_add_domain(pk, e->d_name, strlen(e->d_name));
    }
    closedir(d);
#endif
}

/* ResourcePackRepository.Entry.updateResourcePack: pack.mcmeta must exist and parse; a "pack" section needs a
 * description (a text component) and an integer pack_format. Returns 0 when the entry is dropped. */
static int pack_read_metadata(AssetPack *pk) {
    size_t len;
    uint8_t *txt = pack_read_name(pk, "pack.mcmeta", &len);
    if (!txt) return 0;                                   /* ResourcePackFileNotFoundException */
    JVal *j = json_parse((const char *)txt);
    free(txt);
    if (!j || j->type != J_OBJ) { json_free(j); return 0; }
    JVal *sec = json_get(j, "pack");
    pk->format = 0;
    pk->has_pack_section = 0;
    if (sec) {
        if (sec->type != J_OBJ) { json_free(j); return 0; }   /* "Invalid pack->pack: expected object" */
        JVal *desc = json_get(sec, "description"), *fmt = json_get(sec, "pack_format");
        if (!desc || desc->type == J_NULL || !fmt || fmt->type != J_NUM) { json_free(j); return 0; }
        pk->format = (int)fmt->num;
        pk->has_pack_section = 1;
    }
    /* LanguageMetadataSection ("language": {"xx_yy": {"name", "region", "bidirectional"}}) */
    pk->language_count = 0;
    JVal *langs = json_get(j, "language");
    if (langs && langs->type == J_OBJ) {
        for (int i = 0; i < langs->count && pk->language_count < 32; i++) {
            JVal *l = langs->items[i];
            if (!l || l->type != J_OBJ) continue;
            AssetPackLanguage *pl = &pk->languages[pk->language_count++];
            snprintf(pl->code, sizeof pl->code, "%s", langs->keys[i]);
            snprintf(pl->name, sizeof pl->name, "%s", json_str(l, "name", ""));
            snprintf(pl->region, sizeof pl->region, "%s", json_str(l, "region", ""));
            pl->bidirectional = json_bool(l, "bidirectional", 0);
        }
    }
    json_free(pk->mcmeta);
    pk->mcmeta = j;
    pk->legacy_v2 = pk->format == 2;                      /* ResourcePackRepository.getResourcePack */
    return 1;
}

const JVal *assets_pack_description(const AssetPack *pk) {
    const JVal *sec = pk && pk->has_pack_section ? json_get(pk->mcmeta, "pack") : NULL;
    return sec ? json_get(sec, "description") : NULL;
}

uint8_t *assets_pack_icon(AssetPack *pk, int *w, int *h) {
    size_t len;
    uint8_t *d = pack_read_name(pk, "pack.png", &len);
    if (!d) return NULL;
    uint8_t *img = png_decode(d, len, w, h);
    free(d);
    return img;
}

/* ResourcePackRepository.RESOURCE_PACK_FILTER over File.listFiles (directory order) */
typedef struct { char name[256]; int folder; } PackFile;
static int list_pack_files(const char *dir, PackFile *out, int max) {
    int n = 0;
#ifdef _WIN32
    char pattern[1300];
    snprintf(pattern, sizeof pattern, "%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..") || n >= max) continue;
        size_t l = strlen(fd.cFileName);
        int is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        char probe[1700];
        snprintf(probe, sizeof probe, "%s/%s/pack.mcmeta", dir, fd.cFileName);
        DWORD pa = is_dir ? GetFileAttributesA(probe) : INVALID_FILE_ATTRIBUTES;
        int ok = is_dir ? pa != INVALID_FILE_ATTRIBUTES && !(pa & FILE_ATTRIBUTE_DIRECTORY)
                        : l > 4 && !strcmp(fd.cFileName + l - 4, ".zip");
        if (!ok) continue;
        snprintf(out[n].name, sizeof out[n].name, "%s", fd.cFileName);
        out[n++].folder = is_dir;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(dir);
    if (!d) return 0;
    struct dirent *e;
    while ((e = readdir(d)) && n < max) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char full[1500], probe[1700];
        struct stat st, ps;
        snprintf(full, sizeof full, "%s/%s", dir, e->d_name);
        if (stat(full, &st) != 0) continue;
        size_t l = strlen(e->d_name);
        int ok;
        if (S_ISDIR(st.st_mode)) {
            snprintf(probe, sizeof probe, "%s/pack.mcmeta", full);
            ok = stat(probe, &ps) == 0 && S_ISREG(ps.st_mode);
        } else {
            ok = S_ISREG(st.st_mode) && l > 4 && !strcmp(e->d_name + l - 4, ".zip");
        }
        if (!ok) continue;
        snprintf(out[n].name, sizeof out[n].name, "%s", e->d_name);
        out[n++].folder = S_ISDIR(st.st_mode);
    }
    closedir(d);
#endif
    return n;
}

const char *assets_packs_dir(void) { return A.packs_dir; }

/* ResourcePackRepository.fixDirResourcepacks + updateRepositoryEntriesAll: known entries (same name and kind) are
 * kept as they are, new ones are read; broken ones are skipped */
void assets_packs_rescan(const char *game_dir) {
    if (game_dir) {
        snprintf(A.packs_dir, sizeof A.packs_dir, "%s/resourcepacks", game_dir);
        if (!file_exists(A.packs_dir) && !dir_create(A.packs_dir)) log_warn("Unable to create resourcepack folder: %s", A.packs_dir);
    }
    if (!A.packs_dir[0]) return;
    static PackFile files[PACK_POOL];
    int n = list_pack_files(A.packs_dir, files, PACK_POOL);
    AssetPack *listed[PACK_POOL];
    int count = 0;
    for (int i = 0; i < n; i++) {
        AssetPack *pk = NULL;
        for (int k = 0; k < g_pool_count && !pk; k++)
            if (!strcmp(g_pool[k]->name, files[i].name) && g_pool[k]->folder == files[i].folder) pk = g_pool[k];
        if (!pk) {
            if (g_pool_count == PACK_POOL) break;
            pk = xcalloc(1, sizeof *pk);
            snprintf(pk->name, sizeof pk->name, "%s", files[i].name);
            snprintf(pk->path, sizeof pk->path, "%s/%s", A.packs_dir, files[i].name);
            pk->folder = files[i].folder;
            g_pool[g_pool_count++] = pk;
        }
        if (!pk->listed || !pk->valid) {   /* a new Entry: updateResourcePack reads pack.mcmeta again */
            if (!pack_is_active(pk) && pk->zip) { zip_close(pk->zip); pk->zip = NULL; }
            pk->valid = pack_read_metadata(pk);
            if (pk->valid) pack_scan_domains(pk);
            if (!pk->folder && pk->zip && !pack_is_active(pk)) { zip_close(pk->zip); pk->zip = NULL; }   /* closeResourcePack */
            if (!pk->valid) continue;
        }
        listed[count++] = pk;
    }
    for (int k = 0; k < g_pool_count; k++) g_pool[k]->listed = 0;
    for (int i = 0; i < count; i++) { listed[i]->listed = 1; g_listed[i] = listed[i]; }
    g_listed_count = count;
}

int assets_pack_count(void) { return g_listed_count; }
AssetPack *assets_pack_at(int i) { return i >= 0 && i < g_listed_count ? g_listed[i] : NULL; }
int assets_active_pack_count(void) { return g_active_count; }
AssetPack *assets_active_pack_at(int i) { return i >= 0 && i < g_active_count ? g_active[i] : NULL; }

static int pack_is_active(const AssetPack *pk) {
    for (int i = 0; i < g_active_count; i++) if (g_active[i] == pk) return 1;
    return 0;
}

/* ResourcePackRepository.setRepositories + the pack list handed to the resource manager (bottom first). Zip packs
 * are opened here, on the main thread, so the sound loader thread never opens one. */
static AssetPack *g_selected[PACK_POOL];   /* what the caller chose, without the server pack */
static int g_selected_count;
static AssetPack *g_server_pack;           /* ResourcePackRepository.serverPackInstance, stacked above them all */

/* g_active = the selected packs, then the server pack: the order Minecraft.refreshResources builds. */
static void rebuild_active(void) {
    int k = 0;
    for (int i = 0; i < g_selected_count && k < PACK_POOL; i++) {
        if (!g_selected[i]->folder && !g_selected[i]->zip) g_selected[i]->zip = zip_open(g_selected[i]->path);
        g_active[k++] = g_selected[i];
    }
    if (g_server_pack && k < PACK_POOL) {
        if (!g_server_pack->folder && !g_server_pack->zip) g_server_pack->zip = zip_open(g_server_pack->path);
        g_active[k++] = g_server_pack;
    }
    g_active_count = k;
    g_generation++;
}

void assets_set_active_packs(AssetPack *const *packs, int n) {
    int k = 0;
    for (int i = 0; i < n && k < PACK_POOL; i++) {
        if (!packs[i]) continue;
        g_selected[k++] = packs[i];
    }
    g_selected_count = k;
    rebuild_active();
}

int assets_set_server_pack(const char *path) {
    if (!path || !*path) return 0;
    assets_clear_server_pack();
    AssetPack *pk = xcalloc(1, sizeof *pk);
    const char *base = strrchr(path, '/');
    const char *b2 = strrchr(path, '\\');
    if (b2 > base) base = b2;
    snprintf(pk->name, sizeof pk->name, "%s", base ? base + 1 : path);
    snprintf(pk->path, sizeof pk->path, "%s", path);
    char probe[1500];
    snprintf(probe, sizeof probe, "%s/pack.mcmeta", path);
    pk->folder = file_exists(probe);          /* FolderResourcePack, else the downloaded .zip */
    if (!pk->folder && !file_exists(path)) { free(pk); return 0; }
    pk->valid = pack_read_metadata(pk);
    if (!pk->valid) {   /* a pack whose pack.mcmeta will not parse is not applied (Entry.updateResourcePack) */
        if (pk->zip) zip_close(pk->zip);
        free(pk);
        return 0;
    }
    pack_scan_domains(pk);
    g_server_pack = pk;
    rebuild_active();
    return 1;
}

void assets_clear_server_pack(void) {
    if (!g_server_pack) return;
    AssetPack *pk = g_server_pack;
    g_server_pack = NULL;
    rebuild_active();               /* drops it out of g_active before it is freed */
    if (pk->zip) zip_close(pk->zip);
    if (pk->mcmeta) json_free(pk->mcmeta);
    free(pk);
}

AssetPack *assets_server_pack(void) { return g_server_pack; }

/* the top-most selected pack holding assets/<ns>/<path>, or NULL for the default resources */
static AssetPack *pack_for(const char *ns, const char *path, int below) {
    if (is_jar_only(path)) return NULL;
    char name[1100];
    for (int i = (below < 0 ? g_active_count : below) - 1; i >= 0; i--) {
        AssetPack *pk = g_active[i];
        if (!pack_has_domain(pk, ns)) continue;
        pack_name_for(pk, ns, path, name, sizeof name);
        if (pack_has_name(pk, name)) return pk;
    }
    return NULL;
}

static uint8_t *pack_load(AssetPack *pk, const char *ns, const char *path, size_t *len) {
    char name[1100];
    pack_name_for(pk, ns, path, name, sizeof name);
    return pack_read_name(pk, name, len);
}

/* the default resources: the client jar's files, then the asset index (DefaultResourcePack) */
static uint8_t *default_load(const char *ns, const char *path, size_t *len) {
    char name[1024];
    snprintf(name, sizeof name, "assets/%s/%s", ns, path);
    if (strmap_get(&A.file_set, name)) {
        char file[1900];
        snprintf(file, sizeof file, "%s/resources/%s", A.root, name);
        uint8_t *d = file_read(file, len);
        if (d) return d;
    }
    snprintf(name, sizeof name, "%s/%s", ns, path);
    const char *hash = strmap_get(&A.index, name);
    if (!hash) return NULL;
    char file[1200];
    snprintf(file, sizeof file, "%s/assets/objects/%.2s/%s", A.root, hash, hash);
    return file_read(file, len);
}

/* an asset index object by its full key ("pack.mcmeta", "icons/icon_16x16.png") */
uint8_t *assets_load_index_object(const char *key, size_t *len) {
    const char *hash = strmap_get(&A.index, key);
    if (!hash) return NULL;
    char file[1200];
    snprintf(file, sizeof file, "%s/assets/objects/%.2s/%s", A.root, hash, hash);
    return file_read(file, len);
}

static int default_exists(const char *ns, const char *path) {
    char name[1024];
    snprintf(name, sizeof name, "assets/%s/%s", ns, path);
    if (strmap_get(&A.file_set, name)) return 1;
    snprintf(name, sizeof name, "%s/%s", ns, path);
    return strmap_get(&A.index, name) != NULL;
}

/* The mod layer (mods.c), installed once at startup and NULL in a build without it. It sits strictly *below*
 * everything else: it is asked only after the resource packs and the default resources have both come up empty,
 * so a mod can add resources under its own path but can never shadow a vanilla one, whatever it ships. With no
 * mod loaded the pointer is NULL and every lookup here is the code that was here before. */
static AssetFallback g_fallback;
static void *g_fallback_ctx;

static AssetFallbackList g_fallback_list;

void assets_set_fallback(AssetFallback fn, AssetFallbackList list, void *ctx) {
    g_fallback = fn;
    g_fallback_list = list;
    g_fallback_ctx = ctx;
}

/* the Forge jars' layer (assets.h): above the default resources, below the selected packs */
static AssetFallback g_override;
static void *g_override_ctx;

void assets_set_override(AssetFallback fn, void *ctx) {
    g_override = fn;
    g_override_ctx = ctx;
}

static uint8_t *override_load(const char *ns, const char *path, size_t *len) {
    if (!g_override || !strncmp(path, "lang/", 5)) return NULL;
    return g_override(g_override_ctx, ns, path, len);
}

uint8_t *assets_load(const char *ns, const char *path, size_t *len) {
    if (!ns || !*ns) ns = "minecraft";
    AssetPack *pk = pack_for(ns, path, -1);
    if (pk) {
        uint8_t *d = pack_load(pk, ns, path, len);
        if (d) return d;
    }
    uint8_t *d = override_load(ns, path, len);
    if (d) return d;
    d = default_load(ns, path, len);
    if (!d && g_fallback) d = g_fallback(g_fallback_ctx, ns, path, len);
    return d;
}

int assets_load_all(const char *ns, const char *path, AssetDataVisitor fn, void *ctx) {
    if (!ns || !*ns) ns = "minecraft";
    int n = 0;
    size_t len;
    uint8_t *d = default_load(ns, path, &len);
    if (d) { fn(ctx, d, len); free(d); n++; }
    /* a Forge jar's own copy (its sounds.json in vanilla's domain) comes after vanilla's, as its pack does */
    if ((d = override_load(ns, path, &len)) != NULL) { fn(ctx, d, len); free(d); n++; }
    /* the mod layer is the bottom of the stack, so its copy is visited first: a resource pack's lang file still
     * overwrites a mod's, which is the order i18n_load relies on */
    if (g_fallback && (d = g_fallback(g_fallback_ctx, ns, path, &len)) != NULL) { fn(ctx, d, len); free(d); n++; }
    if (is_jar_only(path)) return n;
    char name[1100];
    for (int i = 0; i < g_active_count; i++) {
        AssetPack *pk = g_active[i];
        if (!pack_has_domain(pk, ns)) continue;
        pack_name_for(pk, ns, path, name, sizeof name);
        d = pack_read_name(pk, name, &len);
        if (d) { fn(ctx, d, len); free(d); n++; }
    }
    return n;
}

uint8_t *assets_load_mcmeta(const char *ns, const char *path, size_t *len) {
    if (!ns || !*ns) ns = "minecraft";
    char meta[1024];
    snprintf(meta, sizeof meta, "%s.mcmeta", path);
    int src = g_active_count;   /* index of the pack holding the resource, -1 = default */
    AssetPack *pk = pack_for(ns, path, -1);
    if (pk) { for (src = g_active_count - 1; src >= 0 && g_active[src] != pk; src--) {} }
    else src = -1;
    char name[1100];
    for (int i = g_active_count - 1; i >= 0 && i >= src; i--) {
        AssetPack *q = g_active[i];
        if (!pack_has_domain(q, ns)) continue;
        pack_name_for(q, ns, meta, name, sizeof name);
        uint8_t *d = pack_read_name(q, name, len);
        if (d) return d;
    }
    if (src >= 0) return NULL;
    /* a texture a Forge jar replaces has its .mcmeta (or none) in that jar */
    if (g_override) {
        size_t n;
        uint8_t *t = override_load(ns, path, &n);
        if (t) { free(t); return override_load(ns, meta, len); }
    }
    uint8_t *d = default_load(ns, meta, len);
    /* a mod's texture (the bottom of the stack, as in assets_load) has its .mcmeta beside it in the same jar */
    if (!d && g_fallback && !default_exists(ns, path)) d = g_fallback(g_fallback_ctx, ns, meta, len);
    return d;
}

uint8_t *assets_load_loc(const char *location, size_t *len) {
    const char *colon = strchr(location, ':');
    if (!colon) return assets_load("minecraft", location, len);
    char ns[128];
    size_t n = (size_t)(colon - location);
    if (n >= sizeof ns) return NULL;
    memcpy(ns, location, n);
    ns[n] = 0;
    return assets_load(ns, colon + 1, len);
}

int assets_exists(const char *ns, const char *path) {
    if (!ns || !*ns) ns = "minecraft";
    if (pack_for(ns, path, -1) != NULL || default_exists(ns, path)) return 1;
    size_t len;
    uint8_t *d = override_load(ns, path, &len);
    if (d) { free(d); return 1; }
    if (!g_fallback) return 0;
    d = g_fallback(g_fallback_ctx, ns, path, &len);
    free(d);
    return d != NULL;
}

uint8_t *assets_load_png(const char *ns, const char *path, int *w, int *h) {
    size_t n;
    uint8_t *d = assets_load(ns, path, &n);
    if (!d) return NULL;
    uint8_t *img = png_decode(d, n, w, h);
    free(d);
    return img;
}

void assets_list(const char *ns, const char *dir_prefix, AssetVisitor fn, void *ctx) {
    char pre[512];
    if (!ns || !*ns) ns = "minecraft";
    int base = snprintf(pre, sizeof pre, "assets/%s/", ns);
    snprintf(pre + base, sizeof pre - (size_t)base, "%s", dir_prefix ? dir_prefix : "");
    size_t pl = strlen(pre);
    for (int i = 0; i < A.file_count; i++)
        if (!strncmp(A.files[i], pre, pl)) fn(ctx, A.files[i] + base);
    /* asset index entries (sounds, other languages...) that are not default resources */
    char ipre[512];
    int ib = snprintf(ipre, sizeof ipre, "%s/", ns);
    snprintf(ipre + ib, sizeof ipre - (size_t)ib, "%s", dir_prefix ? dir_prefix : "");
    size_t ipl = strlen(ipre);
    for (uint32_t i = 0; i < A.index.cap; i++) {
        const char *k = A.index.keys[i];
        if (!k || strncmp(k, ipre, ipl)) continue;
        char rn[1024];
        snprintf(rn, sizeof rn, "assets/%s", k);
        if (strmap_get(&A.file_set, rn)) continue;
        fn(ctx, k + ib);
    }
    if (g_fallback_list) g_fallback_list(g_fallback_ctx, ns, dir_prefix ? dir_prefix : "", fn, ctx);
}

/* Creates every directory on the way to a file path (the last component is the file). */
static int make_parent_dirs(const char *file) {
    char buf[1900];
    snprintf(buf, sizeof buf, "%s", file);
    for (char *p = buf + 1; *p; p++) {
        if (*p != '/' && *p != '\\') continue;
        char c = *p;
        *p = 0;
        if (!file_exists(buf) && !dir_create(buf)) { *p = c; return 0; }
        *p = c;
    }
    return 1;
}

int assets_import_jar(const char *jar_path, const char *root) {
    Zip *z = zip_open(jar_path);
    if (!z) { log_warn("import: cannot open %s", jar_path); return 0; }
    char out[1900];
    Buf index = {0};
    int files = 0, failed = 0, got_pack_png = 0;
    for (int i = 0; i < z->count; i++) {
        const char *nm = z->entries[i].name;
        size_t l = strlen(nm);
        if (l == 0 || nm[l - 1] == '/' || (strncmp(nm, "assets/", 7) != 0 && strcmp(nm, "pack.png") != 0)) continue;   /* resources only, no classes */
        if (strstr(nm, "..") || strchr(nm, '\\') || strchr(nm, ':')) { failed++; continue; }
        size_t n;
        uint8_t *d = zip_read(z, nm, &n);
        snprintf(out, sizeof out, "%s/resources/%s", root, nm);
        if (!d || !make_parent_dirs(out) || !file_write(out, d, n)) { failed++; free(d); continue; }
        free(d);
        if (!strcmp(nm, "pack.png")) got_pack_png = 1;
        buf_push(&index, nm, l);
        buf_push(&index, "\n", 1);
        files++;
    }
    zip_close(z);
    snprintf(out, sizeof out, "%s/resources/index.txt", root);
    int ok = files > 0 && make_parent_dirs(out) && file_write(out, index.data, index.len);
    buf_free(&index);
    log_info("import: %d resource files written to %s/resources (%d failed)", files, root, failed);
    /* DefaultResourcePack.getPackImage reads /pack.png straight out of the jar; without it the Default entry in
     * the resource pack screen falls back to TextureUtil.MISSING_TEXTURE. */
    if (!got_pack_png) log_warn("import: no pack.png at the jar root; the Default resource pack will have no icon");
    return ok && failed == 0;
}
