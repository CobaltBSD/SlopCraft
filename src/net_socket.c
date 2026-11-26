/* net_socket.c - TCP sockets (Winsock 2 / BSD), connect with timeout on a connector thread, threads and mutexes.
 * (NetworkManager.createNetworkManagerAndConnect / GuiConnecting's "Server Connector" thread.) */
#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <winsock2.h>
#  include <ws2tcpip.h>
#  include <windows.h>
#  if defined(__x86_64__) || defined(_M_X64)
#    include <intrin.h>   /* __rdtsc */
#  endif
#else
#  include <sys/types.h>
#  include <sys/socket.h>
#  include <sys/ioctl.h>
#  include <sys/select.h>
#  include <sys/time.h>
#  include <poll.h>
#  include <netinet/in.h>
#  include <netinet/tcp.h>
#  include <arpa/inet.h>
#  include <netdb.h>
#  include <unistd.h>
#  include <fcntl.h>
#  include <errno.h>
#  include <time.h>
#endif
#include "net.h"
#include "sc_thread.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#ifdef _WIN32
typedef SOCKET RawSock;
#define RAW(s) ((SOCKET)(s))
#define SOCK_ERR() WSAGetLastError()
#define WOULD_BLOCK(e) ((e) == WSAEWOULDBLOCK || (e) == WSAEINPROGRESS)
#else
typedef int RawSock;
#define RAW(s) ((int)(s))
#define SOCK_ERR() errno
#define WOULD_BLOCK(e) ((e) == EWOULDBLOCK || (e) == EAGAIN || (e) == EINPROGRESS)
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif
#endif

static int sock_inited;

int net_sock_init(void) {
    if (sock_inited) return 1;
#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 0;
#endif
    sock_inited = 1;
    return 1;
}

void net_sock_set_blocking(NetSocket s, int blocking) {
#ifdef _WIN32
    u_long mode = blocking ? 0 : 1;
    ioctlsocket(RAW(s), FIONBIO, &mode);
#else
    int fl = fcntl(RAW(s), F_GETFL, 0);
    if (fl < 0) return;
    fcntl(RAW(s), F_SETFL, blocking ? (fl & ~O_NONBLOCK) : (fl | O_NONBLOCK));
#endif
}

void net_sock_set_recv_timeout(NetSocket s, int timeout_ms) {
#ifdef _WIN32
    DWORD ms = (DWORD)timeout_ms;
    setsockopt(RAW(s), SOL_SOCKET, SO_RCVTIMEO, (const char *)&ms, sizeof ms);
#else
    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    setsockopt(RAW(s), SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
#endif
}

void net_sock_close(NetSocket s) {
    if (s == NET_INVALID_SOCKET) return;
#ifdef _WIN32
    closesocket(RAW(s));
#else
    close(RAW(s));
#endif
}

static void set_err(char *err, size_t n, const char *msg) {
    if (err && n) snprintf(err, n, "%s", msg);
}

/* wait until readable, or writable (connect finished). POSIX: poll(2), because select's fd_set is a bitmap of
 * FD_SETSIZE (1024) bits and FD_SET of a descriptor past it writes outside the set - which a server with no fixed
 * connection cap (server_net.c conn_add) reaches. Windows' fd_set is an array of handles, which has no such limit
 * on the value, so it keeps select. */
#ifndef _WIN32
static int wait_fd(RawSock s, int write, int timeout_ms) {
    struct pollfd p;
    p.fd = s;
    p.events = write ? POLLOUT : POLLIN;
    p.revents = 0;
    int r = poll(&p, 1, timeout_ms < 0 ? -1 : timeout_ms);
    if (r < 0) return errno == EINTR ? 0 : -1;   /* a signal (the server's SIGINT) is not a broken socket */
    if (r == 0) return 0;
    if (p.revents & POLLNVAL) return -1;
    return 1;                                    /* ready, or an error / hang-up the next call reports */
}
#else
static int wait_fd(RawSock s, int write, int timeout_ms) {
    fd_set rs, ws, es;
    FD_ZERO(&rs); FD_ZERO(&ws); FD_ZERO(&es);
    if (write) FD_SET(s, &ws); else FD_SET(s, &rs);
    FD_SET(s, &es);
    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    int r = select((int)s + 1, &rs, &ws, &es, timeout_ms < 0 ? NULL : &tv);
    if (r < 0) return -1;
    if (r == 0) return 0;
    if (FD_ISSET(s, &es)) return -1;
    return 1;
}
#endif

NetSocket net_sock_connect(const char *host, int port, int timeout_ms, char *err, size_t errlen) {
    if (!net_sock_init()) { set_err(err, errlen, "Winsock initialisation failed"); return NET_INVALID_SOCKET; }
    if (port < 0 || port > 65535) {   /* new InetSocketAddress(host, port) */
        char msg[64];
        snprintf(msg, sizeof msg, "port out of range:%d", port);
        set_err(err, errlen, msg);
        return NET_INVALID_SOCKET;
    }
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    char ports[16];
    snprintf(ports, sizeof ports, "%d", port);
    const char *h = host;
    char stripped[256];
    if (host[0] == '[') {   /* [ipv6] */
        snprintf(stripped, sizeof stripped, "%s", host + 1);
        char *e = strchr(stripped, ']');
        if (e) *e = 0;
        h = stripped;
    }
    if (getaddrinfo(h, ports, &hints, &res) != 0 || !res) {
        char msg[300];
        snprintf(msg, sizeof msg, "Unknown host '%s'", host);
        set_err(err, errlen, msg);
        return NET_INVALID_SOCKET;
    }
    NetSocket result = NET_INVALID_SOCKET;
    set_err(err, errlen, "Connection refused");
    double deadline = net_time() + timeout_ms / 1000.0;
    /* InetAddress.getByName answers IPv4 before IPv6 (java.net.preferIPv6Addresses is false), and that is the
     * address vanilla connects to; the others are tried after it rather than not at all */
    struct addrinfo *order[64];
    int norder = 0;
    for (int pass = 0; pass < 2; pass++)
        for (struct addrinfo *ai = res; ai && norder < 64; ai = ai->ai_next)
            if ((ai->ai_family == AF_INET) == (pass == 0)) order[norder++] = ai;
    for (int oi = 0; oi < norder; oi++) {
        struct addrinfo *ai = order[oi];
        RawSock s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
#ifdef _WIN32
        if (s == INVALID_SOCKET) continue;
#else
        if (s < 0) continue;
#endif
        net_sock_set_blocking((NetSocket)s, 0);
        int r = connect(s, ai->ai_addr, (int)ai->ai_addrlen);
        int ok = 0;
        if (r == 0) ok = 1;
        else if (WOULD_BLOCK(SOCK_ERR())) {
            int left = (int)((deadline - net_time()) * 1000.0);
            if (left < 1) left = 1;
            int w = wait_fd(s, 1, left);
            if (w > 0) {
                int soerr = 0;
                socklen_t sl = sizeof soerr;
                getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&soerr, &sl);
                ok = soerr == 0;
                if (!ok) set_err(err, errlen, "Connection refused");
            } else if (w == 0) {
                set_err(err, errlen, "Connection timed out");
            } else {
                set_err(err, errlen, "Connection refused");
            }
        }
        if (ok) {
            int one = 1;
            setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (char *)&one, sizeof one);
            result = (NetSocket)s;
            break;
        }
        net_sock_close((NetSocket)s);
        if (net_time() >= deadline) break;
    }
    freeaddrinfo(res);
    if (result != NET_INVALID_SOCKET && err && errlen) err[0] = 0;
    return result;
}

int net_sock_send(NetSocket s, const uint8_t *p, size_t n) {
    if (n == 0) return 0;
    int chunk = n > 1 << 30 ? 1 << 30 : (int)n;
#ifdef _WIN32
    int r = send(RAW(s), (const char *)p, chunk, 0);
#else
    int r = (int)send(RAW(s), p, (size_t)chunk, MSG_NOSIGNAL);
#endif
    if (r < 0) return WOULD_BLOCK(SOCK_ERR()) ? 0 : -1;
    return r;
}

int net_sock_recv(NetSocket s, uint8_t *p, size_t n) {
    int chunk = n > 1 << 30 ? 1 << 30 : (int)n;
#ifdef _WIN32
    int r = recv(RAW(s), (char *)p, chunk, 0);
#else
    int r = (int)recv(RAW(s), p, (size_t)chunk, 0);
#endif
    if (r == 0) return -1;             /* orderly shutdown */
    if (r < 0) return WOULD_BLOCK(SOCK_ERR()) ? 0 : -1;
    return r;
}

int net_sock_wait_readable(NetSocket s, int timeout_ms) { return wait_fd(RAW(s), 0, timeout_ms); }

/* [simperf] readable or writable, whichever comes first (a reader thread with output the socket could not take) */
int net_sock_wait_readwrite(NetSocket s, int timeout_ms) {
    RawSock r = RAW(s);
    fd_set rs, ws, es;
    FD_ZERO(&rs); FD_ZERO(&ws); FD_ZERO(&es);
    FD_SET(r, &rs); FD_SET(r, &ws); FD_SET(r, &es);
    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    int n = select((int)r + 1, &rs, &ws, &es, timeout_ms < 0 ? NULL : &tv);
    if (n < 0) return -1;
    if (n == 0) return 0;
#ifdef _WIN32
    if (FD_ISSET(r, &es)) return -1;
#endif
    return 1;
}

int net_sock_pending(NetSocket s) {
#ifdef _WIN32
    u_long n = 0;
    if (ioctlsocket(RAW(s), FIONREAD, &n) != 0) return -1;
#else
    int n = 0;
    if (ioctl(RAW(s), FIONREAD, &n) != 0) return -1;
#endif
    return (int)n;
}

/* InetAddress.getHostAddress of an address as Java holds it: an IPv4-mapped IPv6 address (what a dual-stack socket
 * reports for an IPv4 peer) is an Inet4Address, dotted quad; any other IPv6 address is Inet6Address's
 * numericToTextFormat - eight groups of lower-case hex without leading zeros and without "::" compression - with
 * "%" and the numeric scope id when the address has one (Java sets scope_id from the socket address and prints it
 * that way when no interface name is attached, which is the case for an accepted socket's peer). */
static int java_host_address(const struct sockaddr *sa, char *out, size_t n, int *port) {
    if (sa->sa_family == AF_INET) {
        const struct sockaddr_in *a = (const struct sockaddr_in *)sa;
        const unsigned char *b = (const unsigned char *)&a->sin_addr;
        snprintf(out, n, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
        if (port) *port = ntohs(a->sin_port);
        return 1;
    }
    if (sa->sa_family == AF_INET6) {
        const struct sockaddr_in6 *a = (const struct sockaddr_in6 *)sa;
        const unsigned char *b = (const unsigned char *)&a->sin6_addr;
        if (port) *port = ntohs(a->sin6_port);
        static const unsigned char mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
        if (!memcmp(b, mapped, 12)) { snprintf(out, n, "%u.%u.%u.%u", b[12], b[13], b[14], b[15]); return 1; }
        size_t k = 0;
        for (int g = 0; g < 8 && k < n; g++) {
            int r = snprintf(out + k, n - k, g ? ":%x" : "%x", (unsigned)(b[g * 2] << 8 | b[g * 2 + 1]));
            if (r < 0) break;
            k += (size_t)r;
        }
        if (a->sin6_scope_id && k < n) snprintf(out + k, n - k, "%%%lu", (unsigned long)a->sin6_scope_id);
        return 1;
    }
    if (n) out[0] = 0;
    return 0;
}

/* ip NULL or "" binds every interface (the server's default server-ip=), otherwise that address or name;
 * *port 0 picks a free one and is filled in with what was bound.
 *
 * Every interface is Java's wildcard: new InetSocketAddress(port) is the IPv6 "::" wherever the system has IPv6, and
 * Java's sockets are dual-stack, so IPv4 clients arrive as IPv4-mapped peers on the same socket. Here: an AF_INET6
 * socket with IPV6_V6ONLY off bound to in6addr_any, falling back to IPv4's INADDR_ANY where the system cannot (no
 * IPv6, or no dual-stack). A named address resolves as InetAddress.getByName does, IPv4 answers before IPv6 (Java's
 * default preference), and "localhost" is 127.0.0.1. */
static RawSock bind_listen(const struct sockaddr *sa, int salen, int dual) {
    RawSock s = socket(sa->sa_family, SOCK_STREAM, IPPROTO_TCP);
#ifdef _WIN32
    if (s == INVALID_SOCKET) return s;
#else
    if (s < 0) return s;
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
#endif
    if (sa->sa_family == AF_INET6) {
        int v6only = dual ? 0 : 1;
        if (setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, (const char *)&v6only, sizeof v6only) != 0 && dual) {
            net_sock_close((NetSocket)s);
#ifdef _WIN32
            return INVALID_SOCKET;
#else
            return -1;
#endif
        }
    }
    /* SOMAXCONN: the server accepts the whole backlog each tick, unlike the 4 the test listener needs */
    if (bind(s, sa, salen) != 0 || listen(s, SOMAXCONN) != 0) {
        net_sock_close((NetSocket)s);
#ifdef _WIN32
        return INVALID_SOCKET;
#else
        return -1;
#endif
    }
    return s;
}

NetSocket net_sock_listen_on(const char *ip, int *port) {
    if (!net_sock_init()) return NET_INVALID_SOCKET;
    unsigned short want = (unsigned short)(port ? *port : 0);
    RawSock s;
#ifdef _WIN32
    s = INVALID_SOCKET;
#else
    s = -1;
#endif
    if (!ip || !*ip) {
        struct sockaddr_in6 a6;
        memset(&a6, 0, sizeof a6);
        a6.sin6_family = AF_INET6;
        a6.sin6_addr = in6addr_any;
        a6.sin6_port = htons(want);
        s = bind_listen((struct sockaddr *)&a6, sizeof a6, 1);
        if (s == (RawSock)NET_INVALID_SOCKET) {
            struct sockaddr_in a;
            memset(&a, 0, sizeof a);
            a.sin_family = AF_INET;
            a.sin_addr.s_addr = htonl(INADDR_ANY);
            a.sin_port = htons(want);
            s = bind_listen((struct sockaddr *)&a, sizeof a, 0);
        }
    } else if (!strcmp(ip, "localhost")) {
        struct sockaddr_in a;
        memset(&a, 0, sizeof a);
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(0x7F000001);
        a.sin_port = htons(want);
        s = bind_listen((struct sockaddr *)&a, sizeof a, 0);
    } else {
        const char *h = ip;
        char stripped[256];
        if (ip[0] == '[') {   /* a bracketed IPv6 literal */
            snprintf(stripped, sizeof stripped, "%s", ip + 1);
            char *e = strchr(stripped, ']');
            if (e) *e = 0;
            h = stripped;
        }
        struct addrinfo hints, *res = NULL;
        memset(&hints, 0, sizeof hints);
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_protocol = IPPROTO_TCP;
        char ports[16];
        snprintf(ports, sizeof ports, "%u", (unsigned)want);
        if (getaddrinfo(h, ports, &hints, &res) == 0 && res) {
            const struct addrinfo *pick = NULL;
            for (const struct addrinfo *ai = res; ai && !pick; ai = ai->ai_next) if (ai->ai_family == AF_INET) pick = ai;
            for (const struct addrinfo *ai = res; ai && !pick; ai = ai->ai_next) if (ai->ai_family == AF_INET6) pick = ai;
            if (pick) s = bind_listen(pick->ai_addr, (int)pick->ai_addrlen, 0);
            freeaddrinfo(res);
        }
    }
    if (s == (RawSock)NET_INVALID_SOCKET) return NET_INVALID_SOCKET;
    struct sockaddr_storage got;
    socklen_t al = sizeof got;
    if (port && getsockname(s, (struct sockaddr *)&got, &al) == 0) {
        int p = 0;
        char tmp[80];
        java_host_address((struct sockaddr *)&got, tmp, sizeof tmp, &p);
        *port = p;
    }
    return (NetSocket)s;
}

NetSocket net_sock_listen(int *port) { return net_sock_listen_on("localhost", port); }

int net_sock_peer_string(NetSocket s, char *out, size_t n) {
    struct sockaddr_storage a;
    socklen_t al = sizeof a;
    if (!n) return 0;
    out[0] = 0;
    if (getpeername(RAW(s), (struct sockaddr *)&a, &al) != 0) return 0;
    char host[80];
    int port = 0;
    if (!java_host_address((struct sockaddr *)&a, host, sizeof host, &port)) return 0;
    snprintf(out, n, "/%s:%d", host, port);   /* InetSocketAddress.toString (Java 8): InetAddress.toString + ":" + port */
    return 1;
}

/* the peer's address as InetAddress.getHostAddress gives it (dotted quad, Java's IPv6 form) */
int net_sock_peer_ip(NetSocket s, char *out, size_t n) {
    struct sockaddr_storage a;
    socklen_t al = sizeof a;
    if (!n) return 0;
    out[0] = 0;
    if (getpeername(RAW(s), (struct sockaddr *)&a, &al) != 0) return 0;
    return java_host_address((struct sockaddr *)&a, out, n, NULL) && out[0];
}

int net_sock_peer_port(NetSocket s) {
    struct sockaddr_storage a;
    socklen_t al = sizeof a;
    char tmp[80];
    int port = 0;
    if (getpeername(RAW(s), (struct sockaddr *)&a, &al) != 0) return 0;
    java_host_address((struct sockaddr *)&a, tmp, sizeof tmp, &port);
    return port;
}

int net_sock_local_port(NetSocket s) {
    struct sockaddr_storage a;
    socklen_t al = sizeof a;
    char tmp[80];
    int port = 0;
    if (getsockname(RAW(s), (struct sockaddr *)&a, &al) != 0) return 0;
    java_host_address((struct sockaddr *)&a, tmp, sizeof tmp, &port);
    return port;
}

NetSocket net_sock_accept(NetSocket listener, int timeout_ms) {
    if (wait_fd(RAW(listener), 0, timeout_ms) <= 0) return NET_INVALID_SOCKET;
    RawSock s = accept(RAW(listener), NULL, NULL);
#ifdef _WIN32
    if (s == INVALID_SOCKET) return NET_INVALID_SOCKET;
#else
    if (s < 0) return NET_INVALID_SOCKET;
#endif
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (char *)&one, sizeof one);
    return (NetSocket)s;
}

/* ------------------------------------------------------------------ threads
 * Handles over sc_thread.h's primitives: the callers keep pointers (a NetThread in the server, a NetMutex in a dozen
 * files), and this is where those come from. */
struct NetThread { ScThread t; };

/* The stack every thread started here gets. The integrated server's thread runs the whole game on it, and with
 * the Forge layer loaded it also runs Java: a mod's item use calls back into the engine (a dimension change that
 * builds a portal, lighting included) with the JVM's frames and guard zones already on the same stack. The
 * platform default (1 MiB on Windows, set by the linker) is not enough for that; this is reserved address space,
 * committed only as it is used. */
#define NET_THREAD_STACK (16u << 20)

NetThread *net_thread_start(void (*fn)(void *), void *arg) {
    NetThread *t = xcalloc(1, sizeof *t);
    if (!sc_thread_start_stack(&t->t, fn, arg, NET_THREAD_STACK)) { free(t); return NULL; }
    return t;
}

/* "am I that thread?" - so a caller can tell whether work handed to a thread has to be deferred or can just be
 * done, when the caller may be either that thread or another one (server_net.c's shareToLAN) */
int net_thread_is_current(NetThread *t) { return t && sc_thread_is_current(&t->t); }

void net_thread_join(NetThread *t) {
    if (!t) return;
    sc_thread_join(&t->t);
    free(t);
}

void net_thread_detach(NetThread *t) {
    if (!t) return;
    sc_thread_detach(&t->t);
    free(t);
}

struct NetMutex { ScMutex m; };

NetMutex *net_mutex_new(void) {
    NetMutex *m = xcalloc(1, sizeof *m);
    sc_mutex_init(&m->m);
    return m;
}
void net_mutex_lock(NetMutex *m) { sc_mutex_lock(&m->m); }
void net_mutex_unlock(NetMutex *m) { sc_mutex_unlock(&m->m); }
int net_mutex_trylock(NetMutex *m) { return sc_mutex_trylock(&m->m); }
void net_mutex_free(NetMutex *m) {
    if (!m) return;
    sc_mutex_free(&m->m);
    free(m);
}

void net_sleep_ms(int ms) { sc_sleep_ms(ms); }

double net_time(void) { return sc_mono_time(); }

/* The CPU time the calling thread has used, in seconds: what a measurement on a shared machine can rely on when the
 * wall clock also counts the time the thread spent waiting for a core. On Windows x86_64 the thread's cycle count
 * (exact, where GetThreadTimes moves in 15.6 ms steps) over the TSC rate, which is measured against the performance
 * counter from the first call on. Windows on arm64 has no TSC to measure the cycle count's rate by, so it takes
 * GetThreadTimes' coarser kernel + user time. */
double net_thread_cpu_seconds(void) {
#if defined(_WIN32) && !(defined(__x86_64__) || defined(_M_X64))
    FILETIME created, exited, kernel, user;
    if (!GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)) return 0.0;
    ULARGE_INTEGER k, u;
    k.LowPart = kernel.dwLowDateTime; k.HighPart = kernel.dwHighDateTime;
    u.LowPart = user.dwLowDateTime; u.HighPart = user.dwHighDateTime;
    return (double)(k.QuadPart + u.QuadPart) * 1e-7;   /* 100 ns units */
#elif defined(_WIN32)
    static double t0;
    static unsigned long long c0;
    static double rate;      /* TSC ticks per second */
    ULONG64 cyc = 0;
    QueryThreadCycleTime(GetCurrentThread(), &cyc);
    unsigned long long tsc = __rdtsc();
    double now = net_time();
    if (t0 == 0.0) { t0 = now; c0 = tsc; }
    if (now - t0 > 0.5) rate = (double)(tsc - c0) / (now - t0);
    return rate > 0 ? (double)cyc / rate : (double)cyc / 3.0e9;
#else
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
#endif
}

/* ------------------------------------------------------------------ connector thread */
struct NetConnector {
    NetMutex *lock;
    NetThread *thread;
    char host[256];
    int port, timeout_ms;
    int done, cancelled;
    NetSocket sock;
    char err[256];
    char resolved_host[256];   /* ServerAddress after the SRV lookup: what the handshake names */
    int resolved_port;
};

static void connector_free(NetConnector *c) {
    net_mutex_free(c->lock);
    free(c);
}

static void connector_main(void *arg) {
    NetConnector *c = arg;
    char err[256];
    /* ServerAddress.fromString: port 25565 goes through the _minecraft._tcp SRV record first */
    char host[256];
    int port = c->port;
    snprintf(host, sizeof host, "%s", c->host);
    net_resolve_server_address(host, sizeof host, &port);
    NetSocket s = net_sock_connect(host, port, c->timeout_ms, err, sizeof err);
    net_mutex_lock(c->lock);
    int cancelled = c->cancelled;
    if (!cancelled) {
        c->sock = s;
        snprintf(c->err, sizeof c->err, "%s", err);
        snprintf(c->resolved_host, sizeof c->resolved_host, "%s", host);
        c->resolved_port = port;
        c->done = 1;
    }
    net_mutex_unlock(c->lock);
    if (cancelled) {
        net_sock_close(s);
        connector_free(c);   /* the owner detached the thread when cancelling */
    }
}

NetConnector *net_connector_start(const char *host, int port, int timeout_ms) {
    net_sock_init();
    NetConnector *c = xcalloc(1, sizeof *c);
    c->lock = net_mutex_new();
    snprintf(c->host, sizeof c->host, "%s", host);
    c->port = port;
    c->timeout_ms = timeout_ms;
    c->sock = NET_INVALID_SOCKET;
    c->thread = net_thread_start(connector_main, c);
    if (!c->thread) {
        c->done = 1;
        snprintf(c->err, sizeof c->err, "could not start connector thread");
    }
    return c;
}

int net_connector_poll(NetConnector *c, NetSocket *out, char *err, size_t errlen, char *host, size_t host_len, int *port) {
    net_mutex_lock(c->lock);
    int done = c->done;
    net_mutex_unlock(c->lock);
    if (!done) return 0;
    net_thread_join(c->thread);
    NetSocket s = c->sock;
    if (err && errlen) snprintf(err, errlen, "%s", c->err);
    if (host && host_len && c->resolved_host[0]) snprintf(host, host_len, "%s", c->resolved_host);
    if (port && c->resolved_port > 0) *port = c->resolved_port;
    connector_free(c);
    *out = s;
    return s == NET_INVALID_SOCKET ? -1 : 1;
}

void net_connector_cancel(NetConnector *c) {
    if (!c) return;
    net_mutex_lock(c->lock);
    int done = c->done;
    if (!done) c->cancelled = 1;
    net_mutex_unlock(c->lock);
    if (done) {
        net_thread_join(c->thread);
        net_sock_close(c->sock);
        connector_free(c);
    } else {
        net_thread_detach(c->thread);   /* the thread frees c when connect() returns */
    }
}
