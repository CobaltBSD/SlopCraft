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
 * A behaviour that falls back on a fresh BehaviorDefaultDispenseItem's dispense (a boat or a full bucket that cannot
 * be placed, a minecart without a rail, an empty bucket's filled one with no free slot) plays that one's sound and
 * smoke as well as its own, as vanilla does. The dropper's inventories are TileEntityHopper's (tile_tick.c
 * tile_dropper_insert): block inventories, a beacon's payment slot, chest and hopper minecarts. */
#include "blocks_internal.h"
#include "dispense.h"
#include "crafting.h"
#include "tile_tick.h"
#include "events.h"
#include "entity_internal.h"
#include <stdlib.h>
#include <math.h>
#include <time.h>

/* ------------------------------------------------------------------ externs implemented elsewhere */
void world_update_comparator_output(World *w, int x, int y, int z, const Block *b);   /* world.c */
int  stack_tags_equal(const ItemStack *a, const ItemStack *b);      /* item.c */
int  stack_is_damageable(const ItemStack *s);
/* projectiles.c / mobs_misc.c spawn helpers (declared in entity_internal.h, which block code does not include) */
Entity *arrow_create(World *w, Entity *shooter, int kind);          /* 0 arrow 1 tipped 2 spectral */
void    arrow_set_from_item(Entity *arrow, const ItemStack *st);
void    projectile_shoot(Entity *p, double x, double y, double z, float velocity, float inaccuracy);
Entity *throwable_create(World *w, const char *name, Entity *thrower);
Nbt    *nbt_clone(const Nbt *t);
void    nbt_remove(Nbt *c, const char *name);                       /* entity.c */
void    entity_after_spawn_init(Entity *e);                         /* EntityLiving.onInitialSpawn */
void    living_play_living_sound(Entity *e);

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

/* TileEntityDispenser.RNG is a static new Random(): seeded once, from the clock (seedUniquifier ^ System.nanoTime), so
 * the slot choices differ from one session to the next */
static JRandom *dispenser_rng(void) {
    if (!g_dispenser_rng_ready)
        dispense_seed_rng((int64_t)time(NULL) * 1000000007LL ^ (int64_t)clock() ^ INT64_C(8682522807148012));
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

int (*g_dispense_mod_hook)(World *w, int x, int y, int z, int facing, const ItemStack *st, ItemStack *result,
                           ItemStack *extra);

/* TileEntity.markDirty */
static void tile_dirty(World *w, int x, int y, int z) {
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (c) c->is_modified = 1;
    BState s = world_get_state(w, x, y, z);
    if (BS_ID(s) != 0) world_update_comparator_output(w, x, y, z, bs_block(s));
}

int tile_dropper_insert(World *w, int x, int y, int z, int side, const ItemStack *one);   /* tile_tick.c */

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

static int dispense_particle_data(Facing f) { return FACE_DX[f] + 1 + (FACE_DZ[f] + 1) * 3; }

/* a behaviour's own BehaviorDefaultDispenseItem field: its dispense() is dispenseStack, then the sound and the smoke */
static void nested_default_dispense(const Src *s, ItemStack *st) {
    default_dispense_stack(s, st);
    world_play_event(s->w, NULL, EV_DISPENSE, s->x, s->y, s->z, 0);
    world_play_event(s->w, NULL, EV_DISPENSE_SMOKE, s->x, s->y, s->z, dispense_particle_data(s->facing));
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

/* NBTTagCompound.merge: every tag of src replaces the same-named one of dst, except that two compounds merge */
static void dispense_nbt_merge(Nbt *dst, const Nbt *src) {
    for (int i = 0; i < src->count; i++) {
        const Nbt *c = src->children[i];
        if (!c->name) continue;
        Nbt *dd = nbt_get(dst, c->name);
        if (c->type == TAG_COMPOUND && dd && dd->type == TAG_COMPOUND) { dispense_nbt_merge(dd, c); continue; }
        if (dd) nbt_remove(dst, c->name);
        nbt_add(dst, nbt_clone(c));
    }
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
    if (it && it->mod_handle > 0) {
        /* a mod's ItemArmor: its constructor registers ItemArmor.DISPENSER_BEHAVIOR for it, as vanilla's do */
        ItemStack st = stack_make(id, 1, 0);
        int fl = 0;
        int armor = stack_mod_equip_slot(&st, &fl) >= 0 && (fl & 1);
        stack_free(&st);
        return armor;
    }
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
    if (it && it->mod_handle > 0) {                     /* Forge: Item.getEquipmentSlot first */
        int ms = stack_mod_equip_slot(st, NULL);
        if (ms >= 0) return ms;
    }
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
    else { nested_default_dispense(s, st); return; }
    int type = st->id == I_BOAT_OAK ? 0 : st->id - I_BOAT_SPRUCE + 1;
    Entity *b = boat_create(w, bx, by + dy, bz, type);
    if (!b) return;
    b->rotationYaw = (float)((facing_horizontal_index(f) & 3) * 90);   /* EnumFacing.getHorizontalAngle */
    b->prevRotationYaw = b->rotationYaw;
    world_add_entity(w, b);
    st_shrink(st, 1);
}

double java_math_random(void);   /* entity.c: Math.random */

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
                         2.6f + jr_float_diff(&w->rand) * 0.8f);
        /* World.spawnParticle at Math.random offsets: a server world's shows nothing, and World.rand is not drawn */
        for (int i = 0; i < 8; i++) {
            double rv0 = java_math_random();
            double rv1 = java_math_random();
            double rv2 = java_math_random();
            world_spawn_particle(w, PT_SMOKE_LARGE, (double)x + rv0, (double)y + rv1,
                                 (double)z + rv2, 0, 0, 0, 0);
        }
        return 1;
    }
    if ((not_solid || replaceable) && !m->liquid) world_destroy_block(w, x, y, z, 1);
    world_play_sound(w, NULL, x + 0.5, y + 0.5, z + 0.5,
                     block_id == ID_FLOWING_LAVA ? "item.bucket.empty_lava" : "item.bucket.empty", SC_BLOCKS, 1.0f, 1.0f);
    world_set_state(w, x, y, z, block_by_id(block_id)->default_state, SET_NOTIFY_NEIGHBORS | SET_SEND_TO_CLIENT | SET_NO_OBSERVERS);
    return 1;
}

/* Entity.preventEntitySpawning, which World.checkNoEntityCollision asks: every EntityLivingBase (players and
 * spectators too) but a marker armour stand, boats, minecarts, primed TNT, falling blocks and end crystals - not
 * items, XP orbs, arrows or other projectiles, or hanging entities */
static int prevents_spawning(Entity *e, void *ctx) {
    (void)ctx;
    switch (e->kind) {
    case ENT_PLAYER: case ENT_TNT: case ENT_FALLING_BLOCK: case ENT_VEHICLE: return 1;
    case ENT_OTHER: return entity_is_type(e, "armor_stand") ? e->prevent_spawning : 1;
    case ENT_MISC: return entity_is_type(e, "ender_crystal");
    default: return 0;
    }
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
        Entity *found[4];
        if (world_entities_in_aabb(w, NULL, at, prevents_spawning, NULL, found, 4) > 0) return 0;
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

/* The spawn egg behaviour: ItemMonsterPlacer.spawnCreature(world, getNamedIdFrom(stack), x, y, z) makes only an id
 * that has an egg (EntityList.ENTITY_EGGS) and is an EntityLiving - set at x/y/z with a random yaw from World.rand
 * (head and body too), onInitialSpawn, spawned, its living sound played; then a named stack names it
 * (setCustomNameTag) and applyItemEntityDataToEntity merges the stack's EntityTag over the entity's own NBT and
 * reads it back, keeping its UUID (no player: the ignoreItemEntityData entities, which have no eggs, never get
 * here). */
static void dispense_spawn_egg(World *w, const ItemStack *st, double x, double y, double z) {
    const Nbt *et = st->tag ? nbt_get(st->tag, "EntityTag") : NULL;
    const Nbt *idt = et && et->type == TAG_COMPOUND ? nbt_get(et, "id") : NULL;
    const char *name = idt && idt->type == TAG_STRING && idt->str && idt->str[0] ? idt->str : NULL;
    const EntityType *t = name ? entity_type_by_name(name) : NULL;
    if (!t || (t->flags & ETF_UNKNOWN) || !(t->flags & ETF_LIVING) || !(t->egg_primary || t->egg_secondary) || !t->vt) return;
    Entity *e = entity_create(w, t);
    if (!e) return;
    float yaw = wrap_degrees(jr_next_float(&w->rand) * 360.0f);
    entity_set_location_and_angles(e, x, y, z, yaw, 0.0f);
    if (e->lv) { e->rotationYawHead = yaw; e->renderYawOffset = yaw; }
    entity_after_spawn_init(e);
    world_add_entity(w, e);
    if (e->lv) living_play_living_sound(e);
    const char *display = stack_display_name(st);
    if (display) { free(e->custom_name); e->custom_name = xstrdup(display); }
    if (et->count > 1) {
        Nbt *cur = entity_to_nbt(e, NULL);
        if (!cur) return;
        dispense_nbt_merge(cur, et);
        nbt_set_string(cur, "id", e->type->name);
        nbt_remove(cur, "Passengers");
        Entity *ne = entity_create_from_nbt(w, cur, 1);
        nbt_free(cur);
        if (ne) e->isDead = 1;   /* the entity read back from the merged data replaces it */
    }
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
        dispense_spawn_egg(w, st, ex, ey, ez);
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
        double d = (double)(float)sqrt(ax * ax + ay * ay + az * az);   /* MathHelper.sqrt is a float */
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
        nested_default_dispense(s, st);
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
            nested_default_dispense(s, st);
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
    int particle_data = dispense_particle_data(s.facing);

    if (dropper) {
        /* BlockDropper.dispense: push one item into the facing inventory, else the drop behaviour.
         * The inventory branch plays no sound and spawns no particles in 1.12.2. */
        if (stack_empty(cur)) { for (int i = 0; i < 9; i++) stack_free(&slots[i]); return; }
        int ox, oy, oz;
        src_offset(&s, &ox, &oy, &oz);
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
        } else {
            /* the dispenser's own slots go to NBT first: a comparator the target's markDirty reaches may read them */
            tile_items_save(w, t, slots, 9);
            ItemStack one = stack_copy(cur);
            one.count = 1;
            int r = tile_dropper_insert(w, ox, oy, oz, side, &one);
            stack_free(&one);
            if (r < 0) {
                default_dispense_stack(&s, cur);
                world_play_event(w, NULL, EV_DISPENSE, x, y, z, 0);
                world_play_event(w, NULL, EV_DISPENSE_SMOKE, x, y, z, particle_data);
            } else if (r > 0) {
                st_shrink(cur, 1);
            }
            t = tile_get(w, x, y, z);
            if (!t) { for (int i = 0; i < 9; i++) stack_free(&slots[i]); return; }
        }
    } else {
        ItemStack result = {0}, extra = {0};
        int mod = g_dispense_mod_hook && !stack_empty(cur)
                ? g_dispense_mod_hook(w, x, y, z, (int)s.facing, cur, &result, &extra) : 0;
        int ev = EV_DISPENSE;
        if (mod == 1) {
            /* a behaviour a mod registered (Forge's DispenseFluidContainer): the stack it gives back takes the slot;
             * one it hands the dispenser goes in through TileEntityDispenser.addItemStack while the slot still holds
             * the old stack, else it is dispensed by the behaviour's own BehaviorDefaultDispenseItem */
            if (!stack_empty(&extra)) {
                ItemStack keep = stack_copy(&extra);
                if (dispenser_add_item(slots, 9, extra) < 0) nested_default_dispense(&s, &keep);
                stack_free(&keep);
            }
            stack_free(cur);
            *cur = result;
        } else if (mod == 2) {
            default_dispense_stack(&s, cur);           /* super.dispenseStack: one of it dropped */
        } else if (mod == 3) {
            nested_default_dispense(&s, cur);          /* its BehaviorDefaultDispenseItem's dispense */
        } else {
            ev = dispense_stack(&s, cur, dispense_behavior_of(cur->id));
        }
        if (mod == 2 || mod == 3) { stack_free(&result); stack_free(&extra); }
        if (ev < 0) {   /* empty bucket that filled but still had siblings: TileEntityDispenser.addItemStack */
            int fill = -ev;
            if (dispenser_add_item(slots, 9, stack_make(fill, 1, 0)) < 0) {
                ItemStack copy = stack_make(fill, 1, 0);
                nested_default_dispense(&s, &copy);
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
