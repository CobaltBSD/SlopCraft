/* render_world.h - environment rendering and camera (render_world.c). */
#ifndef SC_RENDER_WORLD_H
#define SC_RENDER_WORLD_H

#include "world.h"
#include "player.h"

void rw_init(void);
void rw_set_nether_brightness(int dimension);     /* WorldProvider.generateLightBrightnessTable */
void rw_tick(World *w, Player *p);                /* per client tick: torch flicker, fog brightness, clouds */
void rw_update_fov(Player *p);                    /* per client tick */
const uint8_t *rw_update_lightmap(World *w, Player *p, float partial);   /* 256*3 RGB, index sky*16+block */
uint32_t rw_lightmap_argb(int packed_light);
Vec3d rw_sky_color(World *w, Entity *e, float partial);
void rw_update_fog_color(World *w, Player *p, float partial);
void rw_setup_fog(World *w, Player *p, int mode, float partial);
float rw_fov(World *w, Player *p, float partial, int use_setting);
void rw_setup_camera(World *w, Player *p, float partial, int width, int height);
void rw_render_sky(World *w, Player *p, float partial);
void rw_render_clouds(World *w, Player *p, float partial);
void rw_draw_selection(World *w, Player *p, const RayHit *hit, float partial);

#endif
