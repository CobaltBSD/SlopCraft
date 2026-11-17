/* maps.h - filled maps (net.minecraft.world.storage.MapData / MapStorage "map" data, ItemMap, ItemEmptyMap,
 * MapColor + Block.getMapColor, RecipesMapCloning / RecipesMapExtending / RecipeBookCloning), map rendering
 * (MapItemRenderer, ItemRenderer map branches, RenderItemFrame map branch) and written books (GuiScreenBook,
 * ItemWritableBook / ItemWrittenBook, the MC|BEdit / MC|BSign server handling).
 *
 *   maps.c        MapData store (<save>/data/map_<id>.dat, idcounts.dat), exploration update, colours, crafting
 *   render_map.c  128x128 map textures, first person / item frame drawing
 *   gui_book.c    book screen and book NBT helpers
 *
 * The map store hangs on the World (World.map_store), as vanilla's World.mapStorage does, and a WorldServerMulti
 * shares the overworld's through World.derived_from - so all of a save's dimensions see one <save>/data, and the
 * store survives the World swap on a dimension change. The two halves of a split single player each keep their
 * own: the server's is the file on disk, the client's WorldClient holds whatever SPacketMaps has told it, and one
 * global store would have had them evicting each other's maps every frame. maps_free releases a World's store
 * (the callers that close a World call it). A world with an empty dir or read_only set never writes files (ids
 * are still allocated in memory). */
#ifndef SC_MAPS_H
#define SC_MAPS_H

#include "item.h"
#include "world.h"
#include "game.h"

#define ITEM_FILLED_MAP 358
#define ITEM_EMPTY_MAP 395
#define ITEM_WRITABLE_BOOK 386
#define ITEM_WRITTEN_BOOK 387
#define ITEM_PAPER 339

/* MapDecoration.Type */
enum { MAPDECO_PLAYER, MAPDECO_FRAME, MAPDECO_RED_MARKER, MAPDECO_BLUE_MARKER, MAPDECO_TARGET_X, MAPDECO_TARGET_POINT,
       MAPDECO_PLAYER_OFF_MAP, MAPDECO_PLAYER_OFF_LIMITS, MAPDECO_MANSION, MAPDECO_MONUMENT, MAPDECO_COUNT };

typedef struct MapDecoration {
    char key[64];                /* mapDecorations map key (player name, "frame-<id>", Decorations tag id) */
    int type;
    signed char x, y, rotation;
} MapDecoration;

typedef struct MapData {
    int id;                      /* map_<id> */
    int x_center, z_center;
    signed char dimension;
    unsigned char tracking_position, unlimited_tracking;
    signed char scale;           /* 0..4 */
    uint8_t colors[16384];       /* colorIndex * 4 + brightness, row-major (x + z * 128) */
    MapDecoration *decorations;  /* insertion ordered (LinkedHashMap) */
    int deco_count, deco_cap;
    int dirty;                   /* WorldSavedData.isDirty */
    unsigned version;            /* bumped whenever colors change (texture upload trigger) */
    int step;                    /* MapInfo.step of the local player */
    int has_player_info;         /* local player is in playersArrayList */
    /* render_map.c texture cache */
    unsigned gl_texture, gl_version;
    /* MapData.MapInfo per player the server serves (maps.c); NULL in single player */
    void *infos;
    /* a mod's map (g_maps_mod_data_hook): the drawing of the decorations that draw themselves, after the rest */
    void (*mod_draw)(const struct MapData *d, int in_frame);
    int mod_index;
} MapData;

/* ---- MapColor ---- */
extern const int MAP_COLOR_VALUES[64];   /* colorValue per index (0 for unused slots) */
enum { MAPCOLOR_AIR = 0, MAPCOLOR_WATER = 12 };
uint32_t map_color_argb(int color_byte);                  /* MapColor.COLORS[b/4].getMapColor(b&3), 0xAARRGGBB */
/* Block.getMapColor(state, world, pos) -> MapColor index (0..51). w may be NULL (beds then use CLOTH). */
int map_color_of_state(BState s, World *w, int x, int y, int z);

/* ---- MapData / MapStorage ---- */
void     mapdata_calculate_center(MapData *d, double x, double z, int scale);
void     mapdata_read_nbt(MapData *d, const Nbt *data);    /* readFromNBT (the "data" compound) */
Nbt     *mapdata_write_nbt(const MapData *d, const char *name); /* writeToNBT into a new compound */
MapData *mapdata_new(int id);
void     mapdata_free(MapData *d);
void     mapdata_mark_pixel(MapData *d, int x, int z);     /* MapData.updateMapData: dirty + texture version */

int      maps_unique_id(World *w);                         /* World.getUniqueDataId("map"), writes idcounts.dat */
MapData *maps_get(World *w, int id);                       /* ItemMap.loadMapData: memory or data/map_<id>.dat, else NULL */
MapData *maps_put(World *w, MapData *d);                   /* World.setData (store takes ownership, replaces same id) */
/* ItemMap.getMapData: loads, or on a non-remote world creates a new scale 3 map around spawn and rewrites st->damage */
MapData *maps_data_for_stack(World *w, ItemStack *st);
/* ItemMap.setupNewMap: returns a filled_map stack with a new id */
ItemStack maps_setup_new_map(World *w, double x, double z, int scale, int tracking, int unlimited);
void     maps_save_all(World *w);                          /* MapStorage.saveAllData (dirty maps) */
/* [entities] ItemMap.renderBiomePreviewMap and MapData.addTargetDecoration (explorer maps sold by cartographers) */
void     maps_render_biome_preview(World *w, ItemStack *st);
void     maps_add_target_decoration(ItemStack *st, int x, int z, const char *key, int type);
void     maps_free(World *w);                              /* saves, then drops all maps of this save dir (and textures) */

/* ---- ItemMap behaviour ---- */
void maps_update_map_data(World *w, Entity *viewer, MapData *d);                 /* ItemMap.updateMapData */
/* MapData.updateVisiblePlayers; frame: the EntityItemFrame st hangs in, NULL for a carried stack */
void maps_update_visible_players(World *w, Player *p, MapData *d, const ItemStack *st, const Entity *frame);
void maps_frame_removed(World *w, ItemStack *st, int frame_entity_id);   /* EntityItemFrame.removeFrameFromMap */
/* ItemMap.onUpdate for every filled map in the player's inventory (InventoryPlayer.decrementAnimations order);
 * also applies the crafted-result tags map_scale_direction / map_tracking_position (ItemMap.onCreated). */
void maps_tick_player(Player *p);
/* ItemMap.onCreated on a stack just taken from a crafting result (server side) */
void maps_on_crafted(World *w, ItemStack *st);
/* SPacketMaps (ItemMap client data) for a future multiplayer handler: deco = count * 3 bytes (type<<4|rot, x, y) */
void maps_apply_packet(World *w, int id, int scale, int tracking, const uint8_t *deco, int deco_count,
                       int min_x, int min_z, int columns, int rows, const uint8_t *data);
/* ---- the server side (MapData.MapInfo) ----
 * One per player the server serves and per map it carries: the rectangle that player has not been sent yet.
 * maps_next_packet is MapInfo.getPacket - 1 and a rectangle when an SPacketMaps is due (columns == 0 means
 * "decorations only"), 0 when nothing is owed this tick. */
int  maps_next_packet(Player *p, MapData *d, int *min_x, int *min_z, int *columns, int *rows);
void maps_forget_player(Player *p);                        /* PlayerList.playerLoggedOut */

/* ---- item hooks ---- */
/* item.c ic_right_click default: empty map (ItemEmptyMap), writable/written book. 1 SUCCESS, 0 PASS */
int item_extra_right_click(const Item *it, World *w, Entity *player, int hand);
/* crafting.c: special recipes (bookcloning, mapcloning, mapextending) checked before the JSON recipes.
 * Returns 1 if a special recipe matched (out may still be empty, like vanilla's getCraftingResult). */
int maps_crafting_match(const ItemStack *grid, int w, int h, ItemStack *out);
/* crafting.c getRemainingItems for a matched special recipe; returns 1 if handled */
int maps_crafting_remaining(const ItemStack *grid, int w, int h, ItemStack *remaining);
/* Item.addInformation for filled maps and written books. Writes up to max lines (128 bytes each), returns count. */
int maps_item_tooltip(const ItemStack *st, int advanced, char lines[][128], int max);
/* ItemWrittenBook.getItemStackDisplayName: the title, or NULL for the default name */
const char *book_display_name(const ItemStack *st);

/* ---- books (gui_book.c) ---- */
int  book_writable_valid(const Nbt *tag);                  /* ItemWritableBook.isNBTValid */
int  book_written_valid(const Nbt *tag);                   /* ItemWrittenBook.validBookTagContents */
/* NetHandlerPlayServer MC|BEdit: stores pages into the held writable book */
void book_apply_edit(ItemStack *held, const char *const *pages, int count);
/* NetHandlerPlayServer MC|BSign: turns the held writable book into a written book (pages to JSON text components) */
int  book_apply_sign(ItemStack *held, const char *const *pages, int count, const char *title, const char *author);
/* ItemWrittenBook.resolveContents for the player opening it; 1 when it resolved the pages now */
int  book_resolve(ItemStack *st, Entity *player);
void book_json_text(const char *text, char *out, size_t n);/* ITextComponent.Serializer.componentToJson(TextComponentString) */
void book_open(Player *p, int hand, int is_unsigned);      /* EntityPlayerSP.openBook -> GuiScreenBook */
Screen *screen_book(Player *p, int hand, int is_unsigned);
/* GuiScreenBook.getClickedComponentAt on a signed book's page drawn (its components cached): the text of the
 * component at x, y and its click / hover events in *ev (NULL: none); NULL for no component there */
struct NetTextEvent;
const char *book_component_at(Screen *s, int x, int y, const struct NetTextEvent **ev);
/* GuiScreenBook.drawScreen's cache of a signed book's page (cachedComponents), made again when the page turned:
 * drawScreen does it before drawing (a test without a display calls it alone) */
void book_cache(Screen *s, Game *g);

/* ---- rendering (render_map.c) ---- */
void render_map_first_person(Player *p, float partial, float pitch, float equip, float swing, const ItemStack *map);
void render_map_first_person_side(Player *p, float equip, int right_side, float swing, const ItemStack *map);
void render_map_in_frame(World *w, const ItemStack *map);
void render_map_draw(MapData *d, int in_frame);            /* MapItemRenderer.renderMap */
/* A mod's map item (an ItemMap of a Forge mod - Twilight Forest's magic and maze maps): whether an item id is one,
 * and its data on the client for a stack, which the mod's own packets filled (NULL: none yet, or not a mod's map).
 * NULL without the Forge layer. The first-person and item-frame map branches take such a stack as a filled map. */
extern int (*g_maps_mod_is_map_hook)(int item_id);
extern MapData *(*g_maps_mod_data_hook)(World *w, const ItemStack *st);
int maps_stack_is_map(const ItemStack *st);                 /* filled_map, or a mod's map item */
MapData *maps_client_data(World *w, const ItemStack *st);   /* the data a map stack shows (maps_get for filled_map) */

#endif
