/* test_fetchui.c - the stand-in for Mojang's servers that the fetchui suite (tests/run.sh) downloads from: an HTTP
 * server on 127.0.0.1 only, so nothing of the suite leaves the machine. It serves the chain fetch.c follows -
 *
 *   /manifest.json          a version manifest listing 1.12.2, with the version JSON's SHA-1
 *   /version.json           the version JSON: the client download, the asset index (id "1.12"), no libraries
 *   /client.jar             the client jar given on the command line (one an earlier --fetch-assets left: the suite
 *                           cannot carry Minecraft's files, and the client needs real default resources to start)
 *   /index.json             an asset index of OBJECTS objects made up here
 *   /objects/xx/<sha1>      those objects: a few kilobytes of generated text each
 *
 * - with the hashes and sizes computed from what it serves, so the client's checks pass exactly as against the real
 * servers. SC_FETCH_MANIFEST=http://127.0.0.1:<port>/manifest.json and SC_FETCH_OBJECTS=http://127.0.0.1:<port>/objects
 * point the client at it.
 *
 *   test_fetchui <client.jar> <dir> [--delay-ms N] [--fail-manifest N]
 *
 * <dir>/port gets the port once it listens; <dir>/requests.log one line per request, the path it asked for;
 * creating <dir>/stop ends it. --delay-ms waits before every object's reply, so that a run can be caught half-way;
 * --fail-manifest answers the first N requests for the manifest with a 500, so that a run fails and the next one
 * does not. One connection at a time, closed after its reply. */
#include "net.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { OBJECTS = 48 };

typedef struct { char sha1[41]; char *data; size_t len; } Blob;

static Blob g_objects[OBJECTS], g_index, g_version, g_manifest;
static char g_jar_sha1[41];
static long long g_jar_size;
static const char *g_jar_path;

static void hex_of(const uint8_t d[20], char out[41]) {
    for (int i = 0; i < 20; i++) snprintf(out + 2 * i, 3, "%02x", d[i]);
}

static void blob_hash(Blob *b) {
    Sha1 s;
    uint8_t d[20];
    sha1_init(&s);
    sha1_update(&s, (const uint8_t *)b->data, b->len);
    sha1_final(&s, d);
    hex_of(d, b->sha1);
}

static void blob_set(Blob *b, const char *text) {
    b->len = strlen(text);
    b->data = malloc(b->len + 1);
    memcpy(b->data, text, b->len + 1);
    blob_hash(b);
}

static int hash_jar(void) {
    FILE *f = fopen(g_jar_path, "rb");
    if (!f) return 0;
    static uint8_t buf[65536];
    Sha1 s;
    uint8_t d[20];
    size_t n;
    sha1_init(&s);
    g_jar_size = 0;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) { sha1_update(&s, buf, n); g_jar_size += (long long)n; }
    fclose(f);
    sha1_final(&s, d);
    hex_of(d, g_jar_sha1);
    return g_jar_size > 0;
}

/* everything the server serves, for this port */
static void build(int port) {
    static char text[OBJECTS * 200 + 4096];
    size_t o = 0;
    o += (size_t)snprintf(text + o, sizeof text - o, "{\"objects\":{");
    for (int i = 0; i < OBJECTS; i++) {
        Blob *b = &g_objects[i];
        b->len = (size_t)(2000 + 331 * i);
        b->data = malloc(b->len + 1);
        for (size_t k = 0; k < b->len; k++) b->data[k] = (char)('a' + (int)((k * 7 + (size_t)i * 13) % 26));
        snprintf(b->data, 40, "fetchui stand-in object %d", i);    /* each one different from its first byte on */
        b->data[strlen(b->data)] = '\n';
        blob_hash(b);
        o += (size_t)snprintf(text + o, sizeof text - o, "%s\"fetchui/object_%02d.txt\":{\"hash\":\"%s\",\"size\":%d}",
                              i ? "," : "", i, b->sha1, (int)b->len);
    }
    snprintf(text + o, sizeof text - o, "}}");
    blob_set(&g_index, text);
    snprintf(text, sizeof text,
             "{\"id\":\"1.12.2\",\"assetIndex\":{\"id\":\"1.12\",\"sha1\":\"%s\",\"size\":%d,"
             "\"url\":\"http://127.0.0.1:%d/index.json\"},\"downloads\":{\"client\":{\"sha1\":\"%s\",\"size\":%lld,"
             "\"url\":\"http://127.0.0.1:%d/client.jar\"}},\"libraries\":[]}",
             g_index.sha1, (int)g_index.len, port, g_jar_sha1, g_jar_size, port);
    blob_set(&g_version, text);
    snprintf(text, sizeof text,
             "{\"latest\":{\"release\":\"1.12.2\"},\"versions\":[{\"id\":\"1.12.2\",\"type\":\"release\","
             "\"url\":\"http://127.0.0.1:%d/version.json\",\"sha1\":\"%s\"}]}", port, g_version.sha1);
    blob_set(&g_manifest, text);
}

static int send_all(NetSocket c, const char *p, size_t n) {
    for (size_t off = 0; off < n;) {
        int w = net_sock_send(c, (const uint8_t *)p + off, n - off);
        if (w < 0) return 0;
        if (w == 0) net_sleep_ms(1);
        off += (size_t)w;
    }
    return 1;
}

static void reply(NetSocket c, int code, const char *data, size_t len) {
    char head[256];
    int hl = snprintf(head, sizeof head, "HTTP/1.1 %d %s\r\nContent-Type: application/octet-stream\r\n"
                      "Content-Length: %llu\r\nConnection: close\r\n\r\n", code, code == 200 ? "OK" : "Error",
                      (unsigned long long)len);
    if (send_all(c, head, (size_t)hl)) send_all(c, data, len);
}

static void reply_jar(NetSocket c) {
    FILE *f = fopen(g_jar_path, "rb");
    if (!f) { reply(c, 500, "no jar", 6); return; }
    char head[256];
    int hl = snprintf(head, sizeof head, "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n"
                      "Content-Length: %lld\r\nConnection: close\r\n\r\n", g_jar_size);
    static char buf[65536];
    size_t n;
    int ok = send_all(c, head, (size_t)hl);
    while (ok && (n = fread(buf, 1, sizeof buf, f)) > 0) ok = send_all(c, buf, n);
    fclose(f);
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: test_fetchui <client.jar> <dir> [--delay-ms N] [--fail-manifest N]\n");
        return 2;
    }
    g_jar_path = argv[1];
    const char *dir = argv[2];
    int delay_ms = 0, fail_manifest = 0;
    for (int i = 3; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "--delay-ms")) delay_ms = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--fail-manifest")) fail_manifest = atoi(argv[i + 1]);
    }
    if (!hash_jar()) { fprintf(stderr, "test_fetchui: cannot read %s\n", g_jar_path); return 1; }
    net_sock_init();
    int port = 0;
    NetSocket listener = net_sock_listen(&port);
    if (listener == NET_INVALID_SOCKET || port <= 0) { fprintf(stderr, "test_fetchui: no listener\n"); return 1; }
    build(port);
    char path[1200], stop[1200], logp[1200];
    snprintf(stop, sizeof stop, "%s/stop", dir);
    snprintf(logp, sizeof logp, "%s/requests.log", dir);
    snprintf(path, sizeof path, "%s/port", dir);
    FILE *pf = fopen(path, "w");
    if (!pf) { fprintf(stderr, "test_fetchui: cannot write %s\n", path); return 1; }
    fprintf(pf, "%d\n", port);
    fclose(pf);
    for (;;) {
        FILE *sf = fopen(stop, "rb");
        if (sf) { fclose(sf); break; }
        NetSocket c = net_sock_accept(listener, 200);
        if (c == NET_INVALID_SOCKET) continue;
        char req[4096] = "";
        size_t got = 0;
        while (got < sizeof req - 1 && !strstr(req, "\r\n\r\n")) {   /* the request, up to its blank line */
            if (net_sock_wait_readable(c, 5000) <= 0) break;
            int r = net_sock_recv(c, (uint8_t *)req + got, sizeof req - 1 - got);
            if (r < 0) break;
            got += (size_t)r;
            req[got] = 0;
        }
        char url[1024] = "";
        sscanf(req, "GET %1023s", url);
        FILE *lf = fopen(logp, "a");
        if (lf) { fprintf(lf, "%s\n", url); fclose(lf); }
        if (!strcmp(url, "/manifest.json")) {
            if (fail_manifest > 0) { fail_manifest--; reply(c, 500, "not now", 7); }
            else reply(c, 200, g_manifest.data, g_manifest.len);
        } else if (!strcmp(url, "/version.json")) {
            reply(c, 200, g_version.data, g_version.len);
        } else if (!strcmp(url, "/index.json")) {
            reply(c, 200, g_index.data, g_index.len);
        } else if (!strcmp(url, "/client.jar")) {
            reply_jar(c);
        } else if (!strncmp(url, "/objects/", 9) && strlen(url) == 9 + 3 + 40) {
            const Blob *b = NULL;
            for (int i = 0; i < OBJECTS && !b; i++) if (!strcmp(url + 12, g_objects[i].sha1)) b = &g_objects[i];
            if (delay_ms > 0) net_sleep_ms(delay_ms);
            if (b) reply(c, 200, b->data, b->len);
            else reply(c, 404, "not found", 9);
        } else {
            reply(c, 404, "not found", 9);
        }
        net_sock_close(c);
    }
    net_sock_close(listener);
    return 0;
}
