/* datafix.h - net.minecraft.util.datafix: DataFixer / DataFixesManager.createFixer, the fixes that upgrade saved NBT
 * from an older DataVersion to 1343 (1.12.2) when it is loaded. */
#ifndef SC_DATAFIX_H
#define SC_DATAFIX_H

#include "util.h"

/* FixTypes */
typedef enum { DF_LEVEL, DF_PLAYER, DF_CHUNK, DF_BLOCK_ENTITY, DF_ENTITY, DF_ITEM_INSTANCE, DF_OPTIONS, DF_STRUCTURE,
               DF_TYPE_COUNT } DfType;

#define DATAFIX_VERSION 1343   /* DataFixesManager.createFixer: new DataFixer(1343) */

/* DataFixer.process(type, tag): reads tag's "DataVersion" (any numeric tag, -1 when absent) and, below 1343, runs the
 * type's fixes and walkers over tag in place. Returns 0 when vanilla's fixer would have thrown an exception out of
 * the fix (a malformed UUID string, a sign / book component JSON that makes Gson or ITextComponent.Serializer throw
 * something other than JsonParseException, a shulker box item with a negative Color...): the loader then drops the
 * data as vanilla's catch does. tag stays the caller's node even where RidingToPassengers made a vehicle the root. */
int datafix_process(DfType type, Nbt *tag);
void datafix_prewarm(void);   /* build the fixer now, on this thread (see gen_prewarm) */

/* DataFixer.process(type, tag, version): the result may be another compound than tag (RidingToPassengers returns the
 * outermost vehicle, which then holds tag in its Passengers); the caller owns the returned tree. *ok as above. */
Nbt *datafix_process_version(DfType type, Nbt *tag, int version, int *ok);

/* SignStrictJSON.updateLine / BookPagesStrictJSON for one string: the ITextComponent.Serializer.componentToJson of
 * what the old text parses to. Malloc'd; *ok = 0 where vanilla would have thrown. */
char *datafix_strict_json(const char *text, int *ok);

/* ZombieProfToType's static new Random(): seeds it (vanilla seeds from the clock; tests pin it) */
void datafix_seed_random(int64_t seed);

/* ---- Forge's CompoundDataFixer: the mods' own fixes (ModFixs) ----
 * CompoundDataFixer.init(mod, version) gives a mod a data version; ModFixs.registerFix(type, fix) its fixes, each with
 * the version it upgrades to. A front end registers a mod here with the function that runs that mod's fixes of a type
 * newer than a given version (the Lua API's sc.datafixers, the Forge layer's ModFixs). Wherever the engine runs
 * vanilla's fixer (datafix_process: a chunk, level.dat, a player, a structure) the data's ForgeDataVersion - a
 * compound of mod -> version written beside DataVersion (datafix_write_versions), -1 for a mod it does not name - is
 * read, and for every mod whose version there is older than its own, fn runs on the compound of each type the data
 * holds, after vanilla's fixes and before vanilla's walkers carry it into the nested data (a chunk's entities and
 * tile entities, their items), as CompoundDataFixer.process does. fn changes the compound in place (its return value is
 * ignored: a fix that would replace the root writes the replacement's contents into tag). With no mod registered nothing
 * changes. */
typedef Nbt *(*DfModFixFn)(void *ctx, const char *mod, DfType type, Nbt *tag, int data_version);
int  datafix_mod_init(const char *mod, int version, DfModFixFn fn, void *ctx, const char **err);
void datafix_mod_clear(void);              /* every mod's registration goes (mods_shutdown) */
int  datafix_mod_count(void);
int  datafix_mod_version(const char *mod); /* the mod's data version, -1 when it has none */
/* CompoundDataFixer.writeVersionData: root's ForgeDataVersion {minecraft: 1343, mod: version...}, when a mod has
 * registered (a world saved without mods is written exactly as before) */
void datafix_write_versions(Nbt *root);
/* DataFixer.registerWalker of a mod (IDataWalker): fn runs on every compound of the type after vanilla's walkers, where
 * they run; inside it (or a fix) datafix_process_nested carries the fixer into a compound the walker found, as
 * IDataFixerData.process does. 0 when no fixing is under way. */
typedef void (*DfModWalkFn)(void *ctx, DfType type, Nbt *tag);
void datafix_mod_walker(DfType type, DfModWalkFn fn, void *ctx);
int  datafix_process_nested(DfType type, Nbt *node);
/* IDataFixerData.getVersion as CompoundDataFixer.process's holder answers it: the version the data being fixed gives
 * mod (its ForgeDataVersion entry; "minecraft" its DataVersion), -1 when it names none or no fixing is under way */
int  datafix_data_version(const char *mod);
/* a mod's fix or walker threw: the exception leaves CompoundDataFixer.process (Forge catches nothing there), so the
 * load fails as it does for vanilla's own fixes' exceptions - datafix_process returns 0 */
void datafix_fail(void);

#endif
