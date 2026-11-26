/* test_net.c - multiplayer client tests: codecs, compression, crypto known answers, chunk sections, text components,
 * and (unless NET_TEST_UNIT_ONLY) a loopback integration test that runs the client state machine headlessly against a
 * tiny fake 1.12.2 server thread on 127.0.0.1.
 *
 * Build + run from the project root (Git Bash):
 *   export PATH="$PWD/tools/llvm-mingw-20260908-ucrt-x86_64/bin:$PATH"
 *   clang -std=c99 -Wall -Wextra -Wno-unused-parameter -O2 -Isrc -Itools/deps/include tests/test_net.c \
 *     src/net_protocol.c src/net_crypto.c \
 *     src/net_socket.c src/net_dns.c src/net_client.c src/net_play.c src/world.c src/region.c src/memprofile.c src/block.c \
 *     src/tileentity.c src/mathx.c src/util.c src/json.c src/nbt.c src/compress.c src/entity_net.c src/datafix.c src/net_fml.c \
 *     -o build/test_net.exe \
 *     -lws2_32 -Ltools/deps/lib -lcrypto -lbcrypt -lcrypt32 -lz \
 *     && ./build/test_net.exe
 *   (entity_net.c is the real multiplayer entity code; the rest of the entity system is stubbed below; stats.c /
 *    advancements.c / maps.c are stubbed too, and net_gui.c is not linked: it is pure OpenGL/screen code)
 *   (on Linux/BSD add -D_POSIX_C_SOURCE=200809L and use -lpthread -lm instead of -lws2_32)
 * Unit tests only:
 *   clang -std=c99 -Wall -Wextra -Wno-unused-parameter -O2 -Isrc -Itools/deps/include -DNET_TEST_UNIT_ONLY \
 *     tests/test_net.c \
 *     src/net_protocol.c src/net_crypto.c src/net_socket.c src/net_dns.c src/util.c src/json.c src/nbt.c src/compress.c \
 *     -o build/test_net_unit.exe -lws2_32 -Ltools/deps/lib -lcrypto -lbcrypt -lcrypt32 -lz && ./build/test_net_unit.exe
 */
#include "../src/net.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

static int fails, checks;
static void pw_path_point(Buf *b, int x, int y, int z, float malus, int type);   /* MC|DebugPath, below */
#define CHECK(cond) do { checks++; if (!(cond)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_STR(got, want) do { checks++; const char *g_ = (got), *w_ = (want); \
    if (!g_ || strcmp(g_, w_)) { fails++; printf("FAIL %s:%d: got \"%s\" want \"%s\"\n", __FILE__, __LINE__, g_ ? g_ : "(null)", w_); } } while (0)

static void hex_to_bytes(const char *hex, uint8_t *out, size_t *n) {
    size_t k = 0;
    for (size_t i = 0; hex[i] && hex[i + 1]; i += 2) {
        unsigned v;
        sscanf(hex + i, "%2x", &v);
        out[k++] = (uint8_t)v;
    }
    *n = k;
}

static void bytes_to_hex(const uint8_t *p, size_t n, char *out) {
    for (size_t i = 0; i < n; i++) sprintf(out + i * 2, "%02x", p[i]);
    out[n * 2] = 0;
}

/* ================================================================== packet ids (EnumConnectionState.PLAY) */
static void test_packet_ids(void) {
    /* spot checks against the registration order: the first, last and every id the enum could drift on */
    CHECK(SP_SPAWN_OBJECT == 0x00 && SP_STATISTICS == 0x07 && SP_BOSS_BAR == 0x0C && SP_CHAT == 0x0F);
    CHECK(SP_CUSTOM_PAYLOAD == 0x18 && SP_DISCONNECT == 0x1A && SP_KEEP_ALIVE == 0x1F && SP_CHUNK_DATA == 0x20);
    CHECK(SP_JOIN_GAME == 0x23 && SP_MAP == 0x24 && SP_ENTITY == 0x25 && SP_ENTITY_LOOK == 0x28 && SP_MOVE_VEHICLE == 0x29);
    CHECK(SP_PLAYER_POS_LOOK == 0x2F && SP_REMOVE_ENTITY_EFFECT == 0x33 && SP_RESPAWN == 0x35 && SP_CAMERA == 0x39);
    CHECK(SP_ENTITY_METADATA == 0x3C && SP_TEAMS == 0x44 && SP_TITLE == 0x48 && SP_SOUND_EFFECT == 0x49);
    CHECK(SP_ADVANCEMENT_INFO == 0x4D && SP_ENTITY_PROPERTIES == 0x4E && SP_ENTITY_EFFECT == 0x4F && SP_COUNT == 0x50);
    CHECK(CP_CONFIRM_TELEPORT == 0x00 && CP_CUSTOM_PAYLOAD == 0x09 && CP_KEEP_ALIVE == 0x0B && CP_PLAYER == 0x0C);
    CHECK(CP_VEHICLE_MOVE == 0x10 && CP_PLACE_RECIPE == 0x12 && CP_RECIPE_INFO == 0x17 && CP_SEEN_ADVANCEMENTS == 0x19);
    CHECK(CP_HELD_ITEM_CHANGE == 0x1A && CP_TRY_USE_ITEM_ON_BLOCK == 0x1F && CP_TRY_USE_ITEM == 0x20 && CP_COUNT == 0x21);
}

/* ================================================================== NBT / gzip byte formats (CompressedStreamTools) */
size_t nbt_mutf8_to_utf8(const uint8_t *in, size_t n, char *out);   /* nbt.c */
size_t nbt_utf8_to_mutf8(const char *s, uint8_t *out);

static int find_bytes(const uint8_t *hay, size_t n, const char *needle, size_t m) {
    for (size_t i = 0; i + m <= n; i++) if (!memcmp(hay + i, needle, m)) return (int)i;
    return -1;
}

static void test_nbt_formats(void) {
    /* modified UTF-8: U+1F600 is written by DataOutputStream.writeUTF as the surrogate pair ED A0 BD ED B8 80 */
    const char *emoji = "A\xF0\x9F\x98\x80\xC3\xA9";                /* "A", U+1F600, U+00E9 */
    Nbt *root = nbt_new(TAG_COMPOUND, "");
    nbt_set_string(root, "s", emoji);
    Nbt *empty = nbt_add(root, nbt_new(TAG_LIST, "empty"));
    empty->list_type = TAG_COMPOUND;                                  /* vanilla still writes TAG_End for size 0 */
    Nbt *la = nbt_add(root, nbt_new(TAG_LONG_ARRAY, "la"));
    la->count = 2;
    la->longs = malloc(16);
    la->longs[0] = -1; la->longs[1] = 0x0102030405060708LL;
    size_t n;
    uint8_t *raw = nbt_serialize(root, &n);
    CHECK(find_bytes(raw, n, "\x08\x00\x01s\x00\x09" "A\xED\xA0\xBD\xED\xB8\x80\xC3\xA9", 15) >= 0);
    CHECK(find_bytes(raw, n, "\x09\x00\x05" "empty\x00\x00\x00\x00\x00", 13) >= 0);
    CHECK(find_bytes(raw, n, "\x0C\x00\x02la\x00\x00\x00\x02\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF\x01\x02\x03\x04\x05\x06\x07\x08", 25) >= 0);
    Nbt *back = raw ? nbt_parse(raw, n) : NULL;
    CHECK(back && !strcmp(nbt_string(back, "s", ""), emoji));
    Nbt *bla = nbt_get(back, "la");
    CHECK(bla && bla->type == TAG_LONG_ARRAY && bla->count == 2 && bla->longs[1] == 0x0102030405060708LL);
    size_t n2;
    uint8_t *raw2 = back ? nbt_serialize(back, &n2) : NULL;
    CHECK(raw2 && n2 == n && !memcmp(raw, raw2, n));                  /* parse -> serialize is byte identical */
    free(raw2); nbt_free(back); free(raw);
    /* C0 80 (U+0000) is kept verbatim so it survives a round trip */
    uint8_t m[8]; char u[8];
    CHECK(nbt_mutf8_to_utf8((const uint8_t *)"x\xC0\x80y", 4, u) == 4 && !memcmp(u, "x\xC0\x80y", 4));
    CHECK(nbt_utf8_to_mutf8("x\xC0\x80y", m) == 4 && !memcmp(m, "x\xC0\x80y", 4));
    /* a lone (unpaired) surrogate is copied unchanged */
    CHECK(nbt_mutf8_to_utf8((const uint8_t *)"\xED\xA0\xBD!", 4, u) == 4 && !memcmp(u, "\xED\xA0\xBD!", 4));
    /* writeUTF length limit: an over-long string is cut at a character boundary, the stream stays parseable */
    char *big = malloc(70001);
    for (int i = 0; i < 70000; i += 2) { big[i] = (char)0xC3; big[i + 1] = (char)0xA9; }
    big[70000] = 0;
    nbt_set_string(root, "big", big);
    raw = nbt_serialize(root, &n);
    back = raw ? nbt_parse(raw, n) : NULL;
    const char *bs = nbt_string(back, "big", NULL);
    CHECK(bs && strlen(bs) == 65534 && !strcmp(nbt_string(back, "s", ""), emoji));
    nbt_free(back); free(raw); free(big);
    /* gzip framing: java.util.zip.GZIPOutputStream (Java 8) writes 1F 8B 08 00 00000000 00 00 */
    size_t gz_n, un;
    raw = nbt_serialize(root, &n);
    uint8_t *gz = gzip_compress(raw, n, &gz_n);
    CHECK(gz && gz_n > 18 && !memcmp(gz, "\x1F\x8B\x08\x00\x00\x00\x00\x00\x00\x00", 10));
    uint8_t *ungz = gz ? gzip_decompress(gz, gz_n, &un) : NULL;
    CHECK(ungz && un == n && !memcmp(ungz, raw, n));
    /* region chunks: zlib stream (compression type 2) */
    uint8_t *z = zlib_compress(raw, n, &gz_n);
    CHECK(z && (z[0] & 0x0F) == 8 && ((z[0] << 8) | z[1]) % 31 == 0);
    free(ungz);
    ungz = z ? zlib_decompress(z, gz_n, &un) : NULL;
    CHECK(ungz && un == n && !memcmp(ungz, raw, n));
    free(ungz); free(z); free(gz); free(raw);
    nbt_free(root);
}

/* ================================================================== VarInt / VarLong */
static void test_varint(void) {
    static const struct { int32_t v; const char *hex; } cases[] = {
        {0, "00"}, {1, "01"}, {2, "02"}, {127, "7f"}, {128, "8001"}, {255, "ff01"}, {25565, "ddc701"},
        {2097151, "ffff7f"}, {2147483647, "ffffffff07"}, {-1, "ffffffff0f"}, {-2147483647 - 1, "8080808008"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        uint8_t buf[5], want[5];
        size_t wn;
        hex_to_bytes(cases[i].hex, want, &wn);
        int n = net_varint_encode(cases[i].v, buf);
        CHECK((size_t)n == wn && !memcmp(buf, want, wn));
        CHECK(net_varint_size(cases[i].v) == n);
        int32_t back = 12345;
        CHECK(net_varint_decode(buf, (size_t)n, &back) == n && back == cases[i].v);
        CHECK(net_varint_decode(buf, (size_t)n - 1, &back) == 0 || n == 1);   /* incomplete */
    }
    uint8_t too_long[6] = {0x80, 0x80, 0x80, 0x80, 0x80, 0x01};
    int32_t v;
    CHECK(net_varint_decode(too_long, 6, &v) == -1);

    static const struct { int64_t v; const char *hex; } lcases[] = {
        {0, "00"}, {127, "7f"}, {128, "8001"}, {2147483647, "ffffffff07"},
        {9223372036854775807LL, "ffffffffffffffff7f"}, {-1, "ffffffffffffffffff01"},
        {-2147483647 - 1, "80808080f8ffffffff01"}, {(-9223372036854775807LL - 1), "80808080808080808001"},
    };
    for (size_t i = 0; i < sizeof lcases / sizeof lcases[0]; i++) {
        uint8_t buf[10], want[10];
        size_t wn;
        hex_to_bytes(lcases[i].hex, want, &wn);
        int n = net_varlong_encode(lcases[i].v, buf);
        CHECK((size_t)n == wn && !memcmp(buf, want, wn));
        int64_t back;
        CHECK(net_varlong_decode(buf, (size_t)n, &back) == n && back == lcases[i].v);
    }
}

/* ================================================================== PacketBuffer codecs */
static void test_codecs(void) {
    Buf b = {0};
    pw_u8(&b, 0xAB);
    pw_bool(&b, 1);
    pw_i16(&b, -2);
    pw_i32(&b, -123456789);
    pw_i64(&b, 0x0123456789ABCDEFLL);
    pw_f32(&b, 1.5f);
    pw_f64(&b, -2.25);
    pw_string(&b, "h\xC3\xA9llo \xC2\xA7" "aworld");
    pw_position(&b, -1, 255, 30000000 - 1);
    pw_position(&b, 123, 64, -456);
    pw_position(&b, -33554432, 0, 33554431);
    uint8_t uuid[16];
    for (int i = 0; i < 16; i++) uuid[i] = (uint8_t)(i * 17);
    pw_uuid(&b, uuid);
    pw_varint(&b, 300);
    pw_varlong(&b, -5);

    PRead r;
    pr_init(&r, b.data, b.len);
    CHECK(pr_u8(&r) == 0xAB);
    CHECK(pr_bool(&r) == 1);
    CHECK(pr_i16(&r) == -2);
    CHECK(pr_i32(&r) == -123456789);
    CHECK(pr_i64(&r) == 0x0123456789ABCDEFLL);
    CHECK(pr_f32(&r) == 1.5f);
    CHECK(pr_f64(&r) == -2.25);
    char s[64];
    pr_string(&r, s, sizeof s, 32767);
    CHECK_STR(s, "h\xC3\xA9llo \xC2\xA7" "aworld");
    int x, y, z;
    pr_position(&r, &x, &y, &z);
    CHECK(x == -1 && y == 255 && z == 29999999);
    pr_position(&r, &x, &y, &z);
    CHECK(x == 123 && y == 64 && z == -456);
    pr_position(&r, &x, &y, &z);
    CHECK(x == -33554432 && y == 0 && z == 33554431);
    uint8_t u2[16];
    pr_uuid(&r, u2);
    CHECK(!memcmp(uuid, u2, 16));
    CHECK(pr_varint(&r) == 300);
    CHECK(pr_varlong(&r) == -5);
    CHECK(!r.err && pr_remaining(&r) == 0);
    pr_u8(&r);
    CHECK(r.err);   /* reading past the end flags an error */

    /* position bit layout matches BlockPos.toLong */
    CHECK(net_pos_encode(1, 0, 0) == (int64_t)1 << 38);
    CHECK(net_pos_encode(0, 1, 0) == (int64_t)1 << 26);
    CHECK(net_pos_encode(0, 0, 1) == 1);
    char us[37];
    net_uuid_to_string(uuid, us);
    CHECK_STR(us, "00112233-4455-6677-8899-aabbccddeeff");
    uint8_t u3[16];
    CHECK(net_uuid_parse(us, u3) && !memcmp(u3, uuid, 16));

    /* string length limit (readString(16) with 17 characters) */
    buf_free(&b);
    b = (Buf){0};
    pw_string(&b, "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyz");
    pr_init(&r, b.data, b.len);
    pr_string(&r, s, sizeof s, 16);
    CHECK(r.err);
    buf_free(&b);

    /* NBT + slot */
    Nbt *root = nbt_new(TAG_COMPOUND, "");
    Nbt *display = nbt_new(TAG_COMPOUND, "display");
    nbt_set_string(display, "Name", "Sharp Stick");
    nbt_add(root, display);
    Nbt *ench = nbt_new(TAG_LIST, "ench");
    ench->list_type = TAG_COMPOUND;
    Nbt *e1 = nbt_new(TAG_COMPOUND, NULL);
    nbt_set_int(e1, TAG_SHORT, "id", 16);
    nbt_set_int(e1, TAG_SHORT, "lvl", 5);
    nbt_add(ench, e1);
    nbt_add(root, ench);
    nbt_set_int(root, TAG_LONG, "big", 1234567890123LL);
    ItemStack st = {.id = 276, .count = 1, .damage = 3, .tag = root};
    ItemStack empty = {.id = 0};
    b = (Buf){0};
    pw_slot(&b, &st);
    pw_slot(&b, &empty);
    pw_nbt(&b, NULL);
    pw_i32(&b, 0x5A5A5A5A);
    pr_init(&r, b.data, b.len);
    ItemStack back = pr_slot(&r);
    CHECK(back.id == 276 && back.count == 1 && back.damage == 3 && back.tag);
    CHECK_STR(nbt_string(nbt_get(back.tag, "display"), "Name", ""), "Sharp Stick");
    Nbt *bl = nbt_get(back.tag, "ench");
    CHECK(bl && bl->count == 1 && nbt_int(bl->children[0], "lvl", 0) == 5);
    CHECK(nbt_int(back.tag, "big", 0) == 1234567890123LL);
    ItemStack back_empty = pr_slot(&r);
    CHECK(stack_empty(&back_empty));
    CHECK(pr_nbt(&r) == NULL && !r.err);
    CHECK(pr_i32(&r) == 0x5A5A5A5A);
    CHECK(!r.err);
    nbt_free(back.tag);
    /* truncated NBT is an error, not a crash */
    pr_init(&r, b.data, 12);
    back = pr_slot(&r);
    CHECK(r.err && stack_empty(&back));
    buf_free(&b);
    nbt_free(root);

    /* base64 + address parsing */
    size_t n;
    uint8_t *dec = net_base64_decode("U2xvcENyYWZ0\nIQ==", &n);
    CHECK(n == 10 && !memcmp(dec, "SlopCraft!", 10));
    free(dec);
    char host[128];
    int port;
    net_parse_address("mc.example.org", host, sizeof host, &port);
    CHECK_STR(host, "mc.example.org"); CHECK(port == 25565);
    net_parse_address("127.0.0.1:25570", host, sizeof host, &port);
    CHECK_STR(host, "127.0.0.1"); CHECK(port == 25570);
    net_parse_address("[::1]:1234", host, sizeof host, &port);
    CHECK_STR(host, "::1"); CHECK(port == 1234);
    net_parse_address("fe80::1", host, sizeof host, &port);
    CHECK_STR(host, "fe80::1"); CHECK(port == 25565);
    net_parse_address("host:notaport", host, sizeof host, &port);
    CHECK_STR(host, "host"); CHECK(port == 25565);
    /* the rest of ServerAddress.fromString: brackets with nothing, junk or a spaced ":port" after them, a bare IPv6
     * literal, trailing colons dropped by split, getInt's trim and its int range */
    net_parse_address("[::1]", host, sizeof host, &port);
    CHECK_STR(host, "::1"); CHECK(port == 25565);
    net_parse_address("[::1]x", host, sizeof host, &port);
    CHECK_STR(host, "::1"); CHECK(port == 25565);
    net_parse_address("[0:0:0:0:0:0:0:1] :25570", host, sizeof host, &port);
    CHECK_STR(host, "0:0:0:0:0:0:0:1"); CHECK(port == 25570);
    net_parse_address("[::1]: 25571 ", host, sizeof host, &port);
    CHECK_STR(host, "::1"); CHECK(port == 25571);
    net_parse_address("::1", host, sizeof host, &port);
    CHECK_STR(host, "::1"); CHECK(port == 25565);
    net_parse_address("host:25570:", host, sizeof host, &port);
    CHECK_STR(host, "host"); CHECK(port == 25570);
    net_parse_address("host:", host, sizeof host, &port);
    CHECK_STR(host, "host"); CHECK(port == 25565);
    net_parse_address("host:12abc", host, sizeof host, &port);
    CHECK(port == 25565);
    net_parse_address("host:+7", host, sizeof host, &port);
    CHECK(port == 7);
    net_parse_address("host:99999999999", host, sizeof host, &port);
    CHECK(port == 25565);
}


/* ================================================================== ServerAddress SRV lookup (net_dns.c) */
#ifdef _WIN32
#  include <winsock2.h>
#  include <ws2tcpip.h>
typedef SOCKET TestSock;
#  define TEST_BAD_SOCK INVALID_SOCKET
#  define test_sock_close closesocket
#else
#  include <sys/socket.h>
#  include <sys/select.h>
#  include <netinet/in.h>
#  include <arpa/inet.h>
#  include <unistd.h>
typedef int TestSock;
#  define TEST_BAD_SOCK (-1)
#  define test_sock_close close
#endif

/* a fake name server on 127.0.0.x:port. mode 0 answers the SRV record, 1 answers with TC set and no records (the TCP
 * listener on the same port answers in full), 2 answers NXDOMAIN, 3 never answers. */
typedef struct { TestSock udp; NetSocket tcp; int mode, stop; volatile int served_udp, served_tcp; } FakeDns;

static size_t dns_reply(const uint8_t *q, size_t qlen, int mode, int tcp, uint8_t *out) {
    memcpy(out, q, qlen);
    out[2] = 0x81 | (mode == 1 && !tcp ? 0x02 : 0);        /* QR, RD (+ TC) */
    out[3] = 0x80 | (mode == 2 ? 3 : 0);                   /* RA, rcode */
    size_t n = qlen;
    if (mode == 2 || (mode == 1 && !tcp)) return n;
    out[7] = 2;                                            /* two answers: a CNAME-like other type first, then SRV */
    static const uint8_t other[] = {0xC0, 12, 0, 16, 0, 1, 0, 0, 0, 60, 0, 4, 3, 'a', 'b', 'c'};   /* TXT */
    memcpy(out + n, other, sizeof other); n += sizeof other;
    static const uint8_t srv[] = {0xC0, 12, 0, 33, 0, 1, 0, 0, 1, 44, 0, 22, 0, 0, 0, 5, 0x63, 0xE2,
                                  2, 'm', 'c', 7, 'e', 'x', 'a', 'm', 'p', 'l', 'e', 3, 'o', 'r', 'g', 0};
    memcpy(out + n, srv, sizeof srv); n += sizeof srv;
    return n;
}

static void fake_dns_main(void *arg) {
    FakeDns *d = arg;
    uint8_t q[600], r[800];
    while (!d->stop) {
        fd_set rs;
        FD_ZERO(&rs);
        FD_SET(d->udp, &rs);
        struct timeval tv = {0, 20000};
        if (select((int)d->udp + 1, &rs, NULL, NULL, &tv) > 0) {
            struct sockaddr_storage from;
            socklen_t fl = sizeof from;
            int n = (int)recvfrom(d->udp, (char *)q, (int)sizeof q, 0, (struct sockaddr *)&from, &fl);
            if (n > 12 && d->mode != 3) {
                size_t rl = dns_reply(q, (size_t)n, d->mode, 0, r);
                sendto(d->udp, (const char *)r, (int)rl, 0, (struct sockaddr *)&from, fl);
            }
            if (n > 0) d->served_udp++;
        }
        if (d->tcp != NET_INVALID_SOCKET) {
            NetSocket c = net_sock_accept(d->tcp, 1);
            if (c != NET_INVALID_SOCKET) {
                net_sock_set_blocking(c, 1);
                uint8_t lb[2];
                if (recv((TestSock)c, (char *)lb, 2, 0) == 2) {
                    int ql = lb[0] << 8 | lb[1], got = 0;
                    while (got < ql) { int k = (int)recv((TestSock)c, (char *)q + got, ql - got, 0); if (k <= 0) break; got += k; }
                    size_t rl = dns_reply(q, (size_t)ql, d->mode, 1, r + 2);
                    r[0] = (uint8_t)(rl >> 8); r[1] = (uint8_t)rl;
                    send((TestSock)c, (const char *)r, (int)rl + 2, 0);
                    d->served_tcp++;
                }
                net_sock_close(c);
            }
        }
    }
}

/* binds a fake server on ip:*port (port 0 picks one); returns 0 on failure */
/* The fake server counts what it answered on its own thread, so the lookup returning is not proof that the count
 * has landed here yet: wait for it rather than reading once, which is what made this test flaky on a loaded machine. */
static int served(volatile int *counter, int want, double secs) {
    double end = net_time() + secs;
    while (*counter < want && net_time() < end) net_sleep_ms(5);
    return *counter == want;
}

static int fake_dns_start(FakeDns *d, const char *ip, int *port, int mode, NetThread **t) {
    memset(d, 0, sizeof *d);
    d->mode = mode;
    d->tcp = NET_INVALID_SOCKET;
    d->udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (d->udp == TEST_BAD_SOCK) return 0;
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((unsigned short)*port);
    inet_pton(AF_INET, ip, &a.sin_addr);
    if (bind(d->udp, (struct sockaddr *)&a, sizeof a) != 0) { test_sock_close(d->udp); return 0; }
    socklen_t al = sizeof a;
    getsockname(d->udp, (struct sockaddr *)&a, &al);
    *port = ntohs(a.sin_port);
    if (mode == 1) {
        int p = *port;
        d->tcp = net_sock_listen(&p);                       /* 127.0.0.1, same port number */
    }
    *t = net_thread_start(fake_dns_main, d);
    return *t != NULL;
}

static void fake_dns_stop(FakeDns *d, NetThread *t) {
    d->stop = 1;
    net_thread_join(t);
    test_sock_close(d->udp);
    if (d->tcp != NET_INVALID_SOCKET) net_sock_close(d->tcp);
}

/* ================================================================== a socket connection's reader thread
 * net_conn_start_reader: what Netty's I/O thread does for a remote connection. Over a real loopback socket with
 * compression and AES on: a keep-alive is answered while the "main thread" reads nothing, the other packets come out
 * of net_conn_recv in order with the keep-alive gone from between them, a send from the main thread interleaves with
 * the thread's answer without corrupting the cipher stream, ReadTimeoutHandler fires on silence, and an orderly
 * close still delivers what was already read. */
static int reader_test_io(int id, const uint8_t *payload, size_t len, int *reply_id, Buf *reply) {
    if (id != 0x1F || len != 8) return 0;
    pw_bytes(reply, payload, len);
    *reply_id = 0x0B;
    return 1;
}

static int reader_test_pair(NetConn *srv, NetConn *cli) {
    int port = 0;
    char err[256];
    NetSocket l = net_sock_listen(&port);
    if (l == NET_INVALID_SOCKET) return 0;
    NetSocket c = net_sock_connect("127.0.0.1", port, 3000, err, sizeof err);
    NetSocket s = c == NET_INVALID_SOCKET ? NET_INVALID_SOCKET : net_sock_accept(l, 3000);
    net_sock_close(l);
    if (s == NET_INVALID_SOCKET) { if (c != NET_INVALID_SOCKET) net_sock_close(c); return 0; }
    net_conn_init(srv, s);
    net_conn_init(cli, c);
    static const uint8_t secret[16] = {9, 8, 7, 6, 5, 4, 3, 2, 1, 0, 11, 12, 13, 14, 15, 16};
    net_conn_enable_encryption(srv, secret);
    net_conn_enable_encryption(cli, secret);
    srv->compression = cli->compression = 64;
    return 1;
}

static void test_socket_reader(void) {
    NetConn srv, cli;
    CHECK(reader_test_pair(&srv, &cli));
    if (srv.sock == NET_INVALID_SOCKET) return;
    CHECK(net_conn_start_reader(&cli, reader_test_io, 0.75) == 0);
    CHECK(cli.reader != NULL);
    uint8_t big[300];
    for (int i = 0; i < 300; i++) big[i] = (uint8_t)(i * 7);
    uint8_t key[8] = {0, 0, 0, 0, 0, 0, 0, 42};
    net_conn_send(&srv, 0x0F, (const uint8_t *)"A", 1);
    net_conn_send(&srv, 0x1F, key, 8);
    net_conn_send(&srv, 0x0F, big, sizeof big);          /* over the threshold: compressed */
    net_conn_flush_blocking(&srv, 2000);
    /* the main thread sends meanwhile, through the same lock as the thread's answer */
    for (int i = 0; i < 20; i++) net_conn_send(&cli, 0x02, (const uint8_t *)"hello", 5);
    int answered = 0, chats = 0, bad = 0;
    double end = net_time() + 3.0;
    while (net_time() < end && (!answered || chats < 20)) {
        int id;
        PRead body;
        int r = net_conn_recv(&srv, &id, &body);
        if (r < 0) { bad = 1; break; }
        if (r == 0) { net_sleep_ms(2); continue; }
        if (id == 0x0B && pr_remaining(&body) == 8 && body.data[7] == 42) answered++;
        else if (id == 0x02 && pr_remaining(&body) == 5 && !memcmp(body.data, "hello", 5)) chats++;
        else bad = 1;
    }
    CHECK(answered == 1);       /* the keep-alive was answered with nobody reading the client end */
    CHECK(chats == 20 && !bad); /* and the main thread's sends interleaved with it intact */
    int id;
    PRead body;
    int r = 0;
    end = net_time() + 2.0;
    while ((r = net_conn_recv(&cli, &id, &body)) == 0 && net_time() < end) net_sleep_ms(2);
    CHECK(r == 1 && id == 0x0F && pr_remaining(&body) == 1 && body.data[0] == 'A');
    while ((r = net_conn_recv(&cli, &id, &body)) == 0 && net_time() < end) net_sleep_ms(2);
    CHECK(r == 1 && id == 0x0F && pr_remaining(&body) == sizeof big && !memcmp(body.data, big, sizeof big));
    /* silence: ReadTimeoutHandler, measured by the thread */
    end = net_time() + 3.0;
    while ((r = net_conn_recv(&cli, &id, &body)) == 0 && net_time() < end) net_sleep_ms(5);
    CHECK(r == -1 && cli.timed_out);
    CHECK_STR(cli.error, "Timed out");
    net_conn_close(&cli);
    net_conn_close(&srv);

    /* an orderly close: what was read before it is still delivered, then End of stream (not a time-out) */
    CHECK(reader_test_pair(&srv, &cli));
    if (srv.sock == NET_INVALID_SOCKET) return;
    CHECK(net_conn_start_reader(&cli, reader_test_io, 30.0) == 0);
    net_conn_send(&srv, 0x0F, (const uint8_t *)"C", 1);
    net_conn_flush_blocking(&srv, 2000);
    net_conn_close(&srv);
    end = net_time() + 3.0;
    while ((r = net_conn_recv(&cli, &id, &body)) == 0 && net_time() < end) net_sleep_ms(2);
    CHECK(r == 1 && id == 0x0F && pr_remaining(&body) == 1 && body.data[0] == 'C');
    while ((r = net_conn_recv(&cli, &id, &body)) == 0 && net_time() < end) net_sleep_ms(2);
    CHECK(r == -1 && !cli.timed_out);
    net_conn_close(&cli);
}

static void test_dns(void) {
    net_sock_init();
    /* the query: id, RD, one question "_minecraft._tcp.mc.example.org" SRV IN */
    uint8_t q[256];
    size_t ql = net_dns_make_query("_minecraft._tcp.mc.example.org", 0x1234, q, sizeof q);
    static const uint8_t want[] = {0x12, 0x34, 0x01, 0x00, 0, 1, 0, 0, 0, 0, 0, 0,
                                   10, '_', 'm', 'i', 'n', 'e', 'c', 'r', 'a', 'f', 't', 4, '_', 't', 'c', 'p',
                                   2, 'm', 'c', 7, 'e', 'x', 'a', 'm', 'p', 'l', 'e', 3, 'o', 'r', 'g', 0, 0, 33, 0, 1};
    CHECK(ql == sizeof want && !memcmp(q, want, sizeof want));
    uint8_t bad[64];
    CHECK(net_dns_make_query("a..b", 1, bad, sizeof bad) == 0);  /* empty label */
    /* replies: the first SRV record wins, formatted with the trailing dot (JNDI DnsName) */
    uint8_t r[512];
    char target[256];
    int port = 0, tc = 0;
    size_t rl = dns_reply(q, ql, 0, 0, r);
    CHECK(net_dns_parse_srv(r, rl, 0x1234, target, sizeof target, &port, &tc) == 1);
    CHECK_STR(target, "mc.example.org."); CHECK(port == 25570 && tc == 0);
    CHECK(net_dns_parse_srv(r, rl, 0x4321, target, sizeof target, &port, &tc) == -1);   /* wrong id */
    rl = dns_reply(q, ql, 2, 0, r);
    CHECK(net_dns_parse_srv(r, rl, 0x1234, target, sizeof target, &port, &tc) == -2);   /* NXDOMAIN */
    rl = dns_reply(q, ql, 1, 0, r);
    CHECK(net_dns_parse_srv(r, rl, 0x1234, target, sizeof target, &port, &tc) == 0 && tc == 1);

    /* against fake name servers on the loopback addresses */
    FakeDns a, b;
    NetThread *ta = NULL, *tb = NULL;
    int dns_port = 0;
    if (!fake_dns_start(&a, "127.0.0.1", &dns_port, 0, &ta)) { printf("dns: no UDP socket, lookup part skipped\n"); return; }
    const char one[1][64] = {"127.0.0.1"};
    port = 0;
    /* generous timeouts: these talk to a fake DNS server over loopback, and a 1 s budget turns a loaded build
     * machine into a test failure. What is under test is the answer, not how fast the machine is. */
    CHECK(net_srv_lookup_with(one, 1, dns_port, "mc.example.org", target, sizeof target, &port, 5000) == 1);
    CHECK_STR(target, "mc.example.org."); CHECK(port == 25570 && served(&a.served_udp, 1, 2.0));
    /* a silent first server: its timeout passes, the second one answers */
    int silent_ok = fake_dns_start(&b, "127.0.0.2", &dns_port, 3, &tb);
    if (silent_ok) {
        const char two[2][64] = {"127.0.0.2", "127.0.0.1"};
        double t0 = net_time();
        port = 0;
        CHECK(net_srv_lookup_with(two, 2, dns_port, "mc.example.org", target, sizeof target, &port, 300) == 1);
        double dt = net_time() - t0;
        CHECK(port == 25570 && served(&b.served_udp, 1, 2.0) && served(&a.served_udp, 2, 2.0) && dt >= 0.25 && dt < 8.0);   /* the lower bound is the point: it waited out the silent server */
        fake_dns_stop(&b, tb);
    }
    /* NXDOMAIN from the first server ends the lookup: the second is not asked */
    FakeDns nx;
    NetThread *tn = NULL;
    int nx_port = 0;
    if (fake_dns_start(&nx, "127.0.0.1", &nx_port, 2, &tn)) {
        const char nxs[1][64] = {"127.0.0.1"};
        port = 1;
        CHECK(net_srv_lookup_with(nxs, 1, nx_port, "none.example.org", target, sizeof target, &port, 500) == 0 && port == 1);
        fake_dns_stop(&nx, tn);
    }
    fake_dns_stop(&a, ta);
    /* a truncated UDP answer is asked again over TCP */
    FakeDns tcd;
    NetThread *tt = NULL;
    int tc_port = 0;
    if (fake_dns_start(&tcd, "127.0.0.1", &tc_port, 1, &tt)) {
        const char tcs[1][64] = {"127.0.0.1"};
        port = 0;
        CHECK(tcd.tcp != NET_INVALID_SOCKET);
        CHECK(net_srv_lookup_with(tcs, 1, tc_port, "mc.example.org", target, sizeof target, &port, 1000) == 1);
        CHECK(port == 25570 && served(&tcd.served_udp, 1, 2.0) && served(&tcd.served_tcp, 1, 2.0));
        fake_dns_stop(&tcd, tt);
    }
    /* ServerAddress: only port 25565 is looked up */
    char host[64] = "localhost";
    port = 25570;
    net_resolve_server_address(host, sizeof host, &port);
    CHECK_STR(host, "localhost"); CHECK(port == 25570);
}

/* ================================================================== framing + compression */
static void test_compression(void) {
    uint8_t small[10], big[5000];
    for (int i = 0; i < 10; i++) small[i] = (uint8_t)i;
    for (int i = 0; i < 5000; i++) big[i] = (uint8_t)(i % 7 == 0 ? i : 'a');
    for (int threshold = -1; threshold <= 256; threshold += 257) {
        Buf wire = {0};
        net_frame_packet(&wire, threshold, 0x21, small, sizeof small);
        net_frame_packet(&wire, threshold, 0x20, big, sizeof big);
        net_frame_packet(&wire, threshold, 0x1F, NULL, 0);
        Buf frame = {0};
        char err[200];
        size_t pos = 0;
        int ids[3], k = 0;
        size_t lens[3];
        int ok_payload = 1;
        while (pos < wire.len && k < 3) {
            int r = net_unframe_packet(wire.data + pos, wire.len - pos, threshold, &frame, err, sizeof err);
            CHECK(r > 0);
            if (r <= 0) break;
            /* incomplete frames report 0 */
            CHECK(net_unframe_packet(wire.data + pos, (size_t)r - 1, threshold, &(Buf){0}, err, sizeof err) == 0);
            PRead pr;
            pr_init(&pr, frame.data, frame.len);
            ids[k] = pr_varint(&pr);
            lens[k] = pr_remaining(&pr);
            if (k == 1 && (lens[k] != sizeof big || memcmp(frame.data + pr.pos, big, sizeof big))) ok_payload = 0;
            if (k == 0 && (lens[k] != sizeof small || memcmp(frame.data + pr.pos, small, sizeof small))) ok_payload = 0;
            k++;
            pos += (size_t)r;
        }
        CHECK(k == 3 && ids[0] == 0x21 && ids[1] == 0x20 && ids[2] == 0x1F && lens[2] == 0);
        CHECK(ok_payload);
        if (threshold >= 0) {
            /* the big packet must actually be compressed: frame shorter than the payload */
            Buf one = {0};
            net_frame_packet(&one, threshold, 0x20, big, sizeof big);
            CHECK(one.len < sizeof big);
            /* small packet below threshold: data length 0 marker */
            Buf two = {0};
            net_frame_packet(&two, threshold, 0x21, small, sizeof small);
            CHECK(two.data[1] == 0);
            /* a compressed packet claiming a size below the threshold is rejected (NettyCompressionDecoder) */
            Buf bad = {0}, body = {0};
            size_t zn;
            uint8_t *z = zlib_compress(small, sizeof small, &zn);
            pw_varint(&body, 11);
            pw_bytes(&body, z, zn);
            pw_varint(&bad, (int32_t)body.len);
            pw_bytes(&bad, body.data, body.len);
            CHECK(net_unframe_packet(bad.data, bad.len, threshold, &frame, err, sizeof err) == -1);
            free(z);
            buf_free(&one); buf_free(&two); buf_free(&bad); buf_free(&body);
        }
        buf_free(&wire);
        buf_free(&frame);
    }
    /* 21-bit frame length limit */
    uint8_t wide[4] = {0xFF, 0xFF, 0xFF, 0x01};
    char err[128];
    Buf f = {0};
    CHECK(net_unframe_packet(wide, 4, -1, &f, err, sizeof err) == -1);
    buf_free(&f);
}

/* ================================================================== crypto */
static void test_crypto(void) {
    uint8_t d[20];
    char hex[64];
    sha1((const uint8_t *)"abc", 3, d);
    bytes_to_hex(d, 20, hex);
    CHECK_STR(hex, "a9993e364706816aba3e25717850c26c9cd0d89d");
    const char *t2 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    sha1((const uint8_t *)t2, strlen(t2), d);
    bytes_to_hex(d, 20, hex);
    CHECK_STR(hex, "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
    Sha1 s;
    sha1_init(&s);
    uint8_t a[1000];
    memset(a, 'a', sizeof a);
    for (int i = 0; i < 1000; i++) sha1_update(&s, a, 1000);
    sha1_final(&s, d);
    bytes_to_hex(d, 20, hex);
    CHECK_STR(hex, "34aa973cd4c4daa4f61eeb2bdbad27316534016f");
    sha1_init(&s);
    const char *t4 = "01234567012345670123456701234567";
    for (int i = 0; i < 20; i++) sha1_update(&s, (const uint8_t *)t4, strlen(t4));
    sha1_final(&s, d);
    bytes_to_hex(d, 20, hex);
    CHECK_STR(hex, "dea356a2cddd90c7a7ecedc5ebb563934f460452");

    /* Minecraft signed digests */
    char dig[42];
    sha1((const uint8_t *)"Notch", 5, d); mc_hex_digest(d, dig); CHECK_STR(dig, "4ed1f46bbe04bc756bcb17c0c7ce3e4632f06a48");
    sha1((const uint8_t *)"jeb_", 4, d); mc_hex_digest(d, dig); CHECK_STR(dig, "-7c9d5b0044c130109a5d7b5fb5c317c02b4e28c1");   /* 2^160 - sha1; the task text dropped the final digit */
    sha1((const uint8_t *)"simon", 5, d); mc_hex_digest(d, dig); CHECK_STR(dig, "88e16a1019277b15d58faf0541e11910eb756f6");
    mc_server_hash("", (const uint8_t *)"Not", 3, (const uint8_t *)"ch", 2, dig);
    CHECK_STR(dig, "4ed1f46bbe04bc756bcb17c0c7ce3e4632f06a48");

    /* AES-128 (FIPS-197 C.1) */
    uint8_t key[16], pt[16], ct[16], rk[176];
    size_t n;
    hex_to_bytes("000102030405060708090a0b0c0d0e0f", key, &n);
    hex_to_bytes("00112233445566778899aabbccddeeff", pt, &n);
    aes128_expand_key(key, rk);
    aes128_encrypt_block(rk, pt, ct);
    bytes_to_hex(ct, 16, hex);
    CHECK_STR(hex, "69c4e0d86a7b0430d8cdb78070b4c55a");

    /* CFB8-AES128 (NIST SP 800-38A F.3.7 / F.3.8) */
    uint8_t iv[16], msg[18], want[18];
    hex_to_bytes("2b7e151628aed2a6abf7158809cf4f3c", key, &n);
    hex_to_bytes("000102030405060708090a0b0c0d0e0f", iv, &n);
    hex_to_bytes("6bc1bee22e409f96e93d7e117393172aae2d", msg, &n);
    hex_to_bytes("3b79424c9c0dd436bace9e0ed4586a4f32b9", want, &n);
    Cfb8 enc, dec;
    cfb8_init(&enc, key, iv);
    uint8_t work[18];
    memcpy(work, msg, 18);
    cfb8_encrypt(&enc, work, 7);          /* split calls keep the stream state */
    cfb8_encrypt(&enc, work + 7, 11);
    CHECK(!memcmp(work, want, 18));
    cfb8_init(&dec, key, iv);
    cfb8_decrypt(&dec, work, 18);
    CHECK(!memcmp(work, msg, 18));

    /* RSA with a fixed 1024-bit test key */
    static const char *N_HEX = "967777a4a7aac2ce972cf0db09c13177aa46db0593898ad10a761bd9bb1265b3aec193ffc439ecdf7f6dc6d53f6bf035a18e0bed065ae6e4457abe15e1b9b5fcba178233b399c0b824fe98d586502b924b5552774fd67aaca05dadf3aa0929fbb19fcfd988111376aec87a5792ae3809814f1719c370e75616eb29cb4ee5b1f3";
    static const char *D_HEX = "07bcb8f04496e9518a408b5a18145120e026a8988ecfa1cdc205f4c4ab73f4bada9fa5a69f468341b2e1c839aafb37ecea13cdd53060784300b7a112aafacbbad07a3c6f5e098f0066bfe0cf8adb69c53a84d5bc1e890b85aa1af25b1d73804ca86422f538937344f17cb8759985b0919391a84c283252ea98c8c159917b2021";
    static const char *SPKI_HEX = "30819f300d06092a864886f70d010101050003818d0030818902818100967777a4a7aac2ce972cf0db09c13177aa46db0593898ad10a761bd9bb1265b3aec193ffc439ecdf7f6dc6d53f6bf035a18e0bed065ae6e4457abe15e1b9b5fcba178233b399c0b824fe98d586502b924b5552774fd67aaca05dadf3aa0929fbb19fcfd988111376aec87a5792ae3809814f1719c370e75616eb29cb4ee5b1f30203010001";
    static const char *KAT_HEX = "4fd6bc7b8f985aa2c89291f7765c96207d6f3dcf997e0775de4c44f6215cef26cc23bd82cfc0bf613338b33be1f1363c69ce44edd5071c59a87bd2b10b69b9071d8ecdd2b3943163322beb0e75eacc71d0277eff39f0ae0637f467b6ef64a66f30ef1e2469c1609134800dd73b0e1980da4f6087442af3acc084b2457feb1f6b";
    uint8_t spki[256], nb[256], db[256], kat[256], out[256], out2[256];
    size_t spki_len, nlen, dlen, katlen;
    hex_to_bytes(SPKI_HEX, spki, &spki_len);
    hex_to_bytes(N_HEX, nb, &nlen);
    hex_to_bytes(D_HEX, db, &dlen);
    hex_to_bytes(KAT_HEX, kat, &katlen);
    RsaKey pub;
    CHECK(rsa_key_from_der(&pub, spki, spki_len) == 0);
    CHECK(pub.n_bytes == 128 && pub.e_len == 3 && pub.e[0] == 1 && pub.e[2] == 1);
    const char *m = "SlopCraft RSA known answer";
    CHECK(rsa_modexp(&pub, (const uint8_t *)m, strlen(m), pub.e, pub.e_len, out) == 0);
    CHECK(!memcmp(out, kat, 128));
    uint8_t secret[16];
    CHECK(net_random_bytes(secret, 16));
    int clen = rsa_encrypt_pkcs1(&pub, secret, 16, out, sizeof out);
    CHECK(clen == 128);
    /* decrypt with the private exponent and check the PKCS#1 v1.5 type 2 structure */
    CHECK(rsa_modexp(&pub, out, 128, db, dlen, out2) == 0);
    CHECK(out2[0] == 0 && out2[1] == 2);
    int sep = -1;
    for (int i = 2; i < 128; i++) if (out2[i] == 0) { sep = i; break; }
    CHECK(sep == 128 - 17);
    CHECK(sep > 0 && !memcmp(out2 + sep + 1, secret, 16));
    /* two encryptions of the same message differ (random padding) */
    uint8_t out3[256];
    rsa_encrypt_pkcs1(&pub, secret, 16, out3, sizeof out3);
    CHECK(memcmp(out, out3, 128) != 0);
    RsaKey pub2;
    CHECK(rsa_key_set(&pub2, nb, nlen, (const uint8_t *)"\x01\x00\x01", 3) == 0);
    CHECK(pub2.limbs == pub.limbs && !memcmp(pub2.n, pub.n, sizeof pub.n));
}

/* ================================================================== chunk sections */
static void test_block_states(void) {
    uint16_t blocks[4096], back[4096];
    /* hand-built 4-bit section: palette [air, stone, dirt:1], y=0 layer stone, block (1,2,3) dirt:1 */
    memset(blocks, 0, sizeof blocks);
    for (int i = 0; i < 256; i++) blocks[i] = 1 << 4;
    blocks[(2 << 8) | (3 << 4) | 1] = (3 << 4) | 1;
    Buf b = {0};
    pw_u8(&b, 4);
    pw_varint(&b, 3);
    pw_varint(&b, 0);
    pw_varint(&b, 1 << 4);
    pw_varint(&b, (3 << 4) | 1);
    pw_varint(&b, 256);
    uint64_t longs[256];
    memset(longs, 0, sizeof longs);
    for (int i = 0; i < 4096; i++) {
        int v = blocks[i] == 0 ? 0 : blocks[i] == (1 << 4) ? 1 : 2;
        longs[i / 16] |= (uint64_t)v << ((i % 16) * 4);
    }
    for (int i = 0; i < 256; i++) pw_i64(&b, (int64_t)longs[i]);
    pw_u8(&b, 0xEE);   /* trailing data must remain unread */
    PRead r;
    pr_init(&r, b.data, b.len);
    CHECK(net_read_block_states(&r, back) == 0);
    CHECK(!memcmp(blocks, back, sizeof blocks));
    CHECK(pr_u8(&r) == 0xEE && !r.err);
    buf_free(&b);

    /* 5 bits (values straddle long boundaries), then the global 13-bit palette */
    for (int round = 0; round < 2; round++) {
        for (int i = 0; i < 4096; i++) blocks[i] = round == 0 ? (uint16_t)(((i * 7) % 20) << 4) : (uint16_t)(((i * 13) % 300) << 4 | (i & 15));
        b = (Buf){0};
        net_write_block_states(&b, blocks);
        CHECK(b.data[0] == (round == 0 ? 5 : 13));
        pr_init(&r, b.data, b.len);
        memset(back, 0xFF, sizeof back);
        CHECK(net_read_block_states(&r, back) == 0);
        CHECK(!memcmp(blocks, back, sizeof blocks));
        CHECK(pr_remaining(&r) == 0);
        buf_free(&b);
    }
    /* bits 9..12 are read as 13 like vanilla's setBits */
    for (int i = 0; i < 4096; i++) blocks[i] = (uint16_t)(i % 4096);
    b = (Buf){0};
    net_write_block_states(&b, blocks);
    b.data[0] = 9;
    pr_init(&r, b.data, b.len);
    CHECK(net_read_block_states(&r, back) == 0 && !memcmp(blocks, back, sizeof blocks));
    buf_free(&b);
}

/* The codec's SIMD paths (net_protocol.c on src/simd.c's kernels: SSE2 / SSSE3, NEON, RVV) against
 * BlockStateContainer.write / read
 * as the general loop does them, written out here as they were before those paths existed. Every CPU level this
 * machine has (cpu_force_mask), over sections of every palette size with runs and noise, ids up to 0xFFFF, FML's
 * remap on and off, and short, padded and garbled arrays: the same bytes written and the same blocks (and return
 * value) read, or it fails. */
#include "../src/cpu.h"
#include "../src/item.h"   /* ITEM_ID_LIMIT: FML's remap tables */
static void ref_write_block_states(Buf *b, const uint16_t blocks[4096]) {
    int32_t palette[256];
    int n = 0, overflow = 0, prev = -1;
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
        int maxid = 0;
        for (int i = 0; i < 4096; i++) if (blocks[i] > maxid) maxid = blocks[i];
        bits = maxid < 8192 ? 13 : 16;
    }
    pw_u8(b, bits);
    if (!global) { pw_varint(b, n); for (int i = 0; i < n; i++) pw_varint(b, palette[i]); }
    else pw_varint(b, 0);
    size_t longs = (size_t)((4096 * bits + 63) / 64);
    uint64_t *data = calloc(longs, sizeof(uint64_t));
    for (int i = 0; i < 4096; i++) {
        uint64_t v = blocks[i];
        if (!global) for (int k = 0; k < n; k++) if (palette[k] == blocks[i]) { v = (uint64_t)k; break; }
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

static int ref_read_block_states(PRead *r, uint16_t blocks[4096]) {
    int bits = pr_u8(r);
    bits = bits <= 4 ? 4 : bits <= 8 ? bits : bits > 13 && bits <= 16 ? bits : 13;
    int32_t palette[256];
    int palette_len = 0, global = bits > 8;
    if (!global) {
        int32_t n = pr_varint(r);
        if (n < 0 || n > 256) { r->err = 1; return -1; }
        for (int i = 0; i < n; i++) palette[i] = pr_varint(r);
        palette_len = n;
    } else pr_varint(r);
    int32_t longs = pr_varint(r);
    size_t need = (size_t)((4096 * bits + 63) / 64);
    if (longs < 0 || (size_t)longs * 8 > pr_remaining(r)) { r->err = 1; return -1; }
    const uint8_t *data = pr_ptr(r, (size_t)longs * 8);
    if (!data || r->err) return -1;
    uint64_t mask = (1ull << bits) - 1;
    size_t nw = (size_t)longs < need ? (size_t)longs : need;
    for (int i = 0; i < 4096; i++) {
        uint64_t bit = (uint64_t)i * (uint64_t)bits;
        size_t start = (size_t)(bit / 64), end = (size_t)(((uint64_t)(i + 1) * bits - 1) / 64);
        int off = (int)(bit % 64);
        uint64_t v = 0;
        if (start < nw) {
            uint64_t w = 0;
            for (int j = 0; j < 8; j++) w = (w << 8) | data[start * 8 + j];
            v = (w >> off) & mask;
            if (end != start && end < nw) {
                uint64_t w2 = 0;
                for (int j = 0; j < 8; j++) w2 = (w2 << 8) | data[end * 8 + j];
                v = (v | (w2 << (64 - off))) & mask;
            }
        }
        int32_t id = global ? (int32_t)v : (int64_t)v < palette_len ? palette[v] : 0;
        if (g_fml_remap) id = fml_block_in(id);
        blocks[i] = (uint16_t)(id & 0xFFFF);
    }
    return 0;
}

static uint32_t simd_rng = 12345;
static uint32_t simd_next(void) { simd_rng = simd_rng * 1103515245u + 12345u; return simd_rng >> 8; }

static void test_block_states_simd(void) {
    /* on arm64 and riscv64 the x86 levels are the portable C, and CPU_SIMD_BASE is NEON or RVV */
    static const unsigned levels[] = {0, CPU_SIMD_BASE, CPU_SSE2 | CPU_SSSE3 | CPU_SSE41 | CPU_SSE42, ~0u};
    static uint16_t blocks[4096], a[4096], b2[4096];
    int cases = 0, bad = 0;
    for (int t = 0; t < 1500; t++) {
        /* a palette of 1..300 distinct ids, laid out in runs of random length, some sections noisy */
        int np = t < 300 ? 1 + t : 1 + (int)(simd_next() % (t & 1 ? 17 : 300));
        uint16_t pal[300];
        for (int k = 0; k < np; k++) {
            int big = simd_next() % 8 == 0;
            pal[k] = (uint16_t)(big ? simd_next() : (simd_next() % 512) << 4 | (simd_next() & 15));
        }
        if (t % 50 == 7) pal[0] = 0xFFFF;   /* the value a -1 sentinel would alias */
        int maxrun = 1 + (int)(simd_next() % 64);
        for (int i = 0; i < 4096;) {
            uint16_t v = pal[simd_next() % (unsigned)np];
            int run = 1 + (int)(simd_next() % (unsigned)maxrun);
            while (run-- && i < 4096) blocks[i++] = v;
        }
        for (int remap = 0; remap < 2; remap++) {
            if (remap) {
                uint16_t *bi = malloc(4096 * sizeof *bi);
                int32_t *ii = malloc(ITEM_ID_LIMIT * sizeof *ii), *io = malloc(ITEM_ID_LIMIT * sizeof *io);
                for (int i = 0; i < 4096; i++) bi[i] = (uint16_t)((i * 7 + 3) & 4095);
                for (int i = 0; i < ITEM_ID_LIMIT; i++) ii[i] = io[i] = i;
                fml_set_tables(bi, ii, io);
            }
            Buf ref = {0};
            ref_write_block_states(&ref, blocks);
            /* the stream as written, then cut short, padded, and with a few bytes changed */
            for (int form = 0; form < 4; form++) {
                Buf in = {0};
                buf_push(&in, ref.data, ref.len);
                if (form == 1) in.len -= 1 + simd_next() % (in.len - 1);
                if (form == 2) for (int j = 0; j < 64; j++) pw_u8(&in, (int)simd_next());
                if (form == 3) for (int j = 0; j < 8; j++) in.data[simd_next() % in.len] = (uint8_t)simd_next();
                PRead r1;
                pr_init(&r1, in.data, in.len);
                memset(b2, 0xAB, sizeof b2);
                int rc1 = ref_read_block_states(&r1, b2);
                for (size_t l = 0; l < sizeof levels / sizeof levels[0]; l++) {
                    cpu_force_mask(levels[l]);
                    if (form == 0) {
                        Buf w = {0};
                        net_write_block_states(&w, blocks);
                        if (w.len != ref.len || memcmp(w.data, ref.data, ref.len)) bad++;
                        buf_free(&w);
                    }
                    PRead r2;
                    pr_init(&r2, in.data, in.len);
                    memset(a, 0xAB, sizeof a);
                    int rc2 = net_read_block_states(&r2, a);
                    if (rc1 != rc2 || r1.err != r2.err || r1.pos != r2.pos || (rc1 == 0 && memcmp(a, b2, sizeof a))) bad++;
                    cases++;
                }
                buf_free(&in);
            }
            buf_free(&ref);
            if (remap) fml_set_tables(NULL, NULL, NULL);
        }
    }
    cpu_force_mask(~0u);
    printf("block states, SIMD paths against the general loop: %d cases, %d differ\n", cases, bad);
    CHECK(bad == 0);
}

/* ================================================================== text components */
static const char *fake_translate(const char *key) {
    if (!strcmp(key, "chat.type.text")) return "<%s> %s";
    if (!strcmp(key, "multiplayer.player.joined")) return "%s joined the game";
    if (!strcmp(key, "test.positional")) return "%2$s before %1$s, 100%%";
    return key;
}

static void test_text(void) {
    char *s;
    s = net_text_format_json("{\"text\":\"Hello\"}");
    CHECK_STR(s, "Hello\xC2\xA7r"); free(s);
    s = net_text_format_json("\"plain\"");
    CHECK_STR(s, "plain\xC2\xA7r"); free(s);
    s = net_text_format_json("not json at all");
    CHECK_STR(s, "not json at all"); free(s);
    s = net_text_format_json("{\"text\":\"\",\"extra\":[{\"text\":\"Red \",\"color\":\"red\",\"bold\":true},{\"text\":\"plain\"}]}");
    CHECK_STR(s, "\xC2\xA7" "c\xC2\xA7lRed \xC2\xA7rplain\xC2\xA7r"); free(s);
    /* style inheritance into extra, with an override */
    s = net_text_format_json("{\"text\":\"A\",\"color\":\"gold\",\"extra\":[{\"text\":\"B\",\"italic\":true},{\"text\":\"C\",\"color\":\"white\"}]}");
    CHECK_STR(s, "\xC2\xA7" "6A\xC2\xA7r\xC2\xA7" "6\xC2\xA7oB\xC2\xA7r\xC2\xA7" "fC\xC2\xA7r"); free(s);
    net_translate = fake_translate;
    s = net_text_format_json("{\"translate\":\"chat.type.text\",\"with\":[{\"text\":\"Steve\",\"color\":\"yellow\"},\"hi there\"]}");
    CHECK_STR(s, "<\xC2\xA7r\xC2\xA7" "eSteve\xC2\xA7r> \xC2\xA7rhi there\xC2\xA7r"); free(s);
    s = net_text_format_json("{\"translate\":\"multiplayer.player.joined\",\"color\":\"yellow\",\"with\":[\"Alex\"]}");
    CHECK_STR(s, "\xC2\xA7" "eAlex\xC2\xA7r\xC2\xA7" "e joined the game\xC2\xA7r"); free(s);
    s = net_text_format_json("{\"translate\":\"test.positional\",\"with\":[\"one\",{\"text\":\"two\"}]}");
    CHECK_STR(s, "two\xC2\xA7r before \xC2\xA7rone\xC2\xA7r, 100\xC2\xA7r%\xC2\xA7r"); free(s);
    s = net_text_format_json("[\"a\",{\"text\":\"b\",\"color\":\"aqua\"},\"c\"]");
    CHECK_STR(s, "a\xC2\xA7r\xC2\xA7" "bb\xC2\xA7rc\xC2\xA7r"); free(s);
    net_translate = NULL;
    s = net_text_format_json("{\"translate\":\"unknown.key\"}");
    CHECK_STR(s, "unknown.key\xC2\xA7r"); free(s);
    char strip[] = "\xC2\xA7" "cRed\xC2\xA7r text";
    net_strip_formatting(strip);
    CHECK_STR(strip, "Red text");
}

/* ================================================================== chat component events / keybind / score */
static const char *fake_keybind(const char *id) { return !strcmp(id, "key.jump") ? "SPACE" : NULL; }
static const char *fake_score(const char *entry, const char *objective) {
    return !strcmp(entry, "Steve") && !strcmp(objective, "kills") ? "7" : "";
}

/* java.util.HashMap with tree bins against Java 8: 30 keys to grow the table to 64, then 16 keys that share one
 * hashCode (Aa / BB) interleaved with 14 more of the same bucket - the bin becomes a TreeNode tree, whose order is
 * the root first and then each node after its parent, and the equal hashes order by String.compareTo. The expected
 * order was printed by Java 8's HashMap.values() after the same 60 put()s. */
static void test_hashmap_tree_order(void) {
    static const char *const K[60] = {"f0", "f2", "f3", "f4", "f5", "f6", "f7", "f8", "f9", "f10", "f11", "f12", "f13",
        "f14", "f16", "f17", "f18", "f19", "f21", "f22", "f23", "f24", "f25", "f26", "f27", "f28", "f29", "f30", "f31",
        "f32", "AaAaAaAa", "b24", "AaAaAaBB", "b46", "AaBBAaAa", "b68", "AaBBAaBB", "b181", "AaAaBBAa", "b280",
        "AaAaBBBB", "b1091", "AaBBBBAa", "b1190", "AaBBBBBB", "b2081", "BBAaAaAa", "b2180", "BBAaAaBB", "b3071",
        "BBBBAaAa", "b3093", "BBBBAaBB", "b3170", "BBAaBBAa", "b3192", "BBAaBBBB", "b3291", "BBBBBBAa", "BBBBBBBB"};
    static const int JAVA[60] = {9, 11, 10, 13, 12, 0, 14, 1, 16, 2, 15, 3, 4, 17, 5, 6, 7, 8, 18, 31, 35, 39, 41, 47,
        49, 55, 20, 19, 22, 21, 24, 23, 26, 25, 27, 29, 28, 36, 32, 46, 48, 54, 56, 50, 52, 58, 59, 30, 34, 38, 40, 42,
        44, 37, 33, 43, 45, 51, 53, 57};
    int32_t h[60];
    int perm[60], same = 1;
    for (int i = 0; i < 60; i++) h[i] = java_string_hash(K[i]);
    java_hashmap_order_keys(h, K, 60, perm);
    for (int i = 0; i < 60; i++) if (perm[i] != JAVA[i]) same = 0;
    CHECK(same);
}

static const char *bad_translate(const char *key) {
    if (!strcmp(key, "test.count") || !strcmp(key, "test.both")) return "%d items";
    if (!strcmp(key, "test.stray")) return "50% off";
    return key;
}
static const char *good_fallback(const char *key) {
    if (!strcmp(key, "test.count")) return "%s items";
    if (!strcmp(key, "test.both")) return "%x items";
    return NULL;
}

static void test_chat_components(void) {
    char *s;
    NetTextEvent ev[8];
    int n = -1;

    /* TextComponentKeybind: GameSettings.getKeyDisplayString, or the id when unbound */
    net_keybind_name = fake_keybind;
    s = net_text_format_json("{\"keybind\":\"key.jump\"}");
    CHECK_STR(s, "SPACE\xC2\xA7r"); free(s);
    s = net_text_format_json("{\"keybind\":\"key.unknown\"}");
    CHECK_STR(s, "key.unknown\xC2\xA7r"); free(s);
    net_keybind_name = NULL;

    /* TextComponentScore: the resolved "value", else the scoreboard */
    net_score_lookup = fake_score;
    s = net_text_format_json("{\"score\":{\"name\":\"Steve\",\"objective\":\"kills\"}}");
    CHECK_STR(s, "7\xC2\xA7r"); free(s);
    s = net_text_format_json("{\"score\":{\"name\":\"Steve\",\"objective\":\"kills\",\"value\":\"12\"}}");
    CHECK_STR(s, "12\xC2\xA7r"); free(s);
    s = net_text_format_json("{\"score\":{\"name\":\"Nobody\",\"objective\":\"kills\"}}");
    CHECK_STR(s, ""); free(s);
    net_score_lookup = NULL;

    /* TextComponentSelector stays verbatim */
    s = net_text_format_json("{\"selector\":\"@p\"}");
    CHECK_STR(s, "@p\xC2\xA7r"); free(s);

    /* click + hover events spanning one part of the line */
    s = net_text_format_events(
        "{\"text\":\"pick \",\"extra\":[{\"text\":\"here\",\"clickEvent\":{\"action\":\"run_command\",\"value\":\"/spawn\"},"
        "\"hoverEvent\":{\"action\":\"show_text\",\"value\":{\"text\":\"go home\"}}},{\"text\":\" ok\"}]}", ev, 8, &n);
    CHECK(n == 1);
    CHECK(n == 1 && ev[0].click == NET_CLICK_RUN_COMMAND);
    if (n == 1) CHECK_STR(ev[0].value, "/spawn");
    if (n == 1) CHECK_STR(ev[0].hover, "go home\xC2\xA7r");
    /* the span covers exactly the "here" run, not the surrounding text */
    if (n == 1) {
        CHECK(ev[0].start > 0 && ev[0].end > ev[0].start && ev[0].end <= (int)strlen(s));
        char part[64];
        int len = ev[0].end - ev[0].start;
        memcpy(part, s + ev[0].start, (size_t)len);
        part[len] = 0;
        CHECK(strstr(part, "here") != NULL);
        CHECK(strstr(part, "pick") == NULL && strstr(part, "ok") == NULL);
    }
    free(s);

    /* suggest_command inherits into children, open_url is recorded but ignored by the click handler */
    n = -1;
    s = net_text_format_events("{\"text\":\"\",\"extra\":[{\"text\":\"a\",\"clickEvent\":{\"action\":\"suggest_command\",\"value\":\"/msg x \"},"
                               "\"extra\":[{\"text\":\"b\",\"color\":\"red\"}]},{\"text\":\"c\",\"clickEvent\":{\"action\":\"open_url\",\"value\":\"https://e\"}}]}",
                               ev, 8, &n);
    CHECK(n == 2);
    if (n == 2) {
        CHECK(ev[0].click == NET_CLICK_SUGGEST_COMMAND);
        CHECK_STR(ev[0].value, "/msg x ");
        CHECK(ev[1].click == NET_CLICK_OPEN_URL);
    }
    free(s);

    /* a component without events records nothing, and the text is identical to net_text_format_json */
    n = -1;
    s = net_text_format_events("{\"text\":\"plain\"}", ev, 8, &n);
    CHECK(n == 0);
    CHECK_STR(s, "plain\xC2\xA7r");
    free(s);

    /* show_item / show_entity keep the value's unformatted text (the NBT JsonToNBT reads), show_text its formatted
     * text; an insertion makes a span of its own and is inherited, like the events */
    n = -1;
    s = net_text_format_events("{\"text\":\"[Sword]\",\"hoverEvent\":{\"action\":\"show_item\","
                               "\"value\":\"{id:\\\"minecraft:diamond_sword\\\",Count:1b}\"}}", ev, 8, &n);
    CHECK(n == 1 && ev[0].hover_action == NET_HOVER_ITEM);
    if (n == 1) CHECK_STR(ev[0].hover, "{id:\"minecraft:diamond_sword\",Count:1b}");
    free(s);
    n = -1;
    s = net_text_format_events("{\"text\":\"\",\"extra\":[{\"text\":\"Steve\",\"insertion\":\"Steve\",\"hoverEvent\":"
                               "{\"action\":\"show_entity\",\"value\":{\"text\":\"{name:\\\"Steve\\\",id:\\\"0-0\\\"}\"}},"
                               "\"extra\":[{\"text\":\"!\",\"clickEvent\":{\"action\":\"run_command\",\"value\":\"/hi\"}}]}]}",
                               ev, 8, &n);
    CHECK(n == 2);
    if (n == 2) {
        CHECK(ev[0].hover_action == NET_HOVER_ENTITY);
        CHECK_STR(ev[0].hover, "{name:\"Steve\",id:\"0-0\"}");
        CHECK_STR(ev[0].insertion, "Steve");
        CHECK(ev[1].click == NET_CLICK_RUN_COMMAND && ev[1].hover_action == NET_HOVER_ENTITY);   /* inherited */
        CHECK_STR(ev[1].insertion, "Steve");
        CHECK(ev[1].start >= ev[0].end);   /* the child's own span follows the parent's text */
    }
    free(s);
    n = -1;
    s = net_text_format_events("{\"text\":\"x\",\"insertion\":\"ins\"}", ev, 8, &n);
    CHECK(n == 1 && ev[0].click == NET_CLICK_NONE && ev[0].hover_action == NET_HOVER_NONE);
    if (n == 1) CHECK_STR(ev[0].insertion, "ins");
    free(s);

    /* TextComponentTranslation.ensureInitialized: a string with a conversion other than %s falls back to en_us; when
     * that fails as well the component cannot be shown at all */
    net_translate = bad_translate;
    net_translate_fallback = good_fallback;
    s = net_text_format_json("{\"translate\":\"test.count\",\"with\":[\"3\"]}");
    CHECK_STR(s, "3\xC2\xA7r items\xC2\xA7r"); free(s);
    int failed = 0;
    s = net_text_format_events_ex("{\"translate\":\"test.both\",\"with\":[\"3\"]}", ev, 8, &n, &failed);
    CHECK(failed == 1); free(s);
    failed = 0;
    s = net_text_format_events_ex("{\"translate\":\"test.stray\"}", ev, 8, &n, &failed);
    CHECK(failed == 1); free(s);   /* a '%' the pattern does not take: String.format throws, no fallback */
    failed = 0;
    s = net_text_format_events_ex("{\"translate\":\"test.count\",\"with\":[\"3\"]}", ev, 8, &n, &failed);
    CHECK(failed == 0); free(s);
    net_translate = NULL;
    net_translate_fallback = NULL;
}

#ifndef NET_TEST_UNIT_ONLY
/* ==================================================================================================================
 * Loopback integration test. The client (net_client.c / net_play.c) runs against the real world.c / region.c /
 * block.c / tileentity.c and entity_net.c (multiplayer entity metadata / movement); the rest of the game (players, the
 * entity registry and mob code, items, sounds) is stubbed below so the test does not depend on the renderer or on the
 * mob implementations. */
#include "../src/world.h"
#include "../src/player.h"
#include "../src/blocks_internal.h"
#include "../src/entity_internal.h"
#include "../src/advancements.h"   /* AdvClientDef / Advancement for the ClientAdvancementManager stand-ins */
#include "../src/gen.h"
#include "../src/options.h"
#include <math.h>

/* ---------------------------------------------------------------- stubs */
/* world.c's random-tick weather pass (WorldServer.updateBlocks) reaches into mob, biome and block code */
void lightning_weather_tick_chunk(World *w, Chunk *c, int raining, int thundering) { (void)w; (void)c; (void)raining; (void)thundering; }
float gen_biome_temperature_at(int id, int x, int y, int z) { (void)id; (void)x; (void)y; (void)z; return 0.8f; }
int gen_biome_can_rain(int id) { (void)id; return 1; }
void cauldron_fill_with_rain(World *w, int x, int y, int z) { (void)w; (void)x; (void)y; (void)z; }
void tutorial_handle_set_slot(const ItemStack *st) { (void)st; }   /* tutorial.c (GUI) */
void sound_stop_all(void) {}                                        /* sound.c: Minecraft.loadWorld's stopSounds */
/* net_client.c's SPacketResourcePackSend handler reaches into assets.c, which is not linked here (it would pull in
 * the zip and PNG readers and the whole resource stack); the test never exercises a server resource pack. */
const char *assets_game_dir(void) { return "."; }
int assets_set_server_pack(const char *path) { (void)path; return 0; }
void *assets_server_pack(void) { return NULL; }
void assets_clear_server_pack(void) {}
/* skins.c is not linked: a player's textures property is the client renderer's */
int skins_parse_property(const char *value, const char *signature, const uint8_t profile_uuid[16], char hashes[3][72],
                         uint8_t *slim) { (void)value; (void)signature; (void)profile_uuid; (void)hashes; (void)slim; return 0; }
/* net_http.c is not linked: no pack is ever downloaded here */
int net_http_download(const char *url, const char *const *headers, int nheaders, const char *path, int64_t max_size,
                      NetHttpProgress progress, void *ctx, volatile int *cancel, char *err, size_t errlen) {
    (void)url; (void)headers; (void)nheaders; (void)path; (void)max_size; (void)progress; (void)ctx; (void)cancel;
    snprintf(err, errlen, "not linked");
    return 0;
}
Game g_game;
Options g_options;
static const BlockClass AIR_CLASS = {.java_name = "BlockAir"};
static const BlockClass STONE_CLASS = {.java_name = "BlockStone"};
static const BlockClass CHEST_CLASS = {.java_name = "BlockChest"};
void blocks_register_all(void) {
    block_register(0, "air", &AIR_CLASS, &MAT_AIR, 0);
    block_set_hardness(block_register(1, "stone", &STONE_CLASS, &MAT_ROCK, 0), 1.5f);
    block_register(54, "chest", &CHEST_CLASS, &MAT_WOOD, 0);
}

static int chat_lines;
static char chat_log[4][512];
void game_chat(Game *g, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    if (chat_lines < 4) vsnprintf(chat_log[chat_lines], sizeof chat_log[0], fmt, ap);
    chat_lines++;
    va_end(ap);
}

void entity_set_position(Entity *e, double x, double y, double z) {
    e->posX = x; e->posY = y; e->posZ = z;
    double hw = e->width / 2.0;
    e->bb = aabb(x - hw, y, z - hw, x + hw, y + e->height, z + hw);
}
int entity_is_sneaking(const Entity *e) { return e->sneaking; }
#define STUB_MAX_ENTITIES 32
static Entity *stub_entities[STUB_MAX_ENTITIES];
static int stub_entity_count, stub_next_id;
Entity *world_add_entity(World *w, Entity *e) {
    e->world = w;
    e->id = ++stub_next_id;
    if (stub_entity_count < STUB_MAX_ENTITIES) stub_entities[stub_entity_count++] = e;
    return e;
}
Entity *world_add_entity_id(World *w, Entity *e, int id) { world_add_entity(w, e); e->id = id; return e; }
void world_remove_entity_ptr(World *w, Entity *e) {
    for (int i = 0; i < stub_entity_count; i++) if (stub_entities[i] == e) { stub_entities[i] = stub_entities[--stub_entity_count]; return; }
}
Entity *world_entity_by_id(World *w, int id) {
    for (int i = 0; i < stub_entity_count; i++) if (stub_entities[i]->world == w && stub_entities[i]->id == id) return stub_entities[i];
    return NULL;
}
int world_entity_count(World *w) { return stub_entity_count; }
Entity *world_entity_at(World *w, int i) { return stub_entities[i]; }
static int stub_entities_freed;
void entity_free(Entity *e) {
    if (!e || e->player) return;
    if (e->lv) { for (int i = 0; i < 2; i++) stack_free(&e->lv->hands[i]); for (int i = 0; i < 4; i++) stack_free(&e->lv->armor[i]); }
    free(e->lv);
    free(e->custom_name);
    free(e->passengers);
    stack_free(&e->item);
    free(e);
    stub_entities_freed++;
}
void world_remove_dead_entities(World *w) {
    for (int i = 0; i < stub_entity_count; i++) {
        Entity *e = stub_entities[i];
        if (!e->isDead || e->player) continue;
        stub_entities[i--] = stub_entities[--stub_entity_count];
        entity_free(e);
    }
}
void world_free_entities(World *w) {
    for (int i = 0; i < stub_entity_count; i++) {
        Entity *e = stub_entities[i];
        if (e->world != w || e->player) continue;
        stub_entities[i--] = stub_entities[--stub_entity_count];
        entity_free(e);
    }
}
void entities_load_chunk(World *w, struct Chunk *c) {}
void entities_save_chunk(World *w, struct Chunk *c) {}
void entities_unload_chunk(World *w, struct Chunk *c) {}
/* entity registry stand-in: only the zombie (EntityList id 54), no per-type hooks */
static const EntityType STUB_ZOMBIE = {54, "minecraft:zombie", "Zombie", 0.6f, 1.95f, 0, 0, CAT_MONSTER, ENT_OTHER, NULL, 0, NULL,
                                       ETF_LIVING | ETF_AI | ETF_MONSTER};
/* the pig (EntityList id 90): getControllingPassenger is its first passenger, so the client steers it */
static const EntityType STUB_PIG = {90, "minecraft:pig", "Pig", 0.9f, 0.9f, 0, 0, CAT_CREATURE, ENT_OTHER, NULL, 0, NULL,
                                    ETF_LIVING | ETF_AI | ETF_ANIMAL | ETF_AGEABLE};
static int stub_leash_leashed, stub_leash_holder;
static int stub_set_int(Entity *e, const char *key, int value) {
    (void)e;
    if (!strcmp(key, "leash.leashed")) { stub_leash_leashed = value; return 1; }
    if (!strcmp(key, "leash.holder_id")) { stub_leash_holder = value; return 1; }
    return 0;
}
static const EntityVT STUB_VT = {.set_int = stub_set_int};
/* entity.c riding (SPacketSetPassengers) */
int entity_start_riding(Entity *e, Entity *vehicle, int force) {
    (void)force;
    if (!e || !vehicle) return 0;
    if (vehicle->passenger_count == vehicle->passenger_cap) {
        vehicle->passenger_cap = vehicle->passenger_cap ? vehicle->passenger_cap * 2 : 4;
        vehicle->passengers = xrealloc(vehicle->passengers, sizeof(Entity *) * (size_t)vehicle->passenger_cap);
    }
    e->riding = vehicle;
    vehicle->passengers[vehicle->passenger_count++] = e;
    return 1;
}
void entity_dismount(Entity *e) {
    Entity *v = e ? e->riding : NULL;
    if (!v) return;
    for (int i = 0; i < v->passenger_count; i++)
        if (v->passengers[i] == e) {
            memmove(v->passengers + i, v->passengers + i + 1, sizeof v->passengers[0] * (size_t)(v->passenger_count - i - 1));
            v->passenger_count--;
            break;
        }
    e->riding = NULL;
}
const EntityType *entity_type_by_legacy_id(int id) { return id == 54 ? &STUB_ZOMBIE : id == 90 ? &STUB_PIG : NULL; }
const EntityVT *entity_vt(const Entity *e) { return &STUB_VT; }
const char *entity_type_name(const Entity *e) { return e->type ? e->type->name : e->kind == ENT_PLAYER ? "minecraft:player" : ""; }
const char *entity_type_base_name(const EntityType *t) { (void)t; return NULL; }   /* no mod entity types here */
void (*g_mods_entity_tick_hook)(Entity *e);
double (*g_portal_gravity_hook)(Entity *e);   /* entity.c: portal.h's gravity regions (none here) */
int (entity_is_type)(const Entity *e, const char *name) {
    const char *n = entity_type_name(e);
    if (!strncmp(n, "minecraft:", 10)) n += 10;
    if (!strncmp(name, "minecraft:", 10)) name += 10;
    return !strcmp(n, name);
}
int entity_is_type_cached(const Entity *e, const char *name, uintptr_t cache[8]) { (void)cache; return (entity_is_type)(e, name); }
Entity *entity_create(World *w, const EntityType *t) {
    Entity *e = xcalloc(1, sizeof *e);
    e->kind = t->kind;
    e->type = t;
    e->world = w;
    e->width = t->width; e->height = t->height;
    e->lv = xcalloc(1, sizeof *e->lv);
    e->lv->active_hand = -1;
    e->lv->is_mob = 1;
    e->health = 20.0f;
    return e;
}
Entity *entity_create_by_name(World *w, const char *name) { return NULL; }
/* projectiles.c: the client's fireball acceleration and flight (no fireball entities in this test) */
void projectile_fireball_set_acceleration(Entity *e, double ax, double ay, double az) { (void)e; (void)ax; (void)ay; (void)az; }
void projectile_fireball_client_tick(Entity *e) { (void)e; }
void entity_set_location_and_angles(Entity *e, double x, double y, double z, float yaw, float pitch) {
    e->prevPosX = e->lastTickPosX = x; e->prevPosY = e->lastTickPosY = y; e->prevPosZ = e->lastTickPosZ = z;
    e->rotationYaw = e->prevRotationYaw = yaw;
    e->rotationPitch = e->prevRotationPitch = pitch;
    entity_set_position(e, x, y, z);
}
void entity_move(Entity *e, int move_type, double dx, double dy, double dz) {}
int entity_material_acceleration(World *w, AABB bb, const Material *m, Entity *e) { return 0; }   /* no blocks to swim in here */
void entity_set_size(Entity *e, float w, float h) { e->width = w; e->height = h; }
void player_wake_up(Player *p) { p->sleeping = 0; p->sleep_timer = 0; }
void mods_event_client_connection(int connected, int local) { (void)connected; (void)local; }   /* no mods here */
void living_update_active_hand(Entity *e) { (void)e; }   /* EntityLivingBase.updateActiveHand: no item use here */
void tile_spawners_chunk_read(World *w, Chunk *c) { (void)w; (void)c; }   /* no spawner logic here */
static ItemStack stub_craft[5];   /* gui_inventory.c's ContainerPlayer result and 2x2 grid */
ItemStack *inventory_craft_slot(int slot) { return slot >= 0 && slot <= 4 ? &stub_craft[slot] : NULL; }
void inventory_craft_reset(void) { for (int i = 0; i < 5; i++) { stack_free(&stub_craft[i]); memset(&stub_craft[i], 0, sizeof stub_craft[i]); } }
void player_wake_up_ex(Player *p, int immediately, int set_spawn) { (void)immediately; (void)set_spawn; player_wake_up(p); }
void entity_chunk_refile(World *w, Entity *e) { (void)w; (void)e; }   /* no chunk entity lists here */
static const ItemStack STUB_EMPTY;
const ItemStack *entity_equipment(const Entity *e, int slot) { return &STUB_EMPTY; }
int item_use_duration(const ItemStack *s) { return 0; }
void living_enable_persistence(Entity *e) {}
static int stub_equipment_set;
void living_set_slot(Entity *e, int slot, ItemStack st) { stub_equipment_set = st.id; stack_free(&st); }
void ageable_set_growing_age(Entity *e, int age) { e->lv->growing_age = age; }
void world_set_entity_state(Entity *e, int state) {}
static int stub_use_finished;
void player_item_use_finished(Player *p) { (void)p; stub_use_finished++; }   /* item_use.c: entity status 9 */
static char stub_last_entity_sound[64];
void entity_play_sound(Entity *e, const char *sound, float volume, float pitch) {
    (void)e; (void)volume; (void)pitch;
    snprintf(stub_last_entity_sound, sizeof stub_last_entity_sound, "%s", sound);
}
Player *player_create(World *w) {
    Player *p = xcalloc(1, sizeof *p);
    p->e.kind = ENT_PLAYER;
    p->e.player = p;
    p->e.width = 0.6f; p->e.height = 1.8f;
    p->e.health = 20.0f;
    p->walk_speed = 0.1f; p->fly_speed = 0.05f;
    world_add_entity(w, &p->e);
    return p;
}
void player_free(Player *p) {
    if (p) { free(p->e.lv); p->e.lv = NULL; }
    for (int i = 0; i < INV_MAIN; i++) nbt_free(p->main[i].tag);
    free(p);
}
void player_set_game_type(Player *p, int t) { p->game_type = t; p->is_creative = t == 1; p->allow_flying = t == 1 || t == 3; }
float player_get_eye_height(const Player *p) { return 1.62f; }
void stack_free(ItemStack *s) { if (s) { nbt_free(s->tag); memset(s, 0, sizeof *s); } }
ItemStack stack_copy(const ItemStack *s) { ItemStack c = *s; c.tag = NULL; return c; }
static int sounds_played, events_played, particles_spawned, wither_sound_ok, anvil_sound_ok;
static char last_sound[128];
void world_play_sound(World *w, Entity *except, double x, double y, double z, const char *sound, int category, float volume, float pitch) {
    sounds_played++;
    snprintf(last_sound, sizeof last_sound, "%s", sound);
    if (!strcmp(sound, "block.anvil.use") && x == 10.0 && y == 65.0 && z == 10.0) anvil_sound_ok = 1;   /* 1/8 block fixed point */
    /* SPacketEffect 1023 (server wide) at (100, 64, 100): heard 2 blocks from the player towards the source */
    if (!strcmp(sound, "entity.wither.spawn") && category == SC_HOSTILE && x > 8.5 && z > 8.5 && x < 11.0 && z < 11.0) wither_sound_ok = 1;
}
/* world.c / tileentity.c references outside the client paths under test (singleplayer saving, loot, GUI text) */
double plat_time(void) { return net_time(); }
void dragon_fight_save(struct World *w) {}
void tile_rt_reset(World *w, int x, int y, int z) {}
int  tile_shulker_destroyed_by_creative(World *w, int x, int y, int z) { return 0; }
void tile_items_load(const Nbt *tile, ItemStack *slots, int count) {}
int  loot_fill_tile(World *w, Nbt *tile, int slot_count, float luck) { return 0; }
double entity_attribute(const Entity *e, int attr) { return attr == ATTR_MAX_HEALTH ? 20.0 : 0.0; }
ItemStack *player_held(Player *p) { return &p->main[p->current_item]; }
const char *i18n(const char *key) { return key; }
void player_send_status_key(Entity *player, const char *key, const char *color, int action_bar) {}
void player_send_status(Entity *player, const StatusMessage *m, int action_bar) {}
/* render_tile.c / entity.c / player.c stand-ins for the block-action lids, the fishing hook's angler and hand state */
void render_tile_set_chest_open(int x, int y, int z, int open) {}
int entity_get_int(const Entity *e, const char *key, int def) { return def; }
int player_is_hand_active(Player *p) { return p->using_hand != 0; }
void player_set_active_hand(Entity *e, int hand) {}
void (*g_mods_entity_client_tick_hook)(Entity *e);        /* entity.c: the Forge layer's simulated entities */
void (*g_mods_entity_status_hook)(Entity *e, int status);
/* potion.c / entity_living.c stand-ins for SPacketEntityEffect / SPacketRemoveEntityEffect / SPacketEntityProperties */
static int stub_potion_entity, stub_potion_id, stub_potion_amp, stub_potion_duration, stub_potion_ambient, stub_potion_particles;
static int stub_potion_removed_entity, stub_potion_removed_id, stub_potion_adds;
void entity_add_potion(Entity *e, int potion, int duration, int amplifier, int ambient, int particles) {
    stub_potion_adds++;
    stub_potion_entity = e->id; stub_potion_id = potion; stub_potion_amp = amplifier; stub_potion_duration = duration;
    stub_potion_ambient = ambient; stub_potion_particles = particles;
}
static int stub_cooldown_item, stub_cooldown_ticks;
void player_cooldown_set(Entity *player, int item_id, int ticks) { stub_cooldown_item = item_id; stub_cooldown_ticks = ticks; }
void player_cooldown_remove(Entity *player, int item_id) { stub_cooldown_item = item_id; stub_cooldown_ticks = 0; }
void entity_remove_potion(Entity *e, int potion) { stub_potion_removed_entity = e->id; stub_potion_removed_id = potion; }
void potion_remove_active(Entity *e, int potion) { entity_remove_potion(e, potion); }   /* removeActivePotionEffect */
int attribute_by_name(const char *n) {
    if (!strcmp(n, "generic.movementSpeed")) return ATTR_MOVEMENT_SPEED;
    if (!strcmp(n, "generic.maxHealth")) return ATTR_MAX_HEALTH;
    return -1;
}
void living_set_base(Entity *e, int a, double base) {
    if (!e->lv) e->lv = xcalloc(1, sizeof *e->lv);
    e->lv->attr[a].registered = 1;
    e->lv->attr[a].base = base;
}
void living_add_modifier(Entity *e, int a, int64_t most, int64_t least, const char *name, double amount, int op, int saved) {
    Attr *at = &e->lv->attr[a];
    if (at->mod_count == at->mod_cap) {
        at->mod_cap = at->mod_cap ? at->mod_cap * 2 : 4;
        at->mods = xrealloc(at->mods, sizeof(AttrMod) * (size_t)at->mod_cap);
    }
    AttrMod *m = &at->mods[at->mod_count++];
    m->uuid_most = most; m->uuid_least = least; m->amount = amount; m->op = op; m->saved = saved;
    snprintf(m->name, sizeof m->name, "%s", name);
}
void world_play_event(World *w, Entity *except, int type, int x, int y, int z, int data) { events_played++; }
void nav_on_block_update(World *w, int x, int y, int z, BState old, BState s) {}   /* pathfinding.c */
static int particles_by_type[64], last_item_crack_param;
void world_spawn_particle(World *w, int type, double x, double y, double z, double vx, double vy, double vz, int param) {
    particles_spawned++;
    if (type >= 0 && type < 64) particles_by_type[type]++;
    if (type == PT_ITEM_CRACK) last_item_crack_param = param;
}
/* the client copies' own particle code (entity.c / entity_living.c / potion.c / item_use.c / projectiles.c /
 * mobs_misc.c) and the rest entity_net.c and net_client.c call: nothing under test reaches them */
void entity_create_running_particles(Entity *e) {}
void entity_do_water_splash(Entity *e) {}
void living_client_air_update(Entity *e) {}
void potion_tick_effects(Entity *e) {}
void living_death_poof(Entity *e) {}
void entity_update_item_use(Entity *e, const ItemStack *st, int particles) {}
void ageable_client_update(Entity *e) {}
void throwable_client_impact(Entity *e) {}
void ender_eye_trail(Entity *e) {}
/* tileentity.c references (unused by the client paths under test) */
ItemStack stack_from_nbt(const Nbt *c) { ItemStack s = stack_make(0, 0, 0); (void)c; return s; }
int stack_max_size(const ItemStack *s) { return 64; }
Entity *entity_spawn_item(World *w, double x, double y, double z, ItemStack stack) { return NULL; }
Nbt *stack_to_nbt(const ItemStack *s, const char *name) { return nbt_new(TAG_COMPOUND, name); }
ItemStack stack_make(int id, int count, int damage) { ItemStack s = {.id = id, .count = count, .damage = damage}; return s; }
const Item *item_by_name(const char *name) { return NULL; }
const Item *item_by_id(int id) { return NULL; }
void item_alias_add(const char *from, const char *to) { (void)from; (void)to; }
void block_drop_as_item(const Block *b, World *w, int x, int y, int z, BState s, int fortune) {}
void block_observer_notify(World *w, int x, int y, int z, const Block *changed, int fx, int fy, int fz) {}
void entity_collect_collision_boxes(World *w, Entity *except, AABB area, BoxList *out) {}
void entity_fall(Entity *e, float dist, float damage_multiplier) {}
void entity_set_motion_y(Entity *e, double my) {}
Facing entity_horizontal_facing(const Entity *e) { return FACE_NORTH; }
void entity_set_portal(Entity *e, int x, int y, int z) {}
void entity_change_dimension(Entity *e, int dimension) {}
void entity_count_elytra_ticks(Entity *e) {}
void entity_player_update_size(Entity *player) {}
int block_is_exception_for_attaching(const Block *b) { return 0; }
ChunkGenerator *gen_create(const char *generator_name, const char *options, int64_t seed, int dimension, int map_features) { return NULL; }
void gen_destroy(ChunkGenerator *g) {}
/* gen_pool.c: no worker threads here (gen_create returns NULL, so world.c never asks) */
struct Nbt *(*gen_pool_read_fn)(const char *region_dir, int cx, int cz);
void (*gen_pool_light_fn)(struct Chunk *c, int has_sky_light);
void (*gw_notify_neighbors_fn)(struct World *w, int x, int y, int z, int block_id);   /* gen.c: world.c sets it */
void (*gw_immediate_tick_fn)(struct World *w, int x, int y, int z, int block_id, JRandom *rand);
void (*gw_tile_mark_dirty_fn)(struct World *w, int x, int y, int z);   /* gen.c: world.c sets it */
void gen_prefetch(ChunkGenerator *g, int cx, int cz) {}
void gen_prefetch_read(ChunkGenerator *g, const char *region_dir, int cx, int cz) {}
void gen_prefetch_round(ChunkGenerator *g) {}
struct Nbt *gen_pool_take_read(ChunkGenerator *g, int cx, int cz, int *found) { if (found) *found = 0; return NULL; }
void gen_pool_set_sky(ChunkGenerator *g, int has_sky_light) {}
int gen_chunk_check_light(ChunkGenerator *g, struct World *w, struct Chunk *c) { return 1; }
void gen_provider_biomes(ChunkGenerator *g, int x, int z, int w, int h, int *out) { for (int i = 0; i < w * h; i++) out[i] = 1; }
struct Chunk *gen_generate_chunk(ChunkGenerator *g, struct World *w, int cx, int cz) { return NULL; }
void gen_populate_around(ChunkGenerator *g, struct World *w, int cx, int cz) {}
int gen_biome_at(ChunkGenerator *g, int x, int z) { return 1; }
void gen_find_spawn(ChunkGenerator *g, struct World *w, int *x, int *y, int *z) {}
void gen_recreate_structures(ChunkGenerator *g, struct World *w, int cx, int cz) {}
void gen_warm_structures(ChunkGenerator *g, struct World *w, int cx, int cz) {}
void gen_prewarm(void) {}
void structs_save_data(ChunkGenerator *g, struct World *w) {}
void (*structs_file_writer)(const char *path, const struct Nbt *root, int via_tmp);
void gen_create_bonus_chest(struct World *w) {}

/* stats.c / advancements.c / maps.c stand-ins: net_client.c feeds them from SPacketStatistics /
 * SPacketAdvancementInfo / SPacketMaps, the real implementations are not part of this test binary. */
static int stub_stat_count;
static char stub_last_stat[160];
static int stub_last_stat_value;
void stat_set(const char *name, int value) {
    stub_stat_count++;
    snprintf(stub_last_stat, sizeof stub_last_stat, "%s", name);
    stub_last_stat_value = value;
}
/* the ClientAdvancementManager calls (advancements.c): what the client's list and progress were told */
static int stub_adv_resets, stub_adv_begins, stub_adv_defined, stub_adv_progress_calls, stub_adv_toasts;
static char stub_adv_defined_id[112], stub_adv_defined_bg[160], stub_adv_progress_name[64];
static int stub_adv_defined_flags;
static int64_t stub_adv_progress_time;
static Advancement stub_adv;
void adv_reset_progress(void) { stub_adv_resets++; }
void adv_client_begin(int first_sync) { (void)first_sync; stub_adv_begins++; }
void adv_client_end(void) {}
static void stub_adv_toast_hook(Game *g, struct Advancement *a) { (void)g; (void)a; stub_adv_toasts++; }
int adv_client_known(const char *id) { return stub_adv_defined && !strcmp(id, stub_adv_defined_id); }
Advancement *adv_client_define(const AdvClientDef *d) {
    stub_adv_defined++;
    snprintf(stub_adv_defined_id, sizeof stub_adv_defined_id, "%s", d->id);
    snprintf(stub_adv_defined_bg, sizeof stub_adv_defined_bg, "%s", d->background ? d->background : "");
    stub_adv_defined_flags = d->flags;
    stack_free((ItemStack *)&d->icon);
    snprintf(stub_adv.id, sizeof stub_adv.id, "%s", d->id);
    stub_adv.has_display = d->has_display;
    stub_adv.show_toast = (d->flags & 2) != 0;
    return &stub_adv;
}
void adv_client_remove(const char *id) { (void)id; }
Advancement *adv_get(const char *id) { return !strcmp(id, stub_adv.id) ? &stub_adv : NULL; }
Advancement *adv_client_get(const char *id) { return stub_adv_defined && !strcmp(id, stub_adv.id) ? &stub_adv : NULL; }
void adv_client_set_progress(Advancement *a, const char *const *names, const int64_t *times, int n) {
    (void)a;
    stub_adv_progress_calls++;
    if (n > 0) { snprintf(stub_adv_progress_name, sizeof stub_adv_progress_name, "%s", names[0]); stub_adv_progress_time = times[0]; }
}
int adv_is_done(const Advancement *a) { (void)a; return stub_adv_progress_calls > 0; }
/* the client's RecipeBook (advancements.c): what SPacketRecipeBook asked for */
static int stub_book_clears, stub_book_state = -1, stub_book_gui, stub_book_filter, stub_book_ids[8], stub_book_n,
           stub_book_shown[8], stub_book_m, stub_book_rw;
void adv_recipe_book_clear(void) { stub_book_clears++; }
void adv_recipe_book_apply(int state, int gui_open, int filtering, const int *ids, int n, const int *shown, int m) {
    stub_book_state = state; stub_book_gui = gui_open; stub_book_filter = filtering;
    stub_book_n = n; stub_book_m = m;
    for (int i = 0; i < n && i < 8; i++) stub_book_ids[i] = ids[i];
    for (int i = 0; i < m && i < 8; i++) stub_book_shown[i] = shown[i];
}
Nbt *adv_recipe_book_write(const char *name) { stub_book_rw++; return nbt_new(TAG_COMPOUND, name); }
void adv_recipe_book_read(const Nbt *tag) { (void)tag; stub_book_rw++; }
static int stub_map_id = -1, stub_map_scale, stub_map_deco, stub_map_columns, stub_map_rows, stub_map_first;
void maps_free(World *w) { (void)w; }
void maps_apply_packet(World *w, int id, int scale, int tracking, const uint8_t *deco, int deco_count,
                       int min_x, int min_z, int columns, int rows, const uint8_t *data) {
    (void)w; (void)tracking; (void)min_x; (void)min_z;
    stub_map_id = id;
    stub_map_scale = scale;
    stub_map_deco = deco_count;
    stub_map_columns = columns;
    stub_map_rows = rows;
    stub_map_first = data && columns > 0 ? data[0] : -1;
    (void)deco;
}

/* ---------------------------------------------------------------- fake server */
typedef struct {
    NetSocket listener;
    int port;
    char error[256];
    int status_served, login_ok, encryption_ok;
    char client_name[32];
    int protocol, next_state;
    int got_settings, got_brand, got_teleport_confirm, teleport_id, got_pos_rot, got_keepalive, keepalive_match;
    int got_chat, got_held_item, held_slot, got_dig;
    char client_chat[256];
    double pos_x, pos_y, pos_z;
    float yaw, pitch;
    /* containers / custom payloads / tab completion */
    int got_click, click_window, click_slot, click_button, click_mode, click_action, click_item;
    int got_confirm, confirm_window, confirm_action, confirm_accepted;
    int got_close, close_window;
    int got_enchant, enchant_window, enchant_button;
    int got_trsel, trsel_index;
    int got_itemname, got_beacon, beacon_primary, beacon_secondary;
    char itemname[64];
    int got_bedit, bedit_item;
    int got_tab_complete, tab_assume_command;
    char tab_text[128];
    int action_count, actions[16], action_aux[16], action_entity[16];   /* CPacketEntityAction */
    int got_vehicle_move;
    int got_seen_adv, got_recipe_settings, recipe_gui_open, recipe_filter, got_place_recipe, place_window, place_recipe, place_all;
    char seen_tab[64];
    double vehicle_x, vehicle_y, vehicle_z;
    float vehicle_yaw;
    /* the senders wired in this pass: order counter, and what each one carried */
    int seq, held_seq, use_item_seq, held_before_use;
    int got_steer, steer_left, steer_right;
    int got_interact_at, interact_at_entity, interact_at_hand;
    float interact_at_x, interact_at_y, interact_at_z;
    int got_request_stats, got_recipe_shown, recipe_shown_id, got_pick_item, pick_item_slot;
    int got_creative, creative_slot, creative_item, creative_count;
} FakeServer;

static const char *TEST_N_HEX = "967777a4a7aac2ce972cf0db09c13177aa46db0593898ad10a761bd9bb1265b3aec193ffc439ecdf7f6dc6d53f6bf035a18e0bed065ae6e4457abe15e1b9b5fcba178233b399c0b824fe98d586502b924b5552774fd67aaca05dadf3aa0929fbb19fcfd988111376aec87a5792ae3809814f1719c370e75616eb29cb4ee5b1f3";
static const char *TEST_D_HEX = "07bcb8f04496e9518a408b5a18145120e026a8988ecfa1cdc205f4c4ab73f4bada9fa5a69f468341b2e1c839aafb37ecea13cdd53060784300b7a112aafacbbad07a3c6f5e098f0066bfe0cf8adb69c53a84d5bc1e890b85aa1af25b1d73804ca86422f538937344f17cb8759985b0919391a84c283252ea98c8c159917b2021";
static const char *TEST_SPKI_HEX = "30819f300d06092a864886f70d010101050003818d0030818902818100967777a4a7aac2ce972cf0db09c13177aa46db0593898ad10a761bd9bb1265b3aec193ffc439ecdf7f6dc6d53f6bf035a18e0bed065ae6e4457abe15e1b9b5fcba178233b399c0b824fe98d586502b924b5552774fd67aaca05dadf3aa0929fbb19fcfd988111376aec87a5792ae3809814f1719c370e75616eb29cb4ee5b1f30203010001";

static int srv_wait(NetConn *c, int *id, PRead *body, double timeout) {
    double end = net_time() + timeout;
    for (;;) {
        int r = net_conn_recv(c, id, body);
        if (r != 0) return r;
        if (net_time() > end) return 0;
        net_sock_wait_readable(c->sock, 20);
    }
}

static void srv_send(NetConn *c, int id, Buf *b) {
    net_conn_send(c, id, b->data, b->len);
    net_conn_flush_blocking(c, 2000);
    buf_free(b);
}

/* PKCS#1 v1.5 decryption with the private test exponent */
static int rsa_decrypt_test(const uint8_t *ct, size_t len, uint8_t *out, size_t cap) {
    uint8_t nb[256], db[256], em[256];
    size_t nlen, dlen;
    hex_to_bytes(TEST_N_HEX, nb, &nlen);
    hex_to_bytes(TEST_D_HEX, db, &dlen);
    RsaKey k;
    if (rsa_key_set(&k, nb, nlen, (const uint8_t *)"\x01\x00\x01", 3) != 0) return -1;
    if (rsa_modexp(&k, ct, len, db, dlen, em) != 0 || em[0] != 0 || em[1] != 2) return -1;
    size_t i = 2;
    while (i < k.n_bytes && em[i]) i++;
    if (i >= k.n_bytes) return -1;
    size_t n = k.n_bytes - i - 1;
    if (n > cap) return -1;
    memcpy(out, em + i + 1, n);
    return (int)n;
}

static void serve_status(FakeServer *fs, NetConn *c) {
    int id;
    PRead body;
    if (srv_wait(c, &id, &body, 5) != 1 || id != STATUS_C_QUERY) { snprintf(fs->error, sizeof fs->error, "no status query"); return; }
    Buf b = {0};
    pw_string(&b, "{\"version\":{\"name\":\"1.12.2\",\"protocol\":340},\"players\":{\"max\":20,\"online\":2,"
                  "\"sample\":[{\"name\":\"Alice\",\"id\":\"4566e69f-c907-48ee-8d71-d7ba5aa00d20\"},{\"name\":\"Bob\",\"id\":\"4566e69f-c907-48ee-8d71-d7ba5aa00d21\"}]},"
                  "\"description\":{\"text\":\"A \",\"extra\":[{\"text\":\"Fake\",\"color\":\"gold\"},\" Server\"]},"
                  "\"favicon\":\"data:image/png;base64,iVBORw0KGgo=\"}");
    srv_send(c, STATUS_S_INFO, &b);
    if (srv_wait(c, &id, &body, 5) != 1 || id != STATUS_C_PING) { snprintf(fs->error, sizeof fs->error, "no status ping"); return; }
    int64_t t = pr_i64(&body);
    b = (Buf){0};
    pw_i64(&b, t);
    /* set before the pong goes out: the client returns as soon as it has the pong, and the test reads this then */
    fs->status_served = 1;
    srv_send(c, STATUS_S_PONG, &b);
}

static void build_chunk(Buf *pkt, int cx, int cz, int with_chest) {
    Buf data = {0};
    uint16_t blocks[4096];
    int mask = 0;
    for (int sy = 3; sy <= 4; sy++) {
        mask |= 1 << sy;
        memset(blocks, 0, sizeof blocks);
        if (sy == 3) {
            for (int z = 0; z < 16; z++) for (int x = 0; x < 16; x++) blocks[(15 << 8) | (z << 4) | x] = 1 << 4;   /* y = 63 stone */
            blocks[(0 << 8) | (2 << 4) | 1] = (2 << 4) | 1;       /* local (1, 48, 2): raw 2:1 */
        } else {
            blocks[(1 << 8) | (5 << 4) | 3] = 1 << 4;             /* local (3, 65, 5) stone */
            if (with_chest) blocks[(0 << 8) | (7 << 4) | 7] = 54 << 4;         /* (7, 64, 7) chest (the stub chest has no facing property) */
        }
        net_write_block_states(&data, blocks);
        uint8_t light[2048];
        memset(light, 0x00, sizeof light);
        if (sy == 3) light[0] = 0x0E;                             /* block light 14 at local (0, 48, 0) */
        pw_bytes(&data, light, 2048);
        memset(light, 0xFF, sizeof light);
        pw_bytes(&data, light, 2048);                             /* sky light 15 */
    }
    uint8_t biomes[256];
    memset(biomes, 4, sizeof biomes);
    pw_bytes(&data, biomes, 256);
    pw_i32(pkt, cx);
    pw_i32(pkt, cz);
    pw_bool(pkt, 1);
    pw_varint(pkt, mask);
    pw_bytearray(pkt, data.data, data.len);
    if (with_chest) {
        pw_varint(pkt, 1);
        Nbt *t = nbt_new(TAG_COMPOUND, "");
        nbt_set_string(t, "id", "minecraft:chest");
        nbt_set_int(t, TAG_INT, "x", cx * 16 + 7);
        nbt_set_int(t, TAG_INT, "y", 64);
        nbt_set_int(t, TAG_INT, "z", cz * 16 + 7);
        nbt_set_string(t, "CustomName", "Loot");
        pw_nbt(pkt, t);
        nbt_free(t);
    } else {
        pw_varint(pkt, 0);
    }
    buf_free(&data);
}

static void serve_login(FakeServer *fs, NetConn *c) {
    int id;
    PRead body;
    if (srv_wait(c, &id, &body, 5) != 1 || id != LOGIN_C_START) { snprintf(fs->error, sizeof fs->error, "no login start"); return; }
    pr_string(&body, fs->client_name, sizeof fs->client_name, 16);

    /* encryption (offline server behind an encrypting proxy): exercises RSA + AES/CFB8 end to end */
    uint8_t spki[256], token[4] = {0xDE, 0xAD, 0xBE, 0xEF};
    size_t spki_len;
    hex_to_bytes(TEST_SPKI_HEX, spki, &spki_len);
    Buf b = {0};
    pw_string(&b, "");
    pw_bytearray(&b, spki, spki_len);
    pw_bytearray(&b, token, 4);
    srv_send(c, LOGIN_S_ENCRYPTION_REQUEST, &b);
    if (srv_wait(c, &id, &body, 5) != 1 || id != LOGIN_C_ENCRYPTION_RESPONSE) { snprintf(fs->error, sizeof fs->error, "no encryption response"); return; }
    size_t sl, tl;
    uint8_t *es = pr_bytearray(&body, &sl, 1024), *et = pr_bytearray(&body, &tl, 1024);
    uint8_t secret[256], tok[256];
    int sn = es ? rsa_decrypt_test(es, sl, secret, sizeof secret) : -1;
    int tn = et ? rsa_decrypt_test(et, tl, tok, sizeof tok) : -1;
    free(es); free(et);
    if (sn != 16 || tn != 4 || memcmp(tok, token, 4)) { snprintf(fs->error, sizeof fs->error, "bad encryption response (%d, %d)", sn, tn); return; }
    fs->encryption_ok = 1;
    net_conn_enable_encryption(c, secret);

    b = (Buf){0};
    pw_varint(&b, 64);
    srv_send(c, LOGIN_S_COMPRESSION, &b);
    c->compression = 64;
    b = (Buf){0};
    pw_string(&b, "4566e69f-c907-48ee-8d71-d7ba5aa00d20");
    pw_string(&b, fs->client_name);
    srv_send(c, LOGIN_S_SUCCESS, &b);
    fs->login_ok = 1;

    /* play */
    b = (Buf){0};
    pw_i32(&b, 42); pw_u8(&b, 1); pw_i32(&b, 0); pw_u8(&b, 2); pw_u8(&b, 20); pw_string(&b, "default"); pw_bool(&b, 0);
    srv_send(c, SP_JOIN_GAME, &b);
    b = (Buf){0};
    build_chunk(&b, 0, 0, 1);
    srv_send(c, SP_CHUNK_DATA, &b);
    b = (Buf){0};
    build_chunk(&b, -1, 0, 0);
    srv_send(c, SP_CHUNK_DATA, &b);
    b = (Buf){0};
    pw_position(&b, 8, 64, 8);
    srv_send(c, SP_SPAWN_POSITION, &b);
    b = (Buf){0};
    pw_i64(&b, 123456); pw_i64(&b, -6000);
    srv_send(c, SP_TIME_UPDATE, &b);
    b = (Buf){0};
    pw_u8(&b, 0x0D); pw_f32(&b, 0.1f); pw_f32(&b, 0.2f);   /* invulnerable, may fly, creative */
    srv_send(c, SP_PLAYER_ABILITIES, &b);
    b = (Buf){0};
    pw_u8(&b, 4);
    srv_send(c, SP_HELD_ITEM_CHANGE, &b);
    b = (Buf){0};                                          /* player inventory: slot 36 hotbar 0, slot 5 helmet */
    pw_u8(&b, 0);
    pw_i16(&b, 46);
    for (int i = 0; i < 46; i++) {
        ItemStack st = stack_make(0, 0, 0);
        if (i == 36) st = stack_make(1, 64, 0);
        if (i == 5) st = stack_make(310, 1, 7);
        pw_slot(&b, &st);
    }
    srv_send(c, SP_WINDOW_ITEMS, &b);
    b = (Buf){0};
    pw_f64(&b, 8.5); pw_f64(&b, 64.0); pw_f64(&b, 8.5); pw_f32(&b, 90.0f); pw_f32(&b, 10.0f); pw_u8(&b, 0); pw_varint(&b, 77);
    srv_send(c, SP_PLAYER_POS_LOOK, &b);
    b = (Buf){0};
    pw_string(&b, "{\"translate\":\"chat.type.text\",\"with\":[{\"text\":\"Server\",\"color\":\"red\"},\"Welcome!\"]}");
    pw_u8(&b, 0);
    srv_send(c, SP_CHAT, &b);
    b = (Buf){0};
    pw_position(&b, 3, 65, 5); pw_varint(&b, 0);            /* remove the stone at (3, 65, 5) */
    srv_send(c, SP_BLOCK_CHANGE, &b);
    b = (Buf){0};
    pw_i32(&b, -1); pw_i32(&b, 0); pw_varint(&b, 2);
    pw_u8(&b, (2 << 4) | 3); pw_u8(&b, 70); pw_varint(&b, 1 << 4);   /* (-14, 70, 3) stone */
    pw_u8(&b, (15 << 4) | 15); pw_u8(&b, 63); pw_varint(&b, 0);      /* (-1, 63, 15) air */
    srv_send(c, SP_MULTI_BLOCK_CHANGE, &b);
    b = (Buf){0};
    pw_varint(&b, 8); pw_varint(&b, 4); pw_i32(&b, 80); pw_i32(&b, 520); pw_i32(&b, 80); pw_f32(&b, 1.0f); pw_f32(&b, 1.0f);
    srv_send(c, SP_SOUND_EFFECT, &b);                       /* sound id 8 = block.anvil.use */
    b = (Buf){0};
    pw_i64(&b, 0x1122334455667788LL);
    srv_send(c, SP_KEEP_ALIVE, &b);

    /* entities: a zombie with metadata, a metadata update, equipment and a relative move */
    b = (Buf){0};
    pw_varint(&b, 1000);
    uint8_t zuuid[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    pw_uuid(&b, zuuid);
    pw_varint(&b, 54);                                       /* EntityList id: zombie */
    pw_f64(&b, 4.5); pw_f64(&b, 64.0); pw_f64(&b, 4.5);
    pw_u8(&b, 64); pw_u8(&b, 0); pw_u8(&b, 64);             /* yaw 90, pitch 0, head 90 */
    pw_i16(&b, 0); pw_i16(&b, 0); pw_i16(&b, 0);
    pw_u8(&b, 7); pw_varint(&b, 2); pw_f32(&b, 15.0f);       /* health (FLOAT) */
    pw_u8(&b, 2); pw_varint(&b, 3); pw_string(&b, "Bob");   /* custom name (STRING) */
    pw_u8(&b, 0); pw_varint(&b, 0); pw_u8(&b, 0x22);         /* flags (BYTE): sneaking + invisible */
    pw_u8(&b, 0xFF);
    srv_send(c, SP_SPAWN_MOB, &b);
    b = (Buf){0};
    pw_varint(&b, 1000);
    pw_u8(&b, 7); pw_varint(&b, 2); pw_f32(&b, 12.5f);       /* health */
    pw_u8(&b, 3); pw_varint(&b, 6); pw_bool(&b, 1);          /* custom name visible (BOOLEAN) */
    pw_u8(&b, 12); pw_varint(&b, 6); pw_bool(&b, 1);         /* zombie child: no per-type hook in the stub registry */
    pw_u8(&b, 99); pw_varint(&b, 1); pw_varint(&b, 5);       /* unknown index: ignored */
    pw_u8(&b, 7); pw_varint(&b, 1); pw_varint(&b, 3);        /* wrong serializer for health: ignored */
    pw_u8(&b, 0xFF);
    srv_send(c, SP_ENTITY_METADATA, &b);
    b = (Buf){0};
    pw_varint(&b, 1000); pw_varint(&b, 0);
    { ItemStack sword = stack_make(267, 1, 0); pw_slot(&b, &sword); }
    srv_send(c, SP_ENTITY_EQUIPMENT, &b);
    b = (Buf){0};
    pw_varint(&b, 1000); pw_i16(&b, 4096); pw_i16(&b, 0); pw_i16(&b, -2048); pw_bool(&b, 1);   /* (+1, 0, -0.5) */
    srv_send(c, SP_ENTITY_REL_MOVE, &b);
    b = (Buf){0};
    pw_varint(&b, 1001);                                     /* unknown mob id: skipped, metadata still consumed */
    pw_uuid(&b, zuuid);
    pw_varint(&b, 12345);
    pw_f64(&b, 0.0); pw_f64(&b, 64.0); pw_f64(&b, 0.0);
    pw_u8(&b, 0); pw_u8(&b, 0); pw_u8(&b, 0);
    pw_i16(&b, 0); pw_i16(&b, 0); pw_i16(&b, 0);
    pw_u8(&b, 7); pw_varint(&b, 2); pw_f32(&b, 1.0f);
    pw_u8(&b, 0xFF);
    srv_send(c, SP_SPAWN_MOB, &b);

    /* ---- player list (SPacketPlayerListItem) ---- */
    uint8_t alice[16], bob[16];
    for (int i = 0; i < 16; i++) { alice[i] = (uint8_t)(0xA0 + i); bob[i] = (uint8_t)(0xB0 + i); }
    b = (Buf){0};
    pw_varint(&b, 0);                                       /* ADD_PLAYER */
    pw_varint(&b, 2);
    pw_uuid(&b, alice); pw_string(&b, "Alice"); pw_varint(&b, 0);
    pw_varint(&b, 0); pw_varint(&b, 42); pw_bool(&b, 0);    /* survival, 42 ms, no display name */
    pw_uuid(&b, bob); pw_string(&b, "Bob");
    pw_varint(&b, 1); pw_string(&b, "textures"); pw_string(&b, "value"); pw_bool(&b, 1); pw_string(&b, "sig");
    pw_varint(&b, 1); pw_varint(&b, 130);
    pw_bool(&b, 1); pw_string(&b, "{\"text\":\"Bobby\",\"color\":\"green\"}");
    srv_send(c, SP_PLAYER_LIST_ITEM, &b);
    b = (Buf){0};
    pw_varint(&b, 2); pw_varint(&b, 1); pw_uuid(&b, alice); pw_varint(&b, 7);   /* UPDATE_LATENCY */
    srv_send(c, SP_PLAYER_LIST_ITEM, &b);
    b = (Buf){0};
    pw_varint(&b, 1); pw_varint(&b, 1); pw_uuid(&b, alice); pw_varint(&b, 2);   /* UPDATE_GAME_MODE: adventure */
    srv_send(c, SP_PLAYER_LIST_ITEM, &b);
    {
        uint8_t ghost[16];
        for (int i = 0; i < 16; i++) ghost[i] = (uint8_t)(0xC0 + i);
        b = (Buf){0};
        pw_varint(&b, 0); pw_varint(&b, 1);
        pw_uuid(&b, ghost); pw_string(&b, "Ghost"); pw_varint(&b, 0);
        pw_varint(&b, 3); pw_varint(&b, 1); pw_bool(&b, 0);
        srv_send(c, SP_PLAYER_LIST_ITEM, &b);
        b = (Buf){0};
        pw_varint(&b, 4); pw_varint(&b, 1); pw_uuid(&b, ghost);                 /* REMOVE_PLAYER */
        srv_send(c, SP_PLAYER_LIST_ITEM, &b);
    }
    b = (Buf){0};
    pw_string(&b, "{\"text\":\"Header\"}");
    pw_string(&b, "{\"text\":\"Footer\"}");
    srv_send(c, SP_PLAYER_LIST_HEADER_FOOTER, &b);

    /* ---- scoreboard ---- */
    b = (Buf){0};
    pw_string(&b, "kills"); pw_u8(&b, 0); pw_string(&b, "Kills"); pw_string(&b, "integer");
    srv_send(c, SP_SCOREBOARD_OBJECTIVE, &b);
    b = (Buf){0};
    pw_u8(&b, 1); pw_string(&b, "kills");                   /* sidebar */
    srv_send(c, SP_DISPLAY_OBJECTIVE, &b);
    b = (Buf){0};
    pw_string(&b, "Alice"); pw_varint(&b, 0); pw_string(&b, "kills"); pw_varint(&b, 5);
    srv_send(c, SP_UPDATE_SCORE, &b);
    b = (Buf){0};
    pw_string(&b, "Bob"); pw_varint(&b, 0); pw_string(&b, "kills"); pw_varint(&b, 9);
    srv_send(c, SP_UPDATE_SCORE, &b);
    b = (Buf){0};
    pw_string(&b, "Carol"); pw_varint(&b, 0); pw_string(&b, "kills"); pw_varint(&b, 3);
    srv_send(c, SP_UPDATE_SCORE, &b);
    b = (Buf){0};
    pw_string(&b, "Carol"); pw_varint(&b, 1); pw_string(&b, "kills");   /* REMOVE */
    srv_send(c, SP_UPDATE_SCORE, &b);
    b = (Buf){0};
    pw_string(&b, "hp"); pw_u8(&b, 0); pw_string(&b, "HP"); pw_string(&b, "hearts");
    srv_send(c, SP_SCOREBOARD_OBJECTIVE, &b);
    b = (Buf){0};
    pw_u8(&b, 2); pw_string(&b, "hp");                      /* belowName */
    srv_send(c, SP_DISPLAY_OBJECTIVE, &b);
    b = (Buf){0};
    pw_string(&b, "Bob"); pw_varint(&b, 0); pw_string(&b, "hp"); pw_varint(&b, 17);
    srv_send(c, SP_UPDATE_SCORE, &b);
    b = (Buf){0};
    pw_string(&b, "red"); pw_u8(&b, 0);
    pw_string(&b, "Reds"); pw_string(&b, "\xC2\xA7" "c["); pw_string(&b, "]");
    pw_u8(&b, 3); pw_string(&b, "always"); pw_string(&b, "always"); pw_u8(&b, 12);
    pw_varint(&b, 2); pw_string(&b, "Bob"); pw_string(&b, "Dave");
    srv_send(c, SP_TEAMS, &b);
    b = (Buf){0};
    pw_string(&b, "red"); pw_u8(&b, 4); pw_varint(&b, 1); pw_string(&b, "Dave");   /* REMOVE_PLAYERS */
    srv_send(c, SP_TEAMS, &b);

    /* ---- EntityPlayerSP.setPlayerSPHealth: the first value is taken as is, a drop hurts, a rise halves the
     * hurt resistance ---- */
    b = (Buf){0};
    pw_f32(&b, 20.0f); pw_varint(&b, 20); pw_f32(&b, 5.0f);
    srv_send(c, SP_UPDATE_HEALTH, &b);
    b = (Buf){0};
    pw_f32(&b, 14.0f); pw_varint(&b, 19); pw_f32(&b, 4.0f);
    srv_send(c, SP_UPDATE_HEALTH, &b);
    b = (Buf){0};
    pw_f32(&b, 15.5f); pw_varint(&b, 18); pw_f32(&b, 3.0f);
    srv_send(c, SP_UPDATE_HEALTH, &b);

    /* ---- the recipe book (SPacketRecipeBook INIT, then ADD and REMOVE) and a ghost recipe for window 0 ---- */
    b = (Buf){0};
    pw_varint(&b, 0); pw_bool(&b, 1); pw_bool(&b, 0);
    pw_varint(&b, 2); pw_varint(&b, 11); pw_varint(&b, 20);   /* unlocked */
    pw_varint(&b, 1); pw_varint(&b, 20);                      /* displayed (new) */
    srv_send(c, SP_RECIPE_BOOK, &b);
    b = (Buf){0};
    pw_u8(&b, 7); pw_varint(&b, 40);                          /* another window: ignored */
    srv_send(c, SP_PLACE_GHOST_RECIPE, &b);
    b = (Buf){0};
    pw_u8(&b, 0); pw_varint(&b, 25);                          /* the player inventory: recipe index 14 */
    srv_send(c, SP_PLACE_GHOST_RECIPE, &b);

    /* ---- a server driven container: open, fill, update one slot, a property and a rejected transaction ---- */
    b = (Buf){0};
    pw_u8(&b, 3);
    pw_string(&b, "minecraft:chest");
    pw_string(&b, "{\"text\":\"Chest\"}");
    pw_u8(&b, 27);
    srv_send(c, SP_OPEN_WINDOW, &b);
    b = (Buf){0};
    pw_u8(&b, 3);
    pw_i16(&b, 63);                                         /* 27 chest + 27 inventory + 9 hotbar */
    for (int i = 0; i < 63; i++) {
        ItemStack st = stack_make(0, 0, 0);
        if (i == 1) st = stack_make(1, 12, 0);       /* chest slot 1: 12 stone */
        if (i == 30) st = stack_make(1, 3, 0);       /* mirrors into InventoryPlayer.main[12] */
        if (i == 54) st = stack_make(1, 64, 0);      /* the hotbar the server already sent for window 0 */
        pw_slot(&b, &st);
    }
    srv_send(c, SP_WINDOW_ITEMS, &b);
    b = (Buf){0};
    pw_u8(&b, 3); pw_i16(&b, 0);
    { ItemStack st = stack_make(1, 5, 0); pw_slot(&b, &st); }
    srv_send(c, SP_SET_SLOT, &b);
    b = (Buf){0};
    pw_u8(&b, 3); pw_i16(&b, 2); pw_i16(&b, 111);
    srv_send(c, SP_WINDOW_PROPERTY, &b);
    b = (Buf){0};
    pw_u8(&b, 3); pw_i16(&b, 99); pw_bool(&b, 0);           /* not accepted: the client must echo it back */
    srv_send(c, SP_CONFIRM_TRANSACTION, &b);

    /* ---- custom payloads ---- */
    b = (Buf){0};
    pw_string(&b, "MC|TrList");
    pw_i32(&b, 3);
    pw_u8(&b, 2);
    { ItemStack buy = stack_make(388, 2, 0), sell = stack_make(264, 1, 0);
      pw_slot(&b, &buy); pw_slot(&b, &sell); pw_bool(&b, 0); pw_bool(&b, 0); pw_i32(&b, 1); pw_i32(&b, 7); }
    { ItemStack buy = stack_make(388, 5, 0), sell = stack_make(276, 1, 0), buy2 = stack_make(339, 3, 0);
      pw_slot(&b, &buy); pw_slot(&b, &sell); pw_bool(&b, 1); pw_slot(&b, &buy2);
      pw_bool(&b, 1); pw_i32(&b, 7); pw_i32(&b, 7); }
    srv_send(c, SP_CUSTOM_PAYLOAD, &b);
    b = (Buf){0};
    pw_string(&b, "MC|StopSound"); pw_string(&b, "music"); pw_string(&b, "minecraft:music.game");
    srv_send(c, SP_CUSTOM_PAYLOAD, &b);
    b = (Buf){0};
    pw_string(&b, "SomeMod|Hello"); pw_bytes(&b, (const uint8_t *)"\1\2\3\4", 4);   /* unknown: ignored safely */
    srv_send(c, SP_CUSTOM_PAYLOAD, &b);
    /* MC|DebugPath: entity 42, half-size 0.4, Path.read (index 1, the target, two points, one open, none closed) */
    b = (Buf){0};
    pw_string(&b, "MC|DebugPath");
    pw_i32(&b, 42); pw_f32(&b, 0.4f);
    pw_i32(&b, 1);
    pw_path_point(&b, 5, 64, 5, 0.0f, 2);
    pw_i32(&b, 2); pw_path_point(&b, 1, 64, 1, 0.0f, 2); pw_path_point(&b, 2, 64, 1, 8.0f, 6);
    pw_i32(&b, 1); pw_path_point(&b, 3, 64, 3, 0.0f, 1);
    pw_i32(&b, 0);
    srv_send(c, SP_CUSTOM_PAYLOAD, &b);
    b = (Buf){0};                                            /* a node type past PathNodeType: not added */
    pw_string(&b, "MC|DebugPath");
    pw_i32(&b, 43); pw_f32(&b, 0.4f); pw_i32(&b, 0); pw_path_point(&b, 5, 64, 5, 0.0f, 99);
    pw_i32(&b, 0); pw_i32(&b, 0); pw_i32(&b, 0);
    srv_send(c, SP_CUSTOM_PAYLOAD, &b);
    /* (MC|DebugNeighborsUpdate is 23 characters, over the 20 SPacketCustomPayload reads: it can never arrive - the
     * decoder fails and the client disconnects, as vanilla's does - so it is not sent here) */

    /* ---- statistics / advancements / map / passengers / cooldown / camera ---- */
    b = (Buf){0};
    pw_varint(&b, 2);
    pw_string(&b, "stat.walkOneCm"); pw_varint(&b, 1234);
    pw_string(&b, "stat.mineBlock.minecraft.stone"); pw_varint(&b, 7);
    srv_send(c, SP_STATISTICS, &b);
    b = (Buf){0};
    pw_bool(&b, 1);                                          /* first sync */
    pw_varint(&b, 1);                                        /* one advancement definition */
    pw_string(&b, "minecraft:story/root");
    pw_bool(&b, 0);                                          /* no parent */
    pw_bool(&b, 1);                                          /* display info */
    pw_string(&b, "{\"translate\":\"advancements.story.root.title\"}");
    pw_string(&b, "{\"text\":\"desc\"}");
    { ItemStack icon = stack_make(3, 1, 0); pw_slot(&b, &icon); }
    pw_varint(&b, 0);                                        /* FrameType.TASK */
    pw_i32(&b, 1 | 2);                                       /* background + show toast */
    pw_string(&b, "minecraft:textures/gui/advancements/backgrounds/stone.png");
    pw_f32(&b, 0.0f); pw_f32(&b, 0.5f);
    pw_varint(&b, 1); pw_string(&b, "crafting_table");       /* criteria */
    pw_varint(&b, 1); pw_varint(&b, 1); pw_string(&b, "crafting_table");   /* requirements */
    pw_varint(&b, 0);                                        /* nothing removed */
    pw_varint(&b, 1);                                        /* one progress entry */
    pw_string(&b, "minecraft:story/root");
    pw_varint(&b, 1);
    pw_string(&b, "crafting_table"); pw_bool(&b, 1); pw_i64(&b, 1505000000000LL);
    srv_send(c, SP_ADVANCEMENT_INFO, &b);
    b = (Buf){0};
    pw_bool(&b, 1); pw_string(&b, "minecraft:story/root");
    srv_send(c, SP_SELECT_ADVANCEMENT_TAB, &b);
    b = (Buf){0};
    pw_varint(&b, 7); pw_u8(&b, 2); pw_bool(&b, 1);
    pw_varint(&b, 1); pw_u8(&b, (1 << 4) | 3);   /* MapDecoration.Type.FRAME, rotation 3 */ pw_u8(&b, 10); pw_u8(&b, 20);
    pw_u8(&b, 2); pw_u8(&b, 2); pw_u8(&b, 0); pw_u8(&b, 0);
    pw_bytearray(&b, (const uint8_t *)"\x08\x09\x0A\x0B", 4);
    srv_send(c, SP_MAP, &b);
    b = (Buf){0};                                            /* a second zombie that rides the first one */
    pw_varint(&b, 1002);
    pw_uuid(&b, zuuid);
    pw_varint(&b, 54);
    pw_f64(&b, 4.5); pw_f64(&b, 64.0); pw_f64(&b, 4.5);
    pw_u8(&b, 0); pw_u8(&b, 0); pw_u8(&b, 0);
    pw_i16(&b, 0); pw_i16(&b, 0); pw_i16(&b, 0);
    pw_u8(&b, 0xFF);
    srv_send(c, SP_SPAWN_MOB, &b);
    b = (Buf){0};
    pw_varint(&b, 1000); pw_varint(&b, 1); pw_varint(&b, 1002);
    srv_send(c, SP_SET_PASSENGERS, &b);
    b = (Buf){0};
    pw_i32(&b, 1002); pw_i32(&b, 1000);                      /* leash: 1002 held by 1000 */
    srv_send(c, SP_ENTITY_ATTACH, &b);
    b = (Buf){0};
    pw_varint(&b, 261); pw_varint(&b, 40);
    srv_send(c, SP_COOLDOWN, &b);
    b = (Buf){0};
    pw_varint(&b, 1000);
    srv_send(c, SP_CAMERA, &b);

    /* ---- potion effects (SPacketEntityEffect / SPacketRemoveEntityEffect) ---- */
    b = (Buf){0};
    pw_varint(&b, 42); pw_u8(&b, 1); pw_u8(&b, 1); pw_varint(&b, 600); pw_u8(&b, 2);   /* player: Speed II, particles */
    srv_send(c, SP_ENTITY_EFFECT, &b);
    b = (Buf){0};
    pw_varint(&b, 5555); pw_u8(&b, 14); pw_u8(&b, 0); pw_varint(&b, 100); pw_u8(&b, 0); /* unknown entity: ignored */
    srv_send(c, SP_ENTITY_EFFECT, &b);
    b = (Buf){0};
    pw_varint(&b, 1000); pw_u8(&b, 14); pw_u8(&b, 0xFF); pw_varint(&b, 32767); pw_u8(&b, 1); /* amplifier byte -1, ambient */
    srv_send(c, SP_ENTITY_EFFECT, &b);
    b = (Buf){0};
    pw_varint(&b, 1000); pw_u8(&b, 14);
    srv_send(c, SP_REMOVE_ENTITY_EFFECT, &b);

    /* ---- attributes (SPacketEntityProperties): speed with the sprint modifier, an attribute this client lacks ---- */
    b = (Buf){0};
    pw_varint(&b, 42); pw_i32(&b, 2);
    pw_string(&b, "generic.movementSpeed"); pw_f64(&b, 0.1); pw_varint(&b, 1);
    { uint8_t sprint[16] = {0x66, 0x2A, 0x6B, 0x8D, 0xDA, 0x3E, 0x4C, 0x1C, 0x88, 0x13, 0x96, 0xEA, 0x60, 0x97, 0x27, 0x8D};
      pw_uuid(&b, sprint); pw_f64(&b, 0.30000001192092896); pw_u8(&b, 2); }
    pw_string(&b, "mod.customThing"); pw_f64(&b, 5.0); pw_varint(&b, 1);
    { uint8_t u[16] = {0}; pw_uuid(&b, u); pw_f64(&b, 1.0); pw_u8(&b, 0); }
    srv_send(c, SP_ENTITY_PROPERTIES, &b);

    /* ---- riding a zombie: Entity.canPassengerSteer is false (no controlling passenger), SPacketMoveVehicle is
     * ignored and nothing is echoed ---- */
    b = (Buf){0};
    pw_varint(&b, 1005); pw_uuid(&b, zuuid); pw_varint(&b, 54);
    pw_f64(&b, 4.5); pw_f64(&b, 64.0); pw_f64(&b, 4.5);
    pw_u8(&b, 0); pw_u8(&b, 0); pw_u8(&b, 0);
    pw_i16(&b, 0); pw_i16(&b, 0); pw_i16(&b, 0);
    pw_u8(&b, 0xFF);
    srv_send(c, SP_SPAWN_MOB, &b);
    b = (Buf){0};
    pw_varint(&b, 1005); pw_varint(&b, 1); pw_varint(&b, 42);
    srv_send(c, SP_SET_PASSENGERS, &b);
    b = (Buf){0};
    pw_f64(&b, 77.0); pw_f64(&b, 77.0); pw_f64(&b, 77.0); pw_f32(&b, 0); pw_f32(&b, 0);
    srv_send(c, SP_MOVE_VEHICLE, &b);
    b = (Buf){0};
    pw_varint(&b, 1005); pw_varint(&b, 0);
    srv_send(c, SP_SET_PASSENGERS, &b);

    /* ---- riding a pig the client steers (SPacketMoveVehicle -> CPacketVehicleMove echo) ---- */
    b = (Buf){0};
    pw_varint(&b, 1003); pw_uuid(&b, zuuid); pw_varint(&b, 90);
    pw_f64(&b, 6.5); pw_f64(&b, 64.0); pw_f64(&b, 6.5);
    pw_u8(&b, 0); pw_u8(&b, 0); pw_u8(&b, 0);
    pw_i16(&b, 0); pw_i16(&b, 0); pw_i16(&b, 0);
    pw_u8(&b, 0xFF);
    srv_send(c, SP_SPAWN_MOB, &b);
    b = (Buf){0};
    pw_f64(&b, 99.0); pw_f64(&b, 99.0); pw_f64(&b, 99.0); pw_f32(&b, 0); pw_f32(&b, 0);   /* not riding: ignored */
    srv_send(c, SP_MOVE_VEHICLE, &b);
    b = (Buf){0};
    pw_varint(&b, 1003); pw_varint(&b, 1); pw_varint(&b, 42);
    srv_send(c, SP_SET_PASSENGERS, &b);
    b = (Buf){0};
    pw_f64(&b, 10.25); pw_f64(&b, 65.0); pw_f64(&b, -3.5); pw_f32(&b, 450.0f); pw_f32(&b, 120.0f);
    srv_send(c, SP_MOVE_VEHICLE, &b);
    b = (Buf){0};
    pw_varint(&b, 1003); pw_varint(&b, 0);                   /* dismount again */
    srv_send(c, SP_SET_PASSENGERS, &b);

    /* ---- MC|BOpen: a written book in the selected hotbar slot (4 = container slot 40) ---- */
    b = (Buf){0};
    pw_u8(&b, 0); pw_i16(&b, 40);
    { ItemStack book = stack_make(387, 1, 0); pw_slot(&b, &book); }
    srv_send(c, SP_SET_SLOT, &b);
    b = (Buf){0};
    pw_string(&b, "MC|BOpen"); pw_varint(&b, 0);
    srv_send(c, SP_CUSTOM_PAYLOAD, &b);
    b = (Buf){0};
    pw_string(&b, "MC|BOpen"); pw_varint(&b, 1);             /* off hand is empty: nothing opens */
    srv_send(c, SP_CUSTOM_PAYLOAD, &b);

    /* ---- explosion: centre puffs + one puff and one smoke particle per affected block, blocks removed ---- */
    b = (Buf){0};
    pw_position(&b, 2, 66, 2); pw_varint(&b, 1 << 4);
    srv_send(c, SP_BLOCK_CHANGE, &b);
    b = (Buf){0};
    pw_f32(&b, 2.5f); pw_f32(&b, 66.5f); pw_f32(&b, 2.5f); pw_f32(&b, 3.0f);
    pw_i32(&b, 2); pw_u8(&b, 0); pw_u8(&b, 0); pw_u8(&b, 0); pw_u8(&b, 1); pw_u8(&b, 0); pw_u8(&b, 0);
    pw_f32(&b, 0.0f); pw_f32(&b, 0.0f); pw_f32(&b, 0.0f);
    srv_send(c, SP_EXPLOSION, &b);

    /* ---- SPacketParticles ITEM_CRACK (a splash potion's crumbs: item 373, metadata 8197) ---- */
    b = (Buf){0};
    pw_i32(&b, PT_ITEM_CRACK); pw_bool(&b, 0);
    pw_f32(&b, 2.5f); pw_f32(&b, 65.0f); pw_f32(&b, 2.5f); pw_f32(&b, 0.0f); pw_f32(&b, 0.1f); pw_f32(&b, 0.0f);
    pw_f32(&b, 1.0f); pw_i32(&b, 0);
    pw_varint(&b, 373); pw_varint(&b, 8197);
    srv_send(c, SP_PARTICLES, &b);

    /* ---- SPacketEntityStatus 22 on the local player: reducedDebugInfo on ---- */
    b = (Buf){0};
    pw_i32(&b, 42); pw_u8(&b, 22);
    srv_send(c, SP_ENTITY_STATUS, &b);
    /* ---- statuses 9 (item use finished), 26 (op level 2) and 37 (hurt by fire: EntityPlayerSP plays its sound) ---- */
    b = (Buf){0};
    pw_i32(&b, 42); pw_u8(&b, 9);
    srv_send(c, SP_ENTITY_STATUS, &b);
    b = (Buf){0};
    pw_i32(&b, 42); pw_u8(&b, 26);
    srv_send(c, SP_ENTITY_STATUS, &b);
    b = (Buf){0};
    pw_i32(&b, 42); pw_u8(&b, 37);
    srv_send(c, SP_ENTITY_STATUS, &b);

    /* ---- SPacketAnimation 4: critical hit particles around the zombie ---- */
    b = (Buf){0};
    pw_varint(&b, 1000); pw_u8(&b, 4);
    srv_send(c, SP_ANIMATION, &b);

    /* ---- a server wide effect (SPacketEffect 1023, wither spawn) far away ---- */
    b = (Buf){0};
    pw_i32(&b, 1023); pw_position(&b, 100, 64, 100); pw_i32(&b, 0); pw_bool(&b, 1);
    srv_send(c, SP_EFFECT, &b);

    /* ---- titles: TIMES, SUBTITLE, TITLE, then CLEAR (which zeroes the fade times, GuiIngame quirk) ---- */
    b = (Buf){0};
    pw_varint(&b, 3); pw_i32(&b, 5); pw_i32(&b, 40); pw_i32(&b, 6);
    srv_send(c, SP_TITLE, &b);
    b = (Buf){0};
    pw_varint(&b, 1); pw_string(&b, "{\"text\":\"sub\"}");
    srv_send(c, SP_TITLE, &b);
    b = (Buf){0};
    pw_varint(&b, 0); pw_string(&b, "{\"text\":\"Hello\"}");
    srv_send(c, SP_TITLE, &b);
    b = (Buf){0};
    pw_varint(&b, 2); pw_string(&b, "{\"text\":\"bar\"}");
    srv_send(c, SP_TITLE, &b);
    b = (Buf){0};
    pw_varint(&b, 4);
    srv_send(c, SP_TITLE, &b);

    /* ---- a colour coded 40-character score holder (60 UTF-8 bytes) ---- */
    b = (Buf){0};
    pw_string(&b, "\xC2\xA7" "a" "\xC2\xA7" "lTop Killer of the Week!!!!!!!!!!!!!!");
    pw_varint(&b, 0); pw_string(&b, "hp"); pw_varint(&b, 3);
    srv_send(c, SP_UPDATE_SCORE, &b);

    /* collect client responses */
    double end = net_time() + 8.0;
    while (net_time() < end && !(fs->got_teleport_confirm && fs->got_pos_rot && fs->got_keepalive && fs->got_brand &&
                                 fs->got_settings && fs->got_chat && fs->got_dig && fs->got_held_item &&
                                 fs->got_click && fs->got_confirm && fs->got_trsel && fs->got_itemname &&
                                 fs->got_beacon && fs->got_enchant && fs->got_tab_complete && fs->got_bedit &&
                                 fs->got_close && fs->got_vehicle_move && fs->got_seen_adv && fs->got_recipe_settings &&
                                 fs->got_place_recipe && fs->got_steer && fs->got_interact_at && fs->got_request_stats &&
                                 fs->got_recipe_shown && fs->got_pick_item && fs->got_creative && fs->use_item_seq)) {
        int r = srv_wait(c, &id, &body, 0.2);
        if (r < 0) break;
        if (r == 0) continue;
        fs->seq++;
        switch (id) {
        case CP_CONFIRM_TELEPORT: fs->got_teleport_confirm = 1; fs->teleport_id = pr_varint(&body); break;
        case CP_STEER_BOAT: fs->got_steer = 1; fs->steer_left = pr_bool(&body); fs->steer_right = pr_bool(&body); break;
        case CP_USE_ENTITY: {
            int eid = pr_varint(&body), action = pr_varint(&body);
            if (action == 2) {
                fs->interact_at_x = pr_f32(&body); fs->interact_at_y = pr_f32(&body); fs->interact_at_z = pr_f32(&body);
                fs->interact_at_hand = pr_varint(&body);
                fs->interact_at_entity = eid;
                fs->got_interact_at = !body.err && pr_remaining(&body) == 0;
            }
            break;
        }
        case CP_CLIENT_STATUS: if (pr_varint(&body) == 1) fs->got_request_stats = 1; break;
        case CP_CREATIVE_INVENTORY_ACTION: {
            fs->creative_slot = pr_i16(&body);
            ItemStack st = pr_slot(&body);
            fs->creative_item = st.id;
            fs->creative_count = st.count;
            stack_free(&st);
            fs->got_creative = !body.err;
            break;
        }
        case CP_TRY_USE_ITEM:   /* the held item change must be the packet right before */
            fs->use_item_seq = fs->seq;
            fs->held_before_use = fs->held_seq == fs->seq - 1 ? fs->held_slot : -1;
            break;
        case CP_PLAYER_POSITION_ROTATION:
            if (!fs->got_pos_rot) {
                fs->pos_x = pr_f64(&body); fs->pos_y = pr_f64(&body); fs->pos_z = pr_f64(&body);
                fs->yaw = pr_f32(&body); fs->pitch = pr_f32(&body);
                fs->got_pos_rot = 1;
            }
            break;
        case CP_KEEP_ALIVE: fs->got_keepalive = 1; fs->keepalive_match = pr_i64(&body) == 0x1122334455667788LL; break;
        case CP_CUSTOM_PAYLOAD: {
            char ch[32];
            pr_string(&body, ch, sizeof ch, 20);
            if (!strcmp(ch, "MC|Brand")) {
                char brand[32];
                pr_string(&body, brand, sizeof brand, 32767);
                if (!strcmp(brand, "vanilla")) fs->got_brand = 1;
            } else if (!strcmp(ch, "MC|TrSel")) {
                fs->got_trsel = 1;
                fs->trsel_index = pr_i32(&body);
            } else if (!strcmp(ch, "MC|ItemName")) {
                fs->got_itemname = 1;
                pr_string(&body, fs->itemname, sizeof fs->itemname, 32767);
            } else if (!strcmp(ch, "MC|Beacon")) {
                fs->got_beacon = 1;
                fs->beacon_primary = pr_i32(&body);
                fs->beacon_secondary = pr_i32(&body);
            } else if (!strcmp(ch, "MC|PickItem")) {
                fs->pick_item_slot = pr_varint(&body);
                fs->got_pick_item = !body.err;
            } else if (!strcmp(ch, "MC|BEdit")) {
                ItemStack st = pr_slot(&body);
                fs->got_bedit = 1;
                fs->bedit_item = st.id;
                stack_free(&st);
            }
            break;
        }
        case CP_CLIENT_SETTINGS: fs->got_settings = 1; break;
        case CP_CHAT: fs->got_chat = 1; pr_string(&body, fs->client_chat, sizeof fs->client_chat, 256); break;
        case CP_HELD_ITEM_CHANGE: fs->got_held_item = 1; fs->held_slot = pr_i16(&body); fs->held_seq = fs->seq; break;
        case CP_PLAYER_DIGGING: fs->got_dig = 1; break;
        case CP_CLICK_WINDOW: {
            fs->click_window = pr_u8(&body);
            fs->click_slot = pr_i16(&body);
            fs->click_button = pr_u8(&body);
            fs->click_action = pr_i16(&body);
            fs->click_mode = pr_varint(&body);
            ItemStack st = pr_slot(&body);
            fs->click_item = st.id;
            stack_free(&st);
            fs->got_click = 1;
            break;
        }
        case CP_CONFIRM_TRANSACTION:
            fs->confirm_window = pr_u8(&body);
            fs->confirm_action = pr_i16(&body);
            fs->confirm_accepted = pr_bool(&body);
            fs->got_confirm = 1;
            break;
        case CP_CLOSE_WINDOW: fs->got_close = 1; fs->close_window = pr_u8(&body); break;
        case CP_SEEN_ADVANCEMENTS:
            if (pr_varint(&body) == 0) pr_string(&body, fs->seen_tab, sizeof fs->seen_tab, 32767);
            fs->got_seen_adv = !body.err && pr_remaining(&body) == 0;
            break;
        case CP_RECIPE_INFO:
            if (pr_varint(&body) == 0) {
                fs->recipe_shown_id = pr_i32(&body);
                fs->got_recipe_shown = !body.err && pr_remaining(&body) == 0;
            } else {
                fs->recipe_gui_open = pr_bool(&body);
                fs->recipe_filter = pr_bool(&body);
                fs->got_recipe_settings = !body.err && pr_remaining(&body) == 0;
            }
            break;
        case CP_PLACE_RECIPE:
            fs->place_window = pr_u8(&body);
            fs->place_recipe = pr_varint(&body);
            fs->place_all = pr_bool(&body);
            fs->got_place_recipe = !body.err && pr_remaining(&body) == 0;
            break;
        case CP_VEHICLE_MOVE:
            if (!fs->got_vehicle_move++) {
                fs->vehicle_x = pr_f64(&body); fs->vehicle_y = pr_f64(&body); fs->vehicle_z = pr_f64(&body);
                fs->vehicle_yaw = pr_f32(&body);
            }
            break;
        case CP_ENCHANT_ITEM:
            fs->got_enchant = 1;
            fs->enchant_window = pr_u8(&body);
            fs->enchant_button = pr_u8(&body);
            break;
        case CP_ENTITY_ACTION:
            if (fs->action_count < 16) {
                fs->action_entity[fs->action_count] = pr_varint(&body);
                fs->actions[fs->action_count] = pr_varint(&body);
                fs->action_aux[fs->action_count] = pr_varint(&body);
                if (!body.err && pr_remaining(&body) == 0) fs->action_count++;
            }
            break;
        case CP_TAB_COMPLETE: {
            pr_string(&body, fs->tab_text, sizeof fs->tab_text, 32767);
            fs->tab_assume_command = pr_bool(&body);
            fs->got_tab_complete = 1;
            Buf t = {0};
            pw_varint(&t, 2);
            pw_string(&t, "/gamemode");
            pw_string(&t, "/gamerule");
            srv_send(c, SP_TAB_COMPLETE, &t);
            break;
        }
        default: break;
        }
    }
    b = (Buf){0};
    pw_string(&b, "{\"text\":\"Bye!\",\"color\":\"yellow\"}");
    srv_send(c, SP_DISCONNECT, &b);
}

/* a pre-1.7 server: the modern status handshake is dropped, then the 0xFE 0x01 ping gets a 0xFF kick with the
 * "\u00a71" fields (ServerPinger.tryCompatibilityPing) */
typedef struct { NetSocket listener; int port; int got_fe01fa; char host[64]; int host_port; } LegacyServer;
static void legacy_server_main(void *arg) {
    LegacyServer *ls = arg;
    NetSocket c = net_sock_accept(ls->listener, 5000);    /* the modern ping: closed without an answer */
    if (c != NET_INVALID_SOCKET) { net_sleep_ms(50); net_sock_close(c); }
    c = net_sock_accept(ls->listener, 5000);
    if (c == NET_INVALID_SOCKET) return;
    net_sock_set_blocking(c, 1);
    uint8_t req[512];
    size_t n = 0;
    double end = net_time() + 3.0;
    while (n < 3 + 2 + 22 + 2 + 1 + 2 && net_time() < end) {
        int k = net_sock_recv(c, req + n, sizeof req - n);
        if (k < 0) break;
        n += (size_t)k;
    }
    while (net_time() < end && n >= 32) {                 /* the rest: host chars + int port */
        int hl = req[30] << 8 | req[31];
        if (n >= (size_t)(32 + hl * 2 + 4)) {
            for (int i = 0; i < hl && i < 63; i++) ls->host[i] = (char)req[33 + i * 2];
            const uint8_t *pp = req + 32 + hl * 2;
            ls->host_port = pp[0] << 24 | pp[1] << 16 | pp[2] << 8 | pp[3];
            break;
        }
        int k = net_sock_recv(c, req + n, sizeof req - n);
        if (k < 0) break;
        n += (size_t)k;
    }
    ls->got_fe01fa = n >= 3 && req[0] == 0xFE && req[1] == 0x01 && req[2] == 0xFA && req[4] == 11 && req[6] == 'M';
    static const char *const F[6] = {"\xA7\x31", "61", "1.6.4", "Old MOTD", "3", "10"};
    uint8_t out[256];
    size_t o = 3;
    int chars = 0;
    for (int f = 0; f < 6; f++) {
        if (f) { out[o++] = 0; out[o++] = 0; chars++; }
        for (const unsigned char *p = (const unsigned char *)F[f]; *p; p++) { out[o++] = 0; out[o++] = *p; chars++; }
    }
    out[0] = 0xFF; out[1] = (uint8_t)(chars >> 8); out[2] = (uint8_t)chars;
    net_sock_send(c, out, o);
    net_sleep_ms(50);
    net_sock_close(c);
}

/* a second server that logs the client in and sends a chunk packet announcing more than 2 MiB of data */
/* mode 0: an oversized SPacketChunkData; 1: an id past the play state's; 2: an SPacketTimeUpdate four bytes short;
 * 3: one with a byte left over; 4: an SPacketChat whose string claims more than readString(32767) allows */
typedef struct { NetSocket listener; int port; int sent; int mode; } BadChunkServer;
static void bad_chunk_server_main(void *arg) {
    BadChunkServer *bs = arg;
    NetSocket s = net_sock_accept(bs->listener, 10000);
    if (s == NET_INVALID_SOCKET) return;
    NetConn c;
    net_conn_init(&c, s);
    int id;
    PRead body;
    if (srv_wait(&c, &id, &body, 5) == 1 && id == 0 && srv_wait(&c, &id, &body, 5) == 1 && id == LOGIN_C_START) {
        Buf b = {0};
        pw_string(&b, "4566e69f-c907-48ee-8d71-d7ba5aa00d20");
        pw_string(&b, "Tester");
        srv_send(&c, LOGIN_S_SUCCESS, &b);
        b = (Buf){0};
        pw_i32(&b, 43); pw_u8(&b, 1); pw_i32(&b, 0); pw_u8(&b, 2); pw_u8(&b, 20); pw_string(&b, "default"); pw_bool(&b, 0);
        srv_send(&c, SP_JOIN_GAME, &b);
        b = (Buf){0};
        if (bs->mode == 0) {
            pw_i32(&b, 0); pw_i32(&b, 0); pw_bool(&b, 1); pw_varint(&b, 1); pw_varint(&b, 0x200001);
            for (int i = 0; i < 16; i++) pw_u8(&b, 0);
            srv_send(&c, SP_CHUNK_DATA, &b);
        } else if (bs->mode == 1) {
            pw_u8(&b, 0);
            srv_send(&c, 0x50, &b);
        } else if (bs->mode == 2) {
            pw_i32(&b, 7);                                       /* half of the world age, no day time */
            srv_send(&c, SP_TIME_UPDATE, &b);
        } else if (bs->mode == 3) {
            pw_i64(&b, 100); pw_i64(&b, 200); pw_u8(&b, 9);
            srv_send(&c, SP_TIME_UPDATE, &b);
        } else {
            pw_varint(&b, 140000);
            pw_u8(&b, 'x');
            srv_send(&c, SP_CHAT, &b);
        }
        b = (Buf){0};
        pw_string(&b, "{\"text\":\"not reached\"}");
        srv_send(&c, SP_DISCONNECT, &b);
        bs->sent = 1;
        double end = net_time() + 3.0;
        while (net_time() < end && srv_wait(&c, &id, &body, 0.1) >= 0) {}
    }
    net_conn_close(&c);
}

static void fake_server_main(void *arg) {
    FakeServer *fs = arg;
    for (int conn = 0; conn < 2; conn++) {
        NetSocket s = net_sock_accept(fs->listener, 10000);
        if (s == NET_INVALID_SOCKET) { snprintf(fs->error, sizeof fs->error, "accept failed"); return; }
        NetConn c;
        net_conn_init(&c, s);
        int id;
        PRead body;
        if (srv_wait(&c, &id, &body, 5) == 1 && id == 0) {
            fs->protocol = pr_varint(&body);
            char host[256];
            pr_string(&body, host, sizeof host, 255);
            pr_u16(&body);
            fs->next_state = pr_varint(&body);
            if (fs->next_state == 1) serve_status(fs, &c);
            else if (fs->next_state == 2) serve_login(fs, &c);
        } else {
            snprintf(fs->error, sizeof fs->error, "no handshake");
        }
        net_sleep_ms(100);
        net_conn_close(&c);
    }
}

/* ---------------------------------------------------------------- client driver */
typedef struct {
    int worlds_created, worlds_destroyed, terrain_loaded, disconnected;
    char reason[512];
    /* snapshot taken while the world still exists (world_destroying hook) */
    int floor_stone, raw_block_ok, removed_ok, multi_ok, multi_air_ok, light_ok, sky_ok, biome_ok, chest_ok, height_ok;
    int remote, dim;
    double px, py, pz;
    float yaw, pitch;
    int creative, flying_allowed, held, hotbar_ok, helmet_ok, spawn_ok;
    int64_t world_time, total_time;
    int mob_found, mob_server_pos_ok, mob_sneaking, mob_invisible, mob_name_visible, mob_on_ground, mob_interp_left, unknown_mob_absent;
    float mob_health;
    double mob_x, mob_y, mob_z;
    char mob_name[32];
    /* server driven window, captured while window 3 is open */
    int win_id, win_slots, win_prop, win_slot0, win_slot1, win_mirror, win_type_ok, win_title_ok, win_screen_ok;
    int trade_count, trade_window, trade0_sell, trade1_buy2, trade1_disabled, trade1_max_uses;
    /* captured at disconnect (the session state is still intact in world_destroying) */
    int players, alice_ping, alice_mode, bob_mode, ghost_absent;
    char bob_display[64];
    int sidebar_rows, sidebar_top_value, below_name_ok, team_decorated_ok, dave_removed;
    char sidebar_title[64], below_name[64], bob_decorated[64];
    int completions, tab_header_ok, tab_footer_ok;
    char completion0[64];
    int camera_id, cooldown_ticks, passenger_ok, leash_ok, payloads_ignored, statistics;
    char adv_tab[128];
    int effects, attributes, vehicle_moves, books, speed_attr_ok, exploded_ok, fancy_score;
    double vehicle_x, vehicle_z;
    float vehicle_yaw, vehicle_pitch;
    int vehicle_empty, zombie_mount_ok;
    float health;
    int hurt_resist, max_hurt, food;
    int title_calls, title_last_fade_in, title_ok, book_bob;
    char title_seen[64], subtitle_seen[64], overlay_seen[64];
} ClientObs;

static ClientObs obs;
Nbt *tile_get(World *w, int x, int y, int z);

static void hook_world_created(Game *g, World *w) { obs.worlds_created++; }
static void hook_terrain_loaded(Game *g) { obs.terrain_loaded++; }
static void hook_display_title(Game *g, const char *title, const char *subtitle, int fade_in, int stay, int fade_out) {
    obs.title_calls++;
    if (title) snprintf(obs.title_seen, sizeof obs.title_seen, "%s", title);
    if (subtitle) snprintf(obs.subtitle_seen, sizeof obs.subtitle_seen, "%s", subtitle);
    if (!title && !subtitle) obs.title_last_fade_in = fade_in;
}
static void hook_overlay_message(Game *g, const char *text) { snprintf(obs.overlay_seen, sizeof obs.overlay_seen, "%s", text); }
static int ghost_calls, ghost_recipe = -1, stats_updates;
/* MC|DebugPath / MC|DebugNeighborsUpdate as DebugRendererPathfinding.addPath and DebugRendererNeighborsUpdate.addUpdate
 * receive them */
static int dbg_paths, dbg_path_entity, dbg_path_index, dbg_path_n, dbg_path_open, dbg_path_closed, dbg_path_x1, dbg_path_type1;
static float dbg_path_maxd, dbg_path_malus1;
static int dbg_updates, dbg_update_x, dbg_update_y, dbg_update_z;
static int64_t dbg_update_time;
static void hook_debug_path(Game *g, int entity, float maxd, const NetDebugPath *p) {
    (void)g;
    dbg_paths++;
    dbg_path_entity = entity; dbg_path_maxd = maxd; dbg_path_index = p->index; dbg_path_n = p->npts;
    dbg_path_open = p->nopen; dbg_path_closed = p->nclosed;
    if (p->npts > 1) { dbg_path_x1 = p->pts[1].x; dbg_path_type1 = p->pts[1].node_type; dbg_path_malus1 = p->pts[1].cost_malus; }
}
static void hook_debug_neighbor(Game *g, int64_t t, int x, int y, int z) {
    (void)g;
    dbg_updates++; dbg_update_time = t; dbg_update_x = x; dbg_update_y = y; dbg_update_z = z;
}
/* PathPoint's buffer form: x, y, z, distanceFromOrigin, cost, costMalus, visited, nodeType, distanceToTarget */
static void pw_path_point(Buf *b, int x, int y, int z, float malus, int type) {
    pw_i32(b, x); pw_i32(b, y); pw_i32(b, z);
    pw_f32(b, 1.0f); pw_f32(b, 2.0f); pw_f32(b, malus); pw_bool(b, 1); pw_i32(b, type); pw_f32(b, 3.0f);
}
static void hook_ghost(Game *g, int recipe) { (void)g; ghost_calls++; ghost_recipe = recipe; }
static void hook_stats_updated(Game *g) { (void)g; stats_updates++; }
static void hook_disconnected(Game *g, const char *reason) { obs.disconnected++; snprintf(obs.reason, sizeof obs.reason, "%s", reason); }
static void hook_world_destroying(Game *g, World *w) {
    obs.worlds_destroyed++;
    obs.remote = w->is_remote;
    obs.dim = w->dimension;
    obs.floor_stone = 1;
    for (int x = -16; x < 16; x++)
        for (int z = 0; z < 16; z++) {
            BState s = world_get_state(w, x, 63, z);
            int expect_air = x == -1 && z == 15;
            if (expect_air ? s != BS_AIR : BS_ID(s) != 1) obs.floor_stone = 0;
        }
    Chunk *c = world_get_chunk_if_loaded(w, 0, 0);
    obs.raw_block_ok = c && c->sections[3] && c->sections[3]->blocks[(0 << 8) | (2 << 4) | 1] == ((2 << 4) | 1);
    obs.removed_ok = c && c->sections[4] && world_get_state(w, 3, 65, 5) == BS_AIR;
    obs.multi_ok = BS_ID(world_get_state(w, -14, 70, 3)) == 1;
    obs.multi_air_ok = world_get_state(w, -1, 63, 15) == BS_AIR;
    obs.light_ok = world_get_light_for(w, LIGHT_BLOCK, 0, 48, 0) == 14 && world_get_light_for(w, LIGHT_BLOCK, 1, 48, 0) == 0;
    obs.sky_ok = world_get_light_for(w, LIGHT_SKY, 5, 60, 5) == 15;
    obs.biome_ok = c && c->biomes[17] == 4;
    obs.height_ok = world_get_height(w, 5, 5) == 64 && world_get_height(w, 7, 7) == 65;
    Nbt *t = tile_get(w, 7, 64, 7);
    obs.chest_ok = BS_ID(world_get_state(w, 7, 64, 7)) == 54 && t && !strcmp(nbt_string(t, "CustomName", ""), "Loot");
    Player *p = g->player;
    if (p) {
        obs.px = p->e.posX; obs.py = p->e.posY; obs.pz = p->e.posZ;
        obs.yaw = p->e.rotationYaw; obs.pitch = p->e.rotationPitch;
        obs.creative = p->is_creative;
        obs.flying_allowed = p->allow_flying;
        obs.held = p->current_item;
        obs.hotbar_ok = p->main[0].id == 1 && p->main[0].count == 64;
        obs.helmet_ok = p->armor[3].id == 310 && p->armor[3].damage == 7;
        obs.spawn_ok = p->has_spawn && p->spawn_x == 8 && p->spawn_y == 64 && p->spawn_z == 8;
    }
    obs.world_time = w->info.world_time;
    obs.total_time = w->info.total_time;
    Entity *m = world_entity_by_id(w, 1000);
    obs.mob_found = m && m->lv && m->type == &STUB_ZOMBIE;
    if (m) {
        /* the relative move only sets the interpolation target (serverPos); the client ticks walk there in 3 steps */
        obs.mob_server_pos_ok = m->server_pos_x == 22528 && m->server_pos_y == 262144 && m->server_pos_z == 16384;
        for (int i = 0; i < 3; i++) entity_net_tick_remote(w);
        obs.mob_health = m->health;
        obs.mob_x = m->posX; obs.mob_y = m->posY; obs.mob_z = m->posZ;
        obs.mob_sneaking = m->sneaking;
        obs.mob_invisible = m->invisible;
        obs.mob_name_visible = m->custom_name_visible;
        obs.mob_on_ground = m->onGround;
        obs.mob_interp_left = m->interp_steps;
        snprintf(obs.mob_name, sizeof obs.mob_name, "%s", m->custom_name ? m->custom_name : "");
    }
    obs.unknown_mob_absent = world_entity_by_id(w, 1001) == NULL;
    Entity *rider = world_entity_by_id(w, 1002);
    obs.passenger_ok = rider && rider->riding == m && m && m->passenger_count == 1 && m->passengers[0] == rider;
    obs.leash_ok = stub_leash_leashed && stub_leash_holder == 1000;

    /* player list */
    obs.players = g_net.player_count;
    for (int i = 0; i < g_net.player_count; i++) {
        NetPlayerInfo *pi = &g_net.players[i];
        if (!strcmp(pi->name, "Alice")) { obs.alice_ping = pi->ping; obs.alice_mode = pi->game_mode; }
        if (!strcmp(pi->name, "Bob")) { obs.bob_mode = pi->game_mode; snprintf(obs.bob_display, sizeof obs.bob_display, "%s", pi->display); }
        if (!strcmp(pi->name, "Ghost")) obs.ghost_absent = -1;
    }
    obs.ghost_absent = obs.ghost_absent == 0;
    obs.tab_header_ok = !strcmp(g_net.tab_header, "Header\xC2\xA7r");
    obs.tab_footer_ok = !strcmp(g_net.tab_footer, "Footer\xC2\xA7r");

    /* scoreboard */
    const NetObjective *sidebar = net_display_objective(1);
    if (sidebar) snprintf(obs.sidebar_title, sizeof obs.sidebar_title, "%s", sidebar->display);
    const NetScore *rows[15];
    obs.sidebar_rows = net_sidebar_rows(rows, 15);
    if (obs.sidebar_rows > 0) obs.sidebar_top_value = rows[obs.sidebar_rows - 1]->value;
    obs.below_name_ok = net_below_name_text("Bob", obs.below_name, sizeof obs.below_name);
    net_team_decorate("Bob", obs.bob_decorated, sizeof obs.bob_decorated);
    obs.team_decorated_ok = !strcmp(obs.bob_decorated, "\xC2\xA7" "c[Bob]");
    obs.dave_removed = net_team_of("Dave") == NULL && net_team_of("Bob") != NULL;

    /* tab completion, cooldown, camera, payload counters */
    obs.completions = g_net.completion_count;
    if (g_net.completion_count > 0) snprintf(obs.completion0, sizeof obs.completion0, "%s", g_net.completions[0]);
    obs.camera_id = g_net.camera_entity_id;
    for (int i = 0; i < 16; i++) if (g_net.cooldowns[i].item == 261) obs.cooldown_ticks = g_net.cooldowns[i].ticks;
    obs.payloads_ignored = g_net.payloads_ignored;
    obs.statistics = g_net.statistics_received;
    snprintf(obs.adv_tab, sizeof obs.adv_tab, "%s", g_net.selected_advancement_tab);

    /* potion effects, attributes, vehicle, book, explosion, long score holders */
    obs.effects = g_net.effects_received;
    obs.attributes = g_net.attributes_received;
    obs.vehicle_moves = g_net.vehicle_moves;
    obs.books = g_net.books_opened;
    if (p && p->e.lv) {
        const Attr *a = &p->e.lv->attr[ATTR_MOVEMENT_SPEED];
        obs.speed_attr_ok = a->registered && a->base == 0.1 && a->mod_count == 1 && a->mods[0].op == 2 &&
                            a->mods[0].uuid_most == 0x662A6B8DDA3E4C1CLL && a->mods[0].uuid_least == (int64_t)0x881396EA6097278DULL &&
                            a->mods[0].amount == 0.30000001192092896;
    }
    Entity *zmount = world_entity_by_id(w, 1005);
    obs.zombie_mount_ok = zmount && zmount->posX == 4.5 && zmount->posZ == 4.5 && zmount->passenger_count == 0;
    Entity *veh = world_entity_by_id(w, 1003);
    if (veh) {
        obs.vehicle_x = veh->posX; obs.vehicle_z = veh->posZ;
        obs.vehicle_yaw = veh->rotationYaw; obs.vehicle_pitch = veh->rotationPitch;
        obs.vehicle_empty = veh->passenger_count == 0 && p && p->e.riding == NULL;
    }
    obs.exploded_ok = world_get_state(w, 2, 66, 2) == BS_AIR;
    if (p) { obs.health = p->e.health; obs.hurt_resist = p->e.hurtResistantTime; obs.max_hurt = p->e.maxHurtTime;
             obs.food = p->food.food_level; }
    if (p) obs.book_bob = p->main[4].id == 387 ? p->main[4].animations_to_go : -1;
    obs.title_ok = !strcmp(g_net.title, "Hello\xC2\xA7r") && !strcmp(g_net.subtitle, "sub\xC2\xA7r") && g_net.title_ticks == 0 &&
                   g_net.title_fade_in == 0 && g_net.title_stay == 0 && g_net.title_fade_out == 0;
    net_score_value("\xC2\xA7" "a" "\xC2\xA7" "lTop Killer of the Week!!!!!!!!!!!!!!", "hp", &obs.fancy_score);
}

static const char *test_translate(const char *key) {
    if (!strcmp(key, "chat.type.text")) return "<%s> %s";
    return key;
}

/* NetworkSystem.addLocalEndpoint, for the local-client check at the end: hands the client the other end of a
 * NetPipe whose server end the test already holds. */
static NetPipe *g_local_pipe;
static int local_endpoint_stub(NetConn *client, char *err, size_t errlen) {
    if (!g_local_pipe) { snprintf(err, errlen, "no pipe"); return -1; }
    net_conn_init_pipe(client, g_local_pipe, 1);
    g_local_pipe = NULL;
    return 0;
}

void test_net_loopback(int *fails_io, int *checks_io) {
    fails = *fails_io;
    checks = *checks_io;
    blocks_init();
    net_translate = test_translate;
    FakeServer fs;
    memset(&fs, 0, sizeof fs);
    fs.listener = net_sock_listen(&fs.port);
    CHECK(fs.listener != NET_INVALID_SOCKET && fs.port > 0);
    if (fs.listener == NET_INVALID_SOCKET) return;
    printf("fake server on 127.0.0.1:%d\n", fs.port);
    NetThread *th = net_thread_start(fake_server_main, &fs);
    CHECK(th != NULL);

    /* 1. server list ping (status protocol) */
    NetServerStatus st;
    CHECK(net_status_ping("127.0.0.1", fs.port, 5000, &st));
    CHECK(fs.status_served && fs.next_state == 1 && fs.protocol == 340);
    CHECK_STR(st.motd, "A \xC2\xA7r\xC2\xA7" "6Fake\xC2\xA7r Server\xC2\xA7r");
    CHECK_STR(st.version_name, "1.12.2");
    CHECK(st.protocol == 340 && st.online == 2 && st.max == 20);
    CHECK_STR(st.player_sample, "Alice\nBob");
    CHECK(st.favicon_png && st.favicon_len == 8 && !memcmp(st.favicon_png, "\x89PNG\r\n\x1a\n", 8));
    CHECK(st.ping_ms >= 0 && st.ping_ms < 5000);
    net_status_free(&st);
    {   /* 1b. the compatibility ping of a pre-1.7 server */
        LegacyServer ls;
        memset(&ls, 0, sizeof ls);
        ls.listener = net_sock_listen(&ls.port);
        NetThread *lt = ls.listener != NET_INVALID_SOCKET ? net_thread_start(legacy_server_main, &ls) : NULL;
        CHECK(lt != NULL);
        if (lt) {
            CHECK(net_status_ping("127.0.0.1", ls.port, 3000, &st));
            net_thread_join(lt);
            CHECK(ls.got_fe01fa && !strcmp(ls.host, "127.0.0.1") && ls.host_port == ls.port);
            CHECK(st.legacy && st.protocol == -1 && st.online == 3 && st.max == 10 && st.ping_ms == -1);
            CHECK_STR(st.version_name, "1.6.4");
            CHECK_STR(st.motd, "Old MOTD");
            net_status_free(&st);
        }
        net_sock_close(ls.listener);
    }

    /* 2. login (encryption + compression), play, get kicked */
    Game *g = &g_game;
    memset(g, 0, sizeof *g);
    g_options.render_distance = 8;
    snprintf(g_options.lang, sizeof g_options.lang, "en_us");
    memset(&g_net_hooks, 0, sizeof g_net_hooks);
    g_net_hooks.world_created = hook_world_created;
    g_net_hooks.advancement_toast = stub_adv_toast_hook;
    g_net_hooks.world_destroying = hook_world_destroying;
    g_net_hooks.terrain_loaded = hook_terrain_loaded;
    g_net_hooks.display_title = hook_display_title;
    g_net_hooks.overlay_message = hook_overlay_message;
    g_net_hooks.disconnected = hook_disconnected;
    g_net_hooks.place_ghost_recipe = hook_ghost;
    g_net_hooks.stats_updated = hook_stats_updated;
    g_net_hooks.debug_path = hook_debug_path;
    g_net_hooks.debug_neighbor_update = hook_debug_neighbor;
    CHECK(net_client_start(g, "127.0.0.1", fs.port, "Tester"));
    CHECK(net_active());
    int sent_chat = 0, ready_ticks = 0, sent_window_actions = 0;
    double end = net_time() + 15.0;
    while (net_time() < end && !obs.disconnected) {
        net_tick(g);
        if (net_player_ready()) {
            ready_ticks++;
            if (!sent_chat) {
                net_send_chat("hello from SlopCraft");
                net_send_dig(DIG_START, 3, 63, 5, 1);
                sent_chat = 1;
            }
        }
        /* the server driven container: observe the synchronised state, then act on it like the GUI would */
        if (!sent_window_actions && g_net.window_id == 3 && g_net.trade_count > 0) {
            obs.win_id = g_net.window_id;
            obs.win_slots = g_net.window_slot_count;
            obs.win_prop = g_net.window_props[2];
            obs.win_type_ok = !strcmp(g_net.window_type, "minecraft:chest");
            obs.win_title_ok = !strcmp(g_net.window_title, "Chest\xC2\xA7r");
            ItemStack *s0 = net_window_slot(3, 0), *s1 = net_window_slot(3, 1);
            obs.win_slot0 = s0 ? s0->count : -1;
            obs.win_slot1 = s1 ? s1->count : -1;
            obs.win_mirror = g->player->main[12].id == 1 && g->player->main[12].count == 3;
            obs.trade_count = g_net.trade_count;
            obs.trade_window = g_net.trade_window;
            obs.trade0_sell = g_net.trades[0].sell.id;
            obs.trade1_buy2 = g_net.trades[1].buy2.id;
            obs.trade1_disabled = g_net.trades[1].disabled;
            obs.trade1_max_uses = g_net.trades[1].max_uses;
            ItemStack clicked = stack_make(1, 5, 0);
            net_send_click_window(3, 0, 0, CLICK_PICKUP, net_next_action_number(), &clicked);
            net_send_enchant_item(3, 1);
            net_send_trade_select(1);
            net_send_item_name("Sharp Sword");
            net_send_beacon(1, 10);
            { ItemStack book = stack_make(386, 1, 0); net_send_book_edit(&book); }
            net_send_tab_complete("/gamem", 1, 0, 0, 0, 0);
            net_send_entity_action_aux(EA_START_RIDING_JUMP, 73);   /* horse jump at 73 % */
            net_send_entity_action(EA_OPEN_INVENTORY);
            net_send_entity_action(EA_START_FALL_FLYING);
            net_send_close_window(3);
            net_send_seen_advancements("minecraft:story/root");
            net_send_recipe_settings(1, 0);
            net_send_place_recipe(3, 17, 1);
            g->player->current_item = 6;                              /* syncCurrentPlayItem before the use */
            net_send_use_item(0);
            g->player->current_item = 4;                              /* and back */
            net_sync_held_item();
            net_send_steer_boat(1, 0);                                /* EntityBoat.onUpdate while steering */
            net_send_use_entity(1000, 2, 1, 0.25f, 1.5f, -0.25f);     /* INTERACT_AT (armour stands) */
            net_send_client_status(1);                                /* GuiStats: REQUEST_STATS */
            net_send_recipe_shown(20);                                /* removeRecipeHighlight */
            net_send_pick_item(12);                                   /* middle click, stack above the hotbar */
            { ItemStack st = stack_make(1, 64, 0); net_send_creative_slot(36, &st); }
            sent_window_actions = 1;
        }
        net_sleep_ms(5);
    }
    net_thread_join(th);
    net_sock_close(fs.listener);
    if (fs.error[0]) printf("fake server error: %s\n", fs.error);
    CHECK(!fs.error[0]);
    CHECK(fs.protocol == 340 && fs.next_state == 2);
    CHECK_STR(fs.client_name, "Tester");
    CHECK(fs.encryption_ok && fs.login_ok);
    CHECK(fs.got_settings && fs.got_brand);
    CHECK(fs.got_teleport_confirm && fs.teleport_id == 77);
    CHECK(fs.got_pos_rot && fabs(fs.pos_x - 8.5) < 1e-9 && fabs(fs.pos_y - 64.0) < 1e-9 && fabs(fs.pos_z - 8.5) < 1e-9);
    CHECK(fs.yaw == 90.0f && fs.pitch == 10.0f);
    CHECK(fs.got_keepalive && fs.keepalive_match);
    CHECK(fs.got_chat);
    CHECK_STR(fs.client_chat, "hello from SlopCraft");
    CHECK(fs.got_dig);
    CHECK(fs.got_held_item && fs.held_slot == 4);   /* the server moved the hotbar selection; the client re-syncs */
    CHECK(obs.worlds_created == 1 && obs.worlds_destroyed == 1 && obs.terrain_loaded == 1);
    CHECK(obs.disconnected == 1);
    CHECK_STR(obs.reason, "\xC2\xA7" "eBye!\xC2\xA7r");
    CHECK(obs.remote == 1 && obs.dim == 0);
    CHECK(obs.floor_stone);
    CHECK(obs.raw_block_ok);
    CHECK(obs.removed_ok);
    CHECK(obs.multi_ok && obs.multi_air_ok);
    CHECK(obs.light_ok && obs.sky_ok && obs.biome_ok);
    CHECK(obs.height_ok);
    CHECK(obs.chest_ok);
    CHECK(fabs(obs.px - 8.5) < 1e-9 && fabs(obs.py - 64.0) < 1e-9 && fabs(obs.pz - 8.5) < 1e-9);
    CHECK(obs.yaw == 90.0f && obs.pitch == 10.0f);
    CHECK(obs.creative && obs.flying_allowed && obs.held == 4);
    CHECK(obs.hotbar_ok && obs.helmet_ok && obs.spawn_ok);
    CHECK(obs.world_time == 6000 && obs.total_time == 123456);
    CHECK(chat_lines == 1);
    CHECK_STR(chat_log[0], "<\xC2\xA7r\xC2\xA7" "cServer\xC2\xA7r> \xC2\xA7rWelcome!\xC2\xA7r");
    CHECK(sounds_played >= 1);
    CHECK(anvil_sound_ok);
    CHECK(ready_ticks > 0);
    /* entity sync: spawn mob + metadata + relative move (interpolated over 3 client ticks) */
    CHECK(obs.mob_found);
    CHECK(obs.mob_health == 12.5f);
    CHECK_STR(obs.mob_name, "Bob");
    CHECK(obs.mob_sneaking && obs.mob_invisible && obs.mob_name_visible && obs.mob_on_ground);
    CHECK(fabs(obs.mob_x - 5.5) < 1e-6 && fabs(obs.mob_y - 64.0) < 1e-6 && fabs(obs.mob_z - 4.0) < 1e-6);
    CHECK(obs.mob_server_pos_ok && obs.mob_interp_left == 0);
    CHECK(obs.unknown_mob_absent);
    CHECK(stub_equipment_set == 267);
    CHECK(stub_entities_freed >= 1);   /* freed with the world */

    /* ---- server driven container: open window, window items, set slot, property, click, transaction ---- */
    CHECK(obs.win_id == 3 && obs.win_slots == 27);
    CHECK(obs.win_type_ok && obs.win_title_ok);
    CHECK(obs.win_slot0 == 5 && obs.win_slot1 == 12);   /* SPacketSetSlot overrode slot 0 of SPacketWindowItems */
    CHECK(obs.win_mirror);                               /* window slot 30 mirrored into the player inventory */
    CHECK(obs.win_prop == 111);
    CHECK(fs.got_click && fs.click_window == 3 && fs.click_slot == 0 && fs.click_button == 0);
    CHECK(fs.click_mode == CLICK_PICKUP && fs.click_action == 1 && fs.click_item == 1);
    CHECK(fs.got_confirm && fs.confirm_window == 3 && fs.confirm_action == 99 && fs.confirm_accepted == 1);
    CHECK(fs.got_close && fs.close_window == 3);
    CHECK(fs.got_enchant && fs.enchant_window == 3 && fs.enchant_button == 1);

    /* ---- custom payloads ---- */
    CHECK(obs.trade_count == 2 && obs.trade_window == 3);
    CHECK(obs.trade0_sell == 264 && obs.trade1_buy2 == 339);
    CHECK(obs.trade1_disabled == 1 && obs.trade1_max_uses == 7);
    CHECK(obs.payloads_ignored == 1);                    /* the unknown "SomeMod|Hello" channel */
    CHECK(fs.got_trsel && fs.trsel_index == 1);
    CHECK(fs.got_itemname);
    CHECK_STR(fs.itemname, "Sharp Sword");
    CHECK(fs.got_beacon && fs.beacon_primary == 1 && fs.beacon_secondary == 10);
    CHECK(fs.got_bedit && fs.bedit_item == 386);

    /* ---- player list ---- */
    CHECK(obs.players == 2 && obs.ghost_absent);
    CHECK(obs.alice_ping == 7 && obs.alice_mode == 2);
    CHECK(obs.bob_mode == 1);
    CHECK_STR(obs.bob_display, "\xC2\xA7" "aBobby\xC2\xA7r");
    CHECK(obs.tab_header_ok && obs.tab_footer_ok);

    /* ---- scoreboard ---- */
    CHECK_STR(obs.sidebar_title, "Kills");
    CHECK(obs.sidebar_rows == 2);                        /* Carol was removed again */
    CHECK(obs.sidebar_top_value == 9);                   /* sorted ascending: Bob (9) last */
    CHECK(obs.below_name_ok);
    CHECK_STR(obs.below_name, "17 HP");
    CHECK(obs.team_decorated_ok);
    CHECK_STR(obs.bob_decorated, "\xC2\xA7" "c[Bob]");
    CHECK(obs.dave_removed);

    /* ---- tab completion, statistics, advancements, maps, riding, cooldowns, camera ---- */
    CHECK(fs.got_tab_complete && fs.tab_assume_command == 1);
    {   /* START_RIDING_JUMP (aux = boost), OPEN_INVENTORY, START_FALL_FLYING in order, with the player's entity id */
        int k = -1;
        for (int i = 0; i + 2 < fs.action_count; i++)
            if (fs.actions[i] == EA_START_RIDING_JUMP && fs.action_aux[i] == 73 && fs.actions[i + 1] == EA_OPEN_INVENTORY &&
                fs.action_aux[i + 1] == 0 && fs.actions[i + 2] == EA_START_FALL_FLYING) k = i;
        CHECK(k >= 0 && fs.action_entity[k] == fs.action_entity[k + 2] && fs.action_entity[k] != 0);
        CHECK(EA_START_RIDING_JUMP == 5 && EA_STOP_RIDING_JUMP == 6 && EA_OPEN_INVENTORY == 7 && EA_START_FALL_FLYING == 8);
    }
    CHECK_STR(fs.tab_text, "/gamem");
    CHECK(obs.completions == 2);
    CHECK_STR(obs.completion0, "/gamemode");
    CHECK(obs.statistics == 2 && stub_stat_count == 2);
    CHECK_STR(stub_last_stat, "stat.mineBlock.minecraft.stone");
    CHECK(stub_last_stat_value == 7);
    /* ClientAdvancementManager.read: the first sync starts over, the definition is loaded with its DisplayInfo, and
     * the progress replaces the advancement's (the date as unix seconds); no toast on a first sync */
    CHECK(stub_adv_resets == 0 && stub_adv_begins == 1);           /* [adv] the client's own list starts over */
    CHECK(stub_adv_defined == 1);
    CHECK_STR(stub_adv_defined_id, "minecraft:story/root");
    CHECK_STR(stub_adv_defined_bg, "minecraft:textures/gui/advancements/backgrounds/stone.png");
    CHECK(stub_adv_defined_flags == 3);
    CHECK(stub_adv_progress_calls == 1 && stub_adv_progress_time == 1505000000LL);
    CHECK(stub_adv_toasts == 0);                         /* the first sync never shows a toast */
    CHECK_STR(stub_adv_progress_name, "crafting_table");
    CHECK_STR(obs.adv_tab, "minecraft:story/root");
    CHECK(stub_map_id == 7 && stub_map_scale == 2 && stub_map_deco == 1);
    CHECK(stub_map_columns == 2 && stub_map_rows == 2 && stub_map_first == 8);
    CHECK(obs.passenger_ok);
    CHECK(obs.leash_ok);
    CHECK(obs.cooldown_ticks == 40 && obs.camera_id == 1000);
    CHECK(stub_cooldown_item == 261 && stub_cooldown_ticks == 40);   /* applied to the player's CooldownTracker */

    /* ---- potion effects / attributes / vehicles / MC|BOpen / explosion / server wide effects ---- */
    CHECK(obs.effects == 2 && stub_potion_adds == 2);                /* the unknown entity 5555 was skipped */
    CHECK(stub_potion_entity == 1000 && stub_potion_id == 14 && stub_potion_amp == -1 && stub_potion_duration == 32767);
    CHECK(stub_potion_ambient == 1 && stub_potion_particles == 0);
    CHECK(stub_potion_removed_entity == 1000 && stub_potion_removed_id == 14);
    CHECK(obs.attributes == 1 && obs.speed_attr_ok);                 /* "mod.customThing" is consumed, not applied */
    CHECK(obs.vehicle_moves == 1 && fs.got_vehicle_move >= 1);       /* the move sent before mounting was ignored */
    CHECK(fs.vehicle_x == 10.25 && fs.vehicle_y == 65.0 && fs.vehicle_z == -3.5 && fs.vehicle_yaw == 90.0f);
    CHECK(obs.vehicle_x == 10.25 && obs.vehicle_z == -3.5 && obs.vehicle_yaw == 90.0f && obs.vehicle_pitch == 90.0f);
    CHECK(obs.vehicle_empty);
    CHECK(obs.zombie_mount_ok);                                       /* a zombie mount is not steered: move ignored */
    CHECK(obs.health == 15.5f && obs.max_hurt == 10 && obs.food == 18);   /* setPlayerSPHealth */
    CHECK(obs.books == 1);
    CHECK(obs.book_bob == 5);                                        /* SetSlot into an empty hotbar slot bobs */
    CHECK(g_net.reduced_debug == 1);                                 /* entity status 22 */
    CHECK(stub_use_finished == 1);                                   /* 9: onItemUseFinish */
    CHECK(g_net.permission_level == 2);                              /* 26: op level 2 */
    CHECK_STR(stub_last_entity_sound, "entity.player.hurt_on_fire"); /* 37 on the local player */
    CHECK(fs.got_seen_adv && !strcmp(fs.seen_tab, "minecraft:story/root"));
    CHECK(fs.got_recipe_settings && fs.recipe_gui_open == 1 && fs.recipe_filter == 0);
    CHECK(fs.got_place_recipe && fs.place_window == 3 && fs.place_recipe == 17 && fs.place_all == 1);
    CHECK(fs.got_steer && fs.steer_left == 1 && fs.steer_right == 0);
    CHECK(fs.got_interact_at && fs.interact_at_entity == 1000 && fs.interact_at_hand == 1 && fs.interact_at_x == 0.25f &&
          fs.interact_at_y == 1.5f && fs.interact_at_z == -0.25f);
    CHECK(fs.got_request_stats && fs.got_recipe_shown && fs.recipe_shown_id == 20);
    CHECK(fs.got_pick_item && fs.pick_item_slot == 12);
    CHECK(fs.got_creative && fs.creative_slot == 36 && fs.creative_item == 1 && fs.creative_count == 64);
    CHECK(fs.use_item_seq > 0 && fs.held_before_use == 6);           /* CPacketHeldItemChange first */
    /* SPacketRecipeBook reached the recipe book; SPacketPlaceGhostRecipe only for the open window (0 here) */
    CHECK(stub_book_clears == 1);                                    /* new RecipeBookClient on join */
    CHECK(stub_book_state == 0 && stub_book_gui == 1 && stub_book_filter == 0 && stub_book_n == 2 &&
          stub_book_ids[0] == 11 && stub_book_ids[1] == 20 && stub_book_m == 1 && stub_book_shown[0] == 20);
    CHECK(stub_book_rw == 0);                                        /* [adv] a first advancement sync leaves it be */
    CHECK(ghost_calls == 1 && ghost_recipe == 14 && g_net.ghost_recipes == 2);
    CHECK(stats_updates == 1);                                       /* IProgressMeter.onStatsUpdated */
    CHECK(dbg_paths == 1 && dbg_path_entity == 42 && dbg_path_maxd == 0.4f && dbg_path_index == 1 && dbg_path_n == 2 &&
          dbg_path_open == 1 && dbg_path_closed == 0 && dbg_path_x1 == 2 && dbg_path_type1 == 6 && dbg_path_malus1 == 8.0f);
    CHECK(dbg_updates == 0);
    CHECK(obs.exploded_ok);
    CHECK(wither_sound_ok);
    CHECK(obs.fancy_score == 3);
    CHECK(obs.title_ok);                                             /* CLEAR zeroed the times, kept the text */
    CHECK(obs.title_calls == 4 && obs.title_last_fade_in == 0);
    CHECK_STR(obs.title_seen, "Hello\xC2\xA7r");
    CHECK_STR(obs.subtitle_seen, "sub\xC2\xA7r");
    CHECK_STR(obs.overlay_seen, "bar\xC2\xA7r");

    /* ---- sidebar selection and ordering (GuiIngame.renderScoreboard), on a hand-made scoreboard ---- */
    net_mirror_clear();
    *net_mirror_new_objective() = (NetObjective){1, "main", "Main", 0};
    *net_mirror_new_objective() = (NetObjective){1, "blue", "Blue", 0};
    snprintf(g_net.display_slot[1], sizeof g_net.display_slot[1], "main");
    snprintf(g_net.display_slot[3 + 9], sizeof g_net.display_slot[0], "blue");   /* sidebar.team.blue (colour 9) */
    for (int i = 0; i < 18; i++) {                          /* 17 visible holders + one "#hidden", values 0..17 */
        NetScore *s = net_mirror_new_score();
        snprintf(s->objective, sizeof s->objective, "main");
        if (i == 0) snprintf(s->entry, sizeof s->entry, "#hidden");
        else snprintf(s->entry, sizeof s->entry, "p%02d", i);
        s->value = i;
    }
    *net_mirror_new_score() = (NetScore){1, "apple", "main", 17};   /* ties with p17: reverse case-insensitive order */
    *net_mirror_new_score() = (NetScore){1, "Zed", "main", 17};
    const NetScore *rows[15];
    int nrows = net_sidebar_rows(rows, 15);
    /* sorted: #hidden(0) p01..p16, then the 17s as Zed, p17, apple; 19 visible, skip = 20 - 15 = 5 (unfiltered size) */
    CHECK(nrows == 14);
    CHECK(nrows == 14 && !strcmp(rows[0]->entry, "p06") && !strcmp(rows[11]->entry, "Zed") &&
          !strcmp(rows[12]->entry, "p17") && !strcmp(rows[13]->entry, "apple"));
    snprintf(g_net.username, sizeof g_net.username, "Tester");
    NetTeam *bt = net_mirror_new_team();
    snprintf(bt->name, sizeof bt->name, "b");
    bt->color = 9;
    net_mirror_team_add_member(bt, "Tester");
    CHECK(net_sidebar_objective() == &g_net.objectives[1]);
    bt->color = 21;                                          /* no colour: the plain sidebar */
    CHECK(net_sidebar_objective() == &g_net.objectives[0]);

    /* explosion: EXPLOSION_HUGE + (EXPLOSION_NORMAL, SMOKE_NORMAL) per block; the critical hit emitter: <= 3 x 16 */
    CHECK(particles_by_type[PT_EXPLOSION_HUGE] == 1 && particles_by_type[PT_EXPLOSION_NORMAL] == 2 && particles_by_type[PT_SMOKE_NORMAL] == 2);
    CHECK(particles_by_type[PT_CRIT] > 0 && particles_by_type[PT_CRIT] <= 48);
    CHECK(particles_by_type[PT_ITEM_CRACK] == 1 && last_item_crack_param == (373 | 8197 << 16));
    CHECK(!net_active() && g->world == NULL && g->player == NULL);
    printf("loopback: %d ready ticks, %d sounds, %d events, %d particles, kick reason \"%s\"\n", ready_ticks, sounds_played, events_played, particles_spawned, obs.reason);

    /* 3. an oversized SPacketChunkData disconnects like vanilla's decoder exception, before the next packet; and so
     * do the decoder's own checks - an unknown id (on the network thread), a packet too short for its fields, one
     * with bytes left over, a string longer than readString allows - each with the text vanilla's shows */
    static const char *const DECODER_REASONS[5] = {
        "Internal Exception: io.netty.handler.codec.DecoderException: java.lang.RuntimeException: "
        "Chunk Packet trying to allocate too much memory on read.",
        "Internal Exception: io.netty.handler.codec.DecoderException: java.io.IOException: Bad packet id 80",
        "Internal Exception: io.netty.handler.codec.DecoderException: java.lang.IndexOutOfBoundsException: readerIndex(1) "
        "+ length(8) exceeds writerIndex(5): PooledUnsafeDirectByteBuf(ridx: 1, widx: 5, cap: 5)",
        "Internal Exception: io.netty.handler.codec.DecoderException: java.io.IOException: Packet 0/71 (SPacketTimeUpdate) "
        "was larger than I expected, found 1 bytes extra whilst reading packet 71",
        "Internal Exception: io.netty.handler.codec.DecoderException: The received encoded string buffer length is longer "
        "than maximum allowed (140000 > 131068)"};
    for (int mode = 0; mode < 5; mode++) {
        BadChunkServer bs;
        memset(&bs, 0, sizeof bs);
        bs.mode = mode;
        bs.listener = net_sock_listen(&bs.port);
        NetThread *bt = bs.listener != NET_INVALID_SOCKET ? net_thread_start(bad_chunk_server_main, &bs) : NULL;
        CHECK(bt != NULL);
        memset(g, 0, sizeof *g);
        obs.disconnected = 0;
        obs.reason[0] = 0;
        CHECK(net_client_start(g, "127.0.0.1", bs.port, "Tester"));
        double bend = net_time() + 10.0;
        while (net_time() < bend && !obs.disconnected) { net_tick(g); net_sleep_ms(5); }
        if (bt) net_thread_join(bt);
        CHECK(bs.sent && obs.disconnected == 1);
        CHECK_STR(obs.reason, DECODER_REASONS[mode]);
        CHECK(!net_active() && g->world == NULL);
        net_sock_close(bs.listener);
    }

    /* 12. NetworkManager.isLocalChannel survives SPacketJoinGame.
     * Single player joins the integrated server over a NetPipe, and net_is_local() is what tells that apart from a
     * real server: the pause menu's "Save and Quit to Title" (which stops the server and saves the world, instead
     * of disconnecting and showing the server list), whether "Open to LAN" is offered at all, and
     * Minecraft.isGamePaused all hang off it. A Join Game packet arrives on that pipe at login and again on every
     * respawn and dimension change, so resetting the flag with the rest of the session state made it false for the
     * whole of single player. */
    {
        CHECK(!net_active() && !net_is_local());
        NetPipe *pipe = net_pipe_new();
        CHECK(pipe != NULL);
        NetConn srv;
        net_conn_init_pipe(&srv, pipe, 0);      /* the test holds the server end */
        g_local_pipe = pipe;                    /* the client takes the other when it asks for an endpoint */
        net_local_endpoint = local_endpoint_stub;
        memset(g, 0, sizeof *g);
        CHECK(net_client_start_local(g, "Tester"));
        CHECK(net_is_local());              /* before anything has been received */
        Buf b = (Buf){0};
        pw_string(&b, "4566e69f-c907-48ee-8d71-d7ba5aa00d20");
        pw_string(&b, "Tester");
        srv_send(&srv, LOGIN_S_SUCCESS, &b);
        b = (Buf){0};
        pw_i32(&b, 7); pw_u8(&b, 1); pw_i32(&b, 0); pw_u8(&b, 2); pw_u8(&b, 20); pw_string(&b, "default"); pw_bool(&b, 0);
        srv_send(&srv, SP_JOIN_GAME, &b);
        double jend = net_time() + 3.0;
        while (net_time() < jend && !g->world) { net_tick(g); net_sleep_ms(2); }
        CHECK(g->world != NULL);
        CHECK(net_is_local());              /* the Join Game packet must not have cleared it */
        /* a second Join Game, as a dimension change sends */
        b = (Buf){0};
        pw_i32(&b, 7); pw_u8(&b, 1); pw_i32(&b, -1); pw_u8(&b, 2); pw_u8(&b, 20); pw_string(&b, "default"); pw_bool(&b, 0);
        srv_send(&srv, SP_JOIN_GAME, &b);
        for (int i = 0; i < 60; i++) { net_tick(g); net_sleep_ms(2); }
        CHECK(net_is_local());
        net_disconnect(g, NULL);
        CHECK(!net_is_local());             /* and the session ending clears it */
        net_conn_close(&srv);
        net_local_endpoint = NULL;
    }
    *fails_io = fails;
    *checks_io = checks;
}
#endif

int main(void) {
    test_packet_ids();
    test_nbt_formats();
    test_varint();
    test_codecs();
    test_compression();
    test_crypto();
    test_block_states();
    test_block_states_simd();
    test_text();
    test_chat_components();
    test_hashmap_tree_order();
    test_dns();
    test_socket_reader();
    printf("unit tests: %d checks, %d failures\n", checks, fails);
#ifndef NET_TEST_UNIT_ONLY
    test_net_loopback(&fails, &checks);
    printf("total: %d checks, %d failures\n", checks, fails);
#endif
    printf("%s\n", fails ? "TEST_NET FAILED" : "TEST_NET PASSED");
    return fails ? 1 : 0;
}
