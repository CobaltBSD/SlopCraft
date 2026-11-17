/* util.c - logging, allocation, file IO, buffers, string map. */
#include "util.h"
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#ifdef _WIN32
#include <direct.h>
#include <sys/timeb.h>
#include <windows.h>
#else
#include <dirent.h>
#include <unistd.h>
#endif

/* System.currentTimeMillis */
struct tm *util_localtime(const time_t *t, struct tm *out) {
#ifdef _WIN32
    return localtime_s(out, t) == 0 ? out : NULL;
#else
    return localtime_r(t, out);
#endif
}

struct tm *util_gmtime(const time_t *t, struct tm *out) {
#ifdef _WIN32
    return gmtime_s(out, t) == 0 ? out : NULL;
#else
    return gmtime_r(t, out);
#endif
}

int64_t util_wall_millis(void) {
#ifdef _WIN32
    struct __timeb64 tb;
    _ftime64(&tb);
    return (int64_t)tb.time * 1000 + tb.millitm;
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) return (int64_t)time(NULL) * 1000;
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
#endif
}

#ifdef _WIN32
/* psapi's PROCESS_MEMORY_COUNTERS_EX, through kernel32's K32GetProcessMemoryInfo (Windows 7 on), so that nothing
 * new is linked */
typedef struct {
    DWORD cb, PageFaultCount;
    SIZE_T PeakWorkingSetSize, WorkingSetSize, QuotaPeakPagedPoolUsage, QuotaPagedPoolUsage, QuotaPeakNonPagedPoolUsage,
           QuotaNonPagedPoolUsage, PagefileUsage, PeakPagefileUsage, PrivateUsage;
} SCProcessMemory;
#else
#include <sys/resource.h>
#endif

void util_process_memory(int64_t *resident, int64_t *peak_resident, int64_t *committed) {
    *resident = *peak_resident = *committed = 0;
#ifdef _WIN32
    typedef BOOL (WINAPI *Info)(HANDLE, SCProcessMemory *, DWORD);
    static Info info;
    static int looked;
    if (!looked) {
        looked = 1;
        HMODULE k = GetModuleHandleA("kernel32.dll");
        if (k) info = (Info)(void (*)(void))GetProcAddress(k, "K32GetProcessMemoryInfo");
    }
    SCProcessMemory m;
    memset(&m, 0, sizeof m);
    m.cb = sizeof m;
    if (info && info(GetCurrentProcess(), &m, sizeof m)) {
        *resident = (int64_t)m.WorkingSetSize;
        *peak_resident = (int64_t)m.PeakWorkingSetSize;
        *committed = (int64_t)m.PrivateUsage;
    }
#else
    struct rusage ru;
    if (getrusage(RUSAGE_SELF, &ru) == 0) *peak_resident = (int64_t)ru.ru_maxrss * 1024;   /* kilobytes (Linux, BSDs) */
#endif
}

static void vlog(const char *prefix, const char *fmt, va_list ap) {
    fputs(prefix, stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    fflush(stderr);
}

void log_info(const char *fmt, ...) { va_list ap; va_start(ap, fmt); vlog("[INFO] ", fmt, ap); va_end(ap); }
void log_warn(const char *fmt, ...) { va_list ap; va_start(ap, fmt); vlog("[WARN] ", fmt, ap); va_end(ap); }
void fatal(const char *fmt, ...) { va_list ap; va_start(ap, fmt); vlog("[FATAL] ", fmt, ap); va_end(ap); exit(1); }

/* [gui] Minecraft.run's OutOfMemoryError catch: a failed allocation first asks the game whether it can give memory
 * back (game.c: the client thread's 10 MB memoryReserve, then GuiMemoryErrorScreen), and is retried once if so */
int (*g_util_oom_hook)(void);
static int oom_retry(void) { return g_util_oom_hook && g_util_oom_hook(); }

void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p && oom_retry()) p = malloc(n ? n : 1);
    if (!p) fatal("out of memory (%zu)", n);
    return p;
}
void *xcalloc(size_t n, size_t sz) {
    void *p = calloc(n ? n : 1, sz ? sz : 1);
    if (!p && oom_retry()) p = calloc(n ? n : 1, sz ? sz : 1);
    if (!p) fatal("out of memory");
    return p;
}
void *xrealloc(void *p, size_t n) {
    void *q = realloc(p, n ? n : 1);
    if (!q && oom_retry()) q = realloc(p, n ? n : 1);
    if (!q) fatal("out of memory (%zu)", n);
    return q;
}
char *xstrdup(const char *s) { size_t n = strlen(s) + 1; char *d = xmalloc(n); memcpy(d, s, n); return d; }

uint8_t *file_read(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0) { fclose(f); return NULL; }
    uint8_t *d = xmalloc((size_t)n + 1);
    size_t got = fread(d, 1, (size_t)n, f);
    fclose(f);
    d[got] = 0;
    if (len) *len = got;
    return d;
}

int file_write(const char *path, const uint8_t *data, size_t len) {
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    size_t w = fwrite(data, 1, len, f);
    fclose(f);
    return w == len;
}

int file_exists(const char *path) { struct stat st; return stat(path, &st) == 0; }

int dir_create(const char *path) {
#ifdef _WIN32
    return _mkdir(path) == 0;
#else
    return mkdir(path, 0755) == 0;
#endif
}

/* File.mkdirs: creates every missing component, not just the last one, and succeeds if the directory is already
 * there. dir_create alone cannot make <world>/DIM-1/region, whose parent does not exist either.
 *
 * Like File.mkdirs it starts at the far end - the directory itself, then its parent only if that could not be made,
 * and so on up - and creates downwards from the first one that exists. It never looks at the components above
 * that, and must not: on OpenBSD, once unveil(2) is in force (sandbox.c), every directory above the unveiled game
 * directory (/home, /home/<user>, ...) is outside the view, so stat says ENOENT and mkdir fails. Walking down from
 * the root, as this did, stopped at /home and created nothing, so after the sandbox was up no new world ever got
 * its region/, DIM-1/region or DIM1/region and every chunk save failed. On Windows a missing component's errno is
 * ENOENT too, and "C:" or "/" at the top is never created. errno is mkdir's when this returns 0. */
int dir_create_all(const char *path) {
    char buf[1900];
    snprintf(buf, sizeof buf, "%s", path);
    size_t len = strlen(buf);
    while (len > 1 && (buf[len - 1] == '/' || buf[len - 1] == '\\')) buf[--len] = 0;   /* "a/b/" is "a/b" */
    if (!len) return 0;
    /* upwards: cut the last component off until what is left exists or can be made */
    int cut = 0;
    while (!file_exists(buf) && !dir_create(buf)) {
        char *s = NULL;
        for (char *p = buf; *p; p++) if (*p == '/' || *p == '\\') s = p;
        /* nothing left above it but a root ("/x", "C:/x") or the current directory ("x"): it cannot be made */
        if (!s || s == buf || (s == buf + 2 && buf[1] == ':')) return 0;
        *s = 0;
        cut++;
    }
    /* downwards: put each cut separator back (buf is still path's characters, so path has it) and make that one */
    while (cut-- > 0) {
        size_t n = strlen(buf);
        buf[n] = path[n];
        if (dir_create(buf)) continue;
        int err = errno;
        if (!file_exists(buf)) { errno = err; return 0; }
    }
    return 1;
}

/* SaveFormatOld.deleteWorldDirectory: recursive delete of a folder (a world's; the tests' scratch worlds) */
int dir_list(const char *path, void (*cb)(void *ctx, const char *name, int is_dir), void *ctx) {
#ifdef _WIN32
    char pattern[1400];
    snprintf(pattern, sizeof pattern, "%s\\*", path);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        cb(ctx, fd.cFileName, (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return 1;
#else
    DIR *d = opendir(path);
    if (!d) return 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char full[1400];
        struct stat st;
        snprintf(full, sizeof full, "%s/%s", path, e->d_name);
        cb(ctx, e->d_name, stat(full, &st) == 0 && S_ISDIR(st.st_mode));
    }
    closedir(d);
    return 1;
#endif
}

double file_mtime(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return 0.0;
    return (double)st.st_mtime;
}

int dir_delete_tree(const char *path) {
#ifdef _WIN32
    char pattern[1400];
    snprintf(pattern, sizeof pattern, "%s\\*", path);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    int ok = 1;
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
            char full[1400];
            snprintf(full, sizeof full, "%s\\%s", path, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ok &= dir_delete_tree(full);
            else ok &= DeleteFileA(full) != 0;
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    return ok & (RemoveDirectoryA(path) != 0);
#else
    DIR *d = opendir(path);
    int ok = 1;
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            char full[1400];
            struct stat st;
            snprintf(full, sizeof full, "%s/%s", path, e->d_name);
            if (lstat(full, &st) == 0 && S_ISDIR(st.st_mode)) ok &= dir_delete_tree(full);
            else ok &= unlink(full) == 0;
        }
        closedir(d);
    }
    return ok & (rmdir(path) == 0);
#endif
}

void buf_reserve(Buf *b, size_t extra) {
    if (b->len + extra <= b->cap) return;
    size_t nc = b->cap ? b->cap : 256;
    while (nc < b->len + extra) nc *= 2;
    b->data = xrealloc(b->data, nc);
    b->cap = nc;
}

void buf_push(Buf *b, const void *src, size_t n) {
    buf_reserve(b, n);
    memcpy(b->data + b->len, src, n);
    b->len += n;
}

void buf_free(Buf *b) { free(b->data); b->data = NULL; b->len = b->cap = 0; }

uint32_t hash_str(const char *s) {
    uint32_t h = 2166136261u;
    while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; }
    return h;
}

static void strmap_grow(StrMap *m) {
    uint32_t oc = m->cap;
    char **ok = m->keys; void **ov = m->vals;
    m->cap = oc ? oc * 2 : 64;
    m->keys = xcalloc(m->cap, sizeof(char *));
    m->vals = xcalloc(m->cap, sizeof(void *));
    m->count = 0;
    for (uint32_t i = 0; i < oc; i++) if (ok[i]) {
        uint32_t j = hash_str(ok[i]) & (m->cap - 1);
        while (m->keys[j]) j = (j + 1) & (m->cap - 1);
        m->keys[j] = ok[i]; m->vals[j] = ov[i]; m->count++;
    }
    free(ok); free(ov);
}

void strmap_put(StrMap *m, const char *key, void *val) {
    if ((m->count + 1) * 2 >= m->cap) strmap_grow(m);
    uint32_t j = hash_str(key) & (m->cap - 1);
    while (m->keys[j]) {
        if (!strcmp(m->keys[j], key)) { m->vals[j] = val; return; }
        j = (j + 1) & (m->cap - 1);
    }
    m->keys[j] = xstrdup(key); m->vals[j] = val; m->count++;
}

void *strmap_get(const StrMap *m, const char *key) {
    if (!m->cap) return NULL;
    uint32_t j = hash_str(key) & (m->cap - 1);
    while (m->keys[j]) {
        if (!strcmp(m->keys[j], key)) return m->vals[j];
        j = (j + 1) & (m->cap - 1);
    }
    return NULL;
}

void strmap_free(StrMap *m) {
    for (uint32_t i = 0; i < m->cap; i++) free(m->keys[i]);
    free(m->keys); free(m->vals);
    memset(m, 0, sizeof *m);
}

/* ------------------------------------------------------------------ the client-thread guard (util.h) */
static int g_tg_enabled = -1;
static __thread int g_tg_is_client;

void thread_guard_set_client(void) { g_tg_is_client = 1; }
int thread_is_client(void) { return g_tg_is_client; }

void thread_guard_client_only(const char *what) {
    if (g_tg_enabled < 0) g_tg_enabled = getenv("SC_THREADGUARD") != NULL;
    if (!g_tg_enabled || g_tg_is_client) return;
    static int reported[64];
    static int nreported;
    for (int i = 0; i < nreported; i++) if (reported[i] == (int)(intptr_t)what) return;   /* one per call site */
    if (nreported < 64) reported[nreported++] = (int)(intptr_t)what;
    log_warn("thread guard: %s was called off the client thread", what);
}
