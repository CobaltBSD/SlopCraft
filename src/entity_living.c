/* entity_living.c - EntityLivingBase / EntityLiving / EntityCreature / EntityAgeable / EntityAnimal / EntityTameable /
 * EntityMob / EntityFlying core: attributes (ModifiableAttributeInstance), update chain, damage and death, loot and
 * XP, despawning, equipment, the EntityAITasks runner and the move / look / jump / body helpers, living NBT. */
#include "mods.h"          /* the mod event bus: inert with no mod loaded */
#include "entity_internal.h"
#include "advancements.h"   /* advancements + statistics hooks */
#include "stats.h"          /* stat.damageTaken */
#include "scoreboard.h"     /* scoreboard teams and criteria (commands agent) */
#include "server.h"
#include "enchant.h"
#include "particles.h"
#include "render_world.h"
#include "ultrafps.h"        /* Far Mob AI */
#include <time.h>



/* ------------------------------------------------------------------ attributes */
static const struct { const char *name; double def, lo, hi; } ATTRS[ATTR_COUNT] = {
    {"generic.maxHealth", 20.0, 0.0, 1024.0},
    {"generic.followRange", 32.0, 0.0, 2048.0},
    {"generic.knockbackResistance", 0.0, 0.0, 1.0},
    {"generic.movementSpeed", (double)0.7f, 0.0, 1024.0},
    {"generic.flyingSpeed", (double)0.4f, 0.0, 1024.0},
    {"generic.attackDamage", 2.0, 0.0, 2048.0},
    {"generic.attackSpeed", 4.0, 0.0, 1024.0},
    {"generic.armor", 0.0, 0.0, 30.0},
    {"generic.armorToughness", 0.0, 0.0, 20.0},
    {"generic.luck", 0.0, -1024.0, 1024.0},
    {"zombie.spawnReinforcements", 0.0, 0.0, 1.0},
    {"horse.jumpStrength", 0.7, 0.0, 2.0},
    {"generic.reachDistance", 5.0, 0.0, 1024.0},   /* [fgmisc] Forge's EntityPlayer.REACH_DISTANCE */
};

const char *attribute_name(int a) { return a >= 0 && a < ATTR_COUNT ? ATTRS[a].name : ""; }
int attribute_by_name(const char *n) {
    if (!n) return -1;
    for (int i = 0; i < ATTR_COUNT; i++) if (!strcmp(ATTRS[i].name, n)) return i;
    return -1;
}

void living_register_attr(Entity *e, int a, double base) {
    Living *lv = entity_living(e);
    lv->attr[a].registered = 1;
    lv->attr[a].base = base;
}

void living_set_base(Entity *e, int a, double base) {
    Living *lv = entity_living(e);
    if (!lv->attr[a].registered) { lv->attr[a].registered = 1; lv->attr[a].mod_count = 0; }
    lv->attr[a].base = base;
}

double living_attr_base(const Entity *e, int a) { return e->lv && e->lv->attr[a].registered ? e->lv->attr[a].base : 0.0; }

void living_add_modifier(Entity *e, int a, int64_t most, int64_t least, const char *name, double amount, int op, int saved) {
    Living *lv = entity_living(e);
    Attr *at = &lv->attr[a];
    for (int i = 0; i < at->mod_count; i++) {
        if (at->mods[i].uuid_most == most && at->mods[i].uuid_least == least) {
            snprintf(at->mods[i].name, sizeof at->mods[i].name, "%s", name ? name : "");
            at->mods[i].amount = amount; at->mods[i].op = op; at->mods[i].saved = saved;
            return;
        }
    }
    if (at->mod_count == at->mod_cap) {
        at->mod_cap = at->mod_cap ? at->mod_cap * 2 : 4;
        at->mods = xrealloc(at->mods, sizeof(AttrMod) * (size_t)at->mod_cap);
    }
    AttrMod *m = &at->mods[at->mod_count++];
    m->uuid_most = most; m->uuid_least = least;
    snprintf(m->name, sizeof m->name, "%s", name ? name : "");
    m->amount = amount; m->op = op; m->saved = saved;
}

void living_remove_modifier(Entity *e, int a, int64_t most, int64_t least) {
    if (!e->lv) return;
    Attr *at = &e->lv->attr[a];
    for (int i = 0; i < at->mod_count; i++) {
        if (at->mods[i].uuid_most == most && at->mods[i].uuid_least == least) {
            memmove(&at->mods[i], &at->mods[i + 1], sizeof(AttrMod) * (size_t)(at->mod_count - i - 1));
            at->mod_count--;
            return;
        }
    }
}

int living_has_modifier(const Entity *e, int a, int64_t most, int64_t least) {
    if (!e->lv) return 0;
    const Attr *at = &e->lv->attr[a];
    for (int i = 0; i < at->mod_count; i++) if (at->mods[i].uuid_most == most && at->mods[i].uuid_least == least) return 1;
    return 0;
}

/* [blocks] EntityLivingBase.onUpdate's equipment pass: AbstractAttributeMap.applyAttributeModifiers(
 * ItemStack.getAttributeModifiers(slot)) for every slot in EntityEquipmentSlot order (item.c: the AttributeModifiers
 * NBT list, else the item's own weapon / armor modifiers). A modifier with the UUID of one already present replaces
 * it (removeModifier + applyModifier), so a later slot wins over an earlier one and over the entity's own. */
static int equipment_mods(const Entity *e, int a, ItemAttrMod *out, int max) {
    int n = 0;
    ItemAttrMod tmp[16];
    for (int s = EQ_MAINHAND; s <= EQ_HEAD; s++) {
        const ItemStack *st = entity_equipment(e, s);
        if (stack_empty(st)) continue;
        int k = stack_attribute_modifiers(st, s, tmp, 16);
        for (int i = 0; i < k; i++) {
            if (attribute_by_name(tmp[i].attr) != a) continue;
            int j = 0;
            while (j < n && !(out[j].most == tmp[i].most && out[j].least == tmp[i].least)) j++;
            if (j < n) out[j] = tmp[i];
            else if (n < max) out[n++] = tmp[i];
        }
    }
    return n;
}
static int mod_replaced(const AttrMod *m, const ItemAttrMod *im, int n) {
    for (int i = 0; i < n; i++) if (im[i].most == m->uuid_most && im[i].least == m->uuid_least) return 1;
    return 0;
}

/* EntityLivingBase.getAIMoveSpeed is the landMovementFactor setAIMoveSpeed left; EntityPlayer's override reads
 * MOVEMENT_SPEED live, so a sprint started (or a potion run out) this tick counts in this tick's travel already */
float entity_ai_move_speed(const Entity *e) {
    return e->kind == ENT_PLAYER ? (float)entity_attribute(e, ATTR_MOVEMENT_SPEED) : e->landMovementFactor;
}

double entity_attribute(const Entity *e, int a) {
    if (!e || a < 0 || a >= ATTR_COUNT) return 0.0;
    Living *lv = e->lv;
    if (!lv && e->kind == ENT_PLAYER) lv = entity_living((Entity *)e);
    if (!lv || !lv->attr[a].registered) return 0.0;
    const Attr *at = &lv->attr[a];
    ItemAttrMod im[24];
    int nim = equipment_mods(e, a, im, 24);
    /* ModifiableAttributeInstance.computeValue */
    double d = at->base;
    for (int i = 0; i < at->mod_count; i++) if (at->mods[i].op == 0 && !mod_replaced(&at->mods[i], im, nim)) d += at->mods[i].amount;
    for (int i = 0; i < nim; i++) if (im[i].op == 0) d += im[i].amount;
    double d2 = d;
    for (int i = 0; i < at->mod_count; i++) if (at->mods[i].op == 1 && !mod_replaced(&at->mods[i], im, nim)) d2 += d * at->mods[i].amount;
    for (int i = 0; i < nim; i++) if (im[i].op == 1) d2 += d * im[i].amount;
    for (int i = 0; i < at->mod_count; i++) if (at->mods[i].op == 2 && !mod_replaced(&at->mods[i], im, nim)) d2 *= 1.0 + at->mods[i].amount;
    for (int i = 0; i < nim; i++) if (im[i].op == 2) d2 *= 1.0 + im[i].amount;
    return clampd(d2, ATTRS[a].lo, ATTRS[a].hi);
}

/* IAttributeInstance.getBaseValue (0 if not registered) - [gui] the tooltip adds the player's to its own modifiers */
double entity_attribute_base(const Entity *e, int a) {
    if (!e || a < 0 || a >= ATTR_COUNT) return 0.0;
    Living *lv = e->lv;
    if (!lv && e->kind == ENT_PLAYER) lv = entity_living((Entity *)e);
    return lv && lv->attr[a].registered ? lv->attr[a].base : 0.0;
}

double player_reach_distance(const Entity *e) {
    const Living *lv = e ? e->lv : NULL;
    if (!lv || !lv->attr[ATTR_REACH_DISTANCE].registered) return 5.0;
    return entity_attribute(e, ATTR_REACH_DISTANCE);
}

float entity_max_health(const Entity *e) {
    if (!e) return 20.0f;
    if (!e->lv && e->kind != ENT_PLAYER) return 20.0f;
    return (float)entity_attribute(e, ATTR_MAX_HEALTH);
}

/* audit: public read-only accessors for the HUD (entity.h), so gui code need not include entity_internal.h */
int entity_effect_count(const Entity *e) { return e && e->lv ? e->lv->effect_count : 0; }

int entity_effect_at(const Entity *e, int i, PotionSpec *out) {
    if (!e || !e->lv || i < 0 || i >= e->lv->effect_count || !out) return 0;
    const Effect *f = &e->lv->effects[i];
    out->potion = f->potion; out->duration = f->duration; out->amplifier = f->amplifier;
    out->ambient = f->ambient; out->particles = f->particles;
    return 1;
}

int entity_potion_ambient(const Entity *e, int potion) {
    if (!e || !e->lv) return -1;
    for (int i = 0; i < e->lv->effect_count; i++)
        if (e->lv->effects[i].potion == potion) return e->lv->effects[i].ambient ? 1 : 0;
    return -1;
}

float entity_absorption(const Entity *e) { return e && e->lv ? e->lv->absorption_amount : 0.0f; }

/* ------------------------------------------------------------------ construction */
static Living *living_alloc(Entity *e) {
    Living *lv = xcalloc(1, sizeof *lv);
    e->lv = lv;
    lv->active_hand = -1;
    lv->max_hurt_resistant_time = 20;
    lv->max_home_distance = -1.0f;
    lv->age_width = -1.0f;
    for (int i = 0; i < 2; i++) lv->hand_drop[i] = 0.085f;
    for (int i = 0; i < 4; i++) lv->armor_drop[i] = 0.085f;
    return lv;
}

Living *entity_living(Entity *e) {
    if (e->lv) return e->lv;
    if (e->kind == ENT_PLAYER) {
        living_construct_player(e);
        return e->lv;
    }
    return living_alloc(e);
}

void living_construct_player(Entity *e) {
    Living *lv = living_alloc(e);
    (void)lv;
    /* EntityLivingBase constructor: three Math.random() draws (the yaw it sets is replaced by the player's own) */
    for (int i = 0; i < 3; i++) (void)java_math_random();
    living_register_attr(e, ATTR_MAX_HEALTH, 20.0);
    living_register_attr(e, ATTR_KNOCKBACK_RESISTANCE, 0.0);
    living_register_attr(e, ATTR_MOVEMENT_SPEED, 0.1);
    living_register_attr(e, ATTR_ARMOR, 0.0);
    living_register_attr(e, ATTR_ARMOR_TOUGHNESS, 0.0);
    living_register_attr(e, ATTR_ATTACK_DAMAGE, 1.0);
    living_register_attr(e, ATTR_ATTACK_SPEED, 4.0);
    living_register_attr(e, ATTR_LUCK, 0.0);
    /* [fgmisc] Forge's EntityPlayer.applyEntityAttributes registers REACH_DISTANCE too: with a mod loaded the player
     * has it (saved, and sent to the clients as a watched attribute, as by a Forge server); without, vanilla's map */
    if (mods_active()) living_register_attr(e, ATTR_REACH_DISTANCE, 5.0);
    World *w = e->world;
    int64_t m, l;
    if (w && w->info.player && nbt_get_uuid(w->info.player, "UUID", &m, &l)) { e->uuid_most = m; e->uuid_least = l; }
    else if (!e->uuid_most && !e->uuid_least) {
        JRandom r; jr_seed(&r, w ? w->info.seed ^ 0x5DEECE66DLL : 1);
        e->uuid_most = (int64_t)(((uint64_t)jr_next_long(&r) & ~0xF000ULL) | 0x4000ULL);
        e->uuid_least = (int64_t)(((uint64_t)jr_next_long(&r) & 0x3FFFFFFFFFFFFFFFULL) | 0x8000000000000000ULL);
    }
}

void living_construct(Entity *e) {
    Living *lv = living_alloc(e);
    const EntityType *t = e->type;
    living_register_attr(e, ATTR_MAX_HEALTH, 20.0);
    living_register_attr(e, ATTR_KNOCKBACK_RESISTANCE, 0.0);
    living_register_attr(e, ATTR_MOVEMENT_SPEED, (double)0.7f);
    living_register_attr(e, ATTR_ARMOR, 0.0);
    living_register_attr(e, ATTR_ARMOR_TOUGHNESS, 0.0);
    e->stepHeight = 0.6f;
    /* EntityLivingBase constructor: randomUnused1, randomUnused2 and the yaw all come from Math.random() (audit: the
     * yaw was drawn from the entity's own Random, which shifted every later draw of it) */
    (void)java_math_random();
    (void)java_math_random();
    e->rotationYaw = e->rotationYawHead = (float)(java_math_random() * 6.2831854820251465);
    if (t && (t->flags & ETF_AI)) {
        lv->is_mob = 1;
        living_register_attr(e, ATTR_FOLLOW_RANGE, 16.0);
        /* audit: slime / magma cube (EntityLiving) and ghast (EntityFlying) are IMob but not EntityMob: no attackDamage */
        if ((t->flags & ETF_MONSTER) && !entity_is_type(e, "slime") && !entity_is_type(e, "magma_cube") && !entity_is_type(e, "ghast"))
            living_register_attr(e, ATTR_ATTACK_DAMAGE, 2.0);
        const EntityVT *vt = entity_vt(e);
        nav_init(e, vt->nav_kind);
        for (int i = 0; i < PNT_COUNT; i++) lv->path_priority[i] = PATH_NODE_PRIORITY[i];
        if ((t->flags & ETF_MONSTER) && t->kind == ENT_OTHER) lv->experience_value = 5;
    }
    if (t && (t->flags & ETF_AGEABLE)) {
        lv->age_width = t->width;
        lv->age_height = t->height;
    }
    e->health = (float)entity_attribute(e, ATTR_MAX_HEALTH);
}

/* ------------------------------------------------------------------ health */

void living_set_health(Entity *e, float h) {
    e->health = clampf(h, 0.0f, entity_max_health(e));
}

void living_heal(Entity *e, float amount) {
    /* ForgeEventFactory.onLivingHeal first: LivingHealEvent may change the amount or cancel it (to 0) */
    if (!mods_event_living_heal(e, &amount) || amount <= 0.0f) return;
    if (e->health > 0.0f) living_set_health(e, e->health + amount);
}

int living_is_undead(const Entity *e) {
    const EntityVT *vt = entity_vt(e);
    return vt->creature_attribute && vt->creature_attribute(e) == CREATURE_UNDEAD;
}

/* ------------------------------------------------------------------ difficulty / world helpers */
static const float MOON_FACTORS[8] = {1.0f, 0.75f, 0.5f, 0.25f, 0.0f, 0.25f, 0.5f, 0.75f};

float difficulty_additional_at(World *w, int x, int y, int z) {
    (void)y;
    int d = w->info.difficulty;
    if (d == 0) return 0.0f;
    int64_t inhabited = 0;
    float moon = 0.0f;
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (c) {
        inhabited = c->inhabited_time;
        moon = MOON_FACTORS[world_get_moon_phase(w) & 7];
    }
    int hard = d == 3;
    float f2 = 0.75f;
    float f3 = clampf(((float)w->info.world_time + -72000.0f) / 1440000.0f, 0.0f, 1.0f) * 0.25f;
    f2 += f3;
    float f4 = 0.0f;
    f4 += clampf((float)inhabited / 3600000.0f, 0.0f, 1.0f) * (hard ? 1.0f : 0.75f);
    f4 += clampf(moon * 0.25f, 0.0f, f3);
    if (d == 1) f4 *= 0.5f;
    return (float)d * (f2 + f4);
}

float difficulty_clamped_at(World *w, int x, int y, int z) {
    float a = difficulty_additional_at(w, x, y, z);
    if (a < 2.0f) return 0.0f;
    if (a > 4.0f) return 1.0f;
    return (a - 2.0f) / 2.0f;
}


int living_is_valid_light_level(Entity *e) {
    World *w = e->world;
    int x = floor_i(e->posX), y = floor_i(e->bb.minY), z = floor_i(e->posZ);
    if (world_get_light_for(w, LIGHT_SKY, x, y, z) > jr_next_int_n(&e->rand, 32)) return 0;
    int n = world_get_light(w, x, y, z, 1);
    if ((double)(w->thunder_strength * w->rain_strength) > 0.9) {   /* World.isThundering, the strengths only */
        int old = w->skylight_subtracted;
        w->skylight_subtracted = 10;
        n = world_get_light(w, x, y, z, 1);
        w->skylight_subtracted = old;
    }
    return n <= jr_next_int_n(&e->rand, 8);
}

/* ------------------------------------------------------------------ defaults (resolved by entity_types.c) */
static int is_type_flag(const Entity *e, int f) { return e->type && (e->type->flags & f); }

void living_fall_default(Entity *e, float dist, float mult) {
    if (is_type_flag(e, ETF_FLYING) || is_type_flag(e, ETF_GOLEM)) return;
    /* EntityLivingBase.fall: ForgeHooks.onLivingFall first, which may cancel it or change the distance and multiplier */
    if (!mods_event_living_fall(e, &dist, &mult)) return;
    for (int i = 0; i < e->passenger_count; i++) entity_fall(e->passengers[i], dist, mult);
    int jb = entity_potion_amplifier(e, EFF_JUMP_BOOST);
    float f3 = jb < 0 ? 0.0f : (float)(jb + 1);
    int n = (int)ceil((dist - 3.0f - f3) * mult);
    if (n > 0) {
        int monster = is_type_flag(e, ETF_MONSTER);
        entity_play_sound(e, n > 4 ? (monster ? "entity.hostile.big_fall" : "entity.generic.big_fall") : (monster ? "entity.hostile.small_fall" : "entity.generic.small_fall"), 1.0f, 1.0f);
        entity_attack(e, DMG_FALL, (float)n);
        BState s = world_get_state(e->world, floor_i(e->posX), floor_i(e->posY - 0.2f), floor_i(e->posZ));
        if (blk_material(s) != &MAT_AIR) {
            SoundTypeId t = bs_block(s)->sound;
            const char *fall_sound(SoundTypeId t);
            float sound_type_volume(SoundTypeId t);
            float sound_type_pitch(SoundTypeId t);
            entity_play_sound(e, fall_sound(t), sound_type_volume(t) * 0.5f, sound_type_pitch(t) * 0.75f);
        }
    }
}

float living_block_path_weight_default(Entity *e, int x, int y, int z) {
    if (is_type_flag(e, ETF_ANIMAL)) {
        if (BS_ID(world_get_state(e->world, x, y - 1, z)) == ID_GRASS) return 10.0f;
        return world_light_brightness(e->world, x, y, z) - 0.5f;
    }
    if (is_type_flag(e, ETF_MONSTER) && e->type->kind == ENT_OTHER) return 0.5f - world_light_brightness(e->world, x, y, z);
    return 0.0f;
}

int living_can_spawn_here_default(Entity *e) {
    World *w = e->world;
    int x = floor_i(e->posX), y = floor_i(e->bb.minY), z = floor_i(e->posZ);
    if (is_type_flag(e, ETF_WATER)) return 1;
    if (is_type_flag(e, ETF_MONSTER)) {
        if (w->info.difficulty == 0) return 0;
        if (!living_is_valid_light_level(e)) return 0;
    }
    if (is_type_flag(e, ETF_ANIMAL)) {
        if (BS_ID(world_get_state(w, x, y - 1, z)) != ID_GRASS) return 0;
        if (world_get_light(w, x, y, z, 0) <= 8 && !(w->skylight_subtracted == 0 && 0)) {
            /* World.getLight(pos) without skylight subtraction */
            Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
            int raw = 0;
            if (c) {
                int sky = world_get_light_for(w, LIGHT_SKY, x, y, z), blk = world_get_light_for(w, LIGHT_BLOCK, x, y, z);
                raw = sky > blk ? sky : blk;
            }
            if (raw <= 8) return 0;
        }
    }
    /* EntityLiving.getCanSpawnHere: state below canEntitySpawn — true for every block except magma (BlockMagma:
     * only fire-immune entities). Barriers / bedrock are rejected earlier by canCreatureTypeSpawnAtLocation. */
    BState below = world_get_state(w, floor_i(e->posX), floor_i(e->posY) - 1, floor_i(e->posZ));
    if (BS_ID(below) == 213 && !e->isImmuneToFire) return 0;
    /* EntityCreature: path weight >= 0 */
    if (e->lv && e->lv->is_mob) {
        const EntityVT *vt = entity_vt(e);
        if (vt->block_path_weight(e, floor_i(e->posX), floor_i(e->bb.minY), floor_i(e->posZ)) < 0.0f) return 0;
    }
    return 1;
}

int living_is_not_colliding_default(Entity *e) {
    if (is_type_flag(e, ETF_WATER)) return world_check_no_entity_collision(e->world, e->bb, e);
    if (world_contains_any_liquid(e->world, e->bb)) return 0;
    BoxList l = {0};
    world_get_collision_boxes(e->world, e, e->bb, &l);
    int empty = l.count == 0;
    free(l.boxes);
    return empty && world_check_no_entity_collision(e->world, e->bb, e);
}

int living_can_despawn_default(Entity *e) {
    if (is_type_flag(e, ETF_ANIMAL) || is_type_flag(e, ETF_GOLEM)) return 0;
    return 1;
}

int living_experience_default(Entity *e, Entity *player) {
    (void)player;
    Living *lv = e->lv;
    if (is_type_flag(e, ETF_ANIMAL) || is_type_flag(e, ETF_WATER)) return 1 + jr_next_int_n(&e->world->rand, 3);
    if (!lv->is_mob) return 0;
    if (lv->experience_value > 0) {
        int n = lv->experience_value;
        for (int i = 0; i < 4; i++) if (!stack_empty(&lv->armor[i]) && lv->armor_drop[i] <= 1.0f) n += 1 + jr_next_int_n(&e->rand, 3);
        for (int i = 0; i < 2; i++) if (!stack_empty(&lv->hands[i]) && lv->hand_drop[i] <= 1.0f) n += 1 + jr_next_int_n(&e->rand, 3);
        return n;
    }
    return lv->experience_value;
}

const char *living_hurt_sound_default(Entity *e, const DamageSource *s) {
    (void)s;
    if (is_type_flag(e, ETF_GOLEM)) return NULL;
    return is_type_flag(e, ETF_MONSTER) ? "entity.hostile.hurt" : "entity.generic.hurt";
}
const char *living_death_sound_default(Entity *e) {
    if (is_type_flag(e, ETF_GOLEM)) return NULL;
    return is_type_flag(e, ETF_MONSTER) ? "entity.hostile.death" : "entity.generic.death";
}
int living_talk_interval_default(Entity *e) {
    if (is_type_flag(e, ETF_ANIMAL) || is_type_flag(e, ETF_WATER) || is_type_flag(e, ETF_GOLEM)) return 120;
    return 80;
}
int living_creature_attribute_default(const Entity *e) { (void)e; return CREATURE_UNDEFINED; }
int living_can_attack_default(Entity *e, Entity *target) { (void)e; return !entity_is_type(target, "ghast"); }

int living_is_on_same_team_default(Entity *e, Entity *other) {
    /* audit: only EntityTameable overrides isOnSameTeam; a tamed horse / llama is on no team with its owner (a llama
     * hurt by its owner spits back), so require ETF_TAMEABLE here */
    if (e->lv && e->lv->tamed && e->lv->has_owner && is_type_flag(e, ETF_TAMEABLE)) {
        Entity *owner = tameable_owner(e);
        if (other == owner) return 1;
        if (owner && owner != e) return sb_entity_same_team(owner, other);   /* the owner (a player) is not tameable */
    }
    return sb_entity_same_team(e, other);   /* Entity.isOnSameTeam: scoreboard teams (commands agent) */
}

int living_can_be_collided_default(const Entity *e) { return !e->isDead; }
int living_can_be_pushed_default(const Entity *e) {
    if (!entity_is_alive(e)) return 0;
    return !entity_is_on_ladder((Entity *)e);
}

int animal_is_breeding_item_default(Entity *e, const ItemStack *s) { (void)e; return !stack_empty(s) && s->id == 296; }
int animal_can_mate_with_default(Entity *e, Entity *other) {
    if (other == e || other->type != e->type) return 0;
    return animal_is_in_love(e) && animal_is_in_love(other);
}

void living_set_scale_for_age_default(Entity *e, int child) {
    Living *lv = e->lv;
    if (lv->age_width <= 0.0f) return;
    float s = child ? 0.5f : 1.0f;
    entity_set_size(e, lv->age_width * s, lv->age_height * s);
}

void ageable_set_size(Entity *e, float w, float h) {
    Living *lv = entity_living(e);
    int had = lv->age_width > 0.0f;
    lv->age_width = w;
    lv->age_height = h;
    if (!had) entity_set_size(e, w, h);
    else living_set_scale_for_age_default(e, lv->growing_age < 0);
}

int living_process_interact_default(Entity *e, Entity *player, int hand) {
    if (is_type_flag(e, ETF_ANIMAL)) return animal_process_interact(e, player, hand);
    return 0;
}

float living_sound_volume_default(Entity *e) { (void)e; return 1.0f; }
int living_max_spawned_default(Entity *e) { (void)e; return 4; }

int living_max_fall_height_default(Entity *e) {
    Living *lv = e->lv;
    if (!lv || !lv->attack_target) return 3;
    int n = (int)(e->health - entity_max_health(e) * 0.33f);
    n -= (3 - e->world->info.difficulty) * 4;
    if (n < 0) n = 0;
    return n + 3;
}

int living_is_potion_applicable_default(Entity *e, int potion) {
    if (living_is_undead(e)) return potion != EFF_REGENERATION && potion != EFF_POISON;
    return 1;
}

int living_should_attack_default(Entity *e, Entity *target, Entity *owner) { (void)e; (void)target; (void)owner; return 1; }

int living_sound_category(const Entity *e) {
    if (e->kind == ENT_PLAYER) return SC_PLAYERS;
    /* audit: EntitySlime / EntityMagmaCube do not override getSoundCategory (Entity default NEUTRAL) */
    if (e->type && (e->type->flags & ETF_MONSTER) && !entity_is_type(e, "slime") && !entity_is_type(e, "magma_cube")) return SC_HOSTILE;
    if (e->type && e->type->category == CAT_AMBIENT) return SC_AMBIENT;
    /* audit: EntityRabbit.getSoundCategory: the killer bunny (type 99) is HOSTILE */
    if (entity_is_type(e, "rabbit") && entity_get_int((Entity *)e, "rabbit.type", 0) == 99) return SC_HOSTILE;
    return SC_NEUTRAL;
}

float living_sound_pitch(Entity *e) {
    const EntityVT *vt = entity_vt(e);
    if (vt->sound_pitch) return vt->sound_pitch(e);
    int child = vt->is_child ? vt->is_child(e) : 0;
    return jr_float_diff(&e->rand) * 0.2f + (child ? 1.5f : 1.0f);
}

void living_play_living_sound(Entity *e) {
    const EntityVT *vt = entity_vt(e);
    const char *s = vt->ambient_sound ? vt->ambient_sound(e) : NULL;
    if (s) entity_play_sound(e, s, vt->sound_volume(e), living_sound_pitch(e));
}

void living_play_hurt_sound(Entity *e, const DamageSource *src) {
    const EntityVT *vt = entity_vt(e);
    if (e->lv && e->lv->is_mob) e->lv->living_sound_time = -vt->talk_interval(e);
    const char *s = vt->hurt_sound ? vt->hurt_sound(e, src) : NULL;
    if (e->kind == ENT_PLAYER) {
        s = src->type == DMG_ON_FIRE ? "entity.player.hurt_on_fire" : src->type == DMG_DROWN ? "entity.player.hurt_drown" : "entity.player.hurt";
        entity_play_sound(e, s, 1.0f, jr_float_diff(&e->rand) * 0.2f + 1.0f);
        return;
    }
    if (s) entity_play_sound(e, s, vt->sound_volume(e), living_sound_pitch(e));
}

/* ------------------------------------------------------------------ equipment */
ItemStack *living_slot(Entity *e, int slot) {
    if (e->kind == ENT_PLAYER && e->player) {
        Player *p = e->player;
        if (slot == EQ_MAINHAND) return &p->main[p->current_item];
        if (slot == EQ_OFFHAND) return &p->offhand;
        return &p->armor[slot - 2];
    }
    Living *lv = entity_living(e);
    if (slot < 2) return &lv->hands[slot];
    return &lv->armor[slot - 2];
}

/* EntityLiving.setItemStackToSlot (+ the type's override through on_set_slot) */
void living_set_slot(Entity *e, int slot, ItemStack st) {
    ItemStack *s = living_slot(e, slot);
    if (s->tag != st.tag) stack_free(s);
    *s = st;
    const EntityVT *vt = e->type ? entity_vt(e) : NULL;
    if (vt && vt->on_set_slot) vt->on_set_slot(e, slot, s);
}

/* EntityLiving.replaceItemInInventory (also EntityArmorStand's, which is the same): slot 98 main hand, 99 off hand,
 * 100 + EntityEquipmentSlot.getIndex() for feet / legs / chest / head; the stack must be empty, fit the slot
 * (isItemStackInSlot: hands accept each other's items) or go on the head. Takes ownership of *st on success. */
int living_replace_item_default(Entity *e, int slot, ItemStack *st) {
    int eq;
    if (slot == 98) eq = EQ_MAINHAND;
    else if (slot == 99) eq = EQ_OFFHAND;
    else if (slot >= 100 && slot <= 103) eq = EQ_FEET + (slot - 100);
    else return 0;
    if (!stack_empty(st) && eq != EQ_HEAD) {
        int s2 = living_slot_for_item(st);
        if (!(s2 == eq || (s2 == EQ_MAINHAND && eq == EQ_OFFHAND) || (s2 == EQ_OFFHAND && eq == EQ_MAINHAND))) return 0;
    }
    living_set_slot(e, eq, *st);
    return 1;
}

/* Entity.replaceItemInInventory for /replaceitem entity (the EntityPlayer override stays in commands.c) */
int entity_replace_item_in_inventory(Entity *e, int slot, ItemStack st) {
    if (!e || !e->type || e->kind == ENT_PLAYER) return 0;
    const EntityVT *vt = entity_vt(e);
    if (vt->replace_item) return vt->replace_item(e, slot, &st);
    if (!e->lv || !(e->type->flags & ETF_LIVING)) return 0;   /* Entity.replaceItemInInventory: false */
    return living_replace_item_default(e, slot, &st);
}

/* EntityLiving.setDropChance: > 1.0 keeps the item on death and stops the mob from swapping it (dispensed armor
 * uses 2.0f). slot is EQ_* (EQ_MAINHAND / EQ_OFFHAND map to the hand chances, the four armor slots to theirs). */
void living_set_drop_chance(Entity *e, int slot, float chance) {
    Living *lv = entity_living(e);
    if (!lv) return;
    if (slot == EQ_MAINHAND || slot == EQ_OFFHAND) lv->hand_drop[slot] = chance;
    else if (slot >= EQ_FEET && slot <= EQ_HEAD) lv->armor_drop[slot - EQ_FEET] = chance;
}

int living_slot_for_item(const ItemStack *s) {
    if (stack_empty(s)) return EQ_MAINHAND;
    if (s->id == ID_PUMPKIN || s->id == 397) return EQ_HEAD;
    const Item *it = item_by_id(s->id);
    if (it && it->mod_handle > 0) {
        /* Forge's getSlotForItemStack: a mod item's own getEquipmentSlot, then its ItemArmor type / shield */
        int ms = stack_mod_equip_slot(s, NULL);
        if (ms >= 0) return ms;
    }
    if (it && it->kind == ITEM_ARMOR) return EQ_FEET + it->armor_slot;
    if (s->id == 443) return EQ_CHEST;   /* elytra */
    if (s->id == 442) return EQ_OFFHAND; /* shield */
    return EQ_MAINHAND;
}

int living_total_armor(Entity *e) { return floor_i(entity_attribute(e, ATTR_ARMOR)); }

static int armor_by_chance(int slot, int n) {
    static const int ids[4][5] = {
        {301, 317, 305, 309, 313},   /* feet: leather, gold, chain, iron, diamond */
        {300, 316, 304, 308, 312},
        {299, 315, 303, 307, 311},
        {298, 314, 302, 306, 310},
    };
    if (n < 0 || n > 4) return 0;
    return ids[slot - EQ_FEET][n];
}

void living_set_equipment_based_on_difficulty(Entity *e, float clamped) {
    JRandom *r = &e->rand;
    if (!(jr_next_float(r) < 0.15f * clamped)) return;
    int n = jr_next_int_n(r, 2);
    float f = e->world->info.difficulty == 3 ? 0.1f : 0.25f;
    if (jr_next_float(r) < 0.095f) n++;
    if (jr_next_float(r) < 0.095f) n++;
    if (jr_next_float(r) < 0.095f) n++;
    int first = 1;
    static const int order[4] = {EQ_FEET, EQ_LEGS, EQ_CHEST, EQ_HEAD};  /* EntityEquipmentSlot.values() armor order */
    for (int i = 0; i < 4; i++) {
        int slot = order[i];
        ItemStack *st = living_slot(e, slot);
        if (!first && jr_next_float(r) < f) break;
        first = 0;
        if (!stack_empty(st)) continue;
        int id = armor_by_chance(slot, n);
        if (id) living_set_slot(e, slot, stack_make(id, 1, 0));
    }
}

/* ------------------------------------------------------------------ Frost Walker
 * EnchantmentFrostWalker.freezeNearby: turns source water within min(16, 2 + level) blocks of the entity, one layer
 * below it and with air above, into frosted ice that melts again after 60..120 ticks. */
void living_frost_walk(Entity *e, int bx, int by, int bz) {
    int level = ench_max_level_armor(e, ENCH_FROST_WALKER_ID);
    if (level <= 0 || !e->onGround) return;
    World *w = e->world;
    float f = (float)(2 + level);
    if (f > 16.0f) f = 16.0f;
    const Block *ice = block_by_id(ID_FROSTED_ICE);
    if (!ice) return;
    int r = (int)f;
    for (int x = bx - r; x <= bx + r; x++)
        for (int z = bz - r; z <= bz + r; z++) {
            int y = by - 1;
            double dx = e->posX - ((double)x + 0.5), dy = e->posY - ((double)y + 0.5), dz = e->posZ - ((double)z + 0.5);
            if (dx * dx + dy * dy + dz * dz > (double)(f * f)) continue;
            if (blk_material(world_get_state(w, x, y + 1, z)) != &MAT_AIR) continue;
            BState here = world_get_state(w, x, y, z);
            if (blk_material(here) != &MAT_WATER || bs_get(here, &PROP_LEVEL15) != 0) continue;
            /* World.mayPlace(FROSTED_ICE, pos, false, DOWN, null) */
            if (!blk_material(here)->replaceable) continue;
            if (!ice->cls->can_place_on_side(ice, w, x, y, z, FACE_DOWN)) continue;
            AABB box;
            if (ice->cls->collision_box(ice, ice->default_state, w, x, y, z, &box)) {
                AABB at = aabb(box.minX + x, box.minY + y, box.minZ + z, box.maxX + x, box.maxY + y, box.maxZ + z);
                if (world_count_entities_in_aabb(w, at, 0) > 0) continue;
            }
            world_set_state(w, x, y, z, ice->default_state, SET_DEFAULT);
            world_schedule_update(w, x, y, z, ice, mh_get_int(&e->rand, 60, 120), 0);
        }
}

/* EntityLiving.setEnchantmentBasedOnDifficulty: the real EnchantmentHelper rolls, not a per-mob table. The slot
 * order is EntityEquipmentSlot.values() filtered to Type.ARMOR, i.e. FEET, LEGS, CHEST, HEAD. */
void living_set_enchantment_based_on_difficulty(Entity *e, float f) {
    JRandom *r = &e->rand;
    ItemStack *main = living_slot(e, EQ_MAINHAND);
    if (!stack_empty(main) && jr_next_float(r) < 0.25f * f) {
        ItemStack in = *main;
        memset(main, 0, sizeof *main);
        living_set_slot(e, EQ_MAINHAND, ench_add_random(r, in, (int)(5.0f + f * (float)jr_next_int_n(r, 18)), 0));
    }
    static const int order[4] = {EQ_FEET, EQ_LEGS, EQ_CHEST, EQ_HEAD};
    for (int i = 0; i < 4; i++) {
        ItemStack *st = living_slot(e, order[i]);
        if (stack_empty(st) || !(jr_next_float(r) < 0.5f * f)) continue;
        ItemStack in = *st;
        memset(st, 0, sizeof *st);
        living_set_slot(e, order[i], ench_add_random(r, in, (int)(5.0f + f * (float)jr_next_int_n(r, 18)), 0));
    }
}

/* EntityLivingBase.renderBrokenItemStack: break sound + five item-crack particles thrown from the eyes */
void living_render_broken_item(Entity *e, const ItemStack *st) {
    if (!e || !e->world || stack_empty(st)) return;
    World *w = e->world;
    entity_play_sound(e, "entity.item.break", 0.8f, 0.8f + jr_next_float(&w->rand) * 0.4f);
    float pitch = -e->rotationPitch * ((float)M_PI / 180.0f), yaw = -e->rotationYaw * ((float)M_PI / 180.0f);
    double cp = (double)mh_cos(pitch), sp = (double)mh_sin(pitch), cy = (double)mh_cos(yaw), sy = (double)mh_sin(yaw);
    for (int i = 0; i < 5; i++) {
        /* Vec3d.rotatePitch then rotateYaw, as vanilla */
        double vx = ((double)jr_next_float(&e->rand) - 0.5) * 0.1, vy = java_math_random() * 0.1 + 0.1, vz = 0.0, t;
        t = vy * cp + vz * sp; vz = vz * cp - vy * sp; vy = t;
        t = vx * cy + vz * sy; vz = vz * cy - vx * sy; vx = t;
        double d = (double)(-jr_next_float(&e->rand)) * 0.6 - 0.3;
        double px = ((double)jr_next_float(&e->rand) - 0.5) * 0.3, py = d, pz = 0.6;
        t = py * cp + pz * sp; pz = pz * cp - py * sp; py = t;
        t = px * cy + pz * sy; pz = pz * cy - px * sy; px = t;
        world_spawn_particle(w, PT_ITEM_CRACK, px + e->posX, py + e->posY + (double)entity_get_eye_height(e), pz + e->posZ,
                             vx, vy + 0.05, vz, st->id);
    }
}

/* AttributeModifier(name, amount, op) takes its UUID from MathHelper.getRandomUUID(ThreadLocalRandom.current()), NOT
 * from the entity's Random: drawing it from e->rand would shift every later roll on the mob off vanilla's sequence. */
void living_random_uuid(int64_t *most, int64_t *least) {
    static SC_THREAD_LOCAL JRandom r;   /* ThreadLocalRandom */
    static SC_THREAD_LOCAL int seeded;
    if (!seeded) { jr_seed(&r, (int64_t)time(NULL) ^ 0x3C6EF372FE94F82ALL); seeded = 1; }
    *most = (jr_next_long(&r) & ~(int64_t)0xF000) | 0x4000;
    *least = (int64_t)(((uint64_t)jr_next_long(&r) & 0x3FFFFFFFFFFFFFFFULL) | 0x8000000000000000ULL);
}

void living_on_initial_spawn(Entity *e, float clamped) {
    (void)clamped;
    Living *lv = entity_living(e);
    if (lv->attr[ATTR_FOLLOW_RANGE].registered) {
        int64_t most, least;
        living_random_uuid(&most, &least);
        living_add_modifier(e, ATTR_FOLLOW_RANGE, most, least, "Random spawn bonus", jr_next_gaussian(&e->rand) * 0.05, 1, 1);
    }
    lv->left_handed = jr_next_float(&e->rand) < 0.05f;
}

void living_enable_persistence(Entity *e) { entity_living(e)->persistence_required = 1; }

/* the armour points a piece gives in its slot: the generic.armor modifiers of ItemStack.getAttributeModifiers */
static int item_slot_armor(const ItemStack *st, int slot) {
    ItemAttrMod m[16];
    double a = 0.0;
    int n = stack_attribute_modifiers(st, slot, m, 16);
    for (int i = 0; i < n; i++) if (m[i].op == 0 && !strcmp(m[i].attr, "generic.armor")) a += m[i].amount;
    return (int)a;
}

/* EntityLivingBase.onUpdate's equipment pass, server side: a slot whose stack is no longer ItemStack.areItemStacksEqual
 * to the one it held is Forge's LivingEquipmentChangeEvent. Kept only while somebody listens. */
void living_equipment_change_check(Entity *e) {
    if (!mods_listened(MOD_EV_EQUIPMENT_CHANGE) || !e->world || e->world->is_remote) return;
    Living *lv = entity_living(e);
    if (!lv->equip_seen) lv->equip_seen = xcalloc(6, sizeof *lv->equip_seen);   /* handInventory starts empty */
    for (int slot = EQ_MAINHAND; slot <= EQ_HEAD; slot++) {
        const ItemStack *now = entity_equipment(e, slot);
        ItemStack *was = &lv->equip_seen[slot];
        int ne = stack_empty(now), we = stack_empty(was);
        if (ne && we) continue;
        if (!ne && !we && now->id == was->id && now->count == was->count && now->damage == was->damage &&
            nbt_equal(now->tag, was->tag)) continue;
        ItemStack before = *was;
        *was = ne ? (ItemStack){0} : stack_copy(now);
        mods_event_equipment_change(e, slot, &before, was);
        stack_free(&before);
    }
}

/* EntityLiving.updateEquipmentIfNeeded */
void living_update_equipment_default(Entity *e, Entity *item) {
    Living *lv = e->lv;
    ItemStack *st = &item->item;
    int slot = living_slot_for_item(st);
    ItemStack *cur = living_slot(e, slot);
    int take = 1;
    const Item *ni = item_by_id(st->id), *ci = stack_empty(cur) ? NULL : item_by_id(cur->id);
    if (ci) {
        int nsword = ni && ni->name && strstr(ni->name, "_sword") != NULL;
        int csword = ci->name && strstr(ci->name, "_sword") != NULL;
        /* "instanceof ItemArmor" and its damageReduceAmount, for a mod's armour too (its front end says which it is;
         * the amount is the armour its own slot's modifiers give, which is ItemArmor's damageReduceAmount) */
        int narmor = ni && ni->kind == ITEM_ARMOR, carmor = ci->kind == ITEM_ARMOR, f;
        int namount = ni ? ni->armor_amount : 0, camount = ci->armor_amount;
        if (ni && ni->mod_handle > 0 && stack_mod_equip_slot(st, &f) >= 0 && (f & 1)) { narmor = 1; namount = item_slot_armor(st, slot); }
        if (ci->mod_handle > 0 && stack_mod_equip_slot(cur, &f) >= 0 && (f & 1)) { carmor = 1; camount = item_slot_armor(cur, slot); }
        if (slot < 2) {
            if (nsword && !csword) take = 1;
            else if (nsword && csword) take = ni->attack_damage == ci->attack_damage ? (st->damage > cur->damage || (st->tag && !cur->tag)) : ni->attack_damage > ci->attack_damage;
            else if (st->id == 261 && cur->id == 261) take = st->tag && !cur->tag;
            else take = 0;
        } else if (narmor && !carmor) {
            take = 1;
        } else if (narmor && carmor && !ench_level(cur, 10)) {
            take = namount == camount ? (st->damage > cur->damage || (st->tag && !cur->tag)) : namount > camount;
        } else {
            take = 0;
        }
    }
    const EntityVT *vt = entity_vt(e);
    if (!take || (vt->can_equip_item && !vt->can_equip_item(e, st))) return;
    double chance = slot < 2 ? lv->hand_drop[slot] : lv->armor_drop[slot - 2];
    if (!stack_empty(cur) && (double)(jr_next_float(&e->rand) - 0.1f) < chance) entity_drop_item(e, stack_copy(cur), 0.0f);
    living_set_slot(e, slot, stack_copy(st));
    if (slot < 2) lv->hand_drop[slot] = 2.0f; else lv->armor_drop[slot - 2] = 2.0f;
    lv->persistence_required = 1;
    entity_on_item_pickup(e, item, st->count);   /* onItemPickup(itemEntity, itemstack.getCount()) */
    item->isDead = 1;
    stack_free(&item->item);
    memset(&item->item, 0, sizeof item->item);
}

/* ------------------------------------------------------------------ swing / active hand */
static int arm_swing_end(Entity *e) {
    const EntityVT *vt = entity_vt(e);
    if (vt->arm_swing_end) return vt->arm_swing_end(e);
    int h = entity_potion_amplifier(e, EFF_HASTE);
    if (h >= 0) return 6 - (1 + h);
    int m = entity_potion_amplifier(e, EFF_MINING_FATIGUE);
    if (m >= 0) return 6 + (1 + m) * 2;
    return 6;
}

void living_swing_arm(Entity *e, int hand) {
    if (!e->isSwingInProgress || e->swingProgressInt >= arm_swing_end(e) / 2 || e->swingProgressInt < 0) {
        e->swingProgressInt = -1;
        e->isSwingInProgress = 1;
        e->swinging_hand = hand;
    }
}

void living_update_arm_swing(Entity *e) {
    int n = arm_swing_end(e);
    if (e->isSwingInProgress) {
        if (++e->swingProgressInt >= n) { e->swingProgressInt = 0; e->isSwingInProgress = 0; }
    } else {
        e->swingProgressInt = 0;
    }
    e->swingProgress = (float)e->swingProgressInt / (float)n;
}

/* the stack's identity as activeItemStack holds it: ItemStack.EMPTY is 0 */
static unsigned stack_identity(const ItemStack *st) { return stack_empty(st) ? 0u : st->uid; }

/* EntityLivingBase.setActiveHand (a mob's: EntityAIAttackRangedBow's skeletons, strays and illusioners; the player's
 * is item_use.c). activeItemStack is the held stack itself, kept by identity (active_uid), and the countdown starts
 * at its getMaxItemUseDuration, 0 for an item with no use. HAND_STATES (active_hand) is the server's to set. */
void living_set_active_hand(Entity *e, int hand) {
    Living *lv = entity_living(e);
    ItemStack *st = living_slot(e, hand ? EQ_OFFHAND : EQ_MAINHAND);
    if (stack_empty(st) || lv->active_hand >= 0) return;
    lv->active_uid = st->uid;
    lv->item_in_use_count = item_use_duration(st);
    if (!e->world || !e->world->is_remote) lv->active_hand = hand;
}

/* EntityLivingBase.resetActiveHand: HAND_STATES cleared by the server only; activeItemStack and the count on both
 * sides (a client's mob whose held stack was replaced keeps its hand flag until the server's update arrives) */
void living_reset_active_hand(Entity *e) {
    Living *lv = entity_living(e);
    if (!e->world || !e->world->is_remote) lv->active_hand = -1;
    lv->active_uid = 0;
    lv->item_in_use_count = 0;
}

/* EntityLivingBase.getActiveItemStack: the held stack while it is still the one the use began with, else NULL
 * (ItemStack.EMPTY) */
ItemStack *living_active_stack(Entity *e) {
    Living *lv = e ? e->lv : NULL;
    if (!lv || lv->active_hand < 0 || !lv->active_uid) return NULL;
    ItemStack *st = living_slot(e, lv->active_hand ? EQ_OFFHAND : EQ_MAINHAND);
    return stack_identity(st) == lv->active_uid ? st : NULL;
}

/* EntityLivingBase.getItemInUseMaxCount: activeItemStack.getMaxItemUseDuration() - the count, 0 with no hand active */
int living_item_in_use_max_count(Entity *e) {
    Living *lv = entity_living(e);
    if (lv->active_hand < 0) return 0;
    const ItemStack *a = living_active_stack(e);
    return (a ? item_use_duration(a) : 0) - lv->item_in_use_count;
}

/* EntityLivingBase.updateActiveHand, on the server and on a client: the held stack is compared with activeItemStack
 * by reference, so a bow replaced by another stack - another bow included, from /replaceitem, a picked-up item or the
 * client's SPacketEntityEquipment - stops the use, while one changed in place does not. updateItemUse's eating and
 * drinking effects need an eaten or drunk item, which no vanilla mob uses. The countdown runs out on the server only:
 * onItemUseFinish gives the bow (the one item a vanilla mob uses) back unchanged and resets the hand. */
void living_update_active_hand(Entity *e) {
    Living *lv = e->lv;
    if (!lv || lv->active_hand < 0) return;
    const ItemStack *held = living_slot(e, lv->active_hand ? EQ_OFFHAND : EQ_MAINHAND);
    if (stack_identity(held) != lv->active_uid) {
        living_reset_active_hand(e);
        return;
    }
    /* updateItemUse(activeItemStack, 5) every 4 ticks of the last 25: the eating / drinking crumbs and sounds */
    if (lv->item_in_use_count <= 25 && lv->item_in_use_count % 4 == 0 && !stack_empty(held)) entity_update_item_use(e, held, 5);
    if (--lv->item_in_use_count == 0 && e->world && !e->world->is_remote && lv->active_uid) living_reset_active_hand(e);
}

/* ------------------------------------------------------------------ targets */
void living_set_attack_target(Entity *e, Entity *target) {
    entity_living(e)->attack_target = target;
    /* EntityLiving.setAttackTarget's last line: ForgeHooks.onLivingSetAttackTarget */
    if (e->world && !e->world->is_remote) mods_event_living_set_target(e, target);
}
Entity *living_attack_target(const Entity *e) { return e->lv ? e->lv->attack_target : NULL; }
void living_set_revenge_target(Entity *e, Entity *target) {
    Living *lv = entity_living(e);
    lv->revenge_target = target;
    lv->revenge_timer = e->ticksExisted;
    /* EntityLivingBase.setRevengeTarget: Forge posts LivingSetAttackTargetEvent for it too */
    if (e->world && !e->world->is_remote) mods_event_living_set_target(e, target);
}
void living_set_last_attacked(Entity *e, Entity *target) {
    Living *lv = entity_living(e);
    lv->last_attacked = entity_is_living(target) ? target : NULL;
    lv->last_attacked_time = e->ticksExisted;
}

/* ------------------------------------------------------------------ helpers: look / move / jump / body */
static float update_rotation(float cur, float target, float max) {
    float d = wrapf(target - cur);
    if (d > max) d = max;
    if (d < -max) d = -max;
    return cur + d;
}

void living_face_entity(Entity *e, Entity *t, float max_yaw, float max_pitch) {
    double dx = t->posX - e->posX, dz = t->posZ - e->posZ, dy;
    if (entity_is_living(t)) dy = t->posY + entity_get_eye_height(t) - (e->posY + entity_get_eye_height(e));
    else dy = (t->bb.minY + t->bb.maxY) / 2.0 - (e->posY + entity_get_eye_height(e));
    double d = (double)(float)sqrt(dx * dx + dz * dz);
    float yaw = (float)(mh_atan2(dz, dx) * 57.2957763671875) - 90.0f;
    float pitch = (float)(-(mh_atan2(dy, d) * 57.2957763671875));
    e->rotationPitch = update_rotation(e->rotationPitch, pitch, max_pitch);
    e->rotationYaw = update_rotation(e->rotationYaw, yaw, max_yaw);
}

void living_look_at_entity(Entity *e, Entity *t, float dyaw, float dpitch) {
    Living *lv = entity_living(e);
    lv->look.x = t->posX;
    lv->look.y = entity_is_living(t) ? t->posY + entity_get_eye_height(t) : (t->bb.minY + t->bb.maxY) / 2.0;
    lv->look.z = t->posZ;
    lv->look.dyaw = dyaw; lv->look.dpitch = dpitch; lv->look.looking = 1;
}

void living_look_at(Entity *e, double x, double y, double z, float dyaw, float dpitch) {
    Living *lv = entity_living(e);
    lv->look.x = x; lv->look.y = y; lv->look.z = z;
    lv->look.dyaw = dyaw; lv->look.dpitch = dpitch; lv->look.looking = 1;
}

void living_look_helper_default(Entity *e) {
    Living *lv = e->lv;
    e->rotationPitch = 0.0f;
    if (lv->look.looking) {
        lv->look.looking = 0;
        double dx = lv->look.x - e->posX;
        double dy = lv->look.y - (e->posY + entity_get_eye_height(e));
        double dz = lv->look.z - e->posZ;
        double d = (double)(float)sqrt(dx * dx + dz * dz);
        float yaw = (float)(mh_atan2(dz, dx) * 57.2957763671875) - 90.0f;
        float pitch = (float)(-(mh_atan2(dy, d) * 57.2957763671875));
        e->rotationPitch = update_rotation(e->rotationPitch, pitch, lv->look.dpitch);
        e->rotationYawHead = update_rotation(e->rotationYawHead, yaw, lv->look.dyaw);
    } else {
        e->rotationYawHead = update_rotation(e->rotationYawHead, e->renderYawOffset, 10.0f);
    }
    float f = wrapf(e->rotationYawHead - e->renderYawOffset);
    if (!nav_no_path(e)) {
        if (f < -75.0f) e->rotationYawHead = e->renderYawOffset - 75.0f;
        if (f > 75.0f) e->rotationYawHead = e->renderYawOffset + 75.0f;
    }
}

void living_move_to(Entity *e, double x, double y, double z, double speed) {
    Living *lv = entity_living(e);
    /* audit: EntityRabbit.RabbitMoveHelper.setMoveTo override (1.5 in water, remembers nextJumpSpeed); only the
     * rabbit has a jump_helper, which keeps the name test off the common path */
    if (e->type && e->type->vt && e->type->vt->jump_helper) { void rabbit_on_set_move_to(Entity *, double *); rabbit_on_set_move_to(e, &speed); }
    lv->move.x = x; lv->move.y = y; lv->move.z = z; lv->move.speed = speed;
    lv->move.action = MOVE_TO;
}

void living_strafe(Entity *e, float forward, float strafe) {
    Living *lv = entity_living(e);
    lv->move.action = MOVE_STRAFE;
    lv->move.forward = forward;
    lv->move.strafe = strafe;
    lv->move.speed = 0.25;
}

void living_set_jumping(Entity *e) { entity_living(e)->jump_flag = 1; }

static void set_ai_move_speed(Entity *e, float f) {
    e->landMovementFactor = f;
    if (e->lv && e->lv->is_mob) e->moveForward = f;
}

void living_move_helper_default(Entity *e) {
    Living *lv = e->lv;
    MoveHelper *m = &lv->move;
    if (m->action == MOVE_STRAFE) {
        float f = (float)entity_attribute(e, ATTR_MOVEMENT_SPEED);
        float f2 = (float)m->speed * f;
        float f3 = m->forward, f4 = m->strafe;
        float f5 = (float)sqrt(f3 * f3 + f4 * f4);
        if (f5 < 1.0f) f5 = 1.0f;
        f5 = f2 / f5;
        f3 *= f5; f4 *= f5;
        float s = mh_sin(e->rotationYaw * RAD), c = mh_cos(e->rotationYaw * RAD);
        float f8 = f3 * c - f4 * s;
        float f9 = f4 * c + f3 * s;
        if (nav_node_type_at(e, floor_i(e->posX + f8), floor_i(e->posY), floor_i(e->posZ + f9)) != PNT_WALKABLE) {
            m->forward = 1.0f;
            m->strafe = 0.0f;
            f2 = f;
        }
        set_ai_move_speed(e, f2);
        e->moveForward = m->forward;
        e->moveStrafing = m->strafe;
        m->action = MOVE_WAIT;
    } else if (m->action == MOVE_TO) {
        m->action = MOVE_WAIT;
        double dx = m->x - e->posX, dy = m->y - e->posY, dz = m->z - e->posZ;
        double d4 = dx * dx + dy * dy + dz * dz;
        if (d4 < 2.500000277905201E-7) { e->moveForward = 0.0f; return; }
        float yaw = (float)(mh_atan2(dz, dx) * 57.2957763671875) - 90.0f;
        e->rotationYaw = limit_angle(e->rotationYaw, yaw, 90.0f);
        set_ai_move_speed(e, (float)(m->speed * entity_attribute(e, ATTR_MOVEMENT_SPEED)));
        float wmax = e->width > 1.0f ? e->width : 1.0f;
        if (dy > (double)e->stepHeight && dx * dx + dz * dz < (double)wmax) {
            living_set_jumping(e);
            m->action = MOVE_JUMPING;
        }
    } else if (m->action == MOVE_JUMPING) {
        set_ai_move_speed(e, (float)(m->speed * entity_attribute(e, ATTR_MOVEMENT_SPEED)));
        if (e->onGround) m->action = MOVE_WAIT;
    } else {
        e->moveForward = 0.0f;
    }
}

/* EntityFlyHelper */
void living_fly_move_helper(Entity *e) {
    Living *lv = e->lv;
    MoveHelper *m = &lv->move;
    if (m->action == MOVE_TO) {
        m->action = MOVE_WAIT;
        e->no_gravity = 1;
        double dx = m->x - e->posX, dy = m->y - e->posY, dz = m->z - e->posZ;
        double d4 = dx * dx + dy * dy + dz * dz;
        if (d4 < 2.500000277905201E-7) { e->moveVertical = 0.0f; e->moveForward = 0.0f; return; }
        float yaw = (float)(mh_atan2(dz, dx) * 57.2957763671875) - 90.0f;
        e->rotationYaw = limit_angle(e->rotationYaw, yaw, 10.0f);
        float f2 = e->onGround ? (float)(m->speed * entity_attribute(e, ATTR_MOVEMENT_SPEED)) : (float)(m->speed * entity_attribute(e, ATTR_FLYING_SPEED));
        set_ai_move_speed(e, f2);
        double d5 = (double)(float)sqrt(dx * dx + dz * dz);
        float pitch = (float)(-(mh_atan2(dy, d5) * 57.2957763671875));
        e->rotationPitch = limit_angle(e->rotationPitch, pitch, 10.0f);
        e->moveVertical = dy > 0.0 ? f2 : -f2;
    } else {
        e->no_gravity = 0;
        e->moveVertical = 0.0f;
        e->moveForward = 0.0f;
    }
}

static float compute_angle_with_bound(float a, float b, float max) {
    float d = wrapf(a - b);
    if (d < -max) d = -max;
    if (d >= max) d = max;
    return a - d;
}

/* EntityBodyHelper.updateRenderAngles */
void living_body_helper_default(Entity *e) {
    Living *lv = e->lv;
    double dx = e->posX - e->prevPosX, dz = e->posZ - e->prevPosZ;
    if (dx * dx + dz * dz > 2.500000277905201E-7) {
        e->renderYawOffset = e->rotationYaw;
        e->rotationYawHead = compute_angle_with_bound(e->renderYawOffset, e->rotationYawHead, 75.0f);
        lv->body_prev_head = e->rotationYawHead;
        lv->body_rot_counter = 0;
        return;
    }
    if (e->passenger_count == 0 || !(e->passengers[0]->lv && e->passengers[0]->lv->is_mob)) {
        float f = 75.0f;
        if (fabs(e->rotationYawHead - lv->body_prev_head) > 15.0f) {
            lv->body_rot_counter = 0;
            lv->body_prev_head = e->rotationYawHead;
        } else {
            lv->body_rot_counter++;
            if (lv->body_rot_counter > 10) {
                f = 1.0f - (float)(lv->body_rot_counter - 10) / 10.0f;
                if (f < 0.0f) f = 0.0f;
                f *= 75.0f;
            }
        }
        e->renderYawOffset = compute_angle_with_bound(e->rotationYawHead, e->renderYawOffset, f);
    }
}

/* EntityLivingBase.updateDistance (non-EntityLiving, e.g. armor stands) */
static float update_distance_base(Entity *e, float f, float f2) {
    float f3 = wrapf(f - e->renderYawOffset);
    e->renderYawOffset += f3 * 0.3f;
    float f4 = wrapf(e->rotationYaw - e->renderYawOffset);
    int back = f4 < -90.0f || f4 >= 90.0f;
    if (f4 < -75.0f) f4 = -75.0f;
    if (f4 >= 75.0f) f4 = 75.0f;
    e->renderYawOffset = e->rotationYaw - f4;
    if (f4 * f4 > 2500.0f) e->renderYawOffset += f4 * 0.2f;
    if (back) f2 *= -1.0f;
    return f2;
}

/* ------------------------------------------------------------------ senses / home */
int living_can_see(Entity *e, Entity *other) {
    Living *lv = entity_living(e);
    for (int i = 0; i < lv->seen_count; i++) if (lv->seen[i] == other) return 1;
    for (int i = 0; i < lv->unseen_count; i++) if (lv->unseen[i] == other) return 0;
    int r = entity_can_see(e, other);
    if (r) { if (lv->seen_count < 16) lv->seen[lv->seen_count++] = other; }
    else { if (lv->unseen_count < 16) lv->unseen[lv->unseen_count++] = other; }
    return r;
}

int living_has_home(Entity *e) { return e->lv && e->lv->max_home_distance != -1.0f; }

int living_is_within_home(Entity *e, int x, int y, int z) {
    Living *lv = e->lv;
    if (!lv || lv->max_home_distance == -1.0f) return 1;
    double dx = lv->home_x - x, dy = lv->home_y - y, dz = lv->home_z - z;
    return dx * dx + dy * dy + dz * dz < (double)(lv->max_home_distance * lv->max_home_distance);
}

void living_set_home(Entity *e, int x, int y, int z, int dist) {
    Living *lv = entity_living(e);
    lv->home_x = x; lv->home_y = y; lv->home_z = z;
    lv->max_home_distance = (float)dist;
}

/* ------------------------------------------------------------------ AI task runner */
static AITask *task_list(Entity *e, int target_list, int **count, int **cap, int **tick, int **disabled) {
    Living *lv = entity_living(e);
    if (target_list) { *count = &lv->ttask_count; *cap = &lv->ttask_cap; *tick = &lv->ttask_tick; *disabled = &lv->ttasks_disabled; return lv->ttasks; }
    *count = &lv->task_count; *cap = &lv->task_cap; *tick = &lv->task_tick; *disabled = &lv->tasks_disabled;
    return lv->tasks;
}

static AITask *ai_add_to(Entity *e, int priority, const AITaskClass *cls, int target_list) {
    Living *lv = entity_living(e);
    int *count, *cap, *tick, *dis;
    AITask *list = task_list(e, target_list, &count, &cap, &tick, &dis);
    if (*count == *cap) {
        *cap = *cap ? *cap * 2 : 8;
        list = xrealloc(list, sizeof(AITask) * (size_t)*cap);
        if (target_list) lv->ttasks = list; else lv->tasks = list;
    }
    AITask *t = &list[(*count)++];
    memset(t, 0, sizeof *t);
    t->cls = cls;
    t->priority = priority;
    t->mutex = cls->mutex;
    t->unseen_memory = 60;
    /* audit: EntityAISwimming's constructor calls PathNavigateGround.setCanSwim(true) / PathNavigateFlying.setCanFloat(true) */
    if (cls == &AI_SWIMMING && !target_list && lv->nav.kind != NAV_SWIMMER) lv->nav.can_swim = 1;
    return t;
}

AITask *ai_add(Entity *e, int priority, const AITaskClass *cls) { return ai_add_to(e, priority, cls, 0); }
AITask *ai_add_target(Entity *e, int priority, const AITaskClass *cls) { return ai_add_to(e, priority, cls, 1); }

void ai_clear_tasks(Entity *e, int target_list) {
    int *count, *cap, *tick, *dis;
    AITask *list = task_list(e, target_list, &count, &cap, &tick, &dis);
    for (int i = 0; i < *count; i++) {
        if (list[i].using_ && list[i].cls->reset) list[i].cls->reset(e, &list[i]);
        path_free(list[i].path);
    }
    *count = 0;
}

void ai_remove(Entity *e, const AITaskClass *cls, int target_list) {
    int *count, *cap, *tick, *dis;
    AITask *list = task_list(e, target_list, &count, &cap, &tick, &dis);
    for (int i = 0; i < *count; i++) {
        if (list[i].cls != cls) continue;
        if (list[i].using_) { list[i].using_ = 0; if (cls->reset) cls->reset(e, &list[i]); }
        path_free(list[i].path);
        memmove(&list[i], &list[i + 1], sizeof(AITask) * (size_t)(*count - i - 1));
        (*count)--;
        return;
    }
}

AITask *ai_find(Entity *e, const AITaskClass *cls, int target_list) {
    int *count, *cap, *tick, *dis;
    AITask *list = task_list(e, target_list, &count, &cap, &tick, &dis);
    for (int i = 0; i < *count; i++) if (list[i].cls == cls) return &list[i];
    return NULL;
}

void ai_set_control_flag(Entity *e, int flag, int enabled) {
    Living *lv = entity_living(e);
    if (enabled) lv->tasks_disabled &= ~flag; else lv->tasks_disabled |= flag;
}

static int task_continue(Entity *e, AITask *t) {
    return t->cls->should_continue ? t->cls->should_continue(e, t) : t->cls->should_execute(e, t);
}

static int task_can_use(AITask *list, int count, int disabled, AITask *t, Entity *e) {
    int any = 0;
    for (int i = 0; i < count; i++) if (list[i].using_) { any = 1; break; }
    if (!any) return 1;
    if ((disabled & t->mutex) > 0) return 0;
    for (int i = 0; i < count; i++) {
        AITask *o = &list[i];
        if (!o->using_ || o == t) continue;
        if (t->priority >= o->priority) {
            if ((t->mutex & o->mutex) != 0) return 0;
        } else {
            int interruptible = o->cls->interruptible ? o->cls->interruptible(e, o) : 1;
            if (!interruptible) return 0;
        }
    }
    return 1;
}

/* indices of the executing tasks in start order (executingTaskEntries is a LinkedHashSet) */
static int tasks_in_start_order(const AITask *list, int n, int *idx, int max) {
    int k = 0;
    for (int i = 0; i < n && k < max; i++) if (list[i].using_) idx[k++] = i;
    for (int a = 1; a < k; a++) {
        int v = idx[a], b = a - 1;
        while (b >= 0 && list[idx[b]].using_ > list[v].using_) { idx[b + 1] = idx[b]; b--; }
        idx[b + 1] = v;
    }
    return k;
}

/* EntityAITasks.onUpdateTasks: executing entries are kept in start order (LinkedHashSet) */
void ai_tasks_update(Entity *e, int target_list) {
    int *count, *cap, *tick, *disabled;
    Living *lv = entity_living(e);
    AITask *list = task_list(e, target_list, &count, &cap, &tick, &disabled);
    int n = *count;
    static SC_THREAD_LOCAL int order_counter;
    if ((*tick)++ % 3 == 0) {
        for (int i = 0; i < n; i++) {
            AITask *t = &list[i];
            if (t->using_) {
                if (task_can_use(list, n, *disabled, t, e) && task_continue(e, t)) continue;
                t->using_ = 0;
                if (t->cls->reset) t->cls->reset(e, t);
                continue;
            }
            if (!task_can_use(list, n, *disabled, t, e) || !t->cls->should_execute(e, t)) continue;
            t->using_ = ++order_counter;
            if (t->cls->start) t->cls->start(e, t);
            if (e->isDead) return;
            list = target_list ? lv->ttasks : lv->tasks;
        }
    } else {
        /* audit: the off-ticks walk executingTaskEntries, i.e. shouldContinueExecuting / resetTask run in start
         * order, not in taskEntries order */
        int ord[64];
        int m = tasks_in_start_order(list, n, ord, 64);
        for (int i = 0; i < m; i++) {
            AITask *t = &list[ord[i]];
            if (!t->using_ || task_continue(e, t)) continue;
            t->using_ = 0;
            if (t->cls->reset) t->cls->reset(e, t);
        }
    }
    /* update executing tasks in start order */
    int idx[64];
    int k = tasks_in_start_order(list, n, idx, 64);
    for (int i = 0; i < k; i++) {
        AITask *t = &list[idx[i]];
        if (t->using_ && t->cls->update) t->cls->update(e, t);
        if (e->isDead) return;
    }
}

/* World.getEntitiesWithinAABB without a cap (audit: the AI's lists stopped at 16..256 entries, so in a crowd - a
 * gold farm's pigmen, a breeder - the nearest mate / target or the pigmen to anger could be left out) */
Entity **living_query_all(World *w, Entity *except, AABB box, int (*filter)(Entity *, void *), void *ctx, Entity **local,
                          int n, int *count) {
    Entity **all = local;
    int cap = n;
    int k = world_entities_in_aabb(w, except, box, NULL, NULL, all, cap);
    while (k == cap) {
        cap *= 4;
        all = xrealloc(all == local ? NULL : all, sizeof(Entity *) * (size_t)cap);
        k = world_entities_in_aabb(w, except, box, NULL, NULL, all, cap);
    }
    int m = 0;
    for (int i = 0; i < k; i++) if (!filter || filter(all[i], ctx)) all[m++] = all[i];
    *count = m;
    return all;
}

/* ------------------------------------------------------------------ despawn */
static void despawn_entity(Entity *e) {
    Living *lv = e->lv;
    const EntityVT *vt = entity_vt(e);
    if (lv->persistence_required) { lv->idle_time = 0; return; }
    /* Forge: every 32nd idle tick LivingSpawnEvent.AllowDespawn may decide instead (DENY: idle again, ALLOW: gone) */
    if ((lv->idle_time & 0x1F) == 0x1F) {
        int res = mods_event_allow_despawn(e->world, e);
        if (res < 0) { lv->idle_time = 0; return; }
        if (res > 0) { entity_set_dead(e); return; }
    }
    /* World.getClosestPlayerToEntity(this, -1): NOT_SPECTATING; only persistenceRequired (name tags, picked-up items,
     * structure mobs ...) protects a mob (audit: spectators counted and any custom name kept a mob) */
    Entity *p = world_closest_player(e->world, e->posX, e->posY, e->posZ, -1.0, 1);
    if (!p) return;
    double d = entity_dist_sq(p, e);
    int can = vt->can_despawn(e);
    if (can && d > 16384.0) entity_set_dead(e);
    if (lv->idle_time > 600 && jr_next_int_n(&e->rand, 800) == 0 && d > 1024.0 && can) entity_set_dead(e);
    else if (d < 1024.0) lv->idle_time = 0;
}

/* UltraFPS "Far Mob AI" (ultrafps.h; the integrated server only, off by default): a mob farther than "Far Mob Range"
 * from every player runs its two task lists - target selection (the target searches), goal selection and the
 * running goals' updates, which is where paths are asked for - only every Nth tick, the ticks spread over the mobs by
 * entity id. On the other ticks it keeps everything else: despawning, path following (the navigator), its own
 * updateAITasks, the move, look and jump helpers and all of onLivingUpdate's physics, so it walks on along its path
 * and only notices a new target, starts a new goal or re-plans later. */
static int far_mob_ai_skips(Entity *e) {
    int rate = ultra_sim_mob_ai_rate();
    if (rate <= 1 || e->world->is_remote) return 0;
    if ((unsigned)(e->ticksExisted + e->id) % (unsigned)rate == 0) return 0;
    Entity *p = world_closest_player(e->world, e->posX, e->posY, e->posZ, -1.0, 0);
    return !p || entity_dist_sq(p, e) > ultra_sim_mob_ai_distance_sq();
}

void living_update_entity_action_state(Entity *e) {
    Living *lv = e->lv;
    const EntityVT *vt = entity_vt(e);
    lv->idle_time++;
    despawn_entity(e);
    if (e->isDead) return;
    lv->seen_count = lv->unseen_count = 0;
    if (!far_mob_ai_skips(e)) {
        ai_tasks_update(e, 1);
        if (e->isDead) return;
        ai_tasks_update(e, 0);
        if (e->isDead) return;
    }
    nav_update(e);
    if (vt->update_ai_tasks) vt->update_ai_tasks(e);
    if (e->isDead) return;
    if (e->riding && e->riding->lv && e->riding->lv->is_mob) {
        Entity *v = e->riding;
        /* entityliving.getNavigator().setPath(this.getNavigator().getPath(), 1.5): the mount takes the rider's Path
         * object itself, so both navigators advance the same index (audit: it got a copy) */
        nav_set_path(v, path_share(lv->nav.path), 1.5);
        v->lv->move = lv->move;
        if (v->lv->move.speed < 1.0) v->lv->move.speed = 1.0;
    }
    vt->move_helper(e);
    vt->look_helper(e);
    if (vt->jump_helper) vt->jump_helper(e);
    else { e->isJumping = lv->jump_flag; lv->jump_flag = 0; }
}

/* ------------------------------------------------------------------ update chain */
void ageable_client_update(Entity *e) {
    /* EntityAgeable.onLivingUpdate with world.isRemote: the growing age is the server's (getGrowingAge answers -1 or 1
     * from the BABY flag), and a forcedAgeTimer this client's own ageUp started (feeding a baby: animal_process_interact
     * on this copy) counts down with a happy-villager sparkle every fourth tick. EntityAnimal's inLove is reset at once
     * on a client for the same reason (getGrowingAge() != 0), so a client shows no in-love hearts but status 18's. */
    Living *lv = e->lv;
    if (!lv || !is_type_flag(e, ETF_AGEABLE)) return;
    if (is_type_flag(e, ETF_ANIMAL)) lv->in_love = 0;
    if (lv->forced_age_timer <= 0) return;
    if (lv->forced_age_timer % 4 == 0) {
        float rv0 = jr_next_float(&e->rand);
        float rv1 = jr_next_float(&e->rand);
        float rv2 = jr_next_float(&e->rand);
        world_spawn_particle(e->world, PT_VILLAGER_HAPPY, e->posX + (double)(rv0 * e->width * 2.0f) - (double)e->width,
                             e->posY + 0.5 + (double)(rv1 * e->height),
                             e->posZ + (double)(rv2 * e->width * 2.0f) - (double)e->width, 0, 0, 0, 0);
    }
    lv->forced_age_timer--;
}

/* EntityLivingBase.onEntityUpdate's air on a client's copy of a living entity (a mob, EntityOtherPlayerMP): the copy
 * runs the same countdown between the server's air updates (data watcher entry 1), and when its own count reaches
 * -20 it makes the eight drowning bubbles from its own Random. attackEntityFrom(DROWN) does nothing on a client. */
void living_client_air_update(Entity *e) {
    if (e->isDead || e->health <= 0.0f) return;
    if (!entity_is_inside_of_material(e, &MAT_WATER)) { e->air = 300; return; }
    const EntityVT *vt = entity_vt(e);
    if ((vt->can_breathe_underwater && vt->can_breathe_underwater(e)) || entity_potion_amplifier(e, EFF_WATER_BREATHING) >= 0) return;
    int resp = ench_max_level_armor(e, 5);                           /* decreaseAirSupply */
    if (!(resp > 0 && jr_next_int_n(&e->rand, resp + 1) > 0)) e->air--;
    if (e->air != -20) return;
    e->air = 0;
    for (int i = 0; i < 8; i++) {
        float a = jr_float_diff(&e->rand), b = jr_float_diff(&e->rand), c = jr_float_diff(&e->rand);
        world_spawn_particle(e->world, PT_WATER_BUBBLE, e->posX + a, e->posY + b, e->posZ + c, e->motionX, e->motionY, e->motionZ, 0);
    }
}

void living_base_update(Entity *e) {
    Living *lv = entity_living(e);
    const EntityVT *vt = entity_vt(e);
    e->prevSwingProgress = e->swingProgress;
    int air_before = e->air;
    entity_base_update(e);
    if (entity_is_alive(e) && entity_is_in_opaque_block(e)) entity_attack(e, DMG_IN_WALL, 1.0f);
    if (e->isImmuneToFire) e->fire = 0;
    if (entity_is_alive(e)) {
        if (entity_is_inside_of_material(e, &MAT_WATER)) {
            int breathe = vt->can_breathe_underwater ? vt->can_breathe_underwater(e) : 0;
            if (!(breathe || entity_potion_amplifier(e, EFF_WATER_BREATHING) >= 0)) {
                int resp = ench_max_level_armor(e, 5);
                if (!(resp > 0 && jr_next_int_n(&e->rand, resp + 1) > 0)) e->air--;
                if (e->air == -20) {
                    e->air = 0;
                    for (int i = 0; i < 8; i++) {
                        float a = jr_float_diff(&e->rand), b = jr_float_diff(&e->rand), c = jr_float_diff(&e->rand);
                        world_spawn_particle(e->world, PT_WATER_BUBBLE, e->posX + a, e->posY + b, e->posZ + c, e->motionX, e->motionY, e->motionZ, 0);
                    }
                    entity_attack(e, DMG_DROWN, 2.0f);
                }
            }
            if (e->riding && entity_is_living(e->riding)) entity_dismount(e);
        } else {
            e->air = 300;
        }
    }
    /* EntityLivingBase.onEntityUpdate: frostWalk once per block the entity moves into */
    {
        int fx = floor_i(e->posX), fy = floor_i(e->posY), fz = floor_i(e->posZ);
        if (!e->world->is_remote && (fx != lv->prev_block[0] || fy != lv->prev_block[1] || fz != lv->prev_block[2])) {
            lv->prev_block[0] = fx; lv->prev_block[1] = fy; lv->prev_block[2] = fz;
            living_frost_walk(e, fx, fy, fz);
        }
    }
    if (entity_is_alive(e) && entity_is_wet(e)) e->fire = e->fire > 0 ? 0 : e->fire;
    e->prevCameraPitch = e->cameraPitch;
    if (e->hurtTime > 0) e->hurtTime--;
    if (e->hurtResistantTime > 0) e->hurtResistantTime--;
    if (e->health <= 0.0f) vt->on_death_update(e);
    if (e->recentlyHit > 0) e->recentlyHit--;
    else lv->attacking_player = NULL;
    if (lv->last_attacked && !entity_is_alive(lv->last_attacked)) lv->last_attacked = NULL;
    if (lv->revenge_target) {
        if (!entity_is_alive(lv->revenge_target)) vt->set_revenge_target(e, NULL);
        else if (e->ticksExisted - lv->revenge_timer > 100) vt->set_revenge_target(e, NULL);
    }
    potion_tick_effects(e);
    lv->prev_moved_distance = lv->moved_distance;
    e->prevRenderYawOffset = e->renderYawOffset;
    e->prevRotationYawHead = e->rotationYawHead;
    e->prevRotationYaw = e->rotationYaw;
    e->prevRotationPitch = e->rotationPitch;
    if (is_type_flag(e, ETF_WATER) && e->type->kind == ENT_OTHER && !entity_is_type(e, "guardian") && !entity_is_type(e, "elder_guardian")) {
        /* EntityWaterMob.onEntityUpdate, after the whole of super.onEntityUpdate (audit: it ran before the hurt timers,
         * the death update and the potion ticks, so a drowning squid's hit landed one hurt-resistance tick early) */
        if (entity_is_alive(e) && !e->inWater) {
            e->air = air_before - 1;
            if (e->air == -20) { e->air = 0; entity_attack(e, DMG_DROWN, 2.0f); }
        } else {
            e->air = 300;
        }
    }
}

/* EntityLivingBase.collideWithNearbyEntities */
/* getTeamCollisionPredicate(e) (commands agent: scoreboard team collisionRule) */
static int push_filter(Entity *o, void *ctx) { return entity_can_be_pushed(o) && sb_collision_ok((Entity *)ctx, o); }

static void collide_with_nearby(Entity *e) {
    /* audit: EntityBat overrides collideWithNearbyEntities with nothing (skip_collide_with(e, NULL)) */
    const EntityVT *svt = e->kind != ENT_PLAYER && e->type ? entity_vt(e) : NULL;
    if (svt && svt->skip_collide_with && svt->skip_collide_with(e, NULL)) return;
    /* getEntitiesInAABBexcluding has no limit: a crowd of more than 64 (a farm with maxEntityCramming 0 or above 64)
     * is queried again into a heap list (audit: the 64 nearest were kept, so a cram limit above 64 never hit) */
    Entity *local[64], **list = local;
    int cap = 64;
    int n = world_entities_in_aabb(e->world, e, e->bb, push_filter, e, list, cap);
    while (n == cap) {
        cap *= 4;
        list = xrealloc(list == local ? NULL : list, sizeof(Entity *) * (size_t)cap);
        n = world_entities_in_aabb(e->world, e, e->bb, push_filter, e, list, cap);
    }
    if (n <= 0) { if (list != local) free(list); return; }
    int cram = gamerule_int_value(e->world, "maxEntityCramming", 24);
    if (cram > 0 && n > cram - 1 && jr_next_int_n(&e->rand, 4) == 0) {
        int c = 0;
        for (int i = 0; i < n; i++) if (!list[i]->riding) c++;
        if (c > cram - 1) entity_attack(e, DMG_CRAMMING, 6.0f);
    }
    const EntityVT *evt = e->kind != ENT_PLAYER && e->type ? entity_vt(e) : NULL;
    for (int i = 0; i < n; i++) {
        Entity *o = list[i];
        const EntityVT *ovt = entity_vt(o);
        if (evt && evt->skip_collide_with && evt->skip_collide_with(e, o)) continue;   /* audit: EntityParrot skips players */
        if (evt && evt->collide_with_entity) evt->collide_with_entity(e, o);   /* audit: collideWithEntity override */
        if (o->kind != ENT_PLAYER && ovt->apply_collision) ovt->apply_collision(o, e);
        else if (!(o->kind == ENT_PLAYER && o->player && o->player->sleeping)) entity_apply_entity_collision(o, e);
    }
    if (list != local) free(list);
}

void living_jump(Entity *e) {
    const EntityVT *vt = entity_vt(e);
    e->motionY = vt->jump_motion ? vt->jump_motion(e) : 0.42f;
    int jb = entity_potion_amplifier(e, EFF_JUMP_BOOST);
    if (jb >= 0) e->motionY += (double)((float)(jb + 1) * 0.1f);
    if (g_portal_gravity_hook && g_portal_gravity_hook(e) < 0.0) e->motionY = -e->motionY;   /* portal.h: gravity upwards */
    if (e->sprinting) {
        float f = e->rotationYaw * RAD;
        e->motionX -= (double)(mh_sin(f) * 0.2f);
        e->motionZ += (double)(mh_cos(f) * 0.2f);
    }
    e->isAirBorne = 1;
    mods_event_living_jump(e);   /* EntityLivingBase.jump's last line: ForgeHooks.onLivingJump */
}

void living_travel(Entity *e, float strafe, float vertical, float forward) { entity_travel(e, strafe, vertical, forward); }

/* ------------------------------------------------------------------ elytra (EntityLivingBase flag 7) */
#define ITEM_ELYTRA 443
/* ItemElytra.isUsable */
int elytra_is_usable(const ItemStack *s) {
    if (!s || s->count <= 0 || s->id != ITEM_ELYTRA) return 0;
    const Item *it = item_by_id(ITEM_ELYTRA);
    return it && s->damage < it->max_damage - 1;
}

int living_is_elytra_flying(const Entity *e) { return e && e->lv && e->lv->fall_flying; }

/* EntityLivingBase.updateElytra: keeps flag 7 only while airborne with an intact elytra, and wears it out by 1
 * durability every 20 ticks of flight. */
void living_update_elytra(Entity *e) {
    Living *lv = e->lv;
    if (!lv) return;
    int bl = lv->fall_flying;
    if (bl && !e->onGround && !e->riding) {
        ItemStack *chest = living_slot(e, EQ_CHEST);
        if (chest && elytra_is_usable(chest)) {
            bl = 1;
            if (!e->world->is_remote && (lv->ticks_elytra_flying + 1) % 20 == 0) stack_damage_item(chest, 1, e);
        } else {
            bl = 0;
        }
    } else {
        bl = 0;
    }
    if (!e->world->is_remote) lv->fall_flying = bl;
}

/* NetHandlerPlayServer CPacketEntityAction.START_FALL_FLYING: the conditions EntityPlayerSP checks before asking to
 * start (jump pressed, airborne, falling, not already flying, not creative-flying, usable elytra in the chest slot).
 * Returns 1 when fall flying started. */
int living_try_start_elytra(Entity *e) {
    Living *lv = entity_living(e);
    if (!lv || lv->fall_flying || e->onGround || e->riding) return 0;
    if (e->motionY >= 0.0) return 0;
    if (e->kind == ENT_PLAYER && e->player && e->player->is_flying) return 0;
    ItemStack *chest = living_slot(e, EQ_CHEST);
    if (!elytra_is_usable(chest)) return 0;
    lv->fall_flying = 1;
    return 1;
}

void living_stop_elytra(Entity *e) { if (e->lv) e->lv->fall_flying = 0; }

/* EntityLivingBase.onUpdate, after onLivingUpdate: ticksElytraFlying, the ticks flag 7 has been on. updateElytra
 * wears the elytra out by it, RenderPlayer.applyRotations tilts the body by it and ModelBiped poses a glider by it;
 * living_tick does it for the mobs, this is for the players (player.c, and the other players' copies on a client). */
void entity_count_elytra_ticks(Entity *e) {
    Living *lv = e ? e->lv : NULL;
    if (lv) lv->ticks_elytra_flying = lv->fall_flying ? lv->ticks_elytra_flying + 1 : 0;
}

/* EntityPlayer.updateSize: gliding (flag 7) 0.6 x 0.6, sleeping 0.2 x 0.2, sneaking 0.6 x 1.65, otherwise 0.6 x 1.8,
 * each only when the new box, grown from the old one's minimum corner, is clear of blocks
 * (World.collidesWithAnyBlock) - so a player who stops sneaking under a low ceiling stays 1.65 tall, and keeps the
 * lower eye height getEyeHeight gives that height */
void entity_player_update_size(Entity *e) {
    if (!e || e->kind != ENT_PLAYER || !e->world) return;
    float w, h;
    if (living_is_elytra_flying(e)) { w = 0.6f; h = 0.6f; }
    else if (e->player && e->player->sleeping) { w = 0.2f; h = 0.2f; }
    else if (entity_is_sneaking(e)) { w = 0.6f; h = 1.65f; }
    else { w = 0.6f; h = 1.8f; }
    if (w == e->width && h == e->height) return;
    AABB b = aabb(e->bb.minX, e->bb.minY, e->bb.minZ, e->bb.minX + (double)w, e->bb.minY + (double)h, e->bb.minZ + (double)w);
    if (!world_collides_with_any(e->world, NULL, b)) entity_set_size(e, w, h);
}

int  entity_try_start_elytra(Entity *player) { return living_try_start_elytra(player); }
int  entity_is_elytra_flying(const Entity *e) { return living_is_elytra_flying(e); }
void entity_stop_elytra(Entity *e) { living_stop_elytra(e); }

/* EntityFlying.travel */
void living_travel_flying(Entity *e, float strafe, float vertical, float forward) {
    World *w = e->world;
    if (e->inWater) {
        entity_move_relative(e, strafe, vertical, forward, 0.02f);
        entity_move(e, 0, e->motionX, e->motionY, e->motionZ);
        e->motionX *= (double)0.8f; e->motionY *= (double)0.8f; e->motionZ *= (double)0.8f;
    } else if (entity_is_in_lava(e)) {
        entity_move_relative(e, strafe, vertical, forward, 0.02f);
        entity_move(e, 0, e->motionX, e->motionY, e->motionZ);
        e->motionX *= 0.5; e->motionY *= 0.5; e->motionZ *= 0.5;
    } else {
        float f4 = 0.91f;
        if (e->onGround) f4 = bs_block(world_get_state(w, floor_i(e->posX), floor_i(e->bb.minY) - 1, floor_i(e->posZ)))->slipperiness * 0.91f;
        float f5 = 0.16277136f / (f4 * f4 * f4);
        entity_move_relative(e, strafe, vertical, forward, e->onGround ? 0.1f * f5 : 0.02f);
        f4 = 0.91f;
        if (e->onGround) f4 = bs_block(world_get_state(w, floor_i(e->posX), floor_i(e->bb.minY) - 1, floor_i(e->posZ)))->slipperiness * 0.91f;
        entity_move(e, 0, e->motionX, e->motionY, e->motionZ);
        e->motionX *= (double)f4; e->motionY *= (double)f4; e->motionZ *= (double)f4;
    }
    e->prevLimbSwingAmount = e->limbSwingAmount;
    double dx = e->posX - e->prevPosX, dz = e->posZ - e->prevPosZ;
    float f6 = (float)sqrt(dx * dx + dz * dz) * 4.0f;
    if (f6 > 1.0f) f6 = 1.0f;
    e->limbSwingAmount += (f6 - e->limbSwingAmount) * 0.4f;
    e->limbSwing += e->limbSwingAmount;
}

static int item_filter(Entity *o, void *ctx) { (void)ctx; return o->kind == ENT_ITEM && !o->isDead && !stack_empty(&o->item) && o->pickupDelay <= 0; }

void living_on_living_update_base(Entity *e) {
    Living *lv = e->lv;
    const EntityVT *vt = entity_vt(e);
    if (e->jumpTicks > 0) e->jumpTicks--;
    int server = !(lv->is_mob && lv->no_ai);
    if (!server) { e->motionX *= 0.98; e->motionY *= 0.98; e->motionZ *= 0.98; }
    if (fabs(e->motionX) < 0.003) e->motionX = 0.0;
    if (fabs(e->motionY) < 0.003) e->motionY = 0.0;
    if (fabs(e->motionZ) < 0.003) e->motionZ = 0.0;
    int blocked = vt->is_movement_blocked ? vt->is_movement_blocked(e) : e->health <= 0.0f;
    if (blocked) {
        e->isJumping = 0;
        e->moveStrafing = 0.0f;
        e->moveForward = 0.0f;
        e->randomYawVelocity = 0.0f;
    } else if (server && lv->is_mob) {
        living_update_entity_action_state(e);
        if (e->isDead) return;
    }
    if (e->isJumping) {
        if (e->inWater) { if (vt->handle_jump_water) vt->handle_jump_water(e); else e->motionY += (double)0.04f; }
        else if (entity_is_in_lava(e)) {
            /* audit: EntityMagmaCube.handleJumpLava sets motionY = 0.22f + size * 0.05f */
            if (e->type && entity_is_type(e, "magma_cube")) {
                e->motionY = (double)(0.22f + (float)entity_get_int(e, "slime.size", 1) * 0.05f);
                e->isAirBorne = 1;
            } else e->motionY += (double)0.04f;
        }
        else if (e->onGround && e->jumpTicks == 0) { vt->jump(e); e->jumpTicks = 10; }
    } else {
        e->jumpTicks = 0;
    }
    e->moveStrafing *= 0.98f;
    e->moveForward *= 0.98f;
    e->randomYawVelocity *= 0.9f;
    living_update_elytra(e);
    Entity *ctrl = entity_controlling_passenger(e);
    if (server || (ctrl && ctrl->kind == ENT_PLAYER)) vt->travel(e, e->moveStrafing, e->moveVertical, e->moveForward);
    else {
        /* EntityLivingBase.travel gates only the movement on isServerWorld() || canPassengerSteer(); the limb swing
         * tail always runs, so NoAI mobs that are pushed still animate their legs */
        e->prevLimbSwingAmount = e->limbSwingAmount;
        double dx = e->posX - e->prevPosX, dz = e->posZ - e->prevPosZ;
        float f6 = (float)sqrt(dx * dx + dz * dz) * 4.0f;
        if (f6 > 1.0f) f6 = 1.0f;
        e->limbSwingAmount += (f6 - e->limbSwingAmount) * 0.4f;
        e->limbSwing += e->limbSwingAmount;
    }
    if (e->isDead) return;
    collide_with_nearby(e);
}

void living_on_living_update(Entity *e) {
    Living *lv = e->lv;
    const EntityVT *vt = entity_vt(e);
    /* EntityMob.onLivingUpdate (audit: not for slimes / magma cubes, which are EntityLiving) */
    if (is_type_flag(e, ETF_MONSTER) && e->type->kind == ENT_OTHER && lv->is_mob && !is_type_flag(e, ETF_FLYING) &&
        !entity_is_type(e, "slime") && !entity_is_type(e, "magma_cube")) {
        vt->swing_progress(e);
        if (entity_brightness(e) > 0.5f) lv->idle_time += 2;
    }
    living_on_living_update_base(e);
    if (e->isDead) return;
    if (lv->is_mob && lv->can_pick_up_loot && !lv->dead && gamerule_bool(e->world, "mobGriefing", 1)) {
        Entity *items_local[32], **items;
        int n;
        items = living_query_all(e->world, e, aabb_grow(e->bb, 1.0, 0.0, 1.0), item_filter, NULL, items_local, 32, &n);
        /* updateEquipmentIfNeeded for each live item in reach; the EntityLiving version reports the pickup itself
         * (onItemPickup), EntityVillager's does not (audit: every pickup showed the particle, none the sound) */
        for (int i = 0; i < n; i++) if (!items[i]->isDead) vt->update_equipment_from_item(e, items[i]);
        if (items != items_local) free(items);
    }
    if (is_type_flag(e, ETF_AGEABLE)) {
        int n = lv->growing_age;
        if (n < 0) {
            ageable_set_growing_age(e, ++n);
            if (n == 0 && vt->on_growing_adult) vt->on_growing_adult(e);
        } else if (n > 0) {
            ageable_set_growing_age(e, --n);
        }
        /* the forcedAgeTimer sparkles are the else branch's: only a client's copy runs them (ageable_client_update) */
    }
    if (is_type_flag(e, ETF_ANIMAL)) {
        if (lv->growing_age != 0) lv->in_love = 0;
        if (lv->in_love > 0) {
            lv->in_love--;
            if (lv->in_love % 10 == 0) {
                double a = jr_next_gaussian(&e->rand) * 0.02, b = jr_next_gaussian(&e->rand) * 0.02, c = jr_next_gaussian(&e->rand) * 0.02;
                float rv0 = jr_next_float(&e->rand);
                float rv1 = jr_next_float(&e->rand);
                float rv2 = jr_next_float(&e->rand);
                world_spawn_particle(e->world, PT_HEART, e->posX + (double)(rv0 * e->width * 2.0f) - (double)e->width,
                                     e->posY + 0.5 + (double)(rv1 * e->height),
                                     e->posZ + (double)(rv2 * e->width * 2.0f) - (double)e->width, a, b, c, 0);
            }
        }
    }
}

/* EntityLiving.onUpdate (+ EntityLivingBase.onUpdate, EntityMob peaceful removal) */
/* audit: EntityPlayerSP.onLivingUpdate starts an ElytraSound when the local player starts elytra flying; the sound
 * (repeat, PLAYERS) is silent for 20 ticks, fades in over the next 20, volume clamp((|v|/2)^2) (0 below |v| 0.01),
 * pitch 1 + (volume - 0.8) above 0.8, and ends once the player has stopped flying after its first 20 ticks.
 * Called once per tick from entity_travel for the local player (player.c does not use living_tick). */
void living_elytra_sound_tick(Entity *e) {
    Living *lv = e->lv;
    /* EntityPlayerSP.notifyDataManagerChange(FLAGS): elytra flying now and not when onLivingUpdate last looked
     * (wasFallFlying) plays a new ElytraSound, whose own update() (mobs_misc.c) does the rest. One still fading out
     * is not stopped: landing and taking off again within a second leaves both playing, as in vanilla. */
    if (lv->fall_flying && !lv->was_fall_flying) moving_sound_elytra(e);
    lv->was_fall_flying = lv->fall_flying;
}

/* EntityLivingBase.onUpdate after onLivingUpdate: the body turned toward the way the entity moved this tick (the
 * opposite way when it walks backwards), or to the look while an arm swings - updateDistance, which keeps it within 75
 * degrees of rotationYaw, or an EntityLiving's EntityBodyHelper - then onGroundSpeedFactor, the previous rotations
 * brought to within 180 degrees of the new ones and movedDistance. The local player's tick (player.c) runs it too:
 * without it the player's body never turned in the third-person views. */
void living_update_body(Entity *e) {
    Living *lv = entity_living(e);
    double dx = e->posX - e->prevPosX, dz = e->posZ - e->prevPosZ;
    float f = (float)(dx * dx + dz * dz);
    float f2 = e->renderYawOffset, f3 = 0.0f, f4 = 0.0f;
    lv->prev_on_ground_speed_factor = lv->on_ground_speed_factor;
    if (f > 0.0025000002f) {
        f4 = 1.0f;
        f3 = (float)sqrt(f) * 3.0f;
        float f5 = (float)mh_atan2(dz, dx) * 57.295776f - 90.0f;
        float f6 = absf(wrapf(e->rotationYaw) - f5);
        f2 = 95.0f < f6 && f6 < 265.0f ? f5 - 180.0f : f5;
    }
    if (e->swingProgress > 0.0f) f2 = e->rotationYaw;
    if (!e->onGround) f4 = 0.0f;
    lv->on_ground_speed_factor += (f4 - lv->on_ground_speed_factor) * 0.3f;
    if (lv->is_mob) entity_vt(e)->body_helper(e);
    else f3 = update_distance_base(e, f2, f3);
    while (e->rotationYaw - e->prevRotationYaw < -180.0f) e->prevRotationYaw -= 360.0f;
    while (e->rotationYaw - e->prevRotationYaw >= 180.0f) e->prevRotationYaw += 360.0f;
    while (e->renderYawOffset - e->prevRenderYawOffset < -180.0f) e->prevRenderYawOffset -= 360.0f;
    while (e->renderYawOffset - e->prevRenderYawOffset >= 180.0f) e->prevRenderYawOffset += 360.0f;
    while (e->rotationPitch - e->prevRotationPitch < -180.0f) e->prevRotationPitch -= 360.0f;
    while (e->rotationPitch - e->prevRotationPitch >= 180.0f) e->prevRotationPitch += 360.0f;
    while (e->rotationYawHead - e->prevRotationYawHead < -180.0f) e->prevRotationYawHead -= 360.0f;
    while (e->rotationYawHead - e->prevRotationYawHead >= 180.0f) e->prevRotationYawHead += 360.0f;
    lv->moved_distance += f3;
}

void living_tick(Entity *e) {
    Living *lv = e->lv;
    const EntityVT *vt = entity_vt(e);
    /* EntityLivingBase.onUpdate's first line: ForgeHooks.onLivingUpdate, which skips the rest when cancelled */
    if (!mods_event_living_update(e)) return;
    /* Entity.onUpdate -> EntityLiving.onEntityUpdate */
    living_base_update(e);
    if (e->isDead) return;
    if (lv->is_mob && entity_is_alive(e) && jr_next_int_n(&e->rand, 1000) < lv->living_sound_time++) {
        lv->living_sound_time = -vt->talk_interval(e);
        living_play_living_sound(e);
    }
    living_update_active_hand(e);
    combat_tracker_tick(e);
    living_equipment_change_check(e);
    if (lv->arrow_count > 0) {
        if (lv->arrow_hit_timer <= 0) lv->arrow_hit_timer = 20 * (30 - lv->arrow_count);
        if (--lv->arrow_hit_timer <= 0) lv->arrow_count--;
    }
    vt->living_update(e);
    if (e->isDead) return;
    living_update_body(e);
    lv->ticks_elytra_flying = lv->fall_flying ? lv->ticks_elytra_flying + 1 : 0;
    if (lv->is_mob) leash_update_state(e);
    if (lv->is_mob && e->ticksExisted % 5 == 0) {
        Entity *ctrl = entity_controlling_passenger(e);
        int bl = !(ctrl && ctrl->lv && ctrl->lv->is_mob);
        int bl2 = !(e->riding && entity_is_type(e->riding, "boat"));
        ai_set_control_flag(e, 1, bl);
        ai_set_control_flag(e, 4, bl && bl2);
        ai_set_control_flag(e, 2, bl);
    }
    if (is_type_flag(e, ETF_MONSTER) && e->world->info.difficulty == 0 && !entity_is_type(e, "ender_dragon") && !is_type_flag(e, ETF_GOLEM)) entity_set_dead(e);
    e->eyeHeight = entity_get_eye_height(e);
}

/* ------------------------------------------------------------------ damage */
static float apply_armor(Entity *e, const DamageSource *s, float f) {
    /* Forge's EntityPlayer.damageEntity: ISpecialArmor.ArmorProperties.applyArmor in place of this, which for armour
     * with no ISpecialArmor piece comes to what vanilla's does; so it is asked only when a mod's piece is one (its
     * getProperties, absorption and damageArmor are its own), and is asked for unblockable damage too */
    if (e->kind == ENT_PLAYER && e->player && g_item_mod_hooks && g_item_mod_hooks->apply_armor) {
        int special = 0, fl;
        for (int i = 0; i < INV_ARMOR && !special; i++)
            if (!stack_empty(&e->player->armor[i]) && stack_mod_equip_slot(&e->player->armor[i], &fl) >= 0 && (fl & 2)) special = 1;
        float out;
        if (special && g_item_mod_hooks->apply_armor(e, s->name ? s->name : "generic", s->immediate, s->source, s->flags, f, &out))
            return out;
    }
    if (s->flags & DS_UNBLOCKABLE) return f;
    /* damageArmor */
    if (e->kind == ENT_PLAYER && e->player) {
        float d = f / 4.0f;
        if (d < 1.0f) d = 1.0f;
        for (int i = 0; i < INV_ARMOR; i++) {
            ItemStack *st = &e->player->armor[i];
            const Item *it = stack_empty(st) ? NULL : item_by_id(st->id);
            int fl;
            if (it && (it->kind == ITEM_ARMOR || (it->mod_handle > 0 && stack_mod_equip_slot(st, &fl) >= 0 && (fl & 1)))) {
                stack_damage_item(st, (int)d, e);
                if (st->count <= 0) { stack_free(st); memset(st, 0, sizeof *st); }
            }
        }
    } else if (entity_is_type(e, "horse") && e->lv) {
        /* horses take no armor durability loss */
    }
    return combat_damage_after_absorb(f, (float)living_total_armor(e), (float)entity_attribute(e, ATTR_ARMOR_TOUGHNESS));
}

static float apply_potion_calcs(Entity *e, const DamageSource *s, float f) {
    if (s->flags & DS_ABSOLUTE) return f;
    int res = entity_potion_amplifier(e, EFF_RESISTANCE);
    if (res >= 0 && s->type != DMG_OUT_OF_WORLD) {
        int n = (res + 1) * 5;
        f = f * (float)(25 - n) / 25.0f;
    }
    if (f <= 0.0f) return 0.0f;
    int m = ench_protection_modifier(e, s);
    if (m > 0) f = combat_damage_after_magic_absorb(f, (float)m);
    return f;
}

static void damage_entity(Entity *e, const DamageSource *s, float f) {
    Living *lv = entity_living(e);
    if (entity_invulnerable_to(e, s)) return;
    /* ForgeHooks.onLivingHurt: a mod may change the amount or cancel it; nothing else happens without one */
    if (mods_active() && (!mods_event_entity_hurt_by(e, s->name ? s->name : "generic", s->source, s->immediate, &f) || f <= 0.0f)) return;
    f = apply_armor(e, s, f);
    f = apply_potion_calcs(e, s, f);
    /* audit: EntityWitch.applyPotionDamageCalculations override (own potions 0, magic x0.15) - after armor/resistance,
     * so hurt-resistance (lastDamage) still sees the full amount */
    if (e->type && entity_is_type(e, "witch")) {
        if (s->source == e) f = 0.0f;
        if (s->flags & DS_MAGIC) f = (float)((double)f * 0.15);
    }
    float f2 = f;
    f = f - lv->absorption_amount;
    if (f < 0.0f) f = 0.0f;
    lv->absorption_amount -= (f2 - f);
    if (lv->absorption_amount < 0.0f) lv->absorption_amount = 0.0f;
    /* ForgeHooks.onLivingDamage: LivingDamageEvent, the amount after everything, which a listener may change or
     * cancel (to 0) */
    if (!e->world->is_remote && !mods_event_living_damage(e, s->name ? s->name : "generic", s->source, &f)) f = 0.0f;
    if (f == 0.0f) return;
    if (e->kind == ENT_PLAYER && e->player) player_add_exhaustion(e->player, s->hunger);
    float f3 = e->health;
    living_set_health(e, f3 - f);
    combat_track_damage(e, s, f3, f);   /* after setHealth, with the health before it */
    /* EntityPlayer.damageEntity: addStat(DAMAGE_TAKEN, Math.round(damageAmount * 10)) when damageAmount < 3.4028235E37 */
    if (e->kind == ENT_PLAYER && e->player) stat_add_damage(e->player, "stat.damageTaken", f);
    lv->absorption_amount -= f;
    if (lv->absorption_amount < 0.0f) lv->absorption_amount = 0.0f;
}

static int totem_protection(Entity *e, const DamageSource *s) {
    if (s->flags & DS_CREATIVE) return 0;
    for (int hand = 0; hand < 2; hand++) {
        ItemStack *st = living_slot(e, hand ? EQ_OFFHAND : EQ_MAINHAND);
        if (stack_empty(st) || st->id != 449) continue;
        adv_on_totem(e, st);   /* advancements + stats: used_totem */
        st->count--;
        if (st->count <= 0) { stack_free(st); memset(st, 0, sizeof *st); }
        living_set_health(e, 1.0f);
        entity_clear_potions(e);
        entity_add_potion(e, EFF_REGENERATION, 900, 1, 0, 1);
        entity_add_potion(e, EFF_ABSORPTION, 100, 1, 0, 1);
        world_set_entity_state(e, 35);
        return 1;
    }
    return 0;
}

/* the seven particles of EntityTameable.playTameEffect (HEART or SMOKE_NORMAL) and EntityAnimal.handleStatusUpdate(18)
 * (HEART): gaussian speeds of 0.02, anywhere in the box from half way up, from the entity's own Random */
static void explosion_poof(Entity *e);   /* below, living_spawn_explosion_particles */
static void living_seven_particles(Entity *e, int pt) {
    for (int i = 0; i < 7; i++) {
        double a = jr_next_gaussian(&e->rand) * 0.02, b = jr_next_gaussian(&e->rand) * 0.02, c = jr_next_gaussian(&e->rand) * 0.02;
        float rv0 = jr_next_float(&e->rand);
        float rv1 = jr_next_float(&e->rand);
        float rv2 = jr_next_float(&e->rand);
        world_spawn_particle(e->world, pt, e->posX + (double)(rv0 * e->width * 2.0f) - (double)e->width,
                             e->posY + 0.5 + (double)(rv1 * e->height),
                             e->posZ + (double)(rv2 * e->width * 2.0f) - (double)e->width, a, b, c, 0);
    }
}

void world_set_entity_state(Entity *e, int state) {
    World *w = e->world;
    /* WorldServer.setEntityState: a world the server owns only sends SPacketEntityStatus to the players tracking the
     * entity (and the entity itself); handleStatusUpdate, below, is what each client then runs. A world nobody serves
     * (a test's own) runs the handler in place. */
    if (w && !w->is_remote && g_entity_status_hook) { g_entity_status_hook(e, state); return; }
    switch (state) {
    case 16:   /* EntityZombieVillager.handleStatusUpdate: the cure sound at pos + 0.5, from the entity's own Random */
        if (e->type && entity_is_type(e, "zombie_villager")) {
            float vol = 1.0f + jr_next_float(&e->rand);
            float pitch = jr_next_float(&e->rand) * 0.7f + 0.3f;
            if (!e->silent)
                world_play_sound(w, NULL, e->posX + 0.5, e->posY + 0.5, e->posZ + 0.5, "entity.zombie_villager.cure",
                                 living_sound_category(e), vol, pitch);
        }
        break;
    case 21:   /* audit: NetHandlerPlayClient.handleEntityStatus(21) -> GuardianSound (mobs_hostile2.c) */
        if (entity_is_type(e, "guardian") || entity_is_type(e, "elder_guardian")) {
            moving_sound_guardian(e);
        }
        break;
    case 17:   /* audit: EntityFireworkRocket.handleStatusUpdate -> World.makeFireworks (mobs_misc.c) */
        if (entity_is_type(e, "fireworks_rocket")) {
            void firework_status_explode(Entity *e);
            firework_status_explode(e);
        }
        break;
    case 35: /* totem */
        /* NetHandlerPlayClient.handleEntityStatus 35: a 30-tick TOTEM emitter, the sound, and for the local player
         * EntityRenderer.displayItemActivation(totem) (rendering: particles.c / render_world.c) */
        {
            particles_emit_at_entity(w, e, PT_TOTEM, 30);
            world_play_sound(w, NULL, e->posX, e->posY, e->posZ, "item.totem.use", living_sound_category(e), 1.0f, 1.0f);
            rw_totem_activation(e);
        }
        break;
    case 18: case 7: case 6: case 12: case 13: case 14: {
        int pt = state == 6 ? PT_SMOKE_NORMAL : state == 12 ? PT_HEART : state == 13 ? PT_VILLAGER_ANGRY : state == 14 ? PT_VILLAGER_HAPPY : PT_HEART;
        /* audit: EntityVillager.handleStatusUpdate: 12/13/14 -> spawnParticles (5 particles, posY + 1.0); 18 (sent by
         * getIsWillingToMate) is not handled by EntityVillager / EntityAgeable, so it shows nothing */
        int villager = e->type && entity_is_type(e, "villager");
        if (villager && (state == 12 || state == 13 || state == 14)) {
            for (int i = 0; i < 5; i++) {
                double a = jr_next_gaussian(&e->rand) * 0.02, b = jr_next_gaussian(&e->rand) * 0.02, c = jr_next_gaussian(&e->rand) * 0.02;
                float rv0 = jr_next_float(&e->rand);
                float rv1 = jr_next_float(&e->rand);
                float rv2 = jr_next_float(&e->rand);
                world_spawn_particle(w, pt, e->posX + (double)(rv0 * e->width * 2.0f) - (double)e->width,
                                     e->posY + 1.0 + (double)(rv1 * e->height),
                                     e->posZ + (double)(rv2 * e->width * 2.0f) - (double)e->width, a, b, c, 0);
            }
            break;
        }
        if (villager) break;
        living_seven_particles(e, pt);   /* EntityTameable.playTameEffect / EntityAnimal's 18 */
        break;
    }
    case 20: explosion_poof(e); break;   /* EntityLiving.handleStatusUpdate -> spawnExplosionParticle */
    case 32:   /* EntityArmorStand.handleStatusUpdate: the punch sound at 0.3 (the client also copies punchCooldown) */
        if (e->type && entity_is_type(e, "armor_stand")) {
            void armor_stand_handle_status(Entity *e, int state);
            world_play_sound(w, NULL, e->posX, e->posY, e->posZ, "entity.armorstand.hit", living_sound_category(e), 0.3f, 1.0f);
            armor_stand_handle_status(e, state);   /* the hit wobble (punchCooldown) */
        }
        break;
    /* the client-side animation states (each handler only acts on a client's copy, World.isRemote) */
    case 1: {   /* EntityRabbit.handleStatusUpdate: a hop (mobs_passive.c); EntityMinecartMobSpawner's delay reset */
        void rabbit_handle_status(Entity *e, int state);
        void minecart_handle_status(Entity *e, int state);
        rabbit_handle_status(e, state);
        if (e->kind == ENT_VEHICLE) minecart_handle_status(e, state);
        minecart_handle_status(e, state);
        break;
    }
    case 3: {   /* EntitySnowball / EntityEgg.handleStatusUpdate: the impact (projectiles.c; living deaths go elsewhere) */
        void throwable_handle_status(Entity *e, int state);
        throwable_handle_status(e, state);
        break;
    }
    case 0: {   /* EntityTippedArrow.handleStatusUpdate: the expired effects' last twenty particles (projectiles.c) */
        void arrow_handle_status(Entity *e, int state);
        arrow_handle_status(e, state);
        break;
    }
    case 31: {  /* EntityFishHook.handleStatusUpdate: the hooked user is pulled in (projectiles.c) */
        void fishing_hook_handle_status(Entity *e, int state);
        fishing_hook_handle_status(e, state);
        break;
    }
    case 8: {   /* EntityWolf.handleStatusUpdate: the shake after a swim (mobs_passive.c) */
        void wolf_handle_status(Entity *e, int state);
        wolf_handle_status(e, state);
        break;
    }
    case 10: {  /* EntitySheep: the grass eating head (mobs_passive.c); EntityMinecartTNT: ignite (mobs_misc.c) */
        void sheep_handle_status(Entity *e, int state);
        void minecart_handle_status(Entity *e, int state);
        sheep_handle_status(e, state);
        minecart_handle_status(e, state);
        break;
    }
    case 19: {  /* EntitySquid.handleStatusUpdate: squidRotation back to 0 (mobs_passive2.c) */
        void squid_handle_status(Entity *e, int state);
        squid_handle_status(e, state);
        break;
    }
    case 4: case 11: case 34:   /* audit: EntityIronGolem.handleStatusUpdate: attack swing (the client playSound is silent) / rose */
        if (e->type && entity_is_type(e, "villager_golem") && entity_vt(e)->set_int)
            entity_vt(e)->set_int(e, state == 4 ? "iron_golem.attack_timer" : "iron_golem.holding_rose", state == 4 ? 10 : state == 11 ? 400 : 0);
        break;
    case 15: /* audit: EntityWitch.handleStatusUpdate - the bound nextInt(35) + 10 is re-rolled every iteration */
        if (e->type && entity_is_type(e, "witch"))
            for (int i = 0; i < jr_next_int_n(&e->rand, 35) + 10; i++) {
                double rv0 = jr_next_gaussian(&e->rand);
                double rv1 = jr_next_gaussian(&e->rand);
                double rv2 = jr_next_gaussian(&e->rand);
                world_spawn_particle(w, PT_SPELL_WITCH, e->posX + rv0 * (double)0.13f,
                                     e->bb.maxY + 0.5 + rv1 * (double)0.13f,
                                     e->posZ + rv2 * (double)0.13f, 0.0, 0.0, 0.0, 0);
            }
        break;
    default: break;
    }
}

/* EntityLiving.spawnExplosionParticle: on a client's world twenty EXPLOSION_NORMAL puffs from the entity's Random;
 * on a server's only setEntityState(20), whose handleStatusUpdate brings each client back here - nothing drawn from
 * the server copy's Random (a spawner's mob, a silverfish leaving its block or hiding in one) */
void living_spawn_explosion_particles(Entity *e) {
    if (!e || !e->world) return;
    if (e->world->is_remote) explosion_poof(e);
    else world_set_entity_state(e, 20);
}

static void explosion_poof(Entity *e) {
    for (int i = 0; i < 20; i++) {
        double a = jr_next_gaussian(&e->rand) * 0.02, b = jr_next_gaussian(&e->rand) * 0.02, c = jr_next_gaussian(&e->rand) * 0.02;
        float rv0 = jr_next_float(&e->rand);
        float rv1 = jr_next_float(&e->rand);
        float rv2 = jr_next_float(&e->rand);
        world_spawn_particle(e->world, PT_EXPLOSION_NORMAL, e->posX + (double)(rv0 * e->width * 2.0f) - (double)e->width - a * 10.0,
                             e->posY + (double)(rv1 * e->height) - b * 10.0,
                             e->posZ + (double)(rv2 * e->width * 2.0f) - (double)e->width - c * 10.0, a, b, c, 0);
    }
}

int entity_attack_from(Entity *e, const DamageSource *s, float amount) {
    /* the entity whose mod's attackEntityFrom is running: its super.attackEntityFrom comes back here, to vanilla's */
    static SC_THREAD_LOCAL Entity *in_mod;
    if (!e) return 0;
    if (e->type && (e->type->flags & ETF_SCRIPTED) && g_mods_entity_attack_from_hook && e != in_mod) {
        Entity *outer = in_mod;
        int r = 0, handled;
        in_mod = e;
        handled = g_mods_entity_attack_from_hook(e, s, amount, &r);
        in_mod = outer;
        if (handled) return r;
    }
    if (e->kind == ENT_PLAYER) return living_attack_from(e, s, amount);
    if (!e->type) return 0;
    return entity_vt(e)->attack_from(e, s, amount);
}

int living_attack_from(Entity *e, const DamageSource *s, float f) {
    Living *lv = entity_living(e);
    const EntityVT *vt = entity_vt(e);
    Player *p = entity_player(e);
    float adv_amount = f;   /* advancements: DamagePredicate dealt */
    /* EntityPlayerMP.attackEntityFrom's first test, isEntityInvulnerable: Entity's, or isInvulnerableDimensionChange -
     * from changeDimension until the client confirms where it arrived, and through the End exit's credits until the
     * respawn. Nothing hurts the player then, /kill included, and EntityPlayer's Forge hook below never runs. */
    if (p && e->world && !e->world->is_remote && server_player_changing_dimension(e)) return 0;
    /* then respawnInvulnerabilityTicks: the first 60 ticks after a login or a respawn */
    if (p && e->world && !e->world->is_remote && server_player_respawn_invulnerable(e, s->type)) return 0;
    /* ForgeHooks.onLivingAttack / onPlayerAttack, the first thing attackEntityFrom does on the server: a mod may
     * refuse the hit outright (Twilight Forest's fortification shields each take one) */
    if (e->world && !e->world->is_remote && mods_active() &&
        !mods_event_entity_attacked_by(e, s->name ? s->name : "generic", s->source, s->immediate, f)) return 0;
    if (entity_invulnerable_to(e, s)) return 0;
    if (vt->is_invulnerable_to && vt->is_invulnerable_to(e, s)) return 0;
    if (e->type && (e->type->flags & ETF_ANIMAL)) lv->in_love = 0;   /* EntityAnimal.attackEntityFrom */
    /* EntityPlayerMP.attackEntityFrom: a player source that may not attack this player (team friendlyFire off) does
     * nothing (commands agent: scoreboard teams) */
    if (p && s->source && s->source->kind == ENT_PLAYER && !sb_can_attack_player(s->source, e)) return 0;
    /* EntityLivingBase.attackEntityFrom: "else if (this.world.isRemote) return false" - a client's copy of an entity
     * is never damaged; what the client shows of a hit (the flash, the local player's hurt sound) comes from the
     * server's SPacketEntityStatus below, and the health from SPacketUpdateHealth / the metadata */
    if (e->world && e->world->is_remote) return 0;
    if (p) {
        if (p->disable_damage && !(s->flags & DS_CREATIVE)) return 0;
        if (p->dead) return 0;
    }
    lv->idle_time = 0;
    if (e->health <= 0.0f) return 0;
    if (p && p->sleeping && !e->world->is_remote) player_wake_up(p);   /* EntityPlayer.attackEntityFrom: woken first */
    if (p) player_spawn_shoulder_entities(e);
    if (p) {
        if (s->flags & DS_DIFFICULTY_SCALED) {
            int d = e->world->info.difficulty;
            if (d == 0) f = 0.0f;
            if (d == 1) f = f / 2.0f + 1.0f < f ? f / 2.0f + 1.0f : f;
            if (d == 3) f = f * 3.0f / 2.0f;
        }
        if (f == 0.0f) return 0;
    }
    if (ds_is_fire(s) && entity_potion_amplifier(e, EFF_FIRE_RESISTANCE) >= 0) return 0;
    if ((s->type == DMG_ANVIL || s->type == DMG_FALLING_BLOCK) && !stack_empty(living_slot(e, EQ_HEAD))) {
        ItemStack *head = living_slot(e, EQ_HEAD);
        stack_damage_item(head, (int)(f * 4.0f + jr_next_float(&e->rand) * f * 2.0f), e);
        if (head->count <= 0) { stack_free(head); memset(head, 0, sizeof *head); }
        f *= 0.75f;
    }
    int blocked = 0;
    /* shield blocking: players holding an active shield facing the source */
    if (f > 0.0f && !(s->flags & DS_UNBLOCKABLE) && p && p->item_in_use_count > 0) {
        /* isActiveItemStackBlocking: the ACTIVE hand holds a shield raised for at least 5 ticks
         * (getMaxItemUseDuration - activeItemStackUseCount >= 5) */
        extern int player_active_hand(Player *p);
        int hand = player_active_hand(p);
        ItemStack *active = hand < 0 ? NULL : hand ? &p->offhand : &p->main[p->current_item];
        int shield = active && !stack_empty(active) && active->id == 442 && item_use_duration(active) - p->item_in_use_count >= 5;
        Entity *src = s->immediate ? s->immediate : s->source;
        if (shield && src) {
            /* [player agent] canBlockDamageSource: (own position - getDamageLocation()).normalize() with y then dropped,
             * dotted with the 3D look vector, must be negative (a source straight above still has its x / z) */
            Vec3d look = entity_look(e, 1.0f);
            double vx = e->posX - src->posX, vy = e->posY - src->posY, vz = e->posZ - src->posZ;
            double vl = sqrt(vx * vx + vy * vy + vz * vz);
            if (vl < 1.0E-4) vx = vz = 0.0; else { vx /= vl; vz /= vl; }
            if (vx * look.x + vz * look.z < 0.0) {
                /* EntityPlayer.damageShield */
                if (f >= 3.0f) {
                    stack_damage_item(active, 1 + floor_i(f), e);
                    if (active->count <= 0) {
                        stack_free(active);
                        memset(active, 0, sizeof *active);
                        p->item_in_use_count = 0;
                        entity_play_sound(e, "item.shield.break", 0.8f, 0.8f + jr_next_float(&e->world->rand) * 0.4f);
                    }
                }
                f = 0.0f;
                blocked = 1;
                if (!(s->flags & DS_PROJECTILE) && src && src->lv) {
                    /* blockUsingShield; EntityPlayer's override disables the shield when the attacker holds an axe */
                    living_knock_back(src, e, 0.5f, e->posX - src->posX, e->posZ - src->posZ);
                    const ItemStack *w = living_slot(src, EQ_MAINHAND);
                    const Item *wi = stack_empty(w) ? NULL : item_by_id(w->id);
                    if (wi && wi->name && strstr(wi->name, "_axe")) player_disable_shield(e, 1);
                }
                /* the block sound is the blocker's own client's, on entity state 29 (a full hit only) */
            }
        }
    }
    e->limbSwingAmount = 1.5f;
    int full = 1;
    if ((float)e->hurtResistantTime > (float)lv->max_hurt_resistant_time / 2.0f) {
        if (f <= lv->last_damage) return 0;
        damage_entity(e, s, f - lv->last_damage);
        lv->last_damage = f;
        full = 0;
    } else {
        lv->last_damage = f;
        e->hurtResistantTime = lv->max_hurt_resistant_time;
        damage_entity(e, s, f);
        e->hurtTime = e->maxHurtTime = 10;
    }
    e->attackedAtYaw = 0.0f;
    Entity *src = s->source;
    if (src) {
        if (entity_is_living(src)) vt->set_revenge_target(e, src);
        if (src->kind == ENT_PLAYER) {
            e->recentlyHit = 100;
            lv->attacking_player = src;
        } else if (src->lv && src->lv->tamed && (entity_is_type(src, "wolf") || entity_is_type(src, "ocelot") ||
                                                  entity_is_type(src, "parrot"))) {   /* a tamed EntityTameable */
            e->recentlyHit = 100;
            lv->attacking_player = NULL;
        }
    }
    if (full) {
        /* world.setEntityState: 29 a shield took it, 33 thorns, 36 drowning, 37 fire, 2 anything else */
        entity_status_broadcast(e, blocked ? 29 : (s->flags & DS_THORNS) ? 33 : s->type == DMG_DROWN ? 36 : ds_is_fire(s) ? 37 : 2);
        if (s->type != DMG_DROWN && (!blocked || f > 0.0f)) {
            e->velocity_changed = jr_next_double(&e->rand) >= entity_attribute(e, ATTR_KNOCKBACK_RESISTANCE);
        }
        if (src) {
            double dx = src->posX - e->posX, dz = src->posZ - e->posZ;
            while (dx * dx + dz * dz < 1.0E-4) {   /* [player agent] Math.random, not the world's */
                double r0 = java_math_random(), r1 = java_math_random();   /* Java's left-to-right order */
                dx = (r0 - r1) * 0.01;
                r0 = java_math_random(); r1 = java_math_random();
                dz = (r0 - r1) * 0.01;
            }
            e->attackedAtYaw = (float)(mh_atan2(dz, dx) * 57.2957763671875 - (double)e->rotationYaw);
            if (p || vt->knock_back) {
                if (p) living_knock_back(e, src, 0.4f, dx, dz);
                else vt->knock_back(e, src, 0.4f, dx, dz);
            }
        } else {
            e->attackedAtYaw = (float)((int)(java_math_random() * 2.0) * 180);   /* Math.random */
        }
    }
    if (e->health <= 0.0f) {
        if (!totem_protection(e, s)) {
            /* EntityPlayerMP.onDeath: ForgeHooks.onLivingDeath first - a mod's handler may refuse the death (Twilight
             * Forest's charm of life, which heals the player first) */
            if (p && !e->world->is_remote && !mods_event_entity_death_by(e, s->name ? s->name : "generic", s->source, s->immediate)) {
                adv_on_damage(e, s, adv_amount, f, blocked);
                return !blocked || f > 0.0f;
            }
            if (p) {
                if (full) entity_play_sound(e, "entity.player.death", 1.0f, jr_float_diff(&e->rand) * 0.2f + 1.0f);
                p->dead = 1;
                e->health = 0.0f;
                entity_status_broadcast(e, 3);   /* EntityLivingBase.onDeath: world.setEntityState(this, 3) */
                combat_on_death(e);   /* EntityPlayerMP.onDeath: the death message is taken before the tracker resets */
                server_player_died(e);   /* ... and goes to the death screen and the chat (server_players.c) */
                adv_on_death(e, s);   /* advancements + stats: entity_killed_player, deaths */
                sb_on_death(e, combat_death_attacker(e));   /* scoreboard deathCount (commands agent) */
                if (s->source && s->source->type && entity_vt(s->source)->on_kill_entity) entity_vt(s->source)->on_kill_entity(s->source, e);
            } else {
                const char *ds = vt->death_sound ? vt->death_sound(e) : NULL;
                if (full && ds) entity_play_sound(e, ds, vt->sound_volume(e), living_sound_pitch(e));
                entity_status_broadcast(e, 3);
                combat_on_death(e);
                vt->on_death(e, s);
            }
        }
    } else if (full) {
        living_play_hurt_sound(e, s);
    }
    adv_on_damage(e, s, adv_amount, f, blocked);   /* advancements + stats: *_hurt_* triggers, damage stats */
    int r = !blocked || f > 0.0f;
    if (r) { lv->last_damage_type = s->type; lv->last_damage_stamp = e->world->info.total_time; }
    return r;
}

void living_knock_back(Entity *e, Entity *src, float strength, double dx, double dz) {
    /* ForgeHooks.onLivingKnockBack before anything: LivingKnockBackEvent may cancel it or change its numbers */
    if (!mods_event_living_knockback(e, src, &strength, &dx, &dz)) return;
    if (jr_next_double(&e->rand) < entity_attribute(e, ATTR_KNOCKBACK_RESISTANCE)) return;
    e->isAirBorne = 1;
    float f = (float)sqrt(dx * dx + dz * dz);
    e->motionX /= 2.0;
    e->motionZ /= 2.0;
    e->motionX -= dx / (double)f * (double)strength;
    e->motionZ -= dz / (double)f * (double)strength;
    if (e->onGround) {
        e->motionY /= 2.0;
        e->motionY += (double)strength;
        if (e->motionY > (double)0.4f) e->motionY = (double)0.4f;
    }
}

/* EntityMob.attackEntityAsMob */
int living_attack_entity_as_mob(Entity *e, Entity *target) {
    float f = (float)entity_attribute(e, ATTR_ATTACK_DAMAGE);
    int kb = 0;
    if (entity_is_living(target)) {
        const EntityVT *tvt = entity_vt(target);
        f += ench_modifier_for_creature(living_slot(e, EQ_MAINHAND), tvt->creature_attribute ? tvt->creature_attribute(target) : 0);
        kb += ench_max_level_held(e, 19);
    }
    DamageSource s = ds_mob(e);
    int ok = entity_attack_from(target, &s, f);
    if (ok) {
        if (kb > 0 && entity_is_living(target)) {
            const EntityVT *tvt = entity_vt(target);
            float yaw = e->rotationYaw * RAD;
            if (target->kind == ENT_PLAYER || !tvt->knock_back) living_knock_back(target, e, (float)kb * 0.5f, mh_sin(yaw), -mh_cos(yaw));
            else tvt->knock_back(target, e, (float)kb * 0.5f, mh_sin(yaw), -mh_cos(yaw));
            e->motionX *= 0.6;
            e->motionZ *= 0.6;
        }
        int fa = ench_max_level_held(e, 20);
        if (fa > 0) entity_set_fire(target, fa * 4);
        /* an axe hit that LANDED on a player using a shield (i.e. not blocked, e.g. from behind): 25% + 5% per
         * Efficiency level of the mob starts the 100-tick shield cooldown (entity state 30 plays item.shield.break).
         * The shield is not lowered here, only its reuse is blocked. */
        if (target->kind == ENT_PLAYER && target->player) {
            extern int player_active_hand(Player *p);
            Player *tp = target->player;
            int hand = player_active_hand(tp);
            const ItemStack *act = hand < 0 ? NULL : hand ? &tp->offhand : &tp->main[tp->current_item];
            const ItemStack *axe = living_slot(e, EQ_MAINHAND);
            const Item *ai = stack_empty(axe) ? NULL : item_by_id(axe->id);
            if (act && !stack_empty(act) && act->id == 442 && ai && ai->name && strstr(ai->name, "_axe")) {
                float f2 = 0.25f + (float)ench_max_level_held(e, 32) * 0.05f;
                if (jr_next_float(&e->rand) < f2) {
                    player_cooldown_set(target, 442, 100);
                    entity_status_broadcast(target, 30);   /* the clients' sound, from their own Random */
                }
            }
        }
        /* Entity.applyEnchantments: thorns on the victim, bane of arthropods from the attacker */
        if (entity_is_living(target)) combat_apply_thorns(target, e);
        combat_apply_arthropod(e, target);   /* over the mob's getEquipmentAndArmor */
    }
    living_set_last_attacked(e, target);
    return ok;
}

/* ------------------------------------------------------------------ death */
void living_on_death(Entity *e, const DamageSource *s) {
    Living *lv = entity_living(e);
    if (lv->dead) return;
    /* ForgeHooks.onLivingDeath: a mod may refuse the death (a totem of its own, say) */
    if (e->world && !e->world->is_remote && !mods_event_entity_death_by(e, s->name ? s->name : "generic", s->source, s->immediate)) return;
    Entity *src = s->source;
    if (src && src->type) {
        const EntityVT *svt = entity_vt(src);
        if (svt->on_kill_entity) svt->on_kill_entity(src, e);
    }
    lv->dead = 1;
    if (e->kind == ENT_PLAYER) return;
    adv_on_death(e, s);   /* advancements + stats: player_killed_entity, kills */
    sb_on_death(e, combat_death_attacker(e));   /* awardKillScore: scoreboard kill criteria (commands agent) */
    int looting = 0;
    if (src && src->kind == ENT_PLAYER) looting = ench_max_level_held(src, 21);
    /* ForgeHooks.getLootingLevel: LootingLevelEvent may change it */
    looting = mods_event_looting_level(e, src, s->name ? s->name : "generic", looting);
    const EntityVT *vt = entity_vt(e);
    int child = vt->is_child ? vt->is_child(e) : 0;
    int can_drop = is_type_flag(e, ETF_MONSTER) || !child;
    /* Forge's onDeath: the drops are captured and offered to LivingDropsEvent before they enter the world */
    int capture = mods_listened(MOD_EV_LIVING_DROPS) && !e->world->is_remote;
    if (capture) entity_drops_capture_begin(e);
    if (can_drop && gamerule_bool(e->world, "doMobLoot", 1)) {
        vt->drop_loot(e, e->recentlyHit > 0, looting, s);
    }
    if (capture) entity_drops_capture_end(e, s->name ? s->name : "generic", s->source, looting, e->recentlyHit > 0);
}

void living_on_death_update(Entity *e) {
    Living *lv = e->lv;
    const EntityVT *vt = entity_vt(e);
    e->deathTime++;
    if (e->deathTime == 20) {
        int child = vt->is_child ? vt->is_child(e) : 0;
        int can_drop = is_type_flag(e, ETF_MONSTER) || !child;
        if (e->recentlyHit > 0 && can_drop && gamerule_bool(e->world, "doMobLoot", 1)) {
            int n = vt->experience(e, lv->attacking_player);
            /* ForgeEventFactory.getExperienceDrop: LivingExperienceDropEvent may change it, or cancel it to none */
            if (!e->world->is_remote && !mods_event_living_xp_drop(e, lv->attacking_player, &n)) n = 0;
            while (n > 0) {
                int k = xp_orb_split(n);
                n -= k;
                entity_spawn_xp_orb(e->world, e->posX, e->posY, e->posZ, k);
            }
        }
        entity_set_dead(e);
        living_death_poof(e);
    }
}

/* EntityLivingBase.onDeathUpdate's twenty EXPLOSION_NORMAL puffs at deathTime 20, from the entity's own Random. Both
 * sides run it: the server's show nothing, the client's copy (entity_net.c, tick_living) draws them. */
void living_death_poof(Entity *e) {
    for (int i = 0; i < 20; i++) {
        double a = jr_next_gaussian(&e->rand) * 0.02, b = jr_next_gaussian(&e->rand) * 0.02, c = jr_next_gaussian(&e->rand) * 0.02;
        float rv0 = jr_next_float(&e->rand);
        float rv1 = jr_next_float(&e->rand);
        float rv2 = jr_next_float(&e->rand);
        world_spawn_particle(e->world, PT_EXPLOSION_NORMAL, e->posX + (double)(rv0 * e->width * 2.0f) - (double)e->width,
                             e->posY + (double)(rv1 * e->height),
                             e->posZ + (double)(rv2 * e->width * 2.0f) - (double)e->width, a, b, c, 0);
    }
}

void living_drop_loot(Entity *e, int recently_hit, int looting, const DamageSource *s) {
    Living *lv = e->lv;
    const EntityVT *vt = entity_vt(e);
    const char *table = lv->death_loot_table[0] ? lv->death_loot_table : NULL;
    /* a mod type that names its own table overrides getLootTable over its base's (a sheep's colours, a golem's) */
    if (!table && e->type->legacy_id >= MOD_ENTITY_ID_FIRST) table = e->type->loot_table;
    if (!table) table = vt->loot_table ? vt->loot_table(e) : e->type->loot_table;
    if (table) {
        JRandom seeded;
        JRandom *r = &e->rand;
        if (lv->death_loot_seed != 0) { jr_seed(&seeded, lv->death_loot_seed); r = &seeded; }
        LootCtx ctx = {e, s ? s->source : NULL, NULL, 0.0f, looting};
        if (recently_hit && lv->attacking_player) {
            ctx.killer_player = lv->attacking_player;
            ctx.luck = (float)entity_attribute(lv->attacking_player, ATTR_LUCK);
        }
        lv->death_loot_table[0] = 0;
        ItemStack out[64];
        int n = loot_generate(table, r, &ctx, out, 64);
        for (int i = 0; i < n; i++) entity_drop_item(e, out[i], 0.0f);
        vt->drop_equipment(e, recently_hit, looting);
    } else {
        if (vt->drop_few_items) vt->drop_few_items(e, recently_hit, looting);
        vt->drop_equipment(e, recently_hit, looting);
    }
}

void living_drop_equipment(Entity *e, int recently_hit, int looting) {
    Living *lv = e->lv;
    if (!lv->is_mob) return;
    static const int order[6] = {EQ_MAINHAND, EQ_OFFHAND, EQ_FEET, EQ_LEGS, EQ_CHEST, EQ_HEAD};
    for (int i = 0; i < 6; i++) {
        int slot = order[i];
        ItemStack *st = living_slot(e, slot);
        double d = slot < 2 ? lv->hand_drop[slot] : lv->armor_drop[slot - 2];
        int guaranteed = d > 1.0;
        if (stack_empty(st) || ench_level(st, 71) || (!recently_hit && !guaranteed) || !((double)(jr_next_float(&e->rand) - (float)looting * 0.01f) < d)) continue;
        ItemStack c = stack_copy(st);
        const Item *it = item_by_id(c.id);
        if (!guaranteed && it && it->max_damage > 0) {
            int md = it->max_damage - 3;
            if (md < 1) md = 1;
            c.damage = it->max_damage - jr_next_int_n(&e->rand, 1 + jr_next_int_n(&e->rand, md));
        }
        entity_drop_item(e, c, 0.0f);
    }
}

/* ------------------------------------------------------------------ ageable / animal / tameable */
void ageable_set_growing_age(Entity *e, int age) {
    Living *lv = entity_living(e);
    lv->growing_age = age;
    const EntityVT *vt = entity_vt(e);
    if (vt->set_scale_for_age) vt->set_scale_for_age(e, age < 0);
}

int ageable_growing_age(const Entity *e) { return e->lv ? e->lv->growing_age : 0; }

void ageable_age_up(Entity *e, int seconds, int forced) {
    Living *lv = entity_living(e);
    int old = lv->growing_age, n = old + seconds * 20;
    if (n > 0) {
        n = 0;
        if (old < 0) { const EntityVT *vt = entity_vt(e); if (vt->on_growing_adult) vt->on_growing_adult(e); }
    }
    int delta = n - old;
    ageable_set_growing_age(e, n);
    if (forced) {
        lv->forced_age += delta;
        if (lv->forced_age_timer == 0) lv->forced_age_timer = 40;
    }
    if (lv->growing_age == 0) ageable_set_growing_age(e, lv->forced_age);
}

void animal_set_in_love(Entity *e, Entity *player) {
    Living *lv = entity_living(e);
    lv->in_love = 600;
    if (player) {
        entity_living(player);
        lv->love_most = player->uuid_most; lv->love_least = player->uuid_least; lv->has_love_cause = 1;
    }
    world_set_entity_state(e, 18);
}

int animal_is_in_love(const Entity *e) { return e->lv && e->lv->in_love > 0; }

void animal_consume_item(Entity *player, ItemStack *s) {
    if (!entity_is_creative(player)) {
        s->count--;
        if (s->count <= 0) { stack_free(s); memset(s, 0, sizeof *s); }
    }
}

static const EntityType *spawn_egg_type(const ItemStack *s) {
    if (stack_empty(s) || s->id != 383 || !s->tag) return NULL;
    Nbt *et = nbt_get(s->tag, "EntityTag");
    const char *id = et ? nbt_string(et, "id", NULL) : NULL;
    return id ? entity_type_by_resource(id) : NULL;   /* ItemMonsterPlacer.getNamedIdFrom: a ResourceLocation */
}

int animal_process_interact(Entity *e, Entity *player, int hand) {
    Living *lv = e->lv;
    const EntityVT *vt = entity_vt(e);
    ItemStack *st = living_slot(player, hand ? EQ_OFFHAND : EQ_MAINHAND);
    if (!stack_empty(st)) {
        if (vt->is_breeding_item && vt->is_breeding_item(e, st)) {
            if (lv->growing_age == 0 && lv->in_love <= 0) {
                animal_consume_item(player, st);
                animal_set_in_love(e, player);
                return 1;
            }
            if (lv->growing_age < 0) {
                animal_consume_item(player, st);
                ageable_age_up(e, (int)((float)(-lv->growing_age / 20) * 0.1f), 1);
                return 1;
            }
        }
    }
    /* EntityAgeable: spawn egg of the same class makes a baby */
    const EntityType *t = spawn_egg_type(st);
    if (t && t == e->type && vt->create_child) {
        Entity *c = vt->create_child(e, e);
        if (c) {
            ageable_set_growing_age(c, -24000);
            entity_set_location_and_angles(c, e->posX, e->posY, e->posZ, 0.0f, 0.0f);
            world_add_entity(e->world, c);
            /* audit: itemStack.hasDisplayName() -> the baby takes the egg's custom name */
            Nbt *disp = st->tag ? nbt_get(st->tag, "display") : NULL;
            const char *name = disp ? nbt_string(disp, "Name", NULL) : NULL;
            if (name) { free(c->custom_name); c->custom_name = xstrdup(name); }
            if (!entity_is_creative(player)) { st->count--; if (st->count <= 0) { stack_free(st); memset(st, 0, sizeof *st); } }
        }
        return 1;
    }
    /* audit: EntityAgeable.processInteract returns true for any spawn egg, even of another class */
    if (!stack_empty(st) && st->id == 383) return 1;
    return 0;
}

Entity *tameable_owner(Entity *e) {
    Living *lv = e->lv;
    if (!lv || !lv->has_owner) return NULL;
    return world_player_by_uuid(e->world, lv->owner_most, lv->owner_least);
}

void tameable_set_tamed_by(Entity *e, Entity *player) {
    Living *lv = entity_living(e);
    lv->tamed = 1;
    entity_living(player);
    lv->owner_most = player->uuid_most;
    lv->owner_least = player->uuid_least;
    lv->has_owner = 1;
    const EntityVT *vt = entity_vt(e);
    if (vt->setup_tamed_ai) vt->setup_tamed_ai(e);
    adv_on_tamed(e, player);   /* advancements: tame_animal */
}

/* the server's playTameEffect(success) and world.setEntityState(this, 7 / 6), which every taming caller (EntityWolf,
 * EntityOcelot, EntityParrot.processInteract, behind !world.isRemote) makes together: the server's own seven
 * particles show nothing (ServerWorldEventHandler) but draw from the entity's Random as vanilla's do; each client
 * then runs playTameEffect on its copy (handleStatusUpdate) */
void tameable_play_tame_effect(Entity *e, int success) {
    living_seven_particles(e, success ? PT_HEART : PT_SMOKE_NORMAL);
    world_set_entity_state(e, success ? 7 : 6);
}

/* ------------------------------------------------------------------ living NBT */
static Nbt *stack_or_empty(const ItemStack *s) {
    if (stack_empty(s)) return nbt_new(TAG_COMPOUND, NULL);
    Nbt *n = stack_to_nbt(s, NULL);
    return n;
}

void living_write_nbt(Entity *e, Nbt *t) {
    Living *lv = entity_living(e);
    nbt_set_double(t, TAG_FLOAT, "Health", e->health);
    nbt_set_int(t, TAG_SHORT, "HurtTime", (int16_t)e->hurtTime);
    nbt_set_int(t, TAG_INT, "HurtByTimestamp", lv->revenge_timer);
    nbt_set_int(t, TAG_SHORT, "DeathTime", (int16_t)e->deathTime);
    nbt_set_double(t, TAG_FLOAT, "AbsorptionAmount", lv->absorption_amount);
    Nbt *attrs = nbt_list("Attributes", TAG_COMPOUND);
    for (int a = 0; a < ATTR_COUNT; a++) {
        const Attr *at = &lv->attr[a];
        if (!at->registered) continue;
        Nbt *c = nbt_new(TAG_COMPOUND, NULL);
        nbt_set_double(c, TAG_DOUBLE, "Base", at->base);
        int saved = 0;
        for (int i = 0; i < at->mod_count; i++) saved |= at->mods[i].saved;
        if (at->mod_count > 0) {
            Nbt *ml = nbt_list("Modifiers", TAG_COMPOUND);
            for (int i = 0; i < at->mod_count; i++) {
                const AttrMod *m = &at->mods[i];
                if (!m->saved) continue;
                Nbt *mc = nbt_new(TAG_COMPOUND, NULL);
                nbt_set_int(mc, TAG_INT, "Operation", m->op);
                nbt_set_uuid(mc, "UUID", m->uuid_most, m->uuid_least);
                nbt_set_double(mc, TAG_DOUBLE, "Amount", m->amount);
                nbt_set_string(mc, "Name", m->name);
                nbt_add(ml, mc);
            }
            nbt_add(c, ml);
        }
        (void)saved;
        nbt_set_string(c, "Name", attribute_name(a));
        nbt_add(attrs, c);
    }
    nbt_add(t, attrs);
    if (lv->effect_count > 0) {
        Nbt *el = nbt_list("ActiveEffects", TAG_COMPOUND);
        for (int i = 0; i < lv->effect_count; i++) {
            const Effect *ef = &lv->effects[i];
            Nbt *c = nbt_new(TAG_COMPOUND, NULL);
            nbt_set_int(c, TAG_BYTE, "Id", ef->potion);
            nbt_set_int(c, TAG_BYTE, "Amplifier", ef->amplifier);
            nbt_set_int(c, TAG_INT, "Duration", ef->duration);
            nbt_set_int(c, TAG_BYTE, "Ambient", ef->ambient);
            nbt_set_int(c, TAG_BYTE, "ShowParticles", ef->particles);
            nbt_add(el, c);
        }
        nbt_add(t, el);
    }
    nbt_set_int(t, TAG_BYTE, "FallFlying", lv->fall_flying);
    if (!lv->is_mob) return;
    nbt_set_int(t, TAG_BYTE, "CanPickUpLoot", lv->can_pick_up_loot);
    nbt_set_int(t, TAG_BYTE, "PersistenceRequired", lv->persistence_required);
    Nbt *armor = nbt_list("ArmorItems", TAG_COMPOUND);
    for (int i = 0; i < 4; i++) nbt_add(armor, stack_or_empty(&lv->armor[i]));
    nbt_add(t, armor);
    Nbt *hands = nbt_list("HandItems", TAG_COMPOUND);
    for (int i = 0; i < 2; i++) nbt_add(hands, stack_or_empty(&lv->hands[i]));
    nbt_add(t, hands);
    Nbt *ad = nbt_list("ArmorDropChances", TAG_FLOAT);
    for (int i = 0; i < 4; i++) { Nbt *f = nbt_new(TAG_FLOAT, NULL); f->v.d = lv->armor_drop[i]; nbt_add(ad, f); }
    nbt_add(t, ad);
    Nbt *hd = nbt_list("HandDropChances", TAG_FLOAT);
    for (int i = 0; i < 2; i++) { Nbt *f = nbt_new(TAG_FLOAT, NULL); f->v.d = lv->hand_drop[i]; nbt_add(hd, f); }
    nbt_add(t, hd);
    nbt_set_int(t, TAG_BYTE, "Leashed", lv->leashed);
    { Nbt *ln = leash_write_nbt(e); if (ln) nbt_add(t, ln); }
    nbt_set_int(t, TAG_BYTE, "LeftHanded", lv->left_handed);
    if (lv->death_loot_table[0]) {
        nbt_set_string(t, "DeathLootTable", lv->death_loot_table);
        if (lv->death_loot_seed) nbt_set_int(t, TAG_LONG, "DeathLootTableSeed", lv->death_loot_seed);
    }
    if (lv->no_ai) nbt_set_int(t, TAG_BYTE, "NoAI", 1);
    if (is_type_flag(e, ETF_AGEABLE)) {
        nbt_set_int(t, TAG_INT, "Age", lv->growing_age);
        nbt_set_int(t, TAG_INT, "ForcedAge", lv->forced_age);
    }
    if (is_type_flag(e, ETF_ANIMAL)) {
        nbt_set_int(t, TAG_INT, "InLove", lv->in_love);
        if (lv->has_love_cause) nbt_set_uuid(t, "LoveCause", lv->love_most, lv->love_least);
    }
    if (is_type_flag(e, ETF_TAMEABLE)) {
        char buf[40] = "";
        if (lv->has_owner) uuid_format(lv->owner_most, lv->owner_least, buf);
        nbt_set_string(t, "OwnerUUID", buf);
        nbt_set_int(t, TAG_BYTE, "Sitting", lv->sitting);
    }
}

void living_read_nbt(Entity *e, const Nbt *t) {
    Living *lv = entity_living(e);
    /* "Team": addPlayerToTeam(getCachedUniqueIdString(), team) (commands agent); not written back on save */
    sb_read_entity_team(e, t);
    if (e->raw_nbt) nbt_remove(e->raw_nbt, "Team");
    lv->absorption_amount = nbt_float(t, "AbsorptionAmount", 0.0f);
    if (lv->absorption_amount < 0.0f) lv->absorption_amount = 0.0f;
    Nbt *attrs = nbt_get(t, "Attributes");
    if (attrs && attrs->type == TAG_LIST) {
        for (int i = 0; i < attrs->count; i++) {
            Nbt *c = attrs->children[i];
            int a = attribute_by_name(nbt_string(c, "Name", ""));
            if (a < 0 || !lv->attr[a].registered) continue;
            lv->attr[a].base = nbt_double(c, "Base", 0.0);
            Nbt *ml = nbt_get(c, "Modifiers");
            if (ml && ml->type == TAG_LIST) {
                for (int k = 0; k < ml->count; k++) {
                    Nbt *m = ml->children[k];
                    int64_t most = 0, least = 0;
                    nbt_get_uuid(m, "UUID", &most, &least);
                    int op = (int)nbt_int(m, "Operation", 0);
                    if (op < 0 || op > 2) continue;
                    living_add_modifier(e, a, most, least, nbt_string(m, "Name", ""), nbt_double(m, "Amount", 0.0), op, 1);
                }
            }
        }
    }
    Nbt *el = nbt_get(t, "ActiveEffects");
    if (el && el->type == TAG_LIST) {
        for (int i = 0; i < el->count && lv->effect_count < MAX_EFFECTS; i++) {
            Nbt *c = el->children[i];
            int id = (int)(int8_t)nbt_int(c, "Id", 0);
            if (id < 0) id &= 0xFF;                       /* Potion.getPotionById(Id & 0xFF): a mod's past 127 */
            if (!potion_is_valid(id)) continue;
            Effect *ef = &lv->effects[lv->effect_count++];
            int amp = (int)(int8_t)nbt_int(c, "Amplifier", 0);
            ef->potion = id;
            ef->amplifier = amp < 0 ? 0 : amp;
            ef->duration = (int)nbt_int(c, "Duration", 0);
            ef->ambient = nbt_int(c, "Ambient", 0) != 0;
            ef->particles = nbt_has(c, "ShowParticles") ? nbt_int(c, "ShowParticles", 1) != 0 : 1;
        }
        lv->potions_dirty = 1;
    }
    Nbt *h = nbt_get(t, "Health");
    if (h && (h->type == TAG_FLOAT || h->type == TAG_DOUBLE || h->type == TAG_INT || h->type == TAG_SHORT || h->type == TAG_BYTE))
        living_set_health(e, h->type == TAG_FLOAT || h->type == TAG_DOUBLE ? (float)h->v.d : (float)h->v.i);
    e->hurtTime = (int16_t)nbt_int(t, "HurtTime", 0);
    e->deathTime = (int16_t)nbt_int(t, "DeathTime", 0);
    lv->revenge_timer = (int)nbt_int(t, "HurtByTimestamp", 0);
    lv->fall_flying = nbt_int(t, "FallFlying", 0) != 0;
    if (!lv->is_mob) return;
    if (nbt_has(t, "CanPickUpLoot")) lv->can_pick_up_loot = nbt_int(t, "CanPickUpLoot", 0) != 0;
    lv->persistence_required = nbt_int(t, "PersistenceRequired", 0) != 0;
    Nbt *armor = nbt_get(t, "ArmorItems");
    if (armor && armor->type == TAG_LIST)
        for (int i = 0; i < 4 && i < armor->count; i++) { stack_free(&lv->armor[i]); lv->armor[i] = stack_from_nbt(armor->children[i]); }
    Nbt *hands = nbt_get(t, "HandItems");
    if (hands && hands->type == TAG_LIST)
        for (int i = 0; i < 2 && i < hands->count; i++) { stack_free(&lv->hands[i]); lv->hands[i] = stack_from_nbt(hands->children[i]); }
    Nbt *ad = nbt_get(t, "ArmorDropChances");
    if (ad && ad->type == TAG_LIST) for (int i = 0; i < ad->count && i < 4; i++) lv->armor_drop[i] = (float)ad->children[i]->v.d;
    Nbt *hd = nbt_get(t, "HandDropChances");
    if (hd && hd->type == TAG_LIST) for (int i = 0; i < hd->count && i < 2; i++) lv->hand_drop[i] = (float)hd->children[i]->v.d;
    lv->leashed = nbt_int(t, "Leashed", 0) != 0;
    Nbt *leash = nbt_get(t, "Leash");
    if (lv->leashed && leash && leash->type == TAG_COMPOUND) { nbt_free(lv->leash_nbt); lv->leash_nbt = nbt_clone(leash); }
    lv->left_handed = nbt_int(t, "LeftHanded", 0) != 0;
    const char *dlt = nbt_string(t, "DeathLootTable", NULL);
    if (dlt) {
        snprintf(lv->death_loot_table, sizeof lv->death_loot_table, "%s", dlt);
        lv->death_loot_seed = nbt_int(t, "DeathLootTableSeed", 0);
    }
    lv->no_ai = nbt_int(t, "NoAI", 0) != 0;
    if (is_type_flag(e, ETF_AGEABLE)) {
        ageable_set_growing_age(e, (int)nbt_int(t, "Age", 0));
        lv->forced_age = (int)nbt_int(t, "ForcedAge", 0);
    }
    if (is_type_flag(e, ETF_ANIMAL)) {
        lv->in_love = (int)nbt_int(t, "InLove", 0);
        lv->has_love_cause = nbt_get_uuid(t, "LoveCause", &lv->love_most, &lv->love_least);
    }
    if (is_type_flag(e, ETF_TAMEABLE)) {
        const char *owner = nbt_string(t, "OwnerUUID", NULL);
        if (!owner) owner = nbt_string(t, "Owner", "");
        if (owner && owner[0]) {
            if (uuid_parse_java(owner, &lv->owner_most, &lv->owner_least)) { lv->has_owner = 1; lv->tamed = 1; }
            else lv->tamed = 0;
        }
        lv->ai_sit_flag = nbt_int(t, "Sitting", 0) != 0;
        lv->sitting = lv->ai_sit_flag;
        const EntityVT *vt = entity_vt(e);
        if (lv->tamed && vt->setup_tamed_ai) vt->setup_tamed_ai(e);
    }
}
