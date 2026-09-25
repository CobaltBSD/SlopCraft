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

#endif
