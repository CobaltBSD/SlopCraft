/* server_net.c - NetworkSystem / NetworkManager for the SlopCraft server (protocol 340), plus MinecraftServer's
 * lifecycle: the listening socket, the connection list, NetHandlerHandshakeTCP, NetHandlerStatusServer (the server
 * list ping a vanilla client sends before it joins), NetHandlerLoginServer in offline mode, the per-tick pump the
 * host's client drives (server_tick_pre / server_tick_post) and the small helpers every other server_*.c uses
 * (framing through NetConn, disconnects, the "[HH:MM:SS] [Server thread/INFO]" log, the JSON text components,
 * offline UUIDs).  Connections are non-blocking and polled once per tick from server_network_tick.
 *
 * Online mode is not supported, so NetHandlerLoginServer goes straight from CPacketLoginStart to READY_TO_ACCEPT
 * with an offline profile; the connection is then accepted on the next server tick, exactly as vanilla's
 * NetHandlerLoginServer.update does.  server.h lists which parts of the play stack exist. */
#include "server_internal.h"
#include "commands.h"
#include "world.h"
#include "maps.h"
#include "dragon_fight.h"
#include "village.h"         /* VillageCollection.tick while a world's entities are idle */
#include "mods.h"
#include "gen.h"
#include "advancements.h"   /* [adv] the overworld's AdvancementManager */
#include "options.h"
#include "forge.h"           /* forge_thread_detach, as the thread ends */
#include "util.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifndef _WIN32
#include <unistd.h>          /* sysconf: the processor count Netty sizes its event loop group by */
#endif

/* the world slots (server.h SV_MAX_WORLDS): static storage for the first SV_WORLDS_INITIAL, the heap past them */
static World *g_sv_worlds0[SV_WORLDS_INITIAL];
static int g_sv_owned0[SV_WORLDS_INITIAL];
static World **g_sv_worlds = g_sv_worlds0;
static int *g_sv_owned = g_sv_owned0;
int g_sv_world_cap = SV_WORLDS_INITIAL;
Server g_server = {.worlds = g_sv_worlds0, .world_owned = g_sv_owned0};

/* g_server was cleared: its slots are the current storage again (every one of them NULL by then) */
void sv_worlds_bind(void) {
    g_server.worlds = g_sv_worlds;
    g_server.world_owned = g_sv_owned;
}

void sv_worlds_reserve(int n) {
    if (n <= g_sv_world_cap) return;
    int cap = g_sv_world_cap;
    while (cap < n) cap *= 2;
    World **w = xcalloc((size_t)cap, sizeof *w);
    int *o = xcalloc((size_t)cap, sizeof *o);
    memcpy(w, g_sv_worlds, sizeof *w * (size_t)g_sv_world_cap);
    memcpy(o, g_sv_owned, sizeof *o * (size_t)g_sv_world_cap);
    /* the old arrays are not freed: another thread may be reading a slot through them right now */
    g_sv_worlds = g_server.worlds = w;
    g_sv_owned = g_server.world_owned = o;
    g_sv_world_cap = cap;
}

#define PROTOCOL_340 340
#define VERSION_NAME "1.12.2"

int server_is_running(void) { return g_server.running; }
int server_lan_public(void) { return g_server.lan_public; }
/* MinecraftServer.initiateShutdown: /stop and the SIGINT handler only set this; the tick loop in server_main.c
 * (or, for a LAN world, game.c leaving the world) does the actual stopping between ticks. */
void server_request_stop(void) { g_server.stopping = 1; }

/* ------------------------------------------------------------------ logging
 * MinecraftServer's log line: "[HH:MM:SS] [Server thread/INFO]: ..." */
void (*g_sv_log_hook)(const char *line);
static void sv_vlog_thread(const char *thread, const char *level, const char *fmt, va_list ap) {
    time_t t = time(NULL);
    struct tm *lt = util_localtime(&t, &(struct tm){0});
    char stamp[16] = "00:00:00";
    if (lt) strftime(stamp, sizeof stamp, "%H:%M:%S", lt);
    char msg[1024];
    vsnprintf(msg, sizeof msg, fmt, ap);
    fprintf(stderr, "[%s] [%s/%s]: %s\n", stamp, thread, level, msg);
    if (g_sv_log_hook) g_sv_log_hook(msg);
}
static void sv_vlog(const char *level, const char *fmt, va_list ap) { sv_vlog_thread("Server thread", level, fmt, ap); }
void sv_log_thread(const char *thread, const char *level, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); sv_vlog_thread(thread, level, fmt, ap); va_end(ap);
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

/* EntityPlayer.sendStatusMessage's component, as ITextComponent.Serializer writes it: {"translate":key,"with":[..]}
 * or {"text":..}, then its colour. Every part says what it is; nothing is inferred from the characters. */
char *status_message_json(const StatusMessage *m) {
    Buf b = {0};
    if (m->key) {
        pw_bytes(&b, (const uint8_t *)"{\"translate\":", 13);
        sv_json_escape(&b, m->key);
    } else {
        pw_bytes(&b, (const uint8_t *)"{\"text\":", 8);
        sv_json_escape(&b, m->text ? m->text : "");
    }
    if (m->color) {
        pw_bytes(&b, (const uint8_t *)",\"color\":", 9);
        sv_json_escape(&b, m->color);
    }
    if (m->key && m->nargs > 0) {
        pw_bytes(&b, (const uint8_t *)",\"with\":[", 9);
        for (int i = 0; i < m->nargs; i++) {
            const StatusArg *a = &m->args[i];
            if (i) pw_u8(&b, ',');
            if (a->kind == STATUS_ARG_KEY) pw_bytes(&b, (const uint8_t *)"{\"translate\":", 13);
            else if (a->kind == STATUS_ARG_TEXT) pw_bytes(&b, (const uint8_t *)"{\"text\":", 8);
            sv_json_escape(&b, a->s ? a->s : "");
            if (a->kind != STATUS_ARG_STRING) pw_u8(&b, '}');
        }
        pw_u8(&b, ']');
    }
    pw_u8(&b, '}');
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
    fml_status_modinfo(&b);   /* [fgmisc] FMLNetworkHandler.enhanceStatusQuery: a modded server's mod list */
    pw_u8(&b, '}');
    return buf_to_string(&b);
}

/* ------------------------------------------------------------------ connections */
static double sv_send_seconds;   /* SC_TICKLOG: the server thread's time in net_conn_send (framing and deflate, unless
                                  * a writer thread does those) */
int sv_send(ServerConn *c, int id, const Buf *payload) {
    if (!c || c->conn.closed) return -1;
    static int timed = -1;
    if (timed < 0) timed = getenv("SC_TICKLOG") != NULL;
    double t0 = timed ? net_time() : 0.0;
    int r = net_conn_send(&c->conn, id, payload ? payload->data : NULL, payload ? payload->len : 0);
    if (timed) sv_send_seconds += net_time() - t0;
    return r;
}

/* A Java object's System.identityHashCode, or a Netty channel's hashCode: per object and different on every run of
 * vanilla too, so there is no value to match - only the shape. HotSpot's default generator is Marsaglia's
 * xor-shift, masked to the 31 bits the object header keeps and never 0; the same here, seeded from the clock. Read
 * on the server's thread, and by server_accept_local before that thread starts. */
uint32_t sv_identity_hash(void) {
    static uint32_t x, y = 842502087u, z = 0x8767u, w = 273326509u;
    if (!x) x = (uint32_t)util_wall_millis() ^ (uint32_t)(net_time() * 1.0e6) ^ 0x2545F491u;
    uint32_t h;
    do {
        uint32_t t = x ^ (x << 11);
        x = y; y = z; z = w;
        w = (w ^ (w >> 19)) ^ (t ^ (t >> 8));
        h = w & 0x7FFFFFFFu;
    } while (!h);
    return h;
}

/* EntityPlayerMP.getPlayerIP and UserListIPBans.addressToString, which the bans and ban-ip go by: the remote
 * address's toString from after the "/" to the first ":". For "/127.0.0.1:54321" that is the IPv4 address; for an
 * IPv6 peer, "/0:0:0:0:0:0:0:1:54321", it is "0", and for the integrated server's "local:E:1a2b3c4d" it is "local" -
 * vanilla's own results, kept. */
static void java_player_ip(const char *addr, char *out, size_t n) {
    const char *p = strchr(addr, '/');
    p = p ? p + 1 : addr;
    const char *c = strchr(p, ':');
    snprintf(out, n, "%.*s", (int)(c ? (size_t)(c - p) : strlen(p)), p);
}

/* NetHandlerLoginServer.getConnectionInfo: String.valueOf(loginGameProfile) + " (" + getRemoteAddress() + ")" once
 * LoginStart named a profile, else the address. GameProfile.toString is authlib 1.5.25's ToStringBuilder over id,
 * name, properties and legacy in commons-lang3's DEFAULT_STYLE (checked against the real jars): id is <null> until
 * tryAcceptPlayer swaps in the offline profile - a new object, so a new identity hash. */
static void login_connection_info(const ServerConn *c, char *out, size_t n) {
    if (!c->name[0]) { snprintf(out, n, "%s", c->addr); return; }
    char id[40] = "<null>";
    if (c->profile_complete) net_uuid_to_string(c->uuid, id);
    snprintf(out, n, "com.mojang.authlib.GameProfile@%x[id=%s,name=%s,properties={},legacy=false] (%s)",
             (unsigned)c->profile_hash, id, c->name, c->addr);
}

void sv_disconnect(ServerConn *c, const char *json_reason) {
    if (!c || c->conn.closed) return;
    {   /* the plain text of the reason, for the log line onDisconnect writes */
        char *text = net_text_format_json(json_reason ? json_reason : "{\"text\":\"Disconnected\"}");
        net_strip_formatting(text);
        snprintf(c->reason, sizeof c->reason, "%s", text);
        free(text);
    }
    if (c->state == SVC_LOGIN) {   /* NetHandlerLoginServer.disconnect */
        char info[160];
        login_connection_info(c, info, sizeof info);
        sv_log("Disconnecting %s: %s", info, c->reason);
    }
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
    /* NetworkManager.handleDisconnection -> INetHandler.onDisconnect (the status and handshake handlers' say
     * nothing) */
    if (c->player) sv_player_disconnected(c->player, c->reason[0] ? c->reason : "Disconnected");
    else if (c->state == SVC_LOGIN) {
        char info[160];
        login_connection_info(c, info, sizeof info);
        sv_log("%s lost connection: %s", info, c->reason[0] ? c->reason : "Disconnected");
    }
    free(c->delayed);   /* a DELAY_ACCEPT player that never made it into the list */
    fml_conn_free(c);   /* [fgmisc] and one whose FML handshake never ended */
    net_conn_close(&c->conn);
    free(c);
}

static void conn_remove(int i) {
    conn_free(g_server.conns[i]);
    g_server.conns[i] = g_server.conns[--g_server.conn_count];
}

/* NetworkSystem.networkManagers: a list with no fixed size, so a connection is never refused for the number of
 * others (handshaking, status and login ones included); what removes the idle ones is the same as vanilla's,
 * ReadTimeoutHandler(30) and the login handler's 600 ticks */
static void conn_add(ServerConn *c) {
    if (g_server.conn_count == g_server.conn_cap) {
        int cap = g_server.conn_cap ? g_server.conn_cap * 2 : 16;
        g_server.conns = xrealloc(g_server.conns, (size_t)cap * sizeof *g_server.conns);
        g_server.conn_cap = cap;
    }
    g_server.conns[g_server.conn_count++] = c;
}

/* the list itself, once no connection is left in it (before g_server is cleared) */
static void conns_release(void) {
    free(g_server.conns);
    g_server.conns = NULL;
    g_server.conn_count = g_server.conn_cap = 0;
}

/* ------------------------------------------------------------------ LegacyPingHandler
 * The first handler of NetworkSystem's child pipeline ("legacy_query"): a client older than 1.7 opens with 0xFE,
 * which no 1.7+ frame starts with in practice, and is answered with a pre-netty kick packet (0xFF, a short length,
 * UTF-16BE chars) holding the server's description - the "<1.3" form for a bare FE, the "§1" form for FE 01 (1.4-1.5)
 * and for the full FE 01 FA "MC|PingHost" packet (1.6). Anything else, including a 0xFE read that fails the checks or
 * runs short, goes on to the frame decoder with the handler removed. It looks at the connection's first read only,
 * on the network thread (net_conn_set_first_read_handler), so the server's fields it reports are a copy the server
 * thread refreshes every network tick, as RCON's query thread gets them (server_rcon.c). */
static NetMutex *g_legacy_lock;
static struct { char motd[256]; int online, max; } g_legacy_snap;
static int g_legacy_accepts;   /* connections accepted, for the Netty IO thread a debug line names */

/* NioEventLoopGroup(0): NettyRuntime.availableProcessors() * 2 threads, a new channel registered with the next.
 * Counted once, by server_listen (before an OpenBSD server's pledge, server_main.c). */
static int g_netty_threads;
static int netty_io_threads(void) {
    if (g_netty_threads) return g_netty_threads;
#ifdef _WIN32
    const char *s = getenv("NUMBER_OF_PROCESSORS");
    long n = s ? atol(s) : 1;
#else
    long n = sysconf(_SC_NPROCESSORS_ONLN);
#endif
    g_netty_threads = n > 0 ? (int)n * 2 : 2;
    return g_netty_threads;
}

static void legacy_snapshot(void) {
    if (!g_legacy_lock) return;
    net_mutex_lock(g_legacy_lock);
    snprintf(g_legacy_snap.motd, sizeof g_legacy_snap.motd, "%s", g_server.motd);
    g_legacy_snap.online = g_server.player_count;      /* getCurrentPlayerCount */
    g_legacy_snap.max = g_server.max_players;
    net_mutex_unlock(g_legacy_lock);
}

/* String.toCharArray of UTF-8 text, each char written as ByteBuf.writeChar does (big-endian) */
static size_t legacy_put_chars(Buf *b, const char *s) {
    size_t units = 0;
    const unsigned char *p = (const unsigned char *)s;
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
        } else cp = 0xFFFD, p++;
        if (cp >= 0x10000) {
            uint32_t v = cp - 0x10000;
            pw_i16(b, (int)(0xD800 + (v >> 10)));
            pw_i16(b, (int)(0xDC00 + (v & 0x3FF)));
            units += 2;
        } else {
            pw_i16(b, (int)cp);
            units++;
        }
    }
    return units;
}

/* LegacyPingHandler's checks over the bytes of one read: 0 the <1.3 form, 1 the 1.4-1.5 form, 2 the 1.6 form, -1
 * not a legacy ping (or one that fails a check or reads past the end, which throws: either way the bytes go on to
 * the decoder) */
int sv_legacy_ping_kind(const uint8_t *p, size_t n) {
    if (n < 1 || p[0] != 0xFE) return -1;
    if (n == 1) return 0;
    if (n == 2) return p[1] == 1 ? 1 : -1;
    PRead r;
    pr_init(&r, p + 1, n - 1);
    int ok = pr_u8(&r) == 1;
    ok &= pr_u8(&r) == 250;
    int len = pr_i16(&r);
    if (len < 0) return -1;                         /* readBytes(negative): IllegalArgumentException */
    const uint8_t *s = pr_ptr(&r, (size_t)len * 2);
    static const char HOST[] = "MC|PingHost";
    int same = s && len == (int)(sizeof HOST - 1);
    for (int i = 0; same && i < len; i++) same = s[2 * i] == 0 && s[2 * i + 1] == (uint8_t)HOST[i];
    ok &= same;
    int rest = pr_u16(&r);                          /* readUnsignedShort: the length of what follows */
    ok &= pr_u8(&r) >= 73;                          /* the protocol version */
    int hl = pr_i16(&r);
    if (hl < 0) return -1;
    pr_ptr(&r, (size_t)hl * 2);                     /* the host name */
    ok &= 3 + hl * 2 + 4 == rest;
    ok &= pr_i32(&r) <= 65535;                      /* the port, a signed int */
    ok &= pr_remaining(&r) == 0;
    if (r.err) return -1;
    return ok ? 2 : -1;
}

/* the reply, getStringBuffer: 0xFF, writeShort(chars.length), then every char with writeChar (UTF-16BE) */
void sv_legacy_ping_reply(int kind, const char *motd, int online, int max, Buf *out) {
    size_t at = out->len;
    pw_u8(out, 0xFF);
    pw_i16(out, 0);                                 /* the char count, filled in below */
    char on[16], mx[16];
    snprintf(on, sizeof on, "%d", online);          /* getCurrentPlayerCount, getMaxPlayers */
    snprintf(mx, sizeof mx, "%d", max);
    size_t units = 0;
    if (kind == 0) {
        /* String.format("%s<section sign>%d<section sign>%d", getMOTD(), getCurrentPlayerCount(), getMaxPlayers()) */
        const char *parts[5] = {motd, "\xC2\xA7", on, "\xC2\xA7", mx};
        for (int i = 0; i < 5; i++) units += legacy_put_chars(out, parts[i]);
    } else {
        /* String.format("<section sign>1<NUL>%d<NUL>%s<NUL>%s<NUL>%d<NUL>%d", 127, getMinecraftVersion(), getMOTD(), ...):
         * the NULs are chars of their own */
        const char *parts[6] = {"\xC2\xA7" "1", "127", VERSION_NAME, motd, on, mx};
        for (int i = 0; i < 6; i++) {
            if (i) { pw_i16(out, 0); units++; }
            units += legacy_put_chars(out, parts[i]);
        }
    }
    out->data[at + 1] = (uint8_t)(units >> 8);
    out->data[at + 2] = (uint8_t)units;
}

/* InetSocketAddress.getAddress() + ":" + getPort() as "{}:{}" prints them: "/127.0.0.1:54321" - which is the
 * remote address's own toString */
static int legacy_ping_first_read(NetConn *nc, const uint8_t *p, size_t n, Buf *reply) {
    ServerConn *c = (ServerConn *)nc;               /* the NetConn is the ServerConn's first member */
    int kind = sv_legacy_ping_kind(p, n);
    if (kind < 0) return 0;
    char motd[256];
    int online = 0, max = 0;
    net_mutex_lock(g_legacy_lock);
    snprintf(motd, sizeof motd, "%s", g_legacy_snap.motd);
    online = g_legacy_snap.online;
    max = g_legacy_snap.max;
    net_mutex_unlock(g_legacy_lock);
    /* LOGGER.debug: below the level vanilla's log4j2.xml prints, so only with SC_LOG_DEBUG set */
    if (getenv("SC_LOG_DEBUG")) {
        static const char *const FORM[3] = {"<1.3.x", "1.4-1.5.x", "1.6"};
        char thread[48];
        snprintf(thread, sizeof thread, "Netty %sServer IO #%d",
#ifdef __linux__
                 "Epoll ",
#else
                 "",
#endif
                 c->io_thread);
        sv_log_thread(thread, "DEBUG", "Ping: (%s) from %s", FORM[kind], c->addr);
    }
    sv_legacy_ping_reply(kind, motd, online, max, reply);
    return 1;
}

/* ------------------------------------------------------------------ NetHandlerHandshakeTCP */
static void handle_handshake(ServerConn *c, int id, PRead *r) {
    if (id != 0x00) { c->conn.closed = 1; return; }
    int protocol = pr_varint(r);
    char addr[256];
    int addr_len = pr_string(r, addr, sizeof addr, 255);   /* the address the client used, FML tag and all */
    pr_u16(r);                               /* port; the server does not use it */
    int next = pr_varint(r);
    if (r->err) { c->conn.closed = 1; return; }
    if (next == 1) {
        c->state = SVC_STATUS;
    } else if (next == 2) {
        c->state = SVC_LOGIN;
        /* [fgmisc] FMLCommonHandler.handleServerHandshake: a server with mods that need FML on the client */
        if (fml_server_refuses(c, fml_has_marker(addr, addr_len > 0 ? (size_t)addr_len : 0))) return;
        if (protocol != PROTOCOL_340) {
            /* multiplayer.disconnect.outdated_client / outdated_server carry the version they should have */
            const char *arg = VERSION_NAME;
            char *json = sv_translate_json(protocol < PROTOCOL_340 ? "multiplayer.disconnect.outdated_client"
                                                                  : "multiplayer.disconnect.outdated_server", 1, &arg);
            /* sent by the handshake handler itself (NetHandlerHandshakeTCP): no login handler was ever made, so
             * neither its "Disconnecting" line nor its onDisconnect's */
            c->state = SVC_HANDSHAKE;
            Buf b = {0};
            pw_string(&b, json);
            sv_send(c, 0x00, &b);
            buf_free(&b);
            net_conn_flush_blocking(&c->conn, 200);
            c->conn.closed = 1;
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

/* ------------------------------------------------------------------ NetHandlerLoginServer (offline mode) */
static void handle_login(ServerConn *c, int id, PRead *r) {
    /* The login handler runs on the network thread, so what its Validate.validState throws reaches exceptionCaught
     * as it is: disconnect.genericReason "Internal Exception: java.lang.IllegalStateException: ...". In offline mode
     * the state never is KEY, so a CPacketEncryptionResponse is always unexpected. */
    if (id != 0x00 || c->login_state != SVL_HELLO) {
        if (!c->reason[0])
            snprintf(c->reason, sizeof c->reason, "Internal Exception: java.lang.IllegalStateException: Unexpected %s packet",
                     id == 0x00 ? "hello" : "key");
        c->conn.closed = 1;
        return;
    }
    pr_string(r, c->name, sizeof c->name, 16);
    if (r->err || !c->name[0]) { c->conn.closed = 1; return; }
    sv_offline_uuid(c->name, c->uuid);
    c->profile_hash = sv_identity_hash();          /* packet.getProfile(): a GameProfile with no id yet */
    if (!g_server.g || !sv_world(0)) {
        /* the listening socket is up but no world is hosted (the tests drive the server like this) */
        sv_log("%s (%s) tried to join, but this server is not hosting a world", c->name, c->ip);
        char *json = sv_text_json("This SlopCraft server is not hosting a world.");
        sv_disconnect(c, json);
        free(json);
        return;
    }
    /* isServerInOnlineMode() is always false here, so processLoginStart takes the offline branch */
    c->login_state = SVL_READY_TO_ACCEPT;
}

/* ------------------------------------------------------------------ NettyPacketDecoder
 * The decoder reads every packet whole (Packet.readPacketData) before any handler sees it, on the network thread:
 * an id the state does not have is "Bad packet id N", a read that runs past the end or a field that is out of range
 * throws, and a packet whose readPacketData left bytes behind is "Packet S/N (Name) was larger than I expected,
 * found K bytes extra whilst reading packet N". Each is an exception inside decode, so ByteToMessageDecoder wraps it
 * in a DecoderException and NetworkManager.exceptionCaught closes the channel with disconnect.genericReason
 * "Internal Exception: " + that exception: nothing is sent, the packet is never handled, and the handler's
 * onDisconnect logs the reason ("<name> lost connection: Internal Exception: ..."). sv_decode_packet runs the
 * vanilla readPacketData of every serverbound packet over a copy of the packet before conn_poll hands it to its
 * handler. A LocalChannel (the integrated server's pipe) has no decoder: its packets are never checked. */
static const char *const CP_NAMES[CP_COUNT] = {
    "CPacketConfirmTeleport", "CPacketTabComplete", "CPacketChatMessage", "CPacketClientStatus", "CPacketClientSettings",
    "CPacketConfirmTransaction", "CPacketEnchantItem", "CPacketClickWindow", "CPacketCloseWindow", "CPacketCustomPayload",
    "CPacketUseEntity", "CPacketKeepAlive", "CPacketPlayer", "Position", "PositionRotation", "Rotation",
    "CPacketVehicleMove", "CPacketSteerBoat", "CPacketPlaceRecipe", "CPacketPlayerAbilities", "CPacketPlayerDigging",
    "CPacketEntityAction", "CPacketInput", "CPacketRecipeInfo", "CPacketResourcePackStatus", "CPacketSeenAdvancements",
    "CPacketHeldItemChange", "CPacketCreativeInventoryAction", "CPacketUpdateSign", "CPacketAnimation", "CPacketSpectate",
    "CPacketPlayerTryUseItemOnBlock", "CPacketPlayerTryUseItem"
};
typedef char sv_cp_names_cover_every_id[sizeof CP_NAMES / sizeof CP_NAMES[0] == CP_COUNT ? 1 : -1];

typedef struct {
    PRead r;
    const char *thrown;        /* an exception of the packet's own (not a ByteBuf read), as Throwable.toString */
    char buf[96];
} SvDec;

/* PacketBuffer.readEnumValue: getEnumConstants()[readVarInt()]; an index outside the array throws Java 8's
 * ArrayIndexOutOfBoundsException, whose message is the index */
static int dec_enum(SvDec *d, int count) {
    int v = pr_varint(&d->r);
    if (d->r.err || d->thrown) return -1;
    if (v < 0 || v >= count) {
        snprintf(d->buf, sizeof d->buf, "java.lang.ArrayIndexOutOfBoundsException: %d", v);
        d->thrown = d->buf;
        d->r.err = 1;          /* the reads stop here */
        return -1;
    }
    return v;
}

static void dec_string(SvDec *d, int max) { if (!d->thrown) pr_string(&d->r, NULL, 0, max); }

static void dec_stack(SvDec *d) {           /* PacketBuffer.readItemStack */
    if (d->thrown) return;
    ItemStack s = pr_slot(&d->r);
    stack_free(&s);
}

/* StringUtils.isBlank: empty, or only chars Character.isWhitespace accepts */
static int java_blank(const char *s) {
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        uint32_t cp;
        int n = 1;
        if (*p < 0x80) cp = *p;
        else if ((*p & 0xE0) == 0xC0 && p[1]) { cp = ((uint32_t)(p[0] & 0x1F) << 6) | (p[1] & 0x3F); n = 2; }
        else if ((*p & 0xF0) == 0xE0 && p[1] && p[2]) {
            cp = ((uint32_t)(p[0] & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
            n = 3;
        } else return 0;
        int ws = (cp >= 0x09 && cp <= 0x0D) || (cp >= 0x1C && cp <= 0x20) || cp == 0x1680 ||
                 (cp >= 0x2000 && cp <= 0x2006) || (cp >= 0x2008 && cp <= 0x200A) || cp == 0x2028 || cp == 0x2029 ||
                 cp == 0x205F || cp == 0x3000;
        if (!ws) return 0;
        p += n;
    }
    return 1;
}

/* the readPacketData of serverbound packet id in state (SVC_*) */
static void dec_read(SvDec *d, int state, int id) {
    PRead *r = &d->r;
    switch (state) {
    case SVC_HANDSHAKE:        /* C00Handshake; EnumConnectionState.getById answers null for a bad state, no throw */
        pr_varint(r); dec_string(d, 255); pr_u16(r); pr_varint(r);
        return;
    case SVC_STATUS:
        if (id == 1) pr_i64(r);  /* CPacketPing; CPacketServerQuery reads nothing */
        return;
    case SVC_LOGIN:
        if (id == 0) {           /* CPacketLoginStart: new GameProfile(null, readString(16)) */
            char name[17 * 4];
            pr_string(r, name, sizeof name, 16);
            if (!r->err && java_blank(name)) d->thrown = "java.lang.IllegalArgumentException: Name and ID cannot both be blank";
        } else {                 /* CPacketEncryptionResponse: two readByteArray(), each bounded by what is left */
            size_t n;
            free(pr_bytearray(r, &n, pr_remaining(r)));
            free(pr_bytearray(r, &n, pr_remaining(r)));
        }
        return;
    default: break;
    }
    switch (id) {
    case CP_CONFIRM_TELEPORT: pr_varint(r); break;
    case CP_TAB_COMPLETE:
        dec_string(d, 32767); pr_bool(r);
        if (pr_bool(r)) pr_i64(r);
        break;
    case CP_CHAT: dec_string(d, 256); break;
    case CP_CLIENT_STATUS: dec_enum(d, 2); break;                 /* PERFORM_RESPAWN, REQUEST_STATS */
    case CP_CLIENT_SETTINGS:
        dec_string(d, 16); pr_i8(r);
        dec_enum(d, 3);                                           /* EnumChatVisibility */
        pr_bool(r); pr_u8(r);
        dec_enum(d, 2);                                           /* EnumHandSide */
        break;
    case CP_CONFIRM_TRANSACTION: pr_i8(r); pr_i16(r); pr_i8(r); break;
    case CP_ENCHANT_ITEM: pr_i8(r); pr_i8(r); break;
    case CP_CLICK_WINDOW:
        pr_i8(r); pr_i16(r); pr_i8(r); pr_i16(r);
        dec_enum(d, 7);                                           /* ClickType */
        dec_stack(d);
        break;
    case CP_CLOSE_WINDOW: pr_i8(r); break;
    case CP_CUSTOM_PAYLOAD:
        dec_string(d, 20);
        if (r->err) break;
        if (pr_remaining(r) > 32767) { d->thrown = "java.io.IOException: Payload may not be larger than 32767 bytes"; break; }
        pr_ptr(r, pr_remaining(r));                               /* the data: everything that is left */
        break;
    case CP_USE_ENTITY: {
        pr_varint(r);
        int action = dec_enum(d, 3);                              /* INTERACT, ATTACK, INTERACT_AT */
        if (action == 2) { pr_f32(r); pr_f32(r); pr_f32(r); }
        if (action == 0 || action == 2) dec_enum(d, 2);           /* EnumHand */
        break;
    }
    case CP_KEEP_ALIVE: pr_i64(r); break;
    case CP_PLAYER: pr_u8(r); break;
    case CP_PLAYER_POSITION: pr_f64(r); pr_f64(r); pr_f64(r); pr_u8(r); break;
    case CP_PLAYER_POSITION_ROTATION: pr_f64(r); pr_f64(r); pr_f64(r); pr_f32(r); pr_f32(r); pr_u8(r); break;
    case CP_PLAYER_ROTATION: pr_f32(r); pr_f32(r); pr_u8(r); break;
    case CP_VEHICLE_MOVE: pr_f64(r); pr_f64(r); pr_f64(r); pr_f32(r); pr_f32(r); break;
    case CP_STEER_BOAT: pr_bool(r); pr_bool(r); break;
    case CP_PLACE_RECIPE: pr_i8(r); pr_varint(r); pr_bool(r); break;
    case CP_PLAYER_ABILITIES: pr_i8(r); pr_f32(r); pr_f32(r); break;
    case CP_PLAYER_DIGGING:
        dec_enum(d, 7);                                           /* CPacketPlayerDigging.Action */
        pr_i64(r); pr_u8(r);                                      /* EnumFacing.byIndex: never out of range */
        break;
    case CP_ENTITY_ACTION: pr_varint(r); dec_enum(d, 9); pr_varint(r); break;
    case CP_INPUT: pr_f32(r); pr_f32(r); pr_i8(r); break;
    case CP_RECIPE_INFO: {
        int purpose = dec_enum(d, 2);                             /* SHOWN, SETTINGS */
        if (purpose == 0) pr_i32(r);
        else if (purpose == 1) { pr_bool(r); pr_bool(r); }
        break;
    }
    case CP_RESOURCE_PACK_STATUS: dec_enum(d, 4); break;
    case CP_SEEN_ADVANCEMENTS:
        if (dec_enum(d, 2) == 0) dec_string(d, 32767);            /* OPENED_TAB: readResourceLocation */
        break;
    case CP_HELD_ITEM_CHANGE: pr_i16(r); break;
    case CP_CREATIVE_INVENTORY_ACTION: pr_i16(r); dec_stack(d); break;
    case CP_UPDATE_SIGN:
        pr_i64(r);
        for (int i = 0; i < 4; i++) dec_string(d, 384);
        break;
    case CP_ANIMATION: dec_enum(d, 2); break;
    case CP_SPECTATE: pr_i64(r); pr_i64(r); break;
    case CP_TRY_USE_ITEM_ON_BLOCK:
        pr_i64(r);
        dec_enum(d, 6);                                           /* EnumFacing */
        dec_enum(d, 2);                                           /* EnumHand */
        pr_f32(r); pr_f32(r); pr_f32(r);
        break;
    case CP_TRY_USE_ITEM: dec_enum(d, 2); break;
    default: break;
    }
}

/* EnumConnectionState.getId and the serverbound packets of each state */
static int dec_state_id(int state) { return state == SVC_HANDSHAKE ? -1 : state == SVC_STATUS ? 1 : state == SVC_LOGIN ? 2 : 0; }
static int dec_packet_count(int state) { return state == SVC_HANDSHAKE ? 1 : state == SVC_PLAY ? CP_COUNT : 2; }
static const char *dec_packet_name(int state, int id) {
    static const char *const STATUS[2] = {"CPacketServerQuery", "CPacketPing"};
    static const char *const LOGIN[2] = {"CPacketLoginStart", "CPacketEncryptionResponse"};
    return state == SVC_HANDSHAKE ? "C00Handshake" : state == SVC_STATUS ? STATUS[id] : state == SVC_LOGIN ? LOGIN[id] : CP_NAMES[id];
}

/* NettyPacketDecoder.decode for one packet: 0 when it decodes, 1 when it does not, with the reason
 * exceptionCaught gives (disconnect.genericReason's "Internal Exception: ...") in out */
int sv_decode_packet(int state, int compression, int id, const PRead *body, char *out, size_t n) {
    if (id < 0 || id >= dec_packet_count(state)) { net_bad_packet_id_text(id, out, n); return 1; }
    SvDec d;
    memset(&d, 0, sizeof d);
    pr_init(&d.r, body->data, body->len);
    dec_read(&d, state, id);
    if (d.thrown) {
        snprintf(out, n, "Internal Exception: io.netty.handler.codec.DecoderException: %s", d.thrown);
        return 1;
    }
    if (d.r.err) {
        char ex[320];
        size_t id_len = (size_t)net_varint_size(id);
        /* NettyCompressionDecoder inflates a frame of threshold bytes or more into a heap buffer */
        int heap = compression >= 0 && id_len + body->len >= (size_t)compression;
        if (!pr_exception_text(&d.r, id_len, heap, ex, sizeof ex)) snprintf(ex, sizeof ex, "java.io.IOException");
        snprintf(out, n, "Internal Exception: io.netty.handler.codec.DecoderException: %s", ex);
        return 1;
    }
    if (pr_remaining(&d.r) > 0) {
        snprintf(out, n, "Internal Exception: io.netty.handler.codec.DecoderException: java.io.IOException: Packet %d/%d (%s) "
                 "was larger than I expected, found %d bytes extra whilst reading packet %d",
                 dec_state_id(state), id, dec_packet_name(state, id), (int)pr_remaining(&d.r), id);
        return 1;
    }
    return 0;
}

static void conn_poll(ServerConn *c) {
    int id;
    PRead body;
    for (;;) {
        int rc = net_conn_recv(&c->conn, &id, &body);
        if (rc <= 0) {
            if (rc < 0) {
                /* NetworkManager.exceptionCaught: a ReadTimeoutException closes the channel with disconnect.timeout */
                if (c->conn.timed_out && !c->reason[0]) {
                    char *json = sv_translate_json("disconnect.timeout", 0, NULL);
                    char *text = net_text_format_json(json);
                    net_strip_formatting(text);
                    snprintf(c->reason, sizeof c->reason, "%s", text);
                    free(text);
                    free(json);
                }
                c->conn.closed = 1;
            }
            return;
        }
        if (c->writer_wanted) {
            /* the first packet: from here on something may be sent (server_network_tick) */
            c->writer_wanted = 0;
            if (net_conn_start_writer(&c->conn) != 0)
                sv_warn("no network writer thread for %s; it is written from the server thread", c->addr);
        }
        if (!c->conn.pipe) {
            char why[sizeof c->reason];
            if (sv_decode_packet(c->state, c->conn.compression, id, &body, why, sizeof why)) {
                /* closeChannel: no packet is sent; the reason is what onDisconnect logs */
                if (!c->reason[0]) snprintf(c->reason, sizeof c->reason, "%s", why);
                c->conn.closed = 1;
                return;
            }
        }
        switch (c->state) {
        case SVC_HANDSHAKE: handle_handshake(c, id, &body); break;
        case SVC_STATUS:    handle_status(c, id, &body); break;
        case SVC_LOGIN:     handle_login(c, id, &body); break;
        case SVC_PLAY:
            if (c->player) sv_handle_play(c->player, id, &body);
            else if (c->fml) fml_server_packet(c, id, &body);   /* [fgmisc] FML's handshake, before the join */
            break;
        default:            c->conn.closed = 1; break;
        }
        if (c->conn.closed) return;
    }
}

/* NetworkSystem.addLocalEndpoint: a connection that never touches a socket. The server end joins the connection
 * list and is polled by server_network_tick like any other; the client end is handed back in *client, already
 * attached to the other side of the pipe, and talks the same handshake -> login -> play sequence a remote client
 * does (vanilla's single player does exactly that over its LocalChannel). Compression is left off: SPacketCompression
 * is never sent over a local endpoint, because there is nothing to compress for. */
int server_accept_local(NetConn *client, char *err, size_t errlen) {
    if (!g_server.running) { snprintf(err, errlen, "no server running"); return -1; }
    NetPipe *p = net_pipe_new();
    ServerConn *c = xcalloc(1, sizeof *c);
    net_conn_init_pipe(&c->conn, p, 1);
    net_conn_init_pipe(client, p, 0);
    c->state = SVC_HANDSHAKE;
    c->login_state = SVL_HELLO;
    /* the server end's remote address is the client end's: Netty's ephemeral LocalAddress, "local:E" and the
     * channel's hashCode as eight hex digits */
    snprintf(c->addr, sizeof c->addr, "local:E:%08x", (unsigned)sv_identity_hash());
    java_player_ip(c->addr, c->ip, sizeof c->ip);
    c->last_read = net_time();
    conn_add(c);
    return 0;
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
    if (!g_legacy_lock) g_legacy_lock = net_mutex_new();   /* before any connection's reader thread exists */
    legacy_snapshot();
    netty_io_threads();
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

/* GuiShareToLan on a split world: the server is already up, so only the listener is new (NetworkSystem.addEndpoint) */
int server_publish_split(int port, char *err, size_t errlen) {
    if (!server_is_split()) { snprintf(err, errlen, "no integrated server"); return -1; }
    if (g_server.listener || g_server.publish_request) { snprintf(err, errlen, "already open to LAN"); return -1; }
    if (g_server.thread && !net_thread_is_current(g_server.thread)) {
        /* binding the socket and re-sending everybody's permission level is the server's work: ask, do not do.
         * /publish typed by a player already runs on the server thread, so that path falls through and the
         * command can report the port it got. */
        g_server.publish_request = port > 0 ? port : 1;
        return 0;
    }
    if (server_listen("", port, err, errlen) != 0) return -1;
    g_server.lan_public = 1;
    g_server.paused = 0;
    return 0;
}

void server_flush_all(void) {
    for (int i = 0; i < g_server.conn_count; i++)
        if (!g_server.conns[i]->conn.closed && net_conn_flush(&g_server.conns[i]->conn) < 0)
            g_server.conns[i]->conn.closed = 1;
}

/* ------------------------------------------------------------------ worlds and block state ids */
/* mods.h: the registration order of a mod dimension, or -1. NULL in a build with no mod loader, which is
 * every test that runs a server - so the slots below 3 are reached exactly as they were before. */
int (*g_mods_dim_slot_hook)(int dim);

/* The slot a dimension's World lives in. 0, -1 and 1 are the three vanilla ones; a mod dimension (mods.h) gets
 * a slot of its own from 3 upwards, in registration order. Anything unknown falls back to the overworld's
 * slot, which is what every dimension but -1 and 1 used to do - and what made travelling to a mod dimension
 * install it on top of the overworld. */
int sv_dim_index(int dim) {
    if (dim == -1) return 1;
    if (dim == 1) return 2;
    if (dim != 0 && g_mods_dim_slot_hook) {
        int slot = g_mods_dim_slot_hook(dim);
        if (slot >= 0) { sv_worlds_reserve(3 + slot + 1); return 3 + slot; }
    }
    return 0;
}

World *sv_world(int dim) {
    World *w = g_server.worlds[sv_dim_index(dim)];
    /* a world still being created (world.h g_world_creating) is the dimension's world for its spawn search */
    if (!w && g_world_creating && g_world_creating->dimension == dim) w = g_world_creating;
    return w;
}

/* the overworld a running server owns; NULL when none does.  scoreboard.c asks, because the scoreboard belongs
 * to whoever owns the save directory and that is the server as soon as one runs. */
/* The World this server holds for dimension 0, whether or not the listener is still open: the shutdown saves the
 * scoreboard and the maps through here, and by then server_close_listener has already cleared "running". */
World *server_overworld(void) { return g_server.worlds[sv_dim_index(0)]; }

/* forward: sv_install_world / sv_uninstall_world attach and detach the per-world listener, PlayerChunkMap and
 * EntityTracker; defined with the rest of the integrated server's lifecycle below. */
static void sv_install_world(int idx, World *w, int owned);
static void sv_uninstall_world(int idx);
static void sv_tick_network_and_players(Game *g);
static void sv_tick_worlds_and_trackers(Game *g);
static double sv_chunk_budget(int world_index);

static void sv_set_paused_now(int paused);
volatile float g_sv_owner_difficulty;
volatile int g_sv_owner_difficulty_set;
float difficulty_additional_at(World *w, int x, int y, int z);   /* entity_living.c (entity_internal.h) */
static void sv_drop_closed_conns(void);

/* MinecraftServer.getWorld: the world of a dimension.
 *
 * As MinecraftServer.loadAllWorlds does, both start paths open all three WorldServers up front and keep them for
 * the life of the server: the overworld is the one the server opened when the world was loaded (or, in the
 * dedicated server, the one its Game holds), and the Nether and the End are WorldServerMulti: they share the
 * overworld's save directory, its session lock, its level.dat (which they never write - World.derived_from) and
 * its game rules, time and weather. A mod's dimension is opened here the first time somebody travels there, as
 * Forge's DimensionManager.initDimension does. allow-nether=false keeps the Nether open but unreachable: the portal
 * code refuses the travel (getAllowNether). */
World *sv_world_open(int dim) {
    int idx = sv_dim_index(dim);
    if (g_server.worlds[idx]) return g_server.worlds[idx];
    Game *g = g_server.g;
    /* the dedicated server's Game holds the world it opened at startup: that is this dimension's WorldServer, and
     * server_dedicated_tick ticks it. An integrated server's client world is remote, so this never matches it. */
    if (g && g->world && !g->world->is_remote && g->world->dimension == dim) {
        sv_install_world(idx, g->world, 0);
        return g->world;
    }
    if (!g_server.world_dir[0]) return NULL;        /* nothing is hosted at all (the tests drive the server like this) */
    /* the overworld holds the real WorldInfo; every other dimension reads it through DerivedWorldInfo */
    World *base = idx == 0 ? NULL : g_server.worlds[0];
    World *w = base ? world_open_from(g_server.world_dir, dim, base) : world_open(g_server.world_dir, dim);
    if (!w) { sv_warn("could not open dimension %d of %s", dim, g_server.world_dir); return NULL; }
    if (base) {
        w->derived_from = base;                     /* DerivedWorldInfo: time, weather and game rules come from [0] */
        w->info.world_time = base->info.world_time;
        w->info.total_time = base->info.total_time;
        w->info.raining = base->info.raining;
        w->info.thundering = base->info.thundering;
        /* WorldServer's constructor: calculateInitialWeather through DerivedWorldInfo - the overworld's flags as they
         * are now, not its strengths. The Nether and the End keep these (World.updateWeather does nothing there). */
        world_initial_weather(w);
        w->info.difficulty = base->info.difficulty;
        w->info.allow_commands = base->info.allow_commands;
        w->session_lock_time = base->session_lock_time;   /* one SaveHandler, so one session.lock */
        w->read_only = base->read_only;
    } else {
        world_session_lock(w);
    }
    w->game = g;
    world_calculate_skylight_subtracted(w, 1.0f);
    sv_install_world(idx, w, 1);
    sv_log("Preparing dimension %d (%s)", dim, dim == -1 ? "Nether" : dim == 1 ? "The End" : "Overworld");
    return w;
}

/* Block.BLOCK_STATE_IDS.get(state): the global palette id (id << 4 | meta) */
int sv_state_id(BState s) {
    int id = 0;
    int meta = block_state_to_legacy(s, &id);
    return (id << 4) | (meta & 15);
}

/* Block.getStateId(state): id | meta << 12, as SPacketEffect 2001 and the particle packets carry it */
int sv_block_state_id(BState s) {
    int id = 0;
    int meta = block_state_to_legacy(s, &id);
    return (id & 0xFFF) | (meta << 12);
}

/* NetworkSystem.networkTick's tail: drop the connections that closed during this pass */
static void sv_drop_closed_conns(void) {
    for (int i = g_server.conn_count - 1; i >= 0; i--)
        if (g_server.conns[i]->conn.closed) { conn_free(g_server.conns[i]); g_server.conns[i] = g_server.conns[--g_server.conn_count]; }
}

void server_network_tick(void) {
    if (!g_server.running) return;
    if (g_server.listener) legacy_snapshot();   /* what LegacyPingHandler reports, as of this tick */
    /* NetworkSystem.networkTick: accept everything waiting, then poll every connection. A split single player
     * runs with no listening socket at all until the world is opened to LAN; only the pipe endpoints exist. */
    while (g_server.listener) {
        NetSocket s = net_sock_accept(g_server.listener, 0);
        if (s == NET_INVALID_SOCKET) break;
        net_sock_set_blocking(s, 0);
        ServerConn *c = xcalloc(1, sizeof *c);
        net_conn_init(&c->conn, s);
        c->state = SVC_HANDSHAKE;
        c->login_state = SVL_HELLO;
        c->conn.compression = -1;
        if (!net_sock_peer_string(s, c->addr, sizeof c->addr))   /* InetSocketAddress.toString */
            snprintf(c->addr, sizeof c->addr, "/0.0.0.0:0");
        java_player_ip(c->addr, c->ip, sizeof c->ip);
        c->io_thread = g_legacy_accepts++ % netty_io_threads();
        /* NetworkSystem's child pipeline starts with LegacyPingHandler, then ReadTimeoutHandler(30), in every
         * state: the connection is read on a network thread of its own (net.h, net_conn_start_reader), which
         * looks at the first read for a pre-1.7 server list ping, measures the silence however long a server tick
         * takes and queues what arrives for conn_poll, in order. The integrated server's own pipe has neither, as
         * a LocalChannel has none. */
        net_conn_set_first_read_handler(&c->conn, legacy_ping_first_read);
        if (net_conn_start_reader(&c->conn, NULL, 30.0) != 0)
            sv_warn("no network thread for %s; it is read from the server thread", c->addr);
        /* and what is sent to it is framed, compressed and written on a thread of its own too, as Netty's event loop
         * does it: a chunk's deflate (0.4 ms) is the larger half of sending it, and the server thread only
         * serialises the packet (net.h, net_conn_start_writer). SC_NET_WRITER=0 keeps it on the server thread.
         * Nothing is sent to a connection before its first packet arrives, so the thread is started then
         * (conn_poll): a socket that is opened and left silent costs one thread until its read timeout, not two. */
        else c->writer_wanted = !(getenv("SC_NET_WRITER") && atoi(getenv("SC_NET_WRITER")) == 0);
        conn_add(c);
    }
    for (int i = 0; i < g_server.conn_count; i++) conn_poll(g_server.conns[i]);
    server_flush_all();
    for (int i = g_server.conn_count - 1; i >= 0; i--)
        if (g_server.conns[i]->conn.closed) conn_remove(i);
}

/* ================================================================== MinecraftServer lifecycle (integrated)
 * The integrated server opens and owns the world; the client that shares the process joins it over the pipe like
 * any other player (server.h).  What this half adds is the block-change listener the PlayerChunkMap needs and the
 * per-tick pump below, which game.c calls around its own tick unless the server has a thread of its own. */
/* One block-change listener per world slot. The listener signature carries no World (the context is the Game the
 * client's own renderer listener wants), so the slot is baked into one thin function per slot instead - the three
 * vanilla dimensions and the mod dimensions after them (sv_dim_index). Whatever was installed on the world before
 * is chained in front, which for a world the server owns is nothing: no renderer is looking at it. Past the
 * SV_WORLDS_INITIAL slots that have a function of their own (a mod dimension beyond the 64th) the context is a record
 * of the world's own (sv_bc_far): the World and whatever listener and context it had, chained in front the same way,
 * so a world there is a WorldServer whoever opened it (DimensionManager has no limit, nor any such condition). */
static BlockChangeListener sv_prev_block_change[SV_WORLDS_INITIAL];

static void sv_block_change_at(int idx, void *ctx, int x, int y, int z, BState o, BState n, int flags) {
    if (sv_prev_block_change[idx]) sv_prev_block_change[idx](ctx, x, y, z, o, n, flags);
    /* World.notifyBlockUpdate -> PlayerChunkMap.markBlockForUpdate, only for flags with SEND_TO_CLIENT */
    if (g_server.running && (flags & SET_SEND_TO_CLIENT) && g_server.worlds[idx])
        sv_chunkmap_block_changed(g_server.worlds[idx], x, y, z);
}

#define SV_BC_FN(i)     static void sv_bc##i(void *c, int x, int y, int z, BState o, BState n, int f) { sv_block_change_at(i, c, x, y, z, o, n, f); }
SV_BC_FN(0) SV_BC_FN(1) SV_BC_FN(2) SV_BC_FN(3) SV_BC_FN(4) SV_BC_FN(5) SV_BC_FN(6) SV_BC_FN(7) SV_BC_FN(8)
SV_BC_FN(9) SV_BC_FN(10) SV_BC_FN(11) SV_BC_FN(12) SV_BC_FN(13) SV_BC_FN(14) SV_BC_FN(15) SV_BC_FN(16) SV_BC_FN(17)
SV_BC_FN(18) SV_BC_FN(19) SV_BC_FN(20) SV_BC_FN(21) SV_BC_FN(22) SV_BC_FN(23) SV_BC_FN(24) SV_BC_FN(25) SV_BC_FN(26)
SV_BC_FN(27) SV_BC_FN(28) SV_BC_FN(29) SV_BC_FN(30) SV_BC_FN(31) SV_BC_FN(32) SV_BC_FN(33) SV_BC_FN(34) SV_BC_FN(35)
SV_BC_FN(36) SV_BC_FN(37) SV_BC_FN(38) SV_BC_FN(39) SV_BC_FN(40) SV_BC_FN(41) SV_BC_FN(42) SV_BC_FN(43) SV_BC_FN(44)
SV_BC_FN(45) SV_BC_FN(46) SV_BC_FN(47) SV_BC_FN(48) SV_BC_FN(49) SV_BC_FN(50) SV_BC_FN(51) SV_BC_FN(52) SV_BC_FN(53)
SV_BC_FN(54) SV_BC_FN(55) SV_BC_FN(56) SV_BC_FN(57) SV_BC_FN(58) SV_BC_FN(59) SV_BC_FN(60) SV_BC_FN(61) SV_BC_FN(62)
SV_BC_FN(63) SV_BC_FN(64) SV_BC_FN(65) SV_BC_FN(66)
static const BlockChangeListener SV_BC[] = {
    sv_bc0, sv_bc1, sv_bc2, sv_bc3, sv_bc4, sv_bc5, sv_bc6, sv_bc7, sv_bc8, sv_bc9, sv_bc10, sv_bc11, sv_bc12,
    sv_bc13, sv_bc14, sv_bc15, sv_bc16, sv_bc17, sv_bc18, sv_bc19, sv_bc20, sv_bc21, sv_bc22, sv_bc23, sv_bc24,
    sv_bc25, sv_bc26, sv_bc27, sv_bc28, sv_bc29, sv_bc30, sv_bc31, sv_bc32, sv_bc33, sv_bc34, sv_bc35, sv_bc36,
    sv_bc37, sv_bc38, sv_bc39, sv_bc40, sv_bc41, sv_bc42, sv_bc43, sv_bc44, sv_bc45, sv_bc46, sv_bc47, sv_bc48,
    sv_bc49, sv_bc50, sv_bc51, sv_bc52, sv_bc53, sv_bc54, sv_bc55, sv_bc56, sv_bc57, sv_bc58, sv_bc59, sv_bc60,
    sv_bc61, sv_bc62, sv_bc63, sv_bc64, sv_bc65, sv_bc66,
};
/* one listener per static slot: a slot without one read past the table (SV_WORLDS_INITIAL grew and this did not) */
typedef char sv_bc_covers_every_slot[sizeof SV_BC / sizeof SV_BC[0] == SV_WORLDS_INITIAL ? 1 : -1];

/* a slot past the table's: the context is the world's record - the World, and the listener it had before */
typedef struct SvFarListener { World *w; BlockChangeListener prev; LightChangeListener prev_light; void *prev_ctx; } SvFarListener;
static void sv_bc_far(void *ctx, int x, int y, int z, BState o, BState n, int flags) {
    SvFarListener *f = ctx;
    if (!f) return;
    if (f->prev) f->prev(f->prev_ctx, x, y, z, o, n, flags);
    if (g_server.running && (flags & SET_SEND_TO_CLIENT) && f->w) sv_chunkmap_block_changed(f->w, x, y, z);
}
/* the light listener shares the context: the one the world had is handed its own */
static void sv_light_far(void *ctx, int x, int y, int z) {
    SvFarListener *f = ctx;
    if (f && f->prev_light) f->prev_light(f->prev_ctx, x, y, z);
}

/* the whole of what makes a World a WorldServer here: the block-change listener the PlayerChunkMap needs, the
 * chunk map itself and the EntityTracker */
static void sv_install_world(int idx, World *w, int owned) {
    if (!w || g_server.worlds[idx] == w) return;
    g_server.worlds[idx] = w;
    g_server.world_owned[idx] = owned;
    /* [adv] WorldServer.init of the overworld: new AdvancementManager(<world>/data/advancements) - the world's own
     * advancements over the built-in ones, for as long as this server runs (a WorldServerMulti shares it) */
    if (idx == 0) advancements_server_open(w->dir, w->read_only);
    if (idx >= SV_WORLDS_INITIAL) {
        if (w->on_block_change != sv_bc_far) {
            SvFarListener *f = xcalloc(1, sizeof *f);
            f->w = w;
            f->prev = w->on_block_change;
            f->prev_ctx = w->listener_ctx;
            f->prev_light = w->on_light_change;
            w->on_block_change = sv_bc_far;
            if (w->on_light_change) w->on_light_change = sv_light_far;
            w->listener_ctx = f;
        }
    } else if (w->on_block_change != SV_BC[idx]) {
        sv_prev_block_change[idx] = w->on_block_change;
        w->on_block_change = SV_BC[idx];
    }
    sv_chunkmap_init(w, g_server.view_distance);
    sv_track_init(w);
    /* the world border: PlayerList.setPlayerManager's and WorldServerMulti's listeners go on the overworld's; the
     * Nether and the End, which vanilla makes at startup, start from what the overworld's has sent their way since
     * (their own WorldServerMulti.init reads nothing from level.dat); a mod dimension, made when first needed, from
     * the constructor's values */
    if (idx == sv_dim_index(0)) {
        world_border(w)->listener = sv_world_border_changed;
    } else if (w->dimension == -1 || w->dimension == 1) {
        WorldBorder *b = &w->border;
        if (g_server.border_derived.inited) *b = g_server.border_derived;
        else wb_init_default(b, 0);
        b->scale8 = w->dimension == -1;
        b->world = w;
        b->listener = NULL;
    }
    /* WorldServer's constructor: getWorldBorder().setSize(MinecraftServer.getMaxWorldSize()) - max-world-size on a
     * dedicated server (setSize tells no listener) */
    world_border(w)->world_size = g_server.dedicated && g_server.props.max_world_size > 0 ? g_server.props.max_world_size : 29999984;
    if (g_mods_world_hook) g_mods_world_hook(w, 0);   /* WorldEvent.Load */
}

/* the inverse: the world is about to be freed (or handed back to the client), so the map and tracker go first. A
 * world the server opened is saved and closed here too. */
static void sv_uninstall_world(int idx) {
    World *w = g_server.worlds[idx];
    if (!w) return;
    if (g_mods_world_hook && !g_server.world_owned[idx]) g_mods_world_hook(w, 2);   /* an owned one unloads in world_close */
    /* ScoreboardSaveData belongs to the overworld's MapStorage and scoreboard.c finds that world through
     * server_overworld(), so it has to be written before this world stops being the server's overworld. */
    if (idx == sv_dim_index(0)) sv_save_level_data();
    sv_track_free(w);
    sv_chunkmap_free(w);
    if (w->border.listener == sv_world_border_changed) w->border.listener = NULL;
    if (idx >= SV_WORLDS_INITIAL) {
        if (w->on_block_change == sv_bc_far) {
            SvFarListener *f = w->listener_ctx;
            w->on_block_change = f ? f->prev : NULL;
            if (w->on_light_change == sv_light_far) w->on_light_change = f ? f->prev_light : NULL;
            w->listener_ctx = f ? f->prev_ctx : NULL;
            free(f);
        }
    } else {
        if (w->on_block_change == SV_BC[idx]) w->on_block_change = sv_prev_block_change[idx];
        sv_prev_block_change[idx] = NULL;
    }
    int owned = g_server.world_owned[idx];
    g_server.worlds[idx] = NULL;
    g_server.world_owned[idx] = 0;
    if (owned) {
        void world_free_entities(World *w);
        /* the dedicated server's Game points at the world it owns; nothing may read it after this */
        if (g_server.g && g_server.g->world == w) g_server.g->world = NULL;
        world_save_all(w);
        maps_free(w);           /* MapStorage.saveAllData, then the maps go with the world */
        dragon_fight_free(w);
        world_free_entities(w);
        world_close(w);
    }
}

/* the cached "players" sample of the status response (ServerStatusResponse.Players.setPlayers): MinecraftServer.tick
 * takes min(players, 12) consecutive players from a random start (MathHelper.getInt(random, 0, count - n)) and
 * Collections.shuffle's them */
static void sv_refresh_status_players(void) {
    free(g_server.status_players_json);
    g_server.status_players_json = NULL;
    if (g_server.player_count <= 0) return;
    Buf b = {0};
    pw_bytes(&b, (const uint8_t *)",\"sample\":[", 11);
    int n = g_server.player_count > 12 ? 12 : g_server.player_count;
    int span = g_server.player_count - n;
    int start = span > 0 ? jr_next_int_n(&g_server.rand, span + 1) : 0;
    ServerPlayer *pick[12];
    for (int i = 0; i < n; i++) pick[i] = g_server.players[start + i];
    for (int i = n; i > 1; i--) {
        int j = jr_next_int_n(&g_server.rand, i);
        ServerPlayer *t = pick[i - 1]; pick[i - 1] = pick[j]; pick[j] = t;
    }
    for (int i = 0; i < n; i++) {
        if (i) pw_u8(&b, ',');
        pw_bytes(&b, (const uint8_t *)"{\"id\":", 6);
        char uuid[37];
        net_uuid_to_string(pick[i]->uuid, uuid);
        sv_json_escape(&b, uuid);
        pw_bytes(&b, (const uint8_t *)",\"name\":", 8);
        sv_json_escape(&b, pick[i]->name);
        pw_u8(&b, '}');
    }
    pw_u8(&b, ']');
    pw_u8(&b, 0);
    g_server.status_players_json = (char *)b.data;
}


/* ================================================================== the split single player
 * IntegratedServer as vanilla has it: a WorldServer of the server's own, a WorldClient in the client, and a
 * LocalChannel between them. No host player is put in the player list - the host logs in over the pipe like
 * anybody else - and no socket is bound until the world is opened to LAN, so server_listen is not called here and
 * server_network_tick has to cope with g_server.listener == 0. */
void (*g_server_user_message_hook)(const char *key);

/* MinecraftServer.setUserMessage: what the client's loading screen says the server is doing */
static void sv_user_message(const char *key) {
    if (g_server_user_message_hook) g_server_user_message_hook(key);
}

/* MinecraftServer.initialWorldChunkLoad, run by loadAllWorlds on the integrated and the dedicated server alike once all
 * three worlds exist: the overworld's 25 x 25 chunks around World.getSpawnPoint - x offsets -192..192 in steps of 16
 * outside, z inside, each one provideChunk((spawn.x + i) >> 4, (spawn.z + j) >> 4), so loaded or generated and
 * populated in that order - before anybody can join. The user message is "menu.generatingTerrain" (the integrated
 * server's client shows it under "Loading world"), and while it runs "Preparing spawn area: N%" is logged, N the
 * chunks begun so far out of 625, whenever more than a second of wall-clock time has passed since the loop started
 * or since the last such line (outputPercentRemaining, which also sets currentTask and percentDone; clearCurrentTask
 * at the end). The terrain workers (gen_pool.c) are told the chunks a few dozen ahead, as world_request_chunks tells
 * them; the order the chunks are loaded and populated in is the loop's. These chunks stay: canDropChunk never lets
 * the spawn chunks go, and the rest leave at the first saveAllChunks that finds no player's map holding them. */
static void sv_initial_world_chunk_load(World *w) {
    sv_user_message("menu.generatingTerrain");
    sv_log("Preparing start region for level 0");
    int sx, sy, sz;
    world_spawn_point(w, &sx, &sy, &sz);
    int order[625][2], n = 0;
    for (int i = -192; i <= 192; i += 16)
        for (int j = -192; j <= 192; j += 16) { order[n][0] = (sx + i) >> 4; order[n][1] = (sz + j) >> 4; n++; }
    if (w->generator) gen_prefetch_round(w->generator);
    int ahead = 0, done = 0;
    int64_t last = util_wall_millis();
    double drawn = net_time();
    for (int k = 0; k < n && !g_server.stopping; k++) {
        for (; w->generator && ahead < n && ahead < k + 40; ahead++) world_prefetch_chunk(w, order[ahead][0], order[ahead][1]);
        int64_t now = util_wall_millis();
        if (now - last > 1000) {
            g_server.current_task = "Preparing spawn area";
            g_server.percent_done = done * 100 / 625;
            sv_log("%s: %d%%", g_server.current_task, g_server.percent_done);
            last = now;
        }
        /* Minecraft.launchIntegratedServer redraws its loading screen every 200 ms meanwhile */
        if (net_time() - drawn >= 0.2) { sv_user_message("menu.generatingTerrain"); drawn = net_time(); }
        ++done;
        world_get_chunk(w, order[k][0], order[k][1]);
    }
    g_server.current_task = NULL;   /* clearCurrentTask */
    g_server.percent_done = 0;
}

/* [gui] Minecraft.isDemo for the next integrated server (IntegratedServer's constructor: setDemo(mc.isDemo())) */
static int s_demo_next;
void server_set_demo(int on) { s_demo_next = on != 0; }

/* MinecraftServer.main: --bonusChest, --singleplayer <owner>, --universe <dir> (the AnvilSaveConverter's folder) */
static int s_bonus_chest_next;
static char s_owner_next[17], s_universe_next[1024];
void server_set_bonus_chest(int on) { s_bonus_chest_next = on != 0; }
void server_set_owner(const char *name) { snprintf(s_owner_next, sizeof s_owner_next, "%s", name ? name : ""); }
void server_set_universe(const char *dir) { snprintf(s_universe_next, sizeof s_universe_next, "%s", dir ? dir : ""); }

/* [gui] WorldServerDemo: WorldInfo.populateFromWorldSettings(DEMO_WORLD_SETTINGS) whatever level.dat said - the
 * seed "North Carolina".hashCode(), survival, structures, not hardcore, the default world type, no commands */
static void sv_demo_world_info(World *w) {
    int64_t seed = (int64_t)java_string_hash("North Carolina");
    int regen = w->info.seed != seed || strcmp(w->info.generator_name, "default") || w->info.generator_options[0] ||
                !w->info.map_features;
    w->info.seed = seed;
    w->info.game_type = 0;
    w->info.map_features = 1;
    w->info.hardcore = 0;
    snprintf(w->info.generator_name, sizeof w->info.generator_name, "default");
    w->info.generator_options[0] = 0;
    w->info.allow_commands = 0;
    if (regen) {
        gen_destroy(w->generator);
        w->generator = gen_create(w->info.generator_name, w->info.generator_options, w->info.seed, 0, w->info.map_features);
    }
    world_save_info(w->dir, &w->info);   /* the level.dat the Nether and the End are opened from says the same */
}

int server_start_split(Game *g, const char *world_dir, const char *level_name, const WorldSettings *ws,
                       char *err, size_t errlen) {
    if (g_server.running) { snprintf(err, errlen, "already running"); return -1; }
    if (!g || !world_dir || !world_dir[0]) { snprintf(err, errlen, "no world directory"); return -1; }
    sv_user_message("menu.loadingLevel");      /* MinecraftServer.loadAllWorlds */
    World *w = world_open(world_dir, 0);
    if (!w) {
        if (!ws) { snprintf(err, errlen, "no readable level.dat in %s", world_dir); return -1; }
        w = world_create_with(world_dir, level_name && level_name[0] ? level_name : "World", ws);
        if (!w) { snprintf(err, errlen, "could not create the world in %s", world_dir); return -1; }
    }
    if (s_demo_next) sv_demo_world_info(w);
    conns_release();                   /* no connection is left; the list goes with the rest */
    memset(&g_server, 0, sizeof g_server);
    sv_worlds_bind();
    jr_seed(&g_server.rand, util_wall_millis() * 1000003LL);   /* MinecraftServer.random = new Random() */
    g_player_potion_metadata_hook = sv_player_potion_metadata;
    g_server.g = g;
    g_server.demo = s_demo_next;
    g_server.dedicated = 0;
    g_server.running = 1;                 /* running without a listener: server_accept_local is the only door */
    g_server.max_players = 8;
    /* IntegratedPlayerList's 10, immediately replaced by the client's render distance (sv_sync_view_distance) */
    g_server.view_distance = g_options.render_distance < 3 ? 3 : g_options.render_distance > g_view_max ? g_view_max : g_options.render_distance;
    g_server.compression_threshold = 256;
    g_server.build_limit = 256;
    g_server.op_level = 4;
    g_server.game_type_override = -1;     /* the world's own game type (WorldInfo.getGameType) */
    g_server.commands_allowed_for_all = 0;
    g_server.allow_flight = 1;
    g_server.pvp = 1;
    g_server.allow_nether = 1;
    g_server.lan_public = 0;              /* IntegratedServer.getPublic: not until shareToLAN */
    g_server.player_idle_timeout = 0;
    snprintf(g_server.owner, sizeof g_server.owner, "%s", g_net.username[0] ? g_net.username : "Player");
    snprintf(g_server.data_dir, sizeof g_server.data_dir, "%s", g->game_dir);
    snprintf(g_server.world_dir, sizeof g_server.world_dir, "%s", world_dir);
    sv_usercache_load();                  /* Minecraft.launchIntegratedServer: <gameDir>/usercache.json */
    snprintf(g_server.motd, sizeof g_server.motd, "%s - %s", g_server.owner, w->info.level_name);
    w->game = g;
    world_session_lock(w);
    if (!net_translate) net_translate = i18n;
    sv_install_world(0, w, 1);
    sv_window_hooks_install();
    sv_event_hooks_install();
    sv_scoreboard_hooks_install();
    /* MinecraftServer.loadAllWorlds: the Nether and the End are WorldServerMulti from the start */
    sv_world_open(-1);
    sv_world_open(1);
    net_local_endpoint = server_accept_local;   /* the door the host's client comes in through */
    sv_initial_world_chunk_load(w);             /* IntegratedServer.loadAllWorlds ends with it */
    sv_log("Started the integrated server for \"%s\"", w->info.level_name);
    mods_event_server(1, w->info.level_name);   /* FMLServerStartedEvent */
    return 0;
}

/* every integrated server is the split one now: the dedicated server is the only other shape (server.h) */
int server_is_split(void) { return g_server.running && !g_server.dedicated; }

/* WorldServer.saveAllChunks, the end of it: in every world, each loaded chunk no player's map holds is queued for
 * unloading (in loadedChunks' order). Saving runs it - the autosave every 900 ticks, the pause, /save-all - unless
 * saving is off (canSave), which /save-all lifts for itself. */
void sv_queue_unwatched_chunks(void) {
    for (int i = 0; i < SV_MAX_WORLDS; i++) if (g_server.worlds[i]) sv_chunkmap_queue_unwatched(g_server.worlds[i]);
}

/* IntegratedServer.tick: while the game is paused only the network runs, so a player who opens the world to LAN
 * later still gets in, and the world stands still exactly as single player expects. The transition into paused
 * saves, as vanilla's "Saving and pausing game..." does. */
static void sv_set_paused_now(int paused) {
    if (g_server.paused == !!paused) return;
    g_server.paused = !!paused;
    if (!g_server.paused) return;
    sv_log("Saving and pausing game...");
    sv_save_all_players();
    sv_save_level_data();
    for (int i = 0; i < SV_MAX_WORLDS; i++) if (g_server.world_owned[i] && g_server.worlds[i]) world_save_all(g_server.worlds[i]);
    if (!g_server.saving_disabled) sv_queue_unwatched_chunks();
}

/* Called by the client every tick. With a thread this only records the wish; the thread does the saving, because
 * the saving is the server's own work and must not run on the client's thread. */
void server_set_paused(int paused) {
    if (!server_is_split()) return;
    g_server.pause_request = !!paused;
    if (!g_server.thread) sv_set_paused_now(paused);
}

/* ================================================================== MinecraftServer lifecycle (dedicated)
 * DedicatedServer.init: read server.properties (creating it on the first run), check eula.txt, load the operator,
 * whitelist and ban lists, load or create the world named by level-name, then bind the listening socket.
 * server_main.c owns main(), the console and the tick loop; everything that has to reach the statics above lives
 * here, beside the integrated server's version of the same thing. */

/* WorldInfo's seed from the level-seed property (DedicatedServer.init): empty is random, a number is used as is
 * (except 0), anything else is its String.hashCode(). */
static int64_t seed_from_property(const char *s) {
    if (!s || !s[0]) {
        JRandom r;
        jr_seed(&r, (int64_t)util_wall_millis() * 1000003LL + 42LL);
        return jr_next_long(&r);
    }
    char *end = NULL;
    long long v = strtoll(s, &end, 10);
    if (end && !*end && v != 0) return (int64_t)v;
    return (int64_t)java_string_hash(s);
}

/* WorldType.parseWorldType: the name as the generator registry spells it, else "default" */
static const char *world_type_from_property(const char *s) {
    static const char *const TYPES[] = {"default", "flat", "largeBiomes", "amplified", "customized",
                                        "debug_all_block_states", "default_1_1"};
    for (int i = 0; i < (int)(sizeof TYPES / sizeof TYPES[0]); i++) {
        const char *t = TYPES[i];
        size_t n = strlen(t);
        if (strlen(s) == n) {
            size_t k = 0;
            while (k < n && (s[k] | 32) == (t[k] | 32)) k++;
            if (k == n) return t;
        }
    }
    return "default";
}

int server_start_dedicated(Game *g, const char *dir, const char *level, int port, char *err, size_t errlen) {
    if (g_server.running) { snprintf(err, errlen, "already running"); return -1; }
    dir_create_all(dir);
    ServerProps props;
    char path[1200];
    snprintf(path, sizeof path, "%s/server.properties", dir);
    /* MinecraftServer.main checks eula.txt before the server exists (nothing else is read or written first): not
     * accepted, it logs the line below, writes the file again with eula=false and returns */
    if (!sv_eula_check(dir)) {
        sv_log_thread("main", "INFO", "You need to agree to the EULA in order to run the server. Go to eula.txt for more info.");
        sv_eula_create(dir);
        if (errlen) err[0] = 0;
        return -2;
    }
    conns_release();                   /* no connection is left; the list goes with the rest */
    memset(&g_server, 0, sizeof g_server);
    sv_worlds_bind();
    jr_seed(&g_server.rand, util_wall_millis() * 1000003LL);   /* MinecraftServer.random = new Random() */
    g_player_potion_metadata_hook = sv_player_potion_metadata;
    snprintf(g_server.data_dir, sizeof g_server.data_dir, "%s", dir);
    sv_props_load(&props, path);
    if (level && level[0]) snprintf(props.level_name, sizeof props.level_name, "%s", level);
    if (port >= 0) props.server_port = port;
    /* Mojang session authentication needs sessionserver.mojang.com and is not implemented (server.h), so an
     * online-mode server would let anybody in under any name.  Refuse rather than pretend. */
    if (props.online_mode) {
        snprintf(err, errlen, "online-mode=true is not supported: SlopCraft has no Mojang authentication. "
                              "Set online-mode=false in server.properties (players are then identified by name only).");
        return -1;
    }
    g_server.props = props;
    g_server.dedicated = 1;
    g_server.g = g;
    g_server.max_players = props.max_players > 0 ? props.max_players : 1;
    g_server.view_distance = props.view_distance;
    g_server.compression_threshold = props.network_compression_threshold;
    g_server.online_mode = 0;
    g_server.allow_flight = props.allow_flight;
    g_server.pvp = props.pvp;
    g_server.spawn_animals = props.spawn_animals;
    g_server.spawn_npcs = props.spawn_npcs;
    g_server.spawn_monsters = props.spawn_monsters;   /* [mobs agent] setAllowedSpawnTypes(allowSpawnMonsters(), ...) */
    g_server.allow_nether = props.allow_nether;
    g_server.command_blocks = props.enable_command_block;
    g_server.hardcore = props.hardcore;
    g_server.build_limit = props.max_build_height;
    g_server.spawn_protection = props.spawn_protection;
    g_server.player_idle_timeout = props.player_idle_timeout;
    g_server.game_type_override = props.gamemode;
    g_server.force_gamemode = props.force_gamemode;
    g_server.op_level = props.op_permission_level;
    g_server.whitelist_enforced = props.white_list;
    g_server.commands_allowed_for_all = 0;         /* ops.json decides on a dedicated server */
    g_server.lan_public = 1;
    g_server.demo = s_demo_next;                   /* MinecraftServer.isDemo: DemoPlayerInteractionManager */
    snprintf(g_server.owner, sizeof g_server.owner, "%s", s_owner_next);   /* getServerOwner (isSinglePlayer) */
    snprintf(g_server.motd, sizeof g_server.motd, "%s", props.motd);
    snprintf(g_server.resource_pack_url, sizeof g_server.resource_pack_url, "%s", props.resource_pack);
    snprintf(g_server.resource_pack_hash, sizeof g_server.resource_pack_hash, "%s", props.resource_pack_sha1);
    sv_userlists_load();
    if (!net_translate) net_translate = i18n;
    snprintf(g_server.props_path, sizeof g_server.props_path, "%s", path);
    int64_t started_ns = (int64_t)(net_time() * 1.0e9);   /* DedicatedServer.init: System.nanoTime() before the world */

    /* the world lives in <universe>/<level-name>, as it does for a vanilla dedicated server (not under saves/);
     * the universe is the server directory unless --universe named another */
    char wdir[1200];
    if (s_universe_next[0]) dir_create_all(s_universe_next);
    snprintf(wdir, sizeof wdir, "%s/%s", s_universe_next[0] ? s_universe_next : dir, props.level_name);
    snprintf(g_server.world_dir, sizeof g_server.world_dir, "%s", wdir);
    World *w = world_open(wdir, 0);
    if (!w) {
        WorldSettings ws;
        memset(&ws, 0, sizeof ws);
        ws.seed = seed_from_property(props.level_seed);
        ws.game_type = props.gamemode;
        ws.hardcore = props.hardcore;
        ws.allow_commands = 0;
        ws.map_features = props.generate_structures;
        ws.bonus_chest = s_bonus_chest_next;       /* enableBonusChest, for a new world only */
        ws.generator = world_type_from_property(props.level_type);
        ws.generator_options = props.generator_settings;
        sv_log("Preparing level \"%s\"", props.level_name);
        w = world_create_with(wdir, props.level_name, &ws);
        if (!w) { snprintf(err, errlen, "could not create the world in %s", wdir); return -1; }
    } else {
        sv_log("Preparing level \"%s\"", w->info.level_name);
    }
    if (s_demo_next) sv_demo_world_info(w);       /* WorldServerDemo, whatever level.dat said */
    w->info.difficulty = props.difficulty;
    if (props.hardcore) w->info.hardcore = 1;
    w->game = g;
    w->listener_ctx = g;
    world_session_lock(w);
    g->world = w;
    g->player = NULL;
    sv_install_world(0, w, 1);

    /* MinecraftServer.applyServerIconToResponse: server-icon.png beside server.properties, 64x64 */
    {
        char icon[1200];
        snprintf(icon, sizeof icon, "%s/server-icon.png", dir);
        if (file_exists(icon) && !sv_load_favicon(icon)) sv_warn("Couldn't load server icon %s", icon);
    }
    if (server_listen(props.server_ip, props.server_port, err, errlen) != 0) {
        g_server.g = NULL;
        sv_uninstall_world(0);
        return -1;
    }
    sv_window_hooks_install();
    sv_event_hooks_install();
    sv_scoreboard_hooks_install();
    sv_world_open(-1);                    /* MinecraftServer.loadAllWorlds: all three, from the start */
    sv_world_open(1);
    sv_initial_world_chunk_load(w);       /* loadAllWorlds ends with it, the listener already bound */
    sv_log("Done (%.3fs)! For help, type \"help\" or \"?\"", (double)((int64_t)(net_time() * 1.0e9) - started_ns) / 1.0e9);
    sv_remote_start(path);                /* the query and RCON listeners and the hang watchdog (server_rcon.c) */
    return 0;
}

/* MinecraftServer.updateTimeLightAndEntities for one WorldServer: the same world work game.c does on the host's
 * thread, minus everything that belongs to a client (rendering, particles, the local player). Used for the
 * dedicated server's overworld and, on an integrated server, for the Nether and the End - the worlds the server
 * opened for itself, which no client is ticking. */
static void svt_mark(int phase);
enum { SVT_NET, SVT_WORLDS, SVT_WTICK, SVT_RANDOM, SVT_ENTITIES, SVT_TILES, SVT_TRACK, SVT_CHUNKS, SVT_COUNT };

void sv_tick_world(Game *g, World *w) {
    if (!w) return;
    mods_event_world_tick(w, 0);        /* FMLCommonHandler.onPreWorldTick */
    svt_mark(SVT_WORLDS);
    /* DerivedWorldInfo: the clock and the weather flags belong to the overworld, so take them before ticking. The
     * strengths are the world's own (World.rainingStrength): World.updateWeather steps them from those flags where
     * there is sky light, and leaves the Nether's and the End's as they were opened (world_initial_weather). */
    if (w->derived_from) {
        World *base = w->derived_from;
        w->info.world_time = base->info.world_time;
        w->info.total_time = base->info.total_time;
        w->info.raining = base->info.raining;
        w->info.thundering = base->info.thundering;
    }
    /* WorldServer.tick's super.tick(): World.updateWeather comes first, ahead of the sleep check and the spawner */
    world_update_weather(w);
    sv_weather_broadcast(w);              /* WorldServer.updateWeather's packets (server_players.c) */
    /* WorldServer.tick: once every player in the world has slept its hundred ticks the night is over - morning
     * (when the daylight cycle runs) and everyone wakes. The clients get the new clock straight away. */
    if (!w->derived_from && server_all_players_asleep(w)) {
        if (gamerule_int(w, "doDaylightCycle", 1)) {
            int64_t t = w->info.world_time + 24000;
            w->info.world_time = t - t % 24000;
        }
        server_wake_all_players(w);
        sv_broadcast_time();
    }
    /* WorldServer.tick: findChunksForSpawning before the clock moves (getWorldTotalTime() % 400 == 0 is the old
     * time), the scheduled ticks and the random ticks [mobs agent] */
    world_spawn_tick(w);
    /* WorldServer.tick: chunkProvider.tick() after the mob spawner, before the clock and the scheduled ticks - the
     * chunks queued since the last tick and not asked for since go, up to 100, unless saving is off */
    if (!g_server.saving_disabled) world_unload_queued(w);
    world_tick_after_weather(w);
    svt_mark(SVT_WTICK);
    /* WorldServer.updateBlocks: playerCheckLight at one of the world's players picked at random (World.
     * playerEntities, in the order they came into the world), then PlayerChunkMap.getChunkIterator's chunks */
    {
        Entity *pl[SERVER_MAX_PLAYERS];
        int np = 0;
        for (int i = 0; i < world_entity_count(w) && np < SERVER_MAX_PLAYERS; i++) {
            Entity *e = world_entity_at(w, i);
            if (e->kind == ENT_PLAYER && !e->isDead) pl[np++] = e;
        }
        if (np > 0) {
            Entity *pick = pl[jr_next_int_n(&w->rand, np)];
            world_check_light_near(w, pick->posX, pick->posY, pick->posZ);
        }
        Chunk **chunks;
        int nc = sv_chunkmap_tick_chunks(w, &chunks);
        world_update_blocks_chunks(w, chunks, nc, sv_bus_yield);
        free(chunks);
    }
    svt_mark(SVT_RANDOM);
    /* WorldServer.tick: playerChunkMap.tick() right after updateBlocks, before the villages and the entities - the
     * chunks it loads (to its time budget, sv_chunk_budget) are in the world for this tick's entity pass */
    commands_profiler_start("chunkMap");   /* the Profiler section vanilla gives it, inside the world's "tick" */
    for (int i = 0; i < SV_MAX_WORLDS; i++) {
        if (g_server.worlds[i] != w) continue;
        sv_chunkmap_tick(w, sv_chunk_budget(i));
        break;
    }
    commands_profiler_end();
    svt_mark(SVT_CHUNKS);
    /* WorldServer.tick: villageCollection.tick and villageSiege.tick after updateBlocks and the chunk map, before
     * sendQueuedBlockEvents [mobs agent] */
    village_tick(w);
    /* "portalForcer": worldTeleporter.removeStalePortalLocations(getTotalWorldTime()), every tick */
    dimension_remove_stale_portals(w, w->derived_from ? w->derived_from->info.total_time : w->info.total_time);
    world_send_queued_block_events(w);
    /* WorldServer.updateEntities: a world nobody is in stops updating its entities and tile entities 300 ticks
     * after the last player left, until one comes back or something arrives through a portal
     * (resetUpdateEntityTick). Mob spawning and the villages belong to WorldServer.tick and go on. */
    int has_player = 0;
    for (int i = 0; i < world_entity_count(w) && !has_player; i++) {
        Entity *e = world_entity_at(w, i);
        if (e->kind == ENT_PLAYER && !e->isDead) has_player = 1;
    }
    int entities_idle = 0;
    /* Forge's WorldServer.updateEntities: a world with forced chunks (ForgeChunkManager) never goes idle */
    if (has_player || w->forced_count) w->update_entity_tick = 0;
    else if (w->update_entity_tick++ >= 300) entities_idle = 1;
    /* [particles] WorldServer.tickPlayers, before the regular entities: EntityPlayerMP.onUpdate sends what its
     * entityRemoveQueue gathered since the last one (the previous tick's deaths and untracking) */
    for (int i = 0; i < g_server.player_count; i++) {
        ServerPlayer *sp = g_server.players[i];
        if (sv_player_in_world(sp, w)) sv_track_flush_removals(sp);
    }
    if (!entities_idle) world_update_entities(w);
    /* EntityPlayerMP.onUpdate, which WorldServer.tickPlayers runs for every player in World.playerEntities (a world with
     * a player in it, dead or not, never goes idle in vanilla): the open container's detectAndSendChanges and its
     * canInteractWith, after this tick's item pickups (entity_player_tick_extras, above). Vanilla picks items up in
     * onUpdateEntity while it handles the movement packet, so a pickup goes to the client in the tick it happened.
     * Run from NetHandlerPlayServer.update instead - before the worlds - a pickup waited for the next tick, and a
     * CPacketClickWindow of that tick got there first: the click's detectAndSendChanges runs with
     * isChangingQuantityOnly, which records the new stack as sent without sending it. The client never saw the
     * item, and the slot it thought empty held it on the server from then on - an Eye of Ender used from a slot
     * the server had a flower in did nothing (and later turned into the flower), a block placed from one vanished. */
    for (int i = g_server.player_count - 1; i >= 0; i--) {
        ServerPlayer *sp = g_server.players[i];
        if (sv_player_in_world(sp, w)) sv_window_tick(sp);
    }
    svt_mark(SVT_ENTITIES);
    if (!entities_idle) {
        tile_entities_tick(w);   /* furnaces included, in World.tickableTileEntities order */
        if (g_mods_tile_tick_hook) g_mods_tile_tick_hook(w);   /* mods.h: the mods' ITickable tiles */
    }
    svt_mark(SVT_TILES);
    mods_event_world_tick(w, 1);        /* FMLCommonHandler.onPostWorldTick */
}

/* FML's ServerTickEvent around MinecraftServer.tick, on whichever thread runs the server's tick: START before the
 * network and the worlds, END after the trackers. Paired: an END is only posted for a tick whose START was. */
static int g_sv_tick_event_open;
static void sv_tick_event(int phase) {
    if (phase == 0) {
        if (g_sv_tick_event_open || !g_server.worlds[0] || g_server.paused) return;
        g_sv_tick_event_open = 1;
    } else {
        if (!g_sv_tick_event_open) return;
        g_sv_tick_event_open = 0;
    }
    mods_event_server_tick(phase);
}

/* the Nether and the End of an integrated server: nobody else ticks them, so the host's tick does (as vanilla's
 * server thread ticks every WorldServer in turn). A dimension nobody is in still ticks; it simply has no chunks. */
static void sv_tick_extra_worlds(Game *g) {
    for (int i = 0; i < SV_MAX_WORLDS; i++) {
        World *w = g_server.worlds[i];
        if (!w || !g_server.world_owned[i]) continue;
        commands_tick_server(g, w);      /* gameLoopFunction, before the world ticks (MinecraftServer.tick) */
        commands_profiler_start(w->info.level_name[0] ? w->info.level_name : "world");   /* getWorldInfo().getWorldName() */
        commands_profiler_start("tick");
        sv_tick_world(g, w);
        commands_profiler_end();
        commands_profiler_end();
    }
    /* MinecraftServer.tick: saveAllWorlds(true) every 900 ticks, a slice at a time over the ticks that follow.
     * For a split world the server owns the autosave outright (the client's run_tick_body leaves it alone,
     * because its own world is remote); for a shared world game.c is already doing it for worlds[0]. */
    if (server_is_split() && !g_server.saving_disabled) {
        if (g_server.saving) {
            int busy = 0;
            for (int i = 0; i < SV_MAX_WORLDS; i++) {
                World *w = g_server.worlds[i];
                if (!w || !g_server.world_owned[i]) continue;
                world_save_incremental(w, i == 0 ? 0.004 : 0.002);
                if (w->save_cursor != 0) busy = 1;
            }
            if (!busy) g_server.saving = 0;
        } else if (++g_server.autosave_timer >= 900) {
            g_server.autosave_timer = 0;
            g_server.saving = 1;
            sv_save_all_players();
            sv_save_level_data();
            sv_queue_unwatched_chunks();
        }
    } else if (g->saving) {
        for (int i = 1; i < SV_MAX_WORLDS; i++)
            if (g_server.worlds[i] && g_server.world_owned[i]) world_save_incremental(g_server.worlds[i], 0.002);
    }
}

/* MinecraftServer.tick for the dedicated server. */
void server_dedicated_tick(Game *g) {
    World *w = g_server.worlds[0];
    if (!w) return;
    server_tick_pre(g);
    commands_tick_server(g, w);             /* gameLoopFunction */
    /* the Profiler's root.levels.<world>.tick, as sv_one_tick and sv_tick_extra_worlds give the integrated server */
    commands_profiler_start("root");
    commands_profiler_start("levels");
    for (int i = 0; i < SV_MAX_WORLDS; i++) {
        World *tw = i == 0 ? w : g_server.world_owned[i] ? g_server.worlds[i] : NULL;
        if (!tw) continue;
        commands_profiler_start(tw->info.level_name[0] ? tw->info.level_name : "world");
        commands_profiler_start("tick");
        sv_tick_world(g, tw);
        commands_profiler_end();
        commands_profiler_end();
    }
    commands_profiler_end();
    commands_profiler_end();
    server_tick_post(g);
    /* MinecraftServer.tick: saveAllWorlds(true) every 900 ticks, spread over the ticks that follow */
    if (g_server.saving_disabled) g->saving = 0;
    else if (g->saving) {
        for (int i = 1; i < SV_MAX_WORLDS; i++) if (g_server.world_owned[i]) world_save_incremental(g_server.worlds[i], 0.002);
        world_save_incremental(w, 0.004);
        if (w->save_cursor == 0) g->saving = 0;
    } else if (++g->autosave_timer >= 900) {
        g->autosave_timer = 0;
        g->saving = 1;
        sv_save_all_players();
        sv_save_level_data();
        sv_queue_unwatched_chunks();
    }
    g->ticks++;
}

void server_stop(void) {
    if (!g_server.running && !g_server.worlds[0]) return;
    mods_event_server(0, NULL);    /* FMLServerStoppingEvent, while everything is still standing */
    server_thread_stop();          /* nothing below may run while the server thread still owns the worlds */
    g_server.stopping = 1;
    sv_log("Stopping server");         /* MinecraftServer.stopServer */
    sv_lan_stop();                     /* ThreadLanServerPing.interrupt, before g_server is cleared */
    sv_log("Saving players");          /* saveAllPlayerData + removeAllPlayers: each player is saved as it leaves */
    for (int i = g_server.conn_count - 1; i >= 0; i--)
        if (g_server.conns[i]->state == SVC_PLAY) sv_disconnect_tr(g_server.conns[i], "multiplayer.disconnect.server_shutdown");
    server_flush_all();
    server_close_listener();           /* drops the connections, which logs the players out and saves them */
    sv_window_hooks_remove();
    sv_event_hooks_remove();
    sv_scoreboard_hooks_remove();
    /* saveAllWorlds(false): one line per world, in the server's world order (DimensionType.getName) */
    sv_log("Saving worlds");
    for (int i = 0; i < SV_MAX_WORLDS; i++) {
        World *w = g_server.worlds[i];
        if (!w) continue;
        const ModDimensionDef *md = w->dimension == 0 || w->dimension == -1 || w->dimension == 1 ? NULL
                                                                                                : mods_dimension_by_id(w->dimension);
        const char *type = w->dimension == 0 ? "overworld" : w->dimension == -1 ? "the_nether" : w->dimension == 1 ? "the_end"
                         : md ? md->name : "overworld";
        sv_log("Saving chunks for level '%s'/%s", w->info.level_name, type);
    }
    /* the Nether and the End first: they are the server's own (saved and closed here), and they read the
     * overworld's WorldInfo, which is still standing at this point */
    for (int i = SV_MAX_WORLDS - 1; i >= 0; i--) sv_uninstall_world(i);   /* the mod dimensions too (slots 3 up) */
    /* The DragonFightManager went with the End's WorldServer: the next server builds a new one, whose
     * scanForLegacyFight is true again. Without this a world deleted and created again under the same folder name
     * in one run skipped the scan, read "no DragonKilled" from its new level.dat as dragonKilled = previouslyKilled =
     * true, and never got a dragon or an exit portal. */
    dragon_fight_free(NULL);
    free(g_server.status_players_json);
    free(g_server.favicon);
    sv_userlists_free();
    conns_release();                   /* no connection is left; the list goes with the rest */
    memset(&g_server, 0, sizeof g_server);
    sv_worlds_bind();
    net_local_endpoint = NULL;
}

/* game.c, at the start of run_tick: accept and read everything waiting, then NetHandlerPlayServer.update */
void server_tick_pre(Game *g) {
    if (!g_server.running || g_server.g != g || g_server.thread) return;   /* threaded: the thread owns the tick */
    /* MinecraftServer.tick's Profiler, as sv_one_tick has it: /debug start takes effect here, and the sections are
     * root.connection now and root.levels in server_tick_post (it was never switched on without the thread) */
    commands_profiler_tick_start();
    commands_profiler_start("root");
    sv_tick_event(0);
    commands_profiler_start("connection");
    sv_tick_network_and_players(g);
    commands_profiler_end();
    commands_profiler_end();
}

/* NetworkSystem.networkTick + NetHandlerLoginServer.update + NetHandlerPlayServer.update for everybody: the half
 * of MinecraftServer.tick that runs before the worlds. */
static void sv_tick_network_and_players(Game *g) {
    (void)g;
    if (!g_server.worlds[0]) return;
    server_network_tick();
    for (int i = g_server.conn_count - 1; i >= 0; i--) {
        ServerConn *c = g_server.conns[i];
        if (c->state == SVC_LOGIN && !c->conn.closed) sv_login_tick(c);
        else if (c->fml && !c->player) fml_server_tick(c);   /* [fgmisc] FML's handshake's timeout */
    }
    /* IntegratedServer.tick while paused: the network only, so the world stands still */
    if (g_server.paused) {
        server_flush_all();
        sv_drop_closed_conns();
        return;
    }
    sv_players_tick();
    if (g_portal_server_tick_hook) g_portal_server_tick_hook();   /* portal.h: the clients' copies of the portal sets */
    sv_drop_closed_conns();
}

void (*g_portal_server_tick_hook)(void);

/* game.c, at the end of run_tick: EntityTracker.tick and PlayerChunkMap.tick, then flush */
void server_tick_post(Game *g) {
    if (!g_server.running || g_server.g != g || g_server.thread) return;
    commands_profiler_start("root");
    commands_profiler_start("levels");
    sv_tick_worlds_and_trackers(g);
    commands_profiler_end();
    sv_tick_event(1);
    commands_profiler_end();
}

/* IntegratedServer.tick: "Changing view distance to N, from M" - the server sends what the client is drawing.
 * g_options.render_distance is one int the client writes when the option changes and this reads once a tick;
 * vanilla reads mc.gameSettings.renderDistanceChunks across the same two threads for the same reason. */
static void sv_sync_view_distance(void) {
    int want = g_options.render_distance;
    if (want < 3) want = 3;
    if (want > g_view_max) want = g_view_max;   /* PlayerChunkMap's 32, or what a mod raised it to (options.h) */
    if (want == g_server.view_distance) return;
    sv_log("Changing view distance to %d, from %d", want, g_server.view_distance);
    g_server.view_distance = want;
    for (int i = 0; i < SV_MAX_WORLDS; i++) {
        if (!g_server.worlds[i]) continue;
        sv_chunkmap_set_view(g_server.worlds[i], want);
        sv_track_set_view(g_server.worlds[i], want);
    }
}

/* PlayerChunkMap.tick's chunk-loading budget, in seconds. Vanilla's is "System.nanoTime() + 50000000L" - a whole
 * tick - alongside its count of 49; a chunk provider that is behind is what a vanilla server spends its tick on,
 * and the tick it is spending is 50 ms long. That is what the server thread gets here, because the thread exists
 * precisely so that a long tick is not a long frame (server.h). Without the thread the same tick runs between two
 * swaps, where 50 ms of generation is half a second of frozen picture across the ten-tick backlog, so that shape
 * keeps a fifth of it and falls behind the world instead of stopping it - the trade --no-server-thread is for. The
 * dedicated server has no frame to protect and gets the whole tick like vanilla's does.
 * The extra dimensions get a fifth either way: nobody is looking at them.
 * SC_CHUNK_BUDGET_MS overrides the overworld's figure, which is how the two were measured against each other, and the
 * other dimensions' too: a budget no chunk load exhausts makes the order chunks are generated in the same from one
 * run to the next, which is what comparing two worlds generated by two builds needs. */
static double sv_chunk_budget(int world_index) {
    static double override_s = -1.0;
    if (override_s < 0.0) {
        const char *e = getenv("SC_CHUNK_BUDGET_MS");
        override_s = e ? atof(e) / 1000.0 : 0.0;
    }
    if (override_s > 0.0) return override_s;
    /* PlayerChunkMap.tick: 50 ms (and 49 chunks) for every world, the Nether and the End as much as the overworld.
     * The frame loop is the only shape that cannot afford a whole tick of it: the dedicated server has no frame at
     * all, and the server thread's frame is on the other side of the pipe. */
    int on_frame_loop = !g_server.thread && !g_server.dedicated;
    (void)world_index;
    return on_frame_loop ? 0.010 : 0.050;
}

/* SC_TICKLOG=1 with the server on its own thread: once a second, that thread's tick split by phase (avg/max ms per
 * tick) - the network and players, the worlds' own ticks, the entity tracker and the PlayerChunkMap - and, with
 * mods, how long the client's thread spent waiting for the bus lock the server holds across its tick. */
static int svt_enabled = -1;
static double svt_cur[SVT_COUNT], svt_sum[SVT_COUNT], svt_max[SVT_COUNT], svt_tick_sum, svt_tick_max, svt_window, svt_last;
static double svt_cpu0;
static int svt_ticks;
static void svt_mark(int phase) {
    if (svt_enabled <= 0) return;
    double now = net_time();
    svt_cur[phase] += now - svt_last;
    svt_last = now;
}
static void svt_begin(void) {
    if (svt_enabled < 0) svt_enabled = getenv("SC_TICKLOG") != NULL;
    if (svt_enabled <= 0) return;
    memset(svt_cur, 0, sizeof svt_cur);
    svt_last = net_time();
}
static void svt_finish(void) {
    if (svt_enabled <= 0) return;
    double total = 0;
    for (int i = 0; i < SVT_COUNT; i++) {
        total += svt_cur[i];
        svt_sum[i] += svt_cur[i];
        if (svt_cur[i] > svt_max[i]) svt_max[i] = svt_cur[i];
    }
    svt_tick_sum += total;
    if (total > svt_tick_max) svt_tick_max = total;
    svt_ticks++;
    double now = net_time();
    if (svt_window == 0) { svt_window = now; svt_cpu0 = net_thread_cpu_seconds(); }
    if (now - svt_window < 1.0) return;
    double cpu = net_thread_cpu_seconds();
    double ws, wm, pw;
    int wn, ph, ps, pwn, pm, pd;
    mods_lock_client_waits(&ws, &wm, &wn);
    gen_pool_stats(g_server.worlds[0] ? g_server.worlds[0]->generator : NULL, &ph, &ps, &pwn, &pm, &pd, &pw);
    static const char *const names[SVT_COUNT] = { "net", "other", "worldTick", "randomTicks", "entities", "tiles",
                                                  "track", "chunks" };
    char buf[512];
    int o = 0;
    for (int i = 0; i < SVT_COUNT; i++)
        o += snprintf(buf + o, sizeof buf - (size_t)o, " %s %.2f/%.2f", names[i], svt_sum[i] / svt_ticks * 1e3, svt_max[i] * 1e3);
    log_info("svtick: %d ticks, avg %.2f max %.2f ms, cpu %.0f ms/s | avg/max ms:%s | client bus waits %d, %.2f ms/s, max %.2f ms"
             " | gen pool hit %d stolen %d waited %d (%.1f ms) missed %d dropped %d | sending %.1f ms/s",
             svt_ticks, svt_tick_sum / svt_ticks * 1e3, svt_tick_max * 1e3, (cpu - svt_cpu0) / (now - svt_window) * 1e3, buf, wn,
             ws / (now - svt_window) * 1e3, wm * 1e3, ph, ps, pwn, pw * 1e3, pm, pd, sv_send_seconds / (now - svt_window) * 1e3);
    sv_send_seconds = 0;
    svt_cpu0 = cpu;
    memset(svt_sum, 0, sizeof svt_sum);
    memset(svt_max, 0, sizeof svt_max);
    svt_tick_sum = svt_tick_max = 0;
    svt_ticks = 0;
    svt_window = now;
}

static const char *const DIFFICULTY_NAMES[4] = {"PEACEFUL", "EASY", "NORMAL", "HARD"};   /* EnumDifficulty.toString */

void server_set_difficulty_for_all_worlds(int difficulty) {
    if (!g_server.running) return;
    for (int i = 0; i < SV_MAX_WORLDS; i++) {
        World *w = g_server.worlds[i];
        if (!w) continue;
        w->info.difficulty = w->info.hardcore ? 3 : difficulty & 3;
    }
    /* IntegratedServer.setDifficultyForAllWorlds: the client's WorldInfo too, there and then - without it the
     * IntegratedServer.tick check right after a /difficulty's tick found the client's old difficulty and put it back */
    if (!g_server.dedicated) {
        g_server.client_difficulty = difficulty & 3;
        Game *g = g_server.g;
        if (g && g->world) g->world->info.difficulty = difficulty & 3;
    }
    World *ow = g_server.worlds[0];
    if (!ow) return;
    Buf b = {0};
    pw_u8(&b, ow->info.difficulty);
    pw_bool(&b, ow->info.difficulty_locked);
    sv_send_all(SP_SERVER_DIFFICULTY, &b);
    buf_free(&b);
}

int server_client_difficulty_known(void) { return g_server.client_difficulty_known; }

void server_set_client_difficulty(int difficulty, int locked) {
    g_server.client_difficulty = difficulty & 3;
    g_server.client_difficulty_locked = locked != 0;
    g_server.client_difficulty_known = 1;
}

/* IntegratedServer.tick: the options screen changes the client's own WorldInfo, and the server follows it */
static void sv_sync_difficulty(void) {
    World *ow = g_server.worlds[0];
    if (!g_server.client_difficulty_known || !ow) return;
    int want = g_server.client_difficulty, locked = g_server.client_difficulty_locked;
    if (!ow->info.difficulty_locked && want != ow->info.difficulty) {
        sv_log("Changing difficulty to %s, from %s", DIFFICULTY_NAMES[want], DIFFICULTY_NAMES[ow->info.difficulty & 3]);
        server_set_difficulty_for_all_worlds(want);
    } else if (locked && !ow->info.difficulty_locked) {
        sv_log("Locking difficulty to %s", DIFFICULTY_NAMES[want]);
        for (int i = 0; i < SV_MAX_WORLDS; i++) if (g_server.worlds[i]) g_server.worlds[i]->info.difficulty_locked = 1;
    }
}

static void sv_tick_worlds_and_trackers(Game *g) {
    if (!g_server.worlds[0] || g_server.paused) return;
    if (!g_server.dedicated) { sv_sync_view_distance(); sv_sync_difficulty(); }
    g_server.tick_counter++;
    /* the dimensions the server opened for itself: nobody else ticks them (the dedicated server does it in
     * server_dedicated_tick, before this, so that the tracker below sees the finished tick of every world) */
    if (!g_server.dedicated) sv_tick_extra_worlds(g);
    /* the portals that fired during those ticks, now that nothing is walking an entity list */
    sv_apply_pending_dimension_changes();
    svt_mark(SVT_WORLDS);
    for (int i = 0; i < SV_MAX_WORLDS; i++) {
        if (!g_server.worlds[i]) continue;
        World *tw = g_server.worlds[i];
        commands_profiler_start(tw->info.level_name[0] ? tw->info.level_name : "world");
        commands_profiler_start("tracker");
        sv_track_tick(tw);
        commands_profiler_end();
        commands_profiler_end();
        svt_mark(SVT_TRACK);
        /* the chunk map ran inside the world's own tick (sv_tick_world: every world the server owns, and the
         * dedicated server's overworld); only a world nothing ticks - the tests drive one like that - gets it here */
        if (!g_server.world_owned[i] && !(g_server.dedicated && i == 0)) sv_chunkmap_tick(tw, sv_chunk_budget(i));
        svt_mark(SVT_CHUNKS);
    }
    if (g_server.tick_counter % 20 == 0) sv_broadcast_time();
    /* nanoTimeSinceStatusRefresh: the sample is redrawn every 5 seconds (and at once after a join or a leave) */
    {
        int64_t now_ns = (int64_t)(net_time() * 1e9);
        if (g_server.status_refresh_ns == 0 || now_ns - g_server.status_refresh_ns >= 5000000000LL) {
            sv_refresh_status_players();
            g_server.status_refresh_ns = now_ns ? now_ns : 1;
        }
    }
    /* GuiOverlayDebug's "Local Difficulty" in single player is the integrated server's: its owner's
     * EntityPlayerMP's world, at that player (getDifficultyForLocation(new BlockPos(entityPlayerMP))), whose chunk
     * has the inhabited time a client chunk never gets. Published once a tick for the client's F3 screen. */
    if (!g_server.dedicated) {
        int found = 0;
        for (int i = 0; i < g_server.player_count && !found; i++) {
            ServerPlayer *sp = g_server.players[i];
            if (!sp || !sp->p || !sp->p->e.world || strcmp(sp->name, g_server.owner)) continue;
            Entity *pe = &sp->p->e;
            g_sv_owner_difficulty = difficulty_additional_at(pe->world, floor_i(pe->posX), floor_i(pe->posY), floor_i(pe->posZ));
            found = 1;
        }
        g_sv_owner_difficulty_set = found;
    }
    server_flush_all();
    sv_drop_closed_conns();
}

/* ================================================================== the server thread (server.h)
 * MinecraftServer.run, on a thread of its own, for a split single player. Everything below this line runs on that
 * thread and nothing else does: the worlds, their entities, the PlayerChunkMap, the EntityTracker, the commands
 * remote players type and the saves. The only channel to the client is the NetPipe, whose two queues are taken
 * under its own mutex, plus the three small hand-offs below (stop, pause and shareToLAN), which are single words
 * the client writes and the thread reads at a tick boundary.
 *
 * The client keeps its Timer's ten-tick backlog cap; this loop keeps MinecraftServer.run's two-second one, which
 * is what an overloaded vanilla server does and what the "Can't keep up!" line reports. */
/* the owner's permission level after the client turned cheats on or off (server_set_allow_commands) */
static void sv_perm_refresh(void) {
    sv_run_owner_commands();            /* --exec / script "cmd" lines the client queued (server_exec_as_owner) */
    if (!g_server.perm_refresh) return;
    g_server.perm_refresh = 0;
    for (int i = 0; i < g_server.player_count; i++) sv_update_permission_level(g_server.players[i]);
}

static void sv_one_tick(Game *g) {
    /* before this tick's packets, not only once per pass of the loop: a pass catching up on a backlog (a world
     * being generated) runs many ticks, and a command sent just after the change would be refused in them */
    sv_perm_refresh();
    svt_begin();
    /* [items] MinecraftServer.tick's Profiler sections (/debug): root, connection, levels / <world> / tick, tracker */
    commands_profiler_tick_start();
    commands_profiler_start("root");
    sv_tick_event(0);
    commands_profiler_start("connection");
    sv_tick_network_and_players(g);
    commands_profiler_end();
    svt_mark(SVT_NET);
    commands_profiler_start("levels");
    sv_tick_worlds_and_trackers(g);
    commands_profiler_end();
    svt_mark(SVT_NET);      /* the flush at its end */
    sv_tick_event(1);
    commands_profiler_end();
    svt_finish();
}

/* Lua mods are loaded: the thread holds the mods' tick lock while it runs anything (server_thread_start) */
static int g_sv_holds_bus;

/* server_internal.h: a point inside a tick where the worlds are whole - between two chunks the PlayerChunkMap
 * generated and before each populate one of its loads runs (server_chunks.c), between two chunks of the random-tick pass
 * (world_update_blocks_chunks) - at which a client thread waiting for the tick lock is let in. A tick spent generating
 * terrain is as long as its budget (sv_chunk_budget), the random-tick pass of a world still loading lights each new
 * chunk, and the client's frame would otherwise wait out the whole of either. */
void sv_bus_yield(void) {
    if (g_sv_holds_bus && g_server.thread && net_thread_is_current(g_server.thread)) mods_lock_yield();
}

static void sv_thread_main(void *arg) {
    Game *g = arg;
    int64_t last = util_wall_millis(), carried = 0, last_warning = 0;
    sv_log("Server thread started");
    thread_priority_main();        /* util.h: the tick, above the workers it may wait for (Windows) */
    while (!g_server.thread_stop) {
        if (g_sv_holds_bus) mods_tick_hold();
        /* the two things only this thread may do, asked for by the client between ticks */
        if (g_server.publish_request > 0) {
            char err[256] = "";
            int port = g_server.publish_request == 1 ? 0 : g_server.publish_request;
            /* HttpUtil.getSuitableLanPort threw: vanilla falls back to 25564, but only when it picked the port */
            if (server_listen("", port, err, sizeof err) != 0 && (port != 0 || server_listen("", 25564, err, sizeof err) != 0))
                sv_warn("Open to LAN failed: %s", err);
            else {
                g_server.lan_public = 1;
                if (g_server.commands_allowed_for_all && g_server.worlds[0]) g_server.worlds[0]->info.allow_commands = 1;
                sv_lan_start(g_server.motd, g_server.port);
                for (int i = 0; i < g_server.player_count; i++) sv_update_permission_level(g_server.players[i]);
                sv_player_list_update_game_types();
                sv_log("Local game hosted on port %d", g_server.port);
            }
            g_server.publish_request = 0;
        }
        if (g_server.pause_request != g_server.paused) sv_set_paused_now(g_server.pause_request);
        sv_perm_refresh();

        int64_t now = util_wall_millis();
        int64_t elapsed = now - last;
        if (elapsed > 2000 && last - last_warning >= 15000) {
            sv_warn("Can't keep up! Did the system time change, or is the server overloaded? Running %lldms behind, skipping %lld tick(s)",
                    (long long)elapsed, (long long)(elapsed / 50));
            elapsed = 2000;
            last_warning = last;
        }
        if (elapsed < 0) { sv_warn("Time ran backwards! Did the system time change?"); elapsed = 0; }
        carried += elapsed;
        last = now;
        if (g_server.paused) {
            carried = 0;
            sv_tick_network_and_players(g);      /* the network keeps running so a LAN guest can still join */
        } else if (g_server.worlds[0] && server_all_players_asleep(g_server.worlds[0])) {
            sv_one_tick(g);
            carried = 0;
        } else {
            while (carried > 50) {
                carried -= 50;
                sv_one_tick(g);
                if (g_sv_holds_bus) mods_lock_yield();   /* a tick owed runs after the client's waiting mod call */
            }
        }
        if (g_sv_holds_bus) mods_tick_release();
        int64_t sleep_ms = 50 - carried;
        net_sleep_ms((int)(sleep_ms < 1 ? 1 : sleep_ms));
    }
    world_thread_exit();   /* this thread's scratch arrays (world.h): the next session's thread makes its own */
    entity_thread_exit();
    sv_chunk_packet_thread_exit();
    blocks_redstone_thread_exit();
    /* a Forge mod's Java code ran on this thread (fj_get_env attached it): it leaves the JVM before it ends, which
     * frees the java.lang.Thread and every local reference the thread still held - a session's worth each time */
    forge_thread_detach();
    sv_log("Server thread stopped");
}

/* Starts the thread. Called once the host's own connection has been accepted (server_accept_local), so that the
 * connection list is never touched by two threads: after this, only the server thread adds and removes
 * connections, and the client's only remaining door is the pipe. */
void server_thread_start(void) {
    if (!server_is_split() || g_server.thread) return;
    /* With Lua mods loaded the thread holds the mods' bus lock (mods.h, THREADING) for as long as it runs anything,
     * letting go only to sleep between ticks: then the Lua state - which the client's thread enters too (the tick
     * event, sc.schedule, drawing), and whose handlers there reach the server's worlds as they did when the server
     * ticked on the client's thread - never sees a server world in the middle of a tick. The Forge layer alone was
     * written for the two threads (forge_bridge.c, THREADING) and keeps the finer locking it has. */
    g_sv_holds_bus = mods_count() > 0;
    if (mods_active()) mods_tick_set_in_use(g_sv_holds_bus);   /* the locks made here, not raced for by two threads */
    g_server.thread_stop = 0;
    g_server.pause_request = g_server.paused;
    (void)plat_time();   /* its lazy QueryPerformanceFrequency, done here rather than from two threads at once */
    g_server.thread = net_thread_start(sv_thread_main, g_server.g);
    if (!g_server.thread) sv_warn("could not start the server thread; the server runs on the client's thread");
}

/* Joins it. Every teardown path goes through here before it touches anything the thread owns. */
void server_thread_stop(void) {
    if (!g_server.thread) return;
    g_server.thread_stop = 1;
    /* a caller inside a mod's code holds the bus lock, which the thread may be waiting for */
    int bus_depth = mods_lock_release_all();
    net_thread_join(g_server.thread);
    mods_tick_set_in_use(0);
    mods_lock_restore(bus_depth);
    g_server.thread = NULL;
    g_server.thread_stop = 0;
}

int server_has_thread(void) { return g_server.thread != NULL; }

/* EntityPlayerMP.canAttackPlayer: "return !this.server.isPVPEnabled() ? false : super.canAttackPlayer(other)".
 * Only an EntityPlayerMP overrides it, so the host of a LAN world (which is an EntityPlayerMP too) is covered and
 * a single-player world, where no server runs at all, is not. */
int server_pvp_allowed(const Entity *victim) {
    if (!g_server.running || !victim || victim->kind != ENT_PLAYER) return 1;
    return sv_player_of(victim) ? g_server.pvp : 1;
}

int server_all_players_asleep(World *w) {
    int any = 0;
    for (int i = 0; i < g_server.player_count; i++) {
        ServerPlayer *sp = g_server.players[i];
        if (!sv_player_in_world(sp, w) || sp->p->game_type == 3) continue;
        any = 1;
        if (!sp->p->sleeping || sp->p->sleep_timer < 100) return 0;
    }
    return any;
}

/* EntityPlayerMP.wakeUpPlayer: out of bed (EntityPlayer.wakeUpPlayer(immediately, _, set_spawn), glue.c),
 * animation 2 to the player and everyone tracking it (the client leaves its sleeping screen on it), and the player
 * put where it got up */
void sv_wake_player(ServerPlayer *sp, int immediately, int set_spawn) {
    if (!sp || !sp->p || !sp->p->sleeping) return;
    player_wake_up_ex(sp->p, immediately, set_spawn);
    sv_entity_animation(&sp->p->e, 2, 1);
    sv_set_player_location(sp, sp->p->e.posX, sp->p->e.posY, sp->p->e.posZ, sp->p->e.rotationYaw, sp->p->e.rotationPitch, 0);
}

/* WorldServer.wakeAllPlayers: every sleeper wakeUpPlayer(false, false, true), then with doWeatherCycle
 * resetRainAndThunder (rain and thunder off, both timers 0, so updateWeather rolls new ones) */
void server_wake_all_players(World *w) {
    for (int i = 0; i < g_server.player_count; i++) {
        ServerPlayer *sp = g_server.players[i];
        if (sv_player_in_world(sp, w) && sp->p->sleeping) sv_wake_player(sp, 0, 1);
    }
    if (gamerule_int(w, "doWeatherCycle", 1)) {
        w->info.rain_time = 0;
        w->info.raining = 0;
        w->info.thunder_time = 0;
        w->info.thundering = 0;
    }
}
