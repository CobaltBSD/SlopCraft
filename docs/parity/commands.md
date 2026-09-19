# Command system parity

## Coverage
Every class in `tools/src-mcp/net/minecraft/command` and `net/minecraft/command/server` (enumerated with `ls` and checked
against `ServerCommandManager`'s registration list), plus the helpers the commands depend on: `JsonToNBT`,
`NBTTagCompound.toString` / `merge` / `equals`, `NBTUtil.areNBTEquals`, `FunctionManager` and the command part of
`MinecraftServer.getTabCompletions`. Everything lives in src/commands.c behind the API in src/commands.h. The integrated
server registers 50 commands; 48 are implemented, `/scoreboard` and `/publish` are missing, and the 15 commands
registered only on a dedicated server are out of scope. Permissions follow `EntityPlayerMP.canUseCommand`: in a world
without cheats (`allowCommands` 0) only `/help`, `/me`, `/seed`, `/tell` and `/trigger` run, and selectors match
nothing. Selector arguments are the 1.12 set (`x y z dx dy dz r rm l lm m c rx rxm ry rym name type team tag score_*`).
`nbt=`, `limit=` and `sort=` only exist from 1.13 on, so `c=` is the only count and ordering argument. game.c runs typed
commands through `commands_execute` and calls `commands_tick` every tick; `commands_init` registers the command block and
sign click-event hooks (`g_command_block_hook` in src/blocks_redstone.c, `g_sign_command_hook` in src/tileentity.c).

## Exact
- `net.minecraft.command.AdvancementCommand` — src/commands.c:1586 — grant/revoke with only/until/from/through/everything, criterion grant/revoke, test; every `commands.advancement.*` key and argument order (test).
- `net.minecraft.command.CommandBase` — src/commands.c:876 — parseInt/Long/Double with bounds and `%.2f` messages, parseCoordinate (`~` relative, +0.5 centring only for integer absolute x/z), parseBlockPos (y 0..256), getBlockByText/getItemByText through lowercased ResourceLocations, convertArgToBlockState(Predicate) with data values (a numeric data value is block.getStateFromMeta via block_state_from_meta, src/commands.c:1011, so unstored properties keep their defaults; the predicate compares getMetaFromState), `default` and `k=v` lists, joinNiceString, buildString, getPlayer/getEntity/getEntityList including UUID lookup and `commands.generic.entity.invalidUuid` (test).
- `net.minecraft.command.CommandClearInventory` — src/commands.c:1716 — item/data/maxCount/dataTag filters, `maxCount 0` tests without clearing, the cursor stack counts, AffectedItems (test).
- `net.minecraft.command.CommandClone` — src/commands.c:1756 — replace/masked/filtered and normal/force/move, overlap and 32768 limits, the barrier pre-pass, full/tile/other ordering, copied tile entity data and pending block ticks (test and screenshot).
- `net.minecraft.command.CommandCompare` — src/commands.c:1866 — `/testforblocks` all/masked, 524288 limit, tile entity data compared without x/y/z (test).
- `net.minecraft.command.CommandDefaultGameMode` — src/commands.c:1964 — sets level.dat's GameType, which is saved as set (game.c no longer copies the player's mode over it); the integrated server does not force the mode, so the player's own mode is unchanged (test).
- `net.minecraft.command.CommandDifficulty` — src/commands.c:1972 — names, one-letter forms and 0..3, hardcore forces Hard (test).
- `net.minecraft.command.CommandEffect` — src/commands.c:1988 — id or name, seconds (ticks for instant effects), amplifier 0..255, hideParticles, `clear`, removal with 0 seconds and every failure message (test).
- `net.minecraft.command.CommandEnchant` — src/commands.c:2027 — id or name, canApply, level bounds from the enchantment, cantCombine against existing `ench` entries including the same enchantment (test).
- `net.minecraft.command.CommandException` — src/commands.c:674 — CommandException / WrongUsageException / NumberInvalid / PlayerNotFound / EntityNotFound / SyntaxError are one longjmp carrying the key and arguments; other failures become `commands.generic.exception` (test).
- `net.minecraft.command.CommandExecuteAt` — src/commands.c:2135 — per-entity invocation through the username index, `detect` with state predicate, CommandSenderWrapper position/entity, `commandBlockOutput` feedback, and the vanilla quirk that an inner failure is always reported as `commands.execute.failed` (test and screenshot).
- `net.minecraft.command.CommandFill` — src/commands.c:2170 — replace (with filter, ignored for tile blocks like vanilla)/destroy/keep/hollow/outline, hollow interior not counted, 32768 limit, tile entity dataTag per block (test and screenshot).
- `net.minecraft.command.CommandGameMode` — src/commands.c:1954 — names, short names and 0..3, `gameMode.changed` to the target, success message only through the listener flag 1 (test).
- `net.minecraft.command.CommandGameRule` — src/commands.c:2372 — list, query, boolean check and custom rules (test); `reducedDebugInfo` takes effect on the F3 screen, which reads the rule directly (src/gui.c debug_info_reduced) instead of through the entity status vanilla sends.
- `net.minecraft.command.CommandHandler` — src/commands.c:4000 — trim, leading `/`, `String.split(" ")` semantics, username-index selector expansion to UUID strings, AffectedEntities/SuccessCount, red `commands.generic.notFound` / `permission` / `usage` / `selector.notFound` (test).
- `net.minecraft.command.CommandKill` — src/commands.c:2496 — `onKillCommand` (out-of-world damage for living entities, setDead otherwise), works in creative (test).
- `net.minecraft.command.CommandLocate` — src/commands.c:2503 — `structs_find_nearest` from the sender's block position, `commands.locate.success` / `failure` (test for the failure path).
- `net.minecraft.command.CommandPlaySound` — src/commands.c:2673 — source categories, position parsing, volume range 16 * volume, minimumVolume relocation to 2 blocks from the player, `playerTooFar` (test).
- `net.minecraft.command.CommandSenderWrapper` — src/commands.c:2330 — position, entity, permission level and sendCommandFeedback muting as used by `/execute` and `/function` (test).
- `net.minecraft.command.CommandSetSpawnpoint` — src/commands.c:2947 — forced spawn, argument count rule, EntityPlayerMP.getPosition (y + 0.5) (test).
- `net.minecraft.command.CommandShowSeed` — src/commands.c:2969 — allowed without cheats in single player (test).
- `net.minecraft.command.CommandStopSound` — src/commands.c:2700 — all / source / individual sound through `sound_stop` (test).
- `net.minecraft.command.CommandTP` — src/commands.c:3227 — entity or coordinate forms, player relative flags applied like `handlePlayerPosLook` (relative axes keep motion), wrapped rotations, y limit 4096, dismount, `motionY = 0` unless elytra flying (test).
- `net.minecraft.command.CommandTime` — src/commands.c:3334 — set/add/query daytime/day/gametime with QueryResult (test).
- `net.minecraft.command.CommandToggleDownfall` — src/commands.c:3406 — flips `raining` only (test).
- `net.minecraft.command.CommandXP` — src/commands.c:3563 — points and `L` levels, negative levels, `widthdrawXp` error, level-up sound every 5 levels (test).
- `net.minecraft.command.server.CommandBroadcast` — src/commands.c:2520 — `/say` with selector expansion joined by ", " and " and " (test).
- `net.minecraft.command.server.CommandEmote` — src/commands.c:2514 — `/me`; selectors expanded only for non-player senders (test).
- `net.minecraft.command.server.CommandMessage` — src/commands.c:2526 — `/tell`, `/msg`, `/w`, sameTarget, gray italic incoming/outgoing lines (test).
- `net.minecraft.command.server.CommandSetBlock` — src/commands.c:2901 — replace/destroy/keep, noChange, inventory cleared before replacing, dataTag for tile blocks (test and screenshot).
- `net.minecraft.command.server.CommandSetDefaultSpawnpoint` — src/commands.c:2958 — `/setworldspawn` with or without coordinates (test).
- `net.minecraft.command.server.CommandSummon` — src/commands.c:3157 — lightning bolts, dataTag (no onInitialSpawn when a tag is given), centred x/z, out-of-world check, players not summonable (test and screenshot).
- `net.minecraft.command.server.CommandTeleport` — src/commands.c:3255 — coordinates relative to the sender, rotation relative to the sender entity (test).
- `net.minecraft.command.server.CommandTestFor` — src/commands.c:3273 — NBTUtil.areNBTEquals against the entity NBT (players include SelectedItem) (test).
- `net.minecraft.nbt.JsonToNBT` — src/commands.c:464 — strict port with the type patterns, typed arrays, list type check and the exact NBTException texts (`... at: {a:1<--[HERE]`); exposed as `commands_parse_snbt` because `nbt_parse_snbt` in loot.c accepts malformed input and cannot report errors (test).
- `net.minecraft.nbt.NBTUtil` — src/commands.c:594 — areNBTEquals with list containment (test).
- `net.minecraft.tileentity.CommandBlockBaseLogic` (command execution) — src/commands.c:4057 — `commands_run_logic` runs the command as "@" with permission 2, at the block centre for command blocks and at the cart (as the sender entity) for command block minecarts on a powered activator rail; the last message becomes LastOutput as {"text":"[HH:mm:ss] message"}, and with commandBlockOutput on, non-error messages are echoed as chat.type.admin (grey italic "[@: message]"); checked in a scripted run (say, give, commandBlockOutput false).
- `net.minecraft.tileentity.TileEntitySign` (executeCommand) — src/commands.c:4097 — run_command click events run with the clicking player as entity, the sign's position and permission 2, and all output is discarded, as in TileEntitySign's sender.

## Simplified
- `net.minecraft.advancements.FunctionManager` — src/commands.c:2307 — execution queue, maxCommandChainLength and nested `/function` queuing are ported, but functions are read from `<world>/data/functions` the first time they are called instead of when the world loads, and function names can not be tab-completed. `gameLoopFunction` runs from game.c's tick through `commands_tick`, but its sender has no name, so `/say` in it prints `[@]` instead of the function id; a `/function` queued inside a running function reports 0 instead of -1 (only visible in the log).
- `net.minecraft.command.CommandBlockData` — src/commands.c:1653 — merges into the tile entity's stored NBT. Vanilla merges into `TileEntity.writeToNBT`, which also lists default fields, so the printed compound can be shorter and a tag that only restates a default is accepted as a change.
- `net.minecraft.command.CommandDebug` — src/commands.c:1913 — start/stop messages, tick and time spans and the results file are there, but there is no profiler, so the file's profile dump is empty and its comment is always "Shiny numbers!" instead of a random one.
- `net.minecraft.command.CommandEntityData` — src/commands.c:2111 — the merged NBT is applied by respawning the entity from it (same UUID and passengers), so its runtime entity id changes and AI state (targets, paths) restarts.
- `net.minecraft.command.CommandFunction` — src/commands.c:2338 — `if`/`unless`, skipped, success count and the muted permission-2 sender work. Loading differs as described under FunctionManager.
- `net.minecraft.command.CommandGive` — src/commands.c:2427 — inventory insertion, pickup sound, leftover drop without pickup delay and AffectedItems match; the one-tick "fake item" that vanilla drops after a full pickup is not spawned, and the item name shown is `[name]`, in aqua only when the item is enchanted (no other rarity colours, no italics for renamed items); the pickup-sound pitch draws from World.rand instead of the player's Random.
- `net.minecraft.command.CommandHelp` — src/commands.c:2467 — sorted pages of 7, header/footer colours, usage for a command name, notFound. There are 48 commands instead of 50 (no /scoreboard, /publish), so there are 7 pages instead of 8; a command block asking for help gets the pages instead of a "Searge says" line, and usage lines have no click-to-suggest.
- `net.minecraft.command.CommandParticle` — src/commands.c:2634 — names, counts, gaussian spread and parameters are exact; `force` only widens the 32-block send range (the renderer still drops particles beyond 32 blocks and still applies the Particles option, both of which vanilla bypasses for forced particles).
- `net.minecraft.command.CommandReload` — src/commands.c:2770 — clears the function cache; loot tables and advancements are not reloaded.
- `net.minecraft.command.CommandReplaceItem` — src/commands.c:2838 — player and mob equipment/inventory slots and block containers follow vanilla. Villager (`slot.villager.*`), horse (`slot.horse.*`) and ender chest (`slot.enderchest.*`; the player's ender inventory in src/gui_containers.c is not reached) slots report `commands.replaceitem.failed`, a beacon is not treated as a container (`noContainer`), and armor stands ignore their disabled slots.
- `net.minecraft.command.CommandResultStats` — src/commands.c:3098 — the `CommandStats` compound is stored on entities, signs and command blocks as vanilla writes it (the player's copy is not saved), but there is no integrated-server scoreboard, so no score is ever updated.
- `net.minecraft.command.CommandSpreadPlayers` — src/commands.c:2996 — spreading, clamping, safety check, messages and averages are ported; there are no teams (everyone counts as the null team), and the random source is a seeded JRandom instead of `new Random()`.
- `net.minecraft.command.CommandStats` — src/commands.c:3098 — grammar, keys and storage are exact; see CommandResultStats for the missing scoreboard effect.
- `net.minecraft.command.CommandTitle` — src/commands.c:3365 — title/subtitle/actionbar/times/clear/reset and usage errors match (`times` keeps the text and restarts a running title, as GuiIngame.displayTitle does); `selector`/`score` components are shown without being resolved.
- `net.minecraft.command.CommandTrigger` — src/commands.c:3430 — grammar and messages are ported, but objectives only exist as the multiplayer mirror, so in single player it always answers `commands.trigger.invalidObjective`.
- `net.minecraft.command.CommandWeather` — src/commands.c:3411 — duration, rain and thunder timers and messages are exact (test); the random default of 300..899 s is drawn from World.rand instead of a fresh `new Random()`, which advances the world's random sequence.
- `net.minecraft.command.CommandWorldBorder` — src/commands.c:3490 — every subcommand, message and the lerp timing are ported, and the values are kept in level.dat's `Border*` keys. The world has no border, so nothing is drawn, blocked or damaged.
- `net.minecraft.command.EntitySelector` — src/commands.c:1296 — token pattern, argument validation, invalid type message, every predicate (type, l/lm, m, team, score_*/_min, name, tag including `tag=` and `tag=!`, r/rm with MathHelper.getInt, rx/rxm/ry/rym with wrap-around), the dx/dy/dz box, player-only vs all-entity queries, IS_ALIVE, distance sort, `@r` shuffle, the sender-first rule for c=1 and negative c are exact against a hand-built entity set (test). Only the dimension the player is in is searched: vanilla also looks through the other dimensions' loaded chunks when no x/y/z/r/rm/dx/dy/dz argument is given. Team and score arguments see the empty single player scoreboard, so `team=<name>` and `score_*` never match (`team=` matches everything living).
- `net.minecraft.command.RecipeCommand` — src/commands.c:2728 — `give` for one recipe or `*` and every error are exact; `take` answers `commands.generic.exception` because advancements.c has no API to lock a recipe, and the dynamic recipes (armordye, ...) are not in the list, so naming one gives `commands.recipe.unknownrecipe` instead of `commands.recipe.unsupported`.
- `net.minecraft.command.ServerCommandManager` — src/commands.c:822 — the listener writes `[name: message]` to the log and honours `sendCommandFeedback` and flag 1; there are no other operators to broadcast to. A command block's messages are echoed to the player as gray italic `chat.type.admin` "[@: message]" while commandBlockOutput is true; the echo also covers its sendMessage replies (/seed, /locate, /help), which vanilla does not broadcast, and always names the block "@" even when it has a CustomName.
- `net.minecraft.command.server.CommandMessageRaw` — src/commands.c:2611 — `/tellraw` renders through `net_text_format_json`. Syntax errors are reported as `Invalid json: malformed JSON at line 1 column N path $` / `End of input ...` (Gson's exact path is not tracked), and `selector`/`score` components are not resolved.
- `net.minecraft.command.server.CommandTestForBlock` — src/commands.c:3290 — block, data value, state predicate and messages are exact; the NBT template is matched against the stored tile compound, which lacks the default fields vanilla's writeToNBT adds, and block names come from the block's item.
- `net.minecraft.nbt.NBTTagCompound` — src/commands.c:497 — toString uses 1.12's SNBT format but keeps insertion order where vanilla prints HashMap order; merge and equals are exact.
- `net.minecraft.server.MinecraftServer` (getTabCompletions) — src/commands.c:4200 — player names for plain chat, command names with the slash and every command's completer are ported; command names come back sorted instead of in HashMap order, and function names are not completed.

## Missing
- `net.minecraft.command.CommandServerKick` — not implemented — dedicated server only, out of scope.
- `net.minecraft.command.CommandSetPlayerTimeout` — not implemented — dedicated server only, out of scope.
- `net.minecraft.command.server.CommandBanIp` — not implemented — dedicated server only, out of scope.
- `net.minecraft.command.server.CommandBanPlayer` — not implemented — dedicated server only, out of scope.
- `net.minecraft.command.server.CommandDeOp` — not implemented — dedicated server only, out of scope.
- `net.minecraft.command.server.CommandListBans` — not implemented — dedicated server only, out of scope.
- `net.minecraft.command.server.CommandListPlayers` — not implemented — dedicated server only, out of scope.
- `net.minecraft.command.server.CommandOp` — not implemented — dedicated server only, out of scope.
- `net.minecraft.command.server.CommandPardonIp` — not implemented — dedicated server only, out of scope.
- `net.minecraft.command.server.CommandPardonPlayer` — not implemented — dedicated server only, out of scope.
- `net.minecraft.command.server.CommandPublishLocalServer` — not implemented — opening to LAN needs a server socket, out of scope.
- `net.minecraft.command.server.CommandSaveAll` — not implemented — dedicated server only, out of scope.
- `net.minecraft.command.server.CommandSaveOff` — not implemented — dedicated server only, out of scope.
- `net.minecraft.command.server.CommandSaveOn` — not implemented — dedicated server only, out of scope.
- `net.minecraft.command.server.CommandScoreboard` — not implemented — blocked: single player has no scoreboard (net.h only mirrors a server's), so objectives, players, teams and trigger scores need a Scoreboard / ScoreObjective / ScorePlayerTeam store with level.dat `data/scoreboard.dat` IO first.
- `net.minecraft.command.server.CommandStop` — not implemented — dedicated server only, out of scope.
- `net.minecraft.command.server.CommandWhitelist` — not implemented — dedicated server only, out of scope.
- Sound event name completion for `/playsound` and `/stopsound` — not done yet — sound.c exposes no list of sounds.json events.

## Verified by
- `tests/test_commands.c` (build line in its header): 218 checks, all passing. They cover JsonToNBT (every tag type, the exact
  error messages), NBT toString, 45 selector cases over a hand-built set of a player, two zombies (one named) and two pigs
  (one tagged) in an in-memory flat world, and the chat output of every implemented command, including red errors,
  usage wrapping, the no-cheats permission rules, `sendCommandFeedback false` and tab completion.
- Scripted runs (at the time with a src/game.c copy; game.c now wires `commands_execute` / `commands_tick` itself) with
  `--gamedir testgame --new-world cmdtest 7 --script`: `/fill` hollow + replace, `/setblock`, `/clone`, `/summon` with NBT,
  `/execute ... setblock` relative to a named pig, `/title` title + subtitle, `/give` with a display name and a red
  data-value error, checked on screenshots (build/cmd1.png, build/cmd3b.png) and in the log.
