/* test_maps.c - headless checks for maps and books (maps.c / gui_book.c):
 *   MapColor table + Block.getMapColor, ItemMap.updateMapData over a known region of an in-memory flat world
 *   (dir "" = no files), MapData NBT round trip in memory and through data/map_<id>.dat + idcounts.dat in a
 *   scratch directory under build/tmp, ItemEmptyMap right click, map crafting recipes, book edit/sign/resolve NBT.
 * Usage: test_maps [root]   (root = directory containing assets; default "..")
 * Build (Git Bash, project root, after make):
 *   mkdir -p build/tmp && clang -std=c99 -O2 -Isrc -Dmain=slopcraft_game_main -c src/game.c -o build/tmp/game_nomain.o
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc tests/test_maps.c $(ls src/[a-z]*.o src/forge/[a-z]*.o 2>/dev/null | grep -v game.o) \
 *     build/tmp/game_nomain.o -o build/test_maps.exe -lopengl32 -lgdi32 -luser32 -lwinmm -lws2_32 \
 *     $(cat build/.fastlibs 2>/dev/null) -Ltools/deps/lib -lpng -lz -lvorbisfile -lvorbis -logg -lcrypto -lbcrypt -lcrypt32 -lluajit-5.1 -lm && (cd build && ./test_maps.exe ..) */
#include "../src/maps.h"
#include "../src/entity.h"
#include "../src/assets.h"
#include "../src/crafting.h"
#include "../src/net.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails, passes;
#define CHECK(what, cond, ...) do { int ok_ = (cond); printf("%-60s %s  ", what, ok_ ? "ok" : "FAIL"); printf(__VA_ARGS__); printf("\n"); \
    if (ok_) passes++; else fails++; } while (0)

static BState st(const char *name, int meta) {
    const Block *b = block_by_name(name);
    return block_state_from_legacy(b->id, meta);
}

static void test_colors(void) {
    CHECK("MapColor.GRASS brightness 2", map_color_argb(1 * 4 + 2) == 0xFF7FB238u, "%08X", map_color_argb(6));
    CHECK("MapColor.WATER brightness 0 (180/255)", map_color_argb(12 * 4) == (0xFF000000u | (64 * 180 / 255) << 16 | (64 * 180 / 255) << 8 | 180),
          "%08X", map_color_argb(48));
    CHECK("MapColor.STONE brightness 3 (135/255)", map_color_argb(11 * 4 + 3) == (0xFF000000u | 0x3B3B3B), "%08X", map_color_argb(47));
    struct { const char *name; int meta, want; } T[] = {
        {"grass", 0, 1}, {"sand", 0, 2}, {"sand", 1, 15}, {"stone", 0, 11}, {"stone", 1, 10}, {"stone", 3, 14},
        {"dirt", 2, 34}, {"water", 0, 12}, {"lava", 0, 4}, {"leaves", 0, 7}, {"glass", 0, 0}, {"torch", 5, 0},
        {"wool", 14, 28}, {"wool", 0, 8}, {"stained_hardened_clay", 3, 39}, {"hardened_clay", 0, 15},
        {"planks", 1, 34}, {"log", 2, 2}, {"log", 2 | 4, 14}, {"log2", 1 | 8, 26}, {"log2", 0 | 4, 11},
        {"stone_slab", 6, 35}, {"oak_stairs", 0, 13}, {"quartz_stairs", 0, 14}, {"snow_layer", 0, 8}, {"ice", 0, 5},
        {"gold_block", 0, 30}, {"obsidian", 0, 29}, {"netherrack", 0, 35}, {"brown_mushroom_block", 10, 2},
        {"red_mushroom_block", 14, 28}, {"prismarine", 0, 23}, {"prismarine", 1, 31}, {"iron_door", 0, 6},
        {"spruce_door", 0, 34}, {"white_shulker_box", 0, 0}, {"red_glazed_terracotta", 2, 28}, {"bed", 8, 3},
        {"mycelium", 0, 24}, {"clay", 0, 9}, {"cobblestone", 0, 11}, {"redstone_wire", 0, 0}, {"tallgrass", 1, 7},
    };
    int bad = 0;
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) {
        int got = map_color_of_state(st(T[i].name, T[i].meta), NULL, 0, 0, 0);
        if (got != T[i].want) { printf("    %s:%d -> %d, want %d\n", T[i].name, T[i].meta, got, T[i].want); bad++; }
    }
    CHECK("Block.getMapColor table", bad == 0, "%d mismatches of %d", bad, (int)(sizeof T / sizeof T[0]));
}

static void set_top(World *w, int x0, int z0, int x1, int z1, int y, BState s) {
    for (int x = x0; x < x1; x++)
        for (int z = z0; z < z1; z++) world_set_state(w, x, y, z, s, 2);
}

static void test_update(void) {
    World *w = world_create("", "maptest", 42, 1, "flat");
    CHECK("in-memory flat world", w != NULL && !w->dir[0], "");
    if (!w) return;
    for (int cx = -3; cx <= 3; cx++)
        for (int cz = -3; cz <= 3; cz++) world_get_chunk(w, cx, cz);
    int ground = 3;   /* flat preset: bedrock, 2 dirt, grass; the preset's village houses are cleared below */
    for (int x = -44; x < 44; x++)
        for (int z = -44; z < 44; z++)
            for (int y = ground + 1; y < 48; y++)
                if (!world_is_air(w, x, y, z)) world_set_air(w, x, y, z);
    set_top(w, -44, -44, 44, 44, ground, st("grass", 0));
    BState top = world_get_state(w, 5, ground, 5);
    CHECK("flat ground is grass", BS_ID(top) == 2 && world_get_height(w, 5, 5) == ground + 1, "y=%d id=%d", ground, BS_ID(top));
    set_top(w, 0, 0, 8, 8, ground, st("sand", 0));
    set_top(w, -10, 0, -4, 6, ground, st("water", 0));
    for (int y = ground + 1; y <= ground + 7; y++) world_set_state(w, 20, y, 20, st("stone", 0), 2);

    Player *p = player_create(w);
    p->e.posX = 0.5; p->e.posY = ground + 1; p->e.posZ = 0.5;
    p->e.rotationYaw = 90.0f;
    p->current_item = 0;
    p->main[0] = stack_make(ITEM_EMPTY_MAP, 2, 0);
    const Item *empty = item_by_id(ITEM_EMPTY_MAP);
    int r = empty->cls->on_item_right_click(empty, w, &p->e, 0);
    CHECK("ItemEmptyMap right click", r == 1 && p->main[0].id == ITEM_EMPTY_MAP && p->main[0].count == 1 && p->main[1].id == ITEM_FILLED_MAP,
          "r=%d slot0=%d x%d slot1=%d:%d", r, p->main[0].id, p->main[0].count, p->main[1].id, p->main[1].damage);
    r = empty->cls->on_item_right_click(empty, w, &p->e, 0);
    CHECK("last empty map becomes the filled map", r == 1 && p->main[0].id == ITEM_FILLED_MAP && p->main[0].damage == 1,
          "slot0=%d:%d", p->main[0].id, p->main[0].damage);
    MapData *d = maps_get(w, p->main[0].damage);
    CHECK("setupNewMap data", d && d->scale == 0 && d->x_center == 0 && d->z_center == 0 && d->tracking_position && d->dimension == 0,
          "center %d,%d scale %d", d ? d->x_center : -1, d ? d->z_center : -1, d ? d->scale : -1);
    if (!d) return;
    stack_free(&p->main[1]);
    for (int t = 0; t < 32; t++) maps_tick_player(p);
    int grass = 0, sand = 0, water = 0;
    for (int i = 0; i < 128; i++)
        for (int j = 0; j < 128; j++) {
            int x = i - 64, z = j - 64, c = d->colors[i + j * 128];
            if (x >= 0 && x < 8 && z >= 0 && z < 8) sand += c == 2 * 4 + 1;
            else if (x >= -10 && x < -4 && z >= 0 && z < 6) water += c == 12 * 4 + 2;
            else if (x > -40 && x < 40 && z > -40 && z < 40 && !(x == 20 && (z == 20 || z == 21))) grass += c == 1 * 4 + 1;
        }
    CHECK("sand patch pixels (SAND, shade 1)", sand == 64, "%d/64", sand);
    CHECK("water patch pixels (WATER depth 1 -> shade 2)", water == 36, "%d/36", water);
    CHECK("surrounding grass pixels (GRASS, shade 1)", grass == 79 * 79 - 64 - 36 - 2, "%d/%d", grass, 79 * 79 - 64 - 36 - 2);
    int pillar = d->colors[84 + 84 * 128], after = d->colors[84 + 85 * 128];
    CHECK("pillar pixel brighter, next row darker", pillar == 11 * 4 + 2 && after == 1 * 4 + 0, "pillar %d after %d", pillar, after);
    /* World.getChunk loads or generates what the exploration reaches, as ChunkProviderServer.provideChunk does */
    CHECK("chunks the map reaches are generated and drawn", d->colors[0] != 0 && d->colors[127 + 127 * 128] != 0, "%d %d", d->colors[0], d->colors[127 + 127 * 128]);
    CHECK("map marked dirty", d->dirty, "");
    CHECK("player decoration", d->deco_count == 1 && d->decorations[0].type == MAPDECO_PLAYER && d->decorations[0].x == 1 &&
          d->decorations[0].y == 1 && d->decorations[0].rotation == 4, "count %d x %d y %d rot %d", d->deco_count,
          d->deco_count ? d->decorations[0].x : 0, d->deco_count ? d->decorations[0].y : 0, d->deco_count ? d->decorations[0].rotation : 0);

    /* crafting: map cloning and extending (g_game.world is used by RecipesMapExtending) */
    g_game.world = w;
    ItemStack grid[9];
    memset(grid, 0, sizeof grid);
    grid[0] = stack_make(ITEM_FILLED_MAP, 1, d->id);
    grid[4] = stack_make(ITEM_EMPTY_MAP, 1, 0);
    grid[8] = stack_make(ITEM_EMPTY_MAP, 1, 0);
    ItemStack out;
    crafting_find(grid, 3, 3, &out);
    CHECK("RecipesMapCloning", out.id == ITEM_FILLED_MAP && out.count == 3 && out.damage == d->id, "%d x%d :%d", out.id, out.count, out.damage);
    stack_free(&out);
    for (int i = 0; i < 9; i++) { stack_free(&grid[i]); grid[i] = stack_make(ITEM_PAPER, 1, 0); }
    grid[4] = stack_make(ITEM_FILLED_MAP, 1, d->id);
    crafting_find(grid, 3, 3, &out);
    CHECK("RecipesMapExtending result", out.id == ITEM_FILLED_MAP && out.tag && nbt_int(out.tag, "map_scale_direction", 0) == 1, "%d", out.id);
    p->main[5] = out;
    /* ItemMap.onCreated runs when the crafted map is taken (SlotCrafting.onCrafting), not in the inventory tick */
    maps_tick_player(p);
    CHECK("map_scale_direction left alone by the inventory tick", p->main[5].tag && nbt_get(p->main[5].tag, "map_scale_direction"), "");
    maps_on_crafted(w, &p->main[5]);
    maps_tick_player(p);
    MapData *d2 = maps_get(w, p->main[5].damage);
    CHECK("scaled map (onCreated)", p->main[5].damage != d->id && d2 && d2->scale == 1 && d2->x_center == 64 && d2->z_center == 64 &&
          !nbt_get(p->main[5].tag, "map_scale_direction"), "id %d scale %d center %d,%d", p->main[5].damage, d2 ? d2->scale : -1,
          d2 ? d2->x_center : 0, d2 ? d2->z_center : 0);
    for (int i = 0; i < 9; i++) stack_free(&grid[i]);
    g_game.world = NULL;
    world_remove_entity_ptr(w, &p->e);
    player_free(p);
    maps_free(w);
    world_close(w);
}

static void test_nbt(void) {
    MapData *d = mapdata_new(7);
    d->scale = 2; d->x_center = -1000; d->z_center = 3000; d->dimension = -1; d->tracking_position = 0; d->unlimited_tracking = 1;
    for (int i = 0; i < 16384; i++) d->colors[i] = (uint8_t)(i * 7 + i / 128);
    Nbt *root = nbt_new(TAG_COMPOUND, "");
    nbt_add(root, mapdata_write_nbt(d, "data"));
    size_t len;
    uint8_t *raw = nbt_serialize(root, &len);
    Nbt *back = raw ? nbt_parse(raw, len) : NULL;
    MapData *e = mapdata_new(7);
    if (back) mapdata_read_nbt(e, nbt_get(back, "data"));
    CHECK("MapData NBT round trip (memory)", back && e->scale == 2 && e->x_center == -1000 && e->z_center == 3000 && e->dimension == -1 &&
          !e->tracking_position && e->unlimited_tracking && !memcmp(d->colors, e->colors, 16384), "len %d", (int)len);
    Nbt *data = back ? nbt_get(back, "data") : NULL;
    CHECK("NBT tag types (byte/int/short/byte[])", data && nbt_get(data, "scale")->type == TAG_BYTE && nbt_get(data, "xCenter")->type == TAG_INT &&
          nbt_get(data, "width")->type == TAG_SHORT && nbt_get(data, "colors")->type == TAG_BYTE_ARRAY && nbt_get(data, "colors")->count == 16384, "");
    /* legacy 1.x map with smaller width/height and no trackingPosition */
    Nbt *old = nbt_new(TAG_COMPOUND, "data");
    nbt_set_int(old, TAG_SHORT, "width", 2);
    nbt_set_int(old, TAG_SHORT, "height", 2);
    Nbt *c = nbt_new(TAG_BYTE_ARRAY, "colors");
    c->bytes = xmalloc(4); memcpy(c->bytes, "\x05\x06\x07\x08", 4); c->count = 4;
    nbt_add(old, c);
    MapData *f = mapdata_new(1);
    f->tracking_position = 0;
    mapdata_read_nbt(f, old);
    CHECK("legacy width/height centring + trackingPosition default", f->colors[63 + 63 * 128] == 5 && f->colors[64 + 64 * 128] == 8 && f->tracking_position, "");
    nbt_free(old); mapdata_free(f);
    nbt_free(back); free(raw); nbt_free(root);

    /* files: data/map_<id>.dat (gzip) and data/idcounts.dat (raw) in a scratch save dir */
    dir_create("tmp");
    dir_create("tmp/maps_save");
    remove("tmp/maps_save/data/idcounts.dat");
    remove("tmp/maps_save/data/map_0.dat");
    World fake;
    memset(&fake, 0, sizeof fake);
    snprintf(fake.dir, sizeof fake.dir, "tmp/maps_save");
    int id0 = maps_unique_id(&fake), id1 = maps_unique_id(&fake);
    CHECK("getUniqueDataId sequence", id0 == 0 && id1 == 1, "%d %d", id0, id1);
    MapData *g = mapdata_new(0);
    memcpy(g->colors, d->colors, 16384);
    g->scale = 4; g->x_center = 12345; g->dirty = 1;
    maps_put(&fake, g);
    maps_save_all(&fake);
    maps_free(&fake);
    Nbt *gz = nbt_load_gzip("tmp/maps_save/data/map_0.dat");
    size_t rl;
    uint8_t *ic = file_read("tmp/maps_save/data/idcounts.dat", &rl);
    Nbt *icn = ic ? nbt_parse(ic, rl) : NULL;
    CHECK("files written (map_0.dat gzip, idcounts.dat raw)", gz && nbt_get(gz, "data") && icn && nbt_get(icn, "map") &&
          nbt_get(icn, "map")->type == TAG_SHORT && nbt_int(icn, "map", -1) == 1 && ic[0] == 10, "");
    nbt_free(gz); nbt_free(icn); free(ic);
    MapData *h = maps_get(&fake, 0);
    CHECK("MapData file round trip", h && h->scale == 4 && h->x_center == 12345 && !memcmp(h->colors, d->colors, 16384), "");
    CHECK("id counter reloaded from idcounts.dat", maps_unique_id(&fake) == 2, "");
    fake.read_only = 1;
    int id3 = maps_unique_id(&fake);
    maps_free(&fake);
    CHECK("read_only world does not write idcounts", maps_unique_id(&fake) == 3 && id3 == 3, "");
    maps_free(&fake);
    mapdata_free(d); mapdata_free(e);
}

static void test_books(void) {
    ItemStack b = stack_make(ITEM_WRITABLE_BOOK, 1, 0);
    const char *pages[] = {"Hello <world> & \"friends\"", "line1\nline2", ""};
    book_apply_edit(&b, pages, 3);
    Nbt *pl = b.tag ? nbt_get(b.tag, "pages") : NULL;
    CHECK("MC|BEdit pages", pl && pl->type == TAG_LIST && pl->list_type == TAG_STRING && pl->count == 3 &&
          !strcmp(pl->children[1]->str, "line1\nline2") && book_writable_valid(b.tag), "");
    CHECK("unsigned book is not a valid written book", !book_written_valid(b.tag), "");
    int ok = book_apply_sign(&b, pages, 2, "My Title", "Player");
    pl = b.tag ? nbt_get(b.tag, "pages") : NULL;
    CHECK("MC|BSign -> written_book", ok && b.id == ITEM_WRITTEN_BOOK && b.count == 1 && !strcmp(nbt_string(b.tag, "author", ""), "Player") &&
          !strcmp(nbt_string(b.tag, "title", ""), "My Title") && pl && pl->count == 2, "id %d", b.id);
    const char *want0 = "{\"text\":\"Hello \\u003cworld\\u003e \\u0026 \\\"friends\\\"\"}";
    CHECK("page 0 JSON text component (Gson escaping)", pl && !strcmp(pl->children[0]->str, want0), "%s", pl ? pl->children[0]->str : "");
    CHECK("page 1 JSON newline escape", pl && !strcmp(pl->children[1]->str, "{\"text\":\"line1\\nline2\"}"), "%s", pl ? pl->children[1]->str : "");
    CHECK("generation 0 / valid / not resolved yet", nbt_int(b.tag, "generation", 0) == 0 && book_written_valid(b.tag) && !nbt_get(b.tag, "resolved"), "");
    CHECK("display name is the title", book_display_name(&b) && !strcmp(book_display_name(&b), "My Title"), "");
    char *net = net_text_format_json(pl->children[0]->str);
    net_strip_formatting(net);
    CHECK("JSON page renders back to text", !strcmp(net, "Hello <world> & \"friends\""), "%s", net);
    free(net);
    /* resolve: fromJsonLenient reads the first value of a page, so a plain page keeps its first word; a page that
     * does not parse becomes a text component of its raw text; components are re-serialized (style first) */
    free(pl->children[1]->str);
    pl->children[1]->str = xstrdup("plain words");
    nbt_add(pl, nbt_new(TAG_STRING, NULL))->str = xstrdup("{\"text\":}");
    nbt_add(pl, nbt_new(TAG_STRING, NULL))->str = xstrdup("{\"text\":\"x\",\"bold\":true,\"extra\":[\"y\"],\"color\":\"RED\"}");
    int resolved_now = book_resolve(&b, NULL);
    CHECK("resolveContents", resolved_now && nbt_int(b.tag, "resolved", 0) == 1 && nbt_get(b.tag, "resolved")->type == TAG_BYTE &&
          !strcmp(pl->children[1]->str, "{\"text\":\"plain\"}") && !strcmp(pl->children[0]->str, want0) &&
          !strcmp(pl->children[2]->str, "{\"text\":\"{\\\"text\\\":}\"}") &&
          !strcmp(pl->children[3]->str, "{\"bold\":true,\"extra\":[{\"text\":\"y\"}],\"text\":\"x\"}"),
          "%s | %s | %s", pl->children[1]->str, pl->children[2]->str, pl->children[3]->str);
    CHECK("resolveContents runs once", book_resolve(&b, NULL) == 0, "");
    /* book cloning */
    ItemStack grid[4];
    memset(grid, 0, sizeof grid);
    grid[0] = b;
    grid[3] = stack_make(ITEM_WRITABLE_BOOK, 1, 0);
    ItemStack out, rem[4];
    crafting_find(grid, 2, 2, &out);
    crafting_remaining(grid, 2, 2, rem);
    CHECK("RecipeBookCloning", out.id == ITEM_WRITTEN_BOOK && out.count == 1 && nbt_int(out.tag, "generation", 0) == 1 &&
          rem[0].id == ITEM_WRITTEN_BOOK && rem[3].id == 0, "out %d gen %d rem %d", out.id, out.tag ? (int)nbt_int(out.tag, "generation", 0) : -1, rem[0].id);
    char lines[4][128];
    int n = maps_item_tooltip(&out, 0, lines, 4);
    CHECK("written book tooltip lines", n == 2, "%d", n);
    stack_free(&out);
    for (int i = 0; i < 4; i++) { stack_free(&rem[i]); stack_free(&grid[i]); }
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    const char *root = argc > 1 ? argv[1] : "..";
    blocks_init();
    item_init();
    if (!assets_init(root)) { fprintf(stderr, "assets_init(%s) failed\n", root); return 1; }
    entity_types_init();
    test_colors();
    test_nbt();
    test_update();
    test_books();
    printf("%d passed, %d failed\n", passes, fails);
    return fails ? 1 : 0;
}
