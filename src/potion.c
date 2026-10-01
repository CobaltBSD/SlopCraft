/* potion.c - Potion (MobEffects registry + performEffect / isReady / attribute modifiers), PotionEffect,
 * EntityLivingBase potion handling, PotionType / PotionUtils, ItemFood effects, ItemPotion / milk drinking,
 * splash potion application and EntityLivingBase.attemptTeleport. */
#include "entity_internal.h"

typedef struct {
    const char *name, *key;
    int color, bad;
    int attr; const char *uuid; double amount; int op;
    int instant;
} PotionDef;

static const PotionDef POTIONS[EFF_COUNT] = {
    [EFF_SPEED] = {"speed", "effect.moveSpeed", 8171462, 0, ATTR_MOVEMENT_SPEED, "91AEAA56-376B-4498-935B-2F7F68070635", (double)0.2f, 2, 0},
    [EFF_SLOWNESS] = {"slowness", "effect.moveSlowdown", 5926017, 1, ATTR_MOVEMENT_SPEED, "7107DE5E-7CE8-4030-940E-514C1F160890", (double)-0.15f, 2, 0},
    [EFF_HASTE] = {"haste", "effect.digSpeed", 14270531, 0, ATTR_ATTACK_SPEED, "AF8B6E3F-3328-4C0A-AA36-5BA2BB9DBEF3", (double)0.1f, 2, 0},
    [EFF_MINING_FATIGUE] = {"mining_fatigue", "effect.digSlowDown", 4866583, 1, ATTR_ATTACK_SPEED, "55FCED67-E92A-486E-9800-B47F202C4386", (double)-0.1f, 2, 0},
    [EFF_STRENGTH] = {"strength", "effect.damageBoost", 9643043, 0, ATTR_ATTACK_DAMAGE, "648D7064-6A60-4F59-8ABE-C2C23A6DD7A9", 3.0, 0, 0},
    [EFF_INSTANT_HEALTH] = {"instant_health", "effect.heal", 16262179, 0, -1, NULL, 0, 0, 1},
    [EFF_INSTANT_DAMAGE] = {"instant_damage", "effect.harm", 4393481, 1, -1, NULL, 0, 0, 1},
    [EFF_JUMP_BOOST] = {"jump_boost", "effect.jump", 2293580, 0, -1, NULL, 0, 0, 0},
    [EFF_NAUSEA] = {"nausea", "effect.confusion", 5578058, 1, -1, NULL, 0, 0, 0},
    [EFF_REGENERATION] = {"regeneration", "effect.regeneration", 13458603, 0, -1, NULL, 0, 0, 0},
    [EFF_RESISTANCE] = {"resistance", "effect.resistance", 10044730, 0, -1, NULL, 0, 0, 0},
    [EFF_FIRE_RESISTANCE] = {"fire_resistance", "effect.fireResistance", 14981690, 0, -1, NULL, 0, 0, 0},
    [EFF_WATER_BREATHING] = {"water_breathing", "effect.waterBreathing", 3035801, 0, -1, NULL, 0, 0, 0},
    [EFF_INVISIBILITY] = {"invisibility", "effect.invisibility", 8356754, 0, -1, NULL, 0, 0, 0},
    [EFF_BLINDNESS] = {"blindness", "effect.blindness", 2039587, 1, -1, NULL, 0, 0, 0},
    [EFF_NIGHT_VISION] = {"night_vision", "effect.nightVision", 0x1F1FA1, 0, -1, NULL, 0, 0, 0},
    [EFF_HUNGER] = {"hunger", "effect.hunger", 5797459, 1, -1, NULL, 0, 0, 0},
    [EFF_WEAKNESS] = {"weakness", "effect.weakness", 0x484D48, 1, ATTR_ATTACK_DAMAGE, "22653B89-116E-49DC-9B6B-9971489B5BE5", -4.0, 0, 0},
    [EFF_POISON] = {"poison", "effect.poison", 5149489, 1, -1, NULL, 0, 0, 0},
    [EFF_WITHER] = {"wither", "effect.wither", 3484199, 1, -1, NULL, 0, 0, 0},
    [EFF_HEALTH_BOOST] = {"health_boost", "effect.healthBoost", 16284963, 0, ATTR_MAX_HEALTH, "5D6F0BA2-1186-46AC-B896-C61C5CEE99CC", 4.0, 0, 0},
    [EFF_ABSORPTION] = {"absorption", "effect.absorption", 0x2552A5, 0, -1, NULL, 0, 0, 0},
    [EFF_SATURATION] = {"saturation", "effect.saturation", 16262179, 0, -1, NULL, 0, 0, 1},
    [EFF_GLOWING] = {"glowing", "effect.glowing", 9740385, 0, -1, NULL, 0, 0, 0},
    [EFF_LEVITATION] = {"levitation", "effect.levitation", 0xCEFFFF, 1, -1, NULL, 0, 0, 0},
    [EFF_LUCK] = {"luck", "effect.luck", 0x339900, 0, ATTR_LUCK, "03C3C89D-7037-4B42-869F-B146BCB64D2E", 1.0, 0, 0},
    [EFF_UNLUCK] = {"unluck", "effect.unluck", 12624973, 1, ATTR_LUCK, "CC5AF142-2BD2-4215-B636-2605AED11727", -1.0, 0, 0},
};

const ModPotionHooks *g_mod_potion_hooks;
/* Forge's potion registry hands out 0, which vanilla leaves free, to the first mod potion */
int potion_is_mod(int p) { return (p == 0 || (p >= EFF_COUNT && p < 256)) && g_mod_potion_hooks && g_mod_potion_hooks->known(p); }
int potion_is_valid(int p) { return (p > 0 && p < EFF_COUNT) || potion_is_mod(p); }

const char *potion_name(int p) {
    if (potion_is_mod(p)) { const char *k = g_mod_potion_hooks->key(p); return k ? k : ""; }
    return p > 0 && p < EFF_COUNT ? POTIONS[p].key : "";
}
int potion_liquid_color(int p) {
    if (potion_is_mod(p)) return g_mod_potion_hooks->color(p);
    return p > 0 && p < EFF_COUNT ? POTIONS[p].color : 0;
}
int potion_is_bad(int p) {
    if (potion_is_mod(p)) return g_mod_potion_hooks->bad(p);
    return p > 0 && p < EFF_COUNT ? POTIONS[p].bad : 0;
}

/* Potion.getPotionFromResourceLocation: 1 and *id when there is one (a mod's may be 0) */
int potion_lookup(const char *n, int *id) {
    if (!n) return 0;
    if (strncmp(n, "minecraft:", 10) && strchr(n, ':')) {
        int m = g_mod_potion_hooks ? g_mod_potion_hooks->by_name(n) : -1;
        if (m < 0) return 0;
        *id = m;
        return 1;
    }
    if (!strncmp(n, "minecraft:", 10)) n += 10;
    for (int i = 1; i < EFF_COUNT; i++) if (POTIONS[i].name && !strcmp(POTIONS[i].name, n)) { *id = i; return 1; }
    return 0;
}

static int potion_by_name(const char *n) {
    if (!n) return 0;
    if (strncmp(n, "minecraft:", 10) && strchr(n, ':')) {
        int m = g_mod_potion_hooks ? g_mod_potion_hooks->by_name(n) : -1;
        return m > 0 ? m : 0;
    }
    if (!strncmp(n, "minecraft:", 10)) n += 10;
    for (int i = 1; i < EFF_COUNT; i++) if (POTIONS[i].name && !strcmp(POTIONS[i].name, n)) return i;
    return 0;
}

static Effect *find_effect(const Entity *e, int potion) {
    Living *lv = e->lv;
    if (!lv) return NULL;
    for (int i = 0; i < lv->effect_count; i++) if (lv->effects[i].potion == potion) return &lv->effects[i];
    return NULL;
}

int entity_potion_amplifier(const Entity *e, int potion) {
    const Effect *ef = find_effect(e, potion);
    return ef ? ef->amplifier : -1;
}

int entity_potion_duration(const Entity *e, int potion) {
    const Effect *ef = find_effect(e, potion);
    return ef ? ef->duration : 0;
}

/* Potion.applyAttributesModifiersToEntity / removeAttributesModifiersFromEntity (+ absorption, health boost) */
/* EntityLivingBase.onNewPotionEffect / onChangedPotionEffect / onFinishedPotionEffect apply and remove them only when
 * !world.isRemote: a client world gets the resulting attributes from SPacketEntityProperties instead */
static void apply_modifiers(Entity *e, int potion, int amp) {
    if (e->world && e->world->is_remote) return;
    if (potion <= 0 || potion >= EFF_COUNT) { if (potion_is_mod(potion)) g_mod_potion_hooks->attributes(e, potion, amp, 1); return; }
    const PotionDef *d = &POTIONS[potion];
    Living *lv = entity_living(e);
    if (potion == EFF_ABSORPTION) lv->absorption_amount += (float)(4 * (amp + 1));
    if (d->attr < 0) return;
    int64_t most, least;
    if (!uuid_from_string(d->uuid, &most, &least)) return;
    double amount = (potion == EFF_STRENGTH || potion == EFF_WEAKNESS) ? d->amount * (double)(amp + 1) : d->amount * (double)(amp + 1);
    char name[64];
    snprintf(name, sizeof name, "%s %d", d->key, amp);
    living_remove_modifier(e, d->attr, most, least);
    living_add_modifier(e, d->attr, most, least, name, amount, d->op, 1);
}

static void remove_modifiers(Entity *e, int potion, int amp) {
    if (e->world && e->world->is_remote) return;
    if (potion <= 0 || potion >= EFF_COUNT) { if (potion_is_mod(potion)) g_mod_potion_hooks->attributes(e, potion, amp, 0); return; }
    const PotionDef *d = &POTIONS[potion];
    Living *lv = entity_living(e);
    if (potion == EFF_ABSORPTION) {
        lv->absorption_amount -= (float)(4 * (amp + 1));
        if (lv->absorption_amount < 0.0f) lv->absorption_amount = 0.0f;
    }
    if (d->attr >= 0) {
        int64_t most, least;
        if (uuid_from_string(d->uuid, &most, &least)) living_remove_modifier(e, d->attr, most, least);
    }
    if (potion == EFF_HEALTH_BOOST && e->health > entity_max_health(e)) e->health = entity_max_health(e);
}

void potion_on_new(Entity *e, Effect *ef) {
    entity_living(e)->potions_dirty = 1;
    apply_modifiers(e, ef->potion, ef->amplifier);
}

void entity_add_potion(Entity *e, int potion, int duration, int amplifier, int ambient, int particles) {
    if (!e || !potion_is_valid(potion)) return;
    Living *lv = entity_living(e);
    const EntityVT *vt = entity_vt(e);
    if (vt->is_potion_applicable && !vt->is_potion_applicable(e, potion)) return;
    Effect *cur = find_effect(e, potion);
    if (!cur) {
        if (lv->effect_count >= MAX_EFFECTS) return;
        Effect *ef = &lv->effects[lv->effect_count++];
        ef->potion = potion; ef->duration = duration; ef->amplifier = amplifier; ef->ambient = ambient; ef->particles = particles;
        potion_on_new(e, ef);
        return;
    }
    /* PotionEffect.combine */
    if (amplifier > cur->amplifier) { cur->amplifier = amplifier; cur->duration = duration; }
    else if (amplifier == cur->amplifier && cur->duration < duration) cur->duration = duration;
    else if (!ambient && cur->ambient) cur->ambient = ambient;
    cur->particles = particles;
    lv->potions_dirty = 1;
    remove_modifiers(e, potion, cur->amplifier);
    apply_modifiers(e, potion, cur->amplifier);
}

void entity_remove_potion(Entity *e, int potion) {
    Living *lv = e->lv;
    if (!lv) return;
    for (int i = 0; i < lv->effect_count; i++) {
        if (lv->effects[i].potion != potion) continue;
        Effect ef = lv->effects[i];
        memmove(&lv->effects[i], &lv->effects[i + 1], sizeof(Effect) * (size_t)(lv->effect_count - i - 1));
        lv->effect_count--;
        lv->potions_dirty = 1;
        remove_modifiers(e, ef.potion, ef.amplifier);
        return;
    }
}

void entity_clear_potions(Entity *e) {
    Living *lv = e->lv;
    if (!lv) return;
    while (lv->effect_count > 0) entity_remove_potion(e, lv->effects[lv->effect_count - 1].potion);
}

static int is_ready(int potion, int duration, int amp) {
    int n;
    if (potion <= 0 || potion >= EFF_COUNT) return potion_is_mod(potion) && g_mod_potion_hooks->ready(potion, duration, amp);
    switch (potion) {
    case EFF_REGENERATION: n = 50 >> amp; return n > 0 ? duration % n == 0 : 1;
    case EFF_POISON: n = 25 >> amp; return n > 0 ? duration % n == 0 : 1;
    case EFF_WITHER: n = 40 >> amp; return n > 0 ? duration % n == 0 : 1;
    case EFF_HUNGER: return 1;
    /* PotionHealth.isReady: duration >= 1 (instant_health, instant_damage and saturation are PotionHealth) */
    default: return POTIONS[potion].instant ? duration >= 1 : 0;
    }
}

static void perform_effect(Entity *e, int potion, int amp) {
    int undead = e->lv && living_is_undead(e);
    if (potion <= 0 || potion >= EFF_COUNT) { if (potion_is_mod(potion)) g_mod_potion_hooks->perform(e, potion, amp); return; }
    switch (potion) {
    case EFF_REGENERATION: if (e->health < entity_max_health(e)) entity_heal(e, 1.0f); break;
    case EFF_POISON: if (e->health > 1.0f) entity_attack(e, DMG_MAGIC, 1.0f); break;
    case EFF_WITHER: entity_attack(e, DMG_WITHER, 1.0f); break;
    case EFF_HUNGER: entity_add_exhaustion(e, 0.005f * (float)(amp + 1)); break;
    case EFF_SATURATION:
        if (e->kind == ENT_PLAYER && e->player) {
            FoodStats *fs = &e->player->food;
            int lvl = fs->food_level + amp + 1;
            fs->food_level = lvl < 20 ? lvl : 20;
            float sat = fs->saturation + (float)(amp + 1) * 1.0f * 2.0f;
            fs->saturation = sat < (float)fs->food_level ? sat : (float)fs->food_level;
        }
        break;
    case EFF_INSTANT_HEALTH: case EFF_INSTANT_DAMAGE:
        if ((potion == EFF_INSTANT_HEALTH) != undead) entity_heal(e, (float)(4 << amp));
        else entity_attack(e, DMG_MAGIC, (float)(6 << amp));
        break;
    default: break;
    }
}

void potion_apply_instant(Entity *target, int potion, int amp, Entity *immediate, Entity *source, double factor) {
    int undead = target->lv && living_is_undead(target);
    if ((potion == EFF_INSTANT_HEALTH && !undead) || (potion == EFF_INSTANT_DAMAGE && undead)) {
        entity_heal(target, (float)(int)(factor * (double)(4 << amp) + 0.5));
    } else if ((potion == EFF_INSTANT_DAMAGE && !undead) || (potion == EFF_INSTANT_HEALTH && undead)) {
        int n = (int)(factor * (double)(6 << amp) + 0.5);
        if (!immediate) entity_attack(target, DMG_MAGIC, (float)n);
        else { DamageSource s = ds_indirect_magic(immediate, source); entity_attack_from(target, &s, (float)n); }
    }
    /* Potion.affectEntity handles only instant_health / instant_damage; saturation (also a PotionHealth) does
     * nothing when splashed or drunk, exactly as in vanilla. */
}

int potion_color_of(const Effect *list, int n) {
    if (n == 0) return 3694022;
    float r = 0, g = 0, b = 0;
    int total = 0;
    for (int i = 0; i < n; i++) {
        if (!list[i].particles) continue;
        int c = potion_liquid_color(list[i].potion), k = list[i].amplifier + 1;
        r += (float)(k * (c >> 16 & 0xFF)) / 255.0f;
        g += (float)(k * (c >> 8 & 0xFF)) / 255.0f;
        b += (float)(k * (c & 0xFF)) / 255.0f;
        total += k;
    }
    if (total == 0) return 0;
    r = r / (float)total * 255.0f; g = g / (float)total * 255.0f; b = b / (float)total * 255.0f;
    return (int)r << 16 | (int)g << 8 | (int)b;
}

/* EntityLivingBase.updatePotionEffects */
void potion_tick_effects(Entity *e) {
    Living *lv = entity_living(e);
    if (e->world && e->world->is_remote) {
        /* a client's copy (EntityLivingBase.updatePotionEffects on a WorldClient): the durations count down, which
         * the inventory's timers and night vision's fading read, but only the server applies an effect or ends one
         * (SPacketRemoveEntityEffect) */
        for (int i = 0; i < lv->effect_count; i++) if (lv->effects[i].duration > 0) lv->effects[i].duration--;
        return;
    }
    for (int i = 0; i < lv->effect_count; i++) {
        Effect *ef = &lv->effects[i];
        int alive = 0;
        if (ef->duration > 0) {
            if (is_ready(ef->potion, ef->duration, ef->amplifier)) perform_effect(e, ef->potion, ef->amplifier);
            if (i >= lv->effect_count || lv->effects[i].potion != ef->potion) { i--; continue; }
            ef->duration--;
        }
        alive = ef->duration > 0;
        if (!alive) {
            entity_remove_potion(e, ef->potion);
            i--;
            continue;
        }
        if (ef->duration % 600 == 0) lv->potions_dirty = 1;
    }
    if (lv->potions_dirty) {
        lv->potions_dirty = 0;
        if (lv->effect_count == 0) {
            lv->potion_color = 0; lv->potion_ambient = 0;
            if (e->kind != ENT_PLAYER) e->invisible = 0;
        } else {
            int amb = 1;
            for (int i = 0; i < lv->effect_count; i++) if (!lv->effects[i].ambient) amb = 0;
            lv->potion_ambient = amb;
            lv->potion_color = potion_color_of(lv->effects, lv->effect_count);
            e->invisible = find_effect(e, EFF_INVISIBILITY) != NULL;
        }
    }
    int n = lv->potion_color;
    if (n > 0) {
        int show = e->invisible ? jr_next_int_n(&e->rand, 15) == 0 : jr_next_bool(&e->rand);
        if (lv->potion_ambient) show &= jr_next_int_n(&e->rand, 5) == 0;
        if (show) {
            world_spawn_particle(e->world, lv->potion_ambient ? PT_SPELL_MOB_AMBIENT : PT_SPELL_MOB,
                                 e->posX + (jr_next_double(&e->rand) - 0.5) * (double)e->width, e->posY + jr_next_double(&e->rand) * (double)e->height,
                                 e->posZ + (jr_next_double(&e->rand) - 0.5) * (double)e->width, (double)(n >> 16 & 0xFF) / 255.0,
                                 (double)(n >> 8 & 0xFF) / 255.0, (double)(n & 0xFF) / 255.0, 0);
        }
    }
}

/* ------------------------------------------------------------------ PotionType / PotionUtils */
static const struct { const char *name; int potion, duration, amp; } POTION_TYPES[] = {
    {"night_vision", EFF_NIGHT_VISION, 3600, 0}, {"long_night_vision", EFF_NIGHT_VISION, 9600, 0},
    {"invisibility", EFF_INVISIBILITY, 3600, 0}, {"long_invisibility", EFF_INVISIBILITY, 9600, 0},
    {"leaping", EFF_JUMP_BOOST, 3600, 0}, {"long_leaping", EFF_JUMP_BOOST, 9600, 0}, {"strong_leaping", EFF_JUMP_BOOST, 1800, 1},
    {"fire_resistance", EFF_FIRE_RESISTANCE, 3600, 0}, {"long_fire_resistance", EFF_FIRE_RESISTANCE, 9600, 0},
    {"swiftness", EFF_SPEED, 3600, 0}, {"long_swiftness", EFF_SPEED, 9600, 0}, {"strong_swiftness", EFF_SPEED, 1800, 1},
    {"slowness", EFF_SLOWNESS, 1800, 0}, {"long_slowness", EFF_SLOWNESS, 4800, 0},
    {"water_breathing", EFF_WATER_BREATHING, 3600, 0}, {"long_water_breathing", EFF_WATER_BREATHING, 9600, 0},
    {"healing", EFF_INSTANT_HEALTH, 1, 0}, {"strong_healing", EFF_INSTANT_HEALTH, 1, 1},
    {"harming", EFF_INSTANT_DAMAGE, 1, 0}, {"strong_harming", EFF_INSTANT_DAMAGE, 1, 1},
    {"poison", EFF_POISON, 900, 0}, {"long_poison", EFF_POISON, 1800, 0}, {"strong_poison", EFF_POISON, 432, 1},
    {"regeneration", EFF_REGENERATION, 900, 0}, {"long_regeneration", EFF_REGENERATION, 1800, 0}, {"strong_regeneration", EFF_REGENERATION, 450, 1},
    {"strength", EFF_STRENGTH, 3600, 0}, {"long_strength", EFF_STRENGTH, 9600, 0}, {"strong_strength", EFF_STRENGTH, 1800, 1},
    {"weakness", EFF_WEAKNESS, 1800, 0}, {"long_weakness", EFF_WEAKNESS, 4800, 0},
    {"luck", EFF_LUCK, 6000, 0},
};

int potion_type_effects(const char *name, PotionSpec *out, int max) {
    if (!name) return 0;
    if (!strncmp(name, "minecraft:", 10)) name += 10;
    for (size_t i = 0; i < sizeof POTION_TYPES / sizeof POTION_TYPES[0]; i++) {
        if (strcmp(POTION_TYPES[i].name, name)) continue;
        if (max < 1) return 0;
        out[0].potion = POTION_TYPES[i].potion;
        out[0].duration = POTION_TYPES[i].duration;
        out[0].amplifier = POTION_TYPES[i].amp;
        out[0].ambient = 0;
        out[0].particles = 1;
        return 1;
    }
    return 0;
}

int potion_effects_from_stack(const ItemStack *s, PotionSpec *out, int max) {
    if (stack_empty(s) || !s->tag) return 0;
    int n = potion_type_effects(nbt_string(s->tag, "Potion", NULL), out, max);
    Nbt *l = nbt_get(s->tag, "CustomPotionEffects");
    if (l && l->type == TAG_LIST) {
        for (int i = 0; i < l->count && n < max; i++) {
            Nbt *c = l->children[i];
            int id = (int)(int8_t)nbt_int(c, "Id", 0);
            if (id <= 0 || id >= EFF_COUNT) continue;
            int amp = (int)(int8_t)nbt_int(c, "Amplifier", 0);
            out[n].potion = id;
            out[n].amplifier = amp < 0 ? 0 : amp;
            out[n].duration = (int)nbt_int(c, "Duration", 0);
            out[n].ambient = nbt_int(c, "Ambient", 0) != 0;
            out[n].particles = nbt_has(c, "ShowParticles") ? nbt_int(c, "ShowParticles", 1) != 0 : 1;
            n++;
        }
    }
    return n;
}

int potion_color_from_stack(const ItemStack *s) {
    if (stack_empty(s)) return 0xF800F8;
    if (s->tag && nbt_has(s->tag, "CustomPotionColor")) return (int)nbt_int(s->tag, "CustomPotionColor", 0);
    const char *type = s->tag ? nbt_string(s->tag, "Potion", "minecraft:empty") : "minecraft:empty";
    if (!strcmp(type, "minecraft:empty") || !strcmp(type, "empty")) return 0xF800F8;
    PotionSpec sp[16];
    int n = potion_effects_from_stack(s, sp, 16);
    Effect ef[16];
    for (int i = 0; i < n; i++) { ef[i].potion = sp[i].potion; ef[i].amplifier = sp[i].amplifier; ef[i].particles = sp[i].particles; ef[i].duration = sp[i].duration; ef[i].ambient = sp[i].ambient; }
    return potion_color_of(ef, n);
}

/* ------------------------------------------------------------------ teleport */
int living_attempt_teleport(Entity *e, double x, double y, double z) {
    double ox = e->posX, oy = e->posY, oz = e->posZ;
    World *w = e->world;
    e->posX = x; e->posY = y; e->posZ = z;
    int ok = 0;
    int bx = floor_i(x), by = floor_i(y), bz = floor_i(z);
    if (world_is_chunk_loaded(w, bx >> 4, bz >> 4)) {
        int found = 0;
        while (!found && by > 0) {
            BState s = world_get_state(w, bx, by - 1, bz);
            if (blk_material(s)->blocks_movement) found = 1;
            else { e->posY -= 1.0; by--; }
        }
        if (found) {
            entity_set_position(e, e->posX, e->posY, e->posZ);
            BoxList l = {0};
            world_get_collision_boxes(w, e, e->bb, &l);
            int empty = l.count == 0;
            free(l.boxes);
            if (empty && !world_contains_any_liquid(w, e->bb)) ok = 1;
        }
    }
    if (!ok) {
        entity_set_position(e, ox, oy, oz);
        return 0;
    }
    for (int i = 0; i < 128; i++) {
        double d = (double)i / 127.0;
        float f = (jr_next_float(&e->rand) - 0.5f) * 0.2f, f2 = (jr_next_float(&e->rand) - 0.5f) * 0.2f, f3 = (jr_next_float(&e->rand) - 0.5f) * 0.2f;
        double px = ox + (e->posX - ox) * d + (jr_next_double(&e->rand) - 0.5) * (double)e->width * 2.0;
        double py = oy + (e->posY - oy) * d + jr_next_double(&e->rand) * (double)e->height;
        double pz = oz + (e->posZ - oz) * d + (jr_next_double(&e->rand) - 0.5) * (double)e->width * 2.0;
        world_spawn_particle(w, PT_PORTAL, px, py, pz, f, f2, f3, 0);
    }
    if (e->lv && e->lv->is_mob) nav_clear(e);
    return 1;
}

/* ------------------------------------------------------------------ food / drink */
void entity_food_effects(Entity *player, const ItemStack *food) {
    if (!player || stack_empty(food)) return;
    World *w = player->world;
    switch (food->id) {
    case 322:   /* golden apple */
        if (food->damage > 0) {
            entity_add_potion(player, EFF_REGENERATION, 400, 1, 0, 1);
            entity_add_potion(player, EFF_RESISTANCE, 6000, 0, 0, 1);
            entity_add_potion(player, EFF_FIRE_RESISTANCE, 6000, 0, 0, 1);
            entity_add_potion(player, EFF_ABSORPTION, 2400, 3, 0, 1);
        } else {
            entity_add_potion(player, EFF_REGENERATION, 100, 1, 0, 1);
            entity_add_potion(player, EFF_ABSORPTION, 2400, 0, 0, 1);
        }
        break;
    case 349:   /* fish: pufferfish */
        if (food->damage == 3) {
            entity_add_potion(player, EFF_POISON, 1200, 3, 0, 1);
            entity_add_potion(player, EFF_HUNGER, 300, 2, 0, 1);
            entity_add_potion(player, EFF_NAUSEA, 300, 1, 0, 1);
        }
        break;
    case 365: if (jr_next_float(&w->rand) < 0.3f) entity_add_potion(player, EFF_HUNGER, 600, 0, 0, 1); break;
    case 367: if (jr_next_float(&w->rand) < 0.8f) entity_add_potion(player, EFF_HUNGER, 600, 0, 0, 1); break;
    case 375: if (jr_next_float(&w->rand) < 1.0f) entity_add_potion(player, EFF_POISON, 100, 0, 0, 1); break;
    case 394: if (jr_next_float(&w->rand) < 0.6f) entity_add_potion(player, EFF_POISON, 100, 0, 0, 1); break;
    case 432: { /* chorus fruit (ItemChorusFruit.onItemUseFinish teleport) */
        double ox = player->posX, oy = player->posY, oz = player->posZ;
        for (int i = 0; i < 16; i++) {
            double x = player->posX + (jr_next_double(&player->rand) - 0.5) * 16.0;
            /* World.getActualHeight() - 1: the Nether is 128 tall, every other dimension 256 */
            double y = clampd(player->posY + (double)(jr_next_int_n(&player->rand, 16) - 8), 0.0,
                              (double)((w->dimension == -1 ? 128 : 256) - 1));
            double z = player->posZ + (jr_next_double(&player->rand) - 0.5) * 16.0;
            if (player->riding) entity_dismount(player);
            if (!living_attempt_teleport(player, x, y, z)) continue;
            world_play_sound(w, NULL, ox, oy, oz, "item.chorus_fruit.teleport", SC_PLAYERS, 1.0f, 1.0f);
            entity_play_sound(player, "item.chorus_fruit.teleport", 1.0f, 1.0f);
            break;
        }
        if (player->kind == ENT_PLAYER) player_cooldown_set(player, 432, 20);   /* ItemChorusFruit: 20-tick cooldown */
        break;
    }
    default: break;
    }
}

void entity_potion_drink(Entity *player, const ItemStack *potion) {
    if (!player || stack_empty(potion)) return;
    if (potion->id == 335) { entity_clear_potions(player); return; }
    PotionSpec sp[16];
    int n = potion_effects_from_stack(potion, sp, 16);
    for (int i = 0; i < n; i++) {
        if (POTIONS[sp[i].potion].instant) potion_apply_instant(player, sp[i].potion, sp[i].amplifier, player, player, 1.0);
        else entity_add_potion(player, sp[i].potion, sp[i].duration, sp[i].amplifier, sp[i].ambient, sp[i].particles);
    }
}

/* EntityPotion.onImpact (splash); lingering potions spawn an area effect cloud (mobs_misc.c) */
Entity *area_effect_cloud_from_potion(Entity *potion_entity, const ItemStack *stack);

static int living_filter(Entity *o, void *ctx) { (void)ctx; return entity_is_living(o) && !o->isDead; }

void potion_splash(Entity *pe, const ItemStack *stack, Entity *hit, int lingering) {
    World *w = pe->world;
    Entity *thrower = NULL;
    extern Entity *projectile_thrower(Entity *p);
    thrower = projectile_thrower(pe);
    PotionSpec sp[16];
    int n = potion_effects_from_stack(stack, sp, 16);
    const char *type = stack->tag ? nbt_string(stack->tag, "Potion", "") : "";
    int water = (!strcmp(type, "minecraft:water") || !strcmp(type, "water")) && n == 0;
    if (water) {
        Entity *list[64];
        int c = world_entities_in_aabb(w, NULL, aabb_grow(pe->bb, 4.0, 2.0, 4.0), living_filter, NULL, list, 64);
        for (int i = 0; i < c; i++) {
            if (!(entity_is_type(list[i], "enderman") || entity_is_type(list[i], "blaze"))) continue;
            if (entity_dist_sq(pe, list[i]) < 16.0) entity_attack(list[i], DMG_DROWN, 1.0f);
        }
    } else if (n > 0) {
        if (lingering) {
            area_effect_cloud_from_potion(pe, stack);
        } else {
            Entity *list[128];
            int c = world_entities_in_aabb(w, NULL, aabb_grow(pe->bb, 4.0, 2.0, 4.0), living_filter, NULL, list, 128);
            for (int i = 0; i < c; i++) {
                Entity *t = list[i];
                if (entity_is_type(t, "armor_stand")) continue;
                double d = entity_dist_sq(pe, t);
                if (d >= 16.0) continue;
                double f = 1.0 - sqrt(d) / 4.0;
                if (t == hit) f = 1.0;
                for (int k = 0; k < n; k++) {
                    if (POTIONS[sp[k].potion].instant) potion_apply_instant(t, sp[k].potion, sp[k].amplifier, pe, thrower, f);
                    else {
                        int dur = (int)(f * (double)sp[k].duration + 0.5);
                        if (dur > 20) entity_add_potion(t, sp[k].potion, dur, sp[k].amplifier, sp[k].ambient, sp[k].particles);
                    }
                }
            }
        }
    }
    /* PotionType.hasInstantEffect: the potion TYPE's effects only; CustomPotionEffects do not pick event 2007 */
    PotionSpec tsp[4];
    int tn = potion_type_effects(type, tsp, 4), instant = 0;
    for (int k = 0; k < tn; k++) if (POTIONS[tsp[k].potion].instant) instant = 1;
    world_play_event(w, NULL, instant ? 2007 : 2002, floor_i(pe->posX), floor_i(pe->posY), floor_i(pe->posZ), potion_color_from_stack(stack));
}

int potion_is_instant(int p) {
    if (potion_is_mod(p)) return g_mod_potion_hooks->instant(p);
    return p > 0 && p < EFF_COUNT && POTIONS[p].instant;
}
int potion_id_by_name(const char *n) { return potion_by_name(n); }
