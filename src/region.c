/* region.c - Anvil region files (RegionFile / RegionFileCache) and chunk <-> NBT (AnvilChunkLoader).
 * Unlike vanilla, files are only opened for writing when a chunk is actually saved, so viewing a world
 * never modifies it. */
#include "world.h"
#include "entity.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define SECTOR 4096
#define MAX_OPEN_REGIONS 64

typedef struct RegionFile {
    char path[1100];
    FILE *f;
    int writable;
    int32_t offsets[1024];
    int32_t timestamps[1024];
    uint8_t *sector_used;
    int sector_count;
    int64_t last_use;
} RegionFile;

static RegionFile *regions[MAX_OPEN_REGIONS];
static int64_t use_clock;

static int32_t be32(const uint8_t *p) { return (int32_t)(((uint32_t)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]); }
static void put_be32(uint8_t *p, int32_t v) {
    p[0] = (uint8_t)((uint32_t)v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

static void region_free(RegionFile *r) {
    if (!r) return;
    if (r->f) fclose(r->f);
    free(r->sector_used);
    free(r);
}

void region_close_all(void) {
    for (int i = 0; i < MAX_OPEN_REGIONS; i++) { region_free(regions[i]); regions[i] = NULL; }
}

static int region_load_header(RegionFile *r) {
    fseek(r->f, 0, SEEK_END);
    long len = ftell(r->f);
    fseek(r->f, 0, SEEK_SET);
    memset(r->offsets, 0, sizeof r->offsets);
    memset(r->timestamps, 0, sizeof r->timestamps);
    free(r->sector_used);
    r->sector_count = (int)((len + SECTOR - 1) / SECTOR);
    if (r->sector_count < 2) r->sector_count = 2;
    r->sector_used = xcalloc((size_t)r->sector_count, 1);
    r->sector_used[0] = r->sector_used[1] = 1;
    if (len >= 2 * SECTOR) {
        uint8_t hdr[2 * SECTOR];
        if (fread(hdr, 1, sizeof hdr, r->f) != sizeof hdr) return 0;
        for (int i = 0; i < 1024; i++) {
            int32_t o = be32(hdr + i * 4);
            r->offsets[i] = o;
            r->timestamps[i] = be32(hdr + SECTOR + i * 4);
            int start = (int)((uint32_t)o >> 8), count = o & 0xFF;
            if (o == 0 || start + count > r->sector_count || start < 2) continue;
            for (int k = 0; k < count; k++) r->sector_used[start + k] = 1;
        }
    }
    return 1;
}

static RegionFile *region_get(const char *dir, int rx, int rz, int for_write) {
    char path[1100];
    snprintf(path, sizeof path, "%s/r.%d.%d.mca", dir, rx, rz);
    int free_slot = -1, lru = 0;
    for (int i = 0; i < MAX_OPEN_REGIONS; i++) {
        RegionFile *r = regions[i];
        if (!r) { if (free_slot < 0) free_slot = i; continue; }
        if (!strcmp(r->path, path)) {
            if (for_write && !r->writable) {
                FILE *nf = fopen(path, "r+b");
                if (!nf) nf = fopen(path, "w+b");
                if (!nf) return NULL;
                fclose(r->f);
                r->f = nf;
                r->writable = 1;
                region_load_header(r);
            }
            r->last_use = ++use_clock;
            return r;
        }
        if (regions[lru] && r->last_use < regions[lru]->last_use) lru = i;
    }
    FILE *f = fopen(path, for_write ? "r+b" : "rb");
    if (!f && for_write) {
        dir_create(dir);
        f = fopen(path, "w+b");
    }
    if (!f) return NULL;
    if (free_slot < 0) { region_free(regions[lru]); regions[lru] = NULL; free_slot = lru; }
    RegionFile *r = xcalloc(1, sizeof *r);
    snprintf(r->path, sizeof r->path, "%s", path);
    r->f = f;
    r->writable = for_write;
    region_load_header(r);
    r->last_use = ++use_clock;
    regions[free_slot] = r;
    return r;
}

static int region_dir_coord(int c) { return c >> 5; }  /* arithmetic shift == floor div 32 */

Nbt *region_read_chunk(const char *region_dir, int cx, int cz) {
    RegionFile *r = region_get(region_dir, region_dir_coord(cx), region_dir_coord(cz), 0);
    if (!r) return NULL;
    int idx = (cx & 31) + (cz & 31) * 32;
    int32_t o = r->offsets[idx];
    if (o == 0) return NULL;
    int start = (int)((uint32_t)o >> 8), count = o & 0xFF;
    if (start < 2 || start + count > r->sector_count) return NULL;
    uint8_t head[5];
    if (fseek(r->f, (long)start * SECTOR, SEEK_SET) || fread(head, 1, 5, r->f) != 5) return NULL;
    int32_t len = be32(head);
    if (len <= 0 || len > SECTOR * count) return NULL;
    uint8_t *data = xmalloc((size_t)len);
    if (fread(data, 1, (size_t)len - 1, r->f) != (size_t)len - 1) { free(data); return NULL; }
    size_t ulen;
    uint8_t *raw = head[4] == 1 ? gzip_decompress(data, (size_t)len - 1, &ulen)
                 : head[4] == 2 ? zlib_decompress(data, (size_t)len - 1, &ulen) : NULL;
    free(data);
    if (!raw) { log_warn("chunk %d,%d in %s is unreadable", cx, cz, r->path); return NULL; }
    Nbt *t = nbt_parse(raw, ulen);
    free(raw);
    return t;
}

int region_write_chunk(const char *region_dir, int cx, int cz, const Nbt *chunk) {
    RegionFile *r = region_get(region_dir, region_dir_coord(cx), region_dir_coord(cz), 1);
    if (!r) return 0;
    size_t rawlen, zlen;
    uint8_t *raw = nbt_serialize(chunk, &rawlen);
    uint8_t *z = zlib_compress(raw, rawlen, &zlen);
    free(raw);
    int needed = (int)((zlen + 5) / SECTOR + 1);
    if (needed >= 256) { free(z); log_warn("chunk %d,%d too large to save", cx, cz); return 0; }
    int idx = (cx & 31) + (cz & 31) * 32;
    int32_t o = r->offsets[idx];
    int start = (int)((uint32_t)o >> 8), count = o & 0xFF;
    if (start < 2 || start + count > r->sector_count) { start = 0; count = 0; }
    if (!(start != 0 && count == needed)) {
        for (int i = 0; i < count; i++) r->sector_used[start + i] = 0;
        int run = 0, run_start = -1;
        for (int i = 2; i < r->sector_count; i++) {
            if (!r->sector_used[i]) { if (!run) run_start = i; if (++run >= needed) break; }
            else run = 0;
        }
        if (run >= needed) {
            start = run_start;
        } else {
            start = r->sector_count;
            r->sector_count += needed;
            r->sector_used = xrealloc(r->sector_used, (size_t)r->sector_count);
        }
        for (int i = 0; i < needed; i++) r->sector_used[start + i] = 1;
        r->offsets[idx] = (start << 8) | needed;
    }
    /* make sure the file is at least 2 header sectors long and padded to sector boundaries */
    size_t total = (size_t)needed * SECTOR;
    uint8_t *sec = xcalloc(total, 1);
    put_be32(sec, (int32_t)zlen + 1);
    sec[4] = 2;
    memcpy(sec + 5, z, zlen);
    free(z);
    int ok = 1;
    fseek(r->f, 0, SEEK_END);
    long flen = ftell(r->f);
    if (flen < 2L * SECTOR) {
        uint8_t zero[SECTOR] = {0};
        while (flen < 2L * SECTOR) { fwrite(zero, 1, SECTOR, r->f); flen += SECTOR; }
    }
    if (fseek(r->f, (long)start * SECTOR, SEEK_SET) || fwrite(sec, 1, total, r->f) != total) ok = 0;
    free(sec);
    r->timestamps[idx] = (int32_t)time(NULL);
    uint8_t hdr[8];
    put_be32(hdr, r->offsets[idx]);
    put_be32(hdr + 4, r->timestamps[idx]);
    fseek(r->f, (long)idx * 4, SEEK_SET);
    fwrite(hdr, 1, 4, r->f);
    fseek(r->f, SECTOR + (long)idx * 4, SEEK_SET);
    fwrite(hdr + 4, 1, 4, r->f);
    fflush(r->f);
    return ok;
}

/* ------------------------------------------------------------------ chunk <-> NBT */
static int nib_get(const uint8_t *a, int i) { return (a[i >> 1] >> ((i & 1) << 2)) & 15; }
static void nib_set(uint8_t *a, int i, int v) {
    int sh = (i & 1) << 2;
    a[i >> 1] = (uint8_t)((a[i >> 1] & ~(15 << sh)) | ((v & 15) << sh));
}

void section_recalc_refs(ChunkSection *s) {
    s->block_ref_count = 0;
    s->tick_ref_count = 0;
    for (int i = 0; i < 4096; i++) {
        int id = s->blocks[i] >> 4;
        if (!id) continue;
        BState st = block_state_from_legacy(id, s->blocks[i] & 15);
        const Block *b = bs_block(st);
        if (b->material == &MAT_AIR) continue;
        s->block_ref_count++;
        if (b->flags & BF_TICKS_RANDOMLY) s->tick_ref_count++;
    }
}

Chunk *chunk_from_nbt(World *w, const Nbt *root, int cx, int cz) {
    const Nbt *lvl = nbt_get(root, "Level");
    if (!lvl) return NULL;
    int x = (int)nbt_int(lvl, "xPos", cx), z = (int)nbt_int(lvl, "zPos", cz);
    if (x != cx || z != cz) {
        log_warn("chunk file at %d,%d is in the wrong location (%d,%d); relocating", cx, cz, x, z);
    }
    Chunk *c = xcalloc(1, sizeof *c);
    c->cx = cx; c->cz = cz;
    Nbt *hm = nbt_get(lvl, "HeightMap");
    if (hm && hm->type == TAG_INT_ARRAY && hm->count == 256) memcpy(c->height_map, hm->ints, sizeof c->height_map);
    c->terrain_populated = nbt_int(lvl, "TerrainPopulated", 0) != 0;
    c->light_populated = nbt_int(lvl, "LightPopulated", 0) != 0;
    c->inhabited_time = nbt_int(lvl, "InhabitedTime", 0);
    Nbt *secs = nbt_get(lvl, "Sections");
    for (int i = 0; secs && secs->type == TAG_LIST && i < secs->count; i++) {
        Nbt *s = secs->children[i];
        int y = (int)(int8_t)nbt_int(s, "Y", -1);
        if (y < 0 || y >= CHUNK_SECTIONS) continue;
        Nbt *blocks = nbt_get(s, "Blocks"), *data = nbt_get(s, "Data"), *add = nbt_get(s, "Add");
        Nbt *bl = nbt_get(s, "BlockLight"), *sl = nbt_get(s, "SkyLight");
        if (!blocks || blocks->type != TAG_BYTE_ARRAY || blocks->count != 4096) continue;
        ChunkSection *sec = xcalloc(1, sizeof *sec);
        sec->y_base = y << 4;
        int have_data = data && data->type == TAG_BYTE_ARRAY && data->count == 2048;
        int have_add = add && add->type == TAG_BYTE_ARRAY && add->count == 2048;
        for (int k = 0; k < 4096; k++) {
            int id = blocks->bytes[k] | (have_add ? nib_get(add->bytes, k) << 8 : 0);
            int meta = have_data ? nib_get(data->bytes, k) : 0;
            /* BLOCK_STATE_IDS.getByValue: unknown id/meta combinations become air */
            BState st = block_state_from_legacy(id, meta);
            if (st == BS_AIR && id != 0) { sec->blocks[k] = 0; continue; }
            int sid;
            int smeta = block_state_to_legacy(st, &sid);
            sec->blocks[k] = (uint16_t)((sid << 4) | smeta);
        }
        if (bl && bl->type == TAG_BYTE_ARRAY && bl->count == 2048) memcpy(sec->block_light, bl->bytes, 2048);
        if (w->has_sky_light && sl && sl->type == TAG_BYTE_ARRAY && sl->count == 2048) memcpy(sec->sky_light, sl->bytes, 2048);
        section_recalc_refs(sec);
        c->sections[y] = sec;
    }
    Nbt *bio = nbt_get(lvl, "Biomes");
    if (bio && bio->type == TAG_BYTE_ARRAY && bio->count == 256) memcpy(c->biomes, bio->bytes, 256);
    else memset(c->biomes, 0xFF, 256);
    /* keep entities / tile entities / ticks for round-tripping until those systems consume them */
    Nbt *ents = nbt_get(lvl, "Entities"), *tes = nbt_get(lvl, "TileEntities"), *ticks = nbt_get(lvl, "TileTicks");
    size_t n;
    if (ents) { uint8_t *d = nbt_serialize(ents, &n); c->entities_nbt = nbt_parse(d, n); free(d); }
    if (tes) { uint8_t *d = nbt_serialize(tes, &n); c->tile_entities_nbt = nbt_parse(d, n); free(d); }
    if (ticks && ticks->type == TAG_LIST) {
        for (int i = 0; i < ticks->count; i++) {
            Nbt *t = ticks->children[i];
            const Block *b = NULL;
            Nbt *iv = nbt_get(t, "i");
            if (iv && iv->type == TAG_STRING) b = block_by_name(iv->str);
            else if (iv) b = block_by_id((int)iv->v.i);
            if (!b) continue;
            world_schedule_update(w, (int)nbt_int(t, "x", 0), (int)nbt_int(t, "y", 0), (int)nbt_int(t, "z", 0), b,
                                  (int)nbt_int(t, "t", 0), (int)nbt_int(t, "p", 0));
        }
    }
    return c;
}

static Nbt *byte_array(const char *name, const uint8_t *d, int n) {
    Nbt *t = nbt_new(TAG_BYTE_ARRAY, name);
    t->bytes = xmalloc((size_t)n);
    memcpy(t->bytes, d, (size_t)n);
    t->count = n;
    return t;
}

static Nbt *clone_nbt(const Nbt *src, const char *name) {
    size_t n;
    uint8_t *d = nbt_serialize(src, &n);
    Nbt *t = nbt_parse(d, n);
    free(d);
    free(t->name);
    t->name = xstrdup(name);
    return t;
}

int world_collect_ticks_for_chunk(World *w, int cx, int cz, Nbt *list);  /* world.c */

Nbt *chunk_to_nbt(World *w, const Chunk *c) {
    Nbt *root = nbt_new(TAG_COMPOUND, "");
    nbt_set_int(root, TAG_INT, "DataVersion", 1343);
    Nbt *lvl = nbt_add(root, nbt_new(TAG_COMPOUND, "Level"));
    nbt_set_int(lvl, TAG_INT, "xPos", c->cx);
    nbt_set_int(lvl, TAG_INT, "zPos", c->cz);
    nbt_set_int(lvl, TAG_LONG, "LastUpdate", w->info.total_time);
    Nbt *hm = nbt_new(TAG_INT_ARRAY, "HeightMap");
    hm->ints = xmalloc(256 * 4);
    memcpy(hm->ints, c->height_map, 256 * 4);
    hm->count = 256;
    nbt_add(lvl, hm);
    nbt_set_int(lvl, TAG_BYTE, "TerrainPopulated", c->terrain_populated);
    nbt_set_int(lvl, TAG_BYTE, "LightPopulated", c->light_populated);
    nbt_set_int(lvl, TAG_LONG, "InhabitedTime", c->inhabited_time);
    Nbt *secs = nbt_add(lvl, nbt_new(TAG_LIST, "Sections"));
    secs->list_type = TAG_COMPOUND;
    for (int y = 0; y < CHUNK_SECTIONS; y++) {
        ChunkSection *s = c->sections[y];
        if (!s) continue;
        Nbt *sn = nbt_new(TAG_COMPOUND, NULL);
        nbt_set_int(sn, TAG_BYTE, "Y", y);
        uint8_t blocks[4096], data[2048] = {0}, add[2048] = {0};
        int any_add = 0;
        for (int k = 0; k < 4096; k++) {
            int id = s->blocks[k] >> 4;
            blocks[k] = (uint8_t)id;
            nib_set(data, k, s->blocks[k] & 15);
            if (id > 255) { nib_set(add, k, id >> 8); any_add = 1; }
        }
        nbt_add(sn, byte_array("Blocks", blocks, 4096));
        nbt_add(sn, byte_array("Data", data, 2048));
        if (any_add) nbt_add(sn, byte_array("Add", add, 2048));
        nbt_add(sn, byte_array("BlockLight", s->block_light, 2048));
        if (w->has_sky_light) nbt_add(sn, byte_array("SkyLight", s->sky_light, 2048));
        else { uint8_t zero[2048] = {0}; nbt_add(sn, byte_array("SkyLight", zero, 2048)); }
        nbt_add(secs, sn);
    }
    nbt_add(lvl, byte_array("Biomes", c->biomes, 256));
    if (c->entities_nbt) nbt_add(lvl, clone_nbt(c->entities_nbt, "Entities"));
    else { Nbt *l = nbt_new(TAG_LIST, "Entities"); l->list_type = TAG_COMPOUND; nbt_add(lvl, l); }
    if (c->tile_entities_nbt) nbt_add(lvl, clone_nbt(c->tile_entities_nbt, "TileEntities"));
    else { Nbt *l = nbt_new(TAG_LIST, "TileEntities"); l->list_type = TAG_COMPOUND; nbt_add(lvl, l); }
    Nbt *ticks = nbt_new(TAG_LIST, "TileTicks");
    ticks->list_type = TAG_COMPOUND;
    if (world_collect_ticks_for_chunk(w, c->cx, c->cz, ticks)) nbt_add(lvl, ticks);
    else nbt_free(ticks);
    return root;
}
