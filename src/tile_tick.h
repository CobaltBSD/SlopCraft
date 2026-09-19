/* tile_tick.h - ticking tile entities (ITickable TileEntity.update for the integrated server) that live as NBT in
 * Chunk.tile_entities_nbt: TileEntityBrewingStand, TileEntityHopper, TileEntityBeacon, TileEntityMobSpawner
 * (MobSpawnerBaseLogic), TileEntityDaylightDetector and TileEntityEndGateway counters. Furnaces are ticked by
 * tile_furnaces_tick (crafting.c). Implemented in tile_tick.c. */
#ifndef SC_TILE_TICK_H
#define SC_TILE_TICK_H

#include "world.h"
#include "item.h"

/* Call once per world tick (after tile_furnaces_tick). No-op for remote worlds. */
void tile_entities_tick(World *w);

/* BlockBeacon.neighborChanged -> TileEntityBeacon.updateBeacon (levels + effects). Returns 0 without a beacon. */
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

#endif
