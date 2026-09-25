/* mods.h - the Lua modding API: the mod loader, the event bus and the registries mods add to.
 *
 * SHAPE. This is Forge's shape, not Forge's code. A mod is a directory or a .zip under <gamedir>/mods holding a
 * mod.json manifest and a Lua entry point. Mods are sorted by their declared dependencies and loaded in that
 * order; each one runs in a shared LuaJIT state, in a sandbox with no io, os.execute or package loader, and
 * behind an error boundary - a mod that raises an error is disabled and named, together with the Lua line, and
 * the game carries on. Registration happens during loading (Forge's preInit / RegistryEvent), so the registries
 * are frozen by the time the world exists; everything after that is the event bus.
 *
 * THREADING. Lua runs on the game thread and only on the game thread. The chunk mesher (render_chunks.c), the
 * region writer (region.c), the socket readers (net_socket.c) and the audio mixer are all separate threads and
 * none of them may fire an event or touch the Lua state: mods_fire records the game thread at startup and
 * refuses (loudly) anything else, rather than corrupting the state and crashing somewhere unrelated. The
 * integrated server ticks inside the client's run_tick on the same thread, so server-side events are fine.
 *
 * NOTHING LOADED, NOTHING HAPPENS. Every entry point here begins with a check on mods_active(), which is 0 until
 * a mod has actually been loaded. With an empty (or missing) mods directory, or in a build without LuaJIT, the
 * hooks in world/player/server code are a load, a compare and a branch, and no engine behaviour - no RNG draw,
 * no allocation, no iteration order - differs from the tree before any of this existed. That is the bar: vanilla
 * must be bit-identical.
 *
 * WHAT IS NOT HERE YET. This is the first slice, not Forge. See docs/manual ch. 19 for the roadmap: capabilities,
 * network channels, the ore dictionary, recipe and worldgen registration, tile entities, entity types and the
 * client rendering hooks are all named there with what each one needs.
 */
#ifndef SC_MODS_H
#define SC_MODS_H

#include <stddef.h>
#include <stdint.h>

struct World;
struct Entity;
struct Game;
struct Item;

/* ---- lifecycle ---------------------------------------------------------------------------------------------
 * The order matters and is fixed by the engine's own startup, which is why these are five calls and not one:
 *
 *   mods_init(game_dir)     game.c, before blocks_init: finds the mods, sorts them, creates the Lua state and
 *                           runs every entry point. All sc.blocks.register / sc.items.register calls happen here.
 *   mods_register_blocks()  block.c, from blocks_init after blocks_register_all: turns the queued block
 *                           registrations into real Block objects, so the post-pass and legacy id table see them.
 *   mods_register_items()   item.c, from item_init at the end: the same for items and for block items.
 *   mods_lang()             gui.c, from i18n_load at the end: mod display names into the translation table.
 *   mods_start(g)           game.c, after the models and the atlas are up: fires the "ready" lifecycle event.
 */
void mods_init(const char *game_dir);
void mods_register_blocks(void);
void mods_register_items(void);
void mods_register_entities(void);   /* entity_types.c, after the vanilla types */
void mods_lang(void);

/* The three above are reached through a pointer rather than by name, and mods_init is what sets them. block.c,
 * item.c and gui.c are linked into programs that have no mod loader at all - the particle, network and chunk
 * renderer tests build a handful of modules and nothing else - and a direct call would drag mods.o, and with it
 * LuaJIT, into every one of them. This is the same shape as item.c's g_tile_prepare_save_hook and for the same
 * reason. NULL until mods_init runs, which is before blocks_init. */
extern void (*g_mods_blocks_hook)(void);
extern void (*g_mods_items_hook)(void);
extern void (*g_mods_lang_hook)(void);
void mods_start(struct Game *g);
void mods_shutdown(void);

/* 0 when no mod is loaded. Every hook below returns immediately on 0. */
int  mods_active(void);
int  mods_count(void);                      /* loaded mods */
const char *mods_id_at(int i);
const char *mods_version_at(int i);
/* the manifest's "name" and "description", for the mods screen; never NULL */
const char *mods_name_at(int i);
const char *mods_desc_at(int i);
/* the mods that were found but refused to load, with why - the mod list screen and the log use this */
int  mods_failed_count(void);
const char *mods_failed_at(int i, const char **reason);

/* ---- the event bus -----------------------------------------------------------------------------------------
 * Forge's shape: a listener registers for a named event at one of five priorities, sees the event in priority
 * order, and may cancel a cancellable one. A cancelled event stops there unless a listener asked to see cancelled
 * events too. The engine fires an event by filling in a ModEvent and calling mods_fire; the return value is 1
 * when the event was not cancelled, i.e. "go ahead".
 */
enum {
    MOD_EV_TICK,          /* i0: 0 = start of tick, 1 = end. Not cancellable. */
    MOD_EV_BLOCK_BREAK,   /* w, entity (the breaker, may be NULL), x/y/z, i0 = BState. Cancellable. */
    MOD_EV_BLOCK_PLACE,   /* w, entity, x/y/z, i0 = item id being placed. Cancellable. */
    MOD_EV_PLAYER_JOIN,   /* s0 = player name. Not cancellable. */
    MOD_EV_CHAT,          /* s0 = sender, s1 = message; a listener may replace it. Cancellable. */
    MOD_EV_COUNT
};

/* five levels, highest first, exactly as Forge orders them */
enum { MOD_PRIO_HIGHEST, MOD_PRIO_HIGH, MOD_PRIO_NORMAL, MOD_PRIO_LOW, MOD_PRIO_LOWEST, MOD_PRIO_COUNT };

typedef struct ModEvent {
    int type;
    int cancellable;
    int cancelled;
    struct World *w;
    struct Entity *entity;
    int x, y, z;
    int i0, i1;
    const char *s0, *s1;
    char *replacement;    /* a listener's replacement for s1; malloc'd, owned by the caller of mods_fire */
} ModEvent;

int  mods_fire(ModEvent *ev);       /* returns !ev->cancelled; 1 when no mod is loaded */

/* the engine's call sites, each a no-op returning "go ahead" when no mod is loaded */
void mods_event_tick(int phase);
int  mods_event_block_break(struct World *w, struct Entity *breaker, int x, int y, int z, uint32_t state);
int  mods_event_block_place(struct World *w, struct Entity *placer, int x, int y, int z, int item_id);
void mods_event_player_join(const char *name);
/* returns 0 when a mod cancelled the message; *out, when non-NULL on return, is a malloc'd replacement text */
int  mods_event_chat(const char *sender, const char *message, char **out);

/* A C listener, for tests and for the Lua trampoline. Returns nothing; cancel through ev->cancelled. */
typedef void (*ModListener)(void *ctx, ModEvent *ev);
void mods_listen(int type, int priority, int receive_cancelled, ModListener fn, void *ctx);
void mods_listeners_clear(void);    /* tests */

/* ---- registries --------------------------------------------------------------------------------------------
 * Filled by the Lua API during loading and drained by mods_register_blocks / mods_register_items. Block ids are
 * taken from 256 upwards (vanilla 1.12.2 stops at 255) and item ids from 2268 (vanilla's last item is 2267), so
 * no mod can ever take an id the vanilla registries want.
 */
#define MOD_BLOCK_ID_FIRST 256
#define MOD_ITEM_ID_FIRST  2268

typedef struct ModBlockDef {
    char mod[64], name[64];       /* "examplemod", "copper_block" */
    char texture[96];             /* file name under the mod's assets/textures, without .png */
    char display[128];
    float hardness, resistance;
    int light;                    /* 0..15 */
    int sound;                    /* SoundTypeId */
    int opaque;                   /* a full opaque cube (the default) or a see-through one */
    int material;                 /* index into mods.c's material table (mods_material_index) */
    char drop[96];                /* item registry name to drop, empty = itself */
    int drop_count;
    char tab[64];                 /* creative tab: a vanilla name, a mod tab id, "none", or "" for the mod's own */
    int id;                       /* filled in by mods_register_blocks */
} ModBlockDef;

typedef struct ModItemDef {
    char mod[64], name[64];
    char texture[96];
    char display[128];
    int max_stack;
    int has_use;                  /* the Lua side has an on_use function for it */
    int block_id;                 /* >= 0: this is the item form of a mod block */
    char tab[64];                 /* as ModBlockDef.tab */
    int id;                       /* filled in by mods_register_items */
} ModItemDef;

/* ---- entities ------------------------------------------------------------------------------------------------
 * Forge's EntityRegistry.registerModEntity: a class, a registry name, a numeric id, and the mob is in EntityList
 * beside the vanilla ones. A mod mob here is a vanilla mob's behaviour with different numbers and a different
 * look - `base` names the vanilla type whose virtual methods it starts from, which is what a Forge mod that
 * extends EntityZombie gets for free and what one that extends EntityMob writes out by hand.
 *
 * Legacy ids start at 300: vanilla's highest EntityList id is 200 (EntityPolarBear is 102, the shulker 69, the
 * ender crystal 200), so no mod can take one. SPacketSpawnMob writes the type as a varint, so the width is fine.
 *
 * RENDERING. A mod mob reuses a vanilla mob's model, named by `model`. Writing a model means writing a
 * ModelBase subclass in C (model_entity.h), which is not something a Lua manifest can express; `texture`
 * re-skins the borrowed model, which is what most Forge mobs of this shape do anyway. An unknown model name is
 * an error at load rather than an invisible mob at run time.
 */
#define MOD_ENTITY_ID_FIRST 300

typedef struct ModEntityDef {
    char mod[64], name[64];       /* "coppercraft", "copper_golem" */
    char display[128];            /* entity.<mod>.<name>.name */
    char base[64];                /* vanilla type to inherit behaviour from: "zombie", "pig", ... */
    char model[64];               /* vanilla type whose renderer to borrow; "" = the base's */
    char texture[96];             /* assets/textures/entity/<texture>.png; "" = the borrowed renderer's own */
    float width, height;
    float health, speed, attack_damage;
    int category;                 /* CAT_* spawn bucket */
    int flags;                    /* ETF_* (ETF_LIVING and ETF_AI are added for you) */
    int egg_primary, egg_secondary;   /* 0/0 = no spawn egg */
    int legacy_id;                /* filled in by mods_register_entities */
} ModEntityDef;

/* ---- dimensions ----------------------------------------------------------------------------------------------
 * Forge's DimensionManager.registerDimension: an id, a DimensionType and a WorldProvider. The provider is where
 * a Forge mod puts its sky colour, fog, respawn rules and chunk generator; here those are fields, and the
 * generator is one of the three the engine already has rather than a new one, because a new generator is a
 * ChunkGeneratorOverworld-sized piece of work and not a manifest entry.
 *
 * Ids start at 2: -1, 0 and 1 are the nether, the overworld and the end, and vanilla's save layout puts every
 * other dimension in DIM<n> beside them, which is what happens here too.
 */
#define MOD_DIM_ID_FIRST 2

enum { MOD_GEN_OVERWORLD, MOD_GEN_FLAT, MOD_GEN_NETHER, MOD_GEN_END };

typedef struct ModDimensionDef {
    char mod[64], name[64];
    char display[128];
    int id;                       /* the dimension number: assigned from MOD_DIM_ID_FIRST when 0 */
    int generator;                /* MOD_GEN_* */
    char flat_preset[256];        /* MOD_GEN_FLAT: a generatorOptions string, "" = the vanilla default */
    int has_sky;                  /* WorldProvider.hasSkyLight */
    int sky_color;                /* 0xRRGGBB, -1 = the overworld's time-of-day sky */
    int fog_color;                /* 0xRRGGBB, -1 = the generator's own */
    float light_brightness;       /* WorldProvider.setDimension's ambient floor, as the nether's 0.1 */
    int respawn_here;             /* WorldProvider.canRespawnHere */
} ModDimensionDef;

/* ---- screens -------------------------------------------------------------------------------------------------
 * Forge's IGuiHandler: a mod calls player.openGui(mod, id, world, x, y, z) and FML asks the handler for a
 * Container (server) and a GuiContainer (client). A mod screen here is a chest-shaped container of `rows` x 9
 * slots over storage the mod owns, drawn with vanilla's generic_54 background - which is what the large majority
 * of Forge mod screens are. on_click fires after a slot changes, so a mod can implement a machine.
 *
 * The storage is per screen definition, not per block: one shared inventory, like an ender chest rather than a
 * chest. Per-position storage needs a tile entity, which is on the list in ch. 19 and not here yet.
 */
typedef struct ModGuiDef {
    char mod[64], name[64];
    char title[128];
    int rows;                     /* 1..6, as generic_54 allows */
    int has_click;                /* the Lua side has an on_click function */
    int index;                    /* filled in by mods_register_guis */
} ModGuiDef;

/* Called by the Lua API. Return 0 and fill *err when the definition is rejected. */
int mods_queue_block(const ModBlockDef *def, const char **err);
int mods_queue_item(const ModItemDef *def, const char **err);
int mods_queue_entity(const ModEntityDef *def, const char **err);
int mods_queue_dimension(ModDimensionDef *def, const char **err);   /* fills def->id when it was 0 */
int mods_queue_gui(const ModGuiDef *def, const char **err);
int mods_category_index(const char *name);   /* "monster", "creature", "ambient", "water", "misc"; -1 unknown */

/* read by the engine where they are used: dimension.c / gen.c for dimensions, gui_containers.c for screens */
int mods_dimension_count(void);
const ModDimensionDef *mods_dimension_at(int i);
const ModDimensionDef *mods_dimension_by_id(int id);
int mods_gui_count(void);
const ModGuiDef *mods_gui_at(int i);
const ModGuiDef *mods_gui_find(const char *mod, const char *name);
const ModEntityDef *mods_entity_def_by_id(int legacy_id);
/* gui_containers.c defines these and mods_init assigns them, the way g_mods_creative_hook works: the GUI is
 * linked into programs with no mod loader. lookup fills *storage with the screen's rows*9 stacks. */
struct ItemStack;
extern const ModGuiDef *(*g_mods_gui_lookup_hook)(int index, struct ItemStack **storage);
extern void (*g_mods_gui_click_hook)(int index);
/* game.c assigns these two at start-up, so mods.o does not drag the client into test_mods. */
/* render_mobs.c defines these and mods_init assigns them: a mod mob borrows a vanilla renderer. */
/* gen.c defines this one: a mod dimension chooses one of the engine's generators. */
extern const ModDimensionDef *(*g_mods_dimension_by_id_hook)(int id);
/* server_net.c defines this one: which of the server's world slots a mod dimension uses (sv_dim_index). */
extern int (*g_mods_dim_slot_hook)(int dim);
extern int (*g_mods_entity_count_hook)(void);
extern const ModEntityDef *(*g_mods_entity_at_hook)(int i);
extern int (*g_mods_open_gui_impl)(int index);        /* show the mod screen; 0 when it could not be shown */
extern int (*g_mods_change_dimension_impl)(int dim);  /* game_change_dimension */
int mods_open_gui(int index);
int mods_change_dimension(int dim, const char **err);
int mods_material_index(const char *name);   /* "rock", "wood", "glass", ... ; -1 when unknown */
int mods_sound_index(const char *name);      /* "stone", "wood", "cloth", ... ; -1 when unknown */

/* ---- the creative menu -------------------------------------------------------------------------------------
 * Forge's shape again. An item declares exactly one creative tab - one of vanilla's, or one the mod defines
 * itself with sc.creative.tab - and the search tab shows everything whatever tab it is on. Registering an item
 * is therefore not enough to see it: it has to say where it belongs, exactly as a Forge mod calls
 * setCreativeTab.
 *
 * ONE DELIBERATE DIFFERENCE FROM FORGE. A Forge item with no setCreativeTab appears in no tab at all and can
 * only be reached with /give. That is a trap, and it is the one this API was reported for: the mod loads, the
 * item exists, and there is no way to find it. So an item that names no tab here goes on its own mod's tab,
 * which is what a Forge mod writes out by hand anyway; tab = "none" is how a mod asks for Forge's default.
 *
 * TAB INDICES. 0..11 are vanilla's CreativeTabs, in vanilla's order, and gui_inventory.c's TAB_LABELS is the
 * same list; a mod's own tab is MOD_TAB_FIRST + n. Nothing here renumbers a vanilla tab, so a game with no mods
 * has exactly twelve tabs on one page and is the game it was.
 */
#define MOD_TAB_NONE  (-1)
#define MOD_TAB_FIRST 12

typedef struct ModCreativeItem {
    int item_id;
    int tab;                      /* 0..11 vanilla, >= MOD_TAB_FIRST the mod's own */
} ModCreativeItem;

typedef struct ModCreativeTab {
    char id[64];                  /* "examplemod": the i18n key is itemGroup.<id> */
    char label[128];              /* what that key is filled in with when the mod gave no .lang entry */
    int icon_item;                /* item id for the tab button; 0 = the first item on the tab */
} ModCreativeTab;

typedef struct ModCreative {
    const ModCreativeItem *items;
    int item_count;
    const ModCreativeTab *tabs;
    int tab_count;
} ModCreative;

/* gui_inventory.c reaches this through a pointer rather than by name, for exactly the reason g_mods_blocks_hook
 * above is one: the GUI is linked into test programs that have no mod loader, and a direct call would drag
 * mods.o and LuaJIT into every one of them. NULL until mods_init runs. Never returns NULL when called. */
extern const ModCreative *(*g_mods_creative_hook)(void);
const ModCreative *mods_creative(void);

/* "buildingBlocks", "decorations", "redstone", "transportation", "misc", "food", "tools", "combat", "brewing"
 * -> 0..10; -1 for anything else, including vanilla's two non-item tabs (hotbar, inventory). */
int mods_creative_vanilla_tab(const char *name);

/* sc.creative.tab: declares a tab of the mod's own. icon is an item registry name ("examplemod:copper_block")
 * and may be empty, in which case the first item that lands on the tab is its icon. Like every other registry
 * call this only works while the mod loads, and a tab has to exist before an item names it - the same order
 * Forge needs, where the CreativeTabs object is constructed before setCreativeTab is handed it. */
int mods_creative_tab_declare(const char *mod, const char *id, const char *label, const char *icon, const char **err);

/* ---- .jar mods this build did not take ----------------------------------------------------------------------
 * A .jar in the mods directory is a Forge mod and never a Lua one. The Forge layer picks it up in a build that
 * has one; in a build that does not - or one where the JVM or the shim jar is missing - it is loaded by nobody,
 * and a log warning is not enough, so the mods screen lists it with forge_status() as the reason. */
int mods_jar_count(void);
const char *mods_jar_at(int i);

/* --no-mods, for a player recovering from a bad mod and for the test that proves vanilla is untouched */
void mods_disable(void);

/* item.c asks these for the two things it cannot do itself for a mod item */
int  mods_item_use_on_block(const struct Item *it, struct Entity *player, struct World *w,
                            int x, int y, int z, int hand, int face, float hx, float hy, float hz);
int  mods_item_right_click(const struct Item *it, struct World *w, struct Entity *player, int hand);
/* model.c asks this for an item no vanilla table names: "examplemod/copper_ingot", or NULL */
const char *mods_item_model_name(int item_id, int damage);

/* ---- the Lua runtime (mod_lua.c) ----------------------------------------------------------------------------
 * Split out so that everything above builds, and is testable, in a build with no LuaJIT: then these are the stubs
 * at the bottom of mod_lua.c and mods_init finds no runtime to load anything with.
 */
int  modlua_available(void);
int  modlua_open(void);                                   /* creates the state; 0 on failure */
void modlua_close(void);
/* Runs one mod's entry chunk. src is the Lua text, chunkname is what errors are reported against
 * ("@examplemod/init.lua"). Returns 0 and fills err (a static buffer) with "file:line: message". */
int  modlua_run(const char *mod_id, const char *chunkname, const char *src, size_t len, const char **err);
/* Fires a lifecycle phase ("init", "ready", "shutdown") at every mod that registered a handler. */
void modlua_lifecycle(const char *phase);
/* The trampoline the event bus calls; exported so mods.c can register it once per event type. */
void modlua_dispatch(void *ctx, ModEvent *ev);
/* an item's on_use callback; returns 1 when the mod handled it */
int  modlua_item_use(const char *mod_id, const char *item_name, const char *which,
                     struct Entity *player, struct World *w, int x, int y, int z);
/* a mod screen's on_click, after a slot changed */
void modlua_gui_click(const char *mod_id, const char *gui_name);

#endif
