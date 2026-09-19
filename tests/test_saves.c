/* test_saves.c - save-format round trips over the test copies in build/testgame/saves (NEVER 1.12.2/saves).
 *
 * For every world (and its DIM-1 / DIM1 folders) it checks, without writing into the save:
 *   1. NBT identity: every chunk payload in every region file, level.dat, level.dat_old, playerdata/<uuid>.dat and
 *      data/<name>.dat is decompressed, parsed and re-serialised; the bytes must equal the decompressed input exactly
 *      (CompressedStreamTools read -> write is lossless, including tag order and modified UTF-8 strings).
 *   2. Chunk identity (AnvilChunkLoader.readChunkFromNBT -> writeChunkToNBT through region.c): chunk_from_nbt +
 *      chunk_to_nbt must give back the same Level compound. Compared tag by tag with compound key order ignored,
 *      because vanilla's NBTTagCompound is a HashMap (its on-disk key order is hash order, which this client does
 *      not reproduce). Where the input already uses our key order (chunks SlopCraft wrote) the serialised bytes
 *      must be identical too. LastUpdate is excluded (both games stamp the save time). TileTicks are compared as a
 *      set of the chunk's own ticks: vanilla's getPendingBlockUpdates(chunk) also copies the ticks of the two
 *      block columns west / north of the chunk into its list, those are counted and reported separately.
 *   3. RegionFile sector allocation: all chunks of a region are written with region_write_chunk into a fresh file
 *      under build/tmp, next to a simulation of RegionFile.write fed with the same compressed lengths; the offset
 *      tables must match, as must the in-place rewrite and the grow-and-move cases. Every chunk read back must
 *      give the original NBT bytes. The compressed bytes themselves are not compared with vanilla's: Java's
 *      Deflater (zlib level 6, dynamic Huffman) is not reproduced by compress.c (fixed Huffman), so vanilla and
 *      SlopCraft write different but equally valid zlib streams; the ratio is printed.
 *   4. stats/<uuid>.json: StatisticsManagerServer round trip (stats_from_json -> stats_to_json), compared as JSON.
 *
 * Usage: test_saves [saves_dir [world|- [max_regions]]]   (default build/testgame/saves, all worlds; run from the
 *        project root)
 * Build (Git Bash, project root, after ./build.sh):
 *   mkdir -p build/tmp && clang -std=c99 -O2 -Isrc -Dmain=slopcraft_game_main -c src/game.c -o build/tmp/game_nomain.o
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc tests/test_saves.c $(ls build/obj/[a-z]*.o | grep -v game.o) \
 *     build/tmp/game_nomain.o -o build/test_saves.exe -lopengl32 -lgdi32 -luser32 -lwinmm -lws2_32 && ./build/test_saves.exe
 */
#include "world.h"
#include "block.h"
#include "stats.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int fails, checks;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { fails++; printf("FAIL %s:%d: %s  ", __FILE__, __LINE__, #cond); printf(__VA_ARGS__); printf("\n"); } } while (0)

static struct {
    int worlds, regions, chunks, gzip_chunks, nbt_identical, chunk_semantic, chunk_bytes_same_order, chunk_bytes_identical;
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

/* ---------------------------------------------------------------- NBT comparison (compound order ignored) */
static int nbt_equal(const Nbt *a, const Nbt *b);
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
            if (!o || !nbt_equal(a->children[i], o)) return 0;
        }
        return 1;
    default: return 1;
    }
}
static int nbt_equal(const Nbt *a, const Nbt *b) { return a && b && nbt_payload_equal(a, b); }

/* same keys in the same order, recursively (then the serialised bytes must match exactly) */
static int nbt_same_order(const Nbt *a, const Nbt *b) {
    if (a->type != b->type || a->count != b->count) return 0;
    if (a->type != TAG_COMPOUND && a->type != TAG_LIST) return 1;
    for (int i = 0; i < a->count; i++) {
        if (a->type == TAG_COMPOUND && strcmp(a->children[i]->name, b->children[i]->name)) return 0;
        if (!nbt_same_order(a->children[i], b->children[i])) return 0;
    }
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

static int ticks_match(const Nbt *orig, const Nbt *ours, int cx, int cz, int *border) {
    int own = 0;
    for (int i = 0; orig && i < orig->count; i++) {
        const Nbt *t = orig->children[i];
        if (!tick_in_chunk(t, cx, cz)) { (*border)++; continue; }
        int dup = 0;
        for (int k = 0; k < i && !dup; k++) dup = same_tick_target(orig->children[k], t);
        if (dup) { R.duplicate_ticks++; continue; }
        own++;
        Nbt *tn = tick_normalised(t);
        int found = 0;
        for (int k = 0; ours && k < ours->count && !found; k++) found = nbt_equal(tn, ours->children[k]);
        nbt_free(tn);
        if (!found) return 0;
    }
    return own == (ours ? ours->count : 0);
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
        CHECK(same, "%s chunk %d: NBT re-serialisation differs (%zu vs %zu bytes)", path, idx, sn, un);
        R.nbt_identical += same == 1;
        size_t zn;
        uint8_t *z = zlib_compress(ser, sn, &zn);
        R.our_zlib_bytes += zn;
        free(z);
        free(ser);
        roots[idx] = root; raws[idx] = raw; raw_lens[idx] = un;

        /* 2. chunk_from_nbt -> chunk_to_nbt */
        int cx = rx * 32 + (idx & 31), cz = rz * 32 + (idx >> 5);
        const Nbt *lvl = nbt_get(root, "Level");
        if (!lvl) continue;
        w->tick_count = 0;
        Chunk *c = chunk_from_nbt(w, root, cx, cz);
        CHECK(c != NULL, "%s chunk %d,%d: chunk_from_nbt failed", path, cx, cz);
        if (!c) continue;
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
            else ok = (!a && !b) || nbt_equal(a, b);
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
                            for (int q = 0; b && q < b->count && !found; q++) found = nbt_equal(t, b->children[q]);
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
        if (all && nbt_same_order(root, back)) {
            R.chunk_bytes_same_order++;
            uint8_t *ours = nbt_serialize(back, &sn);
            R.chunk_bytes_identical += sn == un && !memcmp(ours, raw, un);
            free(ours);
        }
        nbt_free(back);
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

int main(int argc, char **argv) {
    const char *saves = argc > 1 ? argv[1] : "build/testgame/saves";
    if (strstr(saves, "1.12.2/saves")) { printf("refusing to run on the real saves folder\n"); return 2; }
    blocks_init();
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
    printf("   ... same key order as ours:  %d, of those byte identical: %d\n", R.chunk_bytes_same_order, R.chunk_bytes_identical);
    for (int k = 0; k < LEVEL_KEY_COUNT; k++) if (R.key_diffs[k]) printf("   Level.%s differs in %d chunks\n", LEVEL_KEYS[k], R.key_diffs[k]);
    printf("chunks from an older DataVersion (re-stamped 1343, as vanilla does): %d\n", R.old_data_version);
    printf("numeric TileTicks block ids (pre-1.8) compared as their registry name: %d\n", R.numeric_tick_ids);
    printf("blocks with ids no state is registered for (read as air, in vanilla as here): %d\n", R.unknown_blocks);
    printf("duplicate TileTicks (same block and position; scheduling keeps the first, in vanilla as here): %d\n", R.duplicate_ticks);
    printf("vanilla border TileTicks (x/z -2..-1 of the chunk, duplicated by getPendingBlockUpdates): %d\n", R.border_ticks);
    printf("sector allocation = RegionFile.write: %d / %d regions; read back identical: %d\n", R.alloc_match, R.alloc_regions, R.readback_ok);
    printf("zlib bytes: input %zu, compress.c %zu (%.0f%%)\n", R.vanilla_zlib_bytes, R.our_zlib_bytes,
           R.vanilla_zlib_bytes ? 100.0 * (double)R.our_zlib_bytes / (double)R.vanilla_zlib_bytes : 0.0);
    printf("stats json round trips: %d / %d\n", R.stats_ok, R.stats_files);
    printf("legacy McRegion .mcr files present (not read: AnvilSaveConverter is not implemented): %d\n", R.mcr_files);
    CHECK(R.chunks > 0, "no chunks found");
    CHECK(R.chunk_semantic == R.chunks, "chunk round trip differences (see above)");
    printf("%d checks, %d failures\n%s\n", checks, fails, fails ? "TEST_SAVES FAILED" : "TEST_SAVES PASSED");
    return fails ? 1 : 0;
}
