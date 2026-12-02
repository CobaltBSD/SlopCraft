/* json.c - lenient JSON parser (Minecraft asset JSON occasionally has comments / trailing commas).
 *
 * Lenient as Gson's JsonParser is - which is how vanilla reads a texture's .mcmeta, and Forge a mod's JSON - so a file
 * that loads there loads here: comments, a trailing comma, names and string values in single quotes or in no
 * quotes at all (Avaritia's infinity_ingot.png.mcmeta has {index: 0, time: 3} frames). An unquoted value that is not
 * true, false, null or a number is a string, as Gson's nextUnquotedValue reads it. */
#include "util.h"
#include <stdlib.h>
#include <string.h>

typedef struct { const char *p; int err; } JP;

static void ws(JP *s) {
    for (;;) {
        while (*s->p == ' ' || *s->p == '\t' || *s->p == '\n' || *s->p == '\r') s->p++;
        if (s->p[0] == '/' && s->p[1] == '/') { while (*s->p && *s->p != '\n') s->p++; continue; }
        if (s->p[0] == '/' && s->p[1] == '*') {
            s->p += 2;
            while (*s->p && !(s->p[0] == '*' && s->p[1] == '/')) s->p++;
            if (*s->p) s->p += 2;
            continue;
        }
        break;
    }
}

static void utf8_put(Buf *b, uint32_t cp) {
    uint8_t t[4]; int n;
    if (cp < 0x80) { t[0] = (uint8_t)cp; n = 1; }
    else if (cp < 0x800) { t[0] = 0xC0 | (cp >> 6); t[1] = 0x80 | (cp & 63); n = 2; }
    else if (cp < 0x10000) { t[0] = 0xE0 | (cp >> 12); t[1] = 0x80 | ((cp >> 6) & 63); t[2] = 0x80 | (cp & 63); n = 3; }
    else { t[0] = 0xF0 | (cp >> 18); t[1] = 0x80 | ((cp >> 12) & 63); t[2] = 0x80 | ((cp >> 6) & 63); t[3] = 0x80 | (cp & 63); n = 4; }
    buf_push(b, t, (size_t)n);
}

static int hex4(const char *p) {
    int v = 0;
    for (int i = 0; i < 4; i++) {
        char c = p[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= c - '0';
        else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
        else return -1;
    }
    return v;
}

/* a string in double quotes, or single ones (Gson's lenient mode) */
static char *parse_string(JP *s) {
    Buf b = {0};
    char quote = *s->p;
    s->p++;
    while (*s->p && *s->p != quote) {
        if (*s->p == '\\') {
            s->p++;
            char c = *s->p++;
            switch (c) {
            case 'n': buf_push(&b, "\n", 1); break;
            case 't': buf_push(&b, "\t", 1); break;
            case 'r': buf_push(&b, "\r", 1); break;
            case 'b': buf_push(&b, "\b", 1); break;
            case 'f': buf_push(&b, "\f", 1); break;
            case 'u': {
                int cp = hex4(s->p);
                if (cp < 0) { s->err = 1; break; }
                s->p += 4;
                if (cp >= 0xD800 && cp < 0xDC00 && s->p[0] == '\\' && s->p[1] == 'u') {
                    int lo = hex4(s->p + 2);
                    if (lo >= 0xDC00 && lo < 0xE000) { cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); s->p += 6; }
                }
                utf8_put(&b, (uint32_t)cp);
                break;
            }
            case 0: s->err = 1; s->p--; break;
            default: buf_push(&b, &c, 1);
            }
        } else {
            buf_push(&b, s->p, 1);
            s->p++;
        }
    }
    if (*s->p == quote) s->p++; else s->err = 1;
    buf_push(&b, "", 1);
    return (char *)b.data;
}

/* Gson's nextUnquotedValue: everything up to the next character that cannot be part of a literal */
static int literal_end(char c) {
    return !c || strchr("/\\;#={}[]:, \t\f\r\n", c) != NULL;
}

static char *parse_unquoted(JP *s) {
    const char *start = s->p;
    while (!literal_end(*s->p)) s->p++;
    if (s->p == start) { s->err = 1; return NULL; }
    char *out = xmalloc((size_t)(s->p - start) + 1);
    memcpy(out, start, (size_t)(s->p - start));
    out[s->p - start] = 0;
    return out;
}

static JVal *parse_value(JP *s, int depth);

static void push_item(JVal *v, JVal *item, char *key, int *cap) {
    if (v->count == *cap) {
        *cap = *cap ? *cap * 2 : 4;
        v->items = xrealloc(v->items, sizeof(JVal *) * (size_t)*cap);
        if (v->type == J_OBJ) v->keys = xrealloc(v->keys, sizeof(char *) * (size_t)*cap);
    }
    v->items[v->count] = item;
    if (v->type == J_OBJ) v->keys[v->count] = key;
    v->count++;
}

static JVal *parse_value(JP *s, int depth) {
    ws(s);
    if (depth > 200) { s->err = 1; return NULL; }
    JVal *v = xcalloc(1, sizeof *v);
    char c = *s->p;
    if (c == '{' || c == '[') {
        char close = c == '{' ? '}' : ']';
        v->type = c == '{' ? J_OBJ : J_ARR;
        int cap = 0;
        s->p++;
        for (;;) {
            ws(s);
            if (*s->p == close) { s->p++; break; }
            if (!*s->p) { s->err = 1; break; }
            char *key = NULL;
            if (v->type == J_OBJ) {
                key = *s->p == '"' || *s->p == '\'' ? parse_string(s) : parse_unquoted(s);
                if (!key) break;
                ws(s);
                if (*s->p != ':') { free(key); s->err = 1; break; }
                s->p++;
            }
            JVal *item = parse_value(s, depth + 1);
            if (!item) { free(key); break; }
            push_item(v, item, key, &cap);
            ws(s);
            if (*s->p == ',') s->p++;
            else if (*s->p != close) { s->err = 1; break; }
        }
    } else if (c == '"' || c == '\'') {
        v->type = J_STR;
        v->str = parse_string(s);
    } else if (!strncmp(s->p, "true", 4) && literal_end(s->p[4])) { v->type = J_BOOL; v->boolean = 1; s->p += 4; }
    else if (!strncmp(s->p, "false", 5) && literal_end(s->p[5])) { v->type = J_BOOL; s->p += 5; }
    else if (!strncmp(s->p, "null", 4) && literal_end(s->p[4])) { v->type = J_NULL; s->p += 4; }
    else {
        char *end = (char *)s->p;
        double num = (c == '-' || c == '+' || (c >= '0' && c <= '9') || c == '.') ? strtod(s->p, &end) : 0.0;
        if (end != s->p && literal_end(*end)) {
            v->type = J_NUM;
            v->num = num;
            s->p = end;
        } else {
            v->type = J_STR;                  /* an unquoted literal (Gson's lenient mode): a string */
            v->str = parse_unquoted(s);
        }
    }
    if (s->err) { json_free(v); return NULL; }
    return v;
}

JVal *json_parse(const char *text) {
    JP s = {text, 0};
    if ((uint8_t)s.p[0] == 0xEF && (uint8_t)s.p[1] == 0xBB && (uint8_t)s.p[2] == 0xBF) s.p += 3;
    JVal *v = parse_value(&s, 0);
    return v;
}

void json_free(JVal *v) {
    if (!v) return;
    for (int i = 0; i < v->count; i++) {
        json_free(v->items[i]);
        if (v->keys) free(v->keys[i]);
    }
    free(v->items); free(v->keys); free(v->str);
    free(v);
}

JVal *json_get(const JVal *obj, const char *key) {
    if (!obj || obj->type != J_OBJ) return NULL;
    for (int i = 0; i < obj->count; i++) if (!strcmp(obj->keys[i], key)) return obj->items[i];
    return NULL;
}

const char *json_str(const JVal *v, const char *key, const char *def) {
    JVal *x = json_get(v, key);
    return x && x->type == J_STR ? x->str : def;
}

double json_num(const JVal *v, const char *key, double def) {
    JVal *x = json_get(v, key);
    return x && x->type == J_NUM ? x->num : def;
}

int json_bool(const JVal *v, const char *key, int def) {
    JVal *x = json_get(v, key);
    return x && x->type == J_BOOL ? x->boolean : def;
}

/* ---- writing ----
 * Gson's compact form (no spaces), which is what a text component crosses the wire as.  Numbers come back the way
 * Java prints a double that happens to be integral ("1" rather than "1.0"), which is all the components carry. */
static void jw_string(Buf *b, const char *s) {
    buf_push(b, "\"", 1);
    for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; p++) {
        switch (*p) {
        case '"':  buf_push(b, "\\\"", 2); break;
        case '\\': buf_push(b, "\\\\", 2); break;
        case '\n': buf_push(b, "\\n", 2); break;
        case '\r': buf_push(b, "\\r", 2); break;
        case '\t': buf_push(b, "\\t", 2); break;
        case '\b': buf_push(b, "\\b", 2); break;   /* JsonWriter's REPLACEMENT_CHARS */
        case '\f': buf_push(b, "\\f", 2); break;
        case 0xE2:
            if (p[1] == 0x80 && (p[2] == 0xA8 || p[2] == 0xA9)) {   /* U+2028 / U+2029 */
                buf_push(b, p[2] == 0xA8 ? "\\u2028" : "\\u2029", 6);
                p += 2;
                break;
            }
            buf_push(b, (const char *)p, 1);
            break;
        default:
            if (*p < 0x20) {
                char esc[8];
                int n = snprintf(esc, sizeof esc, "\\u%04x", *p);
                buf_push(b, esc, (size_t)n);
            } else {
                buf_push(b, (const char *)p, 1);
            }
        }
    }
    buf_push(b, "\"", 1);
}

static void jw_value(Buf *b, const JVal *v) {
    if (!v) { buf_push(b, "null", 4); return; }
    switch (v->type) {
    case J_NULL: buf_push(b, "null", 4); break;
    case J_BOOL: buf_push(b, v->boolean ? "true" : "false", v->boolean ? 4u : 5u); break;
    case J_NUM: {
        if (v->str) { buf_push(b, v->str, strlen(v->str)); break; }   /* LazilyParsedNumber: as it was read */
        char num[40];
        int n;
        if (v->num == (double)(long long)v->num && v->num < 1e15 && v->num > -1e15)
            n = snprintf(num, sizeof num, "%lld", (long long)v->num);
        else
            n = snprintf(num, sizeof num, "%.17g", v->num);
        buf_push(b, num, (size_t)n);
        break;
    }
    case J_STR: jw_string(b, v->str); break;
    case J_ARR:
        buf_push(b, "[", 1);
        for (int i = 0; i < v->count; i++) { if (i) buf_push(b, ",", 1); jw_value(b, v->items[i]); }
        buf_push(b, "]", 1);
        break;
    case J_OBJ:
        buf_push(b, "{", 1);
        for (int i = 0; i < v->count; i++) {
            if (i) buf_push(b, ",", 1);
            jw_string(b, v->keys[i]);
            buf_push(b, ":", 1);
            jw_value(b, v->items[i]);
        }
        buf_push(b, "}", 1);
        break;
    }
}

char *json_to_text(const JVal *v) {
    Buf b = {0};
    jw_value(&b, v);
    buf_push(&b, "", 1);
    return (char *)b.data;
}

/* ---- Gson's JsonReader (2.8.0, the one 1.12.2 ships) read into a JsonElement as Streams.parse does ----
 * The text is decoded to UTF-16 first, since Gson's columns count Java chars. Every error message, position and path
 * is Gson's: "Unterminated object at line 1 column 9 path $.a", "Use JsonReader.setLenient(true) to accept malformed
 * JSON at line 1 column 6 path $.a", "End of input at line 1 column 3 path $[0]", "\uZZZZ" (the NumberFormatException
 * of a bad \u escape). Strict mode still takes TRUE / False / NULL (peekKeyword compares either case) and skips a
 * leading byte order mark (fillBuffer). Numbers keep their text in str (LazilyParsedNumber), which json_to_text
 * writes back as it was. */
#include <setjmp.h>

enum { GP_NONE, GP_BEGIN_OBJECT, GP_END_OBJECT, GP_BEGIN_ARRAY, GP_END_ARRAY, GP_TRUE, GP_FALSE, GP_NULL,
       GP_SINGLE_QUOTED, GP_DOUBLE_QUOTED, GP_UNQUOTED, GP_SINGLE_QUOTED_NAME, GP_DOUBLE_QUOTED_NAME,
       GP_UNQUOTED_NAME, GP_LONG, GP_NUMBER, GP_EOF };
enum { GS_EMPTY_ARRAY = 1, GS_NONEMPTY_ARRAY, GS_EMPTY_OBJECT, GS_DANGLING_NAME, GS_NONEMPTY_OBJECT,
       GS_EMPTY_DOCUMENT, GS_NONEMPTY_DOCUMENT };
enum { GT_BEGIN_ARRAY, GT_END_ARRAY, GT_BEGIN_OBJECT, GT_END_OBJECT, GT_NAME, GT_STRING, GT_NUMBER, GT_BOOLEAN,
       GT_NULL, GT_END_DOCUMENT };

typedef struct {
    uint16_t *buf;
    int pos, limit, lenient;
    int line, line_start;             /* lineNumber (0-based), lineStart */
    int *stack, *indices, size, cap;  /* stack, pathIndices */
    char **names;                     /* pathNames (UTF-8) */
    int peeked, number_length;
    long long peeked_long;
    char *err;
    size_t errlen;
    int eof;                          /* the error was an EOFException */
    jmp_buf fail;
} GR;

static void gr_path(GR *g, Buf *b) {
    buf_push(b, "$", 1);
    for (int i = 0; i < g->size; i++) {
        int s = g->stack[i];
        if (s == GS_EMPTY_ARRAY || s == GS_NONEMPTY_ARRAY) {
            char t[24];
            int n = snprintf(t, sizeof t, "[%d]", g->indices[i]);
            buf_push(b, t, (size_t)n);
        } else if (s == GS_EMPTY_OBJECT || s == GS_DANGLING_NAME || s == GS_NONEMPTY_OBJECT) {
            buf_push(b, ".", 1);
            if (g->names[i]) buf_push(b, g->names[i], strlen(g->names[i]));
        }
    }
}

/* MalformedJsonException / EOFException: message + locationString() */
static void gr_throw(GR *g, const char *message) {
    g->eof = !strcmp(message, "End of input");
    Buf b = {0};
    char t[64];
    buf_push(&b, message, strlen(message));
    int n = snprintf(t, sizeof t, " at line %d column %d path ", g->line + 1, g->pos - g->line_start + 1);
    buf_push(&b, t, (size_t)n);
    gr_path(g, &b);
    buf_push(&b, "", 1);
    if (g->err && g->errlen) snprintf(g->err, g->errlen, "%s", (char *)b.data);
    free(b.data);
    longjmp(g->fail, 1);
}

static void gr_check_lenient(GR *g) {
    if (!g->lenient) gr_throw(g, "Use JsonReader.setLenient(true) to accept malformed JSON");
}

/* fillBuffer(minimum): whether minimum chars are available from pos */
static int gr_fill(GR *g, int minimum) { return g->pos + minimum <= g->limit; }

static void gr_push(GR *g, int scope) {
    if (g->size == g->cap) {
        g->cap = g->cap ? g->cap * 2 : 32;
        g->stack = xrealloc(g->stack, sizeof(int) * (size_t)g->cap);
        g->indices = xrealloc(g->indices, sizeof(int) * (size_t)g->cap);
        g->names = xrealloc(g->names, sizeof(char *) * (size_t)g->cap);
    }
    g->stack[g->size] = scope;
    g->indices[g->size] = 0;
    g->names[g->size] = NULL;
    g->size++;
}

static void gr_set_name(GR *g, int i, char *name) {
    free(g->names[i]);
    g->names[i] = name;
}

static int gr_is_literal(GR *g, uint16_t c) {
    switch (c) {
    case '/': case '\\': case ';': case '#': case '=':
        gr_check_lenient(g);   /* fall through */
    case '{': case '}': case '[': case ']': case ':': case ',': case ' ': case '\t': case '\f': case '\r': case '\n':
        return 0;
    default:
        return 1;
    }
}

static void gr_skip_to_end_of_line(GR *g) {
    while (g->pos < g->limit) {
        uint16_t c = g->buf[g->pos++];
        if (c == '\n') { g->line++; g->line_start = g->pos; break; }
        if (c == '\r') break;
    }
}

static int gr_skip_comment_end(GR *g) {   /* skipTo("*" "/") */
    for (; g->pos + 2 <= g->limit; g->pos++) {
        if (g->buf[g->pos] == '\n') { g->line++; g->line_start = g->pos + 1; continue; }
        if (g->buf[g->pos] == '*' && g->buf[g->pos + 1] == '/') return 1;
    }
    return 0;
}

static int gr_next_non_whitespace(GR *g, int throw_on_eof) {
    int p = g->pos, l = g->limit;
    for (;;) {
        if (p == l) { g->pos = p; break; }
        int c = g->buf[p++];
        if (c == '\n') { g->line++; g->line_start = p; continue; }
        if (c == ' ' || c == '\r' || c == '\t') continue;
        if (c == '/') {
            g->pos = p;
            if (p == l) return c;          /* the last char: no comment can follow */
            gr_check_lenient(g);
            uint16_t peek = g->buf[g->pos];
            if (peek == '*') {
                g->pos++;
                if (!gr_skip_comment_end(g)) gr_throw(g, "Unterminated comment");
                p = g->pos + 2;
                l = g->limit;
                continue;
            }
            if (peek == '/') {
                g->pos++;
                gr_skip_to_end_of_line(g);
                p = g->pos;
                l = g->limit;
                continue;
            }
            return c;
        }
        if (c == '#') {
            g->pos = p;
            gr_check_lenient(g);
            gr_skip_to_end_of_line(g);
            p = g->pos;
            l = g->limit;
            continue;
        }
        g->pos = p;
        return c;
    }
    if (throw_on_eof) gr_throw(g, "End of input");
    return -1;
}

static int gr_peek_keyword(GR *g) {
    static const char *const KW[3] = {"true", "false", "null"}, *const KWU[3] = {"TRUE", "FALSE", "NULL"};
    static const int PK[3] = {GP_TRUE, GP_FALSE, GP_NULL};
    uint16_t c = g->buf[g->pos];
    int k = c == 't' || c == 'T' ? 0 : c == 'f' || c == 'F' ? 1 : c == 'n' || c == 'N' ? 2 : -1;
    if (k < 0) return GP_NONE;
    int length = (int)strlen(KW[k]);
    for (int i = 1; i < length; i++) {
        if (g->pos + i >= g->limit) return GP_NONE;
        c = g->buf[g->pos + i];
        if (c != (uint16_t)KW[k][i] && c != (uint16_t)KWU[k][i]) return GP_NONE;
    }
    if (g->pos + length < g->limit && gr_is_literal(g, g->buf[g->pos + length])) return GP_NONE;   /* not "trues" */
    g->pos += length;
    return g->peeked = PK[k];
}

static int gr_peek_number(GR *g) {
    enum { N_NONE, N_SIGN, N_DIGIT, N_DECIMAL, N_FRACTION, N_EXP_E, N_EXP_SIGN, N_EXP_DIGIT };
    const long long MIN_INCOMPLETE = (-0x7fffffffffffffffLL - 1) / 10;
    int p = g->pos, l = g->limit, last = N_NONE, negative = 0, fits = 1, i = 0;
    long long value = 0;
    for (;; i++) {
        if (p + i == l) {
            if (i == 1024) return GP_NONE;   /* the number fills Gson's whole buffer */
            break;
        }
        uint16_t c = g->buf[p + i];
        if (c == '-') {
            if (last == N_NONE) { negative = 1; last = N_SIGN; continue; }
            if (last == N_EXP_E) { last = N_EXP_SIGN; continue; }
            return GP_NONE;
        }
        if (c == '+') {
            if (last == N_EXP_E) { last = N_EXP_SIGN; continue; }
            return GP_NONE;
        }
        if (c == 'e' || c == 'E') {
            if (last == N_DIGIT || last == N_FRACTION) { last = N_EXP_E; continue; }
            return GP_NONE;
        }
        if (c == '.') {
            if (last == N_DIGIT) { last = N_DECIMAL; continue; }
            return GP_NONE;
        }
        if (c < '0' || c > '9') {
            if (!gr_is_literal(g, c)) break;
            return GP_NONE;
        }
        if (i == 1024) return GP_NONE;
        if (last == N_SIGN || last == N_NONE) {
            value = -(long long)(c - '0');
            last = N_DIGIT;
        } else if (last == N_DIGIT) {
            if (value == 0) return GP_NONE;   /* a leading 0 (octal?) */
            long long nv = value * 10 - (c - '0');
            fits &= value > MIN_INCOMPLETE || (value == MIN_INCOMPLETE && nv < value);
            value = nv;
        } else if (last == N_DECIMAL) {
            last = N_FRACTION;
        } else if (last == N_EXP_E || last == N_EXP_SIGN) {
            last = N_EXP_DIGIT;
        }
    }
    if (last == N_DIGIT && fits && (value != (-0x7fffffffffffffffLL - 1) || negative)) {
        g->peeked_long = negative ? value : -value;
        g->pos += i;
        return g->peeked = GP_LONG;
    }
    if (last == N_DIGIT || last == N_FRACTION || last == N_EXP_DIGIT) {
        g->number_length = i;
        return g->peeked = GP_NUMBER;
    }
    return GP_NONE;
}

static int gr_do_peek(GR *g) {
    int ps = g->stack[g->size - 1];
    if (ps == GS_EMPTY_ARRAY) {
        g->stack[g->size - 1] = GS_NONEMPTY_ARRAY;
    } else if (ps == GS_NONEMPTY_ARRAY) {
        int c = gr_next_non_whitespace(g, 1);
        if (c == ']') return g->peeked = GP_END_ARRAY;
        if (c == ';') gr_check_lenient(g);
        else if (c != ',') gr_throw(g, "Unterminated array");
    } else if (ps == GS_EMPTY_OBJECT || ps == GS_NONEMPTY_OBJECT) {
        g->stack[g->size - 1] = GS_DANGLING_NAME;
        if (ps == GS_NONEMPTY_OBJECT) {
            int c = gr_next_non_whitespace(g, 1);
            if (c == '}') return g->peeked = GP_END_OBJECT;
            if (c == ';') gr_check_lenient(g);
            else if (c != ',') gr_throw(g, "Unterminated object");
        }
        int c = gr_next_non_whitespace(g, 1);
        if (c == '"') return g->peeked = GP_DOUBLE_QUOTED_NAME;
        if (c == '\'') { gr_check_lenient(g); return g->peeked = GP_SINGLE_QUOTED_NAME; }
        if (c == '}') {
            if (ps != GS_NONEMPTY_OBJECT) return g->peeked = GP_END_OBJECT;
            gr_throw(g, "Expected name");
        }
        gr_check_lenient(g);
        g->pos--;
        if (gr_is_literal(g, (uint16_t)c)) return g->peeked = GP_UNQUOTED_NAME;
        gr_throw(g, "Expected name");
    } else if (ps == GS_DANGLING_NAME) {
        g->stack[g->size - 1] = GS_NONEMPTY_OBJECT;
        int c = gr_next_non_whitespace(g, 1);
        if (c == '=') {
            gr_check_lenient(g);
            if (g->pos < g->limit && g->buf[g->pos] == '>') g->pos++;
        } else if (c != ':') {
            gr_throw(g, "Expected ':'");
        }
    } else if (ps == GS_EMPTY_DOCUMENT) {
        if (g->lenient) {   /* consumeNonExecutePrefix */
            gr_next_non_whitespace(g, 1);
            g->pos--;
            static const char PREFIX[5] = {')', ']', '}', '\'', '\n'};
            if (gr_fill(g, 5)) {
                int ok = 1;
                for (int i = 0; i < 5 && ok; i++) ok = g->buf[g->pos + i] == (uint16_t)PREFIX[i];
                if (ok) g->pos += 5;
            }
        }
        g->stack[g->size - 1] = GS_NONEMPTY_DOCUMENT;
    } else if (ps == GS_NONEMPTY_DOCUMENT) {
        int c = gr_next_non_whitespace(g, 0);
        if (c == -1) return g->peeked = GP_EOF;
        gr_check_lenient(g);
        g->pos--;
    }
    int c = gr_next_non_whitespace(g, 1);
    switch (c) {
    case ']':
        if (ps == GS_EMPTY_ARRAY) return g->peeked = GP_END_ARRAY;
        /* fall through - ",]" */
    case ';': case ',':
        if (ps == GS_EMPTY_ARRAY || ps == GS_NONEMPTY_ARRAY) {   /* lenient: an empty element is null */
            gr_check_lenient(g);
            g->pos--;
            return g->peeked = GP_NULL;
        }
        gr_throw(g, "Unexpected value");
        break;
    case '\'': gr_check_lenient(g); return g->peeked = GP_SINGLE_QUOTED;
    case '"': return g->peeked = GP_DOUBLE_QUOTED;
    case '[': return g->peeked = GP_BEGIN_ARRAY;
    case '{': return g->peeked = GP_BEGIN_OBJECT;
    default: g->pos--;
    }
    int r = gr_peek_keyword(g);
    if (r != GP_NONE) return r;
    r = gr_peek_number(g);
    if (r != GP_NONE) return r;
    if (!gr_is_literal(g, g->buf[g->pos])) gr_throw(g, "Expected value");
    gr_check_lenient(g);
    return g->peeked = GP_UNQUOTED;
}

static int gr_peek(GR *g) {
    int p = g->peeked;
    if (p == GP_NONE) p = gr_do_peek(g);
    switch (p) {
    case GP_BEGIN_OBJECT: return GT_BEGIN_OBJECT;
    case GP_END_OBJECT: return GT_END_OBJECT;
    case GP_BEGIN_ARRAY: return GT_BEGIN_ARRAY;
    case GP_END_ARRAY: return GT_END_ARRAY;
    case GP_SINGLE_QUOTED_NAME: case GP_DOUBLE_QUOTED_NAME: case GP_UNQUOTED_NAME: return GT_NAME;
    case GP_TRUE: case GP_FALSE: return GT_BOOLEAN;
    case GP_NULL: return GT_NULL;
    case GP_SINGLE_QUOTED: case GP_DOUBLE_QUOTED: case GP_UNQUOTED: return GT_STRING;
    case GP_LONG: case GP_NUMBER: return GT_NUMBER;
    default: return GT_END_DOCUMENT;
    }
}

/* UTF-16 units [a, a + n) as UTF-8; surrogate pairs are joined, a lone surrogate becomes '?' (String.getBytes) */
static void gr_utf8(Buf *b, const uint16_t *a, int n) {
    for (int i = 0; i < n; i++) {
        uint32_t c = a[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < n && a[i + 1] >= 0xDC00 && a[i + 1] < 0xE000) {
            c = 0x10000 + ((c - 0xD800) << 10) + (uint32_t)(a[i + 1] - 0xDC00);
            i++;
        } else if (c >= 0xD800 && c < 0xE000) {
            c = '?';
        }
        utf8_put(b, c);
    }
}

static uint16_t gr_read_escape(GR *g) {
    if (g->pos == g->limit) gr_throw(g, "Unterminated escape sequence");
    uint16_t e = g->buf[g->pos++];
    switch (e) {
    case 'u': {
        if (g->pos + 4 > g->limit) gr_throw(g, "Unterminated escape sequence");
        uint16_t r = 0;
        for (int i = g->pos; i < g->pos + 4; i++) {
            uint16_t c = g->buf[i];
            r = (uint16_t)(r << 4);
            if (c >= '0' && c <= '9') r = (uint16_t)(r + (c - '0'));
            else if (c >= 'a' && c <= 'f') r = (uint16_t)(r + (c - 'a' + 10));
            else if (c >= 'A' && c <= 'F') r = (uint16_t)(r + (c - 'A' + 10));
            else {   /* NumberFormatException("\\u" + the four chars): its message is the cause Streams.parse wraps */
                Buf b = {0};
                buf_push(&b, "\\u", 2);
                gr_utf8(&b, g->buf + g->pos, 4);
                buf_push(&b, "", 1);
                if (g->err && g->errlen) snprintf(g->err, g->errlen, "%s", (char *)b.data);
                free(b.data);
                longjmp(g->fail, 1);
            }
        }
        g->pos += 4;
        return r;
    }
    case 't': return '\t';
    case 'b': return '\b';
    case 'n': return '\n';
    case 'r': return '\r';
    case 'f': return '\f';
    case '\n': g->line++; g->line_start = g->pos; return e;
    case '\'': case '"': case '\\': case '/': return e;
    default: gr_throw(g, "Invalid escape sequence"); return 0;
    }
}

static char *gr_quoted(GR *g, uint16_t quote) {
    uint16_t *tmp = NULL;
    int n = 0, cap = 0;
    for (;;) {
        if (g->pos >= g->limit) gr_throw(g, "Unterminated string");
        uint16_t c = g->buf[g->pos++];
        if (c == quote) break;
        if (c == '\\') c = gr_read_escape(g);
        else if (c == '\n') { g->line++; g->line_start = g->pos; }
        if (n == cap) { cap = cap ? cap * 2 : 32; tmp = xrealloc(tmp, sizeof *tmp * (size_t)cap); }
        tmp[n++] = c;
    }
    Buf b = {0};
    gr_utf8(&b, tmp, n);
    buf_push(&b, "", 1);
    free(tmp);
    return (char *)b.data;
}

static char *gr_unquoted(GR *g) {
    int i = 0;
    while (g->pos + i < g->limit && gr_is_literal(g, g->buf[g->pos + i])) i++;
    Buf b = {0};
    gr_utf8(&b, g->buf + g->pos, i);
    buf_push(&b, "", 1);
    g->pos += i;
    return (char *)b.data;
}

/* nextString (also NUMBER: the literal text, Long.toString for a long) */
static char *gr_next_string(GR *g) {
    int p = g->peeked;
    if (p == GP_NONE) p = gr_do_peek(g);
    char *r;
    if (p == GP_UNQUOTED) r = gr_unquoted(g);
    else if (p == GP_SINGLE_QUOTED) r = gr_quoted(g, '\'');
    else if (p == GP_DOUBLE_QUOTED) r = gr_quoted(g, '"');
    else if (p == GP_LONG) { char t[32]; snprintf(t, sizeof t, "%lld", g->peeked_long); r = xstrdup(t); }
    else {
        Buf b = {0};
        gr_utf8(&b, g->buf + g->pos, g->number_length);
        buf_push(&b, "", 1);
        g->pos += g->number_length;
        r = (char *)b.data;
    }
    g->peeked = GP_NONE;
    g->indices[g->size - 1]++;
    return r;
}

static JVal *gr_attach(JVal *parent, char *key) {
    JVal *v = xcalloc(1, sizeof *v);
    if (!parent) { free(key); return v; }
    if (parent->type == J_OBJ) {   /* JsonObject.add: LinkedTreeMap.put keeps the first position of a name */
        for (int i = 0; i < parent->count; i++)
            if (!strcmp(parent->keys[i], key)) {
                json_free(parent->items[i]);
                parent->items[i] = v;
                free(key);
                return v;
            }
    }
    parent->items = xrealloc(parent->items, sizeof(JVal *) * (size_t)(parent->count + 1));
    if (parent->type == J_OBJ) {
        parent->keys = xrealloc(parent->keys, sizeof(char *) * (size_t)(parent->count + 1));
        parent->keys[parent->count] = key;
    }
    parent->items[parent->count++] = v;
    return v;
}

/* TypeAdapters.JSON_ELEMENT.read into v */
static void gr_read(GR *g, JVal *v) {
    switch (gr_peek(g)) {
    case GT_STRING: v->type = J_STR; v->str = gr_next_string(g); break;
    case GT_NUMBER:
        v->type = J_NUM;
        v->str = gr_next_string(g);
        v->num = strtod(v->str, NULL);
        break;
    case GT_BOOLEAN:
        v->type = J_BOOL;
        v->boolean = g->peeked == GP_TRUE;
        g->peeked = GP_NONE;
        g->indices[g->size - 1]++;
        break;
    case GT_NULL:
        v->type = J_NULL;
        g->peeked = GP_NONE;
        g->indices[g->size - 1]++;
        break;
    case GT_BEGIN_ARRAY:
        v->type = J_ARR;
        g->peeked = GP_NONE;
        gr_push(g, GS_EMPTY_ARRAY);
        for (;;) {
            int t = gr_peek(g);
            if (t == GT_END_ARRAY || t == GT_END_OBJECT) break;
            gr_read(g, gr_attach(v, NULL));
        }
        g->peeked = GP_NONE;   /* endArray */
        g->size--;
        g->indices[g->size - 1]++;
        break;
    case GT_BEGIN_OBJECT:
        v->type = J_OBJ;
        g->peeked = GP_NONE;
        gr_push(g, GS_EMPTY_OBJECT);
        for (;;) {
            int t = gr_peek(g);
            if (t == GT_END_ARRAY || t == GT_END_OBJECT) break;
            int p = g->peeked;   /* nextName */
            char *name = p == GP_UNQUOTED_NAME ? gr_unquoted(g) : gr_quoted(g, p == GP_SINGLE_QUOTED_NAME ? '\'' : '"');
            g->peeked = GP_NONE;
            gr_set_name(g, g->size - 1, xstrdup(name));
            gr_read(g, gr_attach(v, name));
        }
        g->peeked = GP_NONE;   /* endObject */
        g->size--;
        gr_set_name(g, g->size, NULL);
        g->indices[g->size - 1]++;
        break;
    default:
        if (g->err && g->errlen) snprintf(g->err, g->errlen, "%s", "");
        longjmp(g->fail, 1);
    }
}

JVal *json_parse_gson(const char *text, int lenient, char *err, size_t errlen) {
    GR g;
    memset(&g, 0, sizeof g);
    g.lenient = lenient;
    g.err = err;
    g.errlen = errlen;
    if (err && errlen) err[0] = 0;
    /* InputStreamReader(UTF-8): malformed bytes become U+FFFD */
    size_t len = strlen(text);
    g.buf = xmalloc(sizeof(uint16_t) * (len + 1));
    const unsigned char *s = (const unsigned char *)text;
    for (size_t i = 0; i < len;) {
        uint32_t c = s[i], need = c < 0x80 ? 0 : (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : 9;
        if (need == 9) { g.buf[g.limit++] = 0xFFFD; i++; continue; }
        if (need) c &= 0x3F >> need;
        size_t k = 1;
        for (; k <= need && i + k < len && (s[i + k] & 0xC0) == 0x80; k++) c = (c << 6) | (s[i + k] & 0x3F);
        if (k <= need) { g.buf[g.limit++] = 0xFFFD; i += k; continue; }
        i += k;
        if (c >= 0x10000) { c -= 0x10000; g.buf[g.limit++] = (uint16_t)(0xD800 | (c >> 10)); g.buf[g.limit++] = (uint16_t)(0xDC00 | (c & 0x3FF)); }
        else g.buf[g.limit++] = (uint16_t)c;
    }
    if (g.limit > 0 && g.buf[0] == 0xFEFF) { g.pos = 1; g.line_start = 1; }   /* fillBuffer drops a BOM */
    gr_push(&g, GS_EMPTY_DOCUMENT);
    JVal *volatile root = NULL;
    volatile int empty = 1;
    if (setjmp(g.fail)) {
        json_free(root);
        root = NULL;
        if (empty && g.eof) {   /* Streams.parse: an EOFException on the first peek is JsonNull */
            root = xcalloc(1, sizeof(JVal));
            root->type = J_NULL;
            if (err && errlen) err[0] = 0;
        }
    } else {
        gr_peek(&g);
        empty = 0;
        root = xcalloc(1, sizeof(JVal));
        gr_read(&g, root);
    }
    for (int i = 0; i < g.size; i++) free(g.names[i]);
    free(g.names);
    free(g.stack);
    free(g.indices);
    free(g.buf);
    return root;
}
