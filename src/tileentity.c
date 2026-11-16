/* tileentity.c - tile entity data. Tile entities live as NBT compounds inside Chunk.tile_entities_nbt, so data that
 * is not interpreted yet (command blocks, spawners, structure blocks...) round-trips untouched. */
#include "mods.h"
#include "world.h"
#include "entity.h"
#include "player.h"
#include "blocks_internal.h"
#include "events.h"
#include "crafting.h"
#include "tile_tick.h"
#include "sc_thread.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>

Nbt *nbt_clone(const Nbt *t);  /* item.c */

/* local copies of entity.c's nbt_remove / UUID helpers: test_net links this file without the entity system */
static void te_nbt_remove(Nbt *c, const char *name) {
    if (!c || c->type != TAG_COMPOUND) return;
    for (int i = 0; i < c->count; i++) {
        if (c->children[i]->name && !strcmp(c->children[i]->name, name)) {
            nbt_free(c->children[i]);
            memmove(&c->children[i], &c->children[i + 1], sizeof(Nbt *) * (size_t)(c->count - i - 1));
            c->count--;
            return;
        }
    }
}
#define nbt_remove te_nbt_remove
/* java.util.UUID.fromString (Java 8: five '-'-separated hex fields, Long.parseLong(field, 16) each) */
static int te_uuid_parse(const char *s, int64_t *most, int64_t *least) {
    uint64_t f[5];
    const char *p = s;
    for (int i = 0; i < 5; i++) {
        int neg = 0;
        if (*p == '+' || (*p == '-' && i == 0)) { neg = *p == '-'; p++; }
        uint64_t v = 0;
        int n = 0;
        for (; *p && *p != '-'; p++, n++) {
            int c = *p, d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (d < 0 || n >= 16) return 0;
            v = v * 16 + (uint64_t)d;
        }
        if (n == 0) return 0;
        f[i] = neg ? (uint64_t)0 - v : v;
        if (i < 4) { if (*p != '-') return 0; p++; }
        else if (*p) return 0;
    }
    *most = (int64_t)((f[0] & 0xFFFFFFFFULL) << 32 | (f[1] & 0xFFFFULL) << 16 | (f[2] & 0xFFFFULL));
    *least = (int64_t)((f[3] & 0xFFFFULL) << 48 | (f[4] & 0xFFFFFFFFFFFFULL));
    return 1;
}
/* UUID.toString */
static void te_uuid_format(int64_t most, int64_t least, char *out) {
    uint64_t m = (uint64_t)most, l = (uint64_t)least;
    sprintf(out, "%08x-%04x-%04x-%04x-%012llx", (unsigned)(m >> 32), (unsigned)((m >> 16) & 0xFFFF), (unsigned)(m & 0xFFFF),
            (unsigned)(l >> 48), (unsigned long long)(l & 0xFFFFFFFFFFFFULL));
}

static const struct { int block; const char *id; int slots; } TE_TYPES[] = {
    {54, "minecraft:chest", 27}, {146, "minecraft:chest", 27}, {61, "minecraft:furnace", 3}, {62, "minecraft:furnace", 3},
    {23, "minecraft:dispenser", 9}, {158, "minecraft:dropper", 9}, {154, "minecraft:hopper", 5},
    {117, "minecraft:brewing_stand", 5}, {130, "minecraft:ender_chest", 0}, {84, "minecraft:jukebox", 0},
    {52, "minecraft:mob_spawner", 0}, {25, "minecraft:noteblock", 0}, {63, "minecraft:sign", 0}, {68, "minecraft:sign", 0},
    {116, "minecraft:enchanting_table", 0}, {119, "minecraft:end_portal", 0}, {209, "minecraft:end_gateway", 0},
    {138, "minecraft:beacon", 0}, {144, "minecraft:skull", 0}, {151, "minecraft:daylight_detector", 0},
    {178, "minecraft:daylight_detector", 0}, {149, "minecraft:comparator", 0}, {150, "minecraft:comparator", 0},
    {140, "minecraft:flower_pot", 0}, {176, "minecraft:banner", 0}, {177, "minecraft:banner", 0},
    {137, "minecraft:command_block", 0}, {210, "minecraft:command_block", 0}, {211, "minecraft:command_block", 0},
    {255, "minecraft:structure_block", 0}, {26, "minecraft:bed", 0}, {36, "minecraft:piston", 0},
};

static int te_type_index(int block_id) {
    if (block_id >= 219 && block_id <= 234) return -2;
    for (int i = 0; i < (int)(sizeof TE_TYPES / sizeof TE_TYPES[0]); i++) if (TE_TYPES[i].block == block_id) return i;
    return -1;
}

static int te_slots(const char *id) {
    if (!strcmp(id, "minecraft:shulker_box")) return 27;
    for (int i = 0; i < (int)(sizeof TE_TYPES / sizeof TE_TYPES[0]); i++) if (!strcmp(TE_TYPES[i].id, id)) return TE_TYPES[i].slots;
    return 0;
}

static void mark_chunk_modified(World *w, int x, int z) {
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (c) c->is_modified = 1;
}

static Nbt **te_list(World *w, int x, int z, int create) {
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (!c) return NULL;
    if (!c->tile_entities_nbt && create) {
        c->tile_entities_nbt = nbt_new(TAG_LIST, "TileEntities");
        c->tile_entities_nbt->list_type = TAG_COMPOUND;
    }
    return c->tile_entities_nbt ? &c->tile_entities_nbt : NULL;
}

/* [simperf] Chunk.tileEntities is a HashMap<BlockPos, TileEntity>: the position index of a chunk's list (Chunk.te_index),
 * so a lookup no longer walks the list reading three tags per compound (a chunk of 256 hoppers made every hopper's
 * tick walk the list several times over). It answers exactly what the walk did - the first compound in list order
 * whose x / y / z (nbt_int, y defaulting to -1) are the position - and is rebuilt on the first lookup after anything
 * changed the list: every writer of a TileEntities list bumps Chunk.te_gen (tile_list_changed), and the list pointer,
 * its children array and its count are checked as well. One table per chunk, one malloc block (world.c frees it). */
typedef struct { int x, y, z, idx; } TeSlot;   /* idx -1: empty */
typedef struct TeIndex {
    const Nbt *list;
    Nbt **children;
    int count, cap;
    uint32_t gen;
    TeSlot slot[];
} TeIndex;

static unsigned te_slot_hash(int x, int y, int z) {
    return ((unsigned)x * 73856093u) ^ ((unsigned)y * 19349663u) ^ ((unsigned)z * 83492791u);
}

static TeIndex *te_index_build(Chunk *c) {
    const Nbt *list = c->tile_entities_nbt;
    int cap = 16;
    while (cap < list->count * 2) cap *= 2;
    TeIndex *ix = c->te_index;
    if (!ix || ix->cap < cap || ix->cap > cap * 8) {
        free(ix);
        ix = xmalloc(sizeof(TeIndex) + sizeof(TeSlot) * (size_t)cap);
        ix->cap = cap;
        c->te_index = ix;
    }
    for (int i = 0; i < ix->cap; i++) ix->slot[i].idx = -1;
    unsigned mask = (unsigned)ix->cap - 1;
    for (int i = 0; i < list->count; i++) {
        const Nbt *t = list->children[i];
        int x = (int)nbt_int(t, "x", 0), y = (int)nbt_int(t, "y", -1), z = (int)nbt_int(t, "z", 0);
        unsigned h = te_slot_hash(x, y, z) & mask;
        for (;; h = (h + 1) & mask) {
            TeSlot *s = &ix->slot[h];
            if (s->idx < 0) { s->x = x; s->y = y; s->z = z; s->idx = i; break; }
            if (s->x == x && s->y == y && s->z == z) break;   /* a later duplicate: the walk found the first */
        }
    }
    ix->list = list;
    ix->children = list->children;
    ix->count = list->count;
    ix->gen = c->te_gen;
    return ix;
}

void tile_list_changed(Chunk *c) { if (c) c->te_gen++; }

/* the compound of the list at x/y/z, through the index. A chunk mesh build's thread (a flower pot's actual state reads
 * its tile) walks the list as before instead: the index belongs to the world's own thread, which may be rebuilding it. */
static Nbt *te_find(Chunk *c, int x, int y, int z, int *at) {
    const Nbt *list = c->tile_entities_nbt;
    if (!list || list->count == 0) return NULL;
    if (world_chunk_view_active()) {
        for (int i = 0; i < list->count; i++) {
            Nbt *t = list->children[i];
            if (nbt_int(t, "x", 0) == x && nbt_int(t, "y", -1) == y && nbt_int(t, "z", 0) == z) {
                if (at) *at = i;
                return t;
            }
        }
        return NULL;
    }
    TeIndex *ix = c->te_index;
    if (!ix || ix->list != list || ix->children != list->children || ix->count != list->count || ix->gen != c->te_gen)
        ix = te_index_build(c);
    unsigned mask = (unsigned)ix->cap - 1;
    for (unsigned h = te_slot_hash(x, y, z) & mask;; h = (h + 1) & mask) {
        const TeSlot *s = &ix->slot[h];
        if (s->idx < 0) return NULL;
        if (s->x == x && s->y == y && s->z == z) {
            if (at) *at = s->idx;
            return list->children[s->idx];
        }
    }
}

/* tile_get on a chunk already in hand (tile_tick.c's bookkeeping, which must not touch Chunk.unload_queued) */
Nbt *tile_peek(Chunk *c, int x, int y, int z) { return c ? te_find(c, x, y, z, NULL) : NULL; }

Nbt *tile_get(World *w, int x, int y, int z) {
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    return c ? te_find(c, x, y, z, NULL) : NULL;
}

/* The client world's tile entities are read by the chunk mesh threads (a flower pot's contents, for its model and its
 * tint) while the game thread edits them (SPacketUpdateTileEntity, a chunk's tile entity tags, a block broken or
 * placed). On a remote world those edits and those reads hold this lock; it is recursive, so an edit may call
 * another (update_tile_entity -> tile_get_or_create). The server's worlds are never meshed and never take it. */
static ScMutex g_client_te_lock;
__attribute__((constructor)) static void client_te_lock_init(void) { sc_rmutex_init(&g_client_te_lock); }
void tile_client_lock(World *w) { if (w && w->is_remote) sc_mutex_lock(&g_client_te_lock); }
void tile_client_unlock(World *w) { if (w && w->is_remote) sc_mutex_unlock(&g_client_te_lock); }

void tile_remove(World *w, int x, int y, int z) {
    tile_client_lock(w);
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    int i = -1;
    Nbt *t = c ? te_find(c, x, y, z, &i) : NULL;
    if (t) {
        Nbt *list = c->tile_entities_nbt;
        nbt_free(t);
        memmove(list->children + i, list->children + i + 1, sizeof(Nbt *) * (size_t)(list->count - i - 1));
        list->count--;
        tile_list_changed(c);
        c->is_modified = 1;
    }
    tile_client_unlock(w);
}

/* [blocks] World.tickableTileEntities is a list in the order tile entities joined the world: a chunk's own in the
 * iteration order of its tileEntities HashMap when it loads (Chunk.onLoad -> World.addTileEntities), every other one
 * when it is made (World.setTileEntity -> addTileEntity), and a tile entity put back by World.setTileEntity keeps its
 * place. TileEntity.update runs in that order, which redstone built from hoppers, pistons and furnaces can see. The
 * place is kept in the compound itself, in the value field a TAG_COMPOUND does not use (never saved): the low 32
 * bits are the order key, the high 32 bits BlockPos.hashCode of the position it was handed out at, so a compound
 * cloned to another position (a template, a moved block) counts as a new tile entity there. */
static uint32_t te_pos_hash(int x, int y, int z) {           /* Vec3i.hashCode */
    return ((uint32_t)y + (uint32_t)z * 31u) * 31u + (uint32_t)x;
}

void tile_order_assign(World *w, Nbt *t, int x, int y, int z) {
    if (!t || t->type != TAG_COMPOUND) return;
    if (++w->tile_order_seq == 0) w->tile_order_seq = 1;
    t->v.i = (int64_t)((uint64_t)te_pos_hash(x, y, z) << 32 | w->tile_order_seq);
    tile_list_changed(world_chunk_peek(w, x >> 4, z >> 4));   /* [simperf] tile_tick.c's list looks at the chunk again */
}

uint32_t tile_order_key(const Nbt *t, int x, int y, int z) {
    if (!t || t->type != TAG_COMPOUND || (uint32_t)((uint64_t)t->v.i >> 32) != te_pos_hash(x, y, z)) return 0;
    return (uint32_t)(uint64_t)t->v.i;
}

/* Chunk.onLoad: World.addTileEntities(tileEntities.values()). The map was filled in TileEntities list order by
 * AnvilChunkLoader.loadEntities (Chunk.addTileEntity: one per position, the last one read wins), so the new keys
 * follow java.util.HashMap's iteration order of those BlockPos keys. Compounds that already have a key (made while
 * the chunk was being generated) keep it. */
void tile_order_chunk_loaded(World *w, Chunk *c) {
    if (!c || !c->tile_entities_nbt || c->tile_entities_nbt->count == 0) return;
    Nbt *list = c->tile_entities_nbt;
    int n = 0;
    int32_t *hash = xmalloc(sizeof(int32_t) * (size_t)list->count);
    int *idx = xmalloc(sizeof(int) * (size_t)list->count), *perm = xmalloc(sizeof(int) * (size_t)list->count);
    for (int i = 0; i < list->count; i++) {
        Nbt *t = list->children[i];
        if (t->type != TAG_COMPOUND) continue;
        int x = (int)nbt_int(t, "x", 0), y = (int)nbt_int(t, "y", 0), z = (int)nbt_int(t, "z", 0);
        if (tile_order_key(t, x, y, z)) continue;
        hash[n] = (int32_t)te_pos_hash(x, y, z);
        idx[n++] = i;
    }
    java_hashmap_order(hash, n, perm);
    for (int k = 0; k < n; k++) {
        Nbt *t = list->children[idx[perm[k]]];
        tile_order_assign(w, t, (int)nbt_int(t, "x", 0), (int)nbt_int(t, "y", 0), (int)nbt_int(t, "z", 0));
    }
    free(hash); free(idx); free(perm);
}

/* World.setTileEntity(pos, te) of a tile entity that was taken out and is put back (BlockFurnace.setState): t, a
 * compound of the tile at x/y/z that keeps its order key, replaces whatever compound the block change left there.
 * Takes ownership of t. */
void tile_put_back(World *w, int x, int y, int z, Nbt *t) {
    Nbt **l = te_list(w, x, z, 1);
    if (!l) { nbt_free(t); return; }
    Nbt *list = *l;
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    int i = -1;
    Nbt *o = te_find(c, x, y, z, &i);
    if (o) {
        nbt_free(o);
        list->children[i] = t;
    } else {
        nbt_add(list, t);
    }
    tile_list_changed(c);
    mark_chunk_modified(w, x, z);
}

void tile_spawner_defaults(Nbt *t, const char *entity);

static Nbt *tile_get_or_create_unlocked(World *w, int x, int y, int z);

Nbt *tile_get_or_create(World *w, int x, int y, int z) {
    tile_client_lock(w);
    Nbt *t = tile_get_or_create_unlocked(w, x, y, z);
    tile_client_unlock(w);
    return t;
}

static Nbt *tile_get_or_create_unlocked(World *w, int x, int y, int z) {
    Nbt *t = tile_get(w, x, y, z);
    if (t) return t;
    int bid = BS_ID(world_get_state(w, x, y, z));
    int ti = te_type_index(bid);
    if (ti == -1) return NULL;
    Nbt **l = te_list(w, x, z, 1);
    if (!l) return NULL;
    t = nbt_new(TAG_COMPOUND, NULL);
    nbt_set_string(t, "id", ti == -2 ? "minecraft:shulker_box" : TE_TYPES[ti].id);
    nbt_set_int(t, TAG_INT, "x", x);
    nbt_set_int(t, TAG_INT, "y", y);
    nbt_set_int(t, TAG_INT, "z", z);
    if (bid == 52) tile_spawner_defaults(t, "minecraft:pig");   /* mob_spawner */
    if (bid == 211) nbt_set_int(t, TAG_BYTE, "auto", 1);   /* BlockCommandBlock.createNewTileEntity: setAuto(chain) */
    if (bid == 255) {
        /* TileEntityStructure.writeToNBT of a new tile entity (position 0,1,0, mode DATA, ignoreEntities and
         * showBoundingBox true, integrity 1): readFromNBT of a compound without these reads 0 / false instead */
        nbt_set_string(t, "name", "");
        nbt_set_string(t, "author", "");
        nbt_set_string(t, "metadata", "");
        nbt_set_int(t, TAG_INT, "posX", 0);
        nbt_set_int(t, TAG_INT, "posY", 1);
        nbt_set_int(t, TAG_INT, "posZ", 0);
        nbt_set_int(t, TAG_INT, "sizeX", 0);
        nbt_set_int(t, TAG_INT, "sizeY", 0);
        nbt_set_int(t, TAG_INT, "sizeZ", 0);
        nbt_set_string(t, "rotation", "NONE");
        nbt_set_string(t, "mirror", "NONE");
        nbt_set_string(t, "mode", "DATA");
        nbt_set_int(t, TAG_BYTE, "ignoreEntities", 1);
        nbt_set_int(t, TAG_BYTE, "powered", 0);
        nbt_set_int(t, TAG_BYTE, "showair", 0);
        nbt_set_int(t, TAG_BYTE, "showboundingbox", 1);
        nbt_set_double(t, TAG_FLOAT, "integrity", 1.0);
        nbt_set_int(t, TAG_LONG, "seed", 0);
    }
    nbt_add(*l, t);
    tile_order_assign(w, t, x, y, z);   /* World.setTileEntity -> addTileEntity: last in the tickable list */
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    tile_list_changed(c);
    if (c) c->is_modified = 1;
    return t;
}

/* MobSpawnerBaseLogic.writeToNBT of a new TileEntityMobSpawner (spawnDelay 20, the constructor's defaults, spawnData
 * {id: entity}, no potentials so SpawnPotentials holds spawnData with weight 1). A spawner read from NBT without a
 * Delay tag starts at 0 (readFromNBT's getShort), so fresh ones need the fields written. */
/* [adv] the spawner logic's state (tile_tick.h): a new logic's potentialSpawns is empty, readFromNBT starts over */
void tile_spawner_mark_new(Nbt *t) { if (t) t->list_type = (TagType)SPAWNER_NEW; }
void tile_spawner_mark_read(Nbt *t) { if (t) t->list_type = (TagType)SPAWNER_READ; }

void tile_spawner_defaults(Nbt *t, const char *entity) {
    tile_spawner_mark_new(t);
    nbt_set_int(t, TAG_SHORT, "Delay", 20);
    nbt_set_int(t, TAG_SHORT, "MinSpawnDelay", 200);
    nbt_set_int(t, TAG_SHORT, "MaxSpawnDelay", 800);
    nbt_set_int(t, TAG_SHORT, "SpawnCount", 4);
    nbt_set_int(t, TAG_SHORT, "MaxNearbyEntities", 6);
    nbt_set_int(t, TAG_SHORT, "RequiredPlayerRange", 16);
    nbt_set_int(t, TAG_SHORT, "SpawnRange", 4);
    Nbt *sd = nbt_add(t, nbt_new(TAG_COMPOUND, "SpawnData"));
    nbt_set_string(sd, "id", entity);
    Nbt *pots = nbt_add(t, nbt_new(TAG_LIST, "SpawnPotentials"));
    pots->list_type = TAG_COMPOUND;
    Nbt *e = nbt_new(TAG_COMPOUND, NULL);
    Nbt *ent = nbt_add(e, nbt_new(TAG_COMPOUND, "Entity"));
    nbt_set_string(ent, "id", entity);
    nbt_set_int(e, TAG_INT, "Weight", 1);
    nbt_add(pots, e);
}

/* called by world.c when a block changes: drop tile entities whose block no longer supports them */
void (*g_mods_tile_changed_hook)(World *w, int x, int y, int z, uint32_t old_state, uint32_t new_state, int after);

void tile_on_block_changed(World *w, int x, int y, int z, BState old_state, BState new_state) {
    if (g_mods_models_touch_hook && w->is_remote) g_mods_models_touch_hook(w, x, y, z);   /* a mod's dynamic models */
    if (BS_ID(old_state) == BS_ID(new_state)) {
        /* a mod's tile entity may be replaced by a change of state within its block (TileEntity.shouldRefresh) */
        if (g_mods_tile_changed_hook && old_state != new_state) {
            g_mods_tile_changed_hook(w, x, y, z, old_state, new_state, 0);
            g_mods_tile_changed_hook(w, x, y, z, old_state, new_state, 1);
        }
        return;
    }
    if (g_mods_tile_changed_hook) g_mods_tile_changed_hook(w, x, y, z, old_state, new_state, 0);
    if (te_type_index(BS_ID(old_state)) != -1 || tile_get(w, x, y, z)) tile_remove(w, x, y, z);
    tile_rt_reset(w, x, y, z);
    if (g_mods_tile_changed_hook) g_mods_tile_changed_hook(w, x, y, z, old_state, new_state, 1);
}

static void mark_dirty(World *w, int x, int z) {
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (c) c->is_modified = 1;
}

/* tile_chest_viewers, tile_receive_client_event, tile_beacon_update: tile_tick.c */

/* Runs one sign click command as the clicking player (TileEntitySign's ICommandSender: the player's name and entity,
 * the sign's position, permission level 2, no command feedback). Registered by the owner of the command system;
 * NULL means the command is dropped. */
int (*g_sign_command_hook)(Entity *player, World *w, int x, int y, int z, const char *command);

/* TileEntitySign.executeCommand (BlockSign.onBlockActivated): the top-level style of each of Text1..Text4 may carry a
 * clickEvent of action run_command. Always returns 1 when there is a sign tile entity, so right-clicking a sign never
 * falls through to item use / block placement. */
int tile_sign_execute_command(World *w, int x, int y, int z, Entity *player) {
    Nbt *t = tile_get_or_create(w, x, y, z);
    if (!t) return 0;
    static const char *const keys[4] = {"Text1", "Text2", "Text3", "Text4"};
    for (int i = 0; i < 4; i++) {
        const char *text = nbt_string(t, keys[i], NULL);
        if (!text || !strchr(text, '{')) continue;
        JVal *j = json_parse(text);
        /* ITextComponent.Serializer: an array is its first element with the rest as siblings, so the line's style is
         * that of the first element (recursively); a plain string has no style */
        const JVal *top = j;
        while (top && top->type == J_ARR) top = top->count > 0 ? top->items[0] : NULL;
        const JVal *ce = top && top->type == J_OBJ ? json_get(top, "clickEvent") : NULL;
        if (ce && ce->type == J_OBJ && !strcmp(json_str(ce, "action", ""), "run_command")) {
            const char *cmd = json_str(ce, "value", NULL);
            if (cmd && g_sign_command_hook && !w->is_remote) g_sign_command_hook(player, w, x, y, z, cmd);
        }
        if (j) json_free(j);
    }
    return 1;
}

/* TileEntityLockableLoot.fillWithLoot(player): the first access to a chest / trapped chest / dispenser / dropper /
 * hopper / shulker box that still carries a LootTable rolls it into Items (loot.c) and drops the two tags. */
void tile_fill_loot(World *w, int x, int y, int z, Entity *player) {
    if (!w || w->is_remote) return;
    Nbt *t = tile_get(w, x, y, z);
    if (!t || !nbt_get(t, "LootTable")) return;
    /* only TileEntityLockableLoot reads a loot table: chests, dispensers, droppers, hoppers and shulker boxes (a
     * furnace, brewing stand or beacon never looks at one) */
    const char *id = nbt_string(t, "id", "");
    static const char *const LOOT[] = {"minecraft:chest", "minecraft:dispenser", "minecraft:dropper", "minecraft:hopper",
                                       "minecraft:shulker_box"};
    int lockable_loot = 0;
    for (size_t i = 0; i < sizeof LOOT / sizeof LOOT[0]; i++) if (!strcmp(id, LOOT[i])) lockable_loot = 1;
    if (!lockable_loot) return;
    int slots = te_slots(id);
    float luck = player ? (float)entity_attribute(player, ATTR_LUCK) : 0.0f;   /* LootContext.Builder.withLuck */
    if (loot_fill_tile(w, t, slots, luck)) mark_dirty(w, x, z);
}

const char *i18n(const char *key);   /* gui.c: returns the key if missing */

/* TileEntityLockable.getName for the default (unnamed) containers */
static const char *default_container_key(const char *id, int double_chest) {
    if (!strncmp(id, "minecraft:", 10)) id += 10;
    if (!strcmp(id, "chest")) return double_chest ? "container.chestDouble" : "container.chest";
    if (!strcmp(id, "dispenser")) return "container.dispenser";
    if (!strcmp(id, "dropper")) return "container.dropper";
    if (!strcmp(id, "hopper")) return "container.hopper";
    if (!strcmp(id, "furnace")) return "container.furnace";
    if (!strcmp(id, "brewing_stand")) return "container.brewing";
    if (!strcmp(id, "beacon")) return "container.beacon";
    if (!strcmp(id, "shulker_box")) return "container.shulkerBox";
    return NULL;   /* not an ILockableContainer */
}

static const char *tile_lock(const Nbt *t) {
    const Nbt *l = t ? nbt_get(t, "Lock") : NULL;
    return l && l->type == TAG_STRING && l->str && l->str[0] ? l->str : NULL;   /* LockCode.isEmpty */
}

/* EntityPlayerMP.displayGUIChest / displayGui lock check plus fillWithLoot(player) of the opened tiles (both halves
 * of a double chest). Returns 0 if the container is locked for this player: "container.isLocked" is shown on the
 * action bar and block.chest.locked is played, exactly like the Java. */
int tile_try_open(World *w, int x, int y, int z, Entity *player) {
    if (!w || w->is_remote) return 1;
    int bid = BS_ID(world_get_state(w, x, y, z));
    int pos[2][3] = {{x, y, z}, {0, 0, 0}};
    int n = 1;
    if (bid == ID_CHEST || bid == ID_TRAPPED_CHEST) {
        /* BlockChest.getContainer: the first same-type chest in N, E, S, W order; for WEST / NORTH the neighbour is the
         * upper inventory of the InventoryLargeChest */
        static const int dx[4] = {0, 1, 0, -1}, dz[4] = {-1, 0, 1, 0};
        for (int i = 0; i < 4; i++) {
            if (BS_ID(world_get_state(w, x + dx[i], y, z + dz[i])) != bid) continue;
            int other[3] = {x + dx[i], y, z + dz[i]};
            if (dx[i] < 0 || dz[i] < 0) {       /* neighbour first */
                memcpy(pos[1], pos[0], sizeof pos[0]);
                memcpy(pos[0], other, sizeof other);
            } else {
                memcpy(pos[1], other, sizeof other);
            }
            n = 2;
            break;
        }
    }
    Nbt *t0 = tile_get_or_create(w, pos[0][0], pos[0][1], pos[0][2]);
    Nbt *t1 = n == 2 ? tile_get_or_create(w, pos[1][0], pos[1][1], pos[1][2]) : NULL;
    const char *id = t0 ? nbt_string(t0, "id", "") : "";
    int spectator = player && player->kind == ENT_PLAYER && player->player && player->player->game_type == 3;
    /* InventoryLargeChest.isLocked = either half; getLockCode = the upper half's code */
    int locked = tile_lock(t0) || (t1 && tile_lock(t1));
    const char *code = tile_lock(t0);
    if (default_container_key(id, n == 2) && locked && code && !spectator) {
        ItemStack *held = player && player->player ? player_held(player->player) : NULL;
        const Nbt *disp = held && !stack_empty(held) && held->tag ? nbt_get(held->tag, "display") : NULL;
        const char *hname = disp ? nbt_string(disp, "Name", NULL) : NULL;
        if (!hname || strcmp(hname, code) != 0) {               /* EntityPlayer.canOpen */
            /* new TextComponentTranslation("container.isLocked", getDisplayName()): the custom name as text, else
             * the container's own translation */
            const char *name = nbt_string(t0, "CustomName", NULL);
            if ((!name || !name[0]) && t1) name = nbt_string(t1, "CustomName", NULL);
            StatusArg arg = {STATUS_ARG_TEXT, name};
            if (!name || !name[0]) arg = (StatusArg){STATUS_ARG_KEY, default_container_key(id, n == 2)};
            StatusMessage m = {"container.isLocked", NULL, NULL, 1, &arg};
            player_send_status(player, &m, 1);                  /* ChatType.GAME_INFO */
            world_play_sound(w, NULL, player->posX, player->posY, player->posZ, "block.chest.locked", SC_BLOCKS, 1.0f, 1.0f);
            return 0;
        }
    }
    for (int k = 0; k < n; k++) tile_fill_loot(w, pos[k][0], pos[k][1], pos[k][2], player);
    return 1;
}

/* Container.calcRedstoneFromInventory over one or two tiles (InventoryLargeChest: 54 slots). */
static int calc_redstone(World *w, const int pos[][3], int ntiles, int per_tile) {
    int any = 0, total = ntiles * per_tile;
    float f = 0.0f;
    for (int k = 0; k < ntiles; k++) {
        tile_fill_loot(w, pos[k][0], pos[k][1], pos[k][2], NULL);   /* getStackInSlot -> fillWithLoot(null) */
        ItemStack s[27];
        memset(s, 0, sizeof s);
        tile_items_load(tile_get(w, pos[k][0], pos[k][1], pos[k][2]), s, per_tile);
        for (int i = 0; i < per_tile; i++) {
            if (!stack_empty(&s[i])) {
                int lim = stack_max_size(&s[i]);          /* Math.min(getInventoryStackLimit() = 64, maxStackSize) */
                f += (float)s[i].count / (float)(lim < 64 ? lim : 64);
                any++;
            }
            stack_free(&s[i]);
        }
    }
    f /= (float)total;
    return (int)floor(f * 14.0f) + (any > 0 ? 1 : 0);
}

/* BlockContainer.getComparatorInputOverride / Container.calcRedstone. Chests use BlockChest.getContainer, which
 * merges the adjacent chest of the same type into an InventoryLargeChest (the caller has already checked that the
 * chest is not blocked). */
int tile_comparator_output(World *w, int x, int y, int z) {
    Nbt *t = tile_get(w, x, y, z);
    int bid = BS_ID(world_get_state(w, x, y, z));
    int chest = bid == ID_CHEST || bid == ID_TRAPPED_CHEST;
    if (!t && !chest) return -1;                 /* a chest half without NBT yet may still pair with a full half */
    int slots = chest ? 27 : te_slots(nbt_string(t, "id", ""));
    if (slots > 0 && slots <= 27) {
        int pos[2][3] = {{x, y, z}, {0, 0, 0}};
        int n = 1;
        if (bid == ID_CHEST || bid == ID_TRAPPED_CHEST) {
            /* BlockChest.getContainer iterates EnumFacing.Plane.HORIZONTAL (N, E, S, W); the first half found is the
             * one whose inventory comes first, which does not change the signal. */
            static const int dx[4] = {0, 1, 0, -1}, dz[4] = {-1, 0, 1, 0};
            for (int i = 0; i < 4; i++) {
                if (BS_ID(world_get_state(w, x + dx[i], y, z + dz[i])) != bid) continue;
                pos[1][0] = x + dx[i]; pos[1][1] = y; pos[1][2] = z + dz[i];
                n = 2;
                break;
            }
        }
        return calc_redstone(w, (const int (*)[3])pos, n, slots);
    }
    if (!strcmp(nbt_string(t, "id", ""), "minecraft:jukebox")) {
        /* BlockJukebox.getComparatorInputOverride: record item id + 1 - id(RECORD_13) */
        Nbt *rec = nbt_get(t, "RecordItem");
        if (!rec) return 0;
        ItemStack s = stack_from_nbt(rec);
        int v = s.id >= 2256 ? s.id - 2256 + 1 : 0;
        stack_free(&s);
        return v;
    }
    return 0;
}

/* InventoryHelper.dropInventoryItems (BlockContainer.breakBlock of chests, dispensers, hoppers, furnaces, brewing
 * stands); getStackInSlot rolls a pending loot table first. */
/* InventoryHelper.spawnItemStack: InventoryHelper's own static Random (new Random(), so seeded from the clock - not the
 * world's, whose sequence a broken chest must not move): an offset of 0.1..0.9 in the block, parts of 10..30 items, a
 * small Gaussian velocity. Takes ownership of st. */
Entity *entity_spawn_item(World *w, double x, double y, double z, ItemStack stack);   /* entity.c */
void inventory_helper_spawn_item_stack(World *w, double x, double y, double z, ItemStack st) {
    static __thread JRandom r;
    static __thread int ready;
    if (!ready) { jr_seed(&r, (int64_t)time(NULL) * 1000000007LL ^ (int64_t)clock() ^ INT64_C(0x2545F4914F6CDD1D)); ready = 1; }
    float fx = jr_next_float(&r) * 0.8f + 0.1f, fy = jr_next_float(&r) * 0.8f + 0.1f, fz = jr_next_float(&r) * 0.8f + 0.1f;
    while (st.count > 0) {
        int n = jr_next_int_n(&r, 21) + 10;
        if (n > st.count) n = st.count;
        ItemStack part = stack_copy(&st);
        part.count = n;
        st.count -= n;
        Entity *e = entity_spawn_item(w, x + (double)fx, y + (double)fy, z + (double)fz, part);
        if (!e) continue;
        e->motionX = jr_next_gaussian(&r) * (double)0.05f;
        e->motionY = jr_next_gaussian(&r) * (double)0.05f + (double)0.2f;
        e->motionZ = jr_next_gaussian(&r) * (double)0.05f;
    }
    stack_free(&st);
}

void tile_drop_inventory(World *w, int x, int y, int z) {
    tile_fill_loot(w, x, y, z, NULL);
    Nbt *t = tile_get(w, x, y, z);
    if (!t) return;
    /* every slot in order (getSizeInventory: the tile's own slot count), each non-empty stack spawned */
    int n = te_slots(nbt_string(t, "id", ""));
    ItemStack slots[27];
    memset(slots, 0, sizeof slots);
    if (n > 27) n = 27;
    tile_items_load(t, slots, n);
    for (int i = 0; i < n; i++) {
        if (stack_empty(&slots[i])) { stack_free(&slots[i]); continue; }
        inventory_helper_spawn_item_stack(w, x, y, z, slots[i]);
    }
    Nbt *empty = nbt_new(TAG_LIST, "Items");
    empty->list_type = TAG_COMPOUND;
    nbt_add(t, empty);
    mark_dirty(w, x, z);
}

void tile_set_custom_name(World *w, int x, int y, int z, const char *name) {
    Nbt *t = tile_get_or_create(w, x, y, z);
    if (!t || !name) return;
    nbt_set_string(t, "CustomName", name);
    mark_dirty(w, x, z);
}

/* BlockJukebox.TileEntityJukebox.readFromNBT: RecordItem, else the legacy int Record (Item.getItemById) when > 0 */
static ItemStack jukebox_record_of(const Nbt *t) {
    const Nbt *rec = t ? nbt_get(t, "RecordItem") : NULL;
    if (rec && rec->type == TAG_COMPOUND) return stack_from_nbt(rec);
    int legacy = t ? (int)nbt_int(t, "Record", 0) : 0;
    if (legacy > 0 && item_by_id(legacy)) return stack_make(legacy, 1, 0);
    ItemStack e = {0};
    return e;
}

ItemStack tile_jukebox_get_record(World *w, int x, int y, int z) { return jukebox_record_of(tile_get(w, x, y, z)); }

void tile_jukebox_set_record(World *w, int x, int y, int z, ItemStack s) {
    Nbt *t = tile_get_or_create(w, x, y, z);
    if (!t) { stack_free(&s); return; }
    nbt_remove(t, "Record");                                  /* the legacy int was consumed by readFromNBT */
    nbt_remove(t, "RecordItem");
    if (!stack_empty(&s)) nbt_add(t, stack_to_nbt(&s, "RecordItem"));
    stack_free(&s);                                           /* takes ownership of the record */
    mark_dirty(w, x, z);
}

int tile_bed_color(World *w, int x, int y, int z) {
    Nbt *t = tile_get(w, x, y, z);
    return t ? (int)nbt_int(t, "color", 14) : -1;
}

/* NBTTagCompound.getTagList(key, 10): the list when it is empty or holds compounds, else NULL (an empty list) */
static const Nbt *compound_list(const Nbt *c, const char *key) {
    const Nbt *l = c ? nbt_get(c, key) : NULL;
    return l && l->type == TAG_LIST && (l->count == 0 || l->list_type == TAG_COMPOUND) ? l : NULL;
}
/* ItemStack.hasDisplayName ? getDisplayName : NULL */
static const char *stack_display_name(const ItemStack *st) {
    const Nbt *d = st->tag ? nbt_get(st->tag, "display") : NULL;
    const Nbt *n = d && d->type == TAG_COMPOUND ? nbt_get(d, "Name") : NULL;
    return n && n->type == TAG_STRING ? (n->str ? n->str : "") : NULL;
}
static void copy_tag_as(Nbt *dst, const Nbt *src, const char *name);

/* TileEntityBanner.getItem: ItemBanner.makeBanner(baseColor, patterns) (EnumDyeColor.byDyeDamage: out of range ->
 * black; BlockEntityTag.Patterns only when there are some) plus the custom name as the display name. Empty when there
 * is no tile entity (BlockBanner.getTileDataItemStack). */
ItemStack tile_banner_item(World *w, int x, int y, int z) {
    Nbt *t = tile_get(w, x, y, z);
    if (!t) return stack_make(0, 0, 0);
    int base = (int)nbt_int(t, "Base", 0);
    ItemStack s = stack_make(425, 1, base >= 0 && base < 16 ? base : 0);
    const Nbt *pat = compound_list(t, "Patterns");
    if (pat && pat->count > 0) {
        s.tag = nbt_new(TAG_COMPOUND, "tag");
        Nbt *bet = nbt_add(s.tag, nbt_new(TAG_COMPOUND, "BlockEntityTag"));
        copy_tag_as(bet, pat, "Patterns");
    }
    const char *name = nbt_string(t, "CustomName", NULL);
    if (name && name[0]) {                                   /* hasCustomName -> setStackDisplayName */
        if (!s.tag) s.tag = nbt_new(TAG_COMPOUND, "tag");
        Nbt *disp = nbt_add(s.tag, nbt_new(TAG_COMPOUND, "display"));
        nbt_set_string(disp, "Name", name);
    }
    return s;
}

int tile_flower_pot_contents(World *w, int x, int y, int z, int *damage) {
    tile_client_lock(w);                    /* a mesh thread may be asking (see tile_client_lock) */
    int r;
    Nbt *t = tile_get(w, x, y, z);
    if (!t) {
        r = -1;
    } else {
        *damage = (int)nbt_int(t, "Data", 0);
        Nbt *item = nbt_get(t, "Item");
        if (!item) r = 0;
        else if (item->type == TAG_STRING) {
            const Item *it = item_by_name(item->str);
            r = it ? it->id : 0;
        } else {
            r = (int)item->v.i;
        }
    }
    tile_client_unlock(w);
    return r;
}

void tile_flower_pot_set(World *w, int x, int y, int z, int item_id, int damage) {
    Nbt *t = tile_get_or_create(w, x, y, z);
    if (!t) return;
    const Item *it = item_by_id(item_id);
    char name[128];
    snprintf(name, sizeof name, "minecraft:%s", it && item_id ? it->name : "air");
    nbt_set_string(t, "Item", name);
    nbt_set_int(t, TAG_INT, "Data", damage);
    mark_dirty(w, x, z);
}

/* TileEntitySkull.skullType (NBTTagCompound.getByte("SkullType")); -1 without a tile */
int tile_skull_type(World *w, int x, int y, int z) {
    Nbt *t = tile_get(w, x, y, z);
    return t ? (int)(int8_t)nbt_int(t, "SkullType", 0) : -1;
}

/* StringUtils.isBlank: NULL, empty or only whitespace (Character.isWhitespace in the ASCII range) */
static int str_blank(const char *s) {
    if (!s) return 1;
    for (; *s; s++) if (!(*s == ' ' || (*s >= 9 && *s <= 13) || (*s >= 0x1C && *s <= 0x1F))) return 0;
    return 1;
}



/* NBTUtil.readGameProfileFromNBT followed by NBTUtil.writeGameProfile, i.e. a GameProfile compound as vanilla holds
 * and re-saves it: Name (a string, written when not empty), Id (UUID.fromString, rewritten as UUID.toString; dropped
 * when malformed), Properties (per key, the compounds of its list as {Value, Signature when a string}). NULL when the
 * profile is null: neither a valid Id nor a non-blank Name (the GameProfile constructor throws). Properties keys are
 * kept in stored order (vanilla: NBTTagCompound hash order; only "textures" occurs in practice). */
Nbt *game_profile_normalize(const Nbt *o, const char *name) {
    if (!o || o->type != TAG_COMPOUND) return NULL;
    const Nbt *n = nbt_get(o, "Name"), *id = nbt_get(o, "Id");
    const char *nm = n && n->type == TAG_STRING ? (n->str ? n->str : "") : NULL;
    int64_t most = 0, least = 0;
    int has_id = id && id->type == TAG_STRING && id->str && te_uuid_parse(id->str, &most, &least);
    if (!has_id && str_blank(nm)) return NULL;
    Nbt *out = nbt_new(TAG_COMPOUND, name);
    if (nm && nm[0]) nbt_set_string(out, "Name", nm);
    if (has_id) {
        char buf[40];
        te_uuid_format(most, least, buf);
        nbt_set_string(out, "Id", buf);
    }
    const Nbt *props = nbt_get(o, "Properties");
    Nbt *po = NULL;
    for (int i = 0; props && props->type == TAG_COMPOUND && i < props->count; i++) {
        const Nbt *l = props->children[i];
        if (!l->name || l->type != TAG_LIST || (l->count > 0 && l->list_type != TAG_COMPOUND)) continue;
        Nbt *dst = NULL;
        for (int k = 0; k < l->count; k++) {
            const Nbt *c = l->children[k];
            if (!po) po = nbt_new(TAG_COMPOUND, "Properties");
            if (!dst) { dst = nbt_add(po, nbt_new(TAG_LIST, l->name)); dst->list_type = TAG_COMPOUND; }
            Nbt *pc = nbt_new(TAG_COMPOUND, NULL);
            const Nbt *v = nbt_get(c, "Value"), *sg = nbt_get(c, "Signature");
            nbt_set_string(pc, "Value", v && v->type == TAG_STRING && v->str ? v->str : "");
            if (sg && sg->type == TAG_STRING) nbt_set_string(pc, "Signature", sg->str ? sg->str : "");
            nbt_add(dst, pc);
        }
    }
    if (po) nbt_add(out, po);
    return out;
}

/* TileEntitySkull.readFromNBT's playerProfile written back by writeGameProfile: only for skull type 3, from the Owner
 * compound, else from the legacy ExtraType name (updatePlayerProfile cannot complete it: the profile lookup is an
 * online service). Returns a copy the caller owns (named "Owner"), or NULL. */
Nbt *tile_skull_owner(World *w, int x, int y, int z) {
    Nbt *t = tile_get(w, x, y, z);
    if (!t || (int8_t)nbt_int(t, "SkullType", 0) != 3) return NULL;
    const Nbt *o = nbt_get(t, "Owner");
    if (o && o->type == TAG_COMPOUND) return game_profile_normalize(o, "Owner");
    const char *extra = nbt_string(t, "ExtraType", NULL);
    if (!extra || !extra[0]) return NULL;
    Nbt *p = nbt_new(TAG_COMPOUND, "Owner");
    nbt_set_string(p, "Name", extra);
    return p;
}

/* TileEntity.writeToNBT for the chunk being saved (region.c passes the cloned TileEntities list): fields a vanilla
 * tile entity holds but does not write are dropped, fields it rewrites are normalised. TileEntityBeacon writes no
 * CustomName (a named beacon keeps its name only while loaded); TileEntitySkull writes Owner from its GameProfile
 * (type 3 only, legacy ExtraType converted, see tile_skull_owner). */
void tile_prepare_save(Nbt *list) {
    for (int i = 0; list && i < list->count; i++) {
        Nbt *t = list->children[i];
        if (t->type != TAG_COMPOUND) continue;
        const char *id = nbt_string(t, "id", "");
        /* TileEntityBeacon.writeToNBT: no custom name, and the payment slot (Items) lives in memory only */
        if (!strcmp(id, "minecraft:beacon")) { nbt_remove(t, "CustomName"); nbt_remove(t, "Items"); }
        if (!strcmp(id, "minecraft:jukebox") && nbt_get(t, "Record")) {
            /* TileEntityJukebox.writeToNBT writes RecordItem only: a legacy Record becomes one */
            ItemStack r = jukebox_record_of(t);
            nbt_remove(t, "Record");
            if (!stack_empty(&r) && !nbt_get(t, "RecordItem")) nbt_add(t, stack_to_nbt(&r, "RecordItem"));
            stack_free(&r);
        }
        if (!strcmp(id, "minecraft:skull")) {
            Nbt *o = NULL;
            const Nbt *own = nbt_get(t, "Owner");
            const char *extra = nbt_string(t, "ExtraType", NULL);
            if ((int8_t)nbt_int(t, "SkullType", 0) == 3) {
                if (own && own->type == TAG_COMPOUND) o = game_profile_normalize(own, "Owner");
                else if (extra && extra[0]) { o = nbt_new(TAG_COMPOUND, "Owner"); nbt_set_string(o, "Name", extra); }
            }
            nbt_remove(t, "Owner");
            nbt_remove(t, "ExtraType");
            if (o) nbt_add(t, o);
        }
    }
}

/* TileEntity.writeToNBT of the CLIENT world's tile entity, which Minecraft.storeTEInStack (Ctrl + pick block in
 * creative) reads. The client only knows what TileEntity.getUpdateTag sent: banners, beacons, beds, end gateways,
 * flower pots, spawners (without SpawnPotentials, which the client logic writes back from SpawnData), pistons, signs,
 * skulls and structure blocks send their full NBT; every other tile entity sends id and position, so the client
 * writes an empty one (lockables add Lock "", containers an empty Items list and their zeroed counters). Command
 * blocks are copied as stored (the client learns them from the editor's update packet). A remote world holds the
 * server's update tags already and is copied as is. Returns a copy the caller owns, or NULL. */
Nbt *tile_client_nbt(World *w, int x, int y, int z) {
    Nbt *t = tile_get(w, x, y, z);
    if (!t) return NULL;
    if (w->is_remote) return nbt_clone(t);
    int bid = BS_ID(world_get_state(w, x, y, z));
    const char *id = nbt_string(t, "id", "");
    if (bid == ID_SKULL) {
        Nbt *c = nbt_clone(t);
        nbt_remove(c, "Owner");
        nbt_remove(c, "ExtraType");
        Nbt *o = tile_skull_owner(w, x, y, z);
        if (o) nbt_add(c, o);
        return c;
    }
    if (!strcmp(id, "minecraft:mob_spawner")) {
        Nbt *c = nbt_clone(t);
        nbt_remove(c, "SpawnPotentials");
        const Nbt *sd = nbt_get(c, "SpawnData");
        Nbt *list = nbt_add(c, nbt_new(TAG_LIST, "SpawnPotentials"));
        list->list_type = TAG_COMPOUND;
        Nbt *e = nbt_new(TAG_COMPOUND, NULL);                     /* WeightedSpawnerEntity(1, SpawnData).toCompoundTag */
        if (sd && sd->type == TAG_COMPOUND) copy_tag_as(e, sd, "Entity");
        nbt_set_int(e, TAG_INT, "Weight", 1);
        nbt_add(list, e);
        return c;
    }
    static const char *const FULL[] = {"minecraft:banner", "minecraft:beacon", "minecraft:bed", "minecraft:end_gateway",
                                       "minecraft:flower_pot", "minecraft:piston", "minecraft:sign", "minecraft:structure_block",
                                       "minecraft:command_block"};
    for (size_t i = 0; i < sizeof FULL / sizeof FULL[0]; i++) {
        if (strcmp(id, FULL[i])) continue;
        Nbt *c = nbt_clone(t);
        /* TileEntityBeacon.getUpdateTag is writeToNBT: Levels, Primary and Secondary, not the name or the payment */
        if (!strcmp(id, "minecraft:beacon")) { nbt_remove(c, "CustomName"); nbt_remove(c, "Items"); }
        return c;
    }
    Nbt *c = nbt_new(TAG_COMPOUND, NULL);                          /* TileEntity.writeInternal */
    nbt_set_string(c, "id", id);
    nbt_set_int(c, TAG_INT, "x", x);
    nbt_set_int(c, TAG_INT, "y", y);
    nbt_set_int(c, TAG_INT, "z", z);
    int lockable = te_slots(id) > 0;                               /* TileEntityLockable: Lock from LockCode.EMPTY_CODE */
    if (lockable) nbt_set_string(c, "Lock", "");
    if (!strcmp(id, "minecraft:furnace")) {
        nbt_set_int(c, TAG_SHORT, "BurnTime", 0);
        nbt_set_int(c, TAG_SHORT, "CookTime", 0);
        nbt_set_int(c, TAG_SHORT, "CookTimeTotal", 0);
    }
    if (!strcmp(id, "minecraft:brewing_stand")) nbt_set_int(c, TAG_SHORT, "BrewTime", 0);
    if (lockable && strcmp(id, "minecraft:shulker_box")) {        /* ItemStackHelper.saveAllItems(..., true) */
        Nbt *items = nbt_add(c, nbt_new(TAG_LIST, "Items"));
        items->list_type = TAG_COMPOUND;
    }
    if (!strcmp(id, "minecraft:hopper")) nbt_set_int(c, TAG_INT, "TransferCooldown", 0);
    if (!strcmp(id, "minecraft:brewing_stand")) nbt_set_int(c, TAG_BYTE, "Fuel", 0);
    if (!strcmp(id, "minecraft:noteblock")) { nbt_set_int(c, TAG_BYTE, "note", 0); nbt_set_int(c, TAG_BYTE, "powered", 0); }
    if (!strcmp(id, "minecraft:comparator")) nbt_set_int(c, TAG_INT, "OutputSignal", 0);
    return c;
}

/* tile_shulker_animation_status / tile_shulker_progress / tile_shulker_on_harvested: tile_tick.c */

static void copy_tag_as(Nbt *dst, const Nbt *src, const char *name) {
    Nbt *c = nbt_clone(src);
    free(c->name);
    c->name = xstrdup(name);
    nbt_add(dst, c);
}

/* BlockShulkerBox.breakBlock: if TileEntityShulkerBox.shouldDrop() (not broken by a creative player, or non-empty,
 * or named, or still holding a loot table) the box drops with BlockEntityTag = saveToNbt (LootTable instead of Items
 * while unrolled, CustomName, Lock) - an empty compound for an empty box - and the name as the display name. */
int tile_shulker_make_drop(World *w, int x, int y, int z, int block_id, ItemStack *out) {
    Nbt *t = tile_get(w, x, y, z);
    if (!t) return -1;
    Nbt *items = nbt_get(t, "Items");
    Nbt *loot = nbt_get(t, "LootTable");
    const char *name = nbt_string(t, "CustomName", NULL);
    if (name && !name[0]) name = NULL;                                  /* hasCustomName */
    int nonempty = items && items->type == TAG_LIST && items->count > 0;
    if (tile_shulker_destroyed_by_creative(w, x, y, z) && !nonempty && !name && !loot) return 0;
    *out = stack_make(block_id, 1, 0);
    out->tag = nbt_new(TAG_COMPOUND, "tag");
    Nbt *bet = nbt_add(out->tag, nbt_new(TAG_COMPOUND, "BlockEntityTag"));
    if (loot) {                                                         /* checkLootAndWrite */
        copy_tag_as(bet, loot, "LootTable");
        if (nbt_int(t, "LootTableSeed", 0) != 0) nbt_set_int(bet, TAG_LONG, "LootTableSeed", nbt_int(t, "LootTableSeed", 0));
    } else if (nonempty) {
        copy_tag_as(bet, items, "Items");
    }
    if (name) nbt_set_string(bet, "CustomName", name);
    const Nbt *lock = nbt_get(t, "Lock");
    if (lock && lock->type == TAG_STRING && lock->str && lock->str[0]) nbt_set_string(bet, "Lock", lock->str);
    if (name) {
        Nbt *disp = nbt_add(out->tag, nbt_new(TAG_COMPOUND, "display"));
        nbt_set_string(disp, "Name", name);
    }
    return 1;
}

/* ItemBlock.setTileEntityNBT + bed/banner/skull specifics */
/* NBTTagCompound.merge into a tile's compound: nested compounds merge, any other tag replaces the same-named one. At
 * the top level x/y/z are the position (setInteger after the merge) and id is the tile entity's own (readFromNBT
 * never reads it), so neither is taken; a different id still counts as a change (*id_differs). */
static void te_nbt_merge(Nbt *dst, const Nbt *src, int top, int *id_differs) {
    for (int i = 0; i < src->count; i++) {
        const Nbt *c = src->children[i];
        if (!c->name) continue;
        if (top && (!strcmp(c->name, "x") || !strcmp(c->name, "y") || !strcmp(c->name, "z"))) continue;
        if (top && !strcmp(c->name, "id")) {
            const char *cur = nbt_string(dst, "id", "");
            if (c->type != TAG_STRING || !c->str || strcmp(c->str, cur)) *id_differs = 1;
            continue;
        }
        Nbt *d = nbt_get(dst, c->name);
        if (c->type == TAG_COMPOUND && d && d->type == TAG_COMPOUND) { te_nbt_merge(d, c, 0, id_differs); continue; }
        nbt_add(dst, nbt_clone(c));
    }
}

/* PlayerList.canSendCommands for a player entity, registered by commands_init (server_players.c's); without it, the
 * single-player rule: the world allows commands */
int (*g_can_send_commands_hook)(Entity *player);
static int can_send_commands(Entity *player) {
    if (g_can_send_commands_hook) return g_can_send_commands_hook(player);
    return player->world && player->world->info.allow_commands;
}

int tile_entity_apply_item(World *w, int x, int y, int z, Entity *player, const ItemStack *st, int extra) {
    Nbt *t = tile_get_or_create(w, x, y, z);
    if (!t) return 0;
    int bid = BS_ID(world_get_state(w, x, y, z));
    if (bid == ID_BED) nbt_set_int(t, TAG_INT, "color", st->damage & 15);
    if (bid == ID_STANDING_BANNER || bid == ID_WALL_BANNER) {
        /* ItemBanner.onItemUse -> TileEntityBanner.setItemValues(stack, false) (no ItemBlock.setTileEntityNBT):
         * base from the metadata, BlockEntityTag.Patterns copied, the display name as CustomName */
        nbt_set_int(t, TAG_INT, "Base", st->damage & 15);
        nbt_remove(t, "Patterns");
        nbt_remove(t, "CustomName");
        const Nbt *bet = st->tag ? nbt_get(st->tag, "BlockEntityTag") : NULL;
        const Nbt *pat = bet && bet->type == TAG_COMPOUND ? nbt_get(bet, "Patterns") : NULL;
        if (pat && pat->type == TAG_LIST) {
            if (compound_list(bet, "Patterns")) copy_tag_as(t, pat, "Patterns");
            else { Nbt *l = nbt_add(t, nbt_new(TAG_LIST, "Patterns")); l->list_type = TAG_COMPOUND; }
        }
        const char *name = stack_display_name(st);
        if (name && name[0]) nbt_set_string(t, "CustomName", name);
        mark_dirty(w, x, z);
        return 0;
    }
    if (bid == ID_SKULL) {
        /* ItemSkull.onItemUse / the dispenser's skull behaviour (no ItemBlock.setTileEntityNBT): metadata 3 ->
         * setPlayerProfile(SkullOwner compound via readGameProfileFromNBT, or a non-blank SkullOwner string as the
         * name), which also makes the type 3; any other metadata -> setType(meta), no profile. */
        nbt_remove(t, "Owner");
        nbt_remove(t, "ExtraType");
        if (st->damage == 3) {
            const Nbt *so = st->tag ? nbt_get(st->tag, "SkullOwner") : NULL;
            Nbt *prof = NULL;
            if (so && so->type == TAG_COMPOUND) prof = game_profile_normalize(so, "Owner");
            else if (so && so->type == TAG_STRING && !str_blank(so->str)) {
                prof = nbt_new(TAG_COMPOUND, "Owner");
                nbt_set_string(prof, "Name", so->str);
            }
            nbt_set_int(t, TAG_BYTE, "SkullType", 3);
            if (prof) nbt_add(t, prof);
        } else {
            nbt_set_int(t, TAG_BYTE, "SkullType", (int8_t)(st->damage & 255));
        }
        nbt_set_int(t, TAG_BYTE, "Rot", (int8_t)(extra & 255));
        mark_dirty(w, x, z);
        return 0;
    }
    /* ItemBlock.setTileEntityNBT runs before Block.onBlockPlacedBy, so a display name wins over BlockEntityTag. The
     * tile's NBT gets BlockEntityTag merged in (NBTTagCompound.merge: nested compounds merge, everything else is
     * replaced; x/y/z stay the position) and is read back only when that changed it, which is what the result says.
     * A sign, a spawner or a command block (TileEntity.onlyOpsCanSetNbt) takes it only from a player who can send
     * commands (PlayerList.canSendCommands) - with no player, never. */
    Nbt *bet = st->tag ? nbt_get(st->tag, "BlockEntityTag") : NULL;
    int cmd = bid == 137 || bid == 210 || bid == 211;   /* command_block, repeating_command_block, chain_command_block */
    int ops_only = cmd || bid == 52 || bid == ID_STANDING_SIGN || bid == ID_WALL_SIGN;
    int merged = 0;
    if (bet && bet->type == TAG_COMPOUND && (!ops_only || (player && can_send_commands(player)))) {
        size_t before_len = 0, after_len = 0;
        uint8_t *before = nbt_serialize(t, &before_len);
        int id_differs = 0;
        te_nbt_merge(t, bet, 1, &id_differs);
        uint8_t *after = nbt_serialize(t, &after_len);
        merged = id_differs || before_len != after_len || (before && after && memcmp(before, after, before_len) != 0);
        free(before);
        free(after);
        if (merged && bid == 52) tile_spawner_mark_read(t);   /* [adv] a spawner's readFromNBT */
    }
    if (cmd && !(bet && bet->type == TAG_COMPOUND)) {   /* no BlockEntityTag on the stack, applied or not */
        /* BlockCommandBlock.onBlockPlacedBy without a BlockEntityTag: TrackOutput from the sendCommandFeedback rule,
         * auto only for the chain command block */
        const char *fb = w->info.game_rules ? nbt_string(w->info.game_rules, "sendCommandFeedback", "true") : "true";
        nbt_set_int(t, TAG_BYTE, "TrackOutput", strcmp(fb, "false") != 0);
        nbt_set_int(t, TAG_BYTE, "auto", bid == 211);
    }
    if (st->tag) {
        /* onBlockPlacedBy name copies: BlockChest / Furnace / Dispenser(+Dropper) / Hopper / BrewingStand /
         * ShulkerBox (every container with slots), BlockEnchantmentTable, BlockBeacon, BlockCommandBlock; the
         * banner takes it in TileEntityBanner.setItemValues. */
        Nbt *disp = nbt_get(st->tag, "display");
        const char *name = disp ? nbt_string(disp, "Name", NULL) : NULL;
        int named_kind = te_slots(nbt_string(t, "id", "")) > 0 || bid == 116 /* enchanting_table */ || bid == ID_BEACON || cmd;
        if (name && named_kind) nbt_set_string(t, "CustomName", name);
    }
    mark_dirty(w, x, z);
    return merged;
}
