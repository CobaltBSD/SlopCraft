/* mods_tiles.c - a mod block's tile entity (mods.h, "tile entities"): Forge's TileEntity and the Lua API's
 * sc.tiles, on one set of engine hooks.
 *
 * THE RECORD AND THE OBJECT. A tile entity's saved form is what the engine keeps for every tile entity: a compound in
 * its chunk's TileEntities list (tileentity.c), with id, x, y and z. The live object - a Java TileEntity, a Lua
 * table - belongs to the front end that provides it (a ModTileProvider). The engine tells the provider when one
 * comes to be (its block was placed, or the chunk holding its record loaded), when one goes away (its block was
 * replaced, or its chunk unloaded), and asks it for the current record whenever the record is needed: when the
 * chunk is saved, when it is unloaded, when a client is sent the chunk. So a mod's state is written at save time,
 * as vanilla writes TileEntity.writeToNBT at save time, and nothing about it has to be pushed into the engine as it
 * changes.
 *
 * WHICH BLOCKS. A provider claims block states (mods_tile_block: a block id and the metadata values that carry a
 * tile entity, Forge's hasTileEntity(state)) and record ids (mods_tile_id: "ic2:te_generator"), so a record read
 * from disk goes to the provider that wrote it; one no provider claims (its mod was removed) is kept untouched, as
 * vanilla keeps what it cannot read.
 *
 * TICKING AND SYNC. world ticks call the providers' tick (the server's worlds after vanilla's tile entities, the
 * client's world once per client tick); a provider sends a tile's update to the clients watching its chunk with
 * mods_tile_send_update (SPacketUpdateTileEntity), and the client's provider gets it in client_data. */
#include "mods.h"
#include "block.h"
#include "net.h"
#include "server.h"
#include "server_internal.h"
#include "tile_tick.h"     /* the hoppers' hooks */
#include "world.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* tileentity.c's World.tickableTileEntities order, in a tree that has it (weak: the order is the record list's
 * otherwise) */
void tile_order_assign(World *w, Nbt *t, int x, int y, int z) __attribute__((weak));

static int tile_record_ticks(World *w, const Nbt *t);
static void tile_tick_at(World *w, int x, int y, int z);

#define MAX_PROVIDERS 4
#define MAX_TILE_IDS 1024

static ModTileProvider g_providers[MAX_PROVIDERS];
static int g_provider_count;
/* per legacy block id: the provider (+1, 0 = none) and the metadata values that carry a tile entity */
static uint8_t g_block_provider[4096];
static uint16_t g_block_metas[4096];
static struct { char id[96]; int provider; } g_ids[MAX_TILE_IDS];
static int g_id_count;

int mods_tile_provider(const ModTileProvider *p) {
    if (g_provider_count == MAX_PROVIDERS) return -1;
    g_providers[g_provider_count] = *p;
    g_mods_tile_changed_hook = mods_tile_block_changed;
    g_mods_tile_chunk_hook = mods_tile_chunk;
    g_mods_tile_save_hook = mods_tile_save_list;
    g_mods_tile_client_hook = mods_tile_client_update;
    g_mods_tile_chunk_tag_hook = mods_tile_client_chunk_tag;
    g_mods_tile_tick_hook = mods_tile_tick;
    if (p->tick_one) {
        g_mods_tile_record_hook = tile_record_ticks;
        g_mods_tile_tick_at_hook = tile_tick_at;
    }
    g_mods_tile_update_tag_hook = mods_tile_update_tag;
    g_mods_world_closed_hook = mods_tile_world_closed;
    g_mods_tile_command_hook = mods_tile_command;
    g_mods_block_has_tile_hook = mods_tile_block_has;
    if (p->item_slots) {
        g_mods_tile_item_slots_hook = mods_tile_item_slots;
        g_mods_tile_item_insert_hook = mods_tile_item_insert;
        g_mods_tile_item_extract_hook = mods_tile_item_extract;
    }
    return g_provider_count++;
}

/* A block's tile entities and a tile entity id belong to the front end that claimed them first (the Forge layer's
 * are claimed as Forge's registries fill, before the Lua mods' "ready" phase claims theirs): a second front end
 * naming the same one - a Lua tile entity listing a Forge mod's machine among its blocks, or two mods' tile
 * entities of one id - is refused with a warning, rather than taking the tiles over from the mod whose code they
 * belong to and losing them at the next load. */
void mods_tile_block(int block_id, uint16_t metas, int provider) {
    if (block_id < 0 || block_id >= 4096 || provider < 0 || provider >= g_provider_count) return;
    if (g_block_provider[block_id] && g_block_provider[block_id] != provider + 1) {
        log_warn("mods: the tile entities of block %s belong to another front end already; a second one's are refused",
                 BLOCKS[block_id] ? BLOCKS[block_id]->name : "?");
        return;
    }
    g_block_provider[block_id] = (uint8_t)(provider + 1);
    g_block_metas[block_id] |= metas;
}

void mods_tile_id(const char *id, int provider) {
    if (!id || provider < 0 || provider >= g_provider_count) return;
    for (int i = 0; i < g_id_count; i++) {
        if (strcmp(g_ids[i].id, id)) continue;
        if (g_ids[i].provider != provider)
            log_warn("mods: tile entity id %s belongs to another front end already; a second one's is refused", id);
        return;
    }
    if (g_id_count == MAX_TILE_IDS) return;
    snprintf(g_ids[g_id_count].id, sizeof g_ids[0].id, "%s", id);
    g_ids[g_id_count++].provider = provider;
}

static int provider_of_id(const char *id) {
    if (!id) return -1;
    for (int i = 0; i < g_id_count; i++) if (!strcmp(g_ids[i].id, id)) return g_ids[i].provider;
    return -1;
}

int mods_tile_state_provider(BState s);

/* the provider of a record: by its id, or - for one made since the last save, which has none yet - by its block */
static int provider_of_record(World *w, const Nbt *t) {
    int p = provider_of_id(nbt_string(t, "id", NULL));
    if (p >= 0 || nbt_string(t, "id", NULL)) return p;
    return mods_tile_state_provider(world_get_state(w, (int)nbt_int(t, "x", 0), (int)nbt_int(t, "y", 0), (int)nbt_int(t, "z", 0)));
}

int mods_tile_state_provider(BState s) {
    int id = BS_ID(s), meta, legacy_id;
    if (id <= 0 || id >= 4096 || !g_block_provider[id]) return -1;
    meta = block_state_to_legacy(s, &legacy_id) & 15;
    return (g_block_metas[id] >> meta) & 1 ? g_block_provider[id] - 1 : -1;
}

int mods_tile_provider_at(World *w, int x, int y, int z) {
    Nbt *t = tile_get(w, x, y, z);
    int p = t ? provider_of_id(nbt_string(t, "id", NULL)) : -1;
    return p >= 0 ? p : mods_tile_state_provider(world_get_state(w, x, y, z));
}

/* a record the engine keeps for a provider's tile entity: id, x, y, z and nothing else until it is saved */
static Nbt *record_at(World *w, int x, int y, int z) {
    Nbt *t = tile_get(w, x, y, z);
    if (t) return t;
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (!c) return NULL;
    if (!c->tile_entities_nbt) {
        c->tile_entities_nbt = nbt_new(TAG_LIST, "TileEntities");
        c->tile_entities_nbt->list_type = TAG_COMPOUND;
    }
    t = nbt_new(TAG_COMPOUND, NULL);
    nbt_set_int(t, TAG_INT, "x", x);
    nbt_set_int(t, TAG_INT, "y", y);
    nbt_set_int(t, TAG_INT, "z", z);
    nbt_add(c->tile_entities_nbt, t);
    c->te_gen++;   /* [simperf] tile_list_changed */
    /* World.setTileEntity: the new tile goes last in World.tickableTileEntities (tileentity.c's order keys) */
    if (tile_order_assign) tile_order_assign(w, t, x, y, z);
    return t;
}

/* replaces a record's contents with a provider's compound (keeping x, y, z as the engine's) */
static void fill_record(Nbt *rec, Nbt *from, int x, int y, int z) {
    for (int i = 0; i < rec->count; i++) nbt_free(rec->children[i]);
    rec->count = 0;
    for (int i = 0; i < from->count; i++) {
        const char *n = from->children[i]->name;
        if (n && (!strcmp(n, "x") || !strcmp(n, "y") || !strcmp(n, "z"))) continue;
        nbt_add(rec, from->children[i]);
        from->children[i] = NULL;
    }
    from->count = 0;
    nbt_free(from);
    nbt_set_int(rec, TAG_INT, "x", x);
    nbt_set_int(rec, TAG_INT, "y", y);
    nbt_set_int(rec, TAG_INT, "z", z);
}

/* whether the object survives its block's change (!TileEntity.shouldRefresh): the provider's answer, or vanilla's
 * default - the block stayed the same block */
static int keeps(int p, World *w, int x, int y, int z, BState old_state, BState new_state) {
    if (g_providers[p].keep) return g_providers[p].keep(g_providers[p].ctx, w, x, y, z, old_state, new_state);
    return BS_ID(old_state) == BS_ID(new_state);
}

void mods_tile_block_changed(World *w, int x, int y, int z, BState old_state, BState new_state, int after) {
    int po = mods_tile_state_provider(old_state), pn = mods_tile_state_provider(new_state);
    if (po < 0 && pn < 0) return;
    if (!after) {
        if (po >= 0 && po == pn && keeps(po, w, x, y, z, old_state, new_state)) return;
        if (po >= 0) g_providers[po].unload(g_providers[po].ctx, w, x, y, z, 1);
        return;
    }
    if (pn < 0) return;
    if (po == pn && keeps(pn, w, x, y, z, old_state, new_state)) {
        /* kept: tile_on_block_changed dropped the record with the old block, so put one back */
        record_at(w, x, y, z);
        return;
    }
    if (!record_at(w, x, y, z)) return;
    g_providers[pn].load(g_providers[pn].ctx, w, x, y, z, NULL);
}

/* loaded 1: the chunk came (its records load), 0: it goes (they save and unload), 2: a client's chunk got new blocks
 * from the server (SPacketChunkData: the tiles whose block no longer carries them go, as vanilla's client finds its
 * stale tile entities invalid) */
void mods_tile_chunk(World *w, Chunk *c, int loaded) {
    Nbt *list = c->tile_entities_nbt;
    if (!list) return;
    if (loaded == 2) {
        int k = 0;
        for (int i = 0; i < list->count; i++) {
            Nbt *t = list->children[i];
            int x = (int)nbt_int(t, "x", 0), y = (int)nbt_int(t, "y", 0), z = (int)nbt_int(t, "z", 0);
            int p = provider_of_id(nbt_string(t, "id", NULL));
            if (p >= 0 && mods_tile_state_provider(world_get_state(w, x, y, z)) != p) {
                g_providers[p].unload(g_providers[p].ctx, w, x, y, z, 1);
                nbt_free(t);
                continue;
            }
            list->children[k++] = t;
        }
        list->count = k;
        c->te_gen++;   /* [simperf] tile_list_changed */
        return;
    }
    for (int i = 0; i < list->count; i++) {
        Nbt *t = list->children[i];
        int p = provider_of_record(w, t);
        int x = (int)nbt_int(t, "x", 0), y = (int)nbt_int(t, "y", 0), z = (int)nbt_int(t, "z", 0);
        if (p < 0) continue;
        if (loaded) {
            g_providers[p].load(g_providers[p].ctx, w, x, y, z, t);
        } else {
            Nbt *now = w->is_remote ? NULL : g_providers[p].save(g_providers[p].ctx, w, x, y, z);   /* a client saves none */
            if (now) { fill_record(t, now, x, y, z); c->is_modified = 1; }
            g_providers[p].unload(g_providers[p].ctx, w, x, y, z, 0);
        }
    }
}

void mods_tile_save_list(World *w, Nbt *list) {
    for (int i = 0; list && i < list->count; i++) {
        Nbt *t = list->children[i];
        int p = provider_of_record(w, t);
        if (p < 0) continue;
        int x = (int)nbt_int(t, "x", 0), y = (int)nbt_int(t, "y", 0), z = (int)nbt_int(t, "z", 0);
        Nbt *now = g_providers[p].save(g_providers[p].ctx, w, x, y, z);
        if (now) fill_record(t, now, x, y, z);
    }
}

Nbt *mods_tile_update_tag(World *w, const Nbt *record) {
    int x = (int)nbt_int(record, "x", 0), y = (int)nbt_int(record, "y", 0), z = (int)nbt_int(record, "z", 0);
    int p = provider_of_record(w, record);
    if (p < 0) return NULL;
    Nbt *t = g_providers[p].update_tag ? g_providers[p].update_tag(g_providers[p].ctx, w, x, y, z) : NULL;
    if (!t) t = g_providers[p].save(g_providers[p].ctx, w, x, y, z);
    if (t) {
        nbt_set_int(t, TAG_INT, "x", x);
        nbt_set_int(t, TAG_INT, "y", y);
        nbt_set_int(t, TAG_INT, "z", z);
    }
    return t;
}

/* a tile entity tag of SPacketChunkData on the client: a mod's tile is made from it (as the client's chunk makes the
 * tile entity, then handleUpdateTag) or, when it is there already, given it; 0 when it is no mod's */
int mods_tile_client_chunk_tag(World *w, const Nbt *tag) {
    int x = (int)nbt_int(tag, "x", 0), y = (int)nbt_int(tag, "y", 0), z = (int)nbt_int(tag, "z", 0);
    const char *id = nbt_string(tag, "id", NULL);
    int p = provider_of_id(id);
    if (p < 0) p = mods_tile_state_provider(world_get_state(w, x, y, z));
    if (p < 0) return 0;
    if (tile_get(w, x, y, z)) {
        if (g_providers[p].client_data) g_providers[p].client_data(g_providers[p].ctx, w, x, y, z, tag, -1);
    } else {
        Nbt *rec = record_at(w, x, y, z);
        if (!rec) return 1;
        if (id) nbt_set_string(rec, "id", id);
        g_providers[p].load(g_providers[p].ctx, w, x, y, z, tag);
    }
    return 1;
}

int mods_tile_client_update(World *w, int x, int y, int z, int action, const Nbt *tag) {
    int p = tag ? provider_of_id(nbt_string(tag, "id", NULL)) : -1;
    if (p < 0) p = mods_tile_state_provider(world_get_state(w, x, y, z));
    if (p < 0) return 0;
    Nbt *rec = record_at(w, x, y, z);
    if (rec && tag) {
        const char *id = nbt_string(tag, "id", NULL);
        if (id) nbt_set_string(rec, "id", id);
    }
    if (g_providers[p].client_data) g_providers[p].client_data(g_providers[p].ctx, w, x, y, z, tag, action);
    mods_models_touch(w, x, y, z);   /* a model that follows the tile entity */
    return 1;
}

int mods_tile_command(World *w, int x, int y, int z, int phase) {
    Nbt *rec = tile_get(w, x, y, z);
    int p = rec ? provider_of_record(w, rec) : mods_tile_state_provider(world_get_state(w, x, y, z));
    if (p < 0) return 0;
    if (phase == 0) {
        if (!rec && !(rec = record_at(w, x, y, z))) return 0;   /* nothing saved yet: the record is made now */
        Nbt *now = g_providers[p].save(g_providers[p].ctx, w, x, y, z);
        if (now) fill_record(rec, now, x, y, z);
    } else if (!rec) {
        return 0;
    } else if (g_providers[p].read) {
        g_providers[p].read(g_providers[p].ctx, w, x, y, z, rec);
    } else {
        g_providers[p].unload(g_providers[p].ctx, w, x, y, z, 1);
        g_providers[p].load(g_providers[p].ctx, w, x, y, z, rec);
    }
    return 1;
}

int mods_tile_block_has(int block_id) { return block_id > 0 && block_id < 4096 && g_block_provider[block_id] != 0; }

/* the engine's hoppers (tile_tick.c): the items of the tile entity there, through its provider */
static int item_provider(World *w, int x, int y, int z) {
    if (!w || w->is_remote || y < 0 || y > 255 || !world_get_chunk_if_loaded(w, x >> 4, z >> 4)) return -1;
    return mods_tile_provider_at(w, x, y, z);
}

int mods_tile_item_slots(World *w, int x, int y, int z, int side) {
    int p = item_provider(w, x, y, z);
    if (p < 0 || !g_providers[p].item_slots) return -1;
    return g_providers[p].item_slots(g_providers[p].ctx, w, x, y, z, side);
}

void mods_tile_item_insert(World *w, int x, int y, int z, int side, ItemStack *stack, int simulate) {
    int p = item_provider(w, x, y, z);
    if (p >= 0 && g_providers[p].item_insert) g_providers[p].item_insert(g_providers[p].ctx, w, x, y, z, side, stack, simulate);
}

void mods_tile_item_extract(World *w, int x, int y, int z, int side, int slot, int amount, int simulate, ItemStack *out) {
    int p = item_provider(w, x, y, z);
    *out = stack_make(0, 0, 0);
    if (p >= 0 && g_providers[p].item_extract)
        g_providers[p].item_extract(g_providers[p].ctx, w, x, y, z, side, slot, amount, simulate, out);
}

void mods_tile_tick(World *w) {
    /* a server world's tiles of a provider that ticks per tile are ticked by tile_entities_tick, in vanilla's order */
    for (int i = 0; i < g_provider_count; i++)
        if (g_providers[i].tick && (w->is_remote || !g_providers[i].tick_one)) g_providers[i].tick(g_providers[i].ctx, w);
}

/* tile_tick.c: a record of a provider that ticks per tile */
static int tile_record_ticks(World *w, const Nbt *t) {
    int p = provider_of_record(w, t);
    return p >= 0 && g_providers[p].tick_one != NULL;
}

static void tile_tick_at(World *w, int x, int y, int z) {
    int p = provider_of_record(w, tile_get(w, x, y, z));
    if (p >= 0 && g_providers[p].tick_one) g_providers[p].tick_one(g_providers[p].ctx, w, x, y, z);
}

void mods_tile_world_closed(World *w) {
    for (int i = 0; i < g_provider_count; i++) if (g_providers[i].world_closed) g_providers[i].world_closed(g_providers[i].ctx, w);
}

void mods_tile_mark_dirty(World *w, int x, int z) {
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (c) c->is_modified = 1;
}

int mods_tile_send_update(World *w, int x, int y, int z, int action, const Nbt *tag) {
    Buf b = {0};
    if (!w || w->is_remote || !tag) return 0;
    pw_position(&b, x, y, z);
    pw_u8(&b, action);
    pw_nbt(&b, tag);
    sv_chunkmap_send_to_watchers(w, x >> 4, z >> 4, SP_UPDATE_TILE_ENTITY, &b);
    buf_free(&b);
    return 1;
}

void mods_tiles_clear(void) {
    g_provider_count = 0;
    g_id_count = 0;
    memset(g_block_provider, 0, sizeof g_block_provider);
    memset(g_block_metas, 0, sizeof g_block_metas);
    g_mods_tile_changed_hook = NULL;
    g_mods_tile_chunk_hook = NULL;
    g_mods_tile_save_hook = NULL;
    g_mods_tile_client_hook = NULL;
    g_mods_tile_chunk_tag_hook = NULL;
    g_mods_tile_tick_hook = NULL;
    g_mods_tile_record_hook = NULL;
    g_mods_tile_tick_at_hook = NULL;
    g_mods_tile_update_tag_hook = NULL;
    g_mods_world_closed_hook = NULL;
    g_mods_tile_command_hook = NULL;
    g_mods_block_has_tile_hook = NULL;
    g_mods_tile_item_slots_hook = NULL;
    g_mods_tile_item_insert_hook = NULL;
    g_mods_tile_item_extract_hook = NULL;
}
