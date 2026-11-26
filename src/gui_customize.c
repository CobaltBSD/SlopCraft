/* gui_customize.c - the world generator editors reached from GuiCreateWorld's "Customize" button:
 *   GuiCreateFlatWorld + GuiFlatPresets  (superflat, generatorOptions is the FlatGeneratorInfo string)
 *   GuiCustomizeWorldScreen + GuiScreenCustomizePresets (world type "customized", generatorOptions is the
 *   ChunkGeneratorSettings.Factory JSON that gen_overworld.c's gen_settings_parse reads back).
 *
 * The screens edit a module-local copy of the generator options and hand it back to GuiCreateWorld through
 * gui_create_world_set_options() (gui_menus.c) because screens are freed when they are replaced. */
#include "gui_screens.h"
#include "gen_biome.h"
#include "textures.h"
#include <stdlib.h>
#include <string.h>

#define STR_ESCAPE "\xC2\xA7"

/* ================================================================== FlatGeneratorInfo
 * FlatGeneratorInfo.createFlatGeneratorFromString / toString. gen_flat.c parses the same string for the generator
 * itself but keeps its parser private, so the editor has its own copy of the version 3 syntax. */
#define FLAT_MAX_LAYERS 64
#define FLAT_MAX_FEATURES 12

typedef struct { int count; int block, meta; } FlatLayerInfo;

typedef struct {
    FlatLayerInfo layers[FLAT_MAX_LAYERS];   /* index 0 = bottom (as in FlatGeneratorInfo.getFlatLayers) */
    int layer_count;
    int biome;
    char features[FLAT_MAX_FEATURES][64];    /* "village" or "village(size=1)" */
    int feature_count;
} FlatGenInfo;

static const char *flat_block_name(int id) {
    const Block *b = block_by_id(id);
    return b ? b->name : "air";
}

static void flat_set_default(FlatGenInfo *f) {
    memset(f, 0, sizeof *f);
    f->layer_count = 3;
    f->layers[0].count = 1; f->layers[0].block = B_BEDROCK;
    f->layers[1].count = 2; f->layers[1].block = B_DIRT;
    f->layers[2].count = 1; f->layers[2].block = B_GRASS;
    f->biome = 1;
    snprintf(f->features[f->feature_count++], 64, "village");
}

/* FlatLayerInfo "count*name:meta" (version 3) */
static int flat_parse_layer(const char *spec, FlatLayerInfo *out) {
    char buf[128];
    snprintf(buf, sizeof buf, "%s", spec);
    char *p = buf;
    int count = 1;
    char *star = strchr(buf, '*');
    if (star) {
        *star = 0;
        char *end;
        long v = strtol(buf, &end, 10);
        if (*end || !*buf) return 0;
        count = (int)v;
        p = star + 1;
    }
    int meta = 0;
    char *parts[3] = {p, NULL, NULL};
    int np = 1;
    for (char *c = p; *c && np < 3; c++)
        if (*c == ':') { *c = 0; parts[np++] = c + 1; }
    int id = -1;
    if (np > 1) {
        char name[160];
        snprintf(name, sizeof name, "%s:%s", parts[0], parts[1]);
        id = gen_block_id_from_name(name);
        if (id >= 0 && np > 2) meta = atoi(parts[2]);
    }
    if (id < 0) {
        id = gen_block_id_from_name(parts[0]);
        if (id >= 0 && np > 1) meta = atoi(parts[1]);
    }
    if (id < 0) return 0;
    if (id == 0) meta = 0;
    if (meta < 0 || meta > 15) meta = 0;
    if (count < 0) count = 0;
    out->count = count;
    out->block = id;
    out->meta = meta;
    return 1;
}

static void flat_from_string(FlatGenInfo *f, const char *s) {
    memset(f, 0, sizeof *f);
    if (!s || !*s) { flat_set_default(f); return; }
    char *copy = xstrdup(s);
    char *fields[8];
    int nf = 0;
    {
        char *p = copy;
        fields[nf++] = p;
        for (; *p && nf < 8; p++)
            if (*p == ';') { *p = 0; fields[nf++] = p + 1; }
    }
    int version = nf == 1 ? 0 : atoi(fields[0]);
    if (version < 0 || version > 3) { free(copy); flat_set_default(f); return; }
    int idx = nf == 1 ? 0 : 1;
    if (idx >= nf || !fields[idx][0]) { free(copy); flat_set_default(f); return; }
    char *layers = fields[idx++];
    int ok = 1;
    for (char *tok = layers;;) {
        char *comma = strchr(tok, ',');
        if (comma) *comma = 0;
        if (f->layer_count >= FLAT_MAX_LAYERS || !flat_parse_layer(tok, &f->layers[f->layer_count])) { ok = 0; break; }
        f->layer_count++;
        if (!comma) break;
        tok = comma + 1;
    }
    if (!ok || f->layer_count == 0) { free(copy); flat_set_default(f); return; }
    f->biome = 1;
    if (version > 0 && nf > idx) f->biome = atoi(fields[idx++]);
    if (version > 0 && nf > idx) {
        for (char *tok = fields[idx++];;) {
            char *comma = strchr(tok, ',');
            if (comma) *comma = 0;
            if (*tok && f->feature_count < FLAT_MAX_FEATURES) snprintf(f->features[f->feature_count++], 64, "%s", tok);
            if (!comma) break;
            tok = comma + 1;
        }
    }
    free(copy);
}

static void flat_to_string(const FlatGenInfo *f, char *out, size_t n) {
    size_t k = (size_t)snprintf(out, n, "3;");
    for (int i = 0; i < f->layer_count && k < n; i++) {
        if (i) k += (size_t)snprintf(out + k, n - k, ",");
        if (k < n && f->layers[i].count > 1) k += (size_t)snprintf(out + k, n - k, "%d*", f->layers[i].count);
        if (k < n) k += (size_t)snprintf(out + k, n - k, "minecraft:%s", flat_block_name(f->layers[i].block));
        if (k < n && f->layers[i].meta > 0) k += (size_t)snprintf(out + k, n - k, ":%d", f->layers[i].meta);
    }
    if (k < n) k += (size_t)snprintf(out + k, n - k, ";%d", f->biome);
    for (int i = 0; i < f->feature_count && k < n; i++)
        k += (size_t)snprintf(out + k, n - k, "%c%s", i ? ',' : ';', f->features[i]);
}

/* item stack shown for a layer (GuiCreateFlatWorld.Details.drawSlot) */
static ItemStack flat_layer_stack(const FlatLayerInfo *l) {
    int id = l->block;
    if (id == B_WATER || id == B_FLOWING_WATER) return stack_make(326, 1, 0);   /* water bucket */
    if (id == B_LAVA || id == B_FLOWING_LAVA) return stack_make(327, 1, 0);     /* lava bucket */
    const Item *it = item_by_id(id);
    return stack_make(id, 1, it && it->has_subtypes ? l->meta : 0);
}

/* the 18x18 slot background from textures/gui/container/stats_icons.png (Gui.STAT_ICONS) */
static void draw_slot_icon_bg(int x, int y) {
    glColor4f(1, 1, 1, 1);
    tex_bind("textures/gui/container/stats_icons.png");
    gui_draw_tex_scaled(x, y, 0.0f, 0.0f, 18, 18, 18, 18, 128.0f, 128.0f);
}

/* ================================================================== shared editor state
 * (GuiCreateWorld keeps the child screens alive in vanilla; here they share this module-level state) */
static FlatGenInfo g_flat;
static int g_flat_selected = -1;
static char g_custom_json[4096];

static Screen *screen_flat_presets(void);

/* ================================================================== GuiCreateFlatWorld */
typedef struct {
    ButtonList buttons;
    ScrollList list;
} FlatData;

static int gcf_has_selection(void) { return g_flat_selected > -1 && g_flat_selected < g_flat.layer_count; }

static void gcf_layers_changed(FlatData *d) {
    Button *b = bl_find(&d->buttons, 4);
    if (b) b->enabled = gcf_has_selection();
}

static void gcf_draw_entry(ScrollList *l, int index, int x, int y, int w, int h, int mx, int my, int hovered) {
    (void)l; (void)w; (void)h; (void)mx; (void)my; (void)hovered;
    const FlatLayerInfo *li = &g_flat.layers[g_flat.layer_count - index - 1];
    ItemStack st = flat_layer_stack(li);
    char name[128];
    gui_item_display_name(&st, name, sizeof name);
    draw_slot_icon_bg(x + 1, y + 1);
    if (!stack_empty(&st)) gui_draw_item(&st, x + 2, y + 2);
    stack_free(&st);
    font_draw(name, (float)(x + 18 + 5), (float)(y + 3), 0xFFFFFF);
    char count[16], line[128];
    snprintf(count, sizeof count, "%d", li->count);
    const char *key = index == 0 ? "createWorld.customize.flat.layer.top"
                    : index == g_flat.layer_count - 1 ? "createWorld.customize.flat.layer.bottom"
                    : "createWorld.customize.flat.layer";
    snprintf(line, sizeof line, "%s", i18n_fmt(key, count));
    font_draw(line, (float)(x + 2 + 213 - font_width(line)), (float)(y + 3), 0xFFFFFF);
}

static void gcf_init(Screen *s, Game *g) {
    (void)g;
    FlatData *d = s->data;
    bl_clear(&d->buttons);
    float amount = d->list.amount;
    sl_init(&d->list, s->width, s->height, 43, s->height - 60, 24, 220, s->width - 70);
    d->list.amount = amount;
    d->list.ctx = d;
    d->list.draw_entry = gcf_draw_entry;
    d->list.size = g_flat.layer_count;
    d->list.selected = g_flat_selected;
    /* the 1.12.2 "Add Layer" / "Edit Layer" buttons exist but are hidden and disabled (unimplemented in vanilla) */
    bl_add(&d->buttons, 2, s->width / 2 - 154, s->height - 52, 100, 20, i18n("createWorld.customize.flat.addLayer"))->visible = 0;
    bl_add(&d->buttons, 3, s->width / 2 - 50, s->height - 52, 100, 20, i18n("createWorld.customize.flat.editLayer"))->visible = 0;
    bl_add(&d->buttons, 4, s->width / 2 - 155, s->height - 52, 150, 20, i18n("createWorld.customize.flat.removeLayer"));
    bl_add(&d->buttons, 0, s->width / 2 - 155, s->height - 28, 150, 20, i18n("gui.done"));
    bl_add(&d->buttons, 5, s->width / 2 + 5, s->height - 52, 150, 20, i18n("createWorld.customize.presets"));
    bl_add(&d->buttons, 1, s->width / 2 + 5, s->height - 28, 150, 20, i18n("gui.cancel"));
    gcf_layers_changed(d);
}

static void gcf_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    FlatData *d = s->data;
    gui_draw_default_background(g);
    d->list.size = g_flat.layer_count;
    d->list.selected = g_flat_selected;
    sl_draw(&d->list, g, mx, my);
    font_draw_centered(i18n("createWorld.customize.flat.title"), s->width / 2, 8, 0xFFFFFF);
    int x = s->width / 2 - 92 - 16;
    const char *material = i18n("createWorld.customize.flat.tile"), *height = i18n("createWorld.customize.flat.height");
    font_draw(material, (float)x, 32.0f, 0xFFFFFF);
    font_draw(height, (float)(x + 2 + 213 - font_width(height)), 32.0f, 0xFFFFFF);
    bl_draw(&d->buttons, mx, my);
}

static void gcf_action(Screen *s, Game *g, Button *b) {   /* GuiCreateFlatWorld.actionPerformed */
    FlatData *d = s->data;
    int n = g_flat.layer_count - g_flat_selected - 1;
    switch (b->id) {
    case 1: game_display_screen(g, screen_create_world_resume()); return;
    case 0: {
        char out[1024];
        flat_to_string(&g_flat, out, sizeof out);
        gui_create_world_set_options(out);
        game_display_screen(g, screen_create_world_resume());
        return;
    }
    case 5: game_display_screen(g, screen_flat_presets()); return;
    case 4:
        if (gcf_has_selection() && g_flat.layer_count > 0) {
            for (int i = n; i < g_flat.layer_count - 1; i++) g_flat.layers[i] = g_flat.layers[i + 1];
            g_flat.layer_count--;
            if (g_flat_selected > g_flat.layer_count - 1) g_flat_selected = g_flat.layer_count - 1;
        }
        break;
    default: break;
    }
    d->list.size = g_flat.layer_count;
    d->list.selected = g_flat_selected;
    gcf_layers_changed(d);
}

/* GuiCreateFlatWorld.handleMouseInput: super.handleMouseInput (mouseClicked: the loop over buttonList), then the
 * layer list's handleMouseInput - [forgegui5] in that order, the list whatever the loop did */
static void gcf_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    FlatData *d = s->data;
    ScrollList *l = &d->list;
    (void)g;
    if (bl_press(&d->buttons, x, y, button, gcf_action) == 2) return;
    l->mouse_x = x;
    if (button == 0 && sl_mouse_in_bounds(l, y)) {
        int idx = sl_index_at(l, x, y);
        if (idx >= 0) {
            g_flat_selected = idx;
            l->selected = idx;
            l->enabled = 0;
            gcf_layers_changed(d);
        }
    }
}

static void gcf_mouse_up(Screen *s, Game *g, int x, int y, int button) {
    (void)g; (void)x; (void)y;
    if (button == 0) ((FlatData *)s->data)->list.enabled = 1;
}

static void gcf_key(Screen *s, Game *g, int key, uint32_t chr) {
    (void)s; (void)chr;
    if (key == KEY_ESCAPE) game_display_screen(g, NULL);   /* GuiScreen.keyTyped: closes to the title screen */
}

static void gcf_wheel(Screen *s, Game *g, int delta) { (void)g; sl_wheel(&((FlatData *)s->data)->list, delta); }
static void customize_close(Screen *s, Game *g) { (void)g; free(s->data); s->data = NULL; }

static const ScreenClass FLAT_WORLD_CLASS = {.name = "GuiCreateFlatWorld", .init = gcf_init, .draw = gcf_draw,
    .key = gcf_key, .mouse_down = gcf_mouse_down, .mouse_up = gcf_mouse_up, .wheel = gcf_wheel,
    .close = customize_close, .pauses_game = 1};

Screen *screen_create_flat_world(const char *preset) {
    flat_from_string(&g_flat, preset);
    g_flat_selected = -1;
    return screen_new(&FLAT_WORLD_CLASS, xcalloc(1, sizeof(FlatData)));
}

/* ================================================================== GuiFlatPresets */
typedef struct { int icon_id, icon_meta; const char *name_key, *info; } FlatPreset;

static const FlatPreset FLAT_PRESETS[] = {
    {2,   0, "createWorld.customize.preset.classic_flat",
     "3;minecraft:bedrock,2*minecraft:dirt,minecraft:grass;1;village"},
    {1,   0, "createWorld.customize.preset.tunnelers_dream",
     "3;minecraft:bedrock,230*minecraft:stone,5*minecraft:dirt,minecraft:grass;3;biome_1,dungeon,decoration,stronghold,mineshaft"},
    {326, 0, "createWorld.customize.preset.water_world",
     "3;minecraft:bedrock,5*minecraft:stone,5*minecraft:dirt,5*minecraft:sand,90*minecraft:water;24;biome_1,oceanmonument"},
    {31,  1, "createWorld.customize.preset.overworld",
     "3;minecraft:bedrock,59*minecraft:stone,3*minecraft:dirt,minecraft:grass;1;village,biome_1,decoration,stronghold,mineshaft,dungeon,lake,lava_lake"},
    {78,  0, "createWorld.customize.preset.snowy_kingdom",
     "3;minecraft:bedrock,59*minecraft:stone,3*minecraft:dirt,minecraft:grass,minecraft:snow_layer;12;village,biome_1"},
    {288, 0, "createWorld.customize.preset.bottomless_pit",
     "3;2*minecraft:cobblestone,3*minecraft:dirt,minecraft:grass;1;village,biome_1"},
    {12,  0, "createWorld.customize.preset.desert",
     "3;minecraft:bedrock,3*minecraft:stone,52*minecraft:sandstone,8*minecraft:sand;2;village,biome_1,decoration,stronghold,mineshaft,dungeon"},
    {331, 0, "createWorld.customize.preset.redstone_ready",
     "3;minecraft:bedrock,3*minecraft:stone,52*minecraft:sandstone;2"},
    {166, 0, "createWorld.customize.preset.the_void", "3;minecraft:air;127;decoration"},
};
#define FLAT_PRESET_COUNT ((int)(sizeof FLAT_PRESETS / sizeof FLAT_PRESETS[0]))

typedef struct {
    ButtonList buttons;
    ScrollList list;
    TextField export;
} FlatPresetsData;

static void fp_update_validity(FlatPresetsData *d) {
    Button *b = bl_find(&d->buttons, 0);
    if (b) b->enabled = (d->list.selected > -1 && d->list.selected < FLAT_PRESET_COUNT) || strlen(d->export.text) > 1;
}

static void fp_draw_entry(ScrollList *l, int index, int x, int y, int w, int h, int mx, int my, int hovered) {
    (void)l; (void)w; (void)h; (void)mx; (void)my; (void)hovered;
    const FlatPreset *p = &FLAT_PRESETS[index];
    draw_slot_icon_bg(x + 1, y + 1);
    const Item *it = item_by_id(p->icon_id);
    ItemStack st = stack_make(p->icon_id, 1, it && it->has_subtypes ? p->icon_meta : 0);
    gui_draw_item(&st, x + 2, y + 2);
    stack_free(&st);
    font_draw(i18n(p->name_key), (float)(x + 18 + 5), (float)(y + 6), 0xFFFFFF);
}

static void fp_init(Screen *s, Game *g) {
    (void)g;
    FlatPresetsData *d = s->data;
    bl_clear(&d->buttons);
    char keep[1300];
    snprintf(keep, sizeof keep, "%s", d->export.max_len ? d->export.text : "");
    int had = d->export.max_len != 0;
    textfield_init(&d->export, 50, 40, s->width - 100, 20, 255);
    if (had) textfield_set(&d->export, keep);
    else {
        char cur[1024];
        flat_to_string(&g_flat, cur, sizeof cur);
        textfield_set(&d->export, cur);
    }
    float amount = d->list.amount;
    int selected = d->list.selected;
    sl_init(&d->list, s->width, s->height, 80, s->height - 37, 24, 220, s->width / 2 + 124);
    d->list.amount = amount;
    d->list.selected = selected;
    d->list.ctx = d;
    d->list.draw_entry = fp_draw_entry;
    d->list.size = FLAT_PRESET_COUNT;
    bl_add(&d->buttons, 0, s->width / 2 - 155, s->height - 28, 150, 20, i18n("createWorld.customize.presets.select"));
    bl_add(&d->buttons, 1, s->width / 2 + 5, s->height - 28, 150, 20, i18n("gui.cancel"));
    fp_update_validity(d);
}

static void fp_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    FlatPresetsData *d = s->data;
    gui_draw_default_background(g);
    sl_draw(&d->list, g, mx, my);
    font_draw_centered(i18n("createWorld.customize.presets.title"), s->width / 2, 8, 0xFFFFFF);
    gui_draw_string(i18n("createWorld.customize.presets.share"), 50, 30, 0xFFA0A0A0u);
    gui_draw_string(i18n("createWorld.customize.presets.list"), 50, 70, 0xFFA0A0A0u);
    textfield_draw(&d->export);
    bl_draw(&d->buttons, mx, my);
}

static void fp_tick(Screen *s, Game *g) { (void)g; textfield_tick(&((FlatPresetsData *)s->data)->export); }

static void fp_action(Screen *s, Game *g, Button *b) {   /* GuiFlatPresets.actionPerformed */
    FlatPresetsData *d = s->data;
    if (b->id == 0 && b->enabled) {
        flat_from_string(&g_flat, d->export.text);
        g_flat_selected = -1;
        char cur[1024];
        flat_to_string(&g_flat, cur, sizeof cur);
        game_display_screen(g, screen_create_flat_world(cur));
    } else if (b->id == 1) {
        char cur[1024];
        flat_to_string(&g_flat, cur, sizeof cur);
        game_display_screen(g, screen_create_flat_world(cur));
    }
}

/* GuiFlatPresets: mouseClicked - export.mouseClicked, then super.mouseClicked (the loop over buttonList) - and then
 * handleMouseInput's list.handleMouseInput: [forgegui5] field, buttons, list, the list whatever the loop did */
static void fp_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    FlatPresetsData *d = s->data;
    (void)g;
    textfield_click(&d->export, x, y, button);
    if (bl_press(&d->buttons, x, y, button, fp_action) == 2) return;
    ScrollList *l = &d->list;
    l->mouse_x = x;
    if (button == 0 && sl_mouse_in_bounds(l, y)) {
        int idx = sl_index_at(l, x, y);
        if (idx >= 0) {
            l->selected = idx;
            l->enabled = 0;
            textfield_set(&d->export, FLAT_PRESETS[idx].info);
            fp_update_validity(d);
        }
    }
}

static void fp_mouse_up(Screen *s, Game *g, int x, int y, int button) {
    (void)g; (void)x; (void)y;
    if (button == 0) ((FlatPresetsData *)s->data)->list.enabled = 1;
}

static void fp_key(Screen *s, Game *g, int key, uint32_t chr) {
    FlatPresetsData *d = s->data;
    if (textfield_key(&d->export, key, chr)) { fp_update_validity(d); return; }
    if (key == KEY_ESCAPE) game_display_screen(g, NULL);   /* GuiScreen.keyTyped: closes to the title screen */
}

static void fp_wheel(Screen *s, Game *g, int delta) { (void)g; sl_wheel(&((FlatPresetsData *)s->data)->list, delta); }

static const ScreenClass FLAT_PRESETS_CLASS = {.name = "GuiFlatPresets", .init = fp_init, .draw = fp_draw,
    .tick = fp_tick, .key = fp_key, .mouse_down = fp_mouse_down, .mouse_up = fp_mouse_up, .wheel = fp_wheel,
    .close = customize_close, .pauses_game = 1};

static Screen *screen_flat_presets(void) {
    FlatPresetsData *d = xcalloc(1, sizeof *d);
    d->list.selected = -1;
    return screen_new(&FLAT_PRESETS_CLASS, d);
}

/* ================================================================== GuiCustomizeWorldScreen */
/* entry ids match the vanilla GuiPageButtonList ids so the layout can be transcribed directly */
enum { E_NONE, E_SLIDER, E_TOGGLE, E_LABEL, E_EDIT };

typedef struct { int kind, id; const char *caption; float min, max; } CEntry;

static const CEntry PAGE0[] = {
    {E_SLIDER, 160, "createWorld.customize.custom.seaLevel", 1, 255},
    {E_TOGGLE, 148, "createWorld.customize.custom.useCaves", 0, 0},
    {E_TOGGLE, 150, "createWorld.customize.custom.useStrongholds", 0, 0},
    {E_TOGGLE, 151, "createWorld.customize.custom.useVillages", 0, 0},
    {E_TOGGLE, 152, "createWorld.customize.custom.useMineShafts", 0, 0},
    {E_TOGGLE, 153, "createWorld.customize.custom.useTemples", 0, 0},
    {E_TOGGLE, 210, "createWorld.customize.custom.useMonuments", 0, 0},
    {E_TOGGLE, 211, "createWorld.customize.custom.useMansions", 0, 0},
    {E_TOGGLE, 154, "createWorld.customize.custom.useRavines", 0, 0},
    {E_TOGGLE, 149, "createWorld.customize.custom.useDungeons", 0, 0},
    {E_SLIDER, 157, "createWorld.customize.custom.dungeonChance", 1, 100},
    {E_TOGGLE, 155, "createWorld.customize.custom.useWaterLakes", 0, 0},
    {E_SLIDER, 158, "createWorld.customize.custom.waterLakeChance", 1, 100},
    {E_TOGGLE, 156, "createWorld.customize.custom.useLavaLakes", 0, 0},
    {E_SLIDER, 159, "createWorld.customize.custom.lavaLakeChance", 10, 100},
    {E_TOGGLE, 161, "createWorld.customize.custom.useLavaOceans", 0, 0},
    {E_SLIDER, 162, "createWorld.customize.custom.fixedBiome", -1, 37},
    {E_SLIDER, 163, "createWorld.customize.custom.biomeSize", 1, 8},
    {E_SLIDER, 164, "createWorld.customize.custom.riverSize", 1, 5},
};

#define ORE_ROWS(label, base) \
    {E_LABEL, 0, label, 0, 0}, {E_NONE, 0, NULL, 0, 0}, \
    {E_SLIDER, (base) + 0, "createWorld.customize.custom.size", 1, 50}, \
    {E_SLIDER, (base) + 1, "createWorld.customize.custom.count", 0, 40}, \
    {E_SLIDER, (base) + 2, "createWorld.customize.custom.minHeight", 0, 255}, \
    {E_SLIDER, (base) + 3, "createWorld.customize.custom.maxHeight", 0, 255}

static const CEntry PAGE1[] = {
    ORE_ROWS("tile.dirt.name", 165),
    ORE_ROWS("tile.gravel.name", 169),
    ORE_ROWS("tile.stone.granite.name", 173),
    ORE_ROWS("tile.stone.diorite.name", 177),
    ORE_ROWS("tile.stone.andesite.name", 181),
    ORE_ROWS("tile.oreCoal.name", 185),
    ORE_ROWS("tile.oreIron.name", 190),
    ORE_ROWS("tile.oreGold.name", 194),
    ORE_ROWS("tile.oreRedstone.name", 198),
    ORE_ROWS("tile.oreDiamond.name", 202),
    {E_LABEL, 0, "tile.oreLapis.name", 0, 0}, {E_NONE, 0, NULL, 0, 0},
    {E_SLIDER, 206, "createWorld.customize.custom.size", 1, 50},
    {E_SLIDER, 207, "createWorld.customize.custom.count", 0, 40},
    {E_SLIDER, 208, "createWorld.customize.custom.center", 0, 255},
    {E_SLIDER, 209, "createWorld.customize.custom.spread", 0, 255},
};

static const CEntry PAGE2[] = {
    {E_SLIDER, 100, "createWorld.customize.custom.mainNoiseScaleX", 1, 5000},
    {E_SLIDER, 101, "createWorld.customize.custom.mainNoiseScaleY", 1, 5000},
    {E_SLIDER, 102, "createWorld.customize.custom.mainNoiseScaleZ", 1, 5000},
    {E_SLIDER, 103, "createWorld.customize.custom.depthNoiseScaleX", 1, 2000},
    {E_SLIDER, 104, "createWorld.customize.custom.depthNoiseScaleZ", 1, 2000},
    {E_SLIDER, 105, "createWorld.customize.custom.depthNoiseScaleExponent", 0.01f, 20},
    {E_SLIDER, 106, "createWorld.customize.custom.baseSize", 1, 25},
    {E_SLIDER, 107, "createWorld.customize.custom.coordinateScale", 1, 6000},
    {E_SLIDER, 108, "createWorld.customize.custom.heightScale", 1, 6000},
    {E_SLIDER, 109, "createWorld.customize.custom.stretchY", 0.01f, 50},
    {E_SLIDER, 110, "createWorld.customize.custom.upperLimitScale", 1, 5000},
    {E_SLIDER, 111, "createWorld.customize.custom.lowerLimitScale", 1, 5000},
    {E_SLIDER, 112, "createWorld.customize.custom.biomeDepthWeight", 1, 20},
    {E_SLIDER, 113, "createWorld.customize.custom.biomeDepthOffset", 0, 20},
    {E_SLIDER, 114, "createWorld.customize.custom.biomeScaleWeight", 1, 20},
    {E_SLIDER, 115, "createWorld.customize.custom.biomeScaleOffset", 0, 20},
};

static const CEntry PAGE3[] = {
    {E_LABEL, 400, "createWorld.customize.custom.mainNoiseScaleX", 0, 0}, {E_EDIT, 132, NULL, 1, 5000},
    {E_LABEL, 401, "createWorld.customize.custom.mainNoiseScaleY", 0, 0}, {E_EDIT, 133, NULL, 1, 5000},
    {E_LABEL, 402, "createWorld.customize.custom.mainNoiseScaleZ", 0, 0}, {E_EDIT, 134, NULL, 1, 5000},
    {E_LABEL, 403, "createWorld.customize.custom.depthNoiseScaleX", 0, 0}, {E_EDIT, 135, NULL, 1, 2000},
    {E_LABEL, 404, "createWorld.customize.custom.depthNoiseScaleZ", 0, 0}, {E_EDIT, 136, NULL, 1, 2000},
    {E_LABEL, 405, "createWorld.customize.custom.depthNoiseScaleExponent", 0, 0}, {E_EDIT, 137, NULL, 0.01f, 20},
    {E_LABEL, 406, "createWorld.customize.custom.baseSize", 0, 0}, {E_EDIT, 138, NULL, 1, 25},
    {E_LABEL, 407, "createWorld.customize.custom.coordinateScale", 0, 0}, {E_EDIT, 139, NULL, 1, 6000},
    {E_LABEL, 408, "createWorld.customize.custom.heightScale", 0, 0}, {E_EDIT, 140, NULL, 1, 6000},
    {E_LABEL, 409, "createWorld.customize.custom.stretchY", 0, 0}, {E_EDIT, 141, NULL, 0.01f, 50},
    {E_LABEL, 410, "createWorld.customize.custom.upperLimitScale", 0, 0}, {E_EDIT, 142, NULL, 1, 5000},
    {E_LABEL, 411, "createWorld.customize.custom.lowerLimitScale", 0, 0}, {E_EDIT, 143, NULL, 1, 5000},
    {E_LABEL, 412, "createWorld.customize.custom.biomeDepthWeight", 0, 0}, {E_EDIT, 144, NULL, 1, 20},
    {E_LABEL, 413, "createWorld.customize.custom.biomeDepthOffset", 0, 0}, {E_EDIT, 145, NULL, 0, 20},
    {E_LABEL, 414, "createWorld.customize.custom.biomeScaleWeight", 0, 0}, {E_EDIT, 146, NULL, 1, 20},
    {E_LABEL, 415, "createWorld.customize.custom.biomeScaleOffset", 0, 0}, {E_EDIT, 147, NULL, 0, 20},
};

static const CEntry *const PAGES[4] = {PAGE0, PAGE1, PAGE2, PAGE3};
static const int PAGE_SIZES[4] = {(int)(sizeof PAGE0 / sizeof PAGE0[0]), (int)(sizeof PAGE1 / sizeof PAGE1[0]),
                                  (int)(sizeof PAGE2 / sizeof PAGE2[0]), (int)(sizeof PAGE3 / sizeof PAGE3[0])};

/* ---- ChunkGeneratorSettings.Factory access by entry id ---- */
static float *cs_float(GenSettings *s, int id) {
    switch (id) {
    case 100: case 132: return &s->mainNoiseScaleX;
    case 101: case 133: return &s->mainNoiseScaleY;
    case 102: case 134: return &s->mainNoiseScaleZ;
    case 103: case 135: return &s->depthNoiseScaleX;
    case 104: case 136: return &s->depthNoiseScaleZ;
    case 105: case 137: return &s->depthNoiseScaleExponent;
    case 106: case 138: return &s->baseSize;
    case 107: case 139: return &s->coordinateScale;
    case 108: case 140: return &s->heightScale;
    case 109: case 141: return &s->stretchY;
    case 110: case 142: return &s->upperLimitScale;
    case 111: case 143: return &s->lowerLimitScale;
    case 112: case 144: return &s->biomeDepthWeight;
    case 113: case 145: return &s->biomeDepthOffset;
    case 114: case 146: return &s->biomeScaleWeight;
    case 115: case 147: return &s->biomeScaleOffset;
    default: return NULL;
    }
}

static int *cs_int(GenSettings *s, int id) {
    switch (id) {
    case 148: return &s->useCaves;      case 149: return &s->useDungeons;
    case 150: return &s->useStrongholds; case 151: return &s->useVillages;
    case 152: return &s->useMineShafts; case 153: return &s->useTemples;
    case 154: return &s->useRavines;    case 155: return &s->useWaterLakes;
    case 156: return &s->useLavaLakes;  case 157: return &s->dungeonChance;
    case 158: return &s->waterLakeChance; case 159: return &s->lavaLakeChance;
    case 160: return &s->seaLevel;      case 161: return &s->useLavaOceans;
    case 162: return &s->fixedBiome;    case 163: return &s->biomeSize;
    case 164: return &s->riverSize;     case 210: return &s->useMonuments;
    case 211: return &s->useMansions;
    case 165: return &s->dirtSize;      case 166: return &s->dirtCount;
    case 167: return &s->dirtMinHeight; case 168: return &s->dirtMaxHeight;
    case 169: return &s->gravelSize;    case 170: return &s->gravelCount;
    case 171: return &s->gravelMinHeight; case 172: return &s->gravelMaxHeight;
    case 173: return &s->graniteSize;   case 174: return &s->graniteCount;
    case 175: return &s->graniteMinHeight; case 176: return &s->graniteMaxHeight;
    case 177: return &s->dioriteSize;   case 178: return &s->dioriteCount;
    case 179: return &s->dioriteMinHeight; case 180: return &s->dioriteMaxHeight;
    case 181: return &s->andesiteSize;  case 182: return &s->andesiteCount;
    case 183: return &s->andesiteMinHeight; case 184: return &s->andesiteMaxHeight;
    case 185: return &s->coalSize;      case 186: return &s->coalCount;
    case 187: return &s->coalMinHeight; case 188: case 189: return &s->coalMaxHeight;
    case 190: return &s->ironSize;      case 191: return &s->ironCount;
    case 192: return &s->ironMinHeight; case 193: return &s->ironMaxHeight;
    case 194: return &s->goldSize;      case 195: return &s->goldCount;
    case 196: return &s->goldMinHeight; case 197: return &s->goldMaxHeight;
    case 198: return &s->redstoneSize;  case 199: return &s->redstoneCount;
    case 200: return &s->redstoneMinHeight; case 201: return &s->redstoneMaxHeight;
    case 202: return &s->diamondSize;   case 203: return &s->diamondCount;
    case 204: return &s->diamondMinHeight; case 205: return &s->diamondMaxHeight;
    case 206: return &s->lapisSize;     case 207: return &s->lapisCount;
    case 208: return &s->lapisCenterHeight; case 209: return &s->lapisSpread;
    default: return NULL;
    }
}

static int cs_is_bool(int id) {
    switch (id) {
    case 148: case 149: case 150: case 151: case 152: case 153: case 154: case 155: case 156: case 161:
    case 210: case 211: return 1;
    default: return 0;
    }
}

static float cs_get(GenSettings *s, int id) {
    float *f = cs_float(s, id);
    if (f) return *f;
    int *i = cs_int(s, id);
    return i ? (float)*i : 0.0f;
}

static void cs_set(GenSettings *s, int id, float v) {
    float *f = cs_float(s, id);
    if (f) { *f = v; return; }
    int *i = cs_int(s, id);
    if (i) *i = (int)v;
}

/* GuiCustomizeWorldScreen.getFormattedValue */
static void cs_format(int id, float v, char *out, size_t n) {
    switch (id) {
    case 100: case 101: case 102: case 103: case 104: case 107: case 108: case 110: case 111:
    case 132: case 133: case 134: case 135: case 136: case 139: case 140: case 142: case 143:
        snprintf(out, n, "%5.3f", (double)v);
        return;
    case 105: case 106: case 109: case 112: case 113: case 114: case 115:
    case 137: case 138: case 141: case 144: case 145: case 146: case 147:
        snprintf(out, n, "%2.3f", (double)v);
        return;
    case 162: {
        int id2 = (int)v;
        if (v < 0.0f) { snprintf(out, n, "%s", i18n("gui.all")); return; }
        const char *bn = gen_biome_name(id2 >= BIOME_HELL ? id2 + 2 : id2);
        snprintf(out, n, "%s", bn && *bn ? bn : "?");
        return;
    }
    default: snprintf(out, n, "%d", (int)v); return;
    }
}

/* Float.toString, as Gson writes a Float (JsonWriter.value(Number) -> toString): "684.412", "3000.0", "1.0E-4" */
static const char *jf(float f) {
    static char bufs[8][40];
    static int slot;
    char *b = bufs[slot++ & 7];
    options_java_float(f, b, (int)sizeof bufs[0]);
    return b;
}

/* ChunkGeneratorSettings.Factory.toString(): Gson over Factory.Serializer, the fields in its order; the JSON
 * gen_settings_parse() reads back */
static void cs_to_json(const GenSettings *s, char *out, size_t n) {
    size_t k = 0;
    #define P(...) do { if (k < n) k += (size_t)snprintf(out + k, n - k, __VA_ARGS__); } while (0)
    #define B(v) ((v) ? "true" : "false")
    P("{");
    P("\"coordinateScale\":%s,\"heightScale\":%s,\"lowerLimitScale\":%s,\"upperLimitScale\":%s,",
      jf(s->coordinateScale), jf(s->heightScale), jf(s->lowerLimitScale), jf(s->upperLimitScale));
    P("\"depthNoiseScaleX\":%s,\"depthNoiseScaleZ\":%s,\"depthNoiseScaleExponent\":%s,",
      jf(s->depthNoiseScaleX), jf(s->depthNoiseScaleZ), jf(s->depthNoiseScaleExponent));
    P("\"mainNoiseScaleX\":%s,\"mainNoiseScaleY\":%s,\"mainNoiseScaleZ\":%s,\"baseSize\":%s,\"stretchY\":%s,",
      jf(s->mainNoiseScaleX), jf(s->mainNoiseScaleY), jf(s->mainNoiseScaleZ), jf(s->baseSize), jf(s->stretchY));
    P("\"biomeDepthWeight\":%s,\"biomeDepthOffset\":%s,\"biomeScaleWeight\":%s,\"biomeScaleOffset\":%s,",
      jf(s->biomeDepthWeight), jf(s->biomeDepthOffset), jf(s->biomeScaleWeight), jf(s->biomeScaleOffset));
    P("\"seaLevel\":%d,\"useCaves\":%s,\"useDungeons\":%s,\"dungeonChance\":%d,", s->seaLevel, B(s->useCaves),
      B(s->useDungeons), s->dungeonChance);
    P("\"useStrongholds\":%s,\"useVillages\":%s,\"useMineShafts\":%s,\"useTemples\":%s,", B(s->useStrongholds),
      B(s->useVillages), B(s->useMineShafts), B(s->useTemples));
    P("\"useMonuments\":%s,\"useMansions\":%s,\"useRavines\":%s,\"useWaterLakes\":%s,\"waterLakeChance\":%d,",
      B(s->useMonuments), B(s->useMansions), B(s->useRavines), B(s->useWaterLakes), s->waterLakeChance);
    P("\"useLavaLakes\":%s,\"lavaLakeChance\":%d,\"useLavaOceans\":%s,\"fixedBiome\":%d,\"biomeSize\":%d,\"riverSize\":%d,",
      B(s->useLavaLakes), s->lavaLakeChance, B(s->useLavaOceans), s->fixedBiome, s->biomeSize, s->riverSize);
    #define ORE(name, f) P("\"" name "Size\":%d,\"" name "Count\":%d,\"" name "MinHeight\":%d,\"" name "MaxHeight\":%d,", \
                           s->f##Size, s->f##Count, s->f##MinHeight, s->f##MaxHeight)
    ORE("dirt", dirt); ORE("gravel", gravel); ORE("granite", granite); ORE("diorite", diorite);
    ORE("andesite", andesite); ORE("coal", coal); ORE("iron", iron); ORE("gold", gold);
    ORE("redstone", redstone); ORE("diamond", diamond);
    #undef ORE
    P("\"lapisSize\":%d,\"lapisCount\":%d,\"lapisCenterHeight\":%d,\"lapisSpread\":%d}",
      s->lapisSize, s->lapisCount, s->lapisCenterHeight, s->lapisSpread);
    #undef B
    #undef P
}

#define CS_MAX_ROWS 64
typedef struct {
    ButtonList buttons;
    ScrollList list;
    GenSettings settings, defaults;
    int page;
    int settings_modified;
    int confirm_mode;
    int confirm_dismissed;
    /* per-row widget state for the current page */
    Slider slider[CS_MAX_ROWS][2];
    TextField edit[CS_MAX_ROWS][2];
    int nrows;
    int focused_row, focused_col;
    char subtitle[64];
} CustomData;

/* the customize screen the presets were opened from (GuiCustomizeWorldScreen: the same object comes back to its page,
 * its scroll and its "modified" flag) */
static struct { int valid, page, modified; float amount; } g_cs_parent;

static int cs_settings_equal(const GenSettings *a, const GenSettings *b) { return memcmp(a, b, sizeof *a) == 0; }

static const CEntry *cs_entry(CustomData *d, int row, int col) {
    int i = row * 2 + col;
    if (i >= PAGE_SIZES[d->page]) return NULL;
    const CEntry *e = &PAGES[d->page][i];
    return e->kind == E_NONE ? NULL : e;
}

static void cs_entry_label(CustomData *d, const CEntry *e, char *out, size_t n) {
    char v[64];
    cs_format(e->id, cs_get(&d->settings, e->id), v, sizeof v);
    if (cs_is_bool(e->id)) snprintf(out, n, "%s: %s", i18n(e->caption), i18n(cs_get(&d->settings, e->id) != 0 ? "options.on" : "options.off"));
    else snprintf(out, n, "%s: %s", i18n(e->caption), v);
}

static void cs_build_page(Screen *s, CustomData *d) {
    d->nrows = (PAGE_SIZES[d->page] + 1) / 2;
    if (d->nrows > CS_MAX_ROWS) d->nrows = CS_MAX_ROWS;
    for (int r = 0; r < d->nrows; r++)
        for (int c = 0; c < 2; c++) {
            const CEntry *e = cs_entry(d, r, c);
            int x = s->width / 2 - 155 + c * 160;
            memset(&d->slider[r][c], 0, sizeof d->slider[r][c]);
            memset(&d->edit[r][c], 0, sizeof d->edit[r][c]);
            if (!e) continue;
            if (e->kind == E_SLIDER || e->kind == E_TOGGLE) {
                char label[160];
                cs_entry_label(d, e, label, sizeof label);
                button_init(&d->slider[r][c].b, e->id, x, 0, 150, 20, label);
                if (e->kind == E_SLIDER)
                    d->slider[r][c].value = clampf((cs_get(&d->settings, e->id) - e->min) / (e->max - e->min), 0.0f, 1.0f);
            } else if (e->kind == E_EDIT) {
                textfield_init(&d->edit[r][c], x, 0, 150, 20, 32);
                char v[64];
                cs_format(e->id, cs_get(&d->settings, e->id), v, sizeof v);
                textfield_set(&d->edit[r][c], v);
            }
        }
    d->list.size = d->nrows;
}

static void cs_update_page_controls(CustomData *d) {
    Button *b;
    if ((b = bl_find(&d->buttons, 302))) b->enabled = d->page != 0;
    if ((b = bl_find(&d->buttons, 303))) b->enabled = d->page != 3;
    if ((b = bl_find(&d->buttons, 301))) b->enabled = d->page != 3;
    char a[8], c[8];
    snprintf(a, sizeof a, "%d", d->page + 1);
    snprintf(c, sizeof c, "%d", 4);
    snprintf(d->subtitle, sizeof d->subtitle, "%s", i18n_fmt("book.pageIndicator", a, c));
}

static void cs_set_confirm_controls(CustomData *d, int on) {
    Button *b;
    if ((b = bl_find(&d->buttons, 306))) b->visible = on;
    if ((b = bl_find(&d->buttons, 307))) b->visible = on;
    if ((b = bl_find(&d->buttons, 301))) b->enabled = !on && d->page != 3;
    if ((b = bl_find(&d->buttons, 300))) b->enabled = !on;
    if ((b = bl_find(&d->buttons, 302))) b->enabled = !on && d->page != 0;
    if ((b = bl_find(&d->buttons, 303))) b->enabled = !on && d->page != 3;
    if ((b = bl_find(&d->buttons, 304))) b->enabled = d->settings_modified && !on;
    if ((b = bl_find(&d->buttons, 305))) b->enabled = !on;
    d->list.enabled = !on;
}

static void cs_draw_entry(ScrollList *l, int index, int x, int y, int w, int h, int mx, int my, int hovered) {
    (void)x; (void)w; (void)h; (void)hovered;
    CustomData *d = l->ctx;
    for (int c = 0; c < 2; c++) {
        const CEntry *e = cs_entry(d, index, c);
        if (!e) continue;
        if (e->kind == E_LABEL) {
            /* GuiPageButtonList.createLabel: a centred GuiLabel, the row's whole width (less its x on both sides)
             * when the other column is empty, else 150 wide; drawLabel puts its one line at y + 10 - 5 */
            const char *txt = i18n(e->caption);
            char buf[160];
            if (d->page == 3) { snprintf(buf, sizeof buf, "%s:", txt); txt = buf; }
            int lx = g_game.scaled_width / 2 - 155 + c * 160;
            int lw = cs_entry(d, index, 1 - c) ? 150 : g_game.scaled_width - lx * 2;
            font_draw_centered(txt, lx + lw / 2, y + 5, 0xFFFFFFFFu);
        } else if (e->kind == E_EDIT) {
            d->edit[index][c].y = y;
            textfield_draw(&d->edit[index][c]);
        } else {
            Slider *sl = &d->slider[index][c];
            sl->b.y = y;
            if (e->kind == E_SLIDER && sl->dragging) {
                sl->value = clampf((float)(mx - (sl->b.x + 4)) / (float)(sl->b.w - 8), 0.0f, 1.0f);
                cs_set(&d->settings, e->id, e->min + (e->max - e->min) * sl->value);
                cs_entry_label(d, e, sl->b.label, sizeof sl->b.label);
                if (!cs_settings_equal(&d->settings, &d->defaults)) d->settings_modified = 1;
            }
            if (e->kind == E_SLIDER) slider_draw(sl, mx, my);
            else button_draw(&sl->b, mx, my);
        }
    }
}

static void cs_init(Screen *s, Game *g) {
    (void)g;
    CustomData *d = s->data;
    bl_clear(&d->buttons);
    bl_add(&d->buttons, 302, 20, 5, 80, 20, i18n("createWorld.customize.custom.prev"));
    bl_add(&d->buttons, 303, s->width - 100, 5, 80, 20, i18n("createWorld.customize.custom.next"));
    bl_add(&d->buttons, 304, s->width / 2 - 187, s->height - 27, 90, 20, i18n("createWorld.customize.custom.defaults"));
    bl_add(&d->buttons, 301, s->width / 2 - 92, s->height - 27, 90, 20, i18n("createWorld.customize.custom.randomize"));
    bl_add(&d->buttons, 305, s->width / 2 + 3, s->height - 27, 90, 20, i18n("createWorld.customize.custom.presets"));
    bl_add(&d->buttons, 300, s->width / 2 + 98, s->height - 27, 90, 20, i18n("gui.done"));
    bl_find(&d->buttons, 304)->enabled = d->settings_modified;
    bl_add(&d->buttons, 306, s->width / 2 - 55, 160, 50, 20, i18n("gui.yes"))->visible = d->confirm_mode != 0;
    bl_add(&d->buttons, 307, s->width / 2 + 5, 160, 50, 20, i18n("gui.no"))->visible = d->confirm_mode != 0;
    float amount = d->list.amount;
    sl_init(&d->list, s->width, s->height, 32, s->height - 32, 25, 400, s->width / 2 + 124 + 32);   /* GuiPageButtonList.getScrollBarX */
    d->list.amount = amount;
    d->list.ctx = d;
    d->list.draw_entry = cs_draw_entry;
    d->list.show_selection_box = 0;
    cs_build_page(s, d);
    cs_update_page_controls(d);
    if (d->confirm_mode) cs_set_confirm_controls(d, 1);
}

static void cs_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    CustomData *d = s->data;
    gui_draw_default_background(g);
    sl_draw(&d->list, g, mx, my);
    font_draw_centered(i18n("options.customizeTitle"), s->width / 2, 2, 0xFFFFFF);
    font_draw_centered(d->subtitle, s->width / 2, 12, 0xFFFFFF);
    font_draw_centered(i18n(d->page == 0 ? "createWorld.customize.custom.page0" : d->page == 1 ? "createWorld.customize.custom.page1"
                            : d->page == 2 ? "createWorld.customize.custom.page2" : "createWorld.customize.custom.page3"),
                       s->width / 2, 22, 0xFFFFFF);
    bl_draw(&d->buttons, mx, my);
    if (d->confirm_mode) {
        gui_draw_rect(0, 0, s->width, s->height, 0x80000000u);
        gui_draw_rect(s->width / 2 - 91, 99, s->width / 2 + 91, 100, 0xFFE0E0E0u);
        gui_draw_rect(s->width / 2 - 91, 185, s->width / 2 + 91, 186, 0xFFA0A0A0u);
        gui_draw_rect(s->width / 2 - 91, 99, s->width / 2 - 90, 186, 0xFFE0E0E0u);
        gui_draw_rect(s->width / 2 + 90, 99, s->width / 2 + 91, 186, 0xFFA0A0A0u);
        gui_draw_rect(s->width / 2 - 90, 100, s->width / 2 + 90, 185, 0xFF202020u);
        font_draw_centered(i18n("createWorld.customize.custom.confirmTitle"), s->width / 2, 105, 0xFFFFFF);
        font_draw_centered(i18n("createWorld.customize.custom.confirm1"), s->width / 2, 125, 0xFFFFFF);
        font_draw_centered(i18n("createWorld.customize.custom.confirm2"), s->width / 2, 135, 0xFFFFFF);
        Button *b;
        if ((b = bl_find(&d->buttons, 306))) button_draw(b, mx, my);
        if ((b = bl_find(&d->buttons, 307))) button_draw(b, mx, my);
    }
}

static void cs_tick(Screen *s, Game *g) {
    (void)g;
    CustomData *d = s->data;
    for (int r = 0; r < d->nrows; r++)
        for (int c = 0; c < 2; c++) {
            const CEntry *e = cs_entry(d, r, c);
            if (e && e->kind == E_EDIT) textfield_tick(&d->edit[r][c]);
        }
}

/* applies an edit box value (GuiCustomizeWorldScreen.setEntryValue(int, String)) */
static void cs_apply_edit(CustomData *d, int row, int col) {
    const CEntry *e = cs_entry(d, row, col);
    if (!e || e->kind != E_EDIT) return;
    float v = (float)atof(d->edit[row][col].text);
    float clamped = clampf(v, e->min, e->max);
    cs_set(&d->settings, e->id, clamped);
    if (clamped != v && v != 0.0f) {
        char out[64];
        cs_format(e->id, clamped, out, sizeof out);
        textfield_set(&d->edit[row][col], out);
    }
    if (!cs_settings_equal(&d->settings, &d->defaults)) d->settings_modified = 1;
}

static void cs_restore_defaults(Screen *s, CustomData *d) {
    gen_settings_defaults(&d->settings);
    cs_build_page(s, d);
    d->settings_modified = 0;
}

/* deterministic per-screen randomiser (GuiCustomizeWorldScreen uses java.util.Random) */
static uint32_t cs_rand_state = 0x2545F491u;
static float cs_rand_float(void) {
    cs_rand_state = cs_rand_state * 1664525u + 1013904223u;
    return (float)((cs_rand_state >> 8) & 0xFFFFFF) / (float)0x1000000;
}

static void cs_randomize(Screen *s, CustomData *d) {
    for (int r = 0; r < d->nrows; r++)
        for (int c = 0; c < 2; c++) {
            const CEntry *e = cs_entry(d, r, c);
            if (!e) continue;
            if (e->kind == E_SLIDER) {
                float f = d->slider[r][c].value * (0.75f + cs_rand_float() * 0.5f) + (cs_rand_float() * 0.1f - 0.05f);
                d->slider[r][c].value = clampf(f, 0.0f, 1.0f);
                cs_set(&d->settings, e->id, e->min + (e->max - e->min) * d->slider[r][c].value);
                cs_entry_label(d, e, d->slider[r][c].b.label, sizeof d->slider[r][c].b.label);
            } else if (e->kind == E_TOGGLE) {
                cs_set(&d->settings, e->id, cs_rand_float() < 0.5f ? 0.0f : 1.0f);
                cs_entry_label(d, e, d->slider[r][c].b.label, sizeof d->slider[r][c].b.label);
            }
        }
    if (!cs_settings_equal(&d->settings, &d->defaults)) d->settings_modified = 1;
    (void)s;
}

static void cs_world_action(Screen *s, Game *g, Button *b) {   /* GuiCustomizeWorldScreen.actionPerformed */
    CustomData *d = s->data;
    switch (b->id) {
    case 300: {
        char json[4096];
        cs_to_json(&d->settings, json, sizeof json);
        gui_create_world_set_options(json);
        snprintf(g_custom_json, sizeof g_custom_json, "%s", json);
        game_display_screen(g, screen_create_world_resume());
        return;
    }
    case 305: {   /* the presets screen, which comes back to this one with its page, scroll and flag */
        cs_to_json(&d->settings, g_custom_json, sizeof g_custom_json);
        g_cs_parent.valid = 1;
        g_cs_parent.page = d->page;
        g_cs_parent.amount = d->list.amount;
        g_cs_parent.modified = d->settings_modified;
        game_display_screen(g, screen_customize_presets());
        return;
    }
    case 301: cs_randomize(s, d); break;
    case 302: if (d->page > 0) { d->page--; d->list.amount = 0; cs_build_page(s, d); } break;
    case 303: if (d->page < 3) { d->page++; d->list.amount = 0; cs_build_page(s, d); } break;
    case 304:
        if (d->settings_modified) { d->confirm_mode = 304; cs_set_confirm_controls(d, 1); }
        break;
    case 306:
        if (d->confirm_mode == 304) cs_restore_defaults(s, d);
        d->confirm_mode = 0;
        d->confirm_dismissed = 1;
        cs_set_confirm_controls(d, 0);
        break;
    case 307:
        d->confirm_mode = 0;
        d->confirm_dismissed = 1;
        cs_set_confirm_controls(d, 0);
        break;
    default: break;
    }
    cs_update_page_controls(d);
    Button *def = bl_find(&d->buttons, 304);
    if (def && !d->confirm_mode) def->enabled = d->settings_modified;
    return;
}

static void cs_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    CustomData *d = s->data;
    /* GuiCustomizeWorldScreen.mouseClicked: super.mouseClicked, then - [forgegui5] whatever the loop did, unless it
     * left a confirmation up or just dismissed one - the list's mouseClicked */
    if (bl_press(&d->buttons, x, y, button, cs_world_action) == 2) return;
    if (d->confirm_mode || d->confirm_dismissed) return;
    ScrollList *l = &d->list;
    l->mouse_x = x;
    if (!sl_mouse_in_bounds(l, y)) return;
    int idx = sl_index_at(l, x, y);
    if (idx < 0) return;
    for (int c = 0; c < 2; c++) {
        const CEntry *e = cs_entry(d, idx, c);
        if (!e) continue;
        int ey = sl_entry_y(l, idx);
        if (e->kind == E_EDIT) {
            d->edit[idx][c].y = ey;
            textfield_click(&d->edit[idx][c], x, y, button);
            if (d->edit[idx][c].focused) { d->focused_row = idx; d->focused_col = c; }
            continue;
        }
        if (e->kind == E_LABEL) continue;
        Slider *sl = &d->slider[idx][c];
        sl->b.y = ey;
        if (!button_hit(&sl->b, x, y)) continue;
        if (e->kind == E_TOGGLE) {
            cs_set(&d->settings, e->id, cs_get(&d->settings, e->id) != 0 ? 0.0f : 1.0f);
            cs_entry_label(d, e, sl->b.label, sizeof sl->b.label);
            gui_play_click();
        } else {
            sl->value = clampf((float)(x - (sl->b.x + 4)) / (float)(sl->b.w - 8), 0.0f, 1.0f);
            cs_set(&d->settings, e->id, e->min + (e->max - e->min) * sl->value);
            cs_entry_label(d, e, sl->b.label, sizeof sl->b.label);
            sl->dragging = 1;
        }
        if (!cs_settings_equal(&d->settings, &d->defaults)) d->settings_modified = 1;
        Button *def = bl_find(&d->buttons, 304);
        if (def) def->enabled = d->settings_modified;
        l->enabled = 0;
        break;
    }
}

static void cs_mouse_up(Screen *s, Game *g, int x, int y, int button) {
    (void)g; (void)x; (void)y; (void)button;
    CustomData *d = s->data;
    if (d->confirm_dismissed) { d->confirm_dismissed = 0; return; }
    for (int r = 0; r < d->nrows; r++)
        for (int c = 0; c < 2; c++) d->slider[r][c].dragging = 0;
    if (!d->confirm_mode) d->list.enabled = 1;
}

static void cs_key(Screen *s, Game *g, int key, uint32_t chr) {
    CustomData *d = s->data;
    if (key == KEY_ESCAPE) { game_display_screen(g, NULL); return; }   /* super.keyTyped first: to the title screen */
    if (d->confirm_mode) return;
    for (int r = 0; r < d->nrows; r++)
        for (int c = 0; c < 2; c++) {
            const CEntry *e = cs_entry(d, r, c);
            if (!e || e->kind != E_EDIT || !d->edit[r][c].focused) continue;
            if (textfield_key(&d->edit[r][c], key, chr)) { cs_apply_edit(d, r, c); return; }
        }
}

static void cs_wheel(Screen *s, Game *g, int delta) { (void)g; sl_wheel(&((CustomData *)s->data)->list, delta); }

static const ScreenClass CUSTOMIZE_CLASS = {.name = "GuiCustomizeWorldScreen", .init = cs_init, .draw = cs_draw,
    .tick = cs_tick, .key = cs_key, .mouse_down = cs_mouse_down, .mouse_up = cs_mouse_up, .wheel = cs_wheel,
    .close = customize_close, .pauses_game = 1};

Screen *screen_customize_world(const char *settings) {
    CustomData *d = xcalloc(1, sizeof *d);
    gen_settings_defaults(&d->defaults);
    gen_settings_parse(&d->settings, settings);
    d->settings_modified = !cs_settings_equal(&d->settings, &d->defaults);
    snprintf(g_custom_json, sizeof g_custom_json, "%s", settings ? settings : "");
    return screen_new(&CUSTOMIZE_CLASS, d);
}

/* ================================================================== GuiScreenCustomizePresets
 * Vanilla's seven presets, each its 32 x 32 picture from textures/gui/presets and the settings its JSON gives
 * (ChunkGeneratorSettings.Factory.jsonToFactory: what a preset leaves out keeps its default), shown and exported as
 * Factory.toString writes them. The names are I18n.format'ed once, when the class is first loaded, as vanilla's
 * static initializer does. */
typedef struct { const char *name_key, *texture, *json; } CustomPreset;

static const CustomPreset CUSTOM_PRESETS[] = {
    {"createWorld.customize.custom.preset.waterWorld", "textures/gui/presets/water.png",
     "{ \"coordinateScale\":684.412, \"heightScale\":684.412, \"upperLimitScale\":512.0, "
     "\"lowerLimitScale\":512.0, \"depthNoiseScaleX\":200.0, \"depthNoiseScaleZ\":200.0, "
     "\"depthNoiseScaleExponent\":0.5, \"mainNoiseScaleX\":5000.0, \"mainNoiseScaleY\":1000.0, "
     "\"mainNoiseScaleZ\":5000.0, \"baseSize\":8.5, \"stretchY\":8.0, \"biomeDepthWeight\":2.0, "
     "\"biomeDepthOffset\":0.5, \"biomeScaleWeight\":2.0, \"biomeScaleOffset\":0.375, \"useCaves\":true, "
     "\"useDungeons\":true, \"dungeonChance\":8, \"useStrongholds\":true, \"useVillages\":true, "
     "\"useMineShafts\":true, \"useTemples\":true, \"useRavines\":true, \"useWaterLakes\":true, "
     "\"waterLakeChance\":4, \"useLavaLakes\":true, \"lavaLakeChance\":80, \"useLavaOceans\":false, "
     "\"seaLevel\":255 }"},
    {"createWorld.customize.custom.preset.isleLand", "textures/gui/presets/isles.png",
     "{\"coordinateScale\":3000.0, \"heightScale\":6000.0, \"upperLimitScale\":250.0, "
     "\"lowerLimitScale\":512.0, \"depthNoiseScaleX\":200.0, \"depthNoiseScaleZ\":200.0, "
     "\"depthNoiseScaleExponent\":0.5, \"mainNoiseScaleX\":80.0, \"mainNoiseScaleY\":160.0, "
     "\"mainNoiseScaleZ\":80.0, \"baseSize\":8.5, \"stretchY\":10.0, \"biomeDepthWeight\":1.0, "
     "\"biomeDepthOffset\":0.0, \"biomeScaleWeight\":1.0, \"biomeScaleOffset\":0.0, \"useCaves\":true, "
     "\"useDungeons\":true, \"dungeonChance\":8, \"useStrongholds\":true, \"useVillages\":true, "
     "\"useMineShafts\":true, \"useTemples\":true, \"useRavines\":true, \"useWaterLakes\":true, "
     "\"waterLakeChance\":4, \"useLavaLakes\":true, \"lavaLakeChance\":80, \"useLavaOceans\":false, "
     "\"seaLevel\":63 }"},
    {"createWorld.customize.custom.preset.caveDelight", "textures/gui/presets/delight.png",
     "{\"coordinateScale\":684.412, \"heightScale\":684.412, \"upperLimitScale\":512.0, "
     "\"lowerLimitScale\":512.0, \"depthNoiseScaleX\":200.0, \"depthNoiseScaleZ\":200.0, "
     "\"depthNoiseScaleExponent\":0.5, \"mainNoiseScaleX\":5000.0, \"mainNoiseScaleY\":1000.0, "
     "\"mainNoiseScaleZ\":5000.0, \"baseSize\":8.5, \"stretchY\":5.0, \"biomeDepthWeight\":2.0, "
     "\"biomeDepthOffset\":1.0, \"biomeScaleWeight\":4.0, \"biomeScaleOffset\":1.0, \"useCaves\":true, "
     "\"useDungeons\":true, \"dungeonChance\":8, \"useStrongholds\":true, \"useVillages\":true, "
     "\"useMineShafts\":true, \"useTemples\":true, \"useRavines\":true, \"useWaterLakes\":true, "
     "\"waterLakeChance\":4, \"useLavaLakes\":true, \"lavaLakeChance\":80, \"useLavaOceans\":false, "
     "\"seaLevel\":63 }"},
    {"createWorld.customize.custom.preset.mountains", "textures/gui/presets/madness.png",
     "{\"coordinateScale\":738.41864, \"heightScale\":157.69133, \"upperLimitScale\":801.4267, "
     "\"lowerLimitScale\":1254.1643, \"depthNoiseScaleX\":374.93652, \"depthNoiseScaleZ\":288.65228, "
     "\"depthNoiseScaleExponent\":1.2092624, \"mainNoiseScaleX\":1355.9908, \"mainNoiseScaleY\":745.5343, "
     "\"mainNoiseScaleZ\":1183.464, \"baseSize\":1.8758626, \"stretchY\":1.7137525, "
     "\"biomeDepthWeight\":1.7553768, \"biomeDepthOffset\":3.4701107, \"biomeScaleWeight\":1.0, "
     "\"biomeScaleOffset\":2.535211, \"useCaves\":true, \"useDungeons\":true, \"dungeonChance\":8, "
     "\"useStrongholds\":true, \"useVillages\":true, \"useMineShafts\":true, \"useTemples\":true, "
     "\"useRavines\":true, \"useWaterLakes\":true, \"waterLakeChance\":4, \"useLavaLakes\":true, "
     "\"lavaLakeChance\":80, \"useLavaOceans\":false, \"seaLevel\":63 }"},
    {"createWorld.customize.custom.preset.drought", "textures/gui/presets/drought.png",
     "{\"coordinateScale\":684.412, \"heightScale\":684.412, \"upperLimitScale\":512.0, "
     "\"lowerLimitScale\":512.0, \"depthNoiseScaleX\":200.0, \"depthNoiseScaleZ\":200.0, "
     "\"depthNoiseScaleExponent\":0.5, \"mainNoiseScaleX\":1000.0, \"mainNoiseScaleY\":3000.0, "
     "\"mainNoiseScaleZ\":1000.0, \"baseSize\":8.5, \"stretchY\":10.0, \"biomeDepthWeight\":1.0, "
     "\"biomeDepthOffset\":0.0, \"biomeScaleWeight\":1.0, \"biomeScaleOffset\":0.0, \"useCaves\":true, "
     "\"useDungeons\":true, \"dungeonChance\":8, \"useStrongholds\":true, \"useVillages\":true, "
     "\"useMineShafts\":true, \"useTemples\":true, \"useRavines\":true, \"useWaterLakes\":true, "
     "\"waterLakeChance\":4, \"useLavaLakes\":true, \"lavaLakeChance\":80, \"useLavaOceans\":false, "
     "\"seaLevel\":20 }"},
    {"createWorld.customize.custom.preset.caveChaos", "textures/gui/presets/chaos.png",
     "{\"coordinateScale\":684.412, \"heightScale\":684.412, \"upperLimitScale\":2.0, "
     "\"lowerLimitScale\":64.0, \"depthNoiseScaleX\":200.0, \"depthNoiseScaleZ\":200.0, "
     "\"depthNoiseScaleExponent\":0.5, \"mainNoiseScaleX\":80.0, \"mainNoiseScaleY\":160.0, "
     "\"mainNoiseScaleZ\":80.0, \"baseSize\":8.5, \"stretchY\":12.0, \"biomeDepthWeight\":1.0, "
     "\"biomeDepthOffset\":0.0, \"biomeScaleWeight\":1.0, \"biomeScaleOffset\":0.0, \"useCaves\":true, "
     "\"useDungeons\":true, \"dungeonChance\":8, \"useStrongholds\":true, \"useVillages\":true, "
     "\"useMineShafts\":true, \"useTemples\":true, \"useRavines\":true, \"useWaterLakes\":true, "
     "\"waterLakeChance\":4, \"useLavaLakes\":true, \"lavaLakeChance\":80, \"useLavaOceans\":false, "
     "\"seaLevel\":6 }"},
    {"createWorld.customize.custom.preset.goodLuck", "textures/gui/presets/luck.png",
     "{\"coordinateScale\":684.412, \"heightScale\":684.412, \"upperLimitScale\":512.0, "
     "\"lowerLimitScale\":512.0, \"depthNoiseScaleX\":200.0, \"depthNoiseScaleZ\":200.0, "
     "\"depthNoiseScaleExponent\":0.5, \"mainNoiseScaleX\":80.0, \"mainNoiseScaleY\":160.0, "
     "\"mainNoiseScaleZ\":80.0, \"baseSize\":8.5, \"stretchY\":12.0, \"biomeDepthWeight\":1.0, "
     "\"biomeDepthOffset\":0.0, \"biomeScaleWeight\":1.0, \"biomeScaleOffset\":0.0, \"useCaves\":true, "
     "\"useDungeons\":true, \"dungeonChance\":8, \"useStrongholds\":true, \"useVillages\":true, "
     "\"useMineShafts\":true, \"useTemples\":true, \"useRavines\":true, \"useWaterLakes\":true, "
     "\"waterLakeChance\":4, \"useLavaLakes\":true, \"lavaLakeChance\":80, \"useLavaOceans\":true, "
     "\"seaLevel\":40 }"},
};
#define CUSTOM_PRESET_COUNT ((int)(sizeof CUSTOM_PRESETS / sizeof CUSTOM_PRESETS[0]))
static char g_preset_names[CUSTOM_PRESET_COUNT][128];

typedef struct {
    ButtonList buttons;
    ScrollList list;
    TextField export;
} CustomPresetsData;

static void cp_update_validity(CustomPresetsData *d) {   /* updateButtonValidity: hasValidSelection */
    Button *b = bl_find(&d->buttons, 0);
    if (b) b->enabled = (d->list.selected > -1 && d->list.selected < CUSTOM_PRESET_COUNT) || strlen(d->export.text) > 1;   /* (the JSON is ASCII) */
}

/* ListPreset.blitIcon: a light top and left edge, a darker bottom and right one, the picture inside */
static void cp_blit_icon(int x, int y, const char *texture) {
    int n3 = x + 5;
    gui_draw_rect(n3 - 1, y - 1, n3 + 32 + 1, y, 0xFFE0E0E0u);              /* drawHorizontalLine(n3 - 1, n3 + 32, y - 1) */
    gui_draw_rect(n3 - 1, y + 32, n3 + 32 + 1, y + 33, 0xFFA0A0A0u);        /* drawHorizontalLine(.., y + 32) */
    gui_draw_rect(n3 - 1, y, n3, y + 32, 0xFFE0E0E0u);                      /* drawVerticalLine(n3 - 1, y - 1, y + 32) */
    gui_draw_rect(n3 + 32, y, n3 + 33, y + 32, 0xFFA0A0A0u);                /* drawVerticalLine(n3 + 32, ..) */
    glColor4f(1, 1, 1, 1);
    tex_bind(texture);
    glBegin(GL_QUADS);
    glTexCoord2f(0, 1); glVertex2i(n3, y + 32);
    glTexCoord2f(1, 1); glVertex2i(n3 + 32, y + 32);
    glTexCoord2f(1, 0); glVertex2i(n3 + 32, y);
    glTexCoord2f(0, 0); glVertex2i(n3, y);
    glEnd();
}

static void cp_draw_entry(ScrollList *l, int index, int x, int y, int w, int h, int mx, int my, int hovered) {
    (void)l; (void)w; (void)h; (void)mx; (void)my; (void)hovered;
    cp_blit_icon(x, y, CUSTOM_PRESETS[index].texture);
    font_draw_shadow(g_preset_names[index], (float)(x + 32 + 10), (float)(y + 14), 0xFFFFFF);
}

/* the preset's settings as Factory.toString writes them */
static void cp_preset_json(int index, char *out, size_t n) {
    GenSettings gs;
    gen_settings_parse(&gs, CUSTOM_PRESETS[index].json);
    cs_to_json(&gs, out, n);
}

static void cp_init(Screen *s, Game *g) {
    (void)g;
    CustomPresetsData *d = s->data;
    bl_clear(&d->buttons);
    /* initGui: a new field (setText(parent.saveValues())) and a new list every time, as vanilla's initGui makes them */
    textfield_init(&d->export, 50, 40, s->width - 100, 20, 2000);
    textfield_set(&d->export, g_custom_json);
    sl_init(&d->list, s->width, s->height, 80, s->height - 32, 38, 220, s->width / 2 + 124);
    d->list.selected = -1;
    d->list.ctx = d;
    d->list.draw_entry = cp_draw_entry;
    d->list.size = CUSTOM_PRESET_COUNT;
    bl_add(&d->buttons, 0, s->width / 2 - 102, s->height - 27, 100, 20, i18n("createWorld.customize.presets.select"));
    bl_add(&d->buttons, 1, s->width / 2 + 3, s->height - 27, 100, 20, i18n("gui.cancel"));
    cp_update_validity(d);
}

static void cp_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    CustomPresetsData *d = s->data;
    gui_draw_default_background(g);
    sl_draw(&d->list, g, mx, my);   /* (ListPreset.drawBackground draws nothing) */
    font_draw_centered(i18n("createWorld.customize.custom.presets.title"), s->width / 2, 8, 0xFFFFFF);
    gui_draw_string(i18n("createWorld.customize.presets.share"), 50, 30, 0xA0A0A0);
    gui_draw_string(i18n("createWorld.customize.presets.list"), 50, 70, 0xA0A0A0);
    textfield_draw(&d->export);
    bl_draw(&d->buttons, mx, my);
}

static void cp_tick(Screen *s, Game *g) { (void)g; textfield_tick(&((CustomPresetsData *)s->data)->export); }

/* back to the GuiCustomizeWorldScreen it came from: loadValues(text) on Select, unchanged on Cancel */
static void cp_back(Game *g, const char *json) {
    Screen *p = screen_customize_world(json);
    CustomData *cd = p->data;
    if (g_cs_parent.valid) {
        cd->page = g_cs_parent.page;
        cd->list.amount = g_cs_parent.amount;
        cd->settings_modified = g_cs_parent.modified;
    }
    game_display_screen(g, p);
}

static void cp_action(Screen *s, Game *g, Button *b) {   /* GuiScreenCustomizePresets.actionPerformed */
    CustomPresetsData *d = s->data;
    if (b->id == 0) cp_back(g, d->export.text);
    else if (b->id == 1) cp_back(g, g_custom_json);
}

/* GuiScreenCustomizePresets: mouseClicked - export.mouseClicked, then super.mouseClicked - and then handleMouseInput's
 * list.handleMouseInput: [forgegui5] field, buttons, list, the list whatever the loop did */
static void cp_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    CustomPresetsData *d = s->data;
    (void)g;
    textfield_click(&d->export, x, y, button);
    if (bl_press(&d->buttons, x, y, button, cp_action) == 2) return;
    ScrollList *l = &d->list;
    l->mouse_x = x;
    if (button == 0 && sl_mouse_in_bounds(l, y)) {
        int idx = sl_index_at(l, x, y);
        if (idx >= 0) {   /* elementClicked */
            char json[4096];
            l->selected = idx;
            l->enabled = 0;
            cp_update_validity(d);
            cp_preset_json(idx, json, sizeof json);
            textfield_set(&d->export, json);
        }
    }
}

static void cp_mouse_up(Screen *s, Game *g, int x, int y, int button) {
    (void)g; (void)x; (void)y;
    if (button == 0) ((CustomPresetsData *)s->data)->list.enabled = 1;
}

/* keyTyped: the field first, then GuiScreen.keyTyped - Escape closes to nothing, which with no world is the title
 * screen */
static void cp_key(Screen *s, Game *g, int key, uint32_t chr) {
    CustomPresetsData *d = s->data;
    if (textfield_key(&d->export, key, chr)) return;
    if (key == KEY_ESCAPE) game_display_screen(g, NULL);
}

static void cp_wheel(Screen *s, Game *g, int delta) { (void)g; sl_wheel(&((CustomPresetsData *)s->data)->list, delta); }

static const ScreenClass CUSTOM_PRESETS_CLASS = {.name = "GuiScreenCustomizePresets", .init = cp_init, .draw = cp_draw,
    .tick = cp_tick, .key = cp_key, .mouse_down = cp_mouse_down, .mouse_up = cp_mouse_up, .wheel = cp_wheel,
    .close = customize_close, .pauses_game = 1};

Screen *screen_customize_presets(void) {
    static int named;
    if (!named) {   /* the static initializer's I18n.format, once */
        named = 1;
        for (int i = 0; i < CUSTOM_PRESET_COUNT; i++) snprintf(g_preset_names[i], sizeof g_preset_names[i], "%s", i18n(CUSTOM_PRESETS[i].name_key));
    }
    CustomPresetsData *d = xcalloc(1, sizeof *d);
    return screen_new(&CUSTOM_PRESETS_CLASS, d);
}
