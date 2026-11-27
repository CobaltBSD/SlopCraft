/* zip.c - zip archive access: reading (the one-time import of the default resources by --fetch-assets and zip resource packs),
 * and writing a folder into a new one (zip_write_dir: FML's world backup). */
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

Zip *zip_open(const char *path) {
    size_t len;
    uint8_t *d = file_read(path, &len);
    if (!d) return NULL;
    if (len < 22) { free(d); return NULL; }
    size_t eocd = 0;
    int found = 0;
    size_t stop = len > 65557 ? len - 65557 : 0;
    for (size_t i = len - 22 + 1; i-- > stop;) {
        if (rd32(d + i) == 0x06054b50) { eocd = i; found = 1; break; }
    }
    if (!found) { free(d); return NULL; }
    Zip *z = xcalloc(1, sizeof *z);
    z->data = d; z->len = len;
    int total = rd16(d + eocd + 10);
    size_t cd = rd32(d + eocd + 16);
    z->entries = xcalloc((size_t)total, sizeof(ZipEntry));
    size_t p = cd;
    for (int i = 0; i < total; i++) {
        if (p + 46 > len || rd32(d + p) != 0x02014b50) break;
        uint16_t method = rd16(d + p + 10);
        uint32_t csize = rd32(d + p + 20), usize = rd32(d + p + 24);
        uint16_t nlen = rd16(d + p + 28), elen = rd16(d + p + 30), clen = rd16(d + p + 32);
        uint32_t loff = rd32(d + p + 42);
        if (p + 46 + nlen > len) break;
        ZipEntry *e = &z->entries[z->count];
        e->name = xmalloc(nlen + 1u);
        memcpy(e->name, d + p + 46, nlen);
        e->name[nlen] = 0;
        e->method = method; e->csize = csize; e->usize = usize; e->offset = loff;
        strmap_put(&z->index, e->name, e);
        z->count++;
        p += 46u + nlen + elen + clen;
    }
    return z;
}

void zip_close(Zip *z) {
    if (!z) return;
    for (int i = 0; i < z->count; i++) free(z->entries[i].name);
    free(z->entries);
    strmap_free(&z->index);
    free(z->data);
    free(z);
}

int zip_has(Zip *z, const char *name) { return strmap_get(&z->index, name) != NULL; }

uint8_t *zip_read(Zip *z, const char *name, size_t *len) {
    ZipEntry *e = strmap_get(&z->index, name);
    if (!e) return NULL;
    size_t lh = e->offset;
    if (lh + 30 > z->len || rd32(z->data + lh) != 0x04034b50) return NULL;
    size_t start = lh + 30 + rd16(z->data + lh + 26) + rd16(z->data + lh + 28);
    if (start + e->csize > z->len) return NULL;
    size_t n = 0;
    uint8_t *out;
    if (e->method == 0) {
        if (e->usize > e->csize) return NULL;   /* a stored entry cannot grow: do not read past its data */
        out = xmalloc(e->usize + 1u);
        memcpy(out, z->data + start, e->usize);
        out[e->usize] = 0;
        n = e->usize;
    } else if (e->method == 8) {
        out = inflate_raw(z->data + start, e->csize, e->usize, &n);
        if (!out) return NULL;
    } else {
        return NULL;
    }
    if (len) *len = n;
    return out;
}

/* ------------------------------------------------------------------ writing: ZipperUtil.zip */

typedef struct { char **paths; int count, cap; } ZipList;

static void zip_walk(const char *root, const char *rel, ZipList *l);
typedef struct { const char *root, *rel; ZipList *l; } ZipWalk;

static void zip_walk_cb(void *ctx, const char *name, int is_dir) {
    ZipWalk *w = ctx;
    char sub[1400];
    if (!strcmp(name, ".") || !strcmp(name, "..")) return;
    snprintf(sub, sizeof sub, "%s%s%s", w->rel, w->rel[0] ? "/" : "", name);
    if (is_dir) { zip_walk(w->root, sub, w->l); return; }
    if (w->l->count == w->l->cap) {
        w->l->cap = w->l->cap ? w->l->cap * 2 : 64;
        w->l->paths = xrealloc(w->l->paths, sizeof *w->l->paths * (size_t)w->l->cap);
    }
    w->l->paths[w->l->count++] = xstrdup(sub);
}

static void zip_walk(const char *root, const char *rel, ZipList *l) {
    char dir[1400];
    ZipWalk w = {root, rel, l};
    snprintf(dir, sizeof dir, "%s%s%s", root, rel[0] ? "/" : "", rel);
    dir_list(dir, zip_walk_cb, &w);
}

static void wr16(uint8_t *p, unsigned v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v) { wr16(p, v & 0xFFFF); wr16(p + 2, v >> 16); }

/* Every file under dir, deflated, as "<base>/<relative path>", into a new zip file at path, as FML's
 * ZipperUtil.zip makes a world's backup (GameData.injectSnapshot, before missing registry entries are removed). 1 on
 * success; on failure the partial file is removed. */
int zip_write_dir(const char *dir, const char *base, const char *path) {
    ZipList l = {0};
    zip_walk(dir, "", &l);
    FILE *f = fopen(path, "wb");
    if (!f) { for (int i = 0; i < l.count; i++) free(l.paths[i]); free(l.paths); return 0; }
    time_t now = time(NULL);
    struct tm *tm = util_localtime(&now, &(struct tm){0});
    unsigned dos_time = tm ? (unsigned)((tm->tm_hour << 11) | (tm->tm_min << 5) | (tm->tm_sec / 2)) : 0;
    unsigned dos_date = tm ? (unsigned)(((tm->tm_year - 80) << 9) | ((tm->tm_mon + 1) << 5) | tm->tm_mday) : 0;
    Buf cd = {0};
    uint32_t off = 0;
    int ok = 1, n = 0;
    for (int i = 0; i < l.count && ok; i++) {
        char full[1400], name[1400];
        size_t len = 0, clen = 0;
        snprintf(full, sizeof full, "%s/%s", dir, l.paths[i]);
        snprintf(name, sizeof name, "%s/%s", base, l.paths[i]);
        uint8_t *data = file_read(full, &len);
        if (!data) continue;                        /* gone meanwhile, or unreadable: as a file that is not there */
        uint32_t crc = crc32_update(0, data, len);
        uint8_t *z = zlib_compress(data, len, &clen);   /* the zlib framing: 2 bytes before the raw stream, 4 after */
        const uint8_t *body = data;
        size_t blen = len;
        unsigned method = 0;
        if (z && clen >= 6 && clen - 6 < len) { body = z + 2; blen = clen - 6; method = 8; }
        size_t nl = strlen(name);
        uint8_t h[30];
        wr32(h, 0x04034b50); wr16(h + 4, 20); wr16(h + 6, 0x800); wr16(h + 8, method);
        wr16(h + 10, dos_time); wr16(h + 12, dos_date); wr32(h + 14, crc); wr32(h + 18, (uint32_t)blen);
        wr32(h + 22, (uint32_t)len); wr16(h + 26, (unsigned)nl); wr16(h + 28, 0);
        ok = fwrite(h, 1, 30, f) == 30 && fwrite(name, 1, nl, f) == nl && fwrite(body, 1, blen, f) == blen;
        uint8_t c[46];
        wr32(c, 0x02014b50); wr16(c + 4, 20); wr16(c + 6, 20); wr16(c + 8, 0x800); wr16(c + 10, method);
        wr16(c + 12, dos_time); wr16(c + 14, dos_date); wr32(c + 16, crc); wr32(c + 20, (uint32_t)blen);
        wr32(c + 24, (uint32_t)len); wr16(c + 28, (unsigned)nl); wr16(c + 30, 0); wr16(c + 32, 0); wr16(c + 34, 0);
        wr16(c + 36, 0); wr32(c + 38, 0); wr32(c + 42, off);
        buf_push(&cd, c, 46);
        buf_push(&cd, name, nl);
        off += (uint32_t)(30 + nl + blen);
        n++;
        free(z);
        free(data);
    }
    uint8_t e[22];
    wr32(e, 0x06054b50); wr16(e + 4, 0); wr16(e + 6, 0); wr16(e + 8, (unsigned)n); wr16(e + 10, (unsigned)n);
    wr32(e + 12, (uint32_t)cd.len); wr32(e + 16, off); wr16(e + 20, 0);
    if (ok) ok = fwrite(cd.data, 1, cd.len, f) == cd.len && fwrite(e, 1, 22, f) == 22;
    if (fclose(f) != 0) ok = 0;
    if (!ok) remove(path);
    buf_free(&cd);
    for (int i = 0; i < l.count; i++) free(l.paths[i]);
    free(l.paths);
    return ok;
}
