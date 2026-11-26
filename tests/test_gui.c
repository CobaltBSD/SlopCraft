/* test_gui.c - headless checks for the GUI domain (gui.c, gui_inventory.c, gui_containers.c):
 *   FontRenderer glyph widths read from the real ascii.png / glyph_sizes.bin against the vanilla default pack,
 *   getStringWidth bold / section-sign quirks, trimStringToWidth, wrapFormattedStringToWidth (word breaks and the
 *   colour / style carried onto the next line), Container.slotClick for PICKUP (left / right, merge, swap),
 *   QUICK_CRAFT (even split, one each), PICKUP_ALL (two passes, full stacks last), SWAP with a hotbar key, CLONE,
 *   ContainerPlayer.transferStackInSlot (hotbar <-> main, armour to its slot), GuiContainerCreative over a loopback
 *   connection (the CPacketCreativeInventoryAction a drag or a click onto the hotbar and a drop send, and no
 *   client-side item entity for a drop), the potion icon table
 *   (Potion.setIconIndex) and Potion.getPotionDurationString, the ender chest "EnderItems" round trip, the spectator
 *   menu (SpectatorMenu slots, selection, scrolling, close), LanServerDetector parsing / LanServerList, the GuiWinGame
 *   text (PLAYERNAME, Random(8124371) scrambling, 274 px wrap), GuiSubtitleOverlay de-duplication,
 *   ItemStack.animationsToGo and the RecipeBookClient grouping; GameSettings.saveOptions / loadOptions (Float.toString,
 *   Gson lists, vanilla order, unknown keys dropped), the resource pack repository (folder / zip / broken packs,
 *   pack.mcmeta, namespaces, LegacyV2Adapter, the top pack winning, jar-only data, getAllResources, .mcmeta pairing)
 *   with Locale merging, its %d rewrite and the unicode check, the tutorial steps (timings, SetSlot items, hit progress,
 *   survival only) and the SystemToast / TutorialToast queue. The scratch files go to build/tmp_test_gui.
 * Usage: test_gui [root]   (root = directory containing assets; default "..")
 * Build (Git Bash, project root, after make):
 *   mkdir -p build/tmp && clang -std=c99 -O2 -Isrc -Dmain=slopcraft_game_main -c src/game.c -o build/tmp/game_nomain.o
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc tests/test_gui.c $(ls src/[a-z]*.o src/forge/[a-z]*.o 2>/dev/null | grep -v game.o) \
 *     build/tmp/game_nomain.o -o build/test_gui.exe -lopengl32 -lgdi32 -luser32 -lwinmm -lws2_32 \
 *     $(cat build/.fastlibs 2>/dev/null) -Ltools/deps/lib -lpng -lz -lvorbisfile -lvorbis -logg -lcrypto -lbcrypt -lcrypt32 -lluajit-5.1 -lm && (cd build && ./test_gui.exe ..) */
#include "../src/gui_container.h"
#include "../src/entity.h"
#include "../src/assets.h"
#include "../src/gui_screens.h"
#include "../src/crafting.h"
#include "../src/net.h"
#include "../src/options.h"
#include "../src/advancements.h"
#include "../src/textures.h"
#include "../src/platform.h"
#include "../src/maps.h"         /* [forgegui5] screen_book */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void entity_types_init(void);

static int fails, passes;
#define CHECK(what, cond, ...) do { int ok_ = (cond); printf("%-64s %s  ", what, ok_ ? "ok" : "FAIL"); printf(__VA_ARGS__); printf("\n"); \
    if (ok_) passes++; else fails++; } while (0)

#define SS "\xC2\xA7"   /* section sign */

/* ------------------------------------------------------------------ FontRenderer.bidiReorder (gui_bidi.c) */
/* tests/bidi/cases.txt -> expected.txt: each line a string as backslash-u escaped UTF-16 units, expected.txt what
 * ICU4J 51.2's ArabicShaping(8) + Bidi(127) + writeReordered(2) make of it (tests/bidi/GenBidi.java) */
static int unescape_units(const char *line, char *out, size_t max) {
    static uint16_t u[8192];
    int n = 0;
    for (const char *p = line; *p && n < 8190;) {
        if (p[0] == 92 && p[1] == 'u') {   /* a backslash */ char h[5] = {p[2], p[3], p[4], p[5], 0}; u[n++] = (uint16_t)strtol(h, NULL, 16); p += 6; }
        else p++;
    }
    size_t o = 0;
    for (int k = 0; k < n && o + 5 < max; k++) {
        uint32_t c = u[k];
        if (c >= 0xD800 && c <= 0xDBFF && k + 1 < n) { c = 0x10000 + ((c - 0xD800) << 10) + (u[k + 1] - 0xDC00u); k++; }
        if (c < 0x80) out[o++] = (char)c;
        else if (c < 0x800) { out[o++] = (char)(0xC0 | c >> 6); out[o++] = (char)(0x80 | (c & 63)); }
        else if (c < 0x10000) { out[o++] = (char)(0xE0 | c >> 12); out[o++] = (char)(0x80 | (c >> 6 & 63)); out[o++] = (char)(0x80 | (c & 63)); }
        else { out[o++] = (char)(0xF0 | c >> 18); out[o++] = (char)(0x80 | (c >> 12 & 63)); out[o++] = (char)(0x80 | (c >> 6 & 63)); out[o++] = (char)(0x80 | (c & 63)); }
    }
    out[o] = 0;
    return n;
}

static void test_bidi(const char *root) {
    char pa[1100], pb[1100];
    snprintf(pa, sizeof pa, "%s/tests/bidi/cases.txt", root);
    snprintf(pb, sizeof pb, "%s/tests/bidi/expected.txt", root);
    FILE *a = fopen(pa, "rb"), *b = fopen(pb, "rb");
    CHECK("bidi test strings present", a && b, "%s", pa);
    if (!a || !b) { if (a) fclose(a); if (b) fclose(b); return; }
    static char la[65536], lb[65536], sa[16384], sb[16384], got[16384];
    int lines = 0, bad = 0, first_bad = 0;
    while (fgets(la, sizeof la, a) && fgets(lb, sizeof lb, b)) {
        lines++;
        unescape_units(la, sa, sizeof sa);
        unescape_units(lb, sb, sizeof sb);
        font_bidi_reorder(sa, got, sizeof got);
        if (strcmp(got, sb) && !bad++) first_bad = lines;
    }
    fclose(a);
    fclose(b);
    CHECK("bidiReorder matches ICU4J 51.2 on every test string", lines > 1000 && bad == 0, "%d strings, %d differ (first: line %d)",
          lines, bad, first_bad);
    /* a few by hand: "12 34" has no strong character, so the paragraph is right to left (127 = DEFAULT_RTL) */
    font_bidi_reorder("12 34", got, sizeof got);
    CHECK("bidiReorder(\"12 34\") = \"34 12\"", !strcmp(got, "34 12"), "got %s", got);
    /* lam + alef: one ligature (U+FEFB), drawn as one glyph */
    font_bidi_reorder("\xD9\x84\xD8\xA7", got, sizeof got);
    CHECK("bidiReorder(lam alef) = U+FEFB", !strcmp(got, "\xEF\xBB\xBB"), "got %d bytes", (int)strlen(got));
}

/* ------------------------------------------------------------------ GuiScreenAddServer.addressFilter */
/* tests/gen/idn_cases.txt: addresses ({XXXX} = a code point); tests/gen/idn_expected.txt: "1" / "0" for whether
 * Java 8's IDN.toASCII took the host part (GuiScreenAddServer's predicate, run on the real java.net.IDN) */
static void test_add_server_filter(const char *root) {
    char pa[1100], pb[1100];
    snprintf(pa, sizeof pa, "%s/tests/gen/idn_cases.txt", root);
    snprintf(pb, sizeof pb, "%s/tests/gen/idn_expected.txt", root);
    FILE *a = fopen(pa, "rb"), *b = fopen(pb, "rb");
    CHECK("IDN test addresses present", a && b, "%s", pa);
    if (!a || !b) { if (a) fclose(a); if (b) fclose(b); return; }
    char la[4096], lb[4096], s[4096];
    int lines = 0, bad = 0, first = 0;
    while (fgets(la, sizeof la, a) && fgets(lb, sizeof lb, b)) {
        la[strcspn(la, "\r\n")] = 0;
        lines++;
        size_t o = 0;
        for (const char *p = la; *p && o + 5 < sizeof s;) {
            if (*p == '{') {
                unsigned c = (unsigned)strtoul(p + 1, NULL, 16);
                p = strchr(p, '}');
                p = p ? p + 1 : p;
                if (c < 0x80) s[o++] = (char)c;
                else if (c < 0x800) { s[o++] = (char)(0xC0 | c >> 6); s[o++] = (char)(0x80 | (c & 63)); }
                else if (c < 0x10000) { s[o++] = (char)(0xE0 | c >> 12); s[o++] = (char)(0x80 | (c >> 6 & 63)); s[o++] = (char)(0x80 | (c & 63)); }
                else { s[o++] = (char)(0xF0 | c >> 18); s[o++] = (char)(0x80 | (c >> 12 & 63)); s[o++] = (char)(0x80 | (c >> 6 & 63)); s[o++] = (char)(0x80 | (c & 63)); }
                if (!p) break;
            } else {
                s[o++] = *p++;
            }
        }
        s[o] = 0;
        int want = lb[0] == '1', got = gui_add_server_address_ok(s);
        if (want != got) { if (!bad) first = lines; bad++; printf("    IDN differs on line %d: %s (Java %d)\n", lines, la, want); }
    }
    fclose(a);
    fclose(b);
    CHECK("address field filter agrees with java.net.IDN", lines > 400 && bad == 0, "%d addresses, %d differ (first: %d)", lines, bad, first);
}

/* ------------------------------------------------------------------ font */
static void test_font(void) {
    /* FontRenderer.readFontTexture on the vanilla ascii.png: glyph pixel width + 1 (space fixed at 4) */
    static const struct { char c; int w; } W[] = {
        {' ', 4}, {'!', 2}, {'\'', 3}, {',', 2}, {'.', 2}, {':', 2}, {';', 2}, {'|', 2}, {'i', 2}, {'l', 3}, {'t', 4},
        {'I', 4}, {'[', 4}, {']', 4}, {'f', 5}, {'k', 5}, {'(', 5}, {')', 5}, {'<', 5}, {'>', 5}, {'a', 6}, {'W', 6},
        {'0', 6}, {'@', 7}, {'~', 7},
    };
    for (size_t i = 0; i < sizeof W / sizeof W[0]; i++) {
        char what[64];
        snprintf(what, sizeof what, "getCharWidth('%c')", W[i].c);
        int got = font_char_width((uint32_t)(unsigned char)W[i].c);
        CHECK(what, got == W[i].w, "got %d want %d", got, W[i].w);
    }
    CHECK("getCharWidth(section sign) == -1", font_char_width(0xA7) == -1, "got %d", font_char_width(0xA7));
    /* unicode page glyph: CJK U+4E00 from glyph_sizes.bin: (end + 1 - start) / 2 + 1 */
    int cjk = font_char_width(0x4E00);
    CHECK("getCharWidth(U+4E00) from glyph_sizes.bin", cjk >= 7 && cjk <= 9, "got %d", cjk);
    CHECK("getStringWidth(\"Hello\")", font_width("Hello") == 6 + 6 + 3 + 3 + 6, "got %d", font_width("Hello"));
    CHECK("getStringWidth bold adds 1 per glyph", font_width(SS "lab") == 14, "got %d", font_width(SS "lab"));
    CHECK("getStringWidth colour code keeps bold", font_width(SS "l" SS "ca") == 7, "got %d", font_width(SS "l" SS "ca"));
    CHECK("getStringWidth reset clears bold", font_width(SS "la" SS "ra") == 13, "got %d", font_width(SS "la" SS "ra"));
    CHECK("getStringWidth trailing section sign counts -1", font_width("a" SS) == 5, "got %d", font_width("a" SS));

    char out[256];
    font_trim("Hello World", 20, out, sizeof out);
    CHECK("trimStringToWidth(\"Hello World\", 20)", !strcmp(out, "Hell"), "got '%s'", out);
    font_trim(SS "cabc", 12, out, sizeof out);
    CHECK("trimStringToWidth keeps codes, costs nothing", !strcmp(out, SS "cab"), "got '%s'", out);

    int n = font_wrap("aaa bbb ccc", 40, out, sizeof out);
    CHECK("wrapFormattedStringToWidth breaks at the space", n == 2 && !strcmp(out, "aaa bbb\nccc"), "got %d '%s'", n, out);
    n = font_wrap(SS "c" SS "lred bold text", 60, out, sizeof out);
    CHECK("wrap carries colour + bold to the next line", n == 2 && !strcmp(out, SS "c" SS "lred bold\n" SS "c" SS "ltext"), "got %d '%s'", n, out);
    n = font_wrap(SS "a" SS "l" SS "b green?", 12, out, sizeof out);
    CHECK("wrap: a colour code resets the carried styles", strstr(out, "\n" SS "b") != NULL, "got '%s'", out);
    n = font_wrap("one\ntwo", 200, out, sizeof out);
    CHECK("wrap honours newlines", n == 2 && !strcmp(out, "one\ntwo"), "got %d '%s'", n, out);
    n = font_wrap("abcdefghij", 13, out, sizeof out);
    CHECK("wrap splits inside a long word", n == 5 && !strncmp(out, "ab\ncd\n", 6), "got %d '%s'", n, out);
    n = font_wrap("W", 2, out, sizeof out);
    CHECK("wrap never loops on a glyph wider than the line", n == 1 && !strcmp(out, "W"), "got %d '%s'", n, out);
}

/* ------------------------------------------------------------------ Container.slotClick */
static Player *P;
static ItemStack slots[6];
static Container C;

static int id_of(const char *name) { const Item *it = item_by_name(name); return it ? it->id : -1; }
static void reset(void) {
    for (int i = 0; i < 6; i++) stack_free(&slots[i]);
    stack_free(&P->cursor);
    for (int i = 0; i < 9; i++) stack_free(&P->main[i]);
    container_init(&C, &g_game);
    for (int i = 0; i < 6; i++) container_add(&C, &slots[i], INV_OTHER, i, i * 18, 0, SK_NORMAL);
}
static void put(int i, const char *name, int n) { stack_free(&slots[i]); slots[i] = stack_make(id_of(name), n, 0); }
static void cursor(const char *name, int n) { stack_free(&P->cursor); P->cursor = stack_make(id_of(name), n, 0); }
static void click(int slot, int button, int type) { ItemStack r = container_slot_click(&C, slot, button, type); stack_free(&r); }
static int cnt(const ItemStack *s) { return stack_empty(s) ? 0 : s->count; }

static void test_slot_click(void) {
    int stone = id_of("stone"), dirt = id_of("dirt");
    reset(); put(0, "stone", 32); click(0, 0, CT_PICKUP);
    CHECK("PICKUP left: whole stack to the cursor", cnt(&P->cursor) == 32 && cnt(&slots[0]) == 0, "cursor %d slot %d", cnt(&P->cursor), cnt(&slots[0]));
    reset(); put(0, "stone", 33); click(0, 1, CT_PICKUP);
    CHECK("PICKUP right: takes the larger half", cnt(&P->cursor) == 17 && cnt(&slots[0]) == 16, "cursor %d slot %d", cnt(&P->cursor), cnt(&slots[0]));
    reset(); cursor("stone", 5); click(1, 1, CT_PICKUP);
    CHECK("PICKUP right on empty slot: places one", cnt(&P->cursor) == 4 && cnt(&slots[1]) == 1, "cursor %d slot %d", cnt(&P->cursor), cnt(&slots[1]));
    reset(); put(0, "stone", 60); cursor("stone", 10); click(0, 0, CT_PICKUP);
    CHECK("PICKUP left onto same item: fills to 64", cnt(&P->cursor) == 6 && cnt(&slots[0]) == 64, "cursor %d slot %d", cnt(&P->cursor), cnt(&slots[0]));
    reset(); put(0, "stone", 3); cursor("dirt", 7); click(0, 0, CT_PICKUP);
    CHECK("PICKUP onto a different item swaps", P->cursor.id == stone && cnt(&P->cursor) == 3 && slots[0].id == dirt && cnt(&slots[0]) == 7,
          "cursor %d x%d slot %d x%d", P->cursor.id, cnt(&P->cursor), slots[0].id, cnt(&slots[0]));

    /* QUICK_CRAFT (drag): start (0), add slots (1), end (2); mode in bits 2-3 */
    reset(); cursor("stone", 64);
    click(-999, 0 | 0 << 2, CT_QUICK_CRAFT);
    for (int s = 0; s < 3; s++) click(s, 1 | 0 << 2, CT_QUICK_CRAFT);
    click(-999, 2 | 0 << 2, CT_QUICK_CRAFT);
    CHECK("QUICK_CRAFT mode 0: even split 64 over 3", cnt(&slots[0]) == 21 && cnt(&slots[1]) == 21 && cnt(&slots[2]) == 21 && cnt(&P->cursor) == 1,
          "%d %d %d cursor %d", cnt(&slots[0]), cnt(&slots[1]), cnt(&slots[2]), cnt(&P->cursor));
    reset(); cursor("stone", 10); put(1, "stone", 5);
    click(-999, 0 | 1 << 2, CT_QUICK_CRAFT);
    for (int s = 0; s < 3; s++) click(s, 1 | 1 << 2, CT_QUICK_CRAFT);
    click(-999, 2 | 1 << 2, CT_QUICK_CRAFT);
    CHECK("QUICK_CRAFT mode 1: one per slot, onto existing", cnt(&slots[0]) == 1 && cnt(&slots[1]) == 6 && cnt(&slots[2]) == 1 && cnt(&P->cursor) == 7,
          "%d %d %d cursor %d", cnt(&slots[0]), cnt(&slots[1]), cnt(&slots[2]), cnt(&P->cursor));
    reset(); cursor("stone", 2);
    click(-999, 0, CT_QUICK_CRAFT);
    for (int s = 0; s < 3; s++) click(s, 1, CT_QUICK_CRAFT);
    click(-999, 2, CT_QUICK_CRAFT);
    CHECK("QUICK_CRAFT: no more slots than items", cnt(&slots[0]) == 1 && cnt(&slots[1]) == 1 && cnt(&slots[2]) == 0 && cnt(&P->cursor) == 0,
          "%d %d %d cursor %d", cnt(&slots[0]), cnt(&slots[1]), cnt(&slots[2]), cnt(&P->cursor));
    reset(); cursor("stone", 64);
    P->is_creative = 0;
    click(-999, 0 | 2 << 2, CT_QUICK_CRAFT);
    click(0, 1 | 2 << 2, CT_QUICK_CRAFT);
    click(-999, 2 | 2 << 2, CT_QUICK_CRAFT);
    CHECK("QUICK_CRAFT mode 2 (clone drag) refused outside creative", cnt(&slots[0]) == 0 && cnt(&P->cursor) == 64, "slot %d cursor %d", cnt(&slots[0]), cnt(&P->cursor));

    /* PICKUP_ALL (double click): partial stacks first, full stacks only in the second pass */
    reset(); cursor("stone", 10); put(0, "stone", 5); put(1, "stone", 64); put(2, "stone", 7); put(3, "dirt", 9);
    click(4, 0, CT_PICKUP_ALL);
    CHECK("PICKUP_ALL: partial stacks, then the full one", cnt(&P->cursor) == 64 && cnt(&slots[0]) == 0 && cnt(&slots[1]) == 22 &&
          cnt(&slots[2]) == 0 && cnt(&slots[3]) == 9, "cursor %d slots %d %d %d %d", cnt(&P->cursor), cnt(&slots[0]), cnt(&slots[1]), cnt(&slots[2]), cnt(&slots[3]));

    /* SWAP (number key over a slot) */
    reset(); put(2, "dirt", 4); click(2, 3, CT_SWAP);
    CHECK("SWAP: slot to empty hotbar slot 3", P->main[3].id == dirt && cnt(&P->main[3]) == 4 && cnt(&slots[2]) == 0, "hotbar %d slot %d", cnt(&P->main[3]), cnt(&slots[2]));
    reset(); put(2, "dirt", 4); P->main[0] = stack_make(stone, 9, 0); click(2, 0, CT_SWAP);
    CHECK("SWAP: exchanges with an occupied hotbar slot", P->main[0].id == dirt && slots[2].id == stone && cnt(&slots[2]) == 9, "hotbar %d slot %d", P->main[0].id, slots[2].id);

    /* CLONE (middle click) */
    reset(); put(0, "dirt", 3); P->is_creative = 1; click(0, 2, CT_CLONE);
    CHECK("CLONE in creative: full stack on the cursor", P->cursor.id == dirt && cnt(&P->cursor) == 64 && cnt(&slots[0]) == 3, "cursor %d", cnt(&P->cursor));
    reset(); put(0, "dirt", 3); P->is_creative = 0; click(0, 2, CT_CLONE);
    CHECK("CLONE in survival does nothing", cnt(&P->cursor) == 0, "cursor %d", cnt(&P->cursor));

    /* ContainerPlayer.transferStackInSlot (shift click) */
    for (int i = 0; i < 6; i++) stack_free(&slots[i]);
    CraftState craft;
    memset(&craft, 0, sizeof craft);
    craft.w = craft.h = 2;
    craft.first_grid_slot = 1;
    Container pc;
    container_init(&pc, &g_game);
    build_player_container(&pc, P, &craft);
    for (int i = 0; i < INV_MAIN; i++) stack_free(&P->main[i]);
    P->main[0] = stack_make(stone, 20, 0);                 /* hotbar 0 = container slot 36 */
    ItemStack r = container_slot_click(&pc, 36, 0, CT_QUICK_MOVE);
    stack_free(&r);
    CHECK("shift-click hotbar -> first main inventory slot", cnt(&P->main[0]) == 0 && P->main[9].id == stone && cnt(&P->main[9]) == 20,
          "hotbar %d main9 %d", cnt(&P->main[0]), cnt(&P->main[9]));
    r = container_slot_click(&pc, 9, 0, CT_QUICK_MOVE);
    stack_free(&r);
    CHECK("shift-click main -> hotbar", cnt(&P->main[9]) == 0 && cnt(&P->main[0]) == 20, "main9 %d hotbar %d", cnt(&P->main[9]), cnt(&P->main[0]));
    int helmet = id_of("iron_helmet");
    stack_free(&P->main[0]);
    P->main[0] = stack_make(helmet, 1, 0);
    r = container_slot_click(&pc, 36, 0, CT_QUICK_MOVE);
    stack_free(&r);
    CHECK("shift-click a helmet goes to the head slot", P->armor[3].id == helmet && cnt(&P->main[0]) == 0, "head %d", P->armor[3].id);
    stack_free(&P->armor[3]);

    /* Container.slotChangedCraftingGrid: a client's container computes no result (doLimitedCrafting or not, the client
     * does not know the rule); only a world no server serves does it here */
    {
        int planks = id_of("planks"), stick = id_of("stick");
        World *client = calloc(1, sizeof *client);
        client->is_remote = 1;
        World *old_world = P->e.world;
        for (int pass = 0; pass < 2; pass++) {
            P->e.world = pass == 0 ? client : old_world;
            for (int i = 0; i < 4; i++) { stack_free(&craft.grid[i]); memset(&craft.grid[i], 0, sizeof craft.grid[i]); }
            stack_free(&craft.result); memset(&craft.result, 0, sizeof craft.result);
            stack_free(&P->cursor);
            P->cursor = stack_make(planks, 1, 0);
            r = container_slot_click(&pc, 1, 0, CT_PICKUP); stack_free(&r);    /* grid top left */
            P->cursor = stack_make(planks, 1, 0);
            r = container_slot_click(&pc, 3, 0, CT_PICKUP); stack_free(&r);    /* grid bottom left */
            if (pass == 0)
                CHECK("client container: two planks in the grid, no result of its own", craft.grid[0].id == planks && craft.grid[2].id == planks &&
                      stack_empty(&craft.result), "result %d", craft.result.id);
            else
                CHECK("a world no server serves: the grid's result is computed", craft.result.id == stick && craft.result.count == 4, "result %d x%d",
                      craft.result.id, craft.result.count);
        }
        P->e.world = old_world;
        free(client);
        for (int i = 0; i < 4; i++) { stack_free(&craft.grid[i]); memset(&craft.grid[i], 0, sizeof craft.grid[i]); }
        stack_free(&craft.result); memset(&craft.result, 0, sizeof craft.result);
        /* SPacketSetSlot for window 0 slots 0..4 lands in the inventory screen's own result and grid */
        ItemStack *inventory_craft_slot(int slot);   /* gui_inventory.c */
        CHECK("window 0 slots 0..4 are the inventory screen's craft result and grid",
              net_player_container_slot(P, 0) == inventory_craft_slot(0) && net_player_container_slot(P, 4) == inventory_craft_slot(4) &&
              inventory_craft_slot(0) != NULL && net_player_container_slot(P, 5) == &P->armor[3], "%p %p",
              (void *)net_player_container_slot(P, 0), (void *)inventory_craft_slot(0));
    }
}

/* ------------------------------------------------------------------ potions / ender chest */
/* ------------------------------------------------------------------ GuiContainerCreative over a connection
 * The creative screen with the client's connection up (a loopback pipe, read back here as the server would): what
 * PlayerControllerMP.sendSlotPacket / sendPacketDropItem put on the wire, and the client world, which a drop must
 * leave alone (EntityPlayerSP.dropItemAndGetStack spawns nothing; the item is the server's). */
static ItemStack g_told[46];   /* what the server was told of each inventory slot */
static int g_told_drops, g_told_drop_count;
Screen *screen_creative_inventory(void);   /* gui_inventory.c */

static void creative_drain(NetConn *srv) {
    int id;
    PRead r;
    while (net_conn_recv(srv, &id, &r) == 1) {
        if (id != CP_CREATIVE_INVENTORY_ACTION) continue;
        int slot = pr_i16(&r);
        ItemStack st = pr_slot(&r);
        if (slot < 0) { g_told_drops++; g_told_drop_count += stack_empty(&st) ? 0 : st.count; stack_free(&st); continue; }
        if (slot < 46) { stack_free(&g_told[slot]); g_told[slot] = st; }
        else stack_free(&st);
    }
}

static void test_creative_screen(void) {
    World *w = calloc(1, sizeof *w);
    w->is_remote = 1;                       /* a WorldClient, as single player's is too */
    World *old_world = P->e.world;
    P->e.world = w;
    P->is_creative = 1;
    P->game_type = 1;
    stack_free(&P->cursor);
    for (int i = 0; i < 9; i++) stack_free(&P->main[i]);
    NetPipe *pipe = net_pipe_new();
    NetConn srv;
    memset(&srv, 0, sizeof srv);
    net_conn_init_pipe(&g_net.conn, pipe, 0);
    net_conn_init_pipe(&srv, pipe, 1);
    NetState old_state = g_net.state;
    g_net.state = NET_PLAY;
    g_game.scaled_width = 480;
    g_game.scaled_height = 300;

    Screen *s = screen_creative_inventory();
    s->width = 480;
    s->height = 300;
    s->cls->init(s, &g_game);
    ContainerScreen *cs = s->data;
    int cx = cs->left + cs->c.slots[0].x + 4, cy = cs->top + cs->c.slots[0].y + 4;   /* the first creative slot */
    int hx = cs->left + cs->c.slots[45].x + 4, hy = cs->top + cs->c.slots[45].y + 4; /* hotbar slot 0 */
    ItemStack want = stack_copy(cs->c.slots[0].st);
    CHECK("creative screen: the first slot of the tab holds an item", !stack_empty(&want), "id %d", want.id);
    creative_drain(&srv);

    /* pick the item up, then drag it onto hotbar slot 0: press, move inside the slot (which makes it a drag of one
     * slot, mouseClickMove), release. The drag is applied by its end event, which sends the whole hotbar. */
    s->cls->mouse_down(s, &g_game, cx, cy, 0);
    s->cls->mouse_up(s, &g_game, cx, cy, 0);
    CHECK("creative screen: a click on a creative slot fills the cursor", !stack_empty(&P->cursor) && P->cursor.id == want.id, "cursor %d", P->cursor.id);
    s->cls->mouse_down(s, &g_game, hx, hy, 0);
    s->cls->mouse_drag(s, &g_game, hx + 2, hy + 1, 0);
    s->cls->mouse_up(s, &g_game, hx + 2, hy + 1, 0);
    creative_drain(&srv);
    CHECK("creative screen: the drag put the item in hotbar slot 0", P->main[0].id == want.id && stack_empty(&P->cursor), "slot %d cursor %d", P->main[0].id, P->cursor.id);
    CHECK("creative screen: the server was told of the dragged item (slot 36)", g_told[36].id == want.id && g_told[36].count == P->main[0].count,
          "told %d x%d", g_told[36].id, cnt(&g_told[36]));

    /* a plain click (press and release without moving) onto hotbar slot 1 */
    s->cls->mouse_down(s, &g_game, cx, cy, 0);
    s->cls->mouse_up(s, &g_game, cx, cy, 0);
    s->cls->mouse_down(s, &g_game, hx + 18, hy, 0);
    s->cls->mouse_up(s, &g_game, hx + 18, hy, 0);
    creative_drain(&srv);
    CHECK("creative screen: a click put the item in hotbar slot 1, and the server knows", P->main[1].id == want.id && g_told[37].id == want.id,
          "slot %d told %d", P->main[1].id, g_told[37].id);

    /* pick it up again and click outside the window: one drop request, no client-side item entity */
    int drops0 = g_told_drops, dropped0 = g_told_drop_count;
    s->cls->mouse_down(s, &g_game, cx, cy, 0);
    s->cls->mouse_up(s, &g_game, cx, cy, 0);
    s->cls->mouse_down(s, &g_game, 4, 150, 0);
    s->cls->mouse_up(s, &g_game, 4, 150, 0);
    creative_drain(&srv);
    CHECK("creative screen: a click outside drops the cursor stack", stack_empty(&P->cursor), "cursor %d", P->cursor.id);
    CHECK("creative screen: the drop is one CPacketCreativeInventoryAction(-1) of one item",
          g_told_drops - drops0 == 1 && g_told_drop_count - dropped0 == 1, "%d packets, %d items", g_told_drops - drops0, g_told_drop_count - dropped0);
    CHECK("creative screen: the client world gets no item entity of its own", world_entity_count(w) == 0, "%d entities", world_entity_count(w));

    /* closing with a stack on the cursor: Container.onContainerClosed's dropItem is a no-op on the client too */
    s->cls->mouse_down(s, &g_game, cx, cy, 0);
    s->cls->mouse_up(s, &g_game, cx, cy, 0);
    s->cls->closed(s, &g_game);   /* [forgegui5] onGuiClosed's effects, then the memory */
    s->cls->close(s, &g_game);
    free(s);
    creative_drain(&srv);
    CHECK("creative screen: closing with a cursor stack spawns nothing on the client", world_entity_count(w) == 0 && stack_empty(&P->cursor),
          "%d entities", world_entity_count(w));

    stack_free(&want);
    for (int i = 0; i < 46; i++) stack_free(&g_told[i]);
    for (int i = 0; i < 9; i++) stack_free(&P->main[i]);
    g_net.state = old_state;
    net_conn_close(&g_net.conn);
    net_conn_close(&srv);
    memset(&g_net.conn, 0, sizeof g_net.conn);
    P->e.world = old_world;
    P->is_creative = 0;
    P->game_type = 0;
    free(w->entities);
    free(w);
}

static void test_misc(void) {
    CHECK("icon speed (0,0)", gui_potion_icon_index(EFF_SPEED) == 0, "%d", gui_potion_icon_index(EFF_SPEED));
    CHECK("icon regeneration (7,0)", gui_potion_icon_index(EFF_REGENERATION) == 7, "%d", gui_potion_icon_index(EFF_REGENERATION));
    CHECK("icon jump boost (2,1)", gui_potion_icon_index(EFF_JUMP_BOOST) == 10, "%d", gui_potion_icon_index(EFF_JUMP_BOOST));
    CHECK("icon health boost (7,2)", gui_potion_icon_index(EFF_HEALTH_BOOST) == 23, "%d", gui_potion_icon_index(EFF_HEALTH_BOOST));
    CHECK("instant health has no icon", gui_potion_icon_index(EFF_INSTANT_HEALTH) == -1, "%d", gui_potion_icon_index(EFF_INSTANT_HEALTH));
    CHECK("instant damage is 'beneficial' (vanilla quirk)", gui_potion_beneficial(EFF_INSTANT_DAMAGE) == 1, "");
    CHECK("glowing is not beneficial", gui_potion_beneficial(EFF_GLOWING) == 0, "");
    char d[16];
    CHECK("duration 3:00", !strcmp(gui_potion_duration_string(3600, d, sizeof d), "3:00"), "%s", d);
    CHECK("duration 0:09", !strcmp(gui_potion_duration_string(199, d, sizeof d), "0:09"), "%s", d);
    CHECK("duration **:** past 32767", !strcmp(gui_potion_duration_string(40000, d, sizeof d), "**:**"), "%s", d);

    ItemStack *ender = gui_ender_items();
    stack_free(&ender[4]);
    ender[4] = stack_make(id_of("diamond"), 12, 0);
    Nbt *tag = nbt_new(TAG_COMPOUND, "");
    gui_ender_items_save(tag);
    stack_free(&ender[4]);
    gui_ender_items_load(tag);
    CHECK("EnderItems save / load round trip", ender[4].id == id_of("diamond") && ender[4].count == 12, "id %d n %d", ender[4].id, ender[4].count);
    Nbt *list = nbt_get(tag, "EnderItems");
    CHECK("EnderItems entries carry Slot", list && list->count == 1 && nbt_int(list->children[0], "Slot", -1) == 4, "");
    gui_ender_items_load(NULL);
    CHECK("load without EnderItems clears", stack_empty(&ender[4]), "");
    nbt_free(tag);
}

/* ------------------------------------------------------------------ parity pass 2: spectator menu, LAN, credits, ... */
static void test_spectator(void) {
    P->game_type = 3;   /* the local player is the only tab list entry and a spectator: nobody to teleport to */
    CHECK("spectator menu starts closed", !gui_spectator_menu_active(), "");
    gui_spectator_hotbar_selected(4);   /* the first key press only opens the menu */
    CHECK("hotbar key opens the menu, nothing selected", gui_spectator_menu_active() && gui_spectator_selected_slot() == -1, "sel %d", gui_spectator_selected_slot());
    CHECK("root slot 0 = teleport to player", !strcmp(gui_spectator_slot_name(0), i18n("spectatorMenu.teleport")), "%s", gui_spectator_slot_name(0));
    CHECK("root slot 1 = teleport to team", !strcmp(gui_spectator_slot_name(1), i18n("spectatorMenu.team_teleport")), "%s", gui_spectator_slot_name(1));
    CHECK("slots 2..6 empty", !gui_spectator_slot_name(2)[0] && !gui_spectator_slot_name(6)[0], "");
    CHECK("slot 7 next page, disabled", !strcmp(gui_spectator_slot_name(7), i18n("spectatorMenu.next_page")) && !gui_spectator_slot_enabled(7), "");
    CHECK("slot 8 close, enabled", !strcmp(gui_spectator_slot_name(8), i18n("spectatorMenu.close")) && gui_spectator_slot_enabled(8), "");
    CHECK("single player: no players to teleport to (spectators are skipped)", !gui_spectator_slot_enabled(0), "");
    CHECK("single player: no teams", !gui_spectator_slot_enabled(1), "");
    gui_spectator_hotbar_selected(0);
    CHECK("selecting a disabled category highlights it", gui_spectator_selected_slot() == 0, "sel %d", gui_spectator_selected_slot());
    gui_spectator_hotbar_selected(0);
    CHECK("selecting it again does not enter it", gui_spectator_selected_slot() == 0 && gui_spectator_page() == 0, "");
    gui_spectator_hotbar_selected(3);
    CHECK("an empty slot cannot be selected", gui_spectator_selected_slot() == 0, "sel %d", gui_spectator_selected_slot());
    gui_spectator_scroll(1);
    CHECK("scrolling skips empty and disabled slots (0 -> 8)", gui_spectator_selected_slot() == 8, "sel %d", gui_spectator_selected_slot());
    gui_spectator_scroll(1);
    CHECK("scrolling past the end keeps the selection", gui_spectator_selected_slot() == 8, "sel %d", gui_spectator_selected_slot());
    gui_spectator_middle_click();
    CHECK("middle click activates the selection (close)", !gui_spectator_menu_active(), "");
    gui_spectator_middle_click();
    CHECK("middle click with the menu closed opens it", gui_spectator_menu_active() && gui_spectator_selected_slot() == -1, "");
    gui_spectator_hotbar_selected(8);
    gui_spectator_hotbar_selected(8);
    CHECK("close via its hotbar key (twice)", !gui_spectator_menu_active(), "");
    P->game_type = 0;
    gui_spectator_hotbar_selected(0);
    CHECK("a non-spectator local player makes the category usable", gui_spectator_slot_enabled(0), "");
    gui_spectator_hotbar_selected(0);
    gui_spectator_hotbar_selected(0);
    CHECK("entering the category lists the local player", gui_spectator_selected_slot() == -1 && !strcmp(gui_spectator_slot_name(0), "Player"),
          "sel %d name %s", gui_spectator_selected_slot(), gui_spectator_slot_name(0));
    gui_spectator_hotbar_selected(8);
    gui_spectator_hotbar_selected(8);
}

static void test_lan(void) {
    char motd[256], ad[64];
    CHECK("LAN ping parse", lan_parse_ping("[MOTD]My World[/MOTD][AD]51234[/AD]", motd, sizeof motd, ad, sizeof ad) &&
          !strcmp(motd, "My World") && !strcmp(ad, "51234"), "%s / %s", motd, ad);
    CHECK("LAN ping without [MOTD]: 'missing no'", !lan_parse_ping("hello", motd, sizeof motd, ad, sizeof ad) && !strcmp(motd, "missing no"), "%s", motd);
    CHECK("LAN ping with two [/MOTD] is rejected", !lan_parse_ping("[MOTD]a[/MOTD]b[/MOTD][AD]1[/AD]", motd, sizeof motd, ad, sizeof ad), "");
    CHECK("LAN ping without [AD] is rejected", !lan_parse_ping("[MOTD]a[/MOTD]", motd, sizeof motd, ad, sizeof ad), "");
    lan_clear();
    lan_add_server("[MOTD]World A[/MOTD][AD]25565[/AD]", "192.168.0.7");
    lan_add_server("[MOTD]World A again[/MOTD][AD]25565[/AD]", "192.168.0.7");
    lan_add_server("[MOTD]World B[/MOTD][AD]4000[/AD]", "192.168.0.8");
    lan_add_server("junk", "192.168.0.9");
    const LanServer *a = lan_server_at(0);
    CHECK("LanServerList: one entry per ip:port, junk ignored", lan_server_count() == 2 && a && !strcmp(a->address, "192.168.0.7:25565") &&
          !strcmp(a->motd, "World A"), "n %d", lan_server_count());
    CHECK("LanServerList.wasUpdated", lan_was_updated(), "");
    lan_set_not_updated();
    lan_add_server("[MOTD]World A[/MOTD][AD]25565[/AD]", "192.168.0.7");
    CHECK("a repeat announcement does not set wasUpdated", !lan_was_updated(), "");
    lan_clear();
}

static void test_credits(void) {
    char **lines = NULL;
    int n = gui_win_game_lines(1, "Tester", &lines);
    int found_name = 0, scrambled = 0, marker = 0, centred = 0, too_wide = 0;
    for (int i = 0; i < n; i++) {
        if (strstr(lines[i], "Tester")) found_name = 1;
        if (strstr(lines[i], "PLAYERNAME")) found_name = -1000;
        if (strstr(lines[i], SS "f" SS "k" SS "a" SS "b")) marker = 1;
        if (strstr(lines[i], SS "f" SS "kXXX")) scrambled = 1;
        if (!strncmp(lines[i], "[C]", 3)) centred = 1;
        if (font_width(lines[i]) > 274 && strncmp(lines[i], "[C]", 3)) too_wide = 1;
    }
    CHECK("end poem + credits loaded", n > 500, "%d lines", n);
    CHECK("PLAYERNAME replaced by the session name", found_name == 1, "%d", found_name);
    CHECK("scramble markers replaced by section-f section-k + 3..6 X", scrambled && !marker, "scrambled %d marker %d", scrambled, marker);
    CHECK("credits keep their [C] centring prefix", centred, "");
    CHECK("every line wrapped to 274 px", !too_wide, "");
    /* java.util.Random(8124371): the first scrambled run has nextInt(4) + 3 X */
    int first = -1;
    for (int i = 0; i < n && first < 0; i++) {
        const char *k = strstr(lines[i], SS "f" SS "k");
        if (k) { first = 0; k += 6; while (k[first] == 'X') first++; }
    }
    JRandom r;
    jr_seed(&r, 8124371LL);
    int want = jr_next_int_n(&r, 4) + 3;
    CHECK("first scrambled run length from Random(8124371)", first == want, "got %d want %d", first, want);
    for (int i = 0; i < n; i++) free(lines[i]);
    free(lines);
    char **c2 = NULL;
    int n2 = gui_win_game_lines(0, "Tester", &c2);
    CHECK("credits alone are shorter than poem + credits", n2 > 0 && n2 < n, "%d vs %d", n2, n);
    for (int i = 0; i < n2; i++) free(c2[i]);
    free(c2);
}

static int nbt_has_anim(const ItemStack *s) {
    Nbt *t = stack_to_nbt(s, NULL);
    int has = t && nbt_get(t, "animationsToGo") != NULL;
    nbt_free(t);
    return has;
}

static void test_subtitles_and_pop(void) {
    int before = gui_subtitles_count();
    gui_subtitles_sound_played("subtitles.entity.cow.ambient", 0, 64, 0);
    gui_subtitles_sound_played("subtitles.entity.cow.ambient", 5, 64, 0);
    gui_subtitles_sound_played("subtitles.entity.pig.ambient", 0, 64, 5);
    gui_subtitles_sound_played(NULL, 0, 64, 0);
    CHECK("subtitles: same text refreshes, no key adds nothing", gui_subtitles_count() == before + 2, "%d", gui_subtitles_count() - before);
    ItemStack s = stack_make(id_of("stone"), 1, 0);
    CHECK("ItemStack.animationsToGo starts at 0", s.animations_to_go == 0, "");
    s.animations_to_go = 5;
    ItemStack c = stack_copy(&s);
    CHECK("ItemStack.copy keeps animationsToGo", c.animations_to_go == 5, "");
    for (int i = 0; i < 7; i++) stack_tick_animation(&c);
    CHECK("updateAnimation counts down to 0", c.animations_to_go == 0, "%d", c.animations_to_go);
    CHECK("animationsToGo is not written to NBT", !nbt_has_anim(&s), "");
    CHECK("animationsToGo does not affect stacking", stack_can_merge(&s, &c), "");
    stack_free(&s);
    stack_free(&c);
}

static void test_recipe_lists(void) {
    int oak = -1, birch = -1, stick = -1;
    for (int i = 0; i < crafting_recipe_count(); i++) {
        const char *n = crafting_recipe_name(i);
        if (strstr(n, "/oak_planks.json")) oak = i;
        if (strstr(n, "/birch_planks.json")) birch = i;
        if (strstr(n, "/stick.json")) stick = i;
    }
    int lo = recipe_book_list_of(oak), lb = recipe_book_list_of(birch), ls = recipe_book_list_of(stick);
    CHECK("planks share one RecipeList (group planks)", oak >= 0 && lo >= 0 && lo == lb, "oak %d birch %d", lo, lb);
    CHECK("the planks list holds all six woods", recipe_book_list_size(lo) == 6, "%d", recipe_book_list_size(lo));
    CHECK("an ungrouped recipe is a list of its own", ls >= 0 && ls != lo && recipe_book_list_size(ls) == 1, "%d", recipe_book_list_size(ls));
    CHECK("fewer lists than recipes", recipe_book_list_count() < crafting_recipe_count(), "%d / %d", recipe_book_list_count(), crafting_recipe_count());
}

/* ------------------------------------------------------------------ options.txt (GameSettings.saveOptions / loadOptions) */
static void test_options(const char *dir) {
    char f[64];
    options_java_float(0.44366196f, f, sizeof f);
    CHECK("Float.toString(0.44366196f)", !strcmp(f, "0.44366196"), "'%s'", f);
    options_java_float(1.0f, f, sizeof f);
    CHECK("Float.toString(1.0f)", !strcmp(f, "1.0"), "'%s'", f);
    options_java_float(0.1f, f, sizeof f);
    CHECK("Float.toString(0.1f)", !strcmp(f, "0.1"), "'%s'", f);
    options_java_float(100.0f, f, sizeof f);
    CHECK("Float.toString(100.0f)", !strcmp(f, "100.0"), "'%s'", f);
    options_java_float(1.0e-4f, f, sizeof f);
    CHECK("Float.toString(1.0E-4f)", !strcmp(f, "1.0E-4"), "'%s'", f);
    options_java_float(0.0f, f, sizeof f);
    CHECK("Float.toString(0.0f)", !strcmp(f, "0.0"), "'%s'", f);
    char items[2][256] = {"a=b'<x>&", "q\"\\"};
    char json[256];
    options_json_list(items, 2, json, sizeof json);
    CHECK("Gson list with HTML-safe escapes", !strcmp(json, "[\"a\\u003db\\u0027\\u003cx\\u003e\\u0026\",\"q\\\"\\\\\"]"), "%s", json);
    options_json_list(items, 0, json, sizeof json);
    CHECK("empty Gson list", !strcmp(json, "[]"), "%s", json);

    char path[1200];
    snprintf(path, sizeof path, "%s/options_rt.txt", dir);
    FILE *fp = fopen(path, "w");
    fputs("version:1343\nresourcePacks:[\"Faithful.zip\",\"a\\u003db\"]\nincompatibleResourcePacks:[\"Faithful.zip\"]\n"
          "tutorialStep:punch_tree\nnarrator:0\nsnooperEnabled:false\nlastServer:mc.example.net\nmodelPart_hat:false\n"
          "someModOption:42\nchatScale:0.5\nrenderDistance:6.0\n", fp);
    fclose(fp);
    Options o;
    options_load(&o, path);
    CHECK("resourcePacks read as a JSON list", o.resource_pack_count == 2 && !strcmp(o.resource_packs[1], "a=b"), "%d '%s'",
          o.resource_pack_count, o.resource_packs[1]);
    CHECK("tutorialStep read by name", o.tutorial_step == TUTORIAL_PUNCH_TREE, "%d", o.tutorial_step);
    CHECK("snooperEnabled / lastServer / modelPart", !o.snooper_enabled && !strcmp(o.last_server, "mc.example.net") && !o.model_parts[6] && o.model_parts[0],
          "%d '%s' %d", o.snooper_enabled, o.last_server, o.model_parts[6]);
    CHECK("renderDistance goes through parseFloat", o.render_distance == 6, "%d", o.render_distance);
    options_save(&o, path);
    size_t n;
    char *txt = (char *)file_read(path, &n);
    if (txt) {   /* PrintWriter.println writes the platform line separator (CRLF on Windows) */
        char *w = txt;
        for (char *r = txt; *r; r++) if (*r != 13) *w++ = *r;
        *w = 0;
    }
    CHECK("unknown keys are not written back", txt && !strstr(txt, "someModOption"), "");
    CHECK("saveOptions writes the vanilla order", txt && strstr(txt, "renderClouds:") < strstr(txt, "resourcePacks:") &&
          strstr(txt, "resourcePacks:") < strstr(txt, "incompatibleResourcePacks:") && strstr(txt, "lastServer:") < strstr(txt, "lang:") &&
          strstr(txt, "autoJump:") < strstr(txt, "narrator:") && strstr(txt, "tutorialStep:punch_tree\n") < strstr(txt, "key_key.attack"),
          "");
    CHECK("floats written like Float.toString", txt && strstr(txt, "\nchatScale:0.5\n") && strstr(txt, "\nchatOpacity:1.0\n"), "");
    CHECK("resourcePacks written with Gson escapes", txt && strstr(txt, "resourcePacks:[\"Faithful.zip\",\"a\\u003db\"]\n"), "");
    CHECK("modelPart lines last", txt && strstr(txt, "soundCategory_voice") < strstr(txt, "modelPart_cape:true") &&
          strstr(txt, "modelPart_hat:false\n"), "");
    /* memprofile.h: SlopCraft's own line is written only when it was chosen, after everything vanilla writes, and
     * read back; untouched, the file is what vanilla's saveOptions makes */
    CHECK("no memory profile line while balanced", txt && !strstr(txt, "slopcraftMemoryProfile") && o.memory_profile == 1, "");
    free(txt);
    o.memory_profile = 2;
    options_save(&o, path);
    txt = (char *)file_read(path, &n);
    CHECK("memory profile written last", txt && strstr(txt, "modelPart_hat:false") < strstr(txt, "\nslopcraftMemoryProfile:high"), "");
    free(txt);
    Options o2;
    options_load(&o2, path);
    CHECK("memory profile read back", o2.memory_profile == 2, "%d", o2.memory_profile);
    CHECK("memory profile is not a vanilla key", !options_set(&o2, "slopcraftMemoryProfile", "low") && o2.memory_profile == 0,
          "%d", o2.memory_profile);
    options_set(&o2, "slopcraftMemoryProfile", "fast");   /* not a profile: balanced */
    CHECK("an unknown memory profile is balanced", o2.memory_profile == 1, "%d", o2.memory_profile);
    remove(path);
}

/* ------------------------------------------------------------------ resource packs (ResourcePackRepository, FallbackResourceManager) */
static void put32(FILE *f, uint32_t v) { for (int i = 0; i < 4; i++) fputc((int)(v >> (8 * i)) & 255, f); }
static void put16(FILE *f, uint32_t v) { fputc((int)v & 255, f); fputc((int)(v >> 8) & 255, f); }

/* a stored (uncompressed) zip; zip.c does not check the CRC */
static void write_zip(const char *path, const char *const *names, const char *const *data, int n) {
    FILE *f = fopen(path, "wb");
    uint32_t off[16];
    for (int i = 0; i < n; i++) {
        off[i] = (uint32_t)ftell(f);
        uint32_t nl = (uint32_t)strlen(names[i]), dl = (uint32_t)strlen(data[i]);
        put32(f, 0x04034b50); put16(f, 10); put16(f, 0); put16(f, 0); put16(f, 0); put16(f, 0);
        put32(f, 0); put32(f, dl); put32(f, dl); put16(f, nl); put16(f, 0);
        fwrite(names[i], 1, nl, f);
        fwrite(data[i], 1, dl, f);
    }
    uint32_t cd = (uint32_t)ftell(f);
    for (int i = 0; i < n; i++) {
        uint32_t nl = (uint32_t)strlen(names[i]), dl = (uint32_t)strlen(data[i]);
        put32(f, 0x02014b50); put16(f, 20); put16(f, 10); put16(f, 0); put16(f, 0); put16(f, 0); put16(f, 0);
        put32(f, 0); put32(f, dl); put32(f, dl); put16(f, nl); put16(f, 0); put16(f, 0); put16(f, 0); put16(f, 0);
        put32(f, 0); put32(f, off[i]);
        fwrite(names[i], 1, nl, f);
    }
    uint32_t cdl = (uint32_t)ftell(f) - cd;
    put32(f, 0x06054b50); put16(f, 0); put16(f, 0); put16(f, (uint32_t)n); put16(f, (uint32_t)n); put32(f, cdl); put32(f, cd); put16(f, 0);
    fclose(f);
}

static void write_text(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    if (f) { fputs(text, f); fclose(f); }
}

static int g_copies;
static void count_copy(void *ctx, const uint8_t *d, size_t n) { (void)ctx; (void)d; (void)n; g_copies++; }

static void test_resource_packs(const char *dir) {
    char p[1400], q[1400];
    snprintf(p, sizeof p, "%s/resourcepacks", dir);
    dir_create(p);
    /* a folder pack (format 3) on top: a lang override, a texture's .mcmeta only, recipes that must be ignored */
    snprintf(p, sizeof p, "%s/resourcepacks/Top", dir);
    dir_create(p);
    snprintf(q, sizeof q, "%s/pack.mcmeta", p);
    write_text(q, "{\"pack\":{\"pack_format\":3,\"description\":{\"text\":\"Top pack\",\"color\":\"green\"}},"
                  "\"language\":{\"zz_zz\":{\"name\":\"Testish\",\"region\":\"Nowhere\",\"bidirectional\":false}}}");
    const char *dirs[] = {"assets", "assets/minecraft", "assets/minecraft/lang", "assets/minecraft/textures",
                          "assets/minecraft/recipes", "assets/Upper"};
    for (int i = 0; i < 6; i++) { snprintf(q, sizeof q, "%s/%s", p, dirs[i]); dir_create(q); }
    snprintf(q, sizeof q, "%s/assets/minecraft/lang/en_us.lang", p);
    write_text(q, "gui.done=Done from Top\n#comment=x\ntest.format=%d of %.1f and %2$d\n");
    snprintf(q, sizeof q, "%s/assets/minecraft/lang/zz_zz.lang", p);
    write_text(q, "a=\xe6\xbc\xa2\xe5\xad\x97\xe6\xbc\xa2\xe5\xad\x97\n");
    snprintf(q, sizeof q, "%s/assets/minecraft/textures/only_meta.png.mcmeta", p);
    write_text(q, "{\"animation\":{}}");
    snprintf(q, sizeof q, "%s/assets/minecraft/textures/lower_meta.png", p);
    write_text(q, "top png");
    snprintf(q, sizeof q, "%s/assets/minecraft/recipes/stick.json", p);
    write_text(q, "{}");
    /* a zip pack of format 2 (LegacyV2Adapter) below it */
    const char *zn[] = {"pack.mcmeta", "assets/minecraft/lang/de_DE.lang", "assets/minecraft/textures/only_meta.png",
                        "assets/minecraft/textures/lower_meta.png.mcmeta", "assets/minecraft/lang/en_US.lang"};
    const char *zd[] = {"{\"pack\":{\"pack_format\":2,\"description\":\"Old\"}}", "gui.done=Fertig (alt)\n", "png bytes",
                        "{\"x\":1}", "gui.cancel=Cancel from Old\ngui.done=Done from Old\n"};
    snprintf(q, sizeof q, "%s/resourcepacks/Old.zip", dir);
    write_zip(q, zn, zd, 5);
    /* not packs: a zip without pack.mcmeta, a folder without one, a stray file */
    const char *bn[] = {"readme.txt"};
    const char *bd[] = {"x"};
    snprintf(q, sizeof q, "%s/resourcepacks/Broken.zip", dir);
    write_zip(q, bn, bd, 1);
    snprintf(q, sizeof q, "%s/resourcepacks/NoMeta", dir);
    dir_create(q);
    snprintf(q, sizeof q, "%s/resourcepacks/notes.txt", dir);
    write_text(q, "x");

    assets_packs_rescan(dir);
    AssetPack *top = NULL, *old = NULL;
    for (int i = 0; i < assets_pack_count(); i++) {
        if (!strcmp(assets_pack_at(i)->name, "Top")) top = assets_pack_at(i);
        if (!strcmp(assets_pack_at(i)->name, "Old.zip")) old = assets_pack_at(i);
    }
    CHECK("repository lists the folder and zip packs only", assets_pack_count() == 2 && top && old, "%d", assets_pack_count());
    if (!top || !old) return;
    CHECK("pack_format read (3 / 2), zip is not a folder", top->format == 3 && old->format == 2 && top->folder && !old->folder && old->legacy_v2,
          "%d %d", top->format, old->format);
    char *desc = net_text_format(assets_pack_description(top));
    CHECK("pack description is a text component", desc && strstr(desc, SS "a") && strstr(desc, "Top pack"), "'%s'", desc ? desc : "");
    free(desc);
    CHECK("upper-case namespaces are ignored", top->domain_count == 1 && !strcmp(top->domains[0], "minecraft"), "%d", top->domain_count);
    CHECK("pack.mcmeta languages", top->language_count == 1 && !strcmp(top->languages[0].name, "Testish"), "%d", top->language_count);

    AssetPack *stack[2] = {old, top};
    assets_set_active_packs(stack, 2);
    size_t n;
    char *t = (char *)assets_load("minecraft", "lang/en_us.lang", &n);
    CHECK("the top pack wins", t && strstr(t, "Done from Top"), "");
    free(t);
    t = (char *)assets_load("minecraft", "lang/de_de.lang", &n);
    CHECK("LegacyV2Adapter maps lang/de_de.lang to lang/de_DE.lang", t && strstr(t, "Fertig (alt)"), "");
    free(t);
    t = (char *)assets_load("minecraft", "recipes/stick.json", &n);
    CHECK("recipes come from the default resources only", t && strstr(t, "minecraft:stick"), "");
    free(t);
    g_copies = 0;
    assets_load_all("minecraft", "lang/en_us.lang", count_copy, NULL);
    CHECK("getAllResources: default + both packs", g_copies == 3, "%d", g_copies);
    t = (char *)assets_load_mcmeta("minecraft", "textures/only_meta.png", &n);
    CHECK(".mcmeta from a pack above the texture's pack", t && strstr(t, "animation"), "");
    free(t);
    t = (char *)assets_load_mcmeta("minecraft", "textures/lower_meta.png", &n);
    CHECK("no .mcmeta from a pack below the texture's pack", !t, "");
    free(t);
    CHECK("assets_exists sees pack files", assets_exists("minecraft", "textures/only_meta.png"), "");

    /* Locale: every copy merged bottom up, %d / %.1f rewritten to %s, the unicode check */
    i18n_load("en_us");
    CHECK("lang files merge (top overrides, lower keys kept)", !strcmp(i18n("gui.done"), "Done from Top") &&
          !strcmp(i18n("gui.cancel"), "Cancel from Old") && !strcmp(i18n("menu.quit"), "Quit Game"), "'%s' '%s'", i18n("gui.done"), i18n("gui.cancel"));
    CHECK("Locale PATTERN rewrites %d and %.1f", !strcmp(i18n("test.format"), "%s of %s and %2$s"), "'%s'", i18n("test.format"));
    CHECK("English is not a unicode locale", !i18n_is_unicode(), "");
    i18n_load("zz_zz");
    CHECK("en_us stays loaded under another language", !strcmp(i18n("gui.done"), "Done from Top"), "");
    CHECK("isUnicode when enough text is outside Latin-1", i18n_is_unicode() == 0, "one value among thousands");

    assets_set_active_packs(NULL, 0);
    i18n_load("en_us");
    CHECK("packs removed: default text again", !strcmp(i18n("gui.done"), "Done"), "'%s'", i18n("gui.done"));
}

/* ------------------------------------------------------------------ tutorial (net.minecraft.client.tutorial) */
static void tut_ticks(int n) { for (int i = 0; i < n; i++) tutorial_update(&g_game); }

static void test_tutorial(void) {
    static World fake_world;
    World *saved_world = g_game.world;
    g_game.world = &fake_world;
    P->game_type = 0;
    g_options.tutorial_step = TUTORIAL_MOVEMENT;
    tut_ticks(1);   /* Tutorial.reload creates the step */
    CHECK("the step comes from the option", tutorial_current_step() == TUTORIAL_MOVEMENT, "%d", tutorial_current_step());
    tut_ticks(99);
    CHECK("no movement toast before 100 ticks", toasts_queued_count() == 0, "%d", toasts_queued_count());
    tut_ticks(1);
    CHECK("the movement toast at 100 ticks", toasts_queued_count() == 1, "%d", toasts_queued_count());
    for (int i = 0; i < 41; i++) { tutorial_handle_movement(1, 0, 0, 0, 0); tut_ticks(1); }
    CHECK("41 ticks of movement do not finish the step alone", tutorial_current_step() == TUTORIAL_MOVEMENT, "%d", tutorial_current_step());
    for (int i = 0; i < 40; i++) { tutorial_handle_mouse(1, 0); tut_ticks(1); }
    CHECK("40 ticks of looking are not enough (> 40)", tutorial_current_step() == TUTORIAL_MOVEMENT, "");
    tutorial_handle_mouse(0, -2);
    tut_ticks(1);
    CHECK("movement + looking -> FIND_TREE in survival", tutorial_current_step() == TUTORIAL_FIND_TREE && g_options.tutorial_step == TUTORIAL_FIND_TREE,
          "%d", tutorial_current_step());
    /* FindTreeStep: a log stack of any metadata arriving in a slot */
    ItemStack birch = stack_make(17, 1, 2);
    tutorial_handle_set_slot(&birch);
    CHECK("SPacketSetSlot with a log -> CRAFT_PLANKS", tutorial_current_step() == TUTORIAL_CRAFT_PLANKS, "%d", tutorial_current_step());
    /* CraftPlanksStep first tick: oak planks (metadata 0) in the inventory finish it; spruce planks do not */
    P->main[0] = stack_make(5, 4, 1);
    tut_ticks(1);
    CHECK("spruce planks do not count for hasItemStack(PLANKS)", tutorial_current_step() == TUTORIAL_CRAFT_PLANKS, "");
    ItemStack spruce = stack_make(5, 4, 1);
    tutorial_handle_set_slot(&spruce);
    CHECK("but any planks in a SetSlot do", tutorial_current_step() == TUTORIAL_NONE && g_options.tutorial_step == TUTORIAL_NONE, "%d", tutorial_current_step());
    stack_free(&P->main[0]);
    memset(&P->main[0], 0, sizeof P->main[0]);
    /* PunchTreeStep: progress on a log, 1.0 moves on; non survival ends the tutorial */
    tutorial_handle_set_slot(&spruce);   /* NONE ignores slots */
    CHECK("the completed step ignores slots", tutorial_current_step() == TUTORIAL_NONE, "");
    tutorial_set_step(TUTORIAL_PUNCH_TREE);
    tut_ticks(2);
    CHECK("setStep(PUNCH_TREE)", tutorial_current_step() == TUTORIAL_PUNCH_TREE, "%d", tutorial_current_step());
    tutorial_on_hit_block(NULL, 0, 0, 0, BS_MAKE(1, 0), 0.5f);
    CHECK("hitting stone does nothing", tutorial_current_step() == TUTORIAL_PUNCH_TREE, "");
    tutorial_on_hit_block(NULL, 0, 0, 0, BS_MAKE(162, 0), 1.0f);
    CHECK("a broken acacia log -> OPEN_INVENTORY", tutorial_current_step() == TUTORIAL_OPEN_INVENTORY, "%d", tutorial_current_step());
    tutorial_open_inventory();
    CHECK("opening the inventory -> CRAFT_PLANKS", tutorial_current_step() == TUTORIAL_CRAFT_PLANKS, "");
    P->game_type = 1;
    tut_ticks(1);
    CHECK("creative ends the tutorial", tutorial_current_step() == TUTORIAL_NONE, "%d", tutorial_current_step());
    P->game_type = 0;
    g_game.world = saved_world;
}

/* ------------------------------------------------------------------ WorldInfo generator (worldgen domain, needs world.c) */
static void write_level(const char *dir, const char *gen_name, int version) {
    Nbt *root = nbt_new(TAG_COMPOUND, "");
    Nbt *d = nbt_add(root, nbt_new(TAG_COMPOUND, "Data"));
    nbt_set_string(d, "LevelName", "gen test");
    if (gen_name) nbt_set_string(d, "generatorName", gen_name);
    if (version >= 0) nbt_set_int(d, TAG_INT, "generatorVersion", version);
    char path[1200];
    snprintf(path, sizeof path, "%s/level.dat", dir);
    nbt_save_gzip(path, root);
    nbt_free(root);
}

static void test_world_type(const char *dir) {
    char w[1200];
    snprintf(w, sizeof w, "%s/gentype", dir);
    dir_create(w);
    static const struct { const char *name; int version; const char *want; } T[] = {
        {"default", 1, "default"}, {"default", 0, "default_1_1"}, {"default", -1, "default_1_1"}, {"DEFAULT", 1, "default"},
        {"FLAT", 0, "flat"}, {"largebiomes", 0, "largeBiomes"}, {"nonsense", 1, "default"}, {NULL, -1, "default"},
    };
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) {
        write_level(w, T[i].name, T[i].version);
        WorldInfo info;
        int ok = world_load_info(w, &info);
        char what[96];
        snprintf(what, sizeof what, "WorldType.byName(%s) version %d", T[i].name ? T[i].name : "(none)", T[i].version);
        CHECK(what, ok && !strcmp(info.generator_name, T[i].want), "'%s'", ok ? info.generator_name : "?");
        if (ok) nbt_free(info.raw);
    }
    char path[1200];
    snprintf(path, sizeof path, "%s/level.dat", w);
    remove(path);
}

/* ------------------------------------------------------------------ toasts */
static void test_toasts(void) {
    toasts_clear();
    toasts_system(SYSTEM_TOAST_NARRATOR_TOGGLE, "Narrator Disabled", "Not available");
    toasts_system(SYSTEM_TOAST_NARRATOR_TOGGLE, "Narrator Disabled", "Not available");
    CHECK("SystemToast.addOrUpdate keeps one toast per type", toasts_queued_count() == 1, "%d", toasts_queued_count());
    int id = toasts_add_tutorial(TOAST_ICON_TREE, "Find a tree", NULL, 0);
    CHECK("TutorialToast queued with a handle", id > 0 && toasts_tutorial_visible(id) && toasts_queued_count() == 2, "%d", id);
    narrator_announce_mode(0);
    CHECK("narrator without text-to-speech: the toggle toast is updated, not added", toasts_queued_count() == 2 && !narrator_active(), "");
    toasts_clear();
    CHECK("GuiToast.clear", !toasts_tutorial_visible(id) && toasts_queued_count() == 0, "");
}


/* ------------------------------------------------------------------ client sweep: text fields, key bindings, textures */
/* GuiTextField.writeText / setMaxStringLength count String.length() (UTF-16 units), not UTF-8 bytes. A chat field
 * (256) holding 200 Cyrillic letters (400 bytes) took the old tab completer's byte count past the limit and its
 * "room" went negative (a huge memmove). */
static void test_textfield_utf16(void) {
    static TextField t;
    textfield_init(&t, 0, 0, 100, 20, 256);
    char buf[1200] = "";
    for (int i = 0; i < 200; i++) strcat(buf, "\xD0\xB6");   /* U+0436 */
    textfield_set(&t, buf);
    CHECK("setText: 200 two-byte letters fit in 256 units", strlen(t.text) == 400 && text_u16_units(t.text, 400) == 200,
          "%d bytes %d units", (int)strlen(t.text), text_u16_units(t.text, (int)strlen(t.text)));
    char add[300] = "";
    for (int i = 0; i < 64; i++) strcat(add, "\xD1\x8F");   /* 64 more letters: only 56 fit */
    textfield_write(&t, add);
    int units = text_u16_units(t.text, (int)strlen(t.text));
    CHECK("writeText stops at the 256th unit", units == 256 && strlen(t.text) == 512, "%d units %d bytes", units, (int)strlen(t.text));
    textfield_write(&t, "x");
    CHECK("writeText at the limit adds nothing", text_u16_units(t.text, (int)strlen(t.text)) == 256, "");
    /* a supplementary character is two units and is not split */
    textfield_init(&t, 0, 0, 100, 20, 3);
    textfield_write(&t, "ab\xF0\x9F\x98\x80");
    CHECK("writeText never splits a surrogate pair", !strcmp(t.text, "ab"), "'%s'", t.text);
    textfield_write(&t, "\xC2\xA7" "c");   /* the section sign is filtered (ChatAllowedCharacters) */
    CHECK("writeText filters the section sign", !strcmp(t.text, "abc"), "'%s'", t.text);
    char cut[8];
    utf8_copy(cut, sizeof cut, "abcde\xD0\xB6");   /* 7 bytes into 8: whole */
    CHECK("utf8_copy keeps a sequence that fits", !strcmp(cut, "abcde\xD0\xB6"), "'%s'", cut);
    utf8_copy(cut, 7, "abcde\xD0\xB6");             /* 6 bytes of room: the letter would be cut, so it goes */
    CHECK("utf8_copy never ends inside a sequence", !strcmp(cut, "abcde"), "'%s'", cut);
}

/* KeyBinding.HASH: vanilla's IntHashMap keeps one binding per key code, the last resetKeyBindingArrayAndHash put
 * (KEYBIND_ARRAY's HashMap order, from java.util.HashMap on the 33 descriptions: key.playerlist, key.swapHands,
 * key.sneak, key.hotbar.8, key.hotbar.7, ... key.inventory, key.jump, key.drop); Forge's KeyBindingMap gives the
 * press to the first active one and the state to all */
static void test_key_conflicts(void) {
    Options o;
    options_defaults(&o);
    int saved_forge = g_keys_forge, saved_gui = g_keys_in_gui;
    g_keys_forge = 0;
    g_keys_in_gui = 0;
    for (int i = 0; i < o.key_count; i++) o.keys[i].code = KEY_F12;   /* every binding on one key */
    CHECK("vanilla: the last of KEYBIND_ARRAY's order (key.drop) gets it", keys_press_target(&o, KEY_F12) == KB_DROP,
          "%d", keys_press_target(&o, KEY_F12));
    g_keys_forge = 1;
    CHECK("Forge: the first active (key.playerlist) gets it", keys_press_target(&o, KEY_F12) == KB_PLAYERLIST,
          "%d", keys_press_target(&o, KEY_F12));
    g_keys_in_gui = 1;   /* playerlist and swapHands are IN_GAME: with a screen open sneak is IN_GAME too, hotbar.8 not */
    CHECK("Forge in a GUI: the first UNIVERSAL one (key.hotbar.8)", keys_press_target(&o, KEY_F12) == KB_HOTBAR_8,
          "%d", keys_press_target(&o, KEY_F12));
    g_keys_in_gui = 0;
    options_defaults(&o);
    o.keys[KB_HOTBAR_7].code = KEY_Q;   /* Q: drop, hotbar.7 */
    g_keys_forge = 0;
    keys_set_state(&o, KEY_Q, 1);
    keys_on_press(&o, KEY_Q);
    CHECK("vanilla: drop and hotbar.7 on Q - only key.drop is pressed", o.keys[KB_DROP].pressed && o.keys[KB_DROP].press_time == 1 &&
          !o.keys[KB_HOTBAR_7].pressed && o.keys[KB_HOTBAR_7].press_time == 0, "drop %d/%d hotbar7 %d/%d",
          o.keys[KB_DROP].pressed, o.keys[KB_DROP].press_time, o.keys[KB_HOTBAR_7].pressed, o.keys[KB_HOTBAR_7].press_time);
    keys_unpress_all(&o);
    g_keys_forge = 1;
    keys_set_state(&o, KEY_Q, 1);
    keys_on_press(&o, KEY_Q);
    CHECK("Forge: both held, the press to hotbar.7 (before drop)", o.keys[KB_DROP].pressed && o.keys[KB_HOTBAR_7].pressed &&
          o.keys[KB_HOTBAR_7].press_time == 1 && o.keys[KB_DROP].press_time == 0, "drop %d/%d hotbar7 %d/%d",
          o.keys[KB_DROP].pressed, o.keys[KB_DROP].press_time, o.keys[KB_HOTBAR_7].pressed, o.keys[KB_HOTBAR_7].press_time);
    options_defaults(&o);
    g_keys_forge = 0;
    keys_on_press(&o, KEY_W);
    CHECK("an unshared key still reaches its binding", o.keys[KB_FORWARD].press_time == 1, "");
    g_keys_forge = saved_forge;
    g_keys_in_gui = saved_gui;
}

/* TextureManager.loadTexture: a missing texture is MISSING_TEXTURE stored under its location, one entry per location;
 * a path of any length is kept whole (mods_draw.c builds them up to 320 bytes) */
static void test_texture_cache(void) {
    const Texture *a = tex_get("textures/sc_test/missing_one.png"), *a2 = tex_get("textures/sc_test/missing_one.png");
    const Texture *b = tex_get("textures/sc_test/missing_two.png");
    CHECK("a missing texture is cached under its location", a == a2 && a != b && a->w == 16 && a->h == 16, "%p %p %p", (void *)a, (void *)a2, (void *)b);
    char longp[300];
    snprintf(longp, sizeof longp, "dynamic/%0200d_long_name", 7);
    uint8_t px[2 * 2 * 4] = {0};
    tex_set_pixels(longp, px, 2, 2);
    const Texture *l = tex_get(longp);
    CHECK("a 200+ byte path is found again", l && l->w == 2 && l->h == 2, "w %d", l ? l->w : -1);
    tex_set_pixels(longp, px, 2, 2);
    CHECK("and set again in place", tex_get(longp) == l, "");
    uint32_t c = (uint32_t)tex_anaglyph_color(0x80FF8040u);
    CHECK("TextureUtil.anaglyphColor", c == (0x80000000u | (255u * 30 + 128 * 59 + 64 * 11) / 100 << 16 |
                                             (255u * 30 + 128 * 70) / 100 << 8 | (255u * 30 + 64 * 70) / 100), "%08X", c);
}

/* [forgegui4] GuiChat.mouseClicked returns before super.mouseClicked when it handled the chat component under the
 * pointer: the loop over buttonList does not run, so no mod's button under it is pressed (the Forge layer is not asked
 * for its mods' buttons, GSE_MOD_PRESS - nor are the Lua mods'); a press off the components runs the loop */
static int chat_mod_presses;
static int chat_screen_hook(Game *g, int what, int a, int b, int c, float partial) {
    (void)g; (void)a; (void)b; (void)c; (void)partial;
    if (what == GSE_MOD_PRESS) chat_mod_presses++;
    return 0;
}

static void test_chat_component_press(void) {
    Game *g = &g_game;
    Screen *was = g->screen;
    int (*hook)(Game *, int, int, int, int, float) = g_forge_screen_event_hook;
    NetTextEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.start = 0;
    ev.end = 8;
    ev.click = NET_CLICK_SUGGEST_COMMAND;
    snprintf(ev.value, sizeof ev.value, "/chatcmd");
    g_forge_screen_event_hook = chat_screen_hook;
    Screen *s = screen_chat("");
    g->screen = s;
    game_resize(g, 640, 480);
    chat_add_events("clickme!", &ev, 1);
    game_chat(g, "%s", "clickme!");
    int sf = g->scale_factor;
    /* GuiNewChat.getChatComponent: Mouse.getX / sf - 2, (Mouse.getY from the bottom) / sf - 40 into the newest line */
    plat_set_mouse(4 * sf, g->display_height - 1 - 42 * sf);
    chat_mod_presses = 0;
    game_screen_mouse_down(g, 2, s->height - 42, MOUSE_LEFT);
    const TextField *tf = (const TextField *)s->data;   /* ChatData's first member */
    CHECK("chat: a component's click handled", !strcmp(tf->text, "/chatcmd"), "'%s'", tf->text);
    CHECK("chat: no mod's button pressed past a handled component", chat_mod_presses == 0, "%d", chat_mod_presses);
    plat_set_mouse(4 * sf, 0);
    game_screen_mouse_down(g, 2, 2, MOUSE_LEFT);
    CHECK("chat: the mods' buttons asked for a press off the components", chat_mod_presses == 1, "%d", chat_mod_presses);
    s->cls->close(s, g);
    free(s);
    g->screen = was;
    g_forge_screen_event_hook = hook;
}

/* [forgegui5] the press order of vanilla's / Forge's mouseClicked. A hook in the Forge layer's place records the
 * GuiScreenEvents of the presses: each ActionPerformedEvent.Pre with the screen it is for (game.h
 * screen_event_screen: the old one, once an action replaced it, as Forge's loop goes on over the old screen object)
 * and each Post, GSE_CLOSE's keep flag, and - at the loop's GSE_MOD_PRESS - a field's focus then */
static int po_pres, po_old_pres, po_posts, po_close_keep, po_mod_presses, po_focus_in_loop;
static unsigned po_pre_serial[8];
static const Screen *po_pre_screen[8];
static const TextField *po_field;
static int press_order_hook(Game *g, int what, int a, int b, int c, float partial) {
    (void)g; (void)b; (void)c; (void)partial;
    if (what == GSE_ACTION_PRE && po_pres < 8) {
        po_pre_serial[po_pres] = (unsigned)a;
        po_pre_screen[po_pres] = screen_event_screen();
        po_old_pres += screen_event_old();
        po_pres++;
    }
    if (what == GSE_ACTION_POST) po_posts++;
    if (what == GSE_CLOSE) po_close_keep += a;
    if (what == GSE_MOD_PRESS) { po_mod_presses++; if (po_field) po_focus_in_loop = po_field->focused; }
    return 0;
}
static void po_reset(void) {
    po_pres = po_old_pres = po_posts = po_close_keep = po_mod_presses = 0;
    po_focus_in_loop = -1;
}

/* the screen's buttonList as the mods see it; the place of the one of id `id` (-1 none) */
static int po_find(const ScreenButton *sb, int n, int id) {
    for (int i = 0; i < n; i++) if (sb[i].id == id) return i;
    return -1;
}

/* GuiVideoSettings.initGui: in normal mode the bottom row is vanilla's one 200-wide Done at height - 27; SlopCraft's
 * own settings are the Config of the Mods screen's "SlopCraft" entry, picked when that screen is come back to */
static void test_video_settings_vanilla(void) {
    Game *g = &g_game;
    Screen *was = g->screen;
    ScreenButton sb[MAX_SCREEN_BUTTONS];
    Screen *s = screen_video_settings_back(NULL);
    g->screen = s;
    game_resize(g, 640, 480);
    int n = screen_buttons_get(s, sb, MAX_SCREEN_BUTTONS);
    CHECK("video settings: Done alone, 200 wide, centred", n == 1 && sb[0].id == 200 && sb[0].w == 200 &&
          sb[0].x == s->width / 2 - 100 && sb[0].y == s->height - 27, "%d buttons, first id %d at %d,%d %d wide", n,
          n ? sb[0].id : -1, n ? sb[0].x : 0, n ? sb[0].y : 0, n ? sb[0].w : 0);
    s->cls->close(s, g);
    free(s);
    s = screen_mod_list_back();
    g->screen = s;
    game_resize(g, 640, 480);
    n = screen_buttons_get(s, sb, MAX_SCREEN_BUTTONS);
    int config = po_find(sb, n, 20);
    CHECK("mods screen: SlopCraft's entry picked, its Config enabled", config >= 0 && sb[config].visible && sb[config].enabled,
          "config button %d", config);
    s->cls->close(s, g);
    free(s);
    g->screen = was;
}

static void test_book_buttons(void) {
    Game *g = &g_game;
    Screen *was = g->screen;
    ScreenButton sb[MAX_SCREEN_BUTTONS];
    stack_free(&P->main[P->current_item]);
    P->main[P->current_item] = stack_make(ITEM_WRITABLE_BOOK, 1, 0);
    Screen *s = screen_book(P, 0, 1);
    g->screen = s;
    game_resize(g, 640, 480);
    int n = screen_buttons_get(s, sb, MAX_SCREEN_BUTTONS);
    /* GuiScreenBook.initGui: sign 3, done 0, finalize 5, cancel 4, then the NextPageButtons 1 and 2 (23 x 13);
     * updateButtons: page 0 of an unsigned book - next shown (a page can be added), previous not */
    int ids_ok = n == 6 && sb[0].id == 3 && sb[1].id == 0 && sb[2].id == 5 && sb[3].id == 4 && sb[4].id == 1 && sb[5].id == 2;
    CHECK("book: buttonList is sign, done, finalize, cancel, next, previous", ids_ok, "%d buttons, ids %d %d %d %d %d %d", n,
          sb[0].id, sb[1].id, sb[2].id, sb[3].id, sb[4].id, sb[5].id);
    if (!ids_ok) { s->cls->close(s, g); free(s); g->screen = was; return; }
    int wo = (s->width - 192) / 2;
    CHECK("book: the page buttons at vanilla's places and size", sb[4].x == wo + 120 && sb[4].y == 156 && sb[4].w == 23 && sb[4].h == 13 &&
          sb[5].x == wo + 38 && sb[5].y == 156, "next %d,%d %dx%d prev %d,%d", sb[4].x, sb[4].y, sb[4].w, sb[4].h, sb[5].x, sb[5].y);
    CHECK("book: updateButtons' visibility (sign, done, next shown)", sb[0].visible && sb[1].visible && !sb[2].visible && !sb[3].visible &&
          sb[4].visible && !sb[5].visible, "%d %d %d %d %d %d", sb[0].visible, sb[1].visible, sb[2].visible, sb[3].visible, sb[4].visible, sb[5].visible);
    /* the next page button pressed through the common loop: its Pre, actionPerformed (a page added, turned to),
     * Post; then the previous page button shows */
    unsigned next_serial = sb[4].serial;
    po_reset();
    game_screen_mouse_down(g, sb[4].x + 3, sb[4].y + 3, MOUSE_LEFT);
    n = screen_buttons_get(s, sb, MAX_SCREEN_BUTTONS);
    CHECK("book: next page's ActionPerformedEvent Pre and Post", po_pres == 1 && po_pre_serial[0] == next_serial && po_posts == 1,
          "%d pre (serial %u, want %u), %d post", po_pres, po_pre_serial[0], next_serial, po_posts);
    CHECK("book: the page turned (previous now shown)", n == 6 && sb[5].visible, "previous visible %d", sb[5].visible);
    /* a mod moves the previous page button over the next one: one press, both in the list's order - next (to page 2,
     * a third page added) then previous (back to page 1), as vanilla's loop does */
    sb[5].x = sb[4].x; sb[5].y = sb[4].y;
    screen_buttons_set(s, sb, n);
    po_reset();
    game_screen_mouse_down(g, sb[4].x + 3, sb[4].y + 3, MOUSE_LEFT);
    CHECK("book: a press on two page buttons acts on both, in order", po_pres == 2 && po_posts == 2, "%d pre, %d post", po_pres, po_posts);
    /* Sign, a title, Cancel - then Sign again: vanilla's loop finds Finalize (now shown and enabled, after Sign in
     * the list) under the same press and signs the book */
    n = screen_buttons_get(s, sb, MAX_SCREEN_BUTTONS);
    int si = po_find(sb, n, 3);
    game_screen_mouse_down(g, sb[si].x + 3, sb[si].y + 3, MOUSE_LEFT);
    s->cls->key(s, g, 0, 'T');
    n = screen_buttons_get(s, sb, MAX_SCREEN_BUTTONS);
    int ci = po_find(sb, n, 4), fi = po_find(sb, n, 5);
    CHECK("book: signing shows finalize (enabled with a title) and cancel", fi >= 0 && ci >= 0 && sb[fi].visible && sb[fi].enabled &&
          sb[ci].visible && !sb[po_find(sb, n, 3)].visible, "finalize %d/%d cancel %d", fi >= 0 && sb[fi].visible, fi >= 0 && sb[fi].enabled,
          ci >= 0 && sb[ci].visible);
    game_screen_mouse_down(g, sb[ci].x + 3, sb[ci].y + 3, MOUSE_LEFT);
    po_reset();
    game_screen_mouse_down(g, sb[si].x + 3, sb[si].y + 3, MOUSE_LEFT);
    CHECK("book: Sign then Finalize under one press - the book signed", P->main[P->current_item].id == ITEM_WRITTEN_BOOK,
          "item %d", P->main[P->current_item].id);
    CHECK("book: ... the screen closed, freed once the press was over (Finalize's Post not posted)", g->screen != s && po_pres == 2 &&
          po_posts == 1 && po_close_keep == 1, "%d pre, %d post, keep %d", po_pres, po_posts, po_close_keep);
    if (g->screen && g->screen != was) { Screen *t = g->screen; g->screen = NULL; if (t->cls->closed) t->cls->closed(t, g); t->cls->close(t, g); free(t); }
    else if (g->screen == s) { s->cls->close(s, g); free(s); }
    stack_free(&P->main[P->current_item]);
    g->screen = was;
}

/* GuiScreenBook on a signed book: the page's components (splitText(component, 116, font, true, true)), a click on one
 * (handleComponentClick: CHANGE_PAGE, RUN_COMMAND) returning before super.mouseClicked, and the hover's event */
static void test_book_components(void) {
    static const char *const PAGES[2] = {
        "[\"\",{\"text\":\"Two\",\"clickEvent\":{\"action\":\"change_page\",\"value\":\"2\"}},"
        "{\"text\":\" hover\",\"hoverEvent\":{\"action\":\"show_text\",\"value\":{\"text\":\"Tip\",\"color\":\"red\"}}}]",
        "[\"\",{\"text\":\"Run it\",\"clickEvent\":{\"action\":\"run_command\",\"value\":\"book says hi\"}},"
        "{\"text\":\" Nine\",\"clickEvent\":{\"action\":\"change_page\",\"value\":\"9\"}},"
        "{\"text\":\" alpha bravo charlie delta echo foxtrot golf hotel india juliet kilo lima\"}]"};
    Game *g = &g_game;
    Screen *was = g->screen;
    World *old_world = g->world, *w = calloc(1, sizeof *w);
    w->is_remote = 1;
    g->world = w;   /* displayGuiScreen(null) back to the game, not the main menu */
    ScreenButton sb[MAX_SCREEN_BUTTONS];
    stack_free(&P->main[P->current_item]);
    ItemStack book = stack_make(ITEM_WRITTEN_BOOK, 1, 0);
    book.tag = nbt_new(TAG_COMPOUND, "tag");
    nbt_set_string(book.tag, "title", "Links");
    nbt_set_string(book.tag, "author", "Tester");
    Nbt *l = nbt_new(TAG_LIST, "pages");
    l->list_type = TAG_STRING;
    for (int i = 0; i < 2; i++) {
        Nbt *pg = nbt_new(TAG_STRING, NULL);
        free(pg->str);
        pg->str = xstrdup(PAGES[i]);
        nbt_add(l, pg);
    }
    nbt_add(book.tag, l);
    P->main[P->current_item] = book;
    Screen *s = screen_book(P, 0, 0);
    g->screen = s;
    game_resize(g, 640, 480);
    const NetTextEvent *ev = NULL;
    int x0 = (s->width - 192) / 2 + 36, y0 = 34;
    CHECK("book: no component before drawScreen cached the page", book_component_at(s, x0 + 2, y0 + 2, &ev) == NULL, "-");
    book_cache(s, g);
    const char *t = book_component_at(s, x0 + 2, y0 + 2, &ev);
    CHECK("book: getClickedComponentAt finds the CHANGE_PAGE component", t && !strcmp(t, "Two") && ev && ev->click == NET_CLICK_CHANGE_PAGE &&
          !strcmp(ev->value, "2"), "'%s' click %d", t ? t : "(none)", ev ? ev->click : -1);
    t = book_component_at(s, x0 + font_width("Two") + 2, y0 + 2, &ev);
    CHECK("book: the hover component's show_text found", t && !strcmp(t, " hover") && ev && ev->hover_action == NET_HOVER_TEXT &&
          strstr(ev->hover, "Tip") != NULL, "'%s' hover %d '%s'", t ? t : "(none)", ev ? ev->hover_action : -1, ev ? ev->hover : "");
    CHECK("book: nothing past the line's components", book_component_at(s, x0 + 110, y0 + 2, &ev) == NULL, "-");
    /* the CHANGE_PAGE component pressed: page 2, the previous page button shown, no button of the list pressed */
    po_reset();
    game_screen_mouse_down(g, x0 + 2, y0 + 2, MOUSE_LEFT);
    int n = screen_buttons_get(s, sb, MAX_SCREEN_BUTTONS), prev = po_find(sb, n, 2);
    book_cache(s, g);
    t = book_component_at(s, x0 + 2, y0 + 2, &ev);
    CHECK("book: CHANGE_PAGE turned to page 2", t && !strcmp(t, "Run it") && prev >= 0 && sb[prev].visible, "'%s' previous %d",
          t ? t : "(none)", prev >= 0 && sb[prev].visible);
    CHECK("book: ... a used click returns before super.mouseClicked (no mod's button pressed)", po_mod_presses == 0 && po_pres == 0,
          "%d loops, %d pre", po_mod_presses, po_pres);
    /* splitText's trimSpace: the space a line was cut at is not at the start of the next */
    const char *l2 = book_component_at(s, x0 + 1, y0 + FONT_HEIGHT + 2, &ev);
    CHECK("book: a long component wraps, the next line without the space it was cut at", l2 && l2[0] != ' ' && strlen(l2) > 3,
          "'%s'", l2 ? l2 : "(none)");
    /* CHANGE_PAGE to a page the book does not have: not used, so the press goes on to super.mouseClicked */
    po_reset();
    game_screen_mouse_down(g, x0 + font_width("Run it") + 3, y0 + 2, MOUSE_LEFT);
    t = book_component_at(s, x0 + 2, y0 + 2, &ev);
    CHECK("book: CHANGE_PAGE to page 9 of 2 not used (the buttons' loop runs)", po_mod_presses == 1 && t && !strcmp(t, "Run it"),
          "%d loops, '%s'", po_mod_presses, t ? t : "(none)");
    /* RUN_COMMAND: sent as chat, then the book closed - freed once the press is over */
    int chats = g->chat_count;
    po_reset();
    game_screen_mouse_down(g, x0 + 2, y0 + 2, MOUSE_LEFT);
    CHECK("book: RUN_COMMAND sends its value as chat", g->chat_count == chats + 1 && strstr(g->chat[g->chat_count - 1].text, "book says hi"),
          "%d -> %d '%s'", chats, g->chat_count, g->chat_count ? g->chat[g->chat_count - 1].text : "");
    CHECK("book: ... and closes the book (no mod's button pressed)", g->screen != s && po_mod_presses == 0, "screen %s, %d loops",
          g->screen ? g->screen->cls->name : "(none)", po_mod_presses);
    if (g->screen == s) { g->screen = NULL; s->cls->close(s, g); free(s); }
    else if (g->screen && g->screen != was) { Screen *o = g->screen; g->screen = NULL; if (o->cls->closed) o->cls->closed(o, g); o->cls->close(o, g); free(o); }
    stack_free(&P->main[P->current_item]);
    g->screen = was;
    g->world = old_world;
    free(w->entities);
    free(w);
}

/* GuiInventory.handleMouseClick -> GuiRecipeBook.slotClicked: the ghost recipe goes for a click on a slot numbered up
 * to 9 only - not for a press on no slot, nor on a slot past 9 */
static void test_ghost_recipe_slot_click(void) {
    Game *g = &g_game;
    Screen *was = g->screen;
    World *old_world = g->world, *w = calloc(1, sizeof *w);
    g->world = w;
    Screen *s = screen_inventory();
    g->screen = s;
    game_resize(g, 640, 480);
    ContainerScreen *cs = s->data;
    recipe_book_server_ghost(1);
    CHECK("recipe book: a ghost recipe set", recipe_book_ghost() == 1, "%d", recipe_book_ghost());
    /* a press inside the window on no slot (GuiContainer.mouseClicked: no handleMouseClick) */
    game_screen_mouse_down(g, cs->left + 3, cs->top + 3, MOUSE_LEFT);
    CHECK("recipe book: a press on no slot keeps the ghost recipe", recipe_book_ghost() == 1, "%d", recipe_book_ghost());
    cs->handle_click(cs, g, 20, 0, CT_PICKUP);   /* a main inventory slot */
    CHECK("recipe book: a click on slot 20 keeps it", recipe_book_ghost() == 1, "%d", recipe_book_ghost());
    cs->handle_click(cs, g, -999, 0, CT_PICKUP);   /* outside the window: slot null */
    CHECK("recipe book: a click outside the window keeps it", recipe_book_ghost() == 1, "%d", recipe_book_ghost());
    cs->handle_click(cs, g, 3, 0, CT_PICKUP);   /* the crafting grid */
    CHECK("recipe book: a click on grid slot 3 drops it", recipe_book_ghost() == -1, "%d", recipe_book_ghost());
    g->screen = NULL;
    if (s->cls->closed) s->cls->closed(s, g);
    s->cls->close(s, g);
    free(s);
    g->screen = was;
    g->world = old_world;
    free(w->entities);
    free(w);
}

/* GuiCreateWorld's data up to its fields and game mode (gui_menus.c CreateWorldData) */
typedef struct { ButtonList buttons; TextField name_field, seed_field; char save_dir[256]; char game_mode[16]; } CwPrefix;

static void test_press_over_field(void) {
    Game *g = &g_game;
    Screen *was = g->screen;
    ScreenButton sb[MAX_SCREEN_BUTTONS];
    Screen *s = screen_create_world();
    CwPrefix *d = s->data;
    g->screen = s;
    game_resize(g, 640, 480);
    int n = screen_buttons_get(s, sb, MAX_SCREEN_BUTTONS);
    int mode = po_find(sb, n, 2), cancel = po_find(sb, n, 1);
    CHECK("create world: Game Mode and Cancel in the list", mode >= 0 && cancel >= 0 && cancel < mode, "mode %d cancel %d", mode, cancel);
    if (mode < 0 || cancel < 0) { s->cls->close(s, g); free(s); g->screen = was; return; }
    /* a mod moves Game Mode over the world name field: one press both cycles the mode and focuses the field, as
     * vanilla's super.mouseClicked then worldNameField.mouseClicked */
    int fx = d->name_field.x + 4, fy = d->name_field.y + 4;
    sb[mode].x = d->name_field.x; sb[mode].y = d->name_field.y;
    screen_buttons_set(s, sb, n);
    d->name_field.focused = 0;
    po_reset();
    po_field = &d->name_field;
    game_screen_mouse_down(g, fx, fy, MOUSE_LEFT);
    CHECK("create world: a press on a button over the field - the action", !strcmp(d->game_mode, "hardcore"), "'%s'", d->game_mode);
    CHECK("create world: ... and the field's click after the loop (focus)", d->name_field.focused && po_focus_in_loop == 0,
          "focused %d, in the loop %d", d->name_field.focused, po_focus_in_loop);
    /* Cancel moved there too (before Game Mode in the list): its action puts GuiWorldSelection up; the loop goes on
     * over the old screen object - Game Mode's Pre for the old screen, its action on the old data, no Post - and its
     * field still takes the press; the old screen is freed once the press is over */
    n = screen_buttons_get(s, sb, MAX_SCREEN_BUTTONS);
    sb[cancel].x = d->name_field.x; sb[cancel].y = d->name_field.y;
    screen_buttons_set(s, sb, n);
    d->name_field.focused = 0;
    po_reset();
    game_screen_mouse_down(g, fx, fy, MOUSE_LEFT);
    CHECK("create world: Cancel put the world list up", g->screen && g->screen != s && !strcmp(g->screen->cls->name, "GuiWorldSelection"),
          "%s", g->screen ? g->screen->cls->name : "(none)");
    CHECK("create world: the loop went on over the old screen (Pre for it, old, no Post)", po_pres == 2 && po_pre_screen[0] == s &&
          po_pre_screen[1] == s && po_old_pres == 1 && po_posts == 0 && po_close_keep == 1,
          "%d pre (old %d), %d post, keep %d", po_pres, po_old_pres, po_posts, po_close_keep);
    CHECK("create world: the old screen's Game Mode acted, its field took the press", !strcmp(d->game_mode, "creative") &&
          d->name_field.focused, "'%s' focused %d", d->game_mode, d->name_field.focused);
    po_field = NULL;
    if (g->screen && g->screen != s) { Screen *t = g->screen; g->screen = NULL; if (t->cls->closed) t->cls->closed(t, g); t->cls->close(t, g); free(t); }
    g->screen = was;
}

/* GuiRepair.mouseClicked: super.mouseClicked (GuiContainer's: the loop, the slots) before nameField.mouseClicked - on
 * the GuiRepair net_gui.c opens over the server's anvil window (SPacketOpenWindow "minecraft:anvil"; single player
 * is such a window too), with the connection in play over a pipe nobody answers */
static void test_anvil_field_order(void) {
    Game *g = &g_game;
    Screen *was = g->screen;
    World *old_world = g->world, *w = calloc(1, sizeof *w);
    w->is_remote = 1;
    g->world = w;
    NetPipe *pipe = net_pipe_new();
    NetConn srv;
    memset(&srv, 0, sizeof srv);
    net_conn_init_pipe(&g_net.conn, pipe, 0);
    net_conn_init_pipe(&srv, pipe, 1);
    NetState old_state = g_net.state;
    Game *old_net_game = g_net.game;
    int old_window = g_net.window_id;
    g_net.state = NET_PLAY;
    g_net.game = g;
    g_net.window_id = 7;
    if (!net_container_screen_factory) net_gui_init();
    Screen *s = net_container_screen_factory(g, 7, "minecraft:anvil", "Repair & Name", 3);
    CHECK("anvil: the server window's GuiRepair made", s != NULL && !strcmp(s->cls->name, "GuiRepair"), "%s",
          s ? s->cls->name : "(none)");
    if (s) {
        g->screen = s;
        game_resize(g, 640, 480);
        TextField *field = net_gui_anvil_field();
        field->focused = 0;
        po_reset();
        po_field = field;
        game_screen_mouse_down(g, field->x + 4, field->y + 4, MOUSE_LEFT);
        CHECK("anvil: the loop ran before the name field took the press", po_mod_presses == 1 && po_focus_in_loop == 0 && field->focused,
              "%d loops, focus in it %d, after %d", po_mod_presses, po_focus_in_loop, field->focused);
        po_field = NULL;
        g->screen = NULL;
        s->cls->close(s, g);   /* CPacketCloseWindow into the pipe */
        free(s);
    }
    g_net.close_suppress = 0;
    g_net.window_id = old_window;
    g_net.game = old_net_game;
    g_net.state = old_state;
    net_conn_close(&g_net.conn);
    net_conn_close(&srv);
    memset(&g_net.conn, 0, sizeof g_net.conn);
    g->screen = was;
    g->world = old_world;
    free(w->entities);
    free(w);
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    const char *root = argc > 1 ? argv[1] : "..";
    blocks_init();
    item_init();
    if (!assets_init(root)) { fprintf(stderr, "assets_init(%s) failed\n", root); return 1; }
    entity_types_init();
    font_init(0);
    P = calloc(1, sizeof *P);
    g_game.player = P;
    test_font();
    test_bidi(root);
    test_add_server_filter(root);
    test_slot_click();
    test_creative_screen();
    test_misc();
    crafting_init();
    test_spectator();
    test_lan();
    test_credits();
    test_subtitles_and_pop();
    test_recipe_lists();
    {   /* options.txt, resource packs and the tutorial write into a scratch game directory under build/ */
        char dir[1100];
        snprintf(dir, sizeof dir, "%s/build/tmp_test_gui", root);
        dir_create(dir);
        snprintf(g_game.game_dir, sizeof g_game.game_dir, "%s", dir);
        options_defaults(&g_options);
        test_options(dir);
        test_resource_packs(dir);
        test_tutorial();
        test_toasts();
        test_world_type(dir);
        test_textfield_utf16();
        test_key_conflicts();
        test_texture_cache();
        test_chat_component_press();
        test_ghost_recipe_slot_click();
        {
            int (*hook)(Game *, int, int, int, int, float) = g_forge_screen_event_hook;
            g_forge_screen_event_hook = press_order_hook;
            test_video_settings_vanilla();
            test_book_buttons();
            test_book_components();
            test_press_over_field();
            test_anvil_field_order();
            g_forge_screen_event_hook = hook;
        }
    }
    printf("%d passed, %d failed\n", passes, fails);
    return fails ? 1 : 0;
}
