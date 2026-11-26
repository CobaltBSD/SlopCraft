/* render_world.h - environment rendering and camera (render_world.c). */
#ifndef SC_RENDER_WORLD_H
#define SC_RENDER_WORLD_H

#include "world.h"
#include "player.h"

void rw_init(void);
void rw_set_nether_brightness(int dimension);     /* WorldProvider.generateLightBrightnessTable */
void rw_tick(World *w, Player *p);                /* per client tick: torch flicker, fog brightness, clouds */
void rw_update_fov(Player *p);                    /* per client tick */
/* [luasys] Block.getFogColor of a mod fluid at the viewpoint: its colour 0xRRGGBB, -1 none (*m: the block past it) */
int rw_mod_fluid_fog(World *w, double ex, double ey, double ez, const struct Material **m);
const uint8_t *rw_update_lightmap(World *w, Player *p, float partial);   /* 256*3 RGB, index sky*16+block */
uint32_t rw_lightmap_argb(int packed_light);
Vec3d rw_sky_color(World *w, Entity *e, float partial);
Vec3d rw_sky_color_body(World *w, Entity *e, float partial);   /* World.getSkyColorBody: vanilla's, whatever the provider */
Vec3d rw_cloud_color_body(World *w, float partial);           /* World.getCloudColorBody */
void rw_update_fog_color(World *w, Player *p, float partial);
void rw_setup_fog(World *w, Player *p, int mode, float partial);
float rw_fov(World *w, Player *p, float partial, int use_setting);
void rw_setup_camera(World *w, Player *p, float partial, int width, int height);
void rw_render_sky(World *w, Player *p, float partial);
void rw_render_clouds(World *w, Player *p, float partial);
void rw_draw_selection(World *w, Player *p, const RayHit *hit, float partial);   /* checks isDrawBlockOutline itself */
/* renderCloudsCheck: call with above = 0 before the terrain and above = 1 after the translucent layer */
void rw_render_clouds_check(World *w, Player *p, float partial, int width, int height, int above);
void rw_hurt_camera(Player *p, float partial);      /* EntityRenderer.hurtCameraEffect (render view entity) */
void rw_apply_bobbing(Player *p, float partial);    /* EntityRenderer.applyBobbing (render view entity) */

/* Minecraft.renderViewEntity: the entity the camera looks from. rw_set_view_entity(id) selects a spectated entity
 * (0 = the player); rw_view_entity falls back to the player when that entity is missing or dead. */
void    rw_set_view_entity(int id);
/* single player: EntityPlayerMP.setSpectatingEntity (NULL = back to the player), the per-tick follow / sneak-to-stop,
 * and the spectator's left click on an entity (returns 1 when it started spectating) */
void    rw_spectate(Player *p, Entity *target);
void    rw_spectate_tick(Player *p);
int     rw_spectate_click(Player *p, Entity *target);
Entity *rw_view_entity(Player *p);
/* render_portal.c's: the camera of a portal's view (a copy of the view entity rw_view_entity answers while it is set),
 * the matrices that view replaces rw_setup_camera's with, and the roll of a gravity region - and the eye height, which
 * upside down is the height of the feet above the head (NULL without portals) */
extern Entity *g_rw_view_proxy;
extern void  (*g_rw_camera_override)(void);
extern float (*g_rw_roll_hook)(Player *p, float partial, float *eye);
void    rw_view_pos(Player *p, float partial, double *x, double *y, double *z);   /* interpolated lastTickPos */
float   rw_camera_eye_height(Player *p, float partial);   /* the -eye rw_setup_camera applies (getPositionEyes) */
/* render_post.c: ShaderGroup for EntityRenderer.loadEntityShader (creeper / spider / enderman views, computed on the
 * CPU from a glReadPixels of the finished world image and drawn back before the GUI) */
void post_view_entity(const Entity *e);            /* Minecraft.setRenderViewEntity: loads on a change of entity */
void post_load_entity_shader(const Entity *e);     /* EntityRenderer.loadEntityShader (NULL unloads) */
void post_switch_use_shader(void);                 /* F4 */
int  post_load_shader(const char *location);       /* EntityRenderer.loadShader (a mod's group): 1 when there is one */
void post_stop_shader(void);                       /* EntityRenderer.stopUseShader */
const char *post_shader_name(void);                /* the group's location, NULL with none */
int  post_active(void);
void post_apply(int width, int height, float partial);   /* ShaderGroup.render */
/* GuiBossOverlay flags (1 darken sky, 2 end-boss music, 4 create fog) of the bars shown, set once per tick */
void rw_set_boss_flags(int flags);
/* DebugRenderer: F3+G (toggle returns the new state) and the per-frame draw after the selection box */
int  rw_toggle_chunk_borders(void);
int  rw_reduced_debug(World *w);                     /* Minecraft.isReducedDebug */
void rw_render_debug(World *w, Player *p, float partial);
/* DebugRenderer's six developer views (SC_DEBUG_RENDER / --debug-render: "pathfinding,water,heightmap,collision,
 * neighbors,solidface" or "all"); also installs the MC|DebugPath / MC|DebugNeighborsUpdate hooks, so call it once at
 * start-up whatever the spec (NULL: none on) */
void rw_debug_render_init(const char *spec);
/* EntityRenderer.displayItemActivation / renderItemActivation (the totem pop-up; rw_tick counts it down) */
void rw_display_item_activation(const ItemStack *st);
void rw_totem_activation(Entity *e);                  /* handleEntityStatus 35: only for the local player */
void rw_render_item_activation(int scaled_w, int scaled_h, float partial);   /* after gui_begin_2d, before the HUD */
/* EntityRenderer.lightmapUpdateNeeded: set by every rw_tick, cleared by rw_update_lightmap (renderWorld recomputes the
 * lightmap on the first frame after each tick with that frame's partial tick) */
int  rw_lightmap_update_needed(void);
/* EntityRenderer.renderWorld's pass with "3D Anaglyph" (0 cyan, 1 red; 2 without it), for the camera, sky, clouds
 * and hand of that pass */
void rw_set_anaglyph_pass(int pass);
int  rw_anaglyph_pass(void);

#endif
