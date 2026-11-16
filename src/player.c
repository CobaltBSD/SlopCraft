/* player.c - EntityPlayerSP / EntityPlayer / FoodStats / InventoryPlayer / PlayerControllerMP for the local player. */
#include "player.h"
#include "mods.h"
#include "world.h"
#include "blocks_internal.h"
#include "events.h"
#include "net.h"
#include "entity_internal.h"
#include "advancements.h"   /* advancements + statistics hooks */
#include "render.h"        /* chunks_note_edit: SC_EDITLAG times an edit to the frame that shows it */
#include <stdlib.h>
#include <string.h>

void entity_travel(Entity *e, float strafe, float vertical, float forward);
int  entity_handle_water_movement(Entity *e);
void entity_create_running_particles(Entity *e);   /* entity.c: Entity.createRunningParticles */
void living_death_poof(Entity *e);                 /* entity_living.c: onDeathUpdate's twenty puffs */
Entity *world_add_entity(World *w, Entity *e);
Entity *entity_spawn_item(World *w, double x, double y, double z, ItemStack stack);
const char *sound_type_break(SoundTypeId t);
const char *sound_type_hit(SoundTypeId t);
float sound_type_volume(SoundTypeId t);
float sound_type_pitch(SoundTypeId t);
float liquid_height_percent(int level);
void player_update_active_hand(Player *p);
int  item_is_block_item(const Item *it);              /* item.c */
void stack_on_block_destroyed(ItemStack *s, World *w, BState state, int x, int y, int z, Entity *e);   /* item.c */

int player_xp_seed(Player *p);   /* gui_enchant.c */
void horse_set_jump_power(Entity *e, int n);          /* mobs_passive2.c: IJumpingMount.setJumpPower */
void gui_ender_items_load(const Nbt *player_tag);     /* gui_containers.c */
void gui_ender_items_save(Nbt *player_tag);
int  stack_tags_equal(const ItemStack *a, const ItemStack *b);   /* item.c: ItemStack.areItemStackTagsEqual */
void tutorial_on_hit_block(World *w, int x, int y, int z, BState state, float progress);   /* tutorial.c */
Nbt *tile_get(World *w, int x, int y, int z);                   /* tileentity.c */

/* EntityPlayerSP.getHorseJumpPower, for the HUD jump bar */
float player_horse_jump_power(const Player *p) { return p->horse_jump_power; }

static void add_exhaustion(Player *p, float f);
void player_wake_up_ex(Player *p, int immediately, int set_spawn);   /* glue.c: EntityPlayer.wakeUpPlayer */

/* EntityPlayer.jump: EntityLivingBase.jump (getJumpUpwardsMotion plus (amplifier + 1) * 0.1 with Jump Boost, and
 * the sprint nudge), then the exhaustion and the statistic EntityPlayer adds on top.  The server calls it too,
 * from NetHandlerPlayServer.processPlayer, where the client's packet is what says the player left the ground. */
void player_jump(Player *p) {
    Entity *e = &p->e;
    e->motionY = (double)0.42f;
    int jb = entity_potion_amplifier(e, EFF_JUMP_BOOST);
    if (jb >= 0) e->motionY += (double)((float)(jb + 1) * 0.1f);
    if (e->sprinting) {
        float f = e->rotationYaw * ((float)M_PI / 180.0f);
        e->motionX -= (double)(mh_sin(f) * 0.2f);
        e->motionZ += (double)(mh_cos(f) * 0.2f);
    }
    e->isAirBorne = 1;
    mods_event_living_jump(e);   /* the end of EntityLivingBase.jump: ForgeHooks.onLivingJump */
    add_exhaustion(p, e->sprinting ? 0.2f : 0.05f);
    e->jumpTicks = 10;
    stats_on_jump(p);
}

void player_on_death(Player *p);
static void drop_death_xp(Player *p);
int  bed_get_safe_exit_location(World *w, int x, int y, int z, int tries, int *ox, int *oy, int *oz);   /* blocks_containers.c */
int  block_spectator_open_container(World *w, int x, int y, int z, Entity *player);                  /* blocks_containers.c */
const char *i18n_fmt(const char *key, ...);                                                           /* gui.c */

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
    p->auto_jump_enabled = 1;   /* EntityPlayerSP.autoJumpEnabled = true until onUpdateWalkingPlayer reads the option */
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
    stack_free(&p->dig_item);
    nbt_free(p->e.raw_nbt);   /* Tags / CommandStats (commands agent) */
    free(p->e.passengers);
    void entity_free_living(Entity *e);   /* entity.c: attributes, modifiers, combat tracker, shoulder parrots */
    entity_free_living(&p->e);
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

/* EntityPlayerSP.isRowingBoat: the flag updateRidden left (dismountRidingEntity clears it, hence the riding test) */
int player_is_rowing_boat(const Player *p) { return p->rowing_boat && p->e.riding; }

/* EntityPlayer.getEyeHeight: 0.4 while gliding (or while updateSize has left the 0.6 x 0.6 gliding box) */
float player_get_eye_height(const Player *p) {
    if (p->sleeping) return 0.2f;
    if (entity_is_sneaking(&p->e) || p->e.height == 1.65f) return 1.62f - 0.08f;
    if (entity_is_elytra_flying(&p->e) || p->e.height == 0.6f) return 0.4f;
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
    e->portal_cooldown = (int)nbt_int(t, "PortalCooldown", 0);   /* Entity.readFromNBT: timeUntilPortal */
    p->portal.time_until_portal = e->portal_cooldown;           /* which for a player is PortalState's */
    const Nbt *np = nbt_get(t, "enteredNetherPosition");
    if (np && np->type == TAG_COMPOUND)
        adv_set_entered_nether(p, nbt_double(np, "x", 0.0), nbt_double(np, "y", 0.0), nbt_double(np, "z", 0.0));
    if (nbt_get(t, "UUIDMost") && nbt_get(t, "UUIDLeast")) {
        e->uuid_most = nbt_int(t, "UUIDMost", 0);
        e->uuid_least = nbt_int(t, "UUIDLeast", 0);
    }
    /* Entity.readFromNBT: the Tags set and the CommandStats (CommandResultStats) live in raw_nbt, where commands.c
     * reads and writes them for every entity (commands agent) */
    nbt_free(e->raw_nbt);
    e->raw_nbt = NULL;
    for (int k = 0; k < 2; k++) {
        const Nbt *v = nbt_get(t, k ? "CommandStats" : "Tags");
        if (!v || v->type != (k ? TAG_COMPOUND : TAG_LIST)) continue;
        if (!e->raw_nbt) e->raw_nbt = nbt_new(TAG_COMPOUND, NULL);
        Nbt *c = nbt_clone(v);
        free(c->name);
        c->name = xstrdup(k ? "CommandStats" : "Tags");
        nbt_add(e->raw_nbt, c);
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
    /* EntityPlayer.readEntityFromNBT: SleepTimer, and a player saved asleep wakes up at once (wakeUpPlayer(true,
     * true, false)) with bedLocation the block it lies in */
    p->sleep_timer = (int)(int16_t)nbt_int(t, "SleepTimer", 0);
    if (p->sleeping) {
        p->bed_x = floor_i(e->posX); p->bed_y = floor_i(e->posY); p->bed_z = floor_i(e->posZ);
        if (e->world) player_wake_up_ex(p, 1, 0);
        else { entity_set_size(e, 0.6f, 1.8f); p->sleeping = 0; p->sleep_timer = 0; }
    }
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
    nbt_set_int(t, TAG_INT, "PortalCooldown", p->portal.time_until_portal);   /* a player's timeUntilPortal */
    /* Entity.writeToNBT: Tags when there are any, CommandStats when a stat is set (commands agent) */
    for (int k = 0; e->raw_nbt && k < 2; k++) {
        const Nbt *v = nbt_get(e->raw_nbt, k ? "CommandStats" : "Tags");
        if (!v || v->count == 0) continue;
        Nbt *c = nbt_clone(v);
        free(c->name);
        c->name = xstrdup(k ? "CommandStats" : "Tags");
        nbt_add(t, c);
    }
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
    double nether[3];
    if (adv_entered_nether((Player *)p, nether)) {                /* EntityPlayerMP.enteredNetherPosition */
        Nbt *np = nbt_new(TAG_COMPOUND, "enteredNetherPosition");
        nbt_set_double(np, TAG_DOUBLE, "x", nether[0]);
        nbt_set_double(np, TAG_DOUBLE, "y", nether[1]);
        nbt_set_double(np, TAG_DOUBLE, "z", nether[2]);
        nbt_add(t, np);
    }
    nbt_add(t, adv_recipe_book_write("recipeBook"));
    return t;
}

void player_spawn_at_world_spawn(Player *p) {
    World *w = p->e.world;
    int sx, sy, sz;
    world_spawn_point(w, &sx, &sy, &sz);           /* World.getSpawnPoint: inside the world border */
    int x = sx, z = sz;
    /* EntityPlayerMP(...): outside an adventure-mode world, a random spot within the spawnRadius gamerule (default
     * 10) of the world spawn - no further than the world border allows, and at least 1 - drawn from the new
     * player's own Random */
    if (w->has_sky_light && w->info.game_type != 2) {
        int n = gamerule_int(w, "spawnRadius", 10);
        if (n < 0) n = 0;
        int j = floor_i(wb_closest_distance(world_border(w), (double)sx, (double)sz));
        if (j < n) n = j;
        if (j <= 1) n = 1;
        x += jr_next_int_n(&p->e.rand, n * 2 + 1) - n;
        z += jr_next_int_n(&p->e.rand, n * 2 + 1) - n;
    }
    world_get_chunk(w, x >> 4, z >> 4);
    int y = world_get_top_solid_or_liquid(w, x, z);
    if (y < sy && x == sx && z == sz) y = sy;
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
/* [entities] EntityPlayer.addExhaustion: nothing while capabilities.disableDamage (creative / spectator), then
 * FoodStats.addExhaustion (capped at 40) */
/* FoodStats.addExhaustion: capped at 40, no game-mode test (onUpdate's own regeneration cost uses it directly) */
static void food_add_exhaustion(FoodStats *fs, float f) {
    fs->exhaustion = f + fs->exhaustion < 40.0f ? fs->exhaustion + f : 40.0f;
}

static void add_exhaustion(Player *p, float f) {
    if (p->disable_damage || p->e.world->is_remote) return;
    food_add_exhaustion(&p->food, f);
}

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
    /* [entities] EntityPlayer.shouldHeal: below the maximum health (Health Boost hearts refill too) */
    int should_heal = p->e.health > 0.0f && p->e.health < entity_max_health(&p->e);
    if (regen && fs->saturation > 0.0f && should_heal && fs->food_level >= 20) {
        if (++fs->food_timer >= 10) {
            float f = fs->saturation < 6.0f ? fs->saturation : 6.0f;
            entity_heal(&p->e, f / 6.0f);
            food_add_exhaustion(fs, f);
            fs->food_timer = 0;
        }
    } else if (regen && fs->food_level >= 18 && should_heal) {
        if (++fs->food_timer >= 80) {
            entity_heal(&p->e, 1.0f);
            food_add_exhaustion(fs, 6.0f);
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
    /* spawnRunningParticles: the sprint dust, from the player's own Random on both sides (the client's draws it) */
    if (e->sprinting && !e->inWater) entity_create_running_particles(e);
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
        int in_wall = 0;
        for (int i = 0; i < 8; i++) {
            int bx = floor_i(e->posX + (double)(((float)((i >> 0) % 2) - 0.5f) * e->width * 0.8f));
            int by = floor_i(e->posY + (double)e->eyeHeight + (double)(((float)((i >> 1) % 2) - 0.5f) * 0.1f));
            int bz = floor_i(e->posZ + (double)(((float)((i >> 2) % 2) - 0.5f) * e->width * 0.8f));
            if (!e->noClip && blk_causes_suffocation(world_get_state(w, bx, by, bz)) && !p->sleeping) {
                entity_attack(e, DMG_IN_WALL, 1.0f);
                in_wall = 1;
                break;
            }
        }
        /* else, for a player outside the world border by more than its damage buffer: damageAmount per block beyond
         * the buffer, at least 1, as IN_WALL (the client's attackEntityFrom does nothing, so only the server's) */
        WorldBorder *wb = world_border(w);
        double beyond, amount;
        if (!in_wall && !w->is_remote && !wb_contains_bb(wb, e->bb) &&
            (beyond = wb_closest_distance(wb, e->posX, e->posZ) + wb->damage_buffer) < 0.0 && (amount = wb->damage_amount) > 0.0) {
            int dmg = floor_i(-beyond * amount);
            entity_attack(e, DMG_IN_WALL, (float)(dmg > 1 ? dmg : 1));
        }
        if (is_inside_of_material(e, &MAT_WATER) && !p->disable_damage) {
            if (entity_potion_amplifier(e, EFF_WATER_BREATHING) < 0) {
                int resp = ench_level(&p->armor[3], 5);                 /* Respiration on the helmet */
                if (!(resp > 0 && jr_next_int_n(&e->rand, resp + 1) > 0)) e->air--;
                if (e->air == -20) {
                    e->air = 0;
                    for (int i = 0; i < 8; i++) {
                        float a = jr_float_diff(&e->rand);
                        float b = jr_float_diff(&e->rand);
                        float c = jr_float_diff(&e->rand);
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

/* Block.getCollisionBoundingBox(state, world, pos) != NULL_AABB (the state as the world has it) */
static int aj_collision_box(World *w, int x, int y, int z, AABB *box) {
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    AABB dummy;
    return b->cls->collision_box(b, s, w, x, y, z, box ? box : &dummy);
}

/* AxisAlignedBB.intersects(Vec3d, Vec3d): the box spanned by the two points */
static int aj_intersects(AABB b, const double p[3], const double q[3]) {
    return b.minX < fmax(p[0], q[0]) && b.maxX > fmin(p[0], q[0]) && b.minY < fmax(p[1], q[1]) &&
           b.maxY > fmin(p[1], q[1]) && b.minZ < fmax(p[2], q[2]) && b.maxZ > fmin(p[2], q[2]);
}

/* EntityPlayerSP.updateAutoJump(dx, dz), from EntityPlayerSP.move with how far that move took the player: walking
 * into a step up of more than half a block (and no more than the jump reaches) sets autoJumpTime, which the next
 * onLivingUpdate turns into a held jump key */
void player_update_auto_jump(Player *p, float dx, float dz) {
    Entity *e = &p->e;
    World *w = e->world;
    if (!p->auto_jump_enabled) return;   /* isAutoJumpEnabled */
    if (p->auto_jump_time > 0 || !e->onGround || e->sneaking || e->riding) return;
    float vx = p->input.move_strafe, vy = p->input.move_forward;   /* MovementInput.getMoveVector */
    if (vx == 0.0f && vy == 0.0f) return;
    double from[3] = {e->posX, e->bb.minY, e->posZ};                           /* vec3d */
    double to[3] = {e->posX + (double)dx, e->bb.minY, e->posZ + (double)dz};  /* vec3d2 */
    double mx = (double)dx, my = 0.0, mz = (double)dz;                         /* vec3d3 */
    float speed = e->landMovementFactor;                                       /* getAIMoveSpeed */
    float len2 = (float)(mx * mx + my * my + mz * mz);
    if (len2 <= 0.001f) {   /* standing against the step: the way the input points instead */
        float a = speed * vx, b = speed * vy;
        float s = mh_sin(e->rotationYaw * 0.017453292f), c = mh_cos(e->rotationYaw * 0.017453292f);
        mx = (double)(a * c - b * s);
        mz = (double)(b * c + a * s);
        len2 = (float)(mx * mx + my * my + mz * mz);
        if (len2 <= 0.001f) return;
    }
    float inv = (float)mh_fast_inv_sqrt((double)len2);
    double dir[3] = {mx * (double)inv, my * (double)inv, mz * (double)inv};   /* vec3d4 */
    /* Entity.getForward: Vec3d.fromPitchYaw(rotationPitch, rotationYaw) */
    float fc = mh_cos(-e->rotationYaw * 0.017453292f - 3.1415927f), fs = mh_sin(-e->rotationYaw * 0.017453292f - 3.1415927f);
    float pc = -mh_cos(-e->rotationPitch * 0.017453292f);
    float dot = (float)((double)(fs * pc) * dir[0] + (double)(fc * pc) * dir[2]);
    if (dot < -0.15f) return;
    int bx = floor_i(e->posX), by = floor_i(e->bb.maxY), bz = floor_i(e->posZ);
    if (aj_collision_box(w, bx, by, bz, NULL)) return;   /* the head is free */
    by++;
    if (aj_collision_box(w, bx, by, bz, NULL)) return;   /* and the block above it */
    float reach_up = 1.2f;
    int amp = entity_potion_amplifier(e, EFF_JUMP_BOOST);
    if (amp >= 0) reach_up += (float)(amp + 1) * 0.75f;
    float ahead = fmaxf(speed * 7.0f, 1.0f / inv);
    double a[3] = {from[0], from[1], from[2]};                                                       /* vec3d6 */
    double b[3] = {to[0] + dir[0] * (double)ahead, to[1] + dir[1] * (double)ahead, to[2] + dir[2] * (double)ahead};
    float wd = e->width, ht = e->height;
    double top_y = b[1] + (double)ht;
    AABB area = aabb(fmin(a[0], b[0]) - (double)wd, fmin(a[1], top_y), fmin(a[2], b[2]) - (double)wd,
                     fmax(a[0], b[0]) + (double)wd, fmax(a[1], top_y), fmax(a[2], b[2]) + (double)wd);
    a[1] += (double)0.51f;
    b[1] += (double)0.51f;
    /* vec3d4.crossProduct(0, 1, 0) scaled by half the width: the two sides of the player's path */
    double half = (double)(wd * 0.5f);
    double side[3] = {(dir[1] * 0.0 - dir[2] * 1.0) * half, (dir[2] * 0.0 - dir[0] * 0.0) * half, (dir[0] * 1.0 - dir[1] * 0.0) * half};
    double l0[3], l1[3], r0[3], r1[3];
    for (int k = 0; k < 3; k++) { l0[k] = a[k] - side[k]; l1[k] = b[k] - side[k]; r0[k] = a[k] + side[k]; r1[k] = b[k] + side[k]; }
    BoxList list = {0};
    world_get_collision_boxes(w, e, area, &list);   /* World.getCollisionBoxes(this, bb): blocks, border, entities */
    const float JAVA_FLOAT_MIN = 1.40129846e-45f;   /* Float.MIN_VALUE */
    float top = JAVA_FLOAT_MIN;
    for (int i = 0; i < list.count; i++) {
        AABB box = list.boxes[i];
        if (!aj_intersects(box, l0, l1) && !aj_intersects(box, r0, r1)) continue;
        top = (float)box.maxY;
        int cx = floor_i(box.minX + (box.maxX - box.minX) * 0.5), cy = floor_i(box.minY + (box.maxY - box.minY) * 0.5);
        int cz = floor_i(box.minZ + (box.maxZ - box.minZ) * 0.5);   /* new BlockPos(getCenter()) */
        for (int n = 1; (float)n < reach_up; n++) {
            AABB above;
            if (aj_collision_box(w, cx, cy + n, cz, &above)) {
                top = (float)above.maxY + (float)(cy + n);
                if ((double)top - e->bb.minY > (double)reach_up) { free(list.boxes); return; }
            }
            if (n > 1) {
                by++;
                if (aj_collision_box(w, bx, by, bz, NULL)) { free(list.boxes); return; }
            }
        }
        break;
    }
    free(list.boxes);
    if (top == JAVA_FLOAT_MIN) return;
    float rise = (float)((double)top - e->bb.minY);
    if (rise <= 0.5f || rise > reach_up) return;
    p->auto_jump_time = 1;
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
            player_jump(p);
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

/* EntityPlayer.addMovementStat's exhaustion for a move of (dx, dy, dz), not riding: diving and swimming 0.01 per
 * metre, sprinting on the ground 0.1 per metre (walking and crouching add 0.0). The statistics themselves are
 * stats.c's. NetHandlerPlayServer.processPlayer calls it with the change each movement packet made. */
void player_add_movement_exhaustion(Player *p, double dx, double dy, double dz) {
    Entity *e = &p->e;
    if (e->riding) return;
    if (is_inside_of_material(e, &MAT_WATER)) {
        int i = (int)lroundf(sqrtf((float)(dx * dx + dy * dy + dz * dz)) * 100.0f);
        if (i > 0) add_exhaustion(p, 0.01f * (float)i * 0.01f);
    } else if (e->inWater) {
        int j = (int)lroundf(sqrtf((float)(dx * dx + dz * dz)) * 100.0f);
        if (j > 0) add_exhaustion(p, 0.01f * (float)j * 0.01f);
    } else if (entity_is_on_ladder(e)) {
        /* climbing: a statistic only */
    } else if (e->onGround) {
        int k = (int)lroundf(sqrtf((float)(dx * dx + dz * dz)) * 100.0f);
        if (k > 0 && e->sprinting) add_exhaustion(p, 0.1f * (float)k * 0.01f);
    }
}

/* [entities] InventoryPlayer.storeItemStack: the selected slot, the off hand (40), then the main inventory, for a
 * slot that canMergeStacks (same item, damage, tags, stackable, below both limits); -1 none */
static int inv_store_slot(Player *p, const ItemStack *st) {
    ItemStack *cur = &p->main[p->current_item];
    #define CAN_MERGE(s) (!stack_empty(s) && stack_can_merge((s), st) && (s)->count < stack_max_size(s) && (s)->count < 64)
    if (CAN_MERGE(cur)) return p->current_item;
    if (CAN_MERGE(&p->offhand)) return 40;
    for (int i = 0; i < INV_MAIN; i++) if (CAN_MERGE(&p->main[i])) return i;
    #undef CAN_MERGE
    return -1;
}

static int inv_first_empty(Player *p) {
    for (int i = 0; i < INV_MAIN; i++) if (stack_empty(&p->main[i])) return i;
    return -1;
}

/* [entities] InventoryPlayer.addResource(slot, stack) / storePartialItemStack: returns what is left */
static int inv_store_partial(Player *p, ItemStack *st) {
    int slot = inv_store_slot(p, st);
    if (slot < 0) slot = inv_first_empty(p);
    if (slot < 0) return st->count;
    ItemStack *dst = slot == 40 ? &p->offhand : &p->main[slot];
    int i = st->count;
    if (stack_empty(dst)) {
        *dst = stack_copy(st);
        dst->count = 0;
    }
    int j = i;
    if (i > stack_max_size(dst) - dst->count) j = stack_max_size(dst) - dst->count;
    if (j > 64 - dst->count) j = 64 - dst->count;
    if (j == 0) return i;
    dst->count += j;
    dst->animations_to_go = 5;
    return i - j;
}

/* [entities] InventoryPlayer.addItemStackToInventory = add(-1, stack): a damaged item takes the first empty slot, any
 * other fills slot by slot while that makes progress. True when the last pass stored something (so a stack that
 * only partly fits reports false), and in creative mode a stack that did not fit at all vanishes (true). */
int player_inv_add_stack(Player *p, ItemStack *st) {
    if (stack_empty(st)) return 0;
    const Item *it = item_by_id(st->id);
    if (it && it->max_damage > 0 && !(st->tag && nbt_int(st->tag, "Unbreakable", 0)) && st->damage > 0) {   /* isItemDamaged */
        int j = inv_first_empty(p);
        if (j >= 0) {
            p->main[j] = stack_copy(st);
            p->main[j].animations_to_go = 5;
            st->count = 0;
            return 1;
        }
        if (p->is_creative) { st->count = 0; return 1; }
        return 0;
    }
    int i;
    do {
        i = st->count;
        st->count = inv_store_partial(p, st);
    } while (st->count > 0 && st->count < i);
    if (st->count == i && p->is_creative) { st->count = 0; return 1; }
    return st->count < i;
}

/* [entities] EntityItem.onCollideWithPlayer: no pickup delay, the Owner rule (nobody else until 200 ticks before it
 * despawns), the inventory takes it; then onItemPickup (the client's sound and particle), the stat counts the whole
 * stack. audit: a partly fitting stack counted as picked up, the Owner was ignored and the sound played at the player
 * from World.rand */
void player_try_pickup(Player *p, Entity *it) {
    if (p->e.health <= 0.0f || it->isDead || stack_empty(&it->item)) return;
    AABB area = aabb_grow(p->e.bb, 1.0, 0.5, 1.0);
    if (!aabb_intersects(area, it->bb)) return;
    if (it->pickupDelay != 0) return;
    if (it->item_owner && 6000 - it->age > 200 && strcmp(it->item_owner, entity_player_name(&p->e))) return;
    int n = it->item.count, id = it->item.id;
    if (!p->e.world->is_remote && !mods_event_item_pickup(p->e.world, &p->e, it, id, n)) return;   /* EntityItemPickupEvent */
    if (!player_inv_add_stack(p, &it->item)) return;
    /* [luaevents] FMLCommonHandler.firePlayerItemPickupEvent: what the inventory took, before onItemPickup */
    if (!p->e.world->is_remote) mods_event_item_picked_up(&p->e, it, id, n - (it->item.count > 0 ? it->item.count : 0));
    entity_on_item_pickup(&p->e, it, n);
    if (it->item.count <= 0) { entity_set_dead(it); it->item.count = n; }
    stat_add_item(p, "stat.pickup.", id, n);   /* stats */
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
        /* EntityPlayer.onDeath (the spilled inventory) and the XP orbs are the server's: on a WorldClient they
         * would be items and orbs nobody else has (player_server_tick drops the real ones) */
        int remote = w && w->is_remote;
        if (!p->death_handled) { p->death_handled = 1; if (!remote) player_on_death(p); }
        if (++e->deathTime == 20) {
            if (!remote) drop_death_xp(p);
            living_death_poof(e);   /* onDeathUpdate's puffs: the client's own world draws them */
        }
        return;
    }
    /* EntityPlayer.onUpdate */
    e->noClip = p->game_type == 3;
    if (p->game_type == 3) e->onGround = 0;
    if (p->sleeping) { if (++p->sleep_timer > 100) p->sleep_timer = 100; }
    else if (p->sleep_timer > 0 && ++p->sleep_timer >= 110) p->sleep_timer = 0;
    if (e->world && e->world->is_remote) entity_player_tick_client(p);   /* cooldowns, effect timers */
    if (e->world && e->world->is_remote) mods_event_living_update(e);  /* EntityLivingBase.onUpdate's on the client */
    living_base_tick(p);
    /* EntityPlayerSP.onLivingUpdate */
    p->sprinting_ticks_left++;
    if (p->sprint_toggle_timer > 0) p->sprint_toggle_timer--;
    /* EntityPlayerSP.onLivingUpdate's portal timer is one if/else-if/else, and dimension_tick (called right after
     * this from run_tick) owns all of it. Repeating the decay branch here subtracted 0.05 every tick before
     * dimension_tick added its 0.0125, so time_in_portal never rose above 0.0125 and the view never warped. */
    int prev_jump = p->input.jump;
    /* The input has already been refreshed by the caller (MovementInputFromOptions.updatePlayerMoveState), so the
     * edge these tests need is the value from the previous tick - EntityPlayerSP's bl4 and bl3, sampled before the
     * refresh. Reading p->input here instead makes "!was_forward && move_forward >= 0.8" a contradiction and the
     * double tap never arms the timer. */
    int was_forward = p->prev_move_forward >= 0.8f;
    int was_sneaking = p->prev_sneak_input;
    /* autoJumpTime: the jump updateAutoJump asked for holds the jump key for this tick (bl5) */
    int auto_jumped = 0;
    if (p->auto_jump_time > 0) {
        p->auto_jump_time--;
        auto_jumped = 1;
        p->input.jump = 1;
    }
    AABB bb = e->bb;
    push_out_of_blocks(p, e->posX - (double)e->width * 0.35, bb.minY + 0.5, e->posZ + (double)e->width * 0.35);
    push_out_of_blocks(p, e->posX - (double)e->width * 0.35, bb.minY + 0.5, e->posZ - (double)e->width * 0.35);
    push_out_of_blocks(p, e->posX + (double)e->width * 0.35, bb.minY + 0.5, e->posZ - (double)e->width * 0.35);
    push_out_of_blocks(p, e->posX + (double)e->width * 0.35, bb.minY + 0.5, e->posZ + (double)e->width * 0.35);
    int can_sprint = (float)p->food.food_level > 6.0f || p->allow_flying;
    if (e->onGround && !was_sneaking && !was_forward && p->input.move_forward >= 0.8f && !e->sprinting && can_sprint) {
        if (p->sprint_toggle_timer > 0 || p->sprint_key_down) set_sprinting(p, 1);
        else p->sprint_toggle_timer = 7;
    }
    if (!e->sprinting && p->input.move_forward >= 0.8f && can_sprint && p->sprint_key_down) set_sprinting(p, 1);
    if (e->sprinting && (p->input.move_forward < 0.8f || e->collidedHorizontally || !can_sprint)) set_sprinting(p, 0);
    if (p->allow_flying) {
        if (p->game_type == 3) {
            p->is_flying = 1;
        } else if (p->input.jump && !p->prev_jump_input && !auto_jumped) {   /* an auto-jump is no double tap */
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
    /* EntityPlayerSP's bl3 / bl4 for the next tick. Recorded here, before the flying branch below rescales
     * move_forward, so what the double tap sees is the input as the player gave it. */
    p->prev_move_forward = p->input.move_forward;
    p->prev_sneak_input = p->input.sneak;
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
    /* [entities] peaceful regeneration needs naturalRegeneration and heals up to the maximum health */
    if (w->info.difficulty == 0 && strcmp(nbt_string(w->info.game_rules, "naturalRegeneration", "true"), "false")) {
        if (e->health < entity_max_health(e) && e->ticksExisted % 20 == 0) entity_heal(e, 1.0f);
        if (p->food.food_level < 20 && e->ticksExisted % 10 == 0) p->food.food_level++;
    }
    p->prev_camera_yaw = p->camera_yaw;
    if (e->riding) {
        /* EntityPlayer.updateRidden: the vehicle steers from the passenger's movement input */
        e->moveStrafing = p->input.move_strafe;
        e->moveForward = p->input.move_forward;
        e->isJumping = p->input.jump;
        entity_player_update_ridden(e);
        /* EntityPlayerSP.updateRidden: rowingBoat = riding a boat (still, after super.updateRidden) with a movement
         * key held; EntityBoat.updateInputs is the boat's own (mobs_misc.c boat_control reads the input) */
        p->rowing_boat = e->riding && entity_is_type(e->riding, "boat") &&
                         (p->input.left_down || p->input.right_down || p->input.forward_down || p->input.back_down);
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
    if (!w->is_remote) food_tick(p);   /* [entities] FoodStats.onUpdate in every game mode (exhaustion gated above) */
    entity_count_elytra_ticks(e);      /* EntityLivingBase.onUpdate: ticksElytraFlying */
    entity_player_update_size(e);      /* EntityPlayer.onUpdate: updateSize */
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
    if (e->health <= 0.0f) p->dead = 1;
}

/* EntityPlayerMP.onUpdateEntity -> EntityPlayer.onUpdate, the parts a server's player needs that nothing else on the
 * server does for it (server_players.c's sv_player_tick calls this once a tick for every served player): its
 * movement is the client's, and the potions, cooldowns, combat tracker and entity collisions are
 * entity_player_tick_extras, but Entity.onEntityUpdate's fire, lava and void damage, EntityLivingBase's
 * suffocation, drowning and hurtTime / hurtResistantTime countdown, EntityLivingBase.updateActiveHand (eating,
 * drinking, the bow's draw), EntityPlayer.onUpdate's creative extinguish and FoodStats.onUpdate (hunger,
 * regeneration, starvation) and onLivingUpdate's peaceful regeneration only ever ran in player_tick, which is the
 * client's own player's. Without them a served player never stopped burning, never drowned, never got hungry or
 * healed, and after the first hit was immune to anything no stronger than it (hurtResistantTime stuck at 20). */
void player_server_tick(Player *p) {
    Entity *e = &p->e;
    World *w = e->world;
    if (!w || w->is_remote) return;
    e->ticksExisted++;                                   /* World.updateEntityWithOptionalForce */
    if (p->dead) {
        /* EntityPlayer.onDeath's inventory.dropAllItems, and onDeathUpdate's XP orbs twenty ticks later - which a
         * served player never had either, so it respawned still carrying everything it died with */
        if (!p->death_handled) { p->death_handled = 1; player_on_death(p); }
        if (++e->deathTime == 20) {
            drop_death_xp(p);
            living_death_poof(e);   /* the server's show nothing, but its Random moves as vanilla's */
        }
        return;
    }
    /* EntityPlayer.onUpdate's first lines: a spectator passes through blocks and is never on the ground */
    e->noClip = p->game_type == 3;
    if (p->game_type == 3) e->onGround = 0;
    living_base_tick(p);
    player_update_active_hand(p);
    if (e->fire > 0 && p->disable_damage) e->fire = 0;   /* EntityPlayer.onUpdate: isBurning() && disableDamage */
    if (w->info.difficulty == 0 && strcmp(nbt_string(w->info.game_rules, "naturalRegeneration", "true"), "false")) {
        if (e->health < entity_max_health(e) && e->ticksExisted % 20 == 0) entity_heal(e, 1.0f);
        if (p->food.food_level < 20 && e->ticksExisted % 10 == 0) p->food.food_level++;
    }
    /* EntityLivingBase.onLivingUpdate -> travel -> Entity.move(SELF, motion): the server moves its EntityPlayerMP
     * every tick (player_server_travel; NetHandlerPlayServer.update puts it back at firstGood afterwards), and what
     * outlasts that move is its doBlockCollisions - which is what keeps a player who stands still in a portal "in"
     * it every tick, since the client sends a position only when it moves or every 20 ticks. A player that is not
     * an EntityPlayerMP still gets the collisions where it stands. A spectator's move is noClip. */
    if (p->is_mp) player_server_travel(p);
    else if (!e->noClip) entity_do_block_collisions(e);
    if (p->dead) return;
    /* EntityLivingBase.onUpdate's ticksElytraFlying after the travel (updateElytra wears the elytra out by it: without
     * the count it stayed 0 and a served player's elytra never lost durability), then EntityPlayer.onUpdate's
     * updateSize, which the eye height follows */
    if (p->is_mp) entity_count_elytra_ticks(e);
    entity_player_update_size(e);
    e->eyeHeight = player_get_eye_height(p);
    food_tick(p);
}

/* EntityLivingBase.onLivingUpdate's movement for an EntityPlayerMP, which runs it like any living entity on the
 * server (isServerWorld) with no input of its own - moveStrafing / moveForward / isJumping are only what
 * CPacketInput leaves while riding - so what it does is let gravity, friction, a knockback and the elytra act on
 * the server's motion. NetHandlerPlayServer.update puts the player back at the start position straight afterwards
 * (server_players.c), so the motion is what survives: it is what the "moved too quickly" test subtracts and what
 * START_FALL_FLYING checks (motionY < 0). EntityPlayer.travel's flight branch and addMovementStat's exhaustion
 * come with it; a rider is moved by its vehicle instead. */
void player_server_travel(Player *p) {
    Entity *e = &p->e;
    if (e->jumpTicks > 0) e->jumpTicks--;
    if (fabs(e->motionX) < 0.003) e->motionX = 0.0;
    if (fabs(e->motionY) < 0.003) e->motionY = 0.0;
    if (fabs(e->motionZ) < 0.003) e->motionZ = 0.0;
    if (e->health <= 0.0f || p->sleeping) {               /* isMovementBlocked */
        e->isJumping = 0;
        e->moveStrafing = e->moveForward = e->randomYawVelocity = 0.0f;
    }
    if (e->isJumping) {
        if (e->inWater || entity_is_in_lava(e)) e->motionY += (double)0.04f;
        else if (e->onGround && e->jumpTicks == 0) { player_jump(p); e->jumpTicks = 10; }
    } else {
        e->jumpTicks = 0;
    }
    e->moveStrafing *= 0.98f;
    e->moveForward *= 0.98f;
    e->randomYawVelocity *= 0.9f;
    living_update_elytra(e);
    if (e->riding) return;
    double ox = e->posX, oy = e->posY, oz = e->posZ;
    e->jumpMovementFactor = 0.02f;                        /* EntityPlayer.onLivingUpdate: speedInAir */
    if (e->sprinting) e->jumpMovementFactor = (float)((double)e->jumpMovementFactor + (double)0.02f * 0.3);
    if (p->is_flying) {
        double my = e->motionY;
        float jmf = e->jumpMovementFactor;
        e->jumpMovementFactor = p->fly_speed * (float)(e->sprinting ? 2 : 1);
        entity_travel(e, e->moveStrafing, e->moveVertical, e->moveForward);
        e->motionY = my * 0.6;
        e->jumpMovementFactor = jmf;
        e->fallDistance = 0.0f;
        living_stop_elytra(e);
    } else {
        entity_travel(e, e->moveStrafing, e->moveVertical, e->moveForward);
    }
    player_add_movement_exhaustion(p, e->posX - ox, e->posY - oy, e->posZ - oz);
}

/* ------------------------------------------------------------------ inventory */
int player_add_item(Player *p, ItemStack *st) {
    if (stack_empty(st)) return 0;
    int max = stack_max_size(st);
    /* storeItemStack: selected slot, off hand (slot 40), then the first matching slot */
    if (max > 1) {
        ItemStack *order[INV_MAIN + 1];
        int n = 0;
        order[n++] = &p->main[p->current_item];
        order[n++] = &p->offhand;
        for (int i = 0; i < INV_MAIN; i++) if (i != p->current_item) order[n++] = &p->main[i];
        for (int k = 0; k < n && st->count > 0; k++) {
            ItemStack *s = order[k];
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
    /* InventoryPlayer.add: a creative player absorbs whatever would not fit. Vanilla has this twice - the
     * undamaged path when a round stored nothing (`count == n2 && isCreativeMode`) and the damaged path when
     * there was no empty slot (`n < 0 && isCreativeMode`) - and both set the count to 0 and return true. */
    if (st->count > 0 && p->is_creative) { st->count = 0; return 1; }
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
    entity_item_set_thrower(it, entity_player_name(e));   /* [entities] dropItem(..., traceItem = true) */
    float f = 0.3f;
    it->motionX = (double)(-mh_sin(e->rotationYaw * 0.017453292f) * mh_cos(e->rotationPitch * 0.017453292f) * f);
    it->motionZ = (double)(mh_cos(e->rotationYaw * 0.017453292f) * mh_cos(e->rotationPitch * 0.017453292f) * f);
    it->motionY = (double)(-mh_sin(e->rotationPitch * 0.017453292f) * f + 0.1f);
    /* [entities] the player's own Random (audit: World.rand) */
    float a = jr_next_float(&e->rand) * 6.2831855f;
    f = 0.02f * jr_next_float(&e->rand);
    it->motionX += cos((double)a) * (double)f;
    it->motionY += (double)(jr_float_diff(&e->rand) * 0.1f);
    it->motionZ += sin((double)a) * (double)f;
    /* EntityPlayer.dropItem(boolean) goes through ForgeHooks.onPlayerTossEvent: ItemTossEvent; a cancelled toss has
     * no item (the stack is gone from the hand all the same, as under Forge) */
    if (!w->is_remote && !mods_event_item_toss(it, e)) entity_set_dead(it);
}

/* The client's half of the actions below: EntityPlayerSP tells the server what it just did. With the world split
 * (server.h) a client Player and the server's own Player for the same human exist in one process and net_active()
 * is true for both, so the test has to be the Player's own world: a WorldClient is the client's, a WorldServer is
 * not. Without it NetHandlerPlayServer's handler, which calls straight into these functions, would run the client's
 * sender and hand itself back the packet it had just processed - an endless loop inside one conn_poll. */
static int sends_to_server(const Player *p) { return net_active() && p->e.world && p->e.world->is_remote; }

void player_swing_arm(Player *p) { player_swing_hand(p, 0); }

/* EntityPlayerSP.swingArm(hand): EntityLivingBase.swingArm, then CPacketAnimation with that hand */
void player_swing_hand(Player *p, int hand) {
    Entity *e = &p->e;
    if (!e->isSwingInProgress || e->swingProgressInt >= 3 || e->swingProgressInt < 0) {
        e->swingProgressInt = -1;
        e->isSwingInProgress = 1;
        e->swinging_hand = hand;
    }
    if (sends_to_server(p)) net_send_swing(hand);
}

/* ------------------------------------------------------------------ digging (PlayerControllerMP) */
int player_can_harvest(Player *p, BState s) {
    /* EntityPlayer.canHarvestBlock ends in ForgeEventFactory.doPlayerHarvestCheck: PlayerEvent.HarvestCheck */
    int can = !blk_material(s)->requires_tool || stack_can_harvest(player_held(p), s);
    return mods_event_harvest_check(&p->e, s, can);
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
    /* Forge's getDigSpeed(state, pos) ends in ForgeEventFactory.getBreakSpeed: PlayerEvent.BreakSpeed; below 0, the
     * block is not broken at all (ForgeHooks.blockStrength) */
    float speed = mods_event_break_speed(&p->e, x, y, z, s, player_dig_speed(p, s));
    if (speed < 0.0f) return 0.0f;
    if (!player_can_harvest(p, s)) return speed / h / 100.0f;
    return speed / h / 30.0f;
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
static void harvest_block(Player *p, const Block *b, World *w, int x, int y, int z, BState s, const ItemStack *tool, ItemStack *te_item,
                          int te_named) {
    if (te_named) {
        /* [blocks] BlockContainer.harvestBlock with a custom-named tile entity (IWorldNameable.hasCustomName): the
         * statistic and exhaustion, then new ItemStack(getItemDropped, quantityDropped) renamed, instead of the
         * normal drops */
        add_exhaustion(p, 0.005f);
        stat_add_mined(p, s);
        if (!stack_empty(te_item)) block_spawn_as_entity(w, x, y, z, *te_item);
        memset(te_item, 0, sizeof *te_item);
        return;
    }
    if (!stack_empty(te_item)) {
        /* [blocks] BlockBanner.harvestBlock with its tile entity only spawns TileEntityBanner.getItem: it does not
         * call Block.harvestBlock, so there is no mined statistic and no exhaustion */
        block_spawn_as_entity(w, x, y, z, *te_item);
        memset(te_item, 0, sizeof *te_item);
        return;
    }
    add_exhaustion(p, 0.005f);
    stat_add_mined(p, s);   /* stats: Block.harvestBlock */
    if (block_plants_harvest(b, w, &p->e, x, y, z, s, tool)) return;
    if (can_silk_harvest(b) && ench_level(tool, ENCH_SILK_TOUCH) > 0) {
        if (mods_listened(MOD_EV_HARVEST_DROPS)) {
            /* Forge: the silk touch drop through ForgeEventFactory.fireBlockHarvesting(items, ..., 0, 1.0f, true) */
            ItemStack one = silk_touch_drop(b, s);
            ItemStack *drops = xmalloc(sizeof *drops);
            int nd = 0;
            float ch = 1.0f;
            if (!stack_empty(&one)) drops[nd++] = one; else stack_free(&one);
            mods_event_harvest_drops(w, x, y, z, s, &p->e, 0, 1, &ch, &drops, &nd);
            for (int i = 0; i < nd; i++) block_spawn_as_entity(w, x, y, z, drops[i]);
            free(drops);
            return;
        }
        block_spawn_as_entity(w, x, y, z, silk_touch_drop(b, s));
        return;
    }
    if (b->id == 79 && w->dimension == -1) return;                    /* ice vaporizes in the nether */
    block_set_harvester(&p->e);                                       /* Forge's harvesters.set(player) */
    block_drop_as_item(b, w, x, y, z, s, ench_level(tool, ENCH_FORTUNE));
    block_set_harvester(NULL);
    if (b->id == 79) {
        const Material *below = blk_material(world_get_state(w, x, y - 1, z));
        if (below->blocks_movement || below->liquid) world_set_state(w, x, y, z, block_by_id(8)->default_state, 3);
    }
}

/* ItemStack.onBlockDestroyed for the held stack (item.c: each item class's own wear, Unbreaking, the break effect and
 * the statistics); PlayerControllerMP / PlayerInteractionManager empty the hand when it broke */
static void wear_tool_on_break(Player *p, BState s, World *w, int x, int y, int z) {
    ItemStack *held = player_held(p);
    if (stack_empty(held)) return;
    stack_on_block_destroyed(held, w, s, x, y, z, &p->e);
    if (held->count <= 0) { stack_free(held); memset(held, 0, sizeof *held); }
}

int player_destroy_block(Player *p, int x, int y, int z) {
    chunks_note_edit(x, y, z);      /* SC_EDITLAG: time this edit to the frame that shows it (render.h) */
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
    /* The mods' block-break event (Forge's BlockEvent.BreakEvent), after the checks vanilla makes and before
     * anything is done: cancelling it leaves the sound, the particles, the drops and the block itself alone, so
     * "cancelled" really means nothing happened. Returns 1 immediately when no mod is loaded. */
    if (!mods_event_block_break(w, &p->e, x, y, z, s)) return 0;
    /* PlayerInteractionManager.tryHarvestBlock: world.playEvent(player, 2001, ...) - everyone but the breaker,
     * whose own client already played it (PlayerControllerMP.onPlayerDestroyBlock). With NULL here the server
     * sent the breaker an SPacketEffect as well, and every block broke with its sound twice. */
    world_play_event(w, &p->e, 2001, x, y, z, (int)((uint32_t)b->id | ((uint32_t)b->cls->meta_from_state(b, s) << 12)));
    {
        /* a Forge block on the server: the rest of tryHarvestBlock is the mod's Java - removedByPlayer, onPlayerDestroy
         * and harvestBlock with the tile entity taken before the removal (an IndustrialCraft machine's getDrops adds
         * its inventory from it) - with the engine's tool wear after, as below */
        const ModBlockDef *md = w->is_remote ? NULL : mods_block_def(b->id);
        int can = !p->is_creative && player_can_harvest(p, s);
        int r = md && md->java > 0 && g_forge_block_harvest_hook ? g_forge_block_harvest_hook(md->java, w, x, y, z, s, &p->e, can) : -1;
        if (r >= 0) {
            p->dig_y = -1;
            if (r && can) stat_add_mined(p, s);   /* Block.harvestBlock's addStat, in the engine's statistics */
            if (!p->is_creative) wear_tool_on_break(p, s, w, x, y, z);
            return r;
        }
    }
    b->cls->on_harvested(b, w, x, y, z, s, &p->e);
    /* PlayerInteractionManager.tryHarvestBlock: the tile entity is fetched before removeBlock */
    ItemStack te_item = b->id == 176 || b->id == 177 ? tile_banner_item(w, x, y, z) : stack_make(0, 0, 0);
    if (b->id == 26 && bs_get(s, &PROP_BED_PART) == 0) {
        /* [blocks] BlockBed.harvestBlock: the head with its TileEntityBed only spawns a bed of the tile colour (no
         * statistic, no exhaustion); the foot goes through Block.harvestBlock and drops nothing */
        int tile_bed_color(World *w, int x, int y, int z);   /* tileentity.c: -1 without a tile */
        int color = tile_bed_color(w, x, y, z);
        if (color >= 0) te_item = stack_make(355, 1, color < 16 ? color : 0);   /* EnumDyeColor.byMetadata */
    }
    /* [blocks] BlockContainer.harvestBlock: chests, furnaces, dispensers, droppers, hoppers, brewing stands, beacons and
     * enchanting tables whose tile entity has a custom name (shulker boxes clear theirs in breakBlock) */
    static const int NAMEABLE[] = {54, 146, 61, 62, 23, 158, 154, 117, 138, 116};
    int te_named = 0;
    for (size_t i = 0; i < sizeof NAMEABLE / sizeof NAMEABLE[0] && !te_named; i++) {
        if (b->id != NAMEABLE[i]) continue;
        const Nbt *t = tile_get(w, x, y, z);
        const char *name = t ? nbt_string(t, "CustomName", NULL) : NULL;
        if (!name || !name[0]) break;
        int fortune = ench_level(held, ENCH_FORTUNE);
        int item = b->cls->item_dropped(b, s, &w->rand, fortune);
        te_named = 1;
        if (item <= 0) break;                                          /* Items.AIR: nothing */
        te_item = stack_make(item, b->cls->quantity_dropped(b, s, 0, &w->rand), 0);
        te_item.tag = nbt_new(TAG_COMPOUND, "tag");
        nbt_set_string(nbt_add(te_item.tag, nbt_new(TAG_COMPOUND, "display")), "Name", name);
    }
    int ok = world_set_state(w, x, y, z, BS_AIR, 11);
    if (ok) b->cls->on_player_destroy(b, w, x, y, z, s);
    p->dig_y = -1;
    if (p->is_creative) stack_free(&te_item);
    if (!p->is_creative) {
        /* PlayerInteractionManager.tryHarvestBlock: canHarvestBlock and a copy of the held stack are taken first, the
         * held stack is worn (onBlockDestroyed), then Block.harvestBlock (exhaustion + drops) runs with the copy, so
         * a tool that breaks on this block still applies its Fortune or Silk Touch */
        int can = player_can_harvest(p, s);
        ItemStack tool = stack_copy(held);
        wear_tool_on_break(p, s, w, x, y, z);
        if (ok && can) harvest_block(p, b, w, x, y, z, s, &tool, &te_item, te_named);
        stack_free(&tool);
        stack_free(&te_item);   /* not harvested: the captured tile item is discarded */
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
        world_play_event(w, &p->e, 1009, fx, fy, fz, 0);   /* World.extinguishFire: playEvent(player, 1009) */
        world_set_air(w, fx, fy, fz);
        return;
    }
    (void)b;
    player_destroy_block(p, x, y, z);
}

/* PlayerControllerMP.isHittingPosition: the same block, and the held item still the one the digging started with
 * (same item and tags, and the same metadata unless it is damageable) */
static int is_hitting_position(Player *p, int x, int y, int z) {
    const ItemStack *held = player_held(p), *was = &p->dig_item;
    int same = stack_empty(was) && stack_empty(held);
    if (!stack_empty(was) && !stack_empty(held)) {
        const Item *it = item_by_id(held->id);
        same = held->id == was->id && stack_tags_equal(held, was) && ((it && it->max_damage > 0) || held->damage == was->damage);
    }
    return p->dig_x == x && p->dig_y == y && p->dig_z == z && same;
}

void player_click_block(Player *p, int x, int y, int z, Facing face) {
    World *w = p->e.world;
    if (p->game_type == 3) return;
    if (!player_can_destroy_block(&p->e, x, y, z)) return;      /* adventure mode: CanDestroy */
    if (!wb_contains_block(world_border(w), x, z)) return;      /* nothing outside the world border is hit */
    if (p->is_creative) {
        tutorial_on_hit_block(w, x, y, z, world_get_state(w, x, y, z), 1.0f);   /* [gui] Tutorial.onHitBlock */
        if (net_active()) net_send_dig(DIG_START, x, y, z, face);
        click_block_creative(p, x, y, z, face);
        p->block_hit_delay = 5;
        return;
    }
    if (p->is_hitting && is_hitting_position(p, x, y, z)) return;
    if (net_active()) {
        if (p->is_hitting) net_send_dig(DIG_ABORT, p->dig_x, p->dig_y, p->dig_z, p->dig_face);
        net_send_dig(DIG_START, x, y, z, face);
    }
    BState s = world_get_state(w, x, y, z);
    tutorial_on_hit_block(w, x, y, z, s, 0.0f);   /* [gui] Tutorial.onHitBlock */
    const Block *b = bs_block(s);
    int solid = b->material != &MAT_AIR;
    /* extinguish fire in front of the face: PlayerInteractionManager.onBlockClicked does it on START_DESTROY_BLOCK
     * (server_play.c). PlayerControllerMP.clickBlock does not touch it in survival, so a client world only hears of
     * it from the server; a world nobody serves (a test's own) does it here. */
    int fx = x + FACE_DX[face], fy = y + FACE_DY[face], fz = z + FACE_DZ[face];
    if (!w->is_remote && BS_ID(world_get_state(w, fx, fy, fz)) == ID_FIRE) {
        world_play_event(w, &p->e, 1009, fx, fy, fz, 0);   /* World.extinguishFire: playEvent(player, 1009) */
        world_set_air(w, fx, fy, fz);
    }
    if (solid && p->cur_block_damage == 0.0f) b->cls->on_clicked(b, w, x, y, z, &p->e);
    if (solid && player_relative_hardness(p, s, x, y, z) >= 1.0f) {
        player_destroy_block(p, x, y, z);
    } else {
        p->is_hitting = 1;
        p->dig_x = x; p->dig_y = y; p->dig_z = z;
        p->dig_face = face;
        stack_free(&p->dig_item);
        p->dig_item = stack_empty(player_held(p)) ? stack_make(0, 0, 0) : stack_copy(player_held(p));
        p->cur_block_damage = 0.0f;
        p->step_sound_counter = 0.0f;
    }
}

int player_damage_block(Player *p, int x, int y, int z, Facing face) {
    World *w = p->e.world;
    if (net_active()) net_sync_held_item();                     /* onPlayerDamageBlock: syncCurrentPlayItem */
    if (!player_can_destroy_block(&p->e, x, y, z)) return 0;    /* adventure mode: CanDestroy */
    if (p->block_hit_delay > 0) { p->block_hit_delay--; return 1; }
    if (p->is_creative && wb_contains_block(world_border(w), x, z)) {
        p->block_hit_delay = 5;
        tutorial_on_hit_block(w, x, y, z, world_get_state(w, x, y, z), 1.0f);   /* [gui] Tutorial.onHitBlock */
        if (net_active()) net_send_dig(DIG_START, x, y, z, face);
        click_block_creative(p, x, y, z, face);
        return 1;
    }
    if (p->is_hitting && is_hitting_position(p, x, y, z)) {
        BState s = world_get_state(w, x, y, z);
        const Block *b = bs_block(s);
        if (b->material == &MAT_AIR) { p->is_hitting = 0; return 0; }
        p->cur_block_damage += player_relative_hardness(p, s, x, y, z);
        if (fmodf(p->step_sound_counter, 4.0f) == 0.0f)
            world_play_sound(w, NULL, x + 0.5, y + 0.5, z + 0.5, sound_type_hit(b->sound), SC_NEUTRAL,
                             (sound_type_volume(b->sound) + 1.0f) / 8.0f, sound_type_pitch(b->sound) * 0.5f);
        p->step_sound_counter += 1.0f;
        tutorial_on_hit_block(w, x, y, z, s, clampf(p->cur_block_damage, 0.0f, 1.0f));   /* [gui] Tutorial.onHitBlock */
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
    if (!wb_contains_block(world_border(w), x, z)) return 0;   /* clickBlock's false: no hit particles, no swing */
    player_click_block(p, x, y, z, face);
    return 1;
}

void player_reset_digging(Player *p) {
    if (p->is_hitting) {
        /* [gui] Tutorial.onHitBlock(-1) */
        tutorial_on_hit_block(p->e.world, p->dig_x, p->dig_y, p->dig_z, world_get_state(p->e.world, p->dig_x, p->dig_y, p->dig_z), -1.0f);
        if (net_active()) net_send_dig(DIG_ABORT, p->dig_x, p->dig_y, p->dig_z, 0);
        p->is_hitting = 0;
        p->cur_block_damage = 0.0f;
    }
}

int player_use_item_on_block(Player *p, int x, int y, int z, Facing face, Vec3d hit, int hand) {
    return player_use_item_on_block_ex(p, x, y, z, face, hit, hand, 0);
}

int player_use_item_on_block_ex(Player *p, int x, int y, int z, Facing face, Vec3d hit, int hand, int deny) {
    World *w = p->e.world;
    /* PlayerControllerMP.processRightClickBlock: FAIL for a block outside the world border, before any packet
     * (the server's processTryUseItemOnBlock refuses it again) */
    if (!wb_contains_block(world_border(w), x, z)) return 0;
    /* SC_EDITLAG: the block a place would go into is the one in front of the face clicked (render.h) */
    chunks_note_edit(x + FACE_DX[face], y + FACE_DY[face], z + FACE_DZ[face]);
    ItemStack *st = hand ? &p->offhand : player_held(p);
    float hx = (float)(hit.x - x), hy = (float)(hit.y - y), hz = (float)(hit.z - z);
    if (sends_to_server(p)) net_send_use_item_on_block(x, y, z, face, hand, hx, hy, hz);
    /* NetHandlerPlayServer.processTryUseItemOnBlock (integrated server, buildLimit 256): at y >= 255 on the top face
     * (or y >= 256) the server skips processRightClickBlock and answers "build.tooHigh" in red as ChatType.GAME_INFO
     * (the action bar). Nothing is checked below y = 0. The client has already sent the packet, so a held
     * ItemBlock still reports SUCCESS (its own onItemUse at y = 256 fails to set the block) and the arm swings;
     * any other item passes on to processRightClick. Spectators always get SUCCESS from PlayerControllerMP. */
    if (!w->is_remote && !(y < 256 - 1 || (face != FACE_UP && y < 256))) {
        StatusArg limit = {STATUS_ARG_STRING, "256"};
        StatusMessage m = {"build.tooHigh", NULL, "red", 1, &limit};
        player_send_status(&p->e, &m, 1);
        if (p->game_type == 3) return 1;
        const Item *it = stack_empty(st) ? NULL : item_by_id(st->id);
        return it && it->block;
    }
    int done = 0;
    /* Forge's Item.onItemUseFirst, before the block is activated: a wrench turns a machine rather than opening it */
    if (p->game_type != 3 && !(deny & 2) && !stack_empty(st) && g_item_mod_hooks && g_item_mod_hooks->use_first) {
        const Item *uf = item_by_id(st->id);
        if (uf && uf->mod_handle > 0 && g_item_mod_hooks->use_first(uf, &p->e, w, x, y, z, hand, face, hx, hy, hz)) return 1;
    }
    if (p->game_type != 3 && !(deny & 1)) {
        BState s = world_get_state(w, x, y, z);
        const Block *b = bs_block(s);
        if ((!entity_is_sneaking(&p->e) || (stack_empty(player_held(p)) && stack_empty(&p->offhand))) &&
            b->cls->on_activated(b, w, x, y, z, s, &p->e, hand, face, hx, hy, hz))
            done = 1;
    }
    /* PlayerControllerMP answers SUCCESS for a spectator whatever the server does; PlayerInteractionManager's
     * spectator branch opens containers to view (blocks_containers.c) */
    if (p->game_type == 3 && !w->is_remote) block_spectator_open_container(w, x, y, z, &p->e);
    if (done || p->game_type == 3) return 1;
    if (stack_empty(st) || (deny & 2)) return 0;
    if (st->id == 383 || st->id == 416 || st->id == 426) {
        /* [blocks] EntityPlayer.canPlayerEdit (without allowEdit the stack's CanPlaceOn must name the block at
         * pos.offset(facing.getOpposite())) for the entity items entity_item_use_on_block places, at the pos each
         * passes: ItemMonsterPlacer pos.offset(facing), ItemArmorStand the clicked block when replaceable (else
         * offset), ItemEndCrystal pos.up(). Block and tool items check in item.c, hanging entities in mobs_misc.c;
         * leads, minecarts and fireworks do not check. */
        int px = x, py = y, pz = z;
        const Block *cb = bs_block(world_get_state(w, x, y, z));
        if (st->id == 426) py++;
        else if (st->id == 383 || !cb->cls->is_replaceable(cb, w, x, y, z)) { px += FACE_DX[face]; py += FACE_DY[face]; pz += FACE_DZ[face]; }
        if (!player_can_edit(&p->e, px, py, pz, face, st)) return 0;
    }
    /* The mods' block-place event (Forge's BlockEvent.EntityPlaceEvent), at the position a block item would
     * land. Only a block item can place one, so nothing else raises it, and cancelling means the click did
     * nothing at all. mods_active() is tested first, so with no mods this is one compare and a branch. */
    if (mods_active() && item_is_block_item(item_by_id(st->id))) {
        const Block *pb = bs_block(world_get_state(w, x, y, z));
        int px = x, py = y, pz = z;
        if (!pb->cls->is_replaceable(pb, w, x, y, z)) { px += FACE_DX[face]; py += FACE_DY[face]; pz += FACE_DZ[face]; }
        if (!mods_event_block_place(w, &p->e, px, py, pz, st->id)) return 0;
    }
    /* ItemStack.onItemUse: the item's onItemUse, and stat.useItem for this.item (the item the stack held, even when
     * the use emptied it) when that answered SUCCESS - in creative too, before the server puts the count back.
     * Every item counts here, a mod's included; FAIL and PASS count nothing. */
    int used_id = st->id;
    if (p->is_creative) {
        int dmg = st->damage, cnt = st->count;
        int r = entity_item_use_on_block(w, &p->e, st, hand, x, y, z, face, hx, hy, hz);
        if (r == 0) r = stack_use_on_block(st, &p->e, w, x, y, z, hand, face, hx, hy, hz);
        if (r > 0) stat_use_item(&p->e, used_id);
        st->damage = dmg;
        st->count = cnt;
        return r > 0;
    }
    int r = entity_item_use_on_block(w, &p->e, st, hand, x, y, z, face, hx, hy, hz);
    if (r == 0) r = stack_use_on_block(st, &p->e, w, x, y, z, hand, face, hx, hy, hz);
    if (r > 0) stat_use_item(&p->e, used_id);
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
    if (sends_to_server(p)) net_send_use_item(hand);
    ItemStack *st = hand ? &p->offhand : player_held(p);
    if (stack_empty(st)) return 0;
    if (player_cooldown_active(&p->e, st->id)) return 0;          /* CooldownTracker */
    /* ItemStack.useItemRightClick counts nothing itself: stat.useItem is added inside the item classes that count
     * their own use, at the point each does (projectiles.c, item.c, maps.c, item_use.c) */
    ItemStack before = p->is_creative ? stack_copy(st) : stack_make(0, 0, 0);
    int er = entity_item_right_click(p->e.world, &p->e, st, hand);
    if (er != 0) {
        creative_restore_held(p, st, &before);
        stack_free(&before);
        if (st->count <= 0) { stack_free(st); memset(st, 0, sizeof *st); }
        return er > 0;
    }
    const Item *it = item_by_id(st->id);
    if (!it || !it->cls || !it->cls->on_item_right_click) { stack_free(&before); return 0; }
    int r = it->cls->on_item_right_click(it, p->e.world, &p->e, hand);
    creative_restore_held(p, st, &before);
    stack_free(&before);
    if (st->count <= 0) { stack_free(st); memset(st, 0, sizeof *st); }
    return r > 0;
}

/* InventoryPlayer.stackEqualExact */
static int inv_stack_equal_exact(const ItemStack *a, const ItemStack *b) {
    const Item *it = item_by_id(a->id);
    return a->id == b->id && (!(it && it->has_subtypes) || a->damage == b->damage) && stack_tags_equal(a, b);
}

/* InventoryPlayer.getSlotFor */
static int inv_get_slot_for(const Player *p, const ItemStack *st) {
    for (int i = 0; i < INV_MAIN; i++)
        if (!stack_empty(&p->main[i]) && inv_stack_equal_exact(st, &p->main[i])) return i;
    return -1;
}

/* ItemStack.isItemEnchanted: a non-empty "ench" list */
static int stack_is_enchanted(const ItemStack *st) {
    const Nbt *l = st->tag ? nbt_get(st->tag, "ench") : NULL;
    return l && l->type == TAG_LIST && l->count > 0;
}

/* InventoryPlayer.getBestHotbarSlot */
static int inv_best_hotbar_slot(const Player *p) {
    for (int i = 0; i < 9; i++) {
        int n = (p->current_item + i) % 9;
        if (stack_empty(&p->main[n])) return n;
    }
    for (int i = 0; i < 9; i++) {
        int n = (p->current_item + i) % 9;
        if (!stack_is_enchanted(&p->main[n])) return n;
    }
    return p->current_item;
}

/* InventoryPlayer.pickItem (run by the server for MC|PickItem) */
static void inv_pick_item(Player *p, int n) {
    p->current_item = inv_best_hotbar_slot(p);
    ItemStack tmp = p->main[p->current_item];
    p->main[p->current_item] = p->main[n];
    p->main[n] = tmp;
}

/* NetHandlerPlayServer "MC|PickItem": InventoryPlayer.pickItem for a slot a client asked for */
void player_inventory_pick_item(Player *p, int slot) {
    if (p && slot >= 0 && slot < INV_MAIN) inv_pick_item(p, slot);
}

/* InventoryPlayer.setPickedItemStack; takes ownership of st */
static void inv_set_picked_item_stack(Player *p, ItemStack st) {
    int n = inv_get_slot_for(p, &st);
    if (n >= 0 && n < 9) { p->current_item = n; stack_free(&st); return; }
    if (n == -1) {
        p->current_item = inv_best_hotbar_slot(p);
        if (!stack_empty(&p->main[p->current_item])) {
            int n2 = -1;
            for (int i = 0; i < INV_MAIN; i++) if (stack_empty(&p->main[i])) { n2 = i; break; }   /* getFirstEmptyStack */
            if (n2 != -1) {
                stack_free(&p->main[n2]);
                p->main[n2] = p->main[p->current_item];
                memset(&p->main[p->current_item], 0, sizeof(ItemStack));
            }
        }
        stack_free(&p->main[p->current_item]);
        p->main[p->current_item] = st;
    } else {
        inv_pick_item(p, n);
        stack_free(&st);
    }
}

/* The inventory half of Minecraft.middleClickMouse, after the picked stack is known (takes ownership of st). In
 * creative the stack is placed with setPickedItemStack and the held slot is sent as CPacketCreativeInventoryAction
 * (PlayerControllerMP.sendSlotPacket); otherwise a stack already in the hotbar is selected and one further up is
 * asked for with MC|PickItem (PlayerControllerMP.pickItem), which the integrated server answers with
 * InventoryPlayer.pickItem. */
static void pick_finish(Player *p, ItemStack st) {
    if (stack_empty(&st)) { stack_free(&st); return; }
    int n = inv_get_slot_for(p, &st);
    if (p->is_creative) {
        inv_set_picked_item_stack(p, st);
        if (net_active() && p->game_type == 1) net_send_creative_slot(36 + p->current_item, &p->main[p->current_item]);
        return;
    }
    stack_free(&st);
    if (n == -1) return;
    if (n < 9) p->current_item = n;
    else if (net_active()) net_send_pick_item(n);
    else inv_pick_item(p, n);
}

/* Minecraft.middleClickMouse on a block: Block.getItem, and with Ctrl held in creative the tile entity's NBT stored
 * in the stack (storeTEInStack: SkullOwner for player heads, otherwise BlockEntityTag plus the "(+NBT)" lore). */
void player_pick_block(Player *p, int x, int y, int z) {
    World *w = p->e.world;
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    if (b->material == &MAT_AIR) return;
    int dmg = 0;
    int id = b->cls->pick_item(b, w, x, y, z, s, &dmg);
    if (id <= 0) return;
    ItemStack st = stack_make(id, 1, dmg);
    st.tag = b->cls->pick_tag(b, w, x, y, z, s);        /* [blocks] Block.getItem's NBT (banner patterns and name) */
    /* [blocks] the client world's tile entity as TileEntity.writeToNBT writes it (tileentity.c) */
    Nbt *tile_client_nbt(World *w, int x, int y, int z);
    Nbt *te = p->is_creative && (plat_key_down(KEY_LCONTROL) || plat_key_down(KEY_RCONTROL)) ? tile_client_nbt(w, x, y, z) : NULL;
    if (te) {
        if (!st.tag) st.tag = nbt_new(TAG_COMPOUND, "tag");
        Nbt *copy = nbt_clone(id == 397 && nbt_get(te, "Owner") ? nbt_get(te, "Owner") : te);
        free(copy->name);
        if (id == 397 && nbt_get(te, "Owner")) {
            copy->name = xstrdup("SkullOwner");            /* a fresh tag holding only SkullOwner */
            nbt_free(st.tag);
            st.tag = nbt_new(TAG_COMPOUND, "tag");
            nbt_add(st.tag, copy);
        } else {
            copy->name = xstrdup("BlockEntityTag");
            nbt_add(st.tag, copy);
            Nbt *disp = nbt_new(TAG_COMPOUND, "display"); /* setTagInfo("display", ...) replaces it */
            Nbt *lore = nbt_add(disp, nbt_new(TAG_LIST, "Lore"));
            nbt_set_string(lore, NULL, "(+NBT)");
            nbt_add(st.tag, disp);
        }
        nbt_free(te);
    }
    pick_finish(p, st);
}

/* Minecraft.middleClickMouse on an entity (creative only): paintings, leash knots, item frames (their item, or the
 * frame), minecarts by type, boats by wood, armour stands, end crystals, otherwise the spawn egg of any type that has
 * one (ItemMonsterPlacer.applyEntityIdToItemStack). */
void player_pick_entity(Player *p, Entity *e) {
    if (!e || !p->is_creative) return;
    ItemStack st = stack_make(0, 0, 0);
    if (entity_is_type(e, "painting")) st = stack_make(321, 1, 0);
    else if (entity_is_type(e, "leash_knot")) st = stack_make(420, 1, 0);
    else if (entity_is_type(e, "item_frame")) {
        const ItemStack *shown = entity_display_item(e);
        st = stack_empty(shown) ? stack_make(389, 1, 0) : stack_copy(shown);
    } else if (!strncmp(entity_type_name(e), "minecraft:", 10) && strstr(entity_type_name(e), "minecart")) {
        static const int MINECART_ITEMS[7] = {328, 342, 343, 407, 328, 408, 422};   /* by EntityMinecart.Type */
        int t = entity_get_int(e, "minecart.type", 0);
        st = stack_make(MINECART_ITEMS[t >= 0 && t < 7 ? t : 0], 1, 0);
    } else if (entity_is_type(e, "boat")) {
        static const int BOAT_ITEMS[6] = {333, 444, 445, 446, 447, 448};           /* EntityBoat.getItemBoat */
        int t = entity_get_int(e, "boat.type", 0);
        st = stack_make(BOAT_ITEMS[t >= 0 && t < 6 ? t : 0], 1, 0);
    } else if (entity_is_type(e, "armor_stand")) st = stack_make(416, 1, 0);
    else if (entity_is_type(e, "ender_crystal")) st = stack_make(426, 1, 0);
    else {
        const EntityType *t = e->type;                                              /* EntityList.ENTITY_EGGS */
        if (!t || !(t->egg_primary || t->egg_secondary)) return;
        st = stack_make(383, 1, 0);
        st.tag = nbt_new(TAG_COMPOUND, "tag");
        Nbt *et = nbt_add(st.tag, nbt_new(TAG_COMPOUND, "EntityTag"));
        nbt_set_string(et, "id", t->name);
    }
    pick_finish(p, st);
}

/* EntityPlayer.dropItem(stack, dropAround = true, traceItem = false): used when the inventory spills on death */
static void drop_around(Player *p, ItemStack st) {
    Entity *e = &p->e;
    if (entity_drops_capturing(e)) {
        /* EntityPlayer.dropItem with captureDrops on: the item is made, flung and kept for PlayerDropsEvent */
        float f = jr_next_float(&e->rand) * 0.5f;
        float f1 = jr_next_float(&e->rand) * 6.2831855f;
        entity_drops_capture_add(e, st, e->posX, e->posY - 0.30000001192092896 + (double)e->eyeHeight, e->posZ, 1,
                                 (double)(-mh_sin(f1) * f), 0.20000000298023224, (double)(mh_cos(f1) * f), 40);
        return;
    }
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
    /* Forge's EntityPlayer.onDeath: captureDrops around dropAllItems, then PlayerDropsEvent on the server */
    int capture = mods_listened(MOD_EV_LIVING_DROPS) && e->world && !e->world->is_remote;
    if (capture) entity_drops_capture_begin(e);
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
    if (capture) entity_drops_capture_end(e, "generic", NULL, 0, e->recentlyHit > 0);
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
    /* [entities] onDeathUpdate's isPlayer() branch ignores doMobLoot; getExperiencePoints: keepInventory / spectator */
    if (keep_inventory(e->world) || p->game_type == 3) return;
    int xp = p->xp_level * 7;
    if (xp > 100) xp = 100;
    /* ForgeEventFactory.getExperienceDrop (EntityLivingBase.onDeathUpdate, a player's included) */
    if (!mods_event_living_xp_drop(e, NULL, &xp)) xp = 0;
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
            player_send_status_key(&p->e, "tile.bed.notValid", NULL, 0);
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
