/* commands.h - the vanilla 1.12.2 command system for the integrated (single player) server: CommandHandler /
 * ServerCommandManager dispatch, CommandBase argument helpers, EntitySelector (@p @a @r @e @s with every 1.12
 * argument), JsonToNBT, CommandSenderWrapper (/execute, /function) and the command classes of
 * net.minecraft.command that make sense without a dedicated server. Implemented in commands.c.
 *
 * Every message goes through game_chat() with the vanilla translation keys; errors are red ("\xC2\xA7" "c"),
 * usage errors are wrapped in commands.generic.usage exactly like CommandHandler.tryExecute.
 *
 * Integration (game.c):
 *   startup (once, after i18n/blocks/items are ready)   : commands_init();
 *   game_run_command, after the net_active() branch     : commands_execute(g, line[0] == '/' ? line + 1 : line);
 *   run_tick, integrated server part (after world_tick) : commands_tick(g);      (gamerule gameLoopFunction)
 *   gui_chat.c tab completion (optional replacement)     : n = commands_tab_complete(g, text_up_to_cursor, out, max);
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
int  commands_last_success(void);
/* CommandResultStats.Type values set by the last top level command: 0 SuccessCount, 1 AffectedBlocks,
 * 2 AffectedEntities, 3 AffectedItems, 4 QueryResult. */
int  commands_last_stat(int type);

/* Runs a line as another sender (CommandSenderWrapper: entity may be NULL, position x/y/z, permission level 2,
 * feedback 0 = no chat output at all). For command blocks, sign click events and tests. Returns the success count. */
int  commands_execute_as(Game *g, Entity *sender, double x, double y, double z, const char *line, int feedback);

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

/* FunctionManager.update: runs the function named by the gameLoopFunction gamerule once per integrated server tick. */
void commands_tick(Game *g);

/* EntitySelector.matchEntities(sender = the local player, or `sender` when non-NULL) for class Entity.
 * Returns the number of matches written (<= max), 0 for a non-selector, -1 when the selector has an invalid
 * argument (commands.generic.selector_argument). No chat output except commands.generic.entity.invalidType. */
int  commands_match_entities(Game *g, Entity *sender, const char *selector, Entity **out, int max);

/* JsonToNBT.getTagFromJson: strict SNBT compound parser with the vanilla NBTException messages
 * ("Expected '}' but got '<EOF>' at: {a:1<--[HERE]"). NULL on error (message in err when err != NULL). */
Nbt *commands_parse_snbt(const char *text, char *err, int errlen);
/* NBTTagCompound.toString (1.12 SNBT, insertion order instead of HashMap order). Returns out. */
char *commands_nbt_to_string(const Nbt *t, char *out, int len);

#endif
