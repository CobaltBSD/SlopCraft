/* assets.c - resource manager: the client's default resources as loose files under <root>/resources (extracted
 * once from the vanilla client jar by assets_import_jar, which --fetch-assets runs), then the asset index objects directory, with the selected
 * resource packs of <gamedir>/resourcepacks stacked on top, and above those the pack a server sent
 * (assets_set_server_pack, ResourcePackRepository.serverPackInstance). No jar is read at run time. */
#include "assets.h"
#include "util.h"
#include "sc_thread.h"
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
    snprintf(A.game_dir, sizeof A.game_dir, ".");   /* Minecraft.gameDir: the current directory until --gamedir */
    int ok = load_resource_list();
    if (!ok) log_warn("assets: no default resources under %s/resources (run once with --fetch-assets)", A.root);
    else {
        /* DefaultResourcePack.getPackImage: the jar root's pack.png, which an assets-only import never copied */
        char pp[1300];
        snprintf(pp, sizeof pp, "%s/resources/pack.png", A.root);
        if (!file_exists(pp))
            log_warn("assets: %s is missing, so the Default resource pack has no icon (re-run --fetch-assets)", pp);
        /* resources imported before the realms library was: its assets once, from the launcher's copy */
        if (!strmap_get(&A.file_set, "assets/realms/lang/en_us.lang") && assets_import_realms_jar(A.root)) {
            for (int i = 0; i < A.file_count; i++) free(A.files[i]);
            free(A.files);
            A.files = NULL;
            A.file_count = 0;
            strmap_free(&A.file_set);
            ok = load_resource_list();
        }
    }
    load_index();
    A.inited = 1;
    return ok;
}

void assets_shutdown(void) {
    assets_prefetch_end();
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

/* assets.h: the selected pack a file comes from, NULL for the default resources (IResource.getResourcePackName's
 * question) */
const AssetPack *assets_pack_holding(const char *ns, const char *path) { return pack_for(ns ? ns : "minecraft", path, -1); }

static uint8_t *pack_load(AssetPack *pk, const char *ns, const char *path, size_t *len) {
    char name[1100];
    pack_name_for(pk, ns, path, name, sizeof name);
    return pack_read_name(pk, name, len);
}

/* ================================================================== the model loader's prefetch
 * ModelLoader and TextureMap read some 2800 of the default resources one after another - every blockstate file,
 * every block and item model, every block and item texture - and on Windows the cost is the file opens, not the
 * bytes: a third of a millisecond each with the virus scanner looking at every one, over a second in all. None of
 * it depends on anything but the file. So a few workers read those files ahead of the model loader (and decode the
 * PNGs), and default_load hands over the bytes a worker read instead of opening the file again.
 *
 * What it is a cache of is exactly default_load's own result for a file of the default resources, which are fixed
 * for the whole run: a resource pack, a Forge jar or a mod still answers first wherever it would have, because the
 * prefetched copy is only taken at the point where default_load would read the file itself. The bytes are the same
 * bytes file_read returns, so every parse and every warning downstream is unchanged, and so is the order things
 * happen in on the main thread. An entry nobody has started yet when it is asked for is read by the asker
 * (nothing is gained by waiting for a worker to get to it); one being read is waited for.
 *
 * game.c starts it as soon as the default resources are indexed, so at start-up it runs while the window and its GL
 * context are created (two seconds of the main thread, most of it in the driver); a resource reload starts it at
 * the top of Minecraft.refreshResources, beside the other listeners; models_init starts it if neither did. It ends
 * with models_init, which drops whatever was not taken. SC_ASSET_WORKERS=N sets the workers (0: off). */
enum { PF_QUEUED, PF_RUNNING, PF_DONE, PF_TAKEN };
#define PF_MAX_THREADS 4
typedef struct {
    const char *name;        /* the A.files entry, "assets/minecraft/..." */
    int state, png;
    uint8_t *data;           /* file_read's result (NULL: the read failed) */
    size_t len;
    uint8_t *rgba;           /* png: the decoded image (NULL: it did not decode, and the asker decodes and fails) */
    int w, h;
} PfItem;
static struct {
    PfItem *items;
    int count, next, quit, nthreads, running, started;
    StrMap map;              /* name -> index + 1: complete before the first worker starts, read-only after */
    ScMutex lock;
    ScCond done;
    ScThread threads[PF_MAX_THREADS];
    double t0, t_done;       /* for SC_TIMELOG */
    int taken, waited, stolen;
    double wait_s;
} PF;

static int pf_worker_count(void) {
    const char *e = getenv("SC_ASSET_WORKERS");
    int n = e && *e ? atoi(e) : sc_cpu_count() - 1;
    return n < 0 ? 0 : n > PF_MAX_THREADS ? PF_MAX_THREADS : n;
}

static void pf_read(PfItem *it) {
    char file[1900];
    snprintf(file, sizeof file, "%s/resources/%s", A.root, it->name);
    it->data = file_read(file, &it->len);
    if (it->data && it->png) it->rgba = png_decode(it->data, it->len, &it->w, &it->h);
}

static void pf_worker(void *arg) {
    (void)arg;
    sc_mutex_lock(&PF.lock);
    for (;;) {
        while (PF.next < PF.count && PF.items[PF.next].state != PF_QUEUED) PF.next++;
        if (PF.quit || PF.next >= PF.count) break;
        PfItem *it = &PF.items[PF.next++];
        it->state = PF_RUNNING;
        sc_mutex_unlock(&PF.lock);
        pf_read(it);
        sc_mutex_lock(&PF.lock);
        it->state = PF_DONE;
        sc_cond_broadcast(&PF.done);
    }
    if (--PF.running == 0) PF.t_done = sc_mono_time();
    sc_mutex_unlock(&PF.lock);
}

static int pf_wanted(const char *name, int *png) {
    static const char *const dirs[] = {"assets/minecraft/blockstates/", "assets/minecraft/models/",
                                       "assets/minecraft/textures/blocks/", "assets/minecraft/textures/items/"};
    size_t l = strlen(name);
    for (int i = 0; i < 4; i++)
        if (!strncmp(name, dirs[i], strlen(dirs[i]))) {
            *png = i >= 2;
            return i < 2 ? l > 5 && !strcmp(name + l - 5, ".json") : l > 4 && !strcmp(name + l - 4, ".png");
        }
    return 0;
}

void assets_prefetch_models(void) {
    if (PF.started || !A.inited) return;
    int n = pf_worker_count();
    if (n <= 0) return;
    PF.started = 1;
    PF.t0 = sc_mono_time();
    /* in the order the model loader asks: the blockstates, then the models, then the textures */
    PF.items = xcalloc((size_t)A.file_count + 1, sizeof(PfItem));
    for (int pass = 0; pass < 3; pass++)
        for (int i = 0; i < A.file_count; i++) {
            int png;
            if (!pf_wanted(A.files[i], &png)) continue;
            int kind = !strncmp(A.files[i], "assets/minecraft/blockstates/", 29) ? 0 : png ? 2 : 1;
            if (kind != pass) continue;
            PfItem *it = &PF.items[PF.count];
            it->name = A.files[i];
            it->png = png;
            it->state = PF_QUEUED;
            strmap_put(&PF.map, it->name, (void *)(intptr_t)(PF.count + 1));
            PF.count++;
        }
    sc_mutex_init(&PF.lock);
    sc_cond_init(&PF.done);
    PF.running = n;
    for (int i = 0; i < n; i++) {
        if (!sc_thread_start(&PF.threads[i], pf_worker, NULL)) { PF.running -= n - i; break; }
        PF.nthreads++;
    }
}

/* the prefetched copy of name, once read (waiting for a worker that is reading it); 0 when the caller reads it */
static int pf_take(const char *name, PfItem *out) {
    if (!PF.started) return 0;
    intptr_t v = (intptr_t)strmap_get(&PF.map, name);
    if (!v) return 0;
    PfItem *it = &PF.items[v - 1];
    sc_mutex_lock(&PF.lock);
    if (it->state == PF_QUEUED) {
        it->state = PF_TAKEN;
        PF.stolen++;
        sc_mutex_unlock(&PF.lock);
        return 0;
    }
    if (it->state == PF_RUNNING) {
        double t = sc_mono_time();
        while (it->state == PF_RUNNING) sc_cond_wait(&PF.done, &PF.lock);
        PF.waited++;
        PF.wait_s += sc_mono_time() - t;
    }
    int got = it->state == PF_DONE;
    if (got) {
        *out = *it;
        it->data = it->rgba = NULL;
        it->state = PF_TAKEN;
        PF.taken++;
    }
    sc_mutex_unlock(&PF.lock);
    return got;
}

void assets_prefetch_end(void) {
    if (!PF.started) return;
    sc_mutex_lock(&PF.lock);
    PF.quit = 1;
    sc_mutex_unlock(&PF.lock);
    for (int i = 0; i < PF.nthreads; i++) sc_thread_join(&PF.threads[i]);
    int dropped = 0;
    for (int i = 0; i < PF.count; i++) {
        if (PF.items[i].data || PF.items[i].rgba) dropped++;
        free(PF.items[i].data);
        free(PF.items[i].rgba);
    }
    if (getenv("SC_TIMELOG"))
        log_info("assets: prefetch of %d files on %d threads: read in %.0f ms; %d taken, %d waited for (%.0f ms), "
                 "%d read by the model loader itself, %d not wanted", PF.count, PF.nthreads,
                 PF.t_done > 0 ? (PF.t_done - PF.t0) * 1e3 : -1.0, PF.taken, PF.waited, PF.wait_s * 1e3, PF.stolen,
                 dropped);
    sc_cond_free(&PF.done);
    sc_mutex_free(&PF.lock);
    free(PF.items);
    strmap_free(&PF.map);
    memset(&PF, 0, sizeof PF);
}

/* the default resources: the client jar's files, then the asset index (DefaultResourcePack) */
static uint8_t *default_load(const char *ns, const char *path, size_t *len) {
    char name[1024];
    snprintf(name, sizeof name, "assets/%s/%s", ns, path);
    if (strmap_get(&A.file_set, name)) {
        PfItem it;
        if (pf_take(name, &it)) {
            free(it.rgba);
            if (it.data) { *len = it.len; return it.data; }
        }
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

uint8_t *assets_load_png_found(const char *ns, const char *path, int *w, int *h, int *found) {
    if (!ns || !*ns) ns = "minecraft";
    *found = 0;
    /* where assets_load would end up in default_load (no pack holds it, no Forge jar is asked), the image a
     * prefetch worker decoded is that same file decoded */
    if (PF.started && !g_override && !pack_for(ns, path, -1)) {
        char name[1024];
        snprintf(name, sizeof name, "assets/%s/%s", ns, path);
        PfItem it;
        if (strmap_get(&A.file_set, name) && pf_take(name, &it)) {
            if (it.rgba) { free(it.data); *w = it.w; *h = it.h; *found = 1; return it.rgba; }
            if (it.data) {
                *found = 1;
                uint8_t *img = png_decode(it.data, it.len, w, h);
                free(it.data);
                return img;
            }
        }
    }
    size_t n;
    uint8_t *d = assets_load(ns, path, &n);
    if (!d) return NULL;
    *found = 1;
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
    char *from = buf + 1;
    if (isalpha((unsigned char)buf[0]) && buf[1] == ':' && buf[2]) from = buf + 3;   /* "C:/...": the drive is no directory to make */
    for (char *p = from; *p; p++) {
        if (*p != '/' && *p != '\\') continue;
        char c = *p;
        *p = 0;
        if (!file_exists(buf) && !dir_create(buf)) { *p = c; return 0; }
        *p = c;
    }
    return 1;
}

/* the jar's assets/ (and its root pack.png) into <root>/resources; index.txt rewritten with them (append 0), or with
 * the entries already listed first and these after them (append 1: a second jar of the class path) */
static int import_jar_files(const char *jar_path, const char *root, int append, int *got_pack_png) {
    Zip *z = zip_open(jar_path);
    if (!z) { log_warn("import: cannot open %s", jar_path); return 0; }
    char out[1900];
    Buf index = {0};
    StrMap listed = {0};   /* append: the names index.txt has already, which stay where they are */
    snprintf(out, sizeof out, "%s/resources/index.txt", root);
    if (append) {
        size_t n;
        char *old = (char *)file_read(out, &n);
        if (old) {
            buf_push(&index, old, n);
            if (n && old[n - 1] != '\n') buf_push(&index, "\n", 1);
            for (char *line = strtok(old, "\r\n"); line; line = strtok(NULL, "\r\n"))
                if (line[0]) strmap_put(&listed, line, (void *)1);
            free(old);
        }
    }
    int files = 0, failed = 0;
    for (int i = 0; i < z->count; i++) {
        const char *nm = z->entries[i].name;
        size_t l = strlen(nm);
        if (l == 0 || nm[l - 1] == '/' || (strncmp(nm, "assets/", 7) != 0 && strcmp(nm, "pack.png") != 0)) continue;   /* resources only, no classes */
        if (append && !strcmp(nm, "pack.png")) continue;   /* the client jar's is the Default pack's icon */
        int relisted = append && strmap_get(&listed, nm) != NULL;   /* written again, not listed twice */
        if (strstr(nm, "..") || strchr(nm, '\\') || strchr(nm, ':')) { failed++; continue; }
        size_t n;
        uint8_t *d = zip_read(z, nm, &n);
        snprintf(out, sizeof out, "%s/resources/%s", root, nm);
        if (!d || !make_parent_dirs(out) || !file_write(out, d, n)) {
            if (failed++ < 3) log_warn("import: %s: %s", nm, d ? "cannot be written" : "cannot be read from the jar");
            free(d);
            continue;
        }
        free(d);
        if (!strcmp(nm, "pack.png") && got_pack_png) *got_pack_png = 1;
        if (!relisted) {
            buf_push(&index, nm, l);
            buf_push(&index, "\n", 1);
        }
        files++;
    }
    zip_close(z);
    snprintf(out, sizeof out, "%s/resources/index.txt", root);
    int ok = files > 0 && make_parent_dirs(out) && file_write(out, index.data, index.len);
    buf_free(&index);
    strmap_free(&listed);
    log_info("import: %d resource files of %s written to %s/resources (%d failed)", files, jar_path, root, failed);
    return ok && failed == 0;
}

/* The realms library the 1.12.2 version JSON names (com.mojang:realms:1.10.22), where the launcher keeps it. Its
 * assets/realms/ are on vanilla's class path, so DefaultResourcePack serves them under the "realms" domain: the one
 * language file the asset index lacks (realms/lang/en_us.lang - every other language is an index object) and the
 * Realms screens' textures. */
#define REALMS_JAR "libraries/com/mojang/realms/1.10.22/realms-1.10.22.jar"

int assets_import_realms_jar(const char *root) {
    char jar[1400];
    snprintf(jar, sizeof jar, "%s/" REALMS_JAR, root && *root ? root : ".");
    if (!file_exists(jar)) return 0;
    return import_jar_files(jar, root && *root ? root : ".", 1, NULL);
}

int assets_import_jar(const char *jar_path, const char *root) {
    int got_pack_png = 0;
    int ok = import_jar_files(jar_path, root, 0, &got_pack_png);
    /* DefaultResourcePack.getPackImage reads /pack.png straight out of the jar; without it the Default entry in
     * the resource pack screen falls back to TextureUtil.MISSING_TEXTURE. */
    if (!got_pack_png) log_warn("import: no pack.png at the jar root; the Default resource pack will have no icon");
    if (ok) assets_import_realms_jar(root);   /* the class path's other resources, when the launcher's copy is there */
    return ok;
}
