/* net_dns.c - ServerAddress.getServerAddress: the "_minecraft._tcp.<host>" SRV lookup that vanilla makes through JNDI's
 * DNS provider (com.sun.jndi.dns.DnsContextFactory with provider url "dns:" and com.sun.jndi.dns.timeout.retries 1),
 * as a small DNS client:
 *   - the name servers are the system's: "nameserver" lines of /etc/resolv.conf (POSIX, at most 5 like JNDI's
 *     ResolverConfigurationImpl) or GetNetworkParams' DnsServerList (Windows; iphlpapi.dll is loaded at run time);
 *   - DnsClient.query: one round (retries 1), each server asked once over UDP with the 1000 ms initial timeout, a
 *     reply matched by its transaction id; NXDOMAIN ends the lookup at once, other errors and timeouts move on to the
 *     next server; a truncated reply is repeated over TCP from that server on;
 *   - DnsContext.getAttributes(name, {"SRV"}).get("srv").get(): the first SRV record of the answer section, formatted
 *     as "priority weight port target." and split(" ", 4): the target (with its trailing dot) and the port.
 * Any failure falls back to the host as typed and port 25565 (the Throwable catch in getServerAddress). */
#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <winsock2.h>
#  include <ws2tcpip.h>
#  include <windows.h>
#  include <iphlpapi.h>
#else
#  include <sys/types.h>
#  include <sys/socket.h>
#  include <sys/select.h>
#  include <sys/time.h>
#  include <netinet/in.h>
#  include <arpa/inet.h>
#  include <netdb.h>
#  include <unistd.h>
#endif
#include "net.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#ifdef _WIN32
typedef SOCKET DnsSock;
#define DNS_BAD_SOCK INVALID_SOCKET
#define dns_close closesocket
#else
typedef int DnsSock;
#define DNS_BAD_SOCK (-1)
#define dns_close close
#endif

#define DNS_TYPE_SRV 33
#define DNS_CLASS_IN 1

/* ------------------------------------------------------------------ packets (DnsClient.makeQueryPacket) */
/* Header (id, RD), one question (qname, SRV, IN). Returns the length, 0 for a name that is not a valid DNS name. */
size_t net_dns_make_query(const char *name, int xid, uint8_t *out, size_t cap) {
    size_t n = 0;
    if (cap < 12 + 2 + 4) return 0;
    out[n++] = (uint8_t)(xid >> 8); out[n++] = (uint8_t)xid;
    out[n++] = 0x01; out[n++] = 0x00;                    /* standard query, recursion desired */
    out[n++] = 0; out[n++] = 1;                          /* QDCOUNT */
    memset(out + n, 0, 6); n += 6;                       /* AN / NS / AR */
    const char *p = name;
    while (*p) {
        const char *dot = strchr(p, '.');
        size_t len = dot ? (size_t)(dot - p) : strlen(p);
        if (len == 0 || len > 63) return 0;              /* empty or oversized label: InvalidNameException */
        if (n + 1 + len + 5 > cap || n + 1 + len > 12 + 255) return 0;
        out[n++] = (uint8_t)len;
        memcpy(out + n, p, len);
        n += len;
        p += len;
        if (*p == '.') p++;
    }
    out[n++] = 0;
    out[n++] = 0; out[n++] = DNS_TYPE_SRV;
    out[n++] = 0; out[n++] = DNS_CLASS_IN;
    return n;
}

/* ResourceRecord.decodeName: labels (with compression pointers) joined by '.', each followed by the dot of the root
 * label, so a fully qualified name keeps its trailing dot (DnsName.toString). Returns the offset after the name in
 * the record (not following pointers), or 0 on malformed input. */
static size_t decode_name(const uint8_t *m, size_t len, size_t pos, char *out, size_t cap) {
    size_t o = 0, end = 0;
    int jumps = 0;
    out[0] = 0;
    for (;;) {
        if (pos >= len) return 0;
        uint8_t l = m[pos];
        if ((l & 0xC0) == 0xC0) {
            if (pos + 1 >= len || ++jumps > 64) return 0;
            if (!end) end = pos + 2;
            pos = (size_t)((l & 0x3F) << 8 | m[pos + 1]);
            continue;
        }
        if (l & 0xC0) return 0;
        pos++;
        if (l == 0) break;
        if (pos + l > len || o + l + 2 >= cap) return 0;
        for (int i = 0; i < l; i++) {
            char c = (char)m[pos + i];
            if (c == '.' || c == '\\') out[o++] = '\\';   /* DnsName escapes dots and backslashes inside a label */
            if (o + 2 >= cap) return 0;
            out[o++] = c;
        }
        out[o++] = '.';
        pos += l;
    }
    if (o == 0) out[o++] = '.';                          /* the root */
    out[o] = 0;
    return end ? end : pos;
}

/* Parses a reply: 1 and the first SRV record's target / port, 0 no SRV record in the answer, -2 NXDOMAIN, -1 another
 * error (malformed, a query, or an error rcode). *truncated gets the TC bit. */
int net_dns_parse_srv(const uint8_t *m, size_t len, int xid, char *target, size_t tcap, int *port, int *truncated) {
    if (truncated) *truncated = 0;
    if (len < 12 || ((m[0] << 8) | m[1]) != (xid & 0xFFFF)) return -1;
    if (!(m[2] & 0x80)) return -1;                       /* not a response */
    if (truncated) *truncated = (m[2] & 0x02) != 0;
    int rcode = m[3] & 0x0F;
    if (rcode == 3) return -2;                           /* NameNotFoundException */
    if (rcode != 0) return -1;
    int qd = (m[4] << 8) | m[5], an = (m[6] << 8) | m[7];
    size_t pos = 12;
    char name[512];
    for (int i = 0; i < qd; i++) {
        pos = decode_name(m, len, pos, name, sizeof name);
        if (!pos || pos + 4 > len) return -1;
        pos += 4;
    }
    for (int i = 0; i < an; i++) {
        pos = decode_name(m, len, pos, name, sizeof name);
        if (!pos || pos + 10 > len) return -1;
        int type = (m[pos] << 8) | m[pos + 1], klass = (m[pos + 2] << 8) | m[pos + 3];
        size_t rdlen = (size_t)((m[pos + 8] << 8) | m[pos + 9]);
        pos += 10;
        if (pos + rdlen > len) return -1;
        if (type == DNS_TYPE_SRV && klass == DNS_CLASS_IN && rdlen >= 7) {
            /* "priority weight port target" -> split(" ", 4): [3] target, [2] port */
            *port = (m[pos + 4] << 8) | m[pos + 5];
            if (!decode_name(m, len, pos + 6, target, tcap)) return -1;
            return 1;
        }
        pos += rdlen;
    }
    return 0;
}

/* ------------------------------------------------------------------ transport */
static int wait_readable(DnsSock s, int timeout_ms) {
    fd_set rs;
    FD_ZERO(&rs);
    FD_SET(s, &rs);
    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    return select((int)s + 1, &rs, NULL, NULL, &tv);
}

static struct addrinfo *server_addr(const char *server, int port, int socktype) {
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = socktype;
    hints.ai_flags = AI_NUMERICHOST;
    char ports[16];
    snprintf(ports, sizeof ports, "%d", port);
    if (getaddrinfo(server, ports, &hints, &res) != 0) return NULL;
    return res;
}

/* DnsClient.doUdpQuery: send once, wait up to timeout_ms for the reply with our transaction id. Returns its length. */
static int udp_query(const char *server, int port, const uint8_t *q, size_t qlen, int xid, int timeout_ms, uint8_t *buf, size_t cap) {
    struct addrinfo *ai = server_addr(server, port, SOCK_DGRAM);
    if (!ai) return -1;
    DnsSock s = socket(ai->ai_family, SOCK_DGRAM, IPPROTO_UDP);
    if (s == DNS_BAD_SOCK) { freeaddrinfo(ai); return -1; }
    int got = -1;
    if (sendto(s, (const char *)q, (int)qlen, 0, ai->ai_addr, (int)ai->ai_addrlen) == (int)qlen) {
        double deadline = net_time() + timeout_ms / 1000.0;
        for (;;) {
            int left = (int)((deadline - net_time()) * 1000.0);
            if (left <= 0 || wait_readable(s, left) <= 0) break;
            int r = (int)recv(s, (char *)buf, (int)cap, 0);
            if (r < 0) break;
            if (r >= 12 && ((buf[0] << 8) | buf[1]) == (xid & 0xFFFF) && (buf[2] & 0x80)) { got = r; break; }
        }
    }
    dns_close(s);
    freeaddrinfo(ai);
    return got;
}

static int recv_all(DnsSock s, uint8_t *p, size_t n, double deadline) {
    size_t got = 0;
    while (got < n) {
        int left = (int)((deadline - net_time()) * 1000.0);
        if (left <= 0 || wait_readable(s, left) <= 0) return 0;
        int r = (int)recv(s, (char *)p + got, (int)(n - got), 0);
        if (r <= 0) return 0;
        got += (size_t)r;
    }
    return 1;
}

/* DnsClient.doTcpQuery: two-byte length prefix both ways */
static int tcp_query(const char *server, int port, const uint8_t *q, size_t qlen, int timeout_ms, uint8_t *buf, size_t cap) {
    char err[64];
    NetSocket ns = net_sock_connect(server, port, timeout_ms, err, sizeof err);
    if (ns == NET_INVALID_SOCKET) return -1;
    DnsSock s = (DnsSock)ns;
    net_sock_set_blocking(ns, 1);
    uint8_t *msg = xmalloc(qlen + 2);
    msg[0] = (uint8_t)(qlen >> 8); msg[1] = (uint8_t)qlen;
    memcpy(msg + 2, q, qlen);
    int ok = send(s, (const char *)msg, (int)(qlen + 2), 0) == (int)(qlen + 2);
    free(msg);
    int result = -1;
    double deadline = net_time() + timeout_ms / 1000.0;
    uint8_t lb[2];
    if (ok && recv_all(s, lb, 2, deadline)) {
        size_t n = (size_t)(lb[0] << 8 | lb[1]);
        if (n <= cap && recv_all(s, buf, n, deadline)) result = (int)n;
    }
    net_sock_close(ns);
    return result;
}

/* ------------------------------------------------------------------ name servers */
#define DNS_MAX_SERVERS 5

static int system_servers(char servers[][64]) {
    int n = 0;
#ifdef _WIN32
    typedef DWORD(WINAPI * GetNetworkParamsFn)(PFIXED_INFO, PULONG);
    HMODULE lib = LoadLibraryA("iphlpapi.dll");
    if (!lib) return 0;
    GetNetworkParamsFn fn = (GetNetworkParamsFn)(void (*)(void))GetProcAddress(lib, "GetNetworkParams");
    if (fn) {
        ULONG size = 0;
        fn(NULL, &size);
        if (size < sizeof(FIXED_INFO)) size = sizeof(FIXED_INFO);
        FIXED_INFO *info = xmalloc(size);
        if (fn(info, &size) == ERROR_SUCCESS)
            for (IP_ADDR_STRING *a = &info->DnsServerList; a && n < DNS_MAX_SERVERS; a = a->Next)
                if (a->IpAddress.String[0]) snprintf(servers[n++], 64, "%s", a->IpAddress.String);
        free(info);
    }
    FreeLibrary(lib);
#else
    FILE *f = fopen("/etc/resolv.conf", "r");
    if (!f) return 0;
    char line[512];
    while (n < DNS_MAX_SERVERS && fgets(line, sizeof line, f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (strncmp(p, "nameserver", 10) || (p[10] != ' ' && p[10] != '\t')) continue;
        p += 10;
        while (*p == ' ' || *p == '\t') p++;
        size_t l = 0;
        while (p[l] && !isspace((unsigned char)p[l]) && p[l] != '#' && p[l] != ';') l++;
        if (l == 0 || l >= 64) continue;
        memcpy(servers[n], p, l);
        servers[n][l] = 0;                           /* fe80::1%em0: getaddrinfo takes the scope as well */
        n++;
    }
    fclose(f);
#endif
    return n;
}

/* ------------------------------------------------------------------ lookup */
/* DnsClient.query over the given servers (port = 53 normally). Returns 1 with the SRV target / port, 0 otherwise. */
int net_srv_lookup_with(const char (*servers)[64], int nservers, int dns_port, const char *host, char *target, size_t tcap,
                        int *port, int timeout_ms) {
    if (!host || !host[0] || nservers <= 0 || !net_sock_init()) return 0;
    char name[600];
    snprintf(name, sizeof name, "_minecraft._tcp.%s", host);
    uint8_t xb[2];
    net_random_bytes(xb, 2);
    int xid = (xb[0] << 8 | xb[1]) % 0xFFFF;              /* random.nextInt(0xFFFF) */
    uint8_t q[600];
    size_t qlen = net_dns_make_query(name, xid, q, sizeof q);
    if (!qlen) return 0;
    uint8_t *buf = xmalloc(65536);
    int found = 0;
    for (int i = 0; i < nservers && !found; i++) {
        int n = udp_query(servers[i], dns_port, q, qlen, xid, timeout_ms, buf, 65536);
        if (n <= 0) continue;                                  /* no answer in time: next server */
        int tc = 0;
        int r = net_dns_parse_srv(buf, (size_t)n, xid, target, tcap, port, &tc);
        if (tc) {
            /* truncated: the same query over TCP, from this server on; the UDP answer stays if none works */
            for (int j = i; j < nservers; j++) {
                int n2 = tcp_query(servers[j], dns_port, q, qlen, timeout_ms, buf, 65536);
                if (n2 <= 0) continue;
                int r2 = net_dns_parse_srv(buf, (size_t)n2, xid, target, tcap, port, NULL);
                if (r2 == -1) continue;
                r = r2;
                break;
            }
        }
        if (r == -2) break;                                    /* NXDOMAIN is authoritative */
        if (r == 1) found = 1;
        else if (r == 0) break;                                /* an answer without SRV records: attribute null */
    }
    free(buf);
    return found;
}

int net_srv_lookup(const char *host, char *target, size_t tcap, int *port) {
    char servers[DNS_MAX_SERVERS][64];
    int n = system_servers(servers);
    if (n <= 0) return 0;                                      /* "No DNS servers configured" */
    return net_srv_lookup_with((const char (*)[64])servers, n, 53, host, target, tcap, port, 1000);
}

/* ServerAddress.fromString's port rule: port 25565 (typed or defaulted) asks DNS for the SRV record and, when there
 * is one, connects to (and names in the handshake) its target and port. */
void net_resolve_server_address(char *host, size_t host_len, int *port) {
    if (*port != NET_DEFAULT_PORT) return;
    char target[300];
    int p = NET_DEFAULT_PORT;
    if (!net_srv_lookup(host, target, sizeof target, &p)) return;
    snprintf(host, host_len, "%s", target);
    *port = p;
}
