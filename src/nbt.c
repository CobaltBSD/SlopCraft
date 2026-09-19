/* nbt.c - Named Binary Tag reader/writer (big-endian). Strings are Java "modified UTF-8" (DataOutput.writeUTF) on
 * disk: characters above U+FFFF are stored as a CESU-8 surrogate pair (6 bytes) and U+0000 as C0 80. In memory they
 * are plain UTF-8, so the surrogate pairs are joined on read and split again on write (C0 80 is kept verbatim so a
 * C string never ends early). Both directions are exact inverses, so vanilla files round-trip byte for byte. */
#include "util.h"
#include <stdlib.h>
#include <string.h>

typedef struct { const uint8_t *d; size_t len, pos; int err; } NR;

static int need(NR *r, size_t n) { if (r->pos + n > r->len) { r->err = 1; return 0; } return 1; }
static uint8_t r8(NR *r) { return need(r, 1) ? r->d[r->pos++] : 0; }
static uint16_t r16(NR *r) { if (!need(r, 2)) return 0; uint16_t v = (uint16_t)((r->d[r->pos] << 8) | r->d[r->pos + 1]); r->pos += 2; return v; }
static uint32_t r32(NR *r) {
    if (!need(r, 4)) return 0;
    const uint8_t *p = r->d + r->pos; r->pos += 4;
    return ((uint32_t)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
}
static uint64_t r64(NR *r) { uint64_t hi = r32(r); return (hi << 32) | r32(r); }

/* modified UTF-8 -> UTF-8: a high surrogate ED A0..AF xx followed by a low surrogate ED B0..BF xx becomes one
 * 4-byte sequence; everything else is copied. out must hold n + 1 bytes (the result is never longer). */
size_t nbt_mutf8_to_utf8(const uint8_t *in, size_t n, char *out) {
    size_t k = 0;
    for (size_t i = 0; i < n;) {
        if (i + 5 < n && in[i] == 0xED && (in[i + 1] & 0xF0) == 0xA0 && (in[i + 2] & 0xC0) == 0x80 &&
            in[i + 3] == 0xED && (in[i + 4] & 0xF0) == 0xB0 && (in[i + 5] & 0xC0) == 0x80) {
            uint32_t hi = 0xD000u | ((uint32_t)(in[i + 1] & 0x3F) << 6) | (in[i + 2] & 0x3F);
            uint32_t lo = 0xD000u | ((uint32_t)(in[i + 4] & 0x3F) << 6) | (in[i + 5] & 0x3F);
            uint32_t cp = 0x10000u + ((hi - 0xD800u) << 10) + (lo - 0xDC00u);
            out[k++] = (char)(0xF0 | (cp >> 18));
            out[k++] = (char)(0x80 | ((cp >> 12) & 0x3F));
            out[k++] = (char)(0x80 | ((cp >> 6) & 0x3F));
            out[k++] = (char)(0x80 | (cp & 0x3F));
            i += 6;
        } else {
            out[k++] = (char)in[i++];
        }
    }
    out[k] = 0;
    return k;
}

/* UTF-8 -> modified UTF-8 (the inverse): 4-byte sequences become surrogate pairs. Returns the byte length; out may be
 * NULL to measure. */
size_t nbt_utf8_to_mutf8(const char *s, uint8_t *out) {
    const uint8_t *in = (const uint8_t *)s;
    size_t k = 0;
    for (size_t i = 0; in[i];) {
        if ((in[i] & 0xF8) == 0xF0 && (in[i + 1] & 0xC0) == 0x80 && (in[i + 2] & 0xC0) == 0x80 && (in[i + 3] & 0xC0) == 0x80) {
            uint32_t cp = ((uint32_t)(in[i] & 0x07) << 18) | ((uint32_t)(in[i + 1] & 0x3F) << 12) |
                          ((uint32_t)(in[i + 2] & 0x3F) << 6) | (in[i + 3] & 0x3F);
            if (cp >= 0x10000u && cp <= 0x10FFFFu) {
                uint32_t v = cp - 0x10000u, su[2] = {0xD800u + (v >> 10), 0xDC00u + (v & 0x3FF)};
                for (int h = 0; h < 2; h++) {
                    if (out) {
                        out[k] = (uint8_t)(0xE0 | (su[h] >> 12));
                        out[k + 1] = (uint8_t)(0x80 | ((su[h] >> 6) & 0x3F));
                        out[k + 2] = (uint8_t)(0x80 | (su[h] & 0x3F));
                    }
                    k += 3;
                }
                i += 4;
                continue;
            }
        }
        if (out) out[k] = in[i];
        k++;
        i++;
    }
    return k;
}

static char *rstr(NR *r) {
    uint16_t n = r16(r);
    if (!need(r, n)) return xstrdup("");
    char *s = xmalloc(n + 1u);
    nbt_mutf8_to_utf8(r->d + r->pos, n, s);
    r->pos += n;
    return s;
}

static void read_payload(NR *r, Nbt *t, int depth);

static Nbt *read_named(NR *r, int depth) {
    uint8_t type = r8(r);
    if (r->err || type == TAG_END) return NULL;
    Nbt *t = xcalloc(1, sizeof *t);
    t->type = (TagType)type;
    t->name = rstr(r);
    read_payload(r, t, depth);
    return t;
}

static void read_payload(NR *r, Nbt *t, int depth) {
    if (depth > 512) { r->err = 1; return; }
    switch (t->type) {
    case TAG_BYTE: t->v.i = (int8_t)r8(r); break;
    case TAG_SHORT: t->v.i = (int16_t)r16(r); break;
    case TAG_INT: t->v.i = (int32_t)r32(r); break;
    case TAG_LONG: t->v.i = (int64_t)r64(r); break;
    case TAG_FLOAT: { uint32_t b = r32(r); float f; memcpy(&f, &b, 4); t->v.d = f; break; }
    case TAG_DOUBLE: { uint64_t b = r64(r); double d; memcpy(&d, &b, 8); t->v.d = d; break; }
    case TAG_BYTE_ARRAY: {
        int32_t n = (int32_t)r32(r);
        if (n < 0 || !need(r, (size_t)n)) { r->err = 1; break; }
        t->count = n;
        t->bytes = xmalloc((size_t)n);
        memcpy(t->bytes, r->d + r->pos, (size_t)n);
        r->pos += (size_t)n;
        break;
    }
    case TAG_STRING: t->str = rstr(r); break;
    case TAG_INT_ARRAY: {
        int32_t n = (int32_t)r32(r);
        if (n < 0 || !need(r, (size_t)n * 4)) { r->err = 1; break; }
        t->count = n;
        t->ints = xmalloc((size_t)n * 4);
        for (int i = 0; i < n; i++) t->ints[i] = (int32_t)r32(r);
        break;
    }
    case TAG_LONG_ARRAY: {
        int32_t n = (int32_t)r32(r);
        if (n < 0 || !need(r, (size_t)n * 8)) { r->err = 1; break; }
        t->count = n;
        t->longs = xmalloc((size_t)n * 8);
        for (int i = 0; i < n; i++) t->longs[i] = (int64_t)r64(r);
        break;
    }
    case TAG_LIST: {
        t->list_type = (TagType)r8(r);
        int32_t n = (int32_t)r32(r);
        if (n < 0 || n > 16 * 1024 * 1024) { r->err = 1; break; }
        t->children = xcalloc((size_t)n, sizeof(Nbt *));
        for (int i = 0; i < n && !r->err; i++) {
            Nbt *c = xcalloc(1, sizeof *c);
            c->type = t->list_type;
            read_payload(r, c, depth + 1);
            t->children[t->count++] = c;
        }
        break;
    }
    case TAG_COMPOUND: {
        int cap = 0;
        for (;;) {
            Nbt *c = read_named(r, depth + 1);
            if (!c) break;
            if (t->count == cap) { cap = cap ? cap * 2 : 8; t->children = xrealloc(t->children, sizeof(Nbt *) * (size_t)cap); }
            t->children[t->count++] = c;
        }
        break;
    }
    default: r->err = 1;
    }
}

Nbt *nbt_parse(const uint8_t *data, size_t len) {
    NR r = {data, len, 0, 0};
    Nbt *t = read_named(&r, 0);
    if (r.err) { nbt_free(t); return NULL; }
    return t;
}

Nbt *nbt_load_gzip(const char *path) {
    size_t n, un;
    uint8_t *d = file_read(path, &n);
    if (!d) return NULL;
    uint8_t *u = gzip_decompress(d, n, &un);
    Nbt *t = u ? nbt_parse(u, un) : nbt_parse(d, n);
    free(u); free(d);
    return t;
}

void nbt_free(Nbt *t) {
    if (!t) return;
    for (int i = 0; i < t->count && t->children; i++) nbt_free(t->children[i]);
    free(t->children); free(t->name); free(t->str); free(t->bytes); free(t->ints); free(t->longs);
    free(t);
}

Nbt *nbt_get(const Nbt *c, const char *name) {
    if (!c || c->type != TAG_COMPOUND) return NULL;
    for (int i = 0; i < c->count; i++) if (c->children[i]->name && !strcmp(c->children[i]->name, name)) return c->children[i];
    return NULL;
}

int64_t nbt_int(const Nbt *c, const char *name, int64_t def) {
    Nbt *t = nbt_get(c, name);
    if (!t) return def;
    if (t->type >= TAG_BYTE && t->type <= TAG_LONG) return t->v.i;
    if (t->type == TAG_FLOAT || t->type == TAG_DOUBLE) return (int64_t)t->v.d;
    return def;
}

double nbt_double(const Nbt *c, const char *name, double def) {
    Nbt *t = nbt_get(c, name);
    if (!t) return def;
    if (t->type == TAG_FLOAT || t->type == TAG_DOUBLE) return t->v.d;
    if (t->type >= TAG_BYTE && t->type <= TAG_LONG) return (double)t->v.i;
    return def;
}

const char *nbt_string(const Nbt *c, const char *name, const char *def) {
    Nbt *t = nbt_get(c, name);
    return t && t->type == TAG_STRING ? t->str : def;
}

/* ---- construction ---- */
Nbt *nbt_new(TagType type, const char *name) {
    Nbt *t = xcalloc(1, sizeof *t);
    t->type = type;
    t->name = name ? xstrdup(name) : NULL;
    if (type == TAG_STRING) t->str = xstrdup("");
    return t;
}

Nbt *nbt_add(Nbt *parent, Nbt *child) {
    if (parent->type == TAG_COMPOUND && child->name) {
        for (int i = 0; i < parent->count; i++) {
            if (parent->children[i]->name && !strcmp(parent->children[i]->name, child->name)) {
                nbt_free(parent->children[i]);
                parent->children[i] = child;
                return child;
            }
        }
    }
    if (parent->type == TAG_LIST) {
        if (parent->count == 0) parent->list_type = child->type;
        free(child->name); child->name = NULL;
    }
    parent->children = xrealloc(parent->children, sizeof(Nbt *) * (size_t)(parent->count + 1));
    parent->children[parent->count++] = child;
    return child;
}

Nbt *nbt_set_int(Nbt *c, TagType t, const char *name, int64_t v) { Nbt *n = nbt_new(t, name); n->v.i = v; return nbt_add(c, n); }
Nbt *nbt_set_double(Nbt *c, TagType t, const char *name, double v) { Nbt *n = nbt_new(t, name); n->v.d = v; return nbt_add(c, n); }
Nbt *nbt_set_string(Nbt *c, const char *name, const char *s) {
    Nbt *n = nbt_new(TAG_STRING, name); free(n->str); n->str = xstrdup(s); return nbt_add(c, n);
}

/* ---- writing ---- */
static void w8(Buf *b, uint8_t v) { buf_push(b, &v, 1); }
static void w16(Buf *b, uint16_t v) { uint8_t t[2] = {(uint8_t)(v >> 8), (uint8_t)v}; buf_push(b, t, 2); }
static void w32(Buf *b, uint32_t v) { uint8_t t[4] = {(uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v}; buf_push(b, t, 4); }
static void w64(Buf *b, uint64_t v) { w32(b, (uint32_t)(v >> 32)); w32(b, (uint32_t)v); }
/* DataOutputStream.writeUTF. Vanilla throws UTFDataFormatException above 65535 encoded bytes (the save fails); a
 * silently wrapped length would corrupt the whole stream instead, so over-long strings are cut at a character
 * boundary. */
static void wstr(Buf *b, const char *s) {
    if (!s || !*s) { w16(b, 0); return; }
    size_t n = nbt_utf8_to_mutf8(s, NULL);
    uint8_t *m = xmalloc(n + 1);
    nbt_utf8_to_mutf8(s, m);
    if (n > 65535) {
        n = 65535;
        while (n > 0 && (m[n] & 0xC0) == 0x80) n--;   /* m[n] is the first byte dropped: back up to a lead byte */
    }
    w16(b, (uint16_t)n);
    if (n) buf_push(b, m, n);
    free(m);
}

static void write_payload(Buf *b, const Nbt *t) {
    switch (t->type) {
    case TAG_BYTE: w8(b, (uint8_t)t->v.i); break;
    case TAG_SHORT: w16(b, (uint16_t)t->v.i); break;
    case TAG_INT: w32(b, (uint32_t)t->v.i); break;
    case TAG_LONG: w64(b, (uint64_t)t->v.i); break;
    case TAG_FLOAT: { float f = (float)t->v.d; uint32_t u; memcpy(&u, &f, 4); w32(b, u); break; }
    case TAG_DOUBLE: { uint64_t u; memcpy(&u, &t->v.d, 8); w64(b, u); break; }
    case TAG_BYTE_ARRAY: w32(b, (uint32_t)t->count); if (t->count) buf_push(b, t->bytes, (size_t)t->count); break;
    case TAG_STRING: wstr(b, t->str); break;
    case TAG_INT_ARRAY: w32(b, (uint32_t)t->count); for (int i = 0; i < t->count; i++) w32(b, (uint32_t)t->ints[i]); break;
    case TAG_LONG_ARRAY: w32(b, (uint32_t)t->count); for (int i = 0; i < t->count; i++) w64(b, (uint64_t)t->longs[i]); break;
    case TAG_LIST:
        w8(b, (uint8_t)(t->count ? t->list_type : TAG_END));
        w32(b, (uint32_t)t->count);
        for (int i = 0; i < t->count; i++) write_payload(b, t->children[i]);
        break;
    case TAG_COMPOUND:
        for (int i = 0; i < t->count; i++) {
            w8(b, (uint8_t)t->children[i]->type);
            wstr(b, t->children[i]->name);
            write_payload(b, t->children[i]);
        }
        w8(b, 0);
        break;
    default: break;
    }
}

uint8_t *nbt_serialize(const Nbt *root, size_t *len) {
    Buf b = {0};
    w8(&b, (uint8_t)root->type);
    wstr(&b, root->name ? root->name : "");
    write_payload(&b, root);
    *len = b.len;
    return b.data;
}

int nbt_save_gzip(const char *path, const Nbt *root) {
    size_t n, zn;
    uint8_t *raw = nbt_serialize(root, &n);
    uint8_t *z = gzip_compress(raw, n, &zn);
    free(raw);
    int ok = file_write(path, z, zn);
    free(z);
    return ok;
}
