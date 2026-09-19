/* player.c - EntityPlayerSP / EntityPlayer / FoodStats / InventoryPlayer / PlayerControllerMP for the local player. */
#include "player.h"
#include "world.h"
#include "blocks_internal.h"
#include "events.h"
#include "net.h"
#include "entity_internal.h"
#include "advancements.h"   /* advancements + statistics hooks */
#include <stdlib.h>
#include <string.h>

void entity_travel(Entity *e, float strafe, float vertical, float forward);
int  entity_handle_water_movement(Entity *e);
Entity *world_add_entity(World *w, Entity *e);
Entity *entity_spawn_item(World *w, double x, double y, double z, ItemStack stack);
const char *sound_type_break(SoundTypeId t);
const char *sound_type_hit(SoundTypeId t);
float sound_type_volume(SoundTypeId t);
float sound_type_pitch(SoundTypeId t);
float liquid_height_percent(int level);
void player_update_active_hand(Player *p);

int player_xp_seed(Player *p);   /* gui_enchant.c */
void horse_set_jump_power(Entity *e, int n);          /* mobs_passive2.c: IJumpingMount.setJumpPower */
void gui_ender_items_load(const Nbt *player_tag);     /* gui_containers.c */
void gui_ender_items_save(Nbt *player_tag);

/* EntityPlayerSP.getHorseJumpPower, for the HUD jump bar */
float player_horse_jump_power(const Player *p) { return p->horse_jump_power; }
void player_on_death(Player *p);
static void drop_death_xp(Player *p);
int  bed_get_safe_exit_location(World *w, int x, int y, int z, int tries, int *ox, int *oy, int *oz);   /* blocks_containers.c */

Player *player_create(World *w) {
    Player *p = xcalloc(1, sizeof *p);
    entity_init(&p->e, w, ENT_PLAYER);
    p->e.player = p;
    entity_random_uuid(&p->e);
    p->e.width = 0.6f;
    p->e.height = 1.8f;
    p->e.eyeHeight = 1.62f;
    p->e.stepHeight = 0.6f;
    p->e.health = 20.0f;
    p->walk_speed = 0.1f;
    p->fly_speed = 0.05f;
    p->allow_edit = 1;
    p->food.food_level = 20;
    p->food.prev_food_level = 20;
    p->food.saturation = 5.0f;
    p->auto_jump_enabled = 0;
    p->e.landMovementFactor = 0.1f;
    p->e.jumpMovementFactor = 0.02f;
    world_add_entity(w, &p->e);
    return p;
}

void player_free(Player *p) {
    if (!p) return;
    for (int i = 0; i < INV_MAIN; i++) stack_free(&p->main[i]);
    for (int i = 0; i < INV_ARMOR; i++) stack_free(&p->armor[i]);
    stack_free(&p->offhand);
    stack_free(&p->cursor);
    free(p);
}

void player_set_game_type(Player *p, int t) {
    p->game_type = t;
    p->is_creative = t == 1;
    p->allow_flying = t == 1 || t == 3;
    p->disable_damage = t == 1 || t == 3;
    p->allow_edit = t == 0 || t == 1;
    if (t != 1 && t != 3) p->is_flying = 0;
    if (t == 3) p->is_flying = 1;
    p->e.noClip = t == 3;
}

ItemStack *player_held(Player *p) { return &p->main[p->current_item]; }

float player_get_eye_height(const Player *p) {
    if (p->sleeping) return 0.2f;
    if (entity_is_sneaking(&p->e)) return 1.62f - 0.08f;
    return 1.62f;
}

/* ------------------------------------------------------------------ NBT */
static void read_inventory(Player *p, const Nbt *list) {
    if (!list || list->type != TAG_LIST) return;
    for (int i = 0; i < list->count; i++) {
        Nbt *c = list->children[i];
        int slot = (int)(nbt_int(c, "Slot", 0) & 255);
        ItemStack st = stack_from_nbt(c);
        if (stack_empty(&st)) continue;
        if (slot < INV_MAIN) p->main[slot] = st;
        else if (slot >= 100 && slot < 104) p->armor[slot - 100] = st;
        else if (slot == 150) p->offhand = st;
        else stack_free(&st);
    }
}

void player_load(Player *p, const Nbt *t) {
    if (!t) return;
    Entity *e = &p->e;
    Nbt *pos = nbt_get(t, "Pos"), *mot = nbt_get(t, "Motion"), *rot = nbt_get(t, "Rotation");
    if (pos && pos->count == 3) entity_set_position(e, pos->children[0]->v.d, pos->children[1]->v.d, pos->children[2]->v.d);
    entity_player_read_shoulders(e, t);      /* ShoulderEntityLeft / ShoulderEntityRight */
    gui_ender_items_load(t);                 /* EnderItems (InventoryEnderChest) */
    p->seen_credits = nbt_int(t, "seenCredits", 0) != 0;
    if (nbt_get(t, "UUIDMost") && nbt_get(t, "UUIDLeast")) {
        e->uuid_most = nbt_int(t, "UUIDMost", 0);
        e->uuid_least = nbt_int(t, "UUIDLeast", 0);
    }
    if (mot && mot->count == 3) {
        e->motionX = mot->children[0]->v.d; e->motionY = mot->children[1]->v.d; e->motionZ = mot->children[2]->v.d;
        if (fabs(e->motionX) > 10.0) e->motionX = 0.0;
        if (fabs(e->motionY) > 10.0) e->motionY = 0.0;
        if (fabs(e->motionZ) > 10.0) e->motionZ = 0.0;
    }
    if (rot && rot->count == 2) { e->rotationYaw = (float)rot->children[0]->v.d; e->rotationPitch = (float)rot->children[1]->v.d; }
    e->prevPosX = e->lastTickPosX = e->posX;
    e->prevPosY = e->lastTickPosY = e->posY;
    e->prevPosZ = e->lastTickPosZ = e->posZ;
    e->prevRotationYaw = e->rotationYaw;
    e->prevRotationPitch = e->rotationPitch;
    e->fallDistance = (float)nbt_double(t, "FallDistance", 0);
    e->fire = (int)nbt_int(t, "Fire", -1);
    e->air = (int)nbt_int(t, "Air", 300);
    e->onGround = (int)nbt_int(t, "OnGround", 0);
    e->invulnerable = nbt_int(t, "Invulnerable", 0) != 0;
    /* EntityLivingBase.readEntityFromNBT: AbsorptionAmount, Attributes (base values and saved modifiers, before the
     * health so it clamps to the loaded max health), ActiveEffects, Health, HurtTime, DeathTime, HurtByTimestamp,
     * FallFlying */
    living_read_nbt(e, t);
    p->current_item = (int)nbt_int(t, "SelectedItemSlot", 0) & 255;
    if (p->current_item >= 9) p->current_item = 0;
    p->sleeping = (int)nbt_int(t, "Sleeping", 0);
    p->xp = (float)nbt_double(t, "XpP", 0);
    p->xp_level = (int)nbt_int(t, "XpLevel", 0);
    p->xp_total = (int)nbt_int(t, "XpTotal", 0);
    p->score = (int)nbt_int(t, "Score", 0);
    if (nbt_get(t, "SpawnX")) {
        p->has_spawn = 1;
        p->spawn_x = (int)nbt_int(t, "SpawnX", 0);
        p->spawn_y = (int)nbt_int(t, "SpawnY", 0);
        p->spawn_z = (int)nbt_int(t, "SpawnZ", 0);
        p->spawn_forced = (int)nbt_int(t, "SpawnForced", 0);
    }
    p->food.food_level = (int)nbt_int(t, "foodLevel", 20);
    p->food.food_timer = (int)nbt_int(t, "foodTickTimer", 0);
    p->food.saturation = (float)nbt_double(t, "foodSaturationLevel", 5);
    p->food.exhaustion = (float)nbt_double(t, "foodExhaustionLevel", 0);
    Nbt *ab = nbt_get(t, "abilities");
    if (ab) {
        p->disable_damage = (int)nbt_int(ab, "invulnerable", 0);
        p->is_flying = (int)nbt_int(ab, "flying", 0);
        p->allow_flying = (int)nbt_int(ab, "mayfly", 0);
        p->is_creative = (int)nbt_int(ab, "instabuild", 0);
        p->fly_speed = (float)nbt_double(ab, "flySpeed", 0.05);
        p->walk_speed = (float)nbt_double(ab, "walkSpeed", 0.1);
        p->allow_edit = (int)nbt_int(ab, "mayBuild", 1);
    }
    int gt = (int)nbt_int(t, "playerGameType", -1);
    if (gt >= 0) p->game_type = gt;
    read_inventory(p, nbt_get(t, "Inventory"));
    /* "recipeBook" (EntityPlayerMP) is read by player_load_recipe_book after advancements_load, which resets the
     * book with the rest of the advancement progress; "RootVehicle" by player_load_vehicle. */
}

/* EntityPlayerMP.readEntityFromNBT: recipeBook.read */
void player_load_recipe_book(Player *p, const Nbt *t) {
    (void)p;
    adv_recipe_book_read(t ? nbt_get(t, "recipeBook") : NULL);
}

/* PlayerList.initializeConnectionToPlayer: the saved root vehicle is read back into the world (with its passengers)
 * and the player remounts the entity whose UUID is "Attach"; when none matches, the vehicle is removed again. */
void player_load_vehicle(Player *p, const Nbt *t) {
    const Nbt *rv = t ? nbt_get(t, "RootVehicle") : NULL;
    const Nbt *et = rv && rv->type == TAG_COMPOUND ? nbt_get(rv, "Entity") : NULL;
    if (!et || et->type != TAG_COMPOUND) return;
    World *w = p->e.world;
    Entity *root = entity_create_from_nbt(w, et, 1);   /* AnvilChunkLoader.readWorldEntity(tag, world, true) */
    if (!root) return;
    int64_t most = 0, least = 0;
    nbt_get_uuid(rv, "Attach", &most, &least);
    Entity *stack[64];
    int n = 0, found = 0;
    stack[n++] = root;
    for (int i = 0; i < n && !found; i++) {   /* the root, then getRecursivePassengers */
        Entity *x = stack[i];
        if (x->uuid_most == most && x->uuid_least == least) { entity_start_riding(&p->e, x, 1); found = 1; break; }
        for (int k = 0; k < x->passenger_count && n < 64; k++) stack[n++] = x->passengers[k];
    }
    if (!p->e.riding) {
        log_warn("Couldn't reattach entity to player");
        for (int i = 0; i < n; i++) if (stack[i] != &p->e) stack[i]->isDead = 1;   /* removeEntityDangerously */
    }
}

/* PlayerList.playerLoggedOut: after the player data is written, a vehicle that carries no other player is taken out
 * of the world with its passengers, so it is saved only in "RootVehicle" and not in its chunk as well. */
void player_remove_vehicle_on_logout(Player *p) {
    if (!p->e.riding) return;
    Entity *root = entity_lowest_riding(&p->e);
    Entity *stack[64];
    int n = 0, players = 0;
    stack[n++] = root;
    for (int i = 0; i < n; i++)
        for (int k = 0; k < stack[i]->passenger_count && n < 64; k++) {
            stack[n++] = stack[i]->passengers[k];
            if (stack[i]->passengers[k]->kind == ENT_PLAYER) players++;
        }
    if (players != 1) return;
    entity_dismount(&p->e);
    for (int i = 0; i < n; i++) if (stack[i] != &p->e) stack[i]->isDead = 1;
}

static Nbt *double_list(const char *name, double a, double b, double c, int n) {
    Nbt *l = nbt_new(TAG_LIST, name);
    double v[3] = {a, b, c};
    for (int i = 0; i < n; i++) {
        Nbt *d = nbt_new(n == 2 ? TAG_FLOAT : TAG_DOUBLE, NULL);
        d->v.d = v[i];
        nbt_add(l, d);
    }
    return l;
}

Nbt *player_save(const Player *p, const char *name) {
    const Entity *e = &p->e;
    Nbt *t = nbt_new(TAG_COMPOUND, name);
    nbt_add(t, double_list("Pos", e->posX, e->posY, e->posZ, 3));
    nbt_add(t, double_list("Motion", e->motionX, e->motionY, e->motionZ, 3));
    nbt_add(t, double_list("Rotation", e->rotationYaw, e->rotationPitch, 0, 2));
    nbt_set_double(t, TAG_FLOAT, "FallDistance", e->fallDistance);
    nbt_set_int(t, TAG_SHORT, "Fire", e->fire);
    nbt_set_int(t, TAG_SHORT, "Air", e->air);
    nbt_set_int(t, TAG_BYTE, "OnGround", e->onGround);
    nbt_set_int(t, TAG_INT, "Dimension", e->world ? e->world->dimension : 0);
    entity_player_write_shoulders(e, t);
    gui_ender_items_save(t);
    nbt_set_int(t, TAG_BYTE, "seenCredits", p->seen_credits);
    nbt_set_int(t, TAG_LONG, "UUIDMost", e->uuid_most);
    nbt_set_int(t, TAG_LONG, "UUIDLeast", e->uuid_least);
    nbt_set_int(t, TAG_BYTE, "Invulnerable", e->invulnerable ? 1 : 0);
    nbt_set_int(t, TAG_INT, "PortalCooldown", 0);
    /* EntityLivingBase.writeEntityToNBT: Health, HurtTime, HurtByTimestamp, DeathTime, AbsorptionAmount, Attributes
     * (equipment bonuses are not modifiers here, so nothing has to be taken off first), ActiveEffects, FallFlying */
    living_write_nbt((Entity *)e, t);
    nbt_set_int(t, TAG_INT, "DataVersion", 1343);
    Nbt *inv = nbt_new(TAG_LIST, "Inventory");
    inv->list_type = TAG_COMPOUND;
    for (int i = 0; i < INV_MAIN; i++) if (!stack_empty(&p->main[i])) { Nbt *s = stack_to_nbt(&p->main[i], NULL); nbt_set_int(s, TAG_BYTE, "Slot", i); nbt_add(inv, s); }
    for (int i = 0; i < INV_ARMOR; i++) if (!stack_empty(&p->armor[i])) { Nbt *s = stack_to_nbt(&p->armor[i], NULL); nbt_set_int(s, TAG_BYTE, "Slot", 100 + i); nbt_add(inv, s); }
    if (!stack_empty(&p->offhand)) { Nbt *s = stack_to_nbt(&p->offhand, NULL); nbt_set_int(s, TAG_BYTE, "Slot", 150); nbt_add(inv, s); }
    nbt_add(t, inv);
    nbt_set_int(t, TAG_INT, "SelectedItemSlot", p->current_item);
    nbt_set_int(t, TAG_BYTE, "Sleeping", p->sleeping);
    nbt_set_int(t, TAG_SHORT, "SleepTimer", p->sleep_timer);
    nbt_set_double(t, TAG_FLOAT, "XpP", p->xp);
    nbt_set_int(t, TAG_INT, "XpLevel", p->xp_level);
    nbt_set_int(t, TAG_INT, "XpTotal", p->xp_total);
    nbt_set_int(t, TAG_INT, "XpSeed", player_xp_seed((Player *)p));
    nbt_set_int(t, TAG_INT, "Score", p->score);
    if (p->has_spawn) {
        nbt_set_int(t, TAG_INT, "SpawnX", p->spawn_x);
        nbt_set_int(t, TAG_INT, "SpawnY", p->spawn_y);
        nbt_set_int(t, TAG_INT, "SpawnZ", p->spawn_z);
        nbt_set_int(t, TAG_BYTE, "SpawnForced", p->spawn_forced);
    }
    nbt_set_int(t, TAG_INT, "foodLevel", p->food.food_level);
    nbt_set_int(t, TAG_INT, "foodTickTimer", p->food.food_timer);
    nbt_set_double(t, TAG_FLOAT, "foodSaturationLevel", p->food.saturation);
    nbt_set_double(t, TAG_FLOAT, "foodExhaustionLevel", p->food.exhaustion);
    Nbt *ab = nbt_new(TAG_COMPOUND, "abilities");
    nbt_set_int(ab, TAG_BYTE, "invulnerable", p->disable_damage);
    nbt_set_int(ab, TAG_BYTE, "flying", p->is_flying);
    nbt_set_int(ab, TAG_BYTE, "mayfly", p->allow_flying);
    nbt_set_int(ab, TAG_BYTE, "instabuild", p->is_creative);
    nbt_set_double(ab, TAG_FLOAT, "flySpeed", p->fly_speed);
    nbt_set_double(ab, TAG_FLOAT, "walkSpeed", p->walk_speed);
    nbt_set_int(ab, TAG_BYTE, "mayBuild", p->allow_edit);
    nbt_add(t, ab);
    nbt_set_int(t, TAG_INT, "playerGameType", p->game_type);
    /* EntityPlayerMP.writeEntityToNBT: RootVehicle when riding and the lowest vehicle carries only this player */
    if (e->riding) {
        Entity *root = entity_lowest_riding((Entity *)e);
        Entity *stack[64];
        int n = 0, players = 0;
        stack[n++] = root;
        for (int i = 0; i < n; i++)
            for (int k = 0; k < stack[i]->passenger_count && n < 64; k++) {
                stack[n++] = stack[i]->passengers[k];
                if (stack[i]->passengers[k]->kind == ENT_PLAYER) players++;
            }
        Nbt *vt = root != e && players == 1 ? entity_to_nbt(root, "Entity") : NULL;   /* writeToNBTOptional */
        if (vt) {
            Nbt *rv = nbt_new(TAG_COMPOUND, "RootVehicle");
            nbt_set_uuid(rv, "Attach", e->riding->uuid_most, e->riding->uuid_least);
            nbt_add(rv, vt);
            nbt_add(t, rv);
        }
    }
    nbt_add(t, adv_recipe_book_write("recipeBook"));
    return t;
}

void player_spawn_at_world_spawn(Player *p) {
    World *w = p->e.world;
    int x = w->info.spawn_x, z = w->info.spawn_z;
    /* EntityPlayerMP(...): outside adventure mode, a random spot within the spawnRadius gamerule (default 10) of the
     * world spawn, drawn from the new player's own Random. The world border is vanilla's default, far away. */
    if (w->has_sky_light && p->game_type != 2) {
        int n = gamerule_int(w, "spawnRadius", 10);
        if (n < 0) n = 0;
        if (n > 0) {
            x += jr_next_int_n(&p->e.rand, n * 2 + 1) - n;
            z += jr_next_int_n(&p->e.rand, n * 2 + 1) - n;
        }
    }
    world_get_chunk(w, x >> 4, z >> 4);
    int y = world_get_top_solid_or_liquid(w, x, z);
    if (y < w->info.spawn_y && x == w->info.spawn_x && z == w->info.spawn_z) y = w->info.spawn_y;
    entity_set_position(&p->e, x + 0.5, y, z + 0.5);
    /* EntityPlayerSP.preparePlayerToSpawn: move up until not colliding */
    while (p->e.posY > 0.0 && p->e.posY < 256.0) {
        if (!world_collides_with_any(w, &p->e, p->e.bb)) break;
        entity_set_position(&p->e, p->e.posX, p->e.posY + 1.0, p->e.posZ);
    }
    p->e.motionX = p->e.motionY = p->e.motionZ = 0.0;
    p->e.prevPosX = p->e.lastTickPosX = p->e.posX;
    p->e.prevPosY = p->e.lastTickPosY = p->e.posY;
    p->e.prevPosZ = p->e.lastTickPosZ = p->e.posZ;
}

/* ------------------------------------------------------------------ food */
static void add_exhaustion(Player *p, float f) { p->food.exhaustion = f + p->food.exhaustion < 40.0f ? p->food.exhaustion + f : 40.0f; }

static void food_tick(Player *p) {
    FoodStats *fs = &p->food;
    World *w = p->e.world;
    int difficulty = w->info.difficulty;
    fs->prev_food_level = fs->food_level;
    if (fs->exhaustion > 4.0f) {
        fs->exhaustion -= 4.0f;
        if (fs->saturation > 0.0f) fs->saturation = fs->saturation - 1.0f > 0.0f ? fs->saturation - 1.0f : 0.0f;
        else if (difficulty != 0) fs->food_level = fs->food_level - 1 > 0 ? fs->food_level - 1 : 0;
    }
    int regen = 1;
    const char *rule = nbt_string(w->info.game_rules, "naturalRegeneration", "true");
    if (!strcmp(rule, "false")) regen = 0;
    int should_heal = p->e.health > 0.0f && p->e.health < 20.0f;
    if (regen && fs->saturation > 0.0f && should_heal && fs->food_level >= 20) {
        if (++fs->food_timer >= 10) {
            float f = fs->saturation < 6.0f ? fs->saturation : 6.0f;
            entity_heal(&p->e, f / 6.0f);
            add_exhaustion(p, f);
            fs->food_timer = 0;
        }
    } else if (regen && fs->food_level >= 18 && should_heal) {
        if (++fs->food_timer >= 80) {
            entity_heal(&p->e, 1.0f);
            add_exhaustion(p, 6.0f);
            fs->food_timer = 0;
        }
    } else if (fs->food_level <= 0) {
        if (++fs->food_timer >= 80) {
            if (p->e.health > 10.0f || difficulty == 3 || (p->e.health > 1.0f && difficulty == 2)) entity_attack(&p->e, DMG_STARVE, 1.0f);
            fs->food_timer = 0;
        }
    } else {
        fs->food_timer = 0;
    }
}

/* ------------------------------------------------------------------ movement */
static int is_open_block_space(World *w, int x, int y, int z) {
    return !blk_is_normal_cube(world_get_state(w, x, y, z)) && !blk_is_normal_cube(world_get_state(w, x, y + 1, z));
}

static void push_out_of_blocks(Player *p, double x, double y, double z) {
    if (p->e.noClip) return;
    World *w = p->e.world;
    int bx = floor_i(x), by = floor_i(y), bz = floor_i(z);
    double fx = x - bx, fz = z - bz;
    if (is_open_block_space(w, bx, by, bz)) return;
    int dir = -1;
    double best = 9999.0;
    if (is_open_block_space(w, bx - 1, by, bz) && fx < best) { best = fx; dir = 0; }
    if (is_open_block_space(w, bx + 1, by, bz) && 1.0 - fx < best) { best = 1.0 - fx; dir = 1; }
    if (is_open_block_space(w, bx, by, bz - 1) && fz < best) { best = fz; dir = 4; }
    if (is_open_block_space(w, bx, by, bz + 1) && 1.0 - fz < best) { best = 1.0 - fz; dir = 5; }
    if (dir == 0) p->e.motionX = (double)-0.1f;
    if (dir == 1) p->e.motionX = (double)0.1f;
    if (dir == 4) p->e.motionZ = (double)-0.1f;
    if (dir == 5) p->e.motionZ = (double)0.1f;
}

/* EntityLivingBase.setSprinting: the MOVEMENT_SPEED modifier "Sprinting speed boost" (+30 %, operation 2, not
 * saved) is present exactly while sprinting */
static void sync_sprint_modifier(Player *p) {
    const int64_t most = (int64_t)0x662A6B8DDA3E4C1CLL, least = (int64_t)0x881396EA6097278DLL;
    living_remove_modifier(&p->e, ATTR_MOVEMENT_SPEED, most, least);
    if (p->e.sprinting) living_add_modifier(&p->e, ATTR_MOVEMENT_SPEED, most, least, "Sprinting speed boost", 0.30000001192092896, 2, 0);
}

static void set_sprinting(Player *p, int on) {
    p->e.sprinting = on;
    p->sprinting_ticks_left = on ? 600 : 0;
    sync_sprint_modifier(p);
}

static int is_inside_of_material(Entity *e, const Material *m) {
    double eye = e->posY + (double)e->eyeHeight;
    int x = floor_i(e->posX), y = floor_i(eye), z = floor_i(e->posZ);
    BState s = world_get_state(e->world, x, y, z);
    if (blk_material(s) != m) return 0;
    const Block *b = bs_block(s);
    float f = liquid_height_percent(b->cls->meta_from_state(b, s)) - 0.11111111f;
    return eye < (double)((float)(y + 1) - f);
}

static void living_base_tick(Player *p) {
    Entity *e = &p->e;
    World *w = e->world;
    /* Entity.onEntityUpdate */
    e->prevDistanceWalkedModified = e->distanceWalkedModified;
    e->prevPosX = e->posX; e->prevPosY = e->posY; e->prevPosZ = e->posZ;
    e->prevRotationPitch = e->rotationPitch; e->prevRotationYaw = e->rotationYaw;
    entity_handle_water_movement(e);
    if (e->fire > 0) {
        if (e->fire % 20 == 0) entity_attack(e, DMG_ON_FIRE, 1.0f);
        e->fire--;
    }
    if (entity_is_in_lava(e)) {
        if (!e->isImmuneToFire) { entity_attack(e, DMG_LAVA, 4.0f); entity_set_fire(e, 15); }
        e->fallDistance *= 0.5f;
    }
    if (e->posY < -64.0) entity_attack(e, DMG_OUT_OF_WORLD, 4.0f);
    /* EntityLivingBase.onEntityUpdate */
    e->prevSwingProgress = e->swingProgress;
    if (e->health > 0.0f) {
        /* isEntityInsideOpaqueBlock: 8 corner samples around the eye */
        for (int i = 0; i < 8; i++) {
            int bx = floor_i(e->posX + (double)(((float)((i >> 0) % 2) - 0.5f) * e->width * 0.8f));
            int by = floor_i(e->posY + (double)e->eyeHeight + (double)(((float)((i >> 1) % 2) - 0.5f) * 0.1f));
            int bz = floor_i(e->posZ + (double)(((float)((i >> 2) % 2) - 0.5f) * e->width * 0.8f));
            if (!e->noClip && blk_causes_suffocation(world_get_state(w, bx, by, bz)) && !p->sleeping) {
                entity_attack(e, DMG_IN_WALL, 1.0f);
                break;
            }
        }
        if (is_inside_of_material(e, &MAT_WATER) && !p->disable_damage) {
            if (entity_potion_amplifier(e, EFF_WATER_BREATHING) < 0) {
                int resp = ench_level(&p->armor[3], 5);                 /* Respiration on the helmet */
                if (!(resp > 0 && jr_next_int_n(&e->rand, resp + 1) > 0)) e->air--;
                if (e->air == -20) {
                    e->air = 0;
                    for (int i = 0; i < 8; i++) {
                        float a = jr_next_float(&e->rand) - jr_next_float(&e->rand);
                        float b = jr_next_float(&e->rand) - jr_next_float(&e->rand);
                        float c = jr_next_float(&e->rand) - jr_next_float(&e->rand);
                        world_spawn_particle(w, PT_WATER_BUBBLE, e->posX + a, e->posY + b, e->posZ + c, e->motionX, e->motionY, e->motionZ, 0);
                    }
                    entity_attack(e, DMG_DROWN, 2.0f);
                }
            }
            if (e->riding && entity_is_living(e->riding)) entity_dismount(e);
        } else {
            e->air = 300;
        }
    }
    if (e->hurtTime > 0) e->hurtTime--;
    if (e->hurtResistantTime > 0) e->hurtResistantTime--;
    e->prevHealth = e->health;
    e->prevRenderYawOffset = e->renderYawOffset;
    e->prevRotationYawHead = e->rotationYawHead;
    e->prevCameraPitch = e->cameraPitch;
}

static void living_update(Player *p) {
    Entity *e = &p->e;
    World *w = e->world;
    if (e->jumpTicks > 0) e->jumpTicks--;
    if (fabs(e->motionX) < 0.003) e->motionX = 0.0;
    if (fabs(e->motionY) < 0.003) e->motionY = 0.0;
    if (fabs(e->motionZ) < 0.003) e->motionZ = 0.0;
    int blocked = e->health <= 0.0f || p->sleeping;
    if (blocked) {
        e->isJumping = 0;
        e->moveStrafing = 0.0f;
        e->moveForward = 0.0f;
    } else {
        /* EntityPlayerSP.updateEntityActionState */
        e->moveStrafing = p->input.move_strafe;
        e->moveForward = p->input.move_forward;
        e->isJumping = p->input.jump;
        p->prev_render_arm_yaw = p->render_arm_yaw;
        p->prev_render_arm_pitch = p->render_arm_pitch;
        p->render_arm_pitch = (float)((double)p->render_arm_pitch + (double)(e->rotationPitch - p->render_arm_pitch) * 0.5);
        p->render_arm_yaw = (float)((double)p->render_arm_yaw + (double)(e->rotationYaw - p->render_arm_yaw) * 0.5);
    }
    if (entity_is_elytra_flying(e)) {
        e->jumpTicks = 0;              /* EntityLivingBase.travel does the whole elytra movement */
    } else if (e->isJumping) {
        if (e->inWater) e->motionY += (double)0.04f;
        else if (entity_is_in_lava(e)) e->motionY += (double)0.04f;
        else if (e->onGround && e->jumpTicks == 0) {
            /* EntityLivingBase.jump: getJumpUpwardsMotion, plus (amplifier + 1) * 0.1 with Jump Boost */
            e->motionY = (double)0.42f;
            int jb = entity_potion_amplifier(e, EFF_JUMP_BOOST);
            if (jb >= 0) e->motionY += (double)((float)(jb + 1) * 0.1f);
            if (e->sprinting) {
                float f = e->rotationYaw * ((float)M_PI / 180.0f);
                e->motionX -= (double)(mh_sin(f) * 0.2f);
                e->motionZ += (double)(mh_cos(f) * 0.2f);
            }
            e->isAirBorne = 1;
            add_exhaustion(p, e->sprinting ? 0.2f : 0.05f);
            e->jumpTicks = 10;
            stats_on_jump(p);   /* stats: EntityPlayer.jump */
        }
    } else {
        e->jumpTicks = 0;
    }
    e->moveStrafing *= 0.98f;
    e->moveForward *= 0.98f;
    e->randomYawVelocity *= 0.9f;
    /* EntityPlayer.travel */
    double ox = e->posX, oy = e->posY, oz = e->posZ;
    if (p->is_flying) {
        double my = e->motionY;
        float jmf = e->jumpMovementFactor;
        e->jumpMovementFactor = p->fly_speed * (float)(e->sprinting ? 2 : 1);
        entity_travel(e, e->moveStrafing, e->moveVertical, e->moveForward);
        e->motionY = my * 0.6;
        e->jumpMovementFactor = jmf;
        e->fallDistance = 0.0f;
    } else {
        entity_travel(e, e->moveStrafing, e->moveVertical, e->moveForward);
    }
    /* EntityPlayer.addMovementStat exhaustion */
    double dx = e->posX - ox, dy = e->posY - oy, dz = e->posZ - oz;
    int cm;
    if (is_inside_of_material(e, &MAT_WATER)) {
        cm = (int)round(sqrt(dx * dx + dy * dy + dz * dz) * 100.0);
        if (cm > 0) add_exhaustion(p, 0.01f * (float)cm * 0.01f);
    } else if (e->inWater) {
        cm = (int)round(sqrt(dx * dx + dz * dz) * 100.0);
        if (cm > 0) add_exhaustion(p, 0.01f * (float)cm * 0.01f);
    } else if (e->onGround) {
        cm = (int)round(sqrt(dx * dx + dz * dz) * 100.0);
        if (cm > 0 && e->sprinting) add_exhaustion(p, 0.1f * (float)cm * 0.01f);
    }
    (void)w;
}

void player_try_pickup(Player *p, Entity *it) {
    if (p->e.health <= 0.0f || it->pickupDelay > 0 || it->isDead) return;
    AABB area = aabb_grow(p->e.bb, 1.0, 0.5, 1.0);
    if (!aabb_intersects(area, it->bb)) return;
    int before = it->item.count;
    int id = it->item.id;
    player_add_item(p, &it->item);
    if (it->item.count < before) {
        stat_add_item(p, "stat.pickup.", id, before - it->item.count);   /* stats */
        World *w = p->e.world;
        world_play_sound(w, NULL, p->e.posX, p->e.posY, p->e.posZ, "entity.item.pickup", SC_PLAYERS, 0.2f,
                         ((jr_next_float(&w->rand) - jr_next_float(&w->rand)) * 0.7f + 1.0f) * 2.0f);
        world_spawn_particle(w, PT_ITEM_TAKE, it->posX, it->posY, it->posZ, (double)p->e.id, 0, 0, id);
    }
    if (it->item.count <= 0) it->isDead = 1;
}

void player_tick(Player *p) {
    Entity *e = &p->e;
    World *w = e->world;
    if (!world_is_chunk_loaded(w, floor_i(e->posX) >> 4, floor_i(e->posZ) >> 4)) return;
    e->lastTickPosX = e->posX; e->lastTickPosY = e->posY; e->lastTickPosZ = e->posZ;
    e->ticksExisted++;
    /* InventoryPlayer.decrementAnimations -> ItemStack.updateAnimation */
    for (int i = 0; i < INV_MAIN; i++) stack_tick_animation(&p->main[i]);
    for (int i = 0; i < INV_ARMOR; i++) stack_tick_animation(&p->armor[i]);
    stack_tick_animation(&p->offhand);
    if (p->dead) {
        if (!p->death_handled) { p->death_handled = 1; player_on_death(p); }
        if (++e->deathTime == 20) drop_death_xp(p);
        return;
    }
    /* EntityPlayer.onUpdate */
    e->noClip = p->game_type == 3;
    if (p->game_type == 3) e->onGround = 0;
    if (p->sleeping) { if (++p->sleep_timer > 100) p->sleep_timer = 100; }
    else if (p->sleep_timer > 0 && ++p->sleep_timer >= 110) p->sleep_timer = 0;
    living_base_tick(p);
    /* EntityPlayerSP.onLivingUpdate */
    p->sprinting_ticks_left++;
    if (p->sprint_toggle_timer > 0) p->sprint_toggle_timer--;
    p->prev_time_in_portal = p->time_in_portal;
    if (p->time_in_portal > 0.0f) p->time_in_portal -= 0.05f;
    if (p->time_in_portal < 0.0f) p->time_in_portal = 0.0f;
    int prev_jump = p->input.jump, prev_sneak = p->input.sneak;
    int was_forward = p->input.move_forward >= 0.8f;
    /* input has already been refreshed by the caller: MovementInputFromOptions.updatePlayerMoveState */
    (void)prev_sneak;
    AABB bb = e->bb;
    push_out_of_blocks(p, e->posX - (double)e->width * 0.35, bb.minY + 0.5, e->posZ + (double)e->width * 0.35);
    push_out_of_blocks(p, e->posX - (double)e->width * 0.35, bb.minY + 0.5, e->posZ - (double)e->width * 0.35);
    push_out_of_blocks(p, e->posX + (double)e->width * 0.35, bb.minY + 0.5, e->posZ - (double)e->width * 0.35);
    push_out_of_blocks(p, e->posX + (double)e->width * 0.35, bb.minY + 0.5, e->posZ + (double)e->width * 0.35);
    int can_sprint = (float)p->food.food_level > 6.0f || p->allow_flying;
    if (e->onGround && !p->input.sneak && !was_forward && p->input.move_forward >= 0.8f && !e->sprinting && can_sprint) {
        if (p->sprint_toggle_timer > 0 || p->sprint_key_down) set_sprinting(p, 1);
        else p->sprint_toggle_timer = 7;
    }
    if (!e->sprinting && p->input.move_forward >= 0.8f && can_sprint && p->sprint_key_down) set_sprinting(p, 1);
    if (e->sprinting && (p->input.move_forward < 0.8f || e->collidedHorizontally || !can_sprint)) set_sprinting(p, 0);
    if (p->allow_flying) {
        if (p->game_type == 3) {
            p->is_flying = 1;
        } else if (p->input.jump && !p->prev_jump_input) {
            if (p->fly_toggle_timer == 0) p->fly_toggle_timer = 7;
            else { p->is_flying = !p->is_flying; p->fly_toggle_timer = 0; }
        }
    }
    /* EntityPlayerSP.onLivingUpdate: charging a horse jump while riding a saddled horse. Holding jump fills the bar
     * (10 ticks to 1.0, then it sags toward 0.8); releasing it sends the power and blocks the bar for 10 ticks. */
    if (e->riding && entity_get_int(e->riding, "horse.saddled", 0)) {
        if (p->horse_jump_counter < 0 && ++p->horse_jump_counter == 0) p->horse_jump_power = 0.0f;
        if (p->prev_jump_input && !p->input.jump) {
            p->horse_jump_counter = -10;
            horse_set_jump_power(e->riding, floor_i(p->horse_jump_power * 100.0f));
            /* sendHorseJump: CPacketEntityAction START_RIDING_JUMP with the boost; the integrated server's
             * handleStartJump (rearing, stand sliding) is already done by horse_set_jump_power on the one entity */
            if (net_active()) net_send_entity_action_aux(EA_START_RIDING_JUMP, floor_i(p->horse_jump_power * 100.0f));
        } else if (!p->prev_jump_input && p->input.jump) {
            p->horse_jump_counter = 0;
            p->horse_jump_power = 0.0f;
        } else if (p->prev_jump_input) {
            p->horse_jump_counter++;
            p->horse_jump_power = p->horse_jump_counter < 10 ? (float)p->horse_jump_counter * 0.1f
                                : 0.8f + 2.0f / (float)(p->horse_jump_counter - 9) * 0.1f;
        }
    } else {
        p->horse_jump_power = 0.0f;
    }
    /* EntityPlayerSP.onLivingUpdate: pressing jump while falling (not flying) with a usable elytra sends
     * START_FALL_FLYING; the server (NetHandlerPlayServer.processEntityAction) then starts gliding unless the player
     * is in water. In single player that server side runs here. */
    if (p->input.jump && !p->prev_jump_input && !e->onGround && e->motionY < 0.0 && !entity_is_elytra_flying(e) &&
        !p->is_flying && elytra_is_usable(&p->armor[2])) {
        if (net_active()) net_send_entity_action(EA_START_FALL_FLYING);
        else if (!e->inWater) entity_try_start_elytra(e);
    }
    p->prev_jump_input = p->input.jump;
    (void)prev_jump;
    if (p->is_flying) {
        if (p->input.sneak) {
            p->input.move_strafe = (float)((double)p->input.move_strafe / 0.3);
            p->input.move_forward = (float)((double)p->input.move_forward / 0.3);
            e->motionY -= (double)(p->fly_speed * 3.0f);
        }
        if (p->input.jump) e->motionY += (double)(p->fly_speed * 3.0f);
    }
    /* EntityPlayer.onLivingUpdate */
    if (p->fly_toggle_timer > 0) p->fly_toggle_timer--;
    if (w->info.difficulty == 0) {
        if (e->health < 20.0f && e->ticksExisted % 20 == 0) entity_heal(e, 1.0f);
        if (p->food.food_level < 20 && e->ticksExisted % 10 == 0) p->food.food_level++;
    }
    p->prev_camera_yaw = p->camera_yaw;
    if (e->riding) {
        /* EntityPlayer.updateRidden: the vehicle steers from the passenger's movement input */
        e->moveStrafing = p->input.move_strafe;
        e->moveForward = p->input.move_forward;
        e->isJumping = p->input.jump;
        entity_player_update_ridden(e);
    } else {
        living_update(p);
    }
    /* EntityPlayer.onLivingUpdate: MOVEMENT_SPEED has the base walkSpeed (set by the server side), the sprint and
     * potion (Speed / Slowness) modifiers; its value becomes the AI move speed (setAIMoveSpeed) */
    sync_sprint_modifier(p);
    if (!w->is_remote) entity_living(e)->attr[ATTR_MOVEMENT_SPEED].base = (double)p->walk_speed;
    e->jumpMovementFactor = 0.02f;
    if (e->sprinting) e->jumpMovementFactor = (float)((double)e->jumpMovementFactor + (double)0.02f * 0.3);
    e->landMovementFactor = (float)entity_attribute(e, ATTR_MOVEMENT_SPEED);
    float horiz = (float)sqrt(e->motionX * e->motionX + e->motionZ * e->motionZ);
    float tilt = (float)(atan(-e->motionY * (double)0.2f) * 15.0);
    if (horiz > 0.1f) horiz = 0.1f;
    if (!e->onGround || e->health <= 0.0f) horiz = 0.0f;
    if (e->onGround || e->health <= 0.0f) tilt = 0.0f;
    p->camera_yaw += (horiz - p->camera_yaw) * 0.4f;
    e->cameraPitch += (tilt - e->cameraPitch) * 0.8f;
    if (e->onGround && p->is_flying && p->game_type != 3) p->is_flying = 0;
    if (!p->is_creative) food_tick(p);
    e->eyeHeight = player_get_eye_height(p);
    /* swing progress (EntityLivingBase.updateArmSwingProgress, 6 tick swing) */
    if (e->isSwingInProgress) {
        if (++e->swingProgressInt >= 6) { e->swingProgressInt = 0; e->isSwingInProgress = 0; }
    } else {
        e->swingProgressInt = 0;
    }
    e->swingProgress = (float)e->swingProgressInt / 6.0f;
    if (p->right_click_delay > 0) p->right_click_delay--;
    player_update_active_hand(p);
    /* item renderer equip progress */
    p->prev_equipped_progress = p->equipped_progress;
    p->equipped_progress = clampf(p->equipped_progress + 0.4f, 0.0f, 1.0f);
    if (e->health <= 0.0f) p->dead = 1;
}

/* ------------------------------------------------------------------ inventory */
int player_add_item(Player *p, ItemStack *st) {
    if (stack_empty(st)) return 0;
    if (p->is_creative && st->damage >= 0 && 0) { st->count = 0; return 1; }
    int max = stack_max_size(st);
    /* storeItemStack: selected slot, offhand, then first matching slot */
    if (max > 1) {
        int order[INV_MAIN + 1];
        int n = 0;
        order[n++] = p->current_item;
        for (int i = 0; i < INV_MAIN; i++) if (i != p->current_item) order[n++] = i;
        for (int k = 0; k < n && st->count > 0; k++) {
            ItemStack *s = &p->main[order[k]];
            if (stack_empty(s) || !stack_can_merge(s, st)) continue;
            int space = max - s->count;
            if (space <= 0) continue;
            int mv = st->count < space ? st->count : space;
            s->count += mv;
            st->count -= mv;
            s->animations_to_go = 5;            /* InventoryPlayer.addResource: the hotbar pop */
        }
    }
    for (int i = 0; i < INV_MAIN && st->count > 0; i++) {
        if (!stack_empty(&p->main[i])) continue;
        p->main[i] = stack_copy(st);
        if (p->main[i].count > max) p->main[i].count = max;
        st->count -= p->main[i].count;
        p->main[i].animations_to_go = 5;
    }
    return st->count <= 0;
}

void player_drop_item(Player *p, int full_stack) {
    ItemStack *held = player_held(p);
    if (stack_empty(held)) return;
    ItemStack drop = stack_copy(held);
    drop.count = full_stack ? held->count : 1;
    held->count -= drop.count;
    stat_add(p, "stat.drop", 1); stat_add_item(p, "stat.drop.", drop.id, drop.count);   /* stats */
    if (held->count <= 0) stack_free(held), memset(held, 0, sizeof *held);
    Entity *e = &p->e;
    World *w = e->world;
    Entity *it = entity_spawn_item(w, e->posX, e->posY - 0.30000001192092896 + (double)e->eyeHeight, e->posZ, drop);
    it->pickupDelay = 40;
    float f = 0.3f;
    it->motionX = (double)(-mh_sin(e->rotationYaw * 0.017453292f) * mh_cos(e->rotationPitch * 0.017453292f) * f);
    it->motionZ = (double)(mh_cos(e->rotationYaw * 0.017453292f) * mh_cos(e->rotationPitch * 0.017453292f) * f);
    it->motionY = (double)(-mh_sin(e->rotationPitch * 0.017453292f) * f + 0.1f);
    float a = jr_next_float(&w->rand) * 6.2831855f;
    f = 0.02f * jr_next_float(&w->rand);
    it->motionX += cos((double)a) * (double)f;
    it->motionY += (double)((jr_next_float(&w->rand) - jr_next_float(&w->rand)) * 0.1f);
    it->motionZ += sin((double)a) * (double)f;
}

void player_swing_arm(Player *p) {
    Entity *e = &p->e;
    if (net_active()) net_send_swing(0);
    if (!e->isSwingInProgress || e->swingProgressInt >= 3 || e->swingProgressInt < 0) {
        e->swingProgressInt = -1;
        e->isSwingInProgress = 1;
    }
}

/* ------------------------------------------------------------------ digging (PlayerControllerMP) */
int player_can_harvest(Player *p, BState s) {
    if (!blk_material(s)->requires_tool) return 1;
    return stack_can_harvest(player_held(p), s);
}

enum { ENCH_AQUA_AFFINITY = 6, ENCH_EFFICIENCY = 32, ENCH_SILK_TOUCH = 33, ENCH_FORTUNE = 35 };

/* EntityPlayer.getDigSpeed */
float player_dig_speed(Player *p, BState s) {
    ItemStack *held = player_held(p);
    float f = stack_destroy_speed(held, s);
    if (f > 1.0f) {
        int eff = ench_level(held, ENCH_EFFICIENCY);
        if (eff > 0 && !stack_empty(held)) f += (float)(eff * eff + 1);
    }
    int haste = entity_potion_amplifier(&p->e, EFF_HASTE);
    if (haste >= 0) f *= 1.0f + (float)(haste + 1) * 0.2f;
    int fatigue = entity_potion_amplifier(&p->e, EFF_MINING_FATIGUE);
    if (fatigue >= 0) f *= fatigue == 0 ? 0.3f : fatigue == 1 ? 0.09f : fatigue == 2 ? 0.0027f : 8.1e-4f;
    if (is_inside_of_material(&p->e, &MAT_WATER) && ench_level(&p->armor[3], ENCH_AQUA_AFFINITY) <= 0) f /= 5.0f;
    if (!p->e.onGround) f /= 5.0f;
    return f;
}

float player_relative_hardness(Player *p, BState s, int x, int y, int z) {
    const Block *b = bs_block(s);
    float h = b->cls->block_hardness(b, s, p->e.world, x, y, z);
    if (h < 0.0f) return 0.0f;
    if (!player_can_harvest(p, s)) return player_dig_speed(p, s) / h / 100.0f;
    return player_dig_speed(p, s) / h / 30.0f;
}

/* Block.canSilkHarvest: full-cube default state without a tile entity, plus the vanilla overrides */
static int can_silk_harvest(const Block *b) {
    switch (b->id) {
    case 20: case 30: case 79: case 95: case 101: case 102: case 130: case 160: case 169: return 1;   /* glass, web, ice, panes, ender chest, sea lantern */
    case 43: case 44: case 125: case 126: case 181: case 182: case 204: case 205:                      /* slabs (BlockSlab) */
    case 23: case 25: case 26: case 36: case 52: case 54: case 61: case 62: case 63: case 68: case 84: case 116: case 117:
    case 119: case 137: case 138: case 140: case 144: case 146: case 149: case 150: case 151: case 154: case 158: case 176:
    case 177: case 178: case 209: case 210: case 211: case 255: return 0;                               /* tile entity blocks */
    default:
        if (b->id >= 219 && b->id <= 234) return 0;                                                     /* shulker boxes */
        return blk_full_cube(b->default_state);
    }
}

/* Block.getSilkTouchDrop with the per-block overrides (leaves, logs, quartz pillars, lit lamp/ore, pillars, silverfish) */
static ItemStack silk_touch_drop(const Block *b, BState s) {
    int meta = b->cls->meta_from_state(b, s);
    switch (b->id) {
    case 17: case 18: case 161: case 162: return stack_make(b->id, 1, meta & 3);
    case 155: return stack_make(155, 1, meta == 3 || meta == 4 ? 2 : meta);
    case 124: return stack_make(123, 1, 0);
    case 74: return stack_make(73, 1, 0);
    case 170: case 216: case 202: return stack_make(b->id, 1, 0);
    case 97: {
        static const int ids[6] = {1, 4, 98, 98, 98, 98}, dmg[6] = {0, 0, 0, 1, 2, 3};
        int v = meta >= 0 && meta < 6 ? meta : 0;
        return stack_make(ids[v], 1, dmg[v]);
    }
    default: {
        const Item *it = item_by_id(b->id);
        return stack_make(b->id, 1, it && it->has_subtypes ? meta : 0);
    }
    }
}

/* Block.harvestBlock (with BlockLeaves/BlockTallGrass/... shears overrides and BlockIce) */
ItemStack tile_banner_item(World *w, int x, int y, int z);   /* blocks_containers.c: TileEntityBanner.getItem */
/* te_item: the tile entity's item captured before the block was removed (BlockBanner.harvestBlock drops
 * TileEntityBanner.getItem, patterns included); consumed here */
static void harvest_block(Player *p, const Block *b, World *w, int x, int y, int z, BState s, const ItemStack *tool, ItemStack *te_item) {
    add_exhaustion(p, 0.005f);
    stat_add_mined(p, s);   /* stats: Block.harvestBlock */
    if (!stack_empty(te_item)) {
        block_spawn_as_entity(w, x, y, z, *te_item);
        memset(te_item, 0, sizeof *te_item);
        return;
    }
    if (block_plants_harvest(b, w, &p->e, x, y, z, s, tool)) return;
    if (can_silk_harvest(b) && ench_level(tool, ENCH_SILK_TOUCH) > 0) {
        block_spawn_as_entity(w, x, y, z, silk_touch_drop(b, s));
        return;
    }
    if (b->id == 79 && w->dimension == -1) return;                    /* ice vaporizes in the nether */
    block_drop_as_item(b, w, x, y, z, s, ench_level(tool, ENCH_FORTUNE));
    if (b->id == 79) {
        const Material *below = blk_material(world_get_state(w, x, y - 1, z));
        if (below->blocks_movement || below->liquid) world_set_state(w, x, y, z, block_by_id(8)->default_state, 3);
    }
}

int player_destroy_block(Player *p, int x, int y, int z) {
    World *w = p->e.world;
    if (p->game_type == 3) return 0;
    /* PlayerControllerMP.onPlayerDestroyBlock / PlayerInteractionManager.tryHarvestBlock: hasLimitedInteractions
     * (adventure) without mayBuild needs a held item whose CanDestroy names the block; nothing else is checked */
    if (!player_can_destroy_block(&p->e, x, y, z)) return 0;
    ItemStack *held = player_held(p);
    const Item *it = item_by_id(held->id);
    if (p->is_creative && !stack_empty(held) && it && it->name && strstr(it->name, "_sword")) return 0;
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    if ((b->id == 137 || b->id == 210 || b->id == 211 || b->id == 255) && !p->is_creative) return 0;
    if (b->material == &MAT_AIR) return 0;
    world_play_event(w, NULL, 2001, x, y, z, (int)((uint32_t)b->id | ((uint32_t)b->cls->meta_from_state(b, s) << 12)));
    b->cls->on_harvested(b, w, x, y, z, s, &p->e);
    /* PlayerInteractionManager.tryHarvestBlock: the tile entity is fetched before removeBlock */
    ItemStack te_item = b->id == 176 || b->id == 177 ? tile_banner_item(w, x, y, z) : stack_make(0, 0, 0);
    int ok = world_set_state(w, x, y, z, BS_AIR, 11);
    if (ok) b->cls->on_player_destroy(b, w, x, y, z, s);
    p->dig_y = -1;
    if (p->is_creative) stack_free(&te_item);
    if (!p->is_creative) {
        /* Block.harvestBlock (the integrated server side): exhaustion + drops if harvestable */
        if (ok) {
            if (player_can_harvest(p, s)) harvest_block(p, b, w, x, y, z, s, held, &te_item);
        }
        stack_free(&te_item);   /* not harvested: the captured tile item is discarded */
        if (!stack_empty(held) && it && it->max_damage > 0) {
            float hardness = b->cls->block_hardness(b, s, w, x, y, z);
            if (hardness != 0.0f || (it->kind == ITEM_TOOL && strstr(it->name, "_sword"))) {
                held->damage += it->kind == ITEM_TOOL && strstr(it->name, "_sword") ? 2 : 1;
                if (held->damage > it->max_damage) {
                    stat_add_item(p, "stat.breakItem.", held->id, 1);   /* stats */
                    world_play_sound(w, NULL, p->e.posX, p->e.posY, p->e.posZ, "entity.item.break", SC_PLAYERS, 0.8f, 0.8f + jr_next_float(&w->rand) * 0.4f);
                    stack_free(held);
                    memset(held, 0, sizeof *held);
                }
            }
        }
    }
    return ok;
}

static void click_block_creative(Player *p, int x, int y, int z, Facing face) {
    World *w = p->e.world;
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    /* extinguishFire */
    int fx = x + FACE_DX[face], fy = y + FACE_DY[face], fz = z + FACE_DZ[face];
    if (BS_ID(world_get_state(w, fx, fy, fz)) == ID_FIRE) {
        world_play_event(w, NULL, 1009, fx, fy, fz, 0);
        world_set_air(w, fx, fy, fz);
        return;
    }
    (void)b;
    player_destroy_block(p, x, y, z);
}

void player_click_block(Player *p, int x, int y, int z, Facing face) {
    World *w = p->e.world;
    if (p->game_type == 3) return;
    if (!player_can_destroy_block(&p->e, x, y, z)) return;      /* adventure mode: CanDestroy */
    if (p->is_creative) {
        if (net_active()) net_send_dig(DIG_START, x, y, z, face);
        click_block_creative(p, x, y, z, face);
        p->block_hit_delay = 5;
        return;
    }
    if (p->is_hitting && p->dig_x == x && p->dig_y == y && p->dig_z == z) return;
    if (net_active()) {
        if (p->is_hitting) net_send_dig(DIG_ABORT, p->dig_x, p->dig_y, p->dig_z, p->dig_face);
        net_send_dig(DIG_START, x, y, z, face);
    }
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    int solid = b->material != &MAT_AIR;
    /* extinguish fire in front of the face (the integrated server does this on START_DESTROY_BLOCK) */
    int fx = x + FACE_DX[face], fy = y + FACE_DY[face], fz = z + FACE_DZ[face];
    if (BS_ID(world_get_state(w, fx, fy, fz)) == ID_FIRE) {
        world_play_event(w, NULL, 1009, fx, fy, fz, 0);
        world_set_air(w, fx, fy, fz);
    }
    if (solid && p->cur_block_damage == 0.0f) b->cls->on_clicked(b, w, x, y, z, &p->e);
    if (solid && player_relative_hardness(p, s, x, y, z) >= 1.0f) {
        player_destroy_block(p, x, y, z);
    } else {
        p->is_hitting = 1;
        p->dig_x = x; p->dig_y = y; p->dig_z = z;
        p->dig_face = face;
        p->cur_block_damage = 0.0f;
        p->step_sound_counter = 0.0f;
    }
}

int player_damage_block(Player *p, int x, int y, int z, Facing face) {
    World *w = p->e.world;
    if (!player_can_destroy_block(&p->e, x, y, z)) return 0;    /* adventure mode: CanDestroy */
    if (p->block_hit_delay > 0) { p->block_hit_delay--; return 1; }
    if (p->is_creative) {
        p->block_hit_delay = 5;
        if (net_active()) net_send_dig(DIG_START, x, y, z, face);
        click_block_creative(p, x, y, z, face);
        return 1;
    }
    if (p->is_hitting && p->dig_x == x && p->dig_y == y && p->dig_z == z) {
        BState s = world_get_state(w, x, y, z);
        const Block *b = bs_block(s);
        if (b->material == &MAT_AIR) { p->is_hitting = 0; return 0; }
        p->cur_block_damage += player_relative_hardness(p, s, x, y, z);
        if (fmodf(p->step_sound_counter, 4.0f) == 0.0f)
            world_play_sound(w, NULL, x + 0.5, y + 0.5, z + 0.5, sound_type_hit(b->sound), SC_NEUTRAL,
                             (sound_type_volume(b->sound) + 1.0f) / 8.0f, sound_type_pitch(b->sound) * 0.5f);
        p->step_sound_counter += 1.0f;
        if (p->cur_block_damage >= 1.0f) {
            p->is_hitting = 0;
            if (net_active()) net_send_dig(DIG_STOP, x, y, z, face);
            player_destroy_block(p, x, y, z);
            p->cur_block_damage = 0.0f;
            p->step_sound_counter = 0.0f;
            p->block_hit_delay = 5;
        }
        return 1;
    }
    player_click_block(p, x, y, z, face);
    return 1;
}

void player_reset_digging(Player *p) {
    if (p->is_hitting) {
        if (net_active()) net_send_dig(DIG_ABORT, p->dig_x, p->dig_y, p->dig_z, 0);
        p->is_hitting = 0;
        p->cur_block_damage = 0.0f;
    }
}

int player_use_item_on_block(Player *p, int x, int y, int z, Facing face, Vec3d hit, int hand) {
    World *w = p->e.world;
    ItemStack *st = hand ? &p->offhand : player_held(p);
    float hx = (float)(hit.x - x), hy = (float)(hit.y - y), hz = (float)(hit.z - z);
    if (net_active()) net_send_use_item_on_block(x, y, z, face, hand, hx, hy, hz);
    int done = 0;
    if (p->game_type != 3) {
        BState s = world_get_state(w, x, y, z);
        const Block *b = bs_block(s);
        if ((!entity_is_sneaking(&p->e) || (stack_empty(player_held(p)) && stack_empty(&p->offhand))) &&
            b->cls->on_activated(b, w, x, y, z, s, &p->e, hand, face, hx, hy, hz))
            done = 1;
    }
    if (done || p->game_type == 3) return 1;
    if (stack_empty(st)) return 0;
    if (p->game_type == 2) {
        /* EntityPlayer.canPlayerEdit: in adventure mode an item may only change the world next to a block its
         * CanPlaceOn list names. The target is where a block item would go: the clicked block when replaceable. */
        const Block *cb = bs_block(world_get_state(w, x, y, z));
        int px = x, py = y, pz = z;
        if (!cb->cls->is_replaceable(cb, w, x, y, z)) { px += FACE_DX[face]; py += FACE_DY[face]; pz += FACE_DZ[face]; }
        if (!player_can_edit(&p->e, px, py, pz, face, st)) return 0;
    }
    AdvUseSnapshot adv_use; adv_use_begin(&adv_use, p, hand, x, y, z, face);   /* advancements: placed_block / useItem */
    if (p->is_creative) {
        int dmg = st->damage, cnt = st->count;
        int r = entity_item_use_on_block(w, &p->e, st, hand, x, y, z, face, hx, hy, hz);
        if (r == 0) r = stack_use_on_block(st, &p->e, w, x, y, z, hand, face, hx, hy, hz);
        adv_use_end(&adv_use, r);   /* advancements */
        st->damage = dmg;
        st->count = cnt;
        return r > 0;
    }
    int r = entity_item_use_on_block(w, &p->e, st, hand, x, y, z, face, hx, hy, hz);
    if (r == 0) r = stack_use_on_block(st, &p->e, w, x, y, z, hand, face, hx, hy, hz);
    adv_use_end(&adv_use, r);   /* advancements */
    if (st->count <= 0) { stack_free(st); memset(st, 0, sizeof *st); }
    return r > 0;
}

/* PlayerInteractionManager.processRightClick: in creative the server puts the original count (and damage, for a
 * damageable item) back on whatever stack the item left in the hand. An emptied stack (armour, elytra) therefore
 * reappears, a used-up empty map or bottle keeps its count, and a single bottle filled with water stays a water
 * bottle (the returned stack gets the old count). Nothing happens when the stack did not change. */
static void creative_restore_held(Player *p, ItemStack *st, const ItemStack *before) {
    if (!p->is_creative) return;
    if (st->id == before->id && st->count == before->count && st->damage == before->damage) return;
    if (stack_empty(st) || st->count <= 0) {
        stack_free(st);
        *st = stack_copy(before);
        return;
    }
    st->count = before->count;
    const Item *it = item_by_id(st->id);
    if (it && it->max_damage > 0) st->damage = before->damage;
}

int player_use_item(Player *p, int hand) {
    if (p->game_type == 3) return 0;
    if (net_active()) net_send_use_item(hand);
    ItemStack *st = hand ? &p->offhand : player_held(p);
    if (stack_empty(st)) return 0;
    if (player_cooldown_active(&p->e, st->id)) return 0;          /* CooldownTracker */
    AdvUseSnapshot adv_use; adv_use_begin(&adv_use, p, hand, 0, 0, 0, -1);   /* advancements: filled_bucket / useItem */
    ItemStack before = p->is_creative ? stack_copy(st) : stack_make(0, 0, 0);
    int er = entity_item_right_click(p->e.world, &p->e, st, hand);
    adv_use_end(&adv_use, er);   /* advancements */
    if (er != 0) {
        creative_restore_held(p, st, &before);
        stack_free(&before);
        if (st->count <= 0) { stack_free(st); memset(st, 0, sizeof *st); }
        return er > 0;
    }
    const Item *it = item_by_id(st->id);
    if (!it || !it->cls || !it->cls->on_item_right_click) { stack_free(&before); return 0; }
    int r = it->cls->on_item_right_click(it, p->e.world, &p->e, hand);
    adv_use_end(&adv_use, r);   /* advancements */
    creative_restore_held(p, st, &before);
    stack_free(&before);
    if (st->count <= 0) { stack_free(st); memset(st, 0, sizeof *st); }
    return r > 0;
}

void player_pick_block(Player *p, int x, int y, int z) {
    World *w = p->e.world;
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    if (b->material == &MAT_AIR) return;
    int dmg = 0;
    int id = b->cls->pick_item(b, w, x, y, z, s, &dmg);
    if (id <= 0) return;
    /* InventoryPlayer.setPickedItemStack */
    for (int i = 0; i < 9; i++) {
        if (p->main[i].id == id && p->main[i].damage == dmg && p->main[i].count > 0) { p->current_item = i; return; }
    }
    if (!p->is_creative) {
        for (int i = 9; i < INV_MAIN; i++) {
            if (p->main[i].id == id && p->main[i].damage == dmg && p->main[i].count > 0) {
                ItemStack tmp = p->main[p->current_item];
                p->main[p->current_item] = p->main[i];
                p->main[i] = tmp;
                return;
            }
        }
        return;
    }
    int slot = -1;
    for (int i = 0; i < 9; i++) if (stack_empty(&p->main[i])) { slot = i; break; }
    if (slot < 0) slot = p->current_item;
    else p->current_item = slot;
    stack_free(&p->main[slot]);
    p->main[slot] = stack_make(id, 1, dmg);
}

/* EntityPlayer.dropItem(stack, dropAround = true, traceItem = false): used when the inventory spills on death */
static void drop_around(Player *p, ItemStack st) {
    Entity *e = &p->e;
    Entity *it = entity_spawn_item(e->world, e->posX, e->posY - 0.30000001192092896 + (double)e->eyeHeight, e->posZ, st);
    if (!it) return;
    it->pickupDelay = 40;
    float f = jr_next_float(&e->rand) * 0.5f;
    float f1 = jr_next_float(&e->rand) * 6.2831855f;
    it->motionX = (double)(-mh_sin(f1) * f);
    it->motionZ = (double)(mh_cos(f1) * f);
    it->motionY = 0.20000000298023224;
}

static int keep_inventory(World *w) { return gamerule_int(w, "keepInventory", 0); }

/* EntityPlayer.onDeath: spill the inventory (curse-of-vanishing items are destroyed first) and give the body its
 * death motion. The XP orbs follow twenty ticks later (EntityLivingBase.onDeathUpdate). */
void player_on_death(Player *p) {
    Entity *e = &p->e;
    if (!keep_inventory(e->world) && p->game_type != 3) {
        ItemStack *lists[3] = {p->main, p->armor, &p->offhand};
        int sizes[3] = {INV_MAIN, INV_ARMOR, 1};
        for (int l = 0; l < 3; l++)                          /* destroyVanishingCursedItems */
            for (int i = 0; i < sizes[l]; i++)
                if (!stack_empty(&lists[l][i]) && ench_level(&lists[l][i], 71) > 0) {
                    stack_free(&lists[l][i]);
                    memset(&lists[l][i], 0, sizeof(ItemStack));
                }
        for (int l = 0; l < 3; l++)                          /* InventoryPlayer.dropAllItems */
            for (int i = 0; i < sizes[l]; i++)
                if (!stack_empty(&lists[l][i])) {
                    drop_around(p, lists[l][i]);
                    memset(&lists[l][i], 0, sizeof(ItemStack));
                }
    }
    float yaw = (e->attackedAtYaw + e->rotationYaw) * 0.017453292f;
    e->motionX = (double)(-mh_cos(yaw) * 0.1f);
    e->motionZ = (double)(-mh_sin(yaw) * 0.1f);
    e->motionY = 0.1;
    entity_extinguish(e);
    e->sprinting = 0;
}

/* EntityLivingBase.onDeathUpdate at deathTime 20 with EntityPlayer.getExperiencePoints */
static void drop_death_xp(Player *p) {
    Entity *e = &p->e;
    if (keep_inventory(e->world) || p->game_type == 3 || !gamerule_int(e->world, "doMobLoot", 1)) return;
    int xp = p->xp_level * 7;
    if (xp > 100) xp = 100;
    while (xp > 0) {
        int part = xp_orb_split(xp);
        xp -= part;
        entity_spawn_xp_orb(e->world, e->posX, e->posY, e->posZ, part);
    }
}

void player_respawn(Player *p) {
    Entity *e = &p->e;
    p->dead = 0;
    e->health = 20.0f;
    e->deathTime = 0;
    e->fire = 0;
    e->fallDistance = 0.0f;
    e->air = 300;
    p->food.food_level = 20;
    p->food.saturation = 5.0f;
    p->food.exhaustion = 0.0f;
    p->death_handled = 0;
    combat_clear_death_message(e);
    e->motionX = e->motionY = e->motionZ = 0.0;
    /* the inventory was spilled when the player died (player_on_death); the new player keeps XP only under
     * keepInventory (PlayerList.recreatePlayerEntity -> EntityPlayer.copyFrom) */
    if (!keep_inventory(e->world)) { p->xp_level = 0; p->xp_total = 0; p->xp = 0; }
    /* PlayerList.recreatePlayerEntity + EntityPlayer.getBedSpawnLocation: the bed (or a forced spawn point) is used
     * only while it is still valid; otherwise "tile.bed.notValid" and the world spawn, and the bed is forgotten. */
    int placed = 0;
    if (p->has_spawn) {
        World *w = e->world;
        world_get_chunk(w, p->spawn_x >> 4, p->spawn_z >> 4);
        int ox, oy, oz;
        if (BS_ID(world_get_state(w, p->spawn_x, p->spawn_y, p->spawn_z)) == ID_BED) {
            if (bed_get_safe_exit_location(w, p->spawn_x, p->spawn_y, p->spawn_z, 0, &ox, &oy, &oz)) {
                entity_set_location_and_angles(e, ox + 0.5, oy + 0.1, oz + 0.5, 0.0f, 0.0f);
                placed = 1;
            }
        } else if (p->spawn_forced) {
            const Block *b0 = bs_block(world_get_state(w, p->spawn_x, p->spawn_y, p->spawn_z));
            const Block *b1 = bs_block(world_get_state(w, p->spawn_x, p->spawn_y + 1, p->spawn_z));
            if (!b0->material->solid && !b0->material->liquid && !b1->material->solid && !b1->material->liquid) {
                entity_set_location_and_angles(e, p->spawn_x + 0.5, p->spawn_y + 0.1, p->spawn_z + 0.5, 0.0f, 0.0f);
                placed = 1;
            }
        }
        if (!placed) {
            p->has_spawn = 0;
            if (g_client_hooks.status_message) g_client_hooks.status_message(g_client_hooks.ctx, p, "tile.bed.notValid", 0);
        }
    }
    if (!placed) {
        player_spawn_at_world_spawn(p);
    } else {
        while (e->posY < 256.0 && world_collides_with_any(e->world, e, e->bb))   /* move up out of any collision */
            entity_set_position(e, e->posX, e->posY + 1.0, e->posZ);
    }
    e->motionX = e->motionY = e->motionZ = 0.0;
}
