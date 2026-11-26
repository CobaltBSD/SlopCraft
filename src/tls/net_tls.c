/* net_tls.c - the TLS client behind https:// in net_http.c (HttpsURLConnection for HttpUtil.downloadResourcePack),
 * on OpenSSL's or LibreSSL's libssl. Linked into the game, the headless client and the server (Makefile TLS_OBJ),
 * not into the unit tests, which is why it lives in a directory of its own and hands net_http.c its functions
 * through g_http_tls rather than being called directly.
 *
 * As the JRE's HttpsURLConnection does, it verifies the server: the certificate chain against the trust anchors and
 * the host name against the certificate (HostnameChecker, with SNI sent), offering TLS up to 1.2 as Java 8 does.
 * The trust anchors are the JRE's own when a Java 8 is on the machine: the trusted-certificate entries of its
 * lib/security/cacerts keystore (JKS, read without the password, which is how the default TrustManager reads it),
 * from $JAVA_HOME or the Java 8 JDK/JRE under <root>/tools that the Forge layer runs on. Without one, the operating
 * system's roots stand in (the Windows ROOT store, or the library's default CA paths elsewhere). A failure is the
 * SSLHandshakeException the download then logs. */
#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <winsock2.h>
#  include <windows.h>
#endif
#include <openssl/ssl.h>
#include <openssl/err.h>
#include <openssl/x509.h>
#ifdef _WIN32
/* after libssl's headers: wincrypt.h's X509_NAME & co. are macros that ossl_typ.h would otherwise have to undo */
#  include <wincrypt.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../net.h"
#include "../util.h"

static SSL_CTX *g_ctx;

/* ---- the JRE's cacerts (JavaKeyStore) ---- */
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* JavaKeyStore.engineLoad: magic FEEDFEED, version, count, then per entry a tag (1 a private key, 2 a trusted
 * certificate), the alias, the date, and the certificate(s) as type + DER; the trusted ones become anchors */
static int load_jks(SSL_CTX *ctx, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    Buf b = {0};
    uint8_t tmp[65536];
    size_t got;
    while ((got = fread(tmp, 1, sizeof tmp, f)) > 0) buf_push(&b, tmp, got);
    fclose(f);
    const uint8_t *p = b.data;
    size_t n = b.len, pos = 12;
    int added = 0;
#define NEED(k) do { if (pos + (k) > n) goto done; } while (0)
    if (n < 12 || be32(p) != 0xFEEDFEEDu) goto done;
    uint32_t version = be32(p + 4), count = be32(p + 8);
    X509_STORE *xs = SSL_CTX_get_cert_store(ctx);
    for (uint32_t i = 0; i < count; i++) {
        NEED(4);
        uint32_t tag = be32(p + pos); pos += 4;
        NEED(2);
        pos += 2 + ((size_t)p[pos] << 8 | p[pos + 1]);          /* alias */
        NEED(8); pos += 8;                                       /* creation date */
        if (tag == 1) {
            NEED(4);
            size_t kl = be32(p + pos); pos += 4;
            NEED(kl); pos += kl;
            NEED(4);
            uint32_t chain = be32(p + pos); pos += 4;
            for (uint32_t c = 0; c < chain; c++) {
                if (version == 2) { NEED(2); pos += 2 + ((size_t)p[pos] << 8 | p[pos + 1]); }
                NEED(4);
                size_t cl = be32(p + pos); pos += 4;
                NEED(cl); pos += cl;
            }
        } else if (tag == 2) {
            if (version == 2) { NEED(2); pos += 2 + ((size_t)p[pos] << 8 | p[pos + 1]); }
            NEED(4);
            size_t cl = be32(p + pos); pos += 4;
            NEED(cl);
            const unsigned char *q = p + pos;
            X509 *x = d2i_X509(NULL, &q, (long)cl);
            if (x) { if (X509_STORE_add_cert(xs, x)) added++; X509_free(x); }
            pos += cl;
        } else {
            goto done;
        }
    }
done:
#undef NEED
    buf_free(&b);
    return added;
}

/* a Java 8 home's trust anchors; a home with the lib/modules image of Java 9 and newer is not one, and is passed over
 * as the Forge layer passes it over (src/forge/forge_jvm.c): Java 8 is the only Java supported */
static int try_cacerts(SSL_CTX *ctx, const char *home) {
    char path[1400];
    snprintf(path, sizeof path, "%s/lib/modules", home);
    if (file_exists(path)) return 0;
    snprintf(path, sizeof path, "%s/jre/lib/security/cacerts", home);   /* a Java 8 JDK */
    int n = load_jks(ctx, path);
    if (!n) { snprintf(path, sizeof path, "%s/lib/security/cacerts", home); n = load_jks(ctx, path); }   /* a Java 8 JRE */
    if (n) log_info("https: %d trusted certificates from %s", n, path);
    return n;
}

#ifndef _WIN32
#include <dirent.h>
#endif
static int load_jre_cacerts(SSL_CTX *ctx) {
    const char *env = getenv("JAVA_HOME");
    if (env && *env && try_cacerts(ctx, env)) return 1;
    if (!g_http_java_root[0]) return 0;
    char tools[1200];
    snprintf(tools, sizeof tools, "%s/tools", g_http_java_root);
#ifdef _WIN32
    char pat[1300];
    snprintf(pat, sizeof pat, "%s/*", tools);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int ok = 0;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (strncmp(fd.cFileName, "jdk", 3) && strncmp(fd.cFileName, "jre", 3)) continue;
        char home[1400];
        snprintf(home, sizeof home, "%s/%s", tools, fd.cFileName);
        if (try_cacerts(ctx, home)) { ok = 1; break; }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return ok;
#else
    DIR *d = opendir(tools);
    if (!d) return 0;
    struct dirent *e;
    int ok = 0;
    while (!ok && (e = readdir(d))) {
        if (strncmp(e->d_name, "jdk", 3) && strncmp(e->d_name, "jre", 3)) continue;
        char home[1400];
        snprintf(home, sizeof home, "%s/%s", tools, e->d_name);
        ok = try_cacerts(ctx, home) != 0;
    }
    closedir(d);
    return ok;
#endif
}

#ifdef _WIN32
/* the JRE's cacerts stand-in: every certificate in the Windows "ROOT" system store */
static void load_windows_roots(SSL_CTX *ctx) {
    HCERTSTORE store = CertOpenSystemStoreA(0, "ROOT");
    if (!store) return;
    X509_STORE *xs = SSL_CTX_get_cert_store(ctx);
    PCCERT_CONTEXT c = NULL;
    int n = 0;
    while ((c = CertEnumCertificatesInStore(store, c)) != NULL) {
        const unsigned char *p = c->pbCertEncoded;
        X509 *x = d2i_X509(NULL, &p, (long)c->cbCertEncoded);
        if (x) { if (X509_STORE_add_cert(xs, x)) n++; X509_free(x); }
    }
    CertCloseStore(store, 0);
    log_info("https: no Java cacerts found; %d trusted certificates from the Windows root store", n);
}
#endif

static SSL_CTX *ctx_get(void) {
    if (g_ctx) return g_ctx;
    SSL_library_init();
    SSL_load_error_strings();
    SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
    if (!ctx) return NULL;
    SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);
    SSL_CTX_set_max_proto_version(ctx, TLS1_2_VERSION);    /* Java 8's client offers TLS 1.2 at most */
    if (!load_jre_cacerts(ctx)) {
#ifdef _WIN32
        load_windows_roots(ctx);
#else
        SSL_CTX_set_default_verify_paths(ctx);
        log_info("https: no Java cacerts found; trusting the system's default certificate paths");
#endif
    }
    g_ctx = ctx;
    return ctx;
}

static void tls_err(char *err, size_t n, const char *what) {
    unsigned long e = ERR_get_error();
    char buf[256] = "";
    if (e) ERR_error_string_n(e, buf, sizeof buf);
    snprintf(err, n, "%s%s%s", what, buf[0] ? ": " : "", buf);
}

static void *tls_open(NetSocket s, const char *host, char *err, size_t errlen) {
    static NetMutex *lock;
    if (!lock) lock = net_mutex_new();
    net_mutex_lock(lock);
    SSL_CTX *ctx = ctx_get();
    net_mutex_unlock(lock);
    if (!ctx) { tls_err(err, errlen, "no TLS context"); return NULL; }
    SSL *ssl = SSL_new(ctx);
    if (!ssl) { tls_err(err, errlen, "SSL_new"); return NULL; }
    SSL_set_tlsext_host_name(ssl, host);          /* SNI */
    SSL_set1_host(ssl, host);                     /* HostnameChecker: the certificate must name this host */
    SSL_set_fd(ssl, (int)s);
    if (SSL_connect(ssl) != 1) {
        long v = SSL_get_verify_result(ssl);
        if (v != X509_V_OK) snprintf(err, errlen, "%s", X509_verify_cert_error_string(v));
        else tls_err(err, errlen, "handshake failed");
        SSL_free(ssl);
        return NULL;
    }
    return ssl;
}

static int tls_read(void *t, uint8_t *p, size_t n) {
    int r = SSL_read((SSL *)t, p, (int)(n > 1 << 30 ? 1 << 30 : n));
    if (r > 0) return r;
    int e = SSL_get_error((SSL *)t, r);
    if (e == SSL_ERROR_ZERO_RETURN) return 0;
    if (e == SSL_ERROR_SYSCALL && ERR_peek_error() == 0) return 0;   /* closed without close_notify: the end */
    return -1;
}

static int tls_write(void *t, const uint8_t *p, size_t n) {
    int r = SSL_write((SSL *)t, p, (int)(n > 1 << 30 ? 1 << 30 : n));
    return r > 0 ? r : -1;
}

static void tls_close(void *t) {
    SSL_shutdown((SSL *)t);
    SSL_free((SSL *)t);
}

static const NetTlsOps TLS_OPS = {tls_open, tls_read, tls_write, tls_close};

/* registered before main: the object being linked in is what makes https:// available */
SC_CONSTRUCTOR static void net_tls_register(void) { g_http_tls = &TLS_OPS; }
