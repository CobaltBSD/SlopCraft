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
        /* Every element takes at least its type's smallest payload, so a count the bytes left cannot hold is a
         * truncated or malformed list: refused before the child array is allocated (a 13-byte file saying 16M
         * compounds would otherwise cost 128 MB first). A list of TAG_End with elements, or of an unknown type,
         * fails on its first element anyway, so it is refused here too. Nothing a whole file holds changes. */
        if (n > 0) {
            static const unsigned char MIN_PAYLOAD[13] = {0, 1, 2, 4, 8, 4, 8, 4, 2, 5, 1, 4, 4};
            size_t min = t->list_type < 13 ? MIN_PAYLOAD[t->list_type] : 0;
            if (r->err || min == 0 || (size_t)n > (r->len - r->pos) / min) { r->err = 1; break; }
        }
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

int nbt_has(const Nbt *c, const char *name) { return c && nbt_get(c, name) != NULL; }
float nbt_float(const Nbt *c, const char *name, float def) { return (float)nbt_double(c, name, def); }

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

/* ---- copy, equals, removeTag ---- */
Nbt *nbt_clone(const Nbt *t) {
    if (!t) return NULL;
    Nbt *c = xcalloc(1, sizeof *c);
    c->type = t->type;
    c->name = t->name ? xstrdup(t->name) : NULL;
    c->v = t->v;
    c->str = t->str ? xstrdup(t->str) : NULL;
    c->count = t->count;
    c->list_type = t->list_type;
    if (t->bytes) { c->bytes = xmalloc((size_t)t->count + 1); memcpy(c->bytes, t->bytes, (size_t)t->count); }
    if (t->ints) { c->ints = xmalloc(sizeof(int32_t) * ((size_t)t->count + 1)); memcpy(c->ints, t->ints, sizeof(int32_t) * (size_t)t->count); }
    if (t->longs) { c->longs = xmalloc(sizeof(int64_t) * ((size_t)t->count + 1)); memcpy(c->longs, t->longs, sizeof(int64_t) * (size_t)t->count); }
    if (t->children && t->count > 0) {
        c->children = xmalloc(sizeof(Nbt *) * (size_t)t->count);
        for (int i = 0; i < t->count; i++) c->children[i] = nbt_clone(t->children[i]);
    }
    return c;
}

/* a float tag compares as the float it is saved as (NBTTagFloat.equals), whatever double it was set from */
int nbt_equal(const Nbt *a, const Nbt *b) {
    if (a == b) return 1;
    if (!a || !b || a->type != b->type) return 0;
    switch (a->type) {
    case TAG_END: return 1;
    case TAG_BYTE: case TAG_SHORT: case TAG_INT: case TAG_LONG: return a->v.i == b->v.i;
    case TAG_FLOAT: return (float)a->v.d == (float)b->v.d;
    case TAG_DOUBLE: return a->v.d == b->v.d;
    case TAG_STRING: return !strcmp(a->str ? a->str : "", b->str ? b->str : "");
    case TAG_BYTE_ARRAY: return a->count == b->count && (!a->count || !memcmp(a->bytes, b->bytes, (size_t)a->count));
    case TAG_INT_ARRAY: return a->count == b->count && (!a->count || !memcmp(a->ints, b->ints, sizeof(int32_t) * (size_t)a->count));
    case TAG_LONG_ARRAY: return a->count == b->count && (!a->count || !memcmp(a->longs, b->longs, sizeof(int64_t) * (size_t)a->count));
    case TAG_LIST:
        if (a->count != b->count || (a->count && a->list_type != b->list_type)) return 0;
        for (int i = 0; i < a->count; i++) if (!nbt_equal(a->children[i], b->children[i])) return 0;
        return 1;
    case TAG_COMPOUND:
        if (a->count != b->count) return 0;
        for (int i = 0; i < a->count; i++) {
            const Nbt *ca = a->children[i];
            if (!ca->name || !nbt_equal(ca, nbt_get(b, ca->name))) return 0;
        }
        return 1;
    }
    return 0;
}

void nbt_remove(Nbt *c, const char *name) {
    if (!c || c->type != TAG_COMPOUND) return;
    for (int i = 0; i < c->count; i++) {
        if (!c->children[i]->name || strcmp(c->children[i]->name, name)) continue;
        nbt_free(c->children[i]);
        memmove(c->children + i, c->children + i + 1, sizeof(Nbt *) * (size_t)(c->count - i - 1));
        c->count--;
        return;
    }
}

/* ---- java.util.HashMap iteration order (NBTTagCompound.tagMap) ---- */
/* String.hashCode over the UTF-16 code units of a UTF-8 string */
int32_t java_string_hash(const char *s) {
    uint32_t h = 0;
    const unsigned char *p = (const unsigned char *)(s ? s : "");
    while (*p) {
        uint32_t cp;
        if (*p < 0x80) cp = *p++;
        else if ((*p & 0xE0) == 0xC0 && p[1]) { cp = ((uint32_t)(p[0] & 0x1F) << 6) | (p[1] & 0x3F); p += 2; }
        else if ((*p & 0xF0) == 0xE0 && p[1] && p[2]) {
            cp = ((uint32_t)(p[0] & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
            p += 3;
        } else if ((*p & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) {
            cp = ((uint32_t)(p[0] & 0x07) << 18) | ((uint32_t)(p[1] & 0x3F) << 12) | ((uint32_t)(p[2] & 0x3F) << 6) | (p[3] & 0x3F);
            p += 4;
        } else cp = *p++;
        if (cp >= 0x10000) {
            uint32_t v = cp - 0x10000;
            h = h * 31u + (0xD800u + (v >> 10));
            h = h * 31u + (0xDC00u + (v & 0x3FF));
        } else {
            h = h * 31u + cp;
        }
    }
    return (int32_t)h;
}

/* ConcurrentHashMap (Java 8) iteration order: the table is replayed node for node, because unlike HashMap's resize,
 * ConcurrentHashMap.transfer does not keep a bin's order - everything before the bin's "lastRun" (the tail whose
 * nodes all go to one half) is pushed onto the front of its new bin, reversed. Table creation and growth follow
 * initTable (16, or what tryPresize asked for), tryPresize (tableSizeFor(1.5 * size + 1), and Java 8's loop that
 * doubles once more after creating the table), addCount (grow when the count reaches sizeCtl = 0.75 * n) and
 * treeifyBin (a bin that already held 8 nodes doubles a table smaller than 64, or becomes a TreeBin, into which
 * putTreeVal links new nodes at the front; transfer splits a TreeBin in order and keeps a half over 6 a tree). */
typedef struct { int *next; int *head; char *tree; int n; int sc; } Chm;

static int chm_size_for(int c) {
    unsigned n = (unsigned)c - 1u;
    n |= n >> 1; n |= n >> 2; n |= n >> 4; n |= n >> 8; n |= n >> 16;
    return (int)n + 1 > (1 << 30) ? (1 << 30) : (int)n + 1;
}

static void chm_alloc(Chm *m, int n) {
    free(m->head); free(m->tree);
    m->head = xmalloc(sizeof(int) * (size_t)n);
    m->tree = xcalloc((size_t)n, 1);
    for (int i = 0; i < n; i++) m->head[i] = -1;
    m->n = n;
}

static void chm_transfer(Chm *m, const uint32_t *h) {
    int n = m->n;
    int *oh = m->head;
    char *ot = m->tree;
    m->head = NULL; m->tree = NULL;
    chm_alloc(m, n << 1);
    for (int i = 0; i < n; i++) {
        int f = oh[i];
        if (f < 0) continue;
        if (ot[i]) {
            /* TreeBin: lo and hi lists built in order */
            int lo = -1, lt = -1, hi = -1, ht = -1, lc = 0, hc = 0;
            for (int p = f; p >= 0;) {
                int nx = m->next[p];
                m->next[p] = -1;
                if ((h[p] & (uint32_t)n) == 0) { if (lt < 0) lo = p; else m->next[lt] = p; lt = p; lc++; }
                else { if (ht < 0) hi = p; else m->next[ht] = p; ht = p; hc++; }
                p = nx;
            }
            m->head[i] = lo; m->tree[i] = lc > 6;
            m->head[i + n] = hi; m->tree[i + n] = hc > 6;
            continue;
        }
        int run_bit = (int)(h[f] & (uint32_t)n), last_run = f;
        for (int p = m->next[f]; p >= 0; p = m->next[p]) {
            int b = (int)(h[p] & (uint32_t)n);
            if (b != run_bit) { run_bit = b; last_run = p; }
        }
        int ln = -1, hn = -1;
        if (run_bit == 0) ln = last_run; else hn = last_run;
        for (int p = f; p != last_run;) {
            int nx = m->next[p];
            if ((h[p] & (uint32_t)n) == 0) { m->next[p] = ln; ln = p; }
            else { m->next[p] = hn; hn = p; }
            p = nx;
        }
        m->head[i] = ln;
        m->head[i + n] = hn;
    }
    free(oh); free(ot);
    m->sc = (n << 1) - (n >> 1);
}

static void chm_presize(Chm *m, const uint32_t *h, int size) {
    int c = size >= (1 << 29) ? (1 << 30) : chm_size_for(size + (size >> 1) + 1);
    for (;;) {
        if (!m->n) {
            int n = m->sc > c ? m->sc : c;
            chm_alloc(m, n);
            m->sc = n - (n >> 2);
        } else if (c <= m->sc || m->n >= (1 << 30)) {
            break;
        } else {
            chm_transfer(m, h);
        }
    }
}

void java_chm_order(const int32_t *hash, int n, int put_all, int *perm) {
    if (n <= 0) return;
    uint32_t *h = xmalloc(sizeof(uint32_t) * (size_t)n);
    for (int i = 0; i < n; i++) h[i] = ((uint32_t)hash[i] ^ ((uint32_t)hash[i] >> 16)) & 0x7fffffffu;
    Chm m = {0};
    m.next = xmalloc(sizeof(int) * (size_t)n);
    if (put_all >= 0) chm_presize(&m, h, put_all);
    int count = 0;
    for (int i = 0; i < n; i++) {
        if (!m.n) { int t = m.sc > 0 ? m.sc : 16; chm_alloc(&m, t); m.sc = t - (t >> 2); }
        int b = (int)(h[i] & (uint32_t)(m.n - 1));
        m.next[i] = -1;
        int bin_count = 0;
        if (m.head[b] < 0) {
            m.head[b] = i;
        } else if (m.tree[b]) {
            m.next[i] = m.head[b];          /* putTreeVal: first = new TreeNode(..., first, ...) */
            m.head[b] = i;
            bin_count = 2;
        } else {
            int p = m.head[b];
            bin_count = 1;
            while (m.next[p] >= 0) { p = m.next[p]; bin_count++; }
            m.next[p] = i;
        }
        if (bin_count >= 8) {
            if (m.n < 64) chm_presize(&m, h, m.n << 1);
            else m.tree[b] = 1;
        }
        count++;
        while (count >= m.sc && m.n < (1 << 30)) chm_transfer(&m, h);
    }
    int k = 0;
    for (int b = 0; b < m.n; b++)
        for (int p = m.head[b]; p >= 0; p = m.next[p]) perm[k++] = p;
    free(m.head); free(m.tree); free(m.next); free(h);
}

/* ---- java.util.HashMap with its tree bins (Java 8) ----
 * A bin that reaches TREEIFY_THRESHOLD (8) nodes in a table of at least MIN_TREEIFY_CAPACITY (64) becomes a red-black
 * tree of TreeNodes. Iteration still walks the bin's next links, but a tree bin's order is not insertion order:
 * treeify and every putTreeVal move the tree's root to the front of the bin (moveRootToFront), and putTreeVal links
 * a new node in right after its parent. The order is replayed here node for node: putVal, treeifyBin, treeify,
 * putTreeVal, balanceInsertion with its rotations, and resize's split (a half of 6 or fewer untreeifies, a half that
 * shares the bin treeifies again, a half that kept every node keeps its tree). The tree is ordered by the spread hash
 * as an int, then by String.compareTo for equal hashes (keys given), then by tieBreakOrder, whose
 * System.identityHashCode is not reproducible - insertion order stands in for it. */
typedef struct { int next, prev, left, right, parent; char red; } HNode;
typedef struct { int cap; int *tab; char *tree; HNode *nd; const int32_t *h; const char *const *keys; } HSim;

/* String.compareTo over the UTF-16 code units of two UTF-8 strings */
static int utf16_next(const unsigned char **p, uint32_t *pending) {
    if (*pending) { int u = (int)*pending; *pending = 0; return u; }
    const unsigned char *s = *p;
    if (!*s) return -1;
    uint32_t cp;
    if (*s < 0x80) cp = *s++;
    else if ((*s & 0xE0) == 0xC0 && s[1]) { cp = ((uint32_t)(s[0] & 0x1F) << 6) | (s[1] & 0x3F); s += 2; }
    else if ((*s & 0xF0) == 0xE0 && s[1] && s[2]) { cp = ((uint32_t)(s[0] & 0x0F) << 12) | ((uint32_t)(s[1] & 0x3F) << 6) | (s[2] & 0x3F); s += 3; }
    else if ((*s & 0xF8) == 0xF0 && s[1] && s[2] && s[3]) {
        cp = ((uint32_t)(s[0] & 0x07) << 18) | ((uint32_t)(s[1] & 0x3F) << 12) | ((uint32_t)(s[2] & 0x3F) << 6) | (s[3] & 0x3F);
        s += 4;
    } else cp = *s++;
    *p = s;
    if (cp >= 0x10000) { uint32_t v = cp - 0x10000; *pending = 0xDC00u + (v & 0x3FF); return (int)(0xD800u + (v >> 10)); }
    return (int)cp;
}

static int java_string_compare(const char *a, const char *b) {
    const unsigned char *pa = (const unsigned char *)a, *pb = (const unsigned char *)b;
    uint32_t qa = 0, qb = 0;
    for (;;) {
        int ca = utf16_next(&pa, &qa), cb = utf16_next(&pb, &qb);
        if (ca < 0 || cb < 0) return ca < 0 && cb < 0 ? 0 : ca < 0 ? -1 : 1;   /* the shorter one first */
        if (ca != cb) return ca - cb;
    }
}

/* the dir of treeify / putTreeVal for inserting key x below key p */
static int hs_dir(const HSim *m, int x, int p) {
    if (m->h[p] > m->h[x]) return -1;
    if (m->h[p] < m->h[x]) return 1;
    int d = m->keys ? java_string_compare(m->keys[x], m->keys[p]) : 0;
    if (d) return d;
    return x <= p ? -1 : 1;   /* tieBreakOrder */
}

static int hs_rotate_left(HSim *m, int root, int p) {
    HNode *n = m->nd;
    int r = n[p].right, pp, rl;
    if (p >= 0 && r >= 0) {
        if ((rl = n[p].right = n[r].left) >= 0) n[rl].parent = p;
        if ((pp = n[r].parent = n[p].parent) < 0) { root = r; n[r].red = 0; }
        else if (n[pp].left == p) n[pp].left = r;
        else n[pp].right = r;
        n[r].left = p;
        n[p].parent = r;
    }
    return root;
}

static int hs_rotate_right(HSim *m, int root, int p) {
    HNode *n = m->nd;
    int l = n[p].left, pp, lr;
    if (p >= 0 && l >= 0) {
        if ((lr = n[p].left = n[l].right) >= 0) n[lr].parent = p;
        if ((pp = n[l].parent = n[p].parent) < 0) { root = l; n[l].red = 0; }
        else if (n[pp].right == p) n[pp].right = l;
        else n[pp].left = l;
        n[l].right = p;
        n[p].parent = l;
    }
    return root;
}

static int hs_balance_insertion(HSim *m, int root, int x) {
    HNode *n = m->nd;
    n[x].red = 1;
    for (;;) {
        int xp = n[x].parent, xpp, xppl, xppr;
        if (xp < 0) { n[x].red = 0; return x; }
        if (!n[xp].red || (xpp = n[xp].parent) < 0) return root;
        if (xp == (xppl = n[xpp].left)) {
            if ((xppr = n[xpp].right) >= 0 && n[xppr].red) {
                n[xppr].red = 0; n[xp].red = 0; n[xpp].red = 1;
                x = xpp;
            } else {
                if (x == n[xp].right) {
                    root = hs_rotate_left(m, root, x = xp);
                    xpp = (xp = n[x].parent) < 0 ? -1 : n[xp].parent;
                }
                if (xp >= 0) {
                    n[xp].red = 0;
                    if (xpp >= 0) { n[xpp].red = 1; root = hs_rotate_right(m, root, xpp); }
                }
            }
        } else {
            if (xppl >= 0 && n[xppl].red) {
                n[xppl].red = 0; n[xp].red = 0; n[xpp].red = 1;
                x = xpp;
            } else {
                if (x == n[xp].left) {
                    root = hs_rotate_right(m, root, x = xp);
                    xpp = (xp = n[x].parent) < 0 ? -1 : n[xp].parent;
                }
                if (xp >= 0) {
                    n[xp].red = 0;
                    if (xpp >= 0) { n[xpp].red = 1; root = hs_rotate_left(m, root, xpp); }
                }
            }
        }
    }
}

static void hs_move_root_to_front(HSim *m, int root) {
    HNode *n = m->nd;
    int index = (m->cap - 1) & m->h[root];
    int first = m->tab[index];
    if (root == first) return;
    m->tab[index] = root;
    int rp = n[root].prev, rn = n[root].next;
    if (rn >= 0) n[rn].prev = rp;
    if (rp >= 0) n[rp].next = rn;
    if (first >= 0) n[first].prev = root;
    n[root].next = first;
    n[root].prev = -1;
}

/* TreeNode.treeify over the bin that starts at head */
static void hs_treeify(HSim *m, int head) {
    HNode *n = m->nd;
    int root = -1;
    for (int x = head, next; x >= 0; x = next) {
        next = n[x].next;
        n[x].left = n[x].right = -1;
        if (root < 0) { n[x].parent = -1; n[x].red = 0; root = x; continue; }
        for (int p = root;;) {
            int dir = hs_dir(m, x, p), xp = p;
            if ((p = dir <= 0 ? n[p].left : n[p].right) < 0) {
                n[x].parent = xp;
                if (dir <= 0) n[xp].left = x; else n[xp].right = x;
                root = hs_balance_insertion(m, root, x);
                break;
            }
        }
    }
    hs_move_root_to_front(m, root);
}

/* TreeNode.putTreeVal of a new key (the first node of a tree bin is its root) */
static void hs_put_tree(HSim *m, int b, int x) {
    HNode *n = m->nd;
    int root = m->tab[b];
    while (n[root].parent >= 0) root = n[root].parent;
    for (int p = root;;) {
        int dir = hs_dir(m, x, p), xp = p;
        if ((p = dir <= 0 ? n[p].left : n[p].right) < 0) {
            int xpn = n[xp].next;
            n[x].next = xpn;
            n[x].left = n[x].right = -1;
            if (dir <= 0) n[xp].left = x; else n[xp].right = x;
            n[xp].next = x;
            n[x].parent = n[x].prev = xp;
            if (xpn >= 0) n[xpn].prev = x;
            hs_move_root_to_front(m, hs_balance_insertion(m, root, x));
            return;
        }
    }
}

/* HashMap.resize: double the table; a list splits stably, a tree bin as TreeNode.split */
static void hs_resize(HSim *m) {
    int old = m->cap, cap = old << 1;
    int *otab = m->tab;
    char *otree = m->tree;
    m->tab = xmalloc(sizeof(int) * (size_t)cap);
    m->tree = xcalloc((size_t)cap, 1);
    for (int i = 0; i < cap; i++) m->tab[i] = -1;
    m->cap = cap;
    HNode *n = m->nd;
    for (int j = 0; j < old; j++) {
        int e = otab[j];
        if (e < 0) continue;
        int lo = -1, lt = -1, hi = -1, ht = -1, lc = 0, hc = 0;
        for (int p = e, nx; p >= 0; p = nx) {
            nx = n[p].next;
            n[p].next = -1;
            if ((m->h[p] & old) == 0) { n[p].prev = lt; if (lt < 0) lo = p; else n[lt].next = p; lt = p; lc++; }
            else { n[p].prev = ht; if (ht < 0) hi = p; else n[ht].next = p; ht = p; hc++; }
        }
        m->tab[j] = lo;
        m->tab[j + old] = hi;
        if (!otree[j]) continue;
        if (lo >= 0 && lc > 6) { m->tree[j] = 1; if (hi >= 0) hs_treeify(m, lo); }       /* UNTREEIFY_THRESHOLD */
        if (hi >= 0 && hc > 6) { m->tree[j + old] = 1; if (lo >= 0) hs_treeify(m, hi); }
    }
    free(otab);
    free(otree);
}

void java_hashmap_order_keys(const int32_t *hash, const char *const *keys, int n, int *perm) {
    if (n <= 0) return;
    int32_t *spread = xmalloc(sizeof(int32_t) * (size_t)n);
    for (int i = 0; i < n; i++) spread[i] = (int32_t)((uint32_t)hash[i] ^ ((uint32_t)hash[i] >> 16));
    /* the table size alone decides the order unless a bin is ever treeified: find out first */
    int cap = 16, thr = 12, trees = 0;
    int *cnt = xcalloc((size_t)cap, sizeof(int));
    for (int i = 0; i < n && !trees; i++) {
        int b = (int)((uint32_t)spread[i] & (uint32_t)(cap - 1));
        int before = cnt[b]++;
        int grow = 0;
        /* putVal: a bin that already held 8 nodes -> treeifyBin, which resizes while the table is below 64 */
        if (before >= 8) { if (cap < 64) { cap <<= 1; thr = cap / 4 * 3; grow = 1; } else trees = 1; }
        if (i + 1 > thr) { cap <<= 1; thr = cap / 4 * 3; grow = 1; }   /* ++size > threshold */
        if (grow) {
            free(cnt);
            cnt = xcalloc((size_t)cap, sizeof(int));
            for (int k = 0; k <= i; k++) cnt[(uint32_t)spread[k] & (uint32_t)(cap - 1)]++;
        }
    }
    free(cnt);
    if (!trees) {
        /* every bin keeps insertion order (resize splits bins stably): a counting sort by bucket */
        int *start = xcalloc((size_t)cap + 1, sizeof(int));
        for (int i = 0; i < n; i++) start[((uint32_t)spread[i] & (uint32_t)(cap - 1)) + 1]++;
        for (int b = 0; b < cap; b++) start[b + 1] += start[b];
        for (int i = 0; i < n; i++) perm[start[(uint32_t)spread[i] & (uint32_t)(cap - 1)]++] = i;
        free(start);
        free(spread);
        return;
    }
    HSim m = {16, NULL, NULL, NULL, spread, keys};
    m.tab = xmalloc(sizeof(int) * 16);
    m.tree = xcalloc(16, 1);
    m.nd = xmalloc(sizeof(HNode) * (size_t)n);
    for (int i = 0; i < 16; i++) m.tab[i] = -1;
    thr = 12;
    for (int i = 0; i < n; i++) {
        HNode *x = &m.nd[i];
        x->next = x->prev = x->left = x->right = x->parent = -1;
        x->red = 0;
        int b = (int)((uint32_t)spread[i] & (uint32_t)(m.cap - 1));
        if (m.tab[b] < 0) m.tab[b] = i;
        else if (m.tree[b]) hs_put_tree(&m, b, i);
        else {
            int p = m.tab[b], bin_count = 0;
            while (m.nd[p].next >= 0) { p = m.nd[p].next; bin_count++; }
            m.nd[p].next = i;
            m.nd[i].prev = p;
            if (bin_count >= 7) {                                /* TREEIFY_THRESHOLD - 1: treeifyBin */
                if (m.cap < 64) { hs_resize(&m); thr = m.cap / 4 * 3; }
                else { m.tree[b] = 1; hs_treeify(&m, m.tab[b]); }
            }
        }
        if (i + 1 > thr) { hs_resize(&m); thr = m.cap / 4 * 3; }
    }
    int k = 0;
    for (int b = 0; b < m.cap; b++)
        for (int p = m.tab[b]; p >= 0; p = m.nd[p].next) perm[k++] = p;
    free(m.tab); free(m.tree); free(m.nd); free(spread);
}

/* Iteration order of a HashMap (default capacity 16, load factor 0.75) after inserting n distinct keys with the given
 * hashCode()s in index order: writes the indices in iteration order to perm (java_hashmap_order_keys without the
 * keys: equal hashes in a tree bin fall to insertion order) */
void java_hashmap_order(const int32_t *hash, int n, int *perm) { java_hashmap_order_keys(hash, NULL, n, perm); }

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
    if (nbt_presize()) {
        /* plain ASCII (every name a chunk has, nearly every value) is its own modified UTF-8: no copy to make */
        size_t a = 0;
        while (s[a] && !((unsigned char)s[a] & 0x80)) a++;
        if (!s[a] && a <= 65535) {
            w16(b, (uint16_t)a);
            buf_push(b, s, a);
            return;
        }
    }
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
    case TAG_COMPOUND: {
        /* NBTTagCompound.write iterates its HashMap: the children (in insertion order here) come out in the map's
         * bucket order. A compound read from a file vanilla wrote is already in that order and stays unchanged. */
        int n = t->count, stack_perm[32];
        int32_t stack_hash[32];
        int *perm = n <= 32 ? stack_perm : xmalloc(sizeof(int) * (size_t)n);
        int32_t *hash = n <= 32 ? stack_hash : xmalloc(sizeof(int32_t) * (size_t)n);
        for (int i = 0; i < n; i++) hash[i] = java_string_hash(t->children[i]->name);
        if (n > 8) {   /* a tree bin needs nine keys in one bucket: only then do the names matter */
            const char **keys = xmalloc(sizeof(char *) * (size_t)n);
            for (int i = 0; i < n; i++) keys[i] = t->children[i]->name ? t->children[i]->name : "";
            java_hashmap_order_keys(hash, keys, n, perm);
            free(keys);
        } else if (n > 1) java_hashmap_order(hash, n, perm);
        else if (n == 1) perm[0] = 0;
        for (int i = 0; i < n; i++) {
            const Nbt *c = t->children[perm[i]];
            w8(b, (uint8_t)c->type);
            wstr(b, c->name);
            write_payload(b, c);
        }
        w8(b, 0);
        if (perm != stack_perm) free(perm);
        if (hash != stack_hash) free(hash);
        break;
    }
    default: break;
    }
}

/* what wstr and write_payload write, in bytes (at least that: an over-long string is counted uncut) */
static size_t str_size(const char *s) { return 2 + (s && *s ? nbt_utf8_to_mutf8(s, NULL) : 0); }
static size_t payload_size(const Nbt *t) {
    size_t n = 0;
    switch (t->type) {
    case TAG_BYTE: return 1;
    case TAG_SHORT: return 2;
    case TAG_INT: case TAG_FLOAT: return 4;
    case TAG_LONG: case TAG_DOUBLE: return 8;
    case TAG_BYTE_ARRAY: return 4 + (size_t)(t->count > 0 ? t->count : 0);
    case TAG_STRING: return str_size(t->str);
    case TAG_INT_ARRAY: return 4 + 4 * (size_t)(t->count > 0 ? t->count : 0);
    case TAG_LONG_ARRAY: return 4 + 8 * (size_t)(t->count > 0 ? t->count : 0);
    case TAG_LIST:
        n = 5;
        for (int i = 0; i < t->count; i++) n += payload_size(t->children[i]);
        return n;
    case TAG_COMPOUND:
        n = 1;
        for (int i = 0; i < t->count; i++) n += 1 + str_size(t->children[i]->name) + payload_size(t->children[i]);
        return n;
    default: return 0;
    }
}

/* SC_PRESIZE=0: the buffer grows from 256 bytes by doubling as it is written (a 60-100 KB chunk is nine reallocs and
 * their copies, each a trip through the process heap's lock), and every string is copied once to be measured; the
 * same bytes either way. Read once. */
int nbt_presize(void) {
    static int v = -1;   /* (two threads racing on the first call store the same value) */
    if (v < 0) {
        const char *e = getenv("SC_PRESIZE");
        v = !(e && *e && atoi(e) == 0);
    }
    return v;
}

uint8_t *nbt_serialize(const Nbt *root, size_t *len) {
    Buf b = {0};
    if (nbt_presize()) {
        /* the whole size first (a walk of the tree, no bytes copied), then one allocation of exactly that */
        size_t need = 1 + str_size(root->name ? root->name : "") + payload_size(root);
        b.data = xmalloc(need);
        b.cap = need;
    }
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
