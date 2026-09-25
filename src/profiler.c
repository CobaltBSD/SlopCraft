/* profiler.c - net.minecraft.profiler.Profiler (see profiler.h) */
#include "profiler.h"
#include "platform.h"
#include "util.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

int prof_enabled;

#define PROF_MAX_DEPTH 32
#define PROF_MAX_ENTRIES 512
#define PROF_PATH 160

/* profilingSection / sectionList / timestampList: the current path and the stack of open sections */
static char g_section[PROF_PATH];
static char g_stack[PROF_MAX_DEPTH][PROF_PATH];
static int64_t g_stamp[PROF_MAX_DEPTH];
static int g_depth;          /* may exceed PROF_MAX_DEPTH; the sections past it are not recorded */

/* profilingMap: full path -> accumulated nanoseconds */
typedef struct { char path[PROF_PATH]; int64_t ns; } Entry;
static Entry g_map[PROF_MAX_ENTRIES];
static int g_map_count;

static int64_t nano_time(void) { return (int64_t)(plat_time() * 1e9); }   /* System.nanoTime */

static Entry *map_find(const char *path) {
    for (int i = 0; i < g_map_count; i++) if (!strcmp(g_map[i].path, path)) return &g_map[i];
    return NULL;
}

void prof_clear(void) {
    g_map_count = 0;
    g_section[0] = 0;
    g_depth = 0;
}

void prof_start_(const char *name) {
    if (g_depth >= PROF_MAX_DEPTH) { g_depth++; return; }
    size_t len = strlen(g_section);
    if (len) { if (len + 1 < PROF_PATH) g_section[len++] = '.'; g_section[len] = 0; }
    snprintf(g_section + len, PROF_PATH - len, "%s", name);
    memcpy(g_stack[g_depth], g_section, PROF_PATH);
    g_stamp[g_depth] = nano_time();
    g_depth++;
}

/* SC_PROFDUMP: the pie chart's own data, without the pie chart (profiler.h). The interval is the variable's
 * value in seconds, default 5. Everything below is inert unless it is set. */
static double g_dump_every = -1.0, g_dump_next;

int prof_forced(void) {
    if (g_dump_every < 0.0) {
        const char *e = getenv("SC_PROFDUMP");
        g_dump_every = e ? (atof(e) > 0.0 ? atof(e) : 5.0) : 0.0;
    }
    return g_dump_every > 0.0;
}

/* One line per section of the tree, depth first, biggest share first - the same numbers and the same order the
 * pie chart would show, so a headless run and Shift+F3 can be compared directly. */
static void dump_section(const char *path, int depth, double parent_ms) {
    ProfResult r[32];
    int n = prof_get_data(path, r, 32);
    for (int i = 1; i < n; i++) {
        double ms = parent_ms * r[i].use_percentage / 100.0;
        if (ms < 0.05) continue;
        log_info("profdump: %*s%-24s %5.1f%%  %7.2f ms/s", depth * 2, "", r[i].name, r[i].use_percentage, ms);
        if (depth < 3 && strcmp(r[i].name, "unspecified")) {
            char sub[PROF_PATH];
            snprintf(sub, sizeof sub, "%s.%s", path, r[i].name);
            dump_section(sub, depth + 1, ms);
        }
    }
}

/* Shares are per wall second rather than per frame: game.c opens "root" twice a frame (the game loop's own
 * sections, then the display update), so this file cannot count frames, and "how much of each second goes here"
 * is the more directly useful number anyway - it adds up to 1000 ms/s when the thread is never idle. */
static void prof_dump_maybe(void) {
    double now = plat_time();
    static double window_start;
    static int closes;
    closes++;
    if (g_dump_next == 0.0) { g_dump_next = now + g_dump_every; window_start = now; closes = 0; return; }
    if (now < g_dump_next) return;
    double elapsed = now - window_start;
    Entry *root = map_find("root");
    double ms = root && elapsed > 0.0 ? (double)root->ns / 1e6 / elapsed : 0.0;
    log_info("profdump: %.1f s window, %d root sections, root %.1f ms/s", elapsed, closes, ms);
    dump_section("root", 1, ms);
    prof_clear();
    closes = 0;
    window_start = now;
    g_dump_next = now + g_dump_every;
}

void prof_end_(void) {
    if (g_depth <= 0) return;                    /* vanilla would throw; tolerate an unbalanced end */
    if (g_depth > PROF_MAX_DEPTH) { g_depth--; return; }
    int64_t now = nano_time();
    g_depth--;
    int64_t dt = now - g_stamp[g_depth];
    Entry *e = map_find(g_section);
    if (e) e->ns += dt;
    else if (g_map_count < PROF_MAX_ENTRIES) {
        e = &g_map[g_map_count++];
        snprintf(e->path, sizeof e->path, "%s", g_section);
        e->ns = dt;
    }
    if (dt > 100000000LL)
        log_warn("Something's taking too long! '%s' took aprox %g ms", g_section, (double)dt / 1000000.0);
    if (g_depth > 0) memcpy(g_section, g_stack[g_depth - 1], PROF_PATH);
    else {
        int was_root = !strcmp(g_section, "root");
        g_section[0] = 0;
        if (was_root && g_dump_every > 0.0) prof_dump_maybe();
    }
}

/* Profiler.Result.compareTo: larger share first, then by name (descending) */
static int cmp_result(const void *a, const void *b) {
    const ProfResult *x = a, *y = b;
    if (y->use_percentage < x->use_percentage) return -1;
    if (y->use_percentage > x->use_percentage) return 1;
    return strcmp(y->name, x->name);
}

/* a direct child of prefix (which ends in "." unless empty) */
static int is_child(const char *path, const char *prefix, size_t plen) {
    return strlen(path) > plen && !strncmp(path, prefix, plen) && !strchr(path + plen + 1, '.');
}

int prof_get_data(const char *section, ProfResult *out, int max) {
    if (!prof_enabled || max < 1) return 0;
    Entry *root = map_find("root"), *self = map_find(section);
    int64_t l = root ? root->ns : 0, l2 = self ? self->ns : -1;
    char prefix[PROF_PATH + 1];
    snprintf(prefix, sizeof prefix, "%s%s", section, section[0] ? "." : "");
    size_t plen = strlen(prefix);
    int64_t l3 = 0;
    for (int i = 0; i < g_map_count; i++) if (is_child(g_map[i].path, prefix, plen)) l3 += g_map[i].ns;
    float f = (float)l3;
    if (l3 < l2) l3 = l2;
    if (l < l3) l = l3;
    double d3 = l3 ? (double)l3 : 1.0, d = l ? (double)l : 1.0;   /* Java would divide by zero here */
    int n = 1;
    for (int i = 0; i < g_map_count && n < max; i++) {
        if (!is_child(g_map[i].path, prefix, plen)) continue;
        ProfResult *r = &out[n++];
        snprintf(r->name, sizeof r->name, "%s", g_map[i].path + plen);
        r->use_percentage = (double)g_map[i].ns * 100.0 / d3;
        r->total_use_percentage = (double)g_map[i].ns * 100.0 / d;
    }
    for (int i = 0; i < g_map_count; i++) g_map[i].ns = g_map[i].ns * 999 / 1000;
    if ((float)l3 > f && n < max) {
        ProfResult *r = &out[n++];
        snprintf(r->name, sizeof r->name, "unspecified");
        r->use_percentage = (double)((float)l3 - f) * 100.0 / d3;
        r->total_use_percentage = (double)((float)l3 - f) * 100.0 / d;
    }
    if (n > 2) qsort(out + 1, (size_t)(n - 1), sizeof *out, cmp_result);
    snprintf(out[0].name, sizeof out[0].name, "%s", section);
    out[0].use_percentage = 100.0;
    out[0].total_use_percentage = (double)l3 * 100.0 / d;
    return n;
}

int prof_result_color(const ProfResult *r) {
    int32_t h = 0;                                   /* String.hashCode */
    for (const unsigned char *p = (const unsigned char *)r->name; *p; p++) h = (int32_t)((uint32_t)h * 31u + *p);
    return (h & 0xAAAAAA) + 0x444444;
}
