/* maps.c - MapData / MapStorage, MapColor + Block.getMapColor, ItemMap / ItemEmptyMap logic, special map & book
 * crafting recipes (see maps.h). */
#include "maps.h"
#include "entity.h"
#include "gen_biome.h"   /* gen_provider_biomes, biome_get (ItemMap.renderBiomePreviewMap) */
#include "server.h"      /* server_player_name: map decorations are keyed by it */
#include "stats.h"       /* stat.useItem of the empty map and the books */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

Nbt *tile_get(World *w, int x, int y, int z);                      /* tileentity.c */
int  stack_tags_equal(const ItemStack *a, const ItemStack *b);    /* item.c */
Nbt *nbt_clone(const Nbt *t);                                     /* item.c */
void player_toss_stack(Player *p, ItemStack st, int trace);       /* gui_inventory.c: EntityPlayer.dropItem */
static void nbt_remove_child(Nbt *c, const char *name);

#define PLAYER_NAME "Player"

/* ================================================================== MapColor */
const int MAP_COLOR_VALUES[64] = {
    0, 8368696, 16247203, 0xC7C7C7, 0xFF0000, 0xA0A0FF, 0xA7A7A7, 31744, 0xFFFFFF, 10791096, 9923917, 0x707070,
    0x4040FF, 9402184, 0xFFFCF5, 14188339, 11685080, 6724056, 0xE5E533, 8375321, 15892389, 0x4C4C4C, 0x999999,
    5013401, 8339378, 3361970, 6704179, 6717235, 0x993333, 0x191919, 16445005, 6085589, 4882687, 55610, 8476209,
    0x700200, 13742497, 10441252, 9787244, 7367818, 12223780, 6780213, 10505550, 0x392923, 8874850, 0x575C5C,
    8014168, 4996700, 4993571, 5001770, 9321518, 2430480,
};

enum {
    MC_AIR, MC_GRASS, MC_SAND, MC_CLOTH, MC_TNT, MC_ICE, MC_IRON, MC_FOLIAGE, MC_SNOW, MC_CLAY, MC_DIRT, MC_STONE,
    MC_WATER, MC_WOOD, MC_QUARTZ, MC_ADOBE, MC_MAGENTA, MC_LIGHT_BLUE, MC_YELLOW, MC_LIME, MC_PINK, MC_GRAY, MC_SILVER,
    MC_CYAN, MC_PURPLE, MC_BLUE, MC_BROWN, MC_GREEN, MC_RED, MC_BLACK, MC_GOLD, MC_DIAMOND, MC_LAPIS, MC_EMERALD,
    MC_OBSIDIAN, MC_NETHERRACK, MC_WHITE_STAINED_HARDENED_CLAY /* 36..51 by dye */
};

/* MapColor.BLOCK_COLORS by EnumDyeColor metadata */
static const unsigned char DYE_MAP_COLOR[16] = {MC_SNOW, MC_ADOBE, MC_MAGENTA, MC_LIGHT_BLUE, MC_YELLOW, MC_LIME, MC_PINK,
                                                MC_GRAY, MC_SILVER, MC_CYAN, MC_PURPLE, MC_BLUE, MC_BROWN, MC_GREEN, MC_RED, MC_BLACK};
/* BlockPlanks.EnumType.getMapColor */
static const unsigned char PLANK_MAP_COLOR[6] = {MC_WOOD, MC_OBSIDIAN, MC_SAND, MC_DIRT, MC_ADOBE, MC_BROWN};

uint32_t map_color_argb(int b) {
    b &= 255;
    const int bright[4] = {180, 220, 255, 135};
    int v = MAP_COLOR_VALUES[(b >> 2) & 63];
    int k = bright[b & 3];
    int r = (v >> 16 & 255) * k / 255, g = (v >> 8 & 255) * k / 255, bl = (v & 255) * k / 255;
    return 0xFF000000u | (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)bl;
}

/* Material.getMaterialMapColor */
static int material_map_color(const Material *m) {
    if (m == &MAT_GRASS) return MC_GRASS;
    if (m == &MAT_GROUND) return MC_DIRT;
    if (m == &MAT_WOOD) return MC_WOOD;
    if (m == &MAT_ROCK || m == &MAT_PISTON) return MC_STONE;
    if (m == &MAT_IRON || m == &MAT_ANVIL) return MC_IRON;
    if (m == &MAT_WATER) return MC_WATER;
    if (m == &MAT_LAVA || m == &MAT_TNT) return MC_TNT;
    if (m == &MAT_LEAVES || m == &MAT_PLANTS || m == &MAT_VINE || m == &MAT_CORAL || m == &MAT_CACTUS ||
        m == &MAT_GOURD || m == &MAT_DRAGON_EGG) return MC_FOLIAGE;
    if (m == &MAT_SPONGE) return MC_YELLOW;
    if (m == &MAT_CLOTH || m == &MAT_CARPET || m == &MAT_WEB) return MC_CLOTH;
    if (m == &MAT_SAND) return MC_SAND;
    if (m == &MAT_ICE || m == &MAT_PACKED_ICE) return MC_ICE;
    if (m == &MAT_SNOW || m == &MAT_CRAFTED_SNOW) return MC_SNOW;
    if (m == &MAT_CLAY) return MC_CLAY;
    return MC_AIR;   /* air, fire material, circuits, glass, redstone light, portal, cake, barrier, structure void */
}

int map_color_of_state(BState s, World *w, int x, int y, int z) {
    int id;
    int meta = block_state_to_legacy(s, &id);
    switch (id) {
    /* Block(Material, MapColor) registrations and constructor colours */
    case 22: return MC_LAPIS;
    case 41: case 147: return MC_GOLD;
    case 42: return MC_IRON;
    case 45: case 108: case 116: case 115: case 214: return MC_RED;
    case 57: case 138: return MC_DIAMOND;
    case 121: case 206: case 216: return MC_SAND;
    case 133: return MC_EMERALD;
    case 137: return MC_BROWN;
    case 152: return MC_TNT;
    case 153: return MC_NETHERRACK;
    case 173: case 122: return MC_BLACK;
    case 201: case 202: case 203: case 204: case 205: return MC_MAGENTA;
    case 210: case 110: case 199: case 200: return MC_PURPLE;
    case 211: case 120: return MC_GREEN;
    case 118: case 154: return MC_STONE;
    case 170: return MC_YELLOW;
    case 84: return MC_DIRT;
    case 103: return MC_LIME;
    case 86: case 91: return MC_ADOBE;
    case 165: return MC_GRASS;
    case 88: return MC_BROWN;
    case 255: return MC_SILVER;
    /* getMapColor overrides */
    case 1: { static const unsigned char S[7] = {MC_STONE, MC_DIRT, MC_DIRT, MC_QUARTZ, MC_QUARTZ, MC_STONE, MC_STONE};
              return meta >= 0 && meta < 7 ? S[meta] : MC_STONE; }
    case 3: return meta == 2 ? MC_OBSIDIAN : MC_DIRT;
    case 5: case 125: case 126: return PLANK_MAP_COLOR[(meta & 7) % 6];
    case 12: return meta == 1 ? MC_ADOBE : MC_SAND;
    case 13: return MC_STONE;
    case 17: {   /* BlockOldLog */
        int v = meta & 3, axis = meta >> 2 & 3;
        if (axis == 0) return PLANK_MAP_COLOR[v];              /* EnumAxis.Y (meta & 12 == 0) */
        switch (v) { case 1: return MC_BROWN; case 2: return MC_QUARTZ; default: return MC_OBSIDIAN; }
    }
    case 162: {  /* BlockNewLog */
        int v = meta & 3, axis = meta >> 2 & 3;
        if (axis == 0) return PLANK_MAP_COLOR[4 + (v & 1)];
        return v == 1 ? MC_BROWN : MC_STONE;
    }
    case 43: case 44: { static const unsigned char S[8] = {MC_STONE, MC_SAND, MC_WOOD, MC_STONE, MC_RED, MC_STONE, MC_NETHERRACK, MC_QUARTZ};
                        return S[meta & 7]; }
    case 181: case 182: case 179: case 180: return MC_ADOBE;
    case 35: case 171: case 95: case 160: case 251: case 252: return DYE_MAP_COLOR[meta & 15];
    case 159: return MC_WHITE_STAINED_HARDENED_CLAY + (meta & 15);
    case 172: return MC_ADOBE;
    case 26:     /* BlockBed: FOOT part with a TileEntityBed */
        if (!(meta & 8) && w) {
            Nbt *t = tile_get(w, x, y, z);
            if (t) return DYE_MAP_COLOR[nbt_int(t, "color", 14) & 15];
        }
        return MC_CLOTH;
    case 99: case 100:
        if (meta == 10 || meta == 0) return MC_SAND;       /* STEM, ALL_INSIDE */
        if (meta == 15) return MC_CLOTH;                    /* ALL_STEM */
        return id == 99 ? MC_DIRT : MC_RED;
    case 168: return meta == 0 ? MC_CYAN : MC_DIAMOND;
    case 71: return MC_IRON;
    case 64: case 107: case 85: case 53: return MC_WOOD;
    case 193: case 183: case 188: case 134: return MC_OBSIDIAN;
    case 194: case 184: case 189: case 135: return MC_SAND;
    case 195: case 185: case 190: case 136: return MC_DIRT;
    case 196: case 187: case 192: case 163: return MC_ADOBE;
    case 197: case 186: case 191: case 164: return MC_BROWN;
    case 113: case 112: case 114: case 87: case 213: return MC_NETHERRACK;
    case 32: return MC_WOOD;
    case 51: return MC_TNT;
    case 119: case 209: case 49: return MC_BLACK;
    case 89: case 24: case 128: return MC_SAND;
    case 155: case 156: case 169: return MC_QUARTZ;
    case 67: case 109: return MC_STONE;
    default: break;
    }
    if (id >= 219 && id <= 234) return MC_AIR;                          /* shulker boxes: Material.ROCK, MapColor.AIR */
    if (id >= 235 && id <= 250) return DYE_MAP_COLOR[id - 235];          /* glazed terracotta */
    return material_map_color(bs_block(s)->material);
}

/* ================================================================== MapData */
MapData *mapdata_new(int id) {
    MapData *d = xcalloc(1, sizeof *d);
    d->id = id;
    d->tracking_position = 1;   /* field default is false, but every creation path sets it; NBT default is true */
    return d;
}

static void map_infos_free(MapData *d);

void mapdata_free(MapData *d) {
    if (!d) return;
    map_infos_free(d);
    free(d->decorations);
    free(d);
}

void mapdata_calculate_center(MapData *d, double x, double z, int scale) {
    int n2 = 128 * (1 << scale);
    int a = (int)floor((x + 64.0) / (double)n2);
    int b = (int)floor((z + 64.0) / (double)n2);
    d->x_center = a * n2 + n2 / 2 - 64;
    d->z_center = b * n2 + n2 / 2 - 64;
}

/* MapData.MapInfo: what one player has not been sent yet.  Single player has none (the local client reads the
 * MapData directly); a player the server serves gets one per map, which is the dirty rectangle SPacketMaps
 * carries and the "step" ItemMap.updateMapData scans with. */
typedef struct MapInfo {
    Player *player;
    int dirty, min_x, min_y, max_x, max_y, tick, step;
    struct MapInfo *next;
} MapInfo;

static MapInfo *map_info(MapData *d, Player *p, int create) {
    MapInfo **tail = (MapInfo **)&d->infos;
    for (MapInfo *i = d->infos; i; i = i->next) {
        if (i->player == p) return i;
        tail = &i->next;
    }
    if (!create) return NULL;
    MapInfo *i = xcalloc(1, sizeof *i);   /* playersHashMap.put + playersArrayList.add: appended */
    i->player = p;
    i->dirty = 1;
    i->max_x = i->max_y = 127;
    *tail = i;
    return i;
}

static void map_infos_free(MapData *d) {
    MapInfo *i = d->infos;
    while (i) { MapInfo *next = i->next; free(i); i = next; }
    d->infos = NULL;
}

/* MapData.MapInfo.update(x, z): the rectangle each watcher is owed grows to cover the pixel that changed */
void mapdata_mark_pixel(MapData *d, int x, int z) {
    d->dirty = 1;
    d->version++;
    for (MapInfo *i = d->infos; i; i = i->next) {
        if (i->dirty) {
            if (x < i->min_x) i->min_x = x;
            if (z < i->min_y) i->min_y = z;
            if (x > i->max_x) i->max_x = x;
            if (z > i->max_y) i->max_y = z;
        } else {
            i->dirty = 1;
            i->min_x = i->max_x = x;
            i->min_y = i->max_y = z;
        }
    }
}

/* MapData.MapInfo.getPacket: the whole dirty rectangle the first time, then decorations only every fifth tick */
int maps_next_packet(Player *p, MapData *d, int *min_x, int *min_z, int *columns, int *rows) {
    MapInfo *i = map_info(d, p, 1);
    if (i->dirty) {
        i->dirty = 0;
        *min_x = i->min_x;
        *min_z = i->min_y;
        *columns = i->max_x + 1 - i->min_x;
        *rows = i->max_y + 1 - i->min_y;
        if (*columns <= 0 || *rows <= 0) { *columns = *rows = 0; }
        return 1;
    }
    if (i->tick++ % 5 == 0) {
        *min_x = *min_z = *columns = *rows = 0;
        return 1;
    }
    return 0;
}

void mapdata_read_nbt(MapData *d, const Nbt *t) {
    d->dimension = (signed char)nbt_int(t, "dimension", 0);
    d->x_center = (int)nbt_int(t, "xCenter", 0);
    d->z_center = (int)nbt_int(t, "zCenter", 0);
    d->scale = (signed char)clampi((signed char)nbt_int(t, "scale", 0), 0, 4);
    Nbt *tp = nbt_get(t, "trackingPosition");
    d->tracking_position = tp && tp->type == TAG_BYTE ? tp->v.i != 0 : 1;
    d->unlimited_tracking = nbt_int(t, "unlimitedTracking", 0) != 0;
    int wd = (short)nbt_int(t, "width", 0), ht = (short)nbt_int(t, "height", 0);
    Nbt *c = nbt_get(t, "colors");
    const uint8_t *src = c && c->type == TAG_BYTE_ARRAY ? c->bytes : NULL;
    int len = src ? c->count : 0;
    memset(d->colors, 0, sizeof d->colors);
    if (wd == 128 && ht == 128) {
        if (src) memcpy(d->colors, src, (size_t)(len < 16384 ? len : 16384));
    } else {
        int ox = (128 - wd) / 2, oz = (128 - ht) / 2;
        for (int i = 0; i < ht; i++) {
            int zz = i + oz;
            if (zz < 0 || zz >= 128) continue;   /* vanilla's check is a no-op (&&); out-of-range rows would throw */
            for (int j = 0; j < wd; j++) {
                int xx = j + ox;
                if (xx < 0 || xx >= 128) continue;
                int k = j + i * wd;
                if (k >= 0 && k < len) d->colors[xx + zz * 128] = src[k];
            }
        }
    }
    d->version++;
}

Nbt *mapdata_write_nbt(const MapData *d, const char *name) {
    Nbt *t = nbt_new(TAG_COMPOUND, name);
    nbt_set_int(t, TAG_BYTE, "dimension", d->dimension);
    nbt_set_int(t, TAG_INT, "xCenter", d->x_center);
    nbt_set_int(t, TAG_INT, "zCenter", d->z_center);
    nbt_set_int(t, TAG_BYTE, "scale", d->scale);
    nbt_set_int(t, TAG_SHORT, "width", 128);
    nbt_set_int(t, TAG_SHORT, "height", 128);
    Nbt *c = nbt_new(TAG_BYTE_ARRAY, "colors");
    c->bytes = xmalloc(16384 + 1);
    memcpy(c->bytes, d->colors, 16384);
    c->count = 16384;
    nbt_add(t, c);
    nbt_set_int(t, TAG_BYTE, "trackingPosition", d->tracking_position ? 1 : 0);
    nbt_set_int(t, TAG_BYTE, "unlimitedTracking", d->unlimited_tracking ? 1 : 0);
    return t;
}

static void deco_remove(MapData *d, const char *key) {
    for (int i = 0; i < d->deco_count; i++) {
        if (strcmp(d->decorations[i].key, key)) continue;
        memmove(d->decorations + i, d->decorations + i + 1, sizeof *d->decorations * (size_t)(d->deco_count - i - 1));
        d->deco_count--;
        return;
    }
}

static MapDecoration *deco_find(MapData *d, const char *key) {
    for (int i = 0; i < d->deco_count; i++) if (!strcmp(d->decorations[i].key, key)) return &d->decorations[i];
    return NULL;
}

static void deco_put(MapData *d, const char *key, int type, int x, int y, int rot) {
    MapDecoration *m = deco_find(d, key);   /* LinkedHashMap.put keeps the original insertion position */
    if (!m) {
        if (d->deco_count == d->deco_cap) {
            d->deco_cap = d->deco_cap ? d->deco_cap * 2 : 4;
            d->decorations = xrealloc(d->decorations, sizeof *d->decorations * (size_t)d->deco_cap);
        }
        m = &d->decorations[d->deco_count++];
        memset(m, 0, sizeof *m);
        snprintf(m->key, sizeof m->key, "%s", key);
    }
    m->type = type;
    m->x = (signed char)x; m->y = (signed char)y; m->rotation = (signed char)rot;
}

/* Java (byte)(double) */
static int jbyte(double v) {
    int i;
    if (v != v) i = 0;
    else if (v >= 2147483647.0) i = 2147483647;
    else if (v <= -2147483648.0) i = (int)(-2147483647 - 1);
    else i = (int)v;
    return (signed char)(uint8_t)(i & 255);
}

/* MapData.updateDecorations */
static void update_decorations(MapData *d, int type, World *w, const char *key, double x, double z, double rot) {
    int n = 1 << d->scale;
    float f = (float)(x - (double)d->x_center) / (float)n;
    float f2 = (float)(z - (double)d->z_center) / (float)n;
    int bx = jbyte((double)(f * 2.0f) + 0.5);
    int bz = jbyte((double)(f2 * 2.0f) + 0.5);
    int by;
    if (f >= -63.0f && f2 >= -63.0f && f <= 63.0f && f2 <= 63.0f) {
        rot += rot < 0.0 ? -8.0 : 8.0;
        by = jbyte(rot * 16.0 / 360.0);
        if (d->dimension < 0) {
            int n3 = (int)((w ? w->info.world_time : 0) / 10);
            uint32_t v = (uint32_t)n3 * (uint32_t)n3 * 34187121u + (uint32_t)n3 * 121u;
            by = (int)(v >> 15 & 15);
        }
    } else if (type == MAPDECO_PLAYER) {
        if (fabsf(f) < 320.0f && fabsf(f2) < 320.0f) type = MAPDECO_PLAYER_OFF_MAP;
        else if (d->unlimited_tracking) type = MAPDECO_PLAYER_OFF_LIMITS;
        else { deco_remove(d, key); return; }
        by = 0;
        if (f <= -63.0f) bx = -128;
        if (f2 <= -63.0f) bz = -128;
        if (f >= 63.0f) bx = 127;
        if (f2 >= 63.0f) bz = 127;
    } else {
        deco_remove(d, key);
        return;
    }
    deco_put(d, key, type, bx, bz, by);
}

/* ================================================================== MapStorage */
typedef struct {
    char dir[1024];
    int bound, writable;
    MapData **maps;
    int count, cap;
    Nbt *idcounts;              /* compound of shorts */
} MapStore;
/* MapStorage. Vanilla hangs one on each World (World.mapStorage, from the SaveHandler), and WorldServerMulti is
 * handed the overworld's, so a save has exactly one on the server side. A split single player, though, has two
 * Worlds in this process - the server's WorldServer and the client's WorldClient - and they must not share a
 * store: the client's copy of a map is whatever SPacketMaps has told it, the server's is the file on disk. So the
 * store hangs on the World (World.map_store, freed by maps_free) and store_bind points g_store at it. */
static MapStore g_store_none;                   /* w == NULL: a scratch store bound to no directory */
static __thread MapStore *g_store_cur = &g_store_none;   /* per thread: the client's and the server's binds */
#define g_store (*g_store_cur)

void (*g_maps_texture_free)(unsigned gl_texture);   /* set by render_map.c */

static void store_path(const char *name, char *out, size_t n) { snprintf(out, n, "%s/data/%s.dat", g_store.dir, name); }

/* the store a World reads and writes, if it has one. WorldServerMulti shares the overworld's (its derived_from),
 * as vanilla does, so the Nether and the End see the same maps as the save they belong to. */
static MapStore *store_of(World *w, int create) {
    if (!w) return &g_store_none;
    World *root = w;
    while (root->derived_from) root = root->derived_from;
    if (!root->map_store && create) root->map_store = xcalloc(1, sizeof(MapStore));
    return (MapStore *)root->map_store;
}

/* a player logging out takes its MapInfos with it (PlayerList.playerLoggedOut) */
void maps_forget_player(Player *p) {
    MapStore *st = store_of(p ? p->e.world : NULL, 0);
    if (!st) return;
    for (int k = 0; k < st->count; k++) {
        MapData *d = st->maps[k];
        for (MapInfo **q = (MapInfo **)&d->infos; *q;) {
            if ((*q)->player == p) { MapInfo *dead = *q; *q = dead->next; free(dead); }
            else q = &(*q)->next;
        }
    }
}

static void store_drop(void) {
    for (int i = 0; i < g_store.count; i++) {
        if (g_store.maps[i]->gl_texture && g_maps_texture_free) g_maps_texture_free(g_store.maps[i]->gl_texture);
        mapdata_free(g_store.maps[i]);
    }
    free(g_store.maps);
    nbt_free(g_store.idcounts);
    memset(&g_store, 0, sizeof g_store);
}

static void save_map(MapData *d) {
    if (!g_store.writable) return;
    char path[1200];
    snprintf(path, sizeof path, "%s/data", g_store.dir);
    dir_create(path);
    char name[32];
    snprintf(name, sizeof name, "map_%d", d->id);
    store_path(name, path, sizeof path);
    Nbt *root = nbt_new(TAG_COMPOUND, "");
    nbt_add(root, mapdata_write_nbt(d, "data"));
    if (!nbt_save_gzip(path, root)) log_warn("maps: could not write %s", path);
    nbt_free(root);
}

static void store_save_dirty(void) {
    for (int i = 0; i < g_store.count; i++) {
        if (!g_store.maps[i]->dirty) continue;
        save_map(g_store.maps[i]);
        g_store.maps[i]->dirty = 0;
    }
}

static void store_bind(World *w) {
    World *root = w;
    while (root && root->derived_from) root = root->derived_from;
    const char *dir = root ? root->dir : "";
    g_store_cur = store_of(w, 1);
    if (!g_store.bound) {
        snprintf(g_store.dir, sizeof g_store.dir, "%s", dir);
        g_store.bound = 1;
        g_store.idcounts = nbt_new(TAG_COMPOUND, "");
        if (dir[0]) {   /* MapStorage.loadIdCounts: uncompressed NBT */
            char path[1200];
            store_path("idcounts", path, sizeof path);
            size_t len;
            uint8_t *raw = file_read(path, &len);
            Nbt *t = raw ? nbt_parse(raw, len) : NULL;
            free(raw);
            if (t && t->type == TAG_COMPOUND) {
                for (int i = 0; i < t->count; i++)
                    if (t->children[i]->type == TAG_SHORT && t->children[i]->name)
                        nbt_set_int(g_store.idcounts, TAG_SHORT, t->children[i]->name, t->children[i]->v.i);
            }
            nbt_free(t);
        }
    }
    g_store.writable = dir[0] && w && !w->read_only && !w->is_remote;
}

int maps_unique_id(World *w) {
    store_bind(w);
    Nbt *s = nbt_get(g_store.idcounts, "map");
    short v = s && s->type == TAG_SHORT ? (short)(s->v.i + 1) : 0;
    nbt_set_int(g_store.idcounts, TAG_SHORT, "map", v);
    if (g_store.writable) {
        char path[1200];
        snprintf(path, sizeof path, "%s/data", g_store.dir);
        dir_create(path);
        store_path("idcounts", path, sizeof path);
        size_t len;
        uint8_t *raw = nbt_serialize(g_store.idcounts, &len);
        if (!raw || !file_write(path, raw, len)) log_warn("maps: could not write %s", path);
        free(raw);
    }
    return v;
}

static MapData *store_find(int id) {
    for (int i = 0; i < g_store.count; i++) if (g_store.maps[i]->id == id) return g_store.maps[i];
    return NULL;
}

MapData *maps_put(World *w, MapData *d) {
    store_bind(w);
    for (int i = 0; i < g_store.count; i++) {
        if (g_store.maps[i]->id != d->id || g_store.maps[i] == d) continue;
        MapData *old = g_store.maps[i];
        if (old->gl_texture && g_maps_texture_free) g_maps_texture_free(old->gl_texture);
        mapdata_free(old);
        memmove(g_store.maps + i, g_store.maps + i + 1, sizeof *g_store.maps * (size_t)(g_store.count - i - 1));
        g_store.count--;
        break;
    }
    if (store_find(d->id) == d) return d;
    if (g_store.count == g_store.cap) {
        g_store.cap = g_store.cap ? g_store.cap * 2 : 16;
        g_store.maps = xrealloc(g_store.maps, sizeof *g_store.maps * (size_t)g_store.cap);
    }
    g_store.maps[g_store.count++] = d;
    return d;
}

MapData *maps_get(World *w, int id) {
    store_bind(w);
    MapData *d = store_find(id);
    if (d || !g_store.dir[0]) return d;
    char name[32], path[1200];
    snprintf(name, sizeof name, "map_%d", id);
    store_path(name, path, sizeof path);
    if (!file_exists(path)) return NULL;
    Nbt *root = nbt_load_gzip(path);
    d = mapdata_new(id);
    if (root) {
        Nbt *data = nbt_get(root, "data");
        Nbt *empty = data ? NULL : nbt_new(TAG_COMPOUND, "data");   /* getCompoundTag("data") of a missing tag */
        mapdata_read_nbt(d, data ? data : empty);
        nbt_free(empty);
    } else {
        log_warn("maps: unreadable %s", path);
    }
    nbt_free(root);
    return maps_put(w, d);
}

MapData *maps_data_for_stack(World *w, ItemStack *st) {
    MapData *d = maps_get(w, st->damage);
    if (d || !w || w->is_remote) return d;
    st->damage = maps_unique_id(w);
    d = mapdata_new(st->damage);
    d->scale = 3;
    mapdata_calculate_center(d, (double)w->info.spawn_x, (double)w->info.spawn_z, d->scale);
    d->dimension = (signed char)w->dimension;
    d->dirty = 1;
    return maps_put(w, d);
}

ItemStack maps_setup_new_map(World *w, double x, double z, int scale, int tracking, int unlimited) {
    ItemStack st = stack_make(ITEM_FILLED_MAP, 1, maps_unique_id(w));
    MapData *d = mapdata_new(st.damage);
    d->scale = (signed char)scale;
    mapdata_calculate_center(d, x, z, d->scale);
    d->dimension = (signed char)w->dimension;
    d->tracking_position = tracking != 0;
    d->unlimited_tracking = unlimited != 0;
    d->dirty = 1;
    maps_put(w, d);
    return st;
}

/* [entities] ItemMap.renderBiomePreviewMap (EntityVillager.TreasureMapForEmeralds): paints the explorer map from the
 * biome provider at full resolution (BiomeProvider.getBiomes, uncached): water biomes (base height < 0) get ADOBE
 * stripes near the shore, land next to water a BROWN outline; everything else stays unexplored. */
void maps_render_biome_preview(World *w, ItemStack *st) {
    if (!w || !st || st->id != ITEM_FILLED_MAP || !w->generator) return;
    MapData *d = maps_data_for_stack(w, st);
    if (!d || w->dimension != d->dimension) return;
    int n = 1 << d->scale, n2 = d->x_center, n3 = d->z_center, size = 128 * n;
    int *b = xmalloc(sizeof(int) * (size_t)size * (size_t)size);
    gen_provider_biomes(w->generator, (n2 / n - 64) * n, (n3 / n - 64) * n, size, size, b);
    gen_biomes_init();
    #define BH(ix, jz) (biome_get(b[(ix) * n + (jz) * n * 128 * n]) ? biome_get(b[(ix) * n + (jz) * n * 128 * n])->base_height : 0.0f)
    for (int i = 0; i < 128; ++i) {
        for (int j = 0; j < 128; ++j) {
            int color = MC_AIR, shade = 3, n7 = 8;
            if (i > 0 && j > 0 && i < 127 && j < 127) {
                if (BH(i - 1, j - 1) >= 0.0f) --n7;
                if (BH(i - 1, j + 1) >= 0.0f) --n7;
                if (BH(i - 1, j) >= 0.0f) --n7;
                if (BH(i + 1, j - 1) >= 0.0f) --n7;
                if (BH(i + 1, j + 1) >= 0.0f) --n7;
                if (BH(i + 1, j) >= 0.0f) --n7;
                if (BH(i, j - 1) >= 0.0f) --n7;
                if (BH(i, j + 1) >= 0.0f) --n7;
                if (BH(i, j) < 0.0f) {
                    color = MC_ADOBE;
                    if (n7 > 7 && j % 2 == 0) {
                        shade = (i + (int)(mh_sin((float)j + 0.0f) * 7.0f)) / 8 % 5;
                        if (shade == 3) shade = 1;
                        else if (shade == 4) shade = 0;
                    } else if (n7 > 7) {
                        color = MC_AIR;
                    } else if (n7 > 5) {
                        shade = 1;
                    } else if (n7 > 3) {
                        shade = 0;
                    } else if (n7 > 1) {
                        shade = 0;
                    }
                } else if (n7 > 0) {
                    color = MC_BROWN;
                    shade = n7 > 3 ? 1 : 3;
                }
            }
            if (color == MC_AIR) continue;
            d->colors[i + j * 128] = (uint8_t)(color * 4 + shade);
            mapdata_mark_pixel(d, i, j);
        }
    }
    #undef BH
    free(b);
}

/* [entities] MapData.addTargetDecoration: appends {type, id, x, z, rot 180} to the stack's "Decorations" list and, for
 * the mansion / monument icons, sets display.MapColor (the item tint) */
void maps_add_target_decoration(ItemStack *st, int x, int z, const char *key, int type) {
    if (!st->tag) st->tag = nbt_new(TAG_COMPOUND, "tag");
    Nbt *list = nbt_get(st->tag, "Decorations");
    if (!list || list->type != TAG_LIST) {
        if (list) nbt_remove_child(st->tag, "Decorations");
        list = nbt_new(TAG_LIST, "Decorations");
        list->list_type = TAG_COMPOUND;
        nbt_add(st->tag, list);
    }
    Nbt *c = nbt_new(TAG_COMPOUND, NULL);
    nbt_set_int(c, TAG_BYTE, "type", type);
    nbt_set_string(c, "id", key);
    nbt_set_double(c, TAG_DOUBLE, "x", (double)x);
    nbt_set_double(c, TAG_DOUBLE, "z", (double)z);
    nbt_set_double(c, TAG_DOUBLE, "rot", 180.0);
    nbt_add(list, c);
    int color = type == MAPDECO_MANSION ? 5393476 : type == MAPDECO_MONUMENT ? 3830373 : -1;
    if (color >= 0) {
        Nbt *disp = nbt_get(st->tag, "display");
        if (!disp || disp->type != TAG_COMPOUND) {
            if (disp) nbt_remove_child(st->tag, "display");
            disp = nbt_new(TAG_COMPOUND, "display");
            nbt_add(st->tag, disp);
        }
        nbt_set_int(disp, TAG_INT, "MapColor", color);
    }
}

void maps_save_all(World *w) {
    MapStore *st = w ? store_of(w, 0) : NULL;
    if (!st || !st->bound) return;
    MapStore *prev = g_store_cur;
    g_store_cur = st;
    g_store.writable = st->dir[0] && !w->read_only && !w->is_remote;
    store_save_dirty();
    g_store_cur = prev;
}

void maps_free(World *w) {
    /* a WorldServerMulti only borrows the overworld's MapStorage, so closing one must not take it away */
    if (!w || w->derived_from) return;
    MapStore *st = store_of(w, 0);
    if (!st) return;
    maps_save_all(w);
    g_store_cur = st;
    store_drop();
    w->map_store = NULL;
    free(st);
    g_store_cur = &g_store_none;
}

/* ================================================================== ItemMap.updateMapData */
static int is_liquid(BState s) { return bs_block(s)->material->liquid; }

void maps_update_map_data(World *w, Entity *viewer, MapData *d) {
    if (!w || !viewer || w->dimension != d->dimension || viewer->kind != ENT_PLAYER) return;
    int n = 1 << d->scale;
    int xc = d->x_center, zc = d->z_center;
    int n4 = floor_i(viewer->posX - (double)xc) / n + 64;
    int n5 = floor_i(viewer->posZ - (double)zc) / n + 64;
    int n6 = 128 / n;
    int nether = w->dimension == -1;
    if (nether) n6 /= 2;
    d->has_player_info = 1;
    ++d->step;
    int bl = 0;
    for (int i = n4 - n6 + 1; i < n4 + n6; ++i) {
        if ((i & 15) != (d->step & 15) && !bl) continue;
        bl = 0;
        double dprev = 0.0;
        for (int j = n5 - n6 - 1; j < n5 + n6; ++j) {
            if (i < 0 || j < -1 || i >= 128 || j >= 128) continue;
            int n9 = i - n4, n10 = j - n5;
            int bl2 = n9 * n9 + n10 * n10 > (n6 - 2) * (n6 - 2);
            int n11 = (xc / n + i - 64) * n;
            int n12 = (zc / n + j - 64) * n;
            /* World.getChunk: a server world loads the chunk, or generates and populates it (ChunkProviderServer.provideChunk);
             * a world without a generator has only what it was sent (ChunkEmpty is skipped) */
            Chunk *c = w->generator ? world_get_chunk(w, n11 >> 4, n12 >> 4) : world_get_chunk_if_loaded(w, n11 >> 4, n12 >> 4);
            if (!c) continue;
            /* multiset of map colours with counts, first-inserted wins ties */
            int counts[64] = {0};
            unsigned char order[64];
            int norder = 0;
            #define ADD_COLOR(col, k) do { int c_ = (col); if (!counts[c_]) order[norder++] = (unsigned char)c_; counts[c_] += (k); } while (0)
            int n15 = 0;
            double d2 = 0.0;
            if (nether) {
                int n16 = n11 + n12 * 231871;
                n16 = (int)((uint32_t)n16 * (uint32_t)n16 * 31287121u + (uint32_t)n16 * 11u);
                if ((n16 >> 20 & 1) == 0) ADD_COLOR(MC_DIRT, 10);
                else ADD_COLOR(MC_STONE, 100);
                d2 = 100.0;
            } else {
                for (int k = 0; k < n; ++k) {
                    for (int m = 0; m < n; ++m) {
                        int bx = n11 + k, bz = n12 + m;
                        int n17 = c->height_map[((bz & 15) << 4) | (bx & 15)] + 1;
                        BState s = BS_AIR;
                        int col;
                        if (n17 > 1) {
                            do {
                                s = world_get_state(w, bx, --n17, bz);
                                col = map_color_of_state(s, w, bx, n17, bz);
                            } while (col == MC_AIR && n17 > 0);
                            if (n17 > 0 && is_liquid(s)) {
                                int n7 = n17 - 1;
                                BState s2;
                                do {
                                    s2 = world_get_state(w, bx, n7--, bz);
                                    ++n15;
                                } while (n7 > 0 && is_liquid(s2));
                            }
                        } else {
                            col = MC_STONE;   /* Blocks.BEDROCK: Material.ROCK */
                        }
                        d2 += (double)n17 / (double)(n * n);
                        ADD_COLOR(col, 1);
                    }
                }
            }
            #undef ADD_COLOR
            n15 /= n * n;
            double d3 = (d2 - dprev) * 4.0 / (double)(n + 4) + ((double)((i + j) & 1) - 0.5) * 0.4;
            int shade = 1;
            if (d3 > 0.6) shade = 2;
            if (d3 < -0.6) shade = 0;
            int best = MC_AIR, best_count = 0;
            for (int k = 0; k < norder; k++)
                if (counts[order[k]] > best_count) { best = order[k]; best_count = counts[order[k]]; }
            if (best == MC_WATER) {
                d3 = (double)n15 * 0.1 + (double)((i + j) & 1) * 0.2;
                shade = 1;
                if (d3 < 0.5) shade = 2;
                if (d3 > 0.9) shade = 0;
            }
            dprev = d2;
            if (j < 0 || n9 * n9 + n10 * n10 >= n6 * n6 || (bl2 && ((i + j) & 1) == 0)) continue;
            uint8_t nc = (uint8_t)(best * 4 + shade);
            if (d->colors[i + j * 128] == nc) continue;
            d->colors[i + j * 128] = nc;
            mapdata_mark_pixel(d, i, j);
            bl = 1;
        }
    }
}

/* ================================================================== MapData.updateVisiblePlayers / ItemMap.onUpdate */
static int stack_equal_exact(const ItemStack *a, const ItemStack *b) {
    return a->id == b->id && a->damage == b->damage && stack_tags_equal(a, b);
}

static int player_has_stack(Player *p, const ItemStack *st) {   /* InventoryPlayer.hasItemStack */
    for (int i = 0; i < INV_MAIN; i++) if (!stack_empty(&p->main[i]) && stack_equal_exact(&p->main[i], st)) return 1;
    for (int i = 0; i < INV_ARMOR; i++) if (!stack_empty(&p->armor[i]) && stack_equal_exact(&p->armor[i], st)) return 1;
    return !stack_empty(&p->offhand) && stack_equal_exact(&p->offhand, st);
}


static const char *player_key(Player *p) {
    /* the decoration key is the player's own name (MapData.mapDecorations is keyed by it), so two players
     * carrying the same map each get their own marker rather than moving one another's */
    const char *key = server_player_name(&p->e);
    return key ? key : PLAYER_NAME;
}

/* MapData.updateVisiblePlayers(player, mapStack): the player gets a MapInfo; every player of the list that is alive
 * and carries the stack (or, for a framed stack, every one) keeps it and - for a carried stack, in the map's
 * dimension, with tracking on - has its marker moved, the rest are dropped; a framed stack adds the green
 * "frame-<entity id>" marker at the frame's block, turned by its facing. frame is the EntityItemFrame the stack
 * hangs in (ItemStack.isOnItemFrame), NULL for a carried one. */
void maps_update_visible_players(World *w, Player *p, MapData *d, const ItemStack *st, const Entity *frame) {
    map_info(d, p, 1);
    if (!player_has_stack(p, st)) deco_remove(d, player_key(p));
    for (MapInfo **q = (MapInfo **)&d->infos; *q;) {
        MapInfo *i = *q;
        Player *o = i->player;
        if (!o->e.isDead && (player_has_stack(o, st) || frame)) {
            if (!frame && o->e.world && o->e.world->dimension == d->dimension && d->tracking_position)
                update_decorations(d, MAPDECO_PLAYER, o->e.world, player_key(o), o->e.posX, o->e.posZ, (double)o->e.rotationYaw);
            q = &i->next;
        } else {
            *q = i->next;
            free(i);
        }
    }
    d->has_player_info = map_info(d, p, 0) != NULL;
    if (frame && d->tracking_position) {
        char key[32];
        int face = entity_get_int(frame, "hanging.facing", FACE_SOUTH);
        int h = face == FACE_SOUTH ? 0 : face == FACE_WEST ? 1 : face == FACE_NORTH ? 2 : 3;   /* getHorizontalIndex */
        snprintf(key, sizeof key, "frame-%d", frame->id);
        update_decorations(d, MAPDECO_FRAME, w, key, (double)entity_get_int(frame, "hanging.x", 0),
                           (double)entity_get_int(frame, "hanging.z", 0), (double)(h * 90));
    }
    Nbt *list = st->tag ? nbt_get(st->tag, "Decorations") : NULL;
    if (list && list->type == TAG_LIST) {
        for (int i = 0; i < list->count; i++) {
            Nbt *c = list->children[i];
            if (c->type != TAG_COMPOUND) continue;
            const char *key = nbt_string(c, "id", "");
            if (deco_find(d, key)) continue;
            int type = clampi((signed char)nbt_int(c, "type", 0), 0, MAPDECO_COUNT - 1);
            update_decorations(d, type, w, key, nbt_double(c, "x", 0), nbt_double(c, "z", 0), nbt_double(c, "rot", 0));
        }
    }
}

static void nbt_remove_child(Nbt *c, const char *name) {
    if (!c || c->type != TAG_COMPOUND) return;
    for (int i = 0; i < c->count; i++) {
        if (!c->children[i]->name || strcmp(c->children[i]->name, name)) continue;
        nbt_free(c->children[i]);
        memmove(c->children + i, c->children + i + 1, sizeof(Nbt *) * (size_t)(c->count - i - 1));
        c->count--;
        return;
    }
}

static int is_numeric_tag(const Nbt *t) { return t && t->type >= TAG_BYTE && t->type <= TAG_DOUBLE; }

/* ItemMap.onCreated (ItemStack.onCrafting, when the crafted map is taken): map_scale_direction scales it, else
 * map_tracking_position turns tracking on; either way a new map id */
void maps_on_crafted(World *w, ItemStack *st) {
    if (!w || w->is_remote || stack_empty(st) || st->id != ITEM_FILLED_MAP || !st->tag) return;
    Nbt *dir = nbt_get(st->tag, "map_scale_direction");
    if (is_numeric_tag(dir)) {
        int n = dir->type >= TAG_FLOAT ? floor_i(dir->v.d) : (int)dir->v.i;   /* getInteger: floor of a float */
        MapData *old = maps_data_for_stack(w, st);   /* ItemMap.scaleMap */
        st->damage = maps_unique_id(w);
        if (old) {
            MapData *d = mapdata_new(st->damage);
            d->scale = (signed char)clampi(old->scale + n, 0, 4);
            d->tracking_position = old->tracking_position;
            mapdata_calculate_center(d, (double)old->x_center, (double)old->z_center, d->scale);
            d->dimension = old->dimension;
            d->dirty = 1;
            maps_put(w, d);
        }
        nbt_remove_child(st->tag, "map_scale_direction");
    } else if (nbt_int(st->tag, "map_tracking_position", 0)) {
        MapData *old = maps_data_for_stack(w, st);   /* ItemMap.enableMapTracking */
        st->damage = maps_unique_id(w);
        MapData *d = mapdata_new(st->damage);
        d->tracking_position = 1;
        if (old) {
            d->x_center = old->x_center;
            d->z_center = old->z_center;
            d->scale = old->scale;
            d->dimension = old->dimension;
            d->dirty = 1;
            maps_put(w, d);
        } else {
            mapdata_free(d);
        }
        nbt_remove_child(st->tag, "map_tracking_position");
    }
}

/* ItemMap.onUpdate */
static void map_on_update(World *w, Player *p, ItemStack *st, int selected) {
    MapData *d = maps_data_for_stack(w, st);
    if (!d) return;
    maps_update_visible_players(w, p, d, st, NULL);
    if (selected || st == &p->offhand) maps_update_map_data(w, &p->e, d);
}

/* EntityItemFrame.removeFrameFromMap: the frame's marker leaves the map */
void maps_frame_removed(World *w, ItemStack *st, int frame_entity_id) {
    if (!w || w->is_remote || stack_empty(st) || st->id != ITEM_FILLED_MAP) return;
    MapData *d = maps_data_for_stack(w, st);
    char key[32];
    snprintf(key, sizeof key, "frame-%d", frame_entity_id);
    if (d) deco_remove(d, key);
}

void maps_tick_player(Player *p) {
    World *w = p ? p->e.world : NULL;
    if (!w || w->is_remote) return;
    for (int i = 0; i < INV_MAIN; i++)
        if (!stack_empty(&p->main[i]) && p->main[i].id == ITEM_FILLED_MAP) map_on_update(w, p, &p->main[i], p->current_item == i);
    for (int i = 0; i < INV_ARMOR; i++)
        if (!stack_empty(&p->armor[i]) && p->armor[i].id == ITEM_FILLED_MAP) map_on_update(w, p, &p->armor[i], p->current_item == i);
    if (!stack_empty(&p->offhand) && p->offhand.id == ITEM_FILLED_MAP) map_on_update(w, p, &p->offhand, p->current_item == 0);
}

void maps_apply_packet(World *w, int id, int scale, int tracking, const uint8_t *deco, int deco_count,
                       int min_x, int min_z, int columns, int rows, const uint8_t *data) {
    MapData *d = maps_get(w, id);
    if (!d) d = maps_put(w, mapdata_new(id));
    d->scale = (signed char)scale;
    d->tracking_position = tracking != 0;
    d->deco_count = 0;
    for (int i = 0; i < deco_count; i++) {
        char key[32];
        snprintf(key, sizeof key, "icon-%d", i);
        deco_put(d, key, deco[i * 3] >> 4 & 15, (signed char)deco[i * 3 + 1], (signed char)deco[i * 3 + 2], deco[i * 3] & 15);
    }
    for (int i = 0; i < columns; i++)
        for (int j = 0; j < rows; j++) {
            int x = min_x + i, z = min_z + j;
            if (x >= 0 && z >= 0 && x < 128 && z < 128) d->colors[x + z * 128] = data[i + j * columns];
        }
    if (columns > 0 && rows > 0) d->version++;
}

/* ================================================================== item hooks */
void book_open(Player *p, int hand, int is_unsigned);   /* gui_book.c */
void sv_send_open_book(ServerPlayer *sp, int hand, int resolved_main);   /* server_send.c */

int item_extra_right_click(const Item *it, World *w, Entity *player, int hand) {
    if (!it || !player || player->kind != ENT_PLAYER || !player->player) return 0;
    Player *p = player->player;
    ItemStack *held = hand ? &p->offhand : &p->main[p->current_item];
    switch (it->id) {
    case ITEM_EMPTY_MAP: {   /* ItemEmptyMap.onItemRightClick */
        if (w->is_remote) return 1;
        ItemStack map = maps_setup_new_map(w, player->posX, player->posZ, 0, 1, 0);
        held->count--;
        if (held->count <= 0) {
            stack_free(held);
            *held = map;
            return 1;
        }
        ItemStack copy = stack_copy(&map);
        if (!player_add_item(p, &copy) || copy.count > 0) player_toss_stack(p, map, 0);
        else stack_free(&map);
        stack_free(&copy);
        /* counted only here: the last empty map turned into the filled one returned before addStat */
        stat_use_item(player, ITEM_EMPTY_MAP);
        return 1;
    }
    case ITEM_WRITABLE_BOOK: {
        /* EntityPlayer.openBook: EntityPlayerSP shows the editor; EntityPlayerMP does nothing for a writable book */
        ServerPlayer *sp = w->is_remote ? NULL : sv_player_of(player);
        if (!sp) book_open(p, hand, 1);
        stat_use_item(player, ITEM_WRITABLE_BOOK);
        return 1;
    }
    case ITEM_WRITTEN_BOOK: {
        /* ItemWrittenBook.onItemRightClick: the server resolves the pages and EntityPlayerMP.openBook sends MC|BOpen,
         * which is what opens the screen on the client (EntityPlayerSP.openBook does nothing for a written book).
         * A world no server serves opens it here. */
        if (w->is_remote) return 1;
        int resolved = book_resolve(held, player);
        ServerPlayer *sp = sv_player_of(player);
        if (sp) sv_send_open_book(sp, hand, resolved && hand == 0);
        else book_open(p, hand, 0);
        stat_use_item(player, ITEM_WRITTEN_BOOK);
        return 1;
    }
    default:
        return 0;
    }
}

/* ================================================================== special recipes */
static int grid_find_written(const ItemStack *grid, int n, int *writable) {
    int book = -1;
    *writable = 0;
    for (int i = 0; i < n; i++) {
        if (stack_empty(&grid[i])) continue;
        if (grid[i].id == ITEM_WRITTEN_BOOK) { if (book >= 0) return -2; book = i; continue; }
        if (grid[i].id == ITEM_WRITABLE_BOOK) { (*writable)++; continue; }
        return -2;
    }
    return book;
}

static void copy_display_name(const ItemStack *from, ItemStack *to) {
    Nbt *disp = from->tag ? nbt_get(from->tag, "display") : NULL;
    const char *name = disp ? nbt_string(disp, "Name", NULL) : NULL;
    if (!name) return;
    if (!to->tag) to->tag = nbt_new(TAG_COMPOUND, "tag");
    Nbt *d = nbt_get(to->tag, "display");
    if (!d || d->type != TAG_COMPOUND) d = nbt_add(to->tag, nbt_new(TAG_COMPOUND, "display"));
    nbt_set_string(d, "Name", name);
}

int maps_crafting_match(const ItemStack *grid, int w, int h, ItemStack *out) {
    int n = w * h;
    ItemStack none = stack_make(0, 0, 0);
    if (out) *out = none;
    /* RecipeBookCloning */
    int writable;
    int book = grid_find_written(grid, n, &writable);
    if (book >= 0 && grid[book].tag && writable > 0) {
        int gen = (int)nbt_int(grid[book].tag, "generation", 0);
        if (out && gen < 2) {
            ItemStack r = stack_make(ITEM_WRITTEN_BOOK, writable, 0);
            r.tag = nbt_clone(grid[book].tag);
            nbt_set_int(r.tag, TAG_INT, "generation", gen + 1);
            copy_display_name(&grid[book], &r);
            *out = r;
        }
        return 1;
    }
    /* RecipesMapCloning */
    int map = -1, empties = 0, bad = 0;
    for (int i = 0; i < n && !bad; i++) {
        if (stack_empty(&grid[i])) continue;
        if (grid[i].id == ITEM_FILLED_MAP) { if (map >= 0) bad = 1; map = i; }
        else if (grid[i].id == ITEM_EMPTY_MAP) empties++;
        else bad = 1;
    }
    if (!bad && map >= 0 && empties > 0) {
        if (out) {
            ItemStack r = stack_make(ITEM_FILLED_MAP, empties + 1, grid[map].damage);
            r.tag = nbt_clone(grid[map].tag);
            *out = r;
        }
        return 1;
    }
    /* RecipesMapExtending: 3x3 paper ring around a filled map, scale < 4, not an explorer map */
    if (w == 3 && h == 3) {
        for (int i = 0; i < 9; i++) {
            if (stack_empty(&grid[i])) return 0;
            if (i == 4 ? grid[i].id != ITEM_FILLED_MAP : grid[i].id != ITEM_PAPER) return 0;
        }
        World *world = g_game.world;
        if (!world) return 0;
        ItemStack probe = stack_copy(&grid[4]);
        MapData *d = maps_data_for_stack(world, &probe);   /* getMapData may allocate like vanilla */
        stack_free(&probe);
        if (!d || d->scale >= 4) return 0;
        for (int i = 0; i < d->deco_count; i++)
            if (d->decorations[i].type == MAPDECO_MANSION || d->decorations[i].type == MAPDECO_MONUMENT) return 0;
        if (out) {
            ItemStack r = stack_copy(&grid[4]);
            r.count = 1;
            if (!r.tag) r.tag = nbt_new(TAG_COMPOUND, "tag");
            nbt_set_int(r.tag, TAG_INT, "map_scale_direction", 1);
            *out = r;
        }
        return 1;
    }
    return 0;
}

int maps_crafting_remaining(const ItemStack *grid, int w, int h, ItemStack *remaining) {
    int n = w * h, writable;
    int book = grid_find_written(grid, n, &writable);
    if (book < 0 || !grid[book].tag || writable <= 0) return 0;
    for (int i = 0; i < n; i++) remaining[i] = stack_make(0, 0, 0);
    remaining[book] = stack_copy(&grid[book]);
    remaining[book].count = 1;
    return 1;
}

/* ================================================================== tooltips */
const char *i18n_fmt(const char *key, ...);   /* gui.c */
const char *i18n(const char *key);

int maps_item_tooltip(const ItemStack *st, int advanced, char lines[][128], int max) {
    int n = 0;
    if (stack_empty(st) || max <= 0) return 0;
    if (st->id == ITEM_FILLED_MAP && advanced) {
        World *w = g_game.world;
        MapData *d = w ? maps_get(w, st->damage) : NULL;
        if (d) {
            char num[16];
            snprintf(num, sizeof num, "%d", 1 << d->scale);
            snprintf(lines[n++], 128, "%s", i18n_fmt("filled_map.scale", num));
            if (n < max) {
                char lv[16];
                snprintf(lv, sizeof lv, "%d", d->scale);
                snprintf(lines[n++], 128, "%s", i18n_fmt("filled_map.level", lv, "4"));
            }
        } else {
            snprintf(lines[n++], 128, "%s", i18n("filled_map.unknown"));
        }
    } else if (st->id == ITEM_WRITTEN_BOOK && st->tag) {
        const char *author = nbt_string(st->tag, "author", "");
        if (author[0]) snprintf(lines[n++], 128, "\xC2\xA7" "7%s", i18n_fmt("book.byAuthor", author));
        if (n < max) {
            char key[48];
            snprintf(key, sizeof key, "book.generation.%d", (int)nbt_int(st->tag, "generation", 0));
            snprintf(lines[n++], 128, "\xC2\xA7" "7%s", i18n(key));
        }
    }
    return n;
}

const char *book_display_name(const ItemStack *st) {
    if (stack_empty(st) || st->id != ITEM_WRITTEN_BOOK || !st->tag) return NULL;
    const char *t = nbt_string(st->tag, "title", NULL);
    return t && t[0] ? t : NULL;
}
