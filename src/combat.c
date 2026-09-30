/* combat.c - DamageSource, CombatRules, EnchantmentHelper (combat subset), EntityPlayer.attackTargetEntityWithCurrentItem,
 * EntityPlayer.interactOn + ItemStack.interactWithEntity, experience (addExperience / xpBarCap) and the per-tick player
 * extras driven by the entity system (potions, attack cooldown, pickups, entity collisions). */
#include "entity_internal.h"
#include "gui.h"    /* i18n / i18n_fmt */
#include "game.h"   /* game_chat (EntityTameable.onDeath owner message) */
#include "net.h"    /* g_net.username: the local player's name */
#include "stats.h"  /* stat.damageDealt */
#include "scoreboard.h"   /* team-formatted display names (commands agent) */
#include "server.h"       /* server_player_name: a served player is not the local one */
#include <float.h>

void player_wake_up(Player *p);
void stack_hit_entity(ItemStack *s, Entity *attacker);

/* ------------------------------------------------------------------ damage sources */
static const struct { int type; const char *name; unsigned flags; float hunger; } SOURCES[] = {
    {DMG_GENERIC, "generic", DS_UNBLOCKABLE, 0.0f},
    {DMG_IN_FIRE, "inFire", DS_FIRE, 0.1f},
    {DMG_ON_FIRE, "onFire", DS_FIRE | DS_UNBLOCKABLE, 0.0f},
    {DMG_LAVA, "lava", DS_FIRE, 0.1f},
    {DMG_FALL, "fall", DS_UNBLOCKABLE, 0.0f},
    {DMG_OUT_OF_WORLD, "outOfWorld", DS_UNBLOCKABLE | DS_CREATIVE, 0.0f},
    {DMG_STARVE, "starve", DS_UNBLOCKABLE | DS_ABSOLUTE, 0.0f},
    {DMG_HOT_FLOOR, "hotFloor", DS_FIRE, 0.1f},
    {DMG_IN_WALL, "inWall", DS_UNBLOCKABLE, 0.0f},
    {DMG_CRAMMING, "cramming", DS_UNBLOCKABLE, 0.0f},
    {DMG_DROWN, "drown", DS_UNBLOCKABLE, 0.0f},
    {DMG_CACTUS, "cactus", 0, 0.1f},
    {DMG_FLY_INTO_WALL, "flyIntoWall", DS_UNBLOCKABLE, 0.0f},
    {DMG_EXPLOSION, "explosion", DS_EXPLOSION | DS_DIFFICULTY_SCALED, 0.1f},
    {DMG_MAGIC, "magic", DS_UNBLOCKABLE | DS_MAGIC, 0.0f},
    {DMG_WITHER, "wither", DS_UNBLOCKABLE, 0.0f},
    {DMG_ANVIL, "anvil", 0, 0.1f},
    {DMG_FALLING_BLOCK, "fallingBlock", 0, 0.1f},
    {DMG_LIGHTNING, "lightningBolt", 0, 0.1f},
    {DMG_DRAGON_BREATH, "dragonBreath", DS_UNBLOCKABLE, 0.0f},
    {DMG_FIREWORKS, "fireworks", DS_EXPLOSION, 0.1f},
};

DamageSource ds_generic(int type) {
    DamageSource s = {DMG_GENERIC, "generic", NULL, NULL, DS_UNBLOCKABLE, 0.0f};
    for (size_t i = 0; i < sizeof SOURCES / sizeof SOURCES[0]; i++)
        if (SOURCES[i].type == type) { s.type = type; s.name = SOURCES[i].name; s.flags = SOURCES[i].flags; s.hunger = SOURCES[i].hunger; return s; }
    s.type = type;
    return s;
}

/* EntityDamageSource.isDifficultyScaled (inherited unchanged by EntityDamageSourceIndirect): the damageSourceEntity
 * - the attacker, or for indirect sources the IMMEDIATE entity (arrow, snowball, fireball, potion, fangs, spit) - is an
 * EntityLivingBase and not a player. It replaces the setDifficultyScaled() flag, so "explosion.player" from a player
 * is not scaled either. Only mobs hitting directly, guardian beams (immediate = the guardian), mob thorns and mob
 * explosions are scaled; projectiles never are. */
static int scaled_by(Entity *src) { return src && src->kind != ENT_PLAYER && entity_is_living(src); }

DamageSource ds_mob(Entity *mob) {
    DamageSource s = {DMG_MOB, "mob", mob, mob, 0, 0.1f};
    if (scaled_by(mob)) s.flags |= DS_DIFFICULTY_SCALED;
    return s;
}
DamageSource ds_player(Entity *player) { DamageSource s = {DMG_PLAYER, "player", player, player, 0, 0.1f}; return s; }
DamageSource ds_arrow(Entity *arrow, Entity *shooter) {
    DamageSource s = {DMG_ARROW, "arrow", arrow, shooter, DS_PROJECTILE, 0.1f};
    if (scaled_by(arrow)) s.flags |= DS_DIFFICULTY_SCALED;   /* never: the arrow is not living */
    return s;
}
DamageSource ds_thrown(Entity *p, Entity *thrower) {
    DamageSource s = {DMG_THROWN, "thrown", p, thrower, DS_PROJECTILE, 0.1f};
    if (scaled_by(p)) s.flags |= DS_DIFFICULTY_SCALED;
    return s;
}
DamageSource ds_fireball(Entity *f, Entity *shooter) {
    DamageSource s = {DMG_FIREBALL, shooter ? "fireball" : "onFire", f, shooter, DS_FIRE | DS_PROJECTILE, 0.1f};
    if (scaled_by(f)) s.flags |= DS_DIFFICULTY_SCALED;
    return s;
}
DamageSource ds_indirect_magic(Entity *immediate, Entity *source) {
    DamageSource s = {DMG_INDIRECT_MAGIC, "indirectMagic", immediate, source, DS_UNBLOCKABLE | DS_MAGIC, 0.0f};
    if (scaled_by(immediate)) s.flags |= DS_DIFFICULTY_SCALED;   /* guardian beam: causeIndirectMagicDamage(guardian, guardian) */
    return s;
}
DamageSource ds_explosion(Entity *exploder) {
    DamageSource s = {DMG_EXPLOSION, "explosion", exploder, exploder, DS_EXPLOSION | DS_DIFFICULTY_SCALED, 0.1f};
    if (exploder && entity_is_living(exploder)) {
        s.name = "explosion.player"; s.type = DMG_EXPLOSION_PLAYER;
        if (!scaled_by(exploder)) s.flags &= ~(unsigned)DS_DIFFICULTY_SCALED;
    }
    return s;
}

int ds_is_fire(const DamageSource *s) { return (s->flags & DS_FIRE) != 0; }
/* DamageSource.isCreativePlayer: the true source is a player in creative mode */
int ds_is_creative_player(const DamageSource *s) {
    return s && s->source && s->source->kind == ENT_PLAYER && s->source->player && s->source->player->is_creative;
}
/* Entity.isEntityInvulnerable(source): Invulnerable, except to the void and to creative players (audit: creative
 * players were blocked too) */
int entity_invulnerable_to(const Entity *e, const DamageSource *s) {
    return e->invulnerable && s->type != DMG_OUT_OF_WORLD && !ds_is_creative_player(s);
}

/* ------------------------------------------------------------------ CombatRules */
float combat_damage_after_absorb(float damage, float armor, float toughness) {
    float f = 2.0f + toughness / 4.0f;
    float f3 = clampf(armor - damage / f, armor * 0.2f, 20.0f);
    return damage * (1.0f - f3 / 25.0f);
}

float combat_damage_after_magic_absorb(float damage, float mods) {
    float f = clampf(mods, 0.0f, 20.0f);
    return damage * (1.0f - f / 25.0f);
}

/* ------------------------------------------------------------------ EnchantmentHelper subset */
int ench_level(const ItemStack *s, int id) {
    if (stack_empty(s) || !s->tag) return 0;
    const Nbt *l = nbt_get(s->tag, "ench");
    if (!l || l->type != TAG_LIST) return 0;
    for (int i = 0; i < l->count; i++) {
        const Nbt *c = l->children[i];
        if (c->type == TAG_COMPOUND && (int)nbt_int(c, "id", -1) == id) return (int)nbt_int(c, "lvl", 0);
    }
    return 0;
}

int ench_max_level_armor(Entity *e, int id) {
    int m = 0;
    for (int s = EQ_FEET; s <= EQ_HEAD; s++) {
        int l = ench_level(entity_equipment(e, s), id);
        if (l > m) m = l;
    }
    return m;
}

int ench_max_level_held(Entity *e, int id) {
    /* weapon enchantments apply to the main hand (Enchantment slot MAINHAND) */
    return ench_level(entity_equipment(e, EQ_MAINHAND), id);
}

/* EnchantmentProtection.calcModifierDamage (1.12): Protection L, Fire Protection 2L against fire, Feather Falling 3L
 * against DamageSource.FALL, Blast and Projectile Protection 2L against explosions / projectiles; 0 for sources that
 * harm creative players (the void). Every other enchantment contributes 0. */
static int protection_calc(int ench, int level, const DamageSource *s) {
    if (s->flags & DS_CREATIVE) return 0;
    switch (ench) {
    case 0: return level;
    case 1: return ds_is_fire(s) ? level * 2 : 0;
    case 2: return s->type == DMG_FALL ? level * 3 : 0;
    case 3: return (s->flags & DS_EXPLOSION) ? level * 2 : 0;
    case 4: return (s->flags & DS_PROJECTILE) ? level * 2 : 0;
    default: return 0;
    }
}

/* EnchantmentHelper.getEnchantmentModifierDamage over the armour slots: every entry of each stack's "ench" list in
 * NBT order ("id" and "lvl" read as shorts), so a repeated entry counts twice as in vanilla. The caller applies
 * CombatRules.getDamageAfterMagicAbsorb (sum clamped to 0..20, damage * (1 - f / 25), no random factor). */
int ench_protection_modifier(Entity *e, const DamageSource *s) {
    int n = 0;
    for (int slot = EQ_FEET; slot <= EQ_HEAD; slot++) {
        const ItemStack *st = entity_equipment(e, slot);
        if (stack_empty(st) || !st->tag) continue;
        const Nbt *l = nbt_get(st->tag, "ench");
        if (!l || l->type != TAG_LIST) continue;
        for (int i = 0; i < l->count; i++) {
            const Nbt *c = l->children[i];
            if (c->type != TAG_COMPOUND) continue;
            int id = (int16_t)nbt_int(c, "id", 0), lvl = (int16_t)nbt_int(c, "lvl", 0);
            n += protection_calc(id, lvl, s);
        }
    }
    return n;
}

float ench_modifier_for_creature(const ItemStack *s, int attr) {
    float f = 0.0f;
    int sharp = ench_level(s, 16), smite = ench_level(s, 17), bane = ench_level(s, 18);
    if (sharp > 0) f += 1.0f + (float)(sharp - 1 > 0 ? sharp - 1 : 0) * 0.5f;
    if (smite > 0 && attr == CREATURE_UNDEAD) f += (float)smite * 2.5f;
    if (bane > 0 && attr == CREATURE_ARTHROPOD) f += (float)bane * 2.5f;
    return f;
}

int ench_fire_time(Entity *e, int ticks) {
    int l = ench_max_level_armor(e, 1);
    if (l > 0) ticks -= floor_i((float)ticks * (float)l * 0.15f);
    return ticks;
}

double ench_blast_reduction(Entity *e, double amount) {
    int l = ench_max_level_armor(e, 3);
    if (l > 0) amount -= (double)floor_i(amount * (double)((float)l * 0.15f));
    return amount;
}

/* EnchantmentThorns.onUserHurt: one roll per enchanted stack; the piece that takes the durability hit is picked at
 * random among the ENCHANTED ARMOUR pieces (Enchantment.getEntityEquipment for an ARMOR-type enchantment), which is
 * not necessarily the stack whose level was rolled. */
static void thorns_roll(Entity *victim, Entity *attacker, int level) {
    JRandom *r = &victim->rand;
    int armour[4], n = 0;
    for (int slot = EQ_FEET; slot <= EQ_HEAD; slot++) if (ench_level(living_slot(victim, slot), 7) > 0) armour[n++] = slot;
    ItemStack *pick = n > 0 ? living_slot(victim, armour[jr_next_int_n(r, n)]) : NULL;
    if (jr_next_float(r) < 0.15f * (float)level) {
        if (attacker) {
            DamageSource s = {DMG_THORNS, "thorns", victim, victim, DS_THORNS | DS_MAGIC, 0.1f};
            if (scaled_by(victim)) s.flags |= DS_DIFFICULTY_SCALED;   /* EntityDamageSource("thorns", wearer) */
            float dmg = level > 10 ? (float)(level - 10) : (float)(1 + jr_next_int_n(r, 4));
            entity_attack_from(attacker, &s, dmg);
        }
        if (pick) stack_damage_item(pick, 3, victim);
    } else if (pick) {
        stack_damage_item(pick, 1, victim);
    }
    if (pick && pick->count <= 0) { stack_free(pick); memset(pick, 0, sizeof *pick); }
}

/* EnchantmentHelper.applyThornEnchantments: every stack of getEquipmentAndArmor() rolls, and when the attacker is a
 * player the main hand rolls a second time. */
void combat_apply_thorns(Entity *victim, Entity *attacker) {
    if (!victim || !entity_is_living(victim)) return;
    for (int slot = EQ_MAINHAND; slot <= EQ_HEAD; slot++) {
        int level = ench_level(living_slot(victim, slot), 7);
        if (level > 0) thorns_roll(victim, attacker, level);
    }
    if (attacker && attacker->kind == ENT_PLAYER) {
        int level = ench_level(living_slot(victim, EQ_MAINHAND), 7);
        if (level > 0) thorns_roll(victim, attacker, level);
    }
}

/* ------------------------------------------------------------------ CombatTracker / death messages
 * net.minecraft.util.CombatTracker + CombatEntry + DamageSource / EntityDamageSource / EntityDamageSourceIndirect
 * .getDeathMessage. Entries snapshot the display names of the sources when the damage is taken (vanilla keeps entity
 * references and reads the names when the message is built; the names cannot change in between except by renaming). */
#define CT_MAX 64
enum { DSK_PLAIN, DSK_ENTITY, DSK_INDIRECT };

typedef struct {
    int type, kind;
    char dmg_name[32];
    int has_src, src_living, src_player, src_id;
    char src_name[96];      /* getTrueSource().getDisplayName() */
    char src_item[112];     /* "[name]" of the true source's custom-named main-hand item, or "" */
    char imm_name[96];      /* getImmediateSource() (EntityDamageSource: the attacker itself) */
    float health, damage, fall_distance;
    char fall_suffix[8];    /* "" == null */
} CombatEntry;

typedef struct CombatTracker {
    CombatEntry e[CT_MAX]; int n;
    int last_damage_time, combat_start, combat_end, in_combat, taking_damage;
    char death_msg[512]; int has_death_msg;
    int death_attacker_id;  /* getAttackingEntity at onDeath (commands agent, scoreboard kill criteria) */
} CombatTracker;

static char g_player_name[64];
void combat_set_player_name(const char *name) { snprintf(g_player_name, sizeof g_player_name, "%s", name ? name : ""); }
static const char *local_player_name(void) {
    if (g_player_name[0]) return g_player_name;
    return g_net.username[0] ? g_net.username : "Player";
}

/* EntityPlayer.getName (the profile name). With a server running there is more than one player and
 * local_player_name() is only ever the host's, so EntityPlayerMP's own GameProfile name comes first - without it
 * every death message, /say and /me on a LAN world or a dedicated server named the host. */
const char *entity_player_name(const Entity *e) {
    if (e && e->kind == ENT_PLAYER && e->custom_name && e->custom_name[0]) return e->custom_name;
    const char *sv = server_player_name(e);
    return sv ? sv : local_player_name();
}

static CombatTracker *tracker(Entity *e) {
    Living *lv = entity_living(e);
    if (!lv->combat) lv->combat = xcalloc(1, sizeof *lv->combat);
    return lv->combat;
}

/* Entity.getDisplayName (text only) */
/* commands agent: ScorePlayerTeam.formatPlayerName(getTeam(), getName()) through the scoreboard (scoreboard.c) */
static void team_name(Entity *e, const char *name, char *out, size_t n) { sb_display_name(e, name, out, n); }
void entity_display_name(Entity *e, char *out, size_t n) {
    if (!e) { snprintf(out, n, "%s", i18n("entity.generic.name")); return; }
    if (e->kind == ENT_PLAYER) { team_name(e, entity_player_name(e), out, n); return; }
    if (e->custom_name && e->custom_name[0]) { team_name(e, e->custom_name, out, n); return; }
    if (entity_is_type(e, "villager")) {
        /* EntityVillager.getDisplayName: the career name */
        static const char *const CAREERS[6][4] = {
            {"farmer", "fisherman", "shepherd", "fletcher"}, {"librarian", "cartographer", NULL, NULL}, {"cleric", NULL, NULL, NULL},
            {"armor", "weapon", "tool", NULL}, {"butcher", "leather", NULL, NULL}, {"nitwit", NULL, NULL, NULL}};
        int prof = entity_get_int(e, "villager.profession", 0), career = entity_get_int(e, "villager.career", 0);
        const char *c = NULL;
        if (prof >= 0 && prof < 6) {
            if (prof == 2 || prof == 5) c = CAREERS[prof][0];
            else if (career >= 1 && career <= 4) c = CAREERS[prof][career - 1];
        }
        char key[64];
        if (c) {
            /* the career component takes the team colour as its style (commands agent) */
            SbTeam *t = sb_entity_team(e);
            snprintf(key, sizeof key, "entity.Villager.%s", c);
            if (t) snprintf(out, n, "\xC2\xA7%c%s\xC2\xA7" "r", sb_formatting_code(t->color), i18n(key));
            else snprintf(out, n, "%s", i18n(key));
            return;
        }
        team_name(e, i18n("entity.Villager.name"), out, n);
        return;
    }
    /* EntityOcelot.getName: a tamed ocelot is a "Cat" */
    if (entity_is_type(e, "ocelot") && e->lv && e->lv->tamed) { team_name(e, i18n("entity.Cat.name"), out, n); return; }
    char key[96];
    if (e->type && e->type->old_name && !(e->type->flags & ETF_UNKNOWN)) snprintf(key, sizeof key, "entity.%s.name", e->type->old_name);
    else snprintf(key, sizeof key, "entity.generic.name");
    team_name(e, i18n(key), out, n);
}

/* ItemStack.getTextComponent for a stack with hasDisplayName(): "[" + name + "]"; "" when not custom-named */
static void held_item_text(Entity *holder, char *out, size_t n) {
    out[0] = 0;
    if (!holder || !entity_is_living(holder)) return;
    const ItemStack *st = living_slot(holder, EQ_MAINHAND);
    if (stack_empty(st) || !st->tag) return;
    const Nbt *disp = nbt_get(st->tag, "display");
    const char *name = disp ? nbt_string(disp, "Name", NULL) : NULL;
    if (name && nbt_get(disp, "Name")->type == TAG_STRING) snprintf(out, n, "[%s]", name);
}

static int source_kind(const DamageSource *s) {
    switch (s->type) {
    case DMG_MOB: case DMG_PLAYER: case DMG_THORNS: case DMG_EXPLOSION_PLAYER: return s->source ? DSK_ENTITY : DSK_PLAIN;
    case DMG_ARROW: case DMG_THROWN: case DMG_FIREBALL: case DMG_INDIRECT_MAGIC: case DMG_SPIT: return DSK_INDIRECT;
    default: break;
    }
    if (s->immediate && s->source && s->immediate != s->source) return DSK_INDIRECT;
    if (s->source && entity_is_living(s->source) && (!s->immediate || s->immediate == s->source) && !strcmp(s->name ? s->name : "", "mob")) return DSK_ENTITY;
    return DSK_PLAIN;
}

/* CombatTracker.reset */
static void tracker_reset(Entity *e, CombatTracker *t) {
    int limit = t->in_combat ? 300 : 100;
    if (t->taking_damage && (!entity_is_alive(e) || e->ticksExisted - t->last_damage_time > limit)) {
        t->taking_damage = 0;
        t->in_combat = 0;
        t->combat_end = e->ticksExisted;
        t->n = 0;
    }
}

/* EntityLivingBase.onUpdate: getCombatTracker().reset() every 20 ticks */
void combat_tracker_tick(Entity *e) {
    if (!e || !e->lv || !e->lv->combat) return;
    if (e->ticksExisted % 20 == 0) tracker_reset(e, e->lv->combat);
}

/* CombatTracker.trackDamage (called from damageEntity just before the health is lowered) */
void combat_track_damage(Entity *e, const DamageSource *s, float health, float amount) {
    CombatTracker *t = tracker(e);
    tracker_reset(e, t);
    if (t->n >= CT_MAX) { memmove(&t->e[0], &t->e[1], sizeof(CombatEntry) * (CT_MAX - 1)); t->n--; }
    CombatEntry *c = &t->e[t->n++];
    memset(c, 0, sizeof *c);
    c->type = s->type;
    c->kind = source_kind(s);
    snprintf(c->dmg_name, sizeof c->dmg_name, "%s", s->name ? s->name : "generic");
    Entity *src = c->kind == DSK_PLAIN ? NULL : s->source;
    /* EntityDamageSourceIndirect: getTrueSource() is the indirect entity (may be null), getImmediateSource() the projectile */
    if (c->kind == DSK_INDIRECT) {
        Entity *imm = s->immediate ? s->immediate : s->source;
        entity_display_name(imm, c->imm_name, sizeof c->imm_name);
    } else if (c->kind == DSK_ENTITY) {
        entity_display_name(s->source, c->imm_name, sizeof c->imm_name);
    }
    if (src) {
        c->has_src = 1;
        c->src_living = entity_is_living(src);
        c->src_player = src->kind == ENT_PLAYER;
        c->src_id = src->id;
        entity_display_name(src, c->src_name, sizeof c->src_name);
        held_item_text(src, c->src_item, sizeof c->src_item);
    }
    c->health = health;
    c->damage = amount;
    c->fall_distance = e->fallDistance;
    /* calculateFallSuffix */
    if (entity_is_on_ladder(e)) {
        int id = BS_ID(world_get_state(e->world, floor_i(e->posX), floor_i(e->bb.minY), floor_i(e->posZ)));
        if (id == ID_LADDER) snprintf(c->fall_suffix, sizeof c->fall_suffix, "ladder");
        else if (id == 106) snprintf(c->fall_suffix, sizeof c->fall_suffix, "vines");
    } else if (e->inWater) {
        snprintf(c->fall_suffix, sizeof c->fall_suffix, "water");
    }
    t->last_damage_time = e->ticksExisted;
    t->taking_damage = 1;
    if (c->src_living && !t->in_combat && entity_is_alive(e)) {
        t->in_combat = 1;
        t->combat_end = t->combat_start = e->ticksExisted;
    }
}

static float entry_damage_amount(const CombatEntry *c) { return c->type == DMG_OUT_OF_WORLD ? FLT_MAX : c->fall_distance; }
static int entry_is_fall_or_void(const CombatEntry *c) { return c->type == DMG_FALL || c->type == DMG_OUT_OF_WORLD; }

/* CombatTracker.getBestCombatEntry */
static const CombatEntry *best_entry(const CombatTracker *t) {
    const CombatEntry *fall = NULL, *suffix = NULL;
    float f = 0.0f, f2 = 0.0f;
    for (int i = 0; i < t->n; i++) {
        const CombatEntry *c = &t->e[i], *prev = i > 0 ? &t->e[i - 1] : NULL;
        if (entry_is_fall_or_void(c) && entry_damage_amount(c) > 0.0f && (!fall || entry_damage_amount(c) > f2)) {
            fall = i > 0 ? prev : c;
            f2 = entry_damage_amount(c);
        }
        if (!c->fall_suffix[0] || (suffix && !(c->damage > f))) continue;
        suffix = c;
        f = c->damage;
    }
    if (f2 > 5.0f && fall) return fall;
    if (f > 5.0f && suffix) return suffix;
    return NULL;
}

/* CombatTracker.getBestAttacker: the living source that dealt the most, unless a player dealt at least a third of that */
static const CombatEntry *best_attacker(const CombatTracker *t) {
    const CombatEntry *living = NULL, *player = NULL;
    float f = 0.0f, f2 = 0.0f;
    for (int i = 0; i < t->n; i++) {
        const CombatEntry *c = &t->e[i];
        if (c->src_player && (!player || c->damage > f2)) { f2 = c->damage; player = c; }
        if (!c->src_living || (living && !(c->damage > f))) continue;
        f = c->damage;
        living = c;
    }
    if (player && f2 >= f / 3.0f) return player;
    return living;
}

static int can_translate(const char *key) { return strcmp(i18n(key), key) != 0; }
#define FMT(key, a, b, c) i18n_fmt(key, a, b, c, NULL, NULL, NULL, NULL, NULL)

/* DamageSource.getDeathMessage family for one entry */
static void source_death_message(Entity *victim, const CombatTracker *t, const CombatEntry *c, char *out, size_t n) {
    char vname[96], key[96], key2[112];
    entity_display_name(victim, vname, sizeof vname);
    snprintf(key, sizeof key, "death.attack.%s", c->dmg_name);
    if (c->kind == DSK_PLAIN) {
        /* getAttackingEntity(): best attacker, else attackingPlayer, else revenge target */
        char aname[96] = "";
        const CombatEntry *ba = best_attacker(t);
        Living *lv = victim->lv;
        if (ba) snprintf(aname, sizeof aname, "%s", ba->src_name);
        else if (lv && lv->attacking_player) entity_display_name(lv->attacking_player, aname, sizeof aname);
        else if (lv && lv->revenge_target) entity_display_name(lv->revenge_target, aname, sizeof aname);
        snprintf(key2, sizeof key2, "%s.player", key);
        if (aname[0] && can_translate(key2)) snprintf(out, n, "%s", FMT(key2, vname, aname, NULL));
        else snprintf(out, n, "%s", FMT(key, vname, NULL, NULL));
        return;
    }
    /* EntityDamageSource: (victim, attacker[, item]); Indirect: (victim, indirect ?: projectile[, item]) */
    const char *who = c->has_src ? c->src_name : c->imm_name;
    snprintf(key2, sizeof key2, "%s.item", key);
    if (c->has_src && c->src_item[0] && can_translate(key2)) snprintf(out, n, "%s", FMT(key2, vname, who, c->src_item));
    else snprintf(out, n, "%s", FMT(key, vname, who, NULL));
}

/* CombatTracker.getDeathMessage */
static void build_death_message(Entity *e, const CombatTracker *t, char *out, size_t n) {
    char vname[96];
    entity_display_name(e, vname, sizeof vname);
    if (!t || t->n == 0) { snprintf(out, n, "%s", FMT("death.attack.generic", vname, NULL, NULL)); return; }
    const CombatEntry *best = best_entry(t), *last = &t->e[t->n - 1];
    const char *last_name = last->has_src ? last->src_name : NULL;
    if (best && last->type == DMG_FALL) {
        const char *best_name = best->has_src ? best->src_name : NULL;
        char key[64];
        if (entry_is_fall_or_void(best)) {
            snprintf(key, sizeof key, "death.fell.accident.%s", best->fall_suffix[0] ? best->fall_suffix : "generic");
            snprintf(out, n, "%s", FMT(key, vname, NULL, NULL));
        } else if (best_name && !(last_name && !strcmp(best_name, last_name))) {
            if (best->src_item[0]) snprintf(out, n, "%s", FMT("death.fell.assist.item", vname, best_name, best->src_item));
            else snprintf(out, n, "%s", FMT("death.fell.assist", vname, best_name, NULL));
        } else if (last_name) {
            if (last->src_item[0]) snprintf(out, n, "%s", FMT("death.fell.finish.item", vname, last_name, last->src_item));
            else snprintf(out, n, "%s", FMT("death.fell.finish", vname, last_name, NULL));
        } else {
            snprintf(out, n, "%s", FMT("death.fell.killer", vname, NULL, NULL));
        }
        return;
    }
    source_death_message(e, t, last, out, n);
}
#undef FMT

/* Snapshot the message at the moment of death (onDeath resets the tracker right after vanilla sends it); tamed pets
 * tell their owner (EntityTameable.onDeath, gated by showDeathMessages). */
/* EntityLivingBase.getAttackingEntity: the best attacker, else attackingPlayer, else the revenge target (commands agent:
 * the scoreboard kill criteria; a best attacker that is no longer in the world falls through to the others) */
Entity *combat_attacking_entity(Entity *e) {
    if (!e || !e->lv) return NULL;
    const CombatTracker *t = e->lv->combat;
    const CombatEntry *ba = t ? best_attacker(t) : NULL;
    Entity *a = ba && e->world ? world_entity_by_id(e->world, ba->src_id) : NULL;
    if (a) return a;
    if (e->lv->attacking_player) return e->lv->attacking_player;
    return e->lv->revenge_target;
}
/* getAttackingEntity as it was when onDeath ran (before the tracker reset) */
Entity *combat_death_attacker(Entity *e) {
    if (!e || !e->lv || !e->lv->combat) return NULL;
    int id = e->lv->combat->death_attacker_id;
    return id && e->world ? world_entity_by_id(e->world, id) : NULL;
}

void combat_on_death(Entity *e) {
    if (!e || !e->lv) return;
    CombatTracker *t = tracker(e);
    Entity *attacker = combat_attacking_entity(e);
    t->death_attacker_id = attacker ? attacker->id : 0;
    build_death_message(e, t, t->death_msg, sizeof t->death_msg);
    t->has_death_msg = 1;
    if (e->kind != ENT_PLAYER && e->lv->tamed && e->lv->has_owner && e->world && gamerule_bool(e->world, "showDeathMessages", 1)) {
        Entity *owner = tameable_owner(e);
        Game *g = (Game *)e->world->game;
        int server_send_player_message(Entity *player, const char *text);   /* server_players.c */
        if (owner && owner->kind == ENT_PLAYER && !server_send_player_message(owner, t->death_msg) && g)
            game_chat(g, "%s", t->death_msg);
    }
    t->n = 0;
    t->taking_damage = 0;
    t->in_combat = 0;
    t->combat_end = e->ticksExisted;
}

void entity_death_message(Entity *e, char *out, size_t n) {
    if (!out || n == 0) return;
    out[0] = 0;
    if (!e) return;
    CombatTracker *t = e->lv ? e->lv->combat : NULL;
    if (t && t->has_death_msg) { snprintf(out, n, "%s", t->death_msg); return; }
    build_death_message(e, t, out, n);
}

/* respawn / totem: forget the snapshot */
void combat_clear_death_message(Entity *e) { if (e && e->lv && e->lv->combat) e->lv->combat->has_death_msg = 0; }

/* ------------------------------------------------------------------ CooldownTracker */
static int cooldown_find(const Living *lv, int item) {
    for (int i = 0; i < lv->cooldown_count; i++) if (lv->cooldowns[i].item == item) return i;
    return -1;
}

float player_cooldown_fraction(Entity *player, int item_id, float partial) {
    if (!player || !player->lv) return 0.0f;
    const Living *lv = player->lv;
    int i = cooldown_find(lv, item_id);
    if (i < 0) return 0.0f;
    float f2 = (float)(lv->cooldowns[i].expire - lv->cooldowns[i].create);
    float f3 = (float)lv->cooldowns[i].expire - ((float)lv->cooldown_ticks + partial);
    return clampf(f3 / f2, 0.0f, 1.0f);
}

int player_cooldown_active(Entity *player, int item_id) { return player_cooldown_fraction(player, item_id, 0.0f) > 0.0f; }

void (*g_cooldown_hook)(Entity *player, int item, int ticks);

void player_cooldown_set(Entity *player, int item_id, int ticks) {
    if (!player || item_id <= 0) return;
    if (g_cooldown_hook && player->world && !player->world->is_remote) g_cooldown_hook(player, item_id, ticks);
    Living *lv = entity_living(player);
    int i = cooldown_find(lv, item_id);
    if (i < 0) {
        if (lv->cooldown_count >= (int)(sizeof lv->cooldowns / sizeof lv->cooldowns[0])) return;
        i = lv->cooldown_count++;
    }
    lv->cooldowns[i].item = item_id;
    lv->cooldowns[i].create = lv->cooldown_ticks;
    lv->cooldowns[i].expire = lv->cooldown_ticks + ticks;
}

void player_cooldown_remove(Entity *player, int item_id) {
    if (!player || !player->lv) return;
    Living *lv = player->lv;
    int i = cooldown_find(lv, item_id);
    if (i < 0) return;
    lv->cooldowns[i] = lv->cooldowns[--lv->cooldown_count];
    if (g_cooldown_hook && player->world && !player->world->is_remote) g_cooldown_hook(player, item_id, 0);
}

/* CooldownTracker.tick (EntityPlayer.onUpdate) */
static void cooldown_tick(Entity *player) {
    Living *lv = entity_living(player);
    lv->cooldown_ticks++;
    for (int i = 0; i < lv->cooldown_count; i++) {
        if (lv->cooldowns[i].expire > lv->cooldown_ticks) continue;
        lv->cooldowns[i--] = lv->cooldowns[--lv->cooldown_count];
    }
}

/* EntityPlayer.disableShield(forced): 25% + 5% per Efficiency level of the PLAYER (vanilla reads the wrong entity),
 * +75% when forced; lowers the shield and starts a 100-tick cooldown. */
void player_disable_shield(Entity *player, int forced) {
    Player *p = entity_player(player);
    if (!p) return;
    float f = 0.25f + (float)ench_max_level_held(player, 32) * 0.05f;
    if (forced) f += 0.75f;
    if (!(jr_next_float(&player->rand) < f)) return;
    extern void player_stop_active_hand(Player *p);
    player_cooldown_set(player, 442, 100);
    player_stop_active_hand(p);
    entity_play_sound(player, "item.shield.break", 0.8f, 0.8f + jr_next_float(&player->world->rand) * 0.4f);   /* state 30 */
}

/* ------------------------------------------------------------------ adventure mode (CanDestroy / CanPlaceOn) */
/* [blocks] Block.getBlockFromName: new ResourceLocation(name) (lower-cased, namespace minecraft when absent) when
 * registered, else Integer.parseInt(name) through the defaulted registry (an unknown id is air), else null */
static const Block *block_from_name_java(const char *name) {
    char buf[256];
    int n = 0;
    for (; name[n] && n < 255; n++) buf[n] = (char)(name[n] >= 'A' && name[n] <= 'Z' ? name[n] - 'A' + 'a' : name[n]);
    buf[n] = 0;
    const char *colon = strchr(buf, ':');
    if (!colon || (colon - buf == 9 && !strncmp(buf, "minecraft", 9))) {
        const Block *b = block_by_name(colon ? colon + 1 : buf);
        if (b) return b;
    }
    const char *p = name;                                 /* Integer.parseInt on the original text */
    if (*p == '-' || *p == '+') p++;
    if (!*p) return NULL;
    long long v = 0;
    for (; *p; p++) {
        if (*p < '0' || *p > '9') return NULL;
        v = v * 10 + (*p - '0');
        if (v > 2147483648LL) return NULL;
    }
    if (name[0] == '-') v = -v;
    if (v > 2147483647LL) return NULL;
    return v >= 0 && v < 4096 && BLOCKS[v] ? BLOCKS[v] : block_by_id(0);
}

/* ItemStack.canDestroy / canPlaceOn: the stack's tag list of block names (Block.getBlockFromName) contains the block */
static int stack_lists_block(const ItemStack *st, const char *key, const Block *b) {
    if (stack_empty(st) || !st->tag || !b) return 0;
    const Nbt *l = nbt_get(st->tag, key);
    if (!l || l->type != TAG_LIST) return 0;
    for (int i = 0; i < l->count; i++) {
        const Nbt *s = l->children[i];
        if (s->type != TAG_STRING || !s->str) continue;
        if (block_from_name_java(s->str) == b) return 1;
    }
    return 0;
}

int player_stack_can_destroy(const ItemStack *st, const Block *b) { return stack_lists_block(st, "CanDestroy", b); }
int player_stack_can_place_on(const ItemStack *st, const Block *b) { return stack_lists_block(st, "CanPlaceOn", b); }

/* PlayerControllerMP.clickBlock / onPlayerDestroyBlock gate: with hasLimitedInteractions (adventure, spectator) and no
 * allowEdit, digging needs a main-hand stack whose CanDestroy lists the block. */
int player_can_destroy_block(Entity *player, int x, int y, int z) {
    Player *p = entity_player(player);
    if (!p) return 1;
    if (p->game_type == 3) return 0;
    if (p->game_type != 2 || p->allow_edit) return 1;
    const ItemStack *held = &p->main[p->current_item];
    if (stack_empty(held)) return 0;
    return player_stack_can_destroy(held, bs_block(world_get_state(player->world, x, y, z)));
}

/* EntityPlayer.canPlayerEdit(pos, facing, stack): pos is the block being placed / edited, the support block is
 * pos.offset(facing.getOpposite()) and must be listed in the stack's CanPlaceOn (canEditBlocks() is false for every
 * vanilla item). */
int player_can_edit(Entity *player, int x, int y, int z, int face, const ItemStack *st) {
    Player *p = entity_player(player);
    if (!p || p->allow_edit) return 1;
    if (stack_empty(st)) return 0;
    Facing o = FACE_OPPOSITE[face];
    return player_stack_can_place_on(st, bs_block(world_get_state(player->world, x + FACE_DX[o], y + FACE_DY[o], z + FACE_DZ[o])));
}

/* ------------------------------------------------------------------ experience */
int player_xp_bar_cap(const Player *p) {
    if (p->xp_level >= 30) return 112 + (p->xp_level - 30) * 9;
    if (p->xp_level >= 15) return 37 + (p->xp_level - 15) * 5;
    return 7 + p->xp_level * 2;
}

static void add_experience_level(Player *p, int n) {
    p->xp_level += n;
    if (p->xp_level < 0) { p->xp_level = 0; p->xp = 0.0f; p->xp_total = 0; }
    if (n > 0 && p->xp_level % 5 == 0 && (float)p->last_xp_sound < (float)p->e.ticksExisted - 100.0f) {
        float f = p->xp_level > 30 ? 1.0f : (float)p->xp_level / 30.0f;
        world_play_sound(p->e.world, NULL, p->e.posX, p->e.posY, p->e.posZ, "entity.player.levelup", SC_PLAYERS, f * 0.75f, 1.0f);
        p->last_xp_sound = p->e.ticksExisted;
    }
}

void player_add_experience(Player *p, int n) {
    p->score += n;
    int room = 0x7fffffff - p->xp_total;
    if (n > room) n = room;
    p->xp += (float)n / (float)player_xp_bar_cap(p);
    p->xp_total += n;
    while (p->xp >= 1.0f) {
        p->xp = (p->xp - 1.0f) * (float)player_xp_bar_cap(p);
        add_experience_level(p, 1);
        p->xp /= (float)player_xp_bar_cap(p);
    }
}

void player_add_exhaustion(Player *p, float f) {
    if (p->disable_damage) return;
    p->food.exhaustion = f + p->food.exhaustion < 40.0f ? p->food.exhaustion + f : 40.0f;
}

void entity_add_exhaustion(Entity *e, float f) { if (e->kind == ENT_PLAYER && e->player) player_add_exhaustion(e->player, f); }

/* ------------------------------------------------------------------ attack */
float player_attack_strength(Player *p, float partial) {
    double speed = entity_attribute(&p->e, ATTR_ATTACK_SPEED);
    float period = (float)(1.0 / speed * 20.0);
    return clampf(((float)p->ticks_since_last_swing + partial) / period, 0.0f, 1.0f);
}

void player_reset_attack_cooldown(Player *p) { p->ticks_since_last_swing = 0; }

void particles_emit_at_entity(World *w, Entity *e, int type, int lifetime);   /* particles.c */

/* EntityPlayer.onCriticalHit / onEnchantmentCritical -> SPacketAnimation(4 / 5) -> ParticleManager.emitParticleAtEntity:
 * a 3-tick ParticleEmitter on the client (its own random, not the world's) (rendering) */
static void spawn_crit_particles(World *w, Entity *target, int type) {
    particles_emit_at_entity(w, target, type, 3);
}

static int can_be_attacked_with_item(Entity *t) {
    if (t->kind == ENT_PLAYER) return 1;
    const EntityVT *vt = entity_vt(t);
    if (vt->can_be_attacked_with_item) return vt->can_be_attacked_with_item(t);
    return !(t->kind == ENT_ITEM || t->kind == ENT_XP_ORB || t->kind == ENT_ARROW || t->kind == ENT_PROJECTILE);
}

static int sweep_filter(Entity *o, void *ctx) { (void)ctx; return entity_is_living(o); }

void player_attack_entity(Player *p, Entity *target) {
    Entity *e = &p->e;
    World *w = e->world;
    if (!target || p->game_type == 3) return;
    if (!can_be_attacked_with_item(target)) { player_reset_attack_cooldown(p); return; }
    if (target->type) {
        const EntityVT *tvt = entity_vt(target);
        if (tvt->hit_by_entity && tvt->hit_by_entity(target, e)) { player_reset_attack_cooldown(p); return; }
    }
    float f = (float)entity_attribute(e, ATTR_ATTACK_DAMAGE);
    int tattr = CREATURE_UNDEFINED;
    if (entity_is_living(target) && target->type) {
        const EntityVT *tvt = entity_vt(target);
        tattr = tvt->creature_attribute ? tvt->creature_attribute(target) : CREATURE_UNDEFINED;
    }
    ItemStack *held = &p->main[p->current_item];
    float f2 = ench_modifier_for_creature(held, tattr);
    float f3 = player_attack_strength(p, 0.5f);
    f2 *= f3;
    player_reset_attack_cooldown(p);
    f *= 0.2f + f3 * f3 * 0.8f;
    if (f > 0.0f || f2 > 0.0f) {
        int strong = f3 > 0.9f, sprint_kb = 0, kb = 0;
        kb += ench_level(held, 19);
        if (e->sprinting && strong) {
            /* attackTargetEntityWithCurrentItem: world.playSound((EntityPlayer)null, ...), silent on a client world */
            if (!w->is_remote) world_play_sound(w, NULL, e->posX, e->posY, e->posZ, "entity.player.attack.knockback", SC_PLAYERS, 1.0f, 1.0f);
            kb++;
            sprint_kb = 1;
        }
        int crit = strong && e->fallDistance > 0.0f && !e->onGround && !entity_is_on_ladder(e) && !e->inWater &&
                   entity_potion_amplifier(e, EFF_BLINDNESS) < 0 && !e->riding && entity_is_living(target);
        crit = crit && !e->sprinting;
        if (crit) f *= 1.5f;
        f += f2;
        int sweep = 0;
        double walked = (double)(e->distanceWalkedModified - e->prevDistanceWalkedModified);
        const Item *hi = stack_empty(held) ? NULL : item_by_id(held->id);
        if (strong && !crit && !sprint_kb && e->onGround && walked < (double)e->landMovementFactor && hi && hi->name && strstr(hi->name, "_sword")) sweep = 1;
        float before = 0.0f;
        int fire_aspect = ench_level(held, 20), lit = 0;
        if (entity_is_living(target)) {
            before = target->health;
            if (fire_aspect > 0 && !entity_is_burning(target)) { lit = 1; entity_set_fire(target, 1); }
        }
        DamageSource s = ds_player(e);
        int ok = entity_attack_from(target, &s, f);
        if (ok) {
            float yaw = e->rotationYaw * RAD;
            if (kb > 0) {
                if (entity_is_living(target)) {
                    const EntityVT *tvt = entity_vt(target);
                    if (target->kind == ENT_PLAYER || !tvt->knock_back) living_knock_back(target, e, (float)kb * 0.5f, mh_sin(yaw), -mh_cos(yaw));
                    else tvt->knock_back(target, e, (float)kb * 0.5f, mh_sin(yaw), -mh_cos(yaw));
                } else {
                    entity_add_velocity(target, -mh_sin(yaw) * (float)kb * 0.5f, 0.1, mh_cos(yaw) * (float)kb * 0.5f);
                }
                e->motionX *= 0.6;
                e->motionZ *= 0.6;
                e->sprinting = 0;
                p->sprinting_ticks_left = 0;
            }
            if (sweep) {
                int sl = ench_level(held, 22);
                float ratio = sl > 0 ? 1.0f - 1.0f / (float)(sl + 1) : 0.0f;
                float f5 = 1.0f + ratio * f;
                Entity *list[64];
                int n = world_entities_in_aabb(w, NULL, aabb_grow(target->bb, 1.0, 0.25, 1.0), sweep_filter, NULL, list, 64);
                for (int i = 0; i < n; i++) {
                    Entity *o = list[i];
                    if (o == e || o == target || entity_dist_sq(e, o) >= 9.0) continue;
                    /* vanilla tests this.isOnSameTeam(other) — the PLAYER's version, i.e. scoreboard teams only, so
                     * a sweep does hit the attacker's own tamed animals. */
                    if (entity_vt(e)->is_on_same_team && entity_vt(e)->is_on_same_team(e, o)) continue;
                    const EntityVT *ovt = entity_vt(o);
                    if (o->kind == ENT_PLAYER || !ovt->knock_back) living_knock_back(o, e, 0.4f, mh_sin(yaw), -mh_cos(yaw));
                    else ovt->knock_back(o, e, 0.4f, mh_sin(yaw), -mh_cos(yaw));
                    DamageSource s2 = ds_player(e);
                    entity_attack_from(o, &s2, f5);
                }
                if (!w->is_remote) world_play_sound(w, NULL, e->posX, e->posY, e->posZ, "entity.player.attack.sweep", SC_PLAYERS, 1.0f, 1.0f);
                double dx = -mh_sin(yaw), dz = mh_cos(yaw);
                world_spawn_particle(w, PT_SWEEP_ATTACK, e->posX + dx, e->posY + (double)e->height * 0.5, e->posZ + dz, 0.0, 0.0, 0.0, 0);
            }
            if (crit) {
                if (!w->is_remote) world_play_sound(w, NULL, e->posX, e->posY, e->posZ, "entity.player.attack.crit", SC_PLAYERS, 1.0f, 1.0f);
                spawn_crit_particles(w, target, PT_CRIT);
            }
            if (!crit && !sweep)
                if (!w->is_remote) world_play_sound(w, NULL, e->posX, e->posY, e->posZ, strong ? "entity.player.attack.strong" : "entity.player.attack.weak", SC_PLAYERS, 1.0f, 1.0f);
            if (f2 > 0.0f) spawn_crit_particles(w, target, PT_CRIT_MAGIC);
            living_set_last_attacked(e, target);
            if (entity_is_living(target)) combat_apply_thorns(target, e);
            /* EnchantmentHelper.applyArthropodEnchantments: bane of arthropods slowness */
            int bane = ench_level(held, 18);
            if (bane > 0 && tattr == CREATURE_ARTHROPOD) {
                int dur = 20 + jr_next_int_n(&e->rand, 10 * bane);
                entity_add_potion(target, EFF_SLOWNESS, dur, 3, 0, 1);
            }
            if (!stack_empty(held) && entity_is_living(target)) {
                stack_hit_entity(held, e);
                if (held->count <= 0) {   /* the break sound/particles come from stack_damage_item (renderBrokenItemStack) */
                    stack_free(held);
                    memset(held, 0, sizeof *held);
                }
            }
            if (entity_is_living(target)) {
                float dealt = before - target->health;
                stat_add_damage(p, "stat.damageDealt", dealt);   /* addStat(DAMAGE_DEALT, Math.round(f5 * 10)) */
                if (fire_aspect > 0) entity_set_fire(target, fire_aspect * 4);
                if (dealt > 2.0f) {
                    int n = (int)((double)dealt * 0.5);
                    for (int i = 0; i < n; i++)
                        world_spawn_particle(w, PT_DAMAGE_INDICATOR, target->posX + jr_next_gaussian(&w->rand) * 0.1, target->posY + (double)(target->height * 0.5f),
                                             target->posZ + jr_next_gaussian(&w->rand) * 0.1, jr_next_gaussian(&w->rand) * 0.2, 0.0, jr_next_gaussian(&w->rand) * 0.2, 0);
                }
            }
            player_add_exhaustion(p, 0.1f);
        } else {
            if (!w->is_remote) world_play_sound(w, NULL, e->posX, e->posY, e->posZ, "entity.player.attack.nodamage", SC_PLAYERS, 1.0f, 1.0f);
            if (lit) entity_extinguish(target);
        }
    }
    player_reset_attack_cooldown(p);
}

/* ------------------------------------------------------------------ interaction */
static void shrink_held(Player *p, ItemStack *st) {
    if (p->is_creative) return;
    st->count--;
    if (st->count <= 0) { stack_free(st); memset(st, 0, sizeof *st); }
}

/* ItemStack.interactWithEntity (Item.itemInteractionForEntity for name tags / saddles / dyes) */
static int item_interact_with_entity(Player *p, ItemStack *st, Entity *target, int hand) {
    (void)hand;
    if (stack_empty(st) || !target->lv) return 0;
    if (st->id == 421) {   /* name tag */
        Nbt *disp = st->tag ? nbt_get(st->tag, "display") : NULL;
        const char *name = disp ? nbt_string(disp, "Name", NULL) : NULL;
        if (!name || target->kind == ENT_PLAYER) return 0;
        free(target->custom_name);
        target->custom_name = xstrdup(name);
        if (target->lv->is_mob) target->lv->persistence_required = 1;
        shrink_held(p, st);
        return 1;
    }
    if (st->id == 329 && entity_is_type(target, "pig")) {   /* saddle */
        if (entity_get_int(target, "pig.saddled", 0) || ageable_growing_age(target) < 0) return 0;
        extern void pig_set_saddled(Entity *e, int saddled);
        pig_set_saddled(target, 1);
        world_play_sound(target->world, NULL, target->posX, target->posY, target->posZ, "entity.pig.saddle", SC_NEUTRAL, 0.5f, 1.0f);
        shrink_held(p, st);
        return 1;
    }
    if (st->id == 351 && entity_is_type(target, "sheep")) {   /* dye */
        extern void sheep_set_color(Entity *e, int color);
        int color = 15 - (st->damage & 15);
        if (entity_get_int(target, "sheep.sheared", 0) || entity_get_int(target, "sheep.color", 0) == color) return 0;
        sheep_set_color(target, color);
        shrink_held(p, st);
        return 1;
    }
    return 0;
}

int player_interact_entity(Player *p, Entity *target, int hand) {
    if (!p || !target || target->isDead) return 0;
    Entity *e = &p->e;
    if (p->game_type == 3) {
        /* EntityPlayer.interactOn: a spectator only gets displayGUIChest for an IInventory entity (the chest and
         * hopper minecarts), then PASS. PlayerControllerMP already answered PASS on the client. */
        int minecart_spectator_open(Entity *cart, Entity *player);   /* mobs_misc.c */
        if (target->world && !target->world->is_remote) minecart_spectator_open(target, e);
        return 0;
    }
    ItemStack *st = hand ? &p->offhand : &p->main[p->current_item];
    int count_before = st->count;
    /* EntityLiving.processInitialInteract is final and runs the leash part before the type's processInteract */
    if (leash_process_interact(target, e, hand)) return 1;
    if (target->type) {
        const EntityVT *vt = entity_vt(target);
        if (vt->process_interact && vt->process_interact(target, e, hand)) {
            if (p->is_creative && st->count < count_before && !stack_empty(st)) st->count = count_before;
            return 1;
        }
    }
    if (!stack_empty(st) && entity_is_living(target)) {
        ItemStack copy = {0};
        if (p->is_creative) copy = stack_copy(st);
        int r = item_interact_with_entity(p, p->is_creative ? &copy : st, target, hand);
        if (p->is_creative) stack_free(&copy);
        if (r) return 1;
    }
    return 0;
}

int player_apply_entity_interaction(Player *p, Entity *target, Vec3d hit, int hand) {
    if (!p || !target || target->isDead || !target->type) return 0;
    const EntityVT *vt = entity_vt(target);
    return vt->apply_player_interaction ? vt->apply_player_interaction(target, &p->e, hit, hand) : 0;
}

/* ------------------------------------------------------------------ per-tick player extras */
static int collide_filter(Entity *o, void *ctx) { (void)ctx; return !o->isDead && o->kind != ENT_PLAYER; }
/* getTeamCollisionPredicate(player) (commands agent: scoreboard team collisionRule) */
static int push_filter(Entity *o, void *ctx) { return o->kind != ENT_PLAYER && entity_can_be_pushed(o) && sb_collision_ok((Entity *)ctx, o); }

/* EntityPlayer.onUpdate for the client's own player (EntityPlayerSP, on a WorldClient): what it keeps a copy of and
 * counts down by itself between the server's packets - the item cooldowns (SPacketCooldown) and the effects'
 * durations (SPacketEntityEffect). The rest of onUpdate is the server's. */
void entity_player_tick_client(Player *p) {
    if (!p || p->dead) return;
    cooldown_tick(&p->e);
    potion_tick_effects(&p->e);
}

void entity_player_tick_extras(Player *p) {
    Entity *e = &p->e;
    World *w = e->world;
    entity_living(e);
    if (p->dead) return;
    /* EntityPlayer.onUpdate: cooldown reset when the main hand item changes */
    ItemStack *held = &p->main[p->current_item];
    int hid = stack_empty(held) ? 0 : held->id, hdmg = stack_empty(held) ? 0 : held->damage;
    if (hid != p->last_held_id) player_reset_attack_cooldown(p);
    p->last_held_id = hid;
    p->last_held_damage = hdmg;
    player_tick_shoulder_entities(e);   /* EntityPlayer.onUpdate shoulder part (ambient sound + auto dismount) */
    if (p->xp_orb_cooldown > 0) p->xp_orb_cooldown--;
    p->ticks_since_last_swing++;
    cooldown_tick(e);
    combat_tracker_tick(e);
    potion_tick_effects(e);
    e->invisible = entity_potion_amplifier(e, EFF_INVISIBILITY) >= 0;
    if (e->health > 0.0f && p->game_type != 3) {
        AABB box;
        if (e->riding && !e->riding->isDead) {
            AABB a = e->bb, b = e->riding->bb;
            box = aabb(a.minX < b.minX ? a.minX : b.minX, a.minY < b.minY ? a.minY : b.minY, a.minZ < b.minZ ? a.minZ : b.minZ,
                       a.maxX > b.maxX ? a.maxX : b.maxX, a.maxY > b.maxY ? a.maxY : b.maxY, a.maxZ > b.maxZ ? a.maxZ : b.maxZ);
            box = aabb_grow(box, 1.0, 0.0, 1.0);
        } else {
            box = aabb_grow(e->bb, 1.0, 0.5, 1.0);
        }
        Entity *list[256];
        int n = world_entities_in_aabb(w, e, box, collide_filter, NULL, list, 256);
        for (int i = 0; i < n; i++) {
            Entity *o = list[i];
            if (o->isDead || !o->type) continue;
            const EntityVT *vt = entity_vt(o);
            if (vt->collide_with_player) vt->collide_with_player(o, e);
        }
        /* collideWithNearbyEntities (player side) */
        if (!p->sleeping && !e->noClip) {
            n = world_entities_in_aabb(w, e, e->bb, push_filter, e, list, 64);
            for (int i = 0; i < n; i++) {
                const EntityVT *vt = entity_vt(list[i]);
                if (vt->apply_collision) vt->apply_collision(list[i], e);
                else entity_apply_entity_collision(list[i], e);
            }
        }
    }
}
