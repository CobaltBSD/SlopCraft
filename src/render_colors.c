/* render_colors.c - BlockColors / ItemColors / BiomeColorHelper (1.12.2).
 *
 * Needs (provided elsewhere):
 *   int biome_grass_color(World *w, int x, int y, int z);    single block 0xRRGGBB
 *   int biome_foliage_color(World *w, int x, int y, int z);
 *   int biome_water_color(World *w, int x, int y, int z);
 *   int tile_flower_pot_contents(World *w, int x, int y, int z, int *item_damage);  (blocks_containers.c)
 *   uint8_t *assets_load_png(...)  (for ColorizerGrass.getGrassColor(0.5, 1.0) used when there is no world)
 *
 * Internal export used by render_chunks.c:
 *   void render_colors_set_biome_blend(int enabled);
 */
#include "render.h"
#include "blocks_internal.h"
#include "assets.h"
#include "tile_tick.h"
#include <stdlib.h>
#include <string.h>


void render_colors_set_biome_blend(int enabled);

/* ColorizerFoliage */
static const int FOLIAGE_PINE = 0x619961, FOLIAGE_BIRCH = 0x80a755, FOLIAGE_BASIC = 0x48b518;

static int g_biome_blend = 1;
void render_colors_set_biome_blend(int enabled) { g_biome_blend = enabled; }

/* BiomeColorHelper.getColorAtPos: 3x3 box average (integer division by 9) */
static int biome_avg(World *w, int x, int y, int z, int (*fn)(World *, int, int, int)) {
    if (!g_biome_blend) return fn(w, x, y, z) & 0xFFFFFF;
    int r = 0, g = 0, b = 0;
    for (int dz = -1; dz <= 1; dz++)       /* BlockPos.getAllInBoxMutable: x fastest, then y, then z */
        for (int dx = -1; dx <= 1; dx++) {
            int c = fn(w, x + dx, y, z + dz);
            r += (c & 0xFF0000) >> 16;
            g += (c & 0xFF00) >> 8;
            b += c & 0xFF;
        }
    return (r / 9 & 0xFF) << 16 | (g / 9 & 0xFF) << 8 | (b / 9 & 0xFF);
}

/* ColorizerGrass.getGrassColor(0.5, 1.0): pixel (127,127) of textures/colormap/grass.png */
static int grass_color_default(void) {
    static int cached = -2, cached_gen = -1;
    if (cached_gen != assets_generation()) { cached = -2; cached_gen = assets_generation(); }   /* [gui] packs changed */
    if (cached == -2) {
        int w = 0, h = 0;
        uint8_t *px = assets_load_png("minecraft", "textures/colormap/grass.png", &w, &h);
        if (px && w == 256 && h == 256) {
            const uint8_t *p = &px[(127 * 256 + 127) * 4];
            cached = p[0] << 16 | p[1] << 8 | p[2];
        } else {
            cached = 0x79C05A;   /* fallback approximation when the colormap is unavailable */
        }
        free(px);
    }
    return cached;
}

/* value name of the property called `name`, or NULL */
static const char *prop_value(BState s, const char *name) {
    const Block *b = bs_block(s);
    for (int i = 0; i < b->prop_count; i++)
        if (!strcmp(b->props[i]->name, name)) {
            int v = bs_get(s, b->props[i]);
            return v >= 0 && v < b->props[i]->count ? b->props[i]->values[v] : NULL;
        }
    return NULL;
}
static int prop_int(BState s, const char *name) {
    const Block *b = bs_block(s);
    for (int i = 0; i < b->prop_count; i++)
        if (!strcmp(b->props[i]->name, name)) return bs_get(s, b->props[i]);
    return 0;
}
static int value_is(const char *v, const char *want) { return v && !strcmp(v, want); }

/* BlockRedstoneWire.colorMultiplier */
static int redstone_color(int power) {
    float f = (float)power / 15.0f;
    float r = f * 0.6f + 0.4f;
    if (power == 0) r = 0.3f;
    float g = f * f * 0.7f - 0.5f, b = f * f * 0.6f - 0.7f;
    if (g < 0.0f) g = 0.0f;
    if (b < 0.0f) b = 0.0f;
    int n2 = clampi((int)(r * 255.0f), 0, 255), n3 = clampi((int)(g * 255.0f), 0, 255), n4 = clampi((int)(b * 255.0f), 0, 255);
    return n2 << 16 | n3 << 8 | n4;
}

/* BlockColors.colorMultiplier; w may be NULL (the "null access / pos" branches). -1 (no handler) -> 0xFFFFFF. */
/* mods_models.c: a mod block's or item's colour handler (Forge's IBlockColor / IItemColor), as its answers were
 * resolved when the models were baked; -1 when it has none. NULL without the mod layer. */
int (*g_mods_block_color_hook)(BState s, World *w, int x, int y, int z, int tint);
int (*g_mods_item_color_hook)(int item_id, int damage, int tint);
/* [luasys] IItemColor.colorMultiplier(stack, tint) asked with the whole stack, its NBT included, as it is drawn: 1 and
 * *out when a mod's handler answers for the item (render.h) */
int (*g_mods_item_stack_color_hook)(const struct ItemStack *st, int tint, int *out);

/* BlockColors.registerBlockColorHandler / ItemColors.registerItemColorHandler for a vanilla block or item: Forge's
 * maps hold one handler per block (item), the last registered, so a mod's handler replaces vanilla's own there; the
 * front end that registered it (mods_models.c mods_models_color_handler), 0 = vanilla's */
uint8_t g_mods_block_color_owner[4096];
uint8_t g_mods_item_color_owner[32000];

/* a mod's handler's answer for the state (mods_models.c, as resolved at bake time or at the position) */
static int mod_block_color(BState s, World *w, int x, int y, int z, int tint) {
    int c = g_mods_block_color_hook ? g_mods_block_color_hook(s, w, x, y, z, tint) : -1;
    /* a mod's handler that answers with the biome's own colour (BiomeColorHelper, Biome.getFoliageColorAtPos):
     * 0x01000000 | 1 grass, 2 foliage, 3 water - the biome's colour here, as vanilla's grass and leaves get it */
    if (c != -1 && (c & 0x7F000000) == 0x01000000) {
        switch (c & 0xFF) {
        case 1: return w ? biome_avg(w, x, y, z, biome_grass_color) : grass_color_default();
        case 2: return w ? biome_avg(w, x, y, z, biome_foliage_color) : FOLIAGE_BASIC;
        case 3: return w ? biome_avg(w, x, y, z, biome_water_color) : -1;
        default: return -1;
        }
    }
    return c;
}

static int block_color_raw(BState s, World *w, int x, int y, int z, int tint, int depth) {
    if ((unsigned)BS_ID(s) < 4096 && g_mods_block_color_owner[BS_ID(s)]) return mod_block_color(s, w, x, y, z, tint);
    switch (BS_ID(s)) {
    case ID_DOUBLE_PLANT: {
        const char *v = prop_value(s, "variant");
        if (w && (value_is(v, "double_grass") || value_is(v, "double_fern")))
            return biome_avg(w, x, value_is(prop_value(s, "half"), "upper") ? y - 1 : y, z, biome_grass_color);
        return -1;
    }
    case ID_FLOWER_POT: {
        if (!w || depth > 0) return -1;
        int dmg = 0, item = tile_flower_pot_contents(w, x, y, z, &dmg);
        if (item <= 0 || item >= 4096 || !BLOCKS[item]) return -1;   /* Block.getBlockFromItem -> air */
        return block_color_raw(BLOCKS[item]->default_state, w, x, y, z, tint, depth + 1);
    }
    case ID_GRASS:
        return w ? biome_avg(w, x, y, z, biome_grass_color) : grass_color_default();
    case ID_LEAVES: {
        const char *v = prop_value(s, "variant");
        if (value_is(v, "spruce")) return FOLIAGE_PINE;
        if (value_is(v, "birch")) return FOLIAGE_BIRCH;
        return w ? biome_avg(w, x, y, z, biome_foliage_color) : FOLIAGE_BASIC;
    }
    case ID_LEAVES2:
    case ID_VINE:
        return w ? biome_avg(w, x, y, z, biome_foliage_color) : FOLIAGE_BASIC;
    case ID_WATER:
    case ID_FLOWING_WATER:
        return w ? biome_avg(w, x, y, z, biome_water_color) : -1;
    case ID_REDSTONE_WIRE:
        return redstone_color(prop_int(s, "power"));
    case ID_REEDS:
        return w ? biome_avg(w, x, y, z, biome_grass_color) : -1;
    case ID_MELON_STEM:
    case ID_PUMPKIN_STEM: {
        int age = prop_int(s, "age");
        return (age * 32) << 16 | (255 - age * 8) << 8 | (age * 4);
    }
    case ID_TALLGRASS:
        if (!w) return value_is(prop_value(s, "type"), "dead_bush") ? 0xFFFFFF : grass_color_default();
        return biome_avg(w, x, y, z, biome_grass_color);
    case ID_WATERLILY:
        return w ? 2129968 : 7455580;
    default:
        return mod_block_color(s, w, x, y, z, tint);
    }
}

int block_color_multiplier(BState s, World *w, int x, int y, int z, int tint_index) {
    return block_color_raw(s, w, x, y, z, tint_index, 0) & 0xFFFFFF;
}

/* BlockColors.colorMultiplier as a mod asks it: -1 where no handler answers */
int block_color_multiplier_raw(BState s, World *w, int x, int y, int z, int tint_index) {
    int c = block_color_raw(s, w, x, y, z, tint_index, 0);
    return c == -1 ? -1 : c & 0xFFFFFF;
}

/* ItemColors.colorMultiplier for stacks without NBT (item_id/damage only). -1 -> 0xFFFFFF. */
int item_color_multiplier(int item_id, int damage, int tint_index) {
    return item_color_multiplier_raw(item_id, damage, tint_index) & 0xFFFFFF;
}

/* the same as a mod asks it: -1 where no handler answers */
int item_color_multiplier_raw(int item_id, int damage, int tint_index) {
    if (item_id > 0 && item_id < 32000 && g_mods_item_color_owner[item_id]) {   /* a mod's handler replaced vanilla's */
        int c = g_mods_item_color_hook ? g_mods_item_color_hook(item_id, damage, tint_index) : -1;
        return c == -1 ? -1 : c & 0xFFFFFF;
    }
    return item_color_vanilla_raw(item_id, damage, tint_index);
}

/* vanilla's own ItemColors.init handler of the item (id / damage only), whoever has the item now: -1 untinted */
int item_color_vanilla_raw(int item_id, int damage, int tint_index) {
    int c = -1;
    switch (item_id) {
    case 298: case 299: case 300: case 301:          /* leather armour (no display.color tag) */
        c = tint_index > 0 ? -1 : 10511680;
        break;
    case ID_DOUBLE_PLANT: {
        int v = damage & 7;                              /* EnumPlantType.byMetadata: 2 grass, 3 fern */
        c = (v == 2 || v == 3) ? grass_color_default() : -1;
        break;
    }
    case 402:                                            /* firework_charge without Colors */
        c = tint_index != 1 ? -1 : 0x8A8A8A;
        break;
    case 373: case 438: case 441:                        /* potion / splash / lingering: PotionTypes.EMPTY */
        c = tint_index > 0 ? -1 : 0xF800F8;
        break;
    case 383:                                            /* spawn_egg without EntityTag */
        c = -1;
        break;
    case ID_GRASS: case ID_TALLGRASS: case ID_VINE: case ID_LEAVES: case ID_LEAVES2: case ID_WATERLILY:
        c = block_color_raw(block_state_from_legacy(item_id, damage & 15), NULL, 0, 0, 0, tint_index, 0);
        break;
    case 440:                                            /* tipped_arrow */
        c = tint_index == 0 ? 0xF800F8 : -1;
        break;
    case 358:                                            /* filled_map */
        c = tint_index == 0 ? -1 : -12173266;
        break;
    default:
        if (g_mods_item_color_hook) c = g_mods_item_color_hook(item_id, damage, tint_index);
        break;
    }
    return c == -1 ? -1 : c & 0xFFFFFF;
}

/* ------------------------------------------------------------------ ItemColors with the stack's NBT */
#include "item.h"

int potion_color_from_stack(const ItemStack *s) __attribute__((weak));   /* potion.c: PotionUtils.getColor */

/* EntityList.addSpawnInfo egg colours (primary, secondary) */
static const struct { const char *id; int primary, secondary; } EGG_COLORS[] = {
    {"bat", 4996656, 986895}, {"blaze", 16167425, 16775294}, {"cave_spider", 803406, 11013646},
    {"chicken", 0xA1A1A1, 0xFF0000}, {"cow", 4470310, 0xA1A1A1}, {"creeper", 894731, 0},
    {"donkey", 5457209, 8811878}, {"elder_guardian", 13552826, 7632531}, {"enderman", 0x161616, 0},
    {"endermite", 0x161616, 0x6E6E6E}, {"evocation_illager", 0x959B9B, 1973274}, {"ghast", 0xF9F9F9, 0xBCBCBC},
    {"guardian", 5931634, 15826224}, {"horse", 12623485, 0xEEE500}, {"husk", 7958625, 15125652},
    {"llama", 12623485, 10051392}, {"magma_cube", 0x340000, 0xFCFC00}, {"mooshroom", 10489616, 0xB7B7B7},
    {"mule", 1769984, 5321501}, {"ocelot", 15720061, 5653556}, {"parrot", 894731, 0xFF0000},
    {"pig", 15771042, 14377823}, {"polar_bear", 0xF2F2F2, 0x959590}, {"rabbit", 10051392, 7555121},
    {"sheep", 0xE7E7E7, 0xFFB5B5}, {"shulker", 9725844, 5060690}, {"silverfish", 0x6E6E6E, 0x303030},
    {"skeleton", 0xC1C1C1, 0x494949}, {"skeleton_horse", 6842447, 15066584}, {"slime", 5349438, 8306542},
    {"spider", 3419431, 11013646}, {"squid", 2243405, 7375001}, {"stray", 0x617677, 0xDDEAEA},
    {"vex", 8032420, 15265265}, {"villager", 5651507, 12422002}, {"vindication_illager", 0x959B9B, 2580065},
    {"witch", 0x340000, 5349438}, {"wither_skeleton", 0x141414, 0x474D4D}, {"wolf", 0xD7D3D3, 13545366},
    {"zombie", 44975, 7969893}, {"zombie_horse", 3232308, 9945732}, {"zombie_pigman", 15373203, 5009705},
    {"zombie_villager", 5651507, 7969893},
};

static const Nbt *tag_child(const ItemStack *st, const char *name) {
    return st && st->tag ? nbt_get(st->tag, name) : NULL;
}

/* ItemColors.colorMultiplier(stack, tintIndex): the NBT-driven handlers, falling back to the id/damage table */
/* vanilla's ItemColors.init handlers that read the stack (dyed leather, firework stars, potions, tipped arrows, spawn
 * eggs, maps): -1 untinted, -2 for an item they do not cover */
static int stack_vanilla(const ItemStack *st, int tint_index) {
    int c;
    switch (st->id) {
    case 298: case 299: case 300: case 301: {       /* ItemArmor.getColor: display.color, default 10511680 */
        if (tint_index > 0) return -1;
        const Nbt *d = tag_child(st, "display");
        const Nbt *col = d ? nbt_get(d, "color") : NULL;
        c = col && col->type == TAG_INT ? (int)col->v.i : 10511680;
        return c & 0xFFFFFF;
    }
    case 402: {                                      /* ItemFireworkCharge: Explosion.Colors, averaged */
        if (tint_index != 1) return -1;
        const Nbt *ex = tag_child(st, "Explosion");
        const Nbt *cols = ex ? nbt_get(ex, "Colors") : NULL;
        if (!cols || cols->type != TAG_INT_ARRAY || cols->count <= 0) return 0x8A8A8A;
        if (cols->count == 1) return cols->ints[0] & 0xFFFFFF;
        int r = 0, g = 0, b = 0;
        for (int i = 0; i < cols->count; i++) {
            r += (cols->ints[i] & 0xFF0000) >> 16;
            g += (cols->ints[i] & 0xFF00) >> 8;
            b += cols->ints[i] & 0xFF;
        }
        return (r / cols->count) << 16 | (g / cols->count) << 8 | (b / cols->count);
    }
    case 373: case 438: case 441:                    /* potions: PotionUtils.getColor */
        if (tint_index > 0) return -1;
        return (potion_color_from_stack ? potion_color_from_stack(st) : 0xF800F8) & 0xFFFFFF;
    case 440:                                        /* tipped arrow: layer 0 is the potion colour */
        if (tint_index != 0) return -1;
        return (potion_color_from_stack ? potion_color_from_stack(st) : 0xF800F8) & 0xFFFFFF;
    case 383: {                                      /* spawn egg: EntityTag.id -> EntityEggInfo */
        const Nbt *et = tag_child(st, "EntityTag");
        const char *id = et ? nbt_string(et, "id", NULL) : NULL;
        if (!id) return -1;
        if (!strncmp(id, "minecraft:", 10)) id += 10;
        for (size_t i = 0; i < sizeof EGG_COLORS / sizeof EGG_COLORS[0]; i++)
            if (!strcmp(EGG_COLORS[i].id, id))
                return (tint_index == 0 ? EGG_COLORS[i].primary : EGG_COLORS[i].secondary) & 0xFFFFFF;
        return -1;
    }
    case 358: {                                      /* ItemMap.getColor: display.MapColor, default -12173266 */
        if (tint_index == 0) return -1;
        const Nbt *d = tag_child(st, "display");
        const Nbt *mc = d ? nbt_get(d, "MapColor") : NULL;
        c = mc && mc->type == TAG_INT ? (int)mc->v.i : -12173266;
        return c & 0xFFFFFF;
    }
    default:
        return -2;
    }
}

int item_stack_color_multiplier(const ItemStack *st, int tint_index) {
    if (!st) return 0xFFFFFF;
    int c;
    if (st->id > 0 && st->id < 32000 && g_mods_item_color_owner[st->id]) {   /* a mod's handler replaced vanilla's */
        if (g_mods_item_stack_color_hook && g_mods_item_stack_color_hook(st, tint_index, &c)) return c & 0xFFFFFF;
        return item_color_multiplier(st->id, st->damage, tint_index);
    }
    c = stack_vanilla(st, tint_index);
    if (c == -2) {
        if (g_mods_item_stack_color_hook && g_mods_item_stack_color_hook(st, tint_index, &c)) return c & 0xFFFFFF;
        return item_color_multiplier(st->id, st->damage, tint_index);
    }
    return c == -1 ? 0xFFFFFF : c;
}

/* vanilla's own handler for the stack (ItemColors.init), whoever has the item now: -1 untinted (the Forge layer's
 * ItemColors keeps these in its map, as vanilla's constructor registers them) */
int item_stack_color_vanilla(const ItemStack *st, int tint_index) {
    if (!st) return -1;
    int c = stack_vanilla(st, tint_index);
    return c == -2 ? item_color_vanilla_raw(st->id, st->damage, tint_index) : c;
}

/* The item currently being drawn: callers that only pass id/damage to blockrender_item_model (the GUI slot renderer)
 * get NBT tints through this stash, which is filled whenever an item model is resolved for a stack. The tint colours
 * are computed immediately so no pointer into the stack is kept. */
static struct { int valid, id, damage; int tint[4]; } g_tint_ctx;

void render_item_tint_context(const ItemStack *st) {
    if (stack_empty(st)) { g_tint_ctx.valid = 0; return; }
    g_tint_ctx.valid = 1;
    g_tint_ctx.id = st->id;
    g_tint_ctx.damage = st->damage;
    for (int i = 0; i < 4; i++) g_tint_ctx.tint[i] = item_stack_color_multiplier(st, i);
}

int render_item_tint_lookup(int item_id, int damage, int tint_index) {
    if (g_tint_ctx.valid && g_tint_ctx.id == item_id && g_tint_ctx.damage == damage && tint_index >= 0 && tint_index < 4)
        return g_tint_ctx.tint[tint_index];
    return item_color_multiplier(item_id, damage, tint_index);
}
