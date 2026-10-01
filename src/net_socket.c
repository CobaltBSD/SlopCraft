/* net_socket.c - TCP sockets (Winsock 2 / BSD), connect with timeout on a connector thread, threads and mutexes.
 * (NetworkManager.createNetworkManagerAndConnect / GuiConnecting's "Server Connector" thread.) */
#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <winsock2.h>
#  include <ws2tcpip.h>
#  include <windows.h>
#  include <process.h>
#  include <intrin.h>
#else
#  include <sys/types.h>
#  include <sys/socket.h>
#  include <sys/select.h>
#  include <sys/time.h>
#  include <netinet/in.h>
#  include <netinet/tcp.h>
#  include <arpa/inet.h>
#  include <netdb.h>
#  include <unistd.h>
#  include <fcntl.h>
#  include <errno.h>
#  include <pthread.h>
#  include <time.h>
#endif
#include "net.h"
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

/* wait until writable (connect finished) */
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
#ifdef _WIN32
    if (FD_ISSET(s, &es)) return -1;
#endif
    return 1;
}

NetSocket net_sock_connect(const char *host, int port, int timeout_ms, char *err, size_t errlen) {
    if (!net_sock_init()) { set_err(err, errlen, "Winsock initialisation failed"); return NET_INVALID_SOCKET; }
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
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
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

/* ip NULL or "" binds every interface (the server's default server-ip=), otherwise a dotted-quad address;
 * *port 0 picks a free one and is filled in with what was bound. */
NetSocket net_sock_listen_on(const char *ip, int *port) {
    if (!net_sock_init()) return NET_INVALID_SOCKET;
    RawSock s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
#ifdef _WIN32
    if (s == INVALID_SOCKET) return NET_INVALID_SOCKET;
#else
    if (s < 0) return NET_INVALID_SOCKET;
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
#endif
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    if (!ip || !*ip) a.sin_addr.s_addr = htonl(INADDR_ANY);
    else if (!strcmp(ip, "localhost")) a.sin_addr.s_addr = htonl(0x7F000001);
    else a.sin_addr.s_addr = inet_addr(ip);
    a.sin_port = htons((unsigned short)(port ? *port : 0));
    /* SOMAXCONN: the server accepts the whole backlog each tick, unlike the 4 the test listener needs */
    if (bind(s, (struct sockaddr *)&a, sizeof a) != 0 || listen(s, SOMAXCONN) != 0) {
        net_sock_close((NetSocket)s);
        return NET_INVALID_SOCKET;
    }
    socklen_t al = sizeof a;
    getsockname(s, (struct sockaddr *)&a, &al);
    if (port) *port = ntohs(a.sin_port);
    return (NetSocket)s;
}

NetSocket net_sock_listen(int *port) { return net_sock_listen_on("localhost", port); }

/* EntityPlayerMP.getPlayerIP / the "/1.2.3.4:5678" of SocketAddress.toString */
int net_sock_peer_ip(NetSocket s, char *out, size_t n) {
    struct sockaddr_in a;
    socklen_t al = sizeof a;
    if (!n) return 0;
    out[0] = 0;
    if (getpeername(RAW(s), (struct sockaddr *)&a, &al) != 0) return 0;
    const char *p = inet_ntoa(a.sin_addr);
    snprintf(out, n, "%s", p ? p : "");
    return out[0] != 0;
}

int net_sock_peer_port(NetSocket s) {
    struct sockaddr_in a;
    socklen_t al = sizeof a;
    if (getpeername(RAW(s), (struct sockaddr *)&a, &al) != 0) return 0;
    return ntohs(a.sin_port);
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

/* ------------------------------------------------------------------ threads */
struct NetThread {
#ifdef _WIN32
    HANDLE h;
    DWORD id;
#else
    pthread_t t;
#endif
};

typedef struct { void (*fn)(void *); void *arg; } ThreadStart;

#ifdef _WIN32
static unsigned __stdcall thread_main(void *p) {
#else
static void *thread_main(void *p) {
#endif
    ThreadStart st = *(ThreadStart *)p;
    free(p);
    st.fn(st.arg);
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

/* The stack every thread started here gets. The integrated server's thread runs the whole game on it, and with
 * the Forge layer loaded it also runs Java: a mod's item use calls back into the engine (a dimension change that
 * builds a portal, lighting included) with the JVM's frames and guard zones already on the same stack. The
 * platform default (1 MiB on Windows, set by the linker) is not enough for that; this is reserved address space,
 * committed only as it is used. */
#define NET_THREAD_STACK (16u << 20)

NetThread *net_thread_start(void (*fn)(void *), void *arg) {
    NetThread *t = xcalloc(1, sizeof *t);
    ThreadStart *st = xmalloc(sizeof *st);
    st->fn = fn;
    st->arg = arg;
#ifdef _WIN32
    {
        unsigned id = 0;
        t->h = (HANDLE)_beginthreadex(NULL, NET_THREAD_STACK, thread_main, st, STACK_SIZE_PARAM_IS_A_RESERVATION, &id);
        t->id = (DWORD)id;
    }
    if (!t->h) { free(st); free(t); return NULL; }
#else
    {
        pthread_attr_t at;
        int rc;
        pthread_attr_init(&at);
        pthread_attr_setstacksize(&at, NET_THREAD_STACK);
        rc = pthread_create(&t->t, &at, thread_main, st);
        pthread_attr_destroy(&at);
        if (rc != 0) { free(st); free(t); return NULL; }
    }
#endif
    return t;
}

/* "am I that thread?" - so a caller can tell whether work handed to a thread has to be deferred or can just be
 * done, when the caller may be either that thread or another one (server_net.c's shareToLAN) */
int net_thread_is_current(NetThread *t) {
    if (!t) return 0;
#ifdef _WIN32
    return GetCurrentThreadId() == t->id;
#else
    return pthread_equal(pthread_self(), t->t) != 0;
#endif
}

void net_thread_join(NetThread *t) {
    if (!t) return;
#ifdef _WIN32
    WaitForSingleObject(t->h, INFINITE);
    CloseHandle(t->h);
#else
    pthread_join(t->t, NULL);
#endif
    free(t);
}

void net_thread_detach(NetThread *t) {
    if (!t) return;
#ifdef _WIN32
    CloseHandle(t->h);
#else
    pthread_detach(t->t);
#endif
    free(t);
}

struct NetMutex {
#ifdef _WIN32
    CRITICAL_SECTION cs;
#else
    pthread_mutex_t m;
#endif
};

NetMutex *net_mutex_new(void) {
    NetMutex *m = xcalloc(1, sizeof *m);
#ifdef _WIN32
    InitializeCriticalSection(&m->cs);
#else
    pthread_mutex_init(&m->m, NULL);
#endif
    return m;
}
void net_mutex_lock(NetMutex *m) {
#ifdef _WIN32
    EnterCriticalSection(&m->cs);
#else
    pthread_mutex_lock(&m->m);
#endif
}
void net_mutex_unlock(NetMutex *m) {
#ifdef _WIN32
    LeaveCriticalSection(&m->cs);
#else
    pthread_mutex_unlock(&m->m);
#endif
}
void net_mutex_free(NetMutex *m) {
    if (!m) return;
#ifdef _WIN32
    DeleteCriticalSection(&m->cs);
#else
    pthread_mutex_destroy(&m->m);
#endif
    free(m);
}

void net_sleep_ms(int ms) {
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
#endif
}

double net_time(void) {
#ifdef _WIN32
    static LARGE_INTEGER freq;
    LARGE_INTEGER now;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart / (double)freq.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
#endif
}

/* The CPU time the calling thread has used, in seconds: what a measurement on a shared machine can rely on when the
 * wall clock also counts the time the thread spent waiting for a core. On Windows the thread's cycle count (exact,
 * where GetThreadTimes moves in 15.6 ms steps) over the TSC rate, which is measured against the performance counter
 * from the first call on. */
double net_thread_cpu_seconds(void) {
#ifdef _WIN32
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

int net_mutex_trylock(NetMutex *m) {
#ifdef _WIN32
    return TryEnterCriticalSection(&m->cs) != 0;
#else
    return pthread_mutex_trylock(&m->m) == 0;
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
