/* render_tile.h - tile entity special renderers (TileEntityRendererDispatcher and TileEntity*Renderer) and the
 * builtin item renderer (TileEntityItemStackRenderer). GL 1.1. */
#ifndef SC_RENDER_TILE_H
#define SC_RENDER_TILE_H

#include "render.h"
#include "player.h"

/* Renders all tile entities with special renderers in loaded chunks around the viewer (call in the world pass after
 * render_entities, with the camera modelview current). */
void render_tile_entities(World *w, Player *viewer, float partial, const Frustum *f);
/* Chest lid animation target, set by the container GUI when a chest/ender chest/shulker box is opened or closed. */
void render_tile_set_chest_open(int x, int y, int z, int open);
/* TileEntityItemStackRenderer.renderByItem: the caller applies the item display transform and
 * glTranslatef(-0.5, -0.5, -0.5) exactly as for a baked item model (RenderItem.renderItem), binds nothing.
 * transform_slot = model.h display index (0 gui, 1 ground, 2 fixed, 3 third person, 4 first person, 5 head). */
void render_item_stack_builtin(const ItemStack *st, int transform_slot);
/* TileEntitySkullRenderer.renderSkull (used by LayerCustomHead too); facing = Facing, rotation in degrees */
void render_tile_skull(float x, float y, float z, int facing, float rotation, int skull_type, const Nbt *owner, float anim);

#endif
