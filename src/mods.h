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
 * state only ever sees the server's worlds where they are whole - between two ticks, or at the points inside one where
 * the server lets a waiting client in (mods_lock_yield, from sv_bus_yield: between two chunks the PlayerChunkMap
 * loads and before each populate of one, between two chunks of the random-tick pass) - whichever thread it runs on:
 * what the client's thread runs (the tick event, sc.schedule, drawing, key bindings) may read and change them as it
 * did when the server ticked on the client's thread. The Forge layer's calls, which only reach the world of their
 * own side, take the bus lock alone (mods_lock_forge) and do not wait for the server's tick; and a Forge mod's
 * worldgen call, which holds the bus lock for tens of milliseconds, lets them in while it runs, at its block reads
 * and writes (mods.c, A MOD'S WORLDGEN, LET INTO). The Lua API's client-only effects (sc.chat, sc.gui.open) asked
 * for on the server's thread are run on the client's at its next frame. The chunk mesher, the region writer, the
 * terrain generation workers, the socket readers and the audio mixer never call a mod.
 *
 * What the client's frame takes, in order: its ticks' tick events (mods_lock, waiting for the server to reach the
 * end of its tick or one of the points above - the server then stands aside for the rest of the client's turn,
 * mods_lock_yield); the Lua mods' drawing callbacks for the whole frame, recorded at once and only if the locks are
 * free or the server is standing aside (mod_lua_ext.c, THE FRAME'S RECORDINGS: a frame that comes while the server
 * ticks draws the last recordings again, and waits only when they are half a second old); then the turn ends
 * (game.c, before the frame is drawn), and what remains are the Forge layer's calls, each holding the bus lock for
 * one call into the JVM and waiting at most for the server's current call into it to end or to reach a block of a
 * mod's worldgen. So the longest the frame waits is one populate of a mod's chunk (the tick lock: the tick event,
 * once a tick) or one call of the server's into the JVM that is not a populate (the bus lock: a chunk's generate,
 * a few milliseconds of a mod's noise).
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
struct DamageSource;
struct JVal;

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
/* System.getProperty("java.version") of the JVM the Forge layer runs (forge_main.c), "" without one */
extern char g_jvm_java_version[64];
int  mods_active(void);
int  mods_count(void);                      /* loaded mods */
const char *mods_id_at(int i);
const char *mods_version_at(int i);
/* the manifest's "name" and "description", for the mods screen; never NULL */
const char *mods_name_at(int i);
const char *mods_desc_at(int i);
/* and the rest of GuiModList.Info for a Lua mod: mod.json's "authors" (field 0), "url" (1) and "credits" (2), never
 * NULL; its "logoFile" read out of the mod (a PNG), or NULL; and a Forge mod's file out of its jar (the logo) */
const char *mods_info_at(int i, int field);
uint8_t *mods_logo_at(int i, size_t *len);
uint8_t *mods_forge_jar_file(const char *modid, const char *name, size_t *len);
/* the mods that were found but refused to load, with why - the mod list screen and the log use this */
/* the Lua mods config/fmlModState.properties switched off (modid=false): FML's ModState.DISABLED, never loaded */
int  mods_off_count(void);
const char *mods_off_at(int i, const char **name, const char **version);
int  mods_failed_count(void);
const char *mods_failed_at(int i, const char **reason);
/* A registry the engine could not add to: a block, item, entity or dimension refused because its table or its id
 * space is full, or the id Forge gave a block is the engine's already. Under Forge the registry throws ("Invalid id
 * ... - maximum id range exceeded") and FML halts the game; going on would make every such block air in every world
 * without a word. So it is recorded (and logged) here, and the game stops on a screen that says so once loading is
 * over (game.c, screen_mod_loading_error) instead of opening a world. */
void mods_registry_full(const char *kind, const char *mod, const char *name, const char *why);
int  mods_registry_full_count(void);          /* how many were refused */
const char *mods_registry_full_line(int i);   /* "block aoa3:x: why", for the first few (NULL past them) */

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
    MOD_EV_KEY_INPUT,         /* KeyInputEvent / MouseInputEvent: i0 = LWJGL key code (a mouse button is -100 + button,
                               * -101 the wheel: LWJGL's button -1),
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
    /* ---- the rest of Forge's game events, each where Forge's patches to vanilla post it (mods_event_* in
     * mods.c, the call sites named there). From here on an event reaches the Forge layer only while a Forge
     * handler listens for its class (mods_forge_gate): most of these come once per entity or block, and an event
     * nobody listens to costs a load and a branch. "rw" marks what a listener may change. */
    MOD_EV_LIVING_UPDATE,     /* LivingEvent.LivingUpdateEvent, both sides, at the start of a living thing's tick:
                               * w, entity. Cancellable (the rest of the tick is skipped, as Forge returns from
                               * EntityLivingBase.onUpdate). */
    MOD_EV_LIVING_JUMP,       /* LivingEvent.LivingJumpEvent, at the end of EntityLivingBase.jump: entity. */
    MOD_EV_LIVING_FALL,       /* LivingFallEvent, at the start of EntityLivingBase.fall: entity, f0 = the distance (rw),
                               * f1 = the damage multiplier (rw). Cancellable (no fall damage, no sound). */
    MOD_EV_LIVING_DROPS,      /* LivingDropsEvent (PlayerDropsEvent for a player), server: entity, other = the
                               * damage's true source, s0 = damage type, i0 = looting level, i1 = recently hit,
                               * stacks = what it drops (rw). Cancellable (nothing is dropped). */
    MOD_EV_LIVING_XP_DROP,    /* LivingExperienceDropEvent, server: entity, other = the attacking player, i0 = the
                               * experience (rw), i1 = the original amount. Cancellable (no orbs). */
    MOD_EV_LIVING_SET_TARGET, /* LivingSetAttackTargetEvent, server: entity, other = the new target (NULL: none). */
    MOD_EV_LIVING_HEAL,       /* LivingHealEvent: entity, f0 = the amount (rw). Cancellable. */
    MOD_EV_LIVING_DAMAGE,     /* LivingDamageEvent, server, after armour, potions and absorption: entity, s0 = damage
                               * type, other = the source, f0 = the amount (rw). Cancellable. */
    MOD_EV_LIVING_KNOCKBACK,  /* LivingKnockBackEvent: entity, other = the attacker, f0 = strength (rw), d0 / d1 = the
                               * x / z ratio (rw). Cancellable. */
    MOD_EV_STRUCK_BY_LIGHTNING, /* EntityStruckByLightningEvent, server: entity, other = the bolt. Cancellable. */
    MOD_EV_ENTITY_MOUNT,      /* EntityMountEvent: entity = the rider, other = the mount, i0 = 1 mounting, 0
                               * dismounting. Cancellable. */
    MOD_EV_TRAVEL_DIMENSION,  /* EntityTravelToDimensionEvent, server: entity, i0 = the dimension. Cancellable. */
    MOD_EV_ITEM_TOSS,         /* ItemTossEvent, server: entity = the item, other = the player. Cancellable (the item
                               * is gone: Forge returns null for it). */
    MOD_EV_ITEM_EXPIRE,       /* ItemExpireEvent, server: entity = the item, i0 = the extra life (rw). Cancellable (it
                               * lives i0 ticks more). */
    MOD_EV_ENTITY_INTERACT,   /* PlayerInteractEvent.EntityInteract: entity = the player, other = the target, i0 = hand.
                               * Cancellable. */
    MOD_EV_BLOCK_CLICK,       /* PlayerInteractEvent.LeftClickBlock: w, entity = the player, x/y/z, i0 = face.
                               * Cancellable; result as MOD_EV_BLOCK_INTERACT's (useBlock / useItem DENY). */
    MOD_EV_PLAYER_CLONE,      /* PlayerEvent.Clone, server: entity = the player now, other = the player before, i0 = 1
                               * after a death, 0 after leaving the End. */
    MOD_EV_START_TRACKING,    /* PlayerEvent.StartTracking, server: entity = the player, other = what it now sees. */
    MOD_EV_STOP_TRACKING,     /* PlayerEvent.StopTracking: the same, when it stops. */
    MOD_EV_PLAYER_SLEEP,      /* PlayerSleepInBedEvent, server: entity, x/y/z = the bed; i0 (rw): 0 go on, n > 0 the
                               * EntityPlayer.SleepResult of ordinal n - 1 instead. */
    MOD_EV_PLAYER_WAKE,       /* PlayerWakeUpEvent: entity, i0 = wake immediately, i1 = update the world, i2 = set
                               * the spawn. */
    MOD_EV_PICKUP_XP,         /* PlayerPickupXpEvent, server: entity = the player, other = the orb. Cancellable. */
    MOD_EV_HARVEST_DROPS,     /* BlockEvent.HarvestDropsEvent, server: w, x/y/z, i0 = the state, entity = the
                               * harvester (NULL: none), i1 = fortune, i2 = silk touch, f0 = the drop chance (rw),
                               * stacks = the drops (rw). */
    MOD_EV_CHUNK_LOAD,        /* ChunkEvent.Load, both sides: w, x/z = the chunk. */
    MOD_EV_CHUNK_UNLOAD,      /* ChunkEvent.Unload: w, x/z. */
    MOD_EV_CROP_GROW_PRE,     /* BlockEvent.CropGrowEvent.Pre, server: w, x/y/z, i0 = the state; i1 (rw) the result:
                               * 1 ALLOW (grow now), -1 DENY, 0 DEFAULT (the random chance). */
    MOD_EV_CROP_GROW_POST,    /* BlockEvent.CropGrowEvent.Post: w, x/y/z, i0 = the state before, i1 = after. */
    MOD_EV_CHECK_SPAWN,       /* LivingSpawnEvent.CheckSpawn, server: w, entity (made, not yet in the world), s0 = its
                               * type, d0..d2 = where, i0 = 1 from a spawner; i1 (rw) the result: 1 ALLOW, -1 DENY,
                               * 0 DEFAULT (the mob's own checks). */
    MOD_EV_ALLOW_DESPAWN,     /* LivingSpawnEvent.AllowDespawn, server: w, entity; i1 (rw) as CHECK_SPAWN's. */
    MOD_EV_ENDER_TELEPORT,    /* EnderTeleportEvent, server: entity, d0..d2 = the target (rw), f0 = the damage it
                               * takes (rw). Cancellable. */
    MOD_EV_EQUIPMENT_CHANGE,  /* LivingEquipmentChangeEvent, server: entity, i0 = the slot (EQ_*), stacks[0] = what
                               * was there, stacks[1] = what is there now. */
    MOD_EV_NOTE_PLAY,         /* NoteBlockEvent.Play, server: w, x/y/z, i0 = the instrument (rw), i1 = the note (rw),
                               * i2 = the state. Cancellable. */
    MOD_EV_FARMLAND_TRAMPLE,  /* BlockEvent.FarmlandTrampleEvent, server: w, x/y/z, entity, f0 = the fall distance.
                               * Cancellable. */
    MOD_EV_CLIENT_CONNECT,    /* FMLNetworkEvent.ClientConnectedToServerEvent: the client's connection is up; i0 = 1
                               * for the integrated server's, 0 for a remote one. */
    MOD_EV_CLIENT_DISCONNECT, /* FMLNetworkEvent.ClientDisconnectionFromServerEvent: it went down. */
    MOD_EV_FOV_UPDATE,        /* FOVUpdateEvent, client: entity = the player, f0 = vanilla's fov modifier, f1 = the new
                               * one (rw). */
    MOD_EV_ENTITY_INTERACT_AT, /* PlayerInteractEvent.EntityInteractSpecific: entity = the player, other = the target,
                               * d0..d2 = the hit relative to it, i0 = hand. Cancellable. */
    MOD_EV_PLAYER_SET_SPAWN,  /* PlayerSetSpawnEvent: entity, x/y/z (i2 = 0: the spawn is cleared), i0 = forced.
                               * Cancellable. */
    MOD_EV_EXPLOSION_DETONATE, /* ExplosionEvent.Detonate, server: w, entity = the exploder (or NULL), d0..d2 = the
                               * centre, f0 = the size; list = the blocks it destroys as x, y, z triples (rw), ents =
                               * the entities it affects (rw). */
    MOD_EV_NEIGHBOR_NOTIFY,   /* BlockEvent.NeighborNotifyEvent, server: w, x/y/z, i0 = the state, i1 = the sides
                               * notified (a bit per EnumFacing index), i2 = force redstone. Cancellable. */
    MOD_EV_CONTAINER_OPEN,    /* PlayerContainerEvent.Open, server: entity = the player, i0 = the window id. */
    MOD_EV_CONTAINER_CLOSE,   /* PlayerContainerEvent.Close: the same as it closes. */
    MOD_EV_CLICK_EMPTY,       /* PlayerInteractEvent.LeftClickEmpty / RightClickEmpty, client: entity = the player,
                               * i0 = 0 left, 1 right, i1 = hand. */
    MOD_EV_USE_HOE,           /* UseHoeEvent, both sides: entity = the player, x/y/z, stacks[0] = the hoe; i0 (rw): 1
                               * ALLOW (the mod tilled it; the hoe is worn), -1 cancelled (FAIL), 0 vanilla's. */
    MOD_EV_ARROW_NOCK,        /* ArrowNockEvent: entity = the player, stacks[0] = the bow, i0 = hand, i1 = has ammo;
                               * i2 (rw): 1 SUCCESS, -1 FAIL, 0 vanilla's. */
    MOD_EV_ARROW_LOOSE,       /* ArrowLooseEvent: entity, stacks[0] = the bow, i0 = the charge (rw), i1 = has ammo.
                               * Cancellable (no arrow). */
    MOD_EV_USE_ITEM_START,    /* LivingEntityUseItemEvent.Start: entity, stacks[0] = the item, i0 = the duration (rw;
                               * 0 or less: not used). Cancellable. */
    MOD_EV_USE_ITEM_TICK,     /* .Tick: the same, i0 = the ticks left (rw). Cancellable (the use stops). */
    MOD_EV_USE_ITEM_STOP,     /* .Stop: let go early, i0 = the ticks left. Cancellable (onPlayerStoppedUsing is skipped). */
    MOD_EV_USE_ITEM_FINISH,   /* .Finish: stacks[0] = the item, stacks[1] = the result (rw). */
    MOD_EV_CRITICAL_HIT,      /* CriticalHitEvent: entity = the player, other = the target, i0 = vanilla's crit,
                               * f0 = the damage modifier (rw); i1 (rw): 1 ALLOW (a crit), -1 DENY, 0 vanilla's. */
    MOD_EV_SLEEP_TIME_CHECK,  /* SleepingTimeCheckEvent: entity, x/y/z; i1 (rw): 1 ALLOW (it may be slept now), -1
                               * DENY, 0 vanilla's (night). */
    MOD_EV_SLEEP_LOCATION_CHECK, /* SleepingLocationCheckEvent: entity, x/y/z; i1 (rw): 1 ALLOW, -1 DENY, 0 vanilla's
                               * (a bed there). */
    MOD_EV_LOOTING_LEVEL,     /* LootingLevelEvent, server: entity = the dying one, other = the killer, s0 = damage
                               * type, i0 = the level (rw). */
    MOD_EV_ANVIL_UPDATE,      /* AnvilUpdateEvent: stacks[0] = left, [1] = right, [2] = the output (rw), s0 = the name,
                               * i0 = the cost (rw), i1 = the material cost (rw). Cancellable (no output). */
    MOD_EV_ANVIL_REPAIR,      /* AnvilRepairEvent, server: entity = the player, stacks[0] = left, [1] = right, [2] =
                               * the output, f0 = the anvil's break chance (rw). */
    MOD_EV_PROJECTILE_IMPACT, /* ProjectileImpactEvent (.Arrow, .Fireball, .Throwable by entity): entity = the
                               * projectile, i0 = what it hit (1 a block, 2 an entity), x/y/z, other = the entity hit.
                               * Cancellable (the impact does not happen). */
    MOD_EV_ANIMAL_TAME,       /* AnimalTameEvent, server: entity = the animal, other = the player. Cancellable. */
    MOD_EV_BABY_SPAWN,        /* BabyEntitySpawnEvent, server: entity = one parent, other = the other. Cancellable. */
    MOD_EV_ITEM_FISHED,       /* ItemFishedEvent, server: entity = the hook, other = the angler, stacks = the catch,
                               * i0 = the rod damage (rw). Cancellable (nothing is caught). */
    MOD_EV_LIVING_DESTROY_BLOCK, /* LivingDestroyBlockEvent, server: entity, x/y/z, i0 = the state. Cancellable. */
    MOD_EV_MOUSE,             /* MouseEvent, client, in the world: i0 = the button (-1 none), i1 = pressed, i2 = the
                               * wheel's delta, x / y = the pointer's motion. Cancellable (the game does not see it). */
    MOD_EV_PLAY_SOUND,        /* PlaySoundEvent, client: s0 = the sound event's name, i0 = its category, f0 / f1 =
                               * volume / pitch, d0..d2 = where; s1 (rw, as replacement) another sound to play.
                               * Cancellable (silence). */
    MOD_EV_LOOT_TABLE_LOAD,   /* LootTableLoadEvent, server: s0 = the table's name, s1 = its JSON; replacement (rw) the
                               * table a listener made of it. Cancellable (an empty table). */
    MOD_EV_GUI_OPEN,          /* GuiOpenEvent, client: s0 = the screen ("inventory", "chat", ..., NULL for none).
                               * Cancellable (it does not open). For the Lua mods: the Forge layer posts its own. */
    MOD_EV_ITEM_TOOLTIP,      /* ItemTooltipEvent, client: stacks[0] = the stack, entity = the player, i0 =
                               * advanced, lines (rw) the tooltip's lines after the name. */
    MOD_EV_BREAK_SPEED,       /* PlayerEvent.BreakSpeed: entity = the player, x/y/z, i0 = the state, f0 = the speed,
                               * f1 = the new speed (rw). Cancellable (the block cannot be broken). */
    MOD_EV_HARVEST_CHECK,     /* PlayerEvent.HarvestCheck: entity, i0 = the state, i1 = whether it is harvested (rw). */
    MOD_EV_BONEMEAL,          /* BonemealEvent, for the Lua mods (the Forge layer posts its own): w, entity = the player,
                               * x/y/z, i0 = the state; i1 (rw): 1 ALLOW (the meal is used), -1 DENY, 0 vanilla's.
                               * Cancellable (nothing happens). */
    MOD_EV_FILL_BUCKET,       /* FillBucketEvent, for the Lua mods (the Forge layer posts its own): entity = the player,
                               * stacks[0] = the bucket, i0 = what it points at (0 nothing, 1 a block, 2 an entity),
                               * x/y/z; i1 (rw) 1 ALLOW with stacks[1] (rw) the filled bucket. Cancellable (FAIL). */
    MOD_EV_POTION_APPLICABLE, /* PotionEvent.PotionApplicableEvent (isPotionApplicable): entity, i0 = the potion, i2 =
                               * its amplifier, x = its duration; i1 (rw): 1 ALLOW (an undead's regeneration too), -1
                               * DENY, 0 the entity's own answer. */
    MOD_EV_POTION_ADDED,      /* PotionEvent.PotionAddedEvent (addPotionEffect, before it combines): entity, i0 = the
                               * potion, i1 = duration, i2 = amplifier; x = 1 with y / z the old one's amplifier and
                               * duration when it already had it. */
    MOD_EV_POTION_REMOVE,     /* PotionEvent.PotionRemoveEvent (removePotionEffect, clearActivePotions): entity, i0 =
                               * the potion, i1 = duration, i2 = amplifier. Cancellable (it stays). */
    MOD_EV_POTION_EXPIRY,     /* PotionEvent.PotionExpiryEvent, server: the same, as its time runs out. */
    MOD_EV_FLYABLE_FALL,      /* PlayerFlyableFallEvent: entity = a player who may fly, f0 = the distance, f1 = the
                               * multiplier (a fall that does no damage). */
    MOD_EV_SPECIAL_SPAWN,     /* LivingSpawnEvent.SpecialSpawn, server: w, entity (not yet in the world), s0 = its type,
                               * d0..d2 = where, i0 = 1 from a spawner. Cancellable (onInitialSpawn is not called). */
    /* luareg */
    MOD_EV_ADVANCEMENT,       /* PlayerEvent.AdvancementEvent, server: entity = the player, s0 = the advancement that has
                               * just become done (PlayerAdvancements.grantCriterion). */
    MOD_EV_POTION_BREW_PRE,   /* PotionBrewEvent.Pre (ForgeEventFactory.onPotionAttemptBrew), server: the brewing stand at
                               * x, y, z; stacks (rw) its five slots, a copy. Cancellable: nothing brews, the slots
                               * become the event's. */
    MOD_EV_POTION_BREW_POST,  /* PotionBrewEvent.Post (onPotionBrewed): the same slots after brewing (rw). */
    /* r4: the Lua mods' side of what the Forge layer posts on its own path (forge_fml.inc), never gated open to it */
    MOD_EV_CHUNK_DATA_LOAD,   /* ChunkDataEvent.Load (AnvilChunkLoader, after the chunk's entities are in), server: w,
                               * x/z = the chunk, data = the compound it was read from (Nbt *, read and changed in
                               * place). */
    MOD_EV_CHUNK_DATA_SAVE,   /* ChunkDataEvent.Save (before the compound is written): the same, what a listener adds
                               * to data is written. */
    MOD_EV_MISSING_MAPPINGS,  /* RegistryEvent.MissingMappings (GameData.injectSnapshot, before a world opens): s0 = the
                               * registry, data = the WorldMissing whose entries of that registry a listener answers
                               * (action, a REMAP's target). */
    /* [luaevents] The rest of what the Forge layer posts to Forge mods, for the Lua mods: each fired at the engine call
     * site the Forge layer posts its own from (most through a hook mods.c now owns and hands on to the Forge layer:
     * g_mods_forge_* below), never gated open to the Forge layer, which has its own path. "result" fields are 1 ALLOW,
     * -1 DENY, 0 DEFAULT. */
    MOD_EV_PLAYER_TICK,       /* TickEvent.PlayerTickEvent: w, entity = the player, i0 = phase; the client's around the
                               * client tick (after ClientTickEvent), the server's for each player of a world at the
                               * end of its tick, start then end, as Events.java posts them. */
    MOD_EV_RENDER_TICK,       /* TickEvent.RenderTickEvent, client: i0 = phase (start: before the world's entities are
                               * drawn, end: after the HUD), f0 = partial. */
    MOD_EV_SERVER_ABOUT_TO_START, /* FMLServerAboutToStartEvent: s0 = the world's name (posted with the two below, where
                               * the Forge layer posts all three: server_net.c, once the server is up). */
    MOD_EV_SERVER_STARTING,   /* FMLServerStartingEvent: s0. */
    MOD_EV_SERVER_STOPPED,    /* FMLServerStoppedEvent, after FMLServerStoppingEvent (MOD_EV_SERVER_STOP). */
    MOD_EV_ITEM_PICKED_UP,    /* FML PlayerEvent.ItemPickupEvent, server, after the stack went into the inventory:
                               * entity = the player, other = the item entity, i0 = item id, i1 = how many it took. */
    MOD_EV_RENDER_LIVING_PRE, /* RenderLivingEvent.Pre, client: entity, d0..d2 = where it is drawn (camera-relative),
                               * f0 = partial. Cancellable (it is not drawn). */
    MOD_EV_RENDER_LIVING_POST,   /* RenderLivingEvent.Post: the same. */
    MOD_EV_RENDER_PLAYER_PRE,    /* RenderPlayerEvent.Pre: the same, for a player. Cancellable. */
    MOD_EV_RENDER_PLAYER_POST,   /* RenderPlayerEvent.Post. */
    MOD_EV_RENDER_SPECIALS_PRE,  /* RenderLivingEvent.Specials.Pre (RenderLivingBase.renderName): the same. Cancellable
                                  * (no name tag). */
    MOD_EV_RENDER_SPECIALS_POST, /* RenderLivingEvent.Specials.Post. */
    MOD_EV_RENDER_HAND,       /* RenderHandEvent, client: f0 = partial. Cancellable (no first-person hand). */
    MOD_EV_RENDER_SPECIFIC_HAND, /* RenderSpecificHandEvent: i0 = hand, f0 = partial, d0 = interpolated pitch, d1 = swing
                               * progress, d2 = equip progress, stacks[0] = the stack. Cancellable (that hand is not drawn). */
    MOD_EV_RENDER_OVERLAY_PRE,   /* RenderGameOverlayEvent.Pre, client: i0 = the element (HUD_EL_*, gui.h), f0 = partial,
                                  * x / y = the scaled width / height. Cancellable (that part of the HUD is not drawn;
                                  * HUD_EL_ALL: none of it). */
    MOD_EV_RENDER_OVERLAY_POST,  /* RenderGameOverlayEvent.Post: the same, after the part was drawn. */
    MOD_EV_FOG_COLORS,        /* EntityViewRenderEvent.FogColors, client: f0 = partial, d0..d2 = red, green, blue (rw). */
    MOD_EV_FOG_DENSITY,       /* EntityViewRenderEvent.FogDensity: f0 = partial, f1 = the density (rw). Cancellable (the
                               * fog is EXP fog of that density). */
    MOD_EV_RENDER_FOG,        /* EntityViewRenderEvent.RenderFogEvent: i0 = the fog mode (-1 sky, 0 terrain), f0 =
                               * partial, f1 = the far plane, d0 / d1 = the fog's start / end (rw). */
    MOD_EV_CAMERA_SETUP,      /* EntityViewRenderEvent.CameraSetup (orientCamera): f0 = partial, d0 = yaw, d1 = pitch,
                               * d2 = roll, all rw. */
    MOD_EV_FOV_MODIFIER,      /* EntityViewRenderEvent.FOVModifier (getFOVModifier): f0 = partial, f1 = the fov (rw). */
    MOD_EV_GUI_INIT_PRE,      /* GuiScreenEvent.InitGuiEvent.Pre, client: s0 = the screen, x / y = its width / height. */
    MOD_EV_GUI_INIT_POST,     /* InitGuiEvent.Post: the same. */
    MOD_EV_GUI_DRAW_PRE,      /* DrawScreenEvent.Pre: s0, x / y = the mouse, f0 = partial. Cancellable (drawScreen is
                               * not called). */
    MOD_EV_GUI_BACKGROUND_DRAWN, /* BackgroundDrawnEvent: the same, after the screen drew. */
    MOD_EV_GUI_DRAW_POST,     /* DrawScreenEvent.Post: the same. */
    MOD_EV_GUI_KEY_PRE,       /* KeyboardInputEvent.Pre: s0, i0 = key code (0 for a typed character), i1 = the
                               * character. Cancellable (the screen does not get it). */
    MOD_EV_GUI_KEY_POST,      /* KeyboardInputEvent.Post: the same, after the screen had it. */
    MOD_EV_GUI_MOUSE_PRE,     /* MouseInputEvent.Pre: s0, x / y = the mouse, i0 = button, i1 = 0 press, 1 release, 2
                               * wheel, i2 = the wheel's notches. Cancellable (the screen does not get it). */
    MOD_EV_GUI_MOUSE_POST,    /* MouseInputEvent.Post: the same, after the screen had it. */
    MOD_EV_POPULATE_PRE,      /* PopulateChunkEvent.Pre, server: w, x / z = the chunk, i1 = hasVillageGenerated. */
    MOD_EV_POPULATE_POST,     /* PopulateChunkEvent.Post: the same. */
    MOD_EV_POPULATE,          /* PopulateChunkEvent.Populate: w, x / z, i0 = the type (EVP_*), i1; i2 (rw) the result:
                               * DENY leaves the feature out. */
    MOD_EV_DECORATE_PRE,      /* DecorateBiomeEvent.Pre: w, x / z = the chunk. */
    MOD_EV_DECORATE_POST,     /* DecorateBiomeEvent.Post. */
    MOD_EV_DECORATE,          /* DecorateBiomeEvent.Decorate: w, x / z the chunk, i0 = the type (EVD_*), i1 = 1 with d0..d2
                               * the placement; i2 (rw) the result. */
    MOD_EV_ORE_GEN_PRE,       /* OreGenEvent.Pre: w, x / z = the chunk's corner block. */
    MOD_EV_ORE_GEN_POST,      /* OreGenEvent.Post. */
    MOD_EV_ORE_GEN,           /* OreGenEvent.GenerateMinable: w, x / z, i0 = the type (EVO_*); i2 (rw) the result. */
    MOD_EV_REPLACE_BIOME_BLOCKS, /* ChunkGeneratorEvent.ReplaceBiomeBlocks: w, x / z = the chunk, data = the primer
                               * (Primer *, changed in place); i2 (rw) DENY skips vanilla's surface pass. */
    MOD_EV_INIT_NOISE_FIELD,  /* ChunkGeneratorEvent.InitNoiseField: w, x/y/z = the field's origin, i0 = its size n, d0..d2
                               * = its x / y / z sizes, data = the field (double[n], rw); i2 (rw) DENY uses the field
                               * as the handlers left it instead of computing one. */
    MOD_EV_SAPLING_GROW_TREE, /* SaplingGrowTreeEvent: w, x/y/z; i2 (rw) DENY grows no tree. */
    MOD_EV_BIOME_GRASS_COLOR, /* BiomeEvent.GetGrassColor, client (and the chunk mesher's threads): i0 = the biome, i1 =
                               * the original colour, i2 = the new one (rw). */
    MOD_EV_BIOME_FOLIAGE_COLOR, /* BiomeEvent.GetFoliageColor: the same. */
    MOD_EV_BIOME_WATER_COLOR, /* BiomeEvent.GetWaterColor: the same. */
    MOD_EV_TEXTURE_STITCH_PRE,  /* TextureStitchEvent.Pre, client, as the block atlas is about to be stitched. */
    MOD_EV_TEXTURE_STITCH_POST, /* TextureStitchEvent.Post: it is stitched. */
    MOD_EV_MODEL_BAKE,        /* ModelBakeEvent: the models are being baked. */
    MOD_EV_COLOR_HANDLER_BLOCK, /* ColorHandlerEvent.Block: once, before the first bake - the time to register block
                               * colours. */
    MOD_EV_COLOR_HANDLER_ITEM,  /* ColorHandlerEvent.Item: the same, for item colours. */
    MOD_EV_PLAY_SOUND_SOURCE,   /* PlaySoundSourceEvent, client: s0 = the sound event, i0 = its category, d0..d2 = where:
                                 * a sound has started on a channel. */
    MOD_EV_PLAY_STREAMING_SOURCE, /* PlayStreamingSourceEvent: the same for a streamed one (music, a record). */
    MOD_EV_SCREENSHOT,        /* ScreenshotEvent, client: s0 = the file (replacement, rw: another file), component (rw)
                               * the chat message. Cancellable (nothing is written; the message is said). */
    MOD_EV_ENTITY_CONSTRUCTING, /* EntityEvent.EntityConstructing: w, entity, made and not yet in the world. */
    MOD_EV_GAMERULE_CHANGE,   /* GameRuleChangeEvent, server: w, s0 = the rule, s1 = its value now. */
    MOD_EV_POTENTIAL_SPAWNS,  /* WorldEvent.PotentialSpawns, server: w, x/y/z, i0 = the creature type (0 monster, 1
                               * creature, 2 ambient, 3 water), data = the ModSpawnList (rw). Cancellable (nothing
                               * spawns there). */
    /* [luagui] the rest of the events, screens and client */
    MOD_EV_GUI_ACTION_PRE,    /* GuiScreenEvent.ActionPerformedEvent.Pre, client: s0 = the screen, data = its ModGuiButtons
                               * (the buttonList, rw), i0 = the index of the button pressed in it (rw: setButton).
                               * Cancellable (no press sound, no Post). */
    MOD_EV_GUI_ACTION_POST,   /* ActionPerformedEvent.Post: the same, after the press sound, while the screen is up. */
    MOD_EV_RENDER_WORLD_LAST, /* RenderWorldLastEvent, client: f0 = partial; what a Lua handler draws is recorded with the
                               * world pass (mod_lua_ext.c) and drawn where Forge posts it, before the hand. */
    MOD_EV_INIT_MAP_GEN,      /* InitMapGenEvent, server: w, i0 = the type (EVM_*), i1 = 1 when the Forge layer's handlers
                               * replaced it already; a Lua handler's new_gen becomes the type's replacement in that
                               * dimension (the structures API, sc.structures.replace). */
    MOD_EV_FORCE_CHUNK,       /* ForgeChunkManager.ForceChunkEvent, server: w (NULL when not loaded), x / z = the chunk,
                               * i0 = the dimension, s0 = the ticket's mod, i2 = the ticket (a Lua registry ref, or
                               * LUA_NOREF for a Forge mod's: then i1 = its ForgeChunkManager.Type). */
    MOD_EV_UNFORCE_CHUNK,     /* UnforceChunkEvent: the same. */
    /* [luasys] net.minecraftforge.fluids.FluidEvent, as FluidEvent.fireEvent posts it on MinecraftForge.EVENT_BUS:
     * w, x / y / z = getPos, s0 = the FluidStack's fluid, i0 = its amount, data = its tag (const Nbt *, NULL for
     * none), i1 = getAmount (filling, draining), i2 = the tank (a Lua registry ref, LUA_NOREF for none: a Java mod's
     * tank, or none at all for motion and spilled). Not cancellable. f0 = 1 when the Forge layer posted it on its own
     * bus already (a Java mod's FluidTank). */
    MOD_EV_FLUID_MOTION,      /* FluidEvent.FluidMotionEvent */
    MOD_EV_FLUID_FILLING,     /* FluidEvent.FluidFillingEvent */
    MOD_EV_FLUID_DRAINING,    /* FluidEvent.FluidDrainingEvent */
    MOD_EV_FLUID_SPILLED,     /* FluidEvent.FluidSpilledEvent */
    /* portal.h (SlopCraft's own, no Forge event): an entity went through a seamless portal, on the server - entity,
     * w, i0 = the portal's id, d0..d2 = where its eye (a player's) or centre was before. Not cancellable. */
    MOD_EV_PORTAL_CROSS,
    MOD_EV_COUNT
};
/* the first of the events above that reach the Forge layer only while it listens for them */
#define MOD_EV_FIRST_GATED MOD_EV_LIVING_UPDATE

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
    int i2;
    float f1;             /* a second amount: a fall's damage multiplier */
    double d0, d1, d2;    /* a position or ratios carried in full (an ender teleport's target, a knockback) */
    struct ItemStack *stacks; /* a list of stacks a listener may change (drops): malloc'd; the caller of mods_fire owns
                               * it and frees it with mods_event_stacks_free (a listener replaces it whole with
                               * mods_event_stacks_set) */
    int nstacks;
    int *list;            /* a list of numbers a listener may change (an explosion's blocks, x y z): malloc'd, owned as
                           * stacks is, nlist numbers in it */
    int nlist;
    struct Entity **ents; /* a list of entities a listener may shorten (an explosion's victims): the caller's array */
    int nents;
    char **lines;         /* lines of text a listener may change (a tooltip): malloc'd, each malloc'd; the caller of
                           * mods_fire owns them and frees them with mods_event_lines_free */
    int nlines;
    void *data;           /* r4: what an event hands over whole: a chunk's compound (Nbt *), a world's missing
                           * mappings (WorldMissing *) */
} ModEvent;

int  mods_fire(ModEvent *ev);       /* returns !ev->cancelled; 1 when no mod is loaded */
/* 1 when firing an event of this type would reach a listener: a call site whose event costs work to make (a list
 * of drops to collect) asks first */
int  mods_listened(int type);
/* The Forge layer listens for every type, but from MOD_EV_FIRST_GATED on only reaches Java while a Forge handler
 * listens for the type's event class: forge_ext.c sets that here whenever Forge's bus changes. */
void mods_forge_gate(int type, int on);
/* the event's stack list: replaced whole (st is taken over; the old one freed), and freed */
void mods_event_stacks_set(ModEvent *ev, struct ItemStack *st, int n);
void mods_event_stacks_free(ModEvent *ev);
void mods_event_lines_set(ModEvent *ev, char **lines, int n);
void mods_event_lines_free(ModEvent *ev);
/* The lock every entry into the mods' code holds - the Lua state and the Java side are one-thread-at-a-time, and
 * both the client's thread and the integrated server's reach them. Reentrant for the thread that holds it.
 * mods_lock is for an entry that may run Lua: on the client's thread it also waits for the tick lock the server's
 * thread holds across its tick (mods.c). mods_lock_forge is for one that cannot - the Forge layer's calls - and
 * takes the bus lock alone. mods_unlock ends either. Each records the function it is called from, for SC_JNILOG
 * (mods.c): how many entries each call site makes on each thread, how long it held the lock and waited for it. */
void mods_lock_at(const char *site);
void mods_lock_forge_at(const char *site);
#define mods_lock() mods_lock_at(__func__)
#define mods_lock_forge() mods_lock_forge_at(__func__)
void mods_unlock(void);
/* mods_lock if it can be had without waiting (1), else nothing (0) */
int  mods_lock_try_at(const char *site);
int  mods_lock_forge_try_at(const char *site);
#define mods_lock_try() mods_lock_try_at(__func__)
#define mods_lock_forge_try() mods_lock_forge_try_at(__func__)
/* game.c, once a frame before the ticks: what the mods' handlers on the server's thread queued for the client */
void mods_client_frame(void);
/* The integrated server's thread with Lua mods loaded (server_net.c): the tick lock is in use, and the thread holds
 * it around everything it runs. */
void mods_tick_set_in_use(int on);
void mods_tick_hold(void);
void mods_tick_release(void);
/* The server's thread, between two ticks it runs holding the tick lock, or two chunks it generates: a thread waiting
 * for it goes first, and has it for the rest of its turn - game.c calls mods_lock_turn_end once the frame's ticks and
 * drawing callbacks are done, and again after the swap. */
void mods_lock_yield(void);
void mods_lock_turn_end(void);
/* A Forge mod's worldgen call on the server's thread (mods.c, A MOD'S WORLDGEN, LET INTO): begin and end around the
 * call, with the bus lock held (the value restores an outer one); the yield point is called by the engine's natives
 * such a call reaches for every block it reads or writes, and lets a client thread waiting for the bus lock in there.
 * The Forge layer sets the hook that says whether the thread's Java may be stopped where it is. */
int  mods_gen_begin(void);
void mods_gen_end(int saved);
void mods_gen_yield_point(void);
extern int (*g_mods_gen_yield_ok_hook)(void);
/* The seconds the client's thread waited for the server's tick lock since the last call (game.c: a tick of the
 * client that waited for one of the server's moves the client's tick clock on by as much, so the next one comes
 * after the server's tick rather than inside it again) */
double mods_tick_lock_waited(void);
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
/* 0: a mod cancelled it. The hurt event's amount comes back through *amount. Death and attack carry the damage's
 * immediate source too (the arrow of a shot, where source is the shooter): i1 of the event is its id + 1, 0 without
 * one */
int  mods_event_entity_death_by(struct Entity *e, const char *damage_type, struct Entity *killer, struct Entity *immediate);
int  mods_event_entity_hurt_by(struct Entity *e, const char *damage_type, struct Entity *source, struct Entity *immediate,
                               float *amount);
int  mods_event_entity_attacked_by(struct Entity *e, const char *damage_type, struct Entity *source,
                                   struct Entity *immediate, float amount);
int  mods_event_entity_hurt(struct Entity *e, const char *damage_type, struct Entity *source, float *amount);
int  mods_event_entity_spawn(struct World *w, struct Entity *e);
int  mods_event_item_use(struct World *w, struct Entity *player, int item_id, int hand);
/* PlayerInteractEvent.RightClickBlock: 0 when a mod cancelled it, and what the listeners denied (ModEvent.result)
 * in *deny */
int  mods_event_block_interact_ex(struct World *w, struct Entity *player, int x, int y, int z, uint32_t state, int face, int *deny);
int  mods_event_attack_entity(struct World *w, struct Entity *player, struct Entity *target);
int  mods_event_item_pickup(struct World *w, struct Entity *player, struct Entity *item, int item_id, int count);
void mods_event_item_crafted(struct Entity *player, int item_id, int count);
void mods_event_item_smelted(struct Entity *player, int item_id, int count);
int  mods_event_explosion(struct World *w, struct Entity *exploder, double x, double y, double z, float strength);
int  mods_event_command(const char *sender, const char *line);
/* The events from MOD_EV_LIVING_UPDATE on, one call each where Forge's patches post them; every one is "go ahead" (1),
 * or changes nothing, with no mod loaded or nobody listening. A stack list (drops) is taken over and given back:
 * *drops / *n in, what is to drop out (*drops NULL and *n 0 when the event was cancelled). */
int  mods_event_living_update(struct Entity *e);
void mods_event_living_jump(struct Entity *e);
int  mods_event_living_fall(struct Entity *e, float *distance, float *multiplier);
int  mods_event_living_drops(struct Entity *e, const char *damage_type, struct Entity *source, int looting,
                             int recently_hit, struct ItemStack **drops, int *n);
int  mods_event_living_xp_drop(struct Entity *e, struct Entity *player, int *xp);
void mods_event_living_set_target(struct Entity *e, struct Entity *target);
int  mods_event_living_heal(struct Entity *e, float *amount);
int  mods_event_living_damage(struct Entity *e, const char *damage_type, struct Entity *source, float *amount);
int  mods_event_living_knockback(struct Entity *e, struct Entity *attacker, float *strength, double *xr, double *zr);
int  mods_event_struck_by_lightning(struct Entity *e, struct Entity *bolt);
int  mods_event_entity_mount(struct Entity *rider, struct Entity *mount, int mounting);
int  mods_event_travel_dimension(struct Entity *e, int dim);
int  mods_event_item_toss(struct Entity *item, struct Entity *player);
int  mods_event_item_expire(struct Entity *item, int *extra_life);
int  mods_event_entity_interact(struct Entity *player, struct Entity *target, int hand);
int  mods_event_block_click(struct World *w, struct Entity *player, int x, int y, int z, int face, int *deny);
void mods_event_player_clone(struct Entity *now, struct Entity *before, int death);
void mods_event_tracking(struct Entity *player, struct Entity *target, int start);
/* 0: sleep as vanilla decides; n > 0: EntityPlayer.SleepResult ordinal n - 1, which trySleep returns instead */
int  mods_event_player_sleep(struct Entity *player, int x, int y, int z);
void mods_event_player_wake(struct Entity *player, int immediately, int update_world, int set_spawn);
int  mods_event_pickup_xp(struct Entity *player, struct Entity *orb);
int  mods_event_harvest_drops(struct World *w, int x, int y, int z, uint32_t state, struct Entity *harvester,
                              int fortune, int silk_touch, float *chance, struct ItemStack **drops, int *n);
void mods_event_chunk(struct World *w, int cx, int cz, int load);
/* the event's result: 1 ALLOW, -1 DENY, 0 DEFAULT */
int  mods_event_crop_grow_pre(struct World *w, int x, int y, int z, uint32_t state);
void mods_event_crop_grow_post(struct World *w, int x, int y, int z, uint32_t before, uint32_t after);
int  mods_event_check_spawn(struct World *w, struct Entity *e, double x, double y, double z, int spawner);
int  mods_event_allow_despawn(struct World *w, struct Entity *e);
int  mods_event_ender_teleport(struct Entity *e, double *x, double *y, double *z, float *damage);
void mods_event_equipment_change(struct Entity *e, int slot, const struct ItemStack *from, const struct ItemStack *to);
int  mods_event_note_play(struct World *w, int x, int y, int z, uint32_t state, int *instrument, int *note);
int  mods_event_farmland_trample(struct World *w, int x, int y, int z, struct Entity *e, float distance);
/* local bit 0: the integrated server's pipe; bit 1 [fgmisc]: FML's handshake made it a MODDED connection */
void mods_event_client_connection(int connected, int local);
float mods_event_fov_update(struct Entity *player, float fov);              /* the new modifier */
int  mods_event_entity_interact_at(struct Entity *player, struct Entity *target, double hx, double hy, double hz, int hand);
int  mods_event_player_set_spawn(struct Entity *player, int x, int y, int z, int forced, int clear);
/* blocks: x, y, z triples, taken over and given back; victims: the caller's array, shortened in place */
int  mods_event_explosion_detonate(struct World *w, struct Entity *exploder, double x, double y, double z, float size,
                                   int **blocks, int *nblocks, struct Entity **victims, int *nvictims);
int  mods_event_neighbor_notify(struct World *w, int x, int y, int z, uint32_t state, int sides, int force_redstone);
void mods_event_container(struct Entity *player, int window, int open);
void mods_event_click_empty(struct Entity *player, int right, int hand);
int  mods_event_use_hoe(struct Entity *player, int x, int y, int z, const struct ItemStack *hoe);
int  mods_event_arrow_nock(struct Entity *player, const struct ItemStack *bow, int hand, int has_ammo);
int  mods_event_arrow_loose(struct Entity *player, const struct ItemStack *bow, int *charge, int has_ammo);
/* phase 0 Start, 1 Tick, 2 Stop: 0 when cancelled, *duration as a listener left it */
int  mods_event_use_item(int phase, struct Entity *e, const struct ItemStack *st, int *duration);
/* *result is replaced by the listener's (freed and remade) */
void mods_event_use_item_finish(struct Entity *e, const struct ItemStack *item, struct ItemStack *result);
/* whether the hit is a critical one, and its modifier (1.5 for vanilla's) */
int  mods_event_critical_hit(struct Entity *player, struct Entity *target, int vanilla, float *modifier);
/* location 0: SleepingTimeCheckEvent, 1: SleepingLocationCheckEvent; the result (1 ALLOW, -1 DENY, 0 DEFAULT) */
int  mods_event_sleep_check(int location, struct Entity *player, int x, int y, int z);
int  mods_event_looting_level(struct Entity *target, struct Entity *killer, const char *damage_type, int level);
/* 0: cancelled (no output), 1: vanilla's own, 2: *out, *cost and *material_cost are the listener's */
int  mods_event_anvil_update(const struct ItemStack *left, const struct ItemStack *right, const char *name, int base_cost,
                             struct ItemStack *out, int *cost, int *material_cost);
float mods_event_anvil_repair(struct Entity *player, const struct ItemStack *left, const struct ItemStack *right,
                              const struct ItemStack *out, float chance);
int  mods_event_projectile_impact(struct Entity *projectile, int hit, int x, int y, int z, struct Entity *hit_entity);
int  mods_event_animal_tame(struct Entity *animal, struct Entity *player);
/* [fgmisc] *child in: the child the parents made (not yet in the world; NULL: none), out: the one to be born - the
 * same, NULL, or a listener's own (BabyEntitySpawnEvent.setChild), which is in the world already (*spawned = 1) */
int  mods_event_baby_spawn(struct Entity *a, struct Entity *b, struct Entity **child, int *spawned);
int  mods_event_item_fished(struct Entity *hook, struct Entity *angler, const struct ItemStack *drops, int n, int *rod_damage);
int  mods_event_living_destroy_block(struct Entity *e, int x, int y, int z, uint32_t state);
int  mods_event_mouse(int button, int pressed, int wheel, int dx, int dy);
/* 0: silence; *replacement (malloc'd, or NULL) another sound event to play instead */
int  mods_event_play_sound(const char *name, int category, float volume, float pitch, double x, double y, double z,
                           char **replacement);
/* 0: cancelled; *replacement (malloc'd, or NULL) the table's JSON as a listener left it */
int  mods_event_loot_table_load(const char *name, const char *json, char **replacement);
int  mods_event_gui_open(const char *screen);
/* the lines after the name, up to max of 256 bytes: a listener may add, remove or change them */
void mods_event_item_tooltip(const struct ItemStack *st, struct Entity *player, int advanced, char lines[][256], int *n, int max);
/* the speed a listener left (below 0: it cannot be broken) */
float mods_event_break_speed(struct Entity *player, int x, int y, int z, uint32_t state, float speed);
int  mods_event_harvest_check(struct Entity *player, uint32_t state, int can);
/* -1 cancelled / DENY, 1 ALLOW, 0 vanilla's */
int  mods_event_bonemeal(struct World *w, struct Entity *player, int x, int y, int z, uint32_t state);
/* -1 cancelled, 1 ALLOW with *filled the listener's bucket, 0 vanilla's */
int  mods_event_fill_bucket(struct Entity *player, const struct ItemStack *bucket, int hit, int x, int y, int z,
                            struct ItemStack *filled);
/* EntityLivingBase's potion hooks (potion.c): 1 ALLOW, -1 DENY, 0 the entity's own answer; Remove 0 = cancelled */
int  mods_event_potion_applicable(struct Entity *e, int potion, int amplifier, int duration);
void mods_event_potion_added(struct Entity *e, int potion, int duration, int amplifier, int had, int old_amp, int old_dur);
int  mods_event_potion_remove(struct Entity *e, int potion, int duration, int amplifier);
void mods_event_potion_expiry(struct Entity *e, int potion, int duration, int amplifier);
void mods_event_flyable_fall(struct Entity *player, float distance, float multiplier);
/* luareg: AdvancementEvent; the brewing stand's PotionBrewEvent.Pre (0: cancelled - slots[] are then the event's, and
 * Post has been fired when Forge fires it) and .Post (slots[] as the handlers left them) */
void mods_event_advancement(struct Entity *player, const char *advancement);
int  mods_event_potion_brew_pre(struct World *w, int x, int y, int z, struct ItemStack *slots, int n);
void mods_event_potion_brew_post(struct World *w, int x, int y, int z, struct ItemStack *slots, int n);
/* 0: cancelled, the mob's onInitialSpawn is skipped */
int  mods_event_special_spawn(struct World *w, struct Entity *e, double x, double y, double z, int spawner);
void mods_event_server(int started, const char *world_name);
void mods_event_key_input(int code, int down);   /* game.c, in the world with no screen open */
/* [luaevents] gui_chat.c: ClientCommandHandler.executeCommand for a typed "/..." line (without the slash): 1 when a Lua
 * mod's client command took it (it ran on the client and is not sent); NULL without mods */
extern int (*g_mods_client_command_hook)(const char *line);
/* [luaevents] the call sites of the events past MOD_EV_MISSING_MAPPINGS that have no hook of their own: */
void mods_event_render_tick(int phase, float partial);                 /* game.c render_frame, start and end */
void mods_event_item_picked_up(struct Entity *player, struct Entity *item, int item_id, int count);   /* player.c */
/* game.c's HUD and the player list: 0 when a Pre was cancelled (that part is not drawn); phase 0 Pre, 1 Post */
int  mods_event_render_overlay(int element, int phase, float partial, int width, int height);
/* game.c game_screenshot: 0 when cancelled (*message, malloc'd or NULL, is said instead); *file another file
 * (malloc'd) or NULL, *message the chat line to say instead of vanilla's (malloc'd) or NULL */
int  mods_event_screenshot(const char *path, char **file, char **message);
/* game.c: the GuiScreenEvents of an engine screen, by GSE_* (game.h; the Forge layer's hook gets them first, its
 * answer in taken), and DrawScreenEvent.Pre (mods_event_gui_draw_pre: 0 = cancelled, the screen is not drawn) */
int  mods_event_gui_screen(const char *screen, int what, int a, int b, int c, float partial, int width, int height, int taken);
int  mods_event_gui_draw_pre(const char *screen, int mouse_x, int mouse_y, float partial);
/* [luagui] the buttons the Lua mods added to an engine screen (GuiScreen.buttonList: the engine's own buttons are its
 * screen's), laid out by InitGuiEvent's handlers, drawn by mods_event_gui_screen(GSE_DRAW) between
 * BackgroundDrawnEvent and DrawScreenEvent.Post as GuiScreen.drawScreen draws its list */
/* [forgegui] serial: 0 for a mod's button, else the engine screen's own button it stands for (game.h ScreenButton):
 * the list a handler gets is the screen's own buttons, then the mods', and what it does to the screen's own (moves,
 * relabels, hides, removes) is done to them */
typedef struct ModGuiButton { int id, x, y, w, h, enabled, visible; char label[128]; unsigned serial; } ModGuiButton;
typedef struct ModGuiButtons { ModGuiButton *b; int n, cap; } ModGuiButtons;
/* GuiScreen.setWorldAndResolution's InitGuiEvent.Pre (phase 0: the list as it stands; 0 = cancelled, initGui is not
 * called and the list not cleared, else it is cleared) and .Post (phase 1, after initGui); _ex with the Forge layer's
 * answer to its own Pre (cancelled: the Lua handlers' event starts cancelled) */
int  mods_event_gui_init(const char *screen, int phase, int width, int height);
int  mods_event_gui_init_ex(const char *screen, int phase, int width, int height, int cancelled);
/* [forgegui] GuiScreen.mouseClicked's ActionPerformedEvent for the engine screen's own button *serial: phase 0 Pre (0 =
 * cancelled; *serial the button setButton left, 0 a mod's), phase 1 Post */
int  mods_event_gui_action(const char *screen, int phase, unsigned *serial);
/* [forgegui3] GuiScreen.mouseClicked's loop over the Lua mods' buttons in the list (a left press at x, y; game.c
 * screen_mods_press): the first the press is on - ActionPerformedEvent.Pre, 0 when cancelled (the loop ends), else its
 * press sound and 1 with the button the screen's actionPerformed gets (*serial one of the screen's own a handler's
 * setButton picked, else 0 and the mod's button: game.h screen_action_mod_button) and .Post owed after it
 * (mods_event_gui_action phase 1 with that serial); -1 when the press is on none of them */
int  mods_gui_buttons_press(const char *screen, int x, int y, unsigned *serial);
/* [forgegui4] the same from the mods' button *from on (by its place among them), *from then the place after the one
 * pressed: GuiScreen.mouseClicked's loop goes on past it, every button the press is on */
int  mods_gui_buttons_press_from(const char *screen, int x, int y, unsigned *serial, int *from);
/* [luagui] RenderGameOverlayEvent's subclasses: the Text event's line lists (each malloc'd; a handler may change them),
 * Chat's corner, and BossInfo's bar (increment rw) */
typedef struct ModHudInfo {
    char **left, **right;
    int nleft, nright;
    int pos_x, pos_y;
    const char *boss_name;
    float boss_percent;
    int boss_color, boss_overlay, boss_x, boss_y, boss_increment;
    int boss_darken, boss_music, boss_fog;
    uint8_t boss_uuid[16];   /* [forgegui] BossInfo.getUniqueId (all 0 for the integrated world's own bar) */
} ModHudInfo;
/* [forgegui] RenderGameOverlayEvent.BossInfo on the Forge layer's bus: the bars the HUD went through this frame (each
 * BOSSINFO Pre with its info), which the layer's HUD pass - after the engine's HUD - posts the event for, and its
 * answers, which the next frame's bar of that uuid starts from (cancelled: not drawn; getIncrement), as a cancelled
 * element's Pre is left out of the next frame */
typedef struct ModBossBar { uint8_t uuid[16]; char name[256]; float percent; int color, overlay, flags; } ModBossBar;
int  mods_boss_bars(ModBossBar *out, int max);
void mods_boss_answers(const int *cancel_increment, int n);   /* (cancelled, increment) for each bar mods_boss_bars gave */
int  mods_event_render_overlay_ex(int element, int phase, float partial, int width, int height, ModHudInfo *info);
void mods_hud_info_free(ModHudInfo *info);
/* [luagui] ScreenShotHelper's ScreenshotEvent with the image (rgba, w x h, top row first) a handler may read and change */
int  mods_event_screenshot_image(const char *path, uint8_t *rgba, int w, int h, char **file, char **message);
/* [luagui] ForgeChunkManager.forceChunk / unforceChunk's events: ticket a Lua registry ref (LUA_NOREF for none) */
void mods_event_chunk_force(int force, struct World *w, int dim, int cx, int cz, const char *mod, int ticket_ref, int type);
/* [luagui] gen.c: InitMapGenEvent for the Lua mods, before the map generators are asked (a handler's replacement joins
 * them); NULL without mods */
extern void (*g_mods_init_map_gen_hook)(struct World *w, int kind);
struct Nbt;
/* [luasys] level.dat's Forge compound: read as the world opens (NULL when it has none), written with level.dat */
extern void (*g_mods_forge_data_load_hook)(const struct Nbt *forge);
extern void (*g_mods_forge_data_save_hook)(struct Nbt *forge);
/* [luagui] gui_chat.c: ClientCommandHandler.autoComplete for the line left of the cursor ("/..."): the client commands'
 * completions as TabCompleter merges them in front of the server's; NULL without Lua mods */
extern int (*g_mods_client_complete_hook)(const char *line, char out[][64], int max);
/* [luagui] world.c: a Lua dimension's WorldProvider.calculateCelestialAngle(worldTime, partial) (what 0) and
 * getMoonPhase(worldTime) (what 1) given as functions, asked when the world asks: 1 with *out set */
extern int (*g_mods_provider_fn_hook)(struct World *w, int what, float partial, float *out);
/* render_world.c: EntityViewRenderEvent.CameraSetup (yaw / pitch / roll in and out) and FOVModifier (the fov) */
extern void  (*g_rw_camera_hook)(float partial, float *yaw, float *pitch, float *roll);
extern float (*g_rw_fov_hook)(float partial, float fov);
/* [bodies] render_world.c: a rider's camera - yaw, pitch, roll and the third person distance - set by the body it rides
 * (mod_lua_body.c); 1 when it set them */
extern int (*g_rw_rider_camera_hook)(struct Entity *view, float partial, float *yaw, float *pitch, float *roll, double *dist);
/* [luagui] their Forge-layer half (forge_ext.c: Sky.cameraSetup / fovModifier), which mods.c asks before the Lua mods */
extern void  (*g_mods_forge_camera)(float partial, float *yaw, float *pitch, float *roll);
extern float (*g_mods_forge_fov)(float partial, float fov);
/* sound.c: a sound has started on a channel (Forge's PlaySoundSourceEvent / PlayStreamingSourceEvent); NULL without
 * mods */
extern void (*g_sound_source_hook)(const char *event, int category, double x, double y, double z, int stream);
/* spawner.c: WorldEvent.PotentialSpawns for the list WorldServer.getSpawnListEntryForTypeAt draws from; NULL without
 * mods. e[0..n) in (orig[i] = i), out: the list as the listeners left it (orig[i] the index of the entry it was, -1
 * for one a listener added); the new count, -1 when cancelled (nothing spawns). Names are interned. */
struct ModSpawnEntry;
extern int (*g_mods_potential_spawns_hook)(struct World *w, int cat, int x, int y, int z, struct ModSpawnEntry *e, int *orig,
                                           int n, int max);
/* [forgegui] spawner.c: the Forge layer's PotentialSpawns for a vanilla world's lists, before the Lua mods' (forge_ext.c) */
extern int (*g_forge_potential_spawns_hook)(struct World *w, int cat, int x, int y, int z, struct ModSpawnEntry *e, int *orig,
                                            int n, int max);
/* [forgegui] a Lua mod's ticket forced (1) or unforced a chunk: the Forge layer's ForceChunkEvent / UnforceChunkEvent
 * (ChunkLoading.luaTicket), before the Lua mods' own; NULL without the layer */
extern void (*g_forge_ticket_event_hook)(int force, int dim, int cx, int cz, const char *mod, int type);
/* the hooks mods.c now owns, whose Forge-layer half forge_ext.c / forge_sim.inc set here instead of on the engine's
 * pointer: mods.c hands each call on to the Forge layer and then fires the Lua mods' event (render_mobs.c's
 * RenderLivingEvent, render_entities.c's hand, gen*.c's terrain events, gen_biome.c's colours, commands.c's game
 * rule, spawner.c's possible creatures) */
struct ItemStack;
extern int  (*g_mods_forge_rm_render_event)(struct Entity *e, int player, int phase, double x, double y, double z,
                                            float partial);
extern int  (*g_mods_forge_rm_hand)(int hand, float partial, float pitch, float swing, float equip, const struct ItemStack *st);
/* (the terrain events' and the biome colours' Forge halves are in gen_biome.h, beside the engine's pointers) */
extern void (*g_mods_forge_gamerule_changed)(struct World *w, const char *name);
/* mods_draw.c: the fog events' Lua half, after the Forge layer's (FogColors in place; FogDensity: the density a
 * handler set by cancelling, < 0 none; RenderFogEvent: 1 when a handler moved the start or the end) */
void  mods_event_fog_colors(float partial, float *r, float *g, float *b);
float mods_event_fog_density(float partial, float density);
int   mods_event_render_fog(int mode, float far_dist, float partial, float *start, float *end);
/* mods_models.c: 0 TextureStitchEvent.Pre, 1 .Post, 2 ModelBakeEvent (the first after ColorHandlerEvent) */
void  mods_event_models(int what);
/* mods.c: the engine hooks the events above hang on, set once a mod of either kind is loaded */
void  mods_install_event_hooks(void);
/* the Lua mods' own front end to a dimension's sky (mod_lua.c, sc.dimensions.register's sky fields): mods_draw.c asks
 * every set of sky hooks registered, the Forge layer's and this, each answering for its own dimensions */
int  mods_sky_hooks_count(void);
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
 * ores above: fn runs those whose weight (registerWorldGenerator's modGenerationWeight) is in lo .. hi - called
 * once per populate with INT_MIN .. INT_MAX, or in several ranges around the Lua mods' generators' weights */
void mods_populate_listener(void (*fn)(struct World *w, int cx, int cz, int lo, int hi));
extern void (*g_mods_populate_hook)(struct World *w, int cx, int cz);   /* gen.c calls it; NULL without mods */
/* [luastruct] the Lua mods' world generators (their own structures, mod_lua_struct.c), in the same list as the
 * Forge mods' by weight: weights(w, out, max) the distinct weights they have in w, ascending; fn(w, cx, cz, weight)
 * runs those of that weight. NULLs: none */
void mods_lua_generators(int (*weights)(const struct World *w, int *out, int max),
                         void (*fn)(struct World *w, int cx, int cz, int weight));
/* world.c calls it when a server chunk has been loaded and the chunks around it populated; NULL without mods */
extern void (*g_mods_chunk_loaded_hook)(struct World *w, int cx, int cz);
/* world.c calls it as a chunk loads (ChunkEvent.Load) and unloads (Unload), on both sides; NULL without mods */
extern void (*g_mods_chunk_event_hook)(struct World *w, int cx, int cz, int load);
/* [fgmisc] world.c, with a chunk's whole compound as it is read (op 0) and written (op 1), and as it unloads (op 2,
 * root NULL): Forge's ChunkDataEvent.Load / .Save. mods.c sets it once a mod is loaded and hands it to the Forge layer's
 * g_mods_forge_chunk_data (forge_ext.c), under the bus lock; a handler may change the compound being saved. */
struct Nbt;
extern void (*g_mods_chunk_data_hook)(struct World *w, int cx, int cz, struct Nbt *root, int op);
extern void (*g_mods_forge_chunk_data)(struct World *w, int cx, int cz, struct Nbt *root, int op);
/* [fgmisc] FML's missing mappings before a world opens (world.h WorldMissing, game.c): the Forge layer's
 * RegistryEvent.MissingMappings (forge_ext.c sets it), reached through world.c's g_mods_missing_hook */
struct WorldMissing;
extern void (*g_mods_forge_missing)(struct WorldMissing *m);
/* [fgmisc] FML's handshake: the Lua mods' ids and versions go into FML's ModList through net.h's g_fml_hooks, which
 * mods.c sets once a mod is loaded; this is the Forge layer's part of it (forge_ext.c sets it: its mods,
 * FMLNetworkHandler.checkModList, NetworkRegistry.isVanillaAccepted) */
struct FmlHooks;
extern const struct FmlHooks *g_mods_forge_fml;
/* the channels mods have opened (Forge's NetworkRegistry, sc.net.channel), for FML's REGISTER (mods_net.c) */
int mods_channel_names(const char **out, int max);
/* world.c's notifyNeighborsOfStateChange: Forge's NeighborNotifyEvent (0: cancelled); NULL without mods */
extern int (*g_mods_neighbor_notify_hook)(struct World *w, int x, int y, int z, int sides, int force_redstone);
/* sound.c's SoundManager.playSound: Forge's PlaySoundEvent (0: silence, *replacement another sound); NULL without mods */
extern int (*g_sound_play_hook)(const char *event, int category, float volume, float pitch, double x, double y, double z,
                                char **replacement);
/* loot.c's built-in table loads: Forge's LootTableLoadEvent; NULL without mods */
extern int (*g_loot_table_hook)(const char *name, const char *json, char **replacement);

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
    /* ITickable.update of the one tile at x,y,z, when it is on its world's tickable list: a provider that has it is
     * ticked tile by tile on the server, in vanilla's tickable order with vanilla's tiles (tile_tick.c), and tick is
     * then only the client's */
    void (*tick_one)(void *ctx, struct World *w, int x, int y, int z);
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
/* [luaent] commands.c: IInventory.getSizeInventory of a mod tile entity (/replaceitem block); 0 when it has none */
extern int (*g_mods_tile_inv_size_hook)(struct World *w, int x, int y, int z);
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
 * index (models_find_sprite). See mods_models.c. A quad's vertex colours, where a front end has them (the _c calls
 * below), come apart from the floats: 4 ARGB values per quad, 0xFFFFFFFF (white, opaque) for none. */
#define MODS_QUAD_FLOATS 25
struct World;
typedef struct ModModelHooks {
    void (*sprites)(void *ctx);   /* name the sprites (mods_models_sprite), before the stitch */
    void (*atlas)(void *ctx);     /* the atlas is built: read the sprites' places (models_find_sprite / models_sprite) */
    void (*bake)(void *ctx);      /* give the models (mods_models_block_*, mods_models_item) */
    void (*resolve)(void *ctx, struct World *w, int x, int y, int z);   /* a dynamic block's model here, now */
    /* the same for n positions (xyz: x, y, z each) in one call into the front end; NULL: resolve one by one */
    void (*resolve_many)(void *ctx, struct World *w, const int *xyz, int n);
    /* [luasys4] ItemOverrideList.handleItemState: the model of this stack (drawn with
     * RenderItem.getItemModelWithOverrides), NULL for the item's own; the front ends are asked in turn */
    const struct BakedModel *(*item_stack)(void *ctx, const struct ItemStack *st);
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
void mods_models_block_by_index(int block_id);   /* [luaent] its models are by the engine's state index, not meta */
void mods_models_block_positional(int block_id); /* [luasys] its tints are resolved per position (mods_models.c) */
void mods_models_position(int x, int y, int z, const float *quads, int quad_count, int ao, int particle);
void mods_models_positions_clear(void);
struct BakedModel *mods_models_new(const float *quads, int quad_count, int ao, int gui3d, int particle);   /* [luasys4] */
void mods_models_release(struct BakedModel *m);
void mods_models_item(int item_id, int damage, const float *quads, int quad_count, int gui3d, int particle,
                      const float *display /* [8][9] */, const uint8_t *has_display /* [8] */);
void mods_models_touch(struct World *w, int x, int y, int z);
/* [luasys] mods_models_block_state / _position with the quads' vertex colours (colors: 4 ARGB per quad) */
void mods_models_block_state_c(int block_id, int index, const float *quads, int quad_count, int ao, int particle,
                               const uint32_t *colors);
void mods_models_position_c(int x, int y, int z, const float *quads, int quad_count, int ao, int particle,
                            const uint32_t *colors);
/* [luasys] section (cx, sy, cz) of the client's world is about to be built (render_chunks.c job_new, through
 * g_chunks_section_build_hook): the colour handlers that read the world are asked for its blocks */
void mods_models_section_rebuilt(struct World *w, int cx, int sy, int cz);
/* a mod block state's or item's colour for a quad's tint index (Forge's IBlockColor / IItemColor, asked at bake time
 * without a world); -1 or absent: untinted. tint 0..3. */
void mods_models_block_tint(int block_id, int meta, int tint, int color);
void mods_models_item_tint(int item_id, int damage, int tint, int color);
/* a front end's colour handler on a block (kind 0) or item (1), vanilla's included: it replaces the one there before */
enum { MODS_COLOR_LUA = 1, MODS_COLOR_FORGE = 2 };
void mods_models_color_handler(int kind, int id, int owner);
void mods_models_color_handlers_drop(int owner);
void mods_models_position_tints(int x, int y, int z, const int32_t *tints);
/* n positions (xyz) whose model is the block state's own and only the colours follow the position: their tints
 * (4 per position), and no model of their own any more */
void mods_models_position_tints_only(int n, const int *xyz, const int32_t *tints);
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
extern const struct BakedModel *(*g_models_mod_item_stack)(const struct ItemStack *st);   /* model.c [luasys4] */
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
    MOD_OP_MATRIX_MODE /* i: GL_MODELVIEW, GL_PROJECTION or GL_TEXTURE (an enchantment glint's scrolling) */,
    MOD_OP_LOAD_IDENTITY /* of the current matrix */,
    MOD_OP_SKULL /* i2: skull type, EnumFacing index; f5: x, y, z, rotation, animation - TileEntitySkullRenderer.renderSkull */,
    MOD_OP_FOG /* i: GL fog mode (0 = leave it); f3: start, end, density (negative = leave it) - GlStateManager.setFog* */,
    MOD_OP_CULL_FACE /* i: GL_FRONT, GL_BACK or GL_FRONT_AND_BACK - GlStateManager.cullFace */,
    MOD_OP_TEX_ENV /* i3: target, pname, param - glTexEnvi (an outline's GL_COMBINE / GL_CONSTANT) */,
    MOD_OP_TEX_ENV_COLOR /* i2: target, pname; f4 - glTexEnvfv (GL_TEXTURE_ENV_COLOR) */,
    MOD_OP_FOGI /* i2: pname, param - glFogi */, MOD_OP_PUSH_ATTRIB /* i: mask */, MOD_OP_POP_ATTRIB,
    MOD_OP_LOAD_MATRIX /* f16: column-major, the whole current matrix (a billboard from glGetFloat's modelview) */,
    MOD_OP_CLEAR /* i: glClear's mask */, MOD_OP_BLEND_COLOR /* f4 - glBlendColor */, MOD_OP_BLEND_EQUATION /* i */,
    MOD_OP_FOGF /* i: pname; f */, MOD_OP_FOGV /* i: pname; f4 - glFogfv (GL_FOG_COLOR) */,
    MOD_OP_STD_LIGHTING /* i: 0 RenderHelper.disableStandardItemLighting, 1 enableStandardItemLighting, 2 the GUI's */,
    MOD_OP_NORMAL /* f3 - GlStateManager.glNormal3f, the normal of what is drawn without one of its own */,
    MOD_OP_ACTIVE_TEXTURE /* i: GL_TEXTURE0 + n - the unit BIND, ENABLE/DISABLE(TEXTURE), TEX_ENV and the texture
                           * matrix work on from here (OpenGlHelper.setActiveTexture) */,
    MOD_OP_MULTI_TEX_COORD /* i: GL_TEXTURE0 + n; f2 - the unit's coordinates for vertices without their own: on the
                            * light map's unit (1) the block and sky light, 0..240 (setLightmapTextureCoords) */,
    MOD_OP_LIGHTMAP /* i: 1 EntityRenderer.enableLightmap, 0 disableLightmap - the engine's light map on unit 1 */,
    MOD_OP_BLEND_FUNC_SEPARATE /* i4: source, destination, source alpha, destination alpha - OpenGlHelper.glBlendFunc */,
    MOD_OP_CALL_GL_LIST /* i: a GL display list - what a mod's own GL calls compiled into the display list it was
                         * recording (GL keeping what it compiles and running what it does not), called in its place */
};
enum { MOD_CAP_BLEND = 1, MOD_CAP_TEXTURE, MOD_CAP_DEPTH, MOD_CAP_CULL, MOD_CAP_LIGHTING, MOD_CAP_ALPHA, MOD_CAP_FOG,
       MOD_CAP_RESCALE_NORMAL, MOD_CAP_POLYGON_OFFSET, MOD_CAP_COLOR_MATERIAL, MOD_CAP_NORMALIZE };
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
/* room for n more ops / floats at the end of the list, counted as written: the caller fills them (a front end
 * copying a whole recording in at once) */
int *mods_draw_ops_append(ModDrawList *l, int n);
float *mods_draw_floats_append(ModDrawList *l, int n);
int  mods_draw_string(ModDrawList *l, const char *s);
int  mods_draw_vertex_floats(int fmt);
/* r4: a GUI recording's replay of the texture units past 0, the light map and vertices' light coordinates, over the
 * world replay's handling of them (mods_draw.c); mode is a GL primitive, unit 0.. the texture unit */
void mods_draw_gui_begin(void);
void mods_draw_gui_end(void);
void mods_draw_gui_color(float r, float g, float b, float a);
void mods_draw_gui_unit(int unit);
int  mods_draw_gui_unit_now(void);
void mods_draw_gui_lightmap(int on);
void mods_draw_gui_multi_tex_coord(int unit, float s, float t);
void mods_draw_gui_vertices(unsigned mode, int fmt, const float *p, int n);
void mods_draw_replay(const ModDrawList *l);
/* A recording replayed in pieces (the Forge layer: a mod's own GL calls between its recorded drawing, which goes to
 * GL first - forge_ext.c, slopcraft.forge.client.GLBridge). A session is opened before the mod's code runs; each
 * piece is replayed as it comes, the pieces sharing the matrix stack, the bound texture and the saved state of one
 * replay; closing replays what is left and ends it. Sessions nest (an item's renderer inside a world pass). */
void mods_draw_session_open(void);
void mods_draw_session_chunk(const ModDrawList *l);
void mods_draw_session_close(const ModDrawList *rest);
/* A recording's texture name ("minecraft:textures/entity/pig.png", a mod's "ic2:textures/...", "*blocks" for the block
 * atlas, a mod's own texture "minecraft:dynamic/...") as the GL texture it stands for - a mod's own made, empty, when
 * the engine has none of it yet (it fills it with its own GL: a framebuffer's colour texture); mods_texture_bind binds
 * it on the active unit. "*main" is the frame's pixels (Minecraft.getFramebuffer's texture), copied as it is bound. */
unsigned mods_texture_gl(const char *name);
void   mods_texture_bind(const char *name);
/* the framebuffer the frame is drawn into, as the engine has it bound when a pass begins (0: the window's) */
unsigned mods_frame_framebuffer(void);
/* a front end whose own GL calls a recording may carry (MOD_OP_CALL_GL_LIST): called before such a list runs, to save
 * the engine's state its calls may change (the Forge layer's forge_gl_settle puts it back) */
extern void (*g_mods_draw_raw_hook)(void);
/* RenderHelper's lights for a replay of another kind (the Forge layer's GUI drawing): 0 off, 1 the standard item
 * lighting at the current modelview, 2 the GUI's */
void mods_draw_std_lighting(int kind);
typedef struct ModDrawHooks {
    /* record the pass into out; width and height are the scaled GUI size for the HUD pass */
    void (*pass)(void *ctx, int pass, float partial, int width, int height, ModDrawList *out);
    /* optional: once a frame, before any pass is drawn, with the passes (1 << MOD_PASS_*) the frame will draw - a
     * front end may record them all here and hand the recordings out at each pass (the Lua mods: mod_lua_ext.c) */
    void (*frame)(void *ctx, int passes, float partial, int width, int height);
    void *ctx;
} ModDrawHooks;
void mods_draw_hooks(const ModDrawHooks *h);
int  mods_draw_active(void);
void mods_draw_pass(int pass, float partial, int width, int height);   /* game.c: each front end's list, replayed */
void mods_draw_frame(int passes, float partial, int width, int height);   /* game.c: once a frame, after the ticks */
extern void (*g_mods_draw_pass_hook)(int pass, float partial, int width, int height);
extern void (*g_mods_draw_frame_hook)(int passes, float partial, int width, int height);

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
/* [luaevents] WorldProvider.getMoonPhase of a dimension whose provider decides it: 0..7, -1 = vanilla's */
void  mods_dimension_set_moon(int dim, int phase);
/* [luaevents] a world's numbers for the Lua mods' dimensions that asked for none: read as the world opens (before any
 * of its dimensions is), each such dimension taking the number the world gave it when that is free; written into
 * level.dat with Forge's DimensionData (UsedIDs) */
struct Nbt;
void  mods_dimensions_world_open(const struct Nbt *root);
/* the dimension a name names ("mod:name"), or the number of one; MOD_DIM_NONE when none */
#define MOD_DIM_NONE (-0x7FFFFFFF)
int   mods_dimension_id_of(const char *full);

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
    int render_layer;             /* the Java block's BlockRenderLayer + 1; 0: not given */
    int leaves_layer;             /* its layer follows the graphics setting, as BlockLeaves' does */
    int fluid_light;              /* [luasys] a BlockFluidBase: 1, | 2 when its densityDir is 1 (BF_FLUID_LIGHT*) */
    void *foreign;                /* its Java properties and their values per metadata (mods.c ForeignProps) */
    /* [luaent] beyond the 16 metadata values and the full cube (mods_blocks.c): */
    struct ModBlockShapes *shapes;   /* per state: its boxes, opacity and faces; NULL: the full cube / opaque rules */
    uint8_t *state_meta;             /* per state index: getMetaFromState; NULL: the state index is the meta (<= 16) */
    int16_t meta_state[16];          /* with state_meta, per metadata value: getStateFromMeta's state index (-1: none) */
} ModBlockDef;
enum { MSF_VALID = 1, MSF_NO_COLLISION = 2, MSF_COLLIDE = 4, MSF_COLLIDE_LIQUID = 8 };
enum { MOD_FLUID_NONE, MOD_FLUID_LIQUID, MOD_FLUID_FORGE };
/* a Forge block's properties (props "name=v|v;..." and, per metadata value, "i,i" into them ';' between, '-' for a
 * metadata value that is no state), per-metadata MSF_* flags, fluid kind | (render layer + 1) << 4 */
void mods_block_extra(int want_id, const char *props, const char *values, const int *flags, int fluid);
/* a Forge fluid, as an entity asks of it: op 0 IFluidBlock.getFilledPercentage (out[0]), 1 modifyAcceleration of a
 * zero motion (out[0..2]), 2 the view from inside it (BlockFluidBase.getFogColor / getStateAtViewpoint: out[0] the
 * fluid's colour 0xRRGGBB, out[1] densityDir); 0 when there is no answer. NULL without the Forge layer. */
extern int (*g_forge_fluid_hook)(int op, const struct Block *b, struct World *w, int x, int y, int z, double *out);
/* a Forge-layer fluid block as the Lua API's FluidBlockWrapper asks it (slopcraft.forge.Blocks.fluidBlock, its
 * IFluidBlock): op 0 getFluid's name into out, 1 canDrain ("1" / "0"), 2 drain(doit) ("name\tamount", then "\t" and
 * the FluidStack's tag as NBTTagCompound.toString when it has one; "" for none), 3 place(new FluidStack(fluid,
 * amount, tag), doit) (the amount placed), 4 a BlockFluidBase's own density and temperature ("d\tt", "" for another
 * kind; w may be NULL); 0 when the block is no Java mod's IFluidBlock. And FluidRegistry.getRegisteredFluids of the
 * layer: a line per fluid, "name\tdensity\ttemperature\tviscosity\tluminosity\tgaseous\tblock id\tstill\tbucket\t
 * lighter than air\tdoesVaporize", malloc'd. Both NULL without the Forge layer; the server's thread. */
extern int (*g_forge_fluid_block_hook)(int op, const struct Block *b, struct World *w, int x, int y, int z, const char *fluid,
                                       int amount, const struct Nbt *tag, int doit, char *out, int out_n);
extern char *(*g_forge_fluids_hook)(void);
/* [luasys] the other way: the Lua mods' FluidRegistry for the Forge layer's (forge_ext.c n_lua_registry, "F" lines):
 * one fluid a line, tab separated - name, mod, still, flowing, overlay, density, temperature, viscosity, luminosity,
 * gaseous, colour (ARGB), its block's registry name, whether it has a bucket, its unlocalized name; then a line
 * "U" when a Lua mod enabled the universal bucket. Malloc'd, or NULL without Lua fluids (mod_lua_fluid.c) */
extern char *(*g_lua_fluids_hook)(void);
/* ForgeChunkManager.saveWorld of the Forge layer wrote w's forcedchunks.dat from its own tickets alone: the Lua mods'
 * last tickets go back into it (src/mod_lua_sys.c). NULL without Lua mods' tickets. Any thread. */
extern void (*g_mods_forced_merge_hook)(struct World *w);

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
    MOD_BCB_GROWABLE  = 1u << 13,  /* an IGrowable: bone meal (canGrow / canUseBonemeal / grow) */
    MOD_BCB_ACTUAL    = 1u << 14,  /* [luaent] getActualState (the unstored properties, from the world) */
    MOD_BCB_COMPARATOR = 1u << 15  /* [luaent] hasComparatorInputOverride / getComparatorInputOverride */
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
    /* [luaent] Block.getActualState: s with its unstored properties as the world makes them (0: s unchanged). Asked
     * on the thread that owns w; the client world's answers are kept per position for the chunk mesher (mods_blocks.c) */
    uint32_t (*actual)(void *ctx, const ModBlockDef *d, struct World *w, int x, int y, int z, uint32_t s);
    /* [luaent] getComparatorInputOverride (0..15) */
    int  (*comparator)(void *ctx, const ModBlockDef *d, struct World *w, int x, int y, int z, uint32_t s);
    void *ctx;
} ModBlockHooks;

/* ---- [luaent] a mod block's shape, and its states beyond its metadata (mods_blocks.c) -----------------------------
 * What vanilla's Block asks of a state, answered per state index (the block's own numbering: its properties sorted by
 * name, the last varying fastest, the unstored ones included), worked out once when the block is registered:
 * getBoundingBox (the outline and the default of the rest), addCollisionBoxToList's boxes (any number, none for a
 * block nothing collides with), getSelectedBoundingBox, isFullCube, isOpaqueCube, getLightOpacity and
 * getBlockFaceShape per side. A block's state is its getActualState first wherever vanilla's code asks that (a fence's
 * boxes follow its connections), so whatever a shape depends on in the world is a property of the state. Boxes are
 * block-local, in blocks. */
enum { MSH_FULL_CUBE = 1, MSH_OPAQUE = 2, MSH_PASSABLE = 4, MSH_NO_CBOX = 8, MSH_PASS_DEFAULT = 16 /* the material's */ };
typedef struct ModBlockShapes {
    int states;
    double (*bbox)[6];            /* per state: getBoundingBox */
    double (*sel)[6];             /* per state: getSelectedBoundingBox */
    double (*cbox)[6];            /* per state: getCollisionBoundingBox (MSH_NO_CBOX: NULL_AABB) */
    int *col_first;               /* per state + 1: the state's boxes are col[col_first[s] .. col_first[s + 1]) */
    double (*col)[6];             /* addCollisionBoxToList's boxes */
    uint8_t *flags;               /* per state: MSH_* (MSH_PASSABLE: isPassable) */
    uint8_t *opacity;             /* per state: getLightOpacity, 0..255 */
    uint8_t (*faces)[6];          /* per state and Facing: BlockFaceShape (block.h FaceShape) */
} ModBlockShapes;
ModBlockShapes *mods_shapes_new(int states, int boxes);
void mods_shapes_free(ModBlockShapes *s);
/* the engine's class functions for every mod block (mods.c's class calls this once): shapes, the metadata mapping,
 * actual states, comparators; what a block without them has is left as mods.c set it */
struct BlockClass;
struct Block;
void mods_blocks_class(struct BlockClass *c);
void mods_blocks_settle(struct Block *b);   /* mods.c, as a block is registered: fullBlock, lightOpacity */
/* the front end's hooks of a mod block that has the MOD_BCB_* bit, NULL otherwise (mods.c) */
const ModBlockHooks *mods_block_hooks_for(const struct Block *b, uint32_t bit);
/* the client world's actual states (MOD_BCB_ACTUAL), kept per position for the mesher: a block or its neighbour
 * changed / a chunk arrived (mods_models.c calls these from its own world hooks) */
void mods_blocks_touch(struct World *w, int x, int y, int z);
void mods_blocks_chunk(struct World *w, struct Chunk *c);
void mods_blocks_clear(void);
/* a state space: the properties of a spec ("name=v|v;...") sorted by name as block.c sorts them, with their values
 * and strides, so a front end can number the states before the block exists. Returns the state count; 0 when it is
 * not one block.c could hold (more than 10 properties, 16 values each, or 65535 states). */
typedef struct ModStateSpace { int n; char name[10][32]; int count[10]; char value[10][16][32]; int stride[10]; } ModStateSpace;
int  mods_state_space(const char *props, ModStateSpace *out);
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
    /* a Lua item of one of Forge's kinds (sc.items.register's durability / tool / armor / food): item.h ItemModKind,
     * with the names it gives resolved once every item exists (repair: getIsRepairable's material; armor_texture:
     * the ArmorMaterial's "mod:name") */
    int has_kind;
    int kind;                     /* item.h ITEMK_* */
    int uses;                     /* setMaxDamage */
    int harvest_level, enchantability, armor_slot, armor_points, equip_sound, hunger, always_edible, eat_ticks;
    float efficiency, attack_damage, attack_speed, toughness, saturation;
    char repair[160];
    char armor_texture[128];
    /* r4: Item.getEntityLifespan(stack, world) - the ticks an EntityItem of it lives (EntityItem.lifespan): a fixed
     * number (0: vanilla's 6000), or the mod's own function (lifespan_fn) */
    int lifespan, lifespan_fn;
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
 * RENDERING. A mod mob borrows a vanilla mob's renderer, named by `model`, which `texture` re-skins; or a front end
 * draws it with a model of its own (a Forge mob's Render, a Lua mob's ModelBase built in code: mod_lua_mob.c, through
 * g_mods_entity_render_hook). An unknown model name is an error at load rather than an invisible mob at run time.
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
    int lua_behaviour;                            /* a Lua type with on_tick / on_interact / on_hurt of its own (the
                                                   * subclass's onLivingUpdate, processInteract, attackEntityFrom) */
    char loot_table[96];                          /* getLootTable: "" = none (a Lua mob's drops are its handlers') */
    int lua_flags;                                /* [luaevents] which of collidable / pushable / solid a Lua type
                                                   * gave (1, 2, 4): those are its canBeCollidedWith, canBePushed and
                                                   * getCollisionBoundingBox over its base's */
    /* a type of a front end's own making with no vanilla base (a Lua body, mod_lua_body.c): its virtual table, the
     * size of its per-entity data and its type flags; NULL for every other kind. own_track is its
     * addTrackingPlayer / removeTrackingPlayer, on the server. */
    const struct EntityVT *own_vt;
    size_t own_data_size;
    int own_flags;
    void (*own_track)(struct Entity *e, struct Entity *player, int added);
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

/* ---- natural spawning in a mod's world ----------------------------------------------------------------------
 * What may spawn where is the mod's wherever a mod decides it: in a dimension a mod's own chunk generator makes
 * (its IChunkGenerator.getPossibleCreatures answers for its structures and its biomes - Twilight Forest's give a
 * major feature its own monsters and a TF biome its underground list below y 31) and at a biome a mod registered
 * (Biome.getSpawnableList). spawner.c's WorldEntitySpawner asks there instead of its own vanilla tables:
 *   what 0: WorldServer.getPossibleCreatures as Forge has it (ChunkProviderServer.getPossibleCreatures, then
 *           WorldEvent.PotentialSpawns), for findChunksForSpawning
 *   what 1: the biome's own list (Biome.getSpawnableList) and *chance its getSpawningChance, for
 *           performWorldGenSpawning
 * Each entry is the entity's registry name (interned: valid for the run), its weight and pack size, and its
 * EntitySpawnPlacementRegistry type (1 in water, 0 on the ground). Returns how many were written (up to max), or
 * -1 when it was not answered and the engine's own list stands. spawner.c defines it; NULL without the Forge
 * layer. */
typedef struct ModSpawnEntry { const char *name; int weight, min, max, placement; } ModSpawnEntry;
/* [luaevents] a PotentialSpawns event's list (ModEvent.data): e[0..n) as the listeners leave it, orig[i] the index the
 * entry had in the list as it came (-1: a listener's own), max the room */
typedef struct ModSpawnList { ModSpawnEntry *e; int *orig; int n, max; } ModSpawnList;
extern int (*g_mods_possible_creatures_hook)(struct World *w, int what, int cat, int x, int y, int z, ModSpawnEntry *out,
                                             int max, float *chance);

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
    int auto_id;                  /* [luaevents] a Lua dimension that asked for no id: the one it was given is the
                                   * world's (level.dat Forge.DimensionData), and moves aside for a fixed one */
    int moon_fixed, moon_phase;   /* [luaevents] WorldProvider.getMoonPhase is moon_phase while moon_fixed */
} ModDimensionDef;

/* ---- screens -------------------------------------------------------------------------------------------------
 * Forge's IGuiHandler: a mod calls player.openGui(mod, id, world, x, y, z) and FML asks the handler for a
 * Container (server) and a GuiContainer (client). A mod screen here is a chest-shaped container of `rows` x 9
 * slots over storage the mod owns, drawn with vanilla's generic_54 background - which is what the large majority
 * of Forge mod screens are. on_click fires after a slot changes, so a mod can implement a machine.
 *
 * Opened on the client side, the storage is per screen definition: one shared inventory, like an ender chest. The
 * Lua API's server side opens a screen as a server window (server_window.c sv_window_open_mod) over a tile entity's
 * own inventory or the screen's saved storage, for any player (mod_lua_ent.c).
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
/* [luaevents] a Lua type's collidable / pushable / solid, each -1 when not given (its base's then) */
void mods_entity_set_lua_flags(const char *mod, const char *name, int collidable, int pushable, int solid);
/* [luaevents] the Forge layer's halves of the hooks mods.c owns for both front ends: entity.h's updateFallState,
 * server_track.c's add/removeTrackingPlayer */
extern int  (*g_mods_forge_entity_fall)(struct Entity *e, double dy, int on_ground, float *fall);
extern void (*g_mods_forge_track_changed)(struct Entity *e, struct Entity *player, int added);
/* mod_lua.c: a Lua type's on_fall (updateFallState: 1 with *fall the fall distance) and on_tracking */
int  modlua_entity_fall(const char *mod_id, const char *name, struct Entity *e, double dy, int on_ground, float *fall);
void modlua_entity_tracking(const char *mod_id, const char *name, struct Entity *e, struct Entity *player, int added);
/* slopcraft.forge.Sim's flags for a type (SIM_F_*, the part count above bit 16), and the hook forge_sim.inc puts its
 * trampolines in a sim type with */
enum { SIM_F_SIM = 1, SIM_F_LIVING = 2, SIM_F_MONSTER = 4, SIM_F_ANIMAL = 8, SIM_F_FLYING = 16, SIM_F_BOSS = 32,
       SIM_F_WATER = 64, SIM_F_FIRE = 128, SIM_F_MULTIPART = 256, SIM_F_AGEABLE = 512 };
void mods_entity_set_sim(const char *mod, const char *name, int flags);
extern void (*g_forge_sim_type_hook)(const struct EntityType *t, const ModEntityDef *d);
/* [luaent] a Lua mob as it is made (mods.c mod_entity_created, after its attributes): its initEntityAI
 * (mod_lua_mob.c); and render_mobs.c's question, as it registers the mod mobs' renderers, whether a front end draws
 * the type with a model of its own (1: it registered the renderer). NULL without the Lua API. */
extern void (*g_mods_lua_entity_created_hook)(const ModEntityDef *d, struct Entity *e);
extern int (*g_mods_entity_render_hook)(const ModEntityDef *d);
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
/* a Forge entity's onLivingUpdate, processInitialInteract and attackEntityFrom (forge_bridge.c): mods.c owns
 * entity.h's g_mods_entity_tick/interact/attack_from hooks and gives a Forge type to these, a Lua one to Lua */
extern void (*g_forge_entity_tick_hook)(struct Entity *e);
extern int (*g_forge_entity_interact_hook)(struct Entity *e, struct Entity *player, int hand);
extern int (*g_forge_entity_attack_from_hook)(struct Entity *e, const struct DamageSource *s, float amount, int *result);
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
/* whether --no-mods was given: the Forge layer then stays off as well (game.c) */
int mods_disabled(void);

/* item.c asks these for the two things it cannot do itself for a mod item */
int  mods_item_use_on_block(const struct Item *it, struct Entity *player, struct World *w,
                            int x, int y, int z, int hand, int face, float hx, float hy, float hz);
int  mods_item_right_click(const struct Item *it, struct World *w, struct Entity *player, int hand);
/* r4: Item.getEntityLifespan for a Lua item (sc.items.register's entity_lifespan): 1 and *out when it has one */
int  mods_item_entity_lifespan(const struct ItemStack *s, struct World *w, int *out);
/* model.c asks this for an item no vanilla table names: "examplemod/copper_ingot", or NULL */
const char *mods_item_model_name(int item_id, int damage);

/* ---- the Lua runtime (mod_lua.c) ----------------------------------------------------------------------------
 * Split out so that everything above builds, and is testable, in a build with no LuaJIT: then these are the stubs
 * at the bottom of mod_lua.c and mods_init finds no runtime to load anything with.
 */
int  modlua_available(void);
int  modlua_open(void);                                   /* creates the state; 0 on failure */
long modlua_memory_kb(void);                              /* the state's heap (collectgarbage "count"); 0 without one */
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
extern int g_mods_use_hand;   /* [luaent] mods.c: the hand of the use modlua_item_use is called for (0 main, 1 off) */
/* [luaent] the Lua mods as FML's handshake presents mods: id and version of each loaded one (mods.c); whether the
 * other side's version of one is acceptable (FML's NetworkModHolder: mod.json's acceptable_remote_versions, "" the
 * same version, "*" anything or nothing, else a Maven range; client_side_only / server_side_only); and the whole
 * check, NULL or the rejection text. For the Forge layer's FML handshake to call. */
typedef struct ModHandshakeEntry { char id[64]; char version[32]; } ModHandshakeEntry;
int mods_handshake_entries(ModHandshakeEntry *out, int max);
int mods_handshake_accepts(const char *id, const char *remote_version, int remote_is_server);
const char *mods_handshake_check(const ModHandshakeEntry *remote, int n, int remote_is_server, char *why, size_t cap);
int  modlua_item_use(const char *mod_id, const char *item_name, const char *which,
                     struct Entity *player, struct World *w, int x, int y, int z);
/* r4: an item's entity_lifespan function (Item.getEntityLifespan): 1 and *out when it answered with a number */
int  modlua_item_lifespan(const char *mod_id, const char *item_name, const struct ItemStack *s, struct World *w, int *out);
/* a mod screen's on_click, after a slot changed */
void modlua_gui_click(const char *mod_id, const char *gui_name);
/* a Lua mob type's own behaviour (sc.entities.register's on_tick, on_interact, on_hurt), on the server: interact
 * returns 1 when the mod took the click; hurt returns 1 with *result when it decided the hit itself */
void modlua_entity_tick(const char *mod_id, const char *name, struct Entity *e);
int  modlua_entity_interact(const char *mod_id, const char *name, struct Entity *e, struct Entity *player, int hand);
int  modlua_entity_hurt(const char *mod_id, const char *name, struct Entity *e, const struct DamageSource *s,
                        float amount, int *result);
/* coremods (mod.json "coremod"): their files run first, with sc.core open; then every mod's source passes through
 * the transformers they registered (NULL: unchanged; else a new buffer of *out_len bytes the caller frees) */
void modlua_core_phase(int on);
uint8_t *modlua_transform_source(const char *mod_id, const char *file, const uint8_t *src, size_t len, size_t *out_len);

#endif
