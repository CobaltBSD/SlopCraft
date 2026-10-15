/* events.h - shared ids (SoundCategory, EnumParticleTypes, damage sources, world events) and the hooks
 * through which world/block code reaches client-side effects. */
#ifndef SC_EVENTS_H
#define SC_EVENTS_H

struct World;
struct Entity;

enum { SC_MASTER, SC_MUSIC, SC_RECORDS, SC_WEATHER, SC_BLOCKS, SC_HOSTILE, SC_NEUTRAL, SC_PLAYERS, SC_AMBIENT, SC_VOICE, SC_COUNT };

enum {
    PT_EXPLOSION_NORMAL = 0, PT_EXPLOSION_LARGE = 1, PT_EXPLOSION_HUGE = 2, PT_FIREWORKS_SPARK = 3, PT_WATER_BUBBLE = 4,
    PT_WATER_SPLASH = 5, PT_WATER_WAKE = 6, PT_SUSPENDED = 7, PT_SUSPENDED_DEPTH = 8, PT_CRIT = 9, PT_CRIT_MAGIC = 10,
    PT_SMOKE_NORMAL = 11, PT_SMOKE_LARGE = 12, PT_SPELL = 13, PT_SPELL_INSTANT = 14, PT_SPELL_MOB = 15,
    PT_SPELL_MOB_AMBIENT = 16, PT_SPELL_WITCH = 17, PT_DRIP_WATER = 18, PT_DRIP_LAVA = 19, PT_VILLAGER_ANGRY = 20,
    PT_VILLAGER_HAPPY = 21, PT_TOWN_AURA = 22, PT_NOTE = 23, PT_PORTAL = 24, PT_ENCHANTMENT_TABLE = 25, PT_FLAME = 26,
    PT_LAVA = 27, PT_FOOTSTEP = 28, PT_CLOUD = 29, PT_REDSTONE = 30, PT_SNOWBALL = 31, PT_SNOW_SHOVEL = 32, PT_SLIME = 33,
    PT_HEART = 34, PT_BARRIER = 35, PT_ITEM_CRACK = 36, PT_BLOCK_CRACK = 37, PT_BLOCK_DUST = 38, PT_WATER_DROP = 39,
    PT_ITEM_TAKE = 40, PT_MOB_APPEARANCE = 41, PT_DRAGON_BREATH = 42, PT_END_ROD = 43, PT_DAMAGE_INDICATOR = 44,
    PT_SWEEP_ATTACK = 45, PT_FALLING_DUST = 46, PT_TOTEM = 47, PT_SPIT = 48
};
/* or-ed into a particle type: World.spawnParticle(type, ignoreRange = true, ...) (SPacketParticles long distance) */
#define PT_FLAG_LONG_DISTANCE 0x10000
/* World.spawnAlwaysVisibleParticle (minimiseLevel): under "minimal" particles one in ten still counts as "decreased"
 * (RenderGlobal.calculateParticleLevel) */
#define PT_FLAG_ALWAYS_VISIBLE 0x20000

/* damage source ids used by entity_attack */
enum { DMG_GENERIC = 0, DMG_IN_FIRE = 1, DMG_ON_FIRE = 2, DMG_LAVA = 3, DMG_FALL = 4, DMG_OUT_OF_WORLD = 5,
       DMG_STARVE = 6, DMG_HOT_FLOOR = 7, DMG_IN_WALL = 8, DMG_CRAMMING = 9, DMG_DROWN = 10, DMG_CACTUS = 11,
       DMG_FLY_INTO_WALL = 12, DMG_EXPLOSION = 13, DMG_MAGIC = 14, DMG_WITHER = 15, DMG_ANVIL = 16,
       DMG_FALLING_BLOCK = 17, DMG_LIGHTNING = 18 };

typedef struct EventHooks {
    void *ctx;
    void (*play_sound)(void *ctx, struct World *w, struct Entity *except, double x, double y, double z, const char *sound, int category, float volume, float pitch);
    /* World.playEvent ids (1000 click, 1005 door open, 2001 block break with state id, 2002 splash potion, ...) */
    void (*play_event)(void *ctx, struct World *w, struct Entity *except, int type, int x, int y, int z, int data);
    void (*spawn_particle)(void *ctx, struct World *w, int type, double x, double y, double z, double vx, double vy, double vz, int param);
} EventHooks;

extern EventHooks g_event_hooks;

/* WorldServer.newExplosion's SPacketExplosion to every player within 64 blocks, with the knockback that player got
 * (explosion.c; the server installs it). Returns 1 when w is a server's world, whose clients draw the explosion from
 * that packet; with send = 0 it only answers. blocks is x, y, z triples; knockback is x, y, z per player. */
/* CooldownTrackerServer.notifyOnSet / notifyOnRemove: SPacketCooldown to the player's own client (combat.c calls it
 * for a player of a non-remote world; the server installs it) */
extern void (*g_cooldown_hook)(struct Entity *player, int item, int ticks);
extern int (*g_explosion_hook)(struct World *w, int send, double x, double y, double z, float size, const int *blocks,
                               int nblocks, struct Entity *const *players, const double *knockback, int nplayers);

#endif
