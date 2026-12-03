/* server_chunks.c - PlayerChunkMap / PlayerChunkMapEntry: which chunks each player is watching, in which order they
 * are generated and sent, and the block changes inside a watched chunk.
 *
 * One map per server world.  An entry exists for every chunk inside some player's view radius; it holds the players
 * watching it, the Chunk once it is loaded, and up to 64 changed block positions since the last flush, exactly as
 * PlayerChunkMapEntry does.  The tick walks the same three lists vanilla walks, in the same order and with the same
 * budgets: the dirty entries first (one SPacketBlockChange, a whole-section SPacketChunkData at 64 changes, or an
 * SPacketMultiBlockChange in between), then up to 49 entries without a chunk (generated inside a wall-clock budget),
 * then up to 81 entries waiting to be sent.  Both of those lists are re-sorted by the distance to the nearest
 * watching player every fourth tick, on the same tick parities vanilla uses (totalWorldTime % 4 == 0 and == 2), so
 * the chunk a player is standing in arrives first.
 *
 * An entry losing its last watcher queues its chunk for unloading (removeEntry -> queueUnload, world.c), and a world
 * no player is in whose provider cannot be respawned in queues every chunk at the end of each tick, as
 * PlayerChunkMap.tick does; an entry adds the time it was watched to its chunk's InhabitedTime
 * (updateChunkInhabitedTime) every 8000 ticks and when it goes.
 *
 * Differences from vanilla, all of them noted where they happen: providePlayerChunk(false) is "already loaded" rather
 * than "read from disk without generating", and the tile entity update tag is the tile's full NBT rather than
 * TileEntity.getUpdateTag's per-class subset. */
#include "mods.h"
#include "options.h"   /* g_view_max */
#include "server_internal.h"
#include "world.h"
#include "gen.h"
#include "util.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct SvChunkEntry {
    int cx, cz;
    ServerPlayer **players;
    int player_count, player_cap;
    Chunk *chunk;
    int sent;                       /* sentToPlayers */
    short changed[64];
    int changes, changed_filter;
    struct SvChunkEntry *hash_next;
    int dirty_listed;
    int64_t last_inhabited;         /* lastUpdateInhabitedTime */
    /* the view past the simulation distance (sv_chunkmap_release, a mod's view only): the chunk went out to every
     * watcher and was let go again - the client keeps it, the server does not hold or tick it */
    uint8_t released;
} SvChunkEntry;

typedef struct SvChunkMap {
    World *w;
    int view;                       /* playerViewRadius */
    SvChunkEntry **hash;
    int hash_cap, hash_count;
    SvChunkEntry **entries;    int entry_count, entry_cap;
    SvChunkEntry **without;    int without_count, without_cap;     /* entriesWithoutChunks */
    SvChunkEntry **pending;    int pending_count, pending_cap;     /* pendingSendToPlayers */
    SvChunkEntry **dirty;      int dirty_count, dirty_cap;
    SvChunkEntry **unlit;      int unlit_count, unlit_cap;         /* sent before Chunk.checkLight succeeded */
    ServerPlayer **players;    int player_count, player_cap;
    int sort_missing, sort_send;
    int release_cursor;             /* sv_chunkmap_release's place in entries: a slice of the list a tick */
    int64_t prev_total_time;
    unsigned removals;              /* entries freed so far: an entry held across a yield is still there if unchanged */
} SvChunkMap;

/* one per world the server holds, the mods' dimensions included: as many as there are worlds (server.h) */
static SvChunkMap **g_maps;
static int g_map_cap;
#define SV_MAX_MAPS g_map_cap

static SvChunkMap *map_of(World *w) {
    for (int i = 0; i < SV_MAX_MAPS; i++) if (g_maps[i] && g_maps[i]->w == w) return g_maps[i];
    return NULL;
}

/* ------------------------------------------------------------------ tiny dynamic arrays */
static void vec_push(SvChunkEntry ***v, int *n, int *cap, SvChunkEntry *e) {
    if (*n == *cap) { *cap = *cap ? *cap * 2 : 16; *v = xrealloc(*v, (size_t)*cap * sizeof **v); }
    (*v)[(*n)++] = e;
}

static int vec_remove(SvChunkEntry **v, int *n, SvChunkEntry *e) {
    for (int i = 0; i < *n; i++)
        if (v[i] == e) { memmove(v + i, v + i + 1, sizeof *v * (size_t)(*n - i - 1)); (*n)--; return 1; }
    return 0;
}

static void pvec_push(ServerPlayer ***v, int *n, int *cap, ServerPlayer *p) {
    if (*n == *cap) { *cap = *cap ? *cap * 2 : 8; *v = xrealloc(*v, (size_t)*cap * sizeof **v); }
    (*v)[(*n)++] = p;
}

static int pvec_remove(ServerPlayer **v, int *n, ServerPlayer *p) {
    for (int i = 0; i < *n; i++)
        if (v[i] == p) { memmove(v + i, v + i + 1, sizeof *v * (size_t)(*n - i - 1)); (*n)--; return 1; }
    return 0;
}

static int pvec_has(ServerPlayer **v, int n, ServerPlayer *p) {
    for (int i = 0; i < n; i++) if (v[i] == p) return 1;
    return 0;
}

/* ------------------------------------------------------------------ the entry map */
static unsigned entry_hash(int cx, int cz) {
    unsigned h = (unsigned)cx * 0x9E3779B1u ^ (unsigned)cz * 0x85EBCA77u;
    return h ^ (h >> 15);
}

static SvChunkEntry *entry_get(SvChunkMap *m, int cx, int cz) {
    if (!m->hash_cap) return NULL;
    for (SvChunkEntry *e = m->hash[entry_hash(cx, cz) & (unsigned)(m->hash_cap - 1)]; e; e = e->hash_next)
        if (e->cx == cx && e->cz == cz) return e;
    return NULL;
}

static void entry_insert(SvChunkMap *m, SvChunkEntry *e) {
    if (m->hash_count * 2 >= m->hash_cap) {
        int cap = m->hash_cap ? m->hash_cap * 2 : 1024;
        SvChunkEntry **h = xcalloc((size_t)cap, sizeof *h);
        for (int i = 0; i < m->hash_cap; i++)
            for (SvChunkEntry *p = m->hash[i], *nx; p; p = nx) {
                nx = p->hash_next;
                unsigned b = entry_hash(p->cx, p->cz) & (unsigned)(cap - 1);
                p->hash_next = h[b];
                h[b] = p;
            }
        free(m->hash);
        m->hash = h;
        m->hash_cap = cap;
    }
    unsigned b = entry_hash(e->cx, e->cz) & (unsigned)(m->hash_cap - 1);
    e->hash_next = m->hash[b];
    m->hash[b] = e;
    m->hash_count++;
}

static void entry_unhash(SvChunkMap *m, SvChunkEntry *e) {
    if (!m->hash_cap) return;
    unsigned b = entry_hash(e->cx, e->cz) & (unsigned)(m->hash_cap - 1);
    for (SvChunkEntry **p = &m->hash[b]; *p; p = &(*p)->hash_next)
        if (*p == e) { *p = e->hash_next; m->hash_count--; return; }
}

/* ------------------------------------------------------------------ chunk packets */
/* SPacketChunkData: the network form of a chunk, mask 65535 for a full chunk (biomes included). */
/* mods_tiles.c: a mod tile entity's getUpdateTag for the chunk packet; NULL without the mod layer */
struct Nbt *(*g_mods_tile_update_tag_hook)(World *w, const struct Nbt *record);

/* The sections' bytes are written first, to put their length in front: into this thread's buffer, kept from packet
 * to packet, rather than one that grows from nothing by doubling (nbt_presize: SC_PRESIZE=0 is that). */
static SC_THREAD_LOCAL Buf t_data;
void sv_chunk_packet_thread_exit(void) { buf_free(&t_data); }

void sv_write_chunk_packet(Buf *b, World *w, Chunk *c, int mask) {
    int full = mask == 65535;
    Buf data = {0};
    if (nbt_presize()) { data = t_data; data.len = 0; }
    int avail = 0;
    for (int i = 0; i < CHUNK_SECTIONS; i++) {
        ChunkSection *s = c->sections[i];
        if (!s || (full && s->block_ref_count == 0) || !(mask & (1 << i))) continue;
        avail |= 1 << i;
        net_write_block_states(&data, s->blocks);
        pw_bytes(&data, s->block_light, 2048);
        if (w->has_sky_light) pw_bytes(&data, s->sky_light, 2048);
    }
    if (full) pw_bytes(&data, c->biomes, 256);
    if (nbt_presize()) buf_reserve(b, 4 + 4 + 1 + 5 + 5 + data.len + 5);   /* the fields below up to the tile count */
    pw_i32(b, c->cx);
    pw_i32(b, c->cz);
    pw_bool(b, full);
    pw_varint(b, avail);
    pw_varint(b, (int32_t)data.len);
    pw_bytes(b, data.data, data.len);
    if (nbt_presize()) t_data = data;   /* kept for the next packet (its size: the largest chunk's sections) */
    else buf_free(&data);
    /* the tile entities of the sections that went out (Chunk.getTileEntityMap, filtered by the mask) */
    Nbt *list = c->tile_entities_nbt;
    int n = 0;
    if (list) for (int i = 0; i < list->count; i++) {
        int y = (int)nbt_int(list->children[i], "y", -1);
        if (y < 0 || (!full && !(mask & (1 << (y >> 4))))) continue;
        n++;
    }
    pw_varint(b, n);
    if (list) for (int i = 0; i < list->count; i++) {
        int y = (int)nbt_int(list->children[i], "y", -1);
        if (y < 0 || (!full && !(mask & (1 << (y >> 4))))) continue;
        /* a mod's tile entity sends its getUpdateTag, from its provider (mods_tiles.c); a vanilla one its class's */
        Nbt *mod = g_mods_tile_update_tag_hook ? g_mods_tile_update_tag_hook(w, list->children[i]) : NULL;
        if (!mod) mod = sv_tile_update_tag(list->children[i]);
        pw_nbt(b, mod ? mod : list->children[i]);
        nbt_free(mod);
    }
}

/* TileEntity.getUpdateTag, class by class. The ones that override it send writeToNBT - the banner, the beacon, the
 * bed, the end gateway, the flower pot, the piston, the sign, the skull and the structure block - and the mob
 * spawner the same less SpawnPotentials; every other vanilla tile entity sends TileEntity.writeInternal alone (id,
 * x, y, z), so a client is never told what is in a chest, a furnace or a shulker box, or what a command block runs.
 * A tile entity of an id vanilla does not have goes out whole. */
Nbt *sv_tile_update_tag(const Nbt *te) {
    if (!te) return NULL;
    static const char *const FULL[] = {"minecraft:banner", "minecraft:beacon", "minecraft:bed", "minecraft:end_gateway",
                                       "minecraft:flower_pot", "minecraft:piston", "minecraft:sign", "minecraft:skull",
                                       "minecraft:structure_block"};
    static const char *const BARE[] = {"minecraft:furnace", "minecraft:chest", "minecraft:ender_chest", "minecraft:jukebox",
                                       "minecraft:dispenser", "minecraft:dropper", "minecraft:noteblock",
                                       "minecraft:brewing_stand", "minecraft:enchanting_table", "minecraft:end_portal",
                                       "minecraft:daylight_detector", "minecraft:hopper", "minecraft:comparator",
                                       "minecraft:command_block", "minecraft:shulker_box"};
    const char *id = nbt_string(te, "id", "");
    if (!strcmp(id, "minecraft:mob_spawner")) {
        Nbt *t = nbt_clone(te);
        for (int i = 0; i < t->count; i++)
            if (t->children[i]->name && !strcmp(t->children[i]->name, "SpawnPotentials")) {
                nbt_free(t->children[i]);
                memmove(t->children + i, t->children + i + 1, sizeof(Nbt *) * (size_t)(t->count - i - 1));
                t->count--;
                break;
            }
        return t;
    }
    /* [items] TileEntityBeacon.writeToNBT has no payment (Items, kept in the compound only while loaded) and no
     * CustomName - what tile_prepare_save leaves out of the save */
    if (!strcmp(id, "minecraft:beacon")) {
        Nbt *t = nbt_clone(te);
        nbt_remove(t, "Items");
        nbt_remove(t, "CustomName");
        return t;
    }
    for (size_t i = 0; i < sizeof FULL / sizeof FULL[0]; i++) if (!strcmp(id, FULL[i])) return nbt_clone(te);
    for (size_t i = 0; i < sizeof BARE / sizeof BARE[0]; i++)
        if (!strcmp(id, BARE[i])) {
            Nbt *t = nbt_new(TAG_COMPOUND, NULL);
            nbt_set_string(t, "id", id);
            nbt_set_int(t, TAG_INT, "x", nbt_int(te, "x", 0));
            nbt_set_int(t, TAG_INT, "y", nbt_int(te, "y", 0));
            nbt_set_int(t, TAG_INT, "z", nbt_int(te, "z", 0));
            return t;
        }
    return nbt_clone(te);
}

/* TileEntity.getUpdatePacket: only the eleven tile types that have one, each with its getUpdateTag - except the
 * command block, whose packet carries its whole writeToNBT and exists only right after somebody opened it
 * (setSendToClient, sv_send_command_block_update). Returns 0 when there is nothing to send. */
int sv_tile_update_packet(Buf *b, World *w, int x, int y, int z) {
    static const char *const IDS[12] = {NULL, "minecraft:mob_spawner", "minecraft:command_block", "minecraft:beacon",
                                        "minecraft:skull", "minecraft:flower_pot", "minecraft:banner",
                                        "minecraft:structure_block", "minecraft:end_gateway", "minecraft:sign",
                                        "minecraft:shulker_box", "minecraft:bed"};
    Nbt *te = tile_get(w, x, y, z);
    if (!te) return 0;
    const char *id = nbt_string(te, "id", "");
    int action = 0;
    for (int i = 1; i < 12; i++) if (!strcmp(id, IDS[i])) { action = i; break; }
    if (!action || action == 2) return 0;
    Nbt *tag = sv_tile_update_tag(te);
    pw_position(b, x, y, z);
    pw_u8(b, action);
    pw_nbt(b, tag);
    nbt_free(tag);
    return 1;
}

void sv_send_block_change(ServerPlayer *sp, World *w, int x, int y, int z) {
    Buf b = {0};
    pw_position(&b, x, y, z);
    pw_varint(&b, sv_state_id(world_get_state(w, x, y, z)));
    sv_pkt(sp, SP_BLOCK_CHANGE, &b);
}

/* EntityPlayerMP.displayGuiCommandBlock: setSendToClient(true) and the command block's update packet, its whole
 * writeToNBT (Command, LastOutput, TrackOutput, auto...), which the open GuiCommandBlock fills itself from */
void sv_send_command_block_update(ServerPlayer *sp, World *w, int x, int y, int z) {
    Nbt *te = tile_get(w, x, y, z);
    if (!te || strcmp(nbt_string(te, "id", ""), "minecraft:command_block")) return;
    Buf b = {0};
    pw_position(&b, x, y, z);
    pw_u8(&b, 2);
    pw_nbt(&b, te);
    sv_pkt(sp, SP_UPDATE_TILE_ENTITY, &b);
}

/* ------------------------------------------------------------------ PlayerChunkMapEntry */
/* mods.c: ChunkWatchEvent.Watch after a chunk went out to a player, UnWatch after it was unloaded there (a mod sends
 * its tile entities' own data then - IndustrialCraft's cables, their connections and colours); NULL without it */
void (*g_mods_chunk_watch_hook)(World *w, struct Entity *player, int cx, int cz, int watch);

static void chunk_watch(World *w, ServerPlayer *sp, int cx, int cz, int watch) {
    if (g_mods_chunk_watch_hook && sp->p) g_mods_chunk_watch_hook(w, &sp->p->e, cx, cz, watch);
}

static void entry_send_to_player(SvChunkMap *m, SvChunkEntry *e, ServerPlayer *sp) {
    if (!e->sent || !e->chunk) return;
    Buf b = {0};
    sv_write_chunk_packet(&b, m->w, e->chunk, 65535);
    sv_pkt(sp, SP_CHUNK_DATA, &b);
    sv_track_chunk_sent(sp, m->w, e->cx, e->cz);   /* EntityTracker.sendLeashedEntitiesInChunk */
    chunk_watch(m->w, sp, e->cx, e->cz, 1);
}

static void entry_send_packet(SvChunkEntry *e, int id, const Buf *b) {
    if (!e->sent) return;
    for (int i = 0; i < e->player_count; i++) {
        Buf c = {0};
        pw_bytes(&c, b->data, b->len);
        sv_pkt(e->players[i], id, &c);
    }
}

void sv_chunkmap_send_to_watchers(World *w, int cx, int cz, int id, const Buf *b) {
    SvChunkMap *m = map_of(w);
    SvChunkEntry *e = m ? entry_get(m, cx, cz) : NULL;
    if (e) entry_send_packet(e, id, b);
}

/* PlayerChunkMapEntry.sendToPlayers: 1 once the chunk exists, is populated and has gone out to every watcher.
 *
 * Vanilla waits for Chunk.isPopulated - ticked, terrain populated and light populated - before the first send. Here
 * the chunk goes out once its terrain is populated, because Chunk.checkLight needs every chunk within two of it
 * loaded (World.checkLight's isAreaLoaded(pos, 17)) and this server neither generates nor keeps those beyond the view
 * radius, so the outer rings of the view would never qualify. A chunk sent before its light was populated is
 * remembered (unlit) and sent once more when it is (sv_chunkmap_tick): until then it has only the straight-down
 * skylight of generation, without checkLight's sideways spread, so the ground under every overhang reached the
 * client black and stayed so. */
static int entry_send_to_players(SvChunkMap *m, SvChunkEntry *e) {
    if (e->sent) return 1;
    if (!e->chunk || !e->chunk->terrain_populated) return 0;
    e->changes = 0;
    e->changed_filter = 0;
    e->sent = 1;
    if (!e->chunk->light_populated) vec_push(&m->unlit, &m->unlit_count, &m->unlit_cap, e);
    Buf b = {0};
    sv_write_chunk_packet(&b, m->w, e->chunk, 65535);
    for (int i = 0; i < e->player_count; i++) {
        Buf c = {0};
        pw_bytes(&c, b.data, b.len);
        sv_pkt(e->players[i], SP_CHUNK_DATA, &c);
        sv_track_chunk_sent(e->players[i], m->w, e->cx, e->cz);
        chunk_watch(m->w, e->players[i], e->cx, e->cz, 1);
    }
    buf_free(&b);
    return 1;
}

/* PlayerChunkMapEntry.updateChunkInhabitedTime */
static void entry_update_inhabited(SvChunkMap *m, SvChunkEntry *e) {
    int64_t t = m->w->info.total_time;
    if (e->chunk) e->chunk->inhabited_time += t - e->last_inhabited;
    e->last_inhabited = t;
}

/* PlayerChunkMap.removeEntry */
static void entry_remove(SvChunkMap *m, SvChunkEntry *e) {
    entry_update_inhabited(m, e);
    entry_unhash(m, e);
    vec_remove(m->entries, &m->entry_count, e);
    vec_remove(m->dirty, &m->dirty_count, e);
    vec_remove(m->pending, &m->pending_count, e);
    vec_remove(m->without, &m->without_count, e);
    vec_remove(m->unlit, &m->unlit_count, e);
    if (e->chunk) world_queue_unload(m->w, e->cx, e->cz);   /* getChunkProvider().queueUnload(chunk) */
    free(e->players);
    free(e);
    m->removals++;
}

static void entry_add_player(SvChunkMap *m, SvChunkEntry *e, ServerPlayer *sp) {
    if (pvec_has(e->players, e->player_count, sp)) return;
    if (!e->player_count) e->last_inhabited = m->w->info.total_time;
    pvec_push(&e->players, &e->player_count, &e->player_cap, sp);
    if (e->sent) entry_send_to_player(m, e, sp);
}

static void entry_remove_player(SvChunkMap *m, SvChunkEntry *e, ServerPlayer *sp) {
    if (!pvec_has(e->players, e->player_count, sp)) return;
    if (e->sent) {
        Buf b = {0};
        pw_i32(&b, e->cx);
        pw_i32(&b, e->cz);
        sv_pkt(sp, SP_UNLOAD_CHUNK, &b);
        chunk_watch(m->w, sp, e->cx, e->cz, 0);
    }
    pvec_remove(e->players, &e->player_count, sp);
    if (e->player_count == 0) entry_remove(m, e);
}

static SvChunkEntry *entry_get_or_create(SvChunkMap *m, int cx, int cz) {
    SvChunkEntry *e = entry_get(m, cx, cz);
    if (e) return e;
    e = xcalloc(1, sizeof *e);
    e->cx = cx;
    e->cz = cz;
    e->chunk = world_get_chunk_if_loaded(m->w, cx, cz);   /* ChunkProviderServer.loadChunk */
    entry_insert(m, e);
    vec_push(&m->entries, &m->entry_count, &m->entry_cap, e);
    if (!e->chunk) vec_push(&m->without, &m->without_count, &m->without_cap, e);
    if (!entry_send_to_players(m, e)) vec_push(&m->pending, &m->pending_count, &m->pending_cap, e);
    return e;
}

/* world.c: the chunk this entry points at is being freed. PlayerChunkMapEntry holds its Chunk across ticks, so
 * the pointer has to go the moment the world lets it go - and the entry goes back on entriesWithoutChunks, which
 * is where it came from, so the next tick loads (or generates) it again and re-sends it to its watchers. */
static void sv_chunk_unloaded(World *w, int cx, int cz) {
    SvChunkMap *m = map_of(w);
    if (!m) return;
    SvChunkEntry *e = entry_get(m, cx, cz);
    if (!e || !e->chunk || e->released) return;
    e->chunk = NULL;
    e->changes = 0;
    e->changed_filter = 0;
    if (e->dirty_listed) { vec_remove(m->dirty, &m->dirty_count, e); e->dirty_listed = 0; }
    vec_push(&m->without, &m->without_count, &m->without_cap, e);
    m->sort_missing = 1;
}

/* ------------------------------------------------------------------ the map */
void sv_chunkmap_init(World *w, int view) {
    if (map_of(w)) return;
    if (g_map_cap < SV_MAX_WORLDS) {   /* the server's thread only: the maps follow the world slots */
        g_maps = xrealloc(g_maps, sizeof *g_maps * (size_t)SV_MAX_WORLDS);
        memset(g_maps + g_map_cap, 0, sizeof *g_maps * (size_t)(SV_MAX_WORLDS - g_map_cap));
        g_map_cap = SV_MAX_WORLDS;
    }
    for (int i = 0; i < SV_MAX_MAPS; i++) {
        if (g_maps[i]) continue;
        SvChunkMap *m = xcalloc(1, sizeof *m);
        m->w = w;
        m->view = view < 3 ? 3 : view > g_view_max ? g_view_max : view;   /* g_view_max: 32 unless a mod raised it */
        m->sort_missing = m->sort_send = 1;
        g_maps[i] = m;
        w->on_chunk_unload = sv_chunk_unloaded;
        return;
    }
    sv_warn("no room for another PlayerChunkMap (dimension %d)", w->dimension);
}

void sv_chunkmap_free(World *w) {
    for (int i = 0; i < SV_MAX_MAPS; i++) {
        SvChunkMap *m = g_maps[i];
        if (!m || m->w != w) continue;
        if (w->on_chunk_unload == sv_chunk_unloaded) w->on_chunk_unload = NULL;
        for (int k = 0; k < m->entry_count; k++) { free(m->entries[k]->players); free(m->entries[k]); }
        free(m->hash); free(m->entries); free(m->without); free(m->pending); free(m->dirty); free(m->unlit); free(m->players);
        free(m);
        g_maps[i] = NULL;
        return;
    }
}

int sv_chunkmap_contains(World *w, int cx, int cz) {
    SvChunkMap *m = map_of(w);
    return m && entry_get(m, cx, cz) != NULL;
}

int sv_chunkmap_watching(ServerPlayer *sp, World *w, int cx, int cz) {
    SvChunkMap *m = map_of(w);
    SvChunkEntry *e = m ? entry_get(m, cx, cz) : NULL;
    return e && e->sent && pvec_has(e->players, e->player_count, sp);
}

/* PlayerChunkMap.getEntry as a mod sees it: the players of the chunk's entry (at most max) and whether the chunk
 * went out to them (sentToPlayers); -1 when the chunk has no entry */
int sv_chunkmap_entry_players(World *w, int cx, int cz, int *sent, ServerPlayer **out, int max) {
    SvChunkMap *m = map_of(w);
    SvChunkEntry *e = m ? entry_get(m, cx, cz) : NULL;
    if (!e) return -1;
    if (sent) *sent = e->sent;
    int n = e->player_count < max ? e->player_count : max;
    for (int i = 0; i < n; i++) out[i] = e->players[i];
    return n;
}

int sv_chunkmap_player_count(World *w) {
    SvChunkMap *m = map_of(w);
    return m ? m->player_count : 0;
}

void sv_chunkmap_add_player(ServerPlayer *sp) {
    World *w = sp->p->e.world;
    SvChunkMap *m = map_of(w);
    if (!m) return;
    int cx = (int)sp->p->e.posX >> 4, cz = (int)sp->p->e.posZ >> 4;
    sp->managed_x = sp->p->e.posX;
    sp->managed_z = sp->p->e.posZ;
    for (int i = cx - m->view; i <= cx + m->view; i++)
        for (int j = cz - m->view; j <= cz + m->view; j++)
            entry_add_player(m, entry_get_or_create(m, i, j), sp);
    pvec_push(&m->players, &m->player_count, &m->player_cap, sp);
    m->sort_missing = m->sort_send = 1;
    sp->chunk_map_added = 1;
    sp->managed_radius = m->view;
}

void sv_chunkmap_remove_player(ServerPlayer *sp, World *w) {
    SvChunkMap *m = map_of(w);
    if (!m || !sp->chunk_map_added) return;
    int cx = (int)sp->managed_x >> 4, cz = (int)sp->managed_z >> 4;
    for (int i = cx - m->view; i <= cx + m->view; i++)
        for (int j = cz - m->view; j <= cz + m->view; j++) {
            SvChunkEntry *e = entry_get(m, i, j);
            if (e) entry_remove_player(m, e, sp);
        }
    pvec_remove(m->players, &m->player_count, sp);
    m->sort_missing = m->sort_send = 1;
    sp->chunk_map_added = 0;
}

static int overlaps(int x, int z, int cx, int cz, int r) {
    int dx = x - cx, dz = z - cz;
    return dx >= -r && dx <= r && dz >= -r && dz <= r;
}

void sv_chunkmap_update_moving(ServerPlayer *sp) {
    World *w = sp->p->e.world;
    SvChunkMap *m = map_of(w);
    if (!m || !sp->chunk_map_added) return;
    int cx = (int)sp->p->e.posX >> 4, cz = (int)sp->p->e.posZ >> 4;
    double dx = sp->managed_x - sp->p->e.posX, dz = sp->managed_z - sp->p->e.posZ;
    if (dx * dx + dz * dz < 64.0) return;
    int ocx = (int)sp->managed_x >> 4, ocz = (int)sp->managed_z >> 4;
    int r = m->view, sx = cx - ocx, sz = cz - ocz;
    if (sx == 0 && sz == 0) return;
    for (int i = cx - r; i <= cx + r; i++)
        for (int j = cz - r; j <= cz + r; j++) {
            if (!overlaps(i, j, ocx, ocz, r)) entry_add_player(m, entry_get_or_create(m, i, j), sp);
            if (overlaps(i - sx, j - sz, cx, cz, r)) continue;
            SvChunkEntry *e = entry_get(m, i - sx, j - sz);
            if (e) entry_remove_player(m, e, sp);
        }
    sp->managed_x = sp->p->e.posX;
    sp->managed_z = sp->p->e.posZ;
    m->sort_missing = m->sort_send = 1;
}

void sv_chunkmap_set_view(World *w, int n) {
    SvChunkMap *m = map_of(w);
    if (!m) return;
    n = n < 3 ? 3 : n > g_view_max ? g_view_max : n;
    if (n == m->view) return;
    int grew = n - m->view > 0;
    for (int k = 0; k < m->player_count; k++) {
        ServerPlayer *sp = m->players[k];
        int cx = (int)sp->p->e.posX >> 4, cz = (int)sp->p->e.posZ >> 4;
        if (grew) {
            for (int i = cx - n; i <= cx + n; i++)
                for (int j = cz - n; j <= cz + n; j++) entry_add_player(m, entry_get_or_create(m, i, j), sp);
        } else {
            for (int i = cx - m->view; i <= cx + m->view; i++)
                for (int j = cz - m->view; j <= cz + m->view; j++) {
                    if (overlaps(i, j, cx, cz, n)) continue;
                    entry_remove_player(m, entry_get_or_create(m, i, j), sp);
                }
        }
    }
    m->view = n;
    m->sort_missing = m->sort_send = 1;
    /* PlayerList.setViewDistance also re-caps the EntityTracker's ranges (EntityTracker.setViewDistance) */
    sv_track_set_view(w, n);
}

/* PlayerChunkMap.markBlockForUpdate -> PlayerChunkMapEntry.blockChanged */
void sv_chunkmap_block_changed(World *w, int x, int y, int z) {
    SvChunkMap *m = map_of(w);
    SvChunkEntry *e = m ? entry_get(m, x >> 4, z >> 4) : NULL;
    if (!e || !e->sent) return;
    if (e->released) {              /* whatever changed it loaded it: the entry holds it again until it is let go */
        Chunk *c = world_get_chunk_if_loaded(w, e->cx, e->cz);
        if (!c) return;
        e->chunk = c;
        e->released = 0;
    }
    if (e->changes == 0 && !e->dirty_listed) {
        e->dirty_listed = 1;
        vec_push(&m->dirty, &m->dirty_count, &m->dirty_cap, e);
    }
    e->changed_filter |= 1 << (y >> 4);
    if (e->changes < 64) {
        short s = (short)((x & 15) << 12 | (z & 15) << 8 | (y & 0xFF));
        for (int i = 0; i < e->changes; i++) if (e->changed[i] == s) return;
        e->changed[e->changes++] = s;
    }
}

/* PlayerChunkMapEntry.update */
static void entry_update(SvChunkMap *m, SvChunkEntry *e) {
    e->dirty_listed = 0;
    if (!e->sent || !e->chunk || e->changes == 0) { e->changes = 0; e->changed_filter = 0; return; }
    if (e->changes == 1) {
        int x = (e->changed[0] >> 12 & 15) + e->cx * 16;
        int y = e->changed[0] & 0xFF;
        int z = (e->changed[0] >> 8 & 15) + e->cz * 16;
        Buf b = {0};
        pw_position(&b, x, y, z);
        pw_varint(&b, sv_state_id(world_get_state(m->w, x, y, z)));
        entry_send_packet(e, SP_BLOCK_CHANGE, &b);
        buf_free(&b);
        Buf t = {0};
        if (sv_tile_update_packet(&t, m->w, x, y, z)) entry_send_packet(e, SP_UPDATE_TILE_ENTITY, &t);
        buf_free(&t);
    } else if (e->changes == 64) {
        Buf b = {0};
        sv_write_chunk_packet(&b, m->w, e->chunk, e->changed_filter);
        entry_send_packet(e, SP_CHUNK_DATA, &b);
        buf_free(&b);
    } else {
        Buf b = {0};
        pw_i32(&b, e->cx);
        pw_i32(&b, e->cz);
        pw_varint(&b, e->changes);
        for (int i = 0; i < e->changes; i++) {
            int x = (e->changed[i] >> 12 & 15) + e->cx * 16;
            int y = e->changed[i] & 0xFF;
            int z = (e->changed[i] >> 8 & 15) + e->cz * 16;
            pw_i16(&b, e->changed[i] & 0xFFFF);
            pw_varint(&b, sv_state_id(world_get_state(m->w, x, y, z)));
        }
        entry_send_packet(e, SP_MULTI_BLOCK_CHANGE, &b);
        buf_free(&b);
        for (int i = 0; i < e->changes; i++) {
            int x = (e->changed[i] >> 12 & 15) + e->cx * 16;
            int y = e->changed[i] & 0xFF;
            int z = (e->changed[i] >> 8 & 15) + e->cz * 16;
            Buf t = {0};
            if (sv_tile_update_packet(&t, m->w, x, y, z)) entry_send_packet(e, SP_UPDATE_TILE_ENTITY, &t);
            buf_free(&t);
        }
    }
    e->changes = 0;
    e->changed_filter = 0;
}

/* Chunk.populate only runs when the +x / +z neighbours are loaded, and only from inside world_get_chunk, so a chunk
 * generated on the outer edge of the view square would stay unpopulated for ever and PlayerChunkMapEntry.sendToPlayers
 * would never let it out. Vanilla gets those neighbours from its other provideChunk callers (entity ticking, light,
 * random ticks); here they are asked for directly - the same one-chunk overscan - and the populate pass is re-run for
 * the chunk itself, which is a no-op once it has happened. */
/* The chunk map's own loading is where a client thread waiting for the mods' tick lock is let in (sv_bus_yield): between
 * two chunks of one entry - its own and the three ensure_populated asks for - and before each populate one load
 * runs (gen.c, g_gen_between_populates_hook), the points where the world is whole. A mod dimension's chunk (the
 * Twilight Forest's) is milliseconds of its Java to generate and tens of them to populate, and one load can be four
 * populates: a long time for a client's tick event to wait. The client's code let in may move a player and so free
 * entries; m->removals tells, and the loop starts over from its lists (the entry in hand may be gone). Without Lua
 * mods sv_bus_yield does nothing and nothing is freed, so the loads are the same, in the same order. */
static int g_map_loading;
static void map_between_populates(void) { if (g_map_loading) sv_bus_yield(); }

static Chunk *map_load(World *w, int cx, int cz) {
    g_gen_between_populates_hook = map_between_populates;
    g_map_loading = 1;
    Chunk *c = world_get_chunk(w, cx, cz);
    g_map_loading = 0;
    return c;
}

/* 0 when the client's code let in freed entries (e may be one of them) */
static int ensure_populated(SvChunkMap *m, World *w, SvChunkEntry *e) {
    unsigned r0 = m->removals;
    int cx = e->cx, cz = e->cz;
    if (!e->chunk || e->chunk->terrain_populated || !w->generator) return 1;
    map_load(w, cx + 1, cz);
    sv_bus_yield();
    if (m->removals != r0) return 0;
    map_load(w, cx, cz + 1);
    sv_bus_yield();
    if (m->removals != r0) return 0;
    map_load(w, cx + 1, cz + 1);
    sv_bus_yield();
    if (m->removals != r0) return 0;
    g_map_loading = 1;
    gen_populate_around(w->generator, w, cx, cz);
    g_map_loading = 0;
    return m->removals == r0;
}

/* ChunkPos.getDistanceSq(Entity) for the closest watcher */
static double entry_closest(SvChunkEntry *e) {
    double best = 1.0e300;
    for (int i = 0; i < e->player_count; i++) {
        Entity *en = &e->players[i]->p->e;
        double dx = (double)e->cx * 16 + 8 - en->posX, dz = (double)e->cz * 16 + 8 - en->posZ;
        double d = dx * dx + dz * dz;
        if (d < best) best = d;
    }
    return best;
}

static int cmp_closest(const void *a, const void *b) {
    double da = entry_closest(*(SvChunkEntry *const *)a), db = entry_closest(*(SvChunkEntry *const *)b);
    return da < db ? -1 : da > db ? 1 : 0;
}

/* The two lists' sort. With a view past 32 (a mod's maximum) the lists hold tens of thousands of entries, and the
 * comparison above works the distance out twice for each of their n log n comparisons: each entry's is worked out
 * once instead, and the pairs sorted. Up to 32 the sort is vanilla's, comparison for comparison. */
typedef struct KeyedEntry { double d; SvChunkEntry *e; } KeyedEntry;
static int cmp_keyed(const void *a, const void *b) {
    double da = ((const KeyedEntry *)a)->d, db = ((const KeyedEntry *)b)->d;
    return da < db ? -1 : da > db ? 1 : 0;
}
static void sort_closest(SvChunkMap *m, SvChunkEntry **v, int n) {
    if (m->view <= OPT_VIEW_VANILLA_MAX || n < 2) { qsort(v, (size_t)n, sizeof *v, cmp_closest); return; }
    KeyedEntry *k = xmalloc(sizeof *k * (size_t)n);
    for (int i = 0; i < n; i++) { k[i].d = entry_closest(v[i]); k[i].e = v[i]; }
    qsort(k, (size_t)n, sizeof *k, cmp_keyed);
    for (int i = 0; i < n; i++) v[i] = k[i].e;
    free(k);
}

/* The view past the simulation distance (g_view_sim, options.h; only a mod's maximum makes a view that large): an
 * entry farther than it from every player watching it is there to be seen, not simulated. Once its chunk has gone out
 * to its watchers lit, and nothing around it still needs it loaded - every chunk within two of it is lit as well (or
 * never can be: the view's outer two rings, whose own light would need chunks past the view), which is what
 * Chunk.checkLight's isAreaLoaded asks of a neighbour, and covers the -x / -z neighbours whose population needs it -
 * the chunk is queued for unloading like any chunk nobody watches, saved, and the entry keeps nothing but its
 * watchers: the client still has the chunk, and a 128-chunk view is not 66 000 chunks held and ticked. An entry that
 * comes back inside the distance (its player moved) goes back on entriesWithoutChunks and its chunk is loaded again,
 * without being sent again. A slice of the entries a tick, the whole list every twenty ticks or so. */
static int entry_far(SvChunkMap *m, SvChunkEntry *e) {
    int sim = g_view_sim;
    for (int i = 0; i < e->player_count; i++) {
        Entity *en = &e->players[i]->p->e;
        int pcx = (int)floor(en->posX / 16.0), pcz = (int)floor(en->posZ / 16.0);
        if (abs(e->cx - pcx) <= sim && abs(e->cz - pcz) <= sim) return 0;
    }
    return e->player_count > 0;
}
/* in the view's outer two rings for every watcher: its light can never be checked (it needs chunks past the view) */
static int entry_edge(SvChunkMap *m, SvChunkEntry *e) {
    int ring = m->view - 2;
    for (int i = 0; i < e->player_count; i++) {
        Entity *en = &e->players[i]->p->e;
        int pcx = (int)floor(en->posX / 16.0), pcz = (int)floor(en->posZ / 16.0);
        if (abs(e->cx - pcx) <= ring && abs(e->cz - pcz) <= ring) return 0;
    }
    return 1;
}
/* the entry at (cx, cz) needs no neighbour loaded any more for its light: none there, let go already, or sent and lit
 * (or never to be lit) */
static int entry_light_done(SvChunkMap *m, int cx, int cz) {
    SvChunkEntry *n = entry_get(m, cx, cz);
    if (!n || n->released) return 1;
    if (!n->sent || !n->chunk) return 0;
    return n->chunk->light_populated || entry_edge(m, n);
}
static void sv_chunkmap_release(SvChunkMap *m) {
    if (m->view <= g_view_sim || !m->entry_count) return;
    int n = m->entry_count / 20 + 64;
    for (int k = 0; k < n && m->entry_count; k++) {
        if (m->release_cursor >= m->entry_count) m->release_cursor = 0;
        SvChunkEntry *e = m->entries[m->release_cursor++];
        if (e->released) {
            if (entry_far(m, e)) continue;
            e->released = 0;            /* simulated again: loaded again, not sent again (the client has it) */
            vec_push(&m->without, &m->without_count, &m->without_cap, e);
            m->sort_missing = 1;
            continue;
        }
        Chunk *c = e->chunk;
        if (!e->sent || !c || e->dirty_listed || e->changes || !entry_far(m, e)) continue;
        if (!c->light_populated && !entry_edge(m, e)) continue;
        int done = 1;
        for (int dz = -2; dz <= 2 && done; dz++)
            for (int dx = -2; dx <= 2 && done; dx++)
                if (dx || dz) done = entry_light_done(m, e->cx + dx, e->cz + dz);
        if (!done) continue;
        entry_update_inhabited(m, e);
        e->chunk = NULL;
        e->released = 1;
        world_queue_unload(m->w, e->cx, e->cz);   /* saved and let go as an unwatched chunk is */
    }
}

/* gen_pool.c: the chunks the loops below are about to load, named to the terrain workers in the order they will get
 * to them - each entry's own chunk and the three ensure_populated asks for beside it - so that their terrain is being
 * generated (or, saved, read) while the chunks before them are populated. The order the loops load them in does not
 * change.
 * Both lists are named, the second after the first because its loop runs second. While the player travels towards
 * +x or +z the pending list is where nearly all the generating is: the new row's entries are created with their
 * chunk already loaded (an earlier row's ensure_populated loaded it as a neighbour), so they never pass through the
 * without list, and their own ensure_populated generates the row beyond. Naming only the without list left the
 * workers idle on that heading and every chunk generated on the server's thread (gen pool hit 0, missed ~60 a
 * second, in SC_TICKLOG's svtick line). */
#define SV_PREFETCH_ENTRIES 24
/* [perf3] ... and both loops get further than 24 entries in one tick: the without loop through 50 (its budget of 49
 * and the one it stops on), the pending loop through every entry up to its 82nd send, with no deadline. A row of new
 * entries at render distance 16 is 33, so the last nine of every row were loaded in the tick that named the first 24
 * and never named themselves: gen pool missed 9-18 a second while travelling, each one a chunk's terrain generated
 * on the server's thread beside two workers that were idle four fifths of the time. Each list is now named as far as
 * its loop can get this tick. Naming decides only where a chunk's terrain is computed (gen_pool.c), and the look-up
 * that skips a loaded chunk leaves Chunk.unload_queued alone (world_prefetch_chunk), so which chunk is loaded when is
 * the loops' as before. SC_PREFETCH_REACH=0 names 24 of each, as before. */
#define SV_PREFETCH_WITHOUT 50
#define SV_PREFETCH_PENDING 82
static int prefetch_reach(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("SC_PREFETCH_REACH");
        on = !(e && e[0] == '0');
    }
    return on;
}
static void prefetch_ahead(SvChunkMap *m) {
    World *w = m->w;
    if (!w->generator || (!m->without_count && !m->pending_count)) return;
    gen_prefetch_round(w->generator);
    int reach = prefetch_reach();
    int named = 0, max = reach ? SV_PREFETCH_WITHOUT : SV_PREFETCH_ENTRIES;
    for (int i = 0; i < m->without_count && named < max; i++) {
        SvChunkEntry *e = m->without[i];
        if (e->chunk) continue;
        named++;
        for (int k = 0; k < 4; k++) world_prefetch_chunk(w, e->cx + (k & 1), e->cz + (k >> 1));
    }
    named = 0;
    max = reach ? SV_PREFETCH_PENDING : SV_PREFETCH_ENTRIES;
    for (int i = 0; i < m->pending_count && named < max; i++) {
        SvChunkEntry *e = m->pending[i];
        if (!e->chunk || e->chunk->terrain_populated) continue;   /* what ensure_populated returns early for */
        named++;
        for (int k = 1; k < 4; k++) world_prefetch_chunk(w, e->cx + (k & 1), e->cz + (k >> 1));
    }
}

/* the end of PlayerChunkMap.tick: a dimension nobody is in, and nobody can respawn in, lets every chunk go */
static void map_queue_when_empty(SvChunkMap *m, World *w) {
    if ((!m || !m->player_count) && !world_dimension_can_respawn(w->dimension)) world_queue_unload_all(w, NULL);
}

void sv_chunkmap_tick(World *w, double gen_budget_seconds) {
    SvChunkMap *m = map_of(w);
    if (!m) { map_queue_when_empty(NULL, w); return; }
    int64_t t = w->info.total_time;
    if (t - m->prev_total_time > 8000) {
        m->prev_total_time = t;
        for (int i = 0; i < m->entry_count; i++) {
            entry_update(m, m->entries[i]);
            entry_update_inhabited(m, m->entries[i]);
        }
        m->dirty_count = 0;
    }
    if (m->dirty_count) {
        for (int i = 0; i < m->dirty_count; i++) entry_update(m, m->dirty[i]);
        m->dirty_count = 0;
    }
    /* the chunks that went out before their light was populated (entry_send_to_players), once again now that it is */
    for (int i = 0; i < m->unlit_count; ) {
        SvChunkEntry *e = m->unlit[i];
        if (!e->chunk || !e->chunk->light_populated) { i++; continue; }
        Buf b = {0};
        sv_write_chunk_packet(&b, m->w, e->chunk, 65535);
        entry_send_packet(e, SP_CHUNK_DATA, &b);
        buf_free(&b);
        m->unlit[i] = m->unlit[--m->unlit_count];
    }
    if (m->sort_missing && t % 4 == 0) {
        m->sort_missing = 0;
        sort_closest(m, m->without, m->without_count);
    }
    if (m->sort_send && t % 4 == 2) {
        m->sort_send = 0;
        sort_closest(m, m->pending, m->pending_count);
    }
    prefetch_ahead(m);
    if (m->without_count) {
        double deadline = net_time() + (gen_budget_seconds > 0 ? gen_budget_seconds : 0.05);
        int budget = 49;
        for (int i = 0; i < m->without_count; ) {
            SvChunkEntry *e = m->without[i];
            if (!e->chunk) {
                /* providePlayerChunk: generate for a player that may generate chunks, else only take a loaded one */
                int may_generate = 0;
                for (int k = 0; k < e->player_count; k++)
                    if (e->players[k]->p->game_type != 3 || gamerule_int(w, "spectatorsGenerateChunks", 1)) { may_generate = 1; break; }
                unsigned r0 = m->removals;
                Chunk *c = may_generate ? map_load(w, e->cx, e->cz) : world_get_chunk_if_loaded(w, e->cx, e->cz);
                if (m->removals != r0) continue;           /* e may be gone: start again from the lists */
                e->chunk = c;
                if (may_generate) {
                    sv_bus_yield();
                    if (m->removals != r0 || !ensure_populated(m, w, e)) continue;
                }
            }
            if (!e->chunk) { i++; continue; }
            memmove(m->without + i, m->without + i + 1, sizeof *m->without * (size_t)(m->without_count - i - 1));
            m->without_count--;
            if (entry_send_to_players(m, e)) vec_remove(m->pending, &m->pending_count, e);
            if (--budget >= 0 && net_time() <= deadline) { sv_bus_yield(); continue; }
            break;
        }
    }
    if (m->pending_count) {
        int budget = 81;
        for (int i = 0; i < m->pending_count; ) {
            SvChunkEntry *e = m->pending[i];
            if (!ensure_populated(m, w, e)) continue;
            if (!entry_send_to_players(m, e)) { i++; sv_bus_yield(); continue; }
            memmove(m->pending + i, m->pending + i + 1, sizeof *m->pending * (size_t)(m->pending_count - i - 1));
            m->pending_count--;
            if (--budget >= 0) { sv_bus_yield(); continue; }
            break;
        }
    }
    sv_chunkmap_release(m);         /* a mod's view past the simulation distance (does nothing otherwise) */
    map_queue_when_empty(m, w);
}

/* WorldServer.saveAllChunks: every loaded chunk no player's map holds is queued for unloading */
static int map_holds(World *w, int cx, int cz) {
    SvChunkMap *m = map_of(w);
    SvChunkEntry *e = m ? entry_get(m, cx, cz) : NULL;
    return e && !e->released;       /* a released entry (the view past the simulation distance) holds nothing */
}
void sv_chunkmap_queue_unwatched(World *w) { world_queue_unload_all(w, map_holds); }

/* world.c: is this chunk within radius chunks of a player watching this world (random ticks, unloading)? */
/* PlayerChunkMap.getChunkIterator, the chunks WorldServer.updateBlocks ticks: the entries in list order, and of those
 * with a chunk, every one whose terrain is populated but whose light is not, every one that has never been ticked,
 * and every one with a watching player who is not a spectator closer than 128 blocks to its centre
 * (PlayerChunkMapEntry.hasPlayerMatchingInRange). *out is malloc'd; returns the count. */
int sv_chunkmap_tick_chunks(World *w, Chunk ***out) {
    SvChunkMap *m = map_of(w);
    *out = NULL;
    int entries = m ? m->entry_count : 0;
    if (!entries && !w->forced_count) return 0;
    Chunk **list = xmalloc(sizeof(Chunk *) * (size_t)(entries + w->forced_count + 1));
    int n = 0;
    /* ForgeChunkManager.getPersistentChunksIterableFor: the forced chunks first, then the map's, each chunk once */
    for (int i = 0; i < w->forced_count; i++) {
        Chunk *c = world_get_chunk_if_loaded(w, w->forced[i * 2], w->forced[i * 2 + 1]);
        int dup = 0;
        for (int k = 0; c && k < n && !dup; k++) dup = list[k] == c;
        if (c && !dup) list[n++] = c;
    }
    int forced_n = n;
    for (int i = 0; i < entries; i++) {
        SvChunkEntry *en = m->entries[i];
        Chunk *c = en->chunk;
        if (!c) continue;
        int dup = 0;
        for (int k = 0; k < forced_n && !dup; k++) dup = list[k] == c;
        if (dup) continue;
        int take = (!c->light_populated && c->terrain_populated) || !c->ticked;
        for (int k = 0; !take && k < en->player_count; k++) {
            Player *p = en->players[k]->p;
            if (!p || p->game_type == 3) continue;
            double dx = (double)(en->cx * 16 + 8) - p->e.posX, dz = (double)(en->cz * 16 + 8) - p->e.posZ;
            take = dx * dx + dz * dz < 128.0 * 128.0;
        }
        if (take) list[n++] = c;
    }
    *out = list;
    return n;
}

/* ------------------------------------------------------------------ the Forge layer's PlayerChunkMap [fgmisc]
 * op 0 getOrCreateEntry(cx, cz).addPlayer(sp), 1 the entry's removePlayer(sp), 2 removeEntry (dropped as it is, nobody
 * told), 3 addPlayer(sp), 4 removePlayer(sp) */
void sv_chunkmap_op(World *w, int op, int cx, int cz, ServerPlayer *sp) {
    SvChunkMap *m = map_of(w);
    if (!m) return;
    SvChunkEntry *e;
    switch (op) {
    case 0: if (sp) { entry_add_player(m, entry_get_or_create(m, cx, cz), sp); m->sort_missing = m->sort_send = 1; } break;
    case 1: if (sp && (e = entry_get(m, cx, cz))) entry_remove_player(m, e, sp); break;
    case 2: if ((e = entry_get(m, cx, cz))) entry_remove(m, e); break;
    case 3: if (sp && sp->p && sp->p->e.world == w && !sp->chunk_map_added) sv_chunkmap_add_player(sp); break;
    case 4: if (sp) sv_chunkmap_remove_player(sp, w); break;
    default: break;
    }
}
