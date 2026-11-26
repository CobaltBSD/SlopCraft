/* server_rcon.c - the dedicated server's side listeners and its watchdog:
 *
 *   RConThreadMain / RConThreadClient   enable-rcon: the Source RCON protocol on rcon.port (server-port + 10 when the
 *                                       file has none), rcon.password required, commands run as "Rcon"
 *   RConThreadQuery                     enable-query: the GameSpy4 query protocol over UDP on query.port (server-port
 *                                       when the file has none): handshake, basic and full status
 *   ServerHangWatchdog                  max-tick-time > 0: a tick that has run longer than that is a crash - the
 *                                       fatal log lines, a crash report under crash-reports/, then the process exits 1
 *
 * As in vanilla each runs on a thread of its own: "Query Listener #n" receives and answers datagrams, "RCON
 * Listener #n" accepts and starts an "RCON Client #n" per connection, which reads, logs in and answers, and the
 * watchdog watches. One thing is not done on those threads: vanilla's RConThreadClient calls
 * DedicatedServer.handleRConCommand itself, running the command on its own thread while the server thread may be in
 * the middle of a tick. Here the client thread hands the command to the server thread and waits for its output -
 * sv_remote_poll runs it between ticks, as often as the console's lines - so the world is only ever touched by the
 * thread that owns it; the connection sees the same bytes, at most one tick later. The query thread reads a copy of
 * the server's fields that the same call refreshes. */
#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <winsock2.h>
#  include <ws2tcpip.h>
#  include <windows.h>
#else
#  include <sys/types.h>
#  include <sys/socket.h>
#  include <netinet/in.h>
#  include <arpa/inet.h>
#  include <netdb.h>
#  include <unistd.h>
#  include <fcntl.h>
#  include <errno.h>
#endif
#include "server_internal.h"
#include "commands.h"
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
typedef SOCKET UdpSock;
#define UDP_INVALID INVALID_SOCKET
#define udp_close closesocket
#else
typedef int UdpSock;
#define UDP_INVALID (-1)
#define udp_close close
#endif

/* ------------------------------------------------------------------ server.properties (PropertyManager) */
static char g_props_path[1200];

/* PropertyManager.getIntProperty / getStringProperty: a key the file lacks is added with the default, and the file
 * is saved at once */
static int prop_int(const char *key, int def) {
    const char *v = sv_props_extra_get(key);
    if (!v) {
        char b[32];
        snprintf(b, sizeof b, "%d", def);
        sv_props_extra_set(key, b);
        sv_props_save(&g_server.props, g_props_path);
        return def;
    }
    char *end = NULL;
    long n = strtol(v, &end, 10);
    if (!*v || !end || *end) {          /* NumberFormatException: the default goes back into the file */
        char b[32];
        snprintf(b, sizeof b, "%d", def);
        sv_props_extra_set(key, b);
        sv_props_save(&g_server.props, g_props_path);
        return def;
    }
    return (int)n;
}

static const char *prop_str(const char *key, const char *def) {
    const char *v = sv_props_extra_get(key);
    if (v) return v;
    sv_props_extra_set(key, def);
    sv_props_save(&g_server.props, g_props_path);
    return sv_props_extra_get(key);
}

static void prop_set_int(const char *key, int v) {
    char b[32];
    snprintf(b, sizeof b, "%d", v);
    sv_props_extra_set(key, b);
}

/* ------------------------------------------------------------------ the listener threads (RConThreadBase)
 * RConThreadBase.THREAD_ID: one counter for every thread the remote listeners start, in the order they start - the
 * query listener first when it is on (DedicatedServer.init starts it before RCON), then the RCON listener, then one
 * per RCON connection - and their log lines carry the name, "<kind> #<n>". */
static volatile int g_thread_counter;
static int next_thread_number(void) { return sc_atomic_add_fetch(&g_thread_counter, 1, SC_ATOMIC_SEQ_CST); }

/* what the query thread reports, copied by the server thread every pass of its loop (sv_remote_poll): vanilla's
 * RConThreadQuery reads the server's fields from its own thread as they are; a copy taken between ticks is the
 * C-safe form of the same reads */
typedef struct {
    char motd[256], map[128];
    int players, max_players, port;
    int name_count;
    char names[SERVER_MAX_PLAYERS][17];
} QuerySnap;
static NetMutex *g_snap_lock;
static QuerySnap g_snap;

/* ------------------------------------------------------------------ RCON */
typedef struct RconClient {
    NetSocket s;
    int logged_in;
    NetThread *thread;
    volatile int finished;
    char name[48];               /* "RCON Client #n" */
    struct RconClient *next;
} RconClient;

/* a command waiting for the server thread: the client thread queues it and waits, the server thread runs it
 * between ticks (sv_remote_poll) and hands the output back */
typedef struct RconReq {
    char *cmd;
    char *out;
    volatile int done;
    struct RconReq *next;
} RconReq;

static NetSocket g_rcon_listener = NET_INVALID_SOCKET;
static NetThread *g_rcon_thread;
static volatile int g_rcon_stop;
static RconClient *g_rcon_clients;          /* the listener thread's own list (clientThreads) */
static NetMutex *g_req_lock;
static RconReq *g_req_head, *g_req_tail;
static char g_rcon_password[256];
static int g_rcon_port;
static char g_rcon_host[64];
static char g_rcon_name[48];                /* "RCON Listener #n" */

/* RConUtils.getBytesAsLEInt */
static int32_t le32(const uint8_t *p) { return (int32_t)((uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24); }
static void put_le32(Buf *b, int32_t v) {
    uint8_t q[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
    buf_push(b, q, 4);
}

static int rcon_send_all(NetSocket s, const uint8_t *p, size_t n) {
    double deadline = net_time() + 5.0;
    while (n) {
        int r = net_sock_send(s, p, n);
        if (r < 0) return 0;
        if (r == 0) { if (net_time() > deadline) return 0; net_sleep_ms(1); continue; }
        p += r; n -= (size_t)r;
    }
    return 1;
}

/* RConThreadClient.sendResponse: length (id + type + body + the two NULs), request id, type, the UTF-8 body, 0, 0 */
static int rcon_send(RconClient *c, int32_t id, int32_t type, const char *body, size_t len) {
    Buf b = {0};
    put_le32(&b, (int32_t)len + 10);
    put_le32(&b, id);
    put_le32(&b, type);
    buf_push(&b, body, len);
    uint8_t z[2] = {0, 0};
    buf_push(&b, z, 2);
    int ok = rcon_send_all(c->s, b.data, b.len);
    buf_free(&b);
    return ok;
}

/* RConThreadClient.sendMultipacketResponse: the reply in 4096-character pieces (Java chars: UTF-16 units), each its
 * own type 0 packet; an empty reply is one empty packet */
static int rcon_send_multi(RconClient *c, int32_t id, const char *text) {
    const unsigned char *p = (const unsigned char *)text;
    size_t total = strlen(text);
    do {
        size_t i = 0;
        int units = 0;
        while (i < total && units < 4096) {
            unsigned char ch = p[i];
            int len = ch < 0x80 ? 1 : (ch & 0xE0) == 0xC0 ? 2 : (ch & 0xF0) == 0xE0 ? 3 : (ch & 0xF8) == 0xF0 ? 4 : 1;
            int u = len == 4 ? 2 : 1;
            if (units + u > 4096) break;
            units += u;
            i += (size_t)len;
            if (i > total) i = total;
        }
        if (!rcon_send(c, id, 0, (const char *)p, i)) return 0;
        p += i;
        total -= i;
    } while (total);
    return 1;
}

/* DedicatedServer.handleRConCommand, called by the client thread and waited for: the command itself runs on the
 * server thread (sv_remote_poll), between two ticks */
static char *rcon_run_on_server(const char *cmd) {
    RconReq *q = xcalloc(1, sizeof *q);
    q->cmd = xstrdup(cmd);
    net_mutex_lock(g_req_lock);
    if (g_rcon_stop) {
        /* rcon_stop has set the flag and released (or is about to release) everything queued: a command arriving
         * now would wait for a server thread that no longer polls the queue, and rcon_stop's join would wait for
         * this thread */
        net_mutex_unlock(g_req_lock);
        free(q->cmd);
        free(q);
        return NULL;
    }
    if (g_req_tail) g_req_tail->next = q; else g_req_head = q;
    g_req_tail = q;
    net_mutex_unlock(g_req_lock);
    for (;;) {
        net_mutex_lock(g_req_lock);
        int done = q->done;
        net_mutex_unlock(g_req_lock);
        if (done) break;
        net_sleep_ms(1);
    }
    char *out = q->out;
    free(q->cmd);
    free(q);
    return out;
}

/* RConThreadClient.run: whatever one read() returns is the packet, as vanilla's 1460-byte buffer makes it; fewer
 * than 10 bytes, or a length that does not match, ends the connection */
static void rcon_client_main(void *arg) {
    RconClient *c = arg;
    uint8_t buf[1460];
    while (!g_rcon_stop) {
        int w = net_sock_wait_readable(c->s, 500);
        if (w == 0) continue;
        if (w < 0) break;
        int n = net_sock_recv(c->s, buf, sizeof buf);
        if (n == 0) continue;
        if (n < 10) break;                         /* also the end of the stream (-1) */
        int32_t len = le32(buf);
        if (len != n - 4) break;
        int32_t id = le32(buf + 4);
        int32_t type = le32(buf + 8);
        /* RConUtils.getBytesAsString: up to the first NUL */
        int j = 12, e = j;
        while (e < n && buf[e]) e++;
        char body[1460];
        memcpy(body, buf + j, (size_t)(e - j));
        body[e - j] = 0;
        int ok = 1;
        if (type == 2) {                           /* SERVERDATA_EXECCOMMAND */
            if (c->logged_in) {
                char *out = rcon_run_on_server(body);
                ok = rcon_send_multi(c, id, out ? out : "");
                free(out);
            } else {
                ok = rcon_send(c, -1, 2, "", 0);   /* sendLoginFailedResponse */
            }
        } else if (type == 3) {                    /* SERVERDATA_AUTH */
            if (body[0] && !strcmp(body, g_rcon_password)) { c->logged_in = 1; ok = rcon_send(c, id, 2, "", 0); }
            else { c->logged_in = 0; ok = rcon_send(c, -1, 2, "", 0); }
        } else {
            char msg[64];
            snprintf(msg, sizeof msg, "Unknown request %x", (unsigned)type);
            ok = rcon_send_multi(c, id, msg);
        }
        if (!ok) break;
    }
    net_sock_close(c->s);                          /* RConThreadClient.closeSocket */
    c->s = NET_INVALID_SOCKET;
    c->finished = 1;
}

/* RConThreadMain.cleanClientThreadsMap: the finished connections' threads are let go */
static void rcon_clean_clients(int all) {
    RconClient **pp = &g_rcon_clients;
    while (*pp) {
        RconClient *c = *pp;
        if (c->finished || all) {
            net_thread_join(c->thread);
            *pp = c->next;
            free(c);
        } else {
            pp = &c->next;
        }
    }
}

/* RConThreadMain.run: accept, a thread per connection; the accept waits 500 ms at a time (the server socket's
 * soTimeout), which is when finished connections are cleaned up and a stop is noticed */
static void rcon_main(void *arg) {
    (void)arg;
    sv_log_thread(g_rcon_name, "INFO", "RCON running on %s:%d", g_rcon_host, g_rcon_port);
    while (!g_rcon_stop) {
        NetSocket s = net_sock_accept(g_rcon_listener, 500);
        rcon_clean_clients(0);
        if (s == NET_INVALID_SOCKET) continue;
        char ip[80] = "";
        net_sock_peer_ip(s, ip, sizeof ip);
        sv_log_thread(g_rcon_name, "INFO", "Rcon connection from: /%s", ip);   /* InetAddress.toString */
        RconClient *c = xcalloc(1, sizeof *c);
        c->s = s;
        snprintf(c->name, sizeof c->name, "RCON Client #%d", next_thread_number());
        c->thread = net_thread_start(rcon_client_main, c);
        if (!c->thread) { net_sock_close(s); free(c); continue; }
        c->next = g_rcon_clients;
        g_rcon_clients = c;
    }
    rcon_clean_clients(1);                         /* closeAllSockets */
}

static void rcon_start(void) {
    g_rcon_port = prop_int("rcon.port", 0);
    snprintf(g_rcon_password, sizeof g_rcon_password, "%s", prop_str("rcon.password", ""));
    snprintf(g_rcon_host, sizeof g_rcon_host, "%s", g_server.props.server_ip);
    if (g_rcon_port == 0) {
        g_rcon_port = g_server.port + 10;
        sv_log("Setting default rcon port to %d", g_rcon_port);
        prop_set_int("rcon.port", g_rcon_port);
        if (!g_rcon_password[0]) sv_props_extra_set("rcon.password", "");
        sv_props_save(&g_server.props, g_props_path);
    }
    /* hostname "0.0.0.0" when server-ip is empty: InetAddress.getByName of it is IPv4's wildcard only */
    if (!g_rcon_host[0]) snprintf(g_rcon_host, sizeof g_rcon_host, "0.0.0.0");
    /* RConThreadMain.startThread */
    if (!g_rcon_password[0]) {
        sv_warn("No rcon password set in '%s', rcon disabled!", g_props_path);
        return;
    }
    if (g_rcon_port <= 0 || g_rcon_port > 65535) {
        sv_warn("Invalid rcon port %d found in '%s', rcon disabled!", g_rcon_port, g_props_path);
        return;
    }
    int port = g_rcon_port;
    g_rcon_listener = net_sock_listen_on(g_rcon_host, &port);
    if (g_rcon_listener == NET_INVALID_SOCKET) {
        sv_warn("Unable to initialise rcon on %s:%d : Address already in use", g_rcon_host, g_rcon_port);
        return;
    }
    if (!g_req_lock) g_req_lock = net_mutex_new();
    g_rcon_stop = 0;
    snprintf(g_rcon_name, sizeof g_rcon_name, "RCON Listener #%d", next_thread_number());
    g_rcon_thread = net_thread_start(rcon_main, NULL);
    if (!g_rcon_thread) { net_sock_close(g_rcon_listener); g_rcon_listener = NET_INVALID_SOCKET; }
}

/* the server thread's half: every command the client threads queued, run as RConConsoleSource */
static void rcon_serve(void) {
    if (!g_req_lock) return;
    for (;;) {
        net_mutex_lock(g_req_lock);
        RconReq *q = g_req_head;
        if (q) { g_req_head = q->next; if (!g_req_head) g_req_tail = NULL; }
        net_mutex_unlock(g_req_lock);
        if (!q) break;
        char *out = NULL;
        World *w = server_overworld();
        if (!w) w = g_server.g ? g_server.g->world : NULL;
        if (g_server.g && w) commands_execute_rcon(g_server.g, w, q->cmd, &out);
        net_mutex_lock(g_req_lock);
        q->out = out;
        q->done = 1;
        net_mutex_unlock(g_req_lock);
    }
}

static void rcon_stop(void) {
    if (!g_rcon_thread) return;
    g_rcon_stop = 1;
    /* a command still queued gets no answer from a server that is stopping: its client thread is let go */
    net_mutex_lock(g_req_lock);
    for (RconReq *q = g_req_head; q; ) { RconReq *n = q->next; q->done = 1; q = n; }
    g_req_head = g_req_tail = NULL;
    net_mutex_unlock(g_req_lock);
    net_thread_join(g_rcon_thread);
    g_rcon_thread = NULL;
    net_sock_close(g_rcon_listener);
    g_rcon_listener = NET_INVALID_SOCKET;
}

/* ------------------------------------------------------------------ query (GameSpy4) */
#define QUERY_MAX_AUTH 256

typedef struct {
    struct sockaddr_in addr;
    uint8_t request_id[4];
    int32_t challenge;
    int64_t time;
} QueryAuth;

static UdpSock g_query = UDP_INVALID;
static NetThread *g_query_thread;
static volatile int g_query_stop;
static int g_query_port;
static char g_query_host[64];     /* queryHostname: what the "hostip" field says */
static char g_server_host[64];    /* serverHostname: what the log line says */
static char g_query_name[48];     /* "Query Listener #n" */
static QueryAuth g_query_auth[QUERY_MAX_AUTH];
static int g_query_auth_count;
static int64_t g_query_last_clean, g_query_last_full;
static Buf g_query_full;          /* the cached full status (RConThreadQuery.output) */
static JRandom g_query_rand;

/* InetAddress.getLocalHost().getHostAddress() */
static void local_host_address(char *out, size_t n) {
    snprintf(out, n, "127.0.0.1");
    char name[256];
    if (gethostname(name, sizeof name) != 0) return;
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    if (getaddrinfo(name, NULL, &hints, &res) != 0 || !res) return;
    struct sockaddr_in *a = (struct sockaddr_in *)res->ai_addr;
    const char *s = inet_ntoa(a->sin_addr);
    if (s) snprintf(out, n, "%s", s);
    freeaddrinfo(res);
}

/* RConOutputStream: writeString is the string's bytes then a NUL; writeInt is one byte; writeShort is
 * little-endian */
static void qs(Buf *b, const char *s) { buf_push(b, s, strlen(s)); uint8_t z = 0; buf_push(b, &z, 1); }
static void qb(Buf *b, int v) { uint8_t c = (uint8_t)v; buf_push(b, &c, 1); }

static QueryAuth *query_auth_of(const struct sockaddr_in *a) {
    for (int i = 0; i < g_query_auth_count; i++)
        if (g_query_auth[i].addr.sin_addr.s_addr == a->sin_addr.s_addr && g_query_auth[i].addr.sin_port == a->sin_port)
            return &g_query_auth[i];
    return NULL;
}

static void query_send(const Buf *b, const struct sockaddr_in *to) {
    sendto(g_query, (const char *)b->data, (int)b->len, 0, (const struct sockaddr *)to, (int)sizeof *to);
}

/* RConThreadQuery.parseIncomingPacket, on the query thread */
static void query_packet(const uint8_t *d, int n, const struct sockaddr_in *from) {
    if (n < 3 || d[0] != 0xFE || d[1] != 0xFD) return;
    if (d[2] == 9) {
        /* sendAuthChallenge: a new Auth for this address (replacing an old one) and "\t<id><challenge>\0" */
        QueryAuth *a = query_auth_of(from);
        if (!a) {
            if (g_query_auth_count >= QUERY_MAX_AUTH) return;
            a = &g_query_auth[g_query_auth_count++];
        }
        memset(a, 0, sizeof *a);
        a->addr = *from;
        for (int i = 0; i < 4; i++) a->request_id[i] = n > 3 + i ? d[3 + i] : 0;
        a->challenge = jr_next_int_n(&g_query_rand, 16777216);
        a->time = util_wall_millis();
        Buf b = {0};
        qb(&b, 9);
        buf_push(&b, a->request_id, 4);
        char num[16];
        snprintf(num, sizeof num, "%d", (int)a->challenge);
        qs(&b, num);
        query_send(&b, from);
        buf_free(&b);
        return;
    }
    if (d[2] != 0) return;
    /* verifyClientAuth: a handshake from this address, and the challenge as a big-endian int at offset 7 */
    QueryAuth *a = query_auth_of(from);
    if (!a || n < 11) return;
    int32_t ch = (int32_t)((uint32_t)d[7] << 24 | (uint32_t)d[8] << 16 | (uint32_t)d[9] << 8 | (uint32_t)d[10]);
    if (ch != a->challenge) return;
    QuerySnap snap;
    net_mutex_lock(g_snap_lock);
    snap = g_snap;
    net_mutex_unlock(g_snap_lock);
    char tmp[32];
    if (n == 15) {
        /* createQueryResponse: the full status, rebuilt at most every 5 seconds (in between, the cached bytes
         * with this client's request id written over the old one) */
        int64_t now = util_wall_millis();
        if (now < g_query_last_full + 5000 && g_query_full.len >= 5) {
            memcpy(g_query_full.data + 1, a->request_id, 4);
            query_send(&g_query_full, from);
            return;
        }
        g_query_last_full = now;
        Buf *b = &g_query_full;
        b->len = 0;
        qb(b, 0);
        buf_push(b, a->request_id, 4);
        qs(b, "splitnum");
        qb(b, 128);
        qb(b, 0);
        qs(b, "hostname"); qs(b, snap.motd);
        qs(b, "gametype"); qs(b, "SMP");
        qs(b, "game_id"); qs(b, "MINECRAFT");
        qs(b, "version"); qs(b, "1.12.2");
        qs(b, "plugins"); qs(b, "");
        qs(b, "map"); qs(b, snap.map);
        snprintf(tmp, sizeof tmp, "%d", snap.players);
        qs(b, "numplayers"); qs(b, tmp);
        snprintf(tmp, sizeof tmp, "%d", snap.max_players);
        qs(b, "maxplayers"); qs(b, tmp);
        snprintf(tmp, sizeof tmp, "%d", snap.port);
        qs(b, "hostport"); qs(b, tmp);
        qs(b, "hostip"); qs(b, g_query_host);
        qb(b, 0);
        qb(b, 1);
        qs(b, "player_");
        qb(b, 0);
        for (int i = 0; i < snap.name_count; i++) qs(b, snap.names[i]);
        qb(b, 0);
        query_send(b, from);
        return;
    }
    /* the basic status */
    Buf b = {0};
    qb(&b, 0);
    buf_push(&b, a->request_id, 4);
    qs(&b, snap.motd);
    qs(&b, "SMP");
    qs(&b, snap.map);
    snprintf(tmp, sizeof tmp, "%d", snap.players);
    qs(&b, tmp);
    snprintf(tmp, sizeof tmp, "%d", snap.max_players);
    qs(&b, tmp);
    uint8_t port[2] = {(uint8_t)snap.port, (uint8_t)(snap.port >> 8)};
    buf_push(&b, port, 2);
    qs(&b, g_query_host);
    query_send(&b, from);
    buf_free(&b);
}

/* RConThreadQuery.cleanQueryClientsMap: at most every 30 s, the challenges older than 30 s are forgotten */
static void query_clean(void) {
    int64_t now = util_wall_millis();
    if (now < g_query_last_clean + 30000) return;
    g_query_last_clean = now;
    for (int i = 0; i < g_query_auth_count; )
        if (g_query_auth[i].time < now - 30000) g_query_auth[i] = g_query_auth[--g_query_auth_count];
        else i++;
}

/* RConThreadQuery.run: receive with the socket's 500 ms timeout; a timeout is when the map is cleaned */
static void query_main(void *arg) {
    (void)arg;
    sv_log_thread(g_query_name, "INFO", "Query running on %s:%d", g_server_host, g_query_port);
    while (!g_query_stop) {
        if (net_sock_wait_readable((NetSocket)g_query, 500) <= 0) { query_clean(); continue; }
        uint8_t buf[1460];
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        int n = (int)recvfrom(g_query, (char *)buf, (int)sizeof buf, 0, (struct sockaddr *)&from, &fl);
        if (n < 0) continue;
        query_packet(buf, n, &from);
    }
}

static void query_snapshot(void) {
    if (!g_snap_lock) return;
    QuerySnap s;
    memset(&s, 0, sizeof s);
    snprintf(s.motd, sizeof s.motd, "%s", g_server.motd);
    snprintf(s.map, sizeof s.map, "%s", g_server.props.level_name);
    s.max_players = g_server.max_players;
    s.port = g_server.port;
    for (int i = 0; i < g_server.player_count && s.name_count < SERVER_MAX_PLAYERS; i++)
        if (g_server.players[i] && g_server.players[i]->c) snprintf(s.names[s.name_count++], 17, "%s", g_server.players[i]->name);
    s.players = s.name_count;
    net_mutex_lock(g_snap_lock);
    g_snap = s;
    net_mutex_unlock(g_snap_lock);
}

static void query_start(void) {
    g_query_port = prop_int("query.port", 0);
    snprintf(g_server_host, sizeof g_server_host, "%s", g_server.props.server_ip);
    snprintf(g_query_host, sizeof g_query_host, "0.0.0.0");
    if (g_server_host[0] && strcmp(g_query_host, g_server_host)) {
        snprintf(g_query_host, sizeof g_query_host, "%s", g_server_host);
    } else {
        local_host_address(g_server_host, sizeof g_server_host);
    }
    if (g_query_port == 0) {
        g_query_port = g_server.port;
        sv_log("Setting default query port to %d", g_query_port);
        prop_set_int("query.port", g_query_port);
        sv_props_extra_set("debug", "false");
        sv_props_save(&g_server.props, g_props_path);
    }
    jr_seed(&g_query_rand, util_wall_millis() ^ 0x5DEECE66DLL);
    g_query_last_clean = g_query_last_full = 0;
    g_query_auth_count = 0;
    /* the thread's number is taken when it is made (startThread), before initQuerySocket can fail */
    snprintf(g_query_name, sizeof g_query_name, "Query Listener #%d", next_thread_number());
    /* initQuerySocket: a DatagramSocket on queryHostname:queryPort */
    UdpSock s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == UDP_INVALID) return;
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = inet_addr(g_query_host);
    a.sin_port = htons((unsigned short)g_query_port);
    if (bind(s, (struct sockaddr *)&a, sizeof a) != 0) {
        udp_close(s);
        sv_log_thread(g_query_name, "WARN", "Unable to initialise query system on %s:%d (Port already in use?)", g_query_host, g_query_port);
        return;
    }
    g_query = s;
    if (!g_snap_lock) g_snap_lock = net_mutex_new();
    query_snapshot();
    g_query_stop = 0;
    g_query_thread = net_thread_start(query_main, NULL);
    if (!g_query_thread) { udp_close(g_query); g_query = UDP_INVALID; }
}

static void query_stop(void) {
    if (g_query_thread) {
        g_query_stop = 1;
        net_thread_join(g_query_thread);
        g_query_thread = NULL;
    }
    if (g_query != UDP_INVALID) udp_close(g_query);
    g_query = UDP_INVALID;
    buf_free(&g_query_full);
    memset(&g_query_full, 0, sizeof g_query_full);
}

/* ------------------------------------------------------------------ ServerHangWatchdog */
static volatile int64_t g_tick_start;        /* MinecraftServer.currentTime */
static volatile int g_watchdog_run, g_watchdog_tripped;
static int64_t g_max_tick_time;
static NetThread *g_watchdog;

void sv_watchdog_mark(int64_t now_ms) { g_tick_start = now_ms; }
int sv_watchdog_tripped(void) { return g_watchdog_tripped; }

static void watchdog_main(void *arg) {
    (void)arg;
    while (g_watchdog_run) {
        int64_t i = g_tick_start;
        int64_t j = util_wall_millis();
        int64_t k = j - i;
        if (k > g_max_tick_time && !g_watchdog_tripped) {
            sv_log_thread("Server Watchdog", "FATAL", "A single server tick took %.2f seconds (should be max %.2f)",
                          (double)((float)k / 1000.0f), 0.05);
            sv_log_thread("Server Watchdog", "FATAL", "Considering it to be crashed, server will forcibly shutdown.");
            /* CrashReport("Watching Server", new Error()) with the thread dump, saved as crash-<date>-server.txt */
            char dir[1200], path[1300], stamp[64] = "", when[64] = "";
            snprintf(dir, sizeof dir, "%s/crash-reports", g_server.data_dir[0] ? g_server.data_dir : ".");
            time_t now = time(NULL);
            struct tm *lt = util_localtime(&now, &(struct tm){0});
            if (lt) {
                strftime(stamp, sizeof stamp, "%Y-%m-%d_%H.%M.%S", lt);
                /* new SimpleDateFormat().format(date) in the en_US locale: "M/d/yy h:mm a" */
                int h12 = lt->tm_hour % 12 ? lt->tm_hour % 12 : 12;
                snprintf(when, sizeof when, "%d/%d/%02d %d:%02d %s", lt->tm_mon + 1, lt->tm_mday, lt->tm_year % 100, h12,
                         lt->tm_min, lt->tm_hour < 12 ? "AM" : "PM");
            }
            snprintf(path, sizeof path, "%s/crash-%s-server.txt", dir, stamp);
            char text[2048];
            int n = snprintf(text, sizeof text,
                "---- Minecraft Crash Report ----\n"
                "// Don't do that.\n\n"
                "Time: %s\n"
                "Description: Watching Server\n\n"
                "java.lang.Error\n"
                "\tat net.minecraft.server.dedicated.ServerHangWatchdog.run(SourceFile:%d)\n"
                "\tat java.lang.Thread.run(Thread.java:745)\n\n\n"
                "A detailed walkthrough of the error, its code path and all known details is as follows:\n"
                "---------------------------------------------------------------------------------------\n\n"
                "-- Thread Dump --\n"
                "Details:\n"
                "\tThreads: \"Server thread\" RUNNABLE (a single tick has run for %lld ms; max-tick-time is %lld)\n\n"
                "-- System Details --\n"
                "Details:\n"
                "\tMinecraft Version: 1.12.2\n",
                when, 43, (long long)k, (long long)g_max_tick_time);
            dir_create_all(dir);
            if (n > 0 && file_write(path, (const uint8_t *)text, (size_t)n))
                sv_log_thread("Server Watchdog", "ERROR", "This crash report has been saved to: %s", path);
            else
                sv_log_thread("Server Watchdog", "ERROR", "We were unable to save this crash report to disk.");
            /* scheduleHalt: System.exit(1) - the shutdown hook stops the server if its thread ever comes back -
             * and Runtime.halt(1) ten seconds later if it has not */
            g_watchdog_tripped = 1;
            server_request_stop();
            for (int t = 0; t < 1000 && g_watchdog_run; t++) net_sleep_ms(10);
            if (g_watchdog_run) {
                fflush(NULL);
                _exit(1);
            }
            return;
        }
        int64_t wait = i + g_max_tick_time - j;
        /* Thread.sleep in slices, so that stopping the server does not wait for a whole max-tick-time */
        while (wait > 0 && g_watchdog_run) {
            int slice = wait > 100 ? 100 : (int)wait;
            net_sleep_ms(slice);
            wait -= slice;
        }
    }
}

/* ------------------------------------------------------------------ DedicatedServer.init's tail */
void sv_remote_start(const char *props_path) {
    snprintf(g_props_path, sizeof g_props_path, "%s", props_path ? props_path : "server.properties");
    net_sock_init();
    g_thread_counter = 0;
    if (g_server.props.enable_query) {
        sv_log("Starting GS4 status listener");
        query_start();
    }
    if (g_server.props.enable_rcon) {
        sv_log("Starting remote control listener");
        rcon_start();
    }
    if (g_server.props.max_tick_time > 0) {
        g_max_tick_time = g_server.props.max_tick_time;
        g_tick_start = util_wall_millis();
        g_watchdog_run = 1;
        g_watchdog_tripped = 0;
        g_watchdog = net_thread_start(watchdog_main, NULL);
    }
}

/* the server thread's part, between ticks: the commands RCON connections are waiting on, and what the query thread
 * will report */
void sv_remote_poll(void) {
    rcon_serve();
    if (g_query_thread) query_snapshot();
}

void sv_remote_stop(void) {
    rcon_stop();
    query_stop();
    if (g_watchdog) {
        g_watchdog_run = 0;
        if (!g_watchdog_tripped) net_thread_join(g_watchdog);
        else net_thread_detach(g_watchdog);
        g_watchdog = NULL;
    }
}
