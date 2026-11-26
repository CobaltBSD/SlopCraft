/* genverify.c - compare SlopCraft's world generator against real vanilla 1.12.2 output.
 *
 * The oracle is a saved world: every region file a vanilla client wrote holds vanilla's own generator output.
 * For each saved chunk this tool re-runs SlopCraft's generator with the seed / generator name / generator options /
 * MapFeatures flag out of level.dat and compares, block for block:
 *
 *   Biomes      byte[256]          - never written again after generation, so a mismatch is always a generator bug
 *   Sections    (Add<<8|Blocks)<<4|Data, index (y&15)<<8 | z<<4 | x
 *   HeightMap   int[256]           - reported but not asserted (it follows the blocks)
 *   TileEntities                   - matched by position + id
 *
 * The honest part. The player has mined, built and walked around in these worlds, so a raw mismatch is not
 * automatically our bug. Three things separate the two:
 *   - InhabitedTime. PlayerChunkMapEntry.update is the only writer (Chunk.setInhabitedTime); a chunk with
 *     InhabitedTime == 0 was never inside a player's tracking distance, so no player ever saw it, let alone changed
 *     it. Those chunks are the real oracle and are counted separately ("pristine").
 *   - TerrainPopulated / LightPopulated. An unpopulated chunk only has terrain, so it is compared against
 *     gen_generate_chunk alone.
 *   - Classification. Every differing block is bucketed by what changed (biome / terrain / cave / ore / fluid /
 *     decoration / structure / player-signature) and by height band relative to the column's surface, and each chunk
 *     is given the bucket that dominates it. A chunk whose only differences are man-made blocks at the surface is
 *     reported as ambiguous rather than counted as a generator failure.
 * Entities are not compared: they move, de-spawn and tick. Structure mobs are counted only.
 *
 * Population spill. Vanilla populates chunk (cx,cz) once chunks (cx..cx+1, cz..cz+1) exist, and a populator writes
 * from (cx*16+8, cz*16+8) outwards, so blocks in a chunk come from the populate passes of the four chunks at
 * (cx-1..cx, cz-1..cz) and, for features that overhang, one further out. The tool therefore works in tiles: to
 * compare a KxK block of chunks it generates (K+4)x(K+4) and only compares the inner KxK.
 *
 * Build + run from the project root. It links the generator's sources and nothing of the world, the entities or the
 * GL: the world is the fake one below, as in tests/test_gen.c, whose build line in tests/run.sh this is. Unix:
 *   cc -std=c99 -Wall -Wextra -Wno-unused-parameter -O2 -Isrc -o build/genverify tests/oracle/genverify.c \
 *     src/gen.c src/gen_noise.c src/gen_layer.c src/gen_biome.c src/gen_overworld.c src/gen_carvers.c \
 *     src/gen_features.c src/gen_structures.c src/gen_flat.c src/gen_hell.c src/gen_end.c src/gen_pool.c \
 *     src/mathx.c src/util.c src/json.c src/nbt.c src/compress.c src/zip.c src/datafix.c src/cpu.c -lz -lm
 *   ./build/genverify "$SAVES/New Worldtesta"     # SAVES: the saves/ folder of a vanilla game directory
 * (a BSD adds -I/usr/local/include -L/usr/local/lib, or /usr/pkg on NetBSD, where its zlib is a package). Windows,
 * in Git Bash: the same with clang from the bundled toolchain (export PATH="$PWD/tools/llvm-mingw-*-ucrt-x86_64/bin:
 * $PATH"), -o build/genverify.exe, and -Itools/deps/include -Ltools/deps/lib before -lz and -lws2_32 after it.
 *
 * Which saved chunks are usable at all. A chunk is only vanilla's generator output if nothing else wrote it:
 *   - its region-file zlib header must be vanilla's 78 9C (java.util.zip.Deflater at the default level). A chunk
 *     re-saved by anything else - SlopCraft's own old fixed-Huffman writer emitted 78 01 - is skipped, the same
 *     signature tests/test_deflate.c uses. --any-writer turns the check off.
 *   - TerrainPopulated must be set, and so must it be for every chunk in the 5x5 neighbourhood (see below).
 *   - no biome cell may still be -1, which means vanilla never ran generateChunk on the chunk.
 *
 * Usage: genverify <save-dir> [options]
 *   --dim D            only this dimension (0, -1, 1); may be repeated. Default: every dimension present.
 *   --mode biomes|full|terrain|both   default both. "biomes" needs no chunk generation and is fast enough for
 *                                every chunk of every world; "full" regenerates and populates; "terrain"
 *                                compares vanilla's TerrainPopulated = 0 chunks against gen_generate_chunk alone.
 *   --region-stride N  in full mode, use every Nth region file (default 1)
 *   --chunk-limit N    in full mode, stop after N chunks compared per dimension (default 0 = no limit)
 *   --pristine-only    in full mode, only compare chunks with InhabitedTime == 0
 *   --tile K           tile size for full mode (default 8; the tool generates (K+4)^2 chunks per tile). Bigger
 *                      tiles put more of the populate order inside one run and agree with vanilla a little more.
 *   --detail N         print the first N mismatching chunks in detail (default 5)
 *   --detail-min N / --detail-max N   only report chunks with that many differing blocks
 *   --dump-chunk CX CZ list every differing block of one chunk, with what is underneath
 *   --bedrock-detail N / --tile-detail N / --high-detail N Y   first N bedrock mismatches, unmatched vanilla tile
 *                      entities, or differences at or above height Y
 *   --no-settle        do not apply BlockFalling to our own output before comparing
 *   --emulate-break    run BlockLeaves/BlockLog.breakBlock during generation (see mask_unverifiable)
 *   --fresh-only       skip chunks a neighbour outlived on disk (Level.LastUpdate)
 *   --emit-oracle N [--emit-stride S]   print N rows of the VANILLA[] table in tests/test_gen.c
 *   --seed S           override level.dat's RandomSeed
 *   --generator NAME   override level.dat's generatorName
 *   --quiet            only the summary
 * Exit status is 0 when no chunk was classified as a generator divergence.
 *
 * The saves it reads are read-only: this tool never writes into a save directory.
 */
#include "../src/gen.h"
#include "../src/gen_biome.h"
#include "../src/world.h"
#include "../src/util.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <math.h>

/* ------------------------------------------------------------------ stubs for the linker (as tests/test_gen.c) */
BState block_state_from_legacy(int id, int meta) { return BS_MAKE(id, meta); }
BState bs_parse(const char *str) { (void)str; return BS_AIR; }
uint8_t *assets_load(const char *ns, const char *path, size_t *len) {
    char name[600];
    snprintf(name, sizeof name, "resources/assets/%s/%s", ns && *ns ? ns : "minecraft", path);
    return file_read(name, len);
}
int block_state_to_legacy(BState s, int *id) { if (id) *id = BS_ID(s); return BS_INDEX(s) & 15; }
Block *BLOCKS[4096];
int BLOCK_COUNT_MAX;
void section_recalc_refs(ChunkSection *s) {
    s->block_ref_count = 0;
    s->tick_ref_count = 0;
    for (int i = 0; i < 4096; i++) if (s->blocks[i]) s->block_ref_count++;
}
void entity_world_gen_spawning(World *w, int biome, int cx, int cz, JRandom *rand) {
    (void)w; (void)biome; (void)cx; (void)cz; (void)rand;
}
static long mobs_spawned;   /* structure mobs asked for; counted, not compared (entities move and de-spawn) */
struct Entity *entity_spawn_structure_mob(World *w, const char *name, double x, double y, double z, int profession) {
    (void)w; (void)name; (void)x; (void)y; (void)z; (void)profession;
    mobs_spawned++;
    return NULL;
}
struct Entity *entity_create_from_nbt(World *w, const Nbt *tag, int add_to_world) {
    (void)w; (void)tag; (void)add_to_world;
    mobs_spawned++;
    return NULL;
}
int entity_spawn_template(World *w, const Nbt *tag, float yaw) {   /* a structure template's entities: counted too */
    (void)yaw;
    entity_create_from_nbt(w, tag, 0);
    return 1;
}
void tile_spawner_mark_new(Nbt *t) { (void)t; }   /* tileentity.c: a new spawner's potentialSpawns link */
/* world.c: a template's registry numbers through the save's id maps - this world has none, so they stay */
void world_regids_template_translate(World *w, Nbt *root, int to_world) { (void)w; (void)root; (void)to_world; }

/* ------------------------------------------------------------------ fake world */
#define HCAP 65536
static Chunk *table[HCAP];
static long chunks_generated;

static uint32_t hsh(int cx, int cz) { return ((uint32_t)cx * 0x9E3779B1u ^ (uint32_t)cz * 0x85EBCA77u) & (HCAP - 1); }

Chunk *world_get_chunk_if_loaded(World *w, int cx, int cz) {
    (void)w;
    for (Chunk *c = table[hsh(cx, cz)]; c; c = c->hash_next)
        if (c->cx == cx && c->cz == cz) return c;
    return NULL;
}

static void fake_heightmap(Chunk *c) {
    for (int x = 0; x < 16; x++)
        for (int z = 0; z < 16; z++) {
            int h = 0;
            for (int y = 255; y >= 0; y--) {
                ChunkSection *s = c->sections[y >> 4];
                uint16_t v = s ? s->blocks[((y & 15) << 8) | (z << 4) | x] : 0;
                if (v && gen_light_opacity(v >> 4) != 0) { h = y + 1; break; }
            }
            c->height_map[(z << 4) | x] = h;
        }
}

Chunk *world_get_chunk(World *w, int cx, int cz) {
    Chunk *c = world_get_chunk_if_loaded(w, cx, cz);
    if (c) return c;
    gen_warm_structures(w->generator, w, cx, cz);
    c = gen_generate_chunk(w->generator, w, cx, cz);
    chunks_generated++;
    c->loaded = 1;
    uint32_t h = hsh(cx, cz);
    c->hash_next = table[h];
    table[h] = c;
    fake_heightmap(c);
    gen_populate_around(w->generator, w, cx, cz);
    return c;
}

/* Chunk.setBlockState calls block2.breakBlock(world, pos, oldState) whenever the block at a position changes to a
 * different block, and that runs during world generation too: a tree generator that puts a log or a leaf where
 * another tree's leaf or log already was makes BlockLeaves.breakBlock / BlockLog.breakBlock set CHECK_DECAY on
 * every decayable leaf around it. That is why vanilla's freshly generated chunks contain leaves with meta bit 8
 * set. src/blocks_terrain.c does this in the client (leaves_break / log_break); the block registry is not linked
 * here, so the two cases worldgen can hit are reproduced directly.
 * It is off by default (--emulate-break turns it on) because the bit it sets cannot be verified either way: the
 * very first tick of a loaded chunk runs BlockLeaves.updateTick, which clears CHECK_DECAY again on every leaf that
 * survives (BlockLeaves.java:121). A saved chunk's leaf meta is therefore a function of how long the chunk was
 * ticked, not of the generator, and the comparison masks bit 8 of leaf metadata out instead. */
static int emulate_break;
static int is_leaves_id(int id) { return id == B_LEAVES || id == B_LEAVES2; }
static uint16_t raw_block(World *w, int x, int y, int z) {
    if (y < 0 || y >= 256) return 0;
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (!c) return 0;
    ChunkSection *sec = c->sections[y >> 4];
    return sec ? sec->blocks[((y & 15) << 8) | ((z & 15) << 4) | (x & 15)] : 0;
}
static void raw_set(World *w, int x, int y, int z, uint16_t v) {
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (!c) return;
    ChunkSection *sec = c->sections[y >> 4];
    if (!sec) {
        sec = c->sections[y >> 4] = xcalloc(1, sizeof *sec);
        sec->y_base = (y >> 4) << 4;
    }
    sec->blocks[((y & 15) << 8) | ((z & 15) << 4) | (x & 15)] = v;
}
static int area_loaded(World *w, int x, int y, int z, int r) {
    if (y - r < 0 || y + r > 255) return 0;
    for (int cx = (x - r) >> 4; cx <= (x + r) >> 4; cx++)
        for (int cz = (z - r) >> 4; cz <= (z + r) >> 4; cz++)
            if (!world_get_chunk_if_loaded(w, cx, cz)) return 0;
    return 1;
}
static void mark_leaves_decay(World *w, int x, int y, int z, int r) {
    for (int dx = -r; dx <= r; dx++)
        for (int dy = -r; dy <= r; dy++)
            for (int dz = -r; dz <= r; dz++) {
                uint16_t v = raw_block(w, x + dx, y + dy, z + dz);
                if (!is_leaves_id(v >> 4) || (v & 8)) continue;
                raw_set(w, x + dx, y + dy, z + dz, (uint16_t)(v | 8));
            }
}

int world_set_state(World *w, int x, int y, int z, BState s, int flags) {
    (void)flags;
    if (y < 0 || y >= 256) return 0;
    Chunk *c = world_get_chunk(w, x >> 4, z >> 4);
    ChunkSection *sec = c->sections[y >> 4];
    if (!sec) {
        sec = c->sections[y >> 4] = xcalloc(1, sizeof *sec);
        sec->y_base = (y >> 4) << 4;
    }
    int id;
    int meta = block_state_to_legacy(s, &id);
    int idx = ((y & 15) << 8) | ((z & 15) << 4) | (x & 15);
    int old_id = sec->blocks[idx] >> 4;
    sec->blocks[idx] = (uint16_t)((id << 4) | meta);
    if (emulate_break && old_id != id) {      /* Chunk.setBlockState: breakBlock of the block that was there */
        if (is_leaves_id(old_id)) { if (area_loaded(w, x, y, z, 2)) mark_leaves_decay(w, x, y, z, 1); }
        else if (old_id == B_LOG || old_id == B_LOG2) { if (area_loaded(w, x, y, z, 5)) mark_leaves_decay(w, x, y, z, 4); }
    }
    int col = ((z & 15) << 4) | (x & 15);
    if (id && gen_light_opacity(id) && y + 1 > c->height_map[col]) c->height_map[col] = y + 1;
    return 1;
}

void world_check_light(World *w, int x, int y, int z) { (void)w; (void)x; (void)y; (void)z; }
void world_chunk_set_skylight_updated(World *w, Chunk *c) { (void)w; (void)c; }

int world_get_height(World *w, int x, int z) {
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    return c ? c->height_map[((z & 15) << 4) | (x & 15)] : 0;
}

int world_get_light_for(World *w, LightType t, int x, int y, int z) {
    if (t == LIGHT_BLOCK) return 0;
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (!c) return 15;
    return y >= c->height_map[((z & 15) << 4) | (x & 15)] ? 15 : 0;
}

static void world_reset(void) {
    for (int i = 0; i < HCAP; i++) {
        Chunk *c = table[i];
        while (c) {
            Chunk *n = c->hash_next;
            for (int s = 0; s < 16; s++) free(c->sections[s]);
            nbt_free(c->tile_entities_nbt);
            free(c);
            c = n;
        }
        table[i] = NULL;
    }
}

static uint16_t chunk_block(const Chunk *c, int x, int y, int z) {
    const ChunkSection *s = c->sections[y >> 4];
    return s ? s->blocks[((y & 15) << 8) | (z << 4) | x] : 0;
}

/* ------------------------------------------------------------------ block classification */
enum {
    K_IDENTICAL = 0, K_BIOME, K_TERRAIN, K_CAVE, K_ORE, K_FLUID, K_DECORATION, K_STRUCTURE, K_PLAYER, K_OTHER,
    K_COUNT
};
static const char *const KIND[K_COUNT] = {
    "identical", "biome", "terrain", "cave", "ore", "fluid", "decoration", "structure", "player-made", "other"
};

static int is_ore(int id) {
    return id == B_GOLD_ORE || id == B_IRON_ORE || id == B_COAL_ORE || id == B_LAPIS_ORE || id == B_DIAMOND_ORE ||
           id == B_REDSTONE_ORE || id == 74 /* lit_redstone_ore */ || id == B_EMERALD_ORE || id == B_QUARTZ_ORE ||
           id == B_MONSTER_EGG;
}
static int is_fluid(int id) {
    return id == B_WATER || id == B_FLOWING_WATER || id == B_LAVA || id == B_FLOWING_LAVA;
}
/* blocks the terrain / surface / carver stages place */
static int is_terrain(int id) {
    return id == B_STONE || id == B_GRASS || id == B_DIRT || id == B_BEDROCK || id == B_SAND || id == B_GRAVEL ||
           id == B_CLAY || id == B_SANDSTONE || id == B_RED_SANDSTONE || id == B_HARDENED_CLAY ||
           id == B_STAINED_HARDENED_CLAY || id == B_NETHERRACK || id == B_SOUL_SAND || id == B_END_STONE ||
           id == B_MYCELIUM || id == B_ICE || id == B_PACKED_ICE || id == B_SNOW || id == B_OBSIDIAN ||
           id == B_MAGMA || id == B_GLOWSTONE || id == 172 || id == B_COAL_BLOCK;
}
/* what the decoration stage plants */
static int is_decoration(int id) {
    return id == B_SAPLING || id == B_LOG || id == B_LOG2 || id == B_LEAVES || id == B_LEAVES2 || id == B_TALLGRASS ||
           id == B_DEADBUSH || id == B_YELLOW_FLOWER || id == B_RED_FLOWER || id == B_BROWN_MUSHROOM ||
           id == B_RED_MUSHROOM || id == B_BROWN_MUSHROOM_BLOCK || id == B_RED_MUSHROOM_BLOCK || id == B_CACTUS ||
           id == B_REEDS || id == B_PUMPKIN || id == B_MELON_BLOCK || id == B_PUMPKIN_STEM || id == B_MELON_STEM ||
           id == B_VINE || id == B_WATERLILY || id == B_COCOA || id == B_SNOW_LAYER || id == B_DOUBLE_PLANT ||
           id == B_NETHER_WART || id == B_CHORUS_PLANT || id == B_CHORUS_FLOWER || id == B_FIRE || id == B_BONE_BLOCK;
}
/* what the structure generators and dungeon/loot passes place */
static int is_structure(int id) {
    return id == B_COBBLESTONE || id == B_PLANKS || id == B_MOSSY_COBBLESTONE || id == B_STONEBRICK ||
           id == B_MOB_SPAWNER || id == B_CHEST || id == B_RAIL || id == B_GOLDEN_RAIL || id == B_WEB ||
           id == B_FENCE || id == B_SPRUCE_FENCE || id == B_BIRCH_FENCE || id == B_JUNGLE_FENCE ||
           id == B_DARK_OAK_FENCE || id == B_ACACIA_FENCE || id == B_FENCE_GATE || id == B_TORCH ||
           id == B_PRISMARINE || id == B_SEA_LANTERN || id == B_NETHER_BRICK || id == B_NETHER_BRICK_FENCE ||
           id == B_NETHER_BRICK_STAIRS || id == B_PURPUR_BLOCK || id == B_PURPUR_PILLAR || id == B_PURPUR_STAIRS ||
           id == B_PURPUR_SLAB || id == B_PURPUR_DOUBLE_SLAB || id == B_END_BRICKS || id == B_END_ROD ||
           id == B_END_PORTAL_FRAME || id == B_END_PORTAL || id == B_GRASS_PATH || id == B_FARMLAND ||
           id == B_WOODEN_SLAB || id == B_STONE_SLAB || id == B_DOUBLE_STONE_SLAB || id == B_OAK_STAIRS ||
           id == B_STONE_STAIRS || id == B_BRICK_STAIRS || id == B_STONE_BRICK_STAIRS || id == B_SPRUCE_STAIRS ||
           id == B_BIRCH_STAIRS || id == B_JUNGLE_STAIRS || id == B_ACACIA_STAIRS || id == B_DARK_OAK_STAIRS ||
           id == B_SANDSTONE_STAIRS || id == B_WOODEN_DOOR || id == B_SPRUCE_DOOR || id == B_BIRCH_DOOR ||
           id == B_JUNGLE_DOOR || id == B_ACACIA_DOOR || id == B_DARK_OAK_DOOR || id == B_LADDER ||
           id == B_IRON_BARS || id == B_GLASS_PANE || id == B_COBBLESTONE_WALL || id == B_BOOKSHELF ||
           id == B_CRAFTING_TABLE || id == B_FURNACE || id == B_LIT_FURNACE || id == B_BREWING_STAND ||
           id == B_CAULDRON || id == B_FLOWER_POT || id == B_CARPET || id == B_HAY_BLOCK || id == B_WOOL ||
           id == B_STAINED_GLASS || id == B_GLASS || id == B_TRAPDOOR || id == B_LEVER || id == B_TRIPWIRE ||
           id == B_TRIPWIRE_HOOK || id == B_STONE_PRESSURE_PLATE || id == B_WOODEN_PRESSURE_PLATE ||
           id == B_STANDING_SIGN || id == B_WALL_SIGN || id == B_BED || id == B_CARROTS || id == B_POTATOES ||
           id == B_WHEAT || id == B_BRICK_BLOCK || id == B_QUARTZ_BLOCK || id == B_DRAGON_EGG || id == B_SKULL ||
           id == B_HOPPER || id == B_BEACON;
}
/* blocks vanilla's generator never places anywhere: their presence is a player (or a mod) */
static int is_player_only(int id) {
    switch (id) {
    case 22:  /* lapis_block */ case 23: /* dispenser */ case 25: /* noteblock */ case 29: /* sticky_piston */
    case 33:  /* piston */ case 34: /* piston_head */ case 36: /* piston_extension */ case 41: /* gold_block */
    case 42:  /* iron_block */ case 46: /* tnt */ case 57: /* diamond_block */ case 75: /* unlit_redstone_torch */
    case 84:  /* jukebox */ case 93: case 94: /* repeater */ case 123: case 124: /* redstone_lamp */
    case 130: /* ender_chest */ case 133: /* emerald_block */ case 137: /* command_block */ case 143: /* wooden_button */
    case 145: /* anvil */ case 146: /* trapped_chest */ case 147: case 148: /* weighted pressure plates */
    case 149: case 150: /* comparator */ case 151: /* daylight_detector */ case 152: /* redstone_block */
    case 156: /* quartz_stairs */ case 157: /* activator_rail */ case 158: /* dropper */ case 160: /* stained_glass_pane */
    case 165: /* slime */ case 167: /* iron_trapdoor */ case 176: case 177: /* banners */ case 178: /* daylight inv */
    case 180: /* red_sandstone_stairs */ case 181: case 182: /* stone_slab2 */ case 183: case 184: case 185:
    case 186: case 187: /* fence gates */ case 207: /* beetroots */ case 210: /* repeating_command_block */
    case 211: /* chain_command_block */ case 212: /* frosted_ice */ case 214: /* nether_wart_block */
    case 215: /* red_nether_brick */ case 218: /* observer */ case 219: case 220: case 221: case 222: case 223:
    case 224: case 225: case 226: case 227: case 228: case 229: case 230: case 231: case 232: case 233: case 234:
    /* shulker boxes */ case 235: case 236: case 237: case 238: case 239: case 240: case 241: case 242: case 243:
    case 244: case 245: case 246: case 247: case 248: case 249: case 250: /* glazed terracotta, structure block */
    case 251: case 252: case 255:
        return 1;
    default: return 0;
    }
}

/* The "skeleton": air / liquid / natural-solid, ignoring which natural solid it is. Ore, dirt and stone-variant
 * blobs from populate all map to the same class, so a skeleton mismatch means the terrain noise, the surface
 * builder or a carver put solid where vanilla has air (or the other way round) - never a decoration difference.
 * Returns -1 for a block outside the natural palette (a plant, a structure, a player's build): those are skipped. */
static int skeleton_class(int id) {
    if (id == B_AIR) return 0;
    if (is_fluid(id)) return 2;
    switch (id) {
    case B_STONE: case B_GRASS: case B_DIRT: case B_BEDROCK: case B_SAND: case B_GRAVEL: case B_CLAY:
    case B_SANDSTONE: case B_RED_SANDSTONE: case B_HARDENED_CLAY: case B_STAINED_HARDENED_CLAY: case B_MYCELIUM:
    case B_NETHERRACK: case B_SOUL_SAND: case B_END_STONE: case B_OBSIDIAN: case B_MAGMA: case B_GLOWSTONE:
    case B_ICE: case B_PACKED_ICE: case B_SNOW: case B_COAL_BLOCK: case B_MONSTER_EGG:
    case B_GOLD_ORE: case B_IRON_ORE: case B_COAL_ORE: case B_LAPIS_ORE: case B_DIAMOND_ORE:
    case B_REDSTONE_ORE: case 74: case B_EMERALD_ORE: case B_QUARTZ_ORE:
        return 1;
    default: return -1;
    }
}

/* Leaves carry CHECK_DECAY in meta bit 8. The generator always places leaves with it clear (every
 * WorldGen*Tree's leaf state is .withProperty(CHECK_DECAY, false)), a breakBlock next to them sets it and the
 * first BlockLeaves.updateTick clears it again, so the saved value says how long the chunk was ticked, not what
 * the generator produced. Mask it out. */
static long masked_leaf, masked_fluid;
static uint16_t mask_unverifiable(uint16_t v) {
    int id = v >> 4;
    if (is_leaves_id(id)) { if (v & 8) masked_leaf++; return (uint16_t)(v & ~8u); }
    /* Flowing vs still and the flow level are a BlockDynamicLiquid tick away: WorldGenLiquids and WorldGenLakes
     * place flowing water / flowing lava, and the first tick of the chunk turns what cannot spread into the still
     * block. Compare "there is water here" / "there is lava here" instead. */
    if (id == B_FLOWING_WATER) { masked_fluid++; return (uint16_t)(B_WATER << 4); }
    if (id == B_FLOWING_LAVA) { masked_fluid++; return (uint16_t)(B_LAVA << 4); }
    if (id == B_WATER || id == B_LAVA) return (uint16_t)(id << 4);
    return v;
}

/* Which stage of populate placed this block. ChunkGeneratorOverworld.populate runs the structures, then the
 * water/lava lakes and dungeons, then Biome.decorate -> BiomeDecorator.genDecorations, whose order is:
 * generateOres, sand disks, clay, gravel disks, trees, big mushrooms, flowers, grass, dead bushes, water lilies,
 * mushrooms, reeds, pumpkins, cactus, water springs, lava springs; then the ice/snow sweep. Everything a chunk's
 * populate draws comes off one Random, so the EARLIEST stage that differs is where the two streams parted. */
enum { ST_PRE = 0, ST_ORE, ST_DISK, ST_TREE, ST_PLANT, ST_SPRING, ST_SNOW, ST_UNKNOWN, ST_COUNT };
static const char *const STAGE[ST_COUNT] = {
    "structures/lakes/dungeons", "ores and blobs", "sand+clay disks", "trees", "plants", "springs", "ice/snow", "?"
};
static int stage_of(int id) {
    switch (id) {
    case B_COBBLESTONE: case B_MOSSY_COBBLESTONE: case B_MOB_SPAWNER: case B_CHEST: case B_PLANKS: case B_RAIL:
    case B_GOLDEN_RAIL: case B_WEB: case B_FENCE: case B_TORCH: case B_STONEBRICK: case B_OBSIDIAN:
    case B_PRISMARINE: case B_SEA_LANTERN: case B_GRASS_PATH: case B_FARMLAND: case B_MONSTER_EGG:
    case B_END_PORTAL_FRAME: case B_IRON_BARS: case B_LADDER: case B_STONE_SLAB: case B_OAK_STAIRS:
        return ST_PRE;
    case B_DIRT: case B_GOLD_ORE: case B_IRON_ORE: case B_COAL_ORE: case B_LAPIS_ORE: case B_DIAMOND_ORE:
    case B_REDSTONE_ORE: case 74: case B_EMERALD_ORE: case B_QUARTZ_ORE:
        return ST_ORE;
    case B_SAND: case B_CLAY: case B_GRAVEL:
        return ST_DISK;
    case B_LOG: case B_LOG2: case B_LEAVES: case B_LEAVES2: case B_COCOA: case B_VINE:
    case B_BROWN_MUSHROOM_BLOCK: case B_RED_MUSHROOM_BLOCK:
        return ST_TREE;
    case B_TALLGRASS: case B_DEADBUSH: case B_YELLOW_FLOWER: case B_RED_FLOWER: case B_DOUBLE_PLANT:
    case B_BROWN_MUSHROOM: case B_RED_MUSHROOM: case B_WATERLILY: case B_REEDS: case B_PUMPKIN: case B_CACTUS:
    case B_MELON_BLOCK: case B_NETHER_WART: case B_CHORUS_PLANT: case B_CHORUS_FLOWER:
        return ST_PLANT;
    case B_WATER: case B_FLOWING_WATER: case B_LAVA: case B_FLOWING_LAVA: case B_FIRE:
        return ST_SPRING;
    case B_ICE: case B_SNOW_LAYER:
        return ST_SNOW;
    case B_STONE:                       /* stone variants are the granite / diorite / andesite blobs */
        return ST_ORE;
    default: return ST_UNKNOWN;
    }
}

/* Priority order matters: an ore is an ore even though it is also "terrain-like". */
static int classify_pair(int vid, int oid, int y, int surface) {
    if (is_player_only(vid) || is_player_only(oid)) return K_PLAYER;
    if (is_ore(vid) || is_ore(oid)) return K_ORE;
    if (is_structure(vid) || is_structure(oid)) return K_STRUCTURE;
    if (is_decoration(vid) || is_decoration(oid)) return K_DECORATION;
    if (is_fluid(vid) || is_fluid(oid)) return K_FLUID;
    if ((vid == B_AIR || oid == B_AIR) && y < surface - 2) return K_CAVE;
    if (is_terrain(vid) || is_terrain(oid)) return K_TERRAIN;
    return K_OTHER;
}

/* ------------------------------------------------------------------ region file reading */
typedef struct { uint8_t *data; size_t len; } Blob;

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* Was this chunk last written by vanilla? java.util.zip.Deflater at its default level writes the zlib header
 * 78 9C; SlopCraft's own old fixed-Huffman writer emitted 78 01, and any other writer leaves its own header.
 * A chunk re-saved by something other than the vanilla client is not vanilla generator output any more (its
 * content may have been round-tripped faithfully, but nothing proves it), so those are counted and skipped.
 * tests/test_deflate.c uses the same signature. */
static long nonvanilla_chunks;
static int vanilla_only = 1;      /* --any-writer turns the check off */
static int vanilla_written(const Blob *r, int idx) {
    if (r->len < 8192) return 0;
    uint32_t o = be32(r->data + idx * 4);
    if (!o) return 0;
    size_t start = (size_t)(o >> 8) * 4096;
    if (start + 7 > r->len) return 0;
    return r->data[start + 4] == 2 && r->data[start + 5] == 0x78 && r->data[start + 6] == 0x9C;
}

/* The saved chunk at index (x + z*32) of a region file, decompressed and parsed. NULL when the slot is empty. */
static Nbt *region_chunk(const Blob *r, int idx) {
    if (r->len < 8192) return NULL;
    uint32_t o = be32(r->data + idx * 4);
    if (!o) return NULL;
    size_t start = (size_t)(o >> 8) * 4096;
    if (start + 5 > r->len) return NULL;
    uint32_t n = be32(r->data + start);
    int type = r->data[start + 4];
    if (n <= 1 || start + 4 + n > r->len) return NULL;
    size_t un = 0;
    uint8_t *raw = type == 1 ? gzip_decompress(r->data + start + 5, n - 1, &un)
                             : zlib_decompress(r->data + start + 5, n - 1, &un);
    if (!raw) return NULL;
    Nbt *t = nbt_parse(raw, un);
    free(raw);
    return t;
}

/* Blocks of a saved chunk as (id << 4) | meta, index y<<12 | z<<8 ... flattened to [y][z][x]. */
typedef struct {
    uint16_t blocks[256][256];     /* [y][ (z<<4)|x ] */
    uint8_t biomes[256];
    int32_t heightmap[256];
    int has_heightmap, has_biomes, incomplete;
    int populated, light_populated;
    long long inhabited;
    const Nbt *tiles, *entities;
} SavedChunk;

static int nib(const uint8_t *a, int i) { return (i & 1) ? a[i >> 1] >> 4 : a[i >> 1] & 15; }

static int saved_chunk_read(const Nbt *root, SavedChunk *sc, int *ocx, int *ocz) {
    const Nbt *lvl = nbt_get(root, "Level");
    if (!lvl) return 0;
    memset(sc, 0, sizeof *sc);
    *ocx = (int)nbt_int(lvl, "xPos", 0);
    *ocz = (int)nbt_int(lvl, "zPos", 0);
    sc->populated = (int)nbt_int(lvl, "TerrainPopulated", 0);
    sc->light_populated = (int)nbt_int(lvl, "LightPopulated", 0);
    sc->inhabited = (long long)nbt_int(lvl, "InhabitedTime", 0);
    const Nbt *b = nbt_get(lvl, "Biomes");
    if (b && b->type == TAG_BYTE_ARRAY && b->count == 256) {
        memcpy(sc->biomes, b->bytes, 256);
        sc->has_biomes = 1;
        /* Chunk fills blockBiomeArray with -1 and the generator overwrites all 256 cells, so a cell still at 255
         * means this chunk never went through ChunkGenerator*.generateChunk: it is an empty chunk the server
         * created because something wrote a block into ungenerated space. Not an oracle. */
        for (int i = 0; i < 256; i++) if (sc->biomes[i] == 255) { sc->incomplete = 1; break; }
    }
    const Nbt *hm = nbt_get(lvl, "HeightMap");
    if (hm && hm->type == TAG_INT_ARRAY && hm->count == 256) {
        memcpy(sc->heightmap, hm->ints, 256 * sizeof(int32_t));
        sc->has_heightmap = 1;
    }
    sc->tiles = nbt_get(lvl, "TileEntities");
    sc->entities = nbt_get(lvl, "Entities");
    const Nbt *secs = nbt_get(lvl, "Sections");
    if (!secs || secs->type != TAG_LIST) return 0;
    for (int i = 0; i < secs->count; i++) {
        const Nbt *s = secs->children[i];
        int sy = (int)nbt_int(s, "Y", -1);
        if (sy < 0 || sy > 15) continue;
        const Nbt *bl = nbt_get(s, "Blocks"), *da = nbt_get(s, "Data"), *ad = nbt_get(s, "Add");
        if (!bl || bl->type != TAG_BYTE_ARRAY || bl->count != 4096) continue;
        for (int j = 0; j < 4096; j++) {
            int id = bl->bytes[j];
            if (ad && ad->type == TAG_BYTE_ARRAY && ad->count == 2048) id |= nib(ad->bytes, j) << 8;
            int meta = (da && da->type == TAG_BYTE_ARRAY && da->count == 2048) ? nib(da->bytes, j) : 0;
            sc->blocks[(sy << 4) | (j >> 8)][j & 255] = (uint16_t)((id << 4) | meta);
        }
    }
    return 1;
}

/* ------------------------------------------------------------------ comparison */
typedef struct {
    long chunks, identical, ambiguous, diverged, skipped_unpopulated, skipped_stale;
    long pristine, pristine_identical, pristine_diverged;
    long biome_chunks, biome_bad, biome_cells, biome_cells_bad, biome_cells_unset;
    long heightmap_bad;
    long kind_chunks[K_COUNT];          /* chunks whose dominant differing-block kind is K */
    long kind_blocks[K_COUNT];
    long pristine_kind_chunks[K_COUNT];
    long tiles_v, tiles_o, tiles_matched;
    long blocks_compared, blocks_diff;
    long cols, col_top_bad, y_hist[16];
    long skel, skel_bad, skel_rock_bad, skel_rock_y[16], bedrock, bedrock_bad;
    double gen_ms;
} Stats;

static int detail_budget = 5;
static long detail_max = 1 << 30, detail_min;   /* only report chunks in this differing-block range */
static int dump_cx, dump_cz, dump_on;     /* --dump-chunk: list every differing block of one chunk */
static int bedrock_detail;                /* --bedrock-detail N: print the first N bedrock mismatches */
static int tile_detail;
static int high_detail, high_y = 1000;    /* --high-detail N Y: print the first N differences at or above Y */
static int fresh_only;                    /* --fresh-only: skip chunks a neighbour outlived on disk */
static int quiet;
static long diff_hist[7];                 /* chunks by differing-block count: 0, 1, 2-9, 10-99, 100-999, 1k-9k, 10k+ */
static long stage_hist[9];                /* chunks by the earliest populate stage that differs */
/* census of every block state over the compared chunks: equal totals with unequal positions mean the populate
 * Random ran out of step; unequal totals mean a wrong count, height range or condition. */
static long census_v[4096 * 16], census_o[4096 * 16];

/* transitions seen, for the report: vanilla (id:meta) -> ours */
#define NTRANS 512
static struct { int v, o; long n; } trans[NTRANS];
static void note_trans(int v, int o) {
    for (int i = 0; i < NTRANS; i++) {
        if (trans[i].n && (trans[i].v != v || trans[i].o != o)) continue;
        trans[i].v = v; trans[i].o = o; trans[i].n++;
        return;
    }
}
typedef struct { int v, o; long n; } Trans;
static int trans_cmp(const void *a, const void *b) {
    long d = ((const Trans *)b)->n - ((const Trans *)a)->n;
    return d < 0 ? -1 : d > 0 ? 1 : 0;
}

/* --emit-oracle N: print N rows of a C table for tests/test_gen.c, taken straight out of vanilla's region files.
 * Only the two things a saved chunk records that nothing after generation can touch are emitted:
 *   biome_hash    - Chunk.blockBiomeArray, written once by ChunkGeneratorOverworld.generateChunk
 *   bedrock_hash  - which of the 256*5 cells at y 0..4 are bedrock (Biome.generateBiomeTerrain draws
 *                   rand.nextInt(5) per column per y; populate never replaces bedrock)
 * Both are reproducible from gen_provider_biomes / gen_generate_chunk alone, so the test needs no populate. */
static int emit_oracle, emit_stride = 97;
static int64_t emit_seed;
static int emit_dim;
static uint32_t fnv(const uint8_t *p, size_t n) {
    uint32_t h = 2166136261u;
    while (n--) h = (h ^ *p++) * 16777619u;
    return h;
}
static void emit_oracle_row(const SavedChunk *sc, int cx, int cz) {
    static long seen;
    if (emit_oracle <= 0 || seen++ % emit_stride) return;
    emit_oracle--;
    uint8_t bed[256 * 5];
    for (int y = 0; y < 5; y++)
        for (int i = 0; i < 256; i++) bed[y * 256 + i] = (sc->blocks[y][i] >> 4) == B_BEDROCK;
    printf("    {%lldLL, %d, %d, %d, 0x%08xu, 0x%08xu},\n", (long long)emit_seed, emit_dim, cx, cz,
           fnv(sc->biomes, 256), fnv(bed, sizeof bed));
}

static void compare_chunk(const SavedChunk *sc, const Chunk *c, int cx, int cz, Stats *S) {
    emit_oracle_row(sc, cx, cz);
    int kb[K_COUNT] = {0};
    long ndiff = 0;
    int biome_bad = 0;
    int first_x = -1, first_y = -1, first_z = -1, first_v = 0, first_o = 0;
    int earliest_stage = ST_COUNT;

    if (sc->has_biomes) {
        S->biome_chunks++;
        for (int i = 0; i < 256; i++) {
            if (sc->biomes[i] == 255) { S->biome_cells_unset++; continue; }   /* never resolved by vanilla */
            S->biome_cells++;
            if (sc->biomes[i] != c->biomes[i]) { biome_bad++; S->biome_cells_bad++; }
        }
        if (biome_bad) S->biome_bad++;
    }
    /* surface per column, from vanilla's own heightmap when present */
    int surf[256];
    for (int i = 0; i < 256; i++) surf[i] = sc->has_heightmap ? sc->heightmap[i] : 64;
    /* top non-air block per column: the coarsest "is the terrain the same shape" signal there is */
    for (int i = 0; i < 256; i++) {
        int tv = -1, to = -1;
        for (int y = 255; y >= 0; y--) if (sc->blocks[y][i]) { tv = y; break; }
        for (int y = 255; y >= 0; y--) if (chunk_block(c, i & 15, y, i >> 4)) { to = y; break; }
        S->cols++;
        if (tv != to) S->col_top_bad++;
    }

    for (int y = 0; y < 256; y++)
        for (int i = 0; i < 256; i++) {
            int x = i & 15, z = i >> 4;
            uint16_t v = mask_unverifiable(sc->blocks[y][i]), o = mask_unverifiable(chunk_block(c, x, y, z));
            S->blocks_compared++;
            census_v[v]++;
            census_o[o]++;
            int sv = skeleton_class(v >> 4), so = skeleton_class(o >> 4);
            if (sv >= 0 && so >= 0) {
                S->skel++;
                if (sv != so) {
                    S->skel_bad++;
                    /* solid vs air with no fluid on either side: the one difference no fluid tick and no falling
                     * block can explain, i.e. the terrain noise, the surface builder, a carver or an ore blob */
                    if (sv != 2 && so != 2) { S->skel_rock_bad++; S->skel_rock_y[y >> 4]++; }
                }
            }
            if ((v >> 4) == B_BEDROCK || (o >> 4) == B_BEDROCK) {
                S->bedrock++;
                if ((v >> 4) != (o >> 4)) {
                    S->bedrock_bad++;
                    if (bedrock_detail > 0) {
                        bedrock_detail--;
                        printf("   bedrock differs at (%d,%d,%d): vanilla %d:%d ours %d:%d (chunk %d,%d,"
                               " InhabitedTime %lld)\n", cx * 16 + x, y, cz * 16 + z, v >> 4, v & 15, o >> 4,
                               o & 15, cx, cz, sc->inhabited);
                    }
                }
            }
            if (v == o) continue;
            S->blocks_diff++;
            ndiff++;
            int k = classify_pair(v >> 4, o >> 4, y, surf[i]);
            kb[k]++;
            S->y_hist[y >> 4]++;
            int sv2 = stage_of(v >> 4), so2 = stage_of(o >> 4);
            int st = sv2 < so2 ? sv2 : so2;                  /* ST_UNKNOWN is last, so the known side wins */
            if (st < earliest_stage) earliest_stage = st;
            note_trans(v, o);
            if (first_y < 0) { first_x = x; first_y = y; first_z = z; first_v = v; first_o = o; }
            if (y >= high_y && high_detail > 0) {
                high_detail--;
                printf("   high difference at (%d,%d,%d): vanilla %d:%d ours %d:%d (chunk %d,%d)\n", cx * 16 + x, y,
                       cz * 16 + z, v >> 4, v & 15, o >> 4, o & 15, cx, cz);
            }
        }

    S->chunks++;
    if (!sc->inhabited) S->pristine++;
    diff_hist[ndiff == 0 ? 0 : ndiff == 1 ? 1 : ndiff < 10 ? 2 : ndiff < 100 ? 3 : ndiff < 1000 ? 4
               : ndiff < 10000 ? 5 : 6]++;
    if (ndiff) stage_hist[earliest_stage]++;
    if (dump_on && cx == dump_cx && cz == dump_cz) {
        printf("   dump of chunk %d,%d (%ld differing blocks):\n", cx, cz, ndiff);
        for (int y = 0; y < 256; y++)
            for (int i = 0; i < 256; i++) {
                uint16_t v = sc->blocks[y][i], o = chunk_block(c, i & 15, y, i >> 4);
                if (v == o) continue;
                int below_v = y ? sc->blocks[y - 1][i] : 0, below_o = y ? chunk_block(c, i & 15, y - 1, i >> 4) : 0;
                printf("      (%d,%d,%d) vanilla %d:%d ours %d:%d   below: vanilla %d:%d ours %d:%d\n",
                       cx * 16 + (i & 15), y, cz * 16 + (i >> 4), v >> 4, v & 15, o >> 4, o & 15,
                       below_v >> 4, below_v & 15, below_o >> 4, below_o & 15);
            }
    }

    int dom = K_IDENTICAL;
    if (biome_bad) dom = K_BIOME;
    else if (ndiff) {
        int best = 0;
        for (int k = 1; k < K_COUNT; k++) if (kb[k] > kb[best]) best = k;
        dom = best;
    }
    for (int k = 0; k < K_COUNT; k++) S->kind_blocks[k] += kb[k];

    if (dom == K_IDENTICAL) {
        S->identical++;
        if (!sc->inhabited) S->pristine_identical++;
        return;
    }
    S->kind_chunks[dom]++;
    if (!sc->inhabited) S->pristine_kind_chunks[dom]++;
    /* K_PLAYER and K_STRUCTURE-at-surface on a visited chunk are what a player build looks like; a biome, terrain,
     * cave or ore difference cannot be made by a player at all (they can mine stone, but not turn stone into
     * a different ore, or move a biome), so those count as divergence wherever they are. */
    int generator_kind = dom == K_BIOME || dom == K_TERRAIN || dom == K_CAVE || dom == K_ORE || dom == K_FLUID;
    if (generator_kind || !sc->inhabited) {
        S->diverged++;
        if (!sc->inhabited) S->pristine_diverged++;
        if (detail_budget > 0 && !quiet && ndiff <= detail_max && ndiff >= detail_min) {
            detail_budget--;
            printf("   chunk %d,%d: %ld blocks differ (%s dominant), biome cells bad %d, InhabitedTime %lld\n",
                   cx, cz, ndiff, KIND[dom], biome_bad, sc->inhabited);
            printf("      first at (%d,%d,%d): vanilla %d:%d, ours %d:%d   [", cx * 16 + first_x, first_y,
                   cz * 16 + first_z, first_v >> 4, first_v & 15, first_o >> 4, first_o & 15);
            for (int k = 1; k < K_COUNT; k++) if (kb[k]) printf(" %s=%d", KIND[k], kb[k]);
            printf(" ]\n");
        }
    } else {
        S->ambiguous++;
    }

    /* tile entities: position + id, ignoring contents (chests are filled from loot tables at open time) */
    int nv = sc->tiles && sc->tiles->type == TAG_LIST ? sc->tiles->count : 0;
    int no = c->tile_entities_nbt ? c->tile_entities_nbt->count : 0;
    S->tiles_v += nv;
    S->tiles_o += no;
    for (int i = 0; i < nv; i++) {
        const Nbt *t = sc->tiles->children[i];
        int tx = (int)nbt_int(t, "x", 0), ty = (int)nbt_int(t, "y", 0), tz = (int)nbt_int(t, "z", 0);
        const char *id = nbt_string(t, "id", "");
        int found = 0;
        for (int j = 0; j < no; j++) {
            const Nbt *u = c->tile_entities_nbt->children[j];
            if ((int)nbt_int(u, "x", 1) == tx && (int)nbt_int(u, "y", 1) == ty && (int)nbt_int(u, "z", 1) == tz &&
                !strcmp(nbt_string(u, "id", "?"), id)) { S->tiles_matched++; found = 1; break; }
        }
        if (!found && tile_detail > 0) {
            tile_detail--;
            printf("   vanilla tile entity with no counterpart: %s at (%d,%d,%d) in chunk %d,%d\n", id, tx, ty, tz,
                   cx, cz);
        }
    }
}

/* ------------------------------------------------------------------ which chunks vanilla actually populated
 * Vanilla only runs populate(cx,cz) once chunks (cx..cx+1, cz..cz+1) all exist, so at the edge of the explored
 * area there are chunks vanilla never populated - and a compared chunk next to one of those is missing the
 * decoration that populate would have spilled into it, while our re-generation populates everything. Comparing
 * such a chunk would report a difference that is an artefact of where the player stopped walking, not a bug.
 * So the dimension is scanned once up front for the set of populated chunks, and only chunks whose whole 5x5
 * neighbourhood is populated are compared. (5x5, not 3x3: the populate of (cx-1,cz-1) is itself only correct
 * when its own 2x2 exists, and a few features - big trees, lakes, mansions - reach two chunks out.) */
#define PCAP (1 << 22)
static uint64_t *pop_set;                 /* open-addressed set of ((cx+2^31)<<32 | (cz+2^31)) + 1, 0 = empty */
static int64_t *pop_last;                 /* the chunk's Level.LastUpdate, in the same slot */
static long pop_count;
static uint64_t pkey(int cx, int cz) {
    return ((uint64_t)(uint32_t)cx << 32 | (uint32_t)cz) + 1;
}
static size_t pslot(uint64_t k) {
    k *= 0x9E3779B97F4A7C15ull;
    return (size_t)(k >> 40) & (PCAP - 1);
}
static void pop_add(int cx, int cz, int64_t last) {
    uint64_t k = pkey(cx, cz);
    size_t i = pslot(k);
    while (pop_set[i] && pop_set[i] != k) i = (i + 1) & (PCAP - 1);
    if (!pop_set[i]) { pop_set[i] = k; pop_count++; }
    pop_last[i] = last;
}
static int pop_has(int cx, int cz) {
    uint64_t k = pkey(cx, cz);
    size_t i = pslot(k);
    while (pop_set[i] && pop_set[i] != k) i = (i + 1) & (PCAP - 1);
    return pop_set[i] == k;
}
static int64_t pop_get_last(int cx, int cz) {
    uint64_t k = pkey(cx, cz);
    size_t i = pslot(k);
    while (pop_set[i] && pop_set[i] != k) i = (i + 1) & (PCAP - 1);
    return pop_set[i] == k ? pop_last[i] : 0;
}
static int pop_neighbourhood(int cx, int cz, int r) {
    for (int dz = -r; dz <= r; dz++)
        for (int dx = -r; dx <= r; dx++) if (!pop_has(cx + dx, cz + dz)) return 0;
    return 1;
}
/* A chunk on disk is only a complete oracle if it was written after every neighbour that populate lets write
 * into it. Level.LastUpdate is the world tick at which AnvilChunkLoader wrote the chunk, so a chunk whose
 * neighbour was saved later may be missing that neighbour's decoration: the neighbour was populated after this
 * chunk had already been saved and unloaded, and the session ended before the chunk was written again. Worlds
 * played for a few seconds are full of these. */
static int pop_fresh(int cx, int cz, int r) {
    int64_t mine = pop_get_last(cx, cz);
    for (int dz = -r; dz <= r; dz++)
        for (int dx = -r; dx <= r; dx++) if (pop_get_last(cx + dx, cz + dz) > mine) return 0;
    return 1;
}
/* TerrainPopulated of one saved chunk, without decompressing the block data twice: we still have to inflate the
 * whole chunk, so just parse it and read the flag. */
static void prescan_region(const Blob *r) {
    for (int idx = 0; idx < 1024; idx++) {
        Nbt *root = region_chunk(r, idx);
        if (!root) continue;
        const Nbt *lvl = nbt_get(root, "Level");
        if (lvl && nbt_int(lvl, "TerrainPopulated", 0) && nbt_get(lvl, "Sections"))
            pop_add((int)nbt_int(lvl, "xPos", 0), (int)nbt_int(lvl, "zPos", 0), nbt_int(lvl, "LastUpdate", 0));
        nbt_free(root);
    }
}

/* ------------------------------------------------------------------ driving the generator over a save */
typedef struct {
    char dir[1024];
    int64_t seed;
    char generator[64], options[1024];
    int map_features;
    int spawn_x, spawn_z;
} SaveInfo;

static int read_level_dat(const char *save, SaveInfo *si, int64_t seed_override, const char *gen_override) {
    char p[1100];
    Nbt *root = NULL;
    snprintf(p, sizeof p, "%s/level.dat", save);
    root = nbt_load_gzip(p);
    if (!root) {                       /* a truncated or non-gzip level.dat: fall back to level.dat_old */
        snprintf(p, sizeof p, "%s/level.dat_old", save);
        root = nbt_load_gzip(p);
        if (root) printf("   (level.dat unreadable, using level.dat_old)\n");
    }
    if (!root) return 0;
    const Nbt *d = nbt_get(root, "Data");
    if (!d) { nbt_free(root); return 0; }
    snprintf(si->dir, sizeof si->dir, "%s", save);
    si->seed = nbt_int(d, "RandomSeed", 0);
    snprintf(si->generator, sizeof si->generator, "%s", nbt_string(d, "generatorName", "default"));
    snprintf(si->options, sizeof si->options, "%s", nbt_string(d, "generatorOptions", ""));
    si->map_features = (int)nbt_int(d, "MapFeatures", 1);
    si->spawn_x = (int)nbt_int(d, "SpawnX", 0);
    si->spawn_z = (int)nbt_int(d, "SpawnZ", 0);
    if (seed_override) si->seed = seed_override;
    if (gen_override) snprintf(si->generator, sizeof si->generator, "%s", gen_override);
    nbt_free(root);
    return 1;
}

/* biome-only pass: no chunk generation, so it can run over every chunk of every world */
static void biome_pass(ChunkGenerator *g, const Blob *r, Stats *S) {
    for (int idx = 0; idx < 1024; idx++) {
        if (vanilla_only && be32(r->data + idx * 4) && !vanilla_written(r, idx)) { nonvanilla_chunks++; continue; }
        Nbt *root = region_chunk(r, idx);
        if (!root) continue;
        SavedChunk *sc = malloc(sizeof *sc);
        int cx, cz;
        if (saved_chunk_read(root, sc, &cx, &cz) && sc->has_biomes) {
            int mine[256];
            gen_provider_biomes(g, cx * 16, cz * 16, 16, 16, mine);
            int bad = 0;
            for (int i = 0; i < 256; i++) {
                /* Chunk's constructor fills blockBiomeArray with (byte)-1 and Chunk.getBiome resolves a cell
                 * lazily, so 255 means "vanilla never wrote this cell" (an empty chunk the server created but
                 * never generated). Those cells are not vanilla generator output and are counted apart. */
                if (sc->biomes[i] == 255) { S->biome_cells_unset++; continue; }
                S->biome_cells++;
                /* BiomeProvider.getBiomes writes [x + z*16]; the chunk's Biomes array is [z*16 + x] too
                 * (ChunkGeneratorOverworld copies it straight across) */
                if ((uint8_t)mine[i] != sc->biomes[i]) { bad++; S->biome_cells_bad++; }
            }
            S->biome_chunks++;
            if (bad) {
                S->biome_bad++;
                if (detail_budget > 0 && !quiet) {
                    detail_budget--;
                    int i = 0;
                    while (i < 256 && (uint8_t)mine[i] == sc->biomes[i]) i++;
                    printf("   biome mismatch chunk %d,%d: %d/256 cells; first at (%d,%d) vanilla %d (%s) ours %d (%s)\n",
                           cx, cz, bad, cx * 16 + (i & 15), cz * 16 + (i >> 4), sc->biomes[i],
                           gen_biome_name(sc->biomes[i]), mine[i], gen_biome_name(mine[i]));
                }
            }
        }
        free(sc);
        nbt_free(root);
    }
}

/* Chunks vanilla saved with TerrainPopulated = 0 hold exactly what ChunkGenerator*.generateChunk produced -
 * terrain, surface blocks, caves, ravines and structure pieces, and nothing from populate. They are the cleanest
 * oracle in a save: no decoration, no ores, and (being at the edge of the generated area) never player-touched.
 * This pass compares them against gen_generate_chunk alone. */
static void terrain_pass(World *w, ChunkGenerator *g, const Blob *r, Stats *S) {
    static SavedChunk *sc;
    if (!sc) sc = malloc(sizeof *sc);
    for (int idx = 0; idx < 1024; idx++) {
        Nbt *root = region_chunk(r, idx);
        if (!root) continue;
        int cx, cz;
        if (saved_chunk_read(root, sc, &cx, &cz) && !sc->populated) {
            gen_warm_structures(g, w, cx, cz);
            Chunk *c = gen_generate_chunk(g, w, cx, cz);
            fake_heightmap(c);
            compare_chunk(sc, c, cx, cz, S);
            for (int s = 0; s < 16; s++) free(c->sections[s]);
            nbt_free(c->tile_entities_nbt);
            free(c);
        }
        nbt_free(root);
    }
}

/* BlockFalling: sand, gravel and concrete powder placed over a cave or a lake are given a scheduled block update
 * by Chunk.setBlockState -> BlockFalling.onBlockAdded, and the first time the chunk ticks, checkFallable moves
 * them down to the first block they cannot fall through (Material AIR / WATER / LAVA, or fire). Vanilla's saved
 * chunks are therefore always "settled", and a generator that produced exactly vanilla's blocks still looks
 * different unless the same settling is applied. Run bottom-up so a stack collapses in one sweep, as the
 * per-block ticks do. */
static int can_fall_through(int id) {
    return id == B_AIR || id == B_WATER || id == B_FLOWING_WATER || id == B_LAVA || id == B_FLOWING_LAVA ||
           id == B_FIRE;
}
static int is_falling_block(int id) { return id == B_SAND || id == B_GRAVEL || id == 252 /* concrete powder */; }
static long settled_blocks;
static int settle = 1;                     /* --no-settle turns it off */
static void settle_falling(World *w, int cx, int cz) {
    Chunk *c = world_get_chunk_if_loaded(w, cx, cz);
    if (!c) return;
    for (int i = 0; i < 256; i++) {
        int x = i & 15, z = i >> 4;
        for (int y = 1; y < 256; y++) {
            ChunkSection *s = c->sections[y >> 4];
            if (!s) { y |= 15; continue; }
            uint16_t v = s->blocks[((y & 15) << 8) | (z << 4) | x];
            if (!is_falling_block(v >> 4)) continue;
            int below = y - 1;
            while (below > 0) {
                ChunkSection *bs = c->sections[below >> 4];
                uint16_t bv = bs ? bs->blocks[((below & 15) << 8) | (z << 4) | x] : 0;
                if (!can_fall_through(bv >> 4)) break;
                below--;
            }
            if (below == y - 1) continue;                 /* did not move */
            s->blocks[((y & 15) << 8) | (z << 4) | x] = 0;
            int ny = below + 1;
            ChunkSection *ns = c->sections[ny >> 4];
            if (!ns) {
                ns = c->sections[ny >> 4] = xcalloc(1, sizeof *ns);
                ns->y_base = (ny >> 4) << 4;
            }
            ns->blocks[((ny & 15) << 8) | (z << 4) | x] = v;
            settled_blocks++;
        }
    }
}

/* full pass over one region file, in tiles of KxK compared chunks with a 2-chunk skirt */
static void full_pass(World *w, ChunkGenerator *g, const Blob *r, int rx, int rz, int tile, long chunk_limit,
                      int pristine_only, Stats *S) {
    /* which slots hold a populated chunk we want */
    static SavedChunk *sc;
    if (!sc) sc = malloc(sizeof *sc);
    for (int tz = 0; tz < 32; tz += tile)
        for (int tx = 0; tx < 32; tx += tile) {
            /* is there anything to do in this tile? */
            int any = 0;
            for (int dz = 0; dz < tile && !any; dz++)
                for (int dx = 0; dx < tile && !any; dx++) {
                    int idx = (tz + dz) * 32 + tx + dx;
                    if (tz + dz >= 32 || tx + dx >= 32) continue;
                    if (r->len >= 8192 && be32(r->data + idx * 4)) any = 1;
                }
            if (!any) continue;
            if (chunk_limit && S->chunks >= chunk_limit) return;
            int base_cx = rx * 32 + tx, base_cz = rz * 32 + tz;
            clock_t t0 = clock();
            for (int dz = -2; dz < tile + 2; dz++)
                for (int dx = -2; dx < tile + 2; dx++) world_get_chunk(w, base_cx + dx, base_cz + dz);
            S->gen_ms += 1000.0 * (double)(clock() - t0) / CLOCKS_PER_SEC;
            if (settle)
                for (int dz = -1; dz <= tile; dz++)
                    for (int dx = -1; dx <= tile; dx++) settle_falling(w, base_cx + dx, base_cz + dz);
            for (int dz = 0; dz < tile; dz++)
                for (int dx = 0; dx < tile; dx++) {
                    if (tz + dz >= 32 || tx + dx >= 32) continue;
                    int sidx = (tz + dz) * 32 + tx + dx;
                    if (vanilla_only && be32(r->data + sidx * 4) && !vanilla_written(r, sidx)) {
                        nonvanilla_chunks++;
                        continue;
                    }
                    Nbt *root = region_chunk(r, sidx);
                    if (!root) continue;
                    int cx, cz;
                    if (saved_chunk_read(root, sc, &cx, &cz) && cx == base_cx + dx && cz == base_cz + dz) {
                        if (!sc->populated || sc->incomplete || !pop_neighbourhood(cx, cz, 2)) S->skipped_unpopulated++;
                        else if (fresh_only && !pop_fresh(cx, cz, 2)) S->skipped_stale++;
                        else if (pristine_only && sc->inhabited) { /* skipped */ }
                        else {
                            Chunk *c = world_get_chunk_if_loaded(w, cx, cz);
                            if (c) compare_chunk(sc, c, cx, cz, S);
                        }
                    }
                    nbt_free(root);
                }
            world_reset();
            if (chunk_limit && S->chunks >= chunk_limit) return;
        }
}

/* ------------------------------------------------------------------ region listing */
typedef struct { int rx, rz; char path[1200]; } RegionRef;

static int region_cmp(const void *a, const void *b) {
    const RegionRef *p = a, *q = b;
    long da = (long)p->rx * p->rx + (long)p->rz * p->rz, db = (long)q->rx * q->rx + (long)q->rz * q->rz;
    return da < db ? -1 : da > db ? 1 : 0;
}

static int list_regions(const char *dir, RegionRef **out) {
    *out = NULL;
    DIR *dp = opendir(dir);
    if (!dp) return 0;
    int n = 0, cap = 64;
    RegionRef *v = malloc(cap * sizeof *v);
    struct dirent *e;
    while ((e = readdir(dp))) {
        int rx, rz;
        if (sscanf(e->d_name, "r.%d.%d.mca", &rx, &rz) != 2) continue;
        if (n == cap) v = realloc(v, (cap *= 2) * sizeof *v);
        v[n].rx = rx; v[n].rz = rz;
        snprintf(v[n].path, sizeof v[n].path, "%s/%s", dir, e->d_name);
        n++;
    }
    closedir(dp);
    qsort(v, n, sizeof *v, region_cmp);      /* nearest the origin first: that is where the player was */
    *out = v;
    return n;
}

/* ------------------------------------------------------------------ main */
static void report(const char *what, const Stats *S, int full) {
    printf("\n== %s ==\n", what);
    if (S->biome_chunks) {
        printf("biomes: %ld/%ld chunks match (%ld/%ld cells bad, %.6f%%; %ld cells vanilla left unset)\n",
               S->biome_chunks - S->biome_bad, S->biome_chunks, S->biome_cells_bad, S->biome_cells,
               S->biome_cells ? 100.0 * (double)S->biome_cells_bad / (double)S->biome_cells : 0.0,
               S->biome_cells_unset);
    }
    if (!full) return;
    printf("chunks compared %ld (%ld pristine, InhabitedTime == 0); skipped %ld not populated or beside an\n"
           "   unpopulated chunk, %ld saved before a neighbour was populated (stale on disk)\n", S->chunks,
           S->pristine, S->skipped_unpopulated, S->skipped_stale);
    if (nonvanilla_chunks)
        printf("   %ld chunk slots skipped: the zlib header is not vanilla's 78 9C, so something other than the"
               " vanilla client wrote them last and they are not an oracle\n", nonvanilla_chunks);
    printf("  identical            %8ld  (%.3f%%)   pristine identical %ld/%ld (%.3f%%)\n", S->identical,
           S->chunks ? 100.0 * (double)S->identical / (double)S->chunks : 0.0, S->pristine_identical, S->pristine,
           S->pristine ? 100.0 * (double)S->pristine_identical / (double)S->pristine : 0.0);
    printf("  generator divergence %8ld  (%ld of them pristine)\n", S->diverged, S->pristine_diverged);
    printf("  ambiguous (player-shaped differences in a visited chunk) %ld\n", S->ambiguous);
    printf("  blocks %ld compared, %ld differ (%.6f%%)\n", S->blocks_compared, S->blocks_diff,
           S->blocks_compared ? 100.0 * (double)S->blocks_diff / (double)S->blocks_compared : 0.0);
    printf("  by dominant kind (chunks / blocks / pristine chunks):\n");
    for (int k = 1; k < K_COUNT; k++)
        if (S->kind_chunks[k] || S->kind_blocks[k])
            printf("     %-12s %8ld %12ld %8ld\n", KIND[k], S->kind_chunks[k], S->kind_blocks[k],
                   S->pristine_kind_chunks[k]);
    printf("  tile entities: vanilla %ld, ours %ld, matched by position+id %ld; structure mobs our run asked for"
           " %ld\n   (vanilla's entities are not compared: they move, tick and de-spawn)\n", S->tiles_v, S->tiles_o,
           S->tiles_matched, mobs_spawned);
    static const char *const HB[7] = {"0", "1", "2-9", "10-99", "100-999", "1k-9k", "10k+"};
    printf("  chunks by differing blocks:");
    for (int i = 0; i < 7; i++) if (diff_hist[i]) printf("  %s: %ld", HB[i], diff_hist[i]);
    printf("  not compared because a world tick, not the generator, decides them: leaves with CHECK_DECAY %ld,"
           " flowing fluid states %ld; sand/gravel settled by BlockFalling before comparing: %ld\n",
           masked_leaf, masked_fluid, settled_blocks);
    printf("  chunks by earliest differing populate stage:");
    for (int i = 0; i < ST_COUNT; i++) if (stage_hist[i]) printf("  %s: %ld", STAGE[i], stage_hist[i]);
    printf("\n  columns whose top non-air block is at a different height: %ld / %ld\n", S->col_top_bad, S->cols);
    printf("  terrain skeleton (air / liquid / natural solid) differs: %ld / %ld  (%.6f%%)\n", S->skel_bad, S->skel,
           S->skel ? 100.0 * (double)S->skel_bad / (double)S->skel : 0.0);
    printf("     of those, solid vs air with no fluid involved: %ld (%.6f%%), by height:", S->skel_rock_bad,
           S->skel ? 100.0 * (double)S->skel_rock_bad / (double)S->skel : 0.0);
    for (int b = 0; b < 16; b++) if (S->skel_rock_y[b]) printf(" y%d-%d:%ld", b * 16, b * 16 + 15, S->skel_rock_y[b]);
    printf("\n  bedrock blocks placed differently: %ld / %ld\n", S->bedrock_bad, S->bedrock);
    printf("  differences by height: ");
    for (int b = 0; b < 16; b++) if (S->y_hist[b]) printf(" y%d-%d:%ld", b * 16, b * 16 + 15, S->y_hist[b]);
    printf("\n");
    qsort(trans, NTRANS, sizeof trans[0], trans_cmp);
    printf("  most common block transitions (vanilla -> ours):\n   ");
    for (int i = 0; i < 24 && trans[i].n; i++) {
        printf(" %d:%d->%d:%d x%ld,", trans[i].v >> 4, trans[i].v & 15, trans[i].o >> 4, trans[i].o & 15, trans[i].n);
        if (i % 6 == 5) printf("\n   ");
    }
    printf("\n  block census, states whose totals differ most (state: vanilla vs ours, over the compared chunks):\n   ");
    {
        static int order[4096 * 16];
        int n = 0;
        for (int i = 0; i < 4096 * 16; i++) if (census_v[i] != census_o[i]) order[n++] = i;
        for (int a = 0; a < n; a++)                          /* selection sort of the top 16, n is small */
            for (int b = a + 1; b < n; b++) {
                long da = labs(census_v[order[a]] - census_o[order[a]]), db = labs(census_v[order[b]] - census_o[order[b]]);
                if (db > da) { int t = order[a]; order[a] = order[b]; order[b] = t; }
            }
        for (int a = 0; a < n && a < 30; a++) {
            int i = order[a];
            printf(" %d:%d %ld/%ld (%+ld),", i >> 4, i & 15, census_v[i], census_o[i], census_o[i] - census_v[i]);
            if (a % 6 == 5) printf("\n   ");
        }
    }
    printf("\n  generation time %.0f s for %ld chunks generated\n", S->gen_ms / 1000.0, chunks_generated);
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);      /* Windows has no line buffering: _IOLBF would still be full */
    const char *save = NULL, *gen_override = NULL;
    int dims[3], ndims = 0, do_biomes = 1, do_full = 1, do_terrain = 0, stride = 1, tile = 8, pristine_only = 0;
    long chunk_limit = 0;
    int64_t seed_override = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--dim") && i + 1 < argc) { if (ndims < 3) dims[ndims++] = atoi(argv[++i]); }
        else if (!strcmp(a, "--mode") && i + 1 < argc) {
            const char *m = argv[++i];
            do_biomes = !strcmp(m, "biomes") || !strcmp(m, "both");
            do_full = !strcmp(m, "full") || !strcmp(m, "both");
            do_terrain = !strcmp(m, "terrain");
        }
        else if (!strcmp(a, "--region-stride") && i + 1 < argc) stride = atoi(argv[++i]);
        else if (!strcmp(a, "--chunk-limit") && i + 1 < argc) chunk_limit = atol(argv[++i]);
        else if (!strcmp(a, "--tile") && i + 1 < argc) tile = atoi(argv[++i]);
        else if (!strcmp(a, "--detail") && i + 1 < argc) detail_budget = atoi(argv[++i]);
        else if (!strcmp(a, "--detail-max") && i + 1 < argc) detail_max = atol(argv[++i]);
        else if (!strcmp(a, "--detail-min") && i + 1 < argc) detail_min = atol(argv[++i]);
        else if (!strcmp(a, "--dump-chunk") && i + 2 < argc) {
            dump_on = 1; dump_cx = atoi(argv[++i]); dump_cz = atoi(argv[++i]);
        }
        else if (!strcmp(a, "--seed") && i + 1 < argc) seed_override = strtoll(argv[++i], NULL, 10);
        else if (!strcmp(a, "--generator") && i + 1 < argc) gen_override = argv[++i];
        else if (!strcmp(a, "--pristine-only")) pristine_only = 1;
        else if (!strcmp(a, "--emulate-break")) emulate_break = 1;
        else if (!strcmp(a, "--no-settle")) settle = 0;
        else if (!strcmp(a, "--fresh-only")) fresh_only = 1;
        else if (!strcmp(a, "--any-writer")) vanilla_only = 0;
        else if (!strcmp(a, "--bedrock-detail") && i + 1 < argc) bedrock_detail = atoi(argv[++i]);
        else if (!strcmp(a, "--tile-detail") && i + 1 < argc) tile_detail = atoi(argv[++i]);
        else if (!strcmp(a, "--emit-oracle") && i + 1 < argc) { emit_oracle = atoi(argv[++i]); quiet = 1; }
        else if (!strcmp(a, "--emit-stride") && i + 1 < argc) emit_stride = atoi(argv[++i]);
        else if (!strcmp(a, "--high-detail") && i + 2 < argc) { high_detail = atoi(argv[++i]); high_y = atoi(argv[++i]); }
        else if (!strcmp(a, "--quiet")) quiet = 1;
        else if (a[0] != '-') save = a;
        else { fprintf(stderr, "unknown option %s\n", a); return 2; }
    }
    if (!save) { fprintf(stderr, "usage: genverify <save-dir> [options]  (see the header comment)\n"); return 2; }
    if (tile < 1 || tile > 32) tile = 8;
    if (!ndims) { dims[0] = 0; dims[1] = -1; dims[2] = 1; ndims = 3; }

    SaveInfo si;
    if (!read_level_dat(save, &si, seed_override, gen_override)) {
        fprintf(stderr, "cannot read %s/level.dat\n", save);
        return 2;
    }
    printf("save %s\n  seed %lld, generator \"%s\", options \"%s\", MapFeatures %d, spawn %d,%d\n", save,
           (long long)si.seed, si.generator, si.options, si.map_features, si.spawn_x, si.spawn_z);

    gen_prewarm();
    pop_set = xcalloc(PCAP, sizeof *pop_set);
    pop_last = xcalloc(PCAP, sizeof *pop_last);
    Stats total;
    memset(&total, 0, sizeof total);
    for (int di = 0; di < ndims; di++) {
        int dim = dims[di];
        char rdir[1200];
        if (dim == 0) snprintf(rdir, sizeof rdir, "%s/region", save);
        else snprintf(rdir, sizeof rdir, "%s/DIM%d/region", save, dim);
        RegionRef *regs;
        int nregs = list_regions(rdir, &regs);
        if (!nregs) { free(regs); continue; }

        World *w = xcalloc(1, sizeof *w);
        w->dimension = dim;
        w->has_sky_light = dim == 0;
        w->info.seed = si.seed;
        emit_seed = si.seed;
        emit_dim = dim;
        ChunkGenerator *g = gen_create(si.generator, si.options, si.seed, dim, si.map_features);
        w->generator = g;

        Stats S;
        memset(&S, 0, sizeof S);
        memset(trans, 0, sizeof trans);
        int used = 0;
        printf("\ndimension %d: %d region files under %s\n", dim, nregs, rdir);
        if (do_full) {                     /* which chunks vanilla populated; see pop_set above */
            memset(pop_set, 0, PCAP * sizeof *pop_set);
            memset(pop_last, 0, PCAP * sizeof *pop_last);
            pop_count = 0;
            for (int i = 0; i < nregs; i++) {
                Blob r;
                r.data = file_read(regs[i].path, &r.len);
                if (!r.data) continue;
                prescan_region(&r);
                free(r.data);
                if (!quiet && i % 25 == 24) fprintf(stderr, "\r  pre-scan %d/%d    ", i + 1, nregs);
            }
            printf("  vanilla populated %ld chunks; only chunks with a fully populated 5x5 neighbourhood are compared\n",
                   pop_count);
        }
        for (int i = 0; i < nregs; i++) {
            Blob r;
            r.data = file_read(regs[i].path, &r.len);
            if (!r.data) continue;
            if (do_biomes) biome_pass(g, &r, &S);
            if (do_terrain && i % stride == 0) { terrain_pass(w, g, &r, &S); world_reset(); used++; }
            if (do_full && i % stride == 0 && (!chunk_limit || S.chunks < chunk_limit)) {
                full_pass(w, g, &r, regs[i].rx, regs[i].rz, tile, chunk_limit, pristine_only, &S);
                used++;
            }
            free(r.data);
            if (!quiet && (i % 25 == 24 || i == nregs - 1))
                fprintf(stderr, "\r  region %d/%d, chunks compared %ld    ", i + 1, nregs, S.chunks);
        }
        if (!quiet) fprintf(stderr, "\r                                                  \r");
        char label[256];
        snprintf(label, sizeof label, "%s  dimension %d  (%d/%d regions fully compared)", si.generator, dim, used, nregs);
        report(label, &S, do_full || do_terrain);
        total.biome_chunks += S.biome_chunks; total.biome_bad += S.biome_bad;
        total.biome_cells += S.biome_cells; total.biome_cells_bad += S.biome_cells_bad;
        total.biome_cells_unset += S.biome_cells_unset;
        total.chunks += S.chunks; total.identical += S.identical; total.diverged += S.diverged;
        total.ambiguous += S.ambiguous; total.pristine += S.pristine;
        total.pristine_identical += S.pristine_identical; total.pristine_diverged += S.pristine_diverged;
        total.blocks_compared += S.blocks_compared; total.blocks_diff += S.blocks_diff;
        total.cols += S.cols; total.col_top_bad += S.col_top_bad;
        total.skel += S.skel; total.skel_bad += S.skel_bad; total.skel_rock_bad += S.skel_rock_bad;
        for (int b = 0; b < 16; b++) total.skel_rock_y[b] += S.skel_rock_y[b];
        total.bedrock += S.bedrock; total.bedrock_bad += S.bedrock_bad;
        total.skel += S.skel; total.skel_bad += S.skel_bad; total.skel_rock_bad += S.skel_rock_bad;
        for (int b = 0; b < 16; b++) total.skel_rock_y[b] += S.skel_rock_y[b];
        total.bedrock += S.bedrock; total.bedrock_bad += S.bedrock_bad;
        for (int b = 0; b < 16; b++) total.y_hist[b] += S.y_hist[b];
        total.skipped_unpopulated += S.skipped_unpopulated; total.skipped_stale += S.skipped_stale;
        total.tiles_v += S.tiles_v; total.tiles_o += S.tiles_o; total.tiles_matched += S.tiles_matched;
        for (int k = 0; k < K_COUNT; k++) {
            total.kind_chunks[k] += S.kind_chunks[k];
            total.kind_blocks[k] += S.kind_blocks[k];
            total.pristine_kind_chunks[k] += S.pristine_kind_chunks[k];
        }
        world_reset();
        gen_destroy(g);
        free(w);
        free(regs);
    }
    report("TOTAL", &total, do_full);
    printf("\n%s\n", total.diverged ? "GENVERIFY: divergences found" : "GENVERIFY: no generator divergence");
    return total.diverged ? 1 : 0;
}
