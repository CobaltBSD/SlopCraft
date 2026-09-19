/* assets.c - resource manager: vanilla client jar first, then the asset index objects directory. */
#include "assets.h"
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct {
    char root[768];
    char game_dir[800];
    Zip *jar;
    StrMap index;       /* "minecraft/sounds/x.ogg" -> hash string */
    int inited;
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

int assets_init(const char *root) {
    if (A.inited) assets_shutdown();
    snprintf(A.root, sizeof A.root, "%s", root && *root ? root : ".");
    size_t rl = strlen(A.root);
    while (rl > 1 && (A.root[rl - 1] == '/' || A.root[rl - 1] == '\\')) A.root[--rl] = 0;
    snprintf(A.game_dir, sizeof A.game_dir, "%s/1.12.2", A.root);
    char path[1024];
    snprintf(path, sizeof path, "%s/libraries/com/mojang/minecraft/1.12.2/minecraft-1.12.2-client.jar", A.root);
    A.jar = zip_open(path);
    if (!A.jar) log_warn("assets: unable to open client jar %s", path);
    load_index();
    A.inited = 1;
    return A.jar != NULL;
}

void assets_shutdown(void) {
    if (A.jar) zip_close(A.jar);
    A.jar = NULL;
    for (uint32_t i = 0; i < A.index.cap; i++) if (A.index.keys[i]) free(A.index.vals[i]);
    strmap_free(&A.index);
    A.inited = 0;
}

const char *assets_root(void) { return A.root; }
const char *assets_game_dir(void) { return A.game_dir; }

uint8_t *assets_load(const char *ns, const char *path, size_t *len) {
    char name[1024];
    if (!ns || !*ns) ns = "minecraft";
    if (A.jar) {
        snprintf(name, sizeof name, "assets/%s/%s", ns, path);
        uint8_t *d = zip_read(A.jar, name, len);
        if (d) return d;
    }
    snprintf(name, sizeof name, "%s/%s", ns, path);
    const char *hash = strmap_get(&A.index, name);
    if (!hash) return NULL;
    char file[1200];
    snprintf(file, sizeof file, "%s/assets/objects/%.2s/%s", A.root, hash, hash);
    return file_read(file, len);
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
    char name[1024];
    if (!ns || !*ns) ns = "minecraft";
    if (A.jar) {
        snprintf(name, sizeof name, "assets/%s/%s", ns, path);
        if (zip_has(A.jar, name)) return 1;
    }
    snprintf(name, sizeof name, "%s/%s", ns, path);
    return strmap_get(&A.index, name) != NULL;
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
    if (A.jar) {
        for (int i = 0; i < A.jar->count; i++) {
            const char *nm = A.jar->entries[i].name;
            size_t l = strlen(nm);
            if (l == 0 || nm[l - 1] == '/') continue;   /* directory entries */
            if (!strncmp(nm, pre, pl)) fn(ctx, nm + base);
        }
    }
    /* asset index entries (sounds, other languages...) that are not in the jar */
    char ipre[512];
    int ib = snprintf(ipre, sizeof ipre, "%s/", ns);
    snprintf(ipre + ib, sizeof ipre - (size_t)ib, "%s", dir_prefix ? dir_prefix : "");
    size_t ipl = strlen(ipre);
    for (uint32_t i = 0; i < A.index.cap; i++) {
        const char *k = A.index.keys[i];
        if (!k || strncmp(k, ipre, ipl)) continue;
        if (A.jar) {
            char jn[1024];
            snprintf(jn, sizeof jn, "assets/%s", k);
            if (zip_has(A.jar, jn)) continue;
        }
        fn(ctx, k + ib);
    }
}
