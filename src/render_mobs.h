/* render_mobs.h - shared entity rendering infrastructure (RenderManager / Render / RenderLivingBase / common layers).
 * Internal to render_mobs*.c, render_player.c, render_misc.c and render_tile.c.
 *
 * Lighting model on GL 1.1 (no lightmap texture unit): RenderHelper.enableStandardItemLighting is on while entities
 * render (GL_LIGHTING + GL_COLOR_MATERIAL), and the entity's lightmap colour is folded into glColor. Always set colours
 * through rm_color() (never glColor directly) so the lightmap is applied; rm_set_light_packed(0xF000F0) or
 * rm_fullbright() emulates OpenGlHelper.setLightmapTextureCoords(61680, 0) for glowing layers.
 *
 * Hurt/death red tint and getColorMultiplier (creeper flash) are emulated with a second pass (GL_EQUAL depth, no
 * texture, blended colour) automatically performed by rm_model_render() when active; renderers must draw the main
 * model and "combine texture" layers through rm_model_render() (or rm_part_render for single parts).
 */
#ifndef SC_RENDER_MOBS_H
#define SC_RENDER_MOBS_H

#include "render.h"
#include "model_entity.h"
#include "player.h"
#include "textures.h"

/* model.h BakedModel.display slots (ItemCameraTransforms.TransformType). The two left-hand slots are separate
 * entries in the model JSON, not the right-hand ones mirrored (ItemCameraTransforms.getTransform). */
enum { XFS_GUI = 0, XFS_GROUND = 1, XFS_FIXED = 2, XFS_THIRD_PERSON = 3, XFS_FIRST_PERSON = 4, XFS_HEAD = 5,
       XFS_THIRD_PERSON_LEFT = 6, XFS_FIRST_PERSON_LEFT = 7, XFS_COUNT = 8, XFS_NONE = -1 };

typedef struct RenderMgr {
    World *world;
    Player *viewer;
    Entity *view_entity;
    Entity *pointed;               /* Minecraft.pointedEntity (may be NULL) */
    float partial;
    double view_x, view_y, view_z; /* viewerPos == renderPos (interpolated camera entity position) */
    float player_view_x, player_view_y;
    int render_shadow;
    int in_gui;                    /* inventory preview: no shadows/name tags */
    float light[3];                /* current lightmap RGB (0..1) */
    int overlay_active;            /* hurt/colour multiplier pass requested */
    float overlay[4];
    float alpha;                   /* colour alpha multiplier for rm_color (0 = 1): ParticleMobAppearance's fade */
    int light_packed;              /* the lightmap coordinates last set (rm_set_light_packed) */
    int lm_unit;                   /* the lightmap is the texture on unit 1 (rm_lightmap_begin): light[] stays white */
    int outline;                   /* RenderManager.renderOutlines: drawing into the entity outline framebuffer */
} RenderMgr;
extern RenderMgr g_rm;

/* ---- state helpers ---- */
void rm_color(float r, float g, float b, float a);           /* glColor * lightmap colour */
void rm_set_light_packed(int packed);                         /* sky<<20 | block<<4 lightmap coords */
/* EntityRenderer.enableLightmap / disableLightmap: with multitexture the lightmap becomes unit 1's texture and
 * rm_set_light_packed sets its coordinates; without, it is folded into the colour (light[]) as before */
void rm_lightmap_begin(void);
void rm_lightmap_end(void);
/* ItemRenderer.setLightmap and friends: the light at a block as a colour to multiply by, which is white while the
 * lightmap unit is active (its coordinates are set instead) */
void rm_light_rgb_at(World *w, int x, int y, int z, float rgb[3]);
void rm_fullbright(void);                                     /* = rm_set_light_packed(0xF000F0) */
void rm_bind(const char *path);                               /* textures/entity/... */
void rm_begin(GLenum mode);   /* glBegin of an entity-pass block drawn through rb_* and rb_end ("entbatch") */
void rm_lighting(int on);                                     /* RenderHelper.enable/disableStandardItemLighting */
void rm_lighting_off(void);                                   /* = rm_lighting(0) */
float rm_interp_rot(float prev, float cur, float partial);    /* RenderLivingBase.interpolateRotation */
int  rm_entity_light(Entity *e);                              /* Entity.getBrightnessForRender */
float rm_entity_brightness(Entity *e);                        /* Entity.getBrightness */
void rm_model_render(Model *m, Entity *e, float f, float f2, float f3, float f4, float f5, float scale);
void rm_part_render(MPart *p, float scale);
void rm_name_label(Entity *e, const char *text, double x, double y, double z, int max_dist); /* Render.renderLivingLabel */
void rm_draw_nameplate(const char *text, float x, float y, float z, int y_off, float view_y, float view_x, int front_view, int sneaking);
/* ItemRenderer.renderItemSide (xf_slot = XFS_*, left mirrors the transform). Builtin models go to render_item_stack_builtin. */
void rm_render_item(Entity *holder, const ItemStack *st, int xf_slot, int left);
/* LayerArmorBase.renderEnchantedGlint */
void rm_enchant_glint(Entity *e, Model *m, float f, float f2, float partial, float f4, float f5, float f6, float scale);
int  rm_stack_enchanted(const ItemStack *st);

/* ---- RenderLivingBase ---- */
typedef struct LivingRenderer LivingRenderer;
typedef void (*LayerFn)(LivingRenderer *r, Entity *e, float limb_swing, float limb_amount, float partial, float age,
                        float head_yaw, float head_pitch, float scale, void *data);
typedef struct LayerDef { LayerFn fn; int combine_textures; void *data; } LayerDef;

struct LivingRenderer {
    Model *model;                      /* mainModel */
    float shadow_size, shadow_opaque;  /* shadowOpaque defaults to 1 (0 treated as 1) */
    const char *texture;               /* getEntityTexture when get_texture == NULL */
    const char *(*get_texture)(LivingRenderer *r, Entity *e);
    void  (*pre_render)(LivingRenderer *r, Entity *e, float partial);                         /* preRenderCallback */
    void  (*apply_rotations)(LivingRenderer *r, Entity *e, float age, float yaw, float partial); /* NULL = default */
    float (*handle_rotation_float)(LivingRenderer *r, Entity *e, float partial);               /* NULL = ticks + partial */
    float death_max_rotation;          /* 0 => 90 */
    int   (*color_multiplier)(LivingRenderer *r, Entity *e, float brightness, float partial);  /* ARGB, NULL = 0 */
    void  (*render_model)(LivingRenderer *r, Entity *e, float f, float f2, float f3, float f4, float f5, float scale); /* NULL = default */
    /* doRender override (e.g. RenderPlayer sets poses, RenderSlime sets shadow size); call rl_do_render inside */
    void  (*do_render)(LivingRenderer *r, Entity *e, double x, double y, double z, float yaw, float partial);
    void  (*transform_held_item)(LivingRenderer *r);                                            /* transformHeldFull3DItemLayer */
    int   is_render_living;            /* RenderLiving (name tag rule with pointed entity) vs RenderLivingBase */
    LayerDef layers[16];
    int layer_count;
    void *data;
};

/* The mods around the engine's drawing of a living thing ([luaevents]: mods.c sets these once a mod is loaded and hands
 * each call to the Forge layer's half, g_mods_forge_rm_*, then to the Lua mods' events; NULL without mods):
 *  - g_rm_render_event_hook: Forge's RenderLivingEvent.Pre / Post around RenderLivingBase.doRender, and for a
 *    player RenderPlayerEvent.Pre / Post around RenderPlayer.doRender (player 1) - phase 0 before, which cancels the
 *    drawing when it answers non-zero, and 1 after; what the handlers draw is drawn where the event is posted; 2 and 3
 *    the RenderLivingEvent.Specials.Pre / Post around RenderLivingBase.renderName (the name tag; 2 cancels it);
 *  - g_rm_layers_hook: the layers a mod added to the renderer of the thing's kind (a player's skin map renderer, a
 *    vanilla mob's renderer: RenderLivingBase.addLayer), drawn after the engine's own layers with the model posed as
 *    the engine posed its own, at the model's matrix;
 *  - g_rm_hand_hook: EntityRenderer.renderHand's RenderHandEvent (hand -1) and ItemRenderer.renderItemInFirstPerson's
 *    RenderSpecificHandEvent (0 the main hand, 1 the off hand): non-zero when a handler cancelled it. */
extern int  (*g_rm_render_event_hook)(Entity *e, int player, int phase, double x, double y, double z, float partial);
extern void (*g_rm_layers_hook)(Entity *e, float limb_swing, float limb_amount, float partial, float age, float head_yaw,
                                float head_pitch, float scale);
extern int  (*g_rm_hand_hook)(int hand, float partial, float pitch, float swing, float equip, const ItemStack *stack);
/* the vanilla layers a player's renderer keeps, a bit each in RenderPlayer's order (armour, held item, arrows,
 * deadmau5's ears, cape, head, elytra, shoulder): one a mod took out of the skin map's renderers is not drawn */
extern unsigned g_rm_player_layers;

LivingRenderer *rl_new(Model *model, float shadow_size, const char *texture);
void  rl_add_layer(LivingRenderer *r, LayerFn fn, int combine_textures, void *data);
void  rl_do_render(LivingRenderer *r, Entity *e, double x, double y, double z, float yaw, float partial);
void  rl_apply_rotations_default(LivingRenderer *r, Entity *e, float age, float yaw, float partial);
void  rl_render_model_default(LivingRenderer *r, Entity *e, float f, float f2, float f3, float f4, float f5, float scale);
void  rl_bind_texture(LivingRenderer *r, Entity *e);
float rl_swing_progress(Entity *e, float partial);

/* ---- common layers (data argument noted) ---- */
typedef struct ArmorLayerData { Model *legs, *armor; } ArmorLayerData;
void layer_biped_armor(LivingRenderer *r, Entity *e, float f, float f2, float partial, float f4, float f5, float f6, float scale, void *data); /* ArmorLayerData* */
void layer_held_item(LivingRenderer *r, Entity *e, float f, float f2, float partial, float f4, float f5, float f6, float scale, void *data); /* NULL */
void layer_custom_head(LivingRenderer *r, Entity *e, float f, float f2, float partial, float f4, float f5, float f6, float scale, void *data); /* MPart* head */
void layer_elytra(LivingRenderer *r, Entity *e, float f, float f2, float partial, float f4, float f5, float f6, float scale, void *data); /* NULL */
ArmorLayerData *armor_layer_data(Model *legs, Model *armor);
/* helper: sets up biped arm poses from held items (RenderBiped-style mobs leave them EMPTY unless overridden) */

/* ---- RenderManager registry ---- */
typedef struct EntityRenderDef {
    const char *type;                  /* "minecraft:zombie" */
    LivingRenderer *living;            /* living renderer, or NULL */
    void  (*do_render)(Entity *e, double x, double y, double z, float yaw, float partial);  /* non-living */
    float shadow_size, shadow_opaque;  /* non-living shadow (0 = none) */
    int   (*should_render)(Entity *e, const Frustum *f, double cam_x, double cam_y, double cam_z); /* NULL = Render.shouldRender */
    int   (*can_render_name)(Entity *e);  /* NULL = Render.canRenderName (custom name + always visible) */
} EntityRenderDef;

void render_register(const EntityRenderDef *def);
const EntityRenderDef *render_lookup(const char *type);
/* RenderManager.renderEntity: renders e at camera-relative x/y/z incl. shadow/fire/name */
void rm_render_entity(Entity *e, double x, double y, double z, float yaw, float partial, int shadow_and_fire);
/* RenderManager.setDebugBoundingBox (F3+B): returns the new state */
int  rm_toggle_debug_bounding_box(void);

/* group registration functions (weak in render_mobs.c) */
void render_mobs_register_passive(void);
void render_mobs_register_hostile(void);
void render_misc_register(void);
void render_player_register(void);
void render_mobs_init(void);

/* EntityLivingBase.getPrimaryHand == LEFT: the local player's option, another player's or a mob's own flag */
int  rm_main_hand_left(Entity *e);
/* render_player.c: LayerElytra's texture for a player (its elytra or worn cape), NULL for the plain elytra */
const char *render_player_elytra_texture(Entity *e);
/* render_player.c: RenderPlayer.renderRightArm / renderLeftArm with the player's skin (ItemRenderer) */
void render_player_first_person_arm(Player *p, int right, const float light[3]);
/* render_misc.c: BlockRendererDispatcher.renderBlockBrightness of a state (the minecart's block, a mod's draw list);
 * packed_light as blockrender_model_immediate takes it (-1 full bright) */
void render_block_brightness_state(BState st, int packed_light, float alpha);
/* RenderGlobal.renderEntityOutlineFramebuffer: the glowing outlines over the finished world (GLSL path only) */
void render_entity_outline_overlay(int width, int height);

/* ---- tile entity renderer hooks used by entity layers (render_tile.c) ---- */
/* TileEntitySkullRenderer.renderSkull(x, y, z, facing, rotation, skullType, profile, destroyStage, animateTicks); facing Facing */
void render_tile_skull(float x, float y, float z, int facing, float rotation, int skull_type, const Nbt *owner, float anim);

/* defined in render_mobs.c and used elsewhere (they had no prototype) */
void render_world_entities(World *w, Player *viewer, float partial, const Frustum *f);
/* render_portal.c: set while a portal's view draws (the local player is drawn there), and an entity drawn again
 * through a portal's transform xf (column-major, camera-relative: see render_mobs.c) */
extern int g_rm_portal_view;
void render_world_entity_xf(Entity *e, const double xf[16], float partial);

/* render_entities.c */
void render_entities(World *w, Player *p, float partial, const Frustum *f);
void item_renderer_update_equipped(Player *p);   /* ItemRenderer.updateEquippedItem */

/* render_player.c */
void render_player_inventory_preview(Player *p, int x, int y, int scale, float mouse_x, float mouse_y);

#endif
