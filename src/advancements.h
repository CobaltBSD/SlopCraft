/* advancements.h - net.minecraft.advancements for the integrated (single player) server: AdvancementManager (JSON files
 * from the default resources under assets/minecraft/advancements), AdvancementTreeNode layout, PlayerAdvancements progress
 * (<world>/advancements/<uuid>.json), CriteriaTriggers with the critereon predicates, AdvancementRewards, plus the client
 * side GuiScreenAdvancements and GuiToast / AdvancementToast.
 *
 * Implementation: advancements.c (registry, predicates, progress, triggers, rewards) and gui_advancements.c (screen,
 * toasts). Statistics (StatList / StatisticsManager / GuiStats) are in stats.h.
 *
 * Integration (game.c):
 *   start_session (after the player is loaded) : advancements_load(g); stats_load(g);
 *   run_tick (integrated server part)          : advancements_tick(g); stats_tick(g);
 *   autosave and game_leave_world (before free): advancements_save(g); stats_save(g);
 *   render_frame after hud_draw                : toasts_draw(g, partial);
 *   process_key_binds                          : while (key_is_pressed(&g_options, KB_ADVANCEMENTS)) game_display_screen(g, screen_advancements());
 * Remote (multiplayer) worlds are ignored by every trigger: the server owns advancements there. */
#ifndef SC_ADVANCEMENTS_H
#define SC_ADVANCEMENTS_H

#include "game.h"
#include "stats.h"

typedef enum { FRAME_TASK, FRAME_CHALLENGE, FRAME_GOAL } AdvFrame;   /* FrameType (icon u = 0 / 26 / 52) */

typedef enum {
    TRIG_UNKNOWN, TRIG_IMPOSSIBLE, TRIG_PLAYER_KILLED_ENTITY, TRIG_ENTITY_KILLED_PLAYER, TRIG_ENTER_BLOCK,
    TRIG_INVENTORY_CHANGED, TRIG_RECIPE_UNLOCKED, TRIG_PLAYER_HURT_ENTITY, TRIG_ENTITY_HURT_PLAYER, TRIG_ENCHANTED_ITEM,
    TRIG_BREWED_POTION, TRIG_CONSTRUCT_BEACON, TRIG_USED_ENDER_EYE, TRIG_SUMMONED_ENTITY, TRIG_BRED_ANIMALS,
    TRIG_LOCATION, TRIG_SLEPT_IN_BED, TRIG_CURED_ZOMBIE_VILLAGER, TRIG_VILLAGER_TRADE, TRIG_ITEM_DURABILITY_CHANGED,
    TRIG_LEVITATION, TRIG_CHANGED_DIMENSION, TRIG_TICK, TRIG_TAME_ANIMAL, TRIG_PLACED_BLOCK, TRIG_CONSUME_ITEM,
    TRIG_EFFECTS_CHANGED, TRIG_USED_TOTEM, TRIG_NETHER_TRAVEL, TRIG_FILLED_BUCKET,
    TRIG_COUNT
} AdvTrigger;

typedef struct AdvConditions AdvConditions;      /* parsed trigger instance (advancements.c) */

typedef struct AdvCriterion {
    char *name;
    AdvTrigger trigger;
    AdvConditions *cond;
    int obtained;              /* progress of the local player */
    int64_t obtained_time;     /* unix seconds */
} AdvCriterion;

typedef struct Advancement Advancement;
struct Advancement {
    char id[112];              /* "minecraft:story/root" */
    Advancement *parent;
    Advancement **children;
    int child_count;
    /* DisplayInfo (has_display = 0 for invisible advancements such as recipes/...) */
    int has_display;
    ItemStack icon;
    void *title, *description; /* text component JVal (kept from the parsed file) */
    char background[160];      /* texture path relative to assets/minecraft, "" for none */
    AdvFrame frame;
    int show_toast, announce_to_chat, hidden;
    float x, y;                /* AdvancementTreeNode layout (columns / rows) */
    /* criteria + requirements (AND over groups, OR inside a group; indices into criteria) */
    AdvCriterion *criteria;
    int criteria_count;
    int **requirements;
    int *requirement_len;
    int requirement_count;
    /* AdvancementRewards */
    int reward_experience;
    char **reward_loot; int reward_loot_count;
    char **reward_recipes; int reward_recipe_count;
    void *json;                /* parsed file root (owns title / description) */
};

/* ---------------------------------------------------------------- registry */
int  advancements_init(void);                         /* loads the jar advancements once; returns the count */
int  adv_count(void);
Advancement *adv_at(int i);
Advancement *adv_get(const char *id);                 /* "minecraft:story/root" or "story/root" */
int  adv_root_count(void);                            /* roots with a display, in tab order */
Advancement *adv_root_at(int i);

/* ---------------------------------------------------------------- progress of the local player */
void adv_reset_progress(void);
int  adv_is_done(const Advancement *a);               /* AdvancementProgress.isDone */
int  adv_has_progress(const Advancement *a);
float adv_percent(const Advancement *a);               /* completed requirement groups / groups */
int  adv_progress_text(const Advancement *a, char *out, int n);   /* "2/5"; 0 (empty) when <= 1 requirement */
int  adv_is_visible(Advancement *a);                  /* PlayerAdvancements.shouldBeVisible */
/* visible advancements in the order the client AdvancementList adds them (tab order); malloc'd array in *out */
int  adv_visible_list(Advancement ***out);
/* grants one criterion (rewards, chat announcement, toast when the advancement completes); returns 1 if changed */
int  adv_grant(Player *p, Advancement *a, const char *criterion);
int  adv_revoke(Advancement *a, const char *criterion);
/* vanilla progress JSON ({"minecraft:story/root": {"criteria": {"x": "2017-09-18 10:00:00 +0200"}, "done": true}}) */
int  adv_progress_from_json(const char *text);        /* merges into the current progress; returns entries applied */
char *adv_progress_to_json(void);                     /* malloc'd, Gson pretty printing */
int  adv_format_date(int64_t t, char *out, int n);    /* "yyyy-MM-dd HH:mm:ss Z" in local time */
int  adv_parse_date(const char *s, int64_t *t);

/* text of a display component (title / description) with formatting codes, translated through i18n */
void adv_title(const Advancement *a, char *out, int n);
void adv_description(const Advancement *a, char *out, int n);

/* recipe book (RecipeBookServer of the local player): unlocked recipe names, "minecraft:stick" */
int  adv_recipe_unlocked(const char *recipe);
int  adv_unlocked_recipe_count(void);
int  adv_recipe_is_new(const char *recipe);          /* RecipeBook.isNew: unlocked and not shown yet (toBeDisplayed) */
void adv_recipe_mark_seen(const char *recipe);       /* RecipeBook.markSeen (CPacketRecipeInfo SHOWN) */
int  adv_recipe_book_gui_open(void);                 /* RecipeBook.isGuiOpen */
int  adv_recipe_book_filtering(void);                /* RecipeBook.isFilteringCraftable */
void adv_recipe_book_set_settings(int gui_open, int filtering);   /* CPacketRecipeInfo SETTINGS */
/* RecipeBookServer.write / read: the "recipeBook" compound (recipes, toBeDisplayed, isGuiOpen, isFilteringCraftable)
 * of the player NBT. Read clears the book first; names CraftingManager does not know are dropped like vanilla. */
Nbt *adv_recipe_book_write(const char *name);
void adv_recipe_book_read(const Nbt *tag);
/* multiplayer (NetHandlerPlayClient): a fresh RecipeBookClient on join, and SPacketRecipeBook (state 0 INIT, 1 ADD,
 * 2 REMOVE; ids are CraftingManager.REGISTRY ids = 11 + crafting recipe index; shown only for INIT) */
void adv_recipe_book_clear(void);
void adv_recipe_book_apply(int state, int gui_open, int filtering, const int *ids, int n, const int *shown, int m);

/* ---------------------------------------------------------------- session */
void advancements_load(Game *g);       /* <world>/advancements/<uuid>.json; resets progress first */
void advancements_save(Game *g);       /* no-op for read-only / remote worlds or without a world dir */
void advancements_tick(Game *g);       /* tick, location (every 20 ticks), inventory hash, enter_block, effects,
                                        * levitation, dimension changes / nether travel, sleeping, beacons */

/* ---------------------------------------------------------------- CriteriaTriggers (all no-ops on remote worlds) */
void adv_trigger_inventory_changed(Player *p);
void adv_trigger_location(Player *p);
void adv_trigger_slept_in_bed(Player *p);
void adv_trigger_tick(Player *p);
void adv_trigger_player_killed_entity(Player *p, Entity *killed, const DamageSource *src);
void adv_trigger_entity_killed_player(Player *p, Entity *killer, const DamageSource *src);
void adv_trigger_player_hurt_entity(Player *p, Entity *victim, const DamageSource *src, float dealt, float taken, int blocked);
void adv_trigger_entity_hurt_player(Player *p, const DamageSource *src, float dealt, float taken, int blocked);
void adv_trigger_recipe_unlocked(Player *p, const char *recipe);      /* records the recipe too */
void adv_trigger_enter_block(Player *p, BState state);
void adv_trigger_placed_block(Player *p, int x, int y, int z, const ItemStack *item);
void adv_trigger_consume_item(Player *p, const ItemStack *item);
void adv_trigger_bred_animals(Player *p, Entity *parent, Entity *partner, Entity *child);
void adv_trigger_tame_animal(Player *p, Entity *animal);
void adv_trigger_changed_dimension(Player *p, int from, int to);
void adv_trigger_nether_travel(Player *p, double entered_x, double entered_y, double entered_z);
/* EntityPlayerMP.enteredNetherPosition: 1 and the position while set (read / written with the player NBT) */
int  adv_entered_nether(Player *p, double out[3]);
void adv_set_entered_nether(Player *p, double x, double y, double z);
void adv_trigger_construct_beacon(Player *p, int levels);
void adv_trigger_used_ender_eye(Player *p, double stronghold_dist_sq);
void adv_trigger_summoned_entity(Player *p, Entity *e);
void adv_trigger_villager_trade(Player *p, Entity *villager, const ItemStack *item);
void adv_trigger_brewed_potion(Player *p, const char *potion_type);    /* "minecraft:strong_healing" */
void adv_trigger_enchanted_item(Player *p, const ItemStack *item, int levels_spent);
void adv_trigger_filled_bucket(Player *p, const ItemStack *item);
void adv_trigger_effects_changed(Player *p);
void adv_trigger_cured_zombie_villager(Player *p, Entity *zombie, Entity *villager);
void adv_trigger_levitation(Player *p, double start_x, double start_y, double start_z, int duration);
void adv_trigger_used_totem(Player *p, const ItemStack *item);
void adv_trigger_item_durability_changed(Player *p, const ItemStack *item, int new_damage);

/* ---------------------------------------------------------------- event hooks for one-line calls in game logic
 * (each also updates the matching statistics) */
void adv_on_death(Entity *victim, const DamageSource *src);            /* player_killed_entity / entity_killed_player */
void adv_on_damage(Entity *victim, const DamageSource *src, float dealt, float taken, int blocked);
void adv_on_bred(Entity *parent, Entity *partner, Entity *child);      /* love cause of either parent */
void adv_on_tamed(Entity *animal, Entity *player);
void adv_on_summoned(Entity *e, double range);                          /* players within the grown box */
void adv_on_cured(Entity *zombie, Entity *villager, int64_t player_most, int64_t player_least);
void adv_on_trade(Entity *villager, Entity *player, const ItemStack *sold);
void adv_on_totem(Entity *e, const ItemStack *totem);
void adv_on_crafted(Player *p, const ItemStack *grid, int w, int h);    /* before the grid is consumed */

/* PlayerControllerMP / ItemStack.onItemUse bracketing: snapshot before an item use, then report what changed
 * (placed_block, filled_bucket, useItem statistic). */
typedef struct AdvUseSnapshot {
    Player *p;
    int x, y, z, face, hand, valid;
    BState at, adj;
    int id, count, damage;
    int buckets[3];            /* water / lava / milk bucket counts in the main inventory */
} AdvUseSnapshot;
void adv_use_begin(AdvUseSnapshot *s, Player *p, int hand, int x, int y, int z, int face);   /* face < 0: use in air */
void adv_use_end(AdvUseSnapshot *s, int result);

/* ---------------------------------------------------------------- GUI (gui_advancements.c) */
Screen *screen_advancements(void);
void toasts_add_advancement(const Advancement *a);
void toasts_clear(void);
void toasts_draw(Game *g, float partial);

#endif
