/* server_window.c - the server side of containers: Container / InventoryPlayer / SPacketOpenWindow.
 *
 * Every player in the player list owns two containers.  The inventory container (windowId 0) exists from the join
 * sequence to the disconnect and is the ContainerPlayer of vanilla: the 2x2 crafting grid, the four armour slots,
 * the 36 inventory slots and the off hand, in exactly that order.  A second one exists while a block or an entity
 * has a window open, with the vanilla slot layout of its kind first and the 36 player slots after it - the order
 * net_gui.c (and a vanilla client) lays its own slots out in, because the slot index is the protocol.
 *
 * The slot arithmetic is not written twice.  Container / CSlot / container_slot_click (gui_container.h,
 * gui_inventory.c) is the port of net.minecraft.inventory.Container that single player already clicks through -
 * all seven ClickTypes, the QUICK_CRAFT drag state machine, the shift-click merge, the hotbar swap, the throw and
 * the double-click pickup-all - and this module builds Containers for it exactly the way the GUI does, only with
 * the remote player's InventoryPlayer instead of the local one (Container.player, set here, is what tells
 * container_slot_click whose cursor stack and whose hotbar to use; it stays NULL for every client container, so
 * single player runs the code it always ran).  What the server adds around that is the protocol: window ids,
 * detectAndSendChanges against the last stack sent per slot, the window properties of a furnace or a brewing
 * stand, and the transaction handshake.
 *
 * processClickWindow, packet for packet: the click is applied, and when the stack it produced is the one the
 * client said it would produce, an accepted SPacketConfirmTransaction goes out and detectAndSendChanges runs with
 * isChangingQuantityOnly set (so the client's own prediction is not overwritten).  When it is not, the transaction
 * is refused, the container stops accepting clicks until the client answers CPacketConfirmTransaction with the
 * same id, and the whole window is re-sent.  A spectator's click changes nothing and is answered with the window
 * contents, which is what keeps the view-only container access of blocks_containers.c view-only.
 *
 * Block containers read and write the tile entity's "Items" NBT the way gui_containers.c does - reloaded before
 * every click and stored after it, so a hopper or a furnace ticking between two clicks is never overwritten with
 * a stale copy - and the per-tick detectAndSendChanges reloads as well, so a hopper filling a chest somebody is
 * looking at shows up.  The InventoryEnderChest is the one inventory that is per player rather than per block:
 * the single-player one is a global in gui_containers.c, so each remote player gets its own copy here and the
 * global is swapped in and out around player_load / player_save (sv_window_ender_bind).
 *
 * The five windows with mechanics of their own are here too, each built on the logic single player already runs:
 *   the enchanting table   ContainerEnchantment.  The three offers come out of EnchantTable (gui_enchant.c) seeded
 *                          from EntityPlayer.xpSeed, and go out as the ten window properties vanilla's
 *                          detectAndSendChanges sends unconditionally (enchantLevels, xpSeed & -16, enchantClue,
 *                          worldClue).  CPacketEnchantItem is enchantItem.
 *   the anvil              ContainerRepair.  anvil_update_output (gui_enchant.c) is updateRepairOutput, the one
 *                          window property is maximumCost, MC|ItemName is updateItemName, and the output slot's
 *                          onTake charges the levels, eats the inputs and damages the anvil.
 *   the beacon             ContainerBeacon.  The three fields are TileEntityBeacon's Levels / Primary / Secondary,
 *                          and MC|Beacon takes one payment item and writes the two effects into the tile.
 *   villager trading       ContainerMerchant.  The recipe list goes out over MC|TrList exactly as
 *                          MerchantRecipeList.writeToBuf writes it, MC|TrSel is setCurrentRecipeIndex, and the
 *                          result slot's onTake pays the recipe and counts the use (EntityVillager.useRecipe).
 *   the horse inventory    ContainerHorseInventory, with the saddle and armour slots AbstractHorse defines and the
 *                          chest columns of a donkey, mule or llama; the slots point into the horse's own array.
 * One trap they share: while the server is answering a click, EntityPlayerMP.sendSlotContents drops every
 * SPacketSetSlot (isChangingQuantityOnly), so the output stack of a ContainerRepair or an InventoryMerchant never
 * crosses the wire - vanilla's client computes it from the same inputs with its own copy of the container, and
 * net_gui.c does the same here.
 *
 * Still not driven from here: the command block, structure block and command minecart editors, which are not
 * containers at all (vanilla sends the tile entity update and opens a screen, which the chunk map already does). */
#include "mods.h"          /* the mod event bus: inert with no mod loaded */
#include "server_internal.h"
#include "gui_container.h"
#include "gui_enchant.h"
#include "advancements.h"
#include "crafting.h"
#include "tile_tick.h"
#include "maps.h"            /* [items] ItemMap.onCreated */
#include "world.h"
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int stack_tags_equal(const ItemStack *a, const ItemStack *b);        /* item.c */
Nbt *tile_get(World *w, int x, int y, int z);                        /* tileentity.c */
Nbt *tile_get_or_create(World *w, int x, int y, int z);
int  beacon_valid_effect(int id);                                    /* tile_tick.c: TileEntityBeacon.isBeaconEffect */
ItemStack *horse_inventory(Entity *e, int *size, int *columns, int *flags);   /* mobs_passive2.c */
void horse_inventory_changed(Entity *e, const ItemStack *old_armor);
void villager_verify_selling_item(Entity *e, const ItemStack *st);
Entity *villager_customer(Entity *e);

/* GuiKind, as blocks_containers.c hands them to g_client_hooks.open_container */
enum {
    GUI_CHEST, GUI_ENDER_CHEST, GUI_CRAFTING_TABLE, GUI_FURNACE, GUI_ENCHANTING_TABLE, GUI_BREWING_STAND,
    GUI_BEACON, GUI_HOPPER, GUI_DISPENSER, GUI_SHULKER_BOX, GUI_ANVIL
};
#define GUI_INVENTORY (-1)
#define GUI_FORGE 200           /* a Forge mod's Container (Guis.java): its slots in its order, mirrored below */
#define GUI_MOD_INV 201         /* [luaent] a Lua mod's container over storage the mod layer owns (sv_window_open_mod) */

#define ID_CHEST 54
#define ID_TRAPPED_CHEST 146
#define ID_DROPPER 158
#define ID_CRAFTING_TABLE 58
#define ID_ENCHANTING_TABLE 116
#define ID_BEACON 138
#define ID_ANVIL_BLOCK 145

/* AbstractHorse.getHorseInventory flags, as mobs_passive2.c's horse_inventory reports them */
enum { HF_SADDLE = 1, HF_ARMOR = 2, HF_LLAMA = 4 };
#define ID_SADDLE_ITEM 329
#define ID_CARPET_ITEM 171

#define SV_MAX_FIELDS 10        /* ContainerEnchantment, the widest of them */

typedef struct SvWindow {
    Container c;
    int window_id;
    int kind;                       /* GUI_*, or GUI_INVENTORY for window 0 */
    const char *type_id;            /* SPacketOpenWindow's window type ("minecraft:chest", ...) */
    char title_key[96];             /* translation key, or "" when name[] is a literal */
    char name[128];                 /* the tile's custom name, when it has one */
    char title_json[1024];          /* the whole title component when neither of those says it (an entity's) */
    int container_slots;            /* slots before the player inventory */
    int spectator;                  /* opened by a spectator: view only */
    /* block backing */
    int tiles, per_tile;
    int pos[2][3];
    int check_block;                /* canInteractWith also wants this block id at pos[0] (0: no check) */
    ItemStack items[54];
    /* entity backing: the slots point into the entity's own array (no copy) */
    int entity_id;
    ItemStack *entity_items;
    /* crafting grid (the inventory container's 2x2 and the crafting table's 3x3) */
    CraftState craft;
    /* ContainerEnchantment / ContainerRepair */
    EnchantTable ench;
    AnvilLogic anvil;
    /* ContainerMerchant / InventoryMerchant */
    int merchant_recipe;            /* currentRecipe: index into the villager's list, -1 none */
    int merchant_index;             /* currentRecipeIndex, set by MC|TrSel */
    int merchant_resetting;
    /* ContainerHorseInventory */
    int horse_size, horse_columns, horse_flags;
    ItemStack horse_old_armor;
    /* IInventory fields -> SPacketWindowProperty */
    int fields[SV_MAX_FIELDS], last_fields[SV_MAX_FIELDS], field_count;
    int fields_always;              /* ContainerEnchantment / ContainerRepair resend every detectAndSendChanges */
    int send_result_slot;           /* SlotMerchantResult is an ordinary Slot, so sendSlotContents does send it */
    int craft_grid_changed;         /* slotChangedCraftingGrid ran: its SPacketSetSlot of the result is due */
    /* Container.inventoryItemStacks */
    ItemStack last[MAX_SLOTS];
    int last_known;
    int can_craft;                  /* Container.getCanCraft: 0 while a refused transaction is outstanding */
    int transaction;                /* Container.transactionID */
    /* GUI_FORGE: the Java Container's slots, layout[i] >= 0 the mod's own slot of that ordinal (mirrored in
     * forge_items), < 0 the player's inventory slot -1 - layout[i] */
    int forge_handle, forge_slots, forge_own;
    int forge_layout[MAX_SLOTS];
    ItemStack forge_items[MAX_SLOTS];
    /* [luagui] whose GUI_FORGE window it is: the Forge layer's hooks (g_sv_forge_window_hooks) or a Lua container's */
    const SvForgeWindowHooks *fh;
    /* [luaent] GUI_MOD_INV: the slots point into the mod layer's own array (entity_items), kept alive by it while the
     * window is open (mod_c->closed lets go) */
    SvModContainer mod_c;
} SvWindow;

/* The Forge layer's half of a GUI_FORGE window (src/forge/forge_bridge.c installs it; all NULL without one). */
SvForgeWindowHooks g_sv_forge_window_hooks;

/* InventoryEnderChest of each remote player (the local player's is gui_containers.c's global) */
typedef struct EnderBox {
    ServerPlayer *sp;
    ItemStack items[27];
    struct EnderBox *next;
} EnderBox;
static EnderBox *g_ender_boxes;

static SvWindow *win_of(ServerPlayer *sp) { return sp->window ? sp->window : sp->inv_window; }

/* ================================================================== the ender chest */
static EnderBox *ender_box(ServerPlayer *sp, int create) {
    for (EnderBox *b = g_ender_boxes; b; b = b->next) if (b->sp == sp) return b;
    if (!create) return NULL;
    EnderBox *b = xcalloc(1, sizeof *b);
    b->sp = sp;
    b->next = g_ender_boxes;
    g_ender_boxes = b;
    return b;
}

static void ender_box_free(ServerPlayer *sp) {
    for (EnderBox **p = &g_ender_boxes; *p; p = &(*p)->next)
        if ((*p)->sp == sp) {
            EnderBox *b = *p;
            *p = b->next;
            for (int i = 0; i < 27; i++) stack_free(&b->items[i]);
            free(b);
            return;
        }
}

/* player.c reads and writes "EnderItems" through gui_containers.c's single global (the local player's
 * InventoryEnderChest).  A remote player's player_load / player_save would overwrite the host's, so
 * server_players.c brackets both calls with bind / unbind: bind puts this player's box in the global and the
 * host's aside, unbind takes whatever is in the global back into the box and puts the host's back. */
static ItemStack g_ender_saved[27];
static ServerPlayer *g_ender_bound;

/* The player's own 27 slots, wherever they are at the moment: the global while bind has them swapped in there,
 * this player's box otherwise. server_players.c hands this out as server_player_ender_items, so commands that
 * address slot.enderchest.N (CommandReplaceItem -> EntityPlayer.replaceItemInInventory's 200.. range,
 * EntityPlayer.java:1706) reach the right player's box and not the host's. */
ItemStack *sv_window_ender_items(ServerPlayer *sp) {
    if (!sp) return NULL;
    if (g_ender_bound == sp) return gui_ender_items();
    return ender_box(sp, 1)->items;
}

void sv_window_ender_bind(ServerPlayer *sp) {
    if (!sp || g_ender_bound) return;
    EnderBox *b = ender_box(sp, 1);
    ItemStack *global = gui_ender_items();
    memcpy(g_ender_saved, global, sizeof g_ender_saved);
    memcpy(global, b->items, sizeof b->items);
    g_ender_bound = sp;
}

void sv_window_ender_unbind(ServerPlayer *sp) {
    if (!sp || g_ender_bound != sp) return;
    EnderBox *b = ender_box(sp, 1);
    ItemStack *global = gui_ender_items();
    memcpy(b->items, global, sizeof b->items);
    memcpy(global, g_ender_saved, sizeof g_ender_saved);
    memset(g_ender_saved, 0, sizeof g_ender_saved);
    g_ender_bound = NULL;
}

/* ================================================================== tile inventory IO */
static void tile_reload(SvWindow *w, World *world) {
    if (!world || w->tiles == 0) return;
    for (int k = 0; k < w->tiles; k++) {
        Nbt *nbt = tile_get(world, w->pos[k][0], w->pos[k][1], w->pos[k][2]);
        if (!nbt) continue;
        if (w->per_tile) tile_items_load(nbt, w->items + k * w->per_tile, w->per_tile);
        if (w->kind == GUI_BEACON) {
            /* ContainerBeacon's three fields come straight out of TileEntityBeacon (getField 0..2) */
            w->fields[0] = (int)nbt_int(nbt, "Levels", 0);
            w->fields[1] = beacon_valid_effect((int)nbt_int(nbt, "Primary", 0));
            w->fields[2] = beacon_valid_effect((int)nbt_int(nbt, "Secondary", 0));
        } else if (w->kind == GUI_FURNACE) {
            w->fields[0] = (int)(int16_t)nbt_int(nbt, "BurnTime", 0);
            w->fields[1] = tile_furnace_current_item_burn_time(world, w->pos[k][0], w->pos[k][1], w->pos[k][2]);
            w->fields[2] = (int)(int16_t)nbt_int(nbt, "CookTime", 0);
            w->fields[3] = (int)(int16_t)nbt_int(nbt, "CookTimeTotal", 0);
        } else if (w->kind == GUI_BREWING_STAND) {
            w->fields[0] = (int)(int16_t)nbt_int(nbt, "BrewTime", 0);
            w->fields[1] = (int)(int8_t)nbt_int(nbt, "Fuel", 0);
        }
    }
}

static void tile_store(SvWindow *w, World *world) {
    if (!world || w->tiles == 0 || w->per_tile == 0) return;
    for (int k = 0; k < w->tiles; k++) {
        Nbt *nbt = tile_get_or_create(world, w->pos[k][0], w->pos[k][1], w->pos[k][2]);
        if (!nbt) continue;
        if (w->kind == GUI_FURNACE) {
            /* TileEntityFurnace.setInventorySlotContents(0, a different item): cooking restarts */
            ItemStack old[3] = {{0, 0, 0, NULL, 0, 0}, {0, 0, 0, NULL, 0, 0}, {0, 0, 0, NULL, 0, 0}};
            tile_items_load(nbt, old, 3);
            if (!(st_item_equal(&old[0], &w->items[0]) && stack_tags_equal(&old[0], &w->items[0]))) {
                nbt_set_int(nbt, TAG_SHORT, "CookTimeTotal", 200);
                nbt_set_int(nbt, TAG_SHORT, "CookTime", 0);
            }
            for (int i = 0; i < 3; i++) stack_free(&old[i]);
        }
        tile_items_save(world, nbt, w->items + k * w->per_tile, w->per_tile);
    }
}

/* ================================================================== the Forge mirror
 * A GUI_FORGE window's own slots are a copy of the mod's Container's; the mod's inventories are the real ones.
 * forge_reload reads them (after running the Container's detectAndSendChanges when tick is set, as vanilla does
 * every tick), forge_store writes the copy back after a click, where it differs. Both cross as NBT: an "Items"
 * list of stacks with a "Slot" ordinal, which is what ItemStack.writeToNBT and stack_from_nbt agree on. */
static void forge_reload(SvWindow *w, int tick) {
    size_t len = 0;
    uint8_t *data;
    Nbt *root;
    if (w->kind != GUI_FORGE || !w->fh) return;
    /* [luagui] a Lua container's own slots come straight from its inventories */
    if (w->fh->load) { w->fh->load(w->forge_handle, w->forge_items, w->forge_own, tick); return; }
    if (!w->fh->read) return;
    data = w->fh->read(w->forge_handle, tick, &len);
    root = data && len ? nbt_parse(data, len) : NULL;
    free(data);
    if (!root) return;
    for (int k = 0; k < w->forge_own; k++) stack_free(&w->forge_items[k]);
    const Nbt *items = nbt_get(root, "Items");
    for (int i = 0; items && items->type == TAG_LIST && i < items->count; i++) {
        const Nbt *c = items->children[i];
        int k = (int)nbt_int(c, "Slot", -1);
        if (k >= 0 && k < w->forge_own) w->forge_items[k] = stack_from_nbt(c);
    }
    nbt_free(root);
}

static void forge_store(SvWindow *w) {
    Nbt *root, *items;
    uint8_t *data;
    size_t len = 0;
    if (w->kind != GUI_FORGE || !w->fh) return;
    if (w->fh->store) { w->fh->store(w->forge_handle, w->forge_items, w->forge_own); return; }   /* [luagui] */
    if (!w->fh->write) return;
    root = nbt_new(TAG_COMPOUND, "");
    items = nbt_new(TAG_LIST, "Items");
    items->list_type = TAG_COMPOUND;
    for (int k = 0; k < w->forge_own; k++) {
        if (stack_empty(&w->forge_items[k])) continue;
        Nbt *c = stack_to_nbt(&w->forge_items[k], NULL);
        nbt_set_int(c, TAG_INT, "Slot", k);
        nbt_add(items, c);
    }
    nbt_add(root, items);
    data = nbt_serialize(root, &len);
    nbt_free(root);
    if (data) w->fh->write(w->forge_handle, data, len);
    free(data);
}

/* Slot.isItemValid / Slot.getSlotStackLimit of the mod's own slots */
static int forge_valid(Container *c, int i, const ItemStack *st) {
    SvWindow *w = c->owner;
    if (!w->fh->valid || c->slots[i].inv != INV_TILE) return 1;
    return w->fh->valid(w->forge_handle, c->slots[i].index, st);
}

static int forge_can_take(Container *c, int i) {
    SvWindow *w = c->owner;
    if (!w->fh->can_take || c->slots[i].inv != INV_TILE) return 1;
    return w->fh->can_take(w->forge_handle, c->slots[i].index);
}

/* [luagui] Slot.onTake of the mod's own slots (a Lua container's) */
static void forge_taken(Container *c, int i, ItemStack *taken) {
    SvWindow *w = c->owner;
    if (w->fh->taken && c->slots[i].inv == INV_TILE) w->fh->taken(w->forge_handle, c->slots[i].index, taken);
}

static int forge_limit(Container *c, int i) {
    SvWindow *w = c->owner;
    if (!w->fh->limit || c->slots[i].inv != INV_TILE) return 64;
    return w->fh->limit(w->forge_handle, c->slots[i].index);
}

/* [luaent] Slot.isItemValidForSlot / getSlotStackLimit over a Lua mod's inventory (IInventory.isItemValidForSlot,
 * getInventoryStackLimit) */
static int mod_inv_valid(Container *c, int i, const ItemStack *st) {
    SvWindow *w = c->owner;
    if (c->slots[i].inv != INV_TILE || !w->mod_c.valid) return 1;
    return w->mod_c.valid(w->mod_c.inv, c->slots[i].index, st);
}

static int mod_inv_limit(Container *c, int i) {
    SvWindow *w = c->owner;
    if (c->slots[i].inv != INV_TILE || !w->mod_c.limit) return 64;
    return w->mod_c.limit(w->mod_c.inv, c->slots[i].index);
}

/* ================================================================== transferStackInSlot per container */
static ItemStack transfer_generic(Container *c, int n) {
    SvWindow *w = c->owner;
    return transfer_tile_then_player(c, n, w->container_slots, w->kind == GUI_DISPENSER);
}

/* ContainerFurnace.transferStackInSlot: slots 0 input, 1 fuel, 2 output; 3..29 inventory, 30..38 hotbar */
static ItemStack transfer_furnace(Container *c, int n) {
    ItemStack ret = stack_make(0, 0, 0);
    ItemStack *s = c->slots[n].st;
    if (stack_empty(s)) return ret;
    ret = stack_copy(s);
    int fail;
    if (n == 2) {
        fail = !container_merge(c, s, 3, 39, 1);
    } else if (n == 1 || n == 0) {
        fail = !container_merge(c, s, 3, 39, 0);
    } else {
        ItemStack smelted = furnace_smelting_result(s);
        int smeltable = !stack_empty(&smelted);
        stack_free(&smelted);
        if (smeltable) fail = !container_merge(c, s, 0, 1, 0);
        else if (furnace_is_fuel(s)) fail = !container_merge(c, s, 1, 2, 0);
        else if (n >= 3 && n < 30) fail = !container_merge(c, s, 30, 39, 0);
        else fail = n >= 30 && n < 39 && !container_merge(c, s, 3, 30, 0);
    }
    if (fail) { stack_free(&ret); return stack_make(0, 0, 0); }
    st_normalize(s);
    c->dirty = 1;
    if (s->count == ret.count) { stack_free(&ret); return stack_make(0, 0, 0); }
    if (c->on_take && n != 2) c->on_take(c, n, s);
    return ret;
}

/* ContainerBrewingStand.transferStackInSlot: 0..2 potions, 3 ingredient, 4 fuel */
static ItemStack transfer_brewing(Container *c, int n) {
    ItemStack ret = stack_make(0, 0, 0);
    ItemStack *s = c->slots[n].st;
    if (stack_empty(s)) return ret;
    ret = stack_copy(s);
    int fail;
    if (n >= 0 && n <= 4) {
        fail = !container_merge(c, s, 5, 41, 1);
    } else if (slot_is_valid(c, 3, s)) {
        fail = !container_merge(c, s, 3, 4, 0);
    } else if (slot_is_valid(c, 0, s) && !stack_empty(s)) {
        fail = !container_merge(c, s, 0, 3, 0);
    } else if (slot_is_valid(c, 4, s)) {
        fail = !container_merge(c, s, 4, 5, 0);
    } else if (n >= 5 && n < 32) {
        fail = !container_merge(c, s, 32, 41, 0);
    } else {
        fail = n >= 32 && n < 41 && !container_merge(c, s, 5, 32, 0);
    }
    if (fail) { stack_free(&ret); return stack_make(0, 0, 0); }
    st_normalize(s);
    c->dirty = 1;
    if (s->count == ret.count) { stack_free(&ret); return stack_make(0, 0, 0); }
    if (c->on_take) c->on_take(c, n, s);
    return ret;
}

/* ContainerWorkbench.transferStackInSlot: 0 result, 1..9 grid, 10..36 inventory, 37..45 hotbar */
static ItemStack transfer_workbench(Container *c, int n) {
    ItemStack ret = stack_make(0, 0, 0);
    ItemStack *s = c->slots[n].st;
    if (stack_empty(s)) return ret;
    ret = stack_copy(s);
    int fail;
    if (n == 0) {
        /* [items] Item.onCreated before the merge (a map from RecipesMapExtending is scaled) */
        if (c->player) maps_on_crafted(c->player->e.world, s);
        fail = !container_merge(c, s, 10, 46, 1);
    } else if (n >= 10 && n < 37) fail = !container_merge(c, s, 37, 46, 0);
    else if (n >= 37 && n < 46) fail = !container_merge(c, s, 10, 37, 0);
    else fail = !container_merge(c, s, 10, 46, 0);
    if (fail) { stack_free(&ret); return stack_make(0, 0, 0); }
    st_normalize(s);
    c->dirty = 1;
    if (s->count == ret.count) { stack_free(&ret); return stack_make(0, 0, 0); }
    if (c->on_take) c->on_take(c, n, s);
    return ret;
}

static void craft_changed(Container *c, int i) {
    SvWindow *w = c->owner;
    if (c->slots[i].inv != INV_CRAFT_MATRIX) return;
    craft_recompute(&w->craft);
    /* [items] Container.slotChangedCraftingGrid: doLimitedCrafting withholds a recipe the recipe book lacks */
    if (!stack_empty(&w->craft.result) && c->player &&
        !crafting_result_allowed(w->craft.grid, w->craft.w, w->craft.h, c->player->e.world, c->player)) {
        stack_free(&w->craft.result);
        memset(&w->craft.result, 0, sizeof w->craft.result);
    }
    w->craft_grid_changed = 1;   /* [items] and the SPacketSetSlot of the result it sends (detect_and_send_changes) */
}

static void craft_taken(Container *c, int i, ItemStack *taken) {
    SvWindow *w = c->owner;
    if (c->slots[i].kind != SK_CRAFT_RESULT) return;
    /* ItemCraftedEvent (SlotCrafting.onCrafting) */
    if (c->player && taken && !stack_empty(taken)) mods_event_item_crafted(&c->player->e, taken->id, taken->count);
    /* [items] SlotCrafting.onCrafting -> ItemStack.onCrafting -> Item.onCreated on the stack taken */
    if (c->player && taken) maps_on_crafted(c->player->e.world, taken);
    craft_on_take(c, &w->craft);
}

static int craft_can_merge(Container *c, int i) { return c->slots[i].inv != INV_CRAFT_RESULT; }

/* SlotFurnaceOutput.onCrafting: the experience the smelted stacks were worth */
static void furnace_taken(Container *c, int i, ItemStack *taken) {
    if (i != 2) return;
    SvWindow *w = c->owner;
    Player *p = c->player;
    int n = c->removed;
    /* ItemSmeltedEvent (SlotFurnaceOutput.onCrafting) */
    if (p && taken && !stack_empty(taken) && n > 0) mods_event_item_smelted(&p->e, taken->id, n);
    c->removed = 0;
    (void)w;
    if (!p || n <= 0 || stack_empty(taken)) return;
    furnace_output_taken(&p->e, taken, n);   /* [items] the statistic and the orbs */
}

/* ================================================================== ContainerEnchantment */
/* ContainerEnchantment.detectAndSendChanges' ten window properties, in its order */
static void ench_fields(SvWindow *w) {
    for (int i = 0; i < 3; i++) {
        w->fields[i] = w->ench.levels[i];
        w->fields[4 + i] = w->ench.clue[i];
        w->fields[7 + i] = w->ench.world_clue[i];
    }
    w->fields[3] = w->ench.xp_seed & -16;
}

/* ContainerEnchantment.onCraftMatrixChanged */
static void ench_recompute(SvWindow *w, World *world) {
    int power = world ? ench_bookshelf_power(world, w->pos[0][0], w->pos[0][1], w->pos[0][2]) : 0;
    ench_table_update(&w->ench, &w->items[0], power);
    ench_fields(w);
}

static void sv_ench_changed(Container *c, int i) {
    SvWindow *w = c->owner;
    if (i == 0 || i == 1) ench_recompute(w, c->player ? c->player->e.world : NULL);
}

/* ContainerEnchantment.transferStackInSlot (slots 0 item, 1 lapis, 2..37 player) */
static ItemStack transfer_enchant(Container *c, int n) {
    ItemStack none = stack_make(0, 0, 0);
    ItemStack *s = c->slots[n].st;
    if (stack_empty(s)) return none;
    ItemStack ret = stack_copy(s);
    int ok = 1;
    if (n == 0 || n == 1) {
        ok = container_merge(c, s, 2, 38, 1);
    } else if (s->id == 351 && s->damage == 4) {           /* Items.DYE, EnumDyeColor.BLUE */
        ok = container_merge(c, s, 1, 2, 1);
    } else if (stack_empty(c->slots[0].st) && slot_is_valid(c, 0, s)) {
        if (s->tag && s->count == 1) {
            slot_put(c, 0, stack_copy(s));
            s->count = 0;
        } else {
            slot_put(c, 0, stack_make(s->id, 1, s->damage));
            s->count--;
        }
    } else {
        ok = 0;
    }
    if (!ok) { stack_free(&ret); return none; }
    if (stack_empty(s)) slot_put(c, n, stack_make(0, 0, 0));
    else { c->dirty = 1; if (c->changed) c->changed(c, n); }
    if (!stack_empty(s) && s->count == ret.count) { stack_free(&ret); return none; }
    if (c->on_take) c->on_take(c, n, s);
    return ret;
}

/* ================================================================== ContainerRepair */
static void anvil_recompute(SvWindow *w, Player *p) {
    ItemStack out = anvil_update_output(&w->anvil, &w->items[0], &w->items[1], p && p->is_creative);
    stack_free(&w->items[2]);
    w->items[2] = out;
    w->fields[0] = w->anvil.maximum_cost;
}

static void sv_anvil_changed(Container *c, int i) {
    if (i != 0 && i != 1) return;
    anvil_recompute(c->owner, c->player);
}

/* the output slot's canTakeStack: the levels have to be there and the cost has to be real */
static int sv_anvil_can_take(Container *c, int i) {
    if (i != 2) return 1;
    SvWindow *w = c->owner;
    Player *p = c->player;
    if (!p) return 0;
    return (p->is_creative || p->xp_level >= w->anvil.maximum_cost) && w->anvil.maximum_cost > 0 &&
           !stack_empty(&w->items[2]);
}

/* the output Slot.onTake of ContainerRepair: the levels, the inputs and the anvil's own damage */
static void sv_anvil_on_take(Container *c, int i, ItemStack *taken) {
    if (i != 2) return;
    SvWindow *w = c->owner;
    Player *p = c->player;
    if (!p) return;
    World *world = p->e.world;
    int cost = w->anvil.maximum_cost;
    if (!p->is_creative) player_remove_levels(p, cost);
    /* ForgeHooks.onAnvilRepair(player, output, left, right): AnvilRepairEvent's break chance */
    float break_chance = mods_event_anvil_repair(&p->e, &w->items[0], &w->items[1], taken, 0.12f);
    slot_put(c, 0, stack_make(0, 0, 0));
    if (w->anvil.material_cost > 0 && !stack_empty(&w->items[1]) && w->items[1].count > w->anvil.material_cost) {
        w->items[1].count -= w->anvil.material_cost;
        c->dirty = 1;
        if (c->changed) c->changed(c, 1);
    } else {
        slot_put(c, 1, stack_make(0, 0, 0));
    }
    w->anvil.maximum_cost = 0;
    w->fields[0] = 0;
    if (!world) return;
    BState st = world_get_state(world, w->pos[0][0], w->pos[0][1], w->pos[0][2]);
    if (!p->is_creative && BS_ID(st) == ID_ANVIL_BLOCK && jr_next_float(&p->e.rand) < break_chance) {
        int id;
        int meta = block_state_to_legacy(st, &id);
        int dmg = (meta >> 2 & 3) + 1;
        if (dmg > 2) {
            world_set_state(world, w->pos[0][0], w->pos[0][1], w->pos[0][2], BS_AIR, 3);
            world_play_event(world, NULL, 1029, w->pos[0][0], w->pos[0][1], w->pos[0][2], 0);
        } else {
            world_set_state(world, w->pos[0][0], w->pos[0][1], w->pos[0][2],
                            block_state_from_legacy(ID_ANVIL_BLOCK, (meta & 3) | dmg << 2), 2);
            world_play_event(world, NULL, 1030, w->pos[0][0], w->pos[0][1], w->pos[0][2], 0);
        }
    } else {
        world_play_event(world, NULL, 1030, w->pos[0][0], w->pos[0][1], w->pos[0][2], 0);
    }
}

/* ContainerRepair.transferStackInSlot (0 left, 1 right, 2 output, 3..38 player) */
static ItemStack transfer_anvil(Container *c, int n) {
    ItemStack none = stack_make(0, 0, 0);
    ItemStack *s = c->slots[n].st;
    if (stack_empty(s)) return none;
    ItemStack ret = stack_copy(s);
    int ok = 1;
    if (n == 2) ok = container_merge(c, s, 3, 39, 1);
    else if (n == 0 || n == 1) ok = container_merge(c, s, 3, 39, 0);
    else if (n >= 3 && n < 39) ok = container_merge(c, s, 0, 2, 0);
    if (!ok) { stack_free(&ret); return none; }
    if (stack_empty(s)) slot_put(c, n, stack_make(0, 0, 0));
    else { c->dirty = 1; if (c->changed) c->changed(c, n); }
    if (!stack_empty(s) && s->count == ret.count) { stack_free(&ret); return none; }
    if (c->on_take) c->on_take(c, n, s);
    return ret;
}

/* ================================================================== ContainerBeacon */
/* ContainerBeacon.transferStackInSlot (0 payment, 1..36 player) */
static ItemStack transfer_beacon(Container *c, int n) {
    ItemStack none = stack_make(0, 0, 0);
    ItemStack *s = c->slots[n].st;
    if (stack_empty(s)) return none;
    ItemStack ret = stack_copy(s);
    int ok;
    if (n == 0) ok = container_merge(c, s, 1, 37, 1);
    else if (stack_empty(c->slots[0].st) && slot_is_valid(c, 0, s) && s->count == 1) ok = container_merge(c, s, 0, 1, 0);
    else if (n >= 1 && n < 28) ok = container_merge(c, s, 28, 37, 0);
    else if (n >= 28 && n < 37) ok = container_merge(c, s, 1, 28, 0);
    else ok = container_merge(c, s, 1, 37, 0);
    if (!ok) { stack_free(&ret); return none; }
    if (stack_empty(s)) slot_put(c, n, stack_make(0, 0, 0));
    else { c->dirty = 1; if (c->changed) c->changed(c, n); }
    if (!stack_empty(s) && s->count == ret.count) { stack_free(&ret); return none; }
    if (c->on_take) c->on_take(c, n, s);
    return ret;
}

/* ================================================================== ContainerMerchant */
static Entity *sv_merchant(SvWindow *w, World *world) {
    if (!world || !w->entity_id) return NULL;
    Entity *e = world_entity_by_id(world, w->entity_id);
    return e && !e->isDead ? e : NULL;
}

static int sv_recipe_disabled(const MerchantRecipe *r) { return r->uses >= r->max_uses; }

/* InventoryMerchant.resetRecipeAndSlots */
static void sv_merchant_reset(SvWindow *w, World *world) {
    if (w->merchant_resetting) return;
    w->merchant_resetting = 1;
    w->merchant_recipe = -1;
    const ItemStack *a = &w->items[0], *b = &w->items[1];
    ItemStack empty = stack_make(0, 0, 0);
    if (stack_empty(a)) { a = b; b = &empty; }
    Entity *v = sv_merchant(w, world);
    if (stack_empty(a) || !v) {
        stack_free(&w->items[2]);
        w->items[2] = stack_make(0, 0, 0);
    } else {
        int count = 0;
        MerchantRecipe *list = villager_get_recipes(v, &count);
        ItemStack result = stack_make(0, 0, 0);
        if (list) {
            int r = merchant_can_recipe_be_used(list, count, a, b, w->merchant_index);
            if (r >= 0 && !sv_recipe_disabled(&list[r])) {
                w->merchant_recipe = r;
                result = stack_copy(&list[r].sell);
            } else if (!stack_empty(b)) {
                r = merchant_can_recipe_be_used(list, count, b, a, w->merchant_index);
                if (r >= 0 && !sv_recipe_disabled(&list[r])) {
                    w->merchant_recipe = r;
                    result = stack_copy(&list[r].sell);
                }
            }
        }
        stack_free(&w->items[2]);
        w->items[2] = result;
        villager_verify_selling_item(v, &w->items[2]);
    }
    w->merchant_resetting = 0;
}

static void sv_merchant_changed(Container *c, int i) {
    if (i < 0 || i > 2) return;
    SvWindow *w = c->owner;
    sv_merchant_reset(w, c->player ? c->player->e.world : NULL);
}

/* SlotMerchantResult.onTake */
static void sv_merchant_on_take(Container *c, int i, ItemStack *taken) {
    if (i != 2) return;
    SvWindow *w = c->owner;
    Player *p = c->player;
    World *world = p ? p->e.world : NULL;
    /* [items] onCrafting first: ItemStack.onCrafting's stat.craftItem for the items taken, traded or not */
    if (p && taken && !stack_empty(taken)) stat_add_item(p, "stat.craftItem.", taken->id, taken->count);
    Entity *v = sv_merchant(w, world);
    if (!v) return;
    int count = 0;
    MerchantRecipe *list = villager_get_recipes(v, &count);
    int r = w->merchant_recipe;
    if (!list || r < 0 || r >= count) return;
    MerchantRecipe rec = list[r];       /* the list may grow (a new career tier) inside villager_use_recipe */
    if (merchant_recipe_do_trade(&rec, &w->items[0], &w->items[1]) || merchant_recipe_do_trade(&rec, &w->items[1], &w->items[0])) {
        adv_on_trade(v, p ? &p->e : NULL, taken);
        villager_use_recipe(v, r);
        sv_merchant_reset(w, world);
    }
}

/* ContainerMerchant.transferStackInSlot (0, 1 payment, 2 result, 3..38 player) */
static ItemStack transfer_merchant(Container *c, int n) {
    ItemStack ret = stack_make(0, 0, 0);
    ItemStack *s = c->slots[n].st;
    if (stack_empty(s)) return ret;
    ret = stack_copy(s);
    int fail;
    if (n == 2) fail = !container_merge(c, s, 3, 39, 1);
    else if (n == 0 || n == 1) fail = !container_merge(c, s, 3, 39, 0);
    else if (n >= 3 && n < 30) fail = !container_merge(c, s, 30, 39, 0);
    else fail = n >= 30 && n < 39 && !container_merge(c, s, 3, 30, 0);
    if (fail) { stack_free(&ret); return stack_make(0, 0, 0); }
    st_normalize(s);
    c->dirty = 1;
    if (c->changed) c->changed(c, n);
    if (s->count == ret.count) { stack_free(&ret); return stack_make(0, 0, 0); }
    if (c->on_take) c->on_take(c, n, s);
    return ret;
}

/* ================================================================== ContainerHorseInventory */
static int sv_horse_is_armor(SvWindow *w, const ItemStack *st) {
    if (stack_empty(st) || !(w->horse_flags & HF_ARMOR)) return 0;
    if (w->horse_flags & HF_LLAMA) return st->id == ID_CARPET_ITEM;
    return st->id >= 417 && st->id <= 419;
}

static int sv_horse_slot_valid(Container *c, int i, const ItemStack *st) {
    SvWindow *w = c->owner;
    if (i >= w->container_slots) return 1;
    if (i == 0) return !stack_empty(st) && st->id == ID_SADDLE_ITEM && stack_empty(c->slots[i].st) && (w->horse_flags & HF_SADDLE);
    if (i == 1) return sv_horse_is_armor(w, st);
    return 1;
}

static int sv_horse_slot_limit(Container *c, int i) { return i == 1 ? 1 : 64; }

static void sv_horse_changed(Container *c, int i) {
    SvWindow *w = c->owner;
    if (i >= w->container_slots) return;
    Player *p = c->player;
    Entity *e = p ? sv_merchant(w, p->e.world) : NULL;
    if (!e) return;
    horse_inventory_changed(e, &w->horse_old_armor);
    stack_free(&w->horse_old_armor);
    w->horse_old_armor = stack_copy(c->slots[1].st);
}

/* ContainerHorseInventory.transferStackInSlot */
static ItemStack transfer_horse(Container *c, int n) {
    SvWindow *w = c->owner;
    int size = w->container_slots;
    ItemStack ret = stack_make(0, 0, 0);
    ItemStack *s = c->slots[n].st;
    if (stack_empty(s)) return ret;
    ret = stack_copy(s);
    int fail;
    if (n < size) fail = !container_merge(c, s, size, c->count, 1);
    else if (slot_is_valid(c, 1, s) && stack_empty(c->slots[1].st)) fail = !container_merge(c, s, 1, 2, 0);
    else if (slot_is_valid(c, 0, s)) fail = !container_merge(c, s, 0, 1, 0);
    else fail = size <= 2 || !container_merge(c, s, 2, size, 0);
    if (fail) { stack_free(&ret); return stack_make(0, 0, 0); }
    st_normalize(s);
    c->dirty = 1;
    if (c->changed) c->changed(c, n);
    return ret;
}

/* ================================================================== building the containers */
static void win_free_backing(SvWindow *w) {
    for (int i = 0; i < 54; i++) stack_free(&w->items[i]);
    for (int i = 0; i < MAX_SLOTS; i++) stack_free(&w->forge_items[i]);
    for (int i = 0; i < MAX_SLOTS; i++) stack_free(&w->last[i]);
    for (int i = 0; i < 9; i++) stack_free(&w->craft.grid[i]);
    stack_free(&w->craft.result);
    stack_free(&w->horse_old_armor);
}

static void add_grid(Container *c, ItemStack *base, int n, int kind) {
    for (int i = 0; i < n; i++) container_add(c, &base[i], INV_TILE, i, 0, 0, kind);
}

/* shift-click in a Forge window: the mod's own slots and the player's are two groups, and a stack goes from one to
 * the other. transferStackInSlot is the mod's own Java, which runs over its own copy of the slots; this is the
 * rule nearly every mod's is (ContainerChest's), applied to the window's real slots. */
static ItemStack transfer_forge(Container *c, int n) {
    SvWindow *w = c->owner;
    ItemStack ret = stack_make(0, 0, 0);
    ItemStack *st = c->slots[n].st;
    int own_first = 1;
    if (stack_empty(st)) return ret;
    /* [luagui] a Lua container's own transferStackInSlot */
    if (w->fh->transfer && w->fh->transfer(w->forge_handle, c, n, &ret)) return ret;
    for (int i = 0; i < c->count; i++)
        if ((c->slots[i].inv == INV_TILE) != (i < w->forge_own)) own_first = 0;
    if (own_first) return transfer_tile_then_player(c, n, w->forge_own, 0);
    /* the groups interleave: merge slot by slot into the other group, stacks that match first */
    ret = stack_copy(st);
    for (int pass = 0; pass < 2 && !stack_empty(st); pass++)
        for (int i = 0; i < c->count && !stack_empty(st); i++) {
            if (i == n || (c->slots[i].inv == INV_TILE) == (c->slots[n].inv == INV_TILE)) continue;
            if (pass == 0 && stack_empty(c->slots[i].st)) continue;
            container_merge(c, st, i, i + 1, 0);
        }
    if (st->count == ret.count) { stack_free(&ret); return stack_make(0, 0, 0); }
    st_normalize(st);
    return ret;
}

/* the block / entity slots of each window kind, in vanilla's slot order, then the 36 player slots */
static void build_container(SvWindow *w, Player *p) {
    Container *c = &w->c;
    container_init(c, NULL);
    c->player = p;
    c->owner = w;
    switch (w->kind) {
    case GUI_FORGE:
        /* the Java Container's slots, in its order - which is the protocol's */
        for (int i = 0; i < w->forge_slots; i++) {
            int code = w->forge_layout[i];
            if (code >= 0) container_add(c, &w->forge_items[code], INV_TILE, code, 0, 0, SK_CUSTOM);
            else {
                int j = -1 - code;
                ItemStack *st = j < 36 ? &p->main[j] : j < 40 ? &p->armor[j - 36] : &p->offhand;
                container_add(c, st, INV_PLAYER, j, 0, 0, SK_NORMAL);
            }
        }
        w->container_slots = w->forge_own;
        c->custom_valid = forge_valid;
        c->custom_limit = forge_limit;
        c->custom_can_take = forge_can_take;
        c->transfer = transfer_forge;
        if (w->fh->taken) c->on_take = forge_taken;
        return;
    case GUI_INVENTORY:
        w->craft.w = w->craft.h = 2;
        w->craft.first_grid_slot = 1;
        build_player_container(c, p, &w->craft);
        /* [items] ContainerPlayer.onCraftMatrixChanged is the same slotChangedCraftingGrid as ContainerWorkbench's
         * (doLimitedCrafting, and the result's SPacketSetSlot), and its SlotCrafting the same onCrafting */
        c->owner = w;
        c->changed = craft_changed;
        c->on_take = craft_taken;
        w->container_slots = 46;
        return;
    case GUI_CRAFTING_TABLE:
        w->craft.w = w->craft.h = 3;
        w->craft.first_grid_slot = 1;
        container_add(c, &w->craft.result, INV_CRAFT_RESULT, 0, 0, 0, SK_CRAFT_RESULT);
        add_grid(c, w->craft.grid, 9, SK_NORMAL);
        for (int i = 1; i <= 9; i++) c->slots[i].inv = INV_CRAFT_MATRIX;
        w->container_slots = 10;
        c->transfer = transfer_workbench;
        c->changed = craft_changed;
        c->on_take = craft_taken;
        c->can_merge_slot = craft_can_merge;
        break;
    case GUI_FURNACE:
        container_add(c, &w->items[0], INV_TILE, 0, 0, 0, SK_NORMAL);
        container_add(c, &w->items[1], INV_TILE, 1, 0, 0, SK_FURNACE_FUEL);
        container_add(c, &w->items[2], INV_TILE, 2, 0, 0, SK_FURNACE_OUT);
        w->container_slots = 3;
        w->field_count = 4;
        c->transfer = transfer_furnace;
        c->on_take = furnace_taken;
        break;
    case GUI_BREWING_STAND:
        container_add(c, &w->items[0], INV_TILE, 0, 0, 0, SK_POTION);
        container_add(c, &w->items[1], INV_TILE, 1, 0, 0, SK_POTION);
        container_add(c, &w->items[2], INV_TILE, 2, 0, 0, SK_POTION);
        container_add(c, &w->items[3], INV_TILE, 3, 0, 0, SK_BREW_INGREDIENT);
        container_add(c, &w->items[4], INV_TILE, 4, 0, 0, SK_BREW_FUEL);
        w->container_slots = 5;
        w->field_count = 2;
        c->transfer = transfer_brewing;
        break;
    case GUI_SHULKER_BOX:
        add_grid(c, w->items, 27, SK_SHULKER);
        w->container_slots = 27;
        c->transfer = transfer_generic;
        break;
    case GUI_ENCHANTING_TABLE:
        container_add(c, &w->items[0], INV_OTHER, 0, 0, 0, SK_ENCHANT_ITEM);
        container_add(c, &w->items[1], INV_OTHER, 1, 0, 0, SK_ENCHANT_LAPIS);
        w->container_slots = 2;
        w->field_count = 10;
        w->fields_always = 1;
        c->transfer = transfer_enchant;
        c->changed = sv_ench_changed;
        break;
    case GUI_ANVIL:
        container_add(c, &w->items[0], INV_OTHER, 0, 0, 0, SK_NORMAL);
        container_add(c, &w->items[1], INV_OTHER, 1, 0, 0, SK_NORMAL);
        container_add(c, &w->items[2], INV_OTHER, 2, 0, 0, SK_OUTPUT);
        w->container_slots = 3;
        w->field_count = 1;
        w->fields_always = 1;
        c->transfer = transfer_anvil;
        c->changed = sv_anvil_changed;
        c->on_take = sv_anvil_on_take;
        c->custom_can_take = sv_anvil_can_take;
        break;
    case GUI_BEACON:
        container_add(c, &w->items[0], INV_OTHER, 0, 0, 0, SK_BEACON_PAYMENT);
        w->container_slots = 1;
        w->field_count = 3;
        c->transfer = transfer_beacon;
        break;
    case GUI_ENTITY_MERCHANT:
        container_add(c, &w->items[0], INV_OTHER, 0, 0, 0, SK_NORMAL);
        container_add(c, &w->items[1], INV_OTHER, 1, 0, 0, SK_NORMAL);
        /* SlotMerchantResult: nothing may be put in it, and decrStackSize takes the whole stack */
        container_add(c, &w->items[2], INV_OTHER, 2, 0, 0, SK_CRAFT_RESULT);
        w->container_slots = 3;
        w->send_result_slot = 1;
        c->transfer = transfer_merchant;
        c->changed = sv_merchant_changed;
        c->on_take = sv_merchant_on_take;
        break;
    case GUI_MOD_INV:
        /* [luaent] ContainerChest / ContainerHopper / ContainerDispenser over the mod's IInventory: its slots, then
         * the player's, shift-click moving between the two groups as ContainerChest.transferStackInSlot does */
        add_grid(c, w->entity_items, w->container_slots, SK_NORMAL);
        c->custom_valid = mod_inv_valid;
        c->custom_limit = mod_inv_limit;
        c->transfer = transfer_generic;
        break;
    case GUI_ENTITY_HORSE:
        /* the slots point straight into the horse's own array; disabled slots stay in the container */
        for (int i = 0; i < w->container_slots; i++)
            container_add(c, &w->entity_items[i], INV_OTHER, i, 0, 0, i < 2 ? SK_CUSTOM : SK_NORMAL);
        c->transfer = transfer_horse;
        c->changed = sv_horse_changed;
        c->custom_valid = sv_horse_slot_valid;
        c->custom_limit = sv_horse_slot_limit;
        break;
    default:                                   /* chest, ender chest, dispenser, dropper, hopper, minecarts */
        add_grid(c, w->entity_items ? w->entity_items : w->items, w->container_slots, SK_NORMAL);
        c->transfer = transfer_generic;
        break;
    }
    container_add_player_inventory(c, p, 0, 0);
}

/* ================================================================== packets */
static void send_open_window(ServerPlayer *sp, SvWindow *w) {
    Buf b = {0};
    pw_u8(&b, w->window_id);
    pw_string(&b, w->type_id);
    if (w->title_json[0]) {
        pw_string(&b, w->title_json);
    } else if (w->name[0]) {
        char *json = sv_text_json(w->name);
        pw_string(&b, json ? json : "{\"text\":\"\"}");
        free(json);
    } else {
        char *json = sv_translate_json(w->title_key, 0, NULL);
        pw_string(&b, json ? json : "{\"text\":\"\"}");
        free(json);
    }
    pw_u8(&b, w->container_slots);
    if (w->entity_id && !strcmp(w->type_id, "EntityHorse")) pw_i32(&b, w->entity_id);
    sv_pkt(sp, SP_OPEN_WINDOW, &b);
}

static void send_set_slot(ServerPlayer *sp, int window, int slot, const ItemStack *st) {
    Buf b = {0};
    pw_u8(&b, window & 0xFF);
    pw_i16(&b, slot);
    pw_slot(&b, st);
    sv_pkt(sp, SP_SET_SLOT, &b);
}

/* EntityPlayerMP.sendAllContents: SPacketWindowItems then the cursor stack as SPacketSetSlot(-1, -1) */
static void send_all_contents(ServerPlayer *sp, SvWindow *w) {
    Buf b = {0};
    pw_u8(&b, w->window_id);
    pw_i16(&b, w->c.count);
    for (int i = 0; i < w->c.count; i++) pw_slot(&b, w->c.slots[i].st);
    sv_pkt(sp, SP_WINDOW_ITEMS, &b);
    send_set_slot(sp, -1, -1, &sp->p->cursor);
    /* the copy detectAndSendChanges compares against is now up to date */
    for (int i = 0; i < w->c.count; i++) {
        stack_free(&w->last[i]);
        w->last[i] = stack_copy(w->c.slots[i].st);
    }
    w->last_known = 1;
    for (int i = 0; i < w->field_count; i++) w->last_fields[i] = w->fields[i];
}

static void send_window_property(ServerPlayer *sp, SvWindow *w, int id, int value) {
    Buf b = {0};
    pw_u8(&b, w->window_id);
    pw_i16(&b, id);
    pw_i16(&b, value);
    sv_pkt(sp, SP_WINDOW_PROPERTY, &b);
}

static void send_confirm(ServerPlayer *sp, int window, int action, int accepted) {
    Buf b = {0};
    pw_u8(&b, window & 0xFF);
    pw_i16(&b, action);
    pw_bool(&b, accepted);
    sv_pkt(sp, SP_CONFIRM_TRANSACTION, &b);
}

static int stacks_equal(const ItemStack *a, const ItemStack *b) {
    int ae = stack_empty(a), be = stack_empty(b);
    if (ae || be) return ae && be;
    return a->id == b->id && a->count == b->count && a->damage == b->damage && stack_tags_equal(a, b);
}

/* Container.detectAndSendChanges */
static void detect_and_send_changes(ServerPlayer *sp, SvWindow *w, int changing_quantity_only) {
    for (int i = 0; i < w->c.count; i++) {
        const ItemStack *cur = w->c.slots[i].st;
        int same = w->last_known && stacks_equal(cur, &w->last[i]);
        /* EntityPlayerMP.sendSlotContents: a SlotCrafting result is never sent, and nothing is sent while the
         * client's own prediction of this click is still authoritative - but a crafting grid's result is:
         * ContainerWorkbench / ContainerPlayer.slotChangedCraftingGrid sends it (SPacketSetSlot) every time the grid
         * changes, whatever the click and whether or not the result is a new one. The client computes no result of
         * its own (slotChangedCraftingGrid returns on a remote world), so a result the client's click took and the
         * server made again - a second batch from the same grid - must still be sent. */
        if (w->c.slots[i].kind == SK_CRAFT_RESULT && !w->send_result_slot) {
            if (w->c.slots[i].inv == INV_CRAFT_RESULT && w->craft_grid_changed) send_set_slot(sp, w->window_id, i, cur);
            if (!same) { stack_free(&w->last[i]); w->last[i] = stack_copy(cur); }
            continue;
        }
        if (same) continue;
        stack_free(&w->last[i]);
        w->last[i] = stack_copy(cur);
        if (changing_quantity_only) continue;
        send_set_slot(sp, w->window_id, i, cur);
    }
    w->last_known = 1;
    w->craft_grid_changed = 0;
    for (int i = 0; i < w->field_count; i++)
        if (w->fields_always || w->fields[i] != w->last_fields[i]) {
            w->last_fields[i] = w->fields[i];
            send_window_property(sp, w, i, w->fields[i]);
        }
}

/* ================================================================== canInteractWith */
static int can_interact_with(ServerPlayer *sp, SvWindow *w) {
    Player *p = sp->p;
    World *world = p ? p->e.world : NULL;
    if (!p || !world) return 0;
    if (w->kind == GUI_INVENTORY || w->kind == GUI_ENDER_CHEST) return 1;
    if (w->kind == GUI_FORGE) return !w->fh->can_interact || w->fh->can_interact(w->forge_handle);
    /* [luaent] IInventory.isUsableByPlayer: the inventory is still there (its tile entity was not removed) and, for one
     * at a position, the player within 8 blocks of it */
    if (w->kind == GUI_MOD_INV && w->mod_c.alive && !w->mod_c.alive(w->mod_c.inv)) return 0;
    if (w->entity_id) {
        Entity *e = world_entity_by_id(world, w->entity_id);
        if (!e || e->isDead) return 0;
        /* ContainerMerchant.canInteractWith asks the merchant for its customer and nothing else: walking away
         * from a villager does not close the trade window (entity_window_alive does that check) */
        if (w->kind == GUI_ENTITY_MERCHANT) return 1;
        double dx = p->e.posX - e->posX, dy = p->e.posY - e->posY, dz = p->e.posZ - e->posZ;
        return dx * dx + dy * dy + dz * dz <= 64.0;
    }
    /* ContainerWorkbench / ContainerEnchantment / ContainerRepair / ContainerBeacon all check the block first */
    if (w->check_block && BS_ID(world_get_state(world, w->pos[0][0], w->pos[0][1], w->pos[0][2])) != w->check_block)
        return 0;
    for (int k = 0; k < w->tiles; k++) {
        double dx = p->e.posX - (w->pos[k][0] + 0.5), dy = p->e.posY - (w->pos[k][1] + 0.5), dz = p->e.posZ - (w->pos[k][2] + 0.5);
        if (dx * dx + dy * dy + dz * dz <= 64.0) return 1;
    }
    return w->tiles == 0;
}

/* ================================================================== open / close */
static void window_dispose(ServerPlayer *sp, SvWindow *w) {
    Player *p = sp->p;
    World *world = p ? p->e.world : NULL;
    /* Container.onContainerClosed: the cursor stack is given back */
    if (p && !stack_empty(&p->cursor)) {
        ItemStack held = p->cursor;
        memset(&p->cursor, 0, sizeof p->cursor);
        player_toss_stack(p, held, 0);
    }
    if (w->kind == GUI_CRAFTING_TABLE && p) craft_return_grid(&w->craft, p);
    /* ContainerEnchantment.onContainerClosed: clearContainer(tableInventory) */
    if (w->kind == GUI_ENCHANTING_TABLE && p)
        for (int i = 0; i < 2; i++) {
            if (stack_empty(&w->items[i])) continue;
            ItemStack t = w->items[i];
            memset(&w->items[i], 0, sizeof t);
            player_place_back(p, t);
        }
    /* ContainerRepair.onContainerClosed: the output is dropped outright, the two inputs go back */
    if (w->kind == GUI_ANVIL && p) {
        stack_free(&w->items[2]);
        memset(&w->items[2], 0, sizeof w->items[2]);
        for (int i = 0; i < 2; i++) {
            if (stack_empty(&w->items[i])) continue;
            ItemStack t = w->items[i];
            memset(&w->items[i], 0, sizeof t);
            player_place_back(p, t);
        }
    }
    /* ContainerBeacon.onContainerClosed: beaconSlot.decrStackSize(getSlotStackLimit() = 1) is dropped on the floor;
     * [blocks] the rest of a payment a hopper piled up stays in the beacon (stored below) */
    if (w->kind == GUI_BEACON && p && !stack_empty(&w->items[0])) {
        ItemStack t = slot_decr(&w->c, 0, 1);
        player_toss_stack(p, t, 0);
    }
    /* ContainerMerchant.onContainerClosed: setCustomer(null), and both payment slots are dropped */
    if (w->kind == GUI_ENTITY_MERCHANT) {
        Entity *v = sv_merchant(w, world);
        if (v) villager_set_customer(v, NULL);
        stack_free(&w->items[2]);
        memset(&w->items[2], 0, sizeof w->items[2]);
        if (p)
            for (int i = 0; i < 2; i++) {
                if (stack_empty(&w->items[i])) continue;
                ItemStack t = w->items[i];
                memset(&w->items[i], 0, sizeof t);
                player_toss_stack(p, t, 0);
            }
    }
    if (w->per_tile && world) {
        tile_store(w, world);
        /* TileEntityChest / TileEntityShulkerBox.closeInventory; a spectator never opened it */
        if (!w->spectator && p)
            for (int k = 0; k < w->tiles; k++) tile_container_use(world, w->pos[k][0], w->pos[k][1], w->pos[k][2], -1, &p->e);
    }
    /* Container.onContainerClosed of the mod's Container, after its slots have the window's last contents */
    if (w->kind == GUI_FORGE) {
        forge_store(w);
        if (w->fh->closed) w->fh->closed(w->forge_handle);
    }
    /* [luaent] closeInventory; the window no longer holds the mod's inventory, whose slots are not the window's to free */
    if (w->kind == GUI_MOD_INV) {
        for (int i = 0; i < w->container_slots; i++) w->c.slots[i].st = NULL;
        if (w->mod_c.closed) w->mod_c.closed(w->mod_c.inv, p ? &p->e : NULL);
        w->entity_items = NULL;
    }
    if (w->kind == GUI_ENDER_CHEST) {
        EnderBox *b = ender_box(sp, 1);
        for (int i = 0; i < 27; i++) { stack_free(&b->items[i]); b->items[i] = w->items[i]; memset(&w->items[i], 0, sizeof w->items[i]); }
    }
    win_free_backing(w);
    free(w);
}

void sv_window_close(ServerPlayer *sp, int send) {
    if (!sp || !sp->window) return;
    SvWindow *w = sp->window;
    /* EntityPlayerMP.closeContainer: onContainerClosed, then PlayerContainerEvent.Close */
    if (sp->p) mods_event_container(&sp->p->e, w->window_id, 0);
    if (send) {
        Buf b = {0};
        pw_u8(&b, w->window_id);
        sv_pkt(sp, SP_CLOSE_WINDOW, &b);
    }
    sp->window = NULL;
    window_dispose(sp, w);
    sp->pending_tx_valid = 0;
    /* back to the inventory container: the client shows its own inventory again */
    if (sp->inv_window) {
        SvWindow *inv = sp->inv_window;
        inv->last_known = 0;
        detect_and_send_changes(sp, inv, 0);
    }
}

/* NetHandlerPlayServer.processCloseWindow -> EntityPlayerMP.closeContainer: openContainer.onContainerClosed, which
 * with nothing else open is the inventory's own ContainerPlayer: Container.onContainerClosed drops the cursor stack
 * and clearContainer puts the 2x2 crafting grid back (InventoryPlayer.placeItemBackInInventory). The client did
 * the same when its GuiInventory closed (it emptied its cursor and its grid), so the server has to: it used to
 * return here with no window open, keeping the cursor stack and the grid that the client no longer showed - and
 * the next stack put back from the client's grid landed in a slot the server had something else in. */
void sv_window_close_packet(ServerPlayer *sp) {
    if (!sp || !sp->p) return;
    if (sp->window) { sv_window_close(sp, 0); return; }
    Player *p = sp->p;
    if (!stack_empty(&p->cursor)) {
        ItemStack held = p->cursor;
        memset(&p->cursor, 0, sizeof p->cursor);
        player_toss_stack(p, held, 0);
    }
    if (sp->inv_window) craft_return_grid(&((SvWindow *)sp->inv_window)->craft, p);
}

static int next_window_id(ServerPlayer *sp) {
    sp->window_counter = sp->window_counter % 100 + 1;
    return sp->window_counter;
}

static SvWindow *window_open(ServerPlayer *sp, int kind, const char *type_id, const char *title_key) {
    if (sp->window) sv_window_close(sp, 1);
    SvWindow *w = xcalloc(1, sizeof *w);
    w->kind = kind;
    w->type_id = type_id;
    snprintf(w->title_key, sizeof w->title_key, "%s", title_key);
    w->can_craft = 1;
    w->window_id = next_window_id(sp);
    return w;
}

static void window_finish(ServerPlayer *sp, SvWindow *w) {
    build_container(w, sp->p);
    send_open_window(sp, w);
    sp->window = w;
    send_all_contents(sp, w);
    for (int i = 0; i < w->field_count; i++) send_window_property(sp, w, i, w->fields[i]);
    /* EntityPlayerMP.displayGUIChest & co.: PlayerContainerEvent.Open once the container has its listener */
    if (sp->p) mods_event_container(&sp->p->e, w->window_id, 1);
}

/* ================================================================== the block containers */
static void tile_name(SvWindow *w, World *world, const char *key) {
    snprintf(w->title_key, sizeof w->title_key, "%s", key);
    Nbt *t = w->tiles ? tile_get(world, w->pos[0][0], w->pos[0][1], w->pos[0][2]) : NULL;
    const char *custom = t ? nbt_string(t, "CustomName", "") : "";
    if (custom && custom[0]) snprintf(w->name, sizeof w->name, "%s", custom);
}

static void add_tile_pos(SvWindow *w, World *world, int x, int y, int z) {
    int k = w->tiles++;
    w->pos[k][0] = x; w->pos[k][1] = y; w->pos[k][2] = z;
    tile_get_or_create(world, x, y, z);
}

void sv_window_open_block(ServerPlayer *sp, int x, int y, int z, int gui_kind) {
    Player *p = sp ? sp->p : NULL;
    World *world = p ? p->e.world : NULL;
    if (!world) return;
    static const struct { int kind; const char *type; const char *key; int slots; int per_tile; int block; } K[] = {
        {GUI_CHEST, "minecraft:chest", "container.chest", 27, 27, 0},
        {GUI_ENDER_CHEST, "minecraft:chest", "container.enderchest", 27, 27, 0},
        {GUI_CRAFTING_TABLE, "minecraft:crafting_table", "container.crafting", 0, 0, ID_CRAFTING_TABLE},
        {GUI_FURNACE, "minecraft:furnace", "container.furnace", 3, 3, 0},
        {GUI_BREWING_STAND, "minecraft:brewing_stand", "container.brewing", 5, 5, 0},
        {GUI_HOPPER, "minecraft:hopper", "container.hopper", 5, 5, 0},
        {GUI_DISPENSER, "minecraft:dispenser", "container.dispenser", 9, 9, 0},
        {GUI_SHULKER_BOX, "minecraft:shulker_box", "container.shulkerBox", 27, 27, 0},
        {GUI_ENCHANTING_TABLE, "minecraft:enchanting_table", "container.enchant", 2, 0, ID_ENCHANTING_TABLE},
        {GUI_ANVIL, "minecraft:anvil", "container.repair", 3, 0, ID_ANVIL_BLOCK},
        {GUI_BEACON, "minecraft:beacon", "container.beacon", 1, 1, ID_BEACON},   /* [blocks] the tile's payment */
    };
    const char *type = NULL, *key = NULL;
    int slots = 0, per_tile = 0, block = 0;
    for (size_t i = 0; i < sizeof K / sizeof K[0]; i++)
        if (K[i].kind == gui_kind) {
            type = K[i].type; key = K[i].key; slots = K[i].slots; per_tile = K[i].per_tile; block = K[i].block;
            break;
        }
    if (!type) {
        /* the command block / structure block editors, which are not containers at all */
        sv_warn("%s tried to open GUI kind %d, which the server does not drive yet", sp->name, gui_kind);
        return;
    }
    SvWindow *w = window_open(sp, gui_kind, type, key);
    w->per_tile = per_tile;
    w->container_slots = slots;
    w->check_block = block;
    w->spectator = p->game_type == 3;

    if (gui_kind == GUI_ENCHANTING_TABLE || gui_kind == GUI_ANVIL || gui_kind == GUI_BEACON) {
        /* the block position is all canInteractWith needs; the slots are the container's own, not the tile's -
         * except the beacon's payment slot, which is TileEntityBeacon's own (a hopper can fill it, tile_tick.c).
         * The enchanting table and the beacon do have a tile entity (the custom name, and the beacon's fields). */
        w->tiles = 1;
        w->pos[0][0] = x; w->pos[0][1] = y; w->pos[0][2] = z;
        if (gui_kind == GUI_ENCHANTING_TABLE) {
            tile_name(w, world, key);
            w->ench.xp_seed = player_xp_seed(p);
            ench_recompute(w, world);
        } else if (gui_kind == GUI_BEACON) {
            tile_get_or_create(world, x, y, z);
            tile_name(w, world, key);
            tile_reload(w, world);
        }
        /* ContainerRepair leaves maximumCost at 0 with both inputs empty, which is what fields[] already holds */
        window_finish(sp, w);
        return;
    }
    if (gui_kind == GUI_ENDER_CHEST) {
        EnderBox *b = ender_box(sp, 1);
        for (int i = 0; i < 27; i++) { w->items[i] = b->items[i]; memset(&b->items[i], 0, sizeof b->items[i]); }
        snprintf(w->title_key, sizeof w->title_key, "container.enderchest");
    } else if (gui_kind == GUI_CRAFTING_TABLE) {
        /* BlockWorkbench has no tile entity: only the position canInteractWith measures against */
        w->tiles = 1;
        w->per_tile = 0;
        w->pos[0][0] = x; w->pos[0][1] = y; w->pos[0][2] = z;
    } else if (gui_kind == GUI_CHEST) {
        /* BlockChest.getContainer: EnumFacing.Plane.HORIZONTAL order north, east, south, west */
        int id = BS_ID(world_get_state(world, x, y, z));
        static const int DIRS[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};
        int other = -1;
        for (int i = 0; i < 4; i++)
            if (BS_ID(world_get_state(world, x + DIRS[i][0], y, z + DIRS[i][1])) == id) { other = i; break; }
        if (other == 3 || other == 0) {
            add_tile_pos(w, world, x + DIRS[other][0], y, z + DIRS[other][1]);
            add_tile_pos(w, world, x, y, z);
        } else {
            add_tile_pos(w, world, x, y, z);
            if (other >= 0) add_tile_pos(w, world, x + DIRS[other][0], y, z + DIRS[other][1]);
        }
        w->container_slots = w->tiles * 27;
        tile_name(w, world, w->tiles == 2 ? "container.chestDouble" : "container.chest");
    } else {
        add_tile_pos(w, world, x, y, z);
        if (gui_kind == GUI_DISPENSER && BS_ID(world_get_state(world, x, y, z)) == ID_DROPPER)
            key = "container.dropper";
        tile_name(w, world, key);
    }
    tile_reload(w, world);
    window_finish(sp, w);
    /* TileEntityChest / TileEntityShulkerBox.openInventory: the lid, the sound and the trapped chest's signal.
     * A spectator opens nothing (EntityPlayerMP.displayGUIChest skips it). */
    if (!w->spectator && w->per_tile)
        for (int k = 0; k < w->tiles; k++) tile_container_use(world, w->pos[k][0], w->pos[k][1], w->pos[k][2], 1, &p->e);
}

/* ================================================================== the entity containers */
/* EntityMinecartContainer: the cart's own ItemStack array is the inventory, so the container slots point straight
 * into it (mobs_misc.c keeps it alive for as long as the entity is, and the window closes the tick the entity
 * dies - canInteractWith, plus the check at the top of every click). */
ItemStack *minecart_inventory(Entity *e, int *count);        /* mobs_misc.c */
int minecart_loot_pending(Entity *e);

/* EntityVillager.getDisplayName: the career name, or the custom name when it has one */
static void merchant_title(Entity *v, SvWindow *w) {
    if (v->custom_name && v->custom_name[0]) { snprintf(w->name, sizeof w->name, "%s", v->custom_name); return; }
    int prof = entity_get_int(v, "villager.profession", 0), career = entity_get_int(v, "villager.career", 0);
    const char *c = villager_career_name(prof, career);   /* vanilla's careers, or a Forge mod profession's */
    if (c) snprintf(w->title_key, sizeof w->title_key, "entity.Villager.%s", c);
    else snprintf(w->title_key, sizeof w->title_key, "entity.Villager.name");
}

/* MerchantRecipeList.writeToBuf, over the MC|TrList plugin channel (EntityPlayerMP.displayVillagerTradeGui) */
static void send_trade_list(ServerPlayer *sp, SvWindow *w, Entity *v) {
    int count = 0;
    MerchantRecipe *list = villager_get_recipes(v, &count);
    if (!list) return;
    Buf payload = {0};
    pw_i32(&payload, w->window_id);
    pw_u8(&payload, count & 0xFF);
    for (int i = 0; i < count; i++) {
        pw_slot(&payload, &list[i].buy1);
        pw_slot(&payload, &list[i].sell);
        int second = !stack_empty(&list[i].buy2);
        pw_bool(&payload, second);
        if (second) pw_slot(&payload, &list[i].buy2);
        pw_bool(&payload, sv_recipe_disabled(&list[i]));
        pw_i32(&payload, list[i].uses);
        pw_i32(&payload, list[i].max_uses);
    }
    Buf b = {0};
    pw_string(&b, "MC|TrList");
    pw_bytes(&b, payload.data, payload.len);
    buf_free(&payload);
    sv_pkt(sp, SP_CUSTOM_PAYLOAD, &b);
}

/* Entity.getDisplayName as JSON: a TextComponentString of ScorePlayerTeam.formatPlayerName(team, getName()) whose
 * style carries the UUID as its insertion and getHoverEvent, SHOW_ENTITY with the text of an NBTTagCompound
 * {id, type, name} - written in its HashMap's iteration order, name, id, type. getName is the custom name when
 * there is one, else "entity.<old name>.name" translated. */
static void nbt_quote(Buf *b, const char *s) {
    pw_u8(b, '"');
    for (; *s; s++) {
        if (*s == '"' || *s == '\\') pw_u8(b, '\\');
        pw_u8(b, (uint8_t)*s);
    }
    pw_u8(b, '"');
}

static void entity_display_json(Entity *e, char *out, size_t n) {
    char name[256], shown[300], uuid[37], key[96];
    if (e->custom_name && e->custom_name[0]) snprintf(name, sizeof name, "%s", e->custom_name);
    else {
        if (e->type && e->type->old_name) snprintf(key, sizeof key, "entity.%s.name", e->type->old_name);
        else snprintf(key, sizeof key, "entity.generic.name");
        snprintf(name, sizeof name, "%s", i18n(key));
    }
    entity_display_name(e, shown, sizeof shown);     /* the same name with the team's prefix and suffix */
    uuid_to_string(e->uuid_most, e->uuid_least, uuid);
#define PW_LIT(buf, s) pw_bytes((buf), (const uint8_t *)(s), sizeof(s) - 1)
    Buf nbt = {0};
    PW_LIT(&nbt, "{name:");
    nbt_quote(&nbt, name);
    PW_LIT(&nbt, ",id:");
    nbt_quote(&nbt, uuid);
    const char *type = entity_type_name(e);
    if (type && type[0]) {
        char rl[128];
        snprintf(rl, sizeof rl, "%s%s", strchr(type, ':') ? "" : "minecraft:", type);
        PW_LIT(&nbt, ",type:");
        nbt_quote(&nbt, rl);
    }
    PW_LIT(&nbt, "}");
    pw_u8(&nbt, 0);
    Buf b = {0};
    PW_LIT(&b, "{\"insertion\":");
    sv_json_escape(&b, uuid);
    PW_LIT(&b, ",\"hoverEvent\":{\"action\":\"show_entity\",\"value\":{\"text\":");
    sv_json_escape(&b, (const char *)nbt.data);
    PW_LIT(&b, "}},\"text\":");
    sv_json_escape(&b, shown);
#undef PW_LIT
    pw_u8(&b, '}');
    pw_u8(&b, 0);
    snprintf(out, n, "%s", (const char *)b.data);
    buf_free(&nbt);
    buf_free(&b);
}

/* EntityPlayer.getDisplayName as JSON: ScorePlayerTeam.formatPlayerName(team, getName()) as a TextComponentString
 * whose style suggests "/msg <name> " when clicked, has Entity.getHoverEvent (SHOW_ENTITY with the text of an
 * NBTTagCompound {id, name} - EntityList.getKey of a player is null, so there is no type; HashMap order puts name
 * first) and the name as its insertion. Gson writes the style before the text. */
void sv_player_display_json(Entity *e, const char *name, char *out, size_t n) {
    char shown[300], uuid[37];
    entity_display_name(e, shown, sizeof shown);
    uuid_to_string(e->uuid_most, e->uuid_least, uuid);
#define PW_LIT(buf, s) pw_bytes((buf), (const uint8_t *)(s), sizeof(s) - 1)
    Buf nbt = {0};
    PW_LIT(&nbt, "{name:");
    nbt_quote(&nbt, name);
    PW_LIT(&nbt, ",id:");
    nbt_quote(&nbt, uuid);
    PW_LIT(&nbt, "}");
    pw_u8(&nbt, 0);
    char msg[300];
    snprintf(msg, sizeof msg, "/msg %s ", name);
    Buf b = {0};
    PW_LIT(&b, "{\"insertion\":");
    sv_json_escape(&b, name);
    PW_LIT(&b, ",\"clickEvent\":{\"action\":\"suggest_command\",\"value\":");
    sv_json_escape(&b, msg);
    PW_LIT(&b, "},\"hoverEvent\":{\"action\":\"show_entity\",\"value\":{\"text\":");
    sv_json_escape(&b, (const char *)nbt.data);
    PW_LIT(&b, "}},\"text\":");
    sv_json_escape(&b, shown);
#undef PW_LIT
    pw_u8(&b, '}');
    pw_u8(&b, 0);
    snprintf(out, n, "%s", (const char *)b.data);
    buf_free(&nbt);
    buf_free(&b);
}

void sv_window_open_entity(ServerPlayer *sp, Entity *e, int gui_kind) {
    Player *p = sp ? sp->p : NULL;
    if (!p || !e) return;
    if (gui_kind == GUI_ENTITY_MERCHANT) {
        /* EntityPlayerMP.displayVillagerTradeGui: the window, then MerchantRecipeList over MC|TrList */
        int count = 0;
        if (!villager_get_recipes(e, &count) || count <= 0) return;
        SvWindow *w = window_open(sp, GUI_ENTITY_MERCHANT, "minecraft:villager", "entity.Villager.name");
        w->entity_id = e->id;
        w->merchant_recipe = -1;
        w->spectator = p->game_type == 3;
        merchant_title(e, w);
        window_finish(sp, w);
        send_trade_list(sp, w, e);
        return;
    }
    if (gui_kind == GUI_ENTITY_HORSE) {
        /* EntityPlayerMP.openGuiHorseInventory: "EntityHorse", the inventory size and the horse's entity id */
        int size = 0, cols = 0, flags = 0;
        ItemStack *inv = horse_inventory(e, &size, &cols, &flags);
        if (!inv || size <= 0) return;
        SvWindow *w = window_open(sp, GUI_ENTITY_HORSE, "EntityHorse", "");
        w->entity_id = e->id;
        w->entity_items = inv;
        w->container_slots = size;
        w->horse_size = size;
        w->horse_columns = cols;
        w->horse_flags = flags;
        w->horse_old_armor = stack_copy(&inv[1]);
        w->spectator = p->game_type == 3;
        if (e->custom_name && e->custom_name[0]) snprintf(w->name, sizeof w->name, "%s", e->custom_name);
        else if (e->type && e->type->old_name) snprintf(w->title_key, sizeof w->title_key, "entity.%s.name", e->type->old_name);
        else snprintf(w->title_key, sizeof w->title_key, "entity.Horse.name");
        window_finish(sp, w);
        return;
    }
    const char *type = NULL;
    switch (gui_kind) {
    case GUI_ENTITY_MINECART_CHEST: type = "minecraft:chest"; break;
    case GUI_ENTITY_MINECART_HOPPER: type = "minecraft:hopper"; break;
    default:
        sv_warn("%s tried to open entity GUI kind %d, which the server does not drive yet", sp->name, gui_kind);
        return;
    }
    /* ILootContainer with a pending loot table: a spectator is refused (EntityPlayerMP.displayGUIChest) */
    if (p->game_type == 3 && minecart_loot_pending(e)) {
        char *json = sv_translate_json_color("container.spectatorCantOpen", "red", 0, NULL);
        sv_send_chat_json(sp, json, CHAT_GAME_INFO);
        free(json);
        return;
    }
    int n = 0;
    ItemStack *inv = minecart_inventory(e, &n);
    if (!inv || n <= 0) return;
    SvWindow *w = window_open(sp, GUI_CHEST, type, "");
    w->container_slots = n;
    w->entity_id = e->id;
    w->entity_items = inv;
    w->spectator = p->game_type == 3;
    /* displayGUIChest's title is the cart's IInventory.getDisplayName, which EntityMinecartContainer leaves to
     * Entity: "Minecart with Chest" / the custom name, not a container.* key */
    entity_display_json(e, w->title_json, sizeof w->title_json);
    window_finish(sp, w);
}

/* the entity is still there and still the one the window was opened on */
static int entity_window_alive(SvWindow *w, World *world) {
    if (!w->entity_id) return 1;
    if (!world) return 0;
    Entity *e = world_entity_by_id(world, w->entity_id);
    if (!e || e->isDead) return 0;
    if (w->kind == GUI_ENTITY_MERCHANT) {
        /* ContainerMerchant.canInteractWith: this player is still the villager's customer */
        return w->c.player && villager_customer(e) == &w->c.player->e;
    }
    if (w->kind == GUI_ENTITY_HORSE) {
        /* the chest was taken off (or the inventory resized): the container no longer matches the entity */
        int size = 0, cols = 0, flags = 0;
        return horse_inventory(e, &size, &cols, &flags) == w->entity_items && size == w->container_slots;
    }
    int n = 0;
    return minecart_inventory(e, &n) == w->entity_items && n == w->container_slots;
}

/* ================================================================== the g_client_hooks.open_container path
 * A block or an entity decides to open a container by calling player_open_container (glue.c), which goes through
 * the one global hook game.c installs for the local player.  The server chains itself in front of it: a remote
 * player's container is built here, everybody else's is passed on to whoever was there before (stats.c's stat
 * wrapper, and game.c's screen_container at the end of it). */
static void (*sv_prev_open_container)(void *ctx, Player *p, int x, int y, int z, int kind);
static int sv_hooks_installed;

static void sv_open_container_hook(void *ctx, Player *p, int x, int y, int z, int kind) {
    ServerPlayer *sp = p ? sv_player_of(&p->e) : NULL;
    if (sp && sp->c) {
        /* the command block / structure block / command minecart editors are not containers at all: the client
         * opens them itself, and for the command block displayGuiCommandBlock sends its tile entity (the structure
         * block's is in every chunk packet, the cart's command is entity metadata) */
        if (kind == 30) { sv_send_command_block_update(sp, p->e.world, x, y, z); return; }
        if (kind == 31 || kind == 104) return;
        if (kind >= 100) {
            Entity *e = world_entity_by_id(p->e.world, x);     /* entity kinds carry the entity id in x */
            if (e) sv_window_open_entity(sp, e, kind);
        } else {
            sv_window_open_block(sp, x, y, z, kind);
        }
        return;
    }
    if (sv_prev_open_container) sv_prev_open_container(ctx, p, x, y, z, kind);
}

/* ================================================================== the g_client_hooks.status_message path
 * EntityPlayerMP.sendStatusMessage(component, actionBar): an SPacketChat to that player, ChatType.GAME_INFO for
 * the action bar and CHAT otherwise.  Shared code (a spectator refused by a loot container, a locked chest, a bed)
 * calls player_send_status / player_send_status_key with the component spelled out (a translation key and its
 * arguments, or literal text, and a colour); status_message_json writes it as it is.  game.c's hook only serves the
 * local player, so without this a served player heard none of them. */
static void (*sv_prev_status_message)(void *ctx, Player *p, const StatusMessage *m, int action_bar);

static void sv_status_message_hook(void *ctx, Player *p, const StatusMessage *m, int action_bar) {
    ServerPlayer *sp = p ? sv_player_of(&p->e) : NULL;
    if (sp && sp->c && m) {
        /* player_respawn's missing-bed line: recreatePlayerEntity says it with SPacketChangeGameState(0) instead
         * (server_players.c), and the client prints it from that */
        if (m->key && !strcmp(m->key, "tile.bed.notValid")) return;
        char *json = status_message_json(m);
        sv_send_chat_json(sp, json, action_bar ? CHAT_GAME_INFO : CHAT_CHAT);
        free(json);
        return;
    }
    if (sv_prev_status_message) sv_prev_status_message(ctx, p, m, action_bar);
}

void sv_window_hooks_install(void) {
    if (sv_hooks_installed) return;
    sv_prev_open_container = g_client_hooks.open_container;
    g_client_hooks.open_container = sv_open_container_hook;
    sv_prev_status_message = g_client_hooks.status_message;
    g_client_hooks.status_message = sv_status_message_hook;
    sv_hooks_installed = 1;
}

void sv_window_hooks_remove(void) {
    if (!sv_hooks_installed) return;
    if (g_client_hooks.open_container == sv_open_container_hook) g_client_hooks.open_container = sv_prev_open_container;
    if (g_client_hooks.status_message == sv_status_message_hook) g_client_hooks.status_message = sv_prev_status_message;
    sv_prev_open_container = NULL;
    sv_prev_status_message = NULL;
    sv_hooks_installed = 0;
}

/* ================================================================== the module entry points */
void sv_window_init(ServerPlayer *sp) {
    if (!sp || !sp->p || sp->inv_window) return;
    SvWindow *w = xcalloc(1, sizeof *w);
    w->kind = GUI_INVENTORY;
    w->type_id = "minecraft:container";
    w->window_id = 0;
    w->can_craft = 1;
    build_container(w, sp->p);
    sp->inv_window = w;
    /* the join sequence already sent window 0, so the first detectAndSendChanges must not repeat it */
    for (int i = 0; i < w->c.count; i++) w->last[i] = stack_copy(w->c.slots[i].st);
    w->last_known = 1;
}

void sv_window_free(ServerPlayer *sp) {
    if (!sp) return;
    if (sp->window) { SvWindow *w = sp->window; sp->window = NULL; window_dispose(sp, w); }
    if (sp->inv_window) {
        SvWindow *w = sp->inv_window;
        sp->inv_window = NULL;
        if (sp->p) craft_return_grid(&w->craft, sp->p);
        win_free_backing(w);
        free(w);
    }
    ender_box_free(sp);
}

void sv_window_send_all(ServerPlayer *sp) {
    if (!sp || !sp->p) return;
    SvWindow *w = win_of(sp);
    if (w) send_all_contents(sp, w);
}

/* EntityPlayerMP.onUpdate: detectAndSendChanges, then canInteractWith (sv_tick_world, after the entities) */
void sv_window_tick(ServerPlayer *sp) {
    if (!sp || !sp->p || !sp->c) return;
    SvWindow *w = win_of(sp);
    if (!w) return;
    World *world = sp->p->e.world;
    tile_reload(w, world);
    forge_reload(w, 1);
    detect_and_send_changes(sp, w, 0);
    if (sp->window && (!entity_window_alive(sp->window, world) || !can_interact_with(sp, sp->window)))
        sv_window_close(sp, 1);
}

/* ================================================================== CPacketClickWindow */
void sv_window_click(ServerPlayer *sp, PRead *r) {
    int window = pr_i8(r);                   /* CPacketClickWindow: readByte, readShort, readByte (signed, as slotClick */
    int slot = pr_i16(r);                    /* gets them), readShort, readEnumValue(ClickType), readItemStack */
    int button = pr_i8(r);
    int action = pr_i16(r);
    int mode = pr_varint(r);
    ItemStack claimed = pr_slot(r);
    if (r->err) { stack_free(&claimed); return; }
    sv_mark_active(sp);
    SvWindow *w = win_of(sp);
    if (!w || w->window_id != window || !w->can_craft) { stack_free(&claimed); return; }
    World *world = sp->p->e.world;
    if (w->spectator || sp->p->game_type == 3) {
        /* the spectator branch of processClickWindow: nothing changes, the window is re-sent */
        send_all_contents(sp, w);
        stack_free(&claimed);
        return;
    }
    if (!entity_window_alive(w, world)) { stack_free(&claimed); sv_window_close(sp, 1); return; }
    tile_reload(w, world);
    forge_reload(w, 0);
    ItemStack got;
    int own_click = 0;
    if (w->kind == GUI_FORGE && w->fh->click && w->fh->click(w->forge_handle, slot, button, mode, &sp->p->cursor, &got)) {
        /* NetHandlerPlayServer.processClickWindow: openContainer.slotClick - the mod's own, which overrides it */
        forge_reload(w, 0);
        own_click = 1;
    } else {
        got = container_slot_click(&w->c, slot, button, mode);
        if (w->c.dirty) {
            tile_store(w, world);
            forge_store(w);
            /* [luaent] IInventory.markDirty of a Lua mod's inventory: its on_change, its comparators */
            if (w->kind == GUI_MOD_INV && w->mod_c.changed) w->mod_c.changed(w->mod_c.inv, &sp->p->e);
            w->c.dirty = 0;
        }
    }
    if (stacks_equal(&claimed, &got) && own_click) {
        /* vanilla's client predicts with the mod's own slotClick too; the engine's client predicts with the port, so
         * after the mod's click the window and the cursor go to the client whole, whatever it predicted (a ghost
         * slot, a recipe slot) */
        send_confirm(sp, window, action, 1);
        send_all_contents(sp, w);
    } else if (stacks_equal(&claimed, &got)) {
        send_confirm(sp, window, action, 1);
        sp->changing_quantity_only = 1;
        detect_and_send_changes(sp, w, 1);
        sp->changing_quantity_only = 0;
    } else {
        sp->pending_tx_window = window;
        sp->pending_tx = action;
        sp->pending_tx_valid = 1;
        send_confirm(sp, window, action, 0);
        w->can_craft = 0;
        send_all_contents(sp, w);
    }
    stack_free(&claimed);
    stack_free(&got);
}

void sv_window_confirm(ServerPlayer *sp, int window, int action, int accepted) {
    (void)accepted;
    SvWindow *w = win_of(sp);
    if (!w || !sp->pending_tx_valid) return;
    if (sp->pending_tx_window != w->window_id || action != sp->pending_tx || window != w->window_id) return;
    if (w->can_craft || sp->p->game_type == 3) return;
    w->can_craft = 1;
    sp->pending_tx_valid = 0;
}

/* ================================================================== the rest of the window packets */
/* CPacketEnchantItem -> Container.enchantItem, which for ContainerEnchantment is the offer the player clicked */
void sv_window_enchant(ServerPlayer *sp, int window, int button) {
    SvWindow *w = sp ? sp->window : NULL;
    /* [luagui] a Lua container's enchantItem: NetHandlerPlayServer.processEnchantItem asks the open container, if it
     * is the window named, can craft and the player is no spectator, then detectAndSendChanges */
    if (w && w->kind == GUI_FORGE && w->fh->button && w->window_id == window && sp->p) {
        if (!w->can_craft || w->spectator || sp->p->game_type == 3) return;
        forge_reload(w, 0);
        w->fh->button(w->forge_handle, button);
        forge_reload(w, 0);                  /* what the button changed */
        detect_and_send_changes(sp, w, 0);
        return;
    }
    if (!w || w->kind != GUI_ENCHANTING_TABLE || w->window_id != window) return;
    if (button < 0 || button > 2 || !sp->p) return;
    if (w->spectator || !can_interact_with(sp, w)) return;
    World *world = sp->p->e.world;
    ench_table_enchant(&w->ench, world, w->pos[0][0], w->pos[0][1], w->pos[0][2], sp->p,
                       &w->items[0], &w->items[1], button);
    ench_fields(w);
    w->c.dirty = 0;
    detect_and_send_changes(sp, w, 0);
}

/* MC|TrSel -> ContainerMerchant.setCurrentRecipeIndex */
void sv_window_trade_select(ServerPlayer *sp, int index) {
    SvWindow *w = sp ? sp->window : NULL;
    if (!w || w->kind != GUI_ENTITY_MERCHANT || !sp->p) return;
    w->merchant_index = index;
    sv_merchant_reset(w, sp->p->e.world);
    w->c.dirty = 0;
    detect_and_send_changes(sp, w, 0);
}

/* MC|Beacon: one payment is taken and the two effects are written into TileEntityBeacon */
void sv_window_beacon(ServerPlayer *sp, int primary, int secondary) {
    SvWindow *w = sp ? sp->window : NULL;
    if (!w || w->kind != GUI_BEACON || !sp->p) return;
    World *world = sp->p->e.world;
    tile_reload(w, world);
    if (stack_empty(&w->items[0])) return;
    ItemStack paid = slot_decr(&w->c, 0, 1);
    stack_free(&paid);
    tile_store(w, world);   /* [blocks] the payment slot is the tile's */
    Nbt *t = world ? tile_get_or_create(world, w->pos[0][0], w->pos[0][1], w->pos[0][2]) : NULL;
    if (t) {
        nbt_set_int(t, TAG_INT, "Primary", beacon_valid_effect(primary));
        nbt_set_int(t, TAG_INT, "Secondary", beacon_valid_effect(secondary));
        Chunk *ch = world_get_chunk_if_loaded(world, w->pos[0][0] >> 4, w->pos[0][2] >> 4);
        if (ch) ch->is_modified = 1;
    }
    tile_reload(w, world);
    w->c.dirty = 0;
    detect_and_send_changes(sp, w, 0);
}

/* MC|ItemName -> ContainerRepair.updateItemName */
void sv_window_item_name(ServerPlayer *sp, const char *name) {
    SvWindow *w = sp ? sp->window : NULL;
    if (!w || w->kind != GUI_ANVIL || !sp->p) return;
    anvil_set_item_name(&w->anvil, &w->items[2], name ? name : "");
    anvil_recompute(w, sp->p);
    w->c.dirty = 0;
    detect_and_send_changes(sp, w, 0);
}

/* CPacketPlaceRecipe -> ServerRecipePlacer: the crafting grid of the open window is filled from the player's own
 * inventory.  A recipe the player has not unlocked, or one nothing can be laid out for, is answered with
 * SPacketPlaceGhostRecipe instead, which is what draws the ghost in GuiRecipeBook. */
void sv_window_place_recipe(ServerPlayer *sp, int window, int recipe, int make_all) {
    SvWindow *w = sp ? win_of(sp) : NULL;
    if (!w || !sp->p || w->window_id != window) return;
    if (w->kind != GUI_INVENTORY && w->kind != GUI_CRAFTING_TABLE) return;
    if (sp->p->game_type == 3 || !w->can_craft) return;
    int index = sv_recipe_index_of_id(recipe);
    int placed = 0;
    if (index >= 0) placed = recipe_place_into_grid(sp->p, &w->craft, index, make_all);
    if (!placed) sv_send_place_ghost_recipe(sp, w->window_id, recipe);
    /* [items] the stacks ServerRecipePlacer moved into the matrix are onCraftMatrixChanged: the result again
     * through slotChangedCraftingGrid (doLimitedCrafting included), and sent */
    if (placed && w->c.changed) w->c.changed(&w->c, w->craft.first_grid_slot);
    w->c.dirty = 0;
    w->last_known = 0;                        /* the inventory moved under every slot: re-send the window */
    detect_and_send_changes(sp, w, 0);
}

int sv_window_id(ServerPlayer *sp) {
    SvWindow *w = sp ? win_of(sp) : NULL;
    return w ? w->window_id : 0;
}

/* NetHandlerPlayServer.processCreativeInventoryAction: applied to the inventory container, so detectAndSendChanges
 * sees it; slot -1 (any negative) is a drop, at most ten in quick succession (itemDropThreshold). */
void sv_window_creative(ServerPlayer *sp, int slot, ItemStack st) {
    Player *p = sp->p;
    if (!p || p->game_type != 1) { stack_free(&st); return; }
    /* PacketBuffer.readItemStack builds new ItemStack(Item.getItemById(id), count, damage): an id no item is
     * registered under, or a count under one, is ItemStack.EMPTY, and a negative damage is 0 */
    if (stack_empty(&st) || !item_by_id(st.id)) { stack_free(&st); st = stack_make(0, 0, 0); }
    if (st.damage < 0) st.damage = 0;
    /* a Ctrl+pick-block stack carries the client's copy of the tile entity, which lacks what the server never sent
     * (a chest's items): with an x, y and z in its BlockEntityTag, the server's own tile entity there replaces it,
     * as TileEntity.writeToNBT writes it less x, y and z */
    Nbt *bet = !stack_empty(&st) && st.tag ? nbt_get(st.tag, "BlockEntityTag") : NULL;
    if (bet && bet->type == TAG_COMPOUND && nbt_get(bet, "x") && nbt_get(bet, "y") && nbt_get(bet, "z") && p->e.world) {
        Nbt *held = tile_get(p->e.world, (int)nbt_int(bet, "x", 0), (int)nbt_int(bet, "y", 0), (int)nbt_int(bet, "z", 0));
        if (held) {
            Nbt *te = nbt_clone(held);
            nbt_remove(te, "x");
            nbt_remove(te, "y");
            nbt_remove(te, "z");
            free(te->name);
            te->name = xstrdup("BlockEntityTag");
            nbt_remove(st.tag, "BlockEntityTag");                /* ItemStack.setTagInfo */
            nbt_add(st.tag, te);
        }
    }
    int valid = stack_empty(&st) || st.count <= 64;
    if (slot >= 1 && slot <= 45 && valid) {
        SvWindow *w = sp->inv_window;
        if (w && slot < w->c.count) {
            slot_put(&w->c, slot, st);
            w->c.dirty = 0;
            w->can_craft = 1;
            return;
        }
        /* before sv_window_init (never in practice): straight into the inventory */
        ItemStack *dst = NULL;
        if (slot >= 5 && slot <= 8) dst = &p->armor[8 - slot];
        else if (slot >= 9 && slot <= 35) dst = &p->main[slot];
        else if (slot >= 36 && slot <= 44) dst = &p->main[slot - 36];
        else if (slot == 45) dst = &p->offhand;
        if (dst) { stack_free(dst); *dst = st; return; }
        stack_free(&st);
        return;
    }
    if (slot < 0 && valid && sp->item_drop_threshold < 200) {
        sp->item_drop_threshold += 20;
        Entity *it = player_toss_stack_entity(p, st, 1);
        if (it) it->age = 4800;                 /* EntityItem.setAgeToCreativeDespawnTime */
        return;
    }
    stack_free(&st);
}

/* ================================================================== a Forge mod's Container
 * FMLNetworkHandler.openGui on the server: the window takes the Container's slots (layout, see SvWindow), the
 * client is told with FML's OpenGui message rather than SPacketOpenWindow - channel "FML", discriminator 1, then
 * the window id, the mod id, the mod's gui id and the position, as FMLMessage.OpenGui writes them - and the
 * contents follow as SPacketWindowItems, as Forge's server sends them. The window id, or -1. */
/* window_id < 0: FML's openGui, announced with FML's OpenGui message; otherwise a Container the mod opened itself
 * (EntityPlayerMP.getNextWindowId, then its own packet to the client) under the id it already has */
static int open_forge(ServerPlayer *sp, const SvForgeWindowHooks *hooks, int handle, const char *mod, int gui_id,
                      int x, int y, int z, const int *layout, int n, int window_id) {
    if (!sp || !sp->p || n <= 0 || n > MAX_SLOTS) return -1;
    SvWindow *w = window_open(sp, GUI_FORGE, "forge:gui", "");
    w->fh = hooks;
    if (window_id > 0) {
        w->window_id = window_id;
        sp->window_counter = window_id;
    }
    w->forge_handle = handle;
    w->forge_slots = n;
    for (int i = 0; i < n; i++) {
        w->forge_layout[i] = layout[i];
        if (layout[i] >= w->forge_own) w->forge_own = layout[i] + 1;
    }
    forge_reload(w, 0);
    build_container(w, sp->p);
    if (window_id > 0) {
        sp->window = w;
        send_all_contents(sp, w);
        if (sp->p) mods_event_container(&sp->p->e, w->window_id, 1);   /* PlayerContainerEvent.Open */
        return w->window_id;
    }
    Buf b = {0}, payload = {0};
    pw_u8(&payload, 1);
    pw_i32(&payload, w->window_id);
    pw_string(&payload, mod);
    pw_i32(&payload, gui_id);
    pw_i32(&payload, x);
    pw_i32(&payload, y);
    pw_i32(&payload, z);
    pw_string(&b, "FML");
    pw_bytes(&b, payload.data, payload.len);
    buf_free(&payload);
    sv_pkt(sp, SP_CUSTOM_PAYLOAD, &b);
    sp->window = w;
    send_all_contents(sp, w);
    if (sp->p) mods_event_container(&sp->p->e, w->window_id, 1);       /* FML's openGui: PlayerContainerEvent.Open */
    return w->window_id;
}

int sv_window_open_forge(ServerPlayer *sp, int handle, const char *mod, int gui_id, int x, int y, int z,
                         const int *layout, int n) {
    return open_forge(sp, &g_sv_forge_window_hooks, handle, mod, gui_id, x, y, z, layout, n, -1);
}

int sv_window_open_forge_hooks(ServerPlayer *sp, const SvForgeWindowHooks *hooks, int handle, const char *mod, int gui_id,
                               int x, int y, int z, const int *layout, int n) {
    return open_forge(sp, hooks ? hooks : &g_sv_forge_window_hooks, handle, mod, gui_id, x, y, z, layout, n, -1);
}

int sv_window_attach_forge(ServerPlayer *sp, int handle, int window_id, const int *layout, int n) {
    return open_forge(sp, &g_sv_forge_window_hooks, handle, "", 0, 0, 0, 0, layout, n,
                      window_id <= 0 ? next_window_id(sp) : window_id);
}

/* EntityPlayerMP.getNextWindowId */
int sv_window_next_id(ServerPlayer *sp) { return sp ? next_window_id(sp) : 1; }

/* [luaent] EntityPlayerMP.displayGUIChest(IInventory) for a Lua mod's inventory: SPacketOpenWindow with the window type
 * the inventory's GUI is ("minecraft:container" for a chest's rows, "minecraft:hopper", "minecraft:dispenser"), its
 * title, its slots over the mod's own array, then the player's. pos (x, y, z) is where it is, for isUsableByPlayer's
 * distance; NULL for one that is nowhere (a screen's shared storage). Returns the window id, 0 when not opened. */
int sv_window_open_mod(ServerPlayer *sp, ItemStack *items, int n, const char *type_id, const char *title_json,
                       const int *pos, const SvModContainer *mc) {
    Player *p = sp ? sp->p : NULL;
    if (!p || !items || n <= 0 || n > 54) return 0;
    SvWindow *w = window_open(sp, GUI_MOD_INV, type_id, "");
    w->entity_items = items;
    w->container_slots = n;
    w->spectator = p->game_type == 3;
    snprintf(w->title_json, sizeof w->title_json, "%s", title_json && title_json[0] ? title_json : "{\"text\":\"\"}");
    if (pos) { w->tiles = 1; w->pos[0][0] = pos[0]; w->pos[0][1] = pos[1]; w->pos[0][2] = pos[2]; }
    if (mc) w->mod_c = *mc;
    window_finish(sp, w);
    return w->window_id;
}

/* Container.sendWindowProperty, for a mod's container */
void sv_window_property(ServerPlayer *sp, int window_id, int prop, int value) {
    Buf b = {0};
    if (!sp) return;
    pw_u8(&b, window_id);
    pw_i16(&b, prop);
    pw_i16(&b, value);
    sv_pkt(sp, SP_WINDOW_PROPERTY, &b);
}
