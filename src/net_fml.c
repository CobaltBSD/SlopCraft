/* net_fml.c - FML's handshake and the registry sync it carries (net.h, "FML's handshake"). [fgmisc]
 *
 * A game with a mod loaded - Lua or Forge - is a Forge game on the wire, as a Forge client and server are; one with
 * none is vanilla, and nothing here runs (g_fml_hooks is NULL: mods.c sets it once a mod is loaded).
 *
 *   C00Handshake          the client's address carries FML's marker ("\0FML\0", which Forge's writes always); a
 *                         server with mods refuses a client without it unless every mod takes a vanilla client
 *                         (FMLCommonHandler.handleServerHandshake: "This server has mods that require FML/Forge
 *                         to be installed on the client.")
 *   NetworkDispatcher     after the login succeeds the server keeps the player out of the world
 *                         (initializeConnectionToPlayer waits) and runs FMLHandshakeServerState on the FML|HS
 *                         channel: REGISTER and ServerHello; the client's ClientHello and ModList, checked against
 *                         every mod's NetworkModHolder (FMLNetworkHandler.checkModList: the Forge mods' own, and
 *                         the Lua mods', which require their version unless their mod.json's
 *                         acceptableRemoteVersions says otherwise); the server's ModList; the acks; on a remote
 *                         connection RegistryData for the blocks and the items, which the client takes as Forge's
 *                         takes it (GameData.injectSnapshot with isLocalWorld false: its own numbers for each name,
 *                         RegistryEvent.MissingMappings for what it lacks, "Fatally missing registry entries"
 *                         for what nobody remaps). Then the player joins.
 *   FMLHandshakeClientState  the client's half: a server that sends JoinGame before a ServerHello is vanilla.
 *
 * The registry sync makes the numbers on the wire the server's: the client's chunks, block changes and stacks are
 * read through the tables it built (fml_block_in, fml_item_in) and its stacks written back through them
 * (fml_item_out), so a mod block or item with another id on each side is the same block or item on both - as a
 * Forge client renumbers its registries to the server's. Over the integrated server's pipe (NetworkDispatcher.
 * IS_LOCAL) no registry data is sent and nothing is translated.
 *
 * This file is the client's half and the messages both halves write; the server's half is server_fml.c, and the
 * tables the codecs read through are net_protocol.c's (fml_set_tables), so a program with only the codecs links. */
#include "net.h"
#include "block.h"
#include "item.h"
#include "world.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const FmlHooks *g_fml_hooks;

#define FML_PROTOCOL 2   /* NetworkRegistry.FML_PROTOCOL */
#define MAX_FML_MODS 512

/* ------------------------------------------------------------------ the messages (FMLHandshakeCodec) */
enum { HS_SERVER_HELLO = 0, HS_CLIENT_HELLO = 1, HS_MOD_LIST = 2, HS_REGISTRY_DATA = 3, HS_ACK = 0xFF, HS_RESET = 0xFE };

/* FML's own containers, which Loader.getActiveModList lists before the mods (MinecraftDummyContainer,
 * MCPDummyContainer, FMLContainer, ForgeModContainer) */
static const FmlMod FML_OWN[] = {
    {"minecraft", "1.12.2"}, {"mcp", "9.42"}, {"FML", "8.0.99.99"}, {"forge", "14.23.5.2860"},
};

int fml_mod_list(FmlMod *out, int max) {
    int n = 0;
    for (size_t i = 0; i < sizeof FML_OWN / sizeof FML_OWN[0] && n < max; i++) out[n++] = FML_OWN[i];
    if (g_fml_hooks && g_fml_hooks->mods) n += g_fml_hooks->mods(out + n, max - n);
    return n;
}

void fml_write_mod_list(Buf *b) {
    FmlMod *mods = xmalloc(sizeof *mods * MAX_FML_MODS);
    int n = fml_mod_list(mods, MAX_FML_MODS);
    pw_u8(b, HS_MOD_LIST);
    pw_varint(b, n);
    for (int i = 0; i < n; i++) { pw_string(b, mods[i].id); pw_string(b, mods[i].version); }
    free(mods);
}

int fml_read_mod_list(PRead *r, FmlMod *out, int max) {
    int n = pr_varint(r);
    if (r->err || n < 0) return -1;
    int k = 0;
    for (int i = 0; i < n && !r->err; i++) {
        FmlMod m;
        pr_string(r, m.id, sizeof m.id, 32767);
        pr_string(r, m.version, sizeof m.version, 32767);
        if (k < max) out[k++] = m;
    }
    return r->err ? -1 : k;
}

/* FMLHandshakeMessage.makeCustomChannelRegistration: "FML|HS", "FML", "FML|MP", then this side's channels, NUL
 * between each */
void fml_write_register(Buf *b) {
    static const char *const OWN[3] = {"FML|HS", "FML", "FML|MP"};
    const char *ch[256];
    int n = g_fml_hooks && g_fml_hooks->channels ? g_fml_hooks->channels(ch, 256) : 0;
    for (int i = 0; i < 3 + n; i++) {
        const char *s = i < 3 ? OWN[i] : ch[i - 3];
        if (i) pw_u8(b, 0);
        pw_bytes(b, (const uint8_t *)s, strlen(s));
    }
}

void fml_mods_text(const FmlMod *m, int n, char *out, size_t cap) {
    size_t at = 0;
    out[0] = 0;
    for (int i = 0; i < n && at < cap; i++) at += (size_t)snprintf(out + at, cap - at, "%s%s@%s", i ? "," : "", m[i].id, m[i].version);
}

/* ------------------------------------------------------------------ C00Handshake */
void fml_write_handshake_host(Buf *b, const char *host) {
    size_t n = strlen(host);
    if (!g_fml_hooks) { pw_string(b, host); return; }
    /* C00Handshake.writePacketData: the address + "\0FML\0" */
    pw_varint(b, (int32_t)(n + 5));
    pw_bytes(b, (const uint8_t *)host, n);
    pw_bytes(b, (const uint8_t *)"\0FML\0", 5);
}

int fml_has_marker(const char *addr, size_t len) {
    for (size_t i = 0; i + 5 <= len; i++) if (!memcmp(addr + i, "\0FML\0", 5)) return 1;
    return 0;
}

/* ------------------------------------------------------------------ the server list's ping */
static void fml_json_str(Buf *b, const char *s) {
    pw_u8(b, '"');
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { pw_u8(b, '\\'); pw_u8(b, c); }
        else if (c < 0x20) { char e[8]; snprintf(e, sizeof e, "\\u%04x", c); pw_bytes(b, (const uint8_t *)e, 6); }
        else pw_u8(b, c);
    }
    pw_u8(b, '"');
}

/* FMLNetworkHandler.enhanceStatusQuery: a modded server's ping says so, with its mods (",\"modinfo\":{...}") */
void fml_status_modinfo(Buf *b) {
    if (!g_fml_hooks) return;
    FmlMod *mods = xmalloc(sizeof *mods * MAX_FML_MODS);
    int n = fml_mod_list(mods, MAX_FML_MODS);
    static const char HEAD[] = ",\"modinfo\":{\"type\":\"FML\",\"modList\":[";
    pw_bytes(b, (const uint8_t *)HEAD, sizeof HEAD - 1);
    for (int i = 0; i < n; i++) {
        if (i) pw_u8(b, ',');
        pw_bytes(b, (const uint8_t *)"{\"modid\":", 9);
        fml_json_str(b, mods[i].id);
        pw_bytes(b, (const uint8_t *)",\"version\":", 11);
        fml_json_str(b, mods[i].version);
        pw_u8(b, '}');
    }
    pw_bytes(b, (const uint8_t *)"]}", 2);
    free(mods);
}

static void full_name(const char *k, char *out, size_t n) {
    if (strchr(k, ':')) snprintf(out, n, "%s", k); else snprintf(out, n, "minecraft:%s", k);
}

/* ------------------------------------------------------------------ the client's half (FMLHandshakeClientState) */
enum { CS_NONE, CS_START, CS_HELLO, CS_WAITINGSERVERDATA, CS_WAITINGSERVERCOMPLETE, CS_PENDINGCOMPLETE, CS_COMPLETE,
       CS_DONE, CS_ERROR };
/* the ack phases are the states' ordinals in FMLHandshakeClientState (START 0 .. DONE 6) */
#define ACK_OF(cs) ((cs) - CS_START)

static int g_cs = CS_NONE, g_local, g_modded_conn;
static char g_reject[1024];


/* the registry data as it arrives */
typedef struct { char name[160]; int id; } RegEntry;
static RegEntry *g_reg[2];
static int g_reg_n[2], g_reg_cap[2];

static void client_payload_send(const char *channel, const Buf *d) { net_send_custom_payload(channel, d->data, d->len); }
static void client_ack(int phase) {
    Buf d = {0};
    pw_u8(&d, HS_ACK);
    pw_u8(&d, phase);
    client_payload_send("FML|HS", &d);
    buf_free(&d);
}

static void reg_clear(void) {
    for (int i = 0; i < 2; i++) { free(g_reg[i]); g_reg[i] = NULL; g_reg_n[i] = g_reg_cap[i] = 0; }
}

void fml_client_reset(void) {
    g_cs = CS_NONE;
    g_modded_conn = 0;
    g_reject[0] = 0;
    fml_set_tables(NULL, NULL, NULL);
    reg_clear();
}

void fml_client_begin(int local) {
    fml_client_reset();
    if (!g_fml_hooks) return;
    g_local = local;
    g_cs = CS_HELLO;   /* START: clientListenForServerHandshake, the connection in PLAY */
}

int fml_client_join_game(void) {
    if (g_cs != CS_HELLO) return g_modded_conn;
    /* NetworkDispatcher.handleVanilla: JoinGame while waiting for the ServerHello - a vanilla server. Forge's client
     * writes its channel registration anyway, and the connection is VANILLA */
    Buf d = {0};
    fml_write_register(&d);
    client_payload_send("REGISTER", &d);
    buf_free(&d);
    g_cs = CS_DONE;
    g_modded_conn = 0;
    log_info("net: [Client thread] Client side vanilla connection established");
    return 0;
}

int fml_client_modded(void) { return g_modded_conn; }

const char *fml_client_rejection(void) { return g_reject[0] ? g_reject : NULL; }

/* GameData.injectSnapshot(server, false, false) for the blocks and the items: each name the server numbers is ours
 * by name, so its number is read as ours; what we lack is the mods' to remap (MissingMappings); what nobody remaps
 * makes the connection fail */
static int inject(void) {
    WorldMissing m;
    memset(&m, 0, sizeof m);
    char full[256];
    fml_set_tables(NULL, NULL, NULL);
    uint16_t *g_block_in = xcalloc(4096, sizeof *g_block_in);
    int32_t *g_item_in = xcalloc(ITEM_ID_LIMIT, sizeof *g_item_in);
    int32_t *g_item_out = xcalloc(ITEM_ID_LIMIT, sizeof *g_item_out);
    for (int i = 0; i < ITEM_ID_LIMIT; i++) g_item_in[i] = g_item_out[i] = -1;
    int any_block = g_reg_n[0] > 0, any_item = g_reg_n[1] > 0;
    if (!any_block) for (int i = 0; i < 4096; i++) g_block_in[i] = (uint16_t)i;
    if (!any_item) for (int i = 0; i < ITEM_ID_LIMIT; i++) g_item_in[i] = g_item_out[i] = i;
    for (int r = 0; r < 2; r++) {
        for (int i = 0; i < g_reg_n[r]; i++) {
            const RegEntry *e = &g_reg[r][i];
            full_name(e->name, full, sizeof full);
            int local = -1;
            if (r == 0) {
                const Block *b = block_by_name(full);
                if (b && b->id >= 0 && b->id < 4096 && BLOCKS[b->id] == b) local = b->id;
                if (local >= 0 && e->id >= 0 && e->id < 4096) g_block_in[e->id] = (uint16_t)local;
            } else {
                const Item *it = item_by_name(full);
                if (it) local = it->id;
                if (local >= 0 && e->id >= 0 && e->id < ITEM_ID_LIMIT) {
                    g_item_in[e->id] = local;
                    if (local < ITEM_ID_LIMIT) g_item_out[local] = e->id;
                }
            }
            if (local >= 0) continue;
            if (m.count == m.cap) { m.cap = m.cap ? m.cap * 2 : 16; m.e = xrealloc(m.e, sizeof m.e[0] * (size_t)m.cap); }
            WorldMissingEntry *me = &m.e[m.count++];
            memset(me, 0, sizeof *me);
            snprintf(me->registry, sizeof me->registry, "%s", r == 0 ? "minecraft:blocks" : "minecraft:items");
            snprintf(me->name, sizeof me->name, "%s", full);
            me->id = e->id;
        }
    }
    int fatal = 0;
    if (m.count > 0) {
        if (g_fml_hooks && g_fml_hooks->missing) g_fml_hooks->missing(&m);
        for (int i = 0; i < m.count; i++) {
            WorldMissingEntry *me = &m.e[i];
            if (me->action == MISSING_REMAP && me->target[0]) {
                if (!strcmp(me->registry, "minecraft:blocks")) {
                    const Block *b = block_by_name(me->target);
                    if (b && me->id >= 0 && me->id < 4096) g_block_in[me->id] = (uint16_t)b->id;
                } else {
                    const Item *it = item_by_name(me->target);
                    if (it && me->id >= 0 && me->id < ITEM_ID_LIMIT) {
                        g_item_in[me->id] = it->id;
                        if (it->id < ITEM_ID_LIMIT) g_item_out[it->id] = me->id;
                    }
                }
            } else if (me->action == MISSING_DEFAULT) {
                fatal++;
                log_warn("net: missing %s entry %s (the server's id %d)", me->registry, me->name, me->id);
            }
        }
    }
    free(m.e);
    reg_clear();
    if (fatal) {
        log_warn("net: Failed to connect to server: there are %d missing registry items", fatal);
        free(g_block_in); free(g_item_in); free(g_item_out);
        return 0;
    }
    fml_set_tables(g_block_in, g_item_in, g_item_out);   /* net_protocol.c reads the wire through them */
    return 1;
}

static void client_hs(Game *g, PRead *r) {
    int disc = pr_u8(r);
    if (r->err) return;
    if (disc == HS_RESET) {   /* DONE + HandshakeReset: back to HELLO (GameData.revertToFrozen) */
        if (g_cs == CS_DONE) { fml_set_tables(NULL, NULL, NULL); g_cs = CS_HELLO; }
        return;
    }
    switch (g_cs) {
    case CS_HELLO: {
        if (disc != HS_SERVER_HELLO) return;
        int proto = pr_u8(r);
        int dim = proto > 1 ? pr_i32(r) : 0;
        (void)dim;
        log_info("net: Server protocol version %x", proto);
        g_cs = CS_WAITINGSERVERDATA;
        Buf d = {0};
        fml_write_register(&d);
        client_payload_send("REGISTER", &d);
        buf_free(&d);
        d = (Buf){0};
        pw_u8(&d, HS_CLIENT_HELLO);
        pw_u8(&d, FML_PROTOCOL);
        client_payload_send("FML|HS", &d);
        buf_free(&d);
        d = (Buf){0};
        fml_write_mod_list(&d);
        client_payload_send("FML|HS", &d);
        buf_free(&d);
        return;
    }
    case CS_WAITINGSERVERDATA: {
        if (disc != HS_MOD_LIST) return;
        FmlMod *mods = xmalloc(sizeof *mods * MAX_FML_MODS);
        int n = fml_read_mod_list(r, mods, MAX_FML_MODS);
        char *rej = n >= 0 && g_fml_hooks && g_fml_hooks->check ? g_fml_hooks->check(mods, n, 0) : NULL;
        free(mods);
        if (rej) {
            g_cs = CS_ERROR;
            snprintf(g_reject, sizeof g_reject, "%s", rej);
            free(rej);
            net_disconnect(g, g_reject);   /* NetworkDispatcher.rejectHandshake on the client: closeChannel(text) */
            return;
        }
        g_cs = g_local ? CS_PENDINGCOMPLETE : CS_WAITINGSERVERCOMPLETE;
        client_ack(ACK_OF(CS_WAITINGSERVERDATA));
        return;
    }
    case CS_WAITINGSERVERCOMPLETE: {
        if (disc != HS_REGISTRY_DATA) return;
        int more = pr_bool(r);
        char name[160];
        pr_string(r, name, sizeof name, 32767);
        int which = !strcmp(name, "minecraft:blocks") ? 0 : !strcmp(name, "minecraft:items") ? 1 : -1;
        int n = pr_varint(r);
        for (int i = 0; i < n && !r->err; i++) {
            RegEntry e;
            pr_string(r, e.name, sizeof e.name, 32767);
            e.id = pr_varint(r);
            if (which < 0) continue;   /* a registry whose numbers nothing here reads off the wire */
            if (g_reg_n[which] == g_reg_cap[which]) {
                g_reg_cap[which] = g_reg_cap[which] ? g_reg_cap[which] * 2 : 256;
                g_reg[which] = xrealloc(g_reg[which], sizeof(RegEntry) * (size_t)g_reg_cap[which]);
            }
            g_reg[which][g_reg_n[which]++] = e;
        }
        if (r->err) return;
        if (more) return;
        if (!inject()) {
            g_cs = CS_ERROR;
            snprintf(g_reject, sizeof g_reject, "Fatally missing registry entries");
            net_disconnect(g, g_reject);
            return;
        }
        g_cs = CS_PENDINGCOMPLETE;
        client_ack(ACK_OF(CS_WAITINGSERVERCOMPLETE));
        return;
    }
    case CS_PENDINGCOMPLETE:
        if (disc != HS_ACK) return;
        g_cs = CS_COMPLETE;
        client_ack(ACK_OF(CS_PENDINGCOMPLETE));
        return;
    case CS_COMPLETE:
        if (disc != HS_ACK) return;
        g_cs = CS_DONE;
        g_modded_conn = 1;
        log_info("net: [Client thread] Client side modded connection established");
        client_ack(ACK_OF(CS_COMPLETE));
        return;
    default:
        return;
    }
}

int fml_client_payload(Game *g, const char *channel, const uint8_t *data, size_t len) {
    if (g_cs == CS_NONE) return 0;
    if (!strcmp(channel, "REGISTER") || !strcmp(channel, "UNREGISTER")) return 1;   /* the server's channels */
    if (strcmp(channel, "FML|HS")) return 0;
    PRead r;
    pr_init(&r, data, len);
    client_hs(g, &r);
    return 1;
}

