/* particles.h - ParticleManager and every EnumParticleTypes factory (net.minecraft.client.particle). */
#ifndef SC_PARTICLES_H
#define SC_PARTICLES_H

#include "world.h"
#include "player.h"

void particles_spawn(World *w, int type, double x, double y, double z, double vx, double vy, double vz, int param);
/* RenderGlobal.spawnParticle0 for a caller that adjusts the particle it gets back (playEvent 2002 / 2006 / 2007):
 * the spawn, then multiplyVelocity(vel_mul); 0 when the range or the particles option culled it (spawnParticle0's
 * null). particles_tint_last is setRBGColorF on that same particle. */
int  particles_spawn_adjusted(World *w, int type, double x, double y, double z, double vx, double vy, double vz, int param,
                              float vel_mul);
void particles_tint_last(float r, float g, float b);
void particles_add_block_destroy(World *w, int x, int y, int z, BState s);
void particles_add_block_hit(World *w, int x, int y, int z, Facing face);
void particles_tick(World *w);
void particles_render(World *w, Player *p, float partial);
void particles_clear(void);
/* World.makeFireworks / ParticleFirework.Starter: a rocket's explosion; fireworks = the item's "Fireworks" compound
 * (Explosions list with Type/Colors/FadeColors/Trail/Flicker), motion = the rocket's motion */
struct Nbt;
void particles_firework(World *w, double x, double y, double z, double vx, double vy, double vz, const struct Nbt *fireworks);

/* ParticleManager.emitParticleAtEntity(entity, type, lifetime): a ParticleEmitter that sprays 16 tries of the type
 * around the entity's middle now and on each of the next lifetime - 1 ticks (3 for crits, 30 for the totem) */
void particles_emit_at_entity(World *w, Entity *e, int type, int lifetime);

/* test/debug access (tests/test_particles.c): live particles first, then the queue that joins at the next tick */
int  particles_count(void);
int  particles_queued(void);
void particles_debug_motion(int i, double *mx, double *my, double *mz);
void particles_debug_set_view(double x, double y, double z);   /* a view position, as particles_render leaves one */
void particles_debug_get(int i, int *type, double *x, double *y, double *z, float *r, float *g, float *b, int *tex);

#endif
