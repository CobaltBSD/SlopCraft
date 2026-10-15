/* mods_net.c - named plugin channels for mods (mods.h, "named channels"): Forge's NetworkRegistry channels and the
 * Lua API's sc.net.channel, over SPacketCustomPayload / CPacketCustomPayload with the mod's channel name.
 *
 * The server-side targets are FMLOutboundHandler.OutboundTarget's, with vanilla's player selection: ALL is the
 * player list, DIMENSION the players in one dimension, ALLAROUNDPOINT a sphere test against each player's position
 * (strictly inside, as Forge's d*d < range*range), TRACKING_POINT the players whose PlayerChunkMap watches the
 * chunk, TRACKING_ENTITY the players the EntityTracker has the entity tracked for. */
#include "mods.h"
#include "entity.h"
#include "net.h"
#include "server.h"
#include "server_internal.h"
#include "world.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define MAX_CHANNELS 256
#define MAX_RECEIVERS 4

typedef struct Channel {
    char name[24];
    int receivers;
    ModChannelFn fn[MAX_RECEIVERS];
    void *ctx[MAX_RECEIVERS];
} Channel;

static Channel g_channels[MAX_CHANNELS];
static int g_channel_count;

/* g_mods_channel_server_hook and g_mods_channel_client_hook live with the packet handlers (server_play.c,
 * net_client.c), which are linked into programs that have no mod layer */

static Channel *find(const char *name) {
    for (int i = 0; i < g_channel_count; i++)
        if (!strcmp(g_channels[i].name, name)) return &g_channels[i];
    return NULL;
}

int mods_channel_is_open(const char *name) { return name && find(name) != NULL; }

/* [fgmisc] every channel opened, for FML's REGISTER (net_fml.c) */
int mods_channel_names(const char **out, int max) {
    int n = 0;
    for (int i = 0; i < g_channel_count && n < max; i++) out[n++] = g_channels[i].name;
    return n;
}

static void dispatch(Channel *c, int to_server, int eid, const char *player, const uint8_t *data, size_t len) {
    /* a receiver may open another channel while it runs; the Channel does not move (a fixed array) */
    for (int i = 0; i < c->receivers; i++) c->fn[i](c->ctx[i], c->name, to_server, eid, player, data, len);
}

static int server_hook(ServerPlayer *sp, const char *channel, const uint8_t *data, size_t len) {
    Channel *c = find(channel);
    if (!c) return 0;
    dispatch(c, 1, sp->p ? sp->p->e.id : -1, sp->name, data, len);
    return 1;
}

static int client_hook(const char *channel, const uint8_t *data, size_t len) {
    Channel *c = find(channel);
    if (!c) return 0;
    dispatch(c, 0, -1, NULL, data, len);
    return 1;
}

/* the channels the game itself uses, which a mod may not take over: vanilla's MC|*, FML's handshake and
 * multipart channels, and the Lua API's own */
static int reserved(const char *name) {
    return !strncmp(name, "MC|", 3) || !strcmp(name, "FML") || !strcmp(name, "FML|HS") || !strcmp(name, "FML|MP")
        || !strcmp(name, "FORGE") || !strcmp(name, "REGISTER") || !strcmp(name, "UNREGISTER") || !strcmp(name, "SC|net");
}

int mods_channel_open(const char *name, ModChannelFn fn, void *ctx, const char **err) {
    static char msg[160];
    size_t n = name ? strlen(name) : 0;
    if (n == 0 || n > 20) {
        snprintf(msg, sizeof msg, "channel name \"%s\" must be 1 to 20 characters (the vanilla limit)", name ? name : "");
        if (err) *err = msg;
        return 0;
    }
    if (reserved(name)) {
        snprintf(msg, sizeof msg, "channel \"%s\" belongs to the game", name);
        if (err) *err = msg;
        return 0;
    }
    Channel *c = find(name);
    if (!c) {
        if (g_channel_count == MAX_CHANNELS) {
            if (err) *err = "too many mod channels";
            return 0;
        }
        c = &g_channels[g_channel_count++];
        memset(c, 0, sizeof *c);
        memcpy(c->name, name, n + 1);
    }
    if (fn) {
        if (c->receivers == MAX_RECEIVERS) {
            snprintf(msg, sizeof msg, "channel \"%s\" has too many receivers", name);
            if (err) *err = msg;
            return 0;
        }
        c->fn[c->receivers] = fn;
        c->ctx[c->receivers] = ctx;
        c->receivers++;
    }
    g_mods_channel_server_hook = server_hook;
    g_mods_channel_client_hook = client_hook;
    return 1;
}

void mods_channels_clear(void) {
    g_channel_count = 0;
    g_mods_channel_server_hook = NULL;
    g_mods_channel_client_hook = NULL;
}

static int selects(const ModNetTarget *t, ServerPlayer *sp) {
    Entity *pe = &sp->p->e;
    switch (t->kind) {
    case MOD_NET_ALL: return 1;
    case MOD_NET_PLAYER: return pe->id == t->player_eid;
    case MOD_NET_DIMENSION: return pe->dimension == t->dimension;
    case MOD_NET_AROUND: {
        if (pe->dimension != t->dimension) return 0;
        double dx = t->x - pe->posX, dy = t->y - pe->posY, dz = t->z - pe->posZ;
        return dx * dx + dy * dy + dz * dz < t->range * t->range;
    }
    case MOD_NET_TRACKING_POINT: {
        World *w = sv_world(t->dimension);
        if (!w || pe->dimension != t->dimension) return 0;
        return sv_chunkmap_watching(sp, w, (int)floor(t->x) >> 4, (int)floor(t->z) >> 4);
    }
    case MOD_NET_TRACKING_ENTITY: {
        World *w = sv_world(t->dimension);
        Entity *e = w ? world_entity_by_id(w, t->entity_id) : NULL;
        return e && e != pe && sv_track_is_tracking(sp, e);
    }
    }
    return 0;
}

int mods_channel_players(const ModNetTarget *t, int *eids, int cap) {
    int n = 0;
    if (!t || !server_is_running()) return 0;
    for (int i = 0; i < g_server.player_count; i++) {
        ServerPlayer *sp = g_server.players[i];
        if (!sp || !sp->p || sp->disconnected || !selects(t, sp)) continue;
        if (n < cap && eids) eids[n] = sp->p->e.id;
        n++;
    }
    return n;
}

int mods_channel_send(const char *name, const ModNetTarget *t, const uint8_t *data, size_t len) {
    int n = 0;
    if (!name || !t || !server_is_running()) return 0;
    for (int i = 0; i < g_server.player_count; i++) {
        ServerPlayer *sp = g_server.players[i];
        if (!sp || !sp->p || sp->disconnected || !selects(t, sp)) continue;
        sv_send_payload(sp, name, data, len);
        n++;
    }
    return n;
}

/* ---- the mods' chunk generators (mods.h, MOD_GEN_CUSTOM): kept here with the other small registries */

#define MAX_GENERATORS 64
static struct { char name[96]; ModChunkGenHooks h; } g_gens[MAX_GENERATORS];
static int g_gen_count;

int mods_chunk_generator(const char *name, const ModChunkGenHooks *h) {
    if (!name || !*name || g_gen_count == MAX_GENERATORS) return 0;
    for (int i = 0; i < g_gen_count; i++) if (!strcmp(g_gens[i].name, name)) return 0;
    snprintf(g_gens[g_gen_count].name, sizeof g_gens[0].name, "%s", name);
    g_gens[g_gen_count++].h = *h;
    g_mods_chunk_generate_hook = mods_chunk_generate;
    g_mods_chunk_populate_hook = mods_chunk_populate;
    return 1;
}

int mods_chunk_generate(const char *name, struct World *w, int cx, int cz, uint16_t *primer, uint8_t *biomes) {
    for (int i = 0; i < g_gen_count; i++)
        if (!strcmp(g_gens[i].name, name) && g_gens[i].h.generate) {
            int r;
            mods_lock();
            r = g_gens[i].h.generate(g_gens[i].h.ctx, name, w, cx, cz, primer, biomes);
            mods_unlock();
            return r;
        }
    return 0;
}

void mods_chunk_populate(const char *name, struct World *w, int cx, int cz) {
    for (int i = 0; i < g_gen_count; i++)
        if (!strcmp(g_gens[i].name, name) && g_gens[i].h.populate) {
            mods_lock();
            g_gens[i].h.populate(g_gens[i].h.ctx, name, w, cx, cz);
            mods_unlock();
            return;
        }
}

int mods_channel_send_to_server(const char *name, const uint8_t *data, size_t len) {
    if (!name || g_net.state != NET_PLAY || g_net.conn.closed) return 0;
    net_send_custom_payload(name, data, len);
    return 1;
}
