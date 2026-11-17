/* datafix.c - net.minecraft.util.datafix: DataFixer, DataFixesManager.createFixer (every fix of fixes/ and every
 * walker of walkers/ plus the registerFixes* / registerWalker methods of the entity, tile entity, item, chunk, level,
 * player and structure template classes it calls), and the Gson / ITextComponent.Serializer subset SignStrictJSON and
 * BookPagesStrictJSON need (a port of Gson 2.8.0's lenient JsonReader, the component and Style deserializers, and
 * componentToJson through an HTML-safe JsonWriter).
 *
 * NBT is handled with NBTTagCompound's semantics: getString / getInteger / getCompoundTag / getTagList return ""/0/a
 * detached empty tag when the key is missing or of another type (the helpers below return NULL for "detached" and
 * each fix attaches a fresh tag exactly where the Java calls setTag), numeric getters convert between the primitive
 * types like NBTPrimitive, NBTTagList.appendTag rejects a tag of another type than the list's.
 *
 * Exceptions: vanilla catches JsonParseException inside the strict JSON fixes; any other exception thrown by a fix
 * (UUID.fromString, an ArrayIndexOutOfBounds in ShulkerBoxItemColor, UnsupportedOperation / ClassCast /
 * IllegalState from Gson's JsonElement accessors) leaves DataFixer.process, and the loader's catch drops the data.
 * Here such a case sets g_failed and datafix_process returns 0 so the caller can do the same. */
#include "datafix.h"
#include "mathx.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int g_failed;          /* an exception vanilla does not catch inside the fixer was "thrown" */
static JRandom g_rand;        /* ZombieProfToType.RANDOM */
static int g_rand_seeded;

void datafix_seed_random(int64_t seed) { jr_seed(&g_rand, seed); g_rand_seeded = 1; }

/* ================================================================== NBTTagCompound / NBTTagList accessors */
static int is_num(const Nbt *t) { return t && t->type >= TAG_BYTE && t->type <= TAG_DOUBLE; }

/* hasKey(key, type): 99 = any numeric type, -1 = any type */
static int has_key(const Nbt *c, const char *k, int type) {
    const Nbt *t = nbt_get(c, k);
    if (!t) return 0;
    if (type == 99) return is_num(t);
    return type < 0 || (int)t->type == type;
}

/* MathHelper.floor: (int) cast (saturating, NaN -> 0), one less below */
static int32_t mh_floor(double d) {
    int32_t i;
    if (d != d) i = 0;
    else if (d >= 2147483647.0) i = INT32_MAX;
    else if (d <= -2147483648.0) i = INT32_MIN;
    else i = (int32_t)d;
    return d < (double)i ? i - 1 : i;
}
/* NBTPrimitive.getInt / getShort / getByte / getFloat */
static int32_t prim_int(const Nbt *t) {
    if (t->type == TAG_FLOAT || t->type == TAG_DOUBLE) return mh_floor(t->v.d);
    return (int32_t)(uint32_t)(uint64_t)t->v.i;
}
static int16_t prim_short(const Nbt *t) { return (int16_t)(uint16_t)((uint32_t)prim_int(t) & 0xFFFFu); }
static int8_t prim_byte(const Nbt *t) { return (int8_t)(uint8_t)((uint32_t)prim_int(t) & 0xFFu); }
static float prim_float(const Nbt *t) { return t->type == TAG_FLOAT || t->type == TAG_DOUBLE ? (float)t->v.d : (float)t->v.i; }

static int32_t get_int(const Nbt *c, const char *k) { const Nbt *t = nbt_get(c, k); return is_num(t) ? prim_int(t) : 0; }
static int16_t get_short(const Nbt *c, const char *k) { const Nbt *t = nbt_get(c, k); return is_num(t) ? prim_short(t) : 0; }
static int8_t get_byte(const Nbt *c, const char *k) { const Nbt *t = nbt_get(c, k); return is_num(t) ? prim_byte(t) : 0; }
static float get_float(const Nbt *c, const char *k) { const Nbt *t = nbt_get(c, k); return is_num(t) ? prim_float(t) : 0.0f; }
static int get_bool(const Nbt *c, const char *k) { return get_byte(c, k) != 0; }
static const char *get_string(const Nbt *c, const char *k) { const Nbt *t = nbt_get(c, k); return t && t->type == TAG_STRING && t->str ? t->str : ""; }

/* getCompoundTag / getTagList: NULL stands for the detached empty tag Java returns */
static Nbt *get_compound(const Nbt *c, const char *k) { Nbt *t = nbt_get(c, k); return t && t->type == TAG_COMPOUND ? t : NULL; }
static Nbt *get_list(const Nbt *c, const char *k, int type) {
    Nbt *t = nbt_get(c, k);
    if (!t || t->type != TAG_LIST) return NULL;
    return t->count > 0 && (int)t->list_type != type ? NULL : t;
}
static int list_count(const Nbt *l) { return l ? l->count : 0; }
/* NBTTagList.getCompoundTagAt: NULL when out of range or not a compound */
static Nbt *list_compound_at(const Nbt *l, int i) {
    return l && i >= 0 && i < l->count && l->children[i]->type == TAG_COMPOUND ? l->children[i] : NULL;
}
static float list_float_at(const Nbt *l, int i) {
    return l && i >= 0 && i < l->count && l->children[i]->type == TAG_FLOAT ? (float)l->children[i]->v.d : 0.0f;
}

static Nbt **key_slot(Nbt *c, const char *k) {
    for (int i = 0; c && i < c->count; i++) if (c->children[i]->name && !strcmp(c->children[i]->name, k)) return &c->children[i];
    return NULL;
}
static Nbt *detach_key(Nbt *c, const char *k) {
    for (int i = 0; c && i < c->count; i++) {
        Nbt *t = c->children[i];
        if (t->name && !strcmp(t->name, k)) {
            memmove(c->children + i, c->children + i + 1, sizeof(Nbt *) * (size_t)(c->count - i - 1));
            c->count--;
            return t;
        }
    }
    return NULL;
}
static void remove_key(Nbt *c, const char *k) { nbt_free(detach_key(c, k)); }

/* setTag(key, node): node replaces whatever key held (a no-op when node is already that child) */
static void set_tag(Nbt *c, const char *k, Nbt *node) {
    if (nbt_get(c, k) == node) return;
    free(node->name);
    node->name = xstrdup(k);
    nbt_add(c, node);
}
static void set_int(Nbt *c, const char *k, int32_t v) { nbt_set_int(c, TAG_INT, k, v); }
static void set_short(Nbt *c, const char *k, int v) { nbt_set_int(c, TAG_SHORT, k, (int16_t)v); }
static void set_byte(Nbt *c, const char *k, int v) { nbt_set_int(c, TAG_BYTE, k, (int8_t)v); }
static void set_float(Nbt *c, const char *k, float v) { nbt_set_double(c, TAG_FLOAT, k, (double)v); }
static void set_long(Nbt *c, const char *k, int64_t v) { nbt_set_int(c, TAG_LONG, k, v); }

/* NBTTagList.appendTag: an empty list takes the tag's type, a mismatching tag is refused */
static void list_append(Nbt *l, Nbt *child) {
    if (l->list_type == TAG_END) l->list_type = child->type;
    else if (l->list_type != child->type) {
        log_warn("Adding mismatching tag types to tag list");
        nbt_free(child);
        return;
    }
    nbt_add(l, child);
}
static Nbt *float_tag(float f) { Nbt *t = nbt_new(TAG_FLOAT, NULL); t->v.d = (double)f; return t; }

static Nbt *clone_tag(const Nbt *t) {
    Nbt *c = xcalloc(1, sizeof *c);
    *c = *t;
    c->name = t->name ? xstrdup(t->name) : NULL;
    c->str = t->str ? xstrdup(t->str) : NULL;
    c->children = NULL;
    if (t->bytes) { c->bytes = xmalloc((size_t)t->count + 1); memcpy(c->bytes, t->bytes, (size_t)t->count); }
    if (t->ints) { c->ints = xmalloc(sizeof(int32_t) * (size_t)t->count + 1); memcpy(c->ints, t->ints, sizeof(int32_t) * (size_t)t->count); }
    if (t->longs) { c->longs = xmalloc(sizeof(int64_t) * (size_t)t->count + 1); memcpy(c->longs, t->longs, sizeof(int64_t) * (size_t)t->count); }
    if ((t->type == TAG_LIST || t->type == TAG_COMPOUND) && t->count) {
        c->children = xmalloc(sizeof(Nbt *) * (size_t)t->count);
        for (int i = 0; i < t->count; i++) c->children[i] = clone_tag(t->children[i]);
    }
    return c;
}

/* removes target from the tree under root (not freeing it); 1 when found */
static int detach_node(Nbt *root, const Nbt *target) {
    if (root->type != TAG_LIST && root->type != TAG_COMPOUND) return 0;
    for (int i = 0; i < root->count; i++) {
        if (root->children[i] == target) {
            memmove(root->children + i, root->children + i + 1, sizeof(Nbt *) * (size_t)(root->count - i - 1));
            root->count--;
            return 1;
        }
        if (detach_node(root->children[i], target)) return 1;
    }
    return 0;
}

/* ResourceLocation(s).toString(): "minecraft" unless a namespace of 2+ characters precedes the first ':', both parts
 * lower-cased with Locale.ROOT (the only non-ASCII character that lower-cases to ASCII is KELVIN SIGN U+212A) */
static char *rl_string(const char *s) {
    const char *colon = strchr(s, ':'), *ns = "minecraft", *path = s;
    size_t nsl = 9;
    if (colon) {
        path = colon + 1;
        if (colon - s > 1) { ns = s; nsl = (size_t)(colon - s); }
    }
    size_t pl = strlen(path);
    char *o = xmalloc(nsl + pl + 2), *q = o;
    for (int part = 0; part < 2; part++) {
        const unsigned char *p = (const unsigned char *)(part ? path : ns);
        size_t n = part ? pl : nsl;
        for (size_t i = 0; i < n; i++) {
            if (p[i] == 0xE2 && i + 2 < n && p[i + 1] == 0x84 && p[i + 2] == 0xAA) { *q++ = 'k'; i += 2; continue; }
            *q++ = (char)(p[i] >= 'A' && p[i] <= 'Z' ? p[i] + 32 : p[i]);
        }
        if (!part) *q++ = ':';
    }
    *q = 0;
    return o;
}
static int rl_equals(const char *s, const char *key) { char *r = rl_string(s); int e = !strcmp(r, key); free(r); return e; }

/* ================================================================== Java strings (UTF-16) */
typedef struct { uint16_t *p; int n, cap; } U16;
static void u16_push(U16 *u, unsigned c) {
    if (u->n == u->cap) { u->cap = u->cap ? u->cap * 2 : 16; u->p = xrealloc(u->p, sizeof *u->p * (size_t)u->cap); }
    u->p[u->n++] = (uint16_t)c;
}
static void u16_ascii(U16 *u, const char *s) { while (*s) u16_push(u, (unsigned char)*s++); }
static int u16_is(const U16 *u, const char *s) {
    int n = (int)strlen(s);
    if (u->n != n) return 0;
    for (int i = 0; i < n; i++) if (u->p[i] != (unsigned char)s[i]) return 0;
    return 1;
}
/* in-memory NBT strings are UTF-8 with C0 80 for U+0000 and 3-byte forms for unpaired surrogates (nbt.c) */
static U16 utf8_to_u16(const char *s) {
    U16 u = {0};
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        uint32_t c = *p;
        int n = 1;
        if (c >= 0xF0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 && (p[3] & 0xC0) == 0x80) {
            c = ((c & 7) << 18) | ((uint32_t)(p[1] & 63) << 12) | ((uint32_t)(p[2] & 63) << 6) | (p[3] & 63); n = 4;
        } else if (c >= 0xE0 && c < 0xF0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) {
            c = ((c & 15) << 12) | ((uint32_t)(p[1] & 63) << 6) | (p[2] & 63); n = 3;
        } else if (c >= 0xC0 && c < 0xE0 && (p[1] & 0xC0) == 0x80) {
            c = ((c & 31) << 6) | (p[1] & 63); n = 2;
        }
        p += n;
        if (c >= 0x10000) { c -= 0x10000; u16_push(&u, 0xD800 + (c >> 10)); u16_push(&u, 0xDC00 + (c & 0x3FF)); }
        else u16_push(&u, c);
    }
    return u;
}
static char *u16_to_utf8(const U16 *u) {
    Buf b = {0};
    for (int i = 0; i < u->n; i++) {
        uint32_t c = u->p[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < u->n && u->p[i + 1] >= 0xDC00 && u->p[i + 1] < 0xE000) {
            c = 0x10000 + ((c - 0xD800) << 10) + (u->p[i + 1] - 0xDC00u);
            i++;
        }
        uint8_t t[4];
        int k;
        if (c == 0) { t[0] = 0xC0; t[1] = 0x80; k = 2; }
        else if (c < 0x80) { t[0] = (uint8_t)c; k = 1; }
        else if (c < 0x800) { t[0] = (uint8_t)(0xC0 | (c >> 6)); t[1] = (uint8_t)(0x80 | (c & 63)); k = 2; }
        else if (c < 0x10000) { t[0] = (uint8_t)(0xE0 | (c >> 12)); t[1] = (uint8_t)(0x80 | ((c >> 6) & 63)); t[2] = (uint8_t)(0x80 | (c & 63)); k = 3; }
        else { t[0] = (uint8_t)(0xF0 | (c >> 18)); t[1] = (uint8_t)(0x80 | ((c >> 12) & 63)); t[2] = (uint8_t)(0x80 | ((c >> 6) & 63)); t[3] = (uint8_t)(0x80 | (c & 63)); k = 4; }
        buf_push(&b, t, (size_t)k);
    }
    buf_push(&b, "", 1);
    return (char *)b.data;
}

/* ================================================================== Gson JsonElement tree + lenient JsonReader */
typedef enum { GJ_NULL, GJ_BOOL, GJ_NUM, GJ_STR, GJ_ARR, GJ_OBJ } GJType;
typedef struct GJ GJ;
struct GJ {
    GJType t;
    int b;          /* boolean */
    U16 s;          /* string, or the number's text (LazilyParsedNumber / Long.toString) */
    int n;          /* array / object size */
    GJ **v;
    U16 *k;         /* object member names (LinkedTreeMap insertion order) */
};
static GJ *gj_new(GJType t) { GJ *g = xcalloc(1, sizeof *g); g->t = t; return g; }
static void gj_free(GJ *g) {
    if (!g) return;
    for (int i = 0; i < g->n; i++) { gj_free(g->v[i]); if (g->k) free(g->k[i].p); }
    free(g->v); free(g->k); free(g->s.p); free(g);
}
static void gj_append(GJ *a, GJ *v) {
    a->v = xrealloc(a->v, sizeof(GJ *) * (size_t)(a->n + 1));
    a->v[a->n++] = v;
}
/* JsonObject.add: LinkedTreeMap.put replaces the value of an existing name in place */
static void gj_put(GJ *o, U16 name, GJ *v) {
    for (int i = 0; i < o->n; i++) {
        if (o->k[i].n == name.n && (!name.n || !memcmp(o->k[i].p, name.p, sizeof(uint16_t) * (size_t)name.n))) {
            gj_free(o->v[i]); o->v[i] = v; free(name.p);
            return;
        }
    }
    o->k = xrealloc(o->k, sizeof(U16) * (size_t)(o->n + 1));
    o->k[o->n] = name;
    gj_append(o, v);
}
static const GJ *gj_get(const GJ *o, const char *key) {
    if (!o || o->t != GJ_OBJ) return NULL;
    for (int i = 0; i < o->n; i++) if (u16_is(&o->k[i], key)) return o->v[i];
    return NULL;
}
static int gj_prim(const GJ *g) { return g->t == GJ_BOOL || g->t == GJ_NUM || g->t == GJ_STR; }

typedef struct { const uint16_t *s; int len, pos, err, depth; } GR;
#define GR_EOF (-1)

static void gr_skip_line(GR *r) {
    while (r->pos < r->len) { int c = r->s[r->pos++]; if (c == '\n' || c == '\r') break; }
}
/* JsonReader.nextNonWhitespace (lenient: // and # line comments, block comments) */
static int gr_nonws(GR *r) {
    while (r->pos < r->len) {
        int c = r->s[r->pos++];
        if (c == ' ' || c == '\n' || c == '\t' || c == '\r') continue;
        if (c == '/') {
            if (r->pos == r->len) return c;
            int p = r->s[r->pos];
            if (p == '*') {
                r->pos++;
                int i = r->pos;
                while (i + 1 < r->len && !(r->s[i] == '*' && r->s[i + 1] == '/')) i++;
                if (i + 1 >= r->len) { r->err = 1; return GR_EOF; }   /* Unterminated comment */
                r->pos = i + 2;
                continue;
            }
            if (p == '/') { r->pos++; gr_skip_line(r); continue; }
            return c;
        }
        if (c == '#') { gr_skip_line(r); continue; }
        return c;
    }
    return GR_EOF;
}
/* JsonReader.isLiteral (lenient) */
static int gr_is_literal(int c) {
    switch (c) {
    case '/': case '\\': case ';': case '#': case '=':
    case '{': case '}': case '[': case ']': case ':': case ',': case ' ': case '\t': case '\f': case '\r': case '\n':
        return 0;
    default: return 1;
    }
}
/* nextQuotedValue + readEscapeCharacter. Gson 2.8.0 returns an unknown escaped character as itself. */
static int gr_quoted(GR *r, int q, U16 *out) {
    for (;;) {
        if (r->pos >= r->len) return 0;                 /* Unterminated string */
        int c = r->s[r->pos++];
        if (c == q) return 1;
        if (c != '\\') { u16_push(out, (unsigned)c); continue; }
        if (r->pos >= r->len) return 0;                 /* Unterminated escape sequence */
        int e = r->s[r->pos++];
        switch (e) {
        case 'u': {
            if (r->pos + 4 > r->len) return 0;
            unsigned v = 0;
            for (int i = 0; i < 4; i++) {
                int h = r->s[r->pos + i];
                v <<= 4;
                if (h >= '0' && h <= '9') v += (unsigned)(h - '0');
                else if (h >= 'a' && h <= 'f') v += (unsigned)(h - 'a' + 10);
                else if (h >= 'A' && h <= 'F') v += (unsigned)(h - 'A' + 10);
                else return 0;                           /* NumberFormatException -> JsonSyntaxException */
            }
            r->pos += 4;
            u16_push(out, v);
            break;
        }
        case 't': u16_push(out, '\t'); break;
        case 'b': u16_push(out, '\b'); break;
        case 'n': u16_push(out, '\n'); break;
        case 'r': u16_push(out, '\r'); break;
        case 'f': u16_push(out, '\f'); break;
        default: u16_push(out, (unsigned)e); break;
        }
    }
}
static void gr_unquoted(GR *r, U16 *out) {
    while (r->pos < r->len && gr_is_literal(r->s[r->pos])) u16_push(out, r->s[r->pos++]);
}
/* peekKeyword: true / false / null, each letter in either case, not followed by a literal character */
static GJ *gr_keyword(GR *r) {
    static const char *const KW[3][2] = {{"true", "TRUE"}, {"false", "FALSE"}, {"null", "NULL"}};
    int c = r->s[r->pos], k;
    if (c == 't' || c == 'T') k = 0;
    else if (c == 'f' || c == 'F') k = 1;
    else if (c == 'n' || c == 'N') k = 2;
    else return NULL;
    int len = (int)strlen(KW[k][0]);
    for (int i = 1; i < len; i++) {
        if (r->pos + i >= r->len) return NULL;
        c = r->s[r->pos + i];
        if (c != KW[k][0][i] && c != KW[k][1][i]) return NULL;
    }
    if (r->pos + len < r->len && gr_is_literal(r->s[r->pos + len])) return NULL;
    r->pos += len;
    GJ *g = gj_new(k == 2 ? GJ_NULL : GJ_BOOL);
    g->b = k == 0;
    return g;
}
/* peekNumber: PEEKED_LONG (text = Long.toString of the value) or PEEKED_NUMBER (text as written) */
static GJ *gr_number(GR *r) {
    enum { NONE, SIGN, DIGIT, DECIMAL, FRACTION, EXP_E, EXP_SIGN, EXP_DIGIT };
    const int64_t MIN_INCOMPLETE = INT64_MIN / 10;
    int64_t value = 0;
    int negative = 0, fits = 1, last = NONE, i = 0;
    for (;; i++) {
        if (r->pos + i >= r->len) break;
        int c = r->s[r->pos + i];
        if (c == '-') {
            if (last == NONE) { negative = 1; last = SIGN; continue; }
            if (last == EXP_E) { last = EXP_SIGN; continue; }
            return NULL;
        } else if (c == '+') {
            if (last == EXP_E) { last = EXP_SIGN; continue; }
            return NULL;
        } else if (c == 'e' || c == 'E') {
            if (last == DIGIT || last == FRACTION) { last = EXP_E; continue; }
            return NULL;
        } else if (c == '.') {
            if (last == DIGIT) { last = DECIMAL; continue; }
            return NULL;
        } else if (c < '0' || c > '9') {
            if (!gr_is_literal(c)) break;
            return NULL;
        }
        if (last == SIGN || last == NONE) { value = -(c - '0'); last = DIGIT; }
        else if (last == DIGIT) {
            if (value == 0) return NULL;                    /* leading '0' prefix */
            int64_t nv = (int64_t)((uint64_t)value * 10u - (uint64_t)(c - '0'));
            fits &= value > MIN_INCOMPLETE || (value == MIN_INCOMPLETE && nv < value);
            value = nv;
        } else if (last == DECIMAL) last = FRACTION;
        else if (last == EXP_E || last == EXP_SIGN) last = EXP_DIGIT;
    }
    GJ *g;
    if (last == DIGIT && fits && (value != INT64_MIN || negative)) {
        char txt[32];
        int64_t v = negative ? value : -value;
        uint64_t m = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
        int k = 31;
        txt[k] = 0;
        do { txt[--k] = (char)('0' + (int)(m % 10)); m /= 10; } while (m);
        if (v < 0) txt[--k] = '-';
        g = gj_new(GJ_NUM);
        u16_ascii(&g->s, txt + k);
    } else if (last == DIGIT || last == FRACTION || last == EXP_DIGIT) {
        g = gj_new(GJ_NUM);
        for (int j = 0; j < i; j++) u16_push(&g->s, r->s[r->pos + j]);
    } else return NULL;
    r->pos += i;
    return g;
}

enum { CTX_TOP, CTX_EMPTY_ARRAY, CTX_NONEMPTY_ARRAY, CTX_NAME };
static GJ *gr_value(GR *r, int ctx, int *end_array);

static GJ *gr_array(GR *r) {
    GJ *a = gj_new(GJ_ARR);
    int state = CTX_EMPTY_ARRAY;
    for (;;) {
        if (state == CTX_NONEMPTY_ARRAY) {
            int c = gr_nonws(r);
            if (c == ']') break;
            if (c != ';' && c != ',') { r->err = 1; break; }   /* Unterminated array */
        }
        int end = 0;
        GJ *v = gr_value(r, state, &end);
        if (r->err || end) break;
        gj_append(a, v);
        state = CTX_NONEMPTY_ARRAY;
    }
    if (r->err) { gj_free(a); return NULL; }
    return a;
}
static GJ *gr_object(GR *r) {
    GJ *o = gj_new(GJ_OBJ);
    int nonempty = 0;
    for (;;) {
        int c;
        if (nonempty) {
            c = gr_nonws(r);
            if (c == '}') break;
            if (c != ';' && c != ',') { r->err = 1; break; }   /* Unterminated object */
        }
        c = gr_nonws(r);
        U16 name = {0};
        if (c == '"' || c == '\'') {
            if (!gr_quoted(r, c, &name)) { free(name.p); r->err = 1; break; }
        } else if (c == '}') {
            if (!nonempty) break;
            r->err = 1; break;                                  /* Expected name */
        } else {
            if (c == GR_EOF || !gr_is_literal(c)) { r->err = 1; break; }
            r->pos--;
            gr_unquoted(r, &name);
        }
        c = gr_nonws(r);
        if (c == '=') { if (r->pos < r->len && r->s[r->pos] == '>') r->pos++; }
        else if (c != ':') { free(name.p); r->err = 1; break; }    /* Expected ':' */
        int end = 0;
        GJ *v = gr_value(r, CTX_NAME, &end);
        if (r->err) { free(name.p); break; }
        gj_put(o, name, v);
        nonempty = 1;
    }
    if (r->err) { gj_free(o); return NULL; }
    return o;
}
/* JsonReader.doPeek for a value + TypeAdapters.JSON_ELEMENT.read */
static GJ *gr_value(GR *r, int ctx, int *end_array) {
    int c = gr_nonws(r);
    if (c == GR_EOF) { r->err = 1; return NULL; }
    switch (c) {
    case ']':
        if (ctx == CTX_EMPTY_ARRAY) { *end_array = 1; return NULL; }
        /* fall through */
    case ';': case ',':
        if (ctx == CTX_EMPTY_ARRAY || ctx == CTX_NONEMPTY_ARRAY) { r->pos--; return gj_new(GJ_NULL); }
        r->err = 1; return NULL;                                /* Unexpected value */
    case '\'': case '"': {
        GJ *g = gj_new(GJ_STR);
        if (!gr_quoted(r, c, &g->s)) { gj_free(g); r->err = 1; return NULL; }
        return g;
    }
    case '[': case '{': {
        if (++r->depth > 1000) { r->err = 1; return NULL; }  /* a C stack guard; Java would overflow far later */
        GJ *g = c == '[' ? gr_array(r) : gr_object(r);
        r->depth--;
        return g;
    }
    default: r->pos--; break;
    }
    GJ *g = gr_keyword(r);
    if (!g) g = gr_number(r);
    if (g) return g;
    if (!gr_is_literal(r->s[r->pos])) { r->err = 1; return NULL; }  /* Expected value */
    g = gj_new(GJ_STR);
    gr_unquoted(r, &g->s);
    return g;
}
/* Streams.parse on a lenient JsonReader: the first value only (JsonUtils.gsonDeserialize reads through the adapter,
 * so trailing text is never looked at); an empty document is JsonNull. NULL = JsonSyntaxException. */
static GJ *gson_parse_lenient(const U16 *text) {
    GR r = {text->p, text->n, 0, 0, 0};
    int c = gr_nonws(&r);                                   /* consumeNonExecutePrefix */
    if (r.err) return NULL;
    if (c == GR_EOF) return gj_new(GJ_NULL);
    r.pos--;
    static const char PREFIX[] = ")]}'\n";
    if (r.pos + 5 <= r.len) {
        int i = 0;
        while (i < 5 && r.s[r.pos + i] == (unsigned char)PREFIX[i]) i++;
        if (i == 5) r.pos += 5;
    }
    int end = 0;
    GJ *g = gr_value(&r, CTX_TOP, &end);
    if (r.err) { gj_free(g); return NULL; }
    return g;
}

/* ================================================================== ITextComponent / Style (de)serialization */
enum { E_OK, E_JPE, E_ISE, E_RT };   /* JsonParseException, IllegalStateException, any other RuntimeException */

typedef struct Comp Comp;
typedef struct { int is_str; U16 s; Comp *c; } Arg;   /* a String, a component, or null */
typedef struct {
    signed char fl[5];            /* bold, italic, underlined, strikethrough, obfuscated: -1 = null */
    int color;                    /* TextFormatting ordinal, -1 = null */
    int has_ins; U16 ins;
    int click; U16 click_val;     /* ClickEvent.Action ordinal + 1, 0 = none */
    int hover; Comp *hover_val;   /* HoverEvent.Action ordinal + 1 */
} Style;
struct Comp {
    int kind;                     /* 0 string, 1 translation, 2 score, 3 selector, 4 keybind */
    U16 a, b, c;                  /* text | key | name, objective, value | selector | keybind */
    Arg *args; int nargs;
    Comp **sib; int nsib;
    Style st;
};
static const char *const FORMATTING[] = {"black", "dark_blue", "dark_green", "dark_aqua", "dark_red", "dark_purple",
    "gold", "gray", "dark_gray", "blue", "green", "aqua", "red", "light_purple", "yellow", "white", "obfuscated", "bold",
    "strikethrough", "underline", "italic", "reset"};
static const char *const CLICK_ACTIONS[] = {"open_url", "open_file", "run_command", "suggest_command", "change_page"};
static const int CLICK_ALLOWED[] = {1, 0, 1, 1, 1};
static const char *const HOVER_ACTIONS[] = {"show_text", "show_item", "show_entity"};
static const char *const STYLE_FLAGS[5] = {"bold", "italic", "underlined", "strikethrough", "obfuscated"};

static Comp *comp_new(int kind) {
    Comp *c = xcalloc(1, sizeof *c);
    c->kind = kind;
    memset(c->st.fl, -1, sizeof c->st.fl);
    c->st.color = -1;
    return c;
}
static void comp_free(Comp *c) {
    if (!c) return;
    free(c->a.p); free(c->b.p); free(c->c.p);
    for (int i = 0; i < c->nargs; i++) { free(c->args[i].s.p); comp_free(c->args[i].c); }
    free(c->args);
    for (int i = 0; i < c->nsib; i++) comp_free(c->sib[i]);
    free(c->sib);
    free(c->st.ins.p); free(c->st.click_val.p); comp_free(c->st.hover_val);
    free(c);
}
static void comp_append(Comp *c, Comp *s) {
    c->sib = xrealloc(c->sib, sizeof(Comp *) * (size_t)(c->nsib + 1));
    c->sib[c->nsib++] = s;
}
static Comp *comp_text(const U16 *s) { Comp *c = comp_new(0); for (int i = 0; s && i < s->n; i++) u16_push(&c->a, s->p[i]); return c; }
static int style_empty(const Style *s) {
    for (int i = 0; i < 5; i++) if (s->fl[i] >= 0) return 0;
    return s->color < 0 && !s->click && !s->hover && !s->has_ins;
}

/* JsonElement.getAsString / getAsBoolean */
static int gj_as_string(const GJ *g, U16 *out) {
    switch (g->t) {
    case GJ_STR: case GJ_NUM: for (int i = 0; i < g->s.n; i++) u16_push(out, g->s.p[i]); return E_OK;
    case GJ_BOOL: u16_ascii(out, g->b ? "true" : "false"); return E_OK;
    case GJ_ARR: return g->n == 1 ? gj_as_string(g->v[0], out) : E_ISE;
    default: return E_RT;                                      /* UnsupportedOperationException */
    }
}
static int gj_as_bool(const GJ *g, int *out) {
    switch (g->t) {
    case GJ_BOOL: *out = g->b; return E_OK;
    case GJ_STR: case GJ_NUM: {                                /* Boolean.parseBoolean(getAsString()) */
        static const char T[] = "true";
        *out = g->s.n == 4;
        for (int i = 0; *out && i < 4; i++) { unsigned c = g->s.p[i]; if (c != (unsigned)T[i] && c != (unsigned)T[i] - 32) *out = 0; }
        return E_OK;
    }
    case GJ_ARR: return g->n == 1 ? gj_as_bool(g->v[0], out) : E_ISE;
    default: return E_RT;
    }
}
/* JsonUtils.getString(object, key) */
static int ju_get_string(const GJ *o, const char *k, U16 *out) {
    const GJ *g = gj_get(o, k);
    if (!g || !gj_prim(g)) return E_JPE;                       /* "Missing" / "Expected ... to be a string" */
    return gj_as_string(g, out);
}

static int comp_deser(const GJ *el, Comp **out);
/* JsonDeserializationContext.deserialize(el, ITextComponent.class) = Gson.fromJson(JsonElement): null in, null
 * out; JsonNull -> null (TreeTypeAdapter); IllegalStateException becomes JsonSyntaxException */
static int ctx_deser_comp(const GJ *el, Comp **out) {
    *out = NULL;
    if (!el || el->t == GJ_NULL) return E_OK;
    int e = comp_deser(el, out);
    return e == E_ISE ? E_JPE : e;
}
/* Style.Serializer.deserialize (always reached through the context, so IllegalState -> JsonParseException) */
static int style_deser(const GJ *o, Style *st) {
    const GJ *g;
    int e;
    for (int i = 0; i < 5; i++) {
        if (!(g = gj_get(o, STYLE_FLAGS[i]))) continue;
        int b;
        if ((e = gj_as_bool(g, &b))) return e;
        st->fl[i] = (signed char)b;
    }
    if ((g = gj_get(o, "color"))) {
        /* context.deserialize(el, TextFormatting.class): EnumTypeAdapterFactory reads nextString() of a string or
         * number (anything else is an IllegalStateException from JsonTreeReader) and looks the lower-case name up */
        st->color = -1;
        if (g->t != GJ_NULL) {
            if (g->t != GJ_STR && g->t != GJ_NUM) return E_ISE;
            for (int i = 0; i < (int)(sizeof FORMATTING / sizeof FORMATTING[0]); i++) if (u16_is(&g->s, FORMATTING[i])) st->color = i;
        }
    }
    if ((g = gj_get(o, "insertion"))) {
        st->has_ins = 1;
        if ((e = gj_as_string(g, &st->ins))) return e;
    }
    if ((g = gj_get(o, "clickEvent"))) {
        if (g->t != GJ_OBJ) return E_RT;                       /* getAsJsonObject: ClassCastException */
        const GJ *a = gj_get(g, "action"), *v = gj_get(g, "value");
        if ((a && !gj_prim(a)) || (v && !gj_prim(v))) return E_RT;   /* getAsJsonPrimitive */
        int action = -1;
        U16 as = {0}, vs = {0};
        if (a) { gj_as_string(a, &as); for (int i = 0; i < 5; i++) if (u16_is(&as, CLICK_ACTIONS[i])) action = i; }
        if (v) gj_as_string(v, &vs);
        free(as.p);
        if (action >= 0 && v && CLICK_ALLOWED[action]) { st->click = action + 1; free(st->click_val.p); st->click_val = vs; }
        else free(vs.p);
    }
    if ((g = gj_get(o, "hoverEvent"))) {
        if (g->t != GJ_OBJ) return E_RT;
        const GJ *a = gj_get(g, "action");
        if (a && !gj_prim(a)) return E_RT;
        int action = -1;
        U16 as = {0};
        if (a) { gj_as_string(a, &as); for (int i = 0; i < 3; i++) if (u16_is(&as, HOVER_ACTIONS[i])) action = i; }
        free(as.p);
        Comp *val;
        if ((e = ctx_deser_comp(gj_get(g, "value"), &val))) return e;
        if (action >= 0 && val) { st->hover = action + 1; comp_free(st->hover_val); st->hover_val = val; }
        else comp_free(val);
    }
    return E_OK;
}
/* ITextComponent.Serializer.deserialize */
static int comp_deser(const GJ *el, Comp **out) {
    *out = NULL;
    if (gj_prim(el)) {
        Comp *c = comp_new(0);
        gj_as_string(el, &c->a);
        *out = c;
        return E_OK;
    }
    if (el->t == GJ_ARR) {
        Comp *root = NULL;
        for (int i = 0; i < el->n; i++) {
            Comp *c;
            int e = comp_deser(el->v[i], &c);
            if (e) { comp_free(root); return e; }
            if (!root) root = c;
            else if (!c) { comp_free(root); return E_RT; }     /* appendSibling(null): NullPointerException */
            else comp_append(root, c);
        }
        *out = root;
        return E_OK;
    }
    if (el->t != GJ_OBJ) return E_JPE;                         /* Don't know how to turn ... into a Component */
    Comp *c = NULL;
    const GJ *g;
    int e = E_OK;
    if ((g = gj_get(el, "text"))) {
        c = comp_new(0);
        e = gj_as_string(g, &c->a);
    } else if ((g = gj_get(el, "translate"))) {
        c = comp_new(1);
        e = gj_as_string(g, &c->a);
        const GJ *w = gj_get(el, "with");
        if (!e && w) {
            if (w->t != GJ_ARR) e = E_RT;                      /* getAsJsonArray: ClassCastException */
            else {
                c->args = xcalloc((size_t)(w->n ? w->n : 1), sizeof(Arg));
                c->nargs = w->n;
                for (int i = 0; i < w->n && !e; i++) {
                    Comp *a;
                    e = comp_deser(w->v[i], &a);
                    if (e) break;
                    /* a plain TextComponentString argument is kept as its String */
                    if (a && a->kind == 0 && style_empty(&a->st) && !a->nsib) { c->args[i].is_str = 1; c->args[i].s = a->a; a->a.p = NULL; comp_free(a); }
                    else c->args[i].c = a;
                }
            }
        }
    } else if ((g = gj_get(el, "score"))) {
        if (g->t != GJ_OBJ) e = E_RT;
        else if (!gj_get(g, "name") || !gj_get(g, "objective")) e = E_JPE;
        else {
            c = comp_new(2);
            e = ju_get_string(g, "name", &c->a);
            if (!e) e = ju_get_string(g, "objective", &c->b);
            if (!e && gj_get(g, "value")) e = ju_get_string(g, "value", &c->c);
        }
    } else if (gj_get(el, "selector")) {
        c = comp_new(3);
        e = ju_get_string(el, "selector", &c->a);
    } else if (gj_get(el, "keybind")) {
        c = comp_new(4);
        e = ju_get_string(el, "keybind", &c->a);
    } else e = E_JPE;
    if (!e && (g = gj_get(el, "extra"))) {
        if (g->t != GJ_ARR) e = E_RT;
        else if (g->n <= 0) e = E_JPE;                         /* Unexpected empty array of components */
        else for (int i = 0; i < g->n && !e; i++) {
            Comp *s;
            e = comp_deser(g->v[i], &s);
            if (!e && !s) e = E_RT;
            if (!e) comp_append(c, s);
        }
    }
    if (!e) { e = style_deser(el, &c->st); if (e == E_ISE) e = E_JPE; }
    if (e) { comp_free(c); return e; }
    *out = c;
    return E_OK;
}
/* SignStrictJSON.GSON_INSTANCE's deserializer: primitives and arrays of them only */
static int strict_deser(const GJ *el, Comp **out) {
    *out = NULL;
    if (gj_prim(el)) { Comp *c = comp_new(0); gj_as_string(el, &c->a); *out = c; return E_OK; }
    if (el->t != GJ_ARR) return E_JPE;
    Comp *root = NULL;
    for (int i = 0; i < el->n; i++) {
        Comp *c;
        int e = strict_deser(el->v[i], &c);
        if (e) { comp_free(root); return e; }
        if (!root) root = c;
        else if (!c) { comp_free(root); return E_RT; }
        else comp_append(root, c);
    }
    *out = root;
    return E_OK;
}

/* JsonWriter.string with htmlSafe (GsonBuilder's default) */
static void w_str(U16 *o, const U16 *s) {
    static const char HEX[] = "0123456789abcdef";
    u16_push(o, '"');
    for (int i = 0; i < s->n; i++) {
        unsigned c = s->p[i];
        const char *rep = NULL;
        char tmp[8];
        switch (c) {
        case '"': rep = "\\\""; break;
        case '\\': rep = "\\\\"; break;
        case '\t': rep = "\\t"; break;
        case '\b': rep = "\\b"; break;
        case '\n': rep = "\\n"; break;
        case '\r': rep = "\\r"; break;
        case '\f': rep = "\\f"; break;
        case '<': case '>': case '&': case '=': case '\'': case 0x2028: case 0x2029:
        default:
            if (c < 0x20 || c == '<' || c == '>' || c == '&' || c == '=' || c == '\'' || c == 0x2028 || c == 0x2029) {
                tmp[0] = '\\'; tmp[1] = 'u';
                for (int k = 0; k < 4; k++) tmp[2 + k] = HEX[(c >> (12 - 4 * k)) & 15];
                tmp[6] = 0;
                rep = tmp;
            }
            break;
        }
        if (rep) u16_ascii(o, rep);
        else u16_push(o, c);
    }
    u16_push(o, '"');
}
static void w_key(U16 *o, int *first, const char *k) {
    if (!*first) u16_push(o, ',');
    *first = 0;
    u16_push(o, '"'); u16_ascii(o, k); u16_ascii(o, "\":");
}
static void w_str_ascii(U16 *o, const char *s) { U16 t = {0}; u16_ascii(&t, s); w_str(o, &t); free(t.p); }
/* ITextComponent.Serializer.serialize (+ serializeChatStyle / Style.Serializer.serialize) */
static void comp_ser(U16 *o, const Comp *c) {
    int first = 1;
    u16_push(o, '{');
    const Style *st = &c->st;
    if (!style_empty(st)) {
        for (int i = 0; i < 5; i++) if (st->fl[i] >= 0) { w_key(o, &first, STYLE_FLAGS[i]); u16_ascii(o, st->fl[i] ? "true" : "false"); }
        if (st->color >= 0) { w_key(o, &first, "color"); w_str_ascii(o, FORMATTING[st->color]); }
        if (st->has_ins) { w_key(o, &first, "insertion"); w_str(o, &st->ins); }
        if (st->click) {
            w_key(o, &first, "clickEvent");
            u16_ascii(o, "{\"action\":"); w_str_ascii(o, CLICK_ACTIONS[st->click - 1]);
            u16_ascii(o, ",\"value\":"); w_str(o, &st->click_val); u16_push(o, '}');
        }
        if (st->hover) {
            w_key(o, &first, "hoverEvent");
            u16_ascii(o, "{\"action\":"); w_str_ascii(o, HOVER_ACTIONS[st->hover - 1]);
            u16_ascii(o, ",\"value\":"); comp_ser(o, st->hover_val); u16_push(o, '}');
        }
    }
    if (c->nsib) {
        w_key(o, &first, "extra");
        u16_push(o, '[');
        for (int i = 0; i < c->nsib; i++) { if (i) u16_push(o, ','); comp_ser(o, c->sib[i]); }
        u16_push(o, ']');
    }
    switch (c->kind) {
    case 0: w_key(o, &first, "text"); w_str(o, &c->a); break;
    case 1:
        w_key(o, &first, "translate"); w_str(o, &c->a);
        if (c->nargs > 0) {
            w_key(o, &first, "with");
            u16_push(o, '[');
            for (int i = 0; i < c->nargs; i++) {
                if (i) u16_push(o, ',');
                if (c->args[i].is_str) w_str(o, &c->args[i].s);
                else if (c->args[i].c) comp_ser(o, c->args[i].c);
                else w_str_ascii(o, "null");                   /* String.valueOf(null) */
            }
            u16_push(o, ']');
        }
        break;
    case 2:
        w_key(o, &first, "score");
        u16_ascii(o, "{\"name\":"); w_str(o, &c->a);
        u16_ascii(o, ",\"objective\":"); w_str(o, &c->b);
        u16_ascii(o, ",\"value\":"); w_str(o, &c->c); u16_push(o, '}');
        break;
    case 3: w_key(o, &first, "selector"); w_str(o, &c->a); break;
    default: w_key(o, &first, "keybind"); w_str(o, &c->a); break;
    }
    u16_push(o, '}');
}

/* SignStrictJSON.updateLine / BookPagesStrictJSON: the three parse attempts. Attempt 1 (GSON_INSTANCE, lenient)
 * accepts primitives (and arrays of them) and throws JsonParseException for an object. Attempts 2 (jsonToComponent,
 * strict) and 3 (fromJsonLenient) both run the vanilla deserializer on the same text; a document the strict reader
 * accepts parses to the same tree in lenient mode, and one it rejects fails attempt 2 with a JsonParseException, so
 * the outcome is always that of the vanilla deserializer on the lenient parse: a component, null / JsonParseException
 * (-> new TextComponentString(text)), or another exception (uncaught: *ok = 0). */
char *datafix_strict_json(const char *text, int *ok) {
    *ok = 1;
    U16 raw = utf8_to_u16(text);
    Comp *c = NULL;
    size_t len = strlen(text);
    if (!len || !strcmp(text, "null")) c = comp_new(0);
    else if ((text[0] == '"' && text[len - 1] == '"') || (text[0] == '{' && text[len - 1] == '}')) {
        GJ *el = gson_parse_lenient(&raw);
        if (!el) c = comp_text(&raw);                          /* JsonSyntaxException in all three attempts */
        else if (el->t == GJ_NULL) c = comp_new(0);            /* gsonDeserialize returned null */
        else {
            int e = strict_deser(el, &c);
            if (e == E_OK && !c) c = comp_new(0);
            else if (e == E_JPE) {
                e = comp_deser(el, &c);
                if (e == E_JPE || (e == E_OK && !c)) { e = E_OK; c = comp_text(&raw); }
            }
            if (e) { *ok = 0; comp_free(c); c = comp_text(&raw); }
        }
        gj_free(el);
    } else c = comp_text(&raw);
    U16 out = {0};
    comp_ser(&out, c);
    comp_free(c);
    free(raw.p);
    char *s = u16_to_utf8(&out);
    free(out.p);
    return s;
}

/* ================================================================== fixes (IFixableData) */
typedef Nbt *(*FixFn)(Nbt *t);

/* EntityArmorAndHeld (100) */
static Nbt *fix_entity_armor_and_held(Nbt *t) {
    Nbt *eq = get_list(t, "Equipment", 10);
    if (list_count(eq) > 0 && !has_key(t, "HandItems", 10)) {
        Nbt *l = nbt_new(TAG_LIST, "HandItems");
        list_append(l, clone_tag(eq->children[0]));
        list_append(l, nbt_new(TAG_COMPOUND, NULL));
        set_tag(t, "HandItems", l);
    }
    if (list_count(eq) > 1 && !has_key(t, "ArmorItem", 10)) {   /* sic: checks "ArmorItem", writes "ArmorItems" */
        Nbt *l = nbt_new(TAG_LIST, "ArmorItems");
        for (int i = 1; i <= 4; i++) {
            Nbt *e = list_compound_at(eq, i);
            list_append(l, e ? clone_tag(e) : nbt_new(TAG_COMPOUND, NULL));
        }
        set_tag(t, "ArmorItems", l);
    }
    remove_key(t, "Equipment");
    if (has_key(t, "DropChances", 9)) {
        Nbt *dc = get_list(t, "DropChances", 5);
        if (!has_key(t, "HandDropChances", 10)) {
            Nbt *l = nbt_new(TAG_LIST, "HandDropChances");
            list_append(l, float_tag(list_float_at(dc, 0)));
            list_append(l, float_tag(0.0f));
            set_tag(t, "HandDropChances", l);
        }
        if (!has_key(t, "ArmorDropChances", 10)) {
            Nbt *l = nbt_new(TAG_LIST, "ArmorDropChances");
            for (int i = 1; i <= 4; i++) list_append(l, float_tag(list_float_at(dc, i)));
            set_tag(t, "ArmorDropChances", l);
        }
        remove_key(t, "DropChances");
    }
    return t;
}

/* SignStrictJSON (101) */
static Nbt *fix_sign_strict_json(Nbt *t) {
    if (strcmp(get_string(t, "id"), "Sign")) return t;
    static const char *const LINES[4] = {"Text1", "Text2", "Text3", "Text4"};
    for (int i = 0; i < 4; i++) {
        int ok;
        char *j = datafix_strict_json(get_string(t, LINES[i]), &ok);
        if (!ok) g_failed = 1;
        nbt_set_string(t, LINES[i], j);
        free(j);
    }
    return t;
}

/* ItemIntIDToString (102) */
static const struct { int16_t id; const char *name; } ITEM_IDS[] = {
    {1, "minecraft:stone"}, {2, "minecraft:grass"}, {3, "minecraft:dirt"}, {4, "minecraft:cobblestone"},
    {5, "minecraft:planks"}, {6, "minecraft:sapling"}, {7, "minecraft:bedrock"}, {8, "minecraft:flowing_water"},
    {9, "minecraft:water"}, {10, "minecraft:flowing_lava"}, {11, "minecraft:lava"}, {12, "minecraft:sand"},
    {13, "minecraft:gravel"}, {14, "minecraft:gold_ore"}, {15, "minecraft:iron_ore"}, {16, "minecraft:coal_ore"},
    {17, "minecraft:log"}, {18, "minecraft:leaves"}, {19, "minecraft:sponge"}, {20, "minecraft:glass"},
    {21, "minecraft:lapis_ore"}, {22, "minecraft:lapis_block"}, {23, "minecraft:dispenser"},
    {24, "minecraft:sandstone"}, {25, "minecraft:noteblock"}, {27, "minecraft:golden_rail"},
    {28, "minecraft:detector_rail"}, {29, "minecraft:sticky_piston"}, {30, "minecraft:web"},
    {31, "minecraft:tallgrass"}, {32, "minecraft:deadbush"}, {33, "minecraft:piston"}, {35, "minecraft:wool"},
    {37, "minecraft:yellow_flower"}, {38, "minecraft:red_flower"}, {39, "minecraft:brown_mushroom"},
    {40, "minecraft:red_mushroom"}, {41, "minecraft:gold_block"}, {42, "minecraft:iron_block"},
    {43, "minecraft:double_stone_slab"}, {44, "minecraft:stone_slab"}, {45, "minecraft:brick_block"},
    {46, "minecraft:tnt"}, {47, "minecraft:bookshelf"}, {48, "minecraft:mossy_cobblestone"},
    {49, "minecraft:obsidian"}, {50, "minecraft:torch"}, {51, "minecraft:fire"}, {52, "minecraft:mob_spawner"},
    {53, "minecraft:oak_stairs"}, {54, "minecraft:chest"}, {56, "minecraft:diamond_ore"},
    {57, "minecraft:diamond_block"}, {58, "minecraft:crafting_table"}, {60, "minecraft:farmland"},
    {61, "minecraft:furnace"}, {62, "minecraft:lit_furnace"}, {65, "minecraft:ladder"}, {66, "minecraft:rail"},
    {67, "minecraft:stone_stairs"}, {69, "minecraft:lever"}, {70, "minecraft:stone_pressure_plate"},
    {72, "minecraft:wooden_pressure_plate"}, {73, "minecraft:redstone_ore"}, {76, "minecraft:redstone_torch"},
    {77, "minecraft:stone_button"}, {78, "minecraft:snow_layer"}, {79, "minecraft:ice"}, {80, "minecraft:snow"},
    {81, "minecraft:cactus"}, {82, "minecraft:clay"}, {84, "minecraft:jukebox"}, {85, "minecraft:fence"},
    {86, "minecraft:pumpkin"}, {87, "minecraft:netherrack"}, {88, "minecraft:soul_sand"}, {89, "minecraft:glowstone"},
    {90, "minecraft:portal"}, {91, "minecraft:lit_pumpkin"}, {95, "minecraft:stained_glass"},
    {96, "minecraft:trapdoor"}, {97, "minecraft:monster_egg"}, {98, "minecraft:stonebrick"},
    {99, "minecraft:brown_mushroom_block"}, {100, "minecraft:red_mushroom_block"}, {101, "minecraft:iron_bars"},
    {102, "minecraft:glass_pane"}, {103, "minecraft:melon_block"}, {106, "minecraft:vine"},
    {107, "minecraft:fence_gate"}, {108, "minecraft:brick_stairs"}, {109, "minecraft:stone_brick_stairs"},
    {110, "minecraft:mycelium"}, {111, "minecraft:waterlily"}, {112, "minecraft:nether_brick"},
    {113, "minecraft:nether_brick_fence"}, {114, "minecraft:nether_brick_stairs"},
    {116, "minecraft:enchanting_table"}, {119, "minecraft:end_portal"}, {120, "minecraft:end_portal_frame"},
    {121, "minecraft:end_stone"}, {122, "minecraft:dragon_egg"}, {123, "minecraft:redstone_lamp"},
    {125, "minecraft:double_wooden_slab"}, {126, "minecraft:wooden_slab"}, {127, "minecraft:cocoa"},
    {128, "minecraft:sandstone_stairs"}, {129, "minecraft:emerald_ore"}, {130, "minecraft:ender_chest"},
    {131, "minecraft:tripwire_hook"}, {133, "minecraft:emerald_block"}, {134, "minecraft:spruce_stairs"},
    {135, "minecraft:birch_stairs"}, {136, "minecraft:jungle_stairs"}, {137, "minecraft:command_block"},
    {138, "minecraft:beacon"}, {139, "minecraft:cobblestone_wall"}, {141, "minecraft:carrots"},
    {142, "minecraft:potatoes"}, {143, "minecraft:wooden_button"}, {145, "minecraft:anvil"},
    {146, "minecraft:trapped_chest"}, {147, "minecraft:light_weighted_pressure_plate"},
    {148, "minecraft:heavy_weighted_pressure_plate"}, {151, "minecraft:daylight_detector"},
    {152, "minecraft:redstone_block"}, {153, "minecraft:quartz_ore"}, {154, "minecraft:hopper"},
    {155, "minecraft:quartz_block"}, {156, "minecraft:quartz_stairs"}, {157, "minecraft:activator_rail"},
    {158, "minecraft:dropper"}, {159, "minecraft:stained_hardened_clay"}, {160, "minecraft:stained_glass_pane"},
    {161, "minecraft:leaves2"}, {162, "minecraft:log2"}, {163, "minecraft:acacia_stairs"},
    {164, "minecraft:dark_oak_stairs"}, {170, "minecraft:hay_block"}, {171, "minecraft:carpet"},
    {172, "minecraft:hardened_clay"}, {173, "minecraft:coal_block"}, {174, "minecraft:packed_ice"},
    {175, "minecraft:double_plant"}, {256, "minecraft:iron_shovel"}, {257, "minecraft:iron_pickaxe"},
    {258, "minecraft:iron_axe"}, {259, "minecraft:flint_and_steel"}, {260, "minecraft:apple"}, {261, "minecraft:bow"},
    {262, "minecraft:arrow"}, {263, "minecraft:coal"}, {264, "minecraft:diamond"}, {265, "minecraft:iron_ingot"},
    {266, "minecraft:gold_ingot"}, {267, "minecraft:iron_sword"}, {268, "minecraft:wooden_sword"},
    {269, "minecraft:wooden_shovel"}, {270, "minecraft:wooden_pickaxe"}, {271, "minecraft:wooden_axe"},
    {272, "minecraft:stone_sword"}, {273, "minecraft:stone_shovel"}, {274, "minecraft:stone_pickaxe"},
    {275, "minecraft:stone_axe"}, {276, "minecraft:diamond_sword"}, {277, "minecraft:diamond_shovel"},
    {278, "minecraft:diamond_pickaxe"}, {279, "minecraft:diamond_axe"}, {280, "minecraft:stick"},
    {281, "minecraft:bowl"}, {282, "minecraft:mushroom_stew"}, {283, "minecraft:golden_sword"},
    {284, "minecraft:golden_shovel"}, {285, "minecraft:golden_pickaxe"}, {286, "minecraft:golden_axe"},
    {287, "minecraft:string"}, {288, "minecraft:feather"}, {289, "minecraft:gunpowder"},
    {290, "minecraft:wooden_hoe"}, {291, "minecraft:stone_hoe"}, {292, "minecraft:iron_hoe"},
    {293, "minecraft:diamond_hoe"}, {294, "minecraft:golden_hoe"}, {295, "minecraft:wheat_seeds"},
    {296, "minecraft:wheat"}, {297, "minecraft:bread"}, {298, "minecraft:leather_helmet"},
    {299, "minecraft:leather_chestplate"}, {300, "minecraft:leather_leggings"}, {301, "minecraft:leather_boots"},
    {302, "minecraft:chainmail_helmet"}, {303, "minecraft:chainmail_chestplate"},
    {304, "minecraft:chainmail_leggings"}, {305, "minecraft:chainmail_boots"}, {306, "minecraft:iron_helmet"},
    {307, "minecraft:iron_chestplate"}, {308, "minecraft:iron_leggings"}, {309, "minecraft:iron_boots"},
    {310, "minecraft:diamond_helmet"}, {311, "minecraft:diamond_chestplate"}, {312, "minecraft:diamond_leggings"},
    {313, "minecraft:diamond_boots"}, {314, "minecraft:golden_helmet"}, {315, "minecraft:golden_chestplate"},
    {316, "minecraft:golden_leggings"}, {317, "minecraft:golden_boots"}, {318, "minecraft:flint"},
    {319, "minecraft:porkchop"}, {320, "minecraft:cooked_porkchop"}, {321, "minecraft:painting"},
    {322, "minecraft:golden_apple"}, {323, "minecraft:sign"}, {324, "minecraft:wooden_door"},
    {325, "minecraft:bucket"}, {326, "minecraft:water_bucket"}, {327, "minecraft:lava_bucket"},
    {328, "minecraft:minecart"}, {329, "minecraft:saddle"}, {330, "minecraft:iron_door"}, {331, "minecraft:redstone"},
    {332, "minecraft:snowball"}, {333, "minecraft:boat"}, {334, "minecraft:leather"}, {335, "minecraft:milk_bucket"},
    {336, "minecraft:brick"}, {337, "minecraft:clay_ball"}, {338, "minecraft:reeds"}, {339, "minecraft:paper"},
    {340, "minecraft:book"}, {341, "minecraft:slime_ball"}, {342, "minecraft:chest_minecart"},
    {343, "minecraft:furnace_minecart"}, {344, "minecraft:egg"}, {345, "minecraft:compass"},
    {346, "minecraft:fishing_rod"}, {347, "minecraft:clock"}, {348, "minecraft:glowstone_dust"},
    {349, "minecraft:fish"}, {350, "minecraft:cooked_fished"}, {351, "minecraft:dye"}, {352, "minecraft:bone"},
    {353, "minecraft:sugar"}, {354, "minecraft:cake"}, {355, "minecraft:bed"}, {356, "minecraft:repeater"},
    {357, "minecraft:cookie"}, {358, "minecraft:filled_map"}, {359, "minecraft:shears"}, {360, "minecraft:melon"},
    {361, "minecraft:pumpkin_seeds"}, {362, "minecraft:melon_seeds"}, {363, "minecraft:beef"},
    {364, "minecraft:cooked_beef"}, {365, "minecraft:chicken"}, {366, "minecraft:cooked_chicken"},
    {367, "minecraft:rotten_flesh"}, {368, "minecraft:ender_pearl"}, {369, "minecraft:blaze_rod"},
    {370, "minecraft:ghast_tear"}, {371, "minecraft:gold_nugget"}, {372, "minecraft:nether_wart"},
    {373, "minecraft:potion"}, {374, "minecraft:glass_bottle"}, {375, "minecraft:spider_eye"},
    {376, "minecraft:fermented_spider_eye"}, {377, "minecraft:blaze_powder"}, {378, "minecraft:magma_cream"},
    {379, "minecraft:brewing_stand"}, {380, "minecraft:cauldron"}, {381, "minecraft:ender_eye"},
    {382, "minecraft:speckled_melon"}, {383, "minecraft:spawn_egg"}, {384, "minecraft:experience_bottle"},
    {385, "minecraft:fire_charge"}, {386, "minecraft:writable_book"}, {387, "minecraft:written_book"},
    {388, "minecraft:emerald"}, {389, "minecraft:item_frame"}, {390, "minecraft:flower_pot"},
    {391, "minecraft:carrot"}, {392, "minecraft:potato"}, {393, "minecraft:baked_potato"},
    {394, "minecraft:poisonous_potato"}, {395, "minecraft:map"}, {396, "minecraft:golden_carrot"},
    {397, "minecraft:skull"}, {398, "minecraft:carrot_on_a_stick"}, {399, "minecraft:nether_star"},
    {400, "minecraft:pumpkin_pie"}, {401, "minecraft:fireworks"}, {402, "minecraft:firework_charge"},
    {403, "minecraft:enchanted_book"}, {404, "minecraft:comparator"}, {405, "minecraft:netherbrick"},
    {406, "minecraft:quartz"}, {407, "minecraft:tnt_minecart"}, {408, "minecraft:hopper_minecart"},
    {417, "minecraft:iron_horse_armor"}, {418, "minecraft:golden_horse_armor"},
    {419, "minecraft:diamond_horse_armor"}, {420, "minecraft:lead"}, {421, "minecraft:name_tag"},
    {422, "minecraft:command_block_minecart"}, {2256, "minecraft:record_13"}, {2257, "minecraft:record_cat"},
    {2258, "minecraft:record_blocks"}, {2259, "minecraft:record_chirp"}, {2260, "minecraft:record_far"},
    {2261, "minecraft:record_mall"}, {2262, "minecraft:record_mellohi"}, {2263, "minecraft:record_stal"},
    {2264, "minecraft:record_strad"}, {2265, "minecraft:record_ward"}, {2266, "minecraft:record_11"},
    {2267, "minecraft:record_wait"},
};
static Nbt *fix_item_int_id_to_string(Nbt *t) {
    int16_t s;
    if (!has_key(t, "id", 99) || (s = get_short(t, "id")) <= 0 || s >= 2268) return t;
    for (size_t i = 0; i < sizeof ITEM_IDS / sizeof ITEM_IDS[0]; i++)
        if (ITEM_IDS[i].id == s) { nbt_set_string(t, "id", ITEM_IDS[i].name); break; }
    return t;
}

/* PotionItems (102) */
static const char *const POTION_IDS[128] = {
    "minecraft:water", "minecraft:regeneration", "minecraft:swiftness", "minecraft:fire_resistance", "minecraft:poison",
    "minecraft:healing", "minecraft:night_vision", NULL, "minecraft:weakness", "minecraft:strength", "minecraft:slowness",
    "minecraft:leaping", "minecraft:harming", "minecraft:water_breathing", "minecraft:invisibility", NULL,
    "minecraft:awkward", "minecraft:regeneration", "minecraft:swiftness", "minecraft:fire_resistance", "minecraft:poison",
    "minecraft:healing", "minecraft:night_vision", NULL, "minecraft:weakness", "minecraft:strength", "minecraft:slowness",
    "minecraft:leaping", "minecraft:harming", "minecraft:water_breathing", "minecraft:invisibility", NULL,
    "minecraft:thick", "minecraft:strong_regeneration", "minecraft:strong_swiftness", "minecraft:fire_resistance",
    "minecraft:strong_poison", "minecraft:strong_healing", "minecraft:night_vision", NULL, "minecraft:weakness",
    "minecraft:strong_strength", "minecraft:slowness", "minecraft:strong_leaping", "minecraft:strong_harming",
    "minecraft:water_breathing", "minecraft:invisibility", NULL,
    NULL, "minecraft:strong_regeneration", "minecraft:strong_swiftness", "minecraft:fire_resistance",
    "minecraft:strong_poison", "minecraft:strong_healing", "minecraft:night_vision", NULL, "minecraft:weakness",
    "minecraft:strong_strength", "minecraft:slowness", "minecraft:strong_leaping", "minecraft:strong_harming",
    "minecraft:water_breathing", "minecraft:invisibility", NULL,
    "minecraft:mundane", "minecraft:long_regeneration", "minecraft:long_swiftness", "minecraft:long_fire_resistance",
    "minecraft:long_poison", "minecraft:healing", "minecraft:long_night_vision", NULL, "minecraft:long_weakness",
    "minecraft:long_strength", "minecraft:long_slowness", "minecraft:long_leaping", "minecraft:harming",
    "minecraft:long_water_breathing", "minecraft:long_invisibility", NULL,
    "minecraft:awkward", "minecraft:long_regeneration", "minecraft:long_swiftness", "minecraft:long_fire_resistance",
    "minecraft:long_poison", "minecraft:healing", "minecraft:long_night_vision", NULL, "minecraft:long_weakness",
    "minecraft:long_strength", "minecraft:long_slowness", "minecraft:long_leaping", "minecraft:harming",
    "minecraft:long_water_breathing", "minecraft:long_invisibility", NULL,
    "minecraft:thick", "minecraft:regeneration", "minecraft:swiftness", "minecraft:long_fire_resistance",
    "minecraft:poison", "minecraft:strong_healing", "minecraft:long_night_vision", NULL, "minecraft:long_weakness",
    "minecraft:strength", "minecraft:long_slowness", "minecraft:leaping", "minecraft:strong_harming",
    "minecraft:long_water_breathing", "minecraft:long_invisibility", NULL,
    NULL, "minecraft:regeneration", "minecraft:swiftness", "minecraft:long_fire_resistance", "minecraft:poison",
    "minecraft:strong_healing", "minecraft:long_night_vision", NULL, "minecraft:long_weakness", "minecraft:strength",
    "minecraft:long_slowness", "minecraft:leaping", "minecraft:strong_harming", "minecraft:long_water_breathing",
    "minecraft:long_invisibility", NULL};
static Nbt *fix_potion_items(Nbt *t) {
    if (strcmp(get_string(t, "id"), "minecraft:potion")) return t;
    Nbt *tag = get_compound(t, "tag");
    int detached = !tag;
    if (detached) tag = nbt_new(TAG_COMPOUND, "tag");
    int16_t s = get_short(t, "Damage");
    if (!has_key(tag, "Potion", 8)) {
        const char *p = POTION_IDS[s & 0x7F];
        nbt_set_string(tag, "Potion", p ? p : "minecraft:water");
        set_tag(t, "tag", tag);
        detached = 0;
        if ((s & 0x4000) == 16384) nbt_set_string(t, "id", "minecraft:splash_potion");
    }
    if (detached) nbt_free(tag);
    if (s != 0) set_short(t, "Damage", 0);
    return t;
}

/* SpawnEggNames (105) */
static const char *spawn_egg_entity(int i) {
    static const struct { int i; const char *n; } E[] = {
        {1, "Item"}, {2, "XPOrb"}, {7, "ThrownEgg"}, {8, "LeashKnot"}, {9, "Painting"}, {10, "Arrow"}, {11, "Snowball"},
        {12, "Fireball"}, {13, "SmallFireball"}, {14, "ThrownEnderpearl"}, {15, "EyeOfEnderSignal"}, {16, "ThrownPotion"},
        {17, "ThrownExpBottle"}, {18, "ItemFrame"}, {19, "WitherSkull"}, {20, "PrimedTnt"}, {21, "FallingSand"},
        {22, "FireworksRocketEntity"}, {23, "TippedArrow"}, {24, "SpectralArrow"}, {25, "ShulkerBullet"},
        {26, "DragonFireball"}, {30, "ArmorStand"}, {41, "Boat"}, {42, "MinecartRideable"}, {43, "MinecartChest"},
        {44, "MinecartFurnace"}, {45, "MinecartTNT"}, {46, "MinecartHopper"}, {47, "MinecartSpawner"},
        {40, "MinecartCommandBlock"}, {48, "Mob"}, {49, "Monster"}, {50, "Creeper"}, {51, "Skeleton"}, {52, "Spider"},
        {53, "Giant"}, {54, "Zombie"}, {55, "Slime"}, {56, "Ghast"}, {57, "PigZombie"}, {58, "Enderman"},
        {59, "CaveSpider"}, {60, "Silverfish"}, {61, "Blaze"}, {62, "LavaSlime"}, {63, "EnderDragon"}, {64, "WitherBoss"},
        {65, "Bat"}, {66, "Witch"}, {67, "Endermite"}, {68, "Guardian"}, {69, "Shulker"}, {90, "Pig"}, {91, "Sheep"},
        {92, "Cow"}, {93, "Chicken"}, {94, "Squid"}, {95, "Wolf"}, {96, "MushroomCow"}, {97, "SnowMan"}, {98, "Ozelot"},
        {99, "VillagerGolem"}, {100, "EntityHorse"}, {101, "Rabbit"}, {120, "Villager"}, {200, "EnderCrystal"}};
    for (size_t k = 0; k < sizeof E / sizeof E[0]; k++) if (E[k].i == i) return E[k].n;
    return NULL;
}
static Nbt *fix_spawn_egg_names(Nbt *t) {
    if (strcmp(get_string(t, "id"), "minecraft:spawn_egg")) return t;
    Nbt *tag = get_compound(t, "tag");
    int tag_detached = !tag;
    if (tag_detached) tag = nbt_new(TAG_COMPOUND, "tag");
    Nbt *et = get_compound(tag, "EntityTag");
    int et_detached = !et;
    if (et_detached) et = nbt_new(TAG_COMPOUND, "EntityTag");
    int16_t s = get_short(t, "Damage");
    const char *name;
    if (!has_key(et, "id", 8) && (name = spawn_egg_entity(s & 0xFF)) != NULL) {
        nbt_set_string(et, "id", name);
        set_tag(tag, "EntityTag", et);
        set_tag(t, "tag", tag);
        et_detached = tag_detached = 0;
    }
    if (et_detached) nbt_free(et);
    if (tag_detached) nbt_free(tag);
    if (s != 0) set_short(t, "Damage", 0);
    return t;
}

/* MinecartEntityTypes (106) */
static Nbt *fix_minecart_entity_types(Nbt *t) {
    static const char *const TYPES[7] = {"MinecartRideable", "MinecartChest", "MinecartFurnace", "MinecartTNT",
                                         "MinecartSpawner", "MinecartHopper", "MinecartCommandBlock"};
    if (strcmp(get_string(t, "id"), "Minecart")) return t;
    int32_t n = get_int(t, "Type");
    nbt_set_string(t, "id", n > 0 && n < 7 ? TYPES[n] : "MinecartRideable");
    remove_key(t, "Type");
    return t;
}

/* SpawnerEntityTypes (107) */
static Nbt *fix_spawner_entity_types(Nbt *t) {
    if (strcmp(get_string(t, "id"), "MobSpawner")) return t;
    if (has_key(t, "EntityId", 8)) {
        char *id = xstrdup(get_string(t, "EntityId"));
        Nbt *sd = get_compound(t, "SpawnData");
        if (!sd) sd = nbt_new(TAG_COMPOUND, "SpawnData");
        nbt_set_string(sd, "id", id[0] ? id : "Pig");
        set_tag(t, "SpawnData", sd);
        remove_key(t, "EntityId");
        free(id);
    }
    if (has_key(t, "SpawnPotentials", 9)) {
        Nbt *l = get_list(t, "SpawnPotentials", 10);
        for (int i = 0; i < list_count(l); i++) {
            Nbt *e = l->children[i];
            if (!has_key(e, "Type", 8)) continue;
            Nbt *props = get_compound(e, "Properties");
            if (props) detach_key(e, "Properties");
            else props = nbt_new(TAG_COMPOUND, NULL);
            nbt_set_string(props, "id", get_string(e, "Type"));
            set_tag(e, "Entity", props);
            remove_key(e, "Type");
            remove_key(e, "Properties");
        }
    }
    return t;
}

/* StringToUUID (108): UUID.fromString (Java 8: five "-" separated parts, each Long.decode("0x" + part)) */
static int decode_hex_long(const char *s, size_t n, uint64_t *out) {
    if (!n || s[0] == '-' || s[0] == '+') return 0;
    uint64_t v = 0;
    for (size_t i = 0; i < n; i++) {
        int c = (unsigned char)s[i], d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else return 0;
        if (v > (UINT64_C(0x7FFFFFFFFFFFFFFF) - (uint64_t)d) / 16) return 0;
        v = v * 16 + (uint64_t)d;
    }
    *out = v;
    return 1;
}
static Nbt *fix_string_to_uuid(Nbt *t) {
    if (!has_key(t, "UUID", 8)) return t;
    const char *s = get_string(t, "UUID");
    size_t start[5] = {0}, len[5] = {0}, p = 0;
    int parts = 0, last_nonempty = -1;
    for (;;) {                                               /* String.split("-"): trailing empty strings dropped */
        const char *d = strchr(s + p, '-');
        size_t e = d ? (size_t)(d - s) : strlen(s);
        if (parts < 5) { start[parts] = p; len[parts] = e - p; }
        if (e > p) last_nonempty = parts;
        parts++;
        if (!d) break;
        p = e + 1;
    }
    if (parts > 1) parts = last_nonempty + 1;                /* (no '-' at all: the string itself, even if empty) */
    uint64_t d[5];
    if (parts != 5) { g_failed = 1; return t; }
    for (int i = 0; i < 5; i++) if (!decode_hex_long(s + start[i], len[i], &d[i])) { g_failed = 1; return t; }
    uint64_t most = ((d[0] << 16 | d[1]) << 16) | d[2];
    uint64_t least = d[3] << 48 | d[4];
    set_long(t, "UUIDMost", (int64_t)most);
    set_long(t, "UUIDLeast", (int64_t)least);
    return t;
}

/* EntityHealth (109) */
static Nbt *fix_entity_health(Nbt *t) {
    static const char *const LIST[] = {"ArmorStand", "Bat", "Blaze", "CaveSpider", "Chicken", "Cow", "Creeper",
        "EnderDragon", "Enderman", "Endermite", "EntityHorse", "Ghast", "Giant", "Guardian", "LavaSlime", "MushroomCow",
        "Ozelot", "Pig", "PigZombie", "Rabbit", "Sheep", "Shulker", "Silverfish", "Skeleton", "Slime", "SnowMan",
        "Spider", "Squid", "Villager", "VillagerGolem", "Witch", "WitherBoss", "Wolf", "Zombie"};
    const char *id = get_string(t, "id");
    int found = 0;
    for (size_t i = 0; i < sizeof LIST / sizeof LIST[0] && !found; i++) found = !strcmp(LIST[i], id);
    if (!found) return t;
    float f;
    if (has_key(t, "HealF", 99)) { f = get_float(t, "HealF"); remove_key(t, "HealF"); }
    else if (has_key(t, "Health", 99)) f = get_float(t, "Health");
    else return t;
    set_float(t, "Health", f);
    return t;
}

/* HorseSaddle (110) */
static Nbt *fix_horse_saddle(Nbt *t) {
    if (strcmp(get_string(t, "id"), "EntityHorse") || has_key(t, "SaddleItem", 10) || !get_bool(t, "Saddle")) return t;
    Nbt *s = nbt_new(TAG_COMPOUND, "SaddleItem");
    nbt_set_string(s, "id", "minecraft:saddle");
    set_byte(s, "Count", 1);
    set_short(s, "Damage", 0);
    set_tag(t, "SaddleItem", s);
    remove_key(t, "Saddle");
    return t;
}

/* PaintingDirection (111): EnumFacing.byHorizontalIndex -> SOUTH, WEST, NORTH, EAST */
static Nbt *fix_painting_direction(Nbt *t) {
    static const int DX[4] = {0, -1, 0, 1}, DZ[4] = {1, 0, -1, 0};
    const char *id = get_string(t, "id");
    int painting = !strcmp(id, "Painting"), frame = !strcmp(id, "ItemFrame");
    if ((!painting && !frame) || has_key(t, "Facing", 99)) return t;
    int f;
    if (has_key(t, "Direction", 99)) {
        int b = get_byte(t, "Direction");
        f = abs(b % 4);
        set_int(t, "TileX", (int32_t)((uint32_t)get_int(t, "TileX") + (uint32_t)DX[f]));
        set_int(t, "TileY", get_int(t, "TileY"));
        set_int(t, "TileZ", (int32_t)((uint32_t)get_int(t, "TileZ") + (uint32_t)DZ[f]));
        remove_key(t, "Direction");
        if (frame && has_key(t, "ItemRotation", 99)) set_byte(t, "ItemRotation", (int8_t)(get_byte(t, "ItemRotation") * 2));
    } else {
        f = abs(get_byte(t, "Dir") % 4);
        remove_key(t, "Dir");
    }
    set_byte(t, "Facing", f);
    return t;
}

/* RedundantChanceTags (113) */
static Nbt *fix_redundant_chance_tags(Nbt *t) {
    Nbt *l;
    if (has_key(t, "HandDropChances", 9) && list_count(l = get_list(t, "HandDropChances", 5)) == 2 &&
        list_float_at(l, 0) == 0.0f && list_float_at(l, 1) == 0.0f)
        remove_key(t, "HandDropChances");
    if (has_key(t, "ArmorDropChances", 9) && list_count(l = get_list(t, "ArmorDropChances", 5)) == 4 &&
        list_float_at(l, 0) == 0.0f && list_float_at(l, 1) == 0.0f && list_float_at(l, 2) == 0.0f && list_float_at(l, 3) == 0.0f)
        remove_key(t, "ArmorDropChances");
    return t;
}

/* RidingToPassengers (135): the rider moves into its vehicle's Passengers; returns the outermost vehicle */
static Nbt *fix_riding_to_passengers(Nbt *t) {
    while (has_key(t, "Riding", 10)) {
        Nbt *vehicle = detach_key(t, "Riding");
        Nbt *l = nbt_new(TAG_LIST, "Passengers");
        free(t->name); t->name = NULL;
        list_append(l, t);
        set_tag(vehicle, "Passengers", l);
        t = vehicle;
    }
    return t;
}

/* ArmorStandSilent (147) */
static Nbt *fix_armor_stand_silent(Nbt *t) {
    if (!strcmp(get_string(t, "id"), "ArmorStand") && get_bool(t, "Silent") && !get_bool(t, "Marker")) remove_key(t, "Silent");
    return t;
}

/* BookPagesStrictJSON (165) */
static Nbt *fix_book_pages_strict_json(Nbt *t) {
    if (strcmp(get_string(t, "id"), "minecraft:written_book")) return t;
    Nbt *tag = get_compound(t, "tag");
    if (!tag || !has_key(tag, "pages", 9)) return t;
    Nbt *l = get_list(tag, "pages", 8);
    if (!l) { set_tag(tag, "pages", nbt_new(TAG_LIST, "pages")); return t; }   /* a detached empty list is set */
    for (int i = 0; i < l->count; i++) {
        Nbt *p = l->children[i];
        int ok;
        char *j = datafix_strict_json(p->str ? p->str : "", &ok);
        if (!ok) g_failed = 1;
        free(p->str);
        p->str = j;
    }
    return t;
}

/* CookedFishIDTypo (502) */
static Nbt *fix_cooked_fish_id_typo(Nbt *t) {
    if (has_key(t, "id", 8) && rl_equals(get_string(t, "id"), "minecraft:cooked_fished")) nbt_set_string(t, "id", "minecraft:cooked_fish");
    return t;
}

/* ZombieProfToType (502) */
static int villager_profession(int n) { return n < 0 || n >= 6 ? -1 : n; }
static Nbt *fix_zombie_prof_to_type(Nbt *t) {
    if (strcmp(get_string(t, "id"), "Zombie") || !get_bool(t, "IsVillager")) return t;
    if (!has_key(t, "ZombieType", 99)) {
        int n = -1;
        if (has_key(t, "VillagerProfession", 99)) n = villager_profession(get_int(t, "VillagerProfession"));
        if (n == -1) {
            if (!g_rand_seeded) datafix_seed_random((int64_t)time(NULL) ^ (int64_t)clock() ^ INT64_C(8682522807148012));
            n = villager_profession(jr_next_int_n(&g_rand, 6));
        }
        set_int(t, "ZombieType", n);
    }
    remove_key(t, "IsVillager");
    return t;
}

/* ElderGuardianSplit (700) */
static Nbt *fix_elder_guardian_split(Nbt *t) {
    if (strcmp(get_string(t, "id"), "Guardian")) return t;
    if (get_bool(t, "Elder")) nbt_set_string(t, "id", "ElderGuardian");
    remove_key(t, "Elder");
    return t;
}

/* SkeletonSplit (701) */
static Nbt *fix_skeleton_split(Nbt *t) {
    if (strcmp(get_string(t, "id"), "Skeleton")) return t;
    int32_t n = get_int(t, "SkeletonType");
    if (n == 1) nbt_set_string(t, "id", "WitherSkeleton");
    else if (n == 2) nbt_set_string(t, "id", "Stray");
    remove_key(t, "SkeletonType");
    return t;
}

/* ZombieSplit (702) */
static Nbt *fix_zombie_split(Nbt *t) {
    if (strcmp(get_string(t, "id"), "Zombie")) return t;
    int32_t n = get_int(t, "ZombieType");
    if (n >= 1 && n <= 5) { nbt_set_string(t, "id", "ZombieVillager"); set_int(t, "Profession", n - 1); }
    else if (n == 6) nbt_set_string(t, "id", "Husk");
    remove_key(t, "ZombieType");
    return t;
}

/* HorseSplit (703) */
static Nbt *fix_horse_split(Nbt *t) {
    static const char *const NAMES[5] = {"Horse", "Donkey", "Mule", "ZombieHorse", "SkeletonHorse"};
    if (strcmp(get_string(t, "id"), "EntityHorse")) return t;
    int32_t n = get_int(t, "Type");
    nbt_set_string(t, "id", n >= 1 && n <= 4 ? NAMES[n] : NAMES[0]);
    remove_key(t, "Type");
    return t;
}

/* EntityId (704) / TileEntityId (704) */
static const char *const ENTITY_ID_MAP[][2] = {
    {"AreaEffectCloud", "minecraft:area_effect_cloud"}, {"ArmorStand", "minecraft:armor_stand"}, {"Arrow", "minecraft:arrow"},
    {"Bat", "minecraft:bat"}, {"Blaze", "minecraft:blaze"}, {"Boat", "minecraft:boat"}, {"CaveSpider", "minecraft:cave_spider"},
    {"Chicken", "minecraft:chicken"}, {"Cow", "minecraft:cow"}, {"Creeper", "minecraft:creeper"}, {"Donkey", "minecraft:donkey"},
    {"DragonFireball", "minecraft:dragon_fireball"}, {"ElderGuardian", "minecraft:elder_guardian"},
    {"EnderCrystal", "minecraft:ender_crystal"}, {"EnderDragon", "minecraft:ender_dragon"}, {"Enderman", "minecraft:enderman"},
    {"Endermite", "minecraft:endermite"}, {"EyeOfEnderSignal", "minecraft:eye_of_ender_signal"},
    {"FallingSand", "minecraft:falling_block"}, {"Fireball", "minecraft:fireball"},
    {"FireworksRocketEntity", "minecraft:fireworks_rocket"}, {"Ghast", "minecraft:ghast"}, {"Giant", "minecraft:giant"},
    {"Guardian", "minecraft:guardian"}, {"Horse", "minecraft:horse"}, {"Husk", "minecraft:husk"}, {"Item", "minecraft:item"},
    {"ItemFrame", "minecraft:item_frame"}, {"LavaSlime", "minecraft:magma_cube"}, {"LeashKnot", "minecraft:leash_knot"},
    {"MinecartChest", "minecraft:chest_minecart"}, {"MinecartCommandBlock", "minecraft:commandblock_minecart"},
    {"MinecartFurnace", "minecraft:furnace_minecart"}, {"MinecartHopper", "minecraft:hopper_minecart"},
    {"MinecartRideable", "minecraft:minecart"}, {"MinecartSpawner", "minecraft:spawner_minecart"},
    {"MinecartTNT", "minecraft:tnt_minecart"}, {"Mule", "minecraft:mule"}, {"MushroomCow", "minecraft:mooshroom"},
    {"Ozelot", "minecraft:ocelot"}, {"Painting", "minecraft:painting"}, {"Pig", "minecraft:pig"},
    {"PigZombie", "minecraft:zombie_pigman"}, {"PolarBear", "minecraft:polar_bear"}, {"PrimedTnt", "minecraft:tnt"},
    {"Rabbit", "minecraft:rabbit"}, {"Sheep", "minecraft:sheep"}, {"Shulker", "minecraft:shulker"},
    {"ShulkerBullet", "minecraft:shulker_bullet"}, {"Silverfish", "minecraft:silverfish"}, {"Skeleton", "minecraft:skeleton"},
    {"SkeletonHorse", "minecraft:skeleton_horse"}, {"Slime", "minecraft:slime"}, {"SmallFireball", "minecraft:small_fireball"},
    {"SnowMan", "minecraft:snowman"}, {"Snowball", "minecraft:snowball"}, {"SpectralArrow", "minecraft:spectral_arrow"},
    {"Spider", "minecraft:spider"}, {"Squid", "minecraft:squid"}, {"Stray", "minecraft:stray"}, {"ThrownEgg", "minecraft:egg"},
    {"ThrownEnderpearl", "minecraft:ender_pearl"}, {"ThrownExpBottle", "minecraft:xp_bottle"},
    {"ThrownPotion", "minecraft:potion"}, {"Villager", "minecraft:villager"}, {"VillagerGolem", "minecraft:villager_golem"},
    {"Witch", "minecraft:witch"}, {"WitherBoss", "minecraft:wither"}, {"WitherSkeleton", "minecraft:wither_skeleton"},
    {"WitherSkull", "minecraft:wither_skull"}, {"Wolf", "minecraft:wolf"}, {"XPOrb", "minecraft:xp_orb"},
    {"Zombie", "minecraft:zombie"}, {"ZombieHorse", "minecraft:zombie_horse"}, {"ZombieVillager", "minecraft:zombie_villager"}};
static const char *const TILE_ENTITY_ID_MAP[][2] = {
    {"Airportal", "minecraft:end_portal"}, {"Banner", "minecraft:banner"}, {"Beacon", "minecraft:beacon"},
    {"Cauldron", "minecraft:brewing_stand"}, {"Chest", "minecraft:chest"}, {"Comparator", "minecraft:comparator"},
    {"Control", "minecraft:command_block"}, {"DLDetector", "minecraft:daylight_detector"}, {"Dropper", "minecraft:dropper"},
    {"EnchantTable", "minecraft:enchanting_table"}, {"EndGateway", "minecraft:end_gateway"},
    {"EnderChest", "minecraft:ender_chest"}, {"FlowerPot", "minecraft:flower_pot"}, {"Furnace", "minecraft:furnace"},
    {"Hopper", "minecraft:hopper"}, {"MobSpawner", "minecraft:mob_spawner"}, {"Music", "minecraft:noteblock"},
    {"Piston", "minecraft:piston"}, {"RecordPlayer", "minecraft:jukebox"}, {"Sign", "minecraft:sign"},
    {"Skull", "minecraft:skull"}, {"Structure", "minecraft:structure_block"}, {"Trap", "minecraft:dispenser"}};
static const char *map_lookup(const char *const (*map)[2], size_t n, const char *key) {
    for (size_t i = 0; i < n; i++) if (!strcmp(map[i][0], key)) return map[i][1];
    return NULL;
}
static Nbt *fix_entity_id(Nbt *t) {
    const char *s = map_lookup(ENTITY_ID_MAP, sizeof ENTITY_ID_MAP / sizeof ENTITY_ID_MAP[0], get_string(t, "id"));
    if (s) nbt_set_string(t, "id", s);
    return t;
}
static Nbt *fix_tile_entity_id(Nbt *t) {
    const char *s = map_lookup(TILE_ENTITY_ID_MAP, sizeof TILE_ENTITY_ID_MAP / sizeof TILE_ENTITY_ID_MAP[0], get_string(t, "id"));
    if (s) nbt_set_string(t, "id", s);
    return t;
}

/* BannerItemColor (804) */
static Nbt *fix_banner_item_color(Nbt *t) {
    Nbt *tag, *bet;
    if (strcmp(get_string(t, "id"), "minecraft:banner") || !(tag = get_compound(t, "tag")) ||
        !(bet = get_compound(tag, "BlockEntityTag")) || !has_key(bet, "Base", 99)) return t;
    set_short(t, "Damage", get_short(bet, "Base") & 0xF);
    Nbt *disp = get_compound(tag, "display"), *lore;
    if (disp && has_key(disp, "Lore", 9) && list_count(lore = get_list(disp, "Lore", 8)) == 1 &&
        !strcmp(lore->children[0]->str ? lore->children[0]->str : "", "(+NBT)")) return t;
    remove_key(bet, "Base");
    if (bet->count == 0) remove_key(tag, "BlockEntityTag");
    if (tag->count == 0) remove_key(t, "tag");
    return t;
}

/* PotionWater (806) */
static Nbt *fix_potion_water(Nbt *t) {
    const char *id = get_string(t, "id");
    if (strcmp(id, "minecraft:potion") && strcmp(id, "minecraft:splash_potion") && strcmp(id, "minecraft:lingering_potion") &&
        strcmp(id, "minecraft:tipped_arrow")) return t;
    Nbt *tag = get_compound(t, "tag");
    int detached = !tag;
    if (detached) tag = nbt_new(TAG_COMPOUND, "tag");
    if (!has_key(tag, "Potion", 8)) nbt_set_string(tag, "Potion", "minecraft:water");
    if (!has_key(t, "tag", 10)) { set_tag(t, "tag", tag); detached = 0; }
    if (detached) nbt_free(tag);
    return t;
}

/* ShulkerBoxEntityColor (808) */
static Nbt *fix_shulker_box_entity_color(Nbt *t) {
    if (!strcmp(get_string(t, "id"), "minecraft:shulker") && !has_key(t, "Color", 99)) set_byte(t, "Color", 10);
    return t;
}

/* ShulkerBoxItemColor (813) */
static Nbt *fix_shulker_box_item_color(Nbt *t) {
    static const char *const NAMES[16] = {"minecraft:white_shulker_box", "minecraft:orange_shulker_box",
        "minecraft:magenta_shulker_box", "minecraft:light_blue_shulker_box", "minecraft:yellow_shulker_box",
        "minecraft:lime_shulker_box", "minecraft:pink_shulker_box", "minecraft:gray_shulker_box",
        "minecraft:silver_shulker_box", "minecraft:cyan_shulker_box", "minecraft:purple_shulker_box",
        "minecraft:blue_shulker_box", "minecraft:brown_shulker_box", "minecraft:green_shulker_box",
        "minecraft:red_shulker_box", "minecraft:black_shulker_box"};
    Nbt *tag, *bet;
    if (strcmp(get_string(t, "id"), "minecraft:shulker_box") || !(tag = get_compound(t, "tag")) ||
        !(bet = get_compound(tag, "BlockEntityTag"))) return t;
    if (list_count(get_list(bet, "Items", 10)) == 0) remove_key(bet, "Items");
    int32_t n = get_int(bet, "Color");
    remove_key(bet, "Color");
    if (bet->count == 0) remove_key(tag, "BlockEntityTag");
    if (tag->count == 0) remove_key(t, "tag");
    if (n % 16 < 0) { g_failed = 1; return t; }               /* NAMES_BY_COLOR[n % 16]: ArrayIndexOutOfBounds */
    nbt_set_string(t, "id", NAMES[n % 16]);
    return t;
}

/* ShulkerBoxTileColor (813): compares with the entity id, so a shulker box tile entity never matches (vanilla) */
static Nbt *fix_shulker_box_tile_color(Nbt *t) {
    if (!strcmp(get_string(t, "id"), "minecraft:shulker")) remove_key(t, "Color");
    return t;
}

/* TotemItemRename (820) */
static Nbt *fix_totem_item_rename(Nbt *t) {
    if (!strcmp(get_string(t, "id"), "minecraft:totem")) nbt_set_string(t, "id", "minecraft:totem_of_undying");
    return t;
}

/* AddBedTileEntity (1125): a "bed" tile entity for every block id 26 in Sections.Blocks (Add is ignored) */
static Nbt *fix_add_bed_tile_entity(Nbt *t) {
    Nbt *lvl = get_compound(t, "Level");
    if (!lvl) return t;
    int32_t xp = get_int(lvl, "xPos"), zp = get_int(lvl, "zPos");
    Nbt *tes = get_list(lvl, "TileEntities", 10);             /* NULL: appended to a detached list, i.e. lost */
    Nbt *secs = get_list(lvl, "Sections", 10);
    for (int i = 0; i < list_count(secs); i++) {
        Nbt *s = secs->children[i];
        int8_t y = get_byte(s, "Y");
        Nbt *blocks = nbt_get(s, "Blocks");
        if (!blocks || blocks->type != TAG_BYTE_ARRAY) continue;
        for (int j = 0; j < blocks->count; j++) {
            if (blocks->bytes[j] != 26) continue;               /* (b & 0xFF) << 4 == 416 */
            if (!tes) continue;
            Nbt *te = nbt_new(TAG_COMPOUND, NULL);
            nbt_set_string(te, "id", "bed");
            set_int(te, "x", (int32_t)((uint32_t)(j & 15) + ((uint32_t)xp << 4)));
            set_int(te, "y", (int32_t)((uint32_t)(j >> 8 & 15) + ((uint32_t)(int32_t)y << 4)));
            set_int(te, "z", (int32_t)((uint32_t)(j >> 4 & 15) + ((uint32_t)zp << 4)));
            list_append(tes, te);
        }
    }
    return t;
}

/* BedItemColor (1125) */
static Nbt *fix_bed_item_color(Nbt *t) {
    if (!strcmp(get_string(t, "id"), "minecraft:bed") && get_short(t, "Damage") == 0) set_short(t, "Damage", 14);  /* RED */
    return t;
}

/* ================================================================== DataFixer */
typedef struct Walker Walker;
typedef Nbt *(*WalkFn)(const Walker *wk, Nbt *t, int n);
struct Walker { WalkFn fn; const char *key; const char *tags[3]; };
typedef struct { int version; FixFn fn; } Fix;

#define MAX_FIXES 24
#define MAX_WALKERS 112
static Fix g_fixes[DF_TYPE_COUNT][MAX_FIXES];
static int g_nfixes[DF_TYPE_COUNT];
static Walker g_walkers[DF_TYPE_COUNT][MAX_WALKERS];
static int g_nwalkers[DF_TYPE_COUNT];
static int g_ready;

/* ---- the mods' fixers (datafix.h; Forge's CompoundDataFixer) ----
 * The versions the data being processed gives each mod (its root's ForgeDataVersion) are read once by the outermost
 * call and hold for the nested data the walkers reach, as CompoundDataFixer.process's IDataFixerData holder does. */
#define DF_MAX_MODS 256
typedef struct { char mod[64]; int version; DfModFixFn fn; void *ctx; } DfMod;
static DfMod g_df_mods[DF_MAX_MODS];
static int g_df_mod_count;
static int g_df_data_ver[DF_MAX_MODS];   /* per mod: the version the data in hand was written with, -1 none */
typedef struct { DfType type; DfModWalkFn fn; void *ctx; } DfModWalker;
static DfModWalker g_df_walkers[64];
static int g_df_walker_count;
static int g_df_cur_n, g_df_busy;           /* the data's vanilla version, while a fixing is under way */
static int g_df_order[DF_MAX_MODS + 1], g_df_order_count = -1;   /* df_mod_order */
static int g_df_mc_ver;                     /* ForgeDataVersion's "minecraft", -2 when it has none */

void datafix_mod_walker(DfType type, DfModWalkFn fn, void *ctx) {
    if (g_df_walker_count < 64 && type < DF_TYPE_COUNT) g_df_walkers[g_df_walker_count++] = (DfModWalker){type, fn, ctx};
}

int datafix_mod_init(const char *mod, int version, DfModFixFn fn, void *ctx, const char **err) {
    if (!mod || !*mod || strlen(mod) >= sizeof g_df_mods[0].mod) { if (err) *err = "a mod id of 1 to 63 characters"; return 0; }
    for (const char *c = mod; *c; c++)
        if (*c >= 'A' && *c <= 'Z') { if (err) *err = "Mod ID is not lower case"; return 0; }   /* validateModId */
    if (!strcmp(mod, "minecraft")) { if (err) *err = "minecraft is vanilla's fixer"; return 0; }
    for (int i = 0; i < g_df_mod_count; i++)
        if (!strcmp(g_df_mods[i].mod, mod)) { if (err) *err = "a data fixer for that mod is already initialized"; return 0; }
    if (g_df_mod_count >= DF_MAX_MODS) { if (err) *err = "too many mod data fixers"; return 0; }
    DfMod *m = &g_df_mods[g_df_mod_count++];
    snprintf(m->mod, sizeof m->mod, "%s", mod);
    m->version = version;
    m->fn = fn;
    m->ctx = ctx;
    g_df_order_count = -1;
    return 1;
}
void datafix_mod_clear(void) { g_df_mod_count = 0; g_df_walker_count = 0; g_df_order_count = -1; }

/* The order CompoundDataFixer.process walks its modFixers in: a java.util.HashMap<String, ModFixs> holding vanilla's
 * ("minecraft", put by the constructor) and then each mod's in init order. Its iteration runs the table's buckets in
 * index order (String.hashCode spread by h ^ h >>> 16, masked by the capacity: 16, doubled each time the size passes
 * three quarters of it), each bucket's entries in the order they were put (a resize splits a bucket keeping that
 * order). -1 in the result stands for "minecraft". */
static void df_mod_order(void) {
    if (g_df_order_count == g_df_mod_count + 1) return;
    int n = g_df_mod_count + 1, cap = 16;
    while (n > cap * 3 / 4) cap *= 2;
    int bucket[DF_MAX_MODS + 1];
    for (int k = 0; k < n; k++) {
        uint32_t h = (uint32_t)java_string_hash(k == 0 ? "minecraft" : g_df_mods[k - 1].mod);
        bucket[k] = (int)((h ^ h >> 16) & (uint32_t)(cap - 1));
        g_df_order[k] = k - 1;
    }
    for (int i = 1; i < n; i++) {   /* a stable insertion sort by bucket */
        int v = g_df_order[i], b = bucket[v + 1], j = i - 1;
        while (j >= 0 && bucket[g_df_order[j] + 1] > b) { g_df_order[j + 1] = g_df_order[j]; j--; }
        g_df_order[j + 1] = v;
    }
    g_df_order_count = n;
}
int datafix_mod_count(void) { return g_df_mod_count; }
int datafix_mod_version(const char *mod) {
    for (int i = 0; i < g_df_mod_count; i++) if (!strcmp(g_df_mods[i].mod, mod)) return g_df_mods[i].version;
    return -1;
}

void datafix_write_versions(Nbt *root) {
    if (!g_df_mod_count || !root || root->type != TAG_COMPOUND) return;
    Nbt *sub = nbt_new(TAG_COMPOUND, "ForgeDataVersion");
    nbt_set_int(sub, TAG_INT, "minecraft", DATAFIX_VERSION);
    for (int i = 0; i < g_df_mod_count; i++) nbt_set_int(sub, TAG_INT, g_df_mods[i].mod, g_df_mods[i].version);
    nbt_add(root, sub);
}

/* CompoundDataFixer.getVersions: the data's ForgeDataVersion, -1 for a mod it does not name; 1 when a mod is due */
static int df_read_versions(const Nbt *root) {
    const Nbt *sub = g_df_mod_count && has_key(root, "ForgeDataVersion", 10) ? nbt_get(root, "ForgeDataVersion") : NULL;
    int due = 0;
    /* getVersions puts DataVersion as "minecraft" and then every key of ForgeDataVersion, its "minecraft" included */
    g_df_mc_ver = has_key(sub, "minecraft", 99) ? get_int(sub, "minecraft") : -2;
    for (int i = 0; i < g_df_mod_count; i++) {
        g_df_data_ver[i] = has_key(sub, g_df_mods[i].mod, 99) ? get_int(sub, g_df_mods[i].mod) : -1;
        if (g_df_data_ver[i] < g_df_mods[i].version) due = 1;
    }
    return due;
}

/* every walker of the type: vanilla's (registered by createFixer) and then the mods' (registerWalker), one list */
static Nbt *run_walkers(DfType type, Nbt *t, int n) {
    for (int i = 0; i < g_nwalkers[type]; i++) t = g_walkers[type][i].fn(&g_walkers[type][i], t, n);
    for (int i = 0; i < g_df_walker_count; i++) if (g_df_walkers[i].type == type) g_df_walkers[i].fn(g_df_walkers[i].ctx, type, t);
    return t;
}

/* DataFixer.process, and with mods CompoundDataFixer's holder.process: for each fixer in modFixers' order (vanilla's
 * among them) whose data is older than it, its fixes of the type newer than that (ModFixs.getFixes,
 * fix.getFixVersion() > ver) and then every walker of the type - the walkers run once per out-of-date fixer, and a
 * walker's nested data goes through this same loop */
static Nbt *process(DfType type, Nbt *t, int n) {
    if (!g_df_mod_count) {
        if (n < DATAFIX_VERSION) {
            for (int i = 0; i < g_nfixes[type]; i++) if (g_fixes[type][i].version > n) t = g_fixes[type][i].fn(t);
            t = run_walkers(type, t, n);
        }
        return t;
    }
    df_mod_order();
    for (int k = 0; k < g_df_order_count; k++) {
        int i = g_df_order[k];
        if (i < 0) {
            if (n >= DATAFIX_VERSION) continue;
            for (int f = 0; f < g_nfixes[type]; f++) if (g_fixes[type][f].version > n) t = g_fixes[type][f].fn(t);
        } else {
            if (g_df_data_ver[i] >= g_df_mods[i].version) continue;
            if (g_df_mods[i].fn) g_df_mods[i].fn(g_df_mods[i].ctx, g_df_mods[i].mod, type, t, g_df_data_ver[i]);   /* in place */
        }
        t = run_walkers(type, t, n);
    }
    return t;
}
/* list.set(i, process(...)) / compound.setTag(key, process(...)): the result takes the slot (and its name) */
static void process_slot(DfType type, Nbt **slot, int n) {
    Nbt *old = *slot;
    char *name = old->name;
    old->name = NULL;
    Nbt *r = process(type, old, n);
    free(r->name);
    r->name = name;
    *slot = r;
}
/* process(...) with the result ignored: the node keeps its place, a vehicle wrapped around it is dropped */
static void process_keep(DfType type, Nbt *node, int n) {
    char *name = node->name;
    node->name = NULL;
    Nbt *r = process(type, node, n);
    if (r != node) { detach_node(r, node); nbt_free(r); }
    node->name = name;
}
/* DataFixesManager.processItemStack / processInventory */
static void process_item_stack(Nbt *t, int n, const char *key) {
    if (has_key(t, key, 10)) process_slot(DF_ITEM_INSTANCE, key_slot(t, key), n);
}
static void process_inventory(Nbt *t, int n, const char *key) {
    if (!has_key(t, key, 9)) return;
    Nbt *l = get_list(t, key, 10);
    for (int i = 0; i < list_count(l); i++) process_slot(DF_ITEM_INSTANCE, &l->children[i], n);
}
static void process_list_key(Nbt *c, const char *key, DfType type, int n) {
    if (!has_key(c, key, 9)) return;
    Nbt *l = get_list(c, key, 10);
    for (int i = 0; i < list_count(l); i++) process_slot(type, &l->children[i], n);
}
static void process_compound_key(Nbt *c, const char *key, DfType type, int n) {
    if (has_key(c, key, 10)) process_slot(type, key_slot(c, key), n);
}
/* getCompoundTag(key) (a fresh one when absent or of another type) -> process -> setTag(key, result) */
static void process_ensure_key(Nbt *c, const char *key, DfType type, int n) {
    if (!get_compound(c, key)) nbt_add(c, nbt_new(TAG_COMPOUND, key));
    process_slot(type, key_slot(c, key), n);
}

/* WorldInfo.registerFixes */
static Nbt *walk_level(const Walker *wk, Nbt *t, int n) { process_compound_key(t, "Player", DF_PLAYER, n); return t; }
/* EntityPlayerMP.registerFixesPlayerMP */
static Nbt *walk_player_mp(const Walker *wk, Nbt *t, int n) {
    Nbt *rv = get_compound(t, "RootVehicle");
    if (rv) process_compound_key(rv, "Entity", DF_ENTITY, n);
    return t;
}
/* EntityPlayer.registerFixesPlayer */
static Nbt *walk_player(const Walker *wk, Nbt *t, int n) {
    process_inventory(t, n, "Inventory");
    process_inventory(t, n, "EnderItems");
    process_compound_key(t, "ShoulderEntityLeft", DF_ENTITY, n);
    process_compound_key(t, "ShoulderEntityRight", DF_ENTITY, n);
    return t;
}
/* AnvilChunkLoader.registerFixes */
static Nbt *walk_chunk(const Walker *wk, Nbt *t, int n) {
    Nbt *lvl = get_compound(t, "Level");
    if (lvl) {
        process_list_key(lvl, "Entities", DF_ENTITY, n);
        process_list_key(lvl, "TileEntities", DF_BLOCK_ENTITY, n);
    }
    return t;
}
/* walkers.BlockEntityTag */
static const char *block_entity_id(int n, const char *item) {
    static const char *const OLD[][2] = {
        {"minecraft:furnace", "Furnace"}, {"minecraft:lit_furnace", "Furnace"}, {"minecraft:chest", "Chest"},
        {"minecraft:trapped_chest", "Chest"}, {"minecraft:ender_chest", "EnderChest"}, {"minecraft:jukebox", "RecordPlayer"},
        {"minecraft:dispenser", "Trap"}, {"minecraft:dropper", "Dropper"}, {"minecraft:sign", "Sign"},
        {"minecraft:mob_spawner", "MobSpawner"}, {"minecraft:noteblock", "Music"}, {"minecraft:brewing_stand", "Cauldron"},
        {"minecraft:enhanting_table", "EnchantTable"}, {"minecraft:command_block", "CommandBlock"},
        {"minecraft:beacon", "Beacon"}, {"minecraft:skull", "Skull"}, {"minecraft:daylight_detector", "DLDetector"},
        {"minecraft:hopper", "Hopper"}, {"minecraft:banner", "Banner"}, {"minecraft:flower_pot", "FlowerPot"},
        {"minecraft:repeating_command_block", "CommandBlock"}, {"minecraft:chain_command_block", "CommandBlock"},
        {"minecraft:standing_sign", "Sign"}, {"minecraft:wall_sign", "Sign"}, {"minecraft:piston_head", "Piston"},
        {"minecraft:daylight_detector_inverted", "DLDetector"}, {"minecraft:unpowered_comparator", "Comparator"},
        {"minecraft:powered_comparator", "Comparator"}, {"minecraft:wall_banner", "Banner"},
        {"minecraft:standing_banner", "Banner"}, {"minecraft:structure_block", "Structure"},
        {"minecraft:end_portal", "Airportal"}, {"minecraft:end_gateway", "EndGateway"}, {"minecraft:shield", "Shield"}};
    static const char *const NEW[][2] = {
        {"minecraft:furnace", "minecraft:furnace"}, {"minecraft:lit_furnace", "minecraft:furnace"},
        {"minecraft:chest", "minecraft:chest"}, {"minecraft:trapped_chest", "minecraft:chest"},
        {"minecraft:ender_chest", "minecraft:enderchest"}, {"minecraft:jukebox", "minecraft:jukebox"},
        {"minecraft:dispenser", "minecraft:dispenser"}, {"minecraft:dropper", "minecraft:dropper"},
        {"minecraft:sign", "minecraft:sign"}, {"minecraft:mob_spawner", "minecraft:mob_spawner"},
        {"minecraft:noteblock", "minecraft:noteblock"}, {"minecraft:brewing_stand", "minecraft:brewing_stand"},
        {"minecraft:enhanting_table", "minecraft:enchanting_table"}, {"minecraft:command_block", "minecraft:command_block"},
        {"minecraft:beacon", "minecraft:beacon"}, {"minecraft:skull", "minecraft:skull"},
        {"minecraft:daylight_detector", "minecraft:daylight_detector"}, {"minecraft:hopper", "minecraft:hopper"},
        {"minecraft:banner", "minecraft:banner"}, {"minecraft:flower_pot", "minecraft:flower_pot"},
        {"minecraft:repeating_command_block", "minecraft:command_block"},
        {"minecraft:chain_command_block", "minecraft:command_block"}, {"minecraft:shulker_box", "minecraft:shulker_box"},
        {"minecraft:white_shulker_box", "minecraft:shulker_box"}, {"minecraft:orange_shulker_box", "minecraft:shulker_box"},
        {"minecraft:magenta_shulker_box", "minecraft:shulker_box"}, {"minecraft:light_blue_shulker_box", "minecraft:shulker_box"},
        {"minecraft:yellow_shulker_box", "minecraft:shulker_box"}, {"minecraft:lime_shulker_box", "minecraft:shulker_box"},
        {"minecraft:pink_shulker_box", "minecraft:shulker_box"}, {"minecraft:gray_shulker_box", "minecraft:shulker_box"},
        {"minecraft:silver_shulker_box", "minecraft:shulker_box"}, {"minecraft:cyan_shulker_box", "minecraft:shulker_box"},
        {"minecraft:purple_shulker_box", "minecraft:shulker_box"}, {"minecraft:blue_shulker_box", "minecraft:shulker_box"},
        {"minecraft:brown_shulker_box", "minecraft:shulker_box"}, {"minecraft:green_shulker_box", "minecraft:shulker_box"},
        {"minecraft:red_shulker_box", "minecraft:shulker_box"}, {"minecraft:black_shulker_box", "minecraft:shulker_box"},
        {"minecraft:bed", "minecraft:bed"}, {"minecraft:standing_sign", "minecraft:sign"}, {"minecraft:wall_sign", "minecraft:sign"},
        {"minecraft:piston_head", "minecraft:piston"}, {"minecraft:daylight_detector_inverted", "minecraft:daylight_detector"},
        {"minecraft:unpowered_comparator", "minecraft:comparator"}, {"minecraft:powered_comparator", "minecraft:comparator"},
        {"minecraft:wall_banner", "minecraft:banner"}, {"minecraft:standing_banner", "minecraft:banner"},
        {"minecraft:structure_block", "minecraft:structure_block"}, {"minecraft:end_portal", "minecraft:end_portal"},
        {"minecraft:end_gateway", "minecraft:end_gateway"}, {"minecraft:shield", "minecraft:shield"}};
    char *rl = rl_string(item);
    const char *r = n < 515 ? map_lookup(OLD, sizeof OLD / sizeof OLD[0], rl) : map_lookup(NEW, sizeof NEW / sizeof NEW[0], rl);
    free(rl);
    return r;
}
static Nbt *walk_item_block_entity_tag(const Walker *wk, Nbt *t, int n) {
    Nbt *tag = get_compound(t, "tag"), *bet = tag ? get_compound(tag, "BlockEntityTag") : NULL;
    if (!bet) return t;
    const char *beid = block_entity_id(n, get_string(t, "id"));
    int drop_id = 0;
    if (!beid) log_warn("Unable to resolve BlockEntity for ItemInstance: %s", get_string(t, "id"));
    else { drop_id = !has_key(bet, "id", -1); nbt_set_string(bet, "id", beid); }
    process_keep(DF_BLOCK_ENTITY, bet, n);
    if (drop_id) remove_key(bet, "id");
    return t;
}
/* walkers.EntityTag */
static Nbt *walk_item_entity_tag(const Walker *wk, Nbt *t, int n) {
    Nbt *tag = get_compound(t, "tag"), *et = tag ? get_compound(tag, "EntityTag") : NULL;
    if (!et) return t;
    const char *iid = get_string(t, "id");
    char *s;
    if (!strcmp(iid, "minecraft:armor_stand")) s = xstrdup(n < 515 ? "ArmorStand" : "minecraft:armor_stand");
    else if (!strcmp(iid, "minecraft:spawn_egg")) s = xstrdup(get_string(et, "id"));
    else return t;
    int drop_id = !has_key(et, "id", 8);
    nbt_set_string(et, "id", s);
    free(s);
    process_keep(DF_ENTITY, et, n);
    if (drop_id) remove_key(et, "id");
    return t;
}
/* Template.registerFixes */
static Nbt *walk_structure(const Walker *wk, Nbt *t, int n) {
    static const char *const KEYS[2] = {"entities", "blocks"};
    for (int k = 0; k < 2; k++) {
        if (!has_key(t, KEYS[k], 9)) continue;
        Nbt *l = get_list(t, KEYS[k], 10);
        for (int i = 0; i < list_count(l); i++) process_compound_key(l->children[i], "nbt", k ? DF_BLOCK_ENTITY : DF_ENTITY, n);
    }
    return t;
}
/* Entity.registerFixes */
static Nbt *walk_passengers(const Walker *wk, Nbt *t, int n) { process_list_key(t, "Passengers", DF_ENTITY, n); return t; }
/* walkers.ItemStackData / ItemStackDataLists (Filtered on the registry name of the class) */
static Nbt *walk_item_data(const Walker *wk, Nbt *t, int n) {
    if (rl_equals(get_string(t, "id"), wk->key))
        for (int i = 0; i < 3 && wk->tags[i]; i++) process_item_stack(t, n, wk->tags[i]);
    return t;
}
static Nbt *walk_item_lists(const Walker *wk, Nbt *t, int n) {
    if (rl_equals(get_string(t, "id"), wk->key))
        for (int i = 0; i < 3 && wk->tags[i]; i++) process_inventory(t, n, wk->tags[i]);
    return t;
}
/* EntityMinecartCommandBlock.registerFixesMinecartCommand: compares the entity id with the command block TILE ENTITY
 * key, so it never matches a real command block minecart (vanilla) */
static Nbt *walk_minecart_command(const Walker *wk, Nbt *t, int n) {
    if (!rl_equals(get_string(t, "id"), "minecraft:command_block")) return t;
    nbt_set_string(t, "id", "Control");
    process_keep(DF_BLOCK_ENTITY, t, n);
    nbt_set_string(t, "id", "MinecartCommandBlock");
    return t;
}
/* EntityMinecartMobSpawner.registerFixesMinecartMobSpawner */
static Nbt *walk_minecart_spawner(const Walker *wk, Nbt *t, int n) {
    if (!rl_equals(get_string(t, "id"), "minecraft:spawner_minecart")) return t;
    char *id = xstrdup(get_string(t, "id"));
    nbt_set_string(t, "id", "minecraft:mob_spawner");
    process_keep(DF_BLOCK_ENTITY, t, n);
    nbt_set_string(t, "id", id);
    free(id);
    return t;
}
/* EntityVillager.registerFixesVillager: Offers.Recipes buy / buyB / sell */
static Nbt *walk_villager_offers(const Walker *wk, Nbt *t, int n) {
    Nbt *offers;
    if (!rl_equals(get_string(t, "id"), "minecraft:villager") || !(offers = get_compound(t, "Offers")) || !has_key(offers, "Recipes", 9)) return t;
    Nbt *l = get_list(offers, "Recipes", 10);
    for (int i = 0; i < list_count(l); i++) {
        process_item_stack(l->children[i], n, "buy");
        process_item_stack(l->children[i], n, "buyB");
        process_item_stack(l->children[i], n, "sell");
    }
    return t;
}
/* TileEntityMobSpawner.registerFixesMobSpawner: SpawnPotentials[].Entity and SpawnData (both created when absent) */
static Nbt *walk_mob_spawner(const Walker *wk, Nbt *t, int n) {
    if (!rl_equals(get_string(t, "id"), "minecraft:mob_spawner")) return t;
    if (has_key(t, "SpawnPotentials", 9)) {
        Nbt *l = get_list(t, "SpawnPotentials", 10);
        for (int i = 0; i < list_count(l); i++) process_ensure_key(l->children[i], "Entity", DF_ENTITY, n);
    }
    process_ensure_key(t, "SpawnData", DF_ENTITY, n);
    return t;
}

/* DataFixer.registerFix: sorted by version, after the fixes of the same version */
static void register_fix(DfType type, int version, FixFn fn) {
    if (version > DATAFIX_VERSION) return;
    Fix *l = g_fixes[type];
    int n = g_nfixes[type];
    if (n >= MAX_FIXES) fatal("datafix: too many fixes");
    int at = n;
    if (n && l[n - 1].version > version)
        for (at = 0; at < n && l[at].version <= version; at++) {}
    memmove(l + at + 1, l + at, sizeof *l * (size_t)(n - at));
    l[at].version = version;
    l[at].fn = fn;
    g_nfixes[type]++;
}
static void register_walker(DfType type, WalkFn fn, const char *key, const char *t0, const char *t1, const char *t2) {
    if (g_nwalkers[type] >= MAX_WALKERS) fatal("datafix: too many walkers");
    Walker *w = &g_walkers[type][g_nwalkers[type]++];
    w->fn = fn; w->key = key; w->tags[0] = t0; w->tags[1] = t1; w->tags[2] = t2;
}
/* EntityLiving.registerFixesMob / AbstractHorse / AbstractChestHorse */
static void reg_mob(const char *key) { register_walker(DF_ENTITY, walk_item_lists, key, "ArmorItems", "HandItems", NULL); }
static void reg_horse(const char *key) { reg_mob(key); register_walker(DF_ENTITY, walk_item_data, key, "SaddleItem", NULL, NULL); }
static void reg_chest_horse(const char *key) { reg_horse(key); register_walker(DF_ENTITY, walk_item_lists, key, "Items", NULL, NULL); }
static void reg_items(DfType type, const char *key) { register_walker(type, walk_item_lists, key, "Items", NULL, NULL); }

/* DataFixesManager.createFixer */
static void df_init(void) {
    if (g_ready) return;
    g_ready = 1;
    register_walker(DF_LEVEL, walk_level, NULL, NULL, NULL, NULL);                 /* WorldInfo */
    register_walker(DF_PLAYER, walk_player_mp, NULL, NULL, NULL, NULL);            /* EntityPlayerMP */
    register_walker(DF_PLAYER, walk_player, NULL, NULL, NULL, NULL);               /* EntityPlayer */
    register_walker(DF_CHUNK, walk_chunk, NULL, NULL, NULL, NULL);                 /* AnvilChunkLoader */
    register_walker(DF_ITEM_INSTANCE, walk_item_block_entity_tag, NULL, NULL, NULL, NULL);   /* ItemStack */
    register_walker(DF_ITEM_INSTANCE, walk_item_entity_tag, NULL, NULL, NULL, NULL);
    register_walker(DF_STRUCTURE, walk_structure, NULL, NULL, NULL, NULL);         /* Template */
    register_walker(DF_ENTITY, walk_passengers, NULL, NULL, NULL, NULL);           /* Entity */
    register_walker(DF_ENTITY, walk_item_lists, "minecraft:armor_stand", "ArmorItems", "HandItems", NULL);
    /* EntityArrow: nothing */
    reg_mob("minecraft:bat"); reg_mob("minecraft:blaze"); reg_mob("minecraft:cave_spider"); reg_mob("minecraft:chicken");
    reg_mob("minecraft:cow"); reg_mob("minecraft:creeper");
    reg_chest_horse("minecraft:donkey");
    /* EntityDragonFireball: nothing */
    reg_mob("minecraft:elder_guardian"); reg_mob("minecraft:ender_dragon"); reg_mob("minecraft:enderman");
    reg_mob("minecraft:endermite"); reg_mob("minecraft:evocation_illager");
    /* EntityFallingBlock: nothing */
    register_walker(DF_ENTITY, walk_item_data, "minecraft:fireworks_rocket", "FireworksItem", NULL, NULL);
    reg_mob("minecraft:ghast"); reg_mob("minecraft:giant"); reg_mob("minecraft:guardian");
    reg_horse("minecraft:horse");
    register_walker(DF_ENTITY, walk_item_data, "minecraft:horse", "ArmorItem", NULL, NULL);
    reg_mob("minecraft:husk");
    register_walker(DF_ENTITY, walk_item_data, "minecraft:item", "Item", NULL, NULL);
    register_walker(DF_ENTITY, walk_item_data, "minecraft:item_frame", "Item", NULL, NULL);
    /* EntityLargeFireball: nothing */
    reg_mob("minecraft:magma_cube");
    reg_items(DF_ENTITY, "minecraft:chest_minecart");
    register_walker(DF_ENTITY, walk_minecart_command, NULL, NULL, NULL, NULL);
    /* EntityMinecartFurnace: nothing */
    reg_items(DF_ENTITY, "minecraft:hopper_minecart");
    /* EntityMinecartEmpty: nothing */
    register_walker(DF_ENTITY, walk_minecart_spawner, NULL, NULL, NULL, NULL);
    /* EntityMinecartTNT: nothing */
    reg_chest_horse("minecraft:mule");
    reg_mob("minecraft:mooshroom"); reg_mob("minecraft:ocelot"); reg_mob("minecraft:pig"); reg_mob("minecraft:zombie_pigman");
    reg_mob("minecraft:rabbit"); reg_mob("minecraft:sheep"); reg_mob("minecraft:shulker"); reg_mob("minecraft:silverfish");
    reg_mob("minecraft:skeleton");
    reg_horse("minecraft:skeleton_horse");
    reg_mob("minecraft:slime");
    /* EntitySmallFireball: nothing */
    reg_mob("minecraft:snowman");
    /* EntitySnowball, EntitySpectralArrow: nothing */
    reg_mob("minecraft:spider"); reg_mob("minecraft:squid"); reg_mob("minecraft:stray");
    /* EntityEgg, EntityEnderPearl, EntityExpBottle: nothing */
    register_walker(DF_ENTITY, walk_item_data, "minecraft:potion", "Potion", NULL, NULL);
    /* EntityTippedArrow: nothing */
    reg_mob("minecraft:vex");
    reg_mob("minecraft:villager");
    register_walker(DF_ENTITY, walk_item_lists, "minecraft:villager", "Inventory", NULL, NULL);
    register_walker(DF_ENTITY, walk_villager_offers, NULL, NULL, NULL, NULL);
    reg_mob("minecraft:villager_golem"); reg_mob("minecraft:vindication_illager"); reg_mob("minecraft:witch");
    reg_mob("minecraft:wither"); reg_mob("minecraft:wither_skeleton");
    /* EntityWitherSkull: nothing */
    reg_mob("minecraft:wolf"); reg_mob("minecraft:zombie");
    reg_horse("minecraft:zombie_horse");
    reg_mob("minecraft:zombie_villager");
    /* TileEntityPiston, TileEntityFlowerPot: nothing */
    reg_items(DF_BLOCK_ENTITY, "minecraft:furnace");
    reg_items(DF_BLOCK_ENTITY, "minecraft:chest");
    reg_items(DF_BLOCK_ENTITY, "minecraft:dispenser");
    reg_items(DF_BLOCK_ENTITY, "minecraft:dropper");
    reg_items(DF_BLOCK_ENTITY, "minecraft:brewing_stand");
    reg_items(DF_BLOCK_ENTITY, "minecraft:hopper");
    register_walker(DF_BLOCK_ENTITY, walk_item_data, "minecraft:jukebox", "RecordItem", NULL, NULL);
    register_walker(DF_BLOCK_ENTITY, walk_mob_spawner, NULL, NULL, NULL, NULL);
    reg_items(DF_BLOCK_ENTITY, "minecraft:shulker_box");
    /* DataFixesManager.registerFixes. The OPTIONS fixes ForceVBOOn (505) and OptionsLowerCaseLanguage (816) are not
     * registered: they act on options.txt (GameSettings.dataFix), which options.c reads without the fixer */
    register_fix(DF_ENTITY, 100, fix_entity_armor_and_held);
    register_fix(DF_BLOCK_ENTITY, 101, fix_sign_strict_json);
    register_fix(DF_ITEM_INSTANCE, 102, fix_item_int_id_to_string);
    register_fix(DF_ITEM_INSTANCE, 102, fix_potion_items);
    register_fix(DF_ITEM_INSTANCE, 105, fix_spawn_egg_names);
    register_fix(DF_ENTITY, 106, fix_minecart_entity_types);
    register_fix(DF_BLOCK_ENTITY, 107, fix_spawner_entity_types);
    register_fix(DF_ENTITY, 108, fix_string_to_uuid);
    register_fix(DF_ENTITY, 109, fix_entity_health);
    register_fix(DF_ENTITY, 110, fix_horse_saddle);
    register_fix(DF_ENTITY, 111, fix_painting_direction);
    register_fix(DF_ENTITY, 113, fix_redundant_chance_tags);
    register_fix(DF_ENTITY, 135, fix_riding_to_passengers);
    register_fix(DF_ENTITY, 147, fix_armor_stand_silent);
    register_fix(DF_ITEM_INSTANCE, 165, fix_book_pages_strict_json);
    register_fix(DF_ITEM_INSTANCE, 502, fix_cooked_fish_id_typo);
    register_fix(DF_ENTITY, 502, fix_zombie_prof_to_type);
    register_fix(DF_ENTITY, 700, fix_elder_guardian_split);
    register_fix(DF_ENTITY, 701, fix_skeleton_split);
    register_fix(DF_ENTITY, 702, fix_zombie_split);
    register_fix(DF_ENTITY, 703, fix_horse_split);
    register_fix(DF_BLOCK_ENTITY, 704, fix_tile_entity_id);
    register_fix(DF_ENTITY, 704, fix_entity_id);
    register_fix(DF_ITEM_INSTANCE, 804, fix_banner_item_color);
    register_fix(DF_ITEM_INSTANCE, 806, fix_potion_water);
    register_fix(DF_ENTITY, 808, fix_shulker_box_entity_color);
    register_fix(DF_ITEM_INSTANCE, 813, fix_shulker_box_item_color);
    register_fix(DF_BLOCK_ENTITY, 813, fix_shulker_box_tile_color);
    register_fix(DF_ITEM_INSTANCE, 820, fix_totem_item_rename);
    register_fix(DF_CHUNK, 1125, fix_add_bed_tile_entity);
    register_fix(DF_ITEM_INSTANCE, 1125, fix_bed_item_color);
}

Nbt *datafix_process_version(DfType type, Nbt *tag, int version, int *ok) {
    df_init();
    g_failed = 0;
    if (g_df_mod_count) df_read_versions(tag);
    char *name = tag->name;
    tag->name = NULL;
    int busy = g_df_busy, cur = g_df_cur_n;
    g_df_busy = 1;
    g_df_cur_n = version;
    Nbt *r = process(type, tag, version);
    g_df_busy = busy;
    g_df_cur_n = cur;
    free(r->name);
    r->name = name;
    if (ok) *ok = !g_failed;
    return r;
}

void datafix_prewarm(void) { df_init(); }   /* force DataFixesManager.createFixer on the caller's thread */

int datafix_process(DfType type, Nbt *tag) {
    if (!tag || tag->type != TAG_COMPOUND) return 1;
    int n = has_key(tag, "DataVersion", 99) ? get_int(tag, "DataVersion") : -1;
    int mods = g_df_mod_count && df_read_versions(tag);
    if (g_df_mod_count && g_df_mc_ver != -2) n = g_df_mc_ver;
    if (n >= DATAFIX_VERSION && !mods) return 1;
    df_init();
    g_failed = 0;
    int busy = g_df_busy, cur = g_df_cur_n;
    g_df_busy = 1;
    g_df_cur_n = n;
    process_keep(type, tag, n);
    g_df_busy = busy;
    g_df_cur_n = cur;
    return !g_failed;
}

int datafix_data_version(const char *mod) {
    if (!g_df_busy || !mod) return -1;
    if (!strcmp(mod, "minecraft")) return g_df_cur_n;
    for (int i = 0; i < g_df_mod_count; i++) if (!strcmp(g_df_mods[i].mod, mod)) return g_df_data_ver[i];
    return -1;
}

void datafix_fail(void) { g_failed = 1; }

int datafix_process_nested(DfType type, Nbt *node) {
    if (!g_df_busy || !node || node->type != TAG_COMPOUND || type >= DF_TYPE_COUNT) return 0;
    process_keep(type, node, g_df_cur_n);
    return 1;
}
