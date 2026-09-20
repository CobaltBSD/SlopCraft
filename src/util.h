/* util.h - small shared helpers: logging, files, growable buffers, compression, image, json, nbt. */
#ifndef SC_UTIL_H
#define SC_UTIL_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* ---- logging ---- */
void log_info(const char *fmt, ...);
void log_warn(const char *fmt, ...);
void fatal(const char *fmt, ...);

/* ---- memory / files ---- */
void *xmalloc(size_t n);
void *xcalloc(size_t n, size_t sz);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
uint8_t *file_read(const char *path, size_t *len);  /* NULL on failure; buffer is NUL terminated */
int file_write(const char *path, const uint8_t *data, size_t len);
int file_exists(const char *path);
int dir_create(const char *path);
int dir_create_all(const char *path);               /* File.mkdirs: every missing component, ok if it exists */
int64_t util_wall_millis(void);                     /* System.currentTimeMillis (wall clock, ms) */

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

/* ---- DEFLATE / zlib / gzip (compress.c) ---- */
/* Raw inflate. Returns malloc'd buffer or NULL. out_len receives size. expected may be 0. */
uint8_t *inflate_raw(const uint8_t *src, size_t src_len, size_t expected, size_t *out_len);
uint8_t *zlib_decompress(const uint8_t *src, size_t src_len, size_t *out_len);
uint8_t *gzip_decompress(const uint8_t *src, size_t src_len, size_t *out_len);
/* Stored/fixed-huffman deflate producing valid zlib streams (used when writing saves). */
uint8_t *zlib_compress(const uint8_t *src, size_t len, size_t *out_len);
uint8_t *gzip_compress(const uint8_t *src, size_t len, size_t *out_len);
uint32_t crc32_update(uint32_t crc, const uint8_t *p, size_t n);
uint32_t adler32(const uint8_t *p, size_t n);

/* ---- zip archives (zip.c) ---- */
typedef struct ZipEntry { char *name; uint32_t offset, csize, usize; uint16_t method; } ZipEntry;
typedef struct Zip { uint8_t *data; size_t len; ZipEntry *entries; int count; StrMap index; } Zip;
Zip *zip_open(const char *path);
void zip_close(Zip *z);
uint8_t *zip_read(Zip *z, const char *name, size_t *len);  /* NULL if missing */
int zip_has(Zip *z, const char *name);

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
int32_t java_string_hash(const char *utf8);            /* String.hashCode over UTF-16 code units */
Nbt *nbt_load_gzip(const char *path);
int  nbt_save_gzip(const char *path, const Nbt *root);
uint8_t *nbt_serialize(const Nbt *root, size_t *len);
void nbt_free(Nbt *t);
Nbt *nbt_get(const Nbt *c, const char *name);
int64_t nbt_int(const Nbt *c, const char *name, int64_t def);
double nbt_double(const Nbt *c, const char *name, double def);
const char *nbt_string(const Nbt *c, const char *name, const char *def);
Nbt *nbt_new(TagType type, const char *name);
Nbt *nbt_parse_snbt(const char *s);     /* SNBT compound text such as {NoAI:1b} (loot.c); NULL on failure */
Nbt *nbt_add(Nbt *parent, Nbt *child);  /* appends to list/compound, replacing same-named compound child */
Nbt *nbt_set_int(Nbt *c, TagType t, const char *name, int64_t v);
Nbt *nbt_set_double(Nbt *c, TagType t, const char *name, double v);
Nbt *nbt_set_string(Nbt *c, const char *name, const char *s);

#endif
