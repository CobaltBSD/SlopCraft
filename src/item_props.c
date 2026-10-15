/* item_props.c - IItemPropertyGetter implementations used by item model overrides (Item "damaged"/"damage"/
 * "lefthanded"/"cooldown", ItemBow "pull"/"pulling", ItemCompass "angle", ItemClock "time", ItemFishingRod "cast",
 * ItemElytra "broken", ItemShield "blocking") and item_model_for, the model lookup renderers use for held/GUI items. */
#include "model.h"
#include "entity.h"
#include "entity_internal.h"
#include "player.h"
#include "item.h"
#include "game.h"      /* g_game.player: the local player's main hand is the option, not its metadata */
#include "options.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { IT_BOW = 261, IT_COMPASS = 345, IT_FISHING_ROD = 346, IT_CLOCK = 347, IT_SHIELD = 442, IT_ELYTRA = 443 };

int player_is_hand_active(Player *p);   /* item_use.c */
int player_active_hand(Player *p);

typedef struct {
    const ItemStack *st;
    Entity *holder;           /* EntityLivingBase or NULL (dropped items, item frames) */
    Entity *frame;            /* the EntityItemFrame st hangs in (ItemStack.getItemFrame), else NULL */
    World *world;
} PropCtx;

static double pos_mod(double a, double b) { double r = fmod(a, b); return r < 0 ? r + b : r; }

/* EntityLivingBase.getActiveItemStack (by identity) and getItemInUseCount */
static const ItemStack *active_stack(Entity *e, int *in_use) {
    *in_use = 0;
    if (!e) return NULL;
    if (e->player) {
        Player *p = e->player;
        if (!player_is_hand_active(p)) return NULL;
        *in_use = p->item_in_use_count;
        return player_active_hand(p) ? &p->offhand : player_held(p);
    }
    if (!e->lv) return NULL;
    *in_use = e->lv->item_in_use_count;
    return living_active_stack(e);   /* the held stack only while it is the one the use began with */
}

typedef struct { double rotation, rota; int64_t last_tick; } Wobble;

static double wobble(Wobble *wb, World *w, double target, double damping) {
    if (w->info.total_time != wb->last_tick) {
        wb->last_tick = w->info.total_time;
        double d = pos_mod(target - wb->rotation + 0.5, 1.0) - 0.5;
        wb->rota += d * 0.1;
        wb->rota *= damping;
        wb->rotation = pos_mod(wb->rotation + wb->rota, 1.0);
    }
    return wb->rotation;
}

/* Returns NAN for properties the item does not register, so "value >= predicate" fails like a null getter. */
static float prop_get(const char *name, void *vctx) {
    PropCtx *c = vctx;
    const ItemStack *st = c->st;
    Entity *e = c->holder;
    const Item *it = item_by_id(st->id);
    int max_damage = it ? it->max_damage : 0;
    int in_use;

    if (!strcmp(name, "damaged") || !strcmp(name, "damage")) {
        if (max_damage <= 0) return NAN;   /* only damageable items register these getters */
        int unbreakable = st->tag && nbt_int(st->tag, "Unbreakable", 0) != 0;
        if (!strcmp(name, "damaged")) return st->damage > 0 && !unbreakable ? 1.0f : 0.0f;
        float f = (float)st->damage / (float)max_damage;
        return f < 0.0f ? 0.0f : f > 1.0f ? 1.0f : f;
    }
    if (!strcmp(name, "lefthanded")) {                   /* getPrimaryHand() != RIGHT */
        if (!e) return 0.0f;
        if (g_game.player && e == &g_game.player->e) return g_options.main_hand_right ? 0.0f : 1.0f;
        return e->lv && e->lv->left_handed ? 1.0f : 0.0f;
    }
    if (!strcmp(name, "cooldown"))                        /* CooldownTracker: ender pearl / chorus fruit / shield */
        return e && e->player ? player_cooldown_fraction(e, st->id, 0.0f) : 0.0f;

    switch (st->id) {
    case IT_BOW:
        if (!strcmp(name, "pull")) {
            const ItemStack *a = active_stack(e, &in_use);
            if (!a || a->id != IT_BOW) return 0.0f;
            return (float)(72000 - in_use) / 20.0f;
        }
        if (!strcmp(name, "pulling")) return active_stack(e, &in_use) == st ? 1.0f : 0.0f;
        break;
    case IT_SHIELD:
        if (!strcmp(name, "blocking")) return active_stack(e, &in_use) == st ? 1.0f : 0.0f;
        break;
    case IT_ELYTRA:
        if (!strcmp(name, "broken")) return st->damage < max_damage - 1 ? 0.0f : 1.0f;
        break;
    case IT_FISHING_ROD:
        if (!strcmp(name, "cast")) {
            if (!e || !e->player) return 0.0f;
            Player *p = e->player;
            int main = player_held(p) == st, off = &p->offhand == st;
            if (player_held(p)->id == IT_FISHING_ROD) off = 0;
            return (main || off) && p->fishing_hook ? 1.0f : 0.0f;
        }
        break;
    case IT_COMPASS:
        if (!strcmp(name, "angle")) {
            static Wobble wb;
            if (!e && !c->frame) return 0.0f;
            /* a holder's yaw and wobble, or a frame's facing (getFrameRotation: wrapDegrees(180 + index * 90)) and
             * no wobble */
            Entity *src = e ? e : c->frame;
            World *w = c->world ? c->world : src->world;
            double d;
            if (w->dimension == 0) {
                double rot;
                if (e) {
                    rot = (double)e->rotationYaw;
                } else {
                    int f = entity_get_int(c->frame, "hanging.facing", FACE_SOUTH);
                    int h = f == FACE_SOUTH ? 0 : f == FACE_WEST ? 1 : f == FACE_NORTH ? 2 : 3;
                    rot = (double)wrapf((float)(180 + h * 90));
                }
                double yaw = pos_mod(rot / 360.0, 1.0);
                int spx, spy, spz;
                world_spawn_point(w, &spx, &spy, &spz);   /* ItemCompass: World.getSpawnPoint */
                double spawn = atan2((double)spz - src->posZ, (double)spx - src->posX) / 6.283185307179586;
                d = 0.5 - (yaw - 0.25 - spawn);
            } else {
                d = java_math_random();
            }
            if (e) d = wobble(&wb, w, d, 0.8);
            return (float)pos_mod((float)d, 1.0);
        }
        break;
    case IT_CLOCK:
        if (!strcmp(name, "time")) {
            static Wobble wb;
            Entity *src = e ? e : c->frame;
            World *w = c->world ? c->world : src ? src->world : NULL;
            if (!w) return 0.0f;
            double d = w->dimension == 0 ? (double)world_get_celestial_angle(w, 1.0f) : java_math_random();
            return (float)wobble(&wb, w, d, 0.9);
        }
        break;
    }
    return NAN;   /* no such property on this item: an override naming it never matches */
}

/* RenderItem.getItemModelWithOverrides(stack, world, entity): the getters see an EntityLivingBase or null; an item
 * frame passed as the holder is the stack's ItemStack.getItemFrame instead (RenderItemFrame passes no entity) */
const BakedModel *item_model_for(const ItemStack *st, Entity *holder, World *world) {
    Entity *frame = NULL;
    if (holder && !holder->lv && holder->kind != ENT_PLAYER) {
        if (entity_is_type(holder, "item_frame") && entity_display_item(holder) == st) frame = holder;
        holder = NULL;
    }
    PropCtx ctx = {st, holder, frame, world};
    return models_get_item_overridden(st->id, st->damage, prop_get, &ctx);
}
