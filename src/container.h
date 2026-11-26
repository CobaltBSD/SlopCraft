/* container.h - net.minecraft.inventory: Container, Slot, ContainerPlayer's crafting grid and every vanilla
 * container's transferStackInSlot and slot rules. Implemented in container.c.
 *
 * One implementation serves both sides of the connection, as vanilla's one set of classes does: server_window.c
 * builds the server's containers on it (the authoritative clicks), and net_gui.c builds the client's copy of each
 * window on it, which predicts every click the way PlayerControllerMP.windowClick does. Nothing here draws: the
 * GuiContainer half (ContainerScreen, cs_*) is gui_container.h / gui_inventory.c. */
#ifndef SC_CONTAINER_H
#define SC_CONTAINER_H

#include "game.h"
#include "crafting.h"

/* GuiKind: what a block hands g_client_hooks.open_container (blocks_containers.c), and the editors, which are not
 * containers: 30 BlockCommandBlock, 31 BlockStructure, 104 EntityMinecartCommandBlock (x = entity id). The entity
 * containers are entity.h's GUI_ENTITY_* (100..). */
enum {
    GUI_CHEST, GUI_ENDER_CHEST, GUI_CRAFTING_TABLE, GUI_FURNACE, GUI_ENCHANTING_TABLE, GUI_BREWING_STAND, GUI_BEACON,
    GUI_HOPPER, GUI_DISPENSER, GUI_SHULKER_BOX, GUI_ANVIL
};
enum { GUI_COMMAND_BLOCK = 30, GUI_STRUCTURE_BLOCK = 31, GUI_ENTITY_MINECART_COMMAND_BLOCK = 104 };

/* ClickType */
enum { CT_PICKUP, CT_QUICK_MOVE, CT_SWAP, CT_CLONE, CT_THROW, CT_QUICK_CRAFT, CT_PICKUP_ALL };

/* slot behaviour kinds (Slot subclasses) */
enum {
    SK_NORMAL, SK_ARMOR, SK_OFFHAND, SK_CRAFT_RESULT, SK_FURNACE_OUT, SK_FURNACE_FUEL, SK_POTION, SK_BREW_INGREDIENT,
    SK_BREW_FUEL, SK_SHULKER, SK_LOCKED, SK_BEACON_PAYMENT, SK_ENCHANT_ITEM, SK_ENCHANT_LAPIS, SK_OUTPUT,
    SK_CUSTOM   /* isItemValid / getSlotStackLimit delegated to Container.custom_valid / custom_limit */
};

/* inventory identities (Slot.inventory) */
enum { INV_PLAYER = 1, INV_CRAFT_MATRIX, INV_CRAFT_RESULT, INV_TILE, INV_TILE2, INV_CREATIVE, INV_DESTROY, INV_OTHER };

#define MAX_SLOTS 100

typedef struct CSlot {
    ItemStack *st;
    int x, y;
    int kind, inv, index;
    int armor_type;     /* SK_ARMOR: EntityEquipmentSlot index 0 feet .. 3 head */
} CSlot;

typedef struct Container Container;
struct Container {
    CSlot slots[MAX_SLOTS];
    int count;
    int drag_mode, drag_event;
    int drag_slots[MAX_SLOTS], drag_count;
    Game *g;
    /* Container.slotClick's EntityPlayer: whose cursor stack, hotbar and capabilities the click uses. NULL (every
     * client container) means g->player, the local one; server_window.c sets it to the player it serves. */
    Player *player;
    ItemStack (*transfer)(Container *c, int index);            /* transferStackInSlot, returns a copy (caller frees) */
    void (*changed)(Container *c, int index);                   /* inventory markDirty / onCraftMatrixChanged */
    void (*on_take)(Container *c, int index, ItemStack *taken); /* Slot.onTake extra behaviour */
    int  (*can_merge_slot)(Container *c, int index);
    int  (*can_drag_into)(Container *c, int index);
    int  (*custom_valid)(Container *c, int index, const ItemStack *st);   /* SK_CUSTOM slots; NULL = any item */
    int  (*custom_limit)(Container *c, int index);                        /* SK_CUSTOM slots; NULL = 64 */
    int  (*custom_can_take)(Container *c, int index);                     /* extra Slot.canTakeStack check; NULL = yes */
    void *owner;
    int dirty;                                                  /* set whenever any slot changed */
    int removed;                                                /* items removed from output slots (SlotFurnaceOutput.removeCount) */
};

/* ---- stack helpers ---- */
void      st_normalize(ItemStack *s);                 /* frees and zeroes an empty stack */
ItemStack st_split(ItemStack *s, int n);              /* ItemStack.splitStack */
int       st_item_equal(const ItemStack *a, const ItemStack *b);  /* isItemEqual (id + damage) */
int       st_equal(const ItemStack *a, const ItemStack *b);       /* ItemStack.areItemStacksEqual (count and tag too) */
void      st_set(ItemStack *dst, ItemStack src);      /* frees dst, takes ownership of src */

/* ---- player helpers ---- */
void player_toss_stack(Player *p, ItemStack st, int trace_item);   /* EntityPlayer.dropItem(stack, false, trace) */
Entity *player_toss_stack_entity(Player *p, ItemStack st, int trace_item);  /* the same, returning the EntityItem (NULL on the client) */
void player_place_back(Player *p, ItemStack st);                   /* InventoryPlayer.placeItemBackInInventory */
int  equipment_slot_for(const ItemStack *st);                      /* EntityLiving.getSlotForItemStack: 0 feet..3 head, 4 offhand, -1 main */

/* ---- Container ---- */
void container_init(Container *c, Game *g);
int  container_add(Container *c, ItemStack *st, int inv, int index, int x, int y, int kind);
void container_add_player_inventory(Container *c, Player *p, int x0, int y0);   /* 27 main + 9 hotbar (hotbar at y0 + 58) */
int  container_own_slots(const Container *c);   /* the slots before the player's: IInventory.getSizeInventory */
ItemStack container_slot_click(Container *c, int slot, int button, int type);    /* returns a copy (caller frees) */
int  container_merge(Container *c, ItemStack *st, int start, int end, int reverse);
int  container_can_add_to_slot(Container *c, int slot, const ItemStack *st, int ignore_count);
int  container_can_merge_slot(Container *c, int slot);   /* canMergeSlot: the double-click may collect from it */
int  container_can_drag_into(Container *c, int slot);    /* canDragIntoSlot */
void container_compute_stack_size(int drag_count, int mode, ItemStack *st, int existing);
int  slot_is_valid(Container *c, int i, const ItemStack *st);
int  slot_item_limit(Container *c, int i, const ItemStack *st);
int  slot_can_take(Container *c, int i);
void slot_put(Container *c, int i, ItemStack st);
ItemStack slot_decr(Container *c, int i, int n);

/* ---- crafting grids (InventoryCrafting + InventoryCraftResult + SlotCrafting) ---- */
typedef struct CraftState {
    ItemStack grid[9];
    int w, h;
    ItemStack result;
    int first_grid_slot;   /* container slot index of grid[0] */
} CraftState;
void craft_recompute(CraftState *cs);
void craft_on_take(Container *c, CraftState *cs);                 /* SlotCrafting.onTake: consume grid, keep remaining items */
/* its use of the grid alone, for a grid of w x h stacks in a row (the client's crafting table window, whose result is
 * the server's to send) */
void craft_take_grid(Container *c, ItemStack *grid, int w, int h);
void craft_return_grid(CraftState *cs, Player *p);                /* Container.clearContainer */
int  craft_can_merge(Container *c, int i);   /* canMergeSlot: the double-click never collects from the result */
/* ContainerPlayer: result, 2x2 grid, armour, 36 inventory slots, off hand */
void build_player_container(Container *c, Player *p, CraftState *craft);
/* ServerRecipeBookHelper (gui_recipebook.c): a recipe clicked in the book laid out in the crafting grid (as many as
 * the inventory allows when `all`); 1 laid out, 0 not at hand (the grid emptied: send the ghost recipe), -1 nothing
 * done */
int  recipe_place_into_grid(Player *p, CraftState *cst, int recipe, int all);

/* ---- transferStackInSlot of each vanilla container (the slot layouts are vanilla's; the result is a copy the
 * caller frees). The slots before the player's inventory are the container's own. ---- */
/* "own slots [0, own) then the player's inventory" (ContainerChest's rule); check_count: ContainerDispenser's */
ItemStack transfer_tile_then_player(Container *c, int index, int own, int check_count);
ItemStack transfer_chest(Container *c, int n);       /* ContainerChest / ContainerHopper / ContainerShulkerBox */
ItemStack transfer_dispenser(Container *c, int n);   /* ContainerDispenser */
ItemStack transfer_player_inventory(Container *c, int n);   /* ContainerPlayer */
ItemStack transfer_workbench(Container *c, int n);   /* ContainerWorkbench */
ItemStack transfer_furnace(Container *c, int n);     /* ContainerFurnace (on_take of slot 2: SlotFurnaceOutput) */
ItemStack transfer_brewing(Container *c, int n);     /* ContainerBrewingStand */
ItemStack transfer_enchant(Container *c, int n);     /* ContainerEnchantment */
ItemStack transfer_anvil(Container *c, int n);       /* ContainerRepair */
ItemStack transfer_beacon(Container *c, int n);      /* ContainerBeacon */
ItemStack transfer_merchant(Container *c, int n);    /* ContainerMerchant */
ItemStack transfer_horse(Container *c, int n);       /* ContainerHorseInventory */

/* ContainerBrewingStand.Potion.onTake: the BREWED_POTION trigger (the server's container only) */
void brewing_potion_taken(Container *c, int index, ItemStack *taken);

/* ---- ContainerHorseInventory's slots, with the flags of AbstractHorse.getHorseInventory (mobs_passive2.c
 * horse_inventory) ---- */
enum { HF_SADDLE = 1, HF_ARMOR = 2, HF_LLAMA = 4 };
int horse_slot_valid(int flags, Container *c, int i, const ItemStack *st);   /* the saddle and armour slots' isItemValid */
int horse_slot_limit(Container *c, int i);                                    /* the armour slot holds one */

/* ---- InventoryMerchant / SlotMerchantResult ---- */
/* MerchantRecipeList.areItemStacksExactlyEqual(input, recipe) */
int merchant_stacks_exactly_equal(const ItemStack *in, const ItemStack *recipe);
/* MerchantRecipeList.canRecipeBeUsed's test of one recipe (buy1, buy2) against the payment slots */
int merchant_recipe_fits(const ItemStack *buy1, const ItemStack *buy2, const ItemStack *a, const ItemStack *b);
/* MerchantRecipeList.canRecipeBeUsed: the recipe at n only, or (n == 0 / out of range) the first that fits; -1 none */
int merchant_can_recipe_be_used(MerchantRecipe *list, int count, const ItemStack *a, const ItemStack *b, int n);
/* SlotMerchantResult.doTrade: pays the recipe (buy1, buy2) out of the two payment slots; 0 when they do not cover it */
int merchant_do_trade(const ItemStack *buy1, const ItemStack *buy2, ItemStack *a, ItemStack *b);

/* ---- InventoryEnderChest. One global set of 27 slots, which player.c persists (EntityPlayer "EnderItems") and
 * server_window.c swaps per served player (sv_window_ender_bind). ---- */
ItemStack *gui_ender_items(void);                 /* the 27 slots */
void gui_ender_items_load(const Nbt *player_tag); /* from player_load(p, tag) */
void gui_ender_items_save(Nbt *player_tag);       /* from player_save(p, name), on the compound it returns */

#endif
