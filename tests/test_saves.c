/* test_saves.c - save-format round trips over the test worlds in build/testgame/saves (NEVER the user's own saves).
 * The worlds are declared in tests/testworlds.h and made by tests/testworlds.sh; run that if there are none.
 *
 * For every world (and its DIM-1 / DIM1 folders) it checks, without writing into the save:
 *   1. NBT identity: every chunk payload in every region file, level.dat, level.dat_old, playerdata/<uuid>.dat and
 *      data/<name>.dat is decompressed, parsed and re-serialised; the bytes must equal the decompressed input exactly
 *      (CompressedStreamTools read -> write is lossless, including tag order and modified UTF-8 strings).
 *   2. Chunk identity (AnvilChunkLoader.readChunkFromNBT -> writeChunkToNBT through region.c): chunk_from_nbt +
 *      chunk_to_nbt must give back the same Level compound (compared tag by tag). nbt.c writes every compound in
 *      java.util.HashMap iteration order, as NBTTagCompound does, so a chunk vanilla wrote (current DataVersion, no
 *      typed empty list) must also come back byte for byte; LastUpdate is copied over (both games stamp the save
 *      time). TileTicks follow WorldServer.getPendingBlockUpdates(chunk): the chunk's ticks plus those of the two
 *      block columns west / north of it, in (time, priority, load order) order, duplicates dropped on load.
 *   3. RegionFile sector allocation: all chunks of a region are written with region_write_chunk into a fresh file
 *      under build/tmp, next to a simulation of RegionFile.write fed with the same compressed lengths; the offset
 *      tables must match, as must the in-place rewrite and the grow-and-move cases. Every chunk read back must
 *      give the original NBT bytes. The compressed bytes themselves are compared with vanilla's by
 *      tests/test_deflate.c, not here; this test only prints the ratio.
 *   4. stats/<uuid>.json: StatisticsManagerServer round trip (stats_from_json -> stats_to_json), compared as JSON.
 *   5. AnvilSaveConverter (anvil_convert.c): a synthetic McRegion world written under build/tmp/anvil_conv is converted
 *      and checked section by section (ids, Data / light nibble re-ordering, skipped empty sections, HeightMap,
 *      biomes from the provider against src/gen, entity / tile lists), plus the skip / abort rules of convertChunks,
 *      the progress sequence, level.dat_mcr and version 19133. Runs before the worlds.
 *
 *   5. The data fixer (datafix.c, DataFixesManager.createFixer): unit checks with hand-built pre-1.9 NBT for every fix
 *      and walker, the strict JSON text conversion of signs and books; chunks older than DataVersion 1343 go through
 *      the fixer before step 2, as in AnvilChunkLoader.loadChunk.
 *   6. The world's block numbering (world.c, FML's id map in level.dat), in worlds written under build/tmp/block_ids:
 *      a block the map names that is not registered loads as air and keeps its id in the map saved afterwards,
 *      vanilla's ids never move, and a world with no map is given one.
 *
 * Usage: test_saves [saves_dir [world|- [max_regions]]]   (default build/testgame/saves, all worlds; run from the
 *        project root). Running every world takes over half an hour: pass one world (e.g. flat_test).
 *        test_saves --datafix runs only the data fixer unit checks.
 * Build (Git Bash, project root, after make):
 *   mkdir -p build/tmp && clang -std=c99 -O2 -Isrc -Dmain=slopcraft_game_main -c src/game.c -o build/tmp/game_nomain.o
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc tests/test_saves.c $(ls src/[a-z]*.o src/forge/[a-z]*.o 2>/dev/null | grep -v game.o) \
 *     build/tmp/game_nomain.o -o build/test_saves.exe -lopengl32 -lgdi32 -luser32 -lwinmm -lws2_32 \
 *     $(cat build/.fastlibs 2>/dev/null) -Ltools/deps/lib -lpng -lz -lvorbisfile -lvorbis -logg -lcrypto -lbcrypt -lcrypt32 -lluajit-5.1 -lm && ./build/test_saves.exe
 */
#include "world.h"
#include "block.h"
#include "stats.h"
#include "datafix.h"
#include "gen.h"
#include "anvil_convert.h"
#include <math.h>
#include <unistd.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int fails, checks;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { fails++; printf("FAIL %s:%d: %s  ", __FILE__, __LINE__, #cond); printf(__VA_ARGS__); printf("\n"); } } while (0)

static struct {
    int worlds, regions, chunks, gzip_chunks, nbt_identical, chunk_semantic, chunk_bytes_same_order, chunk_bytes_identical;
    int datafixed;
    int reordered_inputs;
    int unknown_blocks, duplicate_ticks, old_data_version, numeric_tick_ids, defaults_added, mcr_files, typed_empty_lists, border_ticks, dat_files, dat_identical, alloc_regions, alloc_match, readback_ok, stats_files, stats_ok;
    size_t vanilla_zlib_bytes, our_zlib_bytes;
    int key_diffs[16];
} R;
static const char *const LEVEL_KEYS[] = {"xPos", "zPos", "HeightMap", "TerrainPopulated", "LightPopulated",
                                         "InhabitedTime", "Sections", "Biomes", "Entities", "TileEntities", "TileTicks"};
#define LEVEL_KEY_COUNT 11

static int g_max_regions;   /* argv[3]: stop after this many region files (0 = all) */
static int is_dir(const char *p) { struct stat st; return !stat(p, &st) && S_ISDIR(st.st_mode); }
static int ends_with(const char *s, const char *suf) { size_t a = strlen(s), b = strlen(suf); return a >= b && !strcmp(s + a - b, suf); }

/* ---------------------------------------------------------------- NBT comparison (compound order ignored; floats bit for bit,
 * stricter than nbt.c's NBTBase.equals) */
static int nbt_bits_equal(const Nbt *a, const Nbt *b);
static int nbt_payload_equal(const Nbt *a, const Nbt *b) {
    if (a->type != b->type) return 0;
    switch (a->type) {
    case TAG_BYTE: case TAG_SHORT: case TAG_INT: case TAG_LONG: return a->v.i == b->v.i;
    case TAG_FLOAT: case TAG_DOUBLE: return !memcmp(&a->v.d, &b->v.d, sizeof a->v.d);
    case TAG_STRING: return !strcmp(a->str, b->str);
    case TAG_BYTE_ARRAY: return a->count == b->count && (!a->count || !memcmp(a->bytes, b->bytes, (size_t)a->count));
    case TAG_INT_ARRAY: return a->count == b->count && (!a->count || !memcmp(a->ints, b->ints, (size_t)a->count * 4));
    case TAG_LONG_ARRAY: return a->count == b->count && (!a->count || !memcmp(a->longs, b->longs, (size_t)a->count * 8));
    case TAG_LIST:
        if (a->count != b->count) return 0;
        for (int i = 0; i < a->count; i++) if (!nbt_payload_equal(a->children[i], b->children[i])) return 0;
        return 1;
    case TAG_COMPOUND:
        if (a->count != b->count) return 0;
        for (int i = 0; i < a->count; i++) {
            const Nbt *o = nbt_get(b, a->children[i]->name);
            if (!o || !nbt_bits_equal(a->children[i], o)) return 0;
        }
        return 1;
    default: return 1;
    }
}
static int nbt_bits_equal(const Nbt *a, const Nbt *b) { return a && b && nbt_payload_equal(a, b); }

/* every compound's keys already in java.util.HashMap iteration order (what NBTTagCompound.write produces). A file
 * that is not (older SlopCraft builds wrote insertion order) comes out reordered, in vanilla as here. */
static int nbt_in_java_order(const Nbt *t) {
    if (t->type == TAG_COMPOUND && t->count > 1) {
        int n = t->count, ok = 1;
        int32_t *h = malloc(sizeof(int32_t) * (size_t)n);
        int *perm = malloc(sizeof(int) * (size_t)n);
        for (int i = 0; i < n; i++) h[i] = java_string_hash(t->children[i]->name);
        java_hashmap_order(h, n, perm);
        for (int i = 0; i < n && ok; i++) ok = perm[i] == i;
        free(h); free(perm);
        if (!ok) return 0;
    }
    if (t->type == TAG_COMPOUND || t->type == TAG_LIST)
        for (int i = 0; i < t->count; i++) if (!nbt_in_java_order(t->children[i])) return 0;
    return 1;
}

/* NBTTagList.write writes TAG_End as the element type of an empty list whatever type it was read with, so a file
 * whose writer kept a type byte on an empty list (older SlopCraft builds, MCEdit, ...) is normalised by vanilla too */
static int has_typed_empty_list(const Nbt *t) {
    if (t->type == TAG_LIST && t->count == 0 && t->list_type != TAG_END) return 1;
    if (t->type != TAG_LIST && t->type != TAG_COMPOUND) return 0;
    for (int i = 0; i < t->count; i++) if (has_typed_empty_list(t->children[i])) return 1;
    return 0;
}

/* BlockStateContainer.setDataFromNBT: an (Add << 12 | id << 4 | meta) value without a registered state reads as air
 * (BLOCK_STATE_IDS.getByValue returns null), and getDataForNBT then writes air with no Add nibble. The input sections
 * are normalised the same way before comparing; returns the number of blocks that were dropped. */
static int normalise_unknown_blocks(Nbt *sections) {
    int dropped = 0;
    for (int i = 0; sections && i < sections->count; i++) {
        Nbt *s = sections->children[i];
        Nbt *blocks = nbt_get(s, "Blocks"), *data = nbt_get(s, "Data"), *add = nbt_get(s, "Add");
        if (!blocks || blocks->count != 4096 || !data || data->count != 2048) continue;
        int any_add = 0;
        for (int k = 0; k < 4096; k++) {
            int sh = (k & 1) * 4;
            int hi = add && add->count == 2048 ? (add->bytes[k >> 1] >> sh) & 15 : 0;
            int id = (uint8_t)blocks->bytes[k] | hi << 8, meta = (data->bytes[k >> 1] >> sh) & 15;
            if (id != 0 && block_state_from_legacy(id, meta) == BS_AIR) {
                blocks->bytes[k] = 0;
                data->bytes[k >> 1] = (uint8_t)(data->bytes[k >> 1] & ~(15 << sh));
                if (hi) add->bytes[k >> 1] = (uint8_t)(add->bytes[k >> 1] & ~(15 << sh));
                dropped++;
            } else if (hi) {
                any_add = 1;
            }
        }
        if (add && !any_add && dropped) {                              /* no id above 255 left: vanilla omits Add */
            for (int c = 0; c < s->count; c++)
                if (s->children[c] == add) {
                    nbt_free(add);
                    memmove(&s->children[c], &s->children[c + 1], sizeof(Nbt *) * (size_t)(s->count - c - 1));
                    s->count--;
                    break;
                }
        }
    }
    return dropped;
}

/* ---------------------------------------------------------------- TileTicks as a set of the chunk's own ticks */
static int tick_in_chunk(const Nbt *t, int cx, int cz) {
    return ((int)nbt_int(t, "x", 0) >> 4) == cx && ((int)nbt_int(t, "z", 0) >> 4) == cz;
}
/* pre-1.8 chunks store the block of a tick as a numeric id and have no priority "p"; readChunkFromNBT accepts that
 * and writeChunkToNBT always writes the registry name and p, so the comparison normalises those first */
static Nbt *tick_normalised(const Nbt *t) {
    Nbt *c = nbt_new(TAG_COMPOUND, NULL);
    for (int i = 0; i < t->count; i++) {
        const Nbt *f = t->children[i];
        if (!strcmp(f->name, "i") && f->type != TAG_STRING) {
            const Block *b = block_by_id((int)f->v.i);
            char name[128];
            snprintf(name, sizeof name, "minecraft:%s", b ? b->name : "air");
            R.numeric_tick_ids++;
            nbt_set_string(c, "i", name);
        } else {
            size_t n;
            uint8_t *raw = nbt_serialize(f, &n);
            Nbt *copy = nbt_parse(raw, n);
            free(raw);
            if (copy) nbt_add(c, copy);
        }
    }
    if (!nbt_get(c, "p")) nbt_set_int(c, TAG_INT, "p", 0);   /* pre-1.8 ticks have no priority: getInteger gives 0 */
    return c;
}

/* same position and block: WorldServer.scheduleBlockUpdate keeps only the first (NextTickListEntry.equals) */
static int same_tick_target(const Nbt *a, const Nbt *b) {
    const Nbt *ia = nbt_get(a, "i"), *ib = nbt_get(b, "i");
    int same_block = ia && ib && ia->type == ib->type && (ia->type == TAG_STRING ? !strcmp(ia->str, ib->str) : ia->v.i == ib->v.i);
    return same_block && nbt_int(a, "x", 0) == nbt_int(b, "x", 0) && nbt_int(a, "y", 0) == nbt_int(b, "y", 0) &&
           nbt_int(a, "z", 0) == nbt_int(b, "z", 0);
}

/* WorldServer.getPendingBlockUpdates(chunk): the chunk's own ticks and those of the two block columns west / north of
 * it, in (time, priority, load order) order; a vanilla chunk re-saved alone gives back its list minus duplicates */
static int ticks_match(const Nbt *orig, const Nbt *ours, int cx, int cz, int *border) {
    int kept = 0;
    for (int i = 0; orig && i < orig->count; i++) {
        const Nbt *t = orig->children[i];
        if (!tick_in_chunk(t, cx, cz)) (*border)++;
        int dup = 0;
        for (int k = 0; k < i && !dup; k++) dup = same_tick_target(orig->children[k], t);
        if (dup) { R.duplicate_ticks++; continue; }
        Nbt *tn = tick_normalised(t);
        int same = ours && kept < ours->count && nbt_bits_equal(tn, ours->children[kept]);
        nbt_free(tn);
        if (!same) return 0;
        kept++;
    }
    return kept == (ours ? ours->count : 0);
}

/* ---------------------------------------------------------------- vanilla RegionFile.write sector allocation */
typedef struct { int offsets[1024]; unsigned char *free_; int sectors; } SimRegion;
static void sim_init(SimRegion *s) { memset(s, 0, sizeof *s); s->sectors = 2; s->free_ = calloc(1, 2); }
static void sim_write(SimRegion *s, int idx, int length) {
    int off = s->offsets[idx], start = off >> 8, count = off & 0xFF, need = (length + 5) / 4096 + 1;
    if (need >= 256) return;
    if (start != 0 && count == need) return;                           /* rewritten in place */
    for (int i = 0; i < count; i++) s->free_[start + i] = 1;
    int first = -1, run = 0;
    for (int i = 0; i < s->sectors; i++) if (s->free_[i]) { first = i; break; }
    if (first != -1) {
        for (int i = first; i < s->sectors; i++) {
            if (run) run = s->free_[i] ? run + 1 : 0;
            else if (s->free_[i]) { first = i; run = 1; }
            if (run >= need) break;
        }
    }
    if (run >= need) {
        s->offsets[idx] = first << 8 | need;
        for (int i = 0; i < need; i++) s->free_[first + i] = 0;
    } else {
        int at = s->sectors;
        s->sectors += need;
        s->free_ = realloc(s->free_, (size_t)s->sectors);
        for (int i = 0; i < need; i++) s->free_[at + i] = 0;
        s->offsets[idx] = at << 8 | need;
    }
}

static int32_t be32(const uint8_t *p) { return (int32_t)(((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]); }

/* ---------------------------------------------------------------- one region file */
/* region.c's section conversion (section_from_arrays, section_to_arrays, section_recalc_refs) takes the vector
 * kernels of src/simd.c (SSE2, NEON or RVV) where the CPU has them. Every CPU level this machine has (cpu_force_mask) against the per-entry loops it replaced,
 * written out here: over every section of every chunk test_region reads (section_paths_check) and over random
 * sections of runs and noise, with and without Add and Data. Any difference fails. */
#include "cpu.h"
static const unsigned SIMD_LEVELS[] = {0, CPU_SIMD_BASE, ~0u};
static int simd_sections, simd_bad;

static int ref_nib(const uint8_t *a, int i) { return (a[i >> 1] >> ((i & 1) << 2)) & 15; }
static void ref_nib_set(uint8_t *a, int i, int v) {
    int sh = (i & 1) << 2;
    a[i >> 1] = (uint8_t)((a[i >> 1] & ~(15 << sh)) | ((v & 15) << sh));
}

static void section_paths_one(const uint8_t *blocks, const uint8_t *add, const uint8_t *data) {
    uint16_t ref[4096], got[4096];
    for (int k = 0; k < 4096; k++) {
        int id = blocks[k] | (add ? ref_nib(add, k) << 8 : 0), meta = data ? ref_nib(data, k) : 0;
        BState st = block_state_from_legacy(id, meta);
        if (st == BS_AIR && id != 0) ref[k] = 0;
        else { int sid, smeta = block_state_to_legacy(st, &sid); ref[k] = (uint16_t)((sid << 4) | smeta); }
    }
    int rb = 0, rt = 0;
    for (int i = 0; i < 4096; i++) {
        int id = ref[i] >> 4;
        if (!id) continue;
        const Block *b = bs_block(block_state_from_legacy(id, ref[i] & 15));
        if (b->material == &MAT_AIR) continue;
        rb++;
        if (b->flags & BF_TICKS_RANDOMLY) rt++;
    }
    uint8_t rbl[4096], rda[2048] = {0}, rad[2048] = {0};
    int rany = 0;
    for (int k = 0; k < 4096; k++) {
        int id = ref[k] >> 4;
        rbl[k] = (uint8_t)id;
        ref_nib_set(rda, k, ref[k] & 15);
        if (id > 255) { ref_nib_set(rad, k, id >> 8); rany = 1; }
    }
    for (size_t l = 0; l < sizeof SIMD_LEVELS / sizeof SIMD_LEVELS[0]; l++) {
        cpu_force_mask(SIMD_LEVELS[l]);
        int bad = 0;
        section_from_arrays(blocks, add, data, got);
        bad |= memcmp(got, ref, sizeof ref) != 0;
        static ChunkSection s;
        memcpy(s.blocks, ref, sizeof ref);
        s.block_ref_count = s.tick_ref_count = -1;
        section_recalc_refs(&s);
        bad |= s.block_ref_count != rb || s.tick_ref_count != rt;
        uint8_t bl[4096], da[2048] = {0}, ad[2048] = {0};
        int any = section_to_arrays(ref, bl, da, ad);
        bad |= any != rany || memcmp(bl, rbl, 4096) || memcmp(da, rda, 2048) || memcmp(ad, rad, 2048);
        simd_bad += bad;
    }
    cpu_force_mask(~0u);
    simd_sections++;
}

/* every section of one chunk's NBT */
static void section_paths_check(const Nbt *lvl) {
    const Nbt *secs = lvl ? nbt_get(lvl, "Sections") : NULL;
    for (int i = 0; secs && secs->type == TAG_LIST && i < secs->count; i++) {
        Nbt *s = secs->children[i];
        Nbt *blocks = nbt_get(s, "Blocks"), *data = nbt_get(s, "Data"), *add = nbt_get(s, "Add");
        if (!blocks || blocks->type != TAG_BYTE_ARRAY || blocks->count != 4096) continue;
        int hd = data && data->type == TAG_BYTE_ARRAY && data->count == 2048;
        int ha = add && add->type == TAG_BYTE_ARRAY && add->count == 2048;
        section_paths_one(blocks->bytes, ha ? add->bytes : NULL, hd ? data->bytes : NULL);
    }
}

static void test_section_paths_random(void) {
    uint32_t q = 777;
    static uint8_t blocks[4096], data[2048], add[2048];
    for (int t = 0; t < 600; t++) {
        int maxrun = 1 + t % 40, kinds = 1 + t % 23;
        uint8_t ids[23], metas[23], adds[23];
        for (int k = 0; k < kinds; k++) {
            q = q * 1103515245u + 12345u; ids[k] = (uint8_t)(q >> 16);
            q = q * 1103515245u + 12345u; metas[k] = (uint8_t)((q >> 16) & 15);
            q = q * 1103515245u + 12345u; adds[k] = (uint8_t)((q >> 16) % 7 == 0 ? (q >> 20) & 15 : 0);
        }
        for (int i = 0; i < 4096;) {
            q = q * 1103515245u + 12345u;
            int k = (int)((q >> 16) % (unsigned)kinds), run = 1 + (int)((q >> 8) % (unsigned)maxrun);
            for (; run-- && i < 4096; i++) {
                blocks[i] = ids[k];
                ref_nib_set(data, i, metas[k]);
                ref_nib_set(add, i, adds[k]);
            }
        }
        section_paths_one(blocks, t % 3 == 0 ? add : NULL, t % 5 == 4 ? NULL : data);
    }
}

/* world.c's generateSkylightMap has a vector path (all columns a layer at a time) for worlds nobody listens to for
 * light changes. Run on the chunk both ways: the heights, the lowest height, the precipitation heights and every
 * sky light nibble must agree. The chunk is put back as it was. */
static int simd_sky_chunks, simd_sky_bad;
static void sky_paths_check(World *w, Chunk *c) {
    if (w->on_light_change) return;
    static uint8_t keep[CHUNK_SECTIONS][2048], first[CHUNK_SECTIONS][2048];
    int32_t hm[256], hm1[256], pr[256], pr1[256];
    int hmin = c->height_map_min, hmin1;
    memcpy(hm, c->height_map, sizeof hm);
    memcpy(pr, c->precipitation_height, sizeof pr);
    for (int y = 0; y < CHUNK_SECTIONS; y++) if (c->sections[y]) memcpy(keep[y], c->sections[y]->sky_light, 2048);
    for (int pass = 0; pass < 2; pass++) {
        cpu_force_mask(pass ? ~0u : 0);
        world_generate_sky_light_map(w, c);
        if (!pass) {
            memcpy(hm1, c->height_map, sizeof hm1);
            memcpy(pr1, c->precipitation_height, sizeof pr1);
            hmin1 = c->height_map_min;
            for (int y = 0; y < CHUNK_SECTIONS; y++) if (c->sections[y]) memcpy(first[y], c->sections[y]->sky_light, 2048);
        } else {
            int bad = memcmp(hm1, c->height_map, sizeof hm1) || memcmp(pr1, c->precipitation_height, sizeof pr1) ||
                      hmin1 != c->height_map_min;
            for (int y = 0; y < CHUNK_SECTIONS; y++) if (c->sections[y]) bad |= memcmp(first[y], c->sections[y]->sky_light, 2048) != 0;
            simd_sky_bad += bad;
        }
        /* put the chunk back before the next pass */
        memcpy(c->height_map, hm, sizeof hm);
        memcpy(c->precipitation_height, pr, sizeof pr);
        c->height_map_min = hmin;
        for (int y = 0; y < CHUNK_SECTIONS; y++) if (c->sections[y]) memcpy(c->sections[y]->sky_light, keep[y], 2048);
    }
    cpu_force_mask(~0u);
    simd_sky_chunks++;
}

static void test_region(World *w, const char *region_dir, const char *file, const char *scratch, int do_alloc) {
    char path[1400];
    snprintf(path, sizeof path, "%s/%s", region_dir, file);
    int rx, rz;
    if (sscanf(file, "r.%d.%d.mca", &rx, &rz) != 2) return;
    size_t len;
    uint8_t *d = file_read(path, &len);
    if (!d || len < 8192) { free(d); return; }
    R.regions++;
    /* chunk payloads in index order (the order the allocation comparison writes them in) */
    Nbt *roots[1024] = {0};
    uint8_t *raws[1024] = {0};
    size_t raw_lens[1024] = {0};
    for (int idx = 0; idx < 1024; idx++) {
        int32_t o = be32(d + idx * 4);
        if (!o) continue;
        size_t start = (size_t)((uint32_t)o >> 8) * 4096;
        if (start + 5 > len) continue;
        int32_t n = be32(d + start);
        int type = d[start + 4];
        if (n <= 1 || start + 4 + (size_t)n > len) continue;
        size_t un;
        uint8_t *raw = type == 1 ? gzip_decompress(d + start + 5, (size_t)n - 1, &un)
                     : type == 2 ? zlib_decompress(d + start + 5, (size_t)n - 1, &un) : NULL;
        CHECK(raw != NULL, "%s chunk %d: compression %d unreadable", path, idx, type);
        if (!raw) continue;
        R.chunks++;
        if (type == 1) R.gzip_chunks++;
        if (type == 2) R.vanilla_zlib_bytes += (size_t)n - 1;
        Nbt *root = nbt_parse(raw, un);
        CHECK(root != NULL, "%s chunk %d: NBT unreadable", path, idx);
        if (!root) { free(raw); continue; }
        size_t sn;
        uint8_t *ser = nbt_serialize(root, &sn);
        int same = sn == un && !memcmp(ser, raw, un);
        if (!same && has_typed_empty_list(root)) { R.typed_empty_lists++; same = 2; }   /* vanilla normalises too */
        if (!same && !nbt_in_java_order(root)) { R.reordered_inputs++; same = 3; }       /* vanilla reorders too */
        CHECK(same, "%s chunk %d: NBT re-serialisation differs (%zu vs %zu bytes)", path, idx, sn, un);
        R.nbt_identical += same == 1;
        size_t zn;
        uint8_t *z = zlib_compress(ser, sn, &zn);
        R.our_zlib_bytes += zn;
        free(z);
        free(ser);
        roots[idx] = root; raws[idx] = raw; raw_lens[idx] = un;

        /* 2. chunk_from_nbt -> chunk_to_nbt. AnvilChunkLoader.loadChunk runs the data fixer first (world.c does too),
         * so a chunk from an older DataVersion is compared with its fixed NBT; those that a fix changed are counted */
        int cx = rx * 32 + (idx & 31), cz = rz * 32 + (idx >> 5);
        Nbt *fixed = root;
        if (!nbt_get(root, "DataVersion") || nbt_int(root, "DataVersion", -1) < 1343) {
            fixed = nbt_parse(raw, un);
            CHECK(datafix_process(DF_CHUNK, fixed), "%s chunk %d,%d: data fixer exception", path, cx, cz);
            size_t fn, rn;
            uint8_t *fd = nbt_serialize(fixed, &fn), *rd = nbt_serialize(root, &rn);
            if (fn != rn || memcmp(fd, rd, rn)) R.datafixed++;
            free(fd); free(rd);
        }
        const Nbt *lvl = nbt_get(fixed, "Level");
        if (!lvl) { if (fixed != root) nbt_free(fixed); continue; }
        section_paths_check(lvl);
        world_truncate_scheduled_ticks(w, 0);
        Chunk *c = chunk_from_nbt(w, fixed, cx, cz);
        CHECK(c != NULL, "%s chunk %d,%d: chunk_from_nbt failed", path, cx, cz);
        if (!c) { if (fixed != root) nbt_free(fixed); continue; }
        sky_paths_check(w, c);
        Nbt *back = chunk_to_nbt(w, c);
        R.unknown_blocks += normalise_unknown_blocks(nbt_get(lvl, "Sections"));
        const Nbt *blvl = nbt_get(back, "Level");
        /* AnvilChunkLoader.saveChunk stamps DataVersion 1343 whatever version the chunk was read from */
        int all = nbt_int(back, "DataVersion", 0) == 1343;
        if (nbt_int(root, "DataVersion", 0) != 1343) R.old_data_version++;
        for (int k = 0; k < LEVEL_KEY_COUNT; k++) {
            const Nbt *a = nbt_get(lvl, LEVEL_KEYS[k]), *b = nbt_get(blvl, LEVEL_KEYS[k]);
            int ok;
            if (!strcmp(LEVEL_KEYS[k], "TileTicks")) ok = ticks_match(a, b, cx, cz, &R.border_ticks);
            else ok = (!a && !b) || nbt_bits_equal(a, b);
            /* writeChunkToNBT always writes these; a chunk from an older version that lacks one gets the value
             * readChunkFromNBT defaulted to (0 / false), in vanilla as here */
            if (!ok && !a && b && (b->type == TAG_BYTE || b->type == TAG_LONG) && b->v.i == 0) { R.defaults_added++; ok = 1; }
            if (!ok) {
                R.key_diffs[k]++;
                all = 0;
                if (R.key_diffs[k] <= 3) {
                    printf("  diff %s chunk %d,%d Level.%s", path, cx, cz, LEVEL_KEYS[k]);
                    if (!strcmp(LEVEL_KEYS[k], "TileTicks")) {
                        for (int i = 0; a && i < a->count; i++) {
                            const Nbt *t = a->children[i];
                            if (!tick_in_chunk(t, cx, cz)) continue;
                            int found = 0;
                            for (int q = 0; b && q < b->count && !found; q++) found = nbt_bits_equal(t, b->children[q]);
                            if (!found) { printf(" [lost i=%s x=%d y=%d z=%d t=%d]", nbt_string(t, "i", "?"), (int)nbt_int(t, "x", 0),
                                                 (int)nbt_int(t, "y", 0), (int)nbt_int(t, "z", 0), (int)nbt_int(t, "t", 0)); break; }
                        }
                        printf(" orig %d ours %d", a ? a->count : 0, b ? b->count : 0);
                    } else if (!strcmp(LEVEL_KEYS[k], "Sections") && a && b) {
                        for (int s2 = 0; s2 < a->count && s2 < b->count; s2++) {
                            const Nbt *sa = a->children[s2], *sb = b->children[s2];
                            const Nbt *ba = nbt_get(sa, "Blocks"), *bb = nbt_get(sb, "Blocks");
                            const Nbt *da = nbt_get(sa, "Data"), *db = nbt_get(sb, "Data");
                            for (int q = 0; ba && bb && da && db && q < 4096; q++) {
                                int ma = (da->bytes[q >> 1] >> ((q & 1) * 4)) & 15, mb = (db->bytes[q >> 1] >> ((q & 1) * 4)) & 15;
                                if (ba->bytes[q] != bb->bytes[q] || ma != mb) {
                                    printf(" [section %d idx %d: %d:%d -> %d:%d]", (int)nbt_int(sa, "Y", -1), q,
                                           (uint8_t)ba->bytes[q], ma, (uint8_t)bb->bytes[q], mb);
                                    break;
                                }
                            }
                        }
                        printf(" sections orig %d ours %d", a->count, b->count);
                    } else {
                        printf(" orig %s ours %s", a ? "present" : "absent", b ? "present" : "absent");
                    }
                    printf("\n");
                }
            }
        }
        R.chunk_semantic += all;
        /* byte identity where the key order already agrees (LastUpdate copied over: it is a save timestamp) */
        Nbt *lu = nbt_get(blvl, "LastUpdate");
        if (lu) lu->v.i = nbt_int(lvl, "LastUpdate", 0);
        /* every compound is written in HashMap order, so a vanilla chunk (current DataVersion, no typed empty list, no
         * duplicate ticks) re-saved from chunk_from_nbt must give back its own bytes */
        if (all && fixed == root && nbt_in_java_order(root) && !has_typed_empty_list(root)) {
            R.chunk_bytes_same_order++;
            uint8_t *ours = nbt_serialize(back, &sn);
            int ident = sn == un && !memcmp(ours, raw, un);
            R.chunk_bytes_identical += ident;
            if (!ident && R.chunk_bytes_same_order - R.chunk_bytes_identical <= 3)
                printf("  bytes differ after the round trip: %s chunk %d,%d (%zu vs %zu bytes)\n", path, cx, cz, sn, un);
            free(ours);
        }
        nbt_free(back);
        if (fixed != root) nbt_free(fixed);
        for (int s = 0; s < CHUNK_SECTIONS; s++) free(c->sections[s]);
        nbt_free(c->entities_nbt); nbt_free(c->tile_entities_nbt); nbt_free(c->tile_ticks_nbt);
        free(c);
    }
    free(d);
    if (!do_alloc) {   /* the write passes are slow on big worlds: a few regions per dimension are enough */
        for (int idx = 0; idx < 1024; idx++) { nbt_free(roots[idx]); free(raws[idx]); }
        return;
    }

    /* 3. sector allocation against RegionFile.write, then read back */
    char dir[1400], out[1400];
    snprintf(dir, sizeof dir, "%s/region", scratch);
    dir_create(scratch);
    dir_create(dir);
    snprintf(out, sizeof out, "%s/%s", dir, file);
    remove(out);
    SimRegion sim;
    sim_init(&sim);
    int written = 0;
    for (int pass = 0; pass < 3; pass++) {
        for (int idx = 0; idx < 1024; idx++) {
            if (!roots[idx]) continue;
            Nbt *root = roots[idx];
            Nbt *pad = NULL;
            if (pass == 2 && (idx % 3) == 0) {                       /* grow every third chunk by ~6 KiB: it moves */
                pad = nbt_new(TAG_BYTE_ARRAY, "SlopCraftTestPad");
                pad->count = 6000;
                pad->bytes = malloc(6000);
                for (int i = 0; i < 6000; i++) pad->bytes[i] = (uint8_t)(i * 2654435761u >> 13);
                nbt_add(root, pad);
            }
            size_t sn, zn;
            uint8_t *ser = nbt_serialize(root, &sn);
            uint8_t *z = zlib_compress(ser, sn, &zn);
            free(ser); free(z);
            int cx = rx * 32 + (idx & 31), cz = rz * 32 + (idx >> 5);
            CHECK(region_write_chunk(dir, cx, cz, root), "region_write_chunk %s %d", out, idx);
            sim_write(&sim, idx, (int)zn);
            written++;
        }
        /* RegionFile.write runs once per save; the engine's queue replaces a chunk's save that has not been written
         * yet by its newer one (fewer writes, the same chunk on disk), which on a loaded machine moves sectors the
         * simulation allocates for every pass. Let each pass reach the disk before the next one starts. */
        region_flush();
    }
    region_close_all();
    uint8_t *nd = file_read(out, &len);
    int match = nd && len >= 8192;
    for (int idx = 0; match && idx < 1024; idx++) if (be32(nd + idx * 4) != sim.offsets[idx]) {
        printf("  offset %d: ours %08x vanilla %08x\n", idx, (unsigned)be32(nd + idx * 4), (unsigned)sim.offsets[idx]);
        match = 0;
    }
    CHECK(match, "%s: sector allocation differs from RegionFile.write", out);
    R.alloc_regions++;
    R.alloc_match += match;
    free(nd);
    /* read back (the last pass wrote the padded roots) */
    int back_ok = 1;
    for (int idx = 0; idx < 1024; idx++) {
        if (!roots[idx]) continue;
        int cx = rx * 32 + (idx & 31), cz = rz * 32 + (idx >> 5);
        Nbt *t = region_read_chunk(dir, cx, cz);
        size_t a, b;
        uint8_t *x = t ? nbt_serialize(t, &a) : NULL, *y = nbt_serialize(roots[idx], &b);
        if (!x || a != b || memcmp(x, y, a)) back_ok = 0;
        free(x); free(y); nbt_free(t);
    }
    region_close_all();
    CHECK(back_ok, "%s: chunks read back differ", out);
    R.readback_ok += back_ok;
    remove(out);
    for (int idx = 0; idx < 1024; idx++) { nbt_free(roots[idx]); free(raws[idx]); }
    (void)raw_lens; (void)written;
}

/* ---------------------------------------------------------------- .dat files */
static void test_dat(const char *path) {
    size_t n, un;
    uint8_t *d = file_read(path, &n);
    if (!d || n < 3) { free(d); return; }
    int gz = d[0] == 0x1F && d[1] == 0x8B;
    uint8_t *raw = gz ? gzip_decompress(d, n, &un) : d;
    if (!gz) un = n;
    if (!raw) {                                                        /* not NBT at all: reported, not a failure */
        printf("  note: %s is neither gzip nor raw NBT\n", path);
        free(d);
        return;
    }
    Nbt *t = nbt_parse(raw, un);
    R.dat_files++;
    CHECK(t != NULL, "%s: unreadable NBT", path);
    if (t) {
        size_t sn;
        uint8_t *ser = nbt_serialize(t, &sn);
        int same = sn == un && !memcmp(ser, raw, un);
        if (!same && has_typed_empty_list(t)) { R.typed_empty_lists++; same = 2; }
        if (!same && !nbt_in_java_order(t)) { R.reordered_inputs++; same = 3; }
        CHECK(same, "%s: NBT re-serialisation differs", path);
        R.dat_identical += same == 1;
        if (gz) {   /* our gzip framing reads back to the same bytes */
            size_t zn, bn;
            uint8_t *z = gzip_compress(ser, sn, &zn), *b = gzip_decompress(z, zn, &bn);
            CHECK(b && bn == sn && !memcmp(b, ser, sn) && z[9] == 0, "%s: gzip round trip", path);
            free(z); free(b);
        }
        free(ser);
        nbt_free(t);
    }
    if (raw != d) free(raw);
    free(d);
}

static void test_dat_dir(const char *dir) {
    DIR *dd = opendir(dir);
    if (!dd) return;
    struct dirent *e;
    while ((e = readdir(dd))) {
        if (!ends_with(e->d_name, ".dat") && !ends_with(e->d_name, ".dat_old")) continue;
        char p[1400];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        test_dat(p);
    }
    closedir(dd);
}

/* ---------------------------------------------------------------- stats json */
static void test_stats_dir(const char *dir) {
    DIR *dd = opendir(dir);
    if (!dd) return;
    struct dirent *e;
    while ((e = readdir(dd))) {
        if (!ends_with(e->d_name, ".json")) continue;
        char p[1400];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        size_t n;
        char *txt = (char *)file_read(p, &n);
        if (!txt) continue;
        R.stats_files++;
        stats_reset();
        int count = stats_from_json(txt);
        char *out = stats_to_json();
        JVal *a = json_parse(txt), *b = json_parse(out);
        int ok = a && b && a->type == J_OBJ && b->type == J_OBJ && b->count == count;
        for (int i = 0; ok && i < a->count; i++) {
            const JVal *va = a->items[i], *vb = json_get(b, a->keys[i]);
            if (va->type == J_OBJ) va = json_get(va, "value");                /* pre-1.12 {"value":n,"progress":..} */
            if (!va || va->type != J_NUM) continue;
            ok = vb && vb->type == J_NUM && vb->num == va->num;
        }
        CHECK(ok, "%s: statistics round trip", p);
        R.stats_ok += ok;
        json_free(a); json_free(b); free(out); free(txt);
    }
    closedir(dd);
}

/* ---------------------------------------------------------------- one world */
static void test_world(const char *saves, const char *name) {
    char wdir[1200];
    snprintf(wdir, sizeof wdir, "%s/%s", saves, name);
    char lvl[1300];
    snprintf(lvl, sizeof lvl, "%s/level.dat", wdir);
    if (!file_exists(lvl)) return;
    R.worlds++;
    static const struct { int dim; const char *sub; } DIMS[3] = {{0, "region"}, {-1, "DIM-1/region"}, {1, "DIM1/region"}};
    for (int k = 0; k < 3; k++) {
        char rdir[1300];
        snprintf(rdir, sizeof rdir, "%s/%s", wdir, DIMS[k].sub);
        if (!is_dir(rdir)) continue;
        World *w = world_open(wdir, DIMS[k].dim);
        CHECK(w != NULL, "%s: world_open", wdir);
        if (!w) continue;
        w->read_only = 1;                                              /* never write into the save */
        DIR *dd = opendir(rdir);
        struct dirent *e;
        int allocs = 0;
        while (dd && (e = readdir(dd))) {
            if (ends_with(e->d_name, ".mcr")) R.mcr_files++;
            if (!ends_with(e->d_name, ".mca")) continue;
            char scratch[1400];
            snprintf(scratch, sizeof scratch, "build/tmp/test_saves/%s_%d", name, DIMS[k].dim);
            dir_create("build/tmp");
            dir_create("build/tmp/test_saves");
            if (g_max_regions && R.regions >= g_max_regions) break;
            test_region(w, rdir, e->d_name, scratch, allocs++ < 3);
        }
        if (dd) closedir(dd);
        region_close_all();
        /* the world is deliberately not closed (world_close saves); it is small and the process ends */
    }
    char p[1300];
    test_dat(lvl);
    snprintf(p, sizeof p, "%s/level.dat_old", wdir);
    if (file_exists(p)) test_dat(p);
    snprintf(p, sizeof p, "%s/playerdata", wdir);
    test_dat_dir(p);
    snprintf(p, sizeof p, "%s/data", wdir);
    test_dat_dir(p);
    snprintf(p, sizeof p, "%s/stats", wdir);
    test_stats_dir(p);
}

/* ---------------------------------------------------------------- 5. AnvilSaveConverter (McRegion -> Anvil) */
/* A synthetic McRegion world is written under build/tmp/anvil_conv by hand (old 128-high chunks: Blocks x/z/y with y
 * fastest, nibble arrays in the same order, HeightMap bytes), converted with anvil_convert_map_format and checked
 * against values derived here directly from ChunkLoader.convertToAnvilFormat / AnvilSaveConverter. */
static uint32_t conv_rng;
static int conv_next(int n) { conv_rng = conv_rng * 1103515245u + 12345u; return (int)((conv_rng >> 16) % (uint32_t)n); }

static void delete_tree_simple(const char *path) {
    DIR *d = opendir(path);
    if (!d) { remove(path); return; }
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char sub[1400];
        snprintf(sub, sizeof sub, "%s/%s", path, e->d_name);
        if (is_dir(sub)) delete_tree_simple(sub);
        else remove(sub);
    }
    closedir(d);
    rmdir(path);
}

static Nbt *mk_bytes(const char *name, const uint8_t *d, int n) {
    Nbt *t = nbt_new(TAG_BYTE_ARRAY, name);
    t->bytes = malloc((size_t)n + 1);
    memcpy(t->bytes, d, (size_t)n);
    t->count = n;
    return t;
}

typedef struct {
    int x, z;
    uint8_t blocks[32768], data[16384], sky[16384], light[16384], height[256];
} OldChunk;

/* old chunk: section 0 full of ids 1..255, 1 empty, 2 one id 200 block at (5, 40, 9), 3..6 empty, 7 one bedrock at
 * (15, 127, 15); every nibble random (the skipped sections' nibbles must disappear with them) */
static void old_chunk_fill(OldChunk *c, int x, int z, uint32_t seed) {
    conv_rng = seed;
    c->x = x; c->z = z;
    memset(c->blocks, 0, sizeof c->blocks);
    for (int bx = 0; bx < 16; bx++) for (int bz = 0; bz < 16; bz++) for (int y = 0; y < 16; y++)
        c->blocks[bx << 11 | bz << 7 | y] = (uint8_t)(1 + conv_next(255));
    c->blocks[5 << 11 | 9 << 7 | 40] = 200;
    c->blocks[15 << 11 | 15 << 7 | 127] = 7;
    for (int i = 0; i < 16384; i++) { c->data[i] = (uint8_t)conv_next(256); c->sky[i] = (uint8_t)conv_next(256); c->light[i] = (uint8_t)conv_next(256); }
    for (int i = 0; i < 256; i++) c->height[i] = (uint8_t)(i == 7 ? 128 : conv_next(129));   /* 128 is -128 as a byte */
}

static Nbt *old_chunk_nbt(const OldChunk *c, int variant) {
    Nbt *root = nbt_new(TAG_COMPOUND, "");
    Nbt *l = nbt_add(root, nbt_new(TAG_COMPOUND, "Level"));
    nbt_set_int(l, TAG_INT, "xPos", c->x);
    nbt_set_int(l, TAG_INT, "zPos", c->z);
    if (variant == 0) nbt_set_int(l, TAG_LONG, "LastUpdate", 123456789012LL);
    else nbt_set_int(l, TAG_INT, "LastUpdate", 4242);                /* an int LastUpdate reads through getLong */
    nbt_set_int(l, TAG_BYTE, "TerrainPopulated", variant == 0);
    nbt_add(l, mk_bytes("Blocks", c->blocks, 32768));
    nbt_add(l, mk_bytes("Data", c->data, 16384));
    nbt_add(l, mk_bytes("SkyLight", c->sky, 16384));
    nbt_add(l, mk_bytes("BlockLight", c->light, 16384));
    nbt_add(l, mk_bytes("HeightMap", c->height, 256));
    if (variant == 0) {
        Nbt *ents = nbt_add(l, nbt_new(TAG_LIST, "Entities"));
        Nbt *pig = nbt_add(ents, nbt_new(TAG_COMPOUND, NULL));
        nbt_set_string(pig, "id", "Pig");
        nbt_set_int(pig, TAG_SHORT, "Health", 10);
        Nbt *tes = nbt_add(l, nbt_new(TAG_LIST, "TileEntities"));
        Nbt *chest = nbt_add(tes, nbt_new(TAG_COMPOUND, NULL));
        nbt_set_string(chest, "id", "Chest");
        nbt_set_int(chest, TAG_INT, "x", c->x * 16 + 1);
        nbt_set_int(chest, TAG_INT, "y", 10);
        nbt_set_int(chest, TAG_INT, "z", c->z * 16 + 2);
        Nbt *ticks = nbt_add(l, nbt_new(TAG_LIST, "TileTicks"));
        Nbt *t = nbt_add(ticks, nbt_new(TAG_COMPOUND, NULL));
        nbt_set_int(t, TAG_INT, "i", 8);
        nbt_set_int(t, TAG_INT, "t", 5);
        nbt_set_int(t, TAG_INT, "x", c->x * 16);
        nbt_set_int(t, TAG_INT, "y", 60);
        nbt_set_int(t, TAG_INT, "z", c->z * 16);
    } else {
        /* Entities as a list of ints: getTagList(.., 10) gives a new empty list; no TileEntities / TileTicks */
        Nbt *ents = nbt_add(l, nbt_new(TAG_LIST, "Entities"));
        nbt_set_int(ents, TAG_INT, NULL, 1);
    }
    return root;
}

/* McRegion file: 1024 offsets + 1024 timestamps, chunks as length, version, compressed payload in 4 KiB sectors */
typedef struct { int x, z; Nbt *root; int version; int garbage; } McrChunk;
static void write_mcr(const char *path, const McrChunk *ch, int n) {
    Buf b = {0};
    static const uint8_t zero[8192];
    buf_push(&b, zero, 8192);
    for (int i = 0; i < n; i++) {
        size_t raw_len, z_len;
        uint8_t *raw = nbt_serialize(ch[i].root, &raw_len);
        uint8_t *z = ch[i].version == 1 ? gzip_compress(raw, raw_len, &z_len) : zlib_compress(raw, raw_len, &z_len);
        free(raw);
        if (ch[i].garbage) memset(z + 2, 0xFF, z_len > 40 ? 38 : z_len - 2);   /* corrupt deflate stream */
        int start = (int)(b.len / 4096), sectors = (int)((z_len + 5) / 4096 + 1);
        uint32_t len = (uint32_t)z_len + 1;
        uint8_t head[5] = {(uint8_t)(len >> 24), (uint8_t)(len >> 16), (uint8_t)(len >> 8), (uint8_t)len, (uint8_t)ch[i].version};
        buf_push(&b, head, 5);
        buf_push(&b, z, z_len);
        free(z);
        while (b.len % 4096) buf_push(&b, zero, 1);
        uint32_t o = (uint32_t)start << 8 | (uint32_t)sectors;
        uint8_t *op = b.data + (ch[i].x + ch[i].z * 32) * 4;
        op[0] = (uint8_t)(o >> 24); op[1] = (uint8_t)(o >> 16); op[2] = (uint8_t)(o >> 8); op[3] = (uint8_t)o;
    }
    file_write(path, b.data, b.len);
    buf_free(&b);
}

static int conv_progress[4096], conv_progress_n;
static void conv_progress_cb(void *ctx, int p) { (void)ctx; if (conv_progress_n < 4096) conv_progress[conv_progress_n++] = p; }

static void write_level(const char *dir, int version, const char *gen_name, int gen_version, const char *options, int64_t seed) {
    Nbt *root = nbt_new(TAG_COMPOUND, "");
    Nbt *d = nbt_add(root, nbt_new(TAG_COMPOUND, "Data"));
    nbt_set_string(d, "LevelName", "Converted");
    nbt_set_int(d, TAG_LONG, "RandomSeed", seed);
    nbt_set_string(d, "generatorName", gen_name);
    nbt_set_int(d, TAG_INT, "generatorVersion", gen_version);
    if (options) nbt_set_string(d, "generatorOptions", options);
    if (version) nbt_set_int(d, TAG_INT, "version", version);
    nbt_set_int(d, TAG_INT, "SpawnX", 8);
    nbt_set_int(d, TAG_INT, "SpawnY", 64);
    nbt_set_int(d, TAG_INT, "SpawnZ", 8);
    char p[1300];
    snprintf(p, sizeof p, "%s/level.dat", dir);
    nbt_save_gzip(p, root);
    nbt_free(root);
}

static int old_nibble(const uint8_t *a, int x, int y, int z) { int i = x << 11 | z << 7 | y; return (a[i >> 1] >> ((i & 1) * 4)) & 15; }
static int new_nibble(const uint8_t *a, int x, int y, int z) { int i = y << 8 | z << 4 | x; return (a[i >> 1] >> ((i & 1) * 4)) & 15; }

/* the converted Level of an OldChunk: key set, sections (present exactly where the old ids are not all 0), block ids,
 * Data / SkyLight / BlockLight re-ordered from x/z/y to y/z/x, HeightMap sign-extended, biomes as given */
static void check_converted(const Nbt *root, const OldChunk *c, const uint8_t *biomes, int variant, const char *what) {
    CHECK(root && root->type == TAG_COMPOUND, "%s: no chunk", what);
    if (!root) return;
    CHECK(root->count == 1 && !nbt_get(root, "DataVersion"), "%s: root holds only Level (no DataVersion)", what);
    const Nbt *l = nbt_get(root, "Level");
    CHECK(l && l->count == 10, "%s: Level has %d keys, expected 10", what, l ? l->count : -1);
    if (!l) return;
    static const char *const keys[10] = {"xPos", "zPos", "LastUpdate", "HeightMap", "TerrainPopulated", "Sections", "Biomes",
                                         "Entities", "TileEntities", "TileTicks"};
    for (int k = 0; k < 10; k++) CHECK(nbt_get(l, keys[k]) != NULL, "%s: Level.%s missing", what, keys[k]);
    CHECK(nbt_int(l, "xPos", -99) == c->x && nbt_int(l, "zPos", -99) == c->z, "%s: position", what);
    const Nbt *lu = nbt_get(l, "LastUpdate");
    CHECK(lu && lu->type == TAG_LONG && lu->v.i == (variant == 0 ? 123456789012LL : 4242), "%s: LastUpdate", what);
    const Nbt *tp = nbt_get(l, "TerrainPopulated");
    CHECK(tp && tp->type == TAG_BYTE && tp->v.i == (variant == 0), "%s: TerrainPopulated", what);
    const Nbt *hm = nbt_get(l, "HeightMap");
    int hm_ok = hm && hm->type == TAG_INT_ARRAY && hm->count == 256;
    for (int i = 0; hm_ok && i < 256; i++) if (hm->ints[i] != (int)(int8_t)c->height[i]) hm_ok = 0;
    CHECK(hm_ok, "%s: HeightMap int array (sign-extended bytes)", what);
    CHECK(hm_ok && hm->ints[7] == -128, "%s: height 128 stored as -128", what);
    const Nbt *bi = nbt_get(l, "Biomes");
    CHECK(bi && bi->type == TAG_BYTE_ARRAY && bi->count == 256 && !memcmp(bi->bytes, biomes, 256), "%s: Biomes", what);
    const Nbt *secs = nbt_get(l, "Sections");
    int expect_y[8], ne = 0;
    for (int s = 0; s < 8; s++) {
        int any = 0;
        for (int x = 0; x < 16; x++) for (int z = 0; z < 16; z++) for (int y = 0; y < 16; y++) any |= c->blocks[x << 11 | z << 7 | (s * 16 + y)];
        if (any) expect_y[ne++] = s;
    }
    CHECK(ne == 3 && expect_y[0] == 0 && expect_y[1] == 2 && expect_y[2] == 7, "%s: fixture sections", what);
    CHECK(secs && secs->type == TAG_LIST && secs->count == ne, "%s: %d sections, expected %d (empty ones skipped)", what, secs ? secs->count : -1, ne);
    for (int k = 0; secs && k < secs->count && k < ne; k++) {
        const Nbt *s = secs->children[k];
        int sy = expect_y[k];
        CHECK(s->count == 5 && nbt_int(s, "Y", -1) == sy && !nbt_get(s, "Add"), "%s: section %d keys / Y (no Add)", what, k);
        const Nbt *b = nbt_get(s, "Blocks"), *d = nbt_get(s, "Data"), *sl = nbt_get(s, "SkyLight"), *bl = nbt_get(s, "BlockLight");
        if (!b || b->count != 4096 || !d || d->count != 2048 || !sl || sl->count != 2048 || !bl || bl->count != 2048) {
            CHECK(0, "%s: section %d array sizes", what, sy);
            continue;
        }
        int bad_b = 0, bad_d = 0, bad_s = 0, bad_l = 0;
        for (int x = 0; x < 16; x++) for (int y = 0; y < 16; y++) for (int z = 0; z < 16; z++) {
            int oy = sy * 16 + y;
            if (b->bytes[y << 8 | z << 4 | x] != c->blocks[x << 11 | z << 7 | oy]) bad_b++;
            if (new_nibble(d->bytes, x, y, z) != old_nibble(c->data, x, oy, z)) bad_d++;
            if (new_nibble(sl->bytes, x, y, z) != old_nibble(c->sky, x, oy, z)) bad_s++;
            if (new_nibble(bl->bytes, x, y, z) != old_nibble(c->light, x, oy, z)) bad_l++;
        }
        CHECK(!bad_b && !bad_d && !bad_s && !bad_l, "%s: section %d: %d ids, %d data, %d sky, %d block light differ", what, sy, bad_b, bad_d, bad_s, bad_l);
        if (sy == 2) CHECK(b->bytes[8 << 8 | 9 << 4 | 5] == 200, "%s: id 200 at (5, 40, 9)", what);
    }
    const Nbt *e = nbt_get(l, "Entities"), *te = nbt_get(l, "TileEntities"), *tt = nbt_get(l, "TileTicks");
    if (variant == 0) {
        CHECK(e && e->type == TAG_LIST && e->count == 1 && !strcmp(nbt_string(e->children[0], "id", ""), "Pig") &&
              nbt_int(e->children[0], "Health", 0) == 10, "%s: Entities copied", what);
        CHECK(te && te->count == 1 && !strcmp(nbt_string(te->children[0], "id", ""), "Chest") && nbt_int(te->children[0], "z", 0) == c->z * 16 + 2,
              "%s: TileEntities copied", what);
        CHECK(tt && tt->count == 1 && nbt_int(tt->children[0], "i", 0) == 8 && nbt_int(tt->children[0], "t", 0) == 5, "%s: TileTicks copied", what);
    } else {
        CHECK(e && e->type == TAG_LIST && e->count == 0, "%s: non-compound Entities list replaced by an empty list", what);
        CHECK(te && te->type == TAG_LIST && te->count == 0 && tt && tt->type == TAG_LIST && tt->count == 0,
              "%s: absent TileEntities / TileTicks written as empty lists", what);
    }
}

/* offset table entry of an Anvil region (RegionFile.isChunkSaved) */
static int32_t mca_offset(const char *path, int x, int z) {
    size_t len;
    uint8_t *d = file_read(path, &len);
    int32_t o = 0;
    if (d && len >= 4096) {
        const uint8_t *p = d + (x + z * 32) * 4;
        o = (int32_t)((uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]);
    }
    free(d);
    return o;
}

static int round_java(double v) { return (int)floor(v + 0.5); }

static void test_converter(void) {
    const int64_t SEED = 1234567890123LL;
    const char *W = "build/tmp/anvil_conv/w1";
    dir_create("build/tmp");
    dir_create("build/tmp/anvil_conv");
    delete_tree_simple(W);
    dir_create(W);
    char p[1400], q[1400];
    snprintf(p, sizeof p, "%s/region", W); dir_create(p);
    snprintf(p, sizeof p, "%s/DIM-1", W); dir_create(p);
    snprintf(p, sizeof p, "%s/DIM-1/region", W); dir_create(p);
    snprintf(p, sizeof p, "%s/DIM1", W); dir_create(p);
    snprintf(p, sizeof p, "%s/DIM1/region", W); dir_create(p);
    write_level(W, 19132, "default", 1, NULL, SEED);
    snprintf(p, sizeof p, "%s/level.dat_old", W);
    file_write(p, (const uint8_t *)"old", 3);
    size_t lvl_len;
    snprintf(p, sizeof p, "%s/level.dat", W);
    uint8_t *lvl_bytes = file_read(p, &lvl_len);
    CHECK(anvil_save_version(W) == 19132 && anvil_is_old_map_format(W), "fixture is a McRegion world");

    static OldChunk a, b, c, d, e, f, nch, ech;
    old_chunk_fill(&a, 0, 0, 1);
    old_chunk_fill(&b, 1, 0, 2);
    old_chunk_fill(&c, 3, 2, 3);        /* already in the .mca: must be left alone */
    old_chunk_fill(&d, -1, 5, 4);       /* r.-1.0 local (31, 5), gzip-compressed */
    old_chunk_fill(&e, 32, 0, 5);       /* r.1.0 (0, 0): converted before the corrupt (0, 1) ... */
    old_chunk_fill(&f, 34, 0, 6);       /* ... r.1.0 (2, 0): never reached, the IOException ends the file */
    old_chunk_fill(&nch, 0, 0, 7);
    old_chunk_fill(&ech, 0, 0, 8);
    McrChunk r00[5] = {{0, 0, old_chunk_nbt(&a, 0), 2, 0}, {1, 0, old_chunk_nbt(&b, 1), 2, 0}, {3, 2, old_chunk_nbt(&c, 0), 2, 0},
                       {4, 4, old_chunk_nbt(&a, 0), 3, 0} /* unknown version byte: "Failed to fetch input stream" */,
                       {6, 6, old_chunk_nbt(&a, 0), 2, 0}};
    snprintf(p, sizeof p, "%s/region/r.0.0.mcr", W);
    write_mcr(p, r00, 5);
    McrChunk rm10[1] = {{31, 5, old_chunk_nbt(&d, 0), 1, 0}};
    snprintf(p, sizeof p, "%s/region/r.-1.0.mcr", W);
    write_mcr(p, rm10, 1);
    McrChunk r10[3] = {{0, 0, old_chunk_nbt(&e, 0), 2, 0}, {0, 1, old_chunk_nbt(&e, 0), 2, 1}, {2, 0, old_chunk_nbt(&f, 0), 2, 0}};
    snprintf(p, sizeof p, "%s/region/r.1.0.mcr", W);
    write_mcr(p, r10, 3);
    McrChunk rn[1] = {{0, 0, old_chunk_nbt(&nch, 0), 2, 0}}, re[1] = {{0, 0, old_chunk_nbt(&ech, 0), 2, 0}};
    snprintf(p, sizeof p, "%s/DIM-1/region/r.0.0.mcr", W);
    write_mcr(p, rn, 1);
    snprintf(p, sizeof p, "%s/DIM1/region/r.0.0.mcr", W);
    write_mcr(p, re, 1);
    for (int i = 0; i < 5; i++) nbt_free(r00[i].root);
    for (int i = 0; i < 3; i++) nbt_free(r10[i].root);
    nbt_free(rm10[0].root); nbt_free(rn[0].root); nbt_free(re[0].root);
    /* a chunk already saved in the .mca (isChunkSaved) is not converted again */
    snprintf(p, sizeof p, "%s/region", W);
    Nbt *marker = nbt_new(TAG_COMPOUND, "");
    nbt_set_string(nbt_add(marker, nbt_new(TAG_COMPOUND, "Level")), "marker", "keep");
    region_write_chunk(p, 3, 2, marker);
    nbt_free(marker);
    region_close_all();

    conv_progress_n = 0;
    CHECK(anvil_convert_map_format(W, conv_progress_cb, NULL) == 1, "convert returned 0");

    /* level.dat_mcr is the old level.dat, level.dat the WorldInfo with version 19133, level.dat_old deleted */
    size_t mcr_len;
    snprintf(p, sizeof p, "%s/level.dat_mcr", W);
    uint8_t *mcr_bytes = file_read(p, &mcr_len);
    CHECK(mcr_bytes && lvl_bytes && mcr_len == lvl_len && !memcmp(mcr_bytes, lvl_bytes, lvl_len), "level.dat renamed to level.dat_mcr");
    free(mcr_bytes); free(lvl_bytes);
    CHECK(anvil_save_version(W) == 19133 && !anvil_is_old_map_format(W), "level.dat version 19133 after conversion");
    snprintf(p, sizeof p, "%s/level.dat_old", W);
    CHECK(!file_exists(p), "saveWorldInfo deleted level.dat_old");
    snprintf(p, sizeof p, "%s/data", W);
    CHECK(is_dir(p), "AnvilSaveHandler created data/");
    WorldInfo wi;
    memset(&wi, 0, sizeof wi);
    CHECK(world_load_info(W, &wi) && !strcmp(wi.level_name, "Converted") && wi.seed == SEED && !strcmp(wi.generator_name, "default"),
          "converted WorldInfo keeps name / seed / generator");
    nbt_free(wi.raw);
    static const char *const kept[5] = {"region/r.0.0.mcr", "region/r.-1.0.mcr", "region/r.1.0.mcr", "DIM-1/region/r.0.0.mcr", "DIM1/region/r.0.0.mcr"};
    for (int i = 0; i < 5; i++) { snprintf(p, sizeof p, "%s/%s", W, kept[i]); CHECK(file_exists(p), "%s kept", kept[i]); }

    /* biomes: the overworld BiomeProvider for the seed (what src/gen's generator reports for those columns), HELL and
     * SKY in the other dimensions */
    ChunkGenerator *gen = gen_create("default", "", SEED, 0, 1);
    uint8_t bio[256];
#define GEN_BIOMES(cx, cz) do { for (int bz = 0; bz < 16; bz++) for (int bx = 0; bx < 16; bx++) \
        bio[bz << 4 | bx] = (uint8_t)gen_biome_at(gen, (cx) * 16 + bx, (cz) * 16 + bz); } while (0)
    snprintf(p, sizeof p, "%s/region", W);
    Nbt *ch;
    GEN_BIOMES(0, 0);
    ch = region_read_chunk(p, 0, 0); check_converted(ch, &a, bio, 0, "r.0.0 (0,0)"); nbt_free(ch);
    GEN_BIOMES(1, 0);
    ch = region_read_chunk(p, 1, 0); check_converted(ch, &b, bio, 1, "r.0.0 (1,0)"); nbt_free(ch);
    GEN_BIOMES(-1, 5);
    ch = region_read_chunk(p, -1, 5); check_converted(ch, &d, bio, 0, "r.-1.0 (31,5) gzip"); nbt_free(ch);
    GEN_BIOMES(32, 0);
    ch = region_read_chunk(p, 32, 0); check_converted(ch, &e, bio, 0, "r.1.0 (0,0)"); nbt_free(ch);
    /* a wider sample of the provider: anvil_chunk_biomes against the generator's getBiome for 64 chunks */
    AnvilBiomes ab;
    anvil_biomes_init(&ab, "default", "", SEED, 0);
    int bio_bad = 0, seen[256] = {0}, distinct = 0;
    for (int cz = -40; cz < 40; cz += 10) for (int cx = -40; cx < 40; cx += 10) {
        uint8_t got[256];
        anvil_chunk_biomes(&ab, cx, cz, got);
        GEN_BIOMES(cx, cz);
        if (memcmp(got, bio, 256)) bio_bad++;
        for (int i = 0; i < 256; i++) if (!seen[got[i]]++) distinct++;
    }
    anvil_biomes_free(&ab);
    CHECK(bio_bad == 0 && distinct > 3, "converter biomes = generator biomes (%d chunks differ, %d distinct ids)", bio_bad, distinct);
    gen_destroy(gen);
    ch = region_read_chunk(p, 3, 2);
    CHECK(ch && !strcmp(nbt_string(nbt_get(ch, "Level"), "marker", ""), "keep"), "chunk already in the .mca left alone");
    nbt_free(ch);
    snprintf(q, sizeof q, "%s/region/r.0.0.mca", W);
    CHECK(mca_offset(q, 4, 4) == 0, "unreadable stream (version byte 3) skipped");
    CHECK(mca_offset(q, 6, 6) != 0, "chunk after a skipped stream still converted");
    snprintf(q, sizeof q, "%s/region/r.1.0.mca", W);
    CHECK(mca_offset(q, 0, 0) != 0 && mca_offset(q, 0, 1) == 0 && mca_offset(q, 2, 0) == 0,
          "an IOException ends the region file (rows after it are not converted)");
    memset(bio, 8, sizeof bio);   /* Biomes.HELL */
    snprintf(p, sizeof p, "%s/DIM-1/region", W);
    ch = region_read_chunk(p, 0, 0); check_converted(ch, &nch, bio, 0, "nether"); nbt_free(ch);
    memset(bio, 9, sizeof bio);   /* Biomes.SKY */
    snprintf(p, sizeof p, "%s/DIM1/region", W);
    ch = region_read_chunk(p, 0, 0); check_converted(ch, &ech, bio, 0, "end"); nbt_free(ch);
    region_close_all();

    /* progress: setLoadingProgress(0), then per file the row percentages of convertChunks (when above the file's
     * start) and round(100 * files done / total); r.1.0.mcr (third) reports no rows, its IOException comes in row 0 */
    int expect[1024], ne = 0, total = 5;
    expect[ne++] = 0;
    for (int n = 0; n < total; n++) {
        if (n != 2)
            for (int i = 0; i < 32; i++) {
                int before = round_java(100.0 * (n * 1024) / (total * 1024)), now = round_java(100.0 * ((i + 1) * 32 + n * 1024) / (total * 1024));
                if (now > before) expect[ne++] = now;
            }
        expect[ne++] = round_java(100.0 * (n + 1) / total);
    }
    int prog_ok = conv_progress_n == ne;
    for (int i = 0; prog_ok && i < ne; i++) if (conv_progress[i] != expect[i]) prog_ok = 0;
    CHECK(prog_ok, "progress sequence (%d calls, expected %d)", conv_progress_n, ne);
    printf("converter: %d progress calls, last %d%%\n", conv_progress_n, conv_progress_n ? conv_progress[conv_progress_n - 1] : -1);

    /* a flat world converts with BiomeProviderSingle(PLAINS), not the preset's biome; DEFAULT_1_1 (generatorVersion 0)
     * uses the 1.1 GenLayerBiome and is saved as DEFAULT */
    static const struct { const char *dir, *gen; int gen_version; const char *opts, *gen_type; } VAR[2] = {
        {"build/tmp/anvil_conv/flat", "flat", 0, "3;minecraft:bedrock,2*minecraft:dirt,minecraft:grass;2;", NULL},
        {"build/tmp/anvil_conv/old11", "default", 0, NULL, "default_1_1"}};
    for (int v = 0; v < 2; v++) {
        delete_tree_simple(VAR[v].dir);
        dir_create(VAR[v].dir);
        snprintf(p, sizeof p, "%s/region", VAR[v].dir);
        dir_create(p);
        write_level(VAR[v].dir, 19132, VAR[v].gen, VAR[v].gen_version, VAR[v].opts, SEED);
        /* the fixture chunk: for DEFAULT_1_1 one whose 1.1 biomes differ from the DEFAULT ones (they only differ in
         * the warm climate zones) */
        int tx = 5, tz = 7;
        if (VAR[v].gen_type) {
            ChunkGenerator *g11 = gen_create(VAR[v].gen_type, "", SEED, 0, 1), *gdef = gen_create("default", "", SEED, 0, 1);
            int found = 0;
            for (int k = 0; k < 64 * 64 && !found; k++) {
                int cx = ((k & 63) - 32) * 8, cz = ((k >> 6) - 32) * 8;
                for (int i = 0; i < 256 && !found; i++)
                    if (gen_biome_at(g11, cx * 16 + (i & 15), cz * 16 + (i >> 4)) != gen_biome_at(gdef, cx * 16 + (i & 15), cz * 16 + (i >> 4))) {
                        tx = cx; tz = cz; found = 1;
                    }
            }
            gen_destroy(g11);
            gen_destroy(gdef);
            CHECK(found, "a chunk where DEFAULT_1_1 and DEFAULT biomes differ");
        }
        a.x = tx; a.z = tz;
        McrChunk one[1] = {{tx, tz, old_chunk_nbt(&a, 0), 2, 0}};
        one[0].x = tx & 31; one[0].z = tz & 31;
        snprintf(p, sizeof p, "%s/region/r.%d.%d.mcr", VAR[v].dir, tx >> 5, tz >> 5);
        write_mcr(p, one, 1);
        nbt_free(one[0].root);
        CHECK(anvil_convert_map_format(VAR[v].dir, NULL, NULL) == 1, "%s: convert", VAR[v].dir);
        if (VAR[v].gen_type) {
            gen = gen_create(VAR[v].gen_type, "", SEED, 0, 1);
            GEN_BIOMES(tx, tz);
            gen_destroy(gen);
        } else {
            memset(bio, 1, sizeof bio);   /* Biomes.PLAINS */
        }
        snprintf(p, sizeof p, "%s/region", VAR[v].dir);
        ch = region_read_chunk(p, tx, tz);
        check_converted(ch, &a, bio, 0, VAR[v].dir);
        nbt_free(ch);
        region_close_all();
        memset(&wi, 0, sizeof wi);
        CHECK(world_load_info(VAR[v].dir, &wi) && !strcmp(wi.generator_name, v == 0 ? "flat" : "default") &&
              nbt_int(nbt_get(wi.raw, "Data"), "generatorVersion", -1) == (v == 0 ? 0 : 1), "%s: generator after conversion", VAR[v].dir);
        nbt_free(wi.raw);
    }
#undef GEN_BIOMES
    /* nothing to convert: a world without "version" (0) is old too and just gets a 19133 level.dat */
    const char *E = "build/tmp/anvil_conv/empty";
    delete_tree_simple(E);
    dir_create(E);
    write_level(E, 0, "default", 1, NULL, SEED);
    CHECK(anvil_save_version(E) == 0 && anvil_is_old_map_format(E), "missing version is old");
    conv_progress_n = 0;
    CHECK(anvil_convert_map_format(E, conv_progress_cb, NULL) == 1 && conv_progress_n == 1 && conv_progress[0] == 0 &&
          anvil_save_version(E) == 19133, "empty conversion");
    CHECK(!anvil_is_old_map_format("build/tmp/anvil_conv/does_not_exist"), "no world: not old");
    delete_tree_simple("build/tmp/anvil_conv");
}

/* ---------------------------------------------------------------- 5. data fixer (DataFixesManager.createFixer) */
/* expected results are derived from the 1.12.2 fixes / walkers in tools/src-mcp/net/minecraft/util/datafix */
static void snbt_dump(const Nbt *t, Buf *b) {
    char tmp[64];
    switch (t->type) {
    case TAG_BYTE: snprintf(tmp, sizeof tmp, "%db", (int)t->v.i); break;
    case TAG_SHORT: snprintf(tmp, sizeof tmp, "%ds", (int)t->v.i); break;
    case TAG_INT: snprintf(tmp, sizeof tmp, "%d", (int)t->v.i); break;
    case TAG_LONG: snprintf(tmp, sizeof tmp, "%lldL", (long long)t->v.i); break;
    case TAG_FLOAT: snprintf(tmp, sizeof tmp, "%gf", t->v.d); break;
    case TAG_DOUBLE: snprintf(tmp, sizeof tmp, "%gd", t->v.d); break;
    case TAG_STRING: buf_push(b, "\"", 1); buf_push(b, t->str, strlen(t->str)); buf_push(b, "\"", 1); return;
    case TAG_LIST: case TAG_COMPOUND:
        buf_push(b, t->type == TAG_LIST ? "[" : "{", 1);
        for (int i = 0; i < t->count; i++) {
            if (i) buf_push(b, ",", 1);
            if (t->type == TAG_COMPOUND) { buf_push(b, t->children[i]->name, strlen(t->children[i]->name)); buf_push(b, ":", 1); }
            snbt_dump(t->children[i], b);
        }
        buf_push(b, t->type == TAG_LIST ? "]" : "}", 1);
        return;
    default: snprintf(tmp, sizeof tmp, "<array %d>", t->count); break;
    }
    buf_push(b, tmp, strlen(tmp));
}
static void snbt_print(const char *label, const Nbt *t) {
    Buf b = {0};
    if (t) snbt_dump(t, &b);
    buf_push(&b, "", 1);
    printf("    %s %s\n", label, t ? (char *)b.data : "(null)");
    buf_free(&b);
}
/* datafix_process_version(type, in, version) must give expect (compound order ignored) */
static void df_expect(const char *what, DfType type, int version, const char *in, const char *expect, int want_ok) {
    Nbt *t = nbt_parse_snbt(in), *e = nbt_parse_snbt(expect);
    CHECK(t && e, "datafix %s: bad test SNBT", what);
    if (!t || !e) { nbt_free(t); nbt_free(e); return; }
    int ok;
    Nbt *r = datafix_process_version(type, t, version, &ok);
    int eq = nbt_bits_equal(r, e);
    CHECK(ok == want_ok && (!want_ok || eq), "datafix %s (ok %d)", what, ok);
    if (want_ok && !eq) { snbt_print("got   ", r); snbt_print("expect", e); }
    nbt_free(r);
    nbt_free(e);
}
static void df_json(const char *in, const char *expect, int want_ok) {
    int ok;
    char *j = datafix_strict_json(in, &ok);
    CHECK(ok == want_ok && (!want_ok || !strcmp(j, expect)), "strict JSON of [%s]: got [%s] ok %d, expected [%s]", in, j, ok, expect);
    free(j);
}
static void test_datafix(void) {
    int f0 = fails;
    /* SignStrictJSON / BookPagesStrictJSON text conversion (Gson 2.8.0 lenient reader, HTML-safe writer) */
    df_json("", "{\"text\":\"\"}", 1);
    df_json("null", "{\"text\":\"\"}", 1);
    df_json("Hello", "{\"text\":\"Hello\"}", 1);
    df_json("Don't <b> & a=b", "{\"text\":\"Don\\u0027t \\u003cb\\u003e \\u0026 a\\u003db\"}", 1);
    df_json("tab\there", "{\"text\":\"tab\\there\"}", 1);
    df_json("\"quoted\"", "{\"text\":\"quoted\"}", 1);
    df_json("\"a\\u0041\\q\"", "{\"text\":\"aAq\"}", 1);                       /* 2.8.0: unknown escape = the char */
    df_json("\"", "{\"text\":\"\\\"\"}", 1);                                    /* unterminated: kept as text */
    df_json("\"12\" \"34\"", "{\"text\":\"12\"}", 1);                           /* only the first value is read */
    df_json("{\"text\":\"a\",\"color\":\"red\"}", "{\"color\":\"red\",\"text\":\"a\"}", 1);
    df_json("{\"text\":\"a\",\"color\":\"Red\"}", "{\"text\":\"a\"}", 1);         /* unknown colour name: null */
    df_json("{\"text\":\"a\",\"color\":true}", "{\"text\":\"{\\\"text\\\":\\\"a\\\",\\\"color\\\":true}\"}", 1);
    df_json("{\"text\":\"x\",\"bold\":\"TRUE\",\"italic\":0}", "{\"bold\":true,\"italic\":false,\"text\":\"x\"}", 1);
    df_json("{text:'lenient';extra:[\"e\",{\"text\":\"f\"}]}", "{\"extra\":[{\"text\":\"e\"},{\"text\":\"f\"}],\"text\":\"lenient\"}", 1);
    df_json("{\"translate\":\"k\",\"with\":[\"a\",{\"text\":\"b\",\"bold\":true},1,{\"text\":\"c\"}]}",
            "{\"translate\":\"k\",\"with\":[\"a\",{\"bold\":true,\"text\":\"b\"},\"1\",\"c\"]}", 1);
    df_json("{\"score\":{\"name\":\"n\",\"objective\":\"o\"}}", "{\"score\":{\"name\":\"n\",\"objective\":\"o\",\"value\":\"\"}}", 1);
    df_json("{\"score\":{\"name\":\"n\"}}", "{\"text\":\"{\\\"score\\\":{\\\"name\\\":\\\"n\\\"}}\"}", 1);
    df_json("{\"selector\":\"@p\",\"insertion\":\"i\"}", "{\"insertion\":\"i\",\"selector\":\"@p\"}", 1);
    df_json("{\"keybind\":\"key.jump\"}", "{\"keybind\":\"key.jump\"}", 1);
    df_json("{\"text\":\"x\",\"clickEvent\":{\"action\":\"open_file\",\"value\":\"v\"}}", "{\"text\":\"x\"}", 1);
    df_json("{\"text\":\"x\",\"clickEvent\":{\"action\":\"run_command\",\"value\":\"/say\"}}",
            "{\"clickEvent\":{\"action\":\"run_command\",\"value\":\"/say\"},\"text\":\"x\"}", 1);
    df_json("{\"text\":\"x\",\"hoverEvent\":{\"action\":\"show_text\",\"value\":\"h\"}}",
            "{\"hoverEvent\":{\"action\":\"show_text\",\"value\":{\"text\":\"h\"}},\"text\":\"x\"}", 1);
    df_json("{\"text\":1.50}", "{\"text\":\"1.50\"}", 1);
    df_json("{\"text\":\"x\",\"text\":\"y\"}", "{\"text\":\"y\"}", 1);            /* duplicate name: last value */
    df_json("{\"text\":\"x\"}{}", "{\"text\":\"x\"}", 1);
    df_json("{\"text\":\"x\",\"extra\":[]}", "{\"text\":\"{\\\"text\\\":\\\"x\\\",\\\"extra\\\":[]}\"}", 1);
    df_json("{\"bogus\":1}", "{\"text\":\"{\\\"bogus\\\":1}\"}", 1);
    df_json("{\"text\":\"a\" /* c */ }", "{\"text\":\"a\"}", 1);
    df_json("{\"text\":{}}", "", 0);                              /* getAsString on an object: uncaught in vanilla */
    df_json("{\"text\":[\"a\",\"b\"]}", "", 0);                   /* IllegalStateException at the top level */
    df_json("{\"text\":\"a\",\"clickEvent\":\"x\"}", "", 0);      /* getAsJsonObject: ClassCastException */

    /* ENTITY */
    df_expect("EntityId", DF_ENTITY, -1, "{id:\"Zombie\"}", "{id:\"minecraft:zombie\"}", 1);
    df_expect("ZombieSplit", DF_ENTITY, 701, "{id:\"Zombie\",ZombieType:1}", "{id:\"minecraft:zombie_villager\",Profession:0}", 1);
    df_expect("ZombieSplit husk", DF_ENTITY, 701, "{id:\"Zombie\",ZombieType:6}", "{id:\"minecraft:husk\"}", 1);
    df_expect("fix version not above the data's", DF_ENTITY, 702, "{id:\"Zombie\",ZombieType:6}", "{id:\"minecraft:zombie\",ZombieType:6}", 1);
    df_expect("ZombieProfToType", DF_ENTITY, -1, "{id:\"Zombie\",IsVillager:1b,VillagerProfession:2}",
              "{id:\"minecraft:zombie_villager\",Profession:1,VillagerProfession:2}", 1);
    df_expect("ZombieProfToType farmer", DF_ENTITY, -1, "{id:\"Zombie\",IsVillager:1b,VillagerProfession:0}",
              "{id:\"minecraft:zombie\",VillagerProfession:0}", 1);   /* ZombieType 0 is a plain zombie (vanilla) */
    {
        JRandom jr;
        jr_seed(&jr, 12345);
        int prof = jr_next_int_n(&jr, 6);
        char want[160];
        if (prof >= 1) snprintf(want, sizeof want, "{id:\"minecraft:zombie_villager\",Profession:%d,VillagerProfession:9}", prof - 1);
        else snprintf(want, sizeof want, "{id:\"minecraft:zombie\",VillagerProfession:9}");
        datafix_seed_random(12345);
        df_expect("ZombieProfToType random", DF_ENTITY, -1, "{id:\"Zombie\",IsVillager:1b,VillagerProfession:9}", want, 1);
    }
    df_expect("HorseSplit donkey", DF_ENTITY, -1, "{id:\"EntityHorse\",Type:1}", "{id:\"minecraft:donkey\"}", 1);
    df_expect("HorseSplit skeleton", DF_ENTITY, -1, "{id:\"EntityHorse\",Type:4}", "{id:\"minecraft:skeleton_horse\"}", 1);
    df_expect("HorseSaddle", DF_ENTITY, -1, "{id:\"EntityHorse\",Type:0,Saddle:1b}",
              "{id:\"minecraft:horse\",SaddleItem:{id:\"minecraft:saddle\",Count:1b,Damage:0s}}", 1);
    df_expect("SkeletonSplit wither", DF_ENTITY, -1, "{id:\"Skeleton\",SkeletonType:1}", "{id:\"minecraft:wither_skeleton\"}", 1);
    df_expect("SkeletonSplit stray", DF_ENTITY, -1, "{id:\"Skeleton\",SkeletonType:2}", "{id:\"minecraft:stray\"}", 1);
    df_expect("ElderGuardianSplit", DF_ENTITY, -1, "{id:\"Guardian\",Elder:1b}", "{id:\"minecraft:elder_guardian\"}", 1);
    df_expect("EntityHealth HealF", DF_ENTITY, -1, "{id:\"Cow\",HealF:7.5f,Health:7s}", "{id:\"minecraft:cow\",Health:7.5f}", 1);
    df_expect("EntityHealth short", DF_ENTITY, -1, "{id:\"Pig\",Health:10s}", "{id:\"minecraft:pig\",Health:10.0f}", 1);
    df_expect("EntityHealth other", DF_ENTITY, -1, "{id:\"Item\",Health:5s}", "{id:\"minecraft:item\",Health:5s}", 1);
    df_expect("MinecartEntityTypes", DF_ENTITY, -1, "{id:\"Minecart\",Type:1}", "{id:\"minecraft:chest_minecart\"}", 1);
    df_expect("ArmorStandSilent", DF_ENTITY, -1, "{id:\"ArmorStand\",Silent:1b}", "{id:\"minecraft:armor_stand\"}", 1);
    df_expect("ArmorStandSilent marker", DF_ENTITY, -1, "{id:\"ArmorStand\",Silent:1b,Marker:1b}",
              "{id:\"minecraft:armor_stand\",Silent:1b,Marker:1b}", 1);
    df_expect("PaintingDirection", DF_ENTITY, -1, "{id:\"Painting\",Direction:1b,TileX:10,TileY:64,TileZ:5}",
              "{id:\"minecraft:painting\",TileX:9,TileY:64,TileZ:5,Facing:1b}", 1);
    df_expect("PaintingDirection frame", DF_ENTITY, -1, "{id:\"ItemFrame\",Direction:0b,TileX:1s,TileZ:1,ItemRotation:3b}",
              "{id:\"minecraft:item_frame\",TileX:1,TileY:0,TileZ:2,ItemRotation:6b,Facing:0b}", 1);
    df_expect("PaintingDirection Dir", DF_ENTITY, -1, "{id:\"ItemFrame\",Dir:-2b}", "{id:\"minecraft:item_frame\",Facing:2b}", 1);
    df_expect("StringToUUID", DF_ENTITY, -1, "{id:\"Pig\",UUID:\"00000000-0000-0001-0000-000000000002\"}",
              "{id:\"minecraft:pig\",UUID:\"00000000-0000-0001-0000-000000000002\",UUIDMost:1L,UUIDLeast:2L}", 1);
    df_expect("StringToUUID malformed", DF_ENTITY, -1, "{id:\"Pig\",UUID:\"zz\"}", "{}", 0);
    df_expect("EntityArmorAndHeld", DF_ENTITY, -1,
              "{id:\"Zombie\",Equipment:[{id:1s,Count:1b},{},{},{},{id:\"minecraft:iron_helmet\"}],DropChances:[0.5f,0.0f,0.0f,0.0f,0.25f]}",
              "{id:\"minecraft:zombie\",HandItems:[{id:\"minecraft:stone\",Count:1b},{}],ArmorItems:[{},{},{},{id:\"minecraft:iron_helmet\"}],"
              "HandDropChances:[0.5f,0.0f],ArmorDropChances:[0.0f,0.0f,0.0f,0.25f]}", 1);
    df_expect("RedundantChanceTags", DF_ENTITY, -1, "{id:\"Zombie\",HandDropChances:[0.0f,0.0f],ArmorDropChances:[0.0f,0.0f,0.0f,0.0f]}",
              "{id:\"minecraft:zombie\"}", 1);
    df_expect("RidingToPassengers", DF_ENTITY, -1, "{id:\"Zombie\",Riding:{id:\"Pig\",Riding:{id:\"Boat\"}}}",
              "{id:\"minecraft:boat\",Passengers:[{id:\"minecraft:pig\",Passengers:[{id:\"minecraft:zombie\"}]}]}", 1);
    /* the vehicle only gets the fixes after RidingToPassengers (135): MinecartEntityTypes (106) never reaches it */
    df_expect("RidingToPassengers vehicle", DF_ENTITY, -1, "{id:\"Zombie\",Riding:{id:\"Minecart\",Type:1}}",
              "{id:\"Minecart\",Type:1,Passengers:[{id:\"minecraft:zombie\"}]}", 1);
    df_expect("ShulkerBoxEntityColor", DF_ENTITY, 807, "{id:\"minecraft:shulker\"}", "{id:\"minecraft:shulker\",Color:10b}", 1);
    df_expect("minecart spawner", DF_ENTITY, -1, "{id:\"MinecartSpawner\",SpawnData:{id:\"Pig\"}}",
              "{id:\"minecraft:spawner_minecart\",SpawnData:{id:\"minecraft:pig\"}}", 1);
    df_expect("villager offers", DF_ENTITY, -1, "{id:\"Villager\",Offers:{Recipes:[{buy:{id:388s,Count:1b},sell:{id:1s,Count:1b}}]}}",
              "{id:\"minecraft:villager\",Offers:{Recipes:[{buy:{id:\"minecraft:emerald\",Count:1b},sell:{id:\"minecraft:stone\",Count:1b}}]}}", 1);
    df_expect("mob items", DF_ENTITY, -1, "{id:\"Skeleton\",HandItems:[{id:261s,Count:1b},{}]}",
              "{id:\"minecraft:skeleton\",HandItems:[{id:\"minecraft:bow\",Count:1b},{}]}", 1);
    df_expect("dropped item", DF_ENTITY, -1, "{id:\"Item\",Item:{id:4s,Count:3b}}", "{id:\"minecraft:item\",Item:{id:\"minecraft:cobblestone\",Count:3b}}", 1);
    df_expect("chest horse items", DF_ENTITY, -1, "{id:\"EntityHorse\",Type:2,Items:[{id:3s,Slot:2b}]}",
              "{id:\"minecraft:mule\",Items:[{id:\"minecraft:dirt\",Slot:2b}]}", 1);

    /* BLOCK_ENTITY */
    df_expect("TileEntityId", DF_BLOCK_ENTITY, -1, "{id:\"Trap\"}", "{id:\"minecraft:dispenser\"}", 1);
    df_expect("SignStrictJSON", DF_BLOCK_ENTITY, -1, "{id:\"Sign\",Text1:\"Hi\",Text2:\"\",Text3:\"\\\"q\\\"\"}",
              "{id:\"minecraft:sign\",Text1:\"{\\\"text\\\":\\\"Hi\\\"}\",Text2:\"{\\\"text\\\":\\\"\\\"}\",Text3:\"{\\\"text\\\":\\\"q\\\"}\","
              "Text4:\"{\\\"text\\\":\\\"\\\"}\"}", 1);
    df_expect("SpawnerEntityTypes", DF_BLOCK_ENTITY, -1,
              "{id:\"MobSpawner\",EntityId:\"Skeleton\",x:1,y:2,z:3,SpawnPotentials:[{Type:\"Zombie\",Weight:1,Properties:{IsBaby:1b}},{Weight:2}]}",
              "{id:\"minecraft:mob_spawner\",x:1,y:2,z:3,SpawnData:{id:\"minecraft:skeleton\"},"
              "SpawnPotentials:[{Weight:1,Entity:{IsBaby:1b,id:\"minecraft:zombie\"}},{Weight:2,Entity:{}}]}", 1);
    df_expect("SpawnerEntityTypes empty id", DF_BLOCK_ENTITY, -1, "{id:\"MobSpawner\",EntityId:\"\"}",
              "{id:\"minecraft:mob_spawner\",SpawnData:{id:\"minecraft:pig\"}}", 1);
    df_expect("chest items", DF_BLOCK_ENTITY, -1, "{id:\"Chest\",Items:[{id:1s,Count:1b,Slot:0b}]}",
              "{id:\"minecraft:chest\",Items:[{id:\"minecraft:stone\",Count:1b,Slot:0b}]}", 1);
    df_expect("jukebox record", DF_BLOCK_ENTITY, -1, "{id:\"RecordPlayer\",RecordItem:{id:2256s}}",
              "{id:\"minecraft:jukebox\",RecordItem:{id:\"minecraft:record_13\"}}", 1);
    df_expect("ShulkerBoxTileColor (never matches)", DF_BLOCK_ENTITY, 812, "{id:\"minecraft:shulker_box\",Color:3b}",
              "{id:\"minecraft:shulker_box\",Color:3b}", 1);

    /* ITEM_INSTANCE */
    df_expect("ItemIntIDToString", DF_ITEM_INSTANCE, -1, "{id:1s,Count:1b,Damage:0s}", "{id:\"minecraft:stone\",Count:1b,Damage:0s}", 1);
    df_expect("ItemIntIDToString unknown", DF_ITEM_INSTANCE, -1, "{id:999s}", "{id:999s}", 1);
    df_expect("PotionItems", DF_ITEM_INSTANCE, -1, "{id:373s,Damage:16385s}",
              "{id:\"minecraft:splash_potion\",Damage:0s,tag:{Potion:\"minecraft:regeneration\"}}", 1);
    df_expect("PotionItems unknown", DF_ITEM_INSTANCE, -1, "{id:\"minecraft:potion\",Damage:7s}",
              "{id:\"minecraft:potion\",Damage:0s,tag:{Potion:\"minecraft:water\"}}", 1);
    df_expect("SpawnEggNames", DF_ITEM_INSTANCE, -1, "{id:383s,Damage:50s,Count:1b}",
              "{id:\"minecraft:spawn_egg\",Count:1b,Damage:0s,tag:{EntityTag:{id:\"minecraft:creeper\"}}}", 1);
    df_expect("EntityTag walker", DF_ITEM_INSTANCE, -1, "{id:\"minecraft:spawn_egg\",tag:{EntityTag:{id:\"EntityHorse\",Type:3}}}",
              "{id:\"minecraft:spawn_egg\",tag:{EntityTag:{id:\"minecraft:zombie_horse\"}}}", 1);
    df_expect("EntityTag armor stand", DF_ITEM_INSTANCE, -1, "{id:\"minecraft:armor_stand\",tag:{EntityTag:{Silent:1b}}}",
              "{id:\"minecraft:armor_stand\",tag:{EntityTag:{}}}", 1);
    df_expect("EntityTag riding", DF_ITEM_INSTANCE, -1, "{id:\"minecraft:spawn_egg\",tag:{EntityTag:{id:\"Zombie\",Riding:{id:\"Pig\"}}}}",
              "{id:\"minecraft:spawn_egg\",tag:{EntityTag:{id:\"minecraft:zombie\"}}}", 1);
    df_expect("BlockEntityTag walker", DF_ITEM_INSTANCE, -1, "{id:\"minecraft:chest\",tag:{BlockEntityTag:{Items:[{id:1s,Count:1b,Slot:0b}]}}}",
              "{id:\"minecraft:chest\",tag:{BlockEntityTag:{Items:[{id:\"minecraft:stone\",Count:1b,Slot:0b}]}}}", 1);
    df_expect("BookPagesStrictJSON", DF_ITEM_INSTANCE, 164, "{id:\"minecraft:written_book\",tag:{pages:[\"page one\",\"{\\\"text\\\":\\\"p2\\\"}\"]}}",
              "{id:\"minecraft:written_book\",tag:{pages:[\"{\\\"text\\\":\\\"page one\\\"}\",\"{\\\"text\\\":\\\"p2\\\"}\"]}}", 1);
    df_expect("CookedFishIDTypo", DF_ITEM_INSTANCE, 400, "{id:\"Cooked_Fished\"}", "{id:\"minecraft:cooked_fish\"}", 1);
    df_expect("BannerItemColor", DF_ITEM_INSTANCE, 700, "{id:\"minecraft:banner\",Count:1b,Damage:0s,tag:{BlockEntityTag:{Base:4}}}",
              "{id:\"minecraft:banner\",Count:1b,Damage:4s}", 1);
    df_expect("BannerItemColor +NBT", DF_ITEM_INSTANCE, 700, "{id:\"minecraft:banner\",tag:{display:{Lore:[\"(+NBT)\"]},BlockEntityTag:{Base:4}}}",
              "{id:\"minecraft:banner\",Damage:4s,tag:{display:{Lore:[\"(+NBT)\"]},BlockEntityTag:{Base:4}}}", 1);
    df_expect("PotionWater", DF_ITEM_INSTANCE, 805, "{id:\"minecraft:tipped_arrow\"}", "{id:\"minecraft:tipped_arrow\",tag:{Potion:\"minecraft:water\"}}", 1);
    df_expect("ShulkerBoxItemColor", DF_ITEM_INSTANCE, 812, "{id:\"minecraft:shulker_box\",tag:{BlockEntityTag:{Color:3,Items:[]}}}",
              "{id:\"minecraft:light_blue_shulker_box\"}", 1);
    df_expect("ShulkerBoxItemColor negative", DF_ITEM_INSTANCE, 812, "{id:\"minecraft:shulker_box\",tag:{BlockEntityTag:{Color:-1}}}", "{}", 0);
    df_expect("TotemItemRename", DF_ITEM_INSTANCE, 819, "{id:\"minecraft:totem\"}", "{id:\"minecraft:totem_of_undying\"}", 1);
    df_expect("BedItemColor", DF_ITEM_INSTANCE, 1124, "{id:\"minecraft:bed\",Damage:0s}", "{id:\"minecraft:bed\",Damage:14s}", 1);
    df_expect("BedItemColor current", DF_ITEM_INSTANCE, 1125, "{id:\"minecraft:bed\",Damage:0s}", "{id:\"minecraft:bed\",Damage:0s}", 1);

    /* PLAYER / LEVEL (through datafix_process: DataVersion gate) */
    {
        Nbt *d = nbt_parse_snbt("{Player:{Inventory:[{id:1s,Count:1b,Slot:0b}],EnderItems:[{id:2s,Count:1b,Slot:0b}],"
                                "RootVehicle:{Entity:{id:\"Boat\"}},ShoulderEntityLeft:{id:\"Chicken\"}}}");
        Nbt *e = nbt_parse_snbt("{Player:{Inventory:[{id:\"minecraft:stone\",Count:1b,Slot:0b}],EnderItems:[{id:\"minecraft:grass\",Count:1b,Slot:0b}],"
                                "RootVehicle:{Entity:{id:\"minecraft:boat\"}},ShoulderEntityLeft:{id:\"minecraft:chicken\"}}}");
        CHECK(datafix_process(DF_LEVEL, d) && nbt_bits_equal(d, e), "datafix LEVEL Player");
        if (!nbt_bits_equal(d, e)) { snbt_print("got   ", d); snbt_print("expect", e); }
        nbt_free(d); nbt_free(e);
        d = nbt_parse_snbt("{DataVersion:1343,Player:{Inventory:[{id:1s,Count:1b,Slot:0b}]}}");
        e = nbt_parse_snbt("{DataVersion:1343,Player:{Inventory:[{id:1s,Count:1b,Slot:0b}]}}");
        CHECK(datafix_process(DF_LEVEL, d) && nbt_bits_equal(d, e), "datafix LEVEL at 1343 untouched");
        nbt_free(d); nbt_free(e);
    }
    /* CHUNK: walker over Level.Entities / TileEntities, AddBedTileEntity */
    {
        Nbt *root = nbt_parse_snbt("{DataVersion:1100,Level:{xPos:1,zPos:2,Entities:[{id:\"Zombie\",Riding:{id:\"Pig\"}}],"
                                   "TileEntities:[{id:\"Chest\",x:16,y:64,z:32,Items:[{id:1s,Count:1b,Slot:0b}]}],Sections:[{Y:1b}]}}");
        Nbt *sec = nbt_get(nbt_get(root, "Level"), "Sections")->children[0];
        Nbt *blocks = nbt_new(TAG_BYTE_ARRAY, "Blocks");
        blocks->count = 4096;
        blocks->bytes = calloc(4096, 1);
        blocks->bytes[0x123] = 26;                                             /* y 1, z 2, x 3 */
        nbt_add(sec, blocks);
        CHECK(datafix_process(DF_CHUNK, root), "datafix CHUNK ok");
        Nbt *lvl = nbt_get(root, "Level");
        /* at 1100 only AddBedTileEntity (1125) and BedItemColor apply: the rider, the chest id and its item stay */
        Nbt *e = nbt_parse_snbt("{Level:{Entities:[{id:\"Zombie\",Riding:{id:\"Pig\"}}],"
                                "TileEntities:[{id:\"Chest\",x:16,y:64,z:32,Items:[{id:1s,Count:1b,Slot:0b}]},"
                                "{id:\"bed\",x:19,y:17,z:34}]}}");
        const Nbt *el = nbt_get(e, "Level");
        CHECK(nbt_bits_equal(nbt_get(lvl, "Entities"), nbt_get(el, "Entities")) && nbt_bits_equal(nbt_get(lvl, "TileEntities"), nbt_get(el, "TileEntities")),
              "datafix CHUNK at 1100");
        if (!nbt_bits_equal(nbt_get(lvl, "TileEntities"), nbt_get(el, "TileEntities"))) { snbt_print("got   ", lvl); snbt_print("expect", el); }
        nbt_free(e);
        nbt_free(root);
        /* version -1: every fix */
        root = nbt_parse_snbt("{Level:{xPos:-1,zPos:0,Entities:[{id:\"Zombie\",Riding:{id:\"Pig\"}}],"
                              "TileEntities:[{id:\"Chest\",x:-16,y:64,z:0,Items:[{id:1s,Count:1b,Slot:0b}]}],Sections:[{Y:1b}]}}");
        sec = nbt_get(nbt_get(root, "Level"), "Sections")->children[0];
        blocks = nbt_new(TAG_BYTE_ARRAY, "Blocks");
        blocks->count = 4096;
        blocks->bytes = calloc(4096, 1);
        blocks->bytes[0x123] = 26;
        nbt_add(sec, blocks);
        CHECK(datafix_process(DF_CHUNK, root), "datafix CHUNK ok");
        lvl = nbt_get(root, "Level");
        e = nbt_parse_snbt("{Level:{Entities:[{id:\"minecraft:pig\",Passengers:[{id:\"minecraft:zombie\"}]}],"
                           "TileEntities:[{id:\"minecraft:chest\",x:-16,y:64,z:0,Items:[{id:\"minecraft:stone\",Count:1b,Slot:0b}]},"
                           "{id:\"bed\",x:-13,y:17,z:2}]}}");
        el = nbt_get(e, "Level");
        CHECK(nbt_bits_equal(nbt_get(lvl, "Entities"), nbt_get(el, "Entities")), "datafix CHUNK entities");
        CHECK(nbt_bits_equal(nbt_get(lvl, "TileEntities"), nbt_get(el, "TileEntities")), "datafix CHUNK tile entities + bed");
        if (!nbt_bits_equal(nbt_get(lvl, "TileEntities"), nbt_get(el, "TileEntities"))) { snbt_print("got   ", lvl); snbt_print("expect", el); }
        nbt_free(e);
        nbt_free(root);
    }
    /* STRUCTURE (TemplateManager: DataVersion 500 for the jar's templates) */
    df_expect("STRUCTURE", DF_STRUCTURE, 500, "{entities:[{nbt:{id:\"Villager\"}}],blocks:[{state:0,nbt:{id:\"MobSpawner\",SpawnData:{id:\"Spider\"}}},{state:1}]}",
              "{entities:[{nbt:{id:\"minecraft:villager\"}}],blocks:[{state:0,nbt:{id:\"minecraft:mob_spawner\",SpawnData:{id:\"minecraft:spider\"}}},{state:1}]}", 1);
    printf("data fixer unit checks: %s\n", fails == f0 ? "all passed" : "FAILURES above");
}

/* The world's block numbering (world.c, FML's id map in level.dat): a world whose map names a block this game does
 * not have loads it as air and keeps its id reserved in the map it saves; vanilla's ids never move; a world with no
 * map is written one. Only vanilla blocks are registered here, so the moved-id case is covered by the end-to-end run
 * described in docs/manual/ch/19-forge.tex (mods added and removed between sessions). */
static Nbt *id_entry(const char *k, int v) {
    Nbt *e = nbt_new(TAG_COMPOUND, NULL);
    nbt_set_string(e, "K", k);
    nbt_set_int(e, TAG_INT, "V", v);
    return e;
}

static int saved_id_of(const char *level_dat, const char *name) {
    Nbt *root = nbt_load_gzip(level_dat);
    const Nbt *fml = root ? nbt_get(root, "FML") : NULL;
    const Nbt *regs = fml ? nbt_get(fml, "Registries") : NULL;
    const Nbt *b = regs ? nbt_get(regs, "minecraft:blocks") : NULL;
    const Nbt *ids = b ? nbt_get(b, "ids") : NULL;
    int v = -1;
    for (int i = 0; ids && i < ids->count; i++)
        if (!strcmp(nbt_string(ids->children[i], "K", ""), name)) v = (int)nbt_int(ids->children[i], "V", -1);
    nbt_free(root);
    return v;
}

static void test_block_ids(void) {
    const char *D = "build/tmp/block_ids";
    delete_tree_simple(D);
    dir_create_all("build/tmp/block_ids/w");
    Nbt *root = nbt_new(TAG_COMPOUND, "");
    Nbt *data = nbt_add(root, nbt_new(TAG_COMPOUND, "Data"));
    nbt_set_string(data, "LevelName", "ids");
    nbt_set_string(data, "generatorName", "flat");
    nbt_set_int(data, TAG_INT, "DataVersion", 1343);
    Nbt *fml = nbt_add(root, nbt_new(TAG_COMPOUND, "FML"));
    Nbt *regs = nbt_add(fml, nbt_new(TAG_COMPOUND, "Registries"));
    Nbt *blocks = nbt_add(regs, nbt_new(TAG_COMPOUND, "minecraft:blocks"));
    Nbt *ids = nbt_add(blocks, nbt_new(TAG_LIST, "ids"));
    ids->list_type = TAG_COMPOUND;
    nbt_add(ids, id_entry("minecraft:stone", 1));
    nbt_add(ids, id_entry("minecraft:dirt", 7));            /* a map that moved a vanilla block: ignored */
    nbt_add(ids, id_entry("nosuchmod:thing", 300));
    CHECK(nbt_save_gzip("build/tmp/block_ids/w/level.dat", root), "writing level.dat");
    nbt_free(root);

    World *w = world_open("build/tmp/block_ids/w", 0);
    CHECK(w != NULL, "world_open");
    if (!w) return;
    CHECK(world_block_id_to_world(w, 1) == 1 && world_block_id_to_world(w, 3) == 3 && world_block_id_to_world(w, 7) == 7,
          "vanilla ids keep their numbers: %d %d %d", world_block_id_to_world(w, 1), world_block_id_to_world(w, 3),
          world_block_id_to_world(w, 7));

    /* a section with the missing block (300: Blocks 44, Add 1, Data 5), stone and dirt */
    Nbt *chunk = nbt_new(TAG_COMPOUND, "");
    Nbt *lvl = nbt_add(chunk, nbt_new(TAG_COMPOUND, "Level"));
    Nbt *secs = nbt_add(lvl, nbt_new(TAG_LIST, "Sections"));
    secs->list_type = TAG_COMPOUND;
    Nbt *s = nbt_add(secs, nbt_new(TAG_COMPOUND, NULL));
    nbt_set_int(s, TAG_BYTE, "Y", 0);
    const char *names[3] = {"Blocks", "Add", "Data"};
    int sizes[3] = {4096, 2048, 2048};
    Nbt *arr[3];
    for (int i = 0; i < 3; i++) {
        arr[i] = nbt_add(s, nbt_new(TAG_BYTE_ARRAY, names[i]));
        arr[i]->bytes = xcalloc((size_t)sizes[i], 1);
        arr[i]->count = sizes[i];
    }
    arr[0]->bytes[0] = 300 & 0xFF; arr[1]->bytes[0] = 1; arr[2]->bytes[0] = 5;
    arr[0]->bytes[1] = 1;
    arr[0]->bytes[2] = 3;
    world_block_ids_to_engine(w, chunk);
    const Nbt *b = nbt_get(s, "Blocks"), *add = nbt_get(s, "Add"), *dat = nbt_get(s, "Data");
    CHECK(b && b->bytes[0] == 0 && (!add || (add->bytes[0] & 15) == 0) && dat && (dat->bytes[0] & 15) == 0,
          "the missing block loads as plain air");
    CHECK(b && b->bytes[1] == 1 && b->bytes[2] == 3, "stone and dirt are untouched");
    CHECK(!add, "an Add array left all zero is dropped");
    nbt_free(chunk);

    world_close(w);
    region_flush();
    CHECK(saved_id_of("build/tmp/block_ids/w/level.dat", "nosuchmod:thing") == 300, "the missing block's id stays reserved");
    CHECK(saved_id_of("build/tmp/block_ids/w/level.dat", "minecraft:stone") == 1 &&
          saved_id_of("build/tmp/block_ids/w/level.dat", "minecraft:dirt") == 3, "vanilla written at its own ids");

    /* a world with no map (vanilla's, or one saved before the map) gets one, at the engine's ids */
    dir_create_all("build/tmp/block_ids/v");
    root = nbt_new(TAG_COMPOUND, "");
    data = nbt_add(root, nbt_new(TAG_COMPOUND, "Data"));
    nbt_set_string(data, "LevelName", "plain");
    nbt_set_string(data, "generatorName", "flat");
    nbt_set_int(data, TAG_INT, "DataVersion", 1343);
    CHECK(nbt_save_gzip("build/tmp/block_ids/v/level.dat", root), "writing level.dat");
    nbt_free(root);
    w = world_open("build/tmp/block_ids/v", 0);
    CHECK(w != NULL, "world_open (no map)");
    if (w) {
        world_close(w);
        region_flush();
        CHECK(saved_id_of("build/tmp/block_ids/v/level.dat", "minecraft:grass") == 2, "a world with no map is written one");
    }
    delete_tree_simple(D);
}

/* [fgmisc] FML's missing mappings (world.c world_missing_read / world_missing_apply, GameData.injectSnapshot): a
 * registry nobody has now is listed; a missing block that FML marked a dummy when the world was saved is not asked
 * about again, one that is not is; a missing item is listed; a remap onto a block the world already numbers is
 * refused, as Forge's registry refuses it (the old id stays missing, saved as a dummy, with the alias kept), the
 * registry let go is not saved again, and the items are saved by name as FML saves them. */
static const Nbt *saved_registry_list(const Nbt *root, const char *reg, const char *list) {
    const Nbt *fml = root ? nbt_get(root, "FML") : NULL;
    const Nbt *regs = fml ? nbt_get(fml, "Registries") : NULL;
    const Nbt *r = regs ? nbt_get(regs, reg) : NULL;
    return r ? nbt_get(r, list) : NULL;
}

static void test_missing_mappings(void) {
    const char *D = "build/tmp/missing_ids";
    delete_tree_simple(D);
    dir_create_all("build/tmp/missing_ids/w");
    Nbt *root = nbt_new(TAG_COMPOUND, "");
    Nbt *data = nbt_add(root, nbt_new(TAG_COMPOUND, "Data"));
    nbt_set_string(data, "LevelName", "missing");
    nbt_set_string(data, "generatorName", "flat");
    nbt_set_int(data, TAG_INT, "DataVersion", 1343);
    Nbt *fml = nbt_add(root, nbt_new(TAG_COMPOUND, "FML"));
    Nbt *regs = nbt_add(fml, nbt_new(TAG_COMPOUND, "Registries"));
    Nbt *blocks = nbt_add(regs, nbt_new(TAG_COMPOUND, "minecraft:blocks"));
    Nbt *ids = nbt_add(blocks, nbt_new(TAG_LIST, "ids"));
    ids->list_type = TAG_COMPOUND;
    nbt_add(ids, id_entry("minecraft:stone", 1));
    nbt_add(ids, id_entry("nosuchmod:thing", 300));
    nbt_add(ids, id_entry("nosuchmod:ghost", 301));
    Nbt *dm = nbt_add(blocks, nbt_new(TAG_LIST, "dummied"));
    dm->list_type = TAG_STRING;
    Nbt *g = nbt_new(TAG_STRING, NULL);
    g->str = xstrdup("nosuchmod:ghost");
    nbt_add(dm, g);
    Nbt *items = nbt_add(regs, nbt_new(TAG_COMPOUND, "minecraft:items"));
    Nbt *iids = nbt_add(items, nbt_new(TAG_LIST, "ids"));
    iids->list_type = TAG_COMPOUND;
    nbt_add(iids, id_entry("nosuchmod:gadget", 5000));
    nbt_add(regs, nbt_new(TAG_COMPOUND, "nosuchmod:things"));
    CHECK(nbt_save_gzip("build/tmp/missing_ids/w/level.dat", root), "writing level.dat");
    nbt_free(root);

    WorldMissing m;
    world_missing_read("build/tmp/missing_ids/w", &m);
    CHECK(m.unknown_count == 1 && !strcmp(m.unknown[0], "nosuchmod:things"), "the unknown registry is listed (%d)", m.unknown_count);
    int thing = -1, ghost = -1, gadget = -1;
    for (int i = 0; i < m.count; i++) {
        if (!strcmp(m.e[i].name, "nosuchmod:thing")) thing = i;
        if (!strcmp(m.e[i].name, "nosuchmod:ghost")) ghost = i;
        if (!strcmp(m.e[i].name, "nosuchmod:gadget")) gadget = i;
    }
    CHECK(thing >= 0 && m.e[thing].id == 300 && !strcmp(m.e[thing].registry, "minecraft:blocks"), "a missing block is listed with its id");
    CHECK(ghost < 0, "a block FML marked a dummy is not asked about again");
    CHECK(gadget >= 0 && !strcmp(m.e[gadget].registry, "minecraft:items"), "a missing item is listed");
    CHECK(world_missing_defaulted(&m) == 2, "nobody answered: both asked about (%d)", world_missing_defaulted(&m));
    if (thing >= 0) {
        m.e[thing].action = MISSING_REMAP;
        snprintf(m.e[thing].target, sizeof m.e[thing].target, "minecraft:dirt");
    }
    if (gadget >= 0) m.e[gadget].action = MISSING_IGNORE;
    CHECK(world_missing_defaulted(&m) == 0, "answered: nothing to ask");
    world_missing_apply("build/tmp/missing_ids/w", &m);
    world_missing_free(&m);

    World *w = world_open("build/tmp/missing_ids/w", 0);
    CHECK(w != NULL, "world_open");
    if (!w) return;
    CHECK(world_block_id_to_world(w, 3) == 3, "dirt keeps its own id: the remap onto it is refused, as Forge refuses it");
    world_close(w);
    region_flush();
    root = nbt_load_gzip("build/tmp/missing_ids/w/level.dat");
    CHECK(saved_id_of("build/tmp/missing_ids/w/level.dat", "nosuchmod:thing") == 300, "the missing block's id stays reserved");
    const Nbt *al = saved_registry_list(root, "minecraft:blocks", "aliases");
    int alias = 0;
    for (int i = 0; al && i < al->count; i++)
        if (!strcmp(nbt_string(al->children[i], "K", ""), "nosuchmod:thing") && !strcmp(nbt_string(al->children[i], "V", ""), "minecraft:dirt")) alias = 1;
    CHECK(alias, "the remap's alias is saved");
    const Nbt *d = saved_registry_list(root, "minecraft:blocks", "dummied");
    int dummies = 0;
    for (int i = 0; d && i < d->count; i++)
        if (d->children[i]->str && (!strcmp(d->children[i]->str, "nosuchmod:thing") || !strcmp(d->children[i]->str, "nosuchmod:ghost"))) dummies++;
    CHECK(dummies == 2, "the missing blocks are saved as dummies (%d)", dummies);
    const Nbt *fr = nbt_get(root, "FML"), *rr = fr ? nbt_get(fr, "Registries") : NULL;
    CHECK(rr && !nbt_get(rr, "nosuchmod:things"), "the registry let go is not saved again");
    const Nbt *il = saved_registry_list(root, "minecraft:items", "ids");
    int item_stone = -1, item_gadget = -1;
    for (int i = 0; il && i < il->count; i++) {
        if (!strcmp(nbt_string(il->children[i], "K", ""), "minecraft:stone")) item_stone = (int)nbt_int(il->children[i], "V", -1);
        if (!strcmp(nbt_string(il->children[i], "K", ""), "nosuchmod:gadget")) item_gadget = 1;
    }
    CHECK(item_gadget < 0, "a missing item is not saved again, as FML drops it");
    (void)item_stone;   /* the items are item_init's, which this program does not run */
    nbt_free(root);
    world_missing_apply(NULL, NULL);
    delete_tree_simple(D);
}

/* ---- the save queue (region.c: AnvilChunkLoader.chunksToSave, ThreadedFileIOBase) under load: thousands of
 * chunks in several region folders, each saved again (some many times) while the writer and the compressors work
 * through the queue, read back while queued and after it drained. A read must always see the newest save of a
 * chunk (the queued copy, or the file once written), the index the queue keeps must agree with it at every step,
 * and the files must end with exactly the last save of every chunk. */
#define SQ_DIRS 4
#define SQ_SPAN 40                      /* chunks -SQ_SPAN/2 .. SQ_SPAN/2-1 on each axis: 4 x 4 regions' corners */
static int sq_jobs_run[64], sq_jobs_n;
static void sq_job(void *arg) { if (sq_jobs_n < 64) sq_jobs_run[sq_jobs_n++] = (int)(intptr_t)arg; }
static void sq_payload(uint8_t *b, int n, int d, int cx, int cz, int ver) {
    uint32_t h = (uint32_t)(d * 7919 + cx * 104729 + cz * 1299709 + ver * 15485863);
    for (int i = 0; i < n; i++) { h = h * 1103515245u + 12345u; b[i] = (uint8_t)(h >> 16); }
}
static Nbt *sq_chunk(int d, int cx, int cz, int ver) {
    Nbt *root = nbt_new(TAG_COMPOUND, "");
    Nbt *l = nbt_add(root, nbt_new(TAG_COMPOUND, "Level"));
    nbt_set_int(l, TAG_INT, "xPos", cx);
    nbt_set_int(l, TAG_INT, "zPos", cz);
    nbt_set_int(l, TAG_INT, "Ver", ver);
    int n = 64 + (int)(((unsigned)(cx * 31 + cz * 17 + ver * 5)) % 3000u);   /* 1-sector and multi-sector chunks */
    uint8_t buf[3100];
    sq_payload(buf, n, d, cx, cz, ver);
    nbt_add(l, mk_bytes("Payload", buf, n));
    return root;
}
/* the chunk read is save number ver of (d, cx, cz) */
static int sq_check(const Nbt *t, int d, int cx, int cz, int ver) {
    const Nbt *l = t ? nbt_get(t, "Level") : NULL;
    if (!l || nbt_int(l, "xPos", 1 << 30) != cx || nbt_int(l, "zPos", 1 << 30) != cz || nbt_int(l, "Ver", -1) != ver) return 0;
    const Nbt *p = nbt_get(l, "Payload");
    int n = 64 + (int)(((unsigned)(cx * 31 + cz * 17 + ver * 5)) % 3000u);
    uint8_t buf[3100];
    sq_payload(buf, n, d, cx, cz, ver);
    return p && p->type == TAG_BYTE_ARRAY && p->count == n && !memcmp(p->bytes, buf, (size_t)n);
}
static void test_save_queue_stress(void) {
    const char *base = "build/tmp/save_queue_stress";
    delete_tree_simple(base);
    char dirs[SQ_DIRS][256];
    static int ver[SQ_DIRS][SQ_SPAN][SQ_SPAN];
    memset(ver, 0, sizeof ver);
    for (int d = 0; d < SQ_DIRS; d++) {
        snprintf(dirs[d], sizeof dirs[d], "%s/w%d/region", base, d);
        dir_create_all(dirs[d]);
    }
    /* a folder whose name another one's starts with: the index must tell them apart */
    snprintf(dirs[SQ_DIRS - 1], sizeof dirs[0], "%s/w0/regionX", base);
    dir_create_all(dirs[SQ_DIRS - 1]);
    region_flush();
    conv_rng = 12345;
    int saves = 0, bad_queued = 0, bad_exists = 0, jobs = 0, max_pending = 0;
    double t0 = util_wall_millis();
    for (int round = 0; round < 6; round++) {
        /* round 0 saves every chunk; the later ones a random part of them, some twice in a row (a waiting entry
         * replaced) and some just after the writer took the older save (a second entry behind the one it writes) */
        int count = round == 0 ? SQ_DIRS * SQ_SPAN * SQ_SPAN : 2500;
        for (int k = 0; k < count; k++) {
            int d, x, z;
            if (round == 0) { d = k / (SQ_SPAN * SQ_SPAN); x = (k / SQ_SPAN) % SQ_SPAN; z = k % SQ_SPAN; }
            else { d = conv_next(SQ_DIRS); x = conv_next(SQ_SPAN); z = conv_next(SQ_SPAN); }
            int cx = x - SQ_SPAN / 2, cz = z - SQ_SPAN / 2;
            Nbt *c = sq_chunk(d, cx, cz, ++ver[d][x][z]);
            CHECK(region_write_chunk(dirs[d], cx, cz, c), "save queue: region_write_chunk");
            nbt_free(c);
            saves++;
            if (k % 7 == 0) {               /* read some back while they are queued (or just written) */
                int rd = conv_next(SQ_DIRS), rx = conv_next(SQ_SPAN), rz = conv_next(SQ_SPAN);
                if (ver[rd][rx][rz]) {
                    Nbt *t = region_read_chunk(dirs[rd], rx - SQ_SPAN / 2, rz - SQ_SPAN / 2);
                    if (!sq_check(t, rd, rx - SQ_SPAN / 2, rz - SQ_SPAN / 2, ver[rd][rx][rz])) bad_queued++;
                    nbt_free(t);
                }
                int ex = region_chunk_exists(dirs[rd], rx - SQ_SPAN / 2, rz - SQ_SPAN / 2);
                if (ex != (ver[rd][rx][rz] != 0)) {
                    if (bad_exists < 5)
                        printf("  region_chunk_exists %s %d,%d says %d, saved version %d, pending %d\n", dirs[rd],
                               rx - SQ_SPAN / 2, rz - SQ_SPAN / 2, ex, ver[rd][rx][rz], region_pending_saves());
                    bad_exists++;
                }
            }
            if (k % 997 == 0 && jobs < 64) region_submit_job(sq_job, (void *)(intptr_t)jobs++);
            int p = region_pending_saves();
            if (p > max_pending) max_pending = p;
        }
    }
    double t_queue = util_wall_millis() - t0;
    region_flush();
    double t_all = util_wall_millis() - t0;
    CHECK(region_pending_saves() == 0, "save queue: empty after region_flush (%d)", region_pending_saves());
    CHECK(bad_queued == 0, "save queue: %d reads while queued did not return the newest save", bad_queued);
    CHECK(bad_exists == 0, "save queue: region_chunk_exists wrong %d times", bad_exists);
    CHECK(max_pending > 100, "save queue: the queue really was long (%d)", max_pending);
    int order = sq_jobs_n == jobs;
    for (int i = 0; i < sq_jobs_n; i++) if (sq_jobs_run[i] != i) order = 0;
    CHECK(order, "save queue: the %d file jobs ran once each, in the order queued (%d ran)", jobs, sq_jobs_n);
    region_close_all();
    int bad_file = 0, chunks = 0;
    for (int d = 0; d < SQ_DIRS; d++)
        for (int x = 0; x < SQ_SPAN; x++)
            for (int z = 0; z < SQ_SPAN; z++) {
                if (!ver[d][x][z]) continue;
                chunks++;
                Nbt *t = region_read_chunk(dirs[d], x - SQ_SPAN / 2, z - SQ_SPAN / 2);
                if (!sq_check(t, d, x - SQ_SPAN / 2, z - SQ_SPAN / 2, ver[d][x][z])) bad_file++;
                nbt_free(t);
            }
    region_close_all();
    CHECK(bad_file == 0, "save queue: %d of %d chunks in the files are not their last save", bad_file, chunks);
    printf("save queue stress: %d saves of %d chunks in %d folders, at most %d queued; queued in %.0f ms, written in %.0f ms\n",
           saves, chunks, SQ_DIRS, max_pending, t_queue, t_all);
    delete_tree_simple(base);
}

int main(int argc, char **argv) {
    const char *saves = argc > 1 ? argv[1] : "build/testgame/saves";
    /* only the test worlds under build/: a player's own saves folder is never opened, even read-only */
    if (strcmp(saves, "--datafix") && !strstr(saves, "build/") && !strstr(saves, "build\\")) {
        printf("refusing to run on %s: only a saves folder under build/ (the test worlds)\n", saves);
        return 2;
    }
    blocks_init();
    test_datafix();
    if (argc > 1 && !strcmp(argv[1], "--datafix")) {
        printf("%d checks, %d failures\n%s\n", checks, fails, fails ? "TEST_SAVES FAILED" : "TEST_SAVES PASSED");
        return fails ? 1 : 0;
    }
    test_converter();
    test_block_ids();
    test_missing_mappings();
    test_save_queue_stress();
    test_section_paths_random();
    DIR *dd = opendir(saves);
    if (!dd) { printf("no saves folder %s\n", saves); return 1; }
    struct dirent *e;
    const char *only = argc > 2 && strcmp(argv[2], "-") ? argv[2] : NULL;   /* optional: one world folder ("-" = all) */
    g_max_regions = argc > 3 ? atoi(argv[3]) : 0;
    while ((e = readdir(dd))) if (e->d_name[0] != '.' && (!only || !strcmp(only, e->d_name))) test_world(saves, e->d_name);
    closedir(dd);
    printf("\nworlds %d, region files %d, chunks %d (%d gzip-compressed)\n", R.worlds, R.regions, R.chunks, R.gzip_chunks);
    printf("NBT byte identity (chunks):     %d / %d\n", R.nbt_identical, R.chunks);
    printf("NBT byte identity (.dat files): %d / %d\n", R.dat_identical, R.dat_files);
    printf("   ... not identical only because the input had an empty list with a non-End type byte (vanilla writes 0): %d\n",
           R.typed_empty_lists);
    printf("chunk_from_nbt -> chunk_to_nbt: %d / %d chunks equal as NBT (compound order ignored)\n", R.chunk_semantic, R.chunks);
    printf("   ... Level keys absent in the input and written with their default (vanilla does the same): %d\n", R.defaults_added);
    printf("   ... vanilla-ordered current chunks re-saved: %d, of those byte identical to the input: %d\n", R.chunk_bytes_same_order, R.chunk_bytes_identical);
    printf("inputs not in HashMap key order (older SlopCraft files; re-saved in HashMap order, as vanilla does): %d\n", R.reordered_inputs);
    for (int k = 0; k < LEVEL_KEY_COUNT; k++) if (R.key_diffs[k]) printf("   Level.%s differs in %d chunks\n", LEVEL_KEYS[k], R.key_diffs[k]);
    printf("chunks from an older DataVersion (re-stamped 1343, as vanilla does): %d\n", R.old_data_version);
    printf("   ... changed by the data fixer (compared with the fixed NBT): %d\n", R.datafixed);
    printf("numeric TileTicks block ids (pre-1.8) compared as their registry name: %d\n", R.numeric_tick_ids);
    printf("blocks with ids no state is registered for (read as air, in vanilla as here): %d\n", R.unknown_blocks);
    printf("duplicate TileTicks (same block and position; scheduling keeps the first, in vanilla as here): %d\n", R.duplicate_ticks);
    printf("vanilla border TileTicks (x/z -2..-1 of the chunk, duplicated by getPendingBlockUpdates): %d\n", R.border_ticks);
    printf("sector allocation = RegionFile.write: %d / %d regions; read back identical: %d\n", R.alloc_match, R.alloc_regions, R.readback_ok);
    printf("zlib bytes: input %zu, compress.c %zu (%.0f%%)\n", R.vanilla_zlib_bytes, R.our_zlib_bytes,
           R.vanilla_zlib_bytes ? 100.0 * (double)R.our_zlib_bytes / (double)R.vanilla_zlib_bytes : 0.0);
    printf("stats json round trips: %d / %d\n", R.stats_ok, R.stats_files);
    printf("legacy McRegion .mcr files present (kept after conversion, not read by the round trips): %d\n", R.mcr_files);
    CHECK(R.chunks > 0, "no chunks found");
    CHECK(R.chunk_semantic == R.chunks, "chunk round trip differences (see above)");
    printf("section conversion, SIMD paths against the per-entry loops: %d sections, %d differ\n", simd_sections, simd_bad);
    CHECK(simd_bad == 0, "a SIMD path of the section conversion differs from the per-entry loop");
    printf("generateSkylightMap, vector path against the per-column loop: %d chunks, %d differ\n", simd_sky_chunks, simd_sky_bad);
    CHECK(simd_sky_bad == 0, "the vector generateSkylightMap differs from the per-column loop");
    printf("%d checks, %d failures\n%s\n", checks, fails, fails ? "TEST_SAVES FAILED" : "TEST_SAVES PASSED");
    return fails ? 1 : 0;
}
