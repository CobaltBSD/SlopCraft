/* fetch.c - the game files a vanilla 1.12.2 installation has, downloaded from Mojang's public servers the way the
 * launcher downloads them, into the layout the client reads: --fetch-assets / --fetch-libraries, the first-run
 * screen (gui_fetch.c), which runs the same fetch_run on a thread of its own with a progress callback and a cancel
 * flag, and the y/N question the front ends without such a screen ask at a terminal (fetch_offer_text).
 *
 * The chain is the launcher's: the version manifest (piston-meta.mojang.com, over https) names the 1.12.2 version
 * JSON and its SHA-1; that JSON names the client jar, the asset index (id "1.12") and the libraries, each with its
 * SHA-1 and size; the index names every asset object by its SHA-1, served from resources.download.minecraft.net as
 * <first two hex digits>/<sha1>. Every file is checked against the hash and size that names it before it is put in
 * place - downloaded to <file>.part, verified, renamed - so an interrupted, cancelled or corrupted download never
 * leaves a file the client would read, and a file that is already there and matches is not downloaded again: running
 * it a second time resumes where the first stopped. A failed download is retried (FETCH_TRIES times, waiting longer
 * each time), and so is one that stalls: no byte for FETCH_STALL_MS is a failure (g_http_read_timeout_ms,
 * net_http.c), where the game's own downloads wait for ever as HttpURLConnection does. Cancelling stops every
 * download at its next read (net_http_download's cancel flag) and every wait between tries; the .part files are
 * removed.
 *
 * Nothing here is new transport: the GET is net_http.c's (the resource pack downloader's), https is src/tls/net_tls.c
 * on the libssl every build links, the JSON parser is json.c and the SHA-1 is net_crypto.c's, so no curl, ftp(1),
 * Python or sha1sum is needed on any system. The client jar's default resources are imported with
 * assets_import_jar, and the jar is kept at the path the Forge layer's build reads it from (java/Makefile CLIENT_JAR).
 * The import comes last, after the objects: resources/index.txt is what a client takes for "the game files are
 * there" (assets_init), so a run that was cancelled or failed half-way leaves a root the next start still offers to
 * complete, never one that starts with half its sounds.
 *
 * The client jar is trusted because of the chain, not because of anything in this file: its SHA-1 and size are the
 * version JSON's, whose SHA-1 is the manifest's, which comes over https from Mojang. Two environment variables point
 * it somewhere else, for testing against a local stand-in only: SC_FETCH_MANIFEST (the manifest's URL) and
 * SC_FETCH_OBJECTS (the objects' base URL); the rest of the URLs come from the manifests themselves, so a stand-in
 * manifest is the only way a jar other than Mojang's passes the check (the fetchui suite's stand-in server,
 * tests/test_fetchui.c, is one: 127.0.0.1 only). SC_FETCH_THREADS sets the parallel downloads (default 8), and
 * SC_FETCH_ASK=1 has fetch_offer_text ask its question of a pipe (testing). */
#include "fetch.h"
#include "assets.h"
#include "net.h"
#include "util.h"
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <io.h>
#define SC_ISATTY(fd) _isatty(fd)
#else
#include <unistd.h>
#define SC_ISATTY(fd) isatty(fd)
#endif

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

enum { FILE_FAILED, FILE_SKIPPED, FILE_GOT, FILE_CANCELLED };

/* The run: one at a time (fetch.h). The lock serialises the log lines of the workers, the status and the progress
 * callback. */
typedef struct {
    NetMutex *lock;
    FetchStatus st;
    const FetchOptions *opt;
} FetchRun;

static FetchRun *g_run;

static int cancelled(void) {
    return g_run && g_run->opt->cancel && *g_run->opt->cancel;
}

/* the status changed: tell the caller (under the lock) */
static void notify_locked(void) {
    if (g_run->opt->progress) g_run->opt->progress(g_run->opt->ctx, &g_run->st);
}

static void flog(int warn, const char *fmt, ...) {
    char msg[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    if (g_run) net_mutex_lock(g_run->lock);
    if (warn) log_warn("%s", msg);
    else log_info("%s", msg);
    if (g_run) net_mutex_unlock(g_run->lock);
}

/* the run's reason for failing, for the screen: the first one a stage reports is kept */
static void set_error(const char *fmt, ...) {
    char msg[sizeof g_run->st.error];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    net_mutex_lock(g_run->lock);
    if (!g_run->st.error[0]) snprintf(g_run->st.error, sizeof g_run->st.error, "%s", msg);
    log_warn("fetch: %s", msg);
    notify_locked();
    net_mutex_unlock(g_run->lock);
}

/* a new stage of files_total files (-1: not known yet) and bytes_total bytes (0: not known) */
static void set_stage(int stage, int files_total, int64_t bytes_total) {
    net_mutex_lock(g_run->lock);
    g_run->st.stage = stage;
    g_run->st.files_done = g_run->st.files_failed = 0;
    g_run->st.files_total = files_total;
    g_run->st.bytes_done = 0;
    g_run->st.bytes_total = bytes_total;
    notify_locked();
    net_mutex_unlock(g_run->lock);
}

const char *fetch_stage_name(int stage) {
    switch (stage) {
    case FETCH_STAGE_MANIFEST:  return "the version manifest";
    case FETCH_STAGE_VERSION:   return "the " FETCH_VERSION " version JSON";
    case FETCH_STAGE_CLIENT:    return "the client jar";
    case FETCH_STAGE_IMPORT:    return "the default resources (import)";
    case FETCH_STAGE_INDEX:     return "the asset index";
    case FETCH_STAGE_OBJECTS:   return "the asset objects";
    case FETCH_STAGE_LIBRARIES: return "the libraries";
    case FETCH_STAGE_DONE:      return "done";
    default:                    return "?";
    }
}

const char *fetch_manifest_source(char *buf, int n) {
    const char *m = getenv("SC_FETCH_MANIFEST");
    if (m && *m) snprintf(buf, (size_t)n, "%s", m);
    else snprintf(buf, (size_t)n, "piston-meta.mojang.com");
    return buf;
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

/* The bytes of the download in flight on one thread, folded into the stage's bytes_done as they come
 * (net_http_download's progress callback) and taken out again when the file is settled */
typedef struct { int64_t inflight; } Flight;

static void flight_progress(void *ctx, int what, int64_t value) {
    Flight *fl = ctx;
    if (what != NET_HTTP_BYTES || !g_run) return;
    net_mutex_lock(g_run->lock);
    int64_t d = value - fl->inflight;
    fl->inflight = value;
    g_run->st.bytes_done += d;
    g_run->st.bytes_downloaded += d;
    notify_locked();
    net_mutex_unlock(g_run->lock);
}

/* the in-flight bytes of a try that did not land: out of the counts again */
static void flight_drop(Flight *fl) {
    if (!fl->inflight) return;
    net_mutex_lock(g_run->lock);
    g_run->st.bytes_done -= fl->inflight;
    g_run->st.bytes_downloaded -= fl->inflight;
    fl->inflight = 0;
    notify_locked();
    net_mutex_unlock(g_run->lock);
}

/* a wait between two tries, cut short by a cancel */
static void backoff(int ms) {
    for (int waited = 0; waited < ms && !cancelled(); waited += 50) net_sleep_ms(50);
}

/* One file: kept when it is there and matches, else downloaded to <path>.part, checked, and renamed into place.
 * *got is the bytes downloaded; fl, when not NULL, gets the bytes in flight (and keeps the landed file's bytes in the
 * stage's count: the caller settles it). */
static int fetch_file(const FetchFile *f, Flight *fl, int64_t *got, char *err, size_t errlen) {
    char hex[41];
    int64_t size;
    *got = 0;
    err[0] = 0;
    if (f->sha1[0] && sha1_file(f->path, hex, &size)) {
        if (matches(f, hex, size)) return FILE_SKIPPED;
        flog(1, "fetch: %s is not the file the manifest names (%lld bytes, SHA-1 %s); downloading it again", f->path,
             (long long)size, hex);
    }
    if (!make_parent(f->path)) {
        snprintf(err, errlen, "cannot create the directory for %s", f->path);
        return FILE_FAILED;
    }
    char part[1300];
    snprintf(part, sizeof part, "%s.part", f->path);
    Flight local = {0};
    if (!fl) fl = &local;
    volatile int *cancel = g_run ? g_run->opt->cancel : NULL;
    for (int attempt = 1; attempt <= FETCH_TRIES; attempt++) {
        if (attempt > 1) backoff(1000 << (attempt - 2));      /* 1, 2, 4, 8 s */
        if (cancelled()) break;
        remove(part);   /* net_http_download keeps a file of the advertised length; this one must be fresh */
        char herr[600] = "";
        if (!net_http_download(f->url, NULL, 0, part, 0, flight_progress, fl, cancel, herr, sizeof herr)) {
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
                flight_drop(fl);
                return FILE_FAILED;                              /* a local failure: trying again changes nothing */
            }
            *got = size;
            return FILE_GOT;
        }
        flight_drop(fl);
        if (cancelled()) break;
        flog(1, "fetch: %s (try %d of %d): %s", f->url, attempt, FETCH_TRIES, err);
    }
    remove(part);
    flight_drop(fl);
    if (cancelled()) { snprintf(err, errlen, "cancelled"); return FILE_CANCELLED; }
    return FILE_FAILED;
}

/* fetch_file for one of the files the steps below cannot go on without, as a stage of its own (stage >= 0) or one
 * of the current stage's files (-1: counted in its totals already); temporary: read once and removed. Returns 1,
 * 0 failed, -1 cancelled. */
static int fetch_required(const FetchFile *f, const char *what, int stage, int temporary, int *downloaded) {
    char err[700];
    int64_t got;
    if (stage >= 0) set_stage(stage, 1, f->size > 0 ? f->size : 0);
    Flight fl = {0};
    int r = fetch_file(f, &fl, &got, err, sizeof err);
    if (r == FILE_CANCELLED) return -1;
    if (r == FILE_FAILED) { set_error("could not download %s from %s: %s", what, f->url, err); return 0; }
    net_mutex_lock(g_run->lock);
    g_run->st.files_done++;
    g_run->st.bytes_done += (f->size > 0 ? f->size : got) - fl.inflight;   /* the in-flight bytes were counted */
    notify_locked();
    net_mutex_unlock(g_run->lock);
    if (r == FILE_SKIPPED) flog(0, "fetch: %s is already there and valid (%s)", what, f->path);
    else if (temporary) flog(0, "fetch: %s downloaded (%s)", what, size_text(got).s);
    else flog(0, "fetch: %s downloaded (%s, %s)", what, f->path, size_text(got).s);
    if (downloaded) *downloaded = r == FILE_GOT;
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
    int next;               /* under g_run->lock, as are the status counts */
    int skipped, got;
    const char *what;
} FetchPool;

static void pool_worker(void *arg) {
    FetchPool *p = arg;
    char err[700];
    for (;;) {
        net_mutex_lock(g_run->lock);
        int i = p->next < p->count && !cancelled() ? p->next++ : -1;
        net_mutex_unlock(g_run->lock);
        if (i < 0) return;
        const FetchFile *f = &p->files[i];
        int64_t got;
        Flight fl = {0};
        int r = fetch_file(f, &fl, &got, err, sizeof err);
        if (r == FILE_CANCELLED) return;
        if (r == FILE_FAILED) {
            flog(1, "fetch: gave up on %s: %s", f->url, err);
            set_error("could not download one of %s, %s: %s", p->what, f->url, err);
        }
        net_mutex_lock(g_run->lock);
        g_run->st.files_done++;
        if (r == FILE_SKIPPED) p->skipped++;
        if (r == FILE_GOT) p->got++;
        if (r == FILE_FAILED) g_run->st.files_failed++;
        else g_run->st.bytes_done += (f->size > 0 ? f->size : got) - fl.inflight;
        notify_locked();
        net_mutex_unlock(g_run->lock);
    }
}

static int pool_threads(int count) {
    const char *e = getenv("SC_FETCH_THREADS");
    int n = e && *e ? atoi(e) : 8;
    if (n < 1) n = 1;
    if (n > FETCH_MAX_THREADS) n = FETCH_MAX_THREADS;
    return n > count ? (count > 0 ? count : 1) : n;
}

/* every file of the list as a stage of its own, on a few threads, with a progress line every few seconds; 1 when
 * none failed, 0 when some did, -1 cancelled */
static int fetch_all(FetchFile *files, int count, int stage, const char *what) {
    int64_t total = 0;
    for (int i = 0; i < count; i++) if (files[i].size > 0) total += files[i].size;
    set_stage(stage, count, total);
    if (count == 0) return 1;
    FetchPool p;
    memset(&p, 0, sizeof p);
    p.files = files;
    p.count = count;
    p.what = what;
    int nt = pool_threads(count);
    int64_t before = g_run->st.bytes_downloaded;
    flog(0, "fetch: %s: %d files, %s, on %d threads", what, count, size_text(total).s, nt);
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
        net_mutex_lock(g_run->lock);
        int done = g_run->st.files_done, failed = g_run->st.files_failed;
        int64_t bytes = g_run->st.bytes_done;
        net_mutex_unlock(g_run->lock);
        if (done >= count || cancelled()) break;     /* cancelled: the workers stop at their next read */
        if (net_time() - last >= 3.0 && done != last_done) {   /* every few seconds, while it moves */
            last = net_time();
            last_done = done;
            flog(0, "fetch: %s: %d of %d (%s of %s)%s", what, done, count, size_text(bytes).s, size_text(total).s,
                 failed ? ", some failed" : "");
        }
        net_sleep_ms(50);
    }
    for (int i = 0; i < started; i++) net_thread_join(threads[i]);
    if (cancelled()) { flog(1, "fetch: %s: cancelled", what); return -1; }
    int failed = g_run->st.files_failed;
    flog(failed ? 1 : 0, "fetch: %s: %d downloaded (%s), %d already there and valid, %d failed", what, p.got,
         size_text(g_run->st.bytes_downloaded - before).s, p.skipped, failed);
    if (failed) {
        net_mutex_lock(g_run->lock);
        char first[sizeof g_run->st.error];
        snprintf(first, sizeof first, "%s", g_run->st.error);
        snprintf(g_run->st.error, sizeof g_run->st.error, "%d of %d of %s failed. The first: %.560s", failed, count,
                 what, first);
        notify_locked();
        net_mutex_unlock(g_run->lock);
    }
    return failed == 0;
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

/* the steps; FETCH_OK, FETCH_ERROR or FETCH_CANCELLED */
static int run_steps(const char *root, const FetchOptions *opt) {
    const char *manifest_url = getenv("SC_FETCH_MANIFEST");
    const char *objects_url = getenv("SC_FETCH_OBJECTS");
    if (manifest_url && *manifest_url) flog(1, "fetch: SC_FETCH_MANIFEST: the manifest comes from %s", manifest_url);
    else manifest_url = FETCH_MANIFEST_URL;
    if (objects_url && *objects_url) flog(1, "fetch: SC_FETCH_OBJECTS: the objects come from %s", objects_url);
    else objects_url = FETCH_OBJECTS_URL;
    char base[1024];
    snprintf(base, sizeof base, "%s", objects_url);
    for (size_t l = strlen(base); l > 0 && base[l - 1] == '/'; l--) base[l - 1] = 0;
    flog(0, "fetch: Minecraft %s's game files from Mojang's servers into %s", FETCH_VERSION, root);
    int result = FETCH_ERROR, r;
    JVal *manifest = NULL, *version = NULL, *index = NULL;
    FetchFile *objects = NULL, *libs = NULL;
    FetchFile f;
    char manifest_path[1100], version_path[1100];
    snprintf(manifest_path, sizeof manifest_path, "%s/assets/version_manifest_v2.json", root);
    snprintf(version_path, sizeof version_path, "%s/assets/%s.json", root, FETCH_VERSION);
#define STEP(call) do { r = (call); if (r < 0) { result = FETCH_CANCELLED; goto out; } if (!r) goto out; } while (0)

    /* 1. the version manifest, which has no hash of its own: https is what vouches for it */
    memset(&f, 0, sizeof f);
    snprintf(f.url, sizeof f.url, "%s", manifest_url);
    snprintf(f.path, sizeof f.path, "%s", manifest_path);
    f.size = -1;
    STEP(fetch_required(&f, "the version manifest", FETCH_STAGE_MANIFEST, 1, NULL));
    manifest = read_json(manifest_path);
    remove(manifest_path);
    const JVal *versions = json_get(manifest, "versions");
    const JVal *entry = NULL;
    for (int i = 0; versions && versions->type == J_ARR && i < versions->count && !entry; i++)
        if (!strcmp(json_str(versions->items[i], "id", ""), FETCH_VERSION)) entry = versions->items[i];
    if (!entry || !json_str(entry, "url", NULL)) {
        set_error("the version manifest from %s does not list %s", manifest_url, FETCH_VERSION);
        goto out;
    }

    /* 2. the version JSON, checked against the manifest's SHA-1 when it gives one (v2 does) */
    memset(&f, 0, sizeof f);
    snprintf(f.url, sizeof f.url, "%s", json_str(entry, "url", ""));
    snprintf(f.path, sizeof f.path, "%s", version_path);
    f.size = -1;
    if (json_str(entry, "sha1", NULL) && !take_sha1(json_str(entry, "sha1", NULL), f.sha1)) {
        set_error("the manifest's SHA-1 for %s is not one", FETCH_VERSION);
        goto out;
    }
    remove(version_path);   /* not kept between runs: always the manifest's current one */
    STEP(fetch_required(&f, "the " FETCH_VERSION " version JSON", FETCH_STAGE_VERSION, 1, NULL));
    version = read_json(version_path);
    remove(version_path);
    if (!version) { set_error("the %s version JSON does not parse", FETCH_VERSION); goto out; }

    /* 3. the client jar. Its default resources go into resources/ in step 6, when the jar is new or they were
     *    never imported; resources/index.txt is removed as soon as the jar is new and the import writes it last, so
     *    whatever cuts this run short leaves none, and the import is done on the next run. */
    memset(&f, 0, sizeof f);
    if (!take_download(json_get(json_get(version, "downloads"), "client"), &f, root, FETCH_CLIENT_JAR)) {
        set_error("the version JSON has no client download");
        goto out;
    }
    /* the realms library, whose assets are the rest of vanilla's default resources (the "realms" domain: its
     * en_us.lang and the Realms screens' textures; assets.c REALMS_JAR). Only the jar: no Realms service is asked. */
    FetchFile rf;
    int have_realms = 0;
    memset(&rf, 0, sizeof rf);
    {
        const JVal *vl = json_get(version, "libraries");
        for (int i = 0; vl && vl->type == J_ARR && i < vl->count; i++) {
            const JVal *art = json_get(json_get(vl->items[i], "downloads"), "artifact");
            const char *path = art ? json_str(art, "path", NULL) : NULL;
            if (!path || strcmp(path, "com/mojang/realms/1.10.22/realms-1.10.22.jar")) continue;
            have_realms = take_download(art, &rf, root, "libraries/com/mojang/realms/1.10.22/realms-1.10.22.jar");
            break;
        }
    }
    set_stage(FETCH_STAGE_CLIENT, 1 + have_realms,
              (f.size > 0 ? f.size : 0) + (have_realms && rf.size > 0 ? rf.size : 0));
    char jar_path[1200], probe[1200];
    snprintf(jar_path, sizeof jar_path, "%s", f.path);
    snprintf(probe, sizeof probe, "%s/resources/index.txt", root);
    int jar_new = 0;
    STEP(fetch_required(&f, "the client jar", -1, 0, &jar_new));
    if (jar_new) remove(probe);
    int realms_new = 0;
    if (have_realms) {
        r = fetch_required(&rf, "the realms library", -1, 0, &realms_new);   /* not fatal: only its screens' text */
        if (r < 0) { result = FETCH_CANCELLED; goto out; }
        if (!r) {
            net_mutex_lock(g_run->lock);
            g_run->st.error[0] = 0;        /* not the run's reason: it goes on */
            net_mutex_unlock(g_run->lock);
        }
    }
    /* resources that are there already (an earlier run's import) and a realms library that is new: its assets now */
    if (realms_new && file_exists(probe)) assets_import_realms_jar(root);
    if (cancelled()) { result = FETCH_CANCELLED; goto out; }

    /* 4. the asset index */
    const JVal *ai = json_get(version, "assetIndex");
    const char *index_id = json_str(ai, "id", "");
    if (strcmp(index_id, FETCH_INDEX_ID)) {
        set_error("the version JSON names asset index \"%s\", but the client reads %s", index_id, FETCH_INDEX_ID);
        goto out;
    }
    memset(&f, 0, sizeof f);
    if (!take_download(ai, &f, root, "assets/indexes/" FETCH_INDEX_ID ".json")) {
        set_error("the version JSON's asset index has no download");
        goto out;
    }
    STEP(fetch_required(&f, "the asset index", FETCH_STAGE_INDEX, 0, NULL));
    index = read_json(f.path);
    if (!index) { set_error("%s does not parse", f.path); goto out; }

    /* 5. the objects */
    int nobj = 0, nlib = 0;
    objects = index_objects(index, root, base, &nobj);
    if (!nobj) { set_error("the asset index lists no objects"); goto out; }
    int ok = 1;
    r = fetch_all(objects, nobj, FETCH_STAGE_OBJECTS, "the asset objects");
    if (r < 0) { result = FETCH_CANCELLED; goto out; }
    if (!r) ok = 0;

    /* 6. the import, which is what makes the root one a client starts from: only when everything it reads is
     *    there (a run with failed objects is run again, and imports then) */
    if (!ok) {
        flog(1, "fetch: the default resources are not imported until every object is there");
    } else if (!file_exists(probe)) {
        set_stage(FETCH_STAGE_IMPORT, 1, 0);
        flog(0, "fetch: importing the default resources from %s", jar_path);
        if (!assets_import_jar(jar_path, root)) {
            remove(probe);
            set_error("the import of the default resources from %s failed", jar_path);
            goto out;
        }
        net_mutex_lock(g_run->lock);
        g_run->st.files_done = 1;
        notify_locked();
        net_mutex_unlock(g_run->lock);
    } else {
        flog(0, "fetch: the default resources are already imported (%s)", probe);
    }
    if (cancelled()) { result = FETCH_CANCELLED; goto out; }

    /* 7. the libraries when asked for, whatever became of the objects: what the Forge layer's build reads */
    if (opt->libraries) {
        char first[sizeof g_run->st.error];
        snprintf(first, sizeof first, "%s", g_run->st.error);   /* the objects' failure stays the run's reason */
        libs = version_libraries(version, root, &nlib);
        r = fetch_all(libs, nlib, FETCH_STAGE_LIBRARIES, "the libraries");
        if (r < 0) { result = FETCH_CANCELLED; goto out; }
        if (!r) ok = 0;
        if (first[0]) {
            net_mutex_lock(g_run->lock);
            snprintf(g_run->st.error, sizeof g_run->st.error, "%s", first);
            net_mutex_unlock(g_run->lock);
        }
    }
    result = ok ? FETCH_OK : FETCH_ERROR;
#undef STEP
out:
    free(objects);
    free(libs);
    json_free(index);
    json_free(version);
    json_free(manifest);
    return result;
}

int fetch_run(const char *root, const FetchOptions *opt, FetchStatus *last) {
    static const FetchOptions none;
    FetchRun run;
    memset(&run, 0, sizeof run);
    run.opt = opt ? opt : &none;
    run.lock = net_mutex_new();
    g_run = &run;
    int saved_timeout = g_http_read_timeout_ms;
    g_http_read_timeout_ms = FETCH_STALL_MS;
    int result = run_steps(root, run.opt);
    g_http_read_timeout_ms = saved_timeout;   /* the game's own downloads wait for ever again */
    net_mutex_lock(run.lock);
    if (result == FETCH_OK) {
        run.st.stage = FETCH_STAGE_DONE;
        run.st.error[0] = 0;
    } else if (result == FETCH_CANCELLED) {
        snprintf(run.st.error, sizeof run.st.error, "cancelled");
    } else if (!run.st.error[0]) {
        snprintf(run.st.error, sizeof run.st.error, "the download failed (see the log)");
    }
    notify_locked();
    if (last) *last = run.st;
    net_mutex_unlock(run.lock);
    if (result == FETCH_OK) log_info("fetch: done; the game files are complete under %s", root);
    else if (result == FETCH_CANCELLED)
        log_warn("fetch: cancelled; what was downloaded is kept, and the next run resumes from there");
    else
        log_warn("fetch: not every file could be downloaded (%s); run it again to retry the missing ones",
                 run.st.error);
    g_run = NULL;
    net_mutex_free(run.lock);
    return result;
}

int fetch_game_files(const char *root, int libraries) {
    FetchOptions o;
    memset(&o, 0, sizeof o);
    o.libraries = libraries;
    return fetch_run(root, &o, NULL) == FETCH_OK;
}

/* a line of stdin answered "y" or "yes" (any case); no line - the end of the input - is "no" */
static int answered_yes(void) {
    char line[64];
    if (!fgets(line, sizeof line, stdin)) return 0;
    char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    size_t n = strcspn(p, " \t\r\n");
    char word[8] = "";
    for (size_t i = 0; i < n && i < sizeof word - 1; i++) word[i] = (char)tolower((unsigned char)p[i]);
    return n <= 3 && (!strcmp(word, "y") || !strcmp(word, "yes"));
}

int fetch_offer_text(const char *root) {
    const char *force = getenv("SC_FETCH_ASK");
    if (!(force && force[0] && strcmp(force, "0")) && !(SC_ISATTY(0) && SC_ISATTY(2))) return 0;
    char src[1100];
    fetch_manifest_source(src, sizeof src);
    fprintf(stderr, "The game files are missing: there are no default resources under %s/resources.\n", root);
    fprintf(stderr, "SlopCraft can download them now: Minecraft %s's client jar and its assets, about %d MB,\n",
            FETCH_VERSION, FETCH_APPROX_MB);
    fprintf(stderr, "from Mojang's public servers (%s) into %s.\n", src, root);
    fprintf(stderr, "Every file is checked against the SHA-1 Mojang's manifests name. Nothing is downloaded unless\n");
    fprintf(stderr, "you answer y; --fetch-assets does the same without asking.\n");
    fprintf(stderr, "Download them now? [y/N] ");
    fflush(stderr);
    for (;;) {
        if (!answered_yes()) return 0;
        FetchOptions o;
        FetchStatus st;
        memset(&o, 0, sizeof o);
        if (fetch_run(root, &o, &st) == FETCH_OK) return 1;
        fprintf(stderr, "The download failed: %s\n", st.error);
        fprintf(stderr, "What was downloaded is kept. Try again? [y/N] ");
        fflush(stderr);
    }
}
