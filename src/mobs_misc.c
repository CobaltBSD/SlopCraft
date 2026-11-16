/* mobs_misc.c - non-mob entities: EntityXPOrb, EntityLightningBolt (+ WorldServer thunder strikes), EntityAreaEffectCloud,
 * EntityBoat, EntityMinecart* (rideable, chest, furnace, TNT, hopper, spawner, command block), EntityPainting,
 * EntityItemFrame, EntityLeashKnot, EntityArmorStand, EntityFireworkRocket, EntityEnderCrystal, EntityEnderEye,
 * and ItemStack.onItemUse for entity-placing items. */
#include "dragon_fight.h"
#include "entity_internal.h"
#include "mods.h"   /* Forge's lightning and XP orb events (mods agent) */
#include "particles.h"
#include "audio.h"
#include "scoreboard.h"   /* scoreboard teams (commands agent) */
#include "crafting.h"     /* loot_fill_slots: EntityMinecartContainer.addLoot */
#include "tile_tick.h"    /* the mods' item handlers (a hopper minecart pulls from a Forge machine) */
#include "game.h"         /* g_game.world: the client world the moving sounds belong to */
#include "stats.h"        /* [items] stat.useItem of a spawn egg used on a liquid */
void maps_frame_removed(World *w, ItemStack *st, int frame_entity_id);   /* maps.c: EntityItemFrame.removeFrameFromMap */

void world_new_explosion(World *w, Entity *exploder, double x, double y, double z, float size, int fire, int smoke);
void player_open_container(Entity *e, World *w, int x, int y, int z, int kind);   /* glue.c */
Nbt *tile_get(World *w, int x, int y, int z);                                    /* tileentity.c */
int nbt_equal(const Nbt *a, const Nbt *b);                                       /* item.c */

static JRandom *R(Entity *e) { return &e->rand; }
static const int FACE_OFF[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
static int no_collide(const Entity *e) { (void)e; return 0; }
static int yes_collide(const Entity *e) { return !e->isDead; }

static void shrink_unless_creative(Entity *player, ItemStack *st) {
    if (entity_is_creative(player)) return;
    st->count--;
    if (st->count <= 0) { stack_free(st); memset(st, 0, sizeof *st); }
}
/* ItemStack.hasDisplayName -> setCustomNameTag(getDisplayName()) (an empty name counts too) */
static void apply_custom_name_from_stack(Entity *e, const ItemStack *st) {
    if (!st->tag) return;
    const Nbt *disp = nbt_get(st->tag, "display");
    const Nbt *n = disp ? nbt_get(disp, "Name") : NULL;
    if (n && n->type == TAG_STRING) { free(e->custom_name); e->custom_name = xstrdup(n->str ? n->str : ""); }
}

/* NBTTagCompound.merge: every tag of src replaces the same-named one of dst, except that two compounds merge */
static void nbt_merge_compound(Nbt *dst, const Nbt *src) {
    for (int i = 0; i < src->count; i++) {
        const Nbt *c = src->children[i];
        if (!c->name) continue;
        Nbt *d = nbt_get(dst, c->name);
        if (c->type == TAG_COMPOUND && d && d->type == TAG_COMPOUND) { nbt_merge_compound(d, c); continue; }
        if (d) nbt_remove(dst, c->name);
        nbt_add(dst, nbt_clone(c));
    }
}

/* ================================================================== XP orbs */
typedef struct { int value, health, color, target_color, closest_id; } XpData;
#define XD(e) DATA(e, XpData)

int xp_orb_split(int v) {
    if (v >= 2477) return 2477;
    if (v >= 1237) return 1237;
    if (v >= 617) return 617;
    if (v >= 307) return 307;
    if (v >= 149) return 149;
    if (v >= 73) return 73;
    if (v >= 37) return 37;
    if (v >= 17) return 17;
    if (v >= 7) return 7;
    if (v >= 3) return 3;
    return 1;
}

Entity *entity_spawn_xp_orb(World *w, double x, double y, double z, int value) {
    Entity *e = entity_create_by_name(w, "xp_orb");
    if (!e) return NULL;
    entity_set_size(e, 0.5f, 0.5f);   /* this constructor's size; EntityXPOrb(World) (NBT, /summon) is 0.25 */
    entity_set_position(e, x, y, z);
    /* audit: EntityXPOrb(World, x, y, z, n) draws from Math.random(), not World.rand */
    e->rotationYaw = (float)(java_math_random() * 360.0);
    e->motionX = (double)((float)(java_math_random() * 0.20000000298023224 - 0.10000000149011612) * 2.0f);
    e->motionY = (double)((float)(java_math_random() * 0.2) * 2.0f);
    e->motionZ = (double)((float)(java_math_random() * 0.20000000298023224 - 0.10000000149011612) * 2.0f);
    XD(e)->value = value;
    return world_add_entity(w, e);
}

static void xp_construct(Entity *e) { XD(e)->health = 5; }

/* EntityXPOrb.onUpdate (audit: it stopped after a death in Entity.onEntityUpdate and its target search counted
 * spectators) */
static void xp_tick(Entity *e) {
    World *w = e->world;
    XpData *d = XD(e);
    if (w->is_remote) entity_client_base_update(e);   /* the client runs the whole onUpdate too (xp_client_tick) */
    else entity_base_update(e);
    if (e->pickupDelay > 0) e->pickupDelay--;
    e->prevPosX = e->posX; e->prevPosY = e->posY; e->prevPosZ = e->posZ;
    if (!e->no_gravity) e->motionY -= 0.029999999329447746;
    if (blk_material(world_get_state(w, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ))) == &MAT_LAVA) {
        e->motionY = 0.20000000298023224;
        e->motionX = (double)(jr_float_diff(R(e)) * 0.2f);
        e->motionZ = (double)(jr_float_diff(R(e)) * 0.2f);
        entity_play_sound(e, "entity.generic.burn", 0.4f, 2.0f + jr_next_float(R(e)) * 0.4f);
    }
    entity_push_out_of_blocks(e, e->posX, (e->bb.minY + e->bb.maxY) / 2.0, e->posZ);
    Entity *closest = d->closest_id ? world_entity_by_id(w, d->closest_id) : NULL;
    if (d->target_color < d->color - 20 + e->id % 100) {
        if (!closest || entity_dist_sq(closest, e) > 64.0) {
            closest = world_closest_player(w, e->posX, e->posY, e->posZ, 8.0, 1);   /* getClosestPlayerToEntity: NOT_SPECTATING */
            d->closest_id = closest ? closest->id : 0;
        }
        d->target_color = d->color;
    }
    if (closest && closest->player && closest->player->game_type == 3) { closest = NULL; d->closest_id = 0; }
    if (closest) {
        double dx = (closest->posX - e->posX) / 8.0;
        double dy = (closest->posY + (double)entity_get_eye_height(closest) / 2.0 - e->posY) / 8.0;
        double dz = (closest->posZ - e->posZ) / 8.0;
        double d4 = sqrt(dx * dx + dy * dy + dz * dz);
        double d5 = 1.0 - d4;
        if (d5 > 0.0) {
            d5 = d5 * d5;
            e->motionX += dx / d4 * d5 * 0.1;
            e->motionY += dy / d4 * d5 * 0.1;
            e->motionZ += dz / d4 * d5 * 0.1;
        }
    }
    entity_move(e, 0, e->motionX, e->motionY, e->motionZ);
    float f = 0.98f;
    if (e->onGround) f = bs_block(world_get_state(w, floor_i(e->posX), floor_i(e->bb.minY) - 1, floor_i(e->posZ)))->slipperiness * 0.98f;
    e->motionX *= (double)f;
    e->motionY *= 0.9800000190734863;
    e->motionZ *= (double)f;
    if (e->onGround) e->motionY *= -0.8999999761581421;
    d->color++;
    e->age++;
    if (e->age >= 6000) entity_set_dead(e);
}

static int xp_attack_from(Entity *e, const DamageSource *s, float amount) {
    if (entity_invulnerable_to(e, s)) return 0;
    e->velocity_changed = 1;
    XD(e)->health = (int)((float)XD(e)->health - amount);
    if (XD(e)->health <= 0) entity_set_dead(e);
    return 0;
}

/* EnchantmentHelper.getEnchantedItem(MENDING): a random piece of equipment (EntityEquipmentSlot order) that has
 * Mending, damaged or not (audit: only damaged ones were candidates) */
static ItemStack *mending_item(Entity *player) {
    ItemStack *cand[6];
    int n = 0;
    for (int s = 0; s < 6; s++) {
        ItemStack *st = living_slot(player, s);
        if (stack_empty(st) || ench_level(st, 70) <= 0) continue;
        cand[n++] = st;
    }
    return n ? cand[jr_next_int_n(&player->rand, n)] : NULL;
}

void xp_orb_tick_pickup(Entity *e, Entity *player) {
    Player *p = entity_player(player);
    if (!p || e->isDead) return;
    if (e->pickupDelay != 0 || p->xp_orb_cooldown != 0) return;
    if (!mods_event_pickup_xp(player, e)) return;   /* Forge's PlayerPickupXpEvent: cancelled, the orb stays */
    p->xp_orb_cooldown = 2;
    entity_on_item_pickup(player, e, 1);   /* onItemPickup(this, 1): the client's sound at the orb */
    XpData *d = XD(e);
    ItemStack *st = mending_item(player);
    if (st && st->damage > 0) {   /* isItemDamaged */
        int j = d->value * 2 < st->damage ? d->value * 2 : st->damage;
        d->value -= j / 2;
        st->damage -= j;
    }
    if (d->value > 0) player_add_experience(p, d->value);
    entity_set_dead(e);
}

static void xp_collide(Entity *e, Entity *player) { xp_orb_tick_pickup(e, player); }

static void xp_read(Entity *e, const Nbt *t) {
    XpData *d = XD(e);
    d->health = (int)(int16_t)nbt_int(t, "Health", 0);     /* EntityXPOrb.readEntityFromNBT: getShort, 0 when absent */
    e->age = (int)(int16_t)nbt_int(t, "Age", 0);
    d->value = (int)(int16_t)nbt_int(t, "Value", 0);
}
static void xp_write(Entity *e, Nbt *t) {
    XpData *d = XD(e);
    nbt_set_int(t, TAG_SHORT, "Health", (int16_t)d->health);
    nbt_set_int(t, TAG_SHORT, "Age", (int16_t)e->age);
    nbt_set_int(t, TAG_SHORT, "Value", (int16_t)d->value);
}
static int xp_icon(int v) {
    if (v >= 2477) return 10;
    if (v >= 1237) return 9;
    if (v >= 617) return 8;
    if (v >= 307) return 7;
    if (v >= 149) return 6;
    if (v >= 73) return 5;
    if (v >= 37) return 4;
    if (v >= 17) return 3;
    if (v >= 7) return 2;
    if (v >= 3) return 1;
    return 0;
}
static int xp_get_int(const Entity *e, const char *k, int *o) {
    XpData *d = XD(e);
    if (!strcmp(k, "xp_orb.value")) { *o = d->value; return 1; }
    if (!strcmp(k, "xp_orb.age")) { *o = d->color; return 1; }
    if (!strcmp(k, "xp_orb.icon")) { *o = xp_icon(d->value); return 1; }
    return 0;
}
static int xp_set_int(Entity *e, const char *k, int v) { if (!strcmp(k, "xp_orb.value")) { XD(e)->value = v; return 1; } return 0; }
/* EntityXPOrb.onUpdate on a client is the same method: gravity, the lava hop, pushOutOfBlocks, the pull towards the
 * closest player, the move, the friction of the block underneath and the bounce, xpColor and xpOrbAge */
static void xp_client_tick(Entity *e) { xp_tick(e); }
const EntityVT XP_ORB_VT = {
    .construct = xp_construct, .tick = xp_tick, .client_tick = xp_client_tick, .attack_from = xp_attack_from,
    .collide_with_player = xp_collide,
    .read_nbt = xp_read, .write_nbt = xp_write, .get_int = xp_get_int, .set_int = xp_set_int, .can_be_collided_with = no_collide,
};

/* ================================================================== lightning */
typedef struct { int state, living_time, effect_only; int64_t vertex; } BoltData;
#define BD(e) DATA(e, BoltData)

static void bolt_place_fire(Entity *e, int x, int y, int z) {
    World *w = e->world;
    const Block *fire = block_by_id(ID_FIRE);
    if (world_is_air(w, x, y, z) && (!fire->cls->can_place_at || fire->cls->can_place_at(fire, w, x, y, z)))
        world_set_state(w, x, y, z, fire->default_state, 3);
}

Entity *world_spawn_lightning(World *w, double x, double y, double z, int effect_only) {
    Entity *e = entity_create_by_name(w, "lightning_bolt");
    if (!e) return NULL;
    BoltData *d = BD(e);
    entity_set_location_and_angles(e, x, y, z, 0.0f, 0.0f);
    d->state = 2;
    d->vertex = jr_next_long(R(e));
    d->living_time = jr_next_int_n(R(e), 3) + 1;
    d->effect_only = effect_only;
    int bx = floor_i(x), by = floor_i(y), bz = floor_i(z);
    if (!effect_only && gamerule_bool(w, "doFireTick", 1) && (w->info.difficulty == 2 || w->info.difficulty == 3) &&
        world_is_area_loaded(w, bx - 10, by - 10, bz - 10, bx + 10, by + 10, bz + 10)) {
        bolt_place_fire(e, bx, by, bz);
        for (int i = 0; i < 4; i++) {
            int rv0 = jr_next_int_n(R(e), 3);
            int rv1 = jr_next_int_n(R(e), 3);
            int rv2 = jr_next_int_n(R(e), 3);
            bolt_place_fire(e, bx + rv0 - 1, by + rv1 - 1, bz + rv2 - 1);
        }
    }
    return world_add_entity(w, e);
}

/* getEntitiesWithinAABBExcludingEntity: NOT_SPECTATING; bolts live in World.weatherEffects, not in the entity list,
 * so other bolts are never struck */
static int bolt_filter(Entity *o, void *ctx) {
    (void)ctx;
    if (o->kind == ENT_PLAYER && o->player && o->player->game_type == 3) return 0;
    return !o->isDead && !entity_is_type(o, "lightning_bolt");
}

/* Entity.onStruckByLightning (overrides that call super, e.g. EntityCreeper, use this first) */
static void entity_struck_by_lightning_default(Entity *o) {
    entity_attack(o, DMG_LIGHTNING, 5.0f);   /* DamageSource.LIGHTNING_BOLT: not fire damage, fire-immune mobs are hurt too */
    o->fire++;
    if (o->fire == 0) entity_set_fire(o, 8);
}

static void bolt_tick(Entity *e) {
    BoltData *d = BD(e);
    World *w = e->world;
    entity_base_update(e);
    if (d->state == 2) {
        world_play_sound(w, NULL, e->posX, e->posY, e->posZ, "entity.lightning.thunder", SC_WEATHER, 10000.0f, 0.8f + jr_next_float(R(e)) * 0.2f);
        world_play_sound(w, NULL, e->posX, e->posY, e->posZ, "entity.lightning.impact", SC_WEATHER, 2.0f, 0.5f + jr_next_float(R(e)) * 0.2f);
    }
    d->state--;
    if (d->state < 0) {
        if (d->living_time == 0) {
            entity_set_dead(e);
        } else if (d->state < -jr_next_int_n(R(e), 10)) {
            d->living_time--;
            d->state = 1;
            if (!d->effect_only) {
                d->vertex = jr_next_long(R(e));
                int bx = floor_i(e->posX), by = floor_i(e->posY), bz = floor_i(e->posZ);
                if (gamerule_bool(w, "doFireTick", 1) && world_is_area_loaded(w, bx - 10, by - 10, bz - 10, bx + 10, by + 10, bz + 10))
                    bolt_place_fire(e, bx, by, bz);
            }
        }
    }
    if (d->state >= 0) {
        w->info.world_time = w->info.world_time;   /* lastLightningBolt (sky flash) is client state */
        if (!d->effect_only) {
            AABB box = aabb(e->posX - 3.0, e->posY - 3.0, e->posZ - 3.0, e->posX + 3.0, e->posY + 6.0 + 3.0, e->posZ + 3.0);
            Entity *list[512];
            int n = world_entities_in_aabb_parts(w, e, box, bolt_filter, NULL, list, 512);   /* the dragon's parts too */
            for (int i = 0; i < n; i++) {
                Entity *o = list[i];
                const EntityVT *vt = o->type ? entity_vt(o) : NULL;
                /* ForgeEventFactory.onEntityStruckByLightning: EntityStruckByLightningEvent may spare it */
                if (!mods_event_struck_by_lightning(o, e)) continue;
                if (vt && vt->on_struck_by_lightning) { vt->on_struck_by_lightning(o, e); continue; }
                if (o->kind == ENT_HANGING) continue;   /* EntityHanging.onStruckByLightning is empty */
                entity_struck_by_lightning_default(o);
            }
        }
    }
}
static int bolt_get_int(const Entity *e, const char *k, int *o) {
    if (!strcmp(k, "lightning.seed")) { *o = (int)BD(e)->vertex; return 1; }
    if (!strcmp(k, "lightning.state")) { *o = BD(e)->state; return 1; }
    return 0;
}
/* client-side bolt (SPacketSpawnGlobalEntity): "lightning.effect_only" 1 = no fire / damage when ticked */
static int bolt_set_int(Entity *e, const char *k, int v) {
    BoltData *d = BD(e);
    if (!strcmp(k, "lightning.state")) { d->state = v; return 1; }
    if (!strcmp(k, "lightning.seed")) { d->vertex = v; return 1; }
    if (!strcmp(k, "lightning.living_time")) { d->living_time = v; return 1; }
    if (!strcmp(k, "lightning.effect_only")) { d->effect_only = v != 0; return 1; }
    return 0;
}
const EntityVT LIGHTNING_VT = { .tick = bolt_tick, .get_int = bolt_get_int, .set_int = bolt_set_int, .can_be_collided_with = no_collide };

/* Entity.getPosition(): new BlockPos(posX, posY + 0.5, posZ) */
static int living_sky_filter(Entity *o, void *ctx) {
    (void)ctx;
    return entity_is_living(o) && entity_is_alive(o) && world_can_see_sky(o->world, floor_i(o->posX), floor_i(o->posY + 0.5), floor_i(o->posZ));
}
/* WorldServer.updateBlocks thunder part for one chunk; called by world_random_ticks (world.c) before the chunk's
 * ice-and-snow roll and random ticks, so the world RNG and update LCG are drawn in vanilla's order per chunk */
void lightning_weather_tick_chunk(World *w, Chunk *c, int raining, int thundering) {
    if (!w || w->dimension != 0 || !w->has_sky_light) return;
    if (!raining || !thundering) return;
    {
        if (jr_next_int_n(&w->rand, 100000) != 0) return;
        w->update_lcg = (int32_t)((uint32_t)w->update_lcg * 3u + 1013904223u);
        int32_t l = w->update_lcg >> 2;
        int x = c->cx * 16 + (l & 15), z = c->cz * 16 + ((l >> 8) & 15);
        int y = world_get_precipitation_height(w, x, z);   /* getPrecipitationHeight: stops at glass, unlike the light heightmap */
        /* adjustPosToNearbyEntity */
        AABB box = aabb_grow(aabb(x, y, z, x, 256.0, z), 3.0, 3.0, 3.0);
        Entity *local[32], **ents;
        int ne;   /* every one: the draw is bounded by the whole list's size */
        ents = world_entities_in_aabb_alloc(w, NULL, box, living_sky_filter, NULL, local, 32, &ne);
        Entity *t = ne > 0 ? ents[jr_next_int_n(&w->rand, ne)] : NULL;
        if (ents != local) free(ents);
        if (t) {
            x = floor_i(t->posX); y = floor_i(t->posY + 0.5); z = floor_i(t->posZ);   /* getPosition() */
        } else if (y == -1) {
            y += 2;
        }
        if (!world_is_raining_at(w, x, y, z)) return;
        float additional = difficulty_additional_at(w, x, y, z);
        if (gamerule_bool(w, "doMobSpawning", 1) && jr_next_double(&w->rand) < (double)additional * 0.01) {
            Entity *h = entity_create_by_name(w, "skeleton_horse");
            if (h) {
                skeleton_horse_set_trap(h, 1);
                ageable_set_growing_age(h, 0);
                entity_set_position(h, x, y, z);
                world_add_entity(w, h);
            }
            world_spawn_lightning(w, x, y, z, 1);
        } else {
            world_spawn_lightning(w, x, y, z, 0);
        }
    }
}

/* ================================================================== area effect cloud */
#define MAX_CLOUD_HITS 64
typedef struct {
    float radius, radius_on_use, radius_per_tick;
    int duration, wait_time, reapplication_delay, duration_on_use, waiting;
    int color, color_set; char potion[64];
    Effect effects[16]; int effect_count;
    int owner_id; int64_t owner_most, owner_least; int has_owner;
    int particle, particle_p1, particle_p2;
    int hit_ids[MAX_CLOUD_HITS], hit_until[MAX_CLOUD_HITS]; int hit_count;
} CloudData;
#define CD(e) DATA(e, CloudData)

static void cloud_set_radius(Entity *e, float r) {
    CD(e)->radius = r;
    double x = e->posX, y = e->posY, z = e->posZ;
    entity_set_size(e, r * 2.0f, 0.5f);
    entity_set_position(e, x, y, z);
}

static void cloud_construct(Entity *e) {
    CloudData *d = CD(e);
    d->duration = 600;
    d->wait_time = 20;
    d->reapplication_delay = 20;
    d->particle = PT_SPELL_MOB;
    d->color = 0;
    e->noClip = 1;
    e->isImmuneToFire = 1;
    cloud_set_radius(e, 3.0f);
}

Entity *area_effect_cloud_create(World *w, double x, double y, double z) {
    Entity *e = entity_create_by_name(w, "area_effect_cloud");
    if (e) entity_set_position(e, x, y, z);
    return e;
}
void area_effect_cloud_setup(Entity *c, float radius, float radius_on_use, int wait, int duration, int radius_per_tick_mode) {
    CloudData *d = CD(c);
    cloud_set_radius(c, radius);
    d->radius_on_use = radius_on_use;
    d->wait_time = wait;
    d->duration = duration > 0 ? duration : d->duration / 2;
    if (radius_per_tick_mode == 1) d->radius_per_tick = -radius / (float)d->duration;
    else if (radius_per_tick_mode == 2) d->radius_per_tick = (7.0f - radius) / (float)d->duration;
}
void area_effect_cloud_add_effect(Entity *c, int potion, int duration, int amplifier, int ambient, int particles) {
    CloudData *d = CD(c);
    if (d->effect_count >= 16 || potion <= 0 || potion >= EFF_COUNT) return;
    Effect *ef = &d->effects[d->effect_count++];
    ef->potion = potion; ef->duration = duration; ef->amplifier = amplifier; ef->ambient = ambient; ef->particles = particles;
    if (!d->color_set) {
        PotionSpec sp[16];
        Effect all[32];
        int n = d->potion[0] ? potion_type_effects(d->potion, sp, 16) : 0;
        for (int i = 0; i < n; i++) { all[i].potion = sp[i].potion; all[i].duration = sp[i].duration; all[i].amplifier = sp[i].amplifier; all[i].ambient = sp[i].ambient; all[i].particles = sp[i].particles; }
        for (int i = 0; i < d->effect_count; i++) all[n++] = d->effects[i];
        d->color = potion_color_of(all, n);
    }
}
/* EntityAreaEffectCloud.getOwner: cached entity, else the UUID lookup */
static Entity *cloud_owner(Entity *c) {
    CloudData *d = CD(c);
    Entity *o = d->owner_id ? world_entity_by_id(c->world, d->owner_id) : NULL;
    if (!o && d->has_owner) {
        o = world_entity_by_uuid(c->world, d->owner_most, d->owner_least);
        if (o) d->owner_id = o->id;
    }
    return o;
}

static int dragon_cloud_filter(Entity *o, void *ctx) {
    (void)ctx;
    if (o->isDead || !entity_is_type(o, "area_effect_cloud")) return 0;
    Entity *owner = cloud_owner(o);
    return owner && entity_is_type(owner, "ender_dragon");
}

/* ItemGlassBottle.onItemRightClick, dragon part: the first live cloud owned by an EntityDragon inside the player's box
 * grown by 2 shrinks by 0.5 radius and the bottle becomes dragon's breath (the caller converts the item). */
int area_effect_cloud_bottle_breath(World *w, Entity *player) {
    Entity *list[16];
    int n = world_entities_in_aabb(w, NULL, aabb_grow(player->bb, 2.0, 2.0, 2.0), dragon_cloud_filter, NULL, list, 16);
    if (n <= 0) return 0;
    cloud_set_radius(list[0], CD(list[0])->radius - 0.5f);
    world_play_sound(w, NULL, player->posX, player->posY, player->posZ, "item.bottle.fill_dragonbreath", SC_NEUTRAL, 1.0f, 1.0f);
    return 1;
}

void area_effect_cloud_set_owner(Entity *c, Entity *owner, int particle) {
    CloudData *d = CD(c);
    if (owner) { d->owner_id = owner->id; d->owner_most = owner->uuid_most; d->owner_least = owner->uuid_least; d->has_owner = 1; }
    d->particle = particle;
}

Entity *area_effect_cloud_from_potion(Entity *pe, const ItemStack *st) {
    Entity *c = area_effect_cloud_create(pe->world, pe->posX, pe->posY, pe->posZ);
    if (!c) return NULL;
    CloudData *d = CD(c);
    Entity *thrower = projectile_thrower(pe);
    area_effect_cloud_set_owner(c, thrower, PT_SPELL_MOB);
    cloud_set_radius(c, 3.0f);
    d->radius_on_use = -0.5f;
    d->wait_time = 10;
    d->radius_per_tick = -d->radius / (float)d->duration;
    if (st->tag) {
        snprintf(d->potion, sizeof d->potion, "%s", nbt_string(st->tag, "Potion", ""));
        const Nbt *ce = nbt_get(st->tag, "CustomPotionEffects");
        for (int i = 0; ce && i < ce->count; i++) {
            Nbt *x = ce->children[i];
            area_effect_cloud_add_effect(c, (int)(nbt_int(x, "Id", 0) & 0xFF), (int)nbt_int(x, "Duration", 0), (int)(int8_t)nbt_int(x, "Amplifier", 0),
                                         nbt_int(x, "Ambient", 0) != 0, nbt_has(x, "ShowParticles") ? nbt_int(x, "ShowParticles", 1) != 0 : 1);
        }
        if (nbt_has(st->tag, "CustomPotionColor")) { d->color = (int)nbt_int(st->tag, "CustomPotionColor", 0); d->color_set = 1; }
        else if (!d->effect_count) {
            PotionSpec sp[16];
            Effect all[16];
            int n = potion_type_effects(d->potion, sp, 16);
            for (int i = 0; i < n; i++) { all[i].potion = sp[i].potion; all[i].duration = sp[i].duration; all[i].amplifier = sp[i].amplifier; all[i].ambient = sp[i].ambient; all[i].particles = sp[i].particles; }
            d->color = potion_color_of(all, n);
        }
    }
    return world_add_entity(pe->world, c);
}

static int cloud_living_filter(Entity *o, void *ctx) { (void)ctx; return entity_is_living(o) && !entity_is_type(o, "armor_stand"); }

static void cloud_tick(Entity *e) {
    CloudData *d = CD(e);
    World *w = e->world;
    entity_base_update(e);
    int was_waiting = d->waiting;
    float f = d->radius;
    if (e->ticksExisted >= d->wait_time + d->duration) { entity_set_dead(e); return; }
    int waiting = e->ticksExisted < d->wait_time;
    if (was_waiting != waiting) d->waiting = waiting;
    if (waiting) return;
    if (d->radius_per_tick != 0.0f) {
        f += d->radius_per_tick;
        if (f < 0.5f) { entity_set_dead(e); return; }
        cloud_set_radius(e, f);
    }
    /* the particles are the world.isRemote branch's (cloud_client_tick); the server's copy draws none */
    if (e->ticksExisted % 5 != 0) return;
    for (int i = 0; i < d->hit_count; i++) {
        if (e->ticksExisted >= d->hit_until[i]) {
            d->hit_ids[i] = d->hit_ids[d->hit_count - 1];
            d->hit_until[i] = d->hit_until[d->hit_count - 1];
            d->hit_count--; i--;
        }
    }
    PotionSpec sp[32];
    /* EntityAreaEffectCloud.onUpdate quarters the duration of the potion TYPE's effects only; the custom
     * `effects` list is appended afterwards with addAll and keeps its durations. */
    int n = d->potion[0] ? potion_type_effects(d->potion, sp, 16) : 0;
    const int n_type = n;
    for (int i = 0; i < d->effect_count && n < 32; i++) {
        sp[n].potion = d->effects[i].potion; sp[n].duration = d->effects[i].duration; sp[n].amplifier = d->effects[i].amplifier;
        sp[n].ambient = d->effects[i].ambient; sp[n].particles = d->effects[i].particles; n++;
    }
    if (n == 0) { d->hit_count = 0; return; }
    Entity *local[64], **list;
    int c;
    list = world_entities_in_aabb_alloc(w, NULL, e->bb, cloud_living_filter, NULL, local, 64, &c);
    Entity *owner = d->owner_id ? world_entity_by_id(w, d->owner_id) : NULL;
    for (int i = 0; i < c; i++) {
        Entity *t = list[i];
        int already = 0;
        for (int k = 0; k < d->hit_count; k++) if (d->hit_ids[k] == t->id) { already = 1; break; }
        if (already || t->isDead) continue;
        double dx = t->posX - e->posX, dz = t->posZ - e->posZ;
        if (dx * dx + dz * dz > (double)(f * f)) continue;
        if (d->hit_count < MAX_CLOUD_HITS) { d->hit_ids[d->hit_count] = t->id; d->hit_until[d->hit_count] = e->ticksExisted + d->reapplication_delay; d->hit_count++; }
        for (int k = 0; k < n; k++) {
            if (potion_is_instant(sp[k].potion)) potion_apply_instant(t, sp[k].potion, sp[k].amplifier, e, owner, 0.5);
            else entity_add_potion(t, sp[k].potion, k < n_type ? sp[k].duration / 4 : sp[k].duration,
                                   sp[k].amplifier, sp[k].ambient, sp[k].particles);
        }
        if (d->radius_on_use != 0.0f) {
            f += d->radius_on_use;
            if (f < 0.5f) { entity_set_dead(e); break; }
            cloud_set_radius(e, f);
        }
        if (d->duration_on_use != 0) {
            d->duration += d->duration_on_use;
            if (d->duration <= 0) { entity_set_dead(e); break; }
        }
    }
    if (list != local) free(list);
}

static const char *PARTICLE_NAMES[49] = {
    "explode", "largeexplode", "hugeexplosion", "fireworksSpark", "bubble", "splash", "wake", "suspended", "depthsuspend", "crit",
    "magicCrit", "smoke", "largesmoke", "spell", "instantSpell", "mobSpell", "mobSpellAmbient", "witchMagic", "dripWater", "dripLava",
    "angryVillager", "happyVillager", "townaura", "note", "portal", "enchantmenttable", "flame", "lava", "footstep", "cloud", "reddust",
    "snowballpoof", "snowshovel", "slime", "heart", "barrier", "iconcrack", "blockcrack", "blockdust", "droplet", "take",
    "mobappearance", "dragonbreath", "endRod", "damageIndicator", "sweepAttack", "fallingdust", "totem", "spit"};

static void cloud_read(Entity *e, const Nbt *t) {
    CloudData *d = CD(e);
    e->ticksExisted = (int)nbt_int(t, "Age", 0);
    /* EntityAreaEffectCloud.readEntityFromNBT: getInteger / getFloat, 0 when absent (a summoned cloud with no
     * Duration and no Radius is gone at once, as in vanilla) */
    d->duration = (int)nbt_int(t, "Duration", 0);
    d->wait_time = (int)nbt_int(t, "WaitTime", 0);
    d->reapplication_delay = (int)nbt_int(t, "ReapplicationDelay", 0);
    d->duration_on_use = (int)nbt_int(t, "DurationOnUse", 0);
    d->radius_on_use = nbt_float(t, "RadiusOnUse", 0.0f);
    d->radius_per_tick = nbt_float(t, "RadiusPerTick", 0.0f);
    cloud_set_radius(e, nbt_float(t, "Radius", 0.0f));
    d->has_owner = nbt_get_uuid(t, "OwnerUUID", &d->owner_most, &d->owner_least);
    const char *pn = nbt_string(t, "Particle", NULL);
    if (pn) for (int i = 0; i < 49; i++) if (!strcmp(PARTICLE_NAMES[i], pn)) { d->particle = i; break; }
    d->particle_p1 = (int)nbt_int(t, "ParticleParam1", 0);
    d->particle_p2 = (int)nbt_int(t, "ParticleParam2", 0);
    if (nbt_has(t, "Color")) { d->color = (int)nbt_int(t, "Color", 0); d->color_set = 1; }
    snprintf(d->potion, sizeof d->potion, "%s", nbt_string(t, "Potion", ""));
    const Nbt *ef = nbt_get(t, "Effects");
    for (int i = 0; ef && i < ef->count && d->effect_count < 16; i++) {
        Nbt *x = ef->children[i];
        Effect *o = &d->effects[d->effect_count++];
        o->potion = (int)(nbt_int(x, "Id", 0) & 0xFF);
        o->amplifier = (int)(int8_t)nbt_int(x, "Amplifier", 0);
        o->duration = (int)nbt_int(x, "Duration", 0);
        o->ambient = nbt_int(x, "Ambient", 0) != 0;
        o->particles = nbt_has(x, "ShowParticles") ? nbt_int(x, "ShowParticles", 1) != 0 : 1;
    }
}
static void cloud_write(Entity *e, Nbt *t) {
    CloudData *d = CD(e);
    nbt_set_int(t, TAG_INT, "Age", e->ticksExisted);
    nbt_set_int(t, TAG_INT, "Duration", d->duration);
    nbt_set_int(t, TAG_INT, "WaitTime", d->wait_time);
    nbt_set_int(t, TAG_INT, "ReapplicationDelay", d->reapplication_delay);
    nbt_set_int(t, TAG_INT, "DurationOnUse", d->duration_on_use);
    nbt_set_double(t, TAG_FLOAT, "RadiusOnUse", d->radius_on_use);
    nbt_set_double(t, TAG_FLOAT, "RadiusPerTick", d->radius_per_tick);
    nbt_set_double(t, TAG_FLOAT, "Radius", d->radius);
    nbt_set_string(t, "Particle", PARTICLE_NAMES[d->particle >= 0 && d->particle < 49 ? d->particle : 15]);
    nbt_set_int(t, TAG_INT, "ParticleParam1", d->particle_p1);
    nbt_set_int(t, TAG_INT, "ParticleParam2", d->particle_p2);
    if (d->has_owner) nbt_set_uuid(t, "OwnerUUID", d->owner_most, d->owner_least);
    if (d->color_set) nbt_set_int(t, TAG_INT, "Color", d->color);
    if (d->potion[0] && strcmp(d->potion, "minecraft:empty")) nbt_set_string(t, "Potion", d->potion);
    if (d->effect_count) {
        Nbt *l = nbt_list("Effects", TAG_COMPOUND);
        for (int i = 0; i < d->effect_count; i++) {
            Nbt *c = nbt_new(TAG_COMPOUND, NULL);
            nbt_set_int(c, TAG_BYTE, "Id", d->effects[i].potion);
            nbt_set_int(c, TAG_BYTE, "Amplifier", d->effects[i].amplifier);
            nbt_set_int(c, TAG_INT, "Duration", d->effects[i].duration);
            nbt_set_int(c, TAG_BYTE, "Ambient", d->effects[i].ambient);
            nbt_set_int(c, TAG_BYTE, "ShowParticles", d->effects[i].particles);
            nbt_add(l, c);
        }
        nbt_add(t, l);
    }
}
static void cloud_no_move(Entity *e, double a, double b, double c) { (void)e; (void)a; (void)b; (void)c; }

/* EntityAreaEffectCloud.onUpdate with world.isRemote: from the data watcher's radius, colour, IGNORE_RADIUS (still
 * waiting) and particle, World.spawnAlwaysVisibleParticle - while waiting, two particles within 0.2 one tick in two;
 * then pi * r * r of them over the disc. SPELL_MOB is tinted with the colour (white or the colour at random while
 * waiting); any other type drifts outwards at 0.15 and rises 0.01 with the type's arguments. The copy's own Random. */
static void cloud_client_tick(Entity *e) {
    CloudData *d = CD(e);
    World *w = e->world;
    int type = d->particle | PT_FLAG_ALWAYS_VISIBLE;
    int param = d->particle == PT_ITEM_CRACK ? (d->particle_p1 & 0xFFFF) | (d->particle_p2 << 16) : d->particle_p1;
    float f = d->radius;
    if (d->waiting) {
        if (!jr_next_bool(R(e))) return;
        for (int i = 0; i < 2; i++) {
            float a = jr_next_float(R(e)) * 6.2831855f, r = mhf_sqrt(jr_next_float(R(e))) * 0.2f;
            float px = mh_cos(a) * r, pz = mh_sin(a) * r;
            if (d->particle == PT_SPELL_MOB) {
                int col = jr_next_bool(R(e)) ? 0xFFFFFF : d->color;
                world_spawn_particle(w, type, e->posX + (double)px, e->posY, e->posZ + (double)pz, (double)((float)(col >> 16 & 255) / 255.0f),
                                     (double)((float)(col >> 8 & 255) / 255.0f), (double)((float)(col & 255) / 255.0f), 0);
            } else {
                world_spawn_particle(w, type, e->posX + (double)px, e->posY, e->posZ + (double)pz, 0.0, 0.0, 0.0, param);
            }
        }
        return;
    }
    float f6 = (float)M_PI * f * f;
    for (int k = 0; (float)k < f6; k++) {
        float a = jr_next_float(R(e)) * 6.2831855f, r = mhf_sqrt(jr_next_float(R(e))) * f;
        float px = mh_cos(a) * r, pz = mh_sin(a) * r;
        if (d->particle == PT_SPELL_MOB) {
            int col = d->color;
            world_spawn_particle(w, type, e->posX + (double)px, e->posY, e->posZ + (double)pz, (double)((float)(col >> 16 & 255) / 255.0f),
                                 (double)((float)(col >> 8 & 255) / 255.0f), (double)((float)(col & 255) / 255.0f), 0);
        } else {
            double vx = (0.5 - jr_next_double(R(e))) * 0.15;
            double vz = (0.5 - jr_next_double(R(e))) * 0.15;
            world_spawn_particle(w, type, e->posX + (double)px, e->posY, e->posZ + (double)pz, vx, (double)0.01f, vz, param);
        }
    }
}

/* the data watcher entries EntityAreaEffectCloud keeps in step (RADIUS 6, COLOR 7, IGNORE_RADIUS 8, PARTICLE 9,
 * PARTICLE_PARAM_1 10, PARTICLE_PARAM_2 11): read by server_track.c, written on a client by entity_net.c */
static int cloud_get_int(const Entity *e, const char *k, int *o) {
    const CloudData *d = CD(e);
    if (!strcmp(k, "cloud.color")) { *o = d->color; return 1; }
    if (!strcmp(k, "cloud.waiting")) { *o = d->waiting; return 1; }
    if (!strcmp(k, "cloud.particle")) { *o = d->particle; return 1; }
    if (!strcmp(k, "cloud.particle_p1")) { *o = d->particle_p1; return 1; }
    if (!strcmp(k, "cloud.particle_p2")) { *o = d->particle_p2; return 1; }
    return 0;
}
static int cloud_get_float(const Entity *e, const char *k, float *o) {
    if (!strcmp(k, "cloud.radius")) { *o = CD(e)->radius; return 1; }
    return 0;
}
static int cloud_set_int(Entity *e, const char *k, int v) {
    CloudData *d = CD(e);
    if (!strcmp(k, "cloud.color")) { d->color = v; return 1; }
    if (!strcmp(k, "cloud.waiting")) { d->waiting = v != 0; return 1; }
    if (!strcmp(k, "cloud.particle")) { d->particle = v >= 0 && v <= PT_SPIT ? v : PT_SPELL_MOB; return 1; }
    if (!strcmp(k, "cloud.particle_p1")) { d->particle_p1 = v; return 1; }
    if (!strcmp(k, "cloud.particle_p2")) { d->particle_p2 = v; return 1; }
    return 0;
}
/* notifyDataManagerChange(RADIUS) -> setRadius: the size follows on the client */
static int cloud_set_float(Entity *e, const char *k, float v) {
    if (!strcmp(k, "cloud.radius")) { cloud_set_radius(e, v); return 1; }
    return 0;
}
const EntityVT CLOUD_VT = { .construct = cloud_construct, .tick = cloud_tick, .read_nbt = cloud_read, .write_nbt = cloud_write,
                            .can_be_collided_with = no_collide, .client_tick = cloud_client_tick, .get_int = cloud_get_int,
                            .get_float = cloud_get_float, .set_int = cloud_set_int, .set_float = cloud_set_float };

/* ================================================================== boats */
enum { BS_IN_WATER, BS_UNDER_WATER, BS_UNDER_FLOWING_WATER, BS_ON_LAND, BS_IN_AIR };
static const char *BOAT_TYPES[6] = {"oak", "spruce", "birch", "jungle", "acacia", "dark_oak"};
typedef struct {
    int type, time_since_hit, forward_dir; float damage_taken;
    int status, prev_status; float out_of_control; double water_level, last_yd; float glide, momentum, delta_rotation;
    float paddle[2]; int paddle_state[2];
} BoatData;
#define BOD(e) DATA(e, BoatData)

static float mc_liquid_height_percent(int meta) { if (meta >= 8) meta = 0; return (float)(meta + 1) / 9.0f; }
static int water_meta(BState s) { int id; return block_state_to_legacy(s, &id); }
static float block_liquid_height(World *w, BState s, int x, int y, int z) {
    int lvl = water_meta(s);
    if ((lvl & 7) == 0 && blk_material(world_get_state(w, x, y + 1, z)) == &MAT_WATER) return 1.0f;
    return 1.0f - mc_liquid_height_percent(lvl);
}

Entity *boat_create(World *w, double x, double y, double z, int type) {
    Entity *b = entity_create_by_name(w, "boat");
    if (!b) return NULL;
    entity_set_position(b, x, y, z);
    b->prevPosX = x; b->prevPosY = y; b->prevPosZ = z;
    BOD(b)->type = type < 0 || type > 5 ? 0 : type;
    return b;
}

static void boat_construct(Entity *e) { BOD(e)->forward_dir = 1; e->prevent_spawning = 1; }

static int boat_underwater_status(Entity *e) {
    World *w = e->world;
    AABB bb = e->bb;
    double d = bb.maxY + 0.001;
    int flag = 0;
    for (int i = floor_i(bb.minX); i < (int)ceil(bb.maxX); i++)
        for (int j = floor_i(bb.maxY); j < (int)ceil(d); j++)
            for (int k = floor_i(bb.minZ); k < (int)ceil(bb.maxZ); k++) {
                BState s = world_get_state(w, i, j, k);
                if (blk_material(s) != &MAT_WATER || !(d < (double)(block_liquid_height(w, s, i, j, k) + (float)j))) continue;
                if (water_meta(s) == 0) flag = 1;
                else return BS_UNDER_FLOWING_WATER;
            }
    return flag ? BS_UNDER_WATER : -1;
}
static int boat_check_in_water(Entity *e) {
    World *w = e->world;
    AABB bb = e->bb;
    int flag = 0;
    BoatData *d = BOD(e);
    d->water_level = -1.7976931348623157E308;
    for (int i = floor_i(bb.minX); i < (int)ceil(bb.maxX); i++)
        for (int j = floor_i(bb.minY); j < (int)ceil(bb.minY + 0.001); j++)
            for (int k = floor_i(bb.minZ); k < (int)ceil(bb.maxZ); k++) {
                BState s = world_get_state(w, i, j, k);
                if (blk_material(s) != &MAT_WATER) continue;
                float f = block_liquid_height(w, s, i, j, k) + (float)j;
                if ((double)f > d->water_level) d->water_level = f;
                flag |= bb.minY < (double)f;
            }
    return flag;
}
static float boat_glide(Entity *e) {
    World *w = e->world;
    AABB bb = e->bb;
    AABB b2 = aabb(bb.minX, bb.minY - 0.001, bb.minZ, bb.maxX, bb.minY, bb.maxZ);
    int x0 = floor_i(b2.minX) - 1, x1 = (int)ceil(b2.maxX) + 1, y0 = floor_i(b2.minY) - 1, y1 = (int)ceil(b2.maxY) + 1;
    int z0 = floor_i(b2.minZ) - 1, z1 = (int)ceil(b2.maxZ) + 1;
    float f = 0.0f;
    int n = 0;
    for (int i = x0; i < x1; i++)
        for (int j = z0; j < z1; j++) {
            int edge = (i == x0 || i == x1 - 1 ? 1 : 0) + (j == z0 || j == z1 - 1 ? 1 : 0);
            if (edge == 2) continue;
            for (int k = y0; k < y1; k++) {
                if (edge > 0 && (k == y0 || k == y1 - 1)) continue;
                BState s = world_get_state(w, i, k, j);
                const Block *b = bs_block(s);
                BoxList l = {0};
                b->cls->add_collision_boxes(b, s, w, i, k, j, b2, &l);
                if (l.count) { f += b->slipperiness; n++; }
                free(l.boxes);
            }
        }
    return n ? f / (float)n : 0.0f / 0.0f;
}
static float boat_water_level_above(Entity *e) {
    World *w = e->world;
    AABB bb = e->bb;
    int x0 = floor_i(bb.minX), x1 = (int)ceil(bb.maxX), y0 = floor_i(bb.maxY), y1 = (int)ceil(bb.maxY - BOD(e)->last_yd);
    int z0 = floor_i(bb.minZ), z1 = (int)ceil(bb.maxZ);
    for (int i = y0; i < y1; i++) {
        float f = 0.0f;
        int full = 0;
        for (int j = x0; j < x1 && !full; j++)
            for (int k = z0; k < z1; k++) {
                BState s = world_get_state(w, j, i, k);
                if (blk_material(s) == &MAT_WATER) { float h = block_liquid_height(w, s, j, i, k); if (h > f) f = h; }
                if (f >= 1.0f) { full = 1; break; }
            }
        if (full) continue;
        if (f < 1.0f) return (float)i + f;
    }
    return (float)(y1 + 1);
}
static int boat_get_status(Entity *e) {
    int s = boat_underwater_status(e);
    if (s >= 0) { BOD(e)->water_level = e->bb.maxY; return s; }
    if (boat_check_in_water(e)) return BS_IN_WATER;
    float f = boat_glide(e);
    if (f > 0.0f) { BOD(e)->glide = f; return BS_ON_LAND; }
    return BS_IN_AIR;
}

static void boat_update_motion(Entity *e) {
    BoatData *d = BOD(e);
    double d2 = e->no_gravity ? 0.0 : (double)-0.04f, d3 = 0.0;
    d->momentum = 0.05f;
    if (d->prev_status == BS_IN_AIR && d->status != BS_IN_AIR && d->status != BS_ON_LAND) {
        d->water_level = e->bb.minY + (double)e->height;
        entity_set_position(e, e->posX, (double)(boat_water_level_above(e) - e->height) + 0.101, e->posZ);
        e->motionY = 0.0;
        d->last_yd = 0.0;
        d->status = BS_IN_WATER;
        return;
    }
    if (d->status == BS_IN_WATER) { d3 = (d->water_level - e->bb.minY) / (double)e->height; d->momentum = 0.9f; }
    else if (d->status == BS_UNDER_FLOWING_WATER) { d2 = -7.0E-4; d->momentum = 0.9f; }
    else if (d->status == BS_UNDER_WATER) { d3 = (double)0.01f; d->momentum = 0.45f; }
    else if (d->status == BS_IN_AIR) d->momentum = 0.9f;
    else if (d->status == BS_ON_LAND) {
        d->momentum = d->glide;
        Entity *c = e->passenger_count ? e->passengers[0] : NULL;
        if (c && c->kind == ENT_PLAYER) d->glide /= 2.0f;
    }
    e->motionX *= (double)d->momentum;
    e->motionZ *= (double)d->momentum;
    d->delta_rotation *= d->momentum;
    e->motionY += d2;
    if (d3 > 0.0) {
        e->motionY += d3 * 0.06153846016296973;
        e->motionY *= 0.75;
    }
}

static void boat_control(Entity *e) {
    BoatData *d = BOD(e);
    Entity *c = e->passenger_count ? e->passengers[0] : NULL;
    if (!c || c->kind != ENT_PLAYER || !c->player) { d->paddle_state[0] = d->paddle_state[1] = 0; return; }
    MovementInput *in = &c->player->input;
    int left = in->left_down, right = in->right_down, fwd = in->forward_down, back = in->back_down;
    float f = 0.0f;
    if (left) d->delta_rotation += -1.0f;
    if (right) d->delta_rotation += 1.0f;
    if (right != left && !fwd && !back) f += 0.005f;
    e->rotationYaw += d->delta_rotation;
    if (fwd) f += 0.04f;
    if (back) f -= 0.005f;
    e->motionX += (double)(mh_sin(-e->rotationYaw * RAD) * f);
    e->motionZ += (double)(mh_cos(e->rotationYaw * RAD) * f);
    d->paddle_state[0] = (right && !left) || fwd;
    d->paddle_state[1] = (left && !right) || fwd;
}

static void boat_break_on_fall(Entity *e) {
    if (!gamerule_bool(e->world, "doEntityDrops", 1)) return;
    for (int i = 0; i < 3; i++) entity_drop_item(e, stack_make(5, 1, BOD(e)->type), 0.0f);
    for (int i = 0; i < 2; i++) entity_drop_item(e, stack_make(280, 1, 0), 0.0f);
}

/* getTeamCollisionPredicate(boat) (commands agent: scoreboard team collisionRule) */
static int boat_team_filter(Entity *o, void *ctx) { return entity_can_be_pushed(o) && sb_collision_ok((Entity *)ctx, o); }

static void boat_tick(Entity *e) {
    BoatData *d = BOD(e);
    World *w = e->world;
    d->prev_status = d->status;
    d->status = boat_get_status(e);
    d->out_of_control = (d->status == BS_UNDER_WATER || d->status == BS_UNDER_FLOWING_WATER) ? d->out_of_control + 1.0f : 0.0f;
    if (!w->is_remote && d->out_of_control >= 60.0f) entity_remove_passengers(e);
    if (d->time_since_hit > 0) d->time_since_hit--;
    if (d->damage_taken > 0.0f) d->damage_taken -= 1.0f;
    e->prevPosX = e->posX; e->prevPosY = e->posY; e->prevPosZ = e->posZ;
    entity_base_update(e);
    if (e->isDead) return;
    /* Entity.canPassengerSteer: a boat with a player in it is driven by that player's own client, which sends
     * CPacketVehicleMove and CPacketSteerBoat; the server only zeroes the motion and applies what arrives.  A
     * boat with nobody (or a mob) in it is the server's to move.  entity_net.c calls this tick only for the boat
     * the local player steers, so a remote world here always means "this client is the driver". */
    Entity *driver = e->passenger_count ? e->passengers[0] : NULL;
    int steer = (driver && driver->kind == ENT_PLAYER) ? w->is_remote : !w->is_remote;
    double motion_y_before = e->motionY;
    int was_on_ground = e->onGround;
    if (!steer) {
        e->motionX = e->motionY = e->motionZ = 0.0;
    } else {
        if (!driver || driver->kind != ENT_PLAYER) d->paddle_state[0] = d->paddle_state[1] = 0;
        boat_update_motion(e);
        if (w->is_remote) boat_control(e);
        motion_y_before = e->motionY;
        entity_move(e, 0, e->motionX, e->motionY, e->motionZ);
    }
    d->last_yd = motion_y_before;
    /* updateFallState: a mod's boat that has its own (IndustrialCraft's carbon boat never breaks on a fall) */
    float mod_fall;
    if (e->type && (e->type->flags & ETF_SCRIPTED) && g_mods_entity_fall_hook &&
        g_mods_entity_fall_hook(e, motion_y_before, e->onGround, &mod_fall))
        e->fallDistance = mod_fall;
    else if (!e->riding) {
        if (e->onGround) {
            if (e->fallDistance > 3.0f && d->status == BS_ON_LAND && !was_on_ground && !w->is_remote) {
                entity_set_dead(e);
                boat_break_on_fall(e);
            }
            e->fallDistance = 0.0f;
        } else if (blk_material(world_get_state(w, floor_i(e->posX), floor_i(e->posY) - 1, floor_i(e->posZ))) != &MAT_WATER && e->motionY < 0.0) {
            e->fallDistance = (float)((double)e->fallDistance - e->motionY);
        }
    }
    if (e->isDead) return;
    for (int i = 0; i <= 1; i++) {
        if (d->paddle_state[i]) {
            if ((double)fmod(d->paddle[i], (float)M_PI * 2.0f) <= 0.7853981852531433 &&
                fmod((double)d->paddle[i] + (double)0.3926991f, 6.2831854820251465) >= 0.7853981852531433) {
                const char *snd = d->status == BS_ON_LAND ? "entity.boat.paddle_land" : d->status == BS_IN_AIR ? NULL : "entity.boat.paddle_water";
                if (snd) entity_play_sound(e, snd, 1.0f, 0.8f + 0.4f * jr_next_float(R(e)));
            }
            d->paddle[i] = (float)((double)d->paddle[i] + (double)0.3926991f);
        } else {
            d->paddle[i] = 0.0f;
        }
    }
    entity_do_block_collisions(e);
    Entity *local[32], **list;
    int n;
    list = world_entities_in_aabb_alloc(w, e, aabb_grow(e->bb, 0.2f, -0.01f, 0.2f), boat_team_filter, e, local, 32, &n);
    Entity *ctrl = e->passenger_count ? e->passengers[0] : NULL;
    int can_pick = !(ctrl && ctrl->kind == ENT_PLAYER);
    for (int i = 0; i < n; i++) {
        Entity *o = list[i];
        if (entity_is_passenger_of(o, e)) continue;
        if (can_pick && e->passenger_count < 2 && !o->riding && o->width < e->width && entity_is_living(o) && o->kind != ENT_PLAYER &&
            !(o->type && (o->type->flags & ETF_WATER))) {
            entity_start_riding(o, e, 0);
            continue;
        }
        entity_apply_entity_collision(o, e);
    }
    if (list != local) free(list);
}

static int boat_attack_from(Entity *e, const DamageSource *s, float amount) {
    BoatData *d = BOD(e);
    if (entity_invulnerable_to(e, s)) return 0;
    if (e->isDead) return 1;
    if (s->source && entity_is_passenger_of(s->source, e)) return 0;
    d->forward_dir = -d->forward_dir;
    d->time_since_hit = 10;
    d->damage_taken += amount * 10.0f;
    e->velocity_changed = 1;
    int creative = s->source && s->source->kind == ENT_PLAYER && s->source->player && s->source->player->is_creative;
    if (creative || d->damage_taken > 40.0f) {
        if (!creative && gamerule_bool(e->world, "doEntityDrops", 1)) {
            static const int items[6] = {333, 444, 445, 446, 447, 448};
            entity_drop_item(e, stack_make(items[d->type], 1, 0), 0.0f);
        }
        entity_set_dead(e);
    }
    return 1;
}
static int boat_interact(Entity *e, Entity *player, int hand) {
    (void)hand;
    if (entity_is_sneaking(player)) return 0;
    if (BOD(e)->out_of_control < 60.0f) entity_start_riding(player, e, 0);
    return 1;
}
static int boat_solid_box(Entity *e, AABB *out) { *out = e->bb; return 1; }
static int boat_box_vs(Entity *e, Entity *other, AABB *out) { (void)e; if (!entity_can_be_pushed(other)) return 0; *out = other->bb; return 1; }
static int boat_pushable(const Entity *e) { (void)e; return 1; }
static double boat_mounted(Entity *e) { (void)e; return -0.1; }
static int boat_can_fit(Entity *e, Entity *p) { (void)p; return e->passenger_count < 2; }
/* EntityBoat.applyYawToEntity: the passenger's body follows the boat and its yaw stays within 105 degrees of it */
static void boat_apply_yaw(Entity *e, Entity *p) {
    entity_set_render_yaw_offset(p, e->rotationYaw);   /* silverfish / endermite turn too */
    float g = wrapf(p->rotationYaw - e->rotationYaw);
    float g2 = clampf(g, -105.0f, 105.0f);
    p->prevRotationYaw += g2 - g;
    p->rotationYaw += g2 - g;
    p->rotationYawHead = p->rotationYaw;
}

/* Entity.turn's ridingEntity.applyOrientationToEntity(this): only EntityBoat overrides it (applyYawToEntity) */
void entity_apply_orientation(Entity *vehicle, Entity *passenger) {
    if (vehicle && passenger && vehicle->kind == ENT_VEHICLE && entity_is_type(vehicle, "boat")) boat_apply_yaw(vehicle, passenger);
}

static void boat_update_passenger(Entity *e, Entity *p) {
    BoatData *d = BOD(e);
    int idx = 0;
    for (int i = 0; i < e->passenger_count; i++) if (e->passengers[i] == p) idx = i;
    float f = 0.0f;
    double yoff = p->kind == ENT_PLAYER ? -0.35 : (p->type && entity_vt(p)->y_offset ? entity_vt(p)->y_offset(p) : 0.0);
    float f1 = (float)((e->isDead ? (double)0.01f : boat_mounted(e)) + yoff);
    if (e->passenger_count > 1) {
        f = idx == 0 ? 0.2f : -0.6f;
        if (p->type && (p->type->flags & ETF_ANIMAL)) f = (float)((double)f + 0.2);
    }
    float ang = -e->rotationYaw * RAD - 1.5707964f;
    double vx = (double)f * cos(ang), vz = (double)f * sin(ang);
    entity_set_position(p, e->posX + vx, e->posY + (double)f1, e->posZ + vz);
    p->rotationYaw += d->delta_rotation;
    p->rotationYawHead += d->delta_rotation;
    boat_apply_yaw(e, p);
    if (p->type && (p->type->flags & ETF_ANIMAL) && e->passenger_count > 1) {
        int j = p->id % 2 == 0 ? 90 : 270;
        entity_set_render_yaw_offset(p, p->renderYawOffset + (float)j);
        p->rotationYawHead += (float)j;
    }
}
static void boat_read(Entity *e, const Nbt *t) {
    const Nbt *ty = nbt_get(t, "Type");
    if (ty && ty->type == TAG_STRING)
        for (int i = 0; i < 6; i++) if (!strcmp(ty->str, BOAT_TYPES[i])) BOD(e)->type = i;
}
static void boat_write(Entity *e, Nbt *t) { nbt_set_string(t, "Type", BOAT_TYPES[BOD(e)->type]); }
static int boat_get_int(const Entity *e, const char *k, int *o) {
    BoatData *d = BOD(e);
    if (!strcmp(k, "boat.type")) { *o = d->type; return 1; }
    if (!strcmp(k, "boat.paddle_left_moving")) { *o = d->paddle_state[0]; return 1; }
    if (!strcmp(k, "boat.paddle_right_moving")) { *o = d->paddle_state[1]; return 1; }
    if (!strcmp(k, "boat.time_since_hit")) { *o = d->time_since_hit; return 1; }
    if (!strcmp(k, "boat.forward_direction")) { *o = d->forward_dir; return 1; }
    if (!strcmp(k, "boat.status")) { *o = d->status; return 1; }   /* EntityBoat.Status: 0 in water .. 3 on land, 4 in air */
    return 0;
}
static int boat_get_float(const Entity *e, const char *k, float *o) {
    BoatData *d = BOD(e);
    if (!strcmp(k, "boat.paddle_left")) { *o = d->paddle[0]; return 1; }
    if (!strcmp(k, "boat.paddle_right")) { *o = d->paddle[1]; return 1; }
    if (!strcmp(k, "boat.damage")) { *o = d->damage_taken; return 1; }
    if (!strcmp(k, "boat.rocking")) { *o = 0.0f; return 1; }
    return 0;
}
static Entity *first_passenger(Entity *e) { return e->passenger_count ? e->passengers[0] : NULL; }

static int boat_set_int(Entity *e, const char *k, int v) {
    BoatData *d = BOD(e);
    if (!strcmp(k, "boat.type")) { d->type = v < 0 || v > 5 ? 0 : v; return 1; }
    if (!strcmp(k, "boat.paddle_left_moving")) { d->paddle_state[0] = v != 0; return 1; }
    if (!strcmp(k, "boat.paddle_right_moving")) { d->paddle_state[1] = v != 0; return 1; }
    if (!strcmp(k, "boat.time_since_hit")) { d->time_since_hit = v; return 1; }
    if (!strcmp(k, "boat.forward_direction")) { d->forward_dir = v; return 1; }
    return 0;
}
static int boat_set_float(Entity *e, const char *k, float v) {
    BoatData *d = BOD(e);
    if (!strcmp(k, "boat.paddle_left")) { d->paddle[0] = v; return 1; }
    if (!strcmp(k, "boat.paddle_right")) { d->paddle[1] = v; return 1; }
    if (!strcmp(k, "boat.damage")) { d->damage_taken = v; return 1; }
    return 0;
}
const EntityVT BOAT_VT = {
    .construct = boat_construct, .tick = boat_tick, .attack_from = boat_attack_from, .process_interact = boat_interact,
    .solid_box = boat_solid_box, .collision_box_vs = boat_box_vs, .can_be_collided_with = yes_collide, .can_be_pushed = boat_pushable,
    .mounted_y_offset = boat_mounted, .can_fit_passenger = boat_can_fit, .update_passenger = boat_update_passenger,
    .controlling_passenger = first_passenger, .read_nbt = boat_read, .write_nbt = boat_write, .get_int = boat_get_int,
    .get_float = boat_get_float, .set_int = boat_set_int, .set_float = boat_set_float,
};

/* ================================================================== minecarts */
enum { MC_RIDEABLE, MC_CHEST, MC_FURNACE, MC_TNT, MC_SPAWNER, MC_HOPPER, MC_COMMAND };
typedef struct {
    int mtype, rolling_amp, rolling_dir, in_reverse; float damage;
    int custom_display; BState display; int display_offset;
    ItemStack items[27];
    char loot_table[128]; int64_t loot_seed;   /* EntityMinecartContainer.lootTable / lootTableSeed (pending loot) */
    int fuel; double push_x, push_z;           /* furnace */
    int powered;                               /* furnace: POWERED as a client's copy has it - the server's value until
                                                * its own onUpdate writes setMinecartPowered(fuel > 0) over it */
    int tnt_fuse;                              /* tnt, -1 unlit */
    int transfer_cooldown, hopper_enabled;     /* hopper */
    MobSpawnerLogic spawner; int spawner_ready;  /* spawner */
    Nbt *command_nbt;                          /* commandblock: Command / LastOutput / SuccessCount, kept verbatim */
    int activator_cooldown;                    /* commandblock: EntityMinecartCommandBlock.activatorRailCooldown */
    int snd_started, snd_ridden;               /* audit: MovingSoundMinecart played / the local player riding */
} CartData;
#define CAD(e) DATA(e, CartData)

static const int RAIL_MATRIX[10][2][3] = {
    {{0, 0, -1}, {0, 0, 1}}, {{-1, 0, 0}, {1, 0, 0}}, {{-1, -1, 0}, {1, 0, 0}}, {{-1, 0, 0}, {1, -1, 0}}, {{0, 0, -1}, {0, -1, 1}},
    {{0, -1, -1}, {0, 0, 1}}, {{0, 0, 1}, {1, 0, 0}}, {{0, 0, 1}, {-1, 0, 0}}, {{0, 0, -1}, {-1, 0, 0}}, {{0, 0, -1}, {1, 0, 0}}};

static int is_rail(BState s) { int id = BS_ID(s); return id == ID_RAIL || id == 27 || id == 28 || id == 157; }
static int rail_shape(BState s) {
    int id;
    int meta = block_state_to_legacy(s, &id);
    return id == ID_RAIL ? (meta > 9 ? 0 : meta) : (meta & 7) > 5 ? 0 : (meta & 7);
}
static int rail_powered(BState s) { int id; return (block_state_to_legacy(s, &id) & 8) != 0; }

static int cart_type_of(const Entity *e) {
    const char *n = entity_type_name(e);
    if (strstr(n, "chest_minecart")) return MC_CHEST;
    if (strstr(n, "furnace_minecart")) return MC_FURNACE;
    if (strstr(n, "tnt_minecart")) return MC_TNT;
    if (strstr(n, "spawner_minecart")) return MC_SPAWNER;
    if (strstr(n, "hopper_minecart")) return MC_HOPPER;
    if (strstr(n, "commandblock_minecart")) return MC_COMMAND;
    return MC_RIDEABLE;
}

static void cart_construct(Entity *e) {
    CartData *d = CAD(e);
    d->mtype = cart_type_of(e);
    d->rolling_dir = 1;
    d->tnt_fuse = -1;
    d->hopper_enabled = 1;
    d->transfer_cooldown = -1;
    d->display_offset = d->mtype == MC_TNT || d->mtype == MC_SPAWNER || d->mtype == MC_COMMAND || d->mtype == MC_CHEST ? 8 : d->mtype == MC_HOPPER ? 1 : 6;
    e->prevent_spawning = 1;
    if (d->mtype == MC_SPAWNER) { mob_spawner_init(&d->spawner); d->spawner.owner = e; d->spawner_ready = 1; }
}
static void cart_free(Entity *e) {
    CartData *d = CAD(e);
    for (int i = 0; i < 27; i++) stack_free(&d->items[i]);
    if (d->spawner_ready) mob_spawner_free(&d->spawner);
    nbt_free(d->command_nbt);
}

/* ---- the client's MovingSounds (net.minecraft.client.audio). An ITickableSound is a client-side ISound: it belongs
 * to the world the renderer is showing and to the thread that owns the sound engine. Each holds its entities the
 * way vanilla's hold the objects: by entity id in that WorldClient, and an entity that has left it reads as isDead
 * (WorldClient.removeEntityFromWorld sets it dead). Minecraft.loadWorld stops every sound before the world goes. */

static Entity *moving_sound_entity(World *w, int id) {
    return w && w == g_game.world && id ? world_entity_by_id(w, id) : NULL;
}

/* PositionedSound(event, category): volume 1, pitch 1, at (0, 0, 0), LINEAR - until the first update() */
static void moving_sound_play(const char *event, int category, int attenuate, float volume, SoundTickFn tick,
                              const void *ctx, size_t n) {
    SoundTickState st = {0.0f, 0.0f, 0.0f, volume, 1.0f};
    sound_play_tickable(event, category, attenuate, &st, tick, ctx, n);
}

typedef struct { World *w; int cart; float distance; } CartSnd;

/* MovingSoundMinecart.update */
static int cart_sound_update(void *ctx, SoundTickState *st) {
    CartSnd *s = ctx;
    Entity *e = moving_sound_entity(s->w, s->cart);
    if (!e || e->isDead) return 1;
    st->x = (float)e->posX;
    st->y = (float)e->posY;
    st->z = (float)e->posZ;
    float f = mhf_sqrt(e->motionX * e->motionX + e->motionZ * e->motionZ);
    if ((double)f >= 0.01) {
        s->distance = clampf(s->distance + 0.0025f, 0.0f, 1.0f);
        st->volume = 0.0f + clampf(f, 0.0f, 0.5f) * 0.7f;
    } else {
        s->distance = 0.0f;
        st->volume = 0.0f;
    }
    return 0;
}

void moving_sound_minecart(Entity *cart) {
    CartSnd s = {cart->world, cart->id, 0.0f};
    moving_sound_play("entity.minecart.riding", SC_NEUTRAL, 1, 1.0f, cart_sound_update, &s, sizeof s);
}

typedef struct { World *w; int player, cart; } CartRidingSnd;

/* MovingSoundMinecartRiding.update: the position is never set, so the source stays at (0, 0, 0) with no attenuation */
static int cart_riding_sound_update(void *ctx, SoundTickState *st) {
    CartRidingSnd *s = ctx;
    Entity *cart = moving_sound_entity(s->w, s->cart), *p = moving_sound_entity(s->w, s->player);
    if (!cart || cart->isDead || !p || !p->riding || p->riding != cart) return 1;
    float f = mhf_sqrt(cart->motionX * cart->motionX + cart->motionZ * cart->motionZ);
    st->volume = (double)f >= 0.01 ? 0.0f + clampf(f, 0.0f, 1.0f) * 0.75f : 0.0f;
    return 0;
}

void moving_sound_minecart_riding(Entity *player, Entity *cart) {
    CartRidingSnd s = {cart->world, player->id, cart->id};
    moving_sound_play("entity.minecart.inside", SC_NEUTRAL, 0, 1.0f, cart_riding_sound_update, &s, sizeof s);
}

typedef struct { World *w; int player, time; } ElytraSnd;

/* ElytraSound.update */
static int elytra_sound_update(void *ctx, SoundTickState *st) {
    ElytraSnd *s = ctx;
    Entity *p = moving_sound_entity(s->w, s->player);
    ++s->time;
    if (!p || p->isDead || !p->lv || (s->time > 20 && !p->lv->fall_flying)) return 1;
    st->x = (float)p->posX;
    st->y = (float)p->posY;
    st->z = (float)p->posZ;
    float f = mhf_sqrt(p->motionX * p->motionX + p->motionZ * p->motionZ + p->motionY * p->motionY);
    float f2 = f / 2.0f;
    st->volume = (double)f >= 0.01 ? clampf(f2 * f2, 0.0f, 1.0f) : 0.0f;
    if (s->time < 20) st->volume = 0.0f;
    else if (s->time < 40) st->volume = (float)((double)st->volume * ((double)(s->time - 20) / 20.0));
    st->pitch = st->volume > 0.8f ? 1.0f + (st->volume - 0.8f) : 1.0f;
    return 0;
}

/* new ElytraSound(player): volume 0.1 */
void moving_sound_elytra(Entity *player) {
    ElytraSnd s = {player->world, player->id, 0};
    moving_sound_play("item.elytra.flying", SC_PLAYERS, 1, 0.1f, elytra_sound_update, &s, sizeof s);
}

typedef struct { World *w; int guardian; } GuardianSnd;

int guardian_has_targeted_entity(const Entity *e);
float guardian_attack_animation_scale(const Entity *e, float partial);

/* GuardianSound.update */
static int guardian_sound_update(void *ctx, SoundTickState *st) {
    GuardianSnd *s = ctx;
    Entity *g = moving_sound_entity(s->w, s->guardian);
    if (!g || g->isDead || !guardian_has_targeted_entity(g)) return 1;
    st->x = (float)g->posX;
    st->y = (float)g->posY;
    st->z = (float)g->posZ;
    float f = guardian_attack_animation_scale(g, 0.0f);
    st->volume = 0.0f + 1.0f * f * f;
    st->pitch = 0.7f + 0.5f * f;
    return 0;
}

void moving_sound_guardian(Entity *guardian) {
    GuardianSnd s = {guardian->world, guardian->id};
    moving_sound_play("entity.guardian.attack", SC_HOSTILE, 0, 1.0f, guardian_sound_update, &s, sizeof s);
}

/* EntityMinecartContainer.addLoot(player): the pending loot table is rolled the first time the inventory is touched,
 * seeded with lootTableSeed (0 = new Random()), and cleared so it happens once. Every IInventory method calls
 * addLoot(null); only EntityMinecartChest.createContainer passes the player, for LootContext.Builder.withLuck. */
static void minecart_add_loot(Entity *e, Entity *player) {
    if (!e || !e->data || e->kind != ENT_VEHICLE || !strstr(entity_type_name(e), "minecart")) return;
    CartData *d = CAD(e);
    if (!d->loot_table[0] || (e->world && e->world->is_remote)) return;
    int size = d->mtype == MC_CHEST ? 27 : d->mtype == MC_HOPPER ? 5 : 0;
    char table[128];
    snprintf(table, sizeof table, "%s", d->loot_table);
    d->loot_table[0] = 0;                        /* this.lootTable = null, before fillInventory */
    if (!size) { d->loot_seed = 0; return; }
    JRandom r;
    jr_seed(&r, d->loot_seed != 0 ? d->loot_seed : e->world ? jr_next_long(&e->world->rand) : (int64_t)rand() << 16 ^ rand());
    d->loot_seed = 0;
    float luck = player ? (float)entity_attribute(player, ATTR_LUCK) : 0.0f;
    loot_fill_slots(table, &r, luck, d->items, size);
}

/* ILootContainer.getLootTable() != null: EntityPlayerMP.displayGUIChest refuses a spectator while loot is pending */
int minecart_loot_pending(Entity *e) {
    if (!e || !e->data || e->kind != ENT_VEHICLE || !strstr(entity_type_name(e), "minecart")) return 0;
    return CAD(e)->loot_table[0] != 0;
}

ItemStack *minecart_inventory(Entity *e, int *count) {
    if (!e || !e->data || e->kind != ENT_VEHICLE || !strstr(entity_type_name(e), "minecart")) { *count = 0; return NULL; }
    CartData *d = CAD(e);
    *count = d->mtype == MC_CHEST ? 27 : d->mtype == MC_HOPPER ? 5 : 0;
    if (*count) minecart_add_loot(e, NULL);   /* getStackInSlot / decrStackSize / ... all addLoot(null) first */
    return *count ? d->items : NULL;
}

/* EntityMinecart.getMaximumSpeed 0.4; EntityMinecartFurnace 0.2 (audit: the furnace cart used 0.4) */
static double cart_max_speed(Entity *e) { return CAD(e)->mtype == MC_FURNACE ? 0.2 : 0.4; }

static int cart_get_pos(Entity *e, double x, double y, double z, Vec3d *out) {
    World *w = e->world;
    int i = floor_i(x), j = floor_i(y), k = floor_i(z);
    if (is_rail(world_get_state(w, i, j - 1, k))) j--;
    BState s = world_get_state(w, i, j, k);
    if (!is_rail(s)) return 0;
    const int (*m)[2][3] = &RAIL_MATRIX[rail_shape(s)];
    double d5 = i + 0.5 + (*m)[0][0] * 0.5, d6 = j + 0.0625 + (*m)[0][1] * 0.5, d7 = k + 0.5 + (*m)[0][2] * 0.5;
    double d8 = i + 0.5 + (*m)[1][0] * 0.5, d9 = j + 0.0625 + (*m)[1][1] * 0.5, d10 = k + 0.5 + (*m)[1][2] * 0.5;
    double d11 = d8 - d5, d12 = (d9 - d6) * 2.0, d13 = d10 - d7, d4;
    if (d11 == 0.0) d4 = z - (double)k;
    else if (d13 == 0.0) d4 = x - (double)i;
    else d4 = ((x - d5) * d11 + (z - d7) * d13) * 2.0;
    x = d5 + d11 * d4; y = d6 + d12 * d4; z = d7 + d13 * d4;
    if (d12 < 0.0) y += 1.0;
    if (d12 > 0.0) y += 0.5;
    *out = v3d(x, y, z);
    return 1;
}

static void cart_apply_drag(Entity *e) {
    CartData *d = CAD(e);
    if (d->mtype == MC_CHEST || d->mtype == MC_HOPPER) {
        /* EntityMinecartContainer.applyDrag: 0.98 plus 0.001 per free comparator level, and it does NOT call
         * super.applyDrag (so a container cart never gets the 0.96 / 0.997 factor). While the loot table is still
         * pending the inventory is left alone - that is what keeps movement from rolling the loot. */
        float f = 0.98f;
        if (!d->loot_table[0]) {
            int count = d->mtype == MC_CHEST ? 27 : 5, n = 0;
            float fill = 0.0f;
            for (int i = 0; i < count; i++) {
                if (stack_empty(&d->items[i])) continue;
                int lim = stack_max_size(&d->items[i]);
                fill += (float)d->items[i].count / (float)(lim < 64 ? lim : 64);
                n++;
            }
            int redstone = floor_i((double)(fill / (float)count * 14.0f)) + (n > 0 ? 1 : 0);
            f += (float)(15 - redstone) * 0.001f;
        }
        e->motionX *= (double)f;
        e->motionY *= 0.0;
        e->motionZ *= (double)f;
        return;
    }
    if (d->mtype == MC_FURNACE) {
        double d0 = d->push_x * d->push_x + d->push_z * d->push_z;
        if (d0 > 1.0E-4) {
            d0 = (double)(float)sqrt(d0);   /* MathHelper.sqrt */
            d->push_x /= d0; d->push_z /= d0;
            e->motionX *= 0.800000011920929; e->motionY *= 0.0; e->motionZ *= 0.800000011920929;
            e->motionX += d->push_x * 1.0; e->motionZ += d->push_z * 1.0;
        } else {
            e->motionX *= 0.9800000190734863; e->motionY *= 0.0; e->motionZ *= 0.9800000190734863;
        }
    }
    if (e->passenger_count) { e->motionX *= (double)0.997f; e->motionY *= 0.0; e->motionZ *= (double)0.997f; }
    else { e->motionX *= (double)0.96f; e->motionY *= 0.0; e->motionZ *= (double)0.96f; }
}

static void cart_move_along_track(Entity *e, int bx, int by, int bz, BState s) {
    World *w = e->world;
    CartData *cd = CAD(e);
    e->fallDistance = 0.0f;
    Vec3d before;
    int has_before = cart_get_pos(e, e->posX, e->posY, e->posZ, &before);
    e->posY = (double)by;
    int powered = 0, brake = 0;
    if (BS_ID(s) == 27) { powered = rail_powered(s); brake = !powered; }
    int shape = rail_shape(s);
    switch (shape) {
    case 2: e->motionX -= 0.0078125; e->posY += 1.0; break;
    case 3: e->motionX += 0.0078125; e->posY += 1.0; break;
    case 4: e->motionZ += 0.0078125; e->posY += 1.0; break;
    case 5: e->motionZ -= 0.0078125; e->posY += 1.0; break;
    }
    const int (*m)[2][3] = &RAIL_MATRIX[shape];
    double d10 = (*m)[1][0] - (*m)[0][0], d11 = (*m)[1][2] - (*m)[0][2];
    double d12 = sqrt(d10 * d10 + d11 * d11);
    if (e->motionX * d10 + e->motionZ * d11 < 0.0) { d10 = -d10; d11 = -d11; }
    double d8 = sqrt(e->motionX * e->motionX + e->motionZ * e->motionZ);
    if (d8 > 2.0) d8 = 2.0;
    e->motionX = d8 * d10 / d12;
    e->motionZ = d8 * d11 / d12;
    Entity *rider = e->passenger_count ? e->passengers[0] : NULL;
    if (rider && entity_is_living(rider) && rider->moveForward > 0.0f) {
        double sx = -sin((double)(rider->rotationYaw * RAD)), cz = cos((double)(rider->rotationYaw * RAD));
        if (e->motionX * e->motionX + e->motionZ * e->motionZ < 0.01) { e->motionX += sx * 0.1; e->motionZ += cz * 0.1; brake = 0; }
    }
    if (brake) {
        double v = sqrt(e->motionX * e->motionX + e->motionZ * e->motionZ);
        if (v < 0.03) { e->motionX *= 0.0; e->motionY *= 0.0; e->motionZ *= 0.0; }
        else { e->motionX *= 0.5; e->motionY *= 0.0; e->motionZ *= 0.5; }
    }
    double d7 = bx + 0.5 + (*m)[0][0] * 0.5, d6 = bz + 0.5 + (*m)[0][2] * 0.5;
    double d5 = bx + 0.5 + (*m)[1][0] * 0.5, d4 = bz + 0.5 + (*m)[1][2] * 0.5;
    d10 = d5 - d7; d11 = d4 - d6;
    double d3;
    if (d10 == 0.0) { e->posX = bx + 0.5; d3 = e->posZ - (double)bz; }
    else if (d11 == 0.0) { e->posZ = bz + 0.5; d3 = e->posX - (double)bx; }
    else d3 = ((e->posX - d7) * d10 + (e->posZ - d6) * d11) * 2.0;
    e->posX = d7 + d10 * d3;
    e->posZ = d6 + d11 * d3;
    entity_set_position(e, e->posX, e->posY, e->posZ);
    double mx = e->motionX, mz = e->motionZ;
    if (e->passenger_count) { mx *= 0.75; mz *= 0.75; }
    double max = cart_max_speed(e);
    mx = clampd(mx, -max, max);
    mz = clampd(mz, -max, max);
    entity_move(e, 0, mx, 0.0, mz);
    if ((*m)[0][1] != 0 && floor_i(e->posX) - bx == (*m)[0][0] && floor_i(e->posZ) - bz == (*m)[0][2])
        entity_set_position(e, e->posX, e->posY + (double)(*m)[0][1], e->posZ);
    else if ((*m)[1][1] != 0 && floor_i(e->posX) - bx == (*m)[1][0] && floor_i(e->posZ) - bz == (*m)[1][2])
        entity_set_position(e, e->posX, e->posY + (double)(*m)[1][1], e->posZ);
    cart_apply_drag(e);
    Vec3d after;
    if (cart_get_pos(e, e->posX, e->posY, e->posZ, &after) && has_before) {
        double d15 = (before.y - after.y) * 0.05;
        d8 = sqrt(e->motionX * e->motionX + e->motionZ * e->motionZ);
        if (d8 > 0.0) { e->motionX = e->motionX / d8 * (d8 + d15); e->motionZ = e->motionZ / d8 * (d8 + d15); }
        entity_set_position(e, e->posX, after.y, e->posZ);
    }
    int nx = floor_i(e->posX), nz = floor_i(e->posZ);
    if (nx != bx || nz != bz) {
        d8 = sqrt(e->motionX * e->motionX + e->motionZ * e->motionZ);
        e->motionX = d8 * (double)(nx - bx);
        e->motionZ = d8 * (double)(nz - bz);
    }
    if (powered) {
        double v = sqrt(e->motionX * e->motionX + e->motionZ * e->motionZ);
        if (v > 0.01) { e->motionX += e->motionX / v * 0.06; e->motionZ += e->motionZ / v * 0.06; }
        else if (shape == 1) {
            if (blk_is_normal_cube(world_get_state(w, bx - 1, by, bz))) e->motionX = 0.02;
            else if (blk_is_normal_cube(world_get_state(w, bx + 1, by, bz))) e->motionX = -0.02;
        } else if (shape == 0) {
            if (blk_is_normal_cube(world_get_state(w, bx, by, bz - 1))) e->motionZ = 0.02;
            else if (blk_is_normal_cube(world_get_state(w, bx, by, bz + 1))) e->motionZ = -0.02;
        }
    }
    /* EntityMinecartFurnace.moveAlongTrack: after the base move, the push is renormalised to the cart's speed (dropped
     * when it points against the motion). audit: it ran before the move, with a double sqrt */
    if (cd->mtype == MC_FURNACE) {
        double p = cd->push_x * cd->push_x + cd->push_z * cd->push_z;
        if (p > 1.0E-4 && e->motionX * e->motionX + e->motionZ * e->motionZ > 0.001) {
            p = (double)(float)sqrt(p);
            cd->push_x /= p; cd->push_z /= p;
            if (cd->push_x * e->motionX + cd->push_z * e->motionZ < 0.0) { cd->push_x = 0.0; cd->push_z = 0.0; }
            else { double q = p / cart_max_speed(e); cd->push_x *= q; cd->push_z *= q; }
        }
    }
}

static void cart_move_derailed(Entity *e) {
    double d = cart_max_speed(e);
    e->motionX = clampd(e->motionX, -d, d);
    e->motionZ = clampd(e->motionZ, -d, d);
    if (e->onGround) { e->motionX *= 0.5; e->motionY *= 0.5; e->motionZ *= 0.5; }
    entity_move(e, 0, e->motionX, e->motionY, e->motionZ);
    if (!e->onGround) { e->motionX *= (double)0.95f; e->motionY *= (double)0.95f; e->motionZ *= (double)0.95f; }
}

/* EntityMinecartTNT.explodeCart: World.createExplosion(cart, ..., damagesTerrain) - no fire (audit: it set fires) */
static void cart_explode(Entity *e, double speed_sq) {
    World *w = e->world;
    if (w->is_remote) return;
    double d = sqrt(speed_sq);
    if (d > 5.0) d = 5.0;
    world_new_explosion(w, e, e->posX, e->posY, e->posZ, (float)(4.0 + jr_next_double(R(e)) * 1.5 * d), 0, 1);
    entity_set_dead(e);
}

/* EntityMinecartTNT.ignite: fuse 80, entity state 10, the primed sound (BLOCKS; a silent cart makes none) */
static void cart_tnt_ignite(Entity *e) {
    CartData *d = CAD(e);
    d->tnt_fuse = 80;
    if (e->world->is_remote) return;
    world_set_entity_state(e, 10);
    if (!e->silent) world_play_sound(e->world, NULL, e->posX, e->posY, e->posZ, "entity.tnt.primed", SC_BLOCKS, 1.0f, 1.0f);
}

/* EntityMinecartTNT.handleStatusUpdate(10) on a client: ignite (the fuse the renderer flashes and swells by);
 * EntityMinecartMobSpawner.handleStatusUpdate(1) -> MobSpawnerBaseLogic.setDelayToMin(1): the client's delay drops to
 * MinSpawnDelay */
void minecart_handle_status(Entity *e, int state) {
    if (!e->world || !e->world->is_remote || !e->data) return;
    /* EntityMinecartMobSpawner.handleStatusUpdate: the spawner logic's setDelayToMin [mobs agent] */
    if (entity_is_type(e, "spawner_minecart") && CAD(e)->spawner_ready) { mob_spawner_set_delay_to_min(&CAD(e)->spawner, e->world, state); return; }
    if (state != 10 || !entity_is_type(e, "tnt_minecart")) return;
    cart_tnt_ignite(e);
}

/* EntityMinecart*.onUpdate after super.onUpdate on a client: the rolling sounds, the furnace's and the TNT fuse's smoke
 * from the copy's own state and Random (explodeCart is server-only), the spawner's puffs */
static void cart_sounds(Entity *e);
static void cart_client_tick(Entity *e) {
    CartData *d = CAD(e);
    cart_sounds(e);
    /* EntityMinecartFurnace.onUpdate on a client: the copy's own fuel (only this client's coal, processInitialInteract)
     * runs down, setMinecartPowered(fuel > 0) overwrites what the server's data watcher said (so the lit face and the
     * smoke follow this client's fuel, as vanilla's do), and while it is powered a large smoke one tick in four */
    if (d->mtype == MC_FURNACE) {
        if (d->fuel > 0) d->fuel--;
        if (d->fuel <= 0) { d->push_x = 0.0; d->push_z = 0.0; }
        d->powered = d->fuel > 0;
        if (d->powered && jr_next_int_n(R(e), 4) == 0)
            world_spawn_particle(e->world, PT_SMOKE_LARGE, e->posX, e->posY + 0.8, e->posZ, 0, 0, 0, 0);
    }
    /* EntityMinecartTNT.onUpdate: the fuse the ignite status (10) started burns down with a smoke puff a tick */
    if (d->mtype == MC_TNT && d->tnt_fuse > 0) {
        d->tnt_fuse--;
        world_spawn_particle(e->world, PT_SMOKE_NORMAL, e->posX, e->posY + 0.5, e->posZ, 0, 0, 0, 0);
    }
    /* EntityMinecartMobSpawner.onUpdate: the logic's client half (smoke and flame) at the cart's block [mobs agent] */
    if (d->mtype == MC_SPAWNER && d->spawner_ready && !e->isDead)
        mob_spawner_client_update(&d->spawner, e->world, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ));
}

/* String.equalsIgnoreCase for ASCII */
static int strncasecmp_ascii(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        int x = (unsigned char)a[i], y = (unsigned char)b[i];
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return x - y;
        if (!x) return 0;
    }
    return 0;
}

/* CommandBlockBaseLogic.trigger for the cart's logic: at most once per world tick (LastExecution), the cart as the
 * sender entity, SuccessCount and (while TrackOutput) LastOutput kept in the logic's NBT */
int commands_run_logic(World *w, Entity *entity, double x, double y, double z, const char *command, char *out, int out_len);
/* CommandBlockBaseLogic.trigger: lastExecution is the saved LastExecution only while UpdateLastExecution is set (else
 * -1); the "Searge" easter egg answers #itzlipofutzli (SuccessCount 1, no LastExecution update); otherwise LastOutput
 * is cleared, the command runs (SuccessCount; while TrackOutput the last message becomes LastOutput) and LastExecution
 * is the world time, or dropped (-1, not saved) when UpdateLastExecution is false. audit: LastOutput survived a silent
 * run, LastExecution was always written, there was no easter egg */
static void cart_command_trigger(Entity *e) {
    World *w = e->world;
    Nbt *t = minecart_command_nbt(e);
    if (!t || w->is_remote) return;
    int64_t now = w->info.total_time;
    int update = nbt_int(t, "UpdateLastExecution", 1) != 0;
    int64_t last = update && nbt_has(t, "LastExecution") ? nbt_int(t, "LastExecution", -1) : -1;
    if (now == last) return;
    int track = nbt_int(t, "TrackOutput", 1) != 0;
    const char *stored = nbt_string(t, "Command", "");
    if (strlen(stored) == 6 && !strncasecmp_ascii(stored, "Searge", 6)) {   /* "Searge".equalsIgnoreCase */
        if (track) nbt_set_string(t, "LastOutput", "{\"text\":\"#itzlipofutzli\"}");
        nbt_set_int(t, TAG_INT, "SuccessCount", 1);
        return;
    }
    char *cmd = xstrdup(stored), out[1024] = "";   /* the whole stored command (no length limit) */
    nbt_remove(t, "LastOutput");   /* this.lastOutput = null */
    int n = commands_run_logic(w, e, e->posX, e->posY, e->posZ, cmd, out, (int)sizeof out);
    free(cmd);
    t = minecart_command_nbt(e);
    if (!t) return;
    if (out[0] && track) nbt_set_string(t, "LastOutput", out);
    nbt_set_int(t, TAG_INT, "SuccessCount", n);
    if (update && now > 0) nbt_set_int(t, TAG_LONG, "LastExecution", now);   /* written only when > 0 */
    else nbt_remove(t, "LastExecution");
}

static void cart_activator(Entity *e, int x, int y, int z, int powered) {
    CartData *d = CAD(e);
    if (d->mtype == MC_RIDEABLE && powered) {
        if (e->passenger_count) entity_remove_passengers(e);
        if (d->rolling_amp == 0) { d->rolling_dir = -d->rolling_dir; d->rolling_amp = 10; d->damage = 50.0f; e->velocity_changed = 1; }
    } else if (d->mtype == MC_TNT && powered && d->tnt_fuse < 0) {
        cart_tnt_ignite(e);
    } else if (d->mtype == MC_HOPPER) {
        d->hopper_enabled = !powered;
    } else if (d->mtype == MC_COMMAND && powered && e->ticksExisted - d->activator_cooldown >= 4) {
        cart_command_trigger(e);
        d->activator_cooldown = e->ticksExisted;
    }
    (void)x; (void)y; (void)z;
}

static int item_entity_filter(Entity *o, void *ctx) { (void)ctx; return o->kind == ENT_ITEM && !o->isDead; }

/* TileEntityHopper.putStackInInventoryAllSlots into the cart's five slots; returns what is left of src.
 * getStackInSlot / setInventorySlotContents roll a pending loot table before anything is stored. */
static void cart_hopper_insert(Entity *e, ItemStack *src) {
    minecart_add_loot(e, NULL);
    CartData *d = CAD(e);
    for (int k = 0; k < 5 && !stack_empty(src); k++) {
        ItemStack *dst = &d->items[k];
        if (stack_empty(dst)) { *dst = *src; memset(src, 0, sizeof *src); return; }
        if (!stack_can_merge(dst, src)) continue;
        int room = stack_max_size(dst) - dst->count;
        int mv = src->count < room ? src->count : room;
        dst->count += mv; src->count -= mv;
        if (src->count <= 0) { stack_free(src); memset(src, 0, sizeof *src); return; }
    }
}

/* TileEntityHopper.getSourceInventory: the block inventory above the hopper. The slots a hopper below may pull are
 * ISidedInventory.getSlotsForFace(DOWN) filtered by canExtractItem. Double chests are handled; the shared block
 * inventory machinery itself lives in tile_tick.c (see the note at the bottom of this section). */
static int hopper_source_slots(World *w, int x, int y, int z, int pos[2][3], int *ntile, int *per, int *allowed, int *nallowed) {
    int id = BS_ID(world_get_state(w, x, y, z));
    *ntile = 1; pos[0][0] = x; pos[0][1] = y; pos[0][2] = z;
    if (id == ID_CHEST || id == ID_TRAPPED_CHEST) {
        *per = 27;
        static const int DIRS[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};
        for (int i = 0; i < 4; i++)
            if (BS_ID(world_get_state(w, x + DIRS[i][0], y, z + DIRS[i][1])) == id) {
                pos[1][0] = x + DIRS[i][0]; pos[1][1] = y; pos[1][2] = z + DIRS[i][1];
                *ntile = 2;
                break;
            }
    } else if (id == ID_HOPPER) {
        *per = 5;
    } else if (id == 23 || id == 158) {       /* dispenser / dropper */
        *per = 9;
    } else if (id >= ID_WHITE_SHULKER_BOX && id <= ID_BLACK_SHULKER_BOX) {
        *per = 27;
    } else if (id == ID_FURNACE || id == ID_LIT_FURNACE) {
        *per = 3; allowed[0] = 2; allowed[1] = 1; *nallowed = 2;
        return 1;
    } else if (id == 117) {                   /* brewing stand */
        *per = 5; allowed[0] = 0; allowed[1] = 1; allowed[2] = 2; allowed[3] = 3; *nallowed = 4;
        return 1;
    } else {
        return 0;
    }
    *nallowed = *per * *ntile;
    for (int i = 0; i < *nallowed; i++) allowed[i] = i;
    return 1;
}

/* IInventory.canExtractItem for the sided inventories above (face DOWN) */
static int hopper_can_extract(int block_id, int slot, const ItemStack *s) {
    if (block_id == ID_FURNACE || block_id == ID_LIT_FURNACE) return slot != 1 || s->id == 325;   /* empty bucket */
    if (block_id == 117) return slot != 3 || s->id == 374;                                        /* glass bottle */
    if (block_id >= ID_WHITE_SHULKER_BOX && block_id <= ID_BLACK_SHULKER_BOX)
        return !(s->id >= ID_WHITE_SHULKER_BOX && s->id <= ID_BLACK_SHULKER_BOX);
    return 1;
}

static void hopper_tile_items_load(const Nbt *t, ItemStack *out, int per) {
    const Nbt *items = t ? nbt_get(t, "Items") : NULL;
    for (int i = 0; items && i < items->count; i++) {
        int slot = (int)(nbt_int(items->children[i], "Slot", 0) & 0xFF);
        if (slot >= 0 && slot < per) out[slot] = stack_from_nbt(items->children[i]);
    }
}
static void hopper_tile_items_save(Nbt *t, const ItemStack *in, int per) {
    Nbt *l = nbt_list("Items", TAG_COMPOUND);
    for (int i = 0; i < per; i++) {
        if (stack_empty(&in[i])) continue;
        Nbt *c = stack_to_nbt(&in[i], NULL);
        Nbt *o = nbt_new(TAG_COMPOUND, NULL);
        Nbt *slot = nbt_new(TAG_BYTE, "Slot");
        slot->v.i = i;
        nbt_add(o, slot);
        for (int k = 0; k < c->count; k++) nbt_add(o, nbt_clone(c->children[k]));
        nbt_free(c);
        nbt_add(l, o);
    }
    nbt_add(t, l);
}

/* VanillaInventoryCodeHooks.extractHook(IHopper), which TileEntityHopper.pullItems asks first: a tile entity above
 * with an item handler on its DOWN side (a Forge machine's IItemHandler, a Lua mod's tile entity with items) gives
 * the first item one of the cart's five slots has room for. -1 when there is no such handler (vanilla's code runs). */
static int cart_hopper_pull_mod(Entity *e, World *w, int x, int y, int z) {
    int n = g_mods_tile_item_slots_hook && g_mods_tile_item_extract_hook ? g_mods_tile_item_slots_hook(w, x, y, z, FACE_DOWN) : -1;
    if (n < 0) return -1;
    minecart_add_loot(e, NULL);   /* getStackInSlot on the cart */
    CartData *d = CAD(e);
    for (int i = 0; i < n; i++) {
        ItemStack got = stack_make(0, 0, 0);
        g_mods_tile_item_extract_hook(w, x, y, z, FACE_DOWN, i, 1, 1, &got);
        if (stack_empty(&got)) { stack_free(&got); continue; }
        for (int j = 0; j < 5; j++) {
            ItemStack *dst = &d->items[j];
            /* isItemValidForSlot, then an empty slot or one the item stacks onto below both limits */
            if (!stack_empty(dst) && !(dst->count < stack_max_size(dst) && dst->count < 64 && stack_can_merge(dst, &got))) continue;
            stack_free(&got);
            g_mods_tile_item_extract_hook(w, x, y, z, FACE_DOWN, i, 1, 0, &got);
            if (stack_empty(&got)) { stack_free(&got); return 0; }
            if (stack_empty(dst)) { stack_free(dst); *dst = got; }
            else { dst->count++; stack_free(&got); }
            return 1;
        }
        stack_free(&got);
    }
    return 0;
}

/* TileEntityHopper.pullItems: moves ONE item from the first extractable non-empty slot above into the cart. */
static int cart_hopper_pull(Entity *e) {
    World *w = e->world;
    int x = floor_i(e->posX), y = floor_i(e->posY + 0.5) + 1, z = floor_i(e->posZ);
    if (y < 0 || y >= 256 || !world_get_chunk_if_loaded(w, x >> 4, z >> 4)) return 0;
    int modded = cart_hopper_pull_mod(e, w, x, y, z);
    if (modded >= 0) return modded;
    int block_id = BS_ID(world_get_state(w, x, y, z));
    int pos[2][3] = {{0, 0, 0}, {0, 0, 0}}, ntile = 0, per = 0, allowed[54], nallowed = 0;
    if (!hopper_source_slots(w, x, y, z, pos, &ntile, &per, allowed, &nallowed)) return 0;
    for (int k = 0; k < ntile; k++) {
        Nbt *t = tile_get(w, pos[k][0], pos[k][1], pos[k][2]);
        if (!t) continue;
        ItemStack slots[54] = {{0}};
        hopper_tile_items_load(t, slots, per);
        int moved = 0;
        for (int a = 0; a < nallowed && !moved; a++) {
            int s = allowed[a];
            /* double chest: slots of the second tile are indices per..2*per-1 in vanilla's concatenated inventory */
            int local = ntile == 2 ? (s >= per ? s - per : s) : s;
            if (ntile == 2 && ((k == 0) != (s < per))) continue;
            if (local < 0 || local >= per || stack_empty(&slots[local])) continue;
            if (!hopper_can_extract(block_id, local, &slots[local])) continue;
            ItemStack one = stack_copy(&slots[local]);
            one.count = 1;
            cart_hopper_insert(e, &one);
            if (!stack_empty(&one)) { stack_free(&one); continue; }   /* cart full: nothing moved */
            if (--slots[local].count <= 0) { stack_free(&slots[local]); memset(&slots[local], 0, sizeof slots[local]); }
            moved = 1;
        }
        if (moved) hopper_tile_items_save(t, slots, per);
        for (int i = 0; i < per; i++) stack_free(&slots[i]);
        if (moved) return 1;
    }
    return 0;
}

/* EntityMinecartHopper.onUpdate + captureDroppedItems. lastPosition is BlockPos.ORIGIN in 1.12.2 and never updated,
 * so the transfer ticker is reset to 0 every tick except at (0,0,0) - reproduced here. */
static void cart_hopper_tick(Entity *e) {
    CartData *d = CAD(e);
    if (!d->hopper_enabled) return;
    if (floor_i(e->posX) == 0 && floor_i(e->posY) == 0 && floor_i(e->posZ) == 0) d->transfer_cooldown--;
    else d->transfer_cooldown = 0;
    if (d->transfer_cooldown > 0) return;
    d->transfer_cooldown = 0;
    if (cart_hopper_pull(e)) { d->transfer_cooldown = 4; return; }
    Entity *list[16];
    int n = world_entities_in_aabb(e->world, NULL, aabb_grow(e->bb, 0.25, 0.0, 0.25), item_entity_filter, NULL, list, 16);
    if (n > 0) {
        ItemStack *src = &list[0]->item;
        cart_hopper_insert(e, src);
        if (stack_empty(src)) { stack_free(src); entity_set_dead(list[0]); }
    }
}

/* Exposed for tile_tick.c: the chest / hopper minecart occupying a block, so a hopper can use it as a source or a
 * target (TileEntityHopper.getInventoryAtPosition entity part). Its slots are minecart_inventory(). */
static int container_cart_filter(Entity *e, void *ctx) {
    (void)ctx;
    if (e->isDead || e->kind != ENT_VEHICLE || !e->data || !strstr(entity_type_name(e), "minecart")) return 0;
    int mt = CAD(e)->mtype;
    return mt == MC_CHEST || mt == MC_HOPPER;
}
Entity *minecart_container_at(World *w, int x, int y, int z) {
    Entity *list[1];
    AABB box = aabb(x, y, z, x + 1.0, y + 1.0, z + 1.0);
    return world_entities_in_aabb(w, NULL, box, container_cart_filter, NULL, list, 1) > 0 ? list[0] : NULL;
}

/* getTeamCollisionPredicate(cart) (commands agent: scoreboard team collisionRule) */
static int cart_team_filter(Entity *o, void *ctx) { return entity_can_be_pushed(o) && sb_collision_ok((Entity *)ctx, o); }

/* audit: MovingSoundMinecart, played for every cart the client world takes in (WorldClient.spawnEntity) - here on
 * the cart's first client tick - and MovingSoundMinecartRiding, played each time the local player starts riding a
 * cart (EntityPlayerSP.startRiding). Their update() runs in the sound engine's tick. */
static void cart_sounds(Entity *e) {
    CartData *d = CAD(e);
    if (e->isDead || !e->world || e->world != g_game.world) return;
    if (!d->snd_started) {
        d->snd_started = 1;
        moving_sound_minecart(e);
    }
    Entity *local = g_game.player ? &g_game.player->e : NULL;
    int ridden = local && local->riding == e;
    if (ridden && !d->snd_ridden) moving_sound_minecart_riding(local, e);
    d->snd_ridden = ridden;
}

static void cart_tick_body(Entity *e);
static void cart_tick(Entity *e) {
    cart_tick_body(e);
}

static void cart_tick_body(Entity *e) {
    CartData *d = CAD(e);
    World *w = e->world;
    if (d->rolling_amp > 0) d->rolling_amp--;
    if (d->damage > 0.0f) d->damage -= 1.0f;
    if (e->posY < -64.0) { entity_set_dead(e); return; }
    e->prevPosX = e->posX; e->prevPosY = e->posY; e->prevPosZ = e->posZ;
    e->prevRotationYaw = e->rotationYaw; e->prevRotationPitch = e->rotationPitch;
    if (!e->no_gravity) e->motionY -= (double)0.04f;
    int bx = floor_i(e->posX), by = floor_i(e->posY), bz = floor_i(e->posZ);
    if (is_rail(world_get_state(w, bx, by - 1, bz))) by--;
    BState s = world_get_state(w, bx, by, bz);
    if (is_rail(s)) {
        cart_move_along_track(e, bx, by, bz, s);
        if (BS_ID(s) == 157) cart_activator(e, bx, by, bz, rail_powered(s));
    } else {
        cart_move_derailed(e);
    }
    entity_do_block_collisions(e);
    e->rotationPitch = 0.0f;
    double dx = e->prevPosX - e->posX, dz = e->prevPosZ - e->posZ;
    if (dx * dx + dz * dz > 0.001) {
        e->rotationYaw = (float)(atan2(dz, dx) * 180.0 / M_PI);
        if (d->in_reverse) e->rotationYaw += 180.0f;
    }
    double dy = (double)wrapf(e->rotationYaw - e->prevRotationYaw);
    if (dy < -170.0 || dy >= 170.0) { e->rotationYaw += 180.0f; d->in_reverse = !d->in_reverse; }
    entity_set_rotation(e, e->rotationYaw, e->rotationPitch);
    Entity *local[32], **list;
    int n;
    list = world_entities_in_aabb_alloc(w, e, aabb_grow(e->bb, 0.2f, 0.0, 0.2f), cart_team_filter, e, local, 32, &n);
    if (d->mtype == MC_RIDEABLE && e->motionX * e->motionX + e->motionZ * e->motionZ > 0.01) {
        for (int i = 0; i < n; i++) {
            Entity *o = list[i];
            if (entity_is_passenger_of(o, e)) continue;
            if (o->kind == ENT_PLAYER || entity_is_type(o, "villager_golem") || o->kind == ENT_VEHICLE || e->passenger_count || o->riding ||
                !entity_is_living(o))
                entity_apply_entity_collision(o, e);
            else
                entity_start_riding(o, e, 0);
        }
    } else {
        for (int i = 0; i < n; i++) {
            Entity *o = list[i];
            if (entity_is_passenger_of(o, e) || o->kind != ENT_VEHICLE || !strstr(entity_type_name(o), "minecart")) continue;
            const EntityVT *ovt = entity_vt(o);
            if (ovt->apply_collision) ovt->apply_collision(o, e);
        }
    }
    if (list != local) free(list);
    entity_handle_water_movement(e);
    /* the subclasses' onUpdate after super.onUpdate (audit: the furnace fuel and the TNT fuse ran before the move, and
     * carts burnt / took lava damage like other entities, which EntityMinecart's own onUpdate never does) */
    if (d->mtype == MC_FURNACE) {
        if (d->fuel > 0) d->fuel--;
        if (d->fuel <= 0) { d->push_x = 0.0; d->push_z = 0.0; }
        if (d->fuel > 0 && jr_next_int_n(R(e), 4) == 0)
            world_spawn_particle(w, PT_SMOKE_LARGE, e->posX, e->posY + 0.8, e->posZ, 0, 0, 0, 0);
    }
    if (d->mtype == MC_TNT) {
        if (d->tnt_fuse > 0) {
            d->tnt_fuse--;
            world_spawn_particle(w, PT_SMOKE_NORMAL, e->posX, e->posY + 0.5, e->posZ, 0, 0, 0, 0);
        } else if (d->tnt_fuse == 0) {
            cart_explode(e, e->motionX * e->motionX + e->motionZ * e->motionZ);
        }
        /* running into a wall at speed sets it off */
        if (e->collidedHorizontally) {
            double sp = e->motionX * e->motionX + e->motionZ * e->motionZ;
            if (sp >= 0.009999999776482582) cart_explode(e, sp);
        }
    }
    if (d->mtype == MC_HOPPER && !e->isDead) cart_hopper_tick(e);
    /* EntityMinecartMobSpawner.onUpdate: the logic runs at the cart's own block position */
    if (d->mtype == MC_SPAWNER && !e->isDead && d->spawner_ready && !w->is_remote) {
        int bx = floor_i(e->posX), by = floor_i(e->posY), bz = floor_i(e->posZ);
        mob_spawner_update(&d->spawner, w, bx, by, bz);
    }
}

static void cart_apply_collision(Entity *e, Entity *o) {
    if (o->noClip || e->noClip || entity_is_passenger_of(o, e)) return;
    double dx = o->posX - e->posX, dz = o->posZ - e->posZ, d3 = dx * dx + dz * dz;
    if (d3 < (double)1.0E-4f) return;
    d3 = (double)(float)sqrt(d3);
    dx /= d3; dz /= d3;
    double d4 = 1.0 / d3;
    if (d4 > 1.0) d4 = 1.0;
    dx *= d4; dz *= d4;
    dx *= (double)0.1f; dz *= (double)0.1f;
    dx *= (double)(1.0f - (float)e->entityCollisionReduction); dz *= (double)(1.0f - (float)e->entityCollisionReduction);
    dx *= 0.5; dz *= 0.5;
    int other_cart = o->kind == ENT_VEHICLE && o->data && strstr(entity_type_name(o), "minecart");
    if (other_cart) {
        double ex = o->posX - e->posX, ez = o->posZ - e->posZ;
        double l1 = (double)(float)sqrt(ex * ex + ez * ez);   /* Vec3d.normalize: MathHelper.sqrt, ZERO below 1e-4 */
        if (l1 < 1.0E-4) { ex = 0.0; ez = 0.0; } else { ex /= l1; ez /= l1; }
        double cx = (double)mh_cos(e->rotationYaw * RAD), cz = (double)mh_sin(e->rotationYaw * RAD);
        double l2 = (double)(float)sqrt(cx * cx + cz * cz);
        if (l2 < 1.0E-4) { cx = 0.0; cz = 0.0; } else { cx /= l2; cz /= l2; }
        double dot = fabs(ex * cx + ez * cz);
        if (dot < (double)0.8f) return;
        double d8 = o->motionX + e->motionX, d9 = o->motionZ + e->motionZ;
        int of = CAD(o)->mtype == MC_FURNACE, sf = CAD(e)->mtype == MC_FURNACE;
        if (of && !sf) {
            e->motionX *= (double)0.2f; e->motionZ *= (double)0.2f;
            entity_add_velocity(e, o->motionX - dx, 0.0, o->motionZ - dz);
            o->motionX *= (double)0.95f; o->motionZ *= (double)0.95f;
        } else if (!of && sf) {
            o->motionX *= (double)0.2f; o->motionZ *= (double)0.2f;
            entity_add_velocity(o, e->motionX + dx, 0.0, e->motionZ + dz);
            e->motionX *= (double)0.95f; e->motionZ *= (double)0.95f;
        } else {
            d8 /= 2.0; d9 /= 2.0;
            e->motionX *= (double)0.2f; e->motionZ *= (double)0.2f;
            entity_add_velocity(e, d8 - dx, 0.0, d9 - dz);
            o->motionX *= (double)0.2f; o->motionZ *= (double)0.2f;
            entity_add_velocity(o, d8 + dx, 0.0, d9 + dz);
        }
    } else {
        entity_add_velocity(e, -dx, 0.0, -dz);
        entity_add_velocity(o, dx / 4.0, 0.0, dz / 4.0);
    }
}

/* InventoryHelper.spawnItemStack with InventoryHelper's own static Random: a 0.1..0.9 offset, parts of 10..30 */
static void inventory_helper_spawn(World *w, double x, double y, double z, ItemStack st) {
    static __thread JRandom r;
    static __thread int init;
    if (!init) { jr_seed(&r, 0x5DEECE66DLL ^ 31337LL); init = 1; }
    float fx = jr_next_float(&r) * 0.8f + 0.1f, fy = jr_next_float(&r) * 0.8f + 0.1f, fz = jr_next_float(&r) * 0.8f + 0.1f;
    while (st.count > 0) {
        int n = jr_next_int_n(&r, 21) + 10;
        if (n > st.count) n = st.count;
        ItemStack part = stack_copy(&st);
        part.count = n;
        st.count -= n;
        Entity *it = entity_spawn_item(w, x + (double)fx, y + (double)fy, z + (double)fz, part);
        it->motionX = jr_next_gaussian(&r) * (double)0.05f;
        it->motionY = jr_next_gaussian(&r) * (double)0.05f + (double)0.2f;
        it->motionZ = jr_next_gaussian(&r) * (double)0.05f;
    }
    stack_free(&st);
}

static void cart_kill(Entity *e, const DamageSource *s) {
    CartData *d = CAD(e);
    World *w = e->world;
    if (d->mtype == MC_TNT) {
        /* EntityMinecartTNT.killMinecart: fire, an explosion or speed ignite it (fuse nextInt(20) + nextInt(20)) and
         * it stays; audit: it exploded at once */
        double sp = e->motionX * e->motionX + e->motionZ * e->motionZ;
        if (ds_is_fire(s) || (s->flags & DS_EXPLOSION) || sp >= 0.009999999776482582) {
            if (d->tnt_fuse < 0) {
                cart_tnt_ignite(e);
                d->tnt_fuse = jr_next_int_n(R(e), 20) + jr_next_int_n(R(e), 20);
            }
            return;
        }
    }
    entity_set_dead(e);
    if (!gamerule_bool(w, "doEntityDrops", 1)) return;
    ItemStack cart = stack_make(328, 1, 0);
    if (e->custom_name) {
        cart.tag = nbt_new(TAG_COMPOUND, "tag");
        Nbt *disp = nbt_new(TAG_COMPOUND, "display");
        nbt_set_string(disp, "Name", e->custom_name);
        nbt_add(cart.tag, disp);
    }
    entity_drop_item(e, cart, 0.0f);
    int extra = d->mtype == MC_CHEST ? 54 : d->mtype == MC_FURNACE ? 61 : d->mtype == MC_TNT ? 46 : d->mtype == MC_HOPPER ? 154 : 0;
    /* EntityMinecartFurnace / EntityMinecartTNT.killMinecart: the block is not dropped when killed by an explosion */
    if ((d->mtype == MC_FURNACE || d->mtype == MC_TNT) && (s->flags & DS_EXPLOSION)) extra = 0;
    /* EntityMinecartContainer.killMinecart: InventoryHelper.dropInventoryItems (audit: dropped like entityDropItem),
     * then the subclass's own block (chest / hopper after the contents). dropInventoryItems goes through
     * removeStackFromSlot, so a cart that was never opened still rolls its pending loot table first. */
    if (d->mtype == MC_CHEST || d->mtype == MC_HOPPER) minecart_add_loot(e, NULL);
    for (int i = 0; i < 27; i++) {
        if (stack_empty(&d->items[i])) continue;
        inventory_helper_spawn(w, e->posX, e->posY, e->posZ, d->items[i]);
        memset(&d->items[i], 0, sizeof d->items[i]);
    }
    if (extra) entity_drop_item(e, stack_make(extra, 1, 0), 0.0f);
}

static int cart_attack_from(Entity *e, const DamageSource *s, float amount) {
    CartData *d = CAD(e);
    if (e->isDead) return 1;
    if (entity_invulnerable_to(e, s)) return 0;
    /* EntityMinecartTNT.attackEntityFrom: a burning arrow explodes it (lit or not), then EntityMinecart's handling of
     * the now dead cart returns true */
    if (d->mtype == MC_TNT && s->immediate && (s->immediate->kind == ENT_ARROW) && entity_is_burning(s->immediate)) {
        cart_explode(e, s->immediate->motionX * s->immediate->motionX + s->immediate->motionY * s->immediate->motionY + s->immediate->motionZ * s->immediate->motionZ);
        return 1;
    }
    d->rolling_dir = -d->rolling_dir;
    d->rolling_amp = 10;
    e->velocity_changed = 1;
    d->damage += amount * 10.0f;
    int creative = s->source && s->source->kind == ENT_PLAYER && s->source->player && s->source->player->is_creative;
    if (creative || d->damage > 40.0f) {
        entity_remove_passengers(e);
        if (!creative || e->custom_name) cart_kill(e, s);
        else entity_set_dead(e);
    }
    return 1;
}

static int cart_interact(Entity *e, Entity *player, int hand) {
    CartData *d = CAD(e);
    switch (d->mtype) {
    case MC_RIDEABLE:
        if (entity_is_sneaking(player)) return 0;
        if (e->passenger_count) return 1;
        entity_start_riding(player, e, 0);
        return 1;
    case MC_CHEST:
        /* EntityMinecartChest.createContainer rolls the loot table with the opening player's luck (the hopper cart's
         * ContainerHopper does not, so its loot comes out of getStackInSlot with luck 0) */
        minecart_add_loot(e, player);
        player_open_container(player, e->world, e->id, 0, 0, GUI_ENTITY_MINECART_CHEST); return 1;
    case MC_HOPPER: player_open_container(player, e->world, e->id, 0, 0, GUI_ENTITY_MINECART_HOPPER); return 1;
    case MC_COMMAND: {
        /* EntityMinecartCommandBlock.processInitialInteract: tryOpenEditCommandBlock (canUseCommandBlock), then false */
        int player_can_use_command_block(Entity *player);   /* glue.c */
        if (player_can_use_command_block(player) && !e->world->is_remote)
            player_open_container(player, e->world, e->id, 0, 0, 104);   /* GUI_ENTITY_MINECART_COMMAND_BLOCK (gui_containers.c) */
        return 0;
    }
    case MC_FURNACE: {
        ItemStack *st = living_slot(player, hand ? EQ_OFFHAND : EQ_MAINHAND);
        if (!stack_empty(st) && st->id == 263 && d->fuel + 3600 <= 32000) {
            shrink_unless_creative(player, st);
            d->fuel += 3600;
        }
        d->push_x = e->posX - player->posX;
        d->push_z = e->posZ - player->posZ;
        return 1;
    }
    default: return 0;
    }
}

/* EntityPlayer.interactOn's spectator branch: "if (entity instanceof IInventory) this.displayGUIChest(entity)", then
 * EnumActionResult.PASS. EntityMinecartContainer (the chest and hopper carts) is the only vanilla entity that is an
 * IInventory, so nothing else opens - a furnace / TNT / spawner / command block cart does nothing for a spectator.
 * EntityPlayerMP.displayGUIChest: an ILootContainer whose loot table is still pending answers
 * "container.spectatorCantOpen" in red on the action bar instead of opening (a mineshaft cart nobody has opened yet),
 * and the lock check is skipped for spectators. Once the loot has been rolled the window opens to view: clicks are
 * dropped by processClickWindow's spectator branch, and openInventory/closeInventory are no-ops on a cart anyway.
 * Returns 1 when the interaction was handled. */
const char *i18n(const char *key);
void player_send_status_key(Entity *player, const char *key, const char *color, int action_bar);   /* glue.c */
int minecart_spectator_open(Entity *e, Entity *player) {
    if (!e || !e->data || !e->type || e->isDead || e->kind != ENT_VEHICLE) return 0;
    if (!strstr(entity_type_name(e), "minecart")) return 0;
    CartData *d = CAD(e);
    if (d->mtype != MC_CHEST && d->mtype != MC_HOPPER) return 0;
    if (d->loot_table[0]) {
        /* sendStatusMessage(new TextComponentTranslation("container.spectatorCantOpen") in red, true): the action
         * bar; a served player gets the translation component (server_window.c). */
        player_send_status_key(player, "container.spectatorCantOpen", "red", 1);
        return 1;
    }
    player_open_container(player, e->world, e->id, 0, 0,
                          d->mtype == MC_CHEST ? GUI_ENTITY_MINECART_CHEST : GUI_ENTITY_MINECART_HOPPER);
    return 1;
}

Nbt *minecart_command_nbt(Entity *e) {
    if (!e || !e->type || !entity_is_type(e, "commandblock_minecart") || !e->data) return NULL;
    CartData *d = CAD(e);
    if (!d->command_nbt) d->command_nbt = nbt_new(TAG_COMPOUND, NULL);
    return d->command_nbt;
}

/* EntityMinecartTNT.fall (3 blocks set it off), then Entity.fall: the passengers fall too (audit: riders took no fall
 * damage with their cart) */
static void cart_fall(Entity *e, float dist, float mult) {
    CartData *d = CAD(e);
    if (d->mtype == MC_TNT && dist >= 3.0f) {
        float f = dist / 10.0f;
        cart_explode(e, (double)(f * f));
    }
    for (int i = 0; i < e->passenger_count; i++) entity_fall(e->passengers[i], dist, mult);
}

static int cart_solid_box(Entity *e, AABB *out) { (void)e; (void)out; return 0; }
static int cart_box_vs(Entity *e, Entity *other, AABB *out) { (void)e; if (!entity_can_be_pushed(other)) return 0; *out = other->bb; return 1; }
static double cart_mounted(Entity *e) { (void)e; return 0.0; }

static void cart_read(Entity *e, const Nbt *t) {
    CartData *d = CAD(e);
    if (nbt_int(t, "CustomDisplayTile", 0)) {
        const Nbt *dt = nbt_get(t, "DisplayTile");
        const Block *b = NULL;
        if (dt && dt->type == TAG_STRING) b = block_by_name(dt->str);
        else if (dt) b = block_by_id((int)dt->v.i);
        int meta = (int)nbt_int(t, "DisplayData", 0);
        d->display = b ? block_state_from_meta(b->id, meta) : 0;   /* block.getStateFromMeta(DisplayData) */
        d->display_offset = (int)nbt_int(t, "DisplayOffset", 6);
        d->custom_display = 1;
    }
    if (d->mtype == MC_CHEST || d->mtype == MC_HOPPER) {
        /* EntityMinecartContainer.readEntityFromNBT: a "LootTable" string keeps the loot pending and Items is not
         * read at all; otherwise loadAllItems. */
        const Nbt *lt = nbt_get(t, "LootTable");
        if (lt && lt->type == TAG_STRING && lt->str) {
            snprintf(d->loot_table, sizeof d->loot_table, "%s", lt->str);
            d->loot_seed = nbt_int(t, "LootTableSeed", 0);
        } else {
            const Nbt *items = nbt_get(t, "Items");
            int max = d->mtype == MC_CHEST ? 27 : 5;
            for (int i = 0; items && i < items->count; i++) {
                Nbt *c = items->children[i];
                int slot = (int)(nbt_int(c, "Slot", 0) & 0xFF);
                if (slot < max) { stack_free(&d->items[slot]); d->items[slot] = stack_from_nbt(c); }
            }
        }
    }
    if (d->mtype == MC_FURNACE) {
        d->push_x = nbt_double(t, "PushX", 0.0);
        d->push_z = nbt_double(t, "PushZ", 0.0);
        d->fuel = (int)(int16_t)nbt_int(t, "Fuel", 0);
    }
    if (d->mtype == MC_TNT && nbt_has(t, "TNTFuse")) d->tnt_fuse = (int)nbt_int(t, "TNTFuse", -1);
    if (d->mtype == MC_HOPPER) {
        d->transfer_cooldown = (int)nbt_int(t, "TransferCooldown", 0);
        d->hopper_enabled = nbt_has(t, "Enabled") ? nbt_int(t, "Enabled", 1) != 0 : 1;
    }
    if (d->mtype == MC_SPAWNER && d->spawner_ready) mob_spawner_read(&d->spawner, t, e->world);
    if (d->mtype == MC_COMMAND) {
        /* CommandBlockBaseLogic: every field round-trips; an activator rail runs the command (cart_command_trigger) */
        nbt_free(d->command_nbt);
        d->command_nbt = nbt_new(TAG_COMPOUND, NULL);
        static const char *keys[] = {"Command", "LastOutput", "SuccessCount", "CustomName", "TrackOutput", "UpdateLastExecution", "LastExecution"};
        for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++) {
            const Nbt *c = nbt_get(t, keys[i]);
            if (c) nbt_add(d->command_nbt, nbt_clone(c));
        }
    }
}
static void cart_write(Entity *e, Nbt *t) {
    CartData *d = CAD(e);
    if (d->custom_display) {
        nbt_set_int(t, TAG_BYTE, "CustomDisplayTile", 1);
        const Block *b = bs_block(d->display);
        char buf[96];
        const char *reg = b && b->name ? b->name : "air";
        snprintf(buf, sizeof buf, strchr(reg, ':') ? "%s" : "minecraft:%s", reg);   /* a mod block's own namespace */
        nbt_set_string(t, "DisplayTile", buf);
        int id;
        nbt_set_int(t, TAG_INT, "DisplayData", block_state_to_legacy(d->display, &id));
        nbt_set_int(t, TAG_INT, "DisplayOffset", d->display_offset);
    }
    if (d->mtype == MC_TNT) nbt_set_int(t, TAG_INT, "TNTFuse", d->tnt_fuse);
    if ((d->mtype == MC_CHEST || d->mtype == MC_HOPPER) && d->loot_table[0]) {
        /* EntityMinecartContainer.writeEntityToNBT: a pending loot table round-trips instead of Items */
        nbt_set_string(t, "LootTable", d->loot_table);
        if (d->loot_seed != 0) nbt_set_int(t, TAG_LONG, "LootTableSeed", d->loot_seed);
    } else if (d->mtype == MC_CHEST || d->mtype == MC_HOPPER) {
        Nbt *l = nbt_list("Items", TAG_COMPOUND);
        int max = d->mtype == MC_CHEST ? 27 : 5;
        for (int i = 0; i < max; i++) {
            if (stack_empty(&d->items[i])) continue;
            Nbt *c = stack_to_nbt(&d->items[i], NULL);
            Nbt *slot = nbt_new(TAG_BYTE, "Slot");
            slot->v.i = i;
            /* NBTTagCompound with Slot first (MinecartContainer writes Slot before the stack) */
            Nbt *o = nbt_new(TAG_COMPOUND, NULL);
            nbt_add(o, slot);
            for (int k = 0; k < c->count; k++) nbt_add(o, nbt_clone(c->children[k]));
            nbt_free(c);
            nbt_add(l, o);
        }
        nbt_add(t, l);
    }
    if (d->mtype == MC_FURNACE) {
        nbt_set_double(t, TAG_DOUBLE, "PushX", d->push_x);
        nbt_set_double(t, TAG_DOUBLE, "PushZ", d->push_z);
        nbt_set_int(t, TAG_SHORT, "Fuel", (int16_t)d->fuel);
    }
    if (d->mtype == MC_HOPPER) {
        nbt_set_int(t, TAG_INT, "TransferCooldown", d->transfer_cooldown);
        nbt_set_int(t, TAG_BYTE, "Enabled", d->hopper_enabled);
    }
    if (d->mtype == MC_SPAWNER && d->spawner_ready) mob_spawner_write(&d->spawner, t);
    if (d->mtype == MC_COMMAND && d->command_nbt)
        for (int i = 0; i < d->command_nbt->count; i++) nbt_add(t, nbt_clone(d->command_nbt->children[i]));
}
static int cart_get_int(const Entity *e, const char *k, int *o) {
    CartData *d = CAD(e);
    if (!strcmp(k, "minecart.type")) { *o = d->mtype; return 1; }
    if (!strcmp(k, "minecart.display_state")) {
        BState s = d->display;
        if (!d->custom_display) {
            s = 0;
            if (d->mtype == MC_CHEST) s = block_state_from_legacy(54, 2);
            else if (d->mtype == MC_FURNACE) s = block_state_from_legacy(d->fuel > 0 ? 62 : 61, 2);
            else if (d->mtype == MC_TNT) s = block_state_from_legacy(46, 0);
            else if (d->mtype == MC_SPAWNER) s = block_state_from_legacy(52, 0);
            else if (d->mtype == MC_HOPPER) s = block_state_from_legacy(154, 0);
            else if (d->mtype == MC_COMMAND) s = block_state_from_legacy(137, 0);
        }
        if (!s) { *o = 0; return 1; }
        int id; int meta = block_state_to_legacy(s, &id);
        *o = (id << 4) | meta;
        return 1;
    }
    if (!strcmp(k, "minecart.display_offset")) { *o = d->display_offset; return 1; }
    if (!strcmp(k, "minecart.custom_display")) { *o = d->custom_display; return 1; }
    if (!strcmp(k, "minecart.rolling_amplitude")) { *o = d->rolling_amp; return 1; }
    if (!strcmp(k, "minecart.rolling_direction")) { *o = d->rolling_dir; return 1; }
    if (!strcmp(k, "minecart.fuse")) { *o = d->tnt_fuse; return 1; }
    if (!strcmp(k, "minecart.powered")) { *o = e->world && e->world->is_remote ? d->powered : d->fuel > 0; return 1; }
    return 0;
}
static int cart_get_float(const Entity *e, const char *k, float *o) {
    if (!strcmp(k, "minecart.damage")) { *o = CAD(e)->damage; return 1; }
    return 0;
}

static int cart_set_int(Entity *e, const char *k, int v) {
    CartData *d = CAD(e);
    if (!strcmp(k, "minecart.display_state")) { d->display = v > 0 ? block_state_from_legacy((v >> 4) & 4095, v & 15) : 0; return 1; }
    if (!strcmp(k, "minecart.display_offset")) { d->display_offset = v; return 1; }
    if (!strcmp(k, "minecart.custom_display")) { d->custom_display = v != 0; return 1; }
    if (!strcmp(k, "minecart.rolling_amplitude")) { d->rolling_amp = v; return 1; }
    if (!strcmp(k, "minecart.rolling_direction")) { d->rolling_dir = v; return 1; }
    if (!strcmp(k, "minecart.powered")) {
        if (e->world && e->world->is_remote) d->powered = v != 0;   /* the data watcher entry, not the fuel */
        else d->fuel = v ? (d->fuel > 0 ? d->fuel : 1) : 0;
        return 1;
    }
    if (!strcmp(k, "minecart.fuse")) { d->tnt_fuse = v; return 1; }
    return 0;
}
static int cart_set_float(Entity *e, const char *k, float v) {
    if (!strcmp(k, "minecart.damage")) { CAD(e)->damage = v; return 1; }
    return 0;
}
const EntityVT MINECART_VT = {
    .construct = cart_construct, .tick = cart_tick, .client_tick = cart_client_tick, .free_data = cart_free,
    .attack_from = cart_attack_from,
    .process_interact = cart_interact, .apply_collision = cart_apply_collision, .fall = cart_fall, .solid_box = cart_solid_box,
    .collision_box_vs = cart_box_vs, .can_be_collided_with = yes_collide, .can_be_pushed = boat_pushable,
    .mounted_y_offset = cart_mounted, .controlling_passenger = first_passenger, .read_nbt = cart_read, .write_nbt = cart_write,
    .get_int = cart_get_int, .get_float = cart_get_float, .set_int = cart_set_int, .set_float = cart_set_float,
};

static Entity *minecart_create(World *w, int item_id, double x, double y, double z) {
    const char *name = item_id == 342 ? "chest_minecart" : item_id == 343 ? "furnace_minecart" : item_id == 407 ? "tnt_minecart"
                     : item_id == 408 ? "hopper_minecart" : item_id == 422 ? "commandblock_minecart" : "minecart";
    Entity *e = entity_create_by_name(w, name);
    if (e) { entity_set_position(e, x, y, z); e->prevPosX = x; e->prevPosY = y; e->prevPosZ = z; }
    return e;
}

/* ================================================================== hanging entities */
typedef struct { const char *name; int w, h, u, v; } Art;
static const Art ARTS[] = {
    {"Kebab", 16, 16, 0, 0}, {"Aztec", 16, 16, 16, 0}, {"Alban", 16, 16, 32, 0}, {"Aztec2", 16, 16, 48, 0}, {"Bomb", 16, 16, 64, 0},
    {"Plant", 16, 16, 80, 0}, {"Wasteland", 16, 16, 96, 0}, {"Pool", 32, 16, 0, 32}, {"Courbet", 32, 16, 32, 32}, {"Sea", 32, 16, 64, 32},
    {"Sunset", 32, 16, 96, 32}, {"Creebet", 32, 16, 128, 32}, {"Wanderer", 16, 32, 0, 64}, {"Graham", 16, 32, 16, 64},
    {"Match", 32, 32, 0, 128}, {"Bust", 32, 32, 32, 128}, {"Stage", 32, 32, 64, 128}, {"Void", 32, 32, 96, 128},
    {"SkullAndRoses", 32, 32, 128, 128}, {"Wither", 32, 32, 160, 128}, {"Fighters", 64, 32, 0, 96}, {"Pointer", 64, 64, 0, 192},
    {"Pigscene", 64, 64, 64, 192}, {"BurningSkull", 64, 64, 128, 192}, {"Skeleton", 64, 48, 192, 64}, {"DonkeyKong", 64, 48, 192, 112}};
#define ART_COUNT ((int)(sizeof ARTS / sizeof ARTS[0]))

typedef struct { int tx, ty, tz, facing, tick_counter; int art; ItemStack item; int rotation; float drop_chance; } HangData;
#define HGD(e) DATA(e, HangData)

static int is_painting(const Entity *e) { return entity_is_type(e, "painting"); }
static int is_frame(const Entity *e) { return entity_is_type(e, "item_frame"); }
static int is_knot(const Entity *e) { return entity_is_type(e, "leash_knot"); }

/* horizontal index (S=0 W=1 N=2 E=3) to Facing */
static Facing hindex_to_face(int i) { static const Facing f[4] = {FACE_SOUTH, FACE_WEST, FACE_NORTH, FACE_EAST}; return f[i & 3]; }
static int face_to_hindex(Facing f) { return f == FACE_SOUTH ? 0 : f == FACE_WEST ? 1 : f == FACE_NORTH ? 2 : 3; }

static int hang_width(const Entity *e) { return is_painting(e) ? ARTS[HGD(e)->art].w : is_frame(e) ? 12 : 9; }
static int hang_height(const Entity *e) { return is_painting(e) ? ARTS[HGD(e)->art].h : is_frame(e) ? 12 : 9; }
static double offs(int i) { return i % 32 == 0 ? 0.5 : 0.0; }

static void hang_update_bb(Entity *e) {
    HangData *d = HGD(e);
    if (is_knot(e)) {
        e->posX = d->tx + 0.5; e->posY = d->ty + 0.5; e->posZ = d->tz + 0.5;
        e->bb = aabb(e->posX - 0.1875, e->posY - 0.25 + 0.125, e->posZ - 0.1875, e->posX + 0.1875, e->posY + 0.25 + 0.125, e->posZ + 0.1875);
        entity_grid_update(e);
        return;
    }
    Facing f = hindex_to_face(d->facing);
    double x = d->tx + 0.5, y = d->ty + 0.5, z = d->tz + 0.5;
    double d4 = offs(hang_width(e)), d5 = offs(hang_height(e));
    x -= FACE_OFF[f][0] * 0.46875;
    z -= FACE_OFF[f][2] * 0.46875;
    y += d5;
    /* rotateYCCW: S->E, W->S, N->W, E->N */
    Facing ccw = f == FACE_SOUTH ? FACE_EAST : f == FACE_WEST ? FACE_SOUTH : f == FACE_NORTH ? FACE_WEST : FACE_NORTH;
    x += d4 * FACE_OFF[ccw][0];
    z += d4 * FACE_OFF[ccw][2];
    e->posX = x; e->posY = y; e->posZ = z;
    double d6 = hang_width(e), d7 = hang_height(e), d8 = hang_width(e);
    if (f == FACE_NORTH || f == FACE_SOUTH) d8 = 1.0; else d6 = 1.0;
    d6 /= 32.0; d7 /= 32.0; d8 /= 32.0;
    e->bb = aabb(x - d6, y - d7, z - d8, x + d6, y + d7, z + d8);
    entity_grid_update(e);
}

/* EntityHanging.setPosition (EntityLeashKnot's first moves to the block centre): hangingPosition = BlockPos(x, y, z),
 * updateBoundingBox, isAirBorne */
int hanging_set_position(Entity *e, double x, double y, double z) {
    if (!e->type || e->kind != ENT_HANGING || !e->data) return 0;
    HangData *d = HGD(e);
    if (is_knot(e)) { x = (double)floor_i(x) + 0.5; y = (double)floor_i(y) + 0.5; z = (double)floor_i(z) + 0.5; }
    d->tx = floor_i(x); d->ty = floor_i(y); d->tz = floor_i(z);
    hang_update_bb(e);
    e->isAirBorne = 1;
    return 1;
}

static void hang_set_facing(Entity *e, int hindex) {
    HangData *d = HGD(e);
    d->facing = hindex & 3;
    e->rotationYaw = e->prevRotationYaw = (float)(d->facing * 90);
    hang_update_bb(e);
}

static int hang_filter(Entity *o, void *ctx) { Entity *self = ctx; return o != self && o->kind == ENT_HANGING && !o->isDead; }

static int hang_valid_surface(Entity *e) {
    World *w = e->world;
    HangData *d = HGD(e);
    BoxList l = {0};
    world_get_collision_boxes(w, e, e->bb, &l);
    int n = l.count;
    free(l.boxes);
    if (n) return 0;
    if (is_knot(e)) {
        int id = BS_ID(world_get_state(w, d->tx, d->ty, d->tz));
        return id == ID_FENCE || id == ID_NETHER_BRICK_FENCE || (id >= 188 && id <= 192);
    }
    int i = hang_width(e) / 16 > 1 ? hang_width(e) / 16 : 1, j = hang_height(e) / 16 > 1 ? hang_height(e) / 16 : 1;
    Facing f = hindex_to_face(d->facing);
    int bx = d->tx - FACE_OFF[f][0], by = d->ty, bz = d->tz - FACE_OFF[f][2];
    Facing ccw = f == FACE_SOUTH ? FACE_EAST : f == FACE_WEST ? FACE_SOUTH : f == FACE_NORTH ? FACE_WEST : FACE_NORTH;
    for (int k = 0; k < i; k++)
        for (int m = 0; m < j; m++) {
            int kk = (i - 1) / -2, mm = (j - 1) / -2;
            int x = bx + FACE_OFF[ccw][0] * (k + kk), y = by + m + mm, z = bz + FACE_OFF[ccw][2] * (k + kk);
            BState s = world_get_state(w, x, y, z);
            const Material *mat = blk_material(s);
            int id = BS_ID(s);
            if (!mat->solid && !(id == ID_UNPOWERED_REPEATER || id == ID_POWERED_REPEATER || id == ID_UNPOWERED_COMPARATOR || id == ID_POWERED_COMPARATOR))
                return 0;
        }
    Entity *list[4];
    return world_entities_in_aabb(w, e, e->bb, hang_filter, e, list, 4) == 0;
}

static void hang_on_broken(Entity *e, Entity *breaker) {
    World *w = e->world;
    if (!gamerule_bool(w, "doEntityDrops", 1)) return;
    int creative = breaker && breaker->kind == ENT_PLAYER && breaker->player && breaker->player->is_creative;
    if (is_painting(e)) {
        entity_play_sound(e, "entity.painting.break", 1.0f, 1.0f);
        if (!creative) entity_drop_item(e, stack_make(321, 1, 0), 0.0f);
    } else if (is_frame(e)) {
        entity_play_sound(e, "entity.itemframe.break", 1.0f, 1.0f);
        HangData *d = HGD(e);
        /* [items] dropItemOrSelf: removeFrameFromMap takes the frame's marker off the map (MapData), for a creative
         * breaker and for the dropped copy - not when the drop roll fails */
        if (creative) { maps_frame_removed(w, &d->item, e->id); stack_free(&d->item); memset(&d->item, 0, sizeof d->item); return; }
        entity_drop_item(e, stack_make(389, 1, 0), 0.0f);
        if (!stack_empty(&d->item) && jr_next_float(R(e)) < d->drop_chance) {
            ItemStack it = d->item;
            maps_frame_removed(w, &it, e->id);
            memset(&d->item, 0, sizeof d->item);
            entity_drop_item(e, it, 0.0f);
        }
    } else {
        entity_play_sound(e, "entity.leashknot.break", 1.0f, 1.0f);
    }
}

/* [blocks] EntityHanging.move with a non-zero motion on the server: setDead, then onBroken(null) */
void hanging_broken_by_move(Entity *e) {
    entity_set_dead(e);
    hang_on_broken(e, NULL);
}

static void hang_tick(Entity *e) {
    HangData *d = HGD(e);
    e->prevPosX = e->posX; e->prevPosY = e->posY; e->prevPosZ = e->posZ;
    if (d->tick_counter++ == 100) {
        d->tick_counter = 0;
        if (!e->isDead && !hang_valid_surface(e)) {
            entity_set_dead(e);
            hang_on_broken(e, NULL);
        }
    }
}

static int hang_attack_from(Entity *e, const DamageSource *s, float amount) {
    (void)amount;
    if (entity_invulnerable_to(e, s)) return 0;
    if (is_frame(e) && !(s->flags & DS_EXPLOSION) && !stack_empty(&HGD(e)->item)) {
        HangData *d = HGD(e);
        int creative = s->source && s->source->kind == ENT_PLAYER && s->source->player && s->source->player->is_creative;
        int drops = gamerule_bool(e->world, "doEntityDrops", 1);
        if (drops && creative) maps_frame_removed(e->world, &d->item, e->id);   /* [items] removeFrameFromMap */
        if (!creative && drops && jr_next_float(R(e)) < d->drop_chance) {
            ItemStack it = d->item;
            maps_frame_removed(e->world, &it, e->id);
            memset(&d->item, 0, sizeof d->item);
            entity_drop_item(e, it, 0.0f);
        } else {
            stack_free(&d->item);
            memset(&d->item, 0, sizeof d->item);
        }
        entity_play_sound(e, "entity.itemframe.remove_item", 1.0f, 1.0f);
        return 1;
    }
    if (!e->isDead) {
        entity_set_dead(e);
        e->velocity_changed = 1;
        hang_on_broken(e, s->source);
    }
    return 1;
}
static int hang_hit_by_entity(Entity *e, Entity *attacker) {
    if (attacker->kind != ENT_PLAYER) return 0;
    DamageSource s = ds_player(attacker);
    hang_attack_from(e, &s, 0.0f);
    return 1;
}
/* EntityLeashKnot.getKnotForPosition */
static int knot_at_filter(Entity *e, void *ctx) {
    const int *p = ctx;
    if (e->isDead || e->kind != ENT_HANGING || !is_knot(e)) return 0;
    HangData *d = HGD(e);
    return d->tx == p[0] && d->ty == p[1] && d->tz == p[2];
}
Entity *leash_knot_at(World *w, int x, int y, int z) {
    Entity *list[1];
    int pos[3] = {x, y, z};
    AABB box = aabb(x - 1.0, y - 1.0, z - 1.0, x + 1.0, y + 1.0, z + 1.0);
    return world_entities_in_aabb(w, NULL, box, knot_at_filter, pos, list, 1) > 0 ? list[0] : NULL;
}

/* EntityLeashKnot.createKnot (forceSpawn: the knot is added even where a normal hanging entity would not fit) */
Entity *leash_knot_create(World *w, int x, int y, int z) {
    Entity *e = entity_create_by_name(w, "leash_knot");
    if (!e) return NULL;
    HangData *d = HGD(e);
    d->tx = x; d->ty = y; d->tz = z;
    entity_set_position(e, x + 0.5, y + 0.5, z + 0.5);
    hang_update_bb(e);
    world_add_entity(w, e);
    entity_play_sound(e, "entity.leashknot.place", 1.0f, 1.0f);
    return e;
}

static int hang_interact(Entity *e, Entity *player, int hand) {
    if (is_knot(e)) return leash_knot_interact(e, player);
    if (!is_frame(e)) return 0;
    HangData *d = HGD(e);
    ItemStack *st = living_slot(player, hand ? EQ_OFFHAND : EQ_MAINHAND);
    if (stack_empty(&d->item)) {
        if (!stack_empty(st)) {
            d->item = stack_copy(st);
            d->item.count = 1;
            d->rotation = 0;
            entity_play_sound(e, "entity.itemframe.add_item", 1.0f, 1.0f);
            shrink_unless_creative(player, st);
        }
    } else {
        entity_play_sound(e, "entity.itemframe.rotate_item", 1.0f, 1.0f);
        d->rotation = (d->rotation + 1) % 8;
    }
    return 1;
}

static void hang_construct(Entity *e) { HGD(e)->drop_chance = 1.0f; }
static void hang_free(Entity *e) { stack_free(&HGD(e)->item); }

static void hang_read(Entity *e, const Nbt *t) {
    HangData *d = HGD(e);
    if (is_knot(e)) {
        d->tx = floor_i(e->posX); d->ty = floor_i(e->posY); d->tz = floor_i(e->posZ);
        hang_update_bb(e);
        return;
    }
    d->tx = (int)nbt_int(t, "TileX", 0);
    d->ty = (int)nbt_int(t, "TileY", 0);
    d->tz = (int)nbt_int(t, "TileZ", 0);
    if (is_painting(e)) {
        const char *m = nbt_string(t, "Motive", "Kebab");
        d->art = 0;
        for (int i = 0; i < ART_COUNT; i++) if (!strcmp(ARTS[i].name, m)) d->art = i;
    }
    if (is_frame(e)) {
        const Nbt *it = nbt_get(t, "Item");
        if (it && it->count) {
            stack_free(&d->item);
            d->item = stack_from_nbt(it);
            d->rotation = (int)(nbt_int(t, "ItemRotation", 0) & 0xFF);
            if (nbt_has(t, "ItemDropChance")) d->drop_chance = nbt_float(t, "ItemDropChance", 1.0f);
        }
    }
    hang_set_facing(e, (int)(nbt_int(t, "Facing", 0) & 0xFF));
}
static void hang_write(Entity *e, Nbt *t) {
    HangData *d = HGD(e);
    if (is_knot(e)) return;
    if (is_painting(e)) nbt_set_string(t, "Motive", ARTS[d->art].name);
    if (is_frame(e) && !stack_empty(&d->item)) {
        nbt_add(t, stack_to_nbt(&d->item, "Item"));
        nbt_set_int(t, TAG_BYTE, "ItemRotation", (int8_t)d->rotation);
        nbt_set_double(t, TAG_FLOAT, "ItemDropChance", d->drop_chance);
    }
    nbt_set_int(t, TAG_BYTE, "Facing", (int8_t)d->facing);
    nbt_set_int(t, TAG_INT, "TileX", d->tx);
    nbt_set_int(t, TAG_INT, "TileY", d->ty);
    nbt_set_int(t, TAG_INT, "TileZ", d->tz);
}
static int hang_get_int(const Entity *e, const char *k, int *o) {
    HangData *d = HGD(e);
    if (!strcmp(k, "item_frame.rotation")) { *o = d->rotation; return 1; }
    if (!strcmp(k, "hanging.facing")) { *o = hindex_to_face(d->facing); return 1; }
    if (!strcmp(k, "hanging.hindex")) { *o = d->facing; return 1; }   /* EnumFacing.getHorizontalIndex (packets) */
    if (!strcmp(k, "hanging.x")) { *o = d->tx; return 1; }
    if (!strcmp(k, "hanging.y")) { *o = d->ty; return 1; }
    if (!strcmp(k, "hanging.z")) { *o = d->tz; return 1; }
    if (!strcmp(k, "painting.width")) { *o = ARTS[d->art].w; return 1; }
    if (!strcmp(k, "painting.height")) { *o = ARTS[d->art].h; return 1; }
    if (!strcmp(k, "painting.u")) { *o = ARTS[d->art].u; return 1; }
    if (!strcmp(k, "painting.v")) { *o = ARTS[d->art].v; return 1; }
    return 0;
}
static const char *hang_get_string(const Entity *e, const char *k) {
    if (!strcmp(k, "painting.art") && is_painting(e)) return ARTS[HGD(e)->art].name;
    return NULL;
}
static const ItemStack *hang_display(const Entity *e) { return &HGD(e)->item; }
static int hang_pushable(const Entity *e) { (void)e; return 0; }
static void hang_no_fall(Entity *e, float a, float b) { (void)e; (void)a; (void)b; }

static int hang_set_int(Entity *e, const char *k, int v) {
    if (!strcmp(k, "item_frame.rotation")) { HGD(e)->rotation = v & 7; return 1; }
    return 0;
}
static int hang_set_stack(Entity *e, const char *k, ItemStack st) {
    if (strcmp(k, "item_frame.item") || !is_frame(e)) return 0;
    stack_free(&HGD(e)->item);
    HGD(e)->item = st;
    return 1;
}
/* EntityLeashKnot.getEyeHeight is -0.0625; paintings and item frames keep Entity's height * 0.85 */
static float hang_eye(const Entity *e) { return is_knot(e) ? -0.0625f : e->height * 0.85f; }
const EntityVT HANGING_VT = {
    .construct = hang_construct, .tick = hang_tick, .free_data = hang_free, .attack_from = hang_attack_from,
    .hit_by_entity = hang_hit_by_entity, .process_interact = hang_interact, .read_nbt = hang_read, .write_nbt = hang_write,
    .get_int = hang_get_int, .get_string = hang_get_string, .set_int = hang_set_int, .set_stack = hang_set_stack, .display_item = hang_display, .can_be_collided_with = yes_collide,
    .can_be_pushed = hang_pushable, .fall = hang_no_fall, .eye_height = hang_eye,
};

/* ================================================================== armor stand */
typedef struct { int small, show_arms, no_baseplate, marker, disabled_slots; float pose[6][3]; int64_t last_punch; int custom_pose[6]; } StandData;
#define STD(e) DATA(e, StandData)
static const float DEFAULT_POSE[6][3] = {{0, 0, 0}, {0, 0, 0}, {-10, 0, -10}, {-15, 0, 10}, {-1, 0, -1}, {1, 0, 1}};
static const char *POSE_NAMES[6] = {"Head", "Body", "LeftArm", "RightArm", "LeftLeg", "RightLeg"};
static const char *POSE_KEYS[6] = {"head", "body", "left_arm", "right_arm", "left_leg", "right_leg"};

/* EntityArmorStand.setSize: 0.5 x 1.975 scaled by 0 for a marker, 0.5 for a small stand (isChild) and 1 otherwise
 * (Entity.setSize: a smaller box is re-centred, a larger one grows from its corner); onUpdate's marker change also sets
 * preventEntitySpawning = !marker. audit: re-centred the box after every change */
static void stand_update_size(Entity *e) {
    StandData *d = STD(e);
    float f = d->marker ? 0.0f : d->small ? 0.5f : 1.0f;
    entity_set_size(e, 0.5f * f, 1.975f * f);
    e->prevent_spawning = !d->marker;
    e->eyeHeight = entity_get_eye_height(e);
}
static void stand_construct(Entity *e) {
    StandData *d = STD(e);
    memcpy(d->pose, DEFAULT_POSE, sizeof d->pose);
    e->stepHeight = 0.0f;
    e->lv->experience_value = 0;
}
static void stand_tick(Entity *e) {
    living_tick(e);
    StandData *d = STD(e);
    (void)d;
}
/* EntityArmorStand.playParticles: WorldServer.spawnParticle(BLOCK_DUST, ..., 10, w / 4, h / 4, w / 4, 0.05, planks) */
static void stand_particles(Entity *e) {
    world_server_particles(e->world, PT_BLOCK_DUST, e->posX, e->posY + (double)e->height / 1.5, e->posZ, 10,
                           (double)(e->width / 4.0f), (double)(e->height / 4.0f), (double)(e->width / 4.0f), 0.05, ID_PLANKS);
}
/* EntityArmorStand.playBrokenSound: world.playSound(null, ...) (heard even from a silent stand) */
static void stand_broken_sound(Entity *e) {
    world_play_sound(e->world, NULL, e->posX, e->posY, e->posZ, "entity.armorstand.break", living_sound_category(e), 1.0f, 1.0f);
}
/* EntityArmorStand.dropContents: the break sound, then hands and armour as Block.spawnAsEntity one block up */
static void stand_drop_contents(Entity *e) {
    Living *lv = e->lv;
    int bx = floor_i(e->posX), by = floor_i(e->posY) + 1, bz = floor_i(e->posZ);
    stand_broken_sound(e);
    for (int i = 0; i < 2; i++) if (!stack_empty(&lv->hands[i])) { block_spawn_as_entity(e->world, bx, by, bz, lv->hands[i]); memset(&lv->hands[i], 0, sizeof(ItemStack)); }
    for (int i = 0; i < 4; i++) if (!stack_empty(&lv->armor[i])) { block_spawn_as_entity(e->world, bx, by, bz, lv->armor[i]); memset(&lv->armor[i], 0, sizeof(ItemStack)); }
}
/* EntityArmorStand.damageArmorStand */
static void stand_damage(Entity *e, float f) {
    float h = e->health - f;
    if (h <= 0.5f) { stand_drop_contents(e); entity_set_dead(e); }
    else living_set_health(e, h);
}
/* EntityArmorStand.attackEntityFrom: always false (a player's hit plays the no-damage sound); an invisible stand
 * (canInteract) cannot be hurt; arrows are removed and break it at once, player punches within 5 ticks break it
 * (dropBlock: the item, then the contents), a creative player's punch removes it. audit: the hit sound was played at
 * full volume here, arrows survived, invisible stands could be hurt and the drops used the entity drop position */
static int stand_attack_from(Entity *e, const DamageSource *s, float amount) {
    StandData *d = STD(e);
    World *w = e->world;
    (void)amount;
    if (w->is_remote || e->isDead) return 0;
    if (s->type == DMG_OUT_OF_WORLD) { entity_set_dead(e); return 0; }
    if (entity_invulnerable_to(e, s) || e->invisible || d->marker) return 0;
    if (s->flags & DS_EXPLOSION) { stand_drop_contents(e); entity_set_dead(e); return 0; }
    if (s->type == DMG_IN_FIRE) {
        if (entity_is_burning(e)) stand_damage(e, 0.15f);
        else entity_set_fire(e, 5);
        return 0;
    }
    if (s->type == DMG_ON_FIRE && e->health > 0.5f) { stand_damage(e, 4.0f); return 0; }
    int arrow = s->name && !strcmp(s->name, "arrow"), player = s->name && !strcmp(s->name, "player");
    if (!arrow && !player) return 0;
    if (s->immediate && s->immediate->kind == ENT_ARROW) entity_set_dead(s->immediate);
    if (s->source && s->source->kind == ENT_PLAYER && s->source->player && !s->source->player->allow_edit) return 0;
    if (ds_is_creative_player(s)) {
        stand_broken_sound(e);
        stand_particles(e);
        entity_set_dead(e);
        return 0;
    }
    int64_t now = w->info.total_time;
    if (now - d->last_punch <= 5 || arrow) {
        block_spawn_as_entity(w, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ), stack_make(416, 1, 0));   /* dropBlock */
        stand_drop_contents(e);
        stand_particles(e);
        entity_set_dead(e);
    } else {
        world_set_entity_state(e, 32);   /* client: the hit sound (0.3) */
        d->last_punch = now;
    }
    return 0;
}
/* EntityEquipmentSlot.getSlotIndex by EQ_* (main hand 0, off hand 5, feet 1, legs 2, chest 3, head 4): the bit of
 * DisabledSlots that locks the slot; + 8 forbids taking an item out, + 16 forbids putting one in */
static const int STAND_SLOT_INDEX[6] = {0, 5, 1, 2, 3, 4};
static int stand_disabled(const StandData *d, int slot) { return (d->disabled_slots & (1 << STAND_SLOT_INDEX[slot])) != 0; }
/* EntityArmorStand.getClickedSlot: the hit height (doubled for a small stand) picks feet / chest / legs / head when
 * that slot holds something, else the main hand */
static int stand_clicked_slot(Entity *e, double y) {
    int small = STD(e)->small;
    double d = small ? y * 2.0 : y;
    if (d >= 0.1 && d < 0.1 + (small ? 0.8 : 0.45) && !stack_empty(living_slot(e, EQ_FEET))) return EQ_FEET;
    if (d >= 0.9 + (small ? 0.3 : 0.0) && d < 0.9 + (small ? 1.0 : 0.7) && !stack_empty(living_slot(e, EQ_CHEST))) return EQ_CHEST;
    if (d >= 0.4 && d < 0.4 + (small ? 1.0 : 0.8) && !stack_empty(living_slot(e, EQ_LEGS))) return EQ_LEGS;
    if (d >= 1.6 && !stack_empty(living_slot(e, EQ_HEAD))) return EQ_HEAD;
    return EQ_MAINHAND;
}
/* EntityArmorStand.swapItem */
static void stand_swap(Entity *e, Entity *player, int slot, ItemStack *held) {
    StandData *d = STD(e);
    ItemStack *cur = living_slot(e, slot);
    int si = STAND_SLOT_INDEX[slot];
    if (!stack_empty(cur) && (d->disabled_slots & (1 << (si + 8)))) return;
    if (stack_empty(cur) && (d->disabled_slots & (1 << (si + 16)))) return;
    if (entity_is_creative(player) && stack_empty(cur) && !stack_empty(held)) {
        ItemStack c = stack_copy(held);
        c.count = 1;
        living_set_slot(e, slot, c);
        return;
    }
    if (!stack_empty(held) && held->count > 1) {
        if (!stack_empty(cur)) return;
        ItemStack c = stack_copy(held);
        c.count = 1;
        living_set_slot(e, slot, c);
        held->count--;
        return;
    }
    ItemStack old = *cur;
    memset(cur, 0, sizeof *cur);
    living_set_slot(e, slot, *held);   /* setItemStackToSlot(slot, held) */
    *held = old;                       /* player.setHeldItem(hand, old) */
}
/* EntityArmorStand.applyPlayerInteraction, reached by CPacketUseEntity INTERACT_AT only (the stand has no
 * processInitialInteract: the INTERACT that follows a PASS is the name tag's interactWithEntity). hit is the packet's
 * hit vector, relative to the stand's position. 1 SUCCESS, 0 PASS / FAIL.
 * audit: DisabledSlots was tested against the EQ_* order and its +8 / +16 bits were ignored, a name tag was swallowed,
 * an empty hand picked the off hand when the main hand was empty, and the small stand used the large heights */
static int stand_interact(Entity *e, Entity *player, Vec3d hit, int hand) {
    StandData *d = STD(e);
    ItemStack *held = living_slot(player, hand ? EQ_OFFHAND : EQ_MAINHAND);
    if (d->marker || (!stack_empty(held) && held->id == 421)) return 0;             /* PASS: name tags name it */
    if (e->world->is_remote || (player->player && player->player->game_type == 3)) return 1;
    int item_slot = living_slot_for_item(held);
    if (stack_empty(held)) {
        int clicked = stand_clicked_slot(e, hit.y);
        int slot = stand_disabled(d, clicked) ? item_slot : clicked;
        if (!stack_empty(living_slot(e, slot))) stand_swap(e, player, slot, held);
    } else {
        if (stand_disabled(d, item_slot)) return 0;                                    /* FAIL */
        if ((item_slot == EQ_MAINHAND || item_slot == EQ_OFFHAND) && !d->show_arms) return 0;
        stand_swap(e, player, item_slot, held);
    }
    return 1;
}
/* EntityArmorStand.setItemStackToSlot: playEquipSound (the armour material's sound, the elytra's, else generic) */
static void stand_on_set_slot(Entity *e, int slot, const ItemStack *st) {
    (void)slot;
    if (stack_empty(st)) return;
    static const char *const MAT[5] = {"item.armor.equip_leather", "item.armor.equip_chain", "item.armor.equip_iron",
                                       "item.armor.equip_diamond", "item.armor.equip_gold"};
    const char *snd = "item.armor.equip_generic";
    if (st->id >= 298 && st->id <= 317) snd = MAT[(st->id - 298) / 4];
    else if (st->id == 443) snd = "item.armor.equip_elytra";
    entity_play_sound(e, snd, 1.0f, 1.0f);
}
static void stand_read(Entity *e, const Nbt *t) {
    StandData *d = STD(e);
    Living *lv = e->lv;
    const Nbt *ai = nbt_get(t, "ArmorItems");
    for (int i = 0; ai && i < ai->count && i < 4; i++) { stack_free(&lv->armor[i]); lv->armor[i] = stack_from_nbt(ai->children[i]); }
    const Nbt *hi = nbt_get(t, "HandItems");
    for (int i = 0; hi && i < hi->count && i < 2; i++) { stack_free(&lv->hands[i]); lv->hands[i] = stack_from_nbt(hi->children[i]); }
    e->invisible = nbt_int(t, "Invisible", 0) != 0;
    d->small = nbt_int(t, "Small", 0) != 0;
    d->show_arms = nbt_int(t, "ShowArms", 0) != 0;
    d->disabled_slots = (int)nbt_int(t, "DisabledSlots", 0);
    d->no_baseplate = nbt_int(t, "NoBasePlate", 0) != 0;
    d->marker = nbt_int(t, "Marker", 0) != 0;
    e->noClip = e->no_gravity;
    const Nbt *pose = nbt_get(t, "Pose");
    for (int i = 0; pose && i < 6; i++) {
        const Nbt *p = nbt_get(pose, POSE_NAMES[i]);
        if (p && p->type == TAG_LIST && p->count == 3) {
            for (int k = 0; k < 3; k++) d->pose[i][k] = (float)p->children[k]->v.d;
        }
    }
    stand_update_size(e);
}
static void stand_write(Entity *e, Nbt *t) {
    StandData *d = STD(e);
    Living *lv = e->lv;
    Nbt *ai = nbt_list("ArmorItems", TAG_COMPOUND);
    for (int i = 0; i < 4; i++) nbt_add(ai, stack_empty(&lv->armor[i]) ? nbt_new(TAG_COMPOUND, NULL) : stack_to_nbt(&lv->armor[i], NULL));
    nbt_add(t, ai);
    Nbt *hi = nbt_list("HandItems", TAG_COMPOUND);
    for (int i = 0; i < 2; i++) nbt_add(hi, stack_empty(&lv->hands[i]) ? nbt_new(TAG_COMPOUND, NULL) : stack_to_nbt(&lv->hands[i], NULL));
    nbt_add(t, hi);
    nbt_set_int(t, TAG_BYTE, "Invisible", e->invisible);
    nbt_set_int(t, TAG_BYTE, "Small", d->small);
    nbt_set_int(t, TAG_BYTE, "ShowArms", d->show_arms);
    nbt_set_int(t, TAG_INT, "DisabledSlots", d->disabled_slots);
    nbt_set_int(t, TAG_BYTE, "NoBasePlate", d->no_baseplate);
    if (d->marker) nbt_set_int(t, TAG_BYTE, "Marker", 1);
    Nbt *pose = nbt_new(TAG_COMPOUND, "Pose");
    for (int i = 0; i < 6; i++) {
        if (d->pose[i][0] == DEFAULT_POSE[i][0] && d->pose[i][1] == DEFAULT_POSE[i][1] && d->pose[i][2] == DEFAULT_POSE[i][2]) continue;
        Nbt *l = nbt_list(POSE_NAMES[i], TAG_FLOAT);
        for (int k = 0; k < 3; k++) { Nbt *f = nbt_new(TAG_FLOAT, NULL); f->v.d = d->pose[i][k]; nbt_add(l, f); }
        nbt_add(pose, l);
    }
    nbt_add(t, pose);
}
static int stand_get_int(const Entity *e, const char *k, int *o) {
    StandData *d = STD(e);
    if (!strcmp(k, "armor_stand.small")) { *o = d->small; return 1; }
    if (!strcmp(k, "armor_stand.show_arms")) { *o = d->show_arms; return 1; }
    if (!strcmp(k, "armor_stand.no_baseplate")) { *o = d->no_baseplate; return 1; }
    if (!strcmp(k, "armor_stand.marker")) { *o = d->marker; return 1; }
    if (!strcmp(k, "armor_stand.last_hit")) { *o = (int)d->last_punch; return 1; }   /* punchCooldown: the hit wobble */
    return 0;
}
/* EntityArmorStand.handleStatusUpdate(32) on a client: punchCooldown = the world time (the sound is played by
 * world_set_entity_state) */
void armor_stand_handle_status(Entity *e, int state) {
    if (state != 32 || !e->world || !e->world->is_remote || !entity_is_type(e, "armor_stand") || !e->data) return;
    STD(e)->last_punch = e->world->info.total_time;
}
static int stand_get_float(const Entity *e, const char *k, float *o) {
    if (strncmp(k, "armor_stand.", 12)) return 0;
    const char *p = k + 12;
    for (int i = 0; i < 6; i++) {
        size_t n = strlen(POSE_KEYS[i]);
        if (strncmp(p, POSE_KEYS[i], n) || p[n] != '.') continue;
        char c = p[n + 1];
        int axis = c == 'x' ? 0 : c == 'y' ? 1 : c == 'z' ? 2 : -1;
        if (axis < 0) return 0;
        *o = STD(e)->pose[i][axis];
        return 1;
    }
    return 0;
}
static int stand_pushable(const Entity *e) { (void)e; return 0; }
static int stand_collidable(const Entity *e) { return !e->isDead && !STD(e)->marker; }
static void stand_no_collide(Entity *e, Entity *o) { (void)e; (void)o; }
static const char *stand_hurt(Entity *e, const DamageSource *s) { (void)e; (void)s; return "entity.armorstand.hit"; }
static const char *stand_death(Entity *e) { (void)e; return "entity.armorstand.break"; }
static void stand_fall(Entity *e, float d, float m) { (void)e; (void)d; (void)m; }
static int stand_potion_ok(Entity *e, int p) { (void)e; (void)p; return 1; }
/* EntityArmorStand.getEyeHeight: isChild (small) ? height * 0.5 : height * 0.9 (0 for a marker) */
static float stand_eye(const Entity *e) { return STD(e)->small ? e->height * 0.5f : e->height * 0.9f; }
/* EntityArmorStand.onStruckByLightning is empty in 1.12: the stand is not broken (and not set on fire) */
static void stand_lightning(Entity *e, Entity *b) { (void)e; (void)b; }
/* EntityArmorStand.getYOffset: 0 for a marker, else 0.1f (seat offset when riding) */
static double stand_y_offset(Entity *e) { return STD(e)->marker ? 0.0 : (double)0.1f; }

static int stand_set_int(Entity *e, const char *k, int v) {
    StandData *d = STD(e);
    int *f = !strcmp(k, "armor_stand.small") ? &d->small : !strcmp(k, "armor_stand.show_arms") ? &d->show_arms
           : !strcmp(k, "armor_stand.no_baseplate") ? &d->no_baseplate : !strcmp(k, "armor_stand.marker") ? &d->marker : NULL;
    if (!f) return 0;
    if (*f != (v != 0)) { *f = v != 0; if (f == &d->small || f == &d->marker) stand_update_size(e); }
    return 1;
}
static int stand_set_float(Entity *e, const char *k, float v) {
    if (strncmp(k, "armor_stand.", 12)) return 0;
    const char *p = k + 12;
    for (int i = 0; i < 6; i++) {
        size_t n = strlen(POSE_KEYS[i]);
        if (strncmp(p, POSE_KEYS[i], n) || p[n] != '.') continue;
        char c = p[n + 1];
        int axis = c == 'x' ? 0 : c == 'y' ? 1 : c == 'z' ? 2 : -1;
        if (axis < 0 || p[n + 2]) return 0;
        STD(e)->pose[i][axis] = v;
        return 1;
    }
    return 0;
}
const EntityVT ARMOR_STAND_VT = {
    .construct = stand_construct, .tick = stand_tick, .attack_from = stand_attack_from, .apply_player_interaction = stand_interact,
    .read_nbt = stand_read, .write_nbt = stand_write, .get_int = stand_get_int, .get_float = stand_get_float, .set_int = stand_set_int, .set_float = stand_set_float,
    .can_be_pushed = stand_pushable, .can_be_collided_with = stand_collidable, .apply_collision = stand_no_collide,
    .hurt_sound = stand_hurt, .death_sound = stand_death, .fall = stand_fall, .is_potion_applicable = stand_potion_ok,
    .eye_height = stand_eye, .on_struck_by_lightning = stand_lightning, .y_offset = stand_y_offset,
    .on_set_slot = stand_on_set_slot,
};

/* ================================================================== fireworks */
typedef struct { int life, lifetime; ItemStack item; Entity *boosted; int boosted_id; } FireworkData;
#define FWD(e) DATA(e, FireworkData)

static int firework_explosions(const Entity *e) {
    const ItemStack *st = &FWD(e)->item;
    if (stack_empty(st) || !st->tag) return 0;
    const Nbt *fw = nbt_get(st->tag, "Fireworks");
    const Nbt *ex = fw ? nbt_get(fw, "Explosions") : NULL;
    return ex ? ex->count : 0;
}

/* EntityFireworkRocket.handleStatusUpdate(17): World.makeFireworks with the item's Fireworks compound (audit: called
 * from world_set_entity_state, entity_living.c) */
void firework_status_explode(Entity *e) {
    const ItemStack *st = &FWD(e)->item;
    const Nbt *fw = !stack_empty(st) && st->tag ? nbt_get(st->tag, "Fireworks") : NULL;
    particles_firework(e->world, e->posX, e->posY, e->posZ, e->motionX, e->motionY, e->motionZ, fw);
}

Entity *firework_create(World *w, double x, double y, double z, const ItemStack *st) {
    Entity *e = entity_create_by_name(w, "fireworks_rocket");
    if (!e) return NULL;
    FireworkData *d = FWD(e);
    entity_set_position(e, x, y, z);
    int flight = 1;
    if (st && !stack_empty(st)) {
        d->item = stack_copy(st);
        const Nbt *fw = st->tag ? nbt_get(st->tag, "Fireworks") : NULL;
        if (fw) flight += (int)(int8_t)nbt_int(fw, "Flight", 0);
    }
    e->motionX = jr_next_gaussian(R(e)) * 0.001;
    e->motionZ = jr_next_gaussian(R(e)) * 0.001;
    e->motionY = 0.05;
    int rv0 = jr_next_int_n(R(e), 6);
    int rv1 = jr_next_int_n(R(e), 7);
    d->lifetime = 10 * flight + rv0 + rv1;
    return e;
}
static int fw_living(Entity *o, void *ctx) { (void)ctx; return entity_is_living(o) && entity_is_alive(o); }
/* EntityFireworkRocket.onUpdate, on both sides: a client ticks its copy too (entity_net.c), and for a rocket attached
 * to the client's own player it is the client's push that moves it, since that player's motion is the client's. The
 * sparks are the client's, the launch sound, the explosion and the death the server's. */
static void firework_tick(Entity *e) {
    FireworkData *d = FWD(e);
    World *w = e->world;
    e->lastTickPosX = e->posX; e->lastTickPosY = e->posY; e->lastTickPosZ = e->posZ;
    if (w->is_remote) {
        /* Entity.onEntityUpdate, the parts a client copy needs */
        e->prevPosX = e->posX; e->prevPosY = e->posY; e->prevPosZ = e->posZ;
        e->prevRotationPitch = e->rotationPitch; e->prevRotationYaw = e->rotationYaw;
    } else {
        entity_base_update(e);
    }
    if (d->boosted_id > 0) {
        /* attached rocket: rides the elytra flier and pushes it along its look vector */
        if (!d->boosted) {
            Entity *o = world_entity_by_id(w, d->boosted_id);
            if (o && entity_is_living(o)) d->boosted = o;
        }
        if (d->boosted) {
            if (entity_is_elytra_flying(d->boosted)) {
                Vec3d look = entity_look(d->boosted, 1.0f);
                d->boosted->motionX += look.x * 0.1 + (look.x * 1.5 - d->boosted->motionX) * 0.5;
                d->boosted->motionY += look.y * 0.1 + (look.y * 1.5 - d->boosted->motionY) * 0.5;
                d->boosted->motionZ += look.z * 0.1 + (look.z * 1.5 - d->boosted->motionZ) * 0.5;
            }
            entity_set_position(e, d->boosted->posX, d->boosted->posY, d->boosted->posZ);
            e->motionX = d->boosted->motionX; e->motionY = d->boosted->motionY; e->motionZ = d->boosted->motionZ;
        }
    } else {
        e->motionX *= 1.15;
        e->motionZ *= 1.15;
        e->motionY += 0.04;
        entity_move(e, 0, e->motionX, e->motionY, e->motionZ);
    }
    float f = (float)sqrt(e->motionX * e->motionX + e->motionZ * e->motionZ);
    e->rotationYaw = (float)(atan2(e->motionX, e->motionZ) * 57.29577951308232);
    e->rotationPitch = (float)(atan2(e->motionY, (double)f) * 57.29577951308232);
    while (e->rotationPitch - e->prevRotationPitch < -180.0f) e->prevRotationPitch -= 360.0f;
    while (e->rotationPitch - e->prevRotationPitch >= 180.0f) e->prevRotationPitch += 360.0f;
    while (e->rotationYaw - e->prevRotationYaw < -180.0f) e->prevRotationYaw -= 360.0f;
    while (e->rotationYaw - e->prevRotationYaw >= 180.0f) e->prevRotationYaw += 360.0f;
    e->rotationPitch = e->prevRotationPitch + (e->rotationPitch - e->prevRotationPitch) * 0.2f;
    e->rotationYaw = e->prevRotationYaw + (e->rotationYaw - e->prevRotationYaw) * 0.2f;
    /* World.playSound(null, ...): heard from the server's rocket (a WorldClient plays nothing for a null player) */
    if (d->life == 0 && !e->silent && !w->is_remote)
        world_play_sound(w, NULL, e->posX, e->posY, e->posZ, "entity.firework.launch", SC_AMBIENT, 3.0f, 1.0f);
    d->life++;
    if (w->is_remote && d->life % 2 < 2) {
        double rv0 = jr_next_gaussian(R(e));
        double rv1 = jr_next_gaussian(R(e));
        world_spawn_particle(w, PT_FIREWORKS_SPARK, e->posX, e->posY - 0.3, e->posZ, rv0 * 0.05, -e->motionY * 0.5,
                             rv1 * 0.05, 0);
    }
    if (!w->is_remote && d->life > d->lifetime) {
        world_set_entity_state(e, 17);
        int n = firework_explosions(e);
        if (n > 0) {
            float dmg = 5.0f + (float)(n * 2);
            if (d->boosted && entity_is_alive(d->boosted)) {
                DamageSource bs = ds_generic(DMG_FIREWORKS);
                bs.name = "fireworks"; bs.flags |= DS_EXPLOSION;
                entity_attack_from(d->boosted, &bs, dmg);
            }
            Entity *local[32], **list;
            int c;
            list = world_entities_in_aabb_alloc(w, e, aabb_grow(e->bb, 5.0, 5.0, 5.0), fw_living, NULL, local, 32, &c);
            for (int i = 0; i < c; i++) {
                Entity *t = list[i];
                if (t == d->boosted || entity_dist_sq(e, t) > 25.0) continue;
                Vec3d from = v3d(e->posX, e->posY, e->posZ);
                int blocked = 0;
                for (int k = 0; k < 2; k++) {
                    Vec3d to = v3d(t->posX, t->posY + (double)t->height * 0.5 * k, t->posZ);
                    RayHit h = world_ray_trace(w, from, to, 0, 1, 0);
                    if (h.type == HIT_MISS) { blocked = 0; break; }
                    blocked = 1;
                }
                if (blocked) continue;
                float f2 = dmg * (float)sqrt((5.0 - sqrt(entity_dist_sq(e, t))) / 5.0);
                DamageSource s = ds_generic(DMG_FIREWORKS);
                s.name = "fireworks"; s.flags |= DS_EXPLOSION;
                entity_attack_from(t, &s, f2);
            }
            if (list != local) free(list);
        }
        entity_set_dead(e);
    }
}
static void firework_free(Entity *e) { stack_free(&FWD(e)->item); }
static void firework_read(Entity *e, const Nbt *t) {
    FireworkData *d = FWD(e);
    d->life = (int)nbt_int(t, "Life", 0);
    d->lifetime = (int)nbt_int(t, "LifeTime", 0);
    const Nbt *it = nbt_get(t, "FireworksItem");
    if (it) { stack_free(&d->item); d->item = stack_from_nbt(it); }
}
static void firework_write(Entity *e, Nbt *t) {
    FireworkData *d = FWD(e);
    nbt_set_int(t, TAG_INT, "Life", d->life);
    nbt_set_int(t, TAG_INT, "LifeTime", d->lifetime);
    if (!stack_empty(&d->item)) nbt_add(t, stack_to_nbt(&d->item, "FireworksItem"));
}
static int firework_get_int(const Entity *e, const char *k, int *o) {
    if (!strcmp(k, "firework.life")) { *o = FWD(e)->life; return 1; }
    if (!strcmp(k, "firework.lifetime")) { *o = FWD(e)->lifetime; return 1; }
    if (!strcmp(k, "firework.boosted_id")) { *o = FWD(e)->boosted_id; return 1; }
    return 0;
}
static int firework_set_int(Entity *e, const char *k, int v) {
    if (strcmp(k, "firework.boosted_id")) return 0;
    FWD(e)->boosted_id = v; FWD(e)->boosted = NULL;
    return 1;
}
static void firework_forget(Entity *e, Entity *gone) { if (FWD(e)->boosted == gone) { FWD(e)->boosted = NULL; FWD(e)->boosted_id = 0; } }

/* ItemFirework.onItemRightClick while elytra flying */
int entity_firework_boost(World *w, Entity *player, const ItemStack *stack) {
    if (!entity_is_elytra_flying(player)) return 0;
    Entity *e = firework_create(w, player->posX, player->posY, player->posZ, stack);
    if (!e) return 0;
    FWD(e)->boosted = player;
    FWD(e)->boosted_id = player->id;
    world_add_entity(w, e);
    return 1;
}
static const ItemStack *firework_display(const Entity *e) { return &FWD(e)->item; }
static int firework_set_stack(Entity *e, const char *k, ItemStack st) {
    if (strcmp(k, "firework.item")) return 0;
    stack_free(&FWD(e)->item);
    FWD(e)->item = st;
    return 1;
}
const EntityVT FIREWORK_VT = {
    .tick = firework_tick, .free_data = firework_free, .read_nbt = firework_read, .write_nbt = firework_write,
    .get_int = firework_get_int, .set_int = firework_set_int, .forget = firework_forget, .display_item = firework_display,
    .set_stack = firework_set_stack, .can_be_collided_with = no_collide,
};

/* ================================================================== end crystal */
typedef struct { int inner_rotation, show_bottom, has_beam, bx, by, bz; } CrystalData;
#define CRY(e) DATA(e, CrystalData)

static void crystal_construct(Entity *e) {
    CRY(e)->show_bottom = 1;
    CRY(e)->inner_rotation = jr_next_int_n(R(e), 100000);
    e->prevent_spawning = 1;
}
/* EntityEnderCrystal.onUpdate: innerRotation (the renderer's spin and bob) advances on both sides; the fire under
 * an End crystal is placed by the server only. Also the client tick (entity_net.c). */
static void crystal_tick(Entity *e) {
    e->prevPosX = e->posX; e->prevPosY = e->posY; e->prevPosZ = e->posZ;
    CRY(e)->inner_rotation++;
    if (!e->world->is_remote && e->world->dimension == 1) {
        int x = floor_i(e->posX), y = floor_i(e->posY), z = floor_i(e->posZ);
        if (BS_ID(world_get_state(e->world, x, y, z)) != ID_FIRE) world_set_state(e->world, x, y, z, block_by_id(ID_FIRE)->default_state, 3);
    }
}
static int crystal_attack_from(Entity *e, const DamageSource *s, float amount) {
    (void)amount;
    if (entity_invulnerable_to(e, s)) return 0;
    if (s->source && entity_is_type(s->source, "ender_dragon")) return 0;
    if (!e->isDead) {
        entity_set_dead(e);
        if (!(s->flags & DS_EXPLOSION)) world_new_explosion(e->world, NULL, e->posX, e->posY, e->posZ, 6.0f, 0, 1);
        dragon_fight_on_crystal_destroyed(e, s);      /* EntityEnderCrystal.onCrystalDestroyed */
    }
    return 1;
}
static void crystal_read(Entity *e, const Nbt *t) {
    CrystalData *d = CRY(e);
    const Nbt *b = nbt_get(t, "BeamTarget");
    if (b) { d->has_beam = 1; d->bx = (int)nbt_int(b, "X", 0); d->by = (int)nbt_int(b, "Y", 0); d->bz = (int)nbt_int(b, "Z", 0); }
    if (nbt_has(t, "ShowBottom")) d->show_bottom = nbt_int(t, "ShowBottom", 1) != 0;
}
static void crystal_write(Entity *e, Nbt *t) {
    CrystalData *d = CRY(e);
    if (d->has_beam) {
        Nbt *b = nbt_new(TAG_COMPOUND, "BeamTarget");
        nbt_set_int(b, TAG_INT, "X", d->bx); nbt_set_int(b, TAG_INT, "Y", d->by); nbt_set_int(b, TAG_INT, "Z", d->bz);
        nbt_add(t, b);
    }
    nbt_set_int(t, TAG_BYTE, "ShowBottom", d->show_bottom);
}
static int crystal_get_int(const Entity *e, const char *k, int *o) {
    if (!strcmp(k, "end_crystal.show_bottom")) { *o = CRY(e)->show_bottom; return 1; }
    if (!strcmp(k, "end_crystal.inner_rotation")) { *o = CRY(e)->inner_rotation; return 1; }
    /* beam target, read by render_misc.c and written by dragon_fight.c during the respawn sequence */
    if (!strcmp(k, "end_crystal.has_beam")) { *o = CRY(e)->has_beam; return 1; }
    if (!strcmp(k, "end_crystal.beam_x")) { *o = CRY(e)->bx; return 1; }
    if (!strcmp(k, "end_crystal.beam_y")) { *o = CRY(e)->by; return 1; }
    if (!strcmp(k, "end_crystal.beam_z")) { *o = CRY(e)->bz; return 1; }
    return 0;
}
static int crystal_set_int(Entity *e, const char *k, int v) {
    if (!strcmp(k, "end_crystal.show_bottom")) { CRY(e)->show_bottom = v != 0; return 1; }
    if (!strcmp(k, "end_crystal.has_beam")) { CRY(e)->has_beam = v != 0; return 1; }
    if (!strcmp(k, "end_crystal.beam_x")) { CRY(e)->bx = v; return 1; }
    if (!strcmp(k, "end_crystal.beam_y")) { CRY(e)->by = v; return 1; }
    if (!strcmp(k, "end_crystal.beam_z")) { CRY(e)->bz = v; return 1; }
    return 0;
}
const EntityVT CRYSTAL_VT = {
    .construct = crystal_construct, .tick = crystal_tick, .client_tick = crystal_tick, .attack_from = crystal_attack_from,
    .read_nbt = crystal_read,
    .write_nbt = crystal_write, .get_int = crystal_get_int, .set_int = crystal_set_int, .can_be_collided_with = yes_collide,
};

/* ================================================================== eye of ender (flies up, then drops or shatters) */
typedef struct { int despawn_timer, shatter_or_drop; double tx, ty, tz; } EyeData;
#define EYD(e) DATA(e, EyeData)
/* EntityEnderEye.onUpdate's trail, both sides (the server's shows nothing, but its Random moves as vanilla's): four
 * bubbles in water, else a portal particle behind the eye; the client's copy calls it from entity_net.c */
void ender_eye_trail(Entity *e) {
    if (e->inWater) {
        for (int i = 0; i < 4; i++)
            world_spawn_particle(e->world, PT_WATER_BUBBLE, e->posX - e->motionX * 0.25, e->posY - e->motionY * 0.25, e->posZ - e->motionZ * 0.25,
                                 e->motionX, e->motionY, e->motionZ, 0);
        return;
    }
    double rv0 = jr_next_double(R(e));
    double rv1 = jr_next_double(R(e));
    world_spawn_particle(e->world, PT_PORTAL, e->posX - e->motionX * 0.25 + rv0 * 0.6 - 0.3, e->posY - e->motionY * 0.25 - 0.5,
                         e->posZ - e->motionZ * 0.25 + rv1 * 0.6 - 0.3, e->motionX, e->motionY, e->motionZ, 0);
}

static void eye_tick(Entity *e) {
    EyeData *d = EYD(e);
    e->lastTickPosX = e->posX; e->lastTickPosY = e->posY; e->lastTickPosZ = e->posZ;
    entity_base_update(e);
    e->posX += e->motionX; e->posY += e->motionY; e->posZ += e->motionZ;
    float f = (float)sqrt(e->motionX * e->motionX + e->motionZ * e->motionZ);
    e->rotationYaw = (float)(atan2(e->motionX, e->motionZ) * 57.29577951308232);
    e->rotationPitch = (float)(atan2(e->motionY, (double)f) * 57.29577951308232);
    double dx = d->tx - e->posX, dz = d->tz - e->posZ;
    float f1 = (float)sqrt(dx * dx + dz * dz);
    float f2 = (float)atan2(dz, dx);
    double d0 = (double)f + (double)(f1 - f) * 0.0025;
    if (f1 < 1.0f) { d0 *= 0.8; e->motionY *= 0.8; }
    e->motionX = cos((double)f2) * d0;
    e->motionZ = sin((double)f2) * d0;
    e->motionY += (e->posY < d->ty ? 1.0 - e->motionY : -1.0 - e->motionY) * 0.014999999664723873;
    ender_eye_trail(e);
    entity_set_position(e, e->posX, e->posY, e->posZ);
    if (++d->despawn_timer > 80) {
        entity_play_sound(e, "entity.endereye.death", 1.0f, 1.0f);
        entity_set_dead(e);
        if (d->shatter_or_drop) entity_spawn_item(e->world, e->posX, e->posY, e->posZ, stack_make(381, 1, 0));
        else world_play_event(e->world, NULL, 2003, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ), 0);
    }
}
/* EntityEnderEye.moveTowards - the only part of EyeData the eye-of-ender item needs (projectiles.c). */
void ender_eye_move_towards(Entity *e, int x, int y, int z) {
    EyeData *d = EYD(e);
    double dx = (double)x - e->posX, dz = (double)z - e->posZ;
    float f = mhf_sqrt(dx * dx + dz * dz);
    if (f > 12.0f) {
        d->tx = e->posX + dx / (double)f * 12.0;
        d->tz = e->posZ + dz / (double)f * 12.0;
        d->ty = e->posY + 8.0;
    } else {
        d->tx = (double)x;
        d->ty = (double)y;
        d->tz = (double)z;
    }
    d->despawn_timer = 0;
    d->shatter_or_drop = jr_next_int_n(R(e), 5) > 0;
}

const EntityVT EYE_VT = { .tick = eye_tick, .can_be_collided_with = no_collide };

/* ================================================================== items used on blocks */
static int is_air_or_replaceable(World *w, int x, int y, int z) {
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    return b->id == 0 || (b->cls->is_replaceable && b->cls->is_replaceable(b, w, x, y, z));
}
static int any_entity(Entity *o, void *ctx) { (void)ctx; return !o->isDead; }

/* ItemMonsterPlacer.spawnCreature(world, getNamedIdFrom(stack), x, y, z) followed by the part onItemUse and
 * onItemRightClick share: the stack's display name (hasDisplayName), then applyItemEntityDataToEntity. NULL - nothing
 * spawned - for a stack naming no id with an egg (EntityList.ENTITY_EGGS) that makes an EntityLiving. */
static Entity *spawn_egg_creature(World *w, ItemStack *stack, double x, double y, double z) {
    const Nbt *et = stack->tag ? nbt_get(stack->tag, "EntityTag") : NULL;
    const char *name = et ? nbt_string(et, "id", NULL) : NULL;
    const EntityType *t = name ? entity_type_by_resource(name) : NULL;   /* ItemMonsterPlacer.getNamedIdFrom */
    if (!t || (t->flags & ETF_UNKNOWN) || !(t->flags & ETF_LIVING) || !(t->egg_primary || t->egg_secondary) || !t->vt) return NULL;
    Entity *e = entity_create(w, t);
    if (!e) return NULL;
    float yaw = wrapf(jr_next_float(&w->rand) * 360.0f);
    entity_set_location_and_angles(e, x, y, z, yaw, 0.0f);
    if (e->lv) { e->rotationYawHead = yaw; e->renderYawOffset = yaw; }
    entity_after_spawn_init(e);
    world_add_entity(w, e);
    if (e->lv) living_play_living_sound(e);
    /* then the stack's display name, then applyItemEntityDataToEntity: EntityTag merged over the entity's own NBT
     * (NBTTagCompound.merge, nested compounds merged) and read back; the tag's UUID wins.
     * audit: the name was applied after the tag, the living sound came last, a named egg made the mob persistent */
    apply_custom_name_from_stack(e, stack);
    if (et && et->count > 1) {
        Nbt *cur = entity_to_nbt(e, NULL);
        if (cur) {
            nbt_merge_compound(cur, et);
            nbt_set_string(cur, "id", e->type->name);
            nbt_remove(cur, "Passengers");
            Entity *ne = entity_create_from_nbt(w, cur, 1);
            nbt_free(cur);
            if (ne) { e->isDead = 1; e = ne; }   /* the replaced object leaves the world with no death */
        }
    }
    return e;
}

/* MobSpawnerBaseLogic.setEntityId(getNamedIdFrom(stack)): the spawner's next entity becomes the egg's id, as a
 * ResourceLocation (lower case, "minecraft:" when it names no domain); an egg without an id changes nothing.
 * [adv] Whether SpawnPotentials changes along is the logic's business (tile_tick.c tile_spawner_set_entity_id): it
 * does where spawnData is one of potentialSpawns' entries or the list is empty, and not where spawnData is an
 * object of its own, which the next resetTimer replaces with a potential again. */
void tile_spawner_set_entity_id(World *w, int x, int y, int z, const char *rl);   /* tile_tick.c (tile_tick.h) */
static void spawner_set_entity_id(World *w, int x, int y, int z, const ItemStack *stack) {
    Nbt *te = tile_get(w, x, y, z);
    const Nbt *et = stack->tag ? nbt_get(stack->tag, "EntityTag") : NULL;
    const char *name = et && et->type == TAG_COMPOUND ? nbt_string(et, "id", NULL) : NULL;
    if (!te || !name) return;
    char rl[128];
    snprintf(rl, sizeof rl, strchr(name, ':') ? "%s" : "minecraft:%s", name);
    for (char *c = rl; *c; c++) if (*c >= 'A' && *c <= 'Z') *c = (char)(*c - 'A' + 'a');
    tile_spawner_set_entity_id(w, x, y, z, rl);   /* TileEntity.markDirty too */
    BState s = world_get_state(w, x, y, z);   /* World.notifyBlockUpdate(pos, state, state, 3): the tile goes to clients */
    if (w->on_block_change) w->on_block_change(w->listener_ctx, x, y, z, s, s, 3);
}

/* ItemMonsterPlacer.onItemRightClick: an egg aimed at a liquid (Item.rayTrace with liquids) spawns the mob in the
 * middle of that block. PASS on a client, for no block hit or a block that is not BlockLiquid, and when nothing
 * spawned; FAIL outside the world border or where the player may not edit. */
int spawn_egg_right_click(World *w, Entity *player, ItemStack *stack) {
    if (!w || !player || stack_empty(stack) || w->is_remote) return 0;
    RayHit player_ray_trace_liquid(Entity *player, int stop_on_liquid);   /* glue.c: Item.rayTrace */
    RayHit h = player_ray_trace_liquid(player, 1);
    if (h.type != HIT_BLOCK) return 0;
    int bid = BS_ID(world_get_state(w, h.x, h.y, h.z));
    if (bid < 8 || bid > 11) return 0;                            /* instanceof BlockLiquid: water and lava */
    if (!wb_contains_block(world_border(w), h.x, h.z) ||          /* World.isBlockModifiable */
        !player_can_edit(player, h.x, h.y, h.z, h.face, stack)) return -1;
    if (!spawn_egg_creature(w, stack, h.x + 0.5, h.y + 0.5, h.z + 0.5)) return 0;
    shrink_unless_creative(player, stack);
    stat_use_item(player, 383);   /* addStat(getObjectUseStats(this)) on SUCCESS */
    return 1;
}

int entity_item_use_on_block(World *w, Entity *player, ItemStack *stack, int hand, int x, int y, int z, Facing face,
                             float hx, float hy, float hz) {
    if (!w || !player || stack_empty(stack)) return 0;
    (void)hand;
    int id = stack->id;
    if (id == 383) {   /* spawn egg: ItemMonsterPlacer.onItemUse */
        /* "if (worldIn.isRemote) return SUCCESS": the mob is the server's, and reaches a client as SPacketSpawnMob.
         * The same holds for every entity item below - each spawns only when !worldIn.isRemote - so a client world
         * gets the checks and the used-up item but never an entity of its own that the server does not have. */
        if (w->is_remote) return 1;
        int px = x + FACE_OFF[face][0], py = y + FACE_OFF[face][1], pz = z + FACE_OFF[face][2];
        if (!player_can_edit(player, px, py, pz, face, stack)) return -1;
        /* a mob spawner's TileEntityMobSpawner takes the egg's id, and the egg is used up */
        if (BS_ID(world_get_state(w, x, y, z)) == 52 && tile_get(w, x, y, z)) {
            spawner_set_entity_id(w, x, y, z, stack);
            shrink_unless_creative(player, stack);
            return 1;
        }
        /* getYOffset: the top of the block collision boxes in the column from one block below the spawn position up to
         * its top, relative to it (bottom slab below: -0.5, fence below: +0.5); audit: only fences on an up face */
        double yoff = 0.0;
        {
            AABB col = aabb(px, py - 1.0, pz, px + 1.0, py + 1.0, pz + 1.0);
            BoxList l = {0};
            world_get_collision_boxes(w, NULL, col, &l);
            if (l.count > 0) {
                double d = col.minY;
                for (int i = 0; i < l.count; i++) if (l.boxes[i].maxY > d) d = l.boxes[i].maxY;
                yoff = d - (double)py;
            }
            free(l.boxes);
        }
        /* spawnCreature found nothing to spawn: the use still succeeds, and the egg is kept */
        if (spawn_egg_creature(w, stack, px + 0.5, py + yoff, pz + 0.5)) shrink_unless_creative(player, stack);
        return 1;
    }
    if (id == 420) {   /* ItemLead.onItemUse: fences only */
        int bid = BS_ID(world_get_state(w, x, y, z));
        if (!(bid == ID_FENCE || bid == ID_NETHER_BRICK_FENCE || (bid >= 188 && bid <= 192))) return 0;
        if (!w->is_remote) leash_attach_to_fence(player, w, x, y, z);
        return 1;
    }
    if (id == 328 || id == 342 || id == 343 || id == 407 || id == 408 || id == 422) {
        BState s = world_get_state(w, x, y, z);
        if (!is_rail(s)) return -1;
        int shape = rail_shape(s);
        double yo = shape >= 2 && shape <= 5 ? 0.5 : 0.0;
        if (w->is_remote) { shrink_unless_creative(player, stack); return 1; }
        Entity *c = minecart_create(w, id, x + 0.5, y + 0.0625 + yo, z + 0.5);
        if (!c) return -1;
        apply_custom_name_from_stack(c, stack);
        world_add_entity(w, c);
        shrink_unless_creative(player, stack);
        return 1;
    }
    if (id == 321 || id == 389) {
        if (face == FACE_DOWN || face == FACE_UP) return -1;
        int px = x + FACE_OFF[face][0], py = y, pz = z + FACE_OFF[face][2];
        if (!player_can_edit(player, px, py, pz, face, stack)) return -1;   /* [blocks] canPlayerEdit(pos.offset(facing)) */
        Entity *e = entity_create_by_name(w, id == 321 ? "painting" : "item_frame");
        if (!e) return -1;
        HangData *d = HGD(e);
        d->tx = px; d->ty = py; d->tz = pz;
        if (id == 321) {
            int fits[ART_COUNT], n = 0;
            for (int i = 0; i < ART_COUNT; i++) {
                d->art = i;
                hang_set_facing(e, face_to_hindex(face));
                if (hang_valid_surface(e)) fits[n++] = i;
            }
            if (n > 0) d->art = fits[jr_next_int_n(R(e), n)];
        }
        hang_set_facing(e, face_to_hindex(face));
        if (!hang_valid_surface(e)) { entity_free(e); return -1; }
        if (w->is_remote) { entity_free(e); shrink_unless_creative(player, stack); return 1; }
        entity_play_sound(e, id == 321 ? "entity.painting.place" : "entity.itemframe.place", 1.0f, 1.0f);
        world_add_entity(w, e);
        shrink_unless_creative(player, stack);
        return 1;
    }
    if (id == 416) {
        if (face == FACE_DOWN) return -1;
        int px = x, py = y, pz = z;
        if (!is_air_or_replaceable(w, x, y, z)) { px += FACE_OFF[face][0]; py += FACE_OFF[face][1]; pz += FACE_OFF[face][2]; }
        if (!is_air_or_replaceable(w, px, py, pz) || !is_air_or_replaceable(w, px, py + 1, pz)) return -1;
        Entity *list[2];
        if (world_entities_in_aabb(w, NULL, aabb(px, py, pz, px + 1.0, py + 2.0, pz + 1.0), any_entity, NULL, list, 2) > 0) return -1;
        if (w->is_remote) { shrink_unless_creative(player, stack); return 1; }
        world_set_air(w, px, py, pz);
        world_set_air(w, px, py + 1, pz);
        Entity *e = entity_create_by_name(w, "armor_stand");
        if (!e) return -1;
        float yaw = (float)floor_i((wrapf(player->rotationYaw - 180.0f) + 22.5f) / 45.0f) * 45.0f;
        entity_set_location_and_angles(e, px + 0.5, py, pz + 0.5, yaw, 0.0f);
        e->rotationYawHead = e->renderYawOffset = yaw;
        stand_update_size(e);
        apply_custom_name_from_stack(e, stack);
        world_add_entity(w, e);
        world_play_sound(w, NULL, e->posX, e->posY, e->posZ, "entity.armorstand.place", SC_BLOCKS, 0.75f, 0.8f);
        shrink_unless_creative(player, stack);
        return 1;
    }
    if (id == 426) {
        /* ItemEndCrystal.onItemUse: on obsidian or bedrock, canPlayerEdit above it, the two blocks above air or
         * replaceable, and no entity (a dragon's parts included: getEntitiesWithinAABBExcludingEntity) in them */
        int bid = BS_ID(world_get_state(w, x, y, z));
        if (bid != ID_OBSIDIAN && bid != ID_BEDROCK) return -1;
        if (!player_can_edit(player, x, y + 1, z, face, stack)) return -1;
        for (int k = 1; k <= 2; k++) {
            const Block *b = bs_block(world_get_state(w, x, y + k, z));
            if (!world_is_air(w, x, y + k, z) && !b->cls->is_replaceable(b, w, x, y + k, z)) return -1;
        }
        Entity *list[2];
        if (world_entities_in_aabb_parts(w, NULL, aabb(x, y + 1.0, z, x + 1.0, y + 3.0, z + 1.0), any_entity, NULL, list, 2) > 0) return -1;
        if (w->is_remote) { shrink_unless_creative(player, stack); return 1; }
        Entity *c = entity_create_by_name(w, "ender_crystal");
        if (!c) return -1;
        entity_set_location_and_angles(c, x + 0.5, y + 1.0, z + 0.5, 0.0f, 0.0f);
        CRY(c)->show_bottom = 0;
        world_add_entity(w, c);
        shrink_unless_creative(player, stack);
        dragon_fight_try_respawn(w);                  /* ItemEndCrystal.onItemUse */
        return 1;
    }
    if (id == 401) {
        if (w->is_remote) return 1;
        Entity *f = firework_create(w, (double)((float)x + hx), (double)((float)y + hy), (double)((float)z + hz), stack);
        if (!f) return -1;
        world_add_entity(w, f);
        shrink_unless_creative(player, stack);
        return 1;
    }
    return 0;
}

/* ================================================================== registration */
void mobs_misc_register(void (*reg)(const EntityType *t)) {
    const EntityType types[] = {
        {2, "minecraft:xp_orb", "XPOrb", 0.25f, 0.25f, 0, 0, CAT_MISC, ENT_XP_ORB, &XP_ORB_VT, sizeof(XpData), NULL, 0},
        {-1, "minecraft:lightning_bolt", "LightningBolt", 0.0f, 0.0f, 0, 0, CAT_MISC, ENT_MISC, &LIGHTNING_VT, sizeof(BoltData), NULL, ETF_NO_SAVE},
        {3, "minecraft:area_effect_cloud", "AreaEffectCloud", 6.0f, 0.5f, 0, 0, CAT_MISC, ENT_MISC, &CLOUD_VT, sizeof(CloudData), NULL, ETF_IMMUNE_FIRE},
        {41, "minecraft:boat", "Boat", 1.375f, 0.5625f, 0, 0, CAT_MISC, ENT_VEHICLE, &BOAT_VT, sizeof(BoatData), NULL, 0},
        {42, "minecraft:minecart", "MinecartRideable", 0.98f, 0.7f, 0, 0, CAT_MISC, ENT_VEHICLE, &MINECART_VT, sizeof(CartData), NULL, 0},
        {43, "minecraft:chest_minecart", "MinecartChest", 0.98f, 0.7f, 0, 0, CAT_MISC, ENT_VEHICLE, &MINECART_VT, sizeof(CartData), NULL, 0},
        {44, "minecraft:furnace_minecart", "MinecartFurnace", 0.98f, 0.7f, 0, 0, CAT_MISC, ENT_VEHICLE, &MINECART_VT, sizeof(CartData), NULL, 0},
        {45, "minecraft:tnt_minecart", "MinecartTNT", 0.98f, 0.7f, 0, 0, CAT_MISC, ENT_VEHICLE, &MINECART_VT, sizeof(CartData), NULL, 0},
        {46, "minecraft:hopper_minecart", "MinecartHopper", 0.98f, 0.7f, 0, 0, CAT_MISC, ENT_VEHICLE, &MINECART_VT, sizeof(CartData), NULL, 0},
        {47, "minecraft:spawner_minecart", "MinecartSpawner", 0.98f, 0.7f, 0, 0, CAT_MISC, ENT_VEHICLE, &MINECART_VT, sizeof(CartData), NULL, 0},
        {40, "minecraft:commandblock_minecart", "MinecartCommandBlock", 0.98f, 0.7f, 0, 0, CAT_MISC, ENT_VEHICLE, &MINECART_VT, sizeof(CartData), NULL, 0},
        {9, "minecraft:painting", "Painting", 0.5f, 0.5f, 0, 0, CAT_MISC, ENT_HANGING, &HANGING_VT, sizeof(HangData), NULL, 0},
        {18, "minecraft:item_frame", "ItemFrame", 0.5f, 0.5f, 0, 0, CAT_MISC, ENT_HANGING, &HANGING_VT, sizeof(HangData), NULL, 0},
        /* EntityLeashKnot.writeToNBTOptional returns false: knots are never saved (they are recreated from the
         * leashed mob's "Leash" X/Y/Z compound on load). */
        {8, "minecraft:leash_knot", "LeashKnot", 0.375f, 0.5f, 0, 0, CAT_MISC, ENT_HANGING, &HANGING_VT, sizeof(HangData), NULL, ETF_NO_SAVE},
        {30, "minecraft:armor_stand", "ArmorStand", 0.5f, 1.975f, 0, 0, CAT_MISC, ENT_OTHER, &ARMOR_STAND_VT, sizeof(StandData), NULL, ETF_LIVING},
        {22, "minecraft:fireworks_rocket", "FireworksRocketEntity", 0.25f, 0.25f, 0, 0, CAT_MISC, ENT_PROJECTILE, &FIREWORK_VT, sizeof(FireworkData), NULL, 0},
        {200, "minecraft:ender_crystal", "EnderCrystal", 2.0f, 2.0f, 0, 0, CAT_MISC, ENT_MISC, &CRYSTAL_VT, sizeof(CrystalData), NULL, 0},
        {15, "minecraft:eye_of_ender_signal", "EyeOfEnderSignal", 0.25f, 0.25f, 0, 0, CAT_MISC, ENT_MISC, &EYE_VT, sizeof(EyeData), NULL, 0},
    };
    for (size_t i = 0; i < sizeof types / sizeof types[0]; i++) reg(&types[i]);
    (void)cloud_no_move;
}
