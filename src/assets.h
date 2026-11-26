/* assets.h - resource manager: the default resources extracted from the vanilla client jar (<root>/resources)
 * and the asset index objects. Nothing reads a jar at run time. */
#ifndef SC_ASSETS_H
#define SC_ASSETS_H

#include <stddef.h>
#include <stdint.h>

/* root: directory containing resources/ (the default resources) and assets/ (asset index and objects). The game
 * directory is not under it: it starts as the current directory, ".", and assets_set_game_dir moves it. Returns 0
 * when resources/index.txt is missing. */
int  assets_init(const char *root);
void assets_shutdown(void);
const char *assets_root(void);
const char *assets_game_dir(void);     /* "." or --gamedir: saves, options.txt, screenshots */
void assets_set_game_dir(const char *dir);   /* --gamedir (Minecraft.gameDir) */

/* Loads a resource by ResourceLocation-style path relative to "assets/<namespace>/":
 *   assets_load("minecraft", "textures/blocks/stone.png", &len)
 * Looks in the default resources first, then the asset index (sounds, lang files other than en_us, etc.).
 * Returned buffer is malloc'd and NUL-terminated. NULL if missing. */
uint8_t *assets_load(const char *ns, const char *path, size_t *len);
int assets_exists(const char *ns, const char *path);

/* Decodes a PNG resource to RGBA8. */
uint8_t *assets_load_png(const char *ns, const char *path, int *w, int *h);
/* The same, saying whether the file was there at all (*found) when NULL comes back, which is the model loader's
 * "unable to load" against "unable to decode"; uses the image the prefetch below decoded when there is one. */
uint8_t *assets_load_png_found(const char *ns, const char *path, int *w, int *h, int *found);

/* The model loader's prefetch (assets.c): workers read the default resources' blockstates, models and block and
 * item textures ahead of models_init, which takes the copies instead of opening the files. Same bytes, same order
 * of everything on the calling thread; see the comment in assets.c. Start is a no-op while one is running. */
void assets_prefetch_models(void);
void assets_prefetch_end(void);           /* joins the workers and drops what nobody took (models_init's end) */

/* Iterates resources whose name starts with "assets/<ns>/<dir_prefix>", default resources first in the order the
 * client jar stored them, then asset index entries */
typedef void (*AssetVisitor)(void *ctx, const char *path_in_namespace);
void assets_list(const char *ns, const char *dir_prefix, AssetVisitor fn, void *ctx);

/* One-time import: extracts every entry under assets/ in the vanilla client jar (plus the default pack's icon,
 * pack.png, stored as resources/pack.png) into <root>/resources and writes resources/index.txt in the jar's order.
 * Returns 1 when every file was written. The realms library's assets follow when <root>/libraries has it. */
int assets_import_jar(const char *jar_path, const char *root);
/* the assets of <root>/libraries/com/mojang/realms/1.10.22/realms-1.10.22.jar (the "realms" domain of vanilla's
 * class path) added to resources/ and the end of index.txt; 0 when the jar is not there or a file failed */
int assets_import_realms_jar(const char *root);

/* ---- resource packs (ResourcePackRepository) ----
 * Zip files and folders with a pack.mcmeta in <gamedir>/resourcepacks. The selected packs stack over the default
 * resources for assets_load / assets_exists / assets_load_all / assets_load_mcmeta (the top pack wins); recipes,
 * advancements, loot tables and structures always come from the default resources, as 1.12 reads them from the
 * client jar. */
typedef struct AssetPackLanguage { char code[16], name[64], region[64]; int bidirectional; } AssetPackLanguage;
typedef struct AssetPack {
    char name[256];            /* file or folder name (IResourcePack.getPackName) */
    char path[1100];
    int folder;                /* FolderResourcePack, else FileResourcePack */
    int valid;                 /* pack.mcmeta was read (Entry.updateResourcePack) */
    int listed;                /* found by the last scan */
    int has_pack_section;      /* else the description reads "Invalid pack.mcmeta (or missing 'pack' section)" */
    int format;                /* pack_format (0 without a "pack" section) */
    int legacy_v2;             /* pack_format 2: LegacyV2Adapter */
    struct JVal *mcmeta;       /* the parsed pack.mcmeta */
    char domains[16][64];      /* getResourceDomains */
    int domain_count;
    AssetPackLanguage languages[32];   /* LanguageMetadataSection */
    int language_count;
    struct Zip *zip;
} AssetPack;
void assets_packs_rescan(const char *game_dir);     /* game_dir NULL: rescan the folder set before */
const char *assets_packs_dir(void);                  /* <gamedir>/resourcepacks */
int  assets_pack_count(void);                        /* repositoryEntriesAll */
AssetPack *assets_pack_at(int i);
int  assets_active_pack_count(void);                 /* the selected packs, bottom first */
AssetPack *assets_active_pack_at(int i);
void assets_set_active_packs(AssetPack *const *packs, int n);   /* bottom first; bumps assets_generation */
/* ResourcePackRepository.setResourcePackInstance / clearResourcePack: the pack a server sent. It is not a repository
 * entry (it never shows in the resource pack screen) and sits above every selected pack, as Minecraft.refreshResources
 * adds it last. path is a .zip or a folder holding pack.mcmeta; 0 means it was missing or its pack.mcmeta is unreadable. */
int  assets_set_server_pack(const char *path);
void assets_clear_server_pack(void);
AssetPack *assets_server_pack(void);                 /* NULL when no server pack is applied */
const AssetPack *assets_pack_holding(const char *ns, const char *path);   /* the selected pack a file is from, or NULL */
int  assets_generation(void);                        /* changes whenever the pack stack changes (caches compare it) */
const struct JVal *assets_pack_description(const AssetPack *pk);  /* pack.description or NULL */
uint8_t *assets_pack_icon(AssetPack *pk, int *w, int *h);       /* pack.png decoded, NULL when missing */
/* IResourceManager.getAllResources: every copy of a resource, default resources first, then the packs bottom up */
typedef void (*AssetDataVisitor)(void *ctx, const uint8_t *data, size_t len);
int  assets_load_all(const char *ns, const char *path, AssetDataVisitor fn, void *ctx);   /* returns the count */
/* the .mcmeta of a resource as FallbackResourceManager.getResource pairs it: from the top-most pack at or above the
 * pack that supplied the resource */
uint8_t *assets_load_mcmeta(const char *ns, const char *path, size_t *len);
/* an asset index object by its key ("pack.mcmeta": the default pack's metadata with its language list) */
uint8_t *assets_load_index_object(const char *key, size_t *len);

/* ---- the mod layer (mods.c) ----
 * One loader below everything else. It is asked only when neither a selected resource pack nor the default
 * resources hold assets/<ns>/<path>, so a mod can add resources but never replace a vanilla one: the client's own
 * assets always win, whatever a mod ships. The list callback does the same for assets_list, which is how a mod's
 * item models reach the atlas stitcher. Both are NULL until mods_init installs them, and stay NULL in a build
 * without Lua and in a run with no mods, where every lookup above is exactly what it was. */
typedef uint8_t *(*AssetFallback)(void *ctx, const char *ns, const char *path, size_t *len);
typedef void (*AssetFallbackList)(void *ctx, const char *ns, const char *dir_prefix, AssetVisitor fn, void *fn_ctx);
void assets_set_fallback(AssetFallback fn, AssetFallbackList list, void *ctx);

/* ---- the Forge mods' jars as resource packs (mods.c) ----
 * Under Forge every mod jar is a resource pack between the selected packs and the default resources, so what a jar
 * ships under assets/minecraft/ replaces vanilla's file or adds one vanilla lacks (a painting mod's paintings, a
 * mod's own copy of a vanilla model template). The Lua mods' layer above never does that; this one is the Forge
 * jars' only, asked after the selected packs and before the default resources (lang files excepted: those are
 * merged by the fallback). NULL with no Forge mod loaded. */
void assets_set_override(AssetFallback fn, void *ctx);

#endif
