/* server_props.c - the dedicated server's configuration files, in vanilla's formats:
 *
 *   server.properties   PropertyManager / ServerProperties: a java.util.Properties file. Vanilla writes it with
 *                       Properties.store, whose order is the Hashtable's, not the file's or the code's; that order
 *                       is fixed for this fixed set of keys and is the order of the fields of ServerProps in
 *                       server.h, which is the order written here. The two leading comment lines are
 *                       Properties.store's: "#Minecraft server properties" and "#" + new Date().  Unknown keys in
 *                       an existing file are kept and written back untouched (vanilla keeps them too, since it
 *                       only ever reads the keys it knows); keys that are known but out of range are clamped and
 *                       logged, so a player who sets view-distance=200 is told what actually happened.
 *   eula.txt            ServerEula. Vanilla writes it with eula=false and refuses to start until it is true.
 *                       SlopCraft is an independent reimplementation and is not Mojang's software, so the file is
 *                       written with eula=true and a comment saying so - but a file that says eula=false is still
 *                       honoured (and refused), because that is what the format means.
 *   ops.json            UserListOps         [{"uuid","name","level","bypassesPlayerLimit"}]
 *   whitelist.json      UserListWhitelist   [{"uuid","name"}]
 *   banned-players.json UserListBans        [{"uuid","name","created","source","expires","reason"}]
 *   banned-ips.json     UserListIPBans      [{"ip","created","source","expires","reason"}]
 *   usercache.json      PlayerProfileCache  [{"name","uuid","expiresOn"}]
 *
 * The four UserList files are Gson with setPrettyPrinting(): two-space indent, ": " between key and value, and an
 * empty list is "[]".  usercache.json is a plain Gson, so it is one line.  Dates are SimpleDateFormat
 * "yyyy-MM-dd HH:mm:ss Z" in the local time zone, and a ban that never expires has the literal expiry "forever". */
#include "server_internal.h"
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>

static int ci_eq(const char *a, const char *b) {
    for (; *a && *b; a++, b++) if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return !*a && !*b;
}

/* ================================================================== server.properties */

/* the keys this build understands, in the order Properties.store writes them */
enum { P_STR, P_INT, P_BOOL };
typedef struct { const char *key; int type; size_t off; int lo, hi; const char *def; } PropDef;

#define PS(k, f, d)          {k, P_STR,  offsetof(ServerProps, f), 0, 0, d}
#define PI(k, f, lo, hi, d)  {k, P_INT,  offsetof(ServerProps, f), lo, hi, d}
#define PB(k, f, d)          {k, P_BOOL, offsetof(ServerProps, f), 0, 1, d}

static const PropDef PROPS[] = {
    PS("generator-settings", generator_settings, ""),
    PI("op-permission-level", op_permission_level, 1, 4, "4"),
    PB("allow-nether", allow_nether, "true"),
    PS("level-name", level_name, "world"),
    PB("enable-query", enable_query, "false"),
    PB("allow-flight", allow_flight, "false"),
    PB("prevent-proxy-connections", prevent_proxy_connections, "false"),
    PI("server-port", server_port, 0, 65535, "25565"),
    PI("max-world-size", max_world_size, 1, 29999984, "29999984"),
    PS("level-type", level_type, "DEFAULT"),
    PB("enable-rcon", enable_rcon, "false"),
    PS("level-seed", level_seed, ""),
    PB("force-gamemode", force_gamemode, "false"),
    PS("server-ip", server_ip, ""),
    PI("network-compression-threshold", network_compression_threshold, -1, 1000000, "256"),
    PI("max-build-height", max_build_height, 0, 256, "256"),
    PB("spawn-npcs", spawn_npcs, "true"),
    PB("white-list", white_list, "false"),
    PB("spawn-animals", spawn_animals, "true"),
    PB("hardcore", hardcore, "false"),
    PB("snooper-enabled", snooper_enabled, "true"),
    PS("resource-pack-sha1", resource_pack_sha1, ""),
    /* vanilla defaults this to true; SlopCraft has no Mojang authentication (server.h), so a server
     * with online-mode=true refuses to start.  The generated file therefore says false, which is the
     * only value this build can honour - set it to true and you get the refusal, not a silent lie. */
    PB("online-mode", online_mode, "false"),
    PS("resource-pack", resource_pack, ""),
    PB("pvp", pvp, "true"),
    PI("difficulty", difficulty, 0, 3, "1"),
    PB("enable-command-block", enable_command_block, "false"),
    PI("gamemode", gamemode, 0, 3, "0"),
    PI("player-idle-timeout", player_idle_timeout, 0, 1000000, "0"),
    PI("max-players", max_players, 0, SERVER_MAX_PLAYERS, "20"),
    PI("max-tick-time", max_tick_time, 0, 2000000000, "60000"),
    PB("spawn-monsters", spawn_monsters, "true"),
    PB("generate-structures", generate_structures, "true"),
    PI("view-distance", view_distance, 3, 32, "10"),
    PS("motd", motd, "A Minecraft Server"),
};
#define PROP_COUNT ((int)(sizeof PROPS / sizeof PROPS[0]))

/* the string fields are all char[] inside ServerProps; this is their capacity */
static size_t prop_str_size(const PropDef *d) {
    ServerProps t;
    if (d->off == offsetof(ServerProps, generator_settings)) return sizeof t.generator_settings;
    if (d->off == offsetof(ServerProps, level_name)) return sizeof t.level_name;
    if (d->off == offsetof(ServerProps, level_type)) return sizeof t.level_type;
    if (d->off == offsetof(ServerProps, level_seed)) return sizeof t.level_seed;
    if (d->off == offsetof(ServerProps, server_ip)) return sizeof t.server_ip;
    if (d->off == offsetof(ServerProps, resource_pack_sha1)) return sizeof t.resource_pack_sha1;
    if (d->off == offsetof(ServerProps, resource_pack)) return sizeof t.resource_pack;
    return sizeof t.motd;
}

static char *prop_str(ServerProps *p, const PropDef *d) { return (char *)p + d->off; }
static int *prop_int(ServerProps *p, const PropDef *d) { return (int *)(void *)((char *)p + d->off); }

/* MathHelper.getInt(String, int): anything that is not a number is the default */
static int parse_int_def(const char *s, int def) {
    if (!s || !*s) return def;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (!end || *end) return def;
    if (v > 2000000000L) v = 2000000000L;
    if (v < -2000000000L) v = -2000000000L;
    return (int)v;
}

static void prop_set(ServerProps *p, const PropDef *d, const char *value, const char *path, int *clamped) {
    if (d->type == P_STR) { snprintf(prop_str(p, d), prop_str_size(d), "%s", value); return; }
    if (d->type == P_BOOL) { *prop_int(p, d) = !strcmp(value, "true"); return; }
    int v = parse_int_def(value, parse_int_def(d->def, 0));
    if (v < d->lo || v > d->hi) {
        int c = v < d->lo ? d->lo : d->hi;
        log_warn("%s: %s=%d is out of range (%d..%d), using %d", path, d->key, v, d->lo, d->hi, c);
        v = c;
        if (clamped) *clamped = 1;
    }
    *prop_int(p, d) = v;
}

void sv_props_defaults(ServerProps *p) {
    memset(p, 0, sizeof *p);
    for (int i = 0; i < PROP_COUNT; i++) prop_set(p, &PROPS[i], PROPS[i].def, "defaults", NULL);
    p->spawn_protection = 16;    /* DedicatedServer.getSpawnProtectionSize's default; only written when present */
}

/* Properties.load: "key=value", '#' and '!' comments, leading whitespace skipped. No escapes: vanilla's own writer
 * only ever produces plain values for these keys, and a hand-written file with a backslash in a MOTD would be a
 * surprise either way. */
static void props_parse_line(char *line, char **key, char **value) {
    *key = *value = NULL;
    while (*line == ' ' || *line == '\t') line++;
    if (!*line || *line == '#' || *line == '!') return;
    char *eq = strchr(line, '=');
    if (!eq) return;
    *eq = 0;
    char *k = line, *v = eq + 1;
    size_t n = strlen(k);
    while (n && (k[n - 1] == ' ' || k[n - 1] == '\t')) k[--n] = 0;
    *key = k;
    *value = v;
}

/* the keys of an existing file this build does not know: kept and written back after the known ones */
typedef struct { char key[128], value[1024]; } ExtraProp;
static ExtraProp g_extra[64];
static int g_extra_count;
static int g_spawn_protection_present;

static void write_props(const ServerProps *p, const char *path) {
    Buf b = {0};
    char line[5200];
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    char date[64] = "";
    if (tm) strftime(date, sizeof date, "%a %b %d %H:%M:%S %Z %Y", tm);
    int n = snprintf(line, sizeof line, "#Minecraft server properties\n#%s\n", date);
    buf_push(&b, line, (size_t)n);
    ServerProps tmp = *p;
    for (int i = 0; i < PROP_COUNT; i++) {
        const PropDef *d = &PROPS[i];
        if (d->type == P_STR) n = snprintf(line, sizeof line, "%s=%s\n", d->key, prop_str(&tmp, d));
        else if (d->type == P_BOOL) n = snprintf(line, sizeof line, "%s=%s\n", d->key, *prop_int(&tmp, d) ? "true" : "false");
        else n = snprintf(line, sizeof line, "%s=%d\n", d->key, *prop_int(&tmp, d));
        buf_push(&b, line, (size_t)n);
    }
    if (g_spawn_protection_present) {
        n = snprintf(line, sizeof line, "spawn-protection=%d\n", p->spawn_protection);
        buf_push(&b, line, (size_t)n);
    }
    for (int i = 0; i < g_extra_count; i++) {
        n = snprintf(line, sizeof line, "%s=%s\n", g_extra[i].key, g_extra[i].value);
        buf_push(&b, line, (size_t)n);
    }
    if (!file_write(path, b.data, b.len)) log_warn("Failed to save %s", path);
    buf_free(&b);
}

int sv_props_load(ServerProps *p, const char *path) {
    sv_props_defaults(p);
    g_extra_count = 0;
    g_spawn_protection_present = 0;
    size_t len = 0;
    uint8_t *raw = file_read(path, &len);
    if (!raw) {
        sv_log("Generating new properties file");
        sv_log("online-mode is set to false: SlopCraft has no Mojang authentication, so players are identified by "
               "name only.  Do not expose this server to the internet.");
        write_props(p, path);
        return 0;
    }
    char *text = (char *)raw;
    for (char *line = text; line && *line; ) {
        char *nl = strpbrk(line, "\r\n");
        if (nl) { *nl = 0; nl++; while (*nl == '\r' || *nl == '\n') nl++; }
        char *key, *value;
        props_parse_line(line, &key, &value);
        line = nl;
        if (!key) continue;
        if (!strcmp(key, "spawn-protection")) {
            g_spawn_protection_present = 1;
            p->spawn_protection = parse_int_def(value, 16);
            if (p->spawn_protection < 0) p->spawn_protection = 0;
            continue;
        }
        const PropDef *d = NULL;
        for (int i = 0; i < PROP_COUNT; i++) if (!strcmp(PROPS[i].key, key)) { d = &PROPS[i]; break; }
        if (d) { prop_set(p, d, value, path, NULL); continue; }
        if (g_extra_count < (int)(sizeof g_extra / sizeof g_extra[0])) {
            snprintf(g_extra[g_extra_count].key, sizeof g_extra[0].key, "%s", key);
            snprintf(g_extra[g_extra_count].value, sizeof g_extra[0].value, "%s", value);
            g_extra_count++;
        }
        sv_log("Ignoring unknown property %s in %s", key, path);
    }
    free(raw);
    write_props(p, path);      /* PropertyManager.saveProperties at the end of DedicatedServer.init */
    return 1;
}

/* ================================================================== eula.txt (ServerEula) */
int sv_eula_check(const char *dir) {
    char path[1200];
    snprintf(path, sizeof path, "%s/eula.txt", dir);
    size_t len = 0;
    uint8_t *raw = file_read(path, &len);
    if (raw) {
        int accepted = 0;
        for (char *line = (char *)raw; line && *line; ) {
            char *nl = strpbrk(line, "\r\n");
            if (nl) { *nl = 0; nl++; while (*nl == '\r' || *nl == '\n') nl++; }
            char *key, *value;
            props_parse_line(line, &key, &value);
            line = nl;
            if (key && !strcmp(key, "eula") && value && !strcmp(value, "true")) accepted = 1;
        }
        free(raw);
        return accepted;
    }
    /* SlopCraft is not Mojang's software, so there is nothing here to agree to: the file is created already
     * accepted, and says why.  Setting it back to false still stops the server, as the format means. */
    static const char text[] =
        "#SlopCraft is an independent reimplementation of Minecraft 1.12.2 and is not Mojang's software,\n"
        "#so Mojang's EULA (https://account.mojang.com/documents/minecraft_eula) does not cover it and this\n"
        "#file is created already accepted.  Set eula=false to stop the server from starting.\n";
    char buf[sizeof text + 64];
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    char date[64] = "";
    if (tm) strftime(date, sizeof date, "%a %b %d %H:%M:%S %Z %Y", tm);
    int n = snprintf(buf, sizeof buf, "%s#%s\neula=true\n", text, date);
    file_write(path, (const uint8_t *)buf, (size_t)n);
    return 1;
}

/* ================================================================== the user lists */

/* SimpleDateFormat("yyyy-MM-dd HH:mm:ss Z") */
static void user_date(char *out, size_t n, int64_t millis_from_now) {
    time_t t = time(NULL) + (time_t)(millis_from_now / 1000);
    struct tm *tm = localtime(&t);
    if (!tm || !strftime(out, n, "%Y-%m-%d %H:%M:%S %z", tm)) snprintf(out, n, "1970-01-01 00:00:00 +0000");
}

static void json_escape_into(Buf *b, const char *s) {
    buf_push(b, "\"", 1);
    for (; s && *s; s++) {
        unsigned char c = (unsigned char)*s;
        char esc[8];
        switch (c) {
        case '"':  buf_push(b, "\\\"", 2); break;
        case '\\': buf_push(b, "\\\\", 2); break;
        case '\n': buf_push(b, "\\n", 2); break;
        case '\r': buf_push(b, "\\r", 2); break;
        case '\t': buf_push(b, "\\t", 2); break;
        default:
            if (c < 0x20) { int n = snprintf(esc, sizeof esc, "\\u%04x", c); buf_push(b, esc, (size_t)n); }
            else buf_push(b, s, 1);
        }
    }
    buf_push(b, "\"", 1);
}

static void field_str(Buf *b, const char *key, const char *value, int *first) {
    if (!*first) buf_push(b, ",\n", 2);
    *first = 0;
    buf_push(b, "    \"", 5);
    buf_push(b, key, strlen(key));
    buf_push(b, "\": ", 3);
    json_escape_into(b, value);
}
static void field_raw(Buf *b, const char *key, const char *value, int *first) {
    if (!*first) buf_push(b, ",\n", 2);
    *first = 0;
    buf_push(b, "    \"", 5);
    buf_push(b, key, strlen(key));
    buf_push(b, "\": ", 3);
    buf_push(b, value, strlen(value));
}

/* which file this list is decides which fields an entry has (UserListEntry.onSerialization per subclass) */
enum { UL_OPS, UL_WHITELIST, UL_BANS, UL_IPBANS, UL_CACHE };
static int list_kind(const ServerUserList *l) {
    if (!strcmp(l->file, "ops.json")) return UL_OPS;
    if (!strcmp(l->file, "whitelist.json")) return UL_WHITELIST;
    if (!strcmp(l->file, "banned-players.json")) return UL_BANS;
    if (!strcmp(l->file, "banned-ips.json")) return UL_IPBANS;
    return UL_CACHE;
}

/* 0 when there is nowhere to put the file: an integrated server started by a test has no data directory, and
 * writing "/ops.json" at the root of the drive because of it would be worse than not writing it at all. */
static int list_path(const ServerUserList *l, char *out, size_t n) {
    if (!g_server.data_dir[0] || !l->file[0]) return 0;
    snprintf(out, n, "%s/%s", g_server.data_dir, l->file);
    return 1;
}

void sv_userlist_save(ServerUserList *l) {
    int kind = list_kind(l);
    Buf b = {0};
    if (kind == UL_CACHE) {
        /* PlayerProfileCache: a plain Gson, one line */
        buf_push(&b, "[", 1);
        for (int i = 0; i < l->n; i++) {
            if (i) buf_push(&b, ",", 1);
            buf_push(&b, "{\"name\":", 8);
            json_escape_into(&b, l->v[i].name);
            buf_push(&b, ",\"uuid\":", 8);
            json_escape_into(&b, l->v[i].uuid);
            buf_push(&b, ",\"expiresOn\":", 13);
            json_escape_into(&b, l->v[i].expires_on);
            buf_push(&b, "}", 1);
        }
        buf_push(&b, "]", 1);
    } else if (l->n == 0) {
        buf_push(&b, "[]", 2);
    } else {
        buf_push(&b, "[\n", 2);
        for (int i = 0; i < l->n; i++) {
            ServerUser *u = &l->v[i];
            int first = 1;
            char num[16];
            if (i) buf_push(&b, ",\n", 2);
            buf_push(&b, "  {\n", 4);
            if (kind == UL_IPBANS) field_str(&b, "ip", u->ip, &first);
            else {
                field_str(&b, "uuid", u->uuid, &first);
                field_str(&b, "name", u->name, &first);
            }
            if (kind == UL_OPS) {
                snprintf(num, sizeof num, "%d", u->level);
                field_raw(&b, "level", num, &first);
                field_raw(&b, "bypassesPlayerLimit", u->bypass ? "true" : "false", &first);
            } else if (kind == UL_BANS || kind == UL_IPBANS) {
                field_str(&b, "created", u->created, &first);
                field_str(&b, "source", u->source, &first);
                field_str(&b, "expires", u->expires[0] ? u->expires : "forever", &first);
                field_str(&b, "reason", u->reason, &first);
            }
            buf_push(&b, "\n  }", 4);
        }
        buf_push(&b, "\n]", 2);
    }
    char path[1200];
    if (!list_path(l, path, sizeof path)) { buf_free(&b); return; }
    if (!file_write(path, b.data, b.len)) log_warn("Failed to save %s", path);
    buf_free(&b);
}

static void userlist_load(ServerUserList *l, const char *file) {
    l->n = 0;
    snprintf(l->file, sizeof l->file, "%s", file);
    char path[1200];
    if (!list_path(l, path, sizeof path)) return;
    size_t len = 0;
    uint8_t *raw = file_read(path, &len);
    if (!raw) { sv_userlist_save(l); return; }
    JVal *root = json_parse((const char *)raw);
    free(raw);
    if (!root || root->type != J_ARR) { json_free(root); log_warn("Failed to load %s", path); return; }
    for (int i = 0; i < root->count; i++) {
        JVal *e = root->items[i];
        if (!e || e->type != J_OBJ) continue;
        ServerUser *u = sv_userlist_add(l);
        snprintf(u->uuid, sizeof u->uuid, "%s", json_str(e, "uuid", ""));
        snprintf(u->name, sizeof u->name, "%s", json_str(e, "name", ""));
        snprintf(u->ip, sizeof u->ip, "%s", json_str(e, "ip", ""));
        u->level = (int)json_num(e, "level", 4);
        u->bypass = json_bool(e, "bypassesPlayerLimit", 0);
        snprintf(u->created, sizeof u->created, "%s", json_str(e, "created", ""));
        snprintf(u->source, sizeof u->source, "%s", json_str(e, "source", ""));
        snprintf(u->expires, sizeof u->expires, "%s", json_str(e, "expires", "forever"));
        snprintf(u->reason, sizeof u->reason, "%s", json_str(e, "reason", ""));
        snprintf(u->expires_on, sizeof u->expires_on, "%s", json_str(e, "expiresOn", ""));
    }
    json_free(root);
}

void sv_userlists_load(void) {
    userlist_load(&g_server.ops, "ops.json");
    userlist_load(&g_server.whitelist, "whitelist.json");
    userlist_load(&g_server.banned_players, "banned-players.json");
    userlist_load(&g_server.banned_ips, "banned-ips.json");
    userlist_load(&g_server.usercache, "usercache.json");
}

ServerUser *sv_userlist_add(ServerUserList *l) {
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 8;
        l->v = xrealloc(l->v, sizeof *l->v * (size_t)l->cap);
    }
    ServerUser *u = &l->v[l->n++];
    memset(u, 0, sizeof *u);
    snprintf(u->expires, sizeof u->expires, "forever");
    u->level = 4;
    return u;
}

/* UserList.getEntry: the profile's UUID when it is known, otherwise the name (the lists are keyed by GameProfile,
 * which compares by id, and offline ids are derived from the name, so either identifies the same player). */
ServerUser *sv_userlist_find(ServerUserList *l, const char *uuid, const char *name) {
    for (int i = 0; i < l->n; i++) {
        if (uuid && uuid[0] && l->v[i].uuid[0] && ci_eq(l->v[i].uuid, uuid)) return &l->v[i];
        if (name && name[0] && l->v[i].name[0] && ci_eq(l->v[i].name, name)) return &l->v[i];
    }
    return NULL;
}

int sv_userlist_remove(ServerUserList *l, ServerUser *u) {
    int i = (int)(u - l->v);
    if (i < 0 || i >= l->n) return 0;
    memmove(l->v + i, l->v + i + 1, sizeof *l->v * (size_t)(l->n - i - 1));
    l->n--;
    sv_userlist_save(l);
    return 1;
}

/* PlayerProfileCache.addEntry: the entry expires a month from now */
void sv_usercache_add(const char *name, const char *uuid) {
    ServerUserList *l = &g_server.usercache;
    if (!l->file[0]) snprintf(l->file, sizeof l->file, "usercache.json");
    ServerUser *u = sv_userlist_find(l, uuid, NULL);
    if (!u) u = sv_userlist_add(l);
    snprintf(u->name, sizeof u->name, "%s", name);
    snprintf(u->uuid, sizeof u->uuid, "%s", uuid);
    user_date(u->expires_on, sizeof u->expires_on, 30LL * 24 * 3600 * 1000);
    sv_userlist_save(l);
}

int sv_usercache_lookup(const char *name, char uuid[37], char real_name[17]) {
    ServerUser *u = sv_userlist_find(&g_server.usercache, NULL, name);
    if (!u) return 0;
    if (uuid) snprintf(uuid, 37, "%s", u->uuid);
    if (real_name) snprintf(real_name, 17, "%s", u->name);
    return 1;
}

/* UserListBans.isBanned: an entry whose expiry has passed is dropped rather than enforced */
static int ban_message(ServerUserList *l, ServerUser *u, char *reason, size_t n) {
    if (!u) return 0;
    if (u->expires[0] && strcmp(u->expires, "forever")) {
        /* the expiry is a local timestamp; compare textually against now in the same format, which orders
         * correctly for "yyyy-MM-dd HH:mm:ss" (the trailing zone offset is the same on both sides) */
        char now[40];
        user_date(now, sizeof now, 0);
        if (strncmp(now, u->expires, 19) > 0) { sv_userlist_remove(l, u); return 0; }
    }
    if (reason && n) {
        if (u->expires[0] && strcmp(u->expires, "forever"))
            snprintf(reason, n, "%s\nYour ban will be removed on %s", u->reason[0] ? u->reason : "Banned by an operator.", u->expires);
        else snprintf(reason, n, "%s", u->reason[0] ? u->reason : "Banned by an operator.");
    }
    return 1;
}

int sv_is_banned(const char *uuid, const char *name, char *reason, size_t n) {
    return ban_message(&g_server.banned_players, sv_userlist_find(&g_server.banned_players, uuid, name), reason, n);
}

int sv_is_ip_banned(const char *ip, char *reason, size_t n) {
    ServerUserList *l = &g_server.banned_ips;
    for (int i = 0; i < l->n; i++)
        if (!strcmp(l->v[i].ip, ip)) return ban_message(l, &l->v[i], reason, n);
    return 0;
}
