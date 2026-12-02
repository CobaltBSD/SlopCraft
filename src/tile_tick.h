/* tile_tick.h - ticking tile entities (ITickable TileEntity.update for the integrated server) that live as NBT in
 * Chunk.tile_entities_nbt: TileEntityBrewingStand, TileEntityHopper, TileEntityBeacon, TileEntityMobSpawner
 * (MobSpawnerBaseLogic), TileEntityDaylightDetector and TileEntityEndGateway counters, and furnaces
 * through tile_furnace_update (crafting.c). Implemented in tile_tick.c. */
#ifndef SC_TILE_TICK_H
#define SC_TILE_TICK_H

#include "world.h"
#include "item.h"

/* [adv] MobSpawnerBaseLogic's link between potentialSpawns and spawnData, which a mob spawner's compound keeps in
 * its list_type field (unused by a TAG_COMPOUND, never saved): see tile_tick.c. A compound read from NBT starts at
 * SPAWNER_READ; a new or generated spawner is SPAWNER_NEW (tile_spawner_mark_new, tileentity.c), and a readFromNBT of
 * the live tile entity (/blockdata, BlockEntityTag) puts it back to SPAWNER_READ (tile_spawner_mark_read). */
enum { SPAWNER_READ = 0, SPAWNER_NEW = 1, SPAWNER_OWN = 2, SPAWNER_ENTRY = 3 /* + the entry's index */ };
void tile_spawner_mark_new(Nbt *t);
void tile_spawner_mark_read(Nbt *t);
/* MobSpawnerBaseLogic.setEntityId on the spawner tile at x,y,z (rl: the ResourceLocation) */
void tile_spawner_set_entity_id(World *w, int x, int y, int z, const char *rl);

/* Call once per world tick: World.updateEntities' tile entity pass. No-op for remote worlds. */
void tile_entities_tick(World *w);
void tile_entities_tick_client(World *w);   /* a WorldClient's tickable tiles: pistons, shulker boxes (misc sweep) */

/* World.tickableTileEntities order (tileentity.c): tile_order_assign puts the compound t of the tile at x,y,z last,
 * tile_order_key is its place (0: none yet, or the compound was handed out for another position),
 * tile_order_chunk_loaded orders a chunk's tiles as Chunk.onLoad adds them, and tile_put_back is World.setTileEntity
 * of a tile entity that was taken out (BlockFurnace.setState); it takes ownership of t. */
void     tile_order_assign(World *w, Nbt *t, int x, int y, int z);
uint32_t tile_order_key(const Nbt *t, int x, int y, int z);
void     tile_order_chunk_loaded(World *w, Chunk *c);
void     tile_spawners_chunk_read(World *w, Chunk *c);   /* TileEntity.create's readFromNBT of a loaded chunk's spawners */
void     tile_put_back(World *w, int x, int y, int z, Nbt *t);
/* [simperf] a chunk's TileEntities list changed (a compound added, removed or replaced, the list freed or replaced):
 * the position index and the tickable list look at it again. Code outside tileentity.c that writes the list itself
 * calls this (or bumps Chunk.te_gen where it cannot link tileentity.c). */
void     tile_list_changed(Chunk *c);
Nbt     *tile_peek(Chunk *c, int x, int y, int z);   /* tile_get within c, through the index */

/* A mod's tile entity with items (mods.h ModTileProvider.item_*), as a hopper reaches it: Forge's
 * VanillaInventoryCodeHooks over the tile entity's IItemHandler. mods_tiles.c sets these while a provider exists
 * (NULL otherwise). side is the Facing it is reached from; slots is -1 where there is no such inventory; insert
 * leaves in *stack what it did not take; extract puts what it took (or would take) in *out. */
extern int  (*g_mods_tile_item_slots_hook)(World *w, int x, int y, int z, int side);
/* A mod's tile entity in World.tickableTileEntities with vanilla's (mods_tiles.c; NULL without one): record says
 * whether a TileEntities compound is a mod front end's tile that ticks per tile, tick_at ticks the one at x,y,z
 * (ITickable.update, if it is still on its world's tickable list) */
extern int  (*g_mods_tile_record_hook)(World *w, const Nbt *record);
extern void (*g_mods_tile_tick_at_hook)(World *w, int x, int y, int z);
extern void (*g_mods_tile_item_insert_hook)(World *w, int x, int y, int z, int side, ItemStack *stack, int simulate);
extern void (*g_mods_tile_item_extract_hook)(World *w, int x, int y, int z, int side, int slot, int amount, int simulate,
                                             ItemStack *out);

/* BlockBeacon.neighborChanged -> TileEntityBeacon.updateBeacon (levels + effects). Returns 0 without a beacon. */
int  tile_hopper_cart_pull(Entity *cart);   /* TileEntityHopper.pullItems(EntityMinecartHopper), vanilla's half */
int  tile_beacon_update(World *w, int x, int y, int z);

/* TileEntityBeacon.isBeaconEffect: potion id if valid for a beacon, else 0 */
int  beacon_valid_effect(int potion_id);

/* IInventory.openInventory (delta > 0) / closeInventory (delta <= 0) of chests, trapped chests, ender chests and
 * shulker boxes: numPlayersUsing / openCount, the block event 1, neighbour updates (trapped chest redstone) and the
 * shulker box open / close sounds. Call once per tile position when a container GUI opens or closes (both halves of a
 * double chest). */
void tile_container_use(World *w, int x, int y, int z, int delta, Entity *player);
int  tile_chest_viewers(World *w, int x, int y, int z);                   /* TileEntityChest.numPlayersUsing */
int  tile_receive_client_event(World *w, int x, int y, int z, int id, int param);
int  tile_shulker_animation_status(World *w, int x, int y, int z);        /* CLOSED,OPENING,OPENED,CLOSING; -1 none */
float tile_shulker_progress(World *w, int x, int y, int z, float partial);
void tile_shulker_on_harvested(World *w, int x, int y, int z, Entity *player);
int  tile_shulker_destroyed_by_creative(World *w, int x, int y, int z);
void tile_rt_reset(World *w, int x, int y, int z);                        /* block changed: new TileEntity */

/* TileEntityLockableLoot.fillWithLoot (tileentity.c): rolls LootTable / LootTableSeed into the tile's Items the first
 * time the inventory is looked at. player may be NULL (hoppers, comparators, dispensers, breaking). */
void tile_fill_loot(World *w, int x, int y, int z, Entity *player);
/* Before a lockable container GUI opens (tileentity.c): the Lock check of EntityPlayerMP.displayGUIChest (message +
 * block.chest.locked, returns 0) and fillWithLoot(player) of the tile (both halves of a double chest). */
int  tile_try_open(World *w, int x, int y, int z, Entity *player);

/* TileEntityPiston: in-memory progress / lastProgress of the tile at a piston_extension (NBT "progress" = lastProgress),
 * and the per-tick update (blocks_redstone.c). */
void tile_piston_progress(World *w, int x, int y, int z, float *last, float *progress);
void tile_piston_set_progress(World *w, int x, int y, int z, float last, float progress);
void block_piston_tile_update(World *w, int x, int y, int z);

/* PotionHelper (brewing recipes, 1.12.2) */
int       potion_helper_is_reagent(const ItemStack *ingredient);
int       potion_helper_has_conversions(const ItemStack *potion, const ItemStack *ingredient);
ItemStack potion_helper_do_reaction(const ItemStack *ingredient, const ItemStack *potion);   /* fresh copy */

/* defined in tile_tick.c and used elsewhere (they had no prototype) */
void tile_piston_set_actual(World *w, int x, int y, int z, BState s);
int tile_piston_actual(World *w, int x, int y, int z, BState *out);
void tile_tick_forget_world(World *w);
int *tile_gateway_cooldown(World *w, int x, int y, int z);
int tile_dropper_insert(World *w, int x, int y, int z, int side, const ItemStack *one);

/* tileentity.c */
Nbt *tile_get(World *w, int x, int y, int z);
void tile_client_lock(World *w);   /* edits of the client world's tile entities */
void tile_client_unlock(World *w);
void tile_remove(World *w, int x, int y, int z);
Nbt *tile_get_or_create(World *w, int x, int y, int z);
void tile_on_block_changed(World *w, int x, int y, int z, BState old_state, BState new_state);
int tile_sign_execute_command(World *w, int x, int y, int z, Entity *player);   /* 0 if no tile */
int tile_comparator_output(World *w, int x, int y, int z);
void inventory_helper_spawn_item_stack(World *w, double x, double y, double z, ItemStack st);
void tile_drop_inventory(World *w, int x, int y, int z);   /* InventoryHelper.dropInventoryItems */
void tile_set_custom_name(World *w, int x, int y, int z, const char *name);
ItemStack tile_jukebox_get_record(World *w, int x, int y, int z);   /* copy; empty if none / no tile */
void tile_jukebox_set_record(World *w, int x, int y, int z, ItemStack s);
int tile_bed_color(World *w, int x, int y, int z);   /* EnumDyeColor meta, -1 if no tile */
ItemStack tile_banner_item(World *w, int x, int y, int z);   /* TileEntityBanner.getItem; empty if no tile */
int tile_flower_pot_contents(World *w, int x, int y, int z, int *damage);   /* item id, 0 empty, -1 no tile */
void tile_flower_pot_set(World *w, int x, int y, int z, int item_id, int damage);
int tile_skull_type(World *w, int x, int y, int z);   /* -1 if no tile */
Nbt *game_profile_normalize(const Nbt *o, const char *name);   /* NBTUtil.readGameProfileFromNBT + write */
Nbt *tile_skull_owner(World *w, int x, int y, int z);   /* newly allocated GameProfile compound or NULL */
void tile_prepare_save(Nbt *list);
Nbt *tile_client_nbt(World *w, int x, int y, int z);
int tile_shulker_make_drop(World *w, int x, int y, int z, int block_id, ItemStack *out);
/* ItemBlock.setTileEntityNBT + per tile type item values (bed color, banner base/patterns, skull type/owner with
 * rotation = extra). Returns 1 if BlockEntityTag data was applied (vanilla setTileEntityNBT result). */
int tile_entity_apply_item(World *w, int x, int y, int z, Entity *player, const ItemStack *st, int extra);

#endif
