/* textures.h - GL texture loading for non-atlas textures (GUI, environment, font, entities). */
#ifndef SC_TEXTURES_H
#define SC_TEXTURES_H

#include <stdint.h>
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
int     assets_generation(void);   /* assets.c: changes with the resource pack stack (private caches rebuild) */

#endif
