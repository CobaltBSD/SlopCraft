/* server_fml.c - FML's handshake on the server (FMLHandshakeServerState, NetworkDispatcher's server half, the
 * registry data it sends): net.h "FML's handshake", net_fml.c for the whole story and the client's half. [fgmisc] */
#include "net.h"
#include "server.h"
#include "server_internal.h"
#include "block.h"
#include "item.h"
#include "world.h"
#include "mods.h"   /* the mod dimensions (g_mods_dimension_by_id_hook) */
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FML_PROTOCOL 2   /* NetworkRegistry.FML_PROTOCOL */
#define MAX_FML_MODS 512
enum { HS_SERVER_HELLO = 0, HS_CLIENT_HELLO = 1, HS_MOD_LIST = 2, HS_REGISTRY_DATA = 3, HS_ACK = 0xFF, HS_RESET = 0xFE };

/* ------------------------------------------------------------------ the registry snapshot (the server's) */
static void full_name(const char *k, char *out, size_t n) {
    if (strchr(k, ':')) snprintf(out, n, "%s", k); else snprintf(out, n, "minecraft:%s", k);
}

/* RegistryData: hasMore, the registry's name, its ids, dummied (none), overrides (none) */
static void write_registry(Buf *b, int which, int more) {
    char name[256];
    int n = 0;
    if (which == 0) { for (int id = 0; id < 4096; id++) if (BLOCKS[id]) n++; }
    else for (int id = 0; id < ITEM_ID_LIMIT; id++) { const Item *it = item_by_id(id); if (it && it->name && it->id == id) n++; }
    pw_u8(b, HS_REGISTRY_DATA);
    pw_bool(b, more);
    pw_string(b, which == 0 ? "minecraft:blocks" : "minecraft:items");
    pw_varint(b, n);
    if (which == 0) {
        for (int id = 0; id < 4096; id++) {
            if (!BLOCKS[id]) continue;
            full_name(BLOCKS[id]->name, name, sizeof name);
            pw_string(b, name);
            pw_varint(b, id);
        }
    } else {
        for (int id = 0; id < ITEM_ID_LIMIT; id++) {
            const Item *it = item_by_id(id);
            if (!it || !it->name || it->id != id) continue;
            full_name(it->name, name, sizeof name);
            pw_string(b, name);
            pw_varint(b, id);
        }
    }
    pw_varint(b, 0);
    pw_varint(b, 0);
}

/* ------------------------------------------------------------------ the server's half (FMLHandshakeServerState) */
enum { SS_START, SS_HELLO, SS_WAITINGCACK, SS_COMPLETE, SS_DONE, SS_ERROR };

typedef struct FmlConn {
    int state;
    int timer;
    ServerPlayer *pending;   /* the player initializeConnectionToPlayer waits with */
} FmlConn;

static void sv_payload(ServerConn *c, const char *channel, const Buf *data) {
    Buf b = {0};
    pw_string(&b, channel);
    if (data && data->len) pw_bytes(&b, data->data, data->len);
    sv_send(c, SP_CUSTOM_PAYLOAD, &b);
    buf_free(&b);
}

static void sv_ack(ServerConn *c, int phase) {
    Buf d = {0};
    pw_u8(&d, HS_ACK);
    pw_u8(&d, phase);
    sv_payload(c, "FML|HS", &d);
    buf_free(&d);
}

static void sv_reject(ServerConn *c, const char *text) {
    sv_log("Network Disconnect: %s", text);   /* NetworkDispatcher.kickWithMessage */
    char *json = sv_text_json(text);
    sv_disconnect(c, json);
    free(json);
    if (c->fml) c->fml->state = SS_ERROR;
}

int fml_server_refuses(ServerConn *c, int marker) {
    c->fml_marker = marker;
    if (!g_fml_hooks) return 0;
    char names[512] = "";
    if (marker || !g_fml_hooks->vanilla_ok || g_fml_hooks->vanilla_ok(1, names, sizeof names)) return 0;
    /* FMLCommonHandler.handleServerHandshake: the login state's SPacketDisconnect */
    sv_log("Disconnecting Player: This server has mods that require FML/Forge to be installed on the client: [%s]", names);
    char *json = sv_text_json("This server has mods that require FML/Forge to be installed on the client. Contact your server admin for more details.");
    Buf b = {0};
    pw_string(&b, json);
    sv_send(c, 0x00, &b);
    buf_free(&b);
    free(json);
    net_conn_flush_blocking(&c->conn, 200);
    c->conn.closed = 1;
    return 1;
}

int fml_server_begin(ServerConn *c, ServerPlayer *sp) {
    if (!g_fml_hooks) return 0;
    if (!c->fml_marker) {
        sv_log("Connection received without FML marker, assuming vanilla.");
        return 0;
    }
    /* NetworkDispatcher.serverInitiateHandshake: the connection is in PLAY, the player not in the world yet; the
     * dimension it will join in goes in the ServerHello (protocol 2), read from its saved data */
    FmlConn *f = xcalloc(1, sizeof *f);
    c->fml = f;
    f->pending = sp;
    c->state = SVC_PLAY;
    int dim = 0;
    World *ow = server_overworld();
    Nbt *tag = ow ? world_read_player_data(ow, sp->uuid_str) : NULL;
    if (tag) { dim = (int)nbt_int(tag, "Dimension", 0); nbt_free(tag); }
    /* DimensionManager.isDimensionRegistered */
    if (dim != 0 && dim != -1 && dim != 1 && !(g_mods_dimension_by_id_hook && g_mods_dimension_by_id_hook(dim))) dim = 0;
    Buf d = {0};
    fml_write_register(&d);
    sv_payload(c, "REGISTER", &d);
    buf_free(&d);
    d = (Buf){0};
    pw_u8(&d, HS_SERVER_HELLO);
    pw_u8(&d, FML_PROTOCOL);
    pw_i32(&d, dim);
    sv_payload(c, "FML|HS", &d);
    buf_free(&d);
    f->state = SS_HELLO;
    return 1;
}

static void server_complete(ServerConn *c) {
    FmlConn *f = c->fml;
    ServerPlayer *sp = f->pending;
    f->pending = NULL;
    f->state = SS_DONE;
    sv_log("[Server thread] Server side modded connection established");   /* completeServerSideConnection */
    if (sp) sv_initialize_connection(c, sp);   /* PlayerList.initializeConnectionToPlayer */
}

void fml_server_packet(ServerConn *c, int id, PRead *r) {
    FmlConn *f = c->fml;
    if (!f || id != CP_CUSTOM_PAYLOAD) return;   /* nothing else is read before the handshake is over */
    char channel[32];
    pr_string(r, channel, sizeof channel, 20);
    if (r->err || strcmp(channel, "FML|HS")) return;   /* REGISTER: the client's channels (fireNetRegistrationEvent) */
    int disc = pr_u8(r);
    if (r->err) return;
    switch (f->state) {
    case SS_HELLO:
        if (disc == HS_CLIENT_HELLO) {
            int proto = pr_u8(r);
            sv_log("Client protocol version %x", proto);
            return;
        }
        if (disc == HS_MOD_LIST) {
            FmlMod *mods = xmalloc(sizeof *mods * MAX_FML_MODS);
            int n = fml_read_mod_list(r, mods, MAX_FML_MODS);
            if (n < 0) { free(mods); sv_reject(c, "Invalid FML mod list"); return; }
            char *text = xmalloc(16384);
            fml_mods_text(mods, n, text, 16384);
            sv_log("Client attempting to join with %d mods : %s", n, text);
            free(text);
            char *rej = g_fml_hooks && g_fml_hooks->check ? g_fml_hooks->check(mods, n, 1) : NULL;
            free(mods);
            if (rej) { sv_reject(c, rej); free(rej); return; }
            f->state = SS_WAITINGCACK;
            Buf d = {0};
            fml_write_mod_list(&d);
            sv_payload(c, "FML|HS", &d);
            buf_free(&d);
        }
        return;
    case SS_WAITINGCACK:
        if (disc != HS_ACK) return;
        f->state = SS_COMPLETE;
        if (!net_conn_is_pipe(&c->conn)) {   /* NetworkDispatcher.IS_LOCAL: the integrated server's own client has them */
            for (int which = 0; which < 2; which++) {
                Buf d = {0};
                write_registry(&d, which, which == 0);
                sv_payload(c, "FML|HS", &d);
                buf_free(&d);
            }
        }
        sv_ack(c, SS_WAITINGCACK);
        return;
    case SS_COMPLETE:
        if (disc != HS_ACK) return;
        sv_ack(c, SS_COMPLETE);
        server_complete(c);
        return;
    default:
        return;
    }
}

int fml_server_handshaking(const ServerConn *c) { return c->fml && c->fml->state != SS_DONE && !c->player; }

void fml_server_tick(ServerConn *c) {
    FmlConn *f = c->fml;
    if (!f || f->state == SS_DONE || f->state == SS_ERROR || c->conn.closed) return;
    /* NetworkDispatcher: a client that never answers is taken for a vanilla one and sent away */
    if (++f->timer == 600) sv_reject(c, "This is modded. No modded response received. Bye!");
}

void fml_conn_free(ServerConn *c) {
    if (!c->fml) return;
    free(c->fml->pending);
    free(c->fml);
    c->fml = NULL;
}

