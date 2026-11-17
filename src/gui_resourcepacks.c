/* gui_resourcepacks.c - the resource pack screens and the reload:
 *   ResourcePackRepository construction (the packs of options.txt's resourcePacks, incompatible ones only when also
 *   listed in incompatibleResourcePacks), Minecraft.refreshResources (every resource listener reloads: language,
 *   textures, sounds, fonts, colour maps, models and the block atlas, then the chunk renderers), and
 *   GuiScreenResourcePacks with GuiResourcePackAvailable / GuiResourcePackSelected and the ResourcePackListEntry
 *   rows (Found / Default): the arrows move a pack between the lists and up or down, "Done" stores the order and
 *   reloads, "Open Resource Pack Folder" hands the folder to the platform opener. The pack files themselves are read
 *   by assets.c. */
#include "gui_screens.h"
#include "assets.h"
#include "textures.h"
#include "model.h"
#include "sound.h"
#include "render.h"
#include "net.h"
#include <stdlib.h>
#include <string.h>

void particles_clear(void);            /* particles.c: particles keep sprite pointers of the old atlas */

/* ================================================================== ResourcePackRepository / refreshResources */
static int pack_listed_in(char (*names)[256], int n, const char *name) {
    for (int i = 0; i < n; i++) if (!strcmp(names[i], name)) return 1;
    return 0;
}

/* new ResourcePackRepository(dir, ..., gameSettings): selects the packs named in options.txt; a pack whose format is
 * not 3 and that is not in incompatibleResourcePacks is dropped from the option (with a warning) */
void resourcepacks_init(Game *g) {
    assets_packs_rescan(g->game_dir);
    AssetPack *active[OPT_MAX_PACKS];
    int n = 0;
    for (int i = 0; i < g_options.resource_pack_count; i++) {
        const char *name = g_options.resource_packs[i];
        int removed = 0;
        for (int k = 0; k < assets_pack_count(); k++) {
            AssetPack *pk = assets_pack_at(k);
            if (strcmp(pk->name, name)) continue;
            if (pk->format == 3 || pack_listed_in(g_options.incompatible_packs, g_options.incompatible_pack_count, name)) {
                if (n < OPT_MAX_PACKS) active[n++] = pk;
                break;
            }
            log_warn("Removed selected resource pack %s because it's no longer compatible", name);
            removed = 1;
        }
        if (removed) {
            memmove(g_options.resource_packs[i], g_options.resource_packs[i + 1],
                    sizeof g_options.resource_packs[0] * (size_t)(g_options.resource_pack_count - i - 1));
            g_options.resource_pack_count--;
            i--;
        }
    }
    assets_set_active_packs(active, n);
}

/* Minecraft.refreshResources: the listeners in their registration order (LanguageManager, TextureManager,
 * SoundHandler, the two FontRenderers, the colour maps, ModelManager / RenderItem / BlockRendererDispatcher), then
 * RenderGlobal.loadRenderers. A failed atlas stitch drops every pack, like the RuntimeException fallback. */
/* SC_TIMELOG=1: how long each listener of a reload took, on one line at the end */
static void reload_time(char *buf, size_t n, const char *step, double *last) {
    double now = plat_time();
    size_t l = strlen(buf);
    if (l < n) snprintf(buf + l, n - l, " %s %.0f", step, (now - *last) * 1e3);
    *last = now;
}

void game_refresh_resources(Game *g) {
    int timelog = getenv("SC_TIMELOG") != NULL;
    char tl[512] = "";
    double t0 = plat_time(), tlast = t0;
    /* the model loader's default files, read on workers while the meshing stops and the listeners before it run
     * (assets.c): the default resources do not depend on which packs are selected */
    assets_prefetch_models();
    AssetPack *active[OPT_MAX_PACKS];
    int n = assets_active_pack_count();
    for (int i = 0; i < n && i < OPT_MAX_PACKS; i++) active[i] = assets_active_pack_at(i);
    chunks_quiesce();                     /* no section is being meshed with what is about to be freed */
    if (timelog) reload_time(tl, sizeof tl, "quiesce", &tlast);
    assets_set_active_packs(active, n);   /* new generation: the private caches rebuild */
    for (int attempt = 0; attempt < 2; attempt++) {
        i18n_load(g_options.lang);
        if (timelog) reload_time(tl, sizeof tl, "lang", &tlast);
        tex_reload_all();
        if (timelog) reload_time(tl, sizeof tl, "textures", &tlast);
        sound_reload();
        if (timelog) reload_time(tl, sizeof tl, "sounds", &tlast);
        font_init(gui_is_unicode());
        biome_colors_init();
        particles_clear();
        if (timelog) reload_time(tl, sizeof tl, "fonts+colours", &tlast);
        models_set_mipmap_levels(g_options.mipmap_levels);   /* TextureMap.setMipmapLevels, before the stitch */
        int ok = models_init();
        if (timelog) reload_time(tl, sizeof tl, "models", &tlast);
        if (ok) break;
        log_warn("Caught error stitching, removing all assigned resourcepacks");
        assets_set_active_packs(NULL, 0);
        g_options.resource_pack_count = g_options.incompatible_pack_count = 0;
        gui_save_options(g);
    }
    models_upload_atlas(g_options.mipmap_levels);
    if (timelog) reload_time(tl, sizeof tl, "atlas upload", &tlast);
    if (g->world) {
        RenderSettings rs = {g_options.render_distance, g_options.ao, g_options.fancy_graphics, g_options.mipmap_levels, 1};
        chunks_settings_changed(&rs);
    }
    if (timelog) log_info("reload: %.0f ms (ms:%s)", (plat_time() - t0) * 1e3, tl);
}

/* ================================================================== GuiScreenResourcePacks */
enum { ENTRY_FOUND, ENTRY_DEFAULT };
typedef struct { int kind; AssetPack *pk; } PackEntry;

#define MAX_ENTRIES 130
typedef struct {
    PackEntry avail[MAX_ENTRIES], sel[MAX_ENTRIES];
    int n_avail, n_sel;
    int changed;
    ScrollList lists[2];              /* 0 GuiResourcePackAvailable, 1 GuiResourcePackSelected */
    ButtonList buttons;
    const ScreenClass *parent, *grandparent;
    PackEntry pending;                /* the incompatible pack waiting for the GuiYesNo */
    int pending_insert, in_yesno;
} PacksState;

/* the screen object outlives a trip to the incompatibility GuiYesNo (vanilla re-displays the same GuiScreen) */
static PacksState *g_packs;

/* ResourcePackRepository.Entry.bindTexturePackIcon: pack.png, else textures/misc/unknown_pack.png (one texture per
 * entry, made on first use) */
static struct { AssetPack *pk; GLuint tex; } g_icons[MAX_ENTRIES];
static int g_icon_count;
static GLuint g_default_icon;

static void bind_icon(const PackEntry *e) {
    if (e->kind == ENTRY_DEFAULT) {
        /* ResourcePackListEntryServer(default pack): DefaultResourcePack.getPackImage, else TextureUtil.MISSING_TEXTURE */
        if (!g_default_icon) {
            char path[1100];
            snprintf(path, sizeof path, "%s/resources/pack.png", assets_root());
            size_t len;
            uint8_t *d = file_read(path, &len);
            int w = 0, h = 0;
            uint8_t *img = d ? png_decode(d, len, &w, &h) : NULL;
            free(d);
            uint8_t missing[16 * 16 * 4];
            if (!img) {
                for (int y = 0; y < 16; y++)
                    for (int x = 0; x < 16; x++) {
                        uint8_t *p = missing + (y * 16 + x) * 4;
                        int magenta = (x < 8) == (y < 8);
                        p[0] = magenta ? 0xF8 : 0; p[1] = 0; p[2] = magenta ? 0xF8 : 0; p[3] = 255;
                    }
                w = h = 16;
            }
            g_default_icon = tex_create(img ? img : missing, w, h, 0, 0).id;
            free(img);
        }
        glBindTexture(GL_TEXTURE_2D, g_default_icon);
        return;
    }
    for (int i = 0; i < g_icon_count; i++) if (g_icons[i].pk == e->pk) { glBindTexture(GL_TEXTURE_2D, g_icons[i].tex); return; }
    int w, h;
    uint8_t *img = assets_pack_icon(e->pk, &w, &h);
    if (!img) img = tex_pixels("textures/misc/unknown_pack.png", &w, &h);
    GLuint id = 0;
    if (img) id = tex_create(img, w, h, 0, 0).id;
    free(img);
    if (g_icon_count < MAX_ENTRIES) { g_icons[g_icon_count].pk = e->pk; g_icons[g_icon_count++].tex = id; }
    glBindTexture(GL_TEXTURE_2D, id);
}

static int entry_format(const PackEntry *e) { return e->kind == ENTRY_FOUND ? e->pk->format : 3; }
static int shows_overlay(const PackEntry *e) { return e->kind == ENTRY_FOUND; }   /* showHoverOverlay */

static const char *entry_name(const PackEntry *e) { return e->kind == ENTRY_FOUND ? e->pk->name : "Default"; }

/* getTexturePackDescription / ResourcePackListEntryServer.getResourcePackDescription */
static void entry_description(const PackEntry *e, char *out, size_t n) {
    if (e->kind == ENTRY_FOUND) {
        const JVal *d = assets_pack_description(e->pk);
        if (!d) { snprintf(out, n, "\xC2\xA7" "cInvalid pack.mcmeta (or missing 'pack' section)"); return; }
        char *s = net_text_format(d);
        snprintf(out, n, "%s", s ? s : "");
        free(s);
        return;
    }
    static char cached[512];
    static int cached_ok;
    if (!cached_ok) {
        size_t len;
        uint8_t *txt = assets_load_index_object("pack.mcmeta", &len);   /* ResourceIndex.getPackMcmeta */
        JVal *j = txt ? json_parse((const char *)txt) : NULL;
        free(txt);
        const JVal *sec = j ? json_get(j, "pack") : NULL, *d = sec ? json_get(sec, "description") : NULL;
        char *s = d ? net_text_format(d) : NULL;
        if (s) snprintf(cached, sizeof cached, "%s", s);
        else snprintf(cached, sizeof cached, "\xC2\xA7" "cMissing pack.mcmeta :(");
        free(s);
        json_free(j);
        cached_ok = 1;
    }
    snprintf(out, n, "%s", cached);
}

static PackEntry *list_entries(PacksState *st, int which, int *count) {
    *count = which ? st->n_sel : st->n_avail;
    return which ? st->sel : st->avail;
}

static int in_selected(PacksState *st, const PackEntry *e) { return e >= st->sel && e < st->sel + st->n_sel; }

static void list_remove(PackEntry *arr, int *n, int i) {
    memmove(arr + i, arr + i + 1, sizeof arr[0] * (size_t)(*n - i - 1));
    (*n)--;
}

static void list_insert(PackEntry *arr, int *n, int at, PackEntry e) {
    if (*n >= MAX_ENTRIES) return;
    if (at > *n) at = *n;
    memmove(arr + at + 1, arr + at, sizeof arr[0] * (size_t)(*n - at));
    arr[at] = e;
    (*n)++;
}

/* canMoveRight / canMoveLeft / canMoveUp / canMoveDown */
static int can_right(PacksState *st, const PackEntry *e) { return shows_overlay(e) && !in_selected(st, e); }
static int can_left(PacksState *st, const PackEntry *e) { return shows_overlay(e) && in_selected(st, e); }
static int can_up(PacksState *st, const PackEntry *e, int which, int idx) {
    int n;
    PackEntry *arr = list_entries(st, which, &n);
    (void)e;
    return idx > 0 && shows_overlay(&arr[idx - 1]);
}
static int can_down(PacksState *st, const PackEntry *e, int which, int idx) {
    int n;
    PackEntry *arr = list_entries(st, which, &n);
    (void)e;
    return idx >= 0 && idx < n - 1 && shows_overlay(&arr[idx + 1]);
}

/* ResourcePackListEntry.drawEntry */
static void draw_entry(ScrollList *l, int index, int x, int y, int w, int h, int mx, int my, int hovered) {
    PacksState *st = g_packs;
    int which = l == &st->lists[1];
    int n;
    PackEntry *arr = list_entries(st, which, &n);
    if (index >= n) return;
    PackEntry *e = &arr[index];
    int fmt = entry_format(e);
    if (fmt != 3) {
        glColor4f(1, 1, 1, 1);
        gui_draw_rect(x - 1, y - 1, x + w - 9, y + h + 1, 0xFF770000u);
    }
    glEnable(GL_TEXTURE_2D);
    bind_icon(e);
    glColor4f(1, 1, 1, 1);
    gui_draw_tex_scaled(x, y, 0.0f, 0.0f, 32, 32, 32, 32, 32.0f, 32.0f);
    char name[512], desc[1024];
    snprintf(name, sizeof name, "%s", entry_name(e));
    entry_description(e, desc, sizeof desc);
    if (shows_overlay(e) && (g_options.touchscreen || hovered)) {
        tex_bind("textures/gui/resource_packs.png");
        gui_draw_rect(x, y, x + 32, y + 32, 0xA0909090u);
        glEnable(GL_TEXTURE_2D);
        tex_bind("textures/gui/resource_packs.png");
        glColor4f(1, 1, 1, 1);
        int rx = mx - x, ry = my - y;
        if (fmt < 3) {
            snprintf(name, sizeof name, "%s", i18n("resourcePack.incompatible"));
            snprintf(desc, sizeof desc, "%s", i18n("resourcePack.incompatible.old"));
        } else if (fmt > 3) {
            snprintf(name, sizeof name, "%s", i18n("resourcePack.incompatible"));
            snprintf(desc, sizeof desc, "%s", i18n("resourcePack.incompatible.new"));
        }
        if (can_right(st, e)) {
            gui_draw_tex_scaled(x, y, 0.0f, rx < 32 ? 32.0f : 0.0f, 32, 32, 32, 32, 256.0f, 256.0f);
        } else {
            if (can_left(st, e)) gui_draw_tex_scaled(x, y, 32.0f, rx < 16 ? 32.0f : 0.0f, 32, 32, 32, 32, 256.0f, 256.0f);
            if (can_up(st, e, which, index))
                gui_draw_tex_scaled(x, y, 96.0f, rx < 32 && rx > 16 && ry < 16 ? 32.0f : 0.0f, 32, 32, 32, 32, 256.0f, 256.0f);
            if (can_down(st, e, which, index))
                gui_draw_tex_scaled(x, y, 64.0f, rx < 32 && rx > 16 && ry > 16 ? 32.0f : 0.0f, 32, 32, 32, 32, 256.0f, 256.0f);
        }
    }
    if (font_width(name) > 157) {
        char trimmed[512];
        font_trim(name, 157 - font_width("..."), trimmed, sizeof trimmed);
        snprintf(name, sizeof name, "%s...", trimmed);
    }
    font_draw_shadow(name, (float)(x + 32 + 2), (float)(y + 1), 0xFFFFFFFFu);
    char wrapped[2048];
    font_wrap(desc, 157, wrapped, sizeof wrapped);
    char *line = wrapped;
    for (int i = 0; i < 2 && line && *line; i++) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        font_draw_shadow(line, (float)(x + 32 + 2), (float)(y + 12 + 10 * i), 0xFF808080u);
        line = nl ? nl + 1 : NULL;
    }
}

/* GuiResourcePackList.drawListHeader: underlined bold title centred over the list */
static void draw_header(ScrollList *l, int x, int y) {
    const char *title = i18n(l == &g_packs->lists[1] ? "resourcePack.selected.title" : "resourcePack.available.title");
    char s[256];
    snprintf(s, sizeof s, "\xC2\xA7n\xC2\xA7l%s", title);
    int top = l->top + 3;
    font_draw(s, (float)(x + l->width / 2 - font_width(s) / 2), (float)(y < top ? y : top), 0xFFFFFFFFu);
}

static void back_to_packs(Game *g, int yes, int id, const char *arg);

/* ResourcePackListEntry.mousePressed(relX, relY); any mouse button */
static int entry_pressed(Game *g, PacksState *st, int which, int idx, int rx, int ry) {
    int n;
    PackEntry *arr = list_entries(st, which, &n);
    PackEntry *e = &arr[idx];
    if (!shows_overlay(e) || rx > 32) return 0;
    if (can_right(st, e)) {
        st->changed = 1;
        int insert = 0;   /* after a server pack at the top (none in this client) */
        int fmt = entry_format(e);
        if (fmt == 3) {
            PackEntry moved = *e;
            list_remove(st->avail, &st->n_avail, idx);
            list_insert(st->sel, &st->n_sel, insert, moved);
        } else {
            st->pending = *e;
            st->pending_insert = insert;
            char line2[512];
            snprintf(line2, sizeof line2, "%s", i18n(fmt > 3 ? "resourcePack.incompatible.confirm.new" : "resourcePack.incompatible.confirm.old"));
            st->in_yesno = 1;
            game_display_screen(g, screen_yes_no(back_to_packs, i18n("resourcePack.incompatible.confirm.title"), line2, NULL, NULL, 0, "", 0));
        }
        return 1;
    }
    if (rx < 16 && can_left(st, e)) {
        PackEntry moved = *e;
        list_remove(st->sel, &st->n_sel, idx);
        list_insert(st->avail, &st->n_avail, 0, moved);
        st->changed = 1;
        return 1;
    }
    if (rx > 16 && ry < 16 && can_up(st, e, which, idx)) {
        PackEntry t = arr[idx];
        arr[idx] = arr[idx - 1];
        arr[idx - 1] = t;
        st->changed = 1;
        return 1;
    }
    if (rx > 16 && ry > 16 && can_down(st, e, which, idx)) {
        PackEntry t = arr[idx];
        arr[idx] = arr[idx + 1];
        arr[idx + 1] = t;
        st->changed = 1;
        return 1;
    }
    return 0;
}

static void packs_init(Screen *s, Game *g) {
    (void)g;
    PacksState *st = s->data;
    g_packs = st;
    bl_clear(&st->buttons);
    bl_add(&st->buttons, 2, s->width / 2 - 154, s->height - 48, 150, 20, i18n("resourcePack.openFolder"));
    bl_add(&st->buttons, 1, s->width / 2 + 4, s->height - 48, 150, 20, i18n("gui.done"));
    if (!st->changed) {
        assets_packs_rescan(NULL);   /* updateRepositoryEntriesAll */
        st->n_avail = st->n_sel = 0;
        for (int i = 0; i < assets_pack_count(); i++) {
            AssetPack *pk = assets_pack_at(i);
            int active = 0;
            for (int k = 0; k < assets_active_pack_count(); k++) if (assets_active_pack_at(k) == pk) active = 1;
            if (!active && st->n_avail < MAX_ENTRIES) st->avail[st->n_avail++] = (PackEntry){ENTRY_FOUND, pk};
        }
        for (int k = assets_active_pack_count() - 1; k >= 0 && st->n_sel < MAX_ENTRIES - 1; k--)
            st->sel[st->n_sel++] = (PackEntry){ENTRY_FOUND, assets_active_pack_at(k)};
        st->sel[st->n_sel++] = (PackEntry){ENTRY_DEFAULT, NULL};
    }
    /* GuiResourcePackList: 200 wide, top 32, bottom height - 55 + 4, 36 px rows, a 13 px header */
    for (int i = 0; i < 2; i++) {
        ScrollList *l = &st->lists[i];
        float amount = l->amount;
        sl_init(l, 200, s->height, 32, s->height - 55 + 4, 36, 200, 0);
        l->left = i ? s->width / 2 + 4 : s->width / 2 - 4 - 200;   /* setSlotXBoundsFromLeft */
        l->right = l->left + 200;
        l->scrollbar_x = l->right - 6;
        l->header_padding = (int)((float)FONT_HEIGHT * 1.5f);
        l->show_selection_box = 0;
        l->amount = amount;
        l->draw_entry = draw_entry;
        l->draw_header = draw_header;
        l->ctx = st;
        l->size = i ? st->n_sel : st->n_avail;
    }
}

static void packs_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    PacksState *st = s->data;
    g_packs = st;
    gui_draw_background(g, 0);
    st->lists[0].size = st->n_avail;
    st->lists[1].size = st->n_sel;
    sl_draw(&st->lists[0], g, mx, my);
    sl_draw(&st->lists[1], g, mx, my);
    font_draw_centered(i18n("resourcePack.title"), s->width / 2, 16, 0xFFFFFF);
    font_draw_centered(i18n("resourcePack.folderInfo"), s->width / 2 - 77, s->height - 26, 0x808080);
    bl_draw(&st->buttons, mx, my);
}

/* the selected packs (bottom first) become the repository entries and options.txt's lists, then everything reloads */
static void packs_apply(Game *g, PacksState *st) {
    AssetPack *active[OPT_MAX_PACKS];
    int n = 0;
    for (int i = st->n_sel - 1; i >= 0; i--)
        if (st->sel[i].kind == ENTRY_FOUND && n < OPT_MAX_PACKS) active[n++] = st->sel[i].pk;
    assets_set_active_packs(active, n);
    g_options.resource_pack_count = g_options.incompatible_pack_count = 0;
    for (int i = 0; i < n; i++) {
        snprintf(g_options.resource_packs[g_options.resource_pack_count++], 256, "%s", active[i]->name);
        if (active[i]->format != 3) snprintf(g_options.incompatible_packs[g_options.incompatible_pack_count++], 256, "%s", active[i]->name);
    }
    gui_save_options(g);
    game_refresh_resources(g);
}

static void packs_action(Screen *s, Game *g, Button *b) {   /* GuiScreenResourcePacks.actionPerformed */
    PacksState *st = s->data;
    if (b->id == 2) {
        plat_open_url(assets_packs_dir());   /* OpenGlHelper.openFile(getDirResourcepacks()) */
    } else if (b->id == 1) {
        if (st->changed) packs_apply(g, st);
        const ScreenClass *parent = st->parent, *grandparent = st->grandparent;
        game_display_screen(g, screen_recreate(parent, grandparent));
    }
}

static void packs_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    PacksState *st = s->data;
    g_packs = st;
    if (bl_press(&st->buttons, x, y, button, packs_action) == 2) return;
    /* GuiListExtended.mouseClicked for both lists; a used click disables the list's drag scrolling (setEnabled(false),
     * and this screen never re-enables it) */
    for (int i = 0; i < 2; i++) {
        ScrollList *l = &st->lists[i];
        l->mouse_x = x;
        if (!sl_mouse_in_bounds(l, y)) continue;
        int idx = sl_index_at(l, x, y);
        if (idx < 0) continue;
        int ex = sl_entry_x(l), ey = sl_entry_y(l, idx);
        /* "if (mousePressed) { setEnabled(false); return true; }" - [forgegui5] the GuiYesNo put up over it too: this
         * screen's state is kept for its return (in_yesno), the list disabled as vanilla's object's is */
        if (entry_pressed(g, st, i, idx, x - ex, y - ey)) l->enabled = 0;
    }
}

static void packs_wheel(Screen *s, Game *g, int delta) {
    (void)g;
    PacksState *st = s->data;
    for (int i = 0; i < 2; i++) sl_wheel(&st->lists[i], delta);
}

/* GuiScreen.keyTyped: ESC leaves without applying anything */
static void packs_key(Screen *s, Game *g, int key, uint32_t chr) {
    (void)s; (void)chr;
    if (key == KEY_ESCAPE) game_display_screen(g, NULL);
}

static void packs_close(Screen *s, Game *g) {
    (void)g;
    PacksState *st = s->data;
    if (st && st->in_yesno) return;   /* kept alive while the GuiYesNo is shown */
    if (g_packs == st) g_packs = NULL;
    free(st);
    s->data = NULL;
}

static const ScreenClass PACKS_CLASS = {"GuiScreenResourcePacks", packs_init, packs_draw, NULL, packs_key,
                                        packs_mouse_down, NULL, NULL, packs_wheel, packs_close, 1, NULL};

/* the incompatibility GuiYesNo: the pack moves on "Yes"; the resource pack screen comes back either way */
static void back_to_packs(Game *g, int yes, int id, const char *arg) {
    (void)id; (void)arg;
    PacksState *st = g_packs;
    if (!st) { game_display_screen(g, NULL); return; }
    st->in_yesno = 0;
    if (yes) {
        for (int i = 0; i < st->n_avail; i++)
            if (st->avail[i].pk == st->pending.pk) { list_remove(st->avail, &st->n_avail, i); break; }
        list_insert(st->sel, &st->n_sel, st->pending_insert, st->pending);
    }
    game_display_screen(g, screen_new(&PACKS_CLASS, st));
}

Screen *screen_resource_packs(Screen *parent) {
    if (g_packs && g_packs->in_yesno) free(g_packs);   /* a screen left through the GuiYesNo's ESC */
    PacksState *st = xcalloc(1, sizeof *st);
    st->parent = parent ? parent->cls : NULL;
    st->grandparent = screen_options_parent(parent);
    g_packs = st;
    return screen_new(&PACKS_CLASS, st);
}
