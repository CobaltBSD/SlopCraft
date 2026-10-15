/* advancements.h - net.minecraft.advancements for the integrated and dedicated server: AdvancementManager (a world's
 * own <world>/data/advancements, then the default resources' assets/minecraft/advancements, then the Forge mods'),
 * AdvancementList, AdvancementTreeNode layout, PlayerAdvancements (progress in <world>/advancements/<uuid>.json,
 * visibility, flushDirty), CriteriaTriggers with the critereon predicates, AdvancementRewards; and the client side:
 * ClientAdvancementManager (the list SPacketAdvancementInfo builds), GuiScreenAdvancements and GuiToast /
 * AdvancementToast.
 *
 * Implementation: advancements.c (registry, predicates, progress, triggers, rewards, the client's list) and
 * gui_advancements.c (screen, toasts). Statistics (StatList / StatisticsManager / GuiStats) are in stats.h.
 *
 * Two lists, never mixed: the server's AdvancementManager (adv_get / adv_at / ..., built on the thread that runs the
 * server: WorldServer.init of the overworld, /reload) and the client's (adv_client_*, built on the client's thread
 * from the packets). Single player is a client of its own integrated server like any other, so the screen and the
 * toasts only ever show what SPacketAdvancementInfo carried.
 *
 * Integration: server_net.c's sv_install_world (overworld) : advancements_server_open(dir, read_only);
 *   commands.c /reload : advancements_reload() + sv_progress_reload_advancements() (PlayerList.reloadResources);
 *   server_progress.c  : adv_player_load / save / reload, sv_flush_advancements once a tick (flushDirty);
 *   render_frame after hud_draw : toasts_draw(g, partial); the advancements key : screen_advancements().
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
    TRIG_EFFECTS_CHANGED, TRIG_USED_TOTEM, TRIG_NETHER_TRAVEL,
    TRIG_COUNT
} AdvTrigger;

typedef struct AdvConditions AdvConditions;      /* parsed trigger instance (advancements.c) */

typedef struct AdvCriterion {
    char *name;
    AdvTrigger trigger;
    AdvConditions *cond;
    /* a trigger of a mod's own (a Forge mod's ICriterionTrigger, "twilightforest:has_advancement"): its name and its
     * conditions as JSON text, for the mod's code to test (the Forge layer); NULL for the engine's own triggers */
    char *mod_trigger, *mod_conditions;
} AdvCriterion;

typedef struct Advancement Advancement;
struct Advancement {
    char id[112];              /* "minecraft:story/root" */
    int index;                 /* its place in the registry's list (advancements.c) */
    int crit_base;             /* index of criteria[0] in a PlayerAdvancements (advancements.c) */
    int client;                /* one of the client's list (adv_client_define), not the server's */
    uint8_t *got;              /* the client's: each criterion's progress as the server last sent it, and its date */
    int64_t *got_time;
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
    char *reward_function;     /* AdvancementRewards.function (a mod's own, from its jar: assets/<ns>/functions) */
    void *json;                /* parsed file root (owns title / description) */
};

/* ---------------------------------------------------------------- the server's AdvancementManager */
int  advancements_init(void);                         /* loads the built-in / mod advancements if nothing is; the count */
/* WorldServer.init of the overworld: new AdvancementManager(<world_dir>/data/advancements) - the world's own
 * advancements (made, as vanilla's mkdirs makes the folder, unless the world is read-only), then the built-in ones
 * whose ids they do not take, then the mods'. "" for none. */
void advancements_server_open(const char *world_dir, int read_only);
void advancements_reload(void);                       /* AdvancementManager.reload (/reload), the same folder */
/* a new list was loaded (a Forge layer's view of it is out of date): called on the thread that loaded it */
extern void (*g_adv_reloaded_hook)(void);
int  adv_count(void);
Advancement *adv_at(int i);                           /* AdvancementManager.getAdvancements() order (HashMap values) */
Advancement *adv_get(const char *id);                 /* "minecraft:story/root" or "story/root" */
int32_t adv_rl_hash(const char *id);                  /* ResourceLocation.hashCode */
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
/* PlayerAdvancements.grantCriterion: rewards and the chat announcement when the advancement completes; 1 if changed */
int  adv_grant(Player *p, Advancement *a, const char *criterion);
/* an advancement a player the server serves has just completed (AdvancementEvent for the Forge layer); NULL = none */
extern void (*g_adv_completed_hook)(Player *p, Advancement *a);
/* the namespaces besides "minecraft" whose assets/<ns>/advancements are loaded too (a Forge mod's jar: mods.c) */
extern int (*g_adv_namespaces_hook)(const char **out, int max);
/* a mod's advancement with Forge's "conditions" (ForgeHooks.loadAdvancements -> CraftingHelper.processConditions):
 * 1 load it, 0 its conditions are not met (skipped quietly), -1 the conditions are malformed (skipped, logged) */
extern int (*g_adv_conditions_hook)(const char *ns, const char *conditions_json);
/* the same for a Lua mod's namespace (mods_reg.c: Forge's condition types in C, and the mod's own): -2 when ns is
 * not a Lua mod's, which leaves it to g_adv_conditions_hook */
extern int (*g_adv_lua_conditions_hook)(const char *ns, const char *conditions_json);
/* CriteriaTriggers.get for a mod's trigger name: 1 known, 0 a Lua mod's namespace without it (the advancement does
 * not parse), -1 not one the hook can answer (a Forge mod's: its code tests them) */
extern int (*g_adv_trigger_known_hook)(const char *name);
int  adv_revoke(Player *p, Advancement *a, const char *criterion);   /* PlayerAdvancements.revokeCriterion */
/* vanilla progress JSON ({"minecraft:story/root": {"criteria": {"x": "2017-09-18 10:00:00 +0200"}, "done": true}}) */
int  adv_progress_from_json(const char *text);        /* merges into the current progress; returns entries applied */
char *adv_progress_to_json(void);                     /* malloc'd, Gson pretty printing */
int  adv_format_date(int64_t t, char *out, int n);    /* "yyyy-MM-dd HH:mm:ss Z" in local time */
int  adv_parse_date(const char *s, int64_t *t);

/* ---------------------------------------------------------------- ClientAdvancementManager (SPacketAdvancementInfo)
 * A client knows the advancements its server sent it, built from the packet (Advancement.Builder.readFrom) whatever
 * the jar has under the same id, and their progress as the server last sent it. The list lives as long as the
 * connection; GuiScreenAdvancements and the toasts read nothing else. */
typedef struct AdvClientDef {
    const char *id, *parent;               /* parent NULL for a root */
    int has_display;
    const char *title_json, *description_json;
    ItemStack icon;                        /* taken over */
    int frame, flags;                      /* DisplayInfo flags: 1 background, 2 showToast, 4 hidden */
    const char *background;                /* the texture ResourceLocation, NULL for none */
    float x, y;
    const char *const *criteria;           /* criterion names */
    int criteria_count;
    const char *const *const *requirements;   /* groups of criterion names */
    const int *requirement_len;
    int requirement_count;
} AdvClientDef;
void adv_client_begin(int first_sync);     /* firstSync: the list and the progress start over */
void adv_client_end(void);                 /* the connection is over: so is its list */
int  adv_client_known(const char *id);     /* in the client's AdvancementList */
Advancement *adv_client_get(const char *id);
Advancement *adv_client_define(const AdvClientDef *d);   /* NULL while the parent is not known yet */
void adv_client_remove(const char *id);    /* AdvancementList.removeAll: it and its children */
unsigned adv_client_generation(void);      /* changes whenever the list does (its Advancements may be gone) */
/* the progress of one advancement replaced by the server's: names[i] obtained at times[i] (unix seconds) */
void adv_client_set_progress(Advancement *a, const char *const *names, const int64_t *times, int n);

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
/* ---- the progress and recipe book of a player the integrated / dedicated server serves ----
 * advancements.c keeps one PlayerAdvancements and one RecipeBookServer for the local client (which the
 * GuiScreenAdvancements and GuiRecipeBook read) and one of each per served player, hung off that player's
 * ServerProgress (server.h).  Every trigger picks the set from the Player it is given, so the two never meet. */
void advancements_tick_player(Player *p);             /* the per-tick triggers, for one served player */
void adv_player_free(void *progress);                 /* ServerProgress teardown (server_players.c) */
void adv_recipe_book_player_free(void *book);
int  adv_player_load(Player *p, const char *path);    /* <world>/advancements/<uuid>.json */
int  adv_player_reload(Player *p, const char *path);  /* PlayerAdvancements.reload (/reload): start over, load again */
int  adv_player_save(Player *p, const char *path);
int  adv_player_dirty(Player *p);
/* PlayerAdvancements.flushDirty, once a tick: 1 when an SPacketAdvancementInfo goes out, with its three parts in the
 * packet's own order (the HashMaps its constructor builds); free it with adv_flush_free */
typedef struct AdvFlush {
    int first_sync;
    Advancement **added; int n_added;        /* advancementsToAdd */
    Advancement **removed; int n_removed;    /* advancementsToRemove (their ids) */
    Advancement **progress; int n_progress;  /* progressUpdates */
} AdvFlush;
int  adv_player_flush(Player *p, AdvFlush *f);
void adv_flush_free(AdvFlush *f);
/* PlayerAdvancements.setSelectedTab (CPacketSeenAdvancements OPENED_TAB with a known id): 1 when the tab changed and
 * SPacketSelectAdvancementsTab goes out with *tab (NULL: none) */
int  adv_player_select_tab(Player *p, Advancement *a, const char **tab);
/* the SPacketAdvancementInfo / SPacketRecipeBook views of a served player (server_send.c walks these) */
int  adv_player_obtained(Player *p, const Advancement *a, int criterion, int64_t *when);
int  adv_player_is_done(Player *p, const Advancement *a);
int  adv_player_has_progress(Player *p, const Advancement *a);
/* RecipeBookServer of a served player: the same four calls the local book answers, for one Player */
int  adv_player_recipe_unlocked(Player *p, const char *recipe);
/* RecipeBookServer.remove's book half: locks the recipes of names the book has; *removed gets those (malloc'd) */
int  adv_player_recipe_lock(Player *p, const char *const *names, int n, char ***removed);
int  adv_player_recipe_is_new(Player *p, const char *recipe);
void adv_player_recipe_mark_seen(Player *p, const char *recipe);
void adv_player_recipe_book_settings(Player *p, int gui_open, int filtering);
int  adv_player_recipe_book_gui_open(Player *p);
int  adv_player_recipe_book_filtering(Player *p);
Nbt *adv_player_recipe_book_write(Player *p, const char *name);
void adv_player_recipe_book_read(Player *p, const Nbt *tag);
/* the recipes unlocked since the last call, for SPacketRecipeBook ADD (PlayerAdvancements / RecipeBookServer) */
int  adv_player_take_new_recipes(Player *p, char ***names);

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

/* ---------------------------------------------------------------- GUI (gui_advancements.c) */
Screen *screen_advancements(void);
void gui_advancements_select_tab(const char *id);   /* GuiScreenAdvancements.setSelectedTab: that root's tab */
void toasts_add_advancement(const Advancement *a);
void toasts_clear(void);
void toasts_draw(Game *g, float partial);

#endif
