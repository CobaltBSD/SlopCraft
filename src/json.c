/* json.c - lenient JSON parser (Minecraft asset JSON occasionally has comments / trailing commas). */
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

static char *parse_string(JP *s) {
    Buf b = {0};
    s->p++;
    while (*s->p && *s->p != '"') {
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
    if (*s->p == '"') s->p++; else s->err = 1;
    buf_push(&b, "", 1);
    return (char *)b.data;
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
                if (*s->p != '"') { s->err = 1; break; }
                key = parse_string(s);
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
    } else if (c == '"') {
        v->type = J_STR;
        v->str = parse_string(s);
    } else if (!strncmp(s->p, "true", 4)) { v->type = J_BOOL; v->boolean = 1; s->p += 4; }
    else if (!strncmp(s->p, "false", 5)) { v->type = J_BOOL; s->p += 5; }
    else if (!strncmp(s->p, "null", 4)) { v->type = J_NULL; s->p += 4; }
    else if (c == '-' || c == '+' || (c >= '0' && c <= '9') || c == '.') {
        char *end;
        v->type = J_NUM;
        v->num = strtod(s->p, &end);
        if (end == s->p) s->err = 1;
        s->p = end;
    } else {
        s->err = 1;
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
