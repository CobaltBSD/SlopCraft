/* commands.h - the vanilla 1.12.2 command system for the integrated (single player) server: CommandHandler /
 * ServerCommandManager dispatch, CommandBase argument helpers, EntitySelector (@p @a @r @e @s with every 1.12
 * argument), JsonToNBT, CommandSenderWrapper (/execute, /function) and the command classes of
 * net.minecraft.command that make sense without a dedicated server. Implemented in commands.c.
 *
 * Every message goes through game_chat() with the vanilla translation keys; errors are red ("\xC2\xA7" "c"),
 * usage errors are wrapped in commands.generic.usage exactly like CommandHandler.tryExecute.
 *
 * Integration: commands_init() once at startup (game.c, server_main.c, server_commands.c). Every player's command,
 * the host's included, reaches the server as a chat packet: commands_execute_remote (server_play.c, and
 * server_players.c for --exec and the scripts' "cmd", run as the owner at level 4). The console's, RCON's and the
 * mods' run through commands_execute_console_in / _rcon / _in; the gameLoopFunction runs from the server's tick
 * (commands_tick_server, server_net.c); tab completion is commands_tab_complete_remote (server_play.c), or
 * commands_tab_complete_at in gui_chat.c where there is no connection at all. commands_execute and commands_tick are
 * the tests' way in.
 */
#ifndef SC_COMMANDS_H
#define SC_COMMANDS_H

#include "game.h"

/* Registers the command table (idempotent). */
void commands_init(void);

/* Runs one command line typed by the local player (leading '/' optional, like CommandHandler.executeCommand).
 * Returns 1 when the line was handled (always, while a world and player exist; 0 otherwise). The vanilla
 * success count (number of successful invocations after selector expansion) is commands_last_success(). */
int  commands_execute(Game *g, const char *line);
/* Runs one line as MinecraftServer itself: the dedicated server's console sender. getName() is "Server",
 * getEntityWorld() is world 0, getPosition() is the origin and canUseCommand() is always true (op level 4);
 * every message the command produces goes to the server log rather than to a chat window. Returns the success
 * count. The console reads its lines in server_main.c and the extra commands live in server_commands.c. */
int  commands_execute_console(Game *g, const char *line);
/* the same, on a world the caller names (the server's own, rather than whatever the client is looking at) */
int  commands_execute_console_in(Game *g, World *w, const char *line);
int  commands_execute_rcon(Game *g, World *w, const char *line, char **out);   /* RConConsoleSource; *out malloc'd */
/* Runs one line as a player connected over the network: its own position, world and permission level, with the
 * replies sent back to it as SPacketChat. server_play.c calls it for a chat line starting with '/'. */
struct ServerPlayer;
int  commands_execute_remote(Game *g, struct ServerPlayer *sp, const char *line);
/* MinecraftServer.getTabCompletions for a player connected over the network (CPacketTabComplete) */
int  commands_tab_complete_remote(Game *g, struct ServerPlayer *sp, const char *line, int has_target_block,
                                  const int *target, char out[][64], int max);
int  commands_last_success(void);
/* CommandResultStats.Type values set by the last top level command: 0 SuccessCount, 1 AffectedBlocks,
 * 2 AffectedEntities, 3 AffectedItems, 4 QueryResult. */
int  commands_last_stat(int type);

/* Runs a line as another sender (CommandSenderWrapper: entity may be NULL, position x/y/z, permission level 2,
 * feedback 0 = no chat output at all). For command blocks, sign click events and tests. Returns the success count. */
int  commands_execute_as(Game *g, Entity *sender, double x, double y, double z, const char *line, int feedback);
/* the same in world w, with permission perm (< 0: op level 4, the single player's owner) */
int  commands_execute_in(Game *g, World *w, Entity *sender, double x, double y, double z, const char *line, int perm, int feedback);

/* CommandBlockBaseLogic's command run for command blocks and command block minecarts: sender "@" at x/y/z with
 * `entity` as its entity (NULL for a block), permission 2; output captured into `out` as LastOutput JSON and echoed
 * to the player as "[@: ...]" while commandBlockOutput is on. Returns the success count. */
int  commands_run_logic(World *w, Entity *entity, double x, double y, double z, const char *command, char *out, int out_len);

/* MinecraftServer.getTabCompletions for the text before the cursor ("/gi" or "/give Pl"). Writes candidates for the
 * last (space separated) word into out and returns their count. Command names come back with the leading '/' when
 * the input had one, like the vanilla server. */
int  commands_tab_complete(Game *g, const char *line, char out[][64], int max);
/* The same with TabCompleter.hasTargetBlock and getTargetBlockPos (x, y, z or NULL) given explicitly: a command block
 * editor passes has_target_block = 1, so the text is a command even without '/' and names come back without one. */
int  commands_tab_complete_at(Game *g, const char *line, int has_target_block, const int *target, char out[][64], int max);

/* GameRules.addGameRule / setOrCreateGameRule of a mod (the Forge layer): the rule in the overworld's level.dat,
 * where /gamerule reads and sets it; type is GameRules.ValueType's ordinal (0 any, 1 boolean, 2 numerical,
 * 3 function). The hook is CommandGameRule.notifyGameRuleChange, which Forge makes a GameRuleChangeEvent. */
void commands_gamerule_define(World *w, const char *name, const char *value, int type);
extern void (*g_gamerule_changed_hook)(World *w, const char *name);

/* FunctionManager.update: runs the function named by the gameLoopFunction gamerule once per integrated server tick. */
void commands_tick(Game *g);
/* the gameLoopFunction of a world the integrated or dedicated server owns (server_net.c) */
void commands_tick_server(Game *g, World *w);

/* ---- extra commands (ServerCommandManager on a dedicated server: /stop, /op, /ban, /whitelist, ...) ----
 * They are implemented in server_commands.c, which cannot see commands.c's private CommandException machinery, so
 * they go through this small ABI instead: `x` is the opaque invocation, errors are thrown with cmdx_fail /
 * cmdx_usage (which unwind exactly as a CommandException does and never return), and output goes through
 * cmdx_notify (notifyCommandListener) or cmdx_say. A client build registers none of them, so single player's
 * command set is exactly the built-in table. */
typedef struct CmdExt {
    const char *name, *alias;
    const char *usage;                                  /* the WrongUsageException key */
    int level;                                          /* getRequiredPermissionLevel */
    void (*exec)(void *x, int argc, char **argv);
    void (*tab)(void *c, int argc, char **argv);        /* getTabCompletions; may be NULL */
} CmdExt;
void commands_register_ext(const CmdExt *list, int n);
/* who has a command of this name: "minecraft" for vanilla's (and the engine's own), a Lua mod's id for one of
 * sc.commands, NULL for none. The dispatcher tries vanilla's before a Lua mod's, and a Forge mod's (run by the Forge
 * layer from the command event) before both, so a name two of them share reaches only one: the mods are told. */
const char *commands_owner(const char *name);
/* every command's name and its aliases (NULL when none), in ServerCommandManager's registration order */
int commands_names(const char **names, const char **alias1, const char **alias2, int max);
extern const char *(*g_mods_command_owner_hook)(const char *name);
/* [luaevents] the Lua mods' commands in tab completion (commands.c tab_complete_as; mod_lua.c sets them) */
extern int (*g_mods_command_names_hook)(const char *sender, struct Entity *who, World *w, int perm, const char *prefix,
                                        char out[][64], int max);
extern int (*g_mods_command_complete_hook)(const char *name, const char *sender, struct Entity *who, World *w, int perm,
                                           int argc, char **argv, char out[][64], int max);
/* [luastruct] /locate asks it first (mod_lua_struct.c, a Lua mod's own structures): 1 found (*ox, *oz), 0 none, -2
 * the name is not one of them and the generator answers as before */
extern int (*g_cmd_locate_hook)(World *w, const char *name, int x, int z, int *ox, int *oz);

void cmdx_fail(void *x, const char *key, int n, ...);                  /* throw new CommandException(key, args) */
void cmdx_usage(void *x, const char *key);                             /* throw new WrongUsageException(key) */
void cmdx_notify(void *x, const char *key, int n, ...);                /* notifyCommandListener */
void cmdx_say(void *x, const char *style, const char *key, int n, ...);/* sender.sendMessage(translation) */
void cmdx_say_raw(void *x, const char *text);
const char *cmdx_sender_name(void *x);
void cmdx_complete(void *c, const char *const *v, int n);              /* getListOfStringsMatchingLastWord */

/* EntitySelector.matchEntities(sender = the local player, or `sender` when non-NULL) for class Entity.
 * Returns the number of matches written (<= max), 0 for a non-selector, -1 when the selector has an invalid
 * argument (commands.generic.selector_argument). No chat output except commands.generic.entity.invalidType. */
int  commands_match_entities(Game *g, Entity *sender, const char *selector, Entity **out, int max);

/* JsonToNBT.getTagFromJson: strict SNBT compound parser with the vanilla NBTException messages
 * ("Expected '}' but got '<EOF>' at: {a:1<--[HERE]"). NULL on error (message in err when err != NULL). */
Nbt *commands_parse_snbt(const char *text, char *err, int errlen);
/* Entity.writeToNBT of an entity (no "id"; a player's inventory, ender chest and the rest as EntityPlayer writes
 * them), and with selected CommandBase.entityToNBT's SelectedItem: /entitydata, /testfor, the Forge layer */
struct Entity;
Nbt *commands_entity_to_nbt(struct Entity *e, int selected);
/* NBTTagCompound.toString (1.12 SNBT, insertion order instead of HashMap order). Returns out. */
char *commands_nbt_to_string(const Nbt *t, char *out, int len);

/* the server's Profiler (/debug): MinecraftServer.tick calls tick_start first, then the sections nest */
void commands_profiler_tick_start(void);
void commands_profiler_start(const char *name);
void commands_profiler_end(void);
long long commands_profiler_ns(const char *path);   /* a section's nanoseconds so far ("root.levels.<world>.tick"), -1: none */

/* commands.c */
char *commands_book_page(Entity *player, const char *page);   /* one page through processComponent */

#endif
