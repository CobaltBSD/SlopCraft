/* dispense.h - BlockDispenser.dispense / BlockDropper.dispense and the IBehaviorDispenseItem registry
 * (net.minecraft.dispenser.* + Bootstrap.registerDispenserBehaviors + the behaviours registered by
 * ItemArmor / ItemElytra / ItemShield / ItemMinecart). Implemented in dispense.c. */
#ifndef SC_DISPENSE_H
#define SC_DISPENSE_H

#include "world.h"
#include "item.h"

/* BlockDispenser.dispense (dropper = 0) / BlockDropper.dispense (dropper = 1).
 * No-op for remote worlds or when the block has no dispenser tile entity. */
void block_dispense(World *w, int x, int y, int z, int dropper);

/* TileEntityDispenser.getDispenseSlot: reservoir sampling over the non-empty slots, -1 when all are empty.
 * Uses the shared dispenser RNG below (vanilla: a single static java.util.Random for every dispenser). */
int  dispense_pick_slot(const ItemStack *slots, int count);

/* The static TileEntityDispenser.RNG. Vanilla seeds it from `new Random()` (nanoTime); this port seeds it
 * lazily from a fixed constant, like the Math.random() stream in blocks_liquids.c. Tests re-seed it. */
void dispense_seed_rng(int64_t seed);

#endif
