/* server_net.c - NetworkSystem / NetworkManager for the SlopCraft server (protocol 340).
 *
 * What is here: the listening socket, the connection list, NetHandlerHandshakeTCP, NetHandlerStatusServer (the
 * server list ping a vanilla client sends before it joins) and the small helpers every other server_*.c uses
 * (framing through NetConn, disconnects, the "[HH:MM:SS] [Server thread/INFO]" log, the JSON text components,
 * offline UUIDs).  Connections are non-blocking and polled once per tick from server_network_tick.
 *
 * Not implemented yet: NetHandlerLoginServer beyond the handshake (a client that asks to log in is disconnected
 * with a message saying so), and everything downstream of it - the player list, the play handler, the chunk map
 * and the entity tracker.  server.h lists the files those belong in. */
#include "server.h"
#include "util.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

Server g_server;

#define PROTOCOL_340 340
#define VERSION_NAME "1.12.2"

int server_is_running(void) { return g_server.running; }
int server_lan_public(void) { return g_server.lan_public; }

/* ------------------------------------------------------------------ logging
 * MinecraftServer's log line: "[HH:MM:SS] [Server thread/INFO]: ..." */
static void sv_vlog(const char *level, const char *fmt, va_list ap) {
    time_t t = time(NULL);
    struct tm *lt = localtime(&t);
    char stamp[16] = "00:00:00";
    if (lt) strftime(stamp, sizeof stamp, "%H:%M:%S", lt);
    char msg[1024];
    vsnprintf(msg, sizeof msg, fmt, ap);
    fprintf(stderr, "[%s] [Server thread/%s]: %s\n", stamp, level, msg);
}

void sv_log(const char *fmt, ...) { va_list ap; va_start(ap, fmt); sv_vlog("INFO", fmt, ap); va_end(ap); }
void sv_warn(const char *fmt, ...) { va_list ap; va_start(ap, fmt); sv_vlog("WARN", fmt, ap); va_end(ap); }

/* ------------------------------------------------------------------ JSON text components */
void sv_json_escape(Buf *b, const char *s) {
    pw_u8(b, '"');
    for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; p++) {
        switch (*p) {
        case '"':  pw_bytes(b, (const uint8_t *)"\\\"", 2); break;
        case '\\': pw_bytes(b, (const uint8_t *)"\\\\", 2); break;
        case '\n': pw_bytes(b, (const uint8_t *)"\\n", 2); break;
        case '\r': pw_bytes(b, (const uint8_t *)"\\r", 2); break;
        case '\t': pw_bytes(b, (const uint8_t *)"\\t", 2); break;
        case '\b': pw_bytes(b, (const uint8_t *)"\\b", 2); break;
        case '\f': pw_bytes(b, (const uint8_t *)"\\f", 2); break;
        default:
            if (*p < 0x20) {   /* other control characters as \u00XX, as Gson writes them */
                char esc[8];
                snprintf(esc, sizeof esc, "\\u%04x", *p);
                pw_bytes(b, (const uint8_t *)esc, 6);
            } else pw_u8(b, *p);
        }
    }
    pw_u8(b, '"');
}

/* a Buf holding JSON, handed back as a NUL-terminated malloc'd string */
static char *buf_to_string(Buf *b) {
    pw_u8(b, 0);
    return (char *)b->data;   /* the Buf's storage is malloc'd; the caller frees it */
}

char *sv_text_json(const char *text) {
    Buf b = {0};
    pw_bytes(&b, (const uint8_t *)"{\"text\":", 8);
    sv_json_escape(&b, text);
    pw_u8(&b, '}');
    return buf_to_string(&b);
}

static void translate_body(Buf *b, const char *key, const char *color, int n, const char *const *args) {
    pw_bytes(b, (const uint8_t *)"{\"translate\":", 13);
    sv_json_escape(b, key);
    if (color) {
        pw_bytes(b, (const uint8_t *)",\"color\":", 9);
        sv_json_escape(b, color);
    }
    if (n > 0) {
        pw_bytes(b, (const uint8_t *)",\"with\":[", 9);
        for (int i = 0; i < n; i++) {
            if (i) pw_u8(b, ',');
            /* an argument that is already a component is inlined, a plain one becomes a string */
            if (args[i] && args[i][0] == '{') pw_bytes(b, (const uint8_t *)args[i], strlen(args[i]));
            else sv_json_escape(b, args[i]);
        }
        pw_u8(b, ']');
    }
    pw_u8(b, '}');
}

char *sv_translate_json(const char *key, int n, const char *const *args) {
    Buf b = {0};
    translate_body(&b, key, NULL, n, args);
    return buf_to_string(&b);
}

char *sv_translate_json_color(const char *key, const char *color, int n, const char *const *args) {
    Buf b = {0};
    translate_body(&b, key, color, n, args);
    return buf_to_string(&b);
}

/* ------------------------------------------------------------------ MD5 and offline UUIDs (RFC 1321) */
static uint32_t rotl32(uint32_t x, int c) { return (x << c) | (x >> (32 - c)); }

void sv_md5(const uint8_t *p, size_t n, uint8_t out[16]) {
    static const uint32_t K[64] = {
        0xd76aa478u,0xe8c7b756u,0x242070dbu,0xc1bdceeeu,0xf57c0fafu,0x4787c62au,0xa8304613u,0xfd469501u,
        0x698098d8u,0x8b44f7afu,0xffff5bb1u,0x895cd7beu,0x6b901122u,0xfd987193u,0xa679438eu,0x49b40821u,
        0xf61e2562u,0xc040b340u,0x265e5a51u,0xe9b6c7aau,0xd62f105du,0x02441453u,0xd8a1e681u,0xe7d3fbc8u,
        0x21e1cde6u,0xc33707d6u,0xf4d50d87u,0x455a14edu,0xa9e3e905u,0xfcefa3f8u,0x676f02d9u,0x8d2a4c8au,
        0xfffa3942u,0x8771f681u,0x6d9d6122u,0xfde5380cu,0xa4beea44u,0x4bdecfa9u,0xf6bb4b60u,0xbebfbc70u,
        0x289b7ec6u,0xeaa127fau,0xd4ef3085u,0x04881d05u,0xd9d4d039u,0xe6db99e5u,0x1fa27cf8u,0xc4ac5665u,
        0xf4292244u,0x432aff97u,0xab9423a7u,0xfc93a039u,0x655b59c3u,0x8f0ccc92u,0xffeff47du,0x85845dd1u,
        0x6fa87e4fu,0xfe2ce6e0u,0xa3014314u,0x4e0811a1u,0xf7537e82u,0xbd3af235u,0x2ad7d2bbu,0xeb86d391u};
    static const int R[64] = {7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22,
                              5,9,14,20,5,9,14,20,5,9,14,20,5,9,14,20,
                              4,11,16,23,4,11,16,23,4,11,16,23,4,11,16,23,
                              6,10,15,21,6,10,15,21,6,10,15,21,6,10,15,21};
    size_t total = ((n + 8) / 64 + 1) * 64;
    uint8_t *m = xcalloc(total, 1);
    memcpy(m, p, n);
    m[n] = 0x80;
    uint64_t bits = (uint64_t)n * 8;
    for (int i = 0; i < 8; i++) m[total - 8 + i] = (uint8_t)(bits >> (8 * i));
    uint32_t h[4] = {0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u};
    for (size_t off = 0; off < total; off += 64) {
        uint32_t w[16];
        for (int i = 0; i < 16; i++) {
            const uint8_t *q = m + off + i * 4;
            w[i] = (uint32_t)q[0] | (uint32_t)q[1] << 8 | (uint32_t)q[2] << 16 | (uint32_t)q[3] << 24;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        for (int i = 0; i < 64; i++) {
            uint32_t f;
            int g;
            if (i < 16)      { f = (b & c) | (~b & d);          g = i; }
            else if (i < 32) { f = (d & b) | (~d & c);          g = (5 * i + 1) & 15; }
            else if (i < 48) { f = b ^ c ^ d;                    g = (3 * i + 5) & 15; }
            else             { f = c ^ (b | ~d);                 g = (7 * i) & 15; }
            uint32_t tmp = d;
            d = c;
            c = b;
            b = b + rotl32(a + f + K[i] + w[g], R[i]);
            a = tmp;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    }
    free(m);
    for (int i = 0; i < 4; i++)
        for (int k = 0; k < 4; k++) out[i * 4 + k] = (uint8_t)(h[i] >> (8 * k));
}

/* UUID.nameUUIDFromBytes("OfflinePlayer:" + name): MD5, then the version 3 / variant 2 bits */
void sv_offline_uuid(const char *name, uint8_t out[16]) {
    char in[80];
    int n = snprintf(in, sizeof in, "OfflinePlayer:%s", name ? name : "");
    if (n < 0) n = 0;
    if ((size_t)n > sizeof in - 1) n = (int)sizeof in - 1;
    sv_md5((const uint8_t *)in, (size_t)n, out);
    out[6] = (uint8_t)((out[6] & 0x0f) | 0x30);
    out[8] = (uint8_t)((out[8] & 0x3f) | 0x80);
}

/* ------------------------------------------------------------------ status (ServerStatusResponse.Serializer) */
void sv_refresh_status(void) { g_server.status_refresh_ns = 0; }

int sv_load_favicon(const char *path) {
    (void)path;   /* needs a base64 encoder and a 64x64 check; the status response simply omits "favicon" */
    return 0;
}

char *sv_status_json(void) {
    Buf b = {0};
    pw_bytes(&b, (const uint8_t *)"{\"version\":{\"name\":", 19);
    sv_json_escape(&b, VERSION_NAME);
    char nums[128];
    int len = snprintf(nums, sizeof nums, ",\"protocol\":%d},\"players\":{\"max\":%d,\"online\":%d",
                       PROTOCOL_340, g_server.max_players, g_server.player_count);
    pw_bytes(&b, (const uint8_t *)nums, (size_t)len);
    /* the sample list: the names of the players online, as PlayerList builds it */
    if (g_server.player_count > 0 && g_server.status_players_json)
        pw_bytes(&b, (const uint8_t *)g_server.status_players_json, strlen(g_server.status_players_json));
    pw_bytes(&b, (const uint8_t *)"},\"description\":", 16);
    char *desc = sv_text_json(g_server.motd);
    pw_bytes(&b, (const uint8_t *)desc, strlen(desc));
    free(desc);
    if (g_server.favicon) {
        pw_bytes(&b, (const uint8_t *)",\"favicon\":", 11);
        sv_json_escape(&b, g_server.favicon);
    }
    pw_u8(&b, '}');
    return buf_to_string(&b);
}

/* ------------------------------------------------------------------ connections */
int sv_send(ServerConn *c, int id, const Buf *payload) {
    if (!c || c->conn.closed) return -1;
    return net_conn_send(&c->conn, id, payload ? payload->data : NULL, payload ? payload->len : 0);
}

void sv_disconnect(ServerConn *c, const char *json_reason) {
    if (!c || c->conn.closed) return;
    Buf b = {0};
    pw_string(&b, json_reason ? json_reason : "{\"text\":\"Disconnected\"}");
    /* SPacketDisconnect is 0x00 during login and 0x1A in play */
    sv_send(c, c->state == SVC_LOGIN ? 0x00 : 0x1A, &b);
    buf_free(&b);
    net_conn_flush_blocking(&c->conn, 200);
    c->conn.closed = 1;
}

void sv_disconnect_tr(ServerConn *c, const char *key) {
    char *json = sv_translate_json(key, 0, NULL);
    sv_disconnect(c, json);
    free(json);
}

static void conn_free(ServerConn *c) {
    net_conn_close(&c->conn);
    free(c);
}

static void conn_remove(int i) {
    conn_free(g_server.conns[i]);
    g_server.conns[i] = g_server.conns[--g_server.conn_count];
}

/* ------------------------------------------------------------------ NetHandlerHandshakeTCP */
static void handle_handshake(ServerConn *c, int id, PRead *r) {
    if (id != 0x00) { c->conn.closed = 1; return; }
    int protocol = pr_varint(r);
    char addr[256];
    pr_string(r, addr, sizeof addr, 255);   /* the address the client used, FML tag and all */
    pr_u16(r);                               /* port; the server does not use it */
    int next = pr_varint(r);
    if (r->err) { c->conn.closed = 1; return; }
    if (next == 1) {
        c->state = SVC_STATUS;
    } else if (next == 2) {
        c->state = SVC_LOGIN;
        if (protocol != PROTOCOL_340) {
            /* multiplayer.disconnect.outdated_client / outdated_server carry the version they should have */
            const char *arg = VERSION_NAME;
            char *json = sv_translate_json(protocol < PROTOCOL_340 ? "multiplayer.disconnect.outdated_client"
                                                                  : "multiplayer.disconnect.outdated_server", 1, &arg);
            sv_disconnect(c, json);
            free(json);
        }
    } else {
        c->conn.closed = 1;   /* NetHandlerHandshakeTCP: any other value is invalid
                               * ("Invalid intention " + requestedState) */
    }
}

/* ------------------------------------------------------------------ NetHandlerStatusServer */
static void handle_status(ServerConn *c, int id, PRead *r) {
    if (id == 0x00) {          /* CPacketServerQuery -> SPacketServerInfo */
        if (c->status_handled) { c->conn.closed = 1; return; }
        c->status_handled = 1;
        char *json = sv_status_json();
        Buf b = {0};
        pw_string(&b, json);
        sv_send(c, 0x00, &b);
        buf_free(&b);
        free(json);
    } else if (id == 0x01) {   /* CPacketPing -> SPacketPong, echoing the client's time */
        int64_t t = pr_i64(r);
        if (r->err) { c->conn.closed = 1; return; }
        Buf b = {0};
        pw_i64(&b, t);
        sv_send(c, 0x01, &b);
        buf_free(&b);
        c->conn.closed = 1;    /* the status handler closes after the pong */
    } else {
        c->conn.closed = 1;
    }
}

/* ------------------------------------------------------------------ NetHandlerLoginServer (partial) */
static void handle_login(ServerConn *c, int id, PRead *r) {
    if (id != 0x00) { c->conn.closed = 1; return; }   /* 0x01 encryption response: online mode is unsupported */
    pr_string(r, c->name, sizeof c->name, 16);
    if (r->err || !c->name[0]) { c->conn.closed = 1; return; }
    sv_offline_uuid(c->name, c->uuid);
    sv_log("%s (%s) tried to join, but this build cannot accept players yet", c->name, c->ip);
    char *json = sv_text_json("This SlopCraft server can answer the server list ping, "
                              "but joining is not implemented yet.");
    sv_disconnect(c, json);
    free(json);
}

static void conn_poll(ServerConn *c) {
    int id;
    PRead body;
    for (;;) {
        int rc = net_conn_recv(&c->conn, &id, &body);
        if (rc <= 0) {
            if (rc < 0) c->conn.closed = 1;
            return;
        }
        switch (c->state) {
        case SVC_HANDSHAKE: handle_handshake(c, id, &body); break;
        case SVC_STATUS:    handle_status(c, id, &body); break;
        case SVC_LOGIN:     handle_login(c, id, &body); break;
        default:            c->conn.closed = 1; break;
        }
        if (c->conn.closed) return;
    }
}

/* ------------------------------------------------------------------ lifecycle */
int server_listen(const char *ip, int port, char *err, size_t errlen) {
    if (g_server.listener) server_close_listener();
    if (!g_server.max_players) g_server.max_players = 8;
    if (!g_server.motd[0]) snprintf(g_server.motd, sizeof g_server.motd, "A SlopCraft Server");
    int p = port;
    NetSocket s = net_sock_listen_on(ip, &p);
    if (s == NET_INVALID_SOCKET) {
        snprintf(err, errlen, "could not bind %s:%d", ip && *ip ? ip : "0.0.0.0", port);
        return -1;
    }
    net_sock_set_blocking(s, 0);
    g_server.listener = s;
    g_server.port = p;
    g_server.running = 1;
    sv_log("Starting Minecraft server on %s:%d", ip && *ip ? ip : "*", p);
    return 0;
}

void server_close_listener(void) {
    if (g_server.listener) {
        net_sock_close(g_server.listener);
        g_server.listener = 0;
    }
    for (int i = g_server.conn_count - 1; i >= 0; i--) conn_remove(i);
    g_server.running = 0;
}

void server_flush_all(void) {
    for (int i = 0; i < g_server.conn_count; i++)
        if (!g_server.conns[i]->conn.closed && net_conn_flush(&g_server.conns[i]->conn) < 0)
            g_server.conns[i]->conn.closed = 1;
}

void server_network_tick(void) {
    if (!g_server.running) return;
    /* NetworkSystem.networkTick: accept everything waiting, then poll every connection */
    for (;;) {
        NetSocket s = net_sock_accept(g_server.listener, 0);
        if (s == NET_INVALID_SOCKET) break;
        if (g_server.conn_count >= SERVER_MAX_CONNS) { net_sock_close(s); continue; }
        net_sock_set_blocking(s, 0);
        ServerConn *c = xcalloc(1, sizeof *c);
        net_conn_init(&c->conn, s);
        c->state = SVC_HANDSHAKE;
        c->login_state = SVL_HELLO;
        c->conn.compression = -1;
        net_sock_peer_ip(s, c->ip, sizeof c->ip);
        snprintf(c->addr, sizeof c->addr, "/%s", c->ip);
        g_server.conns[g_server.conn_count++] = c;
    }
    for (int i = 0; i < g_server.conn_count; i++) conn_poll(g_server.conns[i]);
    server_flush_all();
    for (int i = g_server.conn_count - 1; i >= 0; i--)
        if (g_server.conns[i]->conn.closed) conn_remove(i);
}
