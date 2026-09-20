/* anvil_convert.c - AnvilSaveConverter (Minecraft 1.12.2): converts a McRegion world (save version 19132, 128 blocks
 * high, region/r.x.z.mcr) into the Anvil format (19133, region/r.x.z.mca) when it is opened.
 * Ports net.minecraft.world.chunk.storage.AnvilSaveConverter (isOldMapFormat, convertMapFormat, convertFile,
 * convertChunks, createFile, addRegionFilesToCollection), ChunkLoader (load, convertToAnvilFormat),
 * NibbleArrayReader and the reading half of RegionFile; the .mca files are written with region.c
 * (RegionFile.write semantics) and level.dat with world.c (SaveHandler.saveWorldInfo). */
#include "anvil_convert.h"
#include "world.h"
#include "gen_biome.h"
#include <dirent.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

Nbt *nbt_clone(const Nbt *t);   /* item.c */

#define SECTOR 4096

/* ------------------------------------------------------------------ world info */
int anvil_save_version(const char *world_dir) {
    WorldInfo info;
    memset(&info, 0, sizeof info);
    if (!world_load_info(world_dir, &info)) return -1;
    Nbt *data = nbt_get(info.raw, "Data");
    int v = (int)nbt_int(data, "version", 0);   /* WorldInfo: saveVersion = getInteger("version") */
    nbt_free(info.raw);
    return v;
}

int anvil_is_old_map_format(const char *world_dir) {
    int v = anvil_save_version(world_dir);
    return v >= 0 && v != ANVIL_SAVE_VERSION;   /* -1: no WorldInfo, not old */
}

/* ------------------------------------------------------------------ biome provider */
void anvil_biomes_init(AnvilBiomes *b, const char *generator_name, const char *generator_options, int64_t seed,
                       int dimension) {
    memset(b, 0, sizeof *b);
    b->single_biome = -1;
    gen_biomes_init();
    if (dimension == -1) { b->single_biome = BIOME_HELL; return; }   /* new BiomeProviderSingle(Biomes.HELL) */
    if (dimension == 1) { b->single_biome = BIOME_SKY; return; }     /* new BiomeProviderSingle(Biomes.SKY) */
    const char *name = generator_name ? generator_name : "default";
    /* worldInfo.getTerrainType() == WorldType.FLAT ? new BiomeProviderSingle(Biomes.PLAINS) (not the superflat
     * preset's biome) : new BiomeProvider(worldInfo) */
    if (!strcmp(name, "flat")) { b->single_biome = BIOME_PLAINS; return; }
    int wt = WT_DEFAULT;
    if (!strcmp(name, "largeBiomes")) wt = WT_LARGE_BIOMES;
    else if (!strcmp(name, "amplified")) wt = WT_AMPLIFIED;
    else if (!strcmp(name, "customized")) wt = WT_CUSTOMIZED;
    else if (!strcmp(name, "default_1_1")) wt = WT_DEFAULT_1_1;
    else if (!strcmp(name, "debug_all_block_states")) wt = WT_DEBUG;   /* BiomeProvider(worldInfo) builds the layers */
    /* BiomeProvider(seed, worldType, options): ChunkGeneratorSettings only for CUSTOMIZED with options, then
     * GenLayer.initializeAllBiomeGenerators (same parameters as gen.c gen_create) */
    GenSettings bs;
    int have = 0;
    if (wt == WT_CUSTOMIZED && generator_options && generator_options[0]) {
        gen_settings_parse(&bs, generator_options);
        have = 1;
    }
    b->layers = layers_create(seed, wt, have ? bs.biomeSize : 4, have ? bs.riverSize : 4, have ? bs.fixedBiome : -1);
}

void anvil_biomes_free(AnvilBiomes *b) {
    if (b->layers) layers_destroy((LayerStack *)b->layers);
    b->layers = NULL;
}

void anvil_chunk_biomes(const AnvilBiomes *b, int cx, int cz, uint8_t out[256]) {
    if (b->single_biome >= 0 || !b->layers) {
        for (int i = 0; i < 256; i++) out[i] = (uint8_t)(b->single_biome >= 0 ? b->single_biome : BIOME_OCEAN);
        return;
    }
    /* BiomeProvider.getBiome(pos, Biomes.DEFAULT) -> BiomeCache block of the chunk: getBiomes(x << 4, z << 4, 16, 16,
     * false) = biomeIndexLayer.getInts (the voronoi-zoomed layer), Biome.getBiome(id, Biomes.DEFAULT = OCEAN) */
    int ids[256];
    layers_get_index((LayerStack *)b->layers, cx << 4, cz << 4, 16, 16, ids);
    for (int i = 0; i < 256; i++) out[i] = (uint8_t)(biome_valid(ids[i]) ? ids[i] : BIOME_OCEAN);
}

/* ------------------------------------------------------------------ ChunkLoader */
/* NBTTagCompound.getByteArray: the array of a TAG_Byte_Array, else empty. Vanilla indexes the old arrays without
 * bounds checks (an ArrayIndexOutOfBoundsException would end the server thread); a missing or short array reads as
 * zeros here. */
static uint8_t byte_at(const Nbt *a, int i) { return a && a->type == TAG_BYTE_ARRAY && i < a->count ? a->bytes[i] : 0; }
static const Nbt *get_byte_array(const Nbt *c, const char *name) {
    const Nbt *t = nbt_get(c, name);
    return t && t->type == TAG_BYTE_ARRAY ? t : NULL;
}

/* NibbleArrayReader(data, 7).get(x, y, z): index x << 11 | z << 7 | y, low nibble first */
static int nibble_reader_get(const Nbt *a, int x, int y, int z) {
    int i = x << 11 | z << 7 | y;
    int b = byte_at(a, i >> 1);
    return (i & 1) == 0 ? b & 0xF : b >> 4 & 0xF;
}

/* NibbleArray.set(x, y, z): index y << 8 | z << 4 | x */
static void nibble_set(uint8_t *d, int x, int y, int z, int v) {
    int i = y << 8 | z << 4 | x;
    if ((i & 1) == 0) d[i >> 1] = (uint8_t)((d[i >> 1] & 0xF0) | (v & 0xF));
    else d[i >> 1] = (uint8_t)((d[i >> 1] & 0x0F) | ((v & 0xF) << 4));
}

static Nbt *new_byte_array(const char *name, const uint8_t *d, int n) {
    Nbt *t = nbt_new(TAG_BYTE_ARRAY, name);
    t->bytes = xmalloc((size_t)n + 1);
    memcpy(t->bytes, d, (size_t)n);
    t->count = n;
    return t;
}

/* NBTTagCompound.getTagList(name, 10): the list when it is empty or holds compounds, else a new empty list */
static Nbt *get_compound_list(const Nbt *c, const char *name) {
    const Nbt *t = nbt_get(c, name);
    Nbt *r;
    if (t && t->type == TAG_LIST && (t->count == 0 || t->list_type == TAG_COMPOUND)) {
        r = nbt_clone(t);
        free(r->name);
        r->name = xstrdup(name);
    } else {
        r = nbt_new(TAG_LIST, name);
    }
    return r;
}

Nbt *anvil_convert_level(const Nbt *old, const AnvilBiomes *bp) {
    /* ChunkLoader.load */
    int x = (int)nbt_int(old, "xPos", 0), z = (int)nbt_int(old, "zPos", 0);
    const Nbt *blocks = get_byte_array(old, "Blocks");
    const Nbt *data = get_byte_array(old, "Data"), *sky = get_byte_array(old, "SkyLight"), *bl = get_byte_array(old, "BlockLight");
    const Nbt *height = get_byte_array(old, "HeightMap");
    int populated = nbt_int(old, "TerrainPopulated", 0) != 0;   /* getBoolean: getByte != 0 */
    int64_t last_update = nbt_int(old, "LastUpdate", 0);         /* getLong (any numeric tag) */

    /* ChunkLoader.convertToAnvilFormat */
    Nbt *lvl = nbt_new(TAG_COMPOUND, "Level");
    nbt_set_int(lvl, TAG_INT, "xPos", x);
    nbt_set_int(lvl, TAG_INT, "zPos", z);
    nbt_set_int(lvl, TAG_LONG, "LastUpdate", last_update);
    Nbt *hm = nbt_new(TAG_INT_ARRAY, "HeightMap");
    int hn = height ? height->count : 0;
    hm->ints = xmalloc(sizeof(int32_t) * ((size_t)hn + 1));
    for (int i = 0; i < hn; i++) hm->ints[i] = (int8_t)height->bytes[i];   /* int[i] = byte[i]: sign-extended */
    hm->count = hn;
    nbt_add(lvl, hm);
    nbt_set_int(lvl, TAG_BYTE, "TerrainPopulated", populated);
    Nbt *sections = nbt_new(TAG_LIST, "Sections");
    sections->list_type = TAG_COMPOUND;
    for (int i = 0; i < 8; i++) {
        /* a section whose 16 old block ids are all 0 is skipped (the old format had no ids above 255: no "Add") */
        int empty = 1;
        for (int bx = 0; bx < 16 && empty; bx++)
            for (int by = 0; by < 16 && empty; by++)
                for (int bz = 0; bz < 16; bz++)
                    if (byte_at(blocks, bx << 11 | bz << 7 | (by + (i << 4))) != 0) { empty = 0; break; }
        if (empty) continue;
        uint8_t ids[4096], dn[2048], sn[2048], ln[2048];
        memset(dn, 0, sizeof dn); memset(sn, 0, sizeof sn); memset(ln, 0, sizeof ln);
        for (int bx = 0; bx < 16; bx++)
            for (int by = 0; by < 16; by++)
                for (int bz = 0; bz < 16; bz++) {
                    ids[by << 8 | bz << 4 | bx] = byte_at(blocks, bx << 11 | bz << 7 | (by + (i << 4)));
                    nibble_set(dn, bx, by, bz, nibble_reader_get(data, bx, by + (i << 4), bz));
                    nibble_set(sn, bx, by, bz, nibble_reader_get(sky, bx, by + (i << 4), bz));
                    nibble_set(ln, bx, by, bz, nibble_reader_get(bl, bx, by + (i << 4), bz));
                }
        Nbt *sec = nbt_new(TAG_COMPOUND, NULL);
        nbt_set_int(sec, TAG_BYTE, "Y", i & 0xFF);
        nbt_add(sec, new_byte_array("Blocks", ids, 4096));
        nbt_add(sec, new_byte_array("Data", dn, 2048));
        nbt_add(sec, new_byte_array("SkyLight", sn, 2048));
        nbt_add(sec, new_byte_array("BlockLight", ln, 2048));
        nbt_add(sections, sec);
    }
    nbt_add(lvl, sections);
    uint8_t biomes[256];
    anvil_chunk_biomes(bp, x, z, biomes);
    nbt_add(lvl, new_byte_array("Biomes", biomes, 256));
    nbt_add(lvl, get_compound_list(old, "Entities"));
    nbt_add(lvl, get_compound_list(old, "TileEntities"));
    nbt_add(lvl, get_compound_list(old, "TileTicks"));   /* getTagList never returns null: always written */
    return lvl;
}

/* ------------------------------------------------------------------ RegionFile (reading the .mcr) */
typedef struct {
    uint8_t *data;
    size_t len;
    int sectors;                 /* sectorFree.size() */
} McrFile;

static int32_t be32(const uint8_t *p) { return (int32_t)(((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]); }

static int32_t mcr_offset(const McrFile *f, int x, int z) {
    size_t at = (size_t)(x + z * 32) * 4;
    return at + 4 <= f->len ? be32(f->data + at) : 0;
}

/* RegionFile.getChunkDataInputStream + CompressedStreamTools.read.
 * Returns 1 with *out set, 0 when the stream is null ("Failed to fetch input stream"), -1 on an IOException while
 * reading (bad compressed data, or a root that is not a compound). */
static int mcr_read_chunk(const McrFile *f, int x, int z, Nbt **out) {
    *out = NULL;
    int32_t o = mcr_offset(f, x, z);
    if (o == 0) return 0;
    int start = o >> 8, count = o & 0xFF;
    if (start + count > f->sectors) return 0;
    size_t at = (size_t)start * SECTOR;
    if (at + 5 > f->len) return 0;                      /* readInt / readByte past the end: IOException -> null */
    int32_t len = be32(f->data + at);
    if (len > SECTOR * count || len <= 0) return 0;
    int version = f->data[at + 4];
    if (version != 1 && version != 2) return 0;
    /* RandomAccessFile.read(byte[len - 1]): a short read leaves zeros */
    size_t n = (size_t)len - 1, avail = f->len - (at + 5);
    uint8_t *buf = xcalloc(n + 1, 1);
    memcpy(buf, f->data + at + 5, n < avail ? n : avail);
    size_t ulen;
    uint8_t *raw = version == 1 ? gzip_decompress(buf, n, &ulen) : zlib_decompress(buf, n, &ulen);
    free(buf);
    if (!raw) return -1;
    Nbt *root = nbt_parse(raw, ulen);
    free(raw);
    if (!root || root->type != TAG_COMPOUND) { nbt_free(root); return -1; }
    *out = root;
    return 1;
}

/* RegionFile.isChunkSaved on the destination .mca: its offset table entry is not 0 */
static void mca_read_offsets(const char *path, int32_t offsets[1024]) {
    memset(offsets, 0, sizeof(int32_t) * 1024);
    FILE *fp = fopen(path, "rb");
    if (!fp) return;
    uint8_t hdr[SECTOR];
    size_t got = fread(hdr, 1, sizeof hdr, fp);
    fclose(fp);
    for (int i = 0; i < 1024 && (size_t)(i + 1) * 4 <= got; i++) offsets[i] = be32(hdr + i * 4);
}

/* new RegionFile(file) on a missing .mca writes its two empty header sectors */
static void mca_create_if_missing(const char *path) {
    if (file_exists(path)) return;
    uint8_t *zero = xcalloc(2 * SECTOR, 1);
    file_write(path, zero, 2 * SECTOR);
    free(zero);
}

/* ------------------------------------------------------------------ AnvilSaveConverter */
typedef struct { char **names; int count, cap; } NameList;

static void names_add(NameList *l, const char *s) {
    if (l->count == l->cap) { l->cap = l->cap ? l->cap * 2 : 16; l->names = xrealloc(l->names, sizeof(char *) * (size_t)l->cap); }
    l->names[l->count++] = xstrdup(s);
}
static void names_free(NameList *l) {
    for (int i = 0; i < l->count; i++) free(l->names[i]);
    free(l->names);
    memset(l, 0, sizeof *l);
}
static int name_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static int is_dir(const char *p) { struct stat st; return !stat(p, &st) && S_ISDIR(st.st_mode); }

/* addRegionFilesToCollection: the .mcr files in <dim>/region (File.listFiles order is unspecified; sorted here) */
static void add_region_files(const char *dim_dir, NameList *out) {
    char dir[1300];
    snprintf(dir, sizeof dir, "%s/region", dim_dir);
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        size_t n = strlen(e->d_name);
        if (n >= 4 && !strcmp(e->d_name + n - 4, ".mcr")) names_add(out, e->d_name);
    }
    closedir(d);
    if (out->count > 1) qsort(out->names, (size_t)out->count, sizeof(char *), name_cmp);
}

static int java_round(double v) { return (int)floor(v + 0.5); }   /* Math.round(double) */

typedef struct {
    AnvilProgressFn fn;
    void *ctx;
} Progress;
static void set_progress(const Progress *p, int percent) { if (p->fn) p->fn(p->ctx, percent); }

/* convertChunks: every chunk saved in the .mcr and not yet in the .mca, row by row (x outer, z inner) */
static void convert_chunks(const char *region_dir, const char *name, const AnvilBiomes *bp, int done, int total,
                           const Progress *pr) {
    char src[1400], dst[1400];
    snprintf(src, sizeof src, "%s/%s", region_dir, name);
    int rx, rz;
    char check[300];
    /* the .mca is <name minus .mcr>.mca; region.c addresses it by region coordinates, so the name must be
     * r.<x>.<z>.mcr (any other file would give an .mca no RegionFileCache ever opens) */
    if (sscanf(name, "r.%d.%d.mcr", &rx, &rz) != 2 ||
        (snprintf(check, sizeof check, "r.%d.%d.mcr", rx, rz), strcmp(check, name))) {
        log_warn("Skipping %s: not a region file name", src);
        return;
    }
    snprintf(dst, sizeof dst, "%s/r.%d.%d.mca", region_dir, rx, rz);
    McrFile f;
    memset(&f, 0, sizeof f);
    f.data = file_read(src, &f.len);
    if (!f.data) { log_warn("could not read %s", src); return; }
    f.sectors = (int)((f.len + SECTOR - 1) / SECTOR);
    mca_create_if_missing(dst);
    int32_t saved[1024];
    mca_read_offsets(dst, saved);
    int aborted = 0;
    for (int i = 0; i < 32 && !aborted; i++) {
        for (int k = 0; k < 32; k++) {
            if (mcr_offset(&f, i, k) == 0 || saved[i + k * 32] != 0) continue;
            Nbt *root;
            int r = mcr_read_chunk(&f, i, k, &root);
            if (r == 0) { log_warn("Failed to fetch input stream"); continue; }
            if (r < 0) {
                /* the IOException ends convertChunks for this file (caught outside the loops) */
                log_warn("could not read chunk %d,%d of %s, skipping the rest of the file", i, k, src);
                aborted = 1;
                break;
            }
            Nbt *lvl = anvil_convert_level(nbt_get(root, "Level"), bp);   /* getCompoundTag: empty when absent */
            nbt_free(root);
            Nbt *out = nbt_new(TAG_COMPOUND, "");
            nbt_add(out, lvl);
            if (!region_write_chunk(region_dir, rx * 32 + i, rz * 32 + k, out)) log_warn("could not write chunk %d,%d to %s", i, k, dst);
            nbt_free(out);
        }
        if (aborted) break;
        int before = java_round(100.0 * (double)(done * 1024) / (double)(total * 1024));
        int now = java_round(100.0 * (double)((i + 1) * 32 + done * 1024) / (double)(total * 1024));
        if (now > before) set_progress(pr, now);
    }
    free(f.data);
}

/* convertFile */
static void convert_file(const char *dim_dir, const NameList *files, const AnvilBiomes *bp, int done, int total,
                         const Progress *pr) {
    char region_dir[1300];
    snprintf(region_dir, sizeof region_dir, "%s/region", dim_dir);
    for (int i = 0; i < files->count; i++) {
        convert_chunks(region_dir, files->names[i], bp, done, total, pr);
        ++done;
        set_progress(pr, java_round(100.0 * (double)done / (double)total));
    }
}

/* createFile: level.dat -> level.dat_mcr (File.renameTo: fails on Windows when the target exists) */
static void create_backup(const char *world_dir) {
    char cur[1300], mcr[1300];
    snprintf(cur, sizeof cur, "%s/level.dat", world_dir);
    snprintf(mcr, sizeof mcr, "%s/level.dat_mcr", world_dir);
    if (!is_dir(world_dir) || !file_exists(cur) || rename(cur, mcr) != 0) log_warn("Unable to create level.dat_mcr backup");
}

int anvil_convert_map_format(const char *world_dir, AnvilProgressFn fn, void *ctx) {
    Progress pr = {fn, ctx};
    set_progress(&pr, 0);
    NameList over = {0}, nether = {0}, end = {0};
    char nether_dir[1300], end_dir[1300];
    snprintf(nether_dir, sizeof nether_dir, "%s/DIM-1", world_dir);
    snprintf(end_dir, sizeof end_dir, "%s/DIM1", world_dir);
    log_info("Scanning folders...");
    add_region_files(world_dir, &over);
    if (is_dir(nether_dir)) add_region_files(nether_dir, &nether);
    if (is_dir(end_dir)) add_region_files(end_dir, &end);
    int total = over.count + nether.count + end.count;
    log_info("Total conversion count is %d", total);
    WorldInfo info;
    memset(&info, 0, sizeof info);
    if (!world_load_info(world_dir, &info)) {
        log_warn("could not read the world info of %s", world_dir);
        names_free(&over); names_free(&nether); names_free(&end);
        return 0;
    }
    AnvilBiomes bp;
    anvil_biomes_init(&bp, info.generator_name, info.generator_options, info.seed, 0);
    convert_file(world_dir, &over, &bp, 0, total, &pr);
    anvil_biomes_free(&bp);
    anvil_biomes_init(&bp, NULL, NULL, 0, -1);
    convert_file(nether_dir, &nether, &bp, over.count, total, &pr);
    anvil_biomes_init(&bp, NULL, NULL, 0, 1);
    convert_file(end_dir, &end, &bp, over.count + nether.count, total, &pr);
    region_close_all();   /* regionFile.close() / regionFile2.close() */
    /* worldInfo.setSaveVersion(19133) (world.c writes "version" 19133); DEFAULT_1_1 becomes DEFAULT */
    if (!strcmp(info.generator_name, "default_1_1")) snprintf(info.generator_name, sizeof info.generator_name, "default");
    create_backup(world_dir);
    /* getSaveLoader(name, false) (AnvilSaveHandler: creates the world and data folders) + saveWorldInfo, which
     * deletes level.dat_old before renaming level.dat_new into place */
    char p[1300];
    dir_create(world_dir);
    snprintf(p, sizeof p, "%s/data", world_dir);
    dir_create(p);
    if (world_save_info(world_dir, &info)) {
        snprintf(p, sizeof p, "%s/level.dat_old", world_dir);
        remove(p);
    }
    nbt_free(info.raw);
    names_free(&over); names_free(&nether); names_free(&end);
    return 1;
}
