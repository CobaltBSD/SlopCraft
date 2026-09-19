/* assets.h - resource manager: vanilla client jar + asset index objects (+ optional resource packs later). */
#ifndef SC_ASSETS_H
#define SC_ASSETS_H

#include <stddef.h>
#include <stdint.h>

/* root: directory containing libraries/, assets/ and 1.12.2/ (the game directory). */
int  assets_init(const char *root);
void assets_shutdown(void);
const char *assets_root(void);
const char *assets_game_dir(void);     /* <root>/1.12.2 : saves, options.txt, screenshots */

/* Loads a resource by ResourceLocation-style path relative to "assets/<namespace>/":
 *   assets_load("minecraft", "textures/blocks/stone.png", &len)
 * Looks in the client jar first, then the asset index (sounds, lang files other than en_us, etc.).
 * Returned buffer is malloc'd and NUL-terminated. NULL if missing. */
uint8_t *assets_load(const char *ns, const char *path, size_t *len);
/* Accepts "minecraft:textures/blocks/stone.png" or "textures/blocks/stone.png". */
uint8_t *assets_load_loc(const char *location, size_t *len);
int assets_exists(const char *ns, const char *path);

/* Decodes a PNG resource to RGBA8. */
uint8_t *assets_load_png(const char *ns, const char *path, int *w, int *h);

/* Iterates jar entries whose name starts with prefix "assets/minecraft/<dir>" */
typedef void (*AssetVisitor)(void *ctx, const char *path_in_namespace);
void assets_list(const char *ns, const char *dir_prefix, AssetVisitor fn, void *ctx);

#endif
