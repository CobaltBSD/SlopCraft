/* net_protocol.c - PacketBuffer (VarInt/VarLong/String/BlockPos/UUID/NBT/ItemStack), NettyVarint21FrameDecoder /
 * Encoder, NettyCompressionDecoder / Encoder, the encrypting codec hookup, ITextComponent JSON formatting and the
 * network form of BlockStateContainer (palette + BitArray). */
#include "net.h"
#include "item.h"   /* ITEM_ID_LIMIT: FML's registry sync */
#include "sc_thread.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define SECT "\xC2\xA7"

/* ================================================================== VarInt / VarLong / BlockPos */
int net_varint_size(int32_t v) {
    uint32_t u = (uint32_t)v;
    int n = 1;
    while (u >= 0x80) { u >>= 7; n++; }
    return n;
}

int net_varint_encode(int32_t v, uint8_t *out) {
    uint32_t u = (uint32_t)v;
    int n = 0;
    do {
        uint8_t b = (uint8_t)(u & 0x7F);
        u >>= 7;
        if (u) b |= 0x80;
        out[n++] = b;
    } while (u);
    return n;
}

int net_varint_decode(const uint8_t *p, size_t len, int32_t *out) {
    uint32_t v = 0;
    for (int i = 0; i < 5; i++) {
        if ((size_t)i >= len) return 0;
        v |= (uint32_t)(p[i] & 0x7F) << (7 * i);
        if (!(p[i] & 0x80)) { *out = (int32_t)v; return i + 1; }
    }
    return -1;   /* "VarInt too big" */
}

int net_varlong_encode(int64_t v, uint8_t *out) {
    uint64_t u = (uint64_t)v;
    int n = 0;
    do {
        uint8_t b = (uint8_t)(u & 0x7F);
        u >>= 7;
        if (u) b |= 0x80;
        out[n++] = b;
    } while (u);
    return n;
}

int net_varlong_decode(const uint8_t *p, size_t len, int64_t *out) {
    uint64_t v = 0;
    for (int i = 0; i < 10; i++) {
        if ((size_t)i >= len) return 0;
        v |= (uint64_t)(p[i] & 0x7F) << (7 * i);
        if (!(p[i] & 0x80)) { *out = (int64_t)v; return i + 1; }
    }
    return -1;
}

int64_t net_pos_encode(int x, int y, int z) {
    return (int64_t)(((uint64_t)(x & 0x3FFFFFF) << 38) | ((uint64_t)(y & 0xFFF) << 26) | (uint64_t)(z & 0x3FFFFFF));
}

void net_pos_decode(int64_t v, int *x, int *y, int *z) {
    uint64_t u = (uint64_t)v;
    int32_t xx = (int32_t)(u >> 38), yy = (int32_t)((u >> 26) & 0xFFF), zz = (int32_t)(u & 0x3FFFFFF);
    if (xx >= 1 << 25) xx -= 1 << 26;
    if (yy >= 1 << 11) yy -= 1 << 12;
    if (zz >= 1 << 25) zz -= 1 << 26;
    *x = xx; *y = yy; *z = zz;
}

/* ================================================================== writers */
void pw_u8(Buf *b, int v) { uint8_t c = (uint8_t)v; buf_push(b, &c, 1); }
void pw_bool(Buf *b, int v) { pw_u8(b, v ? 1 : 0); }
void pw_i16(Buf *b, int v) { uint8_t t[2] = {(uint8_t)(v >> 8), (uint8_t)v}; buf_push(b, t, 2); }
void pw_i32(Buf *b, int32_t v) {
    uint32_t u = (uint32_t)v;
    uint8_t t[4] = {(uint8_t)(u >> 24), (uint8_t)(u >> 16), (uint8_t)(u >> 8), (uint8_t)u};
    buf_push(b, t, 4);
}
void pw_i64(Buf *b, int64_t v) {
    uint64_t u = (uint64_t)v;
    uint8_t t[8];
    for (int i = 0; i < 8; i++) t[i] = (uint8_t)(u >> (56 - 8 * i));
    buf_push(b, t, 8);
}
void pw_f32(Buf *b, float v) { uint32_t u; memcpy(&u, &v, 4); pw_i32(b, (int32_t)u); }
void pw_f64(Buf *b, double v) { uint64_t u; memcpy(&u, &v, 8); pw_i64(b, (int64_t)u); }
void pw_varint(Buf *b, int32_t v) { uint8_t t[5]; buf_push(b, t, (size_t)net_varint_encode(v, t)); }
void pw_varlong(Buf *b, int64_t v) { uint8_t t[10]; buf_push(b, t, (size_t)net_varlong_encode(v, t)); }
void pw_bytes(Buf *b, const uint8_t *p, size_t n) { if (n) buf_push(b, p, n); }
void pw_bytearray(Buf *b, const uint8_t *p, size_t n) { pw_varint(b, (int32_t)n); pw_bytes(b, p, n); }
void pw_string(Buf *b, const char *s) {
    size_t n = s ? strlen(s) : 0;
    pw_varint(b, (int32_t)n);
    pw_bytes(b, (const uint8_t *)s, n);
}
void pw_position(Buf *b, int x, int y, int z) { pw_i64(b, net_pos_encode(x, y, z)); }
void pw_uuid(Buf *b, const uint8_t uuid[16]) { buf_push(b, uuid, 16); }

void pw_nbt(Buf *b, const Nbt *c) {
    if (!c) { pw_u8(b, 0); return; }
    size_t n;
    uint8_t *raw = nbt_serialize(c, &n);
    pw_bytes(b, raw, n);
    free(raw);
}

/* [luaent] Item.getNBTShareTag: what of a stack's tag goes over the wire - its capabilities (the "ForgeCaps" the engine
 * keeps in the tag, item.c stack_to_nbt) only where the mod layer says they are synced. NULL without one. */
Nbt *(*g_stack_share_tag_hook)(const ItemStack *s);

void pw_slot(Buf *b, const ItemStack *s) {
    if (!s || stack_empty(s)) { pw_i16(b, -1); return; }
    pw_i16(b, fml_item_out(s->id));   /* [fgmisc] the server's number for it (FML's registry sync; else the same) */
    pw_u8(b, s->count);
    pw_i16(b, s->damage);
    if (s->tag && g_stack_share_tag_hook && nbt_get(s->tag, "ForgeCaps")) {
        Nbt *share = g_stack_share_tag_hook(s);
        pw_nbt(b, share);
        nbt_free(share);
        return;
    }
    pw_nbt(b, s->tag);
}

/* ================================================================== readers */
void pr_init(PRead *r, const uint8_t *data, size_t len) {
    r->data = data; r->len = len; r->pos = 0; r->err = 0;
    r->fail = PR_FAIL_NONE; r->fail_pos = 0; r->fail_a = r->fail_b = 0;
}

/* the first failure only: what vanilla's ByteBuf threw is the first thing that went wrong */
static void pr_fail(PRead *r, int kind, size_t pos, long long a, long long b) {
    if (r->err) return;
    r->err = 1;
    r->fail = kind;
    r->fail_pos = pos;
    r->fail_a = a;
    r->fail_b = b;
    r->pos = r->len;
}

int pr_exception_text(const PRead *r, size_t id_len, int heap, char *out, size_t n) {
    long long ridx = (long long)(id_len + r->fail_pos), widx = (long long)(id_len + r->len);
    const char *buf = heap ? "UnpooledHeapByteBuf" : "PooledUnsafeDirectByteBuf";
    switch (r->fail) {
    case PR_FAIL_BOUNDS:
        /* AbstractByteBuf.checkReadableBytes0 */
        snprintf(out, n, "java.lang.IndexOutOfBoundsException: readerIndex(%lld) + length(%lld) exceeds writerIndex(%lld): "
                 "%s(ridx: %lld, widx: %lld, cap: %lld)", ridx, r->fail_a, widx, buf, ridx, widx, widx);
        return 1;
    case PR_FAIL_VARINT: snprintf(out, n, "java.lang.RuntimeException: VarInt too big"); return 1;
    case PR_FAIL_VARLONG: snprintf(out, n, "java.lang.RuntimeException: VarLong too big"); return 1;
    /* PacketBuffer.readString's own DecoderExceptions are rethrown as they are, so no class name in front */
    case PR_FAIL_STRING_LONG:
        snprintf(out, n, "The received encoded string buffer length is longer than maximum allowed (%lld > %lld)", r->fail_a, r->fail_b);
        return 2;
    case PR_FAIL_STRING_NEGATIVE:
        snprintf(out, n, "The received encoded string buffer length is less than zero! Weird string!");
        return 2;
    case PR_FAIL_STRING_CHARS:
        snprintf(out, n, "The received string length is longer than maximum allowed (%lld > %lld)", r->fail_a, r->fail_b);
        return 2;
    case PR_FAIL_STRING_INDEX:
        /* toString(readerIndex, length, UTF_8) past the end: AbstractByteBuf.checkIndex0 */
        snprintf(out, n, "java.lang.IndexOutOfBoundsException: index: %lld, length: %lld (expected: range(0, %lld))", ridx, r->fail_a, widx);
        return 1;
    case PR_FAIL_ARRAY_LONG:
        snprintf(out, n, "ByteArray with size %lld is bigger than allowed %lld", r->fail_a, r->fail_b);
        return 2;
    case PR_FAIL_ARRAY_NEGATIVE: snprintf(out, n, "java.lang.NegativeArraySizeException"); return 1;
    /* readCompoundTag wraps the IOException of CompressedStreamTools.read in an EncoderException */
    case PR_FAIL_NBT_EOF: snprintf(out, n, "io.netty.handler.codec.EncoderException: java.io.EOFException"); return 1;
    case PR_FAIL_NBT_BIG:
        snprintf(out, n, "java.lang.RuntimeException: Tried to read NBT tag that was too big; tried to allocate: %lldbytes where max allowed: 2097152", r->fail_a);
        return 1;
    default: return 0;
    }
}
size_t pr_remaining(const PRead *r) { return r->pos < r->len ? r->len - r->pos : 0; }

const uint8_t *pr_ptr(PRead *r, size_t n) {
    if (r->err) return NULL;
    if (n > pr_remaining(r)) { pr_fail(r, PR_FAIL_BOUNDS, r->pos, (long long)n, 0); return NULL; }
    const uint8_t *p = r->data + r->pos;
    r->pos += n;
    return p;
}

int pr_bytes(PRead *r, uint8_t *out, size_t n) {
    const uint8_t *p = pr_ptr(r, n);
    if (!p) { if (n) memset(out, 0, n); return 0; }
    memcpy(out, p, n);
    return 1;
}

int pr_u8(PRead *r) { const uint8_t *p = pr_ptr(r, 1); return p ? p[0] : 0; }
int pr_i8(PRead *r) { return (int)(int8_t)pr_u8(r); }
int pr_bool(PRead *r) { return pr_u8(r) != 0; }
int pr_u16(PRead *r) { const uint8_t *p = pr_ptr(r, 2); return p ? (p[0] << 8 | p[1]) : 0; }
int pr_i16(PRead *r) { return (int)(int16_t)pr_u16(r); }
int32_t pr_i32(PRead *r) {
    const uint8_t *p = pr_ptr(r, 4);
    return p ? (int32_t)((uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]) : 0;
}
int64_t pr_i64(PRead *r) {
    const uint8_t *p = pr_ptr(r, 8);
    if (!p) return 0;
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v = (v << 8) | p[i];
    return (int64_t)v;
}
float pr_f32(PRead *r) { uint32_t u = (uint32_t)pr_i32(r); float f; memcpy(&f, &u, 4); return f; }
double pr_f64(PRead *r) { uint64_t u = (uint64_t)pr_i64(r); double d; memcpy(&d, &u, 8); return d; }

int32_t pr_varint(PRead *r) {
    if (r->err) return 0;
    int32_t v;
    int n = net_varint_decode(r->data + r->pos, pr_remaining(r), &v);
    /* PacketBuffer.readVarInt reads a byte at a time: out of bytes is readByte's bounds check, a sixth byte "too big" */
    if (n == 0) { pr_fail(r, PR_FAIL_BOUNDS, r->len, 1, 0); return 0; }
    if (n < 0) { pr_fail(r, PR_FAIL_VARINT, r->pos, 0, 0); return 0; }
    r->pos += (size_t)n;
    return v;
}

int64_t pr_varlong(PRead *r) {
    if (r->err) return 0;
    int64_t v;
    int n = net_varlong_decode(r->data + r->pos, pr_remaining(r), &v);
    if (n == 0) { pr_fail(r, PR_FAIL_BOUNDS, r->len, 1, 0); return 0; }
    if (n < 0) { pr_fail(r, PR_FAIL_VARLONG, r->pos, 0, 0); return 0; }
    r->pos += (size_t)n;
    return v;
}

uint8_t *pr_bytearray(PRead *r, size_t *len, size_t max) {
    int32_t n = pr_varint(r);
    if (r->err) { *len = 0; return NULL; }
    /* readByteArray(max): "bigger than allowed", and new byte[negative] */
    if (n >= 0 && (size_t)n > max) { pr_fail(r, PR_FAIL_ARRAY_LONG, r->pos, n, (long long)max); *len = 0; return NULL; }
    if (n < 0) { pr_fail(r, PR_FAIL_ARRAY_NEGATIVE, r->pos, n, 0); *len = 0; return NULL; }
    const uint8_t *p = pr_ptr(r, (size_t)n);
    if (!p) { *len = 0; return NULL; }
    uint8_t *out = xmalloc((size_t)n + 1);
    memcpy(out, p, (size_t)n);
    out[n] = 0;
    *len = (size_t)n;
    return out;
}

/* PacketBuffer.readString(max): the byte length against max * 4, the bytes as UTF-8, then the length in chars (UTF-16
 * units) against max */
static const uint8_t *pr_string_raw(PRead *r, int max_chars, size_t *len) {
    *len = 0;
    int32_t n = pr_varint(r);
    if (r->err) return NULL;
    if ((int64_t)n > (int64_t)max_chars * 4) { pr_fail(r, PR_FAIL_STRING_LONG, r->pos, n, (long long)max_chars * 4); return NULL; }
    if (n < 0) { pr_fail(r, PR_FAIL_STRING_NEGATIVE, r->pos, n, 0); return NULL; }
    if ((size_t)n > pr_remaining(r)) { pr_fail(r, PR_FAIL_STRING_INDEX, r->pos, n, 0); return NULL; }
    const uint8_t *p = r->data + r->pos;
    long long units = 0;
    for (int32_t i = 0; i < n; i++) {
        uint8_t c = p[i];
        if ((c & 0xC0) == 0x80) continue;           /* a continuation byte */
        units += (c & 0xF8) == 0xF0 ? 2 : 1;          /* a 4-byte sequence is a surrogate pair */
    }
    if (units > max_chars) { pr_fail(r, PR_FAIL_STRING_CHARS, r->pos, units, max_chars); return NULL; }
    r->pos += (size_t)n;
    *len = (size_t)n;
    return p;
}

int pr_string(PRead *r, char *out, size_t out_size, int max_chars) {
    size_t n;
    const uint8_t *p = pr_string_raw(r, max_chars, &n);
    if (out_size == 0) return (int)n;
    size_t k = n < out_size - 1 ? n : out_size - 1;
    if (p) memcpy(out, p, k);
    else k = 0;
    out[k] = 0;
    return (int)n;
}

char *pr_string_alloc(PRead *r, int max_chars) {
    size_t n;
    const uint8_t *p = pr_string_raw(r, max_chars, &n);
    char *s = xmalloc(n + 1);
    if (p) memcpy(s, p, n);
    s[p ? n : 0] = 0;
    return s;
}

void pr_position(PRead *r, int *x, int *y, int *z) { net_pos_decode(pr_i64(r), x, y, z); }
void pr_uuid(PRead *r, uint8_t out[16]) { pr_bytes(r, out, 16); }

/* ---- NBT sizing (so that NBT embedded in a packet can be handed to nbt_parse) ---- */
static int nbt_skip_payload(const uint8_t *p, size_t len, size_t *pos, int type, int depth) {
    if (depth > 512) return 0;
#define NEED(n) do { if ((size_t)(n) > len - *pos) return 0; } while (0)
    switch (type) {
    case TAG_END: return 1;
    case TAG_BYTE: NEED(1); *pos += 1; return 1;
    case TAG_SHORT: NEED(2); *pos += 2; return 1;
    case TAG_INT: case TAG_FLOAT: NEED(4); *pos += 4; return 1;
    case TAG_LONG: case TAG_DOUBLE: NEED(8); *pos += 8; return 1;
    case TAG_BYTE_ARRAY: case TAG_INT_ARRAY: case TAG_LONG_ARRAY: {
        NEED(4);
        int32_t n = (int32_t)((uint32_t)p[*pos] << 24 | (uint32_t)p[*pos + 1] << 16 | (uint32_t)p[*pos + 2] << 8 | p[*pos + 3]);
        *pos += 4;
        if (n < 0) return 0;
        uint64_t sz = (uint64_t)n * (type == TAG_BYTE_ARRAY ? 1u : type == TAG_INT_ARRAY ? 4u : 8u);
        if (sz > len - *pos) return 0;
        *pos += (size_t)sz;
        return 1;
    }
    case TAG_STRING: {
        NEED(2);
        size_t n = (size_t)(p[*pos] << 8 | p[*pos + 1]);
        *pos += 2;
        NEED(n);
        *pos += n;
        return 1;
    }
    case TAG_LIST: {
        NEED(5);
        int et = p[*pos];
        int32_t n = (int32_t)((uint32_t)p[*pos + 1] << 24 | (uint32_t)p[*pos + 2] << 16 | (uint32_t)p[*pos + 3] << 8 | p[*pos + 4]);
        *pos += 5;
        if (n < 0 || et > TAG_LONG_ARRAY) return 0;
        for (int32_t i = 0; i < n; i++) if (!nbt_skip_payload(p, len, pos, et, depth + 1)) return 0;
        return 1;
    }
    case TAG_COMPOUND:
        for (;;) {
            NEED(1);
            int t = p[(*pos)++];
            if (t == TAG_END) return 1;
            if (t > TAG_LONG_ARRAY) return 0;
            NEED(2);
            size_t n = (size_t)(p[*pos] << 8 | p[*pos + 1]);
            *pos += 2;
            NEED(n);
            *pos += n;
            if (!nbt_skip_payload(p, len, pos, t, depth + 1)) return 0;
        }
    default: return 0;
    }
#undef NEED
}

size_t net_nbt_size(const uint8_t *p, size_t len) {
    if (len < 1) return 0;
    int type = p[0];
    if (type == TAG_END) return 1;
    if (type > TAG_LONG_ARRAY || len < 3) return 0;
    size_t pos = 1;
    size_t n = (size_t)(p[1] << 8 | p[2]);
    pos += 2;
    if (n > len - pos) return 0;
    pos += n;
    if (!nbt_skip_payload(p, len, &pos, type, 0)) return 0;
    return pos;
}

Nbt *pr_nbt(PRead *r) {
    if (r->err) return NULL;
    size_t avail = pr_remaining(r);
    if (avail < 1) { pr_fail(r, PR_FAIL_BOUNDS, r->pos, 1, 0); return NULL; }
    if (r->data[r->pos] == TAG_END) { r->pos++; return NULL; }
    size_t n = net_nbt_size(r->data + r->pos, avail);
    if (n == 0) { pr_fail(r, PR_FAIL_NBT_EOF, r->pos, 0, 0); return NULL; }
    if (n > 2097152) { pr_fail(r, PR_FAIL_NBT_BIG, r->pos, (long long)n, 0); return NULL; }
    Nbt *t = nbt_parse(r->data + r->pos, n);
    if (!t) { pr_fail(r, PR_FAIL_NBT_EOF, r->pos, 0, 0); return NULL; }
    r->pos += n;
    return t;
}

ItemStack pr_slot(PRead *r) {
    ItemStack s;
    memset(&s, 0, sizeof s);
    int id = pr_i16(r);
    if (id < 0 || r->err) return s;
    s.id = fml_item_in(id);   /* [fgmisc] the server's number, as this game's (FML's registry sync; else the same) */
    s.count = pr_i8(r);
    s.damage = pr_i16(r);
    s.tag = pr_nbt(r);
    if (r->err) { nbt_free(s.tag); memset(&s, 0, sizeof s); }
    return s;
}

/* ================================================================== uuid / base64 / addresses */
void net_uuid_to_string(const uint8_t u[16], char out[37]) {
    static const char HEX[] = "0123456789abcdef";
    int k = 0;
    for (int i = 0; i < 16; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10) out[k++] = '-';
        out[k++] = HEX[u[i] >> 4];
        out[k++] = HEX[u[i] & 15];
    }
    out[k] = 0;
}

static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int net_uuid_parse(const char *s, uint8_t out[16]) {
    int n = 0, hi = -1;
    for (; *s && n < 16; s++) {
        if (*s == '-') continue;
        int v = hexval((unsigned char)*s);
        if (v < 0) return 0;
        if (hi < 0) hi = v;
        else { out[n++] = (uint8_t)(hi << 4 | v); hi = -1; }
    }
    return n == 16;
}

uint8_t *net_base64_decode(const char *s, size_t *out_len) {
    size_t n = strlen(s);
    uint8_t *out = xmalloc(n * 3 / 4 + 4);
    size_t k = 0;
    uint32_t acc = 0;
    int bits = 0;
    for (size_t i = 0; i < n; i++) {
        int c = (unsigned char)s[i], v;
        if (c >= 'A' && c <= 'Z') v = c - 'A';
        else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
        else if (c >= '0' && c <= '9') v = c - '0' + 52;
        else if (c == '+' || c == '-') v = 62;
        else if (c == '/' || c == '_') v = 63;
        else if (c == '=') break;
        else continue;
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) { bits -= 8; out[k++] = (uint8_t)(acc >> bits); }
    }
    *out_len = k;
    return out;
}

/* Integer.parseInt(s.trim()) or def (ServerAddress.getInt): an optional sign, decimal digits, the int range */
static int java_parse_int(const char *s, size_t len, int def) {
    while (len && (unsigned char)*s <= ' ') { s++; len--; }                 /* String.trim: everything <= U+0020 */
    while (len && (unsigned char)s[len - 1] <= ' ') len--;
    if (!len) return def;
    int neg = 0;
    size_t i = 0;
    if (s[0] == '-' || s[0] == '+') { neg = s[0] == '-'; i = 1; if (len == 1) return def; }
    long long v = 0;
    for (; i < len; i++) {
        if (s[i] < '0' || s[i] > '9') return def;
        v = v * 10 + (s[i] - '0');
        if (v > 2147483648LL) return def;
    }
    if (neg) v = -v;
    if (v > 2147483647LL || v < -2147483648LL) return def;
    return (int)v;
}

/* ServerAddress.fromString without the SRV step (net_dns.c does that for port 25565). String.split(":") drops the
 * trailing empty parts; a "[...]" prefix is an IPv6 literal, with ":port" after the "]" (after trim()); more than two
 * parts otherwise means the whole string is the host (a bare IPv6 literal); the port is getInt's, 25565 when it does
 * not parse. Nothing is trimmed but what vanilla trims. */
void net_parse_address(const char *s, char *host, size_t host_len, int *port) {
    *port = NET_DEFAULT_PORT;
    size_t len = strlen(s);
    if (s[0] == '[') {
        const char *close = strchr(s, ']');
        if (close && close > s) {
            snprintf(host, host_len, "%.*s", (int)(close - s - 1), s + 1);
            const char *rest = close + 1;
            size_t rl = strlen(rest);
            while (rl && (unsigned char)*rest <= ' ') { rest++; rl--; }   /* trim() */
            while (rl && (unsigned char)rest[rl - 1] <= ' ') rl--;
            if (rl && rest[0] == ':') *port = java_parse_int(rest + 1, rl - 1, NET_DEFAULT_PORT);
            return;
        }
    }
    /* split(":"): the parts, trailing empty ones dropped */
    size_t parts = 0, last_nonempty = 0;
    const char *first_colon = strchr(s, ':');
    {
        const char *p = s;
        for (;;) {
            const char *c = strchr(p, ':');
            size_t pl = c ? (size_t)(c - p) : strlen(p);
            parts++;
            if (pl) last_nonempty = parts;
            if (!c) break;
            p = c + 1;
        }
        if (len == 0) last_nonempty = 1;            /* "".split(":") is [""] */
        parts = last_nonempty;
    }
    if (parts > 2 || !first_colon) { snprintf(host, host_len, "%s", s); return; }
    snprintf(host, host_len, "%.*s", (int)(first_colon - s), s);
    if (parts == 2) {
        const char *ps = first_colon + 1;
        const char *pe = strchr(ps, ':');
        *port = java_parse_int(ps, pe ? (size_t)(pe - ps) : strlen(ps), NET_DEFAULT_PORT);
    }
}

/* ================================================================== framing / compression / connection */
#define MAX_PACKET 2097152

void net_frame_packet(Buf *out, int compression, int id, const uint8_t *payload, size_t len) {
    Buf body = {0};
    pw_varint(&body, id);
    pw_bytes(&body, payload, len);
    if (compression >= 0) {
        Buf c = {0};
        if (body.len < (size_t)compression) {
            pw_varint(&c, 0);
            pw_bytes(&c, body.data, body.len);
        } else {
            size_t zn;
            uint8_t *z = zlib_compress_fast(body.data, body.len, &zn);   /* any valid stream: compress.c */
            pw_varint(&c, (int32_t)body.len);
            pw_bytes(&c, z, zn);
            free(z);
        }
        buf_free(&body);
        body = c;
    }
    pw_varint(out, (int32_t)body.len);
    pw_bytes(out, body.data, body.len);
    buf_free(&body);
}

int net_unframe_packet(const uint8_t *p, size_t len, int compression, Buf *frame_out, char *err, size_t errlen) {
    int32_t flen;
    /* NettyVarint21FrameDecoder: at most 3 length bytes */
    int n = net_varint_decode(p, len < 3 ? len : 3, &flen);
    if (n == 0) {
        if (len >= 3) { snprintf(err, errlen, "length wider than 21-bit"); return -1; }
        return 0;
    }
    if (n < 0 || flen < 0) { snprintf(err, errlen, "length wider than 21-bit"); return -1; }
    if ((size_t)flen > len - (size_t)n) return 0;
    const uint8_t *body = p + n;
    frame_out->len = 0;
    if (compression < 0) {
        pw_bytes(frame_out, body, (size_t)flen);
    } else {
        int32_t dlen;
        int m = net_varint_decode(body, (size_t)flen, &dlen);
        if (m <= 0) { snprintf(err, errlen, "bad compressed frame header"); return -1; }
        if (dlen == 0) {
            pw_bytes(frame_out, body + m, (size_t)flen - (size_t)m);
        } else {
            if (dlen < compression) { snprintf(err, errlen, "Badly compressed packet - size of %d is below server threshold of %d", dlen, compression); return -1; }
            if (dlen > MAX_PACKET) { snprintf(err, errlen, "Badly compressed packet - size of %d is larger than protocol maximum of %d", dlen, MAX_PACKET); return -1; }
            size_t out_n;
            uint8_t *u = zlib_decompress_sized(body + m, (size_t)flen - (size_t)m, (size_t)dlen, &out_n);
            if (!u || out_n != (size_t)dlen) { free(u); snprintf(err, errlen, "Badly compressed packet (inflate failed)"); return -1; }
            pw_bytes(frame_out, u, out_n);
            free(u);
        }
    }
    return n + flen;
}

void net_conn_init(NetConn *c, NetSocket sock) {
    memset(c, 0, sizeof *c);
    c->sock = sock;
    c->compression = -1;
    if (sock != NET_INVALID_SOCKET) net_sock_set_blocking(sock, 0);
}

/* ------------------------------------------------------------------ the loopback pipe (net.h: NetPipe)
 * q[s] holds what side s has written and side !s has not taken yet: a ring of (id, payload) records. Everything
 * below - both rings, both open flags and the reference count - is touched only with m held, so the two ends may
 * run on different threads. */
typedef struct PipeMsg { uint8_t *data; size_t len; int id; } PipeMsg;
typedef struct PipeQ { PipeMsg *v; int head, count, cap; } PipeQ;
struct NetPipe {
    PipeQ q[2];
    int open[2];          /* the side still has a NetConn attached */
    NetPipeIoHandler io[2];   /* side s's I/O-thread handler for what the other side writes to it (net.h) */
    int refs;
    NetMutex *m;
};

static void pipeq_push(PipeQ *q, int id, const uint8_t *p, size_t n) {
    if (q->count == q->cap) {
        int cap = q->cap ? q->cap * 2 : 32;
        PipeMsg *v = xcalloc((size_t)cap, sizeof *v);
        for (int i = 0; i < q->count; i++) v[i] = q->v[(q->head + i) % q->cap];
        free(q->v);
        q->v = v; q->cap = cap; q->head = 0;
    }
    PipeMsg *m = &q->v[(q->head + q->count) % q->cap];
    m->id = id;
    m->len = n;
    m->data = n ? xmalloc(n) : NULL;
    if (n) memcpy(m->data, p, n);
    q->count++;
}

static int pipeq_pop(PipeQ *q, PipeMsg *out) {
    if (!q->count) return 0;
    *out = q->v[q->head];
    q->head = (q->head + 1) % q->cap;
    q->count--;
    return 1;
}

static void pipeq_clear(PipeQ *q) {
    PipeMsg m;
    while (pipeq_pop(q, &m)) free(m.data);
    free(q->v);
    q->v = NULL; q->cap = q->head = q->count = 0;
}

NetPipe *net_pipe_new(void) {
    NetPipe *p = xcalloc(1, sizeof *p);
    p->refs = 2;
    p->open[0] = p->open[1] = 1;
    p->m = net_mutex_new();
    return p;
}

void net_conn_init_pipe(NetConn *c, NetPipe *p, int side) {
    memset(c, 0, sizeof *c);
    c->sock = NET_INVALID_SOCKET;
    c->compression = -1;      /* a LocalChannel never compresses; SPacketCompression is not sent over one */
    c->pipe = p;
    c->pipe_side = side ? 1 : 0;
}

int net_conn_is_pipe(const NetConn *c) { return c && c->pipe != NULL; }

void net_conn_set_pipe_io_handler(NetConn *c, NetPipeIoHandler fn) {
    if (!c || !c->pipe) return;
    net_mutex_lock(c->pipe->m);
    c->pipe->io[c->pipe_side] = fn;
    net_mutex_unlock(c->pipe->m);
}

int net_conn_pipe_pending(const NetConn *c) {
    if (!c || !c->pipe) return 0;
    net_mutex_lock(c->pipe->m);
    int n = c->pipe->q[c->pipe_side].count;
    net_mutex_unlock(c->pipe->m);
    return n;
}

/* the last reference frees the rings and the mutex; called with p->m held, which it unlocks */
static void pipe_unref_locked(NetPipe *p) {
    if (--p->refs > 0) { net_mutex_unlock(p->m); return; }
    pipeq_clear(&p->q[0]);
    pipeq_clear(&p->q[1]);
    net_mutex_unlock(p->m);
    net_mutex_free(p->m);
    free(p);
}

static int pipe_send(NetConn *c, int id, const uint8_t *payload, size_t len) {
    NetPipe *p = c->pipe;
    net_mutex_lock(p->m);
    if (!p->open[!c->pipe_side]) {
        net_mutex_unlock(p->m);
        c->closed = 1;
        if (!c->error[0]) snprintf(c->error, sizeof c->error, "Connection reset (send failed)");
        return -1;
    }
    NetPipeIoHandler io = p->io[!c->pipe_side];
    Buf reply = {0};
    int reply_id = -1;
    if (io && io(id, payload, len, &reply_id, &reply)) {
        /* handled on the receiving end's "event loop": it answers straight back into what it writes to us */
        if (reply_id >= 0) pipeq_push(&p->q[!c->pipe_side], reply_id, reply.data, reply.len);
    } else {
        pipeq_push(&p->q[c->pipe_side], id, payload, len);
    }
    net_mutex_unlock(p->m);
    buf_free(&reply);
    c->packets_out++;
    c->bytes_out += (uint64_t)len;
    return 0;
}

/* 1: a packet was taken, 0: none waiting, -1: the peer is gone and the queue is empty */
static int pipe_recv(NetConn *c, int *id, PRead *body) {
    NetPipe *p = c->pipe;
    PipeMsg m;
    net_mutex_lock(p->m);
    int got = pipeq_pop(&p->q[!c->pipe_side], &m);
    int peer_open = p->open[!c->pipe_side];
    net_mutex_unlock(p->m);
    if (got) {
        /* into c->frame, so the PRead stays valid until the next call, exactly as the socket path promises */
        c->frame.len = 0;
        if (m.len) pw_bytes(&c->frame, m.data, m.len);
        free(m.data);
        *id = m.id;
        pr_init(body, c->frame.data, c->frame.len);
        c->packets_in++;
        c->bytes_in += (uint64_t)m.len;
        return 1;
    }
    if (c->closed || !peer_open) {
        c->closed = 1;
        if (!c->error[0]) snprintf(c->error, sizeof c->error, "End of stream");
        return -1;
    }
    return 0;
}

static void pipe_close(NetConn *c) {
    NetPipe *p = c->pipe;
    c->pipe = NULL;
    net_mutex_lock(p->m);
    p->open[c->pipe_side] = 0;
    /* what we wrote and the peer will now never read, and what it wrote and we will never read */
    pipeq_clear(&p->q[c->pipe_side]);
    pipeq_clear(&p->q[!c->pipe_side]);
    pipe_unref_locked(p);
}

/* ------------------------------------------------------------------ the socket reader thread (net.h)
 * m guards q, failed / timed_out / error and stop; send_m guards c->out, c->out_pos, c->enc and the socket's write
 * side. The thread owns c->in, c->in_pos, c->dec and the read side outright, and decodes into its own frame buffer,
 * so the main thread's c->frame (what the last PRead points into) is never written behind its back. */
typedef struct NetReader NetReader;
struct NetReader {
    NetConn *c;
    NetThread *thread;
    NetMutex *m, *send_m;
    PipeQ q;
    Buf frame;
    volatile int stop;
    int failed, timed_out;
    char error[256];
    NetPipeIoHandler io;
    double timeout, last_read;
};

static int sock_flush(NetConn *c);
static int sock_write_out(NetConn *c);
static int sock_send(NetConn *c, int id, const uint8_t *payload, size_t len);
static int sock_decode(NetConn *c, Buf *frame, int compression, int *id, PRead *body);

static void reader_fail(NetReader *r, const char *why, int timed_out) {
    net_mutex_lock(r->m);
    if (!r->failed) {
        r->failed = 1;
        r->timed_out = timed_out;
        snprintf(r->error, sizeof r->error, "%s", why);
    }
    net_mutex_unlock(r->m);
}

static void reader_main(void *arg) {
    NetReader *r = arg;
    NetConn *c = r->c;
    while (!r->stop) {
        /* the write side: whatever a send left in c->out goes out from here too */
        net_mutex_lock(r->send_m);
        int wr = c->out_pos < c->out.len ? sock_flush(c) : 0;
        net_mutex_unlock(r->send_m);
        if (wr < 0) { reader_fail(r, c->error[0] ? c->error : "Connection reset (send failed)", 0); break; }
        /* read everything the socket has */
        int eof = 0;
        if (net_sock_wait_readable(c->sock, 50) < 0) eof = 1;
        while (!eof) {
            buf_reserve(&c->in, 65536);
            int n = net_sock_recv(c->sock, c->in.data + c->in.len, 65536);
            if (n == 0) break;
            if (n < 0) { eof = 1; break; }
            if (c->encrypted) cfb8_decrypt(&c->dec, c->in.data + c->in.len, (size_t)n);
            c->in.len += (size_t)n;
            c->bytes_in += (uint64_t)n;
            r->last_read = net_time();
        }
        /* every complete frame: answered here when io takes it, queued for the main thread otherwise. After an
         * orderly close, what was read before it is still delivered. The threshold is read after the bytes were:
         * a server switches it on before it sends SPacketLoginSuccess, and the client compresses nothing before
         * that arrives, so whatever was read now decodes with the threshold as it is now. */
        net_mutex_lock(r->send_m);
        int compression = c->compression;
        net_mutex_unlock(r->send_m);
        int bad = 0;
        for (;;) {
            int id;
            PRead body;
            int d = sock_decode(c, &r->frame, compression, &id, &body);
            if (d < 0) { char why[256]; snprintf(why, sizeof why, "%s", c->error); reader_fail(r, why, 0); bad = 1; break; }
            if (d == 0) break;
            if (c->id_limit > 0 && (id < 0 || id >= c->id_limit)) {
                char why[256];
                net_bad_packet_id_text(id, why, sizeof why);
                reader_fail(r, why, 0);
                bad = 1;
                break;
            }
            Buf reply = {0};
            int reply_id = -1;
            if (r->io && r->io(id, body.data + body.pos, pr_remaining(&body), &reply_id, &reply)) {
                int sr = 0;
                if (reply_id >= 0) {
                    net_mutex_lock(r->send_m);
                    sr = sock_send(c, reply_id, reply.data, reply.len);
                    net_mutex_unlock(r->send_m);
                }
                buf_free(&reply);
                if (sr < 0) { reader_fail(r, "Connection reset (send failed)", 0); bad = 1; break; }
                continue;
            }
            buf_free(&reply);
            net_mutex_lock(r->m);
            pipeq_push(&r->q, id, body.data + body.pos, pr_remaining(&body));
            net_mutex_unlock(r->m);
        }
        if (bad) break;
        if (eof) { reader_fail(r, "End of stream", 0); break; }
        /* ReadTimeoutHandler: the silence is measured here, after the read, not by whoever reads the queue */
        if (r->timeout > 0.0 && net_time() - r->last_read > r->timeout) { reader_fail(r, "Timed out", 1); break; }
    }
}

void net_conn_set_id_limit(NetConn *c, int count) { if (c) c->id_limit = count > 0 ? count : 0; }

void net_bad_packet_id_text(int id, char *out, size_t n) {
    snprintf(out, n, "Internal Exception: io.netty.handler.codec.DecoderException: java.io.IOException: Bad packet id %d", id);
}

int net_conn_start_reader(NetConn *c, NetPipeIoHandler io, double read_timeout) {
    if (!c || c->pipe || c->reader || c->closed || c->sock == NET_INVALID_SOCKET) return -1;
    NetReader *r = xcalloc(1, sizeof *r);
    r->c = c;
    r->io = io;
    r->timeout = read_timeout;
    r->last_read = net_time();
    r->m = net_mutex_new();
    r->send_m = net_mutex_new();
    c->reader = r;
    r->thread = net_thread_start(reader_main, r);
    if (!r->thread) {
        c->reader = NULL;
        net_mutex_free(r->m);
        net_mutex_free(r->send_m);
        free(r);
        return -1;
    }
    return 0;
}

/* ---- the writer thread (net.h, net_conn_start_writer) ---- */
typedef struct NetWriterMsg { uint8_t *data; size_t len; int id, compression; } NetWriterMsg;
typedef struct NetWriter {
    ScMutex m;
    ScCond cv;                      /* a packet was queued, or the thread finished one / stopped */
    NetWriterMsg *v;
    int head, count, cap;
    int busy;                       /* the thread holds a packet it has not written yet */
    int stop, failed;
    ScThread thread;
} NetWriter;

static void writer_thread(void *arg) {
    NetConn *c = arg;
    NetWriter *w = c->writer;
    Buf frame = {0};
    sc_mutex_lock(&w->m);
    for (;;) {
        while (!w->count && !w->stop) sc_cond_wait(&w->cv, &w->m);
        if (!w->count) break;                               /* stopped, and everything sent is written */
        NetWriterMsg m = w->v[w->head];
        w->head = (w->head + 1) % w->cap;
        w->count--;
        w->busy = 1;
        sc_mutex_unlock(&w->m);
        /* NettyCompressionEncoder + NettyVarint21FrameEncoder: the deflate, which is most of a chunk's sending */
        frame.len = 0;
        net_frame_packet(&frame, m.compression, m.id, m.data, m.len);
        free(m.data);
        /* NettyEncryptingEncoder and the socket write, under the reader's send lock as every write is */
        /* (closed may already be set: the owner marks a connection closed straight after its last send - the status
         * handler after the pong, a disconnect after its packet - and that send still goes out, as it did when the
         * owner wrote it itself; net_conn_close waits for it) */
        net_mutex_lock(c->reader->send_m);
        size_t start = c->out.len;
        pw_bytes(&c->out, frame.data, frame.len);
        if (c->encrypted) cfb8_encrypt(&c->enc, c->out.data + start, c->out.len - start);
        int r = sock_write_out(c);
        net_mutex_unlock(c->reader->send_m);
        sc_mutex_lock(&w->m);
        w->busy = 0;
        if (r < 0) w->failed = 1;
        sc_cond_broadcast(&w->cv);
    }
    sc_mutex_unlock(&w->m);
    buf_free(&frame);
}

int net_conn_start_writer(NetConn *c) {
    if (!c || !c->reader || c->writer || c->closed) return -1;
    NetWriter *w = xcalloc(1, sizeof *w);
    sc_mutex_init(&w->m);
    sc_cond_init(&w->cv);
    c->writer = w;
    if (!sc_thread_start(&w->thread, writer_thread, c)) {
        c->writer = NULL;
        sc_cond_free(&w->cv);
        sc_mutex_free(&w->m);
        free(w);
        return -1;
    }
    return 0;
}

static int writer_send(NetConn *c, int id, const uint8_t *payload, size_t len) {
    NetWriter *w = c->writer;
    uint8_t *copy = xmalloc(len ? len : 1);
    if (len) memcpy(copy, payload, len);
    sc_mutex_lock(&w->m);
    if (w->failed) {
        sc_mutex_unlock(&w->m);
        free(copy);
        return -1;
    }
    if (w->count == w->cap) {
        int cap = w->cap ? w->cap * 2 : 64;
        NetWriterMsg *v = xcalloc((size_t)cap, sizeof *v);
        for (int i = 0; i < w->count; i++) v[i] = w->v[(w->head + i) % w->cap];
        free(w->v);
        w->v = v;
        w->head = 0;
        w->cap = cap;
    }
    NetWriterMsg *m = &w->v[(w->head + w->count) % w->cap];
    m->data = copy;
    m->len = len;
    m->id = id;
    m->compression = c->compression;   /* the threshold this packet is sent under, as of now */
    w->count++;
    sc_cond_broadcast(&w->cv);
    sc_mutex_unlock(&w->m);
    return 0;
}

/* everything sent so far has been handed to the socket buffer (1), or timeout_s passed first (0) */
static int writer_wait_written(NetWriter *w, double timeout_s) {
    double end = net_time() + timeout_s;
    sc_mutex_lock(&w->m);
    while ((w->count || w->busy) && !w->failed && net_time() < end) {
        sc_mutex_unlock(&w->m);
        net_sleep_ms(1);
        sc_mutex_lock(&w->m);
    }
    int done = !w->count && !w->busy;
    sc_mutex_unlock(&w->m);
    return done;
}

static void writer_stop(NetConn *c) {
    NetWriter *w = c->writer;
    writer_wait_written(w, 0.2);       /* what was sent before the close still goes out, as it did when sent */
    sc_mutex_lock(&w->m);
    w->stop = 1;
    for (int i = 0; i < w->count; i++) free(w->v[(w->head + i) % w->cap].data);
    w->count = 0;
    sc_cond_broadcast(&w->cv);
    sc_mutex_unlock(&w->m);
    sc_thread_join(&w->thread);
    c->writer = NULL;
    free(w->v);
    sc_cond_free(&w->cv);
    sc_mutex_free(&w->m);
    free(w);
}

static void reader_stop(NetConn *c) {
    NetReader *r = c->reader;
    r->stop = 1;
    net_thread_join(r->thread);
    c->reader = NULL;
    pipeq_clear(&r->q);
    buf_free(&r->frame);
    net_mutex_free(r->m);
    net_mutex_free(r->send_m);
    free(r);
}

/* net_conn_recv with a reader: the next queued packet, then the reason the thread stopped */
static int reader_recv(NetConn *c, int *id, PRead *body) {
    NetReader *r = c->reader;
    PipeMsg m;
    net_mutex_lock(r->m);
    int got = pipeq_pop(&r->q, &m);
    int failed = r->failed;
    if (!got && failed) {
        snprintf(c->error, sizeof c->error, "%s", r->error);
        c->timed_out = r->timed_out;
    }
    net_mutex_unlock(r->m);
    if (got) {
        c->frame.len = 0;
        if (m.len) pw_bytes(&c->frame, m.data, m.len);
        free(m.data);
        *id = m.id;
        pr_init(body, c->frame.data, c->frame.len);
        c->packets_in++;
        return 1;
    }
    if (failed) { c->closed = 1; return -1; }
    return 0;
}

void net_conn_close(NetConn *c) {
    if (c->writer) writer_stop(c);     /* before the reader: it writes under the reader's send lock */
    if (c->reader) reader_stop(c);
    if (c->pipe) pipe_close(c);
    if (c->sock != NET_INVALID_SOCKET) net_sock_close(c->sock);
    c->sock = NET_INVALID_SOCKET;
    buf_free(&c->in);
    buf_free(&c->out);
    buf_free(&c->frame);
    c->in_pos = c->out_pos = 0;
    c->closed = 1;
}

void net_conn_set_compression(NetConn *c, int threshold) {
    if (c->pipe) return;      /* a LocalChannel never compresses */
    if (c->reader) net_mutex_lock(c->reader->send_m);
    c->compression = threshold < 0 ? -1 : threshold;
    if (c->reader) net_mutex_unlock(c->reader->send_m);
}

void net_conn_enable_encryption(NetConn *c, const uint8_t secret[16]) {
    if (c->pipe) return;      /* a LocalChannel has no cipher in its pipeline */
    cfb8_init(&c->enc, secret, secret);
    cfb8_init(&c->dec, secret, secret);
    c->encrypted = 1;
}

int net_conn_flush(NetConn *c) {
    if (c->pipe) return c->closed ? -1 : 0;   /* the peer already has it; there is no buffer to drain */
    if (c->writer) {
        sc_mutex_lock(&c->writer->m);
        int failed = c->writer->failed;
        sc_mutex_unlock(&c->writer->m);
        if (failed) return -1;
    }
    if (c->reader) {
        net_mutex_lock(c->reader->send_m);
        int r = sock_flush(c);
        net_mutex_unlock(c->reader->send_m);
        return r;
    }
    return sock_flush(c);
}

static int sock_flush(NetConn *c) {
    if (c->closed || c->sock == NET_INVALID_SOCKET) return -1;
    return sock_write_out(c);
}

/* sock_flush without the closed check: what is in c->out goes to the socket while it is there to take it */
static int sock_write_out(NetConn *c) {
    if (c->sock == NET_INVALID_SOCKET) return -1;
    while (c->out_pos < c->out.len) {
        int r = net_sock_send(c->sock, c->out.data + c->out_pos, c->out.len - c->out_pos);
        if (r < 0) { c->closed = 1; snprintf(c->error, sizeof c->error, "Connection reset (send failed)"); return -1; }
        if (r == 0) break;
        c->out_pos += (size_t)r;
        c->bytes_out += (uint64_t)r;
    }
    if (c->out_pos == c->out.len) { c->out.len = 0; c->out_pos = 0; }
    else if (c->out_pos > 1 << 16) {
        memmove(c->out.data, c->out.data + c->out_pos, c->out.len - c->out_pos);
        c->out.len -= c->out_pos;
        c->out_pos = 0;
    }
    return 0;
}

int net_conn_flush_blocking(NetConn *c, int timeout_ms) {
    double end = net_time() + timeout_ms / 1000.0;
    if (c->writer && !writer_wait_written(c->writer, timeout_ms / 1000.0)) return -1;
    while (!c->closed && c->out_pos < c->out.len) {
        if (net_conn_flush(c) < 0) return -1;
        if (c->out_pos >= c->out.len) break;
        if (net_time() > end) return -1;
        net_sleep_ms(1);
    }
    return c->closed ? -1 : 0;
}

int net_conn_send(NetConn *c, int id, const uint8_t *payload, size_t len) {
    if (c->closed) return -1;
    if (c->pipe) return pipe_send(c, id, payload, len);
    if (c->writer) {
        if (writer_send(c, id, payload, len) == 0) { c->packets_out++; return 0; }
        c->closed = 1;
        snprintf(c->error, sizeof c->error, "Connection reset (send failed)");
        return -1;
    }
    if (c->reader) {
        net_mutex_lock(c->reader->send_m);
        int r = sock_send(c, id, payload, len);
        net_mutex_unlock(c->reader->send_m);
        return r;
    }
    return sock_send(c, id, payload, len);
}

/* frame, compress, encrypt and try to write one packet (with the reader's send lock held, when there is one) */
static int sock_send(NetConn *c, int id, const uint8_t *payload, size_t len) {
    if (c->closed) return -1;
    size_t start = c->out.len;
    net_frame_packet(&c->out, c->compression, id, payload, len);
    if (c->encrypted) cfb8_encrypt(&c->enc, c->out.data + start, c->out.len - start);
    c->packets_out++;
    return sock_flush(c);
}

/* one packet out of the bytes already read into c->in, decoded into frame: 1 a packet, 0 an incomplete frame,
 * -1 a bad one (c->error) */
static int sock_decode(NetConn *c, Buf *frame, int compression, int *id, PRead *body) {
    size_t avail = c->in.len - c->in_pos;
    if (avail == 0) return 0;
    char err[200];
    int r = net_unframe_packet(c->in.data + c->in_pos, avail, compression, frame, err, sizeof err);
    if (r < 0) { snprintf(c->error, sizeof c->error, "%s", err); return -1; }
    if (r == 0) return 0;
    c->in_pos += (size_t)r;
    if (c->in_pos == c->in.len) { c->in.len = 0; c->in_pos = 0; }
    else if (c->in_pos > 1 << 20) {
        memmove(c->in.data, c->in.data + c->in_pos, c->in.len - c->in_pos);
        c->in.len -= c->in_pos;
        c->in_pos = 0;
    }
    int32_t pid;
    int m = net_varint_decode(frame->data, frame->len, &pid);
    if (m <= 0) { snprintf(c->error, sizeof c->error, "Bad packet id"); return -1; }
    *id = pid;
    pr_init(body, frame->data + m, frame->len - (size_t)m);
    return 1;
}

int net_conn_recv(NetConn *c, int *id, PRead *body) {
    if (c->pipe) return pipe_recv(c, id, body);
    if (c->reader) return reader_recv(c, id, body);
    for (;;) {
        size_t avail = c->in.len - c->in_pos;
        if (avail > 0) {
            char err[200];
            int r = net_unframe_packet(c->in.data + c->in_pos, avail, c->compression, &c->frame, err, sizeof err);
            if (r < 0) {
                snprintf(c->error, sizeof c->error, "%s", err);
                c->closed = 1;
                return -1;
            }
            if (r > 0) {
                c->in_pos += (size_t)r;
                if (c->in_pos == c->in.len) { c->in.len = 0; c->in_pos = 0; }
                else if (c->in_pos > 1 << 20) {
                    memmove(c->in.data, c->in.data + c->in_pos, c->in.len - c->in_pos);
                    c->in.len -= c->in_pos;
                    c->in_pos = 0;
                }
                int32_t pid;
                int m = net_varint_decode(c->frame.data, c->frame.len, &pid);
                if (m <= 0) { snprintf(c->error, sizeof c->error, "Bad packet id"); c->closed = 1; return -1; }
                *id = pid;
                pr_init(body, c->frame.data + m, c->frame.len - (size_t)m);
                c->packets_in++;
                return 1;
            }
        }
        if (c->closed || c->sock == NET_INVALID_SOCKET) {
            if (!c->error[0]) snprintf(c->error, sizeof c->error, "End of stream");
            return -1;
        }
        buf_reserve(&c->in, 65536);
        int n = net_sock_recv(c->sock, c->in.data + c->in.len, 65536);
        if (n == 0) return 0;
        if (n < 0) {
            c->closed = 1;
            snprintf(c->error, sizeof c->error, "End of stream");
            /* loop once more: complete frames already buffered are still delivered */
            if (c->in.len - c->in_pos == 0) return -1;
            continue;
        }
        if (c->encrypted) cfb8_decrypt(&c->dec, c->in.data + c->in.len, (size_t)n);
        c->in.len += (size_t)n;
        c->bytes_in += (uint64_t)n;
    }
}

/* ================================================================== text components */
const char *(*net_translate)(const char *key);
const char *(*net_translate_fallback)(const char *key);
const char *(*net_keybind_name)(const char *keybind_id);
const char *(*net_score_lookup)(const char *entry, const char *objective);

/* clickEvent / hoverEvent collection (only used by net_text_format_events; evc is NULL otherwise) */
typedef struct EvCtx { NetTextEvent *events; int max, count; } EvCtx;

typedef struct {
    int color;
    signed char bold, italic, underlined, strikethrough, obfuscated;
    EvCtx *evc;
    int ev;          /* index into evc->events of the enclosing span, -1 = none */
    int *failed;     /* set when a translation could not be formatted at all (net_text_format_events_ex) */
} TStyle;

static const char *const COLOR_NAMES[] = {
    "black", "dark_blue", "dark_green", "dark_aqua", "dark_red", "dark_purple", "gold", "gray",
    "dark_gray", "blue", "green", "aqua", "red", "light_purple", "yellow", "white"
};

static void style_apply(TStyle *st, const JVal *v) {
    if (!v || v->type != J_OBJ) return;
    const JVal *c = json_get(v, "color");
    if (c && c->type == J_STR) {
        for (int i = 0; i < 16; i++) if (!strcmp(c->str, COLOR_NAMES[i])) st->color = i;
        if (!strcmp(c->str, "reset")) st->color = 16;
    }
    static const char *const flags[5] = {"bold", "italic", "underlined", "strikethrough", "obfuscated"};
    signed char *dst[5] = {&st->bold, &st->italic, &st->underlined, &st->strikethrough, &st->obfuscated};
    for (int i = 0; i < 5; i++) {
        const JVal *f = json_get(v, flags[i]);
        if (f && f->type == J_BOOL) *dst[i] = (signed char)(f->boolean ? 1 : 0);
        else if (f && f->type == J_STR) *dst[i] = (signed char)(!strcmp(f->str, "true"));
    }
}

static void style_code(const TStyle *st, Buf *out) {
    static const char CODES[] = "0123456789abcdef";
    char tmp[32];
    int k = 0;
    if (st->color >= 0 && st->color < 16) { tmp[k++] = '\xC2'; tmp[k++] = '\xA7'; tmp[k++] = CODES[st->color]; }
    else if (st->color == 16) { tmp[k++] = '\xC2'; tmp[k++] = '\xA7'; tmp[k++] = 'r'; }
    if (st->bold == 1) { tmp[k++] = '\xC2'; tmp[k++] = '\xA7'; tmp[k++] = 'l'; }
    if (st->italic == 1) { tmp[k++] = '\xC2'; tmp[k++] = '\xA7'; tmp[k++] = 'o'; }
    if (st->underlined == 1) { tmp[k++] = '\xC2'; tmp[k++] = '\xA7'; tmp[k++] = 'n'; }
    if (st->obfuscated == 1) { tmp[k++] = '\xC2'; tmp[k++] = '\xA7'; tmp[k++] = 'k'; }
    if (st->strikethrough == 1) { tmp[k++] = '\xC2'; tmp[k++] = '\xA7'; tmp[k++] = 'm'; }
    buf_push(out, tmp, (size_t)k);
}

static void emit_text(const TStyle *st, const char *text, size_t n, Buf *out) {
    if (n == 0) return;
    size_t begin = out->len;
    style_code(st, out);
    buf_push(out, text, n);
    buf_push(out, SECT "r", 3);
    if (st->evc && st->ev >= 0 && st->ev < st->evc->count) {
        NetTextEvent *e = &st->evc->events[st->ev];
        if (e->start < 0) e->start = (int)begin;
        e->end = (int)out->len;
    }
}

static void format_component(const JVal *v, const TStyle *parent, Buf *out, int depth);

/* Style.setClickEvent / setHoverEvent / setInsertion: opens a new span inheriting what the enclosing one has and
 * this style does not set. (ITextComponent.Serializer drops an event whose action is unknown or whose value is
 * missing, as HoverEvent.Action.getValueByCanonicalName / ClickEvent's do.) */
static void style_events(TStyle *st, const JVal *v) {
    EvCtx *c = st->evc;
    if (!c || !v || v->type != J_OBJ) return;
    const JVal *ce = json_get(v, "clickEvent"), *he = json_get(v, "hoverEvent"), *ins = json_get(v, "insertion");
    if ((!ce || ce->type != J_OBJ) && (!he || he->type != J_OBJ) && (!ins || ins->type != J_STR)) return;
    if (c->count >= c->max) return;
    NetTextEvent *e = &c->events[c->count];
    memset(e, 0, sizeof *e);
    e->start = e->end = -1;
    if (st->ev >= 0 && st->ev < c->count) *e = c->events[st->ev], e->start = e->end = -1;   /* the parent's */
    if (ce && ce->type == J_OBJ) {
        static const char *const ACTIONS[] = {"", "open_url", "open_file", "run_command", "suggest_command", "change_page"};
        const char *act = json_str(ce, "action", "");
        const JVal *val = json_get(ce, "value");
        int a = NET_CLICK_NONE;
        for (int i = 1; i <= NET_CLICK_CHANGE_PAGE; i++) if (!strcmp(act, ACTIONS[i])) a = i;
        if (a != NET_CLICK_NONE && val && val->type == J_STR) {
            e->click = a;
            snprintf(e->value, sizeof e->value, "%s", val->str);
        }
    }
    if (he && he->type == J_OBJ) {
        static const char *const ACTIONS[] = {"", "show_text", "show_item", "show_entity"};
        const char *act = json_str(he, "action", "");
        const JVal *val = json_get(he, "value");
        int a = NET_HOVER_NONE;
        for (int i = 1; i <= NET_HOVER_ENTITY; i++) if (!strcmp(act, ACTIONS[i])) a = i;
        if (a != NET_HOVER_NONE && val) {
            char *s = net_text_format(val);     /* nested formatting never collects events (evc is NULL there) */
            if (a != NET_HOVER_TEXT) net_strip_formatting(s);   /* getUnformattedText */
            e->hover_action = a;
            snprintf(e->hover, sizeof e->hover, "%s", s);
            free(s);
        }
    }
    if (ins && ins->type == J_STR) snprintf(e->insertion, sizeof e->insertion, "%s", ins->str);
    st->ev = c->count++;
}

static void primitive_text(const JVal *v, char *tmp, size_t n) {
    if (!v) { tmp[0] = 0; return; }
    switch (v->type) {
    case J_STR: snprintf(tmp, n, "%s", v->str); break;
    case J_NUM:
        if (v->num == (double)(int64_t)v->num) snprintf(tmp, n, "%lld", (long long)(int64_t)v->num);
        else snprintf(tmp, n, "%g", v->num);
        break;
    case J_BOOL: snprintf(tmp, n, "%s", v->boolean ? "true" : "false"); break;
    default: tmp[0] = 0; break;
    }
}

/* TextComponentTranslation.initializeFromFormat over PATTERN "%(?:(\d+)\$)?([A-Za-z%]|$)". Returns 0, or -1 for what
 * throws TextComponentTranslationFormatException ("Unsupported format": a conversion other than s, or %% written
 * with an index), or -2 for what String.format throws on a literal stretch (a '%' the pattern did not take), which
 * nothing catches. Nothing is written to out unless the whole format is good. */
static int translation_check(const char *fmt) {
    size_t len = strlen(fmt), i = 0;
    while (i < len) {
        if (fmt[i] != '%') { i++; continue; }
        size_t j = i + 1, d = j;
        while (d < len && fmt[d] >= '0' && fmt[d] <= '9') d++;
        int indexed = d > j && d < len && fmt[d] == '$';
        if (indexed) j = d + 1;
        char conv = j < len ? fmt[j] : 0;
        int letter = (conv >= 'A' && conv <= 'Z') || (conv >= 'a' && conv <= 'z');
        if (conv != 0 && !letter && conv != '%') return -2;          /* no match here: String.format sees the '%' */
        if (conv == '%' && !indexed) { i = j + 1; continue; }      /* "%%" */
        if (conv != 's') return -1;
        if (indexed && atoi(fmt + i + 1) == 0) return -2;          /* %0$s: formatArgs[-1] throws */
        i = j + 1;
    }
    return 0;
}

static void format_translation(const char *fmt, const JVal *with, const TStyle *st, Buf *out, int depth) {
    size_t len = strlen(fmt), lit = 0;
    int next_arg = 0;
    size_t i = 0;
    while (i < len) {
        if (fmt[i] != '%') { i++; continue; }
        /* %(?:(\d+)\$)?([A-Za-z%]|$) - translation_check has made sure every match is %s or %% */
        size_t j = i + 1;
        int explicit_idx = -1;
        size_t d = j;
        while (d < len && fmt[d] >= '0' && fmt[d] <= '9') d++;
        if (d > j && d < len && fmt[d] == '$') { explicit_idx = atoi(fmt + j) - 1; j = d + 1; }
        char conv = j < len ? fmt[j] : 0;
        emit_text(st, fmt + lit, i - lit, out);
        if (conv == '%') {
            emit_text(st, "%", 1, out);
        } else if (conv == 's') {
            int idx = explicit_idx >= 0 ? explicit_idx : next_arg++;
            const JVal *arg = with && with->type == J_ARR && idx >= 0 && idx < with->count ? with->items[idx] : NULL;
            if (arg && (arg->type == J_OBJ || arg->type == J_ARR)) {
                format_component(arg, st, out, depth + 1);
            } else if (arg) {
                char tmp[1024];
                primitive_text(arg, tmp, sizeof tmp);
                emit_text(st, tmp, strlen(tmp), out);
            }
        }
        j = conv ? j + 1 : j;
        i = lit = j;
    }
    emit_text(st, fmt + lit, len - lit, out);
}

static void format_component(const JVal *v, const TStyle *parent, Buf *out, int depth) {
    if (!v || depth > 64) return;
    if (v->type == J_STR || v->type == J_NUM || v->type == J_BOOL) {
        char tmp[4096];
        primitive_text(v, tmp, sizeof tmp);
        emit_text(parent, tmp, strlen(tmp), out);
        return;
    }
    if (v->type == J_ARR) {
        /* first element is the parent, the rest are its siblings (style inherited from the first) */
        if (v->count == 0) return;
        const JVal *first = v->items[0];
        TStyle st = *parent;
        if (first && first->type == J_OBJ) { style_apply(&st, first); style_events(&st, first); }
        format_component(first, parent, out, depth + 1);
        for (int i = 1; i < v->count; i++) format_component(v->items[i], &st, out, depth + 1);
        return;
    }
    if (v->type != J_OBJ) return;
    TStyle st = *parent;
    style_apply(&st, v);
    style_events(&st, v);
    const JVal *t;
    if ((t = json_get(v, "text"))) {
        char tmp[4096];
        primitive_text(t, tmp, sizeof tmp);
        emit_text(&st, tmp, strlen(tmp), out);
    } else if ((t = json_get(v, "translate")) && t->type == J_STR) {
        /* TextComponentTranslation.ensureInitialized: the current language's string; when that throws
         * "Unsupported format", I18n.translateToFallback's (en_us) instead; when that throws too, the exception
         * escapes and the component is never shown (the key is left in its place here, and *failed is set) */
        const char *fmt = net_translate ? net_translate(t->str) : t->str;
        if (!fmt) fmt = t->str;
        int rc = translation_check(fmt);
        if (rc == -1) {
            const char *fb = net_translate_fallback ? net_translate_fallback(t->str) : NULL;
            fmt = fb ? fb : t->str;
            rc = translation_check(fmt);
        }
        if (rc == 0) format_translation(fmt, json_get(v, "with"), &st, out, depth);
        else {
            if (st.failed) *st.failed = 1;
            emit_text(&st, t->str, strlen(t->str), out);
        }
    } else if ((t = json_get(v, "score")) && t->type == J_OBJ) {
        /* TextComponentScore.getUnformattedComponentText: the resolved value, else the scoreboard lookup */
        const JVal *val = json_get(t, "value");
        const char *s = val && val->type == J_STR ? val->str : NULL;
        if (!s && net_score_lookup) s = net_score_lookup(json_str(t, "name", ""), json_str(t, "objective", ""));
        if (!s) s = "";
        emit_text(&st, s, strlen(s), out);
    } else if ((t = json_get(v, "selector")) && t->type == J_STR) {
        /* TextComponentSelector: the server resolves selectors, the client shows the pattern verbatim */
        emit_text(&st, t->str, strlen(t->str), out);
    } else if ((t = json_get(v, "keybind")) && t->type == J_STR) {
        /* TextComponentKeybind.getUnformattedComponentText: GameSettings.getKeyDisplayString */
        const char *s = net_keybind_name ? net_keybind_name(t->str) : NULL;
        if (!s) s = t->str;
        emit_text(&st, s, strlen(s), out);
    }
    const JVal *extra = json_get(v, "extra");
    if (extra && extra->type == J_ARR)
        for (int i = 0; i < extra->count; i++) format_component(extra->items[i], &st, out, depth + 1);
}

char *net_text_format(const JVal *component) {
    Buf out = {0};
    TStyle st = {-1, -1, -1, -1, -1, -1, NULL, -1, NULL};
    format_component(component, &st, &out, 0);
    buf_push(&out, "", 1);
    return (char *)out.data;
}

char *net_text_format_events(const char *json, NetTextEvent *events, int max, int *count) {
    return net_text_format_events_ex(json, events, max, count, NULL);
}

char *net_text_format_events_ex(const char *json, NetTextEvent *events, int max, int *count, int *failed) {
    if (count) *count = 0;
    if (failed) *failed = 0;
    if (!json) return xstrdup("");
    if (!events || max <= 0) return net_text_format_json(json);
    const char *p = json;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != '{' && *p != '[' && *p != '"') return xstrdup(json);
    JVal *v = json_parse(json);
    if (!v) return xstrdup(json);
    EvCtx c = {events, max, 0};
    Buf out = {0};
    TStyle st = {-1, -1, -1, -1, -1, -1, &c, -1, failed};
    format_component(v, &st, &out, 0);
    buf_push(&out, "", 1);
    json_free(v);
    int k = 0;                                   /* drop spans that never emitted any text */
    for (int i = 0; i < c.count; i++) {
        if (events[i].start < 0) continue;
        if (k != i) events[k] = events[i];
        k++;
    }
    if (count) *count = k;
    return (char *)out.data;
}

char *net_text_format_json(const char *json) {
    if (!json) return xstrdup("");
    const char *p = json;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p == '{' || *p == '[' || *p == '"') {
        JVal *v = json_parse(json);
        if (v) {
            char *s = net_text_format(v);
            json_free(v);
            return s;
        }
    }
    /* JsonUtils lenient: a bare word is a primitive string */
    return xstrdup(json);
}

void net_strip_formatting(char *s) {
    char *w = s;
    for (char *r = s; *r;) {
        if ((unsigned char)r[0] == 0xC2 && (unsigned char)r[1] == 0xA7 && r[2]) { r += 3; continue; }
        *w++ = *r++;
    }
    *w = 0;
}

/* ================================================================== BlockStateContainer */
static int effective_bits(int bits) {
    if (bits <= 4) return 4;
    if (bits <= 8) return bits;
    /* BlockStatePaletteRegistry: MathHelper.log2DeBruijn(Block.BLOCK_STATE_IDS.size()) - 13 for vanilla's states. With
     * mod blocks past id 511 the registry holds more, as Forge's does with its mods' blocks, and the section says how
     * many bits its ids take [luaent] */
    return bits > 13 && bits <= 16 ? bits : 13;
}

int net_read_block_states(PRead *r, uint16_t blocks[4096]) {
    int raw_bits = pr_u8(r);
    int bits = effective_bits(raw_bits);
    int32_t palette[256];
    int palette_len = 0;
    int global = bits > 8;
    if (!global) {
        int32_t n = pr_varint(r);
        if (n < 0 || n > 256) { r->err = 1; return -1; }
        for (int i = 0; i < n; i++) palette[i] = pr_varint(r);
        palette_len = n;
    } else {
        pr_varint(r);   /* registry palette: length 0 */
    }
    int32_t longs = pr_varint(r);
    size_t need = (size_t)((4096 * bits + 63) / 64);
    if (longs < 0 || (size_t)longs * 8 > pr_remaining(r)) { r->err = 1; return -1; }
    const uint8_t *data = pr_ptr(r, (size_t)longs * 8);
    if (!data || r->err) return -1;
    uint64_t mask = (1ull << bits) - 1;
    /* The longs the entries can reach, big-endian on the wire, turned into native words once: the loop used to put
     * one or two of them together from bytes for every one of the 4096 entries. An entry never starts or ends past
     * long need - 1, so the words past that (a padded array) are never read, as before. */
    uint64_t words[(4096 * 13 + 63) / 64];
    size_t nw = (size_t)longs < need ? (size_t)longs : need;
    for (size_t k = 0; k < nw; k++) {
        uint64_t w = 0;
        for (int j = 0; j < 8; j++) w = (w << 8) | data[k * 8 + j];
        words[k] = w;
    }
    for (int i = 0; i < 4096; i++) {
        uint64_t bit = (uint64_t)i * (uint64_t)bits;
        size_t start = (size_t)(bit / 64), end = (size_t)(((uint64_t)(i + 1) * bits - 1) / 64);
        int off = (int)(bit % 64);
        uint64_t v = 0;
        if (start < nw) {
            v = (words[start] >> off) & mask;
            if (end != start && end < nw) v = (v | (words[end] << (64 - off))) & mask;
        }
        int32_t id;
        if (global) id = (int32_t)v;
        else id = (int64_t)v < palette_len ? palette[v] : 0;   /* out-of-palette: air (vanilla: null -> air) */
        if (g_fml_remap) id = fml_block_in(id);   /* [fgmisc] the server's numbers (FML's registry sync) */
        blocks[i] = (uint16_t)(id & 0xFFFF);
    }
    return 0;
}

void net_write_block_states(Buf *b, const uint16_t blocks[4096]) {
    int32_t palette[256];
    int n = 0, overflow = 0;
    /* the palette in order of first appearance; a block equal to the one before it (most of a section: runs of
     * stone, air, water) is already in it, so the search is skipped for it - here and in the index pass below */
    int prev = -1;
    for (int i = 0; i < 4096 && !overflow; i++) {
        if (blocks[i] == prev) continue;
        prev = blocks[i];
        int found = 0;
        for (int k = 0; k < n; k++) if (palette[k] == blocks[i]) { found = 1; break; }
        if (!found) { if (n == 256) overflow = 1; else palette[n++] = blocks[i]; }
    }
    int bits = 4;
    while (!overflow && (1 << bits) < n) bits++;
    int global = overflow || bits > 8;
    if (global) {
        /* the global palette's width: 13 bits hold vanilla's ids; a mod block past id 511 needs 16 [luaent] */
        int maxid = 0;
        for (int i = 0; i < 4096; i++) if (blocks[i] > maxid) maxid = blocks[i];
        bits = maxid < 8192 ? 13 : 16;
    }
    pw_u8(b, bits);
    if (!global) {
        pw_varint(b, n);
        for (int i = 0; i < n; i++) pw_varint(b, palette[i]);
    } else {
        pw_varint(b, 0);
    }
    size_t longs = (size_t)((4096 * bits + 63) / 64);
    uint64_t *data = xcalloc(longs, sizeof(uint64_t));
    int prev_block = -1;
    uint64_t prev_v = 0;
    for (int i = 0; i < 4096; i++) {
        uint64_t v = blocks[i];
        if (!global) {
            if (blocks[i] == prev_block) v = prev_v;
            else {
                for (int k = 0; k < n; k++) if (palette[k] == blocks[i]) { v = (uint64_t)k; break; }
                prev_block = blocks[i];
                prev_v = v;
            }
        }
        uint64_t bit = (uint64_t)i * (uint64_t)bits;
        size_t start = (size_t)(bit / 64), end = (size_t)(((uint64_t)(i + 1) * bits - 1) / 64);
        int off = (int)(bit % 64);
        data[start] |= v << off;
        if (end != start) data[end] |= v >> (64 - off);
    }
    pw_varint(b, (int32_t)longs);
    for (size_t i = 0; i < longs; i++) pw_i64(b, (int64_t)data[i]);
    free(data);
}

/* ================================================================== FML's registry sync (net_fml.c): the numbers on the wire
 * The server's numbers -> this game's, and back: identity until a remote server's registry data came (fml_set_tables,
 * which takes the arrays over; NULL ends it). [fgmisc] */
static uint16_t *g_block_in;        /* [4096] the server's block id -> ours (0 when we lack it) */
static int32_t *g_item_in, *g_item_out;   /* [ITEM_ID_LIMIT] */
int g_fml_remap;                    /* the tables are in use */

void fml_set_tables(uint16_t *block_in, int32_t *item_in, int32_t *item_out) {
    free(g_block_in); free(g_item_in); free(g_item_out);
    g_block_in = block_in;
    g_item_in = item_in;
    g_item_out = item_out;
    g_fml_remap = block_in && item_in && item_out;
}

int fml_block_in(int state) {
    if (!g_fml_remap || !g_block_in) return state;
    int id = (state >> 4) & 4095;
    return (g_block_in[id] << 4) | (state & 15);
}

int fml_state_id_in(int sid) {
    if (!g_fml_remap || !g_block_in) return sid;
    return (int)g_block_in[sid & 4095] | (sid & ~4095);
}

int fml_item_in(int id) {
    if (!g_fml_remap || !g_item_in || id < 0 || id >= ITEM_ID_LIMIT) return id;
    return g_item_in[id] >= 0 ? g_item_in[id] : 0;   /* an item we lack is air, as an unknown id reads */
}

int fml_item_out(int id) {
    if (!g_fml_remap || !g_item_out || id < 0 || id >= ITEM_ID_LIMIT) return id;
    return g_item_out[id] >= 0 ? g_item_out[id] : id;
}
