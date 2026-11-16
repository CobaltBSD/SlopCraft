/* glue.c - small adapters between block/item code and the player, world and client layers. */
#include "player.h"
#include "world.h"
#include "blocks_internal.h"
#include "mods.h"   /* Forge's PlayerSleepInBedEvent / PlayerWakeUpEvent (mods agent) */
#include <stdlib.h>
#include <string.h>

ClientHooks g_client_hooks;
int world_entity_count(World *w);
Entity *world_entity_at(World *w, int i);

static Player *as_player(Entity *e) { return e && e->kind == ENT_PLAYER ? e->player : NULL; }

ItemStack *player_held_item(Entity *e, int hand) {
    static __thread ItemStack none;
    Player *p = as_player(e);
    if (!p) { memset(&none, 0, sizeof none); return &none; }
    return hand ? &p->offhand : &p->main[p->current_item];
}

void player_set_held_item(Entity *e, int hand, ItemStack st) {
    Player *p = as_player(e);
    if (!p) { stack_free(&st); return; }
    ItemStack *slot = hand ? &p->offhand : &p->main[p->current_item];
    if (slot->tag != st.tag) stack_free(slot);
    *slot = st;
}

int player_add_item_to_inventory(Entity *e, ItemStack *st) {
    Player *p = as_player(e);
    if (!p) return 0;
    return player_add_item(p, st);
}

int player_inventory_add(Entity *e, ItemStack *st) { return player_add_item_to_inventory(e, st); }

int player_can_eat(Entity *e, int ignore_hunger) {
    Player *p = as_player(e);
    return p && (ignore_hunger || p->food.food_level < 20) && !p->disable_damage;
}

void player_send_status(Entity *e, const StatusMessage *m, int action_bar) {
    Player *p = as_player(e);
    if (p && m && g_client_hooks.status_message) g_client_hooks.status_message(g_client_hooks.ctx, p, m, action_bar);
}

void player_send_status_key(Entity *e, const char *key, const char *color, int action_bar) {
    StatusMessage m = {key, NULL, color, 0, NULL};
    player_send_status(e, &m, action_bar);
}

void player_open_container(Entity *e, World *w, int x, int y, int z, int kind) {
    (void)w;
    Player *p = as_player(e);
    if (p && g_client_hooks.open_container) g_client_hooks.open_container(g_client_hooks.ctx, p, x, y, z, kind);
}

void player_open_sign_editor(Entity *e, int x, int y, int z) {
    Player *p = as_player(e);
    if (p && g_client_hooks.open_sign_editor) g_client_hooks.open_sign_editor(g_client_hooks.ctx, p, x, y, z);
}

/* Entity.changeDimension. A player served by the integrated or dedicated server is moved by the server itself
 * (PlayerList.changePlayerDimension); the host of a LAN world and a pure single-player session fall through to
 * the client hook, which is dimension.c's game_change_dimension. */
int server_queue_dimension_change(Entity *e, int dim);   /* server_players.c: 1 when the server took it */
int sv_entity_change_dimension(Entity *e, int dim);      /* server_players.c: any other entity of a server world */

void pearl_before_change_dimension(Entity *e, int dim);  /* projectiles.c: EntityEnderPearl.changeDimension */

void entity_change_dimension(Entity *e, int dim) {
    pearl_before_change_dimension(e, dim);
    if (server_queue_dimension_change(e, dim)) return;
    if (sv_entity_change_dimension(e, dim)) return;
    if (g_client_hooks.change_dimension) g_client_hooks.change_dimension(g_client_hooks.ctx, e, dim);
}

/* [items] Item.rayTrace: five blocks from the eyes in every game mode - Forge's reads REACH_DISTANCE, 5.0 unless a
 * mod's modifier changes it [fgmisc]; the 4.5 of survival is only PlayerControllerMP's block selection - and
 * rayTraceBlocks(start, end, useLiquids, !useLiquids, false): without liquids, blocks with no collision box (tall
 * grass, flowers, torches) are passed through */
RayHit player_ray_trace_liquid(Entity *e, int stop_on_liquid) {
    Vec3d eye = entity_eye_pos(e, 1.0f), look = entity_look(e, 1.0f);
    double d = e->kind == ENT_PLAYER ? player_reach_distance(e) : 5.0;
    return world_ray_trace(e->world, eye, v3d_add(eye, v3d_scale(look, d)), stop_on_liquid, !stop_on_liquid, 0);
}

int world_check_no_entity_collision(World *w, AABB box, Entity *except) {
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (e == except || e->isDead || e->kind == ENT_ITEM || e->kind == ENT_XP_ORB) continue;
        if (e->kind == ENT_PLAYER && e->player && e->player->game_type == 3) continue;
        if (aabb_intersects(e->bb, box)) return 0;
    }
    return 1;
}

Entity *world_player_in_bed(World *w, int x, int y, int z) {
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        Player *p = as_player(e);
        if (p && p->sleeping && p->bed_x == x && p->bed_y == y && p->bed_z == z) return e;
    }
    return NULL;
}

int entity_is_entity_mob(const Entity *e);   /* entity.c */

/* EntityPlayer.canUseCommandBlock: capabilities.isCreativeMode && canUseCommand(2, ""). In single player the owner
 * has permission level 2 exactly when cheats are allowed (PlayerList.canSendCommands). Remote worlds: the client does
 * not track the op level from SPacketEntityStatus 24..28 yet, so it is taken from allow_commands too. */
int player_can_use_command_block(Entity *player) {
    return player && player->world && entity_is_creative(player) && player->world->info.allow_commands;
}

/* EntityPlayer.SleepEnemyPredicate: EntityMob.isPreventingPlayerRest is true, EntityPigZombie's is isAngry() */
static int sleep_enemy(Entity *o, void *player) {
    (void)player;
    if (!entity_is_entity_mob(o)) return 0;
    if (entity_is_type(o, "zombie_pigman")) return entity_get_int(o, "pigman.anger", 0) > 0;
    return 1;
}

void server_player_slept(Entity *e, int x, int y, int z);   /* server_players.c */
void player_spawn_shoulder_entities(Entity *player);        /* entity.c: EntityPlayer.spawnShoulderEntities */

/* the bed's EnumFacing (BlockHorizontal.FACING) at x y z; vanilla reads it without checking the block, here a block
 * that is not a bed reads as south, the facing of a bed's default state */
static Facing bed_facing_at(World *w, int x, int y, int z) {
    BState s = world_get_state(w, x, y, z);
    const Block *bed = block_by_name("bed");
    return bed && bs_block(s) == bed ? hf_to_face(bs_get(s, &PROP_HFACING)) : FACE_SOUTH;
}

/* EntityPlayer.bedInRange: within 3 / 2 / 3 of the clicked (head) block, or of the block behind it */
static int bed_in_range(Entity *e, int x, int y, int z, Facing f) {
    if (fabs(e->posX - x) <= 3.0 && fabs(e->posY - y) <= 2.0 && fabs(e->posZ - z) <= 3.0) return 1;
    Facing o = FACE_OPPOSITE[f];
    int fx = x + FACE_DX[o], fz = z + FACE_DZ[o];
    return fabs(e->posX - fx) <= 3.0 && fabs(e->posY - y) <= 2.0 && fabs(e->posZ - fz) <= 3.0;
}

int player_try_sleep_ex(Entity *e, int x, int y, int z, int facing, int post_event);

/* EntityPlayer.trySleep (the server's; BlockBed.onBlockActivated returns early on a client) */
int player_try_sleep(Entity *e, int x, int y, int z) { return player_try_sleep_ex(e, x, y, z, -1, 1); }

/* the same with Forge's Block.getBedDirection already asked (facing, -1: read the vanilla bed there) - a Forge mod's
 * own bed (a sleeping bag) lies the way its block says - and post_event 0 when the caller (the Forge layer's
 * EntityPlayer.trySleep, which is Forge's own code) has posted PlayerSleepInBedEvent itself */
int player_try_sleep_ex(Entity *e, int x, int y, int z, int facing, int post_event) {
    Player *p = as_player(e);
    if (!p) return 4;
    /* ForgeEventFactory.onPlayerSleepInBed first: a PlayerSleepInBedEvent listener's SleepResult is the answer */
    if (!e->world->is_remote && post_event) {
        int r = mods_event_player_sleep(e, x, y, z);
        if (r > 0) return r - 1;
    }
    World *w = e->world;
    Facing f = facing >= 2 && facing <= 5 ? (Facing)facing : bed_facing_at(w, x, y, z);
    if (!w->is_remote) {
        if (p->sleeping || e->isDead || e->health <= 0.0f) return 4;   /* OTHER_PROBLEM */
        if (w->dimension != 0) return 1;                               /* !isSurfaceWorld: NOT_POSSIBLE_HERE */
        /* ForgeEventFactory.fireSleepingTimeCheck: SleepingTimeCheckEvent's ALLOW / DENY, else isDaytime */
        int tc = mods_event_sleep_check(0, e, x, y, z);
        if (tc < 0 || (tc == 0 && w->skylight_subtracted < 4)) return 2;   /* NOT_POSSIBLE_NOW */
        if (!bed_in_range(e, x, y, z, f)) return 3;                    /* TOO_FAR_AWAY */
        /* any EntityMob in bed +-8 / +-5 / +-8 whose isPreventingPlayerRest(player) is true (EntityPigZombie:
         * isAngry()) */
        Entity *near[1];
        AABB box = aabb(x - 8.0, y - 5.0, z - 8.0, x + 8.0, y + 5.0, z + 8.0);
        if (world_entities_in_aabb(w, NULL, box, sleep_enemy, e, near, 1) > 0) return 5;   /* NOT_SAFE */
    }
    if (e->riding) entity_dismount(e);
    player_spawn_shoulder_entities(e);
    entity_set_size(e, 0.2f, 0.2f);
    /* in a loaded bed the player lies 0.4 towards the head end (setRenderOffsetForSleep is render_player.c's) */
    if (y >= 0 && y < 256 && world_is_chunk_loaded(w, x >> 4, z >> 4))   /* World.isBlockLoaded */
        entity_set_position(e, (double)((float)x + (0.5f + (float)FACE_DX[f] * 0.4f)), (double)((float)y + 0.6875f),
                            (double)((float)z + (0.5f + (float)FACE_DZ[f] * 0.4f)));
    else
        entity_set_position(e, (double)((float)x + 0.5f), (double)((float)y + 0.6875f), (double)((float)z + 0.5f));
    p->sleeping = 1;
    p->sleep_timer = 0;
    p->bed_x = x; p->bed_y = y; p->bed_z = z;
    e->motionX = e->motionY = e->motionZ = 0.0;
    /* updateAllPlayersSleepingFlag: server_all_players_asleep counts the sleepers when it is asked */
    if (!w->is_remote) server_player_slept(e, x, y, z);   /* EntityPlayerMP.trySleep's SPacketUseBed and teleport */
    return 0;
}

/* EntityPlayer.wakeUpPlayer(immediately, updateWorldFlag, setSpawn): Forge's PlayerWakeUpEvent first; full size; if
 * the bed is still there it is marked unoccupied (flag 4: no re-render) and the player stands at its safe exit (or on
 * top of it); the sleep timer is 0 when woken immediately, else 100 so the dark overlay fades over ten ticks; setSpawn
 * makes the bed the spawn point (not forced; setSpawnPoint fires PlayerSetSpawnEvent). updateWorldFlag only
 * refreshes WorldServer.allPlayersSleeping, which server_all_players_asleep recomputes. */
void player_wake_up_ex(Player *p, int immediately, int set_spawn) {
    mods_event_player_wake(&p->e, immediately, 1, set_spawn);
    int ox, oy, oz;
    int bed_get_safe_exit_location(World *w, int x, int y, int z, int tries, int *ox, int *oy, int *oz);
    World *w = p->e.world;
    entity_set_size(&p->e, 0.6f, 1.8f);
    const Block *bed = block_by_name("bed");
    BState s = w ? world_get_state(w, p->bed_x, p->bed_y, p->bed_z) : 0;
    if (w && bed && bs_block(s) == bed) {
        world_set_state(w, p->bed_x, p->bed_y, p->bed_z, bs_with(s, &PROP_OCCUPIED, 0), SET_NO_RERENDER);
        if (!bed_get_safe_exit_location(w, p->bed_x, p->bed_y, p->bed_z, 0, &ox, &oy, &oz)) {
            ox = p->bed_x; oy = p->bed_y + 1; oz = p->bed_z;
        }
        entity_set_position(&p->e, (double)((float)ox + 0.5f), (double)((float)oy + 0.1f), (double)((float)oz + 0.5f));
    }
    p->sleeping = 0;
    p->sleep_timer = immediately ? 0 : 100;
    if (set_spawn && mods_event_player_set_spawn(&p->e, p->bed_x, p->bed_y, p->bed_z, 0, 0)) {
        p->has_spawn = 1;
        p->spawn_x = p->bed_x; p->spawn_y = p->bed_y; p->spawn_z = p->bed_z;
        p->spawn_forced = 0;
    }
}

/* wakeUpPlayer(true, true, false): hurt while asleep, the bed gone, a player loaded asleep */
void player_wake_up(Player *p) {
    if (!p->sleeping) return;
    player_wake_up_ex(p, 1, 0);
}
