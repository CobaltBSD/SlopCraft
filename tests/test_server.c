/* test_server.c - checks the server's NetworkSystem against a real socket: the listening socket accepts, and the
 * handshake (NetHandlerHandshakeTCP) + status (NetHandlerStatusServer) exchange a vanilla client performs before
 * joining produces the ServerStatusResponse JSON and echoes the ping.  Also covers the offline UUID
 * (UUID.nameUUIDFromBytes("OfflinePlayer:" + name)), MD5 and the JSON text component helpers.
 *
 * Build + run from the project root (Git Bash):
 *   export PATH="$PWD/tools/llvm-mingw-20260908-ucrt-x86_64/bin:$PATH"
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc tests/test_server.c src/server_net.c \
 *     src/net_protocol.c src/net_socket.c src/net_dns.c src/net_crypto.c src/util.c src/json.c src/nbt.c \
 *     src/compress.c -o build/test_server.exe -lws2_32 && ./build/test_server.exe
 */
#include "../src/server.h"
#include "../src/util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c, what) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s  %s\n", __FILE__, __LINE__, #c, what); fails++; } } while (0)

/* the server is polled by hand here; a real run does it once per tick from server_tick_pre */
static void pump(int times) {
    for (int i = 0; i < times; i++) server_network_tick();
}

/* reads one framed packet from a blocking client socket (no compression during status) */
static int client_recv(NetSocket s, Buf *frame) {
    uint8_t tmp[4096];
    Buf in = {0};
    for (int spin = 0; spin < 400; spin++) {
        int n = net_sock_recv(s, tmp, sizeof tmp);
        if (n > 0) {
            pw_bytes(&in, tmp, (size_t)n);
            char err[128];
            int used = net_unframe_packet(in.data, in.len, -1, frame, err, sizeof err);
            if (used > 0) { buf_free(&in); return 1; }
            if (used < 0) { buf_free(&in); return 0; }
        } else if (n < 0) break;
        pump(1);
    }
    buf_free(&in);
    return 0;
}

static void client_send(NetSocket s, int id, const Buf *payload) {
    Buf framed = {0};
    net_frame_packet(&framed, -1, id, payload ? payload->data : NULL, payload ? payload->len : 0);
    size_t off = 0;
    while (off < framed.len) {
        int n = net_sock_send(s, framed.data + off, framed.len - off);
        if (n > 0) off += (size_t)n;
        else if (n < 0) break;
        else pump(1);
    }
    buf_free(&framed);
}

/* ---------------------------------------------------------------- offline UUID / MD5 known answers */
static void hex16(const uint8_t *p, char *out) {
    for (int i = 0; i < 16; i++) snprintf(out + i * 2, 3, "%02x", p[i]);
}

static void test_md5(void) {
    uint8_t d[16];
    char hex[33];
    sv_md5((const uint8_t *)"", 0, d);
    hex16(d, hex);
    CHECK(!strcmp(hex, "d41d8cd98f00b204e9800998ecf8427e"), "MD5(\"\") (RFC 1321 test suite)");
    sv_md5((const uint8_t *)"abc", 3, d);
    hex16(d, hex);
    CHECK(!strcmp(hex, "900150983cd24fb0d6963f7d28e17f72"), "MD5(\"abc\")");
    sv_md5((const uint8_t *)"The quick brown fox jumps over the lazy dog", 43, d);
    hex16(d, hex);
    CHECK(!strcmp(hex, "9e107d9d372bb6826bd81d3542a419d6"), "MD5(quick brown fox)");

    /* UUID.nameUUIDFromBytes("OfflinePlayer:" + name): the id an offline-mode server gives that name */
    uint8_t u[16];
    sv_offline_uuid("Notch", u);
    hex16(u, hex);
    CHECK(!strcmp(hex, "b50ad385829d3141a2167e7d7539ba7f"), "offline UUID of Notch");
    sv_offline_uuid("Steve", u);
    hex16(u, hex);
    CHECK(!strcmp(hex, "5627dd98e6be3c21b8a8e92344183641"), "offline UUID of Steve");
    CHECK((u[6] & 0xf0) == 0x30, "UUID version 3");
    CHECK((u[8] & 0xc0) == 0x80, "UUID variant 2");
}

static void test_json(void) {
    char *s = sv_text_json("hi \"there\"\n");
    CHECK(!strcmp(s, "{\"text\":\"hi \\\"there\\\"\\n\"}"), "sv_text_json escapes");
    free(s);
    const char *args[] = {"Steve"};
    s = sv_translate_json("multiplayer.player.joined", 1, args);
    CHECK(!strcmp(s, "{\"translate\":\"multiplayer.player.joined\",\"with\":[\"Steve\"]}"), "sv_translate_json");
    free(s);
    s = sv_translate_json_color("chat.type.admin", "gray", 0, NULL);
    CHECK(!strcmp(s, "{\"translate\":\"chat.type.admin\",\"color\":\"gray\"}"), "sv_translate_json_color");
    free(s);
}

/* ---------------------------------------------------------------- the real handshake + status exchange */
static void test_status_ping(void) {
    char err[256];
    snprintf(g_server.motd, sizeof g_server.motd, "SlopCraft test");
    g_server.max_players = 17;
    CHECK(server_listen("localhost", 0, err, sizeof err) == 0, "server_listen");
    CHECK(server_is_running(), "server_is_running after listen");
    if (!g_server.port) { fprintf(stderr, "no port, skipping\n"); return; }

    NetSocket s = net_sock_connect("127.0.0.1", g_server.port, 2000, err, sizeof err);
    CHECK(s != NET_INVALID_SOCKET, "client connected");
    if (s == NET_INVALID_SOCKET) { server_close_listener(); return; }
    net_sock_set_blocking(s, 0);
    pump(4);
    CHECK(g_server.conn_count == 1, "the server accepted the connection");

    /* C->S handshake: protocol 340, address, port, next state 1 (status) */
    Buf hs = {0};
    pw_varint(&hs, 340);
    pw_string(&hs, "127.0.0.1");
    pw_i16(&hs, (int)g_server.port);
    pw_varint(&hs, 1);
    client_send(s, 0x00, &hs);
    buf_free(&hs);
    pump(4);
    CHECK(g_server.conn_count == 1 && g_server.conns[0]->state == SVC_STATUS, "handshake moved to STATUS");

    /* C->S request -> S->C response JSON */
    client_send(s, 0x00, NULL);
    Buf frame = {0};
    CHECK(client_recv(s, &frame), "status response arrived");
    if (frame.len) {
        PRead r;
        pr_init(&r, frame.data, frame.len);
        int id = pr_varint(&r);
        char json[2048];
        pr_string(&r, json, sizeof json, 32767);
        CHECK(id == 0x00, "response packet id");
        CHECK(strstr(json, "\"protocol\":340") != NULL, "protocol 340 in the status JSON");
        CHECK(strstr(json, "\"name\":\"1.12.2\"") != NULL, "version name 1.12.2");
        CHECK(strstr(json, "\"max\":17") != NULL, "max players from the server settings");
        CHECK(strstr(json, "\"online\":0") != NULL, "no players online");
        CHECK(strstr(json, "SlopCraft test") != NULL, "the MOTD is the description");
        printf("status: %s\n", json);
    }
    buf_free(&frame);

    /* C->S ping -> S->C pong with the same payload */
    Buf ping = {0};
    pw_i64(&ping, 1234567890123LL);
    client_send(s, 0x01, &ping);
    buf_free(&ping);
    Buf pong = {0};
    CHECK(client_recv(s, &pong), "pong arrived");
    if (pong.len) {
        PRead r;
        pr_init(&r, pong.data, pong.len);
        int id = pr_varint(&r);
        int64_t echoed = pr_i64(&r);
        CHECK(id == 0x01, "pong packet id");
        CHECK(echoed == 1234567890123LL, "pong echoes the client's time");
    }
    buf_free(&pong);

    net_sock_close(s);
    pump(4);
    server_close_listener();
    CHECK(!server_is_running(), "closed");
    CHECK(g_server.conn_count == 0, "connections dropped on close");
}

/* a second client asking for state 2 (login) is answered, not left hanging */
static void test_login_refused(void) {
    char err[256];
    CHECK(server_listen("localhost", 0, err, sizeof err) == 0, "server_listen (login case)");
    NetSocket s = net_sock_connect("127.0.0.1", g_server.port, 2000, err, sizeof err);
    if (s == NET_INVALID_SOCKET) { server_close_listener(); return; }
    net_sock_set_blocking(s, 0);
    pump(4);
    Buf hs = {0};
    pw_varint(&hs, 340);
    pw_string(&hs, "127.0.0.1");
    pw_i16(&hs, (int)g_server.port);
    pw_varint(&hs, 2);
    client_send(s, 0x00, &hs);
    buf_free(&hs);
    pump(4);
    CHECK(g_server.conn_count == 1 && g_server.conns[0]->state == SVC_LOGIN, "handshake moved to LOGIN");
    Buf start = {0};
    pw_string(&start, "Steve");
    client_send(s, 0x00, &start);
    buf_free(&start);
    Buf frame = {0};
    CHECK(client_recv(s, &frame), "login start was answered (SPacketDisconnect)");
    if (frame.len) {
        PRead r;
        pr_init(&r, frame.data, frame.len);
        CHECK(pr_varint(&r) == 0x00, "login disconnect packet id");
    }
    buf_free(&frame);
    net_sock_close(s);
    server_close_listener();
}

int main(void) {
    net_sock_init();
    test_md5();
    test_json();
    test_status_ping();
    test_login_refused();
    printf("test_server: %s\n", fails ? "FAILURES" : "all checks passed");
    return fails ? 1 : 0;
}
