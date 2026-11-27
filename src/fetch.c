/* fetch.c - --fetch-assets: the game files a vanilla 1.12.2 installation has, downloaded from Mojang's public servers
 * the way the launcher downloads them, into the layout the client reads.
 *
 * The chain is the launcher's: the version manifest (piston-meta.mojang.com, over https) names the 1.12.2 version
 * JSON and its SHA-1; that JSON names the client jar, the asset index (id "1.12") and the libraries, each with its
 * SHA-1 and size; the index names every asset object by its SHA-1, served from resources.download.minecraft.net as
 * <first two hex digits>/<sha1>. Every file is checked against the hash and size that names it before it is put in
 * place - downloaded to <file>.part, verified, renamed - so an interrupted or corrupted download never leaves a file
 * the client would read, and a file that is already there and matches is not downloaded again: running it a second
 * time resumes where the first stopped. A failed download is retried (FETCH_TRIES times, waiting longer each time),
 * and so is one that stalls: no byte for FETCH_STALL_MS is a failure (g_http_read_timeout_ms, net_http.c), where the
 * game's own downloads wait for ever as HttpURLConnection does.
 *
 * Nothing here is new transport: the GET is net_http.c's (the resource pack downloader's), https is src/tls/net_tls.c
 * on the libssl every build links, the JSON parser is json.c and the SHA-1 is net_crypto.c's, so no curl, ftp(1),
 * Python or sha1sum is needed on any system. The client jar's default resources are imported with
 * assets_import_jar, and the jar is kept at the path the Forge layer's build reads it from (java/Makefile CLIENT_JAR).
 *
 * Two environment variables point it somewhere else, for testing against a local stand-in only: SC_FETCH_MANIFEST
 * (the manifest's URL) and SC_FETCH_OBJECTS (the objects' base URL); the rest of the URLs come from the manifests
 * themselves. SC_FETCH_THREADS sets the parallel downloads (default 8). */
#include "fetch.h"
#include "assets.h"
#include "net.h"
#include "util.h"
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FETCH_MANIFEST_URL "https://piston-meta.mojang.com/mc/game/version_manifest_v2.json"
#define FETCH_OBJECTS_URL  "https://resources.download.minecraft.net"
#define FETCH_VERSION      "1.12.2"
#define FETCH_INDEX_ID     "1.12"                 /* the index assets.c reads: assets/indexes/1.12.json */
#define FETCH_CLIENT_JAR   "libraries/com/mojang/minecraft/1.12.2/minecraft-1.12.2-client.jar"
#define FETCH_TRIES        5
#define FETCH_STALL_MS     30000
#define FETCH_MAX_THREADS  32

/* the launcher's rule evaluation (Rule.getAppliedAction): this system's name as the version JSON spells it; the
 * BSDs have none of their own and take the Linux libraries, which are the same jars */
#if defined(_WIN32)
#define FETCH_OS "windows"
#elif defined(__APPLE__)
#define FETCH_OS "osx"
#else
#define FETCH_OS "linux"
#endif

typedef struct {
    char url[1200];
    char path[1200];
    char sha1[41];          /* lower-case hex; empty: nothing to check against (the manifest) */
    int64_t size;           /* -1: not given */
} FetchFile;

enum { FETCH_FAILED, FETCH_SKIPPED, FETCH_GOT };

/* the workers log too: one line at a time */
static NetMutex *g_log_lock;

static void flog(int warn, const char *fmt, ...) {
    char msg[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    if (g_log_lock) net_mutex_lock(g_log_lock);
    if (warn) log_warn("%s", msg);
    else log_info("%s", msg);
    if (g_log_lock) net_mutex_unlock(g_log_lock);
}

/* a size for the log: "12.3 MB", or "45 KB" below a megabyte */
typedef struct { char s[32]; } SizeText;
static SizeText size_text(int64_t bytes) {
    SizeText t;
    if (bytes >= 1000000) snprintf(t.s, sizeof t.s, "%.1f MB", (double)bytes / 1e6);
    else if (bytes >= 1000) snprintf(t.s, sizeof t.s, "%.0f KB", (double)bytes / 1e3);
    else snprintf(t.s, sizeof t.s, "%d bytes", (int)bytes);
    return t;
}

/* the SHA-1 (as lower-case hex) and length of a file; 0 when it cannot be read */
static int sha1_file(const char *path, char hex[41], int64_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    enum { CHUNK = 65536 };
    uint8_t *buf = xmalloc(CHUNK);   /* not on the stack: the workers' stacks are the system's default */
    Sha1 s;
    sha1_init(&s);
    int64_t total = 0;
    size_t n;
    while ((n = fread(buf, 1, CHUNK, f)) > 0) {
        sha1_update(&s, buf, n);
        total += (int64_t)n;
    }
    int bad = ferror(f);
    fclose(f);
    free(buf);
    if (bad) return 0;
    uint8_t d[20];
    sha1_final(&s, d);
    for (int i = 0; i < 20; i++) snprintf(hex + 2 * i, 3, "%02x", d[i]);
    *size = total;
    return 1;
}

static int matches(const FetchFile *f, const char *hex, int64_t size) {
    return f->sha1[0] && !strcmp(hex, f->sha1) && (f->size < 0 || size == f->size);
}

/* a 40-digit hex SHA-1, lower-cased into out; 0 when it is not one */
static int take_sha1(const char *s, char out[41]) {
    if (!s || strlen(s) != 40) return 0;
    for (int i = 0; i < 40; i++) {
        if (!isxdigit((unsigned char)s[i])) return 0;
        out[i] = (char)tolower((unsigned char)s[i]);
    }
    out[40] = 0;
    return 1;
}

/* a relative path out of a manifest: no way out of the directory it is joined to */
static int safe_rel_path(const char *p) {
    if (!p || !p[0] || p[0] == '/' || strchr(p, '\\') || strchr(p, ':') || strstr(p, "..")) return 0;
    return 1;
}

static int make_parent(const char *file) {
    char dir[1200];
    snprintf(dir, sizeof dir, "%s", file);
    char *slash = strrchr(dir, '/');
    if (!slash) return 1;
    *slash = 0;
    return dir_create_all(dir) || file_exists(dir);
}

/* One file: kept when it is there and matches, else downloaded to <path>.part, checked, and renamed into place.
 * *got is the bytes downloaded. */
static int fetch_file(const FetchFile *f, int64_t *got, char *err, size_t errlen) {
    char hex[41];
    int64_t size;
    *got = 0;
    err[0] = 0;
    if (f->sha1[0] && sha1_file(f->path, hex, &size)) {
        if (matches(f, hex, size)) return FETCH_SKIPPED;
        flog(1, "fetch: %s is not the file the manifest names (%lld bytes, SHA-1 %s); downloading it again", f->path,
             (long long)size, hex);
    }
    if (!make_parent(f->path)) {
        snprintf(err, errlen, "cannot create the directory for %s", f->path);
        return FETCH_FAILED;
    }
    char part[1300];
    snprintf(part, sizeof part, "%s.part", f->path);
    for (int attempt = 1; attempt <= FETCH_TRIES; attempt++) {
        if (attempt > 1) net_sleep_ms(1000 << (attempt - 2));      /* 1, 2, 4, 8 s */
        remove(part);   /* net_http_download keeps a file of the advertised length; this one must be fresh */
        char herr[600] = "";
        if (!net_http_download(f->url, NULL, 0, part, 0, NULL, NULL, NULL, herr, sizeof herr)) {
            snprintf(err, errlen, "%s", herr[0] ? herr : "the download failed");
        } else if (!sha1_file(part, hex, &size)) {
            snprintf(err, errlen, "cannot read back %s", part);
        } else if (f->sha1[0] && !matches(f, hex, size)) {
            if (f->size >= 0)
                snprintf(err, errlen, "got %lld bytes with SHA-1 %s, expected %lld bytes with SHA-1 %s", (long long)size,
                         hex, (long long)f->size, f->sha1);
            else
                snprintf(err, errlen, "got SHA-1 %s, expected %s", hex, f->sha1);
        } else {
            remove(f->path);                                     /* rename(2) over a file fails on Windows */
            if (rename(part, f->path) != 0) {
                snprintf(err, errlen, "cannot rename %s to %s", part, f->path);
                remove(part);
                return FETCH_FAILED;                             /* a local failure: trying again changes nothing */
            }
            *got = size;
            return FETCH_GOT;
        }
        flog(1, "fetch: %s (try %d of %d): %s", f->url, attempt, FETCH_TRIES, err);
    }
    remove(part);
    return FETCH_FAILED;
}

/* fetch_file for one of the files the steps below cannot go on without; temporary: read once and removed */
static int fetch_required(const FetchFile *f, const char *what, int temporary, int *downloaded) {
    char err[700];
    int64_t got;
    int r = fetch_file(f, &got, err, sizeof err);
    if (r == FETCH_FAILED) { flog(1, "fetch: could not download %s from %s: %s", what, f->url, err); return 0; }
    if (r == FETCH_SKIPPED) flog(0, "fetch: %s is already there and valid (%s)", what, f->path);
    else if (temporary) flog(0, "fetch: %s downloaded (%s)", what, size_text(got).s);
    else flog(0, "fetch: %s downloaded (%s, %s)", what, f->path, size_text(got).s);
    if (downloaded) *downloaded = r == FETCH_GOT;
    return 1;
}

static JVal *read_json(const char *path) {
    size_t n;
    char *txt = (char *)file_read(path, &n);
    if (!txt) return NULL;
    JVal *j = json_parse(txt);
    free(txt);
    if (j && j->type != J_OBJ) { json_free(j); j = NULL; }
    return j;
}

/* a {"sha1", "size", "url"} download entry of the version JSON */
static int take_download(const JVal *d, FetchFile *f, const char *root, const char *rel) {
    const char *url = json_str(d, "url", NULL);
    if (!d || d->type != J_OBJ || !url || !take_sha1(json_str(d, "sha1", NULL), f->sha1)) return 0;
    snprintf(f->url, sizeof f->url, "%s", url);
    snprintf(f->path, sizeof f->path, "%s/%s", root, rel);
    f->size = (int64_t)json_num(d, "size", -1);
    return 1;
}

/* Rule.getAppliedAction over a library's rules: no rules is allowed; otherwise the last rule that applies decides.
 * A rule on launcher features (demo, custom resolution) never applies to a library. */
static int library_allowed(const JVal *lib) {
    const JVal *rules = json_get(lib, "rules");
    if (!rules || rules->type != J_ARR) return 1;
    int allow = 0;
    for (int i = 0; i < rules->count; i++) {
        const JVal *r = rules->items[i];
        if (!r || r->type != J_OBJ || json_get(r, "features")) continue;
        const JVal *os = json_get(r, "os");
        const char *name = os ? json_str(os, "name", NULL) : NULL;
        if (name && strcmp(name, FETCH_OS)) continue;
        allow = !strcmp(json_str(r, "action", "allow"), "allow");
    }
    return allow;
}

/* ---- the parallel part: the asset objects and the libraries ---- */
typedef struct {
    FetchFile *files;
    int count;
    NetMutex *lock;
    int next, done, skipped, failed;
    int64_t bytes_done, bytes_got;   /* bytes accounted for (downloaded or already there) / downloaded */
} FetchPool;

static void pool_worker(void *arg) {
    FetchPool *p = arg;
    char err[700];
    for (;;) {
        net_mutex_lock(p->lock);
        int i = p->next < p->count ? p->next++ : -1;
        net_mutex_unlock(p->lock);
        if (i < 0) return;
        const FetchFile *f = &p->files[i];
        int64_t got;
        int r = fetch_file(f, &got, err, sizeof err);
        if (r == FETCH_FAILED) flog(1, "fetch: gave up on %s: %s", f->url, err);
        net_mutex_lock(p->lock);
        p->done++;
        if (r == FETCH_SKIPPED) p->skipped++;
        if (r == FETCH_FAILED) p->failed++;
        else p->bytes_done += f->size > 0 ? f->size : got;
        p->bytes_got += got;
        net_mutex_unlock(p->lock);
    }
}

static int pool_threads(int count) {
    const char *e = getenv("SC_FETCH_THREADS");
    int n = e && *e ? atoi(e) : 8;
    if (n < 1) n = 1;
    if (n > FETCH_MAX_THREADS) n = FETCH_MAX_THREADS;
    return n > count ? (count > 0 ? count : 1) : n;
}

/* every file of the list, on a few threads, with a progress line every few seconds; 1 when none failed */
static int fetch_all(FetchFile *files, int count, const char *what) {
    if (count == 0) return 1;
    FetchPool p;
    memset(&p, 0, sizeof p);
    p.files = files;
    p.count = count;
    p.lock = net_mutex_new();
    int64_t total = 0;
    for (int i = 0; i < count; i++) if (files[i].size > 0) total += files[i].size;
    int nt = pool_threads(count);
    flog(0, "fetch: %d %s, %s, on %d threads", count, what, size_text(total).s, nt);
    NetThread *threads[FETCH_MAX_THREADS];
    int started = 0;
    for (int i = 0; i < nt; i++) {
        threads[started] = net_thread_start(pool_worker, &p);
        if (threads[started]) started++;
    }
    if (!started) pool_worker(&p);                   /* no threads: the same work on this one */
    double last = net_time();
    int last_done = 0;
    for (;;) {
        net_mutex_lock(p.lock);
        int done = p.done, failed = p.failed;
        int64_t bytes = p.bytes_done;
        net_mutex_unlock(p.lock);
        if (done >= count) break;
        if (net_time() - last >= 3.0 && done != last_done) {   /* every few seconds, while it moves */
            last = net_time();
            last_done = done;
            flog(0, "fetch: %s: %d of %d (%s of %s)%s", what, done, count, size_text(bytes).s, size_text(total).s,
                 failed ? ", some failed" : "");
        }
        net_sleep_ms(100);
    }
    for (int i = 0; i < started; i++) net_thread_join(threads[i]);
    net_mutex_free(p.lock);
    flog(p.failed ? 1 : 0, "fetch: %s: %d downloaded (%s), %d already there and valid, %d failed", what,
         count - p.skipped - p.failed, size_text(p.bytes_got).s, p.skipped, p.failed);
    return p.failed == 0;
}

/* the index's objects, one file per distinct hash (several names share some) */
static FetchFile *index_objects(const JVal *index, const char *root, const char *base, int *count) {
    const JVal *objs = json_get(index, "objects");
    *count = 0;
    if (!objs || objs->type != J_OBJ) return NULL;
    FetchFile *files = xcalloc((size_t)objs->count + 1, sizeof *files);
    StrMap seen = {0};
    int n = 0;
    for (int i = 0; i < objs->count; i++) {
        FetchFile *f = &files[n];
        if (!take_sha1(json_str(objs->items[i], "hash", NULL), f->sha1)) {
            flog(1, "fetch: the index's entry %s has no valid hash; skipped", objs->keys[i]);
            continue;
        }
        if (strmap_get(&seen, f->sha1)) continue;
        strmap_put(&seen, f->sha1, (void *)1);
        f->size = (int64_t)json_num(objs->items[i], "size", -1);
        snprintf(f->url, sizeof f->url, "%s/%.2s/%s", base, f->sha1, f->sha1);
        snprintf(f->path, sizeof f->path, "%s/assets/objects/%.2s/%s", root, f->sha1, f->sha1);
        n++;
    }
    strmap_free(&seen);
    *count = n;
    return files;
}

/* the version's libraries this system's launcher would put on the class path: the artifacts, not the natives */
static FetchFile *version_libraries(const JVal *version, const char *root, int *count) {
    const JVal *libs = json_get(version, "libraries");
    *count = 0;
    if (!libs || libs->type != J_ARR) return NULL;
    FetchFile *files = xcalloc((size_t)libs->count + 1, sizeof *files);
    int n = 0;
    for (int i = 0; i < libs->count; i++) {
        const JVal *lib = libs->items[i];
        if (!lib || lib->type != J_OBJ || !library_allowed(lib)) continue;
        const JVal *art = json_get(json_get(lib, "downloads"), "artifact");
        const char *path = art ? json_str(art, "path", NULL) : NULL;
        if (!path) continue;                          /* natives only: nothing the class path or the shim reads */
        char rel[1100];
        snprintf(rel, sizeof rel, "libraries/%s", path);
        if (!safe_rel_path(path) || !take_download(art, &files[n], root, rel)) {
            flog(1, "fetch: library %s has no usable download entry; skipped", json_str(lib, "name", "?"));
            continue;
        }
        n++;
    }
    *count = n;
    return files;
}

int fetch_game_files(const char *root, int libraries) {
    const char *manifest_url = getenv("SC_FETCH_MANIFEST");
    const char *objects_url = getenv("SC_FETCH_OBJECTS");
    if (manifest_url && *manifest_url) flog(1, "fetch: SC_FETCH_MANIFEST: the manifest comes from %s", manifest_url);
    else manifest_url = FETCH_MANIFEST_URL;
    if (objects_url && *objects_url) flog(1, "fetch: SC_FETCH_OBJECTS: the objects come from %s", objects_url);
    else objects_url = FETCH_OBJECTS_URL;
    char base[1024];
    snprintf(base, sizeof base, "%s", objects_url);
    for (size_t l = strlen(base); l > 0 && base[l - 1] == '/'; l--) base[l - 1] = 0;
    g_log_lock = net_mutex_new();
    g_http_read_timeout_ms = FETCH_STALL_MS;
    flog(0, "fetch: Minecraft %s's game files from Mojang's servers into %s", FETCH_VERSION, root);
    int ok = 0;
    JVal *manifest = NULL, *version = NULL, *index = NULL;
    FetchFile *objects = NULL, *libs = NULL;
    FetchFile f;
    char manifest_path[1100], version_path[1100];
    snprintf(manifest_path, sizeof manifest_path, "%s/assets/version_manifest_v2.json", root);
    snprintf(version_path, sizeof version_path, "%s/assets/%s.json", root, FETCH_VERSION);

    /* 1. the version manifest, which has no hash of its own: https is what vouches for it */
    memset(&f, 0, sizeof f);
    snprintf(f.url, sizeof f.url, "%s", manifest_url);
    snprintf(f.path, sizeof f.path, "%s", manifest_path);
    f.size = -1;
    if (!fetch_required(&f, "the version manifest", 1, NULL)) goto out;
    manifest = read_json(manifest_path);
    remove(manifest_path);
    const JVal *versions = json_get(manifest, "versions");
    const JVal *entry = NULL;
    for (int i = 0; versions && versions->type == J_ARR && i < versions->count && !entry; i++)
        if (!strcmp(json_str(versions->items[i], "id", ""), FETCH_VERSION)) entry = versions->items[i];
    if (!entry || !json_str(entry, "url", NULL)) { flog(1, "fetch: the version manifest does not list %s", FETCH_VERSION); goto out; }

    /* 2. the version JSON, checked against the manifest's SHA-1 when it gives one (v2 does) */
    memset(&f, 0, sizeof f);
    snprintf(f.url, sizeof f.url, "%s", json_str(entry, "url", ""));
    snprintf(f.path, sizeof f.path, "%s", version_path);
    f.size = -1;
    if (json_str(entry, "sha1", NULL) && !take_sha1(json_str(entry, "sha1", NULL), f.sha1)) {
        flog(1, "fetch: the manifest's SHA-1 for %s is not one", FETCH_VERSION);
        goto out;
    }
    remove(version_path);   /* not kept between runs: always the manifest's current one */
    if (!fetch_required(&f, "the " FETCH_VERSION " version JSON", 1, NULL)) goto out;
    version = read_json(version_path);
    remove(version_path);
    if (!version) { flog(1, "fetch: the %s version JSON does not parse", FETCH_VERSION); goto out; }

    /* 3. the client jar, then its default resources into resources/ (assets_import_jar) when the jar is new or they
     *    were never imported. resources/index.txt is removed first and the import writes it last, so an import cut
     *    short leaves none, and is done again on the next run. */
    memset(&f, 0, sizeof f);
    if (!take_download(json_get(json_get(version, "downloads"), "client"), &f, root, FETCH_CLIENT_JAR)) {
        flog(1, "fetch: the version JSON has no client download");
        goto out;
    }
    int jar_new = 0;
    if (!fetch_required(&f, "the client jar", 0, &jar_new)) goto out;
    /* the realms library, whose assets are the rest of vanilla's default resources (the "realms" domain: its
     * en_us.lang and the Realms screens' textures; assets.c REALMS_JAR). Only the jar: no Realms service is asked. */
    int realms_new = 0;
    {
        const JVal *libs = json_get(version, "libraries");
        for (int i = 0; libs && libs->type == J_ARR && i < libs->count; i++) {
            const JVal *art = json_get(json_get(libs->items[i], "downloads"), "artifact");
            const char *path = art ? json_str(art, "path", NULL) : NULL;
            if (!path || strcmp(path, "com/mojang/realms/1.10.22/realms-1.10.22.jar")) continue;
            FetchFile rf;
            memset(&rf, 0, sizeof rf);
            if (take_download(art, &rf, root, "libraries/com/mojang/realms/1.10.22/realms-1.10.22.jar"))
                fetch_required(&rf, "the realms library", 0, &realms_new);   /* not fatal: only its screens' text */
            break;
        }
    }
    char probe[1200];
    snprintf(probe, sizeof probe, "%s/resources/index.txt", root);
    if (realms_new && !jar_new && file_exists(probe)) assets_import_realms_jar(root);
    if (jar_new || !file_exists(probe)) {
        flog(0, "fetch: importing the default resources from %s", f.path);
        remove(probe);
        if (!assets_import_jar(f.path, root)) { flog(1, "fetch: the import of the default resources failed"); goto out; }
    } else {
        flog(0, "fetch: the default resources are already imported (%s)", probe);
    }

    /* 4. the asset index */
    const JVal *ai = json_get(version, "assetIndex");
    const char *index_id = json_str(ai, "id", "");
    if (strcmp(index_id, FETCH_INDEX_ID)) {
        flog(1, "fetch: the version JSON names asset index \"%s\", but the client reads %s", index_id, FETCH_INDEX_ID);
        goto out;
    }
    memset(&f, 0, sizeof f);
    if (!take_download(ai, &f, root, "assets/indexes/" FETCH_INDEX_ID ".json")) {
        flog(1, "fetch: the version JSON's asset index has no download");
        goto out;
    }
    if (!fetch_required(&f, "the asset index", 0, NULL)) goto out;
    index = read_json(f.path);
    if (!index) { flog(1, "fetch: %s does not parse", f.path); goto out; }

    /* 5. the objects, and the libraries when asked for */
    int nobj = 0, nlib = 0;
    objects = index_objects(index, root, base, &nobj);
    if (!nobj) { flog(1, "fetch: the asset index lists no objects"); goto out; }
    ok = fetch_all(objects, nobj, "asset objects");
    if (libraries) {
        libs = version_libraries(version, root, &nlib);
        if (!fetch_all(libs, nlib, "libraries")) ok = 0;
    }
    if (ok) flog(0, "fetch: done; the game files are complete under %s", root);
    else flog(1, "fetch: not every file could be downloaded; run it again to retry the missing ones");
out:
    free(objects);
    free(libs);
    json_free(index);
    json_free(version);
    json_free(manifest);
    net_mutex_free(g_log_lock);
    g_log_lock = NULL;
    return ok;
}
