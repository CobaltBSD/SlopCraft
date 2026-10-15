/* mobs_passive.c - passive animals: EntityPig, EntityCow, EntityMooshroom, EntitySheep, EntityChicken, EntityRabbit,
 * EntityWolf, EntityOcelot (the rest of the passive mobs are in mobs_passive2.c). */
#include "entity_internal.h"
#include "crafting.h"   /* EntitySheep: CraftingManager.findMatchingResult */
#include "mods.h"   /* Forge's AnimalTameEvent / BabyEntitySpawnEvent (mods agent) */
#include "gen_biome.h"   /* audit: GenBiome snow flag / class for EntityRabbit.getRandomRabbitType */
#include "scoreboard.h"   /* scoreboard teams (commands agent) */

/* item ids */
enum { I_WHEAT = 296, I_CARROT = 391, I_POTATO = 392, I_BEETROOT = 434, I_CARROT_STICK = 398, I_SEEDS = 295, I_MELON_SEEDS = 362,
       I_PUMPKIN_SEEDS = 361, I_BEETROOT_SEEDS = 435, I_FISH = 349, I_BONE = 352, I_BUCKET = 325, I_MILK = 335, I_BOWL = 281,
       I_STEW = 282, I_SHEARS = 359, I_DYE = 351, I_EGG = 344, I_GOLDEN_CARROT = 396, I_SADDLE = 329, I_NAME_TAG = 421 };

static JRandom *R(Entity *e) { return &e->rand; }

static ItemStack *held(Entity *player, int hand) { return living_slot(player, hand ? EQ_OFFHAND : EQ_MAINHAND); }

void player_toss_stack(Player *p, ItemStack st, int trace);   /* gui_inventory.c: EntityPlayer.dropItem(stack, false, trace) */

/* inventory.addItemStackToInventory, else EntityPlayer.dropItem(stack, false): thrown from eye height, pickup delay 40 */
static void give_or_drop(Entity *player, ItemStack st) {
    Player *p = entity_player(player);
    if (p && player_add_item(p, &st) ) { stack_free(&st); return; }
    if (st.count <= 0) { stack_free(&st); return; }
    if (p) player_toss_stack(p, st, 0);
    else world_spawn_item(player->world, player->posX, player->posY, player->posZ, st);
}

/* bucket -> milk style conversion (player.getHeldItem shrink + setHeldItem / add to inventory) */
static void convert_held(Entity *player, int hand, int new_id, int new_damage) {
    ItemStack *st = held(player, hand);
    st->count--;
    if (st->count <= 0) {
        stack_free(st);
        *st = stack_make(new_id, 1, new_damage);
        return;
    }
    give_or_drop(player, stack_make(new_id, 1, new_damage));
}

static void damage_held(Entity *player, int hand, int n) {
    ItemStack *st = held(player, hand);
    stack_damage_item(st, n, player);   /* plays the break effect itself (renderBrokenItemStack) */
    if (st->count <= 0) {
        stack_free(st);
        memset(st, 0, sizeof *st);
    }
}

static AITask *tempt(Entity *e, int pri, double speed, int scared, const int *items, int n) {
    AITask *t = ai_add(e, pri, &AI_TEMPT);
    t->speed = speed;
    t->b1 = scared;
    for (int i = 0; i < n && i < 8; i++) t->items[i] = items[i];
    t->item_count = n;
    return t;
}

static AITask *watch(Entity *e, int pri, const char *type, float dist) {
    AITask *t = ai_add(e, pri, &AI_WATCH_CLOSEST);
    t->type_name = type;
    t->f1 = dist;
    return t;
}

static AITask *wander_avoid(Entity *e, int pri, double speed) {
    AITask *t = ai_add(e, pri, &AI_WANDER);
    t->speed = speed;
    t->b1 = 1;
    return t;
}

static void step(Entity *e, const char *sound, float vol) { entity_play_sound(e, sound, vol, 1.0f); }

static int has_item(const int *items, int n, const ItemStack *s) {
    if (stack_empty(s)) return 0;
    for (int i = 0; i < n; i++) if (items[i] == s->id) return 1;
    return 0;
}

static Entity *make_child_of(Entity *e) {
    Entity *c = entity_create(e->world, e->type);
    return c;
}

/* EntityAnimal.getYOffset (the seat offset when an animal rides a boat / minecart / another mob) */
static double animal_y_offset(Entity *e) { (void)e; return 0.14; }

/* ================================================================== pig */
typedef struct { int saddled, boosting, boost_time, total_boost_time; } PigData;

void pig_set_saddled(Entity *e, int s) { if (entity_is_type(e, "pig")) DATA(e, PigData)->saddled = s; }

static const int PIG_ITEMS[] = {I_CARROT, I_POTATO, I_BEETROOT};

static void pig_construct(Entity *e) {
    ageable_set_size(e, 0.9f, 0.9f);
    living_set_base(e, ATTR_MAX_HEALTH, 10.0);
    living_set_base(e, ATTR_MOVEMENT_SPEED, 0.25);
    e->health = 10.0f;
    ai_add(e, 0, &AI_SWIMMING);
    ai_add(e, 1, &AI_PANIC)->speed = 1.25;
    ai_add(e, 3, &AI_MATE)->speed = 1.0;
    int stick = I_CARROT_STICK;
    tempt(e, 4, 1.2, 0, &stick, 1);
    tempt(e, 4, 1.2, 0, PIG_ITEMS, 3);
    ai_add(e, 5, &AI_FOLLOW_PARENT)->speed = 1.1;
    wander_avoid(e, 6, 1.0);
    watch(e, 7, "player", 6.0f);
    ai_add(e, 8, &AI_LOOK_IDLE);
}

static int pig_can_be_steered(Entity *e) {
    Entity *c = e->passenger_count ? e->passengers[0] : NULL;
    if (!c || c->kind != ENT_PLAYER) return 0;
    const ItemStack *a = entity_equipment(c, EQ_MAINHAND), *b = entity_equipment(c, EQ_OFFHAND);
    return (!stack_empty(a) && a->id == I_CARROT_STICK) || (!stack_empty(b) && b->id == I_CARROT_STICK);
}

static void pig_travel(Entity *e, float s, float v, float f) {
    PigData *d = DATA(e, PigData);
    Entity *rider = e->passenger_count ? e->passengers[0] : NULL;
    if (!rider || !pig_can_be_steered(e)) {
        e->stepHeight = 0.5f;
        e->jumpMovementFactor = 0.02f;
        living_travel(e, s, v, f);
        return;
    }
    e->prevRotationYaw = e->rotationYaw = rider->rotationYaw;
    e->rotationPitch = rider->rotationPitch * 0.5f;
    entity_set_rotation(e, e->rotationYaw, e->rotationPitch);
    e->renderYawOffset = e->rotationYaw;
    e->rotationYawHead = e->rotationYaw;
    e->stepHeight = 1.0f;
    e->jumpMovementFactor = e->landMovementFactor * 0.1f;
    if (d->boosting && d->boost_time++ > d->total_boost_time) d->boosting = 0;
    float f4 = (float)entity_attribute(e, ATTR_MOVEMENT_SPEED) * 0.225f;
    if (d->boosting) f4 += f4 * 1.15f * mh_sin((float)d->boost_time / (float)d->total_boost_time * (float)M_PI);
    e->landMovementFactor = f4;
    living_travel(e, 0.0f, 0.0f, 1.0f);
    e->prevLimbSwingAmount = e->limbSwingAmount;
    double dx = e->posX - e->prevPosX, dz = e->posZ - e->prevPosZ;
    float f5 = (float)sqrt(dx * dx + dz * dz) * 4.0f;
    if (f5 > 1.0f) f5 = 1.0f;
    e->limbSwingAmount += (f5 - e->limbSwingAmount) * 0.4f;
    e->limbSwing += e->limbSwingAmount;
}

int pig_boost(Entity *e) {
    PigData *d = DATA(e, PigData);
    if (d->boosting) return 0;
    d->boosting = 1;
    d->boost_time = 0;
    d->total_boost_time = jr_next_int_n(R(e), 841) + 140;
    return 1;
}

static int pig_interact(Entity *e, Entity *player, int hand) {
    if (animal_process_interact(e, player, hand)) return 1;
    ItemStack *st = held(player, hand);
    PigData *d = DATA(e, PigData);
    if (!stack_empty(st) && st->id == I_NAME_TAG) {
        /* EntityPig.processInteract: itemstack.interactWithEntity, then true whatever the tag did. A named tag is
         * applied by player_interact_entity (combat.c) when this answers 0, which has the same effect; an unnamed one
         * does nothing but still ends the click (audit: it answered 0, so the click went on to the other hand) */
        Nbt *disp = st->tag ? nbt_get(st->tag, "display") : NULL;
        return !(disp && nbt_string(disp, "Name", NULL));
    }
    if (d->saddled && e->passenger_count == 0) { entity_start_riding(player, e, 0); return 1; }
    if (!stack_empty(st) && st->id == I_SADDLE) return 0;
    return 0;
}

static void pig_on_death(Entity *e, const DamageSource *s) {
    living_on_death(e, s);
    if (DATA(e, PigData)->saddled) entity_drop_item(e, stack_make(I_SADDLE, 1, 0), 0.0f);
}

static void pig_lightning(Entity *e, Entity *bolt) {
    (void)bolt;
    if (e->isDead) return;
    Entity *z = entity_create(e->world, entity_type_by_name("zombie_pigman"));
    living_set_slot(z, EQ_MAINHAND, stack_make(283, 1, 0));
    entity_set_location_and_angles(z, e->posX, e->posY, e->posZ, e->rotationYaw, e->rotationPitch);
    z->lv->no_ai = e->lv->no_ai;
    if (e->custom_name) { z->custom_name = xstrdup(e->custom_name); z->custom_name_visible = e->custom_name_visible; }
    world_add_entity(e->world, z);
    entity_set_dead(e);
}

static void pig_read(Entity *e, const Nbt *t) { DATA(e, PigData)->saddled = nbt_int(t, "Saddle", 0) != 0; }
static void pig_write(Entity *e, Nbt *t) { nbt_set_int(t, TAG_BYTE, "Saddle", DATA(e, PigData)->saddled); }
static const char *pig_ambient(Entity *e) { (void)e; return "entity.pig.ambient"; }
static const char *pig_hurt(Entity *e, const DamageSource *s) { (void)e; (void)s; return "entity.pig.hurt"; }
static const char *pig_death(Entity *e) { (void)e; return "entity.pig.death"; }
static void pig_step(Entity *e, int x, int y, int z, BState s) { (void)x; (void)y; (void)z; (void)s; step(e, "entity.pig.step", 0.15f); }
static const char *pig_loot(Entity *e) { (void)e; return "minecraft:entities/pig"; }
static Entity *pig_child(Entity *e, Entity *m) { (void)m; return make_child_of(e); }
static int pig_breeding(Entity *e, const ItemStack *s) { (void)e; return has_item(PIG_ITEMS, 3, s); }
static Entity *first_passenger(Entity *e) { return e->passenger_count ? e->passengers[0] : NULL; }
static int pig_get_int(const Entity *e, const char *k, int *o) {
    const PigData *d = DATA(e, PigData);
    if (!strcmp(k, "pig.saddled")) { *o = d->saddled; return 1; }
    if (!strcmp(k, "pig.boosting")) { *o = d->boosting; return 1; }
    if (!strcmp(k, "pig.boost_time")) { *o = d->boost_time; return 1; }
    if (!strcmp(k, "pig.total_boost_time")) { *o = d->total_boost_time; return 1; }
    return 0;
}

static int pig_set_int(Entity *e, const char *k, int v) {
    PigData *d = DATA(e, PigData);
    if (!strcmp(k, "pig.saddled")) { d->saddled = v != 0; return 1; }
    if (!strcmp(k, "pig.boost_time")) { d->boost_time = v; return 1; }   /* tests */
    /* client: notifyDataManagerChange(BOOST_TIME) starts a boost of that length */
    if (!strcmp(k, "pig.total_boost_time")) { d->boosting = 1; d->boost_time = 0; d->total_boost_time = v; return 1; }
    return 0;
}
const EntityVT PIG_VT = {
    .construct = pig_construct, .travel = pig_travel, .process_interact = pig_interact, .on_death = pig_on_death,
    .on_struck_by_lightning = pig_lightning, .read_nbt = pig_read, .write_nbt = pig_write, .ambient_sound = pig_ambient,
    .hurt_sound = pig_hurt, .death_sound = pig_death, .step_sound = pig_step, .loot_table = pig_loot, .create_child = pig_child,
    .is_breeding_item = pig_breeding, .controlling_passenger = first_passenger, .get_int = pig_get_int, .set_int = pig_set_int,
    .y_offset = animal_y_offset,
};

/* ================================================================== cow / mooshroom */
static void cow_construct(Entity *e) {
    ageable_set_size(e, 0.9f, 1.4f);
    living_set_base(e, ATTR_MAX_HEALTH, 10.0);
    living_set_base(e, ATTR_MOVEMENT_SPEED, (double)0.2f);
    e->health = 10.0f;
    ai_add(e, 0, &AI_SWIMMING);
    ai_add(e, 1, &AI_PANIC)->speed = 2.0;
    ai_add(e, 2, &AI_MATE)->speed = 1.0;
    int wheat = I_WHEAT;
    tempt(e, 3, 1.25, 0, &wheat, 1);
    ai_add(e, 4, &AI_FOLLOW_PARENT)->speed = 1.25;
    wander_avoid(e, 5, 1.0);
    watch(e, 6, "player", 6.0f);
    ai_add(e, 7, &AI_LOOK_IDLE);
}

static int cow_interact(Entity *e, Entity *player, int hand) {
    ItemStack *st = held(player, hand);
    if (!stack_empty(st) && st->id == I_BUCKET && !entity_is_creative(player) && !entity_vt(e)->is_child(e)) {
        entity_play_sound(player, "entity.cow.milk", 1.0f, 1.0f);
        convert_held(player, hand, I_MILK, 0);
        return 1;
    }
    return animal_process_interact(e, player, hand);
}

static const char *cow_ambient(Entity *e) { (void)e; return "entity.cow.ambient"; }
static const char *cow_hurt(Entity *e, const DamageSource *s) { (void)e; (void)s; return "entity.cow.hurt"; }
static const char *cow_death(Entity *e) { (void)e; return "entity.cow.death"; }
static void cow_step(Entity *e, int x, int y, int z, BState s) { (void)x; (void)y; (void)z; (void)s; step(e, "entity.cow.step", 0.15f); }
static float cow_volume(Entity *e) { (void)e; return 0.4f; }
static const char *cow_loot(Entity *e) { (void)e; return "minecraft:entities/cow"; }
static Entity *cow_child(Entity *e, Entity *m) { (void)m; return make_child_of(e); }
static float cow_eye(const Entity *e) { return e->lv && e->lv->growing_age < 0 ? e->height : 1.3f; }

const EntityVT COW_VT = {
    .construct = cow_construct, .process_interact = cow_interact, .ambient_sound = cow_ambient, .hurt_sound = cow_hurt,
    .death_sound = cow_death, .step_sound = cow_step, .sound_volume = cow_volume, .loot_table = cow_loot,
    .create_child = cow_child, .eye_height = cow_eye, .y_offset = animal_y_offset,
};

static int mooshroom_interact(Entity *e, Entity *player, int hand) {
    ItemStack *st = held(player, hand);
    if (!stack_empty(st) && st->id == I_BOWL && ageable_growing_age(e) >= 0 && !entity_is_creative(player)) {
        convert_held(player, hand, I_STEW, 0);
        return 1;
    }
    if (!stack_empty(st) && st->id == I_SHEARS && ageable_growing_age(e) >= 0) {
        entity_set_dead(e);
        /* both sides: the shearing client's own copy draws the puff; the cow, the mushrooms, the shears' wear and the
         * sound are the server's (!world.isRemote) */
        world_spawn_particle(e->world, PT_EXPLOSION_LARGE, e->posX, e->posY + (double)(e->height / 2.0f), e->posZ, 0, 0, 0, 0);
        if (e->world->is_remote) return 1;
        Entity *cow = entity_create(e->world, entity_type_by_name("cow"));
        entity_set_location_and_angles(cow, e->posX, e->posY, e->posZ, e->rotationYaw, e->rotationPitch);
        living_set_health(cow, e->health);
        cow->renderYawOffset = e->renderYawOffset;
        if (e->custom_name) cow->custom_name = xstrdup(e->custom_name);
        world_add_entity(e->world, cow);
        /* new EntityItem(...) + spawnEntity: no setDefaultPickupDelay, so the mushrooms can be picked up at once */
        for (int i = 0; i < 5; i++) {
            Entity *it = entity_spawn_item(e->world, e->posX, e->posY + (double)e->height, e->posZ, stack_make(ID_RED_MUSHROOM, 1, 0));
            if (it) it->pickupDelay = 0;
        }
        damage_held(player, hand, 1);
        entity_play_sound(e, "entity.mooshroom.shear", 1.0f, 1.0f);
        return 1;
    }
    return cow_interact(e, player, hand);
}

static const char *mooshroom_loot(Entity *e) { (void)e; return "minecraft:entities/mushroom_cow"; }
static float mooshroom_path_weight(Entity *e, int x, int y, int z) {
    if (BS_ID(world_get_state(e->world, x, y - 1, z)) == ID_MYCELIUM) return 10.0f;
    return world_light_brightness(e->world, x, y, z) - 0.5f;
}
int living_can_spawn_here_default(Entity *e);
static int mooshroom_can_spawn(Entity *e) {
    World *w = e->world;
    int x = floor_i(e->posX), y = floor_i(e->bb.minY), z = floor_i(e->posZ);
    if (BS_ID(world_get_state(w, x, y - 1, z)) != ID_MYCELIUM) return 0;
    int sky = world_get_light_for(w, LIGHT_SKY, x, y, z), blk = world_get_light_for(w, LIGHT_BLOCK, x, y, z);
    if ((sky > blk ? sky : blk) <= 8) return 0;
    return mooshroom_path_weight(e, x, y, z) >= 0.0f;
}

const EntityVT MOOSHROOM_VT = {
    .construct = cow_construct, .process_interact = mooshroom_interact, .ambient_sound = cow_ambient, .hurt_sound = cow_hurt,
    .death_sound = cow_death, .step_sound = cow_step, .sound_volume = cow_volume, .loot_table = mooshroom_loot,
    .create_child = cow_child, .eye_height = cow_eye, .block_path_weight = mooshroom_path_weight, .can_spawn_here = mooshroom_can_spawn,
    .y_offset = animal_y_offset,
};

/* ================================================================== sheep */
typedef struct { int color, sheared, timer; } SheepData;

void sheep_set_color(Entity *e, int color) { if (entity_is_type(e, "sheep")) DATA(e, SheepData)->color = color & 15; }

static void sheep_construct(Entity *e) {
    ageable_set_size(e, 0.9f, 1.3f);
    living_set_base(e, ATTR_MAX_HEALTH, 8.0);
    living_set_base(e, ATTR_MOVEMENT_SPEED, (double)0.23f);
    e->health = 8.0f;
    ai_add(e, 0, &AI_SWIMMING);
    ai_add(e, 1, &AI_PANIC)->speed = 1.25;
    ai_add(e, 2, &AI_MATE)->speed = 1.0;
    int wheat = I_WHEAT;
    tempt(e, 3, 1.1, 0, &wheat, 1);
    ai_add(e, 4, &AI_FOLLOW_PARENT)->speed = 1.1;
    ai_add(e, 5, &AI_EAT_GRASS);
    wander_avoid(e, 6, 1.0);
    watch(e, 7, "player", 6.0f);
    ai_add(e, 8, &AI_LOOK_IDLE);
}

static void sheep_update_ai(Entity *e) {
    AITask *t = ai_find(e, &AI_EAT_GRASS, 0);
    DATA(e, SheepData)->timer = t ? t->timer : 0;
}

/* EntitySheep.onLivingUpdate's isRemote branch: the head-down timer entity state 10 started runs out */
static void sheep_client_tick(Entity *e) {
    SheepData *d = DATA(e, SheepData);
    d->timer = d->timer > 1 ? d->timer - 1 : 0;
}

/* EntitySheep.handleStatusUpdate(10) on a client: the grass eating animation (EntityAIEatGrass.startExecuting) */
void sheep_handle_status(Entity *e, int state) {
    if (state != 10 || !e->world || !e->world->is_remote || !entity_is_type(e, "sheep") || !e->data) return;
    DATA(e, SheepData)->timer = 40;
}

static const char *const SHEEP_TABLES[16] = {
    "minecraft:entities/sheep/white", "minecraft:entities/sheep/orange", "minecraft:entities/sheep/magenta", "minecraft:entities/sheep/light_blue",
    "minecraft:entities/sheep/yellow", "minecraft:entities/sheep/lime", "minecraft:entities/sheep/pink", "minecraft:entities/sheep/gray",
    "minecraft:entities/sheep/silver", "minecraft:entities/sheep/cyan", "minecraft:entities/sheep/purple", "minecraft:entities/sheep/blue",
    "minecraft:entities/sheep/brown", "minecraft:entities/sheep/green", "minecraft:entities/sheep/red", "minecraft:entities/sheep/black"};

static const char *sheep_loot(Entity *e) {
    SheepData *d = DATA(e, SheepData);
    return d->sheared ? "minecraft:entities/sheep" : SHEEP_TABLES[d->color & 15];
}

static int sheep_interact(Entity *e, Entity *player, int hand) {
    ItemStack *st = held(player, hand);
    SheepData *d = DATA(e, SheepData);
    if (!stack_empty(st) && st->id == I_SHEARS && !d->sheared && !entity_vt(e)->is_child(e)) {
        d->sheared = 1;
        int n = 1 + jr_next_int_n(R(e), 3);
        for (int i = 0; i < n; i++) {
            Entity *it = entity_spawn_item(e->world, e->posX, e->posY + 1.0, e->posZ, stack_make(ID_WOOL, 1, d->color));
            it->pickupDelay = 10;
            it->motionY += (double)(jr_next_float(R(e)) * 0.05f);
            it->motionX += (double)((jr_next_float(R(e)) - jr_next_float(R(e))) * 0.1f);
            it->motionZ += (double)((jr_next_float(R(e)) - jr_next_float(R(e))) * 0.1f);
        }
        damage_held(player, hand, 1);
        entity_play_sound(e, "entity.sheep.shear", 1.0f, 1.0f);
    }
    return animal_process_interact(e, player, hand);
}

static int random_sheep_color(JRandom *r) {
    int n = jr_next_int_n(r, 100);
    if (n < 5) return 15;
    if (n < 10) return 7;
    if (n < 15) return 8;
    if (n < 18) return 12;
    if (jr_next_int_n(r, 500) == 0) return 6;
    return 0;
}

static void sheep_initial(Entity *e, float c) {
    living_on_initial_spawn(e, c);
    DATA(e, SheepData)->color = random_sheep_color(&e->world->rand);
}

static void sheep_eat_bonus(Entity *e) {
    DATA(e, SheepData)->sheared = 0;
    if (entity_vt(e)->is_child(e)) ageable_age_up(e, 60, 0);
}

/* EntitySheep.getDyeColorMixFromParents: the two parents' dye damages in a 2x1 crafting grid through
 * CraftingManager.findMatchingResult (a mod's dye recipes included); a dye result gives the lamb's colour, anything
 * else one parent's at random from the world Random (audit: a fixed table of the vanilla two-dye recipes) */
static int dye_mix(int a, int b, JRandom *r) {
    int da = 15 - a, db = 15 - b;   /* EnumDyeColor.getDyeDamage */
    ItemStack grid[2] = {stack_make(I_DYE, 1, da), stack_make(I_DYE, 1, db)};
    ItemStack out = stack_make(0, 0, 0);
    crafting_find(grid, 2, 1, &out);
    int k = !stack_empty(&out) && out.id == I_DYE ? out.damage : (jr_next_bool(r) ? da : db);
    stack_free(&out);
    stack_free(&grid[0]); stack_free(&grid[1]);
    return 15 - (k < 0 || k > 15 ? 0 : k);   /* EnumDyeColor.byDyeDamage: out of range reads as 0 */
}

static Entity *sheep_child(Entity *e, Entity *mate) {
    Entity *c = make_child_of(e);
    DATA(c, SheepData)->color = dye_mix(DATA(e, SheepData)->color, DATA(mate, SheepData)->color, &e->world->rand);
    return c;
}

static void sheep_read(Entity *e, const Nbt *t) {
    SheepData *d = DATA(e, SheepData);
    d->sheared = nbt_int(t, "Sheared", 0) != 0;
    d->color = (int)nbt_int(t, "Color", 0) & 15;
}
static void sheep_write(Entity *e, Nbt *t) {
    SheepData *d = DATA(e, SheepData);
    nbt_set_int(t, TAG_BYTE, "Sheared", d->sheared);
    nbt_set_int(t, TAG_BYTE, "Color", d->color);
}
static const char *sheep_ambient(Entity *e) { (void)e; return "entity.sheep.ambient"; }
static const char *sheep_hurt(Entity *e, const DamageSource *s) { (void)e; (void)s; return "entity.sheep.hurt"; }
static const char *sheep_death(Entity *e) { (void)e; return "entity.sheep.death"; }
static void sheep_step(Entity *e, int x, int y, int z, BState s) { (void)x; (void)y; (void)z; (void)s; step(e, "entity.sheep.step", 0.15f); }
static float sheep_eye(const Entity *e) { return 0.95f * e->height; }
static int sheep_get_int(const Entity *e, const char *k, int *o) {
    SheepData *d = DATA(e, SheepData);
    if (!strcmp(k, "sheep.color")) { *o = d->color; return 1; }
    if (!strcmp(k, "sheep.sheared")) { *o = d->sheared; return 1; }
    if (!strcmp(k, "sheep.head_rotation_timer")) { *o = d->timer; return 1; }
    return 0;
}

static int sheep_set_int(Entity *e, const char *k, int v) {
    SheepData *d = DATA(e, SheepData);
    if (!strcmp(k, "sheep.color")) { d->color = v & 15; return 1; }
    if (!strcmp(k, "sheep.sheared")) { d->sheared = v != 0; return 1; }
    return 0;
}
const EntityVT SHEEP_VT = {
    .construct = sheep_construct, .update_ai_tasks = sheep_update_ai, .client_tick = sheep_client_tick, .loot_table = sheep_loot,
    .process_interact = sheep_interact,
    .on_initial_spawn = sheep_initial, .eat_grass_bonus = sheep_eat_bonus, .create_child = sheep_child, .read_nbt = sheep_read,
    .write_nbt = sheep_write, .ambient_sound = sheep_ambient, .hurt_sound = sheep_hurt, .death_sound = sheep_death,
    .step_sound = sheep_step, .eye_height = sheep_eye, .get_int = sheep_get_int, .set_int = sheep_set_int, .y_offset = animal_y_offset,
};

/* ================================================================== chicken */
typedef struct { float wing_rotation, dest_pos, o_flap_speed, o_flap, wing_rot_delta; int egg_time, jockey; } ChickenData;
static const int CHICKEN_ITEMS[] = {I_SEEDS, I_MELON_SEEDS, I_PUMPKIN_SEEDS, I_BEETROOT_SEEDS};

static void chicken_construct(Entity *e) {
    ChickenData *d = DATA(e, ChickenData);
    ageable_set_size(e, 0.4f, 0.7f);
    d->wing_rot_delta = 1.0f;
    d->egg_time = jr_next_int_n(R(e), 6000) + 6000;
    set_path_priority(e, PNT_WATER, 0.0f);
    living_set_base(e, ATTR_MAX_HEALTH, 4.0);
    living_set_base(e, ATTR_MOVEMENT_SPEED, 0.25);
    e->health = 4.0f;
    ai_add(e, 0, &AI_SWIMMING);
    ai_add(e, 1, &AI_PANIC)->speed = 1.4;
    ai_add(e, 2, &AI_MATE)->speed = 1.0;
    tempt(e, 3, 1.0, 0, CHICKEN_ITEMS, 4);
    ai_add(e, 4, &AI_FOLLOW_PARENT)->speed = 1.1;
    wander_avoid(e, 5, 1.0);
    watch(e, 6, "player", 6.0f);
    ai_add(e, 7, &AI_LOOK_IDLE);
}

/* EntityChicken.onLivingUpdate after super, both sides: the wing flap (the egg laying is server-only) */
static void chicken_update_flap(Entity *e) {
    ChickenData *d = DATA(e, ChickenData);
    d->o_flap = d->wing_rotation;
    d->o_flap_speed = d->dest_pos;
    d->dest_pos = (float)((double)d->dest_pos + (double)(e->onGround ? -1 : 4) * 0.3);
    d->dest_pos = clampf(d->dest_pos, 0.0f, 1.0f);
    if (!e->onGround && d->wing_rot_delta < 1.0f) d->wing_rot_delta = 1.0f;
    d->wing_rot_delta = (float)((double)d->wing_rot_delta * 0.9);
    if (!e->onGround && e->motionY < 0.0) e->motionY *= 0.6;
    d->wing_rotation += d->wing_rot_delta * 2.0f;
}

static void chicken_living_update(Entity *e) {
    living_on_living_update(e);
    chicken_update_flap(e);
    ChickenData *d = DATA(e, ChickenData);
    if (!(entity_vt(e)->is_child(e) || d->jockey || --d->egg_time > 0)) {
        entity_play_sound(e, "entity.chicken.egg", 1.0f, (jr_next_float(R(e)) - jr_next_float(R(e))) * 0.2f + 1.0f);
        entity_drop_item(e, stack_make(I_EGG, 1, 0), 0.0f);
        d->egg_time = jr_next_int_n(R(e), 6000) + 6000;
    }
}

static void no_fall(Entity *e, float d, float m) { (void)e; (void)d; (void)m; }
static const char *chicken_ambient(Entity *e) { (void)e; return "entity.chicken.ambient"; }
static const char *chicken_hurt(Entity *e, const DamageSource *s) { (void)e; (void)s; return "entity.chicken.hurt"; }
static const char *chicken_death(Entity *e) { (void)e; return "entity.chicken.death"; }
static void chicken_step(Entity *e, int x, int y, int z, BState s) { (void)x; (void)y; (void)z; (void)s; step(e, "entity.chicken.step", 0.15f); }
static const char *chicken_loot(Entity *e) { (void)e; return "minecraft:entities/chicken"; }
static Entity *chicken_child(Entity *e, Entity *m) { (void)m; return make_child_of(e); }
static int chicken_breeding(Entity *e, const ItemStack *s) { (void)e; return has_item(CHICKEN_ITEMS, 4, s); }
int living_experience_default(Entity *e, Entity *player);
static int chicken_exp(Entity *e, Entity *p) { return DATA(e, ChickenData)->jockey ? 10 : living_experience_default(e, p); }
static int chicken_can_despawn(Entity *e) { return DATA(e, ChickenData)->jockey && e->passenger_count == 0; }
static float chicken_eye(const Entity *e) { return e->height; }
static void chicken_read(Entity *e, const Nbt *t) {
    ChickenData *d = DATA(e, ChickenData);
    d->jockey = nbt_int(t, "IsChickenJockey", 0) != 0;
    if (nbt_has(t, "EggLayTime")) d->egg_time = (int)nbt_int(t, "EggLayTime", 0);
}
static void chicken_write(Entity *e, Nbt *t) {
    ChickenData *d = DATA(e, ChickenData);
    nbt_set_int(t, TAG_BYTE, "IsChickenJockey", d->jockey);
    nbt_set_int(t, TAG_INT, "EggLayTime", d->egg_time);
}
static void chicken_update_passenger(Entity *e, Entity *p) {
    entity_update_passenger_default(e, p);
    float s = mh_sin(e->renderYawOffset * RAD), c = mh_cos(e->renderYawOffset * RAD);
    /* entity.getYOffset(): EntityPlayer -0.35 */
    double yoff = p->kind == ENT_PLAYER ? -0.35 : (p->type && entity_vt(p)->y_offset ? entity_vt(p)->y_offset(p) : 0.0);
    entity_set_position(p, e->posX + (double)(0.1f * s), e->posY + (double)(e->height * 0.5f) + yoff + 0.0, e->posZ - (double)(0.1f * c));
    if (p->lv) p->renderYawOffset = e->renderYawOffset;
}
static int chicken_get_float(const Entity *e, const char *k, float *o) {
    ChickenData *d = DATA(e, ChickenData);
    if (!strcmp(k, "chicken.wing_rotation")) { *o = d->wing_rotation; return 1; }
    if (!strcmp(k, "chicken.prev_wing_rotation")) { *o = d->o_flap; return 1; }
    if (!strcmp(k, "chicken.dest_pos")) { *o = d->dest_pos; return 1; }
    if (!strcmp(k, "chicken.prev_dest_pos")) { *o = d->o_flap_speed; return 1; }
    if (!strcmp(k, "chicken.wing_speed")) { *o = d->wing_rot_delta; return 1; }
    return 0;
}
void chicken_set_jockey(Entity *e, int j) { if (entity_is_type(e, "chicken")) DATA(e, ChickenData)->jockey = j; }

const EntityVT CHICKEN_VT = {
    .construct = chicken_construct, .living_update = chicken_living_update, .client_tick = chicken_update_flap, .fall = no_fall,
    .ambient_sound = chicken_ambient,
    .hurt_sound = chicken_hurt, .death_sound = chicken_death, .step_sound = chicken_step, .loot_table = chicken_loot,
    .create_child = chicken_child, .is_breeding_item = chicken_breeding, .experience = chicken_exp, .can_despawn = chicken_can_despawn,
    .eye_height = chicken_eye, .read_nbt = chicken_read, .write_nbt = chicken_write, .update_passenger = chicken_update_passenger,
    .get_float = chicken_get_float, .y_offset = animal_y_offset,
};

/* ================================================================== rabbit */
typedef struct { int type, jump_ticks, jump_duration, was_on_ground, move_type_duration, carrot_ticks, can_jump; double next_jump_speed; } RabbitData;
static const int RABBIT_ITEMS[] = {I_CARROT, I_GOLDEN_CARROT, ID_YELLOW_FLOWER};

/* EntityRabbit.AIAvoidEntity: rabbitType != 99 && super.shouldExecute() (no RNG in the extra test, so it can sit in
 * the entity filter) */
static int rabbit_not_killer(Entity *self, Entity *other) { (void)other; return DATA(self, RabbitData)->type != 99; }
/* instanceof EntityMob: every IMob type except the ones that are not EntityMob subclasses */
static int is_entity_mob(Entity *o) {
    if (!o->type || !(o->type->flags & ETF_MONSTER)) return 0;
    return !(entity_is_type(o, "slime") || entity_is_type(o, "magma_cube") || entity_is_type(o, "ghast") ||
             entity_is_type(o, "shulker") || entity_is_type(o, "ender_dragon"));
}
static int rabbit_avoid_mob(Entity *self, Entity *other) { return rabbit_not_killer(self, other) && is_entity_mob(other); }

/* RabbitMoveHelper.setMoveTo override, called by living_move_to for every moveHelper.setMoveTo (navigator included):
 * in water the speed becomes 1.5, and a positive speed is remembered as nextJumpSpeed */
void rabbit_on_set_move_to(Entity *e, double *speed) {
    if (!entity_is_type(e, "rabbit")) return;
    if (e->inWater) *speed = 1.5;
    if (*speed > 0.0) DATA(e, RabbitData)->next_jump_speed = *speed;
}

/* EntityRabbit.setMovementSpeed */
static void rabbit_set_movement_speed(Entity *e, double d) {
    Living *lv = e->lv;
    lv->nav.speed = d;
    living_move_to(e, lv->move.x, lv->move.y, lv->move.z, d);
}

/* EntityRabbit.AIPanic: EntityAIPanic whose updateTask also calls setMovementSpeed(speed) */
static int rabbit_panic_exec(Entity *e, AITask *t) { return AI_PANIC.should_execute(e, t); }
static int rabbit_panic_cont(Entity *e, AITask *t) { return AI_PANIC.should_continue ? AI_PANIC.should_continue(e, t) : AI_PANIC.should_execute(e, t); }
static void rabbit_panic_start(Entity *e, AITask *t) { if (AI_PANIC.start) AI_PANIC.start(e, t); }
static void rabbit_panic_reset(Entity *e, AITask *t) { if (AI_PANIC.reset) AI_PANIC.reset(e, t); }
static void rabbit_panic_update(Entity *e, AITask *t) {
    if (AI_PANIC.update) AI_PANIC.update(e, t);
    rabbit_set_movement_speed(e, t->speed);
}
static const AITaskClass RABBIT_AI_PANIC = {"Panic", 1, rabbit_panic_exec, rabbit_panic_cont, NULL, rabbit_panic_start, rabbit_panic_reset, rabbit_panic_update};

/* EntityRabbit.AIRaidFarm (EntityAIMoveToBlock(rabbit, 0.7f, 16), mutex 5). Task fields: timer2 runDelay, timer
 * timeoutCounter, timer3 maxStayTicks, b1 wantsToRaid, b2 canRaid, state isAboveDestination, bx/by/bz destinationBlock. */
static int raid_should_move_to(Entity *e, AITask *t, int x, int y, int z) {
    World *w = e->world;
    if (BS_ID(world_get_state(w, x, y, z)) != ID_FARMLAND || !t->b1 || t->b2) return 0;
    BState up = world_get_state(w, x, y + 1, z);
    if (BS_ID(up) != ID_CARROTS || bs_get(up, &PROP_AGE7) < 7) return 0;   /* BlockCarrot.isMaxAge */
    t->b2 = 1;
    return 1;
}
static int raid_search(Entity *e, AITask *t) {
    int bx = floor_i(e->posX), by = floor_i(e->posY), bz = floor_i(e->posZ);
    for (int k = 0; k <= 1; k = k > 0 ? -k : 1 - k) {
        for (int i = 0; i < 16; i++)
            for (int j = 0; j <= i; j = j > 0 ? -j : 1 - j)
                for (int l = j < i && j > -i ? i : 0; l <= i; l = l > 0 ? -l : 1 - l) {
                    int x = bx + j, y = by + k - 1, z = bz + l;
                    if (living_is_within_home(e, x, y, z) && raid_should_move_to(e, t, x, y, z)) { t->bx = x; t->by = y; t->bz = z; return 1; }
                }
        if (k < 0) break;
    }
    return 0;
}
static int raid_exec(Entity *e, AITask *t) {
    if (t->timer2 <= 0) {
        if (!gamerule_bool(e->world, "mobGriefing", 1)) return 0;
        t->b2 = 0;
        t->b1 = 1;   /* wantsToRaid = isCarrotEaten(); wantsToRaid = true; (vanilla overwrites it) */
    }
    if (t->timer2 > 0) { t->timer2--; return 0; }
    t->timer2 = 200 + jr_next_int_n(R(e), 200);
    return raid_search(e, t);
}
static int raid_cont(Entity *e, AITask *t) {
    return t->b2 && t->timer >= -t->timer3 && t->timer <= 1200 && raid_should_move_to(e, t, t->bx, t->by, t->bz);
}
static void raid_start(Entity *e, AITask *t) {
    nav_try_move_to_xyz(e, (double)t->bx + 0.5, t->by + 1, (double)t->bz + 0.5, t->speed);
    t->timer = 0;
    t->timer3 = jr_next_int_n(R(e), jr_next_int_n(R(e), 1200) + 1200) + 1200;
}
static void raid_update(Entity *e, AITask *t) {
    if (entity_dist_sq_xyz(e, t->bx + 0.5, t->by + 1.5, t->bz + 0.5) > 1.0) {
        t->state = 0;
        if (++t->timer % 40 == 0) nav_try_move_to_xyz(e, (double)t->bx + 0.5, t->by + 1, (double)t->bz + 0.5, t->speed);
    } else {
        t->state = 1;
        t->timer--;
    }
    const EntityVT *vt = entity_vt(e);
    living_look_at(e, (double)t->bx + 0.5, t->by + 1, (double)t->bz + 0.5, 10.0f, (float)(vt->vertical_face_speed ? vt->vertical_face_speed(e) : 40));
    if (!t->state) return;
    World *w = e->world;
    int x = t->bx, y = t->by + 1, z = t->bz;
    BState s = world_get_state(w, x, y, z);
    if (t->b2 && BS_ID(s) == ID_CARROTS) {
        int age = bs_get(s, &PROP_AGE7);
        if (age == 0) {
            world_set_state(w, x, y, z, block_by_id(ID_AIR)->default_state, 2);
            world_destroy_block(w, x, y, z, 1);   /* already air: no drop, no effect */
        } else {
            world_set_state(w, x, y, z, bs_with(s, &PROP_AGE7, age - 1), 2);
            world_play_event(w, NULL, 2001, x, y, z, ID_CARROTS | (age << 12));
        }
        /* EntityRabbit.createEatingParticles */
        float px = jr_next_float(R(e)), py = jr_next_float(R(e)), pz = jr_next_float(R(e));
        world_spawn_particle(w, PT_BLOCK_DUST, e->posX + (double)(px * e->width * 2.0f) - (double)e->width, e->posY + 0.5 + (double)(py * e->height),
                             e->posZ + (double)(pz * e->width * 2.0f) - (double)e->width, 0.0, 0.0, 0.0, ID_CARROTS | (7 << 12));
        DATA(e, RabbitData)->carrot_ticks = 40;
    }
    t->b2 = 0;
    t->timer2 = 10;
}
static const AITaskClass RABBIT_AI_RAID_FARM = {"RaidFarm", 5, raid_exec, raid_cont, NULL, raid_start, NULL, raid_update};

static void rabbit_set_type(Entity *e, int n);

static void rabbit_construct(Entity *e) {
    ageable_set_size(e, 0.4f, 0.5f);
    living_set_base(e, ATTR_MAX_HEALTH, 3.0);
    living_set_base(e, ATTR_MOVEMENT_SPEED, (double)0.3f);
    e->health = 3.0f;
    ai_add(e, 1, &AI_SWIMMING);
    ai_add(e, 1, &RABBIT_AI_PANIC)->speed = 2.2;
    ai_add(e, 2, &AI_MATE)->speed = 0.8;
    int a = I_CARROT, b = I_GOLDEN_CARROT, c = ID_YELLOW_FLOWER;
    tempt(e, 3, 1.0, 0, &a, 1);
    tempt(e, 3, 1.0, 0, &b, 1);
    tempt(e, 3, 1.0, 0, &c, 1);
    AITask *t = ai_add(e, 4, &AI_AVOID_ENTITY); t->type_name = "player"; t->f1 = 8.0f; t->speed = 2.2; t->speed2 = 2.2; t->pred = rabbit_not_killer;
    t = ai_add(e, 4, &AI_AVOID_ENTITY); t->type_name = "wolf"; t->f1 = 10.0f; t->speed = 2.2; t->speed2 = 2.2; t->pred = rabbit_not_killer;
    t = ai_add(e, 4, &AI_AVOID_ENTITY); t->type_name = "*mob"; t->f1 = 4.0f; t->speed = 2.2; t->speed2 = 2.2; t->pred = rabbit_avoid_mob;
    ai_add(e, 5, &RABBIT_AI_RAID_FARM)->speed = (double)0.7f;
    wander_avoid(e, 6, 0.6);
    watch(e, 11, "player", 10.0f);
    rabbit_set_movement_speed(e, 0.0);
}

static float rabbit_jump_motion(Entity *e) {
    Living *lv = e->lv;
    if (e->collidedHorizontally || (lv->move.action == MOVE_TO && lv->move.y > e->posY + 0.5)) return 0.5f;
    Path *p = lv->nav.path;
    if (p && p->index < p->length) {
        Vec3d v = path_vector_at(p, e, p->index);
        if (v.y > e->posY + 0.5) return 0.5f;
    }
    return lv->move.speed <= 0.6 ? 0.2f : 0.3f;
}

static void rabbit_jump(Entity *e) {
    living_jump(e);
    double sp = e->lv->move.speed;
    if (sp > 0.0 && e->motionX * e->motionX + e->motionZ * e->motionZ < 0.010000000000000002) entity_move_relative(e, 0.0f, 0.0f, 1.0f, 0.1f);
    /* setEntityState(1): the clients' handleStatusUpdate(1) makes the running particles from their own copy's Random
     * and restarts the hop animation (rabbit_handle_status). A WorldServer only sends the state, so this copy draws
     * nothing for them; its jump counters are startJumping's alone (EntityRabbit.jump leaves them be). */
    if (e->world && !e->world->is_remote) world_set_entity_state(e, 1);
}

static void rabbit_set_jumping(Entity *e, int j) {
    e->isJumping = j;
    if (j) entity_play_sound(e, "entity.rabbit.jump", entity_vt(e)->sound_volume(e), ((jr_next_float(R(e)) - jr_next_float(R(e))) * 0.2f + 1.0f) * 0.8f);
}

static void rabbit_start_jumping(Entity *e) {
    rabbit_set_jumping(e, 1);
    RabbitData *d = DATA(e, RabbitData);
    d->jump_duration = 10;
    d->jump_ticks = 0;
}

static void rabbit_jump_helper(Entity *e) {
    Living *lv = e->lv;
    if (lv->jump_flag) { rabbit_start_jumping(e); lv->jump_flag = 0; }
}

static void rabbit_move_helper(Entity *e) {
    Living *lv = e->lv;
    RabbitData *d = DATA(e, RabbitData);
    if (e->onGround && !e->isJumping && !lv->jump_flag) rabbit_set_movement_speed(e, 0.0);
    else if (lv->move.action == MOVE_TO) rabbit_set_movement_speed(e, d->next_jump_speed);
    living_move_helper_default(e);
}

static void rabbit_update_ai(Entity *e) {
    RabbitData *d = DATA(e, RabbitData);
    Living *lv = e->lv;
    if (d->move_type_duration > 0) d->move_type_duration--;
    if (d->carrot_ticks > 0) {
        d->carrot_ticks -= jr_next_int_n(R(e), 3);
        if (d->carrot_ticks < 0) d->carrot_ticks = 0;
    }
    if (e->onGround) {
        if (!d->was_on_ground) {
            rabbit_set_jumping(e, 0);
            d->move_type_duration = lv->move.speed < 2.2 ? 10 : 1;
            d->can_jump = 0;
        }
        Entity *tg = lv->attack_target;
        if (d->type == 99 && d->move_type_duration == 0 && tg && entity_dist_sq(e, tg) < 16.0) {
            e->rotationYaw = (float)(mh_atan2(tg->posZ - e->posZ, tg->posX - e->posX) * 57.2957763671875) - 90.0f;
            living_move_to(e, tg->posX, tg->posY, tg->posZ, lv->move.speed);
            rabbit_start_jumping(e);
            d->was_on_ground = 1;
        }
        if (!lv->jump_flag) {
            if (lv->move.action == MOVE_TO && d->move_type_duration == 0) {
                Vec3d v = v3d(lv->move.x, lv->move.y, lv->move.z);
                Path *p = lv->nav.path;
                if (p && p->index < p->length) v = path_vector_at(p, e, p->index);
                e->rotationYaw = (float)(mh_atan2(v.z - e->posZ, v.x - e->posX) * 57.2957763671875) - 90.0f;
                rabbit_start_jumping(e);
            }
        } else if (!d->can_jump) {
            d->can_jump = 1;
        }
    }
    d->was_on_ground = e->onGround;
}

/* EntityRabbit.onLivingUpdate after super, both sides: the hop animation's tick count */
static void rabbit_update_jump(Entity *e) {
    RabbitData *d = DATA(e, RabbitData);
    if (d->jump_ticks != d->jump_duration) d->jump_ticks++;
    else if (d->jump_duration != 0) { d->jump_ticks = 0; d->jump_duration = 0; rabbit_set_jumping(e, 0); }
}

static void rabbit_living_update(Entity *e) {
    living_on_living_update(e);
    rabbit_update_jump(e);
}

/* EntityRabbit.handleStatusUpdate(1) on a client: createRunningParticles from this copy's Random, then a hop starts */
void rabbit_handle_status(Entity *e, int state) {
    if (state != 1 || !e->world || !e->world->is_remote || !entity_is_type(e, "rabbit") || !e->data) return;
    entity_create_running_particles(e);
    RabbitData *d = DATA(e, RabbitData);
    d->jump_duration = 10;
    d->jump_ticks = 0;
}

static int rabbit_attack_as_mob(Entity *e, Entity *t) {
    DamageSource s = ds_mob(e);
    if (DATA(e, RabbitData)->type == 99) {
        entity_play_sound(e, "entity.rabbit.attack", 1.0f, (jr_next_float(R(e)) - jr_next_float(R(e))) * 0.2f + 1.0f);
        return entity_attack_from(t, &s, 8.0f);
    }
    return entity_attack_from(t, &s, 3.0f);
}

static void rabbit_set_type(Entity *e, int n) {
    RabbitData *d = DATA(e, RabbitData);
    if (n == 99 && d->type != 99) {
        living_set_base(e, ATTR_ARMOR, 8.0);
        AITask *t = ai_add(e, 4, &AI_ATTACK_MELEE); t->speed = 1.4; t->b1 = 1; t->f1 = 4.0f;   /* AIEvilAttack reach 4 + width */
        ai_add_target(e, 1, &AI_HURT_BY_TARGET)->b1 = 1;   /* EntityAIHurtByTarget: super(creature, checkSight = true) */
        t = ai_add_target(e, 2, &AI_NEAREST_ATTACKABLE_TARGET); t->type_name = "player"; t->b1 = 1;
        t = ai_add_target(e, 2, &AI_NEAREST_ATTACKABLE_TARGET); t->type_name = "wolf"; t->b1 = 1;
        /* !hasCustomName(): an empty name counts as none; the server-side I18n is always en_us */
        if (!e->custom_name || !e->custom_name[0]) { free(e->custom_name); e->custom_name = xstrdup("The Killer Bunny"); }
    }
    d->type = n;
}

/* EntityRabbit.getRandomRabbitType: Biome.isSnowyBiome() (enableSnow) -> white / salt-and-pepper, BiomeDesert -> gold */
static int random_rabbit_type(Entity *e) {
    int biome = world_get_biome(e->world, floor_i(e->posX), floor_i(e->posZ));
    int n = jr_next_int_n(R(e), 100);
    gen_biomes_init();
    const GenBiome *b = biome_get(biome);
    if (b && b->snow) return n < 80 ? 1 : 3;
    if (b && b->cls == BC_DESERT) return 4;
    return n < 50 ? 0 : (n < 90 ? 5 : 2);
}

/* EntityRabbit.onInitialSpawn: the first rabbit of a spawner pack stores its type as RabbitTypeData
 * (entity_spawn_group); the others copy it and are spawned as babies. Null data (summon, spawn egg ...) rolls. */
static void rabbit_initial(Entity *e, float c) {
    living_on_initial_spawn(e, c);
    int n = random_rabbit_type(e), baby = 0;
    SpawnGroupData *g = entity_spawn_group();
    if (g && g->kind == SGD_RABBIT) { n = g->value; baby = 1; }
    else if (g) { g->kind = SGD_RABBIT; g->value = n; }
    rabbit_set_type(e, n);
    if (baby) ageable_set_growing_age(e, -24000);
}

static Entity *rabbit_child(Entity *e, Entity *mate) {
    Entity *c = make_child_of(e);
    int n = random_rabbit_type(e);
    if (jr_next_int_n(R(e), 20) != 0) n = mate && entity_is_type(mate, "rabbit") && jr_next_bool(R(e)) ? DATA(mate, RabbitData)->type : DATA(e, RabbitData)->type;
    rabbit_set_type(c, n);
    return c;
}

static void rabbit_read(Entity *e, const Nbt *t) {
    rabbit_set_type(e, (int)nbt_int(t, "RabbitType", 0));
    DATA(e, RabbitData)->carrot_ticks = (int)nbt_int(t, "MoreCarrotTicks", 0);
}
static void rabbit_write(Entity *e, Nbt *t) {
    nbt_set_int(t, TAG_INT, "RabbitType", DATA(e, RabbitData)->type);
    nbt_set_int(t, TAG_INT, "MoreCarrotTicks", DATA(e, RabbitData)->carrot_ticks);
}
static const char *rabbit_ambient(Entity *e) { (void)e; return "entity.rabbit.ambient"; }
static const char *rabbit_hurt(Entity *e, const DamageSource *s) { (void)e; (void)s; return "entity.rabbit.hurt"; }
static const char *rabbit_death(Entity *e) { (void)e; return "entity.rabbit.death"; }
static const char *rabbit_loot(Entity *e) { (void)e; return "minecraft:entities/rabbit"; }
static int rabbit_breeding(Entity *e, const ItemStack *s) { (void)e; return has_item(RABBIT_ITEMS, 3, s); }
static int rabbit_get_int(const Entity *e, const char *k, int *o) {
    RabbitData *d = DATA(e, RabbitData);
    if (!strcmp(k, "rabbit.type")) { *o = d->type; return 1; }
    if (!strcmp(k, "rabbit.jump_ticks")) { *o = d->jump_ticks; return 1; }
    if (!strcmp(k, "rabbit.jump_duration")) { *o = d->jump_duration; return 1; }
    return 0;
}

static int rabbit_get_float(const Entity *e, const char *k, float *o) {
    if (!strcmp(k, "rabbit.next_jump_speed")) { *o = (float)DATA(e, RabbitData)->next_jump_speed; return 1; }
    return 0;
}

static int rabbit_set_int(Entity *e, const char *k, int v) {
    if (!strcmp(k, "rabbit.type")) { rabbit_set_type(e, v); return 1; }
    return 0;
}
const EntityVT RABBIT_VT = {
    .construct = rabbit_construct, .jump_motion = rabbit_jump_motion, .jump = rabbit_jump, .jump_helper = rabbit_jump_helper,
    .move_helper = rabbit_move_helper, .update_ai_tasks = rabbit_update_ai, .living_update = rabbit_living_update,
    .client_tick = rabbit_update_jump,
    .attack_entity_as_mob = rabbit_attack_as_mob, .on_initial_spawn = rabbit_initial, .create_child = rabbit_child,
    .read_nbt = rabbit_read, .write_nbt = rabbit_write, .ambient_sound = rabbit_ambient, .hurt_sound = rabbit_hurt,
    .death_sound = rabbit_death, .loot_table = rabbit_loot, .is_breeding_item = rabbit_breeding, .get_int = rabbit_get_int, .set_int = rabbit_set_int,
    .get_float = rabbit_get_float,
    .y_offset = animal_y_offset,
};

/* ================================================================== wolf */
typedef struct { int angry, collar, begging, is_wet, is_shaking; float head_course, head_course_old, shake, prev_shake, data_health; } WolfData;

static int is_wolf_meat(const ItemStack *s) {
    if (stack_empty(s)) return 0;
    switch (s->id) { case 319: case 320: case 363: case 364: case 365: case 366: case 367: case 411: case 412: case 423: case 424: return 1; }
    return 0;
}

void wolf_set_begging(Entity *e, int b) { if (entity_is_type(e, "wolf")) DATA(e, WolfData)->begging = b; }

/* EntityWolf.AIAvoidEntity<EntityLlama>(24, 1.5, 1.5): the base task (no extra predicate) runs first, including its
 * flee path; only then is the chosen llama tested: !isTamed() && llama.getStrength() >= rand.nextInt(5). start and
 * update also clear the attack target. */
static int wolf_avoid_exec(Entity *e, AITask *t) {
    if (!AI_AVOID_ENTITY.should_execute(e, t)) return 0;
    return !e->lv->tamed && entity_get_int(t->target, "llama.strength", 0) >= jr_next_int_n(R(e), 5);
}
static int wolf_avoid_cont(Entity *e, AITask *t) { return AI_AVOID_ENTITY.should_continue ? AI_AVOID_ENTITY.should_continue(e, t) : wolf_avoid_exec(e, t); }
static void wolf_avoid_start(Entity *e, AITask *t) { entity_vt(e)->set_attack_target(e, NULL); if (AI_AVOID_ENTITY.start) AI_AVOID_ENTITY.start(e, t); }
static void wolf_avoid_reset(Entity *e, AITask *t) { if (AI_AVOID_ENTITY.reset) AI_AVOID_ENTITY.reset(e, t); }
static void wolf_avoid_update(Entity *e, AITask *t) { entity_vt(e)->set_attack_target(e, NULL); if (AI_AVOID_ENTITY.update) AI_AVOID_ENTITY.update(e, t); }
static const AITaskClass WOLF_AI_AVOID_LLAMA = {"AvoidEntity", 1, wolf_avoid_exec, wolf_avoid_cont, NULL, wolf_avoid_start, wolf_avoid_reset, wolf_avoid_update};

static int wolf_target_prey(Entity *self, Entity *other) { (void)self; return entity_is_type(other, "sheep") || entity_is_type(other, "rabbit"); }

static void wolf_setup_tamed(Entity *e) {
    living_set_base(e, ATTR_MAX_HEALTH, e->lv->tamed ? 20.0 : 8.0);
    living_set_base(e, ATTR_ATTACK_DAMAGE, 4.0);
}

static void wolf_construct(Entity *e) {
    WolfData *d = DATA(e, WolfData);
    ageable_set_size(e, 0.6f, 0.85f);
    d->collar = 14;   /* EnumDyeColor.RED metadata */
    living_set_base(e, ATTR_MOVEMENT_SPEED, (double)0.3f);
    living_set_base(e, ATTR_MAX_HEALTH, 8.0);
    living_register_attr(e, ATTR_ATTACK_DAMAGE, 2.0);
    e->health = 8.0f;
    wolf_setup_tamed(e);
    e->health = 8.0f;
    /* entityInit registers DATA_HEALTH_ID with getHealth() while HEALTH still holds its registered 1.0f; it follows the
     * real health from the first updateAITasks on (never for NoAI wolves: their tail stays low) */
    d->data_health = 1.0f;
    ai_add(e, 1, &AI_SWIMMING);
    ai_add(e, 2, &AI_SIT);
    AITask *t = ai_add(e, 3, &WOLF_AI_AVOID_LLAMA); t->type_name = "llama"; t->f1 = 24.0f; t->speed = 1.5; t->speed2 = 1.5;
    ai_add(e, 4, &AI_LEAP_AT_TARGET)->f1 = 0.4f;
    t = ai_add(e, 5, &AI_ATTACK_MELEE); t->speed = 1.0; t->b1 = 1;
    t = ai_add(e, 6, &AI_FOLLOW_OWNER); t->speed = 1.0; t->f1 = 10.0f; t->f2 = 2.0f;
    ai_add(e, 7, &AI_MATE)->speed = 1.0;
    wander_avoid(e, 8, 1.0);
    ai_add(e, 9, &AI_BEG)->f1 = 8.0f;
    watch(e, 10, "player", 8.0f);
    ai_add(e, 10, &AI_LOOK_IDLE);
    ai_add_target(e, 1, &AI_OWNER_HURT_BY_TARGET);
    ai_add_target(e, 2, &AI_OWNER_HURT_TARGET);
    t = ai_add_target(e, 3, &AI_HURT_BY_TARGET); t->i1 = 1; t->b1 = 1;   /* (this, true): calls for help; checkSight true */
    t = ai_add_target(e, 4, &AI_TARGET_NON_TAMED); t->type_name = "*animal"; t->pred = wolf_target_prey;
    t = ai_add_target(e, 5, &AI_NEAREST_ATTACKABLE_TARGET); t->type_name = "*skeleton";
}

static void wolf_set_attack_target(Entity *e, Entity *t) {
    living_set_attack_target(e, t);
    WolfData *d = DATA(e, WolfData);
    if (!t) d->angry = 0;
    else if (!e->lv->tamed) d->angry = 1;
}

static void wolf_update_ai(Entity *e) { DATA(e, WolfData)->data_health = e->health; }

static void wolf_living_update(Entity *e) {
    living_on_living_update(e);
    WolfData *d = DATA(e, WolfData);
    if (d->is_wet && !d->is_shaking && nav_no_path(e) && e->onGround) {
        d->is_shaking = 1;
        d->shake = d->prev_shake = 0.0f;
        world_set_entity_state(e, 8);   /* the clients start shaking too (wolf_handle_status) */
    }
    if (!e->lv->attack_target && d->angry) d->angry = 0;
}

/* EntityWolf.handleStatusUpdate(8) on a client: the shake starts */
void wolf_handle_status(Entity *e, int state) {
    if (state != 8 || !e->world || !e->world->is_remote || !entity_is_type(e, "wolf") || !e->data) return;
    WolfData *d = DATA(e, WolfData);
    d->is_shaking = 1;
    d->shake = d->prev_shake = 0.0f;
}

/* EntityWolf.onUpdate after super.onUpdate, both sides: the begging head tilt and the shake after a swim, with the
 * shake's splashes from each copy's own Random (only the client's world draws them) */
static void wolf_update_animation(Entity *e) {
    WolfData *d = DATA(e, WolfData);
    d->head_course_old = d->head_course;
    d->head_course += ((d->begging ? 1.0f : 0.0f) - d->head_course) * 0.4f;
    if (entity_is_wet(e)) {
        d->is_wet = 1;
        d->is_shaking = 0;
        d->shake = d->prev_shake = 0.0f;
    } else if ((d->is_wet || d->is_shaking) && d->is_shaking) {
        if (d->shake == 0.0f) entity_play_sound(e, "entity.wolf.shake", 0.4f, (jr_next_float(R(e)) - jr_next_float(R(e))) * 0.2f + 1.0f);
        d->prev_shake = d->shake;
        d->shake += 0.05f;
        if (d->prev_shake >= 2.0f) { d->is_wet = d->is_shaking = 0; d->prev_shake = d->shake = 0.0f; }
        if (d->shake > 0.4f) {
            float fy = (float)e->bb.minY;
            int n = (int)(mh_sin((d->shake - 0.4f) * (float)M_PI) * 7.0f);
            for (int i = 0; i < n; i++) {
                float a = (jr_next_float(R(e)) * 2.0f - 1.0f) * e->width * 0.5f, b = (jr_next_float(R(e)) * 2.0f - 1.0f) * e->width * 0.5f;
                world_spawn_particle(e->world, PT_WATER_SPLASH, e->posX + a, (double)(fy + 0.8f), e->posZ + b, e->motionX, e->motionY, e->motionZ, 0);
            }
        }
    }
}

static void wolf_tick(Entity *e) {
    living_tick(e);
    if (e->isDead) return;
    wolf_update_animation(e);
}

static int wolf_attack_from(Entity *e, const DamageSource *s, float f) {
    if (entity_invulnerable_to(e, s)) return 0;
    e->lv->ai_sit_flag = 0;
    Entity *src = s->source;
    if (src && src->kind != ENT_PLAYER && src->kind != ENT_ARROW) f = (f + 1.0f) / 2.0f;
    return living_attack_from(e, s, f);
}

static int wolf_attack_as_mob(Entity *e, Entity *t) {
    DamageSource s = ds_mob(e);
    int ok = entity_attack_from(t, &s, (float)(int)entity_attribute(e, ATTR_ATTACK_DAMAGE));
    if (ok && entity_is_living(t)) combat_apply_thorns(t, e);
    return ok;
}

static int wolf_interact(Entity *e, Entity *player, int hand) {
    ItemStack *st = held(player, hand);
    WolfData *d = DATA(e, WolfData);
    Living *lv = e->lv;
    if (lv->tamed) {
        if (!stack_empty(st)) {
            const Item *it = item_by_id(st->id);
            if (it && it->kind == ITEM_FOOD) {
                if (is_wolf_meat(st) && d->data_health < 20.0f) {
                    int heal = it->food_amount;
                    if (!entity_is_creative(player)) { st->count--; if (st->count <= 0) { stack_free(st); memset(st, 0, sizeof *st); } }
                    living_heal(e, (float)heal);
                    return 1;
                }
            } else if (st->id == I_DYE) {
                int color = 15 - (st->damage & 15);
                if (color != d->collar) {
                    d->collar = color;
                    if (!entity_is_creative(player)) { st->count--; if (st->count <= 0) { stack_free(st); memset(st, 0, sizeof *st); } }
                    return 1;
                }
            }
        }
        if (tameable_owner(e) == player && !is_wolf_meat(st)) {
            lv->ai_sit_flag = !lv->sitting;
            e->isJumping = 0;
            nav_clear(e);
            wolf_set_attack_target(e, NULL);
        }
    } else if (!stack_empty(st) && st->id == I_BONE && !d->angry) {
        if (!entity_is_creative(player)) { st->count--; if (st->count <= 0) { stack_free(st); memset(st, 0, sizeof *st); } }
        /* [particles] the roll, the taming and its hearts or smoke are the server's (!world.isRemote): a client's copy
         * only eats the bone, and shows the result when status 7 / 6 arrives */
        if (e->world->is_remote) return 1;
        if (jr_next_int_n(R(e), 3) == 0 && mods_event_animal_tame(e, player)) {   /* Forge: AnimalTameEvent */
            tameable_set_tamed_by(e, player);
            nav_clear(e);
            wolf_set_attack_target(e, NULL);
            lv->ai_sit_flag = 1;
            living_set_health(e, 20.0f);
            tameable_play_tame_effect(e, 1);
        } else {
            tameable_play_tame_effect(e, 0);
        }
        return 1;
    }
    return animal_process_interact(e, player, hand);
}

static const char *wolf_ambient(Entity *e) {
    WolfData *d = DATA(e, WolfData);
    if (d->angry) return "entity.wolf.growl";
    if (jr_next_int_n(R(e), 3) == 0) return e->lv->tamed && d->data_health < 10.0f ? "entity.wolf.whine" : "entity.wolf.pant";
    return "entity.wolf.ambient";
}
static const char *wolf_hurt(Entity *e, const DamageSource *s) { (void)e; (void)s; return "entity.wolf.hurt"; }
static const char *wolf_death(Entity *e) { (void)e; return "entity.wolf.death"; }
static void wolf_step(Entity *e, int x, int y, int z, BState s) { (void)x; (void)y; (void)z; (void)s; step(e, "entity.wolf.step", 0.15f); }
static float wolf_volume(Entity *e) { (void)e; return 0.4f; }
static const char *wolf_loot(Entity *e) { (void)e; return "minecraft:entities/wolf"; }
static float wolf_eye(const Entity *e) { return e->height * 0.8f; }
static int wolf_vface(Entity *e) { return e->lv->sitting ? 20 : 40; }
static int wolf_breeding(Entity *e, const ItemStack *s) { (void)e; return is_wolf_meat(s); }
static int wolf_max_spawned(Entity *e) { (void)e; return 8; }
/* EntityWolf.canBeLeashedTo: !isAngry() && EntityTameable's !getLeashed() (checked by the caller) */
static int wolf_can_leash(Entity *e, Entity *player) { (void)player; return !DATA(e, WolfData)->angry; }
static Entity *wolf_child(Entity *e, Entity *m) {
    (void)m;
    Entity *c = make_child_of(e);
    if (e->lv->has_owner) {
        c->lv->owner_most = e->lv->owner_most; c->lv->owner_least = e->lv->owner_least; c->lv->has_owner = 1;
        c->lv->tamed = 1;
        wolf_setup_tamed(c);
    }
    return c;
}
static int wolf_can_mate(Entity *e, Entity *o) {
    if (o == e || !e->lv->tamed || !entity_is_type(o, "wolf") || !o->lv->tamed || o->lv->sitting) return 0;
    return animal_is_in_love(e) && animal_is_in_love(o);
}
static int wolf_should_attack(Entity *e, Entity *t, Entity *owner) {
    (void)e;
    if (entity_is_type(t, "creeper") || entity_is_type(t, "ghast")) return 0;
    if (entity_is_type(t, "wolf") && t->lv->tamed && tameable_owner(t) == owner) return 0;
    /* player vs player: !owner.canAttackPlayer(target) (commands agent: scoreboard teams) */
    if (t->kind == ENT_PLAYER && owner && owner->kind == ENT_PLAYER && !sb_can_attack_player(owner, t)) return 0;
    if (ai_type_matches(t, "*horse") && t->lv && t->lv->tamed) return 0;
    return 1;
}
static void wolf_read(Entity *e, const Nbt *t) {
    WolfData *d = DATA(e, WolfData);
    d->angry = nbt_int(t, "Angry", 0) != 0;
    if (nbt_has(t, "CollarColor")) {
        int dmg = (int)(int8_t)nbt_int(t, "CollarColor", 1);   /* getByte; EnumDyeColor.byDyeDamage: out of range -> 0 (black) */
        if (dmg < 0 || dmg >= 16) dmg = 0;
        d->collar = 15 - dmg;
    }
}
static void wolf_write(Entity *e, Nbt *t) {
    WolfData *d = DATA(e, WolfData);
    nbt_set_int(t, TAG_BYTE, "Angry", d->angry);
    nbt_set_int(t, TAG_BYTE, "CollarColor", 15 - d->collar);
}
static int wolf_get_int(const Entity *e, const char *k, int *o) {
    WolfData *d = DATA(e, WolfData);
    if (!strcmp(k, "wolf.angry")) { *o = d->angry; return 1; }
    if (!strcmp(k, "wolf.tamed")) { *o = e->lv->tamed; return 1; }
    if (!strcmp(k, "wolf.sitting")) { *o = e->lv->sitting; return 1; }
    if (!strcmp(k, "wolf.collar")) { *o = d->collar; return 1; }
    if (!strcmp(k, "wolf.begging")) { *o = d->begging; return 1; }
    if (!strcmp(k, "wolf.wet")) { *o = d->is_wet; return 1; }
    return 0;
}
static int wolf_get_float(const Entity *e, const char *k, float *o) {
    WolfData *d = DATA(e, WolfData);
    if (!strcmp(k, "wolf.begging_head_angle")) { *o = d->head_course * 0.15f * (float)M_PI; return 1; }
    if (!strcmp(k, "wolf.prev_begging_head_angle")) { *o = d->head_course_old * 0.15f * (float)M_PI; return 1; }
    if (!strcmp(k, "wolf.shake")) { *o = d->shake; return 1; }
    if (!strcmp(k, "wolf.prev_shake")) { *o = d->prev_shake; return 1; }
    if (!strcmp(k, "wolf.data_health")) { *o = d->data_health; return 1; }
    if (!strcmp(k, "wolf.tail_rotation")) {
        if (d->angry) *o = 1.5393804f;
        else if (e->lv->tamed) *o = (0.55f - (entity_max_health(e) - d->data_health) * 0.02f) * (float)M_PI;
        else *o = 0.62831855f;
        return 1;
    }
    return 0;
}

static int wolf_set_int(Entity *e, const char *k, int v) {
    WolfData *d = DATA(e, WolfData);
    if (!strcmp(k, "wolf.angry")) { d->angry = v != 0; return 1; }
    if (!strcmp(k, "wolf.collar")) { d->collar = v & 15; return 1; }
    if (!strcmp(k, "wolf.begging")) { d->begging = v != 0; return 1; }
    return 0;
}
static int wolf_set_float(Entity *e, const char *k, float v) {
    if (!strcmp(k, "wolf.data_health")) { DATA(e, WolfData)->data_health = v; return 1; }   /* DATA_HEALTH_ID */
    return 0;
}
const EntityVT WOLF_VT = {
    .construct = wolf_construct, .set_attack_target = wolf_set_attack_target, .update_ai_tasks = wolf_update_ai,
    .living_update = wolf_living_update, .tick = wolf_tick, .client_tick = wolf_update_animation, .attack_from = wolf_attack_from,
    .attack_entity_as_mob = wolf_attack_as_mob,
    .process_interact = wolf_interact, .ambient_sound = wolf_ambient, .hurt_sound = wolf_hurt, .death_sound = wolf_death,
    .step_sound = wolf_step, .sound_volume = wolf_volume, .loot_table = wolf_loot, .eye_height = wolf_eye,
    .vertical_face_speed = wolf_vface, .is_breeding_item = wolf_breeding, .max_spawned_in_chunk = wolf_max_spawned,
    .create_child = wolf_child, .can_mate_with = wolf_can_mate, .should_attack_entity = wolf_should_attack, .read_nbt = wolf_read,
    .write_nbt = wolf_write, .get_int = wolf_get_int, .get_float = wolf_get_float, .set_int = wolf_set_int, .set_float = wolf_set_float, .setup_tamed_ai = wolf_setup_tamed,
    .can_be_leashed = wolf_can_leash, .y_offset = animal_y_offset,
};

/* ================================================================== ocelot */
typedef struct { int cat_type; } OcelotData;

static void ocelot_setup_tamed(Entity *e) {
    ai_remove(e, &AI_AVOID_ENTITY, 0);
    if (!e->lv->tamed) {
        AITask *t = ai_add(e, 4, &AI_AVOID_ENTITY);
        t->type_name = "player"; t->f1 = 16.0f; t->speed = 0.8; t->speed2 = 1.33;
    }
}

static void ocelot_construct(Entity *e) {
    ageable_set_size(e, 0.6f, 0.7f);
    living_set_base(e, ATTR_MAX_HEALTH, 10.0);
    living_set_base(e, ATTR_MOVEMENT_SPEED, (double)0.3f);
    e->health = 10.0f;
    ai_add(e, 1, &AI_SWIMMING);
    ai_add(e, 2, &AI_SIT);
    int fish = I_FISH;
    tempt(e, 3, 0.6, 1, &fish, 1);
    AITask *t = ai_add(e, 5, &AI_FOLLOW_OWNER); t->speed = 1.0; t->f1 = 10.0f; t->f2 = 5.0f;
    ai_add(e, 6, &AI_OCELOT_SIT)->speed = 0.8;
    ai_add(e, 7, &AI_LEAP_AT_TARGET)->f1 = 0.3f;
    ai_add(e, 8, &AI_OCELOT_ATTACK);
    ai_add(e, 9, &AI_MATE)->speed = 0.8;
    t = wander_avoid(e, 10, 0.8); t->f1 = 1.0000001E-5f;
    watch(e, 11, "player", 10.0f);
    t = ai_add_target(e, 1, &AI_TARGET_NON_TAMED); t->type_name = "chicken";
    ocelot_setup_tamed(e);
}

static void ocelot_update_ai(Entity *e) {
    Living *lv = e->lv;
    if (lv->move.action == MOVE_TO) {
        double sp = lv->move.speed;
        if (sp == 0.6) { e->sneaking = 1; e->sprinting = 0; }
        else if (sp == 1.33) { e->sneaking = 0; e->sprinting = 1; }
        else { e->sneaking = 0; e->sprinting = 0; }
    } else {
        e->sneaking = 0; e->sprinting = 0;
    }
}

static int ocelot_can_despawn(Entity *e) { return !e->lv->tamed && e->ticksExisted > 2400; }
static const char *ocelot_ambient(Entity *e) {
    if (!e->lv->tamed) return NULL;
    if (animal_is_in_love(e)) return "entity.cat.purr";
    if (jr_next_int_n(R(e), 4) == 0) return "entity.cat.purreow";
    return "entity.cat.ambient";
}
static const char *ocelot_hurt(Entity *e, const DamageSource *s) { (void)e; (void)s; return "entity.cat.hurt"; }
static const char *ocelot_death(Entity *e) { (void)e; return "entity.cat.death"; }
static int ocelot_attack_as_mob(Entity *e, Entity *t) { DamageSource s = ds_mob(e); return entity_attack_from(t, &s, 3.0f); }
static int ocelot_attack_from(Entity *e, const DamageSource *s, float f) {
    if (entity_invulnerable_to(e, s)) return 0;
    e->lv->ai_sit_flag = 0;
    return living_attack_from(e, s, f);
}
static const char *ocelot_loot(Entity *e) { (void)e; return "minecraft:entities/ocelot"; }

static int ocelot_interact(Entity *e, Entity *player, int hand) {
    ItemStack *st = held(player, hand);
    Living *lv = e->lv;
    if (lv->tamed) {
        if (tameable_owner(e) == player && !(!stack_empty(st) && st->id == I_FISH)) lv->ai_sit_flag = !lv->sitting;
    } else {
        AITask *tt = ai_find(e, &AI_TEMPT, 0);
        if ((!tt || tt->state) && !stack_empty(st) && st->id == I_FISH && entity_dist_sq(player, e) < 9.0) {
            if (!entity_is_creative(player)) { st->count--; if (st->count <= 0) { stack_free(st); memset(st, 0, sizeof *st); } }
            if (e->world->is_remote) return 1;   /* [particles] the taming and its effect are the server's, as above */
            if (jr_next_int_n(R(e), 3) == 0 && mods_event_animal_tame(e, player)) {   /* Forge: AnimalTameEvent */
                tameable_set_tamed_by(e, player);
                DATA(e, OcelotData)->cat_type = 1 + jr_next_int_n(&e->world->rand, 3);
                tameable_play_tame_effect(e, 1);
                lv->ai_sit_flag = 1;
            } else {
                tameable_play_tame_effect(e, 0);
            }
            return 1;
        }
    }
    return animal_process_interact(e, player, hand);
}

static Entity *ocelot_child(Entity *e, Entity *m) {
    (void)m;
    Entity *c = make_child_of(e);
    if (e->lv->tamed) {
        c->lv->owner_most = e->lv->owner_most; c->lv->owner_least = e->lv->owner_least; c->lv->has_owner = 1;
        c->lv->tamed = 1;
        DATA(c, OcelotData)->cat_type = DATA(e, OcelotData)->cat_type;
        ocelot_setup_tamed(c);
    }
    return c;
}
static int ocelot_breeding(Entity *e, const ItemStack *s) { (void)e; return !stack_empty(s) && s->id == I_FISH; }
static int ocelot_can_mate(Entity *e, Entity *o) {
    if (o == e || !e->lv->tamed || !entity_is_type(o, "ocelot") || !o->lv->tamed) return 0;
    return animal_is_in_love(e) && animal_is_in_love(o);
}
static int ocelot_can_spawn(Entity *e) { return jr_next_int_n(&e->world->rand, 3) != 0; }
static int ocelot_not_colliding(Entity *e) {
    if (!world_check_no_entity_collision(e->world, e->bb, e)) return 0;
    BoxList l = {0};
    world_get_collision_boxes(e->world, e, e->bb, &l);
    int empty = l.count == 0;
    free(l.boxes);
    if (!empty || world_contains_any_liquid(e->world, e->bb)) return 0;
    int x = floor_i(e->posX), y = floor_i(e->bb.minY), z = floor_i(e->posZ);
    if (y < world_sea_level(e->world)) return 0;
    BState below = world_get_state(e->world, x, y - 1, z);
    return BS_ID(below) == ID_GRASS || blk_material(below) == &MAT_LEAVES;
}
static void ocelot_initial(Entity *e, float c) {
    living_on_initial_spawn(e, c);
    if (DATA(e, OcelotData)->cat_type == 0 && jr_next_int_n(&e->world->rand, 7) == 0) {
        for (int i = 0; i < 2; i++) {
            Entity *k = entity_create(e->world, e->type);
            entity_set_location_and_angles(k, e->posX, e->posY, e->posZ, e->rotationYaw, 0.0f);
            ageable_set_growing_age(k, -24000);
            world_add_entity(e->world, k);
        }
    }
}
static void ocelot_read(Entity *e, const Nbt *t) { DATA(e, OcelotData)->cat_type = (int)nbt_int(t, "CatType", 0); }
static void ocelot_write(Entity *e, Nbt *t) { nbt_set_int(t, TAG_INT, "CatType", DATA(e, OcelotData)->cat_type); }
static float ocelot_volume(Entity *e) { (void)e; return 0.4f; }
static int ocelot_get_int(const Entity *e, const char *k, int *o) {
    if (!strcmp(k, "cat.type")) { *o = DATA(e, OcelotData)->cat_type; return 1; }
    if (!strcmp(k, "cat.sitting")) { *o = e->lv->sitting; return 1; }
    return 0;
}

static int ocelot_set_int(Entity *e, const char *k, int v) {
    if (!strcmp(k, "cat.type")) { DATA(e, OcelotData)->cat_type = v; return 1; }
    return 0;
}
const EntityVT OCELOT_VT = {
    .construct = ocelot_construct, .update_ai_tasks = ocelot_update_ai, .can_despawn = ocelot_can_despawn, .fall = no_fall,
    .ambient_sound = ocelot_ambient, .hurt_sound = ocelot_hurt, .death_sound = ocelot_death, .attack_entity_as_mob = ocelot_attack_as_mob,
    .attack_from = ocelot_attack_from, .loot_table = ocelot_loot, .process_interact = ocelot_interact, .create_child = ocelot_child,
    .is_breeding_item = ocelot_breeding, .can_mate_with = ocelot_can_mate, .can_spawn_here = ocelot_can_spawn,
    .is_not_colliding = ocelot_not_colliding, .on_initial_spawn = ocelot_initial, .read_nbt = ocelot_read, .write_nbt = ocelot_write,
    .sound_volume = ocelot_volume, .get_int = ocelot_get_int, .set_int = ocelot_set_int, .setup_tamed_ai = ocelot_setup_tamed,
    .y_offset = animal_y_offset,
};

/* ================================================================== registration */
void mobs_passive2_register(void (*reg)(const EntityType *t));

#define ANIMAL (ETF_LIVING | ETF_AI | ETF_ANIMAL | ETF_AGEABLE)
void mobs_passive_register(void (*reg)(const EntityType *t)) {
    const EntityType types[] = {
        {90, "minecraft:pig", "Pig", 0.9f, 0.9f, 15771042, 14377823, CAT_CREATURE, ENT_OTHER, &PIG_VT, sizeof(PigData), "minecraft:entities/pig", ANIMAL},
        {92, "minecraft:cow", "Cow", 0.9f, 1.4f, 4470310, 0xA1A1A1, CAT_CREATURE, ENT_OTHER, &COW_VT, 0, "minecraft:entities/cow", ANIMAL},
        {96, "minecraft:mooshroom", "MushroomCow", 0.9f, 1.4f, 10489616, 0xB7B7B7, CAT_CREATURE, ENT_OTHER, &MOOSHROOM_VT, 0, "minecraft:entities/mushroom_cow", ANIMAL},
        {91, "minecraft:sheep", "Sheep", 0.9f, 1.3f, 0xE7E7E7, 0xFFB5B5, CAT_CREATURE, ENT_OTHER, &SHEEP_VT, sizeof(SheepData), NULL, ANIMAL},
        {93, "minecraft:chicken", "Chicken", 0.4f, 0.7f, 0xA1A1A1, 0xFF0000, CAT_CREATURE, ENT_OTHER, &CHICKEN_VT, sizeof(ChickenData), "minecraft:entities/chicken", ANIMAL},
        {101, "minecraft:rabbit", "Rabbit", 0.4f, 0.5f, 10051392, 7555121, CAT_CREATURE, ENT_OTHER, &RABBIT_VT, sizeof(RabbitData), "minecraft:entities/rabbit", ANIMAL},
        {95, "minecraft:wolf", "Wolf", 0.6f, 0.85f, 0xD7D3D3, 13545366, CAT_CREATURE, ENT_OTHER, &WOLF_VT, sizeof(WolfData), "minecraft:entities/wolf", ANIMAL | ETF_TAMEABLE},
        {98, "minecraft:ocelot", "Ozelot", 0.6f, 0.7f, 15720061, 5653556, CAT_CREATURE, ENT_OTHER, &OCELOT_VT, sizeof(OcelotData), "minecraft:entities/ocelot", ANIMAL | ETF_TAMEABLE},
    };
    for (size_t i = 0; i < sizeof types / sizeof types[0]; i++) reg(&types[i]);
    mobs_passive2_register(reg);
}
