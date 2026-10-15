/* scoreboard.h - net.minecraft.scoreboard for the integrated (single player) server: Scoreboard / ServerScoreboard,
 * ScoreObjective, Score, ScorePlayerTeam / Team, the IScoreCriteria types (dummy, trigger, deathCount, playerKillCount,
 * totalKillCount, health, food, air, armor, xp, level, teamkill.<colour>, killedByTeam.<colour> and every stat.*),
 * ScoreboardSaveData (<world>/data/scoreboard.dat) and the criteria hooks of EntityPlayerMP / EntityLivingBase.
 * Implemented in scoreboard.c.
 *
 * The server scoreboard lives here; the client's copy is g_net's mirror (net.h), which sb_sync_client() refills the way
 * ServerScoreboard's packets would (displayed objectives with their scores, every team, the display slots), so the
 * HUD sidebar, the tab list and name tags draw single player and multiplayer scoreboards with the same code.
 *
 * Collections that vanilla iterates in java.util.HashMap order (objectives, score holders, teams, team members, the
 * criteria and enum name sets) come back in that order: String.hashCode buckets of the map's capacity, insertion order
 * inside a bucket. Maps keyed by ScoreObjective (identity hash codes) keep insertion order.
 *
 * Integration: game.c saves with sb_save() next to stats_save and calls sb_close() when the world is left;
 * commands_tick runs sb_player_tick + sb_sync_client every integrated server tick. */
#ifndef SC_SCOREBOARD_H
#define SC_SCOREBOARD_H

#include "game.h"

#define SB_SLOTS 19                                        /* 0 list, 1 sidebar, 2 belowName, 3..18 sidebar.team.<colour> */
enum { SB_INTEGER, SB_HEARTS };                            /* IScoreCriteria.EnumRenderType */
enum { SB_ALWAYS, SB_NEVER, SB_HIDE_OTHER, SB_HIDE_OWN };  /* Team.EnumVisible / Team.CollisionRule ids */
#define SB_RESET 21                                        /* TextFormatting.RESET ordinal (0..15 are the colours) */

typedef struct SbObjective {
    char *name, *display;
    int criteria;            /* criteria table index */
    int render;              /* SB_INTEGER / SB_HEARTS */
    unsigned seq;            /* HashMap insertion order */
    int added;               /* ServerScoreboard.addedObjectives: shown on the client */
} SbObjective;

typedef struct SbScore {
    SbObjective *obj;
    const char *entry;
    int value, locked, force_update;
    int client_known;        /* an SPacketUpdateScore for it reached the client */
} SbScore;

typedef struct SbTeam {
    char *name, *display, *prefix, *suffix;
    int friendly_fire, see_invisibles;
    int nametag, death_messages, collision;    /* SB_ALWAYS .. SB_HIDE_OWN */
    int color;                                 /* TextFormatting ordinal, SB_RESET by default */
    char **members;                            /* HashSet<String> membershipSet */
    unsigned *member_seq;
    int32_t *member_hash;
    int member_count, member_cap, member_jcap, member_jsize;
    unsigned seq, next_member_seq;
} SbTeam;

/* ---- Scoreboard (the integrated server's world 0 scoreboard; NULL / 0 / nothing while no single player world is
 * open, e.g. connected to a server) ---- */
int  sb_active(void);
const char *sb_player_name(void);                           /* EntityPlayerMP.getName */

/* IScoreCriteria.INSTANCES */
int  sb_criteria_find(const char *name);                    /* -1 when unknown */
const char *sb_criteria_name(int c);
int  sb_criteria_read_only(int c);
int  sb_criteria_is_trigger(int c);
int  sb_criteria_names(const char ***out);                   /* all names in HashMap key order */

SbObjective *sb_objective(const char *name);
SbObjective *sb_add_objective(const char *name, int criteria);   /* NULL when the name exists or is too long */
void sb_objective_set_display(SbObjective *o, const char *display);
void sb_objective_set_render(SbObjective *o, int render);
void sb_remove_objective(SbObjective *o);
int  sb_objectives(SbObjective **out, int max);              /* getScoreObjectives, HashMap order */
void sb_set_display_slot(int slot, SbObjective *o);
SbObjective *sb_display_slot(int slot);
int  sb_slot_number(const char *name);                       /* getObjectiveDisplaySlotNumber, -1 when invalid */
const char *sb_slot_name(int slot);                          /* getObjectiveDisplaySlot (static buffer), NULL invalid */
int  sb_slot_names(const char **out);                        /* getDisplaySlotStrings (19 entries, NULL gaps kept) */

int  sb_has_score(const char *entry, const SbObjective *o);  /* entityHasObjective */
SbScore *sb_score(const char *entry, SbObjective *o);        /* getOrCreateScore */
void sb_score_set(SbScore *s, int value);                    /* setScorePoints (onScoreUpdated) */
void sb_score_add(SbScore *s, int amount);                   /* increaseScore */
void sb_reset_scores(const char *entry, SbObjective *o);     /* removeObjectiveFromEntity (o NULL: every score) */
int  sb_entries(const char **out, int max);                  /* getObjectiveNames, HashMap order */
int  sb_entry_scores(const char *entry, SbScore **out, int max);   /* getObjectivesForEntity values */
int  sb_sorted_scores(const SbObjective *o, SbScore **out, int max); /* getSortedScores */

SbTeam *sb_team(const char *name);
SbTeam *sb_create_team(const char *name);                   /* NULL when it exists or is too long */
void sb_remove_team(SbTeam *t);
void sb_team_changed(SbTeam *t);                             /* broadcastTeamInfoUpdate after changing its fields */
int  sb_teams(SbTeam **out, int max);                        /* getTeams, HashMap order */
int  sb_join_team(const char *entry, const char *team);      /* addPlayerToTeam */
int  sb_leave_teams(const char *entry);                      /* removePlayerFromTeams */
void sb_leave_team(const char *entry, SbTeam *t);            /* removePlayerFromTeam */
SbTeam *sb_team_of(const char *entry);                       /* getPlayersTeam */
int  sb_team_members(const SbTeam *t, const char **out, int max);   /* membership HashSet order */
void sb_team_format(const SbTeam *t, const char *name, char *out, size_t n);   /* formatPlayerName */

/* ServerScoreboard's broadcast points, for a server that mirrors this scoreboard to remote clients (SPacket*):
 *   objective(o, mode)       SPacketScoreboardObjective: 0 create (addObjective, when it first gets a display slot),
 *                            1 remove (shown in no slot any more / removed), 2 update (display name / render type)
 *   score(entry, o, sc)      SPacketUpdateScore: sc = the new value of a shown objective; sc NULL = remove the entry's
 *                            score in o, or every score of the entry when o is NULL too
 *   display(slot, o)         SPacketDisplayObjective (o NULL = cleared)
 *   team(t, mode, entry)     SPacketTeams: 0 create, 1 remove, 2 info update, 3 join entry, 4 leave entry
 * A joining client gets every team (mode 0 with members) and, for each objective with o->added, the create packets
 * (objective 0, its slots, sb_sorted_scores) - PlayerList.sendScoreboard. Callbacks run right after the change. */
typedef struct SbListener {
    void *ctx;
    void (*objective)(void *ctx, const SbObjective *o, int mode);
    void (*score)(void *ctx, const char *entry, const SbObjective *o, const SbScore *sc);
    void (*display)(void *ctx, int slot, const SbObjective *o);
    void (*team)(void *ctx, const SbTeam *t, int mode, const char *entry);
} SbListener;
void sb_set_listener(const SbListener *l);                  /* NULL removes it */

/* Team.EnumVisible / CollisionRule names and TextFormatting */
const char *sb_visibility_name(int v);
const char *sb_collision_name(int v);
int  sb_visibility_by_name(const char *s);                   /* -1 unknown */
int  sb_collision_by_name(const char *s);
int  sb_visibility_names(const char **out);                  /* getNames(): HashMap order, 4 entries */
int  sb_collision_names(const char **out);
int  sb_formatting_by_name(const char *s);                   /* TextFormatting.getValueByName, -1 unknown */
const char *sb_formatting_name(int f);                       /* getFriendlyName */
int  sb_formatting_fancy(int f);
char sb_formatting_code(int f);
int  sb_valid_colors(const char **out);                      /* getValidValues(true, false): 16 colours + reset */

/* java.util.HashMap / HashSet iteration order of n distinct keys added in index order (commands.c uses it for the
 * sets and maps vanilla prints: HashSet names, entity tags, command names, sound categories, ResourceLocations) */
int32_t sb_java_hash(const char *s);                          /* String.hashCode */
int32_t sb_rl_hash(const char *rl);                           /* ResourceLocation.hashCode ("ns:path", default minecraft) */
void sb_java_order_hashes(const int32_t *hash, int n, int *idx);
void sb_java_order(const char *const *keys, int n, const char **out);

/* ---- entities (server side) ---- */
const char *sb_entity_entry(const Entity *e, char *buf, size_t n);  /* players by name, others by UUID string */
SbTeam *sb_entity_team(Entity *e);                           /* Entity.getTeam (EntityTameable: the owner's) */
int  sb_entity_on_team(Entity *e, const SbTeam *t);          /* isOnScoreboardTeam */
int  sb_entity_same_team(Entity *e, Entity *other);          /* Entity.isOnSameTeam (scoreboard part) */
int  sb_can_attack_player(Entity *attacker, Entity *target); /* EntityPlayer.canAttackPlayer */
int  sb_collision_ok(Entity *self, Entity *other);           /* EntitySelectors.getTeamCollisionPredicate(self) */
/* Entity.getDisplayName text: formatPlayerName(getTeam(), name); names with a team end in a reset like the
 * component's getFormattedText. Returns out. */
const char *sb_display_name(Entity *e, const char *name, char *out, size_t n);
int  sb_death_message_shown(Entity *player);                 /* EntityPlayerMP.onDeath team death message rule */

/* ---- client view (the mirror in g_net; for rendering, single player and multiplayer alike) ---- */
const char *sb_client_decorate(Entity *e, const char *name, char *out, size_t n);
const char *sb_client_team_prefix(Entity *e);              /* rendering (rnd): Render.getTeamColor's prefix */
int  sb_client_name_visible(Entity *e, int flag);           /* RenderLivingBase.canRenderName team part, flag = !isInvisibleToPlayer */
int  sb_client_invisible_to_player(Entity *e);             /* Entity.isInvisibleToPlayer(mc.player) */
int  sb_client_below_name(Entity *e, char *out, size_t n);  /* RenderPlayer belowName label; 0 when no objective */

/* combat.c: EntityLivingBase.getAttackingEntity now, and as it was when onDeath ran (before the tracker reset) */
Entity *combat_attacking_entity(Entity *e);
Entity *combat_death_attacker(Entity *e);

/* ---- criteria hooks ---- */
void sb_on_stat(const char *holder, const char *stat, int amount);   /* EntityPlayerMP.addStat, holder its getName */
void sb_take_stat(const char *holder, const char *stat);             /* EntityPlayerMP.takeStat */
void sb_on_death(Entity *victim, Entity *attacker);         /* deathCount, awardKillScore (attacker = getAttackingEntity) */
void sb_player_tick(Player *p);                             /* EntityPlayerMP.onUpdateEntity: health .. level */
void sb_entity_removed(Entity *e);                          /* Scoreboard.removeEntity (dead non-players) */
void sb_read_entity_team(Entity *e, const Nbt *t);          /* EntityLivingBase.readEntityFromNBT "Team" */

/* ---- ScoreboardSaveData and the client mirror ---- */
void sb_save(void);                                         /* writes <world>/data/scoreboard.dat when dirty */
void sb_close(void);                                        /* save, forget, clear the client mirror */
void sb_sync_client(void);                                  /* refill g_net's scoreboard mirror when it changed */
void sb_clear(void);                                        /* empty scoreboard (tests) */

#endif
