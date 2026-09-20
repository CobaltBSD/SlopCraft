/* stats.h - net.minecraft.stats (StatList names, StatisticsManagerServer <world>/stats/<uuid>.json) and the
 * GuiStats screen (General / Blocks / Items / Mobs lists with sortable columns). Implemented in stats.c.
 *
 * Stat ids are the vanilla strings: "stat.walkOneCm", "stat.mineBlock.minecraft.stone",
 * "stat.craftItem.minecraft.stick", "stat.useItem.minecraft.bow", "stat.breakItem.minecraft.iron_pickaxe",
 * "stat.pickup.minecraft.dirt", "stat.drop.minecraft.dirt", "stat.killEntity.Zombie", "stat.entityKilledBy.Zombie".
 * Only the local single player is tracked; remote worlds are ignored.
 *
 * Integration (game.c): stats_load(g) with advancements_load, stats_tick(g) once per integrated server tick,
 * stats_save(g) on autosave / leaving the world. */
#ifndef SC_STATS_H
#define SC_STATS_H

#include "game.h"

void stat_add(Player *p, const char *name, int amount);   /* p may be NULL (= local player) */
void stat_add_damage(Player *p, const char *name, float amount);   /* "stat.damageDealt" / "stat.damageTaken", x10 rounded */
void stat_set(const char *name, int value);
int  stat_get(const char *name);
void stats_reset(void);
int  stats_count(void);                                  /* non-zero entries */

/* helpers building the per item / block / entity names */
void stat_add_item(Player *p, const char *prefix, int item_id, int amount);   /* prefix "stat.useItem." etc */
void stat_add_mined(Player *p, BState state);                                   /* stat.mineBlock (similar blocks merged) */
void stat_add_entity(Player *p, const char *prefix, const Entity *e);          /* "stat.killEntity." / "stat.entityKilledBy." */
int  stat_item_name(const char *prefix, int item_id, char *out, int n);         /* 0 if the item has no stat */
const char *stat_format(const char *name, int value, char *out, int n);         /* IStatType formatting */
/* every stat criteria name (IScoreCriteria.INSTANCES from StatBase), in StatBase creation order (scoreboard.c) */
void stats_each_criteria(void (*cb)(void *ctx, const char *name), void *ctx);

/* JSON {"stat.walkOneCm":123,...} */
int   stats_from_json(const char *text);
char *stats_to_json(void);

void stats_load(Game *g);
void stats_save(Game *g);
void stats_tick(Game *g);            /* play time, sneak time, time since death, movement distances, falls */
void stats_on_jump(Player *p);       /* EntityPlayer.jump */

void stats_screen_updated(void);     /* IProgressMeter.onStatsUpdated: SPacketStatistics with GuiStats open */
Screen *screen_statistics(void);     /* GuiStats; "Done" returns to the pause menu when in a world */

#endif
