/* server_props.c - the dedicated server's configuration files, in vanilla's formats:
 *
 *   server.properties   PropertyManager / ServerProperties: a java.util.Properties file. Vanilla writes it with
 *                       Properties.store, whose order is the iteration order of a java.util.Hashtable - which
 *                       depends on which keys went in and in what order: the file's keys as Properties.load put
 *                       them, then each key DedicatedServer asks for and the file lacks, in the order it asks
 *                       (getIntProperty and friends add it). That history is kept (props_note) and the Hashtable
 *                       replayed over it (hashtable_order), so a key this build does not know lands where vanilla
 *                       would put it, and a file vanilla wrote comes back in vanilla's order. The lines end in the
 *                       platform's line.separator (BufferedWriter.newLine), and the two leading comment lines are
 *                       Properties.store's: "#Minecraft server properties" and "#" + new Date(). Keys that are
 *                       known but out of range are clamped and logged, so a player who sets view-distance=200 is
 *                       told what actually happened.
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

/* ---- java.util.Properties ----
 * The file is ISO-8859-1 (Properties.load(InputStream)), so every byte is one char; strings are UTF-8 in here. */
static void utf8_put(Buf *b, uint32_t cp) {
    uint8_t u[4];
    size_t n;
    if (cp < 0x80) { u[0] = (uint8_t)cp; n = 1; }
    else if (cp < 0x800) { u[0] = (uint8_t)(0xC0 | cp >> 6); u[1] = (uint8_t)(0x80 | (cp & 0x3F)); n = 2; }
    else if (cp < 0x10000) { u[0] = (uint8_t)(0xE0 | cp >> 12); u[1] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F)); u[2] = (uint8_t)(0x80 | (cp & 0x3F)); n = 3; }
    else { u[0] = (uint8_t)(0xF0 | cp >> 18); u[1] = (uint8_t)(0x80 | ((cp >> 12) & 0x3F)); u[2] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F)); u[3] = (uint8_t)(0x80 | (cp & 0x3F)); n = 4; }
    buf_push(b, u, n);
}

/* Properties.loadConvert: \uXXXX (UTF-16 units, a surrogate pair becoming one code point), \t \r \n \f, and
 * a backslash before anything else is just that character */
static char *props_load_convert(const uint8_t *s, size_t n) {
    Buf b = {0};
    uint32_t high = 0;
    for (size_t i = 0; i < n; ) {
        uint32_t c = s[i++];
        if (c == '\\' && i < n) {
            c = s[i++];
            if (c == 'u') {
                uint32_t v = 0;
                for (int k = 0; k < 4; k++) {
                    int h = i < n ? s[i++] : 0;
                    if (h >= '0' && h <= '9') v = v * 16 + (uint32_t)(h - '0');
                    else if (h >= 'a' && h <= 'f') v = v * 16 + (uint32_t)(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F') v = v * 16 + (uint32_t)(h - 'A' + 10);
                    else { log_warn("server.properties: Malformed \\uxxxx encoding."); break; }
                }
                c = v;
            } else if (c == 't') c = '\t';
            else if (c == 'r') c = '\r';
            else if (c == 'n') c = '\n';
            else if (c == 'f') c = '\f';
        }
        if (c >= 0xD800 && c < 0xDC00) { if (high) utf8_put(&b, 0xFFFD); high = c; continue; }
        if (c >= 0xDC00 && c < 0xE000 && high) { utf8_put(&b, 0x10000 + ((high - 0xD800) << 10) + (c - 0xDC00)); high = 0; continue; }
        if (high) { utf8_put(&b, 0xFFFD); high = 0; }
        utf8_put(&b, c);
    }
    if (high) utf8_put(&b, 0xFFFD);
    uint8_t z = 0;
    buf_push(&b, &z, 1);
    return (char *)b.data;
}

/* Properties.load0 / LineReader: logical lines (a natural line ending in an odd number of backslashes goes on in
 * the next, minus that one's leading whitespace), blank lines and '#' / '!' comments skipped, the key running to the
 * first unescaped '=', ':' or whitespace, then whitespace with at most one '=' or ':' in it before the value */
static void props_load_text(const uint8_t *s, size_t n, void (*cb)(void *ctx, const char *key, const char *value), void *ctx) {
    Buf line = {0};
    size_t i = 0;
    while (i < n) {
        line.len = 0;
        int skip_ws = 1, comment = 0, continuing = 0, have = 0;
        for (;;) {
            if (i >= n) break;
            uint8_t c = s[i++];
            if (skip_ws) {
                if (c == ' ' || c == '\t' || c == '\f') continue;
                if (!continuing && (c == '\r' || c == '\n')) continue;
                skip_ws = 0;
                continuing = 0;
                if (!have && (c == '#' || c == '!')) comment = 1;
            }
            if (c == '\n' || c == '\r') {
                if (c == '\r' && i < n && s[i] == '\n') i++;
                if (comment) { comment = 0; skip_ws = 1; line.len = 0; have = 0; continue; }
                size_t bs = 0;
                while (bs < line.len && line.data[line.len - 1 - bs] == '\\') bs++;
                if (bs % 2 == 1) { line.len--; skip_ws = 1; continuing = 1; continue; }
                break;
            }
            buf_push(&line, &c, 1);
            have = 1;
        }
        if (comment || !line.len) continue;
        const uint8_t *l = line.data;
        size_t limit = line.len, key_len = 0, value_start = limit;
        int has_sep = 0, preceding_bs = 0;
        while (key_len < limit) {
            uint8_t c = l[key_len];
            if ((c == '=' || c == ':') && !preceding_bs) { value_start = key_len + 1; has_sep = 1; break; }
            if ((c == ' ' || c == '\t' || c == '\f') && !preceding_bs) { value_start = key_len + 1; break; }
            preceding_bs = c == '\\' ? !preceding_bs : 0;
            key_len++;
        }
        while (value_start < limit) {
            uint8_t c = l[value_start];
            if (c != ' ' && c != '\t' && c != '\f') {
                if (!has_sep && (c == '=' || c == ':')) has_sep = 1;
                else break;
            }
            value_start++;
        }
        char *key = props_load_convert(l, key_len);
        char *value = props_load_convert(l + value_start, limit - value_start);
        cb(ctx, key, value);
        free(key);
        free(value);
    }
    buf_free(&line);
}

/* Properties.saveConvert with escapeUnicode: '\\', the separators and comment characters escaped, a space
 * escaped in a key or at the start of a value, control characters as \t \n \r \f, and every char outside
 * 0x20..0x7E as \uXXXX (UTF-16 units, upper-case hex) */
static void props_save_convert(Buf *b, const char *str, int escape_space) {
    const unsigned char *p = (const unsigned char *)str;
    int first = 1;
    while (*p) {
        uint32_t cp;
        int len = 1;
        if (*p < 0x80) cp = *p;
        else if ((*p & 0xE0) == 0xC0 && p[1]) { cp = (uint32_t)(p[0] & 0x1F) << 6 | (p[1] & 0x3F); len = 2; }
        else if ((*p & 0xF0) == 0xE0 && p[1] && p[2]) { cp = (uint32_t)(p[0] & 0x0F) << 12 | (uint32_t)(p[1] & 0x3F) << 6 | (p[2] & 0x3F); len = 3; }
        else if ((*p & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) { cp = (uint32_t)(p[0] & 0x07) << 18 | (uint32_t)(p[1] & 0x3F) << 12 | (uint32_t)(p[2] & 0x3F) << 6 | (p[3] & 0x3F); len = 4; }
        else cp = *p;
        p += len;
        char tmp[16];
        uint32_t units[2];
        int nu = 1;
        if (cp >= 0x10000) { units[0] = 0xD800 + ((cp - 0x10000) >> 10); units[1] = 0xDC00 + ((cp - 0x10000) & 0x3FF); nu = 2; }
        else units[0] = cp;
        for (int u = 0; u < nu; u++) {
            uint32_t c = units[u];
            if (c > 61 && c < 127) {
                if (c == '\\') buf_push(b, "\\\\", 2);
                else { char ch = (char)c; buf_push(b, &ch, 1); }
            } else if (c == ' ') {
                if (first || escape_space) buf_push(b, "\\ ", 2);
                else buf_push(b, " ", 1);
            } else if (c == '\t') buf_push(b, "\\t", 2);
            else if (c == '\n') buf_push(b, "\\n", 2);
            else if (c == '\r') buf_push(b, "\\r", 2);
            else if (c == '\f') buf_push(b, "\\f", 2);
            else if (c == '=' || c == ':' || c == '#' || c == '!') { tmp[0] = '\\'; tmp[1] = (char)c; buf_push(b, tmp, 2); }
            else if (c < 0x20 || c > 0x7E) { snprintf(tmp, sizeof tmp, "\\u%04X", (unsigned)c); buf_push(b, tmp, 6); }
            else { char ch = (char)c; buf_push(b, &ch, 1); }
            first = 0;
        }
    }
}

/* System.getProperty("line.separator"), which BufferedWriter.newLine writes */
#ifdef _WIN32
#define PROPS_NL "\r\n"
#else
#define PROPS_NL "\n"
#endif

static void props_write_pair(Buf *b, const char *key, const char *value) {
    props_save_convert(b, key, 1);
    buf_push(b, "=", 1);
    props_save_convert(b, value, 0);
    buf_push(b, PROPS_NL, strlen(PROPS_NL));
}

/* Date.toString: "EEE MMM dd HH:mm:ss zzz yyyy", zzz being the zone's short name as the JRE knows it. A POSIX C
 * library's %Z is that abbreviation already; Windows' is the zone's long Windows name, which is mapped to the
 * abbreviation the JRE shows for the zone it maps that Windows zone to (and to Java's "GMT+hh:mm" when it is not
 * one of these). */
static void java_date_string(char *out, size_t n) {
    time_t now = time(NULL);
    struct tm *tm = util_localtime(&now, &(struct tm){0});
    if (!tm) { snprintf(out, n, "Thu Jan 01 00:00:00 GMT 1970"); return; }
    char head[64], zone[96] = "", year[16];
    strftime(head, sizeof head, "%a %b %d %H:%M:%S", tm);
    strftime(year, sizeof year, "%Y", tm);
    strftime(zone, sizeof zone, "%Z", tm);
#ifdef _WIN32
    static const struct { const char *win, *std, *dst; } Z[] = {
        {"Pacific", "PST", "PDT"}, {"Mountain", "MST", "MDT"}, {"US Mountain", "MST", "MST"}, {"Central", "CST", "CDT"},
        {"Eastern", "EST", "EDT"}, {"US Eastern", "EST", "EDT"}, {"Alaskan", "AKST", "AKDT"}, {"Hawaiian", "HST", "HDT"},
        {"Atlantic", "AST", "ADT"}, {"Newfoundland", "NST", "NDT"}, {"GMT", "GMT", "BST"}, {"Greenwich", "GMT", "GMT"},
        {"UTC", "UTC", "UTC"}, {"W. Europe", "CET", "CEST"}, {"Romance", "CET", "CEST"}, {"Central Europe", "CET", "CEST"},
        {"Central European", "CET", "CEST"}, {"E. Europe", "EET", "EEST"}, {"FLE", "EET", "EEST"}, {"GTB", "EET", "EEST"},
        {"Russian", "MSK", "MSK"}, {"Tokyo", "JST", "JDT"}, {"China", "CST", "CDT"}, {"India", "IST", "IST"},
        {"Korea", "KST", "KDT"}, {"Singapore", "SGT", "SGT"}, {"AUS Eastern", "AEST", "AEDT"},
        {"E. Australia", "AEST", "AEST"}, {"Cen. Australia", "ACST", "ACDT"}, {"W. Australia", "AWST", "AWST"},
        {"New Zealand", "NZST", "NZDT"}, {"E. South America", "BRT", "BRST"}, {"Israel", "IST", "IDT"},
    };
    const char *abbr = NULL;
    for (size_t i = 0; i < sizeof Z / sizeof Z[0] && !abbr; i++) {
        size_t l = strlen(Z[i].win);
        if (!strncmp(zone, Z[i].win, l) && (!strcmp(zone + l, " Standard Time") || !strcmp(zone + l, " Daylight Time") ||
                                            !strcmp(zone + l, " Summer Time")))
            abbr = tm->tm_isdst > 0 ? Z[i].dst : Z[i].std;
    }
    if (abbr) snprintf(zone, sizeof zone, "%s", abbr);
    else {
        /* TimeZone.getDisplayName of a custom zone: "GMT+hh:mm" */
        struct tm g = *util_gmtime(&now, &(struct tm){0});
        g.tm_isdst = tm->tm_isdst;
        long off = (long)difftime(mktime(tm), mktime(&g)) / 60;
        snprintf(zone, sizeof zone, "GMT%c%02ld:%02ld", off < 0 ? '-' : '+', labs(off) / 60, labs(off) % 60);
    }
#endif
    snprintf(out, n, "%s %s %s", head, zone, year);
}

/* the keys of an existing file this build does not know: kept and written back after the known ones */
typedef struct { char key[128], value[1024]; } ExtraProp;
static ExtraProp g_extra[64];
static int g_extra_count;
static int g_spawn_protection_present;

/* the Hashtable's insertion history: every key in the order it was first put */
static char g_order[128][128];
static int g_order_count;

static void props_note(const char *key) {
    for (int i = 0; i < g_order_count; i++) if (!strcmp(g_order[i], key)) return;
    if (g_order_count < (int)(sizeof g_order / sizeof g_order[0])) snprintf(g_order[g_order_count++], sizeof g_order[0], "%s", key);
}

/* the order DedicatedServer.init (and DedicatedPlayerList, and what they call) first asks for each key: a missing
 * key is put by its getter in this order. Replayed through the Hashtable it gives the order of a freshly generated
 * vanilla server.properties, key for key. */
static const char *const READ_ORDER[] = {
    "online-mode", "prevent-proxy-connections", "server-ip", "spawn-animals", "spawn-npcs", "pvp", "allow-flight",
    "resource-pack", "resource-pack-sha1", "motd", "force-gamemode", "player-idle-timeout", "difficulty",
    "generate-structures", "gamemode", "server-port", "view-distance", "max-players", "white-list", "level-name",
    "level-seed", "level-type", "generator-settings", "max-build-height", "allow-nether", "spawn-monsters",
    "op-permission-level", "enable-query", "enable-rcon", "max-tick-time", "snooper-enabled", "hardcore",
    "enable-command-block", "network-compression-threshold", "max-world-size",
};

/* java.util.Hashtable(11, 0.75) keys() order after putting keys[0..n) in order: put links at the bucket's head,
 * rehash (count >= threshold before a put) grows to 2n+1 walking the old buckets from the top, each chain from its
 * head, linking each at its new head; keys() walks the buckets from the top, each chain from its head */
static void hashtable_order(char (*keys)[128], int n, int *out) {
    int cap = 11, thr = 8, count = 0;
    int *head = xmalloc(sizeof(int) * (size_t)cap), *next = xmalloc(sizeof(int) * (size_t)(n + 1));
    for (int i = 0; i < cap; i++) head[i] = -1;
    for (int k = 0; k < n; k++) {
        if (count >= thr) {
            int ncap = cap * 2 + 1;
            int *nh = xmalloc(sizeof(int) * (size_t)ncap);
            for (int i = 0; i < ncap; i++) nh[i] = -1;
            for (int i = cap - 1; i >= 0; i--)
                for (int e = head[i]; e >= 0; ) {
                    int nx = next[e];
                    int b = (int)(((uint32_t)java_string_hash(keys[e]) & 0x7FFFFFFFu) % (uint32_t)ncap);
                    next[e] = nh[b];
                    nh[b] = e;
                    e = nx;
                }
            free(head);
            head = nh;
            cap = ncap;
            thr = (int)((double)cap * 0.75);
        }
        int b = (int)(((uint32_t)java_string_hash(keys[k]) & 0x7FFFFFFFu) % (uint32_t)cap);
        next[k] = head[b];
        head[b] = k;
        count++;
    }
    int m = 0;
    for (int i = cap - 1; i >= 0; i--) for (int e = head[i]; e >= 0; e = next[e]) out[m++] = e;
    free(head);
    free(next);
}

static void write_props(const ServerProps *p, const char *path) {
    Buf b = {0};
    char line[5200];
    char date[96];
    java_date_string(date, sizeof date);
    int n = snprintf(line, sizeof line, "#Minecraft server properties" PROPS_NL "#%s" PROPS_NL, date);
    buf_push(&b, line, (size_t)n);
    ServerProps tmp = *p;
    /* every known key is in the table (its getter has run by the time anything is saved) */
    for (int i = 0; i < (int)(sizeof READ_ORDER / sizeof READ_ORDER[0]); i++) props_note(READ_ORDER[i]);
    for (int i = 0; i < PROP_COUNT; i++) props_note(PROPS[i].key);
    int order[128];
    hashtable_order(g_order, g_order_count, order);
    for (int k = 0; k < g_order_count; k++) {
        const char *key = g_order[order[k]];
        char num[32];
        const PropDef *d = NULL;
        for (int i = 0; i < PROP_COUNT; i++) if (!strcmp(PROPS[i].key, key)) { d = &PROPS[i]; break; }
        if (d) {
            if (d->type == P_STR) props_write_pair(&b, d->key, prop_str(&tmp, d));
            else if (d->type == P_BOOL) props_write_pair(&b, d->key, *prop_int(&tmp, d) ? "true" : "false");
            else { snprintf(num, sizeof num, "%d", *prop_int(&tmp, d)); props_write_pair(&b, d->key, num); }
        } else if (!strcmp(key, "spawn-protection")) {
            if (!g_spawn_protection_present) continue;
            snprintf(num, sizeof num, "%d", p->spawn_protection);
            props_write_pair(&b, key, num);
        } else {
            const char *v = sv_props_extra_get(key);
            if (v) props_write_pair(&b, key, v);
        }
    }
    if (!file_write(path, b.data, b.len)) log_warn("Failed to save %s", path);
    buf_free(&b);
}

/* PropertyManager.getStringProperty / setProperty for the keys outside PROPS */
const char *sv_props_extra_get(const char *key) {
    for (int i = 0; i < g_extra_count; i++) if (!strcmp(g_extra[i].key, key)) return g_extra[i].value;
    return NULL;
}

void sv_props_extra_set(const char *key, const char *value) {
    int i = 0;
    while (i < g_extra_count && strcmp(g_extra[i].key, key)) i++;
    if (i == g_extra_count) {
        if (g_extra_count >= (int)(sizeof g_extra / sizeof g_extra[0])) return;
        g_extra_count++;
        snprintf(g_extra[i].key, sizeof g_extra[i].key, "%s", key);
        props_note(key);
    }
    snprintf(g_extra[i].value, sizeof g_extra[i].value, "%s", value ? value : "");
}

/* PropertyManager.getBooleanProperty for a key outside PROPS: a missing key is added with the default (and the file
 * saved); the value is Boolean.parseBoolean's (case-insensitive "true"). Only a dedicated server has the file. */
int sv_props_flag(const char *key, int def) {
    if (!g_server.dedicated) return def;
    const char *v = sv_props_extra_get(key);
    if (!v) {
        sv_props_extra_set(key, def ? "true" : "false");
        write_props(&g_server.props, g_server.props_path);
        return def;
    }
    const char *t = "true";
    int i = 0;
    while (v[i] && t[i] && (v[i] | 0x20) == t[i]) i++;
    return !v[i] && !t[i];
}

/* PropertyManager.saveProperties */
void sv_props_save(const ServerProps *p, const char *path) { write_props(p, path); }

/* keys DedicatedServer and its listeners read on demand: present in a vanilla file, so not "unknown" */
static int known_optional_key(const char *key) {
    static const char *const K[] = {"rcon.port", "rcon.password", "query.port", "debug", "broadcast-rcon-to-ops",
                                    "broadcast-console-to-ops", "use-native-transport", "resource-pack-hash",
                                    "announce-player-achievements", NULL};
    for (int i = 0; K[i]; i++) if (!strcmp(K[i], key)) return 1;
    return 0;
}

typedef struct { ServerProps *p; const char *path; } PropsLoad;

static void props_load_cb(void *vctx, const char *key, const char *value) {
    PropsLoad *ctx = vctx;
    props_note(key);                 /* Properties.load: put in the file's order */
    ServerProps *p = ctx->p;
    if (!strcmp(key, "spawn-protection")) {
        g_spawn_protection_present = 1;
        p->spawn_protection = parse_int_def(value, 16);
        if (p->spawn_protection < 0) p->spawn_protection = 0;
        return;
    }
    const PropDef *d = NULL;
    for (int i = 0; i < PROP_COUNT; i++) if (!strcmp(PROPS[i].key, key)) { d = &PROPS[i]; break; }
    if (d) { prop_set(p, d, value, ctx->path, NULL); return; }
    /* Properties is a Hashtable: a key given twice keeps its last value */
    for (int i = 0; i < g_extra_count; i++)
        if (!strcmp(g_extra[i].key, key)) { snprintf(g_extra[i].value, sizeof g_extra[0].value, "%s", value); return; }
    if (g_extra_count < (int)(sizeof g_extra / sizeof g_extra[0])) {
        snprintf(g_extra[g_extra_count].key, sizeof g_extra[0].key, "%s", key);
        snprintf(g_extra[g_extra_count].value, sizeof g_extra[0].value, "%s", value);
        g_extra_count++;
    }
    if (!known_optional_key(key)) sv_log("Ignoring unknown property %s in %s", key, ctx->path);
}

int sv_props_load(ServerProps *p, const char *path) {
    sv_props_defaults(p);
    g_extra_count = 0;
    g_spawn_protection_present = 0;
    g_order_count = 0;
    size_t len = 0;
    uint8_t *raw = file_read(path, &len);
    if (!raw) {
        sv_log("Generating new properties file");
        sv_log("online-mode is set to false: SlopCraft has no Mojang authentication, so players are identified by "
               "name only.  Do not expose this server to the internet.");
        write_props(p, path);
        return 0;
    }
    PropsLoad ctx = {p, path};
    props_load_text(raw, len, props_load_cb, &ctx);
    free(raw);
    write_props(p, path);      /* PropertyManager.saveProperties at the end of DedicatedServer.init */
    return 1;
}

/* ================================================================== eula.txt (ServerEula) */
/* Boolean.parseBoolean(properties.getProperty("eula", "false")): "true" in any case */
static void eula_cb(void *ctx, const char *key, const char *value) {
    if (strcmp(key, "eula")) return;
    const char *t = "true";
    int i = 0;
    while (value[i] && t[i] && (value[i] | 0x20) == t[i]) i++;
    *(int *)ctx = !value[i] && !t[i];
}

/* ServerEula.createEULAFile: Properties.store with vanilla's comment, the date line and eula=false */
void sv_eula_create(const char *dir) {
    char path[1200];
    snprintf(path, sizeof path, "%s/eula.txt", dir);
    static const char text[] =
        "#By changing the setting below to TRUE you are indicating your agreement to our EULA "
        "(https://account.mojang.com/documents/minecraft_eula)." PROPS_NL;
    char buf[sizeof text + 128];
    char date[96];
    java_date_string(date, sizeof date);
    int n = snprintf(buf, sizeof buf, "%s#%s" PROPS_NL "eula=false" PROPS_NL, text, date);
    if (!file_write(path, (const uint8_t *)buf, (size_t)n)) sv_log_thread("main", "WARN", "Failed to save eula.txt");
}

/* ServerEula.loadEULAFile: a file that cannot be read logs "Failed to load eula.txt" and is created (eula=false) */
int sv_eula_check(const char *dir) {
    char path[1200];
    snprintf(path, sizeof path, "%s/eula.txt", dir);
    size_t len = 0;
    uint8_t *raw = file_read(path, &len);
    if (!raw) {
        sv_log_thread("main", "WARN", "Failed to load eula.txt");
        sv_eula_create(dir);
        return 0;
    }
    int accepted = 0;
    props_load_text(raw, len, eula_cb, &accepted);
    free(raw);
    return accepted;
}

/* ================================================================== the user lists */

/* SimpleDateFormat("yyyy-MM-dd HH:mm:ss Z") */
static void user_date(char *out, size_t n, int64_t millis_from_now) {
    time_t t = time(NULL) + (time_t)(millis_from_now / 1000);
    struct tm *tm = util_localtime(&t, &(struct tm){0});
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
        /* PlayerProfileCache: a plain Gson, one line, the most recently used profile first, at most 1000
         * (getEntriesWithLimit) */
        buf_push(&b, "[", 1);
        for (int i = 0; i < l->n && i < 1000; i++) {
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
    sv_usercache_load();
}

void sv_userlists_free(void) {
    ServerUserList *all[] = {&g_server.ops, &g_server.whitelist, &g_server.banned_players, &g_server.banned_ips,
                             &g_server.usercache};
    for (int i = 0; i < (int)(sizeof all / sizeof all[0]); i++) {
        free(all[i]->v);
        all[i]->v = NULL;
        all[i]->n = all[i]->cap = 0;
    }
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

/* the profile cache's list is PlayerProfileCache.gameProfiles, most recently used first: an entry moved to the
 * front keeps its fields */
static ServerUser *usercache_to_front(ServerUserList *l, ServerUser *u) {
    ServerUser t = *u;
    int i = (int)(u - l->v);
    memmove(l->v + 1, l->v, sizeof *l->v * (size_t)i);
    l->v[0] = t;
    return &l->v[0];
}

/* PlayerProfileCache's constructor: usercache.json read in the order it was saved (load() puts the entries back
 * through addEntry in reverse, each at the front). The integrated server has one as well, in the game directory
 * (Minecraft.launchIntegratedServer); a missing file is no error and nothing is written until an entry is added. */
void sv_usercache_load(void) {
    ServerUserList *l = &g_server.usercache;
    l->n = 0;
    snprintf(l->file, sizeof l->file, "usercache.json");
    char path[1200];
    if (!list_path(l, path, sizeof path)) return;
    size_t len = 0;
    uint8_t *raw = file_read(path, &len);
    if (!raw) return;
    free(raw);
    userlist_load(l, "usercache.json");
}

/* PlayerProfileCache.addEntry: the entry expires a month from now and goes to the front, replacing the profile's
 * old entry (by UUID) */
void sv_usercache_add(const char *name, const char *uuid) {
    ServerUserList *l = &g_server.usercache;
    if (!l->file[0]) snprintf(l->file, sizeof l->file, "usercache.json");
    ServerUser *u = sv_userlist_find(l, uuid, NULL);
    if (!u) {
        u = sv_userlist_add(l);
        memset(u, 0, sizeof *u);
    }
    u = usercache_to_front(l, u);
    snprintf(u->name, sizeof u->name, "%s", name);
    snprintf(u->uuid, sizeof u->uuid, "%s", uuid);
    user_date(u->expires_on, sizeof u->expires_on, 30LL * 24 * 3600 * 1000);
    sv_userlist_save(l);
}

/* PlayerProfileCache.getGameProfileForUsername, as far as the cache goes: an expired entry is dropped, a live one
 * moves to the front, and the file is saved either way. (An unknown name is looked up with Mojang's profile
 * repository there - an online service, not done here - and, the server being offline, otherwise becomes an
 * offline profile: callers that need that do it themselves.) */
int sv_usercache_lookup(const char *name, char uuid[37], char real_name[17]) {
    ServerUserList *l = &g_server.usercache;
    ServerUser *u = NULL;
    for (int i = 0; i < l->n && !u; i++) if (l->v[i].name[0] && ci_eq(l->v[i].name, name)) u = &l->v[i];
    if (u) {
        char now[40];
        user_date(now, sizeof now, 0);
        if (u->expires_on[0] && strncmp(now, u->expires_on, 19) >= 0) {   /* the same textual order as the bans */
            memmove(u, u + 1, sizeof *u * (size_t)(l->n - (int)(u - l->v) - 1));
            l->n--;
            u = NULL;
        } else {
            u = usercache_to_front(l, u);
        }
    }
    sv_userlist_save(l);
    if (!u) return 0;
    if (uuid) snprintf(uuid, 37, "%s", u->uuid);
    if (real_name) snprintf(real_name, 17, "%s", u->name);
    return 1;
}

/* PlayerProfileCache.getProfileByUUID (no expiry test, no reordering): 1 with the name, 0 when the cache does not
 * know the UUID, -1 when no server is running (World.getMinecraftServer() == null) */
int server_profile_by_uuid(const char *uuid, char *name, size_t n) {
    if (!g_server.running) return -1;
    ServerUserList *l = &g_server.usercache;
    for (int i = 0; i < l->n; i++)
        if (l->v[i].uuid[0] && ci_eq(l->v[i].uuid, uuid)) { if (name && n) snprintf(name, n, "%s", l->v[i].name); return 1; }
    return 0;
}

/* PlayerProfileCache.getGameProfileForUsername for the game's own callers (Village.writeVillageDataToNBT): the
 * cached profile's UUID, or - the server being offline - the offline UUID of the name, which is then cached as
 * addEntry would. -1 when no server is running. */
int server_profile_by_name(const char *name, char uuid[37]) {
    if (!g_server.running || !name || !name[0]) return -1;
    if (sv_usercache_lookup(name, uuid, NULL)) return 1;
    uint8_t id[16];
    uint64_t most = 0, least = 0;
    sv_offline_uuid(name, id);
    for (int i = 0; i < 8; i++) { most = most << 8 | id[i]; least = least << 8 | id[8 + i]; }
    uuid_format((int64_t)most, (int64_t)least, uuid);
    sv_usercache_add(name, uuid);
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
