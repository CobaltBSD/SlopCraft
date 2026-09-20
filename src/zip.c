/* zip.c - read-only zip archive access: the one-time --import-jar of the default resources and zip resource packs. */
#include "util.h"
#include <stdlib.h>
#include <string.h>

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
