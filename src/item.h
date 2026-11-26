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
    /* the object's identity: EntityLivingBase.updateActiveHand compares the held stack with activeItemStack by
     * reference, so a stack that is replaced (another hotbar slot, a slot the server rewrote) stops the use while one
     * changed in place (shrunk, damaged) does not. stack_make / stack_copy give a new object a new one; moving a
     * stack between slots by assignment keeps it, as moving the reference does in vanilla. */
    unsigned uid;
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

/* ItemStack.getAttributeModifiers(slot) (slot = EQ_MAINHAND .. EQ_HEAD): the "AttributeModifiers" NBT list, else the
 * item's defaults (is_default: Item.ATTACK_DAMAGE_MODIFIER / ATTACK_SPEED_MODIFIER / ItemArmor.ARMOR_MODIFIERS). */
typedef struct { char attr[64]; int64_t most, least; double amount; int op, is_default; } ItemAttrMod;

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
    /* Where it is worn, as Forge's EntityLiving.getSlotForItemStack asks: Item.getEquipmentSlot(stack), then an
     * ItemArmor's armorType, an elytra's chest, a shield's off hand (Item.isShield); *slot is EQ_*. *flags bit 0: the
     * item is an ItemArmor (a dispenser puts it on, a mob compares it as armour), bit 1: an ISpecialArmor. 1 when it
     * answered. */
    int (*equip_slot)(const ItemStack *s, int *slot, int *flags);
    /* Item.isValidArmor(stack, armorType, entity): whether the armour slot (EQ_FEET..EQ_HEAD) of an inventory takes
     * it (SlotArmor.isItemValid). 1 when it answered. */
    int (*valid_armor)(const ItemStack *s, int slot, Entity *e, int *ok);
    /* Item.getAttributeModifiers(slot, stack), Forge's ItemStack.getAttributeModifiers with no NBT list: how many it
     * gave (out up to max), or -1 for no answer. item.c caches the answer per stack (id, damage, tag) and slot. */
    int (*attributes)(const ItemStack *s, int slot, ItemAttrMod *out, int max);
    /* ForgeHooksClient.getArmorTexture(entity, stack, default, slot, overlay ? "overlay" : null) for an armour piece
     * the engine draws with vanilla's biped armour model, as an engine texture path; *rgb the colour it is drawn in
     * (ItemArmor.getColor of a dyeable piece, -1 for none); *flags bit 0: it has an overlay layer
     * (ItemArmor.hasOverlay). 1 when it answered. */
    int (*armor_texture)(Entity *e, const ItemStack *s, int slot, int overlay, char *path, int len, int *rgb, int *flags);
    /* ISpecialArmor.ArmorProperties.applyArmor(entity, armour, source, damage) - Forge's EntityPlayer.damageEntity
     * in place of vanilla's applyArmorCalculations when a piece worn is an ISpecialArmor: the damage left, the armour
     * damaged by its own rules (and written back). 1 when it answered. */
    int (*apply_armor)(Entity *e, const char *damage_type, Entity *immediate, Entity *source, int flags, float damage,
                       float *out);
    /* Item.getIsRepairable(toRepair, repair): whether an anvil mends it with that material. 1 when it answered. */
    int (*repairable)(const ItemStack *tool, const ItemStack *material, int *ok);
    /* [fgmisc] Item.getEntityLifespan(stack, world): the ticks a dropped stack of it lives (Forge's EntityItem
     * constructor asks it; 6000 is vanilla's). 1 when it answered. */
    int (*entity_lifespan)(const ItemStack *s, World *w, int *out);
} ItemModHooks;
extern const ItemModHooks *g_item_mod_hooks;
/* [luasys] the Lua API's items whose name follows the stack (Forge's UniversalBucket.getItemStackDisplayName): 1 when
 * it answered. NULL without such an item. */
extern int (*g_item_lua_name_hook)(const ItemStack *s, char *out, int len);
/* [fgmisc] Forge's EntityItem(world, x, y, z, stack): lifespan = stack.getItem().getEntityLifespan(stack, world) -
 * 6000 for every item but a front end's that answers otherwise */
int item_entity_lifespan(const ItemStack *s, World *w);
/* Forge's FillBucketEvent, from a bucket's use (ItemBucket.onItemRightClick): 0 no answer (vanilla's bucket goes on),
 * 1 cancelled (the use fails), 2 allowed with *filled the bucket to hold (the handler emptied the block). NULL
 * without the Forge layer. */
extern int (*g_forge_bucket_hook)(struct World *w, struct Entity *player, int hand, const ItemStack *held, int hit_type,
                                  int x, int y, int z, int face, double hx, double hy, double hz, ItemStack *filled);
/* mods.c: a Forge item's handle and the numbers Java gave it */
void item_set_mod(int id, int handle, int max_damage, int has_subtypes);

/* A Lua mod's item of one of the kinds Forge's Item subclasses give (mods.c, sc.items.register's tool / armor /
 * food): the engine then treats it as vanilla treats an ItemPickaxe, ItemSword, ItemArmor or ItemFood of that
 * material - mining speed and harvest level, attack damage and speed, durability and its loss, enchantability, the
 * armour slot, points, toughness and texture, hunger and saturation. */
enum { ITEMK_PLAIN, ITEMK_PICKAXE, ITEMK_AXE, ITEMK_SHOVEL, ITEMK_SWORD, ITEMK_HOE, ITEMK_SHEARS, ITEMK_ARMOR, ITEMK_FOOD,
       ITEMK_BOW /* item_class_kind only */ };
/* the Item subclass an item is, vanilla's or a mod's (an ItemPickaxe .. ItemFood, ItemBow), as ITEMK_*, for the
 * instanceof tests of EnumEnchantmentType.canEnchantItem; ITEMK_PLAIN for any other class */
int  item_class_kind(const Item *it);
typedef struct ItemModKind {
    int kind;                    /* ITEMK_* */
    int max_damage;              /* Item.setMaxDamage: 0 for none */
    int harvest_level;           /* ToolMaterial.getHarvestLevel */
    float efficiency;            /* ToolMaterial.getEfficiency */
    float attack_damage;         /* the main hand's generic.attackDamage modifier */
    float attack_speed;          /* and its generic.attackSpeed modifier */
    int enchantability;
    int armor_slot;              /* 0 feet .. 3 head */
    int armor_points;            /* damageReduceAmount */
    float toughness;
    const char *armor_texture;   /* "mod:name": textures/<mod>/models/armor/<name>_layer_<1|2>.png */
    int equip_sound;             /* ArmorMaterial's sound: 0 leather 1 chain 2 iron 3 gold 4 diamond */
    int hunger;                  /* ItemFood.healAmount */
    float saturation;            /* ItemFood.saturationModifier */
    int always_edible;           /* setAlwaysEdible */
    int eat_ticks;               /* ItemFood.itemUseDuration (32) */
    int repair_item;             /* the material an anvil mends it with (getIsRepairable), -1 for none */
    int lua_use;                 /* it also has a Lua on_use / on_use_block, asked before its kind's own use */
} ItemModKind;
void item_set_mod_kind(int id, const ItemModKind *k);
/* a mod armour piece's texture base ("mod:name"), NULL when it has none (vanilla's armour is drawn by material) */
const char *item_armor_texture(const Item *it);
/* Item.getIsRepairable for a mod's item (its front end's answer, or a Lua item's repair material): 1 / 0, -1 when the
 * item is not a mod's */
int  item_mod_repairable(const ItemStack *tool, const ItemStack *material);
/* ItemFood.itemUseDuration of a food item (32 unless a mod's says otherwise) */
int  item_eat_ticks(const Item *it);

void item_init(void);
/* Item ids run below this: Forge's GameData.MAX_ITEM_ID is 31999. Vanilla's stop at 2267; mod items, from
 * MOD_ITEM_ID_FIRST up, take the rest (Advent of Ascension alone has 4000 with its blocks' ItemBlocks). */
#define ITEM_ID_LIMIT 32000
/* mods.c: registers one mod item or one mod ItemBlock, from MOD_ITEM_ID_FIRST upwards. Returns the id or -1. */
int  item_register_mod(const char *full_name, const char *translation_key, int block_id, int max_stack, int has_use);
const Item *item_by_id(int id);                   /* NULL if unregistered */
JRandom *item_rand(void);                         /* Item.itemRand: the items' shared Random, never a World's */
/* [fgmisc] ForgeRegistry.addAlias for an item: item_by_name(from) answers to's item from now on (a mod's
 * RegistryEvent.MissingMappings remap of a renamed item, so stacks saved under the old name load as the new one) */
void item_alias_add(const char *from, const char *to);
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
int  stack_attribute_modifiers(const ItemStack *s, int slot, ItemAttrMod *out, int max);
/* A mod item's equipment, from its front end (g_item_mod_hooks): the slot it is worn in (EQ_*, -1 for no answer), with
 * *flags as the hook's (bit 0 ItemArmor, bit 1 ISpecialArmor); whether an armour slot takes it (-1 no answer). */
int  stack_mod_equip_slot(const ItemStack *s, int *flags);
int  stack_mod_valid_armor(const ItemStack *s, int slot, Entity *e);
/* a hash of a tag's whole contents (names, types and values), to tell two stacks' tags apart cheaply */
uint64_t nbt_content_hash(const Nbt *t);
const char *equipment_slot_name(int slot);                           /* EntityEquipmentSlot.getName */
Nbt *stack_to_nbt(const ItemStack *s, const char *name);
ItemStack stack_from_nbt(const Nbt *c);

/* ItemStack / Item queries the rest of the engine uses */
const char *item_translation_key(const ItemStack *s);   /* Item.getUnlocalizedName(stack) */
int   stack_tags_equal(const ItemStack *a, const ItemStack *b);   /* ItemStack.areItemStackTagsEqual */
int   stack_is_damageable(const ItemStack *s);
int   stack_is_stackable(const ItemStack *s);
int   stack_food_heal(const ItemStack *s);
float stack_food_saturation(const ItemStack *s);
int   item_enchantability(const Item *it);
int   item_is_block_item(const Item *it);
int   item_use_action(const ItemStack *s);     /* EnumAction: 0 none, 1 eat, 2 drink, 3 block, 4 bow */
int   item_use_duration(const ItemStack *s);
void  stack_on_block_destroyed(ItemStack *s, World *w, BState state, int x, int y, int z, Entity *entity);
void  stack_damage_item(ItemStack *s, int amount, Entity *entity);   /* ItemStack.damageItem */
void  stack_hit_entity(ItemStack *s, Entity *attacker);

#endif
