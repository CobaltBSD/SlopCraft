/* commands.c - net.minecraft.command for the integrated server: CommandHandler / ServerCommandManager (dispatch,
 * selector expansion of the "username index", error reporting), CommandBase helpers, EntitySelector, JsonToNBT,
 * NBTUtil.areNBTEquals, CommandSenderWrapper and every command class usable in single player.
 *
 * Structure:
 *   1. Java helpers (Integer.parseInt, Double.parseDouble, Double.toString, UUID)
 *   2. NBT: JsonToNBT, toString, equals, merge, areNBTEquals
 *   3. senders, CommandException (setjmp/longjmp), notifyCommandListener, chat output
 *   4. CommandBase argument helpers (numbers, coordinates, blocks, items)
 *   5. EntitySelector and getPlayer / getEntity
 *   6. commands (alphabetical by vanilla class)
 *   7. CommandHandler dispatch, tab completion, public API
 * The vanilla class each part ports is named in the comment above it. */
#include "mods.h"          /* CommandEvent, and a mod's own commands */
#include "commands.h"
#include "gui.h"
#include "entity.h"
#include "player.h"
#include "item.h"
#include "advancements.h"
#include "assets.h"         /* a mod's functions, from its jar */
#include "stats.h"
#include "sound.h"
#include "audio.h"
#include "gen.h"
#include "crafting.h"
#include "gui_enchant.h"
#include "net.h"
#include "server.h"
#include "events.h"
#include "particles.h"
#include "scoreboard.h"
#include <setjmp.h>
void sv_send_title(ServerPlayer *sp, int action, const char *json, int fade_in, int stay, int fade_out);   /* server_send.c */
const char *item_translation_key(const ItemStack *s);                                                     /* item.c */
int sv_player_in_world(const ServerPlayer *sp, const World *w);                                           /* server_players.c */
#include <math.h>
#include <ctype.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <float.h>
#include <limits.h>
#include <time.h>
#include <dirent.h>
#include <sys/stat.h>

/* entry points of other modules that are not in their public headers (the project convention is a local
 * prototype, see crafting.c / dispense.c) */
Nbt *tile_get(World *w, int x, int y, int z);            /* tileentity.c */
Nbt *tile_get_or_create(World *w, int x, int y, int z);  /* tileentity.c */
void tile_fill_loot(World *w, int x, int y, int z, Entity *player);   /* tileentity.c: TileEntityLockableLoot.fillWithLoot */
Nbt *nbt_clone(const Nbt *t);                             /* item.c */
void nbt_remove(Nbt *c, const char *name);                /* entity.c */
int  potion_is_instant(int p);                            /* potion.c */
int  potion_id_by_name(const char *n);                    /* potion.c */
int  potion_lookup(const char *n, int *id);               /* potion.c */
void hud_display_title(const char *title, const char *subtitle, int fade_in, int stay, int fade_out); /* gui.c */
void hud_set_default_title_times(void);                                                              /* gui.c */
void hud_set_overlay_message(Game *g, const char *msg, int animate_color);                          /* gui.c */
void loot_set_world_dir(const char *save_dir);                                                     /* loot.c */

#define SECT "\xC2\xA7"
#define MAX_ARGS 256
#define MAX_SEL 4096

/* ================================================================== 1. Java helpers */

/* Integer.parseInt / Long.parseLong: optional sign, at least one digit, nothing else, in range */
static int java_parse_long(const char *s, long long lo, long long hi, long long *out) {
    const char *p = s;
    int neg = 0;
    if (*p == '-' || *p == '+') { neg = *p == '-'; p++; }
    if (!*p) return 0;
    unsigned long long v = 0;
    for (; *p; p++) {
        if (*p < '0' || *p > '9') return 0;
        if (v > (ULLONG_MAX - 9) / 10) return 0;
        v = v * 10 + (unsigned)(*p - '0');
        if (v > (unsigned long long)LLONG_MAX + 1ULL) return 0;
    }
    long long r;
    if (neg) { if (v > (unsigned long long)LLONG_MAX + 1ULL) return 0; r = v == (unsigned long long)LLONG_MAX + 1ULL ? LLONG_MIN : -(long long)v; }
    else { if (v > (unsigned long long)LLONG_MAX) return 0; r = (long long)v; }
    if (r < lo || r > hi) return 0;
    *out = r;
    return 1;
}
static int java_parse_int(const char *s, int *out) {
    long long v;
    if (!java_parse_long(s, INT_MIN, INT_MAX, &v)) return 0;
    *out = (int)v;
    return 1;
}
/* MathHelper.getInt(String, default) */
static int mh_get_int(const char *s, int def) { int v; return s && java_parse_int(s, &v) ? v : def; }

/* Double.parseDouble: trims chars <= ' ', accepts NaN / Infinity, decimal with exponent and an f/F/d/D suffix */
static int java_parse_double(const char *s, double *out) {
    while (*s && (unsigned char)*s <= ' ') s++;
    size_t n = strlen(s);
    while (n && (unsigned char)s[n - 1] <= ' ') n--;
    char buf[128];
    if (n == 0 || n >= sizeof buf) return 0;
    memcpy(buf, s, n);
    buf[n] = 0;
    const char *p = buf;
    int neg = 0;
    if (*p == '+' || *p == '-') { neg = *p == '-'; p++; }
    if (!strcmp(p, "NaN")) { *out = NAN; return 1; }
    if (!strcmp(p, "Infinity")) { *out = neg ? -INFINITY : INFINITY; return 1; }
    size_t m = strlen(p);
    if (m && strchr("fFdD", p[m - 1])) m--;
    int digits = 0, i = 0;
    while (i < (int)m && isdigit((unsigned char)p[i])) { i++; digits++; }
    if (i < (int)m && p[i] == '.') { i++; while (i < (int)m && isdigit((unsigned char)p[i])) { i++; digits++; } }
    if (!digits) return 0;
    if (i < (int)m && (p[i] == 'e' || p[i] == 'E')) {
        i++;
        if (i < (int)m && (p[i] == '+' || p[i] == '-')) i++;
        int ed = 0;
        while (i < (int)m && isdigit((unsigned char)p[i])) { i++; ed++; }
        if (!ed) return 0;
    }
    if (i != (int)m) return 0;
    char num[128];
    memcpy(num, buf, (size_t)(p - buf) + m);
    num[(p - buf) + m] = 0;
    *out = strtod(num, NULL);
    return 1;
}

/* Double.toString / Float.toString (shortest round-trip digits, Java's decimal/scientific switch) */
static char *java_fp_string(double d, int is_float, char *out, size_t n) {
    if (isnan(d)) { snprintf(out, n, "NaN"); return out; }
    if (isinf(d)) { snprintf(out, n, d < 0 ? "-Infinity" : "Infinity"); return out; }
    if (d == 0.0) { snprintf(out, n, signbit(d) ? "-0.0" : "0.0"); return out; }
    char e[64];
    int prec = 1;
    for (; prec <= 17; prec++) {
        snprintf(e, sizeof e, "%.*e", prec - 1, d);
        if (is_float ? (float)strtod(e, NULL) == (float)d : strtod(e, NULL) == d) break;
    }
    /* e = [-]D.DDDDe[+-]XX */
    char digs[32];
    int nd = 0, neg = 0;
    const char *p = e;
    if (*p == '-') { neg = 1; p++; }
    for (; *p && *p != 'e'; p++) if (isdigit((unsigned char)*p)) digs[nd++] = *p;
    int exp10 = atoi(p + 1);
    while (nd > 1 && digs[nd - 1] == '0') nd--;
    digs[nd] = 0;
    double a = fabs(d);
    size_t k = 0;
    char buf[64];
    if (neg) buf[k++] = '-';
    if (a >= 1e-3 && a < 1e7) {
        if (exp10 >= 0) {
            for (int i = 0; i <= exp10; i++) buf[k++] = i < nd ? digs[i] : '0';
            buf[k++] = '.';
            if (nd > exp10 + 1) for (int i = exp10 + 1; i < nd; i++) buf[k++] = digs[i];
            else buf[k++] = '0';
        } else {
            buf[k++] = '0'; buf[k++] = '.';
            for (int i = 0; i < -exp10 - 1; i++) buf[k++] = '0';
            for (int i = 0; i < nd; i++) buf[k++] = digs[i];
        }
        buf[k] = 0;
    } else {
        buf[k++] = digs[0];
        buf[k++] = '.';
        if (nd > 1) for (int i = 1; i < nd; i++) buf[k++] = digs[i];
        else buf[k++] = '0';
        buf[k] = 0;
        snprintf(buf + k, sizeof buf - k, "E%d", exp10);
    }
    snprintf(out, n, "%s", buf);
    return out;
}

/* UUID.toString */
static void uuid_string(int64_t most, int64_t least, char *out, size_t n) {
    uint64_t m = (uint64_t)most, l = (uint64_t)least;
    snprintf(out, n, "%08x-%04x-%04x-%04x-%012llx", (unsigned)(m >> 32), (unsigned)(m >> 16 & 0xFFFF), (unsigned)(m & 0xFFFF),
             (unsigned)(l >> 48), (unsigned long long)(l & 0xFFFFFFFFFFFFULL));
}

/* String.split("-") component count (trailing empty strings removed) */
static int java_split_count(const char *s, char sep) {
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

/* UUID.fromString (Java 8): five '-' separated hex components, each Long.decode("0x" + c) */
static int uuid_parse(const char *s, int64_t *most, int64_t *least) {
    uint64_t c[5];
    int n = 0;
    const char *p = s;
    while (n < 5) {
        const char *q = strchr(p, '-');
        size_t len = q ? (size_t)(q - p) : strlen(p);
        if (len == 0 || len > 16) return 0;
        uint64_t v = 0;
        for (size_t i = 0; i < len; i++) {
            int ch = tolower((unsigned char)p[i]);
            int d = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : -1;
            if (d < 0) return 0;
            v = v << 4 | (uint64_t)d;
        }
        if (len == 16 && (v >> 63)) return 0;   /* Long.decode overflow */
        c[n++] = v;
        if (!q) break;
        p = q + 1;
    }
    if (n != 5 || java_split_count(s, '-') != 5) return 0;
    *most = (int64_t)((c[0] << 32) | ((c[1] & 0xFFFF) << 16) | (c[2] & 0xFFFF));
    *least = (int64_t)(((c[3] & 0xFFFF) << 48) | (c[4] & 0xFFFFFFFFFFFFULL));
    return 1;
}

/* MathHelper.wrapDegrees(int) / (double) */
static int wrap_deg_i(int v) { int i = v % 360; if (i >= 180) i -= 360; if (i < -180) i += 360; return i; }
static double wrap_deg_d(double v) { double d = fmod(v, 360.0); if (d >= 180.0) d -= 360.0; if (d < -180.0) d += 360.0; return d; }

static int str_ieq(const char *a, const char *b) {
    for (; *a && *b; a++, b++) if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return !*a && !*b;
}

/* new ResourceLocation(s).toString(): lowercased; ResourceLocation.splitObjectName keeps the text before the first ':'
 * as the namespace only when it is at least two characters long ("a:b" and ":b" are minecraft:b) */
static void resloc(const char *s, char *out, size_t n) {
    const char *colon = strchr(s, ':');
    if (colon && colon - s > 1) snprintf(out, n, "%s", s);
    else snprintf(out, n, "minecraft:%s", colon ? colon + 1 : s);
    for (char *p = out; *p; p++) *p = (char)tolower((unsigned char)*p);
}

/* ================================================================== 2. NBT */

/* ---- JsonToNBT ---- */
typedef struct { const char *s; int len, cur; char *err; int errlen; int failed; } SnbtP;

static int sp_can(SnbtP *p, int n) { return p->cur + n < p->len; }
static char sp_peek(SnbtP *p, int n) { return p->cur + n < p->len ? p->s[p->cur + n] : 0; }
static void sp_fail_at(SnbtP *p, const char *msg, int cursor) {
    if (p->failed) return;
    p->failed = 1;
    if (!p->err) return;
    int n2 = cursor < p->len ? cursor : p->len;
    char slice[64];
    int st = n2 - 35 > 0 ? n2 - 35 : 0;
    snprintf(slice, sizeof slice, "%s%.*s", n2 > 35 ? "..." : "", n2 - st, p->s + st);
    snprintf(p->err, (size_t)p->errlen, "%s at: %s<--[HERE]", msg, slice);
}
static void sp_fail(SnbtP *p, const char *msg) { sp_fail_at(p, msg, p->cur); }
static void sp_ws(SnbtP *p) { while (sp_can(p, 0) && isspace((unsigned char)p->s[p->cur])) p->cur++; }
static int sp_allowed(char c) { return isalnum((unsigned char)c) || c == '_' || c == '-' || c == '.' || c == '+'; }
static int sp_expect(SnbtP *p, char c) {
    sp_ws(p);
    int can = sp_can(p, 0);
    if (can && p->s[p->cur] == c) { p->cur++; return 1; }
    char msg[64];
    if (can) snprintf(msg, sizeof msg, "Expected '%c' but got '%c'", c, p->s[p->cur]);
    else snprintf(msg, sizeof msg, "Expected '%c' but got '<EOF>'", c);
    sp_fail_at(p, msg, p->cur + 1);
    return 0;
}
static int sp_sep(SnbtP *p) {
    sp_ws(p);
    if (sp_can(p, 0) && p->s[p->cur] == ',') { p->cur++; sp_ws(p); return 1; }
    return 0;
}
static char *sp_quoted(SnbtP *p) {
    int start = ++p->cur;
    (void)start;
    size_t cap = 64, n = 0;
    char *b = xmalloc(cap);
    int esc = 0;
    while (sp_can(p, 0)) {
        char c = p->s[p->cur++];
        if (esc) {
            if (c != '\\' && c != '"') {
                char msg[64];
                snprintf(msg, sizeof msg, "Invalid escape of '%c'", c);
                sp_fail(p, msg);
                free(b);
                return NULL;
            }
            esc = 0;
        } else if (c == '\\') { esc = 1; continue; }
        else if (c == '"') { b[n] = 0; return b; }
        if (n + 2 > cap) { cap *= 2; b = xrealloc(b, cap); }
        b[n++] = c;
    }
    free(b);
    sp_fail(p, "Missing termination quote");
    return NULL;
}
static char *sp_string(SnbtP *p) {
    int st = p->cur;
    while (sp_can(p, 0) && sp_allowed(p->s[p->cur])) p->cur++;
    char *r = xmalloc((size_t)(p->cur - st) + 1);
    memcpy(r, p->s + st, (size_t)(p->cur - st));
    r[p->cur - st] = 0;
    return r;
}
/* [-+]?(?:[0-9]+[.]?|[0-9]*[.][0-9]+)(?:e[-+]?[0-9]+)?  (need_dot: the NOSUFFIX double pattern) */
static int m_decimal(const char *s, int n, int need_dot) {
    int i = 0, d1 = 0, d2 = 0, dot = 0;
    if (i < n && (s[i] == '-' || s[i] == '+')) i++;
    while (i < n && isdigit((unsigned char)s[i])) { i++; d1++; }
    if (i < n && s[i] == '.') { dot = 1; i++; while (i < n && isdigit((unsigned char)s[i])) { i++; d2++; } }
    int ok = need_dot ? dot && (d1 > 0 || d2 > 0) : (d1 > 0 && (!dot || d2 == 0)) || (dot && d2 > 0);
    if (!ok) return 0;
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
        i++;
        if (i < n && (s[i] == '-' || s[i] == '+')) i++;
        int e = 0;
        while (i < n && isdigit((unsigned char)s[i])) { i++; e++; }
        if (!e) return 0;
    }
    return i == n;
}
/* [-+]?(?:0|[1-9][0-9]*) */
static int m_integer(const char *s, int n) {
    int i = 0;
    if (i < n && (s[i] == '-' || s[i] == '+')) i++;
    if (i >= n) return 0;
    if (s[i] == '0') return i + 1 == n;
    if (s[i] < '1' || s[i] > '9') return 0;
    for (i++; i < n; i++) if (!isdigit((unsigned char)s[i])) return 0;
    return 1;
}
static Nbt *nbt_of(TagType t) { return nbt_new(t, NULL); }
static Nbt *sp_type(const char *s) {
    int n = (int)strlen(s);
    char body[128];
    long long v;
    char last = n ? (char)tolower((unsigned char)s[n - 1]) : 0;
    if (n > 1 && n < (int)sizeof body) { memcpy(body, s, (size_t)n - 1); body[n - 1] = 0; } else body[0] = 0;
    const char *b = body[0] == '+' ? body + 1 : body;
    if (last == 'f' && m_decimal(s, n - 1, 0)) { Nbt *t = nbt_of(TAG_FLOAT); t->v.d = (float)strtod(body, NULL); return t; }
    if (last == 'b' && m_integer(s, n - 1) && java_parse_long(b, -128, 127, &v)) { Nbt *t = nbt_of(TAG_BYTE); t->v.i = v; return t; }
    if (last == 'l' && m_integer(s, n - 1) && java_parse_long(b, LLONG_MIN, LLONG_MAX, &v)) { Nbt *t = nbt_of(TAG_LONG); t->v.i = v; return t; }
    if (last == 's' && m_integer(s, n - 1) && java_parse_long(b, -32768, 32767, &v)) { Nbt *t = nbt_of(TAG_SHORT); t->v.i = v; return t; }
    if (m_integer(s, n)) {
        if (java_parse_long(s[0] == '+' ? s + 1 : s, INT_MIN, INT_MAX, &v)) { Nbt *t = nbt_of(TAG_INT); t->v.i = v; return t; }
    } else if (last == 'd' && m_decimal(s, n - 1, 0)) { Nbt *t = nbt_of(TAG_DOUBLE); t->v.d = strtod(body, NULL); return t; }
    else if (m_decimal(s, n, 1)) { Nbt *t = nbt_of(TAG_DOUBLE); t->v.d = strtod(s, NULL); return t; }
    else if (str_ieq(s, "true")) { Nbt *t = nbt_of(TAG_BYTE); t->v.i = 1; return t; }
    else if (str_ieq(s, "false")) { Nbt *t = nbt_of(TAG_BYTE); t->v.i = 0; return t; }
    Nbt *t = nbt_of(TAG_STRING);
    free(t->str);
    t->str = xstrdup(s);
    return t;
}
static const char *tag_type_name(int t) {
    static const char *const N[] = {"TAG_End", "TAG_Byte", "TAG_Short", "TAG_Int", "TAG_Long", "TAG_Float", "TAG_Double",
                                    "TAG_Byte_Array", "TAG_String", "TAG_List", "TAG_Compound", "TAG_Int_Array", "TAG_Long_Array"};
    return t >= 0 && t <= 12 ? N[t] : "UNKNOWN";
}
static Nbt *sp_value(SnbtP *p);
static Nbt *sp_struct(SnbtP *p) {
    if (!sp_expect(p, '{')) return NULL;
    Nbt *c = nbt_of(TAG_COMPOUND);
    sp_ws(p);
    while (sp_can(p, 0) && p->s[p->cur] != '}') {
        sp_ws(p);
        if (!sp_can(p, 0)) { sp_fail(p, "Expected key"); nbt_free(c); return NULL; }
        char *key = p->s[p->cur] == '"' ? sp_quoted(p) : sp_string(p);
        if (!key) { nbt_free(c); return NULL; }
        if (!key[0]) { free(key); sp_fail(p, "Expected non-empty key"); nbt_free(c); return NULL; }
        if (!sp_expect(p, ':')) { free(key); nbt_free(c); return NULL; }
        Nbt *v = sp_value(p);
        if (!v) { free(key); nbt_free(c); return NULL; }
        free(v->name);
        v->name = key;
        nbt_add(c, v);
        if (!sp_sep(p)) break;
        if (!sp_can(p, 0)) { sp_fail(p, "Expected key"); nbt_free(c); return NULL; }
    }
    if (!sp_expect(p, '}')) { nbt_free(c); return NULL; }
    return c;
}
static Nbt *sp_list(SnbtP *p) {
    if (sp_can(p, 2) && sp_peek(p, 1) != '"' && sp_peek(p, 2) == ';') {
        sp_expect(p, '[');
        char kind = p->s[p->cur];
        p->cur += 2;
        sp_ws(p);
        if (!sp_can(p, 0)) { sp_fail(p, "Expected value"); return NULL; }
        TagType at, et;
        if (kind == 'B') { at = TAG_BYTE_ARRAY; et = TAG_BYTE; }
        else if (kind == 'L') { at = TAG_LONG_ARRAY; et = TAG_LONG; }
        else if (kind == 'I') { at = TAG_INT_ARRAY; et = TAG_INT; }
        else { char msg[64]; snprintf(msg, sizeof msg, "Invalid array type '%c' found", kind); sp_fail(p, msg); return NULL; }
        Nbt *a = nbt_of(at);
        int cap = 0;
        while (sp_peek(p, 0) != ']') {
            Nbt *v = sp_value(p);
            if (!v) { nbt_free(a); return NULL; }
            if (v->type != et) {
                char msg[96];
                snprintf(msg, sizeof msg, "Unable to insert %s into %s", tag_type_name(v->type), tag_type_name(at));
                nbt_free(v); nbt_free(a); sp_fail(p, msg); return NULL;
            }
            if (a->count == cap) {
                cap = cap ? cap * 2 : 8;
                if (at == TAG_BYTE_ARRAY) a->bytes = xrealloc(a->bytes, (size_t)cap);
                else if (at == TAG_INT_ARRAY) a->ints = xrealloc(a->ints, sizeof(int32_t) * (size_t)cap);
                else a->longs = xrealloc(a->longs, sizeof(int64_t) * (size_t)cap);
            }
            if (at == TAG_BYTE_ARRAY) a->bytes[a->count++] = (uint8_t)v->v.i;
            else if (at == TAG_INT_ARRAY) a->ints[a->count++] = (int32_t)v->v.i;
            else a->longs[a->count++] = v->v.i;
            nbt_free(v);
            if (!sp_sep(p)) break;
            if (!sp_can(p, 0)) { sp_fail(p, "Expected value"); nbt_free(a); return NULL; }
        }
        if (!sp_expect(p, ']')) { nbt_free(a); return NULL; }
        return a;
    }
    if (!sp_expect(p, '[')) return NULL;
    sp_ws(p);
    if (!sp_can(p, 0)) { sp_fail(p, "Expected value"); return NULL; }
    Nbt *l = nbt_of(TAG_LIST);
    int by = -1;
    while (sp_peek(p, 0) != ']') {
        Nbt *v = sp_value(p);
        if (!v) { nbt_free(l); return NULL; }
        if (by < 0) by = (int)v->type;
        else if ((int)v->type != by) {
            char msg[96];
            snprintf(msg, sizeof msg, "Unable to insert %s into ListTag of type %s", tag_type_name(v->type), tag_type_name(by));
            nbt_free(v); nbt_free(l); sp_fail(p, msg); return NULL;
        }
        nbt_add(l, v);
        if (!sp_sep(p)) break;
        if (!sp_can(p, 0)) { sp_fail(p, "Expected value"); nbt_free(l); return NULL; }
    }
    if (!sp_expect(p, ']')) { nbt_free(l); return NULL; }
    return l;
}
static Nbt *sp_value(SnbtP *p) {
    sp_ws(p);
    if (!sp_can(p, 0)) { sp_fail(p, "Expected value"); return NULL; }
    char c = p->s[p->cur];
    if (c == '{') return sp_struct(p);
    if (c == '[') return sp_list(p);
    if (c == '"') {
        char *s = sp_quoted(p);
        if (!s) return NULL;
        Nbt *t = nbt_of(TAG_STRING);
        free(t->str);
        t->str = s;
        return t;
    }
    char *s = sp_string(p);
    if (!s[0]) { free(s); sp_fail(p, "Expected value"); return NULL; }
    Nbt *t = sp_type(s);
    free(s);
    return t;
}

Nbt *commands_parse_snbt(const char *text, char *err, int errlen) {
    SnbtP p = {text, (int)strlen(text), 0, err, errlen, 0};
    if (err && errlen) err[0] = 0;
    Nbt *c = sp_struct(&p);
    if (!c) return NULL;
    sp_ws(&p);
    if (sp_can(&p, 0)) {
        p.cur++;
        sp_fail(&p, "Trailing data found");
        nbt_free(c);
        return NULL;
    }
    return c;
}

/* ---- toString ---- */
typedef struct { char *b; size_t n, cap; } SB;
static void sb_put(SB *s, const char *t) {
    size_t l = strlen(t);
    if (s->n + l + 1 > s->cap) { s->cap = (s->n + l + 1) * 2; s->b = xrealloc(s->b, s->cap); }
    memcpy(s->b + s->n, t, l + 1);
    s->n += l;
}
static void sb_quote(SB *s, const char *t) {
    sb_put(s, "\"");
    char ch[2] = {0, 0};
    for (; *t; t++) {
        if (*t == '"' || *t == '\\') sb_put(s, "\\");
        ch[0] = *t;
        sb_put(s, ch);
    }
    sb_put(s, "\"");
}
static void nbt_str(SB *s, const Nbt *t) {
    char num[64];
    switch (t->type) {
    case TAG_BYTE: snprintf(num, sizeof num, "%db", (int)(int8_t)t->v.i); sb_put(s, num); break;
    case TAG_SHORT: snprintf(num, sizeof num, "%ds", (int)(int16_t)t->v.i); sb_put(s, num); break;
    case TAG_INT: snprintf(num, sizeof num, "%d", (int)t->v.i); sb_put(s, num); break;
    case TAG_LONG: snprintf(num, sizeof num, "%lldL", (long long)t->v.i); sb_put(s, num); break;
    case TAG_FLOAT: java_fp_string(t->v.d, 1, num, sizeof num - 1); strcat(num, "f"); sb_put(s, num); break;
    case TAG_DOUBLE: java_fp_string(t->v.d, 0, num, sizeof num - 1); strcat(num, "d"); sb_put(s, num); break;
    case TAG_STRING: sb_quote(s, t->str ? t->str : ""); break;
    case TAG_BYTE_ARRAY:
        sb_put(s, "[B;");
        for (int i = 0; i < t->count; i++) { snprintf(num, sizeof num, "%s%dB", i ? "," : "", (int)(int8_t)t->bytes[i]); sb_put(s, num); }
        sb_put(s, "]");
        break;
    case TAG_INT_ARRAY:
        sb_put(s, "[I;");
        for (int i = 0; i < t->count; i++) { snprintf(num, sizeof num, "%s%d", i ? "," : "", (int)t->ints[i]); sb_put(s, num); }
        sb_put(s, "]");
        break;
    case TAG_LONG_ARRAY:
        sb_put(s, "[L;");
        for (int i = 0; i < t->count; i++) { snprintf(num, sizeof num, "%s%lldL", i ? "," : "", (long long)t->longs[i]); sb_put(s, num); }
        sb_put(s, "]");
        break;
    case TAG_LIST:
        sb_put(s, "[");
        for (int i = 0; i < t->count; i++) { if (i) sb_put(s, ","); nbt_str(s, t->children[i]); }
        sb_put(s, "]");
        break;
    case TAG_COMPOUND: {
        /* NBTTagCompound.tagMap is a HashMap: its key set comes in bucket order (the keys as put, in child order) */
        int *ord = xmalloc(sizeof(int) * (size_t)(t->count ? t->count : 1));
        int32_t *h = xmalloc(sizeof(int32_t) * (size_t)(t->count ? t->count : 1));
        for (int i = 0; i < t->count; i++) h[i] = sb_java_hash(t->children[i]->name ? t->children[i]->name : "");
        sb_java_order_hashes(h, t->count, ord);
        sb_put(s, "{");
        for (int j = 0; j < t->count; j++) {
            int i = ord[j];
            const char *k = t->children[i]->name ? t->children[i]->name : "";
            if (j) sb_put(s, ",");
            int simple = k[0] != 0;
            for (const char *q = k; *q; q++) if (!sp_allowed(*q)) simple = 0;
            if (simple) sb_put(s, k); else sb_quote(s, k);
            sb_put(s, ":");
            nbt_str(s, t->children[i]);
        }
        sb_put(s, "}");
        free(ord);
        free(h);
        break;
    }
    default: sb_put(s, "END"); break;
    }
}
char *commands_nbt_to_string(const Nbt *t, char *out, int len) {
    SB s = {0};
    sb_put(&s, "");
    if (t) nbt_str(&s, t);
    snprintf(out, (size_t)len, "%s", s.b);
    free(s.b);
    return out;
}

/* ---- NBTBase.equals ---- */
static int nbt_equal(const Nbt *a, const Nbt *b) {
    if (!a || !b) return a == b;
    if (a->type != b->type) return 0;
    switch (a->type) {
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
            const Nbt *o = a->children[i]->name ? nbt_get(b, a->children[i]->name) : NULL;
            if (!o || !nbt_equal(a->children[i], o)) return 0;
        }
        return 1;
    default: return 1;
    }
}

/* ---- NBTTagCompound.merge ---- */
static void nbt_merge_vanilla(Nbt *dst, const Nbt *src) {
    for (int i = 0; i < src->count; i++) {
        const Nbt *s = src->children[i];
        if (!s->name) continue;
        Nbt *d = nbt_get(dst, s->name);
        if (s->type == TAG_COMPOUND && d && d->type == TAG_COMPOUND) { nbt_merge_vanilla(d, s); continue; }
        Nbt *c = nbt_clone(s);
        free(c->name);
        c->name = xstrdup(s->name);
        nbt_add(dst, c);
    }
}

/* ---- NBTUtil.areNBTEquals(template, actual, compareTagList = true) ---- */
static int nbt_template_match(const Nbt *tpl, const Nbt *act) {
    if (tpl == act || !tpl) return 1;
    if (!act) return 0;
    if (tpl->type != act->type) return 0;
    if (tpl->type == TAG_COMPOUND) {
        for (int i = 0; i < tpl->count; i++) {
            const Nbt *k = tpl->children[i];
            if (!nbt_template_match(k, k->name ? nbt_get(act, k->name) : NULL)) return 0;
        }
        return 1;
    }
    if (tpl->type == TAG_LIST) {
        if (tpl->count == 0) return act->count == 0;
        for (int i = 0; i < tpl->count; i++) {
            int found = 0;
            for (int j = 0; j < act->count && !found; j++) found = nbt_template_match(tpl->children[i], act->children[j]);
            if (!found) return 0;
        }
        return 1;
    }
    return nbt_equal(tpl, act);
}

/* ================================================================== 3. senders, exceptions, output */

enum { ST_SUCCESS, ST_BLOCKS, ST_ENTITIES, ST_ITEMS, ST_QUERY, ST_COUNT };
static const char *const STAT_NAMES[ST_COUNT] = {"SuccessCount", "AffectedBlocks", "AffectedEntities", "AffectedItems", "QueryResult"};

/* ICommandSender: the local EntityPlayerMP, or a CommandSenderWrapper (execute / function) */
typedef struct Sender {
    Game *g;
    World *w;
    Entity *entity;        /* getCommandSenderEntity (NULL: none) */
    int is_player;         /* the sender IS the player (instanceof EntityPlayerMP), not a wrapper */
    Vec3d pos;             /* getPositionVector */
    int bx, by, bz;        /* getPosition */
    int feedback;          /* CommandSenderWrapper.sendCommandFeedback: 0 mutes everything sent to this sender */
    int perm;              /* permission level (canUseCommand) */
    int stats[ST_COUNT];   /* setCommandStat */
    int depth;
    char *capture;         /* CommandBlockBaseLogic.sendMessage: the last message becomes LastOutput (NULL: chat) */
    int capture_len;
    struct TC *capture_tc; /* [items] that message as the component it was sent as */
    const char *name;      /* ICommandSender.getName override (a command block logic's CustomName, "@" by default) */
    int broadcast;         /* sendCommandFeedback(): notifications also reach the other operators (the local player) */
    int is_logic;          /* a CommandBlockBaseLogic: notifications reach it only while track_output is set */
    int track_output;
    Nbt *stats_holder;     /* CommandResultStats owner when it is not the sender entity (command block, sign) */
    int no_stats;          /* setCommandStat does nothing (FunctionManager's game loop sender) */
    int is_console;        /* MinecraftServer itself: sendMessage goes to the server log, not to a chat window */
    Buf *rcon;             /* RConConsoleSource: sendMessage appends getUnformattedText to its buffer */
    ServerPlayer *remote;  /* an EntityPlayerMP on the other end of a connection: sendMessage is an SPacketChat */
} Sender;

typedef struct Cmd Cmd;

/* one command invocation; CommandException is a longjmp back to the dispatcher */
typedef struct X {
    Sender *s;
    const Cmd *cmd;
    jmp_buf jb;
    char key[160];
    char args[8][320];
    int nargs;
    int usage;             /* WrongUsageException */
    int internal;          /* any other Throwable (commands.generic.exception) */
} X;

static int g_last_success;
static int g_last_stats[ST_COUNT];
/* stands in for the fresh java.util.Random instances of CommandWeather, CommandSpreadPlayers and CommandHelp */
static JRandom g_cmd_rand;

/* rotating buffers for formatted arguments (Object... error / message arguments are strings here) */
static char g_ring[96][128];
static int g_ring_i;
static char *ring(void) { return g_ring[g_ring_i++ % 96]; }
static const char *S_int(long long v) { char *b = ring(); snprintf(b, 128, "%lld", v); return b; }
static const char *S_dbl(double v) { return java_fp_string(v, 0, ring(), 128); }
static const char *S_fmt(const char *fmt, double v) { char *b = ring(); snprintf(b, 128, fmt, v); return b; }

#ifdef __GNUC__
#define NORETURN __attribute__((noreturn))
#else
#define NORETURN
#endif
static NORETURN void xthrowv(X *x, int usage, const char *key, int n, va_list ap);
static NORETURN void xfail(X *x, const char *key, int n, ...);
static NORETURN void xusage(X *x, const char *key);
static NORETURN void xinternal(X *x);

static void xthrowv(X *x, int usage, const char *key, int n, va_list ap) {
    snprintf(x->key, sizeof x->key, "%s", key);
    x->nargs = n > 8 ? 8 : n;
    for (int i = 0; i < x->nargs; i++) {
        const char *a = va_arg(ap, const char *);
        snprintf(x->args[i], sizeof x->args[i], "%s", a ? a : "null");
    }
    x->usage = usage;
    longjmp(x->jb, 1);
}
/* throw new CommandException(key, n args...) */
static void xfail(X *x, const char *key, int n, ...) {
    va_list ap;
    va_start(ap, n);
    xthrowv(x, 0, key, n, ap);
    va_end(ap);
}
/* throw new WrongUsageException(key) */
static void xusage(X *x, const char *key) {
    snprintf(x->key, sizeof x->key, "%s", key);
    x->nargs = 0;
    x->usage = 1;
    longjmp(x->jb, 1);
}
static void xinternal(X *x) { x->internal = 1; xfail(x, "commands.generic.exception", 0); }
/* throw new WrongUsageException(key, args...) */
static NORETURN void xusage_n(X *x, const char *key, int n, ...);
static void xusage_n(X *x, const char *key, int n, ...) {
    va_list ap;
    va_start(ap, n);
    xthrowv(x, 1, key, n, ap);
    va_end(ap);
}
/* rethrows the exception a nested invocation (a try block) caught */
static NORETURN void xrethrow(X *x, const X *y);
static void xrethrow(X *x, const X *y) {
    memcpy(x->key, y->key, sizeof x->key);
    memcpy(x->args, y->args, sizeof x->args);
    x->nargs = y->nargs;
    x->usage = y->usage;
    x->internal = y->internal;
    longjmp(x->jb, 1);
}

static const char *tr_args(const char *key, int n, const char *const *a) {
    const char *v[8] = {0};
    for (int i = 0; i < n && i < 8; i++) v[i] = a[i];
    return i18n_fmt(key, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
}
static const char *tr_va(const char *key, int n, va_list ap) {
    const char *v[8] = {0};
    for (int i = 0; i < n && i < 8; i++) v[i] = va_arg(ap, const char *);
    return tr_args(key, n, v);
}

/* strips the section-sign formatting codes: the server console is not a chat window (vanilla's log4j appender
 * does the same through TextComponent.getUnformattedText) */
static const char *strip_codes(const char *text, char *out, size_t n) {
    size_t o = 0;
    for (const char *p = text; *p && o + 1 < n; ) {
        if ((unsigned char)p[0] == 0xC2 && (unsigned char)p[1] == 0xA7 && p[2]) { p += 3; continue; }
        out[o++] = *p++;
    }
    out[o] = 0;
    return out;
}

typedef struct TC TC;
static void tc_free(TC *c);
static TC *tc_message(const char *style, const char *text, const char *key, int n, const char *const *args);

/* ICommandSender.sendMessage. A command block captures the text as its LastOutput instead of printing it; the
 * dedicated server's console sender writes it to the server log. tc: the message as a component (NULL: a text one) */
static void sender_message_tc(Sender *s, const char *style, const char *text, TC *tc);
static void sender_message(Sender *s, const char *style, const char *text) { sender_message_tc(s, style, text, NULL); }
static void sender_message_tc(Sender *s, const char *style, const char *text, TC *tc) {
    if (!s->feedback) { tc_free(tc); return; }
    if (s->capture) {
        snprintf(s->capture, (size_t)s->capture_len, "%s%s", style, text);
        tc_free(s->capture_tc);
        s->capture_tc = tc ? tc : tc_message(style, text, NULL, 0, NULL);
        return;
    }
    tc_free(tc);
    if (!s->feedback) return;
    if (s->rcon) { buf_push(s->rcon, text, strlen(text)); return; }
    if (s->is_console) {
        char plain[1024];
        char joined[1024];
        snprintf(joined, sizeof joined, "%s%s", style, text);
        sv_log("%s", strip_codes(joined, plain, sizeof plain));
        return;
    }
    if (s->remote) {
        char joined[1024];
        snprintf(joined, sizeof joined, "%s%s", style, text);
        sv_send_chat_text(s->remote, joined, 1);    /* ChatType.SYSTEM */
        return;
    }
    game_chat(s->g, "%s%s", style, text);
}
static void say_raw(Sender *s, const char *text) { sender_message(s, "", text); }

/* A mod's command (sc.commands.register, mods.c), tried when no vanilla command has the name: -1 when no mod has
 * one either, else 1 for success and 0 for failure. reply sends a line to the sender. NULL without the mod layer. */
int (*g_mods_command_hook)(const char *name, const char *sender, Entity *who, World *w, int perm, int argc, char **argv,
                           void (*reply)(void *ctx, const char *text), void *ctx);
static void mod_command_reply(void *ctx, const char *text) { say_raw((Sender *)ctx, text); }
/* the Lua mod that registered a command of this name, or NULL (mod_lua.c) */
const char *(*g_mods_command_owner_hook)(const char *name);
/* [luaevents] the Lua mods' commands in tab completion (ICommand.getTabCompletions, CommandHandler's command names):
 * names: those (and their aliases) the sender may use that start with prefix; complete: the candidates the named
 * command offers for its last argument. Each writes up to max into out and returns how many; NULL without mods. */
int (*g_mods_command_names_hook)(const char *sender, Entity *who, World *w, int perm, const char *prefix, char out[][64], int max);
int (*g_mods_command_complete_hook)(const char *name, const char *sender, Entity *who, World *w, int perm, int argc,
                                    char **argv, char out[][64], int max);
/* nonzero when a Forge mod registered a command (or alias) of this name (the Forge layer) */
int (*g_mods_command_known_hook)(const char *name);
static const Cmd *cmd_find(const char *name);
const char *commands_owner(const char *name) {
    if (!name || !name[0]) return NULL;
    if (cmd_find(name)) return "minecraft";
    return g_mods_command_owner_hook ? g_mods_command_owner_hook(name) : NULL;
}
static void say_tr(Sender *s, const char *style, const char *key, int n, ...) {
    va_list ap;
    const char *v[8] = {0};
    va_start(ap, n);
    for (int i = 0; i < n && i < 8; i++) v[i] = va_arg(ap, const char *);
    va_end(ap);
    const char *t = tr_args(key, n, v);
    /* a command block keeps the TextComponentTranslation it was sent (LastOutput) */
    sender_message_tc(s, style, t, s->capture && s->feedback ? tc_message(style, NULL, key, n < 8 ? n : 8, v) : NULL);
}
/* the local player's sendMessage (reaches the chat even from a muted wrapper, like EntityPlayerMP.sendMessage) */
static void player_say(Sender *s, const char *style, const char *text) {
    if (s->remote) { char j[1024]; snprintf(j, sizeof j, "%s%s", style, text); sv_send_chat_text(s->remote, j, 1); return; }
    if (s->is_console || s->rcon) { sender_message(s, style, text); return; }
    game_chat(s->g, "%s%s", style, text);
}

/* Entity.sendMessage on a named player rather than on the sender: CommandMessage's "incoming" half and
 * CommandMessageRaw both deliver to the player the command names (CommandMessage.java, CommandMessageRaw.java),
 * not to whoever typed it. With one player in the world the two are the same; with a second, /tell and /tellraw
 * went to the sender and the target heard nothing. */
static void send_to_player(Sender *s, Player *p, const char *style, const char *text) {
    char line[1200];
    snprintf(line, sizeof line, "%s%s", style, text);
    ServerPlayer *sp = g_server.running && p ? sv_player_of(&p->e) : NULL;
    if (sp) { sv_send_chat_text(sp, line, 1); return; }
    if (s->is_console || s->rcon) { sender_message(s, style, text); return; }
    game_chat(s->g, "%s", line);
}

/* PlayerList.sendMessage: to every player on the server and the console. CommandBroadcast (/say) and CommandEmote
 * (/me) end here; player_say above is EntityPlayer.sendMessage, which reaches one player. Routing /say through
 * that meant it went back to whoever typed it and to nobody else - a second player on a LAN world or a dedicated
 * server never saw it. */
static void broadcast_say(Sender *s, const char *style, const char *text) {
    if (!server_is_running()) { player_say(s, style, text); return; }
    char line[1200];
    snprintf(line, sizeof line, "%s%s", style, text);
    char *json = sv_text_json(line);
    sv_broadcast_chat_json(json, 1);      /* ChatType.SYSTEM, as PlayerList.sendMessage sends it */
    free(json);
}

/* ---- GameRules ---- */
enum { RULE_BOOL, RULE_NUM, RULE_FUNC, RULE_ANY };
static const struct { const char *name, *def; int type; } RULES[] = {
    {"announceAdvancements", "true", RULE_BOOL}, {"commandBlockOutput", "true", RULE_BOOL},
    {"disableElytraMovementCheck", "false", RULE_BOOL}, {"doDaylightCycle", "true", RULE_BOOL},
    {"doEntityDrops", "true", RULE_BOOL}, {"doFireTick", "true", RULE_BOOL}, {"doLimitedCrafting", "false", RULE_BOOL},
    {"doMobLoot", "true", RULE_BOOL}, {"doMobSpawning", "true", RULE_BOOL}, {"doTileDrops", "true", RULE_BOOL},
    {"doWeatherCycle", "true", RULE_BOOL}, {"gameLoopFunction", "-", RULE_FUNC}, {"keepInventory", "false", RULE_BOOL},
    {"logAdminCommands", "true", RULE_BOOL}, {"maxCommandChainLength", "65536", RULE_NUM},
    {"maxEntityCramming", "24", RULE_NUM}, {"mobGriefing", "true", RULE_BOOL}, {"naturalRegeneration", "true", RULE_BOOL},
    {"randomTickSpeed", "3", RULE_NUM}, {"reducedDebugInfo", "false", RULE_BOOL}, {"sendCommandFeedback", "true", RULE_BOOL},
    {"showDeathMessages", "true", RULE_BOOL}, {"spawnRadius", "10", RULE_NUM}, {"spectatorsGenerateChunks", "true", RULE_BOOL},
};
#define RULE_COUNT ((int)(sizeof RULES / sizeof RULES[0]))

static Nbt *level_data(World *w) {
    if (!w->info.raw) {
        w->info.raw = nbt_new(TAG_COMPOUND, "");
        nbt_add(w->info.raw, nbt_new(TAG_COMPOUND, "Data"));
    }
    Nbt *d = nbt_get(w->info.raw, "Data");
    if (!d) d = nbt_add(w->info.raw, nbt_new(TAG_COMPOUND, "Data"));
    return d;
}
static Nbt *rules_nbt(World *w, int create) {
    while (w->derived_from) w = w->derived_from;    /* DerivedWorldInfo: a dimension's rules are the overworld's */
    if (w->info.game_rules || !create) return w->info.game_rules;
    Nbt *d = level_data(w);
    Nbt *r = nbt_get(d, "GameRules");
    if (!r || r->type != TAG_COMPOUND) r = nbt_add(d, nbt_new(TAG_COMPOUND, "GameRules"));
    w->info.game_rules = r;
    return r;
}
static int rule_index(const char *name) {
    for (int i = 0; i < RULE_COUNT; i++) if (!strcmp(RULES[i].name, name)) return i;
    return -1;
}
/* GameRules.getString: NULL when the rule does not exist */
static const char *rule_get(World *w, const char *name) {
    Nbt *r = rules_nbt(w, 0);
    Nbt *v = r ? nbt_get(r, name) : NULL;
    if (v && v->type == TAG_STRING) return v->str;
    int i = rule_index(name);
    return i >= 0 ? RULES[i].def : NULL;
}
static int rule_bool(World *w, const char *name) { const char *v = rule_get(w, name); return v && !strcmp(v, "true"); }
static int rule_int(World *w, const char *name) {
    const char *v = rule_get(w, name);
    if (!v) return 0;
    if (!strcmp(v, "true")) return 1;
    return mh_get_int(v, 0);
}
/* the rules a mod added (GameRules.addGameRule from the Forge layer), with the type it gave them */
static struct { char name[64]; int type; } g_mod_rules[64];
static int g_mod_rule_count;
static int rule_type(World *w, const char *name) {
    int i = rule_index(name);
    if (i >= 0) return RULES[i].type;
    Nbt *r = rules_nbt(w, 0);
    if (!r || !nbt_get(r, name)) return -1;
    for (i = 0; i < g_mod_rule_count; i++) if (!strcmp(g_mod_rules[i].name, name)) return g_mod_rules[i].type;
    return RULE_ANY;
}
static void rule_set(World *w, const char *name, const char *value) { nbt_set_string(rules_nbt(w, 1), name, value); }

void (*g_gamerule_changed_hook)(World *w, const char *name);

void commands_gamerule_define(World *w, const char *name, const char *value, int type) {
    static const int TYPES[] = {RULE_ANY, RULE_BOOL, RULE_NUM, RULE_FUNC};
    int i;
    if (!w || !name || !value) return;
    rule_set(w, name, value);
    if (rule_index(name) >= 0) return;
    for (i = 0; i < g_mod_rule_count && strcmp(g_mod_rules[i].name, name); i++) {}
    if (i == g_mod_rule_count) {
        if (i == (int)(sizeof g_mod_rules / sizeof g_mod_rules[0])) return;
        snprintf(g_mod_rules[i].name, sizeof g_mod_rules[i].name, "%s", name);
        g_mod_rule_count++;
    }
    g_mod_rules[i].type = type >= 0 && type < 4 ? TYPES[type] : RULE_ANY;
}

/* ---- names ---- */
static const char *player_name(void) { return g_net.username[0] ? g_net.username : "Player"; }
static int is_player(const Entity *e) { return e && e->kind == ENT_PLAYER && e->player; }

/* Entity.getName (players: the profile name; custom name; else entity.<name>.name) */
static const char *ent_name(const Entity *e) {
    /* with a server running there is more than one player, so the name comes from the player list rather than
     * from the local session (EntityPlayerMP.getName is its GameProfile's) */
    if (is_player(e)) {
        ServerPlayer *sp = g_server.running ? sv_player_of(e) : NULL;
        return sp ? sp->name : player_name();
    }
    if (e->custom_name && e->custom_name[0]) return e->custom_name;
    char key[128];
    snprintf(key, sizeof key, "entity.%s.name", e->type && e->type->old_name ? e->type->old_name : "generic");
    /* [player agent] Entity.getName: I18n.translateToLocal hands back the key itself when it has no translation
     * (1.12 has no entity.ItemFrame.name, so an item frame is "entity.ItemFrame.name") */
    const char *v = i18n(key);
    char *b = ring();
    snprintf(b, 128, "%s", v);
    return b;
}
/* Entity.getCachedUniqueIdString */
static const char *ent_uuid(const Entity *e) { char *b = ring(); uuid_string(e->uuid_most, e->uuid_least, b, 128); return b; }

/* ItemStack.getTextComponent: "[" + getDisplayName() + "]" in the rarity colour (EnumRarity: white, yellow, aqua,
 * light purple), the name italic when the stack has a display name. A white, unnamed stack is written without codes
 * (white is the chat's default colour, so it looks the same). */
static const char *stack_text(const ItemStack *st) {
    char name[200];
    if (stack_empty(st)) snprintf(name, sizeof name, "%s", i18n("tile.air.name")[0] && strcmp(i18n("tile.air.name"), "tile.air.name") ? i18n("tile.air.name") : "Air");
    else gui_item_display_name(st, name, sizeof name);
    const Nbt *disp = st->tag ? nbt_get(st->tag, "display") : NULL;
    const Nbt *dn = disp && disp->type == TAG_COMPOUND ? nbt_get(disp, "Name") : NULL;
    int renamed = dn && dn->type == TAG_STRING;                        /* hasDisplayName */
    int code = stack_empty(st) ? 'f' : item_rarity_code(st);
    char *b = ring();
    if (code == 'f' && !renamed) snprintf(b, 128, "[%s]", name);
    else snprintf(b, 128, SECT "%c[" SECT "%c%s%s" SECT "r" SECT "%c]" SECT "r", code, code, renamed ? SECT "o" : "", name, code);
    return b;
}

/* ICommandSender.getName */
static const char *sender_name(const Sender *s) { return s->name ? s->name : s->entity ? ent_name(s->entity) : "@"; }

/* notifyCommandListener (ServerCommandManager.notifyListener in single player): when the sender's
 * sendCommandFeedback() is on, every operator other than the sender - here the local player, an operator while cheats
 * are on - gets the gray italic chat.type.admin "[name: message]"; then the sender itself gets the message unless flag
 * 1 is set, gated by the sendCommandFeedback rule (a command block: its TrackOutput). */
static void notify(X *x, int flags, const char *key, int n, ...) {
    va_list ap;
    va_start(ap, n);
    char msg[1024];
    snprintf(msg, sizeof msg, "%s", tr_va(key, n, ap));
    va_end(ap);
    Sender *s = x->s;
    if (s->broadcast && !s->is_player && s->g->player && s->w->info.allow_commands)
        game_chat(s->g, SECT "7" SECT "o%s", i18n_fmt("chat.type.admin", sender_name(s), msg));
    /* ServerCommandManager.notifyListener: every *other* operator connected to the server sees the same gray
     * italic chat.type.admin line. Nothing runs here in single player - g_server.running is only set once a world
     * is shared to LAN or the dedicated server is up. */
    /* the sender's sendCommandFeedback(): MinecraftServer's is the rule, RConConsoleSource's is always true */
    int op_feedback = s->rcon ? 1 : rule_bool(s->w, "sendCommandFeedback");
    if (g_server.running && op_feedback) {
        ServerPlayer *from = s->entity ? sv_player_of(s->entity) : NULL;
        char line[1200];
        snprintf(line, sizeof line, SECT "7" SECT "o%s", i18n_fmt("chat.type.admin", sender_name(s), msg));
        for (int i = 0; i < g_server.player_count; i++) {
            ServerPlayer *sp = g_server.players[i];
            if (sp == from || !sp->c || sp->perm_level < 1) continue;
            /* the console and RCON only while broadcast-console-to-ops / broadcast-rcon-to-ops say so (asked per
             * operator, as vanilla asks - which is when a missing key gets written into server.properties) */
            if (s->rcon && !sv_props_flag("broadcast-rcon-to-ops", 1)) continue;
            if (s->is_console && !sv_props_flag("broadcast-console-to-ops", 1)) continue;
            sv_send_chat_text(sp, line, 1);   /* ChatType.SYSTEM */
        }
    }
    /* "sender != server": the console's own commands are not logged a second time as "[Server: ...]" */
    if (!s->is_console && rule_bool(s->w, "logAdminCommands")) {
        if (g_server.dedicated) sv_log("[%s: %s]", sender_name(s), msg);
        else log_info("[%s: %s]", sender_name(s), msg);
    }
    int feedback = s->is_logic ? s->track_output : rule_bool(s->w, "sendCommandFeedback");
    if ((!(flags & 1) && feedback) || s->is_console) say_raw(s, msg);
}

static const char *get_entity_name(X *x, const char *s);
static int is_selector(const char *s);
/* ICommandSender.setCommandStat -> CommandResultStats.setCommandStatForSender: the "<Type>Name" holder of the sender's
 * CommandStats, resolved like getEntityName by the sender with every permission, gets the value in the
 * "<Type>Objective" objective - only when it already has a score there. Any CommandException ends it silently. */
static void set_stat(Sender *s, int type, int v) {
    s->stats[type] = v;
    if (s->no_stats) return;
    Nbt *holder = s->stats_holder ? s->stats_holder : s->entity ? s->entity->raw_nbt : NULL;
    const Nbt *cs = holder ? nbt_get(holder, "CommandStats") : NULL;
    if (!cs || cs->type != TAG_COMPOUND) return;
    char kn[64], ko[64];
    snprintf(kn, sizeof kn, "%sName", STAT_NAMES[type]);
    snprintf(ko, sizeof ko, "%sObjective", STAT_NAMES[type]);
    const Nbt *nm = nbt_get(cs, kn), *ob = nbt_get(cs, ko);
    if (!nm || !ob || nm->type != TAG_STRING || ob->type != TAG_STRING || !nm->str || !ob->str || !nm->str[0] || !ob->str[0]) return;
    char target[256], obj[128];
    snprintf(target, sizeof target, "%s", nm->str);
    snprintf(obj, sizeof obj, "%s", ob->str);
    Sender s2 = *s;
    s2.perm = 4;                                  /* canUseCommand is always true */
    X y;
    y.s = &s2; y.cmd = NULL; y.internal = 0; y.usage = 0;
    if (setjmp(y.jb)) return;
    char who[256];
    snprintf(who, sizeof who, "%s", get_entity_name(&y, target));
    SbObjective *o = sb_objective(obj);
    if (!o || !sb_has_score(who, o)) return;
    sb_score_set(sb_score(who, o), v);
}

/* ================================================================== 4. CommandBase helpers */

static int p_int(X *x, const char *s) {
    int v;
    if (!java_parse_int(s, &v)) xfail(x, "commands.generic.num.invalid", 1, s);
    return v;
}
static int p_int_b(X *x, const char *s, int lo, int hi) {
    int v = p_int(x, s);
    if (v < lo) xfail(x, "commands.generic.num.tooSmall", 2, S_int(v), S_int(lo));
    if (v > hi) xfail(x, "commands.generic.num.tooBig", 2, S_int(v), S_int(hi));
    return v;
}
static long long p_long_b(X *x, const char *s, long long lo, long long hi) {
    long long v;
    if (!java_parse_long(s, LLONG_MIN, LLONG_MAX, &v)) xfail(x, "commands.generic.num.invalid", 1, s);
    if (v < lo) xfail(x, "commands.generic.num.tooSmall", 2, S_int(v), S_int(lo));
    if (v > hi) xfail(x, "commands.generic.num.tooBig", 2, S_int(v), S_int(hi));
    return v;
}
static double p_dbl(X *x, const char *s) {
    double d;
    if (!java_parse_double(s, &d) || !isfinite(d)) xfail(x, "commands.generic.num.invalid", 1, s);
    return d;
}
static double p_dbl_b(X *x, const char *s, double lo, double hi) {
    double d = p_dbl(x, s);
    if (d < lo) xfail(x, "commands.generic.num.tooSmall", 2, S_fmt("%.2f", d), S_fmt("%.2f", lo));
    if (d > hi) xfail(x, "commands.generic.num.tooBig", 2, S_fmt("%.2f", d), S_fmt("%.2f", hi));
    return d;
}
static int p_bool(X *x, const char *s) {
    if (!strcmp(s, "true") || !strcmp(s, "1")) return 1;
    if (!strcmp(s, "false") || !strcmp(s, "0")) return 0;
    xfail(x, "commands.generic.boolean.invalid", 1, s);
    return 0;
}

/* CommandBase.CoordinateArg */
typedef struct { double result, amount; int relative; } Coord;

/* parseCoordinate(base, s, min, max, centerBlock) */
static Coord p_coord_b(X *x, double base, const char *s, int min, int max, int center) {
    int rel = s[0] == '~';
    if (rel && isnan(base)) xfail(x, "commands.generic.num.invalid", 1, S_dbl(base));
    double amount = 0.0;
    if (!rel || s[1]) {
        int dot = strchr(s, '.') != NULL;
        amount += p_dbl(x, rel ? s + 1 : s);
        if (!dot && !rel && center) amount += 0.5;
    }
    double r = amount + (rel ? base : 0.0);
    if (min != 0 || max != 0) {
        if (r < min) xfail(x, "commands.generic.num.tooSmall", 2, S_fmt("%.2f", r), S_int(min));
        if (r > max) xfail(x, "commands.generic.num.tooBig", 2, S_fmt("%.2f", r), S_int(max));
    }
    Coord c = {r, amount, rel};
    return c;
}
static Coord p_coord(X *x, double base, const char *s, int center) { return p_coord_b(x, base, s, -30000000, 30000000, center); }

/* parseDouble(base, s, min, max, centerBlock) */
static double p_rel_b(X *x, double base, const char *s, int min, int max, int center) {
    int rel = s[0] == '~';
    if (rel && isnan(base)) xfail(x, "commands.generic.num.invalid", 1, S_dbl(base));
    double d = rel ? base : 0.0;
    if (!rel || s[1]) {
        int dot = strchr(s, '.') != NULL;
        d += p_dbl(x, rel ? s + 1 : s);
        if (!dot && !rel && center) d += 0.5;
    }
    if (min != 0 || max != 0) {
        if (d < min) xfail(x, "commands.generic.num.tooSmall", 2, S_fmt("%.2f", d), S_int(min));
        if (d > max) xfail(x, "commands.generic.num.tooBig", 2, S_fmt("%.2f", d), S_int(max));
    }
    return d;
}
static double p_rel(X *x, double base, const char *s, int center) { return p_rel_b(x, base, s, -30000000, 30000000, center); }

/* parseBlockPos(sender, args, i, centerBlock) */
static void p_blockpos(X *x, char **a, int i, int center, int out[3]) {
    Sender *s = x->s;
    out[0] = floor_i(p_rel_b(x, s->bx, a[i], -30000000, 30000000, center));
    out[1] = floor_i(p_rel_b(x, s->by, a[i + 1], 0, 256, 0));
    out[2] = floor_i(p_rel_b(x, s->bz, a[i + 2], -30000000, 30000000, center));
}

/* World.isBlockLoaded */
/* EntityPlayerMP.setPositionAndUpdate: a command that moves a player must tell that player's client where it is
 * now, or the next CPacketPlayer undoes the move (server_players.c; a no-op for the host and in single player). */
void server_sync_player_position(Entity *e);

static int block_loaded(World *w, int x, int y, int z) {
    return y >= 0 && y < 256 && x >= -30000000 && z >= -30000000 && x < 30000000 && z < 30000000 &&
           world_is_chunk_loaded(w, x >> 4, z >> 4);
}

/* getBlockByText */
static const Block *p_block(X *x, const char *s) {
    char rl[160];
    resloc(s, rl, sizeof rl);
    /* A mod block's registry name is its whole "<modid>:<name>", so a namespace that is not minecraft is looked
     * up unstripped rather than refused. There is no such name with no mods loaded, so this still fails. */
    const Block *b = !strncmp(rl, "minecraft:", 10) ? block_by_name(rl + 10) : block_by_name(rl);
    if (!b) xfail(x, "commands.give.block.notFound", 1, rl);
    return b;
}
static const char *block_rl(const Block *b) {
    char *r = ring();
    snprintf(r, 128, strchr(b->name, ':') ? "%s" : "minecraft:%s", b->name);   /* a mod block carries its own namespace */
    return r;
}

/* Block.getLocalizedName (Block.java:749): I18n.translateToLocal(getTranslationKey() + ".name") - the block's own
 * key, not its item's - overridden by thirteen block classes, each with a fixed key of its own. The table is that
 * list. Going through the block's item instead (Item.getItemFromBlock) answered Items.AIR for every block that has
 * no ItemBlock - bed, cake, cauldron, the repeaters and comparators, and the rest - so /testforblock's failure
 * message called them all "Air"; and a key the language file does not have (tile.bed.name, tile.stone.name) comes
 * back unchanged, exactly as I18n.translateToLocal leaves it. */
static const char *block_local_name(const Block *b) {
    static const struct { const char *block, *key; } OVERRIDE[] = {
        {"stone",                "tile.stone.stone.name"},              /* BlockStone.java:34 */
        {"sponge",               "tile.sponge.dry.name"},               /* BlockSponge.java:37 */
        {"sapling",              "tile.sapling.oak.name"},              /* BlockSapling.java:55 */
        {"prismarine",           "tile.prismarine.rough.name"},         /* BlockPrismarine.java:34 */
        {"skull",                "tile.skull.skeleton.name"},           /* BlockSkull.java:75 */
        {"stone_slab2",          "tile.stoneSlab2.red_sandstone.name"}, /* BlockStoneSlabNew.java:41 */
        {"double_stone_slab2",   "tile.stoneSlab2.red_sandstone.name"},
        {"cobblestone_wall",     "tile.cobbleWall.normal.name"},        /* BlockWall.java:87 */
        {"brewing_stand",        "item.brewingStand.name"},             /* BlockBrewingStand.java:50 */
        {"flower_pot",           "item.flowerPot.name"},                /* BlockFlowerPot.java:53 */
        {"unpowered_repeater",   "item.diode.name"},                    /* BlockRedstoneRepeater.java:38 */
        {"powered_repeater",     "item.diode.name"},
        {"unpowered_comparator", "item.comparator.name"},               /* BlockRedstoneComparator.java:53 */
        {"powered_comparator",   "item.comparator.name"},
        {"standing_banner",      "item.banner.white.name"},             /* BlockBanner.java:43 */
        {"wall_banner",          "item.banner.white.name"},
        /* BlockDoor.java:75: the block's own key with "tile" replaced by "item" */
        {"wooden_door",          "item.doorOak.name"},
        {"iron_door",            "item.doorIron.name"},
        {"spruce_door",          "item.doorSpruce.name"},
        {"birch_door",           "item.doorBirch.name"},
        {"jungle_door",          "item.doorJungle.name"},
        {"acacia_door",          "item.doorAcacia.name"},
        {"dark_oak_door",        "item.doorDarkOak.name"},
    };
    char key[160];
    key[0] = 0;
    for (size_t i = 0; i < sizeof OVERRIDE / sizeof OVERRIDE[0]; i++)
        if (!strcmp(b->name, OVERRIDE[i].block)) { snprintf(key, sizeof key, "%s", OVERRIDE[i].key); break; }
    if (!key[0]) snprintf(key, sizeof key, "tile.%s.name", b->translation_key);
    char *r = ring();
    const char *v = i18n(key);
    snprintf(r, 128, "%s", v == key ? key : v);
    return r;
}

/* getItemByText: returns the item id, 0 for minecraft:air (ItemAir) */
static int p_item(X *x, const char *s) {
    char rl[160];
    resloc(s, rl, sizeof rl);
    if (!strcmp(rl, "minecraft:air")) return 0;
    const Item *it = item_by_name(rl);
    if (!it) xfail(x, "commands.give.item.notFound", 1, rl);
    return it->id;
}
static int item_stack_limit(int id) { const Item *it = item_by_id(id); return it ? it->max_stack : 64; }

/* getBlockStatePropertyValueMap */
typedef struct { int n; int slot[MAX_BLOCK_PROPS]; int val[MAX_BLOCK_PROPS]; } PropMap;
static void p_propmap(X *x, const Block *b, const char *spec, PropMap *m) {
    m->n = 0;
    if (!strcmp(spec, "default")) {
        for (int i = 0; i < b->prop_count; i++) { m->slot[m->n] = i; m->val[m->n++] = bs_get(b->default_state, b->props[i]); }
        return;
    }
    const char *p = spec;
    for (;;) {
        const char *e = strchr(p, ',');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        char piece[128];
        if (len >= sizeof piece) xfail(x, "commands.generic.blockstate.invalid", 2, spec, block_rl(b));
        memcpy(piece, p, len);
        piece[len] = 0;
        char *eq = strchr(piece, '=');
        int ok = 0;
        if (eq) {
            *eq = 0;
            for (int i = 0; i < b->prop_count && !ok; i++) {
                if (strcmp(b->props[i]->name, piece)) continue;
                for (int v = 0; v < b->props[i]->count; v++) {
                    if (strcmp(b->props[i]->values[v], eq + 1)) continue;
                    int k = 0;
                    while (k < m->n && m->slot[k] != i) k++;          /* HashMap.put replaces */
                    m->slot[k] = i;
                    m->val[k] = v;
                    if (k == m->n) m->n++;
                    ok = 1;
                    break;
                }
                if (!ok) break;
            }
        }
        if (!ok) xfail(x, "commands.generic.blockstate.invalid", 2, spec, block_rl(b));
        if (!e) break;
        p = e + 1;
    }
}

/* convertArgToBlockState */
static BState p_state(X *x, const Block *b, const char *spec) {
    int meta;
    if (java_parse_int(spec, &meta)) {
        if (meta < 0) xfail(x, "commands.generic.num.tooSmall", 2, S_int(meta), "0");
        if (meta > 15) xfail(x, "commands.generic.num.tooBig", 2, S_int(meta), "15");
        return block_state_from_meta(b->id, meta);   /* block.getStateFromMeta(i) */
    }
    PropMap m;
    p_propmap(x, b, spec, &m);
    BState s = b->default_state;
    for (int i = 0; i < m.n; i++) s = bs_with(s, b->props[m.slot[i]], m.val[i]);
    return s;
}

static int state_meta(BState s) { int id; return block_state_to_legacy(s, &id); }

/* The chunk stores id << 4 | meta, and block_state_from_legacy fills the properties that only exist in the actual
 * state (fence connections, snowy, stair shape, ...) with their last values (false / east / outer_right ...). stored_form() is what world_get_state
 * returns after a set, vanilla_form() is what vanilla keeps (Block.getStateFromMeta: default state + meta properties). */
static BState stored_form(BState s) { return block_state_from_legacy(BS_ID(s), state_meta(s)); }
static BState vanilla_form(BState s) {
    const Block *b = bs_block(s);
    BState r = stored_form(s), c = b->default_state;
    int m = state_meta(r);
    for (int i = 0; i < b->prop_count; i++) {
        const Property *p = b->props[i];
        int meta_bearing = 0;
        for (int v = 0; v < p->count && !meta_bearing; v++) if (state_meta(bs_with(r, p, v)) != m) meta_bearing = 1;
        if (meta_bearing) c = bs_with(c, p, bs_get(r, p));
    }
    return c;
}

/* convertArgToBlockStatePredicate */
typedef struct { const Block *b; int any, meta; PropMap m; } StatePred;
static void p_state_pred(X *x, const Block *b, const char *spec, StatePred *out) {
    memset(out, 0, sizeof *out);
    out->b = b;
    out->meta = -1;
    if (!strcmp(spec, "*") || !strcmp(spec, "-1")) { out->any = 1; return; }
    int v;
    if (java_parse_int(spec, &v)) { out->meta = v; return; }
    p_propmap(x, b, spec, &out->m);
    out->meta = INT_MIN;
}
static int state_pred_ok(const StatePred *p, BState s) {
    if (p->any) return 1;
    s = vanilla_form(s);
    if (p->meta != INT_MIN) return state_meta(s) == p->meta;
    if (BS_ID(s) != p->b->id) return 0;
    for (int i = 0; i < p->m.n; i++) if (bs_get(s, p->b->props[p->m.slot[i]]) != p->m.val[i]) return 0;
    return 1;
}

/* buildString(args, i) */
static char *build_string(int argc, char **argv, int i) {
    size_t n = 1;
    for (int k = i; k < argc; k++) n += strlen(argv[k]) + 1;
    char *r = xmalloc(n);
    r[0] = 0;
    for (int k = i; k < argc; k++) { if (k > i) strcat(r, " "); strcat(r, argv[k]); }
    return r;
}

/* joinNiceString */
static void join_nice(char *out, size_t n, const char *const *items, int count) {
    out[0] = 0;
    size_t k = 0;
    for (int i = 0; i < count && k < n; i++) {
        const char *sep = i == 0 ? "" : i == count - 1 ? " and " : ", ";
        k += (size_t)snprintf(out + k, n - k, "%s%s", sep, items[i]);
    }
}

/* ItemStack.addEnchantment-free parts: EntityLiving.getSlotForItemStack (EQ_*) */
static int slot_for_stack(const ItemStack *st) {
    if (stack_empty(st)) return EQ_MAINHAND;
    if (st->id == 86 || st->id == 397) return EQ_HEAD;                       /* pumpkin, skull */
    const Item *it = item_by_id(st->id);
    if (it && it->mod_handle > 0) {                                          /* Forge: Item.getEquipmentSlot first */
        int ms = stack_mod_equip_slot(st, NULL);
        if (ms >= 0) return ms;
    }
    if (it && it->kind == ITEM_ARMOR) return EQ_FEET + it->armor_slot;
    if (st->id == 443) return EQ_CHEST;                                      /* elytra */
    if (st->id == 442) return EQ_OFFHAND;                                    /* shield */
    return EQ_MAINHAND;
}

/* ================================================================== 5. EntitySelector */

enum { CLS_ENTITY, CLS_LIVING, CLS_PLAYER };   /* Entity.class, EntityLivingBase.class, EntityPlayerMP.class */
static int cls_ok(const Entity *e, int cls) {
    if (cls == CLS_PLAYER) return is_player(e);
    if (cls == CLS_LIVING) return entity_is_living(e);
    return 1;
}

typedef struct { int n; char key[40][48]; char val[40][160]; } SelMap;
static const char *sm_get(const SelMap *m, const char *k) {
    for (int i = 0; i < m->n; i++) if (!strcmp(m->key[i], k)) return m->val[i];
    return NULL;
}
static int sm_has(const SelMap *m, const char *k) { return sm_get(m, k) != NULL; }
static int sm_int(const SelMap *m, const char *k, int def) { const char *v = sm_get(m, k); return v ? mh_get_int(v, def) : def; }

static const char *const SEL_ARGS[] = {"r", "rm", "l", "lm", "x", "y", "z", "dx", "dy", "dz", "rx", "rxm", "ry", "rym",
                                       "c", "m", "team", "name", "type", "tag", NULL};
static int sel_valid_arg(const char *k) {
    for (int i = 0; SEL_ARGS[i]; i++) if (!strcmp(SEL_ARGS[i], k)) return 1;
    return strlen(k) > 6 && !strncmp(k, "score_", 6);
}

/* TOKEN_PATTERN ^@([pares])(?:\[([^ ]*)\])?$ : kind, and the bracket contents (NULL when absent) */
static int sel_token(const char *s, char *kind, const char **args, int *args_len) {
    if (s[0] != '@' || !s[1] || !strchr("pares", s[1])) return 0;
    if (strchr(s, ' ')) return 0;
    *kind = s[1];
    *args = NULL;
    *args_len = 0;
    if (!s[2]) return 1;
    size_t n = strlen(s);
    if (s[2] != '[' || s[n - 1] != ']' || n < 4) return 0;
    *args = s + 3;
    *args_len = (int)n - 4;
    return 1;
}
static int is_selector(const char *s) { char k; const char *a; int l; return sel_token(s, &k, &a, &l); }

/* getArgumentMap: COMMA_SPLITTER (omitEmptyStrings), EQUAL_SPLITTER (limit 2) */
static void sel_map(X *x, const char *args, int len, SelMap *m) {
    m->n = 0;
    int i = 0;
    while (args && i < len) {
        int j = i;
        while (j < len && args[j] != ',') j++;
        if (j > i) {
            char piece[256];
            int pl = j - i < 255 ? j - i : 255;
            memcpy(piece, args + i, (size_t)pl);
            piece[pl] = 0;
            char *eq = strchr(piece, '=');
            if (eq) *eq = 0;
            if (!sel_valid_arg(piece)) { if (eq) *eq = '='; xfail(x, "commands.generic.selector_argument", 1, piece); }
            int k = 0;
            while (k < m->n && strcmp(m->key[k], piece)) k++;
            if (k < 40) {
                snprintf(m->key[k], sizeof m->key[k], "%s", piece);
                snprintf(m->val[k], sizeof m->val[k], "%s", eq ? eq + 1 : "");
                if (k == m->n) m->n++;
            }
        }
        i = j + 1;
    }
}

/* GameType.parseGameTypeWithDefault(.., NOT_SET) by id or by name / short name; -1 = NOT_SET */
static int gametype_parse(const char *s) {
    static const char *const NAMES[4] = {"survival", "creative", "adventure", "spectator"};
    static const char *const SHORT[4] = {"s", "c", "a", "sp"};
    int v;
    if (java_parse_int(s, &v)) return v >= 0 && v <= 3 ? v : -1;
    for (int i = 0; i < 4; i++) if (!strcmp(NAMES[i], s) || !strcmp(SHORT[i], s)) return i;
    return -1;
}

/* entity tags (Entity.getTags, stored in the "Tags" list of the entity NBT) */
static int ent_has_tag(const Entity *e, const char *tag, int *any) {
    Nbt *l = e->raw_nbt ? nbt_get(e->raw_nbt, "Tags") : NULL;
    *any = l && l->type == TAG_LIST && l->count > 0;
    if (!l || l->type != TAG_LIST) return 0;
    for (int i = 0; i < l->count; i++) if (l->children[i]->type == TAG_STRING && !strcmp(l->children[i]->str, tag)) return 1;
    return 0;
}

/* the scoreboard entry of an entity (players by name, everything else by UUID) */
/* Scoreboard.getPlayerName: EntityPlayerMP's own GameProfile name (ent_name), not the local session's - with
 * a server running every player would otherwise share one scoreboard entry, in memory and in scoreboard.dat. */
static const char *score_entry(const Entity *e) { return is_player(e) ? ent_name(e) : ent_uuid(e); }

typedef struct {
    char kind;
    const SelMap *m;
    Vec3d vec;
    const char *type; int type_neg;
    int lm, l;
    const char *mode; int mode_neg, mode_type;
    const char *team; int team_neg;
    const char *name; int name_neg;
    const char *tag; int tag_neg;
    int radius, no_min, no_max; double min_sq, max_sq;
    int roty, rotx, ry_min, ry_max, rx_min, rx_max;
} SelPred;

static int sel_pred(const SelPred *p, Entity *e) {
    /* getTypePredicates */
    if (p->type && (p->kind == 'e' || p->kind == 'r' || p->kind == 's')) {
        if ((strcmp(entity_type_name(e), p->type) == 0) == p->type_neg) return 0;
    } else if (p->kind != 'e' && p->kind != 's') {
        if (!is_player(e)) return 0;
    }
    /* getXpLevelPredicates */
    if (p->lm > -1 || p->l > -1) {
        if (!is_player(e)) return 0;
        int lv = e->player->xp_level;
        if ((p->lm > -1 && lv < p->lm) || (p->l > -1 && lv > p->l)) return 0;
    }
    /* getGamemodePredicates */
    if (p->mode) {
        if (!is_player(e)) return 0;
        int gt = e->player->game_type;
        if (p->mode_neg ? gt == p->mode_type : gt != p->mode_type) return 0;
    }
    /* getTeamPredicates: EntityLivingBase.getTeam (players by name, others by UUID, tamed animals their owner's) */
    if (p->team) {
        if (!entity_is_living(e)) return 0;
        const SbTeam *t = sb_entity_team(e);
        const char *tn = t ? t->name : "";
        if ((strcmp(tn, p->team) == 0) == p->team_neg) return 0;
    }
    /* getScorePredicates */
    for (int i = 0; i < p->m->n; i++) {
        const char *k = p->m->key[i];
        if (strncmp(k, "score_", 6) || strlen(k) <= 6) continue;
        char obj[64];
        snprintf(obj, sizeof obj, "%s", k + 6);
        int want = mh_get_int(p->m->val[i], 1), is_min = 0;
        size_t ol = strlen(obj);
        if (ol > 4 && !strcmp(obj + ol - 4, "_min")) { is_min = 1; obj[ol - 4] = 0; }
        SbObjective *o = sb_objective(obj);
        if (!o) return 0;
        const char *entry = score_entry(e);
        if (!sb_has_score(entry, o)) return 0;
        int v = sb_score(entry, o)->value;
        if (v < want && is_min) return 0;
        if (v > want && !is_min) return 0;
    }
    /* getNamePredicates */
    if (p->name && (strcmp(ent_name(e), p->name) == 0) == p->name_neg) return 0;
    /* getTagPredicates */
    if (p->tag) {
        int any, has = ent_has_tag(e, p->tag, &any);
        if (!p->tag[0] ? (!any) == p->tag_neg : has == p->tag_neg) return 0;
    }
    /* getRadiusPredicates */
    if (p->radius) {
        double dx = p->vec.x - e->posX, dy = p->vec.y - e->posY, dz = p->vec.z - e->posZ;
        double d = dx * dx + dy * dy + dz * dz;
        if (!((p->no_min || d >= p->min_sq) && (p->no_max || d <= p->max_sq))) return 0;
    }
    /* getRotationsPredicates */
    if (p->roty) {
        int y = wrap_deg_i(floor_i(e->rotationYaw));
        if (p->ry_min > p->ry_max ? !(y >= p->ry_min || y <= p->ry_max) : !(y >= p->ry_min && y <= p->ry_max)) return 0;
    }
    if (p->rotx) {
        int y = wrap_deg_i(floor_i(e->rotationPitch));
        if (p->rx_min > p->rx_max ? !(y >= p->rx_min || y <= p->rx_max) : !(y >= p->rx_min && y <= p->rx_max)) return 0;
    }
    return 1;
}

static int bb_intersects(AABB a, AABB b) {
    return a.minX < b.maxX && a.maxX > b.minX && a.minY < b.maxY && a.maxY > b.minY && a.minZ < b.maxZ && a.maxZ > b.minZ;
}
/* EntitySelector.getAABB */
static AABB sel_aabb(const int bp[3], int dx, int dy, int dz) {
    AABB b;
    b.minX = bp[0] + (dx < 0 ? dx : 0); b.minY = bp[1] + (dy < 0 ? dy : 0); b.minZ = bp[2] + (dz < 0 ? dz : 0);
    b.maxX = bp[0] + (dx < 0 ? 0 : dx) + 1; b.maxY = bp[1] + (dy < 0 ? 0 : dy) + 1; b.maxZ = bp[2] + (dz < 0 ? 0 : dz) + 1;
    return b;
}

static JRandom g_shuffle_rand;
static int g_shuffle_seeded;

/* stable merge sort by squared distance (Collections.sort + ComparisonChain) */
static void sort_by_dist(Entity **a, int n, Vec3d v) {
    if (n < 2) return;
    Entity **tmp = xmalloc(sizeof(Entity *) * (size_t)n);

    for (int w = 1; w < n; w *= 2) {
        for (int lo = 0; lo < n - w; lo += 2 * w) {
            int mid = lo + w, hi = lo + 2 * w < n ? lo + 2 * w : n, i = lo, j = mid, k = 0;
            while (i < mid && j < hi) {
                double di = entity_dist_sq_xyz(a[i], v.x, v.y, v.z), dj = entity_dist_sq_xyz(a[j], v.x, v.y, v.z);
                tmp[k++] = dj < di ? a[j++] : a[i++];
            }
            while (i < mid) tmp[k++] = a[i++];
            while (j < hi) tmp[k++] = a[j++];
            memcpy(a + lo, tmp, sizeof(Entity *) * (size_t)k);
        }
    }

    free(tmp);
}

/* EntitySelector.matchEntities: count written to out (<= max); -1 when s is not a selector */
static int sel_match(X *x, const char *str, int cls, Entity **out, int max) {
    char kind;
    const char *args;
    int alen;
    if (!sel_token(str, &kind, &args, &alen)) return -1;
    Sender *s = x->s;
    if (s->perm < 1) return 0;                              /* canUseCommand(1, "@") */
    SelMap m;
    sel_map(x, args, alen, &m);
    /* isEntityTypeValid */
    const char *type_arg = sm_get(&m, "type");
    char type_rl[160] = "";
    int type_neg = 0;
    if (type_arg) {
        type_neg = type_arg[0] == '!';
        resloc(type_neg ? type_arg + 1 : type_arg, type_rl, sizeof type_rl);
        /* EntityList.isRegistered: any registered type, a mod's too; the exact-name test below keeps "foo:pig" out */
        const EntityType *t = entity_type_by_name(type_rl);
        int ok = !strcmp(type_rl, "minecraft:player") || !strcmp(type_rl, "minecraft:lightning_bolt") ||
                 (t && !(t->flags & ETF_UNKNOWN) && !strcmp(t->name, type_rl));
        if (!ok) { say_tr(s, SECT "c", "commands.generic.entity.invalidType", 1, type_rl); return 0; }
    }
    World *w = s->w;
    int bp[3] = {sm_int(&m, "x", s->bx), sm_int(&m, "y", s->by), sm_int(&m, "z", s->bz)};
    Vec3d vec = s->pos;
    if (sm_has(&m, "x")) vec.x = mh_get_int(sm_get(&m, "x"), floor_i(s->pos.x)) + 0.5;
    if (sm_has(&m, "y")) vec.y = mh_get_int(sm_get(&m, "y"), floor_i(s->pos.y));
    if (sm_has(&m, "z")) vec.z = mh_get_int(sm_get(&m, "z"), floor_i(s->pos.z)) + 0.5;

    SelPred p;
    memset(&p, 0, sizeof p);
    p.kind = kind;
    p.m = &m;
    p.vec = vec;
    p.type = type_arg ? type_rl : NULL;
    p.type_neg = type_neg;
    p.lm = sm_int(&m, "lm", -1);
    p.l = sm_int(&m, "l", -1);
    if ((p.mode = sm_get(&m, "m"))) {
        p.mode_neg = p.mode[0] == '!';
        p.mode_type = gametype_parse(p.mode_neg ? p.mode + 1 : p.mode);
    }
    if ((p.team = sm_get(&m, "team"))) { p.team_neg = p.team[0] == '!'; if (p.team_neg) p.team++; }
    if ((p.name = sm_get(&m, "name"))) { p.name_neg = p.name[0] == '!'; if (p.name_neg) p.name++; }
    if ((p.tag = sm_get(&m, "tag"))) { p.tag_neg = p.tag[0] == '!'; if (p.tag_neg) p.tag++; }
    double rmin = sm_int(&m, "rm", -1), rmax = sm_int(&m, "r", -1);
    p.no_min = rmin < -0.5;
    p.no_max = rmax < -0.5;
    if (!(p.no_min && p.no_max)) {
        p.radius = 1;
        double a = rmin > 1e-4 ? rmin : 1e-4, b = rmax > 1e-4 ? rmax : 1e-4;
        p.min_sq = a * a;
        p.max_sq = b * b;
    }
    if (sm_has(&m, "rym") || sm_has(&m, "ry")) {
        p.roty = 1;
        p.ry_min = wrap_deg_i(sm_int(&m, "rym", 0));
        p.ry_max = wrap_deg_i(sm_int(&m, "ry", 359));
    }
    if (sm_has(&m, "rxm") || sm_has(&m, "rx")) {
        p.rotx = 1;
        p.rx_min = wrap_deg_i(sm_int(&m, "rxm", 0));
        p.rx_max = wrap_deg_i(sm_int(&m, "rx", 359));
    }
    int has_delta = sm_has(&m, "dx") || sm_has(&m, "dy") || sm_has(&m, "dz");
    int dx = sm_int(&m, "dx", 0), dy = sm_int(&m, "dy", 0), dz = sm_int(&m, "dz", 0);

    if (kind == 's') {
        Entity *e = s->entity;
        if (!e || !cls_ok(e, cls)) return 0;
        if (has_delta && !bb_intersects(sel_aabb(bp, dx, dy, dz), e->bb)) return 0;
        if (!sel_pred(&p, e)) return 0;
        if (max > 0) out[0] = e;
        return 1;
    }

    /* filterResults */
    Entity **list = xmalloc(sizeof(Entity *) * MAX_SEL);
    int n = 0;
    int players_only = kind != 'e';
    int r_type = kind == 'r' && type_arg;
    int r = sm_int(&m, "r", -1);
    /* EntitySelector.getWorlds: a selector with none of x, y, z, dx, dy, dz, r, rm searches every world the server
     * has (server.worlds: the overworld, the Nether, the End, then the rest), else the sender's */
    World *worlds[SV_MAX_WORLDS + 1];
    int nworlds = 0;
    int bound = sm_has(&m, "x") || sm_has(&m, "y") || sm_has(&m, "z") || has_delta || sm_has(&m, "r") || sm_has(&m, "rm");
    if (!bound && g_server.running) {
        for (int i = 0; i < SV_MAX_WORLDS; i++) if (g_server.worlds[i]) worlds[nworlds++] = g_server.worlds[i];
    }
    if (!nworlds) worlds[nworlds++] = w;
    enum { Q_PLAYERS, Q_PLAYERS_ALIVE, Q_PLAYERS_BOX, Q_BOX, Q_ALL } q;
    AABB box = {0, 0, 0, 0, 0, 0};
    if (has_delta) {
        box = sel_aabb(bp, dx, dy, dz);
        q = players_only && !r_type ? Q_PLAYERS_BOX : Q_BOX;
    } else if (r >= 0) {
        box.minX = bp[0] - r; box.minY = bp[1] - r; box.minZ = bp[2] - r;
        box.maxX = bp[0] + r + 1; box.maxY = bp[1] + r + 1; box.maxZ = bp[2] + r + 1;
        q = players_only && !r_type ? Q_PLAYERS_ALIVE : Q_BOX;
    } else if (kind == 'a') q = Q_PLAYERS;
    else if (kind == 'p' || (kind == 'r' && !r_type)) q = Q_PLAYERS_ALIVE;
    else q = Q_ALL;
    for (int wi = 0; wi < nworlds; wi++) {
    World *ww = worlds[wi];
    int count_ent = world_entity_count(ww);
    for (int i = 0; i < count_ent && n < MAX_SEL; i++) {
        Entity *e = world_entity_at(ww, i);
        /* [player agent] lightning bolts are World.weatherEffects: in neither loadedEntityList nor the chunk lists the
         * selectors read */
        if (e->type && e->kind != ENT_PLAYER && entity_is_type(e, "lightning_bolt")) continue;
        if (!cls_ok(e, cls)) continue;
        int player_query = q == Q_PLAYERS || q == Q_PLAYERS_ALIVE || q == Q_PLAYERS_BOX;
        if (player_query && !is_player(e)) continue;
        if (!player_query && e->isDead && !is_player(e)) continue;      /* not in the chunk / loaded lists any more */
        if (q != Q_PLAYERS && !entity_is_alive(e)) continue;            /* EntitySelectors.IS_ALIVE */
        if ((q == Q_PLAYERS_BOX || q == Q_BOX) && !bb_intersects(box, e->bb)) continue;
        if (!sel_pred(&p, e)) continue;
        list[n++] = e;
    }
    }

    /* getEntitiesFromPredicates */
    int c = sm_int(&m, "c", kind == 'a' || kind == 'e' ? 0 : 1);
    if (kind == 'p' || kind == 'a' || kind == 'e') sort_by_dist(list, n, vec);
    else if (kind == 'r') {
        if (!g_shuffle_seeded) { jr_seed(&g_shuffle_rand, (int64_t)time(NULL) ^ 0x5DEECE66DLL); g_shuffle_seeded = 1; }
        for (int i = n; i > 1; i--) {
            int j = jr_next_int_n(&g_shuffle_rand, i);
            Entity *t = list[i - 1]; list[i - 1] = list[j]; list[j] = t;
        }
    }
    Entity *se = s->entity;
    if (se && cls_ok(se, cls) && c == 1 && kind != 'r') {
        for (int i = 0; i < n; i++) if (list[i] == se) { list[0] = se; n = 1; break; }
    }
    if (c != 0) {
        if (c < 0) for (int i = 0; i < n / 2; i++) { Entity *t = list[i]; list[i] = list[n - 1 - i]; list[n - 1 - i] = t; }
        int lim = c < 0 ? (c == INT_MIN ? INT_MAX : -c) : c;
        if (n > lim) n = lim;
    }
    int w_n = n < max ? n : max;
    memcpy(out, list, sizeof(Entity *) * (size_t)w_n);
    free(list);
    return w_n;
}

/* EntitySelector.matchesMultiplePlayers */
static int sel_multiple(X *x, const char *str) {
    char kind;
    const char *args;
    int alen;
    if (!sel_token(str, &kind, &args, &alen)) return 0;
    SelMap m;
    sel_map(x, args, alen, &m);
    return sm_int(&m, "c", kind == 'a' || kind == 'e' ? 0 : 1) != 1;
}

/* EntitySelector.matchOneEntity */
static Entity *sel_one(X *x, const char *str, int cls) {
    Entity *out[2];
    int n = sel_match(x, str, cls, out, 2);
    return n == 1 ? out[0] : NULL;
}

/* CommandBase.getPlayer's last resort: PlayerList.getPlayerByUsername. With a server running that is the server's
 * player list; without one there is a single player and it answers to the session name. A command a served player
 * typed must never reach the local client's EntityPlayerSP - a different Player, in a different World, on a
 * different thread once the server has one (server.h). */
static Entity *player_by_name(Sender *s, const char *name) {
    if (g_server.running) {
        ServerPlayer *sp = sv_player_by_name(name);
        if (sp && sp->p) return &sp->p->e;
        if (s->remote) return NULL;
    }
    Player *p = s->g->player;
    return p && str_ieq(name, player_name()) ? &p->e : NULL;
}

/* server_send.c: the two one-player effect packets the commands below need (server_internal.h is the server's
 * own header, so the prototypes are repeated here, as the rest of this file repeats them) */
void sv_send_particles(ServerPlayer *sp, int type, int long_distance, double x, double y, double z,
                       float ox, float oy, float oz, float speed, int count, const int *args, int nargs);
void sv_send_custom_sound(ServerPlayer *sp, const char *name, int category, double x, double y, double z,
                          float vol, float pitch);
void sv_player_set_game_type(ServerPlayer *sp, int gt);   /* EntityPlayerMP.setGameType */
void sv_world_particles(World *w, ServerPlayer *only, int type, int long_distance, double x, double y, double z, int count,
                        double dx, double dy, double dz, double speed, int param);   /* server_send.c */

/* the connection to send a one-player effect over, or NULL for the local client (which plays it itself) */
static ServerPlayer *served_player(Player *p) {
    if (!g_server.running || !p) return NULL;
    ServerPlayer *sp = sv_player_of(&p->e);
    return sp && sp->c ? sp : NULL;
}
static Entity *entity_by_uuid(World *w, int64_t most, int64_t least) {
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (e->uuid_most == most && e->uuid_least == least && !e->isDead) return e;
    }
    return NULL;
}

/* getCommandSenderAsPlayer */
static Player *sender_player(X *x) {
    if (!x->s->is_player || !is_player(x->s->entity)) xfail(x, "commands.generic.player.unspecified", 0);
    return x->s->entity->player;
}

/* CommandBase.getPlayer */
static Player *get_player(X *x, const char *s) {
    Entity *e = sel_one(x, s, CLS_PLAYER);
    int64_t mo, le;
    if (!e && uuid_parse(s, &mo, &le)) { Entity *u = entity_by_uuid(x->s->w, mo, le); if (is_player(u)) e = u; }
    if (!e) e = player_by_name(x->s, s);
    if (!e) xfail(x, "commands.generic.player.notFound", 1, s);
    return e->player;
}

/* CommandBase.getEntity(server, sender, s, clazz) */
static Entity *get_entity(X *x, const char *s, int cls) {
    Entity *e = sel_one(x, s, cls);
    if (!e) e = player_by_name(x->s, s);
    if (!e) {
        int64_t mo, le;
        if (uuid_parse(s, &mo, &le)) e = entity_by_uuid(x->s->w, mo, le);
        else if (java_split_count(s, '-') == 5) xfail(x, "commands.generic.entity.invalidUuid", 1, s);
    }
    if (!e || !cls_ok(e, cls)) xfail(x, "commands.generic.entity.notFound", 1, s);
    return e;
}

/* CommandBase.getEntityList: fills out, returns the count */
static int get_entity_list(X *x, const char *s, Entity **out, int max) {
    if (is_selector(s)) { int n = sel_match(x, s, CLS_ENTITY, out, max); return n < 0 ? 0 : n; }
    out[0] = get_entity(x, s, CLS_ENTITY);
    return 1;
}

/* getChatComponentFromNthArg(sender, args, i, expandSelectors) as formatted text (caller frees) */
static char *chat_from_args(X *x, int argc, char **argv, int i, int expand) {
    SB sb = {0};
    sb_put(&sb, "");
    for (int k = i; k < argc; k++) {
        if (k > i) sb_put(&sb, " ");
        if (expand && is_selector(argv[k])) {
            Entity **l = xmalloc(sizeof(Entity *) * MAX_SEL);
            int n = sel_match(x, argv[k], CLS_ENTITY, l, MAX_SEL);
            if (n <= 0) { free(l); free(sb.b); xfail(x, "commands.generic.selector.notFound", 1, argv[k]); }
            for (int j = 0; j < n; j++) {
                if (j > 0) sb_put(&sb, j == n - 1 ? " and " : ", ");
                char dn[256];
                entity_display_name(l[j], dn, sizeof dn);   /* EntitySelector.matchEntitiesToTextComponent: getDisplayName */
                sb_put(&sb, dn);
            }
            free(l);
        } else sb_put(&sb, argv[k]);
    }
    return sb.b;
}

/* ================================================================== 6. commands */

static int run_line(Sender *s, const char *line);
static const Cmd *cmd_find(const char *name);

/* a mod's tile entity lives in its front end: its record is brought up to date before a command reads it (phase 0)
 * and handed back after the command rewrote it (phase 1). NULL without the mod layer. */
int (*g_mods_tile_command_hook)(World *w, int x, int y, int z, int phase);
/* tile_get_or_create for a command: a mod's tile entity's record too, made or brought up to date */
static Nbt *cmd_tile(World *w, int x, int y, int z) {
    if (g_mods_tile_command_hook && g_mods_tile_command_hook(w, x, y, z, 0)) return tile_get(w, x, y, z);
    return tile_get_or_create(w, x, y, z);
}

/* shared block helpers */
static void clear_inventory(World *w, int x, int y, int z) {           /* IInventory.clear */
    /* [luaent] a mod's tile entity: its live inventory written to its record, emptied there and read back */
    if (g_mods_tile_command_hook && g_mods_tile_command_hook(w, x, y, z, 0)) {
        Nbt *t = tile_get(w, x, y, z);
        if (t) nbt_remove(t, "Items");
        g_mods_tile_command_hook(w, x, y, z, 1);
        return;
    }
    Nbt *t = tile_get(w, x, y, z);
    if (t) nbt_remove(t, "Items");
}
static void mark_tile_dirty(World *w, int x, int z) {
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (c) c->is_modified = 1;
}
/* TileEntity.readFromNBT: the compound's content becomes `src` (id kept, x/y/z forced) */
void tile_spawner_mark_read(Nbt *t);   /* tileentity.c */
static void tile_read_nbt(World *w, Nbt *te, const Nbt *src, int x, int y, int z) {
    char id[96];
    snprintf(id, sizeof id, "%s", nbt_string(te, "id", ""));
    for (int i = 0; i < te->count; i++) nbt_free(te->children[i]);
    free(te->children);
    te->children = NULL;
    te->count = 0;
    for (int i = 0; i < src->count; i++) {
        Nbt *c = nbt_clone(src->children[i]);
        free(c->name);
        c->name = xstrdup(src->children[i]->name ? src->children[i]->name : "");
        nbt_add(te, c);
    }
    if (id[0]) nbt_set_string(te, "id", id);
    nbt_set_int(te, TAG_INT, "x", x);
    nbt_set_int(te, TAG_INT, "y", y);
    nbt_set_int(te, TAG_INT, "z", z);
    if (!strcmp(id, "minecraft:mob_spawner")) tile_spawner_mark_read(te);   /* [adv] MobSpawnerBaseLogic.readFromNBT */
    mark_tile_dirty(w, x, z);
    if (g_mods_tile_command_hook) g_mods_tile_command_hook(w, x, y, z, 1);
}
int (*g_mods_block_has_tile_hook)(int block_id);   /* mods_tiles.c; NULL without the mod layer */
static int block_has_te(const Block *b) {
    return (b->flags & BF_HAS_TILE_ENTITY) != 0 || (g_mods_block_has_tile_hook && g_mods_block_has_tile_hook(b->id));
}
static void redraw(World *w, int x, int y, int z) {
    BState s = world_get_state(w, x, y, z);
    if (w->on_block_change) w->on_block_change(w->listener_ctx, x, y, z, s, s, 3);
}

/* ---- AdvancementCommand ---- */
static const struct { const char *name; int parents, children; } ADV_MODES[] = {
    {"only", 0, 0}, {"through", 1, 1}, {"from", 0, 1}, {"until", 1, 0}, {"everything", 1, 1}};

static Advancement *find_adv(X *x, const char *id) {
    advancements_init();
    char rl[160];
    resloc(id, rl, sizeof rl);
    Advancement *a = adv_get(rl);
    if (!a) xfail(x, "commands.advancement.advancementNotFound", 1, id);
    return a;
}
static int adv_crit_index(const Advancement *a, const char *c) {
    for (int i = 0; i < a->criteria_count; i++) if (!strcmp(a->criteria[i].name, c)) return i;
    return -1;
}
static int adv_perform(Player *p, Advancement *a, int grant) {
    /* the progress is the target player's own: its PlayerAdvancements when the server serves it, the local
     * client's otherwise (advancements.h) */
    if (grant) {
        if (adv_player_is_done(p, a)) return 0;
        for (int i = 0; i < a->criteria_count; i++)
            if (!adv_player_obtained(p, a, i, NULL)) adv_grant(p, a, a->criteria[i].name);
        return 1;
    }
    if (!adv_player_has_progress(p, a)) return 0;
    for (int i = 0; i < a->criteria_count; i++)
        if (adv_player_obtained(p, a, i, NULL)) adv_revoke(p, a, a->criteria[i].name);
    return 1;
}
static void adv_collect_children(Advancement *a, Advancement ***l, int *n) {
    for (int i = 0; i < a->child_count; i++) {
        *l = xrealloc(*l, sizeof(Advancement *) * (size_t)(*n + 1));
        (*l)[(*n)++] = a->children[i];
        adv_collect_children(a->children[i], l, n);
    }
}
static void c_advancement(X *x, int argc, char **argv) {
    if (argc < 1) xusage(x, "commands.advancement.usage");
    int grant = !strcmp(argv[0], "grant"), revoke = !strcmp(argv[0], "revoke");
    advancements_init();
    if (grant || revoke) {
        const char *base = grant ? "commands.advancement.grant" : "commands.advancement.revoke";
        char key[128];
        snprintf(key, sizeof key, "%s.usage", base);
        if (argc < 3) xfail(x, key, 0);
        Player *p = get_player(x, argv[1]);
        int mode = -1;
        for (int i = 0; i < 5; i++) if (!strcmp(ADV_MODES[i].name, argv[2])) mode = i;
        if (mode < 0) xfail(x, key, 0);
        const char *mn = ADV_MODES[mode].name;
        if (mode == 4) {
            if (argc != 3) { snprintf(key, sizeof key, "%s.%s.usage", base, mn); xfail(x, key, 0); }
            int n = 0;
            for (int i = 0; i < adv_count(); i++) n += adv_perform(p, adv_at(i), grant);
            if (n == 0) { snprintf(key, sizeof key, "%s.%s.failed", base, mn); xfail(x, key, 1, ent_name(&p->e)); }
            snprintf(key, sizeof key, "%s.%s.success", base, mn);
            notify(x, 0, key, 2, ent_name(&p->e), S_int(n));
            return;
        }
        if (argc < 4) { snprintf(key, sizeof key, "%s.%s.usage", base, mn); xfail(x, key, 0); }
        Advancement *a = find_adv(x, argv[3]);
        if (mode == 0 && argc == 5) {
            if (adv_crit_index(a, argv[4]) < 0) xfail(x, "commands.advancement.criterionNotFound", 2, a->id, argv[4]);
            int ok = grant ? adv_grant(p, a, argv[4]) : adv_revoke(p, a, argv[4]);
            if (!ok) { snprintf(key, sizeof key, "%s.criterion.failed", base); xfail(x, key, 3, a->id, ent_name(&p->e), argv[4]); }
            snprintf(key, sizeof key, "%s.criterion.success", base);
            notify(x, 0, key, 3, a->id, ent_name(&p->e), argv[4]);
            return;
        }
        if (argc != 4) { snprintf(key, sizeof key, "%s.%s.usage", base, mn); xfail(x, key, 0); }
        Advancement **l = NULL;
        int ln = 0;
        if (ADV_MODES[mode].parents)
            for (Advancement *q = a->parent; q; q = q->parent) { l = xrealloc(l, sizeof(Advancement *) * (size_t)(ln + 1)); l[ln++] = q; }
        l = xrealloc(l, sizeof(Advancement *) * (size_t)(ln + 1));
        l[ln++] = a;
        if (ADV_MODES[mode].children) adv_collect_children(a, &l, &ln);
        int n = 0;
        for (int i = 0; i < ln; i++) n += adv_perform(p, l[i], grant);
        free(l);
        if (n == 0) { snprintf(key, sizeof key, "%s.%s.failed", base, mn); xfail(x, key, 2, a->id, ent_name(&p->e)); }
        snprintf(key, sizeof key, "%s.%s.success", base, mn);
        notify(x, 0, key, 3, a->id, ent_name(&p->e), S_int(n));
        return;
    }
    if (strcmp(argv[0], "test")) xusage(x, "commands.advancement.usage");
    if (argc == 3) {
        Player *tp = get_player(x, argv[1]);
        Advancement *a = find_adv(x, argv[2]);
        if (!adv_player_is_done(tp, a)) xfail(x, "commands.advancement.test.advancement.notDone", 2, ent_name(&tp->e), a->id);
        notify(x, 0, "commands.advancement.test.advancement.success", 2, ent_name(&tp->e), a->id);
        return;
    }
    if (argc != 4) xusage(x, "commands.advancement.test.usage");
    Player *tp = get_player(x, argv[1]);
    Advancement *a = find_adv(x, argv[2]);
    int ci = adv_crit_index(a, argv[3]);
    if (ci < 0) xfail(x, "commands.advancement.criterionNotFound", 2, a->id, argv[3]);
    if (!adv_player_obtained(tp, a, ci, NULL)) xfail(x, "commands.advancement.test.criterion.notDone", 3, ent_name(&tp->e), a->id, argv[3]);
    notify(x, 0, "commands.advancement.test.criterion.success", 3, ent_name(&tp->e), a->id, argv[3]);
}

/* ---- ITextComponent: the deserializer, TextComponentUtils.processComponent and the serializer ----
 * A component is kept as vanilla's object graph (TC below) so that what /tellraw and /title send, and what a
 * resolved written book stores, is the JSON vanilla's ITextComponent.Serializer writes for it: style keys first
 * (bold, italic, underlined, strikethrough, obfuscated, color, insertion, clickEvent, hoverEvent), then "extra", then
 * the content (text / translate + with / score / selector / keybind), with Gson's HTML-safe string escapes. */
enum { TC_OK, TC_PARSE, TC_RUNTIME, TC_NONE };
enum { TK_TEXT, TK_TRANSLATE, TK_SCORE, TK_SELECTOR, TK_KEYBIND };
typedef struct { char *s; TC *c; } TCArg;   /* a TextComponentTranslation argument: a String, a component or null */
struct TC {
    int kind;
    char *a;                 /* text, translation key, score name, selector or keybind */
    char *objective, *value; /* TextComponentScore */
    TCArg *args;
    int nargs;
    TC **sib;
    int nsib;
    signed char flag[5];     /* bold, italic, underlined, strikethrough, obfuscated: -1 = null */
    int color;               /* TextFormatting ordinal, -1 = null */
    char *insertion;
    int click;               /* ClickEvent.Action + 1 (0: none) */
    char *click_value;
    int hover;               /* HoverEvent.Action + 1 (0: none) */
    TC *hover_value;
};
static const char *const TC_FLAGS[5] = {"bold", "italic", "underlined", "strikethrough", "obfuscated"};
static const char *const TC_CLICK[5] = {"open_url", "open_file", "run_command", "suggest_command", "change_page"};
static const char *const TC_HOVER[3] = {"show_text", "show_item", "show_entity"};

static TC *tc_new(int kind, const char *a) {
    TC *c = xcalloc(1, sizeof *c);
    c->kind = kind;
    c->a = xstrdup(a ? a : "");
    memset(c->flag, -1, sizeof c->flag);
    c->color = -1;
    return c;
}
static void tc_free(TC *c) {
    if (!c) return;
    free(c->a); free(c->objective); free(c->value); free(c->insertion); free(c->click_value);
    for (int i = 0; i < c->nargs; i++) { free(c->args[i].s); tc_free(c->args[i].c); }
    free(c->args);
    for (int i = 0; i < c->nsib; i++) tc_free(c->sib[i]);
    free(c->sib);
    tc_free(c->hover_value);
    free(c);
}
static void tc_append(TC *c, TC *s) {
    c->sib = xrealloc(c->sib, sizeof(TC *) * (size_t)(c->nsib + 1));
    c->sib[c->nsib++] = s;
}
static int tc_style_empty(const TC *c) {
    for (int i = 0; i < 5; i++) if (c->flag[i] >= 0) return 0;
    return c->color < 0 && !c->insertion && !c->click && !c->hover;
}
static TC *tc_clone(const TC *c) {
    TC *r = tc_new(c->kind, c->a);
    r->objective = c->objective ? xstrdup(c->objective) : NULL;
    r->value = c->value ? xstrdup(c->value) : NULL;
    r->nargs = c->nargs;
    r->args = xcalloc((size_t)(c->nargs > 0 ? c->nargs : 1), sizeof(TCArg));
    for (int i = 0; i < c->nargs; i++) {
        r->args[i].s = c->args[i].s ? xstrdup(c->args[i].s) : NULL;
        r->args[i].c = c->args[i].c ? tc_clone(c->args[i].c) : NULL;
    }
    for (int i = 0; i < c->nsib; i++) tc_append(r, tc_clone(c->sib[i]));
    memcpy(r->flag, c->flag, sizeof r->flag);
    r->color = c->color;
    r->insertion = c->insertion ? xstrdup(c->insertion) : NULL;
    r->click = c->click;
    r->click_value = c->click_value ? xstrdup(c->click_value) : NULL;
    r->hover = c->hover;
    r->hover_value = c->hover_value ? tc_clone(c->hover_value) : NULL;
    return r;
}
/* Style.createShallowCopy */
static void tc_copy_style(TC *to, const TC *from) {
    memcpy(to->flag, from->flag, sizeof to->flag);
    to->color = from->color;
    free(to->insertion);
    to->insertion = from->insertion ? xstrdup(from->insertion) : NULL;
    to->click = from->click;
    free(to->click_value);
    to->click_value = from->click_value ? xstrdup(from->click_value) : NULL;
    to->hover = from->hover;
    tc_free(to->hover_value);
    to->hover_value = from->hover_value ? tc_clone(from->hover_value) : NULL;   /* the same HoverEvent object */
}

/* JsonElement.getAsString (a primitive, or an array of exactly one element that has one); NULL when it throws */
static const char *tc_as_string(const JVal *v) {
    if (!v) return NULL;
    if (v->type == J_STR) return v->str;
    if (v->type == J_BOOL) return v->boolean ? "true" : "false";
    if (v->type == J_NUM) return v->str ? v->str : "0";
    if (v->type == J_ARR && v->count == 1) return tc_as_string(v->items[0]);
    return NULL;
}
static int tc_is_prim(const JVal *v) { return v && (v->type == J_STR || v->type == J_NUM || v->type == J_BOOL); }
/* JsonElement.getAsBoolean: Boolean.parseBoolean of a string; -1 when it throws */
static int tc_as_bool(const JVal *v) {
    if (!v) return -1;
    if (v->type == J_BOOL) return v->boolean;
    if (v->type == J_ARR && v->count == 1) return tc_as_bool(v->items[0]);
    if (v->type != J_STR && v->type != J_NUM) return -1;
    const char *s = tc_as_string(v);
    return (s[0] | 32) == 't' && (s[1] | 32) == 'r' && (s[2] | 32) == 'u' && (s[3] | 32) == 'e' && !s[4];
}

static TC *tc_parse(const JVal *j, int *err);

/* ITextComponent.Serializer.deserialize; NULL with *err == TC_OK is a null component (an empty array) */
static TC *tc_parse(const JVal *j, int *err) {
    if (*err) return NULL;
    if (tc_is_prim(j)) return tc_new(TK_TEXT, tc_as_string(j));
    if (j->type == J_NULL) { *err = TC_PARSE; return NULL; }   /* "Don't know how to turn null into a Component" */
    if (j->type == J_ARR) {
        TC *c = NULL;
        for (int i = 0; i < j->count && !*err; i++) {
            TC *s = tc_parse(j->items[i], err);
            if (*err) { tc_free(s); break; }
            if (!c) c = s;
            else if (!s) *err = TC_RUNTIME;                    /* appendSibling(null) */
            else tc_append(c, s);
        }
        if (*err) { tc_free(c); return NULL; }
        return c;
    }
    const JVal *t;
    TC *c = NULL;
    if ((t = json_get(j, "text"))) {
        const char *s = tc_as_string(t);
        if (!s) { *err = TC_RUNTIME; return NULL; }
        c = tc_new(TK_TEXT, s);
    } else if ((t = json_get(j, "translate"))) {
        const char *s = tc_as_string(t);
        if (!s) { *err = TC_RUNTIME; return NULL; }
        c = tc_new(TK_TRANSLATE, s);
        const JVal *w = json_get(j, "with");
        if (w) {
            if (w->type != J_ARR) { tc_free(c); *err = TC_RUNTIME; return NULL; }
            c->args = xcalloc((size_t)(w->count > 0 ? w->count : 1), sizeof(TCArg));
            for (int i = 0; i < w->count; i++) {
                TC *a = tc_parse(w->items[i], err);
                c->nargs++;
                if (*err) { tc_free(a); tc_free(c); return NULL; }
                /* a plain TextComponentString argument (no style, no siblings) becomes its String */
                if (a && a->kind == TK_TEXT && tc_style_empty(a) && !a->nsib) { c->args[i].s = xstrdup(a->a); tc_free(a); }
                else c->args[i].c = a;
            }
        }
    } else if ((t = json_get(j, "score"))) {
        if (t->type != J_OBJ) { *err = TC_RUNTIME; return NULL; }
        const JVal *n = json_get(t, "name"), *o = json_get(t, "objective"), *v = json_get(t, "value");
        if (!n || !o || !tc_is_prim(n) || !tc_is_prim(o) || (v && !tc_is_prim(v))) { *err = TC_PARSE; return NULL; }
        c = tc_new(TK_SCORE, tc_as_string(n));
        c->objective = xstrdup(tc_as_string(o));
        if (v) c->value = xstrdup(tc_as_string(v));
    } else if ((t = json_get(j, "selector")) || (t = json_get(j, "keybind"))) {
        if (!tc_is_prim(t)) { *err = TC_PARSE; return NULL; }
        c = tc_new(json_get(j, "selector") ? TK_SELECTOR : TK_KEYBIND, tc_as_string(t));
    } else {
        *err = TC_PARSE;
        return NULL;
    }
    const JVal *extra = json_get(j, "extra");
    if (extra) {
        if (extra->type != J_ARR) { tc_free(c); *err = TC_RUNTIME; return NULL; }
        if (extra->count <= 0) { tc_free(c); *err = TC_PARSE; return NULL; }   /* "Unexpected empty array of components" */
        for (int i = 0; i < extra->count; i++) {
            TC *s = tc_parse(extra->items[i], err);
            if (!*err && !s) *err = TC_RUNTIME;
            if (*err) { tc_free(s); tc_free(c); return NULL; }
            tc_append(c, s);
        }
    }
    /* Style.Serializer.deserialize */
    for (int i = 0; i < 5; i++) {
        const JVal *f = json_get(j, TC_FLAGS[i]);
        if (!f) continue;
        int b = tc_as_bool(f);
        if (b < 0) { tc_free(c); *err = TC_RUNTIME; return NULL; }
        c->flag[i] = (signed char)b;
    }
    if ((t = json_get(j, "color"))) {   /* EnumTypeAdapterFactory: nextString of a string or a number, else it throws */
        if (t->type == J_STR || t->type == J_NUM) {
            const char *s = tc_as_string(t);
            for (int i = 0; i < 22 && c->color < 0; i++) if (!strcmp(sb_formatting_name(i), s)) c->color = i;
        } else if (t->type != J_NULL) { tc_free(c); *err = TC_RUNTIME; return NULL; }
    }
    if ((t = json_get(j, "insertion"))) {
        const char *s = tc_as_string(t);
        if (!s) { tc_free(c); *err = TC_RUNTIME; return NULL; }
        c->insertion = xstrdup(s);
    }
    if ((t = json_get(j, "clickEvent"))) {
        if (t->type != J_OBJ) { tc_free(c); *err = TC_RUNTIME; return NULL; }
        const JVal *a = json_get(t, "action"), *v = json_get(t, "value");
        if ((a && !tc_is_prim(a)) || (v && !tc_is_prim(v))) { tc_free(c); *err = TC_RUNTIME; return NULL; }
        int act = 0;
        for (int k = 0; a && k < 5; k++) if (!strcmp(TC_CLICK[k], tc_as_string(a))) act = k + 1;
        if (act && v && act != 2) { c->click = act; c->click_value = xstrdup(tc_as_string(v)); }   /* open_file: not in chat */
    }
    if ((t = json_get(j, "hoverEvent"))) {
        if (t->type != J_OBJ) { tc_free(c); *err = TC_RUNTIME; return NULL; }
        const JVal *a = json_get(t, "action"), *v = json_get(t, "value");
        if (a && !tc_is_prim(a)) { tc_free(c); *err = TC_RUNTIME; return NULL; }
        TC *val = v && v->type != J_NULL ? tc_parse(v, err) : NULL;
        if (*err) { tc_free(val); tc_free(c); return NULL; }
        int act = 0;
        for (int k = 0; a && k < 3; k++) if (!strcmp(TC_HOVER[k], tc_as_string(a))) act = k + 1;
        if (act && val) { c->hover = act; c->hover_value = val; }
        else tc_free(val);
    }
    return c;
}

/* JsonWriter with htmlSafe (Gson's default, which ITextComponent.Serializer's GSON keeps) */
static void tc_quote(SB *b, const char *s) {
    sb_put(b, "\"");
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        char t[8];
        switch (*p) {
        case '"': sb_put(b, "\\\""); break;
        case '\\': sb_put(b, "\\\\"); break;
        case '\t': sb_put(b, "\\t"); break;
        case '\b': sb_put(b, "\\b"); break;
        case '\n': sb_put(b, "\\n"); break;
        case '\r': sb_put(b, "\\r"); break;
        case '\f': sb_put(b, "\\f"); break;
        case '<': case '>': case '&': case '=': case '\'':
            snprintf(t, sizeof t, "\\u%04x", *p);
            sb_put(b, t);
            break;
        default:
            if (*p < 0x20) { snprintf(t, sizeof t, "\\u%04x", *p); sb_put(b, t); }
            else if (*p == 0xE2 && p[1] == 0x80 && (p[2] == 0xA8 || p[2] == 0xA9)) { sb_put(b, p[2] == 0xA8 ? "\\u2028" : "\\u2029"); p += 2; }
            else { t[0] = (char)*p; t[1] = 0; sb_put(b, t); }
        }
    }
    sb_put(b, "\"");
}

/* ITextComponent.Serializer.serialize */
static void tc_write(SB *b, const TC *c) {
    int first = 1;
#define TC_KEY(k) do { sb_put(b, first ? "{" : ","); first = 0; tc_quote(b, k); sb_put(b, ":"); } while (0)
    for (int i = 0; i < 5; i++) if (c->flag[i] >= 0) { TC_KEY(TC_FLAGS[i]); sb_put(b, c->flag[i] ? "true" : "false"); }
    if (c->color >= 0) { TC_KEY("color"); tc_quote(b, sb_formatting_name(c->color)); }
    if (c->insertion) { TC_KEY("insertion"); tc_quote(b, c->insertion); }
    if (c->click) {
        TC_KEY("clickEvent");
        sb_put(b, "{\"action\":");
        tc_quote(b, TC_CLICK[c->click - 1]);
        sb_put(b, ",\"value\":");
        tc_quote(b, c->click_value);
        sb_put(b, "}");
    }
    if (c->hover) {
        TC_KEY("hoverEvent");
        sb_put(b, "{\"action\":");
        tc_quote(b, TC_HOVER[c->hover - 1]);
        sb_put(b, ",\"value\":");
        tc_write(b, c->hover_value);
        sb_put(b, "}");
    }
    if (c->nsib) {
        TC_KEY("extra");
        sb_put(b, "[");
        for (int i = 0; i < c->nsib; i++) { if (i) sb_put(b, ","); tc_write(b, c->sib[i]); }
        sb_put(b, "]");
    }
    switch (c->kind) {
    case TK_TEXT: TC_KEY("text"); tc_quote(b, c->a); break;
    case TK_TRANSLATE:
        TC_KEY("translate");
        tc_quote(b, c->a);
        if (c->nargs > 0) {
            sb_put(b, ",\"with\":[");
            for (int i = 0; i < c->nargs; i++) {
                if (i) sb_put(b, ",");
                if (c->args[i].c) tc_write(b, c->args[i].c);
                else tc_quote(b, c->args[i].s ? c->args[i].s : "null");   /* String.valueOf */
            }
            sb_put(b, "]");
        }
        break;
    case TK_SCORE:
        TC_KEY("score");
        sb_put(b, "{\"name\":");
        tc_quote(b, c->a);
        sb_put(b, ",\"objective\":");
        tc_quote(b, c->objective ? c->objective : "");
        sb_put(b, ",\"value\":");
        tc_quote(b, c->value ? c->value : "");
        sb_put(b, "}");
        break;
    case TK_SELECTOR: TC_KEY("selector"); tc_quote(b, c->a); break;
    default: TC_KEY("keybind"); tc_quote(b, c->a); break;
    }
    sb_put(b, "}");
#undef TC_KEY
}

/* a TextComponentTranslation(key, args) (or, key NULL, a TextComponentString(text)) with the style a run of
 * section-sign codes sets (CommandBase's red errors, the grey italic admin echo) */
static TC *tc_message(const char *style, const char *text, const char *key, int n, const char *const *args) {
    TC *c = tc_new(key ? TK_TRANSLATE : TK_TEXT, key ? key : text);
    if (key) {
        c->nargs = n;
        c->args = xcalloc((size_t)(n > 0 ? n : 1), sizeof(TCArg));
        for (int i = 0; i < n; i++) c->args[i].s = xstrdup(args[i] ? args[i] : "null");
    }
    for (const unsigned char *p = (const unsigned char *)(style ? style : ""); p[0]; p++) {
        if (p[0] != 0xC2 || p[1] != 0xA7 || !p[2]) continue;
        char code = (char)(p[2] | 32);
        p += 2;
        for (int i = 0; i < 22; i++) {
            if (sb_formatting_code(i) != code) continue;
            if (i < 16) c->color = i;
            else if (i == 16) c->flag[4] = 1;   /* obfuscated */
            else if (i == 17) c->flag[0] = 1;   /* bold */
            else if (i == 18) c->flag[3] = 1;   /* strikethrough */
            else if (i == 19) c->flag[2] = 1;   /* underline */
            else if (i == 20) c->flag[1] = 1;   /* italic */
        }
    }
    return c;
}

/* the JSON of a component (malloc'd) */
static char *tc_to_json(const TC *c) {
    SB b = {0};
    sb_put(&b, "");
    tc_write(&b, c);
    return b.b;
}

/* NBTTagString.quoteAndEscape */
static void tc_quote_nbt(SB *b, const char *s) {
    sb_put(b, "\"");
    for (; *s; s++) {
        char t[3] = {0, 0, 0};
        if (*s == '"' || *s == '\\') { t[0] = '\\'; t[1] = *s; } else t[0] = *s;
        sb_put(b, t);
    }
    sb_put(b, "\"");
}

/* Entity.getName: a custom name, the player's name, EntityItem's "item." + its translation key, a tamed ocelot's
 * "Cat", else "entity.<EntityList name>.name" - each through the server's I18n */
static void tc_entity_name(Entity *e, char *out, size_t n) {
    char key[160];
    if (is_player(e)) { snprintf(out, n, "%s", ent_name(e)); return; }
    if (e->custom_name && e->custom_name[0]) { snprintf(out, n, "%s", e->custom_name); return; }
    if (e->kind == ENT_ITEM) {
        const ItemStack *st = entity_display_item(e);
        snprintf(key, sizeof key, "item.%s", stack_empty(st) ? "air" : item_translation_key(st));
        snprintf(out, n, "%s", i18n(key));
        return;
    }
    if (entity_is_type(e, "ocelot") && entity_get_int(e, "tamed", 0)) { snprintf(out, n, "%s", i18n("entity.Cat.name")); return; }
    if (e->type && e->type->old_name && !(e->type->flags & ETF_UNKNOWN)) snprintf(key, sizeof key, "entity.%s.name", e->type->old_name);
    else snprintf(key, sizeof key, "entity.generic.name");
    snprintf(out, n, "%s", i18n(key));
}

/* Entity.getHoverEvent: show_entity with NBTTagCompound{name, id, type}.toString() (HashMap order name, id, type;
 * players have no EntityList key, so no type) */
static TC *tc_entity_hover(Entity *e) {
    char name[256], uuid[64];
    tc_entity_name(e, name, sizeof name);
    uuid_string(e->uuid_most, e->uuid_least, uuid, sizeof uuid);
    SB b = {0};
    sb_put(&b, "{name:");
    tc_quote_nbt(&b, name);
    sb_put(&b, ",id:");
    tc_quote_nbt(&b, uuid);
    const char *type = is_player(e) ? NULL : entity_type_name(e);
    if (type && type[0]) {
        char rl[160];
        snprintf(rl, sizeof rl, "%s%s", strchr(type, ':') ? "" : "minecraft:", type);
        sb_put(&b, ",type:");
        tc_quote_nbt(&b, rl);
    }
    sb_put(&b, "}");
    TC *t = tc_new(TK_TEXT, b.b);
    free(b.b);
    return t;
}

/* Entity.getDisplayName / EntityPlayer.getDisplayName / EntityVillager.getDisplayName */
static TC *tc_entity_display(Entity *e) {
    char name[256], shown[320];
    TC *c;
    if (!is_player(e) && !(e->custom_name && e->custom_name[0]) && entity_is_type(e, "villager")) {
        const char *career = villager_career_name(entity_get_int(e, "villager.profession", 0), entity_get_int(e, "villager.career", 0));
        if (career) {
            char key[96];
            snprintf(key, sizeof key, "entity.Villager.%s", career);
            c = tc_new(TK_TRANSLATE, key);
            SbTeam *t = sb_entity_team(e);
            if (t) c->color = t->color;
            c->hover = 3;
            c->hover_value = tc_entity_hover(e);
            c->insertion = xstrdup(ent_uuid(e));
            return c;
        }
    }
    tc_entity_name(e, name, sizeof name);
    SbTeam *team = sb_entity_team(e);                 /* ScorePlayerTeam.formatPlayerName: prefix + name + suffix */
    if (team) snprintf(shown, sizeof shown, "%s%s%s", team->prefix, name, team->suffix);
    else snprintf(shown, sizeof shown, "%s", name);
    c = tc_new(TK_TEXT, shown);
    if (is_player(e)) {
        char cmd[96];
        snprintf(cmd, sizeof cmd, "/msg %s ", name);
        c->click = 4;
        c->click_value = xstrdup(cmd);
    }
    c->hover = 3;
    c->hover_value = tc_entity_hover(e);
    c->insertion = xstrdup(is_player(e) ? name : ent_uuid(e));
    return c;
}

/* TextComponentUtils.processComponent(sender, component, entity) */
static TC *tc_process(X *x, const TC *c, Entity *target) {
    TC *r;
    if (c->kind == TK_SCORE) {
        char name[200];
        snprintf(name, sizeof name, "%s", c->a);
        if (is_selector(name)) {
            Entity *l[2];
            int n = sel_match(x, name, CLS_ENTITY, l, 2);
            if (n != 1) xfail(x, "commands.generic.selector.notFound", 1, name);
            snprintf(name, sizeof name, "%s", is_player(l[0]) ? ent_name(l[0]) : ent_uuid(l[0]));
        }
        if (target && !strcmp(name, "*")) snprintf(name, sizeof name, "%s", ent_name(target));
        r = tc_new(TK_SCORE, name);
        r->objective = xstrdup(c->objective ? c->objective : "");
        r->value = xstrdup(c->value ? c->value : "");
        if (!r->value[0]) {                              /* TextComponentScore.resolve */
            SbObjective *o = sb_objective(r->objective);
            free(r->value);
            r->value = NULL;
            if (o && sb_has_score(name, o)) { char v[24]; snprintf(v, sizeof v, "%d", sb_score(name, o)->value); r->value = xstrdup(v); }
            else r->value = xstrdup("");
        }
    } else if (c->kind == TK_SELECTOR) {
        /* EntitySelector.matchEntitiesToTextComponent: CommandBase.join of the display names, or "" for none */
        r = tc_new(TK_TEXT, "");
        if (is_selector(c->a)) {
            Entity **l = xmalloc(sizeof(Entity *) * MAX_SEL);
            int n = sel_match(x, c->a, CLS_ENTITY, l, MAX_SEL);
            for (int j = 0; j < n; j++) {
                if (j > 0) tc_append(r, tc_new(TK_TEXT, j == n - 1 ? " and " : ", "));   /* appendText */
                tc_append(r, tc_entity_display(l[j]));
            }
            free(l);
        }
    } else if (c->kind == TK_TRANSLATE) {
        r = tc_new(TK_TRANSLATE, c->a);
        r->nargs = c->nargs;
        r->args = xcalloc((size_t)(c->nargs > 0 ? c->nargs : 1), sizeof(TCArg));
        for (int i = 0; i < c->nargs; i++) {
            if (c->args[i].c) r->args[i].c = tc_process(x, c->args[i].c, target);
            else if (c->args[i].s) r->args[i].s = xstrdup(c->args[i].s);
        }
    } else {
        r = tc_new(c->kind, c->a);
    }
    tc_copy_style(r, c);
    for (int i = 0; i < c->nsib; i++) tc_append(r, tc_process(x, c->sib[i], target));
    return r;
}

/* ---- TileEntity.readFromNBT + writeToNBT, as /blockdata, /testforblock and /clone see a tile entity ----
 * The engine keeps a tile entity as the compound it was stored with, which may lack fields vanilla's writeToNBT
 * always writes (a chest's empty Items list, a furnace's zero BurnTime, a lockable's Lock "") or hold them with other
 * types. tile_vanilla_nbt reads a compound the way the vanilla class's readFromNBT does (NBTTagCompound's typed getters
 * and their defaults, clamps, registry lookups) and writes it back the way its writeToNBT does. A tile entity this
 * does not know (a mod's) is returned as stored. process_signs: TileEntitySign.readFromNBT's processComponent of the
 * lines (a compound being read in, not the one already held). */
static int nb_numeric(const Nbt *t) { return t && t->type >= TAG_BYTE && t->type <= TAG_DOUBLE; }
/* NBTPrimitive.getInt / getLong / getShort / getByte / getFloat of a tag, or 0 when it is no number */
static int64_t nb_long(const Nbt *c, const char *k) {
    const Nbt *t = nbt_get(c, k);
    if (!nb_numeric(t)) return 0;
    if (t->type == TAG_FLOAT || t->type == TAG_DOUBLE) return (int64_t)t->v.d;   /* (long)data */
    return t->v.i;
}
static int32_t nb_int(const Nbt *c, const char *k) {
    const Nbt *t = nbt_get(c, k);
    if (!nb_numeric(t)) return 0;
    if (t->type == TAG_FLOAT || t->type == TAG_DOUBLE) return (int32_t)floor(t->v.d);   /* MathHelper.floor */
    return (int32_t)t->v.i;
}
static int nb_short(const Nbt *c, const char *k) { return (int16_t)nb_int(c, k); }
static int nb_byte(const Nbt *c, const char *k) { return (int8_t)nb_int(c, k); }
static float nb_float(const Nbt *c, const char *k) {
    const Nbt *t = nbt_get(c, k);
    if (!nb_numeric(t)) return 0.0f;
    return t->type == TAG_FLOAT || t->type == TAG_DOUBLE ? (float)t->v.d : (float)t->v.i;
}
static int nb_has_type(const Nbt *c, const char *k, int type) {
    const Nbt *t = nbt_get(c, k);
    return t && (type == 99 ? nb_numeric(t) : (int)t->type == type);
}
static const char *nb_string(const Nbt *c, const char *k) { const Nbt *t = nbt_get(c, k); return t && t->type == TAG_STRING && t->str ? t->str : ""; }

/* ItemStackHelper.loadAllItems + saveAllItems(saveEmpty) */
static void nb_items(Nbt *out, const Nbt *in, int slots, int save_empty) {
    ItemStack st[54];
    memset(st, 0, sizeof st);
    if (slots > 54) slots = 54;
    const Nbt *l = nbt_get(in, "Items");
    for (int i = 0; l && l->type == TAG_LIST && i < l->count; i++) {
        const Nbt *c = l->children[i];
        if (c->type != TAG_COMPOUND) continue;
        int j = (int)((uint32_t)nb_byte(c, "Slot") & 255);
        if (j >= slots) continue;
        stack_free(&st[j]);
        st[j] = stack_from_nbt(c);
    }
    Nbt *list = nbt_new(TAG_LIST, "Items");
    list->list_type = TAG_COMPOUND;
    for (int i = 0; i < slots; i++) {
        if (stack_empty(&st[i])) { stack_free(&st[i]); continue; }
        Nbt *c = stack_to_nbt(&st[i], NULL);
        nbt_set_int(c, TAG_BYTE, "Slot", i);
        nbt_add(list, c);
        stack_free(&st[i]);
    }
    if (list->count > 0 || save_empty) nbt_add(out, list);
    else nbt_free(list);
}
/* TileEntityLockableLoot.checkLootAndRead / checkLootAndWrite: 1 when a LootTable stands in for the items */
static int nb_loot(Nbt *out, const Nbt *in) {
    if (!nb_has_type(in, "LootTable", TAG_STRING)) return 0;
    char rl[200];
    const char *s = nb_string(in, "LootTable"), *colon = strchr(s, ':');   /* ResourceLocation.toString */
    snprintf(rl, sizeof rl, "%.*s:%s", colon ? (int)(colon - s) : 9, colon ? (colon == s ? "minecraft" : s) : "minecraft", colon ? colon + 1 : s);
    for (char *p = rl; *p; p++) if (*p >= 'A' && *p <= 'Z') *p = (char)(*p + 32);
    nbt_set_string(out, "LootTable", rl);
    int64_t seed = nb_long(in, "LootTableSeed");
    if (seed != 0) nbt_set_int(out, TAG_LONG, "LootTableSeed", seed);
    return 1;
}
static void nb_custom_name(Nbt *out, const Nbt *in) {
    if (nb_has_type(in, "CustomName", TAG_STRING) && nb_string(in, "CustomName")[0]) nbt_set_string(out, "CustomName", nb_string(in, "CustomName"));
}
/* CommandResultStats.readStatsFromNBT / writeStatsToNBT */
static void nb_command_stats(Nbt *out, const Nbt *in) {
    const Nbt *c = nbt_get(in, "CommandStats");
    if (!c || c->type != TAG_COMPOUND) return;
    Nbt *o = nbt_new(TAG_COMPOUND, "CommandStats");
    for (int i = 0; i < ST_COUNT; i++) {
        char n[48], ob[48];
        snprintf(n, sizeof n, "%sName", STAT_NAMES[i]);
        snprintf(ob, sizeof ob, "%sObjective", STAT_NAMES[i]);
        if (nb_has_type(c, n, TAG_STRING) && nb_has_type(c, ob, TAG_STRING)) {
            nbt_set_string(o, n, nb_string(c, n));
            nbt_set_string(o, ob, nb_string(c, ob));
        }
    }
    if (o->count) nbt_add(out, o);
    else nbt_free(o);
}
/* a text component as the tile holds it (jsonToComponent, then componentToJson); NULL when the JSON throws */
static char *nb_component(const char *json, X *process_as) {
    char err[256];
    JVal *v = json_parse_gson(json, 0, err, sizeof err);
    int e = TC_OK;
    TC *c = v && v->type != J_NULL ? tc_parse(v, &e) : NULL;
    json_free(v);
    if (!v || e) { tc_free(c); return NULL; }
    if (!c) return xstrdup("null");   /* Gson.toJson(null) */
    if (process_as) {
        TC *volatile p = NULL;
        X y;
        memset(&y, 0, sizeof y);
        y.s = process_as->s;
        if (!setjmp(y.jb)) p = tc_process(&y, c, NULL);   /* a CommandException keeps the unprocessed line */
        if (p) { tc_free(c); c = p; }
    }
    char *out = tc_to_json(c);
    tc_free(c);
    return out;
}

Nbt *game_profile_normalize(const Nbt *o, const char *name);   /* tileentity.c: NBTUtil.readGameProfileFromNBT + write */
static const int BEACON_EFFECTS[6] = {1, 3, 11, 8, 5, 10};    /* TileEntityBeacon.VALID_EFFECTS */

/* returns a new compound; *known is 0 for a tile entity this does not model (copied as stored) */
static Nbt *tile_vanilla_nbt(World *w, const Nbt *in, int x, int y, int z, X *process_signs, int *known) {
    char id[96];
    snprintf(id, sizeof id, "%s", nb_string(in, "id"));
    const char *n = !strncmp(id, "minecraft:", 10) ? id + 10 : id;
    Nbt *out = nbt_new(TAG_COMPOUND, NULL);
    nbt_set_string(out, "id", id);   /* TileEntity.writeInternal */
    nbt_set_int(out, TAG_INT, "x", x);
    nbt_set_int(out, TAG_INT, "y", y);
    nbt_set_int(out, TAG_INT, "z", z);
    int lockable = !strcmp(n, "furnace") || !strcmp(n, "chest") || !strcmp(n, "dispenser") || !strcmp(n, "dropper") ||
                   !strcmp(n, "hopper") || !strcmp(n, "brewing_stand") || !strcmp(n, "beacon") || !strcmp(n, "shulker_box");
    if (lockable) nbt_set_string(out, "Lock", nb_has_type(in, "Lock", TAG_STRING) ? nb_string(in, "Lock") : "");   /* LockCode */
    *known = 1;
    if (!strcmp(n, "furnace")) {
        nbt_set_int(out, TAG_SHORT, "BurnTime", nb_short(in, "BurnTime"));
        nbt_set_int(out, TAG_SHORT, "CookTime", nb_short(in, "CookTime"));
        nbt_set_int(out, TAG_SHORT, "CookTimeTotal", nb_short(in, "CookTimeTotal"));
        nb_items(out, in, 3, 1);
        nb_custom_name(out, in);
    } else if (!strcmp(n, "chest") || !strcmp(n, "dispenser") || !strcmp(n, "dropper") || !strcmp(n, "hopper")) {
        if (!nb_loot(out, in)) nb_items(out, in, !strcmp(n, "chest") ? 27 : !strcmp(n, "hopper") ? 5 : 9, 1);
        if (!strcmp(n, "hopper")) nbt_set_int(out, TAG_INT, "TransferCooldown", nb_int(in, "TransferCooldown"));
        nb_custom_name(out, in);
    } else if (!strcmp(n, "shulker_box")) {
        if (!nb_loot(out, in) && nb_has_type(in, "Items", TAG_LIST)) nb_items(out, in, 27, 0);
        nb_custom_name(out, in);
    } else if (!strcmp(n, "brewing_stand")) {
        nbt_set_int(out, TAG_SHORT, "BrewTime", nb_short(in, "BrewTime"));
        nb_items(out, in, 5, 1);
        nb_custom_name(out, in);
        nbt_set_int(out, TAG_BYTE, "Fuel", nb_byte(in, "Fuel"));
    } else if (!strcmp(n, "beacon")) {
        static const char *const K[2] = {"Primary", "Secondary"};
        for (int i = 0; i < 2; i++) {
            int v = nb_int(in, K[i]), ok = 0;
            for (int k = 0; k < 6; k++) ok |= BEACON_EFFECTS[k] == v;
            nbt_set_int(out, TAG_INT, K[i], ok ? v : 0);   /* getIdFromPotion(null) is 0 */
        }
        nbt_set_int(out, TAG_INT, "Levels", nb_int(in, "Levels"));
    } else if (!strcmp(n, "banner")) {
        int base = nb_int(in, "Base");
        nbt_set_int(out, TAG_INT, "Base", base >= 0 && base < 16 ? base : 0);   /* byDyeDamage: BLACK otherwise */
        const Nbt *pl = nbt_get(in, "Patterns");
        Nbt *p = pl && pl->type == TAG_LIST && (pl->list_type == TAG_COMPOUND || pl->count == 0) ? nbt_clone(pl) : NULL;
        if (!p) { p = nbt_new(TAG_LIST, "Patterns"); p->list_type = TAG_COMPOUND; }
        free(p->name);
        p->name = xstrdup("Patterns");
        nbt_add(out, p);
        nb_custom_name(out, in);
    } else if (!strcmp(n, "bed")) {
        int c = nbt_get(in, "color") ? nb_int(in, "color") : 14;   /* RED unless a color key exists */
        nbt_set_int(out, TAG_INT, "color", c >= 0 && c < 16 ? c : 0);
    } else if (!strcmp(n, "command_block")) {
        nbt_set_string(out, "Command", nb_string(in, "Command"));
        nbt_set_int(out, TAG_INT, "SuccessCount", nb_int(in, "SuccessCount"));
        nbt_set_string(out, "CustomName", nb_has_type(in, "CustomName", TAG_STRING) ? nb_string(in, "CustomName") : "@");
        int track = nb_has_type(in, "TrackOutput", TAG_BYTE) ? nb_byte(in, "TrackOutput") != 0 : 1;
        nbt_set_int(out, TAG_BYTE, "TrackOutput", track);
        if (track && nb_has_type(in, "LastOutput", TAG_STRING)) {
            char *lo = nb_component(nb_string(in, "LastOutput"), NULL);
            nbt_set_string(out, "LastOutput", lo ? lo : "{\"text\":\"\"}");
            free(lo);
        }
        int upd = nbt_get(in, "UpdateLastExecution") ? nb_byte(in, "UpdateLastExecution") != 0 : 1;
        nbt_set_int(out, TAG_BYTE, "UpdateLastExecution", upd);
        int64_t last = upd && nbt_get(in, "LastExecution") ? nb_long(in, "LastExecution") : -1;
        if (upd && last > 0) nbt_set_int(out, TAG_LONG, "LastExecution", last);
        nb_command_stats(out, in);
        nbt_set_int(out, TAG_BYTE, "powered", nb_byte(in, "powered") != 0);
        nbt_set_int(out, TAG_BYTE, "conditionMet", nb_byte(in, "conditionMet") != 0);
        nbt_set_int(out, TAG_BYTE, "auto", nb_byte(in, "auto") != 0);
    } else if (!strcmp(n, "comparator")) {
        nbt_set_int(out, TAG_INT, "OutputSignal", nb_int(in, "OutputSignal"));
    } else if (!strcmp(n, "end_gateway")) {
        nbt_set_int(out, TAG_LONG, "Age", nb_long(in, "Age"));
        const Nbt *ep = nbt_get(in, "ExitPortal");
        if (ep && ep->type == TAG_COMPOUND) {   /* NBTUtil.getPosFromTag / createPosTag */
            Nbt *o = nbt_new(TAG_COMPOUND, "ExitPortal");
            nbt_set_int(o, TAG_INT, "X", nb_int(ep, "X"));
            nbt_set_int(o, TAG_INT, "Y", nb_int(ep, "Y"));
            nbt_set_int(o, TAG_INT, "Z", nb_int(ep, "Z"));
            nbt_add(out, o);
        }
        if (nb_byte(in, "ExactTeleport")) nbt_set_int(out, TAG_BYTE, "ExactTeleport", 1);
    } else if (!strcmp(n, "flower_pot")) {
        const Item *it = nb_has_type(in, "Item", TAG_STRING) ? item_by_name(nb_string(in, "Item")) : item_by_id(nb_int(in, "Item"));
        char rl[160] = "";
        if (it && it->name) snprintf(rl, sizeof rl, strchr(it->name, ':') ? "%s" : "minecraft:%s", it->name);
        nbt_set_string(out, "Item", rl);
        nbt_set_int(out, TAG_INT, "Data", nb_int(in, "Data"));
    } else if (!strcmp(n, "mob_spawner")) {
        const Nbt *sd = nbt_get(in, "SpawnData"), *sp = nbt_get(in, "SpawnPotentials");
        Nbt *data = sd && sd->type == TAG_COMPOUND ? nbt_clone(sd) : NULL;
        if (!data && sp && sp->type == TAG_LIST && sp->count > 0 && sp->children[0]->type == TAG_COMPOUND) {
            /* WeightedRandom.getRandomItem(world.rand, potentialSpawns): the first when there is no world to draw from */
            const Nbt *e = nbt_get(sp->children[0], "Entity");
            data = e && e->type == TAG_COMPOUND ? nbt_clone(e) : nbt_new(TAG_COMPOUND, NULL);
        }
        if (!data) { data = nbt_new(TAG_COMPOUND, NULL); nbt_set_string(data, "id", "minecraft:pig"); }
        free(data->name);
        data->name = xstrdup("SpawnData");
        if (nb_string(data, "id")[0]) {   /* MobSpawnerBaseLogic.getEntityId != null */
            int has_min = nb_has_type(in, "MinSpawnDelay", 99), has_max = nb_has_type(in, "MaxNearbyEntities", 99);
            nbt_set_int(out, TAG_SHORT, "Delay", nb_short(in, "Delay"));
            nbt_set_int(out, TAG_SHORT, "MinSpawnDelay", has_min ? nb_short(in, "MinSpawnDelay") : 200);
            nbt_set_int(out, TAG_SHORT, "MaxSpawnDelay", has_min ? nb_short(in, "MaxSpawnDelay") : 800);
            nbt_set_int(out, TAG_SHORT, "SpawnCount", has_min ? nb_short(in, "SpawnCount") : 4);
            nbt_set_int(out, TAG_SHORT, "MaxNearbyEntities", has_max ? nb_short(in, "MaxNearbyEntities") : 6);
            nbt_set_int(out, TAG_SHORT, "RequiredPlayerRange", has_max ? nb_short(in, "RequiredPlayerRange") : 16);
            nbt_set_int(out, TAG_SHORT, "SpawnRange", nb_has_type(in, "SpawnRange", 99) ? nb_short(in, "SpawnRange") : 4);
            nbt_add(out, nbt_clone(data));
            Nbt *list = nbt_new(TAG_LIST, "SpawnPotentials");
            list->list_type = TAG_COMPOUND;
            for (int i = 0; sp && sp->type == TAG_LIST && i < sp->count; i++) {   /* WeightedSpawnerEntity.toCompoundTag */
                const Nbt *c = sp->children[i];
                if (c->type != TAG_COMPOUND) continue;
                const Nbt *e = nbt_get(c, "Entity");
                Nbt *o = nbt_new(TAG_COMPOUND, NULL);
                Nbt *ec = e && e->type == TAG_COMPOUND ? nbt_clone(e) : nbt_new(TAG_COMPOUND, NULL);
                free(ec->name);
                ec->name = xstrdup("Entity");
                nbt_add(o, ec);
                nbt_set_int(o, TAG_INT, "Weight", nb_has_type(c, "Weight", 99) ? nb_int(c, "Weight") : 1);
                nbt_add(list, o);
            }
            if (list->count == 0) {
                Nbt *o = nbt_new(TAG_COMPOUND, NULL);
                Nbt *ec = nbt_clone(data);
                free(ec->name);
                ec->name = xstrdup("Entity");
                nbt_add(o, ec);
                nbt_set_int(o, TAG_INT, "Weight", 1);
                nbt_add(list, o);
            }
            nbt_add(out, list);
        }
        nbt_free(data);
    } else if (!strcmp(n, "noteblock")) {
        int note = nb_byte(in, "note");
        nbt_set_int(out, TAG_BYTE, "note", note < 0 ? 0 : note > 24 ? 24 : note);
        nbt_set_int(out, TAG_BYTE, "powered", nb_byte(in, "powered") != 0);
    } else if (!strcmp(n, "piston")) {
        int bid = nb_int(in, "blockId"), meta = nb_int(in, "blockData"), id2 = 0;
        if (bid < 0 || bid >= 4096 || !BLOCKS[bid]) bid = 0;   /* Block.getBlockById: air for an unknown id */
        int m2 = block_state_to_legacy(block_state_from_legacy(bid, meta & 15), &id2);
        nbt_set_int(out, TAG_INT, "blockId", bid);
        nbt_set_int(out, TAG_INT, "blockData", m2);
        int f = nb_int(in, "facing") % 6;
        nbt_set_int(out, TAG_INT, "facing", f < 0 ? -f : f);   /* EnumFacing.byIndex: abs(index % 6) */
        nbt_set_double(out, TAG_FLOAT, "progress", nb_float(in, "progress"));
        nbt_set_int(out, TAG_BYTE, "extending", nb_byte(in, "extending") != 0);
        nbt_set_int(out, TAG_BYTE, "source", nb_byte(in, "source") != 0);
    } else if (!strcmp(n, "sign")) {
        for (int i = 0; i < 4; i++) {
            char k[8];
            snprintf(k, sizeof k, "Text%d", i + 1);
            char *t = nb_component(nb_string(in, k), process_signs);
            if (!t) { nbt_free(out); *known = -1; return NULL; }   /* readFromNBT throws */
            nbt_set_string(out, k, t);
            free(t);
        }
        nb_command_stats(out, in);
    } else if (!strcmp(n, "skull")) {
        int type = nb_byte(in, "SkullType");
        nbt_set_int(out, TAG_BYTE, "SkullType", type);
        nbt_set_int(out, TAG_BYTE, "Rot", nb_byte(in, "Rot"));
        if (type == 3) {
            Nbt *o = NULL;
            if (nb_has_type(in, "Owner", TAG_COMPOUND)) o = game_profile_normalize(nbt_get(in, "Owner"), "Owner");
            else if (nb_string(in, "ExtraType")[0]) { o = nbt_new(TAG_COMPOUND, "Owner"); nbt_set_string(o, "Name", nb_string(in, "ExtraType")); }
            if (o) nbt_add(out, o);
        }
    } else if (!strcmp(n, "enchanting_table")) {
        nb_custom_name(out, in);
    } else if (!strcmp(n, "jukebox")) {
        ItemStack r = stack_make(0, 0, 0);
        if (nb_has_type(in, "RecordItem", TAG_COMPOUND)) r = stack_from_nbt(nbt_get(in, "RecordItem"));
        else if (nb_int(in, "Record") > 0 && item_by_id(nb_int(in, "Record"))) r = stack_make(nb_int(in, "Record"), 1, 0);
        if (!stack_empty(&r)) nbt_add(out, stack_to_nbt(&r, "RecordItem"));
        stack_free(&r);
    } else if (!strcmp(n, "structure_block")) {
        char name[256];
        snprintf(name, sizeof name, "%s", nb_string(in, "name"));
        for (char *p = name; *p; p++) if (strchr("/\n\r\t\f`?*\\<>|\":", *p)) *p = '_';   /* ILLEGAL_STRUCTURE_CHARACTERS */
        nbt_set_string(out, "name", name);
        nbt_set_string(out, "author", nb_string(in, "author"));
        nbt_set_string(out, "metadata", nb_string(in, "metadata"));
        static const char *const P[6] = {"posX", "posY", "posZ", "sizeX", "sizeY", "sizeZ"};
        for (int i = 0; i < 6; i++) {
            int v = nb_int(in, P[i]), lo = i < 3 ? -32 : 0;
            nbt_set_int(out, TAG_INT, P[i], v < lo ? lo : v > 32 ? 32 : v);
        }
        static const char *const ROT[4] = {"NONE", "CLOCKWISE_90", "CLOCKWISE_180", "COUNTERCLOCKWISE_90"};
        static const char *const MIR[3] = {"NONE", "LEFT_RIGHT", "FRONT_BACK"};
        static const char *const MODE[4] = {"SAVE", "LOAD", "CORNER", "DATA"};
        const char *rot = "NONE", *mir = "NONE", *mode = "DATA";
        for (int i = 0; i < 4; i++) if (!strcmp(ROT[i], nb_string(in, "rotation"))) rot = ROT[i];
        for (int i = 0; i < 3; i++) if (!strcmp(MIR[i], nb_string(in, "mirror"))) mir = MIR[i];
        for (int i = 0; i < 4; i++) if (!strcmp(MODE[i], nb_string(in, "mode"))) mode = MODE[i];
        nbt_set_string(out, "rotation", rot);
        nbt_set_string(out, "mirror", mir);
        nbt_set_string(out, "mode", mode);
        nbt_set_int(out, TAG_BYTE, "ignoreEntities", nb_byte(in, "ignoreEntities") != 0);
        nbt_set_int(out, TAG_BYTE, "powered", nb_byte(in, "powered") != 0);
        nbt_set_int(out, TAG_BYTE, "showair", nb_byte(in, "showair") != 0);
        nbt_set_int(out, TAG_BYTE, "showboundingbox", nb_byte(in, "showboundingbox") != 0);
        nbt_set_double(out, TAG_FLOAT, "integrity", nbt_get(in, "integrity") ? nb_float(in, "integrity") : 1.0f);
        nbt_set_int(out, TAG_LONG, "seed", nb_long(in, "seed"));
    } else if (!strcmp(n, "daylight_detector") || !strcmp(n, "end_portal") || !strcmp(n, "ender_chest")) {
        /* no fields of their own */
    } else {
        nbt_free(out);
        *known = 0;
        Nbt *c = nbt_clone(in);
        free(c->name);
        c->name = NULL;
        return c;
    }
    (void)w;
    return out;
}

/* TileEntitySign.readFromNBT's ICommandSender: "Sign", every permission, at the block's centre */
static void sign_reader(Sender *s, X *x, World *w, int bx, int by, int bz) {
    memset(s, 0, sizeof *s);
    memset(x, 0, sizeof *x);
    s->g = &g_game;
    s->w = w;
    s->name = "Sign";
    s->perm = 4;
    s->pos.x = bx + 0.5; s->pos.y = by + 0.5; s->pos.z = bz + 0.5;
    s->bx = bx; s->by = by; s->bz = bz;
    x->s = s;
}

/* readFromNBT(nbt) of the tile entity te at x,y,z: what it stores afterwards is what its writeToNBT gives; 0 when
 * the read throws (a sign line that is no JSON) */
static int tile_read_vanilla(World *w, Nbt *te, const Nbt *nbt, int x, int y, int z) {
    Sender ss;
    X sx;
    sign_reader(&ss, &sx, w, x, y, z);
    int known;
    Nbt *norm = tile_vanilla_nbt(w, nbt, x, y, z, &sx, &known);
    if (!norm) return 0;
    tile_read_nbt(w, te, known ? norm : nbt, x, y, z);
    nbt_free(norm);
    return 1;
}

/* ---- CommandBlockData ---- */
static void c_blockdata(X *x, int argc, char **argv) {
    if (argc < 4) xusage(x, "commands.blockdata.usage");
    Sender *s = x->s;
    set_stat(s, ST_BLOCKS, 0);
    int p[3];
    p_blockpos(x, argv, 0, 0, p);
    if (!block_loaded(s->w, p[0], p[1], p[2])) xfail(x, "commands.blockdata.outOfWorld", 0);
    Nbt *te = cmd_tile(s->w, p[0], p[1], p[2]);
    if (!te) xfail(x, "commands.blockdata.notValid", 0);
    char *text = build_string(argc, argv, 3);
    char err[256];
    Nbt *tag = commands_parse_snbt(text, err, sizeof err);
    free(text);
    if (!tag) xfail(x, "commands.blockdata.tagError", 1, err);
    /* [items] tileentity.writeToNBT, merge, the position, equals, then readFromNBT */
    int known;
    Nbt *full = tile_vanilla_nbt(s->w, te, p[0], p[1], p[2], NULL, &known);
    if (!full) { nbt_free(tag); xinternal(x); }
    Nbt *merged = nbt_clone(full);
    nbt_merge_vanilla(merged, tag);
    nbt_free(tag);
    nbt_set_int(merged, TAG_INT, "x", p[0]);
    nbt_set_int(merged, TAG_INT, "y", p[1]);
    nbt_set_int(merged, TAG_INT, "z", p[2]);
    char buf[4096];
    commands_nbt_to_string(merged, buf, sizeof buf);
    int same = nbt_equal(merged, full);
    nbt_free(full);
    if (same) { nbt_free(merged); xfail(x, "commands.blockdata.failed", 1, buf); }
    int read_ok = tile_read_vanilla(s->w, te, merged, p[0], p[1], p[2]);
    nbt_free(merged);
    if (!read_ok) xinternal(x);
    redraw(s->w, p[0], p[1], p[2]);
    set_stat(s, ST_BLOCKS, 1);
    notify(x, 0, "commands.blockdata.success", 1, buf);
}

/* ---- CommandClearInventory ---- */
static int clear_matching(Player *p, int item, int meta, int max, const Nbt *tag) {
    int n4 = 0;
    ItemStack *slots[INV_MAIN + INV_ARMOR + 1];
    int ns = 0;
    for (int i = 0; i < INV_MAIN; i++) slots[ns++] = &p->main[i];
    for (int i = 0; i < INV_ARMOR; i++) slots[ns++] = &p->armor[i];
    slots[ns++] = &p->offhand;
    for (int i = 0; i < ns; i++) {
        ItemStack *st = slots[i];
        if (stack_empty(st) || (item >= 0 && st->id != item) || (meta > -1 && st->damage != meta) ||
            (tag && !nbt_template_match(tag, st->tag))) continue;
        int n5 = max <= 0 ? st->count : (max - n4 < st->count ? max - n4 : st->count);
        n4 += n5;
        if (max == 0) continue;
        st->count -= n5;
        if (st->count <= 0) { stack_free(st); memset(st, 0, sizeof *st); }
        if (max > 0 && n4 >= max) return n4;
    }
    ItemStack *c = &p->cursor;
    if (!stack_empty(c)) {
        if (item >= 0 && c->id != item) return n4;
        if (meta > -1 && c->damage != meta) return n4;
        if (tag && !nbt_template_match(tag, c->tag)) return n4;
        int n3 = max <= 0 ? c->count : (max - n4 < c->count ? max - n4 : c->count);
        n4 += n3;
        if (max != 0) {
            c->count -= n3;
            if (c->count <= 0) { stack_free(c); memset(c, 0, sizeof *c); }
        }
    }
    return n4;
}
static void c_clear(X *x, int argc, char **argv) {
    Player *p = argc == 0 ? sender_player(x) : get_player(x, argv[0]);
    int item = argc >= 2 ? p_item(x, argv[1]) : -1;
    if (item == 0) item = INT_MAX;                          /* ItemAir: never equal to a non-empty stack's item */
    int meta = argc >= 3 ? p_int_b(x, argv[2], -1, INT_MAX) : -1;
    int max = argc >= 4 ? p_int_b(x, argv[3], -1, INT_MAX) : -1;
    Nbt *tag = NULL;
    if (argc >= 5) {
        char *t = build_string(argc, argv, 4);
        char err[256];
        tag = commands_parse_snbt(t, err, sizeof err);
        free(t);
        if (!tag) xfail(x, "commands.clear.tagError", 1, err);
    }
    int n = clear_matching(p, item, meta, max, tag);
    nbt_free(tag);
    set_stat(x->s, ST_ITEMS, n);
    if (n == 0) xfail(x, "commands.clear.failure", 1, ent_name(&p->e));
    if (max == 0) say_tr(x->s, "", "commands.clear.testing", 2, ent_name(&p->e), S_int(n));
    else notify(x, 0, "commands.clear.success", 2, ent_name(&p->e), S_int(n));
}

/* ---- CommandClone ---- */
typedef struct { int x, y, z; BState s; Nbt *nbt; } CloneData;
typedef struct { int minX, minY, minZ, maxX, maxY, maxZ; } SBB;     /* StructureBoundingBox */
static SBB sbb_of(const int a[3], const int b[3]) {
    SBB r = {a[0] < b[0] ? a[0] : b[0], a[1] < b[1] ? a[1] : b[1], a[2] < b[2] ? a[2] : b[2],
             a[0] > b[0] ? a[0] : b[0], a[1] > b[1] ? a[1] : b[1], a[2] > b[2] ? a[2] : b[2]};
    return r;
}
static int sbb_intersects(SBB a, SBB b) {
    return a.maxX >= b.minX && a.minX <= b.maxX && a.maxZ >= b.minZ && a.minZ <= b.maxZ && a.maxY >= b.minY && a.minY <= b.maxY;
}
static int sbb_loaded(World *w, SBB b) {
    if (b.maxY < 0 || b.minY >= 256) return 0;
    for (int cx = b.minX >> 4; cx <= b.maxX >> 4; cx++)
        for (int cz = b.minZ >> 4; cz <= b.maxZ >> 4; cz++)
            if (!world_is_chunk_loaded(w, cx, cz)) return 0;
    return 1;
}
static void c_clone(X *x, int argc, char **argv) {
    if (argc < 9) xusage(x, "commands.clone.usage");
    Sender *s = x->s;
    World *w = s->w;
    set_stat(s, ST_BLOCKS, 0);
    int a[3], b[3], d[3];
    p_blockpos(x, argv, 0, 0, a);
    p_blockpos(x, argv, 3, 0, b);
    p_blockpos(x, argv, 6, 0, d);
    SBB src = sbb_of(a, b);
    int d2[3] = {d[0] + src.maxX - src.minX, d[1] + src.maxY - src.minY, d[2] + src.maxZ - src.minZ};
    SBB dst = sbb_of(d, d2);
    long long vol = (long long)(src.maxX - src.minX + 1) * (src.maxY - src.minY + 1) * (src.maxZ - src.minZ + 1);
    if (vol > 32768) xfail(x, "commands.clone.tooManyBlocks", 2, S_int(vol), "32768");
    int move = 0, masked = 0;
    const Block *filter = NULL;
    StatePred pred;
    int has_pred = 0;
    if ((argc < 11 || (strcmp(argv[10], "force") && strcmp(argv[10], "move"))) && sbb_intersects(src, dst))
        xfail(x, "commands.clone.noOverlap", 0);
    if (argc >= 11 && !strcmp(argv[10], "move")) move = 1;
    if (src.minY < 0 || src.maxY >= 256 || dst.minY < 0 || dst.maxY >= 256) xfail(x, "commands.clone.outOfWorld", 0);
    if (!sbb_loaded(w, src) || !sbb_loaded(w, dst)) xfail(x, "commands.clone.outOfWorld", 0);
    if (argc >= 10) {
        if (!strcmp(argv[9], "masked")) masked = 1;
        else if (!strcmp(argv[9], "filtered")) {
            if (argc < 12) xusage(x, "commands.clone.usage");
            filter = p_block(x, argv[11]);
            if (argc >= 13) { p_state_pred(x, filter, argv[12], &pred); has_pred = 1; }
        }
    }
    int cap = (int)vol;
    CloneData *full = xmalloc(sizeof(CloneData) * (size_t)cap), *tes = xmalloc(sizeof(CloneData) * (size_t)cap),
              *other = xmalloc(sizeof(CloneData) * (size_t)cap);
    int nf = 0, nt = 0, no = 0;
    int (*srcpos)[3] = xmalloc(sizeof(int[3]) * (size_t)cap);   /* LinkedList: addFirst for "other", addLast otherwise */
    int (*first)[3] = xmalloc(sizeof(int[3]) * (size_t)cap);
    int nlast = 0, nfirst = 0;
    int off[3] = {dst.minX - src.minX, dst.minY - src.minY, dst.minZ - src.minZ};
    for (int z = src.minZ; z <= src.maxZ; z++)
        for (int y = src.minY; y <= src.maxY; y++)
            for (int xx = src.minX; xx <= src.maxX; xx++) {
                BState st = world_get_state(w, xx, y, z);
                const Block *bl = bs_block(st);
                if (masked && bl->id == 0) continue;
                if (filter && (bl != filter || (has_pred && !state_pred_ok(&pred, st)))) continue;
                CloneData cd = {xx + off[0], y + off[1], z + off[2], st, NULL};
                Nbt *te = cmd_tile(w, xx, y, z);
                if (te) {
                    int known;   /* [items] tileentity.writeToNBT */
                    cd.nbt = tile_vanilla_nbt(w, te, xx, y, z, NULL, &known);
                    if (!cd.nbt) cd.nbt = nbt_clone(te);
                    tes[nt++] = cd;
                    srcpos[nlast][0] = xx; srcpos[nlast][1] = y; srcpos[nlast][2] = z; nlast++;
                } else if (bl->cls->is_full_block(bl, st) || bl->cls->is_full_cube(bl, st)) {
                    full[nf++] = cd;
                    srcpos[nlast][0] = xx; srcpos[nlast][1] = y; srcpos[nlast][2] = z; nlast++;
                } else {
                    other[no++] = cd;
                    first[nfirst][0] = xx; first[nfirst][1] = y; first[nfirst][2] = z; nfirst++;
                }
            }
    BState barrier = block_by_name("barrier")->default_state;
    if (move) {
        /* linked list order: the addFirst entries reversed, then the addLast entries */
        for (int pass = 0; pass < 2; pass++) {
            for (int i = nfirst - 1; i >= 0; i--) {
                if (!pass) { clear_inventory(w, first[i][0], first[i][1], first[i][2]); world_set_state(w, first[i][0], first[i][1], first[i][2], barrier, 2); }
                else world_set_state(w, first[i][0], first[i][1], first[i][2], BS_AIR, 3);
            }
            for (int i = 0; i < nlast; i++) {
                if (!pass) { clear_inventory(w, srcpos[i][0], srcpos[i][1], srcpos[i][2]); world_set_state(w, srcpos[i][0], srcpos[i][1], srcpos[i][2], barrier, 2); }
                else world_set_state(w, srcpos[i][0], srcpos[i][1], srcpos[i][2], BS_AIR, 3);
            }
        }
    }
    int total = nf + nt + no;
    CloneData *all = xmalloc(sizeof(CloneData) * (size_t)(total ? total : 1));
    memcpy(all, full, sizeof(CloneData) * (size_t)nf);
    memcpy(all + nf, tes, sizeof(CloneData) * (size_t)nt);
    memcpy(all + nf + nt, other, sizeof(CloneData) * (size_t)no);
    for (int i = total - 1; i >= 0; i--) {
        clear_inventory(w, all[i].x, all[i].y, all[i].z);
        world_set_state(w, all[i].x, all[i].y, all[i].z, barrier, 2);
    }
    int n = 0;
    for (int i = 0; i < total; i++) if (world_set_state(w, all[i].x, all[i].y, all[i].z, all[i].s, 2)) n++;
    for (int i = 0; i < nt; i++) {
        Nbt *te = cmd_tile(w, tes[i].x, tes[i].y, tes[i].z);
        if (tes[i].nbt && te) tile_read_vanilla(w, te, tes[i].nbt, tes[i].x, tes[i].y, tes[i].z);   /* [items] readFromNBT */
        world_set_state(w, tes[i].x, tes[i].y, tes[i].z, tes[i].s, 2);
    }
    for (int i = total - 1; i >= 0; i--) world_notify_neighbors(w, all[i].x, all[i].y, all[i].z, bs_block(all[i].s), 0);
    /* getPendingBlockUpdates(src) -> scheduleBlockUpdate at the destination */
    int tc = w->tick_count;
    ScheduledTick *ticks = tc ? xmalloc(sizeof(ScheduledTick) * (size_t)tc) : NULL;
    if (tc) memcpy(ticks, w->ticks, sizeof(ScheduledTick) * (size_t)tc);
    for (int i = 0; i < tc; i++) {
        ScheduledTick *t = &ticks[i];
        if (t->x < src.minX || t->x > src.maxX || t->y < src.minY || t->y > src.maxY || t->z < src.minZ || t->z > src.maxZ) continue;
        world_schedule_update(w, t->x + off[0], t->y + off[1], t->z + off[2], block_by_id(t->block_id),
                              (int)(t->time - w->info.total_time), t->priority);
    }
    free(ticks);
    for (int i = 0; i < nt; i++) nbt_free(tes[i].nbt);
    free(all); free(full); free(tes); free(other); free(srcpos); free(first);
    if (n <= 0) xfail(x, "commands.clone.failed", 0);
    set_stat(s, ST_BLOCKS, n);
    notify(x, 0, "commands.clone.success", 1, S_int(n));
}

/* ---- CommandCompare (/testforblocks) ---- */
static void c_testforblocks(X *x, int argc, char **argv) {
    if (argc < 9) xusage(x, "commands.compare.usage");
    Sender *s = x->s;
    World *w = s->w;
    set_stat(s, ST_BLOCKS, 0);
    int a[3], b[3], d[3];
    p_blockpos(x, argv, 0, 0, a);
    p_blockpos(x, argv, 3, 0, b);
    p_blockpos(x, argv, 6, 0, d);
    SBB src = sbb_of(a, b);
    int d2[3] = {d[0] + src.maxX - src.minX, d[1] + src.maxY - src.minY, d[2] + src.maxZ - src.minZ};
    SBB dst = sbb_of(d, d2);
    long long vol = (long long)(src.maxX - src.minX + 1) * (src.maxY - src.minY + 1) * (src.maxZ - src.minZ + 1);
    if (vol > 524288) xfail(x, "commands.compare.tooManyBlocks", 2, S_int(vol), "524288");
    if (src.minY < 0 || src.maxY >= 256 || dst.minY < 0 || dst.maxY >= 256) xfail(x, "commands.compare.outOfWorld", 0);
    if (!sbb_loaded(w, src) || !sbb_loaded(w, dst)) xfail(x, "commands.compare.outOfWorld", 0);
    int masked = argc > 9 && !strcmp(argv[9], "masked");
    int n = 0;
    int off[3] = {dst.minX - src.minX, dst.minY - src.minY, dst.minZ - src.minZ};
    for (int z = src.minZ; z <= src.maxZ; z++)
        for (int y = src.minY; y <= src.maxY; y++)
            for (int xx = src.minX; xx <= src.maxX; xx++) {
                BState s1 = world_get_state(w, xx, y, z);
                if (masked && BS_ID(s1) == 0) continue;
                int diff = 0;
                if (s1 == world_get_state(w, xx + off[0], y + off[1], z + off[2])) {
                    Nbt *t1 = cmd_tile(w, xx, y, z), *t2 = cmd_tile(w, xx + off[0], y + off[1], z + off[2]);
                    if (t1 && t2) {
                        int k1, k2;   /* [items] writeToNBT of both */
                        Nbt *c1 = tile_vanilla_nbt(w, t1, xx, y, z, NULL, &k1);
                        Nbt *c2 = tile_vanilla_nbt(w, t2, xx + off[0], y + off[1], z + off[2], NULL, &k2);
                        if (!c1) c1 = nbt_new(TAG_COMPOUND, NULL);
                        if (!c2) c2 = nbt_new(TAG_COMPOUND, NULL);
                        const char *xyz[3] = {"x", "y", "z"};
                        for (int k = 0; k < 3; k++) { nbt_remove(c1, xyz[k]); nbt_remove(c2, xyz[k]); }
                        diff = !nbt_equal(c1, c2);
                        nbt_free(c1);
                        nbt_free(c2);
                    } else if (t1) diff = 1;
                } else diff = 1;
                n++;
                if (diff) xfail(x, "commands.compare.failed", 0);
            }
    set_stat(s, ST_BLOCKS, n);
    notify(x, 0, "commands.compare.success", 1, S_int(n));
}

/* ---- CommandDebug ---- */
/* ---- net.minecraft.profiler.Profiler (the server's), which /debug start and stop drive ----
 * Sections are dotted paths ("root.levels.<world>.tick") with the nanoseconds spent in each, summed while profiling
 * is on. The server thread opens and closes them around its tick (server_net.c). */
#define PROF_MAX 64
static struct { char path[160]; int64_t ns; } g_prof[PROF_MAX];
static int g_prof_n, g_prof_on, g_prof_pending, g_prof_depth;
static char g_prof_section[160];
static int64_t g_prof_stamp[16];
static int g_prof_cut[16];

static int64_t prof_nanos(void) { return (int64_t)(plat_time() * 1.0e9); }

/* MinecraftServer.tick: a pending enableProfiling turns the profiler on (cleared) at the start of a tick */
void commands_profiler_tick_start(void) {
    if (!g_prof_pending) return;
    g_prof_pending = 0;
    g_prof_on = 1;
    g_prof_n = 0;
    g_prof_depth = 0;
    g_prof_section[0] = 0;
}

void commands_profiler_start(const char *name) {
    if (!g_prof_on || g_prof_depth >= 16) return;
    size_t l = strlen(g_prof_section);
    g_prof_cut[g_prof_depth] = (int)l;
    snprintf(g_prof_section + l, sizeof g_prof_section - l, "%s%s", l ? "." : "", name);
    g_prof_stamp[g_prof_depth++] = prof_nanos();
}

void commands_profiler_end(void) {
    if (!g_prof_on || g_prof_depth <= 0) return;
    int64_t k = prof_nanos() - g_prof_stamp[--g_prof_depth];
    int i = 0;
    while (i < g_prof_n && strcmp(g_prof[i].path, g_prof_section)) i++;
    if (i == g_prof_n && g_prof_n < PROF_MAX) { snprintf(g_prof[g_prof_n].path, sizeof g_prof[0].path, "%s", g_prof_section); g_prof[g_prof_n++].ns = 0; }
    if (i < g_prof_n) g_prof[i].ns += k;
    if (k > 100000000LL) log_warn("Something's taking too long! '%s' took aprox %f ms", g_prof_section, (double)k / 1000000.0);
    g_prof_section[g_prof_cut[g_prof_depth]] = 0;
}

void commands_profiler_end_start(const char *name) { commands_profiler_end(); commands_profiler_start(name); }

typedef struct { char name[160]; double use, total; } ProfResult;
static int64_t prof_get(const char *path) {
    for (int i = 0; i < g_prof_n; i++) if (!strcmp(g_prof[i].path, path)) return g_prof[i].ns;
    return -1;
}
/* ProfilerResult.compareTo: larger use first, ties by name reversed */
static int prof_before(const ProfResult *a, const ProfResult *b) {
    if (a->use != b->use) return a->use > b->use;
    return strcmp(b->name, a->name) < 0;
}
/* Profiler.getProfilingData(name): its direct children with their share of it and of root, "unspecified" for the
 * rest, sorted; every total then decays by 999/1000 as vanilla's does on each call */
static int prof_data(const char *name, ProfResult *out, int max) {
    int64_t root = prof_get("root"), self = prof_get(name);
    if (root < 0) root = 0;
    char prefix[170];
    snprintf(prefix, sizeof prefix, "%s%s", name, name[0] ? "." : "");
    size_t pl = strlen(prefix);
    int64_t k = 0;
    for (int i = 0; i < g_prof_n; i++)
        if (strlen(g_prof[i].path) > pl && !strncmp(g_prof[i].path, prefix, pl) && !strchr(g_prof[i].path + pl + 1, '.')) k += g_prof[i].ns;
    float f = (float)k;
    if (k < self) k = self;
    if (root < k) root = k;
    int n = 1;
    for (int i = 0; i < g_prof_n && n < max - 1; i++) {
        if (!(strlen(g_prof[i].path) > pl && !strncmp(g_prof[i].path, prefix, pl) && !strchr(g_prof[i].path + pl + 1, '.'))) continue;
        ProfResult *r = &out[n++];
        snprintf(r->name, sizeof r->name, "%s", g_prof[i].path + pl);
        r->use = (double)g_prof[i].ns * 100.0 / (double)k;
        r->total = (double)g_prof[i].ns * 100.0 / (double)root;
    }
    for (int i = 0; i < g_prof_n; i++) g_prof[i].ns = g_prof[i].ns * 999 / 1000;
    if ((float)k > f) {
        ProfResult *r = &out[n++];
        snprintf(r->name, sizeof r->name, "unspecified");
        r->use = (double)((float)k - f) * 100.0 / (double)k;
        r->total = (double)((float)k - f) * 100.0 / (double)root;
    }
    for (int i = 2; i < n; i++) {   /* Collections.sort (stable) of the children */
        ProfResult t = out[i];
        int j = i - 1;
        while (j >= 1 && prof_before(&t, &out[j])) { out[j + 1] = out[j]; j--; }
        out[j + 1] = t;
    }
    snprintf(out[0].name, sizeof out[0].name, "%s", name);
    out[0].use = 100.0;
    out[0].total = (double)k * 100.0 / (double)root;
    return n;
}
/* CommandDebug.appendProfilerResults */
static void prof_append(int depth, const char *name, Buf *b) {
    ProfResult r[PROF_MAX + 2];
    int n = prof_data(name, r, PROF_MAX + 2);
    if (n < 3 || depth > 16) return;
    for (int i = 1; i < n; i++) {
        char line[512];
        int o = snprintf(line, sizeof line, "[%02d] ", depth);
        for (int j = 0; j < depth && o < (int)sizeof line; j++) o += snprintf(line + o, sizeof line - (size_t)o, "|   ");
        if (o < (int)sizeof line) o += snprintf(line + o, sizeof line - (size_t)o, "%s - %.2f%%/%.2f%%\n", r[i].name, r[i].use, r[i].total);
        buf_push(b, line, strlen(line));
        if (strcmp(r[i].name, "unspecified")) {
            char sub[200];
            snprintf(sub, sizeof sub, "%s.%s", name, r[i].name);
            prof_append(depth + 1, sub, b);
        }
    }
}

static double g_debug_start;
static int64_t g_debug_tick;
static int64_t debug_ticks(Game *g) { return g_server.running ? (int64_t)g_server.tick_counter : (int64_t)g->ticks; }   /* getTickCounter */
static void c_debug(X *x, int argc, char **argv) {
    if (argc < 1) xusage(x, "commands.debug.usage");
    Game *g = x->s->g;
    if (!strcmp(argv[0], "start")) {
        if (argc != 1) xusage(x, "commands.debug.usage");
        notify(x, 0, "commands.debug.start", 0);
        g_prof_pending = 1;                 /* MinecraftServer.enableProfiling: on, cleared, at the next tick */
        if (!g_server.running) commands_profiler_tick_start();
        g_debug_start = plat_time();
        g_debug_tick = debug_ticks(g);
    } else if (!strcmp(argv[0], "stop")) {
        if (argc != 1) xusage(x, "commands.debug.usage");
        if (!g_prof_on) xfail(x, "commands.debug.notStarted", 0);
        long long ms = (long long)((plat_time() - g_debug_start) * 1000.0);
        int ticks = (int)(debug_ticks(g) - g_debug_tick);
        g_prof_on = 0;
        char dir[1200], path[1400], stamp[64];
        snprintf(dir, sizeof dir, "%s/debug", g->game_dir);
        dir_create(dir);
        time_t t = time(NULL);
        strftime(stamp, sizeof stamp, "%Y-%m-%d_%H.%M.%S", localtime(&t));
        snprintf(path, sizeof path, "%s/profile-results-%s.txt", dir, stamp);
        /* getWittyComment: System.nanoTime() % 14 */
        static const char *const WITTY[14] = {"Shiny numbers!", "Am I not running fast enough? :(", "I'm working as hard as I can!",
            "Will I ever be good enough for you? :(", "Speedy. Zoooooom!", "Hello world", "40% better than a crash report.",
            "Now with extra numbers", "Now with less numbers", "Now with the same numbers",
            "You should add flames to things, it makes them go faster!", "Do you feel the need for... optimization?",
            "*cracks redstone whip*", "Maybe if you treated it better then it'll have more motivation to work faster! Poor server."};
        long long nano = (long long)(plat_time() * 1.0e9);
        char text[1024];
        int len = snprintf(text, sizeof text,
                           "---- Minecraft Profiler Results ----\n// %s\n\nTime span: %lld ms\nTick span: %d ticks\n"
                           "// This is approximately %.2f ticks per second. It should be 20 ticks per second\n\n"
                           "--- BEGIN PROFILE DUMP ---\n\n",
                           WITTY[(int)(nano % 14 < 0 ? -(nano % 14) : nano % 14)], ms, ticks, ms > 0 ? (float)ticks / ((float)ms / 1000.0f) : 0.0f);
        Buf dump = {0};
        buf_push(&dump, text, (size_t)len);
        prof_append(0, "root", &dump);
        buf_push(&dump, "--- END PROFILE DUMP ---\n\n", strlen("--- END PROFILE DUMP ---\n\n"));
        file_write(path, dump.data, dump.len);
        buf_free(&dump);
        notify(x, 0, "commands.debug.stop", 2, S_fmt("%.2f", (float)ms / 1000.0f), S_int(ticks));
    } else xusage(x, "commands.debug.usage");
}

/* ---- CommandGameMode / CommandDefaultGameMode ---- */
static const char *const GAMEMODE_KEYS[4] = {"gameMode.survival", "gameMode.creative", "gameMode.adventure", "gameMode.spectator"};
static int gamemode_arg(X *x, const char *s) {
    int t = -1;
    static const char *const NAMES[4] = {"survival", "creative", "adventure", "spectator"};
    static const char *const SHORT[4] = {"s", "c", "a", "sp"};
    for (int i = 0; i < 4; i++) if (!strcmp(NAMES[i], s) || !strcmp(SHORT[i], s)) t = i;
    return t >= 0 ? t : p_int_b(x, s, 0, 3);
}
static void c_gamemode(X *x, int argc, char **argv) {
    if (argc <= 0) xusage(x, "commands.gamemode.usage");
    int t = gamemode_arg(x, argv[0]);
    Player *p = argc >= 2 ? get_player(x, argv[1]) : sender_player(x);
    /* CommandGameMode calls EntityPlayerMP.setGameType, not the capabilities directly: that is what sends
     * SPacketChangeGameState(3) and the player-list update. Setting the server player alone left the client on
     * its old game_type - after /gamemode 1 the client was game_type 3 with is_creative 1 (the abilities packet
     * does arrive), and player_click_block then refused to break anything. */
    ServerPlayer *gsp = g_server.running ? sv_player_of(&p->e) : NULL;
    if (gsp) sv_player_set_game_type(gsp, t);
    else player_set_game_type(p, t);
    const char *mode = i18n(GAMEMODE_KEYS[t]);
    /* CommandGameMode: entityPlayerMP.sendMessage(gameMode.changed) - to the player whose mode changed, which is
     * not the sender when /gamemode names somebody else. */
    if (rule_bool(x->s->w, "sendCommandFeedback")) send_to_player(x->s, p, "", i18n_fmt("gameMode.changed", mode));
    if (x->s->is_player && &p->e == x->s->entity) notify(x, 1, "commands.gamemode.success.self", 1, mode);
    else notify(x, 1, "commands.gamemode.success.other", 2, ent_name(&p->e), mode);
}
static void c_defaultgamemode(X *x, int argc, char **argv) {
    if (argc <= 0) xusage(x, "commands.defaultgamemode.usage");
    int t = gamemode_arg(x, argv[0]);
    x->s->w->info.game_type = t;                      /* forceGamemode is off on the integrated server */
    notify(x, 0, "commands.defaultgamemode.success", 1, i18n(GAMEMODE_KEYS[t]));
}

/* ---- CommandDifficulty ---- */
static void c_difficulty(X *x, int argc, char **argv) {
    static const char *const KEYS[4] = {"options.difficulty.peaceful", "options.difficulty.easy", "options.difficulty.normal", "options.difficulty.hard"};
    if (argc <= 0) xusage(x, "commands.difficulty.usage");
    const char *a = argv[0];
    int d;
    if (str_ieq(a, "peaceful") || str_ieq(a, "p")) d = 0;
    else if (str_ieq(a, "easy") || str_ieq(a, "e")) d = 1;
    else if (str_ieq(a, "normal") || str_ieq(a, "n")) d = 2;
    else if (str_ieq(a, "hard") || str_ieq(a, "h")) d = 3;
    else d = p_int_b(x, a, 0, 3);
    /* MinecraftServer.setDifficultyForAllWorlds: every world the server has, and SPacketServerDifficulty to all */
    if (server_overworld()) server_set_difficulty_for_all_worlds(d);
    else {
        World *w = x->s->w;
        w->info.difficulty = w->info.hardcore ? 3 : d;
    }
    notify(x, 0, "commands.difficulty.success", 1, i18n(KEYS[d]));
}

/* ---- CommandEffect ---- */
static void c_effect(X *x, int argc, char **argv) {
    if (argc < 2) xusage(x, "commands.effect.usage");
    Entity *e = get_entity(x, argv[0], CLS_LIVING);
    if (!strcmp(argv[1], "clear")) {
        int any = 0;
        for (int i = 0; i < 256; i++) if (entity_potion_amplifier(e, i) >= 0) any = 1;
        if (!any) xfail(x, "commands.effect.failure.notActive.all", 1, ent_name(e));
        entity_clear_potions(e);
        notify(x, 0, "commands.effect.success.removed.all", 1, ent_name(e));
        return;
    }
    int pot = -1, v;
    if (java_parse_int(argv[1], &v)) pot = potion_is_valid(v) ? v : -1;
    else {
        char rl[160];
        resloc(argv[1], rl, sizeof rl);
        if (!potion_lookup(rl, &pot)) pot = -1;   /* Potion.getPotionFromResourceLocation: a mod's too */
    }
    if (pot < 0) xfail(x, "commands.effect.notFound", 1, argv[1]);
    int instant = potion_is_instant(pot);
    int dur = 600, secs = 30, amp = 0;
    if (argc >= 3) {
        secs = p_int_b(x, argv[2], 0, 1000000);
        dur = instant ? secs : secs * 20;
    } else if (instant) dur = 1;
    if (argc >= 4) amp = p_int_b(x, argv[3], 0, 255);
    int particles = !(argc >= 5 && str_ieq(argv[4], "true"));
    const char *name = i18n(potion_name(pot));
    if (secs > 0) {
        entity_add_potion(e, pot, dur, amp, 0, particles);
        notify(x, 0, "commands.effect.success", 5, name, S_int(pot), S_int(amp), ent_name(e), S_int(secs));
        return;
    }
    if (entity_potion_amplifier(e, pot) < 0) xfail(x, "commands.effect.failure.notActive", 2, name, ent_name(e));
    entity_remove_potion(e, pot);
    notify(x, 0, "commands.effect.success.removed", 2, name, ent_name(e));
}

/* ---- CommandEnchant ---- */
static void c_enchant(X *x, int argc, char **argv) {
    if (argc < 2) xusage(x, "commands.enchant.usage");
    Entity *e = get_entity(x, argv[0], CLS_LIVING);
    set_stat(x->s, ST_ITEMS, 0);
    int id = -1, v;
    if (java_parse_int(argv[1], &v) && v >= 0) id = ench_exists(v) ? v : -1;
    else {
        char rl[160];
        resloc(argv[1], rl, sizeof rl);
        id = ench_lookup(rl);   /* Enchantment.getEnchantmentByLocation: vanilla's, or a mod's "mod:name" */
    }
    if (id < 0) xfail(x, "commands.enchant.notFound", 1, argv[1]);
    ItemStack held = is_player(e) ? stack_copy(player_held(e->player)) : stack_copy(entity_equipment(e, EQ_MAINHAND));
    if (stack_empty(&held)) { stack_free(&held); xfail(x, "commands.enchant.noItem", 0); }
    if (!ench_can_apply(id, &held)) { stack_free(&held); xfail(x, "commands.enchant.cantEnchant", 0); }
    int level = 1;
    if (argc >= 3) {
        int lv;
        if (!java_parse_int(argv[2], &lv)) { stack_free(&held); xfail(x, "commands.generic.num.invalid", 1, argv[2]); }
        if (lv < 1) { stack_free(&held); xfail(x, "commands.generic.num.tooSmall", 2, S_int(lv), "1"); }
        if (lv > ench_max_level(id)) { stack_free(&held); xfail(x, "commands.generic.num.tooBig", 2, S_int(lv), S_int(ench_max_level(id))); }
        level = lv;
    }
    Nbt *list = held.tag ? nbt_get(held.tag, "ench") : NULL;
    for (int i = 0; list && i < list->count; i++) {
        int other = (int)(int16_t)nbt_int(list->children[i], "id", 0);
        if (!ench_exists(other) || ench_compatible(id, other)) continue;
        char a[128], b[128];
        ench_translated_name(id, level, a, sizeof a);
        ench_translated_name(other, (int)(int16_t)nbt_int(list->children[i], "lvl", 0), b, sizeof b);
        stack_free(&held);
        xfail(x, "commands.enchant.cantCombine", 2, a, b);
    }
    ench_add_to_stack(&held, id, level);
    if (is_player(e)) { ItemStack *h = player_held(e->player); stack_free(h); *h = held; }
    else entity_set_equipment(e, EQ_MAINHAND, held);
    notify(x, 0, "commands.enchant.success", 0);
    set_stat(x->s, ST_ITEMS, 1);
}

/* ---- CommandEntityData ---- */
/* Entity.writeToNBT: no "id"; with selected, CommandBase.entityToNBT's SelectedItem of a player too (commands.h:
 * the Forge layer's Entity.writeToNBT of an engine entity) */
Nbt *commands_entity_to_nbt(Entity *e, int selected) {
    Nbt *t;
    if (is_player(e)) {
        /* EntityPlayer.writeToNBT writes InventoryEnderChest, and player_save reads it out of gui_containers.c's
         * single global - which is the local client's box. A player the server serves has its own (server.h), and
         * server_window.c only swaps the two around server_players.c's own load and save, so reading here without
         * the swap reported the host's ender chest for every player. Borrow the array the way bind does, and put
         * the global back; nothing is copied deeply, so no stack changes owner. */
        ItemStack *box = server_player_ender_items(e), *global = gui_ender_items();
        ItemStack saved[27];
        int swapped = box && global && box != global;
        if (swapped) { memcpy(saved, global, sizeof saved); memcpy(global, box, sizeof saved); }
        t = player_save(e->player, NULL);
        if (swapped) memcpy(global, saved, sizeof saved);
        ItemStack *h = player_held(e->player);
        if (selected && !stack_empty(h)) nbt_add(t, stack_to_nbt(h, "SelectedItem"));
    } else {
        t = entity_to_nbt(e, NULL);
        if (!t) t = nbt_new(TAG_COMPOUND, NULL);
        nbt_remove(t, "id");
    }
    free(t->name);
    t->name = NULL;
    return t;
}
static Nbt *entity_nbt(Entity *e) { return commands_entity_to_nbt(e, 1); }
static void c_entitydata(X *x, int argc, char **argv) {
    if (argc < 2) xusage(x, "commands.entitydata.usage");
    Entity *e = get_entity(x, argv[0], CLS_ENTITY);
    if (is_player(e)) xfail(x, "commands.entitydata.noPlayers", 1, ent_name(e));
    Nbt *cur = entity_nbt(e);
    char *text = build_string(argc, argv, 1);
    char err[256];
    Nbt *tag = commands_parse_snbt(text, err, sizeof err);
    free(text);
    if (!tag) { nbt_free(cur); xfail(x, "commands.entitydata.tagError", 1, err); }
    nbt_remove(tag, "UUIDMost");   /* the entity keeps its UUID */
    nbt_remove(tag, "UUIDLeast");
    Nbt *merged = nbt_clone(cur);
    nbt_merge_vanilla(merged, tag);
    nbt_free(tag);
    char buf[4096];
    commands_nbt_to_string(merged, buf, sizeof buf);
    int same = nbt_equal(merged, cur);
    nbt_free(cur);
    if (same) { nbt_free(merged); xfail(x, "commands.entitydata.failed", 1, buf); }
    entity_read_nbt_live(e, merged);   /* [items] entity.readFromNBT on the entity itself */
    nbt_free(merged);
    notify(x, 0, "commands.entitydata.success", 1, buf);
}

/* ---- CommandExecuteAt ---- */
static void c_execute(X *x, int argc, char **argv) {
    if (argc < 5) xusage(x, "commands.execute.usage");
    Entity *e = get_entity(x, argv[0], CLS_ENTITY);
    double d = p_rel(x, e->posX, argv[1], 0), d2 = p_rel(x, e->posY, argv[2], 0), d3 = p_rel(x, e->posZ, argv[3], 0);
    int n = 4;
    if (!strcmp(argv[4], "detect") && argc > 10) {
        World *w = e->world ? e->world : x->s->w;
        double d4 = p_rel(x, d, argv[5], 0), d5 = p_rel(x, d2, argv[6], 0), d6 = p_rel(x, d3, argv[7], 0);
        const Block *b = p_block(x, argv[8]);
        int bx = floor_i(d4), by = floor_i(d5), bz = floor_i(d6);
        if (!block_loaded(w, bx, by, bz)) xfail(x, "commands.execute.failed", 2, "detect", ent_name(e));
        BState st = world_get_state(w, bx, by, bz);
        if (bs_block(st) != b) xfail(x, "commands.execute.failed", 2, "detect", ent_name(e));
        StatePred sp;
        p_state_pred(x, b, argv[9], &sp);
        if (!state_pred_ok(&sp, st)) xfail(x, "commands.execute.failed", 2, "detect", ent_name(e));
        n = 10;
    }
    char *cmd = build_string(argc, argv, n);
    Sender sub = *x->s;
    sub.entity = e;
    sub.is_player = 0;
    sub.pos.x = d; sub.pos.y = d2; sub.pos.z = d3;
    sub.bx = floor_i(d); sub.by = floor_i(d2); sub.bz = floor_i(d3);
    sub.feedback = x->s->feedback && rule_bool(x->s->w, "commandBlockOutput");
    sub.broadcast = sub.feedback;                  /* CommandSenderWrapper.withSendCommandFeedback */
    sub.is_logic = 0;                              /* the wrapper is not the logic: the sendCommandFeedback rule applies */
    sub.stats_holder = NULL;                       /* setCommandStat goes to the wrapper's entity */
    sub.name = NULL;                               /* getName: the entity's */
    sub.depth = x->s->depth + 1;
    int ok = sub.depth < 64 ? run_line(&sub, cmd) : 0;
    char msg[320];
    snprintf(msg, sizeof msg, "%s", cmd);
    free(cmd);
    /* the CommandException for allInvocationsFailed is itself caught by the catch (Throwable) around it */
    if (ok < 1) xfail(x, "commands.execute.failed", 2, msg, ent_name(e));
}

/* ---- CommandFill ---- */
static void c_fill(X *x, int argc, char **argv) {
    if (argc < 7) xusage(x, "commands.fill.usage");
    Sender *s = x->s;
    World *w = s->w;
    set_stat(s, ST_BLOCKS, 0);
    int a[3], b[3];
    p_blockpos(x, argv, 0, 0, a);
    p_blockpos(x, argv, 3, 0, b);
    const Block *blk = p_block(x, argv[6]);
    BState st = argc >= 8 ? p_state(x, blk, argv[7]) : blk->default_state;
    st = stored_form(st);
    int lo[3], hi[3];
    for (int i = 0; i < 3; i++) { lo[i] = a[i] < b[i] ? a[i] : b[i]; hi[i] = a[i] > b[i] ? a[i] : b[i]; }
    long long vol = (long long)(hi[0] - lo[0] + 1) * (hi[1] - lo[1] + 1) * (hi[2] - lo[2] + 1);
    if (vol > 32768) xfail(x, "commands.fill.tooManyBlocks", 2, S_int(vol), "32768");
    if (lo[1] < 0 || hi[1] >= 256) xfail(x, "commands.fill.outOfWorld", 0);
    for (int z = lo[2]; z <= hi[2]; z += 16)
        for (int xx = lo[0]; xx <= hi[0]; xx += 16)
            if (!block_loaded(w, xx, hi[1] - lo[1], z)) xfail(x, "commands.fill.outOfWorld", 0);
    Nbt *tag = NULL;
    if (argc >= 10 && block_has_te(blk)) {
        char *t = build_string(argc, argv, 9);
        char err[256];
        tag = commands_parse_snbt(t, err, sizeof err);
        free(t);
        if (!tag) xfail(x, "commands.fill.tagError", 1, err);
    }
    const char *mode = argc >= 9 ? argv[8] : NULL;
    const Block *rblk = NULL;
    StatePred rpred;
    int has_rpred = 0;
    if (mode && !strcmp(mode, "replace") && !block_has_te(blk) && argc > 9) {
        rblk = p_block(x, argv[9]);
        if (argc > 10 && strcmp(argv[10], "-1") && strcmp(argv[10], "*")) { p_state_pred(x, rblk, argv[10], &rpred); has_rpred = 1; }
    }
    int (*changed)[3] = xmalloc(sizeof(int[3]) * (size_t)vol);
    int nc = 0, n = 0;
    for (int z = lo[2]; z <= hi[2]; z++)
        for (int y = lo[1]; y <= hi[1]; y++)
            for (int xx = lo[0]; xx <= hi[0]; xx++) {
                if (mode) {
                    if (!strcmp(mode, "outline") || !strcmp(mode, "hollow")) {
                        if (xx != lo[0] && xx != hi[0] && y != lo[1] && y != hi[1] && z != lo[2] && z != hi[2]) {
                            if (strcmp(mode, "hollow")) continue;
                            world_set_state(w, xx, y, z, BS_AIR, 2);
                            changed[nc][0] = xx; changed[nc][1] = y; changed[nc][2] = z; nc++;
                            continue;
                        }
                    } else if (!strcmp(mode, "destroy")) {
                        world_destroy_block(w, xx, y, z, 1);
                    } else if (!strcmp(mode, "keep")) {
                        if (!world_is_air(w, xx, y, z)) continue;
                    } else if (rblk) {
                        BState cur = world_get_state(w, xx, y, z);
                        if (bs_block(cur) != rblk || (has_rpred && !state_pred_ok(&rpred, cur))) continue;
                    }
                }
                clear_inventory(w, xx, y, z);
                if (!world_set_state(w, xx, y, z, st, 2)) continue;
                changed[nc][0] = xx; changed[nc][1] = y; changed[nc][2] = z; nc++;
                n++;
                Nbt *te = tag ? cmd_tile(w, xx, y, z) : NULL;
                if (te) tile_read_nbt(w, te, tag, xx, y, z);
            }
    for (int i = 0; i < nc; i++)
        world_notify_neighbors(w, changed[i][0], changed[i][1], changed[i][2], bs_block(world_get_state(w, changed[i][0], changed[i][1], changed[i][2])), 0);
    free(changed);
    nbt_free(tag);
    if (n <= 0) xfail(x, "commands.fill.failed", 0);
    set_stat(s, ST_BLOCKS, n);
    notify(x, 0, "commands.fill.success", 1, S_int(n));
}

/* ---- CommandFunction / FunctionManager / FunctionObject ---- */
typedef struct Func { char id[160]; char **lines; int count; struct Func *next; } Func;
static Func *g_funcs;                  /* FunctionManager.functions, in load order */
static int g_funcs_count, g_funcs_loaded;
static char g_funcs_dir[1100];
static int g_func_executing, g_funcs_stale;

static void funcs_free(void) {
    while (g_funcs) {
        Func *f = g_funcs;
        g_funcs = f->next;
        for (int i = 0; i < f->count; i++) free(f->lines[i]);
        free(f->lines);
        free(f);
    }
    g_funcs_count = 0;
    g_funcs_loaded = 0;
}
/* FunctionObject.create over Files.readLines: trimmed lines, '#' comments and blank lines skipped, the first word of
 * every other line must name a command (NULL, logged like loadFunctions' error, when one does not) */
static Func *func_parse(const char *rl, char *text) {
    Func *f = xcalloc(1, sizeof *f);
    snprintf(f->id, sizeof f->id, "%s", rl);
    for (char *line = text; line && *line; ) {
        char *nl = line + strcspn(line, "\r\n");
        char *next = NULL;
        if (*nl) { next = nl + 1 + (nl[0] == '\r' && nl[1] == '\n'); *nl = 0; }
        char *t = line;
        while (*t && (unsigned char)*t <= ' ') t++;
        size_t l = strlen(t);
        while (l && (unsigned char)t[l - 1] <= ' ') t[--l] = 0;
        if (l && t[0] != '#') {
            char first[64];
            size_t k = 0;
            while (t[k] && t[k] != ' ' && k + 1 < sizeof first) { first[k] = t[k]; k++; }
            first[k] = 0;
            /* a mod's command is a command too: FunctionObject.create asks the server's command manager, which has
             * them (Twilight Forest's give_3_shields reward runs its own /twilightforest) */
            if (!cmd_find(first) && !(g_mods_command_known_hook && g_mods_command_known_hook(first)) &&
                !(g_mods_command_owner_hook && g_mods_command_owner_hook(first))) {
                if (!strncmp(first, "//", 2))
                    log_warn("Couldn't read custom function %s: Unknown or invalid command '%s' (if you intended to make a comment, use '#' not '//')", rl, first);
                else if (first[0] == '/' && first[1])
                    log_warn("Couldn't read custom function %s: Unknown or invalid command '%s' (did you mean '%s'? Do not use a preceding forwards slash.)", rl, first, first + 1);
                else log_warn("Couldn't read custom function %s: Unknown or invalid command '%s'", rl, first);
                for (int i = 0; i < f->count; i++) free(f->lines[i]);
                free(f->lines);
                free(f);
                return NULL;
            }
            f->lines = xrealloc(f->lines, sizeof(char *) * (size_t)(f->count + 1));
            f->lines[f->count++] = xstrdup(t);
        }
        line = next;
    }
    return f;
}
/* FileUtils.listFiles(functionDir, {"mcfunction"}, true): "<namespace>/<path>.mcfunction" becomes namespace:path
 * (lower case, like new ResourceLocation(namespace, path)); files directly in functions/ are skipped */
static void funcs_walk(const char *root, const char *rel) {
    char dir[1600];
    snprintf(dir, sizeof dir, "%s%s%s", root, rel[0] ? "/" : "", rel);
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        char sub[1600], full[1700];
        snprintf(sub, sizeof sub, "%s%s%s", rel, rel[0] ? "/" : "", de->d_name);
        snprintf(full, sizeof full, "%s/%s", root, sub);
        struct stat st;
        if (stat(full, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) { funcs_walk(root, sub); continue; }
        size_t n = strlen(sub);
        if (n < 11 || strcmp(sub + n - 11, ".mcfunction")) continue;
        sub[n - 11] = 0;
        char *slash = strchr(sub, '/');
        if (!slash) continue;
        char rl[160];
        snprintf(rl, sizeof rl, "%.*s:%s", (int)(slash - sub), sub, slash + 1);
        for (char *q = rl; *q; q++) *q = (char)tolower((unsigned char)*q);
        size_t len;
        char *text = (char *)file_read(full, &len);
        if (!text) continue;
        Func *f = func_parse(rl, text);
        free(text);
        if (!f) continue;
        Func **pp = &g_funcs;                      /* functions.put: a later file with the same id replaces it */
        while (*pp && strcmp((*pp)->id, rl)) pp = &(*pp)->next;
        if (*pp) {
            Func *old = *pp;
            f->next = old->next;
            *pp = f;
            for (int i = 0; i < old->count; i++) free(old->lines[i]);
            free(old->lines);
            free(old);
        } else { *pp = f; g_funcs_count++; }
    }
    closedir(d);
}
/* FunctionManager.reload / loadFunctions (WorldServer.init makes the manager of <world>/data/functions) */
static void funcs_load(World *w) {
    if (g_funcs_loaded && !strcmp(g_funcs_dir, w->dir)) return;
    if (g_func_executing) return;
    funcs_free();
    g_funcs_loaded = 1;
    snprintf(g_funcs_dir, sizeof g_funcs_dir, "%s", w->dir);
    if (!w->dir[0]) return;
    char root[1200];
    snprintf(root, sizeof root, "%s/data/functions", w->dir);
    if (!w->read_only) { char data[1200]; snprintf(data, sizeof data, "%s/data", w->dir); dir_create(data); dir_create(root); }
    funcs_walk(root, "");
    if (g_funcs_count) log_info("Loaded %d custom command functions", g_funcs_count);
}
/* FunctionManager.getFunction; a function a mod ships in its jar (assets/<modid>/functions/<path>.mcfunction, as
 * Forge loads them: Twilight Forest's advancement rewards) when the world has none of that name */
static Func *func_get(World *w, const char *rl) {
    funcs_load(w);
    for (Func *f = g_funcs; f; f = f->next) if (!strcmp(f->id, rl)) return f;
    const char *colon = strchr(rl, ':');
    if (!colon || !strncmp(rl, "minecraft:", 10)) return NULL;
    char ns[64], path[200];
    snprintf(ns, sizeof ns, "%.*s", (int)(colon - rl) < 63 ? (int)(colon - rl) : 63, rl);
    snprintf(path, sizeof path, "functions/%s.mcfunction", colon + 1);
    size_t len;
    char *text = (char *)assets_load(ns, path, &len);
    if (!text) return NULL;
    Func *f = func_parse(rl, text);
    free(text);
    if (!f) return NULL;
    f->next = g_funcs;
    g_funcs = f;
    g_funcs_count++;
    return f;
}

typedef struct { Sender s; Func *f; const char *cmd; } QEntry;   /* f: FunctionEntry, else CommandEntry */
static QEntry *g_q;
static int g_qn, g_qcap;
static void q_push_front(const Sender *s, Func *f, const char *cmd) {
    if (g_qn == g_qcap) { g_qcap = g_qcap ? g_qcap * 2 : 64; g_q = xrealloc(g_q, sizeof(QEntry) * (size_t)g_qcap); }
    g_q[g_qn].s = *s;
    g_q[g_qn].f = f;
    g_q[g_qn].cmd = cmd;
    g_qn++;
}
/* FunctionManager.execute */
static int func_execute(Sender *s, Func *f) {
    int limit = rule_int(s->w, "maxCommandChainLength");
    if (g_func_executing) {
        if (g_qn < limit) q_push_front(s, f, NULL);
        return 0;
    }
    g_func_executing = 1;
    int n3 = 0;
    for (int i = f->count - 1; i >= 0; i--) q_push_front(s, NULL, f->lines[i]);
    while (g_qn > 0) {
        QEntry e = g_q[--g_qn];
        if (e.f) {
            int room = limit - g_qn, k = e.f->count < room ? e.f->count : room;
            for (int i = k - 1; i >= 0; i--) q_push_front(&e.s, NULL, e.f->lines[i]);
        } else run_line(&e.s, e.cmd);
        if (++n3 >= limit) break;
    }
    g_qn = 0;
    g_func_executing = 0;
    if (g_funcs_stale) { funcs_free(); g_funcs_stale = 0; funcs_load(s->w); }
    return n3;
}
/* CommandSenderWrapper.create(sender).computePositionVector().withPermissionLevel(2).withSendCommandFeedback(false) */
static Sender func_sender(const Sender *s) {
    Sender f = *s;
    f.is_player = 0;
    if (f.perm > 2) f.perm = 2;
    f.feedback = 0;
    f.broadcast = 0;
    f.is_logic = 0;
    f.depth = s->depth + 1;
    return f;
}
static void c_function(X *x, int argc, char **argv) {
    if (argc != 1 && argc != 3) xusage(x, "commands.function.usage");
    char rl[160];
    resloc(argv[0], rl, sizeof rl);
    Func *f = func_get(x->s->w, rl);
    if (!f) xfail(x, "commands.function.unknown", 1, rl);
    if (argc == 3) {
        int want;
        if (!strcmp(argv[1], "if")) want = 1;
        else if (!strcmp(argv[1], "unless")) want = 0;
        else xusage(x, "commands.function.usage");
        int found = 0;
        X y;
        y.s = x->s;
        y.cmd = x->cmd;
        y.internal = 0;
        if (!setjmp(y.jb)) {
            Entity *l[1];
            found = get_entity_list(&y, argv[2], l, 1) > 0;
        } else if (strncmp(y.key, "commands.generic.entity.", 24)) {   /* only EntityNotFoundException is swallowed */
            memcpy(x->key, y.key, sizeof x->key);
            memcpy(x->args, y.args, sizeof x->args);
            x->nargs = y.nargs;
            x->usage = y.usage;
            longjmp(x->jb, 1);
        }
        if (want != found) xfail(x, "commands.function.skipped", 1, rl);
    }
    Sender fs = func_sender(x->s);
    int n = func_execute(&fs, f);
    notify(x, 0, "commands.function.success", 2, rl, S_int(n));
}

/* ---- CommandGameRule ---- */
static void c_gamerule(X *x, int argc, char **argv) {
    World *w = x->s->w;
    if (argc == 0) {
        const char *names[256];
        int n = 0;
        for (int i = 0; i < RULE_COUNT; i++) names[n++] = RULES[i].name;
        Nbt *r = rules_nbt(w, 0);
        for (int i = 0; r && i < r->count && n < 256; i++)
            if (r->children[i]->name && rule_index(r->children[i]->name) < 0) names[n++] = r->children[i]->name;
        for (int i = 1; i < n; i++)            /* TreeMap order */
            for (int j = i; j > 0 && strcmp(names[j - 1], names[j]) > 0; j--) { const char *t = names[j]; names[j] = names[j - 1]; names[j - 1] = t; }
        char out[4096];
        join_nice(out, sizeof out, names, n);
        say_raw(x->s, out);
        return;
    }
    if (argc == 1) {
        const char *v = rule_get(w, argv[0]);
        if (!v) xfail(x, "commands.gamerule.norule", 1, argv[0]);
        char out[512];
        snprintf(out, sizeof out, "%s = %s", argv[0], v);
        say_raw(x->s, out);
        set_stat(x->s, ST_QUERY, rule_int(w, argv[0]));
        return;
    }
    char *value = build_string(argc, argv, 1);
    if (rule_type(w, argv[0]) == RULE_BOOL && strcmp(value, "true") && strcmp(value, "false")) {
        char v[320];
        snprintf(v, sizeof v, "%s", value);
        free(value);
        xfail(x, "commands.generic.boolean.invalid", 1, v);
    }
    rule_set(w, argv[0], value);
    /* CommandGameRule.notifyGameRuleChange: Forge's GameRuleChangeEvent */
    if (g_gamerule_changed_hook) g_gamerule_changed_hook(w, argv[0]);
    notify(x, 0, "commands.gamerule.success", 2, argv[0], value);
    free(value);
}

/* ---- CommandGive ---- */
/* EntityPlayer.dropItem(stack, false, false): the player's own Random; 0 no delay, 1 the default 40, 2 a fake item
 * (makeFakeItem: infinite pickup delay, age 5999 - it disappears on its next update) */
static Entity *drop_from_player(Player *p, ItemStack st, int no_delay) {
    Entity *e = &p->e;
    JRandom *r = &e->rand;
    Entity *it = entity_spawn_item(e->world, e->posX, e->posY - 0.3 + (double)entity_get_eye_height(e), e->posZ, st);
    if (!it) return NULL;
    float f = 0.3f;
    float ys = sinf(e->rotationYaw * 0.017453292f), yc = cosf(e->rotationYaw * 0.017453292f);
    float ps = sinf(e->rotationPitch * 0.017453292f), pc = cosf(e->rotationPitch * 0.017453292f);
    it->motionX = -ys * pc * f;
    it->motionZ = yc * pc * f;
    it->motionY = -ps * f + 0.1f;
    float f2 = jr_next_float(r) * 6.2831855f, f3 = 0.02f * jr_next_float(r);
    it->motionX += cos(f2) * f3;
    it->motionY += jr_float_diff(r) * 0.1f;
    it->motionZ += sin(f2) * f3;
    it->pickupDelay = no_delay == 1 ? 0 : no_delay == 2 ? 32767 : 40;
    /* Forge's makeFakeItem: age = getEntityLifespan - 1 (vanilla's 5999 for every item but a mod's own) [fgmisc] */
    if (no_delay == 2) it->age = 6000 + it->item_extra_life - 1;
    return it;
}
static void c_give(X *x, int argc, char **argv) {
    if (argc < 2) xusage(x, "commands.give.usage");
    Player *p = get_player(x, argv[0]);
    int id = p_item(x, argv[1]);
    int n = argc >= 3 ? p_int_b(x, argv[2], 1, item_stack_limit(id)) : 1;
    int dmg = argc >= 4 ? p_int(x, argv[3]) : 0;
    ItemStack st = id ? stack_make(id, n, dmg) : stack_make(0, 0, 0);
    if (argc >= 5) {
        char *t = build_string(argc, argv, 4);
        char err[256];
        Nbt *tag = commands_parse_snbt(t, err, sizeof err);
        free(t);
        if (!tag) { stack_free(&st); xfail(x, "commands.give.tagError", 1, err); }
        st.tag = tag;
    }
    ItemStack shown = stack_copy(&st);
    int added = !stack_empty(&st) && player_add_item(p, &st);
    if (added) {
        JRandom *r = &p->e.rand;                      /* entityPlayerMP.getRNG() */
        float pitch = (jr_float_diff(r) * 0.7f + 1.0f) * 2.0f;
        world_play_sound(p->e.world, NULL, p->e.posX, p->e.posY, p->e.posZ, "entity.item.pickup", SC_PLAYERS, 0.2f, pitch);
    }
    if (!added || !stack_empty(&st)) {
        set_stat(x->s, ST_ITEMS, n - (stack_empty(&st) ? 0 : st.count));
        shown.count = st.count;                       /* the message shows what is left over */
        if (!stack_empty(&st)) drop_from_player(p, st, 1);   /* setNoPickupDelay (the owner is the player) */
        else stack_free(&st);
    } else {
        /* itemStack.setCount(1) and a fake item: the pickup animation's one-tick EntityItem */
        set_stat(x->s, ST_ITEMS, n);
        stack_free(&st);
        shown.count = 1;
        if (!stack_empty(&shown)) drop_from_player(p, stack_copy(&shown), 2);
    }
    notify(x, 0, "commands.give.success", 3, stack_text(&shown), S_int(n), ent_name(&p->e));
    stack_free(&shown);
}

/* ---- CommandHelp ---- */
static int cmd_sorted(const Sender *s, const Cmd **out);
static int cmd_allowed(const Sender *s, const Cmd *c);
static const char *cmd_usage(const Cmd *c);
static const char *cmd_name(const Cmd *c);
static void c_help(X *x, int argc, char **argv) {
    if (x->s->is_logic) {                                    /* a CommandBlockBaseLogic sender */
        static const char *const SEARGE[11] = {"Yolo", "Ask for help on twitter", "/deop @p", "Scoreboard deleted, commands blocked",
            "Contact helpdesk for help", "/testfornoob @p", "/trigger warning", "Oh my god, it's full of stats",
            "/kill @p[name=!Searge]", "Have you tried turning it off and on again?", "Sorry, no help today"};
        char msg[128];
        snprintf(msg, sizeof msg, "Searge says: %s", SEARGE[jr_next_int_n(&g_cmd_rand, 11) % 11]);
        say_raw(x->s, msg);
        return;
    }
    const Cmd *list[96];
    int n = cmd_sorted(x->s, list);
    int pages = (n - 1) / 7;
    int page = 0;
    if (argc > 0) {
        int v;
        if (java_parse_int(argv[0], &v) && v >= 1 && v <= pages + 1) page = v - 1;
        else {
            const Cmd *c = cmd_find(argv[0]);
            if (c) xusage(x, cmd_usage(c));
            if (java_parse_int(argv[0], &v)) {
                if (v < 1) xfail(x, "commands.generic.num.tooSmall", 2, S_int(v), "1");
                xfail(x, "commands.generic.num.tooBig", 2, S_int(v), S_int(pages + 1));
            }
            xfail(x, "commands.generic.notFound", 0);
        }
    }
    int end = (page + 1) * 7 < n ? (page + 1) * 7 : n;
    say_tr(x->s, SECT "2", "commands.help.header", 2, S_int(page + 1), S_int(pages + 1));
    for (int i = page * 7; i < end; i++) {
        /* each usage line suggests "/<name> " when clicked (ClickEvent.Action.SUGGEST_COMMAND) */
        const char *u = i18n(cmd_usage(list[i]));
        say_raw(x->s, u);
        if (x->s->feedback && !x->s->capture && u[0]) {
            NetTextEvent ev;
            memset(&ev, 0, sizeof ev);
            ev.end = (int)strlen(u);
            ev.click = NET_CLICK_SUGGEST_COMMAND;
            snprintf(ev.value, sizeof ev.value, "/%s ", cmd_name(list[i]));
            chat_add_events(u, &ev, 1);
        }
    }
    if (page == 0) say_tr(x->s, SECT "a", "commands.help.footer", 0);
}

/* ---- CommandKill ---- */
static void kill_entity(Entity *e) {                                  /* onKillCommand */
    if (entity_is_living(e)) entity_attack(e, DMG_OUT_OF_WORLD, FLT_MAX);
    else entity_set_dead(e);
}
static void c_kill(X *x, int argc, char **argv) {
    Entity *e = argc == 0 ? &sender_player(x)->e : get_entity(x, argv[0], CLS_ENTITY);
    kill_entity(e);
    notify(x, 0, "commands.kill.successful", 1, ent_name(e));
}

/* ---- CommandLocate ---- */
/* [luastruct] a Lua mod's own structure (mod_lua_struct.c): its getNearestStructurePos, -2 for a name not its */
int (*g_cmd_locate_hook)(World *w, const char *name, int x, int z, int *ox, int *oz);

static void c_locate(X *x, int argc, char **argv) {
    if (argc != 1) xusage(x, "commands.locate.usage");
    World *w = x->s->w;
    int ox, oz;
    int r = g_cmd_locate_hook ? g_cmd_locate_hook(w, argv[0], x->s->bx, x->s->bz, &ox, &oz) : -2;
    if (r == -2) r = w->generator ? structs_find_nearest(w->generator, w, argv[0], x->s->bx, x->s->bz, &ox, &oz) : 0;
    if (r < 0) xinternal(x);     /* the generator's lookup threw (a stronghold / fortress generator without a world) */
    if (!r) xfail(x, "commands.locate.failure", 1, argv[0]);
    say_tr(x->s, "", "commands.locate.success", 3, argv[0], S_int(ox), S_int(oz));
}

/* ---- CommandEmote (/me), CommandBroadcast (/say), CommandMessage (/tell), CommandMessageRaw (/tellraw) ---- */
/* ICommandSender.getDisplayName: a named logic / function sender shows its name, an entity (the player, a wrapper's
 * entity, the sign clicker) its team-formatted display name */
static const char *sender_display(const Sender *s) {
    if (s->name) return s->name;
    if (!s->entity) return "@";
    char *b = ring();
    entity_display_name(s->entity, b, 128);
    return b;
}
static void c_me(X *x, int argc, char **argv) {
    if (argc <= 0) xusage(x, "commands.me.usage");
    char *msg = chat_from_args(x, argc, argv, 0, !x->s->is_player);
    broadcast_say(x->s, "", i18n_fmt("chat.type.emote", sender_display(x->s), msg));
    free(msg);
}
static void c_say(X *x, int argc, char **argv) {
    if (argc <= 0 || !argv[0][0]) xusage(x, "commands.say.usage");
    char *msg = chat_from_args(x, argc, argv, 0, 1);
    broadcast_say(x->s, "", i18n_fmt("chat.type.announcement", sender_display(x->s), msg));
    free(msg);
}
static void c_tell(X *x, int argc, char **argv) {
    if (argc < 2) xusage(x, "commands.message.usage");
    Player *p = get_player(x, argv[0]);
    if (x->s->is_player && &p->e == x->s->entity) xfail(x, "commands.message.sameTarget", 0);
    char *msg = chat_from_args(x, argc, argv, 1, !x->s->is_player);
    send_to_player(x->s, p, SECT "7" SECT "o", i18n_fmt("commands.message.display.incoming", sender_display(x->s), msg));
    char target[128];
    entity_display_name(&p->e, target, sizeof target);
    say_tr(x->s, SECT "7" SECT "o", "commands.message.display.outgoing", 2, target, msg);
    free(msg);
}

/* the component of the last /tellraw or /title, freed by the next (a CommandException can longjmp past its owner) */
static TC *g_tc_inflight[2];
static void tc_inflight(TC *a, TC *b) {
    tc_free(g_tc_inflight[0]);
    tc_free(g_tc_inflight[1]);
    g_tc_inflight[0] = a;
    g_tc_inflight[1] = b;
}

/* ITextComponent.Serializer.jsonToComponent for a /tellraw or /title argument: Gson's errors as
 * commands.tellraw.jsonException with CommandBase.toSyntaxException's message, a JsonParseException thrown by the
 * deserializer with none, anything else as commands.generic.exception */
static TC *component_parse(X *x, const char *text) {
    char err[256];
    tc_inflight(NULL, NULL);
    JVal *v = json_parse_gson(text, 0, err, sizeof err);
    if (!v) {
        const char *m = strstr(err, "setLenient") && strstr(err, "to accept ") ? strstr(err, "to accept ") + 10 : err;
        char e[256];
        snprintf(e, sizeof e, "%s", m);
        xfail(x, "commands.tellraw.jsonException", 1, e);
    }
    int e = TC_OK;
    TC *c = v->type == J_NULL ? NULL : tc_parse(v, &e);
    json_free(v);
    if (e == TC_RUNTIME) xinternal(x);
    if (e || !c) xfail(x, "commands.tellraw.jsonException", 1, "");
    tc_inflight(c, NULL);
    return c;
}

/* processComponent(sender, c, target) as JSON (malloc'd) */
static char *component_processed_json(X *x, TC *c, Entity *target) {
    TC *p = tc_process(x, c, target);
    g_tc_inflight[1] = p;   /* c is [0] already */
    return tc_to_json(p);
}

/* ItemWrittenBook.resolveContents for one page (malloc'd JSON): ITextComponent.Serializer.fromJsonLenient,
 * processComponent(player, ., player) and componentToJson; any exception makes it new TextComponentString(page).
 * The sender is the player at its position with its permission level (a selector needs level 1). */
static void entity_blockpos(const Entity *e, int out[3]);
char *commands_book_page(Entity *player, const char *page) {
    commands_init();
    char err[256];
    JVal *v = json_parse_gson(page, 1, err, sizeof err);
    int e = TC_OK;
    TC *c = v && v->type != J_NULL ? tc_parse(v, &e) : NULL;
    json_free(v);
    TC *volatile r = NULL;
    if (c && !e && !player) { r = c; c = NULL; }   /* no sender to process for: the parsed page as it is */
    if (c && !e && player) {
        Sender s;
        memset(&s, 0, sizeof s);
        s.g = &g_game;
        s.w = player->world;
        s.entity = player;
        s.is_player = is_player(player);
        s.pos.x = player->posX; s.pos.y = player->posY; s.pos.z = player->posZ;
        int bp[3];
        entity_blockpos(player, bp);
        s.bx = bp[0]; s.by = bp[1]; s.bz = bp[2];
        ServerPlayer *sp = g_server.running ? sv_player_of(player) : NULL;
        s.perm = sp ? sp->perm_level : (player->world && player->world->info.allow_commands ? 4 : 0);
        X x;
        memset(&x, 0, sizeof x);
        x.s = &s;
        if (!setjmp(x.jb)) r = tc_process(&x, c, player);
    }
    tc_free(c);
    if (!r) r = tc_new(TK_TEXT, page);   /* also fromJsonLenient returning null (an empty page) */
    char *out = tc_to_json(r);
    tc_free(r);
    return out;
}

/* EntityPlayerMP.sendMessage(component): an SPacketChat (ChatType.SYSTEM) to a player the server serves */
static void send_component_to_player(Sender *s, Player *p, const char *json) {
    ServerPlayer *sp = g_server.running && p ? sv_player_of(&p->e) : NULL;
    if (sp) { sv_send_chat_json(sp, json, 1); return; }
    char *text = net_text_format_json(json);
    if (s->is_console || s->rcon) sender_message(s, "", text ? text : "");
    else game_chat(s->g, "%s", text ? text : "");
    free(text);
}

static void c_tellraw(X *x, int argc, char **argv) {
    if (argc < 2) xusage(x, "commands.tellraw.usage");
    Player *target = get_player(x, argv[0]);
    char *json = build_string(argc, argv, 1);
    char buf[4096];
    snprintf(buf, sizeof buf, "%s", json);
    free(json);
    char *out = component_processed_json(x, component_parse(x, buf), &target->e);
    send_component_to_player(x->s, target, out);
    free(out);
}

/* ---- CommandParticle ---- */
static const char *const PARTICLE_NAMES[] = {
    "explode", "largeexplode", "hugeexplosion", "fireworksSpark", "bubble", "splash", "wake", "suspended", "depthsuspend",
    "crit", "magicCrit", "smoke", "largesmoke", "spell", "instantSpell", "mobSpell", "mobSpellAmbient", "witchMagic",
    "dripWater", "dripLava", "angryVillager", "happyVillager", "townaura", "note", "portal", "enchantmenttable", "flame",
    "lava", "footstep", "cloud", "reddust", "snowballpoof", "snowshovel", "slime", "heart", "barrier", "iconcrack",
    "blockcrack", "blockdust", "droplet", "take", "mobappearance", "dragonbreath", "endRod", "damageIndicator",
    "sweepAttack", "fallingdust", "totem", "spit"};
#define PARTICLE_COUNT ((int)(sizeof PARTICLE_NAMES / sizeof PARTICLE_NAMES[0]))
static int particle_arg_count(int t) { return t == PT_ITEM_CRACK ? 2 : (t == PT_BLOCK_CRACK || t == PT_BLOCK_DUST || t == PT_FALLING_DUST) ? 1 : 0; }
static void c_particle(X *x, int argc, char **argv) {
    if (argc < 8) xusage(x, "commands.particle.usage");
    int type = -1;
    for (int i = 0; i < PARTICLE_COUNT; i++) if (!strcmp(PARTICLE_NAMES[i], argv[0])) type = i;
    if (type < 0) xfail(x, "commands.particle.notFound", 1, argv[0]);
    Sender *s = x->s;
    double px = (float)p_rel(x, s->pos.x, argv[1], 1), py = (float)p_rel(x, s->pos.y, argv[2], 1), pz = (float)p_rel(x, s->pos.z, argv[3], 1);
    double dx = (float)p_dbl(x, argv[4]), dy = (float)p_dbl(x, argv[5]), dz = (float)p_dbl(x, argv[6]), speed = (float)p_dbl(x, argv[7]);
    int count = argc > 8 ? p_int_b(x, argv[8], 0, INT_MAX) : 0;
    int force = argc > 9 && !strcmp(argv[9], "force");
    Player *target = argc > 10 ? get_player(x, argv[10]) : NULL;
    int params[2] = {0, 0};
    for (int i = 0; i < particle_arg_count(type); i++) {
        if (argc <= 11 + i) continue;
        if (!java_parse_int(argv[11 + i], &params[i])) xfail(x, "commands.particle.invalidParam", 1, argv[11 + i]);
    }
    int param = type == PT_ITEM_CRACK ? (params[0] & 0xFFFF) | (params[1] << 16) : params[0];
    /* WorldServer.spawnParticle(type, force, ...) to every player of the world in reach, or
     * WorldServer.spawnParticle(player, type, force, ...) to the named player alone (wherever it is): one
     * SPacketParticles each, with the count - the client's handleParticles does the spreading (server_send.c) */
    ServerPlayer *only = target ? served_player(target) : NULL;
    if (!target || only) sv_world_particles(s->w, only, type, force, px, py, pz, count, dx, dy, dz, speed, param);
    notify(x, 0, "commands.particle.success", 2, argv[0], S_int(count > 1 ? count : 1));
}

/* ---- CommandPlaySound / CommandStopSound ---- */
static const char *const SOUND_CATEGORIES[SC_COUNT] = {"master", "music", "record", "weather", "block", "hostile", "neutral", "player", "ambient", "voice"};
static int sound_category(const char *s) {
    for (int i = 0; i < SC_COUNT; i++) if (!strcmp(SOUND_CATEGORIES[i], s)) return i;
    return -1;
}
static void c_playsound(X *x, int argc, char **argv) {
    if (argc < 2) xusage(x, "commands.playsound.usage");
    int i = 0;
    const char *sound = argv[i++];
    const char *catn = argv[i++];
    int cat = sound_category(catn);
    if (cat < 0) xfail(x, "commands.playsound.unknownSoundSource", 1, catn);
    if (argc <= i) xinternal(x);                                 /* stringArray[2]: ArrayIndexOutOfBounds */
    Player *p = get_player(x, argv[i++]);
    Sender *s = x->s;
    double px = argc > i ? p_rel(x, s->pos.x, argv[i++], 1) : s->pos.x;
    double py = argc > i ? p_rel_b(x, s->pos.y, argv[i++], 0, 0, 0) : s->pos.y;
    double pz = argc > i ? p_rel(x, s->pos.z, argv[i++], 1) : s->pos.z;
    double vol = argc > i ? p_dbl_b(x, argv[i++], 0.0, 3.4028234663852886E38) : 1.0;
    double pitch = argc > i ? p_dbl_b(x, argv[i++], 0.0, 2.0) : 1.0;
    double minvol = argc > i ? p_dbl_b(x, argv[i], 0.0, 1.0) : 0.0;
    double range = vol > 1.0 ? vol * 16.0 : 16.0;
    double ex = px - p->e.posX, ey = py - p->e.posY, ez = pz - p->e.posZ, dist = sqrt(ex * ex + ey * ey + ez * ez);
    if (dist > range) {
        if (minvol <= 0.0) xfail(x, "commands.playsound.playerTooFar", 1, ent_name(&p->e));
        if (dist > 0.0) { px = p->e.posX + ex / dist * 2.0; py = p->e.posY + ey / dist * 2.0; pz = p->e.posZ + ez / dist * 2.0; }
        vol = minvol;
    }
    const char *ev = !strncmp(sound, "minecraft:", 10) ? sound + 10 : sound;
    /* CommandPlaySound sends SPacketCustomSound to that one player; the local client has no connection and plays
     * it itself (and must, because the server's thread may not touch the sound engine) */
    ServerPlayer *sp = served_player(p);
    if (sp) sv_send_custom_sound(sp, ev, cat, px, py, pz, (float)vol, (float)pitch);
    else sound_play_at(ev, cat, (float)px, (float)py, (float)pz, (float)vol, (float)pitch);
    notify(x, 0, "commands.playsound.success", 2, sound, ent_name(&p->e));
}
static void c_stopsound(X *x, int argc, char **argv) {
    if (argc < 1 || argc > 3) xusage(x, "commands.stopsound.usage");
    Player *p = get_player(x, argv[0]);   /* CommandStopSound names the player it was aimed at */
    const char *cat = "", *snd = "";
    int ci = -1;
    if (argc >= 2) {
        ci = sound_category(argv[1]);
        if (ci < 0) xfail(x, "commands.stopsound.unknownSoundSource", 1, argv[1]);
        cat = SOUND_CATEGORIES[ci];
    }
    if (argc == 3) snd = argv[2];
    /* SPacketCustomPayload MC|StopSound -> SoundHandler.stop(name, category) */
    char ev[256];
    snprintf(ev, sizeof ev, "%s", !strncmp(snd, "minecraft:", 10) ? snd + 10 : snd);
    sound_stop(ev, ci);
    if (!cat[0] && !snd[0]) notify(x, 0, "commands.stopsound.success.all", 1, ent_name(&p->e));
    else if (!snd[0]) notify(x, 0, "commands.stopsound.success.soundSource", 2, cat, ent_name(&p->e));
    else notify(x, 0, "commands.stopsound.success.individualSound", 3, snd, cat, ent_name(&p->e));
}

/* ---- RecipeCommand ---- */
static void recipe_rl(int i, char *out, size_t n) {
    const char *p = crafting_recipe_name(i);          /* "recipes/stick.json" */
    if (strchr(p, ':')) { snprintf(out, n, "%s", p); return; }   /* a mod's recipe: already "<mod>:<name>" */
    if (!strncmp(p, "recipes/", 8)) p += 8;
    snprintf(out, n, "minecraft:%s", p);
    char *dot = strrchr(out, '.');
    if (dot && !strcmp(dot, ".json")) *dot = 0;
}
/* CraftingManager's dynamic (special) recipes: registered, but not in the recipe book */
static const char *const DYNAMIC_RECIPES[11] = {"armordye", "bookcloning", "mapcloning", "mapextending", "fireworks",
    "repairitem", "tippedarrow", "bannerduplicate", "banneraddpattern", "shielddecoration", "shulkerboxcoloring"};
/* EntityPlayerMP.resetRecipes -> RecipeBookServer.remove: the target player's own book loses the recipes (index -1:
 * all of them) and that player gets SPacketRecipeBook REMOVE (server_progress.c) */
void server_recipe_book_remove(Entity *player, const char *const *names, int n);
static void recipe_lock(Player *p, int index) {
    int total = crafting_recipe_count();
    const char **names = xmalloc(sizeof(char *) * (size_t)(total ? total : 1));
    char (*buf)[160] = xmalloc(sizeof(char[160]) * (size_t)(total ? total : 1));
    int n = 0;
    for (int i = 0; i < total; i++) {
        if (index >= 0 && i != index) continue;
        recipe_rl(i, buf[n], sizeof buf[n]);
        names[n] = buf[n];
        n++;
    }
    server_recipe_book_remove(&p->e, names, n);
    free(names);
    free(buf);
}
static void c_recipe(X *x, int argc, char **argv) {
    if (argc < 2) xusage(x, "commands.recipe.usage");
    int give = str_ieq(argv[0], "give"), take = str_ieq(argv[0], "take");
    if (!give && !take) xusage(x, "commands.recipe.usage");
    Entity *l[4];
    int n = sel_match(x, argv[1], CLS_PLAYER, l, 4);
    if (n <= 0) { l[0] = &get_player(x, argv[1])->e; n = 1; }
    if (argc < 3) xinternal(x);                                    /* stringArray[2]: ArrayIndexOutOfBounds */
    crafting_init();
    for (int k = 0; k < n; k++) {
        Player *p = l[k]->player;
        if (!strcmp(argv[2], "*")) {
            if (give) {
                char rl[160];
                for (int i = 0; i < crafting_recipe_count(); i++) { recipe_rl(i, rl, sizeof rl); if (!adv_player_recipe_unlocked(p, rl)) adv_trigger_recipe_unlocked(p, rl); }
                notify(x, 0, "commands.recipe.give.success.all", 1, ent_name(&p->e));
            } else {
                recipe_lock(p, -1);
                notify(x, 0, "commands.recipe.take.success.all", 1, ent_name(&p->e));
            }
            continue;
        }
        char rl[160], want[160];
        resloc(argv[2], want, sizeof want);
        int idx = -1;
        for (int i = 0; i < crafting_recipe_count() && idx < 0; i++) { recipe_rl(i, rl, sizeof rl); if (!strcmp(rl, want)) idx = i; }
        if (idx < 0) {
            for (int i = 0; i < 11; i++) {
                char d[64];
                snprintf(d, sizeof d, "minecraft:%s", DYNAMIC_RECIPES[i]);
                if (!strcmp(d, want)) xfail(x, "commands.recipe.unsupported", 1, argv[2]);
            }
            xfail(x, "commands.recipe.unknownrecipe", 1, argv[2]);
        }
        ItemStack out;
        crafting_recipe_result(idx, &out);
        char name[128];
        gui_item_display_name(&out, name, sizeof name);
        stack_free(&out);
        if (give == adv_player_recipe_unlocked(p, want)) xfail(x, give ? "commands.recipe.alreadyHave" : "commands.recipe.dontHave", 2, ent_name(&p->e), name);
        if (give) {
            adv_trigger_recipe_unlocked(p, want);
            notify(x, 0, "commands.recipe.give.success.one", 2, ent_name(&p->e), name);
        } else {
            recipe_lock(p, idx);
            notify(x, 0, "commands.recipe.take.success.one", 2, name, ent_name(&p->e));
        }
    }
}

/* ---- CommandReload ---- */
static void c_reload(X *x, int argc, char **argv) {
    if (argc > 0) xusage(x, "commands.reload.usage");
    /* MinecraftServer.reload: PlayerList.saveAllPlayerData, LootTableManager.reloadLootTables (the
     * <world>/data/loot_tables cache), AdvancementManager.reload (the world's data/advancements and the built-in
     * ones again), FunctionManager.reload, then PlayerList.reloadResources: every PlayerAdvancements reads its file
     * again against the new list and starts its packets over with a firstSync. [adv] Without a server (the tests)
     * the local player's progress goes the same way through its file. */
    Game *lg = g_server.running ? NULL : x->s->g;
    if (g_server.running) sv_save_all_players();
    else if (lg) advancements_save(lg);
    loot_set_world_dir("");
    loot_set_world_dir(x->s->w->dir);
    advancements_reload();
    if (g_func_executing) g_funcs_stale = 1; else { funcs_free(); funcs_load(x->s->w); }
    if (g_server.running) sv_progress_reload_advancements();
    else if (lg) advancements_load(lg);
    notify(x, 0, "commands.reload.success", 0);
}

/* ---- CommandReplaceItem ---- */
static int replaceitem_slot(const char *s) {                       /* SHORTCUTS; -1 when unknown */
    int n;
    const char *p;
    #define SLOT_RANGE(prefix, count, base) \
        if (!strncmp(s, prefix, sizeof prefix - 1) && java_parse_int((p = s + sizeof prefix - 1), &n) && p[0] >= '0' && p[0] <= '9' && \
            (p[0] != '0' || !p[1]) && n < (count)) return (base) + n;
    SLOT_RANGE("slot.container.", 54, 0)
    SLOT_RANGE("slot.hotbar.", 9, 0)
    SLOT_RANGE("slot.inventory.", 27, 9)
    SLOT_RANGE("slot.enderchest.", 27, 200)
    SLOT_RANGE("slot.villager.", 8, 300)
    SLOT_RANGE("slot.horse.", 15, 500)
    #undef SLOT_RANGE
    if (!strcmp(s, "slot.weapon") || !strcmp(s, "slot.weapon.mainhand")) return 98;
    if (!strcmp(s, "slot.weapon.offhand")) return 99;
    if (!strcmp(s, "slot.armor.head")) return 103;
    if (!strcmp(s, "slot.armor.chest")) return 102;
    if (!strcmp(s, "slot.armor.legs")) return 101;
    if (!strcmp(s, "slot.armor.feet")) return 100;
    if (!strcmp(s, "slot.horse.saddle")) return 400;
    if (!strcmp(s, "slot.horse.armor")) return 401;
    if (!strcmp(s, "slot.horse.chest")) return 499;
    return -1;
}
/* Entity.replaceItemInInventory (EntityPlayer / EntityLiving; takes ownership of st on success) */
static int replace_item(Entity *e, int slot, ItemStack st) {
    if (is_player(e)) {
        Player *p = e->player;
        if (slot >= 0 && slot < INV_MAIN) { stack_free(&p->main[slot]); p->main[slot] = st; return 1; }
        if (slot == 98) { ItemStack *h = player_held(p); stack_free(h); *h = st; return 1; }
        if (slot == 99) { stack_free(&p->offhand); p->offhand = st; return 1; }
        if (slot >= 100 && slot <= 103) {
            int eq = EQ_FEET + (slot - 100);
            const Item *it = stack_empty(&st) ? NULL : item_by_id(st.id);
            int fl = 0;
            int armorish = it && (it->kind == ITEM_ARMOR || st.id == 443 ||
                                  (it->mod_handle > 0 && stack_mod_equip_slot(&st, &fl) >= EQ_FEET));
            if (!stack_empty(&st) && (armorish ? slot_for_stack(&st) != eq : eq != EQ_HEAD)) return 0;
            stack_free(&p->armor[slot - 100]);
            p->armor[slot - 100] = st;
            return 1;
        }
        /* EntityPlayer.replaceItemInInventory (EntityPlayer.java:1706-1710): slot - 200 addresses
         * InventoryEnderChest, which is what /replaceitem's slot.enderchest.0 .. 26 resolve to. A served player has
         * its own box (server.h); the local client's is gui_containers.c's global. */
        if (slot >= 200 && slot < 200 + 27) {
            ItemStack *box = server_player_ender_items(&p->e);
            if (!box) box = gui_ender_items();
            if (!box) return 0;
            stack_free(&box[slot - 200]);
            box[slot - 200] = st;
            return 1;
        }
        return 0;
    }
    /* [entities] EntityLiving / EntityArmorStand / EntityVillager (300..307) / AbstractHorse (400, 401, 500+) /
     * AbstractChestHorse (499) overrides, incl. the AbstractSkeleton combat task switch (entity_living.c) */
    return entity_replace_item_in_inventory(e, slot, st);
}
/* IInventory.getSizeInventory of the tile entities that are one (every other tile entity is noContainer). [items]
 * TileEntityBeacon is one too: its single slot is the payment, which takes whatever it is given -
 * setInventorySlotContents neither checks isItemValidForSlot nor caps the count (only SlotBeacon does, in the GUI) */
/* [luaent] IInventory.getSizeInventory of a mod's tile entity (mod_lua_ent.c); 0 for none */
int (*g_mods_tile_inv_size_hook)(World *w, int x, int y, int z);
static int container_size(const char *id) {
    static const struct { const char *id; int n; } T[] = {
        {"minecraft:chest", 27}, {"minecraft:trapped_chest", 27}, {"minecraft:dispenser", 9}, {"minecraft:dropper", 9},
        {"minecraft:hopper", 5}, {"minecraft:furnace", 3}, {"minecraft:brewing_stand", 5}, {"minecraft:shulker_box", 27},
        {"minecraft:beacon", 1}};
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) if (!strcmp(T[i].id, id)) return T[i].n;
    return 0;
}
static void c_replaceitem(X *x, int argc, char **argv) {
    if (argc < 1) xusage(x, "commands.replaceitem.usage");
    int block;
    if (!strcmp(argv[0], "entity")) block = 0;
    else if (!strcmp(argv[0], "block")) block = 1;
    else xusage(x, "commands.replaceitem.usage");
    int n;
    if (block) { if (argc < 6) xusage(x, "commands.replaceitem.block.usage"); n = 4; }
    else { if (argc < 4) xusage(x, "commands.replaceitem.entity.usage"); n = 2; }
    const char *slot_name = argv[n];
    int slot = replaceitem_slot(argv[n++]);
    if (slot < 0) xfail(x, "commands.generic.parameter.invalid", 1, slot_name);
    int id = p_item(x, argv[n]);
    int count = argc > ++n ? p_int_b(x, argv[n++], 1, item_stack_limit(id)) : 1;
    int dmg = argc > n ? p_int(x, argv[n++]) : 0;
    ItemStack st = id ? stack_make(id, count, dmg) : stack_make(0, 0, 0);
    if (argc > n) {
        char *t = build_string(argc, argv, n);
        char err[256];
        Nbt *tag = commands_parse_snbt(t, err, sizeof err);
        free(t);
        if (!tag) xfail(x, "commands.replaceitem.tagError", 1, err);
        st.tag = tag;
    }
    const char *shown = stack_empty(&st) ? "Air" : stack_text(&st);
    if (block) {
        set_stat(x->s, ST_ITEMS, 0);
        int p[3];
        p_blockpos(x, argv, 1, 0, p);
        /* [luaent] a mod's tile entity: its record brought up to date first (and read back below), its own size */
        int mod_te = g_mods_tile_command_hook && g_mods_tile_command_hook(x->s->w, p[0], p[1], p[2], 0);
        Nbt *te = tile_get(x->s->w, p[0], p[1], p[2]);
        if (!te && block_has_te(bs_block(world_get_state(x->s->w, p[0], p[1], p[2])))) te = tile_get_or_create(x->s->w, p[0], p[1], p[2]);
        int size = te ? container_size(nbt_string(te, "id", "")) : 0;
        if (!size && mod_te && g_mods_tile_inv_size_hook) size = g_mods_tile_inv_size_hook(x->s->w, p[0], p[1], p[2]);
        if (!size) { stack_free(&st); xfail(x, "commands.replaceitem.noContainer", 3, S_int(p[0]), S_int(p[1]), S_int(p[2])); }
        if (slot >= 0 && slot < size) {
            /* [items] TileEntityLockableLoot / TileEntityHopper.setInventorySlotContents roll a pending loot table
             * first (fillWithLoot(null)); the others never look at one */
            tile_fill_loot(x->s->w, p[0], p[1], p[2], NULL);
            /* CommandReplaceItem calls IInventory.setInventorySlotContents, so the container's own override runs.
             * TileEntityFurnace's (TileEntityFurnace.java:80-92) restarts cooking when the input slot is given a
             * different item: totalCookTime = getCookTime (200 in 1.12) and cookTime = 0. Writing the Items list
             * without it left CookTimeTotal at whatever it was - 0 in a furnace the player has never filled by
             * hand - and TileEntityFurnace.update's "cookTime == totalCookTime" then never comes true, so the
             * furnace burned fuel for ever and smelted nothing. */
            if (slot == 0 && !strcmp(nbt_string(te, "id", ""), "minecraft:furnace")) {
                int st_item_equal(const ItemStack *a, const ItemStack *b);       /* gui_inventory.c */
                int stack_tags_equal(const ItemStack *a, const ItemStack *b);    /* item.c */
                ItemStack old[3] = {{0}};
                tile_items_load(te, old, 3);
                if (!(st_item_equal(&old[0], &st) && stack_tags_equal(&old[0], &st))) {
                    nbt_set_int(te, TAG_SHORT, "CookTimeTotal", 200);
                    nbt_set_int(te, TAG_SHORT, "CookTime", 0);
                }
                for (int i = 0; i < 3; i++) stack_free(&old[i]);
            }
            Nbt *items = nbt_get(te, "Items");
            if (!items || items->type != TAG_LIST) { items = nbt_new(TAG_LIST, "Items"); items->list_type = TAG_COMPOUND; nbt_add(te, items); }
            for (int i = 0; i < items->count; i++)
                if ((int)(uint8_t)nbt_int(items->children[i], "Slot", -1) == slot) {
                    nbt_free(items->children[i]);
                    memmove(items->children + i, items->children + i + 1, sizeof(Nbt *) * (size_t)(items->count - i - 1));
                    items->count--;
                    break;
                }
            if (!stack_empty(&st)) {
                Nbt *s2 = stack_to_nbt(&st, NULL);
                nbt_set_int(s2, TAG_BYTE, "Slot", slot);
                nbt_add(items, s2);
            }
            /* [items] a beacon's payment is TileEntityBeacon.payment, held in its compound while loaded and never
             * saved (tileentity.c): its setInventorySlotContents marks nothing dirty. An open GuiBeacon's
             * ContainerBeacon sees the new slot at its next detectAndSendChanges (server_window.c tile_reload). */
            if (strcmp(nbt_string(te, "id", ""), "minecraft:beacon")) mark_tile_dirty(x->s->w, p[0], p[2]);
            if (mod_te) g_mods_tile_command_hook(x->s->w, p[0], p[1], p[2], 1);   /* [luaent] read back */
        }
        stack_free(&st);
    } else {
        Entity *e = get_entity(x, argv[1], CLS_ENTITY);
        set_stat(x->s, ST_ITEMS, 0);
        ItemStack copy = stack_copy(&st);
        stack_free(&st);
        if (!replace_item(e, slot, copy)) { stack_free(&copy); xfail(x, "commands.replaceitem.failed", 3, slot_name, S_int(count), shown); }
    }
    set_stat(x->s, ST_ITEMS, count);
    notify(x, 0, "commands.replaceitem.success", 3, slot_name, S_int(count), shown);
}

/* ---- CommandScoreboard (the integrated server scoreboard in scoreboard.c) ---- */

/* CommandBase.getPlayerName: the player's name, else the text (a selector error is rethrown) */
static const char *get_player_name(X *x, const char *s) {
    X y;
    y.s = x->s; y.cmd = x->cmd; y.internal = 0; y.usage = 0;
    if (!setjmp(y.jb)) { Player *q = get_player(&y, s); return ent_name(&q->e); }
    if (is_selector(s)) xrethrow(x, &y);
    return s;
}
/* CommandBase.getEntityName: a player's name, else an entity's UUID string, else the text itself; a selector that finds
 * nothing (EntityNotFoundException) and every other CommandException are rethrown */
static const char *get_entity_name(X *x, const char *s) {
    X y;
    y.s = x->s; y.cmd = x->cmd; y.internal = 0; y.usage = 0;
    if (!setjmp(y.jb)) { Player *q = get_player(&y, s); return ent_name(&q->e); }
    if (strcmp(y.key, "commands.generic.player.notFound")) xrethrow(x, &y);
    X z;
    z.s = x->s; z.cmd = x->cmd; z.internal = 0; z.usage = 0;
    if (!setjmp(z.jb)) { Entity *e = get_entity(&z, s, CLS_ENTITY); return ent_uuid(e); }
    if (strncmp(z.key, "commands.generic.entity.", 24) || is_selector(s)) xrethrow(x, &z);
    return s;
}

/* String.length() in UTF-16 units */
static int java_len(const char *s) {
    int n = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) if ((*p & 0xC0) != 0x80) n += *p >= 0xF0 ? 2 : 1;
    return n;
}

/* getChatComponentFromNthArg(sender, args, n).getUnformattedText() (no selector expansion) */
static char *arg_text(X *x, int argc, char **argv, int i) { return chat_from_args(x, argc, argv, i, 0); }

static SbObjective *sb_obj_arg(X *x, const char *name, int writable) {                 /* convertToObjective */
    SbObjective *o = sb_objective(name);
    if (!o) xfail(x, "commands.scoreboard.objectiveNotFound", 1, name);
    if (writable && sb_criteria_read_only(o->criteria)) xfail(x, "commands.scoreboard.objectiveReadOnly", 1, name);
    return o;
}
static SbTeam *sb_team_arg(X *x, const char *name) {                                    /* convertToTeam */
    SbTeam *t = sb_team(name);
    if (!t) xfail(x, "commands.scoreboard.teamNotFound", 1, name);
    return t;
}

/* HashSet<String> of names in insertion order, joined in the set's iteration order (joinNiceString(set.toArray())) */
typedef struct { const char *v[MAX_SEL]; int n; } NameSet;
static void nameset_add(NameSet *s, const char *name) {
    for (int i = 0; i < s->n; i++) if (!strcmp(s->v[i], name)) return;
    if (s->n < MAX_SEL) s->v[s->n++] = name;
}
static char *nameset_join(const NameSet *s) {
    const char **ord = xmalloc(sizeof(char *) * (size_t)(s->n ? s->n : 1));
    sb_java_order(s->v, s->n, ord);
    size_t len = 1;
    for (int i = 0; i < s->n; i++) len += strlen(ord[i]) + 5;
    char *out = xmalloc(len);
    join_nice(out, len, ord, s->n);
    free(ord);
    return out;
}

/* Entity.getTags / addTag / removeTag on the "Tags" list the entity keeps in raw_nbt */
static Nbt *ent_tags(Entity *e, int create) {
    Nbt *l = e->raw_nbt ? nbt_get(e->raw_nbt, "Tags") : NULL;
    if ((!l || l->type != TAG_LIST) && create) {
        if (!e->raw_nbt) e->raw_nbt = nbt_new(TAG_COMPOUND, NULL);
        if (l) nbt_remove(e->raw_nbt, "Tags");
        l = nbt_new(TAG_LIST, "Tags");
        l->list_type = TAG_STRING;
        nbt_add(e->raw_nbt, l);
    }
    return l && l->type == TAG_LIST ? l : NULL;
}
static int ent_tag_add(Entity *e, const char *tag) {
    Nbt *l = ent_tags(e, 1);
    if (l->count >= 1024) return 0;
    int any;
    if (ent_has_tag(e, tag, &any)) return 1;
    Nbt *s = nbt_new(TAG_STRING, NULL);
    free(s->str);
    s->str = xstrdup(tag);
    nbt_add(l, s);
    return 1;
}
static int ent_tag_remove(Entity *e, const char *tag) {
    Nbt *l = ent_tags(e, 0);
    for (int i = 0; l && i < l->count; i++) {
        if (l->children[i]->type != TAG_STRING || strcmp(l->children[i]->str, tag)) continue;
        nbt_free(l->children[i]);
        memmove(l->children + i, l->children + i + 1, sizeof(Nbt *) * (size_t)(l->count - i - 1));
        l->count--;
        return 1;
    }
    return 0;
}

static void sb_objectives_cmd(X *x, int argc, char **argv) {
    Sender *s = x->s;
    if (argc == 1) xusage(x, "commands.scoreboard.objectives.usage");
    const char *sub = argv[1];
    if (str_ieq(sub, "list")) {
        SbObjective *objs[512];
        int n = sb_objectives(objs, 512);
        if (n == 0) xfail(x, "commands.scoreboard.objectives.list.empty", 0);
        say_tr(s, SECT "2", "commands.scoreboard.objectives.list.count", 1, S_int(n));
        for (int i = 0; i < n; i++)
            say_tr(s, "", "commands.scoreboard.objectives.list.entry", 3, objs[i]->name, objs[i]->display, sb_criteria_name(objs[i]->criteria));
    } else if (str_ieq(sub, "add")) {
        if (argc < 4) xusage(x, "commands.scoreboard.objectives.add.usage");
        const char *name = argv[2], *crit = argv[3];
        int c = sb_criteria_find(crit);
        if (c < 0) xusage_n(x, "commands.scoreboard.objectives.add.wrongType", 1, crit);
        if (sb_objective(name)) xfail(x, "commands.scoreboard.objectives.add.alreadyExists", 1, name);
        if (java_len(name) > 16) xfail(x, "commands.scoreboard.objectives.add.tooLong", 2, name, "16");
        if (!name[0]) xusage(x, "commands.scoreboard.objectives.add.usage");
        char *display = argc > 4 ? arg_text(x, argc, argv, 4) : NULL;
        if (display && java_len(display) > 32) {
            char d[320];
            snprintf(d, sizeof d, "%s", display);
            free(display);
            xfail(x, "commands.scoreboard.objectives.add.displayTooLong", 2, d, "32");
        }
        SbObjective *o = sb_add_objective(name, c);
        if (o && display && display[0]) sb_objective_set_display(o, display);
        free(display);
        notify(x, 0, "commands.scoreboard.objectives.add.success", 1, name);
    } else if (str_ieq(sub, "remove")) {
        if (argc != 3) xusage(x, "commands.scoreboard.objectives.remove.usage");
        SbObjective *o = sb_obj_arg(x, argv[2], 0);
        sb_remove_objective(o);
        notify(x, 0, "commands.scoreboard.objectives.remove.success", 1, argv[2]);
    } else {
        if (!str_ieq(sub, "setdisplay")) xusage(x, "commands.scoreboard.objectives.usage");
        if (argc != 3 && argc != 4) xusage(x, "commands.scoreboard.objectives.setdisplay.usage");
        int slot = sb_slot_number(argv[2]);
        SbObjective *o = argc == 4 ? sb_obj_arg(x, argv[3], 0) : NULL;
        if (slot < 0) xfail(x, "commands.scoreboard.objectives.setdisplay.invalidSlot", 1, argv[2]);
        sb_set_display_slot(slot, o);
        char slot_name[64];
        snprintf(slot_name, sizeof slot_name, "%s", sb_slot_name(slot));
        if (o) notify(x, 0, "commands.scoreboard.objectives.setdisplay.successSet", 2, slot_name, o->name);
        else notify(x, 0, "commands.scoreboard.objectives.setdisplay.successCleared", 1, slot_name);
    }
}

/* the dataTag test of players set / add / remove / tag: areNBTEquals(tag, entityToNBT(entity), true) */
static void sb_check_tag(X *x, Entity *e, int argc, char **argv, int i, const char *mismatch, const char *error, const char *name) {
    char *text = build_string(argc, argv, i);
    char err[256];
    Nbt *tpl = commands_parse_snbt(text, err, sizeof err);
    free(text);
    if (!tpl) xfail(x, error, 1, err);
    Nbt *act = entity_nbt(e);
    int ok = nbt_template_match(tpl, act);
    nbt_free(tpl);
    nbt_free(act);
    if (!ok) xfail(x, mismatch, 1, name);
}

static void sb_players_cmd(X *x, int argc, char **argv) {
    Sender *s = x->s;
    if (argc == 1) xusage(x, "commands.scoreboard.players.usage");
    const char *sub = argv[1];
    if (str_ieq(sub, "list")) {
        if (argc > 3) xusage(x, "commands.scoreboard.players.list.usage");
        if (argc > 2) {
            const char *name = get_entity_name(x, argv[2]);
            SbScore *sc[512];
            int n = sb_entry_scores(name, sc, 512);
            set_stat(s, ST_QUERY, n);
            if (n == 0) xfail(x, "commands.scoreboard.players.list.player.empty", 1, name);
            say_tr(s, SECT "2", "commands.scoreboard.players.list.player.count", 2, S_int(n), name);
            for (int i = 0; i < n; i++)
                say_tr(s, "", "commands.scoreboard.players.list.player.entry", 3, S_int(sc[i]->value), sc[i]->obj->display, sc[i]->obj->name);
        } else {
            const char **names = xmalloc(sizeof(char *) * 65536);
            int n = sb_entries(names, 65536);
            set_stat(s, ST_QUERY, n);
            if (n == 0) { free(names); xfail(x, "commands.scoreboard.players.list.empty", 0); }
            say_tr(s, SECT "2", "commands.scoreboard.players.list.count", 1, S_int(n));
            size_t len = 1;
            for (int i = 0; i < n; i++) len += strlen(names[i]) + 5;
            char *out = xmalloc(len);
            join_nice(out, len, names, n);
            say_raw(s, out);
            free(out);
            free(names);
        }
        return;
    }
    int set = str_ieq(sub, "set"), add = str_ieq(sub, "add"), rem = str_ieq(sub, "remove");
    if (set || add || rem) {
        if (argc < 5) xusage(x, set ? "commands.scoreboard.players.set.usage" : add ? "commands.scoreboard.players.add.usage" : "commands.scoreboard.players.remove.usage");
        const char *name = get_entity_name(x, argv[2]);
        if (java_len(name) > 40) xfail(x, "commands.scoreboard.players.name.tooLong", 2, name, "40");
        SbObjective *o = sb_obj_arg(x, argv[3], 1);
        int v = set ? p_int(x, argv[4]) : p_int_b(x, argv[4], 0, INT_MAX);
        if (argc > 5) {
            Entity *e = get_entity(x, argv[2], CLS_ENTITY);
            sb_check_tag(x, e, argc, argv, 5, "commands.scoreboard.players.set.tagMismatch", "commands.scoreboard.players.set.tagError", name);
        }
        SbScore *sc = sb_score(name, o);
        if (set) sb_score_set(sc, v);
        else if (add) sb_score_add(sc, v);
        else sb_score_add(sc, (int)(0u - (unsigned)v));
        notify(x, 0, "commands.scoreboard.players.set.success", 3, o->name, name, S_int(sc->value));
        return;
    }
    if (str_ieq(sub, "reset")) {
        if (argc != 3 && argc != 4) xusage(x, "commands.scoreboard.players.reset.usage");
        const char *name = get_entity_name(x, argv[2]);
        if (argc > 3) {
            SbObjective *o = sb_obj_arg(x, argv[3], 0);
            sb_reset_scores(name, o);
            notify(x, 0, "commands.scoreboard.players.resetscore.success", 2, o->name, name);
        } else {
            sb_reset_scores(name, NULL);
            notify(x, 0, "commands.scoreboard.players.reset.success", 1, name);
        }
        return;
    }
    if (str_ieq(sub, "enable")) {
        if (argc != 4) xusage(x, "commands.scoreboard.players.enable.usage");
        const char *name = get_player_name(x, argv[2]);
        if (java_len(name) > 40) xfail(x, "commands.scoreboard.players.name.tooLong", 2, name, "40");
        SbObjective *o = sb_obj_arg(x, argv[3], 0);
        if (!sb_criteria_is_trigger(o->criteria)) xfail(x, "commands.scoreboard.players.enable.noTrigger", 1, o->name);
        sb_score(name, o)->locked = 0;
        notify(x, 0, "commands.scoreboard.players.enable.success", 2, o->name, name);
        return;
    }
    if (str_ieq(sub, "test")) {
        if (argc != 5 && argc != 6) xusage(x, "commands.scoreboard.players.test.usage");
        const char *name = get_entity_name(x, argv[2]);
        if (java_len(name) > 40) xfail(x, "commands.scoreboard.players.name.tooLong", 2, name, "40");
        SbObjective *o = sb_obj_arg(x, argv[3], 0);
        if (!sb_has_score(name, o)) xfail(x, "commands.scoreboard.players.test.notFound", 2, o->name, name);
        int lo = !strcmp(argv[4], "*") ? INT_MIN : p_int(x, argv[4]);
        int hi = argc <= 5 || !strcmp(argv[5], "*") ? INT_MAX : p_int_b(x, argv[5], lo, INT_MAX);
        int v = sb_score(name, o)->value;
        if (v < lo || v > hi) xfail(x, "commands.scoreboard.players.test.failed", 3, S_int(v), S_int(lo), S_int(hi));
        notify(x, 0, "commands.scoreboard.players.test.success", 3, S_int(v), S_int(lo), S_int(hi));
        return;
    }
    if (str_ieq(sub, "operation")) {
        if (argc != 7) xusage(x, "commands.scoreboard.players.operation.usage");
        const char *name = get_entity_name(x, argv[2]);
        SbObjective *o = sb_obj_arg(x, argv[3], 1);
        const char *op = argv[4];
        const char *name2 = get_entity_name(x, argv[5]);
        SbObjective *o2 = sb_obj_arg(x, argv[6], 0);
        if (java_len(name) > 40) xfail(x, "commands.scoreboard.players.name.tooLong", 2, name, "40");
        if (java_len(name2) > 40) xfail(x, "commands.scoreboard.players.name.tooLong", 2, name2, "40");
        SbScore *a = sb_score(name, o);
        if (!sb_has_score(name2, o2)) xfail(x, "commands.scoreboard.players.operation.notFound", 2, o2->name, name2);
        SbScore *b = sb_score(name2, o2);
        unsigned av = (unsigned)a->value, bv = (unsigned)b->value;
        if (!strcmp(op, "+=")) sb_score_set(a, (int)(av + bv));
        else if (!strcmp(op, "-=")) sb_score_set(a, (int)(av - bv));
        else if (!strcmp(op, "*=")) sb_score_set(a, (int)(av * bv));
        else if (!strcmp(op, "/=")) { if (b->value != 0) sb_score_set(a, b->value == -1 ? (int)(0u - av) : a->value / b->value); }
        else if (!strcmp(op, "%=")) { if (b->value != 0) sb_score_set(a, b->value == -1 ? 0 : a->value % b->value); }
        else if (!strcmp(op, "=")) sb_score_set(a, b->value);
        else if (!strcmp(op, "<")) sb_score_set(a, a->value < b->value ? a->value : b->value);
        else if (!strcmp(op, ">")) sb_score_set(a, a->value > b->value ? a->value : b->value);
        else if (!strcmp(op, "><")) { int t = a->value; sb_score_set(a, b->value); sb_score_set(b, t); }
        else xfail(x, "commands.scoreboard.players.operation.invalidOperation", 1, op);
        notify(x, 0, "commands.scoreboard.players.operation.success", 0);
        return;
    }
    if (!str_ieq(sub, "tag")) xusage(x, "commands.scoreboard.players.usage");
    if (argc < 4) xusage(x, "commands.scoreboard.players.tag.usage");
    const char *name = get_entity_name(x, argv[2]);
    Entity *e = get_entity(x, argv[2], CLS_ENTITY);
    const char *mode = argv[3];
    if (!strcmp(mode, "list")) {
        Nbt *l = ent_tags(e, 0);
        const char *v[1024];
        int n = 0;
        for (int i = 0; l && i < l->count && n < 1024; i++) if (l->children[i]->type == TAG_STRING) v[n++] = l->children[i]->str;
        if (n > 0) {
            const char *ord[1024];
            sb_java_order(v, n, ord);
            say_tr(s, SECT "2", "commands.scoreboard.players.tag.list", 1, name);
            size_t len = 1;
            for (int i = 0; i < n; i++) len += strlen(ord[i]) + 5;
            char *out = xmalloc(len);
            join_nice(out, len, ord, n);
            say_raw(s, out);
            free(out);
        }
        set_stat(s, ST_QUERY, n);
        return;
    }
    if (argc < 5) xusage(x, "commands.scoreboard.players.tag.usage");
    const char *tag = argv[4];
    if (argc > 5) sb_check_tag(x, e, argc, argv, 5, "commands.scoreboard.players.tag.tagMismatch", "commands.scoreboard.players.tag.tagError", name);
    if (!strcmp(mode, "add")) {
        if (!ent_tag_add(e, tag)) xfail(x, "commands.scoreboard.players.tag.tooMany", 1, "1024");
        notify(x, 0, "commands.scoreboard.players.tag.success.add", 1, tag);
    } else if (!strcmp(mode, "remove")) {
        if (!ent_tag_remove(e, tag)) xfail(x, "commands.scoreboard.players.tag.notFound", 1, tag);
        notify(x, 0, "commands.scoreboard.players.tag.success.remove", 1, tag);
    } else xusage(x, "commands.scoreboard.players.tag.usage");
}

static void sb_teams_cmd(X *x, int argc, char **argv) {
    Sender *s = x->s;
    if (argc == 1) xusage(x, "commands.scoreboard.teams.usage");
    const char *sub = argv[1];
    if (str_ieq(sub, "list")) {
        if (argc > 3) xusage(x, "commands.scoreboard.teams.list.usage");
        if (argc > 2) {
            SbTeam *t = sb_team_arg(x, argv[2]);
            set_stat(s, ST_QUERY, t->member_count);
            if (t->member_count == 0) xfail(x, "commands.scoreboard.teams.list.player.empty", 1, t->name);
            say_tr(s, SECT "2", "commands.scoreboard.teams.list.player.count", 2, S_int(t->member_count), t->name);
            const char **m = xmalloc(sizeof(char *) * (size_t)t->member_count);
            int n = sb_team_members(t, m, t->member_count);
            size_t len = 1;
            for (int i = 0; i < n; i++) len += strlen(m[i]) + 5;
            char *out = xmalloc(len);
            join_nice(out, len, m, n);
            say_raw(s, out);
            free(out);
            free(m);
        } else {
            SbTeam *teams[512];
            int n = sb_teams(teams, 512);
            set_stat(s, ST_QUERY, n);
            if (n == 0) xfail(x, "commands.scoreboard.teams.list.empty", 0);
            say_tr(s, SECT "2", "commands.scoreboard.teams.list.count", 1, S_int(n));
            for (int i = 0; i < n; i++)
                say_tr(s, "", "commands.scoreboard.teams.list.entry", 3, teams[i]->name, teams[i]->display, S_int(teams[i]->member_count));
        }
        return;
    }
    if (str_ieq(sub, "add")) {
        if (argc < 3) xusage(x, "commands.scoreboard.teams.add.usage");
        const char *name = argv[2];
        if (sb_team(name)) xfail(x, "commands.scoreboard.teams.add.alreadyExists", 1, name);
        if (java_len(name) > 16) xfail(x, "commands.scoreboard.teams.add.tooLong", 2, name, "16");
        if (!name[0]) xusage(x, "commands.scoreboard.teams.add.usage");
        char *display = argc > 3 ? arg_text(x, argc, argv, 3) : NULL;
        if (display && java_len(display) > 32) {
            char d[320];
            snprintf(d, sizeof d, "%s", display);
            free(display);
            xfail(x, "commands.scoreboard.teams.add.displayTooLong", 2, d, "32");
        }
        SbTeam *t = sb_create_team(name);
        if (t && display && display[0]) { free(t->display); t->display = xstrdup(display); sb_team_changed(t); }
        free(display);
        notify(x, 0, "commands.scoreboard.teams.add.success", 1, name);
        return;
    }
    if (str_ieq(sub, "remove")) {
        if (argc != 3) xusage(x, "commands.scoreboard.teams.remove.usage");
        SbTeam *t = sb_team_arg(x, argv[2]);
        char name[80];
        snprintf(name, sizeof name, "%s", t->name);
        sb_remove_team(t);
        notify(x, 0, "commands.scoreboard.teams.remove.success", 1, name);
        return;
    }
    if (str_ieq(sub, "empty")) {
        if (argc != 3) xusage(x, "commands.scoreboard.teams.empty.usage");
        SbTeam *t = sb_team_arg(x, argv[2]);
        int n = t->member_count;
        set_stat(s, ST_ENTITIES, n);
        if (n == 0) xfail(x, "commands.scoreboard.teams.empty.alreadyEmpty", 1, t->name);
        const char **m = xmalloc(sizeof(char *) * (size_t)n);
        char **copy = xmalloc(sizeof(char *) * (size_t)n);
        sb_team_members(t, m, n);
        for (int i = 0; i < n; i++) copy[i] = xstrdup(m[i]);
        for (int i = 0; i < n; i++) { sb_leave_team(copy[i], t); free(copy[i]); }
        free(copy);
        free(m);
        notify(x, 0, "commands.scoreboard.teams.empty.success", 2, S_int(n), t->name);
        return;
    }
    int join = str_ieq(sub, "join"), leave = str_ieq(sub, "leave");
    if (join || leave) {
        if (join && argc < 4 && (argc != 3 || !s->is_player)) xusage(x, "commands.scoreboard.teams.join.usage");
        if (leave && argc < 3 && !s->is_player) xusage(x, "commands.scoreboard.teams.leave.usage");
        const char *team = join ? argv[2] : NULL;
        int n = join ? 3 : 2;
        NameSet *ok = xcalloc(1, sizeof *ok), *bad = xcalloc(1, sizeof *bad);
        char **owned = xmalloc(sizeof(char *) * MAX_SEL);
        int nowned = 0;
        Entity **l = xmalloc(sizeof(Entity *) * MAX_SEL);
        volatile int failed = 0;
        X y;
        y.s = x->s; y.cmd = x->cmd; y.internal = 0; y.usage = 0;
        if (setjmp(y.jb)) failed = 1;
        else {
            if (s->is_player && n == argc) {
                const char *me = s->entity ? ent_name(s->entity) : player_name();
                int r = join ? sb_join_team(me, team) : sb_leave_teams(me);
                if (r < 0) xinternal(&y);
                nameset_add(r > 0 ? ok : bad, me);
            } else {
                while (n < argc) {
                    const char *a = argv[n++];
                    if (is_selector(a)) {
                        int k = get_entity_list(&y, a, l, MAX_SEL);
                        for (int i = 0; i < k; i++) {
                            const char *nm = get_entity_name(&y, ent_uuid(l[i]));
                            owned[nowned] = xstrdup(nm);
                            nm = owned[nowned++];
                            int r = join ? sb_join_team(nm, team) : sb_leave_teams(nm);
                            if (r < 0) xinternal(&y);
                            nameset_add(r > 0 ? ok : bad, nm);
                        }
                        continue;
                    }
                    const char *nm = get_entity_name(&y, a);
                    owned[nowned] = xstrdup(nm);
                    nm = owned[nowned++];
                    int r = join ? sb_join_team(nm, team) : sb_leave_teams(nm);
                    if (r < 0) xinternal(&y);
                    nameset_add(r > 0 ? ok : bad, nm);
                }
            }
        }
        char *oks = failed ? NULL : nameset_join(ok), *bads = failed ? NULL : nameset_join(bad);
        int nok = ok->n, nbad = bad->n;
        char msg_ok[1024] = "", msg_bad[1024] = "";
        if (oks) snprintf(msg_ok, sizeof msg_ok, "%s", oks);
        if (bads) snprintf(msg_bad, sizeof msg_bad, "%s", bads);
        free(oks); free(bads); free(ok); free(bad); free(l);
        for (int i = 0; i < nowned; i++) free(owned[i]);
        free(owned);
        if (failed) xrethrow(x, &y);
        if (nok > 0) {
            set_stat(s, ST_ENTITIES, nok);
            if (join) notify(x, 0, "commands.scoreboard.teams.join.success", 3, S_int(nok), team, msg_ok);
            else notify(x, 0, "commands.scoreboard.teams.leave.success", 2, S_int(nok), msg_ok);
        }
        if (nbad > 0) {
            if (join) xfail(x, "commands.scoreboard.teams.join.failure", 3, S_int(nbad), team, msg_bad);
            xfail(x, "commands.scoreboard.teams.leave.failure", 2, S_int(nbad), msg_bad);
        }
        return;
    }
    if (!str_ieq(sub, "option")) xusage(x, "commands.scoreboard.teams.usage");
    if (argc != 4 && argc != 5) xusage(x, "commands.scoreboard.teams.option.usage");
    SbTeam *t = sb_team_arg(x, argv[2]);
    char opt[64];
    snprintf(opt, sizeof opt, "%s", argv[3]);
    for (char *p = opt; *p; p++) *p = (char)tolower((unsigned char)*p);
    int is_color = str_ieq(opt, "color"), is_ff = str_ieq(opt, "friendlyfire"), is_see = str_ieq(opt, "seeFriendlyInvisibles"),
        is_tag = str_ieq(opt, "nametagVisibility"), is_death = str_ieq(opt, "deathMessageVisibility"), is_coll = str_ieq(opt, "collisionRule");
    if (!(is_color || is_ff || is_see || is_tag || is_death || is_coll)) xusage(x, "commands.scoreboard.teams.option.usage");
    /* the "Valid values" list of each option */
    const char *vals[32];
    int nv;
    if (is_color) nv = sb_valid_colors(vals);
    else if (is_ff || is_see) { vals[0] = "true"; vals[1] = "false"; nv = 2; }
    else if (is_tag || is_death) nv = sb_visibility_names(vals);
    else nv = sb_collision_names(vals);
    char valid[512];
    join_nice(valid, sizeof valid, vals, nv);
    if (argc == 4) xusage_n(x, "commands.scoreboard.teams.option.noValue", 2, opt, valid);
    const char *v = argv[4];
    if (is_color) {
        int f = sb_formatting_by_name(v);
        if (f < 0 || sb_formatting_fancy(f)) xusage_n(x, "commands.scoreboard.teams.option.noValue", 2, opt, valid);
        char code[8];
        t->color = f;
        snprintf(code, sizeof code, SECT "%c", sb_formatting_code(f));
        free(t->prefix); t->prefix = xstrdup(code);
        free(t->suffix); t->suffix = xstrdup(SECT "r");
    } else if (is_ff || is_see) {
        if (!str_ieq(v, "true") && !str_ieq(v, "false")) xusage_n(x, "commands.scoreboard.teams.option.noValue", 2, opt, valid);
        if (is_ff) t->friendly_fire = str_ieq(v, "true"); else t->see_invisibles = str_ieq(v, "true");
    } else if (is_tag || is_death) {
        int e = sb_visibility_by_name(v);
        if (e < 0) xusage_n(x, "commands.scoreboard.teams.option.noValue", 2, opt, valid);
        if (is_tag) t->nametag = e; else t->death_messages = e;
    } else {
        int e = sb_collision_by_name(v);
        if (e < 0) xusage_n(x, "commands.scoreboard.teams.option.noValue", 2, opt, valid);
        t->collision = e;
    }
    sb_team_changed(t);
    notify(x, 0, "commands.scoreboard.teams.option.success", 3, opt, t->name, v);
}

static void sb_exec(X *x, int argc, char **argv) {
    if (argc < 1) xusage(x, "commands.scoreboard.usage");
    if (str_ieq(argv[0], "objectives")) sb_objectives_cmd(x, argc, argv);
    else if (str_ieq(argv[0], "players")) sb_players_cmd(x, argc, argv);
    else if (str_ieq(argv[0], "teams")) sb_teams_cmd(x, argc, argv);
    else xusage(x, "commands.scoreboard.usage");
}

/* CommandScoreboard.isUsernameIndex */
static int sb_username_index(int argc, char **argv, int i) {
    if (argc < 1) return 0;
    if (str_ieq(argv[0], "players")) {
        if (argc > 1 && str_ieq(argv[1], "operation")) return i == 2 || i == 5;
        return i == 2;
    }
    return str_ieq(argv[0], "teams") && i == 2;
}

/* CommandScoreboard.execute: handleUserWildcards runs the command once per score holder in place of a lone "*" at a
 * username index, printing each failure in red; AffectedEntities counts the successes */
static void c_scoreboard(X *x, int argc, char **argv) {
    int w = -1;
    for (int i = 0; i < argc; i++) {
        if (!sb_username_index(argc, argv, i) || strcmp(argv[i], "*")) continue;
        if (w >= 0) xfail(x, "commands.scoreboard.noMultiWildcard", 0);
        w = i;
    }
    if (w < 0) { sb_exec(x, argc, argv); return; }
    const char **names = xmalloc(sizeof(char *) * 65536);
    int n = sb_entries(names, 65536);
    char **copy = xmalloc(sizeof(char *) * (size_t)(n ? n : 1));
    for (int i = 0; i < n; i++) copy[i] = xstrdup(names[i]);
    free(names);
    char *orig = argv[w];
    int ok = 0;
    for (int i = 0; i < n; i++) {
        argv[w] = copy[i];
        X y;
        y.s = x->s; y.cmd = x->cmd; y.internal = 0; y.usage = 0;
        if (!setjmp(y.jb)) { sb_exec(&y, argc, argv); ok++; }
        else if (y.internal) { argv[w] = orig; for (int k = 0; k < n; k++) free(copy[k]); free(copy); xrethrow(x, &y); }
        else {
            const char *a[8];
            for (int k = 0; k < y.nargs; k++) a[k] = y.args[k];
            sender_message(x->s, SECT "c", tr_args(y.key, y.nargs, a));
        }
    }
    argv[w] = orig;
    for (int i = 0; i < n; i++) free(copy[i]);
    free(copy);
    set_stat(x->s, ST_ENTITIES, ok);
    if (ok == 0) xusage(x, "commands.scoreboard.allMatchesFailed");
}

/* ---- CommandSetBlock ---- */
static void c_setblock(X *x, int argc, char **argv) {
    if (argc < 4) xusage(x, "commands.setblock.usage");
    Sender *s = x->s;
    World *w = s->w;
    set_stat(s, ST_BLOCKS, 0);
    int p[3];
    p_blockpos(x, argv, 0, 0, p);
    const Block *b = p_block(x, argv[3]);
    BState st = argc >= 5 ? p_state(x, b, argv[4]) : b->default_state;
    if (!block_loaded(w, p[0], p[1], p[2])) xfail(x, "commands.setblock.outOfWorld", 0);
    st = stored_form(st);
    Nbt *tag = NULL;
    if (argc >= 7 && block_has_te(b)) {
        char *t = build_string(argc, argv, 6);
        char err[256];
        tag = commands_parse_snbt(t, err, sizeof err);
        free(t);
        if (!tag) xfail(x, "commands.setblock.tagError", 1, err);
    }
    if (argc >= 6) {
        if (!strcmp(argv[5], "destroy")) {
            world_destroy_block(w, p[0], p[1], p[2], 1);
            if (b->id == 0) { nbt_free(tag); notify(x, 0, "commands.setblock.success", 0); return; }
        } else if (!strcmp(argv[5], "keep") && !world_is_air(w, p[0], p[1], p[2])) {
            nbt_free(tag);
            xfail(x, "commands.setblock.noChange", 0);
        }
    }
    clear_inventory(w, p[0], p[1], p[2]);
    if (!world_set_state(w, p[0], p[1], p[2], st, 2)) { nbt_free(tag); xfail(x, "commands.setblock.noChange", 0); }
    if (tag) {
        Nbt *te = cmd_tile(w, p[0], p[1], p[2]);
        if (te) tile_read_nbt(w, te, tag, p[0], p[1], p[2]);
        nbt_free(tag);
    }
    world_notify_neighbors(w, p[0], p[1], p[2], bs_block(st), 0);
    set_stat(s, ST_BLOCKS, 1);
    notify(x, 0, "commands.setblock.success", 0);
}

/* ---- CommandSetSpawnpoint / CommandSetDefaultSpawnpoint ---- */
static void entity_blockpos(const Entity *e, int out[3]) {   /* Entity.getPosition (EntityPlayerMP: posY + 0.5) */
    out[0] = floor_i(e->posX);
    out[1] = floor_i(e->posY + (is_player(e) ? 0.5 : 0.0));
    out[2] = floor_i(e->posZ);
}
static void c_spawnpoint(X *x, int argc, char **argv) {
    if (argc > 1 && argc < 4) xusage(x, "commands.spawnpoint.usage");
    Player *p = argc > 0 ? get_player(x, argv[0]) : sender_player(x);
    int pos[3];
    if (argc > 3) p_blockpos(x, argv, 1, 1, pos);
    else entity_blockpos(&p->e, pos);
    if (mods_event_player_set_spawn(&p->e, pos[0], pos[1], pos[2], 1, 0)) {   /* setSpawnPoint: PlayerSetSpawnEvent */
        p->spawn_x = pos[0]; p->spawn_y = pos[1]; p->spawn_z = pos[2];
        p->spawn_forced = 1;
        p->has_spawn = 1;
    }
    notify(x, 0, "commands.spawnpoint.success", 4, ent_name(&p->e), S_int(pos[0]), S_int(pos[1]), S_int(pos[2]));
}
static void c_setworldspawn(X *x, int argc, char **argv) {
    int pos[3];
    if (argc == 0) entity_blockpos(&sender_player(x)->e, pos);
    else if (argc == 3) p_blockpos(x, argv, 0, 1, pos);
    else xusage(x, "commands.setworldspawn.usage");
    WorldInfo *in = &x->s->w->info;
    in->spawn_x = pos[0]; in->spawn_y = pos[1]; in->spawn_z = pos[2];
    notify(x, 0, "commands.setworldspawn.success", 3, S_int(pos[0]), S_int(pos[1]), S_int(pos[2]));
}

/* ---- CommandShowSeed ---- */
static void c_seed(X *x, int argc, char **argv) {
    say_tr(x->s, "", "commands.seed.success", 1, S_int(x->s->w->info.seed));
}

/* ---- CommandSpreadPlayers ---- */
typedef struct { double x, z; } SPos;
static double sp_dist(SPos a, SPos b) { double dx = a.x - b.x, dz = a.z - b.z; return sqrt(dx * dx + dz * dz); }
static void sp_randomize(SPos *p, JRandom *r, double x0, double z0, double x1, double z1) {
    p->x = x0 >= x1 ? x0 : jr_next_double(r) * (x1 - x0) + x0;
    p->z = z0 >= z1 ? z0 : jr_next_double(r) * (z1 - z0) + z0;
}
static int sp_clamp(SPos *p, double x0, double z0, double x1, double z1) {
    int c = 0;
    if (p->x < x0) { p->x = x0; c = 1; } else if (p->x > x1) { p->x = x1; c = 1; }
    if (p->z < z0) { p->z = z0; c = 1; } else if (p->z > z1) { p->z = z1; c = 1; }
    return c;
}
static int sp_top(World *w, SPos p, const Material **mat) {
    int bx = floor_i(p.x), bz = floor_i(p.z);
    for (int y = 255; y >= 0; y--) {
        const Material *m = blk_material(world_get_state(w, bx, y, bz));
        if (m == &MAT_AIR) continue;
        if (mat) *mat = m;
        return y + 1;
    }
    return 257;
}
static void c_spreadplayers(X *x, int argc, char **argv) {
    if (argc < 6) xusage(x, "commands.spreadplayers.usage");
    Sender *s = x->s;
    int i = 0;
    double cx = p_rel(x, s->bx, argv[i++], 1), cz = p_rel(x, s->bz, argv[i++], 1);
    double dist = p_dbl_b(x, argv[i++], 0.0, DBL_MAX);
    double range = p_dbl_b(x, argv[i++], dist + 1.0, DBL_MAX);
    int teams = p_bool(x, argv[i++]);
    Entity **list = xmalloc(sizeof(Entity *) * MAX_SEL);
    int n = 0;
    while (i < argc) {
        const char *a = argv[i++];
        if (is_selector(a)) {
            int k = sel_match(x, a, CLS_ENTITY, list + n, MAX_SEL - n);
            if (k <= 0) { free(list); xfail(x, "commands.generic.selector.notFound", 1, a); }
            n += k;
        } else {
            Entity *e = player_by_name(s, a);
            if (!e) { free(list); xfail(x, "commands.generic.player.notFound", 1, a); }
            if (n < MAX_SEL) list[n++] = e;
        }
    }
    set_stat(s, ST_ENTITIES, n);
    if (n == 0) { free(list); xfail(x, "commands.spreadplayers.noop", 0); }
    say_tr(s, "", teams ? "commands.spreadplayers.spreading.teams" : "commands.spreadplayers.spreading.players", 5,
           S_int(n), S_dbl(range), S_dbl(cx), S_dbl(cz), S_dbl(dist));
    World *w = list[0]->world ? list[0]->world : s->w;
    JRandom rnd;
    jr_seed(&rnd, (int64_t)time(NULL) * 1103515245LL);
    double x0 = cx - range, z0 = cz - range, x1 = cx + range, z1 = cz + range;
    /* getNumberOfTeams: the distinct teams of the players (every other entity counts as the null team); their
     * positions are handed out in order of first appearance (setPlayerPositions) */
    const SbTeam **team_of = xmalloc(sizeof(SbTeam *) * (size_t)n), **team_keys = xmalloc(sizeof(SbTeam *) * (size_t)n);
    int nteams = 0;
    for (int k = 0; k < n; k++) {
        team_of[k] = is_player(list[k]) ? sb_entity_team(list[k]) : NULL;
        int seen = 0;
        for (int t = 0; t < nteams && !seen; t++) seen = team_keys[t] == team_of[k];
        if (!seen) team_keys[nteams++] = team_of[k];
    }
    int np = teams ? nteams : n;
    SPos *ps = xmalloc(sizeof(SPos) * (size_t)np);
    for (int k = 0; k < np; k++) sp_randomize(&ps[k], &rnd, x0, z0, x1, z1);
    /* spreadPositions */
    int it;
    int moved = 1;
    double mind = 3.4028234663852886E38;
    for (it = 0; it < 10000 && moved; it++) {
        moved = 0;
        mind = 3.4028234663852886E38;
        for (int a = 0; a < np; a++) {
            int cnt = 0;
            SPos push = {0, 0};
            for (int b = 0; b < np; b++) {
                if (a == b) continue;
                double d = sp_dist(ps[a], ps[b]);
                if (d < mind) mind = d;
                if (!(d < dist)) continue;
                cnt++;
                push.x += ps[b].x - ps[a].x;
                push.z += ps[b].z - ps[a].z;
            }
            if (cnt > 0) {
                push.x /= cnt;
                push.z /= cnt;
                float len = (float)sqrt(push.x * push.x + push.z * push.z);
                if (len > 0.0f) { push.x /= len; push.z /= len; ps[a].x -= push.x; ps[a].z -= push.z; }
                else sp_randomize(&ps[a], &rnd, x0, z0, x1, z1);
                moved = 1;
            }
            if (sp_clamp(&ps[a], x0, z0, x1, z1)) moved = 1;
        }
        if (moved) continue;
        for (int a = 0; a < np; a++) {
            const Material *m = NULL;
            int top = sp_top(w, ps[a], &m);
            int safe = top <= 256 && m && !m->liquid && m != &MAT_FIRE;
            if (safe) continue;
            sp_randomize(&ps[a], &rnd, x0, z0, x1, z1);
            moved = 1;
        }
    }
    if (it >= 10000) {
        free(ps); free(list); free(team_of); free(team_keys);
        xfail(x, teams ? "commands.spreadplayers.failure.teams" : "commands.spreadplayers.failure.players", 4,
              S_int(np), S_dbl(cx), S_dbl(cz), S_fmt("%.2f", mind));
    }
    /* setPlayerPositions */
    double sum = 0.0;
    for (int k = 0, pi = 0; k < n; k++) {
        int idx = pi;
        if (teams) { idx = 0; while (team_keys[idx] != team_of[k]) idx++; }
        else pi++;
        SPos pos = ps[idx];
        Entity *e = list[k];
        double px = (double)((float)floor_i(pos.x) + 0.5f), pz = (double)floor_i(pos.z) + 0.5;
        entity_set_location_and_angles(e, px, sp_top(w, pos, NULL), pz, e->rotationYaw, e->rotationPitch);
        server_sync_player_position(e);
        double best = DBL_MAX;
        for (int b = 0; b < np; b++) {
            if (b == idx) continue;
            double d = sp_dist(pos, ps[b]);
            if (d < best) best = d;
        }
        sum += best;
    }
    double avg = sum / n;
    notify(x, 0, teams ? "commands.spreadplayers.success.teams" : "commands.spreadplayers.success.players", 3, S_int(np), S_dbl(cx), S_dbl(cz));
    if (np > 1) say_tr(s, "", teams ? "commands.spreadplayers.info.teams" : "commands.spreadplayers.info.players", 2, S_fmt("%.2f", avg), S_int(it));
    free(ps);
    free(list);
    free(team_of);
    free(team_keys);
}

/* ---- CommandStats / CommandResultStats ---- */
static void c_stats(X *x, int argc, char **argv) {
    if (argc < 1) xusage(x, "commands.stats.usage");
    int block;
    if (!strcmp(argv[0], "entity")) block = 0;
    else if (!strcmp(argv[0], "block")) block = 1;
    else xusage(x, "commands.stats.usage");
    int n;
    if (block) { if (argc < 5) xusage(x, "commands.stats.block.usage"); n = 4; }
    else { if (argc < 3) xusage(x, "commands.stats.entity.usage"); n = 2; }
    const char *mode = argv[n++];
    if (!strcmp(mode, "set")) {
        if (argc < n + 3) xusage(x, n == 5 ? "commands.stats.block.set.usage" : "commands.stats.entity.set.usage");
    } else if (!strcmp(mode, "clear")) {
        if (argc < n + 1) xusage(x, n == 5 ? "commands.stats.block.clear.usage" : "commands.stats.entity.clear.usage");
    } else xusage(x, "commands.stats.usage");
    int type = -1;
    for (int i = 0; i < ST_COUNT; i++) if (!strcmp(STAT_NAMES[i], argv[n])) type = i;
    n++;
    if (type < 0) xfail(x, "commands.stats.failed", 0);
    World *w = x->s->w;
    Nbt *holder = NULL;
    int p[3] = {0, 0, 0};
    if (block) {
        p_blockpos(x, argv, 1, 0, p);
        Nbt *te = tile_get(w, p[0], p[1], p[2]);
        if (!te) xfail(x, "commands.stats.noCompatibleBlock", 3, S_int(p[0]), S_int(p[1]), S_int(p[2]));
        const char *id = nbt_string(te, "id", "");
        if (strcmp(id, "minecraft:command_block") && strcmp(id, "minecraft:sign"))
            xfail(x, "commands.stats.noCompatibleBlock", 3, S_int(p[0]), S_int(p[1]), S_int(p[2]));
        holder = te;
    } else {
        Entity *e = get_entity(x, argv[1], CLS_ENTITY);
        /* Entity.getCommandStats: kept in raw_nbt (player.c saves the player's) */
        if (!e->raw_nbt) e->raw_nbt = nbt_new(TAG_COMPOUND, NULL);
        holder = e->raw_nbt;
    }
    /* CommandResultStats.writeStatsToNBT layout: CommandStats{<Type>Name, <Type>Objective} */
    Nbt *cs = nbt_get(holder, "CommandStats");
    char kn[64], ko[64];
    snprintf(kn, sizeof kn, "%sName", STAT_NAMES[type]);
    snprintf(ko, sizeof ko, "%sObjective", STAT_NAMES[type]);
    if (!strcmp(mode, "set")) {
        const char *who = argv[n++], *obj = argv[n];
        if (!who[0] || !obj[0]) xfail(x, "commands.stats.failed", 0);
        if (!cs) cs = nbt_add(holder, nbt_new(TAG_COMPOUND, "CommandStats"));
        nbt_set_string(cs, kn, who);
        nbt_set_string(cs, ko, obj);
        notify(x, 0, "commands.stats.success", 3, STAT_NAMES[type], obj, who);
    } else {
        if (cs) {
            nbt_remove(cs, kn);
            nbt_remove(cs, ko);
            if (cs->count == 0) nbt_remove(holder, "CommandStats");
        }
        notify(x, 0, "commands.stats.cleared", 1, STAT_NAMES[type]);
    }
    if (block) mark_tile_dirty(w, p[0], p[2]);
}

/* ---- CommandSummon ---- */
static void c_summon(X *x, int argc, char **argv) {
    if (argc < 1) xusage(x, "commands.summon.usage");
    Sender *s = x->s;
    World *w = s->w;
    const char *name = argv[0];
    double px = s->pos.x, py = s->pos.y, pz = s->pos.z;
    int bp[3] = {s->bx, s->by, s->bz};
    if (argc >= 4) {
        px = p_rel(x, px, argv[1], 1);
        py = p_rel(x, py, argv[2], 0);
        pz = p_rel(x, pz, argv[3], 1);
        bp[0] = floor_i(px); bp[1] = floor_i(py); bp[2] = floor_i(pz);
    }
    if (!block_loaded(w, bp[0], bp[1], bp[2])) xfail(x, "commands.summon.outOfWorld", 0);
    char rl[160];
    resloc(name, rl, sizeof rl);
    if (!strcmp(rl, "minecraft:lightning_bolt")) {
        world_spawn_lightning(w, px, py, pz, 0);
        notify(x, 0, "commands.summon.success", 0);
        return;
    }
    Nbt *tag = NULL;
    if (argc >= 5) {
        char *t = build_string(argc, argv, 4);
        char err[256];
        tag = commands_parse_snbt(t, err, sizeof err);
        free(t);
        if (!tag) xfail(x, "commands.summon.tagError", 1, err);
        nbt_set_string(tag, "id", name);                 /* a tag given (even {}): no onInitialSpawn */
    }
    /* CommandSummon: EntityList.isRegistered(new ResourceLocation(name)), which is namespace-agnostic - a mod
     * entity is in the same registry and summons the same way. Requiring "minecraft:" here meant a mod mob
     * could be registered, spawned by the game and saved, but never summoned. The exact-name test below is
     * what keeps "zombie" from reaching a type registered under some other namespace. */
    const EntityType *t = entity_type_by_name(rl);
    Entity *e = NULL;
    if (t && strcmp(t->name, "minecraft:player") && !strcmp(t->name, rl)) e = entity_summon_command(w, rl, px, py, pz, tag);
    nbt_free(tag);
    if (!e) xfail(x, "commands.summon.failed", 0);
    notify(x, 0, "commands.summon.success", 0);
}

/* ---- CommandTP / CommandTeleport ---- */
/* EntityPlayerMP.connection.setPlayerLocation + the client's handlePlayerPosLook, or setLocationAndAngles */
static void teleport(Entity *e, Coord cx, Coord cy, Coord cz, Coord yaw, Coord pitch, int tp_style) {
    if (is_player(e)) {
        float f = (float)yaw.amount, f2 = (float)pitch.amount;
        if (!yaw.relative) f = (float)wrap_deg_d(f);
        if (!pitch.relative) f2 = (float)wrap_deg_d(f2);
        if (e->riding) entity_dismount(e);
        double x = tp_style ? cx.amount : cx.result, y = tp_style ? cy.amount : cy.result, z = tp_style ? cz.amount : cz.result;
        int rx = tp_style && cx.relative, ry = tp_style && cy.relative, rz = tp_style && cz.relative;
        if (rx) x += e->posX; else e->motionX = 0.0;
        if (ry) y += e->posY; else e->motionY = 0.0;
        if (rz) z += e->posZ; else e->motionZ = 0.0;
        if (pitch.relative) f2 += e->rotationPitch;
        if (yaw.relative) f += e->rotationYaw;
        x = x < -3.0E7 ? -3.0E7 : x > 3.0E7 ? 3.0E7 : x;
        z = z < -3.0E7 ? -3.0E7 : z > 3.0E7 ? 3.0E7 : z;
        f2 = clampf(f2, -90.0f, 90.0f);
        entity_set_location_and_angles(e, x, y, z, f, f2);
        e->prevRotationYaw = e->rotationYaw;
        e->prevRotationPitch = e->rotationPitch;
        e->rotationYawHead = f;
    } else {
        float f = (float)wrap_deg_d(yaw.result), f3 = clampf((float)wrap_deg_d(pitch.result), -90.0f, 90.0f);
        entity_set_location_and_angles(e, cx.result, cy.result, cz.result, f, f3);
        e->rotationYawHead = f;
    }
    if (!entity_is_living(e) || !entity_is_elytra_flying(e)) {
        e->motionY = 0.0;
        e->onGround = 1;
    }
    server_sync_player_position(e);
}
static void c_tp(X *x, int argc, char **argv) {
    if (argc < 1) xusage(x, "commands.tp.usage");
    int n = 0;
    Entity *e;
    if (argc == 2 || argc == 4 || argc == 6) { e = get_entity(x, argv[0], CLS_ENTITY); n = 1; }
    else e = &sender_player(x)->e;
    if (argc == 1 || argc == 2) {
        Entity *to = get_entity(x, argv[argc - 1], CLS_ENTITY);
        if (to->world != e->world) xfail(x, "commands.tp.notSameDimension", 0);
        if (e->riding) entity_dismount(e);
        if (is_player(e)) {
            e->motionX = e->motionY = e->motionZ = 0.0;
            entity_set_location_and_angles(e, to->posX, to->posY, to->posZ, to->rotationYaw, clampf(to->rotationPitch, -90.0f, 90.0f));
        } else entity_set_location_and_angles(e, to->posX, to->posY, to->posZ, to->rotationYaw, to->rotationPitch);
        server_sync_player_position(e);
        notify(x, 0, "commands.tp.success", 2, ent_name(e), ent_name(to));
        return;
    }
    if (argc < n + 3) xusage(x, "commands.tp.usage");
    if (!e->world) return;
    int i = n;
    Coord cx = p_coord(x, e->posX, argv[i++], 1);
    Coord cy = p_coord_b(x, e->posY, argv[i++], -4096, 4096, 0);
    Coord cz = p_coord(x, e->posZ, argv[i++], 1);
    Coord yaw = p_coord(x, e->rotationYaw, argc > i ? argv[i++] : "~", 0);
    Coord pitch = p_coord(x, e->rotationPitch, argc > i ? argv[i] : "~", 0);
    teleport(e, cx, cy, cz, yaw, pitch, 1);
    notify(x, 0, "commands.tp.success.coordinates", 4, ent_name(e), S_dbl(cx.result), S_dbl(cy.result), S_dbl(cz.result));
}
static void c_teleport(X *x, int argc, char **argv) {
    if (argc < 4) xusage(x, "commands.teleport.usage");
    Entity *e = get_entity(x, argv[0], CLS_ENTITY);
    if (!e->world) return;
    Sender *s = x->s;
    int i = 1;
    Coord cx = p_coord(x, s->pos.x, argv[i++], 1);
    Coord cy = p_coord_b(x, s->pos.y, argv[i++], -4096, 4096, 0);
    Coord cz = p_coord(x, s->pos.z, argv[i++], 1);
    Entity *rot = s->entity ? s->entity : e;
    Coord yaw = p_coord(x, argc > i ? rot->rotationYaw : e->rotationYaw, argc > i ? argv[i] : "~", 0);
    i++;
    Coord pitch = p_coord(x, argc > i ? rot->rotationPitch : e->rotationPitch, argc > i ? argv[i] : "~", 0);
    teleport(e, cx, cy, cz, yaw, pitch, 0);
    notify(x, 0, "commands.teleport.success.coordinates", 4, ent_name(e), S_dbl(cx.result), S_dbl(cy.result), S_dbl(cz.result));
}

/* ---- CommandTestFor / CommandTestForBlock ---- */
static void c_testfor(X *x, int argc, char **argv) {
    if (argc < 1) xusage(x, "commands.testfor.usage");
    Entity *e = get_entity(x, argv[0], CLS_ENTITY);
    if (argc >= 2) {
        char *t = build_string(argc, argv, 1);
        char err[256];
        Nbt *tpl = commands_parse_snbt(t, err, sizeof err);
        free(t);
        if (!tpl) xfail(x, "commands.testfor.tagError", 1, err);
        Nbt *act = entity_nbt(e);
        int ok = nbt_template_match(tpl, act);
        nbt_free(tpl);
        nbt_free(act);
        if (!ok) xfail(x, "commands.testfor.failure", 1, ent_name(e));
    }
    notify(x, 0, "commands.testfor.success", 1, ent_name(e));
}
static void c_testforblock(X *x, int argc, char **argv) {
    if (argc < 4) xusage(x, "commands.testforblock.usage");
    Sender *s = x->s;
    World *w = s->w;
    set_stat(s, ST_BLOCKS, 0);
    int p[3];
    p_blockpos(x, argv, 0, 0, p);
    const Block *b = p_block(x, argv[3]);
    if (!block_loaded(w, p[0], p[1], p[2])) xfail(x, "commands.testforblock.outOfWorld", 0);
    Nbt *tpl = NULL;
    if (argc >= 6 && block_has_te(b)) {
        char *t = build_string(argc, argv, 5);
        char err[256];
        tpl = commands_parse_snbt(t, err, sizeof err);
        free(t);
        if (!tpl) xfail(x, "commands.setblock.tagError", 1, err);
    }
    BState st = world_get_state(w, p[0], p[1], p[2]);
    const Block *cur = bs_block(st);
    if (cur != b) { nbt_free(tpl); xfail(x, "commands.testforblock.failed.tile", 5, S_int(p[0]), S_int(p[1]), S_int(p[2]), block_local_name(cur), block_local_name(b)); }
    if (argc >= 5) {
        StatePred sp;
        p_state_pred(x, b, argv[4], &sp);
        if (!state_pred_ok(&sp, st)) {
            int want;
            nbt_free(tpl);
            if (java_parse_int(argv[4], &want)) xfail(x, "commands.testforblock.failed.data", 5, S_int(p[0]), S_int(p[1]), S_int(p[2]), S_int(state_meta(st)), S_int(want));
            char sname[256];
            bs_to_string(vanilla_form(st), sname, sizeof sname);
            xfail(x, "commands.testforblock.failed.data", 5, S_int(p[0]), S_int(p[1]), S_int(p[2]), sname, argv[4]);
        }
    }
    if (tpl) {
        Nbt *te = cmd_tile(w, p[0], p[1], p[2]);   /* a mod's tile entity: its live state (a machine's items) */
        if (!te) { nbt_free(tpl); xfail(x, "commands.testforblock.failed.tileEntity", 3, S_int(p[0]), S_int(p[1]), S_int(p[2])); }
        int known;
        Nbt *full = tile_vanilla_nbt(w, te, p[0], p[1], p[2], NULL, &known);   /* [items] tileentity.writeToNBT */
        int ok = full && nbt_template_match(tpl, full);
        nbt_free(full);
        nbt_free(tpl);
        if (!ok) xfail(x, "commands.testforblock.failed.nbt", 3, S_int(p[0]), S_int(p[1]), S_int(p[2]));
    }
    set_stat(s, ST_BLOCKS, 1);
    notify(x, 0, "commands.testforblock.success", 3, S_int(p[0]), S_int(p[1]), S_int(p[2]));
}

/* ---- CommandTime ---- */
static void c_time(X *x, int argc, char **argv) {
    WorldInfo *in = &x->s->w->info;
    if (argc > 1) {
        if (!strcmp(argv[0], "set")) {
            int n = !strcmp(argv[1], "day") ? 1000 : !strcmp(argv[1], "night") ? 13000 : p_int_b(x, argv[1], 0, INT_MAX);
            in->world_time = n;
            notify(x, 0, "commands.time.set", 1, S_int(n));
            return;
        }
        if (!strcmp(argv[0], "add")) {
            int n = p_int_b(x, argv[1], 0, INT_MAX);
            in->world_time += n;
            notify(x, 0, "commands.time.added", 1, S_int(n));
            return;
        }
        if (!strcmp(argv[0], "query")) {
            int n = -1;
            if (!strcmp(argv[1], "daytime")) n = (int)(in->world_time % 24000);
            else if (!strcmp(argv[1], "day")) n = (int)(in->world_time / 24000 % INT_MAX);
            else if (!strcmp(argv[1], "gametime")) n = (int)(in->total_time % INT_MAX);
            if (n != -1 || !strcmp(argv[1], "daytime") || !strcmp(argv[1], "day") || !strcmp(argv[1], "gametime")) {
                set_stat(x->s, ST_QUERY, n);
                notify(x, 0, "commands.time.query", 1, S_int(n));
                return;
            }
        }
    }
    xusage(x, "commands.time.usage");
}

/* ---- CommandTitle ---- */
static void c_title(X *x, int argc, char **argv) {
    if (argc < 2) xusage(x, "commands.title.usage");
    if (argc < 3) {
        if (!strcmp(argv[1], "title") || !strcmp(argv[1], "subtitle") || !strcmp(argv[1], "actionbar")) xusage(x, "commands.title.usage.title");
        if (!strcmp(argv[1], "times")) xusage(x, "commands.title.usage.times");
    }
    Player *target = get_player(x, argv[0]);
    const char *t = argv[1];
    int type = str_ieq(t, "title") ? 0 : str_ieq(t, "subtitle") ? 1 : str_ieq(t, "actionbar") ? 2 : str_ieq(t, "times") ? 3
             : str_ieq(t, "clear") ? 4 : str_ieq(t, "reset") ? 5 : 0;     /* SPacketTitle.Type.byName defaults to TITLE */
    /* [items] the target's own connection gets the SPacketTitle; the HUD below is only for a world without a server */
    ServerPlayer *tsp = g_server.running ? sv_player_of(&target->e) : NULL;
    if (type == 4 || type == 5) {
        if (argc != 2) xusage(x, "commands.title.usage");
        if (tsp) sv_send_title(tsp, type, NULL, 0, 0, 0);
        else {
            /* [gui] NetHandlerPlayClient.handleTitle: RESET restarts an empty title (the subtitle stays) and puts the
             * default times back; CLEAR, handed over in single player without serialisation, has times of -1 */
            if (type == 5) { hud_display_title("", "", -1, -1, -1); hud_set_default_title_times(); }
            else hud_display_title(NULL, NULL, -1, -1, -1);
        }
        notify(x, 0, "commands.title.success", 0);
        return;
    }
    if (type == 3) {
        if (argc != 5) xusage(x, "commands.title.usage");
        int a = p_int(x, argv[2]), b = p_int(x, argv[3]), c = p_int(x, argv[4]);
        if (tsp) sv_send_title(tsp, 3, NULL, a, b, c);
        else hud_display_title(NULL, NULL, a, b, c);
        notify(x, 0, "commands.title.success", 0);
        return;
    }
    if (argc < 3) xusage(x, "commands.title.usage");
    char *json = build_string(argc, argv, 2);
    char buf[4096];
    snprintf(buf, sizeof buf, "%s", json);
    free(json);
    char *out = component_processed_json(x, component_parse(x, buf), &target->e);
    if (tsp) {
        sv_send_title(tsp, type, out, 0, 0, 0);
        free(out);
        notify(x, 0, "commands.title.success", 0);
        return;
    }
    char *text = net_text_format_json(out);
    free(out);
    if (type == 0) hud_display_title(text ? text : "", NULL, -1, -1, -1);
    else if (type == 1) hud_display_title(NULL, text ? text : "", -1, -1, -1);
    else {                                            /* setOverlayMessage(component.getUnformattedText()) */
        if (text) net_strip_formatting(text);
        hud_set_overlay_message(x->s->g, text ? text : "", 0);
    }
    free(text);
    notify(x, 0, "commands.title.success", 0);
}

/* ---- CommandToggleDownfall / CommandWeather ---- */
static void c_toggledownfall(X *x, int argc, char **argv) {
    WorldInfo *in = &x->s->w->info;
    in->raining = !in->raining;
    notify(x, 0, "commands.downfall.success", 0);
}
static void c_weather(X *x, int argc, char **argv) {
    if (argc < 1 || argc > 2) xusage(x, "commands.weather.usage");
    World *w = x->s->w;
    int n = (300 + jr_next_int_n(&g_cmd_rand, 600)) * 20;   /* (300 + new Random().nextInt(600)) * 20 */
    if (argc >= 2) n = p_int_b(x, argv[1], 1, 1000000) * 20;
    WorldInfo *in = &w->info;
    if (str_ieq(argv[0], "clear")) {
        in->clear_weather_time = n; in->rain_time = 0; in->thunder_time = 0; in->raining = 0; in->thundering = 0;
        notify(x, 0, "commands.weather.clear", 0);
    } else if (str_ieq(argv[0], "rain")) {
        in->clear_weather_time = 0; in->rain_time = n; in->thunder_time = n; in->raining = 1; in->thundering = 0;
        notify(x, 0, "commands.weather.rain", 0);
    } else if (str_ieq(argv[0], "thunder")) {
        in->clear_weather_time = 0; in->rain_time = n; in->thunder_time = n; in->raining = 1; in->thundering = 1;
        notify(x, 0, "commands.weather.thunder", 0);
    } else xusage(x, "commands.weather.usage");
}

/* ---- CommandTrigger ---- */
static void c_trigger(X *x, int argc, char **argv) {
    if (argc < 3) xusage(x, "commands.trigger.usage");
    Entity *pe = x->s->entity;                         /* the player itself, or the wrapper's / sign's entity */
    if (!is_player(pe)) xfail(x, "commands.trigger.invalidPlayer", 0);
    SbObjective *o = sb_objective(argv[0]);
    if (!o || !sb_criteria_is_trigger(o->criteria)) xfail(x, "commands.trigger.invalidObjective", 1, argv[0]);
    int v = p_int(x, argv[2]);
    const char *name = ent_name(pe);
    if (!sb_has_score(name, o)) xfail(x, "commands.trigger.invalidObjective", 1, argv[0]);
    SbScore *sc = sb_score(name, o);
    if (sc->locked) xfail(x, "commands.trigger.disabled", 1, argv[0]);
    if (!strcmp(argv[1], "set")) sb_score_set(sc, v);
    else if (!strcmp(argv[1], "add")) sb_score_add(sc, v);
    else xfail(x, "commands.trigger.invalidMode", 1, argv[1]);
    sc->locked = 1;
    if (pe->player->game_type == 1) notify(x, 0, "commands.trigger.success", 3, argv[0], argv[1], argv[2]);
}

/* ---- CommandWorldBorder: the overworld's WorldBorder (world.h), getWorldBorder(server) = worlds[0]'s. Every change
 * goes through the border's setters, so the server's listener tells the clients and the other dimensions, and
 * the next level.dat save writes it (WorldServer.saveLevel). ---- */
static WorldBorder *command_border(X *x) {
    World *ow = server_overworld();
    return world_border(ow ? ow : x->s->w);
}
static void c_worldborder(X *x, int argc, char **argv) {
    if (argc < 1) xusage(x, "commands.worldborder.usage");
    WorldBorder *b = command_border(x);
    const char *c = argv[0];
    if (!strcmp(c, "set") || !strcmp(c, "add")) {
        int add = c[0] == 'a';
        if (argc != 2 && argc != 3) xusage(x, add ? "commands.worldborder.add.usage" : "commands.worldborder.set.usage");
        /* set: from getTargetSize(); add: from getDiameter() plus getTimeUntilTarget() */
        double cur = add ? wb_diameter(b) : wb_target_size(b);
        double to = add ? cur + p_dbl_b(x, argv[1], -cur, 6.0E7 - cur) : p_dbl_b(x, argv[1], 1.0, 6.0E7);
        int64_t ms = (add ? wb_time_until_target(b) : 0) + (argc > 2 ? p_long_b(x, argv[2], 0, 9223372036854775LL) * 1000 : 0);
        if (ms > 0) {
            wb_set_transition_lerp(b, cur, to, ms);
            notify(x, 0, cur > to ? "commands.worldborder.setSlowly.shrink.success" : "commands.worldborder.setSlowly.grow.success", 3,
                   S_fmt("%.1f", to), S_fmt("%.1f", cur), S_int(ms / 1000));
        } else {
            wb_set_transition(b, to);
            notify(x, 0, "commands.worldborder.set.success", 2, S_fmt("%.1f", to), S_fmt("%.1f", cur));
        }
    } else if (!strcmp(c, "center")) {
        if (argc != 3) xusage(x, "commands.worldborder.center.usage");
        double cx = p_rel(x, x->s->bx + 0.5, argv[1], 1);
        double cz = p_rel(x, x->s->bz + 0.5, argv[2], 1);
        wb_set_center(b, cx, cz);
        notify(x, 0, "commands.worldborder.center.success", 2, S_dbl(cx), S_dbl(cz));
    } else if (!strcmp(c, "damage")) {
        if (argc < 2) xusage(x, "commands.worldborder.damage.usage");
        if (!strcmp(argv[1], "buffer")) {
            if (argc != 3) xusage(x, "commands.worldborder.damage.buffer.usage");
            double v = p_dbl_b(x, argv[2], 0.0, DBL_MAX), old = b->damage_buffer;
            wb_set_damage_buffer(b, v);
            notify(x, 0, "commands.worldborder.damage.buffer.success", 2, S_fmt("%.1f", v), S_fmt("%.1f", old));
        } else if (!strcmp(argv[1], "amount")) {
            if (argc != 3) xusage(x, "commands.worldborder.damage.amount.usage");
            double v = p_dbl_b(x, argv[2], 0.0, DBL_MAX), old = b->damage_amount;
            wb_set_damage_amount(b, v);
            notify(x, 0, "commands.worldborder.damage.amount.success", 2, S_fmt("%.2f", v), S_fmt("%.2f", old));
        }
    } else if (!strcmp(c, "warning")) {
        if (argc < 2) xusage(x, "commands.worldborder.warning.usage");
        if (!strcmp(argv[1], "time")) {
            if (argc != 3) xusage(x, "commands.worldborder.warning.time.usage");
            int v = p_int_b(x, argv[2], 0, INT_MAX), old = b->warning_time;
            wb_set_warning_time(b, v);
            notify(x, 0, "commands.worldborder.warning.time.success", 2, S_int(v), S_int(old));
        } else if (!strcmp(argv[1], "distance")) {
            if (argc != 3) xusage(x, "commands.worldborder.warning.distance.usage");
            int v = p_int_b(x, argv[2], 0, INT_MAX), old = b->warning_distance;
            wb_set_warning_distance(b, v);
            notify(x, 0, "commands.worldborder.warning.distance.success", 2, S_int(v), S_int(old));
        }
    } else if (!strcmp(c, "get")) {
        double d = wb_diameter(b);
        set_stat(x->s, ST_QUERY, floor_i(d + 0.5));
        say_tr(x->s, "", "commands.worldborder.get.success", 1, S_fmt("%.0f", d));
    } else xusage(x, "commands.worldborder.usage");
}

/* ---- CommandPublishLocalServer: IntegratedServer.shareToLAN, which opens the listening socket of the integrated
 * server (server.h) on a free port and keeps the current game mode and cheat setting ---- */
static void c_publish(X *x, int argc, char **argv) {
    Game *g = x->s->g;
    /* single player is already running an IntegratedServer, so shareToLAN has nothing to start - only a socket to
     * open (server.h).  A server that already has one reports the port it is on. */
    if (g_server.port != 0) { notify(x, 0, "commands.publish.started", 1, S_int(g_server.port)); return; }
    char err[256];
    int port = argc > 0 ? atoi(argv[0]) : 0;    /* vanilla picks a free port; a port argument is a SlopCraft extra */
    Player *sender = x->s->entity && is_player(x->s->entity) ? x->s->entity->player : (g ? g->player : NULL);
    int game_type = sender ? sender->game_type : 0;
    int cheats = x->s->w ? x->s->w->info.allow_commands : 0;
    if (server_share_to_lan(g, port, game_type, cheats, err, sizeof err) != 0) {
        notify(x, 0, "commands.publish.failed", 0);
        return;
    }
    notify(x, 0, "commands.publish.started", 1, S_int(g_server.port));
}

/* ---- CommandXP ---- */
static void add_xp_levels(Player *p, int n) {          /* EntityPlayer.addExperienceLevel */
    p->xp_level += n;
    if (p->xp_level < 0) { p->xp_level = 0; p->xp = 0.0f; p->xp_total = 0; }
    if (n > 0 && p->xp_level % 5 == 0 && (float)p->last_xp_sound < (float)p->e.ticksExisted - 100.0f) {
        float f = p->xp_level > 30 ? 1.0f : (float)p->xp_level / 30.0f;
        world_play_sound(p->e.world, NULL, p->e.posX, p->e.posY, p->e.posZ, "entity.player.levelup", SC_PLAYERS, f * 0.75f, 1.0f);
        p->last_xp_sound = p->e.ticksExisted;
    }
}
static void c_xp(X *x, int argc, char **argv) {
    if (argc <= 0) xusage(x, "commands.xp.usage");
    char s[64];
    snprintf(s, sizeof s, "%s", argv[0]);
    size_t len = strlen(s);
    int levels = len && (s[len - 1] == 'l' || s[len - 1] == 'L');
    if (levels && len > 1) s[len - 1] = 0;
    int n = p_int(x, s);
    int neg = n < 0;
    if (neg) n = (int)(0u - (unsigned)n);
    Player *p = argc > 1 ? get_player(x, argv[1]) : sender_player(x);
    if (levels) {
        set_stat(x->s, ST_QUERY, p->xp_level);
        if (neg) { add_xp_levels(p, -n); notify(x, 0, "commands.xp.success.negative.levels", 2, S_int(n), ent_name(&p->e)); }
        else { add_xp_levels(p, n); notify(x, 0, "commands.xp.success.levels", 2, S_int(n), ent_name(&p->e)); }
    } else {
        set_stat(x->s, ST_QUERY, p->xp_total);
        if (neg) xfail(x, "commands.xp.failure.widthdrawXp", 0);
        player_add_experience(p, n);
        notify(x, 0, "commands.xp.success", 2, S_int(n), ent_name(&p->e));
    }
}

/* ================================================================== 7. tab completion (getTabCompletions) */

typedef struct Comp {
    char (*out)[64];
    int max, n;
    const char *last;                /* the word being completed */
    Sender *s;
    int has_target, tx, ty, tz;      /* the block the player looks at (MinecraftServer.getTabCompletions targetPos) */
} Comp;

/* CommandBase.doesStringStartWith(prefix, s) */
static int starts_ci(const char *prefix, const char *s) {
    for (; *prefix; prefix++, s++) if (!*s || tolower((unsigned char)*prefix) != tolower((unsigned char)*s)) return 0;
    return 1;
}
static void comp_put(Comp *c, const char *s) {
    if (c->n >= c->max) return;
    for (int i = 0; i < c->n; i++) if (!strcmp(c->out[i], s)) return;
    snprintf(c->out[c->n++], 64, "%s", s);
}
/* getListOfStringsMatchingLastWord; rl = the collection holds ResourceLocations (path fallback) */
static void comp_match(Comp *c, const char *const *list, int n, int rl) {
    int before = c->n;
    for (int i = 0; i < n; i++) if (starts_ci(c->last, list[i])) comp_put(c, list[i]);
    if (c->n == before && rl)
        for (int i = 0; i < n; i++) { const char *col = strchr(list[i], ':'); if (col && starts_ci(c->last, col + 1)) comp_put(c, list[i]); }
}
#define COMP(c, ...) do { static const char *const L_[] = {__VA_ARGS__}; comp_match(c, L_, (int)(sizeof L_ / sizeof L_[0]), 0); } while (0)

typedef struct { char **v; int n; } StrList;
static void sl_add(StrList *l, const char *s) { l->v = xrealloc(l->v, sizeof(char *) * (size_t)(l->n + 1)); l->v[l->n++] = xstrdup(s); }
static void sl_done(Comp *c, StrList *l, int rl) {
    comp_match(c, (const char *const *)l->v, l->n, rl);
    for (int i = 0; i < l->n; i++) free(l->v[i]);
    free(l->v);
}
/* getListOfStringsMatchingLastWord(args, server.getOnlinePlayerNames()): every player on the server, not only
 * the local session's own name. */
static void comp_players(Comp *c) {
    if (g_server.running && g_server.player_count > 0) {
        const char *names[64];
        int n = g_server.player_count > 64 ? 64 : g_server.player_count;
        for (int i = 0; i < n; i++) names[i] = g_server.players[i]->name;
        comp_match(c, names, n, 0);
        return;
    }
    const char *n = player_name();
    comp_match(c, &n, 1, 0);
}
/* getListOfStringsMatchingLastWord over a HashMap / HashSet key set whose keys were put in list order: String keys, or
 * ResourceLocations (rl: their hashCode, and the path fallback of getListOfStringsMatchingLastWord) */
static void comp_match_hashed(Comp *c, const char *const *list, int n, int rl) {
    if (n <= 0) return;
    int32_t *h = xmalloc(sizeof(int32_t) * (size_t)n);
    int *idx = xmalloc(sizeof(int) * (size_t)n);
    const char **ord = xmalloc(sizeof(char *) * (size_t)n);
    for (int i = 0; i < n; i++) h[i] = rl ? sb_rl_hash(list[i]) : sb_java_hash(list[i]);
    sb_java_order_hashes(h, n, idx);
    for (int i = 0; i < n; i++) ord[i] = list[idx[i]];
    comp_match(c, ord, n, rl);
    free(ord); free(idx); free(h);
}
static void sl_done_hashed(Comp *c, StrList *l, int rl) {
    comp_match_hashed(c, (const char *const *)l->v, l->n, rl);
    for (int i = 0; i < l->n; i++) free(l->v[i]);
    free(l->v);
}
static void comp_items(Comp *c) {
    StrList l = {0};
    char b[96];
    sl_add(&l, "minecraft:air");
    for (int id = 1; id < ITEM_ID_LIMIT; id++) { const Item *it = item_by_id(id); if (it && it->name) { snprintf(b, sizeof b, strchr(it->name, ':') ? "%s" : "minecraft:%s", it->name); sl_add(&l, b); } }
    sl_done(c, &l, 1);
}
static void comp_blocks(Comp *c) {
    StrList l = {0};
    char b[96];
    for (int id = 0; id < BLOCK_COUNT_MAX; id++) if (BLOCKS[id]) { snprintf(b, sizeof b, strchr(BLOCKS[id]->name, ':') ? "%s" : "minecraft:%s", BLOCKS[id]->name); sl_add(&l, b); }
    sl_done(c, &l, 1);
}
static void comp_entities(Comp *c) {
    StrList l = {0};
    for (int i = 0; i < entity_type_count(); i++) {
        const EntityType *t = entity_type_at(i);
        if (t && t->name && !(t->flags & ETF_UNKNOWN) && strcmp(t->name, "minecraft:player")) sl_add(&l, t->name);
    }
    sl_add(&l, "minecraft:lightning_bolt");
    sl_done_hashed(c, &l, 1);                     /* EntityList.KNOWN_TYPES is a HashSet<ResourceLocation> */
}
static const char *const POTION_RL[] = {"minecraft:speed", "minecraft:slowness", "minecraft:haste", "minecraft:mining_fatigue",
    "minecraft:strength", "minecraft:instant_health", "minecraft:instant_damage", "minecraft:jump_boost", "minecraft:nausea",
    "minecraft:regeneration", "minecraft:resistance", "minecraft:fire_resistance", "minecraft:water_breathing",
    "minecraft:invisibility", "minecraft:blindness", "minecraft:night_vision", "minecraft:hunger", "minecraft:weakness",
    "minecraft:poison", "minecraft:wither", "minecraft:health_boost", "minecraft:absorption", "minecraft:saturation",
    "minecraft:glowing", "minecraft:levitation", "minecraft:luck", "minecraft:unluck"};
static void comp_coord(Comp *c, int argc, int index) {       /* getTabCompletionCoordinate */
    if (!c->has_target) { comp_put(c, "~"); return; }
    int k = argc - 1 - index;
    int v = k == 0 ? c->tx : k == 1 ? c->ty : k == 2 ? c->tz : INT_MIN;
    if (v != INT_MIN) comp_put(c, S_int(v));
}
static void comp_coord_xz(Comp *c, int argc, int index) {
    if (!c->has_target) { comp_put(c, "~"); return; }
    int k = argc - 1 - index;
    if (k == 0) comp_put(c, S_int(c->tx));
    else if (k == 1) comp_put(c, S_int(c->tz));
}

static void t_advancement(Comp *c, int argc, char **a) {
    if (argc == 1) { COMP(c, "grant", "revoke", "test"); return; }
    advancements_init();
    int action = !strcmp(a[0], "grant") || !strcmp(a[0], "revoke");
    if (action) {
        if (argc == 2) { comp_players(c); return; }
        if (argc == 3) { COMP(c, "only", "through", "from", "until", "everything"); return; }
        int mode = -1;
        for (int i = 0; i < 5; i++) if (!strcmp(ADV_MODES[i].name, a[2])) mode = i;
        if (mode >= 0 && mode != 4) {
            if (argc == 4) { StrList l = {0}; for (int i = 0; i < adv_count(); i++) sl_add(&l, adv_at(i)->id); sl_done_hashed(c, &l, 1); return; }
            char rl[160];
            resloc(a[3], rl, sizeof rl);
            Advancement *ad = adv_get(rl);
            if (argc == 5 && mode == 0 && ad) { StrList l = {0}; for (int i = 0; i < ad->criteria_count; i++) sl_add(&l, ad->criteria[i].name); sl_done(c, &l, 0); return; }
        }
    }
    if (!strcmp(a[0], "test")) {
        if (argc == 2) { comp_players(c); return; }
        if (argc == 3) { StrList l = {0}; for (int i = 0; i < adv_count(); i++) sl_add(&l, adv_at(i)->id); sl_done_hashed(c, &l, 1); return; }
        char rl[160];
        resloc(a[2], rl, sizeof rl);
        Advancement *ad = argc == 4 ? adv_get(rl) : NULL;
        if (ad) { StrList l = {0}; for (int i = 0; i < ad->criteria_count; i++) sl_add(&l, ad->criteria[i].name); sl_done(c, &l, 0); }
    }
}
static void t_players1(Comp *c, int argc, char **a) { if (argc == 1) comp_players(c); }
static void t_players2(Comp *c, int argc, char **a) { if (argc == 2) comp_players(c); }
static void t_players12(Comp *c, int argc, char **a) { if (argc == 1 || argc == 2) comp_players(c); }
static void t_players_any(Comp *c, int argc, char **a) { comp_players(c); }
static void t_players_any1(Comp *c, int argc, char **a) { if (argc >= 1) comp_players(c); }
static void t_coords0(Comp *c, int argc, char **a) { if (argc > 0 && argc <= 3) comp_coord(c, argc, 0); }
static void t_blockdata(Comp *c, int argc, char **a) { t_coords0(c, argc, a); }
static void t_clear(Comp *c, int argc, char **a) { if (argc == 1) comp_players(c); else if (argc == 2) comp_items(c); }
static void t_clone(Comp *c, int argc, char **a) {
    if (argc > 0 && argc <= 3) comp_coord(c, argc, 0);
    else if (argc > 3 && argc <= 6) comp_coord(c, argc, 3);
    else if (argc > 6 && argc <= 9) comp_coord(c, argc, 6);
    else if (argc == 10) COMP(c, "replace", "masked", "filtered");
    else if (argc == 11) COMP(c, "normal", "force", "move");
    else if (argc == 12 && !strcmp(a[9], "filtered")) comp_blocks(c);
}
static void t_testforblocks(Comp *c, int argc, char **a) {
    if (argc > 0 && argc <= 3) comp_coord(c, argc, 0);
    else if (argc > 3 && argc <= 6) comp_coord(c, argc, 3);
    else if (argc > 6 && argc <= 9) comp_coord(c, argc, 6);
    else if (argc == 10) COMP(c, "masked", "all");
}
static void t_debug(Comp *c, int argc, char **a) { if (argc == 1) COMP(c, "start", "stop"); }
static void t_gamemode(Comp *c, int argc, char **a) {
    if (argc == 1) COMP(c, "survival", "creative", "adventure", "spectator");
    else if (argc == 2) comp_players(c);
}
static void t_difficulty(Comp *c, int argc, char **a) { if (argc == 1) COMP(c, "peaceful", "easy", "normal", "hard"); }
static void t_effect(Comp *c, int argc, char **a) {
    if (argc == 1) comp_players(c);
    else if (argc == 2) comp_match(c, POTION_RL, (int)(sizeof POTION_RL / sizeof POTION_RL[0]), 1);
    else if (argc == 5) COMP(c, "true", "false");
}
static void t_enchant(Comp *c, int argc, char **a) {
    if (argc == 1) comp_players(c);
    else if (argc == 2) {
        StrList l = {0};
        char b[96];
        for (int i = 0; i < ench_count(); i++) {
            const char *n = ench_registry_name(ench_id_at(i));
            snprintf(b, sizeof b, "%s%s", strchr(n, ':') ? "" : "minecraft:", n);   /* a mod's carries its namespace */
            sl_add(&l, b);
        }
        sl_done(c, &l, 1);
    }
}
static void t_execute(Comp *c, int argc, char **a) {
    if (argc == 1) comp_players(c);
    else if (argc > 1 && argc <= 4) comp_coord(c, argc, 1);
    else if (argc > 5 && argc <= 8 && !strcmp(a[4], "detect")) comp_coord(c, argc, 5);
    else if (argc == 9 && !strcmp(a[4], "detect")) comp_blocks(c);
}
static void t_fill(Comp *c, int argc, char **a) {
    if (argc > 0 && argc <= 3) comp_coord(c, argc, 0);
    else if (argc > 3 && argc <= 6) comp_coord(c, argc, 3);
    else if (argc == 7) comp_blocks(c);
    else if (argc == 9) COMP(c, "replace", "destroy", "keep", "hollow", "outline");
    else if (argc == 10 && !strcmp(a[8], "replace")) comp_blocks(c);
}
static void t_function(Comp *c, int argc, char **a) {
    if (argc == 1) {
        funcs_load(c->s->w);
        StrList l = {0};
        for (Func *f = g_funcs; f; f = f->next) sl_add(&l, f->id);
        sl_done_hashed(c, &l, 1);
    } else if (argc == 2) COMP(c, "if", "unless");
    else if (argc == 3) comp_players(c);
}
static void t_gamerule(Comp *c, int argc, char **a) {
    World *w = c->s->w;
    if (argc == 1) {
        StrList l = {0};
        for (int i = 0; i < RULE_COUNT; i++) sl_add(&l, RULES[i].name);
        Nbt *r = rules_nbt(w, 0);
        for (int i = 0; r && i < r->count; i++) if (r->children[i]->name && rule_index(r->children[i]->name) < 0) sl_add(&l, r->children[i]->name);
        for (int i = 1; i < l.n; i++)            /* TreeMap order */
            for (int j = i; j > 0 && strcmp(l.v[j - 1], l.v[j]) > 0; j--) { char *t = l.v[j]; l.v[j] = l.v[j - 1]; l.v[j - 1] = t; }
        sl_done(c, &l, 0);
    } else if (argc == 2 && rule_type(w, a[0]) == RULE_BOOL) COMP(c, "true", "false");
}
static void t_give(Comp *c, int argc, char **a) { if (argc == 1) comp_players(c); else if (argc == 2) comp_items(c); }
static void t_help(Comp *c, int argc, char **a);
static void t_locate(Comp *c, int argc, char **a) { if (argc == 1) COMP(c, "Stronghold", "Monument", "Village", "Mansion", "EndCity", "Fortress", "Temple", "Mineshaft"); }
static void t_particle(Comp *c, int argc, char **a) {
    if (argc == 1) comp_match_hashed(c, PARTICLE_NAMES, PARTICLE_COUNT, 0);
    else if (argc > 1 && argc <= 4) comp_coord(c, argc, 1);
    else if (argc == 10) COMP(c, "normal", "force");
    else if (argc == 11) comp_players(c);
}
static void comp_sounds(Comp *c) {
    const char *const *names;
    int n = sound_event_names(&names);
    comp_match(c, names, n, 1);
}
static void t_playsound(Comp *c, int argc, char **a) {
    if (argc == 1) comp_sounds(c);
    else if (argc == 2) comp_match_hashed(c, SOUND_CATEGORIES, SC_COUNT, 0);
    else if (argc == 3) comp_players(c);
    else if (argc > 3 && argc <= 6) comp_coord(c, argc, 3);
}
static void t_stopsound(Comp *c, int argc, char **a) {
    if (argc == 1) comp_players(c);
    else if (argc == 2) comp_match_hashed(c, SOUND_CATEGORIES, SC_COUNT, 0);
    else if (argc == 3) comp_sounds(c);
}
static void t_recipe(Comp *c, int argc, char **a) {
    if (argc == 1) COMP(c, "give", "take");
    else if (argc == 2) comp_players(c);
    else if (argc == 3) {
        crafting_init();
        StrList l = {0};
        char rl[160];
        for (int i = 0; i < crafting_recipe_count(); i++) { recipe_rl(i, rl, sizeof rl); sl_add(&l, rl); }
        sl_done(c, &l, 1);
    }
}
static void t_replaceitem(Comp *c, int argc, char **a) {
    if (argc == 1) { COMP(c, "entity", "block"); return; }
    int ent = !strcmp(a[0], "entity"), blk = !strcmp(a[0], "block");
    if (argc == 2 && ent) comp_players(c);
    else if (argc >= 2 && argc <= 4 && blk) comp_coord(c, argc, 1);
    else if ((argc == 3 && ent) || (argc == 5 && blk)) {
        StrList l = {0};
        char b[64];
        static const struct { const char *p; int n; } R[] = {{"slot.container.", 54}, {"slot.hotbar.", 9}, {"slot.inventory.", 27},
                                                             {"slot.enderchest.", 27}, {"slot.villager.", 8}, {"slot.horse.", 15}};
        for (int r = 0; r < 6; r++) for (int i = 0; i < R[r].n; i++) { snprintf(b, sizeof b, "%s%d", R[r].p, i); sl_add(&l, b); }
        static const char *const F[] = {"slot.weapon", "slot.weapon.mainhand", "slot.weapon.offhand", "slot.armor.head", "slot.armor.chest",
                                        "slot.armor.legs", "slot.armor.feet", "slot.horse.saddle", "slot.horse.armor", "slot.horse.chest"};
        for (int i = 0; i < 10; i++) sl_add(&l, F[i]);
        sl_done_hashed(c, &l, 0);
    } else if ((argc == 4 && ent) || (argc == 6 && blk)) comp_items(c);
}
static void t_setblock(Comp *c, int argc, char **a) {
    if (argc > 0 && argc <= 3) comp_coord(c, argc, 0);
    else if (argc == 4) comp_blocks(c);
    else if (argc == 6) COMP(c, "replace", "destroy", "keep");
}
static void t_spawnpoint(Comp *c, int argc, char **a) {
    if (argc == 1) comp_players(c);
    else if (argc > 1 && argc <= 4) comp_coord(c, argc, 1);
}
static void t_spreadplayers(Comp *c, int argc, char **a) { if (argc >= 1 && argc <= 2) comp_coord_xz(c, argc, 0); }
static void t_stats(Comp *c, int argc, char **a) {
    if (argc == 1) { COMP(c, "entity", "block"); return; }
    int ent = !strcmp(a[0], "entity"), blk = !strcmp(a[0], "block");
    if (argc == 2 && ent) comp_players(c);
    else if (argc >= 2 && argc <= 4 && blk) comp_coord(c, argc, 1);
    else if ((argc == 3 && ent) || (argc == 5 && blk)) COMP(c, "set", "clear");
    else if ((argc == 4 && ent) || (argc == 6 && blk)) comp_match(c, STAT_NAMES, ST_COUNT, 0);
}
static void t_summon(Comp *c, int argc, char **a) {
    if (argc == 1) comp_entities(c);
    else if (argc > 1 && argc <= 4) comp_coord(c, argc, 1);
}
static void t_teleport(Comp *c, int argc, char **a) {
    if (argc == 1) comp_players(c);
    else if (argc > 1 && argc <= 4) comp_coord(c, argc, 1);
}
static void t_testforblock(Comp *c, int argc, char **a) {
    if (argc > 0 && argc <= 3) comp_coord(c, argc, 0);
    else if (argc == 4) comp_blocks(c);
}
static void t_time(Comp *c, int argc, char **a) {
    if (argc == 1) COMP(c, "set", "add", "query");
    else if (argc == 2 && !strcmp(a[0], "set")) COMP(c, "day", "night");
    else if (argc == 2 && !strcmp(a[0], "query")) COMP(c, "daytime", "gametime", "day");
}
static void t_title(Comp *c, int argc, char **a) {
    if (argc == 1) comp_players(c);
    else if (argc == 2) COMP(c, "title", "subtitle", "actionbar", "times", "clear", "reset");
}
static void t_trigger(Comp *c, int argc, char **a) { if (argc == 2) COMP(c, "add", "set"); }
/* CommandScoreboard.getTabCompletions */
static void comp_objectives(Comp *c, int writable, int triggers) {        /* getObjectiveNames / getTriggerNames */
    SbObjective *o[512];
    const char *names[512];
    int n = sb_objectives(o, 512), k = 0;
    for (int i = 0; i < n; i++) {
        if (writable && sb_criteria_read_only(o[i]->criteria)) continue;
        if (triggers && !sb_criteria_is_trigger(o[i]->criteria)) continue;
        names[k++] = o[i]->name;
    }
    comp_match(c, names, k, 0);
}
static void comp_holders(Comp *c) {                                       /* getScoreboard().getObjectiveNames() */
    const char **names = xmalloc(sizeof(char *) * 65536);
    int n = sb_entries(names, 65536);
    comp_match(c, names, n, 0);
    free(names);
}
static void comp_teams(Comp *c) {                                         /* getTeamNames() */
    SbTeam *t[512];
    const char *names[512];
    int n = sb_teams(t, 512);
    for (int i = 0; i < n; i++) names[i] = t[i]->name;
    comp_match(c, names, n, 0);
}
static void t_scoreboard(Comp *c, int argc, char **a) {
    if (argc == 1) { COMP(c, "objectives", "players", "teams"); return; }
    if (str_ieq(a[0], "objectives")) {
        if (argc == 2) { COMP(c, "list", "add", "remove", "setdisplay"); return; }
        if (str_ieq(a[1], "add")) {
            if (argc == 4) { const char **names; int n = sb_criteria_names(&names); comp_match(c, names, n, 0); }
        } else if (str_ieq(a[1], "remove")) {
            if (argc == 3) comp_objectives(c, 0, 0);
        } else if (str_ieq(a[1], "setdisplay")) {
            if (argc == 3) { const char *slots[SB_SLOTS]; int n = sb_slot_names(slots); comp_match(c, slots, n, 0); }
            else if (argc == 4) comp_objectives(c, 0, 0);
        }
    } else if (str_ieq(a[0], "players")) {
        if (argc == 2) { COMP(c, "set", "add", "remove", "reset", "list", "enable", "test", "operation", "tag"); return; }
        if (str_ieq(a[1], "set") || str_ieq(a[1], "add") || str_ieq(a[1], "remove") || str_ieq(a[1], "reset")) {
            if (argc == 3) comp_players(c);
            else if (argc == 4) comp_objectives(c, 1, 0);
        } else if (str_ieq(a[1], "enable")) {
            if (argc == 3) comp_players(c);
            else if (argc == 4) comp_objectives(c, 0, 1);
        } else if (str_ieq(a[1], "list") || str_ieq(a[1], "test")) {
            if (argc == 3) comp_holders(c);
            else if (argc == 4 && str_ieq(a[1], "test")) comp_objectives(c, 0, 0);
        } else if (str_ieq(a[1], "operation")) {
            if (argc == 3) comp_holders(c);
            else if (argc == 4) comp_objectives(c, 1, 0);
            else if (argc == 5) COMP(c, "+=", "-=", "*=", "/=", "%=", "=", "<", ">", "><");
            else if (argc == 6) comp_players(c);
            else if (argc == 7) comp_objectives(c, 0, 0);
        } else if (str_ieq(a[1], "tag")) {
            if (argc == 3) comp_holders(c);
            else if (argc == 4) COMP(c, "add", "remove", "list");
        }
    } else if (str_ieq(a[0], "teams")) {
        if (argc == 2) { COMP(c, "add", "remove", "join", "leave", "empty", "list", "option"); return; }
        if (str_ieq(a[1], "join")) {
            if (argc == 3) comp_teams(c);
            else if (argc >= 4) comp_players(c);
        } else if (str_ieq(a[1], "leave")) {
            comp_players(c);
        } else if (str_ieq(a[1], "empty") || str_ieq(a[1], "list") || str_ieq(a[1], "remove")) {
            if (argc == 3) comp_teams(c);
        } else if (str_ieq(a[1], "option")) {
            if (argc == 3) comp_teams(c);
            else if (argc == 4) COMP(c, "color", "friendlyfire", "seeFriendlyInvisibles", "nametagVisibility", "deathMessageVisibility", "collisionRule");
            else if (argc == 5) {
                const char *v[32];
                int n = 0;
                if (str_ieq(a[3], "color")) n = sb_valid_colors(v);
                else if (str_ieq(a[3], "nametagVisibility") || str_ieq(a[3], "deathMessageVisibility")) n = sb_visibility_names(v);
                else if (str_ieq(a[3], "collisionRule")) n = sb_collision_names(v);
                else if (str_ieq(a[3], "friendlyfire") || str_ieq(a[3], "seeFriendlyInvisibles")) { v[0] = "true"; v[1] = "false"; n = 2; }
                comp_match(c, v, n, 0);
            }
        }
    }
}
static void t_weather(Comp *c, int argc, char **a) { if (argc == 1) COMP(c, "clear", "rain", "thunder"); }
static void t_worldborder(Comp *c, int argc, char **a) {
    if (argc == 1) COMP(c, "set", "center", "damage", "warning", "add", "get");
    else if (argc == 2 && !strcmp(a[0], "damage")) COMP(c, "buffer", "amount");
    else if (argc >= 2 && argc <= 3 && !strcmp(a[0], "center")) comp_coord_xz(c, argc, 1);
    else if (argc == 2 && !strcmp(a[0], "warning")) COMP(c, "time", "distance");
}

/* ================================================================== 8. command table and CommandHandler */

typedef void (*CmdFn)(X *x, int argc, char **argv);
typedef void (*TabFn)(Comp *c, int argc, char **argv);
enum { UIDX_NONE = -1, UIDX_ENTITY_SUB = -2, UIDX_ADVANCEMENT = -3, UIDX_SCOREBOARD = -4 };
struct Cmd {
    const char *name, *alias1, *alias2;
    const char *usage;
    int level;                /* getRequiredPermissionLevel */
    CmdFn exec;
    int uidx;                 /* isUsernameIndex */
    TabFn tab;
    /* the dedicated server's own commands (server_commands.c) cannot see X, Comp or the CommandBase helpers, so
     * they are registered through commands_register_ext and run through these two instead. Never both. */
    void (*exec_ext)(void *x, int argc, char **argv);
    void (*tab_ext)(void *c, int argc, char **argv);
};

/* ServerCommandManager registration order */
static const Cmd COMMANDS[] = {
    {"time", NULL, NULL, "commands.time.usage", 2, c_time, UIDX_NONE, t_time, NULL, NULL},
    {"gamemode", NULL, NULL, "commands.gamemode.usage", 2, c_gamemode, 1, t_gamemode, NULL, NULL},
    {"difficulty", NULL, NULL, "commands.difficulty.usage", 2, c_difficulty, UIDX_NONE, t_difficulty, NULL, NULL},
    {"defaultgamemode", NULL, NULL, "commands.defaultgamemode.usage", 2, c_defaultgamemode, UIDX_NONE, t_gamemode, NULL, NULL},
    {"kill", NULL, NULL, "commands.kill.usage", 2, c_kill, 0, t_players1, NULL, NULL},
    {"toggledownfall", NULL, NULL, "commands.downfall.usage", 2, c_toggledownfall, UIDX_NONE, NULL, NULL, NULL},
    {"weather", NULL, NULL, "commands.weather.usage", 2, c_weather, UIDX_NONE, t_weather, NULL, NULL},
    {"xp", NULL, NULL, "commands.xp.usage", 2, c_xp, 1, t_players2, NULL, NULL},
    {"tp", NULL, NULL, "commands.tp.usage", 2, c_tp, 0, t_players12, NULL, NULL},
    {"teleport", NULL, NULL, "commands.teleport.usage", 2, c_teleport, 0, t_teleport, NULL, NULL},
    {"give", NULL, NULL, "commands.give.usage", 2, c_give, 0, t_give, NULL, NULL},
    {"replaceitem", NULL, NULL, "commands.replaceitem.usage", 2, c_replaceitem, UIDX_ENTITY_SUB, t_replaceitem, NULL, NULL},
    {"stats", NULL, NULL, "commands.stats.usage", 2, c_stats, UIDX_ENTITY_SUB, t_stats, NULL, NULL},
    {"effect", NULL, NULL, "commands.effect.usage", 2, c_effect, 0, t_effect, NULL, NULL},
    {"enchant", NULL, NULL, "commands.enchant.usage", 2, c_enchant, 0, t_enchant, NULL, NULL},
    {"particle", NULL, NULL, "commands.particle.usage", 2, c_particle, 10, t_particle, NULL, NULL},
    {"me", NULL, NULL, "commands.me.usage", 0, c_me, UIDX_NONE, t_players_any, NULL, NULL},
    {"seed", NULL, NULL, "commands.seed.usage", 2, c_seed, UIDX_NONE, NULL, NULL, NULL},
    {"help", "?", NULL, "commands.help.usage", 0, c_help, UIDX_NONE, t_help, NULL, NULL},
    {"debug", NULL, NULL, "commands.debug.usage", 3, c_debug, UIDX_NONE, t_debug, NULL, NULL},
    {"tell", "w", "msg", "commands.message.usage", 0, c_tell, 0, t_players_any, NULL, NULL},
    {"say", NULL, NULL, "commands.say.usage", 1, c_say, UIDX_NONE, t_players_any1, NULL, NULL},
    {"spawnpoint", NULL, NULL, "commands.spawnpoint.usage", 2, c_spawnpoint, 0, t_spawnpoint, NULL, NULL},
    {"setworldspawn", NULL, NULL, "commands.setworldspawn.usage", 2, c_setworldspawn, UIDX_NONE, t_coords0, NULL, NULL},
    {"gamerule", NULL, NULL, "commands.gamerule.usage", 2, c_gamerule, UIDX_NONE, t_gamerule, NULL, NULL},
    {"clear", NULL, NULL, "commands.clear.usage", 2, c_clear, 0, t_clear, NULL, NULL},
    {"testfor", NULL, NULL, "commands.testfor.usage", 2, c_testfor, 0, t_players1, NULL, NULL},
    {"spreadplayers", NULL, NULL, "commands.spreadplayers.usage", 2, c_spreadplayers, UIDX_NONE, t_spreadplayers, NULL, NULL},
    {"playsound", NULL, NULL, "commands.playsound.usage", 2, c_playsound, 2, t_playsound, NULL, NULL},
    {"scoreboard", NULL, NULL, "commands.scoreboard.usage", 2, c_scoreboard, UIDX_SCOREBOARD, t_scoreboard, NULL, NULL},
    {"execute", NULL, NULL, "commands.execute.usage", 2, c_execute, 0, t_execute, NULL, NULL},
    {"trigger", NULL, NULL, "commands.trigger.usage", 0, c_trigger, UIDX_NONE, t_trigger, NULL, NULL},
    {"advancement", NULL, NULL, "commands.advancement.usage", 2, c_advancement, UIDX_ADVANCEMENT, t_advancement, NULL, NULL},
    {"recipe", NULL, NULL, "commands.recipe.usage", 2, c_recipe, UIDX_NONE, t_recipe, NULL, NULL},
    {"summon", NULL, NULL, "commands.summon.usage", 2, c_summon, UIDX_NONE, t_summon, NULL, NULL},
    {"setblock", NULL, NULL, "commands.setblock.usage", 2, c_setblock, UIDX_NONE, t_setblock, NULL, NULL},
    {"fill", NULL, NULL, "commands.fill.usage", 2, c_fill, UIDX_NONE, t_fill, NULL, NULL},
    {"clone", NULL, NULL, "commands.clone.usage", 2, c_clone, UIDX_NONE, t_clone, NULL, NULL},
    {"testforblocks", NULL, NULL, "commands.compare.usage", 2, c_testforblocks, UIDX_NONE, t_testforblocks, NULL, NULL},
    {"blockdata", NULL, NULL, "commands.blockdata.usage", 2, c_blockdata, UIDX_NONE, t_blockdata, NULL, NULL},
    {"testforblock", NULL, NULL, "commands.testforblock.usage", 2, c_testforblock, UIDX_NONE, t_testforblock, NULL, NULL},
    {"tellraw", NULL, NULL, "commands.tellraw.usage", 2, c_tellraw, 0, t_players1, NULL, NULL},
    {"worldborder", NULL, NULL, "commands.worldborder.usage", 2, c_worldborder, UIDX_NONE, t_worldborder, NULL, NULL},
    {"title", NULL, NULL, "commands.title.usage", 2, c_title, 0, t_title, NULL, NULL},
    {"entitydata", NULL, NULL, "commands.entitydata.usage", 2, c_entitydata, 0, NULL, NULL, NULL},
    {"stopsound", NULL, NULL, "commands.stopsound.usage", 2, c_stopsound, 0, t_stopsound, NULL, NULL},
    {"locate", NULL, NULL, "commands.locate.usage", 2, c_locate, UIDX_NONE, t_locate, NULL, NULL},
    {"reload", NULL, NULL, "commands.reload.usage", 3, c_reload, UIDX_NONE, NULL, NULL, NULL},
    {"function", NULL, NULL, "commands.function.usage", 2, c_function, UIDX_NONE, t_function, NULL, NULL},
    {"publish", NULL, NULL, "commands.publish.usage", 4, c_publish, UIDX_NONE, NULL, NULL, NULL},   /* not a dedicated server */
};
#define COMMAND_COUNT ((int)(sizeof COMMANDS / sizeof COMMANDS[0]))

/* DedicatedServer's extra commands, registered at startup by server_main.c. A client build never registers any,
 * so single player's command set is exactly the table above. */
#define MAX_EXT_COMMANDS 24
static Cmd g_ext[MAX_EXT_COMMANDS];
static int g_ext_count;
#define ALL_COMMAND_MAX (COMMAND_COUNT + MAX_EXT_COMMANDS)

/* ServerCommandManager.getCommands' keys: every command's name and aliases, registration order */
int commands_names(const char **names, const char **alias1, const char **alias2, int max) {
    int n = 0;
    for (int i = 0; i < COMMAND_COUNT && n < max; i++, n++) {
        names[n] = COMMANDS[i].name; alias1[n] = COMMANDS[i].alias1; alias2[n] = COMMANDS[i].alias2;
    }
    for (int i = 0; i < g_ext_count && n < max; i++, n++) {
        names[n] = g_ext[i].name; alias1[n] = g_ext[i].alias1; alias2[n] = g_ext[i].alias2;
    }
    return n;
}

void commands_register_ext(const CmdExt *list, int n) {
    for (int i = 0; i < n; i++) {
        if (g_ext_count >= MAX_EXT_COMMANDS) { log_warn("commands: no room for /%s", list[i].name); return; }
        Cmd *c = &g_ext[g_ext_count++];
        memset(c, 0, sizeof *c);
        c->name = list[i].name;
        c->alias1 = list[i].alias;
        c->usage = list[i].usage;
        c->level = list[i].level;
        c->uidx = UIDX_NONE;
        c->exec_ext = list[i].exec;
        c->tab_ext = list[i].tab;
    }
}

/* CommandHandler.commandMap's registration order: the built-in table, then whatever was registered on top */
static int all_commands(const Cmd **out) {
    int n = 0;
    for (int i = 0; i < COMMAND_COUNT; i++) out[n++] = &COMMANDS[i];
    for (int i = 0; i < g_ext_count; i++) out[n++] = &g_ext[i];
    return n;
}

static const Cmd *cmd_find(const char *name) {                  /* commandMap (names and aliases, case sensitive) */
    const Cmd *all[ALL_COMMAND_MAX];
    int n = all_commands(all);
    for (int i = 0; i < n; i++) {
        const Cmd *c = all[i];
        if (!strcmp(c->name, name) || (c->alias1 && !strcmp(c->alias1, name)) || (c->alias2 && !strcmp(c->alias2, name))) return c;
    }
    return NULL;
}
static const char *cmd_usage(const Cmd *c) { return c->usage; }
static const char *cmd_name(const Cmd *c) { return c->name; }
/* ICommand.checkPermission -> EntityPlayerMP.canUseCommand(level, name) */
static int cmd_allowed(const Sender *s, const Cmd *c) {
    if (s->is_player && (!strcmp(c->name, "seed") || !strcmp(c->name, "tell") || !strcmp(c->name, "help") ||
                         !strcmp(c->name, "me") || !strcmp(c->name, "trigger"))) return 1;
    return s->perm >= c->level;
}
/* getPossibleCommands sorted by name (CommandBase.compareTo) */
static int cmd_sorted(const Sender *s, const Cmd **out) {
    const Cmd *all[ALL_COMMAND_MAX];
    int total = all_commands(all);
    int n = 0;
    for (int i = 0; i < total; i++) if (cmd_allowed(s, all[i])) out[n++] = all[i];
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && strcmp(cmd_name(out[j - 1]), cmd_name(out[j])) > 0; j--) { const Cmd *t = out[j]; out[j] = out[j - 1]; out[j - 1] = t; }
    return n;
}
/* CommandHandler.commandMap (a HashMap): each command's name, then its aliases, in registration order */
static int command_keys(const char **out, const Cmd **cmds) {
    const Cmd *all[ALL_COMMAND_MAX];
    int total = all_commands(all);
    const char *keys[ALL_COMMAND_MAX * 3];
    const Cmd *owner[ALL_COMMAND_MAX * 3];
    int n = 0;
    for (int i = 0; i < total; i++) {
        keys[n] = all[i]->name; owner[n++] = all[i];
        if (all[i]->alias1) { keys[n] = all[i]->alias1; owner[n++] = all[i]; }
        if (all[i]->alias2) { keys[n] = all[i]->alias2; owner[n++] = all[i]; }
    }
    int32_t h[ALL_COMMAND_MAX * 3];
    int idx[ALL_COMMAND_MAX * 3];
    for (int i = 0; i < n; i++) h[i] = sb_java_hash(keys[i]);
    sb_java_order_hashes(h, n, idx);
    for (int i = 0; i < n; i++) { out[i] = keys[idx[i]]; if (cmds) cmds[i] = owner[idx[i]]; }
    return n;
}
static void t_help(Comp *c, int argc, char **a) {
    if (argc != 1) return;
    const char *keys[ALL_COMMAND_MAX * 3];
    int n = command_keys(keys, NULL);
    comp_match(c, keys, n, 0);
}

static int is_username_index(const Cmd *c, int argc, char **argv, int i) {
    if (c->uidx >= 0) return i == c->uidx;
    if (c->uidx == UIDX_ENTITY_SUB) return argc > 0 && !strcmp(argv[0], "entity") && i == 1;
    if (c->uidx == UIDX_SCOREBOARD) return sb_username_index(argc, argv, i);
    if (c->uidx == UIDX_ADVANCEMENT)
        return argc > 1 && (!strcmp(argv[0], "grant") || !strcmp(argv[0], "revoke") || !strcmp(argv[0], "test")) && i == 1;
    return 0;
}

/* CommandHandler.tryExecute's red TextComponentTranslation (for a WrongUsageException "commands.generic.usage" with the
 * usage as a translation component argument); a command block keeps the component as LastOutput */
static void print_error(Sender *s, X *x) {
    const char *a[8];
    for (int i = 0; i < x->nargs; i++) a[i] = x->args[i];
    int keep = s->capture && s->feedback;
    if (x->usage) {
        char inner[640];
        snprintf(inner, sizeof inner, "%s", tr_args(x->key, x->nargs, a));
        const char *outer = tr_args("commands.generic.usage", 1, (const char *const[]){inner});
        TC *c = NULL;
        if (keep) {
            c = tc_message(SECT "c", NULL, "commands.generic.usage", 0, NULL);
            c->nargs = 1;
            c->args = xcalloc(1, sizeof(TCArg));
            c->args[0].c = tc_message("", NULL, x->key, x->nargs, a);
        }
        sender_message_tc(s, SECT "c", outer, c);
    } else {
        const char *t = tr_args(x->key, x->nargs, a);
        sender_message_tc(s, SECT "c", t, keep ? tc_message(SECT "c", NULL, x->key, x->nargs, a) : NULL);
    }
}

/* CommandHandler.tryExecute */
static int try_exec(Sender *s, const Cmd *c, int argc, char **argv) {
    X x;
    x.s = s;
    x.cmd = c;
    x.internal = 0;
    x.usage = 0;
    if (setjmp(x.jb)) { print_error(s, &x); return 0; }
    if (c->exec_ext) c->exec_ext(&x, argc, argv);
    else c->exec(&x, argc, argv);
    return 1;
}

/* ---- the ABI server_commands.c runs through (see struct Cmd) ---- */
void cmdx_fail(void *xp, const char *key, int n, ...) {
    va_list ap;
    va_start(ap, n);
    xthrowv(xp, 0, key, n, ap);
    /* not reached: xthrowv longjmps */
}
void cmdx_usage(void *xp, const char *key) { xusage(xp, key); }
void cmdx_notify(void *xp, const char *key, int n, ...) {
    X *x = xp;
    va_list ap;
    va_start(ap, n);
    const char *a[8] = {0};
    for (int i = 0; i < n && i < 8; i++) a[i] = va_arg(ap, const char *);
    va_end(ap);
    notify(x, 0, key, n, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
}
void cmdx_say(void *xp, const char *style, const char *key, int n, ...) {
    X *x = xp;
    va_list ap;
    va_start(ap, n);
    const char *a[8] = {0};
    for (int i = 0; i < n && i < 8; i++) a[i] = va_arg(ap, const char *);
    va_end(ap);
    say_tr(x->s, style ? style : "", key, n, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
}
void cmdx_say_raw(void *xp, const char *text) { say_raw(((X *)xp)->s, text); }
Game *cmdx_game(void *xp) { return ((X *)xp)->s->g; }
World *cmdx_world(void *xp) { return ((X *)xp)->s->w; }
int cmdx_perm(void *xp) { return ((X *)xp)->s->perm; }
const char *cmdx_sender_name(void *xp) { return sender_name(((X *)xp)->s); }
void cmdx_complete(void *cp, const char *const *v, int n) { comp_match(cp, v, n, 0); }

/* String.split(" "): trailing empty strings are removed, interior ones kept */
static int java_split(char *buf, char **argv, int max) {
    int n = 0;
    char *p = buf;
    for (;;) {
        char *sp = strchr(p, ' ');
        if (n < max) argv[n++] = p;
        if (!sp) break;
        *sp = 0;
        p = sp + 1;
    }
    while (n > 1 && !argv[n - 1][0]) n--;
    return n;
}

/* CommandHandler.executeCommand */
static int run_line(Sender *s, const char *line) {
    while (*line && (unsigned char)*line <= ' ') line++;
    size_t len = strlen(line);
    while (len && (unsigned char)line[len - 1] <= ' ') len--;
    char *buf = xmalloc(len + 1);
    memcpy(buf, line, len);
    buf[len] = 0;
    char *text = buf[0] == '/' ? buf + 1 : buf;
    /* the whole line, for CommandEvent: the split below cuts text at its first space, and a Forge mod's command
     * (run by the Forge layer's handler of the event) or a Lua listener would otherwise get no arguments */
    char *whole = xstrdup(text);
    char **argv = xmalloc(sizeof(char *) * MAX_ARGS);
    int argc = java_split(text, argv, MAX_ARGS);
    const Cmd *c = cmd_find(argv[0]);
    char **args = argv + 1;
    int nargs = argc - 1;
    volatile int n = 0;
    X x;
    x.s = s;
    x.cmd = c;
    x.internal = 0;
    x.usage = 0;
    Entity **volatile list = NULL;
    if (setjmp(x.jb)) { print_error(s, &x); goto done; }
    /* CommandEvent: every command a mod may veto, its own and vanilla's */
    if (!mods_event_command(sender_name(s), whole)) goto done;
    if (!c && g_mods_command_hook) {
        int r = g_mods_command_hook(argv[0], sender_name(s), s->entity, s->w, s->perm, nargs, args, mod_command_reply, s);
        if (r >= 0) { n = r > 0; goto done; }
    }
    int uidx = -1;
    if (c) for (int i = 0; i < nargs; i++) if (is_username_index(c, nargs, args, i) && sel_multiple(&x, args[i])) { uidx = i; break; }
    if (!c) say_tr(s, SECT "c", "commands.generic.notFound", 0);
    else if (!cmd_allowed(s, c)) {
        /* The chat line is vanilla's; the log line is ours, and it exists because this message turning up with
         * nothing typed has been reported and could not be reproduced. It names the command and the sender, so
         * the next occurrence identifies its caller instead of being a mystery. */
        log_info("command \"%s\" refused: sender %s has permission %d, %s needs %d", c->name,
                 s->name ? s->name : (s->is_player ? "the player" : "?"), s->perm, c->name, c->level);
        say_tr(s, SECT "c", "commands.generic.permission", 0);
    }
    else if (uidx > -1) {
        list = xmalloc(sizeof(Entity *) * MAX_SEL);
        int k = sel_match(&x, args[uidx], CLS_ENTITY, list, MAX_SEL);
        if (k < 0) k = 0;
        set_stat(s, ST_ENTITIES, k);
        if (k == 0) xfail(&x, "commands.generic.selector.notFound", 1, args[uidx]);
        char *orig = args[uidx];
        char uuid[64];
        for (int i = 0; i < k; i++) {
            uuid_string(list[i]->uuid_most, list[i]->uuid_least, uuid, sizeof uuid);
            args[uidx] = uuid;
            if (try_exec(s, c, nargs, args)) n++;
        }
        args[uidx] = orig;
    } else {
        set_stat(s, ST_ENTITIES, 1);
        if (try_exec(s, c, nargs, args)) n++;
    }
done:
    free(list);
    free(argv);
    free(whole);
    free(buf);
    set_stat(s, ST_SUCCESS, n);
    return n;
}

/* ================================================================== 9. public API */

/* CommandBlockBaseLogic.trigger's command run: the logic is the sender ("@", permission 2) at x/y/z, with entity as
 * getCommandSenderEntity (NULL for a block). Returns the success count and writes LastOutput as a JSON text
 * component "[HH:mm:ss] message" (empty when nothing was said). */
int commands_run_logic(World *w, Entity *entity, double x, double y, double z, const char *command, char *out, int out_len) {
    Game *g = &g_game;
    /* CommandBlockBaseLogic.trigger: if (!worldIn.isRemote) - any server world, whichever one the client shows */
    if (!w || w->is_remote || !command[0]) { if (out_len > 0) out[0] = 0; return 0; }
    /* [blocks] MinecraftServer.isCommandBlockEnabled: a dedicated server's enable-command-block (the integrated
     * server's is always true); when it is off the command does not run and the success count is 0 */
    if (g_server.dedicated && !g_server.command_blocks) { if (out_len > 0) out[0] = 0; return 0; }
    char msg[512] = "";
    Sender s;
    memset(&s, 0, sizeof s);
    s.g = g;
    s.w = w;
    s.entity = entity;
    /* CommandBlockBaseLogic: getName is the CustomName ("@" by default), sendCommandFeedback the commandBlockOutput rule,
     * notifications reach it while TrackOutput is set; its CommandStats are the tile's (a cart's: the entity's) */
    Nbt *logic = entity ? minecart_command_nbt(entity) : tile_get(w, floor_i(x), floor_i(y), floor_i(z));
    static char logic_name[4][256];
    static int logic_depth;
    char *nm = logic_name[logic_depth++ & 3];
    const Nbt *cn = logic ? nbt_get(logic, "CustomName") : NULL;
    snprintf(nm, 256, "%s", cn && cn->type == TAG_STRING && cn->str ? cn->str : "@");
    s.name = nm;
    s.is_logic = 1;
    s.track_output = logic ? nbt_int(logic, "TrackOutput", 1) != 0 : 1;
    s.broadcast = rule_bool(w, "commandBlockOutput");
    s.stats_holder = entity ? NULL : logic;
    s.pos.x = x; s.pos.y = y; s.pos.z = z;
    s.bx = floor_i(x); s.by = floor_i(y); s.bz = floor_i(z);
    s.perm = 2;
    s.feedback = 1;
    s.capture = msg;
    s.capture_len = (int)sizeof msg;
    int n = run_line(&s, command[0] == '/' ? command + 1 : command);
    logic_depth--;
    sb_sync_client();
    if (out_len > 0) out[0] = 0;
    if (s.capture_tc && out_len > 32) {
        /* sendMessage: lastOutput = new TextComponentString("[HH:mm:ss] ").appendSibling(component) */
        time_t now = time(NULL);
        struct tm *tm = localtime(&now);
        char stamp[32];
        snprintf(stamp, sizeof stamp, "[%02d:%02d:%02d] ", tm ? tm->tm_hour : 0, tm ? tm->tm_min : 0, tm ? tm->tm_sec : 0);
        TC *wrap = tc_new(TK_TEXT, stamp);
        tc_append(wrap, s.capture_tc);
        s.capture_tc = NULL;
        char *json = tc_to_json(wrap);
        tc_free(wrap);
        snprintf(out, (size_t)out_len, "%s", json);
        free(json);
    }
    tc_free(s.capture_tc);
    return n;
}

/* the command block tile: its logic sits at the block centre */
static int command_block_run(World *w, int x, int y, int z, const char *command, char *out, int out_len) {
    return commands_run_logic(w, NULL, x + 0.5, y + 0.5, z + 0.5, command, out, out_len);
}

/* TileEntitySign.executeCommand's sender: the clicking player as entity, the sign's position, permission 2, and a
 * sendMessage that discards everything. */
static int sign_command_run(Entity *player, World *w, int x, int y, int z, const char *command) {
    Game *g = &g_game;
    if (!w || w->is_remote) return 0;   /* TileEntitySign.executeCommand runs on the server's world */
    Sender s;
    memset(&s, 0, sizeof s);
    s.g = g;
    s.w = w;
    s.entity = player;
    s.pos.x = x + 0.5; s.pos.y = y + 0.5; s.pos.z = z + 0.5;
    s.bx = x; s.by = y; s.bz = z;
    s.perm = 2;
    s.stats_holder = tile_get(w, x, y, z);       /* TileEntitySign.stats */
    int n = run_line(&s, command[0] == '/' ? command + 1 : command);
    sb_sync_client();
    return n;
}

extern int (*g_command_block_hook)(World *w, int x, int y, int z, const char *command, char *out, int out_len);
extern int (*g_sign_command_hook)(Entity *player, World *w, int x, int y, int z, const char *command);
extern int (*g_can_send_commands_hook)(Entity *player);   /* tileentity.c */
int server_player_can_send_commands(Entity *e);           /* server_players.c */

void commands_init(void) {
    static int done;
    if (done) return;
    done = 1;
    jr_seed(&g_cmd_rand, (int64_t)time(NULL) * 6364136223846793005LL + 1442695040888963407LL);
    g_command_block_hook = command_block_run;
    g_sign_command_hook = sign_command_run;
    g_can_send_commands_hook = server_player_can_send_commands;   /* [blocks] ItemBlock.setTileEntityNBT */
}

static void sender_for_player(Sender *s, Game *g) {
    memset(s, 0, sizeof *s);
    s->g = g;
    s->w = g->world;
    Entity *e = &g->player->e;
    s->entity = e;
    s->is_player = 1;
    s->pos.x = e->posX; s->pos.y = e->posY; s->pos.z = e->posZ;
    int bp[3];
    entity_blockpos(e, bp);
    s->bx = bp[0]; s->by = bp[1]; s->bz = bp[2];
    s->feedback = 1;
    /* PlayerList.canSendCommands on the integrated server: the owner with cheats on gets the op level 4 */
    s->perm = g->world->info.allow_commands ? 4 : 0;
}

int commands_execute(Game *g, const char *line) {
    if (!g || !g->world || !g->player || !line) return 0;
    commands_init();
    Sender s;
    sender_for_player(&s, g);
    g_last_success = run_line(&s, line);
    memcpy(g_last_stats, s.stats, sizeof g_last_stats);
    sb_sync_client();
    return 1;
}
/* MinecraftServer itself as an ICommandSender (DedicatedServer's console and RCON): getName() is "Server",
 * getEntityWorld() is world 0, getPosition() is BlockPos.ORIGIN and canUseCommand() is always true, so the
 * permission level is 4. Output goes to the server log instead of a chat window. */
int commands_execute_console(Game *g, const char *line) { return commands_execute_console_in(g, g ? g->world : NULL, line); }

/* the console of a server that owns its own worlds: the command runs on `w`, not on whatever the client is
 * looking at (which for an integrated server is a WorldClient). */
int commands_execute_console_in(Game *g, World *w, const char *line) {
    if (!g || !w || !line) return 0;
    commands_init();
    Sender s;
    memset(&s, 0, sizeof s);
    s.g = g;
    s.w = w;
    s.name = "Server";
    s.perm = 4;
    s.feedback = 1;
    s.is_console = 1;
    s.broadcast = 1;
    g_last_success = run_line(&s, line);
    memcpy(g_last_stats, s.stats, sizeof g_last_stats);
    sb_sync_client();
    return g_last_success;
}

/* DedicatedServer.handleRConCommand: RConConsoleSource ("Rcon", every permission, sendCommandFeedback true) runs
 * the line; what it was sent comes back in *out (malloc'd, the unformatted texts run together) */
int commands_execute_rcon(Game *g, World *w, const char *line, char **out) {
    *out = NULL;
    if (!g || !w || !line) return 0;
    commands_init();
    Buf b = {0};
    Sender s;
    memset(&s, 0, sizeof s);
    s.g = g;
    s.w = w;
    s.name = "Rcon";
    s.perm = 4;
    s.feedback = 1;
    s.broadcast = 0;
    s.rcon = &b;
    int n = run_line(&s, line[0] == '/' ? line + 1 : line);
    sb_sync_client();
    uint8_t z = 0;
    buf_push(&b, &z, 1);
    *out = (char *)b.data;
    return n;
}

/* NetHandlerPlayServer.processChatMessage's command branch: the sender is that EntityPlayerMP, at its own
 * position and world, with the permission level PlayerList.getPermissionLevel gave it, and every message the
 * command produces is sent back to it as an SPacketChat rather than printed in the host's chat. */
int commands_execute_remote(Game *g, ServerPlayer *sp, const char *line) {
    if (!g || !line || !sp || !sp->p) return 0;
    commands_init();
    Sender s;
    memset(&s, 0, sizeof s);
    Entity *e = &sp->p->e;
    s.g = g;
    s.w = e->world ? e->world : g->world;
    s.entity = e;
    s.is_player = 1;
    s.remote = sp;
    s.pos.x = e->posX; s.pos.y = e->posY; s.pos.z = e->posZ;
    int bp[3];
    entity_blockpos(e, bp);
    s.bx = bp[0]; s.by = bp[1]; s.bz = bp[2];
    s.feedback = 1;
    s.perm = sp->perm_level;
    int n = run_line(&s, line);
    sb_sync_client();
    return n;
}

int commands_last_success(void) { return g_last_success; }
int commands_last_stat(int type) { return type >= 0 && type < ST_COUNT ? g_last_stats[type] : 0; }

int commands_execute_as(Game *g, Entity *sender, double x, double y, double z, const char *line, int feedback) {
    if (!g || !g->world || !line) return 0;
    commands_init();
    Sender s;
    memset(&s, 0, sizeof s);
    s.g = g;
    s.w = g->world;
    s.entity = sender;
    s.pos.x = x; s.pos.y = y; s.pos.z = z;
    s.bx = floor_i(x); s.by = floor_i(y); s.bz = floor_i(z);
    s.feedback = feedback;
    s.perm = 2;
    int n = run_line(&s, line);
    g_last_success = n;
    memcpy(g_last_stats, s.stats, sizeof g_last_stats);
    sb_sync_client();
    return n;
}

/* the same in a world the caller names (a Forge mod's ICommandManager.executeCommand on the server's world), with
 * the sender's own permission level when it is a player (perm < 0) */
int commands_execute_in(Game *g, World *w, Entity *sender, double x, double y, double z, const char *line, int perm, int feedback) {
    if (!g || !w || !line) return 0;
    commands_init();
    Sender s;
    memset(&s, 0, sizeof s);
    s.g = g;
    s.w = w;
    s.entity = sender;
    s.pos.x = x; s.pos.y = y; s.pos.z = z;
    s.bx = floor_i(x); s.by = floor_i(y); s.bz = floor_i(z);
    s.feedback = feedback;
    s.perm = perm >= 0 ? perm : 4;
    int n = run_line(&s, line);
    g_last_success = n;
    memcpy(g_last_stats, s.stats, sizeof g_last_stats);
    sb_sync_client();
    return n;
}

/* FunctionManager's gameLoopFunction for one world (MinecraftServer.tick / WorldServer.tick) */
static void commands_tick_world(Game *g, World *w) {
    funcs_load(w);                                   /* WorldServer.init: the FunctionManager loads every function */
    const char *id = rule_get(w, "gameLoopFunction");
    Func *f = NULL;
    static char loop_id[256];                        /* FunctionManager.currentGameLoopFunctionId */
    if (id && strcmp(id, "-")) {
        char rl[160];
        resloc(id, rl, sizeof rl);
        f = func_get(w, rl);
        snprintf(loop_id, sizeof loop_id, "%s", id);
    }
    if (f) {
        /* FunctionManager.gameLoopFunctionSender: named after the rule value, no entity, the origin, permission 2,
         * sendMessage / setCommandStat do nothing, no feedback */
        Sender s;
        memset(&s, 0, sizeof s);
        s.g = g;
        s.w = w;
        s.perm = 2;
        s.name = loop_id;
        s.no_stats = 1;
        func_execute(&s, f);
    }
}

void commands_tick(Game *g) {
    if (!g || !g->world || g->world->is_remote) return;
    /* EntityPlayerMP.onUpdateEntity's scoreboard criteria (health .. level) of the local player */
    if (g->player) sb_player_tick(g->player);
    commands_tick_world(g, g->world);
    sb_sync_client();                                /* ServerScoreboard's packets for this tick */
}

/* the same pass for a world the integrated or dedicated server owns.  The client's own world is a WorldClient
 * there, so commands_tick above returns straight away and this is what runs the gameLoopFunction; the scoreboard
 * criteria of each served player are ticked by the server's own per-player pass (server_progress.c). */
void commands_tick_server(Game *g, World *w) {
    if (!g || !w || w->is_remote) return;
    commands_tick_world(g, w);
}

int commands_match_entities(Game *g, Entity *sender, const char *selector, Entity **out, int max) {
    if (!g || !g->world || !g->player) return 0;
    Sender s;
    sender_for_player(&s, g);
    if (sender) {
        s.entity = sender;
        s.is_player = is_player(sender);
        s.pos.x = sender->posX; s.pos.y = sender->posY; s.pos.z = sender->posZ;
        int bp[3];
        entity_blockpos(sender, bp);
        s.bx = bp[0]; s.by = bp[1]; s.bz = bp[2];
    }
    X x;
    x.s = &s;
    x.cmd = NULL;
    x.internal = 0;
    x.usage = 0;
    if (setjmp(x.jb)) return -1;
    int n = sel_match(&x, selector, CLS_ENTITY, out, max);
    return n < 0 ? 0 : n;
}

int commands_tab_complete(Game *g, const char *line, char out[][64], int max) {
    if (!g) return 0;
    int pos[3] = {g->hit.x, g->hit.y, g->hit.z};
    return commands_tab_complete_at(g, line, 0, g->hit.type == HIT_BLOCK ? pos : NULL, out, max);
}

static int tab_complete_as(Sender *sp, const char *line, int has_target_block, const int *target, char out[][64], int max);

int commands_tab_complete_at(Game *g, const char *line, int has_target_block, const int *target, char out[][64], int max) {
    if (!g || !g->world || !g->player || !line || max <= 0) return 0;
    Sender s;
    sender_for_player(&s, g);
    return tab_complete_as(&s, line, has_target_block, target, out, max);
}

/* NetHandlerPlayServer.processTabComplete -> MinecraftServer.getTabCompletions for a connected player: its own
 * world, position and permission level, as commands_execute_remote runs its commands */
int commands_tab_complete_remote(Game *g, ServerPlayer *sp, const char *line, int has_target_block, const int *target,
                                 char out[][64], int max) {
    if (!g || !sp || !sp->p || !line || max <= 0) return 0;
    commands_init();
    Sender s;
    memset(&s, 0, sizeof s);
    Entity *e = &sp->p->e;
    s.g = g;
    s.w = e->world ? e->world : g->world;
    if (!s.w) return 0;
    s.entity = e;
    s.is_player = 1;
    s.remote = sp;
    s.pos.x = e->posX; s.pos.y = e->posY; s.pos.z = e->posZ;
    int bp[3];
    entity_blockpos(e, bp);
    s.bx = bp[0]; s.by = bp[1]; s.bz = bp[2];
    s.perm = sp->perm_level;
    return tab_complete_as(&s, line, has_target_block, target, out, max);
}

static int tab_complete_as(Sender *sp, const char *line, int has_target_block, const int *target, char out[][64], int max) {
    Sender s = *sp;
    Comp c;
    memset(&c, 0, sizeof c);
    c.out = out;
    c.max = max;
    c.s = &s;
    if (target) { c.has_target = 1; c.tx = target[0]; c.ty = target[1]; c.tz = target[2]; }
    int slash = line[0] == '/';
    const char *in = slash ? line + 1 : line;
    size_t len = strlen(in);
    char *buf = xmalloc(len + 1);
    memcpy(buf, in, len + 1);
    /* split(" ", -1): every piece is kept */
    char **argv = xmalloc(sizeof(char *) * MAX_ARGS);
    int argc = 0;
    for (char *p = buf; argc < MAX_ARGS; ) {
        argv[argc++] = p;
        char *sp = strchr(p, ' ');
        if (!sp) break;
        *sp = 0;
        p = sp + 1;
    }
    c.last = argv[argc - 1];
    if (!slash && !has_target_block) comp_players(&c);     /* plain chat: player names */
    else if (argc == 1) {
        /* CommandHandler.getTabCompletions: the commandMap entries in HashMap order, when permitted */
        const char *names[ALL_COMMAND_MAX * 3];
        const Cmd *owner[ALL_COMMAND_MAX * 3];
        int n = command_keys(names, owner);
        for (int i = 0; i < n; i++)
            if (starts_ci(c.last, names[i]) && cmd_allowed(&s, owner[i])) { char b[64]; snprintf(b, sizeof b, "%s%s", has_target_block ? "" : "/", names[i]); comp_put(&c, b); }
        if (g_mods_command_names_hook) {   /* [luaevents] the Lua mods' commands, after vanilla's */
            char (*mn)[64] = xmalloc(sizeof *mn * 64);
            int k = g_mods_command_names_hook(sender_name(&s), s.entity, s.w, s.perm, c.last, mn, 64);
            for (int i = 0; i < k; i++) { char b[80]; snprintf(b, sizeof b, "%s%s", has_target_block ? "" : "/", mn[i]); comp_put(&c, b); }
            free(mn);
        }
    } else {
        const Cmd *cmd = cmd_find(argv[0]);
        if (cmd && cmd_allowed(&s, cmd)) {
            if (cmd->tab_ext) cmd->tab_ext(&c, argc - 1, argv + 1);
            else if (cmd->tab) cmd->tab(&c, argc - 1, argv + 1);
        } else if (!cmd && g_mods_command_complete_hook) {   /* [luaevents] a Lua mod's command's own completions */
            char (*mn)[64] = xmalloc(sizeof *mn * 64);
            int k = g_mods_command_complete_hook(argv[0], sender_name(&s), s.entity, s.w, s.perm, argc - 1, argv + 1, mn, 64);
            for (int i = 0; i < k; i++) if (starts_ci(c.last, mn[i])) comp_put(&c, mn[i]);
            free(mn);
        }
    }
    free(argv);
    free(buf);
    return c.n;
}
