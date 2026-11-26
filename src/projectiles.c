/* projectiles.c - EntityArrow (EntityTippedArrow, EntitySpectralArrow), EntityThrowable (snowball, egg, ender pearl,
 * splash / lingering potion, experience bottle), EntityFireball (large, small, dragon fireball, wither skull),
 * EntityLlamaSpit, EntityShulkerBullet, EntityFishHook, ItemBow and the right-click
 * item actions that spawn projectiles / boats. */
#include "entity_internal.h"
#include "mods.h"   /* Forge's EnderTeleportEvent (mods agent) */
#include "advancements.h"
#include "gen.h"
#include "scoreboard.h"   /* scoreboard teams (commands agent) */
#include "server.h"
#include "container.h"
#include "dragon_fight.h"

enum { I_ARROW = 262, I_BOW = 261, I_SNOWBALL = 332, I_EGG = 344, I_FISHING_ROD = 346, I_ENDER_PEARL = 368, I_ENDER_EYE = 381,
       I_XP_BOTTLE = 384, I_SPLASH_POTION = 438, I_SPECTRAL_ARROW = 439, I_TIPPED_ARROW = 440, I_LINGERING_POTION = 441,
       I_BOAT_OAK = 333, I_BOAT_SPRUCE = 444, I_BOAT_DARK_OAK = 448 };
enum { EN_POWER = 48, EN_PUNCH = 49, EN_FLAME = 50, EN_INFINITY = 51, EN_LUCK_OF_SEA = 61, EN_LURE = 62 };
enum { PK_DISALLOWED, PK_ALLOWED, PK_CREATIVE_ONLY };

typedef struct {
    /* EntityArrow / EntityThrowable ground state */
    int x_tile, y_tile, z_tile; BState in_tile; int in_data; int in_ground, shake, ticks_in_ground, ticks_in_air;
    int shooter_id; char owner_name[40];
    /* arrow */
    int pickup; double damage; int crit, knockback, time_in_ground;
    char potion[64]; int color, fixed_color; Nbt *custom_effects; int duration;
    /* thrown item (potion) */
    ItemStack item;
    int ignore_id, ignore_time;
    /* fireball */
    double ax, ay, az; int life, explosion_power, skull_invulnerable;
    /* llama spit */
    int64_t owner_most, owner_least; int has_owner;
    /* shulker bullet */
    int target_id; int64_t target_most, target_least; int has_target; int steps, dir; double txd, tyd, tzd;
    /* fishing hook */
    int hook_state, ticks_catchable, ticks_caught_delay, ticks_catchable_delay, luck, lure, caught_id; float fish_angle;
    /* audit: EntityEnderPearl.perlThrower (constructor only, not saved), EntityLlamaSpit.ownerNbt pending,
     * client spawn effects done, EntityShulkerBullet owner/target UUID pending + saved block positions */
    int perl_thrower_id, spit_owner_pending, spawn_fx_done, bullet_owner_pending, bullet_target_pending;
    int owner_pos[3], target_pos[3];
} ProjData;
#define PD(e) DATA(e, ProjData)

static int is_arrow_type(const Entity *e) { return e->kind == ENT_ARROW; }

/* EntityArrow.move after Entity.move: while inGround, xTile / yTile / zTile follow the arrow's position, so an arrow a
 * piston carries along stays stuck in the block it now sits in */
void arrow_after_move(Entity *e) {
    if (!e->data || e->kind != ENT_ARROW || !PD(e)->in_ground) return;
    PD(e)->x_tile = floor_i(e->posX);
    PD(e)->y_tile = floor_i(e->posY);
    PD(e)->z_tile = floor_i(e->posZ);
}


/* EnchantmentHelper.applyArthropodEnchantments(shooter, target): every Bane of Arthropods on the shooter's
 * equipment (main hand, off hand, then the armour, getEquipmentAndArmor's order) slows an arthropod it hit for
 * 20 + rand(10 * level) ticks at level IV, the duration drawn from the shooter's Random */
static void arrow_apply_arthropod(Entity *shooter, Entity *t) {
    /* (a player shooter's main hand a second time, and a mod enchantment's onEntityDamaged: combat.c) */
    if (t->type && entity_is_living(t)) combat_apply_arthropod(shooter, t);
}

/* the Forge layer: a projectile of vanilla's a mod's code made and shot (a tower ghast's fireball) is its shooter's */
void projectile_set_shooter(Entity *e, Entity *shooter) {
    if (!e || !e->data || !e->type || !(e->type->flags & ETF_PROJECTILE) || e->type->data_size != sizeof(ProjData)) return;
    PD(e)->shooter_id = shooter ? shooter->id : 0;
}
static JRandom *R(Entity *e) { return &e->rand; }

/* audit: MathHelper constant (float)(180/PI) used by the vanilla projectile rotation code */
#define RAD2DEG_F 57.2957763671875

/* WorldServer.spawnParticle(type, x, y, z, count, dx, dy, dz, speed): one SPacketParticles to each player in reach,
 * which NetHandlerPlayClient.handleParticles spreads with its own Random (entity.c, world_server_particles) - the
 * projectile's Random (crit bonus, bite timing, loot) is never drawn for it */
static void fx_particles(World *w, int type, double x, double y, double z, int count, double dx, double dy, double dz, double speed) {
    world_server_particles(w, type, x, y, z, count, dx, dy, dz, speed, 0);
}
/* audit: EntityDamageSourceIndirect.isDifficultyScaled tests the immediate (projectile) entity, which is never an
 * EntityLivingBase, so arrow / thrown / fireball damage is never difficulty scaled. */
static DamageSource unscaled(DamageSource s) { s.flags &= ~(unsigned)DS_DIFFICULTY_SCALED; return s; }
/* DamageSource.causeIndirectDamage(source, indirect).setProjectile() ("mob", armour applies, 0.1 exhaustion) */
static DamageSource ds_indirect_mob(Entity *immediate, Entity *owner) {
    DamageSource s = {DMG_SPIT, "mob", immediate, owner, DS_PROJECTILE, 0.1f};
    return s;
}

/* EntityThrowable.getThrower: the thrower (shooter_id), or when there is none (a reloaded projectile) the player
 * named by ownerName (World.getPlayerEntityByName), or on a server the living entity whose UUID that string is.
 * owner_name is vanilla's throwerName: empty until the projectile is saved, or as read back. */
Entity *projectile_thrower(Entity *p) {
    if (!p || !p->data) return NULL;
    ProjData *d = PD(p);
    Entity *t = d->shooter_id ? world_entity_by_id(p->world, d->shooter_id) : NULL;
    if (!t && d->owner_name[0]) {
        for (int i = 0; i < world_entity_count(p->world) && !t; i++) {
            Entity *o = world_entity_at(p->world, i);
            if (o->kind == ENT_PLAYER && !strcmp(entity_player_name(o), d->owner_name)) t = o;
        }
        int64_t most, least;
        if (!t && !p->world->is_remote && uuid_parse_java(d->owner_name, &most, &least)) {
            Entity *o = world_entity_by_uuid(p->world, most, least);
            if (o && !o->isDead && (entity_is_living(o) || o->kind == ENT_PLAYER)) t = o;
        }
        if (t) d->shooter_id = t->id;
    }
    return t;
}

/* EntityEnderPearl.changeDimension: a thrower that is not in the dimension the pearl is going to is forgotten before
 * the pearl is copied there, so the copy keeps only a throwerName an earlier save gave it (vanilla dereferences a
 * missing thrower here and throws; a pearl without one simply goes) */
void pearl_before_change_dimension(Entity *e, int dim) {
    if (!e || !e->data || !entity_is_type(e, "ender_pearl")) return;
    ProjData *d = PD(e);
    Entity *t = d->shooter_id ? world_entity_by_id(e->world, d->shooter_id) : NULL;
    if (t && t->world && t->world->dimension != dim) d->shooter_id = 0;
}

static void proj_free(Entity *e) {
    ProjData *d = PD(e);
    if (d->custom_effects) nbt_free(d->custom_effects);
    d->custom_effects = NULL;
    stack_free(&d->item);
}

/* IProjectile.shoot */
void projectile_shoot(Entity *p, double x, double y, double z, float velocity, float inaccuracy) {
    float f = (float)sqrt(x * x + y * y + z * z);
    x /= (double)f; y /= (double)f; z /= (double)f;
    x += jr_next_gaussian(R(p)) * 0.007499999832361937 * (double)inaccuracy;
    y += jr_next_gaussian(R(p)) * 0.007499999832361937 * (double)inaccuracy;
    z += jr_next_gaussian(R(p)) * 0.007499999832361937 * (double)inaccuracy;
    x *= (double)velocity; y *= (double)velocity; z *= (double)velocity;
    p->motionX = x; p->motionY = y; p->motionZ = z;
    float f1 = (float)sqrt(x * x + z * z);
    p->rotationYaw = (float)(mh_atan2(x, z) * RAD2DEG_F);
    p->rotationPitch = (float)(mh_atan2(y, (double)f1) * RAD2DEG_F);
    p->prevRotationYaw = p->rotationYaw;
    p->prevRotationPitch = p->rotationPitch;
    if (p->data) PD(p)->ticks_in_ground = 0;
}

void projectile_shoot_from(Entity *p, Entity *shooter, float pitch, float yaw, float pitch_offset, float velocity, float inaccuracy) {
    float f = -mh_sin(yaw * RAD) * mh_cos(pitch * RAD);
    float f1 = -mh_sin((pitch + pitch_offset) * RAD);
    float f2 = mh_cos(yaw * RAD) * mh_cos(pitch * RAD);
    projectile_shoot(p, (double)f, (double)f1, (double)f2, velocity, inaccuracy);
    p->motionX += shooter->motionX;
    p->motionZ += shooter->motionZ;
    if (!shooter->onGround) p->motionY += shooter->motionY;
}

/* shared ray cast: blocks then entities along the motion (ProjectileHelper.forwardsRaycast / findEntityOnPath).
 * audit: the per-class differences are flags:
 *   RC_ALL_BLOCKS  rayTraceBlocks(from, to) (ignoreBlockWithoutBoundingBox = false: tall grass, flowers, portals are
 *                  hit) - EntityThrowable / EntityLlamaSpit; otherwise rayTraceBlocks(from, to, false, true, false)
 *   RC_ANY_ENTITY  no canBeCollidedWith test (EntityLlamaSpit.getHitEntity)
 *   RC_HOOKABLE    canBeCollidedWith || EntityItem (EntityFishHook.canBeHooked)
 *   RC_NOCLIP      skip noClip entities (ProjectileHelper)
 *   RC_ALIVE       EntitySelectors.IS_ALIVE (EntityArrow.ARROW_TARGETS) */
enum { RC_ALL_BLOCKS = 1, RC_ANY_ENTITY = 2, RC_HOOKABLE = 4, RC_NOCLIP = 8, RC_ALIVE = 16 };
typedef struct { Entity *self; Entity *exclude; int flags; } HitCtx;
static int hit_filter(Entity *o, void *ctx) {
    HitCtx *c = ctx;
    if (o == c->exclude) return 0;
    /* ProjectileHelper.forwardsRaycast: !isEntityEqual(excluded) - a MultiPartEntityPart equals its parent too */
    if ((c->flags & RC_NOCLIP) && c->exclude && entity_part_parent(o) == c->exclude) return 0;
    if ((c->flags & RC_NOCLIP) && o->noClip) return 0;
    if (o->kind == ENT_PLAYER && o->player && o->player->game_type == 3) return 0;   /* NOT_SPECTATING */
    if ((c->flags & RC_ALIVE) && !entity_is_alive(o)) return 0;
    if (c->flags & RC_ANY_ENTITY) return 1;
    if ((c->flags & RC_HOOKABLE) && o->kind == ENT_ITEM) return 1;
    return entity_can_be_collided_with(o);
}
static RayHit proj_raycast_ex(Entity *e, Entity *exclude, double grow, int flags) {
    Vec3d from = v3d(e->posX, e->posY, e->posZ);
    Vec3d to = v3d(e->posX + e->motionX, e->posY + e->motionY, e->posZ + e->motionZ);
    RayHit h = world_ray_trace(e->world, from, to, 0, (flags & RC_ALL_BLOCKS) ? 0 : 1, 0);
    if (h.type != HIT_MISS) to = h.hit;
    Entity *list[64];
    HitCtx c = {e, exclude, flags};
    /* getEntitiesWithinAABBExcludingEntity / getEntitiesInAABBexcluding: the dragon's parts are hit, not the dragon */
    int n = world_entities_in_aabb_parts(e->world, e, aabb_grow(aabb_expand(e->bb, e->motionX, e->motionY, e->motionZ), 1.0, 1.0, 1.0),
                                         hit_filter, &c, list, 64);
    Entity *best = NULL;
    double bd = 0.0;
    Vec3d bh = to;
    for (int i = 0; i < n; i++) {
        AABB bb = aabb_grow(list[i]->bb, grow, grow, grow);
        Vec3d hv; Facing f;
        if (!aabb_intercept(bb, from, to, &hv, &f)) continue;
        double d = v3d_dist2(from, hv);
        if (d < bd || bd == 0.0) { best = list[i]; bd = d; bh = hv; }
    }
    if (best) { h.type = HIT_ENTITY; h.entity = best; h.hit = bh; }
    return h;
}
/* ProjectileHelper.forwardsRaycast(entity, true, ignoreExcluded, excluded) */
static RayHit proj_raycast(Entity *e, Entity *exclude, double grow) { return proj_raycast_ex(e, exclude, grow, RC_NOCLIP); }

/* ProjectileHelper.rotateTowardsMovement (f2 = MathHelper.sqrt: float) */
static void rotate_towards_movement(Entity *e, float speed) {
    float f = (float)sqrt(e->motionX * e->motionX + e->motionZ * e->motionZ);
    e->rotationYaw = (float)(mh_atan2(e->motionZ, e->motionX) * RAD2DEG_F) + 90.0f;
    e->rotationPitch = (float)(mh_atan2((double)f, e->motionY) * RAD2DEG_F) - 90.0f;
    while (e->rotationPitch - e->prevRotationPitch < -180.0f) e->prevRotationPitch -= 360.0f;
    while (e->rotationPitch - e->prevRotationPitch >= 180.0f) e->prevRotationPitch += 360.0f;
    while (e->rotationYaw - e->prevRotationYaw < -180.0f) e->prevRotationYaw -= 360.0f;
    while (e->rotationYaw - e->prevRotationYaw >= 180.0f) e->prevRotationYaw += 360.0f;
    e->rotationPitch = e->prevRotationPitch + (e->rotationPitch - e->prevRotationPitch) * speed;
    e->rotationYaw = e->prevRotationYaw + (e->rotationYaw - e->prevRotationYaw) * speed;
}
static void smooth_rotation_from_motion(Entity *e) {
    float f4 = (float)sqrt(e->motionX * e->motionX + e->motionZ * e->motionZ);
    e->rotationYaw = (float)(mh_atan2(e->motionX, e->motionZ) * RAD2DEG_F);
    e->rotationPitch = (float)(mh_atan2(e->motionY, (double)f4) * RAD2DEG_F);
    while (e->rotationPitch - e->prevRotationPitch < -180.0f) e->prevRotationPitch -= 360.0f;
    while (e->rotationPitch - e->prevRotationPitch >= 180.0f) e->prevRotationPitch += 360.0f;
    while (e->rotationYaw - e->prevRotationYaw < -180.0f) e->prevRotationYaw -= 360.0f;
    while (e->rotationYaw - e->prevRotationYaw >= 180.0f) e->prevRotationYaw += 360.0f;
    e->rotationPitch = e->prevRotationPitch + (e->rotationPitch - e->prevRotationPitch) * 0.2f;
    e->rotationYaw = e->prevRotationYaw + (e->rotationYaw - e->prevRotationYaw) * 0.2f;
}

static void write_tile_name(Nbt *t, BState s) {
    const Block *b = bs_block(s);
    char buf[96];
    if (!s || !b || b->id == 0) snprintf(buf, sizeof buf, "minecraft:air");
    else snprintf(buf, sizeof buf, "minecraft:%s", b->name);
    nbt_set_string(t, "inTile", buf);
}
static BState read_tile_name(const Nbt *t, int *meta_out) {
    const Nbt *n = nbt_get(t, "inTile");
    int id = 0;
    if (n && n->type == TAG_STRING) { const Block *b = block_by_name(n->str); id = b ? b->id : 0; }
    else if (n) id = (int)(n->v.i & 0xFF);
    *meta_out = (int)(nbt_int(t, "inData", 0) & 0xFF);
    return id ? block_state_from_legacy(id, *meta_out) : 0;
}

/* ================================================================== arrows */
static int arrow_potion_effects(Entity *e, PotionSpec *out, int max) {
    ProjData *d = PD(e);
    int n = 0;
    if (d->potion[0]) n = potion_type_effects(d->potion, out, max);
    if (d->custom_effects) {
        for (int i = 0; i < d->custom_effects->count && n < max; i++) {
            Nbt *c = d->custom_effects->children[i];
            out[n].potion = (int)(nbt_int(c, "Id", 0) & 0xFF);
            out[n].amplifier = (int)(int8_t)nbt_int(c, "Amplifier", 0);
            out[n].duration = (int)nbt_int(c, "Duration", 0);
            out[n].ambient = nbt_int(c, "Ambient", 0) != 0;
            out[n].particles = nbt_has(c, "ShowParticles") ? nbt_int(c, "ShowParticles", 1) != 0 : 1;
            if (out[n].potion > 0 && out[n].potion < EFF_COUNT) n++;
        }
    }
    return n;
}

/* potion != PotionTypes.EMPTY */
static int arrow_has_potion(const ProjData *d) {
    return d->potion[0] && strcmp(d->potion, "minecraft:empty") != 0 && strcmp(d->potion, "empty") != 0;
}

/* EntityTippedArrow.refreshColor: fixedColor = false, COLOR = getPotionColorFromEffectList(mergeEffects(...)).
 * audit: an empty merged list gives 3694022 (not -1) - vanilla quirk: a plain arrow reloaded from NBT (no "Color")
 * comes back with that colour, i.e. the tipped texture and blue particles. */
static void arrow_color_from_effects(Entity *e) {
    ProjData *d = PD(e);
    PotionSpec sp[16];
    int n = arrow_potion_effects(e, sp, 16);
    Effect ef[16];
    for (int i = 0; i < n; i++) { ef[i].potion = sp[i].potion; ef[i].duration = sp[i].duration; ef[i].amplifier = sp[i].amplifier; ef[i].ambient = sp[i].ambient; ef[i].particles = sp[i].particles; }
    d->color = potion_color_of(ef, n);
}
static void arrow_refresh_color(Entity *e) {
    PD(e)->fixed_color = 0;
    arrow_color_from_effects(e);
}

Entity *arrow_create(World *w, Entity *shooter, int kind) {
    Entity *a = entity_create_by_name(w, kind == 2 ? "spectral_arrow" : "arrow");
    if (!a) return NULL;
    ProjData *d = PD(a);
    if (shooter) {
        d->shooter_id = shooter->id;
        entity_set_position(a, shooter->posX, shooter->posY + (double)entity_get_eye_height(shooter) - 0.10000000149011612, shooter->posZ);
        d->pickup = shooter->kind == ENT_PLAYER ? PK_ALLOWED : PK_DISALLOWED;
    }
    return a;
}

void arrow_set_from_item(Entity *arrow, const ItemStack *st) {
    ProjData *d = PD(arrow);
    if (entity_is_type(arrow, "spectral_arrow")) return;
    if (!stack_empty(st) && st->id == I_TIPPED_ARROW) {   /* audit: also a tipped arrow without a tag (EMPTY potion) */
        const char *p = st->tag ? nbt_string(st->tag, "Potion", "") : "";
        snprintf(d->potion, sizeof d->potion, "%s", p);
        const Nbt *ce = st->tag ? nbt_get(st->tag, "CustomPotionEffects") : NULL;
        if (d->custom_effects) nbt_free(d->custom_effects);
        d->custom_effects = ce && ce->count ? nbt_clone(ce) : NULL;
        if (d->custom_effects) { free(d->custom_effects->name); d->custom_effects->name = xstrdup("CustomPotionEffects"); }
        if (st->tag && nbt_has(st->tag, "CustomPotionColor")) { d->color = (int)nbt_int(st->tag, "CustomPotionColor", 0); d->fixed_color = 1; }
        else arrow_refresh_color(arrow);
    } else if (!stack_empty(st) && st->id == I_ARROW) {   /* setPotionEffect(Items.ARROW); other items change nothing */
        d->potion[0] = 0;
        if (d->custom_effects) nbt_free(d->custom_effects);
        d->custom_effects = NULL;
        d->color = -1;
        d->fixed_color = 0;
    }
}

static void arrow_add_effect(Entity *arrow, int potion, int duration, int amp) {
    ProjData *d = PD(arrow);
    if (!d->custom_effects) d->custom_effects = nbt_list("CustomPotionEffects", TAG_COMPOUND);
    Nbt *c = nbt_new(TAG_COMPOUND, NULL);
    nbt_set_int(c, TAG_BYTE, "Id", potion);
    nbt_set_int(c, TAG_BYTE, "Amplifier", amp);
    nbt_set_int(c, TAG_INT, "Duration", duration);
    nbt_set_int(c, TAG_BYTE, "Ambient", 0);
    nbt_set_int(c, TAG_BYTE, "ShowParticles", 1);
    nbt_add(d->custom_effects, c);
    arrow_color_from_effects(arrow);   /* EntityTippedArrow.addEffect: sets COLOR, leaves fixedColor alone */
}

/* EntityArrow.setEnchantmentEffectsFromEntity */
static void arrow_enchant_from_entity(Entity *arrow, Entity *shooter, float f) {
    ProjData *d = PD(arrow);
    int power = ench_max_level_held(shooter, EN_POWER), punch = ench_max_level_held(shooter, EN_PUNCH);
    /* audit: vanilla groups (gaussian * 0.25 + difficulty * 0.11f) before adding f * 2 */
    d->damage = (double)(f * 2.0f) + (jr_next_gaussian(R(arrow)) * 0.25 + (double)((float)arrow->world->info.difficulty * 0.11f));
    if (power > 0) d->damage += (double)power * 0.5 + 0.5;
    if (punch > 0) d->knockback = punch;
    if (ench_max_level_held(shooter, EN_FLAME) > 0) entity_set_fire(arrow, 100);
}

Entity *projectile_shoot_arrow(Entity *shooter, Entity *target, float velocity_factor, int kind) {
    World *w = shooter->world;
    Entity *a = arrow_create(w, shooter, kind == 2 ? 2 : 0);   /* audit: kind 2 = EntitySkeleton's off-hand spectral arrow */
    if (!a) return NULL;
    arrow_enchant_from_entity(a, shooter, velocity_factor);
    if (kind == 1) arrow_add_effect(a, EFF_SLOWNESS, 600, 0);
    double dx = target->posX - shooter->posX;
    double dy = target->bb.minY + (double)(target->height / 3.0f) - a->posY;
    double dz = target->posZ - shooter->posZ;
    double d3 = (double)(float)sqrt(dx * dx + dz * dz);   /* audit: MathHelper.sqrt is float precision */
    projectile_shoot(a, dx, dy + d3 * (double)0.2f, dz, 1.6f, (float)(14 - w->info.difficulty * 4));
    world_add_entity(w, a);
    return a;
}

static ItemStack arrow_stack(Entity *e) {
    ProjData *d = PD(e);
    if (entity_is_type(e, "spectral_arrow")) return stack_make(I_SPECTRAL_ARROW, 1, 0);
    if (!arrow_has_potion(d) && !d->custom_effects) return stack_make(I_ARROW, 1, 0);
    ItemStack s = stack_make(I_TIPPED_ARROW, 1, 0);
    s.tag = nbt_new(TAG_COMPOUND, "tag");
    if (arrow_has_potion(d)) nbt_set_string(s.tag, "Potion", d->potion);
    if (d->custom_effects) nbt_add(s.tag, nbt_clone(d->custom_effects));
    if (d->fixed_color) nbt_set_int(s.tag, TAG_INT, "CustomPotionColor", d->color);
    return s;
}

static void arrow_hit_living(Entity *e, Entity *living) {
    if (entity_is_type(e, "spectral_arrow")) {
        entity_add_potion(living, EFF_GLOWING, PD(e)->duration, 0, 0, 1);
        return;
    }
    /* EntityTippedArrow.arrowHit: the potion type's effects at max(duration / 8, 1), then the custom effects as they
     * are. audit: everything goes through addPotionEffect - an instant effect (harming / healing arrow) is performed
     * by the next updatePotionEffects as Potion.performEffect (DamageSource.MAGIC, not indirect magic). */
    PotionSpec sp[16];
    int n = arrow_potion_effects(e, sp, 16);
    const char *type = PD(e)->potion;
    int from_type = type[0] ? potion_type_effects(type, sp, 16) : 0;
    for (int i = 0; i < n; i++) {
        int dur = sp[i].duration;
        if (i < from_type) dur = dur / 8 > 1 ? dur / 8 : 1;
        entity_add_potion(living, sp[i].potion, dur, sp[i].amplifier, sp[i].ambient, sp[i].particles);
    }
}

static void arrow_on_hit(Entity *e, RayHit *h) {
    ProjData *d = PD(e);
    World *w = e->world;
    Entity *shooter = projectile_thrower(e);
    if (h->type == HIT_ENTITY) {
        Entity *t = h->entity;
        float f = (float)sqrt(e->motionX * e->motionX + e->motionY * e->motionY + e->motionZ * e->motionZ);
        int i = (int)ceil((double)f * d->damage);
        if (d->crit) i += jr_next_int_n(R(e), i / 2 + 2);
        DamageSource s = unscaled(ds_arrow(e, shooter ? shooter : e));
        if (entity_is_burning(e) && !entity_is_type(t, "enderman")) entity_set_fire(t, 5);
        if (entity_attack_from(t, &s, (float)i)) {
            if (entity_is_living(t)) {
                Living *lv = entity_living(t);
                lv->arrow_count++;
                if (d->knockback > 0) {
                    float f1 = (float)sqrt(e->motionX * e->motionX + e->motionZ * e->motionZ);
                    if (f1 > 0.0f)
                        entity_add_velocity(t, e->motionX * (double)d->knockback * (double)0.6f / (double)f1, 0.1,
                                            e->motionZ * (double)d->knockback * (double)0.6f / (double)f1);
                }
                if (shooter && entity_is_living(shooter)) {
                    combat_apply_thorns(t, shooter);
                    arrow_apply_arthropod(shooter, t);
                }
                arrow_hit_living(e, t);
                /* EntityArrow.onHit: the shooter, when it is an EntityPlayerMP, hears "your arrow hit a player" */
                if (shooter && t != shooter && t->kind == ENT_PLAYER && shooter->kind == ENT_PLAYER)
                    server_player_game_state(shooter, 6, 0.0f);
            }
            entity_play_sound(e, "entity.arrow.hit", 1.0f, 1.2f / (jr_next_float(R(e)) * 0.2f + 0.9f));
            if (!entity_is_type(t, "enderman")) entity_set_dead(e);
        } else {
            e->motionX *= -0.10000000149011612;
            e->motionY *= -0.10000000149011612;
            e->motionZ *= -0.10000000149011612;
            e->rotationYaw += 180.0f;
            e->prevRotationYaw += 180.0f;
            d->ticks_in_air = 0;
            if (e->motionX * e->motionX + e->motionY * e->motionY + e->motionZ * e->motionZ < 0.0010000000474974513) {
                if (d->pickup == PK_ALLOWED) entity_drop_item(e, arrow_stack(e), 0.1f);
                entity_set_dead(e);
            }
        }
        return;
    }
    d->x_tile = h->x; d->y_tile = h->y; d->z_tile = h->z;
    BState s = world_get_state(w, h->x, h->y, h->z);
    d->in_tile = s;
    int id; d->in_data = block_state_to_legacy(s, &id);
    e->motionX = (double)(float)(h->hit.x - e->posX);   /* audit: vanilla stores these as (float) */
    e->motionY = (double)(float)(h->hit.y - e->posY);
    e->motionZ = (double)(float)(h->hit.z - e->posZ);
    float f2 = (float)sqrt(e->motionX * e->motionX + e->motionY * e->motionY + e->motionZ * e->motionZ);
    e->posX -= e->motionX / (double)f2 * 0.05000000074505806;
    e->posY -= e->motionY / (double)f2 * 0.05000000074505806;
    e->posZ -= e->motionZ / (double)f2 * 0.05000000074505806;
    entity_play_sound(e, "entity.arrow.hit", 1.0f, 1.2f / (jr_next_float(R(e)) * 0.2f + 0.9f));
    d->in_ground = 1;
    d->shake = 7;
    d->crit = 0;
    const Block *b = bs_block(s);
    if (b->material != &MAT_AIR && b->cls->on_entity_collision) b->cls->on_entity_collision(b, w, h->x, h->y, h->z, s, e);
}

static void arrow_subclass_update(Entity *e);
static void arrow_tick(Entity *e) {
    ProjData *d = PD(e);
    World *w = e->world;
    entity_base_update(e);
    if (e->isDead) return;
    if (e->prevRotationPitch == 0.0f && e->prevRotationYaw == 0.0f) {
        float f = (float)sqrt(e->motionX * e->motionX + e->motionZ * e->motionZ);
        e->rotationYaw = (float)(mh_atan2(e->motionX, e->motionZ) * RAD2DEG_F);
        e->rotationPitch = (float)(mh_atan2(e->motionY, (double)f) * RAD2DEG_F);
        e->prevRotationYaw = e->rotationYaw;
        e->prevRotationPitch = e->rotationPitch;
    }
    BState s = world_get_state(w, d->x_tile, d->y_tile, d->z_tile);
    const Block *b = bs_block(s);
    if (b->material != &MAT_AIR) {
        AABB box;
        if (b->cls->collision_box(b, s, w, d->x_tile, d->y_tile, d->z_tile, &box)) {
            box = aabb_offset(box, d->x_tile, d->y_tile, d->z_tile);
            /* audit: AxisAlignedBB.contains is strict on every face */
            if (e->posX > box.minX && e->posX < box.maxX && e->posY > box.minY && e->posY < box.maxY && e->posZ > box.minZ && e->posZ < box.maxZ)
                d->in_ground = 1;
        }
    }
    if (d->shake > 0) d->shake--;
    if (d->in_ground) {
        int id; int meta = block_state_to_legacy(s, &id);
        int tid; block_state_to_legacy(d->in_tile, &tid);
        if ((BS_ID(s) != BS_ID(d->in_tile) || meta != d->in_data) && !world_collides_with_any(w, NULL, aabb_grow(e->bb, 0.05, 0.05, 0.05))) {
            d->in_ground = 0;
            e->motionX *= (double)(jr_next_float(R(e)) * 0.2f);
            e->motionY *= (double)(jr_next_float(R(e)) * 0.2f);
            e->motionZ *= (double)(jr_next_float(R(e)) * 0.2f);
            d->ticks_in_ground = 0;
            d->ticks_in_air = 0;
        } else {
            d->ticks_in_ground++;
            if (d->ticks_in_ground >= 1200) entity_set_dead(e);
        }
        d->time_in_ground++;
    } else {
        d->time_in_ground = 0;
        d->ticks_in_air++;
        Entity *shooter = projectile_thrower(e);
        /* findEntityOnPath: ARROW_TARGETS (not spectating, alive, collidable), the shooter only after 5 ticks in air.
         * audit: the integrated server has PvP on, so a player's arrow hits other players and, after 5 ticks, its own
         * shooter - unless EntityPlayer.canAttackPlayer says no (a scoreboard team without friendlyFire, commands
         * agent), which drops the hit. */
        RayHit h = proj_raycast_ex(e, d->ticks_in_air >= 5 ? NULL : shooter, 0.30000001192092896, RC_ALIVE);
        if (h.type == HIT_ENTITY && h.entity && h.entity->kind == ENT_PLAYER && shooter && shooter->kind == ENT_PLAYER &&
            !sb_can_attack_player(shooter, h.entity)) h.type = HIT_MISS;
        /* ForgeEventFactory.onProjectileImpact: ProjectileImpactEvent.Arrow may stop the hit */
        if (h.type != HIT_MISS && mods_event_projectile_impact(e, h.type == HIT_ENTITY ? 2 : 1, h.x, h.y, h.z, h.entity))
            arrow_on_hit(e, &h);
        if (e->isDead) return;
        if (d->crit)
            for (int k = 0; k < 4; k++)
                world_spawn_particle(w, PT_CRIT, e->posX + e->motionX * (double)k / 4.0, e->posY + e->motionY * (double)k / 4.0,
                                     e->posZ + e->motionZ * (double)k / 4.0, -e->motionX, -e->motionY + 0.2, -e->motionZ, 0);
        /* audit: vanilla keeps moving after a block hit in the same tick (onHit set motion = hitVec - pos and pulled pos
         * back by 0.05 along it), so the arrow ends 0.05 short of the hit point instead of a whole step away */
        e->posX += e->motionX; e->posY += e->motionY; e->posZ += e->motionZ;
        smooth_rotation_from_motion(e);
        float f1 = 0.99f;
        if (entity_is_in_water(e)) {
            for (int i = 0; i < 4; i++)
                world_spawn_particle(w, PT_WATER_BUBBLE, e->posX - e->motionX * 0.25, e->posY - e->motionY * 0.25, e->posZ - e->motionZ * 0.25,
                                     e->motionX, e->motionY, e->motionZ, 0);
            f1 = 0.6f;
        }
        if (entity_is_wet(e)) entity_extinguish(e);
        e->motionX *= (double)f1; e->motionY *= (double)f1; e->motionZ *= (double)f1;
        if (!e->no_gravity) e->motionY -= 0.05000000074505806;
        entity_set_position(e, e->posX, e->posY, e->posZ);
        entity_do_block_collisions(e);
    }
    arrow_subclass_update(e);
}

/* EntityTippedArrow.spawnPotionParticles(n): n SPELL_MOB particles in the arrow's colour from its own Random */
static void arrow_potion_particles(Entity *e, int n) {
    ProjData *d = PD(e);
    if (d->color == -1 || n <= 0) return;
    for (int i = 0; i < n; i++) {
        double px = e->posX + (jr_next_double(R(e)) - 0.5) * (double)e->width, py = e->posY + jr_next_double(R(e)) * (double)e->height;
        double pz = e->posZ + (jr_next_double(R(e)) - 0.5) * (double)e->width;
        world_spawn_particle(e->world, PT_SPELL_MOB, px, py, pz, (double)(d->color >> 16 & 0xFF) / 255.0, (double)(d->color >> 8 & 0xFF) / 255.0,
                             (double)(d->color & 0xFF) / 255.0, 0);
    }
}

/* the subclasses' onUpdate after EntityArrow's, on both sides. EntitySpectralArrow: a client draws an instant-spell
 * particle while it flies. EntityTippedArrow: a client draws its potion particles (1 every 5 ticks in the ground, 2
 * a tick in flight); the server lets the custom effects (only those - vanilla ignores the potion type here) expire
 * after 600 ticks in the ground, and its status 0 shows each client 20 particles in the old colour
 * (arrow_handle_status). */
static void arrow_subclass_update(Entity *e) {
    ProjData *d = PD(e);
    World *w = e->world;
    if (entity_is_type(e, "spectral_arrow")) {
        if (w->is_remote && !d->in_ground) world_spawn_particle(w, PT_SPELL_INSTANT, e->posX, e->posY, e->posZ, 0.0, 0.0, 0.0, 0);
        return;
    }
    if (w->is_remote) {
        if (!d->in_ground) arrow_potion_particles(e, 2);
        else if (d->time_in_ground % 5 == 0) arrow_potion_particles(e, 1);
    } else if (d->in_ground && d->time_in_ground != 0 && d->custom_effects && d->custom_effects->count > 0 && d->time_in_ground >= 600) {
        world_set_entity_state(e, 0);
        d->potion[0] = 0;
        nbt_free(d->custom_effects); d->custom_effects = NULL;
        d->color = -1;   /* fixedColor is left as it was */
    }
}

/* EntityTippedArrow.handleStatusUpdate(0) on a client: twenty particles in the colour the effects had */
void arrow_handle_status(Entity *e, int state) {
    if (state != 0 || !e || !e->world || !e->world->is_remote || e->kind != ENT_ARROW || !e->data || !entity_is_type(e, "arrow")) return;
    ProjData *d = PD(e);
    if (d->color == -1) return;
    for (int i = 0; i < 20; i++) {
        double px = e->posX + (jr_next_double(R(e)) - 0.5) * (double)e->width, py = e->posY + jr_next_double(R(e)) * (double)e->height;
        double pz = e->posZ + (jr_next_double(R(e)) - 0.5) * (double)e->width;
        world_spawn_particle(e->world, PT_SPELL_MOB, px, py, pz, (double)(d->color >> 16 & 0xFF) / 255.0, (double)(d->color >> 8 & 0xFF) / 255.0,
                             (double)(d->color & 0xFF) / 255.0, 0);
    }
}

static void arrow_collide_with_player(Entity *e, Entity *player) {
    ProjData *d = PD(e);
    if (!d->in_ground || d->shake > 0 || !player->player) return;
    Player *p = player->player;
    int ok = d->pickup == PK_ALLOWED || (d->pickup == PK_CREATIVE_ONLY && p->is_creative);
    if (d->pickup == PK_ALLOWED) {
        ItemStack st = arrow_stack(e);
        if (!player_inv_add_stack(p, &st)) ok = 0;   /* InventoryPlayer.addItemStackToInventory */
        stack_free(&st);
    }
    if (ok) {
        entity_on_item_pickup(player, e, 1);   /* audit: the sound was at the player from World.rand */
        entity_set_dead(e);
    }
}

static void arrow_construct(Entity *e) {
    ProjData *d = PD(e);
    d->x_tile = d->y_tile = d->z_tile = -1;
    d->damage = 2.0;
    d->color = -1;
    d->duration = 200;
}

static void arrow_read(Entity *e, const Nbt *t) {
    ProjData *d = PD(e);
    d->x_tile = (int)nbt_int(t, "xTile", 0);
    d->y_tile = (int)nbt_int(t, "yTile", 0);
    d->z_tile = (int)nbt_int(t, "zTile", 0);
    d->ticks_in_ground = (int)(int16_t)nbt_int(t, "life", 0);
    d->in_tile = read_tile_name(t, &d->in_data);
    d->shake = (int)(nbt_int(t, "shake", 0) & 0xFF);
    d->in_ground = (nbt_int(t, "inGround", 0) & 0xFF) == 1;
    if (nbt_has(t, "damage")) d->damage = nbt_double(t, "damage", 2.0);
    if (nbt_has(t, "pickup")) {   /* PickupStatus.getByOrdinal: out of range -> DISALLOWED */
        int pk = (int)(int8_t)nbt_int(t, "pickup", 0);
        d->pickup = pk < 0 || pk > 2 ? PK_DISALLOWED : pk;
    } else if (nbt_has(t, "player")) d->pickup = nbt_int(t, "player", 0) ? PK_ALLOWED : PK_DISALLOWED;
    d->crit = nbt_int(t, "crit", 0) != 0;
    if (entity_is_type(e, "spectral_arrow")) {
        if (nbt_has(t, "Duration")) d->duration = (int)nbt_int(t, "Duration", 200);
        return;
    }
    const char *p = nbt_string(t, "Potion", "");
    snprintf(d->potion, sizeof d->potion, "%s", p);
    const Nbt *ce = nbt_get(t, "CustomPotionEffects");
    if (ce && ce->count) { if (d->custom_effects) nbt_free(d->custom_effects); d->custom_effects = nbt_clone(ce); }
    if (nbt_has(t, "Color")) { d->color = (int)nbt_int(t, "Color", -1); d->fixed_color = 1; }
    else arrow_refresh_color(e);
}

static void arrow_write(Entity *e, Nbt *t) {
    ProjData *d = PD(e);
    nbt_set_int(t, TAG_INT, "xTile", d->x_tile);
    nbt_set_int(t, TAG_INT, "yTile", d->y_tile);
    nbt_set_int(t, TAG_INT, "zTile", d->z_tile);
    nbt_set_int(t, TAG_SHORT, "life", (int16_t)d->ticks_in_ground);
    write_tile_name(t, d->in_tile);
    nbt_set_int(t, TAG_BYTE, "inData", (int8_t)d->in_data);
    nbt_set_int(t, TAG_BYTE, "shake", (int8_t)d->shake);
    nbt_set_int(t, TAG_BYTE, "inGround", d->in_ground ? 1 : 0);
    nbt_set_int(t, TAG_BYTE, "pickup", (int8_t)d->pickup);
    nbt_set_double(t, TAG_DOUBLE, "damage", d->damage);
    nbt_set_int(t, TAG_BYTE, "crit", d->crit);
    if (entity_is_type(e, "spectral_arrow")) { nbt_set_int(t, TAG_INT, "Duration", d->duration); return; }
    if (arrow_has_potion(d)) nbt_set_string(t, "Potion", d->potion);
    else nbt_remove(t, "Potion");
    if (d->fixed_color) nbt_set_int(t, TAG_INT, "Color", d->color);
    else nbt_remove(t, "Color");
    if (d->custom_effects) nbt_add(t, nbt_clone(d->custom_effects));
    else nbt_remove(t, "CustomPotionEffects");
}

static int arrow_get_int(const Entity *e, const char *k, int *o) {
    ProjData *d = PD(e);
    if (!strcmp(k, "arrow.in_ground")) { *o = d->in_ground; return 1; }
    if (!strcmp(k, "arrow.critical")) { *o = d->crit; return 1; }
    if (!strcmp(k, "arrow.shake")) { *o = d->shake; return 1; }
    if (!strcmp(k, "arrow.color")) { *o = d->color; return 1; }
    if (!strcmp(k, "arrow.spectral")) { *o = entity_is_type(e, "spectral_arrow"); return 1; }
    if (!strcmp(k, "arrow.pickup")) { *o = d->pickup; return 1; }
    return 0;
}
static int proj_attack_from_arrow(Entity *e, const DamageSource *s, float amount) { (void)e; (void)s; (void)amount; return 0; }
static int no_collide(const Entity *e) { (void)e; return 0; }
static float zero_eye(const Entity *e) { (void)e; return 0.0f; }

static int arrow_set_int(Entity *e, const char *k, int v) {
    if (!strcmp(k, "arrow.critical")) { PD(e)->crit = v != 0; return 1; }
    if (!strcmp(k, "arrow.color")) { PD(e)->color = v; PD(e)->fixed_color = v != -1; return 1; }
    if (!strcmp(k, "arrow.pickup")) { PD(e)->pickup = v; return 1; }   /* [blocks] EntityArrow.pickupStatus ordinal */
    if (!strcmp(k, "arrow.shake")) { PD(e)->shake = v; return 1; }     /* the client copy's own block hit (entity_net.c) */
    return 0;
}
/* EntityArrow.onUpdate on a client copy (world.isRemote), which runs the same method: Entity.onEntityUpdate's client
 * half, the facing from the motion, the in-ground test against the block it stuck in and the shake; in flight the
 * ray to the next position and the entities on the way, the move, the water's drag and gravity. What differs is what
 * the client's world answers: an EntityLivingBase (the armour stand too) refuses the hit on a client
 * (attackEntityFrom returns false there), so the arrow turns back as vanilla's does until the server's copy is
 * removed, while the other targets (boats, minecarts, hanging entities, crystals) accept it and the copy goes. No
 * pickup, no item drop and no block reaction: those are behind !world.isRemote, or the block's own. The crit trail
 * and the bubbles are this copy's own, from its own state (arrow_client_tick adds the subclasses' particles). */
static void arrow_client_update(Entity *e) {
    ProjData *d = PD(e);
    World *w = e->world;
    entity_client_base_update(e);
    if (e->isDead) return;
    if (e->prevRotationPitch == 0.0f && e->prevRotationYaw == 0.0f) {
        float f = (float)sqrt(e->motionX * e->motionX + e->motionZ * e->motionZ);
        e->rotationYaw = (float)(mh_atan2(e->motionX, e->motionZ) * RAD2DEG_F);
        e->rotationPitch = (float)(mh_atan2(e->motionY, (double)f) * RAD2DEG_F);
        e->prevRotationYaw = e->rotationYaw;
        e->prevRotationPitch = e->rotationPitch;
    }
    BState s = world_get_state(w, d->x_tile, d->y_tile, d->z_tile);
    const Block *b = bs_block(s);
    if (b->material != &MAT_AIR) {
        AABB box;
        if (b->cls->collision_box(b, s, w, d->x_tile, d->y_tile, d->z_tile, &box)) {
            box = aabb_offset(box, d->x_tile, d->y_tile, d->z_tile);
            if (e->posX > box.minX && e->posX < box.maxX && e->posY > box.minY && e->posY < box.maxY && e->posZ > box.minZ && e->posZ < box.maxZ)
                d->in_ground = 1;
        }
    }
    if (d->shake > 0) d->shake--;
    if (d->in_ground) {
        int id; int meta = block_state_to_legacy(s, &id);
        if ((BS_ID(s) != BS_ID(d->in_tile) || meta != d->in_data) && !world_collides_with_any(w, NULL, aabb_grow(e->bb, 0.05, 0.05, 0.05))) {
            d->in_ground = 0;
            e->motionX *= (double)(jr_next_float(R(e)) * 0.2f);
            e->motionY *= (double)(jr_next_float(R(e)) * 0.2f);
            e->motionZ *= (double)(jr_next_float(R(e)) * 0.2f);
            d->ticks_in_ground = 0;
            d->ticks_in_air = 0;
        } else if (++d->ticks_in_ground >= 1200) {
            e->isDead = 1;
        }
        d->time_in_ground++;
        return;
    }
    d->time_in_ground = 0;
    d->ticks_in_air++;
    Entity *shooter = projectile_thrower(e);
    RayHit h = proj_raycast_ex(e, d->ticks_in_air >= 5 ? NULL : shooter, 0.30000001192092896, RC_ALIVE);
    if (h.type == HIT_ENTITY && h.entity) {
        if (h.entity->lv || h.entity->kind == ENT_PLAYER) {
            e->motionX *= -0.10000000149011612;
            e->motionY *= -0.10000000149011612;
            e->motionZ *= -0.10000000149011612;
            e->rotationYaw += 180.0f;
            e->prevRotationYaw += 180.0f;
            d->ticks_in_air = 0;
        } else {
            (void)jr_next_float(R(e));   /* the hit sound's pitch (silent here) */
            e->isDead = 1;
            return;
        }
    } else if (h.type == HIT_BLOCK) {
        d->x_tile = h.x; d->y_tile = h.y; d->z_tile = h.z;
        BState hs = world_get_state(w, h.x, h.y, h.z);
        d->in_tile = hs;
        int id; d->in_data = block_state_to_legacy(hs, &id);
        e->motionX = (double)(float)(h.hit.x - e->posX);
        e->motionY = (double)(float)(h.hit.y - e->posY);
        e->motionZ = (double)(float)(h.hit.z - e->posZ);
        float f2 = (float)sqrt(e->motionX * e->motionX + e->motionY * e->motionY + e->motionZ * e->motionZ);
        e->posX -= e->motionX / (double)f2 * 0.05000000074505806;
        e->posY -= e->motionY / (double)f2 * 0.05000000074505806;
        e->posZ -= e->motionZ / (double)f2 * 0.05000000074505806;
        (void)jr_next_float(R(e));   /* the hit sound's pitch */
        d->in_ground = 1;
        d->shake = 7;
        d->crit = 0;
    }
    /* the critical arrow's trail, four CRIT particles along the step */
    if (d->crit)
        for (int k = 0; k < 4; k++)
            world_spawn_particle(w, PT_CRIT, e->posX + e->motionX * (double)k / 4.0, e->posY + e->motionY * (double)k / 4.0,
                                 e->posZ + e->motionZ * (double)k / 4.0, -e->motionX, -e->motionY + 0.2, -e->motionZ, 0);
    e->posX += e->motionX; e->posY += e->motionY; e->posZ += e->motionZ;
    smooth_rotation_from_motion(e);
    float f1 = 0.99f;
    if (entity_is_in_water(e)) {
        for (int i = 0; i < 4; i++)
            world_spawn_particle(w, PT_WATER_BUBBLE, e->posX - e->motionX * 0.25, e->posY - e->motionY * 0.25, e->posZ - e->motionZ * 0.25,
                                 e->motionX, e->motionY, e->motionZ, 0);
        f1 = 0.6f;
    }
    e->motionX *= (double)f1; e->motionY *= (double)f1; e->motionZ *= (double)f1;
    if (!e->no_gravity) e->motionY -= 0.05000000074505806;
    entity_set_position(e, e->posX, e->posY, e->posZ);
}

/* EntityArrow.onUpdate on a client's copy, then the subclass's (spectral glow, tipped potion particles) */
static void arrow_client_tick(Entity *e) {
    arrow_client_update(e);
    arrow_subclass_update(e);
}
const EntityVT ARROW_VT = {
    .construct = arrow_construct, .tick = arrow_tick, .client_tick = arrow_client_tick, .read_nbt = arrow_read,
    .write_nbt = arrow_write, .free_data = proj_free,
    .collide_with_player = arrow_collide_with_player, .get_int = arrow_get_int, .set_int = arrow_set_int, .attack_from = proj_attack_from_arrow,
    .can_be_collided_with = no_collide, .eye_height = zero_eye,
};

/* ================================================================== throwables */
static float throwable_gravity(const Entity *e) {
    if (entity_is_type(e, "potion")) return 0.05f;
    if (entity_is_type(e, "xp_bottle")) return 0.07f;
    return 0.03f;
}

void thrown_set_item(Entity *p, ItemStack st) {
    ProjData *d = PD(p);
    stack_free(&d->item);
    d->item = st;
}

Entity *throwable_create(World *w, const char *name, Entity *thrower) {
    Entity *p = entity_create_by_name(w, name);
    if (!p || !p->data) return p;
    ProjData *d = PD(p);
    if (thrower) {
        d->shooter_id = thrower->id;
        if (entity_is_type(p, "llama_spit")) {
            d->owner_most = thrower->uuid_most; d->owner_least = thrower->uuid_least; d->has_owner = 1;
            entity_set_position(p, thrower->posX - (double)(thrower->width + 1.0f) * 0.5 * (double)mh_sin(thrower->renderYawOffset * RAD),
                                thrower->posY + (double)entity_get_eye_height(thrower) - 0.10000000149011612,
                                thrower->posZ + (double)(thrower->width + 1.0f) * 0.5 * (double)mh_cos(thrower->renderYawOffset * RAD));
        } else {
            entity_set_position(p, thrower->posX, thrower->posY + (double)entity_get_eye_height(thrower) - 0.10000000149011612, thrower->posZ);
            if (entity_is_type(p, "ender_pearl")) d->perl_thrower_id = thrower->id;   /* EntityEnderPearl.perlThrower */
        }
    }
    return p;
}

static void throwable_construct(Entity *e) { ProjData *d = PD(e); d->x_tile = d->y_tile = d->z_tile = -1; }

/* EntitySnowball / EntityEgg.handleStatusUpdate(3) on a client: the server's impact - eight SNOWBALL particles, or
 * eight egg ITEM_CRACKs flung at up to 0.04 from the copy's own Random */
void throwable_handle_status(Entity *e, int state) {
    if (state != 3 || !e || !e->world || !e->world->is_remote || !e->type) return;
    World *w = e->world;
    if (entity_is_type(e, "snowball")) {
        for (int i = 0; i < 8; i++) world_spawn_particle(w, PT_SNOWBALL, e->posX, e->posY, e->posZ, 0.0, 0.0, 0.0, 0);
    } else if (entity_is_type(e, "egg")) {
        for (int i = 0; i < 8; i++) {
            double vx = ((double)jr_next_float(R(e)) - 0.5) * 0.08, vy = ((double)jr_next_float(R(e)) - 0.5) * 0.08,
                   vz = ((double)jr_next_float(R(e)) - 0.5) * 0.08;
            world_spawn_particle(w, PT_ITEM_CRACK, e->posX, e->posY, e->posZ, vx, vy, vz, I_EGG);
        }
    }
}

static void throwable_impact(Entity *e, RayHit *h) {
    World *w = e->world;
    Entity *thrower = projectile_thrower(e);
    ProjData *d = PD(e);
    if (entity_is_type(e, "snowball")) {
        if (h->type == HIT_ENTITY) {
            DamageSource s = unscaled(ds_thrown(e, thrower));
            entity_attack_from(h->entity, &s, entity_is_type(h->entity, "blaze") ? 3.0f : 0.0f);
        }
        /* setEntityState(3) -> each client's EntitySnowball.handleStatusUpdate: 8 snowball particles
         * (throwable_handle_status) */
        world_set_entity_state(e, 3);
        entity_set_dead(e);
    } else if (entity_is_type(e, "egg")) {
        if (h->type == HIT_ENTITY) { DamageSource s = unscaled(ds_thrown(e, thrower)); entity_attack_from(h->entity, &s, 0.0f); }
        if (jr_next_int_n(R(e), 8) == 0) {
            int n = 1;
            if (jr_next_int_n(R(e), 32) == 0) n = 4;
            for (int j = 0; j < n; j++) {
                Entity *c = entity_create_by_name(w, "chicken");
                if (!c) continue;
                ageable_set_growing_age(c, -24000);
                entity_set_location_and_angles(c, e->posX, e->posY, e->posZ, e->rotationYaw, 0.0f);
                world_add_entity(w, c);
            }
        }
        /* setEntityState(3) -> each client's EntityEgg.handleStatusUpdate: 8 egg item-crack particles
         * (throwable_handle_status) */
        world_set_entity_state(e, 3);
        entity_set_dead(e);
    } else if (entity_is_type(e, "ender_pearl")) {
        if (h->type == HIT_ENTITY) {
            /* perlThrower: set by the throwing constructor only (not after a reload) */
            if (d->perl_thrower_id && h->entity->id == d->perl_thrower_id) return;
            DamageSource s = unscaled(ds_thrown(e, thrower));
            entity_attack_from(h->entity, &s, 0.0f);
        }
        /* a pearl hitting an END_GATEWAY block: TileEntityEndGateway.teleportEntity(thrower) (enter_block criterion for a
         * player) and the pearl is removed; without a thrower the pearl itself is teleported and lives on */
        if (h->type == HIT_BLOCK && BS_ID(world_get_state(w, h->x, h->y, h->z)) == ID_END_GATEWAY) {
            if (thrower) {
                if (thrower->kind == ENT_PLAYER && thrower->player) adv_trigger_enter_block(thrower->player, world_get_state(w, h->x, h->y, h->z));
                end_gateway_teleport_entity(w, h->x, h->y, h->z, thrower);
                entity_set_dead(e);
                return;
            }
            end_gateway_teleport_entity(w, h->x, h->y, h->z, e);
            return;
        }
        for (int i = 0; i < 32; i++) {
            double rv0 = jr_next_double(R(e));
            double rv1 = jr_next_gaussian(R(e));
            double rv2 = jr_next_gaussian(R(e));
            world_spawn_particle(w, PT_PORTAL, e->posX, e->posY + rv0 * 2.0, e->posZ, rv1, 0.0, rv2, 0);
        }
        /* audit: a player thrower only teleports when connected, in this world and not sleeping; otherwise nothing
         * happens (the non-player branch is for mobs only) */
        if (thrower && thrower->kind == ENT_PLAYER) {
            if (!(thrower->player && !thrower->player->dead && thrower->world == w && !thrower->player->sleeping)) { entity_set_dead(e); return; }
            /* Forge: EnderTeleportEvent(thrower, pearl's position, 5) - cancelled, nothing of the landing happens; its
             * target and damage are what the landing uses */
            double tx = e->posX, ty = e->posY, tz = e->posZ;
            float dmg = 5.0f;
            if (!mods_event_ender_teleport(thrower, &tx, &ty, &tz, &dmg)) { entity_set_dead(e); return; }
            if (jr_next_float(R(e)) < 0.05f && gamerule_bool(w, "doMobSpawning", 1)) {
                Entity *m = entity_create_by_name(w, "endermite");
                if (m) {
                    void endermite_set_player_spawned(Entity *e, int v);
                    endermite_set_player_spawned(m, 1);
                    entity_set_location_and_angles(m, thrower->posX, thrower->posY, thrower->posZ, thrower->rotationYaw, thrower->rotationPitch);
                    world_add_entity(w, m);
                }
            }
            if (thrower->riding) entity_dismount(thrower);
            entity_set_position(thrower, tx, ty, tz);
            thrower->fallDistance = 0.0f;
            entity_attack(thrower, DMG_FALL, dmg);
        } else if (thrower) {
            entity_set_position(thrower, e->posX, e->posY, e->posZ);
            thrower->fallDistance = 0.0f;
        }
        entity_set_dead(e);
    } else if (entity_is_type(e, "potion")) {
        const ItemStack *st = &d->item;
        if (stack_empty(st)) { entity_set_dead(e); return; }
        char type[160];   /* getPotionFromItem == WATER, by the canonical ResourceLocation */
        potion_type_canonical(st->tag ? nbt_string(st->tag, "Potion", NULL) : NULL, type, sizeof type);
        PotionSpec sp[4];
        int water = !strcmp(type, "minecraft:water") && potion_effects_from_stack(st, sp, 4) == 0;
        if (water && h->type == HIT_BLOCK) {
            static const int off[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
            int x = h->x + off[h->face][0], y = h->y + off[h->face][1], z = h->z + off[h->face][2];
            /* EntityPotion.extinguishFires -> World.extinguishFire: event 1009 (fizz) + air */
            if (BS_ID(world_get_state(w, x, y, z)) == ID_FIRE) { world_play_event(w, NULL, 1009, x, y, z, 0); world_set_air(w, x, y, z); }
            for (int f = 2; f < 6; f++) {
                int ax = x + off[f][0], ay = y, az = z + off[f][2];
                if (BS_ID(world_get_state(w, ax, ay, az)) == ID_FIRE) { world_play_event(w, NULL, 1009, ax, ay, az, 0); world_set_air(w, ax, ay, az); }
            }
        }
        potion_splash(e, st, h->type == HIT_ENTITY ? h->entity : NULL, st->id == I_LINGERING_POTION);
        entity_set_dead(e);
    } else if (entity_is_type(e, "xp_bottle")) {
        world_play_event(w, NULL, 2002, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ), 3694022);
        int i = 3 + jr_next_int_n(&w->rand, 5) + jr_next_int_n(&w->rand, 5);
        while (i > 0) {
            int j = xp_orb_split(i);
            i -= j;
            entity_spawn_xp_orb(w, e->posX, e->posY, e->posZ, j);
        }
        entity_set_dead(e);
    } else {
        entity_set_dead(e);
    }
}

/* EntityThrowable.onUpdate ray cast. rayTraceBlocks(from, to) also stops at blocks without a collision box (tall
 * grass, flowers, portal). The thrower is dodged through ignoreEntity: while ticksExisted < 2 the FIRST collidable
 * entity in the search box becomes ignoreEntity; ignoreTime is reset to 2 whenever the last collidable entity looked at
 * was ignoreEntity (or was just picked), otherwise it counts down and the entity is forgotten after it passes 0. */
static RayHit throwable_raycast(Entity *e) {
    ProjData *d = PD(e);
    World *w = e->world;
    Vec3d from = v3d(e->posX, e->posY, e->posZ);
    Vec3d to = v3d(e->posX + e->motionX, e->posY + e->motionY, e->posZ + e->motionZ);
    RayHit h = world_ray_trace(w, from, to, 0, 0, 0);
    if (h.type != HIT_MISS) to = h.hit;
    Entity *list[64];
    HitCtx c = {e, NULL, RC_ANY_ENTITY};   /* NOT_SPECTATING only; canBeCollidedWith is tested in the loop */
    int n = world_entities_in_aabb_parts(w, e, aabb_grow(aabb_expand(e->bb, e->motionX, e->motionY, e->motionZ), 1.0, 1.0, 1.0), hit_filter, &c, list, 64);
    Entity *thrower = projectile_thrower(e);
    Entity *best = NULL;
    double bd = 0.0;
    Vec3d bh = to;
    int bl = 0;
    for (int i = 0; i < n; i++) {
        Entity *o = list[i];
        if (!entity_can_be_collided_with(o)) continue;
        if (d->ignore_id && o->id == d->ignore_id) { bl = 1; continue; }
        if (thrower && e->ticksExisted < 2 && !d->ignore_id) { d->ignore_id = o->id; bl = 1; continue; }
        bl = 0;
        AABB bb = aabb_grow(o->bb, 0.30000001192092896, 0.30000001192092896, 0.30000001192092896);
        Vec3d hv; Facing f;
        if (!aabb_intercept(bb, from, to, &hv, &f)) continue;
        double dd = v3d_dist2(from, hv);
        if (dd < bd || bd == 0.0) { best = o; bd = dd; bh = hv; }
    }
    if (d->ignore_id) {
        if (bl) d->ignore_time = 2;
        else if (d->ignore_time-- <= 0) d->ignore_id = 0;
    }
    if (best) { h.type = HIT_ENTITY; h.entity = best; h.hit = bh; }
    return h;
}

/* EntityThrowable.onUpdate's ray trace and onImpact on a client's copy (entity_net.c, tick_projectile). Everything
 * the impacts do is behind !world.isRemote except EntityEnderPearl.onImpact's 32 portal particles, which the client's
 * copy makes from its own Random wherever its own ray trace meets something - not its perlThrower, and not an end
 * gateway (the client's TileEntityEndGateway.teleportEntity does nothing; a known thrower ends the copy there). */
void throwable_client_impact(Entity *e) {
    if (!e || !e->data || !entity_is_type(e, "ender_pearl")) return;
    World *w = e->world;
    ProjData *d = PD(e);
    RayHit h = throwable_raycast(e);
    if (h.type == HIT_MISS) return;
    if (h.type == HIT_BLOCK && BS_ID(world_get_state(w, h.x, h.y, h.z)) == ID_PORTAL) return;   /* setPortal */
    if (h.type == HIT_ENTITY && d->perl_thrower_id && h.entity->id == d->perl_thrower_id) return;
    if (h.type == HIT_BLOCK && BS_ID(world_get_state(w, h.x, h.y, h.z)) == ID_END_GATEWAY) {
        if (projectile_thrower(e)) e->isDead = 1;
        return;
    }
    for (int i = 0; i < 32; i++) {
        double rv0 = jr_next_double(R(e));
        double rv1 = jr_next_gaussian(R(e));
        double rv2 = jr_next_gaussian(R(e));
        world_spawn_particle(w, PT_PORTAL, e->posX, e->posY + rv0 * 2.0, e->posZ, rv1, 0.0, rv2, 0);
    }
}

static void throwable_tick(Entity *e) {
    ProjData *d = PD(e);
    World *w = e->world;
    if (entity_is_type(e, "ender_pearl")) {
        Entity *t = projectile_thrower(e);
        if (t && t->kind == ENT_PLAYER && !entity_is_alive(t)) { entity_set_dead(e); return; }
    }
    e->lastTickPosX = e->posX; e->lastTickPosY = e->posY; e->lastTickPosZ = e->posZ;
    entity_base_update(e);
    if (e->isDead) return;
    if (d->shake > 0) d->shake--;
    if (d->in_ground) {
        if (BS_ID(world_get_state(w, d->x_tile, d->y_tile, d->z_tile)) == BS_ID(d->in_tile)) {
            if (++d->ticks_in_ground == 1200) entity_set_dead(e);
            return;
        }
        d->in_ground = 0;
        e->motionX *= (double)(jr_next_float(R(e)) * 0.2f);
        e->motionY *= (double)(jr_next_float(R(e)) * 0.2f);
        e->motionZ *= (double)(jr_next_float(R(e)) * 0.2f);
        d->ticks_in_ground = 0;
        d->ticks_in_air = 0;
    } else {
        d->ticks_in_air++;
    }
    RayHit h = throwable_raycast(e);
    if (h.type != HIT_MISS) {
        if (h.type == HIT_BLOCK && BS_ID(world_get_state(w, h.x, h.y, h.z)) == ID_PORTAL) {
            entity_set_portal(e, h.x, h.y, h.z);
        } else {
            /* ForgeEventFactory.onProjectileImpact: ProjectileImpactEvent.Throwable */
            if (mods_event_projectile_impact(e, h.type == HIT_ENTITY ? 2 : 1, h.x, h.y, h.z, h.entity)) throwable_impact(e, &h);
            if (e->isDead) return;
        }
    }
    e->posX += e->motionX; e->posY += e->motionY; e->posZ += e->motionZ;
    smooth_rotation_from_motion(e);
    float f1 = 0.99f;
    if (entity_is_in_water(e)) {
        for (int j = 0; j < 4; j++)
            world_spawn_particle(w, PT_WATER_BUBBLE, e->posX - e->motionX * 0.25, e->posY - e->motionY * 0.25, e->posZ - e->motionZ * 0.25,
                                 e->motionX, e->motionY, e->motionZ, 0);
        f1 = 0.8f;
    }
    e->motionX *= (double)f1; e->motionY *= (double)f1; e->motionZ *= (double)f1;
    if (!e->no_gravity) e->motionY -= (double)throwable_gravity(e);
    entity_set_position(e, e->posX, e->posY, e->posZ);
}

static void throwable_read(Entity *e, const Nbt *t) {
    ProjData *d = PD(e);
    d->x_tile = (int)nbt_int(t, "xTile", 0);
    d->y_tile = (int)nbt_int(t, "yTile", 0);
    d->z_tile = (int)nbt_int(t, "zTile", 0);
    d->in_tile = read_tile_name(t, &d->in_data);
    d->shake = (int)(nbt_int(t, "shake", 0) & 0xFF);
    d->in_ground = (nbt_int(t, "inGround", 0) & 0xFF) == 1;
    snprintf(d->owner_name, sizeof d->owner_name, "%s", nbt_string(t, "ownerName", ""));
    if (entity_is_type(e, "potion")) {
        const Nbt *p = nbt_get(t, "Potion");
        stack_free(&d->item);
        d->item = p ? stack_from_nbt(p) : (ItemStack){0};
        if (stack_empty(&d->item)) entity_set_dead(e);
    }
}
static void throwable_write(Entity *e, Nbt *t) {
    ProjData *d = PD(e);
    nbt_set_int(t, TAG_INT, "xTile", d->x_tile);
    nbt_set_int(t, TAG_INT, "yTile", d->y_tile);
    nbt_set_int(t, TAG_INT, "zTile", d->z_tile);
    write_tile_name(t, d->in_tile);
    nbt_set_int(t, TAG_BYTE, "shake", (int8_t)d->shake);
    nbt_set_int(t, TAG_BYTE, "inGround", d->in_ground ? 1 : 0);
    /* EntityThrowable.writeEntityToNBT: a player thrower's name becomes throwerName the first time it is saved */
    Entity *thrower = d->shooter_id ? world_entity_by_id(e->world, d->shooter_id) : NULL;
    if (!d->owner_name[0] && thrower && thrower->kind == ENT_PLAYER)
        snprintf(d->owner_name, sizeof d->owner_name, "%s", entity_player_name(thrower));
    nbt_set_string(t, "ownerName", d->owner_name);
    if (entity_is_type(e, "potion") && !stack_empty(&d->item)) nbt_add(t, stack_to_nbt(&d->item, "Potion"));
}
static const ItemStack *thrown_display(const Entity *e) {
    static SC_THREAD_LOCAL ItemStack icons[6];
    ProjData *d = PD(e);
    if (entity_is_type(e, "potion")) return &d->item;
    int id = entity_is_type(e, "snowball") ? I_SNOWBALL : entity_is_type(e, "egg") ? I_EGG : entity_is_type(e, "ender_pearl") ? I_ENDER_PEARL
           : entity_is_type(e, "xp_bottle") ? I_XP_BOTTLE : 0;
    int slot = id % 6;
    icons[slot] = (ItemStack){id, id ? 1 : 0, 0, NULL, 0, 0};
    return &icons[slot];
}
static int thrown_get_int(const Entity *e, const char *k, int *o) {
    const ItemStack *s = thrown_display(e);
    if (!strcmp(k, "thrown.item_id")) { *o = stack_empty(s) ? 0 : s->id; return 1; }
    if (!strcmp(k, "thrown.item_damage")) { *o = stack_empty(s) ? 0 : s->damage; return 1; }
    return 0;
}

static int thrown_set_stack(Entity *e, const char *k, ItemStack st) {
    if (strcmp(k, "thrown.item") || !entity_is_type(e, "potion")) return 0;
    stack_free(&PD(e)->item);
    PD(e)->item = st;
    return 1;
}
const EntityVT THROWABLE_VT = {
    .construct = throwable_construct, .tick = throwable_tick, .read_nbt = throwable_read, .write_nbt = throwable_write,
    .free_data = proj_free, .display_item = thrown_display, .get_int = thrown_get_int, .set_stack = thrown_set_stack, .attack_from = proj_attack_from_arrow,
    .can_be_collided_with = no_collide,
};

/* ================================================================== llama spit */
static void spit_tick(Entity *e) {
    ProjData *d = PD(e);
    World *w = e->world;
    /* the 7 spit particles are the client's: its EntityLlamaSpit(world, x, y, z, vx, vy, vz) constructor, which
     * handleSpawnObject calls (net_client.c) */
    entity_base_update(e);
    if (e->isDead) return;
    /* restoreOwnerFromSave: once, a llama with that UUID within 15 blocks */
    if (d->spit_owner_pending) {
        d->spit_owner_pending = 0;
        Entity *local[64], **list;
        int n;
        list = world_entities_in_aabb_alloc(w, NULL, aabb_grow(e->bb, 15.0, 15.0, 15.0), NULL, NULL, local, 64, &n);
        for (int i = 0; i < n; i++)
            if (entity_is_type(list[i], "llama") && list[i]->uuid_most == d->owner_most && list[i]->uuid_least == d->owner_least) {
                d->shooter_id = list[i]->id;
                break;
            }
        if (list != local) free(list);
    }
    Entity *owner = projectile_thrower(e);
    /* getHitEntity: every non-spectator entity but the owner (no canBeCollidedWith test); blocks without a
     * bounding box stop the spit too */
    RayHit h = proj_raycast_ex(e, owner, 0.30000001192092896, RC_ALL_BLOCKS | RC_ANY_ENTITY);
    if (h.type != HIT_MISS) {
        if (h.type == HIT_ENTITY && owner) {
            DamageSource s = ds_indirect_mob(e, owner);
            entity_attack_from(h.entity, &s, 1.0f);
        }
        entity_set_dead(e);
        return;
    }
    e->posX += e->motionX; e->posY += e->motionY; e->posZ += e->motionZ;
    smooth_rotation_from_motion(e);
    if (!world_is_material_in_bb(w, e->bb, &MAT_AIR)) { entity_set_dead(e); return; }
    if (e->inWater || entity_is_in_water(e)) { entity_set_dead(e); return; }
    e->motionX *= (double)0.99f; e->motionY *= (double)0.99f; e->motionZ *= (double)0.99f;
    if (!e->no_gravity) e->motionY -= (double)0.06f;
    entity_set_position(e, e->posX, e->posY, e->posZ);
}
static void spit_read(Entity *e, const Nbt *t) {
    const Nbt *o = nbt_get(t, "Owner");
    if (o) PD(e)->has_owner = nbt_get_uuid(o, "OwnerUUID", &PD(e)->owner_most, &PD(e)->owner_least);
    PD(e)->spit_owner_pending = PD(e)->has_owner;
}
static void spit_write(Entity *e, Nbt *t) {
    ProjData *d = PD(e);
    if (!d->has_owner) return;
    Nbt *o = nbt_new(TAG_COMPOUND, "Owner");
    nbt_set_uuid(o, "OwnerUUID", d->owner_most, d->owner_least);
    nbt_add(t, o);
}
const EntityVT SPIT_VT = { .tick = spit_tick, .read_nbt = spit_read, .write_nbt = spit_write, .attack_from = proj_attack_from_arrow,
                           .can_be_collided_with = no_collide };

/* ================================================================== fireballs */
Entity *fireball_create(World *w, const char *name, Entity *shooter, double ax, double ay, double az) {
    Entity *f = entity_create_by_name(w, name);
    if (!f) return NULL;
    ProjData *d = PD(f);
    if (shooter) {
        d->shooter_id = shooter->id;
        entity_set_location_and_angles(f, shooter->posX, shooter->posY, shooter->posZ, shooter->rotationYaw, shooter->rotationPitch);
    }
    f->motionX = f->motionY = f->motionZ = 0.0;
    ax += jr_next_gaussian(R(f)) * 0.4;
    ay += jr_next_gaussian(R(f)) * 0.4;
    az += jr_next_gaussian(R(f)) * 0.4;
    double d3 = (double)(float)sqrt(ax * ax + ay * ay + az * az);   /* audit: MathHelper.sqrt is float precision */
    if (d3 > 0) { d->ax = ax / d3 * 0.1; d->ay = ay / d3 * 0.1; d->az = az / d3 * 0.1; }
    return f;
}
void fireball_set_explosion_power(Entity *fb, int power) { if (fb && fb->data && entity_is_type(fb, "fireball")) PD(fb)->explosion_power = power; }
void wither_skull_set_invulnerable(Entity *s, int v) { if (s && s->data && entity_is_type(s, "wither_skull")) PD(s)->skull_invulnerable = v; }

static void fireball_construct(Entity *e) { PD(e)->explosion_power = 1; }

/* DamageSource.causeFireballDamage: "onFire" (fireball, fireball) without a shooter, else "fireball" (fireball,
 * shooter); fire + projectile, never difficulty scaled (EntityDamageSourceIndirect) */
static DamageSource fireball_source(Entity *e, Entity *shooter) {
    DamageSource s = unscaled(ds_fireball(e, shooter));
    if (!shooter) s.source = e;
    return s;
}

static void fireball_impact(Entity *e, RayHit *h) {
    World *w = e->world;
    Entity *shooter = projectile_thrower(e);
    int griefing = gamerule_bool(w, "mobGriefing", 1);
    if (entity_is_type(e, "fireball")) {
        if (h->type == HIT_ENTITY) {
            DamageSource s = fireball_source(e, shooter);
            entity_attack_from(h->entity, &s, 6.0f);
            combat_apply_thorns(h->entity, shooter);   /* applyEnchantments, whether or not the hit did damage */
        }
        world_new_explosion(w, NULL, e->posX, e->posY, e->posZ, (float)PD(e)->explosion_power, griefing, griefing);
        entity_set_dead(e);
    } else if (entity_is_type(e, "small_fireball")) {
        if (h->type == HIT_ENTITY) {
            if (!h->entity->isImmuneToFire) {
                DamageSource s = fireball_source(e, shooter);
                if (entity_attack_from(h->entity, &s, 5.0f)) {
                    combat_apply_thorns(h->entity, shooter);   /* applyEnchantments */
                    entity_set_fire(h->entity, 5);
                }
            }
        } else {
            int flag = 1;
            if (shooter && shooter->lv && shooter->lv->is_mob) flag = griefing;
            if (flag) {
                static const int off[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
                int x = h->x + off[h->face][0], y = h->y + off[h->face][1], z = h->z + off[h->face][2];
                if (world_is_air(w, x, y, z)) world_set_state(w, x, y, z, block_by_id(ID_FIRE)->default_state, 3);
            }
        }
        entity_set_dead(e);
    } else if (entity_is_type(e, "dragon_fireball")) {
        if (h->type != HIT_ENTITY || h->entity != shooter) {
            Entity *area_effect_cloud_create(World *w, double x, double y, double z);
            void area_effect_cloud_setup(Entity *cloud, float radius, float radius_on_use, int wait, int duration, int radius_per_tick_neg);
            void area_effect_cloud_add_effect(Entity *cloud, int potion, int duration, int amplifier, int ambient, int particles);
            void area_effect_cloud_set_owner(Entity *cloud, Entity *owner, int particle);
            Entity *c = area_effect_cloud_create(w, e->posX, e->posY, e->posZ);
            if (c) {
                area_effect_cloud_set_owner(c, shooter, PT_DRAGON_BREATH);
                /* audit: default waitTime 20, radiusPerTick = (7 - 3) / 600 (the cloud grows) */
                area_effect_cloud_setup(c, 3.0f, 0.0f, 20, 600, 2);
                area_effect_cloud_add_effect(c, EFF_INSTANT_DAMAGE, 1, 1, 0, 1);
                /* the cloud moves onto the first living entity (grow(4, 2, 4)) closer than 4 blocks */
                Entity *local[64], **list;
                HitCtx hc = {NULL, NULL, RC_ANY_ENTITY};
                int n;
                list = world_entities_in_aabb_alloc(w, NULL, aabb_grow(e->bb, 4.0, 2.0, 4.0), hit_filter, &hc, local, 64, &n);
                for (int i = 0; i < n; i++) {
                    if (!entity_is_living(list[i]) || entity_dist_sq(e, list[i]) >= 16.0) continue;
                    entity_set_position(c, list[i]->posX, list[i]->posY, list[i]->posZ);
                    break;
                }
                if (list != local) free(list);
                world_play_event(w, NULL, 2006, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ), 0);
                world_add_entity(w, c);
            }
            entity_set_dead(e);
        }
    } else if (entity_is_type(e, "wither_skull")) {
        if (h->type == HIT_ENTITY) {
            Entity *t = h->entity;
            if (shooter) {
                DamageSource s = ds_mob(shooter);
                if (entity_attack_from(t, &s, 8.0f)) {
                    if (entity_is_alive(t)) combat_apply_thorns(t, shooter);
                    else living_heal(shooter, 5.0f);
                }
            } else {
                DamageSource s = ds_generic(DMG_MAGIC);
                entity_attack_from(t, &s, 5.0f);
            }
            if (entity_is_living(t)) {
                int i = w->info.difficulty == 2 ? 10 : w->info.difficulty == 3 ? 40 : 0;
                if (i > 0) entity_add_potion(t, EFF_WITHER, 20 * i, 1, 0, 1);
            }
        }
        world_new_explosion(w, e, e->posX, e->posY, e->posZ, 1.0f, 0, griefing);
        entity_set_dead(e);
    }
}

static void fireball_tick(Entity *e) {
    ProjData *d = PD(e);
    World *w = e->world;
    Entity *shooter = projectile_thrower(e);
    if ((d->shooter_id && (!shooter || shooter->isDead)) || !world_is_chunk_loaded(w, floor_i(e->posX) >> 4, floor_i(e->posZ) >> 4)) {
        entity_set_dead(e);
        return;
    }
    entity_base_update(e);
    if (e->isDead) return;
    int fiery = !entity_is_type(e, "dragon_fireball") && !entity_is_type(e, "wither_skull");
    if (fiery) entity_set_fire(e, 1);
    d->ticks_in_air++;
    RayHit h = proj_raycast(e, d->ticks_in_air >= 25 ? NULL : shooter, 0.30000001192092896);
    /* ForgeEventFactory.onProjectileImpact: ProjectileImpactEvent.Fireball */
    if (h.type != HIT_MISS && mods_event_projectile_impact(e, h.type == HIT_ENTITY ? 2 : 1, h.x, h.y, h.z, h.entity)) {
        fireball_impact(e, &h);
        if (e->isDead) return;
    }
    e->posX += e->motionX; e->posY += e->motionY; e->posZ += e->motionZ;
    rotate_towards_movement(e, 0.2f);
    float f = entity_is_type(e, "wither_skull") && d->skull_invulnerable ? 0.73f : 0.95f;
    if (entity_is_in_water(e)) {
        for (int i = 0; i < 4; i++)
            world_spawn_particle(w, PT_WATER_BUBBLE, e->posX - e->motionX * 0.25, e->posY - e->motionY * 0.25, e->posZ - e->motionZ * 0.25,
                                 e->motionX, e->motionY, e->motionZ, 0);
        f = 0.8f;
    }
    e->motionX += d->ax; e->motionY += d->ay; e->motionZ += d->az;
    e->motionX *= (double)f; e->motionY *= (double)f; e->motionZ *= (double)f;
    /* getParticleType: DRAGON_BREATH for the dragon fireball, SMOKE_NORMAL otherwise (audit: wither skulls too) */
    world_spawn_particle(w, entity_is_type(e, "dragon_fireball") ? PT_DRAGON_BREATH : PT_SMOKE_NORMAL, e->posX, e->posY + 0.5, e->posZ, 0, 0, 0, 0);
    entity_set_position(e, e->posX, e->posY, e->posZ);
}

/* EntityFireball.accelerationX/Y/Z (EntityTrackerEntry sends them * 8000); 1 when e is a fireball */
int projectile_fireball_acceleration(Entity *e, double out[3]) {
    if (!e || !e->data || !e->type || !(e->type->flags & ETF_PROJECTILE) || e->type->data_size != sizeof(ProjData)) return 0;
    if (!entity_is_type(e, "fireball") && !entity_is_type(e, "small_fireball") && !entity_is_type(e, "dragon_fireball") &&
        !entity_is_type(e, "wither_skull")) return 0;
    out[0] = PD(e)->ax; out[1] = PD(e)->ay; out[2] = PD(e)->az;
    return 1;
}

/* NetHandlerPlayClient.handleSpawnObject's new EntityFireball(world, x, y, z, speedX / 8000, ...): the constructor
 * makes the acceleration a tenth of a block per tick along the direction it was handed */
void projectile_fireball_set_acceleration(Entity *e, double ax, double ay, double az) {
    double a[3];
    if (!projectile_fireball_acceleration(e, a)) return;
    double d0 = (double)(float)sqrt(ax * ax + ay * ay + az * az);   /* MathHelper.sqrt */
    if (d0 == 0.0) return;
    ProjData *d = PD(e);
    d->ax = ax / d0 * 0.1; d->ay = ay / d0 * 0.1; d->az = az / d0 * 0.1;
}

/* EntityFireball.onUpdate on a WorldClient (world.isRemote lets every fireball through): the flight between two
 * tracker updates - motion, the acceleration, the drag (0.8 in water, with bubbles), the smoke or dragon's breath
 * trail - with no impact, which only the server acts on */
void projectile_fireball_client_tick(Entity *e) {
    if (!e || !e->data) return;
    ProjData *d = PD(e);
    World *w = e->world;
    d->ticks_in_air++;
    e->posX += e->motionX; e->posY += e->motionY; e->posZ += e->motionZ;
    rotate_towards_movement(e, 0.2f);
    float f = entity_is_type(e, "wither_skull") && entity_get_int(e, "wither_skull.invulnerable", 0) ? 0.73f : 0.95f;
    if (entity_is_in_water(e)) {
        for (int i = 0; i < 4; i++)
            world_spawn_particle(w, PT_WATER_BUBBLE, e->posX - e->motionX * 0.25, e->posY - e->motionY * 0.25, e->posZ - e->motionZ * 0.25,
                                 e->motionX, e->motionY, e->motionZ, 0);
        f = 0.8f;
    }
    e->motionX += d->ax; e->motionY += d->ay; e->motionZ += d->az;
    e->motionX *= (double)f; e->motionY *= (double)f; e->motionZ *= (double)f;
    world_spawn_particle(w, entity_is_type(e, "dragon_fireball") ? PT_DRAGON_BREATH : PT_SMOKE_NORMAL, e->posX, e->posY + 0.5, e->posZ, 0, 0, 0, 0);
    entity_set_position(e, e->posX, e->posY, e->posZ);
}

static int fireball_attack_from(Entity *e, const DamageSource *s, float amount) {
    (void)amount;
    if (e->invulnerable && s->type != DMG_OUT_OF_WORLD && !(s->flags & DS_CREATIVE)) return 0;   /* isEntityInvulnerable */
    if (entity_is_type(e, "small_fireball") || entity_is_type(e, "dragon_fireball") || entity_is_type(e, "wither_skull")) return 0;
    e->velocity_changed = 1;
    if (s->source) {
        Vec3d look = entity_look(s->source, 1.0f);
        e->motionX = look.x; e->motionY = look.y; e->motionZ = look.z;
        ProjData *d = PD(e);
        d->ax = e->motionX * 0.1; d->ay = e->motionY * 0.1; d->az = e->motionZ * 0.1;
        if (entity_is_living(s->source)) d->shooter_id = s->source->id;
        return 1;
    }
    return 0;
}
static int fireball_collidable(const Entity *e) { return entity_is_type(e, "fireball"); }
static float fireball_brightness_unused(const Entity *e) { (void)e; return 0.0f; }

static void fireball_read(Entity *e, const Nbt *t) {
    ProjData *d = PD(e);
    const Nbt *p = nbt_get(t, "power");
    if (p && p->type == TAG_LIST && p->count == 3) {
        d->ax = p->children[0]->v.d; d->ay = p->children[1]->v.d; d->az = p->children[2]->v.d;
    }
    const Nbt *dir = nbt_get(t, "direction");
    if (dir && dir->type == TAG_LIST && dir->count == 3) {
        e->motionX = dir->children[0]->v.d; e->motionY = dir->children[1]->v.d; e->motionZ = dir->children[2]->v.d;
    } else {
        entity_set_dead(e);
    }
    d->life = (int)nbt_int(t, "life", 0);
    if (entity_is_type(e, "fireball") && nbt_has(t, "ExplosionPower")) d->explosion_power = (int)nbt_int(t, "ExplosionPower", 1);
}
static void fireball_write(Entity *e, Nbt *t) {
    ProjData *d = PD(e);
    nbt_add(t, nbt_double_list("direction", e->motionX, e->motionY, e->motionZ));
    nbt_add(t, nbt_double_list("power", d->ax, d->ay, d->az));
    nbt_set_int(t, TAG_INT, "life", d->life);
    if (entity_is_type(e, "fireball")) nbt_set_int(t, TAG_INT, "ExplosionPower", d->explosion_power);
}
static int fireball_get_int(const Entity *e, const char *k, int *o) {
    if (!strcmp(k, "wither_skull.invulnerable")) { *o = PD(e)->skull_invulnerable; return 1; }
    return 0;
}

static int fireball_set_int(Entity *e, const char *k, int v) {
    if (!strcmp(k, "wither_skull.invulnerable")) { PD(e)->skull_invulnerable = v != 0; return 1; }
    return 0;
}
const EntityVT FIREBALL_VT = {
    .construct = fireball_construct, .tick = fireball_tick, .attack_from = fireball_attack_from, .can_be_collided_with = fireball_collidable,
    .read_nbt = fireball_read, .write_nbt = fireball_write, .get_int = fireball_get_int, .set_int = fireball_set_int,
};

/* ================================================================== shulker bullet
 * EntityShulkerBullet: the bullet does not home in - it walks a stepped axis-aligned path around obstacles
 * (selectNextMoveDirection), re-picking a direction every "steps" ticks, when the next block is solid, or once it has
 * lined up with the target on the current axis. d->dir is an EnumFacing index, -1 for null. */
static const int BULLET_OFF[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
/* EnumFacing.Axis: 0 = X, 1 = Y, 2 = Z (-1 = null) */
static int bullet_face_axis(int f) { return f < 0 ? -1 : f <= 1 ? 1 : f <= 3 ? 2 : 0; }

static Entity *bullet_target(Entity *e) {
    ProjData *d = PD(e);
    Entity *t = d->target_id ? world_entity_by_id(e->world, d->target_id) : NULL;
    return t && !t->isDead ? t : NULL;
}
/* EntityShulkerBullet.onUpdate: a saved owner / target is looked up once, among the living entities in the box
 * (X-2, Y-2, Z-2)..(X+2, Y+2, Z+2) around the block position saved with its UUID; returns the entity id or 0 */
static int bullet_resolve(World *w, const int pos[3], int64_t most, int64_t least) {
    Entity *local[64], **list;
    AABB box = aabb(pos[0] - 2.0, pos[1] - 2.0, pos[2] - 2.0, pos[0] + 2.0, pos[1] + 2.0, pos[2] + 2.0);
    int n, id = 0;
    list = world_entities_in_aabb_alloc(w, NULL, box, NULL, NULL, local, 64, &n);
    for (int i = 0; i < n && !id; i++)
        if (entity_is_living(list[i]) && list[i]->uuid_most == most && list[i]->uuid_least == least) id = list[i]->id;
    if (list != local) free(list);
    return id;
}

/* EntityShulkerBullet.selectNextMoveDirection (axis = the axis to avoid, -1 for none) */
static void bullet_select_dir(Entity *e, int axis) {
    ProjData *d = PD(e);
    World *w = e->world;
    Entity *target = bullet_target(e);
    double dd = 0.5;
    int bx, by, bz;
    if (!target) {
        bx = floor_i(e->posX); by = floor_i(e->posY) - 1; bz = floor_i(e->posZ);
    } else {
        dd = (double)target->height * 0.5;
        bx = floor_i(target->posX); by = floor_i(target->posY + dd); bz = floor_i(target->posZ);
    }
    double d2 = (double)bx + 0.5, d3 = (double)by + dd, d4 = (double)bz + 0.5;
    int facing = -1;
    double cx = e->posX - ((double)bx + 0.5), cy = e->posY - ((double)by + 0.5), cz = e->posZ - ((double)bz + 0.5);
    if (cx * cx + cy * cy + cz * cz >= 4.0) {
        int px = floor_i(e->posX), py = floor_i(e->posY), pz = floor_i(e->posZ);
        int cand[3], n = 0;
        if (axis != 0) {
            if (px < bx && world_is_air(w, px + 1, py, pz)) cand[n++] = FACE_EAST;
            else if (px > bx && world_is_air(w, px - 1, py, pz)) cand[n++] = FACE_WEST;
        }
        if (axis != 1) {
            if (py < by && world_is_air(w, px, py + 1, pz)) cand[n++] = FACE_UP;
            else if (py > by && world_is_air(w, px, py - 1, pz)) cand[n++] = FACE_DOWN;
        }
        if (axis != 2) {
            if (pz < bz && world_is_air(w, px, py, pz + 1)) cand[n++] = FACE_SOUTH;
            else if (pz > bz && world_is_air(w, px, py, pz - 1)) cand[n++] = FACE_NORTH;
        }
        facing = jr_next_int_n(R(e), 6);   /* EnumFacing.random */
        if (n == 0) {
            for (int i = 5; i > 0 && !world_is_air(w, px + BULLET_OFF[facing][0], py + BULLET_OFF[facing][1], pz + BULLET_OFF[facing][2]); i--)
                facing = jr_next_int_n(R(e), 6);
        } else {
            facing = cand[jr_next_int_n(R(e), n)];
        }
        d2 = e->posX + (double)BULLET_OFF[facing][0];
        d3 = e->posY + (double)BULLET_OFF[facing][1];
        d4 = e->posZ + (double)BULLET_OFF[facing][2];
    }
    d->dir = facing;
    double d5 = d2 - e->posX, d6 = d3 - e->posY, d7 = d4 - e->posZ;
    double d8 = (double)(float)sqrt(d5 * d5 + d6 * d6 + d7 * d7);   /* MathHelper.sqrt is float precision */
    if (d8 == 0.0) {
        d->txd = 0.0; d->tyd = 0.0; d->tzd = 0.0;
    } else {
        d->txd = d5 / d8 * 0.15; d->tyd = d6 / d8 * 0.15; d->tzd = d7 / d8 * 0.15;
    }
    e->isAirBorne = 1;
    d->steps = 10 + jr_next_int_n(R(e), 5) * 10;
}

Entity *shulker_bullet_create(World *w, Entity *owner, Entity *target, int axis) {
    Entity *b = entity_create_by_name(w, "shulker_bullet");
    if (!b) return NULL;
    ProjData *d = PD(b);
    d->dir = -1;
    if (owner) {
        d->shooter_id = owner->id;
        d->owner_most = owner->uuid_most; d->owner_least = owner->uuid_least; d->has_owner = 1;
        /* the bullet starts at the centre of the shulker's block, not at the shulker's exact position */
        entity_set_location_and_angles(b, (double)floor_i(owner->posX) + 0.5, (double)floor_i(owner->posY) + 0.5,
                                       (double)floor_i(owner->posZ) + 0.5, b->rotationYaw, b->rotationPitch);
    }
    if (target) { d->target_id = target->id; d->target_most = target->uuid_most; d->target_least = target->uuid_least; d->has_target = 1; }
    d->dir = FACE_UP;
    bullet_select_dir(b, axis);
    return b;
}

static void bullet_tick(Entity *e) {
    ProjData *d = PD(e);
    World *w = e->world;
    if (w->info.difficulty == 0) { entity_set_dead(e); return; }
    entity_base_update(e);
    if (e->isDead) return;
    if (d->bullet_target_pending) { d->bullet_target_pending = 0; d->target_id = bullet_resolve(w, d->target_pos, d->target_most, d->target_least); }
    if (d->bullet_owner_pending) { d->bullet_owner_pending = 0; d->shooter_id = bullet_resolve(w, d->owner_pos, d->owner_most, d->owner_least); }
    Entity *target = bullet_target(e);
    if (target && entity_is_alive(target) && !(target->kind == ENT_PLAYER && target->player && target->player->game_type == 3)) {
        d->txd = clampd(d->txd * 1.025, -1.0, 1.0);
        d->tyd = clampd(d->tyd * 1.025, -1.0, 1.0);
        d->tzd = clampd(d->tzd * 1.025, -1.0, 1.0);
        e->motionX += (d->txd - e->motionX) * 0.2;
        e->motionY += (d->tyd - e->motionY) * 0.2;
        e->motionZ += (d->tzd - e->motionZ) * 0.2;
    } else if (!e->no_gravity) {
        e->motionY -= 0.04;
    }
    Entity *owner = projectile_thrower(e);
    RayHit h = proj_raycast(e, owner, 0.30000001192092896);
    if (h.type != HIT_MISS) {
        if (h.type == HIT_ENTITY) {
            /* causeIndirectDamage(this, owner).setProjectile(): "mob", armour applies (audit: was unblockable) */
            DamageSource s = ds_indirect_mob(e, owner);
            if (entity_attack_from(h.entity, &s, 4.0f)) {
                combat_apply_thorns(h.entity, owner);   /* applyEnchantments(owner, hit) */
                if (entity_is_living(h.entity)) entity_add_potion(h.entity, EFF_LEVITATION, 200, 0, 0, 1);
            }
        } else {
            /* WorldServer.spawnParticle(EXPLOSION_LARGE, x, y, z, 2, 0.2, 0.2, 0.2, 0.0) */
            fx_particles(w, PT_EXPLOSION_LARGE, e->posX, e->posY, e->posZ, 2, 0.2, 0.2, 0.2, 0.0);
            entity_play_sound(e, "entity.shulker_bullet.hit", 1.0f, 1.0f);
        }
        entity_set_dead(e);
        return;
    }
    entity_set_position(e, e->posX + e->motionX, e->posY + e->motionY, e->posZ + e->motionZ);
    rotate_towards_movement(e, 0.5f);
    world_spawn_particle(w, PT_END_ROD, e->posX - e->motionX, e->posY - e->motionY + 0.15, e->posZ - e->motionZ, 0, 0, 0, 0);
    /* the stepped path: re-pick a direction after "steps" ticks, when the way ahead is blocked, or once the bullet
     * has lined up with the target on the axis it is currently travelling along */
    target = bullet_target(e);
    if (!target) return;
    if (d->steps > 0 && --d->steps == 0) bullet_select_dir(e, bullet_face_axis(d->dir));
    if (d->dir < 0) return;
    int px = floor_i(e->posX), py = floor_i(e->posY), pz = floor_i(e->posZ);
    int axis = bullet_face_axis(d->dir);
    if (blk_is_normal_cube(world_get_state(w, px + BULLET_OFF[d->dir][0], py + BULLET_OFF[d->dir][1], pz + BULLET_OFF[d->dir][2]))) {
        bullet_select_dir(e, axis);
    } else {
        int tx = floor_i(target->posX), ty = floor_i(target->posY), tz = floor_i(target->posZ);
        if ((axis == 0 && px == tx) || (axis == 2 && pz == tz) || (axis == 1 && py == ty)) bullet_select_dir(e, axis);
    }
}
static int bullet_attack_from(Entity *e, const DamageSource *s, float amount) {
    (void)amount; (void)s;
    entity_play_sound(e, "entity.shulker_bullet.hurt", 1.0f, 1.0f);
    /* WorldServer.spawnParticle(CRIT, x, y, z, 15, 0.2, 0.2, 0.2, 0.0) */
    fx_particles(e->world, PT_CRIT, e->posX, e->posY, e->posZ, 15, 0.2, 0.2, 0.2, 0.0);
    entity_set_dead(e);
    return 1;
}
static int bullet_collidable(const Entity *e) { (void)e; return 1; }
static void bullet_read(Entity *e, const Nbt *t) {
    ProjData *d = PD(e);
    d->steps = (int)nbt_int(t, "Steps", 0);
    d->txd = nbt_double(t, "TXD", 0.0); d->tyd = nbt_double(t, "TYD", 0.0); d->tzd = nbt_double(t, "TZD", 0.0);
    if (nbt_has(t, "Dir")) { int n = (int)nbt_int(t, "Dir", 0) % 6; d->dir = n < 0 ? -n : n; }   /* EnumFacing.byIndex */
    const Nbt *o = nbt_get(t, "Owner");
    if (o && o->type == TAG_COMPOUND) {
        d->owner_most = nbt_int(o, "M", 0); d->owner_least = nbt_int(o, "L", 0); d->has_owner = 1; d->bullet_owner_pending = 1;
        d->owner_pos[0] = (int)nbt_int(o, "X", 0); d->owner_pos[1] = (int)nbt_int(o, "Y", 0); d->owner_pos[2] = (int)nbt_int(o, "Z", 0);
    }
    const Nbt *tg = nbt_get(t, "Target");
    if (tg && tg->type == TAG_COMPOUND) {
        d->target_most = nbt_int(tg, "M", 0); d->target_least = nbt_int(tg, "L", 0); d->has_target = 1; d->bullet_target_pending = 1;
        d->target_pos[0] = (int)nbt_int(tg, "X", 0); d->target_pos[1] = (int)nbt_int(tg, "Y", 0); d->target_pos[2] = (int)nbt_int(tg, "Z", 0);
    }
}
/* the Owner / Target compounds hold the UUID (M, L) and the entity's block position; an owner / target that is not
 * resolved yet keeps the position it was loaded with */
static void bullet_write_ref(Nbt *t, const char *name, int64_t most, int64_t least, Entity *ent, const int pos[3]) {
    Nbt *o = nbt_new(TAG_COMPOUND, name);
    nbt_set_int(o, TAG_LONG, "M", most); nbt_set_int(o, TAG_LONG, "L", least);
    nbt_set_int(o, TAG_INT, "X", ent ? floor_i(ent->posX) : pos[0]);
    nbt_set_int(o, TAG_INT, "Y", ent ? floor_i(ent->posY) : pos[1]);
    nbt_set_int(o, TAG_INT, "Z", ent ? floor_i(ent->posZ) : pos[2]);
    nbt_add(t, o);
}
static void bullet_write(Entity *e, Nbt *t) {
    ProjData *d = PD(e);
    Entity *own = d->shooter_id ? world_entity_by_id(e->world, d->shooter_id) : NULL;
    Entity *tg = d->target_id ? world_entity_by_id(e->world, d->target_id) : NULL;
    if (d->has_owner && (own || d->bullet_owner_pending)) bullet_write_ref(t, "Owner", d->owner_most, d->owner_least, own, d->owner_pos);
    if (d->has_target && (tg || d->bullet_target_pending)) bullet_write_ref(t, "Target", d->target_most, d->target_least, tg, d->target_pos);
    if (d->dir >= 0) nbt_set_int(t, TAG_INT, "Dir", d->dir);   /* audit: was never written */
    nbt_set_int(t, TAG_INT, "Steps", d->steps);
    nbt_set_double(t, TAG_DOUBLE, "TXD", d->txd);
    nbt_set_double(t, TAG_DOUBLE, "TYD", d->tyd);
    nbt_set_double(t, TAG_DOUBLE, "TZD", d->tzd);
}
/* EnumFacing direction = null; noClip = true (ProjectileHelper ray casts and entity pushing skip it) */
static void bullet_construct(Entity *e) { PD(e)->dir = -1; e->noClip = 1; }
const EntityVT BULLET_VT = {
    .construct = bullet_construct,
    .tick = bullet_tick, .attack_from = bullet_attack_from, .can_be_collided_with = bullet_collidable, .read_nbt = bullet_read,
    .write_nbt = bullet_write,
};

/* ================================================================== fishing hook (EntityFishHook) */
enum { HOOK_FLYING, HOOK_HOOKED, HOOK_BOBBING };

static Entity *hook_owner(Entity *e) { return projectile_thrower(e); }

static int hook_should_stop(Entity *e, Entity *owner) {
    if (!owner || owner->isDead || !entity_is_alive(owner) || owner->world != e->world) return 1;
    const ItemStack *a = entity_equipment(owner, EQ_MAINHAND), *b = entity_equipment(owner, EQ_OFFHAND);
    int rod = (!stack_empty(a) && a->id == I_FISHING_ROD) || (!stack_empty(b) && b->id == I_FISHING_ROD);
    return !rod || entity_dist_sq(e, owner) > 1024.0;
}

static int hook_is_water(World *w, int x, int y, int z) {
    const Material *m = blk_material(world_get_state(w, x, y, z));
    return m == &MAT_WATER;
}

/* EntityFishHook.catchingFish: the exact vanilla wait / approach / bite state machine.
 *   no bite pending   -> ticksCaughtDelay = 100..600 minus Lure * 100      (the wait for a fish to notice)
 *   ticksCaughtDelay  -> counts down (2/tick in rain, 0/tick with a roof), splash particles get likelier near the
 *                        end, then ticksCatchableDelay = 20..80            (the fish swims in: the wake trail)
 *   ticksCatchableDelay -> counts down, then the bobber dips and
 *                        ticksCatchable = 20..40                           (the window to reel in) */
static void hook_catching_fish(Entity *e, int bx, int by, int bz) {
    ProjData *d = PD(e);
    World *w = e->world;
    int n = 1;
    if (jr_next_float(R(e)) < 0.25f && world_is_raining_at(w, bx, by + 1, bz)) n++;
    if (jr_next_float(R(e)) < 0.5f && !world_can_see_sky_at(w, bx, by + 1, bz)) n--;
    if (d->ticks_catchable > 0) {
        d->ticks_catchable--;
        if (d->ticks_catchable <= 0) { d->ticks_caught_delay = 0; d->ticks_catchable_delay = 0; }
        else {
            float rv0 = jr_next_float(R(e));
            float rv1 = jr_next_float(R(e));
            e->motionY -= 0.2 * (double)rv0 * (double)rv1;
        }
        return;
    }
    if (d->ticks_catchable_delay > 0) {
        d->ticks_catchable_delay -= n;
        if (d->ticks_catchable_delay > 0) {
            d->fish_angle = (float)((double)d->fish_angle + jr_next_gaussian(R(e)) * 4.0);
            float f = d->fish_angle * 0.017453292f;
            float f2 = mh_sin(f), f3 = mh_cos(f);
            double d2 = e->posX + (double)(f2 * (float)d->ticks_catchable_delay * 0.1f);
            double d3 = (double)((float)floor_i(e->bb.minY) + 1.0f);
            double d4 = e->posZ + (double)(f3 * (float)d->ticks_catchable_delay * 0.1f);
            /* audit: WorldServer.spawnParticle(type, x, y, z, count, dx, dy, dz, speed) semantics (fx_particles):
             * count 1 = spread by the offsets and no speed, count 0 = the offsets times speed are the velocity */
            if (hook_is_water(w, floor_i(d2), floor_i(d3 - 1.0), floor_i(d4))) {
                if (jr_next_float(R(e)) < 0.15f)
                    fx_particles(w, PT_WATER_BUBBLE, d2, d3 - (double)0.1f, d4, 1, (double)f2, 0.1, (double)f3, 0.0);
                float f4 = f2 * 0.04f, f5 = f3 * 0.04f;
                fx_particles(w, PT_WATER_WAKE, d2, d3, d4, 0, (double)f5, 0.01, (double)(-f4), 1.0);
                fx_particles(w, PT_WATER_WAKE, d2, d3, d4, 0, (double)(-f5), 0.01, (double)f4, 1.0);
            }
            return;
        }
        e->motionY = (double)(-0.4f * mh_next_float(R(e), 0.6f, 1.0f));
        entity_play_sound(e, "entity.bobber.splash", 0.25f, 1.0f + jr_float_diff(R(e)) * 0.4f);
        double dy = e->bb.minY + 0.5;
        int cnt = (int)(1.0f + e->width * 20.0f);
        fx_particles(w, PT_WATER_BUBBLE, e->posX, dy, e->posZ, cnt, (double)e->width, 0.0, (double)e->width, (double)0.2f);
        fx_particles(w, PT_WATER_WAKE, e->posX, dy, e->posZ, cnt, (double)e->width, 0.0, (double)e->width, (double)0.2f);
        d->ticks_catchable = mh_get_int(R(e), 20, 40);
        return;
    }
    if (d->ticks_caught_delay > 0) {
        d->ticks_caught_delay -= n;
        float f = 0.15f;
        if (d->ticks_caught_delay < 20) f = (float)((double)f + (double)(20 - d->ticks_caught_delay) * 0.05);
        else if (d->ticks_caught_delay < 40) f = (float)((double)f + (double)(40 - d->ticks_caught_delay) * 0.02);
        else if (d->ticks_caught_delay < 60) f = (float)((double)f + (double)(60 - d->ticks_caught_delay) * 0.01);
        if (jr_next_float(R(e)) < f) {
            float f6 = mh_next_float(R(e), 0.0f, 360.0f) * 0.017453292f;
            float f7 = mh_next_float(R(e), 25.0f, 60.0f);
            double d5 = e->posX + (double)(mh_sin(f6) * f7 * 0.1f);
            double d4 = (double)((float)floor_i(e->bb.minY) + 1.0f);
            double dz = e->posZ + (double)(mh_cos(f6) * f7 * 0.1f);
            if (hook_is_water(w, (int)d5, (int)d4 - 1, (int)dz))
                fx_particles(w, PT_WATER_SPLASH, d5, d4, dz, 2 + jr_next_int_n(R(e), 2), (double)0.1f, 0.0, (double)0.1f, 0.0);
        }
        if (d->ticks_caught_delay <= 0) {
            d->fish_angle = mh_next_float(R(e), 0.0f, 360.0f);
            d->ticks_catchable_delay = mh_get_int(R(e), 20, 80);
        }
        return;
    }
    d->ticks_caught_delay = mh_get_int(R(e), 100, 600);
    d->ticks_caught_delay -= d->lure * 20 * 5;
}

/* EntityFishHook.setDead also clears angler.fishEntity */
static void hook_kill(Entity *e, Entity *owner) {
    if (owner && owner->player && owner->player->fishing_hook == e) owner->player->fishing_hook = NULL;
    entity_set_dead(e);
}

/* BlockLiquid.getBlockLiquidHeight: 1.0 for a source / falling level ((level & 7) == 0) under more water, otherwise
 * 1 - getLiquidHeightPercent(level) with getLiquidHeightPercent = (level >= 8 ? 1 : level + 1) / 9 */
float fishing_hook_liquid_height(World *w, int x, int y, int z) {
    BState s = world_get_state(w, x, y, z);
    int id, level = block_state_to_legacy(s, &id);
    if ((level & 7) == 0 && blk_material(world_get_state(w, x, y + 1, z)) == &MAT_WATER) return 1.0f;
    int n = level >= 8 ? 0 : level;
    return 1.0f - (float)(n + 1) / 9.0f;
}

/* EntityFishHook.onUpdate */
static void hook_tick(Entity *e) {
    ProjData *d = PD(e);
    World *w = e->world;
    Entity *owner = hook_owner(e);
    entity_base_update(e);   /* super.onUpdate() comes first in vanilla */
    if (!owner) { hook_kill(e, NULL); return; }
    if (hook_should_stop(e, owner)) { hook_kill(e, owner); return; }
    if (d->in_ground && ++d->ticks_in_ground >= 1200) { hook_kill(e, owner); return; }   /* audit: was ticksInAir */
    int x = floor_i(e->posX), y = floor_i(e->posY), z = floor_i(e->posZ);
    BState s = world_get_state(w, x, y, z);
    float fluid = 0.0f;
    int in_water = blk_material(s) == &MAT_WATER;
    if (in_water) fluid = fishing_hook_liquid_height(w, x, y, z);   /* audit: was a fixed 0.9 */
    if (d->hook_state == HOOK_FLYING) {
        if (d->caught_id) {
            e->motionX = e->motionY = e->motionZ = 0.0;
            d->hook_state = HOOK_HOOKED;
            return;
        }
        if (fluid > 0.0f) {
            e->motionX *= 0.3; e->motionY *= 0.2; e->motionZ *= 0.3;
            d->hook_state = HOOK_BOBBING;
            return;
        }
        /* checkCollision: canBeHooked (collidable or an item), the angler only while ticksInAir < 5. The hooked entity
         * takes effect on the next tick (caughtEntity != null -> HOOKED_IN_ENTITY). */
        RayHit h = proj_raycast_ex(e, d->ticks_in_air < 5 ? owner : NULL, 0.30000001192092896, RC_HOOKABLE);
        if (h.type == HIT_ENTITY) d->caught_id = h.entity->id;
        else if (h.type == HIT_BLOCK) d->in_ground = 1;
        if (d->in_ground || e->onGround || e->collidedHorizontally) {
            d->ticks_in_air = 0;
            e->motionX = e->motionY = e->motionZ = 0.0;
        } else {
            d->ticks_in_air++;
        }
    } else {
        if (d->hook_state == HOOK_HOOKED) {
            if (d->caught_id) {
                Entity *c = world_entity_by_id(w, d->caught_id);
                if (!c || c->isDead) { d->caught_id = 0; d->hook_state = HOOK_FLYING; }
                else entity_set_position(e, c->posX, c->bb.minY + (double)c->height * 0.8, c->posZ);
            }
            return;
        }
        if (d->hook_state == HOOK_BOBBING) {
            /* audit: stays BOBBING when the water is gone (vanilla has no way back to FLYING) */
            e->motionX *= 0.9; e->motionZ *= 0.9;
            double dd = e->posY + e->motionY - (double)y - (double)fluid;
            if (fabs(dd) < 0.01) dd += (dd > 0 ? 1.0 : dd < 0 ? -1.0 : 0.0) * 0.1;
            e->motionY -= dd * (double)jr_next_float(R(e)) * 0.2;
            if (fluid > 0.0f) hook_catching_fish(e, x, y, z);
        }
    }
    if (!in_water) e->motionY -= 0.03;
    entity_move(e, 0, e->motionX, e->motionY, e->motionZ);
    smooth_rotation_from_motion(e);   /* updateRotation (audit: was the fireball rotateTowardsMovement) */
    e->motionX *= 0.92; e->motionY *= 0.92; e->motionZ *= 0.92;
    entity_set_position(e, e->posX, e->posY, e->posZ);
}

/* EntityFishHook.handleHookRetraction: returns rod damage */
static int fishing_hook_retract(Entity *e) {
    ProjData *d = PD(e);
    World *w = e->world;
    Entity *owner = hook_owner(e);
    int dmg = 0, fished = 0, rod = 0;
    if (!owner) { entity_set_dead(e); return 0; }
    Entity *c = d->caught_id ? world_entity_by_id(w, d->caught_id) : NULL;
    if (c) {
        /* bringInHookedEntity, then World.setEntityState(this, 31): a client whose own player is hooked pulls it in
         * itself (the server's motion change never reaches a player's client) */
        double dx = owner->posX - e->posX, dy = owner->posY - e->posY, dz = owner->posZ - e->posZ;
        c->motionX += dx * 0.1; c->motionY += dy * 0.1; c->motionZ += dz * 0.1;
        world_set_entity_state(e, 31);
        dmg = c->kind == ENT_ITEM ? 3 : 5;
    } else if (d->ticks_catchable > 0) {
        LootCtx ctx = {0};
        /* LootContext.Builder.withLuck(luck + angler.getLuck()): Luck of the Sea plus the luck attribute */
        ctx.luck = (float)d->luck + (float)entity_attribute(owner, ATTR_LUCK);
        /* vanilla's builder has nothing else: no killer, no killer_player, no looted entity - a fishing table's
         * entity_properties or killed_by_player condition sees none. Forge's patched EntityFishHook adds
         * withPlayer(angler).withLootedEntity(this) ("add player & looted entity to LootContext"), so with the Forge
         * layer up (g_mods_forge_fml: forge_ext.c installs it with the JVM) the angler is killer_player and the hook
         * is "this"; the killer stays unset either way. */
        if (g_mods_forge_fml) {
            ctx.killer_player = owner;
            ctx.looted = e;
        }
        ItemStack out[8];
        int n = loot_generate("minecraft:gameplay/fishing", R(e), &ctx, out, 8);
        /* Forge's ItemFishedEvent(catch, inGround ? 2 : 1, hook): cancelled, nothing comes up, and its rod damage is
         * the rod's wear either way */
        rod = d->in_ground ? 2 : 1;
        fished = 1;
        if (!mods_event_item_fished(e, owner, out, n, &rod)) {
            for (int i = 0; i < n; i++) stack_free(&out[i]);
            entity_set_dead(e);
            if (owner->player && owner->player->fishing_hook == e) owner->player->fishing_hook = NULL;
            return rod;
        }
        for (int i = 0; i < n; i++) {
            int item_id = out[i].id;
            Entity *it = entity_spawn_item(w, e->posX, e->posY, e->posZ, out[i]);
            if (it) {
                double dx = owner->posX - e->posX, dy = owner->posY - e->posY, dz = owner->posZ - e->posZ;
                double dd = (double)(float)sqrt(dx * dx + dy * dy + dz * dz);
                it->motionX = dx * 0.1;
                it->motionY = dy * 0.1 + (double)(float)sqrt(dd) * 0.08;
                it->motionZ = dz * 0.1;
            }
            entity_spawn_xp_orb(w, owner->posX, owner->posY + 0.5, owner->posZ + 0.5, jr_next_int_n(R(e), 6) + 1);
            /* StatList.FISH_CAUGHT: raw fish (349) and cooked fish (350) only */
            if (owner->player && (item_id == 349 || item_id == 350)) stat_add(owner->player, "stat.fishCaught", 1);
        }
        dmg = 1;
    }
    if (d->in_ground) dmg = 2;
    entity_set_dead(e);
    if (owner->player && owner->player->fishing_hook == e) owner->player->fishing_hook = NULL;
    return fished ? rod : dmg;
}

static int hook_get_int(const Entity *e, const char *k, int *o) {
    const ProjData *d = PD(e);
    if (!strcmp(k, "fishing_hook.owner_id")) { *o = d->shooter_id; return 1; }
    /* EntityFishHook bite state (ticksCaughtDelay / ticksCatchableDelay / ticksCatchable) */
    if (!strcmp(k, "fishing_hook.caught_delay")) { *o = d->ticks_caught_delay; return 1; }
    if (!strcmp(k, "fishing_hook.catchable_delay")) { *o = d->ticks_catchable_delay; return 1; }
    if (!strcmp(k, "fishing_hook.catchable")) { *o = d->ticks_catchable; return 1; }
    if (!strcmp(k, "fishing_hook.lure")) { *o = d->lure; return 1; }
    if (!strcmp(k, "fishing_hook.state")) { *o = d->hook_state; return 1; }
    if (!strcmp(k, "fishing_hook.caught_id")) { *o = d->caught_id; return 1; }   /* DATA_HOOKED_ENTITY - 1 */
    return 0;
}
/* the client's copy of a server's hook learns its angler from SPacketSpawnObject's data */
static int hook_set_int(Entity *e, const char *k, int v) {
    if (!strcmp(k, "fishing_hook.owner_id")) { PD(e)->shooter_id = v; return 1; }
    /* notifyDataManagerChange(DATA_HOOKED_ENTITY): caughtEntity = getEntityByID(i - 1) when i > 0 */
    if (!strcmp(k, "fishing_hook.caught_id")) { PD(e)->caught_id = v > 0 ? v : 0; return 1; }
    return 0;
}

/* EntityFishHook.handleStatusUpdate(31) on a client: when the hooked entity is this client's own player
 * (EntityPlayer.isUser), bringInHookedEntity: its motion += (angler - hook) * 0.1 */
void fishing_hook_handle_status(Entity *e, int state) {
    if (state != 31 || !e->world || !e->world->is_remote || !e->data || e->kind != ENT_PROJECTILE) return;
    if (!entity_is_type(e, "fishing_bobber")) return;
    Entity *c = PD(e)->caught_id ? world_entity_by_id(e->world, PD(e)->caught_id) : NULL;
    Entity *owner = hook_owner(e);
    if (!c || !owner || c->kind != ENT_PLAYER || !c->player) return;
    c->motionX += (owner->posX - e->posX) * 0.1;
    c->motionY += (owner->posY - e->posY) * 0.1;
    c->motionZ += (owner->posZ - e->posZ) * 0.1;
}
const EntityVT HOOK_VT = { .tick = hook_tick, .get_int = hook_get_int, .set_int = hook_set_int, .attack_from = proj_attack_from_arrow,
                           .can_be_collided_with = no_collide };

/* ================================================================== items */
static ItemStack *find_ammo(Player *p) {
    static const int ids[3] = {I_ARROW, I_TIPPED_ARROW, I_SPECTRAL_ARROW};
    #define IS_AMMO(s) (!stack_empty(s) && ((s)->id == ids[0] || (s)->id == ids[1] || (s)->id == ids[2]))
    if (IS_AMMO(&p->offhand)) return &p->offhand;
    if (IS_AMMO(&p->main[p->current_item])) return &p->main[p->current_item];
    for (int i = 0; i < INV_MAIN; i++) if (IS_AMMO(&p->main[i])) return &p->main[i];
    #undef IS_AMMO
    return NULL;
}

void entity_player_release_bow(Entity *player, ItemStack *bow, int charge_ticks) {
    Player *p = entity_player(player);
    if (!p || stack_empty(bow)) return;
    World *w = player->world;
    int bow_id = bow->id;
    int creative = p->is_creative;
    int infinity = ench_level(bow, EN_INFINITY) > 0;
    int flag = creative || infinity;
    ItemStack *ammo = find_ammo(p);
    /* ForgeEventFactory.onArrowLoose(stack, world, player, charge, hasAmmo): ArrowLooseEvent's charge, none when
     * cancelled */
    if (!mods_event_arrow_loose(player, bow, &charge_ticks, ammo != NULL || flag) || charge_ticks < 0) return;
    if (!ammo && !flag) return;
    ItemStack fallback = stack_make(I_ARROW, 1, 0);
    ItemStack *st = ammo ? ammo : &fallback;
    float f = (float)charge_ticks / 20.0f;
    f = (f * f + f * 2.0f) / 3.0f;
    if (f > 1.0f) f = 1.0f;
    if ((double)f < 0.1) return;
    int flag1 = flag && st->id == I_ARROW;
    /* ItemBow.onPlayerStoppedUsing: the arrow and the bow's wear are the server's (!worldIn.isRemote); the client
     * only uses up its copy of the ammunition */
    Entity *a = w->is_remote ? NULL : arrow_create(w, player, st->id == I_SPECTRAL_ARROW ? 2 : 0);
    if (a) {
        arrow_set_from_item(a, st);
        projectile_shoot_from(a, player, player->rotationPitch, player->rotationYaw, 0.0f, f * 3.0f, 1.0f);
        ProjData *d = PD(a);
        if (f == 1.0f) d->crit = 1;
        int power = ench_level(bow, EN_POWER);
        if (power > 0) d->damage += (double)power * 0.5 + 0.5;
        int punch = ench_level(bow, EN_PUNCH);
        if (punch > 0) d->knockback = punch;
        if (ench_level(bow, EN_FLAME) > 0) entity_set_fire(a, 100);
        stack_damage_item(bow, 1, player);
        if (flag1 || (creative && (st->id == I_SPECTRAL_ARROW || st->id == I_TIPPED_ARROW))) d->pickup = PK_CREATIVE_ONLY;
        world_add_entity(w, a);
    }
    /* ItemBow, ItemSnowball, ItemEgg, ItemEnderPearl, ItemFishingRod, ItemEnderEye: world.playSound((EntityPlayer)null, ...)
     * on both sides, which plays nothing on a client world; the server's copy is the one everybody hears */
    if (!w->is_remote) world_play_sound(w, NULL, player->posX, player->posY, player->posZ, "entity.arrow.shoot", SC_PLAYERS, 1.0f,
                     1.0f / (jr_next_float(item_rand()) * 0.4f + 1.2f) + f * 0.5f);
    if (!flag1 && !creative && ammo) {
        ammo->count--;
        if (ammo->count <= 0) { stack_free(ammo); memset(ammo, 0, sizeof *ammo); }
    }
    /* ItemBow.onPlayerStoppedUsing ends with addStat(getObjectUseStats(this)): a shot arrow counts, a bow broken
     * by this shot included; too short a draw or no ammunition returned above without it */
    stat_use_item(player, bow_id);
    if (bow->count <= 0) { stack_free(bow); memset(bow, 0, sizeof *bow); }
    stack_free(&fallback);
}

static int throw_item(World *w, Entity *player, ItemStack *st, const char *name, const char *sound, float vol, float pitch_offset,
                      float velocity) {
    ItemStack copy = stack_copy(st);
    copy.count = 1;
    int id = st->id;
    stack_shrink_unless_creative(player, st);
    /* ItemEgg and ItemSplashPotion play theirs as PLAYERS, the rest as NEUTRAL; the pitch is Item.itemRand's */
    int cat = !strcmp(sound, "entity.egg.throw") || !strcmp(sound, "entity.splash_potion.throw") ? SC_PLAYERS : SC_NEUTRAL;
    if (!w->is_remote) world_play_sound(w, NULL, player->posX, player->posY, player->posZ, sound, cat, vol,
                     0.4f / (jr_next_float(item_rand()) * 0.4f + 0.8f));
    /* ItemSnowball / ItemEgg / ItemEnderPearl / ItemExpBottle / ItemSplashPotion / ItemLingeringPotion: the thrown
     * entity is spawned only when !worldIn.isRemote; a client sees the server's through SPacketSpawnObject */
    Entity *p = w->is_remote ? NULL : throwable_create(w, name, player);
    if (p) {
        if (entity_is_type(p, "potion")) thrown_set_item(p, copy);
        else stack_free(&copy);
        projectile_shoot_from(p, player, player->rotationPitch, player->rotationYaw, pitch_offset, velocity, 1.0f);
        world_add_entity(w, p);
    } else {
        stack_free(&copy);
    }
    stat_use_item(player, id);   /* then addStat(getObjectUseStats(this)), the thrown item's */
    return 1;
}

int entity_item_right_click(World *w, Entity *player, ItemStack *stack, int hand) {
    if (!w || !player || stack_empty(stack)) return 0;
    (void)hand;
    Player *p = entity_player(player);
    /* PlayerInteractionManager.processRightClick: an item on cooldown does nothing (PASS) */
    if (player_cooldown_active(player, stack->id)) return 0;
    switch (stack->id) {
    case I_SNOWBALL: return throw_item(w, player, stack, "snowball", "entity.snowball.throw", 0.5f, 0.0f, 1.5f);
    case I_EGG: return throw_item(w, player, stack, "egg", "entity.egg.throw", 0.5f, 0.0f, 1.5f);
    case 374: {   /* ItemGlassBottle: a dragon's breath cloud first; otherwise fall through to the item's water filling */
        int area_effect_cloud_bottle_breath(World *w, Entity *player);
        if (!area_effect_cloud_bottle_breath(w, player)) return 0;
        /* turnBottleIntoItem (creative keeps the bottle: processRightClick restores the count) */
        stack_shrink_unless_creative(player, stack);
        stat_use_item(player, 374);                /* turnBottleIntoItem counts the bottle's use after the shrink */
        ItemStack breath = stack_make(437, 1, 0);
        if (stack_empty(stack)) *stack = breath;   /* the last bottle becomes the breath in the same hand */
        else if (p && !player_add_item(p, &breath)) player_toss_stack(p, breath, 0);
        else stack_free(&breath);
        return 1;
    }
    case I_ENDER_PEARL:   /* ItemEnderPearl: 20-tick cooldown */
        player_cooldown_set(player, I_ENDER_PEARL, 20);
        return throw_item(w, player, stack, "ender_pearl", "entity.enderpearl.throw", 0.5f, 0.0f, 1.5f);
    case I_XP_BOTTLE: return throw_item(w, player, stack, "xp_bottle", "entity.experience_bottle.throw", 0.5f, -20.0f, 0.7f);
    case I_SPLASH_POTION: return throw_item(w, player, stack, "potion", "entity.splash_potion.throw", 0.5f, -20.0f, 0.5f);
    case I_LINGERING_POTION: return throw_item(w, player, stack, "potion", "entity.lingering_potion.throw", 0.5f, -20.0f, 0.5f);
    case I_FISHING_ROD: {
        if (!p) return 0;
        if (p->fishing_hook) {
            /* EntityFishHook.handleHookRetraction does nothing and returns 0 on a client; the server removes the hook */
            int dmg = w->is_remote ? 0 : fishing_hook_retract(p->fishing_hook);
            p->fishing_hook = NULL;
            stack_damage_item(stack, dmg, player);
            if (stack->count <= 0) { stack_free(stack); memset(stack, 0, sizeof *stack); }
            living_swing_arm(player, hand);
            if (!w->is_remote) world_play_sound(w, NULL, player->posX, player->posY, player->posZ, "entity.bobber.retrieve", SC_NEUTRAL, 1.0f,
                             0.4f / (jr_next_float(item_rand()) * 0.4f + 0.8f));
        } else {
            if (!w->is_remote) world_play_sound(w, NULL, player->posX, player->posY, player->posZ, "entity.bobber.throw", SC_NEUTRAL, 0.5f,
                             0.4f / (jr_next_float(item_rand()) * 0.4f + 0.8f));
            /* the hook is spawned only when !worldIn.isRemote; a client links the server's to its angler when
             * SPacketSpawnObject(90) arrives (EntityFishHook's client constructor sets angler.fishEntity) */
            Entity *h = w->is_remote ? NULL : entity_create_by_name(w, "fishing_bobber");
            if (h) {
                ProjData *d = PD(h);
                d->shooter_id = player->id;
                float f1 = player->rotationPitch, f2 = player->rotationYaw;
                float f3 = mh_cos(-f2 * RAD - (float)M_PI), f4 = mh_sin(-f2 * RAD - (float)M_PI);
                float f5 = -mh_cos(-f1 * RAD), f6 = mh_sin(-f1 * RAD);
                double x = player->posX - (double)f4 * 0.3, y = player->posY + (double)entity_get_eye_height(player), z = player->posZ - (double)f3 * 0.3;
                entity_set_location_and_angles(h, x, y, z, f2, f1);
                double mx = (double)(-f4), my = (double)clampf(-(f6 / f5), -5.0f, 5.0f), mz = (double)(-f3);
                float f7 = (float)sqrt(mx * mx + my * my + mz * mz);
                /* audit: EntityFishHook.shoot multiplies in double: 0.6 / (double)f7 + 0.5 + gaussian * 0.0045 */
                mx *= 0.6 / (double)f7 + 0.5 + jr_next_gaussian(R(h)) * 0.0045;
                my *= 0.6 / (double)f7 + 0.5 + jr_next_gaussian(R(h)) * 0.0045;
                mz *= 0.6 / (double)f7 + 0.5 + jr_next_gaussian(R(h)) * 0.0045;
                h->motionX = mx; h->motionY = my; h->motionZ = mz;
                float f8 = (float)sqrt(mx * mx + mz * mz);
                h->rotationYaw = (float)(mh_atan2(mx, mz) * RAD2DEG_F);
                h->rotationPitch = (float)(mh_atan2(my, (double)f8) * RAD2DEG_F);
                h->prevRotationYaw = h->rotationYaw; h->prevRotationPitch = h->rotationPitch;
                d->lure = ench_level(stack, EN_LURE);
                d->luck = ench_level(stack, EN_LUCK_OF_SEA);
                world_add_entity(w, h);
                p->fishing_hook = h;
            }
            living_swing_arm(player, hand);
            stat_use_item(player, I_FISHING_ROD);   /* ItemFishingRod counts a cast, not a retraction */
        }
        return 1;
    }
    case I_ENDER_EYE:
        return 0;   /* stronghold location is not available to the entity system */
    case 383: {     /* ItemMonsterPlacer.onItemRightClick: a mob spawned in a liquid */
        int spawn_egg_right_click(World *w, Entity *player, ItemStack *stack);   /* mobs_misc.c */
        return spawn_egg_right_click(w, player, stack);
    }
    case 401:       /* ItemFirework: boosts an elytra flight, otherwise PASS (placement is the block path) */
        if (!entity_is_elytra_flying(player)) return 0;
        /* the rocket and the shrink are the server's (!worldIn.isRemote); the client's copy of the rocket arrives
         * as SPacketSpawnObject with its boosted entity, and a rocket of the client's own would push twice */
        if (w->is_remote) return 1;
        if (!entity_firework_boost(w, player, stack)) return 0;
        if (!entity_is_creative(player)) {
            stack->count--;
            if (stack->count <= 0) { stack_free(stack); memset(stack, 0, sizeof *stack); }
        }
        return 1;
    default:
        break;
    }
    if (stack->id == I_BOAT_OAK || (stack->id >= I_BOAT_SPRUCE && stack->id <= I_BOAT_DARK_OAK)) {
        Entity *boat_create(World *w, double x, double y, double z, int type);
        float f1 = player->prevRotationPitch + (player->rotationPitch - player->prevRotationPitch);
        float f2 = player->prevRotationYaw + (player->rotationYaw - player->prevRotationYaw);
        Vec3d from = v3d(player->prevPosX + (player->posX - player->prevPosX), player->prevPosY + (player->posY - player->prevPosY) + (double)entity_get_eye_height(player),
                         player->prevPosZ + (player->posZ - player->prevPosZ));
        float f3 = mh_cos(-f2 * RAD - (float)M_PI), f4 = mh_sin(-f2 * RAD - (float)M_PI);
        float f5 = -mh_cos(-f1 * RAD), f6 = mh_sin(-f1 * RAD);
        float f7 = f4 * f5, f8 = f3 * f5;
        Vec3d to = v3d(from.x + (double)f7 * 5.0, from.y + (double)f6 * 5.0, from.z + (double)f8 * 5.0);
        RayHit h = world_ray_trace(w, from, to, 1, 0, 0);
        if (h.type == HIT_MISS) return 0;
        Vec3d look = entity_look(player, 1.0f);
        Entity *local[32], **list;
        int n, inside = 0;
        list = world_entities_in_aabb_alloc(w, player, aabb_grow(aabb_expand(player->bb, look.x * 5.0, look.y * 5.0, look.z * 5.0), 1.0, 1.0, 1.0), NULL, NULL, local, 32, &n);
        for (int i = 0; i < n && !inside; i++) {
            if (!entity_can_be_collided_with(list[i])) continue;
            AABB bb = aabb_grow(list[i]->bb, 0.3, 0.3, 0.3);
            inside = from.x > bb.minX && from.x < bb.maxX && from.y > bb.minY && from.y < bb.maxY && from.z > bb.minZ && from.z < bb.maxZ;
        }
        if (list != local) free(list);
        if (inside) return 0;
        if (h.type != HIT_BLOCK) return 0;
        int in_water = blk_material(world_get_state(w, h.x, h.y, h.z)) == &MAT_WATER;
        int type = stack->id == I_BOAT_OAK ? 0 : stack->id - I_BOAT_SPRUCE + 1;
        Entity *b = boat_create(w, h.hit.x, in_water ? h.hit.y - 0.12 : h.hit.y, h.hit.z, type);
        if (!b) return -1;
        b->rotationYaw = player->rotationYaw;
        BoxList l = {0};
        world_get_collision_boxes(w, b, aabb_grow(b->bb, -0.1, -0.1, -0.1), &l);
        int blocked = l.count > 0;
        free(l.boxes);
        if (blocked) { entity_free(b); return -1; }
        /* ItemBoat: the boat is spawned only when !worldIn.isRemote (the client gets the server's) */
        if (w->is_remote) entity_free(b);
        else world_add_entity(w, b);
        int boat_id = stack->id;
        stack_shrink_unless_creative(player, stack);
        stat_use_item(player, boat_id);   /* ItemBoat: after the shrink, on SUCCESS only */
        return 1;
    }
    return 0;
}

/* ================================================================== registration */
/* ================================================================== eye of ender (ItemEnderEye.onItemRightClick)
 * EntityEnderEye is registered and ticked by mobs_misc.c (next to the end crystal); only the launch is here.
 * Returns 1 when an eye was spawned (i.e. a stronghold was found within 100 chunks). */

int ender_eye_launch(World *w, Entity *player) {
    if (!w || !player || w->is_remote || !w->generator) return 0;
    int sx = 0, sz = 0;
    /* < 0: getNearestStructurePos threw (useStrongholds off) and the rest of the server's handling stops there */
    if (structs_find_nearest(w->generator, w, "Stronghold", floor_i(player->posX), floor_i(player->posZ), &sx, &sz) <= 0) return 0;
    Entity *e = entity_create_by_name(w, "eye_of_ender_signal");
    if (!e) return 0;
    entity_set_position(e, player->posX, player->posY + (double)(player->height / 2.0f), player->posZ);
    ender_eye_move_towards(e, sx, 64, sz);
    world_add_entity(w, e);
    if (player->player) {
        double dx = player->posX - (double)sx, dz = player->posZ - (double)sz;
        adv_trigger_used_ender_eye(player->player, dx * dx + dz * dz);
    }
    if (!w->is_remote) world_play_sound(w, NULL, player->posX, player->posY, player->posZ, "entity.endereye.launch", SC_NEUTRAL, 0.5f,
                     0.4f / (jr_next_float(item_rand()) * 0.4f + 0.8f));
    world_play_event(w, NULL, 1003, floor_i(player->posX), floor_i(player->posY), floor_i(player->posZ), 0);
    return 1;
}

void projectiles_register(void (*reg)(const EntityType *t)) {
    const EntityType types[] = {
        {10, "minecraft:arrow", "Arrow", 0.5f, 0.5f, 0, 0, CAT_MISC, ENT_ARROW, &ARROW_VT, sizeof(ProjData), NULL, ETF_PROJECTILE},
        {24, "minecraft:spectral_arrow", "SpectralArrow", 0.5f, 0.5f, 0, 0, CAT_MISC, ENT_ARROW, &ARROW_VT, sizeof(ProjData), NULL, ETF_PROJECTILE},
        {11, "minecraft:snowball", "Snowball", 0.25f, 0.25f, 0, 0, CAT_MISC, ENT_PROJECTILE, &THROWABLE_VT, sizeof(ProjData), NULL, ETF_PROJECTILE},
        {7, "minecraft:egg", "ThrownEgg", 0.25f, 0.25f, 0, 0, CAT_MISC, ENT_PROJECTILE, &THROWABLE_VT, sizeof(ProjData), NULL, ETF_PROJECTILE},
        {14, "minecraft:ender_pearl", "ThrownEnderpearl", 0.25f, 0.25f, 0, 0, CAT_MISC, ENT_PROJECTILE, &THROWABLE_VT, sizeof(ProjData), NULL, ETF_PROJECTILE},
        {16, "minecraft:potion", "ThrownPotion", 0.25f, 0.25f, 0, 0, CAT_MISC, ENT_PROJECTILE, &THROWABLE_VT, sizeof(ProjData), NULL, ETF_PROJECTILE},
        {17, "minecraft:xp_bottle", "ThrownExpBottle", 0.25f, 0.25f, 0, 0, CAT_MISC, ENT_PROJECTILE, &THROWABLE_VT, sizeof(ProjData), NULL, ETF_PROJECTILE},
        {104, "minecraft:llama_spit", "LlamaSpit", 0.25f, 0.25f, 0, 0, CAT_MISC, ENT_PROJECTILE, &SPIT_VT, sizeof(ProjData), NULL, ETF_PROJECTILE},
        {12, "minecraft:fireball", "Fireball", 1.0f, 1.0f, 0, 0, CAT_MISC, ENT_PROJECTILE, &FIREBALL_VT, sizeof(ProjData), NULL, ETF_PROJECTILE},
        {13, "minecraft:small_fireball", "SmallFireball", 0.3125f, 0.3125f, 0, 0, CAT_MISC, ENT_PROJECTILE, &FIREBALL_VT, sizeof(ProjData), NULL, ETF_PROJECTILE},
        {26, "minecraft:dragon_fireball", "DragonFireball", 1.0f, 1.0f, 0, 0, CAT_MISC, ENT_PROJECTILE, &FIREBALL_VT, sizeof(ProjData), NULL, ETF_PROJECTILE},
        {19, "minecraft:wither_skull", "WitherSkull", 0.3125f, 0.3125f, 0, 0, CAT_MISC, ENT_PROJECTILE, &FIREBALL_VT, sizeof(ProjData), NULL, ETF_PROJECTILE},
        {25, "minecraft:shulker_bullet", "ShulkerBullet", 0.3125f, 0.3125f, 0, 0, CAT_MISC, ENT_PROJECTILE, &BULLET_VT, sizeof(ProjData), NULL, ETF_PROJECTILE},
        {-1, "minecraft:fishing_bobber", "FishingHook", 0.25f, 0.25f, 0, 0, CAT_MISC, ENT_PROJECTILE, &HOOK_VT, sizeof(ProjData), NULL, ETF_PROJECTILE | ETF_NO_SAVE},
    };
    for (size_t i = 0; i < sizeof types / sizeof types[0]; i++) reg(&types[i]);
    (void)fireball_brightness_unused;
    (void)is_arrow_type;
}
