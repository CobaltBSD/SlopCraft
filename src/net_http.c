/* net_http.c - the HTTP GET that HttpUtil.downloadResourcePack makes through java.net.HttpURLConnection, written to a
 * file: http:// over a plain socket, https:// through the TLS layer src/tls/net_tls.c registers (g_http_tls; the
 * game links it, the unit tests do not, so there https answers "no TLS"). HttpURLConnection's behaviour is kept
 * where a server can see it: redirects followed for 301/302/303/307 within the same protocol, at most 20 of them
 * ("Server redirected too many times (20)"), a status of 400 or more is an IOException ("Server returned HTTP
 * response code: N for URL: ..."), chunked and Content-Length bodies, and the default request headers. */
#include "net.h"
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <sys/stat.h>
#include "options.h"        /* options_java_float: Float.toString for the size messages */

const NetTlsOps *g_http_tls;
char g_http_java_root[1024];
int g_http_read_timeout_ms;

static int strcasecmp_ascii(const char *a, const char *b) {
    for (;; a++, b++) {
        int x = tolower((unsigned char)*a), y = tolower((unsigned char)*b);
        if (x != y || !x) return x - y;
    }
}

static int64_t file_size(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return -1;
    return (int64_t)st.st_size;
}

typedef struct {
    NetSocket s;
    void *tls;
    uint8_t buf[16384];
    size_t pos, len;
    volatile int *cancel;
    int timed_out;              /* hc_fill gave up after g_http_read_timeout_ms */
} HttpConn;

static int hc_write(HttpConn *c, const uint8_t *p, size_t n) {
    while (n) {
        int r;
        if (c->tls) r = g_http_tls->write(c->tls, p, n);
        else {
            r = net_sock_send(c->s, p, n);
            if (r == 0) { if (net_sock_wait_readable(c->s, 10) < 0) return 0; continue; }
        }
        if (r <= 0) return 0;
        p += r;
        n -= (size_t)r;
    }
    return 1;
}

/* g_http_read_timeout_ms (less a little: SO_RCVTIMEO's own clock) has gone by since `from` */
static int waited_out(double from) {
    return g_http_read_timeout_ms > 0 && (net_time() - from) * 1000.0 >= g_http_read_timeout_ms - 50;
}

/* the next bytes of the stream: >0 read, 0 end of stream, -1 error, cancelled, or g_http_read_timeout_ms without
 * a byte (c->timed_out; through TLS it is the socket's SO_RCVTIMEO, set by net_http_download, that ends the
 * blocking read, which libssl reports as an unclean end: told apart from one by the time it took) */
static int hc_fill(HttpConn *c) {
    if (c->pos < c->len) return (int)(c->len - c->pos);
    c->pos = c->len = 0;
    double from = g_http_read_timeout_ms > 0 ? net_time() : 0;
    for (;;) {
        if (c->cancel && *c->cancel) return -1;
        if (c->tls) {
            int r = g_http_tls->read(c->tls, c->buf, sizeof c->buf);
            if (r <= 0 && waited_out(from)) { c->timed_out = 1; return -1; }
            if (r < 0) return -1;
            c->len = (size_t)r;
            return r;
        }
        int w = net_sock_wait_readable(c->s, 200);
        if (w < 0) return -1;
        if (w == 0 && waited_out(from)) { c->timed_out = 1; return -1; }
        if (w == 0) continue;
        int r = net_sock_recv(c->s, c->buf, sizeof c->buf);
        if (r < 0) return 0;         /* the peer closed: the end of an unframed body */
        if (r == 0) continue;
        c->len = (size_t)r;
        return r;
    }
}

static int hc_line(HttpConn *c, char *out, size_t n) {
    size_t k = 0;
    for (;;) {
        if (hc_fill(c) <= 0) { out[k] = 0; return k > 0; }
        uint8_t ch = c->buf[c->pos++];
        if (ch == '\n') break;
        if (ch != '\r' && k + 1 < n) out[k++] = (char)ch;
    }
    out[k] = 0;
    return 1;
}

static int hc_read(HttpConn *c, uint8_t *p, size_t n) {
    int r = hc_fill(c);
    if (r <= 0) return r;
    size_t k = c->len - c->pos < n ? c->len - c->pos : n;
    memcpy(p, c->buf + c->pos, k);
    c->pos += k;
    return (int)k;
}

static void hc_close(HttpConn *c) {
    if (c->tls) g_http_tls->close(c->tls);
    c->tls = NULL;
    if (c->s != NET_INVALID_SOCKET) net_sock_close(c->s);
    c->s = NET_INVALID_SOCKET;
}

/* java.net.URL: scheme://host[:port][/path][?query]; the reference (#...) is not sent */
typedef struct { int https; char host[256]; int port; char path[2048]; } Url;

static int url_parse(const char *u, Url *o) {
    memset(o, 0, sizeof *o);
    const char *p;
    if (!strncmp(u, "http://", 7)) { p = u + 7; o->port = 80; }
    else if (!strncmp(u, "https://", 8)) { p = u + 8; o->https = 1; o->port = 443; }
    else return 0;
    const char *end = p;
    while (*end && *end != '/' && *end != '?' && *end != '#') end++;
    const char *at = NULL;
    for (const char *q = p; q < end; q++) if (*q == '@') at = q;   /* user info is not sent as a host */
    if (at) p = at + 1;
    size_t hl = (size_t)(end - p);
    const char *colon = NULL;
    if (*p == '[') {
        const char *rb = memchr(p, ']', hl);
        if (!rb) return 0;
        if (rb + 1 < end && rb[1] == ':') colon = rb + 1;
        size_t l = (size_t)(rb - p - 1);
        if (l >= sizeof o->host) return 0;
        memcpy(o->host, p + 1, l);
        o->host[l] = 0;
    } else {
        for (const char *q = p; q < end; q++) if (*q == ':') colon = q;
        size_t l = colon ? (size_t)(colon - p) : hl;
        if (!l || l >= sizeof o->host) return 0;
        memcpy(o->host, p, l);
        o->host[l] = 0;
    }
    if (colon && colon + 1 < end) {
        o->port = 0;
        for (const char *q = colon + 1; q < end; q++) {
            if (!isdigit((unsigned char)*q)) return 0;
            o->port = o->port * 10 + (*q - '0');
            if (o->port > 65535) return 0;
        }
    }
    const char *hash = strchr(end, '#');
    size_t pl = hash ? (size_t)(hash - end) : strlen(end);
    if (pl + 2 >= sizeof o->path) return 0;
    if (!pl || *end != '/') { o->path[0] = '/'; memcpy(o->path + 1, end, pl); o->path[pl + 1] = 0; }
    else { memcpy(o->path, end, pl); o->path[pl] = 0; }
    return 1;
}

/* a Location header against the URL it came from (absolute, or absolute-path) */
static void url_resolve(const Url *base, const char *loc, char *out, size_t n) {
    if (!strncmp(loc, "http://", 7) || !strncmp(loc, "https://", 8)) { snprintf(out, n, "%s", loc); return; }
    char hostport[300];
    int def = base->https ? 443 : 80;
    if (strchr(base->host, ':')) snprintf(hostport, sizeof hostport, "[%s]", base->host);
    else snprintf(hostport, sizeof hostport, "%s", base->host);
    if (base->port != def) { size_t l = strlen(hostport); snprintf(hostport + l, sizeof hostport - l, ":%d", base->port); }
    if (loc[0] == '/') { snprintf(out, n, "%s://%s%s", base->https ? "https" : "http", hostport, loc); return; }
    char dir[2048];
    snprintf(dir, sizeof dir, "%s", base->path);
    char *q = strchr(dir, '?');
    if (q) *q = 0;
    char *slash = strrchr(dir, '/');
    if (slash) slash[1] = 0;
    snprintf(out, n, "%s://%s%s%s", base->https ? "https" : "http", hostport, dir, loc);
}

int net_http_download(const char *url_in, const char *const *headers, int nheaders, const char *path, int64_t max_size,
                      NetHttpProgress progress, void *ctx, volatile int *cancel, char *err, size_t errlen) {
    char url[4096];
    snprintf(url, sizeof url, "%s", url_in);
    if (err && errlen) err[0] = 0;
    for (int redirects = 0;; redirects++) {
        Url u;
        if (!url_parse(url, &u)) { snprintf(err, errlen, "java.net.MalformedURLException: %s", url); return 0; }
        HttpConn c;
        memset(&c, 0, sizeof c);
        c.s = NET_INVALID_SOCKET;
        c.cancel = cancel;
        char cerr[256] = "";
        c.s = net_sock_connect(u.host, u.port, 30000, cerr, sizeof cerr);
        if (c.s == NET_INVALID_SOCKET) { snprintf(err, errlen, "java.net.ConnectException: %s", cerr[0] ? cerr : "Connection refused"); return 0; }
        net_sock_set_blocking(c.s, 1);
        if (g_http_read_timeout_ms > 0) net_sock_set_recv_timeout(c.s, g_http_read_timeout_ms);
        if (u.https) {
            if (!g_http_tls) { hc_close(&c); snprintf(err, errlen, "javax.net.ssl.SSLException: no TLS in this build"); return 0; }
            c.tls = g_http_tls->open(c.s, u.host, cerr, sizeof cerr);
            if (!c.tls) { hc_close(&c); snprintf(err, errlen, "javax.net.ssl.SSLHandshakeException: %s", cerr); return 0; }
        }
        /* the request HttpURLConnection writes: the request line, the properties set on it, then its defaults */
        Buf rq = {0};
        char line[4400];
        int ln = snprintf(line, sizeof line, "GET %s HTTP/1.1\r\n", u.path);
        buf_push(&rq, line, (size_t)ln);
        for (int i = 0; i < nheaders; i++) {
            ln = snprintf(line, sizeof line, "%s: %s\r\n", headers[2 * i], headers[2 * i + 1]);
            buf_push(&rq, line, (size_t)ln);
        }
        int def = u.https ? 443 : 80;
        if (u.port == def) ln = snprintf(line, sizeof line, "User-Agent: Java/1.8.0_51\r\nHost: %s\r\n", u.host);
        else ln = snprintf(line, sizeof line, "User-Agent: Java/1.8.0_51\r\nHost: %s:%d\r\n", u.host, u.port);
        buf_push(&rq, line, (size_t)ln);
        ln = snprintf(line, sizeof line, "Accept: text/html, image/gif, image/jpeg, *; q=.2, */*; q=.2\r\nConnection: keep-alive\r\n\r\n");
        buf_push(&rq, line, (size_t)ln);
        int sent = hc_write(&c, rq.data, rq.len);
        buf_free(&rq);
        if (!sent) { hc_close(&c); snprintf(err, errlen, "java.net.SocketException: Connection reset"); return 0; }
        /* the status line and the headers */
        char status[512];
        if (!hc_line(&c, status, sizeof status) || strncmp(status, "HTTP/", 5)) {
            hc_close(&c);
            snprintf(err, errlen, c.timed_out ? "java.net.SocketTimeoutException: Read timed out"
                                              : "java.io.IOException: Invalid Http response");
            return 0;
        }
        const char *sp = strchr(status, ' ');
        int code = sp ? atoi(sp + 1) : 0;
        int64_t content_length = -1;
        int chunked = 0;
        char location[4096] = "";
        char h[4400];
        while (hc_line(&c, h, sizeof h) && h[0]) {
            char *colon = strchr(h, ':');
            if (!colon) continue;
            *colon = 0;
            char *v = colon + 1;
            while (*v == ' ' || *v == '\t') v++;
            if (!strcasecmp_ascii(h, "Content-Length")) content_length = strtoll(v, NULL, 10);
            else if (!strcasecmp_ascii(h, "Transfer-Encoding") && strstr(v, "chunked")) chunked = 1;
            else if (!strcasecmp_ascii(h, "Location")) snprintf(location, sizeof location, "%s", v);
        }
        if ((code == 301 || code == 302 || code == 303 || code == 307) && location[0]) {
            char next[4096];
            url_resolve(&u, location, next, sizeof next);
            Url nu;
            /* HttpURLConnection.followRedirect: never across http <-> https; that response is the answer */
            if (url_parse(next, &nu) && nu.https == u.https) {
                hc_close(&c);
                if (redirects + 1 >= 20) { snprintf(err, errlen, "java.net.ProtocolException: Server redirected too many times (20)"); return 0; }
                snprintf(url, sizeof url, "%s", next);
                continue;
            }
        }
        if (code >= 400) {
            /* getInputStream throws; getErrorStream's text is what the log shows: the body as the response frames it.
             * A Content-Length body ends there, not at the end of the stream: the connection was asked to be kept
             * alive, so a server that honours that never closes it, and reading on to the end would never return. A
             * chunked one is not shown. */
            char body[1024];
            size_t bl = 0, cap = sizeof body - 1;
            if (content_length >= 0 && (int64_t)cap > content_length) cap = (size_t)content_length;
            if (chunked) cap = 0;
            int r;
            while (bl < cap && (r = hc_read(&c, (uint8_t *)body + bl, cap - bl)) > 0) bl += (size_t)r;
            body[bl] = 0;
            hc_close(&c);
            snprintf(err, errlen, "java.io.IOException: Server returned HTTP response code: %d for URL: %s", code, url);
            if (bl) log_warn("%s", body);
            return 0;
        }
        if (progress) progress(ctx, NET_HTTP_LENGTH, content_length);
        /* HttpUtil: a file of exactly the advertised length is kept as it is */
        int64_t existing = file_size(path);
        if (existing >= 0) {
            if (existing == content_length) { hc_close(&c); return 1; }
            log_warn("Deleting %s as it does not match what we currently have (%lld vs our %lld).", path,
                     (long long)content_length, (long long)existing);
            remove(path);
        }
        FILE *f = fopen(path, "wb");
        if (!f) { hc_close(&c); snprintf(err, errlen, "java.io.FileNotFoundException: %s", path); return 0; }
        if (max_size > 0 && content_length > max_size) {
            fclose(f);
            hc_close(&c);
            /* "file is " + f: the float byte counter, still 0 here */
            snprintf(err, errlen, "java.io.IOException: Filesize is bigger than maximum allowed (file is 0.0, limit is %lld)",
                     (long long)max_size);
            return 0;
        }
        int64_t got = 0;
        uint8_t chunk[4096];
        int ok = 1;
        int64_t chunk_left = 0;
        for (;;) {
            if (cancel && *cancel) { ok = 0; snprintf(err, errlen, "INTERRUPTED"); break; }
            size_t want = sizeof chunk;
            if (chunked) {
                if (chunk_left == 0) {
                    char cl[64];
                    if (!hc_line(&c, cl, sizeof cl)) { ok = 0; snprintf(err, errlen, "java.io.IOException: Premature EOF"); break; }
                    if (!cl[0] && !hc_line(&c, cl, sizeof cl)) { ok = 0; snprintf(err, errlen, "java.io.IOException: Premature EOF"); break; }
                    chunk_left = strtoll(cl, NULL, 16);
                    if (chunk_left <= 0) break;
                }
                if ((int64_t)want > chunk_left) want = (size_t)chunk_left;
            } else if (content_length >= 0) {
                if (got >= content_length) break;
                if ((int64_t)want > content_length - got) want = (size_t)(content_length - got);
            }
            int r = hc_read(&c, chunk, want);
            if (r < 0) {
                ok = 0;
                snprintf(err, errlen, c.timed_out ? "java.net.SocketTimeoutException: Read timed out"
                                                  : "java.net.SocketException: Connection reset");
                break;
            }
            if (r == 0) {
                if (chunked || (content_length >= 0 && got < content_length)) { ok = 0; snprintf(err, errlen, "java.io.IOException: Premature EOF"); }
                break;
            }
            got += r;
            if (chunked) chunk_left -= r;
            if (progress) progress(ctx, NET_HTTP_BYTES, got);
            if (max_size > 0 && got > max_size) {
                ok = 0;
                char fg[32];
                options_java_float((float)got, fg, sizeof fg);
                snprintf(err, errlen, "java.io.IOException: Filesize was bigger than maximum allowed (got >= %s, limit was %lld)",
                         fg, (long long)max_size);
                break;
            }
            if (fwrite(chunk, 1, (size_t)r, f) != (size_t)r) { ok = 0; snprintf(err, errlen, "java.io.IOException: write failed"); break; }
        }
        fclose(f);
        hc_close(&c);
        return ok;
    }
}
