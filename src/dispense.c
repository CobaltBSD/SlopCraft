/* dispense.c - BlockDispenser.dispense / BlockDropper.dispense and the full IBehaviorDispenseItem registry of
 * 1.12.2: net.minecraft.dispenser.{BehaviorDefaultDispenseItem,BehaviorProjectileDispense},
 * Bootstrap.registerDispenserBehaviors (arrows, egg, snowball, experience bottle, splash / lingering potion,
 * spawn eggs, fireworks, fire charge, boats, buckets, flint and steel, dye, TNT, skull, pumpkin, shulker boxes)
 * plus the behaviours registered by the items themselves: ItemArmor.DISPENSER_BEHAVIOR (also used by ItemElytra
 * and ItemShield) and ItemMinecart.MINECART_DISPENSER_BEHAVIOR.
 *
 * The registry is a switch on the item id (dispense_behavior_of) instead of a RegistryDefaulted: the vanilla
 * registry maps Item -> behaviour and every item that is not mapped gets BehaviorDefaultDispenseItem.
 *
 * Tile entity state lives as NBT in the chunk (tileentity.c / crafting.c tile_items_load / tile_items_save),
 * so TileEntityDispenser is 9 stacks loaded and saved around each dispense.
 *
 * Known divergences (all noted at the call sites):
 *   - EntityItem's constructor uses Math.random() in vanilla but world.rand here (entity.c), so the world RNG
 *     stream after a default dispense differs from vanilla even though the resulting velocity distribution does not.
 *   - TileEntityHopper.getInventoryAtPosition's entity part (chest / hopper minecarts) is not covered, exactly
 *     like the hopper implementation in tile_tick.c.
 *   - World events 1004 (firework shoot), 1018 (blaze / fire charge shoot), 2000 (dispense smoke) and
 *     2005 (bone meal) are emitted but game.c's playEvent hook does not render them yet. */
#include "blocks_internal.h"
#include "dispense.h"
#include "crafting.h"
#include "tile_tick.h"
#include "events.h"
#include <stdlib.h>
#include <math.h>

/* ------------------------------------------------------------------ externs implemented elsewhere */
Nbt *tile_get(World *w, int x, int y, int z);                       /* tileentity.c */
Nbt *tile_get_or_create(World *w, int x, int y, int z);
int  tile_entity_apply_item(World *w, int x, int y, int z, Entity *player, const ItemStack *st, int extra);
int  tile_skull_type(World *w, int x, int y, int z);
void world_update_comparator_output(World *w, int x, int y, int z, const Block *b);   /* world.c */
int  stack_tags_equal(const ItemStack *a, const ItemStack *b);      /* item.c */
int  stack_is_damageable(const ItemStack *s);
void block_pumpkin_try_spawn_golem(World *w, int x, int y, int z);  /* block_patterns.c */
void block_skull_check_wither_spawn(World *w, int x, int y, int z);
/* projectiles.c / mobs_misc.c spawn helpers (declared in entity_internal.h, which block code does not include) */
Entity *arrow_create(World *w, Entity *shooter, int kind);          /* 0 arrow 1 tipped 2 spectral */
void    arrow_set_from_item(Entity *arrow, const ItemStack *st);
void    projectile_shoot(Entity *p, double x, double y, double z, float velocity, float inaccuracy);
Entity *throwable_create(World *w, const char *name, Entity *thrower);
void    thrown_set_item(Entity *p, ItemStack st);
Entity *boat_create(World *w, double x, double y, double z, int type);
Entity *firework_create(World *w, double x, double y, double z, const ItemStack *st);
Nbt    *nbt_clone(const Nbt *t);

/* Items.* / Blocks.* ids used by the registry */
enum {
    I_FLINT_AND_STEEL = 259, I_ARROW = 262, I_BUCKET = 325, I_WATER_BUCKET = 326, I_LAVA_BUCKET = 327,
    I_MINECART = 328, I_BOAT_OAK = 333, I_CHEST_MINECART = 342, I_FURNACE_MINECART = 343, I_SNOWBALL = 332,
    I_EGG = 344, I_DYE = 351, I_SPAWN_EGG = 383, I_XP_BOTTLE = 384, I_FIRE_CHARGE = 385, I_SKULL = 397,
    I_FIREWORKS = 401, I_TNT_MINECART = 407, I_HOPPER_MINECART = 408, I_COMMAND_MINECART = 422,
    I_SPLASH_POTION = 438, I_SPECTRAL_ARROW = 439, I_TIPPED_ARROW = 440, I_LINGERING_POTION = 441,
    I_SHIELD = 442, I_ELYTRA = 443, I_BOAT_SPRUCE = 444, I_BOAT_DARK_OAK = 448
};
enum { ID_GOLDEN_RAIL_ = 27, ID_DETECTOR_RAIL_ = 28, ID_RAIL_ = 66, ID_ACTIVATOR_RAIL_ = 157, ID_DISPENSER_ = 23,
       ID_DROPPER_ = 158, ID_BREWING_STAND_ = 117 };

/* World event ids (WorldEvent / RenderGlobal.playEvent) */
enum { EV_DISPENSE = 1000, EV_DISPENSE_FAIL = 1001, EV_DISPENSE_LAUNCH = 1002, EV_FIREWORK_SHOOT = 1004,
       EV_BLAZE_SHOOT = 1018, EV_DISPENSE_SMOKE = 2000, EV_BONEMEAL = 2005 };

/* ------------------------------------------------------------------ ItemStack helpers (ItemStack.splitStack / shrink) */
static void st_clear(ItemStack *s) { stack_free(s); memset(s, 0, sizeof *s); }

static ItemStack st_split(ItemStack *s, int n) {
    int k = n < s->count ? n : s->count;
    ItemStack out = stack_copy(s);
    out.count = k;
    s->count -= k;
    if (s->count <= 0) st_clear(s);
    return out;
}

static void st_shrink(ItemStack *s, int n) {
    s->count -= n;
    if (s->count <= 0) st_clear(s);
}

static int unbreaking_level(const ItemStack *s) {   /* EnchantmentHelper.getEnchantmentLevel(UNBREAKING, stack) */
    const Nbt *l = s->tag ? nbt_get(s->tag, "ench") : NULL;
    for (int i = 0; l && i < l->count; i++)
        if ((int)nbt_int(l->children[i], "id", -1) == 34) return (int)nbt_int(l->children[i], "lvl", 0);
    return 0;
}

/* ItemStack.attemptDamageItem(amount, rand, null): returns 1 when the item broke. Only used for flint and
 * steel, so EnchantmentDurability.negateDamage's ItemArmor 60% branch is omitted. */
static int st_attempt_damage(ItemStack *s, int amount, JRandom *r) {
    if (!stack_is_damageable(s)) return 0;
    if (amount > 0) {
        int lvl = unbreaking_level(s);
        int neg = 0;
        for (int i = 0; lvl > 0 && i < amount; i++)
            if (jr_next_int_n(r, lvl + 1) > 0) neg++;
        amount -= neg;
        if (amount <= 0) return 0;
    }
    s->damage += amount;
    const Item *it = item_by_id(s->id);
    return it && s->damage > it->max_damage;
}

static const char *stack_display_name(const ItemStack *s) {
    Nbt *d = s->tag ? nbt_get(s->tag, "display") : NULL;
    return d ? nbt_string(d, "Name", NULL) : NULL;
}

/* ------------------------------------------------------------------ IBlockSource / BlockSourceImpl */
typedef struct { World *w; int x, y, z; BState state; Facing facing; } Src;

static double src_x(const Src *s) { return (double)s->x + 0.5; }
static double src_y(const Src *s) { return (double)s->y + 0.5; }
static double src_z(const Src *s) { return (double)s->z + 0.5; }

/* BlockDispenser.getDispensePosition */
static void dispense_position(const Src *s, double *px, double *py, double *pz) {
    *px = src_x(s) + 0.7 * (double)FACE_DX[s->facing];
    *py = src_y(s) + 0.7 * (double)FACE_DY[s->facing];
    *pz = src_z(s) + 0.7 * (double)FACE_DZ[s->facing];
}

static void src_offset(const Src *s, int *ox, int *oy, int *oz) {
    *ox = s->x + FACE_DX[s->facing];
    *oy = s->y + FACE_DY[s->facing];
    *oz = s->z + FACE_DZ[s->facing];
}

/* ------------------------------------------------------------------ TileEntityDispenser */
static JRandom g_dispenser_rng;
static int g_dispenser_rng_ready;

void dispense_seed_rng(int64_t seed) { jr_seed(&g_dispenser_rng, seed); g_dispenser_rng_ready = 1; }

static JRandom *dispenser_rng(void) {
    if (!g_dispenser_rng_ready) dispense_seed_rng(0x2545F4914F6CDD1DLL);
    return &g_dispenser_rng;
}

int dispense_pick_slot(const ItemStack *slots, int count) {
    JRandom *r = dispenser_rng();
    int n = -1, n2 = 1;
    for (int i = 0; i < count; i++) {
        if (stack_empty(&slots[i])) continue;          /* short circuit: nextInt is not called for empty slots */
        if (jr_next_int_n(r, n2++) != 0) continue;
        n = i;
    }
    return n;
}

/* TileEntityDispenser.addItemStack: first empty slot, -1 when full. Takes ownership on success. */
static int dispenser_add_item(ItemStack *slots, int count, ItemStack st) {
    for (int i = 0; i < count; i++) {
        if (!stack_empty(&slots[i])) continue;
        stack_free(&slots[i]);
        slots[i] = st;
        return i;
    }
    stack_free(&st);
    return -1;
}

/* TileEntity.markDirty */
static void tile_dirty(World *w, int x, int y, int z) {
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (c) c->is_modified = 1;
    BState s = world_get_state(w, x, y, z);
    if (BS_ID(s) != 0) world_update_comparator_output(w, x, y, z, bs_block(s));
}

/* ------------------------------------------------------------------ inventories for the dropper
 * TileEntityHopper.getInventoryAtPosition / putStackInInventoryAllSlots, block part only (the chest /
 * hopper minecart part of getInventoryAtPosition is not ported, like tile_tick.c's hopper). */
enum { IK_NONE, IK_CHEST, IK_FURNACE, IK_DISPENSER, IK_HOPPER, IK_BREWING, IK_SHULKER };

typedef struct {
    int kind, ntile, per, size, dirty;
    int pos[2][3];
    ItemStack slots[54];
} Inv;

static int inv_kind_of_block(int id) {
    switch (id) {
    case ID_CHEST: case ID_TRAPPED_CHEST: return IK_CHEST;
    case ID_FURNACE: case ID_LIT_FURNACE: return IK_FURNACE;
    case ID_DISPENSER_: case ID_DROPPER_: return IK_DISPENSER;
    case ID_HOPPER: return IK_HOPPER;
    case ID_BREWING_STAND_: return IK_BREWING;
    default: return id >= ID_WHITE_SHULKER_BOX && id <= ID_BLACK_SHULKER_BOX ? IK_SHULKER : IK_NONE;
    }
}

static void inv_add_tile(World *w, Inv *inv, int x, int y, int z) {
    int k = inv->ntile++;
    inv->pos[k][0] = x; inv->pos[k][1] = y; inv->pos[k][2] = z;
    tile_fill_loot(w, x, y, z, NULL);   /* getStackInSlot -> fillWithLoot(null) */
    ItemStack tmp[27] = {{0}};
    tile_items_load(tile_get_or_create(w, x, y, z), tmp, inv->per);
    for (int i = 0; i < inv->per; i++) inv->slots[k * inv->per + i] = tmp[i];
}

static int inv_open(World *w, int x, int y, int z, Inv *inv) {
    memset(inv, 0, sizeof *inv);
    if (y < 0 || y >= 256 || !world_get_chunk_if_loaded(w, x >> 4, z >> 4)) return 0;
    int id = BS_ID(world_get_state(w, x, y, z));
    inv->kind = inv_kind_of_block(id);
    switch (inv->kind) {
    case IK_NONE: return 0;
    case IK_CHEST: {
        inv->per = 27;
        static const int DIRS[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};   /* north, east, south, west */
        int other = -1;
        for (int i = 0; i < 4; i++)
            if (BS_ID(world_get_state(w, x + DIRS[i][0], y, z + DIRS[i][1])) == id) { other = i; break; }
        if (other == 3 || other == 0) {
            inv_add_tile(w, inv, x + DIRS[other][0], y, z + DIRS[other][1]);
            inv_add_tile(w, inv, x, y, z);
        } else {
            inv_add_tile(w, inv, x, y, z);
            if (other >= 0) inv_add_tile(w, inv, x + DIRS[other][0], y, z + DIRS[other][1]);
        }
        break;
    }
    case IK_FURNACE: inv->per = 3; inv_add_tile(w, inv, x, y, z); break;
    case IK_DISPENSER: inv->per = 9; inv_add_tile(w, inv, x, y, z); break;
    case IK_HOPPER: inv->per = 5; inv_add_tile(w, inv, x, y, z); break;
    case IK_BREWING: inv->per = 5; inv_add_tile(w, inv, x, y, z); break;
    case IK_SHULKER: inv->per = 27; inv_add_tile(w, inv, x, y, z); break;
    }
    inv->size = inv->per * inv->ntile;
    return 1;
}

static void inv_close(World *w, Inv *inv) {
    for (int k = 0; k < inv->ntile; k++) {
        int x = inv->pos[k][0], y = inv->pos[k][1], z = inv->pos[k][2];
        Nbt *t = tile_get(w, x, y, z);
        if (t && inv->dirty) {
            tile_items_save(w, t, inv->slots + k * inv->per, inv->per);
            tile_dirty(w, x, y, z);
        }
    }
    for (int i = 0; i < inv->size; i++) stack_free(&inv->slots[i]);
    inv->size = 0;
}

static int inv_is_sided(const Inv *inv) { return inv->kind == IK_FURNACE || inv->kind == IK_BREWING || inv->kind == IK_SHULKER; }

/* ISidedInventory.getSlotsForFace */
static int inv_slots_for_face(const Inv *inv, Facing f, int *out) {
    switch (inv->kind) {
    case IK_FURNACE:
        if (f == FACE_DOWN) { out[0] = 2; out[1] = 1; return 2; }
        out[0] = f == FACE_UP ? 0 : 1;
        return 1;
    case IK_BREWING:
        if (f == FACE_UP) { out[0] = 3; return 1; }
        if (f == FACE_DOWN) { for (int i = 0; i < 4; i++) out[i] = i; return 4; }
        out[0] = 0; out[1] = 1; out[2] = 2; out[3] = 4;
        return 4;
    default:
        for (int i = 0; i < inv->size; i++) out[i] = i;
        return inv->size;
    }
}

static int inv_item_valid(const Inv *inv, int n, const ItemStack *s) {
    switch (inv->kind) {
    case IK_FURNACE:
        if (n == 2) return 0;
        if (n != 1) return 1;
        return furnace_is_fuel(s) || (s->id == I_BUCKET && (stack_empty(&inv->slots[1]) || inv->slots[1].id != I_BUCKET));
    case IK_BREWING:
        if (n == 3) return potion_helper_is_reagent(s);
        if (n == 4) return s->id == 377;   /* blaze powder */
        return (s->id == 373 || s->id == I_SPLASH_POTION || s->id == I_LINGERING_POTION || s->id == 374) &&
               stack_empty(&inv->slots[n]);
    default: return 1;
    }
}

static int inv_can_insert(const Inv *inv, const ItemStack *s, int n, int side) {
    if (!inv_item_valid(inv, n, s)) return 0;
    if (inv->kind == IK_SHULKER && side >= 0) return !(s->id >= ID_WHITE_SHULKER_BOX && s->id <= ID_BLACK_SHULKER_BOX);
    return 1;
}

static int can_combine(const ItemStack *a, const ItemStack *b) {   /* TileEntityHopper.canCombine */
    if (a->id != b->id || a->damage != b->damage) return 0;
    if (a->count > stack_max_size(a)) return 0;
    return stack_tags_equal(a, b);
}

/* TileEntityHopper.insertStack (source is always a TileEntityDispenser here, so the hopper cooldown path
 * of vanilla's insertStack does not apply: droppers never feed the hopper cooldown). Consumes / returns s. */
static ItemStack inv_insert(Inv *dest, ItemStack s, int n, int side) {
    ItemStack *cur = &dest->slots[n];
    if (!inv_can_insert(dest, &s, n, side)) return s;
    if (stack_empty(cur)) {
        *cur = s;
        memset(&s, 0, sizeof s);
        dest->dirty = 1;
    } else if (can_combine(cur, &s)) {
        int room = stack_max_size(&s) - cur->count;
        int k = s.count < room ? s.count : room;
        s.count -= k;
        cur->count += k;
        if (k > 0) dest->dirty = 1;
    }
    if (s.count <= 0) st_clear(&s);
    return s;
}

/* TileEntityHopper.putStackInInventoryAllSlots */
static ItemStack inv_put_all(Inv *dest, ItemStack s, int side) {
    if (inv_is_sided(dest) && side >= 0) {
        int slots[54];
        int n = inv_slots_for_face(dest, (Facing)side, slots);
        for (int i = 0; i < n && !stack_empty(&s); i++) s = inv_insert(dest, s, slots[i], side);
    } else {
        for (int i = 0; i < dest->size && !stack_empty(&s); i++) s = inv_insert(dest, s, i, side);
    }
    return s;
}

/* ------------------------------------------------------------------ BehaviorDefaultDispenseItem */
/* BehaviorDefaultDispenseItem.doDispense (the EntityItem constructor draws from Math.random, not world.rand) */
void living_set_drop_chance(Entity *e, int slot, float chance);   /* entity_living.c: EntityLiving.setDropChance */
static void do_dispense(World *w, ItemStack st, int spread, Facing f, double px, double py, double pz) {
    py -= (f == FACE_DOWN || f == FACE_UP) ? 0.125 : 0.15625;
    if (stack_empty(&st)) {
        /* an EntityItem of an empty stack is spawned and dies on its first update: only the motion draws remain */
        stack_free(&st);
        (void)jr_next_double(&w->rand);
        for (int i = 0; i < 3; i++) (void)jr_next_gaussian(&w->rand);
        return;
    }
    Entity *e = entity_spawn_item(w, px, py, pz, st);
    if (!e) return;
    e->pickupDelay = 0;   /* new EntityItem(...) spawned directly: no setDefaultPickupDelay */
    double d4 = jr_next_double(&w->rand) * 0.1 + 0.2;
    e->motionX = (double)FACE_DX[f] * d4;
    e->motionY = (double)0.2f;
    e->motionZ = (double)FACE_DZ[f] * d4;
    e->motionX += jr_next_gaussian(&w->rand) * (double)0.0075f * (double)spread;
    e->motionY += jr_next_gaussian(&w->rand) * (double)0.0075f * (double)spread;
    e->motionZ += jr_next_gaussian(&w->rand) * (double)0.0075f * (double)spread;
}

static void default_dispense_stack(const Src *s, ItemStack *st) {
    double px, py, pz;
    dispense_position(s, &px, &py, &pz);
    do_dispense(s->w, st_split(st, 1), 6, s->facing, px, py, pz);
}

/* ------------------------------------------------------------------ BehaviorProjectileDispense */
static void dispense_projectile(const Src *s, Entity *p, ItemStack *st, float velocity, float inaccuracy) {
    if (!p) return;
    projectile_shoot(p, (double)FACE_DX[s->facing], (double)((float)FACE_DY[s->facing] + 0.1f),
                     (double)FACE_DZ[s->facing], velocity, inaccuracy);
    world_add_entity(s->w, p);
    st_shrink(st, 1);
}

/* ------------------------------------------------------------------ spawn helpers
 * entity_summon() picks a random yaw from world.rand (ItemMonsterPlacer.spawnCreature does the same);
 * for the entities that vanilla constructs directly (boats, minecarts, fireballs) that draw must not happen,
 * so those go through entity_summon_nbt() with an explicit Rotation, which skips it. */
static Nbt *float_list(const char *name, float a, float b) {
    Nbt *l = nbt_new(TAG_LIST, name);
    l->list_type = TAG_FLOAT;
    Nbt *c = nbt_new(TAG_FLOAT, NULL); c->v.d = (double)a; nbt_add(l, c);
    c = nbt_new(TAG_FLOAT, NULL); c->v.d = (double)b; nbt_add(l, c);
    return l;
}

static Nbt *double_list(const char *name, double a, double b, double c) {
    Nbt *l = nbt_new(TAG_LIST, name);
    l->list_type = TAG_DOUBLE;
    Nbt *n = nbt_new(TAG_DOUBLE, NULL); n->v.d = a; nbt_add(l, n);
    n = nbt_new(TAG_DOUBLE, NULL); n->v.d = b; nbt_add(l, n);
    n = nbt_new(TAG_DOUBLE, NULL); n->v.d = c; nbt_add(l, n);
    return l;
}

/* BlockRailBase.isRailBlock / BlockRailBase.EnumRailDirection.isAscending */
static int is_rail_state(BState s) {
    int id = BS_ID(s);
    return id == ID_RAIL_ || id == ID_GOLDEN_RAIL_ || id == ID_DETECTOR_RAIL_ || id == ID_ACTIVATOR_RAIL_;
}

static int rail_ascends(BState s) {
    int shape = bs_get(s, BS_ID(s) == ID_RAIL_ ? &PROP_RAIL_SHAPE : &PROP_RAIL_SHAPE_STRAIGHT);
    return shape >= 2 && shape <= 5;
}

/* ------------------------------------------------------------------ individual behaviours */
enum {
    B_DEFAULT, B_ARROW, B_TIPPED_ARROW, B_SPECTRAL_ARROW, B_EGG, B_SNOWBALL, B_XP_BOTTLE, B_POTION,
    B_SPAWN_EGG, B_FIREWORK, B_FIRE_CHARGE, B_BOAT, B_FILLED_BUCKET, B_EMPTY_BUCKET, B_FLINT_AND_STEEL,
    B_DYE, B_TNT, B_SKULL, B_PUMPKIN, B_SHULKER_BOX, B_ARMOR, B_MINECART
};

static int is_armor_item(int id) {
    const Item *it = item_by_id(id);
    return it && it->kind == ITEM_ARMOR;
}

static int dispense_behavior_of(int id) {
    switch (id) {
    case I_ARROW: return B_ARROW;
    case I_TIPPED_ARROW: return B_TIPPED_ARROW;
    case I_SPECTRAL_ARROW: return B_SPECTRAL_ARROW;
    case I_EGG: return B_EGG;
    case I_SNOWBALL: return B_SNOWBALL;
    case I_XP_BOTTLE: return B_XP_BOTTLE;
    case I_SPLASH_POTION: case I_LINGERING_POTION: return B_POTION;
    case I_SPAWN_EGG: return B_SPAWN_EGG;
    case I_FIREWORKS: return B_FIREWORK;
    case I_FIRE_CHARGE: return B_FIRE_CHARGE;
    case I_WATER_BUCKET: case I_LAVA_BUCKET: return B_FILLED_BUCKET;
    case I_BUCKET: return B_EMPTY_BUCKET;
    case I_FLINT_AND_STEEL: return B_FLINT_AND_STEEL;
    case I_DYE: return B_DYE;
    case ID_TNT: return B_TNT;
    case I_SKULL: return B_SKULL;
    case ID_PUMPKIN: return B_PUMPKIN;
    case I_MINECART: case I_CHEST_MINECART: case I_FURNACE_MINECART: case I_TNT_MINECART:
    case I_HOPPER_MINECART: case I_COMMAND_MINECART: return B_MINECART;
    case I_SHIELD: case I_ELYTRA: return B_ARMOR;
    default: break;
    }
    if (id == I_BOAT_OAK || (id >= I_BOAT_SPRUCE && id <= I_BOAT_DARK_OAK)) return B_BOAT;
    if (id >= ID_WHITE_SHULKER_BOX && id <= ID_BLACK_SHULKER_BOX) return B_SHULKER_BOX;
    if (is_armor_item(id)) return B_ARMOR;
    return B_DEFAULT;
}

/* EntityLiving.getSlotForItemStack */
static int slot_for_item(const ItemStack *st) {
    if (st->id == ID_PUMPKIN || st->id == I_SKULL) return EQ_HEAD;
    const Item *it = item_by_id(st->id);
    if (it && it->kind == ITEM_ARMOR) return EQ_FEET + it->armor_slot;
    if (st->id == I_ELYTRA) return EQ_CHEST;
    if (st->id == I_SHIELD) return EQ_OFFHAND;
    return EQ_MAINHAND;
}

/* EntitySelectors.ArmoredMob (+ NOT_SPECTATING): alive EntityLivingBase with an empty target slot; an EntityLiving
 * needs canPickUpLoot, an armour stand or a player always takes it. */
typedef struct { const ItemStack *armor; } ArmorCtx;
static int armored_mob(Entity *e, void *ctx) {
    const ArmorCtx *c = ctx;
    if (!entity_is_alive(e) || !entity_is_living(e)) return 0;
    if (!stack_empty(entity_equipment(e, slot_for_item(c->armor)))) return 0;
    if (e->kind == ENT_PLAYER) return !entity_is_spectator(e);
    if (entity_is_type(e, "armor_stand")) return 1;
    return entity_get_int(e, "can_pick_up_loot", 0) != 0;
}

/* ItemArmor.dispenseArmor: returns 1 when the armor was put on a mob (vanilla returns the shrunk stack) */
static int dispense_armor(const Src *s, ItemStack *st) {
    int ox, oy, oz;
    src_offset(s, &ox, &oy, &oz);
    Entity *list[16];
    ArmorCtx ctx = {st};
    int n = world_entities_in_aabb(s->w, NULL, aabb(ox, oy, oz, ox + 1.0, oy + 1.0, oz + 1.0), armored_mob, &ctx, list, 16);
    if (n <= 0) return 0;
    Entity *target = list[0];
    int slot = slot_for_item(st);
    entity_set_equipment(target, slot, st_split(st, 1));
    if (target->kind != ENT_PLAYER && !entity_is_type(target, "armor_stand"))   /* EntityLiving.setDropChance(slot, 2.0f) */
        living_set_drop_chance(target, slot, 2.0f);
    return 1;
}

/* BehaviorDispenseBoat */
static void dispense_boat(const Src *s, ItemStack *st) {
    World *w = s->w;
    Facing f = s->facing;
    double bx = src_x(s) + (double)((float)FACE_DX[f] * 1.125f);
    double by = src_y(s) + (double)((float)FACE_DY[f] * 1.125f);
    double bz = src_z(s) + (double)((float)FACE_DZ[f] * 1.125f);
    int ox, oy, oz;
    src_offset(s, &ox, &oy, &oz);
    const Material *m = blk_material(world_get_state(w, ox, oy, oz));
    double dy;
    if (m == &MAT_WATER) dy = 1.0;
    else if (m == &MAT_AIR && blk_material(world_get_state(w, ox, oy - 1, oz)) == &MAT_WATER) dy = 0.0;
    else { default_dispense_stack(s, st); return; }
    int type = st->id == I_BOAT_OAK ? 0 : st->id - I_BOAT_SPRUCE + 1;
    Entity *b = boat_create(w, bx, by + dy, bz, type);
    if (!b) return;
    b->rotationYaw = (float)(facing_horizontal_index(f) * 90);
    b->prevRotationYaw = b->rotationYaw;
    world_add_entity(w, b);
    st_shrink(st, 1);
}

/* ItemBucket.tryPlaceContainedLiquid(null, world, pos) */
static int try_place_contained_liquid(World *w, int x, int y, int z, int block_id) {
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    const Material *m = b->material;
    int not_solid = !m->solid;
    int replaceable = b->cls->is_replaceable(b, w, x, y, z);
    if (!world_is_air(w, x, y, z) && !not_solid && !replaceable) return 0;
    if (w->dimension == -1 && block_id == ID_FLOWING_WATER) {   /* WorldProvider.doesWaterVaporize */
        world_play_sound(w, NULL, x + 0.5, y + 0.5, z + 0.5, "block.fire.extinguish", SC_BLOCKS, 0.5f,
                         2.6f + (jr_next_float(&w->rand) - jr_next_float(&w->rand)) * 0.8f);
        for (int i = 0; i < 8; i++)
            world_spawn_particle(w, PT_SMOKE_LARGE, (double)x + jr_next_double(&w->rand), (double)y + jr_next_double(&w->rand),
                                 (double)z + jr_next_double(&w->rand), 0, 0, 0, 0);
        return 1;
    }
    if ((not_solid || replaceable) && !m->liquid) world_destroy_block(w, x, y, z, 1);
    world_play_sound(w, NULL, x + 0.5, y + 0.5, z + 0.5,
                     block_id == ID_FLOWING_LAVA ? "item.bucket.empty_lava" : "item.bucket.empty", SC_BLOCKS, 1.0f, 1.0f);
    world_set_state(w, x, y, z, block_by_id(block_id)->default_state, SET_NOTIFY_NEIGHBORS | SET_SEND_TO_CLIENT | SET_NO_OBSERVERS);
    return 1;
}

/* BehaviorDispenseShulkerBox */
static int dispense_shulker_box(const Src *s, ItemStack *st) {
    World *w = s->w;
    int ox, oy, oz;
    src_offset(s, &ox, &oy, &oz);
    const Block *b = block_by_id(st->id);
    if (!b || b->id == 0) return 0;
    /* World.mayPlace(block, pos, false, EnumFacing.DOWN, null) */
    AABB box;
    BState def = b->default_state;
    if (b->cls->collision_box(b, def, w, ox, oy, oz, &box)) {
        AABB at = aabb(box.minX + ox, box.minY + oy, box.minZ + oz, box.maxX + ox, box.maxY + oy, box.maxZ + oz);
        if (world_count_entities_in_aabb(w, at, 0) > 0) return 0;
    }
    if (!blk_material(world_get_state(w, ox, oy, oz))->replaceable) return 0;
    if (!b->cls->can_place_on_side(b, w, ox, oy, oz, FACE_DOWN)) return 0;
    Facing face = world_is_air(w, ox, oy - 1, oz) ? s->facing : FACE_UP;
    BState placed = bs_with(def, &PROP_FACING, face);
    world_set_state(w, ox, oy, oz, placed, SET_DEFAULT);
    ItemStack one = st_split(st, 1);
    tile_entity_apply_item(w, ox, oy, oz, NULL, &one, 0);
    stack_free(&one);
    world_update_comparator_output(w, ox, oy, oz, bs_block(placed));
    return 1;
}

/* BehaviorDispenseOptional for Items.SKULL: an air block where canDispenserPlace (the wither base) holds gets the skull
 * (ItemSkull-style profile / type, rotation from the facing) and checkWitherSpawn; otherwise ItemArmor.dispenseArmor,
 * which fails when it returns an empty stack (no mob, or the last item was put on) */
int block_skull_can_dispenser_place(World *w, int x, int y, int z, int skull_meta);   /* block_patterns.c */
int block_pumpkin_can_dispenser_place(World *w, int x, int y, int z);
static int dispense_skull(const Src *s, ItemStack *st) {
    World *w = s->w;
    int ox, oy, oz;
    src_offset(s, &ox, &oy, &oz);
    if (world_is_air(w, ox, oy, oz) && block_skull_can_dispenser_place(w, ox, oy, oz, st->damage)) {
        const Block *skull = block_by_id(ID_SKULL);
        world_set_state(w, ox, oy, oz, bs_with(skull->default_state, &PROP_FACING, FACE_UP), SET_DEFAULT);
        int rot = facing_horizontal_index(FACE_OPPOSITE[s->facing]) * 4;
        ItemStack one = st_split(st, 1);
        tile_entity_apply_item(w, ox, oy, oz, NULL, &one, rot);
        stack_free(&one);
        block_skull_check_wither_spawn(w, ox, oy, oz);
        return 1;
    }
    return dispense_armor(s, st) && !stack_empty(st);
}

/* BehaviorDispenseOptional for Blocks.PUMPKIN: placed (flag 3, onBlockAdded builds the golem) only where
 * canDispenserPlace finds a golem base, else ItemArmor.dispenseArmor */
static int dispense_pumpkin(const Src *s, ItemStack *st) {
    World *w = s->w;
    int ox, oy, oz;
    src_offset(s, &ox, &oy, &oz);
    if (world_is_air(w, ox, oy, oz) && block_pumpkin_can_dispenser_place(w, ox, oy, oz)) {
        world_set_state(w, ox, oy, oz, block_by_id(ID_PUMPKIN)->default_state, SET_DEFAULT);
        st_shrink(st, 1);
        return 1;
    }
    return dispense_armor(s, st) && !stack_empty(st);
}

/* BehaviorDispenseOptional for Items.FLINT_AND_STEEL */
static int dispense_flint_and_steel(const Src *s, ItemStack *st) {
    World *w = s->w;
    int ox, oy, oz;
    src_offset(s, &ox, &oy, &oz);
    if (world_is_air(w, ox, oy, oz)) {
        world_set_state(w, ox, oy, oz, block_by_id(ID_FIRE)->default_state, SET_DEFAULT);
        if (st_attempt_damage(st, 1, &w->rand)) st_clear(st);
        return 1;
    }
    if (BS_ID(world_get_state(w, ox, oy, oz)) == ID_TNT) {
        const Block *tnt = block_by_id(ID_TNT);
        tnt->cls->on_player_destroy(tnt, w, ox, oy, oz, bs_with(tnt->default_state, &PROP_EXPLODE, 1));
        world_set_air(w, ox, oy, oz);
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ dispenseStack dispatch
 * Returns the world event id for playDispenseSound (1000 / 1001 / 1002 / 1004 / 1018). */
static int dispense_stack(const Src *s, ItemStack *st, int behavior) {
    World *w = s->w;
    Facing f = s->facing;
    double px, py, pz;
    dispense_position(s, &px, &py, &pz);
    int ox, oy, oz;
    src_offset(s, &ox, &oy, &oz);

    switch (behavior) {
    case B_ARROW: case B_TIPPED_ARROW: case B_SPECTRAL_ARROW: {
        Entity *a = arrow_create(w, NULL, behavior == B_SPECTRAL_ARROW ? 2 : 0);
        if (a) {
            entity_set_position(a, px, py, pz);
            if (behavior == B_TIPPED_ARROW) arrow_set_from_item(a, st);
            entity_set_int(a, "arrow.pickup", 1);   /* entityarrow.pickupStatus = EntityArrow.PickupStatus.ALLOWED */
            dispense_projectile(s, a, st, 1.1f, 6.0f);
        }
        return EV_DISPENSE_LAUNCH;
    }
    case B_EGG: case B_SNOWBALL: {
        Entity *p = throwable_create(w, behavior == B_EGG ? "egg" : "snowball", NULL);
        if (p) {
            entity_set_position(p, px, py, pz);
            dispense_projectile(s, p, st, 1.1f, 6.0f);
        }
        return EV_DISPENSE_LAUNCH;
    }
    case B_XP_BOTTLE: {
        Entity *p = throwable_create(w, "xp_bottle", NULL);
        if (p) {
            entity_set_position(p, px, py, pz);
            dispense_projectile(s, p, st, 1.1f * 1.25f, 6.0f * 0.5f);
        }
        return EV_DISPENSE_LAUNCH;
    }
    case B_POTION: {
        Entity *p = throwable_create(w, "potion", NULL);
        if (p) {
            entity_set_position(p, px, py, pz);
            thrown_set_item(p, stack_copy(st));
            dispense_projectile(s, p, st, 1.1f * 1.25f, 6.0f * 0.5f);
        }
        return EV_DISPENSE_LAUNCH;
    }
    case B_SPAWN_EGG: {
        double ex = src_x(s) + (double)FACE_DX[f];
        double ey = (double)((float)(s->y + FACE_DY[f]) + 0.2f);
        double ez = src_z(s) + (double)FACE_DZ[f];
        const Nbt *et = st->tag ? nbt_get(st->tag, "EntityTag") : NULL;
        const char *name = et ? nbt_string(et, "id", NULL) : NULL;
        const char *display = stack_display_name(st);
        if (name) {
            Nbt *tag = NULL;
            if ((et && et->count > 1) || display) {
                tag = nbt_new(TAG_COMPOUND, NULL);
                for (int i = 0; et && i < et->count; i++) {
                    const char *cn = et->children[i]->name;
                    if (!cn || !strcmp(cn, "id")) continue;
                    nbt_add(tag, nbt_clone(et->children[i]));
                }
                if (display) nbt_set_string(tag, "CustomName", display);
                /* keep the world RNG draw ItemMonsterPlacer.spawnCreature makes for the random yaw */
                float yaw = wrap_degrees(jr_next_float(&w->rand) * 360.0f);
                nbt_add(tag, float_list("Rotation", yaw, 0.0f));
            }
            entity_summon_nbt(w, name, ex, ey, ez, tag);
            if (tag) nbt_free(tag);
        }
        st_shrink(st, 1);
        return EV_DISPENSE;
    }
    case B_FIREWORK: {
        double ex = src_x(s) + (double)FACE_DX[f];
        double ey = (double)((float)s->y + 0.2f);
        double ez = src_z(s) + (double)FACE_DZ[f];
        Entity *e = firework_create(w, ex, ey, ez, st);
        if (e) world_add_entity(w, e);
        st_shrink(st, 1);
        return EV_FIREWORK_SHOOT;
    }
    case B_FIRE_CHARGE: {
        double fx = px + (double)((float)FACE_DX[f] * 0.3f);
        double fy = py + (double)((float)FACE_DY[f] * 0.3f);
        double fz = pz + (double)((float)FACE_DZ[f] * 0.3f);
        double ax = jr_next_gaussian(&w->rand) * 0.05 + (double)FACE_DX[f];
        double ay = jr_next_gaussian(&w->rand) * 0.05 + (double)FACE_DY[f];
        double az = jr_next_gaussian(&w->rand) * 0.05 + (double)FACE_DZ[f];
        /* EntitySmallFireball(world, x, y, z, accel) has no shooter and no gaussian spread, unlike
         * fireball_create(); build it from NBT so the acceleration is exactly accel / |accel| * 0.1 */
        double d = sqrt(ax * ax + ay * ay + az * az);
        if (d > 0.0) {
            Nbt *tag = nbt_new(TAG_COMPOUND, NULL);
            nbt_add(tag, double_list("power", ax / d * 0.1, ay / d * 0.1, az / d * 0.1));
            nbt_add(tag, double_list("direction", 0.0, 0.0, 0.0));
            entity_summon_nbt(w, "small_fireball", fx, fy, fz, tag);
            nbt_free(tag);
        }
        st_shrink(st, 1);
        return EV_BLAZE_SHOOT;
    }
    case B_BOAT:
        dispense_boat(s, st);
        return EV_DISPENSE;
    case B_FILLED_BUCKET: {
        int id = st->id == I_LAVA_BUCKET ? ID_FLOWING_LAVA : ID_FLOWING_WATER;
        if (try_place_contained_liquid(w, ox, oy, oz, id)) {
            st_clear(st);
            *st = stack_make(I_BUCKET, 1, 0);
            return EV_DISPENSE;
        }
        default_dispense_stack(s, st);
        return EV_DISPENSE;
    }
    case B_EMPTY_BUCKET: {
        BState bs = world_get_state(w, ox, oy, oz);
        const Material *m = blk_material(bs);
        int fill = 0;
        if (m == &MAT_WATER && bs_get(bs, &PROP_LEVEL15) == 0) fill = I_WATER_BUCKET;
        else if (m == &MAT_LAVA && bs_get(bs, &PROP_LEVEL15) == 0) fill = I_LAVA_BUCKET;
        if (!fill) { default_dispense_stack(s, st); return EV_DISPENSE; }
        world_set_air(w, ox, oy, oz);
        st_shrink(st, 1);
        if (stack_empty(st)) {
            st_clear(st);
            *st = stack_make(fill, 1, 0);
        } else {
            /* addItemStack is applied by the caller through the pending-insert hook below */
            return -fill;    /* negative: "put a <fill> bucket in a free slot, else dispense it" */
        }
        return EV_DISPENSE;
    }
    case B_FLINT_AND_STEEL:
        return dispense_flint_and_steel(s, st) ? EV_DISPENSE : EV_DISPENSE_FAIL;
    case B_DYE: {
        if ((st->damage & 15) == 15) {   /* EnumDyeColor.WHITE == byDyeDamage(15) : bone meal */
            if (block_try_bonemeal(w, ox, oy, oz, &w->rand)) {
                st_shrink(st, 1);
                world_play_event(w, NULL, EV_BONEMEAL, ox, oy, oz, 0);
                return EV_DISPENSE;
            }
            return EV_DISPENSE_FAIL;
        }
        default_dispense_stack(s, st);
        return EV_DISPENSE;
    }
    case B_TNT: {
        entity_spawn_tnt(w, (double)ox + 0.5, (double)oy, (double)oz + 0.5, NULL);
        st_shrink(st, 1);
        return EV_DISPENSE;
    }
    case B_SKULL:
        return dispense_skull(s, st) ? EV_DISPENSE : EV_DISPENSE_FAIL;
    case B_PUMPKIN:
        return dispense_pumpkin(s, st) ? EV_DISPENSE : EV_DISPENSE_FAIL;
    case B_SHULKER_BOX:
        return dispense_shulker_box(s, st) ? EV_DISPENSE : EV_DISPENSE_FAIL;
    case B_ARMOR:
        /* ItemArmor.DISPENSER_BEHAVIOR: dispenseArmor's result empty (no mob, or the last item was put on) -> the
         * default behaviour, which with an empty stack still plays the dispense sound and particles */
        if (!dispense_armor(s, st) || stack_empty(st)) default_dispense_stack(s, st);
        return EV_DISPENSE;
    case B_MINECART: {
        double mx = src_x(s) + (double)FACE_DX[f] * 1.125;
        double my = floor(src_y(s)) + (double)FACE_DY[f];
        double mz = src_z(s) + (double)FACE_DZ[f] * 1.125;
        BState rs = world_get_state(w, ox, oy, oz);
        double dy;
        if (is_rail_state(rs)) {
            dy = rail_ascends(rs) ? 0.6 : 0.1;
        } else if (blk_material(rs) == &MAT_AIR && is_rail_state(world_get_state(w, ox, oy - 1, oz))) {
            BState below = world_get_state(w, ox, oy - 1, oz);
            dy = (f == FACE_DOWN || !rail_ascends(below)) ? -0.9 : -0.4;
        } else {
            default_dispense_stack(s, st);
            return EV_DISPENSE;
        }
        static const char *const CARTS[] = {"minecart", "chest_minecart", "furnace_minecart", "tnt_minecart",
                                            "hopper_minecart", "commandblock_minecart"};
        int idx = st->id == I_CHEST_MINECART ? 1 : st->id == I_FURNACE_MINECART ? 2 : st->id == I_TNT_MINECART ? 3
                : st->id == I_HOPPER_MINECART ? 4 : st->id == I_COMMAND_MINECART ? 5 : 0;
        Nbt *tag = nbt_new(TAG_COMPOUND, NULL);
        nbt_add(tag, float_list("Rotation", 0.0f, 0.0f));
        const char *display = stack_display_name(st);
        if (display) nbt_set_string(tag, "CustomName", display);
        entity_summon_nbt(w, CARTS[idx], mx, my + dy, mz, tag);
        nbt_free(tag);
        st_shrink(st, 1);
        return EV_DISPENSE;
    }
    default:
        default_dispense_stack(s, st);
        return EV_DISPENSE;
    }
}

/* ------------------------------------------------------------------ BlockDispenser.dispense / BlockDropper.dispense */
void block_dispense(World *w, int x, int y, int z, int dropper) {
    if (!w || w->is_remote) return;
    BState state = world_get_state(w, x, y, z);
    int id = BS_ID(state);
    if (id != ID_DISPENSER_ && id != ID_DROPPER_) return;
    tile_fill_loot(w, x, y, z, NULL);   /* TileEntityDispenser.getDispenseSlot -> fillWithLoot(null) */
    Nbt *t = tile_get_or_create(w, x, y, z);
    if (!t) return;

    ItemStack slots[9] = {{0}};
    tile_items_load(t, slots, 9);
    int n = dispense_pick_slot(slots, 9);
    if (n < 0) {
        world_play_event(w, NULL, EV_DISPENSE_FAIL, x, y, z, 0);
        for (int i = 0; i < 9; i++) stack_free(&slots[i]);
        return;
    }

    /* vanilla mutates the stack that is still sitting in slot n and stores the result back afterwards,
     * so keep it in place (TileEntityDispenser.addItemStack must see slot n as occupied). */
    Src s = {w, x, y, z, state, (Facing)bs_get(state, &PROP_FACING)};
    ItemStack *cur = &slots[n];
    int particle_data = FACE_DX[s.facing] + 1 + (FACE_DZ[s.facing] + 1) * 3;

    if (dropper) {
        /* BlockDropper.dispense: push one item into the facing inventory, else the drop behaviour.
         * The inventory branch plays no sound and spawns no particles in 1.12.2. */
        if (stack_empty(cur)) { for (int i = 0; i < 9; i++) stack_free(&slots[i]); return; }
        int ox, oy, oz;
        src_offset(&s, &ox, &oy, &oz);
        Inv dest;
        int side = (int)FACE_OPPOSITE[s.facing];
        if (g_mods_tile_item_slots_hook && g_mods_tile_item_insert_hook && g_mods_tile_item_slots_hook(w, ox, oy, oz, side) >= 0) {
            /* VanillaInventoryCodeHooks.dropperInsertHook, before vanilla's own: a tile entity with an item handler on
             * that side (a Forge machine's IItemHandler, a Lua mod's tile entity with items) is offered the one item,
             * and that is all the dropper does - taken or not, no inventory of vanilla's is looked for, nothing is
             * dropped and no sound is played */
            ItemStack one = stack_copy(cur);
            one.count = 1;
            g_mods_tile_item_insert_hook(w, ox, oy, oz, side, &one, 0);
            if (stack_empty(&one)) st_shrink(cur, 1);
            stack_free(&one);
        } else if (!inv_open(w, ox, oy, oz, &dest)) {
            default_dispense_stack(&s, cur);
            world_play_event(w, NULL, EV_DISPENSE, x, y, z, 0);
            world_play_event(w, NULL, EV_DISPENSE_SMOKE, x, y, z, particle_data);
        } else {
            ItemStack one = stack_copy(cur);
            one.count = 1;
            ItemStack rest = inv_put_all(&dest, one, (int)FACE_OPPOSITE[s.facing]);
            if (stack_empty(&rest)) st_shrink(cur, 1);
            stack_free(&rest);
            inv_close(w, &dest);
        }
    } else {
        int ev = dispense_stack(&s, cur, dispense_behavior_of(cur->id));
        if (ev < 0) {   /* empty bucket that filled but still had siblings: TileEntityDispenser.addItemStack */
            int fill = -ev;
            if (dispenser_add_item(slots, 9, stack_make(fill, 1, 0)) < 0) {
                ItemStack copy = stack_make(fill, 1, 0);
                default_dispense_stack(&s, &copy);
                stack_free(&copy);
            }
            ev = EV_DISPENSE;
        }
        world_play_event(w, NULL, ev, x, y, z, 0);
        world_play_event(w, NULL, EV_DISPENSE_SMOKE, x, y, z, particle_data);
    }

    tile_items_save(w, t, slots, 9);
    tile_dirty(w, x, y, z);
    for (int i = 0; i < 9; i++) stack_free(&slots[i]);
}
