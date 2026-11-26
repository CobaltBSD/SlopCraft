/* memprofile.c - the memory profile (memprofile.h): the setting, its sources, and the numbers each part of the
 * engine reads from it. The caches and savings themselves live with what they cache (render_chunks.c, sound.c); this file only says how much of each the profile allows. */
#include "memprofile.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if defined(_WIN32) || defined(__GLIBC__)
#include <malloc.h>
#endif
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <stdio.h>
#include <unistd.h>
#ifdef __OpenBSD__
#include <sys/types.h>
#include <sys/sysctl.h>
#include <uvm/uvmexp.h>
#endif
#endif

static volatile int g_chosen = MEMP_BALANCED;   /* options.txt / the settings screen */
static volatile int g_override = -1;            /* --memory-profile */
static int g_env = -2;                          /* SC_MEMORY_PROFILE: -2 not read yet, -1 not set */

static const char *const NAMES[MEMP_COUNT] = {"low", "balanced", "high"};
static const char *const LABELS[MEMP_COUNT] = {"Low", "Balanced", "High"};

int memp_parse(const char *name) {
    if (!name) return -1;
    for (int i = 0; i < MEMP_COUNT; i++) if (!strcmp(name, NAMES[i])) return i;
    return -1;
}

const char *memp_name(int p) { return p >= 0 && p < MEMP_COUNT ? NAMES[p] : NAMES[MEMP_BALANCED]; }
const char *memp_label(int p) { return p >= 0 && p < MEMP_COUNT ? LABELS[p] : LABELS[MEMP_BALANCED]; }

int memp_get(void) {
    if (g_env == -2) g_env = memp_parse(getenv("SC_MEMORY_PROFILE"));   /* a benign race: both writers agree */
    if (g_env >= 0) return g_env;
    if (g_override >= 0) return g_override;
    return g_chosen;
}

int memp_set(int p) {
    if (p >= 0 && p < MEMP_COUNT) g_chosen = p;
    return memp_get();
}

void memp_set_override(int p) { g_override = p >= 0 && p < MEMP_COUNT ? p : -1; }

/* ------------------------------------------------------------------ the machine's memory */
static volatile int g_vmstat_ok = 1;   /* OpenBSD: pledged without "vminfo" turns this off (sandbox.c) */

void memp_allow_vmstat(int allowed) { g_vmstat_ok = allowed; }

long long memp_phys_bytes(void) {
    static volatile long long phys;
    if (phys > 0) return phys;
    long long n = 0;
#ifdef _WIN32
    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof ms;
    if (GlobalMemoryStatusEx(&ms)) n = (long long)ms.ullTotalPhys;
#elif defined(_SC_PHYS_PAGES) && defined(_SC_PAGESIZE)
    long pages = sysconf(_SC_PHYS_PAGES), size = sysconf(_SC_PAGESIZE);   /* OpenBSD: hw.physmem64, allowed by "stdio" */
    if (pages > 0 && size > 0) n = (long long)pages * size;
#endif
    phys = n > 0 ? n : 4LL << 30;
    return phys;
}

static double mono_seconds(void) {
#ifdef _WIN32
    return (double)GetTickCount64() / 1000.0;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec * 1e-9;
#endif
}

/* the system's own figure, uncached */
static long long avail_now(void) {
#ifdef _WIN32
    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof ms;
    if (GlobalMemoryStatusEx(&ms)) return (long long)ms.ullAvailPhys;   /* free, zeroed and standby (cache) pages */
    return -1;
#elif defined(__OpenBSD__)
    /* uvmexp's free and inactive pages, as top(1) counts what could be had; without "vminfo" there is no way to ask */
    if (!g_vmstat_ok) return -1;
    int mib[2] = { CTL_VM, VM_UVMEXP };
    struct uvmexp u;
    size_t len = sizeof u;
    if (sysctl(mib, 2, &u, &len, NULL, 0) != 0 || u.pagesize <= 0) return -1;
    return ((long long)u.free + u.inactive) * u.pagesize;
#else
    /* Linux: MemAvailable, the kernel's own estimate of what a new allocation could get without swapping (free
     * pages plus the page cache and slab that can be reclaimed) - MemFree alone counts the cache as used */
    FILE *f = fopen("/proc/meminfo", "r");
    if (f) {
        char line[128];
        long long kb = -1;
        while (fgets(line, sizeof line, f))
            if (!strncmp(line, "MemAvailable:", 13)) { kb = atoll(line + 13); break; }
        fclose(f);
        if (kb >= 0) return kb * 1024;
    }
#if defined(_SC_AVPHYS_PAGES) && defined(_SC_PAGESIZE)
    long pages = sysconf(_SC_AVPHYS_PAGES), size = sysconf(_SC_PAGESIZE);   /* the free pages alone: a low estimate */
    if (pages >= 0 && size > 0) return (long long)pages * size;
#endif
    return -1;
#endif
}

#define AVAIL_EVERY 0.2   /* seconds a reading of the system's figure stands for */

static volatile long long g_avail = -2;
static volatile double g_avail_at;

long long memp_avail_bytes(void) {
    double now = mono_seconds();
    if (g_avail == -2 || now - g_avail_at >= AVAIL_EVERY) {   /* a benign race: two readers both ask */
        g_avail = avail_now();
        g_avail_at = now;
    }
    return g_avail;
}

long long memp_margin_bytes(void) {
    static long long env = -2;   /* SC_MEMORY_MARGIN, megabytes: -2 not read yet, -1 not set */
    if (env == -2) {
        const char *e = getenv("SC_MEMORY_MARGIN");
        env = e && *e && atoll(e) >= 0 ? atoll(e) << 20 : -1;
    }
    if (env >= 0) return env;
    long long n = memp_phys_bytes() / 16;
    return n < 512LL << 20 ? 512LL << 20 : n > 2048LL << 20 ? 2048LL << 20 : n;
}

/* Each slot: the system's figure as it was last read for this cache, and what the cache held then. Between two
 * readings the cache's own growth is subtracted as it happens, so a cache filling fast does not overshoot by 200 ms of
 * growth; at the next reading the system's figure has it in already. */
static struct { double at; long long avail, own; } g_slot[MEMP_CACHE_COUNT];

long long memp_cache_room(int cache, long long own) {
    if (memp_get() != MEMP_HIGH || cache < 0 || cache >= MEMP_CACHE_COUNT) return 0;
    double now = mono_seconds();
    if (g_slot[cache].at == 0.0 || now - g_slot[cache].at >= AVAIL_EVERY) {
        g_slot[cache].avail = memp_avail_bytes();
        g_slot[cache].own = own;
        g_slot[cache].at = now;
    }
    long long room;
    if (g_slot[cache].avail >= 0) {
        /* Grow while the machine has the margin and a quarter as much again free (at most 512 MB more); give back
         * below the margin. The band between is where a full cache sits: without it a cache at the line would free
         * a column one frame and build a section the next. */
        long long margin = memp_margin_bytes(), spare = g_slot[cache].avail - (own - g_slot[cache].own) - margin;
        long long band = margin / 4 < 512LL << 20 ? margin / 4 : 512LL << 20;
        room = spare < 0 ? spare : spare > band ? spare - band : 0;
    } else {
        /* the system cannot say: an eighth of the machine, at most 4 GB, as the first version of HIGH had */
        long long cap = memp_phys_bytes() / 8;
        if (cap > 4096LL << 20) cap = 4096LL << 20;
        room = cap - own;
    }
    /* a 32-bit process runs out of address space long before the machine runs out of memory */
    if (sizeof(void *) < 8 && room > (1024LL << 20) - own) room = (1024LL << 20) - own;
    return room;
}

int memp_keep_mesh_copies(void) { return memp_get() != MEMP_LOW; }

int memp_mesh_prefetch(void) { return memp_get() == MEMP_HIGH; }

int memp_park_columns(void) { return memp_get() == MEMP_HIGH; }

int memp_sound_decode_ahead(void) { return memp_get() == MEMP_HIGH; }

/* LOW keeps a few seconds of the sounds a world plays most (footsteps, blocks, the ambient set); a long session
 * decodes some tens of megabytes otherwise, all of it kept */
long long memp_sound_cache_bytes(void) { return memp_get() == MEMP_LOW ? 8LL << 20 : 0; }

int memp_trim_heap(void) { return memp_get() == MEMP_LOW; }

void memp_heap_trim_now(void) {
#if defined(_WIN32)
    _heapmin();
#elif defined(__GLIBC__)
    malloc_trim(0);
#endif
}

void memp_heap_trim_soon(void) {
    static volatile time_t last;
    if (!memp_trim_heap()) return;
    time_t now = time(NULL);
    if (now - last < 3) return;
    last = now;
    memp_heap_trim_now();
}
