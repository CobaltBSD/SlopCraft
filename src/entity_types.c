/* entity_types.c - EntityList: the entity type registry (numeric legacy ids, registry names, 1.10 names, sizes, spawn egg
 * colours, creature categories) and virtual method resolution with generic defaults. */
#include "entity_internal.h"

/* Vanilla 1.12.2 has 81 EntityList entries. The headroom above that is for mod types, which
 * entity_type_register_mod appends after entity_types_init has filled the vanilla ones - so a mod can never
 * displace a vanilla type, change its index, or take its legacy id. Forge has no limit of its own, and a mod set
 * has many (Advent of Ascension registers 740, a projectile for every gun among them): each type and its table are
 * allocated as they come and never move, since an entity holds its type's address. */
#define MAX_TYPES 8192

typedef struct { EntityType t; EntityVT vt; } TypeSlot;
static TypeSlot *g_types[MAX_TYPES];
static int g_type_count;
static int g_inited;
static EntityType g_player_type;
static EntityVT g_player_vt;

extern const EntityVT ITEM_VT, FALLING_BLOCK_VT, TNT_VT, UNKNOWN_VT;

static void player_tick_noop(Entity *e) { (void)e; }

/* ---- generic defaults ---- */
void entity_generic_tick(Entity *e) { entity_base_update(e); }

int entity_generic_attack_from(Entity *e, const DamageSource *s, float amount) {
    (void)amount;
    if (entity_invulnerable_to(e, s)) return 0;
    return 0;
}

static int default_is_child(const Entity *e) { return e->lv && (e->type ? (e->type->flags & ETF_AGEABLE) != 0 : 0) && e->lv->growing_age < 0; }

void living_fall_default(Entity *e, float dist, float mult);
float living_block_path_weight_default(Entity *e, int x, int y, int z);
int  living_can_spawn_here_default(Entity *e);
int  living_is_not_colliding_default(Entity *e);
int  living_can_despawn_default(Entity *e);
int  living_experience_default(Entity *e, Entity *player);
const char *living_hurt_sound_default(Entity *e, const DamageSource *s);
const char *living_death_sound_default(Entity *e);
int  living_talk_interval_default(Entity *e);
int  living_creature_attribute_default(const Entity *e);
int  living_can_attack_default(Entity *e, Entity *target);
int  living_is_on_same_team_default(Entity *e, Entity *other);
int  living_can_be_collided_default(const Entity *e);
int  living_can_be_pushed_default(const Entity *e);
int  animal_is_breeding_item_default(Entity *e, const ItemStack *s);
int  animal_can_mate_with_default(Entity *e, Entity *other);
void living_set_scale_for_age_default(Entity *e, int child);
int  living_process_interact_default(Entity *e, Entity *player, int hand);
float living_sound_volume_default(Entity *e);
void living_update_equipment_default(Entity *e, Entity *item);
int  living_max_fall_height_default(Entity *e);
void living_update_arm_swing(Entity *e);
void living_body_helper_default(Entity *e);
void living_look_helper_default(Entity *e);
void living_collide_with_player_default(Entity *e, Entity *player);
int  living_max_spawned_default(Entity *e);
int  living_is_potion_applicable_default(Entity *e, int potion);
int  living_should_attack_default(Entity *e, Entity *target, Entity *owner);

/* EntityAnimal.getYOffset: 0.14 for every animal (no subclass overrides it: horses, llamas, parrots, polar bears too) */
static double animal_y_offset_default(Entity *e) { (void)e; return 0.14; }

#define DEF(field, fn) if (!v->field) v->field = fn
static void resolve(EntityVT *v, const EntityType *t) {
    int living = (t->flags & ETF_LIVING) != 0;
    if (living) {
        DEF(tick, living_tick);
        DEF(attack_from, living_attack_from);
        DEF(living_update, living_on_living_update);
        DEF(on_death, living_on_death);
        DEF(on_death_update, living_on_death_update);
        DEF(drop_loot, living_drop_loot);
        DEF(drop_equipment, living_drop_equipment);
        DEF(knock_back, living_knock_back);
        DEF(travel, (t->flags & ETF_FLYING) ? living_travel_flying : living_travel);
        DEF(attack_entity_as_mob, living_attack_entity_as_mob);
        DEF(jump, living_jump);
        DEF(fall, living_fall_default);
        DEF(block_path_weight, living_block_path_weight_default);
        DEF(can_spawn_here, living_can_spawn_here_default);
        DEF(is_not_colliding, living_is_not_colliding_default);
        DEF(can_despawn, living_can_despawn_default);
        DEF(experience, living_experience_default);
        DEF(hurt_sound, living_hurt_sound_default);
        DEF(death_sound, living_death_sound_default);
        DEF(talk_interval, living_talk_interval_default);
        DEF(creature_attribute, living_creature_attribute_default);
        DEF(can_attack, living_can_attack_default);
        DEF(is_on_same_team, living_is_on_same_team_default);
        DEF(can_be_collided_with, living_can_be_collided_default);
        DEF(can_be_pushed, living_can_be_pushed_default);
        DEF(is_child, default_is_child);
        DEF(set_scale_for_age, living_set_scale_for_age_default);
        DEF(process_interact, living_process_interact_default);
        DEF(sound_volume, living_sound_volume_default);
        DEF(update_equipment_from_item, living_update_equipment_default);
        DEF(max_fall_height, living_max_fall_height_default);
        DEF(swing_progress, living_update_arm_swing);
        DEF(body_helper, living_body_helper_default);
        DEF(look_helper, living_look_helper_default);
        DEF(move_helper, living_move_helper_default);
        DEF(max_spawned_in_chunk, living_max_spawned_default);
        DEF(is_potion_applicable, living_is_potion_applicable_default);
        DEF(set_attack_target, living_set_attack_target);
        DEF(set_revenge_target, living_set_revenge_target);
        DEF(should_attack_entity, living_should_attack_default);
        if (t->flags & ETF_ANIMAL) {
            DEF(is_breeding_item, animal_is_breeding_item_default);
            DEF(can_mate_with, animal_can_mate_with_default);
            DEF(y_offset, animal_y_offset_default);
        }
    } else {
        DEF(tick, entity_generic_tick);
        DEF(attack_from, entity_generic_attack_from);
    }
}
#undef DEF

static void reg(const EntityType *t) {
    if (g_type_count >= MAX_TYPES) { log_warn("entity type table full"); return; }
    int i = g_type_count++;
    TypeSlot *slot = xcalloc(1, sizeof *slot);
    slot->t = *t;
    slot->vt = t->vt ? *t->vt : (EntityVT){0};
    resolve(&slot->vt, &slot->t);
    slot->t.vt = &slot->vt;
    g_types[i] = slot;
}

static const EntityType CORE_TYPES[] = {
    {1, "minecraft:item", "Item", 0.25f, 0.25f, 0, 0, CAT_MISC, ENT_ITEM, &ITEM_VT, 0, NULL, 0},
    {20, "minecraft:tnt", "PrimedTnt", 0.98f, 0.98f, 0, 0, CAT_MISC, ENT_TNT, &TNT_VT, sizeof(TntData), NULL, ETF_IMMUNE_FIRE},   /* EntityTNTPrimed: isImmuneToFire */
    {-1, "__unknown__", "Unknown", 0.0f, 0.0f, 0, 0, CAT_MISC, ENT_MISC, &UNKNOWN_VT, 0, NULL, ETF_UNKNOWN},
};

typedef struct { int drop_item, hurt_entities, fall_hurt_max, dont_set_block; float fall_hurt_amount; Nbt *tile_data; } FallingDataSz;

void entity_types_init(void) {
    if (g_inited) return;
    g_inited = 1;
    for (size_t i = 0; i < sizeof CORE_TYPES / sizeof CORE_TYPES[0]; i++) reg(&CORE_TYPES[i]);
    EntityType fb = {21, "minecraft:falling_block", "FallingSand", 0.98f, 0.98f, 0, 0, CAT_MISC, ENT_FALLING_BLOCK, &FALLING_BLOCK_VT,
                     sizeof(FallingDataSz), NULL, 0};
    reg(&fb);
    mobs_misc_register(reg);
    projectiles_register(reg);
    mobs_hostile_register(reg);
    mobs_passive_register(reg);
    g_player_type = (EntityType){-1, "minecraft:player", "Player", 0.6f, 1.8f, 0, 0, CAT_MISC, ENT_PLAYER, NULL, 0, NULL, ETF_LIVING | ETF_NO_SAVE};
    g_player_vt = (EntityVT){.tick = player_tick_noop};
    resolve(&g_player_vt, &g_player_type);
    g_player_type.vt = &g_player_vt;
}

/* ------------------------------------------------------------------ mod types (mods.h)
 *
 * Forge creates an entity with EntityRegistry.registerModEntity, which hands FML a class, a registry name and
 * a numeric id and puts the result in the same EntityList every vanilla mob is in. This is that call: the type
 * lands in the same table, is found by entity_type_by_name, is spawned by /summon, saves and loads by name and
 * goes over the wire as an ordinary SPacketSpawnMob (the type id there is a varint, so an id above 255 is not a
 * problem for our own client; a vanilla client would not know the mob, which is true of Forge too).
 *
 * base is the vanilla type whose virtual methods the new one starts from - a mod mob is a zombie or a pig with
 * different numbers unless and until the Lua side overrides something - and NULL means the generic defaults.
 * Returns NULL when the table is full or the name is taken. */
const EntityType *entity_type_register_mod(const EntityType *def, const EntityType *base) {
    entity_types_init();
    if (!def || !def->name) return NULL;
    if (entity_type_by_name(def->name)) return NULL;
    if (g_type_count >= MAX_TYPES) return NULL;
    EntityType t = *def;
    if (!t.vt && base) t.vt = base->vt;
    if (!t.data_size && base) t.data_size = base->data_size;
    int i = g_type_count;
    reg(&t);
    return g_type_count > i ? &g_types[i]->t : NULL;
}

static const char *strip_ns(const char *n) {
    return !strncmp(n, "minecraft:", 10) ? n + 10 : n;
}

const EntityType *entity_type_by_name(const char *name) {
    entity_types_init();
    if (!name) return NULL;
    const char *s = strip_ns(name);
    for (int i = 0; i < g_type_count; i++) {
        if (!strcmp(strip_ns(g_types[i]->t.name), s)) return &g_types[i]->t;
    }
    for (int i = 0; i < g_type_count; i++) {
        if (g_types[i]->t.old_name && !strcmp(g_types[i]->t.old_name, name)) return &g_types[i]->t;
    }
    /* EntityList knows only the 1.12 names: the 1.13 ones (iron_golem, snow_golem, evoker, vindicator, illusioner,
     * end_crystal) are not aliases (audit: they were, so an entity saved or summoned under them loaded) [mobs agent] */
    if (!strcmp(s, "player")) return &g_player_type;
    return NULL;
}

/* [player agent] EntityList.getClass(new ResourceLocation(id)): the namespace defaults to minecraft and both halves
 * are lower-cased, then the registry name must match exactly - no 1.10 names ("PigZombie") and no later aliases
 * ("iron_golem"); what NBT, spawn eggs and spawners name goes through this */
const EntityType *entity_type_by_resource(const char *id) {
    entity_types_init();
    if (!id) return NULL;
    char rl[256];
    const char *colon = strchr(id, ':');
    if (!colon) snprintf(rl, sizeof rl, "minecraft:%s", id);
    else if (colon == id) snprintf(rl, sizeof rl, "minecraft:%s", id + 1);   /* ":name": an empty namespace */
    else snprintf(rl, sizeof rl, "%.*s:%s", (int)(colon - id), id, colon + 1);
    for (char *p = rl; *p; p++) if (*p >= 'A' && *p <= 'Z') *p = (char)(*p - 'A' + 'a');
    for (int i = 0; i < g_type_count; i++) if (!strcmp(g_types[i]->t.name, rl)) return &g_types[i]->t;
    return NULL;
}

const EntityType *entity_type_by_legacy_id(int id) {
    entity_types_init();
    for (int i = 0; i < g_type_count; i++) if (g_types[i]->t.legacy_id == id && id >= 0) return &g_types[i]->t;
    return NULL;
}

int entity_type_count(void) { entity_types_init(); return g_type_count; }
const EntityType *entity_type_at(int i) { entity_types_init(); return i >= 0 && i < g_type_count ? &g_types[i]->t : NULL; }

const char *entity_type_name(const Entity *e) {
    if (!e) return "";
    if (e->kind == ENT_PLAYER) return "minecraft:player";
    if (e->type) {
        if ((e->type->flags & ETF_UNKNOWN) && e->raw_nbt) return nbt_string(e->raw_nbt, "id", e->type->name);
        return e->type->name;
    }
    switch (e->kind) {
    case ENT_ITEM: return "minecraft:item";
    case ENT_XP_ORB: return "minecraft:xp_orb";
    case ENT_FALLING_BLOCK: return "minecraft:falling_block";
    case ENT_TNT: return "minecraft:tnt";
    case ENT_ARROW: return "minecraft:arrow";
    default: return "";
    }
}

int (entity_is_type)(const Entity *e, const char *name) {
    if (!e || !name) return 0;
    const char *n = entity_type_name(e);
    return !strcmp(strip_ns(n), strip_ns(name));
}

/* entity_is_type's per-call-site cache (entity.h): eight slots, each the EntityType's address with the answer in its
 * low bit (a type is at least 8-aligned), picked by the address. Only entities whose answer depends on their type
 * alone are cached: entity_type_name is the type's name for them, and a type's name never changes. A slot is one
 * word, written and read whole, so a client and a server thread sharing a call site can only miss, never mix up. */
int entity_is_type_cached(const Entity *e, const char *name, uintptr_t cache[8]) {
    const EntityType *t = e ? e->type : NULL;
    if (!t || e->kind == ENT_PLAYER || (t->flags & ETF_UNKNOWN)) return (entity_is_type)(e, name);
    uintptr_t key = (uintptr_t)t;
    unsigned slot = (unsigned)(((uint64_t)key * 0x9E3779B97F4A7C15ull) >> 61);
    uintptr_t v = __atomic_load_n(&cache[slot], __ATOMIC_RELAXED);
    if ((v & ~(uintptr_t)1) == key) return (int)(v & 1);
    int r = !strcmp(strip_ns(t->name), strip_ns(name));
    __atomic_store_n(&cache[slot], key | (uintptr_t)r, __ATOMIC_RELAXED);
    return r;
}

const EntityVT *entity_vt(const Entity *e) {
    if (e->own_vt) return (const EntityVT *)e->own_vt;
    if (e->kind == ENT_PLAYER || !e->type) { entity_types_init(); return &g_player_vt; }
    return e->type->vt;
}
