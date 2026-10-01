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
 * Differences from vanilla, all of them noted where they happen: an entry losing its last watcher does not queue the
 * chunk for unloading (the integrated server shares its world with the host's client, which owns chunk unloading),
 * providePlayerChunk(false) is "already loaded" rather than "read from disk without generating", and the tile entity
 * update tag is the tile's full NBT rather than TileEntity.getUpdateTag's per-class subset. */
#include "mods.h"
#include "server_internal.h"
#include "world.h"
#include "gen.h"
#include "util.h"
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
    ServerPlayer **players;    int player_count, player_cap;
    int sort_missing, sort_send;
    int64_t prev_total_time;
} SvChunkMap;

#define SV_MAX_MAPS SV_MAX_WORLDS     /* one per world the server can hold, the mods' dimensions included */
static SvChunkMap *g_maps[SV_MAX_MAPS];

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

void sv_write_chunk_packet(Buf *b, World *w, Chunk *c, int mask) {
    int full = mask == 65535;
    Buf data = {0};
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
    pw_i32(b, c->cx);
    pw_i32(b, c->cz);
    pw_bool(b, full);
    pw_varint(b, avail);
    pw_varint(b, (int32_t)data.len);
    pw_bytes(b, data.data, data.len);
    buf_free(&data);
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

void sv_send_tile_entity(ServerPlayer *sp, World *w, int x, int y, int z) {
    Buf b = {0};
    if (sv_tile_update_packet(&b, w, x, y, z)) sv_pkt(sp, SP_UPDATE_TILE_ENTITY, &b);
    else buf_free(&b);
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

/* PlayerChunkMapEntry.sendToPlayers: 1 once the chunk exists, is populated and has gone out to every watcher */
static int entry_send_to_players(SvChunkMap *m, SvChunkEntry *e) {
    if (e->sent) return 1;
    if (!e->chunk || !e->chunk->terrain_populated) return 0;
    e->changes = 0;
    e->changed_filter = 0;
    e->sent = 1;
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

static void entry_remove(SvChunkMap *m, SvChunkEntry *e) {
    entry_unhash(m, e);
    vec_remove(m->entries, &m->entry_count, e);
    vec_remove(m->dirty, &m->dirty_count, e);
    vec_remove(m->pending, &m->pending_count, e);
    vec_remove(m->without, &m->without_count, e);
    /* vanilla: getChunkProvider().queueUnload(chunk). Here the World the server owns unloads its own chunks
     * (world_unload_far_chunks, driven by sv_unload_far_chunks), so nothing is queued here. */
    free(e->players);
    free(e);
}

static void entry_add_player(SvChunkMap *m, SvChunkEntry *e, ServerPlayer *sp) {
    if (pvec_has(e->players, e->player_count, sp)) return;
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
    if (!e || !e->chunk) return;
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
    for (int i = 0; i < SV_MAX_MAPS; i++) {
        if (g_maps[i]) continue;
        SvChunkMap *m = xcalloc(1, sizeof *m);
        m->w = w;
        m->view = view < 3 ? 3 : view > 32 ? 32 : view;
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
        free(m->hash); free(m->entries); free(m->without); free(m->pending); free(m->dirty); free(m->players);
        free(m);
        g_maps[i] = NULL;
        return;
    }
}

/* the host changed dimension: the old World is about to be freed, so drop every entry without touching it */
void sv_chunkmap_rebind(World *old_w, World *new_w) {
    for (int i = 0; i < SV_MAX_MAPS; i++) {
        SvChunkMap *m = g_maps[i];
        if (!m || m->w != old_w) continue;
        for (int k = 0; k < m->entry_count; k++) { free(m->entries[k]->players); free(m->entries[k]); }
        free(m->hash);
        m->hash = NULL;
        m->hash_cap = m->hash_count = 0;
        m->entry_count = m->without_count = m->pending_count = m->dirty_count = m->player_count = 0;
        m->w = new_w;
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
    n = n < 3 ? 3 : n > 32 ? 32 : n;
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
static void ensure_populated(World *w, SvChunkEntry *e) {
    if (!e->chunk || e->chunk->terrain_populated || !w->generator) return;
    world_get_chunk(w, e->cx + 1, e->cz);
    world_get_chunk(w, e->cx, e->cz + 1);
    world_get_chunk(w, e->cx + 1, e->cz + 1);
    gen_populate_around(w->generator, w, e->cx, e->cz);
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

/* gen_pool.c: the chunks the loop below is about to load, named to the terrain workers in the order it will get to
 * them - each entry's own chunk and the three ensure_populated asks for beside it - so that their terrain is being
 * generated (or, saved, read) while the chunks before them are populated. The order the loop loads them in does not
 * change. */
#define SV_PREFETCH_ENTRIES 24
static void prefetch_ahead(SvChunkMap *m) {
    World *w = m->w;
    if (!w->generator || !m->without_count) return;
    gen_prefetch_round(w->generator);
    int named = 0;
    for (int i = 0; i < m->without_count && named < SV_PREFETCH_ENTRIES; i++) {
        SvChunkEntry *e = m->without[i];
        if (e->chunk) continue;
        named++;
        for (int k = 0; k < 4; k++) world_prefetch_chunk(w, e->cx + (k & 1), e->cz + (k >> 1));
    }
}

void sv_chunkmap_tick(World *w, double gen_budget_seconds) {
    SvChunkMap *m = map_of(w);
    if (!m) return;
    int64_t t = w->info.total_time;
    if (t - m->prev_total_time > 8000) {
        m->prev_total_time = t;
        for (int i = 0; i < m->entry_count; i++) entry_update(m, m->entries[i]);
        m->dirty_count = 0;
    }
    if (m->dirty_count) {
        for (int i = 0; i < m->dirty_count; i++) entry_update(m, m->dirty[i]);
        m->dirty_count = 0;
    }
    if (m->sort_missing && t % 4 == 0) {
        m->sort_missing = 0;
        qsort(m->without, (size_t)m->without_count, sizeof *m->without, cmp_closest);
    }
    if (m->sort_send && t % 4 == 2) {
        m->sort_send = 0;
        qsort(m->pending, (size_t)m->pending_count, sizeof *m->pending, cmp_closest);
    }
    if (m->without_count) {
        prefetch_ahead(m);
        double deadline = net_time() + (gen_budget_seconds > 0 ? gen_budget_seconds : 0.05);
        int budget = 49;
        for (int i = 0; i < m->without_count; ) {
            SvChunkEntry *e = m->without[i];
            if (!e->chunk) {
                /* providePlayerChunk: generate for a player that may generate chunks, else only take a loaded one */
                int may_generate = 0;
                for (int k = 0; k < e->player_count; k++)
                    if (e->players[k]->p->game_type != 3 || gamerule_int(w, "spectatorsGenerateChunks", 1)) { may_generate = 1; break; }
                e->chunk = may_generate ? world_get_chunk(w, e->cx, e->cz) : world_get_chunk_if_loaded(w, e->cx, e->cz);
                if (may_generate) ensure_populated(w, e);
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
            ensure_populated(w, e);
            if (!entry_send_to_players(m, e)) { i++; sv_bus_yield(); continue; }
            memmove(m->pending + i, m->pending + i + 1, sizeof *m->pending * (size_t)(m->pending_count - i - 1));
            m->pending_count--;
            if (--budget >= 0) { sv_bus_yield(); continue; }
            break;
        }
    }
}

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

int sv_chunkmap_near_player(World *w, int cx, int cz, int radius) {
    SvChunkMap *m = map_of(w);
    if (!m) return 0;
    for (int i = 0; i < m->player_count; i++) {
        Entity *e = &m->players[i]->p->e;
        int px = (int)e->posX >> 4, pz = (int)e->posZ >> 4;
        int dx = px - cx, dz = pz - cz;
        if (dx < 0) dx = -dx;
        if (dz < 0) dz = -dz;
        if (dx <= radius && dz <= radius) return 1;
    }
    return 0;
}
