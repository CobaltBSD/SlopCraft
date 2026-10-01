/* mods.h - the Lua modding API: the mod loader, the event bus and the registries mods add to.
 *
 * SHAPE. This is Forge's shape, not Forge's code. A mod is a directory or a .zip under <gamedir>/mods holding a
 * mod.json manifest and a Lua entry point. Mods are sorted by their declared dependencies and loaded in that
 * order; each one runs in a shared LuaJIT state, in a sandbox with no io, os.execute or package loader, and
 * behind an error boundary - a mod that raises an error is disabled and named, together with the Lua line, and
 * the game carries on. Registration happens during loading (Forge's preInit / RegistryEvent), so the registries
 * are frozen by the time the world exists; everything after that is the event bus.
 *
 * THREADING. The integrated server ticks on a thread of its own, so mod code runs on two threads: the client's
 * (its world, its screens, its drawing) and the server's (the server's worlds, commands, packets from players).
 * Neither front end is reentrant across threads - one Lua state, one JVM's worth of mod objects - so every call
 * into them holds the bus lock (mods_lock: recursive, one owning thread at a time), and the other thread waits.
 * With Lua mods loaded the server's thread also holds a second lock, the tick lock, across each whole tick
 * (server_net.c), and on the client's thread every entry that may run Lua takes it before the bus lock; so the Lua
 * state only ever sees the server's worlds where they are whole - between two ticks, or between two chunks a tick
 * loads - whichever thread it runs on: what the client's thread runs (the tick event, sc.schedule,
 * drawing, key bindings) may read and change them as it did when the server ticked on the client's thread. The Forge
 * layer's calls, which only reach the world of their own side, take the bus lock alone (mods_lock_forge) and do not
 * wait for the server's tick. The Lua API's client-only effects (sc.chat, sc.gui.open) asked for on the server's
 * thread are run on the client's at its next frame. The chunk mesher, the region writer, the terrain generation
 * workers, the socket readers and the audio mixer never call a mod.
 *
 * NOTHING LOADED, NOTHING HAPPENS. Every entry point here begins with a check on mods_active(), which is 0 until
 * a mod has actually been loaded. With an empty (or missing) mods directory, or in a build without LuaJIT, the
 * hooks in world/player/server code are a load, a compare and a branch, and no engine behaviour - no RNG draw,
 * no allocation, no iteration order - differs from the tree before any of this existed. That is the bar: vanilla
 * must be bit-identical.
 *
 * BEYOND THE REGISTRIES. Both front ends - the Lua API and the Forge layer - reach the same engine layers for what
 * Forge has beyond registries and events, so a feature one has the other has too: block states (ModBlockDef.props)
 * and block behaviour (ModBlockHooks), tile entities (mods_tiles.c), named network channels and chunk generators
 * (mods_net.c), sprites and baked models (mods_models.c), drawing in the world and on the HUD (mods_draw.c), key
 * bindings (mods_key_*), world load / save / unload events; capabilities and coremods are each front end's own
 * (Forge's capability system and class transformers; the Lua API's sc.capabilities and sc.core). Recipes, the ore
 * dictionary, ore generation, commands, configuration and the events below are here as well.
 */
#ifndef SC_MODS_H
#define SC_MODS_H

#include <stddef.h>
#include <stdint.h>

struct World;
struct Entity;
struct EntityType;
struct Game;
struct Item;
struct Block;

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
    /* the rest of Forge's everyday events, each at the point Forge fires it (see its mods_event_* below) */
    MOD_EV_PLAYER_LEAVE,      /* PlayerLoggedOutEvent: s0 = player name, entity. */
    MOD_EV_PLAYER_RESPAWN,    /* PlayerRespawnEvent: s0, entity, i0 = 1 when leaving the End. */
    MOD_EV_DIMENSION_CHANGE,  /* PlayerChangedDimensionEvent: s0, entity, i0 = from, i1 = to. */
    MOD_EV_ENTITY_DEATH,      /* LivingDeathEvent: entity, s0 = damage type, other = the killer (or NULL). Cancellable. */
    MOD_EV_ENTITY_HURT,       /* LivingHurtEvent: entity, s0 = damage type, other = the source, f0 = the amount,
                               * which a listener may change. Cancellable. */
    MOD_EV_ENTITY_SPAWN,      /* EntityJoinWorldEvent, logical server only: w, entity. Cancellable (the entity is
                               * removed at once). */
    MOD_EV_ITEM_USE,          /* PlayerInteractEvent.RightClickItem: w, entity (player), i0 = item id, i1 = hand.
                               * Cancellable. */
    MOD_EV_BLOCK_INTERACT,    /* PlayerInteractEvent.RightClickBlock: w, entity, x/y/z, i0 = BState, i1 = face.
                               * Cancellable. */
    MOD_EV_ATTACK_ENTITY,     /* AttackEntityEvent: w, entity (the attacking player), other (the target). Cancellable. */
    MOD_EV_ITEM_PICKUP,       /* EntityItemPickupEvent: w, entity (player), other (the item), i0 = item id,
                               * i1 = count. Cancellable. */
    MOD_EV_ITEM_CRAFTED,      /* ItemCraftedEvent: entity (player), i0 = item id, i1 = count. */
    MOD_EV_ITEM_SMELTED,      /* ItemSmeltedEvent: entity (player), i0 = item id, i1 = count. */
    MOD_EV_EXPLOSION,         /* ExplosionEvent.Start: w, entity (the exploder, or NULL), x/y/z, f0 = strength.
                               * Cancellable. */
    MOD_EV_COMMAND,           /* CommandEvent: s0 = sender, s1 = the command line (without the slash). Cancellable. */
    MOD_EV_SERVER_START,      /* FMLServerStartedEvent: s0 = the world's name. */
    MOD_EV_SERVER_STOP,       /* FMLServerStoppingEvent. */
    /* the client's input, as Forge's InputEvent fires it: a key or a mouse button went down or up while the player
     * was in the world with no screen open (Minecraft.runTickKeyboard / runTickMouse) */
    MOD_EV_KEY_INPUT,         /* KeyInputEvent / MouseInputEvent: i0 = LWJGL key code (a mouse button is -100 + button),
                               * i1 = 1 pressed, 0 released. */
    /* a world's life, as WorldEvent: the server opened one (or the client joined one), saved it, is closing it */
    MOD_EV_WORLD_LOAD,        /* WorldEvent.Load: w. */
    MOD_EV_WORLD_SAVE,        /* WorldEvent.Save: w, after the engine wrote its chunks and level.dat. */
    MOD_EV_WORLD_UNLOAD,      /* WorldEvent.Unload: w, before it is freed. */
    MOD_EV_CHUNK_WATCH,       /* ChunkWatchEvent.Watch / UnWatch, server only: w, entity (the player), x/z = the chunk,
                               * i0 = 1 when its data has just gone out to the player, 0 when it was unloaded there. */
    MOD_EV_ENTITY_ATTACKED,   /* LivingAttackEvent, server only, before anything of the hit is worked out: entity,
                               * s0 = damage type, other = the source, f0 = the amount. Cancellable (no hit at all). */
    /* the logical server's own tick, on the server's thread (the integrated server's, or the client's when it has
     * none), as FML's ServerTickEvent and WorldTickEvent bracket MinecraftServer.tick and each WorldServer's tick */
    MOD_EV_SERVER_TICK,       /* i0: 0 = start, 1 = end. Not posted while the integrated server is paused. */
    MOD_EV_WORLD_TICK,        /* w (a server world), i0: 0 = start, 1 = end. */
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
    char *component;      /* a chat event's whole line as a listener set it (ServerChatEvent.setComponent): JSON,
                           * malloc'd, owned by the caller of mods_fire */
    struct Entity *other; /* the second entity an event names: a target, a killer, an item */
    float f0;             /* an amount: damage, explosion strength */
    int result;           /* what a listener decided besides cancelling: a block interaction's
                           * PlayerInteractEvent.RightClickBlock useBlock (bit 0) / useItem (bit 1) DENY */
} ModEvent;

int  mods_fire(ModEvent *ev);       /* returns !ev->cancelled; 1 when no mod is loaded */
/* The lock every entry into the mods' code holds - the Lua state and the Java side are one-thread-at-a-time, and
 * both the client's thread and the integrated server's reach them. Reentrant for the thread that holds it.
 * mods_lock is for an entry that may run Lua: on the client's thread it also waits for the tick lock the server's
 * thread holds across its tick (mods.c). mods_lock_forge is for one that cannot - the Forge layer's calls - and
 * takes the bus lock alone. mods_unlock ends either. */
void mods_lock(void);
void mods_lock_forge(void);
void mods_unlock(void);
/* mods_lock if it can be had without waiting (1), else nothing (0) */
int  mods_lock_try(void);
/* game.c, once a frame before the ticks: what the mods' handlers on the server's thread queued for the client */
void mods_client_frame(void);
/* The integrated server's thread with Lua mods loaded (server_net.c): the tick lock is in use, and the thread holds
 * it around everything it runs. */
void mods_tick_set_in_use(int on);
void mods_tick_hold(void);
void mods_tick_release(void);
/* The server's thread, between two ticks it runs holding the tick lock, or two chunks it generates: a thread waiting
 * for it goes first, and has it until its frame is done - game.c calls mods_lock_turn_end after each swap. */
void mods_lock_yield(void);
void mods_lock_turn_end(void);
/* Let go of both locks however deep this thread holds them, and take them back (the value is opaque). */
int  mods_lock_release_all(void);
void mods_lock_restore(int depth);
/* SC_TICKLOG: the client thread's waits for the lock since the last call (seconds in all, the longest, how many) */
void mods_lock_client_waits(double *total_s, double *max_s, int *count);

/* the engine's call sites, each a no-op returning "go ahead" when no mod is loaded */
void mods_event_tick(int phase);
void mods_event_server_tick(int phase);                     /* server_net.c, on the server's thread */
void mods_event_world_tick(struct World *w, int phase);     /* server_net.c sv_tick_world */
int  mods_event_block_break(struct World *w, struct Entity *breaker, int x, int y, int z, uint32_t state);
int  mods_event_block_place(struct World *w, struct Entity *placer, int x, int y, int z, int item_id);
void mods_event_player_join(const char *name);
/* returns 0 when a mod cancelled the message; *out, when non-NULL on return, is a malloc'd replacement text */
int  mods_event_chat(const char *sender, const char *message, char **out);
/* ... and the line a listener replaced whole (Forge's ServerChatEvent.setComponent): *component gets its JSON
 * (malloc'd), or NULL when the line is still "chat.type.text" with the sender and the (maybe rewritten) message */
int  mods_event_chat_ex(const char *sender, const char *message, char **out, char **component);
void mods_event_player_leave(const char *name, struct Entity *player);
void mods_event_player_respawn(const char *name, struct Entity *player, int end_exit);
void mods_event_dimension_change(const char *name, struct Entity *player, int from, int to);
/* 0: a mod cancelled it. The hurt event's amount comes back through *amount. */
int  mods_event_entity_death(struct Entity *e, const char *damage_type, struct Entity *killer);
int  mods_event_entity_attacked(struct Entity *e, const char *damage_type, struct Entity *source, float amount);
/* the same three with the damage's immediate source too (the arrow of a shot, where source is the shooter): i1 of
 * the event is its id + 1, 0 without one */
int  mods_event_entity_death_by(struct Entity *e, const char *damage_type, struct Entity *killer, struct Entity *immediate);
int  mods_event_entity_hurt_by(struct Entity *e, const char *damage_type, struct Entity *source, struct Entity *immediate,
                               float *amount);
int  mods_event_entity_attacked_by(struct Entity *e, const char *damage_type, struct Entity *source,
                                   struct Entity *immediate, float amount);
int  mods_event_entity_hurt(struct Entity *e, const char *damage_type, struct Entity *source, float *amount);
int  mods_event_entity_spawn(struct World *w, struct Entity *e);
int  mods_event_item_use(struct World *w, struct Entity *player, int item_id, int hand);
int  mods_event_block_interact(struct World *w, struct Entity *player, int x, int y, int z, uint32_t state, int face);
/* the same, with what the listeners denied (ModEvent.result) in *deny */
int  mods_event_block_interact_ex(struct World *w, struct Entity *player, int x, int y, int z, uint32_t state, int face, int *deny);
int  mods_event_attack_entity(struct World *w, struct Entity *player, struct Entity *target);
int  mods_event_item_pickup(struct World *w, struct Entity *player, struct Entity *item, int item_id, int count);
void mods_event_item_crafted(struct Entity *player, int item_id, int count);
void mods_event_item_smelted(struct Entity *player, int item_id, int count);
int  mods_event_explosion(struct World *w, struct Entity *exploder, double x, double y, double z, float strength);
int  mods_event_command(const char *sender, const char *line);
void mods_event_server(int started, const char *world_name);
void mods_event_key_input(int code, int down);   /* game.c, in the world with no screen open */
/* world.c, server_net.c and net_client.c reach this through g_mods_world_hook (0 load, 1 save, 2 unload) */
extern void (*g_mods_world_hook)(struct World *w, int what);
/* server_chunks.c reaches this through g_mods_chunk_watch_hook (PlayerChunkMapEntry's ChunkWatchEvent) */
extern void (*g_mods_chunk_watch_hook)(struct World *w, struct Entity *player, int cx, int cz, int watch);

/* ---- key bindings (both front ends: Forge's KeyBinding + ClientRegistry.registerKeyBinding, sc.keys) ----------
 * A mod's binding joins vanilla's in the Controls screen and options.txt (options.h, options_key_add). The handle
 * is the binding's index; is_down is KeyBinding.isKeyDown, consume is KeyBinding.isPressed (one press per call). */
/* owner: "forge", or "lua:<mod>" - one owner's name registered again is the same binding, another's is a binding of
 * its own (options_key_add) */
int  mods_key_register(const char *name, const char *category, int default_code, const char *owner);   /* -1: refused */
int  mods_key_is_down(int handle);
int  mods_key_consume(int handle);
int  mods_key_code(int handle);
void mods_key_set_code(int handle, int code);
const char *mods_key_name(int handle);
const char *mods_key_category(int handle);

/* ---- the rest of what a mod registers (the Lua API: mod_lua.c) ---- */
const char *mods_game_dir(void);            /* the game directory mods_init was given, for config/<mod>.cfg */

/* sc.worldgen.ore: a vein like vanilla's ores (WorldGenMinable), placed after vanilla's populate and the Forge
 * mods' generators with Forge's IWorldGenerator seeding, so neither vanilla's own generation nor a Forge mod's is
 * touched: a chunk's veins wait until it and its eight neighbours are populated (mods.c mods_populate) */
typedef struct ModOreDef {
    char block[160];              /* "mod:name", resolved when a chunk is populated */
    int meta;
    int dimension;
    int min_y, max_y;             /* the vein's centre, min_y <= y < max_y */
    int veins;                    /* per chunk */
    int size;                     /* blocks per vein, as vanilla's count */
    int replace;                  /* MINABLE_STONE, MINABLE_NETHERRACK or MINABLE_END_STONE (gen_biome.h) */
} ModOreDef;
int  mods_worldgen_ore_add(const ModOreDef *def, const char **err);
/* a front end's world generators (Forge's GameRegistry.generateWorld), run at the end of every populate, before the
 * ores above */
void mods_populate_listener(void (*fn)(struct World *w, int cx, int cz));
extern void (*g_mods_populate_hook)(struct World *w, int cx, int cz);   /* gen.c calls it; NULL without mods */
/* world.c calls it when a server chunk has been loaded and the chunks around it populated; NULL without mods */
extern void (*g_mods_chunk_loaded_hook)(struct World *w, int cx, int cz);

/* sc.net: a mod's messages between the client and the server, over the "SC|net" plugin channel. The two hooks are
 * set by mod_lua.c and called by the packet handlers (server_play.c, net_client.c): the payload is the mod id and
 * the channel as protocol strings, then the message bytes. */
extern void (*g_mods_net_server_hook)(const char *player, const uint8_t *data, size_t len);
extern void (*g_mods_net_client_hook)(const uint8_t *data, size_t len);

/* ---- named channels (mods_net.c) ---------------------------------------------------------------------------
 * A mod's own plugin channel, as Forge's NetworkRegistry.newChannel makes one: the channel name is the
 * SPacketCustomPayload / CPacketCustomPayload channel on the wire (at most 20 characters, the vanilla limit), and the
 * payload is the mod's bytes with nothing added - which is what FML sends, so a Forge mod's packets look here
 * exactly as they do between a Forge client and server. Both front ends open channels here: the Forge layer for
 * every NetworkRegistry channel (SimpleNetworkWrapper, FMLEventChannel, a raw newChannel), the Lua API for
 * sc.net.channel. A channel may have more than one receiver (a Lua mod listening in on a Forge mod's channel).
 *
 * Receiving: to_server is 1 on the server, where player_eid and player name the sender (the server's EntityPlayerMP);
 * 0 on the client, where they are -1 and NULL. Receivers run on the thread that handles the packet - the server's
 * for to_server, the client's otherwise. */
typedef void (*ModChannelFn)(void *ctx, const char *channel, int to_server, int player_eid, const char *player,
                             const uint8_t *data, size_t len);
int  mods_channel_open(const char *name, ModChannelFn fn, void *ctx, const char **err);
int  mods_channel_is_open(const char *name);
/* Forge's FMLOutboundHandler.OutboundTarget, the server-side ones: who gets a message */
enum { MOD_NET_ALL, MOD_NET_PLAYER, MOD_NET_DIMENSION, MOD_NET_AROUND, MOD_NET_TRACKING_POINT, MOD_NET_TRACKING_ENTITY };
typedef struct ModNetTarget {
    int kind;                     /* MOD_NET_* */
    int player_eid;               /* PLAYER: the player's entity id on the server */
    int dimension;                /* DIMENSION, AROUND, TRACKING_*: the dimension */
    double x, y, z, range;        /* AROUND (range) and TRACKING_POINT (x, z) */
    int entity_id;                /* TRACKING_ENTITY: the entity whose trackers get it */
} ModNetTarget;
/* The server's players a target selects, as entity ids; returns how many (at most cap are written). */
int  mods_channel_players(const ModNetTarget *t, int *eids, int cap);
/* server -> clients; returns the number of players it went to (0 with no server running) */
int  mods_channel_send(const char *name, const ModNetTarget *t, const uint8_t *data, size_t len);
/* client -> server; returns 0 when there is no connection */
int  mods_channel_send_to_server(const char *name, const uint8_t *data, size_t len);
/* The packet handlers call these for a channel no one else claims; 1 = a mod channel took it. */
struct ServerPlayer;
extern int (*g_mods_channel_server_hook)(struct ServerPlayer *sp, const char *channel, const uint8_t *data, size_t len);
extern int (*g_mods_channel_client_hook)(const char *channel, const uint8_t *data, size_t len);
void mods_channels_clear(void);   /* shutdown and tests */

/* ---- tile entities (mods_tiles.c) --------------------------------------------------------------------------
 * A mod block's per-position object: Forge's TileEntity, the Lua API's sc.tiles. The engine keeps a tile entity's
 * record (a compound in its chunk's TileEntities, id / x / y / z and the mod's data, as vanilla saves them); the live
 * object belongs to its front end, a provider, which the engine tells when one comes to be and goes away, and asks
 * for the current record when the chunk is saved, unloaded or sent to a client. See mods_tiles.c. */
struct Nbt;
struct Chunk;
struct ItemStack;
typedef struct ModTileProvider {
    /* one came to be at x,y,z: tag is its record read from disk or from the server (loaded), or NULL for a new one
     * (its block was just placed); the object is the provider's to make */
    void (*load)(void *ctx, struct World *w, int x, int y, int z, const struct Nbt *tag);
    /* it goes away: removed = 1 when its block was replaced, 0 when its chunk unloads (save has been asked first) */
    void (*unload)(void *ctx, struct World *w, int x, int y, int z, int removed);
    /* its record now (TileEntity.writeToNBT): a new compound the engine takes, with "id"; NULL = unchanged */
    struct Nbt *(*save)(void *ctx, struct World *w, int x, int y, int z);
    /* what a client is sent with the chunk (getUpdateTag); NULL = save's */
    struct Nbt *(*update_tag)(void *ctx, struct World *w, int x, int y, int z);
    /* the client world got a tag for it: action is SPacketUpdateTileEntity's (-1 for chunk data) */
    void (*client_data)(void *ctx, struct World *w, int x, int y, int z, const struct Nbt *tag, int action);
    /* its block changed state within the same provider: 1 keeps the object (!TileEntity.shouldRefresh); NULL = keep
     * while the block id is the same */
    int (*keep)(void *ctx, struct World *w, int x, int y, int z, uint32_t old_state, uint32_t new_state);
    void (*tick)(void *ctx, struct World *w);            /* once per tick of w (ITickable.update of its tiles) */
    void (*world_closed)(void *ctx, struct World *w);    /* w is being freed: forget everything in it */
    /* a command rewrote its record (/setblock or /fill with a tag, /blockdata, /clone): the live object reads it
     * (TileEntity.readFromNBT); NULL = it is made again from the record */
    void (*read)(void *ctx, struct World *w, int x, int y, int z, const struct Nbt *tag);
    /* its items on one side, as a hopper reaches them (Forge's IItemHandler, VanillaInventoryCodeHooks); NULL: none.
     * item_slots: how many slots that side has, -1 for no inventory there; item_insert leaves in *stack what it did
     * not take; item_extract puts up to amount from the slot in *out. side is a Facing; simulate changes nothing. */
    int  (*item_slots)(void *ctx, struct World *w, int x, int y, int z, int side);
    void (*item_insert)(void *ctx, struct World *w, int x, int y, int z, int side, struct ItemStack *stack, int simulate);
    void (*item_extract)(void *ctx, struct World *w, int x, int y, int z, int side, int slot, int amount, int simulate,
                         struct ItemStack *out);
    void *ctx;
} ModTileProvider;
int  mods_tile_provider(const ModTileProvider *p);                 /* the provider's index, -1 when full */
void mods_tile_block(int block_id, uint16_t metas, int provider);  /* these states carry the provider's tiles */
void mods_tile_id(const char *id, int provider);                   /* records with this id are the provider's */
int  mods_tile_state_provider(uint32_t state);                     /* -1: no mod tile entity */
int  mods_tile_provider_at(struct World *w, int x, int y, int z);
void mods_tile_mark_dirty(struct World *w, int x, int z);          /* TileEntity.markDirty: the chunk needs saving */
/* SPacketUpdateTileEntity to the players watching the chunk (a server world); 0 when not sent */
int  mods_tile_send_update(struct World *w, int x, int y, int z, int action, const struct Nbt *tag);
void mods_tiles_clear(void);
/* the engine's call sites, each NULL until a provider exists (the files that call them are linked into programs
 * without the mod layer): tileentity.c, world.c (and net_client.c for a received chunk), region.c, net_client.c,
 * server_net.c / game.c, server_chunks.c */
void mods_tile_block_changed(struct World *w, int x, int y, int z, uint32_t old_state, uint32_t new_state, int after);
void mods_tile_chunk(struct World *w, struct Chunk *c, int loaded);
void mods_tile_save_list(struct World *w, struct Nbt *list);
int  mods_tile_client_update(struct World *w, int x, int y, int z, int action, const struct Nbt *tag);
int  mods_tile_client_chunk_tag(struct World *w, const struct Nbt *tag);
void mods_tile_tick(struct World *w);
struct Nbt *mods_tile_update_tag(struct World *w, const struct Nbt *record);
void mods_tile_world_closed(struct World *w);
extern void (*g_mods_tile_changed_hook)(struct World *w, int x, int y, int z, uint32_t old_state, uint32_t new_state, int after);
extern void (*g_mods_tile_chunk_hook)(struct World *w, struct Chunk *c, int loaded);
extern void (*g_mods_tile_save_hook)(struct World *w, struct Nbt *list);
extern int  (*g_mods_tile_client_hook)(struct World *w, int x, int y, int z, int action, const struct Nbt *tag);
extern int  (*g_mods_tile_chunk_tag_hook)(struct World *w, const struct Nbt *tag);
extern void (*g_mods_tile_tick_hook)(struct World *w);
extern struct Nbt *(*g_mods_tile_update_tag_hook)(struct World *w, const struct Nbt *record);
extern void (*g_mods_world_closed_hook)(struct World *w);
/* commands.c: phase 0 before a command reads a tile entity's record (the live object's state is written to it),
 * phase 1 after it rewrote the record (the live object reads it); 0 when no mod's tile entity is there */
int mods_tile_command(struct World *w, int x, int y, int z, int phase);
extern int (*g_mods_tile_command_hook)(struct World *w, int x, int y, int z, int phase);
/* commands.c: Block.hasTileEntity of a mod's block (some of its states carry a provider's tile entity) */
int mods_tile_block_has(int block_id);
extern int (*g_mods_block_has_tile_hook)(int block_id);
/* tile_tick.c's hoppers (its g_mods_tile_item_*_hook): the items of the mod tile entity at x,y,z, through its
 * provider's item_* (-1 / nothing where there is none) */
int  mods_tile_item_slots(struct World *w, int x, int y, int z, int side);
void mods_tile_item_insert(struct World *w, int x, int y, int z, int side, struct ItemStack *stack, int simulate);
void mods_tile_item_extract(struct World *w, int x, int y, int z, int side, int slot, int amount, int simulate,
                            struct ItemStack *out);

/* ---- models (mods_models.c) ------------------------------------------------------------------------------------
 * A mod's own sprites and baked models - Forge's TextureStitchEvent / ModelBakeEvent, sc.models - for what no
 * blockstate or model JSON describes. The front ends register hooks; model.c calls them while it builds the atlas
 * and bakes, and the front ends answer with the calls below. A quad is MODS_QUAD_FLOATS floats: 4 x (x, y, z)
 * block-local, 4 x (u, v) atlas UVs, then face (Facing), tint index, shade (0/1), cull face (-1 or Facing), sprite
 * index (models_find_sprite). See mods_models.c. */
#define MODS_QUAD_FLOATS 25
struct World;
typedef struct ModModelHooks {
    void (*sprites)(void *ctx);   /* name the sprites (mods_models_sprite), before the stitch */
    void (*atlas)(void *ctx);     /* the atlas is built: read the sprites' places (models_find_sprite / models_sprite) */
    void (*bake)(void *ctx);      /* give the models (mods_models_block_*, mods_models_item) */
    void (*resolve)(void *ctx, struct World *w, int x, int y, int z);   /* a dynamic block's model here, now */
    void *ctx;
} ModModelHooks;
void mods_models_hooks(const ModModelHooks *h);
/* a sprite: rgba NULL loads textures/<name>.png; otherwise w x h pixels per frame, frames stacked vertically */
void mods_models_sprite(const char *name, int w, int h, int frames, int frametime, const uint8_t *rgba);
int  mods_models_sprite_count(void);
const char *mods_models_sprite_name(int i);
void mods_models_block_state(int block_id, int index, const float *quads, int quad_count, int ao, int particle);
void mods_models_block_meta(int block_id, int meta, int index, int dynamic);
int  mods_models_has_block(int block_id);
void mods_models_position(int x, int y, int z, const float *quads, int quad_count, int ao, int particle);
void mods_models_positions_clear(void);
void mods_models_item(int item_id, int damage, const float *quads, int quad_count, int gui3d, int particle,
                      const float *display /* [8][9] */, const uint8_t *has_display /* [8] */);
void mods_models_touch(struct World *w, int x, int y, int z);
/* a mod block state's or item's colour for a quad's tint index (Forge's IBlockColor / IItemColor, asked at bake time
 * without a world); -1 or absent: untinted. tint 0..3. */
void mods_models_block_tint(int block_id, int meta, int tint, int color);
void mods_models_item_tint(int item_id, int damage, int tint, int color);
void mods_models_position_tints(int x, int y, int z, const int32_t *tints);
void mods_models_item_builtin(int item_id, int damage);
void mods_models_chunk(struct World *w, struct Chunk *c);
/* model.c's side, NULL until a front end registers hooks */
void mods_models_before_atlas(void);
void mods_models_after_atlas(void);
void mods_models_bake(void);
extern void (*g_models_mod_before_atlas)(void);
extern void (*g_models_mod_after_atlas)(void);
extern void (*g_models_mod_bake)(void);
extern const struct BakedModel *(*g_models_mod_state)(uint32_t s, int x, int y, int z, int *handled);
extern const struct BakedModel *(*g_models_mod_item)(int item_id, int damage);
extern int (*g_models_mod_sprite_pixels)(const char *name, int *w, int *h, int *frames, int *frametime, const uint8_t **rgba);
/* the client world's hooks: a block or a tile entity changed, a chunk arrived, the world went (world.c, net_client.c) */
extern void (*g_mods_models_touch_hook)(struct World *w, int x, int y, int z);
extern void (*g_mods_models_chunk_hook)(struct World *w, struct Chunk *c);

/* ---- drawing (mods_draw.c) --------------------------------------------------------------------------------------
 * A draw list a front end records and the engine replays in GL: Forge's TESRs, RenderWorldLastEvent and
 * RenderGameOverlayEvent (through its GlStateManager / Tessellator), the Lua API's sc.render. An op is an int, with
 * its int arguments after it in ops and its float arguments in f, in order; strings (textures, text) by index. */
enum {
    MOD_OP_PUSH = 1, MOD_OP_POP, MOD_OP_TRANSLATE /* f3 */, MOD_OP_ROTATE /* f4: degrees, axis */, MOD_OP_SCALE /* f3 */,
    MOD_OP_MULT_MATRIX /* f16, column-major */, MOD_OP_COLOR /* f4 */, MOD_OP_BIND /* i: string */,
    MOD_OP_ENABLE /* i: MOD_CAP_* */, MOD_OP_DISABLE /* i */, MOD_OP_DEPTH_MASK /* i */, MOD_OP_BLEND_FUNC /* i2: GL enums */,
    MOD_OP_LINE_WIDTH /* f */, MOD_OP_ALPHA_FUNC /* i: GL enum, f */, MOD_OP_SHADE /* i: 1 smooth */,
    MOD_OP_DEPTH_FUNC /* i: GL enum */, MOD_OP_POLYGON_OFFSET /* f2 */,
    MOD_OP_DRAW /* i3: mode (GL_* 0..7), MOD_VF_* layout, vertex count; the vertices' floats */,
    MOD_OP_TEXT /* i3: string, shadow, ARGB colour; f2: x, y */,
    MOD_OP_ITEM /* i3: item id, damage, XFS_* transform (-1 none): the engine's model of the stack, at the origin */,
    MOD_OP_BLOCK /* i2: block id, metadata; f: brightness - BlockRendererDispatcher.renderBlockBrightness */,
    MOD_OP_MATRIX_MODE /* i: GL_MODELVIEW or GL_TEXTURE (an enchantment glint's scrolling) */, MOD_OP_LOAD_IDENTITY,
    MOD_OP_SKULL /* i2: skull type, EnumFacing index; f5: x, y, z, rotation, animation - TileEntitySkullRenderer.renderSkull */,
    MOD_OP_FOG /* i: GL fog mode (0 = leave it); f3: start, end, density (negative = leave it) - GlStateManager.setFog* */,
    MOD_OP_CULL_FACE /* i: GL_FRONT, GL_BACK or GL_FRONT_AND_BACK - GlStateManager.cullFace */,
    MOD_OP_TEX_ENV /* i3: target, pname, param - glTexEnvi (an outline's GL_COMBINE / GL_CONSTANT) */,
    MOD_OP_TEX_ENV_COLOR /* i2: target, pname; f4 - glTexEnvfv (GL_TEXTURE_ENV_COLOR) */,
    MOD_OP_FOGI /* i2: pname, param - glFogi */, MOD_OP_PUSH_ATTRIB /* i: mask */, MOD_OP_POP_ATTRIB,
    MOD_OP_LOAD_MATRIX /* f16: column-major, the whole modelview (a billboard from glGetFloat's matrix) */,
    MOD_OP_CLEAR /* i: glClear's mask */, MOD_OP_BLEND_COLOR /* f4 - glBlendColor */, MOD_OP_BLEND_EQUATION /* i */,
    MOD_OP_FOGF /* i: pname; f */, MOD_OP_FOGV /* i: pname; f4 - glFogfv (GL_FOG_COLOR) */
};
enum { MOD_CAP_BLEND = 1, MOD_CAP_TEXTURE, MOD_CAP_DEPTH, MOD_CAP_CULL, MOD_CAP_LIGHTING, MOD_CAP_ALPHA, MOD_CAP_FOG,
       MOD_CAP_RESCALE_NORMAL, MOD_CAP_POLYGON_OFFSET, MOD_CAP_COLOR_MATERIAL };
/* a vertex: x, y, z, then these in this order */
enum { MOD_VF_TEX = 1, MOD_VF_COLOR = 2 /* r, g, b, a in 0..1 */, MOD_VF_LIGHT = 4 /* block, sky */, MOD_VF_NORMAL = 8 };
/* the passes: after the engine's tile entities (TESRs), after the clouds (RenderWorldLastEvent), after the HUD */
enum { MOD_PASS_TILES, MOD_PASS_WORLD, MOD_PASS_HUD };
typedef struct ModDrawList {
    int *ops; int nops, capops;
    float *f; int nf, capf;
    char **strs; int nstr, capstr;
} ModDrawList;
void mods_draw_init(ModDrawList *l);
void mods_draw_free(ModDrawList *l);
void mods_draw_clear(ModDrawList *l);
void mods_draw_op(ModDrawList *l, int op);
void mods_draw_float(ModDrawList *l, float v);
int  mods_draw_string(ModDrawList *l, const char *s);
int  mods_draw_vertex_floats(int fmt);
void mods_draw_replay(const ModDrawList *l);
/* A recording replayed in pieces (the Forge layer: a mod's own GL calls between its recorded drawing, which goes to
 * GL first - forge_ext.c, slopcraft.forge.client.GLBridge). A session is opened before the mod's code runs; each
 * piece is replayed as it comes, the pieces sharing the matrix stack, the bound texture and the saved state of one
 * replay; closing replays what is left and ends it. Sessions nest (an item's renderer inside a world pass). */
void mods_draw_session_open(void);
void mods_draw_session_chunk(const ModDrawList *l);
void mods_draw_session_close(const ModDrawList *rest);
typedef struct ModDrawHooks {
    /* record the pass into out; width and height are the scaled GUI size for the HUD pass */
    void (*pass)(void *ctx, int pass, float partial, int width, int height, ModDrawList *out);
    void *ctx;
} ModDrawHooks;
void mods_draw_hooks(const ModDrawHooks *h);
int  mods_draw_active(void);
void mods_draw_pass(int pass, float partial, int width, int height);   /* game.c: each front end's list, replayed */
extern void (*g_mods_draw_pass_hook)(int pass, float partial, int width, int height);

/* ---- a mod dimension's sky (mods_draw.c) ------------------------------------------------------------------------
 * What vanilla's EntityRenderer and RenderGlobal ask the client world's WorldProvider every frame, for a dimension a
 * front end's provider owns (a Forge dimension): its sky and fog colour, sunrise glow, stars, clouds, horizon and
 * void fog, and whether its own sky / weather / cloud renderer (Forge's IRenderHandler) draws instead of the
 * engine's. And Forge's fog events, posted in every dimension where Forge's EntityRenderer posts them. */
typedef struct ModSkyFrame {
    float sky[3], fog[3];         /* getSkyColor(view entity), getFogColor(celestial angle) */
    float star_brightness, cloud_height;
    int flags;                    /* MOD_SKY_* */
    float sunrise[4];             /* calcSunriseSunsetColors, with MOD_SKY_SUNRISE */
    float celestial, horizon, void_fog_factor, sun_brightness;
} ModSkyFrame;
enum { MOD_SKY_RENDERER = 1, MOD_SKY_WEATHER = 2, MOD_SKY_CLOUDS = 4, MOD_SKY_SUNRISE = 8, MOD_SKY_COLORED = 16,
       MOD_SKY_SURFACE = 32 };
typedef struct ModSkyHooks {
    int   (*frame)(void *ctx, int dim, float partial, ModSkyFrame *out);          /* 0: not the front end's */
    int   (*render)(void *ctx, int what, float partial, ModDrawList *out);         /* MOD_SKY_RENDERER..CLOUDS; 1 = drawn */
    int   (*fog_colors)(void *ctx, float partial, float rgb[3]);                   /* 1: a handler changed them */
    float (*fog_density)(void *ctx, float partial);                                /* EXP density, < 0 none */
    int   (*fog_render)(void *ctx, int mode, float far_dist, float partial, float out[5]);   /* 1: {mode, start, end, density,
                                                                                    * NV_fog_distance's mode} */
    void *ctx;
} ModSkyHooks;
void  mods_sky_hooks(const ModSkyHooks *h);
/* render_world.c / render_entities.c: the frame's answers for a front end's dimension (NULL for any other; asked
 * once per frame and dimension), its renderer drawn in place of the engine's (1 when it did), the fog events */
const ModSkyFrame *mods_sky_frame(int dim, float partial);
int   mods_sky_render(int dim, int what, float partial);
void  mods_sky_fog_colors(float partial, float *r, float *g, float *b);
float mods_sky_fog_density(float partial);
void  mods_sky_fog_render(int mode, float far_dist, float partial);
/* WorldProvider.calculateCelestialAngle of a dimension whose provider keeps the sun still (Twilight Forest's endless
 * dusk): the angle, which world.c then uses for its light and sky; negative = vanilla's day */
void  mods_dimension_set_celestial(int dim, float angle);
float mods_dimension_celestial(int dim);

/* A C listener, for tests and for the Lua trampoline. Returns nothing; cancel through ev->cancelled. */
typedef void (*ModListener)(void *ctx, ModEvent *ev);
void mods_listen(int type, int priority, int receive_cancelled, ModListener fn, void *ctx);
/* the same for a listener that runs no Lua (the Forge layer's): its events do not wait for the server's tick */
void mods_listen_forge(int type, int priority, int receive_cancelled, ModListener fn, void *ctx);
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
    int partial;                  /* not a full cube either (a Forge block's isFullCube false: a cable, a pipe) */
    int leaves;                   /* a Forge BlockLeaves: its opacity and render layer follow the graphics setting */
    int wood;                     /* a Forge block whose isWood is true: a generated tree may grow through it */
    int light_opacity;            /* a Forge block's Block.lightOpacity + 1; 0: not given, 255 or 0 by `opaque` */
    int material;                 /* index into mods.c's material table (mods_material_index) */
    char drop[96];                /* item registry name to drop, empty = itself */
    int drop_count;
    char tab[64];                 /* creative tab: a vanilla name, a mod tab id, "none", or "" for the mod's own */
    int id;                       /* filled in by mods_register_blocks */
    int want_id;                  /* > 0: register at exactly this id (a Forge block keeps the id Forge gave it) */
    int java;                     /* > 0: a Forge block; the handle its Java object is known by (forge_bridge.c) */
    /* Block states: Forge's BlockStateContainer. "name=v1|v2|...;name2=..." - at most 16 combinations, each of
     * which is a metadata value (the state index, properties sorted by name, the last varying fastest), so every
     * state is stored in the chunk as it is. "" = one state. A Forge block with more than one meta gets
     * "meta=0|1|...|15", its Java getStateFromMeta / getMetaFromState being the real mapping. */
    char props[512];
    char default_props[256];      /* "name=v,name2=v": the default state; "" = the first value of each */
    /* the generated models' textures per variant: "cond:texture;cond:texture", cond "name=v[,name=v]" matched
     * against the state (the first match wins; the block's own texture when none does) */
    char variant_textures[512];
    uint32_t callbacks;           /* MOD_BCB_*: which of the front end's block behaviours this block has */
    int tick_rate;                /* Block.tickRate; 0 = 10 */
    /* a Forge block's states as vanilla's code asks them (mods_block_extra): per metadata value MSF_* */
    uint8_t state_flags[16];
    int has_state_flags;
    int fluid;                    /* MOD_FLUID_*: a BlockLiquid subclass or a Forge IFluidBlock */
    int fluid_layer;              /* a fluid's BlockRenderLayer + 1; 0: not given */
    void *foreign;                /* its Java properties and their values per metadata (mods.c ForeignProps) */
} ModBlockDef;
enum { MSF_VALID = 1, MSF_NO_COLLISION = 2, MSF_COLLIDE = 4, MSF_COLLIDE_LIQUID = 8 };
enum { MOD_FLUID_NONE, MOD_FLUID_LIQUID, MOD_FLUID_FORGE };
/* a Forge block's properties (props "name=v|v;..." and, per metadata value, "i,i" into them ';' between, '-' for a
 * metadata value that is no state), per-metadata MSF_* flags, fluid kind | (render layer + 1) << 4 */
void mods_block_extra(int want_id, const char *props, const char *values, const int *flags, int fluid);
/* a Forge fluid, as an entity asks of it: op 0 IFluidBlock.getFilledPercentage (out[0]), 1 modifyAcceleration of a
 * zero motion (out[0..2]); 0 when there is no answer. NULL without the Forge layer. */
extern int (*g_forge_fluid_hook)(int op, const struct Block *b, struct World *w, int x, int y, int z, double *out);

/* ---- block behaviour -----------------------------------------------------------------------------------------
 * What Block's overridable methods do for a mod block: the front end that registered it answers (the Lua API's
 * on_* functions, a Forge block's own onBlockActivated / neighborChanged / updateTick / ...). The engine calls a
 * hook only for a block whose def has the matching MOD_BCB_* bit, so a block that overrides nothing costs nothing.
 * Every hook runs under the bus lock (mods_lock), on the thread that owns the world. */
enum {
    MOD_BCB_PLACEMENT = 1u << 0,   /* getStateForPlacement */
    MOD_BCB_PLACED_BY = 1u << 1,   /* onBlockPlacedBy */
    MOD_BCB_ACTIVATED = 1u << 2,   /* onBlockActivated */
    MOD_BCB_CLICKED   = 1u << 3,   /* onBlockClicked */
    MOD_BCB_NEIGHBOR  = 1u << 4,   /* neighborChanged */
    MOD_BCB_TICK      = 1u << 5,   /* updateTick (a scheduled update) */
    MOD_BCB_RANDOM    = 1u << 6,   /* randomTick; also makes the block tick randomly */
    MOD_BCB_DISPLAY   = 1u << 7,   /* randomDisplayTick (the client's particles) */
    MOD_BCB_COLLIDE   = 1u << 8,   /* onEntityCollision */
    MOD_BCB_WALK      = 1u << 9,   /* onEntityWalk */
    MOD_BCB_ADDED     = 1u << 10,  /* onBlockAdded */
    MOD_BCB_BROKEN    = 1u << 11,  /* breakBlock */
    MOD_BCB_POWER     = 1u << 12,  /* canProvidePower / getWeakPower / getStrongPower */
    MOD_BCB_GROWABLE  = 1u << 13   /* an IGrowable: bone meal (canGrow / canUseBonemeal / grow) */
};
struct ItemStack;
typedef struct ModBlockHooks {
    /* a state of d's block for a placement (0 = the default placement: getStateFromMeta(meta)) */
    uint32_t (*placement)(void *ctx, const ModBlockDef *d, struct World *w, int x, int y, int z, int face,
                          float hx, float hy, float hz, int meta, struct Entity *placer);
    void (*placed_by)(void *ctx, const ModBlockDef *d, struct World *w, int x, int y, int z, uint32_t s,
                      struct Entity *placer, const struct ItemStack *stack);
    /* 1 = the click was used (the item in hand is not) */
    int  (*activated)(void *ctx, const ModBlockDef *d, struct World *w, int x, int y, int z, uint32_t s,
                      struct Entity *player, int hand, int face, float hx, float hy, float hz);
    void (*clicked)(void *ctx, const ModBlockDef *d, struct World *w, int x, int y, int z, struct Entity *player);
    void (*neighbor)(void *ctx, const ModBlockDef *d, struct World *w, int x, int y, int z, uint32_t s,
                     int from_block, int fx, int fy, int fz);
    void (*tick)(void *ctx, const ModBlockDef *d, struct World *w, int x, int y, int z, uint32_t s, int kind /* MOD_BCB_TICK / RANDOM / DISPLAY */);
    void (*entity)(void *ctx, const ModBlockDef *d, struct World *w, int x, int y, int z, uint32_t s,
                   struct Entity *e, int walk);
    void (*added)(void *ctx, const ModBlockDef *d, struct World *w, int x, int y, int z, uint32_t s);
    void (*broken)(void *ctx, const ModBlockDef *d, struct World *w, int x, int y, int z, uint32_t s);
    /* weak (strong = 0) or strong power towards side (the Facing the neighbour looks from) */
    int  (*power)(void *ctx, const ModBlockDef *d, struct World *w, int x, int y, int z, uint32_t s, int side, int strong);
    /* ItemDye.applyBonemeal on an IGrowable: 0 canGrow is false, 1 it is (and on the server canUseBonemeal decided
     * whether it grew) */
    int  (*grow)(void *ctx, const ModBlockDef *d, struct World *w, int x, int y, int z, uint32_t s);
    void *ctx;
} ModBlockHooks;
/* bone meal on a mod block (blocks_plants.c block_try_bonemeal): 1 when it is an IGrowable that canGrow */
int  mods_block_bonemeal(struct World *w, int x, int y, int z);
/* Forge's BonemealEvent (ForgeEventFactory.onApplyBonemeal), before bone meal is tried on a block: 0 go on, 1 a
 * handler allowed it (the meal is used), -1 cancelled. NULL without the Forge layer. */
extern int (*g_forge_bonemeal_hook)(struct World *w, struct Entity *player, int x, int y, int z, int hand);
/* forge = 1: the Forge layer's (for the blocks with java > 0); 0: the Lua API's */
void mods_block_hooks(int forge, const ModBlockHooks *h);
/* the def of a mod block, NULL for any other block */
const ModBlockDef *mods_block_def(int block_id);
/* check a property spec (props / default_props as above); the number of states, 0 with *err set */
int  mods_props_check(const char *props, const char *defaults, const char **err);

typedef struct ModItemDef {
    char mod[64], name[64];
    char texture[96];
    char display[128];
    int max_stack;
    int has_use;                  /* the Lua side has an on_use function for it */
    int block_id;                 /* >= 0: this is the item form of a mod block */
    char tab[64];                 /* as ModBlockDef.tab */
    int id;                       /* filled in by mods_register_items */
    int java;                     /* > 0: a Forge item, whose use is its Java onItemUse / onItemRightClick */
    int max_damage;               /* a Forge item's getMaxDamage (0: not damageable) */
    int has_subtypes;             /* and getHasSubtypes: its metadata values are different items */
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
    char old_name[64];            /* EntityList's old name, which the translation key is made of: "" = <mod>.<name>
                                   * (a Forge mod's is the name it registered the entity with) */
    float width, height;
    float health, speed, attack_damage;
    int category;                 /* CAT_* spawn bucket */
    int flags;                    /* ETF_* (ETF_LIVING and ETF_AI are added for you) */
    int egg_primary, egg_secondary;   /* 0/0 = no spawn egg */
    int legacy_id;                /* filled in by mods_register_entities */
    int java;                     /* > 0: a Forge entity: its attributes and its per-tick overrides are Java */
    int track_range, track_freq, track_velocity;   /* EntityRegistry.registerModEntity's tracking (0: defaults) */
    int overrides;                                /* MOD_EOV_*: vanilla methods the Java class overrides, which the
                                                   * engine then calls instead of its own (a boat's attackEntityFrom) */
    int collidable, pushable, solid;              /* an ETF_JAVA type's canBeCollidedWith, canBePushed, and whether
                                                   * getCollisionBoundingBox is its box (a boat others stand on) */
    int java_render;                              /* a Forge mob the engine runs as its base but its own Render
                                                   * draws (a RenderLiving with the mod's ModelBase): no borrowed
                                                   * renderer, and it is in the Java draw pass */
    int sim;                                      /* slopcraft.forge.Sim's flags (0: not a sim): the Java class
                                                   * simulates the entity, the type's virtual methods are its
                                                   * (src/forge/forge_sim.inc) */
    int parts;                                    /* a multi-part entity's part count: the ids after its own */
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

enum { MOD_GEN_OVERWORLD, MOD_GEN_FLAT, MOD_GEN_NETHER, MOD_GEN_END, MOD_GEN_CUSTOM };

/* A mod's own chunk generator (MOD_GEN_CUSTOM, named by generator_id): Forge's IChunkGenerator (a WorldProvider's
 * createChunkGenerator), the Lua API's sc.worldgen.generator. generate fills a ChunkPrimer - legacy block ids
 * ((id << 4) | meta), index x << 12 | z << 8 | y, everything air to begin with - and the chunk's 256 biome ids
 * (x + z * 16; 255 leaves the dimension's own); populate decorates, the way populate does, once the chunk and its
 * neighbours to the south and east exist. Both run on the thread that owns the world. */
typedef struct ModChunkGenHooks {
    int  (*generate)(void *ctx, const char *generator, struct World *w, int cx, int cz, uint16_t *primer, uint8_t *biomes);
    void (*populate)(void *ctx, const char *generator, struct World *w, int cx, int cz);
    void *ctx;
} ModChunkGenHooks;
/* a front end claims a generator name; 0 when there is no room or the name is taken */
int  mods_chunk_generator(const char *name, const ModChunkGenHooks *h);
int  mods_chunk_generate(const char *name, struct World *w, int cx, int cz, uint16_t *primer, uint8_t *biomes);
void mods_chunk_populate(const char *name, struct World *w, int cx, int cz);
/* gen.c reaches them through these (NULL without the mod layer) */
extern int  (*g_mods_chunk_generate_hook)(const char *name, struct World *w, int cx, int cz, uint16_t *primer, uint8_t *biomes);
extern void (*g_mods_chunk_populate_hook)(const char *name, struct World *w, int cx, int cz);

typedef struct ModDimensionDef {
    char mod[64], name[64];
    char display[128];
    int id;                       /* the dimension number: assigned from MOD_DIM_ID_FIRST when 0 */
    int generator;                /* MOD_GEN_* */
    char flat_preset[256];        /* MOD_GEN_FLAT: a generatorOptions string, "" = the vanilla default */
    char generator_id[96];        /* MOD_GEN_CUSTOM: the mod generator's name (mods_chunk_generator) */
    int biome;                    /* MOD_GEN_CUSTOM: the dimension's single biome id (plains when 0) */
    int has_sky;                  /* WorldProvider.hasSkyLight */
    int surface;                  /* WorldProvider.isSurfaceWorld: the sky dome, sun, moon, stars and clouds */
    int sky_color;                /* 0xRRGGBB, -1 = the overworld's time-of-day sky */
    int fog_color;                /* 0xRRGGBB, -1 = the generator's own */
    float light_brightness;       /* WorldProvider.setDimension's ambient floor, as the nether's 0.1 */
    int respawn_here;             /* WorldProvider.canRespawnHere */
    int java;                     /* > 0: a Forge dimension, whose WorldProvider is Java */
    int celestial_fixed;          /* the provider's calculateCelestialAngle is this, whatever the time */
    float celestial;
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
int mods_queued_block_id(const char *full);   /* see mods.c */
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
const ModEntityDef *mods_entity_def_by_java(int handle);          /* a Forge entity class's, by its handle */
void mods_entity_set_tracking(const char *mod, const char *name, int range, int freq, int velocity);
void mods_entity_set_java_render(const char *mod, const char *name, int on);
void mods_entity_set_flags(const char *mod, const char *name, int collidable, int pushable, int solid);
enum { MOD_EOV_ATTACK = 1, MOD_EOV_FALL = 2, MOD_EOV_TRACK = 4 };   /* attackEntityFrom, updateFallState,
                                                                      * add/removeTrackingPlayer */
void mods_entity_set_overrides(const char *mod, const char *name, int mask);
/* slopcraft.forge.Sim's flags for a type (SIM_F_*, the part count above bit 16), and the hook forge_sim.inc puts its
 * trampolines in a sim type with */
enum { SIM_F_SIM = 1, SIM_F_LIVING = 2, SIM_F_MONSTER = 4, SIM_F_ANIMAL = 8, SIM_F_FLYING = 16, SIM_F_BOSS = 32,
       SIM_F_WATER = 64, SIM_F_FIRE = 128, SIM_F_MULTIPART = 256, SIM_F_AGEABLE = 512 };
void mods_entity_set_sim(const char *mod, const char *name, int flags);
extern void (*g_forge_sim_type_hook)(const struct EntityType *t, const ModEntityDef *d);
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

/* ---- the Forge layer (src/forge) -------------------------------------------------------------------------------
 * A Forge mod's registrations go into the same registries the Lua ones do - one engine backend, two front ends -
 * with each definition's "java" field saying the behaviour belongs to a Java object (a handle forge_bridge.c
 * knows it by). They arrive after blocks_init and item_init, so mods_flush_late registers them late. The hooks
 * are how the engine reaches the Java behaviour; forge_bridge.c sets them, and all are NULL without it. */
void mods_flush_late(void);
extern int (*g_forge_block_drop_hook)(int handle, int what /* 0 item, 1 count, 2 damage */, int meta, int fortune);
/* Forge's break sequence for a Forge block, run as the Java it is (slopcraft.forge.Bridge):
 *   drop_chance: Block.dropBlockAsItemWithChance - getDrops (a machine's tile entity adds its inventory there, so it
 *     has to still be in the world), BlockEvent.HarvestDropsEvent, spawnAsEntity. Explosions (chance 1/size) and
 *     World.destroyBlock (/setblock ... destroy) come here before the block is removed. 1 = done.
 *   harvest: PlayerInteractionManager.tryHarvestBlock after the break event - the tile entity taken first,
 *     Block.removedByPlayer (onBlockHarvested, then the block set to air: breakBlock), onPlayerDestroy, and when
 *     can_harvest Block.harvestBlock(world, player, pos, state, tileEntity, tool) - which drops through getDrops with
 *     the tile entity it was handed. Returns removedByPlayer's answer, or -1 when the Java side could not run it and
 *     the block is still there (the engine's own sequence runs instead). */
extern int (*g_forge_block_drop_chance_hook)(int handle, struct World *w, int x, int y, int z, uint32_t state,
                                             float chance, int fortune);
extern int (*g_forge_block_harvest_hook)(int handle, struct World *w, int x, int y, int z, uint32_t state,
                                         struct Entity *player, int can_harvest);
extern int (*g_forge_item_use_hook)(int handle, struct Entity *player, struct World *w, int on_block,
                                    int x, int y, int z, int hand, int face, float hx, float hy, float hz);
extern void (*g_forge_entity_created_hook)(int handle, struct Entity *e);
/* a Forge mod's jar as an asset source: assets/<modid>/... in it answer for the mod's own namespace */
/* the Forge layer's resource packs (Minecraft.defaultResourcePacks: IndustrialCraft's addon packs), asked for an
 * asset before a mod's own jar, since a pack added to the defaults comes after the mods' own and wins: malloc'd
 * bytes or NULL. ns "*" merges every pack domain's copy of path (the
 * .lang files). NULL without the Forge layer. */
extern uint8_t *(*g_mods_pack_read_hook)(const char *ns, const char *path, size_t *len);
extern int g_mods_pack_count;   /* how many such packs there are: none, and the hook is never asked */
/* LanguageMap.inject: a mod's own translations, over what the .lang files say, and again after every reload */
void mods_lang_inject(const char *key, const char *value);
void mods_add_forge_source(const char *modid, const char *name, const char *jar_path);
int mods_change_dimension(int dim, const char **err);
int mods_material_index(const char *name);   /* "rock", "wood", "glass", ... ; -1 when unknown */
int mods_sound_index(const char *name);      /* "stone", "wood", "cloth", ... ; -1 when unknown */
const char *mods_material_name(int index);   /* the other way round; "rock" for an unknown index */
const char *mods_sound_name(int index);      /* "stone" for an unknown index */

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
    int damage;                   /* the subtype (Item.getSubItems): a metadata value */
    const struct Nbt *tag;        /* and its tag (a charged tool, a filled cell), NULL for none; owned by mods.c */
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
/* An item's subtypes, as its Item.getSubItems lists them (a Forge item's metadata variants): its creative entries
 * become these, in this order, instead of the one plain stack. The tags are copied. */
void mods_creative_subtypes(int item_id, int count, const int *damages, struct Nbt *const *tags);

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
void modlua_client_frame(void);                         /* mods_client_frame's Lua half */
/* an item's on_use callback; returns 1 when the mod handled it */
int  modlua_item_use(const char *mod_id, const char *item_name, const char *which,
                     struct Entity *player, struct World *w, int x, int y, int z);
/* a mod screen's on_click, after a slot changed */
void modlua_gui_click(const char *mod_id, const char *gui_name);
/* coremods (mod.json "coremod"): their files run first, with sc.core open; then every mod's source passes through
 * the transformers they registered (NULL: unchanged; else a new buffer of *out_len bytes the caller frees) */
void modlua_core_phase(int on);
uint8_t *modlua_transform_source(const char *mod_id, const char *file, const uint8_t *src, size_t len, size_t *out_len);

#endif
