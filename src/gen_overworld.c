/* gen_overworld.c - ChunkGeneratorOverworld (default / largeBiomes / amplified / customized / default_1_1) and
 * ChunkGeneratorSettings of Minecraft 1.12.2. */
#include "gen_biome.h"
#include "world.h"
#include "util.h"
#include "entity.h"
#include <ctype.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#endif

void gen_settings_defaults(GenSettings *s) {
    memset(s, 0, sizeof *s);
    s->coordinateScale = 684.412f;
    s->heightScale = 684.412f;
    s->upperLimitScale = 512.0f;
    s->lowerLimitScale = 512.0f;
    s->depthNoiseScaleX = 200.0f;
    s->depthNoiseScaleZ = 200.0f;
    s->depthNoiseScaleExponent = 0.5f;
    s->mainNoiseScaleX = 80.0f;
    s->mainNoiseScaleY = 160.0f;
    s->mainNoiseScaleZ = 80.0f;
    s->baseSize = 8.5f;
    s->stretchY = 12.0f;
    s->biomeDepthWeight = 1.0f;
    s->biomeDepthOffset = 0.0f;
    s->biomeScaleWeight = 1.0f;
    s->biomeScaleOffset = 0.0f;
    s->seaLevel = 63;
    s->useCaves = 1; s->useDungeons = 1; s->dungeonChance = 8; s->useStrongholds = 1; s->useVillages = 1;
    s->useMineShafts = 1; s->useTemples = 1; s->useMonuments = 1; s->useMansions = 1; s->useRavines = 1;
    s->useWaterLakes = 1; s->waterLakeChance = 4; s->useLavaLakes = 1; s->lavaLakeChance = 80; s->useLavaOceans = 0;
    s->fixedBiome = -1; s->biomeSize = 4; s->riverSize = 4;
    s->dirtSize = 33; s->dirtCount = 10; s->dirtMinHeight = 0; s->dirtMaxHeight = 256;
    s->gravelSize = 33; s->gravelCount = 8; s->gravelMinHeight = 0; s->gravelMaxHeight = 256;
    s->graniteSize = 33; s->graniteCount = 10; s->graniteMinHeight = 0; s->graniteMaxHeight = 80;
    s->dioriteSize = 33; s->dioriteCount = 10; s->dioriteMinHeight = 0; s->dioriteMaxHeight = 80;
    s->andesiteSize = 33; s->andesiteCount = 10; s->andesiteMinHeight = 0; s->andesiteMaxHeight = 80;
    s->coalSize = 17; s->coalCount = 20; s->coalMinHeight = 0; s->coalMaxHeight = 128;
    s->ironSize = 9; s->ironCount = 20; s->ironMinHeight = 0; s->ironMaxHeight = 64;
    s->goldSize = 9; s->goldCount = 2; s->goldMinHeight = 0; s->goldMaxHeight = 32;
    s->redstoneSize = 8; s->redstoneCount = 8; s->redstoneMinHeight = 0; s->redstoneMaxHeight = 16;
    s->diamondSize = 8; s->diamondCount = 1; s->diamondMinHeight = 0; s->diamondMaxHeight = 16;
    s->lapisSize = 7; s->lapisCount = 1; s->lapisCenterHeight = 16; s->lapisSpread = 16;
}

/* ChunkGeneratorSettings.Factory.jsonToFactory: JsonUtils.gsonDeserialize with a strict Gson JsonReader. Anything
 * Gson's strict reader rejects (comments, unquoted or single-quoted strings, trailing commas, '=' or ';'
 * separators, NaN, leading zeros, an invalid escape) throws before the deserializer runs, and jsonToFactory then
 * returns a fresh Factory: every value at its default. Text after the first complete value is never read.
 *
 * The reader below follows JsonReader 2.8.0 (the client's library) and keeps, for each member of the top-level
 * object, what JsonObject would hold: the last value under a name, its kind, a number's own text
 * (LazilyParsedNumber) and a string's decoded characters. */
typedef enum { GV_NUM, GV_STR, GV_BOOL, GV_NULL, GV_OBJ, GV_ARR } GsonKind;
typedef struct {
    char name[48];          /* decoded; longer names are no key of the deserializer and are not kept */
    GsonKind kind;
    const char *num;        /* GV_NUM: the number's text in the source (ended by a non-literal character) */
    size_t num_len;
    char str[8];            /* GV_STR: the decoded string, only to compare with "true"; str_len its full length */
    size_t str_len;
    int boolean;
} GsonMember;
typedef struct {
    const char *p;
    int ok;
    GsonMember *m;
    int n, cap;
} GsonScan;

/* JsonReader.isLiteral: false for the structural characters and whitespace; '/', '\\', ';', '#' and '=' call
 * checkLenient, which throws in strict mode */
static int gs_literal(GsonScan *s, char c) {
    switch (c) {
    case '/': case '\\': case ';': case '#': case '=': s->ok = 0; return 0;
    case '{': case '}': case '[': case ']': case ':': case ',': case ' ': case '\t': case '\f': case '\r': case '\n':
        return 0;
    default: return c != 0;
    }
}

/* JsonReader.nextNonWhitespace: comments are lenient-only */
static char gs_peek(GsonScan *s) {
    while (*s->p == ' ' || *s->p == '\t' || *s->p == '\n' || *s->p == '\r') s->p++;
    if (*s->p == '/' || *s->p == '#') s->ok = 0;
    return *s->p;
}

static int gs_hex(char c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* JsonReader.nextQuotedValue('"') after the opening quote: readEscapeCharacter accepts \uXXXX, t b n r f, a
 * backslash-newline, \' \" \\ \/ and throws for anything else; raw control characters are accepted. Writes the
 * decoded string (UTF-8, cut to cap) and returns its full length. */
static size_t gs_string(GsonScan *s, char *out, size_t cap) {
    size_t n = 0;
    for (;;) {
        char c = *s->p++;
        unsigned u;
        int esc = c == '\\';
        if (c == 0) { s->ok = 0; s->p--; break; }               /* Unterminated string */
        if (c == '"') break;
        if (esc) {
            char e = *s->p++;
            switch (e) {
            case 'u':
                u = 0;
                for (int i = 0; i < 4; i++) {
                    int h = gs_hex(s->p[i]);
                    if (h < 0) { s->ok = 0; return n; }             /* NumberFormatException / unterminated */
                    u = u << 4 | (unsigned)h;
                }
                s->p += 4;
                break;
            case 't': u = '\t'; break;
            case 'b': u = '\b'; break;
            case 'n': u = '\n'; break;
            case 'r': u = '\r'; break;
            case 'f': u = '\f'; break;
            case '\n': case '\'': case '"': case '\\': case '/': u = (unsigned char)e; break;
            default: s->ok = 0; if (!e) s->p--; return n;          /* Invalid escape sequence */
            }
        } else {
            u = (unsigned char)c;
        }
        char b[3];
        int k = 0;
        if (!esc || u < 0x80) b[k++] = (char)u;                 /* source bytes pass through as they are */
        else if (u < 0x800) { b[k++] = (char)(0xC0 | u >> 6); b[k++] = (char)(0x80 | (u & 0x3F)); }
        else { b[k++] = (char)(0xE0 | u >> 12); b[k++] = (char)(0x80 | ((u >> 6) & 0x3F)); b[k++] = (char)(0x80 | (u & 0x3F)); }
        for (int i = 0; i < k; i++, n++) if (n + 1 < cap) out[n] = b[i];
    }
    if (cap) out[n < cap ? n : cap - 1] = 0;
    return n;
}

/* JsonReader.peekNumber: -?(0|[1-9][0-9]*)(\.[0-9]+)?([eE][+-]?[0-9]+)? ended by a non-literal character */
static int gs_number(GsonScan *s, GsonMember *into) {
    const char *q = s->p;
    if (*q == '-') q++;
    if (*q == '0') q++;
    else if (*q >= '1' && *q <= '9') while (*q >= '0' && *q <= '9') q++;
    else return 0;
    if (*q == '.') {
        q++;
        if (!(*q >= '0' && *q <= '9')) return 0;
        while (*q >= '0' && *q <= '9') q++;
    }
    if (*q == 'e' || *q == 'E') {
        q++;
        if (*q == '+' || *q == '-') q++;
        if (!(*q >= '0' && *q <= '9')) return 0;
        while (*q >= '0' && *q <= '9') q++;
    }
    if (gs_literal(s, *q)) return 0;        /* "01", "1x", "1.": an unquoted literal, lenient-only */
    into->num = s->p;
    into->num_len = (size_t)(q - s->p);
    s->p = q;
    return 1;
}

/* JsonReader.peekKeyword: true / false / null, each letter in either case, not followed by a literal character */
static int gs_keyword(GsonScan *s, const char *word) {
    size_t n = strlen(word);
    for (size_t i = 0; i < n; i++)
        if (tolower((unsigned char)s->p[i]) != word[i]) return 0;
    if (gs_literal(s, s->p[n])) return 0;
    s->p += n;
    return 1;
}

static void gs_value(GsonScan *s, GsonMember *into, int depth);

static void gs_object(GsonScan *s, int top, int depth) {
    s->p++;                                                     /* '{' */
    if (gs_peek(s) == '}') { s->p++; return; }
    for (;;) {
        if (!s->ok) return;
        if (gs_peek(s) != '"') { s->ok = 0; return; }           /* Expected name (unquoted / single quotes: lenient) */
        s->p++;
        char name[48];
        size_t len = gs_string(s, name, sizeof name);
        if (!s->ok) return;
        if (gs_peek(s) != ':') { s->ok = 0; return; }           /* '=' and "=>" are lenient-only */
        s->p++;
        GsonMember tmp, *m = NULL;
        if (top && len < sizeof name) {
            for (int i = 0; i < s->n; i++) if (!strcmp(s->m[i].name, name)) m = &s->m[i];   /* JsonObject.add replaces */
            if (!m) {
                if (s->n == s->cap) { s->cap = s->cap ? s->cap * 2 : 64; s->m = xrealloc(s->m, sizeof *s->m * (size_t)s->cap); }
                m = &s->m[s->n++];
                memcpy(m->name, name, sizeof name);
            }
        }
        gs_value(s, m ? m : &tmp, depth + 1);
        if (!s->ok) return;
        char c = gs_peek(s);
        if (c == '}') { s->p++; return; }
        if (c != ',') { s->ok = 0; return; }                    /* ';' is lenient-only */
        s->p++;
    }
}

static void gs_array(GsonScan *s, int depth) {
    s->p++;                                                     /* '[' */
    if (gs_peek(s) == ']') { s->p++; return; }
    for (;;) {
        GsonMember tmp;
        gs_value(s, &tmp, depth + 1);                           /* "[1,]" / "[,1]": an implied null, lenient-only */
        if (!s->ok) return;
        char c = gs_peek(s);
        if (c == ']') { s->p++; return; }
        if (c != ',') { s->ok = 0; return; }
        s->p++;
    }
}

static void gs_value(GsonScan *s, GsonMember *into, int depth) {
    char c = gs_peek(s);
    if (!s->ok || depth > 512) { s->ok = 0; return; }
    if (c == '{') { into->kind = GV_OBJ; gs_object(s, 0, depth); return; }
    if (c == '[') { into->kind = GV_ARR; gs_array(s, depth); return; }
    if (c == '"') { s->p++; into->kind = GV_STR; into->str_len = gs_string(s, into->str, sizeof into->str); return; }
    if (gs_keyword(s, "true")) { into->kind = GV_BOOL; into->boolean = 1; return; }
    if (gs_keyword(s, "false")) { into->kind = GV_BOOL; into->boolean = 0; return; }
    if (gs_keyword(s, "null")) { into->kind = GV_NULL; return; }
    if (s->ok && gs_number(s, into)) { into->kind = GV_NUM; return; }
    s->ok = 0;                                                  /* an unquoted string, or "Expected value" */
}

/* LazilyParsedNumber.intValue: Integer.parseInt, else (int) Long.parseLong, else new BigDecimal(text).intValue() -
 * in every case the integer part, truncated toward zero, kept to its low 32 bits */
static int32_t gs_int_value(const char *t, size_t len) {
    const char *end = t + len, *q = t;
    int neg = *q == '-';
    q += neg;
    const char *mant = q;
    long nd = 0, int_digits = -1;
    for (; q < end && *q != 'e' && *q != 'E'; q++) {
        if (*q == '.') int_digits = nd;
        else nd++;
    }
    if (int_digits < 0) int_digits = nd;
    if (q < end) {                                              /* the exponent moves the decimal point */
        long e = strtol(q + 1, NULL, 10);
        if (e > 100000) e = 100000;
        if (e < -100000) e = -100000;
        int_digits += e;
    }
    uint32_t v = 0;
    long i = 0;
    for (const char *d = mant; d < end && *d != 'e' && *d != 'E' && i < int_digits; d++) {
        if (*d == '.') continue;
        v = v * 10u + (uint32_t)(*d - '0');
        i++;
    }
    /* trailing zeros of a positive exponent; 10^32 = 0 modulo 2^32, so more than 32 of them change nothing */
    for (long z = 0; i < int_digits && z < 40; i++, z++) v *= 10u;
    if (i < int_digits) v = 0;
    return (int32_t)(neg ? 0u - v : v);
}

static int ascii_ieq(const char *a, const char *b) {
    for (; *a && *b; a++, b++) if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return *a == *b;
}

/* the JsonUtils getters on one member: a missing key keeps the default; a present key of the wrong kind throws,
 * which ends the deserializer (Serializer.deserialize catches it and keeps what it read so far) */
typedef struct { GsonScan *s; int failed; } JReader;

static const GsonMember *jr_field(JReader *r, const char *key) {
    if (r->failed) return NULL;
    for (int i = 0; i < r->s->n; i++) if (!strcmp(r->s->m[i].name, key)) return &r->s->m[i];
    return NULL;
}
/* JsonUtils.getFloat: a JSON number, Float.parseFloat of its text (strtof stops where the number does) */
static void rd_float(JReader *r, const char *key, float *v) {
    const GsonMember *j = jr_field(r, key);
    if (!j) return;
    if (j->kind == GV_NUM) *v = strtof(j->num, NULL);
    else r->failed = 1;
}
/* JsonUtils.getInt: a JSON number, LazilyParsedNumber.intValue */
static void rd_int(JReader *r, const char *key, int *v) {
    const GsonMember *j = jr_field(r, key);
    if (!j) return;
    if (j->kind == GV_NUM) *v = gs_int_value(j->num, j->num_len);
    else r->failed = 1;
}
/* JsonUtils.getBoolean: any primitive; JsonPrimitive.getAsBoolean is the boolean itself, else
 * Boolean.parseBoolean(getAsString()) - "true" in any case for a string, false for a number */
static void rd_bool(JReader *r, const char *key, int *v) {
    const GsonMember *j = jr_field(r, key);
    if (!j) return;
    if (j->kind == GV_BOOL) *v = j->boolean;
    else if (j->kind == GV_STR) *v = j->str_len == 4 && ascii_ieq(j->str, "true");
    else if (j->kind == GV_NUM) *v = 0;
    else r->failed = 1;
}

int gen_settings_parse(GenSettings *s, const char *json) {
    gen_settings_defaults(s);
    if (!json || !*json) return 0;
    GsonScan scan = {json, 1, NULL, 0, 0};
    /* TreeTypeAdapter -> Serializer.deserialize: getAsJsonObject throws for anything but an object */
    if (gs_peek(&scan) != '{' || !scan.ok) return 0;
    gs_object(&scan, 1, 0);
    if (!scan.ok) { free(scan.m); return 0; }
    JReader r = {&scan, 0};
    rd_float(&r, "coordinateScale", &s->coordinateScale);
    rd_float(&r, "heightScale", &s->heightScale);
    rd_float(&r, "lowerLimitScale", &s->lowerLimitScale);
    rd_float(&r, "upperLimitScale", &s->upperLimitScale);
    rd_float(&r, "depthNoiseScaleX", &s->depthNoiseScaleX);
    rd_float(&r, "depthNoiseScaleZ", &s->depthNoiseScaleZ);
    rd_float(&r, "depthNoiseScaleExponent", &s->depthNoiseScaleExponent);
    rd_float(&r, "mainNoiseScaleX", &s->mainNoiseScaleX);
    rd_float(&r, "mainNoiseScaleY", &s->mainNoiseScaleY);
    rd_float(&r, "mainNoiseScaleZ", &s->mainNoiseScaleZ);
    rd_float(&r, "baseSize", &s->baseSize);
    rd_float(&r, "stretchY", &s->stretchY);
    rd_float(&r, "biomeDepthWeight", &s->biomeDepthWeight);
    rd_float(&r, "biomeDepthOffset", &s->biomeDepthOffset);
    rd_float(&r, "biomeScaleWeight", &s->biomeScaleWeight);
    rd_float(&r, "biomeScaleOffset", &s->biomeScaleOffset);
    rd_int(&r, "seaLevel", &s->seaLevel);
    rd_bool(&r, "useCaves", &s->useCaves);
    rd_bool(&r, "useDungeons", &s->useDungeons);
    rd_int(&r, "dungeonChance", &s->dungeonChance);
    rd_bool(&r, "useStrongholds", &s->useStrongholds);
    rd_bool(&r, "useVillages", &s->useVillages);
    rd_bool(&r, "useMineShafts", &s->useMineShafts);
    rd_bool(&r, "useTemples", &s->useTemples);
    rd_bool(&r, "useMonuments", &s->useMonuments);
    rd_bool(&r, "useMansions", &s->useMansions);
    rd_bool(&r, "useRavines", &s->useRavines);
    rd_bool(&r, "useWaterLakes", &s->useWaterLakes);
    rd_int(&r, "waterLakeChance", &s->waterLakeChance);
    rd_bool(&r, "useLavaLakes", &s->useLavaLakes);
    rd_int(&r, "lavaLakeChance", &s->lavaLakeChance);
    rd_bool(&r, "useLavaOceans", &s->useLavaOceans);
    rd_int(&r, "fixedBiome", &s->fixedBiome);
    if (!r.failed) {
        if (s->fixedBiome >= 38 || s->fixedBiome < -1) s->fixedBiome = -1;
        else if (s->fixedBiome >= BIOME_HELL) s->fixedBiome += 2;
    }
    rd_int(&r, "biomeSize", &s->biomeSize);
    rd_int(&r, "riverSize", &s->riverSize);
#define ORE(name, field) \
    rd_int(&r, name "Size", &s->field##Size); rd_int(&r, name "Count", &s->field##Count); \
    rd_int(&r, name "MinHeight", &s->field##MinHeight); rd_int(&r, name "MaxHeight", &s->field##MaxHeight);
    ORE("dirt", dirt) ORE("gravel", gravel) ORE("granite", granite) ORE("diorite", diorite) ORE("andesite", andesite)
    ORE("coal", coal) ORE("iron", iron) ORE("gold", gold) ORE("redstone", redstone) ORE("diamond", diamond)
#undef ORE
    rd_int(&r, "lapisSize", &s->lapisSize);
    rd_int(&r, "lapisCount", &s->lapisCount);
    rd_int(&r, "lapisCenterHeight", &s->lapisCenterHeight);
    rd_int(&r, "lapisSpread", &s->lapisSpread);
    free(scan.m);
    return 1;
}

void overworld_init(ChunkGenerator *g) {
    jr_seed(&g->rand, g->seed);
    noise_octaves_init(&g->min_limit, &g->rand, 16);
    noise_octaves_init(&g->max_limit, &g->rand, 16);
    noise_octaves_init(&g->main_noise, &g->rand, 8);
    noise_perlin_init(&g->surface_noise, &g->rand, 4);
    noise_octaves_init(&g->scale_noise, &g->rand, 10);
    noise_octaves_init(&g->depth_noise, &g->rand, 16);
    noise_octaves_init(&g->forest_noise, &g->rand, 8);
    for (int i = -2; i <= 2; i++)
        for (int j = -2; j <= 2; j++)
            g->biome_weights[i + 2 + (j + 2) * 5] = 10.0f / (float)sqrt((double)((float)(i * i + j * j) + 0.2f));
    gen_settings_parse(&g->settings, g->options);
    g->sea_level = g->settings.seaLevel;
}

/* ChunkGeneratorOverworld.generateHeightmap */
static void generate_heightmap(ChunkGenerator *g, const int *biomes10, int x, int y, int z, double *height) {
    GenSettings *st = &g->settings;
    double depth[25], main_r[825], min_r[825], max_r[825];
    noise_octaves_gen2(&g->depth_noise, depth, x, z, 5, 5, st->depthNoiseScaleX, st->depthNoiseScaleZ);
    float cs = st->coordinateScale, hs = st->heightScale;
    noise_octaves_gen3(&g->main_noise, main_r, x, y, z, 5, 33, 5, (double)(cs / st->mainNoiseScaleX),
                       (double)(hs / st->mainNoiseScaleY), (double)(cs / st->mainNoiseScaleZ));
    noise_octaves_gen3(&g->min_limit, min_r, x, y, z, 5, 33, 5, (double)cs, (double)hs, (double)cs);
    noise_octaves_gen3(&g->max_limit, max_r, x, y, z, 5, 33, 5, (double)cs, (double)hs, (double)cs);
    int n4 = 0, n5 = 0;
    for (int i = 0; i < 5; i++) {
        for (int j = 0; j < 5; j++) {
            float f3 = 0.0f, f4 = 0.0f, f5 = 0.0f;
            const GenBiome *center = biome_get(biomes10[i + 2 + (j + 2) * 10]);
            if (!center) center = &gen_biomes[BIOME_PLAINS];
            for (int k = -2; k <= 2; k++) {
                for (int m = -2; m <= 2; m++) {
                    const GenBiome *b2 = biome_get(biomes10[i + k + 2 + (j + m + 2) * 10]);
                    if (!b2) b2 = &gen_biomes[BIOME_PLAINS];
                    float f6 = st->biomeDepthOffset + b2->base_height * st->biomeDepthWeight;
                    float f7 = st->biomeScaleOffset + b2->height_variation * st->biomeScaleWeight;
                    if (g->world_type == WT_AMPLIFIED && f6 > 0.0f) {
                        f6 = 1.0f + f6 * 2.0f;
                        f7 = 1.0f + f7 * 4.0f;
                    }
                    float f8 = g->biome_weights[k + 2 + (m + 2) * 5] / (f6 + 2.0f);
                    if (b2->base_height > center->base_height) f8 /= 2.0f;
                    f3 += f7 * f8;
                    f4 += f6 * f8;
                    f5 += f8;
                }
            }
            f3 /= f5;
            f4 /= f5;
            f3 = f3 * 0.9f + 0.1f;
            f4 = (f4 * 4.0f - 1.0f) / 8.0f;
            double d = depth[n5] / 8000.0;
            if (d < 0.0) d = -d * 0.3;
            d = d * 3.0 - 2.0;
            if (d < 0.0) {
                d /= 2.0;
                if (d < -1.0) d = -1.0;
                d /= 1.4;
                d /= 2.0;
            } else {
                if (d > 1.0) d = 1.0;
                d /= 8.0;
            }
            ++n5;
            double d2 = (double)f4;
            double d3 = (double)f3;
            d2 += d * 0.2;
            d2 = d2 * (double)st->baseSize / 8.0;
            double d4 = (double)st->baseSize + d2 * 4.0;
            for (int k = 0; k < 33; k++) {
                double d5 = ((double)k - d4) * (double)st->stretchY * 128.0 / 256.0 / d3;
                if (d5 < 0.0) d5 *= 4.0;
                double d6 = min_r[n4] / (double)st->lowerLimitScale;
                double d7 = max_r[n4] / (double)st->upperLimitScale;
                double d8 = (main_r[n4] / 10.0 + 1.0) / 2.0;
                double d9 = mh_clamped_lerp(d6, d7, d8) - d5;
                if (k > 29) {
                    double d10 = (double)((float)(k - 29) / 3.0f);
                    d9 = d9 * (1.0 - d10) + -10.0 * d10;
                }
                height[n4] = d9;
                ++n4;
            }
        }
    }
}

/* ChunkGeneratorOverworld.setBlocksInChunk */
static void set_blocks_in_chunk(ChunkGenerator *g, int cx, int cz, Primer *p) {
    int biomes10[100];
    double height[825];
    gen_provider_biomes_for_generation(g, cx * 4 - 2, cz * 4 - 2, 10, 10, biomes10);
    generate_heightmap(g, biomes10, cx * 4, 0, cz * 4, height);
    uint16_t stone = LEG(B_STONE, 0);
    uint16_t ocean = g->settings.useLavaOceans ? LEG(B_LAVA, 0) : LEG(B_WATER, 0);
    int sea = g->settings.seaLevel;
    for (int i = 0; i < 4; i++) {
        int n3 = i * 5, n4 = (i + 1) * 5;
        for (int j = 0; j < 4; j++) {
            int n5 = (n3 + j) * 33, n6 = (n3 + j + 1) * 33, n7 = (n4 + j) * 33, n8 = (n4 + j + 1) * 33;
            for (int k = 0; k < 32; k++) {
                double d2 = height[n5 + k], d3 = height[n6 + k], d4 = height[n7 + k], d5 = height[n8 + k];
                double d6 = (height[n5 + k + 1] - d2) * 0.125;
                double d7 = (height[n6 + k + 1] - d3) * 0.125;
                double d8 = (height[n7 + k + 1] - d4) * 0.125;
                double d9 = (height[n8 + k + 1] - d5) * 0.125;
                for (int i2 = 0; i2 < 8; i2++) {
                    double d11 = d2, d12 = d3;
                    double d13 = (d4 - d2) * 0.25;
                    double d14 = (d5 - d3) * 0.25;
                    for (int i3 = 0; i3 < 4; i3++) {
                        double d17 = (d12 - d11) * 0.25;
                        double d16 = d11 - d17;
                        for (int i4 = 0; i4 < 4; i4++) {
                            d16 += d17;
                            if (d16 > 0.0) primer_set(p, i * 4 + i3, k * 8 + i2, j * 4 + i4, stone);
                            else if (k * 8 + i2 < sea) primer_set(p, i * 4 + i3, k * 8 + i2, j * 4 + i4, ocean);
                        }
                        d11 += d13;
                        d12 += d14;
                    }
                    d2 += d6;
                    d3 += d7;
                    d4 += d8;
                    d5 += d9;
                }
            }
        }
    }
}

void overworld_fill_primer(ChunkGenerator *g, int cx, int cz, Primer *p) { set_blocks_in_chunk(g, cx, cz, p); }

/* render_lod.c (the horizon, a mod's sc.lod): the terrain's height and top block at points, without generating a
 * chunk. For each point (x, z) - block coordinates - the density column generate_heightmap computes at the 4-block grid
 * point that holds it, the same noises and the same biome weighting, and its highest block where setBlocksInChunk would
 * put stone (the column interpolated in y as it is there; in x and z the grid point's own); below the sea level the
 * sea's surface. The top block is the biome's, snow where it is cold enough at that height, water or ice on the sea.
 * Carvers and population are not run: no trees, no caves, no ores - what a height and a colour per cell of 2 to 32
 * blocks needs. biomes[i] is the 1:4 biome there. Points come in rows of n, `count` of them. */
void overworld_lod_heights(ChunkGenerator *g, const int *xs, const int *zs, int count, int *heights, uint16_t *tops,
                           int *biomes) {
    if (count <= 0) return;
    GenSettings *st = &g->settings;
    int gx0 = INT32_MAX, gz0 = INT32_MAX, gx1 = INT32_MIN, gz1 = INT32_MIN;
    for (int i = 0; i < count; i++) {
        int gx = xs[i] >> 2, gz = zs[i] >> 2;
        if (gx < gx0) gx0 = gx;
        if (gx > gx1) gx1 = gx;
        if (gz < gz0) gz0 = gz;
        if (gz > gz1) gz1 = gz;
    }
    int bw = gx1 - gx0 + 5, bh = gz1 - gz0 + 5;
    int *area = xmalloc(sizeof(int) * (size_t)(bw * bh));
    gen_provider_biomes_for_generation(g, gx0 - 2, gz0 - 2, bw, bh, area);
    float cs = st->coordinateScale, hs = st->heightScale;
    uint16_t water = g->settings.useLavaOceans ? LEG(B_LAVA, 0) : LEG(B_WATER, 0);
    for (int p = 0; p < count; p++) {
        int gx = xs[p] >> 2, gz = zs[p] >> 2;
        double depth, main_r[33], min_r[33], max_r[33], col[33];
        noise_octaves_gen2(&g->depth_noise, &depth, gx, gz, 1, 1, st->depthNoiseScaleX, st->depthNoiseScaleZ);
        noise_octaves_gen3(&g->main_noise, main_r, gx, 0, gz, 1, 33, 1, (double)(cs / st->mainNoiseScaleX),
                           (double)(hs / st->mainNoiseScaleY), (double)(cs / st->mainNoiseScaleZ));
        noise_octaves_gen3(&g->min_limit, min_r, gx, 0, gz, 1, 33, 1, (double)cs, (double)hs, (double)cs);
        noise_octaves_gen3(&g->max_limit, max_r, gx, 0, gz, 1, 33, 1, (double)cs, (double)hs, (double)cs);
        int ax = gx - gx0 + 2, az = gz - gz0 + 2;
        const GenBiome *center = biome_get(area[ax + az * bw]);
        if (!center) center = &gen_biomes[BIOME_PLAINS];
        float f3 = 0.0f, f4 = 0.0f, f5 = 0.0f;
        for (int k = -2; k <= 2; k++)
            for (int m = -2; m <= 2; m++) {
                const GenBiome *b2 = biome_get(area[ax + k + (az + m) * bw]);
                if (!b2) b2 = &gen_biomes[BIOME_PLAINS];
                float f6 = st->biomeDepthOffset + b2->base_height * st->biomeDepthWeight;
                float f7 = st->biomeScaleOffset + b2->height_variation * st->biomeScaleWeight;
                if (g->world_type == WT_AMPLIFIED && f6 > 0.0f) { f6 = 1.0f + f6 * 2.0f; f7 = 1.0f + f7 * 4.0f; }
                float f8 = g->biome_weights[k + 2 + (m + 2) * 5] / (f6 + 2.0f);
                if (b2->base_height > center->base_height) f8 /= 2.0f;
                f3 += f7 * f8;
                f4 += f6 * f8;
                f5 += f8;
            }
        f3 /= f5;
        f4 /= f5;
        f3 = f3 * 0.9f + 0.1f;
        f4 = (f4 * 4.0f - 1.0f) / 8.0f;
        double dd = depth / 8000.0;
        if (dd < 0.0) dd = -dd * 0.3;
        dd = dd * 3.0 - 2.0;
        if (dd < 0.0) { dd /= 2.0; if (dd < -1.0) dd = -1.0; dd /= 1.4; dd /= 2.0; }
        else { if (dd > 1.0) dd = 1.0; dd /= 8.0; }
        double d2 = (double)f4 + dd * 0.2, d3 = (double)f3;
        d2 = d2 * (double)st->baseSize / 8.0;
        double d4 = (double)st->baseSize + d2 * 4.0;
        for (int k = 0; k < 33; k++) {
            double d5 = ((double)k - d4) * (double)st->stretchY * 128.0 / 256.0 / d3;
            if (d5 < 0.0) d5 *= 4.0;
            double d9 = mh_clamped_lerp(min_r[k] / (double)st->lowerLimitScale, max_r[k] / (double)st->upperLimitScale,
                                        (main_r[k] / 10.0 + 1.0) / 2.0) - d5;
            if (k > 29) { double d10 = (double)((float)(k - 29) / 3.0f); d9 = d9 * (1.0 - d10) + -10.0 * d10; }
            col[k] = d9;
        }
        int top = 0;
        for (int k = 31; k >= 0 && !top; k--)
            for (int i2 = 7; i2 >= 0; i2--)
                if (col[k] + (col[k + 1] - col[k]) * 0.125 * i2 > 0.0) { top = k * 8 + i2 + 1; break; }
        int id = area[ax + az * bw];
        const GenBiome *b = biome_get(id);
        if (!b) b = &gen_biomes[BIOME_PLAINS];
        uint16_t tb = b->top_block ? b->top_block : LEG(B_GRASS, 0);
        if (top <= g->sea_level) {
            top = g->sea_level;
            tb = water;
            if (gen_biome_temperature_at(id, xs[p], top, zs[p]) < 0.15f) tb = LEG(B_ICE, 0);
        } else if (gen_biome_temperature_at(id, xs[p], top, zs[p]) < 0.15f && LEG_ID(tb) != B_SAND) {
            tb = LEG(B_SNOW_LAYER, 0);
        }
        heights[p] = top;
        tops[p] = tb;
        biomes[p] = id;
    }
    free(area);
}


Chunk *overworld_generate(ChunkGenerator *g, World *w, int cx, int cz) {
    jr_seed(&g->rand, jl_add(jl_mul((int64_t)cx, 341873128712LL), jl_mul((int64_t)cz, 132897987541LL)));
    Primer *p = xcalloc(1, sizeof *p);
    set_blocks_in_chunk(g, cx, cz, p);
    int biomes[256];
    gen_provider_biomes(g, cx * 16, cz * 16, 16, 16, biomes);
    /* replaceBiomeBlocks, which Forge begins with ChunkGeneratorEvent.ReplaceBiomeBlocks: a handler that denies it
     * has the primer as it left it, with no surface */
    if (!(g_gen_event_mask & (1u << GEV_REPLACE_BIOME_BLOCKS)) || !g_gen_replace_biome_blocks_hook
        || g_gen_replace_biome_blocks_hook(w, cx, cz, p)) {
    double depth_buf[256];
    noise_perlin_region(&g->surface_noise, depth_buf, (double)(cx * 16), (double)(cz * 16), 16, 16, 0.0625, 0.0625, 1.0, 0.5);
    for (int i = 0; i < 16; i++)
        for (int j = 0; j < 16; j++)
            biome_gen_terrain_blocks(g, biomes[j + i * 16], g->seed, g->sea_level, &g->rand, p, cx * 16 + i, cz * 16 + j, depth_buf[j + i * 16]);
    }
    /* the map generators an InitMapGenEvent handler replaced are the mod's own objects (gen.c gen_map_gens) */
    unsigned mods_gens = gen_map_gens(g, w);
    if (g->settings.useCaves) {
        if (mods_gens & (1u << EVM_CAVE)) g_gen_map_gen_carve_hook(w, EVM_CAVE, cx, cz, p);
        else carve_caves(g, cx, cz, p);
    }
    if (g->settings.useRavines) {
        if (mods_gens & (1u << EVM_RAVINE)) g_gen_map_gen_carve_hook(w, EVM_RAVINE, cx, cz, p);
        else carve_ravines(g, cx, cz, p);
    }
    /* structs_generate is NOT called here: it only warms the structure start maps (it ignores the primer),
     * but it mutates them, does disk IO and reads live chunks, so it runs on the game thread in
     * world_get_chunk via gen_warm_structures, leaving this function a pure function of (seed, cx, cz). */
    Chunk *c = gen_chunk_from_primer(p, cx, cz);
    for (int i = 0; i < 256; i++) c->biomes[i] = (uint8_t)biomes[i];
    free(p);
    return c;
}

void overworld_populate(ChunkGenerator *g, World *w, int cx, int cz) {
    GenSettings *st = &g->settings;
    int bx = cx * 16, bz = cz * 16;
    int biome = gw_biome(w, bx + 16, bz + 16);
    jr_seed(&g->rand, g->seed);
    int64_t l1 = jl_add(jr_next_long(&g->rand) / 2 * 2, 1);
    int64_t l2 = jl_add(jr_next_long(&g->rand) / 2 * 2, 1);
    jr_seed(&g->rand, jl_add(jl_mul((int64_t)cx, l1), jl_mul((int64_t)cz, l2)) ^ g->seed);
    int village = 0;
    JRandom *r = &g->rand;
    /* Forge's events (gen_biome.h), where its patch to ChunkGeneratorOverworld.populate posts them */
    gen_ev(GEV_POP_PRE, 0, w, r, cx, cz, 0, 0, 0, 0);
    if (g->map_features) village = structs_generate_structure(g, w, &g->rand, cx, cz);
    if (biome != BIOME_DESERT && biome != BIOME_DESERT_HILLS && st->useWaterLakes && !village && st->waterLakeChance > 0 &&
        gr_int(r, st->waterLakeChance) == 0 && gen_ev(GEV_POPULATE, EVP_LAKE, w, r, cx, cz, 0, 0, 0, village)) {
        int x = gr_int(r, 16) + 8, y = gr_int(r, 256), z = gr_int(r, 16) + 8;
        feature_lake(w, r, bx + x, y, bz + z, B_WATER);
    }
    if (!village && st->lavaLakeChance / 10 > 0 && gr_int(r, st->lavaLakeChance / 10) == 0 && st->useLavaLakes
        && gen_ev(GEV_POPULATE, EVP_LAVA, w, r, cx, cz, 0, 0, 0, village)) {
        int x = gr_int(r, 16) + 8;
        int y = gr_int(r, gr_int(r, 248) + 8);
        int z = gr_int(r, 16) + 8;
        if (y < g->sea_level || (st->lavaLakeChance / 8 > 0 && gr_int(r, st->lavaLakeChance / 8) == 0))
            feature_lake(w, r, bx + x, y, bz + z, B_LAVA);
    }
    if (st->useDungeons && gen_ev(GEV_POPULATE, EVP_DUNGEON, w, r, cx, cz, 0, 0, 0, village)) {
        for (int i = 0; i < st->dungeonChance; i++) {
            int x = gr_int(r, 16) + 8, y = gr_int(r, 256), z = gr_int(r, 16) + 8;
            feature_dungeon(w, r, bx + x, y, bz + z);
        }
    }
    biome_decorate(g, w, r, biome, bx, bz);
    if (gen_ev(GEV_POPULATE, EVP_ANIMALS, w, r, cx, cz, 0, 0, 0, village))
        entity_world_gen_spawning(w, biome, cx, cz, r);    /* WorldEntitySpawner.performWorldGenSpawning */
    if (gen_ev(GEV_POPULATE, EVP_ICE, w, r, cx, cz, 0, 0, 0, village))
        for (int i = 0; i < 16; i++)
            for (int j = 0; j < 16; j++) {
                int x = bx + 8 + i, z = bz + 8 + j;
                int py = gw_precipitation_height(w, x, z);
                if (gw_can_block_freeze(w, x, py - 1, z, 0)) gw_set(w, x, py - 1, z, LEG(B_ICE, 0), 2);
                if (gw_can_snow_at(w, x, py, z, 1)) gw_set(w, x, py, z, LEG(B_SNOW_LAYER, 0), 2);
            }
    gen_ev(GEV_POP_POST, 0, w, r, cx, cz, 0, 0, 0, village);
}

int overworld_generate_structures(ChunkGenerator *g, World *w, Chunk *c, int cx, int cz) {
    if (g->settings.useMonuments && g->map_features && c->inhabited_time < 3600)
        return structs_generate_monument(g, w, &g->rand, cx, cz);
    return 0;
}
