/* glue.c - small adapters between block/item code and the player, world and client layers. */
#include "player.h"
#include "world.h"
#include "blocks_internal.h"
#include <stdlib.h>
#include <string.h>

ClientHooks g_client_hooks;
int world_entity_count(World *w);
Entity *world_entity_at(World *w, int i);

static Player *as_player(Entity *e) { return e && e->kind == ENT_PLAYER ? e->player : NULL; }

ItemStack *player_held_item(Entity *e, int hand) {
    static ItemStack none;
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

void entity_change_dimension(Entity *e, int dim) {
    if (server_queue_dimension_change(e, dim)) return;
    if (sv_entity_change_dimension(e, dim)) return;
    if (g_client_hooks.change_dimension) g_client_hooks.change_dimension(g_client_hooks.ctx, e, dim);
}

RayHit player_ray_trace_liquid(Entity *e, int stop_on_liquid) {
    Vec3d eye = entity_eye_pos(e, 1.0f), look = entity_look(e, 1.0f);
    double reach = entity_is_creative(e) ? 5.0 : 4.5;
    return world_ray_trace(e->world, eye, v3d_add(eye, v3d_scale(look, reach)), stop_on_liquid, 0, 0);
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

/* EntityPlayer.trySleep (single player) */
int player_try_sleep(Entity *e, int x, int y, int z) {
    Player *p = as_player(e);
    if (!p) return 4;
    World *w = e->world;
    if (p->sleeping || e->health <= 0.0f) return 4;
    if (w->dimension != 0) return 1;
    int64_t t = w->info.world_time % 24000;
    int daytime = w->skylight_subtracted < 4;
    (void)t;
    if (daytime) return 2;
    if (fabs(e->posX - x) > 3.0 || fabs(e->posY - y) > 2.0 || fabs(e->posZ - z) > 3.0) return 3;
    /* any EntityMob in bed +-8 / +-5 / +-8 whose isPreventingPlayerRest(player) is true (EntityPigZombie: isAngry()) */
    Entity *near[64];
    AABB box = aabb(x - 8.0, y - 5.0, z - 8.0, x + 8.0, y + 5.0, z + 8.0);
    int n = world_entities_in_aabb(w, NULL, box, sleep_enemy, e, near, 64);
    if (n > 0) return 5;   /* NOT_SAFE */
    entity_set_position(e, x + 0.5, y + 0.6875, z + 0.5);
    e->motionX = e->motionY = e->motionZ = 0.0;
    p->sleeping = 1;
    p->sleep_timer = 0;
    p->bed_x = x; p->bed_y = y; p->bed_z = z;
    p->has_spawn = 1;
    p->spawn_x = x; p->spawn_y = y; p->spawn_z = z;
    p->spawn_forced = 0;
    server_player_slept(e, x, y, z);   /* EntityPlayerMP.trySleep's SPacketUseBed and the teleport (server_players.c) */
    return 0;
}

void player_wake_up(Player *p) {
    if (!p->sleeping) return;
    int ox, oy, oz;
    int bed_get_safe_exit_location(World *w, int x, int y, int z, int tries, int *ox, int *oy, int *oz);
    World *w = p->e.world;
    if (bed_get_safe_exit_location(w, p->bed_x, p->bed_y, p->bed_z, 0, &ox, &oy, &oz))
        entity_set_position(&p->e, ox + 0.5, oy + 0.1, oz + 0.5);
    else
        entity_set_position(&p->e, p->bed_x + 0.5, p->bed_y + 1.1, p->bed_z + 0.5);
    p->sleeping = 0;
    p->sleep_timer = 0;
}
