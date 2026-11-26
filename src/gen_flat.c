/* gen_flat.c - ChunkGeneratorFlat / FlatGeneratorInfo / FlatLayerInfo (superflat) of Minecraft 1.12.2. */
#include "gen_biome.h"
#include "world.h"
#include "util.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static const char *const BLOCK_NAMES[256] = {
    [0] = "air", [1] = "stone", [2] = "grass", [3] = "dirt", [4] = "cobblestone", [5] = "planks", [6] = "sapling", [7] = "bedrock",
    [8] = "flowing_water", [9] = "water", [10] = "flowing_lava", [11] = "lava", [12] = "sand", [13] = "gravel",
    [14] = "gold_ore", [15] = "iron_ore", [16] = "coal_ore", [17] = "log", [18] = "leaves", [19] = "sponge", [20] = "glass",
    [21] = "lapis_ore", [22] = "lapis_block", [23] = "dispenser", [24] = "sandstone", [25] = "noteblock", [26] = "bed",
    [27] = "golden_rail", [28] = "detector_rail", [29] = "sticky_piston", [30] = "web", [31] = "tallgrass",
    [32] = "deadbush", [33] = "piston", [34] = "piston_head", [35] = "wool", [36] = "piston_extension",
    [37] = "yellow_flower", [38] = "red_flower", [39] = "brown_mushroom", [40] = "red_mushroom", [41] = "gold_block",
    [42] = "iron_block", [43] = "double_stone_slab", [44] = "stone_slab", [45] = "brick_block", [46] = "tnt",
    [47] = "bookshelf", [48] = "mossy_cobblestone", [49] = "obsidian", [50] = "torch", [51] = "fire", [52] = "mob_spawner",
    [53] = "oak_stairs", [54] = "chest", [55] = "redstone_wire", [56] = "diamond_ore", [57] = "diamond_block",
    [58] = "crafting_table", [59] = "wheat", [60] = "farmland", [61] = "furnace", [62] = "lit_furnace",
    [63] = "standing_sign", [64] = "wooden_door", [65] = "ladder", [66] = "rail", [67] = "stone_stairs", [68] = "wall_sign",
    [69] = "lever", [70] = "stone_pressure_plate", [71] = "iron_door", [72] = "wooden_pressure_plate",
    [73] = "redstone_ore", [74] = "lit_redstone_ore", [75] = "unlit_redstone_torch", [76] = "redstone_torch",
    [77] = "stone_button", [78] = "snow_layer", [79] = "ice", [80] = "snow", [81] = "cactus", [82] = "clay", [83] = "reeds",
    [84] = "jukebox", [85] = "fence", [86] = "pumpkin", [87] = "netherrack", [88] = "soul_sand", [89] = "glowstone",
    [90] = "portal", [91] = "lit_pumpkin", [92] = "cake", [93] = "unpowered_repeater", [94] = "powered_repeater",
    [95] = "stained_glass", [96] = "trapdoor", [97] = "monster_egg", [98] = "stonebrick", [99] = "brown_mushroom_block",
    [100] = "red_mushroom_block", [101] = "iron_bars", [102] = "glass_pane", [103] = "melon_block", [104] = "pumpkin_stem",
    [105] = "melon_stem", [106] = "vine", [107] = "fence_gate", [108] = "brick_stairs", [109] = "stone_brick_stairs",
    [110] = "mycelium", [111] = "waterlily", [112] = "nether_brick", [113] = "nether_brick_fence",
    [114] = "nether_brick_stairs", [115] = "nether_wart", [116] = "enchanting_table", [117] = "brewing_stand",
    [118] = "cauldron", [119] = "end_portal", [120] = "end_portal_frame", [121] = "end_stone", [122] = "dragon_egg",
    [123] = "redstone_lamp", [124] = "lit_redstone_lamp", [125] = "double_wooden_slab", [126] = "wooden_slab",
    [127] = "cocoa", [128] = "sandstone_stairs", [129] = "emerald_ore", [130] = "ender_chest", [131] = "tripwire_hook",
    [132] = "tripwire", [133] = "emerald_block", [134] = "spruce_stairs", [135] = "birch_stairs", [136] = "jungle_stairs",
    [137] = "command_block", [138] = "beacon", [139] = "cobblestone_wall", [140] = "flower_pot", [141] = "carrots",
    [142] = "potatoes", [143] = "wooden_button", [144] = "skull", [145] = "anvil", [146] = "trapped_chest",
    [147] = "light_weighted_pressure_plate", [148] = "heavy_weighted_pressure_plate", [149] = "unpowered_comparator",
    [150] = "powered_comparator", [151] = "daylight_detector", [152] = "redstone_block", [153] = "quartz_ore",
    [154] = "hopper", [155] = "quartz_block", [156] = "quartz_stairs", [157] = "activator_rail", [158] = "dropper",
    [159] = "stained_hardened_clay", [160] = "stained_glass_pane", [161] = "leaves2", [162] = "log2",
    [163] = "acacia_stairs", [164] = "dark_oak_stairs", [165] = "slime", [166] = "barrier", [167] = "iron_trapdoor",
    [168] = "prismarine", [169] = "sea_lantern", [170] = "hay_block", [171] = "carpet", [172] = "hardened_clay",
    [173] = "coal_block", [174] = "packed_ice", [175] = "double_plant", [176] = "standing_banner", [177] = "wall_banner",
    [178] = "daylight_detector_inverted", [179] = "red_sandstone", [180] = "red_sandstone_stairs",
    [181] = "double_stone_slab2", [182] = "stone_slab2", [183] = "spruce_fence_gate", [184] = "birch_fence_gate",
    [185] = "jungle_fence_gate", [186] = "dark_oak_fence_gate", [187] = "acacia_fence_gate", [188] = "spruce_fence",
    [189] = "birch_fence", [190] = "jungle_fence", [191] = "dark_oak_fence", [192] = "acacia_fence", [193] = "spruce_door",
    [194] = "birch_door", [195] = "jungle_door", [196] = "acacia_door", [197] = "dark_oak_door", [198] = "end_rod",
    [199] = "chorus_plant", [200] = "chorus_flower", [201] = "purpur_block", [202] = "purpur_pillar",
    [203] = "purpur_stairs", [204] = "purpur_double_slab", [205] = "purpur_slab", [206] = "end_bricks", [207] = "beetroots",
    [208] = "grass_path", [209] = "end_gateway", [210] = "repeating_command_block", [211] = "chain_command_block",
    [212] = "frosted_ice", [213] = "magma", [214] = "nether_wart_block", [215] = "red_nether_brick", [216] = "bone_block",
    [217] = "structure_void", [218] = "observer", [219] = "white_shulker_box", [220] = "orange_shulker_box",
    [221] = "magenta_shulker_box", [222] = "light_blue_shulker_box", [223] = "yellow_shulker_box",
    [224] = "lime_shulker_box", [225] = "pink_shulker_box", [226] = "gray_shulker_box", [227] = "silver_shulker_box",
    [228] = "cyan_shulker_box", [229] = "purple_shulker_box", [230] = "blue_shulker_box", [231] = "brown_shulker_box",
    [232] = "green_shulker_box", [233] = "red_shulker_box", [234] = "black_shulker_box",
    [235] = "white_glazed_terracotta", [236] = "orange_glazed_terracotta", [237] = "magenta_glazed_terracotta",
    [238] = "light_blue_glazed_terracotta", [239] = "yellow_glazed_terracotta", [240] = "lime_glazed_terracotta",
    [241] = "pink_glazed_terracotta", [242] = "gray_glazed_terracotta", [243] = "silver_glazed_terracotta",
    [244] = "cyan_glazed_terracotta", [245] = "purple_glazed_terracotta", [246] = "blue_glazed_terracotta",
    [247] = "brown_glazed_terracotta", [248] = "green_glazed_terracotta", [249] = "red_glazed_terracotta",
    [250] = "black_glazed_terracotta", [251] = "concrete", [252] = "concrete_powder", [255] = "structure_block",
};

/* Block.getBlockFromName: registry name (with optional "minecraft:" namespace) or numeric id; -1 if unknown */
int gen_block_id_from_name(const char *name) {
    const char *p = name;
    if (!strncmp(p, "minecraft:", 10)) p += 10;
    else if (strchr(p, ':')) {
        /* ResourceLocation with a foreign namespace: not registered. Numeric fallback like Integer.parseInt(name). */
        char *end;
        long v = strtol(name, &end, 10);
        return (*name && !*end) ? (int)v : -1;
    }
    for (int i = 0; i < 256; i++)
        if (BLOCK_NAMES[i] && !strcmp(BLOCK_NAMES[i], p)) return i;
    char *end;
    long v = strtol(name, &end, 10);
    if (*name && !*end) return (v >= 0 && v < 256 && BLOCK_NAMES[v]) ? (int)v : 0; /* defaulted registry -> air */
    return -1;
}

typedef struct { int count; uint16_t block; } FlatLayer;

struct FlatGen {
    FlatLayer layers[256];
    int layer_count;
    int biome;
    uint16_t column[256];
    int has_column[256];
    int lake, lava_lake, dungeon, decoration, has_decoration;
    int village, temple, mineshaft, stronghold, monument;
    /* raw "feature(key=value ...)" parameters */
    struct { char feature[32], key[32], value[32]; } params[32];
    int nparams;
};

/* MathHelper.getInt(String, default) */
static int parse_int_def(const char *s, int def) {
    char *end;
    if (!s || !*s) return def;
    long v = strtol(s, &end, 10);
    return *end ? def : (int)v;
}

/* one "count*name:meta" layer (version 3) or "countxid:meta" (versions < 3); returns 0 on failure */
static int parse_layer(int version, const char *str, int min_y, FlatLayer *out) {
    char buf[256];
    snprintf(buf, sizeof buf, "%s", str);
    char *spec = buf;
    int count = 1;
    char *sep = strchr(buf, version >= 3 ? '*' : 'x');
    if (sep) {
        *sep = 0;
        char *end;
        long v = strtol(buf, &end, 10);
        if (*end || !*buf) return 0;
        count = (int)v;
        if (min_y + count >= 256) count = 256 - min_y;
        if (count < 0) count = 0;
        spec = sep + 1;
    }
    int id, meta = 0;
    if (version < 3) {
        char *colon = strchr(spec, ':');
        if (colon) {
            *colon = 0;
            char *end;
            meta = (int)strtol(colon + 1, &end, 10);
            if (*end) return 0;
        }
        char *end;
        long v = strtol(spec, &end, 10);
        if (*end || !*spec) return 0;
        id = (v >= 0 && v < 256 && BLOCK_NAMES[v]) ? (int)v : 0;
    } else {
        char *parts[3] = {spec, NULL, NULL};
        int np = 1;
        for (char *c = spec; *c && np < 3; c++)
            if (*c == ':') { *c = 0; parts[np++] = c + 1; }
        id = -1;
        if (np > 1) {
            char name[260];
            snprintf(name, sizeof name, "%s:%s", parts[0], parts[1]);
            id = gen_block_id_from_name(name);
            if (id >= 0) {
                if (np > 2) {
                    char *end;
                    meta = (int)strtol(parts[2], &end, 10);
                    if (*end || !*parts[2]) return 0;
                }
            }
        }
        if (id < 0) {
            id = gen_block_id_from_name(parts[0]);
            if (id >= 0 && np > 1) {
                char *end;
                meta = (int)strtol(parts[1], &end, 10);
                if (*end || !*parts[1]) return 0;
            }
        }
        if (id < 0) return 0;
    }
    if (id == 0) meta = 0;
    if (meta < 0 || meta > 15) meta = 0;
    out->count = count;
    out->block = LEG(id, meta);
    (void)min_y;
    return 1;
}

static void flat_default(FlatGen *f) {
    f->layer_count = 3;
    f->layers[0].count = 1; f->layers[0].block = LEG(B_BEDROCK, 0);
    f->layers[1].count = 2; f->layers[1].block = LEG(B_DIRT, 0);
    f->layers[2].count = 1; f->layers[2].block = LEG(B_GRASS, 0);
    f->biome = BIOME_PLAINS;
    f->village = 1;
}

/* FlatGeneratorInfo.createFlatGeneratorFromString */
static void flat_parse(FlatGen *f, const char *options) {
    memset(f, 0, sizeof *f);
    if (!options) { flat_default(f); return; }
    char *copy = xstrdup(options);
    char *fields[8];
    int nf = 0;
    {
        char *s = copy;
        fields[nf++] = s;
        for (; *s && nf < 8; s++)
            if (*s == ';') { *s = 0; fields[nf++] = s + 1; }
    }
    int version = nf == 1 ? 0 : parse_int_def(fields[0], 0);
    if (version < 0 || version > 3) { free(copy); flat_default(f); return; }
    int idx = nf == 1 ? 0 : 1;
    const char *layer_str = fields[idx++];
    if (!layer_str || !*layer_str) { free(copy); flat_default(f); return; }
    {
        char *lcopy = xstrdup(layer_str);
        int min_y = 0, ok = 1;
        char *tok = lcopy;
        for (;;) {
            char *comma = strchr(tok, ',');
            if (comma) *comma = 0;
            if (f->layer_count >= 256 || !parse_layer(version, tok, min_y, &f->layers[f->layer_count])) { ok = 0; break; }
            min_y += f->layers[f->layer_count].count;
            f->layer_count++;
            if (!comma) break;
            tok = comma + 1;
        }
        free(lcopy);
        if (!ok || f->layer_count == 0) { free(copy); memset(f, 0, sizeof *f); flat_default(f); return; }
    }
    f->biome = BIOME_PLAINS;
    if (version > 0 && nf > idx) f->biome = parse_int_def(fields[idx++], BIOME_PLAINS);
    if (version > 0 && nf > idx) {
        char *feat = fields[idx++];
        for (char *c = feat; *c; c++) *c = (char)tolower((unsigned char)*c);
        char *tok = feat;
        for (;;) {
            char *comma = strchr(tok, ',');
            if (comma) *comma = 0;
            char *paren = strchr(tok, '(');
            char *params = NULL;
            if (paren) { *paren = 0; params = paren + 1; }
            if (*tok) {
                int *flag = NULL;
                if (!strcmp(tok, "village")) flag = &f->village;
                else if (!strcmp(tok, "biome_1")) flag = &f->temple;
                else if (!strcmp(tok, "mineshaft")) flag = &f->mineshaft;
                else if (!strcmp(tok, "stronghold")) flag = &f->stronghold;
                else if (!strcmp(tok, "oceanmonument")) flag = &f->monument;
                else if (!strcmp(tok, "lake")) flag = &f->lake;
                else if (!strcmp(tok, "lava_lake")) flag = &f->lava_lake;
                else if (!strcmp(tok, "dungeon")) flag = &f->dungeon;
                else if (!strcmp(tok, "decoration")) flag = &f->decoration;
                if (flag) *flag = 1;
                size_t plen = params ? strlen(params) : 0;
                if (params && plen > 1 && params[plen - 1] == ')') {
                    params[plen - 1] = 0;
                    char *kv = params;
                    for (;;) {
                        char *sp = strchr(kv, ' ');
                        if (sp) *sp = 0;
                        char *eq = strchr(kv, '=');
                        if (eq) {
                            *eq = 0;
                            if (f->nparams < 32) {
                                snprintf(f->params[f->nparams].feature, 32, "%s", tok);
                                snprintf(f->params[f->nparams].key, 32, "%s", kv);
                                snprintf(f->params[f->nparams].value, 32, "%s", eq + 1);
                                f->nparams++;
                            }
                        }
                        if (!sp) break;
                        kv = sp + 1;
                    }
                }
            }
            if (!comma) break;
            tok = comma + 1;
        }
    } else {
        f->village = 1;
    }
    free(copy);
}

int flat_biome(const char *options) {
    FlatGen tmp;
    flat_parse(&tmp, options);
    gen_biomes_init();
    return biome_valid(tmp.biome) ? tmp.biome : BIOME_OCEAN;   /* Biome.getBiome(id, Biomes.DEFAULT): DEFAULT = OCEAN */
}

void flat_init(ChunkGenerator *g) {
    FlatGen *f = xcalloc(1, sizeof *f);
    g->flat = f;
    flat_parse(f, g->options);
    jr_seed(&g->rand, g->seed);
    int y = 0, sea = 0, air_run = 0, all_air = 1;
    for (int i = 0; i < f->layer_count; i++) {
        for (int k = y; k < y + f->layers[i].count && k < 256; k++) {
            if (LEG_ID(f->layers[i].block) == B_AIR) continue;
            all_air = 0;
            f->column[k] = f->layers[i].block;
            f->has_column[k] = 1;
        }
        if (LEG_ID(f->layers[i].block) == B_AIR) {
            air_run += f->layers[i].count;
        } else {
            sea += f->layers[i].count + air_run;
            air_run = 0;
        }
        y += f->layers[i].count;
    }
    g->sea_level = sea;
    f->has_decoration = (all_air && f->biome != BIOME_VOID) ? 0 : f->decoration;
    structs_init(g);
}

/* render_lod.c: a flat world's surface, the same everywhere - the top layer that is not air */
int flat_lod_column(ChunkGenerator *g, int *height, uint16_t *top) {
    FlatGen *f = g->flat;
    if (!f) return 0;
    for (int y = 255; y >= 0; y--)
        if (f->has_column[y]) { *height = y + 1; *top = f->column[y]; return 1; }
    *height = 0;
    *top = 0;
    return 1;
}

void flat_free(ChunkGenerator *g) {
    structs_free(g);
    free(g->flat);
    g->flat = NULL;
}

Chunk *flat_generate(ChunkGenerator *g, World *w, int cx, int cz) {
    FlatGen *f = g->flat;
    Primer *p = xcalloc(1, sizeof *p);
    for (int y = 0; y < 256; y++) {
        if (!f->has_column[y]) continue;
        for (int x = 0; x < 16; x++)
            for (int z = 0; z < 16; z++) primer_set(p, x, y, z, f->column[y]);
    }
    /* structs_generate is NOT called here: it only warms the structure start maps (it ignores the primer),
     * but it mutates them, does disk IO and reads live chunks, so it runs on the game thread in
     * world_get_chunk via gen_warm_structures, leaving this function a pure function of (seed, cx, cz). */
    Chunk *c = gen_chunk_from_primer(p, cx, cz);
    memset(c->biomes, g->single_biome >= 0 ? g->single_biome : BIOME_PLAINS, sizeof c->biomes);
    free(p);
    return c;
}

int flat_structure_param(ChunkGenerator *g, const char *feature, const char *key, char *out, int outlen) {
    FlatGen *f = g->flat;
    if (!f) return 0;
    int found = 0;
    for (int i = 0; i < f->nparams; i++)
        if (!strcmp(f->params[i].feature, feature) && !strcmp(f->params[i].key, key)) {
            snprintf(out, (size_t)outlen, "%s", f->params[i].value);
            found = 1;
        }
    return found;
}

int flat_features(ChunkGenerator *g, int *village, int *temple, int *mineshaft, int *stronghold, int *monument) {
    FlatGen *f = g->flat;
    if (!f) return 0;
    *village = f->village; *temple = f->temple; *mineshaft = f->mineshaft; *stronghold = f->stronghold; *monument = f->monument;
    return 1;
}

void flat_populate(ChunkGenerator *g, World *w, int cx, int cz) {
    FlatGen *f = g->flat;
    int bx = cx * 16, bz = cz * 16;
    int biome = gw_biome(w, bx + 16, bz + 16);
    JRandom *r = &g->rand;
    jr_seed(r, g->seed);
    int64_t l1 = jl_add(jr_next_long(r) / 2 * 2, 1);
    int64_t l2 = jl_add(jr_next_long(r) / 2 * 2, 1);
    jr_seed(r, jl_add(jl_mul((int64_t)cx, l1), jl_mul((int64_t)cz, l2)) ^ g->seed);
    int village = 0;
    gen_ev(GEV_POP_PRE, 0, w, r, cx, cz, 0, 0, 0, 0);     /* Forge's PopulateChunkEvent.Pre / Post around it */
    if (g->map_features) village = structs_generate_structure(g, w, r, cx, cz);
    if (f->lake && !village && gr_int(r, 4) == 0) {
        int x = gr_int(r, 16) + 8, y = gr_int(r, 256), z = gr_int(r, 16) + 8;
        feature_lake(w, r, bx + x, y, bz + z, B_WATER);
    }
    if (f->lava_lake && !village && gr_int(r, 8) == 0) {
        int x = gr_int(r, 16) + 8;
        int yb = gr_int(r, 248) + 8;
        int y = gr_int(r, yb);
        int z = gr_int(r, 16) + 8;
        if (y < g->sea_level || gr_int(r, 10) == 0) feature_lake(w, r, bx + x, y, bz + z, B_LAVA);
    }
    if (f->dungeon) {
        for (int i = 0; i < 8; i++) {
            int x = gr_int(r, 16) + 8, y = gr_int(r, 256), z = gr_int(r, 16) + 8;
            feature_dungeon(w, r, bx + x, y, bz + z);
        }
    }
    if (f->has_decoration) biome_decorate(g, w, r, biome, bx, bz);
    gen_ev(GEV_POP_POST, 0, w, r, cx, cz, 0, 0, 0, village);
}
