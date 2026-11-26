/* util.h - small shared helpers: logging, files, growable buffers, compression, image, json, nbt.
 *
 * THE PROTOTYPE RULE (every header in src/ keeps it). A function another file calls is declared once, in its owning
 * module's header - foo.c's in foo.h, or in the header its family shares (blocks_internal.h, entity_internal.h,
 * server_internal.h, mod_lua_internal.h, gui_screens.h, ...) - and the caller includes that header; a function no
 * other file calls is static. A .c file never repeats another module's prototype locally, so a caller and the
 * definition can never disagree about a signature unnoticed (-Wmissing-prototypes holds the definitions to it). The
 * exceptions are deliberate link decoupling only: the SC_WEAK (compat.h) declarations that let a program link
 * without the module behind them (model_entity.c, render_mobs.c, render_misc.c, mods_tiles.c, render_colors.c), and
 * the hook pointers (g_client_hooks, g_mods_*_hook, ...) that a module fills in for another. The manual's
 * architecture chapter (docs/manual/ch/04-architecture.tex) says the same. */
#ifndef SC_UTIL_H
#define SC_UTIL_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>    /* time_t, struct tm: util_localtime / util_gmtime */
#include "compat.h"  /* the few things C99 does not have: thread-locals, atomics, weak symbols, builtins */

/* Floating point rounds as Java's does: every multiply and every add on its own. A compiler may otherwise fuse a*b+c
 * into one FMA instruction wherever the target has one (-march=native, -mfma), and one rounding instead of two
 * moves worldgen, physics and mob AI off vanilla's numbers. Clang honours this pragma in every file that includes
 * this header or mathx.h (all of the simulation); gcc ignores it but does not contract in the ISO C mode the build
 * uses (-std=c99), and the Makefile's release flags say -ffp-contract=off to both. Never build with -ffast-math. */
#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#endif

/* ---- logging ---- */
void log_info(const char *fmt, ...);
void log_warn(const char *fmt, ...);
void fatal(const char *fmt, ...);

/* ---- memory / files ---- */
/* -DSC_MEMTRACK (a debugging build, never the default): every malloc, calloc, realloc, strdup and free of a file that
 * includes this header goes through a counting wrapper (util.c) that keys each live block by the call stack that
 * allocated it, and the script op "mem" then appends the live blocks per stack to memtrack.txt in the working
 * directory (tools/memtrack.py symbolizes and diffs two reports). A stack whose live count grows with every
 * repetition of a cycle is a leak. */
#ifdef SC_MEMTRACK
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <malloc.h>
#endif
void *memtrack_malloc(size_t n);
void *memtrack_calloc(size_t n, size_t sz);
void *memtrack_realloc(void *p, size_t n);
char *memtrack_strdup(const char *s);
void memtrack_free(void *p);
void memtrack_report(const char *label);
#define malloc memtrack_malloc
#define calloc memtrack_calloc
#define realloc memtrack_realloc
#define strdup memtrack_strdup
#define free memtrack_free
#endif
void *xmalloc(size_t n);
extern int (*g_util_oom_hook)(void);   /* [gui] 1 when memory was given back and the allocation may be retried */
void *xcalloc(size_t n, size_t sz);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
uint8_t *file_read(const char *path, size_t *len);  /* NULL on failure; buffer is NUL terminated */
int file_write(const char *path, const uint8_t *data, size_t len);
int file_exists(const char *path);
int dir_create(const char *path);
int dir_create_all(const char *path);               /* File.mkdirs: every missing component, ok if it exists */
int dir_delete_tree(const char *path);              /* the folder and everything in it; 1 when all went */
/* File.listFiles: cb(ctx, name, is_dir) for every entry but . and ..; 0 when the folder cannot be read */
int dir_list(const char *path, void (*cb)(void *ctx, const char *name, int is_dir), void *ctx);
double file_mtime(const char *path);                 /* File.lastModified in seconds (0 when missing) */
int64_t util_wall_millis(void);                     /* System.currentTimeMillis (wall clock, ms) */
/* localtime / gmtime into the caller's struct (localtime_s / localtime_r): the C library's own share one static
 * struct between every thread, which the server thread's log lines and the client's dates overwrote under each other.
 * Return out, or NULL when the time cannot be converted. */
struct tm *util_localtime(const time_t *t, struct tm *out);
struct tm *util_gmtime(const time_t *t, struct tm *out);
/* the process's memory in bytes (the debug screen, SC_TIMELOG's start-up marks, the script op mem): resident now and
 * at its peak, and committed memory. Windows: the working set, its peak and the private bytes. Linux:
 * /proc/self/statm's resident and total pages. OpenBSD: the process's own kinfo_proc (resident, data + stack) when
 * util_process_memory_allow_sysctl has not said no. Unix peaks are getrusage's maxrss, and with no figure for now
 * (the other BSDs, a pledge without "ps"), resident is the peak. 0 for what the system does not say. */
void util_process_memory(int64_t *resident, int64_t *peak_resident, int64_t *committed);
/* sandbox.c, before it pledges: whether the promise list lets sysctl kern.proc through ("ps"). Without it the call
 * would abort the process, so util_process_memory then leaves it alone. A no-op off OpenBSD. */
void util_process_memory_allow_sysctl(int allowed);

typedef struct { uint8_t *data; size_t len, cap; } Buf;
void buf_reserve(Buf *b, size_t extra);
void buf_push(Buf *b, const void *src, size_t n);
void buf_free(Buf *b);

/* ---- hashing ---- */
uint32_t hash_str(const char *s);

/* Open-addressed string -> pointer map. Keys are copied. */
typedef struct { char **keys; void **vals; uint32_t cap, count; } StrMap;
void  strmap_put(StrMap *m, const char *key, void *val);
void *strmap_get(const StrMap *m, const char *key);
void  strmap_free(StrMap *m);

/* ---- Java values (util.c) ----
 * Generic helpers live here and in nbt.c: util.c is in every link set, including the test suites that build from a
 * subset of src/ (tests/run.sh build_solo), and nbt.c in every one with NBT, so no module needs a private copy. */
/* Long.parseLong / Integer.parseInt: an optional '+' or '-', then ASCII digits and nothing else, the value within
 * [lo, hi]; 1 and *out, or 0 where Java throws NumberFormatException */
int java_parse_long_range(const char *s, long long lo, long long hi, long long *out);
int java_parse_int(const char *s, int *out);                     /* the range INT_MIN..INT_MAX */
/* Integer.parseInt(s.trim()) over the len bytes at s, def where it throws (ServerAddress.getInt) */
int java_parse_int_trim(const char *s, size_t len, int def);
int java_split_count(const char *s, char sep);   /* s.split(sep).length: trailing empty parts removed, "" is 1 */

/* java.util.UUID, as its (most, least) significant halves or as the 16 bytes big-endian (the wire's form) */
void uuid_format(int64_t most, int64_t least, char out[37]);            /* UUID.toString: 8-4-4-4-12 lowercase hex */
int  uuid_parse_java(const char *s, int64_t *most, int64_t *least);    /* Java 8 UUID.fromString; 0 where it throws */
void uuid_format_bytes(const uint8_t u[16], char out[37]);              /* UUID.toString of the 16 bytes */
/* UUIDTypeAdapter.fromString / authlib profile ids: 32 hex digits, a '-' anywhere ignored, nothing else; 0 otherwise */
int  uuid_parse_hex(const char *s, uint8_t out[16]);
/* the 32 hex digits with no dashes, and back (exactly 32 hex digits): the Lua API's entity ids */
void uuid_format_hex32(int64_t most, int64_t least, char out[33]);
int  uuid_parse_hex32(const char *s, int64_t *most, int64_t *least);
static inline void uuid_from_bytes(const uint8_t u[16], int64_t *most, int64_t *least) {
    uint64_t m = 0, l = 0;
    for (int i = 0; i < 8; i++) { m = m << 8 | u[i]; l = l << 8 | u[8 + i]; }
    *most = (int64_t)m;
    *least = (int64_t)l;
}
static inline void uuid_to_bytes(int64_t most, int64_t least, uint8_t u[16]) {
    for (int i = 0; i < 8; i++) {
        u[i] = (uint8_t)((uint64_t)most >> (56 - 8 * i));
        u[8 + i] = (uint8_t)((uint64_t)least >> (56 - 8 * i));
    }
}

/* ---- DEFLATE / zlib / gzip (compress.c) ---- */
/* Raw inflate. Returns malloc'd buffer or NULL. out_len receives size. expected may be 0. */
uint8_t *inflate_raw(const uint8_t *src, size_t src_len, size_t expected, size_t *out_len);
uint8_t *zlib_decompress(const uint8_t *src, size_t src_len, size_t *out_len);
/* the same with the inflated size known in advance (a packet's Data Length): only a sizing hint, never trusted */
uint8_t *zlib_decompress_sized(const uint8_t *src, size_t src_len, size_t expected, size_t *out_len);
uint8_t *gzip_decompress(const uint8_t *src, size_t src_len, size_t *out_len);
/* DEFLATE at level 6 in a zlib or gzip wrapper: byte for byte what java.util.zip writes (used when writing saves). */
uint8_t *zlib_compress(const uint8_t *src, size_t len, size_t *out_len);
uint8_t *gzip_compress(const uint8_t *src, size_t len, size_t *out_len);
/* any valid zlib stream at level 6, for the wire only (NettyCompressionEncoder): libdeflate's when compress.c has
 * it, which is not vanilla's bytes but is written faster; zlib_compress's when it has not */
uint8_t *zlib_compress_fast(const uint8_t *src, size_t len, size_t *out_len);
uint32_t crc32_update(uint32_t crc, const uint8_t *p, size_t n);
/* adler32 is compress.c's own business: it is only ever the zlib stream trailer, and the name would collide with
 * the system zlib's, which that file includes. */

/* ---- zip archives (zip.c) ---- */
typedef struct ZipEntry { char *name; uint32_t offset, csize, usize; uint16_t method; } ZipEntry;
typedef struct Zip { uint8_t *data; size_t len; ZipEntry *entries; int count; StrMap index; } Zip;
Zip *zip_open(const char *path);
void zip_close(Zip *z);
uint8_t *zip_read(Zip *z, const char *name, size_t *len);  /* NULL if missing */
int zip_has(Zip *z, const char *name);
int zip_write_dir(const char *dir, const char *base, const char *path);   /* a folder into a new zip; 1 on success */

/* ---- PNG (png.c) ---- always decodes to 8-bit RGBA ---- */
uint8_t *png_decode(const uint8_t *data, size_t len, int *w, int *h);
int png_write(const char *path, const uint8_t *rgba, int w, int h);

/* ---- JSON (json.c) ---- */
typedef enum { J_NULL, J_BOOL, J_NUM, J_STR, J_ARR, J_OBJ } JType;
typedef struct JVal JVal;
struct JVal {
    JType type;
    double num;
    int boolean;
    char *str;
    int count;          /* array / object length */
    JVal **items;       /* array values or object values */
    char **keys;        /* object keys */
};
JVal *json_parse(const char *text);  /* lenient: allows comments/trailing commas */
void json_free(JVal *v);
JVal *json_get(const JVal *obj, const char *key);
const char *json_str(const JVal *v, const char *key, const char *def);
double json_num(const JVal *v, const char *key, double def);
int json_bool(const JVal *v, const char *key, int def);
char *json_to_text(const JVal *v);   /* Gson's compact form (malloc'd); a text component as it crosses the wire */
/* Gson 2.8.0's JsonReader (setLenient(lenient)) through Streams.parse: the JsonElement (J_NULL for an empty document),
 * or NULL with err set to the message Minecraft reports (the root cause's: "Unterminated object at line 1 column 9
 * path $.a"). Text after the first value is not read, as JsonUtils.gsonDeserialize does not. Numbers keep their
 * text in str. */
JVal *json_parse_gson(const char *text, int lenient, char *err, size_t errlen);

/* ---- NBT (nbt.c) ---- */
typedef enum { TAG_END, TAG_BYTE, TAG_SHORT, TAG_INT, TAG_LONG, TAG_FLOAT, TAG_DOUBLE,
               TAG_BYTE_ARRAY, TAG_STRING, TAG_LIST, TAG_COMPOUND, TAG_INT_ARRAY, TAG_LONG_ARRAY } TagType;
typedef struct Nbt Nbt;
struct Nbt {
    TagType type;
    char *name;
    union { int64_t i; double d; } v;
    char *str;
    uint8_t *bytes;   /* byte array */
    int32_t *ints;    /* int array */
    int64_t *longs;   /* long array */
    int count;        /* array length / list or compound child count */
    TagType list_type;
    Nbt **children;
};
Nbt *nbt_parse(const uint8_t *data, size_t len);     /* raw (uncompressed) */
/* java.util.HashMap (capacity 16, load factor 0.75) iteration order of n keys inserted in index order with the given
 * hashCode()s; the writer puts every compound's children in this order (NBTTagCompound is a HashMap) */
void java_hashmap_order(const int32_t *hash, int n, int *perm);
/* the same with the keys (UTF-8 Strings) as well, so that a bin Java 8 turns into a red-black tree (9 or more keys in
 * one bin of a table of 64 or more) is ordered as that tree orders it; keys may be NULL (such a bin keeps list order) */
void java_hashmap_order_keys(const int32_t *hash, const char *const *keys, int n, int *perm);
/* java.util.concurrent.ConcurrentHashMap (Java 8, default constructor) iteration order of n keys: when put_all >= 0
 * the first put_all keys arrive through putAll (tryPresize(put_all) first), the rest through put, all in index order */
void java_chm_order(const int32_t *hash, int n, int put_all, int *perm);
int32_t java_string_hash(const char *utf8);            /* String.hashCode over UTF-16 code units */
Nbt *nbt_load_gzip(const char *path);
int  nbt_save_gzip(const char *path, const Nbt *root);
uint8_t *nbt_serialize(const Nbt *root, size_t *len);
/* 1 unless SC_PRESIZE=0: nbt_serialize and the chunk packet size their buffers before writing (the same bytes) */
int nbt_presize(void);
void nbt_free(Nbt *t);
Nbt *nbt_get(const Nbt *c, const char *name);
int64_t nbt_int(const Nbt *c, const char *name, int64_t def);
double nbt_double(const Nbt *c, const char *name, double def);
const char *nbt_string(const Nbt *c, const char *name, const char *def);
int  nbt_has(const Nbt *c, const char *name);         /* NBTTagCompound.hasKey (any type); 0 for a NULL c */
float nbt_float(const Nbt *c, const char *name, float def);   /* nbt_double as a float */
Nbt *nbt_new(TagType type, const char *name);
Nbt *nbt_parse_snbt(const char *s);     /* SNBT compound text such as {NoAI:1b} (loot.c); NULL on failure */
Nbt *nbt_add(Nbt *parent, Nbt *child);  /* appends to list/compound, replacing same-named compound child */
Nbt *nbt_set_int(Nbt *c, TagType t, const char *name, int64_t v);
Nbt *nbt_set_double(Nbt *c, TagType t, const char *name, double v);
Nbt *nbt_set_string(Nbt *c, const char *name, const char *s);
Nbt *nbt_clone(const Nbt *t);                         /* NBTBase.copy (deep); NULL for NULL */
int  nbt_equal(const Nbt *a, const Nbt *b);           /* NBTBase.equals: type and payload, compounds by key */
void nbt_remove(Nbt *c, const char *name);            /* NBTTagCompound.removeTag; nothing unless c is a compound */

/* ------------------------------------------------------------------ the client-thread guard (server.h)
 * The sound engine, the particle manager, the chat buffer, the renderer and the single-player statistics and
 * advancements belong to the thread that runs the frame loop. Once the integrated server ticks on a thread of its
 * own, a call into any of them from anywhere else is a bug - one that usually shows up much later, somewhere
 * else. SC_THREADGUARD=1 turns each into one warning naming the function that was called and the thread it was
 * called from; off (the default) each check is one predictable branch.
 *   thread_guard_set_client   main(), once, on the thread that will render
 *   thread_guard_client_only  at the top of a function that must only run there */
void thread_guard_set_client(void);
void thread_guard_client_only(const char *what);
int  thread_is_client(void);   /* 1 on the thread thread_guard_set_client was called on */

/* Thread priorities, Windows only (elsewhere every thread keeps the default). The threads a frame or a tick waits
 * for - the game thread and the integrated server's - run above normal (thread_priority_main, called on each), the
 * workers (the chunk batchers, the save compressors) at normal. Among our own threads that is the order the workers
 * below normal gave, but against other processes the workers are now equals: a worker preempted while it holds a
 * lock (the save queue's, the process heap's) gets a core back within a quantum or two, where below normal it waited
 * for Windows' starvation boost, some four seconds, and every thread waiting on that lock with it (server ticks of
 * 5-9 s on a loaded machine). SC_THREAD_PRIORITY=0 is the earlier scheme, for A/B: the workers below normal, the
 * game and server threads at normal; thread_priority_raised says which is in force. */
int  thread_priority_raised(void);
void thread_priority_main(void);

/* nbt.c */
size_t nbt_mutf8_to_utf8(const uint8_t *in, size_t n, char *out);
size_t nbt_utf8_to_mutf8(const char *s, uint8_t *out);

#endif
