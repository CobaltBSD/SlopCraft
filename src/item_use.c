/* item_use.c - EntityLivingBase active hand for the local player: setActiveHand / updateActiveHand / updateItemUse /
 * onItemUseFinish / stopActiveHand (food, drinks, bows, shields). */
#include "player.h"
#include "world.h"
#include "blocks_internal.h"
#include "events.h"
#include "advancements.h"   /* advancements + statistics hooks */
#include "mods.h"           /* Forge's LivingEntityUseItemEvent (mods agent) */
#include <stdlib.h>
#include <string.h>

int   item_use_action(const ItemStack *s);     /* 0 none, 1 eat, 2 drink, 3 block, 4 bow */
int   item_use_duration(const ItemStack *s);
int   stack_food_heal(const ItemStack *s);
float stack_food_saturation(const ItemStack *s);
void  entity_player_release_bow(Entity *player, ItemStack *bow, int charge_ticks);   /* projectiles (mob system) */
void  entity_food_effects(Entity *player, const ItemStack *food);                  /* golden apples, pufferfish... */
void  entity_potion_drink(Entity *player, const ItemStack *potion);                /* potion / milk effects */

/* EntityLivingBase.activeHand / activeItemStack live in the Player (using_hand, using_id, using_damage): with the
 * client/server split the client's player and the server's EntityPlayerMP are two players on two threads, and a
 * served player's shield or bow must not be the local player's */
#define active_hand (p->using_hand - 1)

enum { ITEM_BUCKET = 325, ITEM_MILK_BUCKET = 335, ITEM_GLASS_BOTTLE = 374, ITEM_POTION = 373, ITEM_BOWL = 281,
       ITEM_MUSHROOM_STEW = 282, ITEM_RABBIT_STEW = 413, ITEM_BEETROOT_SOUP = 436 };

static ItemStack *hand_stack(Player *p, int hand) { return hand ? &p->offhand : &p->main[p->current_item]; }

int player_is_hand_active(Player *p) { return p && p->using_hand > 0; }
int player_active_hand(Player *p) { return p ? p->using_hand - 1 : -1; }

void player_set_active_hand(Entity *e, int hand) {
    if (e->kind != ENT_PLAYER || !e->player) return;
    Player *p = e->player;
    ItemStack *st = hand_stack(p, hand);
    if (stack_empty(st) || active_hand >= 0) return;
    /* ForgeEventFactory.onItemUseStart: LivingEntityUseItemEvent.Start's duration, none when cancelled or 0 */
    int duration = item_use_duration(st);
    if (!mods_event_use_item(0, e, st, &duration) || duration <= 0) return;
    p->using_hand = hand + 1;
    p->using_id = st->id;
    p->using_damage = st->damage;
    p->using_uid = st->uid;
    p->item_in_use_count = duration;
}

static void reset_active_hand(Player *p) {
    p->using_hand = 0;
    p->item_in_use_count = 0;
}

double java_math_random(void);   /* entity.c: the one shared Random behind java.lang.Math.random() */
void server_player_item_use_finished(Entity *e);   /* server_players.c: EntityPlayerMP.onItemUseFinish's status 9 */

/* EntityPlayer.playSound: world.playSound(this, ...) - the player hears its own client's copy and the server's goes
 * to everyone else (NULL here sent it back to the player as well: every sip and bite twice); another player's copy
 * on a client plays nothing (WorldClient.playSound only answers for mc.player) */
static void use_sound(Entity *e, const char *name, float vol, float pitch) {
    if (e->world->is_remote && !e->player) return;
    world_play_sound(e->world, e, e->posX, e->posY, e->posZ, name, SC_PLAYERS, vol, pitch);
}

/* EntityLivingBase.updateItemUse for the player whose hand is active: every copy runs it - the server's (its crumbs
 * are World.spawnParticle, which a server's world shows nobody, but its Random moves as vanilla's does), the local
 * player's, and another player's copy on each client (entity_net.c, client_item_use) */
void entity_update_item_use(Entity *e, const ItemStack *st, int particles) {
    World *w = e->world;
    int action = item_use_action(st);
    if (action == 2) use_sound(e, "entity.generic.drink", 0.5f, jr_next_float(&w->rand) * 0.1f + 0.9f);
    if (action == 1) {
        /* ITEM_CRACK carries the metadata only for an item with subtypes (getHasSubtypes) */
        const Item *it = item_by_id(st->id);
        int meta = it && it->cls && it->cls->has_subtypes && it->cls->has_subtypes(it) ? st->damage : 0;
        for (int i = 0; i < particles; i++) {
            float yaw = -e->rotationYaw * ((float)M_PI / 180.0f), pitch = -e->rotationPitch * ((float)M_PI / 180.0f);
            /* EntityLivingBase.updateItemUse draws these from the ENTITY's Random, not world.rand; only the
             * vertical velocity comes from Math.random(), which is a global Random of its own. */
            double vx = ((double)jr_next_float(&e->rand) - 0.5) * 0.1, vy = java_math_random() * 0.1 + 0.1, vz = 0.0;
            /* rotatePitch then rotateYaw */
            double c = cos(pitch), s = sin(pitch);
            double ty = vy * c + vz * s, tz = vz * c - vy * s;
            vy = ty; vz = tz;
            c = cos(yaw); s = sin(yaw);
            double tx = vx * c + vz * s; tz = vz * c - vx * s;
            vx = tx; vz = tz;
            /* vanilla evaluates d (the y offset) before the x component of vec3d2, so the draws go in this order */
            double py = (double)(-jr_next_float(&e->rand)) * 0.6 - 0.3;
            double px = ((double)jr_next_float(&e->rand) - 0.5) * 0.3, pz = 0.6;
            c = cos(pitch); s = sin(pitch);
            ty = py * c + pz * s; tz = pz * c - py * s;
            py = ty; pz = tz;
            c = cos(yaw); s = sin(yaw);
            tx = px * c + pz * s; tz = pz * c - px * s;
            px = tx; pz = tz;
            world_spawn_particle(w, PT_ITEM_CRACK, px + e->posX, py + e->posY + (double)entity_get_eye_height(e), pz + e->posZ, vx,
                                 vy + 0.05, vz, st->id | (meta << 16));
        }
        float vol = 0.5f + 0.5f * (float)jr_next_int_n(&e->rand, 2);
        use_sound(e, "entity.generic.eat", vol, (jr_next_float(&e->rand) - jr_next_float(&e->rand)) * 0.2f + 1.0f);
    }
}

static void update_item_use(Player *p, ItemStack *st, int particles) { entity_update_item_use(&p->e, st, particles); }

/* whether the engine calls a Forge item's use code for this player: always on the client; on the server only without
 * the Forge layer's entity simulation, which keeps the server player's use in its Java (Sim.tickUse, Sim.release) */
static int mod_use_here(Player *p) {
    return (p->e.world && p->e.world->is_remote) || !g_mods_player_release_hook;
}

/* a front end's item (a Forge item): its own onUsingTick / onPlayerStoppedUsing / onItemUseFinish. 1 for a mod's
 * item, whether or not it was called here (mod_use_here) */
static int mod_use(Player *p, ItemStack *st, int op) {
    const Item *it = stack_empty(st) ? NULL : item_by_id(st->id);
    if (!it || it->mod_handle <= 0 || !g_item_mod_hooks || !g_item_mod_hooks->use_event) return 0;
    if (mod_use_here(p)) g_item_mod_hooks->use_event(&p->e, active_hand, op, p->item_in_use_count);
    return 1;
}

static void finish_item_use(Player *p) {
    ItemStack *st = hand_stack(p, active_hand);
    if (stack_empty(st)) { reset_active_hand(p); return; }
    /* EntityPlayerMP.onItemUseFinish: SPacketEntityStatus(9) tells the player's own client to finish too */
    if (p->e.world && !p->e.world->is_remote) server_player_item_use_finished(&p->e);
    if (mod_use(p, st, 3)) { reset_active_hand(p); return; }
    ItemStack before = mods_active() ? stack_copy(st) : (ItemStack){0};   /* ForgeEventFactory.onItemUseFinish's copy */
    World *w = p->e.world;
    Entity *e = &p->e;
    int action = item_use_action(st);
    /* consume_item and stat.useItem come from the onItemUseFinish of ItemFood, ItemPotion and ItemBucketMilk only;
     * Item.onItemUseFinish (a shield or bow held for its whole 72000 ticks) counts nothing. [adv] ItemFood and
     * ItemBucketMilk fire CONSUME_ITEM before their shrink(1), ItemPotion after it (below) */
    int potion = action == 2 && st->id != ITEM_MILK_BUCKET;
    if (action == 1 || action == 2) { if (!potion) adv_trigger_consume_item(p, st); stat_use_item(e, st->id); }
    update_item_use(p, st, 16);
    /* on a server's world the client runs the same onItemUseFinish, but every "!worldIn.isRemote" part (food and potion
     * effects, milk's cure, the chorus teleport) and the null-player burp (WorldClient plays nothing for it; the server
     * sends it) stay with the server */
    int remote = w && w->is_remote;
    if (action == 1) {
        /* ItemFood.onItemUseFinish -> FoodStats.addStats(item, stack) */
        int heal = stack_food_heal(st);
        float sat = stack_food_saturation(st);
        p->food.food_level = p->food.food_level + heal < 20 ? p->food.food_level + heal : 20;
        float nsat = p->food.saturation + (float)heal * sat * 2.0f;
        p->food.saturation = nsat < (float)p->food.food_level ? nsat : (float)p->food.food_level;
        if (!remote) {
            world_play_sound(w, NULL, e->posX, e->posY, e->posZ, "entity.player.burp", SC_PLAYERS, 0.5f, jr_next_float(&w->rand) * 0.1f + 0.9f);
            entity_food_effects(e, st);
        }
        int id = st->id;
        if (!p->is_creative) st->count--;   /* ItemFood shrinks unconditionally, but creative players cannot start eating */
        /* ItemSoup.onItemUseFinish returns a new bowl whatever was left of the stack */
        if (id == ITEM_MUSHROOM_STEW || id == ITEM_RABBIT_STEW || id == ITEM_BEETROOT_SOUP) { stack_free(st); *st = stack_make(ITEM_BOWL, 1, 0); }
    } else if (action == 2) {
        int id = st->id;
        if (!remote) entity_potion_drink(e, st);
        if (!p->is_creative) st->count--;
        /* [adv] ItemPotion.onItemUseFinish: CONSUME_ITEM.trigger(player, stack) after the shrink, so the last potion of
         * a stack is seen as an emptied stack (ItemPredicate: air, count 0, its tag kept) and an "item"-conditioned
         * criterion does not match it */
        if (potion) adv_trigger_consume_item(p, st);
        if (!p->is_creative) {
            int empty = id == ITEM_MILK_BUCKET ? ITEM_BUCKET : ITEM_GLASS_BOTTLE;
            if (st->count <= 0) { stack_free(st); *st = stack_make(empty, 1, 0); }
            else if (id != ITEM_MILK_BUCKET) {   /* ItemPotion: addItemStackToInventory, a full inventory loses the bottle */
                ItemStack rest = stack_make(empty, 1, 0);
                if (!player_add_item(p, &rest)) stack_free(&rest);
            }
        }
    }
    if (st->count <= 0) { stack_free(st); memset(st, 0, sizeof *st); }
    /* LivingEntityUseItemEvent.Finish: the stack the use left in the hand, which a listener may replace */
    if (!stack_empty(&before)) mods_event_use_item_finish(e, &before, st);
    stack_free(&before);
    reset_active_hand(p);
}

/* EntityLivingBase.updateActiveHand, called from player_tick */
void player_update_active_hand(Player *p) {
    if (active_hand < 0) return;
    ItemStack *st = hand_stack(p, active_hand);
    const Item *used = item_by_id(p->using_id);
    int modded = used && used->mod_handle > 0;
    /* ForgeHooks.canContinueUsing -> Item.canContinueUsing: a mod's item goes on being used when the stack in the
     * hand was replaced by an equal one (areItemsEqualIgnoreDurability for a damageable item) - the peacock fan
     * wears itself as it is used */
    if (modded && !stack_empty(st) && st->uid != p->using_uid && st->id == p->using_id &&
        (st->damage == p->using_damage || used->max_damage > 0)) {
        p->using_uid = st->uid;
        p->using_damage = st->damage;
    }
    /* vanilla compares the held stack with activeItemStack by reference: a shield damaged while blocking or food
     * shrunk by another bite is the same object, while another hotbar slot or a stack the server's SPacketSetSlot
     * replaced is not, even when it holds the same item */
    if (stack_empty(st) || st->uid != p->using_uid) {
        /* the mod's own side of the player (EntityPlayerSP.handActive) lets go as well, or it never starts another */
        if (modded && mod_use_here(p) && g_item_mod_hooks && g_item_mod_hooks->use_event)
            g_item_mod_hooks->use_event(&p->e, active_hand, 4, 0);
        reset_active_hand(p);
        return;
    }
    /* ForgeEventFactory.onItemUseTick: LivingEntityUseItemEvent.Tick may change the count, or cancel (-1: stops) */
    if (!mods_event_use_item(1, &p->e, st, &p->item_in_use_count)) p->item_in_use_count = -1;
    if (p->item_in_use_count <= 25 && p->item_in_use_count % 4 == 0) update_item_use(p, st, 5);
    if (p->item_in_use_count > 0) mod_use(p, st, 1);
    /* the countdown finishes the use only on the integrated server's side; a server's client waits for entity
     * status 9 (player_item_use_finished) */
    if (--p->item_in_use_count <= 0 && !(p->e.world && p->e.world->is_remote)) finish_item_use(p);
}

/* EntityPlayer.handleStatusUpdate(9) -> EntityLivingBase.onItemUseFinish (SPacketEntityStatus from the server) */
void player_item_use_finished(Player *p) {
    if (active_hand >= 0) finish_item_use(p);
}

/* EntityLivingBase.stopActiveHand (use key released) */
void player_stop_active_hand(Player *p) {
    if (active_hand < 0) return;
    ItemStack *st = hand_stack(p, active_hand);
    /* ForgeEventFactory.onUseItemStop: a cancelled LivingEntityUseItemEvent.Stop skips onPlayerStoppedUsing */
    int left = p->item_in_use_count;
    if (!stack_empty(st) && !mods_event_use_item(2, &p->e, st, &left)) { reset_active_hand(p); return; }
    if (mod_use(p, st, 2)) { reset_active_hand(p); return; }
    if (!stack_empty(st) && item_use_action(st) == 4) {
        int max = item_use_duration(st);
        entity_player_release_bow(&p->e, st, max - p->item_in_use_count);
        if (st->count <= 0) { stack_free(st); memset(st, 0, sizeof *st); }
    }
    reset_active_hand(p);
}
