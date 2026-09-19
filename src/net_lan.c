/* net_lan.c - LanServerDetector (ThreadLanServerFind + LanServerList) and ThreadLanServerPing's message parsing.
 *
 * Worlds opened to LAN announce themselves every 1.5 s with a UDP datagram "[MOTD]<motd>[/MOTD][AD]<port>[/AD]" sent
 * to the multicast group 224.0.2.60 port 4445. The detector joins that group on a non-blocking socket (SO_REUSEADDR,
 * bound to the wildcard address like java.net.MulticastSocket(4445)) and is polled from the multiplayer screen's
 * tick instead of running its own thread. Each datagram (at most 1024 bytes) adds "<sender ip>:<port>" to the list
 * once; a repeat only refreshes its last-seen time. Winsock on Windows, BSD sockets elsewhere (OpenBSD: struct
 * ip_mreq / IP_ADD_MEMBERSHIP from <netinet/in.h>). */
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
#  include <unistd.h>
#  include <fcntl.h>
#  include <errno.h>
#endif
#include "gui_screens.h"
#include "net.h"
#include <stdio.h>
#include <string.h>

#define LAN_GROUP "224.0.2.60"
#define LAN_PORT 4445

#ifdef _WIN32
typedef SOCKET LanSock;
#define LAN_BAD INVALID_SOCKET
#define lan_close_raw closesocket
#else
typedef int LanSock;
#define LAN_BAD (-1)
#define lan_close_raw close
#endif

static LanSock g_sock = LAN_BAD;
static struct in_addr g_group;
static LanServer g_servers[LAN_MAX_SERVERS];
static int g_count;
static int g_updated;       /* LanServerList.wasUpdated */

/* ThreadLanServerPing.getMotdFromPingResponse / getAdFromPingResponse. Returns 1 when the [AD] part exists. */
int lan_parse_ping(const char *msg, char *motd, size_t motd_len, char *ad, size_t ad_len) {
    const char *a = strstr(msg, "[MOTD]");
    const char *b = a ? strstr(a + 6, "[/MOTD]") : NULL;
    if (!a || !b) snprintf(motd, motd_len, "missing no");
    else snprintf(motd, motd_len, "%.*s", (int)(b - (a + 6)), a + 6);
    const char *e = strstr(msg, "[/MOTD]");
    if (!e) return 0;
    if (strstr(e + 7, "[/MOTD]")) return 0;       /* a second [/MOTD] makes the message invalid */
    const char *s = strstr(e + 7, "[AD]");
    if (!s) return 0;
    const char *t = strstr(s + 4, "[/AD]");
    if (!t) return 0;
    snprintf(ad, ad_len, "%.*s", (int)(t - (s + 4)), s + 4);
    return 1;
}

/* LanServerList.addServer */
void lan_add_server(const char *msg, const char *host_address) {
    char motd[256], ad[64];
    if (!lan_parse_ping(msg, motd, sizeof motd, ad, sizeof ad)) return;
    char addr[320];
    snprintf(addr, sizeof addr, "%s:%s", host_address, ad);
    for (int i = 0; i < g_count; i++) {
        if (strcmp(g_servers[i].address, addr)) continue;
        g_servers[i].last_seen = net_time();   /* LanServerInfo.updateLastSeen */
        return;
    }
    if (g_count >= LAN_MAX_SERVERS) return;
    LanServer *s = &g_servers[g_count++];
    snprintf(s->motd, sizeof s->motd, "%s", motd);
    snprintf(s->address, sizeof s->address, "%s", addr);
    s->last_seen = net_time();
    g_updated = 1;
}

int lan_detector_start(void) {
    lan_detector_stop();
    g_count = 0;
    g_updated = 0;
    if (!net_sock_init()) return 0;
    LanSock s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == LAN_BAD) { log_warn("Unable to start LAN server detection: no UDP socket"); return 0; }
    int yes = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof yes);
#ifdef SO_REUSEPORT
    setsockopt(s, SOL_SOCKET, SO_REUSEPORT, (const char *)&yes, sizeof yes);   /* BSD: several listeners per port */
#endif
    struct sockaddr_in local;
    memset(&local, 0, sizeof local);
    local.sin_family = AF_INET;
    local.sin_port = htons(LAN_PORT);
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s, (struct sockaddr *)&local, sizeof local) != 0) {
        log_warn("Unable to start LAN server detection: cannot bind port %d", LAN_PORT);
        lan_close_raw(s);
        return 0;
    }
    struct ip_mreq mreq;
    memset(&mreq, 0, sizeof mreq);
    g_group.s_addr = inet_addr(LAN_GROUP);
    mreq.imr_multiaddr = g_group;
    mreq.imr_interface.s_addr = htonl(INADDR_ANY);
    if (setsockopt(s, IPPROTO_IP, IP_ADD_MEMBERSHIP, (const char *)&mreq, sizeof mreq) != 0) {
        log_warn("Unable to start LAN server detection: cannot join %s", LAN_GROUP);
        lan_close_raw(s);
        return 0;
    }
#ifdef _WIN32
    u_long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);
#else
    int fl = fcntl(s, F_GETFL, 0);
    if (fl >= 0) fcntl(s, F_SETFL, fl | O_NONBLOCK);
#endif
    g_sock = s;
    return 1;
}

void lan_detector_stop(void) {
    if (g_sock == LAN_BAD) return;
    struct ip_mreq mreq;
    memset(&mreq, 0, sizeof mreq);
    mreq.imr_multiaddr = g_group;
    mreq.imr_interface.s_addr = htonl(INADDR_ANY);
    setsockopt(g_sock, IPPROTO_IP, IP_DROP_MEMBERSHIP, (const char *)&mreq, sizeof mreq);   /* leaveGroup */
    lan_close_raw(g_sock);
    g_sock = LAN_BAD;
}

int lan_detector_running(void) { return g_sock != LAN_BAD; }

/* the body of ThreadLanServerFind.run: drains every datagram that arrived since the last call */
void lan_detector_poll(void) {
    if (g_sock == LAN_BAD) return;
    for (int guard = 0; guard < 64; guard++) {
        char buf[1025];
        struct sockaddr_in from;
#ifdef _WIN32
        int fl = (int)sizeof from;
#else
        socklen_t fl = sizeof from;
#endif
        int n = (int)recvfrom(g_sock, buf, 1024, 0, (struct sockaddr *)&from, &fl);
        if (n < 0) {
#ifdef _WIN32
            int e = WSAGetLastError();
            if (e == WSAEWOULDBLOCK) return;
            if (e == WSAEMSGSIZE) n = 1024;   /* DatagramPacket keeps the first 1024 bytes of a longer datagram */
#else
            if (errno == EWOULDBLOCK || errno == EAGAIN || errno == EINTR) return;
#endif
        }
        if (n < 0) {
            log_warn("Couldn't ping server (LAN detector)");
            lan_detector_stop();
            return;
        }
        buf[n] = 0;
        char host[64];
        const unsigned char *ip = (const unsigned char *)&from.sin_addr.s_addr;
        snprintf(host, sizeof host, "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);   /* InetAddress.getHostAddress */
        lan_add_server(buf, host);
    }
}

int lan_was_updated(void) { return g_updated; }
void lan_set_not_updated(void) { g_updated = 0; }
int lan_server_count(void) { return g_count; }
const LanServer *lan_server_at(int i) { return i >= 0 && i < g_count ? &g_servers[i] : NULL; }
void lan_clear(void) { g_count = 0; g_updated = 0; }
