/* item.h - items and item stacks (net.minecraft.item). */
#ifndef SC_ITEM_H
#define SC_ITEM_H

#include "block.h"
#include "util.h"

struct ItemStack {
    int id;        /* item id (blocks share ids 0..255), 0 with count 0 = empty */
    int count;
    int damage;
    Nbt *tag;
    /* ItemStack.animationsToGo: hotbar "pop" ticks (set to 5 when items enter an inventory slot, drawn by
     * GuiIngame.renderHotbarItem). Client-only state: never written to NBT and ignored by stack comparisons. */
    int animations_to_go;
};

static inline int stack_empty(const ItemStack *s) { return !s || s->id == 0 || s->count <= 0; }
/* ItemStack.updateAnimation's counter part (InventoryPlayer.decrementAnimations calls it for every slot each tick) */
static inline void stack_tick_animation(ItemStack *s) { if (!stack_empty(s) && s->animations_to_go > 0) s->animations_to_go--; }

typedef enum { ITEM_GENERIC, ITEM_BLOCK, ITEM_TOOL, ITEM_FOOD, ITEM_ARMOR, ITEM_OTHER } ItemKind;

typedef struct Item Item;
typedef struct ItemClass {
    /* returns 1 = SUCCESS, 0 = PASS, -1 = FAIL (EnumActionResult) */
    int   (*on_item_use)(const Item *it, Entity *player, World *w, int x, int y, int z, int hand, Facing face,
                         float hx, float hy, float hz);
    int   (*on_item_right_click)(const Item *it, World *w, Entity *player, int hand);
    float (*destroy_speed)(const Item *it, const ItemStack *st, BState s);
    int   (*can_harvest)(const Item *it, BState s);
    int   (*item_stack_limit)(const Item *it, const ItemStack *st);
    int   (*has_subtypes)(const Item *it);
    int   (*metadata)(const Item *it, int damage);   /* ItemBlock.getMetadata */
} ItemClass;

struct Item {
    int id;
    const char *name;             /* registry name, e.g. "iron_pickaxe" */
    const char *translation_key;  /* e.g. "item.pickaxeIron" or "tile.stone" */
    const ItemClass *cls;
    ItemKind kind;
    int max_stack;
    int max_damage;
    int has_subtypes;
    const Block *block;           /* for ItemBlock */
    int tool_level;               /* tool material harvest level */
    float efficiency;
    float attack_damage;
    int food_amount; float saturation;
    int armor_slot, armor_amount;
    int mod_handle;               /* > 0: a mod front end's item (a Forge Item), which answers g_item_mod_hooks */
};

/* A mod front end's items - a Forge mod's Java Item - answer for themselves what vanilla asks the Item object: the
 * name and tooltip of a stack, its durability bar, how fast it mines a block and whether it harvests it, its stack
 * limit, its use before the block's (Forge's onItemUseFirst). Each returns 0 when it has no answer, and the
 * engine's own is used. Asked only for an item with mod_handle > 0; NULL when no front end is installed. */
typedef struct ItemModHooks {
    int (*name)(const ItemStack *s, char *out, int len);
    int (*info)(const ItemStack *s, int advanced, char lines[][128], int max, int *count);
    int (*bar)(const ItemStack *s, int *show, float *health, uint32_t *rgb);
    int (*destroy_speed)(const ItemStack *s, BState state, float *out);
    int (*can_harvest)(const ItemStack *s, BState state, int *out);
    int (*stack_limit)(const ItemStack *s, int *out);
    /* 1: the use happened (EnumActionResult.SUCCESS), the block is not activated; 0: go on as vanilla does */
    int (*use_first)(const Item *it, Entity *player, World *w, int x, int y, int z, int hand, int face, float hx, float hy, float hz);
    /* the item's use while the use key is held (Item.getItemUseAction: 0 none 1 eat 2 drink 3 block 4 bow, and
     * getMaxItemUseDuration): 1 when it answered */
    int (*use_info)(const ItemStack *s, int *action, int *duration);
    /* the local player's use of it: op 1 a tick of it (onUsingTick), 2 let go (onPlayerStoppedUsing), 3 done
     * (onItemUseFinish); count the use ticks left */
    void (*use_event)(Entity *player, int hand, int op, int count);
} ItemModHooks;
extern const ItemModHooks *g_item_mod_hooks;
/* Forge's FillBucketEvent, from a bucket's use (ItemBucket.onItemRightClick): 0 no answer (vanilla's bucket goes on),
 * 1 cancelled (the use fails), 2 allowed with *filled the bucket to hold (the handler emptied the block). NULL
 * without the Forge layer. */
extern int (*g_forge_bucket_hook)(struct World *w, struct Entity *player, int hand, const ItemStack *held, int hit_type,
                                  int x, int y, int z, int face, double hx, double hy, double hz, ItemStack *filled);
/* mods.c: a Forge item's handle and the numbers Java gave it */
void item_set_mod(int id, int handle, int max_damage, int has_subtypes);

void item_init(void);
/* mods.c: registers one mod item or one mod ItemBlock, from MOD_ITEM_ID_FIRST upwards. Returns the id or -1. */
int  item_register_mod(const char *full_name, const char *translation_key, int block_id, int max_stack, int has_use);
const Item *item_by_id(int id);                   /* NULL if unregistered */
const Item *item_by_name(const char *name);
const Item *item_from_block(const Block *b);
const Block *block_from_item(const Item *it);
ItemStack stack_make(int id, int count, int damage);
ItemStack stack_copy(const ItemStack *s);
void stack_free(ItemStack *s);
int  stack_max_size(const ItemStack *s);
int  stack_can_merge(const ItemStack *a, const ItemStack *b);
float stack_destroy_speed(const ItemStack *s, BState state);
int  stack_can_harvest(const ItemStack *s, BState state);
/* ItemStack.onItemUse : block placement or item use against a block */
int  stack_use_on_block(ItemStack *s, Entity *player, World *w, int x, int y, int z, int hand, Facing face, float hx, float hy, float hz);
/* Item.getItemStackDisplayName incl. the potion / tipped arrow / banner / shield / player skull / spawn egg / written
 * book overrides (translated; display.Name custom names are not applied here) */
char *item_display_name(const ItemStack *s, char *out, int len);
/* Item.addInformation for records, fireworks, firework stars, banners/shields and potions/tipped arrows: up to max
 * translated lines (formatting codes included, 128 bytes each); returns the count. */
int item_add_information(const ItemStack *s, int advanced, char lines[][128], int max);
/* Item.getRarity(stack).color as the formatting code character ('f', 'e', 'b', 'd') for the tooltip's first line */
int item_rarity_code(const ItemStack *s);
/* ItemStack.getAttributeModifiers(slot) (slot = EQ_MAINHAND .. EQ_HEAD): the "AttributeModifiers" NBT list, else the
 * item's defaults (is_default: Item.ATTACK_DAMAGE_MODIFIER / ATTACK_SPEED_MODIFIER / ItemArmor.ARMOR_MODIFIERS). */
typedef struct { char attr[64]; int64_t most, least; double amount; int op, is_default; } ItemAttrMod;
int  stack_attribute_modifiers(const ItemStack *s, int slot, ItemAttrMod *out, int max);
const char *equipment_slot_name(int slot);                           /* EntityEquipmentSlot.getName */
Nbt *stack_to_nbt(const ItemStack *s, const char *name);
ItemStack stack_from_nbt(const Nbt *c);

#endif
