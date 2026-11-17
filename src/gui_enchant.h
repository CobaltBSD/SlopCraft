/* gui_enchant.h - enchanting, anvil and beacon: the 1.12.2 Enchantment registry, EnchantmentHelper,
 * ContainerEnchantment / ContainerRepair / ContainerBeacon logic and GuiEnchantment / GuiRepair / GuiBeacon screens.
 * Implemented in gui_enchant.c. The logic functions are GUI independent (used by tests/test_tiles.c). */
#ifndef SC_GUI_ENCHANT_H
#define SC_GUI_ENCHANT_H

#include "gui.h"
#include "player.h"

/* ---- Enchantment registry (ids as in Enchantment.registerEnchantments) ---- */
enum {
    ENCH_PROTECTION = 0, ENCH_FIRE_PROTECTION = 1, ENCH_FEATHER_FALLING = 2, ENCH_BLAST_PROTECTION = 3,
    ENCH_PROJECTILE_PROTECTION = 4, ENCH_RESPIRATION = 5, ENCH_AQUA_AFFINITY = 6, ENCH_THORNS = 7,
    ENCH_DEPTH_STRIDER = 8, ENCH_FROST_WALKER = 9, ENCH_BINDING_CURSE = 10, ENCH_SHARPNESS = 16, ENCH_SMITE = 17,
    ENCH_BANE_OF_ARTHROPODS = 18, ENCH_KNOCKBACK = 19, ENCH_FIRE_ASPECT = 20, ENCH_LOOTING = 21, ENCH_SWEEPING = 22,
    ENCH_EFFICIENCY = 32, ENCH_SILK_TOUCH = 33, ENCH_UNBREAKING = 34, ENCH_FORTUNE = 35, ENCH_POWER = 48,
    ENCH_PUNCH = 49, ENCH_FLAME = 50, ENCH_INFINITY = 51, ENCH_LUCK_OF_THE_SEA = 61, ENCH_LURE = 62,
    ENCH_MENDING = 70, ENCH_VANISHING_CURSE = 71
};

typedef struct { int id, level; } EnchData;          /* EnchantmentData */

int  ench_exists(int id);                            /* vanilla's or a mod's (mods_reg.h) */
int  ench_vanilla_exists(int id);
int  ench_count(void);                               /* registry size (30, and the mods') */
int  ench_id_at(int index);                          /* registry order: by id, a mod's among vanilla's */
const char *ench_registry_name(int id);              /* "sharpness"; a mod's in full, "coppermagic:conductive" */
int  ench_lookup(const char *name);                  /* "sharpness", "minecraft:sharpness", "mod:name"; -1 */
int  ench_min_level(int id);                         /* getMinLevel: 1 but for a mod's */
int  ench_max_level(int id);
int  ench_min_enchantability(int id, int level);
int  ench_max_enchantability(int id, int level);
int  ench_rarity_weight(int id);                     /* 10 / 5 / 2 / 1 */
int  ench_is_treasure(int id);
int  ench_type_can_enchant(int id, int item_id);     /* enchantment.type.canEnchantItem */
int  ench_type_class_can(int type, int item_id);     /* EnumEnchantmentType (ET_* order) .canEnchantItem */
int  ench_type_by_name(const char *name);            /* "all", "armor", "armor_feet" .. "wearable"; -1 */
int  ench_can_apply(int id, const ItemStack *st);    /* Enchantment.canApply */
int  ench_compatible(int a, int b);                  /* Enchantment.isCompatibleWith */
/* Enchantment.getTranslatedName ("Sharpness V", curses prefixed with a red formatting code) */
void ench_translated_name(int id, int level, char *out, int len);

/* ---- EnchantmentHelper ---- */
int  ench_item_enchantability(int item_id);          /* Item.getItemEnchantability */
int  ench_stack_is_enchantable(const ItemStack *st); /* ItemStack.isItemEnchantable */
int  ench_calc_stack_enchantability(JRandom *r, int slot, int power, const ItemStack *st);
int  ench_get_datas(int level, const ItemStack *st, int allow_treasure, EnchData *out, int max);
int  ench_build_list(JRandom *r, const ItemStack *st, int level, int allow_treasure, EnchData *out, int max);
/* addRandomEnchantment: books become enchanted books; takes ownership of st and returns the result */
ItemStack ench_add_random(JRandom *r, ItemStack st, int level, int allow_treasure);
/* getEnchantments (StoredEnchantments for enchanted books) -> count written */
int  ench_get_enchantments(const ItemStack *st, EnchData *out, int max);
void ench_add_to_stack(ItemStack *st, int id, int level);          /* ItemStack.addEnchantment ("ench") */
void ench_add_to_book(ItemStack *st, int id, int level);           /* ItemEnchantedBook.addEnchantment */

/* EntityPlayer.xpSeed: not part of Player / player.c, so kept here per player (initialised from the level.dat player
 * compound "XpSeed" when present, else a random int); it is not written back to saves by player.c. */
int  player_xp_seed(Player *p);
void player_set_xp_seed(Player *p, int seed);

/* EntityPlayer.addExperienceLevel with a negative amount (onEnchant / ContainerRepair's output slot) */
void player_remove_levels(Player *p, int n);

/* ---- GuiBeacon's buttons (the tile's fields: levels, primary, secondary potion ids), drawn and clicked the same way
 * for a local tile and for a server window (net_gui.c) ---- */
enum { BEACON_BTN_CONFIRM, BEACON_BTN_CANCEL, BEACON_BTN_POWER };
/* [forgegui3] each a GuiButton of the screen's buttonList, as vanilla's are (ConfirmButton -1, CancelButton -2, the
 * PowerButtons 100 on, at the screen's guiLeft / guiTop): the mods see, move, hide and remove them (game.h
 * screen_button_ref / screen_button_add) */
typedef struct { Button b; int kind, effect, tier, selected, u, v; } BeaconButton;
typedef struct {
    int levels, primary, secondary;   /* TileEntityBeacon fields 0, 1, 2 (-1 levels: not known yet) */
    BeaconButton btn[12];
    int nbtn, built;                  /* !buttonsNotDrawn */
    int left, top;                    /* guiLeft, guiTop as initGui had them */
} BeaconView;
struct ContainerScreen;
void beacon_view_init(BeaconView *v, int left, int top);                   /* initGui: confirm and cancel */
void beacon_view_tick(BeaconView *v, int has_payment);                     /* updateScreen: the powers, once */
void beacon_view_draw_bg(const BeaconView *v, struct ContainerScreen *cs, int mx, int my);
void beacon_view_draw_fg(const BeaconView *v, struct ContainerScreen *cs, Game *g, int mx, int my);
/* GuiScreen.mouseClicked's loop for a left click (ActionPerformedEvent, the mods' buttons after the beacon's) and
 * actionPerformed with each button it leaves ([forgegui4] every one the press is on): BEACON_BTN_CONFIRM / _CANCEL (by
 * id, -1 / -2), BEACON_BTN_POWER after a power was chosen (the fields are set and the buttons rebuilt:
 * buttonList.clear(), initGui, updateScreen), each handed to acted (the screen's part of actionPerformed: closing,
 * paying) as it happens. The last of them, -1 for none. */
int  beacon_view_click(BeaconView *v, int mx, int my, int has_payment, void (*acted)(Screen *s, Game *g, int what));

/* ---- GuiEnchantment's drawing (the container's levels, clues and xp seed; the book), shared by the local table and
 * the server's window (net_gui.c) ---- */
typedef struct EnchantView {
    int levels[3], clue[3], world_clue[3], xp_seed;   /* ContainerEnchantment's client fields */
    JRandom rand;                                     /* GuiEnchantment.random (the book's page turns) */
    int ticks;
    float flip, oflip, flip_t, flip_a, open, oopen;
    ItemStack last;
} EnchantView;
void ench_view_init(EnchantView *v);
void ench_view_free(EnchantView *v);
void ench_view_tick(EnchantView *v, const ItemStack *item);                       /* tickBook */
void ench_view_draw_bg(EnchantView *v, struct ContainerScreen *cs, Game *g, int mx, int my, float partial, int lapis);
void ench_view_draw_tooltip(const EnchantView *v, struct ContainerScreen *cs, Game *g, int mx, int my, int lapis);
int  ench_view_row_at(struct ContainerScreen *cs, int mx, int my);              /* the offer under the mouse, -1 */
/* ContainerEnchantment.enchantItem's checks (all a client makes before sending the click) */
int  ench_view_can_enchant(const EnchantView *v, Player *p, const ItemStack *item, const ItemStack *lapis, int row);
struct Container;
ItemStack ench_transfer_stack(struct Container *c, int n);   /* ContainerEnchantment.transferStackInSlot */

/* ---- GuiRepair's drawing, shared by the local anvil and the server's window (net_gui.c) ---- */
void anvil_view_draw_bg(struct ContainerScreen *cs, const ItemStack *left, const ItemStack *right, const ItemStack *out);
/* the title and, for a cost above 0, "Enchantment Cost: n" / "Too Expensive!" in green or red */
void anvil_view_draw_fg(struct ContainerScreen *cs, Game *g, int max_cost, const ItemStack *out, int can_take);
void anvil_view_draw_field(TextField *t);   /* the unbordered name field in white */

/* ---- ContainerEnchantment ---- */
typedef struct EnchantTable {
    int xp_seed;
    int levels[3], clue[3], world_clue[3];
    JRandom rand;
} EnchantTable;
int  ench_bookshelf_power(World *w, int x, int y, int z);
/* onCraftMatrixChanged (server side) for the item in slot 0 */
void ench_table_update(EnchantTable *t, const ItemStack *item, int power);
/* enchantItem: slot 0..2. item / lapis are the table slots (item may be replaced by an enchanted book). Returns 1 if
 * the click was accepted. world may be NULL (no sound). */
int  ench_table_enchant(EnchantTable *t, World *w, int x, int y, int z, Player *p, ItemStack *item, ItemStack *lapis, int slot);

/* ---- ContainerRepair ---- */
typedef struct AnvilLogic {
    int maximum_cost, material_cost;
    int has_name;          /* repairedItemName != null */
    char name[128];
} AnvilLogic;
/* updateRepairOutput: returns the new output stack (caller owns) */
ItemStack anvil_update_output(AnvilLogic *a, const ItemStack *left, const ItemStack *right, int creative);
/* ContainerRepair.updateItemName's first half: record the name and apply it to the output stack the container is
 * holding right now. Both callers (GuiRepair's text field and the server's MC|ItemName handler) run
 * anvil_update_output straight afterwards, which is updateItemName's second half. */
void anvil_set_item_name(AnvilLogic *a, ItemStack *output, const char *name);


/* ---- screens (dispatched from gui_containers.c) ---- */
Screen *screen_enchanting(Game *g, int x, int y, int z);
Screen *screen_anvil(Game *g, int x, int y, int z);
Screen *screen_beacon(Game *g, int x, int y, int z);

#endif
