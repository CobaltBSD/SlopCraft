/* textures.h - GL texture loading for non-atlas textures (GUI, environment, font, entities). */
#ifndef SC_TEXTURES_H
#define SC_TEXTURES_H

#include <stdint.h>
#include <stddef.h>
#ifdef _WIN32
#include <windows.h>
#endif
#include <GL/gl.h>

typedef struct { GLuint id; int w, h; } Texture;

Texture tex_create(const uint8_t *rgba, int w, int h, int blur, int clamp);
void    tex_update(Texture *t, const uint8_t *rgba);
/* path relative to assets/minecraft, e.g. "textures/gui/widgets.png"; cached, never NULL (magenta checker if missing) */
const Texture *tex_get(const char *path);
void    tex_bind(const char *path);
uint8_t *tex_pixels(const char *path, int *w, int *h);
void    tex_reload_all(void);   /* resource packs changed: reload every cached texture in place */
/* a texture of given RGBA pixels under path (a mod's DynamicTexture): made, or replaced in place */
void    tex_set_pixels(const char *path, const uint8_t *rgba, int w, int h);
/* the GL name of the texture under path, an empty one (no image, GL's default parameters) made when there is none
 * yet: a mod's own texture object, which it gives an image and parameters with its own GL calls (mods_draw.c) */
GLuint  tex_dynamic_name(const char *path);
int     assets_generation(void);   /* assets.c: changes with the resource pack stack (private caches rebuild) */

/* TextureUtil.anaglyphColor: an ARGB colour as "3D Anaglyph" shows it (alpha kept) */
static inline int tex_anaglyph_color(uint32_t c) {
    uint32_t r = c >> 16 & 255, g = c >> 8 & 255, b = c & 255;
    return (int)((c & 0xFF000000u) | (r * 30 + g * 59 + b * 11) / 100 << 16 | (r * 30 + g * 70) / 100 << 8 |
                 (r * 30 + b * 70) / 100);
}
/* TextureUtil.copyToBufferPos: the RGBA pixels a texture upload hands the driver - anaglyph colours while the option
 * is on (in a scratch buffer that lives until the next call), else rgba itself */
const uint8_t *tex_upload_pixels(const uint8_t *rgba, size_t pixels);
/* EntityRenderer.anaglyphEnable: gameSettings.anaglyph as of the frame being drawn; the block and item tints
 * (BlockModelRenderer, RenderItem.renderQuads) go through tex_anaglyph_color while it is set (render_block.c) */
extern int g_anaglyph_enable;

#endif
