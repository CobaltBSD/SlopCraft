/* leash.c - leashes: the EntityLiving leash state (Leashed / Leash NBT, setLeashHolder / clearLeashed /
 * canBeLeashedTo / recreateLeash), the EntityCreature.updateLeashedState physics (follow, pull, break at 10 blocks,
 * drop the lead) and ItemLead (right-click a mob to leash it, right-click a fence to move the leash to a knot).
 * EntityLeashKnot itself is an EntityHanging and lives in mobs_misc.c (leash_knot_at / leash_knot_create).
 *
 * Renderer contract (RenderLiving.renderLeash): entity_get_int(e, "leash.leashed") tells whether to draw a lead,
 * "leash.holder_id" is the holder's entity id and "leash.knot" whether it is a fence knot (the knot's anchor is
 * offset differently in vanilla); the anchor point itself is entity_get_float(e, "leash.x"/"leash.y"/"leash.z"). */
#include "entity_internal.h"

#define ITEM_LEAD 420

int leash_is_leashed(const Entity *e) { return e && e->lv && e->lv->leashed; }
Entity *leash_get_holder(const Entity *e) { return e && e->lv ? e->lv->leash_holder : NULL; }

/* EntityLiving.setLeashHolder: the packet argument is kept for parity but singleplayer has no entity tracker. */
void leash_set_holder(Entity *e, Entity *holder, int send) {
    (void)send;
    if (!e || !e->lv) return;
    e->lv->leashed = 1;
    e->lv->leash_holder = holder;
    if (e->riding) entity_dismount(e);
}

void leash_clear(Entity *e, int send, int drop_lead) {
    (void)send;
    if (!e || !e->lv || !e->lv->leashed) return;
    e->lv->leashed = 0;
    e->lv->leash_holder = NULL;
    if (drop_lead) entity_drop_item(e, stack_make(ITEM_LEAD, 1, 0), 0.0f);
}

/* EntityLiving.canBeLeashedTo: !getLeashed() && !(this instanceof IMob), with the per-type overrides in the VT
 * (AbstractHorse: not undead; EntityTameable: no IMob test; EntityWolf: not angry; EntityVillager: never). */
int leash_can_be_leashed_to(Entity *e, Entity *player) {
    if (!e || !e->lv || !e->lv->is_mob) return 0;
    if (e->lv->leashed) return 0;
    const EntityVT *vt = entity_vt(e);
    if (vt->can_be_leashed) return vt->can_be_leashed(e, player);
    /* EntityAmbientCreature.canBeLeashedTo returns false (bat is the only one) */
    if (e->type && e->type->category == CAT_AMBIENT) return 0;
    /* audit: EntityWolf.canBeLeashedTo = !isAngry() && EntityTameable's !getLeashed() */
    if (entity_is_type(e, "wolf") && entity_get_int(e, "wolf.angry", 0)) return 0;
    return !(e->type && (e->type->flags & ETF_MONSTER));   /* IMob */
}

/* EntityLiving.writeEntityToNBT leash part: a UUID for a living holder, the block for a hanging one. */
Nbt *leash_write_nbt(Entity *e) {
    Living *lv = e->lv;
    if (!lv) return NULL;
    Entity *h = lv->leash_holder;
    /* audit: vanilla writes "Leash" only for a resolved holder; a mob saved before its first tick after loading keeps
     * Leashed = 1 without a holder and drops its lead on the next load (the vanilla lead-breaking quirk) */
    if (!h) return NULL;
    Nbt *c = nbt_new(TAG_COMPOUND, "Leash");
    if (entity_is_living(h)) {
        nbt_set_uuid(c, "UUID", h->uuid_most, h->uuid_least);
    } else if (h->kind == ENT_HANGING) {
        nbt_set_int(c, TAG_INT, "X", entity_get_int(h, "hanging.x", 0));
        nbt_set_int(c, TAG_INT, "Y", entity_get_int(h, "hanging.y", 0));
        nbt_set_int(c, TAG_INT, "Z", entity_get_int(h, "hanging.z", 0));
    }
    return c;
}

static int any_living(Entity *o, void *ctx) { (void)ctx; return entity_is_living(o) && !o->isDead; }

/* EntityLiving.recreateLeash */
static void leash_recreate(Entity *e) {
    Living *lv = e->lv;
    const Nbt *t = lv->leash_nbt;
    int64_t most = 0, least = 0;
    if (lv->leashed && t) {
        if (nbt_get_uuid(t, "UUID", &most, &least)) {
            Entity *local[64], **list;
            int n;
            list = world_entities_in_aabb_alloc(e->world, e, aabb_grow(e->bb, 10.0, 10.0, 10.0), any_living, NULL, local, 64, &n);
            for (int i = 0; i < n; i++) {
                if (list[i]->uuid_most != most || list[i]->uuid_least != least) continue;
                leash_set_holder(e, list[i], 1);
                break;
            }
            if (list != local) free(list);
        } else if (nbt_has(t, "X") && nbt_has(t, "Y") && nbt_has(t, "Z")) {
            int x = (int)nbt_int(t, "X", 0), y = (int)nbt_int(t, "Y", 0), z = (int)nbt_int(t, "Z", 0);
            Entity *k = leash_knot_at(e->world, x, y, z);
            if (!k) k = leash_knot_create(e->world, x, y, z);
            if (k) leash_set_holder(e, k, 1);
        } else {
            leash_clear(e, 0, 1);
        }
    }
    nbt_free(lv->leash_nbt);
    lv->leash_nbt = NULL;
}

/* EntityCreature is the subclass that follows its holder. The living mobs that are NOT EntityCreature (so keep the
 * plain EntityLiving.updateLeashedState) are the ambient / water / slime / flying ones and the two bosses. */
static int is_entity_creature(const Entity *e) {
    /* audit: EntityWither extends EntityMob, so it IS an EntityCreature */
    static const char *not_creature[] = {"bat", "squid", "slime", "magma_cube", "ghast", "ender_dragon"};
    if (!e->lv || !e->lv->is_mob) return 0;
    for (size_t i = 0; i < sizeof not_creature / sizeof not_creature[0]; i++)
        if (entity_is_type(e, not_creature[i])) return 0;
    return 1;
}

/* EntityCreature.followLeashSpeed (EntityLlama overrides it with 2.0) */
static double follow_leash_speed(const Entity *e) { return entity_is_type(e, "llama") ? 2.0 : 1.0; }

/* EntityCreature.onLeashDistance (AbstractHorse stops eating its haystack past 6 blocks) */
static void on_leash_distance(Entity *e, float f) {
    if (f > 6.0f && entity_get_int(e, "horse.eating", 0)) entity_set_int(e, "horse.eating", 0);
}

/* Entity.getDistance: float differences, MathHelper.sqrt (float) */
float leash_distance(const Entity *e, const Entity *h) {
    float dx = (float)(e->posX - h->posX), dy = (float)(e->posY - h->posY), dz = (float)(e->posZ - h->posZ);
    return (float)sqrt((double)(dx * dx + dy * dy + dz * dz));
}
/* new Vec3d(holder - this).normalize().scale(max(f - 2, 0)); Vec3d.normalize uses MathHelper.sqrt (float) and
 * returns ZERO below 1.0E-4 */
Vec3d leash_follow_offset(const Entity *e, const Entity *h, float f) {
    Vec3d v = v3d(h->posX - e->posX, h->posY - e->posY, h->posZ - e->posZ);
    double len = (double)(float)sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    if (len < 1.0E-4) return v3d(0, 0, 0);
    double s = (double)(f - 2.0f > 0.0f ? f - 2.0f : 0.0f);
    return v3d(v.x / len * s, v.y / len * s, v.z / len * s);
}

void leash_update_state(Entity *e) {
    Living *lv = e->lv;
    if (!lv) return;
    if (lv->leash_nbt) leash_recreate(e);
    if (!lv->leashed) return;
    if (!entity_is_alive(e)) leash_clear(e, 1, 1);
    Entity *h = lv->leash_holder;
    if (!h || h->isDead) { leash_clear(e, 1, 1); return; }
    if (!is_entity_creature(e) || h->world != e->world) return;

    /* EntityCreature.updateLeashedState */
    living_set_home(e, (int)h->posX, (int)h->posY, (int)h->posZ, 5);
    float f = leash_distance(e, h);
    if ((e->type && (e->type->flags & ETF_TAMEABLE)) && lv->sitting) {
        if (f > 10.0f) leash_clear(e, 1, 1);
        return;
    }
    on_leash_distance(e, f);
    if (f > 10.0f) {
        leash_clear(e, 1, 1);
        ai_set_control_flag(e, 1, 0);
    } else if (f > 6.0f) {
        double d = (h->posX - e->posX) / (double)f;
        double d2 = (h->posY - e->posY) / (double)f;
        double d3 = (h->posZ - e->posZ) / (double)f;
        e->motionX += d * fabs(d) * 0.4;
        e->motionY += d2 * fabs(d2) * 0.4;
        e->motionZ += d3 * fabs(d3) * 0.4;
    } else {
        ai_set_control_flag(e, 1, 1);
        Vec3d v = leash_follow_offset(e, h, f);
        nav_try_move_to_xyz(e, e->posX + v.x, e->posY + v.y, e->posZ + v.z, follow_leash_speed(e));
    }
}

/* EntityLiving.processInitialInteract leash part (runs before the type's processInteract). */
int leash_process_interact(Entity *target, Entity *player, int hand) {
    if (!target || !target->lv || !target->lv->is_mob) return 0;
    int creative = entity_is_creative(player);
    if (leash_is_leashed(target) && leash_get_holder(target) == player) {
        leash_clear(target, 1, !creative);
        return 1;
    }
    ItemStack *st = living_slot(player, hand ? EQ_OFFHAND : EQ_MAINHAND);
    if (st && !stack_empty(st) && st->id == ITEM_LEAD && leash_can_be_leashed_to(target, player)) {
        leash_set_holder(target, player, 1);
        if (!creative) {
            st->count--;
            if (st->count <= 0) { stack_free(st); memset(st, 0, sizeof *st); }
        }
        return 1;
    }
    return 0;
}

/* ItemLead.attachToFence */
int leash_attach_to_fence(Entity *player, World *w, int x, int y, int z) {
    Entity *knot = leash_knot_at(w, x, y, z);
    int any = 0;
    Entity *local[64], **list;
    AABB box = aabb(x - 7.0, y - 7.0, z - 7.0, x + 7.0, y + 7.0, z + 7.0);
    int n;
    list = world_entities_in_aabb_alloc(w, NULL, box, any_living, NULL, local, 64, &n);
    for (int i = 0; i < n; i++) {
        Entity *m = list[i];
        if (!m->lv || !m->lv->is_mob) continue;
        if (!leash_is_leashed(m) || leash_get_holder(m) != player) continue;
        if (!knot) knot = leash_knot_create(w, x, y, z);
        if (!knot) break;
        leash_set_holder(m, knot, 1);
        any = 1;
    }
    if (list != local) free(list);
    return any;
}

/* EntityLeashKnot.processInitialInteract */
int leash_knot_interact(Entity *knot, Entity *player) {
    int any = 0;
    Entity *local[64], **list;
    AABB box = aabb(knot->posX - 7.0, knot->posY - 7.0, knot->posZ - 7.0, knot->posX + 7.0, knot->posY + 7.0, knot->posZ + 7.0);
    int n;
    list = world_entities_in_aabb_alloc(knot->world, NULL, box, any_living, NULL, local, 64, &n);
    for (int i = 0; i < n; i++) {
        Entity *m = list[i];
        if (!m->lv || !m->lv->is_mob) continue;
        if (!leash_is_leashed(m) || leash_get_holder(m) != player) continue;
        leash_set_holder(m, knot, 1);
        any = 1;
    }
    if (!any) {
        entity_set_dead(knot);
        if (entity_is_creative(player)) {
            for (int i = 0; i < n; i++) {
                Entity *m = list[i];
                if (!m->lv || !m->lv->is_mob) continue;
                if (!leash_is_leashed(m) || leash_get_holder(m) != knot) continue;
                leash_clear(m, 1, 0);
            }
        }
    }
    if (list != local) free(list);
    return 1;
}
