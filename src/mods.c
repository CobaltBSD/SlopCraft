/* mods.c - the mod loader, the event bus and the mod registries. See mods.h for the shape and the rules.
 *
 * What is in this file, in order:
 *
 *   1. the mod list       discovery of <gamedir>/mods, the mod.json manifest, dependency ordering
 *   2. file access        reading a file out of a mod, whether the mod is a directory or a .zip
 *   3. the asset layer    the loader assets.c consults last, and the blockstate / model JSON generated for a
 *                         mod that ships only a texture
 *   4. the registries     the queues the Lua API fills, and turning them into real Block and Item objects
 *   5. the event bus      listeners, priorities, cancellation, and the game-thread rule
 *   6. lifecycle          mods_init and friends, called from game.c, block.c, item.c and gui.c
 *
 * Nothing in here runs at all when <gamedir>/mods is missing or empty: mods_init returns before it creates a Lua
 * state, g_active stays 0, and every hook the engine calls returns on its first line.
 */
#include "crafting.h"      /* crafting_mods_clear */
#include "gen_biome.h"     /* feature_minable, LEG, MINABLE_*: a mod's ores */
#include "mods.h"
#include "mods_reg.h"      /* luareg: potions, enchantments, biomes, professions, sounds (mods_reg.c) */
#include "sound.h"
#include "net.h"           /* NetMutex: the bus lock */
#include "assets.h"
#include "advancements.h"   /* g_adv_namespaces_hook */
#include "block.h"
#include "blocks_internal.h"
#include "entity.h"
#include "entity_internal.h"
#include "gui.h"
#include "item.h"
#include "model.h"
#include "util.h"
#include "world.h"
#include "commands.h"      /* [luaevents] g_gamerule_changed_hook */
#include "game.h"          /* [luaevents] g_game, GSE_* */
#include "render_mobs.h"    /* [luaevents] g_rm_render_event_hook */
#include "server.h"        /* [luaevents] the server's players */
#include <ctype.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <pthread.h>
#endif

char g_jvm_java_version[64];   /* mods.h: the Forge layer's JVM, "" without one */

#define MAX_MODS 64
/* Forge mods are loaded by the layer; here they are only resources and names, and a modpack has hundreds */
#define MAX_FORGE_SOURCES 512
#define MAX_MOD_FILES 512
#define MAX_DEPS 16
/* The registries' own limits, not this file's: a block id is 12 bits (Forge's GameData.MAX_BLOCK_ID is 4095, and the
 * chunk stores (id << 4) | meta), an item id is below Forge's MAX_ITEM_ID 31999 (item.c ITEM_ID_LIMIT). A mod set can
 * fill them - Advent of Ascension alone has 1400 blocks, 2700 items and 740 entities - and when it does, the game
 * says so before any world is opened (mods_registry_full), as Forge's registry throws. Entities have no fixed limit in
 * Forge; this is the engine's table. Dimensions have none here either, as in Forge's DimensionManager: the server's
 * world slots grow with them (server.h SV_MAX_WORLDS). */
#define MAX_MOD_BLOCKS 4096
#define MAX_MOD_ITEMS 32000
#define MAX_MOD_ENTITIES 4096

typedef struct Mod {
    char id[64];
    char name[128];
    char version[32];
    char description[4096];       /* the whole of it: the Mods screen wraps and scrolls it (GuiModList.Info) */
    char authors[256];            /* mod.json "authors" (a string, or an array joined with ", ") */
    char url[256];
    char credits[256];
    char logo[128];               /* mod.json "logoFile": a PNG inside the mod, for the Mods screen */
    char entry[128];              /* the Lua file, relative to the mod root */
    char coremod[128];            /* mod.json "coremod": a Lua file run before every mod's entry point, "" = none */
    char path[1024];              /* the directory, or the .zip */
    Zip *zip;                     /* non-NULL for a .zip mod */
    char deps[MAX_DEPS][64];
    int dep_optional[MAX_DEPS];
    int dep_count;
    int loaded;
    int forge;                    /* a Forge mod's jar: its files are under assets/<id>/, Forge's layout */
    /* [luaent] what FML's @Mod says about the other side of a connection: acceptableRemoteVersions ("" the same
     * version, "*" any or none, else a Maven version range), clientSideOnly, serverSideOnly */
    char remote_versions[64];
    int client_side_only, server_side_only;
} Mod;

static Mod g_mods[MAX_MODS];
/* Forge mods' jars, as asset sources only: the Forge layer loads the mods themselves (src/forge), and they are
 * listed on the Mods screen through it, so they are kept apart from the Lua mods and counted separately. */
static Mod g_forge_sources[MAX_FORGE_SOURCES];
static int g_forge_source_count;
static int g_mod_count;

typedef struct { char id[64]; char reason[256]; } FailedMod;
static FailedMod g_failed[MAX_MODS];
static int g_failed_count;

/* The Lua mods config/fmlModState.properties switched off: Loader.disableRequestedMods, as the Forge layer applies it
 * to the Forge mods (java/src/slopcraft/forge/ModLoader.java). FML's ModState.DISABLED - on the Mods screen, never
 * loaded, and no dependency of another mod. */
typedef struct { char id[64]; char name[128]; char version[32]; } OffMod;
static OffMod g_off[MAX_MODS];
static int g_off_count;

static int g_active;              /* 1 once at least one mod has loaded */
static void world_event(struct World *w, int what);   /* g_mods_world_hook: WorldEvent.Load / Save / Unload */
static void chunk_watch_event(struct World *w, Entity *player, int cx, int cz, int watch);   /* g_mods_chunk_watch_hook */
static int g_disabled;            /* --no-mods */
static char g_jars[MAX_MOD_FILES][128]; /* Forge .jar files seen in the directory, for the summary and the mods screen */
static int g_jar_count;
static char g_mods_dir[1100];

int mods_jar_count(void) { return g_jar_count; }
const char *mods_jar_at(int i) { return (i >= 0 && i < g_jar_count) ? g_jars[i] : NULL; }

int mods_active(void) { return g_active; }
void mods_client_frame(void) { if (g_active) modlua_client_frame(); }
int mods_count(void) { return g_mod_count; }

/* ---- [luaent] the Lua mods as FML's handshake presents mods (FMLHandshakeMessage.ModList): each loaded one's id and
 * version, so a SlopCraft client and server - and a Forge one - see each other's Lua mods as they see Forge mods. The
 * Forge layer's own handshake (FMLHandshakeMessage, NetworkRegistry.checkModList) calls these. */
int mods_handshake_entries(ModHandshakeEntry *out, int max) {
    int n = 0;
    for (int i = 0; i < g_mod_count && n < max; i++) {
        if (!g_mods[i].loaded) continue;
        snprintf(out[n].id, sizeof out[n].id, "%s", g_mods[i].id);
        snprintf(out[n].version, sizeof out[n].version, "%s", g_mods[i].version);
        n++;
    }
    return n;
}

/* fgmisc's VersionRange.containsVersion, below: one Maven range check for FML's handshake and for this one */
static int version_in_range(const char *range, const char *v);

/* NetworkModHolder.acceptVersion / checkCompatible for a Lua mod: 1 when the other side's version (NULL: it has not
 * got the mod) is acceptable. remote_is_server: the other side is the server (a client-only mod is never required
 * there, a server-only one never on a client). */
int mods_handshake_accepts(const char *id, const char *remote_version, int remote_is_server) {
    for (int i = 0; i < g_mod_count; i++) {
        const Mod *m = &g_mods[i];
        if (!m->loaded || strcmp(m->id, id)) continue;
        if (!strcmp(m->remote_versions, "*")) return 1;
        if (remote_is_server ? m->client_side_only : m->server_side_only) return 1;
        if (!remote_version) return 0;
        return m->remote_versions[0] ? version_in_range(m->remote_versions, remote_version) : !strcmp(m->version, remote_version);
    }
    return 1;
}

/* FMLNetworkHandler.checkModList over the Lua mods: NULL when the other side's list (n entries) is acceptable, else
 * FML's rejection, "Mod rejections [id: missing, id: 1.0 (wanted 2.0)]", written to why */
const char *mods_handshake_check(const ModHandshakeEntry *remote, int n, int remote_is_server, char *why, size_t cap) {
    size_t at = 0;
    int bad = 0;
    if (!why || !cap) return NULL;
    why[0] = 0;
    for (int i = 0; i < g_mod_count; i++) {
        const Mod *m = &g_mods[i];
        const char *rv = NULL;
        if (!m->loaded) continue;
        for (int k = 0; k < n; k++) if (!strcmp(remote[k].id, m->id)) rv = remote[k].version;
        if (mods_handshake_accepts(m->id, rv, remote_is_server)) continue;
        at += (size_t)snprintf(why + at, at < cap ? cap - at : 0, "%s%s: %s", bad ? ", " : "Mod rejections [", m->id,
                               rv ? rv : "missing");
        bad++;
    }
    if (!bad) return NULL;
    if (at < cap) snprintf(why + at, cap - at, "]");
    return why;
}
const char *mods_id_at(int i) { return (i >= 0 && i < g_mod_count) ? g_mods[i].id : NULL; }
const char *mods_version_at(int i) { return (i >= 0 && i < g_mod_count) ? g_mods[i].version : NULL; }
const char *mods_name_at(int i) { return (i >= 0 && i < g_mod_count) ? g_mods[i].name : ""; }
const char *mods_desc_at(int i) { return (i >= 0 && i < g_mod_count) ? g_mods[i].description : ""; }

/* GuiModList.Info's lines for a Lua mod: mod.json's "authors", "url", "credits" (field 0 / 1 / 2), never NULL */
const char *mods_info_at(int i, int field) {
    if (i < 0 || i >= g_mod_count) return "";
    return field == 0 ? g_mods[i].authors : field == 1 ? g_mods[i].url : field == 2 ? g_mods[i].credits : "";
}

static uint8_t *mod_read_file(const Mod *m, const char *name, size_t *len) {
    if (!name || !name[0] || strstr(name, "..")) return NULL;
    while (*name == '/') name++;                  /* mcmod.info's logoFile is often "/assets/..." */
    if (m->zip) return zip_read(m->zip, name, len);
    char p[1300];
    snprintf(p, sizeof p, "%s/%s", m->path, name);
    return file_read(p, len);
}

/* the logo of Lua mod i (mod.json "logoFile"), the PNG's bytes, or NULL */
uint8_t *mods_logo_at(int i, size_t *len) {
    if (i < 0 || i >= g_mod_count || !g_mods[i].logo[0]) return NULL;
    return mod_read_file(&g_mods[i], g_mods[i].logo, len);
}
int mods_off_count(void) { return g_off_count; }
const char *mods_off_at(int i, const char **name, const char **version) {
    if (i < 0 || i >= g_off_count) return NULL;
    if (name) *name = g_off[i].name;
    if (version) *version = g_off[i].version;
    return g_off[i].id;
}
static int mod_is_off(const char *id) {
    for (int i = 0; i < g_off_count; i++)
        if (!strcmp(g_off[i].id, id)) return 1;
    return 0;
}

/* java.util.Properties.load over one file (as FML reads config/fmlModState.properties, UTF-8): logical lines joined
 * at an odd number of trailing backslashes, '#' and '!' comments, the key ending at the first unescaped '=', ':' or
 * white space, the separator's white space and one '=' or ':' skipped, and the escapes \t \n \r \f \uXXXX (ASCII
 * only: mod ids are) and \x for any other x. Each pair goes to fn. */
static void properties_each(const char *text, size_t len, void (*fn)(const char *key, const char *value, void *ctx),
                            void *ctx) {
    char logical[2048];
    size_t i = 0;
    while (i < len) {
        size_t n = 0;
        int first = 1;
        /* one logical line: natural lines joined while the line ends in an odd number of backslashes */
        for (;;) {
            size_t s = i;
            while (i < len && text[i] != '\n' && text[i] != '\r') i++;
            size_t e = i;
            if (i < len && text[i] == '\r') i++;
            if (i < len && text[i] == '\n') i++;
            if (!first) while (s < e && (text[s] == ' ' || text[s] == '\t' || text[s] == '\f')) s++;
            size_t bs = 0;
            while (e - bs > s && text[e - 1 - bs] == '\\') bs++;
            int cont = bs % 2 == 1;
            if (cont) e--;
            for (size_t k = s; k < e && n + 1 < sizeof logical; k++) logical[n++] = text[k];
            first = 0;
            if (!cont || i >= len) break;
        }
        logical[n] = 0;
        size_t p = 0;
        while (p < n && (logical[p] == ' ' || logical[p] == '\t' || logical[p] == '\f')) p++;
        if (p >= n || logical[p] == '#' || logical[p] == '!') continue;
        char key[256], value[1024];
        char *outs[2] = {key, value};
        size_t caps[2] = {sizeof key, sizeof value};
        for (int part = 0; part < 2; part++) {
            size_t o = 0;
            while (p < n) {
                char c = logical[p];
                if (part == 0 && (c == '=' || c == ':' || c == ' ' || c == '\t' || c == '\f')) break;
                p++;
                if (c == '\\' && p < n) {
                    c = logical[p++];
                    if (c == 't') c = '\t';
                    else if (c == 'n') c = '\n';
                    else if (c == 'r') c = '\r';
                    else if (c == 'f') c = '\f';
                    else if (c == 'u' && p + 4 <= n) {
                        unsigned u = 0;
                        for (int k = 0; k < 4; k++) {
                            char h = logical[p + k];
                            u = u * 16 + (unsigned)(h >= 'a' ? h - 'a' + 10 : h >= 'A' ? h - 'A' + 10 : h - '0');
                        }
                        p += 4;
                        c = u < 128 ? (char)u : '?';
                    }
                }
                if (o + 1 < caps[part]) outs[part][o++] = c;
            }
            outs[part][o] = 0;
            if (part == 0) {   /* the separator: white space, at most one '=' or ':', white space */
                while (p < n && (logical[p] == ' ' || logical[p] == '\t' || logical[p] == '\f')) p++;
                if (p < n && (logical[p] == '=' || logical[p] == ':')) p++;
                while (p < n && (logical[p] == ' ' || logical[p] == '\t' || logical[p] == '\f')) p++;
            }
        }
        fn(key, value, ctx);
    }
}

/* The file's pairs as a Properties map: a key given twice keeps its last value. */
typedef struct { char key[64]; int enabled; } ModState;
typedef struct { ModState *v; int n, cap; } ModStates;
static void mod_state_collect(const char *key, const char *value, void *ctx) {
    ModStates *s = ctx;
    /* Boolean.parseBoolean: only "true", in any case, is true */
    int enabled = strlen(value) == 4 && (value[0] | 32) == 't' && (value[1] | 32) == 'r' && (value[2] | 32) == 'u' &&
                  (value[3] | 32) == 'e';
    for (int i = 0; i < s->n; i++)
        if (!strcmp(s->v[i].key, key)) { s->v[i].enabled = enabled; return; }
    if (strlen(key) >= sizeof s->v[0].key) return;   /* longer than any mod id can be */
    if (s->n == s->cap) {
        s->cap = s->cap ? s->cap * 2 : 16;
        s->v = xrealloc(s->v, sizeof *s->v * (size_t)s->cap);
    }
    snprintf(s->v[s->n].key, sizeof s->v[0].key, "%s", key);
    s->v[s->n++].enabled = enabled;
}

/* Loader.disableRequestedMods for one state: a name that is no mod is passed over; a mod switched off leaves g_mods
 * for g_off. */
static void mod_state_apply(const char *key, int enabled) {
    for (int i = 0; i < g_mod_count; i++) {
        Mod *m = &g_mods[i];
        if (strcmp(m->id, key)) continue;
        log_info("mods: setting mod %s to enabled state %s", key, enabled ? "true" : "false");
        if (enabled) return;
        log_info("mods: mod %s has been disabled through configuration", key);   /* LoadController.buildModList */
        if (g_off_count < MAX_MODS) {
            OffMod *o = &g_off[g_off_count++];
            snprintf(o->id, sizeof o->id, "%s", m->id);
            snprintf(o->name, sizeof o->name, "%s", m->name[0] ? m->name : m->id);
            snprintf(o->version, sizeof o->version, "%s", m->version);
        }
        if (m->zip) zip_close(m->zip);
        memmove(m, m + 1, sizeof *m * (size_t)(g_mod_count - i - 1));
        g_mod_count--;
        return;
    }
}

/* <game dir>/config/fmlModState.properties over the Lua mods found (Loader.disableRequestedMods). The fml.modStates
 * system property is a JVM's: the Forge layer reads it for the Forge mods. */
static void mods_apply_states(const char *game_dir) {
    char path[1100];
    size_t len = 0;
    snprintf(path, sizeof path, "%s/config/fmlModState.properties", game_dir);
    uint8_t *text = file_read(path, &len);
    if (!text) return;   /* no file: every mod as it is */
    ModStates s = {0};
    properties_each((const char *)text, len, mod_state_collect, &s);
    free(text);
    for (int i = 0; i < s.n; i++) mod_state_apply(s.v[i].key, s.v[i].enabled);
    free(s.v);
}

int mods_failed_count(void) { return g_failed_count; }
const char *mods_failed_at(int i, const char **reason) {
    if (i < 0 || i >= g_failed_count) return NULL;
    if (reason) *reason = g_failed[i].reason;
    return g_failed[i].id;
}

/* mods.h: the registrations an engine table refused for want of room (the first 64 kept for the screen) */
#define MAX_FULL_LINES 64
static char g_full_lines[MAX_FULL_LINES][192];
static int g_full_count;

void mods_registry_full(const char *kind, const char *mod, const char *name, const char *why) {
    if (g_full_count < MAX_FULL_LINES)
        snprintf(g_full_lines[g_full_count], sizeof g_full_lines[0], "%s %s:%s: %s", kind, mod ? mod : "?", name ? name : "?", why ? why : "");
    if (g_full_count < 8 || g_full_count % 500 == 0)
        log_warn("mods: %s %s:%s could not be registered: %s - the game will not open a world (see the screen after loading)",
                 kind, mod ? mod : "?", name ? name : "?", why ? why : "");
    g_full_count++;
}
int mods_registry_full_count(void) { return g_full_count; }
const char *mods_registry_full_line(int i) { return i >= 0 && i < g_full_count && i < MAX_FULL_LINES ? g_full_lines[i] : NULL; }

static void fail(const char *id, const char *fmt, ...) {
    va_list ap;
    if (g_failed_count >= MAX_MODS) return;
    snprintf(g_failed[g_failed_count].id, sizeof g_failed[0].id, "%s", id);
    va_start(ap, fmt);
    vsnprintf(g_failed[g_failed_count].reason, sizeof g_failed[0].reason, fmt, ap);
    va_end(ap);
    log_warn("mods: %s: %s", id, g_failed[g_failed_count].reason);
    g_failed_count++;
}

/* =========================================================================== 1. the mod list */

/* A mod id is what the rest of the game sees: a namespace, a path component and half a registry name, so it is
 * restricted to what all three can carry. Same rule as a ResourceLocation's namespace. */
static int valid_id(const char *s) {
    if (!s || !*s || strlen(s) >= 64) return 0;
    for (const char *p = s; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_')) return 0;
    return 1;
}

/* A Forge registry name's path: 1.12's ResourceLocation takes any characters, and mods use '.', '-' and '/'
 * (IndustrialCraft's "ic2:tile.water"); what the engine needs is a name that fits and has no ':' or space. */
static int valid_forge_name(const char *s) {
    if (!s || !*s || strlen(s) >= 64) return 0;
    for (const char *p = s; *p; p++)
        if (*p == ':' || *p == ' ' || (unsigned char)*p < 32) return 0;
    return 1;
}

static Mod *mod_by_id(const char *id) {
    for (int i = 0; i < g_mod_count; i++)
        if (!strcmp(g_mods[i].id, id)) return &g_mods[i];
    for (int i = 0; i < g_forge_source_count; i++)
        if (!strcmp(g_forge_sources[i].id, id)) return &g_forge_sources[i];
    return NULL;
}

/* A Lua mod may require a Forge mod - an addon naming "ic2" among its dependencies. The Forge layer finds its mods
 * only after the Lua ones have loaded, so what can be known here is whether a .jar in the directory declares that
 * mod id: in its mcmod.info, or, for a jar without one (IndustrialCraft Classic), in a class that carries @Mod and
 * has the id among its constants. A build without the layer loads no jar, so there it never does. */
#ifdef FORGE
static int bytes_find(const uint8_t *hay, size_t n, const uint8_t *needle, size_t k) {
    for (size_t i = 0; k && i + k <= n; i++)
        if (hay[i] == needle[0] && !memcmp(hay + i, needle, k)) return 1;
    return 0;
}

static int jar_declares(const char *path, const char *id) {
    Zip *z = zip_open(path);
    int found = 0;
    size_t len = 0, idn = strlen(id);
    if (!z) return 0;
    char *info = (char *)zip_read(z, "mcmod.info", &len);
    if (info) {
        char *t = xmalloc(len + 1);
        memcpy(t, info, len);
        t[len] = 0;
        JVal *j = json_parse(t);
        JVal *list = j && j->type == J_OBJ ? json_get(j, "modList") : j;
        for (int i = 0; list && list->type == J_ARR && i < list->count && !found; i++)
            found = list->items[i] && list->items[i]->type == J_OBJ && !strcmp(json_str(list->items[i], "modid", ""), id);
        json_free(j);
        free(t);
        free(info);
    }
    /* the class file constant pool's CONSTANT_Utf8 entry for the id: tag 1, a big-endian length, the bytes */
    uint8_t want[80];
    static const char MOD_DESC[] = "Lnet/minecraftforge/fml/common/Mod;";
    if (idn + 3 <= sizeof want) {
        want[0] = 1;
        want[1] = (uint8_t)(idn >> 8);
        want[2] = (uint8_t)idn;
        memcpy(want + 3, id, idn);
    }
    for (int i = 0; !found && idn + 3 <= sizeof want && i < z->count; i++) {
        const char *name = z->entries[i].name;
        size_t nl = name ? strlen(name) : 0;
        if (nl < 7 || strcmp(name + nl - 6, ".class")) continue;
        uint8_t *c = zip_read(z, name, &len);
        if (!c) continue;
        found = bytes_find(c, len, (const uint8_t *)MOD_DESC, sizeof MOD_DESC - 1) && bytes_find(c, len, want, idn + 3);
        free(c);
    }
    zip_close(z);
    return found;
}

static int forge_jar_mod(const char *id) {
    static struct { char id[64]; int found; } cache[32];
    static int cached;
    char path[512];
    for (int i = 0; i < cached; i++) if (!strcmp(cache[i].id, id)) return cache[i].found;
    int found = 0;
    for (int i = 0; i < g_jar_count && i < MAX_MOD_FILES && !found; i++) {
        snprintf(path, sizeof path, "%s/%s", g_mods_dir, g_jars[i]);
        found = jar_declares(path, id);
    }
    if (cached < 32) { snprintf(cache[cached].id, sizeof cache[0].id, "%s", id); cache[cached++].found = found; }
    return found;
}
#else
static int forge_jar_mod(const char *id) { (void)id; return 0; }
#endif

/* the manifest: mod.json at the root of the directory or the zip */
static int read_manifest(Mod *m, const char *display) {
    size_t len = 0;
    uint8_t *txt;
    if (m->zip) txt = zip_read(m->zip, "mod.json", &len);
    else {
        char p[1200];
        snprintf(p, sizeof p, "%s/mod.json", m->path);
        txt = file_read(p, &len);
    }
    if (!txt) { fail(display, "no mod.json"); return 0; }
    JVal *j = json_parse((const char *)txt);
    free(txt);
    if (!j || j->type != J_OBJ) { fail(display, "mod.json is not a JSON object"); json_free(j); return 0; }

    const char *id = json_str(j, "id", NULL);
    if (!valid_id(id)) {
        fail(display, "mod.json has no usable \"id\" (lower-case letters, digits and _ only)");
        json_free(j);
        return 0;
    }
    snprintf(m->id, sizeof m->id, "%s", id);
    snprintf(m->name, sizeof m->name, "%s", json_str(j, "name", id));
    snprintf(m->version, sizeof m->version, "%s", json_str(j, "version", "0.0.0"));
    snprintf(m->remote_versions, sizeof m->remote_versions, "%s", json_str(j, "acceptableRemoteVersions", ""));
    snprintf(m->description, sizeof m->description, "%s", json_str(j, "description", ""));
    /* the rest of what FML's mcmod.info gives the Mods screen */
    JVal *authors = json_get(j, "authors");
    if (!authors) authors = json_get(j, "authorList");
    if (authors && authors->type == J_ARR) {
        for (int i = 0; i < authors->count; i++) {
            JVal *a = authors->items[i];
            size_t at = strlen(m->authors);
            if (a && a->type == J_STR && a->str) snprintf(m->authors + at, sizeof m->authors - at, "%s%s", at ? ", " : "", a->str);
        }
    } else {
        snprintf(m->authors, sizeof m->authors, "%s", json_str(j, "authors", ""));
    }
    snprintf(m->url, sizeof m->url, "%s", json_str(j, "url", ""));
    snprintf(m->credits, sizeof m->credits, "%s", json_str(j, "credits", ""));
    snprintf(m->logo, sizeof m->logo, "%s", json_str(j, "logoFile", ""));
    snprintf(m->entry, sizeof m->entry, "%s", json_str(j, "entry", "init.lua"));
    if (strstr(m->entry, "..")) { fail(m->id, "\"entry\" may not contain .."); json_free(j); return 0; }
    snprintf(m->coremod, sizeof m->coremod, "%s", json_str(j, "coremod", ""));
    if (strstr(m->coremod, "..")) { fail(m->id, "\"coremod\" may not contain .."); json_free(j); return 0; }
    /* [luaent] @Mod(acceptableRemoteVersions, clientSideOnly, serverSideOnly); the snake_case spelling or, as read
     * above, @Mod's own (it used to be overwritten here by an absent snake_case key: "*" never let a vanilla peer in) */
    if (json_get(j, "acceptable_remote_versions"))
        snprintf(m->remote_versions, sizeof m->remote_versions, "%s", json_str(j, "acceptable_remote_versions", ""));
    m->client_side_only = json_bool(j, "client_side_only", 0);
    m->server_side_only = json_bool(j, "server_side_only", 0);

    JVal *deps = json_get(j, "dependencies");
    if (deps && deps->type == J_ARR) {
        for (int i = 0; i < deps->count && m->dep_count < MAX_DEPS; i++) {
            JVal *d = deps->items[i];
            if (!d || d->type != J_STR || !d->str) continue;
            /* "othermod" is required, "othermod?" is optional - the shortest spelling that covers both */
            const char *s = d->str;
            size_t n = strlen(s);
            int opt = n > 0 && s[n - 1] == '?';
            if (opt) n--;
            if (n == 0 || n >= 64) continue;
            memcpy(m->deps[m->dep_count], s, n);
            m->deps[m->dep_count][n] = 0;
            m->dep_optional[m->dep_count] = opt;
            m->dep_count++;
        }
    }
    json_free(j);
    return 1;
}

/* File.listFiles over <gamedir>/mods: a directory holding mod.json, or a .zip - and, so that the loader can say
 * something about them rather than ignoring them silently, the .jar files that belong to the Forge layer. */
typedef struct { char name[256]; int folder; int jar; } ModFile;

static int has_ext(const char *name, const char *ext) {
    size_t l = strlen(name), e = strlen(ext);
    return l > e && !strcmp(name + l - e, ext);
}

static int list_mod_files(const char *dir, ModFile *out, int max) {
    int n = 0;
#ifdef _WIN32
    char pattern[1300];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    snprintf(pattern, sizeof pattern, "%s\\*", dir);
    h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..") || n >= max) continue;
        int is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        int is_jar = !is_dir && has_ext(fd.cFileName, ".jar");
        if (!is_dir && !is_jar && !has_ext(fd.cFileName, ".zip")) continue;
        snprintf(out[n].name, sizeof out[n].name, "%s", fd.cFileName);
        out[n].jar = is_jar;
        out[n++].folder = is_dir;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(dir);
    struct dirent *e;
    if (!d) return 0;
    while ((e = readdir(d)) && n < max) {
        struct stat st;
        char full[1400];
        int is_dir, is_jar;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        snprintf(full, sizeof full, "%s/%s", dir, e->d_name);
        if (stat(full, &st) != 0) continue;
        is_dir = S_ISDIR(st.st_mode) != 0;
        is_jar = !is_dir && S_ISREG(st.st_mode) && has_ext(e->d_name, ".jar");
        if (!is_dir && !is_jar && !(S_ISREG(st.st_mode) && has_ext(e->d_name, ".zip"))) continue;
        snprintf(out[n].name, sizeof out[n].name, "%s", e->d_name);
        out[n].jar = is_jar;
        out[n++].folder = is_dir;
    }
    closedir(d);
#endif
    /* File.listFiles is directory order, which differs between machines; mods load in a fixed order or a bug
     * reproduces on one machine and not another. Sort by file name, then let the dependency sort move them. */
    for (int i = 1; i < n; i++) {
        ModFile t = out[i];
        int j = i - 1;
        while (j >= 0 && strcmp(out[j].name, t.name) > 0) { out[j + 1] = out[j]; j--; }
        out[j + 1] = t;
    }
    return n;
}

/* Dependency order. Two passes, both boring on purpose:
 *
 *   1. drop every mod whose required dependency is not installed, and repeat - dropping a mod orphans the mods
 *      that required IT, and a player who removed one file should be told about all of them at once.
 *   2. repeatedly take the first mod whose surviving dependencies are all placed. Stable, so two mods that do not
 *      depend on each other keep the file-name order and the load order is the same on every machine. Whatever is
 *      still unplaced when nothing moves is in a cycle, and is named as such.
 */
static void sort_by_deps(void) {
    Mod ordered[MAX_MODS];
    int state[MAX_MODS];                 /* 0 pending, 1 placed, -1 dropped */
    int placed = 0, changed = 1;
    memset(state, 0, sizeof state);

    while (changed) {
        changed = 0;
        for (int i = 0; i < g_mod_count; i++) {
            if (state[i]) continue;
            for (int d = 0; d < g_mods[i].dep_count; d++) {
                Mod *dep = mod_by_id(g_mods[i].deps[d]);
                if (g_mods[i].dep_optional[d]) continue;
                if (dep && state[dep - g_mods] != -1) continue;
                if (!dep && forge_jar_mod(g_mods[i].deps[d])) continue;     /* a Forge mod's, loaded after these */
                fail(g_mods[i].id, dep ? "requires \"%s\", which could not be loaded"
                                       : mod_is_off(g_mods[i].deps[d])
                                             ? "requires \"%s\", which config/fmlModState.properties disabled"
                                             : "requires \"%s\", which is not installed", g_mods[i].deps[d]);
                state[i] = -1;
                changed = 1;
                break;
            }
        }
    }

    changed = 1;
    while (changed) {
        changed = 0;
        for (int i = 0; i < g_mod_count; i++) {
            int ready = 1;
            if (state[i]) continue;
            for (int d = 0; d < g_mods[i].dep_count && ready; d++) {
                Mod *dep = mod_by_id(g_mods[i].deps[d]);
                if (dep && state[dep - g_mods] == 0) ready = 0;
            }
            if (!ready) continue;
            ordered[placed++] = g_mods[i];
            state[i] = 1;
            changed = 1;
        }
    }
    for (int i = 0; i < g_mod_count; i++) {
        if (state[i] == 0) fail(g_mods[i].id, "is in a dependency cycle and was not loaded");
        if (state[i] != 1 && g_mods[i].zip) zip_close(g_mods[i].zip);
    }
    memcpy(g_mods, ordered, sizeof(Mod) * (size_t)placed);
    g_mod_count = placed;
}

/* =========================================================================== 2. file access */

/* Reads a file out of a mod, whether it is a directory or a .zip. rel is always '/'-separated and relative to the
 * mod root; ".." is refused so a manifest cannot reach outside the mods directory. */
/* FMLClientHandler.addModAsResource: a mod jar whose pack.mcmeta says pack_format 2 - or that has none, for which
 * FMLFileResourcePack makes up one that says 2 - is wrapped in LegacyV2Adapter, which asks for a language as the
 * packs of 1.10 named it, "lang/en_US.lang" for "lang/en_us.lang" (assets.c pack_name_for does the same for a
 * resource pack). Avaritia ships only en_US.lang and no pack.mcmeta. */
static int forge_jar_legacy_v2(const Mod *m) {
    size_t n = 0;
    uint8_t *meta;
    const char *f;
    int format = 2;
    if (!m->zip) return 0;
    if (!(meta = zip_read(m->zip, "pack.mcmeta", &n))) return 1;
    meta = xrealloc(meta, n + 1);
    meta[n] = 0;
    if ((f = strstr((const char *)meta, "\"pack_format\"")) != NULL && (f = strchr(f, ':')) != NULL) format = atoi(f + 1);
    free(meta);
    return format == 2;
}

static uint8_t *mod_read(const Mod *m, const char *rel, size_t *len) {
    char p[1400];
    if (strstr(rel, "..")) return NULL;
    /* a Forge jar keeps a mod's resources under assets/<modid>/, where a Lua mod keeps them under assets/ */
    if (m->forge && !strncmp(rel, "assets/", 7)) {
        uint8_t *d;
        const char *us;
        size_t rl = strlen(rel);
        snprintf(p, sizeof p, "assets/%s/%s", m->id, rel + 7);
        d = m->zip ? zip_read(m->zip, p, len) : NULL;
        /* LegacyV2Adapter.fudgePath: lang/xx_yy.lang -> lang/xx_YY.lang (and never swg_de, as there) */
        if (!d && !strncmp(rel + 7, "lang/", 5) && rl > 17 && !strcmp(rel + rl - 5, ".lang") &&
            strcmp(rel + 7, "lang/swg_de.lang") && (us = strchr(rel + 12, '_')) != NULL && forge_jar_legacy_v2(m)) {
            size_t at = strlen(p) - strlen(us);
            for (size_t i = at + 1; p[i] && p[i] != '.'; i++) p[i] = (char)toupper((unsigned char)p[i]);
            d = zip_read(m->zip, p, len);
        }
        return d;
    }
    if (m->zip) return zip_read(m->zip, rel, len);
    snprintf(p, sizeof p, "%s/%s", m->path, rel);
    return file_read(p, len);
}

/* =========================================================================== 3. the asset layer */

/* Each definition is allocated on its own and stays where it is (a Block's data points at its def), and the tables of
 * them grow as the mods queue more: a fixed table sized for the biggest mod set would be megabytes for every game. */
static ModBlockDef **g_block_defs;
static int g_block_def_count, g_block_def_cap;
static ModItemDef **g_item_defs;
static int g_item_def_count, g_item_def_cap;
static ModEntityDef **g_entity_defs;
static int g_entity_def_count, g_entity_def_cap;
static ModDimensionDef **g_dim_defs;
static int g_dim_def_count, g_dim_def_cap;

/* room for one more pointer in a table of them, and a copy of def for it */
static void *def_table_room(void *table, int count, int *cap, size_t ptr_size) {
    if (count < *cap) return table;
    *cap = *cap ? *cap * 2 : 256;
    return xrealloc(table, ptr_size * (size_t)*cap);
}
static void *def_copy(const void *def, size_t size) {
    void *d = xmalloc(size);
    memcpy(d, def, size);
    return d;
}

/* What the queues look things up by, so that a mod set of thousands is not a scan of thousands per lookup: every
 * queued "mod:name" (blocks and items share Forge's namespace check here), a Forge block's def by the id it wants,
 * an item's def by its engine id, and a mod entity's def by its legacy id. */
static StrMap g_def_names;                /* "b mod:name" / "i mod:name" -> def + 1 (never NULL) */
static int g_block_def_by_want[4096];     /* want_id -> def index + 1 */
static int *g_item_def_by_id;             /* engine item id -> def index + 1 (ITEM_ID_LIMIT entries) */
static int *g_entity_def_by_legacy;       /* legacy id - MOD_ENTITY_ID_FIRST -> def index + 1 */
static int g_entity_def_by_legacy_cap;

static void def_name_key(char *out, size_t n, char kind, const char *mod, const char *name) {
    snprintf(out, n, "%c %s:%s", kind, mod, name);
}
/* [luagui] as many screens as the mods register (Forge has no cap): each definition with its one inventory, allocated
 * once and never moved, so mods_gui_at's pointers stay good */
typedef struct ModGuiSlot { ModGuiDef def; ItemStack items[54]; } ModGuiSlot;
static ModGuiSlot **g_gui_defs;
static int g_gui_def_count, g_gui_def_cap;

static const ModBlockDef *block_def(const char *mod, const char *name) {
    char key[160];
    def_name_key(key, sizeof key, 'b', mod, name);
    return (const ModBlockDef *)strmap_get(&g_def_names, key);
}
static const ModItemDef *item_def(const char *mod, const char *name) {
    char key[160];
    def_name_key(key, sizeof key, 'i', mod, name);
    return (const ModItemDef *)strmap_get(&g_def_names, key);
}
/* the mod item def with that engine id, or NULL */
static ModItemDef *item_def_by_id(int item_id) {
    if (!g_item_def_by_id || item_id < 0 || item_id >= ITEM_ID_LIMIT || !g_item_def_by_id[item_id]) return NULL;
    return g_item_defs[g_item_def_by_id[item_id] - 1];
}

static uint8_t *dup_text(const char *s, size_t *len) {
    size_t n = strlen(s);
    uint8_t *d = xmalloc(n + 1);
    memcpy(d, s, n + 1);
    if (len) *len = n;
    return d;
}

/* The rewrite. The engine asks for vanilla-shaped paths, and a mod's resources live under its own directory, so
 * one rule connects them: in "a/b/<modid>/c.png", the segment that names a loaded mod is the hand-off point, and
 * the rest is looked up in that mod as "a/b/c.png" under its assets/. Vanilla has no path with a mod id in it, so
 * this can only ever fire for a mod's own resources - and assets.c asks this loader last in any case.
 *
 * Sets *m and writes the mod-relative name. Returns 0 when no segment names a mod. More than one segment may name
 * one: Advent of Ascension's "aoa3:ic2/items/dust/x" is "textures/ic2/aoa3/items/dust/x.png", and "ic2" is
 * IndustrialCraft's id too; skip passes over that many candidates, so the caller can try the next when the first
 * mod has no such file. */
static int split_mod_path(const char *path, const Mod **m, char *out, size_t out_len, int skip) {
    const char *p = path;
    char pre[512];
    size_t pre_len = 0;
    while (*p) {
        const char *slash = strchr(p, '/');
        size_t seg = slash ? (size_t)(slash - p) : strlen(p);
        char id[64];
        if (seg < sizeof id) {
            Mod *cand;
            memcpy(id, p, seg);
            id[seg] = 0;
            cand = mod_by_id(id);
            if (cand && slash && skip-- <= 0) {
                snprintf(out, out_len, "assets/%.*s%s", (int)pre_len, pre, slash + 1);
                *m = cand;
                return 1;
            }
        }
        if (!slash) break;
        if (pre_len + seg + 1 < sizeof pre) {
            memcpy(pre + pre_len, p, seg);
            pre_len += seg;
            pre[pre_len++] = '/';
            pre[pre_len] = 0;
        }
        p = slash + 1;
    }
    return 0;
}

/* The texture variant_textures gives a state ("cond:texture;..."; cond "k=v[,k=v]", every pair true), or NULL */
static const char *variant_texture(const ModBlockDef *d, BState s, char *out, size_t cap) {
    const char *p = d->variant_textures;
    char variant[256];
    block_property_string(s, NULL, variant, sizeof variant);
    while (*p) {
        const char *semi = strchr(p, ';'), *colon = strchr(p, ':');
        size_t n = semi ? (size_t)(semi - p) : strlen(p);
        if (colon && colon < p + n) {
            char cond[256];
            size_t cn = (size_t)(colon - p);
            int all = 1;
            if (cn >= sizeof cond) cn = sizeof cond - 1;
            memcpy(cond, p, cn);
            cond[cn] = 0;
            for (char *tok = strtok(cond, ","); tok; tok = strtok(NULL, ",")) {
                /* "k=v" is in the variant as a whole item: at its start or after a comma, then a comma or the end */
                size_t tl = strlen(tok);
                const char *hit = variant;
                int found = 0;
                while ((hit = strstr(hit, tok)) != NULL) {
                    if ((hit == variant || hit[-1] == ',') && (hit[tl] == 0 || hit[tl] == ',')) { found = 1; break; }
                    hit += tl;
                }
                if (!found) { all = 0; break; }
            }
            if (all) {
                size_t tn = n - cn - 1;
                if (tn >= cap) tn = cap - 1;
                memcpy(out, colon + 1, tn);
                out[tn] = 0;
                return out;
            }
        }
        p += n;
        if (*p == ';') p++;
    }
    return NULL;
}

/* A block with properties and no blockstate file of its own: every variant, each with the block's model (or the
 * per-variant one variant_textures names), turned the way vanilla's orientable blocks are for a "facing" */
static uint8_t *generated_variants(const Mod *m, const ModBlockDef *d, const Block *b, size_t *len) {
    Buf out = {0};
    buf_push(&out, "{\"variants\":{", 13);
    for (int i = 0; i < b->state_count; i++) {
        BState s = BS_MAKE(b->id, i);
        char variant[256], tex[96], entry[640], rot[32] = "";
        const char *vt = variant_texture(d, s, tex, sizeof tex);
        const Property *facing = NULL;
        block_property_string(s, NULL, variant, sizeof variant);
        for (int k = 0; k < b->prop_count; k++) if (!strcmp(b->props[k]->name, "facing")) facing = b->props[k];
        if (facing) {
            const char *f = bs_value_name(s, facing);
            if (!strcmp(f, "east")) snprintf(rot, sizeof rot, ",\"y\":90");
            else if (!strcmp(f, "south")) snprintf(rot, sizeof rot, ",\"y\":180");
            else if (!strcmp(f, "west")) snprintf(rot, sizeof rot, ",\"y\":270");
            else if (!strcmp(f, "up")) snprintf(rot, sizeof rot, ",\"x\":270");
            else if (!strcmp(f, "down")) snprintf(rot, sizeof rot, ",\"x\":90");
        }
        if (vt) snprintf(entry, sizeof entry, "%s\"%s\":{\"model\":\"%s/%s__%s\"%s}", i ? "," : "", variant, m->id, d->name, vt, rot);
        else snprintf(entry, sizeof entry, "%s\"%s\":{\"model\":\"%s/%s\"%s}", i ? "," : "", variant, m->id, d->name, rot);
        buf_push(&out, entry, strlen(entry));
    }
    buf_push(&out, "}}", 3);
    if (len) *len = out.len - 1;
    return out.data;
}

/* The JSON a mod does not have to write. A block that says only "texture = copper_block" still needs a
 * blockstate, a block model and an item model, and vanilla's own block/cube_all and item/generated parents do all
 * the real work - so these three files are generated rather than demanded of every mod. A mod that ships the file
 * itself wins: mod_read is tried first. */
static uint8_t *generated_json(const Mod *m, const char *path_in, size_t *len) {
    char buf[512], path[256];
    const char *name;
    size_t pl = strlen(path_in);
    if (pl < 6 || pl >= sizeof path || strcmp(path_in + pl - 5, ".json")) return NULL;
    memcpy(path, path_in, pl - 5);
    path[pl - 5] = 0;
    if (!strncmp(path, "blockstates/", 12)) {
        const ModBlockDef *d;
        name = path + 12;
        if (!(d = block_def(m->id, name))) return NULL;
        if (d->java > 0) return NULL;   /* a Forge block's models come from its Java side (ModelBakeEvent) */
        if (d->props[0] && d->id >= 0 && BLOCKS[d->id]) return generated_variants(m, d, BLOCKS[d->id], len);
        snprintf(buf, sizeof buf, "{\"variants\":{\"normal\":{\"model\":\"%s/%s\"}}}", m->id, d->name);
        return dup_text(buf, len);
    }
    if (!strncmp(path, "models/block/", 13)) {
        const ModBlockDef *d;
        const char *tex, *sep;
        char base[64];
        name = path + 13;
        /* "<block>__<texture>": one of a block's per-variant models (generated_variants) */
        if ((sep = strstr(name, "__")) != NULL && (size_t)(sep - name) < sizeof base) {
            memcpy(base, name, (size_t)(sep - name));
            base[sep - name] = 0;
            if (!(d = block_def(m->id, base))) return NULL;
            tex = sep + 2;
        } else {
            if (!(d = block_def(m->id, name))) return NULL;
            tex = d->texture;
        }
        if (d->java > 0) return NULL;
        snprintf(buf, sizeof buf, "{\"parent\":\"block/cube_all\",\"textures\":{\"all\":\"blocks/%s/%s\"}}",
                 m->id, tex);
        return dup_text(buf, len);
    }
    if (!strncmp(path, "models/item/", 12)) {
        const ModItemDef *it;
        const ModBlockDef *d;
        name = path + 12;
        if ((d = block_def(m->id, name)) != NULL) {
            if (d->java > 0) return NULL;
            /* the item form of a mod block: vanilla renders an ItemBlock with the block's own model */
            snprintf(buf, sizeof buf, "{\"parent\":\"block/%s/%s\"}", m->id, d->name);
            return dup_text(buf, len);
        }
        if (!(it = item_def(m->id, name)) || it->java > 0) return NULL;
        snprintf(buf, sizeof buf, "{\"parent\":\"item/generated\",\"textures\":{\"layer0\":\"items/%s/%s\"}}",
                 m->id, it->texture);
        return dup_text(buf, len);
    }
    return NULL;
}

uint8_t *(*g_mods_pack_read_hook)(const char *ns, const char *path, size_t *len);
int g_mods_pack_count;
static uint8_t *pack_read(const char *ns, const char *path, size_t *len) {
    return g_mods_pack_count > 0 && g_mods_pack_read_hook ? g_mods_pack_read_hook(ns, path, len) : NULL;
}

static uint8_t *mod_asset_load(void *ctx, const char *ns, const char *path, size_t *len) {
    const Mod *m = NULL;
    char rel[1400];
    uint8_t *d;
    (void)ctx;
    if (!g_active) return NULL;

    /* lang files are a merge, not a lookup: every mod's is concatenated so assets_load_all sees them all. This is
     * the one place a mod can overwrite a vanilla string, which is deliberate - Forge mods retranslate vanilla
     * keys - and a resource pack still wins over both, because assets_load_all visits the packs after this. */
    if (!strncmp(path, "lang/", 5) && (!ns || !strcmp(ns, "minecraft"))) {
        Buf b = {0};
        for (int i = 0; i < g_mod_count; i++) {
            size_t n = 0;
            char p[256];
            uint8_t *t;
            snprintf(p, sizeof p, "assets/%s", path);
            if (!(t = mod_read(&g_mods[i], p, &n))) continue;
            buf_push(&b, t, n);
            buf_push(&b, "\n", 1);
            free(t);
        }
        for (int i = 0; i < g_forge_source_count; i++) {
            size_t n = 0;
            char p[256];
            uint8_t *t;
            snprintf(p, sizeof p, "assets/%s", path);
            if (!(t = mod_read(&g_forge_sources[i], p, &n))) continue;
            buf_push(&b, t, n);
            buf_push(&b, "\n", 1);
            free(t);
        }
        {
            size_t n = 0;
            uint8_t *t = pack_read("*", path, &n);
            if (t) { buf_push(&b, t, n); buf_push(&b, "\n", 1); free(t); }
        }
        if (!b.len) { buf_free(&b); return NULL; }
        buf_push(&b, "", 1);
        if (len) *len = b.len - 1;
        return b.data;
    }

    /* a mod's own namespace, for code that asks for it directly */
    if (ns && *ns && strcmp(ns, "minecraft") && (m = mod_by_id(ns)) != NULL) {
        snprintf(rel, sizeof rel, "assets/%s", path);
        if ((d = pack_read(ns, path, len)) != NULL) return d;
        if ((d = mod_read(m, rel, len)) != NULL) return d;
        return generated_json(m, path, len);
    }
    if (!ns || !strcmp(ns, "minecraft")) {
        if (!split_mod_path(path, &m, rel, sizeof rel, 0)) return NULL;
        if ((d = pack_read(m->id, rel + 7, len)) != NULL) return d;
        if ((d = mod_read(m, rel, len)) != NULL) return d;
        /* a later segment that names a mod too, whose file it is */
        for (int k = 1; k < 8; k++) {
            const Mod *m2;
            char rel2[1100];
            if (!split_mod_path(path, &m2, rel2, sizeof rel2, k)) break;
            if ((d = pack_read(m2->id, rel2 + 7, len)) != NULL) return d;
            if ((d = mod_read(m2, rel2, len)) != NULL) return d;
        }
        return generated_json(m, rel + 7 /* skip "assets/" */, len);
    }
    /* [luasys] Forge's own domain without the Forge layer: the Lua API's universal bucket (forge:bucketfilled) has
     * Forge's item model, models/item/bucket.json - forge:items/bucket_base, the vanilla empty bucket's image */
    if (ns && !strcmp(ns, "forge") && !strcmp(path, "models/item/bucketfilled.json")) {
        const ModItemDef *ub = item_def("forge", "bucketfilled");
        if ((d = pack_read(ns, path, len)) != NULL) return d;
        if (ub && ub->java <= 0) {
            static const char J[] = "{\"parent\":\"item/generated\",\"textures\":{\"layer0\":\"minecraft:items/bucket_empty\"}}";
            return dup_text(J, len);
        }
        return NULL;
    }
    /* a domain no mod has: only a pack can */
    return pack_read(ns, path, len);
}

/* assets_list's mod half. The atlas stitcher finds item textures by listing models/item/, so a mod item whose
 * model is generated has to appear in that listing or its texture never reaches the atlas and the item renders
 * with the missing-texture checkerboard. */
/* luareg: a Lua mod's files under assets/<dir>, recursively, as paths in its namespace ("advancements/x.json") */
typedef struct { char dir[1400]; size_t root; AssetVisitor fn; void *fn_ctx; int depth; } LuaListCtx;
static void lua_list_dir(void *ctx, const char *name, int is_dir) {
    LuaListCtx *c = ctx;
    char full[1400];
    snprintf(full, sizeof full, "%s/%s", c->dir, name);
    if (!is_dir) { if (strlen(full) > c->root) c->fn(c->fn_ctx, full + c->root); return; }
    if (c->depth >= 16) return;
    LuaListCtx sub = *c;
    snprintf(sub.dir, sizeof sub.dir, "%s", full);
    sub.depth++;
    dir_list(sub.dir, lua_list_dir, &sub);
}
static void list_lua_mod(const Mod *m, const char *dir_prefix, AssetVisitor fn, void *fn_ctx) {
    char pre[300];
    size_t pl;
    snprintf(pre, sizeof pre, "assets/%s", dir_prefix ? dir_prefix : "");
    pl = strlen(pre);
    if (m->zip) {
        for (int k = 0; k < m->zip->count; k++) {
            const char *n = m->zip->entries[k].name;
            size_t nl = n ? strlen(n) : 0;
            if (nl > pl && !strncmp(n, pre, pl) && n[nl - 1] != '/') fn(fn_ctx, n + 7);
        }
        return;
    }
    while (pl > 0 && pre[pl - 1] == '/') pre[--pl] = 0;
    LuaListCtx c;
    memset(&c, 0, sizeof c);
    snprintf(c.dir, sizeof c.dir, "%s/%s", m->path, pre);
    c.root = strlen(m->path) + strlen("/assets/");
    c.fn = fn;
    c.fn_ctx = fn_ctx;
    dir_list(c.dir, lua_list_dir, &c);
}

static void mod_asset_list(void *ctx, const char *ns, const char *dir_prefix, AssetVisitor fn, void *fn_ctx) {
    char rel[256];
    (void)ctx;
    /* a Lua mod's own namespace: its assets/ (luareg: its advancements, ForgeHooks.loadAdvancements' place) */
    if (ns && *ns && strcmp(ns, "minecraft") && g_active) {
        const Mod *lm = mod_by_id(ns);
        if (lm && !lm->forge) { list_lua_mod(lm, dir_prefix, fn, fn_ctx); return; }
    }
    /* a Forge mod's own namespace: what its jar has under assets/<modid>/ (its advancements, its functions) */
    if (ns && *ns && strcmp(ns, "minecraft")) {
        for (int i = 0; i < g_forge_source_count; i++) {
            const Mod *m = &g_forge_sources[i];
            char pre[300];
            size_t base, pl;
            if (strcmp(m->id, ns) || !m->zip) continue;
            base = (size_t)snprintf(pre, sizeof pre, "assets/%s/", ns);
            snprintf(pre + base, sizeof pre - base, "%s", dir_prefix ? dir_prefix : "");
            pl = strlen(pre);
            for (int k = 0; k < m->zip->count; k++) {
                const char *n = m->zip->entries[k].name;
                size_t nl = n ? strlen(n) : 0;
                if (nl > pl && !strncmp(n, pre, pl) && n[nl - 1] != '/') fn(fn_ctx, n + base);
            }
        }
        return;
    }
    if (!g_active || (ns && *ns && strcmp(ns, "minecraft"))) return;
    if (strncmp(dir_prefix, "models/item/", 12) && strcmp(dir_prefix, "models/item")) return;
    for (int i = 0; i < g_item_def_count; i++) {
        snprintf(rel, sizeof rel, "models/item/%s/%s.json", g_item_defs[i]->mod, g_item_defs[i]->name);
        fn(fn_ctx, rel);
    }
    for (int i = 0; i < g_block_def_count; i++) {
        snprintf(rel, sizeof rel, "models/item/%s/%s.json", g_block_defs[i]->mod, g_block_defs[i]->name);
        fn(fn_ctx, rel);
    }
}

/* =========================================================================== 4. the registries */

static const struct { const char *name; const Material *m; } MATERIALS[] = {
    {"rock", &MAT_ROCK}, {"ground", &MAT_GROUND}, {"wood", &MAT_WOOD}, {"iron", &MAT_IRON},
    {"glass", &MAT_GLASS}, {"cloth", &MAT_CLOTH}, {"sand", &MAT_SAND}, {"plants", &MAT_PLANTS},
    {"clay", &MAT_CLAY}, {"ice", &MAT_ICE},
    /* the rest of vanilla's materials, which a Forge block names exactly (slopcraft.forge.Registrar.materialName) */
    {"air", &MAT_AIR}, {"grass", &MAT_GRASS}, {"anvil", &MAT_ANVIL}, {"water", &MAT_WATER}, {"lava", &MAT_LAVA},
    {"leaves", &MAT_LEAVES}, {"vine", &MAT_VINE}, {"sponge", &MAT_SPONGE}, {"fire", &MAT_FIRE},
    {"circuits", &MAT_CIRCUITS}, {"carpet", &MAT_CARPET}, {"redstone_light", &MAT_REDSTONE_LIGHT}, {"tnt", &MAT_TNT},
    {"coral", &MAT_CORAL}, {"packed_ice", &MAT_PACKED_ICE}, {"snow", &MAT_SNOW}, {"crafted_snow", &MAT_CRAFTED_SNOW},
    {"cactus", &MAT_CACTUS}, {"gourd", &MAT_GOURD}, {"dragon_egg", &MAT_DRAGON_EGG}, {"portal", &MAT_PORTAL},
    {"cake", &MAT_CAKE}, {"web", &MAT_WEB}, {"piston", &MAT_PISTON}, {"barrier", &MAT_BARRIER},
    {"structure_void", &MAT_STRUCTURE_VOID},
};
static const char *const SOUND_NAMES[SOUND_COUNT] = {
    "wood", "ground", "plant", "stone", "metal", "glass", "cloth", "sand", "snow", "ladder", "anvil", "slime"
};

/* A Forge mod's own Material ("~<identity>:" and its properties, slopcraft.forge.Registrar.materialName): a material
 * of its own here too, since vanilla's checks compare a Material's identity, with the mod's properties. */
#define MAX_MOD_MATERIALS 256
static Material g_mod_materials[MAX_MOD_MATERIALS];
static char g_mod_material_names[MAX_MOD_MATERIALS][48];
static int g_mod_material_count;
#define N_MATERIALS ((int)(sizeof MATERIALS / sizeof MATERIALS[0]))

static const Material *material_at(int index) {
    if (index >= 0 && index < N_MATERIALS) return MATERIALS[index].m;
    if (index >= N_MATERIALS && index < N_MATERIALS + g_mod_material_count) return &g_mod_materials[index - N_MATERIALS];
    return &MAT_ROCK;
}

int mods_material_index(const char *name) {
    for (size_t i = 0; i < sizeof MATERIALS / sizeof MATERIALS[0]; i++)
        if (!strcmp(MATERIALS[i].name, name)) return (int)i;
    if (name[0] == '~') {
        const char *c = strchr(name, ':');
        for (int i = 0; i < g_mod_material_count; i++) if (!strcmp(g_mod_material_names[i], name)) return N_MATERIALS + i;
        if (!c || strlen(c + 1) < 10 || g_mod_material_count == MAX_MOD_MATERIALS) return -1;
        Material *m = &g_mod_materials[g_mod_material_count];
        snprintf(g_mod_material_names[g_mod_material_count], sizeof g_mod_material_names[0], "%s", name);
        const char *f = c + 1;
        m->name = g_mod_material_names[g_mod_material_count];
        m->liquid = f[0] == '1'; m->solid = f[1] == '1'; m->blocks_light = f[2] == '1'; m->blocks_movement = f[3] == '1';
        m->translucent = f[4] == '1'; m->requires_tool = f[5] == '1'; m->replaceable = f[6] == '1'; m->opaque = f[7] == '1';
        m->push_reaction = (uint8_t)(f[8] - '0'); m->flammable = f[9] == '1';
        return N_MATERIALS + g_mod_material_count++;
    }
    return -1;
}
int mods_sound_index(const char *name) {
    for (int i = 0; i < SOUND_COUNT; i++)
        if (!strcmp(SOUND_NAMES[i], name)) return i;
    return -1;
}
const char *mods_material_name(int index) {
    if (index >= N_MATERIALS && index < N_MATERIALS + g_mod_material_count) return g_mod_material_names[index - N_MATERIALS];
    return index >= 0 && index < (int)(sizeof MATERIALS / sizeof MATERIALS[0]) ? MATERIALS[index].name : "rock";
}
const char *mods_sound_name(int index) { return index >= 0 && index < SOUND_COUNT ? SOUND_NAMES[index] : "stone"; }

/* ---- the creative menu ----
 * See the long note in mods.h. A tab is declared once (explicitly by sc.creative.tab, or implicitly the first
 * time one of a mod's items asks for "its own tab") and items name it by id; both the declaration and the
 * naming happen while the mod loads, so an unknown tab is a load-time error with a line number rather than an
 * item that quietly goes missing. The item ids are not known until mods_register_items has run, which is why
 * g_creative is built there and not here. */

/* vanilla's CreativeTabs, in vanilla's order. Indices 4 (hotbar) and 11 (inventory) hold no items and are not
 * in this table, so they can never be named. gui_inventory.c's TAB_LABELS is the same list including those two. */
static const struct { const char *name; int index; } VANILLA_TABS[] = {
    {"buildingBlocks", 0}, {"decorations", 1}, {"redstone", 2}, {"transportation", 3}, {"misc", 6},
    {"food", 7}, {"tools", 8}, {"combat", 9}, {"brewing", 10},
};

int mods_creative_vanilla_tab(const char *name) {
    for (size_t i = 0; i < sizeof VANILLA_TABS / sizeof VANILLA_TABS[0]; i++)
        if (!strcmp(VANILLA_TABS[i].name, name)) return VANILLA_TABS[i].index;
    return -1;
}

#define MAX_MOD_TABS 256

typedef struct { char id[64], label[128], icon[96]; } ModTabDef;
static ModTabDef g_tab_defs[MAX_MOD_TABS];
static int g_tab_def_count;

static ModCreativeItem *g_creative_items;
static int g_creative_cap;
/* the items whose creative entries are their subtypes (mods_creative_subtypes) */
typedef struct { int item_id, count; int *damage; Nbt **tag; } Subtypes;
static Subtypes *g_subtypes;
static int g_subtype_count, g_subtype_cap;
static ModCreativeTab g_creative_tabs[MAX_MOD_TABS];
static ModCreative g_creative;
static void build_creative(void);

static int mod_tab_find(const char *id) {
    for (int i = 0; i < g_tab_def_count; i++)
        if (!strcmp(g_tab_defs[i].id, id)) return i;
    return -1;
}

int mods_creative_tab_declare(const char *mod, const char *id, const char *label, const char *icon, const char **err) {
    ModTabDef *t;
    if (!valid_id(id)) { *err = "a creative tab id must be lower-case letters, digits and _"; return 0; }
    if (mods_creative_vanilla_tab(id) >= 0 || !strcmp(id, "none") || !strcmp(id, "hotbar") || !strcmp(id, "inventory")) {
        *err = "that creative tab id is one of vanilla's";
        return 0;
    }
    if (mod_tab_find(id) >= 0) { *err = "a creative tab with that id already exists"; return 0; }
    if (g_tab_def_count >= MAX_MOD_TABS) { *err = "too many creative tabs"; return 0; }
    t = &g_tab_defs[g_tab_def_count++];
    memset(t, 0, sizeof *t);
    snprintf(t->id, sizeof t->id, "%s", id);
    snprintf(t->label, sizeof t->label, "%s", label && label[0] ? label : id);
    snprintf(t->icon, sizeof t->icon, "%s", icon ? icon : "");
    (void)mod;
    return 1;
}

/* The tab a queued definition ends up on: MOD_TAB_NONE, a vanilla index, or MOD_TAB_FIRST + n. An empty name is
 * "the mod's own tab", and declares it on first use with the mod's manifest name as its label. */
static int resolve_tab(const char *mod, const char *name, const char **err) {
    const Mod *m;
    int n;
    if (!strcmp(name, "none")) return MOD_TAB_NONE;
    if (name[0]) {
        int v = mods_creative_vanilla_tab(name);
        if (v >= 0) return v;
        n = mod_tab_find(name);
        if (n >= 0) return MOD_TAB_FIRST + n;
        *err = "unknown creative tab: one of buildingBlocks, decorations, redstone, transportation, misc, food, "
               "tools, combat, brewing, \"none\", or a tab already declared with sc.creative.tab";
        return -2;
    }
    n = mod_tab_find(mod);
    if (n < 0) {
        m = mod_by_id(mod);
        if (!mods_creative_tab_declare(mod, mod, m && m->name[0] ? m->name : mod, "", err)) return -2;
        n = mod_tab_find(mod);
    }
    return MOD_TAB_FIRST + n;
}

static int name_taken(const char *mod, const char *name) {
    return block_def(mod, name) || item_def(mod, name);
}

/* the creative tab each queued definition resolved to, in the same order: see resolve_tab */
static int *g_block_tab;
static int *g_block_item_done;   /* its item form exists: registration runs more than once */
static int *g_item_tab;

int mods_queue_block(const ModBlockDef *def, const char **err) {
    int tab;
    char key[160];
    if (g_block_def_count >= MAX_MOD_BLOCKS) { *err = "too many mod blocks (4096 block ids in all)"; mods_registry_full("block", def->mod, def->name, *err); return 0; }
    if (def->java > 0 ? !valid_forge_name(def->name) : !valid_id(def->name)) { *err = "block name must be lower-case letters, digits and _"; return 0; }
    if (name_taken(def->mod, def->name)) { *err = "a block or item of that name is already registered"; return 0; }
    /* [luaent] a chunk stores a block's metadata, 16 values: a block with more states says which metadata each is
     * (getMetaFromState / getStateFromMeta) and works the rest out from the world (getActualState) */
    if (def->props[0] && !def->state_meta && mods_props_check(def->props, def->default_props, err) > 16) {
        *err = "more than 16 states: every state is a metadata value unless the block says which properties are "
               "not stored (actual) or how its states map to metadata (to_meta / from_meta)";
        return 0;
    }
    tab = resolve_tab(def->mod, def->tab, err);
    if (tab == -2) return 0;
    if (g_block_def_count >= g_block_def_cap) {
        int cap = g_block_def_cap;
        g_block_defs = def_table_room(g_block_defs, g_block_def_count, &g_block_def_cap, sizeof *g_block_defs);
        g_block_tab = xrealloc(g_block_tab, sizeof *g_block_tab * (size_t)g_block_def_cap);
        g_block_item_done = xrealloc(g_block_item_done, sizeof *g_block_item_done * (size_t)g_block_def_cap);
        for (int i = cap; i < g_block_def_cap; i++) g_block_item_done[i] = 0;
    }
    g_block_defs[g_block_def_count] = def_copy(def, sizeof *def);
    g_block_defs[g_block_def_count]->id = -1;
    g_block_tab[g_block_def_count] = tab;
    def_name_key(key, sizeof key, 'b', def->mod, def->name);
    strmap_put(&g_def_names, key, g_block_defs[g_block_def_count]);
    if (def->want_id > 0 && def->want_id < 4096) g_block_def_by_want[def->want_id] = g_block_def_count + 1;
    g_block_def_count++;
    return 1;
}

/* The id a queued block will have, by its full name ("mod:name"): a Forge block asks for the id Forge gave it,
 * and its ItemBlock is queued in the same pass, before either is registered. -1 when no queued block has the name
 * or it has no id of its own yet. */
int mods_queued_block_id(const char *full) {
    char key[160];
    snprintf(key, sizeof key, "b %s", full);
    const ModBlockDef *d = strmap_get(&g_def_names, key);
    return !d ? -1 : d->id >= 0 ? d->id : d->want_id > 0 ? d->want_id : -1;
}

int mods_queue_item(const ModItemDef *def, const char **err) {
    int tab;
    char key[160];
    if (g_item_def_count >= MAX_MOD_ITEMS) { *err = "too many mod items"; mods_registry_full("item", def->mod, def->name, *err); return 0; }
    if (def->java > 0 ? !valid_forge_name(def->name) : !valid_id(def->name)) { *err = "item name must be lower-case letters, digits and _"; return 0; }
    /* A Forge item may have a block's name, as it may in Forge: the two registries are separate there (an ItemBlock
     * has its block's name; Twilight Forest's trophy item is not an ItemBlock but shares the trophy block's name).
     * Only another item of the same name is a clash for it. */
    if (def->java > 0) {
        if (item_def(def->mod, def->name)) { *err = "an item of that name is already registered"; return 0; }
    } else if (name_taken(def->mod, def->name)) { *err = "a block or item of that name is already registered"; return 0; }
    tab = resolve_tab(def->mod, def->tab, err);
    if (tab == -2) return 0;
    if (g_item_def_count >= g_item_def_cap) {
        g_item_defs = def_table_room(g_item_defs, g_item_def_count, &g_item_def_cap, sizeof *g_item_defs);
        g_item_tab = xrealloc(g_item_tab, sizeof *g_item_tab * (size_t)g_item_def_cap);
    }
    g_item_defs[g_item_def_count] = def_copy(def, sizeof *def);
    g_item_defs[g_item_def_count]->id = -1;
    g_item_tab[g_item_def_count] = tab;
    def_name_key(key, sizeof key, 'i', def->mod, def->name);
    strmap_put(&g_def_names, key, g_item_defs[g_item_def_count]);
    g_item_def_count++;
    return 1;
}

/* ---- entities, dimensions and screens ----
 * The three registries added after blocks and items. They queue here during loading exactly as those two do; what
 * differs is when they are drained. Blocks and items wait for blocks_init and item_init, because those tables are
 * built once at start-up. The entity table is filled lazily by entity_types_init, so mods_register_entities runs
 * from mods_init itself; dimensions and screens are read where they are used and need no draining pass at all. */

int mods_category_index(const char *name) {
    static const char *const NAMES[] = { "monster", "creature", "ambient", "water", "misc" };
    if (!name) return -1;
    for (int i = 0; i < (int)(sizeof NAMES / sizeof NAMES[0]); i++) if (!strcmp(NAMES[i], name)) return i;
    return -1;
}

int mods_queue_entity(const ModEntityDef *def, const char **err) {
    if (g_entity_def_count >= MAX_MOD_ENTITIES) { *err = "too many mod entities"; mods_registry_full("entity", def->mod, def->name, *err); return 0; }
    if (def->java > 0 ? !valid_forge_name(def->name) : !valid_id(def->name)) { *err = "entity name must be lower-case letters, digits and _"; return 0; }
    /* EntityList is its own namespace: a mob may share a name with one of the mod's blocks, as it may in Forge */
    for (int i = 0; i < g_entity_def_count; i++)
        if (!strcmp(g_entity_defs[i]->mod, def->mod) && !strcmp(g_entity_defs[i]->name, def->name)) {
            *err = "an entity of that name is already registered"; return 0;
        }
    /* a Forge entity with no vanilla ancestor the engine runs is its Java's alone (ETF_JAVA) */
    if (!(def->java > 0 && !def->base[0]) && !(def->own_vt && !def->base[0]) && !entity_type_by_name(def->base)) { *err = "base is not an entity type"; return 0; }
    if (def->model[0] && !entity_type_by_name(def->model)) { *err = "model is not an entity type"; return 0; }
    g_entity_defs = def_table_room(g_entity_defs, g_entity_def_count, &g_entity_def_cap, sizeof *g_entity_defs);
    g_entity_defs[g_entity_def_count] = def_copy(def, sizeof *def);
    g_entity_defs[g_entity_def_count]->legacy_id = -1;
    g_entity_def_count++;
    return 1;
}

/* [luaevents] the lowest number from MOD_DIM_ID_FIRST that no dimension has */
static int dim_next_free(void) {
    int next = MOD_DIM_ID_FIRST;
    for (int again = 1; again;) {
        again = 0;
        for (int i = 0; i < g_dim_def_count; i++) if (g_dim_defs[i]->id == next) { next++; again = 1; }
    }
    return next;
}

int mods_queue_dimension(ModDimensionDef *def, const char **err) {
    if (def->java > 0 ? !valid_forge_name(def->name) : !valid_id(def->name)) { *err = "dimension name must be lower-case letters, digits and _"; return 0; }
    /* 0 is "give me one", not "the overworld": a mod that wants a particular id says so, and one that does
     * not care leaves the field out and reads the id back from the call. -1 and 1 are refused outright. */
    if (def->id == -1 || def->id == 1) { *err = "dimensions -1 and 1 are the nether and the end"; return 0; }
    int moved = -1;
    for (int i = 0; i < g_dim_def_count; i++) {
        if (!strcmp(g_dim_defs[i]->mod, def->mod) && !strcmp(g_dim_defs[i]->name, def->name)) { *err = "a dimension of that name is already registered"; return 0; }
        /* [luaevents] DimensionManager.registerDimension refuses a number that is registered - but a Lua dimension
         * that asked for none was given one as getNextFreeDimId would, and it is the one that moves aside: the mod
         * that asked for this number by name gets it (the Lua mod finds its own by name, sc.dimensions.id) */
        if (def->id && g_dim_defs[i]->id == def->id) {
            if (!g_dim_defs[i]->auto_id) { *err = "another mod dimension already has that id"; return 0; }
            moved = i;
        }
    }
    g_dim_defs = def_table_room(g_dim_defs, g_dim_def_count, &g_dim_def_cap, sizeof *g_dim_defs);
    g_dim_defs[g_dim_def_count] = def_copy(def, sizeof *def);
    g_dim_defs[g_dim_def_count]->auto_id = !def->id && def->java <= 0;
    if (!g_dim_defs[g_dim_def_count]->id) g_dim_defs[g_dim_def_count]->id = dim_next_free();
    if (moved >= 0) {
        g_dim_def_count++;                     /* the new one counts as taken while the other one looks */
        g_dim_defs[moved]->id = 0;
        g_dim_defs[moved]->id = dim_next_free();
        g_dim_def_count--;
        log_info("mods: dimension %d is %s:%s's now; %s:%s, which had been given it, is dimension %d", def->id, def->mod,
                 def->name, g_dim_defs[moved]->mod, g_dim_defs[moved]->name, g_dim_defs[moved]->id);
    }
    def->id = g_dim_defs[g_dim_def_count]->id;   /* the caller asked for one; tell it which it got */
    g_dim_def_count++;
    return 1;
}

int mods_queue_gui(const ModGuiDef *def, const char **err) {
    if (!valid_id(def->name)) { *err = "screen name must be lower-case letters, digits and _"; return 0; }
    if (def->rows < 1 || def->rows > 6) { *err = "a screen has between 1 and 6 rows"; return 0; }
    for (int i = 0; i < g_gui_def_count; i++)
        if (!strcmp(g_gui_defs[i]->def.mod, def->mod) && !strcmp(g_gui_defs[i]->def.name, def->name)) { *err = "a screen of that name is already registered"; return 0; }
    g_gui_defs = def_table_room(g_gui_defs, g_gui_def_count, &g_gui_def_cap, sizeof *g_gui_defs);
    g_gui_defs[g_gui_def_count] = xcalloc(1, sizeof **g_gui_defs);
    g_gui_defs[g_gui_def_count]->def = *def;
    g_gui_defs[g_gui_def_count]->def.index = g_gui_def_count;
    g_gui_def_count++;
    return 1;
}

int mods_dimension_count(void) { return g_dim_def_count; }
const ModDimensionDef *mods_dimension_at(int i) { return i >= 0 && i < g_dim_def_count ? g_dim_defs[i] : NULL; }
const ModDimensionDef *mods_dimension_by_id(int id) {
    for (int i = 0; i < g_dim_def_count; i++) if (g_dim_defs[i]->id == id) return g_dim_defs[i];
    return NULL;
}
int mods_gui_count(void) { return g_gui_def_count; }
const ModGuiDef *mods_gui_at(int i) { return i >= 0 && i < g_gui_def_count ? &g_gui_defs[i]->def : NULL; }
const ModGuiDef *mods_gui_find(const char *mod, const char *name) {
    for (int i = 0; i < g_gui_def_count; i++)
        if (!strcmp(g_gui_defs[i]->def.mod, mod) && !strcmp(g_gui_defs[i]->def.name, name)) return &g_gui_defs[i]->def;
    return NULL;
}

/* The definition behind a live entity, or NULL for a vanilla one. The legacy id is the key because it is what the
 * type carries, what the save holds and what goes over the wire. */
const ModEntityDef *mods_entity_def_by_id(int legacy_id) {
    if (legacy_id < MOD_ENTITY_ID_FIRST) return NULL;
    int k = legacy_id - MOD_ENTITY_ID_FIRST;
    if (k < g_entity_def_by_legacy_cap && g_entity_def_by_legacy[k]) return g_entity_defs[g_entity_def_by_legacy[k] - 1];
    return NULL;
}

/* The two hooks gui_containers.c reaches this file through, and the one this file reaches the client through.
 * The last is a pointer rather than a call for the reason the others are: mods.o must not drag the whole client
 * into test_mods, which links the mod loader and little else. game.c assigns it at start-up. */
int (*g_mods_open_gui_impl)(int index);

static const ModGuiDef *mod_gui_lookup(int index, ItemStack **storage) {
    if (index < 0 || index >= g_gui_def_count) return NULL;
    if (storage) *storage = g_gui_defs[index]->items;
    return &g_gui_defs[index]->def;
}

static void mod_gui_click(int index) {
    if (index < 0 || index >= g_gui_def_count) return;
    modlua_gui_click(g_gui_defs[index]->def.mod, g_gui_defs[index]->def.name);
}

/* world.c's view of a mod dimension's provider: hasSkyLight, isSurfaceWorld, getFogColor; -1 for no such dimension */
static int mod_dimension_info(int dim, int what) {
    const ModDimensionDef *d = mods_dimension_by_id(dim);
    if (!d) return -1;
    switch (what) {
    case WORLD_DIM_HAS_SKY: return d->has_sky != 0;
    case WORLD_DIM_SURFACE: return d->surface != 0;
    case WORLD_DIM_CELESTIAL: return d->celestial_fixed ? (int)(d->celestial * 1000000.0f) : -1;
    case WORLD_DIM_RESPAWN: return d->respawn_here != 0;      /* WorldProvider.canRespawnHere */
    case WORLD_DIM_MOON: return d->moon_fixed ? d->moon_phase : -1;   /* [luaevents] getMoonPhase */
    default: return d->fog_color;
    }
}

void mods_dimension_set_moon(int dim, int phase) {
    for (int i = 0; i < g_dim_def_count; i++)
        if (g_dim_defs[i]->id == dim) { g_dim_defs[i]->moon_fixed = phase >= 0; g_dim_defs[i]->moon_phase = phase & 7; }
}

int mods_dimension_id_of(const char *full) {
    const char *colon = full ? strchr(full, ':') : NULL;
    if (!colon) return MOD_DIM_NONE;
    for (int i = 0; i < g_dim_def_count; i++)
        if (!strncmp(g_dim_defs[i]->mod, full, (size_t)(colon - full)) && !g_dim_defs[i]->mod[colon - full] &&
            !strcmp(g_dim_defs[i]->name, colon + 1)) return g_dim_defs[i]->id;
    return MOD_DIM_NONE;
}

/* [luaevents] level.dat Forge.DimensionData: Forge's UsedIDs (DimensionManager.saveDimensionDataMap) and the Lua mods'
 * dimensions by name, {K: "mod:name", V: number} (which Forge ignores) */
#define DIMDATA_LUA "SlopCraftLuaDimensions"

/* [luasys] level.dat's Forge compound to the Lua fluid registry as the world opens (ForgeModContainer.readData ->
 * FluidRegistry.loadFluidDefaults: NULL for a world without one) and as it is written (getDataForWriting ->
 * writeDefaultFluidList) - mod_lua_fluid.c */
void (*g_mods_forge_data_load_hook)(const Nbt *forge);
void (*g_mods_forge_data_save_hook)(Nbt *forge);

void mods_dimensions_world_open(const Nbt *root) {
    const Nbt *forge = root ? nbt_get(root, "Forge") : NULL;
    if (g_mods_forge_data_load_hook) g_mods_forge_data_load_hook(forge && forge->type == TAG_COMPOUND ? forge : NULL);
    const Nbt *dd = forge ? nbt_get(forge, "DimensionData") : NULL;
    const Nbt *list = dd ? nbt_get(dd, DIMDATA_LUA) : NULL;
    if (!list || list->type != TAG_LIST || !g_dim_def_count) return;
    int *want = xcalloc((size_t)g_dim_def_count, sizeof *want);   /* (no limit on the dimensions any more) */
    for (int i = 0; i < g_dim_def_count; i++) {
        char full[160];
        want[i] = 0;
        if (!g_dim_defs[i]->auto_id) continue;
        snprintf(full, sizeof full, "%s:%s", g_dim_defs[i]->mod, g_dim_defs[i]->name);
        for (int k = 0; k < list->count; k++) {
            const char *n = nbt_string(list->children[k], "K", NULL);
            int v = (int)nbt_int(list->children[k], "V", 0);
            if (n && !strcmp(n, full) && v >= MOD_DIM_ID_FIRST) want[i] = v;
        }
    }
    /* a number the world gave one is that one's, unless a dimension that asked for its own number has it now */
    for (int i = 0; i < g_dim_def_count; i++) {
        if (!want[i]) continue;
        for (int j = 0; j < g_dim_def_count && want[i]; j++) if (!g_dim_defs[j]->auto_id && g_dim_defs[j]->id == want[i]) want[i] = 0;
        for (int j = 0; j < i && want[i]; j++) if (want[j] == want[i]) want[i] = 0;
    }
    int changed = 0;
    for (int i = 0; i < g_dim_def_count; i++) {
        if (!g_dim_defs[i]->auto_id) continue;
        int to = want[i];
        if (!to) {
            /* not in the world yet: its number stays unless the world gave that one to another */
            to = g_dim_defs[i]->id;
            for (int j = 0; j < g_dim_def_count; j++) if (want[j] == to && j != i) to = 0;
        }
        if (to != g_dim_defs[i]->id) { g_dim_defs[i]->id = -1000000 - i; changed = 1; }
        want[i] = to;
    }
    for (int i = 0; i < g_dim_def_count; i++) {
        if (!g_dim_defs[i]->auto_id || g_dim_defs[i]->id > -1000000) continue;
        if (want[i]) g_dim_defs[i]->id = want[i];
    }
    for (int i = 0; i < g_dim_def_count; i++)
        if (g_dim_defs[i]->auto_id && g_dim_defs[i]->id <= -1000000) g_dim_defs[i]->id = dim_next_free();
    if (changed)
        for (int i = 0; i < g_dim_def_count; i++)
            if (g_dim_defs[i]->auto_id) log_info("mods: in this world %s:%s is dimension %d", g_dim_defs[i]->mod, g_dim_defs[i]->name, g_dim_defs[i]->id);
    free(want);
}

#define nbt_drop nbt_remove

static void dimensions_world_save(Nbt *root) {
    if (!g_active || !root) return;
    Nbt *forge = nbt_get(root, "Forge");
    if (!forge || forge->type != TAG_COMPOUND) { nbt_drop(root, "Forge"); forge = nbt_add(root, nbt_new(TAG_COMPOUND, "Forge")); }
    if (g_mods_forge_data_save_hook) g_mods_forge_data_save_hook(forge);   /* [luasys] DefaultFluidList */
    Nbt *dd = nbt_get(forge, "DimensionData");
    if (!dd || dd->type != TAG_COMPOUND) { nbt_drop(forge, "DimensionData"); dd = nbt_add(forge, nbt_new(TAG_COMPOUND, "DimensionData")); }
    /* UsedIDs: every number >= 0 a dimension is registered at, the overworld's and the end's included */
    nbt_drop(dd, "UsedIDs");
    Nbt *used = nbt_add(dd, nbt_new(TAG_INT_ARRAY, "UsedIDs"));
    used->ints = xmalloc(sizeof(int32_t) * (size_t)(g_dim_def_count + 2));
    used->count = 0;
    used->ints[used->count++] = 0;
    used->ints[used->count++] = 1;
    for (int i = 0; i < g_dim_def_count; i++) if (g_dim_defs[i]->id >= 2) used->ints[used->count++] = g_dim_defs[i]->id;
    nbt_drop(dd, DIMDATA_LUA);
    Nbt *list = nbt_add(dd, nbt_new(TAG_LIST, DIMDATA_LUA));
    list->list_type = TAG_COMPOUND;
    for (int i = 0; i < g_dim_def_count; i++) {
        char full[160];
        if (g_dim_defs[i]->java > 0) continue;
        snprintf(full, sizeof full, "%s:%s", g_dim_defs[i]->mod, g_dim_defs[i]->name);
        Nbt *e = nbt_add(list, nbt_new(TAG_COMPOUND, NULL));
        nbt_set_string(e, "K", full);
        nbt_set_int(e, TAG_INT, "V", g_dim_defs[i]->id);
    }
}

void mods_dimension_set_celestial(int dim, float angle) {
    for (int i = 0; i < g_dim_def_count; i++)
        if (g_dim_defs[i]->id == dim) { g_dim_defs[i]->celestial_fixed = angle >= 0.0f; g_dim_defs[i]->celestial = angle; }
}

/* sound.c's view of IResourceManager.getResourceDomains: every loaded mod's own namespace, the Lua mods' and the
 * Forge mods' jars (a mod's sounds.json is in it) */
static int mod_asset_domains(const char **out, int max) {
    int n = 0;
    if (!g_active) return 0;
    for (int i = 0; i < g_mod_count && n < max; i++) if (g_mods[i].loaded) out[n++] = g_mods[i].id;
    for (int i = 0; i < g_forge_source_count && n < max; i++) out[n++] = g_forge_sources[i].id;
    return n;
}

/* the registration order of a mod dimension, which is the server world slot it gets above the vanilla three */
static int mod_dim_slot(int dim) {
    for (int i = 0; i < g_dim_def_count; i++) if (g_dim_defs[i]->id == dim) return i;
    return -1;
}

static int mod_entity_count(void) { return g_entity_def_count; }
static const ModEntityDef *mod_entity_at(int i) { return i >= 0 && i < g_entity_def_count ? g_entity_defs[i] : NULL; }

int mods_open_gui(int index) {
    if (index < 0 || index >= g_gui_def_count || !g_mods_open_gui_impl) return 0;
    return g_mods_open_gui_impl(index);
}

/* sc.player.change_dimension. The travel itself is the engine's (dimension.c), which is also what decides
 * whether a dimension can be opened at all; this only checks that the mod named one that exists. */
int (*g_mods_change_dimension_impl)(int dim);

int mods_change_dimension(int dim, const char **err) {
    if (dim != -1 && dim != 0 && dim != 1 && !mods_dimension_by_id(dim)) { *err = "no dimension with that id is registered"; return 0; }
    if (!g_mods_change_dimension_impl) { *err = "there is no world open to travel from"; return 0; }
    if (!g_mods_change_dimension_impl(dim)) { *err = "the dimension could not be opened"; return 0; }
    return 1;
}

const ModEntityDef *mods_entity_def_by_java(int handle) {
    for (int i = 0; i < g_entity_def_count; i++) if (handle > 0 && g_entity_defs[i]->java == handle) return g_entity_defs[i];
    return NULL;
}

void mods_entity_set_tracking(const char *mod, const char *name, int range, int freq, int velocity) {
    for (int i = 0; i < g_entity_def_count; i++) {
        ModEntityDef *d = g_entity_defs[i];
        if (strcmp(d->mod, mod) || strcmp(d->name, name)) continue;
        d->track_range = range;
        d->track_freq = freq;
        d->track_velocity = velocity;
    }
}

void mods_entity_set_java_render(const char *mod, const char *name, int on) {
    for (int i = 0; i < g_entity_def_count; i++) {
        ModEntityDef *d = g_entity_defs[i];
        if (!strcmp(d->mod, mod) && !strcmp(d->name, name)) d->java_render = on;
    }
}

void mods_entity_set_overrides(const char *mod, const char *name, int mask) {
    for (int i = 0; i < g_entity_def_count; i++) {
        ModEntityDef *d = g_entity_defs[i];
        if (!strcmp(d->mod, mod) && !strcmp(d->name, name)) d->overrides = mask;
    }
}

void (*g_forge_sim_type_hook)(const EntityType *t, const ModEntityDef *d);

void mods_entity_set_sim(const char *mod, const char *name, int flags) {
    for (int i = 0; i < g_entity_def_count; i++) {
        ModEntityDef *d = g_entity_defs[i];
        if (!strcmp(d->mod, mod) && !strcmp(d->name, name)) { d->sim = flags & 0xFFFF; d->parts = (flags >> 16) & 0xFF; }
    }
}

/* a sim's flags as the engine's type has them: what its Java class is, over what its vanilla base was */
static int sim_type_flags(int flags, int sim) {
    flags = (flags & ~ETF_SCRIPTED) | ETF_SIM;
    if (sim & SIM_F_MONSTER) flags |= ETF_MONSTER;
    if (sim & SIM_F_BOSS) flags |= ETF_BOSS;
    if (sim & SIM_F_FIRE) flags |= ETF_IMMUNE_FIRE; else flags &= ~ETF_IMMUNE_FIRE;
    return flags;
}

void mods_entity_set_lua_flags(const char *mod, const char *name, int collidable, int pushable, int solid) {
    for (int i = 0; i < g_entity_def_count; i++) {
        ModEntityDef *d = g_entity_defs[i];
        if (strcmp(d->mod, mod) || strcmp(d->name, name)) continue;
        d->lua_flags = (collidable >= 0 ? 1 : 0) | (pushable >= 0 ? 2 : 0) | (solid >= 0 ? 4 : 0);
        d->collidable = collidable > 0;
        d->pushable = pushable > 0;
        d->solid = solid > 0;
    }
}

void mods_entity_set_flags(const char *mod, const char *name, int collidable, int pushable, int solid) {
    for (int i = 0; i < g_entity_def_count; i++) {
        ModEntityDef *d = g_entity_defs[i];
        if (strcmp(d->mod, mod) || strcmp(d->name, name)) continue;
        d->collidable = collidable;
        d->pushable = pushable;
        d->solid = solid;
    }
}

/* the vt of an entity of a mod's own kind: what its class answers (Registrar reads it from an instance) - whether
 * the crosshair can pick it (a boat to ride), whether it is pushed, whether it is solid for others */
static int java_collidable(const Entity *e) {
    const ModEntityDef *d = e->type ? mods_entity_def_by_id(e->type->legacy_id) : NULL;
    return d && d->collidable && !e->isDead;
}
static int java_pushable(const Entity *e) {
    const ModEntityDef *d = e->type ? mods_entity_def_by_id(e->type->legacy_id) : NULL;
    return d && d->pushable;
}
static int java_solid_box(Entity *e, AABB *out) {
    const ModEntityDef *d = e->type ? mods_entity_def_by_id(e->type->legacy_id) : NULL;
    if (!d || !d->solid) return 0;
    *out = e->bb;
    return 1;
}
static const EntityVT JAVA_VT = {
    .can_be_collided_with = java_collidable,
    .can_be_pushed = java_pushable,
    .solid_box = java_solid_box,
};

/* [luaevents] a Lua type that gave collidable / pushable / solid: its base's table with those three as the type says
 * (each the base's own where it gave none) */
static const EntityVT *lua_base_vt(const EntityType *base, const ModEntityDef *d) {
    if (!d->lua_flags || !base || !base->vt) return NULL;
    EntityVT *vt = xmalloc(sizeof *vt);
    *vt = *base->vt;
    if (d->lua_flags & 1) vt->can_be_collided_with = java_collidable;
    if (d->lua_flags & 2) vt->can_be_pushed = java_pushable;
    if (d->lua_flags & 4) vt->solid_box = java_solid_box;
    return vt;
}

/* entity.h g_mods_entity_base_hook: the vanilla type a mod type was made from */
static const char *mods_entity_base(const EntityType *t) {
    const ModEntityDef *d = t ? mods_entity_def_by_id(t->legacy_id) : NULL;
    if (!d || !d->base[0]) return NULL;
    return !strncmp(d->base, "minecraft:", 10) ? d->base + 10 : d->base;
}

/* [luaevents] updateFallState and add/removeTrackingPlayer of a mod type: the Forge layer's for a Forge type, the
 * Lua type's on_fall / on_tracking for a Lua one */
int  (*g_mods_forge_entity_fall)(struct Entity *e, double dy, int on_ground, float *fall);
void (*g_mods_forge_track_changed)(struct Entity *e, struct Entity *player, int added);
extern void (*g_sv_track_changed_hook)(Entity *e, Entity *player, int added);   /* server_track.c */

static int mod_entity_fall(Entity *e, double dy, int on_ground, float *fall) {
    const ModEntityDef *d = e && e->type ? mods_entity_def_by_id(e->type->legacy_id) : NULL;
    if (!d) return 0;
    if (d->java > 0) return g_mods_forge_entity_fall ? g_mods_forge_entity_fall(e, dy, on_ground, fall) : 0;
    return d->lua_behaviour ? modlua_entity_fall(d->mod, d->name, e, dy, on_ground, fall) : 0;
}

static void mod_track_changed(Entity *e, Entity *player, int added) {
    const ModEntityDef *d = e && e->type ? mods_entity_def_by_id(e->type->legacy_id) : NULL;
    if (!d) return;
    if (d->own_track) { d->own_track(e, player, added); return; }   /* [bodies] */
    if (d->java > 0) { if (g_mods_forge_track_changed) g_mods_forge_track_changed(e, player, added); return; }
    if (d->lua_behaviour) modlua_entity_tracking(d->mod, d->name, e, player, added);
}

/* entity.h g_mods_entity_tracking_hook: a mod type's EntityRegistry numbers (an ETF_JAVA type's, or a Lua type's
 * tracking = {...}): EntityTracker.track asks EntityRegistry.tryTrackingEntity before its own chain */
static int mods_entity_tracking(const EntityType *t, int *range, int *freq, int *velocity) {
    const ModEntityDef *d = t ? mods_entity_def_by_id(t->legacy_id) : NULL;
    if (!d || d->track_range <= 0) return 0;
    *range = d->track_range;
    *freq = d->track_freq > 0 ? d->track_freq : 1;
    *velocity = d->track_velocity;
    return 1;
}

/* mods_entity_def_by_id's index: def i has that legacy id */
static void entity_def_index(int i, int legacy_id) {
    int k = legacy_id - MOD_ENTITY_ID_FIRST;
    if (k < 0) return;
    if (k >= g_entity_def_by_legacy_cap) {
        int cap = g_entity_def_by_legacy_cap ? g_entity_def_by_legacy_cap : 256;
        while (cap <= k) cap *= 2;
        g_entity_def_by_legacy = xrealloc(g_entity_def_by_legacy, sizeof *g_entity_def_by_legacy * (size_t)cap);
        memset(g_entity_def_by_legacy + g_entity_def_by_legacy_cap, 0, sizeof *g_entity_def_by_legacy * (size_t)(cap - g_entity_def_by_legacy_cap));
        g_entity_def_by_legacy_cap = cap;
    }
    g_entity_def_by_legacy[k] = i + 1;
}

void mods_register_entities(void) {
    int next = MOD_ENTITY_ID_FIRST;
    if (!g_active) return;
    /* this runs again for the Forge layer's late registrations: carry on from the ids the first pass gave out */
    for (int i = 0; i < g_entity_def_count; i++) if (g_entity_defs[i]->legacy_id >= next) next = g_entity_defs[i]->legacy_id + 1;
    for (int i = 0; i < g_entity_def_count; i++) {
        ModEntityDef *d = g_entity_defs[i];
        const EntityType *base = entity_type_by_name(d->base), *added;
        EntityType t;
        char full[160], old[160];
        if (d->legacy_id >= 0) continue;
        snprintf(full, sizeof full, "%s:%s", d->mod, d->name);
        if (d->old_name[0]) snprintf(old, sizeof old, "%s", d->old_name);
        else snprintf(old, sizeof old, "%s.%s", d->mod, d->name);
        if (!base && d->own_vt && !d->base[0]) {
            /* [bodies] a type of the front end's own making (a Lua body): its table, its data, its flags */
            memset(&t, 0, sizeof t);
            t.legacy_id = next;
            t.name = xstrdup(full);
            t.old_name = xstrdup(old);
            t.width = d->width > 0.0f ? d->width : 1.0f;
            t.height = d->height > 0.0f ? d->height : 1.0f;
            t.category = CAT_MISC;
            t.kind = ENT_MISC;
            t.flags = d->own_flags;
            t.egg_primary = d->egg_primary;
            t.egg_secondary = d->egg_secondary;
            t.vt = d->own_vt;
            t.data_size = d->own_data_size;
            added = entity_type_register_mod(&t, NULL);
            if (!added) { fail(d->mod, "entity \"%s\" could not be registered (table full or name taken)", d->name); continue; }
            d->legacy_id = next++;
            entity_def_index(i, d->legacy_id);
            continue;
        }
        if (!base && d->java > 0 && !d->base[0]) {
            /* an entity of the mod's own kind: no vanilla behaviour, the Java class ticks, saves and draws it */
            memset(&t, 0, sizeof t);
            t.legacy_id = next;
            t.name = xstrdup(full);
            t.old_name = xstrdup(old);
            t.width = d->width > 0.0f ? d->width : 0.5f;
            t.height = d->height > 0.0f ? d->height : 0.5f;
            t.category = CAT_MISC;
            t.kind = ENT_MISC;
            t.flags = ETF_SCRIPTED | ETF_JAVA;
            if (d->sim) t.flags = sim_type_flags(t.flags, d->sim);
            t.vt = &JAVA_VT;
            added = entity_type_register_mod(&t, NULL);
            if (!added) { fail(d->mod, "entity \"%s\" could not be registered (table full or name taken)", d->name); continue; }
            d->legacy_id = next++;
            entity_def_index(i, d->legacy_id);
            if (d->sim && g_forge_sim_type_hook) g_forge_sim_type_hook(added, d);
            continue;
        }
        if (!base) { fail(d->mod, "entity \"%s\": unknown base type \"%s\"", d->name, d->base); continue; }
        t = *base;
        t.legacy_id = next;
        t.name = xstrdup(full);
        t.old_name = xstrdup(old);         /* the translation key is entity.<old name>.name */
        t.width = d->width > 0.0f ? d->width : base->width;
        t.height = d->height > 0.0f ? d->height : base->height;
        t.category = d->category;
        t.flags = d->flags ? d->flags : base->flags;
        t.egg_primary = d->egg_primary;
        t.egg_secondary = d->egg_secondary;
        t.loot_table = NULL;               /* a mod mob drops what its Lua on_death gives it, not the base's loot */
        t.vt = lua_base_vt(base, d);       /* NULL: entity_type_register_mod takes the base's resolved table */
        if (d->java > 0 || d->lua_behaviour) t.flags |= ETF_SCRIPTED;   /* its Java onLivingUpdate (or Lua on_tick)
                                                                          * runs after the base's tick */
        if (d->loot_table[0]) t.loot_table = xstrdup(d->loot_table);
        if (d->sim) t.flags = sim_type_flags(t.flags, d->sim);   /* ... or its Java is its whole simulation */
        added = entity_type_register_mod(&t, base);
        if (!added) { fail(d->mod, "entity \"%s\" could not be registered (table full or name taken)", d->name); continue; }
        d->legacy_id = next++;
        entity_def_index(i, d->legacy_id);
        if (d->sim && g_forge_sim_type_hook) g_forge_sim_type_hook(added, d);
    }
}

/* entity_create's tail, for a mod type only: the base's constructor has just registered the base's attributes, so
 * this is EntityLivingBase.applyEntityAttributes followed by the subclass's own setBaseValue calls - which is
 * where a Forge mob that extends EntityZombie puts its health and speed too. */
/* A Forge entity's attributes are whatever its applyEntityAttributes set (forge_bridge.c asks the Java class once
 * per type); its per-tick overrides run through g_mods_entity_tick_hook, which forge_bridge.c also sets. */
void (*g_forge_entity_created_hook)(int handle, struct Entity *e);
void (*g_forge_entity_tick_hook)(struct Entity *e);
int (*g_forge_entity_interact_hook)(struct Entity *e, struct Entity *player, int hand);
int (*g_forge_entity_attack_from_hook)(struct Entity *e, const struct DamageSource *s, float amount, int *result);

/* entity.h's g_mods_entity_tick/interact/attack_from hooks: the subclass's override, which is the Forge mod's Java
 * for a Forge type and the Lua mod's function for a Lua one. Only ETF_SCRIPTED types get here. */
static void mod_entity_tick(struct Entity *e) {
    const ModEntityDef *d = e && e->type ? mods_entity_def_by_id(e->type->legacy_id) : NULL;
    if (!d) return;
    if (d->java > 0) { if (g_forge_entity_tick_hook) g_forge_entity_tick_hook(e); return; }
    if (d->lua_behaviour && e->world && !e->world->is_remote) modlua_entity_tick(d->mod, d->name, e);
}

static int mod_entity_interact(struct Entity *e, struct Entity *player, int hand) {
    const ModEntityDef *d = e && e->type ? mods_entity_def_by_id(e->type->legacy_id) : NULL;
    if (!d) return 0;
    if (d->java > 0) return g_forge_entity_interact_hook ? g_forge_entity_interact_hook(e, player, hand) : 0;
    return d->lua_behaviour && e->world && !e->world->is_remote ? modlua_entity_interact(d->mod, d->name, e, player, hand) : 0;
}

static int mod_entity_attack_from(struct Entity *e, const struct DamageSource *s, float amount, int *result) {
    const ModEntityDef *d = e && e->type ? mods_entity_def_by_id(e->type->legacy_id) : NULL;
    if (!d) return 0;
    if (d->java > 0) return g_forge_entity_attack_from_hook ? g_forge_entity_attack_from_hook(e, s, amount, result) : 0;
    return d->lua_behaviour && e->world && !e->world->is_remote ? modlua_entity_hurt(d->mod, d->name, e, s, amount, result) : 0;
}

static void mod_entity_created(struct Entity *e) {
    const ModEntityDef *d;
    if (!g_active || !e || !e->type) return;
    /* [luaevents] EntityEvent.EntityConstructing: every entity as it is made, before it is in a world */
    if (mods_listened(MOD_EV_ENTITY_CONSTRUCTING)) {
        ModEvent ev;
        memset(&ev, 0, sizeof ev);
        ev.type = MOD_EV_ENTITY_CONSTRUCTING;
        ev.w = e->world;
        ev.entity = e;
        mods_fire(&ev);
    }
    d = mods_entity_def_by_id(e->type->legacy_id);
    /* a multi-part entity's parts take the ids after its own, as their constructors run in its (IEntityMultiPart) */
    if (d && d->parts > 0) entity_reserve_ids(d->parts);
    if (!d || !e->lv) return;
    if (d->java > 0) { if (g_forge_entity_created_hook) g_forge_entity_created_hook(d->java, e); return; }
    if (d->health > 0.0f) {
        living_register_attr(e, ATTR_MAX_HEALTH, (double)d->health);
        e->health = d->health;
    }
    if (d->speed > 0.0f) living_register_attr(e, ATTR_MOVEMENT_SPEED, (double)d->speed);
    if (d->attack_damage > 0.0f) living_register_attr(e, ATTR_ATTACK_DAMAGE, (double)d->attack_damage);
    if (g_mods_lua_entity_created_hook) g_mods_lua_entity_created_hook(d, e);   /* [luaent] its initEntityAI */
}
void (*g_mods_lua_entity_created_hook)(const ModEntityDef *d, struct Entity *e);   /* [luaent] mod_lua_mob.c */

/* ---- the block class ----
 * One class for every mod block, completed from BLOCK_BASE like any other. It overrides exactly two things: where
 * its model lives (under the mod's own path, so no two mods can collide and nothing can collide with vanilla) and
 * what it drops. Everything else - collision, light, sounds, placement, harvest - is vanilla Block behaviour, set
 * through the ordinary Block fields. */

static int mod_model_location(const Block *b, BState s, char *file, int flen, char *variant, int vlen) {
    const ModBlockDef *d = (const ModBlockDef *)b->data;
    snprintf(file, (size_t)flen, "%s/%s", d->mod, d->name);
    /* a Forge block's models are its own baked ones (mods_models.c), whatever its synthetic meta property says */
    if (d->java > 0) snprintf(variant, (size_t)vlen, "normal");
    else block_property_string(s, NULL, variant, vlen);
    return 1;
}

/* A mod block's states are its metadata values (ModBlockDef.props: at most 16 of them) - or, for a block with
 * properties its metadata does not store, getStateFromMeta / getMetaFromState as the mod gave them (state_meta) */
static BState mod_state_from_meta(const Block *b, int meta) {
    const ModBlockDef *d = (const ModBlockDef *)b->data;
    if (d && d->state_meta) {
        int i = meta >= 0 && meta < 16 ? d->meta_state[meta] : -1;
        return i >= 0 && i < b->state_count ? BS_MAKE(b->id, i) : b->default_state;
    }
    return b->state_count <= 16 && meta >= 0 && meta < b->state_count ? BS_MAKE(b->id, meta) : b->default_state;
}
static int mod_meta_from_state(const Block *b, BState s) {
    const ModBlockDef *d = (const ModBlockDef *)b->data;
    if (d && d->state_meta) return BS_INDEX(s) < b->state_count ? d->state_meta[BS_INDEX(s)] & 15 : 0;
    return b->state_count <= 16 ? BS_INDEX(s) & 15 : 0;
}

/* ---- the behaviour: the front end that registered the block answers (mods.h, ModBlockHooks) */
static ModBlockHooks g_block_hooks[2];
static int g_block_hooks_set[2];

void mods_block_hooks(int forge, const ModBlockHooks *h) {
    g_block_hooks[forge ? 1 : 0] = *h;
    g_block_hooks_set[forge ? 1 : 0] = 1;
}

static const ModBlockHooks *bhooks(const Block *b, uint32_t bit) {
    const ModBlockDef *d = (const ModBlockDef *)b->data;
    int f = d->java > 0;
    return (d->callbacks & bit) && g_block_hooks_set[f] ? &g_block_hooks[f] : NULL;
}
#define BDEF(b) ((const ModBlockDef *)(b)->data)
/* [luaent] mods_blocks.c reaches the same hooks */
const ModBlockHooks *mods_block_hooks_for(const struct Block *b, uint32_t bit) { return b && b->data ? bhooks(b, bit) : NULL; }

int (*g_forge_bonemeal_hook)(struct World *w, struct Entity *player, int x, int y, int z, int hand);

int mods_block_bonemeal(World *w, int x, int y, int z) {
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    if (!mods_block_def(BS_ID(s)) || !b->data) return 0;
    const ModBlockHooks *h = bhooks(b, MOD_BCB_GROWABLE);
    if (!h || !h->grow) return 0;
    mods_lock();
    int r = h->grow(h->ctx, BDEF(b), w, x, y, z, s);
    mods_unlock();
    return r > 0;
}

static BState mod_state_for_placement(const Block *b, World *w, int x, int y, int z, Facing face, float hx, float hy,
                                      float hz, int meta, Entity *placer) {
    const ModBlockHooks *h = bhooks(b, MOD_BCB_PLACEMENT);
    if (h && h->placement) {
        uint32_t s;
        mods_lock();
        s = h->placement(h->ctx, BDEF(b), w, x, y, z, (int)face, hx, hy, hz, meta, placer);
        mods_unlock();
        if (s && BS_ID(s) == b->id) return s;
    }
    return BLOCK_BASE.state_for_placement(b, w, x, y, z, face, hx, hy, hz, meta, placer);
}

static void mod_on_placed_by(const Block *b, World *w, int x, int y, int z, BState s, Entity *placer, ItemStack *stack) {
    const ModBlockHooks *h = bhooks(b, MOD_BCB_PLACED_BY);
    BLOCK_BASE.on_placed_by(b, w, x, y, z, s, placer, stack);
    if (h && h->placed_by) { mods_lock(); h->placed_by(h->ctx, BDEF(b), w, x, y, z, s, placer, stack); mods_unlock(); }
}

static int mod_on_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *player, int hand,
                            Facing face, float hx, float hy, float hz) {
    const ModBlockHooks *h = bhooks(b, MOD_BCB_ACTIVATED);
    int r;
    if (!h || !h->activated) return BLOCK_BASE.on_activated(b, w, x, y, z, s, player, hand, face, hx, hy, hz);
    mods_lock();
    r = h->activated(h->ctx, BDEF(b), w, x, y, z, s, player, hand, (int)face, hx, hy, hz);
    mods_unlock();
    return r;
}

static void mod_on_clicked(const Block *b, World *w, int x, int y, int z, Entity *player) {
    const ModBlockHooks *h = bhooks(b, MOD_BCB_CLICKED);
    if (!h || !h->clicked) { BLOCK_BASE.on_clicked(b, w, x, y, z, player); return; }
    mods_lock();
    h->clicked(h->ctx, BDEF(b), w, x, y, z, player);
    mods_unlock();
}

static void mod_neighbor_changed(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx,
                                 int fy, int fz) {
    const ModBlockHooks *h = bhooks(b, MOD_BCB_NEIGHBOR);
    if (!h || !h->neighbor) { BLOCK_BASE.neighbor_changed(b, s, w, x, y, z, from, fx, fy, fz); return; }
    mods_lock();
    h->neighbor(h->ctx, BDEF(b), w, x, y, z, s, from ? from->id : 0, fx, fy, fz);
    mods_unlock();
}

/* A Forge block's ticks take the bus lock alone (mods_lock_forge), as every other entry into the Forge layer does:
 * its code cannot run Lua, and an event it fires that a Lua handler listens to takes the tick lock on its way
 * (mods_fire). With mods_lock, Block.randomDisplayTick on the client's thread waited for whatever was left of the
 * server's tick each time - in a Twilight Forest canopy, a few hundred times a second. A Lua block's take both. */
static void mod_tick_kind(const Block *b, World *w, int x, int y, int z, BState s, int kind) {
    const ModBlockHooks *h = bhooks(b, (uint32_t)kind);
    const char *site = kind == MOD_BCB_DISPLAY ? "display_tick" : kind == MOD_BCB_RANDOM ? "random_tick" : "update_tick";
    if (BDEF(b)->java > 0) mods_lock_forge_at(site);
    else mods_lock_at(site);
    h->tick(h->ctx, BDEF(b), w, x, y, z, s, kind);
    mods_unlock();
}

static void mod_update_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    const ModBlockHooks *h = bhooks(b, MOD_BCB_TICK);
    if (h && h->tick) mod_tick_kind(b, w, x, y, z, s, MOD_BCB_TICK);
    else BLOCK_BASE.update_tick(b, w, x, y, z, s, r);
}

static void mod_random_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    const ModBlockHooks *h = bhooks(b, MOD_BCB_RANDOM);
    if (h && h->tick) mod_tick_kind(b, w, x, y, z, s, MOD_BCB_RANDOM);
    else BLOCK_BASE.random_tick(b, w, x, y, z, s, r);
}

static void mod_display_tick(const Block *b, BState s, World *w, int x, int y, int z, JRandom *r) {
    const ModBlockHooks *h = bhooks(b, MOD_BCB_DISPLAY);
    if (h && h->tick) mod_tick_kind(b, w, x, y, z, s, MOD_BCB_DISPLAY);
    else BLOCK_BASE.random_display_tick(b, s, w, x, y, z, r);
}

static int mod_tick_rate(const Block *b, World *w) {
    return BDEF(b)->tick_rate > 0 ? BDEF(b)->tick_rate : BLOCK_BASE.tick_rate(b, w);
}

static void mod_entity_collision(const Block *b, World *w, int x, int y, int z, BState s, Entity *e) {
    const ModBlockHooks *h = bhooks(b, MOD_BCB_COLLIDE);
    if (!h || !h->entity) { BLOCK_BASE.on_entity_collision(b, w, x, y, z, s, e); return; }
    mods_lock();
    h->entity(h->ctx, BDEF(b), w, x, y, z, s, e, 0);
    mods_unlock();
}

static void mod_entity_walk(const Block *b, World *w, int x, int y, int z, Entity *e) {
    const ModBlockHooks *h = bhooks(b, MOD_BCB_WALK);
    if (!h || !h->entity) { BLOCK_BASE.on_entity_walk(b, w, x, y, z, e); return; }
    mods_lock();
    h->entity(h->ctx, BDEF(b), w, x, y, z, world_get_state(w, x, y, z), e, 1);
    mods_unlock();
}

static void mod_block_added(const Block *b, World *w, int x, int y, int z, BState s) {
    const ModBlockHooks *h = bhooks(b, MOD_BCB_ADDED);
    BLOCK_BASE.on_block_added(b, w, x, y, z, s);
    if (h && h->added) { mods_lock(); h->added(h->ctx, BDEF(b), w, x, y, z, s); mods_unlock(); }
}

static void mod_break_block(const Block *b, World *w, int x, int y, int z, BState s) {
    const ModBlockHooks *h = bhooks(b, MOD_BCB_BROKEN);
    if (h && h->broken) { mods_lock(); h->broken(h->ctx, BDEF(b), w, x, y, z, s); mods_unlock(); }
    BLOCK_BASE.break_block(b, w, x, y, z, s);
}

static int mod_can_provide_power(const Block *b, BState s) {
    return bhooks(b, MOD_BCB_POWER) ? 1 : BLOCK_BASE.can_provide_power(b, s);
}

static int mod_power(const Block *b, BState s, World *w, int x, int y, int z, Facing side, int strong) {
    const ModBlockHooks *h = bhooks(b, MOD_BCB_POWER);
    int r;
    if (!h || !h->power) return strong ? BLOCK_BASE.strong_power(b, s, w, x, y, z, side) : BLOCK_BASE.weak_power(b, s, w, x, y, z, side);
    mods_lock();
    r = h->power(h->ctx, BDEF(b), w, x, y, z, s, (int)side, strong);
    mods_unlock();
    return r < 0 ? 0 : r > 15 ? 15 : r;
}
static int mod_weak_power(const Block *b, BState s, World *w, int x, int y, int z, Facing side) { return mod_power(b, s, w, x, y, z, side, 0); }
static int mod_strong_power(const Block *b, BState s, World *w, int x, int y, int z, Facing side) { return mod_power(b, s, w, x, y, z, side, 1); }

const ModBlockDef *mods_block_def(int block_id) {
    const Block *b = block_id > 0 && block_id < 4096 ? BLOCKS[block_id] : NULL;
    return b && b->cls->model_location == mod_model_location ? (const ModBlockDef *)b->data : NULL;
}

/* ---- properties: "name=v1|v2;name2=..." (mods.h, ModBlockDef.props) */
static int prop_word(const char *s, size_t n) {
    if (!n || n >= 32) return 0;
    for (size_t i = 0; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '_')) return 0;
    return 1;
}

/* Parses spec into out (names and values allocated); the number of properties, -1 with *err set */
static void free_values(const char *const *vals, int vc) {
    for (int v = 0; v < vc; v++) free((void *)vals[v]);
    free((void *)vals);
}

static int parse_props(const char *spec, Property *out, int max, int *states, const char **err) {
    int n = 0, total = 1;
    const char *p = spec;
    while (*p) {
        const char *semi = strchr(p, ';'), *eq = strchr(p, '=');
        size_t len = semi ? (size_t)(semi - p) : strlen(p);
        const char **vals;
        int vc = 0, dup = 0;
        if (!eq || eq >= p + len || !prop_word(p, (size_t)(eq - p))) { *err = "a property is \"name=value|value|...\" of lower-case letters, digits and _"; goto bad; }
        if (n == max) { *err = "too many properties (10 at most)"; goto bad; }
        vals = xcalloc(16, sizeof *vals);
        for (const char *v = eq + 1; v < p + len;) {
            const char *bar = memchr(v, '|', (size_t)(p + len - v));
            size_t vl = bar ? (size_t)(bar - v) : (size_t)(p + len - v);
            if (!prop_word(v, vl) || vc == 16) { free_values(vals, vc); *err = "a property value is lower-case letters, digits and _, 16 values at most"; goto bad; }
            for (int k = 0; k < vc; k++) if (strlen(vals[k]) == vl && !memcmp(vals[k], v, vl)) dup = 1;
            if (dup) { free_values(vals, vc); *err = "a property value is listed twice"; goto bad; }
            vals[vc] = xmalloc(vl + 1);
            memcpy((char *)vals[vc], v, vl);
            ((char *)vals[vc])[vl] = 0;
            vc++;
            v += vl + (bar ? 1 : 0);
        }
        if (vc < 2) { free_values(vals, vc); *err = "a property needs at least two values"; goto bad; }
        for (int k = 0; k < n; k++)
            if (strlen(out[k].name) == (size_t)(eq - p) && !memcmp(out[k].name, p, (size_t)(eq - p))) {
                free_values(vals, vc); *err = "a property is declared twice"; goto bad;
            }
        out[n].name = xmalloc((size_t)(eq - p) + 1);
        memcpy((char *)out[n].name, p, (size_t)(eq - p));
        ((char *)out[n].name)[eq - p] = 0;
        out[n].values = vals;
        out[n].count = vc;
        n++;
        total *= vc;
        /* past 16 states the metadata cannot hold them all: mods_queue_block wants the block's own mapping then */
        if (total > 0xFFFF) { *err = "more states than a block can have (65535)"; goto bad; }
        p += len;
        if (*p == ';') p++;
    }
    if (states) *states = total;
    return n;
bad:
    for (int k = 0; k < n; k++) {
        free_values(out[k].values, out[k].count);
        free((void *)out[k].name);
    }
    return -1;
}

/* the index of "name=v,name2=v" among b's states (b's properties already set); -1 when it names what b lacks */
static int default_index(const Block *b, const char *defaults) {
    BState s = BS_MAKE(b->id, 0);
    char buf[256];
    snprintf(buf, sizeof buf, "%s", defaults);
    for (char *tok = strtok(buf, ","); tok; tok = strtok(NULL, ",")) {
        char *eq = strchr(tok, '=');
        int found = 0;
        if (!eq) return -1;
        *eq = 0;
        for (int k = 0; k < b->prop_count && !found; k++) {
            if (strcmp(b->props[k]->name, tok)) continue;
            for (int v = 0; v < b->props[k]->count; v++)
                if (!strcmp(b->props[k]->values[v], eq + 1)) { s = bs_with(s, b->props[k], v); found = 1; break; }
        }
        if (!found) return -1;
    }
    return BS_INDEX(s);
}

int mods_props_check(const char *props, const char *defaults, const char **err) {
    Property tmp[MAX_BLOCK_PROPS];
    int states = 1, ok = 1, n = props && *props ? parse_props(props, tmp, MAX_BLOCK_PROPS, &states, err) : 0;
    char buf[256];
    if (n < 0) return 0;
    snprintf(buf, sizeof buf, "%s", defaults ? defaults : "");
    for (char *tok = strtok(buf, ","); tok && ok; tok = strtok(NULL, ",")) {
        char *eq = strchr(tok, '=');
        int found = 0;
        if (eq) {
            *eq = 0;
            for (int k = 0; k < n && !found; k++)
                if (!strcmp(tmp[k].name, tok))
                    for (int v = 0; v < tmp[k].count; v++) if (!strcmp(tmp[k].values[v], eq + 1)) found = 1;
        }
        if (!found) { *err = "the default state names a property or value the block does not have"; ok = 0; }
    }
    for (int k = 0; k < n; k++) {
        free_values(tmp[k].values, tmp[k].count);
        free((void *)tmp[k].name);
    }
    return ok ? states : 0;
}

/* What a mod block is beyond its registration: its properties, its default state, its random ticking */
static void setup_mod_block(Block *b, ModBlockDef *d) {
    if (d->props[0]) {
        Property *props = xcalloc(MAX_BLOCK_PROPS, sizeof *props);
        const Property *ptr[MAX_BLOCK_PROPS];
        const char *err = NULL;
        int n = parse_props(d->props, props, MAX_BLOCK_PROPS, NULL, &err);
        if (n < 0) { fail(d->mod, "block \"%s\": %s", d->name, err); free(props); }
        else {
            for (int i = 0; i < n; i++) ptr[i] = &props[i];
            block_set_properties(b, n, ptr);
            if (d->default_props[0]) {
                int idx = default_index(b, d->default_props);
                if (idx < 0) fail(d->mod, "block \"%s\": its default state is not one of its states", d->name);
                else b->default_state = BS_MAKE(b->id, idx);
            }
        }
    }
    if (d->callbacks & MOD_BCB_RANDOM) b->flags |= BF_TICKS_RANDOMLY;
    mods_blocks_settle(b);   /* [luaent] its shape's fullBlock and lightOpacity, from its default state */
}

/* A Forge block's drops are its Java getItemDropped / quantityDropped / damageDropped, which is exactly what
 * vanilla's Block.getDrops asks and in the same order (forge_bridge.c). NULL in a build without the Forge layer. */
int (*g_forge_block_drop_hook)(int handle, int what, int meta, int fortune);
int (*g_forge_block_drop_chance_hook)(int handle, struct World *w, int x, int y, int z, uint32_t state, float chance, int fortune);
int (*g_forge_block_harvest_hook)(int handle, struct World *w, int x, int y, int z, uint32_t state, struct Entity *player,
                                  int can_harvest);

static int mod_item_dropped(const Block *b, BState s, JRandom *r, int fortune) {
    const ModBlockDef *d = (const ModBlockDef *)b->data;
    (void)r;
    if (d->java > 0 && g_forge_block_drop_hook)
        return g_forge_block_drop_hook(d->java, 0, b->cls->meta_from_state(b, s), fortune);
    return d->drop[0] ? b->data_int : b->item_id;
}

static int mod_quantity_dropped(const Block *b, BState s, int fortune, JRandom *r) {
    const ModBlockDef *d = (const ModBlockDef *)b->data;
    (void)r;
    if (d->java > 0 && g_forge_block_drop_hook)
        return g_forge_block_drop_hook(d->java, 1, b->cls->meta_from_state(b, s), fortune);
    return d->drop[0] && d->drop_count > 0 ? d->drop_count : 1;
}

static int mod_damage_dropped(const Block *b, BState s) {
    const ModBlockDef *d = (const ModBlockDef *)b->data;
    if (d->java > 0 && g_forge_block_drop_hook)
        return g_forge_block_drop_hook(d->java, 2, b->cls->meta_from_state(b, s), 0);
    return 0;
}

/* Block.isOpaqueCube / isFullCube: a see-through mod block neither hides its neighbours' faces nor blocks the
 * light (block_register takes fullBlock and lightOpacity from the class before the block has its def, so
 * mods_register_blocks settles those two after) */
static int mod_is_opaque_cube(const Block *b, BState s) {
    const ModBlockDef *d = (const ModBlockDef *)b->data;
    (void)s;
    if (d && d->leaves) return !leaves_fancy_now();   /* BlockLeaves.isOpaqueCube: !leavesFancy */
    return !d || d->opaque;
}

/* BlockLeaves.shouldSideBeRendered: with fast graphics the faces between two of the same leaves are not drawn */

static int mod_should_side_render(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    const ModBlockDef *d = (const ModBlockDef *)b->data;
    if (d && d->fluid == MOD_FLUID_LIQUID) return liquid_should_side_render(b, s, w, x, y, z, side);
    if (d && d->leaves && !leaves_fancy_now() &&
        BS_ID(world_get_state(w, x + FACE_DX[side], y + FACE_DY[side], z + FACE_DZ[side])) == b->id) return 0;
    return block_default_should_side_render(b, s, w, x, y, z, side);
}
static int mod_is_full_cube(const Block *b, BState s) {
    const ModBlockDef *d = (const ModBlockDef *)b->data;
    (void)s;
    return !d || !d->partial;
}

/* ---- what vanilla's code asks of a Forge block's state, beyond its metadata (mods_block_extra) ---- */

typedef struct ForeignProp { char *name; int count; char **values; } ForeignProp;
#define FOREIGN_MAX 12
typedef struct ForeignProps { int n; ForeignProp p[FOREIGN_MAX]; int8_t val[16][FOREIGN_MAX]; } ForeignProps;

static int mod_meta(const Block *b, BState s) { return b->cls->meta_from_state(b, s) & 15; }
static int mod_state_flags(const Block *b, BState s) {
    const ModBlockDef *d = (const ModBlockDef *)b->data;
    return d && d->has_state_flags ? d->state_flags[mod_meta(b, s)] : 0;
}

/* Block.getCollisionBoundingBox: none where the mod's has none (a fluid, a plant); otherwise the block's box */
static int mod_collision_box(const Block *b, BState s, World *w, int x, int y, int z, AABB *out) {
    int f = mod_state_flags(b, s);
    if ((f & MSF_VALID) && (f & MSF_NO_COLLISION)) return 0;
    return block_default_collision_box(b, s, w, x, y, z, out);
}

/* Block.canCollideCheck(state, hitIfLiquid): what a ray stops at (a fluid's source only when it looks for one) */
static int mod_can_collide_check(const Block *b, BState s, int hit_if_liquid) {
    int f = mod_state_flags(b, s);
    if (!(f & MSF_VALID)) return 1;
    return (f & (hit_if_liquid ? MSF_COLLIDE_LIQUID : MSF_COLLIDE)) != 0;
}

/* a mod's BlockLiquid subclass is drawn by vanilla's BlockFluidRenderer and hides its faces as BlockLiquid does */
static RenderType mod_render_type(const Block *b, BState s) {
    const ModBlockDef *d = (const ModBlockDef *)b->data;
    if (d && d->fluid == MOD_FLUID_LIQUID) return RENDER_LIQUID;
    return BLOCK_BASE.render_type(b, s);
}

/* IProperty.equals: vanilla's property p of a Forge block (BlockLiquid.LEVEL of a BlockFluidBase), for block.c */
static int mod_foreign_prop(const Block *b, BState s, const Property *p) {
    const ModBlockDef *d = (const ModBlockDef *)b->data;
    const ForeignProps *f = d ? (const ForeignProps *)d->foreign : NULL;
    if (!f) return -1;
    for (int i = 0; i < f->n; i++) {
        const ForeignProp *q = &f->p[i];
        if (q->count != p->count || strcmp(q->name, p->name)) continue;
        int same = 1;
        for (int j = 0; j < p->count && same; j++) {
            int found = 0;
            for (int k = 0; k < q->count; k++) if (!strcmp(q->values[k], p->values[j])) { found = 1; break; }
            same = found;
        }
        if (!same) continue;
        int v = f->val[mod_meta(b, s)][i];
        if (v < 0 || v >= q->count) return -1;
        for (int j = 0; j < p->count; j++) if (!strcmp(p->values[j], q->values[v])) return j;
        return -1;
    }
    return -1;
}

static void settle_mod_block_extra(Block *b, const ModBlockDef *d);

int (*g_forge_fluid_hook)(int op, const struct Block *b, struct World *w, int x, int y, int z, double *out);
void (*g_mods_forced_merge_hook)(struct World *w);
int (*g_forge_fluid_block_hook)(int op, const struct Block *b, struct World *w, int x, int y, int z, const char *fluid,
                                int amount, const struct Nbt *tag, int doit, char *out, int out_n);
char *(*g_forge_fluids_hook)(void);
char *(*g_lua_fluids_hook)(void);   /* [luasys] mods.h */

void mods_block_extra(int want_id, const char *props, const char *values, const int *flags, int fluid) {
    ModBlockDef *d = NULL;
    if (want_id > 0 && want_id < 4096 && g_block_def_by_want[want_id]) d = g_block_defs[g_block_def_by_want[want_id] - 1];
    for (int i = 0; !d && i < g_block_def_count; i++)
        if (g_block_defs[i]->want_id <= 0 && g_block_defs[i]->id == want_id) d = g_block_defs[i];
    if (!d) return;
    for (int m = 0; m < 16; m++) d->state_flags[m] = (uint8_t)flags[m];
    d->has_state_flags = 1;
    d->fluid = fluid & 15;
    d->render_layer = (fluid >> 4) & 15;   /* the Java block's BlockRenderLayer + 1 (Blocks.pushExtra) */
    d->leaves_layer = (fluid >> 8) & 1;    /* ... which follows the graphics setting, as leaves' does */
    d->fluid_light = (fluid >> 9) & 3;     /* [luasys] a BlockFluidBase, and whether it is lighter than air */
    if (props && props[0]) {
        ForeignProps *f = xcalloc(1, sizeof *f);
        const char *p = props;
        while (*p && f->n < FOREIGN_MAX) {
            const char *semi = strchr(p, ';'), *eq = strchr(p, '=');
            size_t len = semi ? (size_t)(semi - p) : strlen(p);
            if (!eq || eq >= p + len) break;
            ForeignProp *q = &f->p[f->n];
            q->name = xmalloc((size_t)(eq - p) + 1);
            memcpy(q->name, p, (size_t)(eq - p));
            q->name[eq - p] = 0;
            q->values = xcalloc(64, sizeof *q->values);
            for (const char *v = eq + 1; v < p + len && q->count < 64;) {
                const char *bar = memchr(v, '|', (size_t)(p + len - v));
                size_t vl = bar ? (size_t)(bar - v) : (size_t)(p + len - v);
                q->values[q->count] = xmalloc(vl + 1);
                memcpy(q->values[q->count], v, vl);
                q->values[q->count][vl] = 0;
                q->count++;
                v += vl + (bar ? 1 : 0);
            }
            f->n++;
            p += len;
            if (*p == ';') p++;
        }
        /* values: per metadata "i,i,...", ';' between, '-' for a metadata value that is not a state */
        const char *v = values ? values : "";
        for (int m = 0; m < 16; m++) {
            for (int i = 0; i < FOREIGN_MAX; i++) f->val[m][i] = -1;
            for (int i = 0; *v && *v != ';'; i++) {
                if (*v == '-') { v++; break; }
                int n = atoi(v);
                if (i < FOREIGN_MAX) f->val[m][i] = (int8_t)(n >= 0 && n < 128 ? n : -1);
                while (*v && *v != ',' && *v != ';') v++;
                if (*v == ',') v++;
            }
            if (*v == ';') v++;
        }
        d->foreign = f;
    }
    if (d->id > 0) settle_mod_block_extra(BLOCKS[d->id], d);
}
/* what mods_block_extra told of a Forge block, onto the engine's block */
static void settle_mod_block_extra(Block *b, const ModBlockDef *d) {
    if (!b) return;
    if (d->foreign) b->flags |= BF_FOREIGN_PROPS;
    if (d->fluid == MOD_FLUID_LIQUID) b->flags |= BF_MOD_LIQUID;
    if (d->fluid == MOD_FLUID_FORGE) b->flags |= BF_MOD_FLUID;
    if (d->fluid_light & 1) b->flags |= BF_FLUID_LIGHT | (d->fluid_light & 2 ? BF_FLUID_LIGHT_DOWN : 0);
    /* the layer the Java block says it is drawn in (getRenderLayer / canRenderInLayer), rather than the guess from its
     * opacity: an ore whose model is a stone and an ore overlay with holes in it is a full, opaque cube drawn
     * CUTOUT_MIPPED, and drawn solid the overlay's see-through texels hide the stone (Underground Biomes' ores looked
     * like vanilla's). A BlockLeaves, or a block drawn as leaves are (Twilight Forest's giant leaves ask vanilla's), is
     * drawn in the engine's leaves' layer, which follows the graphics setting. */
    if (d->leaves_layer) b->flags |= BF_LEAVES;
    if (d->render_layer > 0 && d->render_layer <= LAYER_COUNT && !(b->flags & BF_LEAVES))
        b->layer = (RenderLayer)(d->render_layer - 1);
}

static void settle_mod_block_shape(Block *b, const ModBlockDef *d) {
    if (d->wood) b->flags |= BF_WOOD;
    if (!d->opaque) {
        b->flags &= ~BF_FULL_BLOCK;
        b->light_opacity = 0;
    }
    /* a Forge block's own lightOpacity, which its constructor may have set (BlockLeaves: 1, so that a canopy is
     * in the height map and dims the light under it, as vanilla's leaves do) */
    if (d->light_opacity > 0) b->light_opacity = d->light_opacity - 1;
}

/* One class object, built once. block_register completes every pointer left NULL from BLOCK_BASE, so the honest
 * spelling for "vanilla Block, except for these three" is: zero it, name it, set the three that are ours. */
static BlockClass g_mod_block_class;
static int g_mod_block_class_ready;

static const BlockClass *mod_block_class(void) {
    if (!g_mod_block_class_ready) {
        memset(&g_mod_block_class, 0, sizeof g_mod_block_class);
        g_mod_block_class.java_name = "ModBlock";
        g_mod_block_class.model_location = mod_model_location;
        g_mod_block_class.item_dropped = mod_item_dropped;
        g_mod_block_class.quantity_dropped = mod_quantity_dropped;
        g_mod_block_class.damage_dropped = mod_damage_dropped;
        g_mod_block_class.state_from_meta = mod_state_from_meta;
        g_mod_block_class.meta_from_state = mod_meta_from_state;
        g_mod_block_class.state_for_placement = mod_state_for_placement;
        g_mod_block_class.on_placed_by = mod_on_placed_by;
        g_mod_block_class.on_activated = mod_on_activated;
        g_mod_block_class.on_clicked = mod_on_clicked;
        g_mod_block_class.neighbor_changed = mod_neighbor_changed;
        g_mod_block_class.update_tick = mod_update_tick;
        g_mod_block_class.random_tick = mod_random_tick;
        g_mod_block_class.random_display_tick = mod_display_tick;
        g_mod_block_class.tick_rate = mod_tick_rate;
        g_mod_block_class.on_entity_collision = mod_entity_collision;
        g_mod_block_class.on_entity_walk = mod_entity_walk;
        g_mod_block_class.on_block_added = mod_block_added;
        g_mod_block_class.break_block = mod_break_block;
        g_mod_block_class.can_provide_power = mod_can_provide_power;
        g_mod_block_class.weak_power = mod_weak_power;
        g_mod_block_class.strong_power = mod_strong_power;
        g_mod_block_class.is_opaque_cube = mod_is_opaque_cube;
        g_mod_block_class.is_full_cube = mod_is_full_cube;
        g_mod_block_class.should_side_render = mod_should_side_render;
        g_mod_block_class.collision_box = mod_collision_box;
        g_mod_block_class.can_collide_check = mod_can_collide_check;
        g_mod_block_class.render_type = mod_render_type;
        mods_blocks_class(&g_mod_block_class);   /* [luaent] shapes, states past the metadata, comparators */
        g_mod_block_class_ready = 1;
        g_block_foreign_prop_hook = mod_foreign_prop;
    }
    return &g_mod_block_class;
}

void mods_register_blocks(void) {
    int next = MOD_BLOCK_ID_FIRST;
    if (!g_active) return;
    for (int i = 0; i < g_block_def_count; i++) {
        ModBlockDef *d = g_block_defs[i];
        char full[160];
        Block *b;
        if (d->id >= 0) continue;          /* registered by an earlier pass: this runs again for the Forge layer */
        if (d->want_id > 0) {
            /* A Forge block keeps the id Forge's registry gave it, so that the state ids the Java side computes
             * (Block.getStateId) and the engine's legacy ids are the same numbers. */
            if (d->want_id >= 4096 || BLOCKS[d->want_id]) {
                char why[96];
                snprintf(why, sizeof why, "block id %d, which Forge's registry gave it, is the engine's already", d->want_id);
                fail(d->mod, "block id %d for \"%s\" is taken", d->want_id, d->name);
                mods_registry_full("block", d->mod, d->name, why);
                continue;
            }
            snprintf(full, sizeof full, "%s:%s", d->mod, d->name);
            b = block_register(d->want_id, xstrdup(full), mod_block_class(), material_at(d->material), 0);
            b->data = d;
            snprintf(full, sizeof full, "%s.%s", d->mod, d->name);
            b->translation_key = xstrdup(full);
            b->sound = (SoundTypeId)d->sound;
            b->layer = d->leaves ? LAYER_CUTOUT_MIPPED : d->opaque ? LAYER_SOLID : LAYER_CUTOUT;
            if (d->leaves) b->flags |= BF_LEAVES;
            block_set_hardness(b, d->hardness);
            block_set_resistance(b, d->resistance);
            b->light_value = d->light;
            settle_mod_block_shape(b, d);
            setup_mod_block(b, d);
            settle_mod_block_extra(b, d);
            d->id = d->want_id;
            continue;
        }
        while (next < 4096 && BLOCKS[next]) next++;
        if (next >= 4096) { fail(d->mod, "no free block id left for \"%s\"", d->name); mods_registry_full("block", d->mod, d->name, "no free block id left (4096 in all)"); continue; }
        /* "examplemod:copper_block": block_by_name strips only "minecraft:", so a mod block is reached by its
         * full name and can never collide with a vanilla one */
        snprintf(full, sizeof full, "%s:%s", d->mod, d->name);
        b = block_register(next, xstrdup(full), mod_block_class(), material_at(d->material), 0);
        b->data = d;
        snprintf(full, sizeof full, "%s.%s", d->mod, d->name);
        b->translation_key = xstrdup(full);
        b->sound = (SoundTypeId)d->sound;
        b->layer = d->opaque ? LAYER_SOLID : LAYER_CUTOUT;
        block_set_hardness(b, d->hardness);
        block_set_resistance(b, d->resistance);
        b->light_value = d->light;   /* 0..15 directly: setLightLevel's float round trip loses a level */
        settle_mod_block_shape(b, d);
        setup_mod_block(b, d);
        settle_mod_block_extra(b, d);   /* [luafluid] a Lua block's render_layer and fluid_block (mod_lua_ext.c) */
        d->id = next;
        next++;
    }
}

void mods_register_items(void) {
    if (!g_active) return;
    /* before models_init, which is where the atlas is stitched and the first item model is baked */
    models_set_mod_item_name_resolver(mods_item_model_name);
    /* the item form of every mod block first, so a mod item that drops one can name it. Every pass after the
     * first (the Forge layer registers late) only adds what is new. A Forge block's item is a Forge ItemBlock
     * registered as an item in its own right, so it is not made here. */
    for (int i = 0; i < g_block_def_count; i++) {
        ModBlockDef *d = g_block_defs[i];
        char full[160], key[160];
        if (d->id < 0 || g_block_item_done[i] || d->java > 0) continue;
        snprintf(full, sizeof full, "%s:%s", d->mod, d->name);
        snprintf(key, sizeof key, "%s.%s", d->mod, d->name);
        item_register_mod(full, key, d->id, 64, 0);
        g_block_item_done[i] = 1;
    }
    for (int i = 0; i < g_item_def_count; i++) {
        ModItemDef *d = g_item_defs[i];
        char full[160], key[160];
        if (d->id >= 0) continue;
        snprintf(full, sizeof full, "%s:%s", d->mod, d->name);
        snprintf(key, sizeof key, "%s.%s", d->mod, d->name);
        /* a Forge item names the block it places (an ItemBlock), and its use is always Java's */
        d->id = item_register_mod(full, key, d->block_id, d->max_stack > 0 ? d->max_stack : 64, d->has_use || d->java > 0);
        if (d->id < 0) mods_registry_full("item", d->mod, d->name, "no free item id left (Forge's limit is 31999)");
        if (d->id >= 0 && d->id < ITEM_ID_LIMIT) {
            if (!g_item_def_by_id) g_item_def_by_id = xcalloc(ITEM_ID_LIMIT, sizeof *g_item_def_by_id);
            g_item_def_by_id[d->id] = i + 1;
        }
        if (d->id >= 0 && d->java > 0) item_set_mod(d->id, d->java, d->max_damage, d->has_subtypes);
    }
    /* a Lua item's kind - a tool, a weapon, armour, food - once every item exists, so its repair material can be one */
    for (int i = 0; i < g_item_def_count; i++) {
        ModItemDef *d = g_item_defs[i];
        if (d->id < 0 || !d->has_kind || d->java > 0) continue;
        ItemModKind k;
        memset(&k, 0, sizeof k);
        k.kind = d->kind;
        k.max_damage = d->uses;
        k.harvest_level = d->harvest_level;
        k.efficiency = d->efficiency;
        k.attack_damage = d->attack_damage;
        k.attack_speed = d->attack_speed;
        k.enchantability = d->enchantability;
        k.armor_slot = d->armor_slot;
        k.armor_points = d->armor_points;
        k.toughness = d->toughness;
        k.armor_texture = d->armor_texture;
        k.equip_sound = d->equip_sound;
        k.hunger = d->hunger;
        k.saturation = d->saturation;
        k.always_edible = d->always_edible;
        k.eat_ticks = d->eat_ticks;
        k.repair_item = -1;
        k.lua_use = d->has_use;
        if (d->repair[0]) {
            const Item *r = item_by_name(d->repair);
            if (r) k.repair_item = r->id;
            else fail(d->mod, "item \"%s\" is repaired with \"%s\", which is not an item", d->name, d->repair);
        }
        item_set_mod_kind(d->id, &k);
        d->has_kind = 0;                               /* once: a later pass (the Forge layer's) does not redo it */
    }
    /* drops are resolved now that every mod item exists */
    for (int i = 0; i < g_block_def_count; i++) {
        ModBlockDef *d = g_block_defs[i];
        const Item *it;
        if (d->id < 0 || !d->drop[0]) continue;
        it = item_by_name(d->drop);
        if (!it) { fail(d->mod, "block \"%s\" drops \"%s\", which is not an item", d->name, d->drop); d->drop[0] = 0; continue; }
        BLOCKS[d->id]->data_int = it->id;
    }
    build_creative();
}

/* The creative list, built once the ids exist. Block items come first and then plain items, which is the order
 * they were registered in and therefore the order of their ids; within that, declaration order. An entry with
 * no tab (tab = "none") is left out entirely and is then reachable only through /give, which is what Forge's
 * own default does. */
/* one creative entry, or its subtypes when the item has them */
/* an item's subtypes, by its engine id: index + 1 into g_subtypes */
static int *g_subtype_of;
static int g_creative_dirty;          /* a subtype list changed: the creative list is built again when next asked */

static const Subtypes *subtypes_of(int item_id) {
    if (!g_subtype_of || item_id < 0 || item_id >= ITEM_ID_LIMIT || !g_subtype_of[item_id]) return NULL;
    return &g_subtypes[g_subtype_of[item_id] - 1];
}

static int creative_add(int n, int item_id, int tab) {
    const Subtypes *s = subtypes_of(item_id);
    int want = n + (s ? s->count : 1);
    if (want > g_creative_cap) {
        while (want > g_creative_cap) g_creative_cap = g_creative_cap ? g_creative_cap * 2 : 1024;
        g_creative_items = xrealloc(g_creative_items, sizeof *g_creative_items * (size_t)g_creative_cap);
    }
    if (!s) {
        g_creative_items[n].item_id = item_id;
        g_creative_items[n].tab = tab;
        g_creative_items[n].damage = 0;
        g_creative_items[n].tag = NULL;
        return n + 1;
    }
    for (int k = 0; k < s->count; k++) {
        g_creative_items[n].item_id = item_id;
        g_creative_items[n].tab = tab;
        g_creative_items[n].damage = s->damage[k];
        g_creative_items[n].tag = s->tag[k];
        n++;
    }
    return n;
}

void mods_creative_subtypes(int item_id, int count, const int *damages, struct Nbt *const *tags) {
    Subtypes *s = NULL;
    if (count < 0 || item_id < 0 || item_id >= ITEM_ID_LIMIT) return;   /* 0 is a list of its own: getSubItems gave the item's tab nothing */
    if (!g_subtype_of) g_subtype_of = xcalloc(ITEM_ID_LIMIT, sizeof *g_subtype_of);
    if (g_subtype_of[item_id]) s = &g_subtypes[g_subtype_of[item_id] - 1];
    if (s) {
        for (int k = 0; k < s->count; k++) nbt_free(s->tag[k]);
        free(s->damage);
        free(s->tag);
    } else {
        if (g_subtype_count == g_subtype_cap) {
            g_subtype_cap = g_subtype_cap ? g_subtype_cap * 2 : 256;
            g_subtypes = xrealloc(g_subtypes, sizeof *g_subtypes * (size_t)g_subtype_cap);
        }
        s = &g_subtypes[g_subtype_count++];
        g_subtype_of[item_id] = g_subtype_count;
    }
    s->item_id = item_id;
    s->count = count;
    s->damage = xmalloc(sizeof *s->damage * (size_t)(count ? count : 1));
    s->tag = xmalloc(sizeof *s->tag * (size_t)(count ? count : 1));
    for (int k = 0; k < count; k++) {
        s->damage[k] = damages[k];
        s->tag[k] = tags && tags[k] ? nbt_clone(tags[k]) : NULL;
    }
    g_creative_dirty = 1;   /* one call per item, thousands of them: the list is built once, when it is next read */
}

static void build_creative(void) {
    int n = 0;
    for (int i = 0; i < g_block_def_count; i++) {
        const Item *it;
        if (g_block_defs[i]->id < 0 || g_block_tab[i] == MOD_TAB_NONE) continue;
        /* a Forge block is in creative through its ItemBlock, an item in its own right (below), as vanilla's
         * creative menu lists items only: listing the block too put each one there twice */
        if (g_block_defs[i]->java > 0) continue;
        it = item_from_block(BLOCKS[g_block_defs[i]->id]);
        if (!it) continue;
        n = creative_add(n, it->id, g_block_tab[i]);
    }
    for (int i = 0; i < g_item_def_count; i++) {
        if (g_item_defs[i]->id < 0 || g_item_tab[i] == MOD_TAB_NONE) continue;
        n = creative_add(n, g_item_defs[i]->id, g_item_tab[i]);
    }
    for (int t = 0; t < g_tab_def_count; t++) {
        const Item *it = g_tab_defs[t].icon[0] ? item_by_name(g_tab_defs[t].icon) : NULL;
        snprintf(g_creative_tabs[t].id, sizeof g_creative_tabs[0].id, "%s", g_tab_defs[t].id);
        snprintf(g_creative_tabs[t].label, sizeof g_creative_tabs[0].label, "%s", g_tab_defs[t].label);
        if (g_tab_defs[t].icon[0] && !it)
            fail(g_tab_defs[t].id, "creative tab icon \"%s\" is not an item", g_tab_defs[t].icon);
        g_creative_tabs[t].icon_item = it ? it->id : 0;
        /* no icon named, or one that does not exist: the first item that landed on the tab */
        if (!g_creative_tabs[t].icon_item)
            for (int i = 0; i < n; i++)
                if (g_creative_items[i].tab == MOD_TAB_FIRST + t) { g_creative_tabs[t].icon_item = g_creative_items[i].item_id; break; }
    }
    g_creative.items = g_creative_items;
    g_creative.item_count = n;
    g_creative.tabs = g_creative_tabs;
    g_creative.tab_count = g_tab_def_count;
}

const ModCreative *mods_creative(void) {
    if (g_creative_dirty) { g_creative_dirty = 0; build_creative(); }
    return &g_creative;
}

static char **g_injected;               /* key, value, key, value ... (mods_lang_inject) */
static int g_injected_count, g_injected_cap;

void mods_lang_inject(const char *key, const char *value) {
    if (!key || !value) return;
    for (int i = 0; i < g_injected_count; i += 2)
        if (!strcmp(g_injected[i], key)) {
            free(g_injected[i + 1]);
            g_injected[i + 1] = xstrdup(value);
            i18n_put(key, value);
            return;
        }
    if (g_injected_count + 2 > g_injected_cap) {
        g_injected_cap = g_injected_cap ? g_injected_cap * 2 : 64;
        g_injected = xrealloc(g_injected, sizeof *g_injected * (size_t)g_injected_cap);
    }
    g_injected[g_injected_count++] = xstrdup(key);
    g_injected[g_injected_count++] = xstrdup(value);
    i18n_put(key, value);
}

void mods_lang(void) {
    /* LanguageMap.inject's entries win over the files, as its putAll does, whenever the table is rebuilt */
    for (int i = 0; i < g_injected_count; i += 2) i18n_put(g_injected[i], g_injected[i + 1]);
    if (!g_active) return;
    mods_reg_lang();   /* luareg: potions, potion types, enchantments, careers */
    /* A display name given in Lua is the simplest thing a mod can do, and it goes straight into the table rather
     * than through a .lang file. A mod that ships assets/lang/en_us.lang has already been merged by
     * assets_load_all before this runs, so the file wins where both name the same key - the same way a resource
     * pack wins over the default resources. */
    for (int i = 0; i < g_block_def_count; i++) {
        char key[200];
        if (!g_block_defs[i]->display[0]) continue;
        snprintf(key, sizeof key, "tile.%s.%s.name", g_block_defs[i]->mod, g_block_defs[i]->name);
        if (!i18n_has(key)) i18n_put(key, g_block_defs[i]->display);
    }
    for (int i = 0; i < g_item_def_count; i++) {
        char key[200];
        if (!g_item_defs[i]->display[0]) continue;
        snprintf(key, sizeof key, "item.%s.%s.name", g_item_defs[i]->mod, g_item_defs[i]->name);
        if (!i18n_has(key)) i18n_put(key, g_item_defs[i]->display);
    }
    for (int i = 0; i < g_entity_def_count; i++) {
        char key[200];
        if (!g_entity_defs[i]->display[0]) continue;
        /* EntityList.getTranslationName: entity.<name>.name, and a mod type's name is "<mod>.<name>" */
        snprintf(key, sizeof key, "entity.%s.%s.name", g_entity_defs[i]->mod, g_entity_defs[i]->name);
        if (!i18n_has(key)) i18n_put(key, g_entity_defs[i]->display);
    }
    for (int i = 0; i < g_gui_def_count; i++) {
        char key[200];
        if (!g_gui_defs[i]->def.title[0]) continue;
        snprintf(key, sizeof key, "container.%s.%s", g_gui_defs[i]->def.mod, g_gui_defs[i]->def.name);
        if (!i18n_has(key)) i18n_put(key, g_gui_defs[i]->def.title);
    }
    /* a mod's own creative tab is titled by the same key vanilla's tabs use, itemGroup.<name> */
    for (int i = 0; i < g_tab_def_count; i++) {
        char key[200];
        snprintf(key, sizeof key, "itemGroup.%s", g_tab_defs[i].id);
        if (!i18n_has(key)) {
            /* a Forge tab whose label is not a valid id ("twilightForest") is declared under a lower-cased id:
             * its lang file still keys the title on the label */
            char lkey[200], title[256];
            snprintf(lkey, sizeof lkey, "itemGroup.%s", g_tab_defs[i].label);
            snprintf(title, sizeof title, "%s", strcmp(lkey, key) && i18n_has(lkey) ? i18n(lkey) : g_tab_defs[i].label);
            i18n_put(key, title);
        }
    }
}

const char *mods_item_model_name(int item_id, int damage) {
    static char buf[160];
    (void)damage;
    if (!g_active) return NULL;
    const ModItemDef *d = item_def_by_id(item_id);
    if (d) {
        snprintf(buf, sizeof buf, "%s/%s", d->mod, d->name);
        return buf;
    }
    /* a Lua block's item form: its block's def */
    const Item *it = item_by_id(item_id);
    const Block *b = it ? block_from_item(it) : NULL;
    for (int i = 0; b && i < g_block_def_count; i++) {
        if (g_block_defs[i]->id != b->id || g_block_defs[i]->java > 0) continue;
        snprintf(buf, sizeof buf, "%s/%s", g_block_defs[i]->mod, g_block_defs[i]->name);
        return buf;
    }
    return NULL;
}

/* item.c's two hooks for a mod item. The registry name is "<mod>:<name>", which is all the Lua side needs to find
 * the callback the mod registered. */
static int split_item_name(const struct Item *it, char *mod, size_t mod_len, const char **name) {
    const char *colon;
    if (!it || !it->name) return 0;
    colon = strchr(it->name, ':');
    if (!colon || (size_t)(colon - it->name) >= mod_len) return 0;
    memcpy(mod, it->name, (size_t)(colon - it->name));
    mod[colon - it->name] = 0;
    *name = colon + 1;
    return 1;
}

/* A Forge item's use is its Java onItemUse / onItemRightClick (forge_bridge.c); NULL without the Forge layer. */
int (*g_forge_item_use_hook)(int handle, struct Entity *player, struct World *w, int on_block,
                             int x, int y, int z, int hand, int face, float hx, float hy, float hz);

static const ModItemDef *item_def_of(const struct Item *it) { return it ? item_def_by_id(it->id) : NULL; }
int g_mods_use_hand;   /* [luaent] the hand of the item use modlua_item_use is called for */

int mods_item_use_on_block(const struct Item *it, struct Entity *player, struct World *w,
                           int x, int y, int z, int hand, int face, float hx, float hy, float hz) {
    char mod[64];
    const char *name;
    const ModItemDef *d;
    if (!g_active) return 0;
    d = item_def_of(it);
    if (d && d->java > 0) return g_forge_item_use_hook ? g_forge_item_use_hook(d->java, player, w, 1, x, y, z, hand, face, hx, hy, hz) : 0;
    if (!split_item_name(it, mod, sizeof mod, &name)) return 0;
    g_mods_use_hand = hand;   /* [luaent] the callback's e.hand and e.stack */
    return modlua_item_use(mod, name, "on_use_block", player, w, x, y, z);
}

/* r4: Item.getEntityLifespan(stack, world) for a Lua item: sc.items.register's entity_lifespan, a number or the mod's
 * function of the stack and the world (EntityItem's constructor asks, through item.c's item_entity_lifespan) */
int mods_item_entity_lifespan(const struct ItemStack *s, struct World *w, int *out) {
    char mod[64];
    const char *name;
    const struct Item *it;
    const ModItemDef *d;
    if (!g_active || !s || s->id <= 0 || !(it = item_by_id(s->id)) || !(d = item_def_of(it)) || d->java > 0) return 0;
    if (d->lifespan_fn) {
        if (!split_item_name(it, mod, sizeof mod, &name)) return 0;
        return modlua_item_lifespan(mod, name, s, w, out);
    }
    if (d->lifespan > 0) { *out = d->lifespan; return 1; }
    return 0;
}

int mods_item_right_click(const struct Item *it, struct World *w, struct Entity *player, int hand) {
    char mod[64];
    const char *name;
    const ModItemDef *d;
    if (!g_active) return 0;
    d = item_def_of(it);
    if (d && d->java > 0) return g_forge_item_use_hook ? g_forge_item_use_hook(d->java, player, w, 0, 0, 0, 0, hand, 0, 0, 0, 0) : 0;
    if (!split_item_name(it, mod, sizeof mod, &name)) return 0;
    g_mods_use_hand = hand;   /* [luaent] */
    return modlua_item_use(mod, name, "on_use", player, w, 0, 0, 0);
}

/* luareg: Loader.isModLoaded for a condition or a check of a mod's - a Lua mod that loaded, or a Forge mod's jar */
int mods_mod_present(const char *modid) {
    for (int i = 0; modid && g_active && i < g_mod_count; i++) if (g_mods[i].loaded && !strcmp(g_mods[i].id, modid)) return 1;
    for (int i = 0; modid && i < g_forge_source_count; i++) if (!strcmp(g_forge_sources[i].id, modid)) return 1;
    return 0;
}

/* advancements.h g_adv_namespaces_hook: the Forge mods' namespaces, whose jars' advancements load beside vanilla's */
/* [luaevents] CraftingHelper.loadRecipes for the Lua mods: each loaded mod's assets/<modid>/recipes/<name>.json, in load
 * order, each mod's _constants.json first; a file whose name starts with "_" is not a recipe. _factories.json names
 * Java classes, which a Lua mod has none of: its factories are sc.recipes.condition / sc.recipes.factory. */
typedef struct { char **p; int n, cap; } RecipePaths;
static void recipe_path(void *ctx, const char *path) {
    RecipePaths *l = ctx;
    if (l->n == l->cap) { l->cap = l->cap ? l->cap * 2 : 32; l->p = xrealloc(l->p, sizeof *l->p * (size_t)l->cap); }
    l->p[l->n++] = xstrdup(path);
}
static int cmp_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void mods_json_recipes(void) {
    int added = 0;
    for (int i = 0; g_active && i < g_mod_count; i++) {
        const char *id = g_mods[i].id, *err = NULL;
        size_t len;
        if (g_mods[i].loaded <= 0) continue;
        char *consts = (char *)assets_load(id, "recipes/_constants.json", &len);
        if (!crafting_json_constants(id, consts, &err)) log_warn("mods: %s: recipes/_constants.json: %s", id, err ? err : "?");
        free(consts);
        RecipePaths l = {0};
        assets_list(id, "recipes/", recipe_path, &l);
        if (l.n > 1) qsort(l.p, (size_t)l.n, sizeof l.p[0], cmp_str);
        for (int k = 0; k < l.n; k++) {
            const char *rel = l.p[k] + strlen("recipes/");
            size_t rl = strlen(rel);
            if (rl > 5 && !strcmp(rel + rl - 5, ".json") && rel[0] != '_') {
                char name[200];
                snprintf(name, sizeof name, "%.*s", (int)(rl - 5), rel);
                char *text = (char *)assets_load(id, l.p[k], &len);
                if (text) {
                    err = NULL;
                    int r = crafting_add_json(id, name, text, &err);
                    if (r < 0) log_warn("mods: parsing error loading recipe %s:%s: %s", id, name, err ? err : "?");
                    added += r > 0;
                    free(text);
                }
            } else if (!strcmp(rel, "_factories.json"))
                log_warn("mods: %s: recipes/_factories.json names Java classes; a Lua mod's factories are sc.recipes.condition and sc.recipes.factory", id);
            free(l.p[k]);
        }
        free(l.p);
    }
    crafting_json_constants("", NULL, NULL);
    if (added) log_info("mods: %d JSON crafting recipe(s) loaded from the mods' assets", added);
}

/* forge:mod_loaded: Loader.isModLoaded - a Lua mod that loaded, a Forge mod's jar, or Forge itself */
static int mods_mod_loaded(const char *modid) {
    if (!modid) return 0;
    if (!strcmp(modid, "minecraft") || !strcmp(modid, "forge") || !strcmp(modid, "FML") || !strcmp(modid, "mcp")) return 1;
    const Mod *m = mod_by_id(modid);
    if (m && m->loaded > 0) return 1;
    for (int i = 0; i < g_forge_source_count; i++) if (!strcmp(g_forge_sources[i].id, modid)) return 1;
    return 0;
}

static int forge_namespaces(const char **out, int max) {
    int n = 0;
    /* luareg: the Lua mods' assets/advancements first (they load before the Forge mods), then the Forge jars' */
    for (int i = 0; g_active && i < g_mod_count && n < max; i++) if (g_mods[i].loaded) out[n++] = g_mods[i].id;
    for (int i = 0; i < g_forge_source_count && n < max; i++) out[n++] = g_forge_sources[i].id;
    return n;
}

/* The Forge jars as the resource packs FML makes of them (assets.h, assets_set_override): a jar's own
 * assets/minecraft/<path> stands above vanilla's file, the jar added last first, as the last pack added wins. A jar
 * that holds several mods is one pack, asked once. */
static uint8_t *forge_jar_asset(void *ctx, const char *ns, const char *path, size_t *len) {
    char p[1400];
    (void)ctx;
    if (!ns || strcmp(ns, "minecraft") || strstr(path, "..")) return NULL;
    snprintf(p, sizeof p, "assets/minecraft/%s", path);
    for (int i = g_forge_source_count - 1; i >= 0; i--) {
        const Mod *m = &g_forge_sources[i];
        int again = 0;
        uint8_t *d;
        if (!m->zip) continue;
        for (int k = i + 1; k < g_forge_source_count && !again; k++) again = !strcmp(g_forge_sources[k].path, m->path);
        if (again) continue;
        if ((d = zip_read(m->zip, p, len)) != NULL) return d;
    }
    return NULL;
}

/* a file inside the jar a Forge mod came from (its mcmod.info logoFile), or NULL */
uint8_t *mods_forge_jar_file(const char *modid, const char *name, size_t *len) {
    for (int i = 0; modid && i < g_forge_source_count; i++)
        if (!strcmp(g_forge_sources[i].id, modid) && g_forge_sources[i].zip) return mod_read_file(&g_forge_sources[i], name, len);
    return NULL;
}

void mods_add_forge_source(const char *modid, const char *name, const char *jar_path) {
    Mod *m;
    if (g_forge_source_count >= MAX_FORGE_SOURCES || !modid || !jar_path) return;
    for (int i = 0; i < g_forge_source_count; i++) if (!strcmp(g_forge_sources[i].id, modid)) return;
    m = &g_forge_sources[g_forge_source_count];
    memset(m, 0, sizeof *m);
    snprintf(m->id, sizeof m->id, "%s", modid);
    snprintf(m->name, sizeof m->name, "%s", name ? name : modid);
    snprintf(m->path, sizeof m->path, "%s", jar_path);
    m->zip = zip_open(jar_path);
    if (!m->zip) { log_warn("mods: cannot read %s for %s's resources", jar_path, modid); return; }
    m->forge = 1;
    m->loaded = 1;
    g_forge_source_count++;
    /* installed by mods_load when there are Lua mods; a game with only Forge mods needs it here */
    assets_set_fallback(mod_asset_load, mod_asset_list, NULL);
    assets_set_override(forge_jar_asset, NULL);
    g_adv_namespaces_hook = forge_namespaces;
    /* the jar is a resource pack to FML: every namespace under its assets/ is found in it, not only the mod id's
     * (Xaero's minimap draws its frame from "xaerobetterpvp:gui/...") */
    {
        const Zip *z = m->zip;
        char ns[64];
        for (int k = 0; z && k < z->count; k++) {
            const char *e = z->entries[k].name, *slash;
            size_t nl;
            if (!e || strncmp(e, "assets/", 7)) continue;
            slash = strchr(e + 7, '/');
            if (!slash) continue;
            nl = (size_t)(slash - (e + 7));
            if (!nl || nl >= sizeof ns) continue;
            memcpy(ns, e + 7, nl);
            ns[nl] = 0;
            if (!strcmp(ns, "minecraft") || mod_by_id(ns)) continue;
            mods_add_forge_source(ns, name, jar_path);
        }
    }
}

/* The Forge layer's registrations arrive after blocks_init and item_init have run (forge_boot comes after them,
 * because a Forge mod's registry events need the vanilla registries to exist). This registers whatever is new
 * exactly as the first pass registered the Lua mods' - the same ids, the same classes, the same creative list -
 * and gives each new block the treatment blocks_init gave the rest (block_post_register_late). */
static void chunk_data_event(World *w, int cx, int cz, Nbt *root, int op);   /* [fgmisc] below */
static void missing_event(WorldMissing *m);                                     /* [fgmisc] below */
static const FmlHooks FML_HOOKS;
void mods_flush_late(void) {
    int first_new_block = 0;
    g_active = 1;
    g_mods_world_hook = world_event;
    g_mods_chunk_watch_hook = chunk_watch_event;
    g_mods_chunk_data_hook = chunk_data_event;   /* [fgmisc] */
    g_mods_missing_hook = missing_event;         /* [fgmisc] */
    g_fml_hooks = &FML_HOOKS;                    /* [fgmisc] a modded game is a Forge game on the wire */
    mods_install_event_hooks();                  /* [luaevents] */
    for (int i = 0; i < g_block_def_count; i++) if (g_block_defs[i]->id < 0) { first_new_block = i; break; }
    mods_register_blocks();
    for (int i = first_new_block; i < g_block_def_count; i++)
        if (g_block_defs[i]->id >= 0) block_post_register_late(g_block_defs[i]->id);
    mods_register_items();
    mods_register_entities();
}

/* =========================================================================== 5. the event bus */

typedef struct Listener {
    ModListener fn;
    void *ctx;
    int priority;
    int receive_cancelled;
    int seq;                       /* registration order, to keep equal priorities stable */
    int bus_only;                  /* the Forge layer's (mods_listen_forge): gated from MOD_EV_FIRST_GATED on */
} Listener;

#define MAX_LISTENERS 128
static Listener g_listeners[MOD_EV_COUNT][MAX_LISTENERS];
static int g_listener_count[MOD_EV_COUNT];
static int g_listener_seq;

/* An event type with any listener but the Forge layer's needs the tick lock as well as the bus lock (mods_lock):
 * the Lua runtime's listeners run Lua code, and a listener nobody declared bus-only is treated as one that may. */
static unsigned char g_listener_lua[MOD_EV_COUNT];

/* Whether the Forge layer's listener wants an event of the type now (mods_forge_gate): always for the types before
 * MOD_EV_FIRST_GATED, and for the rest while a Forge handler listens for the event's class. An event whose only
 * listener is a closed gate is not dispatched at all - no lock, no call. */
static volatile unsigned char g_forge_gate[MOD_EV_COUNT];

void mods_forge_gate(int type, int on) {
    if (type >= MOD_EV_FIRST_GATED && type < MOD_EV_COUNT) g_forge_gate[type] = (unsigned char)(on != 0);
}

static int gate_open(int type, const Listener *l) {
    return !l->bus_only || type < MOD_EV_FIRST_GATED || g_forge_gate[type];
}

int mods_listened(int type) {
    if (!g_active || type < 0 || type >= MOD_EV_COUNT || !g_listener_count[type]) return 0;
    if (g_listener_lua[type] || type < MOD_EV_FIRST_GATED) return 1;
    return g_forge_gate[type] != 0;
}

void mods_event_stacks_free(ModEvent *ev) {
    for (int i = 0; ev->stacks && i < ev->nstacks; i++) stack_free(&ev->stacks[i]);
    free(ev->stacks);
    ev->stacks = NULL;
    ev->nstacks = 0;
}

void mods_event_lines_free(ModEvent *ev) {
    for (int i = 0; ev->lines && i < ev->nlines; i++) free(ev->lines[i]);
    free(ev->lines);
    ev->lines = NULL;
    ev->nlines = 0;
}

void mods_event_lines_set(ModEvent *ev, char **lines, int n) {
    if (lines == ev->lines) { ev->nlines = n; return; }
    mods_event_lines_free(ev);
    ev->lines = lines;
    ev->nlines = lines ? n : 0;
}

void mods_event_stacks_set(ModEvent *ev, ItemStack *st, int n) {
    if (st == ev->stacks) { ev->nstacks = n; return; }
    mods_event_stacks_free(ev);
    ev->stacks = st;
    ev->nstacks = st ? n : 0;
}

static void add_listener(int type, int priority, int receive_cancelled, ModListener fn, void *ctx, int bus_only);

void mods_listen(int type, int priority, int receive_cancelled, ModListener fn, void *ctx) {
    add_listener(type, priority, receive_cancelled, fn, ctx, 0);
}

/* the Forge layer's own listener, which reaches only the Java side and the world of its own thread */
void mods_listen_forge(int type, int priority, int receive_cancelled, ModListener fn, void *ctx) {
    add_listener(type, priority, receive_cancelled, fn, ctx, 1);
}

static void add_listener(int type, int priority, int receive_cancelled, ModListener fn, void *ctx, int bus_only) {
    int n;
    int i;
    if (type < 0 || type >= MOD_EV_COUNT) return;
    if (priority < 0 || priority >= MOD_PRIO_COUNT) priority = MOD_PRIO_NORMAL;
    n = g_listener_count[type];
    if (n >= MAX_LISTENERS) { log_warn("mods: too many listeners for event %d", type); return; }
    /* insertion sort by (priority, registration order): Forge delivers HIGHEST first, and within one priority in
     * the order the handlers were registered */
    for (i = n; i > 0 && g_listeners[type][i - 1].priority > priority; i--)
        g_listeners[type][i] = g_listeners[type][i - 1];
    g_listeners[type][i].fn = fn;
    g_listeners[type][i].ctx = ctx;
    g_listeners[type][i].priority = priority;
    g_listeners[type][i].receive_cancelled = receive_cancelled;
    g_listeners[type][i].seq = g_listener_seq++;
    g_listeners[type][i].bus_only = bus_only;
    g_listener_count[type] = n + 1;
    if (!bus_only) g_listener_lua[type] = 1;
}

void mods_listeners_clear(void) {
    memset(g_listener_count, 0, sizeof g_listener_count);
    memset(g_listener_lua, 0, sizeof g_listener_lua);
    g_listener_seq = 0;
}

int mods_fire(ModEvent *ev) {
    int n;
    if (!g_active || ev->type < 0 || ev->type >= MOD_EV_COUNT) return 1;
    n = g_listener_count[ev->type];
    if (!n || !mods_listened(ev->type)) return 1;
    /* The threading rule. The integrated server runs on a thread of its own, and its events (a block broken, a
     * player joining) reach the bus there; the listeners - the Lua state, the Java side - are not reentrant across
     * threads, so a whole dispatch holds the bus lock (mods_lock), and the other thread waits for it. The lock is
     * recursive: a listener may fire an event of its own. An event no Lua handler listens to needs only the bus
     * lock and not the server's tick (mods_lock_forge; see the tick lock below). */
    if (g_listener_lua[ev->type]) mods_lock();
    else mods_lock_forge();
    for (int i = 0; i < n; i++) {
        if (ev->cancelled && !g_listeners[ev->type][i].receive_cancelled) continue;
        if (!gate_open(ev->type, &g_listeners[ev->type][i])) continue;
        g_listeners[ev->type][i].fn(g_listeners[ev->type][i].ctx, ev);
        /* Forge's Event.setCanceled throws on an event that is not cancellable; here the flag is simply not
         * honoured, so a listener that sets it on a tick event is a mistake with no consequences. */
        if (!ev->cancellable) ev->cancelled = 0;
    }
    mods_unlock();
    return !ev->cancelled;
}

/* Two locks (mods.h, THREADING).
 *
 * The BUS LOCK serialises every call into the mods' code - the Lua state and the Java side are one thread at a time
 * - and is held for the length of one call: an event dispatch, a hook, a drawing pass.
 *
 * The TICK LOCK is what the integrated server's thread holds across each whole tick when Lua mods are loaded
 * (server_net.c): a Lua handler on the client's thread - the tick event, sc.schedule, drawing, key bindings - reads
 * and changes the server's worlds through the sc.* API, and must never see one in the middle of a tick. So an entry
 * that can run Lua (mods_lock) takes the tick lock before the bus lock on the client's thread; the server's thread
 * already holds it. An entry that cannot - the Forge layer's calls, which reach only the world of their own side
 * (forge_bridge.c, THREADING), and events no Lua handler listens to - takes the bus lock alone (mods_lock_forge),
 * and so no longer waits for the server's tick. Before the split one lock was both, and every Forge drawing pass of
 * the client's frame waited out whatever was left of the server's tick.
 *
 * Order: tick lock, then bus lock. A thread in a bus-only section that reaches Lua (a Forge callback that fires an
 * event a Lua handler listens to) lets the bus lock go, takes the tick lock and then the bus lock back at the same
 * depth, so no thread ever waits for the tick lock while holding the bus lock; the tick lock is then released when
 * the bus depth drops below the level that took it. */
#ifdef _WIN32
typedef DWORD LockOwner;
static LockOwner self_id(void) { return GetCurrentThreadId(); }
static int same_id(LockOwner a, LockOwner b) { return a == b; }
#else
typedef pthread_t LockOwner;
static LockOwner self_id(void) { return pthread_self(); }
static int same_id(LockOwner a, LockOwner b) { return pthread_equal(a, b); }
#endif

static NetMutex *g_bus_mutex;
static volatile int g_bus_depth;
static volatile LockOwner g_bus_owner;
static int bus_mine(void) { return g_bus_depth > 0 && same_id(g_bus_owner, self_id()); }

static NetMutex *g_tick_mutex;
static volatile int g_tick_depth;
static volatile LockOwner g_tick_owner;
static int tick_mine(void) { return g_tick_depth > 0 && same_id(g_tick_owner, self_id()); }
static volatile int g_tick_in_use;          /* the server thread holds it across its ticks (mods_tick_set_in_use) */
static SC_THREAD_LOCAL int g_tick_mark;            /* this thread took the tick lock for bus depth >= g_tick_mark (0: not so) */

/* threads blocked on the tick lock right now: the server lets one in between two ticks and between two chunks it
 * generates (mods_lock_yield) */
static volatile int g_tick_waiters;

/* SC_TICKLOG: how long the client's thread waited for either lock (mods_lock_client_waits) */
static int g_bus_stats = -1;
static double g_bus_wait_s, g_bus_wait_max_s;
static int g_bus_wait_n;

void mods_lock_client_waits(double *total_s, double *max_s, int *count) {
    *total_s = g_bus_wait_s; *max_s = g_bus_wait_max_s; *count = g_bus_wait_n;
    g_bus_wait_s = g_bus_wait_max_s = 0.0;
    g_bus_wait_n = 0;
}

static double wait_begin(void) {
    if (g_bus_stats < 0) g_bus_stats = getenv("SC_TICKLOG") != NULL;
    return g_bus_stats ? net_time() : 0.0;
}

static void wait_end(double t0) {
    if (!g_bus_stats || !thread_is_client()) return;
    double d = net_time() - t0;
    g_bus_wait_s += d;
    g_bus_wait_n++;
    if (d > g_bus_wait_max_s) g_bus_wait_max_s = d;
}

/* SC_JNILOG=1: every five seconds, each call site that entered the mods' code (the function that called mods_lock or
 * mods_lock_forge - for the Forge layer, one crossing into the JVM each), per thread: entries per second, the time
 * the outermost entries held the bus lock and the time they waited for it. All of it is updated with the bus lock
 * held, so the two threads never race on it. Off, the cost is one branch per entry. */
#define JL_SITES 256
typedef struct { const char *site; int n[2]; double held[2], wait[2]; } JniSite;
static JniSite g_jl[JL_SITES];
static int g_jl_count, g_jl_on = -1;
static double g_jl_window;
static SC_THREAD_LOCAL const char *t_jl_site;      /* the outermost entry's site, while this thread holds the bus lock */
static int g_jl_gen_yields, g_jl_gen_refused; /* mods_gen_yield_point's, in the window, and the ones its check refused */
static SC_THREAD_LOCAL double t_jl_t0;

static int jl_enabled(void) {
    if (g_jl_on < 0) g_jl_on = getenv("SC_JNILOG") != NULL;
    return g_jl_on;
}

static JniSite *jl_site(const char *site) {
    for (int i = 0; i < g_jl_count; i++) if (g_jl[i].site == site) return &g_jl[i];
    if (g_jl_count == JL_SITES) return NULL;
    g_jl[g_jl_count].site = site;
    return &g_jl[g_jl_count++];
}

static int jl_cmp(const void *a, const void *b) {
    const JniSite *x = a, *y = b;
    double hx = x->held[0] + x->held[1] + x->wait[0], hy = y->held[0] + y->held[1] + y->wait[0];
    return hx < hy ? 1 : hx > hy ? -1 : 0;
}

static void jl_report(double now) {
    double secs = now - g_jl_window;
    int total[2] = {0, 0};
    double held[2] = {0, 0}, wait[2] = {0, 0};
    qsort(g_jl, (size_t)g_jl_count, sizeof g_jl[0], jl_cmp);
    for (int i = 0; i < g_jl_count; i++)
        for (int t = 0; t < 2; t++) { total[t] += g_jl[i].n[t]; held[t] += g_jl[i].held[t]; wait[t] += g_jl[i].wait[t]; }
    log_info("jnilog: %.1fs | client %.0f/s held %.1f ms/s waited %.1f ms/s | server %.0f/s held %.1f ms/s waited %.1f ms/s"
             " | worldgen let the client in %.1f/s (refused %.1f/s)", secs, total[0] / secs, held[0] / secs * 1e3,
             wait[0] / secs * 1e3, total[1] / secs, held[1] / secs * 1e3, wait[1] / secs * 1e3, g_jl_gen_yields / secs,
             g_jl_gen_refused / secs);
    g_jl_gen_yields = g_jl_gen_refused = 0;
    for (int i = 0; i < g_jl_count && i < 24; i++) {
        JniSite *j = &g_jl[i];
        if (!j->n[0] && !j->n[1]) continue;
        log_info("jnilog:   %-28s client %8.1f/s %7.2f ms/s wait %7.2f | server %8.1f/s %7.2f ms/s wait %7.2f", j->site,
                 j->n[0] / secs, j->held[0] / secs * 1e3, j->wait[0] / secs * 1e3, j->n[1] / secs, j->held[1] / secs * 1e3,
                 j->wait[1] / secs * 1e3);
    }
    for (int i = 0; i < g_jl_count; i++) {
        memset(g_jl[i].n, 0, sizeof g_jl[i].n);
        memset(g_jl[i].held, 0, sizeof g_jl[i].held);
        memset(g_jl[i].wait, 0, sizeof g_jl[i].wait);
    }
    g_jl_window = now;
}

/* an entry at site has the bus lock (outer: it took it, waiting from t_wait0) */
static void jl_enter(const char *site, int outer, double t_wait0) {
    JniSite *j = jl_site(site);
    int t = thread_is_client() ? 0 : 1;
    if (!j) return;
    j->n[t]++;
    if (!outer) return;
    t_jl_site = site;
    t_jl_t0 = net_time();
    j->wait[t] += t_jl_t0 - t_wait0;
}

/* the outermost entry lets the bus lock go */
static void jl_leave(void) {
    double now = net_time();
    JniSite *j = t_jl_site ? jl_site(t_jl_site) : NULL;
    if (j) j->held[thread_is_client() ? 0 : 1] += now - t_jl_t0;
    t_jl_site = NULL;
    if (g_jl_window == 0.0) g_jl_window = now;
    else if (now - g_jl_window >= 5.0) jl_report(now);
}

/* threads blocked on the bus lock right now: the server's thread lets one in at a point inside a mod's long worldgen
 * call (mods_gen_yield_point) */
static volatile int g_bus_waiters;

static void bus_acquire(int depth) {
    if (!g_bus_mutex) g_bus_mutex = net_mutex_new();
    double t0 = wait_begin();
    if (!net_mutex_trylock(g_bus_mutex)) {
        sc_atomic_add_fetch(&g_bus_waiters, 1, SC_ATOMIC_SEQ_CST);
        net_mutex_lock(g_bus_mutex);
        sc_atomic_sub_fetch(&g_bus_waiters, 1, SC_ATOMIC_SEQ_CST);
    }
    wait_end(t0);
    g_bus_owner = self_id();
    g_bus_depth = depth;
}

/* how long the client's thread has waited for the tick lock since mods_tick_lock_waited last asked */
static double g_client_tick_wait;

static void tick_acquire(int depth) {
    if (!g_tick_mutex) g_tick_mutex = net_mutex_new();
    if (!net_mutex_trylock(g_tick_mutex)) {
        double t0 = wait_begin(), c0 = thread_is_client() ? net_time() : 0.0;
        sc_atomic_add_fetch(&g_tick_waiters, 1, SC_ATOMIC_SEQ_CST);
        net_mutex_lock(g_tick_mutex);
        sc_atomic_sub_fetch(&g_tick_waiters, 1, SC_ATOMIC_SEQ_CST);
        wait_end(t0);
        if (c0 > 0.0) g_client_tick_wait += net_time() - c0;
    }
    g_tick_owner = self_id();
    g_tick_depth = depth;
}

double mods_tick_lock_waited(void) {
    double w = g_client_tick_wait;
    g_client_tick_wait = 0.0;
    return w;
}

static void tick_release_all(void) {
    g_tick_depth = 0;
    net_mutex_unlock(g_tick_mutex);
}

void mods_lock_forge_at(const char *site) {
    if (bus_mine()) { g_bus_depth++; if (g_jl_on > 0) jl_enter(site, 0, 0.0); return; }
    double t0 = jl_enabled() ? net_time() : 0.0;
    bus_acquire(1);
    if (g_jl_on > 0) jl_enter(site, 1, t0);
}

void mods_lock_at(const char *site) {
    if (!g_tick_in_use || tick_mine()) { mods_lock_forge_at(site); return; }
    double t0 = jl_enabled() ? net_time() : 0.0;
    if (bus_mine()) {
        /* inside a bus-only section: never wait for the tick lock with the bus lock held */
        int depth = g_bus_depth;
        g_bus_depth = 0;
        net_mutex_unlock(g_bus_mutex);
        tick_acquire(1);
        bus_acquire(depth + 1);
        g_tick_mark = depth + 1;
        if (g_jl_on > 0) jl_enter(site, 0, 0.0);
        return;
    }
    tick_acquire(1);
    bus_acquire(1);
    g_tick_mark = 1;
    if (g_jl_on > 0) jl_enter(site, 1, t0);
}

void mods_unlock(void) {
    if (!bus_mine()) return;
    --g_bus_depth;
    if (g_tick_mark && g_bus_depth < g_tick_mark && tick_mine()) { g_tick_mark = 0; tick_release_all(); }
    if (g_bus_depth == 0) {
        if (g_jl_on > 0 && t_jl_site) jl_leave();
        net_mutex_unlock(g_bus_mutex);
    }
}

int mods_lock_try_at(const char *site) {
    if (bus_mine() || tick_mine()) { mods_lock_at(site); return 1; }
    if (!g_bus_mutex) return 0;                /* made by mods_tick_set_in_use before a second thread exists */
    if (g_tick_in_use) {
        if (!g_tick_mutex || !net_mutex_trylock(g_tick_mutex)) return 0;
        g_tick_owner = self_id();
        g_tick_depth = 1;
        if (!net_mutex_trylock(g_bus_mutex)) { tick_release_all(); return 0; }
        g_bus_owner = self_id();
        g_bus_depth = 1;
        g_tick_mark = 1;
        if (jl_enabled()) jl_enter(site, 1, net_time());
        return 1;
    }
    return mods_lock_forge_try_at(site);
}

int mods_lock_forge_try_at(const char *site) {
    if (bus_mine()) { mods_lock_forge_at(site); return 1; }
    if (!g_bus_mutex || !net_mutex_trylock(g_bus_mutex)) return 0;
    g_bus_owner = self_id();
    g_bus_depth = 1;
    if (jl_enabled()) jl_enter(site, 1, net_time());
    return 1;
}

/* the server's thread, around everything it runs while Lua mods are loaded (server_net.c) */
void mods_tick_set_in_use(int on) {
    if (!g_bus_mutex) g_bus_mutex = net_mutex_new();     /* made here, before the second thread exists */
    if (!g_tick_mutex) g_tick_mutex = net_mutex_new();
    g_tick_in_use = on;
}

void mods_tick_hold(void) {
    if (tick_mine()) { g_tick_depth++; return; }
    tick_acquire(1);
}

void mods_tick_release(void) {
    if (!tick_mine()) return;
    if (--g_tick_depth == 0) net_mutex_unlock(g_tick_mutex);
}

/* The mutex is not fair: a thread that unlocks and at once locks again can starve one that is waiting. So a holder
 * of the outermost tick lock that means to keep it checks for a waiter, and if there is one steps aside - and stays
 * aside for the rest of the waiter's turn. The client's frame takes the lock more than once (the start and the end
 * of each of its ticks, then the Lua mods' drawing callbacks), and a server that took it back after the first would
 * make each of the others wait out another piece of its tick; so the turn lasts until the client has done what it
 * needs the lock for this frame - game.c ends it (mods_lock_turn_end) once the drawing callbacks are recorded,
 * before the frame is drawn, and again after the swap - and at most BUS_TURN_MAX_S in case the waiter was some
 * other thread, or the ticks are slow ones. A turn that lasted until the frame was on screen kept a server that was
 * generating terrain standing idle for most of every frame (the performance chapter has the numbers). Never with the
 * bus lock held: the thread let in may need it. */
#define BUS_TURN_MAX_S 0.025
static volatile int g_bus_turn;

void mods_lock_yield(void) {
    double start;
    if (!tick_mine() || g_tick_depth != 1 || bus_mine() || !sc_atomic_load_n(&g_tick_waiters, SC_ATOMIC_SEQ_CST)) return;
    g_bus_turn = 1;
    tick_release_all();
    start = net_time();
    for (int i = 0; (sc_atomic_load_n(&g_tick_waiters, SC_ATOMIC_SEQ_CST) > 0 || g_bus_turn) && net_time() - start < BUS_TURN_MAX_S; i++)
        net_sleep_ms(i < 50 ? 0 : 1);
    g_bus_turn = 0;
    tick_acquire(1);
}

void mods_lock_turn_end(void) { g_bus_turn = 0; }

/* A MOD'S WORLDGEN, LET INTO. A Forge mod's chunk generator and populator are one call into the JVM each, and the
 * server's thread holds the bus lock for the whole of it: tens of milliseconds a chunk for the Twilight Forest's
 * populate (its trees, its hollow hills). Every Forge call of the client's frame - the sky, the fog, the mods'
 * drawing, a chunk's models - waited out whatever was left of it, several times a frame. So the call is let into
 * while it runs, at its calls back into the engine's world (mods_gen_yield_point, from the natives a populator
 * calls for every block it reads and writes): when the client's thread is waiting for the bus lock, the server's
 * lets it go there and takes it back once the client has had it.
 *
 * Why that is safe. The client's Forge calls take the bus lock alone, never the tick lock, which the server's thread
 * keeps: the Lua state, and with it every handler that may look at the server's worlds, stays shut out, so a world
 * half populated is never seen by anything but the mod's own server-side code. The Forge layer's calls reach only
 * the world of their own side (forge_bridge.c, THREADING), and the Java side's per-side state is per thread
 * (Host.logicalServer); what the client's Java does while the server's is stopped inside a native is one of the
 * orders the two threads run in under Forge itself, where they run at once. What would not be safe is a Java monitor
 * the stopped thread holds and the client's code then asks for - the client would wait for the server's thread,
 * which waits for the bus lock the client has - so the layer's check must pass (g_mods_gen_yield_ok_hook,
 * forge_bridge.c gen_yield_ok: no static initialiser, class loader or class of the layer's own, whose locks the
 * client's calls take, on the Java stack), and without the hook there is no yield at all. And only at the depth the
 * worldgen call itself holds the lock: a callback the mod's code set off (a block's onBlockAdded, an event) is never
 * stopped in the middle. The C side of the stopped thread is in its own server world's code, which the client's
 * calls never touch, and with Lua mods loaded it keeps the tick lock throughout. */
static SC_THREAD_LOCAL int t_gen_depth;          /* the bus depth of this thread's innermost mod worldgen call (0: none) */
int (*g_mods_gen_yield_ok_hook)(void);

int mods_gen_begin(void) {
    int saved = t_gen_depth;
    if (bus_mine()) t_gen_depth = g_bus_depth;
    return saved;
}

void mods_gen_end(int saved) { t_gen_depth = saved; }

/* the longest the server's thread waits for a waiter to take the lock it let go (the waiter is woken by the unlock) */
#define GEN_YIELD_MAX_S 0.002

void mods_gen_yield_point(void) {
    if (!t_gen_depth || !sc_atomic_load_n(&g_bus_waiters, SC_ATOMIC_SEQ_CST)) return;
    if (!bus_mine() || g_bus_depth != t_gen_depth || thread_is_client()) return;
    if (!g_mods_gen_yield_ok_hook || !g_mods_gen_yield_ok_hook()) { if (g_jl_on > 0) g_jl_gen_refused++; return; }
    int depth = g_bus_depth;
    const char *site = t_jl_site;
    double now = net_time();
    if (g_jl_on > 0) {
        JniSite *j = site ? jl_site(site) : NULL;
        if (j) j->held[1] += now - t_jl_t0;
        g_jl_gen_yields++;
    }
    g_bus_depth = 0;
    net_mutex_unlock(g_bus_mutex);
    while (sc_atomic_load_n(&g_bus_waiters, SC_ATOMIC_SEQ_CST) > 0 && net_time() - now < GEN_YIELD_MAX_S) net_sleep_ms(0);
    bus_acquire(depth);
    if (site) t_jl_t0 = net_time();
}

/* The calling thread lets go of both locks however deep it holds them, and later takes them back to those depths:
 * for a thread about to wait for another that may be blocked on one (server_thread_stop joining the server thread).
 * The value packs the bus depth with the tick mark. */
int mods_lock_release_all(void) {
    int depth = 0, mark = 0;
    if (bus_mine()) {
        depth = g_bus_depth;
        g_bus_depth = 0;
        net_mutex_unlock(g_bus_mutex);
    }
    if (g_tick_mark && tick_mine()) {
        mark = g_tick_mark;
        g_tick_mark = 0;
        tick_release_all();
    }
    return depth | mark << 16;
}

void mods_lock_restore(int packed) {
    int depth = packed & 0xFFFF, mark = packed >> 16;
    if (mark) { tick_acquire(1); g_tick_mark = mark; }
    if (depth > 0) bus_acquire(depth);
}

static void world_event(struct World *w, int what) {
    ModEvent ev;
    if (!g_active || !w) return;
    memset(&ev, 0, sizeof ev);
    ev.type = what == 0 ? MOD_EV_WORLD_LOAD : what == 1 ? MOD_EV_WORLD_SAVE : MOD_EV_WORLD_UNLOAD;
    ev.w = w;
    mods_fire(&ev);
}

static void chunk_watch_event(struct World *w, Entity *player, int cx, int cz, int watch) {
    ModEvent ev;
    if (!g_active || !w || !player) return;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_CHUNK_WATCH;
    ev.w = w;
    ev.entity = player;
    ev.x = cx;
    ev.z = cz;
    ev.i0 = watch;
    mods_fire(&ev);
}

void mods_event_key_input(int code, int down) {
    ModEvent ev;
    if (!g_active) return;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_KEY_INPUT;
    ev.i0 = code;
    ev.i1 = down;
    mods_fire(&ev);
}

static int key_ok(int h) { return h >= 0 && h < g_options.key_count; }
int mods_key_register(const char *name, const char *category, int default_code, const char *owner) {
    return options_key_add(&g_options, name, category, default_code, owner);
}
int mods_key_is_down(int h) { return key_ok(h) && g_options.keys[h].pressed; }
int mods_key_consume(int h) { return key_ok(h) && key_is_pressed(&g_options, (KeyBindId)h); }
int mods_key_code(int h) { return key_ok(h) ? g_options.keys[h].code : 0; }
void mods_key_set_code(int h, int code) { if (key_ok(h)) g_options.keys[h].code = code; }
const char *mods_key_name(int h) { return key_ok(h) ? g_options.keys[h].name : NULL; }
const char *mods_key_category(int h) { return key_ok(h) ? g_options.keys[h].category : NULL; }

static void client_player_tick(int phase);   /* [luaevents] below */
static void server_players_tick(struct World *w);
static void biome_colors_forget(void);

void mods_event_tick(int phase) {
    ModEvent ev;
    if (!g_active) return;
    if (phase == 0) biome_colors_forget();   /* [luaevents] the colours are asked again each tick, as Forge's are */
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_TICK;
    ev.i0 = phase;
    mods_fire(&ev);
    client_player_tick(phase);   /* [luaevents] the client's PlayerTickEvent, after ClientTickEvent (Events.java) */
}

void mods_event_server_tick(int phase) {
    ModEvent ev;
    if (!g_active) return;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_SERVER_TICK;
    ev.i0 = phase;
    mods_fire(&ev);
}

void mods_event_world_tick(struct World *w, int phase) {
    ModEvent ev;
    if (!g_active) return;
    if (phase == 1) server_players_tick(w);   /* [luaevents] each of its players' PlayerTickEvent, start and end */
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_WORLD_TICK;
    ev.w = w;
    ev.i0 = phase;
    mods_fire(&ev);
}

int mods_event_block_break(struct World *w, struct Entity *breaker, int x, int y, int z, uint32_t state) {
    ModEvent ev;
    if (!g_active) return 1;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_BLOCK_BREAK;
    ev.cancellable = 1;
    ev.w = w;
    ev.entity = breaker;
    ev.x = x; ev.y = y; ev.z = z;
    ev.i0 = (int)state;
    return mods_fire(&ev);
}

int mods_event_block_place(struct World *w, struct Entity *placer, int x, int y, int z, int item_id) {
    ModEvent ev;
    if (!g_active) return 1;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_BLOCK_PLACE;
    ev.cancellable = 1;
    ev.w = w;
    ev.entity = placer;
    ev.x = x; ev.y = y; ev.z = z;
    ev.i0 = item_id;
    return mods_fire(&ev);
}

void mods_event_player_join(const char *name) {
    ModEvent ev;
    if (!g_active) return;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_PLAYER_JOIN;
    ev.s0 = name;
    mods_fire(&ev);
}

int mods_event_chat_ex(const char *sender, const char *message, char **out, char **component) {
    ModEvent ev;
    int ok;
    if (out) *out = NULL;
    if (component) *component = NULL;
    if (!g_active) return 1;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_CHAT;
    ev.cancellable = 1;
    ev.s0 = sender;
    ev.s1 = message;
    ok = mods_fire(&ev);
    if (out && ok) *out = ev.replacement;
    else free(ev.replacement);
    if (component && ok) *component = ev.component;
    else free(ev.component);
    return ok;
}

int mods_event_chat(const char *sender, const char *message, char **out) {
    return mods_event_chat_ex(sender, message, out, NULL);
}

/* The rest of the events. Each is inert with no mod loaded (one load and a branch) and fills in what its Forge
 * counterpart carries; the Lua side turns entities into tables (mod_lua.c, push_entity). */
static void fire_plain(int type, const char *s0, struct Entity *e, int i0, int i1) {
    ModEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.type = type;
    ev.s0 = s0;
    ev.entity = e;
    ev.i0 = i0;
    ev.i1 = i1;
    mods_fire(&ev);
}

void mods_event_player_leave(const char *name, struct Entity *player) {
    if (g_active) fire_plain(MOD_EV_PLAYER_LEAVE, name, player, 0, 0);
}

void mods_event_player_respawn(const char *name, struct Entity *player, int end_exit) {
    if (g_active) fire_plain(MOD_EV_PLAYER_RESPAWN, name, player, end_exit, 0);
}

void mods_event_dimension_change(const char *name, struct Entity *player, int from, int to) {
    if (g_active) fire_plain(MOD_EV_DIMENSION_CHANGE, name, player, from, to);
}

void mods_event_item_crafted(struct Entity *player, int item_id, int count) {
    if (g_active) fire_plain(MOD_EV_ITEM_CRAFTED, NULL, player, item_id, count);
}

void mods_event_item_smelted(struct Entity *player, int item_id, int count) {
    if (g_active) fire_plain(MOD_EV_ITEM_SMELTED, NULL, player, item_id, count);
}

/* FML's server lifecycle where the Forge layer posts it (Events.java: the three of a start together once the server
 * is up, the two of a stop together before its thread ends): AboutToStart, Starting, Started; Stopping, Stopped */
void mods_event_server(int started, const char *world_name) {
    if (!g_active) return;
    if (started) {
        fire_plain(MOD_EV_SERVER_ABOUT_TO_START, world_name, NULL, 0, 0);   /* [luaevents] */
        fire_plain(MOD_EV_SERVER_STARTING, world_name, NULL, 0, 0);         /* [luaevents] */
        fire_plain(MOD_EV_SERVER_START, world_name, NULL, 0, 0);
    } else {
        fire_plain(MOD_EV_SERVER_STOP, world_name, NULL, 0, 0);
        fire_plain(MOD_EV_SERVER_STOPPED, world_name, NULL, 0, 0);          /* [luaevents] */
    }
}

int mods_event_entity_death_by(struct Entity *e, const char *damage_type, struct Entity *killer, struct Entity *immediate) {
    ModEvent ev;
    if (!g_active) return 1;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_ENTITY_DEATH;
    ev.cancellable = 1;
    ev.entity = e;
    ev.other = killer;
    ev.s0 = damage_type;
    ev.i1 = immediate ? immediate->id + 1 : 0;
    return mods_fire(&ev);
}

int mods_event_entity_attacked_by(struct Entity *e, const char *damage_type, struct Entity *source,
                                  struct Entity *immediate, float amount) {
    ModEvent ev;
    if (!g_active) return 1;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_ENTITY_ATTACKED;
    ev.cancellable = 1;
    ev.entity = e;
    ev.other = source;
    ev.s0 = damage_type;
    ev.f0 = amount;
    ev.i1 = immediate ? immediate->id + 1 : 0;
    return mods_fire(&ev);
}

int mods_event_entity_hurt(struct Entity *e, const char *damage_type, struct Entity *source, float *amount) {
    return mods_event_entity_hurt_by(e, damage_type, source, NULL, amount);
}

int mods_event_entity_hurt_by(struct Entity *e, const char *damage_type, struct Entity *source, struct Entity *immediate,
                              float *amount) {
    ModEvent ev;
    int ok;
    if (!g_active) return 1;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_ENTITY_HURT;
    ev.cancellable = 1;
    ev.entity = e;
    ev.other = source;
    ev.s0 = damage_type;
    ev.f0 = *amount;
    ev.i1 = immediate ? immediate->id + 1 : 0;
    ok = mods_fire(&ev);
    if (ok) *amount = ev.f0;
    return ok;
}

int mods_event_entity_spawn(struct World *w, struct Entity *e) {
    ModEvent ev;
    if (!g_active) return 1;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_ENTITY_SPAWN;
    ev.cancellable = 1;
    ev.w = w;
    ev.entity = e;
    return mods_fire(&ev);
}

int mods_event_item_use(struct World *w, struct Entity *player, int item_id, int hand) {
    ModEvent ev;
    if (!g_active) return 1;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_ITEM_USE;
    ev.cancellable = 1;
    ev.w = w;
    ev.entity = player;
    ev.i0 = item_id;
    ev.i1 = hand;
    return mods_fire(&ev);
}

int mods_event_block_interact_ex(struct World *w, struct Entity *player, int x, int y, int z, uint32_t state, int face, int *deny) {
    ModEvent ev;
    int r;
    *deny = 0;
    if (!g_active) return 1;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_BLOCK_INTERACT;
    ev.cancellable = 1;
    ev.w = w;
    ev.entity = player;
    ev.x = x; ev.y = y; ev.z = z;
    ev.i0 = (int)state;
    ev.i1 = face;
    r = mods_fire(&ev);
    *deny = ev.result;
    return r;
}

int mods_event_attack_entity(struct World *w, struct Entity *player, struct Entity *target) {
    ModEvent ev;
    if (!g_active) return 1;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_ATTACK_ENTITY;
    ev.cancellable = 1;
    ev.w = w;
    ev.entity = player;
    ev.other = target;
    return mods_fire(&ev);
}

int mods_event_item_pickup(struct World *w, struct Entity *player, struct Entity *item, int item_id, int count) {
    ModEvent ev;
    if (!g_active) return 1;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_ITEM_PICKUP;
    ev.cancellable = 1;
    ev.w = w;
    ev.entity = player;
    ev.other = item;
    ev.i0 = item_id;
    ev.i1 = count;
    return mods_fire(&ev);
}

int mods_event_explosion(struct World *w, struct Entity *exploder, double x, double y, double z, float strength) {
    ModEvent ev;
    if (!g_active) return 1;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_EXPLOSION;
    ev.cancellable = 1;
    ev.w = w;
    ev.entity = exploder;
    ev.x = (int)floor(x); ev.y = (int)floor(y); ev.z = (int)floor(z);
    ev.f0 = strength;
    return mods_fire(&ev);
}

int mods_event_command(const char *sender, const char *line) {
    ModEvent ev;
    if (!g_active) return 1;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_COMMAND;
    ev.cancellable = 1;
    ev.s0 = sender;
    ev.s1 = line;
    return mods_fire(&ev);
}

/* ---- the events from MOD_EV_LIVING_UPDATE on. Each starts with mods_listened, so with nobody listening a call
 * costs a load and a branch and makes nothing. */

static void ev_init(ModEvent *ev, int type, int cancellable, struct World *w, struct Entity *e, struct Entity *other) {
    memset(ev, 0, sizeof *ev);
    ev->type = type;
    ev->cancellable = cancellable;
    ev->w = w ? w : e ? e->world : NULL;
    ev->entity = e;
    ev->other = other;
}

int mods_event_living_update(struct Entity *e) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_LIVING_UPDATE) || !e) return 1;
    ev_init(&ev, MOD_EV_LIVING_UPDATE, 1, NULL, e, NULL);
    return mods_fire(&ev);
}

void mods_event_living_jump(struct Entity *e) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_LIVING_JUMP) || !e) return;
    ev_init(&ev, MOD_EV_LIVING_JUMP, 0, NULL, e, NULL);
    mods_fire(&ev);
}

int mods_event_living_fall(struct Entity *e, float *distance, float *multiplier) {
    ModEvent ev;
    int ok;
    if (!mods_listened(MOD_EV_LIVING_FALL) || !e) return 1;
    ev_init(&ev, MOD_EV_LIVING_FALL, 1, NULL, e, NULL);
    ev.f0 = *distance;
    ev.f1 = *multiplier;
    ok = mods_fire(&ev);
    if (ok) { *distance = ev.f0; *multiplier = ev.f1; }
    return ok;
}

/* a stack list through an event: taken over, handed to the listeners, given back as they left it */
static int fire_stacks(ModEvent *ev, ItemStack **drops, int *n) {
    int ok;
    ev->stacks = *drops;
    ev->nstacks = *n;
    ok = mods_fire(ev);
    if (!ok) mods_event_stacks_free(ev);
    *drops = ev->stacks;
    *n = ev->nstacks;
    return ok;
}

int mods_event_living_drops(struct Entity *e, const char *damage_type, struct Entity *source, int looting,
                            int recently_hit, ItemStack **drops, int *n) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_LIVING_DROPS) || !e) return 1;
    ev_init(&ev, MOD_EV_LIVING_DROPS, 1, NULL, e, source);
    ev.s0 = damage_type;
    ev.i0 = looting;
    ev.i1 = recently_hit;
    return fire_stacks(&ev, drops, n);
}

int mods_event_living_xp_drop(struct Entity *e, struct Entity *player, int *xp) {
    ModEvent ev;
    int ok;
    if (!mods_listened(MOD_EV_LIVING_XP_DROP) || !e) return 1;
    ev_init(&ev, MOD_EV_LIVING_XP_DROP, 1, NULL, e, player);
    ev.i0 = ev.i1 = *xp;
    ok = mods_fire(&ev);
    if (ok) *xp = ev.i0;
    return ok;
}

void mods_event_living_set_target(struct Entity *e, struct Entity *target) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_LIVING_SET_TARGET) || !e) return;
    ev_init(&ev, MOD_EV_LIVING_SET_TARGET, 0, NULL, e, target);
    mods_fire(&ev);
}

int mods_event_living_heal(struct Entity *e, float *amount) {
    ModEvent ev;
    int ok;
    if (!mods_listened(MOD_EV_LIVING_HEAL) || !e) return 1;
    ev_init(&ev, MOD_EV_LIVING_HEAL, 1, NULL, e, NULL);
    ev.f0 = *amount;
    ok = mods_fire(&ev);
    if (ok) *amount = ev.f0;
    return ok;
}

int mods_event_living_damage(struct Entity *e, const char *damage_type, struct Entity *source, float *amount) {
    ModEvent ev;
    int ok;
    if (!mods_listened(MOD_EV_LIVING_DAMAGE) || !e) return 1;
    ev_init(&ev, MOD_EV_LIVING_DAMAGE, 1, NULL, e, source);
    ev.s0 = damage_type;
    ev.f0 = *amount;
    ok = mods_fire(&ev);
    if (ok) *amount = ev.f0;
    return ok;
}

int mods_event_living_knockback(struct Entity *e, struct Entity *attacker, float *strength, double *xr, double *zr) {
    ModEvent ev;
    int ok;
    if (!mods_listened(MOD_EV_LIVING_KNOCKBACK) || !e) return 1;
    ev_init(&ev, MOD_EV_LIVING_KNOCKBACK, 1, NULL, e, attacker);
    ev.f0 = *strength;
    ev.d0 = *xr;
    ev.d1 = *zr;
    ok = mods_fire(&ev);
    if (ok) { *strength = ev.f0; *xr = ev.d0; *zr = ev.d1; }
    return ok;
}

int mods_event_struck_by_lightning(struct Entity *e, struct Entity *bolt) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_STRUCK_BY_LIGHTNING) || !e) return 1;
    ev_init(&ev, MOD_EV_STRUCK_BY_LIGHTNING, 1, NULL, e, bolt);
    return mods_fire(&ev);
}

int mods_event_entity_mount(struct Entity *rider, struct Entity *mount, int mounting) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_ENTITY_MOUNT) || !rider) return 1;
    ev_init(&ev, MOD_EV_ENTITY_MOUNT, 1, NULL, rider, mount);
    ev.i0 = mounting;
    return mods_fire(&ev);
}

int mods_event_travel_dimension(struct Entity *e, int dim) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_TRAVEL_DIMENSION) || !e) return 1;
    ev_init(&ev, MOD_EV_TRAVEL_DIMENSION, 1, NULL, e, NULL);
    ev.i0 = dim;
    return mods_fire(&ev);
}

int mods_event_item_toss(struct Entity *item, struct Entity *player) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_ITEM_TOSS) || !item) return 1;
    ev_init(&ev, MOD_EV_ITEM_TOSS, 1, NULL, item, player);
    return mods_fire(&ev);
}

int mods_event_item_expire(struct Entity *item, int *extra_life) {
    ModEvent ev;
    int ok;
    if (!mods_listened(MOD_EV_ITEM_EXPIRE) || !item) return 1;
    ev_init(&ev, MOD_EV_ITEM_EXPIRE, 1, NULL, item, NULL);
    ev.i0 = *extra_life;
    ok = mods_fire(&ev);
    *extra_life = ev.i0;
    return ok;
}

int mods_event_entity_interact(struct Entity *player, struct Entity *target, int hand) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_ENTITY_INTERACT) || !player) return 1;
    ev_init(&ev, MOD_EV_ENTITY_INTERACT, 1, NULL, player, target);
    ev.i0 = hand;
    return mods_fire(&ev);
}

int mods_event_block_click(struct World *w, struct Entity *player, int x, int y, int z, int face, int *deny) {
    ModEvent ev;
    int ok;
    if (deny) *deny = 0;
    if (!mods_listened(MOD_EV_BLOCK_CLICK) || !player) return 1;
    ev_init(&ev, MOD_EV_BLOCK_CLICK, 1, w, player, NULL);
    ev.x = x; ev.y = y; ev.z = z;
    ev.i0 = face;
    ok = mods_fire(&ev);
    if (deny) *deny = ev.result;
    return ok;
}

void mods_event_player_clone(struct Entity *now, struct Entity *before, int death) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_PLAYER_CLONE) || !now) return;
    ev_init(&ev, MOD_EV_PLAYER_CLONE, 0, NULL, now, before);
    ev.i0 = death;
    mods_fire(&ev);
}

void mods_event_tracking(struct Entity *player, struct Entity *target, int start) {
    ModEvent ev;
    int type = start ? MOD_EV_START_TRACKING : MOD_EV_STOP_TRACKING;
    if (!mods_listened(type) || !player || !target) return;
    ev_init(&ev, type, 0, NULL, player, target);
    mods_fire(&ev);
}

int mods_event_player_sleep(struct Entity *player, int x, int y, int z) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_PLAYER_SLEEP) || !player) return 0;
    ev_init(&ev, MOD_EV_PLAYER_SLEEP, 0, NULL, player, NULL);
    ev.x = x; ev.y = y; ev.z = z;
    mods_fire(&ev);
    return ev.i0 > 0 ? ev.i0 : 0;
}

void mods_event_player_wake(struct Entity *player, int immediately, int update_world, int set_spawn) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_PLAYER_WAKE) || !player) return;
    ev_init(&ev, MOD_EV_PLAYER_WAKE, 0, NULL, player, NULL);
    ev.i0 = immediately;
    ev.i1 = update_world;
    ev.i2 = set_spawn;
    mods_fire(&ev);
}

int mods_event_pickup_xp(struct Entity *player, struct Entity *orb) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_PICKUP_XP) || !player) return 1;
    ev_init(&ev, MOD_EV_PICKUP_XP, 1, NULL, player, orb);
    return mods_fire(&ev);
}

int mods_event_harvest_drops(struct World *w, int x, int y, int z, uint32_t state, struct Entity *harvester,
                             int fortune, int silk_touch, float *chance, ItemStack **drops, int *n) {
    ModEvent ev;
    int ok;
    if (!mods_listened(MOD_EV_HARVEST_DROPS) || !w) return 1;
    ev_init(&ev, MOD_EV_HARVEST_DROPS, 0, w, harvester, NULL);
    ev.w = w;
    ev.x = x; ev.y = y; ev.z = z;
    ev.i0 = (int)state;
    ev.i1 = fortune;
    ev.i2 = silk_touch;
    ev.f0 = *chance;
    ok = fire_stacks(&ev, drops, n);
    *chance = ev.f0;
    return ok;
}

void mods_event_chunk(struct World *w, int cx, int cz, int load) {
    ModEvent ev;
    int type = load ? MOD_EV_CHUNK_LOAD : MOD_EV_CHUNK_UNLOAD;
    if (!mods_listened(type) || !w) return;
    ev_init(&ev, type, 0, w, NULL, NULL);
    ev.x = cx;
    ev.z = cz;
    mods_fire(&ev);
}

int mods_event_crop_grow_pre(struct World *w, int x, int y, int z, uint32_t state) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_CROP_GROW_PRE) || !w) return 0;
    ev_init(&ev, MOD_EV_CROP_GROW_PRE, 0, w, NULL, NULL);
    ev.x = x; ev.y = y; ev.z = z;
    ev.i0 = (int)state;
    mods_fire(&ev);
    return ev.i1 > 0 ? 1 : ev.i1 < 0 ? -1 : 0;
}

void mods_event_crop_grow_post(struct World *w, int x, int y, int z, uint32_t before, uint32_t after) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_CROP_GROW_POST) || !w) return;
    ev_init(&ev, MOD_EV_CROP_GROW_POST, 0, w, NULL, NULL);
    ev.x = x; ev.y = y; ev.z = z;
    ev.i0 = (int)before;
    ev.i1 = (int)after;
    mods_fire(&ev);
}

int mods_event_check_spawn(struct World *w, struct Entity *e, double x, double y, double z, int spawner) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_CHECK_SPAWN) || !e) return 0;
    ev_init(&ev, MOD_EV_CHECK_SPAWN, 0, w, e, NULL);
    ev.d0 = x; ev.d1 = y; ev.d2 = z;
    ev.i0 = spawner;
    ev.s0 = entity_type_name(e);        /* not in the world yet: a listener knows it by its type */
    mods_fire(&ev);
    return ev.i1 > 0 ? 1 : ev.i1 < 0 ? -1 : 0;
}

/* ForgeEventFactory.doSpecialSpawn: before a natural or spawner mob's onInitialSpawn */
int mods_event_special_spawn(struct World *w, struct Entity *e, double x, double y, double z, int spawner) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_SPECIAL_SPAWN) || !e) return 1;
    ev_init(&ev, MOD_EV_SPECIAL_SPAWN, 1, w, e, NULL);
    ev.d0 = x; ev.d1 = y; ev.d2 = z;
    ev.i0 = spawner;
    ev.s0 = entity_type_name(e);
    return mods_fire(&ev);
}

/* ---- EntityLivingBase's potion events (potion.c) ---- */
int mods_event_potion_applicable(struct Entity *e, int potion, int amplifier, int duration) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_POTION_APPLICABLE) || !e) return 0;
    ev_init(&ev, MOD_EV_POTION_APPLICABLE, 0, NULL, e, NULL);
    ev.i0 = potion; ev.i2 = amplifier; ev.x = duration;
    mods_fire(&ev);
    return ev.i1 > 0 ? 1 : ev.i1 < 0 ? -1 : 0;
}

void mods_event_potion_added(struct Entity *e, int potion, int duration, int amplifier, int had, int old_amp, int old_dur) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_POTION_ADDED) || !e) return;
    ev_init(&ev, MOD_EV_POTION_ADDED, 0, NULL, e, NULL);
    ev.i0 = potion; ev.i1 = duration; ev.i2 = amplifier;
    ev.x = had; ev.y = old_amp; ev.z = old_dur;
    mods_fire(&ev);
}

int mods_event_potion_remove(struct Entity *e, int potion, int duration, int amplifier) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_POTION_REMOVE) || !e) return 1;
    ev_init(&ev, MOD_EV_POTION_REMOVE, 1, NULL, e, NULL);
    ev.i0 = potion; ev.i1 = duration; ev.i2 = amplifier;
    return mods_fire(&ev);
}

void mods_event_potion_expiry(struct Entity *e, int potion, int duration, int amplifier) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_POTION_EXPIRY) || !e) return;
    ev_init(&ev, MOD_EV_POTION_EXPIRY, 0, NULL, e, NULL);
    ev.i0 = potion; ev.i1 = duration; ev.i2 = amplifier;
    mods_fire(&ev);
}

/* luareg: PlayerEvent.AdvancementEvent */
void mods_event_advancement(struct Entity *player, const char *advancement) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_ADVANCEMENT) || !player || !advancement) return;
    ev_init(&ev, MOD_EV_ADVANCEMENT, 0, NULL, player, NULL);
    ev.s0 = advancement;
    mods_fire(&ev);
}

/* the stand's five slots as the event's stacks (copies), and back */
static void brew_event(ModEvent *ev, int type, int cancellable, struct World *w, int x, int y, int z, const ItemStack *slots, int n) {
    ev_init(ev, type, cancellable, w, NULL, NULL);
    ev->x = x; ev->y = y; ev->z = z;
    ev->stacks = xcalloc((size_t)n, sizeof *ev->stacks);
    for (int i = 0; i < n; i++) ev->stacks[i] = stack_empty(&slots[i]) ? stack_make(0, 0, 0) : stack_copy(&slots[i]);
    ev->nstacks = n;
}
static void brew_back(ModEvent *ev, ItemStack *slots, int n) {
    for (int i = 0; i < n; i++) {
        stack_free(&slots[i]);
        slots[i] = i < ev->nstacks && !stack_empty(&ev->stacks[i]) ? stack_copy(&ev->stacks[i]) : stack_make(0, 0, 0);
    }
}

/* ItemStack.areItemStacksEqual */
static int stacks_equal(const ItemStack *a, const ItemStack *b) {
    if (stack_empty(a) || stack_empty(b)) return stack_empty(a) && stack_empty(b);
    return a->id == b->id && a->count == b->count && a->damage == b->damage && stack_tags_equal(a, b);
}

/* ForgeEventFactory.onPotionAttemptBrew: Pre over a copy of the slots; a handler that cancels has the slots become
 * the event's, and then Post is fired when any slot is still equal to its copy - Forge's own test, which reads as the
 * opposite of what it means (changed |= areItemStacksEqual) and is kept as it is */
int mods_event_potion_brew_pre(struct World *w, int x, int y, int z, ItemStack *slots, int n) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_POTION_BREW_PRE)) return 1;
    brew_event(&ev, MOD_EV_POTION_BREW_PRE, 1, w, x, y, z, slots, n);
    int go = mods_fire(&ev);
    if (!go) {
        int changed = 0;
        for (int i = 0; i < n; i++) changed |= i < ev.nstacks && stacks_equal(&ev.stacks[i], &slots[i]);
        brew_back(&ev, slots, n);
        if (changed) mods_event_potion_brew_post(w, x, y, z, slots, n);
    }
    mods_event_stacks_free(&ev);
    return go;
}

void mods_event_potion_brew_post(struct World *w, int x, int y, int z, ItemStack *slots, int n) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_POTION_BREW_POST)) return;
    brew_event(&ev, MOD_EV_POTION_BREW_POST, 0, w, x, y, z, slots, n);
    mods_fire(&ev);
    brew_back(&ev, slots, n);
    mods_event_stacks_free(&ev);
}

void mods_event_flyable_fall(struct Entity *player, float distance, float multiplier) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_FLYABLE_FALL) || !player) return;
    ev_init(&ev, MOD_EV_FLYABLE_FALL, 0, NULL, player, NULL);
    ev.f0 = distance; ev.f1 = multiplier;
    mods_fire(&ev);
}

int mods_event_allow_despawn(struct World *w, struct Entity *e) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_ALLOW_DESPAWN) || !e) return 0;
    ev_init(&ev, MOD_EV_ALLOW_DESPAWN, 0, w, e, NULL);
    mods_fire(&ev);
    return ev.i1 > 0 ? 1 : ev.i1 < 0 ? -1 : 0;
}

int mods_event_ender_teleport(struct Entity *e, double *x, double *y, double *z, float *damage) {
    ModEvent ev;
    int ok;
    if (!mods_listened(MOD_EV_ENDER_TELEPORT) || !e) return 1;
    ev_init(&ev, MOD_EV_ENDER_TELEPORT, 1, NULL, e, NULL);
    ev.d0 = *x; ev.d1 = *y; ev.d2 = *z;
    ev.f0 = *damage;
    ok = mods_fire(&ev);
    if (ok) { *x = ev.d0; *y = ev.d1; *z = ev.d2; *damage = ev.f0; }
    return ok;
}

void mods_event_equipment_change(struct Entity *e, int slot, const ItemStack *from, const ItemStack *to) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_EQUIPMENT_CHANGE) || !e) return;
    ev_init(&ev, MOD_EV_EQUIPMENT_CHANGE, 0, NULL, e, NULL);
    ev.i0 = slot;
    ev.stacks = xcalloc(2, sizeof *ev.stacks);
    ev.nstacks = 2;
    if (from) ev.stacks[0] = stack_copy(from);
    if (to) ev.stacks[1] = stack_copy(to);
    mods_fire(&ev);
    mods_event_stacks_free(&ev);
}

int mods_event_note_play(struct World *w, int x, int y, int z, uint32_t state, int *instrument, int *note) {
    ModEvent ev;
    int ok;
    if (!mods_listened(MOD_EV_NOTE_PLAY) || !w) return 1;
    ev_init(&ev, MOD_EV_NOTE_PLAY, 1, w, NULL, NULL);
    ev.x = x; ev.y = y; ev.z = z;
    ev.i0 = *instrument;
    ev.i1 = *note;
    ev.i2 = (int)state;
    ok = mods_fire(&ev);
    if (ok) { *instrument = ev.i0; *note = ev.i1; }
    return ok;
}

int mods_event_farmland_trample(struct World *w, int x, int y, int z, struct Entity *e, float distance) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_FARMLAND_TRAMPLE) || !w) return 1;
    ev_init(&ev, MOD_EV_FARMLAND_TRAMPLE, 1, w, e, NULL);
    ev.x = x; ev.y = y; ev.z = z;
    ev.f0 = distance;
    return mods_fire(&ev);
}

void mods_event_client_connection(int connected, int local) {
    ModEvent ev;
    int type = connected ? MOD_EV_CLIENT_CONNECT : MOD_EV_CLIENT_DISCONNECT;
    if (!mods_listened(type)) return;
    ev_init(&ev, type, 0, NULL, NULL, NULL);
    ev.i0 = local & 1;
    ev.i1 = (local >> 1) & 1;   /* [fgmisc] FML's connection type: MODDED (1) or VANILLA */
    mods_fire(&ev);
}

float mods_event_fov_update(struct Entity *player, float fov) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_FOV_UPDATE) || !player) return fov;
    ev_init(&ev, MOD_EV_FOV_UPDATE, 0, NULL, player, NULL);
    ev.f0 = ev.f1 = fov;
    mods_fire(&ev);
    return ev.f1;
}

int mods_event_entity_interact_at(struct Entity *player, struct Entity *target, double hx, double hy, double hz, int hand) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_ENTITY_INTERACT_AT) || !player) return 1;
    ev_init(&ev, MOD_EV_ENTITY_INTERACT_AT, 1, NULL, player, target);
    ev.d0 = hx; ev.d1 = hy; ev.d2 = hz;
    ev.i0 = hand;
    return mods_fire(&ev);
}

int mods_event_player_set_spawn(struct Entity *player, int x, int y, int z, int forced, int clear) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_PLAYER_SET_SPAWN) || !player) return 1;
    ev_init(&ev, MOD_EV_PLAYER_SET_SPAWN, 1, NULL, player, NULL);
    ev.x = x; ev.y = y; ev.z = z;
    ev.i0 = forced;
    ev.i2 = !clear;
    return mods_fire(&ev);
}

int mods_event_explosion_detonate(struct World *w, struct Entity *exploder, double x, double y, double z, float size,
                                  int **blocks, int *nblocks, struct Entity **victims, int *nvictims) {
    ModEvent ev;
    int ok;
    if (!mods_listened(MOD_EV_EXPLOSION_DETONATE) || !w) return 1;
    ev_init(&ev, MOD_EV_EXPLOSION_DETONATE, 0, w, exploder, NULL);
    ev.w = w;
    ev.d0 = x; ev.d1 = y; ev.d2 = z;
    ev.f0 = size;
    ev.list = *blocks;
    ev.nlist = *nblocks;
    ev.ents = victims;
    ev.nents = *nvictims;
    ok = mods_fire(&ev);
    *blocks = ev.list;
    *nblocks = ev.nlist;
    *nvictims = ev.nents;
    return ok;
}

int mods_event_neighbor_notify(struct World *w, int x, int y, int z, uint32_t state, int sides, int force_redstone) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_NEIGHBOR_NOTIFY) || !w) return 1;
    ev_init(&ev, MOD_EV_NEIGHBOR_NOTIFY, 1, w, NULL, NULL);
    ev.x = x; ev.y = y; ev.z = z;
    ev.i0 = (int)state;
    ev.i1 = sides;
    ev.i2 = force_redstone;
    return mods_fire(&ev);
}

/* world.c's hook: the state is read only when somebody listens */
static int neighbor_notify_hook(struct World *w, int x, int y, int z, int sides, int force_redstone) {
    if (!mods_listened(MOD_EV_NEIGHBOR_NOTIFY)) return 1;
    return mods_event_neighbor_notify(w, x, y, z, world_get_state(w, x, y, z), sides, force_redstone);
}

void mods_event_container(struct Entity *player, int window, int open) {
    ModEvent ev;
    int type = open ? MOD_EV_CONTAINER_OPEN : MOD_EV_CONTAINER_CLOSE;
    if (!mods_listened(type) || !player) return;
    ev_init(&ev, type, 0, NULL, player, NULL);
    ev.i0 = window;
    mods_fire(&ev);
}

void mods_event_click_empty(struct Entity *player, int right, int hand) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_CLICK_EMPTY) || !player) return;
    ev_init(&ev, MOD_EV_CLICK_EMPTY, 0, NULL, player, NULL);
    ev.i0 = right;
    ev.i1 = hand;
    mods_fire(&ev);
}

/* a stack an event carries for its listeners to look at (not change): a copy in a list of its own */
static void ev_stacks_copy(ModEvent *ev, const ItemStack *const *st, int n) {
    ev->stacks = xcalloc((size_t)n, sizeof *ev->stacks);
    ev->nstacks = n;
    for (int i = 0; i < n; i++) if (st[i] && !stack_empty(st[i])) ev->stacks[i] = stack_copy(st[i]);
}

int mods_event_use_hoe(struct Entity *player, int x, int y, int z, const ItemStack *hoe) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_USE_HOE) || !player) return 0;
    ev_init(&ev, MOD_EV_USE_HOE, 1, NULL, player, NULL);
    ev.x = x; ev.y = y; ev.z = z;
    ev_stacks_copy(&ev, &hoe, 1);
    int ok = mods_fire(&ev);
    mods_event_stacks_free(&ev);
    return !ok ? -1 : ev.i0 > 0 ? 1 : 0;
}

int mods_event_arrow_nock(struct Entity *player, const ItemStack *bow, int hand, int has_ammo) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_ARROW_NOCK) || !player) return 0;
    ev_init(&ev, MOD_EV_ARROW_NOCK, 0, NULL, player, NULL);
    ev.i0 = hand;
    ev.i1 = has_ammo;
    ev_stacks_copy(&ev, &bow, 1);
    mods_fire(&ev);
    mods_event_stacks_free(&ev);
    return ev.i2 > 0 ? 1 : ev.i2 < 0 ? -1 : 0;
}

int mods_event_arrow_loose(struct Entity *player, const ItemStack *bow, int *charge, int has_ammo) {
    ModEvent ev;
    int ok;
    if (!mods_listened(MOD_EV_ARROW_LOOSE) || !player) return 1;
    ev_init(&ev, MOD_EV_ARROW_LOOSE, 1, NULL, player, NULL);
    ev.i0 = *charge;
    ev.i1 = has_ammo;
    ev_stacks_copy(&ev, &bow, 1);
    ok = mods_fire(&ev);
    mods_event_stacks_free(&ev);
    if (ok) *charge = ev.i0;
    return ok;
}

int mods_event_use_item(int phase, struct Entity *e, const ItemStack *st, int *duration) {
    static const int TYPES[3] = {MOD_EV_USE_ITEM_START, MOD_EV_USE_ITEM_TICK, MOD_EV_USE_ITEM_STOP};
    ModEvent ev;
    int ok;
    if (phase < 0 || phase > 2 || !mods_listened(TYPES[phase]) || !e) return 1;
    ev_init(&ev, TYPES[phase], 1, NULL, e, NULL);
    ev.i0 = *duration;
    ev_stacks_copy(&ev, &st, 1);
    ok = mods_fire(&ev);
    mods_event_stacks_free(&ev);
    *duration = ev.i0;
    return ok;
}

void mods_event_use_item_finish(struct Entity *e, const ItemStack *item, ItemStack *result) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_USE_ITEM_FINISH) || !e) return;
    ev_init(&ev, MOD_EV_USE_ITEM_FINISH, 0, NULL, e, NULL);
    const ItemStack *two[2] = {item, result};
    ev_stacks_copy(&ev, two, 2);
    mods_fire(&ev);
    if (ev.nstacks >= 2) {
        stack_free(result);
        *result = ev.stacks[1];
        memset(&ev.stacks[1], 0, sizeof ev.stacks[1]);
    }
    mods_event_stacks_free(&ev);
}

int mods_event_critical_hit(struct Entity *player, struct Entity *target, int vanilla, float *modifier) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_CRITICAL_HIT) || !player) return vanilla;
    ev_init(&ev, MOD_EV_CRITICAL_HIT, 0, NULL, player, target);
    ev.i0 = vanilla;
    ev.f0 = *modifier;
    mods_fire(&ev);
    /* ForgeHooks.getCriticalHit: ALLOW, or DEFAULT with vanilla's crit, is a crit at the event's modifier */
    if (ev.i1 > 0 || (ev.i1 == 0 && vanilla)) { *modifier = ev.f0; return 1; }
    return 0;
}

int mods_event_sleep_check(int location, struct Entity *player, int x, int y, int z) {
    ModEvent ev;
    int type = location ? MOD_EV_SLEEP_LOCATION_CHECK : MOD_EV_SLEEP_TIME_CHECK;
    if (!mods_listened(type) || !player) return 0;
    ev_init(&ev, type, 0, NULL, player, NULL);
    ev.x = x; ev.y = y; ev.z = z;
    mods_fire(&ev);
    return ev.i1 > 0 ? 1 : ev.i1 < 0 ? -1 : 0;
}

int mods_event_looting_level(struct Entity *target, struct Entity *killer, const char *damage_type, int level) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_LOOTING_LEVEL) || !target) return level;
    ev_init(&ev, MOD_EV_LOOTING_LEVEL, 0, NULL, target, killer);
    ev.s0 = damage_type;
    ev.i0 = level;
    mods_fire(&ev);
    return ev.i0;
}

int mods_event_anvil_update(const ItemStack *left, const ItemStack *right, const char *name, int base_cost,
                            ItemStack *out, int *cost, int *material_cost) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_ANVIL_UPDATE)) return 1;
    ev_init(&ev, MOD_EV_ANVIL_UPDATE, 1, NULL, NULL, NULL);
    const ItemStack *three[3] = {left, right, NULL};
    ev_stacks_copy(&ev, three, 3);
    ev.s0 = name;
    ev.i0 = base_cost;
    ev.i1 = 0;
    int ok = mods_fire(&ev);
    int r = !ok ? 0 : 1;
    if (ok && ev.nstacks >= 3 && !stack_empty(&ev.stacks[2])) {
        /* ForgeHooks.onAnvilChange: an output a listener set is the anvil's, with its cost and material cost */
        stack_free(out);
        *out = ev.stacks[2];
        memset(&ev.stacks[2], 0, sizeof ev.stacks[2]);
        *cost = ev.i0;
        *material_cost = ev.i1;
        r = 2;
    }
    mods_event_stacks_free(&ev);
    return r;
}

float mods_event_anvil_repair(struct Entity *player, const ItemStack *left, const ItemStack *right, const ItemStack *out,
                              float chance) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_ANVIL_REPAIR) || !player) return chance;
    ev_init(&ev, MOD_EV_ANVIL_REPAIR, 0, NULL, player, NULL);
    const ItemStack *three[3] = {left, right, out};
    ev_stacks_copy(&ev, three, 3);
    ev.f0 = chance;
    mods_fire(&ev);
    mods_event_stacks_free(&ev);
    return ev.f0;
}

int mods_event_projectile_impact(struct Entity *projectile, int hit, int x, int y, int z, struct Entity *hit_entity) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_PROJECTILE_IMPACT) || !projectile) return 1;
    ev_init(&ev, MOD_EV_PROJECTILE_IMPACT, 1, NULL, projectile, hit_entity);
    ev.i0 = hit;
    ev.x = x; ev.y = y; ev.z = z;
    return mods_fire(&ev);
}

int mods_event_animal_tame(struct Entity *animal, struct Entity *player) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_ANIMAL_TAME) || !animal) return 1;
    ev_init(&ev, MOD_EV_ANIMAL_TAME, 1, NULL, animal, player);
    return mods_fire(&ev);
}

int mods_event_baby_spawn(struct Entity *a, struct Entity *b, struct Entity **child, int *spawned) {
    ModEvent ev;
    Entity *c = child ? *child : NULL;
    if (spawned) *spawned = 0;
    if (!mods_listened(MOD_EV_BABY_SPAWN) || !a) return 1;
    ev_init(&ev, MOD_EV_BABY_SPAWN, 1, NULL, a, b);
    /* [fgmisc] the child, by its id: it is not in the world yet, so it is found as the pending entity while the
     * event is posted (entity.c world_entity_pending); i0 comes back as the one to be born (-1: none) */
    ev.i0 = c ? c->id : -1;
    world_entity_pending(c);
    int ok = mods_fire(&ev);
    world_entity_pending(NULL);
    if (child && ev.i0 != (c ? c->id : -1)) {
        *child = ev.i0 >= 0 ? world_entity_by_id(a->world, ev.i0) : NULL;
        if (*child && spawned) *spawned = 1;
    }
    return ok;
}

int mods_event_item_fished(struct Entity *hook, struct Entity *angler, const ItemStack *drops, int n, int *rod_damage) {
    ModEvent ev;
    int ok;
    if (!mods_listened(MOD_EV_ITEM_FISHED) || !hook) return 1;
    ev_init(&ev, MOD_EV_ITEM_FISHED, 1, NULL, hook, angler);
    ev.stacks = n > 0 ? xcalloc((size_t)n, sizeof *ev.stacks) : NULL;
    ev.nstacks = n;
    for (int i = 0; i < n; i++) ev.stacks[i] = stack_copy(&drops[i]);
    ev.i0 = *rod_damage;
    ok = mods_fire(&ev);
    mods_event_stacks_free(&ev);
    *rod_damage = ev.i0;
    return ok;
}

int mods_event_living_destroy_block(struct Entity *e, int x, int y, int z, uint32_t state) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_LIVING_DESTROY_BLOCK) || !e) return 1;
    ev_init(&ev, MOD_EV_LIVING_DESTROY_BLOCK, 1, NULL, e, NULL);
    ev.x = x; ev.y = y; ev.z = z;
    ev.i0 = (int)state;
    return mods_fire(&ev);
}

int mods_event_mouse(int button, int pressed, int wheel, int dx, int dy) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_MOUSE)) return 1;
    ev_init(&ev, MOD_EV_MOUSE, 1, NULL, NULL, NULL);
    ev.i0 = button;
    ev.i1 = pressed;
    ev.i2 = wheel;
    ev.x = dx;
    ev.y = dy;
    return mods_fire(&ev);
}

int mods_event_play_sound(const char *name, int category, float volume, float pitch, double x, double y, double z,
                          char **replacement) {
    ModEvent ev;
    int ok;
    *replacement = NULL;
    if (!mods_listened(MOD_EV_PLAY_SOUND) || !name) return 1;
    ev_init(&ev, MOD_EV_PLAY_SOUND, 1, NULL, NULL, NULL);
    ev.s0 = name;
    ev.s1 = name;
    ev.i0 = category;
    ev.f0 = volume;
    ev.f1 = pitch;
    ev.d0 = x; ev.d1 = y; ev.d2 = z;
    ok = mods_fire(&ev);
    if (ok) *replacement = ev.replacement;
    else free(ev.replacement);
    return ok;
}

int mods_event_loot_table_load(const char *name, const char *json, char **replacement) {
    ModEvent ev;
    int ok;
    *replacement = NULL;
    if (!mods_listened(MOD_EV_LOOT_TABLE_LOAD) || !name) return 1;
    ev_init(&ev, MOD_EV_LOOT_TABLE_LOAD, 1, NULL, NULL, NULL);
    ev.s0 = name;
    ev.s1 = json;
    ok = mods_fire(&ev);
    if (ok) *replacement = ev.replacement;
    else free(ev.replacement);
    return ok;
}

int mods_event_gui_open(const char *screen) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_GUI_OPEN)) return 1;
    ev_init(&ev, MOD_EV_GUI_OPEN, 1, NULL, NULL, NULL);
    ev.s0 = screen;
    return mods_fire(&ev);
}

/* =========================================================================== [luaevents] the rest of Forge's events
 * What the Forge layer posts to its mods on paths of its own (engine hooks it set, the HUD pass, its tick handler),
 * for the Lua mods: each fired where the Forge layer posts its own. Where a hook was the Forge layer's alone, mods.c
 * owns it now (mods_install_event_hooks, once a mod of either kind is loaded) and calls the Forge layer's half first -
 * its handlers sit at Forge's NORMAL priority, and a Lua handler sees what they decided as the event's state (a
 * cancelled Pre arrives cancelled, to the handlers that receive cancelled events) - then the Lua mods'. */

int  (*g_mods_forge_rm_render_event)(struct Entity *e, int player, int phase, double x, double y, double z, float partial);
int  (*g_mods_forge_rm_hand)(int hand, float partial, float pitch, float swing, float equip, const struct ItemStack *st);
unsigned (*g_mods_forge_gen_mask)(void);
int  (*g_mods_forge_gen_event)(int ev, int type, struct World *w, JRandom *r, int cx, int cz, int x, int y, int z, int flag,
                               int a0, int a1);
int  (*g_mods_forge_replace_biome_blocks)(struct World *w, int cx, int cz, Primer *p);
int  (*g_mods_forge_init_noise_field)(struct World *w, double *field, int n, int x, int y, int z, int sx, int sy, int sz);
int  (*g_mods_forge_biome_color)(int ev, int biome, int original);
void (*g_mods_forge_gamerule_changed)(struct World *w, const char *name);

static int fire_result(ModEvent *ev) { mods_fire(ev); return ev->i2; }
static int on_server_thread(void) { return g_server.thread && net_thread_is_current(g_server.thread); }

/* TickEvent.PlayerTickEvent (Events.java: the client's after ClientTickEvent, the server's at the end of each world's
 * tick, start then end for each of its players) */
static void fire_player_tick(struct Entity *player, int phase) {
    ModEvent ev;
    ev_init(&ev, MOD_EV_PLAYER_TICK, 0, NULL, player, NULL);
    ev.i0 = phase;
    mods_fire(&ev);
}

static void client_player_tick(int phase) {
    if (!mods_listened(MOD_EV_PLAYER_TICK) || !g_game.player || !g_game.world || on_server_thread()) return;
    fire_player_tick(&g_game.player->e, phase);
}

static void server_players_tick(struct World *w) {
    if (!mods_listened(MOD_EV_PLAYER_TICK) || !w) return;
    for (int i = 0; i < g_server.player_count; i++) {
        ServerPlayer *sp = g_server.players[i];
        if (!sp || !sp->p || sp->p->e.world != w) continue;
        fire_player_tick(&sp->p->e, 0);
        fire_player_tick(&sp->p->e, 1);
    }
}

void mods_event_render_tick(int phase, float partial) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_RENDER_TICK)) return;
    ev_init(&ev, MOD_EV_RENDER_TICK, 0, NULL, NULL, NULL);
    ev.i0 = phase;
    ev.f0 = partial;
    mods_fire(&ev);
}

/* FMLCommonHandler.firePlayerItemPickupEvent, from EntityItem.onCollideWithPlayer once the inventory took it */
void mods_event_item_picked_up(struct Entity *player, struct Entity *item, int item_id, int count) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_ITEM_PICKED_UP) || !player) return;
    ev_init(&ev, MOD_EV_ITEM_PICKED_UP, 0, NULL, player, item);
    ev.i0 = item_id;
    ev.i1 = count;
    mods_fire(&ev);
}

/* render_mobs.c / render_player.c: phase 0 Pre, 1 Post, and (the Lua mods' only: the Forge layer posts Specials
 * from its own renderers) 2 Specials.Pre, 3 Specials.Post around RenderLivingBase.renderName; 1 = cancelled */
static int rm_render_event(struct Entity *e, int player, int phase, double x, double y, double z, float partial) {
    static const int TYPES[2][4] = {
        {MOD_EV_RENDER_LIVING_PRE, MOD_EV_RENDER_LIVING_POST, MOD_EV_RENDER_SPECIALS_PRE, MOD_EV_RENDER_SPECIALS_POST},
        {MOD_EV_RENDER_PLAYER_PRE, MOD_EV_RENDER_PLAYER_POST, MOD_EV_RENDER_SPECIALS_PRE, MOD_EV_RENDER_SPECIALS_POST}};
    ModEvent ev;
    int r = 0, pre = !(phase & 1);
    if (phase < 2 && g_mods_forge_rm_render_event) r = g_mods_forge_rm_render_event(e, player, phase, x, y, z, partial);
    if (phase < 0 || phase > 3 || !mods_listened(TYPES[player ? 1 : 0][phase])) return r;
    ev_init(&ev, TYPES[player ? 1 : 0][phase], pre, NULL, e, NULL);
    ev.cancelled = pre && r;
    ev.d0 = x; ev.d1 = y; ev.d2 = z;
    ev.f0 = partial;
    return pre ? !mods_fire(&ev) : 0;
}

/* render_entities.c: hand -1 RenderHandEvent, 0 / 1 RenderSpecificHandEvent; 1 = cancelled */
static int rm_hand(int hand, float partial, float pitch, float swing, float equip, const struct ItemStack *st) {
    ModEvent ev;
    int type = hand < 0 ? MOD_EV_RENDER_HAND : MOD_EV_RENDER_SPECIFIC_HAND;
    int r = g_mods_forge_rm_hand ? g_mods_forge_rm_hand(hand, partial, pitch, swing, equip, st) : 0;
    if (!mods_listened(type)) return r;
    ev_init(&ev, type, 1, NULL, NULL, NULL);
    ev.cancelled = r != 0;
    ev.i0 = hand;
    ev.f0 = partial;
    ev.d0 = pitch; ev.d1 = swing; ev.d2 = equip;
    if (st) { ev.stacks = xcalloc(1, sizeof *ev.stacks); ev.stacks[0] = stack_copy(st); ev.nstacks = 1; }
    r = !mods_fire(&ev);
    mods_event_stacks_free(&ev);
    return r;
}

/* gui.c hud_draw / game.c: GuiIngameForge's pre(type) and post(type) around each part of the HUD */
/* the HUD elements whose RenderGameOverlayEvent.Pre a Forge handler cancelled in the last frame (forge_ext.c sets it
 * after the Forge layer's HUD pass; bit n is ElementType n = HUD_EL_n) */
unsigned g_forge_hud_cancel_mask;

int mods_event_render_overlay(int element, int phase, float partial, int width, int height) {
    return mods_event_render_overlay_ex(element, phase, partial, width, height, NULL);
}

/* [luagui] the same with a subclass's fields: RenderGameOverlayEvent.Text (TEXT's Pre: the line lists), .Chat (CHAT's
 * Pre: the corner) and .BossInfo (BOSSINFO's Pre: one bar, its increment) */
#define BOSS_MAX 16
static ModBossBar g_boss[BOSS_MAX];
static int g_boss_n;
static struct { uint8_t uuid[16]; int cancelled, increment; } g_boss_forge[BOSS_MAX];
static int g_boss_forge_n;

int mods_boss_bars(ModBossBar *out, int max) {
    int n = g_boss_n < max ? g_boss_n : max;
    memcpy(out, g_boss, sizeof *out * (size_t)(n > 0 ? n : 0));
    return n;
}

void mods_boss_answers(const int *cancel_increment, int n) {
    g_boss_forge_n = 0;
    for (int i = 0; i < n && i < g_boss_n; i++) {
        memcpy(g_boss_forge[i].uuid, g_boss[i].uuid, 16);
        g_boss_forge[i].cancelled = cancel_increment[i * 2] != 0;
        g_boss_forge[i].increment = cancel_increment[i * 2 + 1];
        g_boss_forge_n = i + 1;
    }
}

/* the bar the HUD is at: one of this frame's, and the Forge layer's answer for it (1 = cancelled) */
static int boss_seen(ModHudInfo *info) {
    if (g_boss_n < BOSS_MAX) {
        ModBossBar *b = &g_boss[g_boss_n++];
        memcpy(b->uuid, info->boss_uuid, 16);
        snprintf(b->name, sizeof b->name, "%s", info->boss_name ? info->boss_name : "");
        b->percent = info->boss_percent;
        b->color = info->boss_color;
        b->overlay = info->boss_overlay;
        b->flags = (info->boss_darken ? 1 : 0) | (info->boss_music ? 2 : 0) | (info->boss_fog ? 4 : 0);
    }
    for (int i = 0; i < g_boss_forge_n; i++) {
        if (memcmp(g_boss_forge[i].uuid, info->boss_uuid, 16)) continue;
        info->boss_increment = g_boss_forge[i].increment;
        return g_boss_forge[i].cancelled;
    }
    return 0;
}

int mods_event_render_overlay_ex(int element, int phase, float partial, int width, int height, ModHudInfo *info) {
    ModEvent ev;
    int type = phase ? MOD_EV_RENDER_OVERLAY_POST : MOD_EV_RENDER_OVERLAY_PRE;
    int forge_cancel = !phase && element >= 0 && element < 32 && (g_forge_hud_cancel_mask >> element & 1u);
    if (element == HUD_EL_BOSSHEALTH && !phase) g_boss_n = 0;   /* [forgegui] the frame's bars from the first */
    if (element == HUD_EL_BOSSINFO && !phase && info && boss_seen(info)) forge_cancel = 1;
    if (!mods_listened(type)) return !forge_cancel;
    ev_init(&ev, type, !phase, NULL, NULL, NULL);
    if (forge_cancel) ev.cancelled = 1;   /* the Lua handlers see the Forge layer's answer, as with the other events */
    ev.i0 = element;
    ev.f0 = partial;
    ev.x = width; ev.y = height;
    ev.data = phase ? NULL : info;
    return mods_fire(&ev) || phase;
}

void mods_hud_info_free(ModHudInfo *info) {
    if (!info) return;
    for (int i = 0; i < info->nleft; i++) free(info->left[i]);
    for (int i = 0; i < info->nright; i++) free(info->right[i]);
    free(info->left);
    free(info->right);
    info->left = info->right = NULL;
    info->nleft = info->nright = 0;
}

/* mods_draw.c's EntityViewRenderEvent.FogColors / FogDensity / RenderFogEvent, after the Forge layer's */
void mods_event_fog_colors(float partial, float *r, float *g, float *b) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_FOG_COLORS)) return;
    ev_init(&ev, MOD_EV_FOG_COLORS, 0, NULL, NULL, NULL);
    ev.f0 = partial;
    ev.d0 = *r; ev.d1 = *g; ev.d2 = *b;
    mods_fire(&ev);
    *r = (float)ev.d0; *g = (float)ev.d1; *b = (float)ev.d2;
}

/* the density a handler left, < 0 when none was set (ForgeHooksClient.getFogDensity: the event's density is used
 * only when it was cancelled) */
float mods_event_fog_density(float partial, float density) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_FOG_DENSITY)) return density;
    ev_init(&ev, MOD_EV_FOG_DENSITY, 1, NULL, NULL, NULL);
    ev.f0 = partial;
    ev.f1 = density >= 0.0f ? density : 0.1f;   /* FogDensity's own start (ForgeHooksClient.getFogDensity) */
    ev.cancelled = density >= 0.0f;
    return mods_fire(&ev) ? -1.0f : ev.f1;
}

/* 1 when a handler moved the fog's start or end */
int mods_event_render_fog(int mode, float far_dist, float partial, float *start, float *end) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_RENDER_FOG)) return 0;
    ev_init(&ev, MOD_EV_RENDER_FOG, 0, NULL, NULL, NULL);
    ev.i0 = mode;
    ev.f0 = partial;
    ev.f1 = far_dist;
    ev.d0 = *start; ev.d1 = *end;
    mods_fire(&ev);
    if ((float)ev.d0 == *start && (float)ev.d1 == *end) return 0;
    *start = (float)ev.d0; *end = (float)ev.d1;
    return 1;
}

void  (*g_mods_forge_camera)(float partial, float *yaw, float *pitch, float *roll);
float (*g_mods_forge_fov)(float partial, float fov);

static void rw_camera(float partial, float *yaw, float *pitch, float *roll) {
    ModEvent ev;
    if (g_mods_forge_camera) g_mods_forge_camera(partial, yaw, pitch, roll);   /* [luagui] the Forge mods' first */
    if (!mods_listened(MOD_EV_CAMERA_SETUP)) return;
    ev_init(&ev, MOD_EV_CAMERA_SETUP, 0, NULL, NULL, NULL);
    ev.f0 = partial;
    ev.d0 = *yaw; ev.d1 = *pitch; ev.d2 = *roll;
    mods_fire(&ev);
    *yaw = (float)ev.d0; *pitch = (float)ev.d1; *roll = (float)ev.d2;
}

static float rw_fov_event(float partial, float fov) {
    ModEvent ev;
    if (g_mods_forge_fov) fov = g_mods_forge_fov(partial, fov);   /* [luagui] the Forge mods' first */
    if (!mods_listened(MOD_EV_FOV_MODIFIER)) return fov;
    ev_init(&ev, MOD_EV_FOV_MODIFIER, 0, NULL, NULL, NULL);
    ev.f0 = partial;
    ev.f1 = fov;
    mods_fire(&ev);
    return ev.f1;
}

/* game.c's GuiScreenEvents (GSE_*), after the Forge layer's hook answered taken: 1 when the input is taken */
static int gui_fire(int type, int cancellable, const char *screen, int x, int y, int i0, int i1, int i2, float partial,
                    int cancelled) {
    ModEvent ev;
    if (!mods_listened(type)) return cancelled;
    ev_init(&ev, type, cancellable, NULL, NULL, NULL);
    ev.s0 = screen;
    ev.x = x; ev.y = y;
    ev.i0 = i0; ev.i1 = i1; ev.i2 = i2;
    ev.f0 = partial;
    ev.cancelled = cancellable && cancelled;
    return cancellable ? !mods_fire(&ev) : (mods_fire(&ev), cancelled);
}

/* [luagui] the Lua mods' buttons on the engine's screen that is up (GuiScreen.buttonList: [forgegui] the screen's own
 * buttons first, then the mods'), and a count of the screens closed: whether the one a button was pressed on is still
 * up (GuiScreen.mouseClicked's this.equals(mc.currentScreen)) */
static ModGuiButtons g_gui_buttons;
static unsigned g_gui_closed;
/* [forgegui5] the mods' buttons on the screen a press was under way on when another replaced it (GSE_CLOSE's a 1):
 * Forge's mouseClicked goes on over that old screen's buttonList, so the events of its loop (game.h screen_event_old)
 * hand this list. gl(): the list of the screen the events are for. */
static ModGuiButtons g_gui_buttons_old;
static ModGuiButtons *gl(void) { return screen_event_old() ? &g_gui_buttons_old : &g_gui_buttons; }
/* [forgegui3] the mod's button an ActionPerformedEvent is for (pressed, or picked by a Pre's setButton), for its Post:
 * its place among the mods' buttons (-1 none); and the screen's buttonList.clear()s followed (game.h) */
static int g_gui_action_mod = -1;
static unsigned g_gui_clears_seen;

/* "this.buttonList.clear()" by the screen's actionPerformed (GuiBeacon's power buttons): the mods' buttons go */
static void gui_buttons_follow_clears(void) {
    if (g_gui_clears_seen == g_screen_list_clears) return;
    g_gui_clears_seen = g_screen_list_clears;
    gl()->n = 0;
}

static void gui_buttons_room(int n) {
    if (gl()->cap >= n) return;
    gl()->cap = n + 16;
    gl()->b = xrealloc(gl()->b, sizeof *gl()->b * (size_t)gl()->cap);
}

/* [forgegui] the list a handler is handed: the screen's own buttons as they are now (game.h screen_buttons_get), then
 * the mods' */
static void gui_buttons_pull(void) {
    ScreenButton own[MAX_SCREEN_BUTTONS];
    /* [forgegui5] the screen the event is for: the press's old one while its loop goes on over it (game.h) */
    int n = screen_buttons_get(screen_event_screen(), own, MAX_SCREEN_BUTTONS), k = 0;
    gui_buttons_follow_clears();
    for (int i = 0; i < gl()->n; i++) if (!gl()->b[i].serial) gl()->b[k++] = gl()->b[i];
    gui_buttons_room(k + n);
    memmove(gl()->b + n, gl()->b, sizeof *gl()->b * (size_t)k);
    for (int i = 0; i < n; i++) {
        ModGuiButton *m = &gl()->b[i];
        m->id = own[i].id; m->x = own[i].x; m->y = own[i].y; m->w = own[i].w; m->h = own[i].h;
        m->enabled = own[i].enabled; m->visible = own[i].visible;
        m->serial = own[i].serial;
        snprintf(m->label, sizeof m->label, "%s", own[i].label);
    }
    gl()->n = k + n;
}

/* ... and the screen's own buttons as the handlers left them in it (game.h screen_buttons_set) */
static void gui_buttons_push(void) {
    ScreenButton own[MAX_SCREEN_BUTTONS];
    int n = 0;
    /* [forgegui3] a screen whose buttons are all kept outside a ButtonList (GuiBeacon's, the options screens') too */
    Screen *es = screen_event_screen();
    if (!es || (!es->buttons && !es->nrefs)) return;
    for (int i = 0; i < gl()->n && n < MAX_SCREEN_BUTTONS; i++) {
        const ModGuiButton *m = &gl()->b[i];
        if (!m->serial) continue;
        ScreenButton *o = &own[n++];
        o->serial = m->serial;
        o->id = m->id; o->x = m->x; o->y = m->y; o->w = m->w; o->h = m->h;
        o->enabled = m->enabled; o->visible = m->visible;
        snprintf(o->label, sizeof o->label, "%s", m->label);
    }
    screen_buttons_set(es, own, n);
}

int mods_event_gui_init(const char *screen, int phase, int width, int height) {
    return mods_event_gui_init_ex(screen, phase, width, height, 0);
}

int mods_event_gui_init_ex(const char *screen, int phase, int width, int height, int cancelled) {
    ModEvent ev;
    int type = phase ? MOD_EV_GUI_INIT_POST : MOD_EV_GUI_INIT_PRE, go = !cancelled;
    if (!g_active) return go || phase;
    if (mods_listened(type)) {
        gui_buttons_pull();
        ev_init(&ev, type, !phase, NULL, NULL, NULL);
        ev.cancelled = !phase && cancelled;
        ev.s0 = screen;
        ev.x = width; ev.y = height;
        ev.data = &g_gui_buttons;
        go = mods_fire(&ev);
        gui_buttons_push();
    }
    /* setWorldAndResolution: Pre, then (not cancelled) this.buttonList.clear() - the mods' buttons too - and initGui */
    if (!phase && go) g_gui_buttons.n = 0;
    return go || phase;
}

/* GuiScreen.drawScreen's "for (GuiButton b : buttonList) b.drawButton(mc, mouseX, mouseY, partialTicks)": the mods'
 * (the screen draws its own) */
static void gui_buttons_draw(int mx, int my) {
    gui_buttons_follow_clears();
    for (int i = 0; i < g_gui_buttons.n; i++) {
        const ModGuiButton *m = &g_gui_buttons.b[i];
        if (m->serial) continue;
        Button b;
        button_init(&b, m->id, m->x, m->y, m->w, m->h, m->label);
        b.enabled = m->enabled;
        b.visible = m->visible;
        button_draw(&b, mx, my);
    }
}

/* ActionPerformedEvent with the list pulled and pushed around it; i0 the pressed button's index in the list.
 * [forgegui5] The handlers get a copy, which becomes the list of the screen the event is for - the old one's when a
 * handler put another screen up (gl() after them), the list of the screen it put up left as its InitGuiEvent left it */
static int gui_action_fire(int type, const char *screen, int *index) {
    ModEvent ev;
    ModGuiButtons copy = {NULL, 0, 0}, *dst;
    unsigned closed = g_gui_closed;
    int ok;
    dst = gl();
    copy.cap = copy.n = dst->n;
    copy.b = xmalloc(sizeof *copy.b * (size_t)(copy.n > 0 ? copy.n : 1));
    if (copy.n) memcpy(copy.b, dst->b, sizeof *copy.b * (size_t)copy.n);
    ev_init(&ev, type, type == MOD_EV_GUI_ACTION_PRE, NULL, NULL, NULL);
    ev.s0 = screen;
    ev.data = &copy;
    ev.i0 = *index;
    ok = mods_fire(&ev);
    *index = ev.i0;
    if (closed != g_gui_closed && !screen_event_old()) { free(copy.b); return ok; }   /* its screen is gone */
    dst = gl();
    free(dst->b);
    *dst = copy;
    return ok;
}

/* the j-th of the mods' buttons in the list (after the screen's own), -1 past the last */
static int gui_mod_button(int j) {
    gui_buttons_follow_clears();
    for (int i = 0; i < gl()->n; i++) if (!gl()->b[i].serial && j-- == 0) return i;
    return -1;
}

/* [forgegui3] the button Pre left (index at in the list, as pulled): the screen's own (*serial), or a mod's - the
 * stand-in the screen's actionPerformed gets (game.h), and the one Post is for */
static void gui_action_picked(int at, unsigned *serial) {
    *serial = 0;
    g_gui_action_mod = -1;
    if (at < 0 || at >= gl()->n) return;
    const ModGuiButton *m = &gl()->b[at];
    if (m->serial) { *serial = m->serial; return; }
    g_gui_action_mod = 0;
    for (int i = 0; i < at; i++) g_gui_action_mod += !gl()->b[i].serial;
    screen_action_mod_button(m->id, m->x, m->y, m->w, m->h, m->enabled, m->visible, m->label);
}

int mods_gui_buttons_press(const char *screen, int x, int y, unsigned *serial) {
    int from = 0;
    return mods_gui_buttons_press_from(screen, x, y, serial, &from);
}

int mods_gui_buttons_press_from(const char *screen, int x, int y, unsigned *serial, int *from) {
    unsigned closed = g_gui_closed;
    *serial = 0;
    if (!g_active) return -1;
    /* GuiScreen.mouseClicked: the next button of the list the press is on (GuiButton.mousePressed), in its order -
     * the mods' here, after the screen's own (gui_screens.h bl_press, game.c screen_mods_press) - [forgegui4] from
     * *from on, which becomes the place after it: the loop goes on past it to the next */
    for (int j = *from, i; (i = gui_mod_button(j)) >= 0; j++) {
        const ModGuiButton *m = &gl()->b[i];
        if (!m->enabled || !m->visible || x < m->x || y < m->y || x >= m->x + m->w || y >= m->y + m->h) continue;
        gui_buttons_pull();
        i = gui_mod_button(j);
        if (mods_listened(MOD_EV_GUI_ACTION_PRE)) {
            int ok = gui_action_fire(MOD_EV_GUI_ACTION_PRE, screen, &i);
            /* [forgegui5] a handler that put another screen up does not end the loop: it goes on over the old one's
             * list (gl()); outside a press that screen is gone */
            if (!ok || (closed != g_gui_closed && !screen_event_old())) { gui_buttons_push(); return 0; }   /* "if (post(event)) break;" */
        }
        gui_action_picked(i, serial);
        gui_buttons_push();
        gui_play_click();   /* guibutton = event.getButton(); guibutton.playPressSound(mc.getSoundHandler()) */
        *from = j + 1;
        return 1;
    }
    return -1;
}

/* [forgegui] the screen's own button, pressed: its place in the list, -1 when it is not in it */
static int gui_button_at(unsigned serial) {
    for (int i = 0; i < gl()->n; i++) if (gl()->b[i].serial == serial) return i;
    return -1;
}

int mods_event_gui_action(const char *screen, int phase, unsigned *serial) {
    int type = phase ? MOD_EV_GUI_ACTION_POST : MOD_EV_GUI_ACTION_PRE, at, ok;
    if (!g_active || !mods_listened(type)) return 1;
    gui_buttons_pull();
    at = *serial ? gui_button_at(*serial) : phase && g_gui_action_mod >= 0 ? gui_mod_button(g_gui_action_mod) : -1;
    ok = gui_action_fire(type, screen, &at);
    /* [forgegui2] Pre: a mod's button setButton picked is what the screen's actionPerformed gets (game.c) */
    if (!phase) gui_action_picked(at, serial);
    gui_buttons_push();
    return ok || phase;
}

int mods_event_gui_screen(const char *screen, int what, int a, int b, int c, float partial, int width, int height, int taken) {
    if (!g_active) return taken;
    switch (what) {
    case GSE_OPEN: return taken;   /* [luagui] InitGuiEvent is mods_event_gui_init's, around initGui (game.c) */
    case GSE_CLOSE:
        /* [forgegui5] a 1: the press's screen, whose loop goes on over it - its buttons kept for that */
        if (a) {
            ModGuiButtons t = g_gui_buttons_old;
            g_gui_buttons_old = g_gui_buttons;
            g_gui_buttons = t;
        }
        g_gui_buttons.n = 0;
        g_gui_closed++;
        return taken;
    case GSE_DRAW:
        gui_fire(MOD_EV_GUI_BACKGROUND_DRAWN, 0, screen, a, b, 0, 0, 0, partial, 0);
        gui_buttons_draw(a, b);
        gui_fire(MOD_EV_GUI_DRAW_POST, 0, screen, a, b, 0, 0, 0, partial, 0);
        return taken;
    case GSE_KEY: return gui_fire(MOD_EV_GUI_KEY_PRE, 1, screen, 0, 0, a, b, 0, 0.0f, taken);
    case GSE_KEY_POST: gui_fire(MOD_EV_GUI_KEY_POST, 0, screen, 0, 0, a, b, 0, 0.0f, 0); return taken;
    case GSE_MOUSE: return gui_fire(MOD_EV_GUI_MOUSE_PRE, 1, screen, a, b, c, 0, 0, 0.0f, taken);
    case GSE_RELEASE: return gui_fire(MOD_EV_GUI_MOUSE_PRE, 1, screen, a, b, c, 1, 0, 0.0f, taken);
    case GSE_WHEEL: return gui_fire(MOD_EV_GUI_MOUSE_PRE, 1, screen, 0, 0, -1, 2, a, 0.0f, taken);
    case GSE_MOUSE_POST: gui_fire(MOD_EV_GUI_MOUSE_POST, 0, screen, a, b, c, 0, 0, 0.0f, 0); return taken;
    case GSE_RELEASE_POST: gui_fire(MOD_EV_GUI_MOUSE_POST, 0, screen, a, b, c, 1, 0, 0.0f, 0); return taken;
    case GSE_WHEEL_POST: gui_fire(MOD_EV_GUI_MOUSE_POST, 0, screen, 0, 0, -1, 2, a, 0.0f, 0); return taken;
    default: return taken;
    }
}

int mods_event_gui_draw_pre(const char *screen, int mouse_x, int mouse_y, float partial) {
    return !gui_fire(MOD_EV_GUI_DRAW_PRE, 1, screen, mouse_x, mouse_y, 0, 0, 0, partial, 0);
}

/* ---- the terrain events (gen_biome.h): the Forge layer's mask as it last answered, and the Lua mods' bits */
static volatile unsigned g_forge_gen_mask_now;

static const int GEV_TO_EV[] = {
    [GEV_POP_PRE] = MOD_EV_POPULATE_PRE, [GEV_POP_POST] = MOD_EV_POPULATE_POST, [GEV_POPULATE] = MOD_EV_POPULATE,
    [GEV_DEC_PRE] = MOD_EV_DECORATE_PRE, [GEV_DEC_POST] = MOD_EV_DECORATE_POST, [GEV_DECORATE] = MOD_EV_DECORATE,
    [GEV_ORE_PRE] = MOD_EV_ORE_GEN_PRE, [GEV_ORE_POST] = MOD_EV_ORE_GEN_POST, [GEV_ORE] = MOD_EV_ORE_GEN,
    [GEV_REPLACE_BIOME_BLOCKS] = MOD_EV_REPLACE_BIOME_BLOCKS, [GEV_INIT_NOISE_FIELD] = MOD_EV_INIT_NOISE_FIELD,
    [GEV_SAPLING] = MOD_EV_SAPLING_GROW_TREE, [GEV_INIT_MAPGEN] = -1, [GEV_GRASS_COLOR] = MOD_EV_BIOME_GRASS_COLOR,
    [GEV_FOLIAGE_COLOR] = MOD_EV_BIOME_FOLIAGE_COLOR, [GEV_WATER_COLOR] = MOD_EV_BIOME_WATER_COLOR,
};
#define N_GEV ((int)(sizeof GEV_TO_EV / sizeof GEV_TO_EV[0]))

static unsigned gen_mask(void) {
    unsigned m = g_mods_forge_gen_mask ? g_mods_forge_gen_mask() : 0, lua = 0;
    g_forge_gen_mask_now = m;
    for (int i = 0; i < N_GEV; i++) if (GEV_TO_EV[i] >= 0 && mods_listened(GEV_TO_EV[i])) lua |= 1u << i;
    return m | lua;
}

static int gen_event(int gev, int type, struct World *w, JRandom *r, int cx, int cz, int x, int y, int z, int flag,
                     int a0, int a1) {
    ModEvent ev;
    int ok = 1, t = gev >= 0 && gev < N_GEV ? GEV_TO_EV[gev] : -1;
    if (g_mods_forge_gen_event && (g_forge_gen_mask_now & (1u << gev))) ok = g_mods_forge_gen_event(gev, type, w, r, cx, cz, x, y, z, flag, a0, a1);
    if (t < 0 || !mods_listened(t)) return ok;
    ev_init(&ev, t, 0, w, NULL, NULL);
    ev.i0 = type;
    switch (gev) {
    case GEV_POP_PRE: case GEV_POP_POST: case GEV_POPULATE:
        ev.x = cx; ev.z = cz; ev.i1 = flag;
        break;
    case GEV_DEC_PRE: case GEV_DEC_POST: case GEV_DECORATE:
        ev.x = cx; ev.z = cz; ev.i1 = flag;
        ev.d0 = x; ev.d1 = y; ev.d2 = z;
        break;
    default:                     /* the ores' corner, a sapling's block */
        ev.x = x; ev.y = y; ev.z = z;
        break;
    }
    ev.i2 = ok ? 0 : -1;         /* what the Forge layer's handlers decided, DENY or not */
    return fire_result(&ev) != -1;
}

static int gen_replace_biome_blocks(struct World *w, int cx, int cz, Primer *p) {
    ModEvent ev;
    int ok = 1;
    if (g_mods_forge_replace_biome_blocks && (g_forge_gen_mask_now & (1u << GEV_REPLACE_BIOME_BLOCKS)))
        ok = g_mods_forge_replace_biome_blocks(w, cx, cz, p);
    if (!mods_listened(MOD_EV_REPLACE_BIOME_BLOCKS)) return ok;
    ev_init(&ev, MOD_EV_REPLACE_BIOME_BLOCKS, 0, w, NULL, NULL);
    ev.x = cx; ev.z = cz;
    ev.data = p;
    ev.i2 = ok ? 0 : -1;
    return fire_result(&ev) != -1;
}

static int gen_init_noise_field(struct World *w, double *field, int n, int x, int y, int z, int sx, int sy, int sz) {
    ModEvent ev;
    int denied = 0;
    if (g_mods_forge_init_noise_field && (g_forge_gen_mask_now & (1u << GEV_INIT_NOISE_FIELD)))
        denied = g_mods_forge_init_noise_field(w, field, n, x, y, z, sx, sy, sz);
    if (!mods_listened(MOD_EV_INIT_NOISE_FIELD)) return denied;
    ev_init(&ev, MOD_EV_INIT_NOISE_FIELD, 0, w, NULL, NULL);
    ev.x = x; ev.y = y; ev.z = z;
    ev.i0 = n;
    ev.d0 = sx; ev.d1 = sy; ev.d2 = sz;
    ev.data = field;
    ev.i2 = denied ? -1 : 0;
    return fire_result(&ev) == -1;
}

/* BiomeEvent.GetGrassColor / GetFoliageColor / GetWaterColor. The chunk mesher's threads ask too, so the Lua mods'
 * answers are kept, as the Forge layer keeps its own, by (event, biome, original colour) until the client's next
 * tick; a thread that is neither the client's nor the server's asks the handlers holding the bus lock only (the
 * mesher must not wait out a server tick, and a colour's handler has no world to look at: g_cur_world is NULL) */
#define BC_SLOTS 4096
typedef struct { uint32_t hi, lo; int color; } BcSlot;
static BcSlot g_bc[BC_SLOTS];
static NetMutex *g_bc_lock;

static int fire_bus_only(ModEvent *ev);

static int biome_color(int gev, int biome, int original) {
    int c = original, t = gev >= 0 && gev < N_GEV ? GEV_TO_EV[gev] : -1;
    if (g_mods_forge_biome_color && (g_forge_gen_mask_now & (1u << gev))) c = g_mods_forge_biome_color(gev, biome, original);
    if (t < 0 || !mods_listened(t) || !g_bc_lock) return c;
    uint32_t hi = ((uint32_t)gev << 16) | ((uint32_t)biome & 0xFFFF) | 0x80000000u, lo = (uint32_t)c;
    int slot = (int)(((hi * 2654435761u) ^ (lo * 40503u)) % BC_SLOTS);
    net_mutex_lock(g_bc_lock);
    if (g_bc[slot].hi == hi && g_bc[slot].lo == lo) { int k = g_bc[slot].color; net_mutex_unlock(g_bc_lock); return k; }
    net_mutex_unlock(g_bc_lock);
    ModEvent ev;
    ev_init(&ev, t, 0, NULL, NULL, NULL);
    ev.i0 = biome;
    ev.i1 = c;
    ev.i2 = c;
    if (thread_is_client() || on_server_thread()) mods_fire(&ev);
    else fire_bus_only(&ev);
    net_mutex_lock(g_bc_lock);
    g_bc[slot].hi = hi; g_bc[slot].lo = lo; g_bc[slot].color = ev.i2;
    net_mutex_unlock(g_bc_lock);
    return ev.i2;
}

static void biome_colors_forget(void) {
    if (!g_bc_lock) return;
    net_mutex_lock(g_bc_lock);
    memset(g_bc, 0, sizeof g_bc);
    net_mutex_unlock(g_bc_lock);
}

/* commands.c's /gamerule: GameRuleChangeEvent (Forge: GameRules.setOrCreateGameRule's ForgeEventFactory hook) */
static void gamerule_changed(struct World *w, const char *name) {
    ModEvent ev;
    if (g_mods_forge_gamerule_changed) g_mods_forge_gamerule_changed(w, name);
    if (!mods_listened(MOD_EV_GAMERULE_CHANGE) || !w || !name) return;
    World *o = w->derived_from ? w->derived_from : w;
    ev_init(&ev, MOD_EV_GAMERULE_CHANGE, 0, w, NULL, NULL);
    ev.s0 = name;
    ev.s1 = nbt_string(o->info.game_rules, name, "");
    mods_fire(&ev);
}

/* spawner.c's WorldEvent.PotentialSpawns (ForgeEventFactory.getPotentialSpawns) */
static int potential_spawns(struct World *w, int cat, int x, int y, int z, ModSpawnEntry *e, int *orig, int n, int max) {
    ModEvent ev;
    ModSpawnList l;
    if (!mods_listened(MOD_EV_POTENTIAL_SPAWNS)) return n;
    l.e = e; l.orig = orig; l.n = n; l.max = max;
    ev_init(&ev, MOD_EV_POTENTIAL_SPAWNS, 1, w, NULL, NULL);
    ev.x = x; ev.y = y; ev.z = z;
    ev.i0 = cat;
    ev.data = &l;
    if (!mods_fire(&ev)) return -1;
    return l.n;
}

static void sound_source(const char *event, int category, double x, double y, double z, int stream) {
    ModEvent ev;
    int type = stream ? MOD_EV_PLAY_STREAMING_SOURCE : MOD_EV_PLAY_SOUND_SOURCE;
    if (!mods_listened(type)) return;
    ev_init(&ev, type, 0, NULL, NULL, NULL);
    ev.s0 = event;
    ev.i0 = category;
    ev.d0 = x; ev.d1 = y; ev.d2 = z;
    mods_fire(&ev);
}

/* ScreenShotHelper.saveScreenshot's ForgeHooksClient.onScreenshot */
int mods_event_screenshot(const char *path, char **file, char **message) {
    return mods_event_screenshot_image(path, NULL, 0, 0, file, message);
}

/* [luagui] with the image (ScreenshotEvent.getImage: the BufferedImage about to be written) */
int mods_event_screenshot_image(const char *path, uint8_t *rgba, int w, int h, char **file, char **message) {
    ModEvent ev;
    int ok;
    *file = NULL;
    *message = NULL;
    if (!mods_listened(MOD_EV_SCREENSHOT)) return 1;
    ev_init(&ev, MOD_EV_SCREENSHOT, 1, NULL, NULL, NULL);
    ev.s0 = path;
    ev.data = rgba;
    ev.x = rgba ? w : 0;
    ev.y = rgba ? h : 0;
    ok = mods_fire(&ev);
    *file = ev.replacement;
    *message = ev.component;
    return ok;
}

void (*g_forge_ticket_event_hook)(int force, int dim, int cx, int cz, const char *mod, int type);   /* [forgegui] */

/* [luagui] ForgeChunkManager.forceChunk / unforceChunk: ForceChunkEvent / UnforceChunkEvent, once per ticket and call */
void mods_event_chunk_force(int force, struct World *w, int dim, int cx, int cz, const char *mod, int ticket_ref, int type) {
    ModEvent ev;
    int t = force ? MOD_EV_FORCE_CHUNK : MOD_EV_UNFORCE_CHUNK;
    if (!mods_listened(t)) return;
    ev_init(&ev, t, 0, w, NULL, NULL);
    ev.x = cx; ev.z = cz;
    ev.i0 = dim;
    ev.i1 = type;
    ev.i2 = ticket_ref;
    ev.s0 = mod;
    mods_fire(&ev);
}

/* [luagui] gen.c's InitMapGenEvent: one for each map generator the generator's constructor makes, in Forge's order
 * (ChunkGeneratorOverworld's, ChunkGeneratorHell's, ChunkGeneratorEnd's) */
static void init_map_gen(struct World *w, int kind) {
    static const int OVERWORLD[] = {EVM_CAVE, EVM_STRONGHOLD, EVM_VILLAGE, EVM_MINESHAFT, EVM_SCATTERED_FEATURE,
                                    EVM_RAVINE, EVM_OCEAN_MONUMENT, EVM_WOODLAND_MANSION, -1};
    static const int HELL[] = {EVM_NETHER_BRIDGE, EVM_NETHER_CAVE, -1};
    static const int END[] = {EVM_END_CITY, -1};
    const int *types = kind == GEN_OVERWORLD ? OVERWORLD : kind == GEN_HELL ? HELL : kind == GEN_END ? END : NULL;
    if (!types || !w || !mods_listened(MOD_EV_INIT_MAP_GEN)) return;
    for (int i = 0; types[i] >= 0; i++) {
        ModEvent ev;
        ev_init(&ev, MOD_EV_INIT_MAP_GEN, 0, w, NULL, NULL);
        ev.i0 = types[i];
        mods_fire(&ev);
    }
}

/* mods_models.c: TextureStitchEvent.Pre / .Post, and ModelBakeEvent - the first one after ColorHandlerEvent.Block and
 * .Item, where the Forge layer posts those (Models.bake) */
void mods_event_models(int what) {
    static int colors_posted;
    ModEvent ev;
    if (!g_active) return;
    if (what == 2 && !colors_posted) {
        colors_posted = 1;
        if (mods_listened(MOD_EV_COLOR_HANDLER_BLOCK)) { ev_init(&ev, MOD_EV_COLOR_HANDLER_BLOCK, 0, NULL, NULL, NULL); mods_fire(&ev); }
        if (mods_listened(MOD_EV_COLOR_HANDLER_ITEM)) { ev_init(&ev, MOD_EV_COLOR_HANDLER_ITEM, 0, NULL, NULL, NULL); mods_fire(&ev); }
    }
    static const int T[3] = {MOD_EV_TEXTURE_STITCH_PRE, MOD_EV_TEXTURE_STITCH_POST, MOD_EV_MODEL_BAKE};
    if (what < 0 || what > 2 || !mods_listened(T[what])) return;
    ev_init(&ev, T[what], 0, NULL, NULL, NULL);
    mods_fire(&ev);
}

/* The engine's hooks the events above hang on: once a mod of either kind is loaded (a game without mods keeps every
 * one NULL, so nothing of this runs in it) */
void mods_install_event_hooks(void) {
    static int done;
    if (done) return;
    done = 1;
    if (!g_bc_lock) g_bc_lock = net_mutex_new();
    g_rm_render_event_hook = rm_render_event;
    g_rm_hand_hook = rm_hand;
    g_gen_event_mask_hook = gen_mask;
    g_gen_event_hook = gen_event;
    g_gen_replace_biome_blocks_hook = gen_replace_biome_blocks;
    g_gen_init_noise_field_hook = gen_init_noise_field;
    g_biome_color_hook = biome_color;
    g_gamerule_changed_hook = gamerule_changed;
    g_mods_potential_spawns_hook = potential_spawns;
    g_sound_source_hook = sound_source;
    g_rw_camera_hook = rw_camera;
    g_rw_fov_hook = rw_fov_event;
    g_hud_overlay_hook = mods_event_render_overlay;
    g_mods_init_map_gen_hook = init_map_gen;   /* [luagui] */
}

/* a dispatch that holds the bus lock alone, for a thread that is neither the client's nor the server's */
static int fire_bus_only(ModEvent *ev) {
    int n;
    if (!g_active || ev->type < 0 || ev->type >= MOD_EV_COUNT) return 1;
    n = g_listener_count[ev->type];
    if (!n || !mods_listened(ev->type)) return 1;
    mods_lock_forge();
    for (int i = 0; i < n; i++) {
        if (ev->cancelled && !g_listeners[ev->type][i].receive_cancelled) continue;
        if (!gate_open(ev->type, &g_listeners[ev->type][i])) continue;
        g_listeners[ev->type][i].fn(g_listeners[ev->type][i].ctx, ev);
        if (!ev->cancellable) ev->cancelled = 0;
    }
    mods_unlock();
    return !ev->cancelled;
}

float mods_event_break_speed(struct Entity *player, int x, int y, int z, uint32_t state, float speed) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_BREAK_SPEED) || !player) return speed;
    ev_init(&ev, MOD_EV_BREAK_SPEED, 1, NULL, player, NULL);
    ev.x = x; ev.y = y; ev.z = z;
    ev.i0 = (int)state;
    ev.f0 = ev.f1 = speed;
    return mods_fire(&ev) ? ev.f1 : -1.0f;
}

int mods_event_harvest_check(struct Entity *player, uint32_t state, int can) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_HARVEST_CHECK) || !player) return can;
    ev_init(&ev, MOD_EV_HARVEST_CHECK, 0, NULL, player, NULL);
    ev.i0 = (int)state;
    ev.i1 = can;
    mods_fire(&ev);
    return ev.i1 != 0;
}

int mods_event_bonemeal(struct World *w, struct Entity *player, int x, int y, int z, uint32_t state) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_BONEMEAL) || !w) return 0;
    ev_init(&ev, MOD_EV_BONEMEAL, 1, w, player, NULL);
    ev.x = x; ev.y = y; ev.z = z;
    ev.i0 = (int)state;
    if (!mods_fire(&ev)) return -1;
    return ev.i1 > 0 ? 1 : ev.i1 < 0 ? -1 : 0;
}

int mods_event_fill_bucket(struct Entity *player, const ItemStack *bucket, int hit, int x, int y, int z, ItemStack *filled) {
    ModEvent ev;
    int r;
    if (!mods_listened(MOD_EV_FILL_BUCKET) || !player) return 0;
    ev_init(&ev, MOD_EV_FILL_BUCKET, 1, NULL, player, NULL);
    const ItemStack *two[2] = {bucket, NULL};
    ev_stacks_copy(&ev, two, 2);
    ev.i0 = hit;
    ev.x = x; ev.y = y; ev.z = z;
    if (!mods_fire(&ev)) r = -1;
    else if (ev.i1 > 0 && ev.nstacks > 1 && !stack_empty(&ev.stacks[1])) {
        *filled = ev.stacks[1];
        memset(&ev.stacks[1], 0, sizeof ev.stacks[1]);
        r = 1;
    } else r = 0;
    mods_event_stacks_free(&ev);
    return r;
}

void mods_event_item_tooltip(const ItemStack *st, struct Entity *player, int advanced, char lines[][256], int *n, int max) {
    ModEvent ev;
    if (!mods_listened(MOD_EV_ITEM_TOOLTIP) || !st) return;
    ev_init(&ev, MOD_EV_ITEM_TOOLTIP, 0, NULL, player, NULL);
    ev.i0 = advanced;
    ev_stacks_copy(&ev, &st, 1);
    ev.lines = *n > 0 ? xmalloc(sizeof(char *) * (size_t)*n) : NULL;
    ev.nlines = *n;
    for (int i = 0; i < *n; i++) ev.lines[i] = xstrdup(lines[i]);
    mods_fire(&ev);
    int k = 0;
    for (int i = 0; i < ev.nlines && k < max; i++) snprintf(lines[k++], 256, "%s", ev.lines[i] ? ev.lines[i] : "");
    *n = k;
    mods_event_lines_free(&ev);
    mods_event_stacks_free(&ev);
}

/* =========================================================================== 6. lifecycle */

void mods_disable(void) { g_disabled = 1; }
int mods_disabled(void) { return g_disabled; }

/* The body of mods_init. Every "nothing to load" path returns from here rather than from mods_init, so that the
 * one summary line below is printed whatever happened: a mod that loads invisibly is indistinguishable from one
 * that failed, which is exactly the complaint this answers. */
static void mods_load(const char *game_dir) {
    static ModFile files[MAX_MOD_FILES];
    int n;
    int loaded = 0;

    g_off_count = 0;
    snprintf(g_mods_dir, sizeof g_mods_dir, "%s/mods", game_dir);
    if (!file_exists(g_mods_dir)) return;                 /* the normal case: no mods directory, nothing to do */

    n = list_mod_files(g_mods_dir, files, MAX_MOD_FILES);
    if (n <= 0) return;

    for (int i = 0; i < n && g_mod_count < MAX_MODS; i++) {
        Mod *m = &g_mods[g_mod_count];
        /* A .jar is a Forge mod, not a Lua one. A build with the Forge layer picks it up straight after this; a
         * build without one would otherwise ignore it in complete silence, which is the worst of both. */
        if (files[i].jar) {
            if (g_jar_count < MAX_MOD_FILES) snprintf(g_jars[g_jar_count], sizeof g_jars[0], "%s", files[i].name);
            g_jar_count++;
#ifdef FORGE
            log_info("mods: %s is a Forge mod, left to the Forge layer", files[i].name);
#else
            log_warn("mods: %s is a Forge mod (.jar) and this build has no Forge layer, so it is ignored "
                     "- build the client with \"make FORGE=yes\" to load it", files[i].name);
#endif
            continue;
        }
        memset(m, 0, sizeof *m);
        snprintf(m->path, sizeof m->path, "%s/%s", g_mods_dir, files[i].name);
        if (!files[i].folder) {
            m->zip = zip_open(m->path);
            if (!m->zip) { fail(files[i].name, "not a readable zip"); continue; }
        }
        if (!read_manifest(m, files[i].name)) {
            if (m->zip) zip_close(m->zip);
            memset(m, 0, sizeof *m);
            continue;
        }
        if (mod_by_id(m->id)) {
            fail(m->id, "a mod with that id is already loaded (%s)", files[i].name);
            if (m->zip) zip_close(m->zip);
            memset(m, 0, sizeof *m);
            continue;
        }
        g_mod_count++;
    }
    mods_apply_states(game_dir);   /* config/fmlModState.properties: modid=false switches a mod off */
    if (!g_mod_count) return;
    sort_by_deps();
    if (!g_mod_count) return;

    if (!modlua_available()) {
        for (int i = 0; i < g_mod_count; i++)
            fail(g_mods[i].id, "this build has no Lua runtime (build with LuaJIT; see docs/manual ch. 19)");
        g_mod_count = 0;
        return;
    }
    if (!modlua_open()) {
        for (int i = 0; i < g_mod_count; i++) fail(g_mods[i].id, "the Lua runtime could not be created");
        g_mod_count = 0;
        return;
    }

    /* g_active has to be on before the entry points run: the Lua API registers event listeners and queues blocks,
     * and both check it. It is turned off again below if every mod failed. */
    g_active = 1;
    g_mods_world_hook = world_event;
    g_mods_chunk_watch_hook = chunk_watch_event;
    g_mods_chunk_data_hook = chunk_data_event;   /* [fgmisc] */
    g_mods_missing_hook = missing_event;         /* [fgmisc] */
    g_fml_hooks = &FML_HOOKS;                    /* [fgmisc] */
    assets_set_fallback(mod_asset_load, mod_asset_list, NULL);
    g_adv_namespaces_hook = forge_namespaces;   /* luareg: the Lua mods' advancements load too */

    /* Coremods first, as FML loads its coremods before any mod: each one's "coremod" file, with sc.core open, in
     * dependency order. A coremod that fails takes its mod with it. */
    modlua_core_phase(1);
    for (int i = 0; i < g_mod_count; i++) {
        Mod *m = &g_mods[i];
        size_t len = 0;
        const char *err = NULL;
        char chunk[200];
        uint8_t *src;
        if (!m->coremod[0]) continue;
        if (!(src = mod_read(m, m->coremod, &len))) { fail(m->id, "coremod \"%s\" is missing", m->coremod); m->coremod[0] = 0; m->loaded = -1; continue; }
        snprintf(chunk, sizeof chunk, "@%s/%s", m->id, m->coremod);
        if (!modlua_run(m->id, chunk, (const char *)src, len, &err)) { fail(m->id, "coremod: %s", err ? err : "failed to load"); m->loaded = -1; }
        else log_info("mods: coremod %s (%s) loaded", m->id, m->coremod);
        free(src);
    }
    modlua_core_phase(0);

    for (int i = 0; i < g_mod_count; i++) {
        Mod *m = &g_mods[i];
        size_t len = 0, tlen = 0;
        const char *err = NULL;
        char chunk[200];
        uint8_t *src, *t;
        if (m->loaded < 0) { m->loaded = 0; continue; }
        src = mod_read(m, m->entry, &len);
        if (!src) { fail(m->id, "entry point \"%s\" is missing", m->entry); continue; }
        /* the coremods' transformers see every entry point, their own mods' too */
        if ((t = modlua_transform_source(m->id, m->entry, src, len, &tlen)) != NULL) { free(src); src = t; len = tlen; }
        snprintf(chunk, sizeof chunk, "@%s/%s", m->id, m->entry);
        if (!modlua_run(m->id, chunk, (const char *)src, len, &err)) {
            fail(m->id, "%s", err ? err : "failed to load");
            free(src);
            continue;
        }
        free(src);
        m->loaded = 1;
        loaded++;
        log_info("mods: loaded %s %s (%s)", m->id, m->version, m->name);
    }

    /* compact out the ones that failed, so g_mods is exactly the mods that are running */
    {
        int k = 0;
        for (int i = 0; i < g_mod_count; i++) {
            if (!g_mods[i].loaded) { if (g_mods[i].zip) zip_close(g_mods[i].zip); continue; }
            if (k != i) g_mods[k] = g_mods[i];
            k++;
        }
        g_mod_count = k;
    }
    if (!loaded) {
        g_active = 0;
        assets_set_fallback(NULL, NULL, NULL); assets_set_override(NULL, NULL);
        mods_reg_clear();   /* luareg */
        modlua_close();
        return;
    }
    modlua_lifecycle("init");
}

/* ------------------------------------------------------------------ ore generation (sc.worldgen.ore) */
#define MAX_MOD_ORES 64
static ModOreDef g_ores_def[MAX_MOD_ORES];
static int g_ore_def_count;
static char g_game_dir_copy[1024];

const char *mods_game_dir(void) { return g_game_dir_copy; }

int mods_worldgen_ore_add(const ModOreDef *def, const char **err) {
    if (g_ore_def_count >= MAX_MOD_ORES) { *err = "too many ore generators"; return 0; }
    if (!def->block[0]) { *err = "an ore generator needs a block"; return 0; }
    if (def->min_y < 0 || def->max_y > 256 || def->max_y <= def->min_y) { *err = "min_y .. max_y must be a range inside 0..256"; return 0; }
    if (def->veins < 1 || def->veins > 128) { *err = "veins must be 1..128"; return 0; }
    if (def->size < 1 || def->size > 64) { *err = "size must be 1..64"; return 0; }
    g_ores_def[g_ore_def_count++] = *def;
    return 1;
}

/* GameRegistry.generateWorld: one Random per chunk, seeded from the world seed and the chunk position exactly as
 * Forge seeds it (note Java's precedence: nextLong() >> 2 + 1 is a shift by three), then every generator in turn. */
#define MAX_POPULATE_LISTENERS 4
static void (*g_populate_listeners[MAX_POPULATE_LISTENERS])(World *w, int cx, int cz, int lo, int hi);
static int g_populate_listener_count;

void mods_populate_listener(void (*fn)(World *w, int cx, int cz, int lo, int hi)) {
    for (int i = 0; i < g_populate_listener_count; i++) if (g_populate_listeners[i] == fn) return;
    if (g_populate_listener_count < MAX_POPULATE_LISTENERS) g_populate_listeners[g_populate_listener_count++] = fn;
}

/* [luastruct] the Lua mods' IWorldGenerators (their own structures, mod_lua_struct.c): weights gives the distinct
 * weights they have in a world, lightest first, fn runs those of one weight */
static int (*g_lua_gen_weights)(const World *w, int *out, int max);
static void (*g_lua_gen_fn)(World *w, int cx, int cz, int weight);

void mods_lua_generators(int (*weights)(const World *w, int *out, int max), void (*fn)(World *w, int cx, int cz, int weight)) {
    g_lua_gen_weights = weights;
    g_lua_gen_fn = fn;
}

static void mods_populate_ores(World *w, int cx, int cz);

static int mods_ores_in(const World *w) {
    for (int i = 0; i < g_ore_def_count; i++) if (g_ores_def[i].dimension == w->dimension) return 1;
    return 0;
}

/* Whether chunk (cx, cz) and the eight around it have all been populated, and none of them is still being: then
 * nothing that populates later can reach the blocks a vein of (cx, cz) may take (a vein of chunk c, like any
 * populator's features, lies in chunks c and c + 1; a populate of chunk d writes into d - 1 .. d + 1 at most). */
static int mods_neighbourhood_populated(World *w, int cx, int cz) {
    for (int dx = -1; dx <= 1; dx++)
        for (int dz = -1; dz <= 1; dz++) {
            Chunk *n = world_get_chunk_if_loaded(w, cx + dx, cz + dz);
            if (!n || !n->terrain_populated || gen_chunk_populating(w, cx + dx, cz + dz)) return 0;
        }
    return 1;
}

/* The Lua mods' ores of every chunk within r of (cx, cz) that owes them and may have them now. */
static void mods_ores_settle(World *w, int cx, int cz, int r) {
    for (int dx = -r; dx <= r; dx++)
        for (int dz = -r; dz <= r; dz++) {
            Chunk *c = world_get_chunk_if_loaded(w, cx + dx, cz + dz);
            if (!c || !c->mod_ores_pending || !mods_neighbourhood_populated(w, cx + dx, cz + dz)) continue;
            c->mod_ores_pending = 0;
            c->is_modified = 1;
            mods_populate_ores(w, cx + dx, cz + dz);
        }
}

/* GameRegistry.generateWorld's loop over sortedGeneratorList: every front end's generators as one list, sorted by
 * weight (registerWorldGenerator's modGenerationWeight, lightest first). Forge orders the generators of one weight
 * as its HashSet of them happens to, which is no order a mod can count on; here the Forge mods' come first, then the
 * Lua mods' in the order they were registered. */
static void mods_generate_world(World *w, int cx, int cz) {
    int wts[64], n = g_lua_gen_weights && g_lua_gen_fn ? g_lua_gen_weights(w, wts, 64) : 0;
    long long lo = INT_MIN;
    for (int i = 0; i < n; i++) {
        for (int k = 0; k < g_populate_listener_count; k++) g_populate_listeners[k](w, cx, cz, (int)lo, wts[i]);
        g_lua_gen_fn(w, cx, cz, wts[i]);
        lo = (long long)wts[i] + 1;
    }
    if (lo <= INT_MAX)
        for (int k = 0; k < g_populate_listener_count; k++) g_populate_listeners[k](w, cx, cz, (int)lo, INT_MAX);
}

/* The end of Chunk.populate: GameRegistry.generateWorld (the Forge mods' IWorldGenerators, through the listeners,
 * and the Lua mods' structures, which are IWorldGenerators in Forge's terms), then the Lua mods' ores. A Lua mod has
 * no place in a Forge installation, so its ores must not change a block any Forge mod's generator would have seen: a
 * vein placed now could take the stone a later neighbour's IndustrialCraft vein is placed into, and a world with Lua mods would differ from one generated by Forge with the same Forge mods
 * everywhere the two overlap. So a chunk's Lua ores wait (Chunk.mod_ores_pending, saved with it) until it and the
 * eight chunks around it have been populated, which no later populate can reach into; they then take only what
 * every generator left, the same whatever order the chunks were generated in. */
static void mods_populate(World *w, int cx, int cz) {
    if (!w || w->is_remote) return;
    mods_generate_world(w, cx, cz);
    if (g_ore_def_count && mods_ores_in(w)) {
        Chunk *c = world_get_chunk_if_loaded(w, cx, cz);
        if (c) c->mod_ores_pending = 1;
        mods_ores_settle(w, cx, cz, 1);
    }
}

/* a chunk was loaded (world.c, after the populates its load set off): a chunk read from disk may owe its ores, and
 * it may be the last of a neighbourhood that was never loaded all at once until now. Its load populated chunks up to
 * one to the north-west of it, which completes the neighbourhoods of chunks up to two away. */
static void mods_chunk_loaded(World *w, int cx, int cz) {
    if (!w || w->is_remote || !g_ore_def_count || !mods_ores_in(w)) return;
    mods_ores_settle(w, cx, cz, 2);
}

static void mods_populate_ores(World *w, int cx, int cz) {
    JRandom r;
    int64_t xs, zs, seed;
    jr_seed(&r, w->info.seed);
    xs = jr_next_long(&r) >> 3;
    zs = jr_next_long(&r) >> 3;
    seed = (int64_t)((uint64_t)xs * (uint64_t)(int64_t)cx + (uint64_t)zs * (uint64_t)(int64_t)cz) ^ w->info.seed;
    for (int i = 0; i < g_ore_def_count; i++) {
        const ModOreDef *d = &g_ores_def[i];
        const Block *b;
        if (d->dimension != w->dimension) continue;
        if (!(b = block_by_name(d->block))) continue;
        jr_seed(&r, seed);
        for (int v = 0; v < d->veins; v++) {
            int x = cx * 16 + jr_next_int_n(&r, 16);
            int y = d->min_y + jr_next_int_n(&r, d->max_y - d->min_y);
            int z = cz * 16 + jr_next_int_n(&r, 16);
            feature_minable(w, &r, x, y, z, LEG(b->id, d->meta), d->size, d->replace);
        }
    }
}

/* FML's ModList in level.dat (world.c): the Lua mods that loaded, with their versions */
static void mod_list_nbt(Nbt *list) {
    for (int i = 0; i < g_mod_count; i++) {
        Nbt *m = nbt_add(list, nbt_new(TAG_COMPOUND, NULL));
        nbt_set_string(m, "ModId", g_mods[i].id);
        nbt_set_string(m, "ModVersion", g_mods[i].version);
    }
}

/* [fgmisc] ------------------------------------------------ FML's handshake (net.h FmlHooks, net_fml.c)
 * The Lua mods present themselves as FML mods: their ids and versions in FML's ModList, after the Forge mods', and a
 * NetworkModHolder's check each (FML's DefaultNetworkChecker over mod.json's acceptableRemoteVersions: "*" takes
 * anything and a vanilla peer, a range takes a version in it, "" this version only - and a server's list is never
 * refused on the client). The Forge layer's part (its mods, FMLNetworkHandler.checkModList, NetworkRegistry.
 * isVanillaAccepted) comes through g_mods_forge_fml. */
const struct FmlHooks *g_mods_forge_fml;

/* ComparableVersion, as far as mods' versions go: dotted numbers compared as numbers, the rest as text */
static int version_cmp(const char *a, const char *b) {
    while (*a || *b) {
        if (isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
            long x = strtol(a, (char **)&a, 10), y = strtol(b, (char **)&b, 10);
            if (x != y) return x < y ? -1 : 1;
        } else if (*a != *b) {
            if (!*a) return isdigit((unsigned char)*b) && atol(b) == 0 ? 0 : -1;
            if (!*b) return isdigit((unsigned char)*a) && atol(a) == 0 ? 0 : 1;
            return (unsigned char)*a < (unsigned char)*b ? -1 : 1;
        } else {
            a++; b++;
        }
        if (*a == '.' || *a == '-') a++;
        if (*b == '.' || *b == '-') b++;
    }
    return 0;
}

/* VersionRange.containsVersion for "[a,b)", "(a,)", "[a]" and the like, several separated by commas */
static int version_in_range(const char *range, const char *v) {
    const char *p = range;
    while (*p) {
        while (*p == ' ' || *p == ',') p++;
        if (*p != '[' && *p != '(') return !version_cmp(range, v);   /* a plain version: that one */
        int lo_inc = *p++ == '[';
        char lo[64] = "", hi[64] = "";
        int k = 0, single = 1;
        while (*p && *p != ',' && *p != ']' && *p != ')' && k < 63) lo[k++] = *p++;
        lo[k] = 0;
        if (*p == ',') {
            single = 0;
            p++;
            k = 0;
            while (*p && *p != ']' && *p != ')' && k < 63) hi[k++] = *p++;
            hi[k] = 0;
        }
        int hi_inc = *p == ']';
        if (*p) p++;
        int ok;
        if (single) ok = !version_cmp(lo, v);
        else ok = (!lo[0] || (lo_inc ? version_cmp(v, lo) >= 0 : version_cmp(v, lo) > 0)) &&
                  (!hi[0] || (hi_inc ? version_cmp(v, hi) <= 0 : version_cmp(v, hi) < 0));
        if (ok) return 1;
    }
    return 0;
}

static int fml_mods(FmlMod *out, int max) {
    int n = g_mods_forge_fml && g_mods_forge_fml->mods ? g_mods_forge_fml->mods(out, max) : 0;
    for (int i = 0; i < g_mod_count && n < max; i++) {
        if (!g_mods[i].loaded) continue;
        snprintf(out[n].id, sizeof out[n].id, "%s", g_mods[i].id);
        snprintf(out[n].version, sizeof out[n].version, "%s", g_mods[i].version);
        n++;
    }
    return n;
}

/* DefaultNetworkChecker.checkCompatible for one Lua mod: NULL, or why */
static const char *lua_mod_check(const Mod *m, const FmlMod *remote, int n, int from_client, char *why, size_t cap) {
    if (!strcmp(m->remote_versions, "*")) return NULL;   /* IgnoredChecker */
    const char *v = NULL;
    for (int i = 0; i < n && !v; i++) if (!strcmp(remote[i].id, m->id)) v = remote[i].version;
    if (v && (m->remote_versions[0] ? version_in_range(m->remote_versions, v) : !strcmp(v, m->version))) return NULL;
    if (!from_client) return NULL;   /* a server's list: FML's client takes it */
    char want[160];
    if (m->remote_versions[0]) snprintf(want, sizeof want, "version range %s", m->remote_versions);
    else snprintf(want, sizeof want, "version %s", m->version);
    if (v) snprintf(why, cap, "Requires %s but client has %s.", want, v);
    else snprintf(why, cap, "Requires %s but mod is not found on client.", want);
    return why;
}

static char *fml_check(const FmlMod *remote, int n, int from_client) {
    char *forge = g_mods_forge_fml && g_mods_forge_fml->check ? g_mods_forge_fml->check(remote, n, from_client) : NULL;
    size_t cap = 4096 + (forge ? strlen(forge) : 0), at = 0;
    char *out = xmalloc(cap), why[256];
    out[0] = 0;
    if (forge) at = (size_t)snprintf(out, cap, "%s", forge);
    for (int i = 0; i < g_mod_count; i++) {
        if (!g_mods[i].loaded || !lua_mod_check(&g_mods[i], remote, n, from_client, why, sizeof why)) continue;
        if (!at) at = (size_t)snprintf(out, cap, "Server Mod rejections:");
        if (at < cap) at += (size_t)snprintf(out + at, cap - at, "\n%s: %s", g_mods[i].name, why);
    }
    free(forge);
    if (!at) { free(out); return NULL; }
    log_info("mods: Rejecting connection %s: %s", from_client ? "CLIENT" : "SERVER", out);
    return out;
}

static int fml_vanilla_ok(int from_client, char *refusing, size_t cap) {
    int ok = g_mods_forge_fml && g_mods_forge_fml->vanilla_ok ? g_mods_forge_fml->vanilla_ok(from_client, refusing, cap) : 1;
    size_t at = refusing && cap ? strlen(refusing) : 0;
    for (int i = 0; from_client && i < g_mod_count; i++) {
        if (!g_mods[i].loaded || !strcmp(g_mods[i].remote_versions, "*")) continue;
        ok = 0;
        if (refusing && at < cap) at += (size_t)snprintf(refusing + at, cap - at, "%s%s", at ? ", " : "", g_mods[i].name);
    }
    return ok;
}

static int fml_channels(const char **out, int max) { return mods_channel_names(out, max); }

static void missing_event(WorldMissing *m);
static const FmlHooks FML_HOOKS = {fml_mods, fml_check, fml_vanilla_ok, fml_channels, missing_event};

/* [fgmisc] FML's missing mappings (world.c g_mods_missing_hook, game.c before a world opens): the Forge layer posts
 * RegistryEvent.MissingMappings for each registry with entries and fills in the mods' answers */
void (*g_mods_forge_missing)(struct WorldMissing *m);
static void missing_event(WorldMissing *m) {
    if (!g_active || !m) return;
    /* r4: the Lua mods' RegistryEvent.MissingMappings, one event per registry with entries, in the order the entries
     * were read (GameData.injectSnapshot walks the registries, posting each one's event) */
    if (mods_listened(MOD_EV_MISSING_MAPPINGS)) {
        char done[32][48];
        int ndone = 0;
        for (int i = 0; i < m->count && ndone < 32; i++) {
            int seen = 0;
            for (int k = 0; k < ndone && !seen; k++) seen = !strcmp(done[k], m->e[i].registry);
            if (seen) continue;
            snprintf(done[ndone++], sizeof done[0], "%s", m->e[i].registry);
            ModEvent ev;
            ev_init(&ev, MOD_EV_MISSING_MAPPINGS, 0, NULL, NULL, NULL);
            ev.s0 = done[ndone - 1];
            ev.data = m;
            mods_fire(&ev);
        }
    }
    if (!g_mods_forge_missing) return;
    mods_lock_forge();
    g_mods_forge_missing(m);
    mods_unlock();
}

/* [fgmisc] Forge's ChunkDataEvent (world.c g_mods_chunk_data_hook): the chunk's compound to the Forge layer, which
 * posts ChunkDataEvent.Load / .Save with it (and keeps its Chunk views and their capabilities by it) */
void (*g_mods_forge_chunk_data)(struct World *w, int cx, int cz, struct Nbt *root, int op);
static void chunk_data_event(World *w, int cx, int cz, Nbt *root, int op) {
    if (!g_active) return;
    /* r4: the Lua mods' ChunkDataEvent.Load / Save, on the server's chunks (AnvilChunkLoader's), before the Forge
     * layer's: a listener reads the compound and adds to it, and what it adds is written */
    if (root && op < 2 && w && !w->is_remote && mods_listened(op ? MOD_EV_CHUNK_DATA_SAVE : MOD_EV_CHUNK_DATA_LOAD)) {
        ModEvent ev;
        ev_init(&ev, op ? MOD_EV_CHUNK_DATA_SAVE : MOD_EV_CHUNK_DATA_LOAD, 0, w, NULL, NULL);
        ev.x = cx;
        ev.z = cz;
        ev.data = root;
        mods_fire(&ev);
    }
    if (!g_mods_forge_chunk_data) return;
    mods_lock_forge();
    g_mods_forge_chunk_data(w, cx, cz, root, op);
    mods_unlock();
}

void mods_init(const char *game_dir) {
    /* the three registry hooks, before anything can go wrong below: blocks_init and item_init run after this and
     * are where the queued registrations become real objects */
    g_mods_blocks_hook = mods_register_blocks;
    g_mods_items_hook = mods_register_items;
    world_add_mod_list_hook(mod_list_nbt);
    g_mods_lang_hook = mods_lang;
    g_mods_creative_hook = mods_creative;
    g_mods_entity_created_hook = mod_entity_created;
    g_mods_entity_tick_hook = mod_entity_tick;
    g_mods_entity_interact_hook = mod_entity_interact;
    g_mods_entity_attack_from_hook = mod_entity_attack_from;
    g_mods_entity_fall_hook = mod_entity_fall;          /* [luaevents] */
    g_crafting_json_hook = mods_json_recipes;           /* [luaevents] */
    g_crafting_mod_loaded_hook = mods_mod_loaded;
    g_world_fml_write_hook = dimensions_world_save;     /* [luaevents] */
    g_sv_track_changed_hook = mod_track_changed;        /* [luaevents] */
    g_mods_gui_lookup_hook = mod_gui_lookup;
    g_mods_gui_click_hook = mod_gui_click;
    g_mods_entity_count_hook = mod_entity_count;
    g_mods_entity_at_hook = mod_entity_at;
    g_mods_dimension_by_id_hook = mods_dimension_by_id;
    g_world_mod_dimension_hook = mod_dimension_info;
    g_sound_mod_domains_hook = mod_asset_domains;
    g_mods_dim_slot_hook = mod_dim_slot;
    g_mods_populate_hook = mods_populate;
    g_mods_chunk_loaded_hook = mods_chunk_loaded;
    g_mods_chunk_event_hook = mods_event_chunk;
    g_mods_neighbor_notify_hook = neighbor_notify_hook;
    g_sound_play_hook = mods_event_play_sound;
    mods_reg_init();   /* luareg: the world's FML/Registries numbering, the biome decorator's hooks */
    g_loot_table_hook = mods_event_loot_table_load;
    g_mods_entity_tracking_hook = mods_entity_tracking;
    g_mods_entity_base_hook = mods_entity_base;
    snprintf(g_game_dir_copy, sizeof g_game_dir_copy, "%s", game_dir ? game_dir : ".");
    if (g_disabled) { log_info("mods: disabled (--no-mods)"); return; }

    mods_load(game_dir);
    if (g_active) mods_install_event_hooks();   /* [luaevents] */

    /* The entity table has no init of its own to hang a hook on - entity_types_init fills it lazily on the
     * first lookup, and entity_type_register_mod calls that itself - so the mod types go in here, once the
     * mods have declared them. */
    mods_register_entities();

    /* One line, always, naming the directory that was searched. Nothing else tells a player whether the mod they
     * dropped in was even seen, so this is printed for the empty and missing cases too. */
    if (g_mod_count || g_failed_count || g_off_count)
        log_info("mods: %s: %d Lua mod(s) loaded, %d failed, %d disabled, %d blocks, %d items, %d mobs, %d dimensions, "
                 "%d screens (main menu -> Mods for the list)",
                 g_mods_dir, g_mod_count, g_failed_count, g_off_count, g_block_def_count, g_item_def_count,
                 g_entity_def_count, g_dim_def_count, g_gui_def_count);
    else if (!file_exists(g_mods_dir))
        log_info("mods: no Lua mods loaded: %s does not exist (create it and put a mod directory, .zip or .jar in it)",
                 g_mods_dir);
    else if (g_jar_count)
        log_info("mods: no Lua mods loaded from %s (%d Forge .jar file(s) there, which the Forge layer handles)",
                 g_mods_dir, g_jar_count);
    else
        log_info("mods: no Lua mods loaded: %s is empty", g_mods_dir);
}

void mods_start(struct Game *g) {
    (void)g;
    if (!g_active) return;
    modlua_lifecycle("ready");
}

void mods_shutdown(void) {
    g_ore_def_count = 0;
    crafting_mods_clear();
    mods_reg_clear();   /* luareg */
    if (!g_active) return;
    modlua_lifecycle("shutdown");
    modlua_close();
    for (int i = 0; i < g_mod_count; i++) if (g_mods[i].zip) zip_close(g_mods[i].zip);
    g_mod_count = 0;
    g_active = 0;
    assets_set_fallback(NULL, NULL, NULL); assets_set_override(NULL, NULL);
    mods_listeners_clear();
}
