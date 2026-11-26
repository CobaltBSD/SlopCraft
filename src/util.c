/* util.c - logging, allocation, file IO, buffers, string map. */
#ifdef SC_MEMTRACK
/* The -DSC_MEMTRACK counting allocator (util.h). It comes before util.h, whose macros would otherwise turn its own
 * malloc and free into itself. Each live block is in a pointer hash with its size and the stack that allocated it;
 * each distinct stack (MT_DEPTH frames, Windows only - elsewhere the one return address) counts its live blocks and
 * bytes. memtrack_report appends every stack with live blocks, with its change since the previous report, to
 * memtrack.txt as offsets into the executable, for tools/memtrack.py to symbolize. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
static SRWLOCK mt_lock = SRWLOCK_INIT;
#define MT_LOCK() AcquireSRWLockExclusive(&mt_lock)
#define MT_UNLOCK() ReleaseSRWLockExclusive(&mt_lock)
#else
#include <pthread.h>
static pthread_mutex_t mt_lock = PTHREAD_MUTEX_INITIALIZER;
#define MT_LOCK() pthread_mutex_lock(&mt_lock)
#define MT_UNLOCK() pthread_mutex_unlock(&mt_lock)
#endif

void *memtrack_malloc(size_t n);   /* util.h's, which this part cannot include */
void *memtrack_calloc(size_t n, size_t sz);
void *memtrack_realloc(void *p, size_t n);
char *memtrack_strdup(const char *s);
void memtrack_free(void *p);
void memtrack_report(const char *label);

#define MT_DEPTH 10
#define MT_BUCKETS (1u << 21)
#define MT_SITES (1u << 18)
typedef struct MtNode { void *p; size_t n; uint32_t site; struct MtNode *next; } MtNode;
typedef struct { void *f[MT_DEPTH]; int used; long long live, bytes, allocs, last_live, last_bytes; } MtSite;
static MtNode **mt_buckets, *mt_spare;
static MtSite *mt_sites;
static long long mt_live, mt_bytes;

static uint32_t mt_ptr_hash(void *p) { return (uint32_t)(((uintptr_t)p >> 4) * 2654435761u) & (MT_BUCKETS - 1); }

static uint32_t mt_site_of(void **f) {
    uint64_t h = 1469598103934665603ull;
    for (int i = 0; i < MT_DEPTH; i++) h = (h ^ (uint64_t)(uintptr_t)f[i]) * 1099511628211ull;
    uint32_t s = (uint32_t)(h ^ (h >> 32)) & (MT_SITES - 1);
    for (uint32_t k = 0; k < MT_SITES; k++, s = (s + 1) & (MT_SITES - 1)) {
        MtSite *e = &mt_sites[s];
        if (!e->used) { e->used = 1; memcpy(e->f, f, sizeof e->f); return s; }
        if (!memcmp(e->f, f, sizeof e->f)) return s;
    }
    return 0;   /* full: everything else lands on one stack */
}

static void mt_add(void *p, size_t n) {
    if (!p) return;
    void *f[MT_DEPTH] = {0};
#ifdef _WIN32
    RtlCaptureStackBackTrace(2, MT_DEPTH, f, NULL);
#else
    f[0] = sc_return_address(1);
#endif
    MT_LOCK();
    if (!mt_buckets) {
        mt_buckets = calloc(MT_BUCKETS, sizeof *mt_buckets);
        mt_sites = calloc(MT_SITES, sizeof *mt_sites);
    }
    MtNode *e = mt_spare;
    if (e) mt_spare = e->next;
    else e = malloc(sizeof *e);
    e->p = p;
    e->n = n;
    e->site = mt_site_of(f);
    uint32_t h = mt_ptr_hash(p);
    e->next = mt_buckets[h];
    mt_buckets[h] = e;
    mt_sites[e->site].live++;
    mt_sites[e->site].bytes += (long long)n;
    mt_sites[e->site].allocs++;
    mt_live++;
    mt_bytes += (long long)n;
    MT_UNLOCK();
}

static void mt_remove(void *p) {
    if (!p) return;
    MT_LOCK();
    if (mt_buckets) {
        for (MtNode **pp = &mt_buckets[mt_ptr_hash(p)]; *pp; pp = &(*pp)->next) {
            MtNode *e = *pp;
            if (e->p != p) continue;
            *pp = e->next;
            mt_sites[e->site].live--;
            mt_sites[e->site].bytes -= (long long)e->n;
            mt_live--;
            mt_bytes -= (long long)e->n;
            e->next = mt_spare;
            mt_spare = e;
            break;
        }
    }
    MT_UNLOCK();
}

void *memtrack_malloc(size_t n) { void *p = malloc(n); mt_add(p, n); return p; }
void *memtrack_calloc(size_t n, size_t sz) { void *p = calloc(n, sz); mt_add(p, n * sz); return p; }
void *memtrack_realloc(void *p, size_t n) {
    void *q = realloc(p, n);
    if (q || !n) { mt_remove(p); mt_add(q, n); }
    return q;
}
char *memtrack_strdup(const char *s) {
    size_t n = strlen(s) + 1;
    char *d = malloc(n);
    if (d) memcpy(d, s, n);
    mt_add(d, n);
    return d;
}
void memtrack_free(void *p) { mt_remove(p); free(p); }

void memtrack_report(const char *label) {
    FILE *f = fopen("memtrack.txt", "a");
    if (!f) return;
    uintptr_t base = 0;
#ifdef _WIN32
    base = (uintptr_t)GetModuleHandleA(NULL);
#endif
    MT_LOCK();
    fprintf(f, "report %s %lld %lld\n", label, mt_live, mt_bytes);
    for (uint32_t s = 0; mt_sites && s < MT_SITES; s++) {
        MtSite *e = &mt_sites[s];
        if (!e->used || (!e->live && !e->last_live)) continue;
        fprintf(f, "%lld %lld %lld %lld %lld", e->live, e->bytes, e->live - e->last_live, e->bytes - e->last_bytes,
                e->allocs);
        for (int i = 0; i < MT_DEPTH && e->f[i]; i++) fprintf(f, " %llx", (unsigned long long)((uintptr_t)e->f[i] - base));
        fputc('\n', f);
        e->last_live = e->live;
        e->last_bytes = e->bytes;
    }
    MT_UNLOCK();
#ifdef _WIN32
    /* where the rest of the committed memory is: by kind, and the private regions over 4 MB with their size */
    unsigned long long kind[3] = {0, 0, 0};
    MEMORY_BASIC_INFORMATION mbi;
    for (uint8_t *a = NULL; VirtualQuery(a, &mbi, sizeof mbi) == sizeof mbi; a = (uint8_t *)mbi.BaseAddress + mbi.RegionSize) {
        if (mbi.State != MEM_COMMIT) continue;
        int k = mbi.Type == MEM_IMAGE ? 0 : mbi.Type == MEM_MAPPED ? 1 : 2;
        kind[k] += mbi.RegionSize;
        if (k == 2 && mbi.RegionSize >= (4u << 20))
            fprintf(f, "# private region %p %.1f MB (allocation %p)\n", mbi.BaseAddress, mbi.RegionSize / 1048576.0,
                    mbi.AllocationBase);
    }
    fprintf(f, "# committed: image %.1f MB, mapped %.1f MB, private %.1f MB\n", kind[0] / 1048576.0,
            kind[1] / 1048576.0, kind[2] / 1048576.0);
    HANDLE heaps[64];
    DWORD nh = GetProcessHeaps(64, heaps);
    for (DWORD i = 0; i < nh && i < 64; i++) {
        unsigned long long busy = 0, committed = 0;
        PROCESS_HEAP_ENTRY he;
        he.lpData = NULL;
        if (!HeapLock(heaps[i])) continue;
        while (HeapWalk(heaps[i], &he)) {
            if (he.wFlags & PROCESS_HEAP_ENTRY_BUSY) busy += he.cbData;
            else if (he.wFlags & PROCESS_HEAP_REGION) committed += he.Region.dwCommittedSize;
        }
        HeapUnlock(heaps[i]);
        fprintf(f, "# heap %lu%s: %.1f MB in use, %.1f MB committed\n", (unsigned long)i,
                heaps[i] == GetProcessHeap() ? " (process)" : "", busy / 1048576.0, committed / 1048576.0);
    }
#endif
    fprintf(f, "end\n");
    fclose(f);
}
#endif

#include "util.h"
#include <errno.h>
#include <limits.h>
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
#include <stdio.h>
#include <sys/resource.h>
#ifdef __OpenBSD__
#include <sys/types.h>
#include <sys/sysctl.h>
#endif
#endif

#ifdef __OpenBSD__
/* OpenBSD has no /proc at all; what it offers instead is the process's own kinfo_proc through sysctl
 * kern.proc.pid.<pid>. Under pledge(2) that sysctl needs the "ps" promise, and asking without it is not an error
 * return but a SIGABRT, so sandbox.c says whether the list it pledges has the promise
 * (util_process_memory_allow_sysctl) before it pledges. (FreeBSD and NetBSD have the same sysctl, but they are
 * built with _POSIX_C_SOURCE, which hides their kinfo_proc, so they get the peak below.) */
static volatile int g_kern_proc_ok = 1;

void util_process_memory_allow_sysctl(int allowed) { g_kern_proc_ok = allowed; }

/* resident and private (data + stack) bytes; left alone when the call fails */
static void kern_proc_memory(int64_t *resident, int64_t *committed) {
    long page = sysconf(_SC_PAGESIZE);
    struct kinfo_proc kp;
    int mib[6] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, (int)getpid(), (int)sizeof kp, 1 };
    size_t len = sizeof kp;
    if (page <= 0 || sysctl(mib, 6, &kp, &len, NULL, 0) != 0 || len < sizeof kp) return;
    *resident = (int64_t)kp.p_vm_rssize * page;
    *committed = ((int64_t)kp.p_vm_dsize + (int64_t)kp.p_vm_ssize) * page;
}
#else
void util_process_memory_allow_sysctl(int allowed) { (void)allowed; }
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
#ifdef __OpenBSD__
    if (g_kern_proc_ok) kern_proc_memory(resident, committed);
#endif
    if (*resident == 0) {   /* Linux (and FreeBSD with linprocfs mounted): pages of the whole mapping and resident pages */
        FILE *f = fopen("/proc/self/statm", "r");
        if (f) {
            unsigned long size = 0, res = 0;
            long page = sysconf(_SC_PAGESIZE);
            if (fscanf(f, "%lu %lu", &size, &res) == 2 && page > 0) {
                *resident = (int64_t)res * page;
                *committed = (int64_t)size * page;
            }
            fclose(f);
        }
    }
    /* A pledged process without "ps" (the headless and server builds on OpenBSD) has no figure for now: the peak
     * is the nearest it can say, and it is never less than what is resident now. */
    if (*resident == 0) *resident = *peak_resident;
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

/* ------------------------------------------------------------------ Java number parsing (util.h) */
/* Long.parseLong over the n bytes at s, accepted within [lo, hi] */
static int parse_long_n(const char *s, size_t n, long long lo, long long hi, long long *out) {
    size_t i = 0;
    int neg = 0;
    if (n && (s[0] == '-' || s[0] == '+')) { neg = s[0] == '-'; i = 1; }
    if (i >= n) return 0;
    unsigned long long lim = neg ? (unsigned long long)LLONG_MAX + 1ULL : (unsigned long long)LLONG_MAX, v = 0;
    for (; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') return 0;
        unsigned d = (unsigned)(s[i] - '0');
        if (v > (lim - d) / 10) return 0;   /* outside the long range */
        v = v * 10 + d;
    }
    long long r = !neg ? (long long)v : v == (unsigned long long)LLONG_MAX + 1ULL ? LLONG_MIN : -(long long)v;
    if (r < lo || r > hi) return 0;
    *out = r;
    return 1;
}

int java_parse_long_range(const char *s, long long lo, long long hi, long long *out) {
    return parse_long_n(s, strlen(s), lo, hi, out);
}

int java_parse_int(const char *s, int *out) {
    long long v;
    if (!parse_long_n(s, strlen(s), INT_MIN, INT_MAX, &v)) return 0;
    *out = (int)v;
    return 1;
}

int java_parse_int_trim(const char *s, size_t len, int def) {
    while (len && (unsigned char)*s <= ' ') { s++; len--; }                 /* String.trim: everything <= U+0020 */
    while (len && (unsigned char)s[len - 1] <= ' ') len--;
    long long v;
    return parse_long_n(s, len, INT_MIN, INT_MAX, &v) ? (int)v : def;
}

int java_split_count(const char *s, char sep) {
    if (!*s) return 1;
    int n = 1;
    for (const char *p = s; *p; p++) if (*p == sep) n++;
    const char *p = s + strlen(s);        /* end of the last part */
    while (n > 0) {
        const char *q = p;
        while (q > s && q[-1] != sep) q--;
        if (q != p) break;                /* last part is not empty */
        n--;
        if (q == s) break;
        p = q - 1;
    }
    return n;
}

/* ------------------------------------------------------------------ java.util.UUID (util.h) */
static int hex_digit(int c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

void uuid_format(int64_t most, int64_t least, char out[37]) {
    uint64_t m = (uint64_t)most, l = (uint64_t)least;
    snprintf(out, 37, "%08x-%04x-%04x-%04x-%012llx", (unsigned)(m >> 32), (unsigned)(m >> 16 & 0xFFFF), (unsigned)(m & 0xFFFF),
             (unsigned)(l >> 48), (unsigned long long)(l & 0xFFFFFFFFFFFFULL));
}

void uuid_format_bytes(const uint8_t u[16], char out[37]) {
    int64_t most, least;
    uuid_from_bytes(u, &most, &least);
    uuid_format(most, least, out);
}

/* Java 8's: s.split("-") must give five components, each Long.decode("0x" + c) (hex digits, at least one, no sign,
 * at most Long.MAX_VALUE), combined unmasked: most = (c0 << 16 | c1) << 16 | c2, least = c3 << 48 | c4 */
int uuid_parse_java(const char *s, int64_t *most, int64_t *least) {
    uint64_t c[5];
    int n = 0;
    const char *p = s;
    if (!s) return 0;
    while (n < 5) {
        const char *q = strchr(p, '-');
        size_t len = q ? (size_t)(q - p) : strlen(p);
        if (len == 0) return 0;
        uint64_t v = 0;
        for (size_t i = 0; i < len; i++) {
            int d = hex_digit((unsigned char)p[i]);
            if (d < 0 || (v >> 59)) return 0;   /* not a digit, or past Long.MAX_VALUE */
            v = v << 4 | (uint64_t)d;
        }
        c[n++] = v;
        if (!q) break;
        p = q + 1;
    }
    if (n != 5 || java_split_count(s, '-') != 5) return 0;
    *most = (int64_t)(((c[0] << 16 | c[1]) << 16) | c[2]);
    *least = (int64_t)(c[3] << 48 | c[4]);
    return 1;
}

int uuid_parse_hex(const char *s, uint8_t out[16]) {
    int n = 0;
    memset(out, 0, 16);
    for (; s && *s; s++) {
        if (*s == '-') continue;
        int x = hex_digit((unsigned char)*s);
        if (x < 0 || n >= 32) return 0;
        out[n / 2] = (uint8_t)(out[n / 2] << 4 | x);
        n++;
    }
    return n == 32;
}

void uuid_format_hex32(int64_t most, int64_t least, char out[33]) {
    snprintf(out, 33, "%016llx%016llx", (unsigned long long)most, (unsigned long long)least);
}

int uuid_parse_hex32(const char *s, int64_t *most, int64_t *least) {
    unsigned long long a = 0, b = 0;
    if (!s || strlen(s) != 32) return 0;
    for (int i = 0; i < 32; i++) {
        int v = hex_digit((unsigned char)s[i]);
        if (v < 0) return 0;
        if (i < 16) a = a << 4 | (unsigned)v; else b = b << 4 | (unsigned)v;
    }
    *most = (int64_t)a;
    *least = (int64_t)b;
    return 1;
}

/* ------------------------------------------------------------------ the client-thread guard (util.h) */
static int g_tg_enabled = -1;
static SC_THREAD_LOCAL int g_tg_is_client;

void thread_guard_set_client(void) { g_tg_is_client = 1; }
int thread_is_client(void) { return g_tg_is_client; }

/* ------------------------------------------------------------------ thread priorities (util.h) */
int thread_priority_raised(void) {
    static int v = -1;   /* (two threads racing on the first call store the same value) */
    if (v < 0) {
        const char *e = getenv("SC_THREAD_PRIORITY");
        v = !(e && *e && atoi(e) == 0);
    }
    return v;
}

void thread_priority_main(void) {
#ifdef _WIN32
    if (thread_priority_raised()) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
#endif
}

void thread_guard_client_only(const char *what) {
    if (g_tg_enabled < 0) g_tg_enabled = getenv("SC_THREADGUARD") != NULL;
    if (!g_tg_enabled || g_tg_is_client) return;
    static int reported[64];
    static int nreported;
    for (int i = 0; i < nreported; i++) if (reported[i] == (int)(intptr_t)what) return;   /* one per call site */
    if (nreported < 64) reported[nreported++] = (int)(intptr_t)what;
    log_warn("thread guard: %s was called off the client thread", what);
}
