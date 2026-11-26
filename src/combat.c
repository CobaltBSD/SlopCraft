/* combat.c - DamageSource, CombatRules, EnchantmentHelper (combat subset), EntityPlayer.attackTargetEntityWithCurrentItem,
 * EntityPlayer.interactOn + ItemStack.interactWithEntity, experience (addExperience / xpBarCap) and the per-tick player
 * extras driven by the entity system (potions, attack cooldown, pickups, entity collisions). */
#include "entity_internal.h"
#include "mods.h"   /* Forge's player events (mods agent) */
#include "mods_reg.h"   /* the Lua mods' enchantments */
#include "gui.h"    /* i18n / i18n_fmt */
#include "game.h"   /* game_chat (EntityTameable.onDeath owner message) */
#include "net.h"    /* g_net.username: the local player's name */
#include "stats.h"  /* stat.damageDealt */
#include "scoreboard.h"   /* team-formatted display names (commands agent) */
#include "server.h"       /* server_player_name: a served player is not the local one */
#include "commands.h"     /* commands_nbt_to_string: the SNBT of a hover event */
#include "particles.h"
#include <float.h>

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

/* EnchantmentHelper.getMaxEnchantmentLevel: over Enchantment.getEntityEquipment, the enchantment's own slots -
 * Respiration and Aqua Affinity the head, Depth Strider and Frost Walker the feet, the protections all four */
int ench_max_level_armor(Entity *e, int id) {
    int m = 0;
    int lo = EQ_FEET, hi = EQ_HEAD;
    if (id == 5 || id == 6) lo = EQ_HEAD;            /* respiration, aqua_affinity */
    else if (id == 8 || id == 9) hi = EQ_FEET;       /* depth_strider, frost_walker */
    for (int s = lo; s <= hi; s++) {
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
    if (ench > 4) {   /* a mod's: its calcModifierDamage (Enchantment's own is 0) */
        const ModEnchDef *m = mods_reg_ench_count() ? mods_reg_ench_by_id(ench) : NULL;
        return m ? mods_reg_ench_protection(m, level, s) : 0;
    }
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

/* EnchantmentHelper.getModifierForCreature: every "ench" entry of the stack in NBT order, each enchantment's
 * calcDamageByCreature added - EnchantmentDamage's for sharpness, smite and bane, a mod's own for its */
float ench_modifier_for_creature(const ItemStack *s, int attr) {
    float f = 0.0f;
    if (stack_empty(s) || !s->tag) return 0.0f;
    const Nbt *l = nbt_get(s->tag, "ench");
    for (int i = 0; l && l->type == TAG_LIST && i < l->count; i++) {
        const Nbt *c = l->children[i];
        if (c->type != TAG_COMPOUND) continue;
        int id = (int16_t)nbt_int(c, "id", 0), lvl = (int16_t)nbt_int(c, "lvl", 0);
        if (id == 16) f += 1.0f + (float)(lvl - 1 > 0 ? lvl - 1 : 0) * 0.5f;
        else if (id == 17) { if (attr == CREATURE_UNDEAD) f += (float)lvl * 2.5f; }
        else if (id == 18) { if (attr == CREATURE_ARTHROPOD) f += (float)lvl * 2.5f; }
        else if (mods_reg_ench_count()) {
            const ModEnchDef *m = mods_reg_ench_by_id(id);
            if (m) f += mods_reg_ench_damage_bonus(m, lvl, attr);
        }
    }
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
    /* in thorns' applicableEquipmentTypes order, HEAD, CHEST, LEGS, FEET: the index drawn picks from that list */
    for (int slot = EQ_HEAD; slot >= EQ_FEET; slot--) if (ench_level(living_slot(victim, slot), 7) > 0) armour[n++] = slot;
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

/* EnchantmentHelper.applyEnchantmentModifier(ENCHANTMENT_ITERATOR_HURT) over one stack: each "ench" entry in NBT
 * order, onUserHurt - thorns' roll, a mod's own */
static void thorns_stack(Entity *victim, Entity *attacker, int slot) {
    const ItemStack *st = living_slot(victim, slot);
    if (stack_empty(st) || !st->tag) return;
    Nbt *l = nbt_get(st->tag, "ench");
    for (int i = 0; l && l->type == TAG_LIST && i < l->count; i++) {
        const Nbt *c = l->children[i];
        if (c->type != TAG_COMPOUND) continue;
        int id = (int)nbt_int(c, "id", -1), lvl = (int)nbt_int(c, "lvl", 0);
        const ModEnchDef *m;
        if (id == 7) { if (lvl > 0) thorns_roll(victim, attacker, lvl); }
        else if (mods_reg_ench_count() && (m = mods_reg_ench_by_id((int16_t)id)) != NULL)
            mods_reg_ench_on_user_hurt(m, victim, attacker, (int16_t)lvl);
        st = living_slot(victim, slot);                /* the roll may have broken the stack */
        if (stack_empty(st) || !st->tag || nbt_get(st->tag, "ench") != l) break;
    }
}

/* EnchantmentHelper.applyThornEnchantments: every stack of getEquipmentAndArmor() rolls, and when the attacker is a
 * player the main hand rolls a second time. */
void combat_apply_thorns(Entity *victim, Entity *attacker) {
    if (!victim || !entity_is_living(victim)) return;
    for (int slot = EQ_MAINHAND; slot <= EQ_HEAD; slot++) thorns_stack(victim, attacker, slot);
    if (attacker && attacker->kind == ENT_PLAYER) thorns_stack(victim, attacker, EQ_MAINHAND);
}

/* EnchantmentDamage.onEntityDamaged (bane of arthropods: slowness IV for 20 + nextInt(10 * level) ticks of the
 * user's Random, on an arthropod) and a mod's own, for each "ench" entry of one stack in NBT order */
static void arthropod_stack(Entity *user, Entity *target, const ItemStack *st) {
    if (stack_empty(st) || !st->tag) return;
    const Nbt *l = nbt_get(st->tag, "ench");
    for (int i = 0; l && l->type == TAG_LIST && i < l->count; i++) {
        const Nbt *c = l->children[i];
        if (c->type != TAG_COMPOUND) continue;
        int id = (int16_t)nbt_int(c, "id", -1), lvl = (int16_t)nbt_int(c, "lvl", 0);
        if (id == 18) {
            if (!entity_is_living(target) || !target->type) continue;
            const EntityVT *tvt = entity_vt(target);
            if (tvt->creature_attribute && tvt->creature_attribute(target) == CREATURE_ARTHROPOD)
                entity_add_potion(target, EFF_SLOWNESS, 20 + jr_next_int_n(&user->rand, 10 * lvl), 3, 0, 1);
        } else if (mods_reg_ench_count()) {
            const ModEnchDef *m = mods_reg_ench_by_id(id);
            if (m) mods_reg_ench_on_damaged(m, user, target, lvl);
        }
    }
}

/* EnchantmentHelper.applyArthropodEnchantments(user, target): user.getEquipmentAndArmor() - main hand, off hand, the
 * armour from the feet up - and the main hand a second time when the user is a player */
void combat_apply_arthropod(Entity *user, Entity *target) {
    if (!user || !target || !entity_is_living(user)) return;
    for (int slot = EQ_MAINHAND; slot <= EQ_HEAD; slot++) arthropod_stack(user, target, living_slot(user, slot));
    if (user->kind == ENT_PLAYER) arthropod_stack(user, target, living_slot(user, EQ_MAINHAND));
}

/* ------------------------------------------------------------------ CombatTracker / death messages
 * net.minecraft.util.CombatTracker + CombatEntry + DamageSource / EntityDamageSource / EntityDamageSourceIndirect
 * .getDeathMessage. Vanilla keeps the DamageSource (entity references) in each entry and asks the entities for their
 * getDisplayName and held item when the message is built; here an entry keeps the entities' ids and reads them the
 * same way while they are in the world, with the components it took when the damage was dealt standing in for an
 * entity that has left it. The message is an ITextComponent (JSON): a TextComponentTranslation of the death.* key
 * (translated by each client in its own language) whose arguments are the entities' display names (team formatted,
 * with their SHOW_ENTITY hover, insertion and, for players, the "/msg" click) and the weapon's "[name]" (rarity
 * colour, italic name, SHOW_ITEM hover). */
enum { DSK_PLAIN, DSK_ENTITY, DSK_INDIRECT };

typedef struct {
    int type, kind;
    char dmg_name[32];
    int has_src, src_living, src_player, src_id;
    char *src_json;         /* getTrueSource().getDisplayName() when the damage was dealt */
    char *src_item_json;    /* that source's custom-named main-hand item (getTextComponent), or NULL */
    int imm_id;
    char *imm_json;         /* getImmediateSource().getDisplayName() (EntityDamageSource: the attacker itself) */
    float health, damage, fall_distance;
    char fall_suffix[8];    /* "" == null */
} CombatEntry;

typedef struct CombatTracker {
    CombatEntry *e; int n, cap;   /* combatEntries: a List, unbounded until the tracker resets */
    int last_damage_time, combat_start, combat_end, in_combat, taking_damage;
    char *death_json; int has_death_msg;
    int death_attacker_id;  /* getAttackingEntity at onDeath (commands agent, scoreboard kill criteria) */
} CombatTracker;

static void entry_free(CombatEntry *c) {
    free(c->src_json); free(c->src_item_json); free(c->imm_json);
    c->src_json = c->src_item_json = c->imm_json = NULL;
}

static void entries_clear(CombatTracker *t) {
    for (int i = 0; i < t->n; i++) entry_free(&t->e[i]);
    t->n = 0;
}

/* the entity is freed: its tracker with it */
void combat_tracker_free(struct CombatTracker *t) {
    if (!t) return;
    entries_clear(t);
    free(t->e);
    free(t->death_json);
    free(t);
}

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

/* Entity.getName: the custom name, else the translated type name (EntityOcelot: "Cat" when tamed); a player's
 * profile name */
static void entity_plain_name(Entity *e, char *out, size_t n) {
    if (e->kind == ENT_PLAYER) { snprintf(out, n, "%s", entity_player_name(e)); return; }
    if (e->custom_name && e->custom_name[0]) { snprintf(out, n, "%s", e->custom_name); return; }
    if (entity_is_type(e, "ocelot") && e->lv && e->lv->tamed) { snprintf(out, n, "%s", i18n("entity.Cat.name")); return; }
    char key[96];
    if (e->type && e->type->old_name && !(e->type->flags & ETF_UNKNOWN)) snprintf(key, sizeof key, "entity.%s.name", e->type->old_name);
    else snprintf(key, sizeof key, "entity.generic.name");
    snprintf(out, n, "%s", i18n(key));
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
        int prof = entity_get_int(e, "villager.profession", 0), career = entity_get_int(e, "villager.career", 0);
        const char *c = villager_career_name(prof, career);   /* vanilla's careers, or a Forge mod profession's */
        char key[64];
        if (c) {
            /* the career component takes the team colour as its style (commands agent) */
            SbTeam *t = sb_entity_team(e);
            snprintf(key, sizeof key, "entity.Villager.%s", c);
            if (t) snprintf(out, n, "\xC2\xA7%c%s\xC2\xA7" "r", sb_formatting_code(t->color), i18n(key));
            else snprintf(out, n, "%s", i18n(key));
            return;
        }
    }
    char name[96];
    entity_plain_name(e, name, sizeof name);
    team_name(e, name, out, n);
}

/* ---- the components (ITextComponent.Serializer's key order: style, "extra", then "text" / "translate", "with") */
static void jraw(Buf *b, const char *s) { pw_bytes(b, (const uint8_t *)s, strlen(s)); }
static char *buf_take(Buf *b) { pw_u8(b, 0); return (char *)b->data; }

/* TextFormatting.getFriendlyName by ordinal (Style.color) */
static const char *const TF_NAMES[] = {
    "black", "dark_blue", "dark_green", "dark_aqua", "dark_red", "dark_purple", "gold", "gray", "dark_gray", "blue",
    "green", "aqua", "red", "light_purple", "yellow", "white", "obfuscated", "bold", "strikethrough", "underline",
    "italic", "reset",
};

/* NBTTagCompound.toString as a TextComponentString (the value of a SHOW_ENTITY / SHOW_ITEM hover) */
static void jhover(Buf *b, const char *action, const Nbt *t) {
    char *snbt = xcalloc(1, 32768);
    commands_nbt_to_string(t, snbt, 32768);
    jraw(b, "\"hoverEvent\":{\"action\":");
    sv_json_escape(b, action);
    jraw(b, ",\"value\":{\"text\":");
    sv_json_escape(b, snbt);
    jraw(b, "}}");
    free(snbt);
}

/* Entity.getDisplayName as a component: the team-formatted name with getHoverEvent (SHOW_ENTITY of {id: the UUID,
 * type: EntityList.getKey (none for players), name: getName()}) and the UUID as insertion; EntityPlayer's has the
 * name as insertion and a "/msg <name> " suggestion; EntityVillager's career name is a translation coloured by the
 * team. */
static char *entity_json(Entity *e) {
    Buf b = {0};
    char uuid[40], plain[96], shown[192];
    uuid_format(e->uuid_most, e->uuid_least, uuid);
    entity_plain_name(e, plain, sizeof plain);
    const char *career = NULL;
    if (e->kind != ENT_PLAYER && !(e->custom_name && e->custom_name[0]) && entity_is_type(e, "villager"))
        career = villager_career_name(entity_get_int(e, "villager.profession", 0), entity_get_int(e, "villager.career", 0));
    pw_u8(&b, '{');
    if (career) {
        SbTeam *team = sb_entity_team(e);
        if (team && team->color >= 0 && team->color < (int)(sizeof TF_NAMES / sizeof TF_NAMES[0])) {
            jraw(&b, "\"color\":");
            sv_json_escape(&b, TF_NAMES[team->color]);
            pw_u8(&b, ',');
        }
    }
    jraw(&b, "\"insertion\":");
    sv_json_escape(&b, e->kind == ENT_PLAYER ? plain : uuid);
    pw_u8(&b, ',');
    if (e->kind == ENT_PLAYER) {
        char cmd[128];
        snprintf(cmd, sizeof cmd, "/msg %s ", plain);
        jraw(&b, "\"clickEvent\":{\"action\":\"suggest_command\",\"value\":");
        sv_json_escape(&b, cmd);
        jraw(&b, "},");
    }
    Nbt *t = nbt_new(TAG_COMPOUND, NULL);
    nbt_set_string(t, "id", uuid);
    if (e->kind != ENT_PLAYER) nbt_set_string(t, "type", entity_type_name(e));
    nbt_set_string(t, "name", plain);
    jhover(&b, "show_entity", t);
    nbt_free(t);
    if (career) {
        char key[64];
        snprintf(key, sizeof key, "entity.Villager.%s", career);
        jraw(&b, ",\"translate\":");
        sv_json_escape(&b, key);
    } else {
        entity_display_name(e, shown, sizeof shown);
        jraw(&b, ",\"text\":");
        sv_json_escape(&b, shown);
    }
    pw_u8(&b, '}');
    return buf_take(&b);
}

/* ItemStack.getTextComponent for the holder's main-hand stack when it hasDisplayName: "[" + the italic name + "]",
 * coloured by its rarity, with SHOW_ITEM of the stack's NBT; NULL when the stack has no custom name */
static const char *const RARITY_NAMES[] = {"white", "yellow", "aqua", "light_purple"};
static char *held_item_json(Entity *holder) {
    if (!holder || !entity_is_living(holder)) return NULL;
    const ItemStack *st = living_slot(holder, EQ_MAINHAND);
    if (stack_empty(st) || !st->tag) return NULL;
    const Nbt *disp = nbt_get(st->tag, "display");
    const Nbt *nm = disp && disp->type == TAG_COMPOUND ? nbt_get(disp, "Name") : NULL;
    if (!nm || nm->type != TAG_STRING) return NULL;
    int r = item_rarity_code(st);
    const char *color = RARITY_NAMES[r == 'e' ? 1 : r == 'b' ? 2 : r == 'd' ? 3 : 0];
    Buf b = {0};
    jraw(&b, "{\"color\":");
    sv_json_escape(&b, color);
    pw_u8(&b, ',');
    Nbt *t = stack_to_nbt(st, NULL);
    jhover(&b, "show_item", t);
    nbt_free(t);
    jraw(&b, ",\"extra\":[{\"italic\":true,\"text\":");
    sv_json_escape(&b, nbt_string(disp, "Name", ""));
    jraw(&b, "},{\"text\":\"]\"}],\"text\":\"[\"}");
    return buf_take(&b);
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
        entries_clear(t);
    }
}

/* EntityLivingBase.onUpdate: getCombatTracker().reset() every 20 ticks */
void combat_tracker_tick(Entity *e) {
    if (!e || !e->lv || !e->lv->combat) return;
    if (e->ticksExisted % 20 == 0) tracker_reset(e, e->lv->combat);
}

/* CombatTracker.trackDamage (EntityLivingBase / EntityPlayer.damageEntity, right after setHealth: health is the value
 * before the damage, and a lethal first hit does not start a combat since the fighter is no longer alive) */
void combat_track_damage(Entity *e, const DamageSource *s, float health, float amount) {
    CombatTracker *t = tracker(e);
    tracker_reset(e, t);
    if (t->n == t->cap) {
        t->cap = t->cap ? t->cap * 2 : 8;
        t->e = xrealloc(t->e, sizeof *t->e * (size_t)t->cap);
    }
    CombatEntry *c = &t->e[t->n++];
    memset(c, 0, sizeof *c);
    c->type = s->type;
    c->kind = source_kind(s);
    snprintf(c->dmg_name, sizeof c->dmg_name, "%s", s->name ? s->name : "generic");
    Entity *src = c->kind == DSK_PLAIN ? NULL : s->source;
    /* EntityDamageSourceIndirect: getTrueSource() is the indirect entity (may be null), getImmediateSource() the projectile */
    Entity *imm = c->kind == DSK_INDIRECT ? (s->immediate ? s->immediate : s->source) : c->kind == DSK_ENTITY ? s->source : NULL;
    if (imm) { c->imm_id = imm->id; c->imm_json = entity_json(imm); }
    if (src) {
        c->has_src = 1;
        c->src_living = entity_is_living(src);
        c->src_player = src->kind == ENT_PLAYER;
        c->src_id = src->id;
        c->src_json = entity_json(src);
        c->src_item_json = held_item_json(src);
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

/* the entity an entry names, read now while it is in the world (vanilla's reference); NULL once it has left */
static Entity *entry_entity(Entity *victim, int id) { return id && victim->world ? world_entity_by_id(victim->world, id) : NULL; }

/* CombatEntry.getDamageSrcDisplayName (the true source) and the true source's held item, as of now */
static char *entry_src_json(Entity *victim, const CombatEntry *c) {
    if (!c->has_src) return NULL;
    Entity *s = entry_entity(victim, c->src_id);
    return s ? entity_json(s) : xstrdup(c->src_json);
}
static char *entry_item_json(Entity *victim, const CombatEntry *c) {
    if (!c->has_src) return NULL;
    Entity *s = entry_entity(victim, c->src_id);
    if (s) return held_item_json(s);
    return c->src_item_json ? xstrdup(c->src_item_json) : NULL;
}

/* new TextComponentTranslation(key, args...) */
static char *translation_json(const char *key, const char *a, const char *b2, const char *c) {
    Buf b = {0};
    jraw(&b, "{\"translate\":");
    sv_json_escape(&b, key);
    jraw(&b, ",\"with\":[");
    const char *args[3] = {a, b2, c};
    for (int i = 0; i < 3 && args[i]; i++) {
        if (i) pw_u8(&b, ',');
        jraw(&b, args[i]);
    }
    jraw(&b, "]}");
    return buf_take(&b);
}

/* DamageSource.getDeathMessage family for one entry */
static char *source_death_message(Entity *victim, const CombatTracker *t, const CombatEntry *c) {
    char key[96], key2[112];
    char *vname = entity_json(victim), *out;
    snprintf(key, sizeof key, "death.attack.%s", c->dmg_name);
    if (c->kind == DSK_PLAIN) {
        /* DamageSource.getDeathMessage: getAttackingEntity() (best attacker, else attackingPlayer, else the revenge
         * target) with the ".player" key when the server can translate it */
        char *aname = NULL;
        const CombatEntry *ba = best_attacker(t);
        Living *lv = victim->lv;
        if (ba) aname = entry_src_json(victim, ba);
        else if (lv && lv->attacking_player) aname = entity_json(lv->attacking_player);
        else if (lv && lv->revenge_target) aname = entity_json(lv->revenge_target);
        snprintf(key2, sizeof key2, "%s.player", key);
        out = aname && can_translate(key2) ? translation_json(key2, vname, aname, NULL) : translation_json(key, vname, NULL, NULL);
        free(aname);
        free(vname);
        return out;
    }
    /* EntityDamageSource: (victim, attacker[, item]); Indirect: (victim, indirect ?: projectile[, item]); the item
     * is the true source's main hand */
    char *who = c->has_src ? entry_src_json(victim, c) : NULL;
    if (!who) {
        Entity *im = entry_entity(victim, c->imm_id);
        who = im ? entity_json(im) : xstrdup(c->imm_json ? c->imm_json : "\"\"");
    }
    char *item = entry_item_json(victim, c);
    snprintf(key2, sizeof key2, "%s.item", key);
    out = item && can_translate(key2) ? translation_json(key2, vname, who, item) : translation_json(key, vname, who, NULL);
    free(item);
    free(who);
    free(vname);
    return out;
}

/* CombatTracker.getDeathMessage */
static char *build_death_message(Entity *e, const CombatTracker *t) {
    if (!t || t->n == 0) {
        char *vname = entity_json(e);
        char *out = translation_json("death.attack.generic", vname, NULL, NULL);
        free(vname);
        return out;
    }
    const CombatEntry *best = best_entry(t), *last = &t->e[t->n - 1];
    if (!(best && last->type == DMG_FALL)) return source_death_message(e, t, last);
    char *vname = entity_json(e), *out;
    char *last_name = entry_src_json(e, last);
    if (entry_is_fall_or_void(best)) {
        char key[64];
        snprintf(key, sizeof key, "death.fell.accident.%s", best->fall_suffix[0] ? best->fall_suffix : "generic");
        out = translation_json(key, vname, NULL, NULL);
    } else {
        char *best_name = entry_src_json(e, best);
        /* ITextComponent.equals: the same name, style and hover - the same entity */
        if (best_name && !(last_name && !strcmp(best_name, last_name))) {
            char *item = entry_item_json(e, best);
            out = item ? translation_json("death.fell.assist.item", vname, best_name, item)
                       : translation_json("death.fell.assist", vname, best_name, NULL);
            free(item);
        } else if (last_name) {
            char *item = entry_item_json(e, last);
            out = item ? translation_json("death.fell.finish.item", vname, last_name, item)
                       : translation_json("death.fell.finish", vname, last_name, NULL);
            free(item);
        } else {
            out = translation_json("death.fell.killer", vname, NULL, NULL);
        }
        free(best_name);
    }
    free(last_name);
    free(vname);
    return out;
}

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
    free(t->death_json);
    t->death_json = build_death_message(e, t);
    t->has_death_msg = 1;
    if (e->kind != ENT_PLAYER && e->lv->tamed && e->lv->has_owner && e->world && gamerule_bool(e->world, "showDeathMessages", 1)) {
        Entity *owner = tameable_owner(e);
        Game *g = (Game *)e->world->game;
        if (owner && owner->kind == ENT_PLAYER && !server_send_player_json(owner, t->death_json) && g) {
            if (!net_translate) net_translate = i18n;
            char *text = net_text_format_json(t->death_json);
            game_chat(g, "%s", text);
            free(text);
        }
    }
    entries_clear(t);
    t->taking_damage = 0;
    t->in_combat = 0;
    t->combat_end = e->ticksExisted;
}

/* CombatTracker.getDeathMessage as the JSON of its ITextComponent (malloc'd): the one taken at death, else built now */
char *entity_death_message_json(Entity *e) {
    if (!e) return xstrdup("{\"text\":\"\"}");
    CombatTracker *t = e->lv ? e->lv->combat : NULL;
    if (t && t->has_death_msg && t->death_json) return xstrdup(t->death_json);
    if (!e->lv) {
        char *vname = entity_json(e), *out = translation_json("death.attack.generic", vname, NULL, NULL);
        free(vname);
        return out;
    }
    return build_death_message(e, t);
}

/* the same message as the text the client draws (formatting codes, this client's language) */
void entity_death_message(Entity *e, char *out, size_t n) {
    if (!out || n == 0) return;
    out[0] = 0;
    if (!e) return;
    char *json = entity_death_message_json(e);
    if (!net_translate) net_translate = i18n;   /* this client's own language (I18n), as for a server's messages */
    char *text = net_text_format_json(json);
    snprintf(out, n, "%s", text);
    free(text);
    free(json);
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
    /* world.setEntityState(this, 30): the break sound is each client's, from its own world's Random (entity_net.c) -
     * the server's World.rand is not drawn, and on a client's world (World.setEntityState) nothing happens */
    entity_status_broadcast(player, 30);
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

/* EntityPlayer.onCriticalHit / onEnchantmentCritical -> SPacketAnimation(4 / 5) -> ParticleManager.emitParticleAtEntity:
 * a 3-tick ParticleEmitter on the client (its own random, not the world's) (rendering) */
/* EntityPlayer.onCriticalHit / onEnchantmentCritical: EntityPlayerSP emits the particles itself, EntityPlayerMP
 * sends SPacketAnimation(target, 4 or 5) to its trackers and its own client */
static void spawn_crit_particles(World *w, Entity *attacker, Entity *target, int type) {
    if (!w->is_remote && g_critical_hit_hook) { g_critical_hit_hook(attacker, target, type == PT_CRIT_MAGIC); return; }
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
    /* a refused hit returns before resetCooldown; only the client's PlayerControllerMP.attackEntity resets it
     * after the call whatever happened (the server's processUseEntity does not) */
    if (!can_be_attacked_with_item(target)) { if (w && w->is_remote) player_reset_attack_cooldown(p); return; }
    if (target->type) {
        const EntityVT *tvt = entity_vt(target);
        if (tvt->hit_by_entity && tvt->hit_by_entity(target, e)) { if (w && w->is_remote) player_reset_attack_cooldown(p); return; }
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
        /* ForgeHooks.getCriticalHit(this, target, crit, crit ? 1.5 : 1): CriticalHitEvent may make it a crit or not,
         * at its own modifier */
        float crit_mod = crit ? 1.5f : 1.0f;
        crit = mods_event_critical_hit(e, target, crit, &crit_mod);
        if (crit) f *= crit_mod;
        f += f2;
        int sweep = 0;
        double walked = (double)(e->distanceWalkedModified - e->prevDistanceWalkedModified);
        const Item *hi = stack_empty(held) ? NULL : item_by_id(held->id);
        if (strong && !crit && !sprint_kb && e->onGround && walked < (double)entity_ai_move_speed(e) && hi && hi->name && strstr(hi->name, "_sword")) sweep = 1;
        float before = 0.0f;
        int fire_aspect = ench_level(held, 20), lit = 0;
        if (entity_is_living(target)) {
            before = target->health;
            if (fire_aspect > 0 && !entity_is_burning(target)) { lit = 1; entity_set_fire(target, 1); }
        }
        DamageSource s = ds_player(e);
        double tmx = target->motionX, tmy = target->motionY, tmz = target->motionZ;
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
                Entity *local[64], **list;
                int n;
                list = world_entities_in_aabb_alloc(w, NULL, aabb_grow(target->bb, 1.0, 0.25, 1.0), sweep_filter, NULL, local, 64, &n);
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
                if (list != local) free(list);
                if (!w->is_remote) world_play_sound(w, NULL, e->posX, e->posY, e->posZ, "entity.player.attack.sweep", SC_PLAYERS, 1.0f, 1.0f);
                /* EntityPlayer.spawnSweepParticles: only a WorldServer's, as one SPacketParticles (count 0, offsets
                 * (d, 0, d2), speed 0 - a still particle); the attacking client's own copy of the swing shows none */
                double dx = -mh_sin(yaw), dz = mh_cos(yaw);
                world_server_particles(w, PT_SWEEP_ATTACK, e->posX + dx, e->posY + (double)e->height * 0.5, e->posZ + dz, 0, dx, 0.0, dz, 0.0, 0);
            }
            /* an EntityPlayerMP victim is sent its new velocity itself, and the server's copy of it keeps the motion it
             * had before the hit (velocityChanged cleared: the tracker sends none) */
            if (!w->is_remote && target->kind == ENT_PLAYER && target->velocity_changed && server_send_own_velocity(target)) {
                target->velocity_changed = 0;
                target->motionX = tmx; target->motionY = tmy; target->motionZ = tmz;
            }
            if (crit) {
                if (!w->is_remote) world_play_sound(w, NULL, e->posX, e->posY, e->posZ, "entity.player.attack.crit", SC_PLAYERS, 1.0f, 1.0f);
                spawn_crit_particles(w, e, target, PT_CRIT);
            }
            if (!crit && !sweep)
                if (!w->is_remote) world_play_sound(w, NULL, e->posX, e->posY, e->posZ, strong ? "entity.player.attack.strong" : "entity.player.attack.weak", SC_PLAYERS, 1.0f, 1.0f);
            if (f2 > 0.0f) spawn_crit_particles(w, e, target, PT_CRIT_MAGIC);
            living_set_last_attacked(e, target);
            if (entity_is_living(target)) combat_apply_thorns(target, e);
            /* EnchantmentHelper.applyArthropodEnchantments: bane of arthropods' slowness, and a mod enchantment's
             * onEntityDamaged, over the player's equipment and its main hand again */
            (void)tattr;
            combat_apply_arthropod(e, target);
            /* ItemStack.hitEntity on the target, or on the dragon when the target is one of its parts */
            Entity *struck = entity_part_parent(target) ? entity_part_parent(target) : target;
            if (!stack_empty(held) && entity_is_living(struck)) {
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
                /* WorldServer.spawnParticle(DAMAGE_INDICATOR, x, y + height / 2, z, n, 0.1, 0, 0.1, 0.2): the client spreads
                 * the n particles and their speeds with its own Random (gaussian speed on every axis) */
                if (dealt > 2.0f && !w->is_remote)
                    world_server_particles(w, PT_DAMAGE_INDICATOR, target->posX, target->posY + (double)(target->height * 0.5f), target->posZ,
                                           (int)((double)dealt * 0.5), 0.1, 0.0, 0.1, 0.2, 0);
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
        /* ItemSaddle.itemInteractionForEntity answers true for every pig, saddled or a piglet included (audit: those
         * answered false, so the click went on to the other hand / the item's own use) [mobs agent] */
        if (entity_get_int(target, "pig.saddled", 0) || ageable_growing_age(target) < 0) return 1;
        extern void pig_set_saddled(Entity *e, int saddled);
        pig_set_saddled(target, 1);
        world_play_sound(target->world, NULL, target->posX, target->posY, target->posZ, "entity.pig.saddle", SC_NEUTRAL, 0.5f, 1.0f);
        shrink_held(p, st);
        return 1;
    }
    if (st->id == 351 && entity_is_type(target, "sheep")) {   /* dye */
        extern void sheep_set_color(Entity *e, int color);
        int color = 15 - (st->damage & 15);
        /* ItemDye.itemInteractionForEntity: true for every sheep, also a sheared one or one already that colour
         * (audit: those answered false) [mobs agent] */
        if (entity_get_int(target, "sheep.sheared", 0) || entity_get_int(target, "sheep.color", 0) == color) return 1;
        sheep_set_color(target, color);
        shrink_held(p, st);
        return 1;
    }
    return 0;
}

int player_interact_entity(Player *p, Entity *target, int hand) { return player_interact_entity_ex(p, target, hand, 1); }

int player_interact_entity_ex(Player *p, Entity *target, int hand, int post_event) {
    if (!p || !target || target->isDead) return 0;
    Entity *e = &p->e;
    /* EntityPlayer.interactOn, after its spectator branch: ForgeHooks.onInteractEntity, whose cancelled
     * EntityInteract answers PASS */
    if (post_event && p->game_type != 3 && !mods_event_entity_interact(e, target, hand)) return 0;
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

/* EntityPlayer.onUpdate, on both sides: ++ticksSinceLastSwing, and the attack cooldown reset when the main hand's
 * stack changes to another item (ItemStack.areItemsEqualIgnoreDurability: the damage counts unless the previous
 * stack is damageable) */
static void held_item_cooldown(Player *p) {
    const ItemStack *held = &p->main[p->current_item];
    int hid = stack_empty(held) ? 0 : held->id, hdmg = stack_empty(held) ? 0 : held->damage;
    ItemStack prev = {0};
    prev.id = p->last_held_id;
    prev.damage = p->last_held_damage;
    prev.count = 1;
    int same = hid == p->last_held_id && (hid == 0 || hdmg == p->last_held_damage || stack_is_damageable(&prev));
    p->ticks_since_last_swing++;
    if (!same) player_reset_attack_cooldown(p);
    p->last_held_id = hid;
    p->last_held_damage = hdmg;
}

/* EntityPlayer.onUpdate for the client's own player (EntityPlayerSP, on a WorldClient): what it keeps a copy of and
 * counts down by itself between the server's packets - the item cooldowns (SPacketCooldown) and the effects'
 * durations (SPacketEntityEffect) - and its own attack cooldown (getCooledAttackStrength: the attack indicator and
 * ItemRenderer's equip progress, which without the count stayed at 0 and kept the main hand, empty or not, lowered
 * out of view). The rest of onUpdate is the server's. */
void entity_player_tick_client(Player *p) {
    if (!p || p->dead) return;
    held_item_cooldown(p);
    cooldown_tick(&p->e);
    potion_tick_effects(&p->e);
}

void entity_player_tick_extras(Player *p) {
    Entity *e = &p->e;
    World *w = e->world;
    entity_living(e);
    if (p->dead) return;
    /* Forge's LivingUpdateEvent, which EntityLivingBase.onUpdate posts for a player too (its cancellation, which
     * would skip the living part of the player's tick, is not honoured here: the player's tick is the engine's) */
    mods_event_living_update(e);
    /* EntityPlayer.onUpdate: ++ticksSinceLastSwing, then the cooldown reset when the main hand item changes */
    held_item_cooldown(p);
    player_tick_shoulder_entities(e);   /* EntityPlayer.onUpdate shoulder part (ambient sound + auto dismount) */
    if (p->xp_orb_cooldown > 0) p->xp_orb_cooldown--;
    cooldown_tick(e);
    combat_tracker_tick(e);
    living_equipment_change_check(e);   /* EntityLivingBase.onUpdate: LivingEquipmentChangeEvent */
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
        Entity *local[256], **list;
        int n;
        list = world_entities_in_aabb_alloc(w, e, box, collide_filter, NULL, local, 256, &n);
        for (int i = 0; i < n; i++) {
            Entity *o = list[i];
            if (o->isDead || !o->type) continue;
            const EntityVT *vt = entity_vt(o);
            if (vt->collide_with_player) vt->collide_with_player(o, e);
        }
        if (list != local) free(list);
        /* collideWithNearbyEntities (player side) */
        if (!p->sleeping && !e->noClip) {
            list = world_entities_in_aabb_alloc(w, e, e->bb, push_filter, e, local, 256, &n);
            for (int i = 0; i < n; i++) {
                const EntityVT *vt = entity_vt(list[i]);
                if (vt->apply_collision) vt->apply_collision(list[i], e);
                else entity_apply_entity_collision(list[i], e);
            }
            if (list != local) free(list);
        }
    }
}
